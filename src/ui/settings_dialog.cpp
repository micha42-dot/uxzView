// SPDX-License-Identifier: GPL-3.0-or-later
#include "settings_dialog.h"
#include "option_controls.h"
#include "dialog_layout.h"
#include "crop_ratio_editor.h"
#include "core/localization.h"
#include "core/app_storage.h"
#include "core/preview_service.h"
#include "core/codec_registry.h"
#include "core/save_formats.h"
#include "worker_wait.h"
#include "image_view.h"
#include "main_window.h"
#include "fullscreen_info.h"
#include "file_navigation.h"
#include "folder_traversal.h"
#include <QtWidgets>
#include <QtConcurrent>
namespace ix {
SettingsDialog::SettingsDialog(QWidget *parent, QString storageHome) : QDialog(parent) {
    storageHome_ = storageHome.isEmpty() ? AppStorage::applicationHome() : storageHome;
    setObjectName(QStringLiteral("settingsDialog"));
    setWindowTitle(IX_TEXT("Einstellungen"));
    auto readableFont = font();
    if (readableFont.pointSizeF() > 0 && readableFont.pointSizeF() < 10) {
        readableFont.setPointSizeF(10);
        setFont(readableFont);
    }
    setStyleSheet(QStringLiteral(
        "QCheckBox::indicator { width: 18px; height: 18px; }"
        "QSpinBox::up-button, QSpinBox::down-button, "
        "QDoubleSpinBox::up-button, QDoubleSpinBox::down-button { width: 22px; }"
        "QComboBox::drop-down { width: 24px; }"
        "QComboBox::down-arrow { width: 8px; height: 5px; }"));
    const auto available = screen()->availableGeometry().size();
    resize(QSize(760, 460).boundedTo(available - QSize(32, 48)));
    QSettings settings;
    auto *layout = dialogLayout(this);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(10);
    auto *search = new QLineEdit;
    search->setObjectName(QStringLiteral("settingsSearch"));
    search->setPlaceholderText(IX_TEXT("Einstellungen durchsuchen") + QStringLiteral("  (") +
        QKeySequence(QKeySequence::Find).toString(QKeySequence::NativeText) + QLatin1Char(')'));
    search->setAccessibleName(IX_TEXT("Einstellungen durchsuchen"));
    search->setClearButtonEnabled(true);
    layout->addWidget(search);
    auto *body = new QHBoxLayout;
    body->setSpacing(12);
    categories_ = new QListWidget;
    categories_->setObjectName(QStringLiteral("settingsCategories"));
    categories_->setAccessibleName(IX_TEXT("Einstellungsbereiche"));
    categories_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    categories_->setFrameShape(QFrame::NoFrame);
    categories_->setSpacing(1);
    categories_->setStyleSheet(QStringLiteral(
        "QListWidget { background: palette(alternate-base); border: 0; border-radius: 6px; padding: 4px; }"
        "QListWidget::item { border-radius: 4px; padding-left: 8px; padding-right: 8px; }"
        "QListWidget::item:selected { background: palette(highlight); color: palette(highlighted-text); }"));
    pages_ = new QStackedWidget;
    pages_->setObjectName(QStringLiteral("settingsPages"));
    body->addWidget(categories_);
    body->addWidget(pages_, 1);
    auto *results = new QListWidget;
    results->setObjectName(QStringLiteral("settingsMatches"));
    results->setAccessibleName(IX_TEXT("Suchergebnisse"));
    results->setWordWrap(true);
    results->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    results->hide();
    body->addWidget(results, 1);
    layout->addLayout(body, 1);
    connect(categories_, &QListWidget::currentRowChanged, pages_, &QStackedWidget::setCurrentIndex);
    int categoryRowTotal = 0;
    int categoryLabelWidth = 0;
    auto page = [this, &categoryRowTotal, &categoryLabelWidth](const QString &id, const QString &label) {
        auto *widget = new QWidget;
        auto *outer = new QVBoxLayout(widget);
        outer->setContentsMargins(0, 0, 0, 0);
        outer->setSpacing(spacing::section);
        auto *form = dialogFormLayout();
        form->setVerticalSpacing(4);
        form->setHorizontalSpacing(12);
        form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        outer->addLayout(form);
        outer->addStretch();
        auto *scroll = new QScrollArea;
        scroll->setObjectName(id);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        scroll->setWidget(widget);
        pages_->addWidget(scroll);
        const int rowHeight = optionControlHeight(categories_->fontMetrics());
        // The item width has to be tracked here: the sidebar is sized from it
        // below, and a Japanese label is wide enough that a two-pixel shortfall
        // clipped it (horizontal scrollbars are switched off for the list).
        const int labelWidth = categories_->fontMetrics().horizontalAdvance(label) + 16;
        categoryLabelWidth = std::max(categoryLabelWidth, labelWidth);
        auto *item = new QListWidgetItem(label);
        item->setSizeHint({labelWidth, rowHeight});
        categories_->addItem(item);
        // Track the exact list content height: the dialog must be tall enough
        // to show every category without scrolling. Guessing a fixed dialog
        // height silently broke as soon as the list grew (the 12th entry fell
        // outside the viewport on macOS, whose item metrics are taller).
        categoryRowTotal += rowHeight + 2 * categories_->spacing();
        return form;
    };
    auto check = [&](QFormLayout *form, const QString &key, const QString &label, bool fallback) {
        auto *box = new OptionCheckBox(label);
        box->setAccessibleName(label);
        box->setObjectName(key);
        box->setChecked(settings.value(key, fallback).toBool());
        checks_.insert(key, box);
        form->addRow(box);
        return box;
    };
    auto number = [&](QFormLayout *form, const QString &key, const QString &label, int fallback, int minimum,
                      int maximum) {
        auto *box = new QSpinBox;
        box->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        box->setObjectName(key);
        box->setRange(minimum, maximum);
        box->setValue(settings.value(key, fallback).toInt());
        integers_.insert(key, box);
        form->addRow(label, box);
        return box;
    };
    auto dependentField = [](QCheckBox *toggle, QFormLayout *form, QWidget *field) {
        auto *label = form->labelForField(field);
        auto update = [field, label](bool enabled) {
            field->setEnabled(enabled);
            if (label) label->setEnabled(enabled);
        };
        update(toggle->isChecked());
        QObject::connect(toggle, &QCheckBox::toggled, field, update);
    };
    auto *display = page(QStringLiteral("section/display"), IX_TEXT("Anzeige"));
    fit_ = new QComboBox;
    fit_->setObjectName(QStringLiteral("view/fit"));
    const QStringList fitLabels{IX_TEXT("Originalgröße (100 %)"),        IX_TEXT("An Fenster anpassen"),
                                IX_TEXT("Nur große Bilder verkleinern"), IX_TEXT("An Fensterbreite anpassen"),
                                IX_TEXT("An Fensterhöhe anpassen"),      IX_TEXT("Kurze Seite anpassen")};
    for (int i = 0; i < fitLabels.size(); ++i)
        fit_->addItem(fitLabels[i], i);
    fit_->setCurrentIndex(
        std::clamp(settings.value(QStringLiteral("view/fit"), int(ImageView::Fit::LargeOnly)).toInt(), 0, 5));
    display->addRow(IX_TEXT("Bildanpassung beim Öffnen:"), fit_);
    check(display, QStringLiteral("view/center"), IX_TEXT("Bilder in der Bildfläche zentrieren"), true);
    check(display, QStringLiteral("view/smooth"), IX_TEXT("Vergrößerte und verkleinerte Anzeige glätten"),
          true);
    check(display, QStringLiteral("color/manage"),
          IX_TEXT("Eingebettete ICC-Profile für die Anzeige nach sRGB umrechnen"), true);
    check(display, QStringLiteral("view/sharpenDisplay"), IX_TEXT("Anzeige nachschärfen"), false);
    background_ = settings.value(QStringLiteral("view/background"), QColor(Qt::black)).value<QColor>();
    auto *background = new QPushButton;
    background->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    background->setObjectName(QStringLiteral("view/background"));
    auto updateColor = [this, background] {
        background->setText(IX_TEXT("Hintergrundfarbe: %1 …").arg(background_.name().toUpper()));
    };
    updateColor();
    display->addRow(background);
    connect(background, &QPushButton::clicked, this, [this, updateColor] {
        auto selected = QColorDialog::getColor(background_, this, IX_TEXT("Hintergrund der Bildfläche"));
        if (selected.isValid()) {
            background_ = selected;
            updateColor();
        }
    });
    auto *surface = page(QStringLiteral("section/surface"), IX_TEXT("Oberfläche"));
    theme_ = new QComboBox;
    theme_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    theme_->setObjectName(QStringLiteral("ui/theme"));
    theme_->addItem(IX_TEXT("Systemdesign"), QStringLiteral("system"));
    theme_->addItem(IX_TEXT("Hell"), QStringLiteral("light"));
    theme_->addItem(IX_TEXT("Dunkel"), QStringLiteral("dark"));
    theme_->setCurrentIndex(std::max(0, theme_->findData(
        settings.value(QStringLiteral("ui/theme"), QStringLiteral("system")))));
    surface->addRow(IX_TEXT("Farbschema:"), theme_);
    language_ = new QComboBox;
    language_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    language_->setObjectName(QStringLiteral("ui/language"));
    for (const auto &entry :
         QList<QPair<QString, QString>>{{QStringLiteral("Deutsch"), QStringLiteral("de")},
                                        {QStringLiteral("English"), QStringLiteral("en")},
                                        {QStringLiteral("한국어"), QStringLiteral("ko")},
                                        {QStringLiteral("日本語"), QStringLiteral("ja")},
                                        {QStringLiteral("Français"), QStringLiteral("fr")}})
        language_->addItem(entry.first, entry.second);
    language_->setCurrentIndex(std::max(0, language_->findData(uiLanguage())));
    surface->addRow(IX_TEXT("Sprache:"), language_);
    check(surface, QStringLiteral("window/toolbar"), IX_TEXT("Symbolleiste anzeigen"), true);
    check(surface, QStringLiteral("window/statusbar"), IX_TEXT("Statusleiste anzeigen"), true);
    check(surface, QStringLiteral("window/menubar"), IX_TEXT("Menüleiste anzeigen"), true);
    check(surface, QStringLiteral("view/actionSearch"),
          IX_TEXT("Befehlssuche anzeigen"), false);
    iconSize_ = new QComboBox;
    iconSize_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    iconSize_->setObjectName(QStringLiteral("toolbar/iconSize"));
    for (int size : {20, 24, 28, 32})
        iconSize_->addItem(QStringLiteral("%1 px").arg(size), size);
    iconSize_->setCurrentIndex(
        std::max(0, iconSize_->findData(settings.value(QStringLiteral("toolbar/iconSize"), 24).toInt())));
    surface->addRow(IX_TEXT("Symbolgröße:"), iconSize_);
    check(surface, QStringLiteral("toolbar/labels"), IX_TEXT("Beschriftungen unter den Symbolen anzeigen"),
          false);
    check(surface, QStringLiteral("window/rememberGeometry"), IX_TEXT("Fenstergröße und Position merken"),
          true);
    // Dedicated page keeps the display controls roomy without a nested frame.
    auto *previews = page(QStringLiteral("section/previews"), IX_TEXT("Vorschauen"));
    previews->parentWidget()->setObjectName(QStringLiteral("previewSettingsPage"));
    auto *enabled = check(previews, QStringLiteral("view/previewStrip"),
                          IX_TEXT("Nachbarbilder unter dem aktuellen Bild anzeigen"), false);
    auto *previous =
        number(previews, QStringLiteral("preview/previous"), IX_TEXT("Vorherige Bilder:"), 2, 1, 5);
    auto *next = number(previews, QStringLiteral("preview/next"), IX_TEXT("Kommende Bilder:"), 2, 1, 5);
    dependentField(enabled, previews, previous);
    dependentField(enabled, previews, next);
    previewBackground_ = new QComboBox;
    previewBackground_->setObjectName(QStringLiteral("preview/background"));
    previewBackground_->addItem(IX_TEXT("Wie Oberfläche"), QStringLiteral("theme"));
    previewBackground_->addItem(IX_TEXT("Wie Bildhintergrund"), QStringLiteral("image"));
    previewBackground_->addItem(IX_TEXT("Transparent"), QStringLiteral("transparent"));
    previewBackground_->setCurrentIndex(std::max(0, previewBackground_->findData(
        settings.value(QStringLiteral("preview/background"), QStringLiteral("theme")))));
    previews->addRow(IX_TEXT("Hintergrund der Vorschaubilder:"), previewBackground_);
    dependentField(enabled, previews, previewBackground_);
    auto *navigation = page(QStringLiteral("section/navigation"), IX_TEXT("Navigation"));
    sort_ = new QComboBox;
    sort_->setObjectName(QStringLiteral("navigation/sort"));
    sort_->addItems({IX_TEXT("Name (natürlich: 2 vor 10)"), IX_TEXT("Name (alphabetisch)"),
                     IX_TEXT("Änderungsdatum"), IX_TEXT("Dateigröße")});
    sort_->setCurrentIndex(std::clamp(settings.value(QStringLiteral("navigation/sort"), 0).toInt(), 0, 3));
    navigation->addRow(IX_TEXT("Dateien sortieren nach:"), sort_);
    unreadableFiles_ = new QComboBox;
    unreadableFiles_->setObjectName(QStringLiteral("navigation/unreadableFiles"));
    unreadableFiles_->addItem(IX_TEXT("Überspringen"), int(UnreadableFiles::Skip));
    unreadableFiles_->addItem(IX_TEXT("Meldung mit Dateiname"), int(UnreadableFiles::Message));
    unreadableFiles_->addItem(IX_TEXT("Schwarze Anzeige"), int(UnreadableFiles::Black));
    unreadableFiles_->setCurrentIndex(int(unreadableFilesMode(
        settings.value(QStringLiteral("navigation/unreadableFiles"), 0).toInt())));
    navigation->addRow(IX_TEXT("Unlesbare Dateien:"), unreadableFiles_);
    afterDelete_ = new QComboBox;
    afterDelete_->setObjectName(QStringLiteral("navigation/afterDelete"));
    afterDelete_->addItem(IX_TEXT("Schwarze Anzeige"), int(AfterDelete::StayEmpty));
    afterDelete_->addItem(IX_TEXT("Nächstes Bild öffnen"), int(AfterDelete::OpenNext));
    // The items are intentionally not in enum order, so look the row up by its
    // stored value instead of mistaking the value for the row index.
    afterDelete_->setCurrentIndex(qMax(0, afterDelete_->findData(int(afterDeleteMode(
        settings.value(QStringLiteral("navigation/afterDelete"), int(AfterDelete::StayEmpty)).toInt())))));
    navigation->addRow(IX_TEXT("Nach dem Löschen:"), afterDelete_);
    check(navigation, QStringLiteral("navigation/reverse"), IX_TEXT("Absteigend sortieren"), false);
    check(navigation, QStringLiteral("navigation/wrap"),
          IX_TEXT("Nach dem letzten Bild wieder beim ersten beginnen"), true);
    check(navigation, QStringLiteral("navigation/askToSave"),
          IX_TEXT("Beim Bildwechsel und Schließen nach ungespeicherten Änderungen fragen"), false);
    check(navigation, QStringLiteral("view/lockZoom"), IX_TEXT("Zoomfaktor beim Bildwechsel beibehalten"),
          false);
    check(navigation, QStringLiteral("view/lockScroll"),
          IX_TEXT("Scrollposition beim Bildwechsel beibehalten"), false);
    auto *controls = page(QStringLiteral("section/controls"), IX_TEXT("Steuerung"));
    controls->parentWidget()->setObjectName(QStringLiteral("controlsSettingsPage"));
    auto *mouseLabel = new QLabel(IX_TEXT("Maus"));
    mouseLabel->setObjectName(QStringLiteral("controlsMouseLabel"));
    QFont mouseFont = mouseLabel->font();
    mouseFont.setBold(true);
    mouseLabel->setFont(mouseFont);
    controls->addRow(mouseLabel);
    doubleClick_ = new QComboBox;
    doubleClick_->setObjectName(QStringLiteral("controls/doubleClick"));
    doubleClick_->addItem(IX_TEXT("Vollbild umschalten"), int(DoubleClickAction::Fullscreen));
    doubleClick_->addItem(IX_TEXT("Vergrößern/Verkleinern"), int(DoubleClickAction::Zoom));
    doubleClick_->setCurrentIndex(
        qMax(0, doubleClick_->findData(int(doubleClickMode(
                     settings.value(QStringLiteral("controls/doubleClick"),
                                    int(DoubleClickAction::Fullscreen))
                         .toInt())))));
    controls->addRow(IX_TEXT("Doppelklick-Aktion:"), doubleClick_);
    auto *keyboardLabel = new QLabel(IX_TEXT("Tastatur"));
    keyboardLabel->setObjectName(QStringLiteral("controlsKeyboardLabel"));
    QFont keyboardFont = keyboardLabel->font();
    keyboardFont.setBold(true);
    keyboardLabel->setFont(keyboardFont);
    controls->addRow(keyboardLabel);
    arrowKeys_ = new QComboBox;
    arrowKeys_->setObjectName(QStringLiteral("controls/arrowKeys"));
    arrowKeys_->addItem(IX_TEXT("Links/Rechts"), int(ArrowNavigation::LeftRight));
    arrowKeys_->addItem(IX_TEXT("Hoch/Runter"), int(ArrowNavigation::UpDown));
    arrowKeys_->addItem(IX_TEXT("Links/Rechts und Hoch/Runter"), int(ArrowNavigation::Both));
    arrowKeys_->setCurrentIndex(qMax(0, arrowKeys_->findData(int(arrowNavigationMode(
                                          settings.value(QStringLiteral("controls/arrowKeys"),
                                                         int(ArrowNavigation::LeftRight))
                                              .toInt())))));
    controls->addRow(IX_TEXT("Bildnavigation mit Pfeiltasten:"), arrowKeys_);
    auto *fullscreen = page(QStringLiteral("section/fullscreen"), IX_TEXT("Vollbild"));
    fullscreen->parentWidget()->setObjectName(QStringLiteral("fullscreenSettingsPage"));
    connect(pages_, &QStackedWidget::currentChanged, this, [this, fullscreen, index = pages_->count() - 1](int row) {
        if (row == index && !fullscreenInfo_) buildFullscreenPage(fullscreen);
    });
    auto *slideshow = page(QStringLiteral("section/slideshow"), IX_TEXT("Diashow"));
    seconds_ = new QDoubleSpinBox;
    seconds_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    seconds_->setObjectName(QStringLiteral("slideshow/seconds"));
    seconds_->setRange(.1, 3600);
    seconds_->setDecimals(1);
    seconds_->setSuffix(QStringLiteral(" s"));
    seconds_->setValue(settings.value(QStringLiteral("slideshow/seconds"), 5).toDouble());
    slideshow->addRow(IX_TEXT("Anzeigedauer je Bild:"), seconds_);
    check(slideshow, QStringLiteral("slideshow/fullscreen"), IX_TEXT("Diashow im Vollbild starten"), true);
    check(slideshow, QStringLiteral("slideshow/repeat"), IX_TEXT("Nach dem letzten Bild wiederholen"), true);
    check(slideshow, QStringLiteral("slideshow/random"), IX_TEXT("Zufällige Reihenfolge"), false);
    auto *capture = page(QStringLiteral("section/capture"), IX_TEXT("Screenshots"));
    captureShortcut_ = new QKeySequenceEdit(QKeySequence::fromString(
        settings.value(QStringLiteral("capture/shortcut"), QStringLiteral("Ctrl+Shift+F12")).toString(),
        QKeySequence::PortableText));
    captureShortcut_->setObjectName(QStringLiteral("capture/shortcut"));
    captureShortcut_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    captureShortcut_->setMaximumWidth(220);
    captureShortcut_->setMaximumSequenceLength(1);
    capture->addRow(IX_TEXT("Tastenkombination:"), captureShortcut_);
#ifdef Q_OS_WIN
    check(capture, QStringLiteral("capture/globalShortcut"),
          IX_TEXT("Tastenkürzel auch bei anderen aktiven Anwendungen verwenden"), false);
#endif
    number(capture, QStringLiteral("capture/delayMs"), IX_TEXT("Verzögerung vor Aufnahme (ms):"), 350, 0,
           10000);
    check(capture, QStringLiteral("capture/currentScreen"),
          IX_TEXT("Bildschirm unter dem Mauszeiger aufnehmen"), true);
    auto *performance = page(QStringLiteral("section/performance"), IX_TEXT("Leistung"));
    const int performanceIndex = pages_->count() - 1;
    auto *memory = number(performance, QStringLiteral("performance/memoryLimitMiB"),
                          IX_TEXT("Bildpuffer-Budget (Neustart):"), 0, 0, 1048576);
    memory->setSuffix(QStringLiteral(" MiB"));
    memory->setSpecialValueText(IX_TEXT("Automatisch (%1 MiB)")
        .arg(calculateImageMemoryLimit(physicalMemoryBytes()) / MiB));
    auto *swapEnabled = check(performance, QStringLiteral("performance/swapEnabled"), IX_TEXT("Große Bildpuffer auf Datenträger auslagern"), true);
    auto *swap = number(performance, QStringLiteral("performance/swapLimitMiB"), IX_TEXT("Auslagerungsbudget:"), 65536, 0, 1048576);
    swap->setSuffix(QStringLiteral(" MiB"));
    dependentField(swapEnabled, performance, swap);
    auto *imageCache = number(performance, QStringLiteral("performance/imageCacheMiB"),
                              IX_TEXT("Cache für geladene Bilder:"), 192, 0, 512);
    imageCache->setSuffix(QStringLiteral(" MiB"));
    imageCache->setSpecialValueText(IX_TEXT("Aus"));
    auto *previewCache = number(performance, QStringLiteral("performance/previewCacheMiB"),
                                IX_TEXT("Cache für Miniaturen:"), 16, 0, 64);
    previewCache->setSuffix(QStringLiteral(" MiB"));
    previewCache->setSpecialValueText(IX_TEXT("Aus"));
    check(performance, QStringLiteral("performance/rawPreview"),
          IX_TEXT("Eingebettete RAW-Vorschauen verwenden (auch für Miniaturen)"), true);
    auto *parallel = number(performance, QStringLiteral("batch/parallelism"),
           IX_TEXT("Parallele Dateien beim Start einer neuen Batchkette:"), 2, 1, 4);
    auto *clear = new QPushButton(IX_TEXT("Bild- und Miniaturcaches jetzt leeren"));
    clear->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    clear->setObjectName(QStringLiteral("clearImageCaches"));
    performance->addRow(clear);
    auto *cleared = new QLabel;
    cleared->setWordWrap(true);
    cleared->hide();
    performance->addRow(cleared);
    // Build the monitor only on first visit. Its live budget reflects the
    // running cache, even while the user is editing the next configuration.
    auto *monitor = new QTimer(this);
    monitor->setInterval(1000);
    connect(pages_, &QStackedWidget::currentChanged, this, [=, this, update = std::function<void()>{}](int row) mutable {
        if (row != performanceIndex) {
            monitor->stop();
            return;
        }
        if (!update) {
            auto *usage = new QProgressBar;
            usage->setObjectName(QStringLiteral("cacheUsage"));
            usage->setRange(0, 100);
            usage->setTextVisible(false);
            auto *summary = new QLabel;
            summary->setWordWrap(true);
            summary->setObjectName(QStringLiteral("cacheSummary"));
            performance->insertRow(0, summary);
            performance->insertRow(1, usage);
            update = [usage, summary] {
                const auto u = ImageLoadCache::usage();
                const auto size = [](qint64 bytes) { return QLocale().formattedDataSize(bytes, 1); };
                usage->setValue(u.budget ? int(100 * u.total() / u.budget) : 0);
                const auto text = IX_TEXT("Cache: %1 von %2 · Miniaturen: %3")
                    .arg(size(u.total()), size(u.budget), size(u.previews));
                summary->setText(text);
                usage->setAccessibleName(text);
            };
            connect(monitor, &QTimer::timeout, this, update);
            connect(clear, &QPushButton::clicked, this, update);
            auto *profile = new QComboBox;
            profile->setObjectName(QStringLiteral("performanceProfile"));
            profile->setPlaceholderText(IX_TEXT("Individuell"));
            profile->addItems({IX_TEXT("Speichersparend"), IX_TEXT("Ausgewogen"), IX_TEXT("Hoher Durchsatz")});
            performance->insertRow(2, IX_TEXT("Leistungsprofil:"), profile);
            struct Preset { int images, previews, files; };
            const QList<Preset> presets{{64, 8, 1}, {192, 16, 2}, {384, 32, 4}};
            auto sync = [=] {
                for (int i = 0; i < presets.size(); ++i) {
                    const auto p = presets.at(i);
                    if (imageCache->value() == p.images && previewCache->value() == p.previews &&
                        parallel->value() == p.files) {
                        profile->setCurrentIndex(i);
                        return;
                    }
                }
                profile->setCurrentIndex(-1);
            };
            for (auto *spin : {imageCache, previewCache, parallel})
                connect(spin, &QSpinBox::valueChanged, profile, sync);
            connect(profile, &QComboBox::activated, this, [=](int index) {
                const auto p = presets.at(index);
                imageCache->setValue(p.images);
                previewCache->setValue(p.previews);
                parallel->setValue(p.files);
            });
            sync();
            profile->setItemDelegate(new OptionItemDelegate(profile));
            profile->setMinimumHeight(optionControlHeight(fontMetrics()));
            profile->setMinimumWidth(160);
            profile->setMaximumWidth(340);
            profile->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
            profile->installEventFilter(this);
        }
        monitor->start();
        update();
    });
    connect(clear, &QPushButton::clicked, this, [cleared] {
        ImageLoadCache::clear();
        cleared->setText(IX_TEXT("Caches geleert."));
        cleared->show();
    });
    auto *crop = page(QStringLiteral("section/crop"), IX_TEXT("Freistellen"));
    crop->parentWidget()->setObjectName(QStringLiteral("cropSettingsPage"));
    connect(pages_, &QStackedWidget::currentChanged, this, [this, crop, index = pages_->count() - 1](int row) {
        if (row != index || cropRatios_) return;
        cropRatios_ = new CropRatioEditor(QSettings().value(QStringLiteral("crop/customRatios")).toStringList());
        crop->addRow(IX_TEXT("Eigene Seitenverhältnisse:"), cropRatios_);
        configureControls(crop->parentWidget());
        rememberNewControls();
    });
    auto *storage = page(QStringLiteral("section/storage"), IX_TEXT("Speichern"));
    storage->parentWidget()->setObjectName(QStringLiteral("saveSettingsPage"));
    savePreference_ = new QComboBox;
    savePreference_->setObjectName(QStringLiteral("save/preferOriginal"));
    savePreference_->addItem(IX_TEXT("Ursprüngliches Dateiformat bevorzugen"), true);
    savePreference_->addItem(IX_TEXT("Festgelegtes Dateiformat bevorzugen"), false);
    savePreference_->setCurrentIndex(settings.value(QStringLiteral("save/preferOriginal"), true).toBool() ? 0 : 1);
    storage->addRow(IX_TEXT("Standardformat:"), savePreference_);
    saveFormat_ = new QComboBox;
    saveFormat_->setObjectName(QStringLiteral("save/format"));
    const auto loadSaveFormats = [this] {
        if (saveFormatsLoaded_) return;
        saveFormatsLoaded_ = true;
        const auto storedFormat = canonicalSaveFormat(QSettings().value(QStringLiteral("save/format"), QStringLiteral("png")).toByteArray());
        for (const auto &format : writableSaveFormats())
            saveFormat_->addItem(format.label, QString::fromLatin1(format.id));
        saveFormat_->setCurrentIndex(saveFormat_->findData(QString::fromLatin1(storedFormat)));
        rememberNewControls();
    };
    const int savePageIndex = pages_->count() - 1;
    connect(categories_, &QListWidget::currentRowChanged, this, [loadSaveFormats, savePageIndex](int index) {
        if (index == savePageIndex) loadSaveFormats();
    });
    saveFormat_->setPlaceholderText(IX_TEXT("Format nicht verfügbar"));
    storage->addRow(IX_TEXT("Format:"), saveFormat_);
    // Companion on/off: disabled means Save/Save-As applies the stored
    // options silently (standard compression factor).
    check(storage, QStringLiteral("save/companion"),
          IX_TEXT("Kompressionsoptionen beim Speichern anzeigen"), true);
    auto updateSaveFormat = [this, storage] {
        const bool enabled = !savePreference_->currentData().toBool();
        saveFormat_->setEnabled(enabled);
        storage->labelForField(saveFormat_)->setEnabled(enabled);
    };
    connect(savePreference_, &QComboBox::currentIndexChanged, this, [loadSaveFormats, updateSaveFormat] {
        loadSaveFormats(); updateSaveFormat();
    });
    updateSaveFormat();
    auto *storageDivider = new QFrame;
    storageDivider->setFrameShape(QFrame::HLine);
    storage->addRow(storageDivider);
    portable_ = new OptionCheckBox(IX_TEXT("Portabelmodus verwenden (nach Neustart)"));
    portable_->setObjectName(QStringLiteral("storage/portable"));
    portable_->setChecked(AppStorage::portableRequested(storageHome_));
    storage->addRow(portable_);
    storage->addRow(IX_TEXT("Aktiver Speichermodus:"), new QLabel(AppStorage::isPortable() ? IX_TEXT("Portabelmodus") : IX_TEXT("Benutzerprofil")));
    auto *storageRow = new QWidget;
    auto *storageLayout = new QHBoxLayout(storageRow);
    storageLayout->setContentsMargins(0, 0, 0, 0);
    auto *storagePath = new QLineEdit(QDir::toNativeSeparators(AppStorage::dataRoot()));
    storagePath->setObjectName(QStringLiteral("storage/dataRoot"));
    storagePath->setReadOnly(true);
    storagePath->setCursorPosition(0);
    storagePath->setAccessibleName(IX_TEXT("Datenordner"));
    storageLayout->addWidget(storagePath, 1);

    auto *openStorage = new QPushButton(IX_TEXT("Öffnen"));
    openStorage->setObjectName(QStringLiteral("openStorageFolder"));
    storageLayout->addWidget(openStorage);
    storage->addRow(IX_TEXT("Datenordner:"), storageRow);
    connect(openStorage, &QPushButton::clicked, this, [] {
        QDir().mkpath(AppStorage::dataRoot());
        QDesktopServices::openUrl(QUrl::fromLocalFile(AppStorage::dataRoot()));
    });
    // Experimental features live in their own section and are off unless the
    // user explicitly opts in. New unstable features go here first.
    auto *experimental = page(QStringLiteral("section/experimental"), IX_TEXT("Experimentell"));
    experimental->parentWidget()->setObjectName(QStringLiteral("experimentalSettingsPage"));
    // Wrapped explanation labels. Plain wrapping is deliberate: forcing
    // QSizePolicy::Ignored here let a label be laid out at zero width on some
    // platforms, which makes the wrapped height hint explode and pushes the
    // dialog past its compact budget. These labels cannot cause a horizontal
    // scrollbar on their own — QLabel reports the longest word as its minimum.
    const auto addHint = [](QFormLayout *form, const QString &text) {
        auto *hint = new QLabel(text);
        hint->setWordWrap(true);
        form->addRow(hint);
    };
    addHint(experimental, IX_TEXT("Neue und experimentelle Funktionen sind hier gebündelt und standardmäßig deaktiviert."));
    check(experimental, QStringLiteral("experimental/jpegli"),
          IX_TEXT("Jpegli-Encoder verwenden (experimentell)"), false);
    addHint(experimental,
            IX_TEXT("Jpegli ist eine erweiterte JPEG-Kodierungs- und Dekodierungsbibliothek, die höhere Kompression "
                    "ermöglicht, kann aber noch zu kurzen Verzögerungen beim Speichern usw. führen."));
    // Make the dialog tall enough for every category instead of relying on a
    // hard-coded height. The compact-settings test requires all entries to be
    // visible without scrolling, and the fixed 460 px only fit 11 of them
    // (macOS item metrics are a few pixels taller, so the 12th row fell
    // outside the viewport). The list now contributes its real content height
    // to the layout minimum and the dialog grows by exactly that much.
    categories_->setMinimumHeight(categoryRowTotal + 8); // 8 px: stylesheet padding
    const int controlHeight = optionControlHeight(fontMetrics());
    // A scaled screen can have fewer logical pixels than the sidebar needs.
    // Share its model so the compact selector and direct page links stay in sync.
    if (available.width() < 600 || available.height() < categoryRowTotal + 176) {
        auto *selector = new QComboBox;
        selector->setObjectName(QStringLiteral("compactSettingsCategories"));
        selector->setAccessibleName(categories_->accessibleName());
        selector->setModel(categories_->model());
        layout->insertWidget(1, selector);
        connect(selector, &QComboBox::currentIndexChanged, this, [this](int index) {
            categories_->setCurrentRow(index);
        });
        connect(categories_, &QListWidget::currentRowChanged, selector, &QComboBox::setCurrentIndex);
        connect(selector, &QComboBox::activated, search, &QLineEdit::clear);
        categories_->hide();
        installEventFilter(this);
    }
    configureControls(this);
    captureShortcut_->setMinimumHeight(controlHeight);
    // Sidebar width from the widest tracked label plus the list's own chrome
    // (stylesheet padding, item padding and scroll indication), so a long
    // localized category is never clipped. sizeHintForColumn() reported a
    // smaller value than the item it then laid out, which cut off the Japanese
    // "Screenshots" row.
    categories_->setFixedWidth(std::max(140, categoryLabelWidth + 32));
    categories_->setCurrentRow(0);
    setupSearch(search, results);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Cancel)->setText(IX_TEXT("Abbrechen"));
    for (auto *button : buttons->buttons()) {
        button->setMinimumHeight(controlHeight);
        button->setMinimumWidth(96);
    }
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &SettingsDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    // Apply the final size once, before the dialog is shown. Letting the layout
    // grow the window on its first show produced a visible resize step, and it
    // made the settled size depend on when the platform applies the layout
    // (macOS applies it later than Windows, which raced the compact-page test
    // that compares the dialog size across category switches).
    const QSize minimum = layout->minimumSize();
    resize(QSize(std::max(760, minimum.width()), std::max(460, minimum.height()))
               .boundedTo(available - QSize(32, 48)));
    rememberNewControls();
}
void SettingsDialog::buildFullscreenPage(QFormLayout *fullscreen) {
    QSettings settings;
    fullscreenFit_ = new QComboBox;
    fullscreenFit_->setObjectName(QStringLiteral("fullscreen/fit"));
    const QStringList fullscreenFitLabels{IX_TEXT("Originalgröße (100 %)"), IX_TEXT("Alle Bilder an Bildschirm anpassen"),
        IX_TEXT("Nur große Bilder verkleinern"), IX_TEXT("An Bildschirmbreite anpassen"),
        IX_TEXT("An Bildschirmhöhe anpassen"), IX_TEXT("Kurze Bildseite an Bildschirm anpassen")};
    for (int i = 0; i < fullscreenFitLabels.size(); ++i) fullscreenFit_->addItem(fullscreenFitLabels[i], i);
    fullscreenFit_->setCurrentIndex(int(ImageView::fullscreenFit()));
    fullscreen->addRow(IX_TEXT("Bildanpassung:"), fullscreenFit_);
    fullscreenScreen_ = new QComboBox;
    fullscreenScreen_->setObjectName(QStringLiteral("fullscreen/screen"));
    fullscreenScreen_->addItem(IX_TEXT("Aktueller Bildschirm"), QString());
    int screenNumber = 0;
    for (auto *screen : QGuiApplication::screens()) {
        const auto size = screen->geometry().size();
        fullscreenScreen_->addItem(QStringLiteral("%1: %2 (%3 × %4)").arg(++screenNumber)
            .arg(screen->name()).arg(size.width()).arg(size.height()), screen->name());
    }
    fullscreenScreen_->setCurrentIndex(std::max(0, fullscreenScreen_->findData(
        settings.value(QStringLiteral("fullscreen/screen"), QString()))));
    fullscreen->addRow(IX_TEXT("Bildschirm:"), fullscreenScreen_);
    auto *hideCursor = new OptionCheckBox(IX_TEXT("Mauszeiger ausblenden"));
    const auto key = QStringLiteral("fullscreen/hideCursor");
    hideCursor->setAccessibleName(hideCursor->text());
    hideCursor->setObjectName(key);
    hideCursor->setChecked(settings.value(key, true).toBool());
    checks_.insert(key, hideCursor);
    fullscreen->addRow(hideCursor);
    fullscreenBackground_ =
        settings.value(QStringLiteral("fullscreen/background"), QColor(Qt::black)).value<QColor>();
    auto *fullColor = new QPushButton;
    fullColor->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    fullColor->setObjectName(QStringLiteral("fullscreen/background"));
    auto updateFullColor = [this, fullColor] {
        fullColor->setText(IX_TEXT("Hintergrundfarbe: %1 …").arg(fullscreenBackground_.name().toUpper()));
    };
    updateFullColor();
    fullscreen->addRow(fullColor);
    fullscreenInfo_ = new FullscreenInfoEditor;
    fullscreenInfo_->setObjectName(QStringLiteral("fullscreen/infoEditor"));
    fullscreen->addRow(fullscreenInfo_);
    connect(fullColor, &QPushButton::clicked, this, [this, updateFullColor] {
        auto color = QColorDialog::getColor(fullscreenBackground_, this, IX_TEXT("Vollbild-Hintergrund"));
        if (color.isValid()) {
            fullscreenBackground_ = color;
            updateFullColor();
        }
    });
    configureControls(fullscreen->parentWidget());
    rememberNewControls();
}
void SettingsDialog::configureControls(QWidget *root) {
    const int controlHeight = optionControlHeight(fontMetrics());
    for (auto *combo : root->findChildren<QComboBox *>()) {
        combo->setFocusPolicy(Qt::StrongFocus);
        combo->setMinimumHeight(controlHeight);
        combo->setMinimumWidth(160);
        combo->setMaximumWidth(340);
        combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        combo->setItemDelegate(new OptionItemDelegate(combo));
        combo->installEventFilter(this);
    }
    for (auto *spin : root->findChildren<QAbstractSpinBox *>()) {
        spin->setFocusPolicy(Qt::StrongFocus);
        spin->setMinimumHeight(controlHeight);
        spin->setMinimumWidth(96);
        spin->setMaximumWidth(200);
        spin->setAccelerated(true);
        spin->installEventFilter(this);
    }
    for (auto *edit : root->findChildren<QLineEdit *>())
        edit->setMinimumHeight(edit->isReadOnly() ? controlHeight : controlHeight - 4);
    for (auto *button : root->findChildren<QPushButton *>()) button->setMinimumHeight(controlHeight);
}
bool SettingsDialog::eventFilter(QObject *object, QEvent *event) {
    if (object == this && event->type() == QEvent::Resize) {
        const bool compact = width() < 560 || height() < categories_->minimumHeight() + 104;
        categories_->setVisible(!compact);
        findChild<QComboBox *>(QStringLiteral("compactSettingsCategories"))->setVisible(compact);
    }
    if (event->type() == QEvent::KeyPress &&
        (object->objectName() == QStringLiteral("settingsSearch") || object->objectName() == QStringLiteral("settingsMatches"))) {
        auto *search = findChild<QLineEdit *>(QStringLiteral("settingsSearch"));
        auto *results = findChild<QListWidget *>(QStringLiteral("settingsMatches"));
        const int key = static_cast<QKeyEvent *>(event)->key();
        if (!search->text().isEmpty()) {
            if (key == Qt::Key_Escape) { search->clear(); search->setFocus(); return true; }
            if (object == search && (key == Qt::Key_Down || key == Qt::Key_Up)) {
                results->setCurrentRow(std::clamp(results->currentRow() + (key == Qt::Key_Down ? 1 : -1),
                                                  0, std::max(0, results->count() - 1)));
                return true;
            }
            if (key == Qt::Key_Enter || key == Qt::Key_Return) {
                QMetaObject::invokeMethod(search, "returnPressed", Qt::DirectConnection);
                return true;
            }
        }
    }
    if (event->type() == QEvent::Wheel) {
        auto *field = qobject_cast<QWidget *>(object);
        if (field && !field->hasFocus()) {
            event->ignore();
            return true;
        }
    }
    return QDialog::eventFilter(object, event);
}
void SettingsDialog::setupSearch(QLineEdit *search, QListWidget *results) {
    auto *find = new QShortcut(QKeySequence::Find, this);
    connect(find, &QShortcut::activated, this, [search] { search->setFocus(); search->selectAll(); });
    search->installEventFilter(this);
    results->installEventFilter(this);
    connect(categories_, &QListWidget::itemClicked, search, &QLineEdit::clear);
    connect(categories_, &QListWidget::currentRowChanged, search, &QLineEdit::clear);
    connect(search, &QLineEdit::textChanged, this, [this, results](const QString &input) {
        const auto terms = input.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
        results->clear();
        pages_->setVisible(terms.isEmpty());
        results->setVisible(!terms.isEmpty());
        if (terms.isEmpty()) return;
        for (int i = 0; i < pages_->count(); ++i) {
            const auto section = categories_->item(i)->text();
            auto add = [&](QString label, const QString &target = {}, const QString &choices = {}) {
                if (label.isEmpty()) return;
                const auto text = section == label ? label : section + QStringLiteral("  ›  ") + label;
                const auto haystack = text + QLatin1Char(' ') + target + QLatin1Char(' ') + choices;
                for (const auto &term : terms)
                    if (!haystack.contains(term, Qt::CaseInsensitive)) return;
                auto *item = new QListWidgetItem(text, results);
                item->setData(Qt::UserRole, i);
                item->setData(Qt::UserRole + 1, target);
                item->setToolTip(text);
            };
            auto *page = pages_->widget(i);
            add(section);
            // Keep unopened editors lazy. Their entries resolve after the
            // category switch, just like the direct menu shortcuts.
            if (!fullscreenInfo_ && page->findChild<QWidget *>(QStringLiteral("fullscreenSettingsPage"))) {
                add(IX_TEXT("Bildanpassung:"), QStringLiteral("fullscreen/fit"));
                add(IX_TEXT("Bildschirm:"), QStringLiteral("fullscreen/screen"));
                add(IX_TEXT("Mauszeiger ausblenden"), QStringLiteral("fullscreen/hideCursor"));
                add(IX_TEXT("Informationen im Vollbild anzeigen"), QStringLiteral("fullscreen/infoEditor"));
                add(IX_TEXT("Hintergrundfarbe:"), QStringLiteral("fullscreen/background"));
            }
            if (page->findChild<QWidget *>(QStringLiteral("cropSettingsPage")))
                add(IX_TEXT("Eigene Seitenverhältnisse:"), QStringLiteral("crop/customRatios"));
            if (page->findChild<QWidget *>(QStringLiteral("performance/imageCacheMiB")) &&
                !page->findChild<QComboBox *>(QStringLiteral("performanceProfile")))
                add(IX_TEXT("Leistungsprofil:"), QStringLiteral("performanceProfile"),
                    QStringList{IX_TEXT("Speichersparend"), IX_TEXT("Ausgewogen"), IX_TEXT("Hoher Durchsatz")}.join(QLatin1Char(' ')));
            for (auto *form : page->findChildren<QFormLayout *>()) {
                for (int row = 0; row < form->rowCount(); ++row) {
                    auto *field = form->itemAt(row, QFormLayout::FieldRole);
                    if (!field) field = form->itemAt(row, QFormLayout::SpanningRole);
                    auto *widget = field ? field->widget() : nullptr;
                    if (!widget) continue;
                    if (widget == cropRatios_) continue;
                    if (auto *label = qobject_cast<QLabel *>(form->labelForField(widget))) {
                        QStringList choices;
                        if (auto *combo = qobject_cast<QComboBox *>(widget))
                            for (int j = 0; j < combo->count(); ++j) choices.append(combo->itemText(j));
                        add(label->text(), widget->objectName(), choices.join(QLatin1Char(' ')));
                    } else if (widget == fullscreenInfo_)
                        add(IX_TEXT("Informationen im Vollbild anzeigen"), widget->objectName());
                    else if (auto *button = qobject_cast<QAbstractButton *>(widget))
                        add(button->text(), widget->objectName());
                }
            }
        }
        if (!results->count()) {
            auto *none = new QListWidgetItem(IX_TEXT("Keine Treffer"), results);
            none->setFlags(Qt::NoItemFlags);
        } else results->setCurrentRow(0);
    });
    auto jump = [this, search](QListWidgetItem *item) {
        if (!item || !item->data(Qt::UserRole).isValid()) return;
        const int row = item->data(Qt::UserRole).toInt();
        const auto target = item->data(Qt::UserRole + 1).toString();
        search->clear();
        categories_->setCurrentRow(row);
        if (!target.isEmpty()) selectPage(target);
        else if (categories_->isVisible()) categories_->setFocus();
        else if (auto *selector = findChild<QComboBox *>(QStringLiteral("compactSettingsCategories")))
            selector->setFocus();
    };
    connect(results, &QListWidget::itemClicked, this, jump);
    connect(results, &QListWidget::itemActivated, this, jump);
    connect(search, &QLineEdit::returnPressed, this, [results, jump] { jump(results->currentItem()); });
}
void SettingsDialog::selectPage(const QString &objectName) {
    if (objectName.isEmpty()) return;
    auto target = objectName;
    if (objectName.startsWith(QStringLiteral("fullscreen/"))) target = QStringLiteral("fullscreenSettingsPage");
    else if (objectName == QStringLiteral("performanceProfile")) target = QStringLiteral("performance/imageCacheMiB");
    else if (objectName == QStringLiteral("crop/customRatios") || objectName == QStringLiteral("addCropRatio") ||
             objectName == QStringLiteral("removeCropRatio")) target = QStringLiteral("cropSettingsPage");
    if (auto *page = findChild<QWidget *>(target))
        for (int i = 0; i < pages_->count(); ++i)
            if (pages_->widget(i) == page || pages_->widget(i)->isAncestorOf(page)) {
                categories_->setCurrentRow(i);
                // Changing the page constructs lazy editors synchronously.
                if (auto *field = pages_->widget(i)->findChild<QWidget *>(objectName))
                    page = field;
                if (page == fullscreenInfo_) {
                    if (auto *check = page->findChild<QCheckBox *>()) page = check;
                }
                if (auto *scroll = qobject_cast<QScrollArea *>(pages_->widget(i)))
                    scroll->ensureWidgetVisible(page);
                if (page->isEnabled() && page->focusPolicy() != Qt::NoFocus)
                    page->setFocus(Qt::ShortcutFocusReason);
                return;
            }
}
void SettingsDialog::reject() {
    if (!saving_) QDialog::reject();
}
void SettingsDialog::accept() {
    if (saving_) return;
    if (saveFormatsLoaded_ && !savePreference_->currentData().toBool() && saveFormat_->currentIndex() < 0) {
        QMessageBox::warning(this, IX_TEXT("Speichern"), IX_TEXT("Bitte ein verfügbares Ausgabeformat wählen."));
        selectPage(QStringLiteral("saveSettingsPage"));
        return;
    }
    const auto shortcut = captureShortcut_->keySequence();
    if (!shortcut.isEmpty() && parentWidget()) {
        for (auto *action : parentWidget()->findChildren<QAction *>()) {
            if (action->data().toString() == QStringLiteral("capture"))
                continue;
            for (const auto &existing : action->shortcuts())
                if (shortcut.matches(existing) != QKeySequence::NoMatch ||
                    existing.matches(shortcut) != QKeySequence::NoMatch) {
                    QMessageBox::warning(
                        this, IX_TEXT("Tastenkombination"),
                        IX_TEXT("Dieses Tastenkürzel wird bereits verwendet: %1").arg(action->text()));
                    return;
                }
        }
    }
    QScopedValueRollback<bool> busy(saving_, true);
    QSettings settings;
    const auto current = controlValues();
    QVariantMap values;
    bool conflict = false;
    for (auto it = current.cbegin(); it != current.cend(); ++it) {
        if (initialValues_.value(it.key()) == it.value()) continue;
        const auto stored = settings.value(it.key());
        if (stored == it.value()) continue;
        if (stored != storedValues_.value(it.key())) conflict = true;
        values.insert(it.key(), it.value());
    }
    if (conflict && QMessageBox::question(this, IX_TEXT("Einstellungen"),
            IX_TEXT("Einige geänderte Einstellungen wurden inzwischen auch in einem anderen Fenster geändert. Eigene Änderungen übernehmen?"),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
        return;
    if (values.contains(QStringLiteral("view/smooth")) && !settings.contains(QStringLiteral("view/smoothFit")))
        values.insert(QStringLiteral("view/smoothFit"), settings.value(QStringLiteral("view/smooth"), true));
    const bool switchMode = portable_->isChecked() != AppStorage::portableRequested(storageHome_);
    if (switchMode) {
        if (settings.status() != QSettings::NoError || !settings.isWritable()) {
            QMessageBox::warning(this, IX_TEXT("Speichern"), IX_TEXT("Einstellungen konnten nicht gespeichert werden."));
            return;
        }
        QString error;
        if (portable_->isChecked()) {
            QVariantMap profile = values;
            for (const auto &key : settings.allKeys())
                if (!profile.contains(key)) profile.insert(key, settings.value(key));
            const auto home = storageHome_, source = AppStorage::dataRoot();
            std::atomic_bool cancel = false;
            QProgressDialog progress(IX_TEXT("Portables Profil wird kopiert …"), IX_TEXT("Abbrechen"), 0, 0, this);
            progress.setWindowModality(Qt::WindowModal);
            progress.setMinimumDuration(0);
            connect(&progress, &QProgressDialog::canceled, this, [&cancel] { cancel.store(true); });
            QFutureWatcher<QString> watcher;
            connect(&watcher, &QFutureWatcherBase::finished, &progress, &QDialog::accept);
            watcher.setFuture(QtConcurrent::run([home, source, profile, &cancel] {
                return AppStorage::preparePortable(home, profile, source, cancel);
            }));
            waitForGuiWorker(watcher, progress, true);
            error = watcher.result();
        } else
            error = AppStorage::disablePortable(storageHome_);
        if (!error.isEmpty()) {
            QMessageBox::warning(this, IX_TEXT("Speichern"), error);
            return;
        }
    }
    changed_ = switchMode || !values.isEmpty();
    const auto page = pages_->currentWidget()->objectName();
    if (settings.value(QStringLiteral("ui/lastSettingsPage")).toString() != page)
        values.insert(QStringLiteral("ui/lastSettingsPage"), page);
    if (!values.isEmpty()) {
        QProgressDialog progress(IX_TEXT("Einstellungen werden gespeichert …"), QString(), 0, 0, this);
        progress.setWindowModality(Qt::WindowModal);
        progress.setCancelButton(nullptr);
        QFutureWatcher<QSettings::Status> watcher;
        setEnabled(false);
        watcher.setFuture(QtConcurrent::run([values] {
            QSettings output;
            for (auto it = values.cbegin(); it != values.cend(); ++it)
                output.setValue(it.key(), it.value());
            output.sync();
            return output.status();
        }));
        waitForGuiWorker(watcher, progress);
        setEnabled(true);
        if (watcher.result() != QSettings::NoError) {
            QMessageBox::warning(this, IX_TEXT("Speichern"), IX_TEXT("Einstellungen konnten nicht gespeichert werden."));
            return;
        }
    }
    if (switchMode)
        QMessageBox::information(this, IX_TEXT("Speichern"), IX_TEXT("Der Speichermodus wird nach einem Neustart wirksam."));
    QDialog::accept();
    if (changed_) {
        if (auto *owner = qobject_cast<MainWindow *>(parentWidget()))
            owner->applyControlSettings();
    }
}
void SettingsDialog::rememberNewControls() {
    const auto current = controlValues();
    QSettings stored;
    for (auto it = current.cbegin(); it != current.cend(); ++it) {
        if (initialValues_.contains(it.key())) continue;
        initialValues_.insert(it.key(), it.value());
        storedValues_.insert(it.key(), stored.value(it.key()));
    }
}
QVariantMap SettingsDialog::controlValues() const {
    QVariantMap values;
    if (fullscreenInfo_) {
        fullscreenInfo_->store(values);
        values.insert(QStringLiteral("fullscreen/fit"), fullscreenFit_->currentData());
        values.insert(QStringLiteral("fullscreen/screen"), fullscreenScreen_->currentData());
        values.insert(QStringLiteral("fullscreen/background"), fullscreenBackground_);
    }
    if (cropRatios_) values.insert(QStringLiteral("crop/customRatios"), cropRatios_->ratios());
    for (auto it = checks_.begin(); it != checks_.end(); ++it)
        values.insert(it.key(), it.value()->isChecked());
    for (auto it = integers_.begin(); it != integers_.end(); ++it)
        values.insert(it.key(), it.value()->value());
    values.insert(QStringLiteral("view/fit"), fit_->currentData());
    values.insert(QStringLiteral("navigation/sort"), sort_->currentIndex());
    values.insert(QStringLiteral("navigation/unreadableFiles"), unreadableFiles_->currentData());
    values.insert(QStringLiteral("navigation/afterDelete"), afterDelete_->currentData());
    values.insert(QStringLiteral("controls/doubleClick"), doubleClick_->currentData());
    values.insert(QStringLiteral("controls/arrowKeys"), arrowKeys_->currentData());
    values.insert(QStringLiteral("toolbar/iconSize"), iconSize_->currentData());
    values.insert(QStringLiteral("preview/background"), previewBackground_->currentData());
    values.insert(QStringLiteral("slideshow/seconds"), seconds_->value());
    values.insert(QStringLiteral("view/background"), background_);
    values.insert(QStringLiteral("ui/language"), language_->currentData());
    values.insert(QStringLiteral("ui/theme"), theme_->currentData());
    values.insert(QStringLiteral("save/preferOriginal"), savePreference_->currentData());
    if (saveFormat_->currentIndex() >= 0) values.insert(QStringLiteral("save/format"), saveFormat_->currentData());
    values.insert(QStringLiteral("capture/shortcut"), captureShortcut_->keySequence().toString(QKeySequence::PortableText));
    return values;
}
} // namespace ix
