#include "main_window.h"

#include "blocker_ui.h"
#include "dialogs.h"
#include "icons.h"
#include "qt_shortcuts.h"
#include "style.h"
#include "web_view_host.h"
#include "browser/extension_pages.hpp"
#include "browser/page_scripts.hpp"
#include "browser/shortcuts.hpp"
#include "browser/url.hpp"
#include "browser/util.hpp"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QDesktopServices>
#include <QEvent>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QProgressBar>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QScreen>
#include <QStackedWidget>
#include <QStatusBar>
#include <QStyle>
#include <QTabBar>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>

using namespace browser;

#ifdef __APPLE__
extern "C" void wbShowSharePicker(void* nsView, const char* url, const char* title);
#endif

namespace {

const char* kAppName = "GWB";

QColor iconColorFor(bool dark)
{
    return dark ? QColor(0xf0, 0xf0, 0xf3) : QColor(0x2c, 0x2c, 0x30);
}

QColor mutedIconColorFor(bool dark)
{
    return dark ? QColor(0xa8, 0xa8, 0xb0) : QColor(0x5c, 0x5c, 0x62);
}

QToolButton* makeToolButton(IconKind kind, const QColor& color, const QString& toolTip, bool checkable = false, int iconSize = 20)
{
    auto* button = new QToolButton;
    button->setIcon(QIcon(iconPixmap(kind, iconSize, color)));
    button->setIconSize(QSize(iconSize, iconSize));
    button->setAutoRaise(true);
    button->setToolTip(toolTip);
    button->setCheckable(checkable);
    button->setFocusPolicy(Qt::NoFocus);
    button->setCursor(Qt::PointingHandCursor);
    return button;
}

QIcon faviconIconFor(const AppContext& ctx, const std::string& url, const std::string& title, int size = 16)
{
    std::string path;
    if (!url.empty()) {
        std::string candidate = util::pathJoin(ctx.paths.faviconCacheDir, util::fnv1aHex(originFromUrl(url)) + ".png");
        if (util::fileExists(candidate))
            path = candidate;
    }
    return QIcon(faviconPixmap(QString::fromStdString(path), QString::fromStdString(title), QString::fromStdString(url), size));
}

} // namespace

// =============================================================================================
// Construction
// =============================================================================================

MainWindow::MainWindow(AppContext& context, QWidget* parent)
    : QMainWindow(parent)
    , ctx_(context)
{
    setMinimumSize(780, 500);
    resize(1280, 820);
    appliedUserAgent_ = ctx_.settings.userAgent;
    appliedJavaScript_ = ctx_.settings.enableJavaScript;
    appliedContentBlocker_ = ctx_.settings.enableContentBlocker;
    appliedBlockerSignature_ = ctx_.adblockSignature;

    std::string themeEnv = util::getEnv("WEBKIT_BROWSER_THEME");
    if (themeEnv == "dark" || themeEnv == "light")
        themeOverride_ = themeEnv;
    darkMode_ = themeOverride_.empty() ? theme::systemPrefersDark() : themeOverride_ == "dark";

    buildActions();
    buildMenus();
    buildChrome();
    buildSidebar();
    buildStatusBar();
    attachRuntimeHost();
    applyTheme();
    applyShortcuts();
    refreshBookmarksBar();
    if (ctx_.settings.sidebarVisible)
        setSidebarVisible(true, false);

    restoringSession_ = true;
    bool restored = false;
    if (ctx_.settings.restoreSession && ctx_.session.hasSavedSession() && !ctx_.session.tabs().empty()) {
        int savedActive = ctx_.session.activeIndex();
        int startIndex = -1;
        int savedIndex = 0;
        for (const auto& saved : ctx_.session.tabs()) {
            if (saved.privateMode)
                continue;
            Tab* tab = createTab(saved.url.empty() || isStartPageUrl(saved.url) ? std::string(kStartPageUrl) : saved.url, false, false);
            int index = indexOfTab(tab);
            if (startIndex < 0)
                startIndex = index;
            if (savedIndex == savedActive)
                startIndex = index;
            ++savedIndex;
        }
        if (startIndex >= 0) {
            selectTab(startIndex);
            restored = true;
        }
    }
    if (!restored) {
        std::string homepage = ctx_.settings.homepage.empty() ? std::string(kStartPageUrl) : ctx_.settings.homepage;
        createTab(homepage, true, false);
    }
    restoringSession_ = false;
    saveSessionState();

    // First launch and then every 6 days, refresh EasyList/EasyPrivacy/uBO lists in the
    // background (the built-in list keeps blocking offline; failures retry next launch).
    QTimer::singleShot(1500, this, [this]() {
        const std::string stampPath = util::pathJoin(ctx_.paths.dataDir, "filters/.gwb-lists-updated");
        std::string stampText;
        long long last = 0;
        if (util::readFile(stampPath, stampText)) {
            for (char c : util::trim(stampText)) {
                if (c < '0' || c > '9') {
                    last = 0;
                    break;
                }
                last = last * 10 + (c - '0');
            }
        }
        const long long now = static_cast<long long>(util::nowMillis());
        const long long period = 6LL * 24 * 60 * 60 * 1000;
        if (last > 0 && now >= last && now - last < period)
            return;
        updateShieldFilterLists(this, ctx_, [this](bool anyUpdated, const QString&) {
            if (!anyUpdated)
                return;
            ctx_.refreshAdblock(true);
            appliedBlockerSignature_ = ctx_.adblockSignature;
            applyContentBlockerToTabs();
            refreshChrome();
            showStatus(QStringLiteral("GWB Shield filter lists updated"), 5000);
        });
    });

#ifndef _WIN32
#ifndef __APPLE__
    pumpTimer_ = new QTimer(this);
    connect(pumpTimer_, &QTimer::timeout, this, []() { linuxPumpGtkEvents(); });
    pumpTimer_->start(8);
#endif
#endif

    extensionTimer_ = new QTimer(this);
    connect(extensionTimer_, &QTimer::timeout, this, [this]() {
        if (!ctx_.extensionRuntime)
            return;
        ctx_.extensionRuntime->expirePending(util::nowMillis());
        flushExtensionEvents();
        refreshExtensionButtons();
    });
    extensionTimer_->start(400);

    themeTimer_ = new QTimer(this);
    connect(themeTimer_, &QTimer::timeout, this, [this]() {
        if (!themeOverride_.empty())
            return;
        // Follow the system appearance (palette changes when the OS switches to dark or light).
        bool dark = theme::systemPrefersDark();
        if (dark != darkMode_) {
            darkMode_ = dark;
            applyTheme();
        }
    });
    themeTimer_->start(1500);

    responsivenessTimer_ = new QTimer(this);
    connect(responsivenessTimer_, &QTimer::timeout, this, [this]() { checkTabResponsiveness(); });
    responsivenessTimer_->start(1000);

    startExtensionHosts();
    refreshChrome();
    updateWindowTitle();
}

MainWindow::~MainWindow()
{
    if (pumpTimer_)
        pumpTimer_->stop();
    if (extensionTimer_)
        extensionTimer_->stop();
    if (themeTimer_)
        themeTimer_->stop();
    if (responsivenessTimer_)
        responsivenessTimer_->stop();
    closeActionPopup();
    stopExtensionHosts();
    // Destroy every engine explicitly before Qt destroys the native windows they are embedded in.
    for (auto& tab : tabs_) {
        if (tab->host) {
            clearTabExtensionContexts(*tab);
            stack_->removeWidget(tab->host);
            delete tab->host;
            tab->host = nullptr;
        }
    }
    tabs_.clear();
}

void MainWindow::buildActions()
{
    auto add = [this](const std::string& id, std::function<void()> fn) {
        auto* action = new QAction(QString::fromStdString(shortcutLabel(id)), this);
        connect(action, &QAction::triggered, this, [fn]() { fn(); });
        actions_[id] = action;
    };
    add("newTab", [this]() { newTabAction(); });
    add("newPrivateTab", [this]() { newPrivateTabAction(); });
    add("closeTab", [this]() { closeCurrentTab(); });
    add("reopenTab", [this]() { reopenClosedTab(); });
    add("nextTab", [this]() { nextTab(); });
    add("previousTab", [this]() { previousTab(); });
    add("focusAddress", [this]() { focusAddressBar(); });
    add("reload", [this]() { if (activeTab() && activeTab()->loading) stopLoading(); reloadPage(false); });
    add("hardReload", [this]() { reloadPage(true); });
    add("stop", [this]() { stopLoading(); });
    add("back", [this]() { goBack(); });
    add("forward", [this]() { goForward(); });
    add("find", [this]() { findOpen(); });
    add("findNext", [this]() { findNext(true); });
    add("findPrevious", [this]() { findNext(false); });
    add("zoomIn", [this]() { zoomIn(); });
    add("zoomOut", [this]() { zoomOut(); });
    add("zoomReset", [this]() { zoomReset(); });
    add("addBookmark", [this]() { addBookmark(); });
    add("addToReadingList", [this]() { addToReadingList(); });
    add("toggleSidebar", [this]() { setSidebarVisible(!sidebarShown_); });
    add("toggleBookmarksBar", [this]() { setBookmarksBarVisible(!ctx_.settings.bookmarksBarVisible); });
    add("showHistory", [this]() { showHistoryDialog(); });
    add("showBookmarks", [this]() { showBookmarksDialog(); });
    add("showReadingList", [this]() { showReadingListDialog(); });
    add("showDownloads", [this]() { showDownloadsDialog(); });
    add("readerMode", [this]() { toggleReader(); });
    add("autofill", [this]() { autoFill(); });
    add("preferences", [this]() { showPreferences(); });
    add("share", [this]() { showShareMenu(); });
    add("home", [this]() { goHome(); });
    add("importCookies", [this]() { importCookiesFromFirefox(); });
    actions_["importCookies"]->setText(QStringLiteral("Import Cookies from Firefox…"));
    actions_["importCookies"]->setToolTip(QStringLiteral("Copy the cookies from your Firefox profile into GWB so you stay signed in"));

    quitAction_ = new QAction(QStringLiteral("Quit GWB"), this);
    quitAction_->setShortcut(QKeySequence::Quit);
    connect(quitAction_, &QAction::triggered, this, [this]() { close(); });

    // Actions that only live in the toolbar still need to be reachable by their shortcuts.
    for (auto& entry : actions_)
        addAction(entry.second);
    addAction(quitAction_);
}

void MainWindow::buildMenus()
{
    QMenuBar* bar = new QMenuBar(this);
    setMenuBar(bar);

    QMenu* file = bar->addMenu(QStringLiteral("&File"));
    file->addAction(actions_["newTab"]);
    file->addAction(actions_["newPrivateTab"]);
    file->addAction(actions_["closeTab"]);
    file->addAction(actions_["reopenTab"]);
    file->addSeparator();
    file->addAction(actions_["focusAddress"]);
    file->addSeparator();
    file->addAction(actions_["importCookies"]);
    file->addSeparator();
    file->addAction(quitAction_);

    QMenu* edit = bar->addMenu(QStringLiteral("&Edit"));
    edit->addAction(actions_["find"]);
    edit->addAction(actions_["findNext"]);
    edit->addAction(actions_["findPrevious"]);
    edit->addSeparator();
    edit->addAction(actions_["autofill"]);

    QMenu* view = bar->addMenu(QStringLiteral("&View"));
    view->addAction(actions_["toggleSidebar"]);
    view->addAction(actions_["toggleBookmarksBar"]);
    view->addSeparator();
    view->addAction(actions_["reload"]);
    view->addAction(actions_["hardReload"]);
    view->addAction(actions_["stop"]);
    view->addSeparator();
    view->addAction(actions_["zoomIn"]);
    view->addAction(actions_["zoomOut"]);
    view->addAction(actions_["zoomReset"]);
    view->addSeparator();
    view->addAction(actions_["readerMode"]);
    view->addSeparator();
    view->addAction(actions_["home"]);

    QMenu* historyMenu = bar->addMenu(QStringLiteral("&History"));
    historyMenu->addAction(actions_["showHistory"]);
    historyMenu->addAction(actions_["showReadingList"]);
    historyMenu->addSeparator();
    historyMenu->addAction(actions_["showDownloads"]);

    QMenu* bookmarksMenu = bar->addMenu(QStringLiteral("&Bookmarks"));
    bookmarksMenu->addAction(actions_["addBookmark"]);
    bookmarksMenu->addAction(actions_["addToReadingList"]);
    bookmarksMenu->addSeparator();
    bookmarksMenu->addAction(actions_["showBookmarks"]);

    QMenu* windowMenu = bar->addMenu(QStringLiteral("&Window"));
    windowMenu->addAction(actions_["nextTab"]);
    windowMenu->addAction(actions_["previousTab"]);
    windowMenu->addSeparator();
    QAction* minimize = windowMenu->addAction(QStringLiteral("Minimize"));
    connect(minimize, &QAction::triggered, this, [this]() { showMinimized(); });
    QAction* zoom = windowMenu->addAction(QStringLiteral("Zoom"));
    connect(zoom, &QAction::triggered, this, [this]() { isMaximized() ? showNormal() : showMaximized(); });

    QMenu* help = bar->addMenu(QStringLiteral("&Help"));
    QAction* about = help->addAction(QStringLiteral("About GWB"));
    connect(about, &QAction::triggered, this, [this]() { showAbout(); });
}

