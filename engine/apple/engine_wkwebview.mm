// macOS engine: WKWebView from the system WebKit, embedded directly as an NSView subview.
//
// The engine implements browser::BrowserEngine on top of the public WebKit Objective-C API:
//   * WKWebView + WKWebViewConfiguration (persistent or ephemeral WKWebsiteDataStore)
//   * WKURLSchemeHandler for "safari-ext" and "safari-start" (start page, extension pages)
//   * WKUserContentController: document-start user script, script message handler "safariExt"
//     and WKContentRuleList for native content blocking
//   * WKNavigationDelegate / WKUIDelegate / WKDownloadDelegate: policies, popups, native JS
//     dialogs, file upload panel, downloads with progress, process termination
//   * Key events are forwarded to the host as portable shortcut specs through a local NSEvent
//     monitor while the WKWebView is first responder (Command = Primary, Control = Control,
//     Option = Alt, matching browser::portableEventSpec(..., isMac = true)).
//   * Manifest V2/V3 extensions: on macOS 15.4+ (SDK with WKWebExtension headers) enabled
//     extensions found in <dataDirectory>/extensions are loaded with WKWebExtension +
//     WKWebExtensionContext + WKWebExtensionController. When the host uses the cross-platform
//     JavaScript shim (EngineCallbacks::onScriptMessage is set), the native loader stays off so
//     content scripts and background pages are not run twice. Set WB_WKWEBEXTENSION=1 or 0 to
//     force the native loader on or off. The extension directories and the
//     "extensions-state.json" enabled flags are the same files the shared core reads.
//
// API assumptions (cannot be compiled in the Linux development sandbox):
//   * Compiled with ARC (-fobjc-arc) and linked against Cocoa, WebKit and Foundation.
//   * WKWebView KVO keys used here are the documented ones: estimatedProgress, title, URL,
//     loading, canGoBack, canGoForward.
//   * The host passes an NSView* in NativeHandle::value.

#ifdef __APPLE__

#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>
#import <dispatch/dispatch.h>

#if __has_include(<WebKit/WKWebExtension.h>)
#import <WebKit/WKWebExtension.h>
#import <WebKit/WKWebExtensionContext.h>
#import <WebKit/WKWebExtensionController.h>
#import <WebKit/WKWebExtensionControllerConfiguration.h>
#define WB_HAS_WEBEXTENSION 1
#endif

#include "browser/engine.hpp"
#include "browser/json.hpp"
#include "browser/shortcuts.hpp"
#include "browser/url.hpp"
#include "browser/util.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

class WKWebViewEngine;

// ------------------------------------------------------------------------------------------------
// Key conversion: NSEvent -> portable shortcut key token (see browser::normalizeKeyToken)
// ------------------------------------------------------------------------------------------------

static std::string keyTokenFromEvent(NSEvent* event)
{
    NSString* chars = event.charactersIgnoringModifiers;
    if (chars.length == 0)
        return std::string();
    unichar c = [chars characterAtIndex:0];
    switch (c) {
    case NSUpArrowFunctionKey: return "Up";
    case NSDownArrowFunctionKey: return "Down";
    case NSLeftArrowFunctionKey: return "Left";
    case NSRightArrowFunctionKey: return "Right";
    case NSHomeFunctionKey: return "Home";
    case NSEndFunctionKey: return "End";
    case NSPageUpFunctionKey: return "PageUp";
    case NSPageDownFunctionKey: return "PageDown";
    case NSDeleteFunctionKey: return "Delete";
    case NSDeleteCharacter:
    case NSBackspaceCharacter: return "Backspace";
    case NSEnterCharacter:
    case '\r':
    case '\n': return "Enter";
    case '\t': return "Tab";
    case 0x1B: return "Escape";
    case ' ': return "Space";
    default: break;
    }
    if (c >= NSF1FunctionKey && c <= NSF12FunctionKey) {
        char buffer[8];
        std::snprintf(buffer, sizeof(buffer), "F%d", static_cast<int>(c - NSF1FunctionKey + 1));
        return buffer;
    }
    if (c >= 0x21 && c <= 0x7E) {
        char ch = static_cast<char>(c);
        if (ch >= 'a' && ch <= 'z')
            ch = static_cast<char>(ch - 'a' + 'A');
        return std::string(1, ch);
    }
    return std::string();
}

static bool navigationHasUserGesture(WKNavigationAction* action)
{
    switch (action.navigationType) {
    case WKNavigationTypeLinkActivated:
    case WKNavigationTypeFormSubmitted:
    case WKNavigationTypeBackForward:
    case WKNavigationTypeReload:
    case WKNavigationTypeFormResubmitted:
        return true;
    default:
        return false;
    }
}

static std::string nsStringToStd(NSString* value)
{
    if (!value)
        return std::string();
    const char* utf8 = value.UTF8String;
    return utf8 ? std::string(utf8) : std::string();
}

static NSString* stdToNSString(const std::string& value)
{
    return [NSString stringWithUTF8String:value.c_str()] ?: @"";
}

// Converts a page script result into the string form the shared core expects: plain strings stay
// strings, booleans become "true"/"false" (like JSCValue stringification), numbers/objects are
// serialized as JSON.
static std::string scriptResultToString(id result, NSError* error)
{
    if (error)
        return std::string();
    if (!result || result == [NSNull null])
        return std::string();
    if ([result isKindOfClass:[NSString class]])
        return nsStringToStd((NSString*)result);
    if ([result isKindOfClass:[NSNumber class]]) {
        NSNumber* number = (NSNumber*)result;
        if (CFGetTypeID((__bridge CFTypeRef)number) == CFBooleanGetTypeID())
            return number.boolValue ? "true" : "false";
        return nsStringToStd(number.stringValue);
    }
    if ([NSJSONSerialization isValidJSONObject:result]) {
        NSData* data = [NSJSONSerialization dataWithJSONObject:result options:0 error:nil];
        if (data) {
            NSString* text = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
            return nsStringToStd(text);
        }
    }
    return nsStringToStd([result description]);
}

static NSData* pngDataFromImageData(NSData* data)
{
    if (!data || data.length == 0)
        return nil;
    static const unsigned char pngSignature[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    if (data.length >= 8 && std::memcmp(data.bytes, pngSignature, 8) == 0)
        return data;
    NSImage* image = [[NSImage alloc] initWithData:data];
    if (!image)
        return nil;
    const NSInteger side = 32;
    NSBitmapImageRep* rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
                                                                    pixelsWide:side
                                                                    pixelsHigh:side
                                                                 bitsPerSample:8
                                                               samplesPerPixel:4
                                                                      hasAlpha:YES
                                                                      isPlanar:NO
                                                                colorSpaceName:NSDeviceRGBColorSpace
                                                                   bytesPerRow:0
                                                                  bitsPerPixel:0];
    if (!rep)
        return nil;
    [NSGraphicsContext saveGraphicsState];
    NSGraphicsContext* context = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep];
    if (context) {
        [NSGraphicsContext setCurrentContext:context];
        [image drawInRect:NSMakeRect(0, 0, side, side) fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0];
    }
    [NSGraphicsContext restoreGraphicsState];
    return [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
}

// ------------------------------------------------------------------------------------------------
// Objective-C helper objects (implementations live after WKWebViewEngine so they can call it)
// ------------------------------------------------------------------------------------------------

@interface WBUserContentHandler : NSObject <WKScriptMessageHandler>
{
@public
    WKWebViewEngine* _engine;
}
- (instancetype)initWithEngine:(WKWebViewEngine*)engine;
@end

@interface WBSchemeHandler : NSObject <WKURLSchemeHandler>
{
@public
    WKWebViewEngine* _engine;
}
- (instancetype)initWithEngine:(WKWebViewEngine*)engine;
@end

@interface WBNavigationDelegate : NSObject <WKNavigationDelegate, WKUIDelegate, WKDownloadDelegate>
{
@public
    WKWebViewEngine* _engine;
}
- (instancetype)initWithEngine:(WKWebViewEngine*)engine;
@end

@interface WBKVOObserver : NSObject
{
@public
    WKWebViewEngine* _engine;
}
- (instancetype)initWithEngine:(WKWebViewEngine*)engine;
@end

@interface WBDownloadObserver : NSObject
{
@public
    WKWebViewEngine* _engine;
    WKDownload* _download;
}
- (instancetype)initWithEngine:(WKWebViewEngine*)engine download:(WKDownload*)download;
@end

// ------------------------------------------------------------------------------------------------
// The engine
// ------------------------------------------------------------------------------------------------

