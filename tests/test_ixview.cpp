#include <QSettings>
#include "core/image_storage.h"
#include "core/image_document.h"
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 IxView contributors
#include "animation_fixture.h"
#include "file_dialog_driver.h"
#include "core/app_storage.h"
#include "core/apng_codec.h"
#include "core/batch_pipeline.h"
#include "core/batch_processor.h"
#include "core/codec_registry.h"
#include "core/directory_index.h"
#include "core/file_operations.h"
#include "core/image_catalog.h"
#include "core/image_loading.h"
#include "core/turbojpeg_codec.h"
#include "core/jpeg_transform.h"
#include "core/localization.h"
#include "core/metadata.h"
#include <QPaintEvent>
#include <QScopeGuard>
#include <QSemaphore>
#include <QLockFile>
#include <QtConcurrent>
#include "core/plugin_store.h"
#include "core/preview_service.h"
#include "core/processing.h"
#include "core/resize_model.h"
#include "core/rotation.h"
#include "core/selection.h"
#include "ui/action_search.h"
#include "ui/application.h"
#include "ui/crop_ratios.h"
#include "ui/crop_geometry.h"
#include "ui/dialogs.h"
#include "ui/icons.h"
#include "ui/library_dialog.h"
#include "ui/main_window.h"
#include "ui/pipeline_dialog.h"
#include "ui/platform_support.h"
#include "ui/preview_strip.h"
#include "ui/resize_dialog.h"
#include "ui/rotation_dialog.h"
#include "ui/settings_dialog.h"
#include "ui/file_navigation.h"
#include "ui/worker_wait.h"
#include <QBuffer>
#include <QColorSpace>
#include <QCollator>
#include <QCryptographicHash>
#include <QFileOpenEvent>
#include <QImageReader>
#include <QImageWriter>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLibrary>
#include <QMouseEvent>
#include <QScopeGuard>
#include <QSysInfo>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <dwmapi.h>
#endif
#include <QtEndian>
#include <QtTest>
#include <QtWidgets>
#include <cmath>
#include <limits>
#include <numbers>
#include <tiffio.h>
#ifdef IX_TEST_ARCHIVE
#include <KZip>
#endif
#ifdef IX_TEST_EXIV2
#include <exiv2/exiv2.hpp>
#endif
namespace {
void hoverAt(QWidget *surface, QPoint point) {
    // Dispatch through the widget: native QTest::mouseMove relies on desktop
    // pointer delivery, which is unavailable in unattended Windows sessions.
    QMouseEvent event(QEvent::MouseMove, QPointF(point), QPointF(surface->mapToGlobal(point)),
                      Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(surface, &event);
}
#ifdef Q_OS_WIN
HWND transitionCoverHandle(const QObject *cover) {
    return cover ? reinterpret_cast<HWND>(cover->property("nativeHandle").value<quintptr>()) : nullptr;
}
#endif
QImage pattern(int w = 64, int h = 48) {
    QImage image(w, h, QImage::Format_ARGB32);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            image.setPixelColor(
                x, y, QColor((x * 31 + y * 3) % 256, (y * 47 + x * 7) % 256, (x * 19 + y * 11) % 256, 255));
    image.setColorSpace(QColorSpace::SRgb);
    image.setDotsPerMeterX(3780);
    image.setDotsPerMeterY(3780);
    return image;
}
QByteArray gif() {
    return QByteArray::fromHex(
        "47494638396101000100800000000000ff000021ff0b4e45545343415045322e30030100000021f904000a0000002c000000"
        "000100010000020244010021f904000a0000002c00000000010001000002024c01003b");
}
class PaintRegionProbe : public QObject {
  public:
    QRegion painted;
    bool eventFilter(QObject *object, QEvent *event) override {
        if (event->type() == QEvent::Paint)
            painted |= static_cast<QPaintEvent *>(event)->region();
        return QObject::eventFilter(object, event);
    }
};
bool reviewedOverwrite(ix::MainWindow &window, const QString &input, const QString &target) {
    bool completed = false;
    QTimer watchdog;
    watchdog.setSingleShot(true);
    QObject::connect(&watchdog, &QTimer::timeout, &window, [] {
        if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget()))
            dialog->reject();
    });
    watchdog.start(15000);
    QTimer::singleShot(0, &window, [&] {
        auto *dialog = qobject_cast<ix::PipelineDialog *>(QApplication::activeModalWidget());
        QVERIFY(dialog);
        auto close = qScopeGuard([&] { static_cast<QDialog *>(dialog)->reject(); });
        auto *inputs = dialog->findChild<QListWidget *>(QStringLiteral("pipelineInputs"));
        inputs->clear();
        inputs->addItem(input);
        auto *chain = dialog->findChild<QListWidget *>(QStringLiteral("pipelineChain"));
        chain->clear();
        auto *step = new QListWidgetItem(QStringLiteral("PNG"), chain);
        step->setData(Qt::UserRole, QJsonObject{{QStringLiteral("type"), QStringLiteral("export")},
            {QStringLiteral("parameters"), QJsonObject{{QStringLiteral("format"), QStringLiteral("png")}}}});
        dialog->findChild<QLineEdit *>(QStringLiteral("pipelineOutput"))->setText(QFileInfo(target).absolutePath());
        dialog->findChild<QLineEdit *>(QStringLiteral("pipelinePattern"))->setText(QFileInfo(target).completeBaseName());
        dialog->findChild<QCheckBox *>(QStringLiteral("pipelineOverwrite"))->setChecked(true);
        auto *start = dialog->findChild<QPushButton *>(QStringLiteral("pipelineStart"));
        QVERIFY(start->isEnabled());
        start->click();
        QTRY_VERIFY_WITH_TIMEOUT(start->text() == ix::localized(QStringLiteral("Starten")), 10000);
        completed = QImage(target) == QImage(input);
    });
    window.dispatch(QStringLiteral("batch"));
    return completed;
}
} // namespace
class IxTests : public QObject {
    Q_OBJECT
  private:
    QTemporaryDir temporary_{QStringLiteral(IX_TEST_OUTPUT "/run-XXXXXX")};
    QString dir(QString name) const {
        return temporary_.filePath(name);
    }
  private slots:
    void init() {
        ix::configureImageStorage({false});
        QSettings().setValue(QStringLiteral("performance/swapEnabled"), false);
        // Existing workflow fixtures deliberately exercise the configured discard mode.
        QSettings().setValue(QStringLiteral("navigation/askToSave"), false);
    }
    void initTestCase() {
        ix::initializeImageMemoryLimit(512);
        ix::configureImageStorage({false});
        QVERIFY(temporary_.isValid());
        QCoreApplication::setOrganizationName(QStringLiteral("IxViewTests"));
        QCoreApplication::setApplicationName(QStringLiteral("Isolated"));
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temporary_.path());
        QSettings().setValue(QStringLiteral("performance/swapEnabled"), false);
        QApplication::clipboard()->clear();
    }
    void fileOpenEventRouting() {
        auto *app = dynamic_cast<ix::Application *>(qApp);
        QVERIFY(app);
        QString received;
        auto previous = app->fileOpened;
        app->fileOpened = [&received](const QString &path) { received = path; };
        QString path = dir(QString::fromUtf8("Finder-\xc3\xa4\xe6\x97\xa5.png"));
        QFileOpenEvent event(path);
        QVERIFY(QCoreApplication::sendEvent(app, &event));
        QCOMPARE(received, path);
        app->fileOpened = std::move(previous);
        QVERIFY(ix::referenceFont(8).pointSize() == 8);
    }

    void directoryIndexNaturalAndReverse() {
        auto folder = dir(QStringLiteral("indexed"));
        QDir().mkpath(folder);
        for (auto name : {"image10.png", "image2.png", "image1.png"}) {
            QFile file(folder + QLatin1Char('/') + QString::fromLatin1(name));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("data");
        }
        auto result = ix::scanDirectory(folder, {QStringLiteral("png")}, 0, false);
        QCOMPARE(result.files.size(), 3);
        QVERIFY(result.files[0].endsWith(QStringLiteral("image1.png")));
        QVERIFY(result.files[1].endsWith(QStringLiteral("image2.png")));
        for (int i = 0; i < 3; ++i)
            QCOMPARE(result.positions.value(result.files[i]), i);
        auto reverse = ix::scanDirectory(folder, {QStringLiteral("png")}, 0, true);
        QCOMPARE(reverse.files.first(), result.files.last());
        std::atomic_bool cancel = true;
        QVERIFY(ix::scanDirectory(folder, {QStringLiteral("png")}, 0, false, &cancel).files.isEmpty());
    }
    void directoryStreamingMatchesSortingFiltersAndLatest() {
        const auto folder = dir(QStringLiteral("stream-index"));
        QVERIFY(QDir().mkpath(folder + QStringLiteral("/subdirectory.png")));
        const QStringList names{QStringLiteral("image10.PNG"), QStringLiteral("image2.png"),
                                QStringLiteral("Image2.png"), QStringLiteral("ä 日本 3.png"),
                                QStringLiteral("not-an-image.txt"), QStringLiteral(".hidden.png")};
        const auto epoch = QDateTime::fromSecsSinceEpoch(1700000000, QTimeZone::UTC);
        for (int i = 0; i < names.size(); ++i) {
            QFile file(folder + QLatin1Char('/') + names[i]);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(QByteArray(i + 1, 'x')), qint64(i + 1));
            // Buffered writes must reach the file before setting its mtime.
            // Otherwise close() can overwrite the fixture's timestamp on Unix.
            QVERIFY(file.flush());
            const auto modified = epoch.addSecs(i * 10);
            QVERIFY(file.setFileTime(modified, QFileDevice::FileModificationTime));
            file.close();
            QCOMPARE(QFileInfo(file.fileName()).lastModified(QTimeZone::UTC), modified);
        }
        QLocale locale;
        if (locale.language() == QLocale::C)
            locale = QLocale(QLocale::German, QLocale::Germany);
        for (int sorting = 0; sorting < 4; ++sorting)
            for (bool reverse : {false, true}) {
                auto entries = QDir(folder).entryInfoList({QStringLiteral("*.png")}, QDir::Files, QDir::NoSort);
                QCollator collator(locale);
                collator.setNumericMode(sorting == 0);
                collator.setCaseSensitivity(Qt::CaseInsensitive);
                std::sort(entries.begin(), entries.end(), [&](const auto &a, const auto &b) {
                    int order = 0;
                    if (sorting == 2)
                        order = a.lastModified() < b.lastModified() ? -1 : a.lastModified() > b.lastModified() ? 1 : 0;
                    else if (sorting == 3)
                        order = a.size() < b.size() ? -1 : a.size() > b.size() ? 1 : 0;
                    if (!order)
                        order = collator.compare(a.fileName(), b.fileName());
                    if (!order)
                        order = QString::compare(a.fileName(), b.fileName(), Qt::CaseSensitive);
                    return reverse ? order > 0 : order < 0;
                });
                QStringList expected;
                for (const auto &entry : entries)
                    expected.append(entry.absoluteFilePath());
                const auto snapshot = ix::scanDirectory(folder, {QStringLiteral("png")}, sorting, reverse);
                QCOMPARE(snapshot.files, expected);
                for (int i = 0; i < expected.size(); ++i)
                    QCOMPARE(snapshot.positions.value(expected[i], -1), i);
                const auto newest = *std::max_element(entries.cbegin(), entries.cend(), [](const auto &a, const auto &b) {
                    return a.lastModified() < b.lastModified();
                });
                QCOMPARE(snapshot.latest, newest.absoluteFilePath());
            }
        const auto noLatest = ix::scanDirectory(folder, {QStringLiteral("png")}, 0, false, nullptr, false);
        QVERIFY(noLatest.latest.isEmpty());
        std::atomic_bool cancelled = true;
        QVERIFY(ix::scanDirectory(folder, {QStringLiteral("png")}, 0, false, &cancelled).files.isEmpty());
        QVERIFY(ix::scanDirectory(folder + QStringLiteral("/missing"), {QStringLiteral("png")}, 0, false).files.isEmpty());
#ifndef Q_OS_WIN
        const auto link = folder + QStringLiteral("/linked.png");
        QVERIFY(QFile::link(folder + QStringLiteral("/image2.png"), link));
        QVERIFY(ix::scanDirectory(folder, {QStringLiteral("png")}, 0, false).files.contains(link));
#endif
    }
    void directoryExtensionFiltersMatchQt_data() {
        QTest::addColumn<QStringList>("extensions");
        QTest::newRow("simple") << QStringList{QStringLiteral("png"),QStringLiteral("jpg"),QStringLiteral("svgz")};
        QTest::newRow("mixed-case") << QStringList{QStringLiteral("PNG"),QStringLiteral("JpG"),QStringLiteral("SVGZ")};
        QTest::newRow("duplicates") << QStringList{QStringLiteral("png"),QStringLiteral("PNG"),QStringLiteral("png")};
        QTest::newRow("compound") << QStringList{QStringLiteral("tar.gz")};
        QTest::newRow("wildcard") << QStringList{QStringLiteral("png*")};
        QTest::newRow("unicode") << QStringList{QString::fromUtf8("\xc3\xa4")};
        QTest::newRow("empty-extension") << QStringList{QString()};
        QTest::newRow("empty") << QStringList{};
    }
    void directoryExtensionFiltersMatchQt() {
        QFETCH(QStringList,extensions);
        const auto folder=dir(QStringLiteral("extension-filter-")+QString::fromLatin1(QTest::currentDataTag()));
        QVERIFY(QDir().mkpath(folder+QStringLiteral("/directory.png")));
        const QStringList names{QStringLiteral("image10.PNG"),QStringLiteral("image2.jpg"),
            QStringLiteral("scan.2026.svgz"),QStringLiteral("archive.tar.gz"),QStringLiteral("almost.apng"),
            QStringLiteral("png"),QStringLiteral("imagepng"),QStringLiteral("near.pngx"),
            QStringLiteral("image.txt"),QStringLiteral(".hidden.png"),
            QString::fromUtf8("unicode.\xc3\xa4"),QString::fromUtf8("long-s.\xc5\xbfvgz")};
        for (const auto &name:names) {
            QFile file(folder+QLatin1Char('/')+name);
            QVERIFY(file.open(QIODevice::WriteOnly)); QCOMPARE(file.write("fixture"),qint64(7));
        }
        QStringList patterns;
        for (const auto &ext:extensions) patterns.append(QStringLiteral("*.")+ext);
        auto expected=QDir(folder).entryList(patterns,QDir::Files,QDir::NoSort);
        for (bool latest:{false,true}) {
            const auto snapshot=ix::scanDirectory(folder,extensions,0,false,nullptr,latest);
            QStringList actual;
            for (int i=0;i<snapshot.files.size();++i) {
                actual.append(QFileInfo(snapshot.files[i]).fileName());
                QCOMPARE(snapshot.positions.value(snapshot.files[i],-1),i);
            }
            actual.sort(); expected.sort(); QCOMPARE(actual,expected);
            if (latest && !actual.isEmpty()) QVERIFY(snapshot.files.contains(snapshot.latest));
            else QVERIFY(snapshot.latest.isEmpty());
        }
    }
    void neighborPreviewsReuseWidgetsAndRefreshChangedFiles() {
        QSettings settings;
        QVariantMap saved;
        for (const auto &key : settings.allKeys())
            saved.insert(key, settings.value(key));
        auto restore = qScopeGuard([saved] {
            QSettings s;
            s.clear();
            for (auto it = saved.begin(); it != saved.end(); ++it)
                s.setValue(it.key(), it.value());
        });
        settings.setValue(QStringLiteral("preview/previous"), 5);
        settings.setValue(QStringLiteral("preview/next"), 5);
        const auto folder = dir(QStringLiteral("reuse-thumbnails"));
        QVERIFY(QDir().mkpath(folder));
        QStringList files;
        for (int i = 0; i < 13; ++i) {
            files.append(folder + QStringLiteral("/reuse-thumb-%1.png").arg(i));
            QImage image(320, 240, QImage::Format_RGB32);
            image.fill(Qt::red);
            QVERIFY(image.save(files.last()));
        }
        ix::PreviewStrip strip;
        strip.resize(1200, 104);
        strip.show();
        strip.setFiles(files, 6);
        auto buttons = [&] {
            QHash<QString, QToolButton *> result;
            for (auto *button : strip.findChildren<QToolButton *>(QStringLiteral("neighborPreview")))
                result.insert(button->property("previewPath").toString(), button);
            return result;
        };
        QTRY_VERIFY(buttons().value(files.at(3))->property("previewImageKey").isValid());
        auto *retained = buttons().value(files.at(3));
        QPointer<QLabel> currentMarker = strip.findChild<QLabel *>(QStringLiteral("currentNeighborMarker"));
        const auto iconKey = retained->icon().cacheKey();
        QPointer<QToolButton> removed = buttons().value(files.at(1));
        strip.setFiles(files, 7);
        QVERIFY(currentMarker);
        QCOMPARE(strip.findChild<QLabel *>(QStringLiteral("currentNeighborMarker")), currentMarker.data());
        QCOMPARE(buttons().value(files.at(3)), retained);
        QCOMPARE(retained->icon().cacheKey(), iconKey);
        QVERIFY(removed.isNull());
        QCOMPARE(buttons().size(), 10);
        QTest::qWait(100);
        QCOMPARE(retained->icon().cacheKey(), iconKey);
        QSignalSpy open(&strip, &ix::PreviewStrip::openRequested);
        retained->click();
        QCOMPARE(open.count(), 1);
        QCOMPARE(open[0][0].toString(), files.at(3));
        QImage replacement(320, 240, QImage::Format_RGB32);
        replacement.fill(Qt::green);
        QVERIFY(replacement.save(files.at(3)));
        strip.setFiles(files, 6);
        QCOMPARE(buttons().value(files.at(3)), retained);
        QTRY_COMPARE(retained->icon().pixmap(68, 50).toImage().pixelColor(34, 25), QColor(Qt::green));
        QVERIFY(QFile::remove(files.at(3)));
        // A similarly named file must never stand in for the deleted entry.
        QVERIFY(replacement.save(files.at(3) + QStringLiteral(".png")));
        strip.setFiles(files, 7);
        QTRY_VERIFY(!retained->property("previewImageKey").isValid());
        QVERIFY(retained->toolTip().contains(QStringLiteral("Keine schnelle Vorschau")));
        auto newFiles = files;
        newFiles.detach();
        QPointer<QToolButton> beforeReset = retained;
        strip.setFiles(newFiles, 7);
        QVERIFY(beforeReset.isNull());
        strip.setFiles({}, -1);
        QVERIFY(buttons().isEmpty());
        // The main window must keep the shared list during navigation as well.
        settings.setValue(QStringLiteral("view/previewStrip"), true);
        settings.setValue(QStringLiteral("navigation/sort"), 0);
        settings.setValue(QStringLiteral("navigation/reverse"), false);
        QStringList unexpectedDialogs;
        QTimer modalGuard;
        connect(&modalGuard, &QTimer::timeout, qApp, [&] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                unexpectedDialogs.append(box->text());
                qWarning().noquote() << box->text();
                box->done(QMessageBox::Cancel);
            }
        });
        modalGuard.start(20);
        ix::MainWindow window;
        window.show();
        window.openPath(files.at(6));
        QTRY_COMPARE(window.document().path, files.at(6));
        auto windowButton = [&]() -> QToolButton * {
            for (auto *button : window.findChildren<QToolButton *>(QStringLiteral("neighborPreview")))
                if (button->property("previewPath").toString() == files.at(4))
                    return button;
            return nullptr;
        };
        QTRY_VERIFY(windowButton());
        QPointer<QToolButton> sharedButton = windowButton();
        window.dispatch(QStringLiteral("next"));
        QTRY_COMPARE(window.document().path, files.at(7));
        QVERIFY(sharedButton);
        QCOMPARE(windowButton(), sharedButton.data());
        QVERIFY2(unexpectedDialogs.isEmpty(), qPrintable(unexpectedDialogs.join(QLatin1Char('\n'))));
        window.close();
    }
    void unavailableViewNeedsAnEmptyImageToPaintBlack() {
        ix::ImageView view;
        view.resize(120, 80);
        view.background = Qt::darkGray; // a theme colour that is not black
        view.show();
        QCoreApplication::processEvents();
        const auto center = [&] {
            const auto ratio = view.viewport()->devicePixelRatioF();
            QImage result(QSize(qCeil(view.viewport()->width() * ratio),
                                qCeil(view.viewport()->height() * ratio)),
                          QImage::Format_RGB32);
            result.setDevicePixelRatio(ratio);
            result.fill(Qt::magenta);
            view.viewport()->render(&result);
            return result.pixelColor(result.width() / 2, result.height() / 2);
        };
        QImage image(240, 160, QImage::Format_RGB32); // same aspect as the viewport
        image.fill(Qt::red);
        view.setImage(image);
        view.setUnavailable(true);
        // The deletion path relies on this: an unavailable view still paints the
        // image it holds, so showing black requires emptying the view instead of
        // only flagging it.
        QCOMPARE(center(), QColor(Qt::red));
        view.setImage({});
        QCOMPARE(center(), QColor(Qt::black));
    }
    void displayCachePreservesPixelsAndInvalidates() {
        ix::ImageView view;
        view.resize(172, 128);
        view.show();
        QCoreApplication::processEvents();
        auto render = [&] {
            const auto ratio = view.viewport()->devicePixelRatioF();
            QImage result(QSize(qCeil(view.viewport()->width() * ratio), qCeil(view.viewport()->height() * ratio)), QImage::Format_RGB32);
            result.setDevicePixelRatio(ratio);
            result.fill(Qt::magenta);
            view.viewport()->render(&result);
            return result;
        };
        for (auto format : {QImage::Format_RGB32, QImage::Format_ARGB32, QImage::Format_RGBA64,
                             QImage::Format_Grayscale16, QImage::Format_RGBA16FPx4}) {
            auto original = pattern(640, 480);
            for (int y = 0; y < original.height(); ++y) {
                auto *row = reinterpret_cast<QRgb *>(original.scanLine(y));
                for (int x = 0; x < original.width(); ++x)
                    row[x] = qRgba(qRed(row[x]), qGreen(row[x]), qBlue(row[x]), (x * 13 + y * 7) % 256);
            }
            auto source = original.convertToFormat(format);
            if (format == QImage::Format_RGBA64)
                for (int y = 0; y < source.height(); ++y) {
                    auto *row = reinterpret_cast<QRgba64 *>(source.scanLine(y));
                    for (int x = 0; x < source.width(); ++x)
                        row[x] = QRgba64::fromRgba64((x * 101 + y * 79) % 65536, (x * 97 + y * 61) % 65536,
                                                    (x * 53 + y * 151) % 65536, (x * 257 + y * 137) % 65536);
                }
            const auto untouched = source.copy();
            for (bool smooth : {false, true}) {
                view.setImage(source);
                view.setSmooth(smooth);
                view.setFit(ix::ImageView::Fit::Window);
                for (const auto background : {QColor(Qt::black), QColor(71, 119, 207)}) {
                    view.background = background;
                    view.setDisplayCacheEnabled(true);
                    const auto first = render();
                    QCOMPARE(render(), first);
                    view.setSelection(QRect(21, 47, 204, 127));
                    view.grid = true;
                    view.setInformationOverlay(QStringLiteral("640 × 480"), Qt::BottomRightCorner);
                    const auto overlays = render();
                    view.setDisplayCacheEnabled(false);
                    QCOMPARE(render(), overlays);
                    view.grid = false;
                    view.setInformationOverlay({}, Qt::BottomRightCorner);
                    view.setSelection({});
                    QCOMPARE(render(), first);
                    // Source edits and a changed zoom/centering invalidate the base.
                    auto changed = source; changed.fill(QColor(219, 31, 113, 127));
                    view.setImage(changed);
                    view.setZoom(.21);
                    view.setCentered(false);
                    view.setDisplayCacheEnabled(true);
                    const auto update = render();
                    QCOMPARE(render(), update);
                    view.setDisplayCacheEnabled(false);
                    QCOMPARE(render(), update);
                    view.resize(196, 143);
                    view.setDisplayCacheEnabled(true);
                    const auto resized = render();
                    QCOMPARE(render(), resized);
                    view.setDisplayCacheEnabled(false);
                    QCOMPARE(render(), resized);
                    view.resize(172, 128);
                    view.setImage(source);
                    view.setCentered(true);
                    view.setFit(ix::ImageView::Fit::Window);
                }
                QCOMPARE(source, untouched);
            }
        }
        view.setImage(pattern(640, 480));
        view.setFit(ix::ImageView::Fit::Window);
        const auto redirected = [&](const QTransform &transform) {
            QImage output(400, 300, QImage::Format_RGB32);
            output.fill(Qt::magenta);
            QPainter painter(&output);
            painter.setTransform(transform);
            view.viewport()->render(&painter, QPoint(7, 11));
            return output;
        };
        for (const auto &transform : {QTransform::fromScale(1.5, 1.5), QTransform::fromTranslate(.25, .5),
                                      QTransform(1, 0, .0005, 0, 1, .0003, 0, 0, 1)}) {
            view.setDisplayCacheEnabled(false);
            const auto expected = redirected(transform);
            view.setDisplayCacheEnabled(true);
            render(); render();
            QCOMPARE(redirected(transform), expected);
        }
    }
    void imageLoadingSeparatesOriginalAndDisplay() {
        const auto path = dir(QStringLiteral("load-service-ä-日本.png"));
        auto original = pattern().convertToFormat(QImage::Format_RGBA64);
        original.setColorSpace(QColorSpace::DisplayP3);
        QVERIFY(original.save(path));
        ix::ImageLoadCache::clear();
        ix::CodecRegistry registry;
        int previews = 0;
        ix::ImageLoadRequest request{path};
        const auto loaded = ix::loadImage(registry, request, [&](QImage) { ++previews; });
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.document.pixels.convertToFormat(QImage::Format_RGBA64), original);
        QCOMPARE(loaded.document.pixels.colorSpace(), QColorSpace(QColorSpace::DisplayP3));
        QCOMPARE(loaded.display.colorSpace(), QColorSpace(QColorSpace::SRgb));
        QCOMPARE(loaded.document.sourceRevision, ix::imageFileKey(path));
        QCOMPARE(previews, 0);
        request.manageColor = false;
        auto unmanaged = ix::loadImage(registry, request);
        QCOMPARE(unmanaged.display, unmanaged.document.pixels);
        request.sharpenDisplay = true;
        const auto sharpened = ix::loadImage(registry, request);
        QVERIFY(sharpened.error.isEmpty());
        QCOMPARE(sharpened.document.pixels, unmanaged.document.pixels);
        unmanaged.document.pixels.fill(Qt::red);
        QCOMPARE(ix::loadImage(registry, request).document.pixels.convertToFormat(QImage::Format_RGBA64), original);
        request.page = 999;
        const auto missingPage = ix::loadImage(registry, request);
        QVERIFY(!missingPage.error.isEmpty());
        QVERIFY(missingPage.document.empty() && missingPage.display.isNull());
        request.path += QStringLiteral(".missing");
        const auto missingFile = ix::loadImage(registry, request);
        QVERIFY(!missingFile.error.isEmpty());
        QVERIFY(missingFile.document.empty() && missingFile.display.isNull());
    }
    void previewsAndCacheIsolation() {
        auto path = dir(QStringLiteral("preview-cache.png"));
        QVERIFY(pattern(400, 300).save(path));
        auto preview = ix::loadPreview(path, {80, 80});
        QCOMPARE(preview.size(), QSize(80, 60));
        std::atomic_bool cancel = true;
        QVERIFY(ix::loadPreview(path, {80, 80}, &cancel).isNull());
        ix::CodecRegistry registry;
        auto first = ix::ImageLoadCache::read(registry, path);
        QVERIFY(first.ok());
        auto original = first.document.pixels.pixel(0, 0);
        first.document.pixels.fill(Qt::red);
        auto second = ix::ImageLoadCache::read(registry, path);
        QCOMPARE(second.document.pixels.pixel(0, 0), original);
        ix::PreviewService service;
        QSignalSpy ready(&service, &ix::PreviewService::ready);
        service.request(path, {80, 80}, 7);
        QTRY_COMPARE(ready.count(), 1);
        QCOMPARE(ready[0][2].toInt(), 7);
        auto raw = dir(QStringLiteral("invalid.nef"));
        QFile file(raw);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("invalid");
        file.close();
        QVERIFY(ix::loadPreview(raw).isNull());
    }
    void previewCancellationDropsQueuedWork() {
        const auto path = dir(QStringLiteral("preview-cancel.png"));
        QVERIFY(pattern(400, 300).save(path));
        ix::PreviewService service;
        QSignalSpy ready(&service, &ix::PreviewService::ready);
        for (int generation = 0; generation < 200; ++generation) {
            service.cancel();
            for (int n = 0; n < 10; ++n)
                service.request(path, {80, 80}, generation);
        }
        // No event-loop yield: even completed workers must not leave thousands
        // of future watchers and completion events behind a navigation burst.
        QVERIFY(service.findChildren<QFutureWatcherBase *>().size() <= 2);
        service.cancel();
        service.request(path, {80, 80}, 999);
        QTRY_COMPARE(ready.size(), 1);
        QCOMPARE(ready.first().at(2).toInt(), 999);
        QCOMPARE(qvariant_cast<QImage>(ready.first().at(1)).size(), QSize(80, 60));
        // A ready callback may cancel/requeue the next generation.
        connect(&service, &ix::PreviewService::ready, &service, [&](const QString &, const QImage &, int generation) {
            if (generation == 1000) {
                service.cancel();
                service.request(path, {40, 40}, 1001);
            }
        });
        service.request(path, {80, 80}, 1000);
        QTRY_COMPARE(ready.size(), 3);
        QCOMPARE(ready.last().at(2).toInt(), 1001);
    }
    void retainedPreviewFinishesInTheOriginalJob() {
        const auto path = dir(QStringLiteral("retained-job.png"));
        QImage pixels(800, 600, QImage::Format_RGB32);
        pixels.fill(Qt::blue);
        QVERIFY(pixels.save(path));
        const auto format = QImageReader(path).imageFormat();
        ix::PreviewService service;
        QSignalSpy ready(&service, &ix::PreviewService::ready);
        QSemaphore started, resume;
        auto owner = QtConcurrent::run([&] {
            return ix::ImageLoadCache::decodePreviewPixels(path, pixels.size(), format, "png", [&] {
                started.release();
                resume.acquire();
                return ix::ImageLoadCache::PreviewPixels{pixels};
            });
        });
        const auto finish = qScopeGuard([&] { resume.release(); owner.waitForFinished(); });
        QVERIFY(started.tryAcquire(1, 5000));
        service.setVisiblePaths({path}, {40, 40}, 1);
        QTRY_COMPARE(ix::ImageLoadCache::decodeActivity().waiting, 1);
        auto *watcher = service.findChild<QFutureWatcherBase *>();
        QVERIFY(watcher);
        service.setVisiblePaths({path}, {40, 40}, 2);
        resume.release();
        watcher->waitForFinished();
        // Deliver only the original watcher's completion, before a replacement could run.
        QCoreApplication::sendPostedEvents(watcher);
        QCOMPARE(ready.count(), 1);
        QCOMPARE(ready.first().at(2).toInt(), 2);
        QCOMPARE(ready.first().at(1).value<QImage>().pixelColor(0, 0), QColor(Qt::blue));
    }
    void retainedPreviewRechecksACompletedResult() {
        const auto path = dir(QStringLiteral("retained-revision.png"));
        QImage pixels(80, 60, QImage::Format_RGB32);
        pixels.fill(Qt::red);
        QVERIFY(pixels.save(path));
        ix::PreviewService service;
        QSignalSpy ready(&service, &ix::PreviewService::ready);
        service.setVisiblePaths({path}, {40, 40}, 1);
        auto *watcher = service.findChild<QFutureWatcherBase *>();
        QVERIFY(watcher);
        watcher->waitForFinished(); // Queued GUI delivery still belongs to the old revision.
        pixels.fill(Qt::green);
        QVERIFY(pixels.save(path));
        service.setVisiblePaths({path}, {40, 40}, 2);
        QTRY_COMPARE(ready.count(), 1);
        QCOMPARE(ready.first().at(2).toInt(), 2);
        QCOMPARE(ready.first().at(1).value<QImage>().pixelColor(0, 0), QColor(Qt::green));
    }
    void rawPreviewFormatsNeverFallBackToFullDecode() {
        const auto extensions = QByteArray("3fr arw bay bmq cap cine cr2 cr3 crw cs1 dc2 dcr dng drf eip erf fff ia "
            "iiq k25 kc2 kdc mdc mef mos mrw nef nrw obm orf pef ptx pxn qtk raf raw rdc rw2 rwl rwz sr2 srf srw sti x3f").split(' ');
        auto restore = qScopeGuard([] { ix::ImageLoadCache::configure(192, 16, true); });
        for (const auto &extension : extensions) {
            const auto path = dir(QStringLiteral("preview-format.") + QString::fromLatin1(extension.toUpper()));
            QVERIFY(ix::isRawImage(path));
            // A PNG disguised as RAW catches accidental QImageReader fallback.
            QVERIFY(pattern().save(path, "PNG"));
            for (bool enabled : {false, true}) {
                ix::ImageLoadCache::configure(192, 16, enabled);
                QVERIFY2(ix::loadPreview(path).isNull(), qPrintable(path));
            }
        }
        QVERIFY(!ix::isRawFormat("png"));
        QVERIFY(!ix::isRawFormat("jpeg"));
    }
    void prefetchesTheNeighbourInNavigationDirection() {
        const auto folder = dir(QStringLiteral("prefetch"));
        QVERIFY(QDir().mkpath(folder));
        const auto first = QDir(folder).filePath(QStringLiteral("a.png"));
        const auto second = QDir(folder).filePath(QStringLiteral("b.png"));
        QImage image(240, 180, QImage::Format_RGB32);
        image.fill(Qt::blue);
        QVERIFY(image.save(first));
        image.fill(Qt::green);
        QVERIFY(image.save(second));
        ix::MainWindow window;
        window.openPath(first);
        QTRY_COMPARE_WITH_TIMEOUT(window.document().path, first, 30000);
        // Speculation only fills the bounded cache; it never replaces the view.
        QTRY_VERIFY_WITH_TIMEOUT(ix::ImageLoadCache::hasDocument(second), 20000);
        QCOMPARE(window.document().path, first);
        window.dispatch(QStringLiteral("next"));
        QTRY_COMPARE_WITH_TIMEOUT(window.document().path, second, 30000);
        QCOMPARE(window.document().pixels.pixelColor(0, 0), QColor(Qt::green));
    }
    void prefetchContainsDecoderExceptions() {
        class ThrowingCodec final : public ix::ImageCodec {
          public:
            bool accepts(const QString &) const override { return true; }
            ix::ImageResult read(const QString &, int) const override { throw std::runtime_error("decode fixture"); }
            QList<ix::FormatCapability> capabilities() const override { return {}; }
        };
        const auto path = dir(QStringLiteral("prefetch-throw.png"));
        QImage image(64, 64, QImage::Format_RGB32); image.fill(Qt::red); QVERIFY(image.save(path));
        ix::ImageLoadCache::clear(); ix::ImageLoadCache::configure(32, 0);
        const auto restore = qScopeGuard([] { ix::ImageLoadCache::clear(); ix::ImageLoadCache::configure(192, 16); });
        ix::CodecRegistry registry; registry.add(std::make_shared<ThrowingCodec>());
        const ix::ImageLoadRequest request{path, 0, true, true, false};
        auto work = QtConcurrent::run([&] { return ix::prefetchImage(registry, request); });
        QVERIFY(!work.result()); QVERIFY(!ix::ImageLoadCache::hasDocument(path));
        QVERIFY(ix::ImageLoadCache::read(ix::CodecRegistry(), path).ok());
    }
    void prefetchRejectsUncacheableTargetsBeforeReading() {
        class CountingCodec final : public ix::ImageCodec {
          public:
            mutable int reads = 0;
            bool accepts(const QString &) const override { return true; }
            ix::ImageResult read(const QString &, int) const override { ++reads; return {}; }
            QList<ix::FormatCapability> capabilities() const override { return {}; }
        };
        const auto path = dir(QStringLiteral("prefetch-oversized.png"));
        QImage image(5200, 5200, QImage::Format_RGB32); image.fill(Qt::blue); QVERIFY(image.save(path)); image = {};
        ix::ImageLoadCache::clear(); ix::ImageLoadCache::configure(192, 0);
        const auto restore = qScopeGuard([] { ix::ImageLoadCache::clear(); ix::ImageLoadCache::configure(192, 16); });
        auto codec = std::make_shared<CountingCodec>(); ix::CodecRegistry registry; registry.add(codec);
        QVERIFY(!ix::prefetchImage(registry, {path})); QCOMPARE(codec->reads, 0);
        const auto small = dir(QStringLiteral("prefetch-no-space.png"));
        image = QImage(1536, 1536, QImage::Format_RGB32); image.fill(Qt::green); QVERIFY(image.save(small)); image = {};
        ix::ImageLoadCache::configure(8, 0);
        QVERIFY(!ix::prefetchImage(registry, {small})); QCOMPARE(codec->reads, 0);
        ix::ImageLoadCache::configure(0, 0);
        QVERIFY(!ix::prefetchImage(registry, {small})); QCOMPARE(codec->reads, 0);
        ix::ImageLoadCache::configure(192, 0); std::atomic_bool cancel = true;
        QVERIFY(!ix::prefetchImage(registry, {small}, &cancel)); QCOMPARE(codec->reads, 0);
    }
    void prewarmsTheCommandLineImage() {
        // A previous test may have configured a smaller budget for its own
        // eviction scenario; a cached original needs a real one.
        ix::ImageLoadCache::configure(128, 16, true);
        const auto folder = dir(QStringLiteral("prewarm"));
        QVERIFY(QDir().mkpath(folder));
        const auto path = QDir(folder).filePath(QStringLiteral("warm.png"));
        QImage image(320, 240, QImage::Format_RGB32);
        image.fill(Qt::red);
        QVERIFY(image.save(path));
        ix::ImageLoadCache::clear();
        QVERIFY(!ix::ImageLoadCache::hasDocument(path));
        // finishPrewarm() is the exit path: it cancels and joins, so the decode
        // itself has to be observed while it runs in the background.
        const auto join = qScopeGuard([] { ix::finishPrewarm(); });
        ix::prewarmImage(path);
        QTRY_VERIFY_WITH_TIMEOUT(ix::ImageLoadCache::hasDocument(path), 15000);
        // The open that follows installs the decoded original instead of
        // reading and decoding the file a second time.
        QCOMPARE(ix::ImageLoadCache::read(ix::CodecRegistry(), path).document.pixels.pixelColor(0, 0),
                 QColor(Qt::red));
    }
    void directStartupPrewarmOnlyCachesPlainJpegs() {
        ix::ImageLoadCache::configure(128, 16, true);
        ix::ImageLoadCache::clear();
        const auto path = dir(QStringLiteral("startup.jpg"));
        QImage image(320, 240, QImage::Format_RGB32);
        image.fill(Qt::red);
        QVERIFY(image.save(path));
        QVERIFY(!ix::TurboJpegCodec::canPrewarm(path, 1024));
        QVERIFY(ix::TurboJpegCodec::canPrewarm(path, 320 * 240 * 4));
        ix::prewarmImage(path, true);
        const auto join = qScopeGuard([] { ix::finishPrewarm(); });
        QTRY_VERIFY_WITH_TIMEOUT(ix::ImageLoadCache::hasDocument(path), 15000);
        ix::finishPrewarm();
        image.setText(QStringLiteral("Author"), QStringLiteral("Retain with the Qt decoder"));
        QVERIFY(image.save(path));
        QVERIFY(!ix::TurboJpegCodec::canPrewarm(path, 320 * 240 * 4));
        ix::ImageLoadCache::clear();
        ix::prewarmImage(path, true);
        ix::finishPrewarm();
        QVERIFY(!ix::ImageLoadCache::hasDocument(path));
        const auto document = ix::ImageLoadCache::read(ix::CodecRegistry(), path).document;
        QCOMPARE(document.pixels.text(QStringLiteral("Author")), QStringLiteral("Retain with the Qt decoder"));
    }
    void joinsAConcurrentDecodeOfTheSameFile() {
        ix::ImageLoadCache::configure(128, 16, true);
        const auto folder = dir(QStringLiteral("read-join"));
        QVERIFY(QDir().mkpath(folder));
        const auto path = QDir(folder).filePath(QStringLiteral("large.png"));
        QImage image(4000, 3000, QImage::Format_RGB32);
        image.fill(Qt::darkCyan);
        QVERIFY(image.save(path));
        ix::CodecRegistry registry;
        ix::ImageLoadCache::clear();
        std::atomic_bool entered{false};
        auto background = QtConcurrent::run([&] {
            entered = true;
            return ix::ImageLoadCache::read(registry, path).document.pixels.cacheKey();
        });
        QTRY_VERIFY_WITH_TIMEOUT(entered.load(), 5000);
        QTest::qWait(20); // let the worker enter the decode
        const auto foreground = ix::ImageLoadCache::read(registry, path).document.pixels.cacheKey();
        const auto shared = background.result();
        QVERIFY(foreground != 0);
        // Both readers hold the same decoded buffer: the second read joined the
        // running decode instead of decoding the same bytes a second time.
        QCOMPARE(shared, foreground);
    }
    void aJoinedReadStillPublishesTheStagePreview() {
        ix::ImageLoadCache::configure(128, 16, true);
        const auto folder = dir(QStringLiteral("read-join-preview"));
        QVERIFY(QDir().mkpath(folder));
        const auto path = QDir(folder).filePath(QStringLiteral("paused.bmp"));
        QImage seed(16, 16, QImage::Format_RGB32);
        seed.fill(Qt::blue);
        QVERIFY(seed.save(path, "BMP")); // the registry only reads existing files
        class PausedCodec final : public ix::ImageCodec {
          public:
            mutable QSemaphore started, resume;
            mutable std::atomic_int reads{0};
            bool accepts(const QString &) const override { return true; }
            QList<ix::FormatCapability> capabilities() const override { return {}; }
            ix::ImageResult read(const QString &file, int) const override {
                ++reads;
                ix::ImageDocument document;
                document.path = file;
                document.format = "bmp";
                document.pixels = QImage(16, 16, QImage::Format_RGB32);
                document.pixels.fill(Qt::red);
                started.release();
                resume.acquire();
                return {document, {}};
            }
        };
        auto codec = std::make_shared<PausedCodec>();
        ix::CodecRegistry registry;
        registry.add(codec);
        ix::ImageLoadCache::clear();
        auto owner = QtConcurrent::run([registry, path] { return ix::ImageLoadCache::read(registry, path); });
        std::atomic_bool resumed{false};
        const auto resume = [&] {
            if (!resumed.exchange(true))
                codec->resume.release();
        };
        const auto release = qScopeGuard([&] {
            resume();
            owner.waitForFinished();
        });
        QVERIFY(codec->started.tryAcquire(1, 5000));
        std::atomic_int previews{0};
        auto joined = QtConcurrent::run([&] {
            return ix::ImageLoadCache::read(registry, path, 0, [&] { ++previews; });
        });
        // The preview a RAW-style loader publishes is shown while the owning
        // decode still runs; joining must not skip it.
        QTRY_COMPARE_WITH_TIMEOUT(previews.load(), 1, 5000);
        resume();
        joined.waitForFinished();
        QVERIFY(joined.isFinished());
        QCOMPARE(codec->reads.load(), 1); // the joined read never decoded again
        QCOMPARE(joined.result().document.pixels.pixelColor(0, 0), QColor(Qt::red));
    }
    void optionalWidgetsAndNeighborNavigation() {
        QSettings().setValue(QStringLiteral("view/previewStrip"), false);
        QSettings().setValue(QStringLiteral("view/actionSearch"), false);
        ix::MainWindow window;
        window.show();
        QVERIFY(!window.findChild<ix::PreviewStrip *>());
        QVERIFY(!window.findChild<ix::ActionSearch *>());
        auto *toggle = window.findChild<QAction *>(QStringLiteral("previewStripToggle"));
        QVERIFY(toggle);
        toggle->trigger();
        auto *strip = window.findChild<ix::PreviewStrip *>();
        QVERIFY(strip);
        QVERIFY(!strip->isHidden());
        QStringList files;
        auto folder = dir(QStringLiteral("neighbors"));
        QDir().mkpath(folder);
        for (int i = 0; i < 13; ++i) {
            auto path = folder + QStringLiteral("/image%1.png").arg(i);
            QVERIFY(pattern().save(path));
            files.append(path);
        }
        QSettings().setValue(QStringLiteral("preview/previous"), 5);
        QSettings().setValue(QStringLiteral("preview/next"), 5);
        strip->applySettings();
        QVERIFY(strip->findChildren<QSpinBox *>().isEmpty());
        strip->setFiles(files, 6);
        QCOMPARE(strip->findChildren<QToolButton *>(QStringLiteral("neighborPreview")).size(), 10);
        QSignalSpy open(strip, &ix::PreviewStrip::openRequested);
        strip->findChild<QToolButton *>(QStringLiteral("neighborPreview"))->click();
        QCOMPARE(open.count(), 1);
        QCOMPARE(open[0][0].toString(), files[1]);
        QTRY_COMPARE(window.document().path, files[1]);
        toggle->trigger();
        QVERIFY(strip->isHidden());
        auto *searchToggle = window.findChild<QAction *>(QStringLiteral("actionSearchToggle"));
        searchToggle->trigger();
        auto *search = window.findChild<ix::ActionSearch *>();
        auto *toolbar = window.findChild<QToolBar *>(QStringLiteral("mainToolbar"));
        auto *spacer = window.findChild<QWidget *>(QStringLiteral("actionSearchSpacer"));
        QVERIFY(search);
        const auto *model = search->completer()->model();
        for (const auto &name : {QStringLiteral("languageSettings"), QStringLiteral("performanceSettings")}) {
            auto *action = window.findChild<QAction *>(name);
            QVERIFY(action);
            int matches = 0;
            for (int row = 0; row < model->rowCount(); ++row)
                if (model->index(row, 0).data(Qt::UserRole).value<QObject *>() == action) ++matches;
            QCOMPARE(matches, 1);
        }
        QVERIFY(toolbar);
        QVERIFY(spacer);
        for (int width : {980, 1280}) {
            window.resize(width, 662);
            QTRY_VERIFY(search->isVisible());
            QTRY_VERIFY(search->geometry().right() >= toolbar->width() - 12);
            QVERIFY(search->width() >= search->minimumWidth());
            QVERIFY(spacer->geometry().right() < search->geometry().left());
        }
        searchToggle->trigger();
        QTRY_VERIFY(search->isHidden());
        QVERIFY(spacer->isHidden());
        window.openPath(files[6]);
        QTRY_COMPARE(window.document().path, files[6]);
        QTest::qWait(120);
        toggle->trigger();
        searchToggle->trigger();
        QTest::qWait(150);
        QVERIFY(window.grab().save(QStringLiteral(IX_TEST_OUTPUT "/optional-widgets.png")));
        const auto originalPalette = window.palette();
        QPalette dark = originalPalette;
        dark.setColor(QPalette::Window, QColor(QStringLiteral("#191919")));
        dark.setColor(QPalette::WindowText, QColor(QStringLiteral("#d4d4d4")));
        dark.setColor(QPalette::Base, QColor(QStringLiteral("#222222")));
        dark.setColor(QPalette::Text, QColor(QStringLiteral("#e0e0e0")));
        dark.setColor(QPalette::Button, QColor(QStringLiteral("#191919")));
        dark.setColor(QPalette::ButtonText, QColor(QStringLiteral("#d4d4d4")));
        dark.setColor(QPalette::Disabled, QPalette::WindowText, QColor(QStringLiteral("#737373")));
        dark.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(QStringLiteral("#737373")));
        window.setPalette(dark);
        QCoreApplication::processEvents();
        const auto darkToolbar = toolbar->grab();
        QCOMPARE(darkToolbar.toImage().pixelColor(1, 1), dark.color(QPalette::Window));
        QCOMPARE(search->grab().toImage().pixelColor(search->width() - 20, search->height() - 8),
                 dark.color(QPalette::Base));
        QVERIFY(darkToolbar.save(QStringLiteral(IX_TEST_OUTPUT "/toolbar-dark.png")));
        window.setPalette(originalPalette);
        QCoreApplication::processEvents();
        QVERIFY(toolbar->grab().save(QStringLiteral(IX_TEST_OUTPUT "/toolbar-light.png")));
        toggle->trigger();
        searchToggle->trigger();
        window.close();
    }

    void centeredNeighborGroupAndSettingsCounts() {
        QSettings settings;
        auto before = settings.value(QStringLiteral("preview/previous"), 2),
             after = settings.value(QStringLiteral("preview/next"), 2);
        auto restore = qScopeGuard([before, after] {
            QSettings().setValue(QStringLiteral("preview/previous"), before);
            QSettings().setValue(QStringLiteral("preview/next"), after);
        });
        settings.setValue(QStringLiteral("preview/previous"), 2);
        settings.setValue(QStringLiteral("preview/next"), 2);
        QStringList files;
        for (int i = 0; i < 7; ++i)
            files.append(dir(QStringLiteral("center%1.png").arg(i)));
        ix::PreviewStrip strip;
        strip.resize(1000, 104);
        strip.show();
        strip.applySettings();
        strip.setFiles(files, 3);
        QCoreApplication::processEvents();
        auto bounds = [&] {
            QRect result;
            for (auto *button : strip.findChildren<QToolButton *>(QStringLiteral("neighborPreview")))
                result = result.united(QRect(button->mapTo(&strip, QPoint(0, 0)), button->size()));
            auto *marker = strip.findChild<QLabel *>(QStringLiteral("currentNeighborMarker"));
            if (marker)
                result = result.united(QRect(marker->mapTo(&strip, QPoint(0, 0)), marker->size()));
            return result;
        };
        QCOMPARE(strip.findChildren<QToolButton *>(QStringLiteral("neighborPreview")).size(), 4);
        QVERIFY(qAbs(bounds().center().x() - strip.rect().center().x()) <= 2);
        settings.setValue(QStringLiteral("preview/previous"), 1);
        settings.setValue(QStringLiteral("preview/next"), 3);
        strip.applySettings();
        QCoreApplication::processEvents();
        QCOMPARE(strip.findChildren<QToolButton *>(QStringLiteral("neighborPreview")).size(), 4);
        QVERIFY(qAbs(bounds().center().x() - strip.rect().center().x()) <= 2);
        strip.resize(240, 104);
        QCoreApplication::processEvents();
        auto *scroll = strip.findChild<QScrollArea *>(QStringLiteral("neighborScroll"));
        QVERIFY(scroll->horizontalScrollBar()->maximum() > 0);
        strip.resize(1000, 104);
        strip.setFiles(files, 0);
        QCoreApplication::processEvents();
        QVERIFY(qAbs(bounds().center().x() - strip.rect().center().x()) <= 2);
    }
    void settingsRoundTripAndCancel() {
        QSettings settings;
        QVariantMap saved;
        for (const auto &key : settings.allKeys())
            saved.insert(key, settings.value(key));
        auto restore = qScopeGuard([saved] {
            QSettings s;
            s.clear();
            for (auto it = saved.begin(); it != saved.end(); ++it)
                s.setValue(it.key(), it.value());
        });
        settings.setValue(QStringLiteral("preview/previous"), 2);
        settings.setValue(QStringLiteral("view/previewStrip"), false);
        settings.remove(QStringLiteral("navigation/askToSave"));
        settings.setValue(QStringLiteral("preview/background"), QStringLiteral("theme"));
        {
            const QString screen = QStringLiteral("offline-monitor");
            const QStringList ratios{QStringLiteral("10:8")};
            settings.setValue(QStringLiteral("fullscreen/screen"), screen);
            settings.setValue(QStringLiteral("crop/customRatios"), ratios);
            ix::SettingsDialog dialog;
            dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
            QCOMPARE(settings.value(QStringLiteral("fullscreen/screen")).toString(), screen);
            QCOMPARE(settings.value(QStringLiteral("crop/customRatios")).toStringList(), ratios);
            settings.remove(QStringLiteral("navigation/askToSave"));
        }
        {
            ix::SettingsDialog dialog;
            auto *ask = dialog.findChild<QCheckBox *>(QStringLiteral("navigation/askToSave"));
            QVERIFY(ask);
            QVERIFY(!ask->isChecked());
            ask->setChecked(true);
            dialog.findChild<QComboBox *>(QStringLiteral("preview/background"))->setCurrentIndex(2);
            dialog.findChild<QSpinBox *>(QStringLiteral("preview/previous"))->setValue(4);
            dialog.findChild<QCheckBox *>(QStringLiteral("view/previewStrip"))->setChecked(true);
            dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Cancel)->click();
            QCOMPARE(settings.value(QStringLiteral("preview/previous")).toInt(), 2);
            QVERIFY(!settings.value(QStringLiteral("view/previewStrip")).toBool());
            QVERIFY(!settings.contains(QStringLiteral("navigation/askToSave")));
            QCOMPARE(settings.value(QStringLiteral("preview/background")).toString(), QStringLiteral("theme"));
        }
        {
            ix::SettingsDialog dialog;
            dialog.show();
            auto *tabs = dialog.findChild<QStackedWidget *>(QStringLiteral("settingsPages"));
            auto *categories = dialog.findChild<QListWidget *>(QStringLiteral("settingsCategories"));
            QCOMPARE(tabs->count(), 12);
            dialog.findChild<QComboBox *>(QStringLiteral("preview/background"))->setCurrentIndex(1);
            dialog.findChild<QCheckBox *>(QStringLiteral("view/previewStrip"))->setChecked(true);
            dialog.findChild<QCheckBox *>(QStringLiteral("navigation/askToSave"))->setChecked(true);
            dialog.findChild<QSpinBox *>(QStringLiteral("preview/previous"))->setValue(4);
            dialog.findChild<QSpinBox *>(QStringLiteral("preview/next"))->setValue(1);
            dialog.findChild<QCheckBox *>(QStringLiteral("view/actionSearch"))->setChecked(true);
            dialog.findChild<QCheckBox *>(QStringLiteral("toolbar/labels"))->setChecked(true);
            dialog.findChild<QComboBox *>(QStringLiteral("toolbar/iconSize"))->setCurrentIndex(3);
            dialog.findChild<QSpinBox *>(QStringLiteral("batch/parallelism"))->setValue(3);
            dialog.findChild<QSpinBox *>(QStringLiteral("performance/imageCacheMiB"))->setValue(64);
            dialog.findChild<QCheckBox *>(QStringLiteral("performance/rawPreview"))->setChecked(false);
            for (int i = 0; i < tabs->count(); ++i) {
                categories->setCurrentRow(i);
                QCoreApplication::processEvents();
                QVERIFY(dialog.grab().save(QStringLiteral(IX_TEST_OUTPUT "/settings-%1.png").arg(i)));
            }
            dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
        }
        QCOMPARE(settings.value(QStringLiteral("preview/previous")).toInt(), 4);
        QCOMPARE(settings.value(QStringLiteral("preview/next")).toInt(), 1);
        QVERIFY(settings.value(QStringLiteral("view/previewStrip")).toBool());
        QCOMPARE(settings.value(QStringLiteral("toolbar/iconSize")).toInt(), 32);
        QCOMPARE(settings.value(QStringLiteral("batch/parallelism")).toInt(), 3);
        QVERIFY(!settings.value(QStringLiteral("performance/rawPreview")).toBool());
        QVERIFY(settings.value(QStringLiteral("navigation/askToSave")).toBool());
        QCOMPARE(settings.value(QStringLiteral("preview/background")).toString(), QStringLiteral("image"));
        ix::SettingsDialog reopened;
        QCOMPARE(reopened.findChild<QSpinBox *>(QStringLiteral("preview/previous"))->value(), 4);
        QCOMPARE(reopened.findChild<QSpinBox *>(QStringLiteral("performance/imageCacheMiB"))->value(), 64);
        QVERIFY(reopened.findChild<QCheckBox *>(QStringLiteral("navigation/askToSave"))->isChecked());
    }
    void afterDeletePreferenceIsStoredAndReloaded() {
        QSettings settings;
        const auto stored = settings.value(QStringLiteral("navigation/afterDelete"));
        auto restore = qScopeGuard([stored] {
            QSettings s;
            if (stored.isValid())
                s.setValue(QStringLiteral("navigation/afterDelete"), stored);
            else
                s.remove(QStringLiteral("navigation/afterDelete"));
        });
        // Insurance against a confirmation box the dialog may raise in other
        // profiles; without an event loop this test would otherwise block.
        QTimer dismiss;
        QObject::connect(&dismiss, &QTimer::timeout, qApp, [] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
                box->accept();
        });
        dismiss.start(20);
        // Absent means the black state, so an untouched profile stays empty after a
        // deletion; verify the combo reports that and stores the opt-out.
        settings.remove(QStringLiteral("navigation/afterDelete"));
        settings.sync();
        {
            ix::SettingsDialog dialog;
            auto *combo = dialog.findChild<QComboBox *>(QStringLiteral("navigation/afterDelete"));
            QVERIFY(combo);
            QCOMPARE(combo->currentData().toInt(), 1);
            combo->setCurrentIndex(combo->findData(0));
            dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
            QCOMPARE(dialog.result(), int(QDialog::Accepted));
        }
        settings.sync();
        QCOMPARE(settings.value(QStringLiteral("navigation/afterDelete")).toInt(), 0);
        {
            // Reopening shows the stored choice rather than the default.
            ix::SettingsDialog dialog;
            QCOMPARE(dialog.findChild<QComboBox *>(QStringLiteral("navigation/afterDelete"))
                         ->currentData().toInt(), 0);
        }
        // Out-of-range values cannot flip the default: they clamp to staying empty.
        settings.setValue(QStringLiteral("navigation/afterDelete"), 99);
        settings.sync();
        {
            ix::SettingsDialog dialog;
            QCOMPARE(dialog.findChild<QComboBox *>(QStringLiteral("navigation/afterDelete"))
                         ->currentData().toInt(), 1);
        }
        settings.setValue(QStringLiteral("navigation/afterDelete"), -7);
        settings.sync();
        {
            ix::SettingsDialog dialog;
            QCOMPARE(dialog.findChild<QComboBox *>(QStringLiteral("navigation/afterDelete"))
                         ->currentData().toInt(), 1);
        }
        QCOMPARE(int(ix::afterDeleteMode(0)), int(ix::AfterDelete::OpenNext));
        QCOMPARE(int(ix::afterDeleteMode(1)), int(ix::AfterDelete::StayEmpty));
        QCOMPARE(int(ix::afterDeleteMode(99)), int(ix::AfterDelete::StayEmpty));
        QCOMPARE(int(ix::afterDeleteMode(-99)), int(ix::AfterDelete::StayEmpty));
    }
    void controlPreferencesAreStoredAndReloaded() {
        QSettings settings;
        const auto savedDouble = settings.value(QStringLiteral("controls/doubleClick"));
        const auto savedArrows = settings.value(QStringLiteral("controls/arrowKeys"));
        auto restore = qScopeGuard([savedDouble, savedArrows] {
            QSettings s;
            if (savedDouble.isValid())
                s.setValue(QStringLiteral("controls/doubleClick"), savedDouble);
            else
                s.remove(QStringLiteral("controls/doubleClick"));
            if (savedArrows.isValid())
                s.setValue(QStringLiteral("controls/arrowKeys"), savedArrows);
            else
                s.remove(QStringLiteral("controls/arrowKeys"));
            s.sync();
        });
        // Missing keys keep the legacy behaviour: fullscreen toggle and
        // horizontal-only navigation.
        settings.remove(QStringLiteral("controls/doubleClick"));
        settings.remove(QStringLiteral("controls/arrowKeys"));
        settings.sync();
        {
            ix::SettingsDialog dialog;
            auto *doubleClick = dialog.findChild<QComboBox *>(QStringLiteral("controls/doubleClick"));
            auto *arrows = dialog.findChild<QComboBox *>(QStringLiteral("controls/arrowKeys"));
            QVERIFY(doubleClick && arrows);
            QCOMPARE(doubleClick->currentData().toInt(), 0);
            QCOMPARE(arrows->currentData().toInt(), 0);
            QVERIFY(dialog.findChild<QWidget *>(QStringLiteral("controlsSettingsPage")) != nullptr);
            doubleClick->setCurrentIndex(doubleClick->findData(1));
            arrows->setCurrentIndex(arrows->findData(2));
            dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
            QCOMPARE(dialog.result(), int(QDialog::Accepted));
        }
        settings.sync();
        QCOMPARE(settings.value(QStringLiteral("controls/doubleClick")).toInt(), 1);
        QCOMPARE(settings.value(QStringLiteral("controls/arrowKeys")).toInt(), 2);
        {
            // Reopening shows the stored choices rather than the defaults.
            ix::SettingsDialog dialog;
            QCOMPARE(dialog.findChild<QComboBox *>(QStringLiteral("controls/doubleClick"))
                         ->currentData()
                         .toInt(),
                     1);
            QCOMPARE(dialog.findChild<QComboBox *>(QStringLiteral("controls/arrowKeys"))
                         ->currentData()
                         .toInt(),
                     2);
        }
        settings.setValue(QStringLiteral("controls/doubleClick"), 99);
        settings.setValue(QStringLiteral("controls/arrowKeys"), -7);
        settings.sync();
        {
            ix::SettingsDialog dialog;
            QCOMPARE(dialog.findChild<QComboBox *>(QStringLiteral("controls/doubleClick"))
                         ->currentData()
                         .toInt(),
                     0);
            QCOMPARE(dialog.findChild<QComboBox *>(QStringLiteral("controls/arrowKeys"))
                         ->currentData()
                         .toInt(),
                     0);
        }
        QCOMPARE(int(ix::doubleClickMode(0)), int(ix::DoubleClickAction::Fullscreen));
        QCOMPARE(int(ix::doubleClickMode(1)), int(ix::DoubleClickAction::Zoom));
        QVERIFY(ix::arrowNavigatesHorizontally(0));
        QVERIFY(!ix::arrowNavigatesVertically(0));
        QVERIFY(ix::arrowNavigatesHorizontally(2));
        QVERIFY(ix::arrowNavigatesVertically(2));
        QCOMPARE(int(ix::arrowNavigationMode(1)), int(ix::ArrowNavigation::UpDown));
        QCOMPARE(int(ix::arrowNavigationMode(99)), int(ix::ArrowNavigation::LeftRight));
    }
    void controlArrowKeysRespectConfiguration() {
        QSettings arrowSettings;
        const auto savedArrows = arrowSettings.value(QStringLiteral("controls/arrowKeys"));
        auto restoreArrows = qScopeGuard([savedArrows] {
            QSettings s;
            if (savedArrows.isValid())
                s.setValue(QStringLiteral("controls/arrowKeys"), savedArrows);
            else
                s.remove(QStringLiteral("controls/arrowKeys"));
            s.sync();
        });
        const auto navigates = [](int key) {
            ix::ImageView view;
            QImage image(64, 64, QImage::Format_RGB32);
            image.fill(Qt::red);
            view.resize(320, 240);
            view.setImage(image);
            view.show();
            int steps = 0;
            QObject::connect(&view, &ix::ImageView::navigate, &view, [&](int) { ++steps; });
            QKeyEvent event(QEvent::KeyPress, key, Qt::NoModifier, QString());
            const bool handled = view.handleKey(&event);
            return std::make_pair(handled, steps);
        };
        arrowSettings.setValue(QStringLiteral("controls/arrowKeys"), 0);
        arrowSettings.sync();
        {
            const auto [leftHandled, leftSteps] = navigates(Qt::Key_Left);
            QVERIFY(leftHandled);
            QCOMPARE(leftSteps, 1);
        }
        {
            const auto [upHandled, upSteps] = navigates(Qt::Key_Up);
            QVERIFY(!upHandled);
            QCOMPARE(upSteps, 0);
        }
        arrowSettings.setValue(QStringLiteral("controls/arrowKeys"), 1);
        arrowSettings.sync();
        {
            const auto [leftHandled, leftSteps] = navigates(Qt::Key_Left);
            QVERIFY(!leftHandled);
            QCOMPARE(leftSteps, 0);
        }
        {
            const auto [downHandled, downSteps] = navigates(Qt::Key_Down);
            QVERIFY(downHandled);
            QCOMPARE(downSteps, 1);
        }
        arrowSettings.setValue(QStringLiteral("controls/arrowKeys"), 2);
        arrowSettings.sync();
        {
            const auto [rightHandled, rightSteps] = navigates(Qt::Key_Right);
            QVERIFY(rightHandled);
            QCOMPARE(rightSteps, 1);
        }
        {
            const auto [upHandled, upSteps] = navigates(Qt::Key_Up);
            QVERIFY(upHandled);
            QCOMPARE(upSteps, 1);
        }
        // Spin boxes, lists and other focused controls keep their own arrow-key
        // behaviour: a spin box still steps when it has focus, even in a mode
        // where the same key would otherwise navigate images.
        {
            QSpinBox spin;
            spin.setRange(0, 10);
            spin.setValue(5);
            spin.show();
            spin.setFocus();
            QKeyEvent event(QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier, QString());
            QApplication::sendEvent(&spin, &event);
            QCOMPARE(spin.value(), 6);
        }
        // Panning keeps priority while zoomed: even with horizontal-only
        // navigation, Up scrolls instead of navigating or leaking focus.
        arrowSettings.setValue(QStringLiteral("controls/arrowKeys"), 0);
        arrowSettings.sync();
        {
            ix::ImageView view;
            QImage image(64, 64, QImage::Format_RGB32);
            image.fill(Qt::red);
            view.resize(320, 240);
            view.setImage(image);
            view.setZoom(8.0);
            view.show();
            QVERIFY(view.verticalScrollBar()->maximum() > 0);
            view.verticalScrollBar()->setValue(view.verticalScrollBar()->maximum());
            const int before = view.verticalScrollBar()->value();
            QVERIFY(before > 0);
            int steps = 0;
            QObject::connect(&view, &ix::ImageView::navigate, &view, [&](int) { ++steps; });
            QKeyEvent event(QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier, QString());
            QVERIFY(view.handleKey(&event));
            QCOMPARE(steps, 0);
            QVERIFY(view.verticalScrollBar()->value() != before);
        }
    }
    void controlDoubleClickZoomTogglesBack() {
        QSettings zoomSettings;
        const auto savedZoom = zoomSettings.value(QStringLiteral("controls/doubleClick"));
        auto restoreZoom = qScopeGuard([savedZoom] {
            QSettings s;
            if (savedZoom.isValid())
                s.setValue(QStringLiteral("controls/doubleClick"), savedZoom);
            else
                s.remove(QStringLiteral("controls/doubleClick"));
            s.sync();
        });
        zoomSettings.setValue(QStringLiteral("controls/doubleClick"), 1);
        zoomSettings.sync();
        const QString folder = dir(QStringLiteral("controls-zoom"));
        QVERIFY(QDir().mkpath(folder));
        const QString path = folder + QStringLiteral("/zoom-toggle.png");
        QImage source(1600, 1200, QImage::Format_RGB32);
        source.fill(Qt::darkGreen);
        QVERIFY(source.save(path));
        ix::MainWindow window;
        window.show();
        window.openPath(path);
        QTRY_VERIFY(!window.document().empty());
        auto *view = window.findChild<ix::ImageView *>();
        QVERIFY(view);
        const auto beforeFit = view->fit();
        const double beforeZoom = view->zoom();
        // A plain double click on the image toggles zoom mode; a second one
        // restores the previous fit/zoom. Also verify the default still
        // toggles fullscreen instead.
        const auto center = view->viewport()->rect().center();
        QTest::mouseDClick(view->viewport(), Qt::LeftButton, Qt::NoModifier, center);
        QTRY_COMPARE(view->fit(), ix::ImageView::Fit::Original);
        QVERIFY(view->zoom() > beforeZoom);
        QTest::mouseDClick(view->viewport(), Qt::LeftButton, Qt::NoModifier, center);
        QTRY_COMPARE(view->fit(), beforeFit);
        QVERIFY(qAbs(view->zoom() - beforeZoom) < 1e-6);
        zoomSettings.setValue(QStringLiteral("controls/doubleClick"), 0);
        zoomSettings.sync();
        const bool wasFull = window.isFullScreen();
        QTest::mouseDClick(view->viewport(), Qt::LeftButton, Qt::NoModifier, center);
        QTRY_COMPARE(window.isFullScreen(), !wasFull);
        if (window.isFullScreen())
            window.dispatch(QStringLiteral("fullscreen"));
        QTRY_VERIFY(!window.isFullScreen());
        // Zoom mode also applies in fullscreen without triggering click
        // navigation: enter fullscreen, double-click to zoom in, then back.
        zoomSettings.setValue(QStringLiteral("controls/doubleClick"), 1);
        zoomSettings.sync();
        window.dispatch(QStringLiteral("fullscreen"));
        QTRY_VERIFY(window.isFullScreen());
        QTest::mouseDClick(view->viewport(), Qt::LeftButton, Qt::NoModifier, center);
        QTRY_COMPARE(view->fit(), ix::ImageView::Fit::Original);
        QVERIFY(view->zoom() > beforeZoom);
        QTest::mouseDClick(view->viewport(), Qt::LeftButton, Qt::NoModifier, center);
        QTRY_COMPARE(view->fit(), beforeFit);
        window.dispatch(QStringLiteral("fullscreen"));
        QTRY_VERIFY(!window.isFullScreen());
        window.close();
    }
    void settingsApplyImmediatelyToMainWindow() {
        QSettings settings;
        QVariantMap saved;
        for (const auto &key : settings.allKeys())
            saved.insert(key, settings.value(key));
        auto restore = qScopeGuard([saved] {
            QSettings s;
            s.clear();
            for (auto it = saved.begin(); it != saved.end(); ++it)
                s.setValue(it.key(), it.value());
            ix::ImageLoadCache::configure(192, 16, true);
        });
        settings.setValue(QStringLiteral("view/previewStrip"), false);
        settings.setValue(QStringLiteral("view/actionSearch"), false);
        settings.remove(QStringLiteral("window/geometry"));
        ix::MainWindow window;
        window.show();
        bool edited = false;
        QTimer::singleShot(50, qApp, [&] {
            auto *dialog = qobject_cast<ix::SettingsDialog *>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            edited = true;
            dialog->findChild<QCheckBox *>(QStringLiteral("view/previewStrip"))->setChecked(true);
            dialog->findChild<QCheckBox *>(QStringLiteral("view/actionSearch"))->setChecked(true);
            dialog->findChild<QSpinBox *>(QStringLiteral("preview/previous"))->setValue(1);
            dialog->findChild<QSpinBox *>(QStringLiteral("preview/next"))->setValue(3);
            dialog->findChild<QCheckBox *>(QStringLiteral("toolbar/labels"))->setChecked(true);
            dialog->findChild<QCheckBox *>(QStringLiteral("window/rememberGeometry"))->setChecked(false);
            dialog->findChild<QComboBox *>(QStringLiteral("toolbar/iconSize"))->setCurrentIndex(2);
            dialog->findChild<QComboBox *>(QStringLiteral("view/fit"))->setCurrentIndex(3);
            dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
        });
        window.dispatch(QStringLiteral("settings"));
        QVERIFY(edited);
        auto *strip = window.findChild<ix::PreviewStrip *>();
        QVERIFY(strip && !strip->isHidden());
        QVERIFY(window.findChild<ix::ActionSearch *>());
        QVERIFY(window.findChild<QAction *>(QStringLiteral("previewStripToggle"))->isChecked());
        auto *toolbar = window.findChild<QToolBar *>(QStringLiteral("mainToolbar"));
        QCOMPARE(toolbar->iconSize(), QSize(28, 28));
        QCOMPARE(toolbar->toolButtonStyle(), Qt::ToolButtonTextUnderIcon);
        QCOMPARE(window.findChild<ix::ImageView *>()->fit(), ix::ImageView::Fit::Width);
        window.close();
        QVERIFY(!settings.contains(QStringLiteral("window/geometry")));
    }
    void outlineIconsAndZoomSemantics() {
        QPalette light;
        light.setColor(QPalette::WindowText, QColor(QStringLiteral("#20242b")));
        QPalette dark = light;
        dark.setColor(QPalette::WindowText, QColor(QStringLiteral("#edf2f7")));
        auto names = ix::uiIconNames();
        QVERIFY(names.size() >= 19);
        QImage sheet(760, ((names.size() + 5) / 6) * 132, QImage::Format_ARGB32_Premultiplied);
        sheet.fill(Qt::white);
        QPainter painter(&sheet);
        int i = 0;
        for (const auto &name : names) {
            auto icon = ix::uiIcon(name, light);
            QVERIFY(!icon.isNull());
            auto pix = icon.pixmap({32, 32});
            QVERIFY(!pix.isNull());
            QVERIFY(pix.toImage() != ix::uiIcon(name, dark).pixmap({32, 32}).toImage());
            auto disabled = icon.pixmap({24, 24}, QIcon::Disabled);
            QVERIFY(!disabled.isNull());
            for (const int size : {20, 24, 28, 32})
                for (qreal scale : {1.0, 1.25, 1.5, 2.0}) {
                    auto scaled = icon.pixmap(QSize(size, size), scale);
                    QVERIFY(!scaled.isNull());
                    QCOMPARE(scaled.devicePixelRatio(), scale);
                    QCOMPARE(scaled.size(), QSize(qRound(size * scale), qRound(size * scale)));
                }
            int x = (i % 6) * 126, y = (i / 6) * 132;
            icon.paint(&painter, {x + 20, y + 10, 32, 32});
            painter.fillRect(QRect(x + 64, y + 4, 48, 48), QColor(QStringLiteral("#1d222b")));
            ix::uiIcon(name, dark).paint(&painter, {x + 72, y + 12, 32, 32});
            painter.setPen(Qt::black);
            painter.drawText(QRect(x, y + 58, 126, 60), Qt::AlignHCenter | Qt::TextWordWrap, name);
            ++i;
        }
        painter.end();
        QVERIFY(sheet.save(QStringLiteral(IX_TEST_OUTPUT "/icon-set.png")));
        ix::MainWindow window;
        auto *zoomIn = window.findChild<QAction *>(QStringLiteral("zoomIn")),
             *zoomOut = window.findChild<QAction *>(QStringLiteral("zoomOut"));
        QCOMPARE(zoomIn->property("ixIcon").toString(), QStringLiteral("zoom-in"));
        QCOMPARE(zoomOut->property("ixIcon").toString(), QStringLiteral("zoom-out"));
        QVERIFY(zoomIn->toolTip().contains(QStringLiteral("Vergrößern")));
        QVERIFY(zoomOut->toolTip().contains(QStringLiteral("Verkleinern")));
        QVERIFY(zoomIn->icon().pixmap({24, 24}).toImage() != zoomOut->icon().pixmap({24, 24}).toImage());
        QVERIFY(!window.findChild<QAction *>(QStringLiteral("previousPage"))->isVisible());
        QVERIFY(!window.findChild<QAction *>(QStringLiteral("nextPage"))->isVisible());
    }
    void toolbarStatesStayStableWhileBrowsing() {
        QSettings settings;
        const auto ask = settings.value(QStringLiteral("navigation/askToSave"));
        auto restore = qScopeGuard([ask] { QSettings().setValue(QStringLiteral("navigation/askToSave"), ask); });
        settings.setValue(QStringLiteral("navigation/askToSave"), false);
        const auto first = dir(QStringLiteral("stable-toolbar-1.png"));
        const auto second = dir(QStringLiteral("stable-toolbar-2.png"));
        QVERIFY(pattern(100, 80).save(first));
        const auto next = pattern(120, 90);
        QVERIFY(next.save(second));
        ix::MainWindow window;
        window.show();
        window.openPath(first);
        QTRY_VERIFY(window.document().path == first && !window.isBusy());
        auto *toolbar = window.findChild<QToolBar *>(QStringLiteral("mainToolbar"));
        int transitions = 0;
        for (auto *action : toolbar->actions()) {
            const bool enabled = action->isEnabled();
            connect(action, &QAction::changed, &window, [&, action, enabled] {
                if (action->isEnabled() != enabled)
                    ++transitions;
            });
        }
        for (const auto &path : {second, first, second}) {
            window.openPath(path);
            QVERIFY(window.isBusy());
            // An enabled-looking command cannot mutate the outgoing document.
            window.dispatch(QStringLiteral("negativeAll"));
            auto *sharpen = window.findChild<QAction *>(QStringLiteral("sharpenDisplay"));
            const bool checked = sharpen->isChecked();
            sharpen->trigger();
            QCOMPARE(sharpen->isChecked(), checked);
            QTRY_VERIFY(window.document().path == path && !window.isBusy());
            QVERIFY(!window.document().modified);
        }
        QCOMPARE(transitions, 0);
        QCOMPARE(window.document().pixels, next);
        QVERIFY(!window.findChild<QAction *>(QStringLiteral("undo"))->isEnabled());
        QVERIFY(!window.findChild<QAction *>(QStringLiteral("previousPage"))->isVisible());
    }
    void settingsPreserveUneditedConcurrentValues() {
        const auto key = QStringLiteral("navigation/askToSave");
        QSettings settings;
        const auto old = settings.value(key);
        const auto restore = qScopeGuard([&] {
            if (old.isValid()) settings.setValue(key, old);
            else settings.remove(key);
        });
        settings.setValue(key, false);
        ix::SettingsDialog dialog;
        QSettings().setValue(key, true);
        dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
        QCOMPARE(dialog.result(), int(QDialog::Accepted));
        QVERIFY(settings.value(key).toBool());
        QVERIFY(!dialog.hasChanges());
    }
    void settingsStayResponsiveUnderProfileLock() {
        QSettings settings;
        const auto key = QStringLiteral("navigation/askToSave");
        const auto old = settings.value(key);
        const auto restore = qScopeGuard([&] {
            if (old.isValid()) settings.setValue(key, old);
            else settings.remove(key);
        });
        settings.sync();
        ix::SettingsDialog dialog;
        dialog.show();
        auto *ask = dialog.findChild<QCheckBox *>(key);
        QVERIFY(ask);
        ask->toggle();
        QLockFile lock(settings.fileName() + QStringLiteral(".lock"));
        QVERIFY(lock.tryLock());
        bool released = false;
        QTimer release;
        release.setSingleShot(true);
        connect(&release, &QTimer::timeout, &dialog, [&] {
            lock.unlock();
            released = true;
        });
        release.start(100);
        dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
        QVERIFY(released);
        QCOMPARE(dialog.result(), int(QDialog::Accepted));
        QCOMPARE(settings.value(key).toBool(), ask->isChecked());
    }
    void settingsSearchAndPerformanceProfiles() {
        const auto key = QStringLiteral("performance/imageCacheMiB");
        const auto previous = QSettings().value(key);
        ix::SettingsDialog dialog;
        dialog.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dialog));
        auto *search = dialog.findChild<QLineEdit *>(QStringLiteral("settingsSearch"));
        auto *matches = dialog.findChild<QListWidget *>(QStringLiteral("settingsMatches"));
        auto *pages = dialog.findChild<QStackedWidget *>(QStringLiteral("settingsPages"));
        QVERIFY(search && matches && pages);
        QVERIFY(!dialog.findChild<QProgressBar *>(QStringLiteral("cacheUsage")));
        search->setText(QStringLiteral("not-a-real-setting"));
        QTest::keyClick(search, Qt::Key_Return);
        QVERIFY(dialog.isVisible());
        QTest::keyClick(search, Qt::Key_Escape);
        QVERIFY(search->text().isEmpty() && pages->isVisible());
        search->setText(QStringLiteral("fullscreen/hideCursor"));
        QCOMPARE(matches->count(), 1);
        QTest::keyClick(search, Qt::Key_Return);
        QCOMPARE(pages->currentWidget()->objectName(), QStringLiteral("section/fullscreen"));
        QTRY_COMPARE(dialog.focusWidget(), dialog.findChild<QWidget *>(QStringLiteral("fullscreen/hideCursor")));
        // Check the lazy page both before and after the editor is built.
        for (int attempt = 0; attempt < 2; ++attempt) {
            const auto fieldName = QStringLiteral("crop/customRatios");
            search->setFocus();
            search->setText(fieldName);
            QCOMPARE(matches->count(), 1);
            QTest::keyClick(search, Qt::Key_Return);
            auto *field = dialog.findChild<QWidget *>(fieldName);
            QVERIFY(field);
            QTRY_VERIFY(field->isVisible());
            QTRY_COMPARE(dialog.focusWidget(), field);
        }
        search->setFocus();
        search->setText(IX_TEXT("Speichersparend"));
        QVERIFY(matches->currentItem());
        QTest::keyClick(search, Qt::Key_Return);
        auto *preset = dialog.findChild<QComboBox *>(QStringLiteral("performanceProfile"));
        QVERIFY(preset);
        QTRY_COMPARE(dialog.focusWidget(), static_cast<QWidget *>(preset));
        auto *theme = dialog.findChild<QComboBox *>(QStringLiteral("ui/theme"));
        QVERIFY(theme);
        const auto selection = theme->currentData();
        search->setFocus();
        search->setText(IX_TEXT("Dunkel"));
        QVERIFY(matches->currentItem());
        QTest::keyClick(search, Qt::Key_Return);
        QTRY_COMPARE(dialog.focusWidget(), static_cast<QWidget *>(theme));
        QCOMPARE(theme->currentData(), selection);
        auto *imageCache = dialog.findChild<QSpinBox *>(key);
        QVERIFY(imageCache);
        search->setText(key);
        QCOMPARE(matches->count(), 1);
        QTest::keyClick(search, Qt::Key_Return);
        QVERIFY(imageCache->isVisible());
        auto *profile = dialog.findChild<QComboBox *>(QStringLiteral("performanceProfile"));
        auto *summary = dialog.findChild<QLabel *>(QStringLiteral("cacheSummary"));
        QVERIFY(profile && summary && !summary->text().isEmpty());
        profile->activated(0);
        QCOMPARE(imageCache->value(), 64);
        QCOMPARE(dialog.findChild<QSpinBox *>(QStringLiteral("batch/parallelism"))->value(), 1);
        imageCache->setValue(65);
        QCOMPARE(profile->currentIndex(), -1);
        dialog.reject();
        QCOMPARE(QSettings().value(key), previous);
    }
    void settingsCategoriesRemainVisible() {
        ix::SettingsDialog dialog;
        QVERIFY(!dialog.findChild<QComboBox *>(QStringLiteral("fullscreen/fit")));
        QVERIFY(!dialog.findChild<QTableWidget *>(QStringLiteral("crop/customRatios")));
        dialog.resize(860, 580);
        dialog.show();
        auto *categories = dialog.findChild<QListWidget *>(QStringLiteral("settingsCategories"));
        auto *pages = dialog.findChild<QStackedWidget *>(QStringLiteral("settingsPages"));
        QVERIFY(categories && pages);
        auto *path = dialog.findChild<QLineEdit *>(QStringLiteral("storage/dataRoot"));
        QVERIFY(path && path->isReadOnly());
        QCOMPARE(QDir::fromNativeSeparators(path->text()), ix::AppStorage::dataRoot());
        QCOMPARE(categories->count(), 12);
        QVERIFY(dialog.findChildren<QTabWidget *>().isEmpty());
        QTest::qWait(30);
        QCOMPARE(categories->horizontalScrollBar()->maximum(), 0);
        QCOMPARE(categories->verticalScrollBar()->maximum(), 0);
        for (int i = 0; i < categories->count(); ++i) {
            QVERIFY(categories->viewport()->rect().contains(categories->visualItemRect(categories->item(i))));
            categories->setCurrentRow(i);
            QCOMPARE(pages->currentIndex(), i);
            QVERIFY(pages->currentWidget()->isVisible());
        }
        categories->setCurrentRow(0);
        categories->setFocus();
        QTest::keyClick(categories, Qt::Key_End);
        QCOMPARE(pages->currentIndex(), 11);
        dialog.selectPage(QStringLiteral("cropSettingsPage"));
        QVERIFY(dialog.findChild<QWidget *>(QStringLiteral("cropSettingsPage"))->isVisible());
        QVERIFY(dialog.grab().save(QStringLiteral(IX_TEST_OUTPUT "/settings-sidebar.png")));
    }
    void previewBackgroundModesPreserveThumbnails() {
        QSettings settings;
        const auto savedMode = settings.value(QStringLiteral("preview/background"));
        const auto savedColor = settings.value(QStringLiteral("view/background"));
        auto restore = qScopeGuard([savedMode, savedColor] {
            QSettings().setValue(QStringLiteral("preview/background"), savedMode);
            QSettings().setValue(QStringLiteral("view/background"), savedColor);
        });
        QWidget parent;
        auto colors = parent.palette();
        const QColor inherited(QStringLiteral("#315579"));
        colors.setColor(QPalette::Window, inherited);
        parent.setPalette(colors);
        parent.setAutoFillBackground(true);
        auto *layout = new QVBoxLayout(&parent);
        auto *strip = new ix::PreviewStrip;
        layout->addWidget(strip);
        parent.resize(650, 110);
        parent.show();
        const auto path = dir(QStringLiteral("preview-background.png"));
        QVERIFY(pattern().save(path));
        strip->setFiles({path, dir(QStringLiteral("current.png"))}, 1);
        auto *button = strip->findChild<QToolButton *>(QStringLiteral("neighborPreview"));
        QVERIFY(button);
        QTRY_VERIFY(button->property("previewImageKey").isValid());
        const auto iconKey = button->icon().cacheKey();
        auto *scroll = strip->findChild<QScrollArea *>(QStringLiteral("neighborScroll"));
        for (const auto &background : {QColor(Qt::black), QColor(QStringLiteral("#f2eddf"))}) {
            settings.setValue(QStringLiteral("view/background"), background);
            settings.setValue(QStringLiteral("preview/background"), QStringLiteral("image"));
            strip->applySettings();
            QCOMPARE(strip->grab().toImage().pixelColor(1, 1), background);
            QCOMPARE(scroll->viewport()->grab().toImage().pixelColor(1, 1), background);
            QVERIFY(button->autoRaise());
            QCOMPARE(button->icon().cacheKey(), iconKey);
            QCOMPARE(strip->palette().color(QPalette::Window), background);
        }
        settings.setValue(QStringLiteral("preview/background"), QStringLiteral("transparent"));
        strip->applySettings();
        QVERIFY(!strip->autoFillBackground());
        QVERIFY(!scroll->viewport()->autoFillBackground());
        QVERIFY(!scroll->widget()->autoFillBackground());
        QCOMPARE(strip->grab().toImage().pixelColor(1, 1), inherited);
        QCOMPARE(button->icon().cacheKey(), iconKey);
        settings.setValue(QStringLiteral("preview/background"), QStringLiteral("theme"));
        strip->applySettings();
        QVERIFY(!button->autoRaise());
        QVERIFY(scroll->viewport()->autoFillBackground());
        QCOMPARE(button->icon().cacheKey(), iconKey);
    }
    void portableModeSettingsPreserveCancelAndImport() {
        QSettings settings;
        QVariantMap saved;
        for (const auto &key : settings.allKeys())
            saved.insert(key, settings.value(key));
        const auto previousRoot = qApp->property("ixStorageData");
        auto restore = qScopeGuard([saved, previousRoot] {
            QSettings s;
            s.clear();
            for (auto it = saved.begin(); it != saved.end(); ++it)
                s.setValue(it.key(), it.value());
            qApp->setProperty("ixStorageData", previousRoot);
        });
        const auto source = dir(QStringLiteral("portable-ui-source"));
        const auto home = dir(QStringLiteral("portable-ui-app"));
        QVERIFY(QDir().mkpath(source));
        QFile catalog(source + QStringLiteral("/catalog.json"));
        QVERIFY(catalog.open(QIODevice::WriteOnly));
        catalog.write("invalid json");
        catalog.close();
        qApp->setProperty("ixStorageData", source);
        settings.setValue(QStringLiteral("preview/previous"), 2);
        settings.setValue(QStringLiteral("external/profileNote"), QStringLiteral("import me"));
        const auto originalFile = QSettings().fileName();
        {
            ix::SettingsDialog dialog(nullptr, home);
            dialog.findChild<QCheckBox *>(QStringLiteral("storage/portable"))->setChecked(true);
            dialog.findChild<QSpinBox *>(QStringLiteral("preview/previous"))->setValue(4);
            dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Cancel)->click();
            QCOMPARE(settings.value(QStringLiteral("preview/previous")).toInt(), 2);
            QVERIFY(!ix::AppStorage::portableRequested(home));
        }
        int messages = 0;
        QTimer dismiss;
        connect(&dismiss, &QTimer::timeout, qApp, [&] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                ++messages;
                box->accept();
            }
        });
        dismiss.start(20);
        {
            ix::SettingsDialog dialog(nullptr, home);
            dialog.show();
            dialog.findChild<QCheckBox *>(QStringLiteral("storage/portable"))->setChecked(true);
            dialog.findChild<QSpinBox *>(QStringLiteral("preview/previous"))->setValue(4);
            dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
            QCOMPARE(messages, 1);
            QVERIFY(dialog.isVisible());
            QCOMPARE(settings.value(QStringLiteral("preview/previous")).toInt(), 2);
            QVERIFY(!ix::AppStorage::portableRequested(home));
            dialog.reject();
        }
        QVERIFY(catalog.open(QIODevice::WriteOnly));
        catalog.write("{}");
        catalog.close();
        {
            ix::SettingsDialog dialog(nullptr, home);
            dialog.findChild<QCheckBox *>(QStringLiteral("storage/portable"))->setChecked(true);
            dialog.findChild<QSpinBox *>(QStringLiteral("preview/previous"))->setValue(4);
            dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
            QCOMPARE(dialog.result(), int(QDialog::Accepted));
        }
        QCOMPARE(messages, 2);
        QVERIFY(ix::AppStorage::portableRequested(home));
        QCOMPARE(settings.value(QStringLiteral("preview/previous")).toInt(), 4);
        QCOMPARE(QSettings().fileName(), originalFile);
        QCOMPARE(ix::AppStorage::dataRoot(), source);
        QSettings imported(home + QStringLiteral("/IxView-data/settings/IxView/IxView.ini"), QSettings::IniFormat);
        QCOMPARE(imported.value(QStringLiteral("preview/previous")).toInt(), 4);
        QCOMPARE(imported.value(QStringLiteral("external/profileNote")).toString(), QStringLiteral("import me"));
        {
            ix::SettingsDialog dialog(nullptr, home);
            auto *portable = dialog.findChild<QCheckBox *>(QStringLiteral("storage/portable"));
            QVERIFY(portable->isChecked());
            portable->setChecked(false);
            dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
            QCOMPARE(dialog.result(), int(QDialog::Accepted));
        }
        QCOMPARE(messages, 3);
        QVERIFY(!ix::AppStorage::portableRequested(home));
        QVERIFY(QFileInfo::exists(home + QStringLiteral("/IxView-data/catalog.json")));
        QVERIFY(QFileInfo::exists(source + QStringLiteral("/catalog.json")));
    }
    void fullscreenTransitionsRetainVisibleWindow() {
#ifdef Q_OS_WIN
        if (QGuiApplication::platformName() == QStringLiteral("windows")) {
            // Read actual screen pixels without processing Qt events after the
            // exit. A visible Qt window / successful DwmFlush alone used to
            // pass while the cover had not received even its first paint.
            QWidget solid;
            solid.setAutoFillBackground(true);
            auto palette = solid.palette();
            const QColor green(31, 173, 79);
            palette.setColor(QPalette::Window, green);
            solid.setPalette(palette);
            solid.resize(320, 240);
            solid.showFullScreen();
            QVERIFY(QTest::qWaitForWindowExposed(&solid));
            {
                ix::WindowTransition transition(&solid);
                palette.setColor(QPalette::Window, Qt::blue);
                solid.setPalette(palette);
                solid.showNormal();
            }
            auto *cover = solid.findChild<QObject *>(QStringLiteral("fullscreenTransitionCover"));
            QVERIFY(cover);
            const auto handle = transitionCoverHandle(cover);
            RECT rect{};
            QVERIFY(GetWindowRect(handle, &rect));
            HDC screen = GetDC(nullptr);
            QVERIFY(screen);
            const auto actual = GetPixel(screen, (rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2);
            const auto desktopPixel = GetPixel(screen, 0, 0);
            ReleaseDC(nullptr, screen);
            if (actual == CLR_INVALID && desktopPixel == CLR_INVALID)
                qWarning("Desktop pixel readback unavailable; cover colour not verified in this session.");
            else
                QCOMPARE(actual, RGB(green.red(), green.green(), green.blue()));
            QTRY_VERIFY(!solid.findChild<QObject *>(QStringLiteral("fullscreenTransitionCover")));
            QVERIFY(!IsWindow(handle));
        }
#endif
        class VisibilityProbe : public QObject {
          public:
            int hides = 0;
            bool eventFilter(QObject *, QEvent *event) override {
                if (event->type() == QEvent::Hide)
                    ++hides;
                return false;
            }
        } probe;
        const auto folder = dir(QStringLiteral("fullscreen-transitions"));
        QVERIFY(QDir().mkpath(folder));
        const auto path = folder + QStringLiteral("/b.png");
        QVERIFY(pattern(800, 600).save(path));
        const auto neighbor = folder + QStringLiteral("/a.png");
        QVERIFY(pattern().save(neighbor));
        QVERIFY(pattern().save(folder + QStringLiteral("/c.png")));
        class TransitionWindow : public ix::MainWindow {
          public:
            bool changing = false;
            int nativeResizes = 0, unbatchedResizes = 0;
            bool leaving = false;
            int coveredResizes = 0, uncoveredResizes = 0, unpresentedResizes = 0, misplacedResizes = 0;
#ifdef Q_OS_WIN
            RECT fullscreenRect{};
          protected:
            bool nativeEvent(const QByteArray &type, void *message, qintptr *result) override {
                const auto *event = static_cast<MSG *>(message);
                if (changing && event->message == WM_WINDOWPOSCHANGED) {
                    const auto *position = reinterpret_cast<WINDOWPOS *>(event->lParam);
                    if (!(position->flags & SWP_NOSIZE)) {
                        ++nativeResizes;
                        auto *cover = findChild<QObject *>(QStringLiteral("fullscreenTransitionCover"));
                        const bool shielded = leaving && cover && IsWindowVisible(transitionCoverHandle(cover));
                        if (!(position->flags & SWP_NOREDRAW) && !shielded)
                            ++unbatchedResizes;
                        if (leaving) {
                            if (shielded)
                                ++coveredResizes;
                            else
                                ++uncoveredResizes;
                            if (shielded && !cover->property("compositorPresented").toBool())
                                ++unpresentedResizes;
                            RECT coverRect{};
                            if (shielded && (!GetWindowRect(transitionCoverHandle(cover), &coverRect) ||
                                             !EqualRect(&coverRect, &fullscreenRect)))
                                ++misplacedResizes;
                        }
                    }
                }
                return ix::MainWindow::nativeEvent(type, message, result);
            }
#endif
        } window;
        window.resize(640, 480);
        window.show();
        window.activateWindow();
        window.openPath(path);
        QTRY_VERIFY(window.document().path == path && !window.isBusy());
        auto *view = window.findChild<ix::ImageView *>();
        auto *fullscreen = window.findChild<QAction *>(QStringLiteral("fullscreen"));
        QVERIFY(!fullscreen->autoRepeat());
        QVERIFY(view->viewport()->testAttribute(Qt::WA_OpaquePaintEvent));
        auto *previewToggle = window.findChild<QAction *>(QStringLiteral("previewStripToggle"));
        previewToggle->setChecked(true);
        auto *strip = window.findChild<ix::PreviewStrip *>();
        QVERIFY(strip);
        QTRY_COMPARE(strip->findChildren<QToolButton *>().size(), 2);
        QTRY_VERIFY(strip->findChildren<QToolButton *>().first()->property("previewImageKey").isValid());
        auto *toolbarAction = window.findChild<QToolBar *>()->actions().first();
        const auto iconKey = toolbarAction->icon().cacheKey();
        const auto id = window.winId();
        const auto browsingFitBefore = view->browsingFit();
        window.installEventFilter(&probe);
        for (bool maximized : {false, true}) {
            if (maximized) {
                const auto normalSize = window.size();
                window.showMaximized();
                QTRY_VERIFY(window.size() != normalSize);
            }
            QTRY_COMPARE(window.isMaximized(), maximized);
            for (bool previews : {false, true}) {
                view->setZoom(2);
                previewToggle->setChecked(previews);
                QTRY_COMPARE(strip->isVisible(), previews);
                const auto size = window.size();
                const auto previewButtons = strip->findChildren<QToolButton *>();
                const auto previewIcon = previewButtons.first()->icon().cacheKey();
                window.changing = true;
                fullscreen->trigger();
                window.changing = false;
                QTRY_VERIFY(window.isFullScreen());
                QVERIFY(strip->isHidden());
                QVERIFY(window.isVisible());
                QCOMPARE(window.winId(), id);
                window.changing = true;
                window.leaving = true;
#ifdef Q_OS_WIN
                if (QGuiApplication::platformName() == QStringLiteral("windows"))
                    QVERIFY(GetWindowRect(reinterpret_cast<HWND>(window.winId()), &window.fullscreenRect));
#endif
                fullscreen->trigger();
                window.leaving = false;
                window.changing = false;
                QTRY_VERIFY(!window.isFullScreen());
#ifdef Q_OS_WIN
                if (QGuiApplication::platformName() == QStringLiteral("windows")) {
                    auto *cover = window.findChild<QObject *>(QStringLiteral("fullscreenTransitionCover"));
                    QVERIFY(cover); // Qt's queued paints have not presented yet.
                    QVERIFY(IsWindowVisible(transitionCoverHandle(cover)));
                    QVERIFY(cover->property("compositorPresented").toBool());
                    const auto coverHandle = transitionCoverHandle(cover);
                    const auto flags = GetWindowLongPtrW(coverHandle, GWL_EXSTYLE);
                    QVERIFY(flags & WS_EX_LAYERED);
                    QVERIFY(flags & WS_EX_TRANSPARENT);
                    QVERIFY(flags & WS_EX_NOACTIVATE);
                    QVERIFY(window.findChild<QObject *>(QStringLiteral("pendingFullscreenTransition")));
                }
#endif
                QTRY_VERIFY(!window.findChild<QObject *>(QStringLiteral("fullscreenTransitionCover")));
                QTRY_COMPARE(window.isMaximized(), maximized);
                QTRY_COMPARE(window.size(), size);
                QCOMPARE(strip->isVisible(), previews);
                QCOMPARE(strip->findChildren<QToolButton *>(), previewButtons);
                QCOMPARE(previewButtons.first()->icon().cacheKey(), previewIcon);
                QCOMPARE(toolbarAction->icon().cacheKey(), iconKey);
                QVERIFY(view->viewport()->updatesEnabled());
                QVERIFY(strip->updatesEnabled());
                if (previews)
                    QVERIFY(view->geometry().bottom() < strip->geometry().top());
                QVERIFY(window.isVisible());
                QVERIFY(!window.isMinimized());
                QVERIFY(window.updatesEnabled());
                QCOMPARE(window.winId(), id);
                QCOMPARE(view->fit(), browsingFitBefore);
                QCOMPARE(view->browsingFit(), browsingFitBefore);
                QCOMPARE(view->horizontalScrollBar()->value(), 0);
                QCOMPARE(view->verticalScrollBar()->value(), 0);
            }
        }
#ifdef Q_OS_WIN
        if (QGuiApplication::platformName() == QStringLiteral("windows")) {
            QVERIFY(window.nativeResizes > 0);
            QCOMPARE(window.unbatchedResizes, 0);
            QVERIFY(window.coveredResizes > 0);
            QCOMPARE(window.uncoveredResizes, 0);
            QCOMPARE(window.unpresentedResizes, 0);
            QCOMPARE(window.misplacedResizes, 0);
        }
#endif
        fullscreen->trigger();
        window.openPath(neighbor);
        QTRY_VERIFY(window.document().path == neighbor && !window.isBusy());
        fullscreen->trigger();
        QTRY_VERIFY(!window.isFullScreen());
        QCOMPARE(strip->findChild<QLabel *>(QStringLiteral("currentNeighborMarker"))->toolTip(), neighbor);
        QCOMPARE(probe.hides, 0);
        window.removeEventFilter(&probe);
        // Successive Enter presses must replace pending covers, not stack them
        // or let an old callback reset a newer transition's DWM state.
        for (int i = 0; i < 4; ++i)
            fullscreen->trigger();
        QVERIFY(!window.isFullScreen());
        QVERIFY(window.findChildren<QObject *>(QStringLiteral("fullscreenTransitionCover")).size() <= 1);
        QTRY_VERIFY(!window.findChild<QObject *>(QStringLiteral("fullscreenTransitionCover")));
        QTRY_VERIFY(!window.findChild<QObject *>(QStringLiteral("pendingFullscreenTransition")));
        auto closing = std::make_unique<ix::MainWindow>();
        closing->show();
        closing->openPath(path);
        QTRY_VERIFY(!closing->isBusy() && closing->document().path == path);
        closing->dispatch(QStringLiteral("fullscreen"));
        closing->dispatch(QStringLiteral("fullscreen"));
        QPointer<QObject> pendingCover = closing->findChild<QObject *>(QStringLiteral("fullscreenTransitionCover"));
        closing.reset();
        QVERIFY(pendingCover.isNull());
    }
    void fullscreenInformationOptionsAndMenu() {
        ix::MainWindow window;
        QCOMPARE(window.windowTitle(), QStringLiteral("üxzView"));
        auto *viewMenu = window.menuBar()->findChild<QMenu *>(QStringLiteral("ansicht"));
        auto *display = viewMenu->findChild<QMenu *>(QStringLiteral("anzeige-optionen"));
        auto *action = viewMenu->findChild<QAction *>(QStringLiteral("fullscreenInfoOptions"));
        QVERIFY(display && action);
        QCOMPARE(viewMenu->actions().indexOf(action), viewMenu->actions().indexOf(display->menuAction()) + 1);
        QVERIFY(!ix::fullscreenInfoOptions().enabled);
        auto edit = [&](bool save) {
            QTimer::singleShot(0, [] {
                auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                QCOMPARE(dialog->objectName(), QStringLiteral("fullscreenInfoDialog"));
                dialog->findChild<QCheckBox *>(QStringLiteral("fullscreen/info/enabled"))->setChecked(true);
                auto *corner = dialog->findChild<QComboBox *>(QStringLiteral("fullscreen/info/corner"));
                corner->setCurrentIndex(corner->findData(int(Qt::BottomRightCorner)));
                dialog->findChild<QCheckBox *>(QStringLiteral("fullscreen/info/field/camera"))->setChecked(true);
                dialog->findChild<QCheckBox *>(QStringLiteral("fullscreen/info/field/dpi"))->setChecked(false);
            });
            QTimer::singleShot(20, [&] {
                auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                dialog->findChild<QDialogButtonBox *>()->button(save ? QDialogButtonBox::Ok : QDialogButtonBox::Cancel)->click();
            });
            action->trigger();
        };
        edit(false);
        QVERIFY(!ix::fullscreenInfoOptions().enabled);
        edit(true);
        const auto options = ix::fullscreenInfoOptions();
        QVERIFY(options.enabled);
        QCOMPARE(options.corner, Qt::BottomRightCorner);
        QVERIFY(options.fields.contains(QStringLiteral("camera")));
        QVERIFY(!options.fields.contains(QStringLiteral("dpi")));
        {
            ix::SettingsDialog dialog;
            dialog.selectPage(QStringLiteral("fullscreen/fit"));
            dialog.findChild<QCheckBox *>(QStringLiteral("fullscreen/info/enabled"))->setChecked(false);
            dialog.reject();
            QVERIFY(ix::fullscreenInfoOptions().enabled);
        }
        {
            ix::SettingsDialog dialog;
            dialog.selectPage(QStringLiteral("fullscreen/fit"));
            dialog.findChild<QCheckBox *>(QStringLiteral("fullscreen/info/enabled"))->setChecked(false);
            dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
            QVERIFY(!ix::fullscreenInfoOptions().enabled);
        }
    }
    void fullscreenInformationTracksImagesWithoutChangingPixels() {
        ix::ImageDocument document;
        document.pixels = pattern(640, 480);
        document.path = QStringLiteral("photo.png");
        document.fileBytes = 123456;
        document.format = "png";
        auto metadata = std::make_shared<ix::Metadata>();
        metadata->tags.insert(QStringLiteral("Exif.Image.Model"), QStringLiteral("Test Camera\nModel"));
        metadata->tags.insert(QStringLiteral("Exif.Photo.ISOSpeedRatings"), QStringLiteral("800"));
        document.metadata = metadata;
        ix::FullscreenInfoOptions options;
        options.enabled = true;
        options.fields = {QStringLiteral("filename"), QStringLiteral("resolution"), QStringLiteral("dpi"),
                          QStringLiteral("fileSize"), QStringLiteral("camera"), QStringLiteral("iso"),
                          QStringLiteral("lens"), QStringLiteral("unknown")};
        const auto text = ix::fullscreenInfoText(document, options, 1);
        QVERIFY(text.contains(QStringLiteral("640 × 480 px")));
        QVERIFY(text.contains(QStringLiteral("DPI: 96.0 × 96.0")));
        QVERIFY(text.contains(QStringLiteral("Kamera: Test Camera Model")));
        QVERIFY(text.contains(QStringLiteral("ISO: 800")));
        QVERIFY(!text.contains(QStringLiteral("Objektiv:")));
        QVERIFY(!text.contains(QStringLiteral("unknown")));
        QVERIFY(ix::fullscreenInfoText({}, options, 1).isEmpty());
        const auto path = dir(QStringLiteral("overlay-a.png")), next = dir(QStringLiteral("overlay-b.png"));
        QVERIFY(pattern(640, 480).save(path));
        QVERIFY(pattern(320, 240).save(next));
        QSettings().setValue(QStringLiteral("fullscreen/info/enabled"), true);
        QSettings().setValue(QStringLiteral("fullscreen/info/fields"),
                             QStringList{QStringLiteral("filename"), QStringLiteral("resolution")});
        ix::MainWindow window;
        window.show();
        window.openPath(path);
        QTRY_VERIFY(window.document().path == path && !window.isBusy());
        auto *view = window.findChild<ix::ImageView *>();
        auto *fullscreen = window.findChild<QAction *>(QStringLiteral("fullscreen"));
        QVERIFY(view->informationOverlay().isEmpty());
        const auto pixels = window.document().pixels;
        fullscreen->trigger();
        QTRY_VERIFY(window.isFullScreen());
        QVERIFY(view->informationOverlay().contains(QStringLiteral("overlay-a.png")));
        const auto fullText = view->informationOverlay();
        for (const auto corner : {Qt::TopLeftCorner, Qt::TopRightCorner, Qt::BottomLeftCorner, Qt::BottomRightCorner}) {
            view->setInformationOverlay({}, corner);
            const auto before = view->screenshot();
            view->setInformationOverlay(fullText, corner);
            const auto box = view->informationOverlayRect();
            QVERIFY(view->viewport()->rect().contains(box));
            if (corner == Qt::TopLeftCorner || corner == Qt::BottomLeftCorner)
                QCOMPARE(box.left(), 12);
            else
                QCOMPARE(view->viewport()->width() - box.right() - 1, 12);
            const auto after = view->screenshot();
            QVERIFY(before != after);
            QCOMPARE(window.document().pixels, pixels);
            QVERIFY(!window.document().modified);
        }
        QVERIFY(view->screenshot().save(QStringLiteral(IX_TEST_OUTPUT "/fullscreen-information.png")));
        window.openPath(next);
        QTRY_VERIFY(window.document().path == next && !window.isBusy());
        QVERIFY(view->informationOverlay().contains(QStringLiteral("overlay-b.png")));
        QVERIFY(view->informationOverlay().contains(QStringLiteral("320 × 240 px")));
        fullscreen->trigger();
        QTRY_VERIFY(!window.isFullScreen());
        QVERIFY(view->informationOverlay().isEmpty());
        view->resize(48, 48);
        view->setInformationOverlay(QString(5000, QLatin1Char('W')), Qt::BottomRightCorner);
        QVERIFY(view->informationOverlayRect().isEmpty() || view->viewport()->rect().contains(view->informationOverlayRect()));
    }
    void configurableImageCache() {
        struct CountingCodec : ix::ImageCodec {
            mutable int reads = 0;
            bool accepts(const QString &) const override {
                return true;
            }
            ix::ImageResult read(const QString &path, int) const override {
                ++reads;
                ix::ImageDocument document;
                document.pixels = pattern();
                document.path = path;
                document.format = "png";
                return {document, {}};
            }
            QList<ix::FormatCapability> capabilities() const override {
                return {};
            }
        };
        auto restore = qScopeGuard([] {
            ix::ImageLoadCache::configure(192, 16, true);
            ix::ImageLoadCache::clear();
        });
        auto codec = std::make_shared<CountingCodec>();
        ix::CodecRegistry registry;
        registry.add(codec);
        auto path = dir(QStringLiteral("cache-config.png"));
        QVERIFY(pattern().save(path));
        ix::ImageLoadCache::configure(0, 0);
        QVERIFY(ix::ImageLoadCache::read(registry, path).ok());
        QVERIFY(ix::ImageLoadCache::read(registry, path).ok());
        QCOMPARE(codec->reads, 2);
        ix::ImageLoadCache::configure(8, 4);
        QVERIFY(ix::ImageLoadCache::read(registry, path).ok());
        QVERIFY(ix::ImageLoadCache::read(registry, path).ok());
        QCOMPARE(codec->reads, 3);
        ix::ImageLoadCache::clear();
        QVERIFY(ix::ImageLoadCache::read(registry, path).ok());
        QCOMPARE(codec->reads, 4);
    }
    void actionSearchTriggersActualCommand() {
        QAction action(QStringLiteral("Größe ändern"), this);
        action.setData(QStringLiteral("resize"));
        ix::ActionSearch search({&action});
        QSignalSpy fired(&action, &QAction::triggered);
        search.show();
        search.setFocus();
        QTest::keyClicks(&search, QStringLiteral("dpi"));
        QTest::keyClick(&search, Qt::Key_Return);
        QTRY_COMPARE(fired.count(), 1);
        QVERIFY(search.text().isEmpty());
        action.setEnabled(false);
        QTest::keyClicks(&search, QStringLiteral("dpi"));
        QTest::keyClick(&search, Qt::Key_Return);
        QTest::qWait(10);
        QCOMPARE(fired.count(), 1);
    }

    void batchPinsWatermarkAndRejectsResourceOutputs() {
        const auto input = dir(QStringLiteral("watermark-input.png"));
        const auto mark = dir(QStringLiteral("watermark-asset.png"));
        QVERIFY(pattern().save(input));
        QImage image(12, 12, QImage::Format_RGB32);
        image.fill(Qt::green);
        QVERIFY(image.save(mark));
        ix::PipelineJob job;
        job.inputs = {input};
        job.outputDirectory = dir(QStringLiteral("watermark-results"));
        job.cacheRoot = dir(QStringLiteral("watermark-journal"));
        QVERIFY(QDir().mkpath(job.outputDirectory));
        job.profile.steps = {{QStringLiteral("watermark"),
                              {{QStringLiteral("image"), mark},
                               {QStringLiteral("opacity"), 1.0},
                               {QStringLiteral("margin"), 0}}},
                             {QStringLiteral("export"), {{QStringLiteral("format"), QStringLiteral("png")}}}};
        auto plan = ix::BatchPipeline::plan(job);
        std::atomic_bool cancel = false;
        auto preview = ix::BatchPipeline::preview(job, input, cancel, plan);
        QVERIFY2(preview.error.isEmpty(), qPrintable(preview.error));
        image.fill(Qt::yellow);
        QVERIFY(image.save(mark));
        auto result = ix::BatchPipeline::run(job, plan, cancel);
        QVERIFY(!result.first().error.isEmpty());
        QVERIFY(!QFileInfo::exists(plan.first().output));
        QVERIFY(!ix::BatchPipeline::preview(job, input, cancel, plan).error.isEmpty());
        plan = ix::BatchPipeline::plan(job);
        result = ix::BatchPipeline::run(job, plan, cancel);
        QVERIFY2(result.first().error.isEmpty(), qPrintable(result.first().error));
        job.outputDirectory = QFileInfo(mark).absolutePath();
        job.namePattern = QFileInfo(mark).completeBaseName();
        job.overwrite = true;
        QVERIFY(!ix::BatchPipeline::plan(job).first().error.isEmpty());
    }
    void libraryLoadsThumbnailsAfterTwoHundredItems() {
        const auto folder = dir(QStringLiteral("library-many"));
        QVERIFY(QDir().mkpath(folder));
        QStringList files;
        for (int i = 0; i < 500; ++i) {
            const auto path = folder + QStringLiteral("/%1.png").arg(i, 4, 10, QLatin1Char('0'));
            QVERIFY(pattern(8, 8).save(path));
            files.append(path);
        }
        bool loaded = false;
        QTimer::singleShot(150, qApp, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            bool polling=false;
            const auto closeOnFailure=qScopeGuard([&] { if (!polling) dialog->reject(); });
            QTRY_VERIFY_WITH_TIMEOUT(dialog->property("catalogReady").toBool(),10000);
            auto *list = dialog->findChild<QListView *>(QStringLiteral("catalogImages"));
            QVERIFY(list);
            const auto item = list->model()->index(499, 0);
            QVERIFY(item.isValid());
            QTRY_VERIFY(list->visualRect(item).isValid());
            const auto before = item.data(Qt::DecorationRole).value<QIcon>().cacheKey();
            list->scrollTo(item, QAbstractItemView::PositionAtBottom);
            auto *poll = new QTimer(dialog);
            auto elapsed = std::make_shared<QElapsedTimer>();
            elapsed->start();
            connect(poll, &QTimer::timeout, dialog, [&, dialog, list, item, before, elapsed, poll] {
                loaded = item.data(Qt::DecorationRole).value<QIcon>().cacheKey() != before;
                if (loaded || elapsed->elapsed() >= 5000) {
                    if (!loaded)
                        qWarning() << "Last thumbnail not loaded; item rect:" << list->visualRect(item)
                                   << "viewport:" << list->viewport()->rect() << "scroll:"
                                   << list->verticalScrollBar()->value() << list->verticalScrollBar()->maximum();
                    poll->stop();
                    dialog->reject();
                }
            });
            polling=true; poll->start(20);
        });
        ix::libraryDialog(nullptr, files, [](QString) {});
        QVERIFY(loaded);
    }
    void saveDialogPausesSlideshowAndRetainsChosenImage() {
        QSettings settings;
        QVariantMap old;
        for (const auto &key : settings.allKeys())
            old.insert(key, settings.value(key));
        auto restore = qScopeGuard([old] {
            QSettings s;
            s.clear();
            for (auto it = old.begin(); it != old.end(); ++it)
                s.setValue(it.key(), it.value());
        });
        settings.setValue(QStringLiteral("slideshow/seconds"), .1);
        settings.setValue(QStringLiteral("slideshow/random"), false);
        settings.setValue(QStringLiteral("slideshow/repeat"), true);
        settings.setValue(QStringLiteral("slideshow/fullscreen"), false);
        const auto folder = dir(QStringLiteral("save-slides"));
        QVERIFY(QDir().mkpath(folder));
        const auto first = folder + QStringLiteral("/a.png"), second = folder + QStringLiteral("/b.png");
        QImage image(20, 12, QImage::Format_RGB32);
        image.fill(Qt::red);
        QVERIFY(image.save(first));
        image.fill(Qt::blue);
        QVERIFY(image.save(second));
        ix::MainWindow window;
        window.show();
        window.openPath(first);
        QTRY_COMPARE(window.document().path, first);
        window.dispatch(QStringLiteral("slideshow"));
        const auto output = dir(QStringLiteral("save-slide-copy.png"));
        bool stayed = false, handled = false;
        QTimer timer;
        connect(&timer, &QTimer::timeout, &window, [&] {
            auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
            if (!dialog || handled)
                return;
            handled = true;
            QTimer::singleShot(400, dialog, [&, dialog] {
                stayed = window.document().path == first;
                QVERIFY(ix::test::submitSavePath(*dialog, output));
            });
        });
        const bool native = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, true);
        auto nativeRestore =
            qScopeGuard([native] { QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, native); });
        timer.start(20);
        window.dispatch(QStringLiteral("saveAs"));
        timer.stop();
        window.close();
        QVERIFY(stayed);
        // Saving into another folder is an export: the original image stays
        // the open document and keeps its working directory.
        QCOMPARE(window.document().path, first);
        QCOMPARE(QImage(output).pixelColor(0, 0), QColor(Qt::red));
    }
    void exportedAnimationBecomesSinglePageDocument() {
        const auto input = dir(QStringLiteral("export-frames.gif")),
                   output = dir(QStringLiteral("export-frame.png"));
        QFile file(input);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(gif());
        file.close();
        const auto previousAsk = QSettings().value(QStringLiteral("navigation/askToSave"));
        auto restoreAsk = qScopeGuard([previousAsk] {
            QSettings().setValue(QStringLiteral("navigation/askToSave"), previousAsk);
        });
        QSettings().setValue(QStringLiteral("navigation/askToSave"), true);
        ix::MainWindow window;
        window.openPath(input, 1);
        QTRY_COMPARE(window.document().path, input);
        QVERIFY(window.document().animated);
        QCOMPARE(window.document().pageCount, 2);
        window.dispatch(QStringLiteral("right"));
        QTRY_VERIFY(window.document().modified);
        const bool native = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, true);
        auto restore =
            qScopeGuard([native] { QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, native); });
        QTimer timer;
        bool handled = false;
        connect(&timer, &QTimer::timeout, &window, [&] {
            auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
            if (dialog && !handled) {
                handled = true;
                QVERIFY(ix::test::submitSavePath(*dialog, output));
            } else if (auto *message = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                if (auto *save = message->button(QMessageBox::Save))
                    save->click();
                else if (auto *yes = message->button(QMessageBox::Yes))
                    yes->click();
            }
        });
        timer.start(20);
        window.dispatch(QStringLiteral("animation"));
        timer.stop();
        QCOMPARE(window.document().path, output);
        QCOMPARE(window.document().page, 0);
        QCOMPARE(window.document().pageCount, 1);
        QVERIFY(!window.document().animated);
        QVERIFY(!window.findChild<QAction *>(QStringLiteral("nextPage"))->isEnabled());
        QVERIFY(ix::CodecRegistry().read(output).ok());
        window.dispatch(QStringLiteral("undo"));
        QTRY_VERIFY_WITH_TIMEOUT(!window.isBusy(), 10000);
        QCOMPARE(window.document().path, output);
        QCOMPARE(window.document().page, 0);
        QCOMPARE(window.document().pageCount, 1);
        QVERIFY(!window.document().animated);
        QVERIFY(!window.findChild<QAction *>(QStringLiteral("nextPage"))->isEnabled());
    }
    void fileOpenDuringSaveIsDeferredUntilTransactionEnds() {
        const auto first = dir(QStringLiteral("deferred-first.png")),
                   second = dir(QStringLiteral("deferred-second.png")),
                   output = dir(QStringLiteral("deferred-saved.png"));
        QImage image(20, 12, QImage::Format_RGB32);
        image.fill(Qt::red);
        QVERIFY(image.save(first));
        image.fill(Qt::blue);
        QVERIFY(image.save(second));
        ix::MainWindow window;
        window.openPath(first);
        QTRY_COMPARE(window.document().path, first);
        const bool native = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, true);
        auto restore =
            qScopeGuard([native] { QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, native); });
        QTimer timer;
        bool handled = false, stayed = false;
        connect(&timer, &QTimer::timeout, &window, [&] {
            auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
            if (!dialog || handled)
                return;
            handled = true;
            window.openPath(second);
            window.dispatch(QStringLiteral("grayscale"));
            QTimer::singleShot(200, dialog, [&, dialog] {
                stayed = window.document().path == first && !window.document().modified;
                QVERIFY(ix::test::submitSavePath(*dialog, output));
            });
        });
        timer.start(20);
        window.dispatch(QStringLiteral("saveAs"));
        timer.stop();
        QVERIFY(stayed);
        QCOMPARE(QImage(output).pixelColor(0, 0), QColor(Qt::red));
        QTRY_COMPARE(window.document().path, second);
        QCOMPARE(window.document().pixels.pixelColor(0, 0), QColor(Qt::blue));
    }

    void pipelineOrderProfilesAndPreview() {
        ix::PipelineJob job;
        auto input = dir(QStringLiteral("pipeline.png"));
        QVERIFY(pattern(120, 80).save(input));
        job.inputs = {input};
        job.outputDirectory = dir(QStringLiteral("pipeline-output"));
        job.cacheRoot = dir(QStringLiteral("pipeline-journal"));
        job.allowLoss = true;
        job.profile.steps = {
            {QStringLiteral("resize"), {{QStringLiteral("width"), 60}, {QStringLiteral("height"), 60}}},
            {QStringLiteral("sharpen"), {{QStringLiteral("amount"), 20}}},
            {QStringLiteral("watermark"),
             {{QStringLiteral("text"), QStringLiteral("IxView")},
              {QStringLiteral("fontSize"), 12},
              {QStringLiteral("margin"), 2}}},
            {QStringLiteral("export"),
             {{QStringLiteral("format"), QStringLiteral("webp")}, {QStringLiteral("quality"), 70}}}};
        QVERIFY(job.profile.validate().isEmpty());
        QString error;
        auto restored = ix::PipelineProfile::fromJson(job.profile.toJson(), error);
        QVERIFY(error.isEmpty());
        QCOMPARE(restored.toJson(), job.profile.toJson());
        std::atomic_bool cancel = false;
        auto plan = ix::BatchPipeline::plan(job);
        QCOMPARE(plan.size(), 1);
        QVERIFY(plan[0].error.isEmpty());
        auto preview = ix::BatchPipeline::preview(job, input, cancel);
        QVERIFY2(preview.error.isEmpty(), qPrintable(preview.error));
        QCOMPARE(preview.resultSize, QSize(60, 40));
        QVERIFY(!preview.after.isNull());
        QVERIFY(!QFileInfo::exists(plan[0].output));
        auto result = ix::BatchPipeline::run(job, plan, cancel);
        QVERIFY2(result[0].error.isEmpty(), qPrintable(result[0].error));
        QCOMPARE(result[0].inputBytes, QFileInfo(input).size());
        QCOMPARE(result[0].outputBytes, QFileInfo(result[0].output).size());
        QImage output(result[0].output);
        QCOMPARE(output.size(), QSize(60, 40));
        QCOMPARE(output.scaled(500, 360, Qt::KeepAspectRatio, Qt::SmoothTransformation), preview.after);

    }
    void pipelineFreshnessCollisionAndCancellation() {
        ix::PipelineJob job;
        auto source = dir(QStringLiteral("pipeline-guard.png"));
        QVERIFY(pattern().save(source));
        job.inputs = {source};
        job.profile.steps = {{QStringLiteral("export"), {{QStringLiteral("format"), QStringLiteral("png")}}}};
        job.outputDirectory = QFileInfo(source).absolutePath();
        job.namePattern = QStringLiteral("{name}");
        QVERIFY(!ix::BatchPipeline::plan(job)[0].error.isEmpty());
        job.outputDirectory = dir(QStringLiteral("pipeline-guard-output"));
        job.cacheRoot = dir(QStringLiteral("pipeline-guard-journal"));
        auto plan = ix::BatchPipeline::plan(job);
        QVERIFY(plan[0].error.isEmpty());
        QVERIFY(pattern(65, 49).save(source));
        std::atomic_bool cancel = false;
        auto result = ix::BatchPipeline::run(job, plan, cancel);
        QVERIFY(!result[0].error.isEmpty());
        QVERIFY(!QFileInfo::exists(plan[0].output));
        plan = ix::BatchPipeline::plan(job);
        cancel = true;
        result = ix::BatchPipeline::run(job, plan, cancel);
        QVERIFY(!result[0].error.isEmpty());
        QVERIFY(!QFileInfo::exists(plan[0].output));
        job.inputs.append(source);
        job.namePattern = QStringLiteral("same");
        QVERIFY(!ix::BatchPipeline::plan(job)[1].error.isEmpty());
    }
    void pipelineChangedOverwritePlanAndParallelCommit() {
        ix::PipelineJob job;
        job.outputDirectory = dir(QStringLiteral("parallel-output"));
        job.cacheRoot = dir(QStringLiteral("parallel-journal"));
        job.namePattern = QStringLiteral("{name}");
        job.allowLoss = true;
        job.parallelism = 4;
        job.profile.steps = {{QStringLiteral("export"), {{QStringLiteral("format"), QStringLiteral("png")}}}};
        for (int i = 0; i < 4; ++i) {
            auto path = dir(QStringLiteral("parallel%1.png").arg(i));
            QVERIFY(pattern(70 + i, 50).save(path));
            job.inputs.append(path);
        }
        std::atomic_bool cancel = false;
        auto result = ix::BatchPipeline::run(job, ix::BatchPipeline::plan(job), cancel);
        for (const auto &entry : result)
            QVERIFY2(entry.error.isEmpty(), qPrintable(entry.error));
        job.overwrite = true;
        auto plan = ix::BatchPipeline::plan(job);
        QVERIFY(plan[0].replaces);
        QVERIFY(pattern(120, 60).save(plan[0].output));
        auto changedHash = ix::sha256File(plan[0].output);
        result = ix::BatchPipeline::run(job, plan, cancel);
        QVERIFY(!result[0].error.isEmpty());
        QCOMPARE(ix::sha256File(plan[0].output), changedHash);
        for (int i = 1; i < 4; ++i)
            QVERIFY(result[i].error.isEmpty());
    }
    void pipelineDialogDirectRunAndReport() {
        auto source = dir(QStringLiteral("pipeline-ui.png"));
        QVERIFY(pattern().save(source));
        ix::PipelineDialog dialog({source}, nullptr, dir(QStringLiteral("pipeline-ui-journal")));
        dialog.show();
        dialog.findChild<QCheckBox *>(QStringLiteral("pipelineAllowLoss"))->setChecked(true);
        auto *start = dialog.findChild<QPushButton *>(QStringLiteral("pipelineStart"));
        QVERIFY(!start->isEnabled());
        QVERIFY(!dialog.findChild<QPushButton *>(QStringLiteral("pipelinePreview")));
        QVERIFY(!dialog.findChild<QLabel *>(QStringLiteral("pipelineBefore")));
        auto *output = dialog.findChild<QLineEdit *>(QStringLiteral("pipelineOutput"));
        output->setText(dir(QStringLiteral("pipeline-ui-out")));
        auto *chain = dialog.findChild<QListWidget *>(QStringLiteral("pipelineChain"));
        QCOMPARE(chain->count(), 0);
        auto *item = new QListWidgetItem(QStringLiteral("WebP"), chain);
        item->setData(Qt::UserRole, QJsonObject{{QStringLiteral("type"), QStringLiteral("export")},
            {QStringLiteral("parameters"), QJsonObject{{QStringLiteral("format"), QStringLiteral("webp")}}}});
        QVERIFY(start->isEnabled());
        dialog.findChild<QCheckBox *>(QStringLiteral("pipelineLog"))->setChecked(true);
        start->click();
        QTRY_VERIFY_WITH_TIMEOUT(start->text() == ix::localized(QStringLiteral("Starten")), 10000);
        QVERIFY(QFileInfo::exists(output->text() + QStringLiteral("/pipeline-ui_0001.webp")));
        QCOMPARE(QDir(output->text()).entryList({QStringLiteral("*.csv")}, QDir::Files).size(), 1);
        const auto *table = dialog.findChild<QTableView *>(QStringLiteral("pipelinePlan"));
        QCOMPARE(table->model()->columnCount(), 4);
        QCOMPARE(table->model()->data(table->model()->index(0, 3)).toString(), ix::localized(QStringLiteral("Fertig")));
        dialog.grab().save(QStringLiteral(IX_TEST_OUTPUT "/pipeline.png"));
    }
    void catalogDoesNotTransferRatingsToUnrelatedReplacements() {
        const auto path = dir(QStringLiteral("catalog-replaced.png"));
        const auto moved = dir(QStringLiteral("catalog-moved.png"));
        ix::ImageCatalog catalog(dir(QStringLiteral("replacement-catalog.json")));
        QVERIFY(pattern(80, 60).save(path));
        const auto original = ix::imageFileKey(path);
        if (ix::imageFileIdentity(original).isEmpty()) QSKIP("No native file identity");
        QVERIFY(catalog.setAnnotation(path, 5, QStringLiteral("red")).isEmpty());
        std::atomic_bool cancel = false;
        QVERIFY(catalog.index({path}, cancel).isEmpty());
        QVERIFY(QFile::rename(path, moved));
        QVERIFY(pattern(17, 13).save(path));
        QVERIFY(catalog.search({path}, QStringLiteral("80x60")).isEmpty());
        QVERIFY(catalog.search({path}, {}, 5).isEmpty());
        QVERIFY(catalog.index({path}, cancel).isEmpty());
        QCOMPARE(catalog.record(path).value(QStringLiteral("previousRating")).toInt(), 5);
        QVERIFY(catalog.search({path}, {}, 0, QStringLiteral("red")).isEmpty());
        QVERIFY(catalog.setAnnotation(path, 5, QStringLiteral("red")).isEmpty());
        QCOMPARE(catalog.search({path}, {}, 5), QStringList{path});
        const auto before = ix::imageFileKey(path);
        QVERIFY(QFile::remove(path));
        QVERIFY(QFile::rename(moved, path));
        QVERIFY(catalog.rebindAfterSave(path, before, ix::imageFileKey(path)).isEmpty());
        QCOMPARE(catalog.search({path}, {}, 5), QStringList{path});
    }
    void catalogAnnotationsIndexSearchAndCorruption() {
        auto source = dir(QStringLiteral("catalog-landscape.png"));
        QVERIFY(pattern().save(source));
        ix::ImageCatalog catalog(dir(QStringLiteral("catalog.json")));
        QVERIFY(catalog.setAnnotation(source, 4, QStringLiteral("blue")).isEmpty());
        std::atomic_bool cancel = false;
        QVERIFY(catalog.index({source}, cancel).isEmpty());
        QCOMPARE(catalog.search({source}, QStringLiteral("landscape 64x48"), 4, QStringLiteral("blue")),
                 QStringList{source});
        QVERIFY(catalog.search({source}, {}, 5).isEmpty());
        QCOMPARE(catalog.records().size(), 1);
        QCOMPARE(catalog.record(source).value(QStringLiteral("rating")).toInt(), 4);
        const auto revision = ix::imageFileKey(catalog.path());
        QVERIFY(catalog.index({source}, cancel).isEmpty());
        QVERIFY(catalog.setAnnotation(source, 4, QStringLiteral("blue")).isEmpty());
        QCOMPARE(ix::imageFileKey(catalog.path()), revision);
        QVERIFY(pattern(24, 16).save(source));
        // A newer scan can finish while the older indexer is reporting progress.
        QVERIFY(catalog.index({source}, cancel, [&](int, int) {
            QVERIFY(pattern(17, 11).save(source));
            QVERIFY(catalog.index({source}, cancel).isEmpty());
        }).isEmpty());
        QCOMPARE(catalog.record(source).value(QStringLiteral("width")).toInt(), 17);
        QCOMPARE(catalog.record(source).value(QStringLiteral("rating")).toInt(), 4);
        QFile file(catalog.path());
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("broken");
        file.close();
        QVERIFY(!catalog.setAnnotation(source, 1, {}).isEmpty());
        QVERIFY(!catalog.index({source}, cancel).isEmpty());
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("broken"));
    }
    void exactAndSimilarDuplicates() {
        auto a = dir(QStringLiteral("dupe-a.png")), b = dir(QStringLiteral("dupe-b.png")),
             c = dir(QStringLiteral("dupe-c.jpg")), red = dir(QStringLiteral("red.png")),
             white = dir(QStringLiteral("white.png"));
        QVERIFY(pattern().save(a));
        QVERIFY(QFile::copy(a, b));
        QVERIFY(pattern().save(c, "JPEG", 90));
        QImage flat(64, 48, QImage::Format_RGB32);
        flat.fill(Qt::red);
        QVERIFY(flat.save(red));
        flat.fill(Qt::white);
        QVERIFY(flat.save(white));
        std::atomic_bool cancel = false;
        auto exact = ix::ImageCatalog::duplicates({a, b, c, red, white}, false, 0, cancel);
        QCOMPARE(exact.pairs.size(), 1);
        QVERIFY(exact.pairs[0].identical);
        auto similar = ix::ImageCatalog::duplicates({a, c}, true, 16, cancel);
        QCOMPARE(similar.pairs.size(), 1);
        QVERIFY(!similar.pairs[0].identical);
        QVERIFY(ix::ImageCatalog::duplicates({red, white}, true, 6, cancel).pairs.isEmpty());
    }
    void exactDuplicateCandidatesAndErrors() {
        QStringList paths;
        for (const auto &bytes : {QByteArray("abc"), QByteArray("abc"), QByteArray("abd"),
                                  QByteArray("alone"), QByteArray(), QByteArray()}) {
            const auto path = dir(QStringLiteral("exact-%1").arg(paths.size()));
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(bytes), bytes.size());
            paths.append(path);
        }
        paths.append(dir(QStringLiteral("exact-missing")));
        std::atomic_bool cancel = false;
        int completed = 0;
        const auto result = ix::ImageCatalog::duplicates(paths, false, 0, cancel,
            [&](int count, int total) { QCOMPARE(count, ++completed); QCOMPARE(total, paths.size()); });
        QCOMPARE(completed, paths.size());
        QCOMPARE(result.errors, QStringList{paths.last()});
        QCOMPARE(result.pairs.size(), 2);
        QCOMPARE(result.pairs[0].first, paths[0]);
        QCOMPARE(result.pairs[0].second, paths[1]);
        QCOMPARE(result.pairs[1].first, paths[4]);
        QCOMPARE(result.pairs[1].second, paths[5]);
        const auto stopped = ix::ImageCatalog::duplicates(paths, false, 0, cancel,
            [&](int count, int) { if (count == 1) cancel = true; });
        QVERIFY(stopped.pairs.isEmpty());
        QVERIFY(stopped.errors.isEmpty());
    }
    void pluginManifestArchitectureAndHashGuards() {
        QJsonObject manifest{{QStringLiteral("schema"), 1},
                             {QStringLiteral("kind"), QStringLiteral("qt-imageformats")},
                             {QStringLiteral("id"), QStringLiteral("example.codec")},
                             {QStringLiteral("version"), QStringLiteral("1.0")},
                             {QStringLiteral("os"), ix::PluginStore::platform()},
                             {QStringLiteral("arch"), QSysInfo::currentCpuArchitecture()},
                             {QStringLiteral("qtMajor"), QT_VERSION_MAJOR},
                             {QStringLiteral("qtMinor"), QT_VERSION_MINOR}};
        QVERIFY(ix::PluginStore::compatibility(manifest).isEmpty());
        auto bad = manifest;
        bad.insert(QStringLiteral("arch"), QStringLiteral("x86"));
        QVERIFY(!ix::PluginStore::compatibility(bad).isEmpty());
        bad = manifest;
        bad.insert(QStringLiteral("id"), QStringLiteral("../outside"));
        QVERIFY(!ix::PluginStore::compatibility(bad).isEmpty());
        ix::PluginStore store(dir(QStringLiteral("plugin-store")));
        QVERIFY(!store.install(QJsonDocument(manifest).toJson(), QString(64, QLatin1Char('0'))).isEmpty());
        auto builtins = ix::PluginStore::builtins();
        QVERIFY(!builtins.isEmpty());
        auto plugin = builtins.first().toObject();
        QFile file(plugin.value(QStringLiteral("path")).toString());
        QVERIFY(file.open(QIODevice::ReadOnly));
        auto bytes = file.readAll();
        auto sha = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
        manifest.insert(
            QStringLiteral("files"),
            QJsonArray{QJsonObject{{QStringLiteral("name"), file.fileName().section(QLatin1Char('/'), -1)},
                                   {QStringLiteral("role"), QStringLiteral("plugin")},
                                   {QStringLiteral("sha256"), sha},
                                   {QStringLiteral("data"), QString::fromLatin1(bytes.toBase64())}}});
        auto error = store.install(QJsonDocument(manifest).toJson());
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(store.installed().size(), 1);
        QVERIFY(store.setEnabled(QStringLiteral("example.codec"), false).isEmpty());
        QVERIFY(!store.installed()[0].toObject().value(QStringLiteral("enabled")).toBool());
        QVERIFY(store.setBuiltinEnabled({QStringLiteral("jxl")}, false).isEmpty());
        QVERIFY(store.disabledFormats().contains(QStringLiteral("jxl")));
    }
    void lazyExtensionManagerLoadsAndOpens() {
#ifdef IX_TEST_EXTENSIONS_MODULE
#ifdef Q_OS_WIN
        QVERIFY(GetModuleHandleW(L"Qt6Network.dll") == nullptr);
#endif
        QLibrary library(ix::optionalModulePath(QStringLiteral(IX_TEST_EXTENSIONS_MODULE)));
        library.setLoadHints(QLibrary::PreventUnloadHint);
        using Open = void (*)(QWidget *);
        auto open = reinterpret_cast<Open>(library.resolve("ixOpenExtensionManager"));
        QVERIFY2(open, qPrintable(library.errorString()));
        bool shown = false, https = false;
        QTimer::singleShot(150, qApp, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (dialog && dialog->objectName() == QStringLiteral("extensionManagerDialog")) {
                https = dialog->property("httpsAvailable").toBool();
                shown = true;
                dialog->grab().save(QStringLiteral(IX_TEST_OUTPUT "/extensions.png"));
                dialog->reject();
            }
        });
        open(nullptr);
        QVERIFY(shown);
        QVERIFY(https);
#endif
    }
    void libraryAndJournalDialogs() {
        auto source = dir(QStringLiteral("library-ui.png"));
        QVERIFY(pattern().save(source));
        bool shown = false;
        QTimer::singleShot(150, qApp, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (dialog && dialog->objectName() == QStringLiteral("libraryDialog")) {
                const auto close=qScopeGuard([&] { dialog->reject(); });
                QTRY_VERIFY_WITH_TIMEOUT(dialog->property("catalogReady").toBool(),10000);
                shown = true;
                dialog->grab().save(QStringLiteral(IX_TEST_OUTPUT "/library.png"));
            }
        });
        ix::libraryDialog(nullptr, {source}, [](QString) {});
        QVERIFY(shown);

    }
    void duplicateResultOpensWithoutManualDialogClosing_data() {
        QTest::addColumn<bool>("useButton");
        QTest::newRow("double-click") << false;
        QTest::newRow("open-button") << true;
    }
    void duplicateResultOpensWithoutManualDialogClosing() {
        QFETCH(bool, useButton);
        const auto first = dir(QStringLiteral("duplicate-open-%1-a.png").arg(useButton ? 1 : 0)),
                   second = dir(QStringLiteral("duplicate-open-%1-b.png").arg(useButton ? 1 : 0));
        QVERIFY(pattern().save(first));
        QVERIFY(QFile::copy(first, second));
        ix::MainWindow window;
        window.openPath(first);
        QTRY_COMPARE(window.document().path, first);
        bool searched = false, opened = false, closedOnOpen = false;
        QPointer<QDialog> library;
        QTimer driver, watchdog;
        connect(&driver, &QTimer::timeout, &window, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            if (!searched && dialog->objectName() == QStringLiteral("libraryDialog") &&
                dialog->property("catalogReady").toBool()) {
                library = dialog;
                for (auto *button : dialog->findChildren<QPushButton *>())
                    if (button->text() == ix::localized(QStringLiteral("Identische Bilder"))) {
                        searched = true;
                        QTimer::singleShot(0, button, &QPushButton::click);
                        break;
                    }
            } else if (!opened && dialog->objectName() == QStringLiteral("duplicateDialog")) {
                auto *table = dialog->findChild<QTableWidget *>();
                if (!table || table->rowCount() != 1)
                    return;
                opened = true;
                const auto close = qScopeGuard([&] {
                    if (dialog->isVisible()) dialog->reject();
                    if (library && library->isVisible()) library->reject();
                });
                if (useButton) {
                    auto *button = dialog->findChild<QPushButton *>(QStringLiteral("openDuplicateImage"));
                    QVERIFY(button);
                    table->setCurrentCell(0, 2);
                    QVERIFY(!button->isEnabled());
                    table->setCurrentCell(0, 1);
                    QVERIFY(button->isEnabled());
                    button->click();
                } else {
                    QMetaObject::invokeMethod(table, "cellDoubleClicked", Qt::DirectConnection,
                                              Q_ARG(int, 0), Q_ARG(int, 1));
                }
                closedOnOpen = !dialog->isVisible() && library && !library->isVisible();
                if (dialog->isVisible())
                    dialog->reject();
                if (library && library->isVisible())
                    library->reject();
            }
        });
        connect(&watchdog, &QTimer::timeout, &window, [] {
            if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget()))
                dialog->reject();
        });
        driver.start(20);
        watchdog.start(5000);
        ix::libraryDialog(&window, {first, second}, [&](const QString &path) { window.openPath(path); });
        driver.stop();
        watchdog.stop();
        QVERIFY(searched);
        QVERIFY(opened);
        QTRY_COMPARE(window.document().path, second);
        QVERIFY2(closedOnOpen, "Opening a duplicate left the modal library/results blocking the image");
    }
    void fullscreenCloseKeepsWindowFitPreference() {
        QSettings settings;
        const auto old = settings.value(QStringLiteral("view/fit"));
        const auto geometry = settings.value(QStringLiteral("window/geometry"));
        const auto remember = settings.value(QStringLiteral("window/rememberGeometry"));
        auto restore = qScopeGuard([&] {
            settings.setValue(QStringLiteral("view/fit"), old);
            settings.setValue(QStringLiteral("window/geometry"), geometry);
            settings.setValue(QStringLiteral("window/rememberGeometry"), remember);
        });
        settings.remove(QStringLiteral("window/geometry"));
        settings.setValue(QStringLiteral("window/rememberGeometry"), true);
        const auto path = dir(QStringLiteral("fullscreen-close.png"));
        QVERIFY(pattern().save(path));
        ix::MainWindow window;
        window.show();
        window.openPath(path);
        QTRY_COMPARE(window.document().path, path);
        window.dispatch(QStringLiteral("original"));
        window.dispatch(QStringLiteral("fullscreen"));
        QTRY_VERIFY(window.isFullScreen());
        QVERIFY(window.close());
        QCOMPARE(settings.value(QStringLiteral("view/fit")).toInt(), int(ix::ImageView::Fit::Original));
        ix::MainWindow reopened;
        reopened.show();
        reopened.openPath(path);
        QTRY_COMPARE(reopened.document().path, path);
        QVERIFY(!reopened.isFullScreen());
        QCOMPARE(reopened.findChild<ix::ImageView *>()->browsingFit(), ix::ImageView::Fit::Original);
        reopened.dispatch(QStringLiteral("fullscreen"));
        QTRY_VERIFY(reopened.isFullScreen());
        settings.setValue(QStringLiteral("window/geometry"), reopened.saveGeometry());
        ix::MainWindow legacySettings;
        legacySettings.show();
        QVERIFY(!legacySettings.isFullScreen());
        legacySettings.close();
        reopened.activateWindow();
        auto *restoredLayout = reopened.centralWidget()->layout();
        const auto margins = restoredLayout->contentsMargins();
        bool lateLayout = false;
        reopened.dispatch(QStringLiteral("fullscreen"));
        // Layout changes queued behind the first restored paint still need a
        // protected presentation; cleanup must follow state, not a fixed delay.
        QTimer::singleShot(0, &reopened, [&] {
            restoredLayout->setContentsMargins(margins.left() + 1, margins.top(), margins.right(), margins.bottom());
            QTimer::singleShot(0, &reopened, [&] {
#ifdef Q_OS_WIN
                if (QGuiApplication::platformName() == QStringLiteral("windows")) {
                    auto *cover = reopened.findChild<QObject *>(QStringLiteral("fullscreenTransitionCover"));
                    QVERIFY(cover && IsWindowVisible(transitionCoverHandle(cover)));
                }
#endif
                restoredLayout->setContentsMargins(margins);
                lateLayout = true;
            });
        });
        QTRY_VERIFY(lateLayout);
        QTRY_VERIFY(!reopened.findChild<QObject *>(QStringLiteral("pendingFullscreenTransition")));
        QCOMPARE(restoredLayout->contentsMargins(), margins);
        QVERIFY(!reopened.isFullScreen());
    }
    void saveReadOnlyFormatOffersSaveAs() {
        const auto path = dir(QStringLiteral("read-only-save.svg"));
        QFile source(path);
        QVERIFY(source.open(QIODevice::WriteOnly));
        source.write("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"40\" height=\"20\">"
                     "<rect width=\"40\" height=\"20\" fill=\"red\"/></svg>");
        source.close();
        const auto hash = ix::sha256File(path);
        ix::MainWindow window;
        window.openPath(path);
        QTRY_COMPARE(window.document().path, path);
        window.dispatch(QStringLiteral("right"));
        QTRY_VERIFY(window.document().modified);
        const bool native = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, true);
        auto restore = qScopeGuard([native] {
            QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, native);
        });
        bool offered = false;
        QString suggested;
        QTimer timer;
        connect(&timer, &QTimer::timeout, &window, [&] {
            if (auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget())) {
                offered = true;
                suggested = dialog->selectedFiles().value(0);
                dialog->reject();
            } else if (auto *message = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
                message->accept();
        });
        timer.start(20);
        window.dispatch(QStringLiteral("save"));
        timer.stop();
        QCOMPARE(ix::sha256File(path), hash);
        QVERIFY(window.document().modified);
        QVERIFY2(offered, "Ctrl+S attempted to overwrite a decode-only format without offering Save as");
        QVERIFY(suggested.endsWith(QStringLiteral(".png")));
    }
    void uppercaseJpegSaveRetainsLosslessCommands() {
        const auto source = dir(QStringLiteral("uppercase-source.png")),
                   target = dir(QStringLiteral("uppercase-target.JPG"));
        QVERIFY(pattern().save(source));
        ix::MainWindow window;
        window.openPath(source);
        QTRY_COMPARE(window.document().path, source);
        const bool native = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, true);
        auto restore = qScopeGuard([native] {
            QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, native);
        });
        QTimer timer;
        bool selected = false;
        connect(&timer, &QTimer::timeout, &window, [&] {
            if (auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget()); dialog && !selected) {
                selected = true;
                QVERIFY(ix::test::submitSavePath(*dialog, target));
            } else if (auto *message = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                if (auto *yes = message->button(QMessageBox::Yes))
                    yes->click();
            }
        });
        timer.start(20);
        window.dispatch(QStringLiteral("saveAs"));
        timer.stop();
        QCOMPARE(window.document().path, target);
        QCOMPARE(window.document().format, QByteArray("jpeg"));
        QVERIFY(window.findChild<QAction *>(QStringLiteral("jpegTransform"))->isEnabled());
    }
    void watermarkConvertsTaggedColorSpace() {
        QImage mark(8, 8, QImage::Format_ARGB32);
        mark.fill(QColor(180, 120, 60));
        mark.setColorSpace(QColorSpace(QColorSpace::AdobeRgb));
        const auto path = dir(QStringLiteral("wide-gamut-watermark.png"));
        QVERIFY(mark.save(path));
        ix::ImageDocument source;
        source.pixels = QImage(64, 64, QImage::Format_ARGB32);
        source.pixels.fill(Qt::black);
        source.pixels.setColorSpace(QColorSpace(QColorSpace::SRgb));
        ix::PipelineProfile profile;
        profile.steps = {
            {QStringLiteral("watermark"), {{QStringLiteral("image"), path},
                {QStringLiteral("opacity"), 1.0}, {QStringLiteral("margin"), 0},
                {QStringLiteral("anchor"), QStringLiteral("topLeft")}}},
            {QStringLiteral("export"), {{QStringLiteral("format"), QStringLiteral("png")}}}};
        std::atomic_bool cancel = false;
        const auto result = ix::BatchPipeline::transform(source, profile, cancel);
        const auto expected = mark.convertedToColorSpace(source.pixels.colorSpace()).pixelColor(0, 0);
        QVERIFY(result.modified);
        QCOMPARE(result.pixels.pixelColor(2, 2), expected);
        QCOMPARE(result.pixels.colorSpace(), source.pixels.colorSpace());
    }
    void fittedImageHasNoPhantomScrollbarsAndWheelNavigates() {
        ix::ImageView view;
        view.show();
        QSignalSpy navigation(&view, &ix::ImageView::navigate);
        for (const auto canvas : {QSize(642, 482), QSize(482, 642), QSize(983, 617)}) {
            view.resize(canvas);
            for (const auto image : {QSize(1281, 961), QSize(961, 1281), QSize(3973, 2235),
                                     QSize(1050, 700), QSize(700, 1050), QSize(1086, 724), QSize(724, 1086)}) {
                view.setImage(pattern(image.width(), image.height()));
                for (const auto fit : {ix::ImageView::Fit::Window, ix::ImageView::Fit::LargeOnly}) {
                    view.setZoom(2);
                    QCoreApplication::processEvents();
                    view.setFit(fit);
                    QTRY_COMPARE_WITH_TIMEOUT(view.horizontalScrollBar()->maximum(), 0, 1000);
                    QTRY_COMPARE_WITH_TIMEOUT(view.verticalScrollBar()->maximum(), 0, 1000);
                    QTRY_VERIFY_WITH_TIMEOUT(image.width() * view.zoom() <= view.viewport()->width() + 1e-7,
                                             1000);
                    QTRY_VERIFY_WITH_TIMEOUT(image.height() * view.zoom() <= view.viewport()->height() + 1e-7,
                                             1000);
                    const auto point = QPointF(view.viewport()->rect().center());
                    QWheelEvent wheel(point, view.viewport()->mapToGlobal(point.toPoint()), {},
                                      QPoint(0, -120), Qt::NoButton, Qt::NoModifier,
                                      Qt::NoScrollPhase, false);
                    // Native input may arrive while the geometry waits process
                    // events. Measure only this synchronous fixture event;
                    // duplicate delivery of it must still fail the assertion.
                    const auto beforeWheel = navigation.size();
                    QCoreApplication::sendEvent(view.viewport(), &wheel);
                    QCOMPARE(navigation.size(), beforeWheel + 1);
                    QCOMPARE(navigation.last().at(0).toInt(), 1);
                    navigation.clear();
                }
            }
        }
        view.setZoom(2);
        QCoreApplication::processEvents();
        view.verticalScrollBar()->setValue(100);
        const auto before = view.verticalScrollBar()->value();
        const auto point = QPointF(view.viewport()->rect().center());
        QWheelEvent wheel(point, view.viewport()->mapToGlobal(point.toPoint()), {}, QPoint(0, -120),
                          Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        navigation.clear();
        QCoreApplication::sendEvent(view.viewport(), &wheel);
        QVERIFY(view.verticalScrollBar()->value() > before);
        QVERIFY(navigation.isEmpty());
        QSettings settings;
        const QStringList keys{QStringLiteral("view/fit"), QStringLiteral("view/previewStrip"),
                               QStringLiteral("navigation/wrap"), QStringLiteral("view/lockZoom"),
                               QStringLiteral("view/lockScroll")};
        QVariantMap previous;
        for (const auto &key : keys) previous.insert(key, settings.value(key));
        const auto restore = qScopeGuard([&] {
            for (const auto &key : keys)
                if (previous[key].isValid()) settings.setValue(key, previous[key]);
                else settings.remove(key);
        });
        settings.setValue(QStringLiteral("navigation/wrap"), true);
        settings.setValue(QStringLiteral("view/lockZoom"), false);
        settings.setValue(QStringLiteral("view/lockScroll"), false);
        const auto largeFolder = dir(QStringLiteral("large-fitted-panoramas"));
        QVERIFY(QDir().mkpath(largeFolder));
        const auto largePath = largeFolder + QStringLiteral("/1.png");
        const auto nextPath = largeFolder + QStringLiteral("/2.png");
        QImage panorama(20003, 1003, QImage::Format_RGB32);
        panorama.fill(QColor(31, 113, 179));
        QVERIFY(panorama.save(largePath));
        QVERIFY(QFile::copy(largePath, nextPath));
        QSettings().setValue(QStringLiteral("view/fit"), int(ix::ImageView::Fit::LargeOnly));
        ix::MainWindow window;
        window.resize(997, 713);
        window.show();
        window.openPath(largePath);
        QTRY_VERIFY(window.document().path == largePath && !window.isBusy());
        auto *largeView = window.findChild<ix::ImageView *>();
        auto *zoom = window.findChild<QComboBox *>(QStringLiteral("zoom"));
        QVERIFY(zoom);
        // Reading/confirming the displayed rounded percentage must retain fit.
        zoom->lineEdit()->setFocus();
        QTest::keyClick(zoom->lineEdit(), Qt::Key_Return);
        QCOMPARE(largeView->fit(), ix::ImageView::Fit::LargeOnly);
        zoom->lineEdit()->setFocus();
        zoom->lineEdit()->selectAll();
        QTest::keyClicks(zoom->lineEdit(), QStringLiteral("42"));
        QTest::keyClick(zoom->lineEdit(), Qt::Key_Escape);
        QCOMPARE(largeView->fit(), ix::ImageView::Fit::LargeOnly);
        for (bool previews : {false, true}) {
            window.findChild<QAction *>(QStringLiteral("previewStripToggle"))->setChecked(previews);
            for (const auto size : {QSize(997, 713), QSize(801, 603)}) {
                window.resize(size);
                window.dispatch(QStringLiteral("fullscreen"));
                QTRY_VERIFY(window.isFullScreen());
                window.dispatch(QStringLiteral("fullscreen"));
                QTRY_VERIFY(!window.isFullScreen());
                QTRY_VERIFY(!window.findChild<QObject *>(QStringLiteral("fullscreenTransitionCover")));
                QCOMPARE(largeView->fit(), ix::ImageView::Fit::LargeOnly);
                QTRY_COMPARE(largeView->visibleImageRect(), panorama.rect());
                QCOMPARE(largeView->horizontalScrollBar()->maximum(), 0);
                QCOMPARE(largeView->verticalScrollBar()->maximum(), 0);
                QVERIFY(panorama.width() * largeView->zoom() <= largeView->viewport()->width() + 1e-7);
                QVERIFY(panorama.height() * largeView->zoom() <= largeView->viewport()->height() + 1e-7);
                QSignalSpy folderNavigation(largeView, &ix::ImageView::navigate);
                QTest::keyClick(largeView, Qt::Key_Right);
                QCOMPARE(folderNavigation.size(), 1);
                QTRY_VERIFY(window.document().path == nextPath && !window.isBusy());
                QCOMPARE(largeView->fit(), ix::ImageView::Fit::LargeOnly);
                const auto center = QPointF(largeView->viewport()->rect().center());
                QWheelEvent next(center, largeView->viewport()->mapToGlobal(center.toPoint()), {},
                    QPoint(0, -120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
                QCoreApplication::sendEvent(largeView->viewport(), &next);
                QCOMPARE(folderNavigation.size(), 2);
                QTRY_VERIFY(window.document().path == largePath && !window.isBusy());
            }
        }
        // An actual user edit still selects a manual zoom on focus loss.
        zoom->lineEdit()->setFocus();
        zoom->lineEdit()->selectAll();
        QTest::keyClicks(zoom->lineEdit(), QStringLiteral("25"));
        largeView->setFocus();
        QTRY_COMPARE(largeView->fit(), ix::ImageView::Fit::Original);
        QCOMPARE(largeView->zoom(), .25);
    }
    void imageChangesAndClosingDiscardEditsWhenConfigured() {
        QSettings settings;
        const auto old = settings.value(QStringLiteral("navigation/askToSave"));
        settings.setValue(QStringLiteral("navigation/askToSave"), false);
        auto restore = qScopeGuard([&] { settings.setValue(QStringLiteral("navigation/askToSave"), old); });
        const auto folder = dir(QStringLiteral("discard-on-navigation"));
        QVERIFY(QDir().mkpath(folder));
        const auto first = folder + QStringLiteral("/1.png"), second = folder + QStringLiteral("/2.png");
        const auto original = pattern(640, 480);
        QVERIFY(original.save(first));
        QVERIFY(pattern(640, 481).save(second));
        const auto hash = ix::sha256File(first);
        ix::MainWindow window;
        window.show();
        window.openPath(first);
        QTRY_COMPARE(window.document().path, first);
        auto *view = window.findChild<ix::ImageView *>();
        view->setFit(ix::ImageView::Fit::LargeOnly);
        view->setSelection({10, 10, 120, 90});
        window.dispatch(QStringLiteral("crop"));
        QTRY_VERIFY(window.document().modified);
        QCOMPARE(window.document().pixels.size(), QSize(120, 90));
        int questions = 0;
        bool errorShown = false;
        QTimer timer;
        connect(&timer, &QTimer::timeout, &window, [&] {
            if (auto *message = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                if (message->standardButtons().testFlag(QMessageBox::Save)) {
                    ++questions;
                    message->button(QMessageBox::Discard)->click();
                } else {
                    errorShown = true;
                    message->accept();
                }
            }
        });
        timer.start(20);
        QTest::keyClick(view, Qt::Key_Right);
        QTRY_COMPARE(window.document().path, second);
        QCOMPARE(questions, 0);
        QVERIFY(!window.document().modified);
        QVERIFY(!window.findChild<QAction *>(QStringLiteral("undo"))->isEnabled());
        QCOMPARE(ix::sha256File(first), hash);
        window.openPath(first);
        QTRY_COMPARE(window.document().path, first);
        QCOMPARE(window.document().pixels, original);
        window.dispatch(QStringLiteral("grayscale"));
        QTRY_VERIFY(window.document().modified);
        const auto edited = window.document().pixels;
        window.openPath(folder + QStringLiteral("/missing.png"));
        QTRY_VERIFY(errorShown);
        QCOMPARE(questions, 0);
        QCOMPARE(window.document().path, first);
        QVERIFY(window.document().modified);
        QCOMPARE(window.document().pixels, edited);
        const auto point = QPointF(view->viewport()->rect().center());
        QWheelEvent wheel(point, view->viewport()->mapToGlobal(point.toPoint()), {}, QPoint(0, -120),
                          Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(view->viewport(), &wheel);
        QTRY_COMPARE(window.document().path, second);
        QCOMPARE(questions, 0);
        window.dispatch(QStringLiteral("grayscale"));
        QTRY_VERIFY(window.document().modified);
        QVERIFY(window.close());
        QCOMPARE(questions, 0);
        QVERIFY(!window.isVisible());
        QCOMPARE(ix::sha256File(first), hash);
        window.show();
        const auto frames = folder + QStringLiteral("/frames.gif");
        QFile file(frames);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(gif());
        file.close();
        const auto frameHash = ix::sha256File(frames);
        window.openPath(frames);
        QTRY_COMPARE(window.document().pageCount, 2);
        window.dispatch(QStringLiteral("animation"));
        window.dispatch(QStringLiteral("grayscale"));
        QTRY_VERIFY(window.document().modified);
        window.findChild<QAction *>(QStringLiteral("nextPage"))->trigger();
        QTRY_COMPARE(window.document().page, 1);
        window.dispatch(QStringLiteral("animation"));
        QCOMPARE(questions, 0);
        QVERIFY(!window.document().modified);
        QVERIFY(!window.findChild<QAction *>(QStringLiteral("undo"))->isEnabled());
        QCOMPARE(ix::sha256File(frames), frameHash);
    }
    void textOverlayPreviewMatchesApplication() {
        // Preview and application share renderTextOverlay: same input must give
        // identical pixels, including alignment and word wrap.
        QImage source(200, 100, QImage::Format_ARGB32);
        source.fill(Qt::white);
        ix::TextOverlay overlay;
        overlay.text = QStringLiteral("Hello world, this wraps");
        overlay.fontFamily = QStringLiteral("Arial");
        overlay.pointSize = 20;
        overlay.color = Qt::black;
        overlay.alignment = Qt::AlignHCenter;
        const QRect area(10, 10, 180, 80);
        const auto direct = ix::renderTextOverlay(source, overlay, area);
        // Identical inputs through the shared function must give identical
        // pixels, including alignment and word wrap.
        QCOMPARE(direct, ix::renderTextOverlay(source, overlay, area));
        QVERIFY(direct != source);
        // Empty text or area is a no-op copy (with format normalization).
        ix::TextOverlay empty;
        QCOMPARE(ix::renderTextOverlay(source, empty, area).size(), source.size());
        QCOMPARE(ix::renderTextOverlay(source, overlay, QRect()).size(), source.size());
    }
    void textPreviewUsesOriginalLayout_data() {
        QTest::addColumn<int>("width"); QTest::addColumn<int>("dpi"); QTest::addColumn<int>("points");
        QTest::newRow("camera-small-font") << 6000 << 96 << 6;
        QTest::newRow("wide-small-font") << 16000 << 96 << 6;
        QTest::newRow("print-small-font") << 6000 << 300 << 6;
        QTest::newRow("camera-large-font") << 6000 << 96 << 24;
    }
    void textPreviewUsesOriginalLayout() {
        QFETCH(int, width); QFETCH(int, dpi); QFETCH(int, points);
        QImage source(width, 240, QImage::Format_RGB32); source.fill(Qt::white);
        source.setDotsPerMeterX(qRound(dpi / .0254)); source.setDotsPerMeterY(qRound(dpi / .0254));
        ix::TextOverlay overlay; overlay.text = QStringLiteral("Hello world 123");
        overlay.pointSize = points; overlay.color = Qt::black;
        QFont font(overlay.fontFamily, points);
        const QRect area(100, 40, QFontMetrics(font, &source).horizontalAdvance(overlay.text) + 2, 80);
        const int margin = std::max(8, qRound(.15 * std::max(area.width(), area.height())));
        const auto crop = area.adjusted(-margin, -margin, margin, margin).intersected(source.rect());
        const auto expected = ix::renderTextOverlay(source, overlay, area).copy(crop)
            .convertToFormat(QImage::Format_ARGB32_Premultiplied);
        const auto preview = ix::renderTextOverlayPreview(source, overlay, area, crop.size(), false);
        QCOMPARE(preview, expected);
        QCOMPARE(source.pixelColor(100, 40), QColor(Qt::white));
    }
    void textPreviewBoundsTallImages() {
        QImage source(800, 20000, QImage::Format_RGB32); source.fill(Qt::blue);
        ix::TextOverlay empty;
        const auto preview = ix::renderTextOverlayPreview(source, empty, source.rect(), {480, 320}, false);
        QVERIFY(!preview.isNull()); QVERIFY(preview.width() <= 480); QVERIFY(preview.height() <= 320);
        QVERIFY(preview.sizeInBytes() <= 480 * 320 * 4);
        QCOMPARE(preview.pixelColor(preview.width()/2, preview.height()/2), QColor(Qt::blue));
    }
    void textOverlayDialogAcceptsAndRejects() {
        QImage source(120, 80, QImage::Format_ARGB32);
        source.fill(Qt::white);
        const QRect area(5, 5, 110, 70);
        ix::TextOverlay overlay;
        {
            QTimer acceptTimer;
            acceptTimer.setSingleShot(true);
            QObject::connect(&acceptTimer, &QTimer::timeout, this, [&] {
                auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                QCOMPARE(dialog->objectName(), QStringLiteral("textOverlayDialog"));
                auto *text = dialog->findChild<QPlainTextEdit *>(QStringLiteral("textOverlayText"));
                QVERIFY(text);
                text->setPlainText(QStringLiteral("Hi"));
                auto *preview = dialog->findChild<QLabel *>(QStringLiteral("textOverlayPreview"));
                QVERIFY(preview);
                QTRY_VERIFY_WITH_TIMEOUT(!preview->pixmap(Qt::ReturnByValue).isNull(), 10000);
                dialog->resize(900, 650); QCoreApplication::processEvents();
                QVERIFY(preview->pixmap(Qt::ReturnByValue).width() <= preview->contentsRect().width());
                QVERIFY(preview->pixmap(Qt::ReturnByValue).height() <= preview->contentsRect().height());
                // The preview shows the selection cropped, not the whole image.
                auto *place = dialog->findChild<QLabel *>(QStringLiteral("textOverlayPlace"));
                QVERIFY(place);
                QTRY_VERIFY_WITH_TIMEOUT(!place->text().isEmpty(), 10000);
                QVERIFY(place->text().contains(QStringLiteral("110")));
                // The color row stays compact: swatch plus button, no stretching.
                auto *colorButton = dialog->findChild<QPushButton *>(QStringLiteral("textOverlayColor"));
                QVERIFY(colorButton);
                QVERIFY(colorButton->sizePolicy().horizontalPolicy() != QSizePolicy::Expanding);
                dialog->accept();
            });
            acceptTimer.start(0);
            QVERIFY(ix::textOverlayDialog(nullptr, source, area, overlay));
            QCOMPARE(overlay.text, QStringLiteral("Hi"));
        }
        {
            QTimer rejectTimer;
            rejectTimer.setSingleShot(true);
            QObject::connect(&rejectTimer, &QTimer::timeout, this, [] {
                auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                dialog->reject();
            });
            rejectTimer.start(0);
            ix::TextOverlay discarded;
            discarded.text = QStringLiteral("preset");
            QVERIFY(!ix::textOverlayDialog(nullptr, source, area, discarded));
        }
    }

    void editedClosingFollowsSavePreference_data() {
        QTest::addColumn<int>("method");
        QTest::addColumn<bool>("ask");
        for (bool ask : {false, true})
            for (int method = 0; method < 3; ++method)
                QTest::newRow(qPrintable(QStringLiteral("%1-%2")
                    .arg(QStringList{QStringLiteral("close"), QStringLiteral("escape"), QStringLiteral("menu")}.at(method))
                    .arg(ask ? QStringLiteral("ask") : QStringLiteral("discard")))) << method << ask;
    }
    void editedClosingFollowsSavePreference() {
        QFETCH(int, method); QFETCH(bool, ask);
        QSettings settings;
        const auto previous = settings.value(QStringLiteral("navigation/askToSave"));
        const bool hadPreference = settings.contains(QStringLiteral("navigation/askToSave"));
        const auto restore = qScopeGuard([&] {
            if (hadPreference) settings.setValue(QStringLiteral("navigation/askToSave"), previous);
            else settings.remove(QStringLiteral("navigation/askToSave"));
        });
        settings.setValue(QStringLiteral("navigation/askToSave"), ask);
        const auto path = dir(QStringLiteral("close-edited-%1-%2.png").arg(method).arg(int(ask)));
        QVERIFY(pattern(160, 120).save(path));
        const auto originalHash = ix::sha256File(path);
        ix::MainWindow window;
        window.show(); window.openPath(path);
        QTRY_VERIFY(!window.isBusy() && window.document().path == path);
        auto *view = window.findChild<ix::ImageView *>(); QVERIFY(view);
        auto *exitAction = window.findChild<QAction *>(QStringLiteral("exit")); QVERIFY(exitAction);
        if (method == 1) window.dispatch(QStringLiteral("grayscale"));
        else {
            view->setSelection({10, 10, 80, 60});
            window.dispatch(QStringLiteral("crop"));
        }
        QTRY_VERIFY(!window.isBusy() && window.document().modified);
        const auto edited = window.document().pixels;
        int questions = 0;
        auto answer = QMessageBox::Cancel;
        QTimer timer;
        connect(&timer, &QTimer::timeout, &window, [&] {
            if (auto *message = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                ++questions;
                if (auto *button = message->button(answer)) button->click();
                else message->reject();
            }
        });
        timer.start(20);
        const auto close = [&] {
            if (method == 0) window.close();
            else if (method == 1) QTest::keyClick(view, Qt::Key_Escape);
            else exitAction->trigger();
        };
        close();
        if (ask) {
            QCOMPARE(questions, 1);
            QVERIFY(window.isVisible());
            QVERIFY(window.document().modified);
            QCOMPARE(window.document().pixels, edited);
            QVERIFY(window.findChild<QAction *>(QStringLiteral("undo"))->isEnabled());
            QCOMPARE(ix::sha256File(path), originalHash);
            answer = QMessageBox::Discard;
            close();
        }
        QVERIFY(!window.isVisible());
        QCOMPARE(questions, ask ? 2 : 0);
        QCOMPARE(ix::sha256File(path), originalHash);
    }
    void imageChangeSaveQuestionCanBeEnabled() {
        QSettings settings;
        const auto old = settings.value(QStringLiteral("navigation/askToSave"));
        settings.setValue(QStringLiteral("navigation/askToSave"), true);
        auto restore = qScopeGuard([&] { settings.setValue(QStringLiteral("navigation/askToSave"), old); });
        const auto first = dir(QStringLiteral("ask-navigation-1.png")),
                   second = dir(QStringLiteral("ask-navigation-2.png"));
        QVERIFY(pattern().save(first));
        QVERIFY(pattern(65, 48).save(second));
        ix::MainWindow window;
        window.openPath(first);
        QTRY_COMPARE(window.document().path, first);
        window.dispatch(QStringLiteral("grayscale"));
        QTRY_VERIFY(window.document().modified);
        const auto edited = window.document().pixels;
        int questions = 0;
        auto answer = QMessageBox::Cancel;
        QTimer timer;
        connect(&timer, &QTimer::timeout, &window, [&] {
            if (auto *message = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                ++questions;
                message->button(answer)->click();
            }
        });
        timer.start(20);
        window.openPath(second);
        QCOMPARE(questions, 1);
        QCOMPARE(window.document().path, first);
        QCOMPARE(window.document().pixels, edited);
        QVERIFY(window.document().modified);
        answer = QMessageBox::Discard;
        window.openPath(second);
        QTRY_COMPARE(window.document().path, second);
        QCOMPARE(questions, 2);
        QVERIFY(!window.document().modified);
    }
    void aspect() {
        ix::ResizeModel m({400, 200});
        m.setWidth(100);
        QCOMPARE(m.size(), QSize(100, 50));
        m.setHeight(80);
        QCOMPARE(m.size(), QSize(160, 80));
    }
    void independentAxes() {
        ix::ResizeModel m({400, 200});
        m.proportional = false;
        m.setWidth(125);
        QCOMPARE(m.size(), QSize(125, 200));
        m.setPercentHeight(25);
        QCOMPARE(m.size(), QSize(125, 50));
    }
    void thinImagesKeepOnePixelInProportionalResizes_data() {
        QTest::addColumn<QSize>("source");
        QTest::addColumn<QSize>("expected");
        QTest::newRow("panorama") << QSize(12000, 2) << QSize(100, 1);
        QTest::newRow("narrow-scan") << QSize(2, 12000) << QSize(1, 100);
    }
    void thinImagesKeepOnePixelInProportionalResizes() {
        QFETCH(QSize, source);
        QFETCH(QSize, expected);
        const QSize bounds(100, 100);
        ix::ResizeModel model(source);
        model.preset(bounds);
        QCOMPARE(model.size(), expected);
        QCOMPARE(ix::centeredMaximalSelection(bounds, source).size(), expected);

        ix::ImageDocument document;
        document.pixels = QImage(source, QImage::Format_RGB32);
        document.pixels.fill(Qt::white);
        ix::PipelineProfile profile;
        profile.steps = {{QStringLiteral("resize"), {{QStringLiteral("width"), 100}, {QStringLiteral("height"), 100}}},
                         {QStringLiteral("export"), {{QStringLiteral("format"), QStringLiteral("png")}}}};
        std::atomic_bool cancel = false;
        QCOMPARE(ix::BatchPipeline::transform(document, profile, cancel).pixels.size(), expected);

        const QString input = dir(QStringLiteral("thin-%1.png").arg(source.width()));
        QVERIFY(document.pixels.save(input));
        QCOMPARE(ix::loadPreview(input, bounds).size(), expected);
        ix::BatchOptions options;
        options.inputs = {input};
        options.outputDirectory = dir(QStringLiteral("thin-output"));
        options.resizeTo = bounds;
        options.allowLoss = true;
        const auto results = ix::BatchProcessor::run(options, cancel);
        QCOMPARE(results.size(), 1);
        QVERIFY2(results.front().error.isEmpty(), qPrintable(results.front().error));
        QCOMPARE(QImageReader(results.front().output).size(), expected);
    }
    void units() {
        ix::ResizeModel m({300, 600}, 300);
        m.setUnit(ix::ResizeModel::Unit::Inch);
        QCOMPARE(m.width(), 1.0);
        m.setWidth(2);
        QCOMPARE(m.size(), QSize(600, 1200));
        m.setUnit(ix::ResizeModel::Unit::Centimeter);
        QCOMPARE(m.width(), 5.08);
        m.setWidth(2.54);
        QCOMPARE(m.size(), QSize(300, 600));
        m.setDpi(600);
        QCOMPARE(m.size(), QSize(600, 1200));
    }
    void classicBatchTreatsEachMaximumAsALimit_data() {
        QTest::addColumn<QSize>("bounds");
        QTest::addColumn<QSize>("expected");
        QTest::newRow("width-only") << QSize(10, 0) << QSize(10, 5);
        QTest::newRow("height-only") << QSize(0, 5) << QSize(10, 5);
        QTest::newRow("no-upscale") << QSize(100, 100) << QSize(40, 20);
    }
    void classicBatchTreatsEachMaximumAsALimit() {
        QFETCH(QSize, bounds);
        QFETCH(QSize, expected);
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        QImage image(40, 20, QImage::Format_RGB32);
        image.fill(Qt::blue);
        const auto input = folder.filePath(QStringLiteral("input.png"));
        QVERIFY(image.save(input));
        ix::BatchOptions options;
        options.inputs = {input};
        options.outputDirectory = folder.path();
        options.resizeTo = bounds;
        options.format = "jfif";
        options.allowLoss = true;
        const std::atomic_bool cancel = false;
        const auto results = ix::BatchProcessor::run(options, cancel);
        QCOMPARE(results.size(), 1);
        QVERIFY2(results.front().error.isEmpty(), qPrintable(results.front().error));
        QCOMPARE(QFileInfo(results.front().output).suffix(), QStringLiteral("jpg"));
        QCOMPARE(QImageReader(results.front().output).size(), expected);
    }
    void percentAndMegapixel() {
        ix::ResizeModel m({4000, 2000});
        m.setPercentWidth(50);
        QCOMPARE(m.size(), QSize(2000, 1000));
        m.setMegapixels(2);
        QCOMPARE(m.size(), QSize(2000, 1000));
        m.preset({600, 600});
        QCOMPARE(m.size(), QSize(600, 300));
        m.swapSides();
        QCOMPARE(m.size(), QSize(300, 600));
        m.preset({800, 600}, false);
        QCOMPARE(m.size(), QSize(800, 600));
    }
    void dpiAdaptation() {
        ix::ResizeModel m({400, 200}, 96);
        m.adaptDpi = true;
        m.setWidth(200);
        QCOMPARE(m.dpi(), 48.0);
    }
    void memoryGuards() {
        QVERIFY(!ix::safeSize({0, 10}));
        QVERIFY(!ix::safeSize({ix::ImageAxisLimit + 1, 1}));
        QVERIFY(!ix::safeSize({100000, 100000}));
        QVERIFY(ix::safeSize({4000, 3000}));
        ix::ResizeOptions o;
        o.size = {100000, 100000};
        QVERIFY_EXCEPTION_THROWN(ix::resample(pattern(), o), std::runtime_error);
    }
    void filterDifferences() {
        QSet<QByteArray> outputs;
        for (int i = 0; i < 7; ++i) {
            ix::ResizeOptions o;
            o.size = {37, 25};
            o.filter = ix::ResampleFilter(i);
            o.fastDownscale = false;
            auto image = ix::resample(pattern(), o);
            QCOMPARE(image.size(), o.size);
            QVERIFY(!image.isNull());
            outputs.insert(
                QByteArray(reinterpret_cast<const char *>(image.constBits()), image.sizeInBytes()));
        }
        QCOMPARE(outputs.size(), 7);
    }
    void nearest() {
        QImage image(2, 1, QImage::Format_ARGB32);
        image.setPixelColor(0, 0, Qt::red);
        image.setPixelColor(1, 0, Qt::blue);
        ix::ResizeOptions o;
        o.size = {4, 1};
        o.filter = ix::ResampleFilter::Nearest;
        auto result = ix::resample(image, o);
        QCOMPARE(result.pixelColor(0, 0), QColor(Qt::red));
        QCOMPARE(result.pixelColor(1, 0), QColor(Qt::red));
        QCOMPARE(result.pixelColor(2, 0), QColor(Qt::blue));
        for (auto format : {QImage::Format_ARGB32, QImage::Format_RGBA64}) {
            auto pixels = pattern(3, 2).convertToFormat(format);
            pixels.setPixelColor(1, 0, QColor(0, 123, 255, 51));
            for (int factor : {2, 3, 4}) {
                o.size = pixels.size() * factor;
                const auto enlarged = ix::resample(pixels, o);
                QCOMPARE(enlarged.format(), pixels.format());
                for (int y = 0; y < enlarged.height(); ++y)
                    for (int x = 0; x < enlarged.width(); ++x)
                        QCOMPARE(enlarged.pixelColor(x, y), pixels.pixelColor(x / factor, y / factor));
            }
        }
    }
    void alphaInterpolation() {
        QImage image(2, 1, QImage::Format_ARGB32);
        image.setPixelColor(0, 0, QColor(255, 0, 0, 0));
        image.setPixelColor(1, 0, QColor(0, 0, 255, 255));
        ix::ResizeOptions o;
        o.size = {1, 1};
        o.filter = ix::ResampleFilter::Triangle;
        o.fastDownscale = false;
        auto result = ix::resample(image, o);
        auto c = result.pixelColor(0, 0);
        QVERIFY(c.red() < 2);
        QVERIFY(c.blue() > 250);
        QVERIFY(c.alpha() > 120 && c.alpha() < 135);
    }
    void gammaInterpolation() {
        QImage image(2, 1, QImage::Format_RGB32);
        image.setPixelColor(0, 0, Qt::black);
        image.setPixelColor(1, 0, Qt::white);
        ix::ResizeOptions o;
        o.size = {1, 1};
        o.filter = ix::ResampleFilter::Triangle;
        o.fastDownscale = false;
        auto standard = ix::resample(image, o);
        o.linearLight = true;
        auto linear = ix::resample(image, o);
        QVERIFY(standard.pixelColor(0, 0).red() < 140);
        QVERIFY(linear.pixelColor(0, 0).red() > 180);
    }
    void processingProperties() {
        auto image = pattern();
        auto r = ix::rotate(image, 90);
        QCOMPARE(r.size(), QSize(48, 64));
        QCOMPARE(r.dotsPerMeterX(), image.dotsPerMeterX());
        auto n = ix::negative(ix::negative(image));
        QCOMPARE(n, image);
        auto gray = ix::grayscale(image);
        for (int y = 0; y < gray.height(); ++y)
            for (int x = 0; x < gray.width(); ++x) {
                auto c = gray.pixelColor(x, y);
                QCOMPARE(c.red(), c.green());
                QCOMPARE(c.green(), c.blue());
            }
        auto unchanged = ix::adjustColors(image, {});
        QCOMPARE(unchanged, image);
    }
    void borderCropping() {
        QImage image(10, 10, QImage::Format_RGB32);
        image.fill(Qt::white);
        for (int y = 3; y < 7; ++y)
            for (int x = 2; x < 8; ++x)
                image.setPixelColor(x, y, Qt::red);
        QCOMPARE(ix::autoCropRect(image), QRect(2, 3, 6, 4));
        auto c = ix::canvas(image, 1, 2, 3, 4, Qt::black);
        QCOMPARE(c.size(), QSize(13, 17));
        QCOMPARE(c.pixelColor(0, 0), QColor(Qt::black));
        QCOMPARE(c.pixelColor(3, 6), QColor(Qt::red));
    }
    void letterboxBarsWithCompressionNoiseAreRemoved() {
        // 21:9 movie screenshot: black bars top (rows 0-5) and bottom (34-39),
        // picture area in between. Real encoders do not produce a perfectly
        // uniform bar: the pixels near the picture edge carry ringing/noise
        // (values a few steps above black) from H.264/JPEG compression.
        // With tolerance 0 those noisy rows count as content, the bounding box
        // starts inside the bar and a narrow but clearly visible margin stays
        // behind — exactly the reported symptom. A small tolerance treats the
        // noise as background and removes the bar completely.
        QImage image(64, 40, QImage::Format_RGB32);
        image.fill(Qt::black);
        // Noise only in the three rows adjacent to each picture edge.
        for (int y = 3; y < 6; ++y)
            for (int x = 0; x < 64; ++x) {
                const int v = 1 + (x * 7 + y * 13) % 5;
                image.setPixelColor(x, y, qRgb(v, v, v));
            }
        for (int y = 34; y < 37; ++y)
            for (int x = 0; x < 64; ++x) {
                const int v = 1 + (x * 5 + y * 11) % 5;
                image.setPixelColor(x, y, qRgb(v, v, v));
            }
        for (int y = 6; y < 34; ++y)
            for (int x = 0; x < 64; ++x)
                image.setPixelColor(x, y, qRgb(90, 120, 160));
        // Tolerance 0: the noisy rows become "content" -> box stops inside the bar.
        const auto strict = ix::autoCropRect(image, 0);
        QCOMPARE(strict.top(), 3);
        QCOMPARE(strict.bottom(), 36);
        // The shipped tolerance removes both bars completely.
        const auto tolerant = ix::autoCropRect(image, ix::kAutoCropTolerance);
        QCOMPARE(tolerant.top(), 6);
        QCOMPARE(tolerant.height(), 28);
    }
    void png16AndICC() {
        ix::ImageDocument d;
        d.pixels = QImage(3, 2, QImage::Format_RGBA64);
        d.pixels.fill(QColor::fromRgba64(12345, 23456, 34567, 45678));
        d.pixels.setColorSpace(QColorSpace::DisplayP3);
        d.pixels.setDotsPerMeterX(11811);
        d.pixels.setDotsPerMeterY(11811);
        d.pixels.setText(QStringLiteral("Description"), QStringLiteral("IxView fixture"));
        ix::CodecRegistry registry;
        auto path = dir(QStringLiteral("16bit_Größe_测试.png"));
        QVERIFY2(registry.save(d, path, "png", 95, true).isEmpty(), "PNG save");
        auto read = registry.read(path);
        QVERIFY2(read.ok(), qPrintable(read.error));
        QVERIFY(read.document.pixels.depth() > 32);
        auto a = reinterpret_cast<const QRgba64 *>(d.pixels.constScanLine(0))[0],
             b = reinterpret_cast<const QRgba64 *>(read.document.pixels.constScanLine(0))[0];
        QCOMPARE(a, b);
        QCOMPARE(read.document.pixels.colorSpace(), d.pixels.colorSpace());
        QCOMPARE(read.document.pixels.dotsPerMeterX(), 11811);
        QCOMPARE(read.document.pixels.text(QStringLiteral("Description")), QStringLiteral("IxView fixture"));
    }
    void invalidImages() {
        ix::CodecRegistry registry;
        QVERIFY(!registry.read(dir(QStringLiteral("missing.png"))).ok());
        QFile file(dir(QStringLiteral("bad.png")));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("not an image");
        file.close();
        QVERIFY(!registry.read(file.fileName()).ok());
        QFile ppm(dir(QStringLiteral("huge.ppm")));
        QVERIFY(ppm.open(QIODevice::WriteOnly));
        ppm.write("P6\n100000 100000\n255\n");
        ppm.close();
        QVERIFY(!registry.read(ppm.fileName()).ok());
    }
    void saveDoesNotClobber() {
        ix::CodecRegistry registry;
        QString path = dir(QStringLiteral("protected.invalid"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("original");
        file.close();
        ix::ImageDocument d;
        d.pixels = pattern();
        QVERIFY(!registry.save(d, path, "invalid").isEmpty());
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("original"));
    }
    void exportPolicy() {
        ix::ImageDocument d;
        d.pixels = pattern();
        d.sourceHasExif = true;
        d.pageCount = 2;
        auto losses = ix::CodecRegistry::exportLosses(d, "jpeg");
        QVERIFY(losses.size() >= 2);
        d.pixels.setPixelColor(0, 0, Qt::transparent);
        QVERIFY(!ix::CodecRegistry::exportLosses(d, "bmp").isEmpty());
    }
    void exportWarnsOnlyForRealTransparency() {
        // Format-only alpha (fully opaque ARGB32, as decoded from many PNGs)
        // warns no longer: nothing is lost when flattening it.
        ix::ImageDocument opaque;
        opaque.pixels = pattern();
        QVERIFY(!ix::imageHasRealTransparency(opaque.pixels));
        QVERIFY(ix::CodecRegistry::exportLosses(opaque, "jpeg").isEmpty());
        opaque.pixels.setPixelColor(1, 1, QColor(10, 20, 30, 254));
        QVERIFY(ix::imageHasRealTransparency(opaque.pixels));
        const auto losses = ix::CodecRegistry::exportLosses(opaque, "jpeg").join(QLatin1Char('\n'));
        QVERIFY(losses.contains(QStringLiteral("Alphakanal")));
        // Fully transparent pixels count as real transparency as well.
        opaque.pixels.fill(Qt::transparent);
        QVERIFY(ix::imageHasRealTransparency(opaque.pixels));
        // RGB32 has no alpha channel at all: never warns.
        opaque.pixels = opaque.pixels.convertToFormat(QImage::Format_RGB32);
        QVERIFY(!ix::imageHasRealTransparency(opaque.pixels));
    }
    void grayscale16RetainsEverySampleAcrossEditing() {
        QImage ramp(256, 256, QImage::Format_Grayscale16);
        for (int y = 0; y < 256; ++y) {
            auto *row = reinterpret_cast<quint16 *>(ramp.scanLine(y));
            for (int x = 0; x < 256; ++x)
                row[x] = quint16(y * 256 + x);
        }
        const auto expected = ramp.convertToFormat(QImage::Format_RGBA64);
        ix::ImageDocument document;
        document.pixels = ramp;
        ix::CodecRegistry registry;
        const auto path = dir(QStringLiteral("grayscale16-ramp.png"));
        QVERIFY(registry.save(document, path, "png", 95, false).isEmpty());
        auto decoded = registry.read(path);
        QVERIFY(decoded.ok());
        QCOMPARE(decoded.document.pixels.convertToFormat(QImage::Format_RGBA64), expected);
        QCOMPARE(ix::imageChannelBits(decoded.document.pixels), 16);
        QVERIFY(!ix::CodecRegistry::exportLosses(document, "jpeg").isEmpty());
        ix::ResizeOptions resize;
        resize.size = ramp.size();
        resize.filter = ix::ResampleFilter::Lanczos;
        const auto identity = [](const QImage &input) { return input; };
        std::atomic_bool cancel = false;
        ix::PipelineProfile profile;
        profile.steps = {{QStringLiteral("watermark"), {{QStringLiteral("text"), QStringLiteral("Test")},
                           {QStringLiteral("opacity"), 0.0}}},
                         {QStringLiteral("export"), {{QStringLiteral("format"), QStringLiteral("png")}}}};
        QVERIFY2(profile.validate().isEmpty(), qPrintable(profile.validate()));
        const auto unchanged = ix::BatchPipeline::transform(document, profile, cancel);
        QVERIFY(!unchanged.modified);
        QCOMPARE(unchanged.pixels.cacheKey(), document.pixels.cacheKey());
        profile.steps.removeFirst();
        document.modified = true;
        QVERIFY(ix::BatchPipeline::transform(document, profile, cancel).modified);
        const QList<QImage> results{
            ix::adjustColors(ramp, {}), ix::resample(ramp, resize),
            ix::applySelectionEffect(ramp, {30, 20, 90, 70}, false, identity),
            ix::applySelectionEffect(ramp, {30, 20, 90, 70}, true, identity),
            ix::canvas(ramp, 0, 0, 0, 0, Qt::black),
            unchanged.pixels};
        for (const auto &result : results)
            QCOMPARE(result.convertToFormat(QImage::Format_RGBA64), expected);
        for (bool fast : {false, true}) {
            ix::RotationOptions rotation;
            rotation.angle = 90;
            rotation.fastMethod = fast;
            const auto rotated = ix::rotateImage(ramp, rotation).pixels.convertToFormat(QImage::Format_RGBA64);
            QCOMPARE(rotated, expected.transformed(QTransform().rotate(90)));
        }
        const QRect selection(30, 20, 90, 70);
        const auto changed = ix::applySelectionEffect(ramp, selection, false,
            [](const QImage &input) { return ix::negative(input); }).convertToFormat(QImage::Format_RGBA64);
        for (int y = 0; y < 256; ++y)
            for (int x = 0; x < 256; ++x) {
                const auto value = changed.pixelColor(x, y).rgba64().red();
                QCOMPARE(value, quint16(selection.contains(x, y) ? 65535 - (y * 256 + x) : y * 256 + x));
            }
        QImage hdr(4, 2, QImage::Format_RGBA32FPx4);
        hdr.fill(Qt::white);
        auto *samples = reinterpret_cast<float *>(hdr.scanLine(0));
        samples[0] = 2.5f;
        samples[1] = -.125f;
        QCOMPARE(ix::applySelectionEffect(hdr, {0, 0, 2, 1}, false, identity), hdr);
        QCOMPARE(ix::canvas(hdr, 0, 0, 0, 0, Qt::transparent), hdr);
    }
    void editedAnimationResumeHonorsSavePolicy() {
        const auto previousAsk = QSettings().value(QStringLiteral("navigation/askToSave"));
        auto restore = qScopeGuard([previousAsk] {
            QSettings().setValue(QStringLiteral("navigation/askToSave"), previousAsk);
        });
        QSettings().setValue(QStringLiteral("navigation/askToSave"), true);
        const auto path = dir(QStringLiteral("resume-edited.png"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(ix::test::apngFixture(2, {4, 4}, 1000));
        file.close();
        ix::MainWindow window;
        window.openPath(path);
        QTRY_VERIFY(!window.document().empty() && !window.isBusy());
        auto *timer = window.findChild<QTimer *>(QStringLiteral("animationTimer"));
        QVERIFY(timer);
        QVERIFY(timer->isActive());
        window.dispatch(QStringLiteral("animation"));
        window.dispatch(QStringLiteral("negativeAll"));
        QTRY_VERIFY(window.document().modified && !window.isBusy());
        const auto edited = window.document().pixels;
        const auto page = window.document().page;
        int questions = 0;
        QTimer::singleShot(0, &window, [&] {
            auto *message = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            QVERIFY(message);
            ++questions;
            message->button(QMessageBox::Cancel)->click();
        });
        window.dispatch(QStringLiteral("animation"));
        QCOMPARE(questions, 1);
        QCOMPARE(window.document().pixels, edited);
        QCOMPARE(window.document().page, page);
        QVERIFY(window.document().modified);
        QVERIFY(window.findChild<QAction *>(QStringLiteral("undo"))->isEnabled());
        QVERIFY(!timer->isActive());
        QTimer::singleShot(0, &window, [&] {
            auto *message = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            QVERIFY(message);
            ++questions;
            message->button(QMessageBox::Discard)->click();
        });
        window.dispatch(QStringLiteral("animation"));
        QCOMPARE(questions, 2);
        QVERIFY(timer->isActive());
        QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection);
        QTRY_VERIFY(!window.document().modified && !window.isBusy());
        QCOMPARE(window.document().page, 1);
        QVERIFY(!window.findChild<QAction *>(QStringLiteral("undo"))->isEnabled());
        window.dispatch(QStringLiteral("animation"));
        window.dispatch(QStringLiteral("sharpenDisplay"));
        QTRY_VERIFY(!window.isBusy());
        QVERIFY(!timer->isActive());
        const auto once = dir(QStringLiteral("replay-once.png"));
        QFile oneShot(once);
        QVERIFY(oneShot.open(QIODevice::WriteOnly));
        oneShot.write(ix::test::apngFixture(2, {4, 4}, 1000, 1));
        oneShot.close();
        window.openPath(once);
        QTRY_VERIFY(window.document().path == once && !window.isBusy());
        QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection);
        QTRY_VERIFY(window.document().page == 1 && !window.isBusy());
        QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection);
        QVERIFY(!timer->isActive());
        window.dispatch(QStringLiteral("animation"));
        QTRY_VERIFY(window.document().page == 0 && !window.isBusy());
        QVERIFY(timer->isActive());
        window.dispatch(QStringLiteral("animation"));
    }
    void activeDocumentReloadsAfterPipeline() {
        const auto path = dir(QStringLiteral("active-undo.png"));
        const auto staged = dir(QStringLiteral("active-stage.png"));
        const auto input = dir(QStringLiteral("active-input.png"));
        const auto root = dir(QStringLiteral("active-journal"));
        QImage original(32, 24, QImage::Format_RGB32), replacement(16, 12, QImage::Format_RGB32);
        original.fill(Qt::red);
        replacement.fill(Qt::blue);
        QVERIFY(original.save(path));
        QVERIFY(replacement.save(staged));
        QVERIFY(replacement.save(input));
        ix::MainWindow window(nullptr, root);
        window.openPath(path);
        QTRY_COMPARE(window.document().pixels, original);
        QVERIFY(!window.findChild<QAction *>(QStringLiteral("fileUndo")));
        QVERIFY(reviewedOverwrite(window, input, path));
        QTRY_COMPARE(window.document().pixels, replacement);
        QVERIFY(!window.document().modified);
        QVERIFY(!window.findChild<QAction *>(QStringLiteral("undo"))->isEnabled());
        QCOMPARE(window.document().sourceRevision, ix::imageFileKey(path));
    }
    void dirtyDocumentSurvivesPipelineReplacement() {
        const auto path = dir(QStringLiteral("dirty-active.png")), input = dir(QStringLiteral("dirty-input.png"));
        const auto root = dir(QStringLiteral("dirty-journal"));
        QImage original(32, 24, QImage::Format_RGB32), replacement(16, 12, QImage::Format_RGB32);
        original.fill(Qt::red);
        replacement.fill(Qt::blue);
        QVERIFY(original.save(path));
        QVERIFY(replacement.save(input));
        ix::MainWindow window(nullptr, root);
        window.openPath(path);
        QTRY_COMPARE(window.document().pixels, original);
        window.dispatch(QStringLiteral("negativeAll"));
        QTRY_VERIFY(window.document().modified);
        const auto edited = window.document().pixels;
        int warnings = 0;
        QTimer acknowledge;
        connect(&acknowledge, &QTimer::timeout, &window, [&] {
            if (auto *message = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                ++warnings;
                if (auto *ok = message->button(QMessageBox::Ok))
                    ok->click();
                else
                    message->reject();
            }
        });
        acknowledge.start(10);
        QVERIFY(reviewedOverwrite(window, input, path));
        QCOMPARE(warnings, 1);
        QCOMPARE(window.document().pixels, edited);
        QVERIFY(window.document().modified);
        window.dispatch(QStringLiteral("undo"));
        QTRY_VERIFY(!window.isBusy());
        QCOMPARE(window.document().pixels, original);
        QVERIFY(window.document().modified); // Original pixels are now a local edit over the blue file.
        QCOMPARE(QImage(path), replacement);
        QCOMPARE(window.document().pixels, original);
        QVERIFY(window.document().modified);
        QCOMPARE(warnings, 1);
        acknowledge.stop();
    }
    void undoRedoDisplayRunsInWorker() {
        QSettings settings;
        const auto previous = settings.value(QStringLiteral("view/sharpenDisplay"));
        auto restore = qScopeGuard([previous] { QSettings().setValue(QStringLiteral("view/sharpenDisplay"), previous); });
        settings.setValue(QStringLiteral("view/sharpenDisplay"), true);
        const auto path = dir(QStringLiteral("history-worker.png"));
        const auto original = pattern(800, 600);
        QVERIFY(original.save(path));
        ix::MainWindow window;
        window.openPath(path);
        auto *options = window.findChild<QAction *>(QStringLiteral("settings"));
        QTRY_VERIFY(!window.document().empty() && !window.isBusy());
        window.dispatch(QStringLiteral("negativeAll"));
        QTRY_VERIFY(window.document().modified && !window.isBusy());
        const auto edited = window.document().pixels;
        window.dispatch(QStringLiteral("undo"));
        QVERIFY(!options->isEnabled());
        QCOMPARE(window.document().pixels, edited); // No history commit until worker completion.
        bool heartbeat = false;
        QTimer::singleShot(0, &window, [&] { heartbeat = true; });
        QTRY_VERIFY(heartbeat);
        QTRY_VERIFY(options->isEnabled());
        QCOMPARE(window.document().pixels, original);
        window.dispatch(QStringLiteral("redo"));
        QVERIFY(!options->isEnabled());
        QCOMPARE(window.document().pixels, original);
        QTRY_VERIFY(options->isEnabled());
        QCOMPARE(window.document().pixels, edited);
    }
    void apngSessionsAdvanceLinearlyAndInvalidate() {
        const auto restore = qScopeGuard([] { ix::ImageLoadCache::configure(192, 16, true); ix::ImageLoadCache::clear(); });
        ix::CodecRegistry registry;
        for (int budget : {0, 16, 192}) {
            ix::ImageLoadCache::configure(budget, 16, true);
            for (int count : {20, 40, 80}) {
                const auto path = dir(QStringLiteral("session-%1-%2.png").arg(budget).arg(count));
                QFile file(path);
                QVERIFY(file.open(QIODevice::WriteOnly));
                file.write(ix::test::apngFixture(count));
                file.close();
                ix::ImageLoadCache::clear();
                const auto before = ix::ApngCodec::cacheStats();
                QImage first;
                for (int page = 0; page < count; ++page) {
                    const auto frame = ix::ImageLoadCache::read(registry, path, page);
                    QVERIFY2(frame.ok(), qPrintable(frame.error));
                    QCOMPARE(frame.document.pixels.pixelColor(0, 0),
                        QColor((page * 41 + 17) % 256, (page * 13 + 34) % 256, (page * 7 + 51) % 256));
                    if (page == 0)
                        first = frame.document.pixels;
                }
                const auto after = ix::ApngCodec::cacheStats();
                QCOMPARE(after.filesParsed - before.filesParsed, quint64(1));
                QCOMPARE(after.framesComposited - before.framesComposited, quint64(count));
                QVERIFY(after.retainedBytes <= after.budgetBytes);
                QCOMPARE(first.pixelColor(0, 0), QColor(17, 34, 51));
                const auto backward = registry.read(path, 4);
                QVERIFY(backward.ok());
                QCOMPARE(backward.document.pixels.pixelColor(0, 0), QColor(181, 86, 79));
                QCOMPARE(ix::ApngCodec::cacheStats().framesComposited - after.framesComposited, quint64(5));
                const auto stamp = QFileInfo(path).lastModified();
                QVERIFY(file.open(QIODevice::WriteOnly));
                // Rewrite with a different frame size while restoring the
                // mtime. Size is part of the revision on every platform, so the
                // invalidation below does not depend on ctime — which macOS
                // deliberately leaves out of imageFileKey (see file_revision.cpp).
                file.write(ix::test::apngFixture(count, {96, 96}, 1, 1));
                QVERIFY(file.setFileTime(stamp, QFileDevice::FileModificationTime));
                file.close();
                const auto changed = ix::ImageLoadCache::read(registry, path);
                QVERIFY(changed.ok());
                QCOMPARE(changed.document.loopCount, 0);
                QCOMPARE(ix::ApngCodec::cacheStats().filesParsed - after.filesParsed, quint64(1));
            }
        }
        ix::ImageLoadCache::clear();
        QCOMPARE(ix::ApngCodec::cacheStats().retainedBytes, qint64(0));
        const auto retainedPath = dir(QStringLiteral("retained-session.png"));
        QFile retainedFile(retainedPath);
        QVERIFY(retainedFile.open(QIODevice::WriteOnly));
        retainedFile.write(ix::test::apngFixture(3)); retainedFile.close();
        QVERIFY(registry.read(retainedPath, 0).ok());
        const auto retainedStats = ix::ApngCodec::cacheStats();
        ix::ImageLoadCache::invalidate({dir(QStringLiteral("unrelated-file.png"))});
        QVERIFY(registry.read(retainedPath, 1).ok());
        QCOMPARE(ix::ApngCodec::cacheStats().filesParsed, retainedStats.filesParsed);
        ix::ImageLoadCache::invalidate({retainedPath});
        QCOMPARE(ix::ApngCodec::cacheStats().retainedBytes, qint64(0));
        QVERIFY(registry.read(retainedPath, 2).ok());
        QCOMPARE(ix::ApngCodec::cacheStats().filesParsed, retainedStats.filesParsed + 1);
        const auto large = dir(QStringLiteral("session-over-budget.png"));
        QFile file(large);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(ix::test::apngFixture(1, {4096, 4096}));
        file.close();
        auto oversized = registry.read(large);
        QVERIFY2(oversized.ok(), qPrintable(oversized.error));
        QCOMPARE(oversized.document.pixels.size(), QSize(4096, 4096));
        QCOMPARE(ix::ApngCodec::cacheStats().retainedBytes, qint64(0));
    }
    void animationFrames() {
        QFile file(dir(QStringLiteral("two.gif")));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(gif());
        file.close();
        ix::CodecRegistry registry;
        auto first = registry.read(file.fileName());
        auto second = registry.read(file.fileName(), 1);
        QVERIFY2(first.ok(), qPrintable(first.error));
        QVERIFY2(second.ok(), qPrintable(second.error));
        QCOMPARE(first.document.pageCount, 2);
        QVERIFY(first.document.animated);
        QCOMPARE(first.document.pixels.pixelColor(0, 0).red(), 0);
        QCOMPARE(second.document.pixels.pixelColor(0, 0).red(), 255);
        QVERIFY(!registry.read(file.fileName(), 2).ok());
    }
    void gifPlaybackPreservesFramesAndClosesDuringDecode() {
        const auto path = dir(QStringLiteral("playback.gif"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        auto data = gif();
        data.replace(QByteArray::fromHex("21f904000a00"), QByteArray::fromHex("21f90400f401"));
        QCOMPARE(file.write(data), data.size());
        file.close();
        ix::CodecRegistry registry;
        auto current = ix::loadImage(registry, {path}).document;
        ix::GifPlayback playback;
        std::atomic_bool cancel{false};
        for (int page : {1, 0, 1}) {
            const auto frame = playback.readFrame(current, {path, page}, cancel);
            QVERIFY(frame.has_value());
            const auto reference = registry.read(path, page);
            QCOMPARE(frame->document.pixels, reference.document.pixels);
            QCOMPARE(frame->document.delayMs, reference.document.delayMs);
            QCOMPARE(frame->document.loopCount, reference.document.loopCount);
            current = frame->document;
        }
        ix::MainWindow window;
        window.show();
        window.openPath(path);
        QTRY_VERIFY(window.document().animated && !window.isBusy());
        auto *timer = window.findChild<QTimer *>(QStringLiteral("animationTimer"));
        QVERIFY(timer && timer->isActive());
        QCOMPARE(timer->timerType(), Qt::PreciseTimer);
        window.showMinimized();
        QTRY_VERIFY(!timer->isActive());
        window.showNormal();
        QTRY_VERIFY(timer->isActive());
        auto *view = window.findChild<ix::ImageView *>();
        QVERIFY(view);
        view->setZoom(3.0);
        const auto zoom = view->zoom();
        view->setSelection(QRect(0, 0, 1, 1));
        timer->stop();
        QVERIFY(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection));
        QVERIFY(!window.isBusy());
        QTRY_COMPARE(window.document().page, 1);
        QCOMPARE(view->zoom(), zoom);
        QCOMPARE(view->selection(), QRect(0, 0, 1, 1));
        window.dispatch(QStringLiteral("animation"));
        QVERIFY(!timer->isActive());
        QTest::qWait(150);
        QCOMPARE(window.document().page, 1);
        window.dispatch(QStringLiteral("animation"));
        QVERIFY(timer->isActive());
        timer->stop();
        QVERIFY(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection));
        QTRY_COMPARE(window.document().page, 0);
        QVERIFY(!window.isBusy());
        QVERIFY(window.close());
        QVERIFY(!timer->isActive());
        QTRY_VERIFY(QFile::remove(path) || !QFile::exists(path));
        QVERIFY(!playback.readFrame(current, {path, 0}, cancel));
    }
    void gifFinitePlaybackAndNavigation() {
        QTemporaryDir files;
        const auto path = files.filePath(QStringLiteral("finite.gif"));
        auto data = gif();
        data.replace(QByteArray::fromHex("21ff0b4e45545343415045322e300301000000"), QByteArray());
        data.replace(QByteArray::fromHex("21f904000a00"), QByteArray::fromHex("21f90400f401"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(data), data.size());
        file.close();
        ix::MainWindow window;
        window.show();
        window.openPath(path);
        QTRY_VERIFY(window.document().animated && !window.isBusy());
        QCOMPARE(window.document().loopCount, 0);
        auto *timer = window.findChild<QTimer *>(QStringLiteral("animationTimer"));
        QVERIFY(timer && timer->isActive());
        timer->stop();
        QVERIFY(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection));
        QTRY_COMPARE(window.document().page, 1);
        QVERIFY(timer->isActive());
        timer->stop();
        QVERIFY(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection));
        QVERIFY(!timer->isActive());
        QCOMPARE(window.document().page, 1);
        window.dispatch(QStringLiteral("animation"));
        QTRY_VERIFY(!window.isBusy() && timer->isActive() && window.document().page == 0);
        const auto other = files.filePath(QStringLiteral("other.png"));
        QVERIFY(pattern(40, 30).save(other));
        window.openPath(other);
        QTRY_VERIFY(!window.isBusy() && window.document().path == other);
        QVERIFY(!timer->isActive());
        QCOMPARE(window.document().pixels.size(), QSize(40, 30));
    }
#ifdef IX_TEST_ARCHIVE
    void imageArchivePagesAndPreview_data() {
        QTest::addColumn<QString>("extension");
        QTest::newRow("ZIP") << QStringLiteral("zip");
        QTest::newRow("CBZ") << QStringLiteral("cbz");
    }
    void imageArchivePagesAndPreview() {
        QFETCH(QString, extension);
        QTemporaryDir files;
        QVERIFY(files.isValid());
        const auto path = files.filePath(QStringLiteral("images.") + extension);
        auto first = pattern(60, 30), second = pattern(40, 80), third = pattern(90, 40);
        const auto png = [](const QImage &image) {
            QByteArray bytes; QBuffer buffer(&bytes); buffer.open(QIODevice::WriteOnly);
            if (!image.save(&buffer, "PNG")) return QByteArray();
            return bytes;
        };
        KZip archive(path);
        QVERIFY(archive.open(QIODevice::WriteOnly));
        QVERIFY(archive.writeFile(QStringLiteral("pages/10.png"), png(third)));
        QVERIFY(archive.writeFile(QStringLiteral("pages/2.png"), png(second)));
        QVERIFY(archive.writeFile(QStringLiteral("pages/1.png"), png(first)));
        QVERIFY(archive.writeFile(QStringLiteral("__MACOSX/preview.png"), png(third)));
        QVERIFY(archive.writeFile(QStringLiteral(".hidden.png"), png(third)));
        QVERIFY(archive.writeFile(QStringLiteral("notes.txt"), QByteArray("not a page")));
        QVERIFY(archive.close());
        const auto revision = ix::sha256File(path);
        ix::CodecRegistry registry;
        QVERIFY(registry.extensions().contains(extension));
        QVERIFY(registry.openFilter().contains(QStringLiteral("*.") + extension));
        QVERIFY(!ix::CodecRegistry::canWrite(extension.toLatin1()));
        for (int page : {0, 2, 1, 0}) {
            const auto result = registry.read(path, page);
            QVERIFY2(result.ok(), qPrintable(result.error));
            QCOMPARE(result.document.pageCount, 3);
            QCOMPARE(result.document.page, page);
            QVERIFY(!result.document.animated);
            QCOMPARE(result.document.format, extension.toLatin1());
            QCOMPARE(result.document.pixels, (page == 0 ? first : page == 1 ? second : third));
            QCOMPARE(result.document.text.value(QStringLiteral("ArchiveEntry")),
                     QStringLiteral("pages/%1.png").arg(page == 2 ? 10 : page + 1));
        }
        QVERIFY(!registry.read(path, -1).ok());
        QVERIFY(!registry.read(path, 3).ok());
        const auto preview = ix::loadPreview(path, QSize(24, 24));
        QCOMPARE(preview.size(), QSize(24, 12));
        const auto output = files.filePath(QStringLiteral("page.png"));
        const auto read = registry.read(path, 1);
        QVERIFY(registry.save(read.document, output, "png", 95, true).isEmpty());
        QCOMPARE(registry.read(output).document.pixels, second);
        QCOMPARE(ix::sha256File(path), revision);
        // Exercise the existing page controls and asynchronous viewer load.
        ix::MainWindow window;
        window.show(); window.openPath(path);
        QTRY_VERIFY_WITH_TIMEOUT(!window.isBusy() && !window.document().empty(), 15000);
        QCOMPARE(window.document().pageCount, 3);
        auto *next = window.findChild<QAction *>(QStringLiteral("nextPage"));
        auto *previous = window.findChild<QAction *>(QStringLiteral("previousPage"));
        QVERIFY(next && previous && next->isEnabled() && !previous->isEnabled());
        next->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(!window.isBusy() && window.document().page == 1, 15000);
        QCOMPARE(window.document().pixels, second);
        previous->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(!window.isBusy() && window.document().page == 0, 15000);
        QCOMPARE(window.document().pixels, first);
    }
    void imageArchiveRejectsInvalidContainers_data() {
        QTest::addColumn<QString>("variant");
        for (const auto &name : {"empty", "text-only", "nested", "bad-image", "truncated",
                                 "encrypted", "oversized", "too-many", "traversal", "zip64"})
            QTest::newRow(name) << QString::fromLatin1(name);
    }
    void imageArchiveRejectsInvalidContainers() {
        QFETCH(QString, variant);
        QTemporaryDir files;
        QVERIFY(files.isValid());
        const auto path = files.filePath(QStringLiteral("invalid.cbz"));
        KZip archive(path);
        QVERIFY(archive.open(QIODevice::WriteOnly));
        QByteArray pixels; QBuffer buffer(&pixels); buffer.open(QIODevice::WriteOnly);
        QVERIFY(pattern().save(&buffer, "PNG"));
        if (variant == QStringLiteral("text-only"))
            QVERIFY(archive.writeFile(QStringLiteral("notes.txt"), QByteArray("notes")));
        else if (variant == QStringLiteral("nested"))
            QVERIFY(archive.writeFile(QStringLiteral("inner.cbz"), pixels));
        else if (variant != QStringLiteral("empty"))
            QVERIFY(archive.writeFile(QStringLiteral("1.png"), variant == QStringLiteral("bad-image") ? QByteArray("garbage") : pixels));
        QVERIFY(archive.close());
        QFile file(path); QVERIFY(file.open(QIODevice::ReadWrite));
        auto data = file.readAll();
        const auto central = data.indexOf(QByteArray("PK\1\2", 4));
        const auto end = data.lastIndexOf(QByteArray("PK\5\6", 4));
        if (variant == QStringLiteral("truncated")) data.chop(10);
        if (variant == QStringLiteral("encrypted")) data[central + 8] = char(1);
        if (variant == QStringLiteral("oversized"))
            qToLittleEndian<quint32>(512 * 1024 * 1024, data.data() + central + 24);
        if (variant == QStringLiteral("too-many")) {
            qToLittleEndian<quint16>(10001, data.data() + end + 8);
            qToLittleEndian<quint16>(10001, data.data() + end + 10);
        }
        if (variant == QStringLiteral("traversal")) data.replace(central + 46, 5, "../xx");
        if (variant == QStringLiteral("zip64")) qToLittleEndian<quint32>(0xffffffff, data.data() + end + 16);
        QVERIFY(file.resize(0)); QCOMPARE(file.write(data), data.size()); file.close();
        const auto result = ix::CodecRegistry().read(path);
        QVERIFY(!result.ok());
        QVERIFY(!result.error.isEmpty());
        QVERIFY(ix::loadPreview(path, QSize(32, 32)).isNull());
        QCOMPARE(QDir(files.path()).entryList(QDir::Files), QStringList{QStringLiteral("invalid.cbz")});
    }
#endif
    void tiffPages() {
        auto path = dir(QStringLiteral("pages.tiff"));
        auto *tiff = TIFFOpen(QFile::encodeName(path).constData(), "w");
        QVERIFY(tiff);
        for (int page = 0; page < 2; ++page) {
            TIFFSetField(tiff, TIFFTAG_IMAGEWIDTH, 2);
            TIFFSetField(tiff, TIFFTAG_IMAGELENGTH, 1);
            TIFFSetField(tiff, TIFFTAG_SAMPLESPERPIXEL, 3);
            TIFFSetField(tiff, TIFFTAG_BITSPERSAMPLE, 8);
            TIFFSetField(tiff, TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT);
            TIFFSetField(tiff, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
            TIFFSetField(tiff, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
            unsigned char pixels[6] = {0, 0, 0, 0, 0, 0};
            pixels[page] = 255;
            pixels[3 + page] = 255;
            QVERIFY(TIFFWriteScanline(tiff, pixels, 0, 0) >= 0);
            QVERIFY(TIFFWriteDirectory(tiff));
        }
        TIFFClose(tiff);
        QFile::copy(path, QStringLiteral(IX_TEST_OUTPUT "/multipage.tiff"));
        ix::CodecRegistry registry;
        auto first = registry.read(path), second = registry.read(path, 1);
        QVERIFY2(first.ok(), qPrintable(first.error));
        QVERIFY2(second.ok(), qPrintable(second.error));
        QCOMPARE(first.document.pageCount, 2);
        QVERIFY(!first.document.animated);
        QCOMPARE(first.document.pixels.pixelColor(0, 0), QColor(Qt::red));
        QCOMPARE(second.document.pixels.pixelColor(0, 0), QColor(Qt::green));
    }
    void apngChunkIntegrityAndRecovery_data() {
        QTest::addColumn<int>("damage");
        QTest::newRow("valid-all-byte-values") << 0;
        QTest::newRow("corrupt-data") << 1;
        QTest::newRow("corrupt-checksum") << 2;
    }
    void apngChunkIntegrityAndRecovery() {
        QFETCH(int, damage);
        QByteArray payload;
        for (int i = 0; i < 4096; ++i) payload.append(char(i % 256));
        const QByteArray type("raNd"); // Private ancillary PNG chunk, ignored by the pixel decoder.
        quint32 crc = 0xffffffff;
        for (auto byte : type + payload) {
            crc ^= quint8(byte);
            for (int bit = 0; bit < 8; ++bit)
                crc = (crc >> 1) ^ (0xedb88320 & quint32(-qint32(crc & 1)));
        }
        QByteArray extra(4, 0);
        qToBigEndian(quint32(payload.size()), reinterpret_cast<uchar *>(extra.data()));
        extra += type; extra += payload;
        QByteArray checksum(4, 0);
        qToBigEndian(~crc, reinterpret_cast<uchar *>(checksum.data())); extra += checksum;
        auto valid = ix::test::apngFixture(2, {3, 2});
        valid.insert(33, extra); // After the complete IHDR chunk.
        auto bytes = valid;
        if (damage == 1) bytes[33 + 8 + 123] = char(bytes.at(33 + 8 + 123) ^ 1);
        if (damage == 2) bytes[33 + extra.size() - 1] = char(bytes.at(33 + extra.size() - 1) ^ 1);
        QFile file(dir(QStringLiteral("crc-%1.apng").arg(damage)));
        QVERIFY(file.open(QIODevice::WriteOnly)); QCOMPARE(file.write(bytes), qint64(bytes.size())); file.close();
        ix::ApngCodec codec;
        const auto decoded = codec.read(file.fileName(), 0);
        QCOMPARE(decoded.ok(), damage == 0);
        if (damage) QVERIFY(decoded.error.contains(QStringLiteral("CRC")));
        QVERIFY(file.open(QIODevice::WriteOnly)); QCOMPARE(file.write(valid), qint64(valid.size())); file.close();
        const auto recovered = codec.read(file.fileName(), 1);
        QVERIFY2(recovered.ok(), qPrintable(recovered.error));
        QCOMPARE(recovered.document.pixels.size(), QSize(3, 2));
        QCOMPARE(recovered.document.pixels.pixelColor(2, 1), QColor(58, 47, 58, 255));
    }
    void apngComposition() {
        auto be32 = [](quint32 value) {
            QByteArray data(4, Qt::Uninitialized);
            qToBigEndian(value, reinterpret_cast<uchar *>(data.data()));
            return data;
        };
        auto crc = [](QByteArray data) {
            quint32 c = 0xffffffff;
            for (auto b : data) {
                c ^= quint8(b);
                for (int n = 0; n < 8; ++n)
                    c = (c >> 1) ^ (0xedb88320 & quint32(-qint32(c & 1)));
            }
            return ~c;
        };
        auto chunk = [&](QByteArray type, QByteArray data) {
            return be32(quint32(data.size())) + type + data + be32(crc(type + data));
        };
        QByteArray png = QByteArray::fromHex("89504e470d0a1a0a");
        png += chunk("IHDR", be32(3) + be32(1) + QByteArray::fromHex("0806000000"));
        png += chunk("acTL", be32(4) + be32(0));
        quint32 sequence = 0;
        auto frame = [&](int x, int width, int disposal, int blend, QByteArray rgba, bool first) {
            QByteArray control = be32(sequence++) + be32(width) + be32(1) + be32(x) + be32(0) +
                                 QByteArray::fromHex("0001000a") + char(disposal) + char(blend);
            png += chunk("fcTL", control);
            auto compressed = qCompress(QByteArray(1, 0) + rgba).mid(4);
            png += first ? chunk("IDAT", compressed) : chunk("fdAT", be32(sequence++) + compressed);
        };
        frame(0, 3, 0, 0, QByteArray::fromHex("ff0000ffff0000ffff0000ff"), true);
        frame(1, 1, 2, 0, QByteArray::fromHex("0000ffff"), false);
        frame(0, 1, 1, 0, QByteArray::fromHex("00ff00ff"), false);
        frame(2, 1, 0, 1, QByteArray::fromHex("ffffff80"), false);
        png += chunk("IEND", {});
        QFile file(dir(QStringLiteral("animation.png")));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(png);
        file.close();
        ix::CodecRegistry registry;
        auto second = registry.read(file.fileName(), 1);
        QVERIFY2(second.ok(), qPrintable(second.error));
        QCOMPARE(second.document.pageCount, 4);
        QCOMPARE(second.document.pixels.pixelColor(1, 0), QColor(Qt::blue));
        auto third = registry.read(file.fileName(), 2);
        QVERIFY(third.ok());
        QCOMPARE(third.document.pixels.pixelColor(0, 0), QColor(Qt::green));
        QCOMPARE(third.document.pixels.pixelColor(1, 0), QColor(Qt::red));
        auto fourth = registry.read(file.fileName(), 3);
        QVERIFY(fourth.ok());
        QCOMPARE(fourth.document.pixels.pixelColor(0, 0).alpha(), 0);
        QVERIFY(fourth.document.pixels.pixelColor(2, 0).green() > 120);
        QCOMPARE(fourth.document.loopCount, -1);
        QCOMPARE(fourth.document.delayMs, 100);
        QVERIFY(file.open(QIODevice::WriteOnly));
        png[png.size() - 1] = char(png.back() ^ 1);
        file.write(png);
        file.close();
        // This assertion tests CRC parsing, independently of filesystem timestamp
        // granularity. Session invalidation has its own rewrite regression test.
        ix::ApngCodec::clearSession();
        QVERIFY(!registry.read(file.fileName()).ok());
    }
    void psd() {
        if (!QImageReader::supportedImageFormats().contains("psd"))
            QSKIP("Optional PSD plugin not installed in this platform build");
        QByteArray psd = QByteArray::fromHex(
            "38425053000100000000000000030000000100000002000800030000000000000000000000000000ff0000ff0000");
        QFile file(dir(QStringLiteral("fixture.psd")));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(psd);
        file.close();
        ix::CodecRegistry registry;
        auto image = registry.read(file.fileName());
        QVERIFY2(image.ok(), qPrintable(image.error));
        QCOMPARE(image.document.pixels.size(), QSize(2, 1));
        QCOMPARE(image.document.pixels.pixelColor(0, 0), QColor(Qt::red));
        QCOMPARE(image.document.pixels.pixelColor(1, 0), QColor(Qt::green));
        // Exercise the shipped handler's composite-image path beyond one RGB8
        // sample. The independent fixtures contain planar, big-endian channels.
        for (const int depth : {8, 16}) {
            for (const bool rle : {false, true}) {
                QByteArray fixture;
                QDataStream stream(&fixture, QIODevice::WriteOnly);
                stream.writeRawData("8BPS", 4);
                stream << quint16(1);
                stream.writeRawData("\0\0\0\0\0\0", 6);
                stream << quint16(3) << quint32(1) << quint32(2) << quint16(depth) << quint16(3);
                stream << quint32(0) << quint32(0) << quint32(0) << quint16(rle ? 1 : 0);
                const quint16 channels[3][2]{{0x1234, 0xabcd}, {0x4567, 0x789a}, {0xdef0, 0x2345}};
                if (rle)
                    for (int c = 0; c < 3; ++c)
                        stream << quint16(1 + 2 * depth / 8);
                for (const auto &channel : channels) {
                    if (rle)
                        stream << quint8(2 * depth / 8 - 1); // one PackBits literal run
                    for (const auto sample : channel) {
                        if (depth == 16)
                            stream << sample;
                        else
                            stream << quint8(sample >> 8);
                    }
                }
                QFile variant(dir(QStringLiteral("composite-%1-%2.psd").arg(depth).arg(rle)));
                QVERIFY(variant.open(QIODevice::WriteOnly));
                QCOMPARE(variant.write(fixture), fixture.size());
                variant.close();
                const auto decoded = registry.read(variant.fileName());
                QVERIFY2(decoded.ok(), qPrintable(decoded.error));
                QCOMPARE(decoded.document.pixels.size(), QSize(2, 1));
                for (int x = 0; x < 2; ++x) {
                    const auto color = decoded.document.pixels.pixelColor(x, 0).rgba64();
                    const auto expected = [depth](quint16 v) { return depth == 16 ? v : quint16((v >> 8) * 257); };
                    QCOMPARE(color.red(), expected(channels[0][x]));
                    QCOMPARE(color.green(), expected(channels[1][x]));
                    QCOMPARE(color.blue(), expected(channels[2][x]));
                }
                // Incomplete composite data must not produce a successful load.
                QVERIFY(variant.open(QIODevice::WriteOnly));
                QCOMPARE(variant.write(fixture.left(fixture.size() - 2)), fixture.size() - 2);
                variant.close();
                QVERIFY(!registry.read(variant.fileName()).ok());
            }
        }
    }
    void svg() {
        ix::CodecRegistry registry;
        QFile svg(dir(QStringLiteral("fixture.svg")));
        QVERIFY(svg.open(QIODevice::WriteOnly));
        svg.write("<svg xmlns='http://www.w3.org/2000/svg' width='20' height='10'><rect width='20' "
                  "height='10' fill='red'/></svg>");
        svg.close();
        auto rendered = registry.read(svg.fileName());
        QVERIFY(rendered.ok());
        QCOMPARE(rendered.document.pixels.size(), QSize(20, 10));
    }
    void batchSafety() {
        QCOMPARE(ix::BatchProcessor::outputName(QStringLiteral("Foto#2.jpg"), QStringLiteral("{name}_###"),
                                                7, "jpg"), QStringLiteral("Foto#2_007.jpg"));
        QCOMPARE(ix::BatchProcessor::outputName(QStringLiteral("Foto##.jpg"), QStringLiteral("{name}"),
                                                7, "jpg"), QStringLiteral("Foto##.jpg"));
        QCOMPARE(ix::BatchProcessor::outputName(QStringLiteral("scan"), QStringLiteral("{name}_#"), 2, ""),
                 QStringLiteral("scan_2"));
        QCOMPARE(ix::BatchProcessor::outputName(QStringLiteral("scan.画像"), QStringLiteral("{name}_#"), 2, u"画像"),
                 QStringLiteral("scan_2.画像"));
        QVERIFY(ix::BatchProcessor::outputName(QStringLiteral("photo.jpg"), QStringLiteral("{name}_####"), 12,
                                               "png") == QStringLiteral("photo_0012.png"));
        for (const auto &name : {QStringLiteral("../bad"), QStringLiteral("CON"), QStringLiteral("AUX.txt"),
                                 QStringLiteral("COM1"), QStringLiteral("bad.")})
            QVERIFY(ix::BatchProcessor::outputName(QStringLiteral("photo.jpg"), name, 1, "png").isEmpty());
        ix::ImageDocument d;
        d.pixels = pattern();
        ix::CodecRegistry registry;
        QString input = dir(QStringLiteral("batch/input.png"));
        QDir().mkpath(QFileInfo(input).absolutePath());
        QVERIFY(registry.save(d, input, "png", 95, true).isEmpty());
        ix::BatchOptions o;
        o.inputs = {input};
        o.outputDirectory = dir(QStringLiteral("batch/output"));
        o.allowLoss = true;
        std::atomic_bool cancel = false;
        auto first = ix::BatchProcessor::run(o, cancel);
        QCOMPARE(first.size(), 1);
        QVERIFY2(first[0].error.isEmpty(), qPrintable(first[0].error));
        auto second = ix::BatchProcessor::run(o, cancel);
        QVERIFY(!second[0].error.isEmpty());
        cancel = true;
        QVERIFY(ix::BatchProcessor::run(o, cancel).isEmpty());
    }
    void resizeDialogCoupling() {
        ix::ResizeDialog d({400, 200}, 96);
        auto *w = d.findChild<QDoubleSpinBox *>(QStringLiteral("width"));
        auto *h = d.findChild<QDoubleSpinBox *>(QStringLiteral("height"));
        auto *p = d.findChild<QCheckBox *>(QStringLiteral("proportional"));
        QVERIFY(w && h && p);
        d.show();
        w->setFocus();
        auto *widthEdit = w->findChild<QLineEdit *>();
        widthEdit->selectAll();
        const auto *focusedBefore = d.focusWidget();
        QTest::keyClicks(widthEdit, QStringLiteral("100"));
        QCOMPARE(h->value(), 50.0);
        QCOMPARE(d.focusWidget(), focusedBefore);
        auto *heightEdit = h->findChild<QLineEdit *>();
        heightEdit->setFocus();
        heightEdit->selectAll();
        QTest::keyClicks(heightEdit, QStringLiteral("30"));
        QCOMPARE(w->value(), 60.0);
        h->setValue(50);
        p->setChecked(false);
        w->setValue(80);
        QCOMPARE(h->value(), 50.0);
        QCOMPARE(d.options().size, QSize(80, 50));
        auto *filter = d.findChild<QComboBox *>(QStringLiteral("filter"));
        QCOMPARE(filter->count(), 7);
        QCOMPARE(filter->currentIndex(), 5);
        for (int i = 0; i < filter->count(); ++i) {
            filter->setCurrentIndex(i);
            QCOMPARE(d.options().filter, ix::ResampleFilter(i));
        }
        QCOMPARE(d.options().filter, ix::ResampleFilter::Nearest);
        QVERIFY(filter->isEnabled());
        QVERIFY(!d.findChild<QRadioButton *>(QStringLiteral("nearestNeighbor")));
        QVERIFY(!d.options().sharpen);
        QVERIFY(!d.options().linearLight);
        QVERIFY(!d.options().fastDownscale);
        filter->setCurrentIndex(1);
        QCOMPARE(d.options().filter, ix::ResampleFilter::Triangle);
        QVERIFY(d.options().fastDownscale);
    }
    void menuReference() {
        ix::MainWindow window;
        QFile f(QStringLiteral(":/menus.de.json"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        auto menus = QJsonDocument::fromJson(f.readAll()).object().value(QStringLiteral("menus")).toArray();
        for (const auto &m : menus) {
            auto object = m.toObject();
            auto *menu = window.findChild<QMenu *>(object.value(QStringLiteral("id")).toString());
            if (!menu)
                continue;
            QList<int> expected;
            for (auto v : object.value(QStringLiteral("items")).toArray()) {
                auto item = v.toObject();
                if (!item.value(QStringLiteral("command")).toString().isEmpty() &&
                    item.contains(QStringLiteral("originalId")))
                    expected << item.value(QStringLiteral("originalId")).toInt();
            }
            int position = 0;
            for (auto *action : menu->actions()) {
                if (action->isSeparator() || action->menu() || !action->property("referenceId").isValid())
                    continue;
                QVERIFY(position < expected.size());
                if (action->property("referenceId").isValid())
                    QCOMPARE(action->property("referenceId").toInt(), expected[position++]);
            }
            QCOMPARE(position, expected.size());
        }
        auto *resize = window.findChild<QAction *>(QStringLiteral("resize"));
        QVERIFY(resize);
        QCOMPARE(resize->text(), QStringLiteral("Größe ändern..."));
        QCOMPARE(resize->shortcut(), QKeySequence(QStringLiteral("Ctrl+R")));
        QCOMPARE(window.findChild<QAction *>(QStringLiteral("saveAs"))->shortcut(),
                 QKeySequence(QStringLiteral("S")));
    }
    void asyncLoadUndo() {
        ix::ImageDocument d;
        d.pixels = pattern();
        ix::CodecRegistry registry;
        auto path = dir(QStringLiteral("async.png"));
        QVERIFY(registry.save(d, path, "png", 95, true).isEmpty());
        ix::MainWindow window;
        window.openPath(path);
        QTRY_VERIFY_WITH_TIMEOUT(!window.document().empty(), 10000);
        QCOMPARE(window.document().pixels.size(), QSize(64, 48));
        window.dispatch(QStringLiteral("right"));
        QTRY_VERIFY_WITH_TIMEOUT(window.document().modified, 10000);
        QCOMPARE(window.document().pixels.size(), QSize(48, 64));
        window.dispatch(QStringLiteral("undo"));
        QTRY_VERIFY_WITH_TIMEOUT(!window.isBusy(), 10000);
        QCOMPARE(window.document().pixels.size(), QSize(64, 48));
        window.dispatch(QStringLiteral("redo"));
        QTRY_VERIFY_WITH_TIMEOUT(!window.isBusy(), 10000);
        QCOMPARE(window.document().pixels.size(), QSize(48, 64));
    }
    void fullscreenFitsWholeImageWithoutFrame() {
        QSettings settings;
        const auto previousStrip = settings.value(QStringLiteral("view/previewStrip"));
        const auto previousCursor = settings.value(QStringLiteral("fullscreen/hideCursor"));
        const auto previousFit = settings.value(QStringLiteral("view/fit"));
        auto restore = qScopeGuard([&] {
            settings.setValue(QStringLiteral("view/previewStrip"), previousStrip);
            settings.setValue(QStringLiteral("fullscreen/hideCursor"), previousCursor);
            settings.setValue(QStringLiteral("view/fit"), previousFit);
        });
        settings.setValue(QStringLiteral("view/previewStrip"), true);
        settings.setValue(QStringLiteral("fullscreen/hideCursor"), true);
        settings.setValue(QStringLiteral("view/fit"), int(ix::ImageView::Fit::LargeOnly));
        const auto path = dir(QStringLiteral("fullscreen.png"));
        QVERIFY(pattern(1600, 1200).save(path));
        ix::MainWindow window;
        window.show();
        window.openPath(path);
        QTRY_VERIFY_WITH_TIMEOUT(!window.document().empty(), 10000);
        auto *view = window.findChild<ix::ImageView *>();
        const auto browsingFitBefore = view->browsingFit();
        view->setZoom(3);
        view->horizontalScrollBar()->setValue(51);
        view->verticalScrollBar()->setValue(38);
        view->setSelection(QRect(30, 40, 300, 200));
        window.dispatch(QStringLiteral("fullscreen"));
        QTRY_VERIFY(window.isFullScreen());
        QCOMPARE(view->frameShape(), QFrame::NoFrame);
        QVERIFY(view->selection().isEmpty());
        QVERIFY(window.findChild<ix::PreviewStrip *>()->isHidden());
        QTRY_COMPARE(view->visibleImageRect(), view->image().rect());
        QTRY_COMPARE(view->viewport()->mapTo(&window, QPoint()), QPoint());
        QTRY_COMPARE(view->viewport()->size(), window.size());
        QCOMPARE(view->viewport()->cursor().shape(), Qt::BlankCursor);
        QVERIFY(window.grab().save(QStringLiteral(IX_TEST_OUTPUT "/fullscreen-borderless.png")));
        window.dispatch(QStringLiteral("fullscreen"));
        QTRY_VERIFY(!window.isFullScreen());
        QCOMPARE(view->fit(), browsingFitBefore);
        QCOMPARE(view->browsingFit(), browsingFitBefore);
        QTRY_COMPARE(view->visibleImageRect(), view->image().rect());
        QTRY_COMPARE(view->horizontalScrollBar()->maximum(), 0);
        QTRY_COMPARE(view->verticalScrollBar()->maximum(), 0);
        QVERIFY(view->zoom() < 1.0);
        QVERIFY(!window.findChild<ix::PreviewStrip *>()->isHidden());
        QVERIFY(window.grab().save(QStringLiteral(IX_TEST_OUTPUT "/fullscreen-restored-fit.png")));
        auto *menu = window.menuBar()->findChild<QMenu *>(QStringLiteral("ansicht"));
        const auto actions = menu->actions();
        const int strip = actions.indexOf(window.findChild<QAction *>(QStringLiteral("previewStripToggle")));
        const int full = actions.indexOf(window.findChild<QAction *>(QStringLiteral("fullscreen")));
        QVERIFY(strip > 0 && strip < full);
        QVERIFY(actions[strip - 1]->isSeparator());
        QVERIFY(actions[strip + 1]->isSeparator());
    }
    void autoCorrectionIgnoresIsolatedExtremes() {
        QImage source(200, 100, QImage::Format_RGBA64);
        for (int y = 0; y < source.height(); ++y)
            for (int x = 0; x < source.width(); ++x) {
                int v = 90 + x % 61;
                source.setPixelColor(x, y, QColor(v, v, v, 128));
            }
        source.setPixelColor(0, 0, Qt::black);
        source.setPixelColor(1, 0, Qt::white);
        source.setPixelColor(2, 0, QColor(123, 75, 13, 0));
        auto result = ix::autoCorrect(source);
        QCOMPARE(result.format(), QImage::Format_RGBA64);
        QVERIFY(result.pixelColor(0, 1).red() < 10);
        QVERIFY(result.pixelColor(60, 1).red() > 245);
        QCOMPARE(result.pixelColor(2, 0), source.pixelColor(2, 0));
        QCOMPARE(result.pixelColor(25, 1).alpha(), source.pixelColor(25, 1).alpha());
    }
    void languageSelectionAndTranslatedWindows() {
        auto restore = qScopeGuard([] { ix::setUiLanguage(QStringLiteral("de")); });
        const QStringList codes{QStringLiteral("de"), QStringLiteral("en"), QStringLiteral("ko"),
                                QStringLiteral("ja"), QStringLiteral("fr")};
        const QStringList titles{QStringLiteral("Einstellungen"), QStringLiteral("Settings"),
                                 QStringLiteral("설정"), QStringLiteral("設定"),
                                 QStringLiteral("Paramètres")};
        for (int i = 0; i < codes.size(); ++i) {
            QVERIFY(ix::setUiLanguage(codes[i]));
            QCOMPARE(ix::uiLanguage(), codes[i]);
            ix::SettingsDialog settings;
            QCOMPARE(settings.windowTitle(), titles[i]);
            auto *language = settings.findChild<QComboBox *>(QStringLiteral("ui/language"));
            QVERIFY(language);
            QCOMPARE(language->count(), 5);
            settings.show();
            QCoreApplication::processEvents();
            QVERIFY(settings.grab().save(QStringLiteral(IX_TEST_OUTPUT "/language-%1.png").arg(codes[i])));
            ix::MainWindow window;
            QVERIFY(window.menuBar()->findChild<QMenu *>(QStringLiteral("datei")));
            QCOMPARE(window.findChild<QAction *>(QStringLiteral("resize"))->text(),
                     ix::localized(QStringLiteral("Größe ändern...")));
            QCOMPARE(window.findChild<QAction *>(QStringLiteral("resize"))->shortcut(),
                     QKeySequence(QStringLiteral("Ctrl+R")));
            QCOMPARE(window.findChild<QAction *>(QStringLiteral("fullscreen"))->shortcut(),
                     QKeySequence(Qt::Key_Return));
            QCOMPARE(ix::localized(QStringLiteral("view/fit")), QStringLiteral("view/fit"));
        }
        QVERIFY(!ix::setUiLanguage(QStringLiteral("unknown")));
    }
    void screenshotShortcutAndNewPreferencesPersist() {
        QSettings stored;
        QVariantMap previous;
        for (const auto &key : stored.allKeys())
            previous.insert(key, stored.value(key));
        auto restore = qScopeGuard([previous] {
            QSettings settings;
            settings.clear();
            for (auto it = previous.begin(); it != previous.end(); ++it)
                settings.setValue(it.key(), it.value());
        });
        {
            ix::SettingsDialog dialog;
            dialog.findChild<QComboBox *>(QStringLiteral("ui/language"))->setCurrentIndex(3);
            dialog.findChild<QKeySequenceEdit *>(QStringLiteral("capture/shortcut"))
                ->setKeySequence(QKeySequence(QStringLiteral("Ctrl+Alt+F10")));
            dialog.findChild<QSpinBox *>(QStringLiteral("capture/delayMs"))->setValue(1250);
            dialog.findChild<QCheckBox *>(QStringLiteral("slideshow/random"))->setChecked(true);
            dialog.findChild<QCheckBox *>(QStringLiteral("slideshow/repeat"))->setChecked(false);
            dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
        }
        QCOMPARE(stored.value(QStringLiteral("ui/language")).toString(), QStringLiteral("ja"));
        QCOMPARE(stored.value(QStringLiteral("capture/delayMs")).toInt(), 1250);
        QVERIFY(stored.value(QStringLiteral("slideshow/random")).toBool());
        QVERIFY(!stored.value(QStringLiteral("slideshow/repeat")).toBool());
        stored.setValue(QStringLiteral("capture/globalShortcut"), false);
        ix::MainWindow window;
        QCOMPARE(window.findChild<QAction *>(QStringLiteral("capture"))->shortcut(),
                 QKeySequence(QStringLiteral("Ctrl+Alt+F10")));
    }
    void randomSlideshowWithoutRepeatVisitsEachImageOnce() {
        QSettings stored;
        const QStringList keys{QStringLiteral("slideshow/seconds"), QStringLiteral("slideshow/random"),
                               QStringLiteral("slideshow/repeat"), QStringLiteral("slideshow/fullscreen")};
        QVariantMap old;
        for (const auto &key : keys)
            old.insert(key, stored.value(key));
        auto restore = qScopeGuard([old] {
            QSettings s;
            for (auto it = old.begin(); it != old.end(); ++it)
                s.setValue(it.key(), it.value());
        });
        stored.setValue(QStringLiteral("slideshow/seconds"), .1);
        stored.setValue(QStringLiteral("slideshow/random"), true);
        stored.setValue(QStringLiteral("slideshow/repeat"), false);
        stored.setValue(QStringLiteral("slideshow/fullscreen"), false);
        const auto folder = dir(QStringLiteral("random-slideshow"));
        QVERIFY(QDir().mkpath(folder));
        for (int i = 0; i < 3; ++i)
            QVERIFY(pattern().save(folder + QStringLiteral("/%1.png").arg(i)));
        ix::MainWindow window;
        window.openPath(folder + QStringLiteral("/0.png"));
        QTRY_VERIFY_WITH_TIMEOUT(!window.document().empty(), 10000);
        QStringList shown{window.document().path};
        auto *view = window.findChild<ix::ImageView *>();
        connect(view, &ix::ImageView::selectionChanged, &window,
                [&] { shown.append(window.document().path); });
        window.dispatch(QStringLiteral("slideshow"));
        QTRY_COMPARE_WITH_TIMEOUT(shown.size(), 3, 5000);
        QTest::qWait(400);
        QCOMPARE(shown.size(), 3);
        QCOMPARE(QSet<QString>(shown.begin(), shown.end()).size(), 3);
    }
    void saveAsUndoKeepsNewDestination() {
        QTemporaryDir files(dir(QStringLiteral("save-as-XXXXXX")));
        QVERIFY(files.isValid());
        const auto source = files.filePath(QStringLiteral("source.png"));
        const auto target = files.filePath(QStringLiteral("target.png"));
        QVERIFY(!QFileInfo::exists(target));
        QVERIFY(pattern().save(source));
        auto originalHash = ix::sha256File(source);
        ix::MainWindow window;
        window.openPath(source);
        QTRY_VERIFY_WITH_TIMEOUT(!window.document().empty(), 10000);
        window.dispatch(QStringLiteral("right"));
        QTRY_VERIFY_WITH_TIMEOUT(window.document().modified, 10000);
        const bool native = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, true);
        auto restore =
            qScopeGuard([native] { QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, native); });
        bool submitted = false;
        QString dialogError;
        QElapsedTimer deadline;
        deadline.start();
        QTimer timer;
        connect(&timer, &QTimer::timeout, &window, [&] {
            auto *modal = QApplication::activeModalWidget();
            if (deadline.elapsed() > 10000 && dialogError.isEmpty())
                dialogError = QStringLiteral("Save-as did not finish within 10 seconds");
            if (auto *message = qobject_cast<QMessageBox *>(modal)) {
                if (dialogError.isEmpty())
                    dialogError = QStringLiteral("Unexpected save-as dialog: %1: %2")
                                      .arg(message->windowTitle(), message->text());
                message->reject();
            } else if (auto *dialog = qobject_cast<QFileDialog *>(modal)) {
                if (!dialogError.isEmpty()) {
                    dialog->reject();
                } else if (!submitted) {
                    submitted = true;
                    if (!ix::test::submitSavePath(*dialog, target))
                        dialogError = QStringLiteral("The save chooser did not select the intended target");
                }
            } else if (auto *dialog = qobject_cast<QDialog *>(modal);
                       dialog && (!dialogError.isEmpty() || !qobject_cast<QProgressDialog *>(dialog))) {
                if (dialogError.isEmpty())
                    dialogError = QStringLiteral("Unexpected modal widget: %1").arg(dialog->windowTitle());
                dialog->reject();
            }
        });
        timer.start(20);
        window.dispatch(QStringLiteral("saveAs"));
        timer.stop();
        QVERIFY2(dialogError.isEmpty(), qPrintable(dialogError));
        QVERIFY(submitted);
        QVERIFY(QFileInfo::exists(target));
        const auto saved = ix::CodecRegistry().read(target);
        QVERIFY2(saved.ok(), qPrintable(saved.error));
        QCOMPARE(window.document().sourceHasExif, saved.document.sourceHasExif);
        QCOMPARE(ix::CodecRegistry::exportLosses(window.document(), "bmp"),
                 ix::CodecRegistry::exportLosses(saved.document, "bmp"));
        const auto savedTime = QFileInfo(target).lastModified();
        QCOMPARE(window.document().sourceModified, savedTime);
        QCOMPARE(window.document().path, target);
        QCOMPARE(window.document().pixels.size(), QSize(48, 64));
        QVERIFY(!window.document().modified);
        window.dispatch(QStringLiteral("undo"));
        QTRY_VERIFY_WITH_TIMEOUT(!window.isBusy(), 10000);
        QCOMPARE(window.document().path, target);
        QCOMPARE(window.document().pixels.size(), QSize(64, 48));
        QVERIFY(window.document().modified);
        QCOMPARE(QImage(target).size(), QSize(48, 64));
        QCOMPARE(window.document().sourceModified, savedTime);
        QCOMPARE(window.document().sourceHasExif, saved.document.sourceHasExif);
        QCOMPARE(ix::sha256File(source), originalHash);
    }
    void saveIntoAnotherDirectoryKeepsTheOpenDocument() {
        // Saving into a different directory is an export, not a move: the edited
        // original stays the open document, so the next Ctrl+S writes it again.
        QTemporaryDir files(dir(QStringLiteral("export-owner-XXXXXX")));
        QVERIFY(files.isValid());
        QTemporaryDir elsewhere(dir(QStringLiteral("export-target-XXXXXX")));
        QVERIFY(elsewhere.isValid());
        const auto source = files.filePath(QStringLiteral("source.png"));
        const auto target = elsewhere.filePath(QStringLiteral("copy.png"));
        QVERIFY(pattern().save(source));
        const auto originalHash = ix::sha256File(source);
        ix::MainWindow window;
        window.openPath(source);
        QTRY_VERIFY_WITH_TIMEOUT(!window.document().empty(), 10000);
        window.dispatch(QStringLiteral("right"));
        QTRY_VERIFY_WITH_TIMEOUT(window.document().modified, 10000);
        const bool native = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, true);
        auto restore =
            qScopeGuard([native] { QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, native); });
        bool submitted = false;
        bool savingOriginal = false;
        QString acceptedPath;
        int overwriteQuestions = 0;
        QString dialogError;
        QElapsedTimer deadline;
        deadline.start();
        QTimer timer;
        connect(&timer, &QTimer::timeout, &window, [&] {
            auto *modal = QApplication::activeModalWidget();
            if (deadline.elapsed() > 15000 && dialogError.isEmpty())
                dialogError = QStringLiteral("Save workflow did not finish within 15 seconds");
            if (auto *message = qobject_cast<QMessageBox *>(modal)) {
                if (!dialogError.isEmpty()) {
                    message->reject();
                } else if (savingOriginal && message->button(QMessageBox::Yes) &&
                           message->text().contains(source)) {
                    ++overwriteQuestions;
                    message->button(QMessageBox::Yes)->click();
                } else {
                    dialogError = QStringLiteral("Unexpected save message: %1").arg(message->text());
                    message->reject();
                }
            } else if (auto *dialog = qobject_cast<QFileDialog *>(modal)) {
                if (!dialogError.isEmpty()) {
                    dialog->reject();
                } else if (!submitted) {
                    submitted = true;
                    connect(dialog, &QFileDialog::fileSelected, &timer,
                            [&](const QString &path) { acceptedPath = path; });
                    if (!ix::test::submitSavePath(*dialog, target))
                        dialogError = QStringLiteral("The save chooser did not select %1").arg(target);
                }
            } else if (auto *dialog = qobject_cast<QDialog *>(modal);
                       dialog && !qobject_cast<QProgressDialog *>(modal)) {
                if (dialogError.isEmpty())
                    dialogError = QStringLiteral("Unexpected modal widget: %1").arg(dialog->windowTitle());
                dialog->reject();
            }
        });
        timer.start(20);
        window.dispatch(QStringLiteral("saveAs"));
        QVERIFY2(dialogError.isEmpty(), qPrintable(dialogError));
        QVERIFY(submitted);
        QCOMPARE(acceptedPath, target);
        QCOMPARE(QImage(target).size(), window.document().pixels.size());
        QCOMPARE(window.document().path, source);
        QVERIFY(window.document().modified);
        QCOMPARE(ix::sha256File(source), originalHash);
        // The export must not have replaced the open file, so a plain Save now
        // writes the edits back into the original (one overwrite confirmation).
        savingOriginal = true;
        window.dispatch(QStringLiteral("save"));
        timer.stop();
        QVERIFY2(dialogError.isEmpty(), qPrintable(dialogError));
        QCOMPARE(overwriteQuestions, 1);
        QTRY_VERIFY_WITH_TIMEOUT(!window.isBusy(), 10000);
        QCOMPARE(window.document().path, source);
        QVERIFY(!window.document().modified);
        QVERIFY(ix::sha256File(source) != originalHash);
    }
    void saveAsOverCurrentFileAsksOnce() {
        QTemporaryDir files(dir(QStringLiteral("save-once-XXXXXX")));
        QVERIFY(files.isValid());
        const auto path = files.filePath(QStringLiteral("current.png"));
        QVERIFY(pattern().save(path));
        const auto originalHash = ix::sha256File(path);
        ix::MainWindow window;
        window.openPath(path);
        QTRY_VERIFY_WITH_TIMEOUT(!window.document().empty(), 10000);
        window.dispatch(QStringLiteral("right"));
        QTRY_VERIFY_WITH_TIMEOUT(window.document().modified, 10000);
        const bool native = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, true);
        auto restore =
            qScopeGuard([native] { QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, native); });
        bool submitted = false;
        bool chooserDisabledConfirm = false;
        int overwriteQuestions = 0;
        QString dialogError;
        QElapsedTimer deadline;
        deadline.start();
        QTimer timer;
        connect(&timer, &QTimer::timeout, &window, [&] {
            auto *modal = QApplication::activeModalWidget();
            if (deadline.elapsed() > 10000 && dialogError.isEmpty())
                dialogError = QStringLiteral("Save did not finish within 10 seconds");
            if (auto *message = qobject_cast<QMessageBox *>(modal)) {
                if (!dialogError.isEmpty()) {
                    message->reject();
                } else if (message->standardButtons().testFlag(QMessageBox::Yes)) {
                    ++overwriteQuestions;
                    message->button(QMessageBox::Yes)->click();
                } else {
                    message->accept();
                }
            } else if (auto *dialog = qobject_cast<QFileDialog *>(modal)) {
                if (!dialogError.isEmpty()) {
                    dialog->reject();
                } else if (!submitted) {
                    // The chooser must not confirm overwrites itself: a Save As
                    // onto the current file is answered by a single app question.
                    chooserDisabledConfirm = dialog->testOption(QFileDialog::DontConfirmOverwrite);
                    submitted = true;
                    if (!ix::test::submitSavePath(*dialog, path))
                        dialogError = QStringLiteral("The save chooser did not select the current file");
                }
            } else if (auto *dialog = qobject_cast<QDialog *>(modal);
                       dialog && (!dialogError.isEmpty() || !qobject_cast<QProgressDialog *>(dialog))) {
                if (dialogError.isEmpty())
                    dialogError = QStringLiteral("Unexpected modal widget: %1").arg(dialog->windowTitle());
                dialog->reject();
            }
        });
        timer.start(20);
        window.dispatch(QStringLiteral("saveAs"));
        timer.stop();
        QVERIFY2(dialogError.isEmpty(), qPrintable(dialogError));
        QVERIFY(submitted);
        QVERIFY(chooserDisabledConfirm);
        QCOMPARE(overwriteQuestions, 1);
        QVERIFY(!window.document().modified);
        QCOMPARE(window.document().path, path);
        QVERIFY(ix::sha256File(path) != originalHash);
    }
    void saveCanBeCancelledWhileTheWorkerJoins() {
        const auto source = dir(QStringLiteral("cancelled-save.png"));
        const auto target = dir(QStringLiteral("cancelled-save.webp"));
        // A large canvas plus a deliberately slow WebP encode keeps the worker
        // busy far past the 200 ms progress deferral, so the cancel click cannot
        // lose the race against the encoder.
        QImage image(5000, 5000, QImage::Format_RGB32);
        image.fill(Qt::darkCyan);
        QVERIFY(image.save(source));
        ix::MainWindow window;
        window.openPath(source);
        QTRY_COMPARE_WITH_TIMEOUT(window.document().path, source, 30000);
        window.dispatch(QStringLiteral("right"));
        QTRY_VERIFY_WITH_TIMEOUT(window.document().modified, 30000);
        const bool native = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, true);
        auto restore =
            qScopeGuard([native] { QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, native); });
        bool submitted = false;
        int cancels = 0, errors = 0;
        QTimer timer;
        connect(&timer, &QTimer::timeout, &window, [&] {
            auto *modal = QApplication::activeModalWidget();
            if (auto *message = qobject_cast<QMessageBox *>(modal)) {
                if (auto *yes = message->button(QMessageBox::Yes))
                    yes->click();
                else {
                    ++errors;
                    message->reject();
                }
            } else if (auto *progress = qobject_cast<QProgressDialog *>(modal)) {
                ++cancels;
                // QProgressDialog emits canceled() only for the button click;
                // calling cancel() directly would bypass the production wiring.
                if (auto *button = progress->findChild<QPushButton *>())
                    button->click();
            } else if (auto *dialog = qobject_cast<QFileDialog *>(modal); dialog && !submitted) {
                submitted = true;
                QVERIFY(ix::test::submitSavePath(*dialog, target));
            }
        });
        timer.start(10);
        window.dispatch(QStringLiteral("saveAs"));
        timer.stop();
        QVERIFY2(submitted, "Save as chooser never appeared");
        if (!cancels)
            QSKIP("Encoding finished before the deferred progress window appeared");
        QCOMPARE(errors, 0);
        QCOMPARE(cancels, 1);
        // The click must discard the staged transaction instead of publishing an
        // export, and the edited document must stay as it was.
        QVERIFY(!QFileInfo::exists(target));
        QVERIFY(window.document().modified);
        QCOMPARE(window.document().path, source);
    }
    void workerJoinKeepsUncancellableProgressVisible() {
        // A pure progress window must not stay dismissed: the blocked window
        // would look idle although the transaction still owns it.
        QProgressDialog report(QStringLiteral("Arbeit läuft"), QString(), 0, 0, nullptr);
        report.setCancelButton(nullptr);
        bool visibleAfterHide = false;
        QFutureWatcher<void> watcher;
        QTimer::singleShot(600, &report, [&] { report.hide(); });
        QTimer::singleShot(900, &report, [&] { visibleAfterHide = report.isVisible(); });
        watcher.setFuture(QtConcurrent::run([] { QThread::msleep(1200); }));
        ix::waitForGuiWorker(watcher, report);
        QVERIFY2(visibleAfterHide, "A non-cancellable progress window must reappear while joining");
        QVERIFY(!report.isVisible());
    }
    void workerJoinLeavesACancelledProgressHidden() {
        // The reverse contract: after a cancel the window must stay gone instead
        // of being resurrected while the encoder finishes.
        QProgressDialog cancellable(QStringLiteral("Arbeit läuft"), QStringLiteral("Abbrechen"), 0, 0,
                                    nullptr);
        bool visibleAfterHide = true;
        QFutureWatcher<void> watcher;
        QTimer::singleShot(600, &cancellable, [&] { cancellable.hide(); });
        QTimer::singleShot(900, &cancellable, [&] { visibleAfterHide = cancellable.isVisible(); });
        watcher.setFuture(QtConcurrent::run([] { QThread::msleep(1200); }));
        ix::waitForGuiWorker(watcher, cancellable, true);
        QVERIFY2(!visibleAfterHide, "A cancelled transaction must not resurrect its progress window");
    }
    void workerJoinDoesNotShowAlreadyCancelledProgress() {
        QProgressDialog progress(QStringLiteral("Pending"), QStringLiteral("Cancel"), 0, 0);
        progress.cancel();
        QSemaphore release;
        bool shown = true;
        QFutureWatcher<void> watcher;
        watcher.setFuture(QtConcurrent::run([&] { release.acquire(); }));
        QTimer::singleShot(300, &progress, [&] { shown = progress.isVisible(); release.release(); });
        ix::waitForGuiWorker(watcher, progress, true);
        QVERIFY(progress.wasCanceled()); QVERIFY(!shown);
    }
    void busyHintExplainsBlockedCommands() {
        const auto source = dir(QStringLiteral("busy-hint-save.png"));
        const auto target = dir(QStringLiteral("busy-hint-save.webp"));
        // A slow WebP encode keeps the non-worker Saving phase alive long enough
        // to observe the persistent hint and to dispatch a command inside the join.
        QImage image(5000, 5000, QImage::Format_RGB32);
        image.fill(Qt::darkCyan);
        QVERIFY(image.save(source));
        ix::MainWindow window;
        window.openPath(source);
        QTRY_COMPARE_WITH_TIMEOUT(window.document().path, source, 30000);
        const bool native = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, true);
        auto restore =
            qScopeGuard([native] { QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, native); });
        bool submitted = false, dispatched = false;
        QString rejected;
        QTimer timer;
        connect(&timer, &QTimer::timeout, &window, [&] {
            auto *modal = QApplication::activeModalWidget();
            if (auto *box = qobject_cast<QMessageBox *>(modal)) {
                if (auto *yes = box->button(QMessageBox::Yes))
                    yes->click();
                else
                    box->reject();
            } else if (qobject_cast<QProgressDialog *>(modal) && !dispatched) {
                dispatched = true;
                // The transaction announces itself through the progress dialog;
                // the status row keeps showing the image information, so no
                // passive overlay may be up ...
                QVERIFY2(window.statusBar()->currentMessage().isEmpty(),
                         qPrintable(window.statusBar()->currentMessage()));
                window.dispatch(QStringLiteral("zoomIn")); // blocked while saving
                // ... and a refused command says why instead of being dropped.
                rejected = window.statusBar()->currentMessage();
            } else if (auto *dialog = qobject_cast<QFileDialog *>(modal); dialog && !submitted) {
                submitted = true;
                QVERIFY(ix::test::submitSavePath(*dialog, target));
            }
        });
        timer.start(10);
        window.dispatch(QStringLiteral("saveAs"));
        timer.stop();
        QVERIFY2(dispatched, "the save never became observable");
        QCOMPARE(rejected, ix::localized(QStringLiteral("Bitte warten – %1"))
                               .arg(ix::localized(QStringLiteral("Bild wird gespeichert …"))));
        // The hint must not outlive the transaction.
        QTRY_VERIFY_WITH_TIMEOUT(window.statusBar()->currentMessage().isEmpty(), 30000);
    }
    void codecRegistryKeepsTheClaimingCodecInCharge() {
        // A codec that claims a file owns the outcome; the registry must not let a
        // later, more generic handler reinterpret the same bytes.
        struct ClaimingCodec final : ix::ImageCodec {
            mutable int attempts = 0;
            bool accepts(const QString &) const override { return true; }
            ix::ImageResult read(const QString &, int) const override {
                ++attempts;
                return {{}, QStringLiteral("synthetic decoder failure")};
            }
            QList<ix::FormatCapability> capabilities() const override { return {}; }
        };
        const auto path = dir(QStringLiteral("fallback-source.png"));
        QVERIFY(pattern().save(path));
        auto claiming = std::make_shared<ClaimingCodec>();
        ix::CodecRegistry registry;
        registry.add(claiming); // consulted before the built-in codecs
        const auto result = registry.read(path);
        QCOMPARE(claiming->attempts, 1);
        QVERIFY(!result.ok());
        QCOMPARE(result.error, QStringLiteral("synthetic decoder failure"));
    }
    void batchPlanGuardsContentInAdditionToTimestamps() {
        const auto source = dir(QStringLiteral("hash-input.bmp"));
        const auto target = dir(QStringLiteral("hash-output.bmp"));
        const auto stage = dir(QStringLiteral("hash-stage.bmp"));
        QVERIFY(pattern().save(source));
        QVERIFY(pattern().save(target));
        QVERIFY(pattern().save(stage));
        auto hash = ix::sha256File(target);
        QFile file(target);
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.seek(file.size() - 1));
        QCOMPARE(file.write("X", 1), 1);
        file.close();
        ix::PipelineJob job;
        job.inputs = {source}; job.outputDirectory = QFileInfo(target).absolutePath();
        job.namePattern = QFileInfo(target).completeBaseName(); job.overwrite = true; job.allowLoss = true;
        job.profile.steps = {{QStringLiteral("export"), {{QStringLiteral("format"), QStringLiteral("bmp")}}}};
        auto plan = ix::BatchPipeline::plan(job);
        QCOMPARE(plan.size(), 1);
        // Supply the current stamp to independently exercise the content guard.
        plan[0].targetHash = hash;
        std::atomic_bool cancel = false;
        const auto result = ix::BatchPipeline::run(job, plan, cancel);
        QVERIFY(!result[0].error.isEmpty());
        QVERIFY(QFileInfo::exists(stage));
        QVERIFY(ix::sha256File(target) != hash);
    }
    void cacheInvalidatesSameSizeRewriteWithPreservedMtime() {
        const auto path = dir(QStringLiteral("cache-rewrite.bmp"));
        auto pixels = pattern();
        QVERIFY(pixels.save(path));
        ix::CodecRegistry registry;
        ix::ImageLoadCache::clear();
        auto before = ix::ImageLoadCache::read(registry, path);
        QVERIFY(before.ok());
        const auto size = QFileInfo(path).size();
        // Use an unambiguous instant even during the repeated DST hour.
        const auto time = QFileInfo(path).lastModified(QTimeZone::UTC);
        QTest::qWait(10);
        pixels.fill(Qt::blue);
        QVERIFY(pixels.save(path));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.setFileTime(time, QFileDevice::FileModificationTime));
        file.close();
        QCOMPARE(QFileInfo(path).size(), size);
        QCOMPARE(QFileInfo(path).lastModified(QTimeZone::UTC), time);
        auto after = ix::ImageLoadCache::read(registry, path);
        QVERIFY(after.ok());
        // Qt restores the modification time at millisecond precision only, so
        // the original nanosecond part is gone and the revision differs through
        // mtime on every platform. (macOS leaves ctime out of imageFileKey, so
        // a *perfectly* restored timestamp would no longer be detected there.)
        QCOMPARE(after.document.pixels.pixelColor(0, 0), QColor(Qt::blue));
    }
    void revisionIgnoresMetadataOnlyTimestampUpdates() {
#ifdef Q_OS_MACOS
        const auto path = dir(QStringLiteral("revision-metadata.bmp"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("pixels"), qint64(6));
        file.close();
        // Pin a millisecond-exact mtime first: a second identical write must
        // not change the timestamp through rounding.
        const auto stamp = QDateTime::fromMSecsSinceEpoch(1700000000000, QTimeZone::UTC);
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.setFileTime(stamp, QFileDevice::FileModificationTime));
        file.close();
        const auto key = ix::imageFileKey(path);
        const auto beforeCtime = QFileInfo(path).metadataChangeTime();
        // Let the clock advance so a ctime bump becomes visible at
        // millisecond precision.
        QTest::qWait(5);
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.setFileTime(stamp, QFileDevice::FileModificationTime));
        file.close();
        if (QFileInfo(path).metadataChangeTime() == beforeCtime)
            QSKIP("The platform did not move ctime for this metadata write.");
        // Size, mtime, device and inode are unchanged, only ctime moved. This
        // is the state macOS produces asynchronously after an open (xattrs
        // from LaunchServices, the open panel, File Provider volumes) and it
        // must not change the revision, or unchanged files look modified in
        // the middle of a read.
        QCOMPARE(ix::imageFileKey(path), key);
#else
        QSKIP("ctime intentionally belongs to the revision on this platform.");
#endif
    }
    void cacheRejectsFilesChangedDuringDecoding() {
        class ChangingCodec final : public ix::ImageCodec {
          public:
            mutable int reads = 0;
            bool accepts(const QString &) const override { return true; }
            QList<ix::FormatCapability> capabilities() const override { return {}; }
            ix::ImageResult read(const QString &path, int) const override {
                ++reads;
                ix::ImageDocument document;
                document.pixels = pattern(); document.path = path; document.format = "bmp";
                if (reads == 1) {
                    QFile file(path);
                    if (file.open(QIODevice::Append)) file.write("changed");
                }
                return {document, {}};
            }
        };
        const auto path = dir(QStringLiteral("changing-during-read.bmp"));
        QVERIFY(pattern().save(path));
        ix::ImageLoadCache::clear();
        ix::CodecRegistry registry;
        auto codec = std::make_shared<ChangingCodec>(); registry.add(codec);
        const auto changed = ix::ImageLoadCache::read(registry, path);
        QVERIFY(!changed.ok()); QVERIFY(!changed.error.isEmpty());
        const auto stable = ix::ImageLoadCache::read(registry, path);
        QVERIFY(stable.ok()); QCOMPARE(codec->reads, 2);
        QCOMPARE(stable.document.sourceRevision, ix::imageFileKey(path));
        QVERIFY(ix::ImageLoadCache::read(registry, path).ok());
        QCOMPARE(codec->reads, 2);
        ix::ImageLoadCache::clear();
    }
    void readMetadataFromMemoryMatchesFileRead() {
#ifdef IX_TEST_EXIV2
        const auto source=dir(QStringLiteral("memmeta-source.jpg"));
        const auto pixels=pattern(32,24); QVERIFY(pixels.save(source));
        auto native=Exiv2::ImageFactory::open(source.toStdString()); native->readMetadata();
        native->exifData()["Exif.Image.Make"]="Buffer camera"; native->writeMetadata();
        QString fileWarning, byteWarning, deviceWarning;
        const auto fromFile=ix::readMetadata(source,fileWarning);
        QVERIFY(fromFile && fromFile->hasExif);
        QFile input(source); QVERIFY(input.open(QIODevice::ReadOnly));
        const auto bytes=input.readAll(); input.close();
        // The in-memory overloads must produce exactly the file-based result.
        const auto fromBytes=ix::readMetadata(bytes,source,byteWarning);
        QVERIFY(fromBytes && fromBytes->hasExif);
        QCOMPARE(fromBytes->tags,fromFile->tags);
        QCOMPARE(fromBytes->hasExif,fromFile->hasExif);
        QCOMPARE(fromBytes->hasIptc,fromFile->hasIptc);
        QCOMPARE(fromBytes->hasXmp,fromFile->hasXmp);
        QCOMPARE(fromBytes->nativeBytes,fromFile->nativeBytes);
        QCOMPARE(byteWarning,fileWarning);
        QByteArray holder=bytes; QBuffer device(&holder);
        QVERIFY(device.open(QIODevice::ReadOnly));
        const auto fromDevice=ix::readMetadata(static_cast<QIODevice &>(device),source,deviceWarning);
        QVERIFY(fromDevice && fromDevice->hasExif);
        QCOMPARE(fromDevice->tags,fromFile->tags);
        QCOMPARE(fromDevice->nativeBytes,fromFile->nativeBytes);
        QCOMPARE(deviceWarning,fileWarning);
#else
        QSKIP("Exiv2 is not available in this build");
#endif
    }
    void metadataDpiBoundsPreserveInputAndHighResolutions() {
#ifdef IX_TEST_EXIV2
        const auto source=dir(QStringLiteral("dpi-source.jpg")), target=dir(QStringLiteral("dpi-target.jpg"));
        const auto pixels=pattern(32,24); QVERIFY(pixels.save(source));
        auto native=Exiv2::ImageFactory::open(source.toStdString()); native->readMetadata();
        native->exifData()["Exif.Image.Make"]="Test camera"; native->writeMetadata();
        QString warning; const auto metadata=ix::readMetadata(source,warning); QVERIFY(metadata && metadata->hasExif);
        QFile input(source); QVERIFY(input.open(QIODevice::ReadOnly)); const auto encoded=input.readAll(); input.close();
        const auto originalHash=ix::sha256File(source);
        for (double invalid : {std::numeric_limits<double>::infinity(),std::numeric_limits<double>::max(),
                               double(std::numeric_limits<uint32_t>::max())+1})
            for (bool horizontal : {false,true}) {
                QString error;
                const auto output=ix::attachMetadata(encoded,*metadata,pixels.size(),horizontal ? invalid : 96,
                                                      horizontal ? 96 : invalid,true,error);
                QVERIFY(output.isEmpty()); QVERIFY(!error.isEmpty());
            }
        QString error;
        QVERIFY(!ix::attachMetadata(encoded,*metadata,pixels.size(),96,96,true,error).isEmpty()); QVERIFY(error.isEmpty());
        const QByteArray original("existing destination");
        QFile existing(target); QVERIFY(existing.open(QIODevice::WriteOnly));
        QCOMPARE(existing.write(original),qint64(original.size())); existing.close();
        ix::ImageDocument document; document.pixels=pixels; document.path=source;
        document.metadata=metadata; document.sourceHasExif=true; document.modified=true;
        document.pixels.setDotsPerMeterX(std::numeric_limits<int>::max());
        document.pixels.setDotsPerMeterY(std::numeric_limits<int>::max());
        const auto saved=ix::CodecRegistry().save(document,target,"jpeg",95,true);
        QVERIFY2(saved.isEmpty(),qPrintable(saved));
        auto result=Exiv2::ImageFactory::open(target.toStdString()); result->readMetadata();
        QVERIFY(std::abs(double(result->exifData()["Exif.Image.XResolution"].toFloat())-document.dpiX())<8);
        QVERIFY(std::abs(double(result->exifData()["Exif.Image.YResolution"].toFloat())-document.dpiY())<8);
        QCOMPARE(ix::sha256File(source),originalHash);
#else
        QSKIP("Exiv2 not built");
#endif
    }
    void selectionExportRemovesOriginalExifThumbnail() {
#ifdef IX_TEST_EXIV2
        const auto source = dir(QStringLiteral("thumbnail-source.jpg"));
        auto target = dir(QStringLiteral("thumbnail-crop.jpg"));
        auto pixels = pattern(100, 80);
        QVERIFY(pixels.save(source));
        QByteArray thumbnail;
        QBuffer buffer(&thumbnail);
        QVERIFY(buffer.open(QIODevice::WriteOnly));
        QVERIFY(pixels.scaled(50, 40).save(&buffer, "JPEG"));
        auto metadata = Exiv2::ImageFactory::open(source.toStdString());
        metadata->readMetadata();
        Exiv2::ExifThumb(metadata->exifData())
            .setJpegThumbnail(reinterpret_cast<const Exiv2::byte *>(thumbnail.constData()), thumbnail.size());
        metadata->writeMetadata();
        ix::MainWindow window;
        window.openPath(source);
        QTRY_VERIFY_WITH_TIMEOUT(!window.document().empty(), 10000);
        window.findChild<ix::ImageView *>()->setSelection(QRect(0, 0, 20, 20));
        QVERIFY(window.document().metadata);
        QVERIFY(window.document().metadata->nativeBytes >= thumbnail.size());
        const bool native = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, true);
        auto restore =
            qScopeGuard([native] { QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, native); });
        bool selected = false;
        QTimer timer;
        connect(&timer, &QTimer::timeout, &window, [&] {
            if (auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget()); dialog && !selected) {
                selected = true;
                QVERIFY(ix::test::submitSavePath(*dialog, target));
            }
        });
        timer.start(20);
        window.dispatch(QStringLiteral("saveSelection"));
        timer.stop();
        QVERIFY(selected);
        QCOMPARE(QImage(target).size(), QSize(20, 20));
        auto result = Exiv2::ImageFactory::open(target.toStdString());
        result->readMetadata();
        const auto savedThumbnail = Exiv2::ExifThumb(result->exifData()).copy();
#if EXIV2_TEST_VERSION(0, 28, 0)
        QCOMPARE(savedThumbnail.size(), size_t(0));
#else
        QCOMPARE(savedThumbnail.size_, 0L);
#endif
        window.dispatch(QStringLiteral("crop"));
        QTRY_VERIFY(!window.isBusy() && window.document().modified);
        for (const auto &name : {QStringLiteral("edited.jpg"), QStringLiteral("edited-again.jpg")}) {
            target = dir(name);
            selected = false;
            timer.start(20);
            window.dispatch(QStringLiteral("saveAs"));
            timer.stop();
            QVERIFY(selected);
            QCOMPARE(window.document().path, target);
            QVERIFY(!window.document().modified);
            auto exported = Exiv2::ImageFactory::open(target.toStdString());
            exported->readMetadata();
            const auto thumb = Exiv2::ExifThumb(exported->exifData()).copy();
#if EXIV2_TEST_VERSION(0, 28, 0)
            QCOMPARE(thumb.size(), size_t(0));
#else
            QCOMPARE(thumb.size_, 0L);
#endif
        }
#endif
    }

    void customCropRatiosSettingsValidateAndPersist() {
        QSettings settings;
        const auto saved = settings.value(QStringLiteral("crop/customRatios"));
        auto restore = qScopeGuard([saved] { QSettings().setValue(QStringLiteral("crop/customRatios"), saved); });
        settings.remove(QStringLiteral("crop/customRatios"));
        QStringList parsed;
        QVERIFY(ix::parseCropRatios(QStringLiteral("5:4\n2:3\n10:8\n\n239:100"), parsed));
        QCOMPARE(parsed, QStringList({QStringLiteral("5:4"), QStringLiteral("2:3"), QStringLiteral("239:100")}));
        for (const auto &invalid : {QStringLiteral("0:4"), QStringLiteral("1:-1"), QStringLiteral("nan:4"),
                                    QStringLiteral("1.5:1"), QStringLiteral("10001:1"), QStringLiteral("4"),
                                    QString(5000, QLatin1Char('1'))})
            QVERIFY(!ix::parseCropRatios(invalid, parsed));
        QStringList tooMany;
        for (int i = 1; i <= 33; ++i)
            tooMany.append(QStringLiteral("%1:1").arg(i));
        QVERIFY(!ix::parseCropRatios(tooMany.join(QLatin1Char('\n')), parsed));
        const auto setRatio = [](QTableWidget *table, int row, int width, int height) {
            qobject_cast<QSpinBox *>(table->cellWidget(row, 0))->setValue(width);
            qobject_cast<QSpinBox *>(table->cellWidget(row, 1))->setValue(height);
        };
        {
            ix::SettingsDialog dialog;
            dialog.selectPage(QStringLiteral("cropSettingsPage"));
            dialog.findChild<QPushButton *>(QStringLiteral("addCropRatio"))->click();
            auto *table = dialog.findChild<QTableWidget *>(QStringLiteral("crop/customRatios"));
            QCOMPARE(table->rowCount(), 1);
            setRatio(table, 0, 5, 4);
            dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Cancel)->click();
            QVERIFY(!settings.contains(QStringLiteral("crop/customRatios")));
        }
        {
            ix::SettingsDialog dialog;
            dialog.show();
            dialog.selectPage(QStringLiteral("cropSettingsPage"));
            auto *table = dialog.findChild<QTableWidget *>(QStringLiteral("crop/customRatios"));
            auto *add = dialog.findChild<QPushButton *>(QStringLiteral("addCropRatio"));
            auto *remove = dialog.findChild<QPushButton *>(QStringLiteral("removeCropRatio"));
            QVERIFY(table && add && remove);
            QVERIFY(!remove->isEnabled());
            for (int i = 0; i < 32; ++i) add->click();
            QCOMPARE(table->rowCount(), 32);
            QVERIFY(!add->isEnabled());
            table->setCurrentCell(0, 0);
            remove->click();
            QCOMPARE(table->rowCount(), 31);
            QVERIFY(add->isEnabled());
            while (table->rowCount() > 3) { table->setCurrentCell(table->rowCount() - 1, 0); remove->click(); }
            setRatio(table, 0, 5, 4);
            setRatio(table, 1, 2, 3);
            setRatio(table, 2, 10, 8);
            auto *width = qobject_cast<QSpinBox *>(table->cellWidget(0, 0));
            QCOMPARE(width->minimum(), 1);
            QCOMPARE(width->maximum(), 10000);
            // Editing a numeric cell selects its row for removal; no syntax helper is needed.
            table->scrollToItem(table->item(0, 0));
            QCoreApplication::processEvents();
            QTest::mouseClick(width, Qt::LeftButton, Qt::NoModifier, width->rect().center());
            QCOMPARE(table->currentRow(), 0);
            QVERIFY(dialog.grab().save(QStringLiteral(IX_TEST_OUTPUT "/settings-crop-ratios.png")));
            dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
            QCOMPARE(dialog.result(), int(QDialog::Accepted));
        }
        QCOMPARE(settings.value(QStringLiteral("crop/customRatios")).toStringList(),
                 QStringList({QStringLiteral("5:4"), QStringLiteral("2:3")}));
        ix::SettingsDialog reopened;
        reopened.selectPage(QStringLiteral("cropSettingsPage"));
        auto *table = reopened.findChild<QTableWidget *>(QStringLiteral("crop/customRatios"));
        QCOMPARE(table->rowCount(), 2);
        QCOMPARE(qobject_cast<QSpinBox *>(table->cellWidget(0, 0))->value(), 5);
        QCOMPARE(qobject_cast<QSpinBox *>(table->cellWidget(1, 1))->value(), 3);
    }

    void cropHandlesResizeWithoutZoom_data() {
        QTest::addColumn<int>("edges"); QTest::addColumn<QSize>("ratio"); QTest::addColumn<double>("zoom");
        const QList<Qt::Edges> handles{Qt::LeftEdge, Qt::RightEdge, Qt::TopEdge, Qt::BottomEdge,
            Qt::LeftEdge | Qt::TopEdge, Qt::RightEdge | Qt::TopEdge,
            Qt::LeftEdge | Qt::BottomEdge, Qt::RightEdge | Qt::BottomEdge};
        for (const auto edges : handles)
            for (const auto ratio : {QSize(), QSize(16, 9), QSize(9, 16)})
                for (double zoom : {.5, 1.0, 2.0})
                    QTest::newRow(qPrintable(QStringLiteral("%1-%2x%3-%4")
                        .arg(int(edges)).arg(ratio.width()).arg(ratio.height()).arg(zoom)))
                        << int(edges) << ratio << zoom;
    }
    void cropHandlesResizeWithoutZoom() {
        QFETCH(int, edges); QFETCH(QSize, ratio); QFETCH(double, zoom);
        ix::ImageView view; view.resize(800, 600);
        const auto image = pattern(800, 600);
        view.setImage(image); view.setZoom(zoom); view.show(); QCoreApplication::processEvents();
        view.horizontalScrollBar()->setValue(zoom > 1 ? 50 : 0);
        view.verticalScrollBar()->setValue(zoom > 1 ? 30 : 0);
        view.setSelection({100, 90, 160, 120}); view.setSelectionAspectRatio(ratio);
        const auto before = view.selection(); const Qt::Edges sides(edges);
        const bool left = sides.testFlag(Qt::LeftEdge), right = sides.testFlag(Qt::RightEdge);
        const bool top = sides.testFlag(Qt::TopEdge), bottom = sides.testFlag(Qt::BottomEdge);
        const QPointF imageHandle(left ? before.x() : right ? before.x() + before.width() : before.x() + before.width() / 2.0,
                                 top ? before.y() : bottom ? before.y() + before.height() : before.y() + before.height() / 2.0);
        const QPointF origin(std::max(0.0, (view.viewport()->width() - image.width() * zoom) / 2),
                             std::max(0.0, (view.viewport()->height() - image.height() * zoom) / 2));
        const auto point = (origin + imageHandle * zoom -
            QPointF(view.horizontalScrollBar()->value(), view.verticalScrollBar()->value())).toPoint();
        auto *surface = view.viewport();
        QSignalSpy changes(&view, &ix::ImageView::selectionChanged), navigation(&view, &ix::ImageView::navigate);
        QTest::mousePress(surface, Qt::LeftButton, Qt::NoModifier, point);
        const auto expectedCursor = !(top || bottom) ? Qt::SizeHorCursor : !(left || right) ? Qt::SizeVerCursor
            : left == top ? Qt::SizeFDiagCursor : Qt::SizeBDiagCursor;
        QCOMPARE(surface->cursor().shape(), expectedCursor);
        QTest::mouseRelease(surface, Qt::LeftButton, Qt::NoModifier, point);
        QCOMPARE(view.selection(), before); QCOMPARE(changes.count(), 0); // Pressing a grip alone never jumps.
        const QPoint delta(qRound((left ? -20 : right ? 20 : 0) * zoom),
                           qRound((top ? -16 : bottom ? 16 : 0) * zoom));
        QTest::mousePress(surface, Qt::LeftButton, Qt::NoModifier, point);
        QTest::mouseMove(surface, point + delta);
        QTest::mouseRelease(surface, Qt::LeftButton, Qt::NoModifier, point + delta);
        const auto after = view.selection();
        QVERIFY(after != before); QVERIFY(image.rect().contains(after)); QVERIFY(!after.isEmpty());
        if (left) QCOMPARE(after.x() + after.width(), before.x() + before.width());
        if (right) QCOMPARE(after.x(), before.x());
        if (top) QCOMPARE(after.y() + after.height(), before.y() + before.height());
        if (bottom) QCOMPARE(after.y(), before.y());
        if (ratio.isValid()) {
            QVERIFY(std::abs(qint64(after.width()) * ratio.height() - qint64(after.height()) * ratio.width())
                    <= std::max(ratio.width(), ratio.height()));
            if (!(top || bottom)) QVERIFY(std::abs(after.y() + after.height() / 2.0 - before.y() - before.height() / 2.0) <= .5);
            if (!(left || right)) QVERIFY(std::abs(after.x() + after.width() / 2.0 - before.x() - before.width() / 2.0) <= .5);
        } else {
            if (!(top || bottom)) QCOMPARE(after.height(), before.height());
            if (!(left || right)) QCOMPARE(after.width(), before.width());
        }
        QCOMPARE(view.zoom(), zoom); QCOMPARE(navigation.count(), 0);
        QCOMPARE(view.image().cacheKey(), image.cacheKey());
        QVERIFY(changes.count() > 0);
        if (edges == int(Qt::RightEdge | Qt::BottomEdge) && zoom == 1)
            QVERIFY(surface->grab().save(QStringLiteral(IX_TEST_OUTPUT "/crop-handles-%1x%2.png")
                    .arg(ratio.width()).arg(ratio.height())));
    }
    void cropHandleInFullscreenDoesNotNavigate() {
        ix::ImageView view; view.setCentered(false); view.setImage(pattern(400, 300));
        view.setZoom(1); view.showFullScreen(); QCoreApplication::processEvents();
        view.setSelection({30, 40, 100, 80});
        QSignalSpy navigation(&view, &ix::ImageView::navigate);
        QTest::mouseClick(view.viewport(), Qt::LeftButton, Qt::NoModifier, {130, 120});
        QCOMPARE(view.selection(), QRect(30, 40, 100, 80)); QCOMPARE(navigation.count(), 0);
        QTest::mousePress(view.viewport(), Qt::LeftButton, Qt::NoModifier, {130, 120});
        QTest::mouseMove(view.viewport(), {150, 130});
        QTest::mouseRelease(view.viewport(), Qt::LeftButton, Qt::NoModifier, {150, 130});
        QCOMPARE(view.selection(), QRect(30, 40, 120, 90)); QCOMPARE(navigation.count(), 0);
        view.showNormal();
    }
    void tinyCropRetainsMagnifierInterior() {
        ix::ImageView view; view.resize(800, 600); view.setCentered(false);
        view.setImage(pattern(600, 400)); view.setZoom(1); view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view)); view.setSelection({80, 60, 10, 8});
        hoverAt(view.viewport(), {85, 64});
        QVERIFY(!view.viewport()->cursor().pixmap().isNull());
        QTest::mouseClick(view.viewport(), Qt::LeftButton, Qt::NoModifier, {85, 64});
        QVERIFY(view.zoom() > 1); QVERIFY(view.selection().isEmpty());
    }
    void cropHandleGeometryStaysBoundedAtImageEdges() {
        const QSize image(400, 300);
        for (const auto ratio : {QSize(), QSize(16, 9), QSize(9, 16), QSize(1, 1), QSize(239, 100), QSize(10000, 1)})
            for (const auto edges : {Qt::Edges(Qt::LeftEdge), Qt::Edges(Qt::RightEdge), Qt::Edges(Qt::TopEdge),
                 Qt::Edges(Qt::BottomEdge), Qt::LeftEdge | Qt::TopEdge, Qt::RightEdge | Qt::BottomEdge})
                for (const auto delta : {QPointF(-10000, -10000), QPointF(10000, 10000), QPointF(-10000, 10000), QPointF(0, 0)}) {
                    const QRect before(25, 30, 120, 90);
                    const auto after = ix::resizeCropSelection(before, edges, delta, image, ratio);
                    QVERIFY(!after.isEmpty()); QVERIFY(QRect(QPoint(), image).contains(after));
                    if (delta.isNull()) QCOMPARE(after, before);
                    else if (ratio.isValid())
                        QVERIFY(std::abs(qint64(after.width()) * ratio.height() - qint64(after.height()) * ratio.width())
                                <= std::max(ratio.width(), ratio.height()));
                }
    }
    void aspectRatioSelectionDragResizeAndMove() {
        ix::ImageView view;
        view.resize(600, 450);
        view.setCentered(false);
        view.setImage(pattern(400, 300));
        view.setZoom(1);
        view.show();
        QTest::qWait(20);
        auto *surface = view.viewport();
        auto correct = [&](QSize ratio) {
            const auto r = view.selection();
            return !r.isEmpty() && view.image().rect().contains(r) &&
                   qAbs(qint64(r.width()) * ratio.height() - qint64(r.height()) * ratio.width()) <=
                       std::max(ratio.width(), ratio.height());
        };
        auto ratios = ix::standardCropRatios();
        ratios.append({5, 4});
        ratios.append({239, 100});
        for (const auto &ratio : ratios) {
            view.setSelection({});
            view.setSelectionAspectRatio(ratio);
            QVERIFY(correct(ratio));
            const auto inside = view.selection().center();
            QTest::mousePress(surface, Qt::LeftButton, Qt::NoModifier, inside);
            QTest::mouseMove(surface, inside + QPoint(20, 20));
            QTest::mouseRelease(surface, Qt::LeftButton, Qt::NoModifier, inside + QPoint(20, 20));
            QCOMPARE(view.zoom(), 1.0);
            QVERIFY(correct(ratio));
            const QList<QPoint> ends{{380, 270}, {20, 270}, {380, 20}, {20, 20}, {590, 420}, {0, 0}};
            for (const auto &end : ends) {
                view.setSelection({});
                QTest::mousePress(surface, Qt::LeftButton, Qt::NoModifier, {180, 130});
                QTest::mouseMove(surface, end);
                QTest::mouseRelease(surface, Qt::LeftButton, Qt::NoModifier, end);
                QVERIFY(correct(ratio));
            }
            view.setSelection({20, 20, 80, 60});
            view.setSelectionAspectRatio(ratio);
            const auto before = view.selection();
            const auto center = before.center();
            QTest::mousePress(surface, Qt::RightButton, Qt::NoModifier, center);
            QTest::mouseMove(surface, center + QPoint(30, 40));
            QTest::mouseRelease(surface, Qt::RightButton, Qt::NoModifier, center + QPoint(30, 40));
            QCOMPARE(view.selection().size(), before.size());
            QCOMPARE(view.selection().topLeft(), before.topLeft() + QPoint(30, 40));
            QTest::keyClick(&view, Qt::Key_Right, Qt::ControlModifier);
            QVERIFY(correct(ratio));
            QTest::keyClick(&view, Qt::Key_Down, Qt::AltModifier);
            QVERIFY(correct(ratio));
        }
        view.setSelection({});
        view.setSelectionAspectRatio({10000, 1});
        QCOMPARE(view.selection().height(), 1);
        QVERIFY(view.image().rect().contains(view.selection()));
        view.setSelectionAspectRatio({});
        view.setSelection({});
        QTest::mousePress(surface, Qt::LeftButton, Qt::NoModifier, {30, 40});
        QTest::mouseMove(surface, {130, 100});
        QTest::mouseRelease(surface, Qt::LeftButton, Qt::NoModifier, {130, 100});
        QCOMPARE(view.selection().size(), QSize(101, 61));
    }
    void aspectRatioCropMenuAppliesAndUndoes() {
        QSettings settings;
        const auto saved = settings.value(QStringLiteral("crop/customRatios"));
        auto restore = qScopeGuard([saved] { QSettings().setValue(QStringLiteral("crop/customRatios"), saved); });
        settings.setValue(QStringLiteral("crop/customRatios"),
                          QStringList({QStringLiteral("5:4"), QStringLiteral("2:3"), QStringLiteral("32:18")}));
        auto image = pattern(400, 300);
        const auto path = dir(QStringLiteral("aspect-crop.png"));
        QVERIFY(image.save(path));
        const auto originalHash = ix::sha256File(path);
        ix::MainWindow window;
        window.show();
        window.openPath(path);
        QTRY_COMPARE(window.document().pixels.size(), image.size());
        auto *view = window.findChild<ix::ImageView *>();
        auto *menu = window.findChild<QMenu *>(QStringLiteral("cropAspectMenu"));
        QVERIFY(menu);
        QVERIFY(!window.findChild<QAction *>(QStringLiteral("crop"))->isEnabled());
        auto find = [&](const QString &label) -> QAction * {
            for (auto *action : menu->actions())
                if (action->text() == label)
                    return action;
            return nullptr;
        };
        QVERIFY(QMetaObject::invokeMethod(menu, "aboutToShow"));
        for (const auto &ratio : ix::standardCropRatios())
            QVERIFY(find(ix::cropRatioLabel(ratio)));
        QVERIFY(find(QStringLiteral("5:4")));
        QVERIFY(find(QStringLiteral("2:3")));
        QVERIFY(!find(QStringLiteral("32:18")));
        QVERIFY(!find(ix::localized(QStringLiteral("Freie Auswahl"))));
        QVERIFY(!menu->actions().contains(window.findChild<QAction *>(QStringLiteral("crop"))));
        find(QStringLiteral("16:9"))->trigger();
        QCOMPARE(view->selection(), QRect(0, 37, 400, 225));
        const auto ratioSelection = view->selection();
        auto *sharpen = window.findChild<QAction *>(QStringLiteral("sharpenDisplay"));
        QVERIFY(sharpen);
        for (int toggle = 0; toggle < 2; ++toggle) {
            sharpen->trigger();
            QTRY_VERIFY(!window.isBusy());
            QCOMPARE(view->selectionAspectRatio(), QSize(16, 9));
            QCOMPARE(view->selection(), ratioSelection);
        }
        QVERIFY(window.grab().save(QStringLiteral(IX_TEST_OUTPUT "/aspect-crop.png")));
        view->setCentered(false); view->setZoom(1);
        const auto initial = view->selection();
        const QPoint corner(initial.x() + initial.width(), initial.y() + initial.height());
        QTest::mousePress(view->viewport(), Qt::LeftButton, Qt::NoModifier, corner);
        QTest::mouseMove(view->viewport(), corner - QPoint(40, 23));
        QTest::mouseRelease(view->viewport(), Qt::LeftButton, Qt::NoModifier, corner - QPoint(40, 23));
        QVERIFY(view->selection() != initial);
        const auto selected = view->selection();
        window.findChild<QAction *>(QStringLiteral("crop"))->trigger();
        QTRY_VERIFY(window.document().modified);
        QCOMPARE(window.document().pixels, image.copy(selected));
        QCOMPARE(window.document().pixels.colorSpace(), image.colorSpace());
        QCOMPARE(view->selectionAspectRatio(), QSize(16, 9));
        window.dispatch(QStringLiteral("undo"));
        QTRY_VERIFY_WITH_TIMEOUT(!window.isBusy(), 10000);
        QCOMPARE(window.document().pixels, image);
        QCOMPARE(view->selection(), selected);
        QCOMPARE(ix::sha256File(path), originalHash);
        settings.setValue(QStringLiteral("crop/customRatios"), QStringList{QStringLiteral("7:5")});
        QVERIFY(QMetaObject::invokeMethod(menu, "aboutToShow"));
        QVERIFY(find(QStringLiteral("7:5")));
        QVERIFY(!find(QStringLiteral("5:4")));
        find(QStringLiteral("7:5"))->trigger();
        QCOMPARE(view->selectionAspectRatio(), QSize(7, 5));
        QTest::mouseClick(view->viewport(), Qt::LeftButton, Qt::NoModifier, {0, 0});
        QVERIFY(view->selection().isEmpty());
        QVERIFY(!view->selectionAspectRatio().isValid());
        QVERIFY(!window.findChild<QAction *>(QStringLiteral("crop"))->isEnabled());
        window.close();
    }
    void fullscreenMouseNavigationAndDrags() {
        const auto folder = dir(QStringLiteral("fullscreen-clicks"));
        QVERIFY(QDir().mkpath(folder));
        QStringList paths;
        for (int i = 0; i < 3; ++i) {
            paths.append(folder + QStringLiteral("/%1.png").arg(i));
            QVERIFY(pattern(400, 300).save(paths.last()));
        }
        ix::MainWindow window;
        window.show();
        window.openPath(paths[1]);
        QTRY_COMPARE(window.document().path, paths[1]);
        QTest::qWait(150);
        window.dispatch(QStringLiteral("fullscreen"));
        QTRY_VERIFY(window.isFullScreen());
        auto *view = window.findChild<ix::ImageView *>();
        auto *surface = view->viewport();
        QTest::mouseClick(surface, Qt::LeftButton, Qt::NoModifier, surface->rect().center());
        QTRY_COMPARE(window.document().path, paths[0]);
        QTest::mouseClick(surface, Qt::RightButton, Qt::NoModifier, surface->rect().center());
        QTRY_COMPARE(window.document().path, paths[1]);
        view->setSelection({30, 30, 100, 80});
        QTest::mouseClick(surface, Qt::RightButton, Qt::NoModifier, surface->rect().center());
        QTRY_COMPARE(window.document().path, paths[2]);
        const auto imageOrigin = surface->rect().center() - QPoint(200, 150);
        const auto start = imageOrigin + QPoint(40, 40), end = imageOrigin + QPoint(140, 110);
        QTest::mousePress(surface, Qt::LeftButton, Qt::NoModifier, start);
        QTest::mouseMove(surface, end);
        QTest::mouseRelease(surface, Qt::LeftButton, Qt::NoModifier, end);
        QVERIFY(!view->selection().isEmpty());
        QCOMPARE(window.document().path, paths[2]);
        const auto before = view->selection();
        const auto center = imageOrigin + before.center();
        QTest::mousePress(surface, Qt::RightButton, Qt::NoModifier, center);
        QTest::mouseMove(surface, center + QPoint(20, 20));
        QTest::mouseRelease(surface, Qt::RightButton, Qt::NoModifier, center + QPoint(20, 20));
        QCOMPARE(view->selection().topLeft(), before.topLeft() + QPoint(20, 20));
        QCOMPARE(window.document().path, paths[2]);
        QTest::mouseClick(surface, Qt::LeftButton, Qt::ControlModifier, imageOrigin + view->selection().center());
        QVERIFY(view->selection().isEmpty());
        QCOMPARE(window.document().path, paths[2]);
        // Background clicks navigate as well. Leaving fullscreen restores normal mouse editing.
        QTest::mouseClick(surface, Qt::LeftButton, Qt::NoModifier, {1, 1});
        QTRY_COMPARE(window.document().path, paths[1]);
        window.dispatch(QStringLiteral("fullscreen"));
        QTRY_VERIFY(!window.isFullScreen());
        bool menuOpened = false;
        QTimer::singleShot(0, &window, [&] {
            if (auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget())) {
                menuOpened = menu->objectName() == QStringLiteral("imageRecognitionMenu");
                menu->close();
            }
        });
        QTest::mouseClick(surface, Qt::RightButton, Qt::NoModifier, surface->rect().center());
        QVERIFY(menuOpened);
        QTest::qWait(50);
        QCOMPARE(window.document().path, paths[1]);
        QTest::mouseDClick(surface, Qt::LeftButton, Qt::NoModifier, surface->rect().center());
        QTRY_VERIFY(window.isFullScreen());
        QCOMPARE(window.document().path, paths[1]);
        window.dispatch(QStringLiteral("fullscreen"));
        window.close();
    }
    void selectionDamageCoversEveryChangedPixel() {
        for (const auto format : {QImage::Format_ARGB32_Premultiplied, QImage::Format_RGBA64}) {
            ix::ImageView view;
            view.resize(600, 450);
            auto source = pattern(1800, 1400).convertToFormat(format);
            view.setImage(source);
            view.grid = true;
            view.show();
            PaintRegionProbe probe;
            view.viewport()->installEventFilter(&probe);
            for (double zoom : {.29, .73, 1.3}) {
                view.setZoom(zoom);
                view.horizontalScrollBar()->setValue(50);
                view.verticalScrollBar()->setValue(30);
                QCoreApplication::processEvents();
                const QList<QRect> selections{{150, 100, 800, 600}, {160, 110, 810, 610},
                                               {0, 0, 1, 1}, source.rect(), {}, {-30, -50, 120, 100}};
                for (const auto &selection : selections) {
                    const auto before = view.viewport()->grab().toImage();
                    probe.painted = {};
                    view.setSelection(selection);
                    QCoreApplication::processEvents();
                    QCoreApplication::sendPostedEvents(nullptr, QEvent::UpdateRequest);
                    const auto damaged = probe.painted;
                    const auto after = view.viewport()->grab().toImage();
                    QCOMPARE(before.size(), after.size());
                    const auto dpr = before.devicePixelRatio();
                    for (int y = 0; y < before.height(); ++y)
                        for (int x = 0; x < before.width(); ++x)
                            if (before.pixel(x, y) != after.pixel(x, y))
                                QVERIFY2(damaged.contains(QPoint(int(x / dpr), int(y / dpr))),
                                         qPrintable(QStringLiteral("Missed changed pixel %1,%2 at zoom %3")
                                                        .arg(x).arg(y).arg(zoom)));
                    qint64 area = 0;
                    for (const auto &rect : damaged)
                        area += qint64(rect.width()) * rect.height();
                    QVERIFY(area < qint64(view.viewport()->width()) * view.viewport()->height() / 2);
                    QSignalSpy changes(&view, &ix::ImageView::selectionChanged);
                    view.setSelection(view.selection());
                    QCOMPARE(changes.count(), 0);
                }
            }
            QCOMPARE(view.image(), source);
        }
    }
    void openFilterUsesReaderExtensionsOnly() {
        class MetadataCodec final : public ix::ImageCodec {
          public:
            mutable int capabilityQueries = 0;
            bool accepts(const QString &) const override { return false; }
            ix::ImageResult read(const QString &, int) const override { return {}; }
            QStringList extensions() const override {
                return {QStringLiteral("readerfixture"), QStringLiteral("readerfixture")};
            }
            QList<ix::FormatCapability> capabilities() const override {
                ++capabilityQueries;
                return {{QStringLiteral("Fixture"), {QStringLiteral("readerfixture")}, true, false, {}}};
            }
        };
        auto codec = std::make_shared<MetadataCodec>();
        ix::CodecRegistry registry;
        QVERIFY(!registry.cachedOpenFilter().contains(QStringLiteral("*.readerfixture")));
        registry.add(codec);
        const auto filter = registry.cachedOpenFilter();
        QCOMPARE(codec->capabilityQueries, 0);
        const auto filters = filter.split(QStringLiteral(";;"));
        QVERIFY(filters.first().contains(QStringLiteral("*.readerfixture")));
        QCOMPARE(filters.first().count(QStringLiteral("*.readerfixture")), 1);
        QVERIFY(filters.contains(QStringLiteral("READERFIXTURE (*.readerfixture)")));
        QVERIFY(filters.last().endsWith(QStringLiteral("(*)")));
        QVERIFY(filter.contains(QStringLiteral("*.png")));
        QVERIFY(filter.contains(QStringLiteral("*.apng")));
        const auto previousLanguage = ix::uiLanguage();
        const auto restore = qScopeGuard([&] { ix::setUiLanguage(previousLanguage); });
        for (const auto code : {"en", "fr"}) {
            QVERIFY(ix::setUiLanguage(QString::fromLatin1(code)));
            QCOMPARE(registry.cachedOpenFilter(), registry.openFilter());
        }
    }
    void selectionStartsOutsideImage_data() {
        QTest::addColumn<int>("edge"); QTest::addColumn<bool>("constrained");
        for (int edge = 0; edge < 8; ++edge) for (bool constrained : {false, true})
            QTest::newRow(qPrintable(QStringLiteral("edge-%1-%2").arg(edge).arg(constrained ? QStringLiteral("ratio") : QStringLiteral("free"))))
                << edge << constrained;
    }
    void selectionStartsOutsideImage() {
        QFETCH(int, edge); QFETCH(bool, constrained);
        ix::ImageView view;
        view.resize(800, 600);
        const auto source = pattern(240, 160);
        view.setImage(source); view.setZoom(edge % 2 ? .75 : 1.5);
        view.show(); QTest::qWait(20);
        auto *surface = view.viewport();
        const QPointF origin((surface->width()-source.width()*view.zoom())/2,
                             (surface->height()-source.height()*view.zoom())/2);
        const QRectF bounds(origin, QSizeF(source.size())*view.zoom());
        const auto center = bounds.center().toPoint();
        const QList<QPoint> starts{
            {qFloor(bounds.left())-25, center.y()}, {qCeil(bounds.right())+25, center.y()},
            {center.x(), qFloor(bounds.top())-25}, {center.x(), qCeil(bounds.bottom())+25},
            bounds.topLeft().toPoint()-QPoint(25,25), bounds.topRight().toPoint()+QPoint(25,-25),
            bounds.bottomLeft().toPoint()+QPoint(-25,25), bounds.bottomRight().toPoint()+QPoint(25,25)};
        const auto start = starts.at(edge);
        if (constrained) view.setSelectionAspectRatio({16,9});
        QTest::mousePress(surface, Qt::LeftButton, Qt::NoModifier, start);
        QTest::mouseMove(surface, center);
        QTest::mouseRelease(surface, Qt::LeftButton, Qt::NoModifier, center);
        const auto selected = view.selection();
        QVERIFY(!selected.isEmpty());
        QVERIFY(source.rect().contains(selected));
        if (edge==0 || edge==4 || edge==6) QCOMPARE(selected.left(),0);
        if (edge==1 || edge==5 || edge==7) QCOMPARE(selected.right(),source.width()-1);
        if (edge==2 || edge==4 || edge==5) QCOMPARE(selected.top(),0);
        if (edge==3 || edge==6 || edge==7) QCOMPARE(selected.bottom(),source.height()-1);
        if (constrained) {
            QCOMPARE(view.selectionAspectRatio(),QSize(16,9));
            QVERIFY(qAbs(qint64(selected.width())*9-qint64(selected.height())*16)<=16);
        }
        QCOMPARE(view.image(), source);
    }
    void backgroundOnlySelectionStaysEmpty() {
        ix::ImageView view; view.resize(800,600);
        const auto source=pattern(240,160); view.setImage(source); view.setZoom(1);
        view.show(); QTest::qWait(20);
        auto *surface=view.viewport();
        for (const auto end : {QPoint(100,100), QPoint(100,450)}) {
            view.setSelection({20,20,60,40});
            QTest::mousePress(surface,Qt::LeftButton,Qt::NoModifier,{20,20});
            QTest::mouseMove(surface,end);
            QTest::mouseRelease(surface,Qt::LeftButton,Qt::NoModifier,end);
            QVERIFY(view.selection().isEmpty());
        }
        view.setSelectionAspectRatio({16,9});
        QTest::mouseClick(surface,Qt::LeftButton,Qt::NoModifier,{20,20});
        QVERIFY(view.selection().isEmpty());
        QVERIFY(!view.selectionAspectRatio().isValid());
        QCOMPARE(view.image(),source);
    }
    void selectionMagnifierMouseFlow() {
        ix::ImageView view;
        view.resize(800, 600);
        view.setCentered(false);
        auto image = pattern(600, 400);
        view.setImage(image);
        view.setZoom(1);
        view.show();
        QTest::qWait(20);
        auto *surface = view.viewport();
        QTest::mousePress(surface, Qt::LeftButton, Qt::NoModifier, {80, 60});
        QTest::mouseMove(surface, {200, 160});
        QTest::mouseRelease(surface, Qt::LeftButton, Qt::NoModifier, {200, 160});
        QCOMPARE(view.selection(), QRect(80, 60, 121, 101));
        hoverAt(surface, {130, 100});
        QVERIFY(!surface->cursor().pixmap().isNull());
        auto marked = view.selection();
        QTest::mouseClick(surface, Qt::LeftButton, Qt::NoModifier, {130, 100});
        QVERIFY(view.zoom() > 4);
        QVERIFY(view.selection().isEmpty());
        QVERIFY(view.visibleImageRect().contains(marked));
        QVERIFY((view.visibleImageRect().center() - marked.center()).manhattanLength() <= 3);
        QCOMPARE(view.image(), image);
        QVERIFY(view.screenshot().save(QStringLiteral(IX_TEST_OUTPUT "/selection-zoom.png")));
    }
    void mouseSelectionClearMoveAndPan() {
        ix::ImageView view;
        view.resize(600, 450);
        view.setCentered(false);
        view.setImage(pattern(400, 300));
        view.setZoom(1);
        view.show();
        QTest::qWait(20);
        auto *surface = view.viewport();
        view.setSelection({30, 40, 90, 70});
        QTest::mousePress(surface, Qt::RightButton, Qt::NoModifier, {40, 50});
        QTest::mouseMove(surface, {60, 80});
        QTest::mouseRelease(surface, Qt::RightButton, Qt::NoModifier, {60, 80});
        QCOMPARE(view.selection(), QRect(50, 70, 90, 70));
        QTest::mouseClick(surface, Qt::LeftButton, Qt::ControlModifier, {60, 80});
        QVERIFY(view.selection().isEmpty());
        QCOMPARE(view.zoom(), 1.0);
        QTest::mouseClick(surface, Qt::LeftButton, Qt::NoModifier, {20, 20});
        QVERIFY(view.selection().isEmpty());
        view.setZoom(3);
        view.horizontalScrollBar()->setValue(200);
        view.verticalScrollBar()->setValue(200);
        QTest::mousePress(surface, Qt::RightButton, Qt::NoModifier, {50, 50});
        QTest::mouseMove(surface, {80, 90});
        QTest::mouseRelease(surface, Qt::RightButton, Qt::NoModifier, {80, 90});
        QCOMPARE(view.horizontalScrollBar()->value(), 170);
        QCOMPARE(view.verticalScrollBar()->value(), 160);
        QSignalSpy contextMenus(&view, &ix::ImageView::recognitionMenuRequested);
        QTest::mouseClick(surface, Qt::RightButton, Qt::NoModifier, {80, 90});
        QCOMPARE(contextMenus.size(), 1);
        QContextMenuEvent nativeMouse(QContextMenuEvent::Mouse, {80, 90}, surface->mapToGlobal(QPoint(80, 90)));
        QCoreApplication::sendEvent(surface, &nativeMouse);
        QCOMPARE(contextMenus.size(), 1);
        QContextMenuEvent keyboardMenu(QContextMenuEvent::Keyboard, surface->rect().center(), surface->mapToGlobal(surface->rect().center()));
        QCoreApplication::sendEvent(surface, &keyboardMenu);
        QCOMPARE(contextMenus.size(), 2);
    }
    void zoomKeepsMousePoint() {
        ix::ImageView view;
        view.resize(600, 450);
        view.setCentered(false);
        view.setImage(pattern(1200, 900));
        view.setZoom(1);
        view.show();
        QTest::qWait(20);
        view.horizontalScrollBar()->setValue(200);
        view.verticalScrollBar()->setValue(180);
        QPointF cursor(170, 140);
        QPointF pixel((cursor.x() + 200) / view.zoom(), (cursor.y() + 180) / view.zoom());
        view.zoomAt(2, cursor);
        QVERIFY(std::abs((cursor.x() + view.horizontalScrollBar()->value()) / view.zoom() - pixel.x()) < .6);
        QVERIFY(std::abs((cursor.y() + view.verticalScrollBar()->value()) / view.zoom() - pixel.y()) < .6);
    }
    void arrowSelectionAndScrollContexts() {
        ix::ImageView view;
        view.resize(600, 450);
        view.setCentered(false);
        view.setImage(pattern(400, 300));
        view.setZoom(1);
        view.show();
        view.setFocus();
        QSignalSpy navigate(&view, &ix::ImageView::navigate);
        view.setSelection({30, 40, 100, 50});
        QTest::keyClick(&view, Qt::Key_Right);
        QCOMPARE(view.selection(), QRect(31, 40, 100, 50));
        QCOMPARE(navigate.size(), 0);
        QTest::keyClick(&view, Qt::Key_Down, Qt::ShiftModifier);
        QCOMPARE(view.selection(), QRect(31, 41, 100, 50));
        QTest::keyClick(&view, Qt::Key_Right, Qt::ControlModifier);
        QCOMPARE(view.selection().size(), QSize(101, 51));
        QTest::keyClick(&view, Qt::Key_Left, Qt::ControlModifier);
        QCOMPARE(view.selection().size(), QSize(100, 50));
        QTest::keyClick(&view, Qt::Key_Down, Qt::AltModifier);
        QCOMPARE(view.selection().size(), QSize(100, 51));
        view.setZoom(3);
        view.horizontalScrollBar()->setValue(100);
        QTest::keyClick(&view, Qt::Key_Right);
        QCOMPARE(view.horizontalScrollBar()->value(), 125);
        QCOMPARE(navigate.size(), 0);
        auto mark = view.selection();
        QTest::keyClick(&view, Qt::Key_Left, Qt::ShiftModifier);
        QCOMPARE(view.selection().x(), mark.x() - 1);
        view.setSelection({});
        view.setFit(ix::ImageView::Fit::LargeOnly);
        QTest::keyClick(&view, Qt::Key_Right);
        QCOMPARE(navigate.size(), 1);
        QCOMPARE(navigate.takeFirst()[0].toInt(), 1);
    }
    void navigationSurvivesAnimationPageLoading() {
        const auto folder = dir(QStringLiteral("navigation-animation"));
        QVERIFY(QDir().mkpath(folder));
        const auto animation = folder + QStringLiteral("/a.png");
        const auto next = folder + QStringLiteral("/b.png");
        QFile file(animation);
        QVERIFY(file.open(QIODevice::WriteOnly));
        const auto fixture = ix::test::apngFixture(2, {128, 128}, 1000);
        QCOMPARE(file.write(fixture), fixture.size()); file.close();
        QVERIFY(pattern().save(next));
        ix::MainWindow window; window.show();
        auto *view = window.findChild<ix::ImageView *>();
        for (bool toolbar : {false, true}) {
            window.openPath(animation);
            QTRY_COMPARE_WITH_TIMEOUT(window.document().path, animation, 10000);
            QTRY_VERIFY_WITH_TIMEOUT(!window.isBusy(), 10000);
            window.openPath(animation, 1, false);
            QVERIFY(window.isBusy());
            if (toolbar) window.dispatch(QStringLiteral("next"));
            else view->navigate(1);
            QTRY_COMPARE_WITH_TIMEOUT(window.document().path, next, 10000);
            QTRY_VERIFY_WITH_TIMEOUT(!window.isBusy(), 10000);
        }
    }
    void keyboardFolderNavigation() {
        QStringList files;
        QDir().mkpath(dir(QStringLiteral("navigation")));
        ix::CodecRegistry registry;
        for (int i = 0; i < 8; ++i) {
            ix::ImageDocument d;
            d.pixels = pattern(64 + i, 48);
            auto path = dir(QStringLiteral("navigation/image%1.png").arg(i));
            QVERIFY(registry.save(d, path, "png", 95, true).isEmpty());
            files << path;
        }
        ix::MainWindow window;
        window.show();
        window.activateWindow();
        window.openPath(files[0]);
        QTRY_COMPARE_WITH_TIMEOUT(window.document().path, files[0], 10000);
        auto *view = window.findChild<ix::ImageView *>();
        view->setFit(ix::ImageView::Fit::LargeOnly);
        view->setFocus();
        QTest::keyClick(view, Qt::Key_Right);
        QTRY_COMPARE_WITH_TIMEOUT(window.document().path, files[1], 10000);
        QTest::keyClick(view, Qt::Key_Left);
        QTRY_COMPARE_WITH_TIMEOUT(window.document().path, files[0], 10000);
        QTest::keyClick(view, Qt::Key_PageDown);
        QTRY_COMPARE_WITH_TIMEOUT(window.document().path, files[1], 10000);
        QTest::keyClick(view, Qt::Key_PageUp);
        QTRY_COMPARE_WITH_TIMEOUT(window.document().path, files[0], 10000);
        QTest::keyClick(view, Qt::Key_Right, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(window.document().path, files[5], 10000);
        QTest::keyClick(view, Qt::Key_Home, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(window.document().path, files[0], 10000);
        // Repeated keys while asynchronous loading retain their requested steps.
        QTest::keyClick(view, Qt::Key_Right);
        QTest::keyClick(view, Qt::Key_Right);
        QTest::keyClick(view, Qt::Key_Right);
        QTRY_COMPARE_WITH_TIMEOUT(window.document().path, files[3], 10000);
        QTest::keyClick(view, Qt::Key_End, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(window.document().path, files[7], 10000);
        QTest::keyClick(view, Qt::Key_Space);
        QTRY_COMPARE_WITH_TIMEOUT(window.document().path, files[0], 10000);
        QTest::keyClick(view, Qt::Key_Backspace);
        QTRY_COMPARE_WITH_TIMEOUT(window.document().path, files[7], 10000);
        QTest::keyClick(view, Qt::Key_3, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE_WITH_TIMEOUT(window.document().path, files[4], 10000);
    }
    void keyboardZoomAndEditingFocus() {
        ix::ImageDocument d;
        d.pixels = pattern(640, 480);
        ix::CodecRegistry registry;
        auto path = dir(QStringLiteral("keyboard-zoom.png"));
        QVERIFY(registry.save(d, path, "png", 95, true).isEmpty());
        ix::MainWindow window;
        window.show();
        window.activateWindow();
        window.openPath(path);
        QTRY_VERIFY_WITH_TIMEOUT(!window.document().empty(), 10000);
        auto *view = window.findChild<ix::ImageView *>();
        view->setFocus();
        QTest::keyClick(view, Qt::Key_H, Qt::ControlModifier);
        QCOMPARE(view->zoom(), 1.0);
        QTest::keyClick(view, Qt::Key_Equal);
        QCOMPARE(view->zoom(), 1.25);
        QTest::keyClick(view, Qt::Key_Minus);
        QCOMPARE(view->zoom(), 1.0);
        QTest::keyClick(view, Qt::Key_A, Qt::ControlModifier);
        QCOMPARE(view->selection(), d.pixels.rect());
        QTest::keyClick(view, Qt::Key_A, Qt::ControlModifier);
        QVERIFY(view->selection().isEmpty());
        QTest::keyClick(view, Qt::Key_P, Qt::ShiftModifier);
        QCOMPARE(QApplication::clipboard()->text(), path);
        QTest::keyClick(view, Qt::Key_T, Qt::ShiftModifier);
        auto *zoom = window.findChild<QComboBox *>();
        QVERIFY(zoom);
        QVERIFY(zoom->hasFocus() || zoom->lineEdit()->hasFocus());
        QTest::keyClicks(zoom->lineEdit(), QStringLiteral("150"));
        QTest::keyClick(zoom->lineEdit(), Qt::Key_Return);
        QCOMPARE(view->zoom(), 1.5);
        QVERIFY(!window.isFullScreen());
        QVERIFY(view->hasFocus());
        QTest::keyClick(view, Qt::Key_T, Qt::ShiftModifier);
        QTest::keyClicks(zoom->lineEdit(), QStringLiteral("200"));
        view->setFocus(); // Accept a completed preset by leaving the editor.
        QCOMPARE(view->zoom(), 2.0);
        QTest::keyClick(view, Qt::Key_T, Qt::ShiftModifier);
        QTest::keyClicks(zoom->lineEdit(), QStringLiteral("150"));
        QTest::keyClick(zoom->lineEdit(), Qt::Key_Return);
        QCOMPARE(view->zoom(), 1.5);
        QTest::keyClick(view, Qt::Key_T, Qt::ShiftModifier);
        QTest::keyClicks(zoom->lineEdit(), QStringLiteral("900"));
        QTest::keyClick(zoom->lineEdit(), Qt::Key_Escape);
        QVERIFY(window.isVisible());
        QCOMPARE(view->zoom(), 1.5);
        QTest::keyClick(view, Qt::Key_Return);
        QTRY_VERIFY(window.isFullScreen());
        QTest::keyClick(view, Qt::Key_Escape);
        QTRY_VERIFY(!window.isFullScreen());
        QVERIFY(window.isVisible());
        auto second = dir(QStringLiteral("keyboard-zoom-second.png"));
        QVERIFY(registry.save(d, second, "png", 95, true).isEmpty());
        view->setZoom(2);
        window.findChild<QAction *>(QStringLiteral("lockZoom"))->trigger();
        window.openPath(second);
        QTRY_COMPARE_WITH_TIMEOUT(window.document().path, second, 10000);
        QCOMPARE(view->zoom(), 2.0);
        window.findChild<QAction *>(QStringLiteral("lockZoom"))->trigger();
        window.openPath(path);
        QTRY_COMPARE_WITH_TIMEOUT(window.document().path, path, 10000);
        QCOMPARE(view->zoom(), 1.0);
    }
    void keyboardHelpAndBranding() {
        ix::MainWindow window;
        window.show();
        window.activateWindow();
        QTRY_VERIFY(window.isActiveWindow());
        auto *view = window.findChild<ix::ImageView *>();
        view->setFocus();
        bool helpOpened = false, brandCorrect = false;
        QTimer::singleShot(0, &window, [&] {
            if (auto *d = window.findChild<QDialog *>(QStringLiteral("keyboardHelpDialog"))) {
                auto *table = d->findChild<QTableWidget *>(QStringLiteral("shortcutTable"));
                helpOpened = table && table->rowCount() > 40;
                d->reject();
            }
        });
        QTest::keyClick(view, Qt::Key_F1);
        QVERIFY(helpOpened);
        window.activateWindow();
        QTRY_VERIFY(window.isActiveWindow());
        view->setFocus();
        bool aboutOpened = false;
        QString aboutText;
        QTimer aboutDriver;
        connect(&aboutDriver, &QTimer::timeout, &window, [&] {
            // QMessageBox::about can be modeless on macOS. Observe the visible
            // window instead of requiring activeModalWidget or synchronous exec.
            for (auto *widget : QApplication::topLevelWidgets())
                if (auto *dialog = qobject_cast<QMessageBox *>(widget); dialog && dialog->isVisible()) {
                    aboutOpened = true;
                    aboutText = dialog->text();
                    brandCorrect = aboutText.contains(QStringLiteral("Von IrfanView und nomacs inspiriert.")) &&
                                   !aboutText.contains(QStringLiteral("Reimplementierung"));
                    aboutDriver.stop();
                    dialog->accept();
                    break;
                }
        });
        aboutDriver.start(10);
        QTest::keyClick(view, Qt::Key_A);
        QTRY_VERIFY_WITH_TIMEOUT(aboutOpened, 2000);
        QVERIFY2(brandCorrect, qPrintable(aboutText));
        QVERIFY(window.findChild<QAction *>(QStringLiteral("zoomIn"))
                    ->shortcuts()
                    .contains(QKeySequence(QStringLiteral("="))));
        QVERIFY(window.findChild<QAction *>(QStringLiteral("rename"))
                    ->shortcuts()
                    .contains(QKeySequence(Qt::Key_F6)));
        QVERIFY(window.findChild<QAction *>(QStringLiteral("copy"))
                    ->shortcuts()
                    .contains(QKeySequence(QStringLiteral("Ctrl+Insert"))));
    }
    void rotationIdentityAndMetadata() {
        auto source = pattern(73, 49).convertToFormat(QImage::Format_RGBA64);
        source.setText(QStringLiteral("Description"), QStringLiteral("precision fixture"));
        source.setPixelColor(3, 2, QColor::fromRgba64(231, 65432, 117, 0));
        for (double angle : {0.0, 360.0, -360.0})
            for (bool fast : {false, true}) {
                ix::RotationOptions o;
                o.angle = angle;
                o.fastMethod = fast;
                o.selectOriginal = true;
                auto r = ix::rotateImage(source, o);
                QCOMPARE(r.pixels, source);
                QCOMPARE(r.selection, source.rect());
                QCOMPARE(r.pixels.colorSpace(), source.colorSpace());
                QCOMPARE(r.pixels.dotsPerMeterX(), source.dotsPerMeterX());
                QCOMPARE(r.pixels.text(QStringLiteral("Description")),
                         source.text(QStringLiteral("Description")));
            }
    }
    void rotationCanvasAndAlpha() {
        QImage source(80, 40, QImage::Format_RGB32);
        source.fill(Qt::white);
        for (bool fast : {false, true}) {
            ix::RotationOptions o;
            o.angle = 45;
            o.antialias = false;
            o.fastMethod = fast;
            o.background = Qt::red;
            auto expanded = ix::rotateImage(source, o);
            QVERIFY(expanded.pixels.width() > 80);
            QVERIFY(expanded.pixels.height() > 40);
            QCOMPARE(expanded.pixels.pixelColor(0, 0), QColor(Qt::red));
            o.keepCanvas = true;
            auto cropped = ix::rotateImage(source, o);
            QCOMPARE(cropped.pixels.size(), source.size());
            QCOMPARE(cropped.pixels.pixelColor(79, 0), QColor(Qt::red));
            o.originalAsBackground = true;
            auto layered = ix::rotateImage(source, o);
            QCOMPARE(layered.pixels.pixelColor(79, 0), QColor(Qt::white));
            source = source.convertToFormat(QImage::Format_ARGB32);
            o.keepCanvas = false;
            o.originalAsBackground = false;
            auto alpha = ix::rotateImage(source, o);
            QCOMPARE(alpha.pixels.pixelColor(0, 0).alpha(), 0);
            source = source.convertToFormat(QImage::Format_RGB32);
        }
    }
    void rotationSamplingAndSharpen() {
        auto source = pattern(43, 31);
        ix::RotationOptions o;
        o.angle = 31.7;
        o.antialias = false;
        auto nearest = ix::rotateImage(source, o).pixels;
        o.antialias = true;
        auto smooth = ix::rotateImage(source, o).pixels;
        QVERIFY(nearest != smooth);
        o.sharpen = true;
        QVERIFY(ix::rotateImage(source, o).pixels != smooth);
        o.angle = std::numeric_limits<double>::quiet_NaN();
        QVERIFY_EXCEPTION_THROWN(ix::rotateImage(source, o), std::runtime_error);
        o.angle = 361;
        QVERIFY_EXCEPTION_THROWN(ix::rotateImage(source, o), std::runtime_error);
    }
    void maximalRotationSelection() {
        QCOMPARE(ix::maximalOriginalRect({100, 50}, {100, 50}, 0), QRect(0, 0, 100, 50));
        QCOMPARE(ix::maximalOriginalRect({100, 50}, {50, 100}, 90), QRect(0, 0, 50, 100));
        auto square = ix::maximalOriginalRect({100, 100}, {142, 142}, 45);
        QCOMPARE(square.size(), QSize(70, 70));
        for (double angle : {-73.0, -45.0, -12.5, 3.0, 25.0, 60.0, 89.0}) {
            ix::RotationOptions o;
            o.angle = angle;
            o.selectOriginal = true;
            auto r = ix::rotateImage(pattern(140, 80), o);
            QVERIFY(!r.selection.isEmpty());
            QVERIFY(r.pixels.rect().contains(r.selection));
            const double c = std::abs(std::cos(angle * std::numbers::pi / 180)),
                         sine = std::abs(std::sin(angle * std::numbers::pi / 180));
            // Include pixel-boundary coordinates and the integer centering offset.
            const double a = r.selection.width() / 2.0 +
                             std::abs(r.selection.x() + r.selection.width() / 2.0 - r.pixels.width() / 2.0);
            const double b = r.selection.height() / 2.0 +
                             std::abs(r.selection.y() + r.selection.height() / 2.0 - r.pixels.height() / 2.0);
            QVERIFY2(c * a + sine * b <= 70.00001 && sine * a + c * b <= 40.00001,
                     qPrintable(QString::number(angle)));
        }
    }
    void selectionMaskExactness() {
        auto source = pattern(13, 9).convertToFormat(QImage::Format_RGBA64);
        source.setPixelColor(1, 1, QColor::fromRgba64(127, 61357, 8191, 0));
        source.setText(QStringLiteral("Comment"), QStringLiteral("mask"));
        QRect selected(3, 2, 6, 4);
        auto paintWhite = [](const QImage &input) {
            auto out = input.convertToFormat(QImage::Format_RGBA64);
            out.fill(Qt::white);
            return out;
        };
        for (bool inverted : {false, true}) {
            auto output = ix::applySelectionEffect(source, selected, inverted, paintWhite);
            for (int y = 0; y < 9; ++y)
                for (int x = 0; x < 13; ++x) {
                    bool changed = selected.contains(x, y) != inverted;
                    QCOMPARE(output.pixelColor(x, y), changed ? QColor(Qt::white) : source.pixelColor(x, y));
                }
            QCOMPARE(output.colorSpace(), source.colorSpace());
            QCOMPARE(output.dotsPerMeterX(), source.dotsPerMeterX());
            QCOMPARE(output.text(QStringLiteral("Comment")), QStringLiteral("mask"));
        }
        QVERIFY_EXCEPTION_THROWN(
            ix::applySelectionEffect(source, selected, false,
                                     [](const QImage &) { return QImage(1, 1, QImage::Format_ARGB32); }),
            std::runtime_error);
    }
    void maximizeSelection() {
        QCOMPARE(ix::centeredMaximalSelection({640, 480}, {80, 40}), QRect(0, 80, 640, 320));
        QCOMPARE(ix::centeredMaximalSelection({640, 480}, {40, 80}), QRect(200, 0, 240, 480));
        QVERIFY(ix::centeredMaximalSelection({640, 480}, {}).isEmpty());
    }
    void rotationDialogControls() {
        ix::RotationDialog dialog(pattern());
        dialog.show();
        auto *angle = dialog.findChild<QDoubleSpinBox *>(QStringLiteral("angle"));
        QVERIFY(angle);
        QCOMPARE(angle->value(), 45.0);
        QVERIFY(dialog.options().antialias);
        QVERIFY(!dialog.options().keepCanvas);
        QCOMPARE(dialog.options().sharpenAmount, 20);
        auto *canvas = dialog.findChild<QCheckBox *>(QStringLiteral("keepCanvas"));
        auto *background = dialog.findChild<QCheckBox *>(QStringLiteral("originalBackground"));
        QVERIFY(!background->isEnabled());
        canvas->setChecked(true);
        QVERIFY(background->isEnabled());
        auto *sharpen = dialog.findChild<QCheckBox *>(QStringLiteral("sharpen"));
        auto *amount = dialog.findChild<QSpinBox *>(QStringLiteral("sharpenAmount"));
        QVERIFY(!amount->isEnabled());
        sharpen->setChecked(true);
        QVERIFY(amount->isEnabled());
        amount->setValue(45);
        QCOMPARE(dialog.options().sharpenAmount, 45);
        QTest::keyClick(angle, Qt::Key_Up, Qt::ControlModifier);
        QCOMPARE(angle->value(), 46.0);
        QTest::keyClick(angle, Qt::Key_Down);
        QCOMPARE(angle->value(), 45.9);
        auto *original = dialog.findChild<QWidget *>(QStringLiteral("rotationOriginal"));
        QTest::mousePress(original, Qt::LeftButton, Qt::NoModifier, QPoint(35, 45));
        QTest::mouseMove(original, QPoint(135, 95));
        QTest::mouseRelease(original, Qt::LeftButton, Qt::NoModifier, QPoint(135, 95));
        QVERIFY(std::abs(angle->value() + 26.6) < .1);
        QTest::mouseClick(dialog.findChild<QWidget *>(QStringLiteral("rotationResult")), Qt::RightButton);
        QCOMPARE(angle->value(), 0.0);
        QTest::mouseClick(original, Qt::RightButton);
        QCOMPARE(dialog.result(), int(QDialog::Accepted));
    }
    void selectionHistoryAndInversion() {
        ix::ImageDocument source;
        source.pixels = pattern();
        ix::CodecRegistry registry;
        auto path = dir(QStringLiteral("selection-history.png"));
        QVERIFY(registry.save(source, path, "png", 95, true).isEmpty());
        ix::MainWindow window;
        window.openPath(path);
        QTRY_VERIFY_WITH_TIMEOUT(!window.document().empty(), 10000);
        auto *view = window.findChild<ix::ImageView *>();
        QVERIFY(view);
        QRect selected(7, 9, 20, 10);
        view->setSelection(selected);
        view->setSelection({});
        window.dispatch(QStringLiteral("restoreSelection"));
        QCOMPARE(view->selection(), selected);
        window.dispatch(QStringLiteral("maximizeSelection"));
        QCOMPARE(view->selection(), QRect(0, 8, 64, 32));
        view->setSelection(selected);
        window.dispatch(QStringLiteral("crop"));
        QTRY_COMPARE_WITH_TIMEOUT(window.document().pixels.size(), selected.size(), 10000);
        QVERIFY(view->selection().isEmpty());
        window.dispatch(QStringLiteral("undo"));
        QTRY_VERIFY_WITH_TIMEOUT(!window.isBusy(), 10000);
        QCOMPARE(window.document().pixels.size(), QSize(64, 48));
        QCOMPARE(view->selection(), selected);
        window.dispatch(QStringLiteral("redo"));
        QTRY_VERIFY_WITH_TIMEOUT(!window.isBusy(), 10000);
        QCOMPARE(window.document().pixels.size(), selected.size());
        QVERIFY(view->selection().isEmpty());
        window.dispatch(QStringLiteral("undo"));
        QTRY_VERIFY_WITH_TIMEOUT(!window.isBusy(), 10000);
        window.dispatch(QStringLiteral("invertSelection"));
        QVERIFY(window.findChild<QAction *>(QStringLiteral("invertSelection"))->isChecked());
        window.dispatch(QStringLiteral("negativeAll"));
        QTRY_VERIFY_WITH_TIMEOUT(window.document().modified, 10000);
        auto output = window.document().pixels;
        QCOMPARE(output.pixelColor(8, 10), source.pixels.pixelColor(8, 10));
        auto before = source.pixels.pixelColor(0, 0), after = output.pixelColor(0, 0);
        QCOMPARE(after.red(), 255 - before.red());
        QCOMPARE(after.green(), 255 - before.green());
        window.dispatch(QStringLiteral("undo"));
        QTRY_VERIFY_WITH_TIMEOUT(!window.isBusy(), 10000);
        QCOMPARE(window.document().pixels, source.pixels);
        QCOMPARE(view->selection(), selected);
    }
    void visibleCropUsesOriginalPixels() {
        ix::ImageDocument d;
        d.pixels = pattern(1400, 1000);
        ix::CodecRegistry registry;
        auto path = dir(QStringLiteral("viewport.png"));
        QVERIFY(registry.save(d, path, "png", 95, true).isEmpty());
        ix::MainWindow window;
        window.show();
        window.openPath(path);
        QTRY_VERIFY_WITH_TIMEOUT(!window.document().empty(), 10000);
        auto *view = window.findChild<ix::ImageView *>();
        view->setZoom(2);
        view->horizontalScrollBar()->setValue(213);
        view->verticalScrollBar()->setValue(147);
        auto r = view->visibleImageRect();
        QVERIFY(r.width() < 1400);
        QVERIFY(r.height() < 1000);
        QVERIFY(r.x() > 0);
        QVERIFY(window.findChild<QAction *>(QStringLiteral("cropViewport"))->isEnabled());
        window.dispatch(QStringLiteral("cropViewport"));
        QTRY_COMPARE_WITH_TIMEOUT(window.document().pixels.size(), r.size(), 10000);
        QCOMPARE(window.document().pixels, d.pixels.copy(r));
        window.dispatch(QStringLiteral("undo"));
        QTRY_VERIFY_WITH_TIMEOUT(!window.isBusy(), 10000);
        QCOMPARE(window.document().pixels, d.pixels);
    }
    void rotateCommandWorker() {
        ix::MainWindow window;
        ix::ImageDocument d;
        d.pixels = pattern(80, 40);
        ix::CodecRegistry registry;
        auto path = dir(QStringLiteral("dialog-rotation.png"));
        QVERIFY(registry.save(d, path, "png", 95, true).isEmpty());
        window.openPath(path);
        QTRY_VERIFY_WITH_TIMEOUT(!window.document().empty(), 10000);
        auto *view = window.findChild<ix::ImageView *>();
        QRect old(5, 5, 20, 10);
        view->setSelection(old);
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<ix::RotationDialog *>();
            QVERIFY(dialog);
            dialog->findChild<QDoubleSpinBox *>(QStringLiteral("angle"))->setValue(45);
            dialog->findChild<QCheckBox *>(QStringLiteral("selectOriginal"))->setChecked(true);
            dialog->accept();
        });
        window.dispatch(QStringLiteral("rotate"));
        QTRY_VERIFY_WITH_TIMEOUT(window.document().modified, 10000);
        QVERIFY(!view->selection().isEmpty());
        auto rotated = window.document().pixels;
        auto mark = view->selection();
        window.dispatch(QStringLiteral("undo"));
        QTRY_VERIFY_WITH_TIMEOUT(!window.isBusy(), 10000);
        QCOMPARE(window.document().pixels, d.pixels);
        QCOMPARE(view->selection(), old);
        window.dispatch(QStringLiteral("redo"));
        QTRY_VERIFY_WITH_TIMEOUT(!window.isBusy(), 10000);
        QCOMPARE(window.document().pixels, rotated);
        QCOMPARE(view->selection(), mark);
    }

    void automaticSelectionWorker() {
        ix::ImageDocument d;
        d.pixels = QImage(100, 80, QImage::Format_RGB32);
        d.pixels.fill(Qt::white);
        QPainter painter(&d.pixels);
        painter.fillRect(20, 15, 60, 50, Qt::blue);
        painter.end();
        ix::CodecRegistry registry;
        auto path = dir(QStringLiteral("automatic-selection.png"));
        QVERIFY(registry.save(d, path, "png", 95, true).isEmpty());
        ix::MainWindow window;
        window.openPath(path);
        QTRY_VERIFY_WITH_TIMEOUT(!window.document().empty(), 10000);
        window.dispatch(QStringLiteral("autoSelect"));
        auto *view = window.findChild<ix::ImageView *>();
        QTRY_COMPARE_WITH_TIMEOUT(view->selection(), QRect(20, 15, 60, 50), 10000);
        QVERIFY(!window.document().modified);
        QCOMPARE(window.document().pixels, d.pixels);
    }
    void colorPickerShowsDocumentPixel() {
        // A known pixel through the real dialog: swatch values must match the
        // stored document pixel exactly, not a display derivative.
        QImage image(8, 8, QImage::Format_ARGB32);
        image.fill(QColor(18, 52, 86, 255));
        image.setPixelColor(3, 5, QColor(0x11, 0x22, 0x33, 255));
        {
            QTimer dialogTimer;
            dialogTimer.setSingleShot(true);
            QObject::connect(&dialogTimer, &QTimer::timeout, this, [] {
                auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                QCOMPARE(dialog->objectName(), QStringLiteral("colorPickerDialog"));
                auto *hex = dialog->findChild<QLineEdit *>(QStringLiteral("colorPickerHex"));
                auto *rgb = dialog->findChild<QLineEdit *>(QStringLiteral("colorPickerRgb"));
                QVERIFY(hex && rgb);
                QCOMPARE(hex->text(), QStringLiteral("#112233"));
                QCOMPARE(rgb->text(), QStringLiteral("17, 34, 51"));
                QCOMPARE(dialog->findChild<QLabel *>(QStringLiteral("colorPickerPosition"))->text(),
                         QStringLiteral("Pixel (3, 5)"));
                QVERIFY(!dialog->findChild<QLabel *>(QStringLiteral("colorPickerAlpha")));
                dialog->reject();
            });
            dialogTimer.start(0);
            ix::colorPickerDialog(nullptr, image, {3, 5});
        }
        // Alpha channel surfaces only when the pixel is not opaque.
        image.setPixelColor(3, 5, QColor(0x11, 0x22, 0x33, 128));
        {
            QTimer dialogTimer;
            dialogTimer.setSingleShot(true);
            QObject::connect(&dialogTimer, &QTimer::timeout, this, [] {
                auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                auto *alpha = dialog->findChild<QLabel *>(QStringLiteral("colorPickerAlpha"));
                QVERIFY(alpha);
                QVERIFY(alpha->text().contains(QStringLiteral("128")));
                dialog->reject();
            });
            dialogTimer.start(0);
            ix::colorPickerDialog(nullptr, image, {3, 5});
        }
    }
    void colorPickerMenuAndPickFlow() {
        // Menu entry, context entry, mode lifecycle and the click pipeline.
        const auto path = dir(QStringLiteral("picker.png"));
        QImage source(64, 48, QImage::Format_ARGB32);
        source.fill(QColor(10, 20, 30, 255));
        source.setPixelColor(7, 9, QColor(0xAA, 0xBB, 0xCC, 255));
        QVERIFY(source.save(path));
        ix::MainWindow window;
        window.openPath(path);
        QTRY_VERIFY_WITH_TIMEOUT(!window.document().empty(), 10000);
        auto *menuAction = window.findChild<QAction *>(QStringLiteral("colorPicker"));
        QVERIFY(menuAction);
        QVERIFY(menuAction->isEnabled());
        auto *view = window.findChild<ix::ImageView *>();
        QVERIFY(view);
        QVERIFY(!view->colorPicking());
        window.dispatch(QStringLiteral("colorPicker"));
        QVERIFY(view->colorPicking());
        QTest::keyClick(view->viewport(), Qt::Key_Escape);
        QVERIFY(!view->colorPicking());
        window.dispatch(QStringLiteral("colorPicker"));
        QVERIFY(view->colorPicking());
        // A click outside the image cancels instead of picking.
        QTest::mouseClick(view->viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(-10, -10));
        QVERIFY(!view->colorPicking());
        window.dispatch(QStringLiteral("colorPicker"));
        QVERIFY(view->colorPicking());
        // Pick the known pixel through the real view pipeline.
        QTimer pickTimer;
        pickTimer.setSingleShot(true);
        QObject::connect(&pickTimer, &QTimer::timeout, this, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            QCOMPARE(dialog->objectName(), QStringLiteral("colorPickerDialog"));
            QCOMPARE(dialog->findChild<QLineEdit *>(QStringLiteral("colorPickerHex"))->text(),
                     QStringLiteral("#AABBCC"));
            dialog->reject();
        });
        pickTimer.start(0);
        view->setZoom(1.0);
        QTRY_VERIFY_WITH_TIMEOUT(view->visibleImageRect().contains(QPoint(7, 9)), 10000);
        const QPoint viewportPoint = view->visibleImageRect().topLeft() + QPoint(7, 9);
        QTest::mouseClick(view->viewport(), Qt::LeftButton, Qt::NoModifier, viewportPoint);
        QTRY_VERIFY_WITH_TIMEOUT(!view->colorPicking(), 10000);
        // Never let the dialog timer outlive this test: a pending singleShot
        // would otherwise close the next test's dialog.
        pickTimer.stop();
    }
    void histogramWorker() {
        QTimer::singleShot(0, this, [] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            auto close = qScopeGuard([dialog] { dialog->reject(); });
            auto *chart = dialog->findChild<QWidget *>(QStringLiteral("histogramChart"));
            QVERIFY(chart);
            QTRY_VERIFY_WITH_TIMEOUT(!chart->accessibleDescription().isEmpty(), 10000);
            QVERIFY(dialog->grab().save(QStringLiteral(IX_TEST_OUTPUT "/histogram-dialog.png")));
            dialog->reject();
        });
        ix::histogramDialog(nullptr, pattern(640, 480));
        // Closing immediately cancels row scanning before joining the worker.
        QTimer::singleShot(0, this, [] {
            auto *d = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(d);
            d->reject();
        });
        ix::histogramDialog(nullptr, pattern(1000, 1000));
    }
    void jpegLossless() {
        ix::ImageDocument d;
        d.pixels = pattern(64, 48);
        ix::CodecRegistry registry;
        auto source = dir(QStringLiteral("lossless.jpg")), rotated = dir(QStringLiteral("rotated.jpg")),
             restored = dir(QStringLiteral("restored.jpg"));
        QVERIFY(registry.save(d, source, "jpeg", 95, true).isEmpty());
        QVERIFY(ix::transformJpeg(source, rotated, ix::JpegTransform::Right).isEmpty());
        QVERIFY(ix::transformJpeg(rotated, restored, ix::JpegTransform::Left).isEmpty());
        auto original = registry.read(source), result = registry.read(restored);
        QVERIFY(original.ok() && result.ok());
        QCOMPARE(original.document.pixels, result.document.pixels);
        QVERIFY(!ix::transformJpeg(source, dir(QStringLiteral("invalidCrop.jpg")), ix::JpegTransform::Crop,
                                   {1, 1, 20, 20})
                     .isEmpty());
    }
    void metadataFallbackKeepsExportWarnings_data() {
        QTest::addColumn<QByteArray>("marker");
        QTest::newRow("plain") << QByteArray();
        QTest::newRow("exif") << QByteArray("Exif marker");
        QTest::newRow("xmp") << QByteArray("http://ns.adobe.com/xap/");
        QTest::newRow("iptc") << QByteArray("Photoshop 3.0");
    }
    void metadataFallbackKeepsExportWarnings() {
        QFETCH(QByteArray, marker);
        const auto path = dir(QStringLiteral("metadata-fallback.ppm"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        // PPM is decoded by Qt but unsupported by Exiv2. Comment markers must
        // still trigger the conservative loss warning when metadata is absent.
        const auto bytes = QByteArray("P6\n# ") + marker + "\n2 1\n255\n" + QByteArray(6, char(100));
        QCOMPARE(file.write(bytes), qint64(bytes.size()));
        file.close();
        const auto result = ix::CodecRegistry().read(path);
        QVERIFY2(result.ok(), qPrintable(result.error));
        QVERIFY(!result.document.metadata);
        QCOMPARE(result.document.sourceHasExif, !marker.isEmpty());
        QCOMPARE(result.document.pixels.size(), QSize(2, 1));
        QCOMPARE(result.document.pixels.pixelColor(0, 0), QColor(100, 100, 100));
        const auto losses = ix::CodecRegistry::exportLosses(result.document, "png");
        QCOMPARE(losses.isEmpty(), marker.isEmpty());
        const auto target = dir(QStringLiteral("metadata-fallback-export.png"));
        const auto error = ix::CodecRegistry().save(result.document, target, "png", 95, false);
        QCOMPARE(error.isEmpty(), marker.isEmpty());
        QCOMPARE(QFileInfo::exists(target), marker.isEmpty());
        if (marker.isEmpty()) QVERIFY(QFile::remove(target));
    }
    void metadataStreamsUnicodeReadOnlyFiles() {
#ifdef IX_TEST_EXIV2
        QByteArray bytes;
        QBuffer buffer(&bytes);
        QVERIFY(buffer.open(QIODevice::WriteOnly));
        QVERIFY(pattern().save(&buffer, "JPEG"));
        auto image = Exiv2::ImageFactory::open(reinterpret_cast<const Exiv2::byte *>(bytes.constData()),
                                               size_t(bytes.size()));
        image->readMetadata();
        image->exifData()["Exif.Image.Make"] = "IxView streaming fixture";
        image->iptcData()["Iptc.Application2.Caption"] = "Metadata range reading";
        image->xmpData()["Xmp.dc.description"] = "Read only Unicode file";
        image->writeMetadata();
        auto &io = image->io();
        io.open();
        const auto encoded = io.read(io.size());
        const auto path = dir(QStringLiteral("元画像-é-읽기.jpg"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
#if EXIV2_TEST_VERSION(0, 28, 0)
        QCOMPARE(file.write(reinterpret_cast<const char *>(encoded.c_data()), qint64(encoded.size())),
                 qint64(encoded.size()));
#else
        QCOMPARE(file.write(reinterpret_cast<const char *>(encoded.pData_), qint64(encoded.size_)),
                 qint64(encoded.size_));
#endif
        // Valid JPEG metadata precedes the pixel stream; trailing payload must
        // not require copying the entire file merely to inspect those tags.
        const QByteArray padding(1024 * 1024, 'x');
        for (int i = 0; i < 16; ++i)
            QCOMPARE(file.write(padding), qint64(padding.size()));
        file.close();
        QVERIFY(file.setPermissions(QFile::ReadOwner | QFile::ReadUser));
        const auto restore = qScopeGuard([&] { file.setPermissions(QFile::ReadOwner | QFile::WriteOwner); });
        QString warning;
        const auto metadata = ix::readMetadata(path, warning);
        QVERIFY2(metadata, qPrintable(warning));
        QVERIFY(metadata->nativeBytes > 0);
        QVERIFY(metadata->hasExif && metadata->hasIptc && metadata->hasXmp);
        QCOMPARE(metadata->tags.value(QStringLiteral("Exif.Image.Make")), QStringLiteral("IxView streaming fixture"));
        QCOMPARE(metadata->tags.value(QStringLiteral("Iptc.Application2.Caption")), QStringLiteral("Metadata range reading"));
        QVERIFY(metadata->tags.value(QStringLiteral("Xmp.dc.description")).contains(QStringLiteral("Read only Unicode file")));
        QVERIFY(file.open(QIODevice::ReadOnly));
#if EXIV2_TEST_VERSION(0, 28, 0)
        QCOMPARE(file.size(), qint64(encoded.size()) + 16 * 1024 * 1024);
#else
        QCOMPARE(file.size(), qint64(encoded.size_) + 16 * 1024 * 1024);
#endif
        QVERIFY(file.seek(file.size() - padding.size()));
        QCOMPARE(file.readAll(), padding);
        file.close();
        const auto empty = dir(QStringLiteral("metadata-empty.jpg"));
        QFile invalid(empty);
        QVERIFY(invalid.open(QIODevice::WriteOnly));
        invalid.close();
        warning.clear();
        QVERIFY(!ix::readMetadata(empty, warning));
        QVERIFY(!warning.isEmpty());
        ix::ImageDocument document;
        document.pixels = QImage(600, 400, QImage::Format_RGB32);
        quint32 state = 42;
        for (int y = 0; y < document.pixels.height(); ++y) {
            auto *row = reinterpret_cast<QRgb *>(document.pixels.scanLine(y));
            for (int x = 0; x < document.pixels.width(); ++x) {
                state = state * 1664525u + 1013904223u;
                row[x] = qRgb(state >> 24, state >> 16, state >> 8);
            }
        }
        document.metadata = metadata;
        document.sourceHasExif = true;
        const auto png = dir(QStringLiteral("metadata-buffer-boundaries.png"));
        ix::CodecRegistry registry;
        QVERIFY(registry.save(document, png, "png", 95, true).isEmpty());
        QVERIFY(QFileInfo(png).size() > 64 * 1024);
        warning.clear();
        const auto pngMetadata = ix::readMetadata(png, warning);
        QVERIFY2(pngMetadata, qPrintable(warning));
        QVERIFY(pngMetadata->hasExif && pngMetadata->hasIptc && pngMetadata->hasXmp);
        QCOMPARE(pngMetadata->tags.value(QStringLiteral("Exif.Image.Make")),
                 metadata->tags.value(QStringLiteral("Exif.Image.Make")));
        QCOMPARE(pngMetadata->tags.value(QStringLiteral("Iptc.Application2.Caption")),
                 metadata->tags.value(QStringLiteral("Iptc.Application2.Caption")));
        QCOMPARE(pngMetadata->tags.value(QStringLiteral("Xmp.dc.description")),
                 metadata->tags.value(QStringLiteral("Xmp.dc.description")));
#else
        QSKIP("Exiv2 not built");
#endif
    }
    void exifOrientation() {
#ifdef IX_TEST_EXIV2
        QImage image = pattern(64, 48);
        QByteArray bytes;
        QBuffer b(&bytes);
        b.open(QIODevice::WriteOnly);
        QVERIFY(image.save(&b, "JPEG"));
        auto ex = Exiv2::ImageFactory::open(reinterpret_cast<const Exiv2::byte *>(bytes.constData()),
                                            size_t(bytes.size()));
        ex->readMetadata();
        ex->exifData()["Exif.Image.Orientation"] = uint16_t(6);
        ex->exifData()["Exif.Image.Make"] = "IxView Fixture";
        ex->exifData()["Exif.Photo.DateTimeOriginal"] = "2026:10:17 12:34:56";
        ex->writeMetadata();
        auto &io = ex->io();
        io.open();
        auto buffer = io.read(io.size());
        QFile file(dir(QStringLiteral("oriented.jpg")));
        QVERIFY(file.open(QIODevice::WriteOnly));
#if EXIV2_TEST_VERSION(0, 28, 0)
        file.write(reinterpret_cast<const char *>(buffer.c_data()), qint64(buffer.size()));
#else
        file.write(reinterpret_cast<const char *>(buffer.pData_), qint64(buffer.size_));
#endif
        file.close();
        ix::CodecRegistry registry;
        auto read = registry.read(file.fileName());
        QVERIFY2(read.ok(), qPrintable(read.error));
        QCOMPARE(read.document.pixels.size(), QSize(48, 64));
        QVERIFY(read.document.metadata);
        auto out = dir(QStringLiteral("oriented.png"));
        auto error = registry.save(read.document, out, "png", 95, true);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        auto reread = registry.read(out);
        QVERIFY2(reread.ok(), qPrintable(reread.error));
        QCOMPARE(reread.document.pixels.size(), read.document.pixels.size());
        QCOMPARE(reread.document.pixels, read.document.pixels);
        QCOMPARE(reread.document.metadata->tags.value(QStringLiteral("Exif.Image.Make")),
                 QStringLiteral("IxView Fixture"));
        QCOMPARE(reread.document.metadata->tags.value(QStringLiteral("Exif.Image.Orientation")),
                 QStringLiteral("1"));
#else
        QSKIP("Exiv2 not built");
#endif
    }
    void roundTripFormats_data() {
        QTest::addColumn<QByteArray>("format");
        QSet<QByteArray> added;
        for (auto f : QImageWriter::supportedImageFormats()) {
            if (f == "jpg" || f == "tif" || f == "jpe" || f == "icns")
                continue;
            if (!added.contains(f)) {
                QTest::newRow(f.constData()) << f;
                added.insert(f);
            }
        }
    }
    void roundTripFormats() {
        QFETCH(QByteArray, format);
        ix::ImageDocument d;
        d.pixels = pattern();
        ix::CodecRegistry registry;
        auto path = dir(QStringLiteral("roundtrip.") + QString::fromLatin1(format));
        auto error = registry.save(d, path, format, 95, true);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        auto read = registry.read(path);
        QVERIFY2(read.ok(), qPrintable(read.error));
        QCOMPARE(read.document.pixels.size(), d.pixels.size());
        QVERIFY2(!read.document.format.isEmpty(), "Decoded document lost its detected format");
    }
    void renderUi() {
        QApplication::setFont(ix::referenceFont(9));
        QApplication::setStyle(QStyleFactory::create(QStringLiteral("windows")));
        ix::MainWindow window;
        window.resize(980, 662);
        window.show();
        ix::ImageDocument document;
        document.pixels = pattern(640, 480);
        ix::CodecRegistry registry;
        auto path = dir(QStringLiteral("display.png"));
        QVERIFY(registry.save(document, path, "png", 95, true).isEmpty());
        window.openPath(path);
        QTRY_VERIFY_WITH_TIMEOUT(!window.document().empty(), 10000);
        QVERIFY(window.grab().save(QStringLiteral(IX_TEST_OUTPUT "/main-window.png")));
        ix::ResizeDialog resize({640, 480}, 96, &window);
        resize.show();
        QTest::qWait(30);
        QVERIFY(resize.grab().save(QStringLiteral(IX_TEST_OUTPUT "/resize-dialog.png")));
        resize.hide();
        ix::ColorDialog colors(document.pixels, &window);
        colors.show();
        QTest::qWait(30);
        QVERIFY(colors.grab().save(QStringLiteral(IX_TEST_OUTPUT "/color-dialog.png")));
        colors.hide();
        ix::RotationDialog rotation(document.pixels, &window);
        rotation.show();
        QTest::qWait(30);
        QVERIFY(rotation.grab().save(QStringLiteral(IX_TEST_OUTPUT "/rotation-dialog.png")));
        rotation.hide();
    }
    void writeReports() {
        ix::CodecRegistry registry;
        QJsonArray formats;
        for (const auto &f : registry.capabilities()) {
            formats.append(
                QJsonObject{{QStringLiteral("format"), f.name},
                            {QStringLiteral("extensions"), QJsonArray::fromStringList(f.extensions)},
                            {QStringLiteral("read"), f.read},
                            {QStringLiteral("write"), f.write},
                            {QStringLiteral("backend"), f.library}});
        }
        QDir().mkpath(QStringLiteral(IX_TEST_OUTPUT));
        QFile report(QStringLiteral(IX_TEST_OUTPUT "/format-capabilities.json"));
        QVERIFY(report.open(QIODevice::WriteOnly));
        report.write(QJsonDocument(formats).toJson());
        ix::ImageDocument d;
        d.pixels = pattern(640, 480);
        registry.save(d, QStringLiteral(IX_TEST_OUTPUT "/reference-pattern.png"), "png", 95, true);
    }
};
int main(int argc, char **argv) {
    ix::Application app(argc, argv);
    ix::configureDesktopAppearance();
    // Offscreen has no native Windows theme handles.
    QApplication::setStyle(QStyleFactory::create(QStringLiteral("windows")));
    IxTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "test_ixview.moc"
