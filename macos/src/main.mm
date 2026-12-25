// Native macOS AppKit frontend for GWB.
//
// This replaces the old Qt 6 desktop UI: the window, toolbar, tab bar, panels, dialogs and menus
// are built with AppKit, and pages are rendered by WKWebView through engine/apple/engine_wkwebview.mm.
// No Qt, no GTK, no Chromium code, no Rust.

#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>

#include "app_context.h"

#include "browser/autofill.hpp"
#include "browser/bookmarks.hpp"
#include "browser/cookies.hpp"
#include "browser/downloads.hpp"
#include "browser/engine.hpp"
#include "browser/page_scripts.hpp"
#include "browser/shortcuts.hpp"
#include "browser/url.hpp"
#include "browser/util.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

static NSString* ns(const std::string& value)
{
    NSString* result = [NSString stringWithUTF8String:value.c_str()];
    return result ? result : @"";
}

static std::string stds(NSString* value)
{
    if (!value)
        return std::string();
    const char* utf8 = value.UTF8String;
    return utf8 ? std::string(utf8) : std::string();
}

namespace {

constexpr int kListModeNone = 0;
constexpr int kListModeHistory = 1;
constexpr int kListModeBookmarks = 2;
constexpr int kListModeReading = 3;
constexpr int kListModeDownloads = 4;

struct Tab {
    int id = 0;
    std::unique_ptr<browser::BrowserEngine> engine;
    std::string url = browser::kStartPageUrl;
    std::string title = "Start Page";
    std::string pendingUrl;
    std::string loadTarget;
    std::string blockedPopup;
    std::string findQuery;
    bool loadStarted = false;
    bool loading = false;
    bool canBack = false;
    bool canForward = false;
    bool privateMode = false;
    bool readerActive = false;
    bool findPanelOpen = false;
    double progress = 0.0;
    double zoom = 1.0;
    long long lastCrashMs = 0;
    int crashCount = 0;
};

struct ClosedTab {
    std::string url;
    std::string title;
    bool privateMode = false;
};

struct ListRow {
    std::string title;
    std::string subtitle;
    std::string id;
    std::function<void()> open;
};

struct FilterSource {
    const char* fileName;
    const char* url;
};

const FilterSource kListSources[] = {
    { "ublock-filters.txt", "https://ublockorigin.github.io/uAssets/filters/filters.min.txt" },
    { "ublock-quick-fixes.txt", "https://ublockorigin.github.io/uAssets/filters/quick-fixes.min.txt" },
    { "ublock-unbreak.txt", "https://ublockorigin.github.io/uAssets/filters/unbreak.min.txt" },
    { "ublock-privacy.txt", "https://ublockorigin.github.io/uAssets/filters/privacy.min.txt" },
    { "ublock-badware.txt", "https://ublockorigin.github.io/uAssets/filters/badware.min.txt" },
    { "easylist.txt", "https://easylist.to/easylist/easylist.txt" },
    { "easyprivacy.txt", "https://easylist.to/easylist/easyprivacy.txt" },
};

std::string hostOrEmpty(const std::string& url)
{
    return browser::hostFromUrl(url);
}

} // namespace

@class GWBWindowController;

@interface GWBWindowController : NSObject <NSWindowDelegate, NSTextFieldDelegate, NSTableViewDataSource, NSTableViewDelegate, NSSharingServicePickerDelegate>
{
    std::unique_ptr<AppContext> ctx_;
    std::vector<std::unique_ptr<Tab>> tabs_;
    std::vector<ClosedTab> closedTabs_;
    std::vector<std::string> initialUrls_;
    bool initialPrivate_;
    std::string initialDataDir_;
    std::string initialInstallExtension_;
    int activeIndex_;
    int nextTabId_;
    bool restoringSession_;
    bool shutDown_;
    bool lowEnd_;
    bool addressEditing_;
    bool updatingAddress_;
    bool webHasFocus_;
    bool filterUpdateRunning_;
    std::string hoverLink_;

    NSWindow* window_;
    NSView* rootView_;
    NSStackView* tabBar_;
    NSView* toolbar_;
    NSButton* backButton_;
    NSButton* forwardButton_;
    NSButton* reloadButton_;
    NSButton* newTabButton_;
    NSTextField* addressField_;
    NSButton* shieldButton_;
    NSButton* downloadsButton_;
    NSButton* shareButton_;
    NSProgressIndicator* progressBar_;
    NSView* contentView_;
    NSTextField* statusField_;
    NSTimer* statusTimer_;
    NSSharingServicePicker* sharePicker_;
    NSMutableDictionary<NSString*, NSMenuItem*>* actionMenuItems_;

    // List window (history, bookmarks, reading list, downloads)
    NSWindow* listWindow_;
    NSSearchField* listSearchField_;
    NSScrollView* listScroll_;
    NSTableView* listTable_;
    NSButton* listPrimaryButton_;
    NSButton* listSecondaryButton_;
    NSButton* listTertiaryButton_;
    int listMode_;
    std::vector<ListRow> listRows_;
    std::vector<std::string> listBaseIds_;

    // Settings window
    NSWindow* settingsWindow_;
    NSTextField* setHomepage_;
    NSTextField* setUserAgent_;
    NSTextField* setDownloadDir_;
    NSTextField* setZoom_;
    NSTextField* setReaderFont_;
    NSPopUpButton* setSearchEngine_;
    NSPopUpButton* setReaderTheme_;
    NSButton* setRestore_;
    NSButton* setPopups_;
    NSButton* setJS_;
    NSButton* setExtensions_;
    NSButton* setTracking_;
    NSButton* setClearOnExit_;
    NSButton* setShield_;
    NSButton* setAskSave_;
    NSButton* setAutofill_;
    NSButton* setFullUrl_;
    NSButton* setBookmarksBar_;

    // Shortcut editor
    NSWindow* shortcutsWindow_;
    NSTextView* shortcutsTextView_;

    // Find panel
    NSPanel* findWindow_;
    NSTextField* findField_;
    NSTextField* findLabel_;
}

- (instancetype)initWithArguments:(NSArray<NSString*>*)arguments;
- (void)showWindow;
- (void)shutdown;
- (void)openURLs:(NSArray<NSURL*>*)urls;

// Engine callbacks
- (void)tabLoadStarted:(int)tabId;
- (void)tab:(int)tabId progress:(double)value;
- (void)tab:(int)tabId urlChanged:(NSString*)url;
- (void)tab:(int)tabId titleChanged:(NSString*)title;
- (void)tab:(int)tabId loadingChanged:(BOOL)loading;
- (void)tab:(int)tabId navigationCanGoBack:(BOOL)canBack canGoForward:(BOOL)canGoForward;
- (void)tab:(int)tabId loadFinished:(BOOL)ok error:(NSString*)error;
- (void)tab:(int)tabId popupBlocked:(NSString*)url;
- (void)setHoverLink:(NSString*)link;
- (void)pageFocused;
- (NSString*)startPageHTMLForTabId:(int)tabId;
- (BOOL)shouldAllowNavigation:(NSString*)url isMainFrame:(BOOL)isMainFrame userGesture:(BOOL)userGesture;
- (NSString*)downloadDestinationForURL:(NSString*)url filename:(NSString*)filename mime:(NSString*)mime;
- (void)downloadProgressForURL:(NSString*)url path:(NSString*)path received:(long long)received total:(long long)total finished:(BOOL)finished ok:(BOOL)ok error:(NSString*)error;
- (BOOL)handleScriptDialog:(const browser::ScriptDialogRequest*)request accepted:(bool*)accepted response:(std::string*)response;
- (BOOL)handlePortableKeySpec:(NSString*)eventSpec;
- (void)openNewTabWithURL:(NSString*)url foreground:(BOOL)foreground privateMode:(BOOL)privateMode;
- (void)webProcessTerminatedForTab:(int)tabId reason:(NSString*)reason;

// UI actions
- (void)menuAction:(id)sender;
- (void)buttonAction:(id)sender;
- (void)tabButtonClicked:(id)sender;
- (void)tabCloseClicked:(id)sender;
- (void)addressEntered:(id)sender;
- (void)findFieldChanged:(id)sender;
- (void)findButtonAction:(id)sender;
- (void)listButtonAction:(id)sender;
- (void)listRowActivated:(id)sender;
- (void)settingsButtonAction:(id)sender;
- (void)shortcutsButtonAction:(id)sender;
- (void)chooseDownloadFolder:(id)sender;
- (void)importCookies:(id)sender;
- (void)installExtension:(id)sender;

// Internal helpers
- (void)buildWindow;
- (void)layoutChrome;
- (void)rebuildTabBar;
- (BOOL)windowIsVisible;
- (void)updateActiveVisibility;
- (void)buildMenuBar;
- (void)updateMenuShortcuts;
- (void)updateAddressDisplay;
- (void)updateChrome;
- (void)focusWeb;
- (void)focusAddressBar;
- (void)showStatus:(NSString*)text duration:(NSTimeInterval)seconds;
- (void)doActionName:(NSString*)name;
- (void)performShortcutAction:(NSString*)actionIdString;
- (Tab*)activeTabCpp;
- (Tab*)tabWithIdCpp:(int)tabId;
- (int)indexOfTabCpp:(Tab*)tab;
- (void)ensureEngineForTab:(Tab*)tabPtr;
- (void)loadStartPageForTab:(Tab*)tabPtr;
- (void)navigateTab:(Tab*)tabPtr to:(NSString*)inputString;
- (Tab*)createTabWithInput:(NSString*)inputString foreground:(bool)foreground privateMode:(bool)privateMode;
- (void)selectTabAtIndex:(int)index;
- (void)closeTabAtIndex:(int)index;
- (void)restoreOrStartTabs;
- (void)saveSessionState;
- (void)handleInternalLink:(NSString*)urlString;
- (void)openListPanel:(int)mode;
- (void)refreshListPanel;
- (void)buildListWindow;
- (void)reloadStartPageIfActive;
- (void)addCurrentBookmark;
- (void)addCurrentToReadingList;
- (void)toggleReader;
- (void)autoFillForm;
- (void)showSharePicker;
- (void)showFindPanel;
- (void)runFindFromField:(BOOL)forward;
- (void)findNextFromCurrentField;
- (void)findPreviousFromCurrentField;
- (void)showSettingsPanel:(id)sender;
- (void)recreateEnginesForSettingsChange;
- (void)saveSettingsFromWindow;
- (void)showShortcutsWindow;
- (void)showShieldPanel;
- (void)updateFilterLists;
- (void)filterListsUpdated:(int)succeeded failed:(NSArray<NSString*>*)failed;
- (void)setFindLabel:(NSString*)text;
- (void)restartTabAfterCrash:(int)tabId target:(NSString*)target wasActive:(BOOL)wasActive;
@end

@implementation GWBWindowController

- (instancetype)initWithArguments:(NSArray<NSString*>*)arguments
{
    self = [super init];
    if (!self)
        return nil;

    initialPrivate_ = false;
    initialDataDir_.clear();
    initialInstallExtension_.clear();
    for (NSUInteger i = 0; i < arguments.count; ++i) {
        std::string arg = stds(arguments[i]);
        if (arg == "--data-dir" && i + 1 < arguments.count) {
            initialDataDir_ = stds(arguments[++i]);
        } else if (arg == "--private") {
            initialPrivate_ = true;
        } else if (arg == "--install-extension" && i + 1 < arguments.count) {
            initialInstallExtension_ = stds(arguments[++i]);
        } else if (arg.rfind("--", 0) == 0) {
            continue;
        } else if (!arg.empty()) {
            initialUrls_.push_back(arg);
        }
    }

    lowEnd_ = browser::util::lowEndDevice();
    ctx_ = std::make_unique<AppContext>(initialDataDir_);
    if (!initialInstallExtension_.empty()) {
        std::string error;
        ctx_->extensions->installFromDirectory(initialInstallExtension_, &error, true);
        ctx_->reloadExtensions();
    }

    activeIndex_ = -1;
    nextTabId_ = 1;
    restoringSession_ = false;
    shutDown_ = false;
    addressEditing_ = false;
    updatingAddress_ = false;
    webHasFocus_ = true;
    filterUpdateRunning_ = false;
    listMode_ = kListModeNone;
    listWindow_ = nil;
    listTable_ = nil;
    settingsWindow_ = nil;
    shortcutsWindow_ = nil;
    findWindow_ = nil;
    sharePicker_ = nil;
    statusTimer_ = nil;

    [self buildWindow];
    [self buildMenuBar];
    [self layoutChrome];
    [self restoreOrStartTabs];
    return self;
}

- (void)dealloc
{
    [statusTimer_ invalidate];
    tabs_.clear();
    window_.delegate = nil;
    listWindow_.delegate = nil;
    settingsWindow_.delegate = nil;
    shortcutsWindow_.delegate = nil;
    findWindow_.delegate = nil;
}

#pragma mark - Window and chrome

- (void)buildWindow
{
    NSRect frame = NSMakeRect(0, 0, 1180, 760);
    window_ = [[NSWindow alloc] initWithContentRect:frame
                                          styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable)
                                            backing:NSBackingStoreBuffered
                                              defer:NO];
    window_.title = @"GWB";
    window_.minSize = NSMakeSize(560, 380);
    window_.delegate = self;
    window_.tabbingMode = NSWindowTabbingModeDisallowed;
    [window_ center];
    rootView_ = window_.contentView;

    contentView_ = [[NSView alloc] initWithFrame:NSMakeRect(0, 20, 1180, 700)];
    contentView_.autoresizesSubviews = YES;
    [rootView_ addSubview:contentView_];

    tabBar_ = [[NSStackView alloc] initWithFrame:NSMakeRect(0, 700, 1180, 30)];
    tabBar_.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    tabBar_.distribution = NSStackViewDistributionFillEqually;
    tabBar_.spacing = 4.0;
    tabBar_.edgeInsets = NSEdgeInsetsMake(3.0, 6.0, 3.0, 6.0);
    [rootView_ addSubview:tabBar_];

    toolbar_ = [[NSView alloc] initWithFrame:NSMakeRect(0, 656, 1180, 44)];
    [rootView_ addSubview:toolbar_];

    backButton_ = [NSButton buttonWithTitle:@"◀" target:self action:@selector(buttonAction:)];
    backButton_.identifier = @"back";
    backButton_.toolTip = @"Back";
    forwardButton_ = [NSButton buttonWithTitle:@"▶" target:self action:@selector(buttonAction:)];
    forwardButton_.identifier = @"forward";
    forwardButton_.toolTip = @"Forward";
    reloadButton_ = [NSButton buttonWithTitle:@"↻" target:self action:@selector(buttonAction:)];
    reloadButton_.identifier = @"reloadToggle";
    reloadButton_.toolTip = @"Reload";
    newTabButton_ = [NSButton buttonWithTitle:@"+" target:self action:@selector(buttonAction:)];
    newTabButton_.identifier = @"newTab";
    newTabButton_.toolTip = @"New Tab";

    addressField_ = [[NSTextField alloc] initWithFrame:NSMakeRect(160, 8, 600, 28)];
    addressField_.placeholderString = @"Search or enter website name";
    addressField_.font = [NSFont systemFontOfSize:13];
    addressField_.target = self;
    addressField_.action = @selector(addressEntered:);
    addressField_.delegate = self;
    addressField_.usesSingleLineMode = YES;
    addressField_.cell.scrollable = YES;
    addressField_.cell.wraps = NO;

    shieldButton_ = [NSButton buttonWithTitle:@"Shield" target:self action:@selector(buttonAction:)];
    shieldButton_.identifier = @"shield";
    shieldButton_.toolTip = @"GWB Shield";
    downloadsButton_ = [NSButton buttonWithTitle:@"Downloads" target:self action:@selector(buttonAction:)];
    downloadsButton_.identifier = @"downloads";
    downloadsButton_.toolTip = @"Downloads";
    shareButton_ = [NSButton buttonWithTitle:@"Share" target:self action:@selector(buttonAction:)];
    shareButton_.identifier = @"share";
    shareButton_.toolTip = @"Share";

    [toolbar_ addSubview:backButton_];
    [toolbar_ addSubview:forwardButton_];
    [toolbar_ addSubview:reloadButton_];
    [toolbar_ addSubview:newTabButton_];
    [toolbar_ addSubview:addressField_];
    [toolbar_ addSubview:shieldButton_];
    [toolbar_ addSubview:downloadsButton_];
    [toolbar_ addSubview:shareButton_];

    progressBar_ = [[NSProgressIndicator alloc] initWithFrame:NSMakeRect(0, 654, 1180, 2)];
    progressBar_.style = NSProgressIndicatorStyleBar;
    progressBar_.indeterminate = NO;
    progressBar_.minValue = 0.0;
    progressBar_.maxValue = 1.0;
    progressBar_.controlSize = NSControlSizeSmall;
    progressBar_.hidden = YES;
    [rootView_ addSubview:progressBar_];

    statusField_ = [NSTextField labelWithString:@""];
    statusField_.frame = NSMakeRect(10, 2, 1160, 16);
    statusField_.font = [NSFont systemFontOfSize:11];
    statusField_.textColor = [NSColor secondaryLabelColor];
    statusField_.lineBreakMode = NSLineBreakByTruncatingTail;
    statusField_.autoresizingMask = NSViewWidthSizable;
    [rootView_ addSubview:statusField_];
}

