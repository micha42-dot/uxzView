// SPDX-License-Identifier: GPL-3.0-or-later
#include "model.h"
#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>
#include <QtEndian>
#include <cstdio>

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir directory;
    auto save = [&](QString name, QByteArray bytes) {
        QFile f(directory.filePath(name));
        if (!directory.isValid() || !f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size())
            qFatal("write");
        return f.fileName();
    };
    QByteArray data;
    for (float x : {0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f}) {
        char b[4];
        qToLittleEndian<float>(x, b);
        data.append(b, 4);
    }
    save("data.bin", data);
    QByteArray doc = R"({"asset":{"version":"2.0"},"buffers":[{"uri":"data.bin","byteLength":36}],
        "bufferViews":[{"buffer":0,"byteLength":36}],
        "accessors":[{"bufferView":0,"type":"VEC3","componentType":5126,"count":3}],
        "meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],
        "nodes":[{"translation":[2,0,0],"children":[1]},{"mesh":0}],
        "scenes":[{"nodes":[0]}]})";
    auto m = ix3d::loadModel(save("triangle.gltf", doc));
    if (!m.error.isEmpty())
        qWarning("%s", qPrintable(m.error));
    if (!m.error.isEmpty() || m.vertices.size() != 3 || m.center != QVector3D(2.5f, .5f, 0) ||
        m.vertices[0].normal.z() != 1)
        return 1;
    auto bad = [&](QByteArray b) { return !ix3d::loadModel(save("bad.gltf", b)).error.isEmpty(); };
    if (!bad(QByteArray(doc).replace("data.bin", "../data.bin")) ||
        !bad(QByteArray(doc).replace("data.bin", "https://example.invalid/data.bin")) ||
        !bad(QByteArray(doc).replace("count\":3", "count\":6")) ||
        !bad(QByteArray(doc).replace("children\":[1]", "children\":[0]")) || !bad("glTF"))
        return 2;
    // Two indexed triangles sharing their normals and texture. The oversized
    // side costs little memory here but exercises the same downscaling as 8K.
    QByteArray indexed = data + QByteArray::fromHex("000102020100");
    save("indexed.bin", indexed);
    QImage wide(9216, 8, QImage::Format_RGBA8888);
    wide.fill(Qt::red);
    if (!wide.save(directory.filePath("wide.png")))
        return 5;
    QByteArray textured = R"({"asset":{"version":"2.0"},"buffers":[{"uri":"indexed.bin","byteLength":42}],
        "bufferViews":[{"buffer":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":6}],
        "accessors":[{"bufferView":0,"type":"VEC3","componentType":5126,"count":3},
                     {"bufferView":1,"type":"SCALAR","componentType":5121,"count":6}],
        "images":[{"uri":"wide.png"},{"uri":"unused.png"}],"textures":[{"source":0},{"source":1}],
        "materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0}}},
                     {"pbrMetallicRoughness":{"baseColorTexture":{"index":1}}}],
        "meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":0},"indices":1,"material":0}]}],
        "nodes":[{"mesh":0}],"scenes":[{"nodes":[0]}]})";
    auto file = save("indexed.gltf", textured);
    auto indexedModel = ix3d::loadModel(file);
    if (!indexedModel.error.isEmpty() || indexedModel.vertices.size() != 3 ||
        indexedModel.indices != std::vector<quint32>{0, 1, 2, 2, 1, 0} || indexedModel.textures.size() != 1 ||
        indexedModel.textures[0].size() != QSize(4608, 4) || indexedModel.reducedTextures != 1 ||
        indexedModel.materials[1].texture != 0)
        return 6;
    auto thumb = ix3d::loadModel(file, true);
    if (thumb.textures.size() != 1 || thumb.textures[0].width() > 512)
        return 7;
    save("wide.png", QByteArray::fromHex("ffd8ffee"));
    auto partial = ix3d::loadModel(file);
    if (!partial.error.isEmpty() || partial.missingTextures != 1 || partial.materials[1].texture != -1)
        return 8;
    indexed[36] = 3;
    save("indexed.bin", indexed);
    if (!bad(textured))
        return 9;
    doc.replace("\"uri\":\"data.bin\",", "");
    while (doc.size() % 4)
        doc.append(' ');
    QByteArray glb("glTF");
    auto word = [&](quint32 x) {
        char b[4];
        qToLittleEndian(x, b);
        glb.append(b, 4);
    };
    word(2);
    word(28 + doc.size() + data.size());
    word(doc.size());
    glb += "JSON";
    glb += doc;
    word(data.size());
    word(0x004e4942);
    glb += data;
    if (ix3d::loadModel(save("triangle.glb", glb)).vertices.size() != 3 || !bad(glb.chopped(1)))
        return 3;
    for (int i = 1; i < argc; i++) {
        auto model = ix3d::loadModel(app.arguments().at(i));
        qInfo("%s: %zu triangles, %zu materials, %zu textures %s", argv[i], model.indices.size() / 3,
              model.materials.empty() ? 0 : model.materials.size() - 1, model.textures.size(),
              qPrintable(model.error));
        if (!model.error.isEmpty())
            return 4;
    }
    puts("glTF and GLB tests passed");
}