class WKWebViewEngine : public browser::BrowserEngine {
public:
    explicit WKWebViewEngine(const browser::EngineOptions& options);
    ~WKWebViewEngine() override;

    void setCallbacks(browser::EngineCallbacks callbacks) override;
    void attachTo(browser::NativeHandle parent) override;
    void setBounds(int x, int y, int width, int height) override;
    void setVisible(bool visible) override;
    void setFocus() override;

    void loadUrl(const std::string& url) override;
    void loadHtml(const std::string& html, const std::string& baseUrl) override;
    void reload() override;
    void reloadIgnoringCache() override;
    void stopLoading() override;
    void goBack() override;
    void goForward() override;
    bool canGoBack() const override;
    bool canGoForward() const override;
    std::string url() const override;
    std::string title() const override;
    bool isLoading() const override;
    double estimatedProgress() const override;
    std::string userAgent() const override;
    void setUserAgent(const std::string& userAgent) override;
    void setJavaScriptEnabled(bool enabled) override;
    void setBlockPopups(bool block) override;
    void setBlockCrossSiteTracking(bool block) override;
    bool javaScriptEnabled() const { return options_.javaScript; }

    void setZoom(double factor) override;
    double zoom() const override;

    void evaluateJavaScript(const std::string& script, std::function<void(const std::string&, const std::string&)> callback) override;
    void setDocumentStartScript(const std::string& js) override;
    bool installContentBlocker(const std::string& rulesJson) override;
    bool addCookies(const std::vector<browser::ImportedCookie>& cookies) override;
    std::string engineName() const override { return "WKWebView"; }

    // ---- called by the Objective-C helper objects (main thread only) --------------------------

    void handleScriptMessage(WKScriptMessage* message);
    void handleSchemeStart(id<WKURLSchemeTask> task);
    void handleSchemeStop(id<WKURLSchemeTask> task);
    bool handleKeyEvent(NSEvent* event);
    void handlePageMouseDown();

    WKNavigationActionPolicy handleNavigationAction(WKNavigationAction* action);
    WKNavigationResponsePolicy handleNavigationResponse(WKNavigationResponse* response);
    void handleDidBecomeDownload(WKDownload* download);
    void handleDownloadDestination(WKDownload* download, NSURLResponse* response, NSString* suggestedFilename, void (^completion)(NSURL*));
    void handleDownloadProgress(WKDownload* download);
    void handleDownloadFinished(WKDownload* download, bool ok, const std::string& error);

    void handleStartProvisional();
    void handleServerRedirect();
    void handleCommit();
    void handleFinish();
    void handleFailure(NSError* error);
    void handleProcessTerminated();

    void runAlert(NSString* message, void (^completion)(void));
    void runConfirm(NSString* message, void (^completion)(BOOL));
    void runPrompt(NSString* prompt, NSString* defaultText, void (^completion)(NSString*));
    void runOpenPanel(WKOpenPanelParameters* parameters, void (^completion)(NSArray<NSURL*>*));
    NSView* webViewForPopups() const { return webView_; }

    void handleObservedValue(NSString* keyPath);

private:
    struct DownloadState {
        WKDownload* download = nil;
        WBDownloadObserver* observer = nil;
        std::string url;
        std::string path;
    };

    void ensureHiddenWindow();
    void requestFavicon();
    void finishFavicon(NSData* data, const std::string& path);
    std::string faviconCacheDir() const;
    bool nativeExtensionsWanted() const;
    void maybeLoadNativeExtensions();
    void performLoadUrl(const std::string& urlString);
    void performLoadHtml(const std::string& html, const std::string& baseUrl);
    void flushPendingLoad();
    void openWithPanel(WKOpenPanelParameters* parameters, void (^completion)(NSArray<NSURL*>*));

    browser::EngineOptions options_;
    browser::EngineCallbacks callbacks_;
    std::shared_ptr<bool> alive_;

    WKWebViewConfiguration* webViewConfiguration_ = nil;
    WKUserContentController* userContentController_ = nil;
    WKWebView* webView_ = nil;
    WKContentRuleList* contentRuleList_ = nil;
    WKUserScript* documentStartScript_ = nil;
    NSWindow* hiddenWindow_ = nil;
    NSView* parentView_ = nil;
    NSView* containerView_ = nil;

    WBUserContentHandler* contentHandler_ = nil;
    WBSchemeHandler* schemeHandler_ = nil;
    WBNavigationDelegate* navigationDelegate_ = nil;
    WBKVOObserver* kvoObserver_ = nil;
    id keyMonitor_ = nil;
    id mouseMonitor_ = nil;

    std::vector<NSValue*> stoppedSchemeTasks_;
    std::map<void*, DownloadState> downloads_;
    std::string currentUserAgent_;
    std::string defaultUserAgent_;
    double zoom_ = 1.0;
    bool attached_ = false;
    bool visible_ = true;
    bool contentBlockerRequested_ = false;
    uint64_t contentFilterGeneration_ = 0;
    bool contentFilterPending_ = false;
    bool hasPendingUrl_ = false;
    bool hasPendingHtml_ = false;
    std::string pendingUrl_;
    std::string pendingHtml_;
    std::string pendingHtmlBase_;

#ifdef WB_HAS_WEBEXTENSION
    WKWebExtensionController* extensionController_ = nil;
    NSMutableArray<WKWebExtensionContext*>* extensionContexts_ = nil;
    bool extensionLoadStarted_ = false;
#endif
};

WKWebViewEngine::WKWebViewEngine(const browser::EngineOptions& options)
    : options_(options)
    , alive_(std::make_shared<bool>(true))
{
    @autoreleasepool {
        // Default user agent string (Safari-compatible); the host may override it.
        defaultUserAgent_ = "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.0 Safari/605.1.15";
        currentUserAgent_ = options_.userAgent.empty() ? defaultUserAgent_ : options_.userAgent;

        contentHandler_ = [[WBUserContentHandler alloc] initWithEngine:this];
        schemeHandler_ = [[WBSchemeHandler alloc] initWithEngine:this];
        navigationDelegate_ = [[WBNavigationDelegate alloc] initWithEngine:this];
        kvoObserver_ = [[WBKVOObserver alloc] initWithEngine:this];

        webViewConfiguration_ = [[WKWebViewConfiguration alloc] init];
        if (options_.privateMode)
            webViewConfiguration_.websiteDataStore = [WKWebsiteDataStore nonPersistentDataStore];
        else
            webViewConfiguration_.websiteDataStore = [WKWebsiteDataStore defaultDataStore];

        WKPreferences* preferences = webViewConfiguration_.preferences;
        preferences.javaScriptEnabled = options_.javaScript;
        preferences.javaScriptCanOpenWindowsAutomatically = !options_.blockPopups;
        // WKWebView has no public API to enable developer extras (Web Inspector); the option is
        // honoured on Linux and Windows only.
        webViewConfiguration_.defaultWebpagePreferences.allowsContentJavaScript = options_.javaScript;
        webViewConfiguration_.mediaTypesRequiringUserActionForPlayback = WKAudiovisualMediaTypeNone;

        userContentController_ = [[WKUserContentController alloc] init];
        [userContentController_ addScriptMessageHandler:contentHandler_ name:@"safariExt"];
        webViewConfiguration_.userContentController = userContentController_;
        [webViewConfiguration_ setURLSchemeHandler:schemeHandler_ forURLScheme:@"safari-ext"];
        [webViewConfiguration_ setURLSchemeHandler:schemeHandler_ forURLScheme:@"safari-start"];

#ifdef WB_HAS_WEBEXTENSION
        if (@available(macOS 15.4, *)) {
            if (!options_.dataDirectory.empty()) {
                WKWebExtensionControllerConfiguration* controllerConfiguration = [WKWebExtensionControllerConfiguration defaultConfiguration];
                extensionController_ = [[WKWebExtensionController alloc] initWithConfiguration:controllerConfiguration];
                extensionContexts_ = [NSMutableArray array];
                webViewConfiguration_.webExtensionController = extensionController_;
            }
        }
#endif

        webView_ = [[WKWebView alloc] initWithFrame:NSMakeRect(0, 0, 800, 600) configuration:webViewConfiguration_];
        webView_.navigationDelegate = navigationDelegate_;
        webView_.UIDelegate = navigationDelegate_;
        webView_.allowsBackForwardNavigationGestures = YES;
        webView_.allowsMagnification = YES;
        webView_.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        if (!options_.userAgent.empty())
            webView_.customUserAgent = stdToNSString(options_.userAgent);
        else
            webView_.customUserAgent = nil;

        for (NSString* keyPath in @[ @"estimatedProgress", @"title", @"URL", @"loading", @"canGoBack", @"canGoForward" ])
            [webView_ addObserver:kvoObserver_ forKeyPath:keyPath options:NSKeyValueObservingOptionNew context:nullptr];

        // Hidden views (extension background pages) still need a window to run timers and network.
        ensureHiddenWindow();

        // Keyboard shortcuts and clicks inside the page are observed app-locally while this web
        // view is first responder. The host's Qt/AppKit chrome keeps its own key handling.
        WKWebViewEngine* engine = this;
        keyMonitor_ = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown handler:^NSEvent*(NSEvent* event) {
            if (!engine->webView_ || !engine->webView_.window || event.window != engine->webView_.window)
                return event;
            NSResponder* responder = engine->webView_.window.firstResponder;
            BOOL inPage = (responder == engine->webView_) || ([responder isKindOfClass:[NSView class]] && [(NSView*)responder isDescendantOf:engine->webView_]);
            if (!inPage)
                return event;
            return engine->handleKeyEvent(event) ? nil : event;
        }];
        mouseMonitor_ = [NSEvent addLocalMonitorForEventsMatchingMask:(NSEventMaskLeftMouseDown | NSEventMaskRightMouseDown) handler:^NSEvent*(NSEvent* event) {
            if (!engine->webView_ || !engine->webView_.window || event.window != engine->webView_.window)
                return event;
            NSView* hit = [engine->webView_ hitTest:[engine->webView_ convertPoint:event.locationInWindow fromView:nil]];
            if (hit)
                engine->handlePageMouseDown();
            return event;
        }];

        if (!options_.contentBlockerJson.empty() && options_.contentBlockerJson != "[]")
            installContentBlocker(options_.contentBlockerJson);
    }
}

