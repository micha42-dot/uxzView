// SPDX-License-Identifier: GPL-3.0-or-later
// Native smoke test. Run with a GL 3.3 desktop session and three model paths.
#define IX_MODEL_UI_TEST
#include "../src/model/main.cpp"
#include <QBuffer>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>

int main(int argc, char **argv) {
    QSurfaceFormat fmt;
    fmt.setVersion(3, 3);
    fmt.setProfile(QSurfaceFormat::CoreProfile);
    fmt.setDepthBufferSize(24);
    fmt.setAlphaBufferSize(8);
    fmt.setSamples(4);
    QSurfaceFormat::setDefaultFormat(fmt);
    QApplication app(argc, argv);
    if (argc == 3 && app.arguments().at(1) == "--verify-textured") {
        auto model = ix3d::loadModel(app.arguments().at(2));
        if (!model.error.isEmpty() || model.indices.empty() || model.textures.empty() ||
            model.missingTextures)
            return 10;
        qInfo("Triangles %zu, vertices %zu, textures %zu, first texture %dx%d, reduced %d",
              model.indices.size() / 3, model.vertices.size(), model.textures.size(),
              model.textures.front().width(), model.textures.front().height(), model.reducedTextures);
        ix3d::Canvas view;
        view.resize(960, 640);
        view.setAttribute(Qt::WA_DontShowOnScreen);
        view.show();
        view.setModel(std::move(model));
        const auto image = view.snapshot(view.size(), true);
        if (!view.failure.isEmpty() || image.isNull())
            return 11;
        int visible = 0, colored = 0;
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x) {
                auto p = image.pixelColor(x, y);
                if (p.alpha() > 200) {
                    ++visible;
                    if (p.saturation() > 32)
                        ++colored;
                }
            }
        qInfo("Visible pixels %d, colored %d", visible, colored);
        return visible > 100 && colored > 100 ? 0 : 12;
    }
    QTemporaryDir tmp;
    if (argc < 4 || !tmp.isValid())
        return 1;
    auto save = [&](QString name, QByteArray bytes) {
        QFile f(tmp.filePath(name));
        if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size())
            qFatal("write");
        return f.fileName();
    };
    QByteArray data;
    for (float x : {-1.f, -1.f, 0.f, 1.f, -1.f, 0.f, -1.f, 1.f, 0.f, 1.f,
                    1.f,  0.f,  0.f, 1.f, 1.f,  1.f, 0.f,  0.f, 1.f, 0.f}) {
        char b[4];
        qToLittleEndian<float>(x, b);
        data.append(b, 4);
    }
    save("data.bin", data);
    QImage pattern(64, 64, QImage::Format_RGB32);
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++)
            pattern.setPixel(x, y, x < 32 ? qRgb(233, 21, 5) : qRgb(4, 38, 227));
    if (!pattern.save(tmp.filePath("test.png")))
        return 2;
    auto path = save("test.gltf", R"({
        "asset":{"version":"2.0"},"buffers":[{"uri":"data.bin","byteLength":80}],
        "bufferViews":[{"buffer":0,"byteLength":48},{"buffer":0,"byteOffset":48,"byteLength":32}],
        "accessors":[{"bufferView":0,"type":"VEC3","componentType":5126,"count":4},
                     {"bufferView":1,"type":"VEC2","componentType":5126,"count":4}],
        "images":[{"uri":"test.png"}],"textures":[{"source":0}],
        "materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0}}}],
        "meshes":[{"primitives":[{"attributes":{"POSITION":0,"TEXCOORD_0":1},"material":0,"mode":5}]}],
        "nodes":[{"mesh":0}],"scenes":[{"nodes":[0]}]})");
    ix3d::Canvas view;
    view.resize(600, 400);
    view.setAttribute(Qt::WA_DontShowOnScreen);
    view.show();
    auto model = ix3d::loadModel(path);
    if (model.vertices.size() != 6 || model.textures.size() != 1)
        return 3;
    view.setModel(std::move(model));
    auto img = view.snapshot(view.size(), true);
    if (img.isNull() || img.pixelColor(0, 0).alpha())
        return 4;
    int red = 0, blue = 0;
    for (int y = 0; y < img.height(); y++)
        for (int x = 0; x < img.width(); x++) {
            auto c = img.pixelColor(x, y);
            red += c.red() > 150 && c.blue() < 100;
            blue += c.blue() > 150 && c.red() < 100;
        }
    if (red < 10000 || blue < 10000)
        return 5;
    view.wire = true;
    if (view.snapshot(view.size(), true) == img)
        return 6;
    ix3d::Window window;
    window.setAttribute(Qt::WA_DontShowOnScreen);
    window.show();
    for (int i = 1; i < argc; i++)
        window.open(app.arguments().at(i));
    auto action = [&](int key) {
        for (auto *a : window.actions())
            if (a->shortcut() == QKeySequence(key)) {
                a->trigger();
                return;
            }
        qFatal("Missing action");
    };
    action(Qt::Key_V);
    if (!QTest::qWaitFor(
            [&] {
                int count = 0;
                for (auto *tile : window.findChildren<QToolButton *>())
                    if (tile->property("path").isValid() && !tile->icon().isNull())
                        count++;
                return count >= 3;
            },
            12000))
        return 7;
    action(Qt::Key_Left);
    action(Qt::Key_Right);
    action(Qt::Key_Home);
    QTest::qWait(750);
    if (!window.grab().save("window.png"))
        return 8;
    action(Qt::Key_F11);
    if (!window.isFullScreen())
        return 9;
    action(Qt::Key_F11);
    return 0;
}
