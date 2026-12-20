// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QDateTime>
#include <QString>
namespace ix {
// Identity and native timestamp precision, independent of image decoding/caches.
// macOS deliberately leaves ctime out: the system rewrites it for asynchronous
// xattr updates (LaunchServices, quarantine/macl, File Provider), which made
// unchanged files look modified mid-read. See the note in the implementation.
QString imageFileKey(const QString &path);
// Stable across in-place edits. Empty for fallback revisions without a native ID.
QString imageFileIdentity(const QString &revision);
struct ImageFileState {
    QString revision;
    QDateTime modified;
    qint64 bytes = 0;
};
ImageFileState observeImageFile(const QString &path);
} // namespace ix