WKWebViewEngine::~WKWebViewEngine()
{
    *alive_ = false;
    callbacks_ = {};
    @autoreleasepool {
        if (keyMonitor_) {
            [NSEvent removeMonitor:keyMonitor_];
            keyMonitor_ = nil;
        }
        if (mouseMonitor_) {
            [NSEvent removeMonitor:mouseMonitor_];
            mouseMonitor_ = nil;
        }
        for (auto& item : downloads_) {
            if (item.second.observer && item.second.download) {
                NSProgress* progress = item.second.download.progress;
                [progress removeObserver:item.second.observer forKeyPath:@"fractionCompleted"];
                [progress removeObserver:item.second.observer forKeyPath:@"completedUnitCount"];
                [progress removeObserver:item.second.observer forKeyPath:@"totalUnitCount"];
            }
            item.second.download.delegate = nil;
            [item.second.download cancel:^(NSData*) {}];
        }
        downloads_.clear();

        if (webView_) {
            for (NSString* keyPath in @[ @"estimatedProgress", @"title", @"URL", @"loading", @"canGoBack", @"canGoForward" ])
                [webView_ removeObserver:kvoObserver_ forKeyPath:keyPath];
            webView_.navigationDelegate = nil;
            webView_.UIDelegate = nil;
            [webView_ stopLoading];
            [userContentController_ removeScriptMessageHandlerForName:@"safariExt"];
            [webView_ removeFromSuperview];
            webView_ = nil;
        }
        if (hiddenWindow_) {
            hiddenWindow_.releasedWhenClosed = NO;
            [hiddenWindow_ close];
            hiddenWindow_ = nil;
        }
#ifdef WB_HAS_WEBEXTENSION
        if (@available(macOS 15.4, *)) {
            if (extensionController_) {
                for (WKWebExtensionContext* context in extensionContexts_)
                    [extensionController_ unloadExtensionContext:context error:nil];
            }
            extensionContexts_ = nil;
            extensionController_ = nil;
        }
#endif
        parentView_ = nil;
        containerView_ = nil;
        contentRuleList_ = nil;
        documentStartScript_ = nil;
        contentHandler_ = nil;
        schemeHandler_ = nil;
        navigationDelegate_ = nil;
        kvoObserver_ = nil;
        userContentController_ = nil;
        webViewConfiguration_ = nil;
    }
}

void WKWebViewEngine::setCallbacks(browser::EngineCallbacks callbacks)
{
    callbacks_ = std::move(callbacks);
}

void WKWebViewEngine::ensureHiddenWindow()
{
    if (hiddenWindow_ || !webView_)
        return;
    hiddenWindow_ = [[NSWindow alloc] initWithContentRect:NSMakeRect(-10000, -10000, 800, 600)
                                                styleMask:NSWindowStyleMaskBorderless
                                                  backing:NSBackingStoreBuffered
                                                    defer:NO];
    hiddenWindow_.releasedWhenClosed = NO;
    containerView_ = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 800, 600)];
    hiddenWindow_.contentView = containerView_;
    [containerView_ addSubview:webView_];
    webView_.frame = containerView_.bounds;
}

void WKWebViewEngine::attachTo(browser::NativeHandle parent)
{
    if (!parent.isValid() || !webView_)
        return;
    NSView* view = (__bridge NSView*)parent.value;
    if (!view)
        return;
    [webView_ removeFromSuperview];
    parentView_ = view;
    webView_.frame = view.bounds;
    webView_.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [view addSubview:webView_];
    webView_.hidden = !visible_;
    attached_ = true;
}

void WKWebViewEngine::setBounds(int x, int y, int width, int height)
{
    (void)x;
    (void)y;
    if (!webView_)
        return;
    if (parentView_)
        webView_.frame = parentView_.bounds;
    else if (width > 0 && height > 0)
        webView_.frame = NSMakeRect(0, 0, width, height);
}

void WKWebViewEngine::setVisible(bool visible)
{
    visible_ = visible;
    if (webView_)
        webView_.hidden = !visible;
}

void WKWebViewEngine::setFocus()
{
    if (!webView_)
        return;
    NSWindow* window = webView_.window;
    if (window) {
        if (!window.isKeyWindow)
            [window makeKeyWindow];
        [window makeFirstResponder:webView_];
    }
}

void WKWebViewEngine::loadUrl(const std::string& urlString)
{
    if (!webView_ || urlString.empty())
        return;
    maybeLoadNativeExtensions();
    if (contentFilterPending_) {
        // Hold the first navigation until the native content filter is compiled, so the first
        // page load is already filtered.
        pendingUrl_ = urlString;
        hasPendingUrl_ = true;
        hasPendingHtml_ = false;
        pendingHtml_.clear();
        pendingHtmlBase_.clear();
        return;
    }
    performLoadUrl(urlString);
}

void WKWebViewEngine::performLoadUrl(const std::string& urlString)
{
    if (!webView_ || urlString.empty())
        return;
    NSURL* target = [NSURL URLWithString:stdToNSString(urlString)];
    if (!target) {
        // Fall back to a percent-encoded URL (spaces and other characters typed by the user).
        NSString* encoded = [stdToNSString(urlString) stringByAddingPercentEncodingWithAllowedCharacters:[NSCharacterSet URLQueryAllowedCharacterSet]];
        target = encoded ? [NSURL URLWithString:encoded] : nil;
    }
    if (!target) {
        if (callbacks_.onLoadFinished)
            callbacks_.onLoadFinished(false, "Invalid URL");
        return;
    }
    [webView_ loadRequest:[NSURLRequest requestWithURL:target]];
}

void WKWebViewEngine::loadHtml(const std::string& html, const std::string& baseUrl)
{
    if (!webView_)
        return;
    maybeLoadNativeExtensions();
    if (contentFilterPending_) {
        pendingHtml_ = html;
        pendingHtmlBase_ = baseUrl;
        hasPendingHtml_ = true;
        hasPendingUrl_ = false;
        pendingUrl_.clear();
        return;
    }
    performLoadHtml(html, baseUrl);
}

void WKWebViewEngine::performLoadHtml(const std::string& html, const std::string& baseUrl)
{
    if (!webView_)
        return;
    NSURL* base = baseUrl.empty() ? nil : [NSURL URLWithString:stdToNSString(baseUrl)];
    [webView_ loadHTMLString:stdToNSString(html) baseURL:base];
}

void WKWebViewEngine::reload()
{
    if (webView_)
        [webView_ reload];
}

void WKWebViewEngine::reloadIgnoringCache()
{
    if (webView_)
        [webView_ reloadFromOrigin];
}

void WKWebViewEngine::stopLoading()
{
    if (webView_)
        [webView_ stopLoading];
}

void WKWebViewEngine::goBack()
{
    if (webView_ && webView_.canGoBack)
        [webView_ goBack];
}

