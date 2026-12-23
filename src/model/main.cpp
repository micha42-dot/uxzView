// SPDX-License-Identifier: GPL-3.0-or-later
#include "canvas.h"
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QLabel>
#include <QLockFile>
#include <QUuid>
#include <QMainWindow>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QSaveFile>
#include <QShortcut>
#include <QStatusBar>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtConcurrentRun>

namespace ix3d {
bool german = true;
QString msg(const char *de, const char *en) {
    return QString::fromUtf8(german ? de : en);
}
bool supported(const QString &path) {
    auto suffix = QFileInfo(path).suffix().toLower();
    return suffix == "glb" || suffix == "gltf";
}
bool savePng(const QImage &image, const QString &path) {
    QSaveFile output(path);
    return !image.isNull() && output.open(QIODevice::WriteOnly) && image.save(&output, "PNG") &&
           output.commit();
}
class Window final : public QMainWindow {
    Canvas *view = new Canvas;
    QToolBar *bar = addToolBar("3D");
    QLabel *details = new QLabel;
    QLabel *hint = new QLabel;
    QFutureWatcher<Model> worker;
    QString current, requested, loaded;
    bool busy = false;
    QStringList files;
    QAction *png = nullptr;
    QComboBox *lighting = new QComboBox, *backdrop = new QComboBox;

    // A single, opt-in preview worker and a reusable offscreen widget keep
    // folder navigation independent of the number of models in the folder.
    QWidget *strip = nullptr;
    QToolButton *tiles[5]{};
    QFutureWatcher<Model> preview;
    std::unique_ptr<Canvas> miniature;
    QStringList pending;
    QString previewPath;
    bool previewBusy = false, previews = false;
    void nextPreview() {
        if (previewBusy || pending.isEmpty() || !previews)
            return;
        previewBusy = true;
        previewPath = pending.takeFirst();
        preview.setFuture(QtConcurrent::run([file = previewPath] { return loadModel(file, true); }));
    }
    void previewReady() {
        auto data = preview.future().takeResult();
        previewBusy = false;
        if (previews && data.error.isEmpty()) {
            for (auto *tile : tiles) {
                if (tile->property("path").toString() != previewPath)
                    continue;
                if (!miniature) {
                    miniature = std::make_unique<Canvas>();
                    miniature->resize(180, 108);
                    miniature->setAttribute(Qt::WA_DontShowOnScreen);
                    miniature->show();
                }
                miniature->setModel(std::move(data));
                auto image = miniature->snapshot({180, 108}, true);
                tile->setIcon(QIcon(QPixmap::fromImage(image)));
                break;
            }
        }
        if (pending.isEmpty())
            miniature.reset();
        nextPreview();
    }
    void refreshStrip() {
        pending.clear();
        strip->setVisible(previews && !isFullScreen());
        if (!previews) {
            miniature.reset();
            return;
        }
        int start = std::clamp(int(files.indexOf(requested)) - 2, 0, std::max(0, int(files.size()) - 5));
        for (int i = 0; i < 5; i++) {
            auto *tile = tiles[i];
            QString path = files.value(start + i);
            tile->setVisible(!path.isEmpty());
            tile->setChecked(path == requested);
            if (tile->property("path").toString() != path) {
                tile->setProperty("path", path);
                tile->setIcon({});
                tile->setToolTip(QFileInfo(path).fileName());
                tile->setText(
                    fontMetrics().elidedText(QFileInfo(path).completeBaseName(), Qt::ElideMiddle, 112));
            }
            if (!path.isEmpty() && tile->icon().isNull() && (!previewBusy || path != previewPath))
                pending.append(path);
        }
        nextPreview();
    }
    void startLoad() {
        busy = true;
        current = requested;
        worker.setFuture(QtConcurrent::run([file = current] { return loadModel(file); }));
    }
    void finished() {
        busy = false;
        Model data = worker.future().takeResult();
        if (current != requested) {
            startLoad();
            return;
        }
        if (!data.error.isEmpty()) {
            details->setText(msg("Ladefehler  ·  ", "Load error  ·  ") + data.error);
            view->setModel({});
            return;
        }
        loaded = current;
        details->setText(msg("%1 Dreiecke   ·   %2 Materialien   ·   %3 Texturen",
                             "%1 triangles   ·   %2 materials   ·   %3 textures")
                             .arg(QLocale().toString(qulonglong(data.indices.size() / 3)))
                             .arg(data.materials.size() - 1)
                             .arg(data.textures.size()));
        if (data.reducedTextures)
            details->setText(details->text() + msg("   ·   %1 verkleinert", "   ·   %1 resized").arg(data.reducedTextures));
        if (data.missingTextures)
            details->setText(details->text() + msg("   ·   %1 nicht lesbar", "   ·   %1 unreadable").arg(data.missingTextures));
        view->setModel(std::move(data));
        png->setEnabled(true);
        QTimer::singleShot(100, this, [this] {
            if (!view->isValid() || !view->failure.isEmpty()) {
                details->setText(msg("OpenGL 3.3 erforderlich", "OpenGL 3.3 required") + "   " +
                                 view->failure.left(80));
                png->setEnabled(false);
            }
        });
    }
    void step(int direction) {
        if (files.size() < 2)
            return;
        open(files[(files.indexOf(requested) + files.size() + direction) % files.size()], false);
    }
    void full() {
        bool wasFull = isFullScreen();
        bar->setVisible(wasFull);
        strip->setVisible(wasFull && previews);
        statusBar()->setVisible(wasFull);
        if (wasFull)
            showNormal();
        else
            showFullScreen();
    }
    void exportImage() {
        if (loaded.isEmpty())
            return;
        const QFileInfo source(loaded);
        QFileDialog dialog(this, "PNG", source.absolutePath(), "PNG (*.png)");
        dialog.setAcceptMode(QFileDialog::AcceptSave);
        dialog.setDefaultSuffix("png");
        dialog.selectFile(source.completeBaseName() + ".png");
        if (dialog.exec() != QDialog::Accepted)
            return;
        const auto file = dialog.selectedFiles().value(0);
        if (!file.endsWith(".png", Qt::CaseInsensitive) || QFileInfo(file) == source) {
            QMessageBox::warning(this, "PNG", msg("Bitte eine PNG-Datei wählen.", "Choose a PNG file."));
            return;
        }
        if (!savePng(view->snapshot(view->size() * view->devicePixelRatioF(), view->background == 2), file))
            QMessageBox::warning(this, "PNG", msg("Export fehlgeschlagen", "Export failed"));
    }
    void dragEnterEvent(QDragEnterEvent *e) override {
        if (supported(e->mimeData()->urls().value(0).toLocalFile()))
            e->acceptProposedAction();
    }
    void dropEvent(QDropEvent *e) override {
        auto path = e->mimeData()->urls().value(0).toLocalFile();
        if (supported(path)) {
            open(path);
            e->acceptProposedAction();
        }
    }

