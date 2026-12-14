// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QColor>
#include <QDialog>
#include <QMap>
#include <QVariant>
class QCheckBox;
class QLineEdit;
class QFormLayout;
class QSpinBox;
class QComboBox;
class QDoubleSpinBox;
class QKeySequenceEdit;
class QListWidget;
class QStackedWidget;
namespace ix {
class MainWindow;
class FullscreenInfoEditor;
class CropRatioEditor;
class SettingsDialog : public QDialog {
    Q_OBJECT
  public:
    explicit SettingsDialog(QWidget *parent = nullptr, QString storageHome = {});
    bool hasChanges() const { return changed_; }
    void selectPage(const QString &objectName);
    void reject() override;

  protected:
    void accept() override;
    bool eventFilter(QObject *object, QEvent *event) override;

  private:
    bool changed_ = false;
    bool saving_ = false;
    QVariantMap initialValues_;
    QVariantMap storedValues_;
    QVariantMap controlValues() const;
    void rememberNewControls();
    void setupSearch(QLineEdit *search, QListWidget *results);
    void configureControls(QWidget *root);
    void buildFullscreenPage(QFormLayout *form);
    QMap<QString, QCheckBox *> checks_;
    QMap<QString, QSpinBox *> integers_;
    QComboBox *fit_, *sort_, *iconSize_, *language_, *previewBackground_, *theme_, *fullscreenFit_, *fullscreenScreen_;
    QComboBox *unreadableFiles_;
    QComboBox *afterDelete_;
    QComboBox *doubleClick_, *arrowKeys_;
    QComboBox *savePreference_, *saveFormat_;
    bool saveFormatsLoaded_ = false;
    QListWidget *categories_;
    QStackedWidget *pages_;
    QKeySequenceEdit *captureShortcut_;
    QDoubleSpinBox *seconds_;
    CropRatioEditor *cropRatios_ = nullptr;
    QCheckBox *portable_;
    FullscreenInfoEditor *fullscreenInfo_ = nullptr;
    QString storageHome_;
    QColor background_, fullscreenBackground_;
};
} // namespace ix
