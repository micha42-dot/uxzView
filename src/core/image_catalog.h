// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QImage>
#include <QJsonObject>
#include <QPair>
#include <QStringList>
#include <atomic>
#include <functional>
namespace ix {
struct DuplicatePair {
    QString first, second;
    int distance = 0;
    bool identical = false;
};
struct DuplicateResult {
    QList<DuplicatePair> pairs;
    QStringList errors;
    bool truncated = false;
};
class ImageCatalog {
  public:
    explicit ImageCatalog(QString file = {});
    QString path() const {
        return file_;
    }
    QJsonObject records(QString *error = nullptr) const;
    QJsonObject currentRecords(const QStringList &paths, QString *error = nullptr) const;
    QString rebindAfterSave(const QString &path, const QString &before, const QString &after);
    QJsonObject record(const QString &path) const;
    QString setAnnotation(const QString &path, int rating, const QString &color);
    QString setAnnotations(const QStringList &paths, int rating, const QString &color);
    QString relocate(const QString &from, const QString &to);
    QString relocate(const QList<QPair<QString, QString>> &moves);
    QStringList search(const QStringList &files, const QString &text, int minimumRating = 0,
                       const QString &color = {}) const;
    static bool matches(const QString &path, const QJsonObject &record, const QStringList &terms,
                        int minimumRating, const QString &color);
    QString index(const QStringList &files, const std::atomic_bool &cancel,
                  const std::function<void(int, int)> &progress = {});
    static DuplicateResult duplicates(const QStringList &files, bool perceptual, int threshold,
                                      const std::atomic_bool &cancel,
                                      const std::function<void(int, int)> &progress = {});
    static quint64 differenceHash(const QImage &image);

  private:
    QString file_;
    QJsonObject read(QString *error = nullptr) const;
    QString write(const QJsonObject &object) const;
};
} // namespace ix
