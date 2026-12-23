// GWB Shield: uBlock Origin inspired native ad blocker UI (toolbar panel, dashboard, list updates).
#pragma once

#include <QDialog>
#include <QFrame>
#include <QString>
#include <functional>

class AppContext;
class QCheckBox;
class QLabel;
class QListWidget;
class QPlainTextEdit;
class QPushButton;

struct BlockerPanelCallbacks {
    std::function<void()> onToggleSite;
    std::function<void(bool enabled)> onToggleGlobal;
    std::function<void()> onReloadPage;
    std::function<void()> onOpenDashboard;
};

// Small popup opened from the shield button in the address bar.
class BlockerPanel : public QFrame {
public:
    BlockerPanel(AppContext& ctx, const QString& host, bool darkMode, QWidget* parent = nullptr);
    BlockerPanelCallbacks callbacks;

private:
    AppContext& ctx_;
    QString host_;
    QPushButton* siteButton_ = nullptr;
    QCheckBox* globalCheck_ = nullptr;
};

// Full settings dialog: filter lists, user filters and per-site allowlist.
class BlockerDashboard : public QDialog {
public:
    BlockerDashboard(AppContext& ctx, QWidget* parent = nullptr);
    // Called after a change that can affect blocking. restartTabs is true when open pages
    // must be reloaded to pick up new content-blocker rules.
    std::function<void(bool restartTabs)> onBlockerChanged;

private:
    QString myFiltersPath() const;
    QString filtersDir() const;
    void refreshLists();
    void refreshAllowlist();
    void saveMyFilters();

    AppContext& ctx_;
    QLabel* statsLabel_ = nullptr;
    QListWidget* lists_ = nullptr;
    QLabel* listsStatus_ = nullptr;
    QPushButton* updateButton_ = nullptr;
    QPlainTextEdit* myFilters_ = nullptr;
    QPushButton* saveFiltersButton_ = nullptr;
    QLabel* myFiltersStatus_ = nullptr;
    QListWidget* allowlist_ = nullptr;
    QPushButton* removeAllowlistButton_ = nullptr;
    QLabel* allowlistStatus_ = nullptr;
};

// Downloads EasyList, EasyPrivacy and the uBlock Origin filter lists into the user's
// <dataDir>/filters folder (not bundled with the browser). owner owns the network manager;
// done is called once when all downloads finish (not called if owner is destroyed first).
void updateShieldFilterLists(QObject* owner, AppContext& ctx, std::function<void(bool anyUpdated, const QString& summary)> done);
