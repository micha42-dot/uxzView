#include "core/image_storage.h"
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 IxView contributors
#include "main_window.h"
#include "core/image_geometry.h"
#include "menu_support.h"
#include "worker_wait.h"
#include "image_file_dialog.h"
#include "file_navigation.h"
#include "view_fit_options.h"
#include "extension_dialog.h"
#include "action_search.h"
#include "appearance.h"
#include "interface_language.h"
#include "crop_ratios.h"
#include "core/file_operations.h"
#include "core/directory_index_service.h"
#include "core/image_catalog.h"
#include "core/image_loading.h"
#include "core/jpeg_transform.h"
#include "core/localization.h"
#include "core/plugin_store.h"
#include "core/preview_service.h"
#include "core/processing.h"
#include "core/rotation.h"
#include "core/selection.h"
#include "dialogs.h"
#include "icons.h"
#include "library_dialog.h"
#include "pipeline_dialog.h"
#include "platform_support.h"
#include "preview_strip.h"
#include "resize_dialog.h"
#include "rotation_dialog.h"
#include "settings_dialog.h"
#include "tool_dialog.h"
#include <QCollator>
#include <QColorSpace>
#include <QDebug>
#include <QElapsedTimer>
#include <QScopeGuard>
#include <QtConcurrent>
#include <QtPrintSupport>
#include <QtWidgets>
#include <cmath>
#include <utility>
#include <stdexcept>
namespace ix {
namespace {
class ZoomComboBox final : public QComboBox {
  public:
    using QComboBox::QComboBox;
  protected:
    void paintEvent(QPaintEvent *event) override {
        QComboBox::paintEvent(event);
        QStyleOptionComboBox option;
        initStyleOption(&option);
        const auto arrow = style()->subControlRect(QStyle::CC_ComboBox, &option,
                                                   QStyle::SC_ComboBoxArrow, this);
        if (arrow.isEmpty()) return;
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(palette().color(isEnabled() ? QPalette::Active : QPalette::Disabled,
                                            QPalette::Text), 1.25, Qt::SolidLine,
                            Qt::RoundCap, Qt::RoundJoin));
        const QPointF center = arrow.center();
        painter.drawPolyline(QPolygonF{center + QPointF(-3, -1.5), center + QPointF(0, 1.5),
                                       center + QPointF(3, -1.5)});
    }
};
void updateRecentSetting(QSettings &settings, const QString &key, const QString &path) {
    const auto setting = QStringLiteral("files/") + key;
    const auto previous = settings.value(setting).toStringList();
    auto list = previous;
    list.removeAll(path);
    list.prepend(path);
    while (list.size() > 15)
        list.removeLast();
    if (list != previous)
        settings.setValue(setting, list);
}
QKeySequence shortcut(QString s) {
    s.replace(QStringLiteral("Strg"), QStringLiteral("Ctrl"));
    s.replace(QStringLiteral("Entf"), QStringLiteral("Del"));
    s.replace(QStringLiteral("Eingabetaste"), QStringLiteral("Return"));
    s.replace(QStringLiteral("Leertaste"), QStringLiteral("Space"));
    s.replace(QStringLiteral("Rücktaste"), QStringLiteral("Backspace"));
    s.replace(QStringLiteral("Pos1"), QStringLiteral("Home"));
    s.replace(QStringLiteral("Ende"), QStringLiteral("End"));
    return QKeySequence::fromString(s, QKeySequence::PortableText);
}
const QSet<QString> globalCommands{QStringLiteral("open"),           QStringLiteral("paste"),
                                   QStringLiteral("clearClipboard"), QStringLiteral("new"),
                                   QStringLiteral("exit"),           QStringLiteral("settings"),
                                   QStringLiteral("toolbarSettings"), QStringLiteral("fullscreenSettings"),
                                   QStringLiteral("minimize"),       QStringLiteral("onTop"),
                                   QStringLiteral("statusbar"),      QStringLiteral("toolbar"),
                                   QStringLiteral("menubar"),        QStringLiteral("titlebar"),
                                   QStringLiteral("batch"),          QStringLiteral("find"),
                                   QStringLiteral("thumbnails"),     QStringLiteral("slideshowDialog"),
                                   QStringLiteral("capture"),        QStringLiteral("refresh")};
const QSet<QString> pathCommands{QStringLiteral("reopen"),   QStringLiteral("rename"), QStringLiteral("move"),
                                 QStringLiteral("fileCopy"), QStringLiteral("delete"), QStringLiteral("hex"),
                                 QStringLiteral("hotfolder")};
const QSet<QString> selectionCommands{QStringLiteral("cut"),    QStringLiteral("cutOutside"),
                                      QStringLiteral("crop"),   QStringLiteral("saveSelection"),
                                      QStringLiteral("redEye"), QStringLiteral("jpegCrop")};
const QSet<QString> checks{
    QStringLiteral("grid"),      QStringLiteral("onTop"),          QStringLiteral("statusbar"),
    QStringLiteral("toolbar"),   QStringLiteral("menubar"),        QStringLiteral("titlebar"),
    QStringLiteral("lockZoom"),  QStringLiteral("lockScroll"),     QStringLiteral("smooth"),
    QStringLiteral("smoothFit"), QStringLiteral("center"),         QStringLiteral("sharpenDisplay"),
    QStringLiteral("hotfolder"), QStringLiteral("invertSelection")};
} // namespace
MainWindow::MainWindow(QWidget *p, QString cacheRoot)
    : QMainWindow(p), cacheRoot_(std::move(cacheRoot)),
      directoryIndex_(new DirectoryIndexService(this)), zoom_(nullptr) {
    setObjectName(QStringLiteral("mainWindow"));
    QElapsedTimer subTimer;
    const bool subProfile = qEnvironmentVariableIntValue("IX_PROFILE_IMAGE_LOAD") != 0;
    if (subProfile) subTimer.start();
    qint64 subMark = 0;
    auto subStage = [&](const char *name) {
        if (!subProfile) return;
        const auto now = subTimer.nsecsElapsed();
        qWarning("ix-sub %s %.2f ms", name, (now - subMark) / 1e6);
        subMark = now;
    };

    setLocale(uiLocale());
    setWindowTitle(QStringLiteral("üxzView"));
    setAcceptDrops(true);
    resize(980, 662);
    view_ = new ImageView(this);
    auto *center = new QWidget(this);
    auto *centerLayout = new QVBoxLayout(center);
    centerLayout->setContentsMargins(0, 0, 0, 0);
    centerLayout->setSpacing(0);
    centerLayout->addWidget(view_, 1);
    setCentralWidget(center);
    subStage("before-menus");
    buildMenus();
    subStage("after-buildMenus");
    buildToolbar();
    subStage("after-buildToolbar");
    buildExtraFeatures();
    subStage("after-buildExtraFeatures");
    for (int i = 0; i < 6; ++i) {
        auto *label = new QLabel;
        if (i == 4)
            label->setObjectName(QStringLiteral("sourceModifiedStatus"));
        label->setFrameStyle(QFrame::NoFrame);
        label->setMargin(2);
        statusBar()->addWidget(label, i == 0 ? 3 : 2);
        status_.append(label);
    }
    statusBar()->setSizeGripEnabled(true);
    subStage("after-statusbar");
    connect(view_, &ImageView::zoomChanged, this, [this](double value) {
        view_->setSmooth(view_->fit() == ImageView::Fit::Original ? smoothZoom_ : smoothFit_);
        QSignalBlocker blocker(zoom_);
        QSignalBlocker editorBlocker(zoom_->lineEdit());
        zoom_->setEditText(QString::number(value * 100, 'f', 1));
        zoomEdited_ = false;
        zoom_->lineEdit()->setModified(false);
        updateStatus();
        if (toolbar_)
            refreshState();
    });
    connect(view_, &ImageView::selectionChanged, this, [this, hadSelection = false](QRect selection) mutable {
        const bool selected = !selection.isEmpty();
        if (selected) lastSelection_ = selection;
        if (selected != hadSelection) {
            hadSelection = selected;
            refreshState();
        }
        updateSelectionStatus();
    });
    connect(view_, &ImageView::navigate, this, &MainWindow::navigate);
    connect(view_, &ImageView::commandRequested, this, &MainWindow::dispatch);
    connect(view_, &ImageView::colorPicked, this, [this](QPoint position) {
        // The picker owns the click: picking ends the mode in both cases, and
        // only a real pixel opens the dialog. (-1, -1) is the cancel signal for
        // right-click, drags and clicks outside the image.
        view_->setColorPicking(false);
        updateStatus();
        if (position.x() < 0 || document_.empty())
            return;
        colorPickerDialog(this, document_.pixels, position);
    });
    connect(view_, &ImageView::pageRequested, this, [this](int direction) {
        if (activity_.busy()) {
            showBusyHint(true);
            return;
        }
        if (document_.pageCount > 1)
            page(direction);
        else
            navigate(direction);
    });
    connect(view_, &ImageView::toggleFullscreen, this, &MainWindow::fullscreen);
    connect(view_, &ImageView::zoomToggleRequested, this, [this](QPointF viewportPosition) {
        // Interactive elements never reach this signal: the view only emits it
        // for a plain left double click inside the image.
        if (document_.empty())
            return;
        if (doubleClickMode(QSettings().value(QStringLiteral("controls/doubleClick"), 0).toInt()) !=
            DoubleClickAction::Zoom) {
            fullscreen();
            return;
        }
        if (activity_.busy())
            return;
        toggleZoomAt(viewportPosition);
    });
    connect(QApplication::clipboard(), &QClipboard::dataChanged, this, &MainWindow::refreshState);
    connect(&worker_, &QFutureWatcherBase::finished, this, [this] {
        activity_.finish();
        setCursor(Qt::ArrowCursor);
        auto r = worker_.future().takeResult();
        auto request = std::exchange(activeOpen_, std::nullopt);
        const auto cancelled = std::exchange(loadCancelled_, {});
        if (deferredOpen_) QTimer::singleShot(0, this, &MainWindow::deliverDeferredOpen);
        if (cancelled && cancelled->load()) {
            // Only loads over an unmodified static document, without a shown
            // RAW preview, can be superseded. Keep document, display and history.
            rawPreviewShown_ = false;
            refreshState();
            return;
        }
        if (rawPreviewShown_ && !r.error.isEmpty())
            view_->setImage(document_.pixels);
        rawPreviewShown_ = false;
        if (!r.error.isEmpty()) {
            if (request) {
                handleLoadFailure(r.error, std::move(*request));
                return;
            }
            pendingNavigation_ = 0;
            showError(r.error);
            slideshow_.stop();
            stopAnimation();
            refreshState();
            return;
        }
        if (workMode_ == WorkMode::Selection) {
            view_->setSelection(r.selection.value_or(QRect()));
            refreshState();
            return;
        }
        if (workMode_ == WorkMode::Edit) {
            history_.recordEdit(document_, view_->selection());
        }
        if (workMode_ == WorkMode::Undo) {
            history_.commit(DocumentHistory::Direction::Undo, document_, view_->selection());
        } else if (workMode_ == WorkMode::Redo) {
            history_.commit(DocumentHistory::Direction::Redo, document_, view_->selection());
        }
        auto selection = view_->selection();
        bool preserveSelection = (workMode_ == WorkMode::Edit || workMode_ == WorkMode::Display) &&
                                 r.document.pixels.size() == document_.pixels.size();
        installDocument(std::move(r.document), std::move(r.display), workMode_ == WorkMode::Load);
        if (r.selection.has_value())
            view_->setSelection(*r.selection);
        else if (preserveSelection)
            view_->setSelection(selection);
        refreshState();
        if (pendingNavigation_ != 0 && !deferredOpen_) {
            // Keep the steps cancellable until delivery: a newer explicit open
            // clears them; another arrow press can still accumulate them.
            QTimer::singleShot(0, this, [this] {
                if (!deferredOpen_ && pendingNavigation_ != 0)
                    navigate(std::exchange(pendingNavigation_, 0));
            });
        }
        // Warm the neighbour while the user studies the current image.
        schedulePrefetch();
    });
    connect(&slideshow_.timer(), &QTimer::timeout, this, &MainWindow::advanceSlideshow);
    animationTimer_.setParent(this);
    animationTimer_.setObjectName(QStringLiteral("animationTimer"));
    animationTimer_.setSingleShot(true);
    animationTimer_.setTimerType(Qt::PreciseTimer);
    gifPool_.setMaxThreadCount(1);
    connect(&animationTimer_, &QTimer::timeout, this, &MainWindow::advanceAnimation);
    connect(&hotfolder_, &QFileSystemWatcher::directoryChanged, this, [this] { directoryDebounce_.start(); });
    directoryDebounce_.setSingleShot(true);
    directoryDebounce_.setInterval(180);
    connect(&directoryWatcher_, &QFileSystemWatcher::directoryChanged, this,
            [this] { directoryDebounce_.start(); });
    connect(&directoryDebounce_, &QTimer::timeout, this, [this] { refreshFiles(true); });
    connect(directoryIndex_, &DirectoryIndexService::failed, this, [this](const QString &error) {
        pendingNavigation_ = 0;
        indexReady_ = true;
        showError(error);
    });
    connect(directoryIndex_, &DirectoryIndexService::ready, this, [this](DirectorySnapshot snapshot) {
        QString current =
            !watchedFolder_.isEmpty() ? watchedFolder_ : QFileInfo(document_.path).absolutePath();
        if (document_.path.isEmpty() && watchedFolder_.isEmpty())
            return;
        if (snapshot.directory != current)
            return;
        indexReady_ = true;
        files_ = std::move(snapshot.files);
        filePositions_ = std::move(snapshot.positions);
        fileIndex_ = filePositions_.value(document_.path, -1);
        updatePreviews();
        updateStatus();
        refreshState();
        if (!watchedFolder_.isEmpty() && !deferredOpen_ && pendingNavigation_ == 0 && !activity_.busy() && !QApplication::activeModalWidget() &&
            !document_.modified && !snapshot.latest.isEmpty() && snapshot.latest != document_.path) {
            openFolderPath(snapshot.latest, true, false);
            return;
        }
        if (!activity_.busy() && pendingNavigation_) {
            int step = std::exchange(pendingNavigation_, 0);
            navigate(step);
        }
        // The listing is now known: speculation can start for the first time.
        schedulePrefetch();
    });
    deferredOpenTimer_.setSingleShot(true);
    deferredOpenTimer_.setInterval(50);
    connect(&deferredOpenTimer_, &QTimer::timeout, this, &MainWindow::deliverDeferredOpen);
    busyHintTimer_.setSingleShot(true);
    busyHintTimer_.setInterval(2000);
    connect(&busyHintTimer_, &QTimer::timeout, this, [this] { syncBusyHint(); });
    // Speculation runs on its own single low-priority thread so it can never
    // compete with the image the user is waiting for.
    prefetchPool_.setMaxThreadCount(1);
    prefetchPool_.setExpiryTimeout(10000);
    prefetchPool_.setThreadPriority(QThread::LowPriority);
    // Animation frames and thumbnail transitions finish within one or two frames.
    // Deferring the first appearance keeps the message area from blinking at
    // playback rate while long transactions still announce themselves.
    busyHintDelay_.setSingleShot(true);
    busyHintDelay_.setInterval(120);
    connect(&busyHintDelay_, &QTimer::timeout, this, [this] {
        // Passive overlay for all phases except Saving: while saving, the
        // image information stays put (only an explicit refusal may flash).
        if (activity_.busy() && !busyHintTimer_.isActive() &&
            activity_.phase() != DocumentActivity::Phase::Saving)
            statusBar()->showMessage(pendingBusyText_.isEmpty() ? busyHint() : pendingBusyText_, 0);
    });
    QSettings settings;
    if (settings.value(QStringLiteral("window/rememberGeometry"), true).toBool())
        restoreGeometry(settings.value(QStringLiteral("window/geometry")).toByteArray());
    // Old settings may contain a temporary fullscreen state. Restore the
    // ordinary window first so fullscreen always goes through fullscreen().
    setWindowState(windowState() & ~Qt::WindowFullScreen);
    deferToolbarIcons_ = true;
    applySettings(true);
    refreshToolbarIcons();
    refreshState();
    updateStatus();
    QTimer::singleShot(150, this, &MainWindow::warmSaveUi);
}
MainWindow::~MainWindow() {
    discardGif();
    gifPool_.waitForDone();
    // Workers capture value inputs and only queue GUI delivery. Join before
    // member/child destruction so no preview callback can outlive this owner.
    disconnect(&worker_, nullptr, this, nullptr);
    if (loadCancelled_) loadCancelled_->store(true);
    worker_.waitForFinished();
    // Speculative decodes only touch the shared cache, but they must not keep
    // running while the cache and the registry are destroyed.
    if (prefetchCancel_) prefetchCancel_->store(true);
    prefetchPool_.waitForDone();
    // Let the codec probe finish before application teardown.
    saveFormatsWarmup_.waitForFinished();
    jpegWarmup_.waitForFinished();
}
void MainWindow::deliverDeferredOpen() {
    if (!deferredOpen_) return;
    if (activity_.busy() || QApplication::activeModalWidget()) {
        deferredOpenTimer_.start();
        return;
    }
    deferredOpenTimer_.stop();
    auto request = std::exchange(deferredOpen_, std::nullopt);
    openRequested(std::move(*request));
}
QStringList MainWindow::implementedCommands() const {
    QStringList result;
    for (auto it = actions_.begin(); it != actions_.end(); ++it)
        result << it.key();
    return result;
}
void MainWindow::buildMenus() {
    // Keep the verified reference ordering inside the window on every desktop.
    auto *bar = menuBar();
    bar->setNativeMenuBar(false);
    QFile file(QStringLiteral(":/menus.de.json"));
    if (!file.open(QIODevice::ReadOnly))
        qFatal("Menu resource missing");
    menuData_ = QJsonDocument::fromJson(file.readAll()).object();
    for (auto value : menuData_.value(QStringLiteral("menus")).toArray()) {
        auto object = value.toObject();
        if (!QStringList{QStringLiteral("datei"), QStringLiteral("bearbeiten"), QStringLiteral("bild"),
                         QStringLiteral("optionen"), QStringLiteral("ansicht")}
                 .contains(object.value(QStringLiteral("id")).toString()))
            continue;
        auto *menu = new QMenu(bar);
        bindUiText(menu, "title", object.value(QStringLiteral("label")).toString());
        menu->setObjectName(object.value(QStringLiteral("id")).toString());
        populateMenu(menu, object);
        bar->addMenu(menu);
    }
    auto *help = new QMenu(bar);
    bindUiText(help, "title", QStringLiteral("&Hilfe"));
    auto *formats = help->addAction(QString());
    bindUiText(formats, "text", QStringLiteral("Verfügbare Bildformate..."));
    connect(formats, &QAction::triggered, this, [this] { formatDialog(this, registry_); });
    auto *keys = help->addAction(QString());
    bindUiText(keys, "text", QStringLiteral("Tastenkürzel..."));
    keys->setObjectName(QStringLiteral("keyboardHelp"));
    keys->setShortcut(QKeySequence(Qt::Key_F1));
    addAction(keys);
    connect(keys, &QAction::triggered, this, &MainWindow::showKeyboardHelp);
    auto *about = help->addAction(QString());
    bindUiText(about, "text", QStringLiteral("Über üxzView..."));
    about->setObjectName(QStringLiteral("about"));
    about->setShortcut(QKeySequence(Qt::Key_A));
    addAction(about);
    connect(about, &QAction::triggered, this, [this] {
        const auto source = QStringLiteral(
                "üxzView %1\n\nEntwickler: Michael Förtsch\n\nDieses Programm entstand mit Hilfe von Codex, "
                "Cline, Claude und Kimi K3.\n\nVon IrfanView und nomacs inspiriert.\n\nQuellcode: "
                "GPL-3.0-or-later.\nQt und "
                "Bibliotheken: siehe Lizenzinformationen im Programmverzeichnis.");
        const auto version = QCoreApplication::applicationVersion();
        const auto text = localized(source).arg(version);
        const auto bindAbout = [this, source, version, text] {
            for (auto *box : findChildren<QMessageBox *>())
                if (box->text() == text) {
                    box->setProperty("ixBrandLogo", true);
                    box->setIconPixmap(QGuiApplication::windowIcon().pixmap(QSize(64,64), box->devicePixelRatioF()));
                    bindUiText(box, "windowTitle", QStringLiteral("Über üxzView"));
                    bindUiText(box, "text", source, {}, {}, {version});
                }
        };
        QTimer::singleShot(0, this, bindAbout);
        QMessageBox::about(this, IX_TEXT("Über üxzView"), text);
        // macOS may retain a modeless About box after the static call returns.
        bindAbout();
    });
    bar->addMenu(help);
    QFile bindings(QStringLiteral(":/shortcuts.de.json"));
    if (bindings.open(QIODevice::ReadOnly)) {
        const auto aliases =
            QJsonDocument::fromJson(bindings.readAll()).object().value(QStringLiteral("aliases")).toObject();
        for (auto it = aliases.begin(); it != aliases.end(); ++it) {
            if (auto *action = actions_.value(it.key())) {
                auto keys = action->shortcuts();
                for (auto value : it.value().toArray())
                    keys.append(QKeySequence::fromString(value.toString(), QKeySequence::PortableText));
                action->setShortcuts(keys);
            }
        }
    }
    if (auto *menu = findChild<QMenu *>(QStringLiteral("anzeige-optionen"))) {
        viewFitActions_ = new QActionGroup(menu);
        viewFitActions_->setObjectName(QStringLiteral("windowFitChoices"));
        viewFitActions_->setExclusive(true);
        for (auto *action : menu->actions())
            if (viewFitOption(action->data().toString())) {
                action->setCheckable(true);
                viewFitActions_->addAction(action);
            }
        connect(menu, &QMenu::aboutToShow, this, &MainWindow::syncFitActions);
        syncFitActions();
    }
}
void MainWindow::showKeyboardHelp() {
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("keyboardHelpDialog"));
    dialog.setWindowTitle(IX_TEXT("üxzView - Tastenkürzel und Maus"));
    dialog.resize(820, 540);
    auto *layout = new QVBoxLayout(&dialog);
    auto *table = new QTableWidget(0, 3);
    table->setObjectName(QStringLiteral("shortcutTable"));
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setHorizontalHeaderLabels({IX_TEXT("Taste / Maus"), IX_TEXT("Aktion"), IX_TEXT("Kontext")});
    auto row = [table](QString key, QString action, QString context) {
        int n = table->rowCount();
        table->insertRow(n);
        table->setItem(n, 0, new QTableWidgetItem(key));
        table->setItem(n, 1, new QTableWidgetItem(action));
        table->setItem(n, 2, new QTableWidgetItem(context));
    };
    for (auto *action : actions_) {
        if (action->objectName() == QStringLiteral("exit")) {
            row(QStringLiteral("Esc"), action->text().section(QLatin1Char('\t'), 0, 0),
                IX_TEXT("Vollbild beenden; sonst Fenster schließen"));
            continue;
        }
        QStringList keys;
        for (auto key : action->shortcuts())
            keys.append(key.toString(QKeySequence::NativeText));
        if (!keys.isEmpty())
            row(keys.join(QStringLiteral(", ")), action->text(), IX_TEXT("Hauptfenster"));
    }
    QFile file(QStringLiteral(":/shortcuts.de.json"));
    if (file.open(QIODevice::ReadOnly)) {
        auto data = QJsonDocument::fromJson(file.readAll()).object();
        for (auto group : {QStringLiteral("contextKeys"), QStringLiteral("mouse")})
            for (auto item : data.value(group).toArray()) {
                auto o = item.toObject();
                row(localized(o.value(QStringLiteral("key")).toString()),
                    localized(o.value(QStringLiteral("action")).toString()),
                    localized(o.value(QStringLiteral("context")).toString()));
            }
    }
    table->resizeColumnsToContents();
    table->horizontalHeader()->setStretchLastSection(true);
    layout->addWidget(table);
    auto *close = new QDialogButtonBox(QDialogButtonBox::Close);
    layout->addWidget(close);
    connect(close, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    dialog.exec();
}
void MainWindow::populateMenu(QMenu *menu, const QJsonObject &object) {
    bool separator = false;
    for (auto value : object.value(QStringLiteral("items")).toArray()) {
        auto item = value.toObject();
        if (item.value(QStringLiteral("separator")).toBool()) {
            separator = true;
            continue;
        }
        QString cmd = item.value(QStringLiteral("command")).toString(),
                dynamic = item.value(QStringLiteral("dynamic")).toString(),
                submenu = item.value(QStringLiteral("submenu")).toString();
        if (cmd.isEmpty() && dynamic.isEmpty() && submenu.isEmpty())
            continue;
        if (separator && !menu->isEmpty())
            menu->addSeparator();
        separator = false;
        const auto source = item.value(QStringLiteral("label")).toString();
        if (!dynamic.isEmpty()) {
            auto *child = new QMenu(menu);
            child->setObjectName(dynamic);
            bindUiText(child, "title", source);
            menu->addMenu(child);
            connect(child, &QMenu::aboutToShow, this, [this, child, dynamic, previous = QStringList{}]() mutable {
                menuSettings_.sync();
                const auto paths = menuSettings_.value(QStringLiteral("files/") + dynamic).toStringList();
                if (paths != previous) {
                    recentMenu(child, paths);
                    previous = paths;
                }
            });
            continue;
        }
        if (!submenu.isEmpty()) {
            for (auto m : menuData_.value(QStringLiteral("menus")).toArray())
                if (m.toObject().value(QStringLiteral("id")).toString() == submenu) {
                    auto *child = new QMenu(menu);
                    bindUiText(child, "title", source);
                    menu->addMenu(child);
                    child->setObjectName(submenu);
                    populateMenu(child, m.toObject());
                }
            continue;
        }
        QAction *action = new QAction(this);
        bindUiText(action, "text", source, cmd == QStringLiteral("exit") ? QStringLiteral("\tEsc") : QString());
        if (cmd == QStringLiteral("cropAspect")) {
            auto *ratios = new QMenu(menu);
            bindUiText(ratios, "title", source);
            ratios->setObjectName(QStringLiteral("cropAspectMenu"));
            action->setMenu(ratios);
            connect(ratios, &QMenu::aboutToShow, this, [this, ratios, previous = QStringList{}]() mutable {
                menuSettings_.sync();
                const auto custom = menuSettings_.value(QStringLiteral("crop/customRatios")).toStringList();
                if (ratios->isEmpty() || custom != previous) {
                    populateCropMenu(ratios, custom);
                    previous = custom;
                }
                const auto current = view_->selectionAspectRatio();
                const bool enabled = !activity_.busy() && !document_.empty();
                for (auto *action : ratios->actions()) {
                    if (!action->isCheckable()) continue;
                    const auto ratio = action->property("cropRatio").toSize();
                    action->setChecked(current.isValid() &&
                        qint64(ratio.width()) * current.height() == qint64(ratio.height()) * current.width());
                    action->setEnabled(enabled);
                }
            });
        }
        {
            action->setObjectName(cmd);
            if (item.contains(QStringLiteral("originalId")))
                action->setProperty("referenceId", item.value(QStringLiteral("originalId")).toInt());
            action->setData(cmd);
            QString key = item.value(QStringLiteral("shortcut")).toString();
            if (!key.isEmpty() && cmd != QStringLiteral("exit"))
                action->setShortcut(shortcut(key));
            if (cmd == QStringLiteral("fullscreen"))
                action->setAutoRepeat(false);
            if (checks.contains(cmd))
                action->setCheckable(true);
            connect(action, &QAction::triggered, this, [this, action, cmd] {
                if (activity_.busy() || QApplication::activeModalWidget()) {
                    // QAction toggles before emitting triggered. A command that
                    // is blocked during loading must retain its prior checkmark.
                    if (viewFitActions_ && action->actionGroup() == viewFitActions_)
                        syncFitActions();
                    else if (action->isCheckable())
                        action->setChecked(!action->isChecked());
                    showBusyHint(true);
                    return;
                }
                dispatch(cmd);
            });
            if (!actions_.contains(cmd))
                actions_.insert(cmd, action);
            addAction(action);
        }
        menu->addAction(action);
    }
}
void MainWindow::populateCropMenu(QMenu *menu, const QStringList &customRatios) {
    menu->clear();
    auto choose = [this](QSize ratio) {
        if (activity_.busy() || document_.empty())
            return;
        invertedSelection_ = false;
        if (auto *invert = actions_.value(QStringLiteral("invertSelection")))
            invert->setChecked(false);
        view_->setSelectionAspectRatio(ratio);
        view_->setFocus();
    };
    auto add = [this, menu, choose](const QString &label, QSize ratio) {
        auto *action = menu->addAction(label);
        action->setCheckable(true);
        action->setProperty("cropRatio", ratio);
        connect(action, &QAction::triggered, this, [choose, ratio] { choose(ratio); });
    };
    auto ratios = standardCropRatios();
    QStringList custom;
    if (parseCropRatios(customRatios.join(QLatin1Char('\n')), custom))
        for (const auto &label : custom) {
            auto ratio = cropRatioSize(label);
            bool duplicate = false;
            for (const auto &existing : ratios)
                duplicate |= qint64(existing.width()) * ratio.height() == qint64(existing.height()) * ratio.width();
            if (!duplicate)
                ratios.append(ratio);
        }
    for (const auto &ratio : ratios)
        add(cropRatioLabel(ratio), ratio);
    menu->addSeparator();
    auto *settings = menu->addAction(QString());
    bindUiText(settings, "text", QStringLiteral("Eigene Seitenverhältnisse …"));
    connect(settings, &QAction::triggered, this, [this] { dispatch(QStringLiteral("cropSettings")); });
}
void MainWindow::buildToolbar() {
    toolbar_ = addToolBar(QStringLiteral("Symbolleiste"));
    bindUiText(toolbar_, "windowTitle", QStringLiteral("Symbolleiste"));
    toolbar_->setObjectName(QStringLiteral("mainToolbar"));
    toolbar_->setMovable(false);
    toolbar_->setFloatable(false);
    toolbar_->setIconSize({24, 24});
    auto add = [&](const QString &cmd, const QString &icon, const QString &description) {
        auto *action = actions_.value(cmd);
        if (!action)
            return;
        action->setProperty("ixIcon", icon);
        action->setIcon(uiIcon(icon, palette()));
        toolbar_->addAction(action);
        bindToolbarDescription(toolbar_, action, description);
    };
    add(QStringLiteral("open"), QStringLiteral("open"), QStringLiteral("Bilddatei öffnen"));
    add(QStringLiteral("slideshowDialog"), QStringLiteral("slideshow"), QStringLiteral("Diashow starten"));
    add(QStringLiteral("saveAs"), QStringLiteral("save"), QStringLiteral("Bild unter neuem Namen speichern"));
    add(QStringLiteral("print"), QStringLiteral("print"), QStringLiteral("Bild drucken"));
    add(QStringLiteral("delete"), QStringLiteral("trash"),
        QStringLiteral("Datei in den Systempapierkorb verschieben"));
    toolbar_->addSeparator();
    add(QStringLiteral("cut"), QStringLiteral("cut"), QStringLiteral("Markierten Bereich ausschneiden"));
    add(QStringLiteral("copy"), QStringLiteral("copy"), QStringLiteral("Bild oder Markierung kopieren"));
    add(QStringLiteral("paste"), QStringLiteral("paste"), QStringLiteral("Bild aus der Zwischenablage einfügen"));
    add(QStringLiteral("undo"), QStringLiteral("undo"), QStringLiteral("Letzte Bildbearbeitung rückgängig machen"));
    add(QStringLiteral("info"), QStringLiteral("image-info"),
        QStringLiteral("Bildinformationen und Metadaten anzeigen"));
    toolbar_->addSeparator();
    add(QStringLiteral("zoomOut"), QStringLiteral("zoom-out"), QStringLiteral("Verkleinern (herauszoomen)"));
    zoom_ = new ZoomComboBox;
    zoom_->setObjectName(QStringLiteral("zoom"));
    bindUiText(zoom_, "accessibleName", QStringLiteral("Zoom"));
    zoom_->setEditable(true);
    bindUiText(zoom_->lineEdit(), "accessibleName", QStringLiteral("Zoom"));
    zoom_->lineEdit()->installEventFilter(this);
    zoom_->setFixedWidth(66);
    zoom_->addItems({QStringLiteral("10"), QStringLiteral("25"), QStringLiteral("50"), QStringLiteral("75"),
                     QStringLiteral("100"), QStringLiteral("150"), QStringLiteral("200"),
                     QStringLiteral("400")});
    zoom_->setEditText(QStringLiteral("100.0"));
    toolbar_->addWidget(zoom_);
    // QComboBox completion can reset QLineEdit::isModified() while the user
    // types a preset. Track user edits independently of programmatic display.
    connect(zoom_->lineEdit(), &QLineEdit::textEdited, this, [this] { zoomEdited_ = true; });
    connect(zoom_->lineEdit(), &QLineEdit::editingFinished, this, &MainWindow::commitZoomEdit);
    connect(zoom_, &QComboBox::activated, this, [this] {
        if (!activity_.busy())
            view_->setZoom(zoom_->currentText().toDouble() / 100);
    });
    add(QStringLiteral("zoomIn"), QStringLiteral("zoom-in"), QStringLiteral("Vergrößern (hineinzoomen)"));
    toolbar_->addSeparator();
    add(QStringLiteral("previous"), QStringLiteral("previous-image"), QStringLiteral("Vorheriges Bild öffnen"));
    add(QStringLiteral("next"), QStringLiteral("next-image"), QStringLiteral("Nächstes Bild öffnen"));
    auto *prev =
        toolbar_->addAction(uiIcon(QStringLiteral("previous-page"), palette()), QStringLiteral("Vorherige Seite"));
    prev->setObjectName(QStringLiteral("previousPage"));
    bindUiText(prev, "text", QStringLiteral("Vorherige Seite"));
    prev->setProperty("ixIcon", QStringLiteral("previous-page"));
    bindUiText(prev, "toolTip", QStringLiteral("Vorherige Seite innerhalb der mehrseitigen Datei"));
    connect(prev, &QAction::triggered, this, [this] { page(-1); });
    auto *next =
        toolbar_->addAction(uiIcon(QStringLiteral("next-page"), palette()), QStringLiteral("Nächste Seite"));
    next->setObjectName(QStringLiteral("nextPage"));
    bindUiText(next, "text", QStringLiteral("Nächste Seite"));
    next->setProperty("ixIcon", QStringLiteral("next-page"));
    bindUiText(next, "toolTip", QStringLiteral("Nächste Seite innerhalb der mehrseitigen Datei"));
    connect(next, &QAction::triggered, this, [this] { page(1); });
    toolbar_->addSeparator();
    add(QStringLiteral("settings"), QStringLiteral("settings"), QStringLiteral("Einstellungen öffnen"));
}
bool MainWindow::isRemovalPlaceholder() const {
    return !removedDocumentPath_.isEmpty() && document_.path == removedDocumentPath_ &&
           document_.pixels.isNull();
}
void MainWindow::reconcileFilePath(const BatchFileChanges &changes) {
    if (document_.path.isEmpty())
        return;
    // A deleted document keeps its path on purpose (black state). Reconciling it
    // would clear the path and mark it modified, which would then ask for unsaved
    // changes on a file the user only removed from disk; the next navigation
    // resolves the folder state instead.
    if (isRemovalPlaceholder())
        return;
    QString resolved = changes.resolve(document_.path);
    if (!QFileInfo::exists(resolved)) resolved.clear();
    const auto revision = resolved.isEmpty() ? QString() : imageFileKey(resolved);
    const auto relocation = changes.relocation(document_.path);
    if (!resolved.isEmpty() && relocation && !relocation->sourceRevision.isEmpty() &&
        relocation->sourceRevision == document_.sourceRevision && relocation->targetRevision == revision) {
        const QFileInfo file(resolved);
        const auto updateSource = [&](ImageDocument &entry) {
            entry.path = resolved;
            entry.sourceRevision = revision;
            entry.sourceModified = file.lastModified();
            entry.fileBytes = file.size();
        };
        updateSource(document_);
        history_.updateSources(updateSource);
        updateStatus();
        refreshState();
        return;
    }
    if (resolved == document_.path && revision == document_.sourceRevision)
        return;
    const auto before = document_.path;
    document_.path = resolved;
    history_.updateSources([&](ImageDocument &entry) {
        entry.path = resolved;
        entry.modified = true;
    });
    if (resolved.isEmpty()) {
        document_.modified = true;
        document_.sourceRevision.clear();
    } else {
        if (!document_.modified) {
            // A failed reload must leave the older pixels explicitly dirty.
            document_.modified = true;
            updateStatus();
            ImageLoadCache::invalidate({before, resolved});
            openPath(resolved, 0, false);
            return;
        }
        stopAnimation();
        QMessageBox::warning(this, IX_TEXT("Datei auf Datenträger geändert"),
                             IX_TEXT("Die Datei wurde auf dem Datenträger geändert. Ihre ungespeicherten "
                                     "Änderungen bleiben erhalten. Verwenden Sie Speichern unter oder "
                                     "laden Sie die Datei neu."));
    }
    updateStatus();
    refreshState();
}
void MainWindow::recentMenu(QMenu *menu, const QStringList &paths) {
    menu->clear();
    for (const auto &path : paths) {
        auto label = path;
        auto *a = menu->addAction(label.replace(QLatin1Char('&'), QStringLiteral("&&")));
        connect(a, &QAction::triggered, this, [this, path] { openPath(path); });
    }
}
void MainWindow::buildExtraFeatures() {
    auto *viewMenu = ensureRootMenu(*menuBar(), QStringLiteral("ansicht"), QStringLiteral("&Ansicht"));
    auto *options = ensureRootMenu(*menuBar(), QStringLiteral("optionen"), QStringLiteral("&Optionen"));
    options->setToolTipsVisible(true);
    const auto settingsIndex = options->actions().indexOf(actions_.value(QStringLiteral("settings")));
    auto *anchor = options->actions().value(settingsIndex + 1);
    auto shortcutPage = [this, options, anchor](const QString &title, const QString &command) {
        auto *action = new QAction(options);
        action->setObjectName(command);
        bindUiText(action, "text", title);
        options->insertAction(anchor, action);
        connect(action, &QAction::triggered, this, [this, command] { dispatch(command); });
    };
    shortcutPage(QStringLiteral("Sprache ändern..."), QStringLiteral("languageSettings"));
    shortcutPage(QStringLiteral("Leistung und Speicher …"), QStringLiteral("performanceSettings"));
    if (auto *keys = findChild<QAction *>(QStringLiteral("keyboardHelp")))
        options->insertAction(anchor, keys);
    connect(options, &QMenu::aboutToShow, this, [this] {
        if (auto *action = actions_.value(QStringLiteral("animation")); action && document_.animated)
            action->setText(animationEnded_ ? IX_TEXT("Animation neu starten")
                            : animationPlaying_ && document_.animated ? IX_TEXT("Animation pausieren")
                                                                       : IX_TEXT("Animation fortsetzen"));
    });
    auto *fileMenu = ensureRootMenu(*menuBar(), QStringLiteral("datei"), QStringLiteral("&Datei"));
    auto *displayOptions = viewMenu->findChild<QMenu *>(QStringLiteral("anzeige-optionen"));
    auto *info = new QAction(viewMenu);
    bindUiText(info, "text", QStringLiteral("Informationen anzeigen (Vollbildmodus)"));
    info->setObjectName(QStringLiteral("fullscreenInfoOptions"));
    const int displayIndex = displayOptions ? viewMenu->actions().indexOf(displayOptions->menuAction()) : -1;
    viewMenu->insertAction(viewMenu->actions().value(displayIndex + 1), info);
    connect(info, &QAction::triggered, this, [this] {
        if (fullscreenInfoDialog(this)) {
            fullscreenInfo_ = fullscreenInfoOptions();
            updateStatus();
        }
    });
    auto *before = actions_.value(QStringLiteral("fullscreen"));
    auto *strip = new QAction(viewMenu);
    bindUiText(strip, "text", QStringLiteral("Vorschaubilderleiste"));
    viewMenu->insertSeparator(before);
    viewMenu->insertAction(before, strip);
    viewMenu->insertSeparator(before);
    strip->setObjectName(QStringLiteral("previewStripToggle"));
    strip->setCheckable(true);
    connect(strip, &QAction::toggled, this, [this](bool enabled) {
        QSettings().setValue(QStringLiteral("view/previewStrip"), enabled);
        if (enabled && !previewStrip_) {
            previewStrip_ = new PreviewStrip(this);
            centralWidget()->layout()->addWidget(previewStrip_);
            connect(previewStrip_, &PreviewStrip::openRequested, this,
                    [this](const QString &path) { openPath(path); });
        }
        if (previewStrip_) {
            previewStrip_->setVisible(enabled && !isFullScreen());
            if (enabled) {
                previewStrip_->applySettings();
                updatePreviews();
            } else
                previewStrip_->stop();
        }
    });
    auto *about = findChild<QAction *>(QStringLiteral("about"));
    about->setProperty("ixIcon", QStringLiteral("about"));
    about->setIcon(uiIcon(QStringLiteral("about"), palette()));
    bindUiText(about, "toolTip", QStringLiteral("Über üxzView (A)"));
    toolbar_->addAction(about);
    auto *search = new QAction(viewMenu);
    const auto titleIndex = viewMenu->actions().indexOf(actions_.value(QStringLiteral("titlebar")));
    viewMenu->insertAction(viewMenu->actions().value(titleIndex + 1), search);
    bindUiText(search, "text", QStringLiteral("Befehlssuche anzeigen"));
    search->setObjectName(QStringLiteral("actionSearchToggle"));
    search->setCheckable(true);
    connect(search, &QAction::toggled, this, [this](bool enabled) {
        QSettings().setValue(QStringLiteral("view/actionSearch"), enabled);
        if (enabled && !actionSearch_) {
            QList<QAction *> commands;
            for (auto *action : actions_)
                commands.append(action);
            for (const auto &name : {QStringLiteral("languageSettings"), QStringLiteral("performanceSettings")})
                if (auto *action = findChild<QAction *>(name)) commands.append(action);
            auto *spacer = new QWidget(toolbar_);
            spacer->setObjectName(QStringLiteral("actionSearchSpacer"));
            spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
            searchSpacerAction_ = toolbar_->addWidget(spacer);
            actionSearch_ = new ActionSearch(commands, toolbar_);
            searchWidgetAction_ = toolbar_->addWidget(actionSearch_);
            connect(actionSearch_, &ActionSearch::finished, view_, [this] { view_->setFocus(); });
        }
        if (searchWidgetAction_) {
            searchSpacerAction_->setVisible(enabled);
            searchWidgetAction_->setVisible(enabled);
        }
    });
    const auto fileActions = fileMenu->actions();
    auto *legacy = new QAction(fileMenu);
    bindUiText(legacy, "text", QStringLiteral("Klassische Stapel-Umbenennung …"));
    legacy->setObjectName(QStringLiteral("legacyBatch"));
    fileMenu->insertAction(fileActions.value(fileActions.indexOf(actions_.value(QStringLiteral("batch"))) + 1),
                           legacy);
    connect(legacy, &QAction::triggered, this, [this] {
        if (activity_.busy())
            return;
        BatchFileChanges changes;
        {
            activity_.begin(DocumentActivity::Phase::Files);
            auto release = qScopeGuard([this] { activity_.finish(); refreshState(); });
            refreshState();
            slideshow_.stop();
            stopAnimation();
            changes = batchDialog(this, document_.empty() || document_.path.isEmpty()
                                            ? QStringList() : QStringList{document_.path});
        }
        ImageLoadCache::invalidate(changes.affectedPaths());
        if (!deferredOpen_) reconcileFilePath(changes);
        refreshFiles(true);
    });
    auto *plugins = options->addAction(IX_TEXT("Erweiterungen verwalten …"));
    bindUiText(plugins, "text", QStringLiteral("Erweiterungen verwalten …"));
    plugins->setObjectName(QStringLiteral("extensionManager"));
    connect(plugins, &QAction::triggered, this, [this] {
        if (activity_.busy()) return;
        activity_.begin(DocumentActivity::Phase::Files);
        auto release = qScopeGuard([this] { activity_.finish(); refreshState(); });
        slideshow_.stop();
        stopAnimation();
        extensionManagerDialog(this);
    });
    auto *tools = ensureRootMenu(*menuBar(), QStringLiteral("bild"), QStringLiteral("B&ild"))
                      ->addMenu(IX_TEXT("Funktionserweiterungen"));
    bindUiText(tools, "title", QStringLiteral("Funktionserweiterungen"));
    for (const auto &entry : {std::pair{QStringLiteral("zxing-cpp"), QStringLiteral("QR-/Barcodes lesen …")},
                              std::pair{QStringLiteral("tesseract-ocr"), QStringLiteral("Text erkennen …")}}) {
        auto *action = tools->addAction(entry.second);
        bindUiText(action, "text", entry.second);
        const auto id = entry.first;
        action->setObjectName(id);
        action->setData(id);
        actions_.insert(id, action);
        addAction(action);
        connect(action, &QAction::triggered, this, [this, id] {
            if (activity_.busy() || document_.empty()) return;
            activity_.begin(DocumentActivity::Phase::Files);
            auto release = qScopeGuard([this] { activity_.finish(); refreshState(); });
            slideshow_.stop();
            stopAnimation();
            refreshState();
            imageToolDialog(this, id, document_.pixels, view_->selection());
        });
    }
    connect(view_, &ImageView::recognitionMenuRequested, this, [this](QPoint position) {
        if (activity_.busy() || document_.empty()) return;
        QMenu menu(this);
        menu.setObjectName(QStringLiteral("imageRecognitionMenu"));
        menu.addAction(actions_.value(QStringLiteral("colorPicker")));
        menu.addSeparator();
        menu.addAction(actions_.value(QStringLiteral("zxing-cpp")));
        menu.addAction(actions_.value(QStringLiteral("tesseract-ocr")));
        menu.exec(position);
    });
    strip->setChecked(QSettings().value(QStringLiteral("view/previewStrip"), false).toBool());
    search->setChecked(QSettings().value(QStringLiteral("view/actionSearch"), false).toBool());
}
void MainWindow::updateRecent(const QString &key, const QString &path) {
    QSettings s;
    updateRecentSetting(s, key, path);
}
void MainWindow::showError(const QString &error) {
    QMessageBox message(QMessageBox::Warning, QStringLiteral("üxzView"), localized(error), QMessageBox::Ok, this);
    message.setTextFormat(Qt::PlainText);
    message.exec();
}
void MainWindow::beginWork(std::function<WorkResult()> fn, WorkMode mode) {
    if (activity_.busy())
        return;
    activity_.begin(mode == WorkMode::Load || mode == WorkMode::Page ? DocumentActivity::Phase::Loading
                                                                     : DocumentActivity::Phase::Editing);
    workMode_ = mode;
    if (!activeOpen_ || !activeOpen_->animationFrame) setCursor(Qt::WaitCursor);
    refreshState();
    worker_.setFuture(QtConcurrent::run([fn = std::move(fn)] {
        try {
            return fn();
        } catch (const std::exception &e) {
            return WorkResult{{}, {}, QString::fromUtf8(e.what())};
        } catch (...) {
            return WorkResult{{}, {}, IX_TEXT("Bildoperation fehlgeschlagen.")};
        }
    }));
}
void MainWindow::openPath(QString path, int pageIndex, bool checkChanges) {
    openRequested({std::move(path), pageIndex, checkChanges});
}
void MainWindow::openRequested(DeferredOpen request) {
    const auto pageIndex = request.page;
    const auto checkChanges = request.checkChanges;
    auto path = request.path;
    // Keep the requested name alive across dialogs and directory-index updates.
    if (path.isEmpty())
        return;
    path = QFileInfo(path).absoluteFilePath();
    request.path = path;
    // A new explicit choice supersedes queued steps from the previous folder.
    // Automatic animation frames (checkChanges=false) must retain those steps.
    if (checkChanges)
        pendingNavigation_ = 0;
    if (activity_.busy() || QApplication::activeModalWidget()) {
        if (request.checkChanges && workMode_ == WorkMode::Load && activity_.workerActive() &&
            !document_.modified && !document_.animated && !rawPreviewShown_ && activeOpen_ && loadCancelled_ &&
            (request.path != activeOpen_->path || request.page != activeOpen_->page))
            loadCancelled_->store(true);
        deferredOpen_ = std::move(request);
        deferredOpenTimer_.start();
        return;
    }
    // Otherwise a previous modal/busy request can fire 50 ms later and replace
    // the image the user has just chosen while the window was already idle.
    deferredOpenTimer_.stop();
    deferredOpen_.reset();
    if (checkChanges && !confirmDiscard())
        return;
    animationTimer_.stop();
    if (path != document_.path) {
        animationLoops_ = 0;
        animationPlaying_ = true;
        animationEnded_ = false;
    }
    bool manage = colorManage_, sharp = displaySharpen_;
    auto registry = registry_;
    bool rawPreview = !request.animationFrame && QSettings().value(QStringLiteral("performance/rawPreview"), true).toBool();
    bool same = path == document_.path;
    discardGif();
    const int generation = ++loadGeneration_;
    QPointer<MainWindow> self(this);
    activeOpen_ = std::move(request);
    const auto cancel = loadCancelled_ = std::make_shared<std::atomic_bool>(false);
    beginWork(
        [=] {
            const ImageLoadRequest request{path, pageIndex, manage, sharp, rawPreview};
            auto result = loadImage(registry, request, [self, generation, cancel](QImage preview) {
                if (!self) return;
                QMetaObject::invokeMethod(self, [self, preview = std::move(preview), generation, cancel] {
                    if (self && !cancel->load() && self->activity_.workerActive() && self->loadGeneration_ == generation) {
                        self->view_->setImage(preview);
                        self->rawPreviewShown_ = true;
                        self->status_[0]->setText(IX_TEXT("RAW-Vorschau – Original wird entwickelt …"));
                    }
                }, Qt::QueuedConnection);
            }, cancel.get());
            if (!result) return WorkResult{};
            return WorkResult{std::move(result->document), std::move(result->display), std::move(result->error)};
        },
        same && pageIndex != document_.page && !document_.modified ? WorkMode::Page : WorkMode::Load);
}
void MainWindow::handleLoadFailure(const QString &error, DeferredOpen request) {
    stopAnimation();
    // A newer explicit open retains priority over a failed old request.
    if (deferredOpen_) { refreshState(); return; }
    if (request.navigation && unreadableFiles_ == UnreadableFiles::Skip) {
        auto traversal = std::move(*request.navigation);
        if (pendingNavigation_) {
            const auto step = std::exchange(pendingNavigation_, 0);
            auto next = FolderTraversal::start(traversal.files(), traversal.index(), step,
                QSettings().value(QStringLiteral("navigation/wrap"), true).toBool(), document_.path);
            if (next) {
                openRequested({next->path(), 0, false, std::move(next)});
                return;
            }
        } else if (traversal.advance()) {
            const auto next = traversal.path();
            openRequested({next, 0, false, std::move(traversal)});
            return;
        }
        slideshow_.stop();
        refreshState(); updateStatus();
        return;
    }
    if (!request.navigation || unreadableFiles_ != UnreadableFiles::Black) pendingNavigation_ = 0;
    if (!request.navigation || unreadableFiles_ != UnreadableFiles::Black) slideshow_.stop();
    if (request.navigation) {
        ImageDocument unavailable;
        unavailable.path = request.path;
        unavailable.fileBytes = QFileInfo(request.path).size();
        installDocument(std::move(unavailable));
    }
    if (!request.navigation || unreadableFiles_ != UnreadableFiles::Black)
        showError(IX_TEXT("Datei kann nicht gelesen werden:\n%1\n\n%2").arg(request.path, localized(error)));
    refreshState();
    if (pendingNavigation_ != 0 && !deferredOpen_)
        QTimer::singleShot(0, this, [this] {
            if (!deferredOpen_ && pendingNavigation_ != 0)
                navigate(std::exchange(pendingNavigation_, 0));
        });
}
void MainWindow::installDocument(ImageDocument d, QImage display, bool clearHistory) {
    discardGif();
    // Any installed document ends the black state a deletion left behind, so a
    // stale resume slot can never redirect a later navigation. It also ends a
    // pending color pick: the armed click belongs to the previous pixels.
    removedDocumentPath_.clear();
    resumeNextPath_.clear();
    resumePreviousPath_.clear();
    removedFileIndex_ = -1;
    view_->setColorPicking(false);
    // A new document ends any pending zoom toggle: the stored pre-toggle zoom
    // and scroll position belong to the previous image.
    zoomToggled_ = false;
    const bool profileLoad = qEnvironmentVariableIntValue("IX_PROFILE_IMAGE_LOAD") != 0;
    QElapsedTimer loadTimer;
    if (profileLoad) loadTimer.start();
    qint64 previousStage = 0;
    const auto stage = [&](const char *name) {
        if (!profileLoad) return;
        const auto now = loadTimer.nsecsElapsed();
        qInfo("ix-load install %s %.3f ms", name, (now - previousStage) / 1e6);
        previousStage = now;
    };
    if (clearHistory) {
        history_.clear();
        lastSelection_ = {};
    }
    const bool sameAnimation = !clearHistory && workMode_ == WorkMode::Page && document_.animated &&
                               document_.path == d.path && document_.sourceRevision == d.sourceRevision;
    document_ = std::move(d);
    view_->setUnavailable(document_.empty() && !document_.path.isEmpty());
    double z = view_->zoom();
    auto fit = view_->fit();
    auto browsingFit = view_->browsingFit();
    int sx = view_->horizontalScrollBar()->value(), sy = view_->verticalScrollBar()->value();
    view_->setImage(display.isNull() ? document_.pixels : display);
    if (isFullScreen() && clearHistory)
        view_->setFit(ImageView::fullscreenFit());
    // Automatic fit is a policy, not a fixed numeric zoom. Retaining its last
    // factor would turn a fitted view into a manual zoom on the next image.
    else if (fit == ImageView::Fit::Original && (lockZoom_ || !clearHistory))
        view_->setZoom(z);
    else
        view_->setFit(browsingFit);
    if (lockScroll_) {
        view_->horizontalScrollBar()->setValue(sx);
        view_->verticalScrollBar()->setValue(sy);
    }
    stage("view");
    if (!sameAnimation && !document_.path.isEmpty()) {
        // One settings instance coalesces portable INI writes. Reopening the
        // current file need not rewrite an unchanged history/directory at all.
        QSettings settings;
        updateRecentSetting(settings, QStringLiteral("recent"), document_.path);
        const auto directory = QFileInfo(document_.path).absolutePath();
        if (settings.value(QStringLiteral("files/directory")).toString() != directory)
            settings.setValue(QStringLiteral("files/directory"), directory);
    }
    stage("recent");
    if (!sameAnimation) refreshFiles();
    stage("directory");
    refreshState();
    stage("commands");
    updateStatus();
    stage("status");
    view_->setFocus(Qt::OtherFocusReason);
    if (document_.animated && !document_.modified && animationPlaying_)
        scheduleAnimation();
    else if (!document_.animated)
        stopAnimation();
    // Allow the newly installed image to paint before building the picker.
    if (!document_.empty() && !saveUiWarmed_)
        QTimer::singleShot(150, this, &MainWindow::warmSaveUi);
}
void MainWindow::updatePreviews() {
    if (previewStrip_ && !previewStrip_->isHidden())
        previewStrip_->setFiles(files_, fileIndex_);
}
void MainWindow::refreshFiles(bool force) {
    if (document_.path.isEmpty() && watchedFolder_.isEmpty()) {
        directoryIndex_->cancel();
        const auto watched = directoryWatcher_.directories();
        if (!watched.isEmpty()) directoryWatcher_.removePaths(watched);
        files_.clear();
        filePositions_.clear();
        fileIndex_ = -1;
        indexedDirectory_.clear();
        indexReady_ = false;
        updatePreviews();
        return;
    }
    const auto directory =
        !watchedFolder_.isEmpty() ? watchedFolder_ : QFileInfo(document_.path).absolutePath();
    QSettings settings;
    int sorting = settings.value(QStringLiteral("navigation/sort"), 0).toInt();
    bool reverse = settings.value(QStringLiteral("navigation/reverse"), false).toBool();
    const bool allFiles = unreadableFiles_ != UnreadableFiles::Skip;
    const bool same = directory == indexedDirectory_ && sorting == indexedSort_ &&
                      reverse == indexedReverse_ && allFiles == indexedAllFiles_;
    if (!force && same) {
        fileIndex_ = filePositions_.value(document_.path, -1);
        updatePreviews();
        return;
    }
    if (!same) {
        files_.clear();
        filePositions_.clear();
        fileIndex_ = -1;
    }
    indexedDirectory_ = directory;
    indexedSort_ = sorting;
    indexedReverse_ = reverse;
    indexedAllFiles_ = allFiles;
    const auto watched = directoryWatcher_.directories();
    if (!watched.contains(directory)) {
        if (!watched.isEmpty()) directoryWatcher_.removePaths(watched);
        if (!directoryWatcher_.addPath(directory))
            qWarning() << "Cannot monitor image directory; use Refresh to rescan:" << directory;
    }
    indexReady_ = false;
    const bool latest = !watchedFolder_.isEmpty();
    directoryIndex_->request({directory, {}, sorting, reverse, latest, true, allFiles});
}
void MainWindow::navigate(int direction) {
    if (activity_.busy()) {
        // A running worker kept queuing steps; every other transaction ignores
        // navigation, so say why instead of dropping the input silently.
        if (activity_.workerActive() && (workMode_ == WorkMode::Load || workMode_ == WorkMode::Page))
            pendingNavigation_ = std::clamp(pendingNavigation_ + direction, -10000, 10000);
        else
            showBusyHint(true);
        return;
    }
    // A deletion leaves the view black on purpose. Resume from the slot the
    // removed file held instead of the edge of the listing; the neighbour paths
    // were captured before the directory changed, so this also works while the
    // index rebuilds. Falling through means there is nothing to resume into.
    if (isRemovalPlaceholder()) {
        const auto intent = std::clamp(direction + pendingNavigation_, -10000, 10000);
        if (!indexReady_) {
            // New files may be arriving in a moment; keep queued steps like the
            // unrelated listing edge below instead of falling through to ordinary
            // traversal, which would reopen the edges even with wrap off.
            pendingNavigation_ = intent;
            return;
        }
        // direction == 0 carries no step (only queued remainder, if any): never
        // synthesize an open from it. The ordinary path below is equally inert
        // for step 0 because FolderTraversal::start rejects it.
        if (intent == 0)
            return;
        if (!files_.isEmpty()) {
            const int step = intent > 0 ? 1 : -1;
            auto traversal = resumeAfterRemoval(files_, document_.path, resumeNextPath_,
                resumePreviousPath_, removedFileIndex_, step,
                QSettings().value(QStringLiteral("navigation/wrap"), true).toBool());
            if (!traversal) { pendingNavigation_ = 0; return; }
            openRequested({traversal->path(), 0, true, std::move(traversal)});
            pendingNavigation_ = std::clamp(intent - step, -10000, 10000);
            return;
        }
        // Nothing to resume into and nothing new on disk: stay on the black
        // state instead of falling through to ordinary traversal, which would
        // reopen the edges (for example file 0 after the last file was removed)
        // even with wrap off. Keep queued steps, like the listing edge does, so
        // holding the arrow key across a rebuild keeps working.
        pendingNavigation_ = intent;
        return;
    }
    if (!indexReady_) {
        pendingNavigation_ = std::clamp(pendingNavigation_ + direction, -10000, 10000);
        return;
    }
    if (files_.isEmpty())
        return;
    direction = std::clamp(direction + std::exchange(pendingNavigation_, 0), -10000, 10000);
    if (direction != 0)
        prefetchStep_ = direction > 0 ? 1 : -1;
    auto traversal = FolderTraversal::start(files_, fileIndex_, direction,
        QSettings().value(QStringLiteral("navigation/wrap"), true).toBool(), document_.path);
    if (traversal) openRequested({traversal->path(), 0, true, std::move(traversal)});
}
// Speculatively decode the neighbour in the navigation direction. It runs the
// same pipeline as a real open, so the result lands in the bounded original and
// presentation caches under the existing budgets; the GUI never sees it until
// the user navigates there.
void MainWindow::schedulePrefetch() {
    if (activity_.busy() || deferredOpen_ || QApplication::activeModalWidget())
        return;
    if (files_.isEmpty() || fileIndex_ < 0 || document_.path.isEmpty())
        return;
    if (document_.modified || document_.animated)
        return;
    // A very large current document would let the neighbour evict what the user
    // is looking at, so speculation stays off in that case.
    if (document_.pixels.sizeInBytes() > 64LL * 1024 * 1024)
        return;
    const int next = fileIndex_ + (prefetchStep_ >= 0 ? 1 : -1);
    if (next < 0 || next >= files_.size())
        return; // never speculate across the ends of the listing
    const auto path = files_.at(next);
    if (path.isEmpty() || path == document_.path)
        return;
    // A newer navigation supersedes the running speculation.
    if (prefetchCancel_)
        prefetchCancel_->store(true);
    prefetchPool_.clear();
    auto token = prefetchCancel_ = std::make_shared<std::atomic_bool>(false);
    auto registry = registry_;
    const QSettings settings;
    // Same request the real open will issue, so the speculative entry also
    // carries the display image the user's colour/sharpen settings ask for.
    const ImageLoadRequest request{path, 0, colorManage_,
                                   displaySharpen_, false};
    prefetchPool_.start([registry, request, token] {
        if (token->load())
            return;
        // Results stay in the bounded caches; the GUI installs them on navigation.
        (void)prefetchImage(registry, request, token.get());
    });
}
void MainWindow::page(int direction) {
    if (activity_.busy()) {
        showBusyHint(true);
        return;
    }
    if (QApplication::activeModalWidget())
        return;
    const int index = document_.page + direction;
    if (index < 0 || index >= document_.pageCount || index == document_.page)
        return;
    if (document_.modified && !confirmDiscard())
        return;
    // Saving can collapse a multi-page document into a single output page.
    if (index < document_.pageCount && index != document_.page)
        openPath(document_.path, index, false);
}
void MainWindow::restoreHistory(bool redo) {
    const auto *target = history_.target(redo ? DocumentHistory::Direction::Redo : DocumentHistory::Direction::Undo);
    if (!target)
        return;
    stopAnimation();
    const auto entry = *target;
    const bool manage = colorManage_;
    const bool sharp = displaySharpen_;
    beginWork([entry, manage, sharp] {
        return WorkResult{entry, displayImage(entry.pixels, manage, sharp), {}, entry.selection};
    }, redo ? WorkMode::Redo : WorkMode::Undo);
}
void MainWindow::operation(std::function<QImage(const QImage &)> fn, bool streaming) {
    if (!streaming && imageIsFileBacked(document_.pixels) && document_.pixels.sizeInBytes() > imageMemoryLimit()/32) {
        QMessageBox::warning(this, IX_TEXT("Bild bearbeiten"), IX_TEXT("Diese Bearbeitung benötigt vollständige RAM-Puffer. Bitte das Bild zuerst verkleinern.")); return;
    }
    if (document_.empty())
        return;
    if (activity_.busy()) {
        showBusyHint(true);
        return;
    }
    if (document_.pixels.pixelFormat().typeInterpretation() == QPixelFormat::FloatingPoint &&
        QMessageBox::warning(this, IX_TEXT("HDR-Bild bearbeiten"),
                             IX_TEXT("Diese Operation verarbeitet maximal 16 Bit pro Kanal. HDR-Werte "
                                     "außerhalb 0–1 werden begrenzt. Fortfahren?"),
                             QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
        return;
    stopAnimation();
    ImageDocument d = document_;
    bool manage = colorManage_, sharp = displaySharpen_;
    beginWork(
        [d, fn, manage, sharp]() mutable {
            QImage result = fn(d.pixels);
            if (result.isNull())
                return WorkResult{{}, {}, IX_TEXT("Bildoperation lieferte kein Bild.")};
            d.pixels = std::move(result);
            d.modified = true;
            auto display = displayImage(d.pixels, manage, sharp);
            return WorkResult{std::move(d), std::move(display), {}};
        },
        WorkMode::Edit);
}
void MainWindow::effect(std::function<QImage(const QImage &)> fn) {
    const auto selected = view_->selection();
    const bool inverted = invertedSelection_;
    operation([fn = std::move(fn), selected, inverted](const QImage &source) {
        return applySelectionEffect(source, selected, inverted, fn);
    }, true);
}
void MainWindow::syncFitActions() {
    if (!viewFitActions_) return;
    const auto fit = isFullScreen() ? windowBrowsingFit_ : view_->fit();
    auto hint = windowFitCommand_;
    if (!isFullScreen() && fit == ImageView::Fit::Original && std::abs(view_->zoom() - 1.0) > 1e-7)
        hint = QStringLiteral("noFit");
    const auto selected = selectedViewFitCommand(fit, hint);
    for (auto *action : viewFitActions_->actions())
        if (action->data().toString() == selected) {
            action->setChecked(true);
            break;
        }
}
void MainWindow::refreshState() {
    syncBusyHint();
    // The current document remains usable as a visual reference during a load.
    // Command entry points guard concurrent mutations; avoid flashing every
    // toolbar icon into its disabled palette on each navigation/animation frame.
    if (activity_.workerActive() && (workMode_ == WorkMode::Load || workMode_ == WorkMode::Page))
        return;
    for (auto *action : actions()) {
        QString key = action->data().toString();
        if (key.isEmpty())
            continue;
        bool enabled = globalCommands.contains(key) || !document_.empty();
        if (pathCommands.contains(key))
            enabled = !document_.path.isEmpty() && (!document_.empty() || key == QStringLiteral("reopen"));
        if (key == QStringLiteral("next") || key == QStringLiteral("previous") ||
            key == QStringLiteral("first") || key == QStringLiteral("last") || key == QStringLiteral("random"))
            enabled = !document_.path.isEmpty();
        if (key == QStringLiteral("fullscreen"))
            enabled = !document_.empty() || !document_.path.isEmpty();
        if (selectionCommands.contains(key))
            enabled = enabled && !view_->selection().isEmpty();
        if (key == QStringLiteral("undo"))
            enabled = history_.canUndo();
        if (key == QStringLiteral("redo"))
            enabled = history_.canRedo();
        if (key == QStringLiteral("paste"))
            enabled = clipboardHasImageOrUrls();
        if (key == QStringLiteral("restoreSelection"))
            enabled = !document_.empty() && !lastSelection_.isEmpty();
        if (key == QStringLiteral("maximizeSelection"))
            enabled = !document_.empty() && !view_->selection().isEmpty();
        if (key == QStringLiteral("cropViewport"))
            enabled = !document_.empty() && (view_->horizontalScrollBar()->maximum() > 0 ||
                                             view_->verticalScrollBar()->maximum() > 0);
        if (key == QStringLiteral("animation"))
            enabled = document_.animated;
        if (key == QStringLiteral("jpegTransform") || key == QStringLiteral("jpegCrop"))
            enabled = enabled && !document_.path.isEmpty() &&
                      (document_.format == "jpeg" || document_.format == "jpg") && !document_.modified;
        if (key == QStringLiteral("extract"))
            enabled = document_.pageCount > 1;
        action->setEnabled(enabled && !activity_.busy());
    }
    updatePageActions();
    zoom_->setEnabled(!activity_.busy() && !document_.empty());
}
void MainWindow::updatePageActions() {
    for (auto *a : toolbar_->actions()) {
        if (a->objectName() == QStringLiteral("previousPage")) {
            a->setVisible(document_.pageCount > 1);
            a->setEnabled(!activity_.busy() && document_.page > 0);
        }
        if (a->objectName() == QStringLiteral("nextPage")) {
            a->setVisible(document_.pageCount > 1);
            a->setEnabled(!activity_.busy() && document_.page + 1 < document_.pageCount);
        }
    }
}
QString MainWindow::busyHint() const {
    switch (activity_.phase()) {
    case DocumentActivity::Phase::Loading:
        return IX_TEXT("Bild wird geladen …");
    case DocumentActivity::Phase::Editing:
        return IX_TEXT("Bild wird bearbeitet …");
    case DocumentActivity::Phase::Saving:
        return IX_TEXT("Bild wird gespeichert …");
    case DocumentActivity::Phase::Files:
        return IX_TEXT("Dateioperation läuft …");
    case DocumentActivity::Phase::Capture:
        return IX_TEXT("Aufnahme läuft …");
    case DocumentActivity::Phase::Idle:
        break;
    }
    return {};
}
void MainWindow::syncBusyHint() {
    if (!activity_.busy()) {
        // A finished transaction must also drop a pending rejection flash.
        busyHintTimer_.stop();
        busyHintDelay_.stop();
        if (statusBar()->currentMessage() == pendingBusyText_) {
            // Only clear our own overlay: an unrelated message (e.g. a file
            // error shown meanwhile) must survive.
            statusBar()->clearMessage();
        }
        pendingBusyText_.clear();
        return;
    }
    // No passive overlay during Saving: the image information stays put and
    // the modal progress dialog already reports the phase. Only an explicit
    // refusal (showBusyHint(true)) may flash the reason; see below.
    if (activity_.phase() == DocumentActivity::Phase::Saving) {
        // Keep our own queued text in step so a later refusal flash still
        // names the right phase — but never paint it unprompted, and never
        // clobber an active refusal flash: the idle branch clears the message
        // only when it still matches pendingBusyText_, so overwriting it here
        // would strand the flash past the end of the transaction.
        if (!busyHintTimer_.isActive() && !busyHintDelay_.isActive() &&
            statusBar()->currentMessage().isEmpty())
            pendingBusyText_ = busyHint();
        return;
    }
    // A rejection flash owns the message area until it expires.
    if (busyHintTimer_.isActive())
        return;
    if (statusBar()->currentMessage().isEmpty()) {
        if (!busyHintDelay_.isActive()) {
            pendingBusyText_ = busyHint();
            busyHintDelay_.start();
        }
        return;
    }
    // Keep the text in step when the phase changes inside one transaction.
    // Never stomp an unrelated message that appeared meanwhile.
    if (statusBar()->currentMessage() == pendingBusyText_) {
        pendingBusyText_ = busyHint();
        statusBar()->showMessage(pendingBusyText_, 0);
    }
}
void MainWindow::showBusyHint(bool rejected) {
    if (!activity_.busy())
        return;
    if (!rejected) {
        syncBusyHint();
        return;
    }
    // A refused command is answered immediately; the transaction may be short.
    // This is the one deliberate overlay during Saving: the image information
    // stays put the rest of the time, but a blocked command must say why.
    busyHintDelay_.stop();
    pendingBusyText_ = IX_TEXT("Bitte warten – %1").arg(busyHint());
    statusBar()->showMessage(pendingBusyText_, 0);
    busyHintTimer_.start();
}
void MainWindow::updateStatus() {
    view_->setInformationOverlay(isFullScreen() ? fullscreenInfoText(document_, fullscreenInfo_, view_->zoom())
                                              : QString(), fullscreenInfo_.corner);
    setWindowTitle((document_.modified ? QStringLiteral("*") : QString()) +
                   (document_.path.isEmpty() ? (document_.empty() ? QString() : IX_TEXT("Zwischenablage - "))
                                             : QFileInfo(document_.path).fileName() + QStringLiteral(" - ")) +
                   QStringLiteral("üxzView"));
    if (status_.isEmpty())
        return;
    if (document_.empty()) {
        status_[0]->clear();
        for (int i = 1; i < status_.size(); ++i)
            status_[i]->clear();
        if (!document_.path.isEmpty()) {
            status_[0]->setText(isRemovalPlaceholder() ? IX_TEXT("Datei gelöscht")
                                                       : IX_TEXT("Datei nicht lesbar"));
            status_[1]->setText(fileIndex_ < 0 ? QString() : QStringLiteral("%1 / %2").arg(fileIndex_+1).arg(files_.size()));
            status_[3]->setText(uiLocale().formattedDataSize(document_.fileBytes));
        }
        return;
    }
    status_[0]->setText(QStringLiteral("%1 x %2 x %3 BPP")
                            .arg(document_.pixels.width())
                            .arg(document_.pixels.height())
                            .arg(document_.pixels.depth()));
    status_[1]->setText(fileIndex_ < 0 ? QString()
                                       : QStringLiteral("%1 / %2").arg(fileIndex_ + 1).arg(files_.size()));
    status_[2]->setText(QStringLiteral("%1 %").arg(view_->zoom() * 100, 0, 'f', 1));
    status_[3]->setText(QStringLiteral("%1 KB / %2 MB")
                            .arg(document_.fileBytes / 1024.0, 0, 'f', 1)
                            .arg(document_.pixels.sizeInBytes() / 1048576.0, 0, 'f', 2));
    status_[4]->setText(
        document_.path.isEmpty()
            ? QString()
            : document_.sourceModified.toString(QStringLiteral("dd.MM.yyyy HH:mm")));
    updateSelectionStatus();
}
void MainWindow::updateSelectionStatus() {
    const auto s = view_->selection();
    status_[5]->setText(
        s.isEmpty() ? (document_.pageCount > 1
                           ? IX_TEXT("Seite %1/%2").arg(document_.page + 1).arg(document_.pageCount)
                           : QString())
                    : QStringLiteral("%1,%2; %3 x %4").arg(s.x()).arg(s.y()).arg(s.width()).arg(s.height()));
}
void MainWindow::refreshToolbarIcons() {
    if (!toolbar_)
        return;
    const auto colors = palette();
    const auto background = colors.color(QPalette::Window);
    const auto ink = colors.color(QPalette::WindowText);
    auto blend = [&](qreal amount) {
        return QColor::fromRgbF(background.redF() * (1 - amount) + ink.redF() * amount,
                                background.greenF() * (1 - amount) + ink.greenF() * amount,
                                background.blueF() * (1 - amount) + ink.blueF() * amount).name();
    };
    toolbar_->setPalette(colors);
    statusBar()->setPalette(colors);
    statusBar()->setStyleSheet(QStringLiteral(
        "QStatusBar { border-top: 1px solid %1; }"
        "QStatusBar::item { border: none; }").arg(blend(.18)));
    for (auto *label : status_) label->setPalette(colors);
    menuBar()->setPalette(colors);
    menuBar()->setStyleSheet(QStringLiteral(
        "QMenuBar { border: none; background: %1; color: %2; }"
        "QMenuBar::item { background: transparent; padding: 4px 7px; }"
        "QMenuBar::item:selected { background: %3; border-radius: 3px; }"
        "QMenuBar::item:pressed { background: %4; }")
        .arg(background.name(), ink.name(), blend(.07), blend(.14)));
    if (zoom_)
        zoom_->setPalette(colors);
    if (actionSearch_)
        actionSearch_->setPalette(colors);
    toolbar_->setStyleSheet(
        QStringLiteral("QToolBar#mainToolbar { border: none; spacing: 2px; padding: 4px; background: %4; }"
                       "QToolBar#mainToolbar QToolButton { border: 1px solid transparent; border-radius: 4px; "
                       "padding: 4px; background: transparent; }"
                       "QToolBar#mainToolbar QToolButton:hover { background: %1; }"
                       "QToolBar#mainToolbar QToolButton:pressed, QToolBar#mainToolbar QToolButton:checked "
                       "{ background: %2; }"
                       "QToolBar#mainToolbar QToolButton:focus { border-color: palette(highlight); }"
                       "QToolBar#mainToolbar::separator { background: %3; width: 1px; margin: 7px 5px; }"
                       "QToolBar#mainToolbar QComboBox#zoom { border: 1px solid %3; border-radius: 4px; "
                       "padding: 4px; background: %5; color: %6; }"
                       "QToolBar#mainToolbar QComboBox#zoom:focus { border-color: palette(highlight); }"
                       "QToolBar#mainToolbar QComboBox#zoom::drop-down { border: none; width: 14px; }"
                       "QToolBar#mainToolbar QComboBox#zoom::down-arrow { image: none; }"
                       "QToolBar#mainToolbar QComboBox#zoom QLineEdit { border: none; "
                       "padding: 0; background: transparent; color: %6; }"
                       "QToolBar#mainToolbar QComboBox#zoom:disabled, "
                       "QToolBar#mainToolbar QComboBox#zoom:disabled QLineEdit { color: %7; }"
                       "QToolBar#mainToolbar QComboBox#zoom QAbstractItemView { background: %5; color: %6; }"
                       "QToolBar#mainToolbar QLineEdit#actionSearch { border: 1px solid %3; "
                       "border-radius: 4px; padding: 5px 7px; background: %5; color: %6; }"
                       "QToolBar#mainToolbar QLineEdit#actionSearch:focus { border-color: palette(highlight); }")
            .arg(blend(.07), blend(.14), blend(.16), background.name(),
                 colors.color(QPalette::Base).name(), colors.color(QPalette::Text).name(),
                 colors.color(QPalette::Disabled, QPalette::Text).name()));
    // Startup: render the SVG icons one event-loop turn later, after the
    // window has painted. Parsing/rendering every toolbar icon synchronously
    // is the largest single cost in the MainWindow constructor (measured
    // ~45 ms warm, more on a cold cache) and sits on the critical path before
    // the first frame. Theme/palette changes later still render immediately.
    if (deferToolbarIcons_) {
        QTimer::singleShot(0, this, [this] {
            deferToolbarIcons_ = false;
            setToolbarActionIcons();
        });
        return;
    }
    setToolbarActionIcons();
}

void MainWindow::setToolbarActionIcons() {
    if (!toolbar_)
        return;
    for (auto *action : toolbar_->actions()) {
        auto icon = action->property("ixIcon").toString();
        if (!icon.isEmpty())
            action->setIcon(uiIcon(icon, palette()));
    }
}
void MainWindow::changeEvent(QEvent *event) {
    QMainWindow::changeEvent(event);
    if (event->type() == QEvent::WindowStateChange && document_.animated && animationPlaying_) {
        if (isMinimized()) animationTimer_.stop();
        else if (static_cast<QWindowStateChangeEvent *>(event)->oldState().testFlag(Qt::WindowMinimized)
                 && !document_.modified && !activeOpen_)
            scheduleAnimation();
    }
    if (event->type() == QEvent::LanguageChange) {
        retranslateUiText(this);
        updateStatus();
        refreshState();
    }
    if (event->type() == QEvent::PaletteChange) {
        refreshToolbarIcons();
        if (previewStrip_) previewStrip_->applySettings();
    }
}
void MainWindow::applySettings(bool applyFit) {
    QSettings s;
    configureImageStorageFromSettings();
    unreadableFiles_ = unreadableFilesMode(s.value(QStringLiteral("navigation/unreadableFiles"), 0).toInt());
    applyInterfaceTheme(s.value(QStringLiteral("ui/theme"), QStringLiteral("system")).toString());
    view_->setDisplayCacheEnabled(s.value(QStringLiteral("performance/imageCacheMiB"), 192).toInt() > 0);
    ImageLoadCache::configure(s.value(QStringLiteral("performance/imageCacheMiB"), 192).toInt(),
                              s.value(QStringLiteral("performance/previewCacheMiB"), 16).toInt(),
                              s.value(QStringLiteral("performance/rawPreview"), true).toBool());
    const int iconSize = std::clamp(s.value(QStringLiteral("toolbar/iconSize"), 24).toInt(), 20, 32);
    toolbar_->setIconSize({iconSize, iconSize});
    toolbar_->setToolButtonStyle(s.value(QStringLiteral("toolbar/labels"), false).toBool()
                                     ? Qt::ToolButtonTextUnderIcon
                                     : Qt::ToolButtonIconOnly);
    if (auto *toggle = findChild<QAction *>(QStringLiteral("previewStripToggle")))
        toggle->setChecked(s.value(QStringLiteral("view/previewStrip"), false).toBool());
    if (auto *toggle = findChild<QAction *>(QStringLiteral("actionSearchToggle")))
        toggle->setChecked(s.value(QStringLiteral("view/actionSearch"), false).toBool());
    lockZoom_ = s.value(QStringLiteral("view/lockZoom"), false).toBool();
    lockScroll_ = s.value(QStringLiteral("view/lockScroll"), false).toBool();
    displaySharpen_ = s.value(QStringLiteral("view/sharpenDisplay"), false).toBool();
    colorManage_ = s.value(QStringLiteral("color/manage"), true).toBool();
    windowFitCommand_ = s.value(QStringLiteral("view/fitCommand")).toString();
    if (applyFit) {
        const auto fit = ImageView::Fit(
            std::clamp(s.value(QStringLiteral("view/fit"), int(ImageView::Fit::LargeOnly)).toInt(), 0, 5));
        if (isFullScreen()) windowBrowsingFit_ = fit;
        else view_->setFit(fit);
    }
    smoothZoom_ = s.value(QStringLiteral("view/smooth"), true).toBool();
    smoothFit_ = s.value(QStringLiteral("view/smoothFit"), smoothZoom_).toBool();
    // Preserve the previously shared choice when migrating an older profile.
    if (!s.contains(QStringLiteral("view/smoothFit")))
        s.setValue(QStringLiteral("view/smoothFit"), smoothFit_);
    view_->setSmooth(view_->fit() == ImageView::Fit::Original ? smoothZoom_ : smoothFit_);
    auto check = [&](QString cmd, bool value) {
        if (auto *a = actions_.value(cmd))
            a->setChecked(value);
    };
    check(QStringLiteral("lockZoom"), lockZoom_);
    check(QStringLiteral("lockScroll"), lockScroll_);
    check(QStringLiteral("sharpenDisplay"), displaySharpen_);
    check(QStringLiteral("smooth"), smoothZoom_);
    check(QStringLiteral("smoothFit"), smoothFit_);
    check(QStringLiteral("center"), s.value(QStringLiteral("view/center"), true).toBool());
    check(QStringLiteral("statusbar"), s.value(QStringLiteral("window/statusbar"), true).toBool());
    check(QStringLiteral("toolbar"), s.value(QStringLiteral("window/toolbar"), true).toBool());
    check(QStringLiteral("menubar"), s.value(QStringLiteral("window/menubar"), true).toBool());
    check(QStringLiteral("titlebar"), !windowFlags().testFlag(Qt::FramelessWindowHint));
    slideshow_.setInterval(int(s.value(QStringLiteral("slideshow/seconds"), 5).toDouble() * 1000));
    configureCaptureShortcut();
    applyWindowAppearance(isFullScreen());
    syncFitActions();
}
void MainWindow::applyWindowAppearance(bool fullscreen) {
    const QSettings settings;
    fullscreenInfo_ = fullscreenInfoOptions();
    view_->setInformationOverlay(fullscreen ? fullscreenInfoText(document_, fullscreenInfo_, view_->zoom())
                                           : QString(), fullscreenInfo_.corner);
    view_->background = settings.value(fullscreen ? QStringLiteral("fullscreen/background")
                                                : QStringLiteral("view/background"), QColor(Qt::black)).value<QColor>();
    view_->viewport()->setAttribute(Qt::WA_OpaquePaintEvent, view_->background.alpha() == 255);
    const bool hidePointer = fullscreen && settings.value(QStringLiteral("fullscreen/hideCursor"), true).toBool();
    view_->setProperty("hidePointer", hidePointer);
    if (hidePointer) view_->viewport()->setCursor(Qt::BlankCursor);
    else view_->viewport()->unsetCursor();
    view_->setCentered(fullscreen || settings.value(QStringLiteral("view/center"), true).toBool());
    menuBar()->setVisible(!fullscreen && settings.value(QStringLiteral("window/menubar"), true).toBool());
    toolbar_->setVisible(!fullscreen && settings.value(QStringLiteral("window/toolbar"), true).toBool());
    statusBar()->setVisible(!fullscreen && settings.value(QStringLiteral("window/statusbar"), true).toBool());
    if (previewStrip_) {
        previewStrip_->setVisible(!fullscreen && settings.value(QStringLiteral("view/previewStrip"), false).toBool());
        if (!previewStrip_->isHidden()) {
            previewStrip_->applySettings();
            updatePreviews();
        }
    }
    view_->viewport()->update();
}
void MainWindow::displayCurrent() {
    if (document_.empty())
        return;
    auto d = document_;
    bool manage = colorManage_, sharp = displaySharpen_;
    beginWork([=] { return WorkResult{d, displayImage(d.pixels, manage, sharp), {}}; }, WorkMode::Display);
}
void MainWindow::discardGif() {
    if (gifCancel_) gifCancel_->store(true);
    gifCancel_.reset();
    gifPlayback_.reset();
    if (gifFrame_) {
        gifFrame_->deleteLater();
        gifFrame_ = nullptr;
    }
}
void MainWindow::scheduleAnimation(bool continuing) {
    if (isMinimized()) return;
    if (!continuing) {
        frameClock_.start();
        frameDeadline_ = 0;
    }
    const auto now = frameClock_.elapsed();
    frameDeadline_ += document_.delayMs;
    // Compensate for small scheduling delays, but never replay a backlog.
    if (frameDeadline_ - now < document_.delayMs / 2)
        frameDeadline_ = now + document_.delayMs;
    animationTimer_.start(int(frameDeadline_ - now));
    if (document_.format != "gif" || document_.modified || document_.pageCount < 2)
        return;
    const int next = (document_.page + 1) % document_.pageCount;
    if (!next && document_.loopCount >= 0 && animationLoops_ >= document_.loopCount)
        return;

    // Pause retains both the decoder cursor and the pending frame. Check
    // the file again on the serial decoder thread before reusing that frame.
    QFuture<WorkResult> paused;
    const bool resume = gifFrame_ != nullptr;
    if (resume) {
        paused = gifFrame_->future();
        gifFrame_->deleteLater();
    }
    if (!gifPlayback_) {
        gifPlayback_ = std::make_shared<GifPlayback>();
        gifCancel_ = std::make_shared<std::atomic_bool>(false);
    }
    auto *job = gifFrame_ = new QFutureWatcher<WorkResult>(this);
    connect(job, &QFutureWatcherBase::finished, this, [this, job] {
        if (job == gifFrame_ && animationPlaying_ && !animationTimer_.isActive())
            advanceAnimation();
    });
    const auto current = document_;
    const ImageLoadRequest request{current.path, next, colorManage_, displaySharpen_, false};
    job->setFuture(QtConcurrent::run(&gifPool_, [current, request, paused, resume,
                                                 decoder = gifPlayback_, cancel = gifCancel_] {
        try {
            if (cancel->load()) return WorkResult{};
            if (resume && imageFileKey(current.path) == current.sourceRevision)
                return paused.result();
            if (auto frame = decoder->readFrame(current, request, *cancel))
                return WorkResult{std::move(frame->document), std::move(frame->display), {}};
        } catch (...) {
            // Let the regular load path diagnose failures.
        }
        return WorkResult{};
    }));
}
void MainWindow::advanceAnimation() {
    if (!animationPlaying_ || isMinimized()) return;
    if (activity_.busy() || deferredOpen_ || QApplication::activeModalWidget()) {
        animationTimer_.start(50);
        frameDeadline_ = frameClock_.elapsed() + 50;
        return;
    }
    if (gifFrame_ && !gifFrame_->isFinished()) return;
    int next = document_.page + 1;
    if (next >= document_.pageCount) {
        next = 0;
        if (document_.loopCount >= 0 && ++animationLoops_ > document_.loopCount) {
            stopAnimation();
            animationEnded_ = true;
            return;
        }
    }
    if (gifFrame_) {
        auto *job = std::exchange(gifFrame_, nullptr);
        auto frame = job->future().takeResult();
        job->deleteLater();
        if (!frame.document.empty() && frame.document.page == next &&
            frame.document.sourceRevision == document_.sourceRevision && !document_.modified) {
            const bool updateAll = isFullScreen() || frame.document.pixels.depth() != document_.pixels.depth()
                                   || frame.document.pixels.size() != document_.pixels.size();
            document_ = std::move(frame.document);
            view_->setAnimationFrame(frame.display.isNull() ? document_.pixels : std::move(frame.display));
            if (next <= 1 || next + 1 == document_.pageCount) updatePageActions();
            if (updateAll) updateStatus();
            else updateSelectionStatus();
            scheduleAnimation(true);
            return;
        }
    }
    openRequested({document_.path, next, false, {}, true});
}
void MainWindow::stopAnimation() {
    discardGif();
    animationTimer_.stop();
    animationPlaying_ = false;
    animationEnded_ = false;
    animationLoops_ = 0;
}
void MainWindow::fullscreen() {
    // Commit a pending zoom edit before switching display modes.
    if (zoom_->lineEdit()->hasFocus())
        view_->setFocus();
    // Entering or leaving fullscreen discards manual zoom/pan, so a pending
    // double-click zoom toggle (with its pre-toggle fit/scroll memory) ends
    // here as well.
    zoomToggled_ = false;
    WindowTransition transition(this);
    if (isFullScreen()) {
        view_->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        view_->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        view_->viewport()->unsetCursor();
        view_->setProperty("hidePointer", false);
        applyWindowAppearance(false);
        if (fullscreenScreenChanged_) {
            restoreGeometry(windowGeometry_);
            fullscreenScreenChanged_ = false;
        }
        if (windowWasMaximized_)
            showMaximized();
        else
            showNormal();
        layout()->activate();
        // Cancel manual zoom/pan and recompute the window's browsing fit against
        // its restored client, including visible bars and the preview strip.
        view_->setFit(windowBrowsingFit_);
        view_->horizontalScrollBar()->setValue(0);
        view_->verticalScrollBar()->setValue(0);
    } else {
        windowBrowsingFit_ = view_->browsingFit();
        windowGeometry_ = saveGeometry();
        windowWasMaximized_ = isMaximized();
        applyWindowAppearance(true);
        view_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        view_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        view_->setSelection({});
        if (QSettings().value(QStringLiteral("fullscreen/hideCursor"), true).toBool())
            view_->viewport()->setCursor(Qt::BlankCursor);
        view_->setProperty("hidePointer",
                           QSettings().value(QStringLiteral("fullscreen/hideCursor"), true).toBool());
        const auto screenName = QSettings().value(QStringLiteral("fullscreen/screen")).toString();
        for (auto *target : QGuiApplication::screens())
            if (!screenName.isEmpty() && target->name() == screenName && target != screen()) {
                setScreen(target);
                setGeometry(target->geometry());
                fullscreenScreenChanged_ = true;
                break;
            }
        showFullScreen();
        layout()->activate();
        view_->setFit(ImageView::fullscreenFit());
    }
    updateStatus();
    syncFitActions();
}
void MainWindow::configureCaptureShortcut() {
    if (auto *action = actions_.value(QStringLiteral("capture"))) {
        const auto sequence = QKeySequence::fromString(
            QSettings()
                .value(QStringLiteral("capture/shortcut"), QStringLiteral("Ctrl+Shift+F12"))
                .toString(),
            QKeySequence::PortableText);
        const bool global = QSettings().value(QStringLiteral("capture/globalShortcut"), false).toBool();
        const auto error = configureGlobalCaptureShortcut(this, global ? sequence : QKeySequence(),
                                                          [this] { dispatch(QStringLiteral("capture")); });
        action->setShortcut(global && error.isEmpty() ? QKeySequence() : sequence);
        action->setToolTip(error.isEmpty() ? sequence.toString(QKeySequence::NativeText) : error);
    }
}
void MainWindow::advanceSlideshow() {
    if (activity_.busy() || deferredOpen_ || QApplication::activeModalWidget() || !indexReady_ || files_.isEmpty())
        return;
    QSettings settings;
    const auto next = slideshow_.next(files_, fileIndex_,
                                      settings.value(QStringLiteral("slideshow/random"), false).toBool(),
                                      settings.value(QStringLiteral("slideshow/repeat"), true).toBool());
    if (next.finished) {
        slideshow_.stop();
        if (slideshowFullscreen_ && isFullScreen())
            fullscreen();
        slideshowFullscreen_ = false;
    } else if (!next.path.isEmpty())
        openFolderPath(next.path, settings.value(QStringLiteral("slideshow/repeat"), true).toBool());
}
void MainWindow::openFolderPath(QString path, bool wrap, bool checkChanges) {
    const auto index = filePositions_.value(path, -1);
    if (index < 0) { openPath(std::move(path), 0, checkChanges); return; }
    auto traversal = FolderTraversal::start(files_, index-1, 1, wrap, document_.path);
    if (traversal) openRequested({std::move(path), 0, checkChanges, std::move(traversal)});
}
void MainWindow::startSlideshow(bool dialog) {
    if (slideshow_.active()) {
        slideshow_.stop();
        if (slideshowFullscreen_ && isFullScreen())
            fullscreen();
        slideshowFullscreen_ = false;
        return;
    }
    if (dialog) {
        if (document_.empty()) {
            auto p = openImageFile(this, IX_TEXT("Slideshow – erstes Bild"), {}, registry_);
            if (p.isEmpty())
                return;
            openPath(p);
        }
        bool ok = false;
        double secs = QInputDialog::getDouble(
            this, IX_TEXT("Slideshow"), IX_TEXT("Automatischer Bildwechsel nach (Sekunden):"),
            QSettings().value(QStringLiteral("slideshow/seconds"), 5).toDouble(), .1, 3600, 1, &ok);
        if (!ok)
            return;
        QSettings().setValue(QStringLiteral("slideshow/seconds"), secs);
        slideshow_.setInterval(int(secs * 1000));
    }
    if (!document_.empty() || activity_.busy()) {
        slideshowFullscreen_ =
            QSettings().value(QStringLiteral("slideshow/fullscreen"), true).toBool() && !isFullScreen();
        if (slideshowFullscreen_)
            fullscreen();
        slideshow_.start();
    }
}
void MainWindow::dispatch(const QString &cmd) {
    if (cmd == QStringLiteral("next") || cmd == QStringLiteral("previous")) {
        if (!QApplication::activeModalWidget() && (!document_.path.isEmpty() || !document_.empty() || activity_.workerActive()))
            navigate(cmd == QStringLiteral("next") ? 1 : -1);
        return;
    }
    const bool closingFrame = cmd == QStringLiteral("exit") && !isFullScreen() && activeOpen_ && activeOpen_->animationFrame;
    if (activity_.busy() && !closingFrame) {
        showBusyHint(true);
        return;
    }
    if (QApplication::activeModalWidget())
        return;
    // The picker arms exactly one click; any other command disarms it without
    // side effects, so a stray mode can never shadow selection, pan or zoom.
    if (cmd != QStringLiteral("colorPicker") && view_->colorPicking()) {
        view_->setColorPicking(false);
        updateStatus();
    }
    if (cmd == QStringLiteral("open")) {
        auto p = openImageFile(this, IX_TEXT("Öffnen"),
                               QSettings().value(QStringLiteral("files/directory")).toString(), registry_);
        if (!p.isEmpty())
            openPath(p);
        return;
    }
    if (cmd == QStringLiteral("exit")) {
        if (isFullScreen())
            fullscreen();
        else
            close();
        return;
    }
    if (cmd == QStringLiteral("new")) {
        if (!confirmDiscard())
            return;
        ImageDocument d;
        if (newImageDialog(this, d)) {
            stopAnimation();
            installDocument(std::move(d));
        }
        return;
    }
    if (cmd == QStringLiteral("settings") || cmd == QStringLiteral("cropSettings") ||
        cmd == QStringLiteral("toolbarSettings") || cmd == QStringLiteral("fullscreenSettings") ||
        cmd == QStringLiteral("performanceSettings") || cmd == QStringLiteral("languageSettings")) {
        const QSettings before;
        const auto fit = before.value(QStringLiteral("view/fit"), int(ImageView::Fit::LargeOnly)).toInt();
        const auto sort = before.value(QStringLiteral("navigation/sort"), 0).toInt();
        const auto reverse = before.value(QStringLiteral("navigation/reverse"), false).toBool();
        const auto unreadable = unreadableFiles_;
        const auto manage = before.value(QStringLiteral("color/manage"), true).toBool();
        const auto sharpen = displaySharpen_;
        const auto fullscreenFitBefore = ImageView::fullscreenFit();
        SettingsDialog dialog(this);
        if (cmd == QStringLiteral("cropSettings"))
            dialog.selectPage(QStringLiteral("cropSettingsPage"));
        else if (cmd == QStringLiteral("toolbarSettings"))
            dialog.selectPage(QStringLiteral("toolbar/iconSize"));
        else if (cmd == QStringLiteral("fullscreenSettings"))
            dialog.selectPage(QStringLiteral("fullscreen/fit"));
        else if (cmd == QStringLiteral("languageSettings"))
            dialog.selectPage(QStringLiteral("ui/language"));
        else if (cmd == QStringLiteral("performanceSettings"))
            dialog.selectPage(QStringLiteral("performance/imageCacheMiB"));
        else
            dialog.selectPage(before.value(QStringLiteral("ui/lastSettingsPage")).toString());
        if (dialog.exec() == QDialog::Accepted) {
            const QSettings after;
            const auto language = after.value(QStringLiteral("ui/language"), uiLanguage()).toString();
            const auto requestedFit = after.value(QStringLiteral("view/fit"), int(ImageView::Fit::LargeOnly)).toInt();
            const auto currentWindowFit = isFullScreen() ? windowBrowsingFit_ : view_->browsingFit();
            // An unchanged dialog can still confirm a newer choice from another window.
            const bool updateFit = fit != requestedFit || int(currentWindowFit) != requestedFit;
            const bool updateFullscreenFit = isFullScreen() && fullscreenFitBefore != ImageView::fullscreenFit();
            if (!dialog.hasChanges() && !updateFit && !updateFullscreenFit && language == uiLanguage()) return;
            if (language != uiLanguage()) applyInterfaceLanguage(language);
            if (updateFullscreenFit) view_->setFit(ImageView::fullscreenFit());
            applySettings(updateFit);
            if (sort != after.value(QStringLiteral("navigation/sort"), 0).toInt() ||
                reverse != after.value(QStringLiteral("navigation/reverse"), false).toBool() ||
                unreadable != unreadableFiles_)
                refreshFiles(true);
            if (manage != after.value(QStringLiteral("color/manage"), true).toBool() || sharpen != displaySharpen_)
                displayCurrent();
        }
        return;
    }
    if (cmd == QStringLiteral("cropAspect")) {
        if (!document_.empty())
            if (auto *menu = findChild<QMenu *>(QStringLiteral("cropAspectMenu"))) menu->popup(QCursor::pos());
        return;
    }
    if (cmd == QStringLiteral("minimize")) {
        showMinimized();
        return;
    }
    if (cmd == QStringLiteral("onTop")) {
        bool top = actions_[cmd]->isChecked();
        setWindowFlag(Qt::WindowStaysOnTopHint, top);
        show();
        return;
    }
    if (cmd == QStringLiteral("statusbar") || cmd == QStringLiteral("toolbar") ||
        cmd == QStringLiteral("menubar")) {
        bool visible = actions_[cmd]->isChecked();
        if (cmd == QStringLiteral("statusbar"))
            statusBar()->setVisible(visible);
        else if (cmd == QStringLiteral("toolbar"))
            toolbar_->setVisible(visible);
        else
            menuBar()->setVisible(visible);
        QSettings().setValue(QStringLiteral("window/") + cmd, visible);
        return;
    }
    if (cmd == QStringLiteral("titlebar")) {
        setWindowFlag(Qt::FramelessWindowHint, !actions_[cmd]->isChecked());
        show();
        return;
    }
    if (cmd == QStringLiteral("batch")) {
        PipelineDialog dialog(document_.empty() || document_.path.isEmpty() ? QStringList()
                                                                           : QStringList{document_.path},
                              this, cacheRoot_);
        dialog.exec();
        ImageLoadCache::clear();
        reconcileFilePath();
        refreshFiles(true);
        return;
    }
    if (cmd == QStringLiteral("find")) {
        activity_.begin(DocumentActivity::Phase::Files);
        auto release = qScopeGuard([this] { activity_.finish(); refreshState(); });
        slideshow_.stop(); stopAnimation(); refreshState();
        QString dir = QFileDialog::getExistingDirectory(this, IX_TEXT("Dateien suchen"));
        if (dir.isEmpty())
            return;
        const auto matches = runGuiWorker([dir, registry = registry_] {
            QDir folder(dir);
            QStringList patterns;
            for (const auto &ext : registry.extensions()) patterns << QStringLiteral("*.") + ext;
            QStringList found;
            for (const auto &file : folder.entryList(patterns, QDir::Files)) found << folder.filePath(file);
            return found;
        });
        libraryDialog(this, matches, [this](const QString &path) { openPath(path); });
        reconcileFilePath();
        return;
    }
    if (cmd == QStringLiteral("thumbnails")) {
        if (files_.isEmpty()) {
            dispatch(QStringLiteral("find"));
            return;
        }
        libraryDialog(this, files_, [this](const QString &path) { openPath(path); });
        reconcileFilePath();
        return;
    }
    if (cmd == QStringLiteral("slideshow") || cmd == QStringLiteral("slideshowDialog")) {
        startSlideshow(cmd == QStringLiteral("slideshowDialog"));
        return;
    }
    if (cmd == QStringLiteral("clearClipboard")) {
        QApplication::clipboard()->clear();
        refreshState();
        return;
    }
    if (cmd == QStringLiteral("paste")) {
        auto *cb = QApplication::clipboard();
        if (cb->mimeData() && cb->mimeData()->hasUrls()) {
            auto urls = cb->mimeData()->urls();
            if (!urls.isEmpty())
                openPath(urls.first().toLocalFile());
            return;
        }
        auto image = cb->image();
        if (!image.isNull() && confirmDiscard()) {
            if (!safeSize(image.size())) {
                showError(IX_TEXT("Zwischenablagebild zu groß."));
                return;
            }
            ImageDocument d;
            d.pixels = image;
            d.modified = true;
            installDocument(std::move(d));
        }
        return;
    }
    if (cmd == QStringLiteral("capture")) {
        if (!confirmDiscard())
            return;
        activity_.begin(DocumentActivity::Phase::Capture);
        refreshState();
        hide();
        QTimer::singleShot(
            std::clamp(QSettings().value(QStringLiteral("capture/delayMs"), 350).toInt(), 0, 10000), this,
            [this] {
                auto release = qScopeGuard([this] {
                    activity_.finish();
                    refreshState();
                });
                auto *screen = QSettings().value(QStringLiteral("capture/currentScreen"), true).toBool()
                                   ? QGuiApplication::screenAt(QCursor::pos())
                                   : QGuiApplication::primaryScreen();
                if (!screen)
                    screen = QGuiApplication::primaryScreen();
                auto img = screen ? screen->grabWindow(0).toImage() : QImage();
                show();
                if (img.isNull()) {
                    QString reason = IX_TEXT("Screenshot konnte nicht erstellt werden.");
#ifdef Q_OS_MACOS
                    reason += IX_TEXT(" Bitte die macOS-Berechtigung zur Bildschirmaufnahme prüfen.");
#elif defined(Q_OS_LINUX)
                    if (QGuiApplication::platformName().startsWith(QStringLiteral("wayland")))
                        reason += IX_TEXT(" Die globale Bildschirmaufnahme benötigt unter Wayland ein "
                                          "Portal; dieser Ablauf ist noch nicht implementiert.");
#endif
                    showError(reason);
                    return;
                }
                ImageDocument d;
                d.pixels = img;
                d.modified = true;
                installDocument(std::move(d));
            });
        return;
    }
    if (cmd == QStringLiteral("refresh")) {
        ImageLoadCache::clear();
        refreshFiles(true);
        // The black state of a removed file has nothing to re-read.
        if (!document_.path.isEmpty() && !isRemovalPlaceholder())
            openPath(document_.path);
        return;
    }
    if (cmd == QStringLiteral("first") || cmd == QStringLiteral("last") || cmd == QStringLiteral("random")) {
        if (!files_.isEmpty()) {
            const auto index = cmd == QStringLiteral("first") ? 0
                : cmd == QStringLiteral("last") ? files_.size() - 1
                                                : QRandomGenerator::global()->bounded(files_.size());
            if (files_.at(index) != document_.path)
                openFolderPath(files_.at(index), QSettings().value(QStringLiteral("navigation/wrap"), true).toBool());
        }
        return;
    }
    if (cmd == QStringLiteral("reopen")) {
        openPath(document_.path);
        return;
    }
    if (cmd == QStringLiteral("fullscreen")) {
        fullscreen();
        return;
    }
    if (document_.empty()) return;
    if (cmd == QStringLiteral("save") || cmd == QStringLiteral("saveAs") ||
        cmd == QStringLiteral("saveSelection")) {
        saveImage(cmd == QStringLiteral("saveSelection"), cmd != QStringLiteral("save"));
        return;
    }
    if (cmd == QStringLiteral("rename") || cmd == QStringLiteral("move") ||
        cmd == QStringLiteral("fileCopy") || cmd == QStringLiteral("delete")) {
        fileOperation(cmd);
        return;
    }
    if (cmd == QStringLiteral("undo") || cmd == QStringLiteral("redo")) {
        restoreHistory(cmd == QStringLiteral("redo"));
        return;
    }
    if (cmd == QStringLiteral("jpegTransform") || cmd == QStringLiteral("jpegCrop")) {
        if (document_.path.isEmpty() || document_.modified) {
            showError(IX_TEXT("Die verlustfreie JPEG-Operation verarbeitet die gespeicherte "
                              "Originaldatei. Bitte Änderungen zuerst speichern."));
            return;
        }
        if (document_.metadata &&
            document_.metadata->tags.value(QStringLiteral("Exif.Image.Orientation"), QStringLiteral("1")) !=
                QStringLiteral("1")) {
            showError(IX_TEXT("Verlustfreie Operation für JPEGs mit EXIF-Ausrichtung ungleich 1 ist "
                              "noch nicht unterstützt."));
            return;
        }
        JpegTransform transform = JpegTransform::Crop;
        auto crop = view_->selection();
        if (cmd == QStringLiteral("jpegTransform")) {
            bool ok = false;
            QStringList options{IX_TEXT("Links drehen"), IX_TEXT("Rechts drehen"), IX_TEXT("180 Grad drehen"),
                                IX_TEXT("Horizontal spiegeln"), IX_TEXT("Vertikal spiegeln")};
            auto chosen = QInputDialog::getItem(this, IX_TEXT("JPG - verlustfreie Rotation"),
                                                IX_TEXT("Transformation:"), options, 0, false, &ok);
            if (!ok)
                return;
            transform = JpegTransform(options.indexOf(chosen));
        }
        QString target = QFileDialog::getSaveFileName(
            this, IX_TEXT("Verlustfreies JPEG speichern"),
            QFileInfo(document_.path)
                .dir()
                .filePath(QFileInfo(document_.path).completeBaseName() + QStringLiteral("_lossless.jpg")),
            QStringLiteral("JPEG (*.jpg *.jpeg)"));
        if (target.isEmpty())
            return;
        auto source = document_.path;
        const auto expectedSource = document_.sourceRevision.isEmpty() ? imageFileKey(source) : document_.sourceRevision;
        const auto expectedTarget = QFileInfo::exists(target) ? imageFileKey(target) : QString();
        auto registry = registry_;
        const bool manage = colorManage_, sharp = displaySharpen_;
        beginWork(
            [=] {
                auto error = transformJpeg(source, target, transform, crop, expectedTarget, expectedSource);
                if (!error.isEmpty())
                    return WorkResult{{}, {}, error};
                auto result = loadImage(registry, {target, 0, manage, sharp});
                return WorkResult{std::move(result.document), std::move(result.display), std::move(result.error)};
            },
            WorkMode::Load);
        return;
    }
    if (cmd == QStringLiteral("firstPage") || cmd == QStringLiteral("lastPage")) {
        if (document_.pageCount > 1)
            page((cmd == QStringLiteral("firstPage") ? 0 : document_.pageCount - 1) - document_.page);
        return;
    }
    if (cmd == QStringLiteral("focusZoom")) {
        if (toolbar_->isVisible()) {
            zoom_->setFocus();
            zoom_->lineEdit()->selectAll();
        }
        return;
    }
    if (cmd == QStringLiteral("copyFilename")) {
        if (!document_.path.isEmpty())
            QApplication::clipboard()->setText(document_.path);
        return;
    }
    if (cmd == QStringLiteral("newWindow")) {
        if (!document_.path.isEmpty() && !isRemovalPlaceholder()) {
            auto *other = new MainWindow;
            other->setAttribute(Qt::WA_DeleteOnClose);
            other->show();
            other->openPath(document_.path);
        }
        return;
    }
    if (cmd == QStringLiteral("resize")) {
        ResizeDialog dialog(document_.pixels, document_.dpiX(), this);
        if (dialog.exec() == QDialog::Accepted) {
            auto o = dialog.options();
            operation([o](const QImage &s) { return resample(s, o); }, true);
        }
        return;
    }
    if (cmd == QStringLiteral("left") || cmd == QStringLiteral("right")) {
        operation([cmd](const QImage &s) { return rotate(s, cmd == QStringLiteral("left") ? -90 : 90); });
        return;
    }
    if (cmd == QStringLiteral("rotate")) {
        stopAnimation();
        RotationDialog dialog(document_.pixels, this);
        if (dialog.exec() != QDialog::Accepted)
            return;
        auto o = dialog.options();
        auto d = document_;
        if (o.sharpen && d.pixels.pixelFormat().typeInterpretation() == QPixelFormat::FloatingPoint &&
            QMessageBox::warning(this, IX_TEXT("HDR-Bild schärfen"),
                                 IX_TEXT("Schärfen verarbeitet maximal 16 Bit pro Kanal. HDR-Werte "
                                         "außerhalb 0–1 werden begrenzt. Fortfahren?"),
                                 QMessageBox::Yes | QMessageBox::Cancel,
                                 QMessageBox::Cancel) != QMessageBox::Yes)
            return;
        bool manage = colorManage_,
             sharp = displaySharpen_;
        beginWork(
            [d, o, manage, sharp]() mutable {
                auto rotated = rotateImage(d.pixels, o);
                d.pixels = std::move(rotated.pixels);
                d.modified = true;
                auto display = displayImage(d.pixels, manage, sharp);
                return WorkResult{std::move(d), std::move(display), {}, rotated.selection};
            },
            WorkMode::Edit);
        return;
    }
    if (cmd == QStringLiteral("horizontal") || cmd == QStringLiteral("vertical")) {
        operation([cmd](const QImage &s) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
            auto result = s.flipped(cmd == QStringLiteral("horizontal") ? Qt::Horizontal : Qt::Vertical);
#else
            auto result = s.mirrored(cmd == QStringLiteral("horizontal"), cmd == QStringLiteral("vertical"));
#endif
            inheritImageProperties(s, result);
            return result;
        });
        return;
    }
    if (cmd == QStringLiteral("selection")) {
        auto r = view_->selection();
        if (selectionDialog(this, document_.pixels.size(), r))
            view_->setSelection(r);
        return;
    }
    if (cmd == QStringLiteral("restoreSelection")) {
        view_->setSelection(lastSelection_);
        return;
    }
    if (cmd == QStringLiteral("maximizeSelection")) {
        view_->setSelection(centeredMaximalSelection(document_.pixels.size(), view_->selection().size()));
        return;
    }
    if (cmd == QStringLiteral("invertSelection")) {
        invertedSelection_ = !invertedSelection_;
        if (auto *a = actions_.value(cmd))
            a->setChecked(invertedSelection_);
        return;
    }
    if (cmd == QStringLiteral("cropViewport")) {
        if (view_->horizontalScrollBar()->maximum() == 0 && view_->verticalScrollBar()->maximum() == 0)
            return;
        auto r = view_->visibleImageRect();
        if (r.isEmpty())
            return;
        operation([r](const QImage &s) {
            auto result = copyImageRegion(s,r);
            inheritImageProperties(s, result);
            return result;
        }, true);
        return;
    }
    if (cmd == QStringLiteral("autoSelect")) {
        stopAnimation();
        auto d = document_;
        // kAutoCropTolerance: video screenshots keep compression noise inside
        // their letterbox bars. Tolerance 0 stops the bounding box inside the
        // bar and leaves a visible margin behind.
        beginWork([d] { return WorkResult{d, {}, {}, autoCropRect(d.pixels, kAutoCropTolerance)}; },
                  WorkMode::Selection);
        return;
    }
    if (cmd == QStringLiteral("autoCrop")) {
        operation([](const QImage &s) {
            auto image = copyImageRegion(s, autoCropRect(s, kAutoCropTolerance));
            inheritImageProperties(s, image);
            return image;
        }, true);
        return;
    }
    if (cmd == QStringLiteral("copy")) {
        try {
            const auto region=view_->selection().isEmpty() ? document_.pixels.rect() : view_->selection();
            if (qint64(region.width())*region.height()*std::max(1,document_.pixels.depth()/8)>imageMemoryLimit()/8)
                throw std::runtime_error("Zwischenablage benötigt vollständige RAM-Puffer; bitte zuerst verkleinern.");
            auto image=copyImageRegion(document_.pixels,region);
            QApplication::clipboard()->setImage(image);
        } catch (const std::exception &error) { QMessageBox::warning(this,IX_TEXT("Bild bearbeiten"),localized(QString::fromUtf8(error.what()))); }
        return;
    }
    if (cmd == QStringLiteral("cut") || cmd == QStringLiteral("cutOutside") ||
        cmd == QStringLiteral("crop")) {
        auto r = view_->selection();
        if (r.isEmpty())
            return;
        if (cmd == QStringLiteral("cut")) {
            try {
                if (qint64(r.width())*r.height()*std::max(1,document_.pixels.depth()/8)>imageMemoryLimit()/8)
                    throw std::runtime_error("Zwischenablage benötigt vollständige RAM-Puffer; bitte zuerst verkleinern.");
                QApplication::clipboard()->setImage(copyImageRegion(document_.pixels,r));
            } catch (const std::exception &error) { QMessageBox::warning(this,IX_TEXT("Bild bearbeiten"),localized(QString::fromUtf8(error.what()))); return; }
        }
        QColor background = view_->background;
        operation([=](const QImage &s) {
            if (cmd == QStringLiteral("crop")) {
                auto image = copyImageRegion(s,r);
                inheritImageProperties(s, image);
                return image;
            }
            QImage out = s.convertToFormat(s.depth() > 32 ? QImage::Format_RGBA64 : QImage::Format_ARGB32);
            QPainter p(&out);
            p.setCompositionMode(QPainter::CompositionMode_Source);
            if (cmd == QStringLiteral("cut"))
                p.fillRect(r, background);
            else {
                QRegion region(s.rect());
                region -= r;
                p.setClipRegion(region);
                p.fillRect(s.rect(), background);
            }
            p.end();
            inheritImageProperties(s, out);
            return out;
        }, cmd == QStringLiteral("crop"));
        return;
    }
    if (cmd == QStringLiteral("grid")) {
        view_->grid = actions_[cmd]->isChecked();
        view_->viewport()->update();
        return;
    }
    if (cmd == QStringLiteral("clear")) {
        if (confirmDiscard()) {
            stopAnimation();
            installDocument({});
        }
        return;
    }
    if (cmd == QStringLiteral("captureViewport")) {
        if (!confirmDiscard())
            return;
        ImageDocument d;
        d.pixels = view_->screenshot();
        d.modified = true;
        installDocument(std::move(d));
        return;
    }
    if (cmd == QStringLiteral("canvas")) {
        int l = 10, r = 10, t = 10, b = 10;
        QColor c = Qt::white;
        if (canvasDialog(this, l, r, t, b, c))
            operation([=](const QImage &s) { return canvas(s, l, r, t, b, c); });
        return;
    }
    if (cmd.startsWith(QStringLiteral("channel"))) {
        int channelIndex = cmd.right(1).toInt();
        effect([channelIndex](const QImage &s) { return channel(s, channelIndex); });
        return;
    }
    if (cmd.startsWith(QStringLiteral("negative"))) {
        int channelIndex = cmd.endsWith(QStringLiteral("All")) ? -1 : cmd.right(1).toInt();
        effect([channelIndex](const QImage &s) { return negative(s, channelIndex); });
        return;
    }
    if (cmd.startsWith(QStringLiteral("swap"))) {
        int a = cmd.mid(4, 1).toInt(), b = cmd.mid(5, 1).toInt();
        effect([a, b](const QImage &s) { return swapChannels(s, a, b); });
        return;
    }
    if (cmd == QStringLiteral("cycleBRG") || cmd == QStringLiteral("cycleGBR")) {
        effect([cmd](const QImage &s) {
            return cmd == QStringLiteral("cycleBRG") ? swapChannels(swapChannels(s, 0, 2), 1, 2)
                                                     : swapChannels(swapChannels(s, 0, 1), 1, 2);
        });
        return;
    }
    if (cmd == QStringLiteral("grayscale")) {
        effect(grayscale);
        return;
    }
    if (cmd == QStringLiteral("colors")) {
        ColorDialog dialog(document_.pixels, this);
        connect(&dialog, &ColorDialog::applyRequested, this, [this, &dialog](ColorAdjust values) {
            dialog.setEnabled(false);
            effect([=](const QImage &s) { return adjustColors(s, values); });
        });
        connect(&worker_, &QFutureWatcherBase::finished, &dialog, [this, &dialog] {
            dialog.setEnabled(true);
            dialog.setImage(document_.pixels);
        });
        if (dialog.exec() == QDialog::Accepted) {
            auto values = dialog.values();
            effect([=](const QImage &s) { return adjustColors(s, values); });
        }
        return;
    }
    if (cmd == QStringLiteral("autoCorrect")) {
        effect(autoCorrect);
        return;
    }
    if (cmd == QStringLiteral("sharpen")) {
        effect([](const QImage &s) { return convolve(s, {0, -1, 0, -1, 5, -1, 0, -1, 0}, 3); });
        return;
    }
    if (cmd == QStringLiteral("redEye")) {
        auto r = view_->selection();
        operation([r](const QImage &s) {
            auto result = s.convertToFormat(QImage::Format_RGBA64);
            for (int y = r.top(); y <= r.bottom(); ++y) {
                auto *row = reinterpret_cast<QRgba64 *>(result.scanLine(y));
                for (int x = r.left(); x <= r.right(); ++x) {
                    auto p = row[x];
                    if (p.red() > 1.5 * (p.green() + p.blue()) / 2)
                        row[x] =
                            QRgba64::fromRgba64((p.green() + p.blue()) / 2, p.green(), p.blue(), p.alpha());
                }
            }
            inheritImageProperties(s, result);
            return result;
        });
        return;
    }
    if (cmd == QStringLiteral("increaseDepth")) {
        bool ok = false;
        auto choice = QInputDialog::getItem(
            this, IX_TEXT("Farbtiefe erhöhen"), IX_TEXT("Farbtiefe:"),
            {QStringLiteral("24 BPP"), QStringLiteral("32 BPP (Alpha)"), IX_TEXT("64 BPP (16 Bit je Kanal)")},
            0, false, &ok);
        if (ok)
            operation([choice](const QImage &s) {
                auto img =
                    s.convertToFormat(choice.startsWith(QStringLiteral("24"))   ? QImage::Format_RGB888
                                      : choice.startsWith(QStringLiteral("32")) ? QImage::Format_ARGB32
                                                                                : QImage::Format_RGBA64);
                inheritImageProperties(s, img);
                return img;
            });
        return;
    }
    if (cmd == QStringLiteral("reduceDepth")) {
        bool ok = false;
        auto choice =
            QInputDialog::getItem(this, IX_TEXT("Farbtiefe reduzieren"), IX_TEXT("Farbtiefe:"),
                                  {QStringLiteral("24 BPP"), IX_TEXT("256 Farben (8 BPP)"),
                                   IX_TEXT("256 Graustufen (8 BPP)"), IX_TEXT("Schwarz/Weiß (1 BPP)")},
                                  0, false, &ok);
        if (ok)
            operation([choice](const QImage &s) {
                auto fmt = choice.startsWith(QStringLiteral("24"))    ? QImage::Format_RGB888
                           : choice.startsWith(IX_TEXT("256 Farben")) ? QImage::Format_Indexed8
                           : choice.startsWith(IX_TEXT("256 Grau"))   ? QImage::Format_Grayscale8
                                                                      : QImage::Format_Mono;
                auto image = s.convertToFormat(fmt, Qt::AutoColor | Qt::DiffuseDither);
                inheritImageProperties(s, image);
                return image;
            });
        return;
    }
    if (cmd == QStringLiteral("info")) {
        imageInformation(this, document_);
        return;
    }
    if (cmd == QStringLiteral("histogram")) {
        histogramDialog(this, document_.pixels);
        return;
    }
    if (cmd == QStringLiteral("colorPicker")) {
        if (document_.empty())
            return;
        // Entering the mode never edits: it only arms the next click. Any other
        // command (including a second colorPicker while already picking) leaves
        // it cleanly; navigation and edits keep working afterwards.
        view_->setColorPicking(!view_->colorPicking());
        view_->setInformationOverlay(view_->colorPicking()
                                         ? IX_TEXT("Farbpipette: Klicke auf ein Pixel im Bild. Rechtsklick bricht ab.")
                                         : QString(),
                                     Qt::TopLeftCorner);
        return;
    }

    if (cmd == QStringLiteral("zoomIn")) {
        view_->setZoom(view_->zoom() * 1.25);
        return;
    }
    if (cmd == QStringLiteral("zoomOut")) {
        view_->setZoom(view_->zoom() * .8);
        return;
    }
    if (cmd == QStringLiteral("lockZoom")) {
        lockZoom_ = actions_[cmd]->isChecked();
        QSettings().setValue(QStringLiteral("view/lockZoom"), lockZoom_);
        return;
    }
    if (cmd == QStringLiteral("lockScroll")) {
        lockScroll_ = actions_[cmd]->isChecked();
        QSettings().setValue(QStringLiteral("view/lockScroll"), lockScroll_);
        return;
    }
    const auto *fitOption = viewFitOption(cmd == QStringLiteral("original") ? QStringLiteral("noFit") : cmd);
    if (fitOption) {
        if (fitOption->resize == FitWindowResize::Screen)
            resize(screen()->availableGeometry().size().boundedTo(document_.pixels.size() + QSize(20, 110)));
        if (isFullScreen()) windowBrowsingFit_ = fitOption->fit;
        view_->setFit(fitOption->fit);
        if (fitOption->resize == FitWindowResize::Image)
            resize((document_.pixels.size() + QSize(20, 110)).boundedTo(screen()->availableGeometry().size()));
        windowFitCommand_ = QString::fromLatin1(fitOption->command);
        QSettings settings;
        settings.setValue(QStringLiteral("view/fit"), int(fitOption->fit));
        settings.setValue(QStringLiteral("view/fitCommand"), windowFitCommand_);
        syncFitActions();
        return;
    }
    if (cmd == QStringLiteral("smooth") || cmd == QStringLiteral("smoothFit") ||
        cmd == QStringLiteral("center")) {
        const bool enabled = actions_.value(cmd)->isChecked();
        QSettings().setValue(QStringLiteral("view/") + cmd, enabled);
        if (cmd == QStringLiteral("center")) {
            view_->setCentered(isFullScreen() || enabled);
        } else {
            if (cmd == QStringLiteral("smooth"))
                smoothZoom_ = enabled;
            else
                smoothFit_ = enabled;
            view_->setSmooth(view_->fit() == ImageView::Fit::Original ? smoothZoom_ : smoothFit_);
        }
        return;
    }
    if (cmd == QStringLiteral("sharpenDisplay")) {
        displaySharpen_ = actions_[cmd]->isChecked();
        QSettings().setValue(QStringLiteral("view/sharpenDisplay"), displaySharpen_);
        displayCurrent();
        return;
    }
    if (cmd == QStringLiteral("animation")) {
        if (animationPlaying_) {
            animationTimer_.stop();
            animationPlaying_ = false;
            return;
        }
        if (!confirmDiscard() || !document_.animated)
            return;
        animationPlaying_ = true;
        if (animationEnded_) {
            animationEnded_ = false;
            animationLoops_ = 0;
            openPath(document_.path, 0, false);
        } else
            scheduleAnimation();
        return;
    }
    if (cmd == QStringLiteral("hotfolder")) {
        if (!watchedFolder_.isEmpty()) {
            hotfolder_.removePath(watchedFolder_);
            watchedFolder_.clear();
            pendingNavigation_ = 0;
            directoryDebounce_.stop();
            refreshFiles(true);
        } else {
            const auto directory = QFileInfo(document_.path).absolutePath();
            if (hotfolder_.addPath(directory))
                watchedFolder_ = directory;
            else
                showError(IX_TEXT("Ordner konnte nicht überwacht werden: %1").arg(directory));
        }
        actions_[cmd]->setChecked(!watchedFolder_.isEmpty());
        return;
    }
    if (cmd == QStringLiteral("extract")) {
        activity_.begin(DocumentActivity::Phase::Files);
        auto release = qScopeGuard([this] { activity_.finish(); refreshState(); });
        slideshow_.stop(); stopAnimation(); refreshState();
        QString directory = QFileDialog::getExistingDirectory(this, IX_TEXT("Extrahiere alle Bilder"));
        if (directory.isEmpty())
            return;
        QString path = document_.path;
        int count = document_.pageCount;
        auto registry = registry_;
        QProgressDialog progress(IX_TEXT("Bilder werden extrahiert …"), IX_TEXT("Abbrechen"), 0, count, this);
        progress.setWindowModality(Qt::ApplicationModal);
        auto cancel = std::make_shared<std::atomic_bool>(false);
        QFutureWatcher<QString> watcher;
        connect(&progress, &QProgressDialog::canceled, this, [cancel] { cancel->store(true); });
        connect(&watcher, &QFutureWatcherBase::finished, &progress, &QDialog::accept);
        watcher.setFuture(QtConcurrent::run([=] {
            for (int i = 0; i < count && !cancel->load(); ++i) {
                auto image = registry.read(path, i);
                if (!image.ok())
                    return image.error;
                auto name = QDir(directory).filePath(QStringLiteral("%1_%2.png")
                                                         .arg(QFileInfo(path).completeBaseName())
                                                         .arg(i + 1, 5, 10, QLatin1Char('0')));
                if (QFileInfo::exists(name))
                    return IX_TEXT("Zieldatei existiert bereits: ") + name;
                auto error = registry.save(image.document, name, QByteArray("png"), 95, true, QString());
                if (!error.isEmpty())
                    return error;
            }
            return QString();
        }));
        progress.exec();
        cancel->store(true);
        waitForGuiWorker(watcher);
        const auto error = watcher.future().takeResult();
        if (!error.isEmpty()) showError(error);
        return;
    }
    if (cmd == QStringLiteral("print")) {
        QPrinter printer;
        QPrintDialog dialog(&printer, this);
        if (dialog.exec() != QDialog::Accepted)
            return;
        QPainter painter(&printer);
        if (!painter.isActive()) {
            showError(IX_TEXT("Drucker konnte nicht geöffnet werden."));
            return;
        }
        QRect page = printer.pageLayout().paintRectPixels(printer.resolution());
        QSize size = fitPixelSize(document_.pixels.size(), page.size());
        QRect target(QPoint((page.width() - size.width()) / 2, (page.height() - size.height()) / 2), size);
        painter.drawImage(target, document_.pixels);
        return;
    }
    if (cmd == QStringLiteral("text")) {
        if (document_.empty())
            return;
        const QRect area =
            view_->selection().isEmpty() ? document_.pixels.rect() : view_->selection();
        // The dialog scales internally for its preview; the final application
        // renders the same overlay onto the full pixels.
        TextOverlay overlay;
        if (!textOverlayDialog(this, document_.pixels, area, overlay) || overlay.text.isEmpty())
            return;
        operation([=](const QImage &s) { return renderTextOverlay(s, overlay, area); });
        return;
    }
    if (cmd == QStringLiteral("hex")) {
        QFile file(document_.path);
        if (!file.open(QIODevice::ReadOnly)) {
            showError(file.errorString());
            return;
        }
        auto bytes = file.read(1024 * 1024);
        QString text;
        for (int i = 0; i < bytes.size(); i += 16) {
            auto line = bytes.mid(i, 16);
            text += QStringLiteral("%1  %2\n")
                        .arg(i, 8, 16, QLatin1Char('0'))
                        .arg(QString::fromLatin1(line.toHex(' ')));
        }
        QDialog d(this);
        d.setWindowTitle(IX_TEXT("HEX-Viewer (erste 1 MiB)"));
        d.resize(700, 550);
        auto *v = new QVBoxLayout(&d);
        auto *edit = new QPlainTextEdit(text);
        edit->setReadOnly(true);
        edit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        v->addWidget(edit);
        d.exec();
        return;
    }
    if (cmd == QStringLiteral("compare")) {
        QString path =
            openImageFile(this, IX_TEXT("Bilder vergleichen"),
                          QFileInfo(document_.path).absolutePath(), registry_);
        if (path.isEmpty())
            return;
        auto *other = new MainWindow;
        other->setAttribute(Qt::WA_DeleteOnClose);
        other->resize(size());
        other->show();
        other->openPath(path);
        return;
    }
    showError(IX_TEXT("Unbekannte Aktion: ") + cmd);
}
void MainWindow::closeEvent(QCloseEvent *e) {
    const bool closingFrame = activity_.workerActive() && activeOpen_ && activeOpen_->animationFrame &&
                              !document_.modified && loadCancelled_;
    if (activity_.busy() && !closingFrame) {
        e->ignore();
        return;
    }
    if (!confirmDiscard()) {
        e->ignore();
        return;
    }
    directoryDebounce_.stop();
    directoryIndex_->cancel();
    if (prefetchCancel_) prefetchCancel_->store(true);
    QSettings s;
    if (s.value(QStringLiteral("window/rememberGeometry"), true).toBool())
        s.setValue(QStringLiteral("window/geometry"),
                   isFullScreen() && !windowGeometry_.isEmpty() ? windowGeometry_ : saveGeometry());
    // Explicit commands and accepted settings persist fit immediately. An older
    // window must not overwrite a newer preference when it happens to close last.
    slideshow_.stop();
    if (closingFrame) loadCancelled_->store(true);
    stopAnimation();
    deferredOpenTimer_.stop();
    deferredOpen_.reset();
    e->accept();
}
void MainWindow::dragEnterEvent(QDragEnterEvent *e) {
    if (e->mimeData()->hasUrls())
        e->acceptProposedAction();
}
void MainWindow::dropEvent(QDropEvent *e) {
    auto urls = e->mimeData()->urls();
    if (!urls.isEmpty())
        openPath(urls.first().toLocalFile());
}
bool MainWindow::event(QEvent *event) {
    // QAction hover tips otherwise hide the image information in QStatusBar.
    // Keep tooltips available at the control without disturbing the status row.
    if (event->type() == QEvent::StatusTip) {
        event->accept();
        return true;
    }
    return QMainWindow::event(event);
}
bool MainWindow::eventFilter(QObject *object, QEvent *event) {
    if (zoom_ && object == zoom_->lineEdit() && event->type() == QEvent::FocusOut)
        commitZoomEdit();
    if (zoom_ && object == zoom_->lineEdit() &&
        (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress)) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter || key->key() == Qt::Key_Escape) {
            if (event->type() == QEvent::ShortcutOverride) {
                key->accept();
                return true;
            }
            if (key->key() != Qt::Key_Escape)
                commitZoomEdit();
            zoomEdited_ = false;
            zoom_->setEditText(QString::number(view_->zoom() * 100, 'f', 1));
            zoom_->lineEdit()->setModified(false);
            view_->setFocus();
            key->accept();
            return true;
        }
    }
    return QMainWindow::eventFilter(object, event);
}
void MainWindow::commitZoomEdit() {
    if (!std::exchange(zoomEdited_, false))
        return;
    zoom_->lineEdit()->setModified(false);
    if (activity_.busy())
        return;
    bool ok = false;
    double value = locale().toDouble(zoom_->currentText(), &ok);
    if (!ok)
        value = zoom_->currentText().toDouble(&ok);
    if (ok && value > 0)
        view_->setZoom(value / 100);
}
void MainWindow::keyPressEvent(QKeyEvent *e) {
    if (e->key() == Qt::Key_Escape && e->modifiers() == Qt::NoModifier && view_->colorPicking()) {
        // The armed pick is the innermost gesture: cancel it before fullscreen,
        // slideshow or close can consume the key.
        view_->setColorPicking(false);
        updateStatus();
        e->accept();
        return;
    }
    if (e->key() == Qt::Key_Escape) {
        if (isFullScreen())
            fullscreen();
        else if (slideshow_.active())
            slideshow_.stop();
        else
            close();
        return;
    }
    if (view_->handleKey(e)) {
        e->accept();
        return;
    }
    if (e->key() == Qt::Key_Plus || e->key() == Qt::Key_Equal) {
        dispatch(QStringLiteral("zoomIn"));
        return;
    }
    QMainWindow::keyPressEvent(e);
}
void MainWindow::applyControlSettings() {
    colorManage_ = QSettings().value(QStringLiteral("color/manage"), true).toBool();
    // Both settings are read live (view keys, double-click handler), so no
    // cached state to refresh. Reset the zoom toggle: a fit/zoom change made
    // through the dialog may otherwise restore a stale pre-toggle fit.
    zoomToggled_ = false;
    if (!document_.empty()) {
        refreshState();
        updateStatus();
    }
}
void MainWindow::toggleZoomAt(QPointF viewportPosition) {
    // Toggled in: restore the exact pre-toggle fit, zoom and scroll position.
    // Otherwise (or fit/zoom/scroll changed meanwhile): remember the current
    // state and zoom in by a noticeable step (x2, clamped to the 6400 %
    // ceiling) around the cursor.
    const bool zoomedIn = zoomToggled_ && view_->fit() == ImageView::Fit::Original;
    if (zoomedIn) {
        // setFit(Original) resets to 100 % without scroll memory, so restore
        // the stored zoom/scroll explicitly after re-entering Original mode.
        view_->setFit(fitBeforeToggle_);
        if (fitBeforeToggle_ == ImageView::Fit::Original) {
            view_->setZoom(zoomBeforeToggle_);
            view_->horizontalScrollBar()->setValue(scrollBeforeToggleX_);
            view_->verticalScrollBar()->setValue(scrollBeforeToggleY_);
        }
        zoomToggled_ = false;
        refreshState();
        updateStatus();
        syncFitActions();
        return;
    }
    fitBeforeToggle_ =
        view_->fit() == ImageView::Fit::Original ? view_->browsingFit() : view_->fit();
    zoomBeforeToggle_ = view_->zoom();
    scrollBeforeToggleX_ = view_->horizontalScrollBar()->value();
    scrollBeforeToggleY_ = view_->verticalScrollBar()->value();
    view_->zoomAt(std::min(view_->zoom() * 2.0, 64.0), viewportPosition);
    zoomToggled_ = true;
    refreshState();
    updateStatus();
    syncFitActions();
}
} // namespace ix