void MainWindow::buildChrome()
{
    auto* central = new QWidget(this);
    auto* root = new QVBoxLayout(central);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    setCentralWidget(central);

    chrome_ = new QWidget(central);
    chrome_->setObjectName("chrome");
    auto* chromeLayout = new QVBoxLayout(chrome_);
    chromeLayout->setContentsMargins(0, 0, 0, 0);
    chromeLayout->setSpacing(0);
    root->addWidget(chrome_);

    const QColor iconColor = iconColorFor(darkMode_);
    const QColor muted = mutedIconColorFor(darkMode_);

    // ---- Tab strip (hidden when only one tab is open) ----
    auto* tabRow = new QWidget(chrome_);
    tabRow->setObjectName("tabBarRow");
    tabRow->setFixedHeight(25);
    tabBarRow_ = tabRow;
    auto* tabRowLayout = new QHBoxLayout(tabRow);
    tabRowLayout->setContentsMargins(8, 1, 8, 0);
    tabRowLayout->setSpacing(4);
    tabBar_ = new QTabBar(tabRow);
    tabBar_->setExpanding(false);
    tabBar_->setDrawBase(false);
    tabBar_->setDocumentMode(true);
    tabBar_->setElideMode(Qt::ElideRight);
    tabBar_->setUsesScrollButtons(true);
    tabBar_->setMovable(false);
    tabBar_->setTabsClosable(false);
    tabBar_->setFocusPolicy(Qt::NoFocus);
    tabBar_->setContextMenuPolicy(Qt::CustomContextMenu);
    tabRowLayout->addWidget(tabBar_, 1);

    connect(tabBar_, &QTabBar::currentChanged, this, [this](int index) { selectTab(index); });
    connect(tabBar_, &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        int index = tabBar_->tabAt(pos);
        QMenu menu;
        menu.addAction(actions_["newTab"]);
        menu.addAction(actions_["newPrivateTab"]);
        if (index >= 0) {
            menu.addSeparator();
            Tab* tab = index < static_cast<int>(tabs_.size()) ? tabs_[static_cast<std::size_t>(index)].get() : nullptr;
            QAction* closeTabAction = menu.addAction(QStringLiteral("Close Tab"));
            connect(closeTabAction, &QAction::triggered, this, [this, tab]() {
                int idx = indexOfTab(tab);
                if (idx >= 0)
                    closeTab(idx);
            });
            QAction* closeOthers = menu.addAction(QStringLiteral("Close Other Tabs"));
            connect(closeOthers, &QAction::triggered, this, [this, tab]() {
                for (int i = static_cast<int>(tabs_.size()) - 1; i >= 0; --i) {
                    if (tabs_[static_cast<std::size_t>(i)].get() != tab)
                        closeTab(i);
                }
            });
        }
        menu.exec(tabBar_->mapToGlobal(pos));
    });

    // ---- Toolbar ----
    auto* toolbar = new QWidget(chrome_);
    toolbar->setObjectName("toolbar");
    auto* toolbarLayout = new QHBoxLayout(toolbar);
    toolbarLayout_ = toolbarLayout;
    toolbarLayout->setContentsMargins(8, 4, 8, 5);
    toolbarLayout->setSpacing(4);

    // The sidebar toggle is the open-book icon at the left of the bookmarks bar.
    sidebarButton_ = makeToolButton(IconKind::Book, muted, QStringLiteral("Show/Hide Sidebar"), true, 16);
    sidebarButton_->setObjectName(QStringLiteral("sidebarButton"));
    sidebarButton_->setFixedSize(22, 22);
    backButton_ = makeToolButton(IconKind::Back, iconColor, QStringLiteral("Back"), false, 16);
    forwardButton_ = makeToolButton(IconKind::Forward, iconColor, QStringLiteral("Forward"), false, 16);
    // Safari's conjoined glossy back/forward capsule.
    backButton_->setObjectName(QStringLiteral("backButton"));
    forwardButton_->setObjectName(QStringLiteral("forwardButton"));
    backButton_->setFixedSize(29, 24);
    forwardButton_->setFixedSize(29, 24);
    backButton_->setEnabled(false);
    forwardButton_->setEnabled(false);

    addressFrame_ = new QFrame(toolbar);
    addressFrame_->setObjectName("addressFrame");
    addressFrame_->setProperty("focused", false);
    addressFrame_->setFixedHeight(25);
    addressFrame_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    addressFrame_->setMinimumWidth(220);
    auto* addressLayout = new QHBoxLayout(addressFrame_);
    addressLayout->setContentsMargins(5, 1, 3, 1);
    addressLayout->setSpacing(2);
    securityIcon_ = new QLabel(addressFrame_);
    securityIcon_->setObjectName("addressIcon");
    securityIcon_->setFixedSize(16, 16);
    securityIcon_->setAlignment(Qt::AlignCenter);
    addressEdit_ = new QLineEdit(addressFrame_);
    addressEdit_->setObjectName("addressEdit");
    addressEdit_->setFrame(false);
    addressEdit_->setPlaceholderText(QStringLiteral("Search or enter website name"));
    addressEdit_->setClearButtonEnabled(false);
    addressEdit_->installEventFilter(this);
    popupButton_ = makeToolButton(IconKind::Warning, QColor(0xe0, 0x8a, 0x00), QStringLiteral("Pop-up blocked — click to show the blocked window in a new tab"), false, 14);
    popupButton_->setVisible(false);
    readerButton_ = makeToolButton(IconKind::Reader, iconColor, QStringLiteral("Show Reader"), true, 16);
    readerButton_->setVisible(false);
    shieldButton_ = makeToolButton(IconKind::Shield, iconColor, QStringLiteral("GWB Shield"), false, 16);
    shieldButton_->setObjectName(QStringLiteral("shieldButton"));
    shieldButton_->setFixedSize(21, 21);
    shieldButton_->setToolTip(QStringLiteral("GWB Shield — ad and tracker blocker"));
    addressLayout->addWidget(securityIcon_);
    addressLayout->addWidget(addressEdit_, 1);
    addressLayout->addWidget(popupButton_);
    addressLayout->addWidget(shieldButton_);
    addressLayout->addWidget(readerButton_);

    reloadButton_ = makeToolButton(IconKind::Reload, iconColor, QStringLiteral("Reload this page"), false, 15);
    shareButton_ = makeToolButton(IconKind::Share, muted, QStringLiteral("Share"), false, 15);
    downloadsButton_ = makeToolButton(IconKind::Download, muted, QStringLiteral("Show Downloads"), false, 15);
    newTabButton_ = makeToolButton(IconKind::Plus, iconColor, QStringLiteral("New Tab"), false, 15);
    reloadButton_->setObjectName(QStringLiteral("reloadButton"));
    shareButton_->setObjectName(QStringLiteral("shareButton"));
    downloadsButton_->setObjectName(QStringLiteral("downloadsButton"));
    newTabButton_->setObjectName(QStringLiteral("newTabButton"));
    reloadButton_->setFixedSize(27, 24);
    shareButton_->setFixedSize(23, 24);
    downloadsButton_->setFixedSize(23, 24);
    newTabButton_->setFixedSize(27, 24);

    // Google-style search field to the right of the address field (old Safari layout).
    searchFrame_ = new QFrame(toolbar);
    searchFrame_->setObjectName(QStringLiteral("searchFrame"));
    searchFrame_->setProperty("focused", false);
    searchFrame_->setFixedHeight(25);
    searchFrame_->setMinimumWidth(160);
    searchFrame_->setMaximumWidth(240);
    searchFrame_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto* searchLayout = new QHBoxLayout(searchFrame_);
    searchLayout->setContentsMargins(5, 1, 6, 1);
    searchLayout->setSpacing(3);
    searchButton_ = makeToolButton(IconKind::Search, muted, QStringLiteral("Search the web"), false, 13);
    searchButton_->setObjectName(QStringLiteral("searchButton"));
    searchButton_->setFixedSize(18, 18);
    searchEdit_ = new QLineEdit(searchFrame_);
    searchEdit_->setObjectName(QStringLiteral("searchEdit"));
    searchEdit_->setFrame(false);
    searchEdit_->setPlaceholderText(QString::fromStdString(searchEngineName(ctx_.settings.searchEngine)));
    searchEdit_->setClearButtonEnabled(false);
    searchEdit_->setToolTip(QStringLiteral("Search the web with %1").arg(QString::fromStdString(searchEngineName(ctx_.settings.searchEngine))));
    searchEdit_->installEventFilter(this);
    searchLayout->addWidget(searchButton_);
    searchLayout->addWidget(searchEdit_, 1);

    extensionButtonsLayout_ = new QHBoxLayout;
    extensionButtonsLayout_->setContentsMargins(0, 0, 0, 0);
    extensionButtonsLayout_->setSpacing(1);

    toolbarLayout->addWidget(backButton_);
    toolbarLayout->addWidget(forwardButton_);
    toolbarLayout->addWidget(reloadButton_);
    toolbarLayout->addWidget(newTabButton_);
    toolbarLayout->addWidget(addressFrame_, 1);
    toolbarLayout->addWidget(searchFrame_);
    toolbarLayout->addLayout(extensionButtonsLayout_);
    toolbarLayout->addWidget(shareButton_);
    toolbarLayout->addWidget(downloadsButton_);
    chromeLayout->addWidget(toolbar);

    connect(sidebarButton_, &QToolButton::clicked, this, [this]() { setSidebarVisible(sidebarButton_->isChecked()); });
    connect(backButton_, &QToolButton::clicked, this, [this]() { goBack(); });
    connect(forwardButton_, &QToolButton::clicked, this, [this]() { goForward(); });
    connect(reloadButton_, &QToolButton::clicked, this, [this]() {
        if (activeTab() && activeTab()->loading)
            stopLoading();
        else
            reloadPage(false);
    });
    connect(shareButton_, &QToolButton::clicked, this, [this]() { showShareMenu(); });
    connect(downloadsButton_, &QToolButton::clicked, this, [this]() { showDownloadsDialog(); });
    connect(newTabButton_, &QToolButton::clicked, this, [this]() { newTabAction(); });
    connect(popupButton_, &QToolButton::clicked, this, [this]() {
        Tab* tab = activeTab();
        if (!tab || tab->blockedPopup.empty())
            return;
        std::string url = tab->blockedPopup;
        tab->blockedPopup.clear();
        popupButton_->setVisible(false);
        openUrlInNewTab(url, true, tab->privateMode);
    });
    connect(shieldButton_, &QToolButton::clicked, this, [this]() { showBlockerPanel(); });
    connect(readerButton_, &QToolButton::clicked, this, [this]() { toggleReader(); });
    connect(addressEdit_, &QLineEdit::returnPressed, this, [this]() { onAddressEntered(); });
    connect(searchEdit_, &QLineEdit::returnPressed, this, [this]() { onSearchEntered(); });
    connect(searchButton_, &QToolButton::clicked, this, [this]() {
        searchEdit_->setFocus(Qt::ShortcutFocusReason);
        searchEdit_->selectAll();
    });

    // ---- Thin progress bar ----
    progressBar_ = new QProgressBar(chrome_);
    progressBar_->setObjectName("progressBar");
    progressBar_->setRange(0, 100);
    progressBar_->setTextVisible(false);
    progressBar_->setFixedHeight(3);
    progressBar_->setMaximumHeight(3);
    progressBar_->setVisible(false);
    chromeLayout->addWidget(progressBar_);

    // ---- Find bar ----
    findBar_ = new QWidget(chrome_);
    findBar_->setObjectName("findBar");
    auto* findLayout = new QHBoxLayout(findBar_);
    findLayout->setContentsMargins(10, 5, 10, 5);
    findLayout->setSpacing(4);
    findLayout->addStretch(1);
    findEdit_ = new QLineEdit(findBar_);
    findEdit_->setPlaceholderText(QStringLiteral("Find on Page"));
    findEdit_->setFixedWidth(240);
    findEdit_->setClearButtonEnabled(true);
    findEdit_->installEventFilter(this);
    findCount_ = new QLabel(QString(), findBar_);
    findCount_->setObjectName("findCount");
    findCount_->setAlignment(Qt::AlignCenter);
    auto* findPrevButton = makeToolButton(IconKind::Back, muted, QStringLiteral("Previous Match"), false, 15);
    auto* findNextButton = makeToolButton(IconKind::Forward, muted, QStringLiteral("Next Match"), false, 15);
    auto* findCloseButton = makeToolButton(IconKind::Close, muted, QStringLiteral("Close Find Bar"), false, 13);
    findLayout->addWidget(findEdit_);
    findLayout->addWidget(findCount_);
    findLayout->addWidget(findPrevButton);
    findLayout->addWidget(findNextButton);
    findLayout->addWidget(findCloseButton);
    findBar_->setVisible(false);
    chromeLayout->addWidget(findBar_);
    connect(findEdit_, &QLineEdit::textChanged, this, [this](const QString&) { findUpdate(); });
    connect(findEdit_, &QLineEdit::returnPressed, this, [this]() { findNext(true); });
    connect(findPrevButton, &QToolButton::clicked, this, [this]() { findNext(false); });
    connect(findNextButton, &QToolButton::clicked, this, [this]() { findNext(true); });
    connect(findCloseButton, &QToolButton::clicked, this, [this]() { findClose(); });

    // ---- Bookmarks bar ----
    bookmarksBar_ = new QWidget(chrome_);
    bookmarksBar_->setObjectName("bookmarksBar");
    bookmarksBar_->setFixedHeight(25);
    bookmarksBarLayout_ = new QHBoxLayout(bookmarksBar_);
    bookmarksBarLayout_->setContentsMargins(6, 1, 10, 1);
    bookmarksBarLayout_->setSpacing(1);
    chromeLayout->addWidget(bookmarksBar_);
    // The tab strip sits below the bookmarks bar and only appears with two or more tabs.
    chromeLayout->addWidget(tabBarRow_);
    tabBarRow_->setVisible(false);

    // ---- Content ----
    auto* body = new QWidget(central);
    bodyLayout_ = new QHBoxLayout(body);
    bodyLayout_->setContentsMargins(0, 0, 0, 0);
    bodyLayout_->setSpacing(0);

    auto* contentColumn = new QWidget(body);
    auto* contentLayout = new QVBoxLayout(contentColumn);
    contentLayout->setContentsMargins(0, 0, 0, 0);
    contentLayout->setSpacing(0);

    // Non-modal bar shown inside the active tab when its web content process stops responding.
    hangBar_ = new QWidget(contentColumn);
    hangBar_->setObjectName("hangBar");
    hangBar_->setFixedHeight(40);
    auto* hangLayout = new QHBoxLayout(hangBar_);
    hangLayout->setContentsMargins(12, 5, 10, 5);
    hangLayout->setSpacing(8);
    hangLabel_ = new QLabel(QStringLiteral("This page is not responding."), hangBar_);
    hangLabel_->setObjectName("hangLabel");
    hangWaitButton_ = new QPushButton(QStringLiteral("Wait"), hangBar_);
    hangWaitButton_->setObjectName("hangWaitButton");
    hangWaitButton_->setFocusPolicy(Qt::NoFocus);
    hangReloadButton_ = new QPushButton(QStringLiteral("Reload Page"), hangBar_);
    hangReloadButton_->setObjectName("hangReloadButton");
    hangReloadButton_->setFocusPolicy(Qt::NoFocus);
    hangLayout->addWidget(hangLabel_, 1);
    hangLayout->addWidget(hangWaitButton_);
    hangLayout->addWidget(hangReloadButton_);
    hangBar_->setVisible(false);
    connect(hangWaitButton_, &QPushButton::clicked, this, [this]() {
        Tab* tab = activeTab();
        if (!tab)
            return;
        tab->hangDismissed = true;
        tab->hangDismissedMs = util::nowMillis();
        updateHangBar();
    });
    connect(hangReloadButton_, &QPushButton::clicked, this, [this]() {
        Tab* tab = activeTab();
        if (!tab)
            return;
        int id = tab->id;
        QTimer::singleShot(0, this, [this, id]() {
            Tab* target = tabById(id);
            if (target)
                restartTabEngine(*target);
        });
    });
    contentLayout->addWidget(hangBar_);
    stack_ = new QStackedWidget(contentColumn);
    stack_->setObjectName("contentStack");
    contentLayout->addWidget(stack_, 1);
    bodyLayout_->addWidget(contentColumn, 1);
    root->addWidget(body, 1);
}