- (void)layoutChrome
{
    if (!rootView_)
        return;
    CGFloat width = rootView_.bounds.size.width;
    CGFloat height = rootView_.bounds.size.height;
    CGFloat top = height;
    CGFloat tabHeight = tabs_.size() > 1 ? 30.0 : 0.0;
    tabBar_.hidden = tabHeight <= 0.0;
    if (tabHeight > 0.0) {
        top -= tabHeight;
        tabBar_.frame = NSMakeRect(0, top, width, tabHeight);
        [tabBar_ layoutSubtreeIfNeeded];
    }
    const CGFloat toolbarHeight = 44.0;
    top -= toolbarHeight;
    toolbar_.frame = NSMakeRect(0, top, width, toolbarHeight);

    CGFloat x = 8.0;
    backButton_.frame = NSMakeRect(x, top + 8.0, 34.0, 28.0);
    x += 36.0;
    forwardButton_.frame = NSMakeRect(x, top + 8.0, 34.0, 28.0);
    x += 36.0;
    reloadButton_.frame = NSMakeRect(x, top + 8.0, 34.0, 28.0);
    x += 36.0;
    newTabButton_.frame = NSMakeRect(x, top + 8.0, 34.0, 28.0);
    x += 42.0;

    const CGFloat rightWidth = 64.0 + 80.0 + 62.0 + 16.0;
    CGFloat addressWidth = MAX(120.0, width - x - rightWidth);
    addressField_.frame = NSMakeRect(x, top + 8.0, addressWidth, 28.0);
    CGFloat bx = x + addressWidth + 8.0;
    shieldButton_.frame = NSMakeRect(bx, top + 8.0, 64.0, 28.0);
    bx += 68.0;
    downloadsButton_.frame = NSMakeRect(bx, top + 8.0, 80.0, 28.0);
    bx += 84.0;
    shareButton_.frame = NSMakeRect(MIN(bx, width - 62.0), top + 8.0, 58.0, 28.0);

    progressBar_.frame = NSMakeRect(0, top - 2.0, width, 2.0);

    const CGFloat statusHeight = 20.0;
    statusField_.frame = NSMakeRect(10, 3, width - 20.0, 16.0);
    CGFloat contentTop = top - 2.0;
    CGFloat contentHeight = MAX(0.0, contentTop - statusHeight);
    contentView_.frame = NSMakeRect(0, statusHeight, width, contentHeight);
}

- (void)rebuildTabBar
{
    for (NSView* view in [tabBar_.arrangedSubviews copy]) {
        [tabBar_ removeArrangedSubview:view];
        [view removeFromSuperview];
    }
    for (std::size_t i = 0; i < tabs_.size(); ++i) {
        Tab& tab = *tabs_[i];
        std::string title = tab.title.empty() ? (browser::isStartPageUrl(tab.url) ? "Start Page" : hostOrEmpty(tab.url)) : tab.title;
        if (title.empty())
            title = "New Tab";
        if (tab.privateMode)
            title = "Private: " + title;
        NSButton* tabButton = [NSButton buttonWithTitle:ns(title) target:self action:@selector(tabButtonClicked:)];
        tabButton.tag = static_cast<NSInteger>(i);
        tabButton.bezelStyle = NSBezelStyleRounded;
        tabButton.font = [NSFont systemFontOfSize:12];
        tabButton.lineBreakMode = NSLineBreakByTruncatingTail;
        tabButton.toolTip = ns(title);
        tabButton.state = static_cast<int>(i) == activeIndex_ ? NSControlStateValueOn : NSControlStateValueOff;
        [tabButton setContentHuggingPriority:NSLayoutPriorityDefaultLow - 1 forOrientation:NSLayoutConstraintOrientationHorizontal];
        [tabButton setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];

        NSButton* closeButton = [NSButton buttonWithTitle:@"×" target:self action:@selector(tabCloseClicked:)];
        closeButton.tag = static_cast<NSInteger>(i);
        closeButton.bezelStyle = NSBezelStyleRounded;
        closeButton.font = [NSFont systemFontOfSize:12];
        closeButton.toolTip = @"Close Tab";
        [closeButton setContentHuggingPriority:NSLayoutPriorityRequired forOrientation:NSLayoutConstraintOrientationHorizontal];

        NSStackView* item = [[NSStackView alloc] initWithFrame:NSZeroRect];
        item.orientation = NSUserInterfaceLayoutOrientationHorizontal;
        item.spacing = 2.0;
        [item addArrangedSubview:tabButton];
        [item addArrangedSubview:closeButton];
        [tabBar_ addArrangedSubview:item];
    }
}

- (BOOL)windowIsVisible
{
    if (!window_ || !window_.isVisible || window_.isMiniaturized)
        return NO;
    return (window_.occlusionState & NSWindowOcclusionStateVisible) != 0;
}

- (void)updateActiveVisibility
{
    BOOL shown = [self windowIsVisible];
    for (std::size_t i = 0; i < tabs_.size(); ++i) {
        Tab& tab = *tabs_[i];
        if (tab.engine)
            tab.engine->setVisible(static_cast<int>(i) == activeIndex_ && shown);
    }
    Tab* tab = [self activeTabCpp];
    if (tab && tab->engine && shown && webHasFocus_)
        tab->engine->setFocus();
}

- (void)showWindow
{
    [window_ makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    [self layoutChrome];
    [self updateActiveVisibility];
    [self focusWeb];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(0.15 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        [self updateActiveVisibility];
    });
}

- (void)windowDidResize:(NSNotification*)notification
{
    (void)notification;
    [self layoutChrome];
}

- (void)windowDidBecomeKey:(NSNotification*)notification
{
    (void)notification;
    [self updateActiveVisibility];
}

- (void)windowDidMiniaturize:(NSNotification*)notification
{
    (void)notification;
    [self updateActiveVisibility];
}

- (void)windowDidDeminiaturize:(NSNotification*)notification
{
    (void)notification;
    [self updateActiveVisibility];
}

- (void)windowDidChangeOcclusionState:(NSNotification*)notification
{
    (void)notification;
    [self updateActiveVisibility];
}

- (void)windowWillClose:(NSNotification*)notification
{
    if (notification.object == window_) {
        [self shutdown];
        [NSApp terminate:nil];
    }
}

#pragma mark - Menu bar

- (NSMenuItem*)addMenuItem:(NSString*)title toMenu:(NSMenu*)menu actionName:(NSString*)actionName key:(NSString*)key
{
    NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:title action:@selector(menuAction:) keyEquivalent:key ?: @""];
    item.target = self;
    item.representedObject = actionName;
    [menu addItem:item];
    if (actionName)
        [actionMenuItems_ setObject:item forKey:actionName];
    return item;
}

