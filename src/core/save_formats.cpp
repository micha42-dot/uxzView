// SPDX-License-Identifier: GPL-3.0-or-later
#include "save_formats.h"
#include "codec_registry.h"
#include "plugin_store.h"
#include <QDir>
#include <QFileInfo>
#include <QMap>
#include <algorithm>
namespace ix {
QByteArray canonicalSaveFormat(QByteArray format) {
    format = format.toLower();
    if (format == "jpg" || format == "jpe" || format == "jfif") return "jpeg";
    if (format == "tif") return "tiff";
    return format;
}
QString SaveFormat::suffix() const {
    return id == "jpeg" ? QStringLiteral("jpg") : extensions.value(0);
}
QString SaveFormat::filter() const {
    QStringList patterns;
    for (const auto &extension : extensions) patterns.append(QStringLiteral("*.") + extension);
    return label + QStringLiteral(" (") + patterns.join(QLatin1Char(' ')) + QLatin1Char(')');
}
QList<SaveFormat> writableSaveFormats() {
    QMap<QByteArray, SaveFormat> formats;
    for (const auto &extension : CodecRegistry::writableExtensions()) {
        const auto id = canonicalSaveFormat(extension);
        auto &format = formats[id];
        format.id = id;
        format.extensions.append(QString::fromLatin1(extension));
    }
    QList<SaveFormat> result;
    for (auto &format : formats) {
        if (!PluginStore::formatEnabled(format.id)) continue;
        // Native and Qt pickers may apply the first wildcard automatically.
        // Qt can enumerate JFIF before JPG even though our default is .jpg.
        const auto preferred = format.extensions.indexOf(format.suffix());
        if (preferred > 0) format.extensions.move(preferred, 0);
        format.label = QString::fromLatin1(format.id).toUpper();
        result.append(std::move(format));
    }
    return result;
}
SaveTarget preferredSaveTarget(const QString &sourcePath, QByteArray sourceFormat,
                               const QList<SaveFormat> &formats, bool preferOriginal,
                               QByteArray fixedFormat) {
    if (formats.isEmpty()) return {};
    const auto source = canonicalSaveFormat(sourceFormat.isEmpty()
        ? QFileInfo(sourcePath).suffix().toLatin1() : sourceFormat);
    const auto wanted = preferOriginal ? source : canonicalSaveFormat(fixedFormat);
    auto selected = std::find_if(formats.cbegin(), formats.cend(), [&](const auto &f) { return f.id == wanted; });
    const bool unavailable = selected == formats.cend();
    if (unavailable) selected = std::find_if(formats.cbegin(), formats.cend(), [](const auto &f) { return f.id == "png"; });
    if (selected == formats.cend()) selected = formats.cbegin();
    const auto suffix = canonicalSaveFormat(QFileInfo(sourcePath).suffix().toLatin1());
    SaveTarget result{*selected, sourcePath, unavailable || sourcePath.isEmpty() || source != selected->id || suffix != selected->id};
    if (!sourcePath.isEmpty() && suffix != selected->id)
        result.suggestedPath = QFileInfo(sourcePath).dir().filePath(QFileInfo(sourcePath).completeBaseName() +
                                                                 QLatin1Char('.') + selected->suffix());
    return result;
}
SaveTarget selectedSaveTarget(QString path, const QString &filter, const QList<SaveFormat> &formats) {
    if (path.isEmpty()) return {};
    const auto suffix = canonicalSaveFormat(QFileInfo(path).suffix().toLatin1());
    auto selected = std::find_if(formats.cbegin(), formats.cend(), [&](const auto &f) { return f.id == suffix; });
    if (selected == formats.cend()) {
        selected = std::find_if(formats.cbegin(), formats.cend(), [&](const auto &f) { return f.filter() == filter; });
        if (selected == formats.cend()) return {};
        path += QLatin1Char('.') + selected->suffix();
    }
    return {*selected, path, false};
}
}