  public:
    Window() {
        setAcceptDrops(true);
        setWindowTitle("üxzView 3D");
        resize(1100, 760);
        auto *body = new QWidget;
        auto *column = new QVBoxLayout(body);
        column->setContentsMargins(0, 0, 0, 0);
        column->setSpacing(0);
        column->addWidget(view, 1);
        strip = new QWidget;
        auto *row = new QHBoxLayout(strip);
        row->addStretch();
        for (auto &tile : tiles) {
            tile = new QToolButton;
            tile->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
            tile->setCheckable(true);
            tile->setIconSize({94, 56});
            tile->setFixedSize(140, 90);
            tile->setFocusPolicy(Qt::NoFocus);
            row->addWidget(tile);
            connect(tile, &QToolButton::clicked, this,
                    [this, tile] { open(tile->property("path").toString(), false); });
        }
        row->addStretch();
        column->addWidget(strip);
        strip->hide();
        setCentralWidget(body);
        connect(&preview, &QFutureWatcher<Model>::finished, this, &Window::previewReady);
        bar->setMovable(false);
        bar->setContextMenuPolicy(Qt::PreventContextMenu);
        setStyleSheet(R"(
            QMainWindow,QStatusBar,QToolBar {background:#171d29;color:#e3eaf7;border:none}
            QToolBar {spacing:4px;padding:8px;border-bottom:1px solid #30394c}
            QToolButton,QComboBox {background:#242d3e;color:#eef3fb;border:1px solid #344157;padding:6px 10px;border-radius:5px}
            QToolButton:hover,QToolButton:checked {background:#225776;border-color:#59bcf4}
            QToolButton:disabled {color:#738097}
            QStatusBar::item {border:0}
            QLabel {color:#a7b6cf;padding:6px}
            QLabel#brand {color:#6dd2ff;font-weight:700;font-size:15px}
        )");
        auto brand = new QLabel("üxzView  3D");
        brand->setObjectName("brand");
        bar->addWidget(brand);
        auto action = [this](QString text, QKeySequence shortcut, auto fn) {
            auto *a = bar->addAction(text);
            connect(a, &QAction::triggered, this, fn);
            a->setShortcut(shortcut);
            a->setToolTip(text + "   " + shortcut.toString());
            addAction(a);
            return a;
        };
        action(msg("Öffnen", "Open"), QKeySequence::Open, [this] {
            auto path = QFileDialog::getOpenFileName(this, "3D", QFileInfo(requested).absolutePath(),
                                                     "glTF (*.glb *.gltf)");
            if (!path.isEmpty())
                open(path);
        });
        action("←", Qt::Key_Left, [this] { step(-1); });
        action("→", Qt::Key_Right, [this] { step(1); });
        action(msg("Einpassen", "Fit"), Qt::Key_Home, [this] { view->reset(); });
        action(msg("Drahtgitter", "Wireframe"), Qt::Key_W, [this](bool on) {
            view->wire = on;
            view->update();
        })->setCheckable(true);
        lighting->addItems({"Studio", msg("Tageslicht", "Daylight"), "Neutral"});
        backdrop->addItems({msg("Dunkel", "Dark"), msg("Hell", "Light"), "Transparent"});
        for (auto *combo : {lighting, backdrop}) {
            combo->setFocusPolicy(Qt::NoFocus);
            bar->addWidget(combo);
        }
        connect(lighting, &QComboBox::currentIndexChanged, this, [this](int i) {
            view->light = i;
            view->update();
        });
        connect(backdrop, &QComboBox::currentIndexChanged, this, [this](int i) {
            view->background = i;
            view->update();
        });
        action(msg("Vorschau", "Thumbnails"), Qt::Key_V, [this](bool on) {
            previews = on;
            refreshStrip();
        })->setCheckable(true);
        auto *space = new QWidget;
        space->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        bar->addWidget(space);
        png = action("PNG", QKeySequence::Save, [this] { exportImage(); });
        png->setEnabled(false);
        action(msg("Vollbild", "Fullscreen"), Qt::Key_F11, [this] { full(); });
        connect(new QShortcut(Qt::Key_Escape, this), &QShortcut::activated, this, [this] {
            if (isFullScreen())
                full();
        });
        statusBar()->addWidget(details);
        hint->setText(msg("Links drehen    ·    Rechts verschieben    ·    Mausrad zoomen",
                          "Left drag to rotate    ·    Right drag to pan    ·    Wheel to zoom"));
        statusBar()->addPermanentWidget(hint);
        connect(&worker, &QFutureWatcher<Model>::finished, this, &Window::finished);
    }
    void open(QString path, bool scan = true) {
        QFileInfo file(path);
        requested = file.absoluteFilePath();
        if (scan) {
            files.clear();
            auto dir = file.absoluteDir();
            for (auto &entry :
                 dir.entryInfoList({"*.glb", "*.gltf"}, QDir::Files, QDir::Name | QDir::IgnoreCase))
                files.append(entry.absoluteFilePath());
        }
        setWindowTitle(file.fileName() + "   ·   " + QString::number(files.indexOf(requested) + 1) + " / " +
                       QString::number(files.size()) + "   —   üxzView 3D");
        refreshStrip();
        loaded.clear();
        png->setEnabled(false);
        details->setText(msg("Modell wird geladen …", "Loading model …"));
        if (!busy)
            startLoad();
    }
};
} // namespace ix3d

#ifndef IX_MODEL_UI_TEST
int main(int argc, char **argv) {
    QSurfaceFormat fmt;
    fmt.setVersion(3, 3);
    fmt.setProfile(QSurfaceFormat::CoreProfile);
    fmt.setDepthBufferSize(24);
    fmt.setAlphaBufferSize(8);
    fmt.setSamples(4);
    QSurfaceFormat::setDefaultFormat(fmt);
    QApplication app(argc, argv);
    // The host can exit as soon as the process starts. Hold our own lease
    // until the final viewer window closes, including across host restarts.
    const auto root = qEnvironmentVariable("UXZVIEW_3D_TOOL_ROOT");
    std::unique_ptr<QLockFile> lease;
    if (!root.isEmpty()) {
        QLockFile gate(root + "/install.lock");
        if (!gate.tryLock(1000) || !QFileInfo::exists(app.applicationFilePath())) return 4;
        const auto leases = root + "/.tool-use/uxzview-3d/";
        lease = std::make_unique<QLockFile>(leases + QUuid::createUuid().toString(QUuid::WithoutBraces) + ".lock");
        lease->setStaleLockTime(0);
        if (!lease->tryLock()) return 4;
    }
    QStringList args = app.arguments().mid(1);
    if (args.value(0) == "--language") {
        ix3d::german = args.value(1) == "de";
        args = args.mid(2);
    }
    if (args.value(0) == "--snapshot" && args.size() == 3) {
        if (!args[2].endsWith(".png", Qt::CaseInsensitive) || QFileInfo(args[1]) == QFileInfo(args[2]))
            return 3;
        auto model = ix3d::loadModel(args[1]);
        if (!model.error.isEmpty())
            return 2;
        ix3d::Canvas view;
        view.resize(960, 640);
        view.setAttribute(Qt::WA_DontShowOnScreen);
        view.setModel(std::move(model));
        view.show();
        QTimer::singleShot(300, &view, [&] {
            auto frame = view.snapshot(view.size(), true);
            if (!view.failure.isEmpty())
                fprintf(stderr, "%s\n", qPrintable(view.failure));
            app.exit(ix3d::savePng(frame, args[2]) ? 0 : 3);
        });
        return app.exec();
    }
    ix3d::Window window;
    window.show();
    if (!args.isEmpty())
        window.open(args.front());
    return app.exec();
}
#endif