- (void)buildMenuBar
{
    actionMenuItems_ = [NSMutableDictionary dictionary];
    NSMenu* mainMenu = [[NSMenu alloc] initWithTitle:@"MainMenu"];
    NSApp.mainMenu = mainMenu;

    // Application menu
    NSMenuItem* appItem = [[NSMenuItem alloc] initWithTitle:@"GWB" action:nil keyEquivalent:@""];
    [mainMenu addItem:appItem];
    NSMenu* appMenu = [[NSMenu alloc] initWithTitle:@"GWB"];
    [appMenu addItem:[[NSMenuItem alloc] initWithTitle:@"About GWB" action:@selector(orderFrontStandardAboutPanel:) keyEquivalent:@""]];
    [appMenu addItem:[NSMenuItem separatorItem]];
    [self addMenuItem:@"Settings…" toMenu:appMenu actionName:@"preferences" key:@","];
    [appMenu addItem:[NSMenuItem separatorItem]];
    [appMenu addItem:[[NSMenuItem alloc] initWithTitle:@"Hide GWB" action:@selector(hide:) keyEquivalent:@"h"]];
    NSMenuItem* hideOthers = [[NSMenuItem alloc] initWithTitle:@"Hide Others" action:@selector(hideOtherApplications:) keyEquivalent:@"h"];
    hideOthers.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagOption;
    [appMenu addItem:hideOthers];
    [appMenu addItem:[[NSMenuItem alloc] initWithTitle:@"Show All" action:@selector(unhideAllApplications:) keyEquivalent:@""]];
    [appMenu addItem:[NSMenuItem separatorItem]];
    [appMenu addItem:[[NSMenuItem alloc] initWithTitle:@"Quit GWB" action:@selector(terminate:) keyEquivalent:@"q"]];
    appItem.submenu = appMenu;

    // File menu
    NSMenuItem* fileItem = [[NSMenuItem alloc] initWithTitle:@"File" action:nil keyEquivalent:@""];
    [mainMenu addItem:fileItem];
    NSMenu* fileMenu = [[NSMenu alloc] initWithTitle:@"File"];
    [self addMenuItem:@"New Tab" toMenu:fileMenu actionName:@"newTab" key:@"t"];
    [self addMenuItem:@"New Private Tab" toMenu:fileMenu actionName:@"newPrivateTab" key:@"n"];
    [self addMenuItem:@"Open Location…" toMenu:fileMenu actionName:@"focusAddress" key:@"l"];
    [fileMenu addItem:[NSMenuItem separatorItem]];
    [self addMenuItem:@"Close Tab" toMenu:fileMenu actionName:@"closeTab" key:@"w"];
    [self addMenuItem:@"Reopen Closed Tab" toMenu:fileMenu actionName:@"reopenTab" key:@"t"];
    [fileMenu addItem:[NSMenuItem separatorItem]];
    NSMenuItem* importItem = [[NSMenuItem alloc] initWithTitle:@"Import Cookies from Firefox…" action:@selector(importCookies:) keyEquivalent:@""];
    importItem.target = self;
    [fileMenu addItem:importItem];
    NSMenuItem* extItem = [[NSMenuItem alloc] initWithTitle:@"Install Extension…" action:@selector(installExtension:) keyEquivalent:@""];
    extItem.target = self;
    [fileMenu addItem:extItem];
    [fileMenu addItem:[NSMenuItem separatorItem]];
    NSMenuItem* closeWindow = [[NSMenuItem alloc] initWithTitle:@"Close Window" action:@selector(performClose:) keyEquivalent:@"w"];
    closeWindow.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagShift;
    [fileMenu addItem:closeWindow];
    fileItem.submenu = fileMenu;

    // Edit menu
    NSMenuItem* editItem = [[NSMenuItem alloc] initWithTitle:@"Edit" action:nil keyEquivalent:@""];
    [mainMenu addItem:editItem];
    NSMenu* editMenu = [[NSMenu alloc] initWithTitle:@"Edit"];
    [editMenu addItem:[[NSMenuItem alloc] initWithTitle:@"Undo" action:@selector(undo:) keyEquivalent:@"z"]];
    NSMenuItem* redo = [[NSMenuItem alloc] initWithTitle:@"Redo" action:@selector(redo:) keyEquivalent:@"z"];
    redo.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagShift;
    [editMenu addItem:redo];
    [editMenu addItem:[NSMenuItem separatorItem]];
    [editMenu addItem:[[NSMenuItem alloc] initWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"]];
    [editMenu addItem:[[NSMenuItem alloc] initWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"]];
    [editMenu addItem:[[NSMenuItem alloc] initWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"]];
    [editMenu addItem:[[NSMenuItem alloc] initWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"]];
    [editMenu addItem:[NSMenuItem separatorItem]];
    [self addMenuItem:@"Find on Page…" toMenu:editMenu actionName:@"find" key:@"f"];
    [self addMenuItem:@"Find Next" toMenu:editMenu actionName:@"findNext" key:@"g"];
    NSMenuItem* findPrev = [self addMenuItem:@"Find Previous" toMenu:editMenu actionName:@"findPrevious" key:@"g"];
    findPrev.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagShift;
    [self addMenuItem:@"AutoFill Form" toMenu:editMenu actionName:@"autofill" key:@"a"];
    actionMenuItems_[@"autofill"].keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagShift;
    editItem.submenu = editMenu;

    // View menu
    NSMenuItem* viewItem = [[NSMenuItem alloc] initWithTitle:@"View" action:nil keyEquivalent:@""];
    [mainMenu addItem:viewItem];
    NSMenu* viewMenu = [[NSMenu alloc] initWithTitle:@"View"];
    [self addMenuItem:@"Back" toMenu:viewMenu actionName:@"back" key:@"["];
    [self addMenuItem:@"Forward" toMenu:viewMenu actionName:@"forward" key:@"]"];
    [self addMenuItem:@"Reload Page" toMenu:viewMenu actionName:@"reload" key:@"r"];
    NSMenuItem* hardReload = [self addMenuItem:@"Reload Page From Origin" toMenu:viewMenu actionName:@"hardReload" key:@"r"];
    hardReload.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagOption;
    [self addMenuItem:@"Stop Loading" toMenu:viewMenu actionName:@"stop" key:@""];
    [viewMenu addItem:[NSMenuItem separatorItem]];
    [self addMenuItem:@"Zoom In" toMenu:viewMenu actionName:@"zoomIn" key:@"="];
    [self addMenuItem:@"Zoom Out" toMenu:viewMenu actionName:@"zoomOut" key:@"-"];
    [self addMenuItem:@"Actual Size" toMenu:viewMenu actionName:@"zoomReset" key:@"0"];
    [viewMenu addItem:[NSMenuItem separatorItem]];
    [self addMenuItem:@"Show Reader" toMenu:viewMenu actionName:@"readerMode" key:@"r"];
    actionMenuItems_[@"readerMode"].keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagShift;
    [self addMenuItem:@"Allow Blocked Popup" toMenu:viewMenu actionName:@"openBlockedPopup" key:@""];
    [self addMenuItem:@"Share…" toMenu:viewMenu actionName:@"share" key:@"s"];
    actionMenuItems_[@"share"].keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagShift;
    [self addMenuItem:@"Home" toMenu:viewMenu actionName:@"home" key:@"h"];
    actionMenuItems_[@"home"].keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagShift;
    viewItem.submenu = viewMenu;

    // History menu
    NSMenuItem* historyItem = [[NSMenuItem alloc] initWithTitle:@"History" action:nil keyEquivalent:@""];
    [mainMenu addItem:historyItem];
    NSMenu* historyMenu = [[NSMenu alloc] initWithTitle:@"History"];
    [self addMenuItem:@"Show History" toMenu:historyMenu actionName:@"showHistory" key:@"y"];
    [self addMenuItem:@"Show Bookmarks" toMenu:historyMenu actionName:@"showBookmarks" key:@"b"];
    actionMenuItems_[@"showBookmarks"].keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagOption;
    [self addMenuItem:@"Show Reading List" toMenu:historyMenu actionName:@"showReadingList" key:@"l"];
    actionMenuItems_[@"showReadingList"].keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagOption;
    [self addMenuItem:@"Show Downloads" toMenu:historyMenu actionName:@"showDownloads" key:@"j"];
    actionMenuItems_[@"showDownloads"].keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagShift;
    [historyMenu addItem:[NSMenuItem separatorItem]];
    [self addMenuItem:@"Add Bookmark" toMenu:historyMenu actionName:@"addBookmark" key:@"d"];
    [self addMenuItem:@"Add to Reading List" toMenu:historyMenu actionName:@"addToReadingList" key:@"d"];
    actionMenuItems_[@"addToReadingList"].keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagShift;
    historyItem.submenu = historyMenu;

    // Window menu
    NSMenuItem* windowItem = [[NSMenuItem alloc] initWithTitle:@"Window" action:nil keyEquivalent:@""];
    [mainMenu addItem:windowItem];
    NSMenu* windowMenu = [[NSMenu alloc] initWithTitle:@"Window"];
    [windowMenu addItem:[[NSMenuItem alloc] initWithTitle:@"Minimize" action:@selector(performMiniaturize:) keyEquivalent:@"m"]];
    [windowMenu addItem:[[NSMenuItem alloc] initWithTitle:@"Zoom" action:@selector(performZoom:) keyEquivalent:@""]];
    [windowMenu addItem:[NSMenuItem separatorItem]];
    [self addMenuItem:@"Show Next Tab" toMenu:windowMenu actionName:@"nextTab" key:@"\t"];
    actionMenuItems_[@"nextTab"].keyEquivalentModifierMask = NSEventModifierFlagControl;
    [self addMenuItem:@"Show Previous Tab" toMenu:windowMenu actionName:@"previousTab" key:@"\t"];
    actionMenuItems_[@"previousTab"].keyEquivalentModifierMask = NSEventModifierFlagControl | NSEventModifierFlagShift;
    [windowMenu addItem:[NSMenuItem separatorItem]];
    [windowMenu addItem:[[NSMenuItem alloc] initWithTitle:@"Bring All to Front" action:@selector(arrangeInFront:) keyEquivalent:@""]];
    windowItem.submenu = windowMenu;
    NSApp.windowsMenu = windowMenu;

    [self updateMenuShortcuts];
}

- (void)updateMenuShortcuts
{
    for (const auto& action : browser::shortcutActions()) {
        NSMenuItem* item = actionMenuItems_[ns(action.id)];
        if (!item)
            continue;
        if (action.id == "nextTab" || action.id == "previousTab")
            continue; // Control+Tab is set explicitly above; AppKit keeps tabs in the key loop
        std::string spec = ctx_->settings.shortcutFor(action.id);
        std::vector<std::string> bindings = browser::shortcutBindings(spec);
        if (bindings.empty()) {
            item.keyEquivalent = @"";
            continue;
        }
        std::vector<std::string> parts = browser::util::split(bindings.front(), '+');
        NSEventModifierFlags mods = 0;
        std::string keyToken;
        for (const std::string& raw : parts) {
            std::string token = browser::util::trim(raw);
            if (token == "Primary" || token == "Cmd" || token == "Command")
                mods |= NSEventModifierFlagCommand;
            else if (token == "Control" || token == "Ctrl")
                mods |= NSEventModifierFlagControl;
            else if (token == "Alt" || token == "Option" || token == "Opt")
                mods |= NSEventModifierFlagOption;
            else if (token == "Shift")
                mods |= NSEventModifierFlagShift;
            else if (token == "Meta")
                mods |= NSEventModifierFlagCommand;
            else
                keyToken = token;
        }
        if (mods == 0 || keyToken.empty()) {
            item.keyEquivalent = @"";
            continue;
        }
        unichar special = 0;
        if (keyToken == "Escape") special = 0x1B;
        else if (keyToken == "Tab") special = '\t';
        else if (keyToken == "Enter") special = '\r';
        else if (keyToken == "Left") special = NSLeftArrowFunctionKey;
        else if (keyToken == "Right") special = NSRightArrowFunctionKey;
        else if (keyToken == "Up") special = NSUpArrowFunctionKey;
        else if (keyToken == "Down") special = NSDownArrowFunctionKey;
        else if (keyToken == "Space") special = ' ';
        else if (keyToken == "Home") special = NSHomeFunctionKey;
        else if (keyToken == "End") special = NSEndFunctionKey;
        else if (keyToken == "PageUp") special = NSPageUpFunctionKey;
        else if (keyToken == "PageDown") special = NSPageDownFunctionKey;
        else if (keyToken == "Delete") special = NSDeleteFunctionKey;
        else if (keyToken == "Backspace") special = NSBackspaceCharacter;
        else if (keyToken == "Plus") special = '+';
        else if (keyToken == "Minus") special = '-';
        else if (keyToken.size() >= 2 && keyToken[0] == 'F') {
            int n = std::atoi(keyToken.c_str() + 1);
            if (n >= 1 && n <= 12)
                special = static_cast<unichar>(NSF1FunctionKey + n - 1);
        }
        if (special != 0) {
            item.keyEquivalent = [NSString stringWithCharacters:&special length:1];
            item.keyEquivalentModifierMask = mods;
        } else if (keyToken.size() == 1) {
            unichar c = static_cast<unichar>(std::tolower(static_cast<unsigned char>(keyToken[0])));
            item.keyEquivalent = [NSString stringWithCharacters:&c length:1];
            item.keyEquivalentModifierMask = mods;
        } else {
            item.keyEquivalent = @"";
        }
    }
}

#pragma mark - Tab lifecycle

- (Tab*)activeTabCpp
{
    if (activeIndex_ < 0 || activeIndex_ >= static_cast<int>(tabs_.size()))
        return nullptr;
    return tabs_[static_cast<std::size_t>(activeIndex_)].get();
}

- (Tab*)tabWithIdCpp:(int)tabId
{
    for (auto& tab : tabs_) {
        if (tab->id == tabId)
            return tab.get();
    }
    return nullptr;
}

- (int)indexOfTabCpp:(Tab*)tab
{
    for (std::size_t i = 0; i < tabs_.size(); ++i) {
        if (tabs_[i].get() == tab)
            return static_cast<int>(i);
    }
    return -1;
}

- (void)ensureEngineForTab:(Tab*)tabPtr
{
    Tab& tab = *tabPtr;
    if (tab.engine)
        return;
    browser::EngineOptions options;
    options.privateMode = tab.privateMode;
    options.javaScript = ctx_->settings.enableJavaScript;
    options.blockPopups = ctx_->settings.blockPopups;
    options.blockCrossSiteTracking = ctx_->settings.blockCrossSiteTracking;
    // Persistent tabs pass the data directory when extensions are enabled: WKWebViewEngine
    // loads native WKWebExtension extensions from <dataDirectory>/extensions on macOS 15.4+
    // and stores favicons there. Private tabs and disabled extensions get no extension host.
    options.dataDirectory = (tab.privateMode || !ctx_->settings.enableExtensions) ? std::string() : ctx_->paths.dataDir;
    options.contentBlockerJson = ctx_->settings.enableContentBlocker ? ctx_->combinedContentBlockerJson() : std::string();
    options.userAgent = ctx_->settings.userAgent;
    tab.engine = browser::createBrowserEngine(options);
    if (!tab.engine) {
        [self showStatus:@"Could not create a WebKit web view." duration:6000];
        return;
    }

    __unsafe_unretained GWBWindowController* controller = self;
    Tab* t = tabPtr;
    browser::EngineCallbacks cb;
    cb.onLoadStarted = [controller, t]() { [controller tabLoadStarted:t->id]; };
    cb.onProgress = [controller, t](double value) { [controller tab:t->id progress:value]; };
    cb.onUrlChanged = [controller, t](const std::string& url) { [controller tab:t->id urlChanged:ns(url)]; };
    cb.onTitleChanged = [controller, t](const std::string& title) { [controller tab:t->id titleChanged:ns(title)]; };
    cb.onLoadingChanged = [controller, t](bool loading) { [controller tab:t->id loadingChanged:loading ? YES : NO]; };
    cb.onNavigationStateChanged = [controller, t](bool canBack, bool canForward) {
        [controller tab:t->id navigationCanGoBack:canBack ? YES : NO canGoForward:canForward ? YES : NO];
    };
    cb.onHoverLink = [controller](const std::string& link) { [controller setHoverLink:ns(link)]; };
    cb.onLoadFinished = [controller, t](bool ok, const std::string& error) {
        [controller tab:t->id loadFinished:ok ? YES : NO error:ns(error)];
    };
    cb.onNewTabRequested = [controller, t](const std::string& url, bool, bool foreground) {
        [controller openNewTabWithURL:ns(url) foreground:foreground ? YES : NO privateMode:t->privateMode ? YES : NO];
    };
    cb.onPopupBlocked = [controller, t](const std::string& url) { [controller tab:t->id popupBlocked:ns(url)]; };
    cb.onNavigationPolicy = [controller](const std::string& url, bool isMainFrame, bool userGesture) -> bool {
        return [controller shouldAllowNavigation:ns(url) isMainFrame:isMainFrame ? YES : NO userGesture:userGesture ? YES : NO] == YES;
    };
    cb.onDownloadRequested = [controller](const std::string& url, const std::string& filename, const std::string& mime) -> std::string {
        NSString* destination = [controller downloadDestinationForURL:ns(url) filename:ns(filename) mime:ns(mime)];
        return destination ? stds(destination) : std::string();
    };
    cb.onDownloadProgress = [controller](const std::string& url, const std::string& path, long long received, long long total, bool finished, bool ok, const std::string& error) {
        [controller downloadProgressForURL:ns(url) path:ns(path) received:received total:total finished:finished ? YES : NO ok:ok ? YES : NO error:ns(error)];
    };
    cb.onScriptDialog = [controller](const browser::ScriptDialogRequest& request, bool& accepted, std::string& response) -> bool {
        return [controller handleScriptDialog:&request accepted:&accepted response:&response] == YES;
    };
    cb.onKeyEvent = [controller](const std::string& eventSpec, const std::string&) -> bool {
        return [controller handlePortableKeySpec:ns(eventSpec)] == YES;
    };
    cb.onPageFocused = [controller]() { [controller pageFocused]; };
    cb.onSchemeRequest = [controller, t](const std::string& url, std::string& mime, std::string& body) -> bool {
        if (browser::schemeFromUrl(url) == browser::kStartScheme) {
            if (url.rfind("safari-start://start", 0) != 0)
                return false;
            NSString* html = [controller startPageHTMLForTabId:t->id];
            mime = "text/html; charset=utf-8";
            body = stds(html);
            return true;
        }
        return false;
    };
    cb.onProcessTerminated = [controller, t](const std::string& reason) {
        [controller webProcessTerminatedForTab:t->id reason:ns(reason)];
    };
    // onFaviconChanged is intentionally left unset: without it WKWebViewEngine skips favicon
    // downloads, which saves network and CPU on low-end machines.

    tab.engine->setCallbacks(std::move(cb));
    tab.engine->attachTo(browser::NativeHandle((__bridge void*)contentView_));
    tab.engine->setBounds(0, 0, static_cast<int>(contentView_.bounds.size.width), static_cast<int>(contentView_.bounds.size.height));
    tab.engine->setZoom(tab.zoom);
    tab.engine->setVisible(false);

    if (!tab.loadStarted) {
        if (tab.loadTarget.empty() || browser::isStartPageUrl(tab.loadTarget)) {
            tab.engine->loadUrl("safari-start://start");
            tab.loadStarted = true;
        } else {
            tab.loadStarted = true;
            tab.pendingUrl = tab.loadTarget;
            tab.url = tab.loadTarget;
            tab.engine->loadUrl(tab.loadTarget);
        }
    }
}

- (void)loadStartPageForTab:(Tab*)tabPtr
{
    Tab& tab = *tabPtr;
    tab.url = browser::kStartPageUrl;
    tab.title = "Start Page";
    tab.pendingUrl.clear();
    tab.canBack = false;
    tab.canForward = false;
    tab.readerActive = false;
    tab.findQuery.clear();
    if (!tab.engine) {
        tab.loadTarget.clear();
        tab.loadStarted = false;
        if ([self indexOfTabCpp:tabPtr] == activeIndex_)
            [self ensureEngineForTab:tabPtr];
    } else {
        tab.loadStarted = true;
        tab.engine->loadUrl("safari-start://start");
    }
    if ([self indexOfTabCpp:tabPtr] == activeIndex_) {
        [self updateChrome];
        [self rebuildTabBar];
        [self layoutChrome];
    }
    [self saveSessionState];
}

- (void)navigateTab:(Tab*)tabPtr to:(NSString*)inputString
{
    Tab& tab = *tabPtr;
    std::string text = browser::util::trim(stds(inputString));
    if (text.empty())
        return;
    if (browser::isStartPageUrl(text) || text == "about:start") {
        [self loadStartPageForTab:tabPtr];
        return;
    }
    browser::AddressInput parsed = browser::classifyInput(text, ctx_->settings.searchEngine);
    if (parsed.kind == browser::InputKind::StartPage) {
        [self loadStartPageForTab:tabPtr];
        return;
    }
    std::string target = parsed.url.empty() ? text : parsed.url;
    tab.loadTarget = target;
    tab.pendingUrl = target;
    tab.url = target;
    tab.title = hostOrEmpty(target);
    if (tab.title.empty())
        tab.title = "New Tab";
    tab.readerActive = false;
    tab.findQuery.clear();
    if (!tab.engine) {
        tab.loadStarted = false;
        [self ensureEngineForTab:tabPtr];
    } else {
        tab.loadStarted = true;
        tab.engine->loadUrl(target);
    }
    if ([self indexOfTabCpp:tabPtr] == activeIndex_) {
        [self updateChrome];
        [self rebuildTabBar];
    }
    [self saveSessionState];
}

- (Tab*)createTabWithInput:(NSString*)inputString foreground:(bool)foreground privateMode:(bool)privateMode
{
    auto tab = std::make_unique<Tab>();
    tab->id = nextTabId_++;
    tab->privateMode = privateMode;
    tab->zoom = ctx_->settings.defaultZoom;
    std::string text = browser::util::trim(stds(inputString));
    if (text.empty() || browser::isStartPageUrl(text) || text == "about:start") {
        tab->url = browser::kStartPageUrl;
        tab->title = "Start Page";
        tab->loadTarget.clear();
    } else {
        tab->url = text;
        tab->loadTarget = text;
        tab->title = hostOrEmpty(text);
        if (tab->title.empty())
            tab->title = "New Tab";
    }
    Tab* raw = tab.get();
    tabs_.push_back(std::move(tab));
    [self ensureEngineForTab:raw];
    int index = static_cast<int>(tabs_.size()) - 1;
    [self rebuildTabBar];
    [self layoutChrome];
    if (foreground) {
        [self selectTabAtIndex:index];
    } else if (activeIndex_ < 0) {
        [self selectTabAtIndex:index];
    } else {
        [self updateActiveVisibility];
    }
    [self saveSessionState];
    return raw;
}

- (void)selectTabAtIndex:(int)index
{
    if (index < 0 || index >= static_cast<int>(tabs_.size()))
        return;
    activeIndex_ = index;
    Tab* tab = tabs_[static_cast<std::size_t>(index)].get();
    if (!tab->engine)
        [self ensureEngineForTab:tab];
    [self rebuildTabBar];
    [self layoutChrome];
    [self updateChrome];
    [self updateActiveVisibility];
    [self focusWeb];
    [self saveSessionState];
}

- (void)closeTabAtIndex:(int)index
{
    if (index < 0 || index >= static_cast<int>(tabs_.size()))
        return;
    Tab& tab = *tabs_[static_cast<std::size_t>(index)];
    if (!browser::isStartPageUrl(tab.url) && !tab.url.empty())
        closedTabs_.push_back({ tab.url, tab.title, tab.privateMode });
    if (closedTabs_.size() > 20)
        closedTabs_.erase(closedTabs_.begin());
    if (tabs_.size() == 1) {
        [self shutdown];
        [window_ performClose:nil];
        return;
    }
    tabs_.erase(tabs_.begin() + index);
    if (activeIndex_ > index)
        --activeIndex_;
    else if (activeIndex_ == index)
        activeIndex_ = std::min(index, static_cast<int>(tabs_.size()) - 1);
    [self selectTabAtIndex:activeIndex_];
}

- (void)restoreOrStartTabs
{
    bool restored = false;
    if (ctx_->settings.restoreSession && ctx_->session.hasSavedSession() && initialUrls_.empty()) {
        const std::vector<browser::SessionTab>& saved = ctx_->session.tabs();
        if (!saved.empty()) {
            restoringSession_ = true;
            for (const browser::SessionTab& item : saved) {
                auto tab = std::make_unique<Tab>();
                tab->id = nextTabId_++;
                tab->privateMode = item.privateMode;
                tab->zoom = ctx_->settings.defaultZoom;
                if (item.url.empty() || browser::isStartPageUrl(item.url)) {
                    tab->url = browser::kStartPageUrl;
                    tab->title = "Start Page";
                    tab->loadTarget.clear();
                } else {
                    tab->url = item.url;
                    tab->title = item.title.empty() ? hostOrEmpty(item.url) : item.title;
                    tab->loadTarget = item.url;
                }
                tabs_.push_back(std::move(tab));
            }
            activeIndex_ = std::max(0, std::min(ctx_->session.activeIndex(), static_cast<int>(tabs_.size()) - 1));
            restoringSession_ = false;
            [self rebuildTabBar];
            [self layoutChrome];
            [self selectTabAtIndex:activeIndex_];
            restored = true;
        }
    }
    if (!restored) {
        if (!initialUrls_.empty()) {
            for (std::size_t i = 0; i < initialUrls_.size(); ++i) {
                browser::AddressInput parsed = browser::classifyInput(initialUrls_[i], ctx_->settings.searchEngine);
                std::string target = parsed.kind == browser::InputKind::StartPage ? std::string() : parsed.url;
                [self createTabWithInput:ns(target) foreground:(i == 0) privateMode:initialPrivate_];
            }
        } else {
            [self createTabWithInput:@"" foreground:true privateMode:initialPrivate_];
        }
    }
}

- (void)saveSessionState
{
    if (restoringSession_ || shutDown_ || !ctx_)
        return;
    if (!ctx_->settings.restoreSession) {
        ctx_->session.clear();
        return;
    }
    std::vector<browser::SessionTab> saved;
    for (const auto& tab : tabs_) {
        browser::SessionTab item;
        item.url = tab->url;
        item.title = tab->title;
        item.privateMode = tab->privateMode;
        saved.push_back(item);
    }
    ctx_->session.save(saved, std::max(0, activeIndex_));
}

- (void)openURLs:(NSArray<NSURL*>*)urls
{
    for (NSURL* url in urls) {
        std::string text = stds(url.absoluteString);
        if (text.empty())
            continue;
        [self createTabWithInput:ns(text) foreground:true privateMode:initialPrivate_];
    }
}

#pragma mark - Engine callbacks

- (void)tabLoadStarted:(int)tabId
{
    Tab* tab = [self tabWithIdCpp:tabId];
    if (!tab)
        return;
    tab->loading = true;
    tab->progress = 0.05;
    tab->pendingUrl.clear();
    if ([self indexOfTabCpp:tab] == activeIndex_)
        [self updateChrome];
}

- (void)tab:(int)tabId progress:(double)value
{
    Tab* tab = [self tabWithIdCpp:tabId];
    if (!tab)
        return;
    tab->progress = value;
    if ([self indexOfTabCpp:tab] == activeIndex_) {
        progressBar_.hidden = !tab->loading;
        progressBar_.doubleValue = value;
    }
}

- (void)tab:(int)tabId urlChanged:(NSString*)url
{
    Tab* tab = [self tabWithIdCpp:tabId];
    if (!tab)
        return;
    std::string value = stds(url);
    if (value.empty())
        return;
    if (value == "about:blank" && !tab->pendingUrl.empty())
        return;
    if (browser::schemeFromUrl(value) == browser::kStartScheme)
        value = browser::kStartPageUrl;
    if (value == "about:blank" && tab->pendingUrl.empty() && tab->url.empty())
        return;
    tab->url = value;
    tab->pendingUrl.clear();
    if ([self indexOfTabCpp:tab] == activeIndex_) {
        [self updateAddressDisplay];
        [self rebuildTabBar];
    }
    [self saveSessionState];
}

- (void)tab:(int)tabId titleChanged:(NSString*)title
{
    Tab* tab = [self tabWithIdCpp:tabId];
    if (!tab)
        return;
    std::string value = stds(title);
    if (value.empty())
        return;
    tab->title = value;
    [self rebuildTabBar];
    if ([self indexOfTabCpp:tab] == activeIndex_)
        [self updateChrome];
    [self saveSessionState];
}

- (void)tab:(int)tabId loadingChanged:(BOOL)loading
{
    Tab* tab = [self tabWithIdCpp:tabId];
    if (!tab)
        return;
    tab->loading = loading == YES;
    if (!tab->loading)
        tab->progress = 0.0;
    if ([self indexOfTabCpp:tab] == activeIndex_)
        [self updateChrome];
}

- (void)tab:(int)tabId navigationCanGoBack:(BOOL)canBack canGoForward:(BOOL)canGoForward
{
    Tab* tab = [self tabWithIdCpp:tabId];
    if (!tab)
        return;
    tab->canBack = canBack == YES;
    tab->canForward = canGoForward == YES;
    if ([self indexOfTabCpp:tab] == activeIndex_)
        [self updateChrome];
}

- (void)tab:(int)tabId loadFinished:(BOOL)ok error:(NSString*)error
{
    Tab* tab = [self tabWithIdCpp:tabId];
    if (!tab)
        return;
    tab->loading = false;
    tab->progress = ok ? 1.0 : 0.0;
    if (ok && (browser::isHttpUrl(tab->url) || browser::isHttpsUrl(tab->url))) {
        browser::HistoryStore& history = ctx_->historyFor(tab->privateMode);
        history.addVisit(tab->url, tab->title);
        history.save();
    }
    if (!ok && error.length > 0)
        [self showStatus:[NSString stringWithFormat:@"Load failed: %@", error] duration:6000];
    if ([self indexOfTabCpp:tab] == activeIndex_) {
        [self updateChrome];
        [self rebuildTabBar];
    }
    [self saveSessionState];
}

- (void)tab:(int)tabId popupBlocked:(NSString*)url
{
    Tab* tab = [self tabWithIdCpp:tabId];
    if (!tab)
        return;
    tab->blockedPopup = stds(url);
    if ([self indexOfTabCpp:tab] == activeIndex_ && tab->blockedPopup.size()) {
        std::string host = hostOrEmpty(tab->blockedPopup);
        [self showStatus:[NSString stringWithFormat:@"Popup blocked: %@ (View > Allow Blocked Popup)", ns(host.empty() ? tab->blockedPopup : host)] duration:6000];
    }
}

- (void)setHoverLink:(NSString*)link
{
    [statusTimer_ invalidate];
    statusTimer_ = nil;
    hoverLink_ = stds(link);
    statusField_.stringValue = link ? link : @"";
}

- (void)pageFocused
{
    webHasFocus_ = true;
}

- (void)openNewTabWithURL:(NSString*)url foreground:(BOOL)foreground privateMode:(BOOL)privateMode
{
    std::string value = stds(url);
    if (value.empty())
        return;
    [self createTabWithInput:url foreground:foreground == YES privateMode:privateMode == YES];
}

- (void)webProcessTerminatedForTab:(int)tabId reason:(NSString*)reason
{
    Tab* tab = [self tabWithIdCpp:tabId];
    if (!tab)
        return;
    tab->loading = false;
    long long now = browser::util::nowMillis();
    if (now - tab->lastCrashMs > 20000)
        tab->crashCount = 0;
    tab->lastCrashMs = now;
    ++tab->crashCount;
    if (tab->crashCount > 2) {
        [self showStatus:@"This page stopped working several times. Reload the tab to try again." duration:8000];
        return;
    }
    [self showStatus:[NSString stringWithFormat:@"%@ — restoring the page", reason ?: @"Web process stopped"] duration:5000];
    std::string target = browser::isStartPageUrl(tab->url) ? std::string() : tab->url;
    bool wasActive = [self indexOfTabCpp:tab] == activeIndex_;
    // Destroying the engine from inside its own callback would free the object while it is still
    // running; defer the restart to the next main-loop turn.
    __unsafe_unretained GWBWindowController* controller = self;
    NSString* targetString = ns(target);
    dispatch_async(dispatch_get_main_queue(), ^{
        [controller restartTabAfterCrash:tabId target:targetString wasActive:wasActive ? YES : NO];
    });
}

- (void)restartTabAfterCrash:(int)tabId target:(NSString*)target wasActive:(BOOL)wasActive
{
    Tab* tab = [self tabWithIdCpp:tabId];
    if (!tab)
        return;
    tab->engine.reset();
    tab->loadStarted = false;
    tab->loadTarget = stds(target);
    if (wasActive == YES || [self indexOfTabCpp:tab] == activeIndex_) {
        [self ensureEngineForTab:tab];
        [self updateActiveVisibility];
        [self updateChrome];
        [self rebuildTabBar];
    }
}

#pragma mark - Navigation policy, scheme, dialogs

- (NSString*)startPageHTMLForTabId:(int)tabId
{
    Tab* tab = [self tabWithIdCpp:tabId];
    if (!tab)
        tab = [self activeTabCpp];
    if (!tab)
        return @"";
    browser::page_scripts::StartPageData data;
    data.privateMode = tab->privateMode;
    data.searchEngine = ctx_->settings.searchEngine;
    data.platform = "macos";
    data.lean = false;
    if (!tab->privateMode)
        data.topSites = ctx_->history.topSites(lowEnd_ ? 6 : 12);
    if (ctx_->settings.bookmarksBarVisible)
        data.bookmarksBar = ctx_->bookmarks.bookmarksIn(browser::BookmarkStore::kBookmarksBarId);
    AppContext* context = ctx_.get();
    auto shortcut = [&data, context](const std::string& action) {
        std::string text = browser::displayShortcut(context->settings.shortcutFor(action), "macos");
        if (!text.empty())
            data.shortcutDisplay[action] = text;
    };
    shortcut("newTab");
    shortcut("newPrivateTab");
    shortcut("showHistory");
    shortcut("showBookmarks");
    shortcut("showReadingList");
    shortcut("showDownloads");
    shortcut("preferences");
    return ns(browser::page_scripts::startPageHtml(data));
}

- (void)handleInternalLink:(NSString*)urlString
{
    std::string rest = stds(urlString);
    const std::string prefix = browser::kStartScheme;
    if (rest.rfind(prefix, 0) == 0)
        rest = rest.substr(prefix.size());
    while (!rest.empty() && (rest[0] == ':' || rest[0] == '/'))
        rest.erase(0, 1);
    std::size_t cut = rest.find_first_of("?#");
    if (cut != std::string::npos)
        rest = rest.substr(0, cut);
    if (rest == "history")
        [self openListPanel:kListModeHistory];
    else if (rest == "bookmarks")
        [self openListPanel:kListModeBookmarks];
    else if (rest == "reading-list")
        [self openListPanel:kListModeReading];
    else if (rest == "downloads")
        [self openListPanel:kListModeDownloads];
    else if (rest == "settings")
        [self showSettingsPanel:nil];
    else if (rest == "private-tab")
        [self createTabWithInput:@"" foreground:true privateMode:true];
}

- (BOOL)shouldAllowNavigation:(NSString*)url isMainFrame:(BOOL)isMainFrame userGesture:(BOOL)userGesture
{
    (void)isMainFrame;
    (void)userGesture;
    std::string value = stds(url);
    if (value.empty())
        return YES;
    std::string scheme = browser::schemeFromUrl(value);
    if (scheme == browser::kStartScheme) {
        if (value.rfind("safari-start://start", 0) == 0)
            return YES;
        __unsafe_unretained GWBWindowController* controller = self;
        dispatch_async(dispatch_get_main_queue(), ^{
            [controller handleInternalLink:ns(value)];
        });
        return NO;
    }
    if (scheme == browser::kExtensionScheme)
        return YES;
    if (scheme == "http" || scheme == "https" || scheme == "file" || scheme == "data" || scheme == "blob" || scheme == "about" || scheme == "javascript" || scheme == "view-source") {
        if (browser::isWebUrl(value) && ctx_->settings.enableContentBlocker && !ctx_->settings.isBlockerAllowed(browser::hostFromUrl(value))
            && ctx_->blocker.shouldBlock(value, value, "document")) {
            [self showStatus:[NSString stringWithFormat:@"Blocked by content blocker: %@", ns(browser::hostFromUrl(value))] duration:5000];
            return NO;
        }
        return YES;
    }
    if (scheme == "mailto" || scheme == "tel" || scheme == "sms" || scheme == "magnet") {
        NSURL* target = [NSURL URLWithString:ns(value)];
        if (target)
            [[NSWorkspace sharedWorkspace] openURL:target];
        return NO;
    }
    if (scheme.empty())
        return YES;
    [self showStatus:[NSString stringWithFormat:@"This browser cannot open “%@:” links", ns(scheme)] duration:5000];
    return NO;
}

- (BOOL)handleScriptDialog:(const browser::ScriptDialogRequest*)requestPtr accepted:(bool*)acceptedPtr response:(std::string*)responsePtr
{
    const browser::ScriptDialogRequest& request = *requestPtr;
    bool& accepted = *acceptedPtr;
    std::string& response = *responsePtr;
    NSString* origin = ns(browser::hostFromUrl(request.url));
    if (origin.length == 0)
        origin = @"GWB";
    NSString* message = ns(request.message);
    accepted = true;
    switch (request.type) {
    case browser::ScriptDialogType::Alert: {
        NSAlert* alert = [[NSAlert alloc] init];
        alert.messageText = origin;
        alert.informativeText = message;
        [alert addButtonWithTitle:@"OK"];
        [alert runModal];
        accepted = true;
        return YES;
    }
    case browser::ScriptDialogType::Confirm:
    case browser::ScriptDialogType::BeforeUnload: {
        NSAlert* alert = [[NSAlert alloc] init];
        alert.messageText = origin;
        alert.informativeText = request.type == browser::ScriptDialogType::BeforeUnload
            ? @"Leave site?\nChanges you made may not be saved."
            : message;
        if (request.type == browser::ScriptDialogType::BeforeUnload)
            alert.alertStyle = NSAlertStyleWarning;
        [alert addButtonWithTitle:request.type == browser::ScriptDialogType::BeforeUnload ? @"Leave" : @"OK"];
        [alert addButtonWithTitle:request.type == browser::ScriptDialogType::BeforeUnload ? @"Stay" : @"Cancel"];
        accepted = [alert runModal] == NSAlertFirstButtonReturn;
        return YES;
    }
    case browser::ScriptDialogType::Prompt: {
        NSAlert* alert = [[NSAlert alloc] init];
        alert.messageText = origin;
        alert.informativeText = message;
        [alert addButtonWithTitle:@"OK"];
        [alert addButtonWithTitle:@"Cancel"];
        NSTextField* field = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 280, 24)];
        field.stringValue = ns(request.defaultText);
        alert.accessoryView = field;
        alert.window.initialFirstResponder = field;
        NSModalResponse result = [alert runModal];
        accepted = result == NSAlertFirstButtonReturn;
        response = accepted ? stds(field.stringValue) : std::string();
        return YES;
    }
    }
    return NO;
}

- (void)showStatus:(NSString*)text duration:(NSTimeInterval)seconds
{
    if (!statusField_)
        return;
    NSString* value = text ?: @"";
    if (hoverLink_.size() && value.length == 0)
        return;
    statusField_.stringValue = value;
    [statusTimer_ invalidate];
    statusTimer_ = nil;
    if (seconds > 0.0 && value.length > 0) {
        __unsafe_unretained GWBWindowController* controller = self;
        statusTimer_ = [NSTimer scheduledTimerWithTimeInterval:seconds repeats:NO block:^(NSTimer* timer) {
            (void)timer;
            [controller showStatus:@"" duration:0];
        }];
    }
}

#pragma mark - Chrome updates

- (void)updateAddressDisplay
{
    if (!addressField_)
        return;
    if (addressEditing_)
        return;
    Tab* tab = [self activeTabCpp];
    if (!tab) {
        updatingAddress_ = YES;
        addressField_.stringValue = @"";
        updatingAddress_ = NO;
        return;
    }
    updatingAddress_ = YES;
    if (browser::isStartPageUrl(tab->url))
        addressField_.stringValue = @"";
    else
        addressField_.stringValue = ns(browser::displayAddress(tab->url, ctx_->settings.showFullUrl));
    updatingAddress_ = NO;
}

- (void)updateChrome
{
    Tab* tab = [self activeTabCpp];
    backButton_.enabled = tab && tab->canBack;
    forwardButton_.enabled = tab && tab->canForward;
    reloadButton_.title = (tab && tab->loading) ? @"×" : @"↻";
    reloadButton_.toolTip = (tab && tab->loading) ? @"Stop Loading" : @"Reload";
    progressBar_.hidden = !(tab && tab->loading);
    progressBar_.doubleValue = tab ? tab->progress : 0.0;
    [self updateAddressDisplay];
    if (tab && !browser::isStartPageUrl(tab->url) && !tab->title.empty())
        window_.title = [NSString stringWithFormat:@"%@%@ — GWB", tab->privateMode ? @"Private: " : @"", ns(tab->title)];
    else
        window_.title = tab && tab->privateMode ? @"Private — GWB" : @"GWB";
}

- (void)focusWeb
{
    webHasFocus_ = true;
    Tab* tab = [self activeTabCpp];
    if (tab && tab->engine && [self windowIsVisible])
        tab->engine->setFocus();
}

- (void)focusAddressBar
{
    addressEditing_ = true;
    webHasFocus_ = false;
    [window_ makeFirstResponder:addressField_];
    [addressField_ selectText:nil];
}

#pragma mark - Text field delegate and actions

- (void)controlTextDidBeginEditing:(NSNotification*)notification
{
    if (notification.object == addressField_) {
        addressEditing_ = true;
        webHasFocus_ = false;
    }
}

- (void)controlTextDidEndEditing:(NSNotification*)notification
{
    if (notification.object == addressField_) {
        addressEditing_ = false;
        [self updateAddressDisplay];
    }
}

- (void)controlTextDidChange:(NSNotification*)notification
{
    if (notification.object == findField_) {
        [self runFindFromField:YES];
    } else if (notification.object == listSearchField_) {
        [self refreshListPanel];
    } else if (notification.object == addressField_) {
        addressEditing_ = true;
    }
}

- (BOOL)control:(NSControl*)control textView:(NSTextView*)textView doCommandBySelector:(SEL)commandSelector
{
    (void)textView;
    if (control == addressField_ && commandSelector == @selector(cancelOperation:)) {
        addressEditing_ = false;
        [self updateAddressDisplay];
        [self focusWeb];
        return YES;
    }
    return NO;
}

- (void)addressEntered:(id)sender
{
    (void)sender;
    std::string text = browser::util::trim(stds(addressField_.stringValue));
    addressEditing_ = false;
    Tab* tab = [self activeTabCpp];
    if (!tab) {
        [self createTabWithInput:ns(text) foreground:true privateMode:initialPrivate_];
        return;
    }
    if (text.empty()) {
        [self updateAddressDisplay];
        [self focusWeb];
        return;
    }
    [self navigateTab:tab to:ns(text)];
    webHasFocus_ = true;
    [window_ makeFirstResponder:contentView_];
    [self focusWeb];
}

- (void)doActionName:(NSString*)name
{
    [self performShortcutAction:name];
}

- (void)menuAction:(id)sender
{
    if ([sender isKindOfClass:[NSMenuItem class]]) {
        id represented = [(NSMenuItem*)sender representedObject];
        if ([represented isKindOfClass:[NSString class]])
            [self doActionName:(NSString*)represented];
    }
}

- (void)buttonAction:(id)sender
{
    if ([sender isKindOfClass:[NSButton class]]) {
        NSString* identifier = [(NSButton*)sender identifier];
        if (identifier)
            [self doActionName:identifier];
    }
}

- (void)tabButtonClicked:(id)sender
{
    [self selectTabAtIndex:static_cast<int>([(NSButton*)sender tag])];
}

- (void)tabCloseClicked:(id)sender
{
    [self closeTabAtIndex:static_cast<int>([(NSButton*)sender tag])];
}

#pragma mark - Actions

- (void)performShortcutAction:(NSString*)actionIdString
{
    std::string actionId = stds(actionIdString);
    if (actionId == "newTab") {
        [self createTabWithInput:@"" foreground:true privateMode:false];
    } else if (actionId == "newPrivateTab") {
        [self createTabWithInput:@"" foreground:true privateMode:true];
    } else if (actionId == "closeTab") {
        [self closeTabAtIndex:activeIndex_];
    } else if (actionId == "reopenTab") {
        if (!closedTabs_.empty()) {
            ClosedTab item = closedTabs_.back();
            closedTabs_.pop_back();
            [self createTabWithInput:ns(item.url) foreground:true privateMode:item.privateMode];
        }
    } else if (actionId == "nextTab") {
        if (tabs_.size() > 1)
            [self selectTabAtIndex:(activeIndex_ + 1) % static_cast<int>(tabs_.size())];
    } else if (actionId == "previousTab") {
        if (tabs_.size() > 1)
            [self selectTabAtIndex:(activeIndex_ - 1 + static_cast<int>(tabs_.size())) % static_cast<int>(tabs_.size())];
    } else if (actionId == "focusAddress") {
        [self focusAddressBar];
    } else if (actionId == "reload" || actionId == "reloadToggle") {
        Tab* tab = [self activeTabCpp];
        if (tab && tab->engine) {
            if (tab->loading)
                tab->engine->stopLoading();
            else
                tab->engine->reload();
        }
    } else if (actionId == "shield") {
        [self showShieldPanel];
    } else if (actionId == "hardReload") {
        Tab* tab = [self activeTabCpp];
        if (tab && tab->engine)
            tab->engine->reloadIgnoringCache();
    } else if (actionId == "stop") {
        Tab* tab = [self activeTabCpp];
        if (tab && tab->engine)
            tab->engine->stopLoading();
    } else if (actionId == "back") {
        Tab* tab = [self activeTabCpp];
        if (tab && tab->engine)
            tab->engine->goBack();
    } else if (actionId == "forward") {
        Tab* tab = [self activeTabCpp];
        if (tab && tab->engine)
            tab->engine->goForward();
    } else if (actionId == "zoomIn" || actionId == "zoomOut" || actionId == "zoomReset") {
        Tab* tab = [self activeTabCpp];
        if (!tab)
            return;
        if (actionId == "zoomIn")
            tab->zoom = std::min(5.0, tab->zoom * 1.1);
        else if (actionId == "zoomOut")
            tab->zoom = std::max(0.25, tab->zoom / 1.1);
        else
            tab->zoom = 1.0;
        if (tab->engine)
            tab->engine->setZoom(tab->zoom);
        [self showStatus:[NSString stringWithFormat:@"Zoom: %.0f%%", tab->zoom * 100.0] duration:2500];
    } else if (actionId == "find") {
        [self showFindPanel];
    } else if (actionId == "findNext") {
        [self findNextFromCurrentField];
    } else if (actionId == "findPrevious") {
        [self findPreviousFromCurrentField];
    } else if (actionId == "addBookmark") {
        [self addCurrentBookmark];
    } else if (actionId == "addToReadingList") {
        [self addCurrentToReadingList];
    } else if (actionId == "toggleBookmarksBar") {
        ctx_->settings.bookmarksBarVisible = !ctx_->settings.bookmarksBarVisible;
        ctx_->saveAll();
        [self showStatus:ctx_->settings.bookmarksBarVisible ? @"Bookmarks bar shown on Start Page" : @"Bookmarks bar hidden on Start Page" duration:3000];
        [self reloadStartPageIfActive];
    } else if (actionId == "toggleSidebar") {
        [self openListPanel:kListModeBookmarks];
    } else if (actionId == "showHistory") {
        [self openListPanel:kListModeHistory];
    } else if (actionId == "showBookmarks") {
        [self openListPanel:kListModeBookmarks];
    } else if (actionId == "showReadingList") {
        [self openListPanel:kListModeReading];
    } else if (actionId == "showDownloads") {
        [self openListPanel:kListModeDownloads];
    } else if (actionId == "readerMode") {
        [self toggleReader];
    } else if (actionId == "autofill") {
        [self autoFillForm];
    } else if (actionId == "preferences") {
        [self showSettingsPanel:nil];
    } else if (actionId == "share") {
        [self showSharePicker];
    } else if (actionId == "home") {
        Tab* tab = [self activeTabCpp];
        if (tab)
            [self navigateTab:tab to:ns(ctx_->settings.homepage)];
    } else if (actionId == "openBlockedPopup") {
        Tab* tab = [self activeTabCpp];
        if (tab && !tab->blockedPopup.empty()) {
            std::string url = tab->blockedPopup;
            tab->blockedPopup.clear();
            [self createTabWithInput:ns(url) foreground:true privateMode:tab->privateMode];
        } else {
            [self showStatus:@"No blocked popup on this page." duration:3000];
        }
    }
}

- (BOOL)handlePortableKeySpec:(NSString*)eventSpec
{
    std::string spec = stds(eventSpec);
    if (spec.empty())
        return NO;
    for (const browser::ShortcutAction& action : browser::shortcutActions()) {
        if (browser::shortcutMatches(ctx_->settings.shortcutFor(action.id), spec)) {
            [self performShortcutAction:ns(action.id)];
            return YES;
        }
    }
    return NO;
}

- (void)reloadStartPageIfActive
{
    Tab* tab = [self activeTabCpp];
    if (tab && browser::isStartPageUrl(tab->url) && tab->engine)
        tab->engine->loadUrl("safari-start://start");
}

- (void)addCurrentBookmark
{
    Tab* tab = [self activeTabCpp];
    if (!tab || !browser::isWebUrl(tab->url)) {
        [self showStatus:@"This page cannot be bookmarked." duration:3000];
        return;
    }
    if (ctx_->bookmarks.isBookmarked(tab->url)) {
        [self showStatus:@"This page is already bookmarked." duration:3000];
        return;
    }
    std::string title = tab->title.empty() ? hostOrEmpty(tab->url) : tab->title;
    ctx_->bookmarks.addBookmark(tab->url, title, browser::BookmarkStore::kBookmarksBarId);
    ctx_->bookmarks.save();
    [self showStatus:[NSString stringWithFormat:@"Bookmarked %@", ns(title)] duration:3000];
    [self reloadStartPageIfActive];
    if (listMode_ == kListModeBookmarks)
        [self refreshListPanel];
}

- (void)addCurrentToReadingList
{
    Tab* tab = [self activeTabCpp];
    if (!tab || !browser::isWebUrl(tab->url)) {
        [self showStatus:@"This page cannot be added to the Reading List." duration:3000];
        return;
    }
    if (ctx_->bookmarks.readingItemByUrl(tab->url)) {
        [self showStatus:@"This page is already in the Reading List." duration:3000];
        return;
    }
    std::string title = tab->title.empty() ? hostOrEmpty(tab->url) : tab->title;
    ctx_->bookmarks.addToReadingList(tab->url, title);
    ctx_->bookmarks.save();
    [self showStatus:[NSString stringWithFormat:@"Added %@ to the Reading List", ns(title)] duration:3000];
    if (listMode_ == kListModeReading)
        [self refreshListPanel];
}

- (void)toggleReader
{
    Tab* tab = [self activeTabCpp];
    if (!tab || !tab->engine || browser::isStartPageUrl(tab->url)) {
        [self showStatus:@"Reader is not available on this page." duration:3000];
        return;
    }
    __unsafe_unretained GWBWindowController* controller = self;
    int tabId = tab->id;
    std::string theme = ctx_->settings.readerTheme;
    int fontSize = ctx_->settings.readerFontSize;
    bool closing = tab->readerActive;
    std::string script = browser::page_scripts::readerInstallJs() + "\n"
        + (closing ? browser::page_scripts::readerCloseJs() : browser::page_scripts::readerOpenJs(theme, fontSize));
    tab->engine->evaluateJavaScript(script, [controller, tabId, closing](const std::string& value, const std::string& error) {
        (void)value;
        if (!error.empty()) {
            [controller showStatus:@"Reader is not available on this page." duration:3000];
            return;
        }
        Tab* target = [controller tabWithIdCpp:tabId];
        if (target)
            target->readerActive = !closing;
    });
}

- (void)autoFillForm
{
    Tab* tab = [self activeTabCpp];
    if (!tab || !tab->engine)
        return;
    if (!ctx_->settings.autofillEnabled) {
        [self showStatus:@"AutoFill is disabled in Settings." duration:3000];
        return;
    }
    const browser::AutofillProfile* profile = ctx_->autofill.defaultProfile();
    if (!profile || profile->empty()) {
        [self showStatus:@"No AutoFill profile is saved. Add one in autofill.json in the data folder." duration:6000];
        return;
    }
    tab->engine->evaluateJavaScript(browser::page_scripts::autofillFillJs(*profile), nullptr);
    [self showStatus:@"Form filled with your AutoFill profile." duration:3000];
}

- (void)showSharePicker
{
    Tab* tab = [self activeTabCpp];
    if (!tab || !browser::isWebUrl(tab->url)) {
        [self showStatus:@"There is no web page to share." duration:3000];
        return;
    }
    NSMutableArray* items = [NSMutableArray array];
    NSURL* url = [NSURL URLWithString:ns(tab->url)];
    if (url)
        [items addObject:url];
    std::string title = tab->title.empty() ? hostOrEmpty(tab->url) : tab->title;
    if (!title.empty())
        [items addObject:ns(title)];
    if (items.count == 0)
        return;
    sharePicker_ = [[NSSharingServicePicker alloc] initWithItems:items];
    sharePicker_.delegate = self;
    [sharePicker_ showRelativeToRect:shareButton_.bounds ofView:shareButton_ preferredEdge:NSRectEdgeMinY];
}

#pragma mark - Find on page

- (void)showFindPanel
{
    if (!findWindow_) {
        findWindow_ = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, 430, 78)
                                                 styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskUtilityWindow)
                                                   backing:NSBackingStoreBuffered
                                                     defer:NO];
        findWindow_.title = @"Find on Page";
        findWindow_.releasedWhenClosed = NO;
        findWindow_.floatingPanel = YES;
        findWindow_.hidesOnDeactivate = NO;
        findWindow_.delegate = self;

        findField_ = [[NSTextField alloc] initWithFrame:NSMakeRect(12, 44, 406, 24)];
        findField_.placeholderString = @"Search on page";
        findField_.delegate = self;
        findField_.target = self;
        findField_.action = @selector(findFieldChanged:);
        [findWindow_.contentView addSubview:findField_];

        findLabel_ = [NSTextField labelWithString:@""];
        findLabel_.frame = NSMakeRect(12, 12, 180, 18);
        findLabel_.font = [NSFont systemFontOfSize:11];
        findLabel_.textColor = [NSColor secondaryLabelColor];
        [findWindow_.contentView addSubview:findLabel_];

        NSButton* prev = [NSButton buttonWithTitle:@"Previous" target:self action:@selector(findButtonAction:)];
        prev.identifier = @"findPrevious";
        prev.frame = NSMakeRect(196, 8, 76, 26);
        prev.bezelStyle = NSBezelStyleRounded;
        prev.font = [NSFont systemFontOfSize:11];
        [findWindow_.contentView addSubview:prev];
        NSButton* next = [NSButton buttonWithTitle:@"Next" target:self action:@selector(findButtonAction:)];
        next.identifier = @"findNext";
        next.frame = NSMakeRect(276, 8, 58, 26);
        next.bezelStyle = NSBezelStyleRounded;
        next.font = [NSFont systemFontOfSize:11];
        [findWindow_.contentView addSubview:next];
        NSButton* done = [NSButton buttonWithTitle:@"Done" target:self action:@selector(findButtonAction:)];
        done.identifier = @"findDone";
        done.frame = NSMakeRect(338, 8, 80, 26);
        done.bezelStyle = NSBezelStyleRounded;
        done.font = [NSFont systemFontOfSize:11];
        [findWindow_.contentView addSubview:done];
    }
    Tab* tab = [self activeTabCpp];
    if (tab)
        findField_.stringValue = ns(tab->findQuery);
    [findWindow_ center];
    [findWindow_ makeKeyAndOrderFront:nil];
    [findField_ selectText:nil];
    if (findField_.stringValue.length > 0)
        [self runFindFromField:YES];
    else
        findLabel_.stringValue = @"";
}

- (void)runFindFromField:(BOOL)forward
{
    std::string query = stds(findField_.stringValue);
    Tab* tab = [self activeTabCpp];
    if (!tab || !tab->engine)
        return;
    tab->findQuery = query;
    if (query.empty()) {
        tab->engine->evaluateJavaScript(browser::page_scripts::findClearJs(), nullptr);
        findLabel_.stringValue = @"";
        return;
    }
    __unsafe_unretained GWBWindowController* controller = self;
    int tabId = tab->id;
    std::string script = browser::page_scripts::findInstallJs() + "\n" + browser::page_scripts::findSearchJs(query, forward, false);
    tab->engine->evaluateJavaScript(script, [controller, tabId](const std::string& value, const std::string& error) {
        Tab* target = [controller tabWithIdCpp:tabId];
        if (!target || target != [controller activeTabCpp])
            return;
        if (!error.empty()) {
            [controller setFindLabel:@"Not found"];
            return;
        }
        browser::page_scripts::FindResult result = browser::page_scripts::parseFindResult(value);
        if (result.valid && result.count > 0)
            [controller setFindLabel:[NSString stringWithFormat:@"%d of %d", result.index + 1, result.count]];
        else
            [controller setFindLabel:@"Not found"];
    });
}

- (void)setFindLabel:(NSString*)text
{
    if (findLabel_)
        findLabel_.stringValue = text ?: @"";
}

- (void)findNextFromCurrentField
{
    if (!findWindow_)
        [self showFindPanel];
    else
        [self runFindFromField:YES];
}

- (void)findPreviousFromCurrentField
{
    if (!findWindow_)
        [self showFindPanel];
    else
        [self runFindFromField:NO];
}

- (void)findFieldChanged:(id)sender
{
    (void)sender;
    [self runFindFromField:YES];
}

- (void)findButtonAction:(id)sender
{
    NSString* identifier = [(NSButton*)sender identifier];
    if ([identifier isEqualToString:@"findNext"]) {
        [self runFindFromField:YES];
    } else if ([identifier isEqualToString:@"findPrevious"]) {
        [self runFindFromField:NO];
    } else {
        Tab* tab = [self activeTabCpp];
        if (tab && tab->engine)
            tab->engine->evaluateJavaScript(browser::page_scripts::findClearJs(), nullptr);
        [findWindow_ orderOut:nil];
        [self focusWeb];
    }
}

#pragma mark - Downloads

- (NSString*)downloadDestinationForURL:(NSString*)url filename:(NSString*)filename mime:(NSString*)mime
{
    (void)url;
    std::string safeName = browser::util::sanitizeFilename(stds(filename));
    if (safeName.empty())
        safeName = "download";
    std::string destination;
    if (ctx_->settings.askWhereToSave) {
        NSSavePanel* panel = [NSSavePanel savePanel];
        panel.nameFieldStringValue = ns(safeName);
        panel.directoryURL = [NSURL fileURLWithPath:ns(ctx_->downloadDirectory()) isDirectory:YES];
        if ([panel runModal] != NSModalResponseOK || !panel.URL)
            return nil;
        destination = stds(panel.URL.path);
    } else {
        destination = ctx_->uniqueDownloadPath(safeName);
    }
    ctx_->downloads.begin(stds(url), browser::util::baseName(destination), destination, -1, stds(mime));
    ctx_->downloads.save();
    [self showStatus:[NSString stringWithFormat:@"Downloading %@…", ns(browser::util::baseName(destination))] duration:5000];
    if (listMode_ == kListModeDownloads && listWindow_.isVisible)
        [self refreshListPanel];
    return ns(destination);
}

- (void)downloadProgressForURL:(NSString*)url path:(NSString*)path received:(long long)received total:(long long)total finished:(BOOL)finished ok:(BOOL)ok error:(NSString*)error
{
    (void)url;
    std::string filePath = stds(path);
    browser::DownloadItem* item = ctx_->downloads.findByPath(filePath);
    if (!item)
        return;
    if (total > 0)
        ctx_->downloads.updateProgress(item->id, received, total);
    else if (received > 0)
        ctx_->downloads.updateProgress(item->id, received, 0);
    if (finished) {
        browser::DownloadItem* done = ctx_->downloads.finish(item->id, ok == YES, stds(error));
        std::string name = done ? done->filename : browser::util::baseName(filePath);
        ctx_->downloads.save();
        if (ok)
            [self showStatus:[NSString stringWithFormat:@"Downloaded %@", ns(name)] duration:6000];
        else
            [self showStatus:[NSString stringWithFormat:@"Download failed: %@", error ?: @""] duration:6000];
    }
    if (listMode_ == kListModeDownloads && listWindow_.isVisible)
        [self refreshListPanel];
}

#pragma mark - List window

- (void)buildListWindow
{
    listWindow_ = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 760, 500)
                                              styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable)
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
    listWindow_.releasedWhenClosed = NO;
    listWindow_.delegate = self;
    [listWindow_ center];

    listSearchField_ = [[NSSearchField alloc] initWithFrame:NSMakeRect(12, 462, 736, 26)];
    listSearchField_.placeholderString = @"Search";
    listSearchField_.delegate = self;
    listSearchField_.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
    [listWindow_.contentView addSubview:listSearchField_];

    listScroll_ = [[NSScrollView alloc] initWithFrame:NSMakeRect(12, 54, 736, 398)];
    listScroll_.hasVerticalScroller = YES;
    listScroll_.autohidesScrollers = YES;
    listScroll_.borderType = NSBezelBorder;
    listScroll_.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;

    listTable_ = [[NSTableView alloc] initWithFrame:listScroll_.bounds];
    NSTableColumn* column = [[NSTableColumn alloc] initWithIdentifier:@"main"];
    column.width = 700;
    column.resizingMask = NSTableColumnAutoresizingMask;
    [listTable_ addTableColumn:column];
    listTable_.headerView = nil;
    listTable_.rowHeight = 38;
    listTable_.delegate = self;
    listTable_.dataSource = self;
    listTable_.target = self;
    listTable_.doubleAction = @selector(listRowActivated:);
    listTable_.allowsMultipleSelection = NO;
    listTable_.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    listScroll_.documentView = listTable_;
    [listWindow_.contentView addSubview:listScroll_];

    listPrimaryButton_ = [NSButton buttonWithTitle:@"Open" target:self action:@selector(listButtonAction:)];
    listPrimaryButton_.identifier = @"listPrimary";
    listPrimaryButton_.frame = NSMakeRect(12, 14, 140, 28);
    listPrimaryButton_.bezelStyle = NSBezelStyleRounded;
    [listWindow_.contentView addSubview:listPrimaryButton_];

    listSecondaryButton_ = [NSButton buttonWithTitle:@"Delete" target:self action:@selector(listButtonAction:)];
    listSecondaryButton_.identifier = @"listSecondary";
    listSecondaryButton_.frame = NSMakeRect(160, 14, 150, 28);
    listSecondaryButton_.bezelStyle = NSBezelStyleRounded;
    [listWindow_.contentView addSubview:listSecondaryButton_];

    listTertiaryButton_ = [NSButton buttonWithTitle:@"Close" target:self action:@selector(listButtonAction:)];
    listTertiaryButton_.identifier = @"listTertiary";
    listTertiaryButton_.frame = NSMakeRect(638, 14, 110, 28);
    listTertiaryButton_.autoresizingMask = NSViewMinXMargin;
    listTertiaryButton_.bezelStyle = NSBezelStyleRounded;
    [listWindow_.contentView addSubview:listTertiaryButton_];
}

- (void)openListPanel:(int)mode
{
    if (!listWindow_)
        [self buildListWindow];
    listMode_ = mode;
    listSearchField_.stringValue = @"";
    listSearchField_.hidden = mode == kListModeDownloads;
    [self refreshListPanel];
    [listWindow_ makeKeyAndOrderFront:nil];
}

- (void)refreshListPanel
{
    if (!listWindow_)
        return;
    listRows_.clear();
    listBaseIds_.clear();
    std::string query = browser::util::toLower(browser::util::trim(stds(listSearchField_.stringValue)));
    __unsafe_unretained GWBWindowController* controller = self;

    if (listMode_ == kListModeHistory) {
        listWindow_.title = @"History";
        Tab* active = [self activeTabCpp];
        browser::HistoryStore& history = ctx_->historyFor(active && active->privateMode);
        std::vector<browser::HistoryEntry> entries = query.empty() ? history.recent(500) : history.search(query, 500);
        listSearchField_.placeholderString = @"Search history";
        listSearchField_.hidden = NO;
        for (const browser::HistoryEntry& entry : entries) {
            ListRow row;
            row.title = entry.title.empty() ? entry.url : entry.title;
            row.subtitle = entry.url;
            row.id = entry.id;
            std::string url = entry.url;
            row.open = [controller, url]() {
                Tab* tab = [controller activeTabCpp];
                if (tab)
                    [controller navigateTab:tab to:ns(url)];
            };
            listRows_.push_back(row);
        }
        listPrimaryButton_.title = @"Clear History";
        listPrimaryButton_.identifier = @"historyClear";
        listSecondaryButton_.hidden = YES;
        listTertiaryButton_.title = @"Close";
        listTertiaryButton_.identifier = @"listClose";
    } else if (listMode_ == kListModeBookmarks) {
        listWindow_.title = @"Bookmarks";
        listSearchField_.placeholderString = @"Search bookmarks";
        listSearchField_.hidden = NO;
        std::vector<browser::Bookmark> items = query.empty() ? ctx_->bookmarks.bookmarks() : ctx_->bookmarks.search(query);
        for (const browser::Bookmark& item : items) {
            ListRow row;
            row.title = item.title.empty() ? item.url : item.title;
            std::string folder = ctx_->bookmarks.pathForFolder(item.folderId);
            row.subtitle = folder.empty() ? item.url : (folder + " — " + item.url);
            row.id = item.id;
            std::string url = item.url;
            row.open = [controller, url]() {
                Tab* tab = [controller activeTabCpp];
                if (tab)
                    [controller navigateTab:tab to:ns(url)];
            };
            listRows_.push_back(row);
        }
        listPrimaryButton_.title = @"Add Bookmark";
        listPrimaryButton_.identifier = @"bookmarksAdd";
        listSecondaryButton_.title = @"Delete Selected";
        listSecondaryButton_.identifier = @"bookmarksDelete";
        listSecondaryButton_.hidden = NO;
        listTertiaryButton_.title = @"Close";
        listTertiaryButton_.identifier = @"listClose";
    } else if (listMode_ == kListModeReading) {
        listWindow_.title = @"Reading List";
        listSearchField_.placeholderString = @"Search Reading List";
        listSearchField_.hidden = NO;
        std::vector<browser::ReadingItem> items;
        for (const browser::ReadingItem& item : ctx_->bookmarks.readingList()) {
            if (!query.empty() && !browser::util::containsIgnoreCase(item.title, query) && !browser::util::containsIgnoreCase(item.url, query))
                continue;
            items.push_back(item);
        }
        for (const browser::ReadingItem& item : items) {
            ListRow row;
            row.title = item.title.empty() ? item.url : item.title;
            row.subtitle = item.url;
            row.id = item.id;
            std::string url = item.url;
            row.open = [controller, url]() {
                Tab* tab = [controller activeTabCpp];
                if (tab)
                    [controller navigateTab:tab to:ns(url)];
            };
            listRows_.push_back(row);
        }
        listPrimaryButton_.title = @"Add Current Page";
        listPrimaryButton_.identifier = @"readingAdd";
        listSecondaryButton_.title = @"Remove Selected";
        listSecondaryButton_.identifier = @"readingRemove";
        listSecondaryButton_.hidden = NO;
        listTertiaryButton_.title = @"Close";
        listTertiaryButton_.identifier = @"listClose";
    } else if (listMode_ == kListModeDownloads) {
        listWindow_.title = @"Downloads";
        listSearchField_.hidden = YES;
        const std::vector<browser::DownloadItem>& items = ctx_->downloads.items();
        for (auto it = items.rbegin(); it != items.rend(); ++it) {
            const browser::DownloadItem& item = *it;
            ListRow row;
            row.title = item.filename.empty() ? browser::util::baseName(item.path) : item.filename;
            if (item.state == "in_progress") {
                if (item.totalBytes > 0)
                    row.subtitle = "Downloading " + browser::util::formatBytes(item.receivedBytes) + " of " + browser::util::formatBytes(item.totalBytes);
                else
                    row.subtitle = "Downloading " + browser::util::formatBytes(item.receivedBytes);
            } else if (item.state == "completed") {
                row.subtitle = "Completed — " + browser::util::formatBytes(item.receivedBytes);
            } else if (item.state == "cancelled") {
                row.subtitle = "Cancelled";
            } else {
                row.subtitle = "Failed: " + item.error;
            }
            row.subtitle += " — " + item.path;
            row.id = item.id;
            std::string path = item.path;
            row.open = [controller, path]() {
                NSURL* fileUrl = [NSURL fileURLWithPath:ns(path)];
                if (fileUrl)
                    [[NSWorkspace sharedWorkspace] openURL:fileUrl];
            };
            listRows_.push_back(row);
        }
        listPrimaryButton_.title = @"Open";
        listPrimaryButton_.identifier = @"downloadsOpen";
        listSecondaryButton_.title = @"Show in Finder";
        listSecondaryButton_.identifier = @"downloadsReveal";
        listSecondaryButton_.hidden = NO;
        listTertiaryButton_.title = @"Clear Finished";
        listTertiaryButton_.identifier = @"downloadsClear";
    }
    [listTable_ reloadData];
}

- (void)listButtonAction:(id)sender
{
    NSString* identifier = [(NSButton*)sender identifier];
    if ([identifier isEqualToString:@"listClose"]) {
        [listWindow_ orderOut:nil];
        return;
    }
    if ([identifier isEqualToString:@"historyClear"]) {
        Tab* active = [self activeTabCpp];
        ctx_->historyFor(active && active->privateMode).clear();
        ctx_->saveAll();
        [self refreshListPanel];
        [self showStatus:@"History cleared." duration:3000];
        return;
    }
    if ([identifier isEqualToString:@"bookmarksAdd"]) {
        [self addCurrentBookmark];
        return;
    }
    if ([identifier isEqualToString:@"readingAdd"]) {
        [self addCurrentToReadingList];
        return;
    }
    if ([identifier isEqualToString:@"downloadsClear"]) {
        ctx_->downloads.clearFinished();
        ctx_->downloads.save();
        [self refreshListPanel];
        return;
    }
    NSInteger row = listTable_.selectedRow;
    if (row < 0 || row >= static_cast<NSInteger>(listRows_.size()))
        return;
    const ListRow& item = listRows_[static_cast<std::size_t>(row)];
    if ([identifier isEqualToString:@"bookmarksDelete"]) {
        ctx_->bookmarks.removeBookmark(item.id);
        ctx_->bookmarks.save();
        [self refreshListPanel];
        [self reloadStartPageIfActive];
    } else if ([identifier isEqualToString:@"readingRemove"]) {
        ctx_->bookmarks.removeFromReadingList(item.id);
        ctx_->bookmarks.save();
        [self refreshListPanel];
    } else if ([identifier isEqualToString:@"downloadsOpen"] || [identifier isEqualToString:@"downloadsReveal"]) {
        browser::DownloadItem* download = ctx_->downloads.find(item.id);
        if (!download || download->path.empty())
            return;
        NSURL* fileUrl = [NSURL fileURLWithPath:ns(download->path)];
        if (!fileUrl)
            return;
        if ([identifier isEqualToString:@"downloadsOpen"])
            [[NSWorkspace sharedWorkspace] openURL:fileUrl];
        else
            [[NSWorkspace sharedWorkspace] activateFileViewerSelectingURLs:@[ fileUrl ]];
    }
}

- (void)listRowActivated:(id)sender
{
    (void)sender;
    NSInteger row = listTable_.selectedRow;
    if (row < 0 || row >= static_cast<NSInteger>(listRows_.size()))
        return;
    if (listRows_[static_cast<std::size_t>(row)].open)
        listRows_[static_cast<std::size_t>(row)].open();
}

- (NSInteger)numberOfRowsInTableView:(NSTableView*)tableView
{
    (void)tableView;
    return static_cast<NSInteger>(listRows_.size());
}

- (NSView*)tableView:(NSTableView*)tableView viewForTableColumn:(NSTableColumn*)tableColumn row:(NSInteger)row
{
    (void)tableColumn;
    if (row < 0 || row >= static_cast<NSInteger>(listRows_.size()))
        return nil;
    NSString* identifier = @"listCell";
    NSTableCellView* cell = [tableView makeViewWithIdentifier:identifier owner:self];
    if (!cell) {
        cell = [[NSTableCellView alloc] initWithFrame:NSMakeRect(0, 0, 300, 38)];
        cell.identifier = identifier;
        NSTextField* title = [NSTextField labelWithString:@""];
        title.frame = NSMakeRect(6, 17, 680, 18);
        title.tag = 1;
        title.autoresizingMask = NSViewWidthSizable;
        title.lineBreakMode = NSLineBreakByTruncatingTail;
        [cell addSubview:title];
        NSTextField* subtitle = [NSTextField labelWithString:@""];
        subtitle.frame = NSMakeRect(6, 1, 680, 15);
        subtitle.tag = 2;
        subtitle.autoresizingMask = NSViewWidthSizable;
        subtitle.font = [NSFont systemFontOfSize:11];
        subtitle.textColor = [NSColor secondaryLabelColor];
        subtitle.lineBreakMode = NSLineBreakByTruncatingMiddle;
        [cell addSubview:subtitle];
    }
    const ListRow& item = listRows_[static_cast<std::size_t>(row)];
    NSTextField* title = [cell viewWithTag:1];
    NSTextField* subtitle = [cell viewWithTag:2];
    title.stringValue = ns(item.title);
    subtitle.stringValue = ns(item.subtitle);
    return cell;
}

#pragma mark - Settings, Shield, shortcuts

- (NSTextField*)settingsLabel:(NSString*)text frame:(NSRect)frame
{
    NSTextField* label = [NSTextField labelWithString:text];
    label.frame = frame;
    label.alignment = NSTextAlignmentRight;
    return label;
}

- (NSButton*)settingsCheckbox:(NSString*)title frame:(NSRect)frame state:(BOOL)state tag:(NSInteger)tag
{
    NSButton* button = [NSButton checkboxWithTitle:title target:nil action:nil];
    button.frame = frame;
    button.state = state ? NSControlStateValueOn : NSControlStateValueOff;
    button.tag = tag;
    return button;
}

- (void)buildSettingsWindow
{
    settingsWindow_ = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 620, 660)
                                                  styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable)
                                                    backing:NSBackingStoreBuffered
                                                      defer:NO];
    settingsWindow_.title = @"GWB Settings";
    settingsWindow_.releasedWhenClosed = NO;
    settingsWindow_.delegate = self;
    [settingsWindow_ center];
    NSView* content = settingsWindow_.contentView;
    const browser::Settings& s = ctx_->settings;

    [content addSubview:[self settingsLabel:@"Homepage:" frame:NSMakeRect(16, 616, 110, 22)]];
    setHomepage_ = [[NSTextField alloc] initWithFrame:NSMakeRect(134, 616, 466, 24)];
    setHomepage_.stringValue = ns(s.homepage);
    [content addSubview:setHomepage_];

    [content addSubview:[self settingsLabel:@"Search engine:" frame:NSMakeRect(16, 582, 110, 22)]];
    setSearchEngine_ = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(134, 580, 200, 26) pullsDown:NO];
    [setSearchEngine_ addItemsWithTitles:@[ @"Google", @"DuckDuckGo", @"Bing", @"Brave", @"Ecosia", @"Startpage" ]];
    [setSearchEngine_ selectItemAtIndex:static_cast<NSInteger>(s.searchEngine)];
    [content addSubview:setSearchEngine_];

    [content addSubview:[self settingsLabel:@"Default zoom (%):" frame:NSMakeRect(16, 548, 110, 22)]];
    setZoom_ = [[NSTextField alloc] initWithFrame:NSMakeRect(134, 548, 80, 24)];
    setZoom_.stringValue = [NSString stringWithFormat:@"%.0f", s.defaultZoom * 100.0];
    [content addSubview:setZoom_];

    [content addSubview:[self settingsLabel:@"Custom User Agent:" frame:NSMakeRect(16, 514, 110, 22)]];
    setUserAgent_ = [[NSTextField alloc] initWithFrame:NSMakeRect(134, 514, 466, 24)];
    setUserAgent_.placeholderString = @"Empty = WebKit default";
    setUserAgent_.stringValue = ns(s.userAgent);
    [content addSubview:setUserAgent_];

    [content addSubview:[self settingsLabel:@"Download folder:" frame:NSMakeRect(16, 480, 110, 22)]];
    setDownloadDir_ = [[NSTextField alloc] initWithFrame:NSMakeRect(134, 480, 372, 24)];
    setDownloadDir_.placeholderString = ns(ctx_->paths.downloadsDirDefault);
    setDownloadDir_.stringValue = ns(s.downloadDirectory);
    [content addSubview:setDownloadDir_];
    NSButton* choose = [NSButton buttonWithTitle:@"Choose…" target:self action:@selector(chooseDownloadFolder:)];
    choose.frame = NSMakeRect(514, 478, 86, 28);
    choose.bezelStyle = NSBezelStyleRounded;
    [content addSubview:choose];

    [content addSubview:[self settingsLabel:@"Reader theme:" frame:NSMakeRect(16, 446, 110, 22)]];
    setReaderTheme_ = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(134, 444, 110, 26) pullsDown:NO];
    [setReaderTheme_ addItemsWithTitles:@[ @"light", @"sepia", @"dark" ]];
    [setReaderTheme_ selectItemWithTitle:ns(s.readerTheme)];
    [content addSubview:setReaderTheme_];
    [content addSubview:[self settingsLabel:@"Reader font (%):" frame:NSMakeRect(270, 446, 110, 22)]];
    setReaderFont_ = [[NSTextField alloc] initWithFrame:NSMakeRect(388, 446, 70, 24)];
    setReaderFont_.stringValue = [NSString stringWithFormat:@"%d", s.readerFontSize];
    [content addSubview:setReaderFont_];

    setRestore_ = [self settingsCheckbox:@"Restore tabs when GWB starts" frame:NSMakeRect(24, 402, 280, 22) state:s.restoreSession tag:1];
    setPopups_ = [self settingsCheckbox:@"Block pop-up windows" frame:NSMakeRect(24, 376, 280, 22) state:s.blockPopups tag:2];
    setJS_ = [self settingsCheckbox:@"Enable JavaScript" frame:NSMakeRect(24, 350, 280, 22) state:s.enableJavaScript tag:3];
    setExtensions_ = [self settingsCheckbox:@"Enable extensions (macOS 15.4+)" frame:NSMakeRect(24, 324, 280, 22) state:s.enableExtensions tag:4];
    setTracking_ = [self settingsCheckbox:@"Block cross-site tracking" frame:NSMakeRect(24, 298, 280, 22) state:s.blockCrossSiteTracking tag:5];
    setClearOnExit_ = [self settingsCheckbox:@"Clear history when quitting" frame:NSMakeRect(24, 272, 280, 22) state:s.clearOnExit tag:6];
    setShield_ = [self settingsCheckbox:@"Enable GWB Shield" frame:NSMakeRect(24, 246, 280, 22) state:s.enableContentBlocker tag:7];
    setAskSave_ = [self settingsCheckbox:@"Ask where to save downloads" frame:NSMakeRect(24, 220, 280, 22) state:s.askWhereToSave tag:8];
    setAutofill_ = [self settingsCheckbox:@"Enable AutoFill" frame:NSMakeRect(326, 402, 270, 22) state:s.autofillEnabled tag:9];
    setFullUrl_ = [self settingsCheckbox:@"Show full URL in address bar" frame:NSMakeRect(326, 376, 270, 22) state:s.showFullUrl tag:10];
    setBookmarksBar_ = [self settingsCheckbox:@"Show bookmarks bar on Start Page" frame:NSMakeRect(326, 350, 270, 22) state:s.bookmarksBarVisible tag:11];
    for (NSButton* box in @[ setRestore_, setPopups_, setJS_, setExtensions_, setTracking_, setClearOnExit_, setShield_, setAskSave_, setAutofill_, setFullUrl_, setBookmarksBar_ ])
        [content addSubview:box];

    NSTextField* note = [NSTextField labelWithString:@"Cross-site tracking prevention is always active in WKWebView. Changing JavaScript, User Agent, tracking, GWB Shield or extensions reloads open tabs."];
    note.frame = NSMakeRect(24, 164, 572, 44);
    note.font = [NSFont systemFontOfSize:11];
    note.textColor = [NSColor secondaryLabelColor];
    note.lineBreakMode = NSLineBreakByWordWrapping;
    note.maximumNumberOfLines = 3;
    [content addSubview:note];

    NSButton* save = [NSButton buttonWithTitle:@"Save" target:self action:@selector(settingsButtonAction:)];
    save.identifier = @"settingsSave";
    save.frame = NSMakeRect(256, 24, 100, 30);
    save.bezelStyle = NSBezelStyleRounded;
    save.keyEquivalent = @"\r";
    [content addSubview:save];
    NSButton* cancel = [NSButton buttonWithTitle:@"Cancel" target:self action:@selector(settingsButtonAction:)];
    cancel.identifier = @"settingsCancel";
    cancel.frame = NSMakeRect(364, 24, 100, 30);
    cancel.bezelStyle = NSBezelStyleRounded;
    cancel.keyEquivalent = @"\e";
    [content addSubview:cancel];
    NSButton* shortcuts = [NSButton buttonWithTitle:@"Edit Shortcuts…" target:self action:@selector(settingsButtonAction:)];
    shortcuts.identifier = @"settingsShortcuts";
    shortcuts.frame = NSMakeRect(24, 24, 140, 30);
    shortcuts.bezelStyle = NSBezelStyleRounded;
    [content addSubview:shortcuts];
}