void MainWindow::buildSidebar()
{
    const QColor muted = mutedIconColorFor(darkMode_);
    sidebar_ = new QWidget();
    sidebar_->setObjectName("sidebar");
    sidebar_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
    sidebar_->setMinimumWidth(0);
    sidebar_->setMaximumWidth(0);
    sidebar_->setVisible(false);
    bodyLayout_->insertWidget(0, sidebar_);

    auto* layout = new QVBoxLayout(sidebar_);
    layout->setContentsMargins(10, 10, 10, 10);
    layout->setSpacing(8);

    sidebarTitle_ = new QLabel(QStringLiteral("Bookmarks"), sidebar_);
    sidebarTitle_->setObjectName("sidebarTitle");
    layout->addWidget(sidebarTitle_);

    auto* segments = new QWidget(sidebar_);
    segments->setObjectName("sidebarSegments");
    auto* segmentsLayout = new QHBoxLayout(segments);
    segmentsLayout->setContentsMargins(0, 0, 0, 0);
    segmentsLayout->setSpacing(2);
    sidebarBookmarksButton_ = new QToolButton(segments);
    sidebarBookmarksButton_->setText(QStringLiteral("Bookmarks"));
    sidebarBookmarksButton_->setCheckable(true);
    sidebarBookmarksButton_->setChecked(true);
    sidebarBookmarksButton_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    sidebarBookmarksButton_->setFocusPolicy(Qt::NoFocus);
    sidebarReadingButton_ = new QToolButton(segments);
    sidebarReadingButton_->setText(QStringLiteral("Reading List"));
    sidebarReadingButton_->setCheckable(true);
    sidebarReadingButton_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    sidebarReadingButton_->setFocusPolicy(Qt::NoFocus);
    segmentsLayout->addWidget(sidebarBookmarksButton_);
    segmentsLayout->addWidget(sidebarReadingButton_);
    layout->addWidget(segments);

    sidebarSearch_ = new QLineEdit(sidebar_);
    sidebarSearch_->setObjectName("sidebarSearch");
    sidebarSearch_->setPlaceholderText(QStringLiteral("Search Bookmarks"));
    sidebarSearch_->setClearButtonEnabled(true);
    layout->addWidget(sidebarSearch_);

    sidebarList_ = new QListWidget(sidebar_);
    sidebarList_->setObjectName("sidebarList");
    sidebarList_->setContextMenuPolicy(Qt::CustomContextMenu);
    layout->addWidget(sidebarList_, 1);

    sidebarAnimation_ = new QPropertyAnimation(sidebar_, "maximumWidth", this);
    sidebarAnimation_->setDuration(170);
    sidebarAnimation_->setEasingCurve(QEasingCurve::OutCubic);
    connect(sidebarAnimation_, &QPropertyAnimation::finished, this, [this]() {
        if (!sidebarShown_)
            sidebar_->setVisible(false);
    });

    connect(sidebarBookmarksButton_, &QToolButton::clicked, this, [this]() {
        sidebarMode_ = 0;
        sidebarBookmarksButton_->setChecked(true);
        sidebarReadingButton_->setChecked(false);
        sidebarSearch_->setPlaceholderText(QStringLiteral("Search Bookmarks"));
        sidebarSearch_->clear();
        refreshSidebar();
    });
    connect(sidebarReadingButton_, &QToolButton::clicked, this, [this]() {
        sidebarMode_ = 1;
        sidebarBookmarksButton_->setChecked(false);
        sidebarReadingButton_->setChecked(true);
        sidebarSearch_->setPlaceholderText(QStringLiteral("Search Reading List"));
        sidebarSearch_->clear();
        refreshSidebar();
    });
    connect(sidebarSearch_, &QLineEdit::textChanged, this, [this](const QString&) { refreshSidebar(); });
    auto openSidebarItem = [this](QListWidgetItem* item) {
        if (!item)
            return;
        std::string url = item->data(Qt::UserRole + 2).toString().toStdString();
        if (!url.empty())
            openUrlInCurrentTab(url);
    };
    connect(sidebarList_, &QListWidget::itemDoubleClicked, this, [openSidebarItem](QListWidgetItem* item) { openSidebarItem(item); });
    connect(sidebarList_, &QListWidget::itemActivated, this, [openSidebarItem](QListWidgetItem* item) { openSidebarItem(item); });
    connect(sidebarList_, &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        QListWidgetItem* item = sidebarList_->itemAt(pos);
        if (!item)
            return;
        std::string kind = item->data(Qt::UserRole).toString().toStdString();
        std::string id = item->data(Qt::UserRole + 1).toString().toStdString();
        std::string url = item->data(Qt::UserRole + 2).toString().toStdString();
        if (url.empty())
            return;
        QMenu menu;
        QAction* open = menu.addAction(QStringLiteral("Open"));
        QAction* openNew = menu.addAction(QStringLiteral("Open in New Tab"));
        menu.addSeparator();
        QAction* toggle = nullptr;
        if (kind == "reading") {
            const ReadingItem* entry = ctx_.bookmarks.readingItem(id);
            toggle = menu.addAction(entry && entry->read ? QStringLiteral("Mark as Unread") : QStringLiteral("Mark as Read"));
        }
        QAction* remove = menu.addAction(QStringLiteral("Remove"));
        QAction* chosen = menu.exec(sidebarList_->mapToGlobal(pos));
        if (!chosen)
            return;
        if (chosen == open)
            openUrlInCurrentTab(url);
        else if (chosen == openNew)
            openUrlInNewTab(url, true, activeTab() && activeTab()->privateMode);
        else if (chosen == remove) {
            if (kind == "bookmark") {
                ctx_.bookmarks.removeBookmark(id);
            } else if (kind == "reading") {
                ctx_.bookmarks.removeFromReadingList(id);
            }
            ctx_.bookmarks.save();
            refreshSidebar();
            refreshBookmarksBar();
        } else if (chosen == toggle) {
            const ReadingItem* entry = ctx_.bookmarks.readingItem(id);
            if (entry) {
                ctx_.bookmarks.setReadingItemRead(id, !entry->read);
                ctx_.bookmarks.save();
                refreshSidebar();
            }
        }
    });
    (void)muted;
}

void MainWindow::buildStatusBar()
{
    auto* bar = new QStatusBar(this);
    bar->setSizeGripEnabled(false);
    setStatusBar(bar);
    statusLink_ = new QLabel(bar);
    statusLink_->setObjectName("statusLink");
    statusLink_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    statusMessage_ = new QLabel(bar);
    statusMessage_->setObjectName("statusMessage");
    bar->addWidget(statusLink_, 1);
    bar->addPermanentWidget(statusMessage_);
    bar->setFixedHeight(20);
    statusTimer_ = new QTimer(this);
    statusTimer_->setSingleShot(true);
    connect(statusTimer_, &QTimer::timeout, this, [this]() {
        statusMessage_->clear();
        updateStatusBar();
    });
    // Old Safari has no permanent status bar: it only appears while hovering a link or showing a
    // short message.
    bar->setVisible(false);
}

void MainWindow::applyTheme()
{
    setStyleSheet(theme::buildStyleSheet(darkMode_, false));
    const QColor iconColor = iconColorFor(darkMode_);
    const QColor muted = mutedIconColorFor(darkMode_);

    auto setIcon = [](QToolButton* button, IconKind kind, const QColor& color, int size) {
        if (button) {
            button->setIcon(QIcon(iconPixmap(kind, size, color)));
            button->setIconSize(QSize(size, size));
        }
    };
    setIcon(sidebarButton_, IconKind::Book, muted, 16);
    setIcon(searchButton_, IconKind::Search, muted, 13);
    setIcon(backButton_, IconKind::Back, iconColor, 20);
    setIcon(forwardButton_, IconKind::Forward, iconColor, 20);
    setIcon(reloadButton_, IconKind::Reload, iconColor, 20);
    setIcon(shareButton_, IconKind::Share, iconColor, 20);
    setIcon(downloadsButton_, IconKind::Download, iconColor, 20);
    setIcon(newTabButton_, IconKind::Plus, iconColor, 20);
    setIcon(tabNewButton_, IconKind::Plus, iconColor, 16);
    setIcon(shieldButton_, IconKind::Shield, iconColor, 16);
    setIcon(readerButton_, IconKind::Reader, iconColor, 18);

    // Find bar buttons
    if (findBar_) {
        for (QToolButton* button : findBar_->findChildren<QToolButton*>()) {
            IconKind kind = IconKind::Close;
            int size = 15;
            if (button->toolTip().contains("Previous")) {
                kind = IconKind::Back;
                size = 15;
            } else if (button->toolTip().contains("Next")) {
                kind = IconKind::Forward;
                size = 15;
            } else {
                kind = IconKind::Close;
                size = 13;
            }
            button->setIcon(QIcon(iconPixmap(kind, size, muted)));
            button->setIconSize(QSize(size, size));
        }
    }
    updateSecurityIcon();
    refreshBookmarksBar();
    refreshSidebar();
    // Tab icons/close buttons use theme colours too.
    for (auto& tab : tabs_)
        updateTabUi(*tab);
}

// =============================================================================================
// Tabs
// =============================================================================================

Tab* MainWindow::activeTab() const
{
    if (activeIndex_ < 0 || activeIndex_ >= static_cast<int>(tabs_.size()))
        return nullptr;
    return tabs_[static_cast<std::size_t>(activeIndex_)].get();
}

Tab* MainWindow::tabById(int id) const
{
    for (const auto& tab : tabs_) {
        if (tab->id == id)
            return tab.get();
    }
    return nullptr;
}

int MainWindow::indexOfTab(const Tab* tab) const
{
    for (std::size_t i = 0; i < tabs_.size(); ++i) {
        if (tabs_[i].get() == tab)
            return static_cast<int>(i);
    }
    return -1;
}

QString MainWindow::tabDisplayTitle(const Tab& tab) const
{
    if (isStartPageUrl(tab.url))
        return QStringLiteral("Start Page");
    if (!tab.title.empty())
        return QString::fromStdString(tab.title);
    std::string url = !tab.url.empty() ? tab.url : tab.pendingUrl;
    if (!url.empty()) {
        std::string host = hostFromUrl(url);
        if (!host.empty())
            return QString::fromStdString(host);
        return QString::fromStdString(urlWithoutScheme(url));
    }
    return QStringLiteral("New Tab");
}

Tab* MainWindow::createTab(const std::string& inputUrl, bool foreground, bool privateMode, int insertIndex)
{
    auto tab = std::make_unique<Tab>();
    tab->id = nextTabId_++;
    tab->privateMode = privateMode;
    tab->zoom = ctx_.settings.defaultZoom;

    auto* host = new WebViewHost(stack_);
    tab->host = host;

    EngineOptions options = engineOptionsFor(privateMode);
    host->setEngine(createBrowserEngine(options));

    stack_->addWidget(host);

    Tab* raw = tab.get();
    if (insertIndex >= 0 && insertIndex <= static_cast<int>(tabs_.size()))
        tabs_.insert(tabs_.begin() + insertIndex, std::move(tab));
    else
        tabs_.push_back(std::move(tab));

    setupEngineForTab(*raw);

    int barIndex = indexOfTab(raw);
    tabBar_->blockSignals(true);
    tabBar_->insertTab(barIndex, QString());
    tabBar_->blockSignals(false);
    updateTabBarVisibility();
    updateTabUi(*raw);

    if (foreground) {
        activeIndex_ = -1; // force a full refresh even if the index did not change
        selectTab(barIndex);
    } else if (activeIndex_ < 0) {
        selectTab(barIndex);
    }

    if (inputUrl.empty() || isStartPageUrl(inputUrl))
        loadStartPage(*raw);
    else
        navigateTab(*raw, inputUrl);
    if (ctx_.extensionRuntime)
        ctx_.extensionRuntime->tabEvent("tabs.onCreated", raw->id, Json::object(), tabJson(*raw));
    saveSessionState();
    return raw;
}

void MainWindow::closeTab(int index)
{
    if (index < 0 || index >= static_cast<int>(tabs_.size()))
        return;
    closeActionPopup();
    closeBlockerPanel();
    Tab* tab = tabs_[static_cast<std::size_t>(index)].get();
    bool wasActive = index == activeIndex_;

    clearTabExtensionContexts(*tab);
    if (ctx_.extensionRuntime) {
        Json info = tabJson(*tab);
        ctx_.extensionRuntime->tabRemoved(tab->id, info);
    }
    if (!tab->privateMode && !tab->url.empty())
        closedTabs_.push_back({ tab->url, tab->title, false });
    if (closedTabs_.size() > 20)
        closedTabs_.erase(closedTabs_.begin());

    // Destroy the engine before the tab record goes away.
    tab->host->hide();
    stack_->removeWidget(tab->host);
    delete tab->host;
    tab->host = nullptr;

    tabBar_->blockSignals(true);
    tabBar_->removeTab(index);
    tabBar_->blockSignals(false);
    tabs_.erase(tabs_.begin() + index);
    updateTabBarVisibility();

    if (tabs_.empty()) {
        activeIndex_ = -1;
        saveSessionState();
        createTab(kStartPageUrl, true, false);
        return;
    }
    if (wasActive) {
        int newIndex = std::min(index, static_cast<int>(tabs_.size()) - 1);
        activeIndex_ = -1;
        selectTab(newIndex);
    } else {
        if (index < activeIndex_)
            --activeIndex_;
        tabBar_->blockSignals(true);
        tabBar_->setCurrentIndex(activeIndex_);
        tabBar_->blockSignals(false);
        saveSessionState();
    }
}

