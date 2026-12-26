// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/app_storage.h"
#include "core/batch_memory.h"
#include "core/batch_pipeline.h"
#include "core/codec_registry.h"
#include "core/directory_index_service.h"
#include "core/image_storage.h"
#include "core/jpegli_encoder.h"
#include "core/metadata.h"
#include "core/save_formats.h"
#include "core/save_options.h"
#include "core/localization.h"
#include "ui/image_view.h"
#include "ui/image_file_dialog.h"
#include "ui/main_window.h"
#include "ui/save_options_dialog.h"
#include "ui/settings_dialog.h"
#include <QBuffer>
#include <QColorSpace>
#include <QImageReader>
#include <QImageWriter>
#include <QLockFile>
#include <QSemaphore>
#include <QtTest>
#include <QtWidgets>
#include <QtConcurrent>
#include <algorithm>
#include <cmath>
#include <thread>
#ifdef IX_TEST_EXIV2
#include <exiv2/exiv2.hpp>
#endif

namespace {
QImage sample() {
    QImage image(129, 83, QImage::Format_RGB32);
    for (int y=0;y<image.height();++y) for (int x=0;x<image.width();++x)
        image.setPixel(x,y,qRgb((x*29+y*7)%256,(x*13+y*31)%256,(x*3+y*17)%256));
    image.setColorSpace(QColorSpace::DisplayP3);
    image.setDotsPerMeterX(11811); image.setDotsPerMeterY(5906);
    return image;
}
QByteArray contents(const QString &path) { QFile file(path); if(!file.open(QIODevice::ReadOnly)) return {}; return file.readAll(); }
double error(const QImage &a,const QImage &b) {
    double result=0;
    for(int y=0;y<a.height();++y) for(int x=0;x<a.width();++x) {
        const auto p=a.pixelColor(x,y),q=b.pixelColor(x,y);
        result+=std::pow(p.red()-q.red(),2)+std::pow(p.green()-q.green(),2)+std::pow(p.blue()-q.blue(),2);
    }
    return result/(a.width()*a.height()*3.0);
}
}
class SavingTests : public QObject {
    Q_OBJECT
    QTemporaryDir temp_;
    // Exercise the real chooser and confirmation sequence without accepting
    // any overwrite, deletion or unexpected warning.
    QString dispatchSave(ix::MainWindow &window, const QString &command, const QString &target,
                         int quality = -1, const QString &filterOverride = {}) {
        QTimer driver;
        bool submitted = false;
        QString message;
        connect(&driver, &QTimer::timeout, &window, [&] {
            auto *modal = QApplication::activeModalWidget();
            if (auto *box = qobject_cast<QMessageBox *>(modal)) {
                if (auto *save = box->button(QMessageBox::Save)) save->click();
                else { message = box->text(); box->reject(); }
            } else if (auto *input = qobject_cast<QInputDialog *>(modal)) {
                input->accept();
            } else if (auto *picker = qobject_cast<QFileDialog *>(modal)) {
                if (submitted) { picker->reject(); return; }
                submitted = true;
                const auto type = target.endsWith(QStringLiteral(".png")) ? QStringLiteral("PNG") : QStringLiteral("JPEG");
                const auto filter = picker->nameFilters().filter(filterOverride.isEmpty() ? type : filterOverride).value(0);
                picker->selectNameFilter(filter);
                picker->filterSelected(filter);
                if (quality >= 0) {
                    auto *slider = picker->findChild<QSlider *>(QStringLiteral("compressionQuality"));
                    if (!slider || !slider->isEnabled()) {
                        message = QStringLiteral("Missing JPEG quality slider");
                        picker->reject();
                        return;
                    }
                    slider->setValue(quality);
                }
                auto *edit = picker->findChild<QLineEdit *>(QStringLiteral("fileNameEdit"));
                if (edit) { edit->setCompleter(nullptr); edit->clearFocus(); }
                picker->selectFile(target);
                QMetaObject::invokeMethod(picker, "accept", Qt::QueuedConnection);
            }
        });
        driver.start(20);
        window.dispatch(command);
        return message;
    }
  private slots:
    void initTestCase() {
        QVERIFY(temp_.isValid());
        QCoreApplication::setOrganizationName(QStringLiteral("IxViewSavingTests"));
        QCoreApplication::setApplicationName(QStringLiteral("Isolated"));
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp_.path());
        qApp->setProperty("ixStorageHome",temp_.filePath(QStringLiteral("home")));
        qApp->setProperty("ixStorageData",temp_.filePath(QStringLiteral("data")));
        qApp->setProperty("ixStorageCache",temp_.filePath(QStringLiteral("cache")));
        QStandardPaths::setTestModeEnabled(true);
        ix::initializeImageMemoryLimit(512); ix::configureImageStorage({false});
        QVERIFY(ix::setUiLanguage(QStringLiteral("de")));
    }
    void init() {
        QSettings().clear();
        QSettings().setValue(QStringLiteral("view/previewStrip"),false);
        QSettings().setValue(QStringLiteral("performance/swapEnabled"),false);
        // This suite asserts the jpegli save path (byte-identical output to
        // writeJpegli). The experimental encoder is off by default, so opt in
        // explicitly here; the default-off behaviour has its own test.
        QSettings().setValue(QStringLiteral("experimental/jpegli"),true);
    }
    void jpegWorkerWarmupAllowsSubsequentQtIo() {
        QSettings().setValue(QStringLiteral("experimental/jpegli"), false);
        QTest::failOnWarning(QRegularExpression(QStringLiteral("QObject::moveToThread:.*")));
        const auto error = QtConcurrent::run([] { return ix::warmJpegEncoder(); }).result();
        QVERIFY2(error.isEmpty(), qPrintable(error));
#ifdef Q_OS_WIN
        const QDir app(QCoreApplication::applicationDirPath());
        if (app.exists(QStringLiteral("uxzview-portable-layout"))) {
            QPluginLoader loader(app.filePath(QStringLiteral("imageformats/qjpeg.dll")));
            QVERIFY(loader.instance());
            QCOMPARE(loader.instance()->thread(), qApp->thread());
        }
#endif
        QByteArray bytes;
        QBuffer output(&bytes);
        QVERIFY(output.open(QIODevice::WriteOnly));
        QVERIFY(sample().save(&output, "JPEG", 35));
        QCOMPARE(QImage::fromData(bytes).size(), sample().size());
    }
    void saveAsAvifToJpeg() {
        if (!ix::CodecRegistry::canWrite("avif")) QSKIP("AVIF writer unavailable");
        QSettings().setValue(QStringLiteral("experimental/jpegli"), false);
        const auto source = temp_.filePath(QStringLiteral("opaque~mv2.avif"));
        const auto target = temp_.filePath(QStringLiteral("opaque~mv2.jpg"));
        auto pixels = sample().convertToFormat(QImage::Format_ARGB32);
        pixels.setColorSpace({});
        QVERIFY(pixels.save(source));
        const auto original = contents(source);
        ix::MainWindow window;
        window.show();
        window.openPath(source);
        QTRY_VERIFY(!window.isBusy() && window.document().path == source);
        bool seen = false;
        QString selected, message;
        QTimer driver;
        connect(&driver, &QTimer::timeout, &window, [&] {
            auto *modal = QApplication::activeModalWidget();
            if (auto *picker = qobject_cast<QFileDialog *>(modal)) {
                if (seen) { picker->reject(); return; }
                seen = true;
                const auto filter = picker->nameFilters().filter(QStringLiteral("JPEG")).value(0);
                picker->selectNameFilter(filter);
                picker->filterSelected(filter);
                selected = picker->selectedFiles().value(0);
                if (selected == target) QMetaObject::invokeMethod(picker, "accept", Qt::QueuedConnection);
                else picker->reject();
            } else if (auto *box = qobject_cast<QMessageBox *>(modal)) {
                message = box->text();
                box->reject();
            }
        });
        driver.start(20);
        window.dispatch(QStringLiteral("saveAs"));
        driver.stop();
        QVERIFY(seen);
        QCOMPARE(selected, target);
        QVERIFY2(message.isEmpty(), qPrintable(message));
        QCOMPARE(contents(source), original);
        QImageReader reader(target);
        QCOMPARE(reader.format(), QByteArray("jpeg"));
        QCOMPARE(reader.read().size(), pixels.size());
        QCOMPARE(window.document().path, target);
        QTRY_COMPARE(QSettings().value(QStringLiteral("files/saved")).toStringList().value(0), target);
    }
    void saveAsKeepsFilenameAfterFolderChange_data() {
        QTest::addColumn<bool>("useProfile");
        QTest::newRow("format-picker") << false;
        QTest::newRow("jpeg-profile-and-edited-name") << true;
    }
    void saveAsKeepsFilenameAfterFolderChange() {
        QFETCH(bool, useProfile);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto source = dir.filePath(QStringLiteral("Bild.v2.png"));
        const auto destination = dir.filePath(QStringLiteral("Export"));
        const auto folder = QDir(destination).filePath(QStringLiteral("Album.png"));
        const auto stem = useProfile ? QStringLiteral("Eigener Name.v3") : QStringLiteral("Bild.v2");
        const auto target = QDir(destination).filePath(stem + QStringLiteral(".jpg"));
        QVERIFY(QDir().mkpath(folder));
        QVERIFY(sample().save(source));
        const auto original = contents(source);
        QSettings().setValue(QStringLiteral("save/companion"), useProfile);
        if (useProfile)
            ix::storeSaveProfiles({{QStringLiteral("JPEG"), ix::defaultSaveOptions("jpeg").toJson()}});
        ix::MainWindow window;
        window.show();
        window.openPath(source);
        QTRY_VERIFY(!window.isBusy() && window.document().path == source);

        bool seen = false;
        QTimer driver;
        connect(&driver, &QTimer::timeout, &window, [&] {
            auto *modal = QApplication::activeModalWidget();
            if (auto *box = qobject_cast<QMessageBox *>(modal)) { box->reject(); return; }
            auto *picker = qobject_cast<QFileDialog *>(modal);
            if (!picker) return;
            if (seen) { picker->reject(); return; }
            seen = true;
            auto cancel = qScopeGuard([&] { picker->reject(); });
            auto *edit = picker->findChild<QLineEdit *>(QStringLiteral("fileNameEdit"));
            auto *view = picker->findChild<QListView *>(QStringLiteral("listView"));
            QVERIFY(edit && view);
            auto *model = qobject_cast<QFileSystemModel *>(view->model());
            QVERIFY(model);
            picker->setDirectory(destination);
            if (useProfile) edit->setText(stem + QStringLiteral(".png"));
            view->setFocus();
            // Windows can report the last folder with the default suffix appended
            // while the filename field still shows the intended export name.
            const auto index = model->index(folder);
            QVERIFY(index.isValid());
            view->selectionModel()->select(index, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
            QCOMPARE(picker->selectedFiles(), QStringList{folder});
            QCOMPARE(edit->text(), stem + QStringLiteral(".png"));
            if (useProfile) {
                auto *load = picker->findChild<QPushButton *>(QStringLiteral("compressionProfileLoad"));
                QVERIFY(load && load->isEnabled());
                load->click();
            } else {
                const auto filter = picker->nameFilters().filter(QStringLiteral("JPEG")).value(0);
                // Deliver the native notification with the folder still selected.
                picker->filterSelected(filter);
                picker->selectNameFilter(filter);
            }
            QCOMPARE(edit->text(), stem + QStringLiteral(".jpg"));
            QCOMPARE(picker->selectedFiles(), QStringList{target});
            cancel.dismiss();
            QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection);
        });
        driver.start(20);
        window.dispatch(QStringLiteral("saveAs"));
        driver.stop();
        QVERIFY(seen);
        QCOMPARE(contents(source), original);
        QCOMPARE(QImageReader(target).format(), QByteArray("jpeg"));
        QCOMPARE(window.document().path, source);
    }
    void jpegSliderSavesWhilePortableProfileIsBusy() {
        QSettings settings;
        settings.setValue(QStringLiteral("experimental/jpegli"), false);
        settings.setValue(QStringLiteral("save/companion"), true);
        settings.sync();
        const auto previous = ix::loadSaveOptions("jpeg");
        const auto restore = qScopeGuard([&] { ix::storeSaveOptions(previous); });
        ix::storeSaveOptions(ix::defaultSaveOptions("jpeg"));
        const auto input = temp_.filePath(QStringLiteral("slider-source.png"));
        const auto first = temp_.filePath(QStringLiteral("slider-first.jpg"));
        const auto second = temp_.filePath(QStringLiteral("slider-second.jpg"));
        QVERIFY(sample().save(input));
        ix::MainWindow window;
        window.show();
        window.openPath(input);
        QTRY_VERIFY(!window.isBusy() && window.document().path == input);
        QTRY_COMPARE(settings.value(QStringLiteral("files/recent")).toStringList().value(0), input);

        const auto lockPath = settings.fileName() + QStringLiteral(".lock");
        QSemaphore ready, release;
        std::atomic_bool locked = false, timedOut = false;
        std::thread holder([&] {
            QLockFile lock(lockPath);
            locked = lock.tryLock(1000);
            ready.release();
            timedOut = !release.tryAcquire(1, 6000);
        });
        const auto unblock = qScopeGuard([&] {
            if (holder.joinable()) { release.release(); holder.join(); }
        });
        ready.acquire();
        QVERIFY(locked.load());
        const auto save = QStringLiteral("saveAs");
        QVERIFY(dispatchSave(window, save, first, 65).isEmpty());
        QCOMPARE(ix::loadSaveOptions("jpeg").quality, 65);
        QVERIFY(dispatchSave(window, save, second, 38).isEmpty());
        QCOMPARE(ix::loadSaveOptions("jpeg").quality, 38);
        QVERIFY(!QImage(first).isNull() && !QImage(second).isNull());
        QVERIFY(QFileInfo(second).size() < QFileInfo(first).size());
        release.release();
        holder.join();
        QVERIFY2(!timedOut.load(), "Image export waited for the settings file lock");
        QTRY_COMPARE(settings.value(QStringLiteral("save/options/jpeg")).toJsonObject()
                         .value(QStringLiteral("quality")).toInt(), 38);
        QTRY_COMPARE(settings.value(QStringLiteral("files/saved")).toStringList().mid(0, 2),
                     QStringList({second, first}));
    }
    void manualJpegSaveDoesNotQueueBehindOtherJobs() {
        QSettings().setValue(QStringLiteral("experimental/jpegli"), false);
        const auto previous = ix::loadSaveOptions("jpeg");
        const auto restore = qScopeGuard([&] { ix::storeSaveOptions(previous); });
        ix::storeSaveOptions(ix::defaultSaveOptions("jpeg"));
        const auto source = temp_.filePath(QStringLiteral("busy-worker.png"));
        const auto target = temp_.filePath(QStringLiteral("busy-worker.jpg"));
        QVERIFY(sample().save(source));
        ix::MainWindow window;
        window.show();
        window.openPath(source);
        QTRY_VERIFY(!window.isBusy() && window.document().path == source);
        auto *pool = QThreadPool::globalInstance();
        const int threads = pool->maxThreadCount();
        pool->setMaxThreadCount(1);
        QSemaphore started, release;
        auto job = QtConcurrent::run([&] {
            started.release();
            return release.tryAcquire(1, 10000);
        });
        const auto cleanup = qScopeGuard([&] {
            release.release();
            job.waitForFinished();
            pool->setMaxThreadCount(threads);
        });
        QVERIFY(started.tryAcquire(1, 10000));
        const auto error = dispatchSave(window, QStringLiteral("saveAs"), target, 45);
        release.release();
        QVERIFY2(job.result(), "JPEG export stalled behind an unrelated worker");
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(QImageReader(target).size(), sample().size());
        QCOMPARE(ix::loadSaveOptions("jpeg").quality, 45);
        QTRY_COMPARE(QSettings().value(QStringLiteral("save/options/jpeg")).toJsonObject()
                         .value(QStringLiteral("quality")).toInt(), 45);
    }
    void cancelledSaveReplaysDeferredDirectoryChanges() {
        const auto directory = temp_.filePath(QStringLiteral("save-watch"));
        QVERIFY(QDir().mkpath(directory));
        const auto source = QDir(directory).filePath(QStringLiteral("a.png"));
        const auto added = QDir(directory).filePath(QStringLiteral("b.png"));
        QVERIFY(sample().save(source));
        ix::MainWindow window;
        auto *index = window.findChild<ix::DirectoryIndexService *>();
        QVERIFY(index);
        QSignalSpy ready(index, &ix::DirectoryIndexService::ready);
        window.show();
        window.openPath(source);
        QTRY_VERIFY(!window.isBusy() && !ready.isEmpty());
        ready.clear();
        QTimer driver;
        bool seen = false;
        connect(&driver, &QTimer::timeout, &window, [&] {
            auto *picker = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
            if (!picker) return;
            driver.stop();
            seen = true;
            const auto close = qScopeGuard([&] { picker->reject(); });
            QVERIFY(sample().save(added));
            QTest::qWait(350); // Allow the 180 ms directory debounce to fire.
            QVERIFY(ready.isEmpty());
        });
        driver.start(20);
        window.dispatch(QStringLiteral("saveAs"));
        QVERIFY(seen);
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(ready.last().first().value<ix::DirectorySnapshot>().files.contains(added));
        QCOMPARE(window.document().path, source);
    }
    void deleteNeverRetargetsNewExport() {
        const auto source = temp_.filePath(QStringLiteral("delete-input.png"));
        const auto copy = temp_.filePath(QStringLiteral("delete-copy.jpg"));
        QVERIFY(sample().save(source));
        const auto original = contents(source);
        QSettings().setValue(QStringLiteral("navigation/askToSave"), true);
        QSettings().setValue(QStringLiteral("save/preferOriginal"), false);
        QSettings().setValue(QStringLiteral("save/format"), QStringLiteral("jpeg"));
        ix::MainWindow window;
        window.show();
        window.openPath(source);
        QTRY_COMPARE(window.document().path, source);
        window.dispatch(QStringLiteral("grayscale"));
        QTRY_VERIFY(!window.isBusy() && window.document().modified);
        const auto message = dispatchSave(window, QStringLiteral("delete"), copy);
        QVERIFY2(message.isEmpty(), qPrintable(message));
        QCOMPARE(window.document().path, copy);
        QCOMPARE(contents(source), original);
        QVERIFY(!QImage(copy).isNull());
    }
    void losslessRotationRetainsConflictWarning() {
        const auto source = temp_.filePath(QStringLiteral("rotate-input.jpg"));
        const auto copy = temp_.filePath(QStringLiteral("rotate-output.jpg"));
        QVERIFY(sample().scaled(256,192).save(source));
        ix::MainWindow window;
        window.show();
        window.openPath(source);
        QTRY_COMPARE(window.document().path, source);
        const auto message = dispatchSave(window, QStringLiteral("jpegTransform"), copy);
        QVERIFY2(message.isEmpty(), qPrintable(message));
        QTRY_VERIFY(!window.isBusy() && window.document().path == copy);
        QVERIFY(!window.document().sourceRevision.isEmpty());
        QCOMPARE(window.document().sourceRevision, ix::imageFileKey(copy));
        QVERIFY(sample().scaled(48,48).save(copy));
        window.dispatch(QStringLiteral("grayscale"));
        QTRY_VERIFY(!window.isBusy() && window.document().modified);
        const auto warning = dispatchSave(window, QStringLiteral("save"), copy);
        QVERIFY2(warning.contains(QStringLiteral("seit dem Öffnen")), qPrintable(warning));
        QCOMPARE(QImageReader(copy).size(), QSize(48,48));
    }
    void typedSuffixCannotDropHardLimit() {
        const auto source = temp_.filePath(QStringLiteral("suffix-input.jpg"));
        const auto output = temp_.filePath(QStringLiteral("suffix-output.PnG"));
        QVERIFY(sample().save(source));
        auto options = ix::defaultSaveOptions("jpeg");
        options.targetSizeEnabled = options.strictTargetSize = true;
        options.targetBytes = 1024;
        options.keepExif = false;
        ix::storeSaveOptions(options);
        ix::MainWindow window;
        window.show();
        window.openPath(source);
        QTRY_COMPARE(window.document().path, source);
        const auto message = dispatchSave(window, QStringLiteral("saveAs"), output, -1, QStringLiteral("JPEG"));
        QVERIFY2(message.contains(QStringLiteral("Zieldateigröße")), qPrintable(message));
        QVERIFY(!QFileInfo::exists(output));
        QCOMPARE(window.document().path, source);
    }
    void externalSavePreferencesRefreshBetweenSessions() {
        auto options = ix::defaultSaveOptions("jpeg");
        ix::storeSaveOptions(options);
        QCOMPARE(ix::loadSaveOptions("jpeg").quality, options.quality);
        QVERIFY(ix::loadSaveProfiles().isEmpty());
        options.keepExif = false;
        options.quality = 32;
        QSettings other;
        other.setValue(QStringLiteral("save/options/jpeg"), options.toJson());
        const QJsonObject profiles{{QStringLiteral("new"), options.toJson()}};
        other.setValue(QStringLiteral("save/profiles"), profiles);
        other.sync();
        QCOMPARE(ix::loadSaveOptions("jpeg").quality, 32);
        QVERIFY(!ix::loadSaveOptions("jpeg").keepExif);
        QCOMPARE(ix::loadSaveProfiles(), profiles);
    }
    void portableRecoveryKeepsNewerChoices() {
        QSettings settings;
        const auto pending = settings.fileName() + QStringLiteral(".pending-test.ini");
        auto saved = ix::defaultSaveOptions("jpeg");
        saved.quality = 35;
        const auto key = QStringLiteral("save/options/jpeg");
        const auto path = temp_.filePath(QStringLiteral("committed.jpg"));
        auto writeDelta = [&] {
            QSettings delta(pending, QSettings::IniFormat);
            delta.setValue(QStringLiteral("schema"), 1);
            delta.setValue(QStringLiteral("files/saved"), QStringList{path});
            delta.setValue(key, saved.toJson());
            delta.setValue(QStringLiteral("base/") + key, QJsonObject{});
            delta.sync();
            QCOMPARE(delta.status(), QSettings::NoError);
        };
        writeDelta();
        { ix::MainWindow window; }
        QCOMPARE(ix::loadSaveOptions("jpeg").quality, 35);
        QCOMPARE(settings.value(QStringLiteral("files/saved")).toStringList(), QStringList{path});
        QVERIFY(!QFileInfo::exists(pending));
        writeDelta();
        auto newer = saved;
        newer.quality = 70;
        newer.keepExif = false;
        ix::storeSaveOptions(newer);
        { ix::MainWindow window; }
        QCOMPARE(ix::loadSaveOptions("jpeg").quality, 70);
        QVERIFY(!ix::loadSaveOptions("jpeg").keepExif);
        QVERIFY(!QFileInfo::exists(pending));
    }
    void typedSuffixPreservesMetadataExclusions() {
#ifdef IX_TEST_EXIV2
        const auto source = temp_.filePath(QStringLiteral("suffix-private.jpg"));
        const auto output = temp_.filePath(QStringLiteral("suffix-public.png"));
        QVERIFY(sample().save(source));
        {
            auto image = Exiv2::ImageFactory::open(source.toStdString());
            image->readMetadata();
            image->exifData()["Exif.Image.Artist"] = "Excluded Artist";
            image->writeMetadata();
        }
        auto options = ix::defaultSaveOptions("jpeg");
        options.keepExif = false;
        ix::storeSaveOptions(options);
        ix::MainWindow window;
        window.show();
        window.openPath(source);
        QTRY_COMPARE(window.document().path, source);
        QVERIFY(dispatchSave(window, QStringLiteral("saveAs"), output, -1, QStringLiteral("JPEG")).isEmpty());
        QCOMPARE(QImageReader(output).format(), QByteArray("png"));
        QString warning;
        const auto metadata = ix::readMetadata(output, warning);
        QVERIFY(warning.isEmpty());
        QVERIFY(!metadata || !metadata->tags.contains(QStringLiteral("Exif.Image.Artist")));
        QVERIFY(ix::loadSaveOptions("png").keepExif);
#else
        QSKIP("Optional Exiv2 backend is absent.");
#endif
    }
    void pngXmpCannotEscapeThroughImageText() {
        const auto key = QStringLiteral("XML:com.adobe.xmp");
        const auto secret = QStringLiteral("Private-XMP-243");
        ix::ImageDocument document;
        document.pixels = sample();
        document.pixels.setText(key, secret);
        document.pixels.setText(QStringLiteral("Author"), QStringLiteral("ordinary text"));
        ix::CodecRegistry registry;
        for (const auto &format : {QByteArray("jpeg"), QByteArray("png"), QByteArray("avif")}) {
            if (!registry.canWrite(format)) continue;
            for (const bool jpegli : {false, true}) {
                if (jpegli && format != "jpeg") continue;
                QSettings().setValue(QStringLiteral("experimental/jpegli"), jpegli);
                for (const bool icc : {false, true}) {
                    ix::CodecRegistry::EncodeOptions options;
                    options.keepIcc = icc;
                    options.keepXmp = false;
                    QBuffer output;
                    QVERIFY(output.open(QIODevice::WriteOnly));
                    const auto error = registry.encodeImage(document, output, format, options);
                    QVERIFY2(error.isEmpty(), qPrintable(error));
                    QVERIFY(!output.data().contains(secret.toUtf8()));
                    const auto decoded = QImage::fromData(output.data());
                    QVERIFY(!decoded.isNull());
                    QVERIFY(!decoded.textKeys().contains(key));
                    if (format != "avif")
                        QCOMPARE(decoded.text(QStringLiteral("Author")), QStringLiteral("ordinary text"));
                    QCOMPARE(document.pixels.text(key), secret);
                }
            }
        }
    }
    void adoptedMetadataRemainsFilteredAfterUndo_data() {
        QTest::addColumn<QString>("suffix");
        QTest::newRow("jpeg") << QStringLiteral("jpg");
        QTest::newRow("png") << QStringLiteral("png");
    }
    void adoptedMetadataRemainsFilteredAfterUndo() {
#ifdef IX_TEST_EXIV2
        QFETCH(QString, suffix);
        const auto source = temp_.filePath(QStringLiteral("private.") + suffix);
        const auto clean = temp_.filePath(suffix + QStringLiteral("-public.jpg"));
        const auto next = temp_.filePath(suffix + QStringLiteral("-public.png"));
        QVERIFY(sample().save(source));
        {
            auto file = Exiv2::ImageFactory::open(source.toStdString());
            file->readMetadata();
            file->exifData()["Exif.Image.Artist"] = "Private Artist";
            file->iptcData()["Iptc.Application2.Caption"] = "Private Caption";
            file->xmpData()["Xmp.dc.description"] = "Private Description";
            file->writeMetadata();
        }
        const auto old = ix::loadSaveOptions("jpeg");
        const auto restore = qScopeGuard([&] { ix::storeSaveOptions(old); });
        auto masked = ix::defaultSaveOptions("jpeg");
        masked.keepExif = masked.keepIptc = masked.keepXmp = false;
        ix::storeSaveOptions(masked);
        ix::MainWindow window;
        window.show();
        window.openPath(source);
        QTRY_COMPARE(window.document().path, source);
        const auto original = window.document().metadata;
        QVERIFY(original && original->hasExif && original->hasIptc && original->hasXmp);
        window.dispatch(QStringLiteral("grayscale"));
        QTRY_VERIFY(!window.isBusy() && window.document().modified);
        QVERIFY(dispatchSave(window, QStringLiteral("saveAs"), clean).isEmpty());
        QCOMPARE(window.document().path, clean);
        QVERIFY(!window.document().metadata);
        window.dispatch(QStringLiteral("undo"));
        QTRY_VERIFY(!window.isBusy() && window.document().modified);
        QVERIFY(!window.document().metadata);
        QVERIFY(!window.document().pixels.textKeys().contains(QStringLiteral("XML:com.adobe.xmp")));
        QVERIFY(!window.document().text.contains(QStringLiteral("XML:com.adobe.xmp")));
        QVERIFY(dispatchSave(window, QStringLiteral("saveAs"), next).isEmpty());
        QCOMPARE(window.document().path, next);
        for (const auto &path : {clean, next}) {
            QVERIFY(!contents(path).contains("Private Description"));
            QVERIFY(!QImage(path).textKeys().contains(QStringLiteral("XML:com.adobe.xmp")));
            QString warning;
            const auto meta = ix::readMetadata(path, warning);
            QVERIFY2(warning.isEmpty(), qPrintable(warning));
            QVERIFY(!meta || (!meta->tags.contains(QStringLiteral("Exif.Image.Artist")) &&
                              !meta->hasIptc && !meta->hasXmp));
        }
#else
        QSKIP("Optional Exiv2 backend is absent.");
#endif
    }
    void strictSizeProtectsNewAndExistingTargets() {
        ix::ImageDocument document;
        document.pixels = sample().scaled(512, 512);
        const auto path = temp_.filePath(QStringLiteral("limit.jpg"));
        ix::CodecRegistry registry;
        std::atomic_bool cancel{false};
        auto options = ix::defaultSaveOptions("jpeg");
        options.targetSizeEnabled = options.strictTargetSize = true;
        options.targetBytes = 1024;
        QVERIFY(ix::SaveOptions::fromJson(options.toJson()).strictTargetSize);
        const auto save = [&] {
            return ix::saveDocument(registry, document, path, QFileInfo::exists(path) ? ix::imageFileKey(path) : QString(),
                                    options, {}, true, cancel);
        };
        QVERIFY(!save().error.isEmpty());
        QVERIFY(!QFileInfo::exists(path));
        QVERIFY(sample().save(path));
        const auto original = contents(path);
        QVERIFY(!save().error.isEmpty());
        QCOMPARE(contents(path), original);
        options.strictTargetSize = false;
        auto result = save();
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QVERIFY(result.outputBytes > options.targetBytes);
        options.strictTargetSize = true;
        options.targetBytes = 1024 * 1024;
        QVERIFY(save().error.isEmpty());
    }
    void batchReportsUnreachableTarget() {
        const auto input = temp_.filePath(QStringLiteral("batch-limit.png"));
        QVERIFY(sample().scaled(512,512).save(input));
        ix::BatchOptions batch;
        batch.inputs = {input};
        batch.format = "jpeg";
        batch.outputDirectory = temp_.path();
        batch.targetBytes = 1024;
        batch.allowLoss = true;
        batch.strictTargetSize = true;
        std::atomic_bool cancel{false};
        const auto strict = ix::BatchProcessor::run(batch, cancel);
        QCOMPARE(strict.size(), 1);
        QVERIFY(!strict.front().error.isEmpty());
        QVERIFY(!QFileInfo::exists(strict.front().output));
        batch.strictTargetSize = false;
        const auto best = ix::BatchProcessor::run(batch, cancel);
        QCOMPARE(best.size(), 1);
        QVERIFY2(best.front().error.isEmpty(), qPrintable(best.front().error));
        QVERIFY(!best.front().warning.isEmpty());
        QVERIFY(QFileInfo(best.front().output).size() > batch.targetBytes);
    }
    void centralJpegIsJpegliAndPreservesProperties() {
        ix::ImageDocument document; document.pixels=sample();
        document.pixels.setText(QStringLiteral("Description"),QStringLiteral("A photo 日本語 한국어"));
        QByteArray expected; QBuffer destination(&expected); QVERIFY(destination.open(QIODevice::WriteOnly));
        QVERIFY(ix::writeJpegli(destination,document.pixels,95).isEmpty());
        const auto path=temp_.filePath(QStringLiteral("jpegli.jpg"));
        const auto result=ix::CodecRegistry().save(document,path,"jpeg",95,true);
        QVERIFY2(result.isEmpty(),qPrintable(result)); QCOMPARE(contents(path),expected);
        QByteArray qt; QBuffer qtOutput(&qt); qtOutput.open(QIODevice::WriteOnly);
        QImageWriter old(&qtOutput,"jpeg"); old.setQuality(95); QVERIFY(old.write(document.pixels));
        QVERIFY(expected!=qt);
        QImageReader reader(path); reader.setAutoTransform(true); const auto read=reader.read();
        QVERIFY2(!read.isNull(),qPrintable(reader.errorString())); QCOMPARE(read.size(),document.pixels.size());
        QCOMPARE(read.colorSpace(),document.pixels.colorSpace());
        QVERIFY(std::abs(read.dotsPerMeterX()-11811)<40); QVERIFY(std::abs(read.dotsPerMeterY()-5906)<40);
        QCOMPARE(read.text(QStringLiteral("Description")),document.pixels.text(QStringLiteral("Description")));
        QVERIFY(ix::CodecRegistry().read(path).ok()); // Existing turbo/Qt decoder path.
        auto unknownDensity=document.pixels;unknownDensity.setDotsPerMeterX(0);unknownDensity.setDotsPerMeterY(0);
        QByteArray noDpi;QBuffer noDpiOutput(&noDpi);noDpiOutput.open(QIODevice::WriteOnly);
        QVERIFY(ix::writeJpegli(noDpiOutput,unknownDensity,95).isEmpty());
        // Qt may normalize a zero setter value to its default. Preserve the
        // effective image density rather than assuming the requested zero stuck.
        const auto decodedDensity=QImage::fromData(noDpi);QVERIFY(!decodedDensity.isNull());
        QVERIFY(std::abs(decodedDensity.dotsPerMeterX()-unknownDensity.dotsPerMeterX())<40);
        QVERIFY(std::abs(decodedDensity.dotsPerMeterY()-unknownDensity.dotsPerMeterY())<40);
    }
    void jpegWriterKeepsQtOutputAcrossQualities() {
        for (const int quality : {1, 35, 95, 100}) {
            for (const bool progressive : {false, true}) {
                auto pixels = sample();
                pixels.setText(QStringLiteral("Author"), QStringLiteral("JPEG comparison"));
                QBuffer reference, actual;
                QVERIFY(reference.open(QIODevice::WriteOnly));
                QVERIFY(actual.open(QIODevice::WriteOnly));
                QImageWriter qt(&reference, "jpeg");
                qt.setQuality(quality);
                qt.setProgressiveScanWrite(progressive);
                QVERIFY(qt.write(pixels));
                QVERIFY(ix::writeQtJpeg(actual, pixels, quality, progressive).isEmpty());
                QCOMPARE(actual.data(), reference.data());
            }
        }
    }
    void jpegliIsOptInAndQtWriterIsTheDefault() {
        // Default: no key at all on a fresh profile -> experimental off.
        QSettings().remove(QStringLiteral("experimental/jpegli"));
        QVERIFY(!ix::jpegliEnabled());
        // The jpegli-only controls must not be offered while it is off.
        const auto caps = ix::saveCapabilities("jpeg");
        QVERIFY(!caps.progressive);
        QVERIFY(!caps.subsampling);
        QVERIFY(caps.quality); // plain quality stays available.
        // Saving must now go through Qt's built-in writer, not jpegli.
        ix::ImageDocument document;
        document.pixels = sample();
        const auto path = temp_.filePath(QStringLiteral("default-writer.jpg"));
        const auto result = ix::CodecRegistry().save(document, path, "jpeg", 95, true);
        QVERIFY2(result.isEmpty(), qPrintable(result));
        QByteArray reference;
        QBuffer buffer(&reference);
        QVERIFY(buffer.open(QIODevice::WriteOnly));
        QImageWriter writer(&buffer, "jpeg");
        writer.setQuality(95);
        QVERIFY(writer.write(document.pixels));
        QCOMPARE(contents(path), reference);
        QByteArray viaJpegli;
        QBuffer jpegliBuffer(&viaJpegli);
        QVERIFY(jpegliBuffer.open(QIODevice::WriteOnly));
        QVERIFY(ix::writeJpegli(jpegliBuffer, document.pixels, 95).isEmpty());
        QVERIFY(contents(path) != viaJpegli);
        // Enabling it switches back to the jpegli encoder immediately.
        QSettings().setValue(QStringLiteral("experimental/jpegli"), true);
        QVERIFY(ix::jpegliEnabled());
        QVERIFY(ix::saveCapabilities("jpeg").progressive);
        const auto optedIn = temp_.filePath(QStringLiteral("optin.jpg"));
        QVERIFY2(ix::CodecRegistry().save(document, optedIn, "jpeg", 95, true).isEmpty(), "opt-in save failed");
        QCOMPARE(contents(optedIn), viaJpegli);
    }
    void qualityChangesTheEncodedImage() {
        const auto image=sample(); QByteArray low,high;
        QBuffer a(&low),b(&high); a.open(QIODevice::WriteOnly); b.open(QIODevice::WriteOnly);
        QVERIFY(ix::writeJpegli(a,image,20).isEmpty()); QVERIFY(ix::writeJpegli(b,image,98).isEmpty());
        QVERIFY(high.size()>low.size());
        const auto l=QImage::fromData(low),h=QImage::fromData(high);
        QVERIFY(!l.isNull()&&!h.isNull()); QVERIFY(error(image,h)<error(image,l));
    }
    void transparencyUsesWhite_data() {
        QTest::addColumn<int>("format");
        for(auto f:{QImage::Format_ARGB32,QImage::Format_ARGB32_Premultiplied,QImage::Format_RGBA8888,
                    QImage::Format_RGBA64,QImage::Format_RGBA64_Premultiplied,QImage::Format_RGBA32FPx4})
            QTest::newRow(qPrintable(QString::number(f)))<<int(f);
    }
    void transparencyUsesWhite() {
        QFETCH(int,format); QImage image(65,17,QImage::Format(format)); image.fill(QColor(200,40,80,128));
        QByteArray bytes; QBuffer output(&bytes); output.open(QIODevice::WriteOnly);
        QVERIFY(ix::writeJpegli(output,image,100).isEmpty());
        auto read=QImage::fromData(bytes); QVERIFY(!read.isNull());
        const auto p=read.pixelColor(32,8);
        QVERIFY(std::abs(p.red()-227)<=4); QVERIFY(std::abs(p.green()-147)<=4); QVERIFY(std::abs(p.blue()-167)<=4);
        image.fill(Qt::transparent); bytes.clear(); output.seek(0);
        QVERIFY(ix::writeJpegli(output,image,100).isEmpty());
        read=QImage::fromData(bytes); QVERIFY(!read.isNull());
        QVERIFY(read.pixelColor(32,8).red()>=252&&read.pixelColor(32,8).green()>=252&&read.pixelColor(32,8).blue()>=252);
    }
    void encoderFailureCleansUpAndCanRetry() {
        class Broken : public QIODevice {
            qint64 readData(char *,qint64) override { return -1; }
            qint64 writeData(const char *,qint64) override { setErrorString(QStringLiteral("injected write failure"));return -1; }
          public: Broken() { open(QIODevice::WriteOnly); }
        } broken;
        QVERIFY(ix::writeJpegli(broken,sample(),90).contains(QStringLiteral("injected write failure")));
        QByteArray good; QBuffer output(&good); output.open(QIODevice::WriteOnly);
        QVERIFY(!ix::writeJpegli(output,QImage(),90).isEmpty()); // Actual jpegli error callback, not an IO error.
        QVERIFY(ix::writeJpegli(output,sample(),90).isEmpty()); QVERIFY(!QImage::fromData(good).isNull());
        QImage wide(65000,1,QImage::Format_RGB32); wide.fill(Qt::white);
        QVERIFY(!ix::writeJpegli(output,wide,90,64*ix::MiB).isEmpty());
    }
    void grayProfileTransparencyUsesWhite() {
        const QColorSpace gray(QPointF(0.3127,0.3290), QColorSpace::TransferFunction::Gamma, 2.2f);
        QVERIFY(gray.isValid()); QCOMPARE(gray.colorModel(),QColorSpace::ColorModel::Gray);
        QImage image(32,16,QImage::Format_ARGB32);image.fill(QColor(0,0,0,0));image.setColorSpace(gray);
        QByteArray bytes;QBuffer output(&bytes);QVERIFY(output.open(QIODevice::WriteOnly));
        const auto result=ix::writeJpegli(output,image,100);QVERIFY2(result.isEmpty(),qPrintable(result));
        const auto read=QImage::fromData(bytes);QVERIFY(!read.isNull());
        QVERIFY(read.pixelColor(16,8).red()>=252);
        QVERIFY(read.pixelColor(16,8).green()>=252);
        QVERIFY(read.pixelColor(16,8).blue()>=252);
    }
    void oversizedUnicodeCommentNeverReplacesFile() {
        const auto path=temp_.filePath(QStringLiteral("unicode-comment.jpg"));
        QFile file(path);QVERIFY(file.open(QIODevice::WriteOnly));file.write("keep original");file.close();
        ix::ImageDocument document;document.pixels=sample();
        document.pixels.setText(QStringLiteral("Description"),QString(22000,QChar(0xd55c)));
        const auto result=ix::CodecRegistry().save(document,path,"jpeg",95,true);
        QVERIFY2(!result.isEmpty(),"Oversized JPEG text must not be silently truncated");
        QCOMPARE(contents(path),QByteArray("keep original"));
    }
    void commentMarkerBoundaryPreservesText() {
        const QStringList values{QString(65520,QLatin1Char('a')),QString(21840,QChar(0xd55c)),
                                 QString::fromUtf8("😀").repeated(16380)};
        for(const auto &value:values) {
            QCOMPARE(value.toUtf8().size(),65520);
            auto image=sample();image.setText(QStringLiteral("Description"),value);
            QByteArray bytes;QBuffer output(&bytes);QVERIFY(output.open(QIODevice::WriteOnly));
            const auto result=ix::writeJpegli(output,image,95);QVERIFY2(result.isEmpty(),qPrintable(result));
            const auto decoded=QImage::fromData(bytes);QVERIFY(!decoded.isNull());
            QCOMPARE(decoded.text(QStringLiteral("Description")),value);
        }
    }
    void emptyNativeMetadataPreservesEncodedProperties() {
#ifndef IX_TEST_EXIV2
        QSKIP("Optional Exiv2 backend is absent.");
#else
        const auto source=temp_.filePath(QStringLiteral("empty-native.png"));QVERIFY(sample().save(source));
        QString warning;const auto metadata=ix::readMetadata(source,warning);
        QVERIFY2(warning.isEmpty(),qPrintable(warning));QVERIFY(metadata&&metadata->data);
        QVERIFY(!metadata->hasExif&&!metadata->hasIptc&&!metadata->hasXmp);
        ix::ImageDocument document;document.pixels=sample();document.metadata=metadata;
        document.pixels.setText(QStringLiteral("Description"),QStringLiteral("Keep ICC, DPI and 日本語"));
        QByteArray expected;QBuffer buffer(&expected);QVERIFY(buffer.open(QIODevice::WriteOnly));
        QVERIFY(ix::writeJpegli(buffer,document.pixels,95).isEmpty());
        const auto target=temp_.filePath(QStringLiteral("empty-native.jpg"));
        const auto result=ix::CodecRegistry().save(document,target,"jpeg",95,true);
        QVERIFY2(result.isEmpty(),qPrintable(result));QCOMPARE(contents(target),expected);
        const QImage read(target);QCOMPARE(read.colorSpace(),document.pixels.colorSpace());
        QCOMPARE(read.text(QStringLiteral("Description")),document.pixels.text(QStringLiteral("Description")));
#endif
    }
    void pixelLayoutsRemainReadable_data() {
        QTest::addColumn<int>("format");
        for(auto f:{QImage::Format_RGB32,QImage::Format_RGB888,QImage::Format_RGBX8888,
                    QImage::Format_Grayscale8,QImage::Format_Grayscale16,QImage::Format_Mono,
                    QImage::Format_Indexed8,QImage::Format_CMYK8888})
            QTest::newRow(qPrintable(QString::number(f)))<<int(f);
    }
    void pixelLayoutsRemainReadable() {
        QFETCH(int,format);QImage base(33,19,QImage::Format_RGB32);base.fill(QColor(30,90,130));
        const auto source=base.convertToFormat(QImage::Format(format));
        const auto expected=source.convertToFormat(QImage::Format_RGB888);
        QByteArray bytes;QBuffer output(&bytes);output.open(QIODevice::WriteOnly);
        const auto result=ix::writeJpegli(output,source,100);QVERIFY2(result.isEmpty(),qPrintable(result));
        const auto read=QImage::fromData(bytes).convertToFormat(QImage::Format_RGB888);
        QVERIFY(!read.isNull());QCOMPARE(read.size(),source.size());
        QVERIFY(error(expected,read)<16);
    }
    void formatsAndTargets() {
        const auto formats = ix::writableSaveFormats();
        QVERIFY(!formats.isEmpty());
        // The packaged Windows list must agree with the actual Qt plugins.
        auto expected = QImageWriter::supportedImageFormats();
        expected.removeAll("icns");
        expected.removeAll("pdf");
        for (const auto *alias : {"jpg", "jpeg", "jfif"})
            if (!expected.contains(alias)) expected.append(alias);
        QCOMPARE(ix::CodecRegistry::writableExtensions(), expected);
        for(const auto &f:formats) {
            QVERIFY(ix::CodecRegistry::canWrite(f.id)); QVERIFY(!f.extensions.isEmpty());
            const auto fixed=ix::preferredSaveTarget(QStringLiteral("/photos/source.png"),"png",formats,false,f.id);
            QCOMPARE(fixed.format.id,f.id);
            if(f.id!="png") { QVERIFY(fixed.needsDialog); QVERIFY(fixed.suggestedPath!=QStringLiteral("/photos/source.png")); }
        }
        const auto original=ix::preferredSaveTarget(QStringLiteral("/photos/a.PNG"),"png",formats,true,"jpeg");
        QCOMPARE(original.format.id,QByteArray("png")); QVERIFY(!original.needsDialog);
        const auto readOnly=ix::preferredSaveTarget(QStringLiteral("/photos/a.svg"),"svg",formats,true,"jpeg");
        QCOMPARE(readOnly.format.id,QByteArray("png")); QVERIFY(readOnly.needsDialog); QVERIFY(readOnly.suggestedPath.endsWith(QStringLiteral("a.png")));
        const auto missing=ix::preferredSaveTarget(QStringLiteral("/photos/a.jpg"),"jpeg",formats,false,"not-installed");
        QVERIFY(missing.needsDialog); QCOMPARE(missing.format.id,QByteArray("png"));
        const auto png=original.format.filter();
        const auto noSuffix=ix::selectedSaveTarget(QStringLiteral("out"),png,formats);
        QCOMPARE(noSuffix.suggestedPath,QStringLiteral("out.png")); QCOMPARE(noSuffix.format.id,QByteArray("png"));
        const auto typed=ix::selectedSaveTarget(QStringLiteral("out.JPG"),png,formats);
        QCOMPARE(typed.suggestedPath,QStringLiteral("out.JPG")); QCOMPARE(typed.format.id,QByteArray("jpeg"));
        const auto aliased=ix::preferredSaveTarget(QStringLiteral("/photos/a.JFIF"),"jpeg",formats,true,"png");
        QVERIFY(!aliased.needsDialog); QCOMPARE(aliased.format.id,QByteArray("jpeg"));
        QVERIFY(ix::preferredSaveTarget({}, {}, {},true,{}).format.id.isEmpty());
    }
    void extensionMismatchNeverTouchesDestination() {
        const auto path=temp_.filePath(QStringLiteral("untouched.png"));
        QFile file(path); QVERIFY(file.open(QIODevice::WriteOnly)); file.write("keep");file.close();
        ix::ImageDocument d;d.pixels=sample();
        QVERIFY(!ix::CodecRegistry().save(d,path,"jpeg",95,true).isEmpty());
        QCOMPARE(contents(path),QByteArray("keep"));
    }
    void batchAndConcurrentExportsUseTheSameEncoder() {
        const auto image=sample();
        auto encode=[image] { QByteArray bytes;QBuffer out(&bytes);out.open(QIODevice::WriteOnly);
            return qMakePair(ix::writeJpegli(out,image,73),bytes); };
        auto first=QtConcurrent::run(encode),second=QtConcurrent::run(encode);
        first.waitForFinished();second.waitForFinished();
        QVERIFY(first.result().first.isEmpty());QCOMPARE(first.result(),second.result());
        const auto source=temp_.filePath(QStringLiteral("batch-source.png"));QVERIFY(image.save(source));
        ix::PipelineProfile profile;
        profile.steps.append({QStringLiteral("export"),QJsonObject{{QStringLiteral("format"),QStringLiteral("jpeg")},{QStringLiteral("quality"),73}}});
        const qint64 estimate=ix::estimatedPipelineMemory({65000,1},QImage::Format_RGB32,profile,512*ix::MiB);
        QVERIFY(estimate>=ix::jpegliWorkingBytes(65000)+65000*4);
        ix::PipelineJob job;job.inputs={source};job.outputDirectory=temp_.filePath(QStringLiteral("batch-output"));
        job.profile=profile;job.allowLoss=true;std::atomic_bool cancel=false;
        const auto plan=ix::BatchPipeline::plan(job);QCOMPARE(plan.size(),1);QVERIFY2(plan[0].error.isEmpty(),qPrintable(plan[0].error));
        const auto results=ix::BatchPipeline::run(job,plan,cancel);
        QCOMPARE(results.size(),1);QVERIFY2(results[0].error.isEmpty(),qPrintable(results[0].error));
        // Reading PNG may supply text/metadata; compare decoded pixels and ICC,
        // while the byte-exact direct-vs-registry test proves central dispatch.
        const QImage output(results[0].output);QCOMPARE(output.size(),image.size());QCOMPARE(output.colorSpace(),image.colorSpace());
    }
    void portablePreferenceImportIsTypedAndUnchanged() {
        const auto home=temp_.filePath(QStringLiteral("portable-home"));
        QVERIFY(QDir().mkpath(home));
        const auto data=temp_.filePath(QStringLiteral("portable-source"));QVERIFY(QDir().mkpath(data));
        QVariantMap values{{QStringLiteral("save/preferOriginal"),false},{QStringLiteral("save/format"),QStringLiteral("jpeg")}};
        std::atomic_bool cancel=false;
        const auto result=ix::AppStorage::preparePortable(home,values,data,cancel);
        QVERIFY2(result.isEmpty(),qPrintable(result));
        QSettings profile(home+QStringLiteral("/IxView-data/settings/IxView/IxView.ini"),QSettings::IniFormat);
        QCOMPARE(profile.value(QStringLiteral("save/preferOriginal")).toBool(),false);
        QCOMPARE(profile.value(QStringLiteral("save/format")).toString(),QStringLiteral("jpeg"));
    }
    void preferenceRoundTripAndCancel() {
        {
            ix::SettingsDialog dialog; auto *mode=dialog.findChild<QComboBox *>(QStringLiteral("save/preferOriginal"));
            auto *format=dialog.findChild<QComboBox *>(QStringLiteral("save/format"));
            QVERIFY(mode&&format); QVERIFY(mode->currentData().toBool()); QVERIFY(!format->isEnabled());
            mode->setCurrentIndex(1); QVERIFY(format->isEnabled());
            format->setCurrentIndex(format->findData(QStringLiteral("jpeg"))); dialog.reject();
            QVERIFY(!QSettings().contains(QStringLiteral("save/preferOriginal")));
        }
        {
            ix::SettingsDialog dialog; auto *mode=dialog.findChild<QComboBox *>(QStringLiteral("save/preferOriginal"));
            auto *format=dialog.findChild<QComboBox *>(QStringLiteral("save/format"));
            dialog.selectPage(QStringLiteral("saveSettingsPage"));
            const auto formats=ix::writableSaveFormats(); QCOMPARE(format->count(),formats.size());
            mode->setCurrentIndex(1); format->setCurrentIndex(format->findData(QStringLiteral("jpeg")));
            dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
            QCOMPARE(dialog.result(),int(QDialog::Accepted));
        }
        QCOMPARE(QSettings().value(QStringLiteral("save/preferOriginal")).toBool(),false);
        QCOMPARE(QSettings().value(QStringLiteral("save/format")).toString(),QStringLiteral("jpeg"));
        ix::SettingsDialog reopened;
        reopened.selectPage(QStringLiteral("saveSettingsPage"));
        QCOMPARE(reopened.findChild<QComboBox *>(QStringLiteral("save/preferOriginal"))->currentData().toBool(),false);
        QCOMPARE(reopened.findChild<QComboBox *>(QStringLiteral("save/format"))->currentData().toString(),QStringLiteral("jpeg"));
    }
    void saveRoutes_data() {
        QTest::addColumn<QString>("command");QTest::addColumn<bool>("fixed");QTest::addColumn<bool>("overridePng");
        QTest::addColumn<bool>("largeJpeg");
        QTest::newRow("save-converts-safely")<<QStringLiteral("save")<<true<<false<<false;
        QTest::newRow("save-as-original")<<QStringLiteral("saveAs")<<false<<false<<false;
        QTest::newRow("save-as-override")<<QStringLiteral("saveAs")<<true<<true<<false;
        QTest::newRow("selection-fixed")<<QStringLiteral("saveSelection")<<true<<false<<false;
        QTest::newRow("large-qt-jpeg")<<QStringLiteral("saveAs")<<true<<false<<true;
    }
    void saveRoutes() {
        QFETCH(QString,command);QFETCH(bool,fixed);QFETCH(bool,overridePng);
        QFETCH(bool,largeJpeg);
        const auto dataTag = QString::fromLatin1(QTest::currentDataTag());
        const auto source = temp_.filePath(QStringLiteral("route-%1.png").arg(dataTag));
        const QSize sourceSize = largeJpeg ? QSize(4608, 3072) : sample().size();
        if (largeJpeg)
            QSettings().setValue(QStringLiteral("experimental/jpegli"), false);
        QVERIFY(sample().scaled(sourceSize).save(source));const auto original=contents(source);
        QSettings().setValue(QStringLiteral("save/preferOriginal"),!fixed);
        QSettings().setValue(QStringLiteral("save/format"),QStringLiteral("jpeg"));
        ix::MainWindow window;window.show();window.openPath(source);
        QTRY_VERIFY_WITH_TIMEOUT(!window.isBusy()&&!window.document().empty(),10000);
        window.dispatch(QStringLiteral("grayscale"));QTRY_VERIFY_WITH_TIMEOUT(!window.isBusy()&&window.document().modified,10000);
        const bool selection = command == QStringLiteral("saveSelection");
        const bool changeQuality = dataTag == QStringLiteral("save-converts-safely");
        const QRect selectedArea(3, 4, 31, 23);
        const auto previousJpeg = ix::loadSaveOptions("jpeg");
        const int changedQuality = previousJpeg.quality == 76 ? 77 : 76;
        const auto restoreOptions = qScopeGuard([&] {
            if (selection || changeQuality) ix::storeSaveOptions(previousJpeg);
        });
        if (selection) {
            window.findChild<ix::ImageView *>()->setSelection(selectedArea);
            auto options = previousJpeg;
            options.targetSizeEnabled = true;
            options.targetBytes = 4096;
            ix::storeSaveOptions(options);
        }
        const auto suffix=fixed&&!overridePng?QStringLiteral("jpg"):QStringLiteral("png");
        const auto target = temp_.filePath(QStringLiteral("export-%1.%2").arg(dataTag, suffix));
        int previewQuality = -1;
        bool seen=false,timedOut=false;QString initialFilter;QElapsedTimer elapsed;elapsed.start();QTimer driver;
        connect(&driver,&QTimer::timeout,&window,[&] {
            auto *modal=QApplication::activeModalWidget();
            if(elapsed.elapsed()>(largeJpeg?30000:10000)) {timedOut=true;if(auto *d=qobject_cast<QDialog *>(modal))d->reject();return;}
            if(auto *picker=qobject_cast<QFileDialog *>(modal);picker&&!seen) {
                if (changeQuality) {
                    auto *spin = picker->findChild<QSpinBox *>(QStringLiteral("compressionQualityValue"));
                    if (!spin) { timedOut = true; picker->reject(); return; }
                    spin->setValue(changedQuality);
                }
                if (selection) {
                    auto *companion = picker->findChild<ix::SaveOptionsDialog *>();
                    if (!companion || companion->options().autoQuality < 0) return;
                    previewQuality = companion->options().autoQuality;
                }
                seen=true;initialFilter=picker->selectedNameFilter();
                if(overridePng)picker->selectNameFilter(QStringLiteral("PNG (*.png)"));
                auto *editor=picker->findChild<QLineEdit *>(QStringLiteral("fileNameEdit"));
                if(!editor){timedOut=true;picker->reject();return;}
                // QFileDialog::selectFile intentionally leaves a focused filename
                // editor alone on Qt 6.8. Transfer focus before selecting a path.
                editor->setCompleter(nullptr);editor->clearFocus();picker->selectFile(target);
                QMetaObject::invokeMethod(picker,"accept",Qt::QueuedConnection);
            } else if(auto *box=qobject_cast<QMessageBox *>(modal)) {
                if(box->standardButtons().testFlag(QMessageBox::Yes))box->done(QMessageBox::Yes);
                else {timedOut=true;box->reject();}
            }
        });
        driver.start(10);window.dispatch(command);driver.stop();
        QVERIFY(!timedOut);QVERIFY(seen);QVERIFY(initialFilter.startsWith(fixed?QStringLiteral("JPEG"):QStringLiteral("PNG")));
        QVERIFY2(QFileInfo::exists(target),qPrintable(QStringLiteral("Actual saved path: ")+window.document().path));QCOMPARE(contents(source),original);
        QImageReader reader(target);QCOMPARE(reader.format(),suffix==QStringLiteral("jpg")?QByteArray("jpeg"):QByteArray("png"));
        const auto image=reader.read();QVERIFY(!image.isNull());
        QCOMPARE(image.size(),command==QStringLiteral("saveSelection")?QSize(31,23):sourceSize);
        QCOMPARE(QSettings().value(QStringLiteral("save/format")).toString(),QStringLiteral("jpeg"));
        if (changeQuality) {
            QCOMPARE(ix::loadSaveOptions("jpeg").quality, changedQuality);
            QTRY_COMPARE(QSettings().value(QStringLiteral("save/options/jpeg")).toJsonObject()
                         .value(QStringLiteral("quality")).toInt(), changedQuality);
        }
        if(command!=QStringLiteral("saveSelection")) {
            QCOMPARE(window.document().path,target);QVERIFY(!window.document().modified);
            if(suffix==QStringLiteral("jpg")) { const auto saved=contents(target);window.dispatch(QStringLiteral("save"));QCOMPARE(contents(target),saved); }
        } else {
            QCOMPARE(window.document().path,source);QVERIFY(window.document().modified);
            auto crop = window.document();
            crop.pixels = ix::copyImageRegion(crop.pixels, selectedArea);
            auto encode = ix::saveEncodeOptions(ix::loadSaveOptions("jpeg"));
            encode.quality = previewQuality;
            QBuffer expected;
            QVERIFY(expected.open(QIODevice::WriteOnly));
            QVERIFY(ix::CodecRegistry().encodeImage(crop, expected, "jpeg", encode).isEmpty());
            QCOMPARE(contents(target), expected.data());
        }
    }
    void compressionOptionsAffectOutput();
    void repeatedSaveDialogResetsDirectoryAndFormat();
    void pngCompressionLevelsChangeEncodedSize();
    void targetSizeOptimizationRespectsBudget_data();
    void targetSizeOptimizationRespectsBudget();
    void jpegLimitsAndCancellationPrecedePixelPreparation();
    void companionWarmupKeepsWaylandWindowUncreated();
    void waylandSaveOpensOneResizableWindow();
    void embeddedCompressionSharesSaveWindow();
    void companionRefreshesTargetAfterMetadataChange();
    void pendingTargetSizeResultSurvivesEndOfSaveSession();
    void companionProfilesFitBeforeFirstShow_data();
    void companionProfilesFitBeforeFirstShow();
    void compressionProfilesRoundTrip();
    void unchangedJpegSaveKeepsGuiResponsive();
    void unchangedJpegOptionsDoNotWaitForProfileWriter_data();
    void unchangedJpegOptionsDoNotWaitForProfileWriter();
    void perTypeMetadataMaskingDropsOnlyDeselected();
    void alphaModeControlsFlattening();
    void transparencyDetectionUsesEveryNativeAlphaSample();
    void exportWithoutIccPreservesPaletteAndProperties();
    void unsupportedIccRespectsExportChoice_data();
    void unsupportedIccRespectsExportChoice();
    void jpegFilterMatchesCanonicalFormat();
    void everyWritableCapabilityIdIsCanonicalAndWritable();
};
void SavingTests::compressionOptionsAffectOutput() {
    const auto format = QByteArrayLiteral("webp");
    if (!ix::CodecRegistry::canWrite(format))
        QSKIP("WebP writer unavailable in this build");
    ix::ImageDocument document;
    document.pixels = sample();
    ix::CodecRegistry registry;
    const auto lowPath = temp_.filePath(QStringLiteral("quality-low.webp"));
    const auto highPath = temp_.filePath(QStringLiteral("quality-high.webp"));
    ix::CodecRegistry::EncodeOptions low, high;
    low.quality = 5;
    high.quality = 95;
    QVERIFY2(registry.saveWithOptions(document, lowPath, format, low, true).isEmpty(),
             qPrintable(lowPath));
    QVERIFY2(registry.saveWithOptions(document, highPath, format, high, true).isEmpty(),
             qPrintable(highPath));
    const auto lowBytes = contents(lowPath), highBytes = contents(highPath);
    QVERIFY(!lowBytes.isEmpty() && !highBytes.isEmpty());
    QVERIFY2(lowBytes.size() < highBytes.size(),
             qPrintable(QStringLiteral("%1 vs %2").arg(lowBytes.size()).arg(highBytes.size())));

    ix::CodecRegistry::EncodeOptions maximum;
    maximum.quality = 100;
    QVERIFY(!ix::saveCapabilities(format).effort);
    QVERIFY(registry.saveWithOptions(document, highPath, format, maximum, true).isEmpty());
    QVERIFY(contents(highPath).contains("VP8 "));
    maximum.lossless = true;
    QVERIFY(registry.saveWithOptions(document, highPath, format, maximum, true).isEmpty());
    QVERIFY(contents(highPath).contains("VP8L"));
    QVERIFY(registry.save(document, highPath, {}, 100, true).isEmpty());
    QVERIFY(contents(highPath).contains("VP8L"));
}
void SavingTests::pngCompressionLevelsChangeEncodedSize() {
    ix::ImageDocument document;
    document.pixels = sample();
    ix::CodecRegistry registry;
    const auto flat = temp_.filePath(QStringLiteral("level-fast.png"));
    const auto tight = temp_.filePath(QStringLiteral("level-best.png"));
    ix::CodecRegistry::EncodeOptions fast, best;
    fast.compressionLevel = 0;
    best.compressionLevel = 9;
    QVERIFY(registry.saveWithOptions(document, flat, "png", fast, true).isEmpty());
    QVERIFY(registry.saveWithOptions(document, tight, "png", best, true).isEmpty());
    QVERIFY(QFileInfo(flat).size() > QFileInfo(tight).size());
    QCOMPARE(QImage(flat), document.pixels);
    QCOMPARE(QImage(tight), document.pixels);
}
void SavingTests::targetSizeOptimizationRespectsBudget_data() {
    QTest::addColumn<QByteArray>("format");
    QTest::addColumn<bool>("jpegli");
    QTest::addColumn<bool>("lossless");
    QTest::newRow("qt-jpeg") << QByteArray("jpeg") << false << false;
    QTest::newRow("jpegli") << QByteArray("jpeg") << true << false;
    QTest::newRow("webp") << QByteArray("webp") << false << false;
    QTest::newRow("webp-lossless") << QByteArray("webp") << false << true;
    QTest::newRow("avif") << QByteArray("avif") << false << false;
    QTest::newRow("heic") << QByteArray("heic") << false << false;
}
void SavingTests::targetSizeOptimizationRespectsBudget() {
    QFETCH(QByteArray, format);
    QFETCH(bool, jpegli);
    QFETCH(bool, lossless);
    if (!ix::CodecRegistry::canWrite(format))
        QSKIP("Writer unavailable in this build.");
    QSettings().setValue(QStringLiteral("experimental/jpegli"), jpegli);
    ix::ImageDocument document;
    document.pixels = sample().convertToFormat(QImage::Format_ARGB32);
    document.pixels.setPixelColor(0, 0, QColor(20, 120, 230, 10));
    ix::CodecRegistry registry;
    auto options = ix::defaultSaveOptions(format);
    options.keepIcc = false;
    options.lossless = lossless;
    options.targetSizeEnabled = true;
    std::atomic_bool cancel = false;
    const auto path = temp_.filePath(QStringLiteral("target-size.%1").arg(QString::fromLatin1(format)));
    auto manual = ix::saveEncodeOptions(options);
    manual.quality = 90;
    auto error = registry.saveWithOptions(document, path, format, manual, true);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    options.targetBytes = QFileInfo(path).size();
    QVERIFY(options.targetBytes > 0);
    const auto reachable = ix::optimizeForTargetSize(document, options, registry, {}, cancel);
    QVERIFY2(reachable.error.isEmpty(), qPrintable(reachable.error));
    QVERIFY(reachable.quality.has_value());
    QVERIFY(reachable.bytes <= options.targetBytes);
    options.autoQuality = *reachable.quality;
    error = registry.saveWithOptions(document, path, format, ix::saveEncodeOptions(options), true);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(reachable.bytes, QFileInfo(path).size());
    const QImage decoded(path);
    QVERIFY(!decoded.isNull());
    if (format == "jpeg" || format == "webp")
        QVERIFY(!decoded.colorSpace().isValid());

    options.targetBytes = 1;
    const auto unreachable = ix::optimizeForTargetSize(document, options, registry, {}, cancel);
    QVERIFY2(unreachable.error.isEmpty(), qPrintable(unreachable.error));
    QVERIFY(unreachable.quality.has_value());
    QCOMPARE(*unreachable.quality, lossless ? 100 : 1);
    QVERIFY(unreachable.bytes > options.targetBytes);
    cancel = true;
    const auto cancelled = ix::optimizeForTargetSize(document, options, registry, {}, cancel);
    QVERIFY(!cancelled.quality.has_value());
    QVERIFY(!cancelled.error.isEmpty());
}
void SavingTests::jpegLimitsAndCancellationPrecedePixelPreparation() {
    const auto storage = ix::imageStorageOptions();
    const auto restore = qScopeGuard([storage] { ix::configureImageStorage(storage); });
    ix::configureImageStorage({false, 0, {}, 1});
    QSettings().setValue(QStringLiteral("experimental/jpegli"), false);
    ix::CodecRegistry registry;
    ix::ImageDocument document;
    document.pixels = QImage(65501, 2, QImage::Format_ARGB32);
    QVERIFY(!document.pixels.isNull());
    document.pixels.fill(Qt::transparent);
    const auto options = ix::defaultSaveOptions("jpeg");
    const auto path = temp_.filePath(QStringLiteral("too-wide-transparent.jpg"));
    const auto error = registry.saveWithOptions(document, path, "jpeg", ix::saveEncodeOptions(options), true);
    QVERIFY2(error.contains(QStringLiteral("65.500")), qPrintable(error));
    QVERIFY(!QFileInfo::exists(path));

    const std::atomic_bool cancel{false};
    const auto rejected = ix::optimizeForTargetSize(document, options, registry, {}, cancel);
    QCOMPARE(rejected.error, error);
    const auto cancelled = ix::optimizeForTargetSize(document, options, registry, {}, std::atomic_bool{true});
    QCOMPARE(cancelled.error, QStringLiteral("Abgebrochen."));
    const auto cancelledByProgress = ix::optimizeForTargetSize(
        document, options, registry, [](int, int) { return false; }, cancel);
    QCOMPARE(cancelledByProgress.error, cancelled.error);
}
void SavingTests::companionWarmupKeepsWaylandWindowUncreated() {
    const auto source = temp_.filePath(QStringLiteral("warmup.png"));
    QVERIFY(sample().save(source));
    ix::MainWindow window;
    window.show();
    window.openPath(source);
    QTRY_VERIFY(window.findChild<ix::SaveOptionsDialog *>());
    const auto *companion = window.findChild<ix::SaveOptionsDialog *>();
    QVERIFY(!companion->isVisible());
    const bool wayland = QGuiApplication::platformName().startsWith(QStringLiteral("wayland"));
    QCOMPARE(companion->internalWinId() == 0, wayland);
}
void SavingTests::repeatedSaveDialogResetsDirectoryAndFormat() {
    const bool wayland = QGuiApplication::platformName().startsWith(QStringLiteral("wayland"));
    ix::MainWindow window;
    window.show();
    QPointer<QFileDialog> warmed;
    if (!wayland) {
        QTRY_VERIFY(window.findChild<QFileDialog *>(QStringLiteral("imageSaveDialog")));
        warmed = window.findChild<QFileDialog *>(QStringLiteral("imageSaveDialog"));
        QVERIFY(!warmed->isVisible());
    }

    const auto previous = ix::loadSaveOptions("jpeg");
    int shown = 0;
    for (const auto format : {QByteArray("jpeg"), QByteArray("png")}) {
        const auto directory = temp_.filePath(QString::fromLatin1(format));
        QVERIFY(QDir().mkpath(directory));
        const auto source = QDir(directory).filePath(QStringLiteral("source.png"));
        QVERIFY(sample().save(source));
        window.openPath(source);
        QTRY_VERIFY(!window.isBusy());
        QTRY_COMPARE(window.document().path, source);
        QSettings().setValue(QStringLiteral("save/preferOriginal"), false);
        QSettings().setValue(QStringLiteral("save/format"), QString::fromLatin1(format));

        QTimer driver;
        connect(&driver, &QTimer::timeout, &window, [&] {
            auto *picker = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
            if (!picker || !picker->isVisible()) return;
            ++shown;
            const auto closePicker = qScopeGuard([picker] { picker->reject(); });
            if (!wayland) QCOMPARE(picker, warmed.data());
            QCOMPARE(picker->directory().absolutePath(), directory);
            QCOMPARE(QFileInfo(picker->selectedFiles().value(0)).fileName(),
                     format == "jpeg" ? QStringLiteral("source.jpg") : QStringLiteral("source.png"));
            auto *companion = picker->findChild<ix::SaveOptionsDialog *>();
            QVERIFY(companion);
            QCOMPARE(companion->options().format, format);
            if (format == "jpeg") {
                auto *quality = companion->findChild<QSpinBox *>(QStringLiteral("compressionQualityValue"));
                QVERIFY(quality);
                quality->setValue(previous.quality == 75 ? 76 : 75);
            }
        });
        driver.start(10);
        window.dispatch(QStringLiteral("saveAs"));
        QVERIFY(!QApplication::activeModalWidget());
        if (warmed) {
            QVERIFY(!warmed->isVisible());
            auto *companion = warmed->findChild<ix::SaveOptionsDialog *>();
            QVERIFY(companion && !companion->isVisible());
            QCOMPARE(companion->parentWidget(), warmed.data());
        }
        QCOMPARE(window.document().path, source);
    }
    QCOMPARE(shown, 2);
    QCOMPARE(ix::loadSaveOptions("jpeg"), previous);
}
void SavingTests::waylandSaveOpensOneResizableWindow() {
    if (!QGuiApplication::platformName().startsWith(QStringLiteral("wayland")))
        QSKIP("Requires a Wayland compositor");
    const auto source = temp_.filePath(QStringLiteral("wayland-source.png"));
    QVERIFY(sample().save(source));
    ix::MainWindow window;
    window.show();
    window.openPath(source);
    QTRY_VERIFY(!window.isBusy() && window.document().path == source);
    QTRY_VERIFY(window.findChild<ix::SaveOptionsDialog *>());
    auto *companion = window.findChild<ix::SaveOptionsDialog *>();
    QCOMPARE(companion->internalWinId(), WId(0));

    bool observed = false;
    bool embedded = false;
    bool resizable = false;
    QTimer driver;
    connect(&driver, &QTimer::timeout, &window, [&] {
        auto *picker = window.findChild<QFileDialog *>();
        if (!picker || !picker->isVisible()) return;
        observed = true;
        embedded = companion->isVisible() && companion->window() == picker &&
                   companion->internalWinId() == 0;
        const auto *resize = picker->findChild<QToolButton *>(QStringLiteral("savePickerWindowSize"));
        resizable = resize && resize->isVisible() && !picker->isMaximized() && !picker->isFullScreen();
        picker->reject();
    });
    driver.start(20);
    window.dispatch(QStringLiteral("saveAs"));
    QVERIFY(observed);
    QVERIFY(embedded);
    QVERIFY(resizable);
    QCOMPARE(window.document().path, source);
}
void SavingTests::embeddedCompressionSharesSaveWindow() {
    QWidget owner;
    ix::CodecRegistry registry;
    ix::SaveOptionsDialog companion(registry, &owner);
    ix::ImageDocument document;
    document.pixels = sample();
    auto options = ix::defaultSaveOptions("jpeg");
    options.targetSizeEnabled = true;
    for (int save = 0; save < 2; ++save) {
        QFileDialog picker(&owner);
        picker.setOption(QFileDialog::DontUseNativeDialog);
        picker.setAcceptMode(QFileDialog::AcceptSave);
        auto *panel = ix::addSavePickerControls(picker, true);
        QVERIFY(panel);

        companion.prepare(document, options, {}, picker, panel);
        auto endSession = qScopeGuard([&] { companion.endSession(); });
        QCOMPARE(companion.parentWidget(), panel->widget());
        QVERIFY(!companion.isWindow());
        QCOMPARE(companion.window(), &picker);
        QCOMPARE(companion.internalWinId(), WId(0));
        picker.show();
        QTRY_VERIFY(companion.isVisible());
        const auto *browser = picker.findChild<QSplitter *>(QStringLiteral("splitter"));
        QVERIFY(browser);
        // Alignment, not pixel identity. Qt only aligns two widgets exactly
        // when the style gives them the same frame and vertical metrics; on
        // macOS the splitter and the spin box/combo pair sit a pixel or two
        // apart. A real layout break (wrong grid row, collapsed panel, panel
        // above the browser) is off by far more than this, so the tolerance
        // keeps the assertion meaningful instead of style-sensitive.
        const auto aligned = [](int a, int b) { return qAbs(a - b) <= 3; };
        const QRect browserBounds(browser->mapTo(&picker, QPoint{}), browser->size());
        const QRect panelBounds(panel->mapTo(&picker, QPoint{}), panel->size());
        QVERIFY2(aligned(panelBounds.top(), browserBounds.top()),
                 qPrintable(QStringLiteral("panel top %1 vs browser top %2")
                                .arg(panelBounds.top()).arg(browserBounds.top())));
        QVERIFY2(aligned(panelBounds.bottom(), browserBounds.bottom()),
                 qPrintable(QStringLiteral("panel bottom %1 vs browser bottom %2")
                                .arg(panelBounds.bottom()).arg(browserBounds.bottom())));
        QVERIFY(panelBounds.left() > browserBounds.right());
        const auto *targetToggle = companion.findChild<QCheckBox *>(QStringLiteral("compressionTargetEnabled"));
        const auto *targetValue = companion.findChild<QDoubleSpinBox *>(QStringLiteral("compressionTargetValue"));
        const auto *targetUnit = companion.findChild<QComboBox *>(QStringLiteral("compressionTargetUnit"));
        QVERIFY(targetToggle && targetValue && targetUnit);
        QVERIFY2(aligned(targetValue->geometry().top(), targetUnit->geometry().top()),
                 qPrintable(QStringLiteral("value top %1 vs unit top %2")
                                .arg(targetValue->geometry().top()).arg(targetUnit->geometry().top())));
        QVERIFY(targetValue->geometry().top() > targetToggle->geometry().bottom());
        QVERIFY2(aligned(targetValue->geometry().left(), targetToggle->geometry().left()),
                 qPrintable(QStringLiteral("value left %1 vs toggle left %2")
                                .arg(targetValue->geometry().left()).arg(targetToggle->geometry().left())));
        auto *resize = picker.findChild<QToolButton *>(QStringLiteral("savePickerWindowSize"));
        QVERIFY(resize && resize->isVisible());
        resize->click();
        QTRY_VERIFY(picker.isMaximized());
        resize->click();
        QTRY_VERIFY(!picker.isMaximized());
        QTRY_VERIFY(companion.options().autoQuality >= 0);
        companion.setFormat("png");
        QCOMPARE(companion.options().format, QByteArray("png"));
        QVERIFY(!companion.isWindow());
        QTest::keyClick(&companion, Qt::Key_Escape);
        QVERIFY(!picker.isVisible());
        QCOMPARE(picker.result(), int(QDialog::Rejected));
        companion.endSession();
        endSession.dismiss();
        QCOMPARE(panel->widget()->layout()->count(), 0);
        QCOMPARE(companion.parentWidget(), &owner);
        QVERIFY(!companion.isWindow());
        QCOMPARE(companion.internalWinId(), WId(0));
    }
}
void SavingTests::companionRefreshesTargetAfterMetadataChange() {
    ix::CodecRegistry registry;
    ix::ImageDocument document;
    document.pixels = sample();
    auto options = ix::defaultSaveOptions("jpeg");
    options.quality = 77;
    options.targetBytes = 4101;
    options.targetSizeEnabled = true;

    QWidget owner;
    QDialog chooser(&owner);
    ix::SaveOptionsDialog companion(registry, &owner);
    companion.prepare(document, options, {}, chooser);
    companion.show();
    QTRY_VERIFY(companion.options().autoQuality >= 0);
    QCOMPARE(companion.options().quality, 77);
    auto *icc = companion.findChild<QCheckBox *>(QStringLiteral("compressionKeepIcc"));
    QVERIFY(icc);
    icc->setChecked(false);
    QCOMPARE(companion.options().targetBytes, options.targetBytes);
    const auto timers = companion.findChildren<QTimer *>(QString(), Qt::FindDirectChildrenOnly);
    QVERIFY(std::any_of(timers.cbegin(), timers.cend(), [](const QTimer *timer) {
        return timer->isActive() && timer->interval() > 0;
    }));
    QCOMPARE(companion.options().autoQuality, -1);
    QTRY_VERIFY(companion.options().autoQuality >= 0);
    const std::atomic_bool cancel = false;
    const auto expected = ix::optimizeForTargetSize(document, companion.options(), registry, {}, cancel);
    QVERIFY(expected.quality.has_value());
    QCOMPARE(companion.options().autoQuality, *expected.quality);
    auto *target = companion.findChild<QCheckBox *>(QStringLiteral("compressionTargetEnabled"));
    QVERIFY(target);
    target->setChecked(false);
    QCOMPARE(companion.options().quality, 77);
    QCOMPARE(companion.options().autoQuality, -1);
    auto *quality = companion.findChild<QSpinBox *>(QStringLiteral("compressionQualityValue"));
    QVERIFY(quality);
    QCOMPARE(quality->value(), 77);
    companion.endSession();
}
void SavingTests::pendingTargetSizeResultSurvivesEndOfSaveSession() {
    auto *pool = QThreadPool::globalInstance();
    const auto previous = pool->maxThreadCount();
    pool->setMaxThreadCount(1);
    const auto restorePool = qScopeGuard([pool, previous] { pool->setMaxThreadCount(previous); });
    QSemaphore unblock;
    auto blocker = QtConcurrent::run([&] { unblock.acquire(); });
    auto releaseWorker = qScopeGuard([&] {
        unblock.release();
        blocker.waitForFinished();
    });

    QWidget owner;
    QDialog chooser(&owner);
    ix::CodecRegistry registry;
    ix::SaveOptionsDialog companion(registry, &owner);
    ix::ImageDocument document;
    document.pixels = sample();
    auto options = ix::defaultSaveOptions("jpeg");
    options.targetSizeEnabled = true;
    companion.prepare(document, options, {}, chooser);
    companion.show();

    ix::SaveOptionsDialog::TargetOptimization pending;
    QTRY_VERIFY(pending.cancel || (pending = companion.takeTargetOptimization()).cancel);
    QVERIFY(!pending.future.isFinished());
    companion.endSession();
    QVERIFY(!pending.cancel->load());
    unblock.release();
    blocker.waitForFinished();
    releaseWorker.dismiss();
    QTRY_VERIFY(pending.future.isFinished());
    const auto result = pending.future.result();
    QVERIFY2(result.quality.has_value(), qPrintable(result.error));
    QVERIFY(result.bytes > 0);
}
void SavingTests::companionProfilesFitBeforeFirstShow_data() {
    QTest::addColumn<QString>("language");
    for (const auto *language : {"de", "en", "fr", "ko", "ja"})
        QTest::newRow(language) << QString::fromLatin1(language);
}
void SavingTests::companionProfilesFitBeforeFirstShow() {
    QFETCH(QString, language);
    const auto original = ix::uiLanguage();
    const auto restore = qScopeGuard([original] { ix::setUiLanguage(original); });
    QVERIFY(ix::setUiLanguage(language));
    QWidget owner;
    QDialog chooser(&owner);
    ix::CodecRegistry registry;
    ix::SaveOptionsDialog companion(registry, &owner);
    const auto options = ix::defaultSaveOptions("jpeg");
    const QString profile(180, QLatin1Char('W'));
    companion.prepare({}, options, {{profile, options.toJson()}}, chooser);
    const auto beforeShow = companion.size();
    companion.show();
    QCoreApplication::processEvents();
    QCOMPARE(companion.size(), beforeShow);

    const auto *combo = companion.findChild<QComboBox *>(QStringLiteral("compressionProfile"));
    QVERIFY(combo);
    QCOMPARE(combo->currentText(), profile);
    int previousRight = combo->geometry().left() - 1;
    for (const auto &name : {QStringLiteral("compressionProfileLoad"),
                             QStringLiteral("compressionProfileSave"),
                             QStringLiteral("compressionProfileDelete")}) {
        const auto *button = companion.findChild<QPushButton *>(name);
        QVERIFY(button && button->isVisible());
        QVERIFY(button->width() >= button->minimumSizeHint().width());
        QVERIFY(button->geometry().top() > combo->geometry().bottom());
        QVERIFY2(button->geometry().left() > previousRight,
                 qPrintable(QStringLiteral("%1 starts at %2, previous ends at %3")
                                .arg(name).arg(button->geometry().left()).arg(previousRight)));
        previousRight = button->geometry().right();
    }
    QVERIFY(previousRight <= combo->geometry().right());
    companion.endSession();
}
void SavingTests::compressionProfilesRoundTrip() {
    ix::SaveOptions options;
    options.format = "jpeg";
    options.quality = 77;
    options.autoQuality = 19;
    options.progressive = true;
    options.keepXmp = false;
    options.targetSizeEnabled = true;
    options.targetBytes = 200 * 1024;
    const auto json = options.toJson();
    const auto restored = ix::SaveOptions::fromJson(json);
    QCOMPARE(restored.quality, 77);
    QVERIFY(restored.progressive);
    QVERIFY(!restored.keepXmp);
    QVERIFY(restored.targetSizeEnabled);
    QCOMPARE(restored.targetBytes, 200 * 1024);
    auto maximum = options;
    maximum.targetBytes = 2048 * ix::MiB;
    QCOMPARE(ix::SaveOptions::fromJson(maximum.toJson()).targetBytes, maximum.targetBytes);
    ix::storeSaveOptions(options);
    QCOMPARE(ix::loadSaveOptions("jpeg").quality, 77);
    QCOMPARE(ix::loadSaveOptions("jpeg").autoQuality, -1);
    QJsonObject profiles;
    profiles.insert(QStringLiteral("web-photo"), json);
    ix::storeSaveProfiles(profiles);
    QCOMPARE(ix::loadSaveProfiles().value(QStringLiteral("web-photo")).toObject().value(
                 QStringLiteral("quality")).toInt(), 77);
    QVERIFY(!ix::saveProfileError(QString(), profiles, false).isEmpty());
    QVERIFY(!ix::saveProfileError(QStringLiteral("web-photo"), profiles, false).isEmpty());
    QVERIFY(ix::saveProfileError(QStringLiteral("web-photo"), profiles, true).isEmpty());
    QVERIFY(ix::saveProfileError(QStringLiteral("other"), profiles, false).isEmpty());
}
void SavingTests::unchangedJpegSaveKeepsGuiResponsive() {
    const auto path = temp_.filePath(QStringLiteral("unchanged.jpg"));
    QVERIFY(sample().save(path));
    const auto original = contents(path);
    ix::MainWindow window;
    window.show();
    window.openPath(path);
    QTRY_VERIFY_WITH_TIMEOUT(!window.isBusy() && !window.document().empty(), 10000);

    auto *pool = QThreadPool::globalInstance();
    const int previous = pool->maxThreadCount();
    pool->setMaxThreadCount(1);
    QSemaphore started, resume;
    auto blocker = QtConcurrent::run([&] {
        started.release();
        return resume.tryAcquire(1, 10000);
    });
    const auto restorePool = qScopeGuard([&] {
        resume.release();
        blocker.waitForFinished();
        pool->setMaxThreadCount(previous);
    });
    QVERIFY(started.tryAcquire(1, 10000));
    bool busyDuringCheck = false;
    QTimer timer;
    timer.setSingleShot(true);
    connect(&timer, &QTimer::timeout, &window, [&] {
        busyDuringCheck = window.isBusy();
        window.dispatch(QStringLiteral("grayscale"));
        resume.release();
    });
    timer.start(0);
    window.dispatch(QStringLiteral("save"));
    QVERIFY(busyDuringCheck);
    QVERIFY(blocker.result());
    QVERIFY(!window.isBusy());
    QVERIFY(!window.document().modified);
    QCOMPARE(contents(path), original);
}
void SavingTests::unchangedJpegOptionsDoNotWaitForProfileWriter_data() {
    QTest::addColumn<bool>("stored");
    QTest::newRow("first-save-with-defaults") << false;
    QTest::newRow("unchanged-stored-options") << true;
}
void SavingTests::unchangedJpegOptionsDoNotWaitForProfileWriter() {
    QFETCH(bool, stored);
    const auto key = QStringLiteral("save/options/jpeg");
    auto options = ix::defaultSaveOptions("jpeg");
    if (stored) {
        options.quality = 78;
        ix::storeSaveOptions(options);
    }
    QCOMPARE(QSettings().contains(key), stored);
    const QString lockPath = QSettings().fileName() + QStringLiteral(".lock");
    QSemaphore ready, saved;
    auto writer = QtConcurrent::run([&] {
        QLockFile lock(lockPath);
        const bool locked = lock.tryLock();
        ready.release();
        return locked && saved.tryAcquire(1, 1500);
    });
    ready.acquire();
    options.autoQuality = 41; // The measured quality applies only to this image.
    QElapsedTimer elapsed;
    elapsed.start();
    ix::storeSaveOptions(options);
    const auto milliseconds = elapsed.elapsed();
    saved.release();
    qInfo() << "JPEG preferences under profile lock (ms):" << milliseconds;
    QVERIFY2(writer.result(), "An unchanged JPEG option set waited for the portable profile lock");
    QCOMPARE(QSettings().contains(key), stored);
    if (stored) QCOMPARE(QSettings().value(key).toJsonObject(), options.toJson());
}
void SavingTests::perTypeMetadataMaskingDropsOnlyDeselected() {
#ifndef IX_TEST_EXIV2
    QSKIP("Optional Exiv2 backend is absent.");
#else
    const auto source = temp_.filePath(QStringLiteral("mask-source.jpg"));
    QVERIFY(sample().save(source));
    auto native = Exiv2::ImageFactory::open(source.toStdString());
    QVERIFY(native.get());
    native->readMetadata();
    native->exifData()["Exif.Image.Artist"] = "Artist";
    native->iptcData()["Iptc.Application2.Caption"] = "Caption";
    native->xmpData()["Xmp.dc.description"] = "Description";
    native->writeMetadata();
    ix::CodecRegistry registry;
    const auto read = registry.read(source);
    QVERIFY2(read.ok(), qPrintable(read.error));
    const auto &document = read.document;
    QVERIFY(document.metadata && document.metadata->hasExif && document.metadata->hasIptc &&
            document.metadata->hasXmp);

    auto options = ix::defaultSaveOptions("jpeg");
    options.keepIptc = options.keepXmp = false;
    options.targetSizeEnabled = true;
    std::atomic_bool cancel = false;
    const auto optimized = ix::optimizeForTargetSize(document, options, registry, {}, cancel);
    QVERIFY2(optimized.error.isEmpty(), qPrintable(optimized.error));
    QVERIFY(optimized.quality.has_value());
    options.autoQuality = *optimized.quality;
    const auto target = temp_.filePath(QStringLiteral("masked.jpg"));
    const auto error = registry.saveWithOptions(document, target, "jpeg", ix::saveEncodeOptions(options), true);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(QFileInfo(target).size(), optimized.bytes);
    QString warning;
    const auto metadata = ix::readMetadata(target, warning);
    QVERIFY2(warning.isEmpty(), qPrintable(warning));
    QVERIFY(metadata && metadata->hasExif);
    QCOMPARE(metadata->tags.value(QStringLiteral("Exif.Image.Artist")), QStringLiteral("Artist"));
    QVERIFY(!metadata->hasIptc && !metadata->hasXmp);
    QVERIFY(QImage(target).colorSpace().isValid());
#endif
}
void SavingTests::alphaModeControlsFlattening() {
    // Real transparency + JPEG: White flattens, Keep preserves pixels.
    QImage image(32, 32, QImage::Format_ARGB32);
    image.fill(QColor(10, 200, 30, 128));
    ix::ImageDocument document;
    document.pixels = image;
    QVERIFY(ix::imageHasRealTransparency(document.pixels));
    ix::CodecRegistry registry;
    ix::CodecRegistry::EncodeOptions white, keep;
    white.alphaWhite = 1;
    keep.alphaWhite = 0;
    const auto whiteLosses = ix::CodecRegistry::exportLosses(document, "jpeg", &white);
    const auto keepLosses = ix::CodecRegistry::exportLosses(document, "jpeg", &keep);
    QCOMPARE(whiteLosses.size(), 1);
    QCOMPARE(keepLosses.size(), 1);
    QVERIFY(whiteLosses.first().startsWith(keepLosses.first()));
    QVERIFY(whiteLosses.first() != keepLosses.first());
    const auto whitePath = temp_.filePath(QStringLiteral("alpha-white.jpg"));
    const auto keepPath = temp_.filePath(QStringLiteral("alpha-keep.jpg"));
    QVERIFY(registry.saveWithOptions(document, whitePath, "jpeg", white, true).isEmpty());
    // Keep bypasses flattening through jpegli's alpha path: still encodes.
    QVERIFY(registry.saveWithOptions(document, keepPath, "jpeg", keep, true).isEmpty());
    QVERIFY(QImageReader(whitePath).canRead());
    QVERIFY(QImageReader(keepPath).canRead());
    // Opaque images never warn and never flatten regardless of mode.
    ix::ImageDocument opaque;
    opaque.pixels = sample();
    QVERIFY(!ix::imageHasRealTransparency(opaque.pixels));
    QVERIFY(ix::CodecRegistry::exportLosses(opaque, "jpeg").isEmpty());
}
void SavingTests::transparencyDetectionUsesEveryNativeAlphaSample() {
    QImage large(4097, 4097, QImage::Format_ARGB32);
    large.fill(Qt::blue);
    QVERIFY(!ix::imageHasRealTransparency(large));
    large.setPixelColor(1, 1, Qt::transparent);
    QVERIFY(ix::imageHasRealTransparency(large));

    alignas(4) uchar padded[2][64]{};
    for (auto &line : padded)
        for (int x = 0; x < 3; ++x)
            line[x * 4 + 3] = 255;
    QImage rows(padded[0], 3, 2, sizeof padded[0], QImage::Format_RGBA8888);
    QVERIFY(!ix::imageHasRealTransparency(rows));
    padded[1][7] = 254;
    QVERIFY(ix::imageHasRealTransparency(rows));

    QImage rgba64(1, 1, QImage::Format_RGBA64_Premultiplied);
    rgba64.fill(Qt::black);
    QVERIFY(!ix::imageHasRealTransparency(rgba64));
    reinterpret_cast<QRgba64 *>(rgba64.scanLine(0))[0] = QRgba64::fromRgba64(0, 0, 0, 65534);
    QVERIFY(ix::imageHasRealTransparency(rgba64));
}
void SavingTests::exportWithoutIccPreservesPaletteAndProperties() {
    ix::ImageDocument document;
    auto &pixels = document.pixels;
    pixels = QImage(37, 19, QImage::Format_Indexed8);
    pixels.setColorTable({qRgb(40, 80, 120), qRgba(220, 50, 10, 190)});
    pixels.fill(0);
    pixels.setPixel(5, 8, 1);
    pixels.setColorSpace(QColorSpace::DisplayP3);
    pixels.setDotsPerMeterX(11811);
    pixels.setDotsPerMeterY(5906);
    pixels.setText(QStringLiteral("Description"), QStringLiteral("Indexed export"));
    const auto key = pixels.cacheKey();
    ix::CodecRegistry::EncodeOptions options;
    options.keepIcc = false;
    const auto path = temp_.filePath(QStringLiteral("without-profile.png"));
    const auto failure = ix::CodecRegistry().saveWithOptions(document, path, "png", options, true);
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    const QImage saved(path);
    QVERIFY(!saved.colorSpace().isValid());
    QCOMPARE(saved.size(), pixels.size());
    QCOMPARE(saved.colorTable(), pixels.colorTable());
    for (int y = 0; y < pixels.height(); ++y)
        for (int x = 0; x < pixels.width(); ++x)
            QCOMPARE(saved.pixelIndex(x, y), pixels.pixelIndex(x, y));
    QCOMPARE(saved.dotsPerMeterX(), pixels.dotsPerMeterX());
    QCOMPARE(saved.dotsPerMeterY(), pixels.dotsPerMeterY());
    QCOMPARE(saved.text(QStringLiteral("Description")), pixels.text(QStringLiteral("Description")));
    QCOMPARE(pixels.colorSpace(), QColorSpace(QColorSpace::DisplayP3));
    QCOMPARE(pixels.cacheKey(), key);
}
void SavingTests::unsupportedIccRespectsExportChoice_data() {
    QTest::addColumn<bool>("jpegli");
    QTest::newRow("qt") << false;
    QTest::newRow("jpegli") << true;
}
void SavingTests::unsupportedIccRespectsExportChoice() {
    QFETCH(bool, jpegli);
    auto profile = QColorSpace(QColorSpace::SRgb).iccProfile();
    QVERIFY(profile.size() > 36);
    profile[36] = 'x';
    ix::ImageDocument document;
    document.pixels = sample();
    document.pixels.setColorSpace(QColorSpace::fromIccProfile(profile));
    QVERIFY(!document.pixels.colorSpace().isValid());
    QCOMPARE(document.pixels.colorSpace().iccProfile(), profile);
    QSettings().setValue(QStringLiteral("experimental/jpegli"), jpegli);
    ix::CodecRegistry registry;
    ix::CodecRegistry::EncodeOptions options;
    const auto path = temp_.filePath(QStringLiteral("unsupported-icc.jpg"));
    QVERIFY(!registry.exportLosses(document, "bmp", &options).isEmpty());
    QVERIFY(registry.saveWithOptions(document, path, "jpeg", options, true).isEmpty());
    QVERIFY(contents(path).contains(profile));
    options.keepIcc = false;
    QVERIFY(registry.exportLosses(document, "bmp", &options).isEmpty());
    QVERIFY(registry.saveWithOptions(document, path, "jpeg", options, true).isEmpty());
    QVERIFY(!contents(path).contains("ICC_PROFILE"));
    QVERIFY(!QImage(path).isNull());
    QCOMPARE(document.pixels.colorSpace().iccProfile(), profile);
}
void SavingTests::jpegFilterMatchesCanonicalFormat() {
    // A JFIF-labeled filter (as advertised by some Qt builds) must resolve
    // to the canonical jpeg entry, never to a phantom JFIF default.
    const auto formats = ix::writableSaveFormats();
    const auto byId = [&](const QByteArray &id) {
        return std::find_if(formats.cbegin(), formats.cend(),
                            [&](const auto &f) { return f.id == id; });
    };
    QVERIFY(byId("jpeg") != formats.cend());
    QCOMPARE(ix::canonicalSaveFormat(QByteArray("jfif")), QByteArray("jpeg"));
    // selectedSaveTarget prefers the filename suffix, falling back to the
    // filter; a bare name with a JPEG filter lands on jpeg, not jfif.
    const auto jpegFilter = byId("jpeg")->filter();
    QCOMPARE(byId("jpeg")->extensions.first(), QStringLiteral("jpg"));
    const auto target = ix::selectedSaveTarget(temp_.filePath(QStringLiteral("photo")),
                                               jpegFilter, formats);
    QCOMPARE(target.format.id, QByteArray("jpeg"));
    QVERIFY(target.suggestedPath.endsWith(QStringLiteral(".jpg")));
}