void WKWebViewEngine::goForward()
{
    if (webView_ && webView_.canGoForward)
        [webView_ goForward];
}

bool WKWebViewEngine::canGoBack() const
{
    return webView_ ? webView_.canGoBack == YES : false;
}

bool WKWebViewEngine::canGoForward() const
{
    return webView_ ? webView_.canGoForward == YES : false;
}

std::string WKWebViewEngine::url() const
{
    if (!webView_ || !webView_.URL)
        return std::string();
    return nsStringToStd(webView_.URL.absoluteString);
}

std::string WKWebViewEngine::title() const
{
    if (!webView_ || !webView_.title)
        return std::string();
    return nsStringToStd(webView_.title);
}

bool WKWebViewEngine::isLoading() const
{
    return webView_ ? webView_.loading == YES : false;
}

double WKWebViewEngine::estimatedProgress() const
{
    return webView_ ? webView_.estimatedProgress : 0.0;
}

std::string WKWebViewEngine::userAgent() const
{
    if (webView_ && webView_.customUserAgent.length > 0)
        return nsStringToStd(webView_.customUserAgent);
    return currentUserAgent_;
}

void WKWebViewEngine::setUserAgent(const std::string& userAgent)
{
    options_.userAgent = userAgent;
    if (userAgent.empty()) {
        currentUserAgent_ = defaultUserAgent_;
        if (webView_)
            webView_.customUserAgent = nil;
    } else {
        currentUserAgent_ = userAgent;
        if (webView_)
            webView_.customUserAgent = stdToNSString(userAgent);
    }
}

void WKWebViewEngine::setJavaScriptEnabled(bool enabled)
{
    options_.javaScript = enabled;
    if (webViewConfiguration_) {
        webViewConfiguration_.preferences.javaScriptEnabled = enabled;
        webViewConfiguration_.defaultWebpagePreferences.allowsContentJavaScript = enabled;
    }
}

void WKWebViewEngine::setBlockPopups(bool block)
{
    options_.blockPopups = block;
    if (webViewConfiguration_)
        webViewConfiguration_.preferences.javaScriptCanOpenWindowsAutomatically = !block;
}

void WKWebViewEngine::setBlockCrossSiteTracking(bool block)
{
    // WKWebView has no public API to switch WebKit's tracking prevention per view; WebKit applies
    // its built-in tracking prevention to all apps. Keep the option for popup/extension logic.
    options_.blockCrossSiteTracking = block;
}

void WKWebViewEngine::setZoom(double factor)
{
    if (!webView_ || factor <= 0.0)
        return;
    zoom_ = factor;
    webView_.pageZoom = factor;
}

double WKWebViewEngine::zoom() const
{
    return webView_ ? webView_.pageZoom : zoom_;
}

void WKWebViewEngine::evaluateJavaScript(const std::string& script, std::function<void(const std::string&, const std::string&)> callback)
{
    if (!webView_) {
        if (callback)
            callback(std::string(), "No web view");
        return;
    }
    std::shared_ptr<bool> alive = alive_;
    [webView_ evaluateJavaScript:stdToNSString(script) completionHandler:^(id result, NSError* error) {
        if (!alive || !*alive || !callback)
            return;
        if (error) {
            callback(std::string(), nsStringToStd(error.localizedDescription ?: @"JavaScript error"));
            return;
        }
        callback(scriptResultToString(result, nil), std::string());
    }];
}

void WKWebViewEngine::setDocumentStartScript(const std::string& js)
{
    if (!userContentController_)
        return;
    if (documentStartScript_ || js.empty()) {
        // WKUserContentController has no single-script removal API; this controller only holds
        // the engine's own document-start script, so remove all and add the new one below.
        [userContentController_ removeAllUserScripts];
        documentStartScript_ = nil;
    }
    if (js.empty())
        return;
    WKUserScript* script = [[WKUserScript alloc] initWithSource:stdToNSString(js)
                                                   injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                                                forMainFrameOnly:YES];
    [userContentController_ addUserScript:script];
    documentStartScript_ = script;
}

bool WKWebViewEngine::installContentBlocker(const std::string& rulesJson)
{
    if (rulesJson.empty() || rulesJson == "[]" || !userContentController_)
        return false;
    WKContentRuleListStore* store = [WKContentRuleListStore defaultStore];
    NSString* identifier = @"gwb-blocker";
    NSString* encoded = stdToNSString(rulesJson);
    contentBlockerRequested_ = true;
    contentFilterPending_ = true;
    uint64_t generation = ++contentFilterGeneration_;
    std::shared_ptr<bool> alive = alive_;
    WKWebViewEngine* engine = this;
    [store compileContentRuleListForIdentifier:identifier
                      encodedContentRuleList:encoded
                           completionHandler:^(WKContentRuleList* ruleList, NSError* error) {
        dispatch_async(dispatch_get_main_queue(), ^{
            if (!*alive || generation != engine->contentFilterGeneration_)
                return;
            engine->contentFilterPending_ = false;
            if (!ruleList || error) {
                if (error)
                    NSLog(@"[GWB] content blocker compile failed: %@", error.localizedDescription);
            } else {
                [engine->userContentController_ removeAllContentRuleLists];
                [engine->userContentController_ addContentRuleList:ruleList];
                engine->contentRuleList_ = ruleList;
            }
            engine->flushPendingLoad();
        });
    }];
    return true;
}

void WKWebViewEngine::flushPendingLoad()
{
    if (contentFilterPending_)
        return;
    if (hasPendingUrl_) {
        std::string url = pendingUrl_;
        pendingUrl_.clear();
        hasPendingUrl_ = false;
        performLoadUrl(url);
    } else if (hasPendingHtml_) {
        std::string html = pendingHtml_;
        std::string base = pendingHtmlBase_;
        pendingHtml_.clear();
        pendingHtmlBase_.clear();
        hasPendingHtml_ = false;
        performLoadHtml(html, base);
    }
}

bool WKWebViewEngine::addCookies(const std::vector<browser::ImportedCookie>& cookies)
{
    if (cookies.empty() || !webViewConfiguration_)
        return false;
    WKHTTPCookieStore* cookieStore = webViewConfiguration_.websiteDataStore.httpCookieStore;
    if (!cookieStore)
        return false;
    NSUInteger added = 0;
    for (const auto& item : cookies) {
        NSMutableDictionary* properties = [NSMutableDictionary dictionary];
        properties[NSHTTPCookieName] = stdToNSString(item.name);
        properties[NSHTTPCookieValue] = stdToNSString(item.value);
        properties[NSHTTPCookieDomain] = stdToNSString(item.domain);
        properties[NSHTTPCookiePath] = stdToNSString(item.path.empty() ? std::string("/") : item.path);
        if (item.expiry > 0)
            properties[NSHTTPCookieExpires] = [NSDate dateWithTimeIntervalSince1970:static_cast<NSTimeInterval>(item.expiry)];
        if (item.secure)
            properties[NSHTTPCookieSecure] = @"TRUE";
        NSHTTPCookie* cookie = [NSHTTPCookie cookieWithProperties:properties];
        if (!cookie)
            continue;
        [cookieStore setCookie:cookie completionHandler:^{}];
        ++added;
    }
    return added > 0;
}

// ------------------------------------------------------------------------------------------------
// Scheme handling (safari-ext://, safari-start://)
// ------------------------------------------------------------------------------------------------

void WKWebViewEngine::handleSchemeStart(id<WKURLSchemeTask> task)
{
    stoppedSchemeTasks_.clear();
    NSString* urlString = task.request.URL.absoluteString ?: @"";
    std::string mime;
    std::string body;
    bool found = callbacks_.onSchemeRequest && callbacks_.onSchemeRequest(nsStringToStd(urlString), mime, body);
    if (!found) {
        NSError* error = [NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorFileDoesNotExist userInfo:nil];
        [task didFailWithError:error];
        return;
    }
    NSData* data = [NSData dataWithBytes:body.data() length:body.size()];
    NSString* type = mime.empty() ? @"application/octet-stream" : stdToNSString(mime);
    NSURLResponse* response = [[NSURLResponse alloc] initWithURL:task.request.URL
                                                        MIMEType:type
                                           expectedContentLength:(NSInteger)data.length
                                            textEncodingName:nil];
    // While this method runs the task cannot have been stopped yet, so the calls below are safe.
    [task didReceiveResponse:response];
    if (data.length > 0)
        [task didReceiveData:data];
    [task didFinish];
}

