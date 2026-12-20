// SPDX-License-Identifier: GPL-3.0-or-later
#include "dialog_layout.h"
#include "library_dialog.h"
#include "core/image_catalog.h"
#include "core/localization.h"
#include "core/preview_service.h"
#include "icons.h"
#include "worker_wait.h"
#include <QCache>
#include <QScopeGuard>
#include <QtConcurrent>
#include <QtWidgets>
#include <algorithm>
namespace ix {
namespace {
class ViewportObserver final : public QObject {
  public:
    ViewportObserver(QWidget *viewport, std::function<void()> changed)
        : QObject(viewport), changed_(std::move(changed)) {
        viewport->installEventFilter(this);
    }
    bool eventFilter(QObject *, QEvent *event) override {
        if (event->type() == QEvent::Resize || event->type() == QEvent::Show)
            changed_();
        return false;
    }

  private:
    std::function<void()> changed_;
};

class CatalogImages final : public QAbstractListModel {
  public:
    CatalogImages(const QStringList &paths, QStringList colors, QStringList labels, QIcon placeholder, QObject *parent)
        : QAbstractListModel(parent), paths_(paths), colors_(std::move(colors)), labels_(std::move(labels)),
          placeholder_(std::move(placeholder)) {
        for (int row = 0; row < paths_.size(); ++row) {
            const QFileInfo file(paths_.at(row));
            keys_.append(file.absoluteFilePath());
            names_.append(file.fileName());
            rows_.insert(paths_.at(row), row);
        }
    }
    int rowCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : int(paths_.size()); }
    QJsonObject record(int row) const { return snapshot_.value(keys_.at(row)).toObject(); }
    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid()) return {};
        const auto row = index.row();
        const auto &path = paths_.at(row);
        switch (role) {
        case Qt::UserRole: return path;
        case Qt::SizeHintRole: return QSize(160, 132);
        case Qt::TextAlignmentRole: return int(Qt::AlignHCenter);
        case Qt::DecorationRole: {
            const auto *icon = icons_.object(path);
            return icon && !icon->isNull() ? *icon : placeholder_;
        }
        case Qt::ToolTipRole: return path + QLatin1Char('\n') + record(row).value(QStringLiteral("metadataText")).toString();
        case Qt::DisplayRole: {
            const auto metadata = record(row);
            QStringList annotations;
            if (metadata.contains(QStringLiteral("previousRating"))) {
                const int oldStars = metadata.value(QStringLiteral("previousRating")).toInt();
                const int oldColor = colors_.indexOf(metadata.value(QStringLiteral("previousColor")).toString());
                annotations.append(IX_TEXT("Bewertung prüfen") + QStringLiteral(" (%1%2)")
                    .arg(oldStars).arg(oldColor > 0 ? QStringLiteral(" · ") + labels_.at(oldColor) : QString()));
            }
            const int stars = std::clamp(metadata.value(QStringLiteral("rating")).toInt(), 0, 5);
            if (stars) annotations.append(QString(stars, QChar(0x2605)));
            const auto color = colors_.indexOf(metadata.value(QStringLiteral("color")).toString());
            if (color > 0) annotations.append(labels_.at(color));
            return annotations.isEmpty() ? names_.at(row)
                : names_.at(row) + QLatin1Char('\n') + annotations.join(QStringLiteral(" · "));
        }
        default: return {};
        }
    }
    void setSnapshot(QJsonObject snapshot) {
        snapshot_ = std::move(snapshot);
        icons_.clear();
        if (rowCount()) emit dataChanged(index(0), index(rowCount() - 1));
    }
    void setThumbnail(const QString &path, const QImage &image) {
        const auto row = rows_.constFind(path);
        if (row == rows_.cend()) return;
        if (image.isNull()) {
            icons_.insert(path, new QIcon, 1);
        } else {
            icons_.insert(path, new QIcon(QPixmap::fromImage(image)), 4 * image.width() * image.height());
            emit dataChanged(index(row.value()), index(row.value()), {Qt::DecorationRole});
        }
    }
    bool hasPreview(const QString &path) const { return icons_.contains(path); }
  private:
    QStringList paths_, colors_, labels_, keys_, names_;
    QHash<QString, int> rows_;
    QCache<QString, QIcon> icons_{16 * 1024 * 1024};
    QIcon placeholder_;
    QJsonObject snapshot_;
};

