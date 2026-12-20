// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 IxView contributors
#include "codec_registry.h"
#include "image_storage.h"
#include "image_export_policy.h"
#include "apng_codec.h"
#include "file_operations.h"
#include "file_revision.h"
#include "localization.h"
#include "plugin_store.h"
#include "preview_service.h"
#include "turbojpeg_codec.h"
#include "jpegli_encoder.h"
#include "save_formats.h"
#include <QBuffer>
#include <QColorSpace>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QImageWriter>
#include <QJsonDocument>
#include <QPainter>
#include <QSet>
#include <QMap>
#include <QLibrary>
#include <algorithm>
#include <mutex>
namespace ix {
bool isRawFormat(const QByteArray &format) {
    static const auto formats = QByteArray("3fr arw bay bmq cap cine cr2 cr3 crw cs1 dc2 dcr dng drf eip erf fff "
        "ia iiq k25 kc2 kdc mdc mef mos mrw nef nrw obm orf pef ptx pxn qtk raf raw rdc rw2 rwl rwz "
        "sr2 srf srw sti x3f").split(' ');
    return formats.contains(format.toLower());
}
bool alphaWritable(const QByteArray &f) {
    static const QList<QByteArray> formats{"png",  "tiff", "webp", "ico", "cur", "avif", "heif",
                                           "heic", "jxl",  "exr",  "dds", "tga", "qoi"};
    return formats.contains(f);
}
namespace {
bool hasColorProfile(const QImage &pixels) {
    const auto color = pixels.colorSpace();
    // Qt can retain and re-export an ICC payload it cannot use for a color transform.
    return color.isValid() || !color.iccProfile().isEmpty();
}
#ifdef IX_PDF_MODULE
ImageResult readPdf(const QString &path, int page) {
    static QLibrary module(optionalModulePath(QStringLiteral(IX_PDF_MODULE)));
    using Read = ImageResult (*)(const QString &, int, qint64);
    static const auto read = reinterpret_cast<Read>(module.resolve("ixReadPdf"));
    auto result = read ? read(path, page, imageMemoryLimit()) : ImageResult{{}, QStringLiteral("PDF-Modul ist nicht verfügbar.")};
    result.error = localized(result.error);
    return result;
}
class PdfCodec final : public ImageCodec {
  public:
    bool accepts(const QString &path) const override { return QFileInfo(path).suffix().compare(QStringLiteral("pdf"), Qt::CaseInsensitive) == 0; }
    ImageResult read(const QString &path, int page) const override { return readPdf(path, page); }
    QList<FormatCapability> capabilities() const override {
        return {{QStringLiteral("PDF"), {QStringLiteral("pdf")}, PluginStore::formatEnabled("pdf"), false, QStringLiteral("Qt PDF / PDFium")}};
    }
};
#endif
QString backend(const QByteArray &f) {
    if (f == "cbz" || f == "zip")
        return QStringLiteral("üxzView / KArchive");
    if (f == "png")
        return QStringLiteral("Qt / libpng");
    if (f == "tiff")
        return QStringLiteral("Qt / libtiff");
    if (f == "webp")
        return QStringLiteral("Qt / libwebp");
    if (f == "avif")
        return QStringLiteral("KImageFormats / libavif");
    if (f == "heif" || f == "heic" || f == "avci" || f == "hej2")
        return QStringLiteral("KImageFormats / libheif");
    if (f == "jxl")
        return QStringLiteral("KImageFormats / libjxl");
    if (f == "exr")
        return QStringLiteral("KImageFormats / OpenEXR");
    if (f == "jp2" || f == "j2k")
        return QStringLiteral("Qt/KImageFormats / JasPer/OpenJPEG");
    if (f == "svg" || f == "svgz")
        return QStringLiteral("Qt SVG");
    if (isRawFormat(f))
        return QStringLiteral("KImageFormats / LibRaw");
    return QStringLiteral("Qt / KImageFormats");
}
QByteArray normalized(QByteArray f) {
    return canonicalSaveFormat(std::move(f));
}
QList<QByteArray> installedFormats(const QString &field);
class QtCodec final : public ImageCodec {
  public:
    bool accepts(const QString &) const override {
        return true;
    }
    ImageResult read(const QString &path, int page) const override {
        const bool profile=qEnvironmentVariableIntValue("IX_PROFILE_IMAGE_LOAD")!=0;
        QElapsedTimer timer; if(profile) timer.start();
        qint64 previous=0;
        const auto stage=[&](const char *name) {
            if (!profile) return;
            const auto now=timer.nsecsElapsed();
            qInfo("ix-codec %s %.3f ms",name,(now-previous)/1e6); previous=now;
        };
        ImageResult out;
        QImageReader reader(path);
        reader.setAutoTransform(true);
        if (!reader.canRead()) {
            out.error = reader.errorString();
            return out;
        }
        const auto detectedFormat = reader.format();
        if (!PluginStore::formatEnabled(normalized(detectedFormat))) {
            out.error = IX_TEXT("Dieses Format wurde in der Plugin-Verwaltung deaktiviert.");
            return out;
        }
#ifdef IX_PDF_MODULE
        if (detectedFormat == "pdf") return readPdf(path, page);
#else
        if (detectedFormat == "pdf") return {{}, IX_TEXT("PDF-Modul ist nicht verfügbar.")};
#endif
        // Query the directory count before size(): the TIFF plugin may open a
        // second libtiff handle on the same device when counting pages. Reading
        // size first leaves that device past its header in some Qt versions.
        const int count = reader.imageCount();
        auto dimensions = reader.size();
        const auto pixelFormat = reader.imageFormat();
        const auto pixelBytes = imageBufferBytes(dimensions,pixelFormat);
        const bool large = dimensions.isValid() && (!safeSize(dimensions) ||
            (imageStorageOptions().spillThresholdBytes > 0 && pixelBytes > imageStorageOptions().spillThresholdBytes));
        const qint64 decodeRows=qint64(dimensions.width())*64 + qint64(dimensions.height())*sizeof(void *);
        if (large && ((detectedFormat != "png" && detectedFormat != "jpeg" && detectedFormat != "jpg") ||
            page != 0 || pixelBytes <= 0 || !canAllocateImage(dimensions,pixelFormat,decodeRows))) {
            out.error = imageSizeLimitError(dimensions);
            return out;
        }
        if (large && (detectedFormat == "jpeg" || detectedFormat == "jpg")) {
            // Progressive JPEG keeps coefficient arrays for the entire image;
            // backing only its final pixels would not bound decoder memory.
            QFile header(path);
            bool sequential = false;
            if (header.open(QIODevice::ReadOnly) && header.read(2) == QByteArray::fromHex("ffd8")) {
                for (int segments=0; segments<4096 && header.pos()<16*MiB; ++segments) {
                    char marker=0, code=0;
                    if (!header.getChar(&marker) || uchar(marker)!=0xff) break;
                    do { if (!header.getChar(&code)) break; } while (uchar(code)==0xff && header.pos()<16*MiB);
                    if (uchar(code)==0xc0 || uchar(code)==0xc1) { sequential=true; break; }
                    if (uchar(code)==0xc2 || uchar(code)==0xca || uchar(code)==0xda || uchar(code)==0xd9) break;
                    const auto length=header.read(2);
                    if (length.size()!=2) break;
                    const int bytes=(uchar(length[0])<<8)|uchar(length[1]);
                    if (bytes<2 || !header.seek(header.pos()+bytes-2)) break;
                }
            }
            if (!sequential) { out.error=IX_TEXT("Dieses große JPEG benötigt einen sequenziellen Decoder; progressive JPEGs überschreiten das RAM-Budget."); return out; }
        }
        if (page < 0 || (count > 0 && page >= count)) {
            out.error = IX_TEXT("Seite nicht vorhanden.");
            return out;
        }
        if (page > 0 && !reader.jumpToImage(page)) {
            // Animated formats often only support sequential access.
            reader.setFileName(path);
            reader.setAutoTransform(true);
            for (int i = 0; i < page; ++i)
                if (reader.read().isNull()) {
                    out.error = reader.errorString();
                    return out;
                }
        }
        auto &d = out.document;
        stage("header");
        std::optional<ImageLoadCache::PreviewPixels> preview;
        if (!large && page == 0 && count == 1 && (detectedFormat == "png" || detectedFormat == "bmp") &&
            reader.transformation() == QImageIOHandler::TransformationNone)
            preview = ImageLoadCache::takePreviewPixels(path, dimensions, pixelFormat, detectedFormat);
        if (preview && profile) qInfo("ix-codec reused preview pixels");
        if (!preview && !large && page == 0 && count == 1 && pixelBytes >= MiB && pixelBytes <= 96 * MiB &&
            (detectedFormat == "png" || detectedFormat == "bmp") &&
            reader.transformation() == QImageIOHandler::TransformationNone &&
            !reader.supportsOption(QImageIOHandler::ScaledSize) &&
            (detectedFormat != "png" || !ApngCodec().accepts(path))) {
            preview = ImageLoadCache::decodePreviewPixels(path, dimensions, pixelFormat, detectedFormat, [&] {
                auto pixels = reader.read();
                return ImageLoadCache::PreviewPixels{pixels, std::max(20, reader.nextImageDelay()), reader.loopCount()};
            });
        }
        if (preview) {
            d.pixels = std::move(preview->pixels);
        } else if (large) {
            try {
                const auto transformation = reader.transformation();
                reader.setAutoTransform(false);
                d.pixels = allocateImage(dimensions,pixelFormat,decodeRows,true);
                const auto *mapped = d.pixels.constBits();
                if (!reader.read(&d.pixels) || d.pixels.constBits()!=mapped) {
                    d.pixels={}; out.error=IX_TEXT("Der Decoder kann dieses Bild nicht direkt in den ausgelagerten Puffer lesen."); return out;
                }
                d.pixels=transformImageOrientation(d.pixels,int(transformation));
            } catch (const std::exception &error) { d.pixels={}; out.error=localized(QString::fromUtf8(error.what())); return out; }
        } else d.pixels = reader.read();
        if (d.empty()) {
            out.error = reader.errorString();
            return out;
        }
        if (!imageIsFileBacked(d.pixels) && !safeSize(d.pixels.size(), std::max(8, d.pixels.depth() / 8))) {
            out.error = IX_TEXT("Bild zu groß.");
            d.pixels = {};
            return out;
        }
        stage("pixels");
        d.path = QFileInfo(path).absoluteFilePath();
        // Some handlers clear their format after reading the final image.
        d.format = detectedFormat;
        d.page = page;
        d.pageCount = std::max(1, count);
        d.animated = reader.supportsAnimation() && (count != 1);
        d.delayMs = preview ? preview->delayMs : std::max(20, reader.nextImageDelay());
        d.loopCount = preview ? preview->loopCount : reader.loopCount();
        for (const auto &key : d.pixels.textKeys())
            d.text.insert(key, d.pixels.text(key));
        QFile file(path);
        d.fileBytes = file.size();
        stage("properties");
        d.metadata = readMetadata(path, d.metadataWarning);
        if (d.metadata) {
            d.sourceHasExif = d.metadata->hasExif || d.metadata->hasIptc || d.metadata->hasXmp;
        } else if (file.open(QIODevice::ReadOnly)) {
            // Only probe when the metadata reader cannot supply an answer.
            // Preserve conservative export warnings in unsupported/metadata-free
            // builds without rereading a header after successful Exiv2 parsing.
            auto head = file.read(256 * 1024);
            d.sourceHasExif = head.contains("Exif\0\0") || head.contains("http://ns.adobe.com/xap/") ||
                              head.contains("Photoshop 3.0");
        }
        stage("metadata");
        return out;
    }
    QStringList extensions() const override {
        // Read Qt plugin metadata without constructing decoders or mapping their dependencies.
        static const QStringList keys = [] {
            QStringList out{QStringLiteral("bmp"),  QStringLiteral("dib"), QStringLiteral("jpg"),
                            QStringLiteral("jpeg"), QStringLiteral("png"), QStringLiteral("pbm"),
                            QStringLiteral("pgm"),  QStringLiteral("ppm"), QStringLiteral("xbm"),
                            QStringLiteral("xpm")};
            const auto cached = installedFormats(QStringLiteral("pluginKeys"));
            if (cached.isEmpty()) {
                for (auto plugin : PluginStore::builtins())
                    for (auto format : plugin.toObject().value(QStringLiteral("formats")).toArray())
                        out.append(format.toString());
            } else {
                for (const auto &key : cached) out.append(QString::fromLatin1(key));
            }
            out.removeDuplicates();
            return out;
        }();
        QStringList result;
        for (const auto &key : keys)
            if (key != QStringLiteral("pdf") && PluginStore::formatEnabled(key.toLatin1()))
                result.append(key);
        return result;
    }
    QList<FormatCapability> capabilities() const override {
        static const QList<FormatCapability> cached = [] {
            QMap<QByteArray, FormatCapability> formats;
            auto readers = installedFormats(QStringLiteral("readers"));
            if (readers.isEmpty()) readers = QImageReader::supportedImageFormats();
            for (const auto &ext : readers) {
                auto key = normalized(ext);
                if (key == "pdf") continue; // The bounded PDF codec owns this capability.
                auto &f = formats[key];
                f.name = QString::fromLatin1(key).toUpper();
                f.extensions.append(QString::fromLatin1(ext));
                f.read = true;
                f.library = backend(key);
            }
            for (const auto &ext : CodecRegistry::writableExtensions()) {
                auto key = normalized(ext);
                auto &f = formats[key];
                f.name = QString::fromLatin1(key).toUpper();
                if (!f.extensions.contains(QString::fromLatin1(ext)))
                    f.extensions.append(QString::fromLatin1(ext));
                f.write = true;
                f.library = backend(key);
            }
            return formats.values();
        }();
        auto result = cached;
        for (auto &cap : result) {
            const auto key = normalized(cap.extensions.first().toLatin1());
            if (!PluginStore::formatEnabled(key))
                cap.read = cap.write = false;
            if (key == "jpeg")
                cap.library = jpegliEnabled() ? QStringLiteral("libjpeg-turbo / jpegli (encoder)")
                                               : QStringLiteral("libjpeg-turbo / Qt (encoder)");
        }
        return result;
    }
};
} // namespace
CodecRegistry::CodecRegistry() {
    initializeImageMemoryLimit();
    add(std::make_shared<QtCodec>());
    add(std::make_shared<ApngCodec>());
    add(std::make_shared<TurboJpegCodec>());
#ifdef IX_PDF_MODULE
    add(std::make_shared<PdfCodec>());
#endif
}
void CodecRegistry::add(std::shared_ptr<ImageCodec> c) {
    codecs_.prepend(std::move(c));
    cachedOpenFilter_.clear();
    cachedSaveFilter_.clear();
}
ImageResult CodecRegistry::read(const QString &p, int page) const {
    if (!PluginStore::formatEnabled(QFileInfo(p).suffix().toLower().toLatin1()))
        return {{}, IX_TEXT("Dieses Format wurde in der Plugin-Verwaltung deaktiviert.")};
    if (!QFileInfo(p).isFile())
        return {{}, IX_TEXT("Datei nicht gefunden: %1").arg(p)};
    // The first codec that claims a file owns it, including the failure: a codec
    // may know a less tolerant interpretation than the generic Qt handler, so a
    // later handler must not silently reinterpret the same bytes.
    for (const auto &c : codecs_)
        if (c->accepts(p)) {
            auto result = c->read(p, page);
            if (result.ok() && !PluginStore::formatEnabled(normalized(result.document.format)))
                return {{}, IX_TEXT("Dieses Format wurde in der Plugin-Verwaltung deaktiviert.")};
            if (result.ok())
                result.document.sourceModified = QFileInfo(p).lastModified();
            return result;
        }
    return {{}, IX_TEXT("Kein passender Decoder gefunden.")};
}
namespace {
QList<QByteArray> installedFormats(const QString &field) {
#ifdef Q_OS_WIN
    // The Windows bundle probes its own plugins during deployment. A custom
    // plugin search path or a changed installation needs a fresh Qt probe.
    const QDir app(QCoreApplication::applicationDirPath());
    QFile file(app.filePath(QStringLiteral("image-writers.json")));
    if (!file.open(QIODevice::ReadOnly) || file.size() > 65536) return {};
    const auto cache = QJsonDocument::fromJson(file.readAll()).object();
    if (cache.value(QStringLiteral("qt")).toString() != QString::fromLatin1(qVersion())) return {};
    for (const auto &root : QCoreApplication::libraryPaths())
        if (QDir(root) != app && QDir(root).exists(QStringLiteral("imageformats"))) return {};
    QJsonObject plugins;
    const QDir folder(app.filePath(QStringLiteral("imageformats")));
    for (const auto &entry : folder.entryInfoList({QStringLiteral("*.dll")}, QDir::Files))
        plugins.insert(entry.fileName(), entry.size());
    if (plugins.isEmpty() || plugins != cache.value(QStringLiteral("plugins")).toObject()) return {};
    QList<QByteArray> formats;
    for (const auto &entry : cache.value(field).toArray()) {
        const auto key = entry.toString().toLatin1();
        if (key.isEmpty() || key.size() > 32 || !std::all_of(key.cbegin(), key.cend(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        })) return {};
        formats.append(key);
    }
    // Detect a truncated or edited list even if the plugin inventory matches.
    const auto digest = QCryptographicHash::hash(formats.join('\n'), QCryptographicHash::Sha256).toHex();
    if (cache.value(field + QStringLiteral("Sha256")).toString().toLatin1() == digest &&
        formats.contains("jpeg") && (field == QStringLiteral("pluginKeys") || formats.contains("png")))
        return formats;
#else
    Q_UNUSED(field);
#endif
    return {};
}
} // namespace
const QList<QByteArray> &CodecRegistry::writableExtensions() {
    static const auto writers = [] {
        auto formats = installedFormats(QStringLiteral("writers"));
        if (formats.isEmpty()) formats = QImageWriter::supportedImageFormats();
        formats.removeIf([](const QByteArray &extension) {
            const auto format = normalized(extension);
            return format == "icns" || format == "pdf";
        });
        for (const auto *alias : {"jpg", "jpeg", "jfif"})
            if (!formats.contains(alias))
                formats.append(alias);
        return formats;
    }();
    return writers;
}
bool CodecRegistry::canWrite(const QByteArray &f) {
    const auto format = normalized(f);
    if (!PluginStore::formatEnabled(format)) return false;
    // Both codecs are built into the supported Qt builds.
    if (format == "jpeg" || format == "png") return true;
    const auto &writers = writableExtensions();
    return std::any_of(writers.cbegin(), writers.cend(), [&](const auto &extension) {
        return normalized(extension) == format;
    });
}
QStringList CodecRegistry::exportLosses(const ImageDocument &d, const QByteArray &f,
                                       const EncodeOptions *encode, std::optional<bool> transparency) {
    QStringList losses;
    auto format = normalized(f);
    if (d.pageCount > 1)
        losses.append(IX_TEXT("Es wird nur die aktuelle Seite / der aktuelle Frame gespeichert."));
    const bool warnExif = !encode || encode->keepExif, warnIptc = !encode || encode->keepIptc,
               warnXmp = !encode || encode->keepXmp, warnIcc = !encode || encode->keepIcc;
    if (d.sourceHasExif && (!d.metadata || !metadataWritable(format) || exportNeedsStreaming(d.pixels)) &&
        (warnExif || warnIptc || warnXmp))
        losses.append(
            IX_TEXT("EXIF-, IPTC- und XMP-Daten werden beim Export nicht vollständig übernommen. "
                    "Die EXIF-Ausrichtung ist bereits auf die Pixel angewendet."));
    if (!alphaWritable(format) && (transparency ? *transparency : imageHasRealTransparency(d.pixels)))
        losses.append(encode && encode->alphaWhite == 0
            ? IX_TEXT("Dieses Ausgabeformat erhält den Alphakanal nicht zuverlässig.")
            : IX_TEXT("Dieses Ausgabeformat erhält den Alphakanal nicht zuverlässig. "
                      "Transparenz wird auf Weiß reduziert."));
    if (d.pixels.pixelFormat().typeInterpretation() == QPixelFormat::FloatingPoint && format != "exr")
        losses.append(IX_TEXT("HDR-Gleitkommawerte können auf den Bereich 0–1 begrenzt werden."));
    if (imageChannelBits(d.pixels) > 8 && format != "png" && format != "tiff" && format != "exr")
        losses.append(IX_TEXT("Die Farbtiefe wird auf 8 Bit pro Kanal reduziert."));
    if (warnIcc && format != "png" && format != "jpeg" && format != "tiff" &&
        format != "webp" && hasColorProfile(d.pixels))
        losses.append(IX_TEXT("Das ICC-Farbprofil wird in diesem Format nicht zuverlässig gespeichert."));
    return losses;
}
QString CodecRegistry::save(const ImageDocument &d, const QString &path, const QByteArray &requested,
                            int quality, bool allowLoss, const std::optional<QString> &expectedTarget,
                            const std::function<QString()> &beforeCommit) const {
    EncodeOptions encode;
    encode.quality = quality;
    // The quality-only API (including classic batch) has no lossless switch.
    encode.lossless = quality >= 100 && normalized(requested.isEmpty()
        ? QFileInfo(path).suffix().toLatin1() : requested) == "webp";
    return saveWithOptions(d, path, requested, encode, allowLoss, expectedTarget, beforeCommit);
}
QString CodecRegistry::saveWithOptions(const ImageDocument &document, const QString &path,
                                       const QByteArray &requested, const EncodeOptions &encode,
                                       bool allowLoss, const std::optional<QString> &expectedTarget,
                                       const std::function<QString()> &beforeCommit) const {
    const auto format = normalized(requested.isEmpty() ? QFileInfo(path).suffix().toLatin1() : requested);
    if (document.empty())
        return IX_TEXT("Kein Bild geladen.");
    if (!canWrite(format))
        return IX_TEXT("Kein Encoder für %1 verfügbar.").arg(QString::fromLatin1(format));
    if (normalized(QFileInfo(path).suffix().toLatin1()) != format)
        return IX_TEXT("Dateiendung und Ausgabeformat stimmen nicht überein.");
    if (!allowLoss) {
        if (const auto error = encodeLimitError(document.pixels, format); !error.isEmpty())
            return error;
        const auto losses = exportLosses(document, format, &encode);
        if (!losses.isEmpty()) return losses.join(QLatin1Char('\n'));
    }
    const auto targetRevision = [&] {
        return QFileInfo::exists(path) ? imageFileKey(path) : QString();
    };
    const auto current = targetRevision();
    const auto authorized = expectedTarget.value_or(current);
    const auto changedTarget = [] {
        return IX_TEXT("Die Zieldatei wurde inzwischen verändert. Bitte vor dem Speichern erneut prüfen.");
    };
    const auto regularTarget = [&] {
        const QFileInfo info(path);
        return !info.isSymLink() && !info.isJunction() && (!info.exists() || info.isFile());
    };
    if (!regularTarget()) return changedTarget();
    if (current != authorized)
        return changedTarget();
    return writeAtomically(path, !authorized.isEmpty(),
        [&](QIODevice &file) {
            const auto error = encodeImage(document, file, format, encode);
            if (!error.isEmpty()) return error;
            if (encode.maximumBytes > 0 && file.size() > encode.maximumBytes)
                return IX_TEXT("Größenlimit überschritten. Datei wurde nicht gespeichert.");
            return QString();
        }, [&] {
            if (beforeCommit) {
                const auto error = beforeCommit();
                if (!error.isEmpty()) return error;
            }
            return regularTarget() && targetRevision() == authorized ? QString() : changedTarget();
        });
}
namespace {
QString checkEncodeLimits(const QImage &pixels, const QByteArray &format, bool streaming, bool jpegli) {
    if (pixels.isNull())
        return IX_TEXT("Kein Bild geladen.");
    if (format == "jpeg" && (pixels.width() > 65500 || pixels.height() > 65500))
        return IX_TEXT("JPEG unterstützt höchstens 65.500 Pixel pro Achse. Bitte PNG verwenden.");
    if (!streaming)
        return {};
    if (qint64(pixels.width()) * 64 + qint64(pixels.height()) * qint64(sizeof(void *)) > imageMemoryLimit())
        return imageSizeLimitError({pixels.width(), 1}, 64);
    if (format != "png" && format != "jpeg")
        return IX_TEXT("Für dieses große Bild ist nur der zeilenweise PNG- oder JPEG-Export freigegeben.");
    if (format == "jpeg" && !jpegli)
        return IX_TEXT("Für dieses große Bild ist der JPEG-Export nur mit aktiviertem Jpegli-Encoder möglich.");
    return {};
}
} // namespace
QString CodecRegistry::encodeLimitError(const QImage &pixels, const QByteArray &format) {
    const bool streaming = exportNeedsStreaming(pixels);
    return checkEncodeLimits(pixels, format, streaming, streaming && format == "jpeg" && jpegliEnabled());
}
CodecRegistry::PreparedEncode CodecRegistry::prepareEncodePixels(const QImage &pixels, const QByteArray &format,
                                                                const EncodeOptions &encode, QString &error) const {
    const bool streaming = exportNeedsStreaming(pixels);
    const bool jpegli = format == "jpeg" && jpegliEnabled();
    error = checkEncodeLimits(pixels, format, streaming, jpegli);
    if (!error.isEmpty())
        return {};
    // Qt exposes PNG XMP as ordinary text. Filter it before any writer,
    // including size probes and formats without an XMP retention control.
    const bool tags = metadataWritable(format);
    const ImagePropertyFilter filter{tags && encode.keepExif, tags && encode.keepIptc,
                                     tags && encode.keepXmp, encode.keepIcc};
    QImage output = filter.apply(pixels);
    if (output.isNull()) {
        error = IX_TEXT("Speicher nicht verfügbar.");
        return {};
    }
    // alphaWhite != 0 (legacy default) flattens transparency onto white for
    // formats without alpha. alphaWhite == 0 skips compositing.
    // The save dialog resolves Ask mode before encoding. jpegli flattens internally,
    // so JPEG only needs this pass when the Qt writer is selected.
    if (!jpegli && encode.alphaWhite != 0 && output.hasAlphaChannel() &&
        !alphaWritable(format) && imageHasRealTransparency(output)) {
        QImage flat;
        try { flat = allocateImage(output.size(), QImage::Format_RGB32, imageIsFileBacked(output) ? 0 : output.sizeInBytes()); }
        catch (const std::exception &e) { error = localized(QString::fromUtf8(e.what())); return {}; }
        // Premultiply once for the whole image when that copy fits the budget
        // instead of allocating per row; on allocation failure fall back to
        // the row-by-row path below. Same pixels either way.
        QImage premultiplied;
        const auto resident = (imageIsFileBacked(output) ? 0 : output.sizeInBytes()) +
                              (imageIsFileBacked(flat) ? 0 : flat.sizeInBytes());
        if (flat.sizeInBytes() <= imageMemoryLimit() - resident) {
            try { premultiplied = output.convertToFormat(QImage::Format_ARGB32_Premultiplied); }
            catch (const std::bad_alloc &) { /* Use the row path. */ }
        }
        for (int y=0; y<output.height(); ++y) {
            const QRgb *source = nullptr;
            QImage rowPremultiplied;
            if (!premultiplied.isNull()) {
                source = reinterpret_cast<const QRgb *>(premultiplied.constScanLine(y));
            } else {
                QImage input(output.constScanLine(y),output.width(),1,output.bytesPerLine(),output.format());
                input.setColorTable(output.colorTable());
                rowPremultiplied = input.convertToFormat(QImage::Format_ARGB32_Premultiplied);
                if (rowPremultiplied.isNull()) {
                    error = IX_TEXT("Speicher nicht verfügbar.");
                    return {};
                }
                source = reinterpret_cast<const QRgb *>(rowPremultiplied.constBits());
            }
            auto *target=reinterpret_cast<QRgb *>(flat.scanLine(y));
            for (int x=0;x<flat.width();++x) {
                const auto pixel=source[x]; const int white=255-qAlpha(pixel);
                target[x]=qRgb(qRed(pixel)+white,qGreen(pixel)+white,qBlue(pixel)+white);
            }
        }
        inheritImageProperties(output, flat);
        output = flat;
    }
    return {std::move(output), streaming, jpegli};
}
QString CodecRegistry::encodeImage(const ImageDocument &document, QIODevice &device,
                                   const QByteArray &format, const EncodeOptions &encode) const {
    // Prepare once here; target-size probes share the prepared copy via
    // encodeImagePrepared instead of repeating this per quality.
    QString prepError;
    const auto prepared = prepareEncodePixels(document.pixels, format, encode, prepError);
    if (!prepError.isEmpty())
        return prepError;
    return encodeImagePrepared(document, prepared, device, format, encode);
}
QString CodecRegistry::encodeImagePrepared(const ImageDocument &document, const PreparedEncode &prepared,
                                            QIODevice &device, const QByteArray &format,
                                            const EncodeOptions &encode) const {
    const int quality = std::clamp(encode.quality, 0, 100);
    QByteArray encoded;
    QBuffer buffer(&encoded);
    // A successful Exiv2 read can own an entirely empty metadata container.
    // Do not collect/rewrite the complete encoded file merely for that object;
    // ICC, text and density already belong to the image encoder's output.
    const bool attach = document.metadata && document.metadata->data && metadataWritable(format) && !prepared.streaming &&
                        ((encode.keepExif && document.metadata->hasExif) ||
                         (encode.keepIptc && document.metadata->hasIptc) ||
                         (encode.keepXmp && document.metadata->hasXmp));
    QIODevice *destination = &device;
    if (attach) {
        buffer.open(QIODevice::WriteOnly);
        destination = &buffer;
    }
    // Only metadata rewriting requires a complete encoded memory buffer.
    // Other exports can stream into the same atomic QSaveFile transaction.
    QImageWriter writer(destination, format);
    // Qt switches WebP to lossless at quality 100. Reserve it for that mode.
    writer.setQuality(encode.lossless ? 100 : std::min(quality, maxLossyQuality(format)));
    if (format == "png" && encode.compressionLevel >= 0) {
        // Qt's PNG writer maps its 0–100 compression setting to zlib levels.
        writer.setCompression(std::clamp(encode.compressionLevel, 0, 9) * 11);
    } else if (format == "avif" || format == "heif" || format == "heic" ||
        format == "jxl" || format == "png" || format == "tiff")
        writer.setCompression(encode.effort);
    // Older profiles may request GIF interlacing, which this writer cannot configure.
    Q_UNUSED(encode.interlaced);
    const QImage &output = prepared.pixels;
    QString encodeError;
    if (prepared.jpegli) {
        encodeError = writeJpegli(*destination, output, quality,
                                  JpegliOptions{encode.progressive, encode.noSubsampling,
                                                encode.alphaWhite != 0});
    } else if (format == "jpeg") {
        encodeError = writeQtJpeg(*destination, output, writer.quality(), encode.progressive);
    } else {
        encodeError = writer.write(output) ? QString() : writer.errorString();
    }
    if (!encodeError.isEmpty() || !attach)
        return encodeError;

    auto metadata = *document.metadata;
    metadata.hasExif &= encode.keepExif;
    metadata.hasIptc &= encode.keepIptc;
    metadata.hasXmp &= encode.keepXmp;
    QString error;
    encoded = attachMetadata(std::move(encoded), metadata, output.size(), document.dpiX(), document.dpiY(),
                             document.modified || document.staleExifThumbnail, error);
    if (!error.isEmpty())
        return error;
    if (device.write(encoded) != encoded.size())
        return device.errorString();
    return {};
}
QList<FormatCapability> CodecRegistry::capabilities() const {
    QList<FormatCapability> all;
    for (const auto &c : codecs_)
        all.append(c->capabilities());
    return all;
}
QStringList CodecRegistry::extensions() const {
    QStringList x;
    for (const auto &codec : codecs_)
        x.append(codec->extensions());
    x.removeDuplicates();
    return x;
}
QString CodecRegistry::openFilter() const {
    QStringList patterns;
    QMap<QString, QStringList> groups;
    // Opening needs reader keys, not full reader/writer discovery, which maps
    // optional decoder libraries into the process before the chooser is shown.
    for (const auto &extension : extensions()) {
        const auto pattern = QStringLiteral("*.%1").arg(extension);
        patterns.append(pattern);
        groups[QString::fromLatin1(normalized(extension.toLatin1())).toUpper()].append(pattern);
    }
    QStringList filters{IX_TEXT("Bilddateien") + QStringLiteral(" (%1)").arg(patterns.join(QLatin1Char(' ')))};
    for (auto group = groups.cbegin(); group != groups.cend(); ++group)
        filters.append(QStringLiteral("%1 (%2)").arg(group.key(), group.value().join(QLatin1Char(' '))));
    filters.append(IX_TEXT("Alle Dateien") + QStringLiteral(" (*)"));
    return filters.join(QStringLiteral(";;"));
}
QString CodecRegistry::saveFilter() const {
    QStringList filters;
    for (const auto &f : writableSaveFormats()) filters.append(f.filter());
    return filters.join(QStringLiteral(";;"));
}
const QString &CodecRegistry::cachedSaveFilter() const {
    if (cachedSaveFilter_.isEmpty())
        cachedSaveFilter_ = saveFilter();
    return cachedSaveFilter_;
}
const QString &CodecRegistry::cachedOpenFilter() const {
    const auto language = uiLanguage();
    if (cachedOpenFilter_.isEmpty() || openFilterLanguage_ != language) {
        cachedOpenFilter_ = openFilter();
        openFilterLanguage_ = language;
    }
    return cachedOpenFilter_;
}
} // namespace ix
