// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "image_storage.h"
namespace ix {
// PNG plugins also expose structured metadata as ordinary image text.
struct ImagePropertyFilter {
    bool keepExif = true, keepIptc = true, keepXmp = true, keepIcc = true;
    bool accepts(const QString &key) const;
    QImage apply(const QImage &pixels) const;
};
// Shared by encoding, loss confirmation and the GUI's post-save source state.
inline bool exportNeedsStreaming(const QImage &image) {
    return imageIsFileBacked(image) || image.sizeInBytes() > imageMemoryLimit() / 4;
}
} // namespace ix