class CatalogFilter final : public QSortFilterProxyModel {
  public:
    CatalogFilter(CatalogImages *images, QObject *parent) : QSortFilterProxyModel(parent), images_(images) {
        setDynamicSortFilter(false);
        setSourceModel(images);
    }
    void update(QStringList terms, int minimum, QString color) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        beginFilterChange();
#endif
        terms_ = std::move(terms);
        minimum_ = minimum;
        color_ = std::move(color);
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        endFilterChange(Direction::Rows);
#else
        invalidateRowsFilter();
#endif
    }
  protected:
    bool filterAcceptsRow(int row, const QModelIndex &) const override {
        return ImageCatalog::matches(images_->index(row).data(Qt::UserRole).toString(), images_->record(row),
                                     terms_, minimum_, color_);
    }
  private:
    CatalogImages *images_;
    QStringList terms_;
    int minimum_ = 0;
    QString color_;
};

} // namespace

void libraryDialog(QWidget *parent, const QStringList &requestedFiles, const std::function<void(QString)> &open) {
    const auto files = requestedFiles;
    QDialog dialog(parent);
    dialog.setObjectName(QStringLiteral("libraryDialog"));
    dialog.setWindowTitle(IX_TEXT("Bildverwaltung"));
    dialog.resize(1060, 700);
    auto *layout = dialogLayout(&dialog);
    auto *filters = new QHBoxLayout;
    auto *search = new QLineEdit;
    search->setObjectName(QStringLiteral("catalogSearch"));
    search->setPlaceholderText(IX_TEXT("Dateiname oder indexierte Metadaten suchen …"));
    filters->addWidget(search, 1);
    auto *minimum = new QSpinBox;
    minimum->setRange(0, 5);
    minimum->setPrefix(IX_TEXT("Mind. Sterne: "));
    filters->addWidget(minimum);
    auto *color = new QComboBox;
    const QStringList colors{QString(),
                             QStringLiteral("red"),
                             QStringLiteral("yellow"),
                             QStringLiteral("green"),
                             QStringLiteral("blue"),
                             QStringLiteral("purple")};
    const QStringList labels{IX_TEXT("Alle Farben"), IX_TEXT("Rot"),  IX_TEXT("Gelb"),
                             IX_TEXT("Grün"),        IX_TEXT("Blau"), IX_TEXT("Violett")};
    color->addItems(labels);
    filters->addWidget(color);
    layout->addLayout(filters);
    auto *list = new QListView;
    list->setObjectName(QStringLiteral("catalogImages"));
    list->setViewMode(QListView::IconMode);
    list->setResizeMode(QListView::Adjust);
    list->setMovement(QListView::Static);
    list->setLayoutMode(QListView::Batched);
    list->setIconSize({128, 96});
    list->setGridSize({170, 140});
    list->setSelectionMode(QAbstractItemView::ExtendedSelection);
    list->setUniformItemSizes(true);
    auto *images = new CatalogImages(files, colors, labels, uiIcon(QStringLiteral("image"), list->palette()), list);
    auto *filtered = new CatalogFilter(images, list);
    list->setModel(filtered);
    layout->addWidget(list, 1);
    auto *annotation = new QHBoxLayout;
    auto *rating = new QSpinBox;
    rating->setRange(0, 5);
    rating->setPrefix(IX_TEXT("Bewertung: "));
    annotation->addWidget(rating);
    auto *mark = new QComboBox;
    auto markLabels = labels;
    markLabels[0] = IX_TEXT("Keine Farbmarkierung");
    mark->addItems(markLabels);
    annotation->addWidget(mark);
    auto *save = new QPushButton(IX_TEXT("Auf Auswahl anwenden"));
    save->setObjectName(QStringLiteral("catalogApply"));
    rating->setObjectName(QStringLiteral("catalogRating"));
    annotation->addWidget(save);
    annotation->addStretch();
    layout->addLayout(annotation);
    auto *status = new QLabel;
    status->setObjectName(QStringLiteral("catalogStatus"));
    status->setTextFormat(Qt::PlainText);
    status->hide();
    status->setWordWrap(true);
    layout->addWidget(status);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    auto *index = buttons->addButton(IX_TEXT("Metadaten indexieren"), QDialogButtonBox::ActionRole);
    auto *exact = buttons->addButton(IX_TEXT("Identische Bilder"), QDialogButtonBox::ActionRole);
    auto *near = buttons->addButton(IX_TEXT("Ähnliche Bilder"), QDialogButtonBox::ActionRole);
    layout->addWidget(buttons);
    PreviewService previews;
    int generation = 0;
    QSet<QString> requested;
    ImageCatalog catalog;
    struct CatalogRead { QJsonObject records; QString error; };
    const auto readCatalog = [catalog, files] {
        CatalogRead result;
        result.records = catalog.currentRecords(files, &result.error);
        return result;
    };
    QFutureWatcher<CatalogRead> snapshotLoader;
    bool catalogReady = false, catalogBusy = false;
    dialog.setProperty("catalogReady", false);
    const auto enableCatalog = [&](bool enabled) {
        for (auto *button : {save, index, exact, near}) button->setEnabled(enabled);
        rating->setEnabled(enabled); mark->setEnabled(enabled);
    };
    enableCatalog(false);
    auto requestVisible = [&] {
        const auto viewport = list->viewport()->rect();
        if (viewport.isEmpty())
            return;
        int first = filtered->rowCount(), last = -1;
        // Corners often hit gaps between icon cells. Sample inside the viewport
        // and include adjoining rows for partially visible cells.
        const int dx = std::max(1, list->gridSize().width() / 2),
                  dy = std::max(1, list->gridSize().height() / 2);
        for (int y = 0; y < viewport.height() + dy; y += dy)
            for (int x = 0; x < viewport.width() + dx; x += dx) {
                const auto index =
                    list->indexAt({std::min(x, viewport.width() - 1), std::min(y, viewport.height() - 1)});
                if (index.isValid()) {
                    first = std::min(first, index.row());
                    last = std::max(last, index.row());
                }
            }
        if (last < 0)
            return;
        const int columns = viewport.width() / std::max(1, list->gridSize().width()) + 2;
        first = std::max(0, first - columns);
        last = std::min(filtered->rowCount() - 1, last + columns);
        for (int r = first; r <= last; ++r) {
            const auto item = filtered->index(r, 0);
            if (!list->visualRect(item).intersects(viewport))
                continue;
            auto path = item.data(Qt::UserRole).toString();
            if (!requested.contains(path) && !images->hasPreview(path)) {
                requested.insert(path);
                previews.request(path, {128, 96}, generation);
            }
        }
    };
    QTimer visible;
    visible.setSingleShot(true);
    visible.setInterval(50);
    QObject::connect(&visible, &QTimer::timeout, &dialog, requestVisible);
    auto *viewportObserver = new ViewportObserver(list->viewport(), [&] { visible.start(); });
    auto disconnectViewport = qScopeGuard([viewportObserver] { delete viewportObserver; });
    auto reload = [&] {
        previews.cancel();
        ++generation;
        requested.clear();
        const auto terms = search->text().simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
        filtered->update(terms, minimum->value(), colors.at(color->currentIndex()));
        visible.start();
    };
    const auto refreshSnapshot = [&](QJsonObject records) {
        images->setSnapshot(std::move(records));
        reload();
    };
    QObject::connect(&previews, &PreviewService::ready, &dialog,
                     [&](const QString &path, const QImage &image, int token) {
                         if (token == generation) {
                             requested.remove(path);
                             images->setThumbnail(path, image);
                         }
                     });
    QObject::connect(list->verticalScrollBar(), &QScrollBar::valueChanged, &dialog, [&] { visible.start(); });
    QTimer searchDelay;
    searchDelay.setSingleShot(true);
    searchDelay.setInterval(180);
    QObject::connect(&searchDelay, &QTimer::timeout, &dialog, reload);
    QObject::connect(search, &QLineEdit::textChanged, &dialog, [&] { searchDelay.start(); });
    QObject::connect(minimum, &QSpinBox::valueChanged, &dialog, [&] { reload(); });
    QObject::connect(color, &QComboBox::currentIndexChanged, &dialog, [&] { reload(); });
    QObject::connect(list, &QListView::doubleClicked, &dialog, [&](const QModelIndex &item) {
        auto path = item.data(Qt::UserRole).toString();
        dialog.accept();
        open(path);
    });
    QObject::connect(list->selectionModel(), &QItemSelectionModel::currentChanged, &dialog, [&](const QModelIndex &item) {
        if (!item.isValid()) return;
        const auto data = images->record(filtered->mapToSource(item).row());
        rating->setValue(data.value(QStringLiteral("rating")).toInt());
        mark->setCurrentIndex(
            std::max(0, int(colors.indexOf(data.value(QStringLiteral("color")).toString()))));
    });
    QObject::connect(save, &QPushButton::clicked, &dialog, [&] {
        if (!catalogReady || catalogBusy) return;
        catalogBusy = true;
        const auto release = qScopeGuard([&] { catalogBusy = false; });
        QStringList paths;
        for (const auto &item : list->selectionModel()->selectedIndexes())
            paths.append(item.data(Qt::UserRole).toString());
        if (paths.isEmpty()) return;
        auto result = runGuiWorker([catalog, readCatalog, paths, value = rating->value(),
                                          colorValue = colors[mark->currentIndex()]]() mutable {
            const auto error = catalog.setAnnotations(paths, value, colorValue);
            return error.isEmpty() ? readCatalog() : CatalogRead{{}, error};
        });
        if (!result.error.isEmpty())
            QMessageBox::warning(&dialog, IX_TEXT("Bildkatalog"), localized(result.error));
        else
            refreshSnapshot(std::move(result.records));
    });
    auto run = [&](int kind) {
        if (!catalogReady || catalogBusy) return;
        catalogBusy = true;
        const auto release = qScopeGuard([&] { catalogBusy = false; });
        std::atomic_bool cancel = false;
        bool cancelledByUser = false;
        bool acceptProgress = true; // Outlives the progress context and its queued calls.
        QProgressDialog progress(IX_TEXT("Bilder werden untersucht …"), IX_TEXT("Abbrechen"), 0, files.size(),
                                 &dialog);
        // Never become a native sheet: a sheet that is shown and hidden around a
        // fast job can leave the platform's modal state inconsistent, stranding
        // the result dialog that follows. An explicit application-modal top-level
        // window behaves identically on every backend.
        progress.setWindowFlags(progress.windowFlags() | Qt::Dialog);
        progress.setWindowModality(Qt::ApplicationModal);
        progress.setAutoClose(false);
        progress.setAutoReset(false);
        QObject::connect(&progress, &QProgressDialog::canceled, &progress, [&] {
            cancelledByUser = true;
            cancel = true;
        });
        QObject::connect(&dialog, &QDialog::finished, &progress, [&] {
            cancelledByUser = true;
            cancel = true;
            progress.cancel();
        });
        struct Result {
            QString error;
            DuplicateResult duplicates;
            QJsonObject records;
        };
        QFutureWatcher<Result> watcher;
        watcher.setFuture(QtConcurrent::run([&] {
            Result result;
            auto report = [&](int value, int) {
                QMetaObject::invokeMethod(
                    &progress, [&progress, &acceptProgress, value] {
                        if (acceptProgress) progress.setValue(value);
                    }, Qt::QueuedConnection);
            };
            if (kind == 0) {
                result.error = catalog.index(files, cancel, report);
                if (result.error.isEmpty()) result.records = catalog.currentRecords(files, &result.error);
            } else
                result.duplicates = ImageCatalog::duplicates(files, kind == 2, 6, cancel, report);
            return result;
        }));
        waitForGuiWorker(watcher, progress, true);
        acceptProgress = false;
        const bool completed = watcher.isFinished() && !cancelledByUser && !progress.wasCanceled();
        cancel.store(true);
        auto result = watcher.future().takeResult();
        if (!dialog.isVisible()) return;
        if (!result.error.isEmpty())
            QMessageBox::warning(&dialog, IX_TEXT("Bildkatalog"), result.error);
        if (kind == 0) {
            if (result.error.isEmpty()) refreshSnapshot(std::move(result.records));
            status->setText(completed && result.error.isEmpty() ? IX_TEXT("Metadatenindex aktualisiert.")
                                                               : QString());
            status->setVisible(!status->text().isEmpty());
            return;
        }
        QDialog matches(&dialog);
        matches.setObjectName(QStringLiteral("duplicateDialog"));
        matches.setWindowTitle(kind == 1 ? IX_TEXT("Identische Dateien (SHA-256)")
                                         : IX_TEXT("Ähnliche Bilder – Prüfkandidaten"));
        matches.resize(900, 500);
        auto *box = dialogLayout(&matches);
        auto *table = new QTableWidget(result.duplicates.pairs.size(), 3);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setHorizontalHeaderLabels({IX_TEXT("Bild A"), IX_TEXT("Bild B"), IX_TEXT("Abstand")});
        int row = 0;
        for (const auto &pair : result.duplicates.pairs) {
            table->setItem(row, 0, new QTableWidgetItem(pair.first));
            table->setItem(row, 1, new QTableWidgetItem(pair.second));
            table->setItem(row++, 2, new QTableWidgetItem(QString::number(pair.distance)));
        }
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        box->addWidget(table);
        box->addWidget(new QLabel(
            IX_TEXT("%1 Paare; %2 nicht lesbar.%3")
                .arg(row)
                .arg(result.duplicates.errors.size())
                .arg(result.duplicates.truncated ? IX_TEXT(" Auf 10.000 Paare begrenzt.") : QString())));
        auto openImage = [&](int r, int c) {
            if (r >= 0 && c >= 0 && c < 2) {
                const auto path = table->item(r, c)->text();
                matches.accept();
                dialog.accept();
                open(path);
            }
        };
        QObject::connect(table, &QTableWidget::cellDoubleClicked, &matches, openImage);
        auto *close = new QDialogButtonBox(QDialogButtonBox::Close);
        auto *openButton = close->addButton(IX_TEXT("Öffnen"), QDialogButtonBox::ActionRole);
        openButton->setObjectName(QStringLiteral("openDuplicateImage"));
        openButton->setEnabled(false);
        QObject::connect(table, &QTableWidget::currentCellChanged, &matches,
                         [openButton](int row, int column) {
            openButton->setEnabled(row >= 0 && column >= 0 && column < 2);
        });
        QObject::connect(openButton, &QPushButton::clicked, &matches,
                         [&] { openImage(table->currentRow(), table->currentColumn()); });
        box->addWidget(close);
        QObject::connect(close, &QDialogButtonBox::rejected, &matches, &QDialog::reject);
        // open() forces WindowModal and, on macOS, converts the dialog into a
        // sheet. show() preserves ApplicationModal. Remember completion before
        // showing: a native show handler may close it before the loop starts.
        matches.setWindowModality(Qt::ApplicationModal);
        bool matchesFinished = false;
        QEventLoop matchesLoop;
        QObject::connect(&matches, &QDialog::finished, &matchesLoop, [&] {
            matchesFinished = true;
            matchesLoop.quit();
        });
        matches.show();
        if (!matchesFinished && matches.isVisible())
            matchesLoop.exec();
    };
    QObject::connect(index, &QPushButton::clicked, &dialog, [&] { run(0); });
    QObject::connect(exact, &QPushButton::clicked, &dialog, [&] { run(1); });
    QObject::connect(near, &QPushButton::clicked, &dialog, [&] { run(2); });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(&snapshotLoader, &QFutureWatcherBase::finished, &dialog, [&] {
        auto result = snapshotLoader.future().takeResult();
        refreshSnapshot(std::move(result.records));
        status->setText(localized(result.error));
        status->setVisible(!result.error.isEmpty());
        catalogReady = true;
        enableCatalog(true);
        dialog.setProperty("catalogReady", true);
        dialog.unsetCursor();
    });
    dialog.setCursor(Qt::BusyCursor);
    snapshotLoader.setFuture(QtConcurrent::run(readCatalog));
    dialog.exec();
    QObject::disconnect(&snapshotLoader, nullptr, &dialog, nullptr);
    visible.stop();
    previews.cancel();
}
} // namespace ix
