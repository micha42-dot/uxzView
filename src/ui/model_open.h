// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "core/localization.h"
#include "core/tool_store.h"
#include "extension_dialog.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QMessageBox>
#include <QProcess>

namespace ix {
inline const QString modelToolId = QStringLiteral("uxzview-3d");

inline QString modelTool() {
#ifdef Q_OS_WIN
    return ToolStore().executable(modelToolId);
#else
    return QCoreApplication::applicationDirPath() + QStringLiteral("/uxzView3D");
#endif
}

inline void configureModelProcess(QProcess &process, const QString &tool, const QString &root) {
    const auto app = QCoreApplication::applicationDirPath();
    process.setProgram(tool);
    process.setWorkingDirectory(app);
#ifdef Q_OS_WIN
    // Share Qt with the viewer without modifying the parent process or the
    // user's PATH. Only the two OpenGL libraries live beside the helper.
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("PATH"), QDir::toNativeSeparators(app) + QLatin1Char(';') + env.value(QStringLiteral("PATH")));
    env.insert(QStringLiteral("QT_PLUGIN_PATH"), QDir(app).exists(QStringLiteral("qt-plugins/platforms"))
        ? app + QStringLiteral("/qt-plugins") : app);
    env.insert(QStringLiteral("UXZVIEW_3D_TOOL_ROOT"), root);
    process.setProcessEnvironment(env);
#else
    Q_UNUSED(root);
#endif
}

inline bool openModel(QWidget *parent, const QString &path) {
    const QFileInfo file(path);
    const auto suffix = file.suffix().toLower();
    if ((suffix != QStringLiteral("glb") && suffix != QStringLiteral("gltf")) || !file.isFile())
        return false;
    QProcess process;
#ifdef Q_OS_WIN
    if (modelTool().isEmpty()) {
        extensionManagerDialog(parent, modelToolId);
        if (modelTool().isEmpty()) return true; // cancelled or still disabled
    }
    ToolStore store;
    QString error;
    const auto use = store.acquire(modelToolId, {}, error);
    if (!use) {
        QMessageBox::warning(parent, QStringLiteral("üxzView 3D"), localized(error));
        return true;
    }
    configureModelProcess(process, use->executable(), store.root());
#else
    configureModelProcess(process, modelTool(), {});
#endif
    process.setArguments({QStringLiteral("--language"), uiLanguage(), file.absoluteFilePath()});
    if (!process.startDetached())
        QMessageBox::warning(parent, QStringLiteral("üxzView 3D"), process.errorString());
    return true;
}
} // namespace ix