void WKWebViewEngine::handleSchemeStop(id<WKURLSchemeTask> task)
{
    // The scheme handler answers synchronously, so a task is normally finished before it can be
    // stopped. Record it anyway so a late stop never crashes.
    stoppedSchemeTasks_.push_back([NSValue valueWithPointer:(__bridge void*)task]);
}

// ------------------------------------------------------------------------------------------------
// Script messages (safariExt bridge for the Manifest V2 shim)
// ------------------------------------------------------------------------------------------------

void WKWebViewEngine::handleScriptMessage(WKScriptMessage* message)
{
    if (!message || ![message.name isEqualToString:@"safariExt"])
        return;
    id body = message.body;
    std::string jsonMessage;
    if ([body isKindOfClass:[NSString class]]) {
        jsonMessage = nsStringToStd((NSString*)body);
    } else if (body) {
        NSData* data = [NSJSONSerialization isValidJSONObject:body]
            ? [NSJSONSerialization dataWithJSONObject:body options:0 error:nil]
            : nil;
        if (data) {
            NSString* text = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
            jsonMessage = nsStringToStd(text);
        }
    }
    if (jsonMessage.empty() || !callbacks_.onScriptMessage)
        return;
    std::string reply = callbacks_.onScriptMessage(jsonMessage, false);
    if (reply.empty())
        return;
    // Asynchronous transport: deliver the response to the context that asked for it.
    browser::Json envelope = browser::Json::parse(jsonMessage);
    std::string contextId = envelope.getString("ctx");
    if (contextId.empty())
        return;
    std::string js = "window.__safariExtDeliver && window.__safariExtDeliver(" + browser::util::jsString(contextId)
        + ",JSON.parse(" + browser::util::jsString(reply) + "));";
    evaluateJavaScript(js, nullptr);
}

// ------------------------------------------------------------------------------------------------
// Keyboard and page focus
// ------------------------------------------------------------------------------------------------

bool WKWebViewEngine::handleKeyEvent(NSEvent* event)
{
    if (!callbacks_.onKeyEvent)
        return false;
    NSEventModifierFlags flags = event.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask;
    bool command = (flags & NSEventModifierFlagCommand) != 0;
    bool control = (flags & NSEventModifierFlagControl) != 0;
    bool option = (flags & NSEventModifierFlagOption) != 0;
    bool shift = (flags & NSEventModifierFlagShift) != 0;
    std::string token = keyTokenFromEvent(event);
    if (token.empty())
        return false;
    // On Apple platforms Command is "Primary" and the physical Control key is "Control".
    std::string spec = browser::portableEventSpec(token, command, option, shift, control, true);
    if (spec.empty())
        return false;
    std::string text;
    if (!command && !option && !control) {
        NSString* chars = event.characters;
        if (chars.length > 0) {
            unichar c = [chars characterAtIndex:0];
            if (c >= 0x20 && c != 0x7F && c < 0xF700) {
                const char* utf8 = chars.UTF8String;
                if (utf8)
                    text = utf8;
            }
        }
    }
    return callbacks_.onKeyEvent(spec, text);
}

void WKWebViewEngine::handlePageMouseDown()
{
    setFocus();
    if (callbacks_.onPageFocused)
        callbacks_.onPageFocused();
}

// ------------------------------------------------------------------------------------------------
// Navigation policy, popups and downloads
// ------------------------------------------------------------------------------------------------

WKNavigationActionPolicy WKWebViewEngine::handleNavigationAction(WKNavigationAction* action)
{
    NSURL* target = action.request.URL;
    std::string targetUrl = target ? nsStringToStd(target.absoluteString) : std::string();
    bool userGesture = navigationHasUserGesture(action);

    // target="_blank", window.open() or a cmd-click has no target frame: the host opens a tab or
    // blocks the popup.
    if (!action.targetFrame) {
        if (!targetUrl.empty() && targetUrl != "about:blank") {
            if (options_.blockPopups && !userGesture) {
                if (callbacks_.onPopupBlocked)
                    callbacks_.onPopupBlocked(targetUrl);
            } else if (callbacks_.onNewTabRequested) {
                callbacks_.onNewTabRequested(targetUrl, userGesture, true);
            }
        }
        return WKNavigationActionPolicyCancel;
    }

    bool allow = true;
    if (callbacks_.onNavigationPolicy)
        allow = callbacks_.onNavigationPolicy(targetUrl, action.targetFrame.isMainFrame, userGesture);
    if (!allow)
        return WKNavigationActionPolicyCancel;
    if (action.shouldPerformDownload)
        return WKNavigationActionPolicyDownload;
    return WKNavigationActionPolicyAllow;
}

WKNavigationResponsePolicy WKWebViewEngine::handleNavigationResponse(WKNavigationResponse* response)
{
    if (!response.canShowMIMEType && response.isForMainFrame)
        return WKNavigationResponsePolicyDownload;
    return WKNavigationResponsePolicyAllow;
}

void WKWebViewEngine::handleDidBecomeDownload(WKDownload* download)
{
    if (!download)
        return;
    download.delegate = navigationDelegate_;
    NSProgress* progress = download.progress;
    WBDownloadObserver* observer = [[WBDownloadObserver alloc] initWithEngine:this download:download];
    if (progress) {
        [progress addObserver:observer forKeyPath:@"fractionCompleted" options:NSKeyValueObservingOptionNew context:nullptr];
        [progress addObserver:observer forKeyPath:@"completedUnitCount" options:NSKeyValueObservingOptionNew context:nullptr];
        [progress addObserver:observer forKeyPath:@"totalUnitCount" options:NSKeyValueObservingOptionNew context:nullptr];
    }
    DownloadState state;
    state.download = download;
    state.observer = observer;
    state.url = download.originalRequest.URL ? nsStringToStd(download.originalRequest.URL.absoluteString) : std::string();
    downloads_[(__bridge void*)download] = state;
}

void WKWebViewEngine::handleDownloadDestination(WKDownload* download, NSURLResponse* response, NSString* suggestedFilename, void (^completion)(NSURL*))
{
    auto it = downloads_.find((__bridge void*)download);
    if (it == downloads_.end()) {
        completion(nil);
        return;
    }
    DownloadState& state = it->second;
    if (state.url.empty() && download.originalRequest.URL)
        state.url = nsStringToStd(download.originalRequest.URL.absoluteString);
    std::string suggested = nsStringToStd(suggestedFilename);
    if (suggested.empty()) {
        std::string urlName = browser::util::baseName(state.url.substr(0, state.url.find('?')));
        suggested = urlName.empty() ? "download" : urlName;
    }
    std::string mime = response ? nsStringToStd(response.MIMEType) : std::string();
    std::string destination;
    if (callbacks_.onDownloadRequested)
        destination = callbacks_.onDownloadRequested(state.url, browser::util::sanitizeFilename(suggested), mime);
    if (destination.empty()) {
        // Cancelled by the host (or no handler): fail the download cleanly.
        if (callbacks_.onDownloadProgress)
            callbacks_.onDownloadProgress(state.url, std::string(), 0, -1, true, false, "Download cancelled");
        if (state.observer && download.progress) {
            [download.progress removeObserver:state.observer forKeyPath:@"fractionCompleted"];
            [download.progress removeObserver:state.observer forKeyPath:@"completedUnitCount"];
            [download.progress removeObserver:state.observer forKeyPath:@"totalUnitCount"];
        }
        download.delegate = nil;
        downloads_.erase(it);
        completion(nil);
        return;
    }
    state.path = destination;
    completion([NSURL fileURLWithPath:stdToNSString(destination)]);
}

void WKWebViewEngine::handleDownloadProgress(WKDownload* download)
{
    auto it = downloads_.find((__bridge void*)download);
    if (it == downloads_.end())
        return;
    DownloadState& state = it->second;
    if (state.path.empty())
        return;
    NSProgress* progress = download.progress;
    long long received = progress ? progress.completedUnitCount : 0;
    long long total = (progress && progress.totalUnitCount > 0) ? progress.totalUnitCount : -1;
    if (callbacks_.onDownloadProgress)
        callbacks_.onDownloadProgress(state.url, state.path, received, total, false, true, std::string());
}

void WKWebViewEngine::handleDownloadFinished(WKDownload* download, bool ok, const std::string& error)
{
    auto it = downloads_.find((__bridge void*)download);
    if (it == downloads_.end())
        return;
    DownloadState state = it->second;
    if (state.observer && download.progress) {
        [download.progress removeObserver:state.observer forKeyPath:@"fractionCompleted"];
        [download.progress removeObserver:state.observer forKeyPath:@"completedUnitCount"];
        [download.progress removeObserver:state.observer forKeyPath:@"totalUnitCount"];
    }
    download.delegate = nil;
    downloads_.erase(it);
    long long received = 0;
    long long total = -1;
    if (download.progress) {
        received = download.progress.completedUnitCount;
        if (download.progress.totalUnitCount > 0)
            total = download.progress.totalUnitCount;
    }
    if (callbacks_.onDownloadProgress)
        callbacks_.onDownloadProgress(state.url, state.path, received, total, true, ok, error);
}