void MainWindow::selectTab(int index)
{
    if (index < 0 || index >= static_cast<int>(tabs_.size()))
        return;
    int previousIndex = activeIndex_;
    if (index != activeIndex_)
        closeActionPopup();
    activeIndex_ = index;
    Tab* tab = activeTab();
    tabBar_->blockSignals(true);
    tabBar_->setCurrentIndex(index);
    tabBar_->blockSignals(false);
    stack_->setCurrentWidget(tab->host);
    updateAddressDisplay();
    updateSecurityIcon();
    updateReaderButton();
    updateNavButtons();
    updateProgress();
    refreshChrome();
    updateHangBar();
    updateWindowTitle();
    if (findBar_->isVisible() && !findEdit_->text().isEmpty())
        runFind(findEdit_->text().toStdString(), true);
    if (activeIndex_ >= 0 && tab->host->isVisible()) {
        tab->host->setFocus();
        tab->host->engine()->setFocus();
    }
    if (ctx_.extensionRuntime && index != previousIndex)
        ctx_.extensionRuntime->tabEvent("tabs.onActivated", tab->id, Json::object(), tabJson(*tab));
    saveSessionState();
}

std::string MainWindow::buildStartPageHtml(const Tab& tab)
{
    page_scripts::StartPageData data;
    data.privateMode = tab.privateMode;
    data.searchEngine = ctx_.settings.searchEngine;
    data.platform = ctx_.platformName();
    data.topSites = ctx_.historyFor(tab.privateMode).topSites(12);
    data.bookmarksBar = ctx_.bookmarks.bookmarksIn(BookmarkStore::kBookmarksBarId);
    for (const auto& action : shortcutActions())
        data.shortcutDisplay[action.id] = displayShortcut(ctx_.settings.shortcutFor(action.id), ctx_.platformName());
    if (ctx_.settings.enableExtensions && ctx_.extensions) {
        std::size_t enabled = ctx_.extensions->enabledCount();
        if (enabled == 1)
            data.extensionSummary = "1 extension enabled";
        else if (enabled > 1)
            data.extensionSummary = std::to_string(enabled) + " extensions enabled";
    }
    return page_scripts::startPageHtml(data);
}

void MainWindow::loadStartPage(Tab& tab)
{
    tab.url = kStartPageUrl;
    tab.pendingUrl.clear();
    tab.title = "Start Page";
    tab.readerAvailable = false;
    tab.readerActive = false;
    tab.findInstalled = false;
    tab.blockedPopup.clear();
    tab.canGoBack = false;
    tab.canGoForward = false;

    tab.host->engine()->loadUrl("safari-start://start");
    if (&tab == activeTab()) {
        updateAddressDisplay();
        updateSecurityIcon();
        updateReaderButton();
        refreshChrome();
        updateWindowTitle();
    }
}

void MainWindow::navigateTab(Tab& tab, const std::string& url)
{
    if (url.empty())
        return;
    if (isStartPageUrl(url)) {
        loadStartPage(tab);
        updateTabUi(tab);
        return;
    }
    tab.pendingUrl = url;
    tab.blockedPopup.clear();
    tab.readerAvailable = false;
    tab.readerActive = false;
    tab.findInstalled = false;
    tab.host->engine()->loadUrl(url);
    if (&tab == activeTab()) {
        updateAddressDisplay();
        updateSecurityIcon();
        updateReaderButton();
        refreshChrome();
    }
}

void MainWindow::openUrlInNewTab(const std::string& url, bool foreground, bool privateMode)
{
    createTab(url, foreground, privateMode);
}

void MainWindow::openUrlInCurrentTab(const std::string& url)
{
    Tab* tab = activeTab();
    if (!tab) {
        createTab(url, true, false);
        return;
    }
    if (tab->privateMode && !isWebUrl(url) && !isStartPageUrl(url))
        return;
    navigateTab(*tab, url);
    tab->host->setFocus();
}

void MainWindow::saveSessionState()
{
    if (restoringSession_)
        return;
    if (!ctx_.settings.restoreSession) {
        ctx_.session.clear();
        return;
    }
    std::vector<SessionTab> saved;
    int activeIndex = 0;
    for (std::size_t i = 0; i < tabs_.size(); ++i) {
        const Tab& tab = *tabs_[i];
        if (tab.privateMode)
            continue;
        std::string url = tab.url;
        if (url.empty() || url == "about:blank")
            url = tab.pendingUrl;
        if (url.empty())
            continue;
        SessionTab entry;
        entry.url = isStartPageUrl(url) ? std::string(kStartPageUrl) : url;
        entry.title = tab.title;
        entry.privateMode = false;
        saved.push_back(entry);
        if (static_cast<int>(i) == activeIndex_)
            activeIndex = static_cast<int>(saved.size()) - 1;
    }
    if (saved.empty())
        return;
    ctx_.session.save(saved, activeIndex);
}

void MainWindow::reopenClosedTab()
{
    if (closedTabs_.empty()) {
        showStatus(QStringLiteral("No recently closed tabs"));
        return;
    }
    ClosedTabInfo info = closedTabs_.back();
    closedTabs_.pop_back();
    createTab(info.url.empty() ? std::string(kStartPageUrl) : info.url, true, false);
}

void MainWindow::updateTabUi(Tab& tab)
{
    int index = indexOfTab(&tab);
    if (index < 0)
        return;
    tabBar_->setTabText(index, tabDisplayTitle(tab));
    QString title = QString::fromStdString(tab.title.empty() ? tab.url : tab.title);
    QPixmap favicon;
    if (isStartPageUrl(tab.url))
        favicon = iconPixmap(IconKind::Home, 16, mutedIconColorFor(darkMode_));
    else
        favicon = faviconPixmap(QString::fromStdString(tab.faviconPath), QString::fromStdString(tab.title), QString::fromStdString(tab.url), 16);
    tabBar_->setTabIcon(index, QIcon(favicon));
    QString tip = QString::fromStdString(tab.title.empty() ? tab.url : tab.title + "\n" + tab.url);
    if (tab.privateMode)
        tip += QStringLiteral("\nPrivate Browsing");
    tabBar_->setTabToolTip(index, tip);
    if (!tabBar_->tabButton(index, QTabBar::RightSide)) {
        QColor closeColor = (darkMode_ || tab.privateMode) ? QColor(0xc8, 0xc8, 0xd0) : QColor(0x50, 0x50, 0x56);
        auto* close = new QToolButton();
        close->setIcon(QIcon(iconPixmap(IconKind::Close, 10, closeColor)));
        close->setIconSize(QSize(10, 10));
        close->setFixedSize(20, 20);
        close->setAutoRaise(true);
        close->setToolTip(QStringLiteral("Close Tab"));
        close->setFocusPolicy(Qt::NoFocus);
        close->setStyleSheet(QStringLiteral("QToolButton{border:none;border-radius:5px;padding:0;} QToolButton:hover{background:rgba(128,128,128,0.30);}"));
        Tab* raw = &tab;
        connect(close, &QToolButton::clicked, this, [this, raw]() {
            // Close on the next event-loop turn: deleting the tab (and this button) while its
            // click handler is still on the stack can crash Qt and fires engine callbacks late.
            QTimer::singleShot(0, this, [this, raw]() {
                int idx = indexOfTab(raw);
                if (idx >= 0)
                    closeTab(idx);
            });
        });
        tabBar_->setTabButton(index, QTabBar::RightSide, close);
    }
    if (&tab == activeTab())
        updateWindowTitle();
}

void MainWindow::updateWindowTitle()
{
    Tab* tab = activeTab();
    QString title = tab ? tabDisplayTitle(*tab) : QString::fromLatin1(kAppName);
    if (tab && tab->loading && tab->title.empty() && isStartPageUrl(tab->url))
        title = QStringLiteral("Start Page");
    QString suffix = (tab && tab->privateMode) ? QStringLiteral("Private Browsing") : QString::fromLatin1(kAppName);
    setWindowTitle(title + QStringLiteral(" — ") + suffix);
}

void MainWindow::updateNavButtons()
{
    Tab* tab = activeTab();
    bool back = tab && tab->canGoBack;
    bool forward = tab && tab->canGoForward;
    backButton_->setEnabled(back);
    forwardButton_->setEnabled(forward);
    if (actions_.count("back"))
        actions_["back"]->setEnabled(back);
    if (actions_.count("forward"))
        actions_["forward"]->setEnabled(forward);
}

void MainWindow::updateProgress()
{
    Tab* tab = activeTab();
    if (tab && tab->loading) {
        progressBar_->setValue(std::max(0, std::min(100, static_cast<int>(tab->progress * 100.0))));
        progressBar_->setVisible(true);
    } else {
        progressBar_->setVisible(false);
    }
}

void MainWindow::updateReaderButton()
{
    Tab* tab = activeTab();
    bool show = tab && tab->readerAvailable;
    readerButton_->setVisible(show);
    readerButton_->setChecked(tab && tab->readerActive);
    readerButton_->setToolTip(tab && tab->readerActive ? QStringLiteral("Hide Reader") : QStringLiteral("Show Reader"));
}

void MainWindow::refreshChrome()
{
    Tab* tab = activeTab();
    backButton_->setEnabled(tab && tab->canGoBack);
    forwardButton_->setEnabled(tab && tab->canGoForward);
    if (actions_.count("back"))
        actions_["back"]->setEnabled(tab && tab->canGoBack);
    if (actions_.count("forward"))
        actions_["forward"]->setEnabled(tab && tab->canGoForward);
    const QColor iconColor = iconColorFor(darkMode_);
    if (tab && tab->loading) {
        reloadButton_->setIcon(QIcon(iconPixmap(IconKind::Stop, 20, iconColor)));
        reloadButton_->setToolTip(QStringLiteral("Stop loading this page"));
    } else {
        reloadButton_->setIcon(QIcon(iconPixmap(IconKind::Reload, 20, iconColor)));
        reloadButton_->setToolTip(QStringLiteral("Reload this page"));
    }
    popupButton_->setVisible(tab && !tab->blockedPopup.empty());
    if (shieldButton_) {
        std::string pageUrl = tab ? (!tab->pendingUrl.empty() ? tab->pendingUrl : tab->url) : std::string();
        std::string host = isWebUrl(pageUrl) ? hostFromUrl(pageUrl) : std::string();
        bool shieldOn = ctx_.settings.enableContentBlocker;
        bool allowed = !host.empty() && ctx_.settings.isBlockerAllowed(host);
        QColor shieldColor = (!shieldOn || allowed) ? mutedIconColorFor(darkMode_) : QColor(0x2f, 0x9e, 0x44);
        shieldButton_->setIcon(QIcon(iconPixmap(IconKind::Shield, 16, shieldColor)));
        QString tip;
        if (!shieldOn)
            tip = QStringLiteral("GWB Shield is turned off");
        else if (!host.empty()) {
            tip = QStringLiteral("GWB Shield — blocking is %1 for %2")
                .arg(allowed ? QStringLiteral("off") : QStringLiteral("on"), QString::fromStdString(host));
        } else {
            tip = QStringLiteral("GWB Shield — ad and tracker blocker");
        }
        shieldButton_->setToolTip(tip);
    }
    sidebarButton_->setChecked(sidebarShown_);
    updateProgress();
    updateReaderButton();
    updateHangBar();
}

// =============================================================================================
// Engine callbacks
// =============================================================================================

EngineOptions MainWindow::engineOptionsFor(bool privateMode, bool extensionHost) const
{
    EngineOptions options;
    options.privateMode = extensionHost ? false : privateMode;
    options.javaScript = extensionHost ? true : ctx_.settings.enableJavaScript;
    options.blockPopups = extensionHost ? true : ctx_.settings.blockPopups;
    options.blockCrossSiteTracking = extensionHost ? false : ctx_.settings.blockCrossSiteTracking;
    options.dataDirectory = (extensionHost || !privateMode) ? ctx_.paths.profileDir : ctx_.paths.privateProfileDir;
    options.contentBlockerJson = (!extensionHost && ctx_.settings.enableContentBlocker) ? ctx_.combinedContentBlockerJson() : "";
    options.userAgent = ctx_.settings.userAgent;
    return options;
}