- (void)showSettingsPanel:(id)sender
{
    (void)sender;
    if (!settingsWindow_) {
        [self buildSettingsWindow];
    } else {
        const browser::Settings& s = ctx_->settings;
        setHomepage_.stringValue = ns(s.homepage);
        [setSearchEngine_ selectItemAtIndex:static_cast<NSInteger>(s.searchEngine)];
        setZoom_.stringValue = [NSString stringWithFormat:@"%.0f", s.defaultZoom * 100.0];
        setUserAgent_.stringValue = ns(s.userAgent);
        setDownloadDir_.stringValue = ns(s.downloadDirectory);
        [setReaderTheme_ selectItemWithTitle:ns(s.readerTheme)];
        setReaderFont_.stringValue = [NSString stringWithFormat:@"%d", s.readerFontSize];
        setRestore_.state = s.restoreSession ? NSControlStateValueOn : NSControlStateValueOff;
        setPopups_.state = s.blockPopups ? NSControlStateValueOn : NSControlStateValueOff;
        setJS_.state = s.enableJavaScript ? NSControlStateValueOn : NSControlStateValueOff;
        setExtensions_.state = s.enableExtensions ? NSControlStateValueOn : NSControlStateValueOff;
        setTracking_.state = s.blockCrossSiteTracking ? NSControlStateValueOn : NSControlStateValueOff;
        setClearOnExit_.state = s.clearOnExit ? NSControlStateValueOn : NSControlStateValueOff;
        setShield_.state = s.enableContentBlocker ? NSControlStateValueOn : NSControlStateValueOff;
        setAskSave_.state = s.askWhereToSave ? NSControlStateValueOn : NSControlStateValueOff;
        setAutofill_.state = s.autofillEnabled ? NSControlStateValueOn : NSControlStateValueOff;
        setFullUrl_.state = s.showFullUrl ? NSControlStateValueOn : NSControlStateValueOff;
        setBookmarksBar_.state = s.bookmarksBarVisible ? NSControlStateValueOn : NSControlStateValueOff;
    }
    [settingsWindow_ makeKeyAndOrderFront:nil];
}

