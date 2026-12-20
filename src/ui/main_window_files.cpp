// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/file_operations.h"
#include "core/image_catalog.h"
#include "core/image_storage.h"
#include "core/image_export_policy.h"
#include "core/localization.h"
#include "core/metadata.h"
#include "core/preview_service.h"
#include "core/save_formats.h"
#include "core/save_options.h"
#include "main_window.h"
#include "image_file_dialog.h"
#include "save_options_dialog.h"
#include "core/jpegli_encoder.h"
#include "worker_wait.h"
#include <QApplicationStatic>
#include <QElapsedTimer>
#include <QLockFile>
#include <QScreen>
#include "file_navigation.h"
#include <QScopeGuard>
#include <QSettings>
#include <QtConcurrent>
#include <QtWidgets>
#include <utility>
namespace ix {
namespace {
// A portable profile can be locked by another instance. QSettings::sync()
// then holds Qt's shared settings mutex while waiting, so even unrelated GUI
// reads can freeze. Serialize the small updates across windows, separately
// from image I/O, and retry a busy profile without holding a thread or lock.
class FilePreferences final : public QObject {
    QThreadPool pool_;
    QTimer retry_;
    // Only the single writer thread accesses the pending values.
    QStringList opened_, saved_;
    QHash<QByteArray, SaveOptions> options_;
    std::optional<QPoint> position_;
    QByteArray geometry_;

