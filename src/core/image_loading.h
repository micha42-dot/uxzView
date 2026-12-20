// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "codec_registry.h"
#include <QFile>
#include <QImageReader>
#include <functional>
#include <atomic>
#include <optional>
namespace ix {
struct ImageLoadRequest {
    QString path;
    int page = 0;
    bool manageColor = true;
    bool sharpenDisplay = false;
    bool rawPreview = true;
};
struct PreparedImage {
    ImageDocument document;
    QImage display;
    QString error;
};
// One playback cursor per window, advanced by one worker at a time.
class GifPlayback {
  public:
    std::optional<PreparedImage> readFrame(const ImageDocument &current, const ImageLoadRequest &request,
                                           const std::atomic_bool &cancel);
  private:
    QFile file_;
    std::unique_ptr<QImageReader> reader_;
    QString revision_;
    qint64 offset_ = 0;
    int nextPage_ = 0;
};
// Presentation pixels never replace the document's original precision/profile.
// Throws on failed display conversion; the owning worker translates exceptions.
QImage displayImage(const QImage &image, bool manageColor, bool sharpen);
// Call on a worker with value inputs. Preview runs synchronously on that worker;
// GUI consumers must queue delivery and validate their generation/lifetime.
// No settings, widget access or document installation happens here.
PreparedImage loadImage(const CodecRegistry &registry, const ImageLoadRequest &request,
                        const std::function<void(QImage)> &preview = {});
// Nullopt means cancelled, distinct from an unreadable image. Native decoders
// remain non-interruptible; cancellation skips work at pipeline boundaries.
std::optional<PreparedImage> loadImage(const CodecRegistry &registry, const ImageLoadRequest &request,
                        const std::function<void(QImage)> &preview, const std::atomic_bool *cancel);
// Speculatively decode the file named on the command line while the window is
// still being built, using the same pipeline as the open that follows. That
// open then joins this decode through ImageLoadCache instead of repeating it.
// Never reports: a failed prewarm leaves the ordinary open to diagnose.
void prewarmImage(const QString &path, bool directJpegOnly = false);
// Join a running prewarm before the caches and the codec plugins are destroyed.
void finishPrewarm();
// Worker-only, best-effort neighbour loading. Refuses uncacheable/large targets
// before decoding and contains decoder/presentation exceptions at this boundary.
bool prefetchImage(const CodecRegistry &registry, const ImageLoadRequest &request,
                   const std::atomic_bool *cancel = nullptr) noexcept;
} // namespace ix
