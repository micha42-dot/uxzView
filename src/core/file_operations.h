// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QString>
#include <atomic>
#include <functional>
#include <memory>
class QIODevice;
namespace ix {
QString sha256File(const QString &path, const std::atomic_bool *cancel = nullptr);
QString writeAtomically(const QString &target, bool replace,
                        const std::function<QString(QIODevice &)> &write,
                        const std::function<QString()> &verify);
class FileOperations {
  public:
    // Construct/use/commit/destroy on the same worker. Serializes process-local
    // file operations until the ordered catalog relocations have been flushed.
    class CatalogBatch {
      public:
        CatalogBatch();
        ~CatalogBatch();
        QString commit();
      private:
        friend class FileOperations;
        struct State;
        std::unique_ptr<State> state_;
    };
    using TrashMover = std::function<QString(const QString &, QString *)>;
    // Optional worker-side preflight, useful for policy/failure injection.
    using BeforeChange = std::function<QString()>;
    explicit FileOperations(TrashMover trashMover = {}, BeforeChange beforeChange = {},
                            CatalogBatch *catalogBatch = nullptr);
    struct OperationResult {
        QString error;
        bool applied = false;
        QString sourceRevision = {}, targetRevision = {};
        QString warning = {}; // Secondary metadata failure after an applied operation.
    };
    OperationResult perform(const QString &kind, const QString &source, const QString &target = {},
                            const QString &expectedSource = {});
  private:
    TrashMover trashMover_;
    BeforeChange beforeChange_;
    CatalogBatch *catalogBatch_;
};
} // namespace ix