// ------------------------------------------------------------------------------------------------
// Navigation lifecycle
// ------------------------------------------------------------------------------------------------

void WKWebViewEngine::handleStartProvisional()
{
    if (callbacks_.onLoadStarted)
        callbacks_.onLoadStarted();
    if (callbacks_.onLoadingChanged)
        callbacks_.onLoadingChanged(true);
}

void WKWebViewEngine::handleServerRedirect()
{
    if (callbacks_.onUrlChanged)
        callbacks_.onUrlChanged(url());
}

void WKWebViewEngine::handleCommit()
{
    if (callbacks_.onUrlChanged)
        callbacks_.onUrlChanged(url());
    if (callbacks_.onNavigationStateChanged)
        callbacks_.onNavigationStateChanged(canGoBack(), canGoForward());
}

void WKWebViewEngine::handleFinish()
{
    if (callbacks_.onProgress)
        callbacks_.onProgress(1.0);
    if (callbacks_.onUrlChanged)
        callbacks_.onUrlChanged(url());
    if (callbacks_.onTitleChanged)
        callbacks_.onTitleChanged(title());
    if (callbacks_.onLoadingChanged)
        callbacks_.onLoadingChanged(false);
    if (callbacks_.onNavigationStateChanged)
        callbacks_.onNavigationStateChanged(canGoBack(), canGoForward());
    if (callbacks_.onLoadFinished)
        callbacks_.onLoadFinished(true, std::string());
    requestFavicon();
}

void WKWebViewEngine::handleFailure(NSError* error)
{
    std::string message = error && error.localizedDescription ? nsStringToStd(error.localizedDescription) : "Load failed";
    if (callbacks_.onLoadingChanged)
        callbacks_.onLoadingChanged(false);
    if (callbacks_.onLoadFinished)
        callbacks_.onLoadFinished(false, message);
}

void WKWebViewEngine::handleProcessTerminated()
{
    if (callbacks_.onProcessTerminated)
        callbacks_.onProcessTerminated("Web content process terminated");
}

// ------------------------------------------------------------------------------------------------
// Native JavaScript dialogs
// ------------------------------------------------------------------------------------------------

void WKWebViewEngine::runAlert(NSString* message, void (^completion)(void))
{
    browser::ScriptDialogRequest request;
    request.type = browser::ScriptDialogType::Alert;
    request.message = nsStringToStd(message);
    request.url = url();
    bool accepted = true;
    std::string response;
    bool handled = callbacks_.onScriptDialog && callbacks_.onScriptDialog(request, accepted, response);
    if (handled) {
        // The host showed its dialog; the block keeps the page running.
        completion();
        return;
    }
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = title().empty() ? @"JavaScript" : stdToNSString(title());
    alert.informativeText = message ?: @"";
    [alert addButtonWithTitle:@"OK"];
    [alert runModal];
    completion();
}

void WKWebViewEngine::runConfirm(NSString* message, void (^completion)(BOOL))
{
    browser::ScriptDialogRequest request;
    request.type = browser::ScriptDialogType::Confirm;
    request.message = nsStringToStd(message);
    request.url = url();
    bool accepted = false;
    std::string response;
    if (callbacks_.onScriptDialog && callbacks_.onScriptDialog(request, accepted, response)) {
        completion(accepted ? YES : NO);
        return;
    }
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = title().empty() ? @"JavaScript" : stdToNSString(title());
    alert.informativeText = message ?: @"";
    [alert addButtonWithTitle:@"OK"];
    [alert addButtonWithTitle:@"Cancel"];
    NSModalResponse result = [alert runModal];
    completion(result == NSAlertFirstButtonReturn ? YES : NO);
}

void WKWebViewEngine::runPrompt(NSString* prompt, NSString* defaultText, void (^completion)(NSString*))
{
    browser::ScriptDialogRequest request;
    request.type = browser::ScriptDialogType::Prompt;
    request.message = nsStringToStd(prompt);
    request.defaultText = nsStringToStd(defaultText);
    request.url = url();
    bool accepted = false;
    std::string response = request.defaultText;
    if (callbacks_.onScriptDialog && callbacks_.onScriptDialog(request, accepted, response)) {
        completion(accepted ? stdToNSString(response) : nil);
        return;
    }
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = title().empty() ? @"JavaScript" : stdToNSString(title());
    alert.informativeText = prompt ?: @"";
    [alert addButtonWithTitle:@"OK"];
    [alert addButtonWithTitle:@"Cancel"];
    NSTextField* field = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 260, 24)];
    field.stringValue = defaultText ?: @"";
    alert.accessoryView = field;
    NSModalResponse result = [alert runModal];
    completion(result == NSAlertFirstButtonReturn ? field.stringValue : nil);
}

void WKWebViewEngine::runOpenPanel(WKOpenPanelParameters* parameters, void (^completion)(NSArray<NSURL*>*))
{
    NSOpenPanel* panel = [NSOpenPanel openPanel];
    BOOL allowsDirectories = NO;
    if (@available(macOS 12.0, *))
        allowsDirectories = parameters ? parameters.allowsDirectories : NO;
    panel.canChooseFiles = YES;
    panel.canChooseDirectories = allowsDirectories;
    panel.allowsMultipleSelection = parameters ? parameters.allowsMultipleSelection : NO;
    if (webView_.window) {
        [panel beginSheetModalForWindow:webView_.window completionHandler:^(NSModalResponse result) {
            completion(result == NSModalResponseOK ? panel.URLs : nil);
        }];
    } else {
        NSModalResponse result = [panel runModal];
        completion(result == NSModalResponseOK ? panel.URLs : nil);
    }
}

// ------------------------------------------------------------------------------------------------
// KVO (progress, title, URL, loading, back/forward state)
// ------------------------------------------------------------------------------------------------

void WKWebViewEngine::handleObservedValue(NSString* keyPath)
{
    if ([keyPath isEqualToString:@"estimatedProgress"]) {
        if (callbacks_.onProgress)
            callbacks_.onProgress(webView_.estimatedProgress);
    } else if ([keyPath isEqualToString:@"title"]) {
        if (callbacks_.onTitleChanged)
            callbacks_.onTitleChanged(title());
    } else if ([keyPath isEqualToString:@"URL"]) {
        if (callbacks_.onUrlChanged)
            callbacks_.onUrlChanged(url());
    } else if ([keyPath isEqualToString:@"loading"]) {
        if (callbacks_.onLoadingChanged)
            callbacks_.onLoadingChanged(webView_.loading == YES);
    } else if ([keyPath isEqualToString:@"canGoBack"] || [keyPath isEqualToString:@"canGoForward"]) {
        if (callbacks_.onNavigationStateChanged)
            callbacks_.onNavigationStateChanged(canGoBack(), canGoForward());
    }
}

// ------------------------------------------------------------------------------------------------
// Favicons: read the page's <link rel="icon"> through script, download it, store it as PNG
// ------------------------------------------------------------------------------------------------

std::string WKWebViewEngine::faviconCacheDir() const
{
    std::string base = options_.dataDirectory;
    if (base.empty()) {
        const char* tmp = std::getenv("TMPDIR");
        base = (tmp && *tmp) ? std::string(tmp) : std::string("/tmp");
    }
    std::string dir = browser::util::pathJoin(base, "favicon-cache");
    browser::util::ensureDir(dir);
    return dir;
}

