// Main browser window: Safari-like chrome (tab strip, toolbar, smart search field, bookmarks bar,
// sidebar, find bar, status bar), tabs, navigation, extensions, downloads and dialogs.
#pragma once

#include "app_context.h"
#include "browser/engine.hpp"
#include "browser/json.hpp"

#include <QMainWindow>
#include <QPointer>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

class QAction;
class QFrame;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QMenu;
class QProgressBar;
class QPropertyAnimation;
class QPushButton;
class QStackedWidget;
class QTabBar;
class QTimer;
class QToolButton;
class QVBoxLayout;
class WebViewHost;
class DownloadsDialog;

struct Tab {
    int id = 0;
    WebViewHost* host = nullptr;
    std::string url;        // current page URL ("about:start" for the start page)
    std::string pendingUrl; // URL requested by the latest navigation
    std::string title;
    std::string faviconPath;
    std::string blockedPopup;
    bool privateMode = false;
    bool loading = false;
    double progress = 0.0;
    bool canGoBack = false;
    bool canGoForward = false;
    bool readerAvailable = false;
    bool readerActive = false;
    bool findInstalled = false;
    double zoom = 1.0;
    std::vector<std::string> extContextKeys; // "extId|contextId" registered for this page
    // Responsiveness / hang recovery state
    bool unresponsive = false;
    bool crashLoop = false;
    bool hangDismissed = false;
    bool pendingPing = false;
    qint64 pingSentMs = 0;
    qint64 lastPongMs = 0;
    qint64 hangSinceMs = 0;
    qint64 hangDismissedMs = 0;
    int crashCount = 0;
    qint64 lastCrashMs = 0;
};

struct ClosedTabInfo {
    std::string url;
    std::string title;
    bool privateMode = false;
};

class MainWindow : public QMainWindow {
public:
    explicit MainWindow(AppContext& context, QWidget* parent = nullptr);
    ~MainWindow() override;

