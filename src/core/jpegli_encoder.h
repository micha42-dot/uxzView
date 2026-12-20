// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QImage>
#include <QString>
class QIODevice;
namespace ix {
// Experimental and therefore opt-in: the key is absent on a fresh profile, so
// JPEG is written by Qt's built-in writer until the user ticks the box in
// Settings > Experimentell. Read live (no cache) so toggling applies to the
// very next save without a restart.
bool jpegliEnabled();
QString writeQtJpeg(QIODevice &destination, const QImage &image, int quality, bool progressive);
qint64 jpegliWorkingBytes(int width);
struct JpegliOptions {
    bool progressive = false;
    bool noSubsampling = false; // 4:4:4: no chroma subsampling.
    bool flattenAlpha = true;   // Flatten real transparency onto white.
};
QString writeJpegli(QIODevice &destination, const QImage &image, int quality, qint64 byteBudget = 0);
QString writeJpegli(QIODevice &destination, const QImage &image, int quality,
                    const JpegliOptions &options, qint64 byteBudget = 0);
// Prime the selected JPEG encoder in memory, including Qt plugin loading or
// jpegli's SIMD dispatch and tables. Discard the encoded bytes.
QString warmJpegEncoder();
} // namespace ix
