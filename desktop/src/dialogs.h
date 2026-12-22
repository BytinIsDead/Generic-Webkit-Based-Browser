// History, bookmarks, reading list, downloads and preferences windows.
#pragma once

#include "app_context.h"

#include <QDialog>
#include <functional>
#include <string>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSpinBox;
class QTableWidget;
class QTreeWidget;

class DownloadsDialog : public QDialog {
public:
    DownloadsDialog(QWidget* parent, AppContext& ctx);
    void refresh();

private:
    AppContext& ctx_;
    QTableWidget* table_ = nullptr;
    QLabel* empty_ = nullptr;
    QPushButton* clearButton_ = nullptr;
};

namespace dialogs {

void showHistory(QWidget* parent, AppContext& ctx, const std::function<void(const std::string&)>& openUrl);
void showBookmarks(QWidget* parent, AppContext& ctx, const std::string& currentUrl, const std::string& currentTitle,
    const std::function<void(const std::string&)>& openUrl);
void showReadingList(QWidget* parent, AppContext& ctx, const std::function<void(const std::string&)>& openUrl);

} // namespace dialogs

class PreferencesDialog : public QDialog {
public:
    PreferencesDialog(QWidget* parent, AppContext& ctx, std::function<std::string()> currentUrl);
    // True when extensions were installed, removed or toggled (applies even when the dialog is cancelled).
    bool extensionsChanged() const { return extensionsChanged_; }

private:
    QWidget* buildGeneralPage();
    QWidget* buildPrivacyPage();
    QWidget* buildAutofillPage();
    QWidget* buildExtensionsPage();
    QWidget* buildShortcutsPage();
    void refreshExtensions();
    void refreshAutofill();
    void accept() override;

    AppContext& ctx_;
    std::function<std::string()> currentUrl_;
    bool extensionsChanged_ = false;

    // General
    QLineEdit* homepage_ = nullptr;
    QComboBox* searchEngine_ = nullptr;
    QLineEdit* downloadDir_ = nullptr;
    QCheckBox* askWhereToSave_ = nullptr;
    QCheckBox* restoreSession_ = nullptr;
    QCheckBox* showFullUrl_ = nullptr;
    QCheckBox* bookmarksBar_ = nullptr;
    QLineEdit* userAgent_ = nullptr;
    QComboBox* readerTheme_ = nullptr;
    QSpinBox* readerFontSize_ = nullptr;
    // Privacy
    QCheckBox* blockPopups_ = nullptr;
    QCheckBox* blockCrossSite_ = nullptr;
    QCheckBox* contentBlocker_ = nullptr;
    QCheckBox* clearOnExit_ = nullptr;
    QCheckBox* enableJs_ = nullptr;
    QCheckBox* autofill_ = nullptr;
    // AutoFill
    QComboBox* profileCombo_ = nullptr;
    QLineEdit* profileLabel_ = nullptr;
    QLineEdit* profileName_ = nullptr;
    QLineEdit* profileEmail_ = nullptr;
    QLineEdit* profilePhone_ = nullptr;
    QLineEdit* profileOrg_ = nullptr;
    QLineEdit* profileAddress_ = nullptr;
    QLineEdit* profileCity_ = nullptr;
    QLineEdit* profilePostal_ = nullptr;
    QLineEdit* profileCountry_ = nullptr;
    std::string editingProfileId_;
    // Extensions
    QCheckBox* enableExtensions_ = nullptr;
    QListWidget* extensionList_ = nullptr;
    QLabel* extensionInfo_ = nullptr;
    // Shortcuts
    QListWidget* shortcutList_ = nullptr;
};
