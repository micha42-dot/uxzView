// SPDX-License-Identifier: GPL-3.0-or-later
#include "model.h"
#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QMatrix4x4>
#include <QQuaternion>
#include <QSet>
#include <QUrl>
#include <QtEndian>
#include <cmath>
#include <memory>
#include <turbojpeg.h>

namespace ix3d {
namespace {
constexpr int MiB = 1024 * 1024;
void require(bool valid, const char *why = "Invalid glTF data") {
    if (!valid)
        throw QString::fromLatin1(why);
}
QJsonObject entry(const QJsonArray &items, int i) {
    require(i >= 0 && i < items.size() && items[i].isObject(), "Invalid glTF reference");
    return items[i].toObject();
}
int number(const QJsonValue &v, int def = -1) {
    int i = v.isUndefined() ? def : v.toInt(-1);
    require(i >= 0);
    return i;
}
float scalar(const QJsonValue &v, float def = 0) {
    if (v.isUndefined())
        return def;
    require(v.isDouble() && std::abs(v.toDouble()) < 1e15);
    return float(v.toDouble());
}
QVector4D vector(const QJsonValue &v, QVector4D def, int size) {
    if (v.isUndefined())
        return def;
    auto a = v.toArray();
    require(a.size() == size);
    for (int i = 0; i < size; i++)
        def[i] = scalar(a[i]);
    return def;
}
struct Accessor {
    const char *bytes = nullptr;
    int count = 0, width = 0, type = 0, step = 0, unit = 0;
    bool normalized = false;
    float read(int i, int k) const {
        require(i >= 0 && i < count && k < width);
        const char *p = bytes + i * step + k * unit;
        float x = 0;
        switch (type) {
        case 5120:
            x = qint8(*p);
            if (normalized)
                x = std::max(-1.f, x / 127);
            break;
        case 5121:
            x = quint8(*p);
            if (normalized)
                x /= 255;
            break;
        case 5122:
            x = qFromLittleEndian<qint16>(p);
            if (normalized)
                x = std::max(-1.f, x / 32767);
            break;
        case 5123:
            x = qFromLittleEndian<quint16>(p);
            if (normalized)
                x /= 65535;
            break;
        case 5126:
            x = qFromLittleEndian<float>(p);
            break;
        default:
            require(false);
        }
        require(std::isfinite(x) && std::abs(x) < 1e15f);
        return x;
    }
    QVector3D vec(int i) const {
        return {read(i, 0), read(i, 1), read(i, 2)};
    }
    int index(int i) const {
        if (!bytes)
            return i;
        require(i >= 0 && i < count && !normalized);
        const char *p = bytes + i * step;
        if (type == 5121)
            return quint8(*p);
        if (type == 5123)
            return qFromLittleEndian<quint16>(p);
        require(type == 5125);
        auto n = qFromLittleEndian<quint32>(p);
        require(n <= INT_MAX);
        return int(n);
    }
};
class Reader {
    QString root;
    QJsonObject doc;
    QJsonArray views, accessors, nodes, meshes;
    std::vector<QByteArray> buffers;
    QSet<int> seen;
    Model out;
    qint64 budget = 256 * MiB, pixels = 32 * MiB;
    int maxSide = 8192;
    QByteArray file(const QString &path) {
        QFile f(path);
        require(QFileInfo(path).isFile() && f.open(QIODevice::ReadOnly), "Cannot open model or resource");
        qint64 n = f.size();
        require(n > 0 && n <= budget, "Input exceeds 256 MiB budget");
        budget -= n;
        auto data = f.read(n);
        require(data.size() == n, "Truncated input");
        return data;
    }
    QByteArray resource(const QString &uri) {
        if (uri.startsWith("data:")) {
            int comma = uri.indexOf(',');
            require(comma > 0 && uri.left(comma).endsWith(";base64"));
            auto data = QByteArray::fromBase64(uri.mid(comma + 1).toLatin1(),
                                               QByteArray::AbortOnBase64DecodingErrors);
            require(!data.isEmpty() && data.size() <= budget);
            budget -= data.size();
            return data;
        }
        // Only local relative paths beneath the model folder, including after symlink resolution.
        QString name = QUrl::fromPercentEncoding(uri.toUtf8());
        require(!name.isEmpty() && !name.contains(':') && !name.contains('\\') &&
                    !name.contains(QChar::Null) && !name.startsWith('/') && !name.split('/').contains(".."),
                "External resource outside model folder");
        QString path = QFileInfo(QDir(root).filePath(name)).canonicalFilePath();
        QString relative = QDir(root).relativeFilePath(path);
        require(!path.isEmpty() && QDir::isRelativePath(relative) && !relative.startsWith("../"),
                "Missing or disallowed model resource");
        return file(path);
    }
    QByteArrayView view(int id) const {
        auto v = entry(views, id);
        int b = number(v.value("buffer")), start = number(v.value("byteOffset"), 0),
            len = number(v.value("byteLength"));
        require(size_t(b) < buffers.size() && qint64(start) + len <= buffers[b].size());
        return QByteArrayView(buffers[b]).sliced(start, len);
    }
    Accessor accessor(const QJsonValue &ref, int width) const {
        if (ref.isUndefined())
            return {};
        auto a = entry(accessors, number(ref));
        require(!a.contains("sparse"), "Sparse accessors are not supported");
        int id = number(a.value("bufferView")), offset = number(a.value("byteOffset"), 0);
        auto span = view(id);
        Accessor result;
        result.count = number(a.value("count"));
        result.type = number(a.value("componentType"));
        result.normalized = a.value("normalized").toBool();
        QString kind = a.value("type").toString();
        result.width = kind == "SCALAR" ? 1
                       : kind == "VEC2" ? 2
                       : kind == "VEC3" ? 3
                       : kind == "VEC4" ? 4
                                        : 0;
        require(result.width == width || (width == 0 && (result.width == 3 || result.width == 4)));
        require(result.type >= 5120 && result.type <= 5126 && result.type != 5124);
        result.unit = result.type <= 5121 ? 1 : result.type <= 5123 ? 2 : 4;
        int packed = result.width * result.unit;
        result.step = number(entry(views, id).value("byteStride"), packed);
        require(result.count > 0 && result.step >= packed && result.step <= 252 &&
                    qint64(offset) + qint64(result.count - 1) * result.step + packed <= span.size(),
                "Invalid accessor range");
        result.bytes = span.data() + offset;
        return result;
    }
    // Each distinct image shares the remaining pixel budget with the other
    // visible images. Decode JPEGs directly through the host's libjpeg-turbo,
    // including when no Qt JPEG plugin is discoverable in the helper process.
    QImage texture(int image, qint64 allowance) {
        auto o = entry(doc.value("images").toArray(), image);
        QByteArray bytes;
        if (o.contains("uri"))
            bytes = resource(o.value("uri").toString());
        else {
            auto data = view(number(o.value("bufferView")));
            bytes = QByteArray::fromRawData(data.data(), data.size());
        }
        QSize size;
        QBuffer source(&bytes);
        source.open(QIODevice::ReadOnly);
        QImageReader reader(&source, "png");
        reader.setAutoDetectImageFormat(false);
        const bool jpeg = bytes.startsWith("\xff\xd8");
        const auto *raw = reinterpret_cast<const unsigned char *>(bytes.constData());
        std::unique_ptr<void, decltype(&tjDestroy)> decoder(jpeg ? tjInitDecompress() : nullptr, tjDestroy);
        if (jpeg) {
            int w, h, subsampling, colorspace;
            if (!decoder ||
                tjDecompressHeader3(decoder.get(), raw, bytes.size(), &w, &h, &subsampling, &colorspace) != 0)
                return {};
            size = QSize(w, h);
        } else if (bytes.startsWith("\x89PNG")) {
            size = reader.size();
        }
        if (size.isEmpty() || size.width() > 32768 || size.height() > 32768 ||
            qint64(size.width()) * size.height() > 256 * MiB)
            return {};

        QSize target = size;
        while (target.width() > maxSide || target.height() > maxSide ||
               qint64(target.width()) * target.height() > allowance)
            target = QSize((target.width() + 1) / 2, (target.height() + 1) / 2);
        QImage decoded;
        if (jpeg) {
            // JPEG IDCT scaling supports 1/8 at minimum. Smaller thumbnails
            // need only one additional smooth resize after the reduced decode.
            QSize tmp = target.expandedTo(QSize((size.width() + 7) / 8, (size.height() + 7) / 8));
            decoded = QImage(tmp, QImage::Format_RGBA8888);
            if (decoded.isNull() ||
                tjDecompress2(decoder.get(), raw, bytes.size(), decoded.bits(), tmp.width(),
                              int(decoded.bytesPerLine()), tmp.height(), TJPF_RGBA, 0) != 0)
                return {};
            if (tmp != target)
                decoded = decoded.scaled(target, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        } else {
            // Qt may allocate the original PNG before resizing. Bound that
            // temporary independently of the resident texture budget.
            const int bpp = bytes.size() > 24 && bytes.at(24) == 16 ? 8 : 4;
            if (qint64(size.width()) * size.height() * bpp > 256 * MiB)
                return {};
            if (size != target)
                reader.setScaledSize(target);
            decoded = reader.read().convertToFormat(QImage::Format_RGBA8888);
        }
        if (decoded.size() != target)
            return {};
        if (target != size)
            ++out.reducedTextures;
        return decoded;
    }
    void loadTextures() {
        QSet<int> visible;
        for (const auto &batch : out.batches)
            visible.insert(batch.material);
        QMap<int, int> slotsByImage;
        for (int id : visible) {
            auto &m = out.materials[id];
            if (m.texture >= 0)
                slotsByImage.insert(m.texture, -1);
        }
        int remaining = slotsByImage.size();
        for (auto it = slotsByImage.begin(); it != slotsByImage.end(); ++it) {
            QImage decoded = texture(it.key(), pixels / remaining--);
            if (decoded.isNull()) {
                ++out.missingTextures;
                continue;
            }
            pixels -= qint64(decoded.width()) * decoded.height();
            it.value() = int(out.textures.size());
            out.textures.push_back(std::move(decoded));
        }
        for (size_t i = 0; i < out.materials.size(); ++i) {
            auto &m = out.materials[i];
            m.texture = visible.contains(int(i)) ? slotsByImage.value(m.texture, -1) : -1;
        }
    }
    void primitive(const QJsonObject &o, const QMatrix4x4 &world) {
        int mode = number(o.value("mode"), 4);
        require(mode >= 4 && mode <= 6, "Only triangle meshes are supported");
        auto a = o.value("attributes").toObject();
        auto pos = accessor(a.value("POSITION"), 3), normals = accessor(a.value("NORMAL"), 3);
        auto uv = accessor(a.value("TEXCOORD_0"), 2), colors = accessor(a.value("COLOR_0"), 0);
        auto indices = accessor(o.value("indices"), 1);
        int n = indices.bytes ? indices.count : pos.count;
        require(pos.bytes && n >= 3 && (mode != 4 || n % 3 == 0));
        int count = mode == 4 ? n / 3 : n - 2;
        // Keep shared vertices for indexed geometry. Flat-shaded triangles without
        // normals still need independent corners for their per-face normals.
        const bool shared = indices.bytes && normals.bytes;
        const size_t corners = size_t(count) * 3;
        const size_t added = shared ? size_t(pos.count) : corners;
        const size_t total = out.indices.size() + corners;
        require(total <= 3 * 8000000 &&
                    (out.vertices.size() + added) * sizeof(Vertex) + total * sizeof(quint32) <= 256 * MiB,
                "Geometry exceeds 256 MiB or 8 million triangles");
        int material = 0;
        if (o.contains("material")) {
            int id = number(o.value("material"));
            require(size_t(id) < out.materials.size() - 1);
            material = id + 1;
        }
        out.batches.push_back({int(out.indices.size()), int(corners), material});
        QMatrix4x4 normal(world.normalMatrix());
        auto vertex = [&](int i) {
            Vertex v;
            v.p = world.map(pos.vec(i));
            require(std::isfinite(v.p.lengthSquared()) && v.p.lengthSquared() < 1e30f);
            if (normals.bytes)
                v.normal = normal.mapVector(normals.vec(i)).normalized();
            if (uv.bytes)
                v.uv = {uv.read(i, 0), uv.read(i, 1)};
            v.color = colors.bytes ? QVector4D(colors.vec(i), colors.width == 4 ? colors.read(i, 3) : 1.f)
                                   : QVector4D(1, 1, 1, 1);
            return v;
        };
        // Remap only referenced vertices so unused data cannot affect the camera bounds.
        std::vector<quint32> remap;
        if (shared)
            remap.assign(pos.count, UINT32_MAX);
        if (out.vertices.empty())
            out.vertices.reserve(added);
        if (out.indices.empty())
            out.indices.reserve(corners);
        for (int t = 0; t < count; t++) {
            int base = mode == 4 ? t * 3 : t;
            int order[] = {mode == 6 ? 0 : base, base + 1, base + 2};
            if (mode == 5 && (t & 1))
                std::swap(order[0], order[1]);
            for (int corner : order) {
                int i = indices.index(corner);
                require(i >= 0 && i < pos.count, "Invalid vertex index");
                if (shared && remap[i] != UINT32_MAX) {
                    out.indices.push_back(remap[i]);
                    continue;
                }
                auto index = quint32(out.vertices.size());
                out.vertices.push_back(vertex(i));
                out.indices.push_back(index);
                if (shared)
                    remap[i] = index;
            }
            if (!normals.bytes) {
                auto *tri = out.vertices.data() + out.vertices.size() - 3;
                auto face = QVector3D::normal(tri[0].p, tri[1].p, tri[2].p);
                for (int j = 0; j < 3; j++)
                    tri[j].normal = face;
            }
        }
    }
    void visit(int id, QMatrix4x4 world, int depth) {
        require(depth <= 128 && !seen.contains(id), "Invalid scene hierarchy");
        seen.insert(id);
        auto node = entry(nodes, id);
        if (node.contains("matrix")) {
            auto values = node.value("matrix").toArray();
            require(values.size() == 16);
            QMatrix4x4 local;
            for (int i = 0; i < 16; i++)
                local(i % 4, i / 4) = scalar(values[i]);
            world *= local;
        } else {
            world.translate(vector(node.value("translation"), {}, 3).toVector3D());
            auto q = vector(node.value("rotation"), {0, 0, 0, 1}, 4);
            world.rotate(QQuaternion(q.w(), q.x(), q.y(), q.z()).normalized());
            world.scale(vector(node.value("scale"), {1, 1, 1, 0}, 3).toVector3D());
        }
        if (node.contains("mesh")) {
            auto list = entry(meshes, number(node.value("mesh"))).value("primitives").toArray();
            for (auto p : list)
                primitive(p.toObject(), world);
        }
        for (auto child : node.value("children").toArray())
            visit(number(child), world, depth + 1);
    }

  public:
    Model load(const QString &path, bool thumbnail) {
        if (thumbnail) {
            pixels = MiB;
            maxSide = 512;
        }
        root = QFileInfo(path).canonicalPath();
        auto raw = file(path);
        QByteArray json, bin;
        if (raw.startsWith("glTF")) {
            auto word = [&](qsizetype i) { return qFromLittleEndian<quint32>(raw.constData() + i); };
            require(raw.size() >= 20 && word(4) == 2 && word(8) == raw.size(), "Invalid GLB header");
            for (qsizetype offset = 12; offset < raw.size();) {
                require(raw.size() - offset >= 8);
                quint32 len = word(offset), type = word(offset + 4);
                require(len % 4 == 0 && len <= raw.size() - offset - 8 &&
                        (offset != 12 || type == 0x4e4f534a));
                if (type == 0x4e4f534a) {
                    require(offset == 12);
                    json = raw.sliced(offset + 8, len);
                } else if (type == 0x004e4942) {
                    require(bin.isEmpty());
                    bin = raw.sliced(offset + 8, len);
                }
                offset += 8 + len;
            }
        } else
            json = raw;
        raw.clear();
        require(json.size() <= 32 * MiB, "JSON exceeds 32 MiB");
        doc = QJsonDocument::fromJson(json).object();
        require(doc.value("asset").toObject().value("version").toString() == "2.0",
                "Expected glTF 2.0 / GLB 2.0");
        for (auto extension : doc.value("extensionsRequired").toArray())
            require(extension.toString() == "KHR_materials_unlit" ||
                        extension.toString() == "KHR_mesh_quantization",
                    "Required glTF extension is unsupported");
        for (auto value : doc.value("buffers").toArray()) {
            auto b = value.toObject();
            QByteArray bytes = b.contains("uri") ? resource(b.value("uri").toString()) : std::move(bin);
            int length = number(b.value("byteLength"));
            require(length > 0 && bytes.size() >= length, "Truncated buffer");
            bytes.truncate(length);
            buffers.push_back(std::move(bytes));
        }
        views = doc.value("bufferViews").toArray();
        accessors = doc.value("accessors").toArray();
        meshes = doc.value("meshes").toArray();
        nodes = doc.value("nodes").toArray();
        require(nodes.size() <= 100000 && doc.value("materials").toArray().size() <= 10000);
        out.materials.emplace_back();
        for (auto value : doc.value("materials").toArray()) {
            auto o = value.toObject(), pbr = o.value("pbrMetallicRoughness").toObject();
            Material m;
            m.color = vector(pbr.value("baseColorFactor"), m.color, 4);
            m.roughness = scalar(pbr.value("roughnessFactor"), 1);
            m.metal = scalar(pbr.value("metallicFactor"), 1);
            m.unlit = o.value("extensions").toObject().contains("KHR_materials_unlit");
            if (o.value("alphaMode").toString() == "MASK")
                m.cutoff = scalar(o.value("alphaCutoff"), 0.5f);
            m.blend = o.value("alphaMode").toString() == "BLEND";
            if (pbr.contains("baseColorTexture")) {
                auto tex = pbr.value("baseColorTexture").toObject();
                require(number(tex.value("texCoord"), 0) == 0, "Only TEXCOORD_0 is supported");
                m.texture = number(
                    entry(doc.value("textures").toArray(), number(tex.value("index"))).value("source"));
            }
            out.materials.push_back(m);
        }
        auto scenes = doc.value("scenes").toArray();
        if (!scenes.isEmpty()) {
            auto scene = entry(scenes, number(doc.value("scene"), 0));
            for (auto n : scene.value("nodes").toArray())
                visit(number(n), {}, 0);
        } else {
            QSet<int> children;
            for (auto n : nodes)
                for (auto c : n.toObject().value("children").toArray())
                    children.insert(number(c));
            for (int i = 0; i < nodes.size(); i++)
                if (!children.contains(i))
                    visit(i, {}, 0);
        }
        require(!out.vertices.empty(), "No triangle geometry in this scene");
        loadTextures();
        auto lo = out.vertices.front().p, hi = lo;
        for (auto &v : out.vertices)
            for (int i = 0; i < 3; i++) {
                lo[i] = std::min(lo[i], v.p[i]);
                hi[i] = std::max(hi[i], v.p[i]);
            }
        out.center = (lo + hi) * .5f;
        for (auto &v : out.vertices)
            out.radius = std::max(out.radius, (v.p - out.center).length());
        require(out.radius > 1e-12f, "Empty model bounds");
        return std::move(out);
    }
};
} // namespace
Model loadModel(const QString &path, bool thumbnail) {
    Model result;
    try {
        return Reader().load(path, thumbnail);
    } catch (const QString &reason) {
        result.error = reason;
    } catch (const std::bad_alloc &) {
        result.error = "Insufficient memory";
    }
    return result;
}
} // namespace ix3d