void MainWindow::setupEngineForTab(Tab& tab)
{
    BrowserEngine* engine = tab.host->engine();
    if (!engine)
        return;
    Tab* t = &tab;
    tab.lastPongMs = util::nowMillis();
    tab.pendingPing = false;
    tab.hangSinceMs = 0;
    EngineCallbacks cb;

    cb.onLoadStarted = [this, t]() { onTabLoadStarted(*t); };
    cb.onProgress = [this, t](double progress) {
        t->progress = progress;
        if (t == activeTab())
            updateProgress();
    };
    cb.onUrlChanged = [this, t](const std::string& url) {
        if (url.empty())
            return;
        if (url == "about:blank" && !t->pendingUrl.empty())
            return; // transient URI while a navigation starts
        std::string normalized = isStartPageUrl(url) ? std::string(kStartPageUrl) : url;
        if (schemeFromUrl(url) == kStartScheme)
            normalized = kStartPageUrl; // the Start Page is served as safari-start://start
        if (url == "about:blank" && t->pendingUrl.empty() && t->url.empty())
            return;
        t->url = normalized;
        t->pendingUrl.clear();
        if (t == activeTab()) {
            updateAddressDisplay();
            updateSecurityIcon();
        }
    };
    cb.onTitleChanged = [this, t](const std::string& title) { onTabTitleChanged(*t, title); };
    cb.onLoadingChanged = [this, t](bool loading) {
        t->loading = loading;
        if (t == activeTab()) {
            refreshChrome();
            updateWindowTitle();
        }
    };
    cb.onNavigationStateChanged = [this, t](bool canBack, bool canForward) {
        t->canGoBack = canBack;
        t->canGoForward = canForward;
        if (t == activeTab())
            updateNavButtons();
    };
    cb.onHoverLink = [this](const std::string& link) { setHoverLink(QString::fromStdString(link)); };
    cb.onFaviconChanged = [this, t](const std::string& path) {
        if (path == t->faviconPath)
            return;
        t->faviconPath = path;
        updateTabUi(*t);
    };
    cb.onLoadFinished = [this, t](bool ok, const std::string& error) { onTabLoadFinished(*t, ok, error); };
    cb.onNewTabRequested = [this, t](const std::string& url, bool, bool foreground) {
        if (url.empty())
            return;
        createTab(url, foreground, t->privateMode);
    };
    cb.onPopupBlocked = [this, t](const std::string& url) { onPopupBlocked(*t, url); };
    cb.onNavigationPolicy = [this](const std::string& url, bool isMainFrame, bool userGesture) {
        return handleNavigationPolicy(url, isMainFrame, userGesture);
    };
    cb.onDownloadRequested = [this](const std::string& url, const std::string& filename, const std::string& mime) {
        return handleDownloadRequested(url, filename, mime);
    };
    cb.onDownloadProgress = [this](const std::string& url, const std::string& path, long long received, long long total, bool finished, bool ok, const std::string& error) {
        handleDownloadProgress(url, path, received, total, finished, ok, error);
    };
    cb.onScriptMessage = [this](const std::string& message, bool) { return handleExtensionMessage(message); };
    cb.onScriptDialog = [this](const ScriptDialogRequest& request, bool& accepted, std::string& response) {
        return handleScriptDialog(request, accepted, response);
    };
    cb.onSchemeRequest = [this, engine](const std::string& url, std::string& mime, std::string& body) {
        return serveExtensionUrl(url, mime, body, engine);
    };
    cb.onProcessTerminated = [this, t](const std::string& reason) {
        // Never block the UI with a modal dialog. Restart the tab engine asynchronously, with a
        // crash-loop guard so a page that always crashes cannot spin forever.
        if (!t || !t->host || !t->host->engine())
            return;
        t->loading = false;
        t->pendingPing = false;
        long long now = util::nowMillis();
        if (now - t->lastCrashMs > 20000) {
            t->crashCount = 0;
            t->crashLoop = false;
        }
        t->lastCrashMs = now;
        t->crashCount++;
        if (t->crashCount <= 2) {
            showStatus(QString::fromStdString(reason) + QStringLiteral(" — restoring the page"), 5000);
            int id = t->id;
            QTimer::singleShot(0, this, [this, id]() {
                Tab* target = tabById(id);
                if (target)
                    restartTabEngine(*target);
            });
        } else {
            t->unresponsive = true;
            t->crashLoop = true;
            t->hangDismissed = false;
            t->hangSinceMs = now;
            showStatus(QStringLiteral("This page stopped working several times. Choose Reload Page to try again."), 8000);
            if (t == activeTab()) {
                refreshChrome();
                updateHangBar();
            }
        }
    };
    cb.onKeyEvent = [this](const std::string& eventSpec, const std::string& text) { return handleKeyInput(eventSpec, text); };
    cb.onPageFocused = [this, t]() {
        if (t == activeTab() && t->host)
            t->host->setFocus();
    };
    engine->setCallbacks(std::move(cb));
}

void MainWindow::restartTabEngine(Tab& tab)
{
    if (!tab.host)
        return;
    std::string target = !tab.pendingUrl.empty() ? tab.pendingUrl : tab.url;
    if (target.empty())
        target = kStartPageUrl;

    clearTabExtensionContexts(tab);
    BrowserEngine* oldEngine = tab.host->engine();
    if (oldEngine)
        oldEngine->setCallbacks({});
    // Destroy the old engine (and its hung web process / native view) before creating the new one.
    tab.host->setEngine(nullptr);

    tab.loading = false;
    tab.progress = 0.0;
    tab.unresponsive = false;
    tab.crashLoop = false;
    tab.hangDismissed = false;
    tab.hangSinceMs = 0;
    tab.pendingPing = false;
    tab.lastPongMs = util::nowMillis();
    tab.findInstalled = false;
    tab.readerActive = false;
    tab.readerAvailable = false;
    tab.blockedPopup.clear();

    tab.host->setEngine(createBrowserEngine(engineOptionsFor(tab.privateMode)));
    if (!tab.host->engine()) {
        showStatus(QStringLiteral("Could not restart the WebKit engine for this tab"), 6000);
        return;
    }
    setupEngineForTab(tab);
    tab.host->engine()->setZoom(tab.zoom);
    updateTabUi(tab);
    if (&tab == activeTab()) {
        refreshChrome();
        updateHangBar();
        updateAddressDisplay();
        updateSecurityIcon();
        updateReaderButton();
    }
    if (isStartPageUrl(target))
        loadStartPage(tab);
    else
        navigateTab(tab, target);
    saveSessionState();
}

void MainWindow::updateHangBar()
{
    if (!hangBar_)
        return;
    Tab* tab = activeTab();
    bool show = tab && tab->unresponsive && !tab->hangDismissed;
    if (show && hangLabel_) {
        hangLabel_->setText(tab->crashLoop
            ? QStringLiteral("This page stopped working several times.")
            : QStringLiteral("This page is not responding."));
    }
    hangBar_->setVisible(show);
}

void MainWindow::checkTabResponsiveness()
{
    const long long now = util::nowMillis();
    const long long kPingIntervalMs = 2000;
    const long long kPingTimeoutMs = 12000;
    const long long kDismissMs = 15000;
    const long long kBackgroundRestartMs = 45000;
    std::vector<int> restartIds;
    bool activeVisualChanged = false;

    for (auto& tabPtr : tabs_) {
        Tab& tab = *tabPtr;
        if (!tab.host || !tab.host->engine())
            continue;
        BrowserEngine* engine = tab.host->engine();

        if (tab.crashLoop) {
            // Keep the crash-loop bar until the user reloads or navigates; just honour Wait.
            if (tab.hangDismissed && now - tab.hangDismissedMs >= kDismissMs) {
                tab.hangDismissed = false;
                activeVisualChanged = activeVisualChanged || (&tab == activeTab());
            }
            continue;
        }

        if (isStartPageUrl(tab.url) && !tab.loading) {
            if (tab.unresponsive) {
                tab.unresponsive = false;
                tab.hangDismissed = false;
                tab.crashLoop = false;
                activeVisualChanged = activeVisualChanged || (&tab == activeTab());
            }
            tab.hangSinceMs = 0;
            tab.pendingPing = false;
            tab.lastPongMs = now;
            continue;
        }

        bool responsive = true;
        bool native = engine->supportsNativeResponsiveness();
        bool nativeDebouncing = false;
        if (native) {
            responsive = engine->isResponsive();
            if (!responsive) {
                if (tab.hangSinceMs == 0)
                    tab.hangSinceMs = now;
                if (now - tab.hangSinceMs < 2000) {
                    responsive = true; // debounce short stalls without losing hangSinceMs
                    nativeDebouncing = true;
                }
            }
        } else {
            if (tab.loading) {
                // Do not flag a page as hung while it is still loading.
                tab.pendingPing = false;
                tab.lastPongMs = now;
                tab.hangSinceMs = 0;
                if (tab.unresponsive) {
                    tab.unresponsive = false;
                    tab.hangDismissed = false;
                    tab.crashLoop = false;
                    activeVisualChanged = activeVisualChanged || (&tab == activeTab());
                }
                continue;
            }
            if (!tab.pendingPing && now - tab.lastPongMs >= kPingIntervalMs) {
                tab.pendingPing = true;
                tab.pingSentMs = now;
                int id = tab.id;
                // The callback only runs when the page's main thread is able to answer.
                engine->evaluateJavaScript("(function(){return 1;})()", [this, id, engine](const std::string&, const std::string&) {
                    Tab* t = tabById(id);
                    if (!t || !t->host || t->host->engine() != engine)
                        return;
                    if (t->crashLoop) {
                        t->pendingPing = false;
                        return;
                    }
                    t->pendingPing = false;
                    t->lastPongMs = util::nowMillis();
                    t->hangSinceMs = 0;
                    if (t->unresponsive) {
                        t->unresponsive = false;
                        t->hangDismissed = false;
                        t->crashLoop = false;
                        if (t == activeTab()) {
                            refreshChrome();
                            updateHangBar();
                        }
                    }
                });
            }
            if (tab.pendingPing && now - tab.pingSentMs >= kPingTimeoutMs)
                responsive = false;
        }

        if (!responsive) {
            if (tab.hangSinceMs == 0)
                tab.hangSinceMs = now;
            if (!tab.unresponsive) {
                tab.unresponsive = true;
                activeVisualChanged = activeVisualChanged || (&tab == activeTab());
            }
            if (tab.hangDismissed && now - tab.hangDismissedMs >= kDismissMs)
                tab.hangDismissed = false;
            // Restore background tabs that stay hung; active tabs show the non-modal hang bar.
            if (&tab != activeTab() && now - tab.hangSinceMs >= kBackgroundRestartMs)
                restartIds.push_back(tab.id);
        } else {
            if (!tab.crashLoop && !tab.pendingPing && !nativeDebouncing) {
                tab.hangSinceMs = 0;
                if (tab.unresponsive) {
                    tab.unresponsive = false;
                    tab.hangDismissed = false;
                    tab.crashLoop = false;
                    activeVisualChanged = activeVisualChanged || (&tab == activeTab());
                }
            }
        }
    }

    Tab* active = activeTab();
    if (active && active->hangDismissed && active->unresponsive && now - active->hangDismissedMs >= kDismissMs) {
        active->hangDismissed = false;
        activeVisualChanged = true;
    }
    if (activeVisualChanged) {
        refreshChrome();
        updateHangBar();
    }
    for (int id : restartIds) {
        QTimer::singleShot(0, this, [this, id]() {
            Tab* target = tabById(id);
            if (target && target->unresponsive)
                restartTabEngine(*target);
        });
    }
}

void MainWindow::applyLiveSettingsToTabs()
{
    for (auto& tabPtr : tabs_) {
        Tab& tab = *tabPtr;
        if (!tab.host || !tab.host->engine())
            continue;
        BrowserEngine* engine = tab.host->engine();
        engine->setUserAgent(ctx_.settings.userAgent);
        engine->setJavaScriptEnabled(ctx_.settings.enableJavaScript);
        engine->setBlockPopups(ctx_.settings.blockPopups);
        engine->setBlockCrossSiteTracking(ctx_.settings.blockCrossSiteTracking);
    }
}

void MainWindow::reloadWebTabs()
{
    for (auto& tabPtr : tabs_) {
        Tab& tab = *tabPtr;
        if (!tab.host || !tab.host->engine())
            continue;
        std::string target = !tab.url.empty() ? tab.url : tab.pendingUrl;
        if (target.empty() || isStartPageUrl(target))
            continue;
        if (!isWebUrl(target))
            continue;
        tab.pendingPing = false;
        tab.hangSinceMs = 0;
        tab.unresponsive = false;
        tab.hangDismissed = false;
        tab.crashLoop = false;
        tab.lastPongMs = util::nowMillis();
        tab.host->engine()->reload();
    }
    updateHangBar();
}

void MainWindow::onTabLoadStarted(Tab& tab)
{
    tab.loading = true;
    tab.progress = 0.05;
    tab.findInstalled = false;
    tab.readerActive = false;
    tab.readerAvailable = false;
    tab.pendingPing = false;
    tab.lastPongMs = util::nowMillis();
    tab.hangSinceMs = 0;
    tab.unresponsive = false;
    tab.hangDismissed = false;
    tab.crashLoop = false;
    clearTabExtensionContexts(tab);
    if (ctx_.extensionRuntime) {
        Json change = Json::object();
        change["status"] = "loading";
        change["url"] = tab.url.empty() ? tab.pendingUrl : tab.url;
        ctx_.extensionRuntime->tabEvent("tabs.onUpdated", tab.id, change, tabJson(tab));
    }
    if (&tab == activeTab())
        refreshChrome();
}

void MainWindow::onTabTitleChanged(Tab& tab, const std::string& title)
{
    if (title == tab.title)
        return;
    tab.title = title;
    updateTabUi(tab);
    if (ctx_.extensionRuntime) {
        Json change = Json::object();
        change["title"] = title;
        ctx_.extensionRuntime->tabEvent("tabs.onUpdated", tab.id, change, tabJson(tab));
    }
    if (!tab.privateMode && !title.empty() && isWebUrl(tab.url))
        ctx_.historyFor(false).updateTitle(tab.url, title);
    if (&tab == activeTab())
        updateWindowTitle();
}

void MainWindow::onTabLoadFinished(Tab& tab, bool ok, const std::string& error)
{
    tab.loading = false;
    tab.progress = 1.0;
    tab.pendingPing = false;
    tab.lastPongMs = util::nowMillis();
    tab.hangSinceMs = 0;
    tab.unresponsive = false;
    tab.hangDismissed = false;
    if (!ok && !error.empty()) {
        std::string target = !tab.pendingUrl.empty() ? tab.pendingUrl : tab.url;
        showStatus(QStringLiteral("Could not load page: %1").arg(QString::fromStdString(error)), 6000);
        if (!target.empty() && isWebUrl(target) && tab.url.empty())
            tab.url = target;
        if (&tab == activeTab())
            refreshChrome();
        return;
    }
    if (!tab.pendingUrl.empty() && tab.url.empty())
        tab.url = tab.pendingUrl;
    tab.pendingUrl.clear();
    tab.progress = 1.0;

    if (isWebUrl(tab.url)) {
        HistoryStore& history = ctx_.historyFor(tab.privateMode);
        history.addVisit(tab.url, tab.title, util::nowSeconds());
        if (!tab.privateMode)
            history.save();
        // Content blocker CSS rules (selector hiding) and native filter.
        if (ctx_.settings.enableContentBlocker) {
            std::string css = ctx_.blocker.cssForPage(tab.url);
            if (!css.empty())
                tab.host->engine()->evaluateJavaScript(page_scripts::injectCssJs(css, "safari-content-blocker"), nullptr);
        }
        // Reader availability check.
        tab.host->engine()->evaluateJavaScript(page_scripts::readerInstallJs() + ";\n" + page_scripts::readerCheckJs(),
            [this, t = &tab](const std::string& value, const std::string& err) {
                if (!err.empty())
                    return;
                bool available = page_scripts::parseReaderAvailable(value);
                if (available == t->readerAvailable)
                    return;
                t->readerAvailable = available;
                if (t == activeTab())
                    updateReaderButton();
            });
        injectContentScripts(tab);
    }
    if (ctx_.extensionRuntime) {
        Json info = tabJson(tab);
        Json change = Json::object();
        change["status"] = "complete";
        change["url"] = tab.url;
        change["title"] = tab.title;
        ctx_.extensionRuntime->tabEvent("tabs.onUpdated", tab.id, change, info);
        if (!tab.privateMode)
            ctx_.extensionRuntime->save();
    }

    if (&tab == activeTab()) {
        updateAddressDisplay();
        updateSecurityIcon();
        refreshChrome();
        updateWindowTitle();
        if (findBar_->isVisible() && !findEdit_->text().isEmpty())
            runFind(findEdit_->text().toStdString(), true);
    }
    saveSessionState();
}