void SavingTests::everyWritableCapabilityIdIsCanonicalAndWritable() {
    // The format combos store cap.extensions.first() as their data. That value
    // must be canonical: Qt builds that advertise JFIF first would otherwise
    // store "jfif", and the batch plan would name outputs .jfif.
    ix::CodecRegistry registry;
    const auto formats = ix::writableSaveFormats();
    for (const auto &cap : registry.capabilities()) {
        if (!cap.write || cap.extensions.isEmpty())
            continue;
        const auto raw = cap.extensions.first().toLatin1();
        const auto id = ix::canonicalSaveFormat(raw);
        QVERIFY2(std::any_of(formats.cbegin(), formats.cend(), [&](const auto &format) {
            return format.id == id;
        }), qPrintable(QStringLiteral("Missing writable capability %1 in the save picker").arg(QString::fromLatin1(id))));
        QVERIFY2(ix::CodecRegistry::canWrite(id),
                 qPrintable(QStringLiteral("capability %1 -> id %2 is not writable")
                                .arg(QString::fromLatin1(raw), QString::fromLatin1(id))));
        QVERIFY2(id != QByteArray("jfif") && id != QByteArray("jpg") &&
                     id != QByteArray("jpe") && id != QByteArray("tif"),
                 qPrintable(QStringLiteral("alias id %1 would leak into format combos")
                                .arg(QString::fromLatin1(id))));
    }
}
int main(int argc,char **argv) {
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc,argv);SavingTests tests;return QTest::qExec(&tests,argc,argv);
}
#include "saving_ixview.moc"
