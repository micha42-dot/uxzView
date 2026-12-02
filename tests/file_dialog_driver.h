// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QFileDialog>
#include <QLineEdit>

namespace ix::test {
inline bool submitSavePath(QFileDialog &dialog, const QString &path) {
    auto *editor = dialog.findChild<QLineEdit *>(QStringLiteral("fileNameEdit"));
    if (editor) {
        // Qt 6.8 leaves a focused filename editor alone on selectFile().
        editor->setCompleter(nullptr);
        editor->clearFocus();
        dialog.selectFile(path);
        // Confirm the verified selection in the same GUI turn. Changing folders
        // can queue model updates that would run before a queued accept().
        if (dialog.selectedFiles() == QStringList{path})
            return QMetaObject::invokeMethod(&dialog, "accept", Qt::DirectConnection);
    }
    dialog.reject();
    return false;
}
} // namespace ix::test