// =============================================================================================
// Address bar
// =============================================================================================

void MainWindow::onAddressEntered()
{
    Tab* tab = activeTab();
    if (!tab)
        return;
    std::string text = addressEdit_->text().trimmed().toStdString();
    addressEdit_->clearFocus();
    if (text.empty()) {
        updateAddressDisplay();
        return;
    }
    AddressInput input = classifyInput(text, ctx_.settings.searchEngine);
    if (input.kind == InputKind::StartPage) {
        navigateTab(*tab, kStartPageUrl);
        updateTabUi(*tab);
    } else {
        navigateTab(*tab, input.url);
    }
    if (tab->host->isVisible())
        tab->host->setFocus();
}

void MainWindow::onSearchEntered()
{
    std::string query = util::trim(searchEdit_->text().toStdString());
    if (query.empty())
        return;
    Tab* tab = activeTab();
    if (!tab)
        return;
    navigateTab(*tab, searchUrl(ctx_.settings.searchEngine, query));
    searchEdit_->clear();
    if (tab->host)
        tab->host->setFocus();
}

void MainWindow::updateSearchField()
{
    if (!searchEdit_)
        return;
    std::string engine = searchEngineName(ctx_.settings.searchEngine);
    searchEdit_->setPlaceholderText(QString::fromStdString(engine));
    searchEdit_->setToolTip(QStringLiteral("Search the web with %1").arg(QString::fromStdString(engine)));
}

void MainWindow::updateTabBarVisibility()
{
    if (tabBarRow_)
        tabBarRow_->setVisible(tabs_.size() > 1);
}

void MainWindow::updateStatusBar()
{
    QStatusBar* bar = statusBar();
    if (!bar)
        return;
    bool hasLink = statusLink_ && !statusLink_->text().isEmpty();
    bool hasMessage = statusMessage_ && !statusMessage_->text().isEmpty();
    bar->setVisible(hasLink || hasMessage);
}

void MainWindow::updateAddressDisplay()
{
    Tab* tab = activeTab();
    if (!tab || addressEdit_->hasFocus())
        return;
    std::string url = !tab->pendingUrl.empty() ? tab->pendingUrl : tab->url;
    QString text;
    if (!url.empty() && !isStartPageUrl(url) && url != "about:blank")
        text = QString::fromStdString(displayAddress(url, ctx_.settings.showFullUrl));
    addressEdit_->setText(text);
    addressEdit_->setCursorPosition(0);
}

void MainWindow::updateSecurityIcon()
{
    Tab* tab = activeTab();
    if (!tab || tab->url.empty() || isStartPageUrl(tab->url)) {
        securityIcon_->clear();
        securityIcon_->setToolTip(QString());
        return;
    }
    bool darkField = darkMode_ || tab->privateMode;
    QColor base = darkField ? QColor(0xf2, 0xf2, 0xf7) : QColor(0x33, 0x33, 0x36);
    if (isHttpsUrl(tab->url)) {
        securityIcon_->setPixmap(iconPixmap(IconKind::Lock, 13, base));
        securityIcon_->setToolTip(QStringLiteral("Secure connection — this website uses HTTPS"));
    } else if (isHttpUrl(tab->url)) {
        securityIcon_->setPixmap(iconPixmap(IconKind::Warning, 15, QColor(0xe0, 0x8a, 0x00)));
        securityIcon_->setToolTip(QStringLiteral("Not secure — this website uses HTTP. Do not enter passwords or payment details."));
    } else {
        securityIcon_->clear();
        securityIcon_->setToolTip(QString());
    }
}

void MainWindow::focusAddressBar()
{
    addressEdit_->setFocus(Qt::ShortcutFocusReason);
    addressEdit_->selectAll();
}

// =============================================================================================
// Navigation actions
// =============================================================================================

void MainWindow::goBack()
{
    Tab* tab = activeTab();
    if (tab)
        tab->host->engine()->goBack();
}

void MainWindow::goForward()
{
    Tab* tab = activeTab();
    if (tab)
        tab->host->engine()->goForward();
}

void MainWindow::reloadPage(bool ignoreCache)
{
    Tab* tab = activeTab();
    if (!tab)
        return;
    if (isStartPageUrl(tab->url))
        loadStartPage(*tab);
    else if (ignoreCache)
        tab->host->engine()->reloadIgnoringCache();
    else
        tab->host->engine()->reload();
}

void MainWindow::stopLoading()
{
    Tab* tab = activeTab();
    if (tab && tab->loading) {
        tab->host->engine()->stopLoading();
        return;
    }
    if (findBar_->isVisible()) {
        findClose();
        return;
    }
    if (addressEdit_->hasFocus()) {
        updateAddressDisplay();
        addressEdit_->clearFocus();
        if (tab)
            tab->host->setFocus();
    }
}

void MainWindow::newTabAction()
{
    createTab(kStartPageUrl, true, false);
    focusAddressBar();
}

void MainWindow::newPrivateTabAction()
{
    createTab(kStartPageUrl, true, true);
    focusAddressBar();
}

void MainWindow::closeCurrentTab()
{
    if (activeIndex_ >= 0)
        closeTab(activeIndex_);
}

void MainWindow::nextTab()
{
    if (tabs_.size() < 2 || activeIndex_ < 0)
        return;
    selectTab((activeIndex_ + 1) % static_cast<int>(tabs_.size()));
}

void MainWindow::previousTab()
{
    if (tabs_.size() < 2 || activeIndex_ < 0)
        return;
    int size = static_cast<int>(tabs_.size());
    selectTab((activeIndex_ - 1 + size) % size);
}

void MainWindow::goHome()
{
    Tab* tab = activeTab();
    if (!tab)
        return;
    std::string homepage = ctx_.settings.homepage.empty() ? std::string(kStartPageUrl) : ctx_.settings.homepage;
    if (isStartPageUrl(homepage)) {
        navigateTab(*tab, homepage);
        updateTabUi(*tab);
    } else {
        navigateTab(*tab, homepage);
    }
}

void MainWindow::applyZoom(Tab& tab)
{
    tab.host->engine()->setZoom(tab.zoom);
    showStatus(QStringLiteral("Zoom: %1%").arg(static_cast<int>(tab.zoom * 100.0 + 0.5)));
}

void MainWindow::zoomIn()
{
    Tab* tab = activeTab();
    if (!tab)
        return;
    tab->zoom = std::min(3.0, tab->zoom + 0.1);
    applyZoom(*tab);
}

void MainWindow::zoomOut()
{
    Tab* tab = activeTab();
    if (!tab)
        return;
    tab->zoom = std::max(0.5, tab->zoom - 0.1);
    applyZoom(*tab);
}

void MainWindow::zoomReset()
{
    Tab* tab = activeTab();
    if (!tab)
        return;
    tab->zoom = 1.0;
    applyZoom(*tab);
}

// =============================================================================================
// Find bar
// =============================================================================================

void MainWindow::findOpen()
{
    findBar_->setVisible(true);
    findEdit_->setFocus(Qt::ShortcutFocusReason);
    findEdit_->selectAll();
    if (!findEdit_->text().isEmpty()) {
        Tab* tab = activeTab();
        if (tab && !tab->findInstalled)
            runFind(findEdit_->text().toStdString(), true);
    }
}

void MainWindow::findClose()
{
    findBar_->setVisible(false);
    findCount_->clear();
    Tab* tab = activeTab();
    if (tab && tab->findInstalled)
        tab->host->engine()->evaluateJavaScript(page_scripts::findClearJs(), nullptr);
    if (tab && tab->host->isVisible())
        tab->host->setFocus();
}

void MainWindow::runFind(const std::string& query, bool forward)
{
    Tab* tab = activeTab();
    if (!tab)
        return;
    if (query.empty()) {
        findCount_->clear();
        if (tab->findInstalled)
            tab->host->engine()->evaluateJavaScript(page_scripts::findClearJs(), nullptr);
        return;
    }
    BrowserEngine* engine = tab->host->engine();
    auto onResult = [this, t = tab](const std::string& value, const std::string& error) {
        if (!error.empty() || t != activeTab())
            return;
        page_scripts::FindResult result = page_scripts::parseFindResult(value);
        if (!result.valid)
            return;
        if (result.count <= 0)
            findCount_->setText(QStringLiteral("Not found"));
        else
            findCount_->setText(QStringLiteral("%1 of %2").arg(result.index + 1).arg(result.count));
    };
    if (!tab->findInstalled) {
        tab->findInstalled = true;
        engine->evaluateJavaScript(page_scripts::findInstallJs() + ";\n" + page_scripts::findSearchJs(query, forward, false), onResult);
    } else {
        engine->evaluateJavaScript(page_scripts::findSearchJs(query, forward, false), onResult);
    }
}

void MainWindow::findUpdate()
{
    if (!findBar_->isVisible())
        return;
    runFind(findEdit_->text().toStdString(), true);
}

void MainWindow::findNext(bool forward)
{
    if (!findBar_->isVisible()) {
        findOpen();
        return;
    }
    if (findEdit_->text().isEmpty())
        return;
    runFind(findEdit_->text().toStdString(), forward);
}

// =============================================================================================
// Sidebar, bookmarks bar
// =============================================================================================

void MainWindow::setSidebarVisible(bool visible, bool animate)
{
    sidebarShown_ = visible;
    ctx_.settings.sidebarVisible = visible;
    sidebarButton_->setChecked(visible);
    sidebarAnimation_->stop();
    if (visible) {
        sidebar_->setVisible(true);
        refreshSidebar();
        if (!animate) {
            sidebar_->setMaximumWidth(272);
            return;
        }
        sidebarAnimation_->setStartValue(sidebar_->maximumWidth());
        sidebarAnimation_->setEndValue(272);
        sidebarAnimation_->start();
    } else {
        if (!animate) {
            sidebar_->setMaximumWidth(0);
            sidebar_->setVisible(false);
            return;
        }
        sidebarAnimation_->setStartValue(sidebar_->width());
        sidebarAnimation_->setEndValue(0);
        sidebarAnimation_->start();
    }
}

void MainWindow::setBookmarksBarVisible(bool visible)
{
    ctx_.settings.bookmarksBarVisible = visible;
    refreshBookmarksBar();
}

void MainWindow::refreshSidebar()
{
    if (!sidebar_ || !sidebarList_)
        return;
    sidebarList_->clear();
    QString query = sidebarSearch_->text().trimmed();
    sidebarTitle_->setText(sidebarMode_ == 0 ? QStringLiteral("Bookmarks") : QStringLiteral("Reading List"));

    if (sidebarMode_ == 0) {
        auto addBookmarkItem = [this](const Bookmark& bookmark) {
            QString title = QString::fromStdString(bookmark.title.empty() ? bookmark.url : bookmark.title);
            QString url = QString::fromStdString(displayAddress(bookmark.url, false));
            auto* item = new QListWidgetItem(faviconIconFor(ctx_, bookmark.url, bookmark.title, 16), title + QStringLiteral("\n") + url);
            item->setData(Qt::UserRole, QStringLiteral("bookmark"));
            item->setData(Qt::UserRole + 1, QString::fromStdString(bookmark.id));
            item->setData(Qt::UserRole + 2, QString::fromStdString(bookmark.url));
            item->setToolTip(QString::fromStdString(bookmark.url));
            sidebarList_->addItem(item);
        };
        auto addFolderHeader = [this](const QString& title) {
            auto* header = new QListWidgetItem(title);
            header->setFlags(Qt::ItemIsEnabled);
            QFont font = header->font();
            font.setBold(true);
            header->setFont(font);
            header->setForeground(QColor(120, 120, 130));
            sidebarList_->addItem(header);
        };
        std::function<void(const std::string&, const QString&)> addFolder = [&](const std::string& folderId, const QString& header) {
            std::vector<Bookmark> items = ctx_.bookmarks.bookmarksIn(folderId);
            std::vector<std::string> children = ctx_.bookmarks.childFolders(folderId);
            if (!header.isEmpty() && (!items.empty() || !children.empty()))
                addFolderHeader(header);
            for (const auto& bookmark : items)
                addBookmarkItem(bookmark);
            for (const auto& childId : children) {
                if (childId == BookmarkStore::kBookmarksBarId)
                    continue; // the bookmarks bar is listed first and is not repeated as a folder
                const BookmarkFolder* folder = ctx_.bookmarks.folder(childId);
                addFolder(childId, folder ? QString::fromStdString(folder->title) : QString());
            }
        };
        if (!query.isEmpty()) {
            std::vector<Bookmark> results = ctx_.bookmarks.search(query.toStdString());
            for (const auto& bookmark : results)
                addBookmarkItem(bookmark);
        } else {
            addFolder(BookmarkStore::kBookmarksBarId, QString());
            addFolder(std::string(), QString());
        }
        if (sidebarList_->count() == 0) {
            auto* hint = new QListWidgetItem(query.isEmpty() ? QStringLiteral("No bookmarks yet.\nPress the bookmark shortcut to add the current page.")
                                                             : QStringLiteral("No matching bookmarks."));
            hint->setFlags(Qt::ItemIsEnabled);
            sidebarList_->addItem(hint);
        }
    } else {
        std::vector<ReadingItem> all = ctx_.bookmarks.readingList();
        std::vector<const ReadingItem*> ordered;
        for (auto it = all.rbegin(); it != all.rend(); ++it) {
            if (!it->read && (query.isEmpty() || util::containsIgnoreCase(it->title + " " + it->url + " " + it->excerpt, query.toStdString())))
                ordered.push_back(&(*it));
        }
        for (auto it = all.rbegin(); it != all.rend(); ++it) {
            if (it->read && (query.isEmpty() || util::containsIgnoreCase(it->title + " " + it->url + " " + it->excerpt, query.toStdString())))
                ordered.push_back(&(*it));
        }
        for (const ReadingItem* entry : ordered) {
            QString title = QString::fromStdString(entry->title.empty() ? entry->url : entry->title);
            QString text = title + QStringLiteral("\n") + QString::fromStdString(displayAddress(entry->url, false));
            if (!entry->excerpt.empty())
                text += QStringLiteral("\n") + QString::fromStdString(entry->excerpt).left(110);
            auto* item = new QListWidgetItem(faviconIconFor(ctx_, entry->url, entry->title, 16), text);
            item->setData(Qt::UserRole, QStringLiteral("reading"));
            item->setData(Qt::UserRole + 1, QString::fromStdString(entry->id));
            item->setData(Qt::UserRole + 2, QString::fromStdString(entry->url));
            item->setToolTip(QString::fromStdString(entry->url));
            QFont font = item->font();
            font.setBold(!entry->read);
            item->setFont(font);
            sidebarList_->addItem(item);
        }
        if (ordered.empty()) {
            auto* hint = new QListWidgetItem(query.isEmpty() ? QStringLiteral("Your Reading List is empty.") : QStringLiteral("No matching pages."));
            hint->setFlags(Qt::ItemIsEnabled);
            sidebarList_->addItem(hint);
        }
    }
}