- (void)recreateEnginesForSettingsChange
{
    for (const auto& tab : tabs_) {
        tab->engine.reset();
        tab->loadStarted = false;
        tab->loadTarget = browser::isStartPageUrl(tab->url) ? std::string() : tab->url;
        tab->loading = false;
        tab->canBack = false;
        tab->canForward = false;
    }
    Tab* active = [self activeTabCpp];
    if (active)
        [self ensureEngineForTab:active];
    [self updateActiveVisibility];
    [self updateChrome];
    [self rebuildTabBar];
}

- (void)saveSettingsFromWindow
{
    browser::Settings& s = ctx_->settings;
    std::string oldUA = s.userAgent;
    bool oldJS = s.enableJavaScript;
    bool oldTracking = s.blockCrossSiteTracking;
    bool oldShield = s.enableContentBlocker;
    bool oldExtensions = s.enableExtensions;

    std::string homepage = browser::util::trim(stds(setHomepage_.stringValue));
    s.homepage = homepage.empty() ? std::string("about:start") : homepage;
    NSInteger engineIndex = setSearchEngine_.indexOfSelectedItem;
    if (engineIndex >= 0 && engineIndex <= 5)
        s.searchEngine = static_cast<browser::SearchEngine>(engineIndex);
    double zoomPercent = std::atof(stds(setZoom_.stringValue).c_str());
    if (zoomPercent <= 0.0)
        zoomPercent = 100.0;
    s.defaultZoom = std::max(0.5, std::min(3.0, zoomPercent / 100.0));
    s.userAgent = browser::sanitizeUserAgent(stds(setUserAgent_.stringValue));
    s.downloadDirectory = browser::util::trim(stds(setDownloadDir_.stringValue));
    s.readerTheme = stds(setReaderTheme_.titleOfSelectedItem);
    if (s.readerTheme != "light" && s.readerTheme != "sepia" && s.readerTheme != "dark")
        s.readerTheme = "light";
    int fontSize = std::atoi(stds(setReaderFont_.stringValue).c_str());
    if (fontSize < 80 || fontSize > 200)
        fontSize = 100;
    s.readerFontSize = fontSize;
    s.restoreSession = setRestore_.state == NSControlStateValueOn;
    s.blockPopups = setPopups_.state == NSControlStateValueOn;
    s.enableJavaScript = setJS_.state == NSControlStateValueOn;
    s.enableExtensions = setExtensions_.state == NSControlStateValueOn;
    s.blockCrossSiteTracking = setTracking_.state == NSControlStateValueOn;
    s.clearOnExit = setClearOnExit_.state == NSControlStateValueOn;
    s.enableContentBlocker = setShield_.state == NSControlStateValueOn;
    s.askWhereToSave = setAskSave_.state == NSControlStateValueOn;
    s.autofillEnabled = setAutofill_.state == NSControlStateValueOn;
    s.showFullUrl = setFullUrl_.state == NSControlStateValueOn;
    s.bookmarksBarVisible = setBookmarksBar_.state == NSControlStateValueOn;
    ctx_->saveAll();
    if (!s.restoreSession)
        ctx_->session.clear();

    bool reloadNeeded = oldUA != s.userAgent || oldJS != s.enableJavaScript || oldTracking != s.blockCrossSiteTracking;
    bool blockerChanged = oldShield != s.enableContentBlocker;
    bool extensionsChanged = oldExtensions != s.enableExtensions;
    for (const auto& tab : tabs_) {
        if (!tab->engine)
            continue;
        tab->zoom = s.defaultZoom;
        tab->engine->setZoom(tab->zoom);
        if (!blockerChanged && !extensionsChanged && !reloadNeeded) {
            tab->engine->setUserAgent(s.userAgent);
            tab->engine->setJavaScriptEnabled(s.enableJavaScript);
            tab->engine->setBlockPopups(s.blockPopups);
            tab->engine->setBlockCrossSiteTracking(s.blockCrossSiteTracking);
        }
    }
    if (blockerChanged || extensionsChanged || reloadNeeded) {
        if (extensionsChanged)
            ctx_->reloadExtensions();
        [self recreateEnginesForSettingsChange];
    } else {
        for (const auto& tab : tabs_)
            if (tab->engine)
                tab->engine->setBlockPopups(s.blockPopups);
        [self updateChrome];
    }
    [self reloadStartPageIfActive];
    [settingsWindow_ orderOut:nil];
}