void WKWebViewEngine::requestFavicon()
{
    std::string pageUrl = url();
    if (pageUrl.empty() || !callbacks_.onFaviconChanged)
        return;
    if (!browser::isHttpsUrl(pageUrl) && !browser::isHttpUrl(pageUrl))
        return;
    std::string targetPath = browser::util::pathJoin(faviconCacheDir(), browser::util::fnv1aHex(browser::originFromUrl(pageUrl)) + ".png");

    if (std::string(browser::util::getEnv("WB_NO_FAVICON")) == "1")
        return;

    static const char* kIconScript =
        "(function(){"
        "var links=document.querySelectorAll('link[rel~=\"icon\"],link[rel=\"apple-touch-icon\"],link[rel=\"apple-touch-icon-precomposed\"],link[rel=\"mask-icon\"]');"
        "var best='';var bestSize=0;"
        "for(var i=0;i<links.length;i++){var l=links[i];if(!l.href)continue;"
        "var sizes=(l.getAttribute('sizes')||'').split(/\\s+/);var px=0;for(var j=0;j<sizes.length;j++){var m=/^(\\d+)x\\d+$/.exec(sizes[j]);if(m)px=Math.max(px,parseInt(m[1],10));}"
        "if(!best||px>bestSize){best=l.href;bestSize=px;}}"
        "if(!best){var d=document.createElement('a');d.href='/favicon.ico';best=d.href;}"
        "return best;})()";

    std::shared_ptr<bool> alive = alive_;
    WKWebViewEngine* engine = this;
    evaluateJavaScript(kIconScript, [alive, engine, targetPath](const std::string& value, const std::string&) {
        if (!*alive)
            return;
        NSString* iconString = stdToNSString(value);
        NSURL* iconUrl = iconString.length ? [NSURL URLWithString:iconString] : nil;
        if (!iconUrl || !iconUrl.scheme.length)
            return;
        NSURLSessionDataTask* task = [[NSURLSession sharedSession] dataTaskWithURL:iconUrl completionHandler:^(NSData* data, NSURLResponse* response, NSError* error) {
            (void)response;
            if (error || !data || data.length == 0)
                return;
            NSData* png = pngDataFromImageData(data);
            if (!png)
                return;
            dispatch_async(dispatch_get_main_queue(), ^{
                if (*alive)
                    engine->finishFavicon(png, targetPath);
            });
        }];
        [task resume];
    });
}

void WKWebViewEngine::finishFavicon(NSData* data, const std::string& path)
{
    if (!data || data.length == 0)
        return;
    if ([data writeToFile:stdToNSString(path) atomically:YES]) {
        if (callbacks_.onFaviconChanged)
            callbacks_.onFaviconChanged(path);
    }
}

// ------------------------------------------------------------------------------------------------
// Manifest V2/V3 extensions through WKWebExtension (macOS 15.4+)
// ------------------------------------------------------------------------------------------------

bool WKWebViewEngine::nativeExtensionsWanted() const
{
    std::string forced = browser::util::getEnv("WB_WKWEBEXTENSION");
    if (forced == "1")
        return true;
    if (forced == "0")
        return false;
    // When the host installs the cross-platform JavaScript shim (onScriptMessage), content scripts
    // and background pages are already driven by the shared core; do not load them twice.
    return !callbacks_.onScriptMessage;
}

void WKWebViewEngine::maybeLoadNativeExtensions()
{
#ifdef WB_HAS_WEBEXTENSION
    if (@available(macOS 15.4, *)) {
        if (extensionLoadStarted_)
            return;
        extensionLoadStarted_ = true;
        if (!extensionController_ || !extensionContexts_ || options_.dataDirectory.empty() || !nativeExtensionsWanted())
            return;

        std::string extensionsDir = browser::util::pathJoin(options_.dataDirectory, "extensions");
        NSFileManager* fm = [NSFileManager defaultManager];
        NSString* dirPath = stdToNSString(extensionsDir);
        BOOL isDir = NO;
        if (![fm fileExistsAtPath:dirPath isDirectory:&isDir] || !isDir)
            return;

        // Enabled flags written by the shared ExtensionStore (extensions-state.json).
        std::map<std::string, bool> enabledStates;
        std::string stateText;
        if (browser::util::readFile(browser::util::pathJoin(options_.dataDirectory, "extensions-state.json"), stateText)) {
            browser::Json root = browser::Json::parse(stateText);
            const browser::Json& states = root.at("extensions");
            if (states.isObject()) {
                for (const auto& member : states.members())
                    enabledStates[member.first] = member.second.getBool("enabled", true);
            }
        }

        NSArray<NSString*>* entries = [fm contentsOfDirectoryAtPath:dirPath error:nil];
        entries = [entries sortedArrayUsingSelector:@selector(compare:)];
        std::shared_ptr<bool> alive = alive_;
        WKWebViewEngine* engine = this;
        for (NSString* entry in entries) {
            std::string dirName = nsStringToStd(entry);
            if (dirName.empty() || [entry hasPrefix:@"."])
                continue;
            std::string extensionPath = browser::util::pathJoin(extensionsDir, dirName);
            std::string manifestPath = browser::util::pathJoin(extensionPath, "manifest.json");
            if (!browser::util::fileExists(manifestPath))
                continue;
            // Same id rule as the shared core: "wb" + fnv1aHex(lowercase directory name)[0..13].
            std::string extensionId = "wb" + browser::util::fnv1aHex(browser::util::toLower(dirName)).substr(0, 14);
            auto stateIt = enabledStates.find(extensionId);
            if (stateIt != enabledStates.end() && !stateIt->second)
                continue;
            NSURL* resourceBase = [NSURL fileURLWithPath:stdToNSString(extensionPath) isDirectory:YES];
            [WKWebExtension extensionWithResourceBaseURL:resourceBase completionHandler:^(WKWebExtension* extension, NSError* error) {
                if (!extension || error) {
                    if (error)
                        NSLog(@"[WebKit Browser] extension %@ could not be parsed: %@", stdToNSString(extensionId), error.localizedDescription);
                    return;
                }
                if (!*alive)
                    return;
                WKWebExtensionContext* context = [WKWebExtensionContext contextForExtension:extension];
                context.uniqueIdentifier = stdToNSString(extensionId);
                // The browser has no interactive permission prompt at the engine level: requested
                // permissions and host patterns are granted so Manifest V2 extensions behave like
                // their Safari counterparts.
                for (NSString* permission in extension.requestedPermissions)
                    [context setPermissionStatus:WKWebExtensionContextPermissionStatusGrantedImplicitly forPermission:permission];
                for (WKWebExtensionMatchPattern* pattern in extension.requestedPermissionMatchPatterns)
                    [context setPermissionStatus:WKWebExtensionContextPermissionStatusGrantedImplicitly forMatchPattern:pattern];
                NSError* loadError = nil;
                if ([engine->extensionController_ loadExtensionContext:context error:&loadError])
                    [engine->extensionContexts_ addObject:context];
                else
                    NSLog(@"[WebKit Browser] extension %@ failed to load: %@", stdToNSString(extensionId), loadError.localizedDescription);
            }];
        }
    }
#endif
}

// ------------------------------------------------------------------------------------------------
// Objective-C helper implementations
// ------------------------------------------------------------------------------------------------

@implementation WBUserContentHandler
- (instancetype)initWithEngine:(WKWebViewEngine*)engine
{
    self = [super init];
    if (self)
        _engine = engine;
    return self;
}
- (void)userContentController:(WKUserContentController*)userContentController didReceiveScriptMessage:(WKScriptMessage*)message
{
    (void)userContentController;
    if (_engine)
        _engine->handleScriptMessage(message);
}
@end

@implementation WBSchemeHandler
- (instancetype)initWithEngine:(WKWebViewEngine*)engine
{
    self = [super init];
    if (self)
        _engine = engine;
    return self;
}
- (void)webView:(WKWebView*)webView startURLSchemeTask:(id<WKURLSchemeTask>)urlSchemeTask
{
    (void)webView;
    if (_engine)
        _engine->handleSchemeStart(urlSchemeTask);
    else
        [urlSchemeTask didFailWithError:[NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorCancelled userInfo:nil]];
}
- (void)webView:(WKWebView*)webView stopURLSchemeTask:(id<WKURLSchemeTask>)urlSchemeTask
{
    (void)webView;
    if (_engine)
        _engine->handleSchemeStop(urlSchemeTask);
}
@end

@implementation WBNavigationDelegate

- (instancetype)initWithEngine:(WKWebViewEngine*)engine
{
    self = [super init];
    if (self)
        _engine = engine;
    return self;
}

// ---- WKNavigationDelegate ---------------------------------------------------------------------

- (void)webView:(WKWebView*)webView decidePolicyForNavigationAction:(WKNavigationAction*)navigationAction decisionHandler:(void (^)(WKNavigationActionPolicy))decisionHandler
{
    (void)webView;
    if (!_engine) {
        decisionHandler(WKNavigationActionPolicyCancel);
        return;
    }
    decisionHandler(_engine->handleNavigationAction(navigationAction));
}