void MainWindow::buildFolderMenu(const std::string& folderId, QMenu* menu)
{
    for (const auto& bookmark : ctx_.bookmarks.bookmarksIn(folderId)) {
        QString title = QString::fromStdString(bookmark.title.empty() ? bookmark.url : bookmark.title);
        QFontMetrics fm(menu->font());
        QAction* action = menu->addAction(faviconIconFor(ctx_, bookmark.url, bookmark.title, 16), fm.elidedText(title, Qt::ElideRight, 280));
        action->setToolTip(QString::fromStdString(bookmark.url));
        std::string url = bookmark.url;
        connect(action, &QAction::triggered, this, [this, url]() { openUrlInCurrentTab(url); });
    }
    for (const auto& childId : ctx_.bookmarks.childFolders(folderId)) {
        if (childId == BookmarkStore::kBookmarksBarId)
            continue;
        const BookmarkFolder* folder = ctx_.bookmarks.folder(childId);
        if (!folder)
            continue;
        QMenu* submenu = menu->addMenu(QString::fromStdString(folder->title));
        buildFolderMenu(childId, submenu);
    }
    if (menu->isEmpty()) {
        QAction* empty = menu->addAction(QStringLiteral("Empty"));
        empty->setEnabled(false);
    }
}

void MainWindow::refreshBookmarksBar()
{
    if (!bookmarksBarLayout_)
        return;
    while (QLayoutItem* item = bookmarksBarLayout_->takeAt(0)) {
        QWidget* widget = item->widget();
        if (widget && widget != sidebarButton_)
            delete widget;
        delete item;
    }
    const bool visible = ctx_.settings.bookmarksBarVisible;
    if (sidebarButton_) {
        if (visible) {
            bookmarksBarLayout_->addWidget(sidebarButton_);
        } else if (toolbarLayout_) {
            // Keep the sidebar toggle reachable when the bookmarks bar is hidden.
            toolbarLayout_->insertWidget(0, sidebarButton_);
        }
        sidebarButton_->show();
    }
    if (!visible) {
        bookmarksBar_->setVisible(false);
        return;
    }
    QFontMetrics fm(font());
    auto addBookmarkButton = [&](const Bookmark& bookmark) {
        auto* button = new QToolButton(bookmarksBar_);
        button->setAutoRaise(true);
        button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        button->setIcon(faviconIconFor(ctx_, bookmark.url, bookmark.title, 16));
        button->setIconSize(QSize(16, 16));
        QString title = QString::fromStdString(bookmark.title.empty() ? bookmark.url : bookmark.title);
        button->setText(fm.elidedText(title, Qt::ElideRight, 130));
        button->setToolTip(QString::fromStdString(bookmark.url));
        button->setFocusPolicy(Qt::NoFocus);
        button->setCursor(Qt::PointingHandCursor);
        std::string url = bookmark.url;
        connect(button, &QToolButton::clicked, this, [this, url]() { openUrlInCurrentTab(url); });
        bookmarksBarLayout_->addWidget(button);
    };
    for (const auto& bookmark : ctx_.bookmarks.bookmarksIn(BookmarkStore::kBookmarksBarId))
        addBookmarkButton(bookmark);
    for (const auto& folderId : ctx_.bookmarks.childFolders(BookmarkStore::kBookmarksBarId)) {
        if (folderId == BookmarkStore::kBookmarksBarId)
            continue;
        const BookmarkFolder* folder = ctx_.bookmarks.folder(folderId);
        if (!folder)
            continue;
        auto* button = new QToolButton(bookmarksBar_);
        button->setAutoRaise(true);
        button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        button->setPopupMode(QToolButton::InstantPopup);
        button->setIcon(QIcon(iconPixmap(IconKind::Folder, 16, mutedIconColorFor(darkMode_))));
        button->setIconSize(QSize(16, 16));
        button->setText(fm.elidedText(QString::fromStdString(folder->title), Qt::ElideRight, 130));
        button->setFocusPolicy(Qt::NoFocus);
        auto* menu = new QMenu(button);
        buildFolderMenu(folderId, menu);
        button->setMenu(menu);
        bookmarksBarLayout_->addWidget(button);
    }
    bookmarksBarLayout_->addStretch(1);
    bookmarksBar_->setVisible(ctx_.settings.bookmarksBarVisible);
}

// =============================================================================================
// Bookmarks / reading list actions
// =============================================================================================

void MainWindow::addBookmark()
{
    Tab* tab = activeTab();
    if (!tab || !isWebUrl(tab->url)) {
        showStatus(QStringLiteral("This page cannot be bookmarked"));
        return;
    }
    if (ctx_.bookmarks.isBookmarked(tab->url)) {
        showStatus(QStringLiteral("This page is already in your bookmarks"));
        return;
    }
    std::string title = tab->title.empty() ? tab->url : tab->title;
    ctx_.bookmarks.addBookmark(tab->url, title, BookmarkStore::kBookmarksBarId);
    ctx_.bookmarks.save();
    showStatus(QStringLiteral("Bookmark added to Bookmarks Bar"));
    refreshBookmarksBar();
    refreshSidebar();
}

void MainWindow::addToReadingList()
{
    Tab* tab = activeTab();
    if (!tab || !isWebUrl(tab->url)) {
        showStatus(QStringLiteral("This page cannot be saved to the Reading List"));
        return;
    }
    if (ctx_.bookmarks.readingItemByUrl(tab->url)) {
        showStatus(QStringLiteral("This page is already in your Reading List"));
        return;
    }
    std::string url = tab->url;
    std::string title = tab->title.empty() ? tab->url : tab->title;
    std::string js = "(function(){var m=document.querySelector('meta[name=\"description\"],meta[property=\"og:description\"]');return m&&m.content?String(m.content).slice(0,280):'';})()";
    tab->host->engine()->evaluateJavaScript(js, [this, url, title](const std::string& value, const std::string&) {
        if (ctx_.bookmarks.readingItemByUrl(url))
            return;
        ctx_.bookmarks.addToReadingList(url, title, util::trim(value));
        ctx_.bookmarks.save();
        showStatus(QStringLiteral("Added to Reading List"));
        refreshSidebar();
    });
}

// =============================================================================================
// Reader, AutoFill, Share
// =============================================================================================

void MainWindow::toggleReader()
{
    Tab* tab = activeTab();
    if (!tab || !tab->readerAvailable)
        return;
    if (tab->readerActive) {
        tab->host->engine()->evaluateJavaScript(page_scripts::readerCloseJs(), nullptr);
        tab->readerActive = false;
        updateReaderButton();
        return;
    }
    std::string js = page_scripts::readerOpenJs(ctx_.settings.readerTheme, ctx_.settings.readerFontSize);
    tab->readerActive = true;
    tab->host->engine()->evaluateJavaScript(js, [this, t = tab](const std::string&, const std::string& error) {
        if (!error.empty() && t == activeTab()) {
            showStatus(QStringLiteral("Reader is not available on this page"));
            t->readerActive = false;
            updateReaderButton();
        }
    });
    updateReaderButton();
    if (tab->host->isVisible())
        tab->host->setFocus();
}

void MainWindow::autoFill()
{
    Tab* tab = activeTab();
    if (!tab || !isWebUrl(tab->url)) {
        showStatus(QStringLiteral("Open a web page to use AutoFill"));
        return;
    }
    if (!ctx_.settings.autofillEnabled) {
        showStatus(QStringLiteral("AutoFill is turned off in Settings"), 5000);
        return;
    }
    const AutofillProfile* profile = ctx_.autofill.defaultProfile();
    if (!profile) {
        showStatus(QStringLiteral("Add an AutoFill profile in Settings › AutoFill"), 6000);
        showPreferences();
        return;
    }
    tab->host->engine()->evaluateJavaScript(page_scripts::autofillFillJs(*profile), [this](const std::string& value, const std::string& error) {
        if (!error.empty()) {
            showStatus(QStringLiteral("AutoFill failed: %1").arg(QString::fromStdString(error)));
            return;
        }
        int filled = 0;
        try {
            filled = std::stoi(value);
        } catch (...) {
            filled = value.empty() ? 0 : 1;
        }
        if (filled > 0)
            showStatus(QStringLiteral("AutoFilled %1 field%2").arg(filled).arg(filled == 1 ? QString() : QStringLiteral("s")));
        else
            showStatus(QStringLiteral("No matching form fields were found on this page"));
    });
}

void MainWindow::showShareMenu()
{
    Tab* tab = activeTab();
    if (!tab)
        return;
    std::string url = !tab->url.empty() ? tab->url : tab->pendingUrl;
    if (url.empty() || isStartPageUrl(url))
        return;
    std::string title = tab->title;
#ifdef __APPLE__
    wbShowSharePicker(reinterpret_cast<void*>(static_cast<uintptr_t>(winId())), url.c_str(), title.c_str());
#else
    QMenu menu(this);
    QAction* copyLink = menu.addAction(QStringLiteral("Copy Link"));
    QAction* emailLink = menu.addAction(QStringLiteral("Email This Page"));
    menu.addSeparator();
    QAction* reading = menu.addAction(QStringLiteral("Add to Reading List"));
    QAction* bookmark = menu.addAction(QStringLiteral("Add Bookmark"));
    QPoint pos = shareButton_->mapToGlobal(QPoint(0, shareButton_->height() + 4));
    QAction* chosen = menu.exec(pos);
    if (chosen == copyLink) {
        QApplication::clipboard()->setText(QString::fromStdString(url));
        showStatus(QStringLiteral("Link copied to clipboard"));
    } else if (chosen == emailLink) {
        QString subject = QString::fromStdString(title);
        QString body = QString::fromStdString(url);
        QDesktopServices::openUrl(QUrl(QStringLiteral("mailto:?subject=%1&body=%2").arg(QString::fromUtf8(QUrl::toPercentEncoding(subject)), QString::fromUtf8(QUrl::toPercentEncoding(body)))));
    } else if (chosen == reading) {
        addToReadingList();
    } else if (chosen == bookmark) {
        addBookmark();
    }
#endif
}

// =============================================================================================
// Settings, dialogs, misc
// =============================================================================================

void MainWindow::applyPreferences()
{
    ctx_.saveAll();
    // Rescan installed extensions and refresh the native ad-block filter lists (cached).
    ctx_.reloadExtensions();
    if (themeOverride_.empty())
        darkMode_ = theme::systemPrefersDark();
    else
        darkMode_ = themeOverride_ == "dark";
    applyTheme();
    applyShortcuts();
    setBookmarksBarVisible(ctx_.settings.bookmarksBarVisible);
    if (sidebarShown_ != ctx_.settings.sidebarVisible)
        setSidebarVisible(ctx_.settings.sidebarVisible, true);
    updateSearchField();
    applyLiveSettingsToTabs();
    bool blockerChanged = ctx_.settings.enableContentBlocker != appliedContentBlocker_
        || ctx_.adblockSignature != appliedBlockerSignature_;
    bool needsReload = ctx_.settings.enableJavaScript != appliedJavaScript_
        || ctx_.settings.userAgent != appliedUserAgent_;
    appliedUserAgent_ = ctx_.settings.userAgent;
    appliedJavaScript_ = ctx_.settings.enableJavaScript;
    appliedContentBlocker_ = ctx_.settings.enableContentBlocker;
    appliedBlockerSignature_ = ctx_.adblockSignature;
    applyContentBlockerToTabs();
    if (blockerChanged) {
        // Native content-rule lists/filters are installed per engine; recreate web tabs so
        // turning the content blocker on or off really takes effect on already-open pages.
        for (auto& tabPtr : tabs_) {
            Tab& t = *tabPtr;
            std::string target = !t.url.empty() ? t.url : t.pendingUrl;
            if (t.host && t.host->engine() && isWebUrl(target))
                restartTabEngine(t);
        }
        updateHangBar();
    } else if (needsReload) {
        reloadWebTabs();
    }
    updateAddressDisplay();
    updateSecurityIcon();
    refreshChrome();
    reloadExtensionHosts();
}