- (void)settingsButtonAction:(id)sender
{
    NSString* identifier = [(NSButton*)sender identifier];
    if ([identifier isEqualToString:@"settingsSave"])
        [self saveSettingsFromWindow];
    else if ([identifier isEqualToString:@"settingsCancel"])
        [settingsWindow_ orderOut:nil];
    else if ([identifier isEqualToString:@"settingsShortcuts"])
        [self showShortcutsWindow];
}

- (void)chooseDownloadFolder:(id)sender
{
    (void)sender;
    NSOpenPanel* panel = [NSOpenPanel openPanel];
    panel.canChooseDirectories = YES;
    panel.canChooseFiles = NO;
    panel.allowsMultipleSelection = NO;
    panel.canCreateDirectories = YES;
    panel.directoryURL = [NSURL fileURLWithPath:ns(ctx_->downloadDirectory()) isDirectory:YES];
    if ([panel runModal] == NSModalResponseOK && panel.URL)
        setDownloadDir_.stringValue = ns(stds(panel.URL.path));
}

#pragma mark - Keyboard shortcuts editor

- (void)showShortcutsWindow
{
    if (!shortcutsWindow_) {
        shortcutsWindow_ = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 560, 540)
                                                       styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable)
                                                         backing:NSBackingStoreBuffered
                                                           defer:NO];
        shortcutsWindow_.title = @"Keyboard Shortcuts";
        shortcutsWindow_.releasedWhenClosed = NO;
        [shortcutsWindow_ center];
        NSView* content = shortcutsWindow_.contentView;

        NSTextField* hint = [NSTextField labelWithString:@"One line per action: actionId = shortcut (comma separates alternate shortcuts)."];
        hint.frame = NSMakeRect(12, 510, 536, 18);
        hint.font = [NSFont systemFontOfSize:11];
        hint.textColor = [NSColor secondaryLabelColor];
        hint.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
        [content addSubview:hint];

        NSScrollView* scroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(12, 52, 536, 448)];
        scroll.hasVerticalScroller = YES;
        scroll.autohidesScrollers = YES;
        scroll.borderType = NSBezelBorder;
        scroll.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        shortcutsTextView_ = [[NSTextView alloc] initWithFrame:scroll.bounds];
        shortcutsTextView_.editable = YES;
        shortcutsTextView_.richText = NO;
        shortcutsTextView_.font = [NSFont monospacedSystemFontOfSize:12 weight:NSFontWeightRegular];
        shortcutsTextView_.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        scroll.documentView = shortcutsTextView_;
        [content addSubview:scroll];

        NSButton* apply = [NSButton buttonWithTitle:@"Apply" target:self action:@selector(shortcutsButtonAction:)];
        apply.identifier = @"shortcutsApply";
        apply.frame = NSMakeRect(340, 12, 100, 28);
        apply.bezelStyle = NSBezelStyleRounded;
        apply.autoresizingMask = NSViewMinXMargin | NSViewMaxYMargin;
        [content addSubview:apply];
        NSButton* cancel = [NSButton buttonWithTitle:@"Cancel" target:self action:@selector(shortcutsButtonAction:)];
        cancel.identifier = @"shortcutsCancel";
        cancel.frame = NSMakeRect(448, 12, 100, 28);
        cancel.bezelStyle = NSBezelStyleRounded;
        cancel.autoresizingMask = NSViewMinXMargin | NSViewMaxYMargin;
        [content addSubview:cancel];
    }
    std::string text;
    for (const browser::ShortcutAction& action : browser::shortcutActions()) {
        text += action.id;
        text += " = ";
        text += ctx_->settings.shortcutFor(action.id);
        text += "\n";
    }
    shortcutsTextView_.string = ns(text);
    [shortcutsWindow_ makeKeyAndOrderFront:nil];
}

