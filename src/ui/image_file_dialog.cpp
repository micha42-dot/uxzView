// SPDX-License-Identifier: GPL-3.0-or-later
#include "image_file_dialog.h"
#include "model_open.h"
#include "core/codec_registry.h"
#include "core/localization.h"
#include "core/save_formats.h"
#include <QFileDialog>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QScreen>
#include <QScrollArea>
#include <QSplitter>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>
#ifdef Q_OS_WIN
#include <QFileSystemModel>
#include <qt_windows.h>
#include <string>
#endif

namespace ix {
#ifdef Q_OS_WIN
namespace {
QString windowText(HWND window) {
    std::wstring text(GetWindowTextLengthW(window) + 1, L'\0');
    text.resize(GetWindowTextW(window, text.data(), int(text.size())));
    return QString::fromStdWString(text);
}

// Qt exposes the shell selection rather than the filename being edited.
// The active popup can be the profile window, so match the native picker
// by thread, owner and title. Only use a single visible editable combo.
QString nativeSaveFileName(const QFileDialog &picker) {
    if (!picker.parentWidget() || picker.findChild<QFileSystemModel *>())
        return {};
    struct Search {
        HWND owner;
        QString title;
        HWND dialog = nullptr;
    } search{reinterpret_cast<HWND>(picker.parentWidget()->internalWinId()), picker.windowTitle()};
    if (!search.owner) return {};
    EnumThreadWindows(GetCurrentThreadId(), [](HWND window, LPARAM data) -> BOOL {
        auto &s = *reinterpret_cast<Search *>(data);
        if (GetWindow(window, GW_OWNER) != s.owner || !IsWindowVisible(window) ||
            GetClassLongPtrW(window, GCW_ATOM) != 32770 || windowText(window) != s.title)
            return TRUE;
        s.dialog = window;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&search));
    if (!search.dialog) return {};
    HWND editor = nullptr;
    EnumChildWindows(search.dialog, [](HWND child, LPARAM data) -> BOOL {
        wchar_t name[32];
        if (!IsWindowVisible(child) || !GetClassNameW(child, name, 32) || wcscmp(name, L"ComboBox") != 0)
            return TRUE;
        COMBOBOXINFO combo{};
        combo.cbSize = sizeof(combo);
        if (!GetComboBoxInfo(child, &combo) || !combo.hwndItem ||
            !GetClassNameW(combo.hwndItem, name, 32) || wcscmp(name, L"Edit") != 0)
            return TRUE;
        auto &found = *reinterpret_cast<HWND *>(data);
        if (found) { found = nullptr; return FALSE; }
        found = combo.hwndItem;
        return TRUE;
    }, reinterpret_cast<LPARAM>(&editor));
    return editor ? windowText(editor) : QString();
}
} // namespace
#endif

void selectSaveProfileFormat(QFileDialog &picker, const SaveFormat &format, [[maybe_unused]] const QByteArray &previous) {
    picker.setDefaultSuffix(format.suffix());
    picker.selectNameFilter(format.filter());
#ifdef Q_OS_WIN
    // Unlike choosing a filter by hand, IFileDialog::SetFileTypeIndex leaves
    // the old suffix in place. Preserve explicit extensions and typed paths.
    const auto name = nativeSaveFileName(picker);
    const QFileInfo file(name);
    if (file.fileName() == name && canonicalSaveFormat(file.suffix().toLatin1()) == previous)
        picker.selectFile(file.completeBaseName() + QLatin1Char('.') + format.suffix());
#endif
}

QScrollArea *addSavePickerControls(QFileDialog &picker, bool withCompression) {
    auto *layout = picker.layout();
    if (!layout)
        return nullptr;
    // Some Wayland decorations omit maximize/restore controls.
    auto *resize = new QToolButton(&picker);
    const auto label = IX_TEXT("Fenstergröße umschalten");
    resize->setObjectName(QStringLiteral("savePickerWindowSize"));
    resize->setToolTip(label);
    resize->setAccessibleName(label);
    resize->setIcon(resize->style()->standardIcon(QStyle::SP_TitleBarNormalButton));
    QObject::connect(resize, &QToolButton::clicked, &picker, [&picker] {
        if (picker.isMaximized() || picker.isFullScreen())
            picker.showNormal();
        else
            picker.showMaximized();
    });
    auto *grid = qobject_cast<QGridLayout *>(layout);
    if (!grid) {
        layout->addWidget(resize);
    } else if (!withCompression) {
        // Join the file navigation controls when there is no side panel.
        auto *navigation = grid->itemAtPosition(0, 1);
        if (navigation && navigation->layout())
            navigation->layout()->addWidget(resize);
        else
            grid->addWidget(resize, 0, grid->columnCount(), Qt::AlignRight | Qt::AlignVCenter);
    }
    if (!withCompression)
        return nullptr;

    auto *side = new QWidget(&picker);
    auto *sideLayout = new QHBoxLayout(side);
    sideLayout->setContentsMargins(0, 0, 0, 0);
    sideLayout->setSpacing(0);
    auto *divider = new QFrame(side);
    divider->setFrameShape(QFrame::VLine);
    divider->setFrameShadow(QFrame::Sunken);
    sideLayout->addWidget(divider);
    auto *panel = new QScrollArea(side);
    panel->setFrameShape(QFrame::NoFrame);
    panel->setWidgetResizable(true);
    panel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    sideLayout->addWidget(panel);
    auto *content = new QWidget;
    auto *contentLayout = new QVBoxLayout(content);
    contentLayout->setContentsMargins(0, 0, 0, 0);
    contentLayout->setAlignment(Qt::AlignTop);
    panel->setWidget(content);
    if (grid) {
        const int column = grid->columnCount();
        grid->addWidget(resize, 0, column, Qt::AlignRight | Qt::AlignVCenter);
        auto *browser = picker.findChild<QSplitter *>(QStringLiteral("splitter"));
        const int browserIndex = browser ? grid->indexOf(browser) : -1;
        int row = 1, startColumn = 0, rowSpan = 1, columnSpan = 1;
        if (browserIndex >= 0)
            grid->getItemPosition(browserIndex, &row, &startColumn, &rowSpan, &columnSpan);
        grid->addWidget(side, row, column, rowSpan, 1);
    } else {
        layout->addWidget(side);
    }
    return panel;
}

QString openImageFile(QWidget *parent, const QString &caption, const QString &directory,
                      const CodecRegistry &registry, bool allowModels) {
    QFileDialog picker(parent, caption);
    picker.setObjectName(QStringLiteral("imageOpenDialog"));
    picker.setOptions(QFileDialog::HideNameFilterDetails | QFileDialog::DontUseCustomDirectoryIcons);
    picker.setAcceptMode(QFileDialog::AcceptOpen);
    picker.setFileMode(QFileDialog::ExistingFile);
    if (!directory.isEmpty()) picker.setDirectory(directory);
    auto filters = registry.cachedOpenFilter().split(QStringLiteral(";;"));
    if (allowModels && QFileInfo(modelTool()).isExecutable()) {
        auto &first = filters.first();
        const int start = first.indexOf(QLatin1Char('('));
        if (start >= 0) {
            first = IX_TEXT("Bilder und 3D-Modelle") + QLatin1Char(' ') + first.mid(start);
            first.insert(first.size() - 1, QStringLiteral(" *.glb *.gltf"));
        }
        filters.insert(1, QStringLiteral("3D (*.glb *.gltf)"));
#if defined(Q_OS_WIN) && defined(IX_EXTENSIONS_MODULE)
    } else if (allowModels) {
        filters.insert(1, IX_TEXT("3D-Erweiterung …") + QStringLiteral(" (*.glb *.gltf)"));
#endif
    }
    picker.setNameFilters(filters);
    // Native dialogs retain their OS geometry. Prepare the Qt fallback before
    // its first Show event instead of resizing an already visible browser.
    picker.ensurePolished();
    if (picker.layout()) picker.layout()->activate();
    picker.resize(QSize(800, 520).boundedTo(picker.screen()->availableGeometry().size() - QSize(32, 48)));
    if (picker.exec() != QDialog::Accepted) return {};
    return picker.selectedFiles().value(0);
}
} // namespace ix