void MainWindow::applyShortcuts()
{
    for (auto& entry : actions_) {
        std::string spec = ctx_.settings.shortcutFor(entry.first);
        entry.second->setShortcut(QKeySequence(QString::fromStdString(toQtKeySequence(spec))));
    }
    // Keep toolbar tooltips in sync with the (possibly remapped) shortcuts.
    auto tip = [this](const std::string& action, const QString& label) {
        std::string spec = ctx_.settings.shortcutFor(action);
        if (spec.empty())
            return label;
        return label + QStringLiteral(" (") + QString::fromStdString(displayShortcut(spec, ctx_.platformName())) + QStringLiteral(")");
    };
    if (backButton_)
        backButton_->setToolTip(tip("back", QStringLiteral("Back")));
    if (forwardButton_)
        forwardButton_->setToolTip(tip("forward", QStringLiteral("Forward")));
    if (newTabButton_)
        newTabButton_->setToolTip(tip("newTab", QStringLiteral("New Tab")));
    if (shareButton_)
        shareButton_->setToolTip(tip("share", QStringLiteral("Share")));
    if (downloadsButton_)
        downloadsButton_->setToolTip(tip("showDownloads", QStringLiteral("Show Downloads")));
    if (sidebarButton_)
        sidebarButton_->setToolTip(tip("toggleSidebar", QStringLiteral("Show/Hide Sidebar")));
}

void MainWindow::showPreferences()
{
    Tab* tab = activeTab();
    PreferencesDialog dialog(this, ctx_, [this]() {
        Tab* current = activeTab();
        return current ? current->url : std::string();
    });
    bool extensionsChangedBefore = dialog.extensionsChanged();
    (void)tab;
    int result = dialog.exec();
    bool extensionsChanged = dialog.extensionsChanged() || extensionsChangedBefore;
    if (result == QDialog::Accepted) {
        applyPreferences(); // also reloads extension hosts
    } else if (extensionsChanged) {
        ctx_.extensions->loadAll();
        reloadExtensionHosts();
    }
}

void MainWindow::showHistoryDialog()
{
    dialogs::showHistory(this, ctx_, [this](const std::string& url) { openUrlInCurrentTab(url); });
}

void MainWindow::showBookmarksDialog()
{
    Tab* tab = activeTab();
    std::string url = tab && isWebUrl(tab->url) ? tab->url : std::string();
    std::string title = tab ? tab->title : std::string();
    dialogs::showBookmarks(this, ctx_, url, title, [this](const std::string& target) { openUrlInCurrentTab(target); });
    refreshBookmarksBar();
    refreshSidebar();
}

void MainWindow::showReadingListDialog()
{
    dialogs::showReadingList(this, ctx_, [this](const std::string& url) { openUrlInCurrentTab(url); });
    refreshSidebar();
}

void MainWindow::ensureDownloadsDialog()
{
    if (!downloadsDialog_)
        downloadsDialog_ = new DownloadsDialog(this, ctx_);
}

void MainWindow::showDownloadsDialog()
{
    ensureDownloadsDialog();
    downloadsDialog_->refresh();
    downloadsDialog_->show();
    downloadsDialog_->raise();
    downloadsDialog_->activateWindow();
}

void MainWindow::showAbout()
{
    Tab* tab = activeTab();
    QString engineName = QStringLiteral("WebKit");
    QString detail;
    if (tab && tab->host && tab->host->engine()) {
        engineName = QString::fromStdString(tab->host->engine()->engineName());
        detail = QStringLiteral("\nUser agent: %1").arg(QString::fromStdString(tab->host->engine()->userAgent()));
    }
    QMessageBox::about(this, QStringLiteral("About GWB"),
        QStringLiteral("<b>GWB — Generic WebKit Browser</b> 1.0<br><br>"
                       "An old-Safari-style browser built only on WebKit — no Chromium, no Blink, no Qt WebEngine.<br><br>"
                       "Rendering engine: %1<br>Platform: %2<br>Manifest V2 extensions: built-in chrome.* runtime%3<br><br>"
                       "Licensed under the Apple Public Source License 2.0 (APSL 2.0). See the LICENSE file.")
            .arg(engineName, QString::fromStdString(ctx_.platformName()), detail));
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    saveSessionState();
    if (!ctx_.settings.restoreSession)
        ctx_.session.clear();
    ctx_.saveAll();
    // Close popups and hidden extension engines before the window goes away.
    closeActionPopup();
    event->accept();
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event)
{
    if (std::getenv("WB_DEBUG") && (event->type() == QEvent::KeyPress || event->type() == QEvent::FocusIn || event->type() == QEvent::FocusOut || event->type() == QEvent::WindowActivate || event->type() == QEvent::ShortcutOverride)) {
        QString name = watched ? watched->objectName() : QStringLiteral("(null)");
        fprintf(stderr, "[ev] watched=%s:%s type=%d\n", watched ? watched->metaObject()->className() : "?", name.toUtf8().constData(), (int)event->type());
    }
    if (watched == addressEdit_ && event->type() == QEvent::FocusIn) {
        QTimer::singleShot(0, addressEdit_, [this]() {
            addressEdit_->selectAll();
            addressEdit_->setProperty("focused", true);
            addressFrame_->setProperty("focused", true);
            addressFrame_->style()->unpolish(addressFrame_);
            addressFrame_->style()->polish(addressFrame_);
        });
    } else if (watched == addressEdit_ && event->type() == QEvent::FocusOut) {
        addressEdit_->setProperty("focused", false);
        addressFrame_->setProperty("focused", false);
        addressFrame_->style()->unpolish(addressFrame_);
        addressFrame_->style()->polish(addressFrame_);
    } else if (watched == searchEdit_ && event->type() == QEvent::FocusIn) {
        QTimer::singleShot(0, searchEdit_, [this]() {
            searchEdit_->setProperty("focused", true);
            searchFrame_->setProperty("focused", true);
            searchFrame_->style()->unpolish(searchFrame_);
            searchFrame_->style()->polish(searchFrame_);
        });
    } else if (watched == searchEdit_ && event->type() == QEvent::FocusOut) {
        searchEdit_->setProperty("focused", false);
        searchFrame_->setProperty("focused", false);
        searchFrame_->style()->unpolish(searchFrame_);
        searchFrame_->style()->polish(searchFrame_);
    } else if (watched == findEdit_ && event->type() == QEvent::KeyPress) {
        auto* keyEvent = static_cast<QKeyEvent*>(event);
        if (keyEvent->key() == Qt::Key_Escape) {
            findClose();
            return true;
        }
        if ((keyEvent->key() == Qt::Key_Return || keyEvent->key() == Qt::Key_Enter) && (keyEvent->modifiers() & Qt::ShiftModifier)) {
            findNext(false);
            return true;
        }
    } else if (actionPopup_ && watched == actionPopup_->popup && (event->type() == QEvent::Hide || event->type() == QEvent::Close)) {
        QTimer::singleShot(0, this, [this]() { closeActionPopup(); });
    } else if (blockerPanel_ && watched == blockerPanel_ && (event->type() == QEvent::Hide || event->type() == QEvent::Close)) {
        QTimer::singleShot(0, this, [this]() { closeBlockerPanel(); });
    }
    return QMainWindow::eventFilter(watched, event);
}

namespace {

// Maps a portable key token (see browser::normalizeKeyToken) to a Qt key code.
Qt::Key qtKeyFromPortableToken(const std::string& token)
{
    if (token.size() == 1) {
        char c = token[0];
        if (c >= 'A' && c <= 'Z')
            return static_cast<Qt::Key>(Qt::Key_A + (c - 'A'));
        if (c >= '0' && c <= '9')
            return static_cast<Qt::Key>(Qt::Key_0 + (c - '0'));
        switch (c) {
        case '=': return Qt::Key_Equal;
        case ',': return Qt::Key_Comma;
        case '.': return Qt::Key_Period;
        case '/': return Qt::Key_Slash;
        case ';': return Qt::Key_Semicolon;
        case '\'': return Qt::Key_Apostrophe;
        case '[': return Qt::Key_BracketLeft;
        case ']': return Qt::Key_BracketRight;
        case '\\': return Qt::Key_Backslash;
        case '`': return Qt::Key_QuoteLeft;
        case '!': return Qt::Key_Exclam;
        case '@': return Qt::Key_At;
        case '#': return Qt::Key_NumberSign;
        case '$': return Qt::Key_Dollar;
        case '%': return Qt::Key_Percent;
        case '^': return Qt::Key_AsciiCircum;
        case '&': return Qt::Key_Ampersand;
        case '*': return Qt::Key_Asterisk;
        case '(': return Qt::Key_ParenLeft;
        case ')': return Qt::Key_ParenRight;
        case '_': return Qt::Key_Underscore;
        case '?': return Qt::Key_Question;
        case ':': return Qt::Key_Colon;
        case '"': return Qt::Key_QuoteDbl;
        case '<': return Qt::Key_Less;
        case '>': return Qt::Key_Greater;
        case '{': return Qt::Key_BraceLeft;
        case '}': return Qt::Key_BraceRight;
        case '|': return Qt::Key_Bar;
        case '~': return Qt::Key_AsciiTilde;
        default: break;
        }
        return Qt::Key_unknown;
    }
    if (token.size() >= 2 && token[0] == 'F') {
        int n = std::atoi(token.c_str() + 1);
        if (n >= 1 && n <= 12)
            return static_cast<Qt::Key>(Qt::Key_F1 + n - 1);
    }
    if (token == "Escape") return Qt::Key_Escape;
    if (token == "Tab") return Qt::Key_Tab;
    if (token == "Left") return Qt::Key_Left;
    if (token == "Right") return Qt::Key_Right;
    if (token == "Up") return Qt::Key_Up;
    if (token == "Down") return Qt::Key_Down;
    if (token == "Space") return Qt::Key_Space;
    if (token == "Enter") return Qt::Key_Return;
    if (token == "Backspace") return Qt::Key_Backspace;
    if (token == "Delete") return Qt::Key_Delete;
    if (token == "Home") return Qt::Key_Home;
    if (token == "End") return Qt::Key_End;
    if (token == "PageUp") return Qt::Key_PageUp;
    if (token == "PageDown") return Qt::Key_PageDown;
    if (token == "Plus") return Qt::Key_Plus;
    if (token == "Minus") return Qt::Key_Minus;
    return Qt::Key_unknown;
}

// Text-editing combinations a focused chrome field needs for itself instead of triggering a
// browser shortcut.
bool isFieldEditingSpec(const std::string& eventSpec)
{
    static const char* owned[] = { "Primary+A", "Primary+C", "Primary+V", "Primary+X", "Primary+Z", "Primary+Y",
        "Primary+Shift+Z", "Primary+Backspace", "Primary+Delete", "Primary+Left", "Primary+Right", "Primary+Home",
        "Primary+End", "Primary+K", "Primary+U" };
    for (const char* spec : owned) {
        if (eventSpec == spec)
            return true;
    }
    return false;
}

void sendPortableKeyToWidget(QWidget* target, const std::string& eventSpec, const std::string& text)
{
    if (!target)
        return;
    Qt::KeyboardModifiers mods;
    std::string keyToken;
    for (const auto& raw : util::split(eventSpec, '+')) {
        std::string token = util::trim(raw);
        if (token == "Primary" || token == "Control")
            mods |= Qt::ControlModifier;
        else if (token == "Alt")
            mods |= Qt::AltModifier;
        else if (token == "Shift")
            mods |= Qt::ShiftModifier;
        else if (token == "Meta")
            mods |= Qt::MetaModifier;
        else
            keyToken = token;
    }
#ifdef __APPLE__
    // On macOS the Primary modifier is Command, which Qt reports as MetaModifier.
    if (eventSpec.find("Primary") != std::string::npos)
        mods |= Qt::MetaModifier;
#endif
    Qt::Key key = qtKeyFromPortableToken(keyToken);
    QString textString = QString::fromStdString(text);
    if (key == Qt::Key_unknown && !textString.isEmpty())
        key = static_cast<Qt::Key>(textString.at(0).toUpper().unicode());
    QKeyEvent press(QEvent::KeyPress, key, mods, textString);
    QApplication::sendEvent(target, &press);
    QKeyEvent release(QEvent::KeyRelease, key, mods, textString);
    QApplication::sendEvent(target, &release);
}

} // namespace

bool MainWindow::handleKeyInput(const std::string& eventSpec, const std::string& text)
{
    QWidget* focus = QApplication::focusWidget();
    if (!eventSpec.empty() && focus && !dynamic_cast<WebViewHost*>(focus)) {
        // A Qt chrome widget (smart search field, find bar, sidebar search, dialog control) has
        // keyboard focus. Keys normally reach the page first on X11, so forward them to Qt here.
        bool modifierCombo = eventSpec.rfind("Primary+", 0) == 0 || eventSpec.rfind("Control+", 0) == 0
            || eventSpec.rfind("Alt+", 0) == 0 || eventSpec.rfind("Meta+", 0) == 0;
        bool functionKey = eventSpec.size() > 1 && eventSpec[0] == 'F' && std::isdigit(static_cast<unsigned char>(eventSpec[1]));
        if (modifierCombo && !isFieldEditingSpec(eventSpec)) {
            if (handleShortcutEvent(eventSpec))
                return true;
        } else if (functionKey) {
            if (handleShortcutEvent(eventSpec))
                return true;
        }
        sendPortableKeyToWidget(focus, eventSpec, text);
        return true;
    }
    return handleShortcutEvent(eventSpec);
}

bool MainWindow::handleShortcutEvent(const std::string& eventSpec)
{
    if (eventSpec.empty())
        return false;
    if (eventSpec == "Primary+Q") {
        close();
        return true;
    }
    for (const auto& entry : actions_) {
        QAction* action = entry.second;
        std::string spec = ctx_.settings.shortcutFor(entry.first);
        if (spec.empty() || !shortcutMatches(spec, eventSpec))
            continue;
        if (!action->isEnabled())
            return false;
        action->trigger();
        return true;
    }
    return false;
}

void MainWindow::showStatus(const QString& text, int timeoutMs)
{
    statusMessage_->setText(text);
    statusTimer_->start(timeoutMs);
    updateStatusBar();
}

void MainWindow::setHoverLink(const QString& link)
{
    if (link.isEmpty()) {
        statusLink_->clear();
        statusLink_->setToolTip(QString());
        updateStatusBar();
        return;
    }
    const int maxWidth = statusLink_->width() > 0 ? statusLink_->width() - 8 : 360;
    statusLink_->setText(statusLink_->fontMetrics().elidedText(link, Qt::ElideMiddle, maxWidth < 160 ? 160 : maxWidth));
    statusLink_->setToolTip(link);
    updateStatusBar();
}
