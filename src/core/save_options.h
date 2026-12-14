// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "codec_registry.h"
#include "file_revision.h"
// Central save/compression options: per-format encoder capabilities, the
// persisted user settings, named profiles, and the target-file-size optimizer.
#include <QByteArray>
#include <QFuture>
#include <QJsonObject>
#include <QStringList>
#include <QSize>
#include <atomic>
#include <functional>
#include <optional>
class QImage;
class QSettings;
namespace ix {
struct ImageDocument;
class CodecRegistry;
// Encoder capabilities per format id (canonical, e.g. "jpeg", "webp").
struct SaveCapabilities {
    QByteArray format;
    bool quality = false;      // Manual quality slider (0-100).
    int defaultQuality = 95;
    bool lossless = false;      // Lossless toggle (WebP/AVIF/PNG-style).
    bool effort = false;        // Compression effort/speed control.
    int minEffort = 0, maxEffort = 100, defaultEffort = 50;
    bool progressive = false;   // JPEG progressive.
    bool subsampling = false;   // JPEG chroma subsampling control.
    bool interlaced = false;    // GIF interlace.
    bool targetSize = false;    // Target-size optimizer available.
    bool metadataExif = false, metadataIptc = false, metadataXmp = false;
    bool metadataIcc = false, orientation = false;
    bool pngLevel = false;      // PNG compression level.
};
SaveCapabilities saveCapabilities(const QByteArray &format);
// All user-facing compression settings for one export.
struct SaveOptions {
    QByteArray format = "jpeg";
    int quality = 95;               // Manual quality 0-100 (lossy formats).
    bool lossless = false;          // Lossless mode where supported.
    int effort = 50;                // Encoder effort/speed.
    bool progressive = false;       // JPEG progressive.
    bool noSubsampling = false;     // JPEG: disable chroma subsampling.
    bool interlaced = false;        // GIF interlaced.
    int pngLevel = 6;               // PNG compression level 0-9.
    enum class AlphaMode { White = 0, Keep = 1, Ask = 2 };
    AlphaMode alphaMode = AlphaMode::White; // PNG->JPEG transparency handling.
    bool keepExif = true, keepIptc = true, keepXmp = true, keepIcc = true;
    // Orientation is already applied to pixels on decode; the flag is stored
    // for a future tag-normalization step and currently changes nothing.
    bool fixOrientation = true;
    bool targetSizeEnabled = false;
    bool strictTargetSize = false;
    static constexpr qint64 MaxTargetBytes = 2048 * MiB;
    qint64 targetBytes = 150 * 1024; // Target file size in bytes.
    // Effective quality for this image and option set. Never persisted.
    int autoQuality = -1;
    QJsonObject toJson() const;
    static SaveOptions fromJson(const QJsonObject &object);
    bool operator==(const SaveOptions &) const = default;
};
SaveOptions defaultSaveOptions(const QByteArray &format);
CodecRegistry::EncodeOptions saveEncodeOptions(const SaveOptions &options);
// Persistence helpers (QSettings-backed, portable-compatible).
SaveOptions loadSaveOptions(const QByteArray &format);
void cacheSaveOptions(const SaveOptions &options);
void writeSaveOptions(QSettings &settings, const SaveOptions &options);
void storeSaveOptions(const SaveOptions &options);
// Named profiles: map profile name -> options JSON.
QJsonObject loadSaveProfiles();
void storeSaveProfiles(const QJsonObject &profiles);
QString saveProfileError(const QString &name, const QJsonObject &profiles, bool exists);
// Target-size optimization: binary search + refinement over the real encoder.
// Measures encoded output without touching the destination file. If the
// target cannot be reached, returns the lowest tested quality (or lossless).
// Progress callback receives (step, steps); cancel aborts early.
struct TargetSizeResult {
    std::optional<int> quality;
    qint64 bytes = -1;
    QString error;
};
TargetSizeResult optimizeForTargetSize(const ImageDocument &document, const SaveOptions &options,
                                       const CodecRegistry &registry,
                                       const std::function<bool(int, int)> &progress,
                                       const std::atomic_bool &cancel);
struct DocumentSaveResult {
    QString error;
    ImageFileState source;
    std::shared_ptr<const Metadata> metadata = {};
    QString metadataWarning = {};
    qint64 outputBytes = 0;
};
// The caller has already confirmed the destination and resolved interactive options.
DocumentSaveResult saveDocument(const CodecRegistry &registry, const ImageDocument &document,
                                const QString &path, const QString &expectedTarget,
                                const SaveOptions &options, const QFuture<TargetSizeResult> &probe,
                                bool adopt, const std::atomic_bool &cancel);
} // namespace ix