    void openUrlInNewTab(const std::string& url, bool foreground = true, bool privateMode = false);
    void openUrlInCurrentTab(const std::string& url);

protected:
    void closeEvent(QCloseEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    // ---- construction ----
    void buildActions();
    void buildMenus();
    void buildChrome();
    void buildSidebar();
    void buildStatusBar();
    void applyTheme();
    void applyShortcuts();
    void applyPreferences();
    void refreshChrome();
    void updateWindowTitle();

    // ---- tabs ----
    Tab* activeTab() const;
    Tab* tabById(int id) const;
    int indexOfTab(const Tab* tab) const;
    Tab* tabForUrl(const std::string& url) const;
    Tab* createTab(const std::string& url, bool foreground, bool privateMode, int insertIndex = -1);
    void closeTab(int index);
    void selectTab(int index);
    void loadStartPage(Tab& tab);
    std::string buildStartPageHtml(const Tab& tab);
    void navigateTab(Tab& tab, const std::string& url);
    browser::EngineOptions engineOptionsFor(bool privateMode, bool extensionHost = false) const;
    void setupEngineForTab(Tab& tab);
    void restartTabEngine(Tab& tab);
    void checkTabResponsiveness();
    void updateHangBar();
    void applyLiveSettingsToTabs();
    void reloadWebTabs();
    void onTabLoadStarted(Tab& tab);
    void onTabLoadFinished(Tab& tab, bool ok, const std::string& error);
    void onTabTitleChanged(Tab& tab, const std::string& title);
    void updateTabUi(Tab& tab);
    void updateNavButtons();
    void updateProgress();
    void updateReaderButton();
    QString tabDisplayTitle(const Tab& tab) const;
    void saveSessionState();
    void reopenClosedTab();

    // ---- address bar ----
    void onAddressEntered();
    void onSearchEntered();
    void updateSearchField();
    void updateTabBarVisibility();
    void updateStatusBar();
    void importCookiesFromFirefox();
    void updateAddressDisplay();
    void updateSecurityIcon();
    void focusAddressBar();
    QString securityIconPath() const;

    // ---- navigation actions ----
    void goBack();
    void goForward();
    void reloadPage(bool ignoreCache);
    void stopLoading();
    void newTabAction();
    void newPrivateTabAction();
    void closeCurrentTab();
    void nextTab();
    void previousTab();
    void goHome();
    void zoomIn();
    void zoomOut();
    void zoomReset();
    void applyZoom(Tab& tab);

    // ---- find bar ----
    void findOpen();
    void findClose();
    void findUpdate();
    void findNext(bool forward);
    void runFind(const std::string& query, bool forward);

    // ---- bookmarks / reading list / sidebar ----
    void addBookmark();
    void addToReadingList();
    void setSidebarVisible(bool visible, bool animate = true);
    void setBookmarksBarVisible(bool visible);
    void refreshSidebar();
    void refreshBookmarksBar();
    void buildFolderMenu(const std::string& folderId, QMenu* menu);

    // ---- dialogs ----
    void showHistoryDialog();
    void showBookmarksDialog();
    void showReadingListDialog();
    void showDownloadsDialog();
    void showPreferences();
    void showAbout();
    void showBlockerPanel();
    void closeBlockerPanel();
    void openBlockerDashboard();
    void applyBlockerSettings(bool restartTabs, const std::string& onlyHost = std::string());
    void ensureDownloadsDialog();
    void toggleReader();
    void autoFill();
    void showShareMenu();

    // ---- shortcuts & focus ----
    bool handleKeyInput(const std::string& eventSpec, const std::string& text);
    bool handleShortcutEvent(const std::string& eventSpec);

    // ---- navigation policy, schemes, dialogs ----
    bool handleNavigationPolicy(const std::string& url, bool isMainFrame, bool userGesture);
    void handleInternalLink(const std::string& url);
    bool serveExtensionUrl(const std::string& url, std::string& mime, std::string& body, browser::BrowserEngine* requestingEngine = nullptr);
    bool handleScriptDialog(const browser::ScriptDialogRequest& request, bool& accepted, std::string& response);
    void onPopupBlocked(Tab& tab, const std::string& url);
    void showStatus(const QString& text, int timeoutMs = 4000);
    void setHoverLink(const QString& link);
    void applyContentBlockerToTabs();

    // ---- downloads ----
    std::string handleDownloadRequested(const std::string& url, const std::string& filename, const std::string& mime);
    void handleDownloadProgress(const std::string& url, const std::string& path, long long received, long long total, bool finished, bool ok, const std::string& error);

    // ---- extensions ----
    void attachRuntimeHost();
    void reloadExtensionHosts();
    void stopExtensionHosts();
    void startExtensionHosts();
    void injectContentScripts(Tab& tab);
    void clearTabExtensionContexts(Tab& tab);
    void flushExtensionEvents();
    void refreshExtensionButtons();
    void openActionPopup(const std::string& extId, const std::string& popupPath, QWidget* anchor);
    void closeActionPopup();
    void onExtensionButtonClicked(const std::string& extId, QToolButton* anchor);
    std::string handleExtensionMessage(const std::string& message);
    void setupExtensionEngineCallbacks(browser::BrowserEngine* engine, const std::string& extId, const std::string& contextId);
    browser::Json tabJson(const Tab& tab) const;
    browser::Json extensionHostCall(const std::string& operation, const browser::Json& args, const std::string& extId);

    AppContext& ctx_;

    // actions
    std::map<std::string, QAction*> actions_;
    QAction* quitAction_ = nullptr;

    // chrome widgets
    QWidget* chrome_ = nullptr;
    QTabBar* tabBar_ = nullptr;
    QWidget* tabBarRow_ = nullptr;
    QToolButton* tabNewButton_ = nullptr;
    QToolButton* sidebarButton_ = nullptr;
    QToolButton* backButton_ = nullptr;
    QToolButton* forwardButton_ = nullptr;
    QFrame* addressFrame_ = nullptr;
    QLabel* securityIcon_ = nullptr;
    QLineEdit* addressEdit_ = nullptr;
    QFrame* searchFrame_ = nullptr;
    QLineEdit* searchEdit_ = nullptr;
    QToolButton* searchButton_ = nullptr;
    QToolButton* popupButton_ = nullptr;
    QToolButton* shieldButton_ = nullptr;
    QToolButton* readerButton_ = nullptr;
    QToolButton* reloadButton_ = nullptr;
    QToolButton* shareButton_ = nullptr;
    QToolButton* downloadsButton_ = nullptr;
    QToolButton* newTabButton_ = nullptr;
    QHBoxLayout* toolbarLayout_ = nullptr;
    QHBoxLayout* extensionButtonsLayout_ = nullptr;
    QProgressBar* progressBar_ = nullptr;
    QWidget* findBar_ = nullptr;
    QWidget* hangBar_ = nullptr;
    QLabel* hangLabel_ = nullptr;
    QPushButton* hangWaitButton_ = nullptr;
    QPushButton* hangReloadButton_ = nullptr;
    QLineEdit* findEdit_ = nullptr;
    QLabel* findCount_ = nullptr;
    QWidget* bookmarksBar_ = nullptr;
    QHBoxLayout* bookmarksBarLayout_ = nullptr;
    QHBoxLayout* bodyLayout_ = nullptr;

    // sidebar
    QWidget* sidebar_ = nullptr;
    QLabel* sidebarTitle_ = nullptr;
    QToolButton* sidebarBookmarksButton_ = nullptr;
    QToolButton* sidebarReadingButton_ = nullptr;
    QLineEdit* sidebarSearch_ = nullptr;
    QListWidget* sidebarList_ = nullptr;
    QPropertyAnimation* sidebarAnimation_ = nullptr;
    int sidebarMode_ = 0; // 0 = bookmarks, 1 = reading list
    bool sidebarShown_ = false;

    // content + status
    QStackedWidget* stack_ = nullptr;
    QLabel* statusLink_ = nullptr;
    QLabel* statusMessage_ = nullptr;
    QTimer* statusTimer_ = nullptr;
    QTimer* responsivenessTimer_ = nullptr;
    QTimer* pumpTimer_ = nullptr;
    QTimer* extensionTimer_ = nullptr;
    QTimer* themeTimer_ = nullptr;

    // tabs
    std::vector<std::unique_ptr<Tab>> tabs_;
    int activeIndex_ = -1;
    int nextTabId_ = 1;
    std::vector<ClosedTabInfo> closedTabs_;
    bool restoringSession_ = false;
    bool darkMode_ = false;
    std::string appliedUserAgent_;
    bool appliedJavaScript_ = true;
    bool appliedContentBlocker_ = false;
    std::string appliedBlockerSignature_;
    std::string themeOverride_; // "light" | "dark" | "" (follow system)

    // dialogs
    QPointer<DownloadsDialog> downloadsDialog_;
    QPointer<QWidget> blockerPanel_;

    // extensions
    struct BackgroundHost {
        std::string extId;
        std::unique_ptr<browser::BrowserEngine> engine;
    };
    std::vector<BackgroundHost> backgroundHosts_;
    std::map<std::string, browser::BrowserEngine*> extensionContextEngines_;
    std::map<std::string, QToolButton*> extensionButtons_;
    std::string extensionButtonsSignature_;
    struct ActionPopup {
        std::string extId;
        QWidget* popup = nullptr;
        WebViewHost* host = nullptr;
    };
    std::unique_ptr<ActionPopup> actionPopup_;
};