- (void)shortcutsButtonAction:(id)sender
{
    NSString* identifier = [(NSButton*)sender identifier];
    if ([identifier isEqualToString:@"shortcutsApply"]) {
        int invalid = 0;
        std::vector<std::string> lines = browser::util::split(stds(shortcutsTextView_.string), '\n');
        for (const std::string& raw : lines) {
            std::string line = browser::util::trim(raw);
            if (line.empty() || line[0] == '#')
                continue;
            std::size_t eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            std::string id = browser::util::trim(line.substr(0, eq));
            std::string spec = browser::util::trim(line.substr(eq + 1));
            bool known = false;
            for (const browser::ShortcutAction& action : browser::shortcutActions()) {
                if (action.id == id) {
                    known = true;
                    break;
                }
            }
            if (!known)
                continue;
            if (spec.empty()) {
                ctx_->settings.resetShortcut(id);
            } else if (browser::isValidShortcut(spec)) {
                ctx_->settings.setShortcut(id, spec);
            } else {
                ++invalid;
            }
        }
        ctx_->saveAll();
        [self updateMenuShortcuts];
        [shortcutsWindow_ orderOut:nil];
        [self showStatus:invalid > 0
            ? [NSString stringWithFormat:@"Shortcuts saved; %d line(s) had an invalid shortcut.", invalid]
            : @"Shortcuts saved." duration:5000];
        return;
    }
    [shortcutsWindow_ orderOut:nil];
}