// macOS 11+/iOS 14+: apply the current JavaScript setting to every navigation so that toggling
// the setting takes effect in already-open tabs after the host reloads them.
- (void)webView:(WKWebView*)webView decidePolicyForNavigationAction:(WKNavigationAction*)navigationAction preferences:(WKWebpagePreferences*)preferences decisionHandler:(void (^)(WKNavigationActionPolicy, WKWebpagePreferences*))decisionHandler
{
    (void)webView;
    if (!_engine) {
        decisionHandler(WKNavigationActionPolicyCancel, preferences);
        return;
    }
    if (@available(macOS 11.0, iOS 14.0, *))
        preferences.allowsContentJavaScript = _engine->javaScriptEnabled() ? YES : NO;
    decisionHandler(_engine->handleNavigationAction(navigationAction), preferences);
}

- (void)webView:(WKWebView*)webView decidePolicyForNavigationResponse:(WKNavigationResponse*)navigationResponse decisionHandler:(void (^)(WKNavigationResponsePolicy))decisionHandler
{
    (void)webView;
    if (!_engine) {
        decisionHandler(WKNavigationResponsePolicyAllow);
        return;
    }
    decisionHandler(_engine->handleNavigationResponse(navigationResponse));
}

- (void)webView:(WKWebView*)webView didStartProvisionalNavigation:(WKNavigation*)navigation
{
    (void)webView;
    (void)navigation;
    if (_engine)
        _engine->handleStartProvisional();
}

- (void)webView:(WKWebView*)webView didReceiveServerRedirectForProvisionalNavigation:(WKNavigation*)navigation
{
    (void)webView;
    (void)navigation;
    if (_engine)
        _engine->handleServerRedirect();
}

- (void)webView:(WKWebView*)webView didCommitNavigation:(WKNavigation*)navigation
{
    (void)webView;
    (void)navigation;
    if (_engine)
        _engine->handleCommit();
}

- (void)webView:(WKWebView*)webView didFinishNavigation:(WKNavigation*)navigation
{
    (void)webView;
    (void)navigation;
    if (_engine)
        _engine->handleFinish();
}

- (void)webView:(WKWebView*)webView didFailProvisionalNavigation:(WKNavigation*)navigation withError:(NSError*)error
{
    (void)webView;
    (void)navigation;
    if (!_engine)
        return;
    // A cancelled provisional navigation is the normal result of a new navigation or stop; report
    // it as a failed load only when the engine asked the page to stop? The host treats a finished
    // load with an error as "page failed", so cancelled navigations are reported as finished-ok
    // silent events being avoided: the host's stopLoading() path already resets its state.
    if (error && error.code == NSURLErrorCancelled)
        return;
    _engine->handleFailure(error);
}

- (void)webView:(WKWebView*)webView didFailNavigation:(WKNavigation*)navigation withError:(NSError*)error
{
    (void)webView;
    (void)navigation;
    if (!_engine)
        return;
    if (error && error.code == NSURLErrorCancelled)
        return;
    _engine->handleFailure(error);
}

- (void)webView:(WKWebView*)webView navigationAction:(WKNavigationAction*)navigationAction didBecomeDownload:(WKDownload*)download
{
    (void)webView;
    (void)navigationAction;
    if (_engine)
        _engine->handleDidBecomeDownload(download);
}

- (void)webView:(WKWebView*)webView navigationResponse:(WKNavigationResponse*)navigationResponse didBecomeDownload:(WKDownload*)download
{
    (void)webView;
    (void)navigationResponse;
    if (_engine)
        _engine->handleDidBecomeDownload(download);
}

- (void)webViewWebContentProcessDidTerminate:(WKWebView*)webView
{
    (void)webView;
    if (_engine)
        _engine->handleProcessTerminated();
}

// ---- WKUIDelegate -----------------------------------------------------------------------------

- (void)webView:(WKWebView*)webView runJavaScriptAlertPanelWithMessage:(NSString*)message initiatedByFrame:(WKFrameInfo*)frame completionHandler:(void (^)(void))completionHandler
{
    (void)webView;
    (void)frame;
    if (!_engine) {
        completionHandler();
        return;
    }
    _engine->runAlert(message, completionHandler);
}

- (void)webView:(WKWebView*)webView runJavaScriptConfirmPanelWithMessage:(NSString*)message initiatedByFrame:(WKFrameInfo*)frame completionHandler:(void (^)(BOOL))completionHandler
{
    (void)webView;
    (void)frame;
    if (!_engine) {
        completionHandler(NO);
        return;
    }
    _engine->runConfirm(message, completionHandler);
}

- (void)webView:(WKWebView*)webView runJavaScriptTextInputPanelWithPrompt:(NSString*)prompt defaultText:(NSString*)defaultText initiatedByFrame:(WKFrameInfo*)frame completionHandler:(void (^)(NSString*))completionHandler
{
    (void)webView;
    (void)frame;
    if (!_engine) {
        completionHandler(nil);
        return;
    }
    _engine->runPrompt(prompt, defaultText, completionHandler);
}

- (WKWebView*)webView:(WKWebView*)webView createWebViewWithConfiguration:(WKWebViewConfiguration*)configuration forNavigationAction:(WKNavigationAction*)navigationAction windowFeatures:(WKWindowFeatures*)windowFeatures
{
    (void)webView;
    (void)configuration;
    (void)windowFeatures;
    // New windows become tabs in this browser (or are blocked); nothing is created in this engine.
    if (_engine)
        (void)_engine->handleNavigationAction(navigationAction);
    return nil;
}

- (void)webView:(WKWebView*)webView runOpenPanelWithParameters:(WKOpenPanelParameters*)parameters initiatedByFrame:(WKFrameInfo*)frame completionHandler:(void (^)(NSArray<NSURL*>*))completionHandler
{
    (void)webView;
    (void)frame;
    if (!_engine) {
        completionHandler(nil);
        return;
    }
    _engine->runOpenPanel(parameters, completionHandler);
}

#if defined(__MAC_OS_X_VERSION_MAX_ALLOWED) && __MAC_OS_X_VERSION_MAX_ALLOWED >= 120000
- (void)webView:(WKWebView*)webView requestMediaCapturePermissionForOrigin:(WKSecurityOrigin*)origin initiatedByFrame:(WKFrameInfo*)frame type:(WKMediaCaptureType)type decisionHandler:(void (^)(WKPermissionDecision))decisionHandler
{
    (void)webView;
    (void)origin;
    (void)frame;
    (void)type;
    // Pages never get camera or microphone access without a UI prompt.
    decisionHandler(WKPermissionDecisionDeny);
}
#endif

// ---- WKDownloadDelegate -----------------------------------------------------------------------

- (void)download:(WKDownload*)download decideDestinationUsingResponse:(NSURLResponse*)response suggestedFilename:(NSString*)suggestedFilename completionHandler:(void (^)(NSURL*))completionHandler
{
    if (!_engine) {
        completionHandler(nil);
        return;
    }
    _engine->handleDownloadDestination(download, response, suggestedFilename, completionHandler);
}

- (void)downloadDidFinish:(WKDownload*)download
{
    if (_engine)
        _engine->handleDownloadFinished(download, true, std::string());
}

- (void)download:(WKDownload*)download didFailWithError:(NSError*)error resumeData:(NSData*)resumeData
{
    (void)resumeData;
    if (!_engine)
        return;
    std::string message = error && error.localizedDescription ? nsStringToStd(error.localizedDescription) : "Download failed";
    _engine->handleDownloadFinished(download, false, message);
}

@end

@implementation WBKVOObserver
- (instancetype)initWithEngine:(WKWebViewEngine*)engine
{
    self = [super init];
    if (self)
        _engine = engine;
    return self;
}
- (void)observeValueForKeyPath:(NSString*)keyPath ofObject:(id)object change:(NSDictionary<NSKeyValueChangeKey, id>*)change context:(void*)context
{
    (void)object;
    (void)change;
    (void)context;
    if (_engine)
        _engine->handleObservedValue(keyPath);
}
@end

@implementation WBDownloadObserver
- (instancetype)initWithEngine:(WKWebViewEngine*)engine download:(WKDownload*)download
{
    self = [super init];
    if (self) {
        _engine = engine;
        _download = download;
    }
    return self;
}
- (void)observeValueForKeyPath:(NSString*)keyPath ofObject:(id)object change:(NSDictionary<NSKeyValueChangeKey, id>*)change context:(void*)context
{
    (void)keyPath;
    (void)object;
    (void)change;
    (void)context;
    if (_engine && _download)
        _engine->handleDownloadProgress(_download);
}
@end

// ------------------------------------------------------------------------------------------------

namespace browser {

std::unique_ptr<BrowserEngine> createBrowserEngine(const EngineOptions& options)
{
    return std::make_unique<WKWebViewEngine>(options);
}

} // namespace browser

#endif // __APPLE__