    static void prepend(QStringList &paths, const QString &path) {
        paths.removeAll(path);
        paths.prepend(path);
        while (paths.size() > 15) paths.removeLast();
    }
    static void merge(QSettings &settings, const QString &key, QStringList &paths) {
        if (paths.isEmpty()) return;
        const auto previous = settings.value(key).toStringList();
        auto list = previous;
        for (auto it = paths.crbegin(); it != paths.crend(); ++it) prepend(list, *it);
        if (list != previous) settings.setValue(key, list);
        paths.clear();
    }
    void writePending(QSettings &settings) {
        if (!opened_.isEmpty()) {
            const auto key = QStringLiteral("files/directory");
            const auto directory = QFileInfo(opened_.first()).absolutePath();
            if (settings.value(key).toString() != directory) settings.setValue(key, directory);
        }
        merge(settings, QStringLiteral("files/recent"), opened_);
        merge(settings, QStringLiteral("files/saved"), saved_);
        for (const auto &option : std::as_const(options_)) writeSaveOptions(settings, option);
        options_.clear();
        if (position_) {
            settings.setValue(QStringLiteral("save/companionPos"), *position_);
            position_.reset();
        }
        if (!geometry_.isEmpty()) {
            if (settings.value(QStringLiteral("window/rememberGeometry"), true).toBool())
                settings.setValue(QStringLiteral("window/geometry"), geometry_);
            geometry_.clear();
        }
    }
    void flush(bool quitting = false) {
        if (opened_.isEmpty() && saved_.isEmpty() && options_.isEmpty() && !position_ && geometry_.isEmpty()) return;
        QSettings settings;
#ifdef Q_OS_WIN
        const bool fileBased = settings.format() == QSettings::IniFormat;
#else
        const bool fileBased = true;
#endif
        if (fileBased) {
            const auto path = settings.fileName() + QStringLiteral(".lock");
            // Let QLockFile handle stale locks. Release the probe before Qt
            // takes its own lock for the atomic settings update.
            if (QFileInfo::exists(path)) {
                QLockFile lock(path);
                if (!lock.tryLock()) {
                    if (quitting) {
                        // The retry timer cannot run after aboutToQuit. Store a
                        // separate delta per process, beside this profile only.
                        QSettings deferred(settings.fileName() + QStringLiteral(".pending-%1.ini")
                                           .arg(QUuid::createUuid().toString(QUuid::Id128)), QSettings::IniFormat);
                        deferred.setFallbacksEnabled(false);
                        deferred.setValue(QStringLiteral("schema"), 1);
                        for (const auto &option : std::as_const(options_)) {
                            const auto key = QStringLiteral("save/options/") + QString::fromLatin1(option.format);
                            deferred.setValue(key, option.toJson());
                            deferred.setValue(QStringLiteral("base/") + key, settings.value(key).toJsonObject());
                        }
                        writePending(deferred);
                        deferred.sync();
                        if (deferred.status() != QSettings::NoError)
                            qWarning("Could not preserve pending file preferences");
                        return;
                    }
                    QMetaObject::invokeMethod(this, [this] {
                        if (!retry_.isActive()) retry_.start();
                    }, Qt::QueuedConnection);
                    return;
                }
            }
        }
        writePending(settings);
    }
    FilePreferences() : QObject(qApp) {
        pool_.setMaxThreadCount(1);
        retry_.setSingleShot(true);
        retry_.setInterval(250);
        connect(&retry_, &QTimer::timeout, this, [this] { pool_.start([this] { flush(); }); });
        connect(qApp, &QCoreApplication::aboutToQuit, this, [this] {
            // A lock may have cleared since the last retry. Drain queued
            // work while the application and its settings are still alive.
            retry_.stop();
            pool_.start([this] { flush(true); });
            pool_.waitForDone();
        });
    }
public:
    static void recover(QSettings &settings) {
#ifdef Q_OS_WIN
        if (settings.format() != QSettings::IniFormat) return;
#endif
        const QFileInfo profile(settings.fileName());
        const auto files = profile.dir().entryInfoList({profile.fileName() + QStringLiteral(".pending-*.ini")},
            QDir::Files | QDir::NoSymLinks, QDir::Time);
        if (files.isEmpty() || QFileInfo::exists(settings.fileName() + QStringLiteral(".lock"))) return;
        // Most recent delta wins. Never replace a newer choice made by a
        // different process while the profile was locked.
        QSet<QString> restored;
        for (const auto &file : files) {
            QLockFile claim(file.filePath() + QStringLiteral(".recover"));
            if (!claim.tryLock()) continue;
            QSettings delta(file.filePath(), QSettings::IniFormat);
            delta.setFallbacksEnabled(false);
            if (delta.value(QStringLiteral("schema")).toInt() != 1 || delta.status() != QSettings::NoError)
                continue;
            for (const auto &key : delta.allKeys()) {
                if (key == QStringLiteral("files/saved") || key == QStringLiteral("files/recent")) {
                    auto paths = delta.value(key).toStringList();
                    merge(settings, key, paths);
                } else if (!restored.contains(key)) {
                    if (key.startsWith(QStringLiteral("save/options/"))) {
                        if (settings.value(key).toJsonObject() != delta.value(QStringLiteral("base/") + key).toJsonObject())
                            continue;
                    } else if (key != QStringLiteral("files/directory") && key != QStringLiteral("save/companionPos") &&
                               key != QStringLiteral("window/geometry")) continue;
                    settings.setValue(key, delta.value(key));
                    restored.insert(key);
                }
            }
            settings.sync();
            if (settings.status() == QSettings::NoError) QFile::remove(file.filePath());
        }
    }
    ~FilePreferences() override { pool_.waitForDone(); }
    static FilePreferences &instance() {
        Q_ASSERT(QThread::currentThread() == qApp->thread());
        static QPointer<FilePreferences> writer;
        if (!writer) writer = new FilePreferences;
        return *writer;
    }
    void opened(const QString &path) {
        pool_.start([this, path] { prepend(opened_, path); flush(); });
    }
    void geometry(const QByteArray &value) {
        pool_.start([this, value] { geometry_ = value; flush(); });
    }
    void rebindRating(const QString &path, const QString &before, const QString &after) {
        pool_.start([path, before, after] {
            const auto error = ImageCatalog().rebindAfterSave(path, before, after);
            if (!error.isEmpty()) qWarning().noquote() << error;
        });
    }
    void saved(const QString &path, const std::optional<SaveOptions> &options,
               const std::optional<QPoint> &position) {
        if (options) cacheSaveOptions(*options);
        pool_.start([this, path, options, position] {
            if (!path.isEmpty()) prepend(saved_, path);
            if (options) options_.insert(options->format, *options);
            if (position) position_ = position;
            flush();
        });
    }
};

void applySource(ImageDocument &document, const ImageFileState &source) {
    document.sourceRevision = source.revision;
    document.sourceModified = source.modified;
    document.fileBytes = source.bytes;
}

#ifdef Q_OS_WIN
// The Qt widget picker otherwise queries the Windows shell for the icon
// and type of every entry as directory batches arrive on the UI thread.
class SaveFileIcons final : public QFileIconProvider {
    const QIcon file_ = QApplication::style()->standardIcon(QStyle::SP_FileIcon);
    const QIcon folder_ = QApplication::style()->standardIcon(QStyle::SP_DirIcon);
public:
    QIcon icon(const QFileInfo &info) const override { return info.isDir() ? folder_ : file_; }
    QString type(const QFileInfo &info) const override {
        return info.isDir() || info.suffix().isEmpty() ? QFileIconProvider::type(info) : info.suffix().toUpper();
    }
};
Q_APPLICATION_STATIC(SaveFileIcons, saveFileIcons)
#endif
void configureSavePicker(QFileDialog &picker, bool wayland) {
    auto options = QFileDialog::Options(QFileDialog::DontConfirmOverwrite | QFileDialog::DontUseCustomDirectoryIcons);
    if (wayland) {
        options |= QFileDialog::DontUseNativeDialog;
        picker.setWindowFlag(Qt::WindowMinMaxButtonsHint);
    }
    picker.setOptions(options);
    picker.setAcceptMode(QFileDialog::AcceptSave);
    picker.setFileMode(QFileDialog::AnyFile);
#ifdef Q_OS_WIN
    if (picker.findChild<QFileSystemModel *>())
        picker.setIconProvider(saveFileIcons());
#endif
}

} // namespace
void MainWindow::rememberOpenedFile(const QString &path) {
    FilePreferences::instance().opened(path);
}
void MainWindow::rememberWindowGeometry(const QByteArray &geometry) {
    FilePreferences::instance().geometry(geometry);
}
void MainWindow::recoverFilePreferences() {
    QSettings settings;
    FilePreferences::recover(settings);
}
QFileDialog &MainWindow::savePicker() {
    if (!savePicker_) {
        savePicker_ = new QFileDialog(this);
        savePicker_->setObjectName(QStringLiteral("imageSaveDialog"));
        configureSavePicker(*savePicker_, false);
    }
    return *savePicker_;
}

SaveOptionsDialog &MainWindow::saveCompanion() {
    // One instance for the whole window: building ~20 widgets costs ~100 ms,
    // which is what made Save As feel slow. Rebuild only on language change,
    // because every caption is baked at construction time.
    const auto language = uiLanguage();
    if (!saveOptionsDialog_ || saveOptionsLanguage_ != language) {
        delete saveOptionsDialog_;
        // Keep the tool surface attached between exports. Reparenting on
        // every accept can recreate its native window. Only Wayland uses a
        // temporary embedded picker and needs the main window as owner.
        QWidget *owner = savePicker_ ? static_cast<QWidget *>(savePicker_) : this;
        saveOptionsDialog_ = new SaveOptionsDialog(registry_, owner);
        saveOptionsLanguage_ = language;
    }
    return *saveOptionsDialog_;
}

void MainWindow::startSaveFormatsWarmup() {
    if (saveFormatsWarmupStarted_) return;
    saveFormatsWarmupStarted_ = true;
    saveFormatsWarmup_ = QtConcurrent::run(&savePool_, [] {
        const bool trace = qEnvironmentVariableIntValue("IX_PROFILE_SAVE") != 0;
        QElapsedTimer elapsed;
        if (trace) elapsed.start();
        (void)CodecRegistry::writableExtensions();
        if (trace) qInfo("ix-save writer list %.3f ms", elapsed.nsecsElapsed() / 1e6);
    });
    // The Windows writer list no longer loads the JPEG plugin as a side
    // effect. Only the list is needed to show the picker, so don't make it
    // wait for the first JPEG encode on a cold machine.
    jpegWarmup_ = saveFormatsWarmup_.then(QtFuture::Launch::Async, [] {
        const bool trace = qEnvironmentVariableIntValue("IX_PROFILE_SAVE") != 0;
        QElapsedTimer elapsed;
        if (trace) elapsed.start();
        if (CodecRegistry::canWrite("jpeg")) (void)warmJpegEncoder();
        if (trace) qInfo("ix-save JPEG warmup %.3f ms", elapsed.nsecsElapsed() / 1e6);
    });
}

void MainWindow::warmSaveUi() {
    if (saveUiWarmed_ || saveUiPending_ || !isVisible() || activity_.busy() || QApplication::activeModalWidget()) return;
    // Building native picker surfaces on the GUI thread can stall playback.
    // Save still creates them on demand, and the next static image retries.
    if (animationPlaying_ && document_.animated) return;
    startSaveFormatsWarmup();
    // Building the picker while Qt is loading its JPEG plugin can stall the
    // event loop. Only speculative UI setup waits for the encoder.
    if (!jpegWarmup_.isFinished()) {
        saveUiPending_ = true;
        auto *ready = new QFutureWatcher<void>(this);
        connect(ready, &QFutureWatcherBase::finished, this, [this, ready] {
            ready->deleteLater();
            saveUiPending_ = false;
            warmSaveUi();
        });
        ready->setFuture(jpegWarmup_);
        return;
    }
    const bool trace = qEnvironmentVariableIntValue("IX_PROFILE_SAVE") != 0;
    QElapsedTimer elapsed;
    if (trace) elapsed.start();
    const bool wayland = QGuiApplication::platformName().startsWith(QStringLiteral("wayland"));
    if (!wayland && !savePicker_) {
        savePicker().ensurePolished();
        if (trace) qInfo("ix-save picker warmup %.3f ms", elapsed.nsecsElapsed() / 1e6);
        // Give input and paint events a turn before building the companion.
        // An explicit Save in between uses the picker immediately.
        QTimer::singleShot(0, this, &MainWindow::warmSaveUi);
        return;
    }
    saveUiWarmed_ = true;
    const auto log = qScopeGuard([&] {
        if (trace) qInfo("ix-save dialog warmup %.3f ms", elapsed.nsecsElapsed() / 1e6);
    });
    if (saveOptionsDialog_ || !QSettings().value(QStringLiteral("save/companion"), true).toBool())
        return;
    auto &companion = saveCompanion();
    companion.ensurePolished();
    if (!wayland)
        companion.preCreateSurface();
}

bool MainWindow::confirmDiscard() {
    if (!document_.modified ||
        !QSettings().value(QStringLiteral("navigation/askToSave"), false).toBool())
        return true;
    slideshow_.stop();
    stopAnimation();
    auto answer = QMessageBox::question(
        this, QStringLiteral("üxzView"), IX_TEXT("Änderungen am aktuellen Bild speichern?"),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save);
    if (answer == QMessageBox::Save)
        return saveImage();
    return answer == QMessageBox::Discard;
}
bool MainWindow::saveImage(bool selection, bool forceDialog) {
    if (document_.empty() || activity_.busy())
        return false;
    activity_.begin(DocumentActivity::Phase::Saving);
    refreshState();
    auto release = qScopeGuard([this] {
        activity_.finish();
        if (std::exchange(refreshAfterSave_, false)) {
            directoryDebounce_.stop();
            refreshFiles(true);
        }
        refreshState();
    });
    if (!selection && !forceDialog && !document_.modified && !document_.path.isEmpty() &&
        canonicalSaveFormat(document_.format) == "jpeg" &&
        runGuiWorker([path = document_.path] { return QFileInfo::exists(path); }))
        return true;
    stopAnimation();
    ImageDocument output = document_;
    if (selection) {
        const QRect selectedArea = view_->selection();
        if (selectedArea.isEmpty())
            return false;
        // The size preview and the writer must see the same pixels and metadata.
        struct SelectionResult { QImage pixels; QString error; };
        auto result = runGuiWorker([pixels = output.pixels, selectedArea] {
            try {
                return SelectionResult{copyImageRegion(pixels, selectedArea), {}};
            } catch (const std::exception &error) {
                return SelectionResult{{}, localized(QString::fromUtf8(error.what()))};
            }
        });
        if (!result.error.isEmpty()) { showError(result.error); return false; }
        output.pixels = std::move(result.pixels);
        output.modified = true;
    }
    QString path = output.path;
    // One QSettings instance per save: each construction stats the registry /
    // INI file, so batch the handful of reads instead of one instance per key.
    const QSettings settings;
    const bool preferOriginal = settings.value(QStringLiteral("save/preferOriginal"), true).toBool();
    const QByteArray fixedFormat =
        settings.value(QStringLiteral("save/format"), QStringLiteral("png")).toByteArray();
    const QString lastDirectory =
        settings.value(QStringLiteral("files/directory"), QDir::homePath()).toString();
    const bool companionEnabled = settings.value(QStringLiteral("save/companion"), true).toBool();
    const QPoint rememberedCompanionPos =
        settings.value(QStringLiteral("save/companionPos")).toPoint();
    const bool wayland = QGuiApplication::platformName().startsWith(QStringLiteral("wayland"));
    const auto suffixFormat = canonicalSaveFormat(QFileInfo(path).suffix().toLatin1());
    const auto sourceFormat = output.format.isEmpty() ? suffixFormat : canonicalSaveFormat(output.format);
    const auto requestedFormat = preferOriginal ? sourceFormat : canonicalSaveFormat(fixedFormat);
    QList<SaveFormat> formats;
    SaveTarget target;
    if (!forceDialog && (requestedFormat == "png" || requestedFormat == "jpeg") &&
        requestedFormat == sourceFormat && requestedFormat == suffixFormat && CodecRegistry::canWrite(requestedFormat)) {
        // A direct JPEG or PNG save never needs the file dialog's format list.
        target = {{requestedFormat, {}, {}}, path, false};
    } else {
        startSaveFormatsWarmup();
        if (!saveFormatsWarmup_.isFinished()) {
            // Construct a cold picker while the worker discovers the writers.
            if (!wayland && (forceDialog || path.isEmpty() || requestedFormat != sourceFormat || sourceFormat != suffixFormat))
                (void)savePicker();
            QFutureWatcher<void> watcher;
            watcher.setFuture(saveFormatsWarmup_);
            waitForGuiWorker(watcher);
        }
        formats = writableSaveFormats();
        target = preferredSaveTarget(path, output.format, formats, preferOriginal, fixedFormat);
    }
    if (target.format.id.isEmpty()) { showError(IX_TEXT("Kein schreibbares Bildformat verfügbar.")); return false; }
    SaveOptions saveOptions = loadSaveOptions(target.format.id);
    const bool traceSave = qEnvironmentVariableIntValue("IX_PROFILE_SAVE") != 0;
    QElapsedTimer saveTimer;
    if (traceSave) saveTimer.start();
    QString savedPath;
    std::optional<SaveOptions> preferences;
    std::optional<QPoint> companionPosition;
    const auto remember = qScopeGuard([&] {
        if (!savedPath.isEmpty() || preferences || companionPosition)
            FilePreferences::instance().saved(savedPath, preferences, companionPosition);
    });
    SaveOptionsDialog::TargetOptimization targetOptimization;
    const auto cancelOptimization = qScopeGuard([&] {
        if (targetOptimization.cancel)
            targetOptimization.cancel->store(true);
    });
    if (forceDialog || target.needsDialog) {
        QString suggested = target.suggestedPath;
        if (suggested.isEmpty()) suggested = QDir(lastDirectory)
            .filePath(QStringLiteral("Bild.") + target.format.suffix());
        std::unique_ptr<QFileDialog> embeddedPicker;
        if (wayland) {
            embeddedPicker = std::make_unique<QFileDialog>(this);
            configureSavePicker(*embeddedPicker, true);
        }
        auto &chooser = wayland ? *embeddedPicker : savePicker();
        // Disconnect callbacks that refer to this invocation when it ends.
        QObject session;
        chooser.setWindowTitle(IX_TEXT("Speichern unter"));
        QStringList filters;
        for (const auto &format : formats)
            filters.append(format.filter());
        if (chooser.nameFilters() != filters)
            chooser.setNameFilters(filters);
        const QFileInfo suggestedFile(suggested);
        chooser.setDirectory(suggestedFile.absolutePath());
        chooser.selectNameFilter(target.format.filter());
        chooser.setDefaultSuffix(target.format.suffix());
        chooser.selectFile(suggestedFile.fileName());
        auto *companion = companionEnabled ? &saveCompanion() : nullptr;
        auto *panel = wayland ? addSavePickerControls(chooser, companion != nullptr) : nullptr;
        if (companion)
            companion->prepare(output, saveOptions, loadSaveProfiles(), chooser, panel);
        if (wayland) {
            chooser.ensurePolished();
            const auto available = chooser.screen()->availableGeometry().size();
            if (panel) {
                const auto panelWidth = companion->sizeHint().width() +
                    panel->style()->pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, panel);
                panel->setMinimumWidth(std::min(panelWidth, available.width() / 3));
            }
            if (auto *layout = chooser.layout())
                layout->activate();
            chooser.setWindowState(Qt::WindowNoState);
            const QSize preferred = panel ? QSize(1020, 640) : QSize(800, 520);
            chooser.resize(preferred.boundedTo(available - QSize(64, 96)));
        }
        auto previous = target.format;
        const auto formatForFilter = [&](const QString &filter) -> QList<SaveFormat>::const_iterator {
            // Match by canonical id: Qt may list the same codec under a
            // different label or extension order (e.g. JFIF vs JPEG).
            const auto byFilter = std::find_if(formats.cbegin(), formats.cend(),
                                               [&](const auto &f) { return f.filter() == filter; });
            if (byFilter != formats.cend())
                return byFilter;
            // Fallback: first extension token of the filter ("*.jpg ..."),
            // matched canonically.
            const auto tokens = filter.split(QLatin1Char(' '), Qt::SkipEmptyParts);
            for (const auto &token : tokens) {
                auto cleaned = token;
                cleaned.remove(QLatin1Char('(')).remove(QLatin1Char(')'));
                if (cleaned.startsWith(QStringLiteral("*."))) {
                    const auto id = canonicalSaveFormat(cleaned.sliced(2).toLatin1());
                    const auto byId = std::find_if(formats.cbegin(), formats.cend(),
                                                   [&](const auto &f) { return f.id == id; });
                    if (byId != formats.cend())
                        return byId;
                }
            }
            return formats.cend();
        };
        connect(&chooser, &QFileDialog::filterSelected, &session, [&](const QString &filter) {
            const auto next = formatForFilter(filter);
            if (next == formats.cend()) return;
            const auto name = chooser.selectedFiles().value(0);
            if (next->id != previous.id && !name.isEmpty() && canonicalSaveFormat(QFileInfo(name).suffix().toLatin1()) == previous.id)
                chooser.selectFile(QFileInfo(name).dir().filePath(QFileInfo(name).completeBaseName() + QLatin1Char('.') + next->suffix()));
            chooser.setDefaultSuffix(next->suffix());
            previous = *next;
            if (companion && next->id != companion->options().format)
                companion->setFormat(next->id);
        });
        if (companion) {
            connect(companion, &SaveOptionsDialog::optionsChanged, &session,
                    [&](const SaveOptions &updated) {
                        if (updated.format == previous.id)
                            return;
                        const auto match = std::find_if(formats.cbegin(), formats.cend(),
                                                        [&](const auto &f) { return f.id == updated.format; });
                        if (match == formats.cend())
                            return;
                        const auto name = chooser.selectedFiles().value(0);
                        if (!name.isEmpty() && canonicalSaveFormat(QFileInfo(name).suffix().toLatin1()) == previous.id)
                            chooser.selectFile(QFileInfo(name).dir().filePath(
                                QFileInfo(name).completeBaseName() + QLatin1Char('.') + match->suffix()));
                        previous = *match;
                        chooser.setDefaultSuffix(match->suffix());
                        chooser.selectNameFilter(match->filter());
                    });
        }
        // The companion is shown alongside the chooser when enabled; closing
        // it only hides it for this save, the file dialog keeps running.
        // When the companion is disabled, the stored options apply silently.
        // Ordering matters: the native dialog is created lazily by exec(). If we
        // show the companion first, it becomes a child of a widget that has no
        // native window yet, so Windows creates the chooser afterwards and Qt
        // re-parents/re-creates the companion surface — that second creation is
        // the visible "empty frame, then controls" staging. Deferring the show
        // by one event-loop turn (queued, not timed) puts it after the native
        // dialog exists, so the companion is created once, in final form.
        if (companion && !panel) {
            connect(companion, &SaveOptionsDialog::movedByUser, &session,
                    [&](const QPoint &p) { companionPosition = p; });
            companion->preparePlacement(&chooser, rememberedCompanionPos);
            QPointer<SaveOptionsDialog> guard(companion);
            QPointer<QDialog> chooserGuard(&chooser);
            QTimer::singleShot(0, &session, [guard, chooserGuard] {
                if (!guard || !chooserGuard)
                    return;
                if (!guard->isVisible()) {
                    guard->show();
                    guard->raise();
                }
            });
        }
        // The native dialog runs its own modal loop; the companion is a child
        // tool window and stays interactive while it is open.
        const bool accepted = chooser.exec() == QDialog::Accepted;
        if (traceSave) saveTimer.restart();
        if (accepted) {
            const auto paths = chooser.selectedFiles();
            // The Qt picker can retain a file selection alongside typed text.
            target = paths.size() == 1 ? selectedSaveTarget(paths.front(), chooser.selectedNameFilter(), formats)
                                       : SaveTarget{};
        }
        // An accepted save can take over a running probe with matching options.
        if (companion) {
            saveOptions = companion->options();
            if (accepted && saveOptions.targetSizeEnabled && saveOptions.autoQuality < 0 &&
                saveOptions.format == target.format.id)
                targetOptimization = companion->takeTargetOptimization();
            companion->endSession();
        }
        if (!accepted) return false;
        path = target.suggestedPath;
        if (path.isEmpty()) {
            showError(IX_TEXT("Ungültiger Dateiname."));
            return false;
        }
        if (!companion && previous.id != saveOptions.format)
            saveOptions = loadSaveOptions(previous.id);
        if (saveOptions.format != target.format.id) {
            auto actual = loadSaveOptions(target.format.id);
            // Typed extensions take precedence, but cannot undo a privacy
            // choice or discard a promised upper bound.
            actual.keepExif &= saveOptions.keepExif;
            actual.keepIptc &= saveOptions.keepIptc;
            actual.keepXmp &= saveOptions.keepXmp;
            actual.keepIcc &= saveOptions.keepIcc;
            if (saveOptions.targetSizeEnabled && saveOptions.strictTargetSize &&
                saveCapabilities(saveOptions.format).targetSize) {
                if (!saveCapabilities(actual.format).targetSize) {
                    showError(IX_TEXT("Zieldateigröße wird für dieses Format nicht unterstützt."));
                    return false;
                }
                if (!actual.targetSizeEnabled || !actual.strictTargetSize || actual.targetBytes > saveOptions.targetBytes)
                    actual.targetBytes = saveOptions.targetBytes;
                actual.targetSizeEnabled = actual.strictTargetSize = true;
            }
            saveOptions = actual;
        } else if (companion)
            preferences = saveOptions;
    }
    const auto format = target.format.id;
    const auto targetPath = QFileInfo(path).absoluteFilePath();
    const bool warnLosses = settings.value(QStringLiteral("save/warnLosses"), true).toBool();
    const bool askAlpha = saveOptions.alphaMode == SaveOptions::AlphaMode::Ask && format != "jpeg";
    const bool checkAlpha = (askAlpha || warnLosses) && !alphaWritable(format) && output.pixels.hasAlphaChannel();
    // Directory comparison can resolve filesystem paths, and an opaque AVIF
    // can require a full alpha scan. Keep both off the GUI thread along with
    // the target check, with feedback even before encoding.
    struct SavePreflight {
        QString revision;
        bool adopt;
        bool transparent;
    };
    QProgressDialog progress(IX_TEXT("Bild wird gespeichert …"), IX_TEXT("Abbrechen"), 0, 0, this);
    progress.setWindowModality(Qt::ApplicationModal);
    QFutureWatcher<SavePreflight> preflight;
    preflight.setFuture(QtConcurrent::run(&savePool_, [path, selection, targetPath,
                                           source = document_.path, checkAlpha, pixels = output.pixels] {
        return SavePreflight{QFileInfo::exists(path) ? imageFileKey(path) : QString(),
                             !selection && (source.isEmpty() || QFileInfo(targetPath).dir() == QFileInfo(source).dir()),
                             checkAlpha && imageHasRealTransparency(pixels)};
    }));
    waitForGuiWorker(preflight, progress, true);
    if (progress.wasCanceled()) return false;
    const auto [targetRevision, adopt, hasTransparency] = preflight.future().takeResult();
    if (traceSave) qInfo("ix-save %s preparation %lld ms", format.constData(), static_cast<long long>(saveTimer.elapsed()));
    // The chooser above never confirms overwrites, so ask exactly once here,
    // including Save As onto a different existing file.
    if (!targetRevision.isEmpty()) {
        const bool conflict = !document_.sourceRevision.isEmpty() &&
                              QFileInfo(path).absoluteFilePath() == document_.path &&
                              targetRevision != document_.sourceRevision;
        const auto question = conflict
            ? IX_TEXT("Die Datei wurde seit dem Öffnen auf dem Datenträger geändert. "
                      "Die neuere Datei trotzdem überschreiben?\n%1").arg(path)
            : IX_TEXT("Vorhandene Datei überschreiben?\n%1").arg(path);
        if (QMessageBox::question(this, IX_TEXT("Speichern"), question) !=
            QMessageBox::Yes)
            return false;
    }
    if (const auto error = CodecRegistry::encodeLimitError(output.pixels, format); !error.isEmpty()) {
        showError(error);
        return false;
    }
    auto registry = registry_;
    if (askAlpha && hasTransparency) {
        QMessageBox ask(this);
        ask.setWindowTitle(IX_TEXT("Transparenz"));
        ask.setText(IX_TEXT("Das Bild enthält Transparenz, die dieses Format nicht speichern kann."));
        ask.setInformativeText(IX_TEXT("Auf Weiß reduzieren oder Originalpixel behalten?"));
        auto *whiteButton = ask.addButton(IX_TEXT("Auf Weiß reduzieren"), QMessageBox::AcceptRole);
        auto *keepButton = ask.addButton(IX_TEXT("Pixel behalten"), QMessageBox::AcceptRole);
        ask.addButton(QMessageBox::Cancel);
        ask.setDefaultButton(whiteButton);
        ask.exec();
        const auto clicked = ask.clickedButton();
        if (clicked != whiteButton && clicked != keepButton)
            return false;
        saveOptions.alphaMode = clicked == whiteButton ? SaveOptions::AlphaMode::White
                                                       : SaveOptions::AlphaMode::Keep;
        saveOptions.autoQuality = -1;
        if (targetOptimization.cancel) {
            targetOptimization.cancel->store(true);
            targetOptimization = {};
        }
    }
    const bool targetSize = saveOptions.targetSizeEnabled && saveCapabilities(format).targetSize;
    if (!targetSize)
        saveOptions.autoQuality = -1;
    if (warnLosses) {
        const auto encode = saveEncodeOptions(saveOptions);
        const auto losses = CodecRegistry::exportLosses(output, format, &encode, hasTransparency);
        if (!losses.isEmpty() &&
            QMessageBox::warning(this, IX_TEXT("Hinweise zum Ausgabeformat"),
                                 losses.join(QStringLiteral("\n\n")) + IX_TEXT("\n\nTrotzdem speichern?"),
                                 QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
            return false;
    }
    // Progress windows stay silent for fast writes. Saving is cancellable: the
    // cancel flag reaches CodecRegistry::save through beforeCommit, so a click
    // discards the staged file instead of publishing a partial export.
    const QString abortText = IX_TEXT("Abgebrochen.");
    auto cancelSave = targetOptimization.cancel ? targetOptimization.cancel : std::make_shared<std::atomic_bool>(false);
    if (traceSave) saveTimer.restart();
    connect(&progress, &QProgressDialog::canceled, &progress, [cancelSave] { cancelSave->store(true); });
    QFutureWatcher<DocumentSaveResult> watcher;
    connect(&watcher, &QFutureWatcherBase::finished, &progress, &QProgressDialog::accept);
    watcher.setFuture(QtConcurrent::run(&savePool_, [=]() mutable {
        QElapsedTimer workerTimer;
        if (traceSave) workerTimer.start();
        const auto report = qScopeGuard([&] {
            if (traceSave) qInfo("ix-save worker %lld ms", static_cast<long long>(workerTimer.elapsed()));
        });
        try {
            // The preflight already checked every alpha sample. Avoid a
            // second full scan of opaque images in the Qt JPEG writer.
            if (format == "jpeg" && checkAlpha && !hasTransparency && !targetSize && !jpegliEnabled())
                saveOptions.alphaMode = SaveOptions::AlphaMode::Keep;
            return saveDocument(registry, output, path, targetRevision, saveOptions,
                                targetOptimization.future, adopt, *cancelSave);
        } catch (const std::exception &error) {
            return DocumentSaveResult{localized(QString::fromUtf8(error.what())), {}};
        } catch (...) {
            return DocumentSaveResult{IX_TEXT("Vorgang fehlgeschlagen."), {}};
        }
    }));
    waitForGuiWorker(watcher, progress, true);
    const auto result = watcher.future().takeResult();
    if (traceSave) qInfo("ix-save writer %lld ms", static_cast<long long>(saveTimer.restart()));
    if (!result.error.isEmpty()) {
        // A user cancellation is not an error: the document keeps its edits.
        if (result.error == abortText)
            return false;
        showError(result.error);
        return false;
    }
    savedPath = path;
    // Exports to another directory keep the active document and folder index.
    if (adopt) {
        if (targetPath == document_.path)
            FilePreferences::instance().rebindRating(targetPath, document_.sourceRevision, result.source.revision);
        const bool tags = metadataWritable(format);
        // Keep the working color space when only the output ICC was disabled.
        const ImagePropertyFilter filter{tags && saveOptions.keepExif, tags && saveOptions.keepIptc,
                                         tags && saveOptions.keepXmp, true};
        const auto updateSource = [&](ImageDocument &document) {
            document.staleExifThumbnail |= document.modified;
            document.path = targetPath;
            document.page = 0;
            document.pageCount = 1;
            document.animated = false;
            document.delayMs = 100;
            document.loopCount = 0;
            document.format = format;
            document.metadata = result.metadata;
            document.pixels = filter.apply(document.pixels);
            document.text.removeIf([&](QMap<QString, QString>::iterator it) { return !filter.accepts(it.key()); });
            document.metadataWarning = result.metadataWarning;
            document.sourceHasExif = result.metadata && (result.metadata->hasExif ||
                result.metadata->hasIptc || result.metadata->hasXmp);
            applySource(document, result.source);
        };
        updateSource(document_);
        document_.modified = false;
        history_.updateSources([&](ImageDocument &document) {
            document.modified = true;
            updateSource(document);
        }, true);
        refreshFiles();
        updateStatus();
    }
    if (traceSave) qInfo("ix-save refresh %lld ms", static_cast<long long>(saveTimer.elapsed()));
    if (targetSize && result.outputBytes > saveOptions.targetBytes)
        QMessageBox::information(this, IX_TEXT("Speichern"),
            IX_TEXT("Zielgröße überschritten (%1 statt %2 Byte).").arg(result.outputBytes).arg(saveOptions.targetBytes));
    return true;
}
void MainWindow::fileOperation(const QString &op) {
    if (document_.path.isEmpty() || activity_.busy())
        return;
    if (op == QStringLiteral("delete")) {
        const auto requestedPath = document_.path;
        if (!confirmDiscard()) return;
        if (document_.path != requestedPath) {
            statusBar()->showMessage(IX_TEXT("Der Speicherort hat sich geändert. Der Löschvorgang wurde abgebrochen."), 6000);
            return;
        }
    }
    activity_.begin(DocumentActivity::Phase::Files);
    refreshState();
    auto release = qScopeGuard([this] {
        activity_.finish();
        refreshState();
    });
    const auto source = document_.path;
    const auto revision = document_.sourceRevision.isEmpty() ? imageFileKey(source) : document_.sourceRevision;
    if (op == QStringLiteral("delete")) {
        if (QMessageBox::question(
                this, IX_TEXT("Löschen"),
                IX_TEXT("Datei in den Papierkorb des Betriebssystems verschieben?\n%1").arg(source)) !=
            QMessageBox::Yes)
            return;
        const bool wrap = QSettings().value(QStringLiteral("navigation/wrap"), true).toBool();
        const auto next = nextPathAfterRemoval(files_, fileIndex_, source, wrap);
        const auto nextInOrder = nextPathAfterRemoval(files_, fileIndex_, source, false);
        const auto previous = previousPathAfterRemoval(files_, fileIndex_, source);
        const auto removedIndex = fileIndex_;
        const bool stayEmpty =
            afterDeleteStaysEmpty(QSettings().value(QStringLiteral("navigation/afterDelete"), 1).toInt());
        // The trash move is a filesystem round trip with its own progress window.
        // The black state must not wait for it, so it is shown right after the
        // confirmation; a failed move restores exactly what was on screen. The
        // "open next image" variant keeps the current picture until the move is done.
        const QImage shownImage = view_->image();
        const QRect shownSelection = view_->selection();
        const QSize shownAspect = view_->selectionAspectRatio();
        const double shownZoom = view_->zoom();
        const auto shownFit = view_->fit();
        if (stayEmpty) {
            view_->setUnavailable(true);
            view_->setImage({});
        }
        QProgressDialog progress(IX_TEXT("Datei wird in den Systempapierkorb verschoben …"), {}, 0, 0,
                                 this);
        progress.setCancelButton(nullptr);
        progress.setWindowModality(Qt::WindowModal);
        QFutureWatcher<FileOperations::OperationResult> watcher;
        connect(&watcher, &QFutureWatcherBase::finished, &progress, &QDialog::accept);
        watcher.setFuture(
            QtConcurrent::run([source, revision] {
                return FileOperations().perform(QStringLiteral("delete"), source, {}, revision);
            }));
        waitForGuiWorker(watcher, progress);
        const auto result = watcher.future().takeResult();
        if (result.applied) {
            ImageLoadCache::invalidate({source});
            // Keep the folder and removed slot for both policies. Installing a
            // pathless document would clear files_ before automatic traversal,
            // and would strand manual navigation at a no-wrap edge.
            ImageDocument removed;
            removed.path = source;
            installDocument(std::move(removed));
            // installDocument clears the previous removal state.
            removedDocumentPath_ = source;
            resumeNextPath_ = nextInOrder;
            resumePreviousPath_ = previous;
            removedFileIndex_ = removedIndex;
            updateStatus();
            if (!stayEmpty && !next.isEmpty() && !deferredOpen_) {
                auto traversal = FolderTraversal::start(files_, files_.indexOf(next) - 1, 1, wrap, source);
                if (traversal) openRequested({traversal->path(), 0, false, std::move(traversal)});
            }
        } else if (stayEmpty) {
            // The move failed, so the file is still there: put the picture back
            // with the zoom it had before the early black state.
            view_->setUnavailable(false);
            view_->setImage(shownImage);
            if (shownFit == ImageView::Fit::Original)
                view_->setZoom(shownZoom);
            else
                view_->setFit(shownFit);
            view_->setSelectionAspectRatio(shownAspect);
            view_->setSelection(shownSelection);
        }
        if (!result.error.isEmpty()) showError(result.error);
        return;
    }
    QString target;
    if (op == QStringLiteral("rename")) {
        bool ok = false;
        QString name = QInputDialog::getText(this, IX_TEXT("Umbenennen"), IX_TEXT("Neuer Dateiname:"),
                                             QLineEdit::Normal, QFileInfo(source).fileName(), &ok);
        if (!ok)
            return;
        if (name.isEmpty() || name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\'))) {
            showError(IX_TEXT("Ungültiger Dateiname."));
            return;
        }
        target = QFileInfo(source).dir().absoluteFilePath(name);
    } else {
        auto directory = QFileDialog::getExistingDirectory(
            this, op == QStringLiteral("move") ? IX_TEXT("Verschieben") : IX_TEXT("Kopieren"),
            QFileInfo(source).absolutePath());
        if (directory.isEmpty())
            return;
        target = QDir(directory).filePath(QFileInfo(source).fileName());
    }
    if (QFileInfo::exists(target)) {
        showError(IX_TEXT("Zieldatei existiert bereits."));
        return;
    }
    QProgressDialog progress(IX_TEXT("Datei wird verarbeitet …"), QString(), 0, 0, this);
    progress.setCancelButton(nullptr);
    progress.setWindowModality(Qt::ApplicationModal);
    struct FileResult { FileOperations::OperationResult operation; bool sourceUnchanged; ImageFileState target; };
    QFutureWatcher<FileResult> watcher;
    connect(&watcher, &QFutureWatcherBase::finished, &progress, &QDialog::accept);
    watcher.setFuture(QtConcurrent::run([=] {
        // Check after the chooser/name dialog and after worker scheduling.
        // Another editor may have changed the source while the dialog was open.
        auto operation = FileOperations().perform(
            op == QStringLiteral("fileCopy") ? QStringLiteral("copy") : QStringLiteral("move"),
            source, target, revision);
        FileResult result{operation, false, {}};
        if (operation.applied && op != QStringLiteral("fileCopy")) {
            result.target = observeImageFile(target);
            result.sourceUnchanged = operation.sourceRevision == revision &&
                                     operation.targetRevision == result.target.revision;
        }
        return result;
    }));
    waitForGuiWorker(watcher, progress);
    const auto result = watcher.future().takeResult();
    if (!result.operation.applied) {
        if (!result.operation.error.isEmpty()) showError(result.operation.error);
        return;
    }
    ImageLoadCache::invalidate(op == QStringLiteral("fileCopy") ? QStringList{target} : QStringList{source, target});
    if (op != QStringLiteral("fileCopy")) {
        history_.updateSources([&](ImageDocument &d) { d.path = target; });
        document_.path = target;
        if (result.sourceUnchanged) {
            applySource(document_, result.target);
            history_.updateSources([&](ImageDocument &entry) { applySource(entry, result.target); });
        } else
            reconcileFilePath();
        updateStatus();
    }
    refreshFiles(true);
    if (!result.operation.error.isEmpty()) showError(result.operation.error);
    if (!result.operation.warning.isEmpty())
        QMessageBox::warning(this, QStringLiteral("üxzView"), localized(result.operation.warning));
}
} // namespace ix