#pragma mark - Shield and filter lists

- (void)showShieldPanel
{
    Tab* tab = [self activeTabCpp];
    std::string host = tab ? browser::hostFromUrl(tab->url) : std::string();
    bool enabled = ctx_->settings.enableContentBlocker;
    bool siteAllowed = host.empty() || ctx_->settings.isBlockerAllowed(host);

    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = host.empty() ? @"GWB Shield" : [NSString stringWithFormat:@"GWB Shield — %@", ns(host)];
    alert.informativeText = [NSString stringWithFormat:@"Compiled rules: %zu (base rules: %zu)\nFilter lists: %zu lists, %zu compiled rules\nLists in use: %zu",
        ctx_->adblockStats.totalRules(),
        ctx_->blocker.ruleCount(),
        ctx_->adblockStats.lists,
        ctx_->adblockStats.networkRules + ctx_->adblockStats.exceptionRules + ctx_->adblockStats.cosmeticRules,
        ctx_->adblockLists.size()];
    NSView* accessory = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 380, 56)];
    NSButton* siteBox = [NSButton checkboxWithTitle:host.empty() ? @"No site selected" : [NSString stringWithFormat:@"Enable blocking on %@", ns(host)] target:nil action:nil];
    siteBox.frame = NSMakeRect(0, 32, 380, 20);
    siteBox.state = (!host.empty() && !siteAllowed) ? NSControlStateValueOn : NSControlStateValueOff;
    siteBox.enabled = !host.empty();
    [accessory addSubview:siteBox];
    NSButton* globalBox = [NSButton checkboxWithTitle:@"Enable GWB Shield everywhere" target:nil action:nil];
    globalBox.frame = NSMakeRect(0, 6, 380, 20);
    globalBox.state = enabled ? NSControlStateValueOn : NSControlStateValueOff;
    [accessory addSubview:globalBox];
    alert.accessoryView = accessory;
    [alert addButtonWithTitle:@"Update Filter Lists"];
    [alert addButtonWithTitle:@"Settings…"];
    [alert addButtonWithTitle:@"Done"];

    bool newGlobal = globalBox.state == NSControlStateValueOn;
    bool newSiteBlocked = siteBox.state == NSControlStateValueOn;
    NSModalResponse result = [alert runModal];

    bool changed = false;
    if (newGlobal != enabled) {
        ctx_->settings.enableContentBlocker = newGlobal;
        changed = true;
    }
    if (!host.empty()) {
        bool newAllowed = !newSiteBlocked;
        if (newAllowed != siteAllowed) {
            ctx_->settings.setBlockerAllowed(host, newAllowed);
            changed = true;
        }
    }
    if (changed) {
        ctx_->saveAll();
        [self recreateEnginesForSettingsChange];
        [self showStatus:newGlobal ? @"GWB Shield settings saved." : @"GWB Shield disabled." duration:4000];
    }
    if (result == NSAlertFirstButtonReturn)
        [self updateFilterLists];
    else if (result == NSAlertSecondButtonReturn)
        [self showSettingsPanel:nil];
}

- (void)updateFilterLists
{
    if (filterUpdateRunning_) {
        [self showStatus:@"Filter list update is already running." duration:4000];
        return;
    }
    filterUpdateRunning_ = true;
    std::string filtersDir = browser::util::pathJoin(ctx_->paths.dataDir, "filters");
    browser::util::ensureDir(filtersDir);
    __unsafe_unretained GWBWindowController* controller = self;
    __block int pending = static_cast<int>(sizeof(kListSources) / sizeof(kListSources[0]));
    __block int succeeded = 0;
    __block NSMutableArray<NSString*>* failed = [NSMutableArray array];
    NSURLSession* session = [NSURLSession sharedSession];
    for (const FilterSource& source : kListSources) {
        NSString* urlString = ns(source.url);
        NSURL* url = [NSURL URLWithString:urlString];
        if (!url) {
            --pending;
            [failed addObject:urlString];
            continue;
        }
        NSString* label = ns(source.fileName);
        NSString* target = ns(browser::util::pathJoin(filtersDir, source.fileName));
        NSURLSessionDataTask* task = [session dataTaskWithURL:url completionHandler:^(NSData* data, NSURLResponse* response, NSError* error) {
            BOOL good = data.length > 0 && !error;
            if (good && [response isKindOfClass:[NSHTTPURLResponse class]]) {
                NSInteger status = [(NSHTTPURLResponse*)response statusCode];
                good = status >= 200 && status < 300;
            }
            if (good)
                good = [data writeToFile:target atomically:YES];
            dispatch_async(dispatch_get_main_queue(), ^{
                if (good)
                    ++succeeded;
                else
                    [failed addObject:label];
                --pending;
                if (pending == 0) {
                    [controller filterListsUpdated:succeeded failed:failed];
                }
            });
        }];
        [task resume];
    }
    if (pending == 0) {
        filterUpdateRunning_ = false;
        [self showStatus:@"Could not start the filter list download." duration:5000];
    } else {
        [self showStatus:@"Updating filter lists…" duration:5000];
    }
}

- (void)filterListsUpdated:(int)succeeded failed:(NSArray<NSString*>*)failed
{
    filterUpdateRunning_ = false;
    if (ctx_)
        ctx_->refreshAdblock(true);
    [self recreateEnginesForSettingsChange];
    const int total = static_cast<int>(sizeof(kListSources) / sizeof(kListSources[0]));
    NSString* summary = [NSString stringWithFormat:@"Updated %d of %d filter lists.", succeeded, total];
    [self showStatus:summary duration:7000];
    NSAlert* done = [[NSAlert alloc] init];
    done.messageText = @"GWB Shield";
    done.informativeText = failed.count > 0 ? [NSString stringWithFormat:@"%@\nFailed: %@", summary, [failed componentsJoinedByString:@", "]] : summary;
    [done addButtonWithTitle:@"OK"];
    [done runModal];
}

#pragma mark - Cookie import and extensions

- (void)importCookies:(id)sender
{
    (void)sender;
    std::vector<std::string> candidates = browser::findFirefoxCookieFiles();
    std::string path = candidates.empty() ? std::string() : candidates.front();
    if (path.empty()) {
        NSOpenPanel* panel = [NSOpenPanel openPanel];
        panel.canChooseFiles = YES;
        panel.canChooseDirectories = NO;
        panel.allowsMultipleSelection = NO;
        panel.message = @"Select Firefox cookies.sqlite";
        panel.directoryURL = [NSURL fileURLWithPath:ns(browser::util::pathJoin(browser::util::getEnv("HOME"), "Library/Application Support/Firefox/Profiles")) isDirectory:YES];
        if ([panel runModal] != NSModalResponseOK || !panel.URL) {
            [self showStatus:@"No Firefox profile with cookies was found." duration:6000];
            return;
        }
        path = stds(panel.URL.path);
    }
    browser::FirefoxCookieImportResult result = browser::readFirefoxCookiesFile(path);
    if (!result.ok) {
        NSAlert* alert = [[NSAlert alloc] init];
        alert.messageText = @"Import Cookies from Firefox";
        alert.informativeText = [NSString stringWithFormat:@"Could not read %@:\n%@", ns(path), ns(result.error)];
        [alert addButtonWithTitle:@"OK"];
        [alert runModal];
        return;
    }
    if (result.cookies.empty()) {
        NSAlert* alert = [[NSAlert alloc] init];
        alert.messageText = @"Import Cookies from Firefox";
        alert.informativeText = [NSString stringWithFormat:@"No cookies were found in %@.", ns(path)];
        [alert addButtonWithTitle:@"OK"];
        [alert runModal];
        return;
    }
    WKHTTPCookieStore* store = [WKWebsiteDataStore defaultDataStore].httpCookieStore;
    NSUInteger added = 0;
    for (const browser::ImportedCookie& item : result.cookies) {
        NSMutableDictionary* properties = [NSMutableDictionary dictionary];
        properties[NSHTTPCookieName] = ns(item.name);
        properties[NSHTTPCookieValue] = ns(item.value);
        properties[NSHTTPCookieDomain] = ns(item.domain);
        properties[NSHTTPCookiePath] = ns(item.path.empty() ? std::string("/") : item.path);
        if (item.expiry > 0)
            properties[NSHTTPCookieExpires] = [NSDate dateWithTimeIntervalSince1970:static_cast<NSTimeInterval>(item.expiry)];
        if (item.secure)
            properties[NSHTTPCookieSecure] = @"TRUE";
        if (item.httpOnly)
            properties[NSHTTPCookieDiscard] = @"FALSE";
        NSHTTPCookie* cookie = [NSHTTPCookie cookieWithProperties:properties];
        if (!cookie)
            continue;
        [store setCookie:cookie completionHandler:^{}];
        ++added;
    }
    if (added == 0) {
        NSAlert* alert = [[NSAlert alloc] init];
        alert.messageText = @"Import Cookies from Firefox";
        alert.informativeText = @"None of the cookies could be added.";
        [alert addButtonWithTitle:@"OK"];
        [alert runModal];
        return;
    }
    NSString* message = [NSString stringWithFormat:@"Imported %lu cookies from Firefox", static_cast<unsigned long>(added)];
    if (result.skipped > 0)
        message = [NSString stringWithFormat:@"%@ (%zu skipped)", message, result.skipped];
    [self showStatus:message duration:8000];
}

- (void)installExtension:(id)sender
{
    (void)sender;
    NSOpenPanel* panel = [NSOpenPanel openPanel];
    panel.canChooseFiles = NO;
    panel.canChooseDirectories = YES;
    panel.allowsMultipleSelection = NO;
    panel.prompt = @"Install";
    panel.message = @"Choose an unpacked Manifest V2 extension folder";
    if ([panel runModal] != NSModalResponseOK || !panel.URL)
        return;
    std::string error;
    if (!ctx_->extensions->installFromDirectory(stds(panel.URL.path), &error, true)) {
        NSAlert* alert = [[NSAlert alloc] init];
        alert.messageText = @"Install Extension";
        alert.informativeText = [NSString stringWithFormat:@"Could not install the extension:\n%@", ns(error)];
        [alert addButtonWithTitle:@"OK"];
        [alert runModal];
        return;
    }
    ctx_->reloadExtensions();
    [self recreateEnginesForSettingsChange];
    [self showStatus:@"Extension installed. Extensions run on macOS 15.4 and later." duration:6000];
}

#pragma mark - Shutdown

- (void)shutdown
{
    if (shutDown_)
        return;
    [statusTimer_ invalidate];
    statusTimer_ = nil;
    [self saveSessionState];
    if (ctx_)
        ctx_->saveAll();
    shutDown_ = true;
    // Engines must be gone before the clear-on-exit privacy option runs.
    tabs_.clear();
    if (ctx_)
        ctx_->applyClearOnExit();
    [listWindow_ orderOut:nil];
    [settingsWindow_ orderOut:nil];
    [shortcutsWindow_ orderOut:nil];
    [findWindow_ orderOut:nil];
}

@end

#pragma mark - Application delegate

@interface GWBAppDelegate : NSObject <NSApplicationDelegate>
{
    GWBWindowController* controller_;
}
@end

@implementation GWBAppDelegate

- (void)applicationDidFinishLaunching:(NSNotification*)notification
{
    (void)notification;
    [self buildMenuIfNeeded];
    NSMutableArray<NSString*>* args = [NSMutableArray array];
    NSArray<NSString*>* argv = [[NSProcessInfo processInfo] arguments];
    for (NSUInteger i = 1; i < argv.count; ++i)
        [args addObject:argv[i]];
    controller_ = [[GWBWindowController alloc] initWithArguments:args];
    [controller_ showWindow];
}

- (void)buildMenuIfNeeded
{
    // The controller owns the real menu bar; this exists only so the app menu is present
    // before the controller finishes loading.
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
}

- (void)application:(NSApplication*)application openURLs:(NSArray<NSURL*>*)urls
{
    (void)application;
    [controller_ openURLs:urls];
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)sender
{
    (void)sender;
    return YES;
}

- (void)applicationWillTerminate:(NSNotification*)notification
{
    (void)notification;
    [controller_ shutdown];
}

@end

int main(int argc, char** argv)
{
    (void)argc;
    (void)argv;
    @autoreleasepool {
        NSApplication* app = [NSApplication sharedApplication];
        static GWBAppDelegate* delegate = nil;
        delegate = [[GWBAppDelegate alloc] init];
        app.delegate = delegate;
        [app run];
    }
    return 0;
}
