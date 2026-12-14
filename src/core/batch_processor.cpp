// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 IxView contributors
#include "batch_processor.h"
#include "image_geometry.h"
#include "file_operations.h"
#include "file_revision.h"
#include "save_formats.h"
#include "save_options.h"
#include "localization.h"
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <optional>
namespace ix {
void BatchFileChanges::add(const BatchEntry &entry) {
    if (entry.output.isEmpty() || (!entry.moved && !entry.error.isEmpty())) return;
    affected_.insert(entry.output);
    if (!entry.moved) return;
    affected_.insert(entry.input);
    const auto previous = originalForCurrent_.find(entry.input);
    QString original = entry.input;
    if (previous != originalForCurrent_.end()) {
        original = previous.value();
        originalForCurrent_.erase(previous);
    }
    originalForCurrent_.insert(entry.output, original);
    auto current = currentForOriginal_.find(original);
    if (current == currentForOriginal_.end())
        currentForOriginal_.insert(original, {entry.output, entry.sourceRevision, entry.targetRevision});
    else {
        // A rewrite between moves breaks the proof that loaded pixels still
        // match, even though the original's final path must still be followed.
        if (current->targetRevision != entry.sourceRevision) current->sourceRevision.clear();
        current->path = entry.output;
        current->targetRevision = entry.targetRevision;
    }
}
QString BatchFileChanges::resolve(const QString &original) const {
    const auto current = currentForOriginal_.constFind(original);
    return current == currentForOriginal_.cend() ? original : current->path;
}
std::optional<BatchRelocation> BatchFileChanges::relocation(const QString &original) const {
    const auto current = currentForOriginal_.constFind(original);
    if (current == currentForOriginal_.cend()) return std::nullopt;
    return current.value();
}
QString BatchProcessor::outputName(const QString &input, const QString &pattern, int index,
                                   QAnyStringView ext) {
    QString name = pattern;
    const auto start = name.indexOf(QLatin1Char('#'));
    if (start >= 0) {
        auto end = start + 1;
        while (end < name.size() && name.at(end) == QLatin1Char('#')) ++end;
        name.replace(start, end - start, QString::number(index).rightJustified(end - start, QLatin1Char('0')));
    }
    name.replace(QStringLiteral("{name}"), QFileInfo(input).completeBaseName());
    if (name.isEmpty() || name.endsWith(QLatin1Char('.')) || name.endsWith(QLatin1Char(' ')))
        return {};
    if (!ext.isEmpty()) name += QLatin1Char('.') + ext.toString();
    static const QRegularExpression forbidden(QStringLiteral("[<>:\"/\\\\|?*\\x00-\\x1f]"));
    static const QRegularExpression reserved(QStringLiteral("^(CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(?:\\.|$)"),
                                             QRegularExpression::CaseInsensitiveOption);
    if (name.contains(forbidden) || reserved.match(name).hasMatch() ||
        name.endsWith(QLatin1Char('.')) || name.endsWith(QLatin1Char(' ')))
        return {};
    return name;
}
QList<BatchEntry> BatchProcessor::run(const BatchOptions &o, const std::atomic_bool &cancel,
                                      const std::function<void(int, int)> &progress) {
    std::optional<CodecRegistry> registry;
    if (!o.renameOnly) registry.emplace();
    const auto format = canonicalSaveFormat(o.format);
    auto suffix = QString::fromLatin1(format);
    if (!o.renameOnly) {
        const auto formats = writableSaveFormats();
        const auto writer = std::find_if(formats.cbegin(), formats.cend(),
                                         [&](const auto &candidate) { return candidate.id == format; });
        if (writer != formats.cend()) suffix = writer->suffix();
    }
    const bool optimizeSize = o.targetBytes > 0 && saveCapabilities(format).targetSize;
    std::optional<FileOperations::CatalogBatch> catalogBatch;
    if (o.renameOnly) catalogBatch.emplace();
    FileOperations operations({}, {}, catalogBatch ? &*catalogBatch : nullptr);
    QList<BatchEntry> results;
    QSet<QString> reserved;
    QDir dir(o.outputDirectory);
    if (!dir.exists())
        dir.mkpath(QStringLiteral("."));
    for (int i = 0; i < o.inputs.size(); ++i) {
        if (cancel.load())
            break;
        BatchEntry e{o.inputs[i], {}, {}};
        const auto ext = o.renameOnly ? QFileInfo(e.input).suffix() : suffix;
        auto name = outputName(e.input, o.namePattern, o.start + i, ext);
        if (name.isEmpty()) {
            e.error = QStringLiteral("Ungültiges Namensmuster.");
        } else {
            e.output = dir.absoluteFilePath(name);
            auto key = e.output.toCaseFolded();
            if (QFileInfo::exists(e.output) || reserved.contains(key))
                e.error = QStringLiteral("Ziel existiert bereits; nicht überschrieben.");
            else {
                reserved.insert(key);
                if (o.renameOnly) {
                    const auto result = operations.perform(QStringLiteral("move"), e.input, e.output);
                    e.error = result.error;
                    e.warning = result.warning;
                    e.moved = result.applied;
                    e.sourceRevision = result.sourceRevision;
                    e.targetRevision = result.targetRevision;
                } else {
                    const auto sourceRevision = imageFileKey(e.input);
                    auto image = registry->read(e.input);
                    if (!image.ok())
                        e.error = image.error;
                    else {
                        const auto original = image.document.pixels.size();
                        auto bounds = original;
                        if (o.resizeTo.width() > 0) bounds.setWidth(std::min(original.width(), o.resizeTo.width()));
                        if (o.resizeTo.height() > 0) bounds.setHeight(std::min(original.height(), o.resizeTo.height()));
                        if (bounds != original) {
                            ResizeOptions resize;
                            resize.size = fitPixelSize(original, bounds);
                            resize.dpi = image.document.dpiX();
                            try {
                                image.document.pixels = resample(image.document.pixels, resize, &cancel);
                                image.document.modified = true;
                            } catch (const std::exception &ex) {
                                e.error = QString::fromUtf8(ex.what());
                            }
                        }
                        if (e.error.isEmpty() && !cancel.load()) {
                            // Per-image target-size optimization: never reuse a
                            // quality value across different images.
                            int quality = std::clamp(o.quality, 0, 100);
                            if (optimizeSize) {
                                SaveOptions probe;
                                probe.format = format;
                                probe.quality = quality;
                                probe.targetSizeEnabled = true;
                                probe.targetBytes = o.targetBytes;
                                auto optimized = optimizeForTargetSize(
                                    image.document, probe, *registry, {}, cancel);
                                if (!optimized.quality) {
                                    e.error = optimized.error;
                                } else {
                                    quality = *optimized.quality;
                                }
                            }
                            if (e.error.isEmpty()) {
                                const auto verify = [&] {
                                    if (cancel.load()) return QStringLiteral("Abgebrochen.");
                                    if (sourceRevision != imageFileKey(e.input))
                                        return QStringLiteral("Quelle wurde während der Verarbeitung verändert.");
                                    return QString();
                                };
                                if (optimizeSize) {
                                    CodecRegistry::EncodeOptions encode;
                                    encode.quality = quality;
                                    encode.maximumBytes = o.strictTargetSize ? o.targetBytes : 0;
                                    e.error = registry->saveWithOptions(image.document, e.output, format,
                                                                        encode, o.allowLoss, QString(), verify);
                                    const auto bytes = e.error.isEmpty() ? QFileInfo(e.output).size() : 0;
                                    if (bytes > o.targetBytes)
                                        e.warning = IX_TEXT("Zielgröße überschritten (%1 statt %2 Byte).")
                                                        .arg(bytes).arg(o.targetBytes);
                                } else {
                                    e.error = registry->save(image.document, e.output, format, quality,
                                                             o.allowLoss, QString(), verify);
                                }
                            }
                        } else if (cancel.load())
                            e.error = QStringLiteral("Abgebrochen.");
                    }
                }
            }
        }
        results.append(e);
        if (progress)
            progress(i + 1, o.inputs.size());
    }
    if (catalogBatch) {
        const auto warning = catalogBatch->commit();
        if (!warning.isEmpty()) for (auto &entry : results)
            if (entry.moved) entry.warning = warning;
    }
    return results;
}
} // namespace ix
