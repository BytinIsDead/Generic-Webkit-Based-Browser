// Windows engine: WebKit Windows port (WinCairo) through the public WebKit C API.
//
// The engine embeds a WKView (WKViewCreate) into the HWND handed over by the host, drives the
// WKPageRef with the public Naviagtion / UI / State / Download clients and implements
// browser::BrowserEngine on top of them:
//   * WKPageConfiguration: WKContext, WKPreferences, WKWebsiteDataStore (non-persistent for private
//     browsing), WKUserContentController with the "safariExt" script message handler.
//   * Manifest V2 extensions use the same JavaScript shim as the GTK engine: pages signal through
//     window.webkit.messageHandlers.safariExt.postMessage(<JSON string>) (WKScriptMessageHandler)
//     and window.prompt("__safariExt__" + <JSON>) (WKPageRunJavaScriptPrompt UI client callback).
//     Content scripts are injected by the host via evaluateJavaScript.
//   * safari-start:// and safari-ext:// URLs are resolved through callbacks_.onSchemeRequest. The
//     WinCairo C API has no WKURLSchemeHandler: real files inside <dataDirectory>/extensions are
//     loaded with WKPageLoadFile (file URL) and generated pages (start page, extension background
//     pages, popups) with WKPageLoadHTMLString using the custom URL as base URL. Requests made by
//     a page for other custom-scheme sub-resources therefore cannot be served on this port.
//   * Content blocker: when WebKit is built with ENABLE_CONTENT_EXTENSIONS (see ci/platforms/windows.sh)
//     the engine compiles WebKit content blocker JSON with WKUserContentExtensionStoreCompile and
//     installs the resulting filter on the WKUserContentController. The first navigation is held
//     until the compile finishes. When the port has no content extension support the compile
//     fails and the engine keeps working with the host's CSS fallback.
//   * Cookies: all persistent engines share one WKWebsiteDataStore per profile directory whose
//     cookie storage is <profile>/webkit-data/cookies.sqlite; the host writes imported Firefox
//     cookies into that SQLite database (see MainWindow::importCookiesFromFirefox).
//   * Key events: the WKView child HWND is subclassed (SetWindowSubclass) to turn WM_KEYDOWN into
//     portable shortcut specs (browser::portableEventSpec(..., isMac = false)) plus UTF-8 text
//     (ToUnicode) and to call callbacks_.onKeyEvent. Handled keys are swallowed together with the
//     WM_CHAR the message loop generates for them.
//   * Favicons are read from the page (<link rel="icon">) and downloaded with URLDownloadToFileW on
//     a worker thread into <dataDirectory>/favicon-cache/<hash>.<ext>; completion is posted back to
//     the view window so callbacks_.onFaviconChanged runs on the UI thread.
//
// Build notes: this file targets the WebKit WinCairo headers installed as <WebKit/*.h> and links
// against WebKit2.lib (import library of WebKit2.dll); it also uses comctl32.lib (SetWindowSubclass),
// urlmon.lib (URLDownloadToFileW) and comdlg32.lib (GetOpenFileNameW), requested with #pragma comment.
// The public WinCairo C API cannot be compiled in the Linux development sandbox; every function used
// here is taken from the WebKit "UIProcess/API/C" and "Shared/API/c" headers and mirrors the usage in
// Tools/MiniBrowser/win/WebKitBrowserWindow.cpp.

#ifdef _WIN32

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <urlmon.h>

#include <WebKit/WKBase.h>
#include <WebKit/WKType.h>
#include <WebKit/WKString.h>
#include <WebKit/WKURL.h>
#include <WebKit/WKURLRequest.h>
#include <WebKit/WKURLResponse.h>
#include <WebKit/WKArray.h>
#include <WebKit/WKNumber.h>
#include <WebKit/WKErrorRef.h>
#include <WebKit/WKEvent.h>
#include <WebKit/WKNativeEvent.h>
#include <WebKit/WKContext.h>
#include <WebKit/WKContextConfigurationRef.h>
#include <WebKit/WKPage.h>
#include <WebKit/WKPageConfigurationRef.h>
#include <WebKit/WKPageLoadTypes.h>
#include <WebKit/WKPageNavigationClient.h>
#include <WebKit/WKPageUIClient.h>
#include <WebKit/WKPageStateClient.h>
#include <WebKit/WKPreferencesRef.h>
#include <WebKit/WKWebsiteDataStoreRef.h>
#include <WebKit/WKWebsiteDataStoreConfigurationRef.h>
#include <WebKit/WKUserContentControllerRef.h>
#include <WebKit/WKUserContentExtensionStoreRef.h>
#include <WebKit/WKUserScriptRef.h>
#include <WebKit/WKUserScriptInjectionTime.h>
#include <WebKit/WKScriptMessageRef.h>
#include <WebKit/WKDownloadClient.h>
#include <WebKit/WKDownloadRef.h>
#include <WebKit/WKView.h>
#include <WebKit/WKHitTestResultRef.h>
#include <WebKit/WKOpenPanelParametersRef.h>
#include <WebKit/WKOpenPanelResultListener.h>
#include <WebKit/WKFrameInfoRef.h>
#include <WebKit/WKNavigationActionRef.h>
#include <WebKit/WKNavigationResponseRef.h>
#include <WebKit/WKFramePolicyListener.h>

#include "browser/engine.hpp"
#include "browser/json.hpp"
#include "browser/shortcuts.hpp"
#include "browser/url.hpp"
#include "browser/util.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "urlmon.lib")
#pragma comment(lib, "comdlg32.lib")

namespace {

// ------------------------------------------------------------------------------------------------
// Small Win32 / WebKit C API helpers
// ------------------------------------------------------------------------------------------------

template <typename T> class WkPtr {
public:
    WkPtr() = default;
    explicit WkPtr(T ptr)
        : ptr_(ptr)
    {
    }
    ~WkPtr() { reset(); }
    WkPtr(const WkPtr&) = delete;
    WkPtr& operator=(const WkPtr&) = delete;
    T get() const { return ptr_; }
    explicit operator bool() const { return ptr_ != nullptr; }
    T release()
    {
        T value = ptr_;
        ptr_ = nullptr;
        return value;
    }
    void reset(T ptr = nullptr)
    {
        if (ptr_ == ptr)
            return;
        if (ptr_)
            WKRelease(ptr_);
        ptr_ = ptr;
    }
    void adopt(T ptr) { reset(ptr); }

private:
    T ptr_ = nullptr;
};

// One persistent website data store per profile directory, kept for the process lifetime. All
// engines of a window share it so every web process uses the same network process and the same
// cookie database (<profile>/webkit-data/cookies.sqlite).
WKWebsiteDataStoreRef sharedPersistentDataStore(const std::string& profileDir)
{
    static std::mutex mutex;
    static std::map<std::string, WKWebsiteDataStoreRef> stores;
    std::lock_guard<std::mutex> lock(mutex);
    auto existing = stores.find(profileDir);
    if (existing != stores.end())
        return existing->second;

    std::string base = browser::util::pathJoin(profileDir, "webkit-data");
    browser::util::ensureDir(base);
    WkPtr<WKWebsiteDataStoreConfigurationRef> configuration(WKWebsiteDataStoreConfigurationCreate());
    if (!configuration)
        return nullptr;
    auto setDir = [&](const char* name, void (*setter)(WKWebsiteDataStoreConfigurationRef, WKStringRef)) {
        std::string dir = browser::util::pathJoin(base, name);
        browser::util::ensureDir(dir);
        WkPtr<WKStringRef> value(WKStringCreateWithUTF8CString(dir.c_str()));
        if (value)
            setter(configuration.get(), value.get());
    };
    setDir("cache", WKWebsiteDataStoreConfigurationSetNetworkCacheDirectory);
    setDir("localstorage", WKWebsiteDataStoreConfigurationSetLocalStorageDirectory);
    setDir("indexeddb", WKWebsiteDataStoreConfigurationSetIndexedDBDatabaseDirectory);
    setDir("websql", WKWebsiteDataStoreConfigurationSetWebSQLDatabaseDirectory);
    setDir("cachestorage", WKWebsiteDataStoreConfigurationSetCacheStorageDirectory);
    setDir("resourceloadstatistics", WKWebsiteDataStoreConfigurationSetResourceLoadStatisticsDirectory);
    setDir("serviceworkers", WKWebsiteDataStoreConfigurationSetServiceWorkerRegistrationDirectory);
    std::string cookieFile = browser::util::pathJoin(base, "cookies.sqlite");
    {
        WkPtr<WKStringRef> value(WKStringCreateWithUTF8CString(cookieFile.c_str()));
        if (value)
            WKWebsiteDataStoreConfigurationSetCookieStorageFile(configuration.get(), value.get());
    }
    WKWebsiteDataStoreRef store = WKWebsiteDataStoreCreateWithConfiguration(configuration.get());
    if (!store)
        return nullptr;
    stores[profileDir] = store; // intentionally never released: shared for the process lifetime
    return store;
}

std::string wkToStd(WKStringRef string)
{
    if (!string)
        return std::string();
    size_t size = WKStringGetMaximumUTF8CStringSize(string);
    if (size == 0)
        return std::string();
    std::string out(size, '\0');
    size_t written = WKStringGetUTF8CString(string, &out[0], size);
    if (written > 0)
        out.resize(written - 1);
    else
        out.clear();
    return out;
}

std::string wkToStd(WKURLRef url)
{
    if (!url)
        return std::string();
    WkPtr<WKStringRef> text(WKURLCopyString(url));
    return wkToStd(text.get());
}

std::string wkToStd(WKURLRequestRef request)
{
    if (!request)
        return std::string();
    WkPtr<WKURLRef> url(WKURLRequestCopyURL(request));
    return wkToStd(url.get());
}

std::string wkErrorText(WKErrorRef error, const char* fallback)
{
    if (!error)
        return fallback;
    WkPtr<WKStringRef> description(WKErrorCopyLocalizedDescription(error));
    std::string text = wkToStd(description.get());
    return text.empty() ? fallback : text;
}

std::wstring utf8ToWide(const std::string& text)
{
    if (text.empty())
        return std::wstring();
    int length = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
    if (length <= 0)
        return std::wstring();
    std::wstring wide(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), &wide[0], length);
    return wide;
}

std::string wideToUtf8(const wchar_t* text, size_t length)
{
    if (!text || length == 0)
        return std::string();
    int size = WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length), nullptr, 0, nullptr, nullptr);
    if (size <= 0)
        return std::string();
    std::string out(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length), &out[0], size, nullptr, nullptr);
    return out;
}

std::wstring pathToWide(const std::string& path)
{
    return utf8ToWide(path);
}

UINT g_faviconDoneMessage = 0;
UINT g_faviconFailedMessage = 0;

struct ViewHostWindow {
    static const wchar_t* className()
    {
        return L"WebKitBrowserHiddenHost";
    }
    static ATOM registerClass()
    {
        static ATOM atom = 0;
        if (!atom) {
            WNDCLASSEXW wc = {};
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = DefWindowProcW;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = className();
            atom = RegisterClassExW(&wc);
        }
        return atom;
    }
};

// ------------------------------------------------------------------------------------------------
// Virtual key -> portable key token (see browser::normalizeKeyToken)
// ------------------------------------------------------------------------------------------------

std::string keyTokenFromVirtualKey(WPARAM vk)
{
    if (vk >= 'A' && vk <= 'Z')
        return std::string(1, static_cast<char>(vk));
    if (vk >= '0' && vk <= '9')
        return std::string(1, static_cast<char>(vk));
    if (vk >= VK_F1 && vk <= VK_F12) {
        char buffer[8];
        std::snprintf(buffer, sizeof(buffer), "F%d", static_cast<int>(vk - VK_F1 + 1));
        return buffer;
    }
    switch (vk) {
    case VK_RETURN: return "Enter";
    case VK_TAB: return "Tab";
    case VK_ESCAPE: return "Escape";
    case VK_BACK: return "Backspace";
    case VK_DELETE: return "Delete";
    case VK_LEFT: return "Left";
    case VK_RIGHT: return "Right";
    case VK_UP: return "Up";
    case VK_DOWN: return "Down";
    case VK_HOME: return "Home";
    case VK_END: return "End";
    case VK_PRIOR: return "PageUp";
    case VK_NEXT: return "PageDown";
    case VK_SPACE: return "Space";
    case VK_OEM_PLUS: return "=";
    case VK_OEM_COMMA: return ",";
    case VK_OEM_MINUS: return "Minus";
    case VK_OEM_PERIOD: return ".";
    case VK_OEM_1: return ";";
    case VK_OEM_2: return "/";
    case VK_OEM_3: return "`";
    case VK_OEM_4: return "[";
    case VK_OEM_5: return "\\";
    case VK_OEM_6: return "]";
    case VK_OEM_7: return "'";
    case VK_ADD: return "Plus";
    case VK_SUBTRACT: return "Minus";
    default: break;
    }
    return std::string();
}

} // namespace

// ------------------------------------------------------------------------------------------------
// The engine
// ------------------------------------------------------------------------------------------------

class WinCairoEngine : public browser::BrowserEngine {
public:
    explicit WinCairoEngine(const browser::EngineOptions& options);
    ~WinCairoEngine() override;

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
    bool supportsNativeResponsiveness() const override { return true; }
    bool isResponsive() const override { return responsive_; }

    void setZoom(double factor) override;
    double zoom() const override;

    void evaluateJavaScript(const std::string& script, std::function<void(const std::string&, const std::string&)> callback) override;
    void setDocumentStartScript(const std::string& js) override;
    bool installContentBlocker(const std::string& rulesJson) override;
    void applySharedFilterResult(WKUserContentFilterRef filter, bool ok, uint64_t generation);
    std::string engineName() const override { return "WebKit WinCairo"; }

    // ---- called by the C client callbacks (see the static wrappers below) ---------------------

    WKPageRef page() const { return page_; }

    void handleNewWindowRequested(const std::string& target, bool userGesture)
    {
        if (target.empty() || target == "about:blank")
            return;
        if (options_.blockPopups && !userGesture) {
            if (callbacks_.onPopupBlocked)
                callbacks_.onPopupBlocked(target);
        } else if (callbacks_.onNewTabRequested) {
            callbacks_.onNewTabRequested(target, userGesture, true);
        }
    }

    void handleScriptMessage(WKScriptMessageRef message)
    {
        if (!message || !callbacks_.onScriptMessage)
            return;
        WKTypeRef body = WKScriptMessageGetBody(message);
        if (!body || WKGetTypeID(body) != WKStringGetTypeID())
            return;
        std::string jsonMessage = wkToStd(static_cast<WKStringRef>(body));
        if (jsonMessage.empty())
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

    void setDownloadClient(WKDownloadRef download)
    {
        if (!download)
            return;
        void* key = const_cast<void*>(static_cast<const void*>(download));
        if (downloads_.find(key) == downloads_.end()) {
            DownloadState state;
            state.download = download;
            WkPtr<WKURLRequestRef> request(WKDownloadCopyRequest(download));
            state.url = wkToStd(request.get());
            downloads_[key] = state;
        }
        WKDownloadClientV0 client = {};
        client.base.version = 0;
        client.base.clientInfo = this;
        client.decideDestinationWithResponse = &WinCairoEngine::downloadDecideDestination;
        client.didWriteData = &WinCairoEngine::downloadDidWriteData;
        client.didFinish = &WinCairoEngine::downloadDidFinish;
        client.didFailWithError = &WinCairoEngine::downloadDidFailWithError;
        WKDownloadSetClient(download, &client.base);
    }

    // Shared by the UI client callbacks.
    browser::EngineCallbacks& callbacks() { return callbacks_; }
    const browser::EngineOptions& options() const { return options_; }

private:
    struct DownloadState {
        WKDownloadRef download = nullptr;
        std::string url;
        std::string path;
        long long total = -1;
    };
    struct JsCallbackContext {
        std::function<void(const std::string&, const std::string&)> callback;
        std::shared_ptr<std::atomic<bool>> alive;
    };
    void createView();
    void destroyView();
    void loadServedUrl(const std::string& url, const std::string& scheme);
    bool tryLoadExtensionFile(const std::string& url, const std::string& scheme);
    void requestFavicon();
    std::string faviconCacheDir() const;
    void flushPendingLoad();
    static void contentFilterCompiled(WKUserContentFilterRef filter, WKUserContentExtensionStoreResult result, void* context);
    LRESULT handleSubclassMessage(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, LRESULT& result);

    // ---- static client callbacks --------------------------------------------------------------

    static WinCairoEngine* engineFrom(const void* clientInfo)
    {
        return static_cast<WinCairoEngine*>(const_cast<void*>(clientInfo));
    }

    // Navigation client.
    static void navDecidePolicyForNavigationAction(WKPageRef, WKNavigationActionRef, WKFramePolicyListenerRef, WKTypeRef, const void*);
    static void navDecidePolicyForNavigationResponse(WKPageRef, WKNavigationResponseRef, WKFramePolicyListenerRef, WKTypeRef, const void*);
    static void navDidStartProvisionalNavigation(WKPageRef, WKNavigationRef, WKTypeRef, const void*);
    static void navDidReceiveServerRedirectForProvisionalNavigation(WKPageRef, WKNavigationRef, WKTypeRef, const void*);
    static void navDidFailProvisionalNavigation(WKPageRef, WKNavigationRef, WKErrorRef, WKTypeRef, const void*);
    static void navDidCommitNavigation(WKPageRef, WKNavigationRef, WKTypeRef, const void*);
    static void navDidFinishNavigation(WKPageRef, WKNavigationRef, WKTypeRef, const void*);
    static void navDidFailNavigation(WKPageRef, WKNavigationRef, WKErrorRef, WKTypeRef, const void*);
    static void navDidSameDocumentNavigation(WKPageRef, WKNavigationRef, WKSameDocumentNavigationType, WKTypeRef, const void*);
    static void navWebProcessDidTerminate(WKPageRef, WKProcessTerminationReason, const void*);
    static void navNavigationActionDidBecomeDownload(WKPageRef, WKNavigationActionRef, WKDownloadRef, const void*);
    static void navNavigationResponseDidBecomeDownload(WKPageRef, WKNavigationResponseRef, WKDownloadRef, const void*);
    static void navContextMenuDidCreateDownload(WKPageRef, WKDownloadRef, const void*);

    // UI client.
    static WKPageRef uiCreateNewPage(WKPageRef, WKPageConfigurationRef, WKNavigationActionRef, WKWindowFeaturesRef, const void*);
    static void uiRunJavaScriptAlert(WKPageRef, WKStringRef, WKFrameRef, WKSecurityOriginRef, WKPageRunJavaScriptAlertResultListenerRef, const void*);
    static void uiRunJavaScriptConfirm(WKPageRef, WKStringRef, WKFrameRef, WKSecurityOriginRef, WKPageRunJavaScriptConfirmResultListenerRef, const void*);
    static void uiRunJavaScriptPrompt(WKPageRef, WKStringRef, WKStringRef, WKFrameRef, WKSecurityOriginRef, WKPageRunJavaScriptPromptResultListenerRef, const void*);
    static void uiRunOpenPanel(WKPageRef, WKFrameRef, WKOpenPanelParametersRef, WKOpenPanelResultListenerRef, const void*);
    static void uiMouseDidMoveOverElement(WKPageRef, WKHitTestResultRef, WKEventModifiers, WKTypeRef, const void*);

    // State client.
    static void stateDidChangeTitle(const void*);
    static void stateDidChangeIsLoading(const void*);
    static void stateDidChangeEstimatedProgress(const void*);
    static void stateDidChangeActiveURL(const void*);
    static void stateWillChangeResponsive(const void*);
    static void stateDidChangeResponsive(const void*);

    // Script message handler.
    static void scriptMessageReceived(WKScriptMessageRef, WKCompletionListenerRef, const void*);

    // Download client.
    static WKStringRef downloadDecideDestination(WKDownloadRef, WKURLResponseRef, WKStringRef, const void*);
    static void downloadDidWriteData(WKDownloadRef, long long, long long, long long, const void*);
    static void downloadDidFinish(WKDownloadRef, const void*);
    static void downloadDidFailWithError(WKDownloadRef, WKErrorRef, WKDataRef, const void*);

    // Evaluate JavaScript callback.
    static void javaScriptFinished(WKTypeRef result, WKErrorRef error, void* context);

    // Window subclass.
    static LRESULT CALLBACK viewSubclassProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR subclassId, DWORD_PTR refData);

    browser::EngineOptions options_;
    browser::EngineCallbacks callbacks_;

    WkPtr<WKContextRef> context_;
    WkPtr<WKWebsiteDataStoreRef> dataStore_;
    WkPtr<WKPreferencesRef> preferences_;
    WkPtr<WKUserContentControllerRef> userContentController_;
    WkPtr<WKUserScriptRef> documentStartScript_;
    WkPtr<WKPageConfigurationRef> pageConfiguration_;
    WkPtr<WKViewRef> view_;

    WKPageRef page_ = nullptr;
    HWND parentHwnd_ = nullptr;
    HWND viewHwnd_ = nullptr;
    HWND hiddenOwner_ = nullptr;
    WNDPROC originalViewProc_ = nullptr;
    bool attached_ = false;
    bool visible_ = true;
    bool loading_ = false;
    bool inPageFocusCallback_ = false;
    bool swallowNextChar_ = false;
    bool responsive_ = true;
    bool pendingResponsiveChange_ = false;
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
    uint64_t contentFilterGeneration_ = 0;
    bool contentFilterPending_ = false;
    bool filterInstalled_ = false;
    bool hasPendingUrl_ = false;
    bool hasPendingHtml_ = false;
    std::string pendingUrl_;
    std::string pendingHtml_;
    std::string pendingHtmlBase_;
    double zoom_ = 1.0;

    WKPageNavigationClientV3 navigationClient_ = {};
    WKPageUIClientV13 uiClient_ = {};
    WKPageStateClientV0 stateClient_ = {};

    std::map<void*, DownloadState> downloads_;
    std::map<int, std::string> pendingFavicons_;
    std::atomic<int> faviconSequence_ { 0 };
};

// One compile per profile and rule set: every engine with the same rules shares the compiled
// WKUserContentFilter instead of each tab parsing the JSON on the main thread again, and the
// store directory never gets concurrent writes to the same identifier.
struct SharedFilterState {
    bool started = false;
    bool done = false;
    bool ok = false;
    WKUserContentFilterRef filter = nullptr;
    WKUserContentExtensionStoreRef store = nullptr;
    std::vector<std::pair<WinCairoEngine*, uint64_t>> waiters;
};

std::map<std::string, SharedFilterState>& sharedFilterStates()
{
    static std::map<std::string, SharedFilterState> states;
    return states;
}

void detachSharedFilterWaiter(WinCairoEngine* engine)
{
    for (auto& entry : sharedFilterStates()) {
        auto& waiters = entry.second.waiters;
        waiters.erase(std::remove_if(waiters.begin(), waiters.end(),
                          [engine](const std::pair<WinCairoEngine*, uint64_t>& waiter) { return waiter.first == engine; }),
            waiters.end());
    }
}

// ------------------------------------------------------------------------------------------------
// Construction / destruction
// ------------------------------------------------------------------------------------------------

WinCairoEngine::WinCairoEngine(const browser::EngineOptions& options)
    : options_(options)
{
    if (!g_faviconDoneMessage) {
        g_faviconDoneMessage = RegisterWindowMessageW(L"WebKitBrowserFaviconDone");
        g_faviconFailedMessage = RegisterWindowMessageW(L"WebKitBrowserFaviconFailed");
    }

    // Persistent profile: one shared data store per profile directory whose cookies live in
    // <profile>/webkit-data/cookies.sqlite. Private browsing uses a non-persistent data store.
    if (options_.privateMode) {
        dataStore_.adopt(WKWebsiteDataStoreCreateNonPersistentDataStore());
    } else if (!options_.dataDirectory.empty()) {
        WKWebsiteDataStoreRef shared = sharedPersistentDataStore(options_.dataDirectory);
        if (shared) {
            WKRetain(shared);
            dataStore_.adopt(shared);
        }
    }
    if (!dataStore_) {
        // WKWebsiteDataStoreGetDefaultDataStore() returns a +0 reference; retain it for WkPtr.
        WKWebsiteDataStoreRef defaultStore = WKWebsiteDataStoreGetDefaultDataStore();
        if (defaultStore) {
            WKRetain(defaultStore);
            dataStore_.adopt(defaultStore);
        }
    }
    if (options_.blockCrossSiteTracking && dataStore_)
        WKWebsiteDataStoreSetResourceLoadStatisticsEnabled(dataStore_.get(), true);

    WkPtr<WKContextConfigurationRef> contextConfiguration(WKContextConfigurationCreate());
    context_.adopt(WKContextCreateWithConfiguration(contextConfiguration.get()));

    preferences_.adopt(WKPreferencesCreate());
    WKPreferencesSetJavaScriptEnabled(preferences_.get(), options_.javaScript);
    WKPreferencesSetJavaScriptCanOpenWindowsAutomatically(preferences_.get(), !options_.blockPopups);
    WKPreferencesSetDeveloperExtrasEnabled(preferences_.get(), options_.developerExtras);
    WKPreferencesSetTextAreasAreResizable(preferences_.get(), true);

    userContentController_.adopt(WKUserContentControllerCreate());
    WkPtr<WKStringRef> handlerName(WKStringCreateWithUTF8CString("safariExt"));
    WKUserContentControllerAddScriptMessageHandler(userContentController_.get(), handlerName.get(), &WinCairoEngine::scriptMessageReceived, this);

    pageConfiguration_.adopt(WKPageConfigurationCreate());
    WKPageConfigurationSetWebsiteDataStore(pageConfiguration_.get(), dataStore_.get());
    WKPageConfigurationSetContext(pageConfiguration_.get(), context_.get());
    WKPageConfigurationSetPreferences(pageConfiguration_.get(), preferences_.get());
    WKPageConfigurationSetUserContentController(pageConfiguration_.get(), userContentController_.get());

    createView();
    if (!options_.contentBlockerJson.empty() && options_.contentBlockerJson != "[]")
        installContentBlocker(options_.contentBlockerJson);
}

WinCairoEngine::~WinCairoEngine()
{
    alive_->store(false);
    // Downloads keep a raw client pointer to this engine. Tell the host that they stopped,
    // detach the client and cancel them before the engine memory goes away.
    for (auto& item : downloads_) {
        DownloadState& state = item.second;
        if (callbacks_.onDownloadProgress)
            callbacks_.onDownloadProgress(state.url, state.path, 0, state.total, true, false, "Tab closed");
        if (state.download) {
            WKDownloadClientV0 detached = {};
            WKDownloadSetClient(state.download, &detached.base);
            WKDownloadCancel(state.download, nullptr, nullptr);
        }
    }
    downloads_.clear();
    callbacks_ = {};
    detachSharedFilterWaiter(this);
    destroyView();
    pendingFavicons_.clear();
    documentStartScript_.reset();
    pageConfiguration_.reset();
    userContentController_.reset();
    preferences_.reset();
    dataStore_.reset();
    context_.reset();
}

void WinCairoEngine::createView()
{
    ViewHostWindow::registerClass();
    // Hidden owner window for views that are not embedded yet (background tabs, extension
    // background pages). attachTo() reparents the WKView window into the host HWND.
    hiddenOwner_ = CreateWindowExW(0, ViewHostWindow::className(), L"", WS_POPUP, -32000, -32000, 800, 600, nullptr, nullptr,
        GetModuleHandleW(nullptr), nullptr);

    RECT rect = { 0, 0, 800, 600 };
    view_.adopt(WKViewCreate(rect, pageConfiguration_.get(), hiddenOwner_));
    if (!view_)
        return;
    page_ = WKViewGetPage(view_.get());
    viewHwnd_ = WKViewGetWindow(view_.get());
    WKViewSetIsInWindow(view_.get(), true);
    if (viewHwnd_) {
        SetWindowSubclass(viewHwnd_, &WinCairoEngine::viewSubclassProc, 1, reinterpret_cast<DWORD_PTR>(this));
        ShowWindow(viewHwnd_, SW_HIDE);
    }
    if (!page_)
        return;

    navigationClient_ = {};
    navigationClient_.base.version = 3;
    navigationClient_.base.clientInfo = this;
    navigationClient_.decidePolicyForNavigationAction = &WinCairoEngine::navDecidePolicyForNavigationAction;
    navigationClient_.decidePolicyForNavigationResponse = &WinCairoEngine::navDecidePolicyForNavigationResponse;
    navigationClient_.didStartProvisionalNavigation = &WinCairoEngine::navDidStartProvisionalNavigation;
    navigationClient_.didReceiveServerRedirectForProvisionalNavigation = &WinCairoEngine::navDidReceiveServerRedirectForProvisionalNavigation;
    navigationClient_.didFailProvisionalNavigation = &WinCairoEngine::navDidFailProvisionalNavigation;
    navigationClient_.didCommitNavigation = &WinCairoEngine::navDidCommitNavigation;
    navigationClient_.didFinishNavigation = &WinCairoEngine::navDidFinishNavigation;
    navigationClient_.didFailNavigation = &WinCairoEngine::navDidFailNavigation;
    navigationClient_.didSameDocumentNavigation = &WinCairoEngine::navDidSameDocumentNavigation;
    navigationClient_.webProcessDidTerminate = &WinCairoEngine::navWebProcessDidTerminate;
    navigationClient_.navigationActionDidBecomeDownload = &WinCairoEngine::navNavigationActionDidBecomeDownload;
    navigationClient_.navigationResponseDidBecomeDownload = &WinCairoEngine::navNavigationResponseDidBecomeDownload;
    navigationClient_.contextMenuDidCreateDownload = &WinCairoEngine::navContextMenuDidCreateDownload;
    WKPageSetPageNavigationClient(page_, &navigationClient_.base);

    uiClient_ = {};
    uiClient_.base.version = 13;
    uiClient_.base.clientInfo = this;
    uiClient_.createNewPage = &WinCairoEngine::uiCreateNewPage;
    uiClient_.runJavaScriptAlert = &WinCairoEngine::uiRunJavaScriptAlert;
    uiClient_.runJavaScriptConfirm = &WinCairoEngine::uiRunJavaScriptConfirm;
    uiClient_.runJavaScriptPrompt = &WinCairoEngine::uiRunJavaScriptPrompt;
    uiClient_.runOpenPanel = &WinCairoEngine::uiRunOpenPanel;
    uiClient_.mouseDidMoveOverElement = &WinCairoEngine::uiMouseDidMoveOverElement;
    WKPageSetPageUIClient(page_, &uiClient_.base);

    stateClient_ = {};
    stateClient_.base.version = 0;
    stateClient_.base.clientInfo = this;
    stateClient_.didChangeTitle = &WinCairoEngine::stateDidChangeTitle;
    stateClient_.didChangeIsLoading = &WinCairoEngine::stateDidChangeIsLoading;
    stateClient_.didChangeEstimatedProgress = &WinCairoEngine::stateDidChangeEstimatedProgress;
    stateClient_.didChangeActiveURL = &WinCairoEngine::stateDidChangeActiveURL;
    stateClient_.willChangeWebProcessIsResponsive = &WinCairoEngine::stateWillChangeResponsive;
    stateClient_.didChangeWebProcessIsResponsive = &WinCairoEngine::stateDidChangeResponsive;
    WKPageSetPageStateClient(page_, &stateClient_.base);

    if (!options_.userAgent.empty()) {
        WkPtr<WKStringRef> userAgent(WKStringCreateWithUTF8CString(options_.userAgent.c_str()));
        WKPageSetCustomUserAgent(page_, userAgent.get());
    }
}

void WinCairoEngine::destroyView()
{
    if (viewHwnd_) {
        if (IsWindow(viewHwnd_))
            RemoveWindowSubclass(viewHwnd_, &WinCairoEngine::viewSubclassProc, 1);
        viewHwnd_ = nullptr;
    }
    if (view_) {
        if (page_)
            WKPageClose(page_);
        page_ = nullptr;
        view_.reset();
    }
    if (hiddenOwner_) {
        DestroyWindow(hiddenOwner_);
        hiddenOwner_ = nullptr;
    }
}

// ------------------------------------------------------------------------------------------------
// Embedding
// ------------------------------------------------------------------------------------------------

void WinCairoEngine::setCallbacks(browser::EngineCallbacks callbacks)
{
    callbacks_ = std::move(callbacks);
}

void WinCairoEngine::attachTo(browser::NativeHandle parent)
{
    if (!parent.isValid() || !view_ || !viewHwnd_)
        return;
    parentHwnd_ = static_cast<HWND>(parent.value);
    if (!IsWindow(parentHwnd_))
        return;
    WKViewSetParentWindow(view_.get(), parentHwnd_);
    WKViewWindowAncestryDidChange(view_.get());
    SetParent(viewHwnd_, parentHwnd_);
    RECT client = {};
    GetClientRect(parentHwnd_, &client);
    MoveWindow(viewHwnd_, 0, 0, client.right - client.left, client.bottom - client.top, TRUE);
    attached_ = true;
    WKViewSetIsInWindow(view_.get(), true);
    ShowWindow(viewHwnd_, visible_ ? SW_SHOW : SW_HIDE);
}

void WinCairoEngine::setBounds(int x, int y, int width, int height)
{
    if (!viewHwnd_ || width <= 0 || height <= 0)
        return;
    MoveWindow(viewHwnd_, x, y, width, height, TRUE);
}

void WinCairoEngine::setVisible(bool visible)
{
    visible_ = visible;
    if (!viewHwnd_ || !attached_)
        return;
    ShowWindow(viewHwnd_, visible ? SW_SHOW : SW_HIDE);
    WKViewSetIsInWindow(view_.get(), visible);
}

void WinCairoEngine::setFocus()
{
    if (viewHwnd_ && (attached_ || parentHwnd_))
        SetFocus(viewHwnd_);
}

// ------------------------------------------------------------------------------------------------
// Navigation
// ------------------------------------------------------------------------------------------------

void WinCairoEngine::loadUrl(const std::string& urlString)
{
    if (!page_ || urlString.empty())
        return;
    if (contentFilterPending_) {
        // Hold the first navigation until the content filter is compiled so the first page load
        // is already filtered.
        pendingUrl_ = urlString;
        hasPendingUrl_ = true;
        hasPendingHtml_ = false;
        pendingHtml_.clear();
        pendingHtmlBase_.clear();
        return;
    }
    std::string scheme = browser::schemeFromUrl(urlString);
    if (scheme == "safari-start" || scheme == "safari-ext") {
        loadServedUrl(urlString, scheme);
        return;
    }
    WkPtr<WKURLRef> target(WKURLCreateWithUTF8CString(urlString.c_str()));
    if (!target) {
        if (callbacks_.onLoadingChanged)
            callbacks_.onLoadingChanged(false);
        if (callbacks_.onLoadFinished)
            callbacks_.onLoadFinished(false, "Invalid URL");
        return;
    }
    WKPageLoadURL(page_, target.get());
}

bool WinCairoEngine::tryLoadExtensionFile(const std::string& urlString, const std::string& scheme)
{
    if (scheme != "safari-ext" || options_.dataDirectory.empty())
        return false;
    // safari-ext://<extensionId>/<relative path> -> <dataDirectory>/extensions/<dir>/<relative path>
    std::string rest = urlString.substr(std::string("safari-ext://").size());
    std::size_t slash = rest.find('/');
    if (slash == std::string::npos)
        return false;
    std::string extensionId = rest.substr(0, slash);
    std::string relative = rest.substr(slash + 1);
    std::size_t cut = relative.find_first_of("?#");
    if (cut != std::string::npos)
        relative = relative.substr(0, cut);
    if (extensionId.empty() || relative.empty())
        return false;
    // Percent-decode the path.
    std::string decoded;
    decoded.reserve(relative.size());
    for (std::size_t i = 0; i < relative.size(); ++i) {
        if (relative[i] == '%' && i + 2 < relative.size()) {
            auto hex = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            int hi = hex(relative[i + 1]);
            int lo = hex(relative[i + 2]);
            if (hi >= 0 && lo >= 0) {
                decoded.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        decoded.push_back(relative[i]);
    }
    if (decoded.find("..") != std::string::npos)
        return false;

    std::string extensionsDir = browser::util::pathJoin(options_.dataDirectory, "extensions");
    std::error_code ec;
    if (!std::filesystem::is_directory(extensionsDir, ec))
        return false;
    for (const auto& entry : std::filesystem::directory_iterator(extensionsDir, ec)) {
        if (!entry.is_directory(ec))
            continue;
        std::string dirName = entry.path().filename().string();
        // Same id rule as the shared core: "wb" + fnv1aHex(lowercase directory name)[0..13].
        std::string id = "wb" + browser::util::fnv1aHex(browser::util::toLower(dirName)).substr(0, 14);
        if (id != extensionId)
            continue;
        std::string candidate = browser::util::pathJoin(entry.path().generic_string(), decoded);
        if (!browser::util::fileExists(candidate))
            return false;
        WkPtr<WKURLRef> fileUrl(WKURLCreateWithUTF8CString(browser::fileUrlFromPath(candidate).c_str()));
        if (!fileUrl)
            return false;
        WKPageLoadFile(page_, fileUrl.get(), nullptr);
        return true;
    }
    return false;
}

void WinCairoEngine::loadServedUrl(const std::string& urlString, const std::string& scheme)
{
    // Real files shipped inside an extension directory are loaded straight from disk (so relative
    // scripts, styles and images resolve); generated pages come from the host.
    if (tryLoadExtensionFile(urlString, scheme))
        return;
    std::string mime;
    std::string body;
    bool found = callbacks_.onSchemeRequest && callbacks_.onSchemeRequest(urlString, mime, body);
    if (!found) {
        if (callbacks_.onLoadingChanged)
            callbacks_.onLoadingChanged(false);
        if (callbacks_.onLoadFinished)
            callbacks_.onLoadFinished(false, "Not found");
        return;
    }
    WkPtr<WKStringRef> html(WKStringCreateWithUTF8CString(body.c_str()));
    WkPtr<WKURLRef> base(WKURLCreateWithUTF8CString(urlString.c_str()));
    WKPageLoadHTMLString(page_, html.get(), base.get());
}

void WinCairoEngine::loadHtml(const std::string& html, const std::string& baseUrl)
{
    if (!page_)
        return;
    if (contentFilterPending_) {
        pendingHtml_ = html;
        pendingHtmlBase_ = baseUrl;
        hasPendingHtml_ = true;
        hasPendingUrl_ = false;
        pendingUrl_.clear();
        return;
    }
    WkPtr<WKStringRef> htmlString(WKStringCreateWithUTF8CString(html.c_str()));
    WkPtr<WKURLRef> base(baseUrl.empty() ? nullptr : WKURLCreateWithUTF8CString(baseUrl.c_str()));
    WKPageLoadHTMLString(page_, htmlString.get(), base.get());
}

void WinCairoEngine::reload()
{
    if (page_)
        WKPageReload(page_);
}

void WinCairoEngine::reloadIgnoringCache()
{
    if (page_)
        WKPageReloadFromOrigin(page_);
}

void WinCairoEngine::stopLoading()
{
    hasPendingUrl_ = false;
    hasPendingHtml_ = false;
    pendingUrl_.clear();
    pendingHtml_.clear();
    pendingHtmlBase_.clear();
    if (page_)
        WKPageStopLoading(page_);
}

void WinCairoEngine::goBack()
{
    if (page_ && WKPageCanGoBack(page_))
        WKPageGoBack(page_);
}

void WinCairoEngine::goForward()
{
    if (page_ && WKPageCanGoForward(page_))
        WKPageGoForward(page_);
}

bool WinCairoEngine::canGoBack() const
{
    return page_ && WKPageCanGoBack(page_);
}

bool WinCairoEngine::canGoForward() const
{
    return page_ && WKPageCanGoForward(page_);
}

std::string WinCairoEngine::url() const
{
    if (!page_)
        return std::string();
    WkPtr<WKURLRef> active(WKPageCopyActiveURL(page_));
    return wkToStd(active.get());
}

std::string WinCairoEngine::title() const
{
    if (!page_)
        return std::string();
    WkPtr<WKStringRef> text(WKPageCopyTitle(page_));
    return wkToStd(text.get());
}

bool WinCairoEngine::isLoading() const
{
    return loading_;
}

double WinCairoEngine::estimatedProgress() const
{
    return page_ ? WKPageGetEstimatedProgress(page_) : 0.0;
}

std::string WinCairoEngine::userAgent() const
{
    if (!page_)
        return options_.userAgent;
    WkPtr<WKStringRef> custom(WKPageCopyCustomUserAgent(page_));
    std::string customText = wkToStd(custom.get());
    if (!customText.empty())
        return customText;
    WkPtr<WKStringRef> agent(WKPageCopyUserAgent(page_));
    return wkToStd(agent.get());
}

void WinCairoEngine::setUserAgent(const std::string& userAgent)
{
    options_.userAgent = userAgent;
    if (!page_)
        return;
    // A null string clears the custom user agent and restores the WebKit default.
    if (userAgent.empty()) {
        WKPageSetCustomUserAgent(page_, nullptr);
        return;
    }
    WkPtr<WKStringRef> custom(WKStringCreateWithUTF8CString(userAgent.c_str()));
    WKPageSetCustomUserAgent(page_, custom.get());
}

void WinCairoEngine::setJavaScriptEnabled(bool enabled)
{
    options_.javaScript = enabled;
    if (preferences_)
        WKPreferencesSetJavaScriptEnabled(preferences_.get(), enabled);
}

void WinCairoEngine::setBlockPopups(bool block)
{
    options_.blockPopups = block;
    if (preferences_)
        WKPreferencesSetJavaScriptCanOpenWindowsAutomatically(preferences_.get(), !block);
}

void WinCairoEngine::setBlockCrossSiteTracking(bool block)
{
    options_.blockCrossSiteTracking = block;
    if (dataStore_)
        WKWebsiteDataStoreSetResourceLoadStatisticsEnabled(dataStore_.get(), block);
}

void WinCairoEngine::setZoom(double factor)
{
    if (!page_ || factor <= 0.0)
        return;
    zoom_ = factor;
    WKPageSetPageZoomFactor(page_, factor);
}

double WinCairoEngine::zoom() const
{
    return page_ ? WKPageGetPageZoomFactor(page_) : zoom_;
}

void WinCairoEngine::evaluateJavaScript(const std::string& script, std::function<void(const std::string&, const std::string&)> callback)
{
    if (!page_) {
        if (callback)
            callback(std::string(), "No web view");
        return;
    }
    auto* context = new JsCallbackContext { std::move(callback), alive_ };
    WkPtr<WKStringRef> scriptString(WKStringCreateWithUTF8CString(script.c_str()));
    WKPageEvaluateJavaScriptInMainFrame(page_, scriptString.get(), context, &WinCairoEngine::javaScriptFinished);
}

void WinCairoEngine::setDocumentStartScript(const std::string& js)
{
    WKUserContentControllerRemoveAllUserScripts(userContentController_.get());
    documentStartScript_.reset();
    if (js.empty())
        return;
    WkPtr<WKStringRef> source(WKStringCreateWithUTF8CString(js.c_str()));
    WKUserScriptRef script = WKUserScriptCreateWithSource(source.get(), kWKInjectAtDocumentStart, true);
    if (!script)
        return;
    WKUserContentControllerAddUserScript(userContentController_.get(), script);
    documentStartScript_.adopt(script);
}

bool WinCairoEngine::installContentBlocker(const std::string& rulesJson)
{
    if (!userContentController_)
        return false;
    if (rulesJson.empty() || rulesJson == "[]") {
        WKUserContentControllerRemoveAllUserContentFilters(userContentController_.get());
        contentFilterPending_ = false;
        filterInstalled_ = false;
        return true;
    }
    std::string base = options_.dataDirectory.empty() ? browser::util::getEnv("TEMP") : options_.dataDirectory;
    if (base.empty())
        base = ".";
    std::string storeDir = browser::util::pathJoin(base, "content-filters");
    browser::util::ensureDir(storeDir);
    std::string hash = browser::util::fnv1aHex(rulesJson).substr(0, 16);
    std::string key = storeDir + "|" + hash;
    SharedFilterState& state = sharedFilterStates()[key];
    if (!state.store) {
        WkPtr<WKStringRef> path(WKStringCreateWithUTF8CString(storeDir.c_str()));
        if (!path)
            return false;
        state.store = WKUserContentExtensionStoreCreate(path.get());
        if (!state.store)
            return false;
    }
    if (state.done) {
        if (!state.ok || !state.filter)
            return false;
        WKUserContentControllerRemoveAllUserContentFilters(userContentController_.get());
        WKUserContentControllerAddUserContentFilter(userContentController_.get(), state.filter);
        filterInstalled_ = true;
        return true;
    }
    contentFilterPending_ = true;
    uint64_t generation = ++contentFilterGeneration_;
    for (auto& waiter : state.waiters) {
        if (waiter.first == this) {
            waiter.second = generation;
            return true; // already waiting for this compile
        }
    }
    state.waiters.push_back({ this, generation });
    if (state.started)
        return true;
    state.started = true;
    WkPtr<WKStringRef> identifier(WKStringCreateWithUTF8CString(("gwb-" + hash).c_str()));
    WkPtr<WKStringRef> source(WKStringCreateWithUTF8CString(rulesJson.c_str()));
    if (!identifier || !source) {
        state.done = true;
        state.ok = false;
        state.waiters.clear();
        contentFilterPending_ = false;
        return false;
    }
    auto* context = new std::string(key);
    WKUserContentExtensionStoreCompile(state.store, identifier.get(), source.get(), context, &WinCairoEngine::contentFilterCompiled);
    return true;
}

void WinCairoEngine::applySharedFilterResult(WKUserContentFilterRef filter, bool ok, uint64_t generation)
{
    if (generation != contentFilterGeneration_)
        return; // superseded by a newer compile
    contentFilterPending_ = false;
    if (ok && filter && userContentController_) {
        WKUserContentControllerRemoveAllUserContentFilters(userContentController_.get());
        WKUserContentControllerAddUserContentFilter(userContentController_.get(), filter);
        filterInstalled_ = true;
    } else if (std::getenv("WB_DEBUG")) {
        std::fprintf(stderr, "[filter] WinCairo content filter compile failed\n");
    }
    flushPendingLoad();
}

void WinCairoEngine::contentFilterCompiled(WKUserContentFilterRef filter, WKUserContentExtensionStoreResult result, void* context)
{
    std::unique_ptr<std::string> key(static_cast<std::string*>(context));
    if (!key)
        return;
    auto& states = sharedFilterStates();
    auto it = states.find(*key);
    if (it == states.end())
        return;
    SharedFilterState& state = it->second;
    state.done = true;
    state.ok = filter && result == kWKUserContentExtensionStoreSuccess;
    if (state.ok) {
        WKRetain(filter);
        state.filter = filter;
    }
    std::vector<std::pair<WinCairoEngine*, uint64_t>> waiters = std::move(state.waiters);
    for (auto& waiter : waiters) {
        if (waiter.first)
            waiter.first->applySharedFilterResult(state.ok ? state.filter : nullptr, state.ok, waiter.second);
    }
}

void WinCairoEngine::flushPendingLoad()
{
    if (contentFilterPending_)
        return;
    if (hasPendingUrl_) {
        std::string url = pendingUrl_;
        pendingUrl_.clear();
        hasPendingUrl_ = false;
        loadUrl(url);
    } else if (hasPendingHtml_) {
        std::string html = pendingHtml_;
        std::string base = pendingHtmlBase_;
        pendingHtml_.clear();
        pendingHtmlBase_.clear();
        hasPendingHtml_ = false;
        loadHtml(html, base);
    }
}

// ------------------------------------------------------------------------------------------------
// Native JavaScript dialogs and file upload
// ------------------------------------------------------------------------------------------------

void WinCairoEngine::javaScriptFinished(WKTypeRef result, WKErrorRef error, void* context)
{
    auto* ctx = static_cast<JsCallbackContext*>(context);
    // WKPageEvaluateJavaScriptInMainFrame can finish after the engine (and its tab) was closed.
    // The result must never reach callbacks that capture the engine or its tab in that case.
    const bool alive = !ctx->alive || ctx->alive->load();
    if (error) {
        if (alive && ctx->callback)
            ctx->callback(std::string(), wkErrorText(error, "JavaScript error"));
        delete ctx;
        return;
    }
    std::string value;
    if (result) {
        WKTypeID type = WKGetTypeID(result);
        if (type == WKStringGetTypeID()) {
            value = wkToStd(static_cast<WKStringRef>(result));
        } else if (type == WKBooleanGetTypeID()) {
            value = WKBooleanGetValue(static_cast<WKBooleanRef>(result)) ? "true" : "false";
        } else if (type == WKDoubleGetTypeID()) {
            char buffer[64];
            std::snprintf(buffer, sizeof(buffer), "%.15g", WKDoubleGetValue(static_cast<WKDoubleRef>(result)));
            value = buffer;
        }
    }
    if (alive && ctx->callback)
        ctx->callback(value, std::string());
    delete ctx;
}

// ------------------------------------------------------------------------------------------------
// Favicons
// ------------------------------------------------------------------------------------------------

std::string WinCairoEngine::faviconCacheDir() const
{
    std::string base = options_.dataDirectory;
    if (base.empty()) {
        wchar_t tempPath[MAX_PATH] = {};
        DWORD length = GetTempPathW(MAX_PATH, tempPath);
        if (length > 0 && length < MAX_PATH)
            base = wideToUtf8(tempPath, length);
        if (base.empty())
            base = ".";
    }
    std::string dir = browser::util::pathJoin(base, "favicon-cache");
    browser::util::ensureDir(dir);
    return dir;
}

void WinCairoEngine::requestFavicon()
{
    std::string pageUrl = url();
    if (pageUrl.empty() || !callbacks_.onFaviconChanged || !page_)
        return;
    if (!browser::isHttpsUrl(pageUrl) && !browser::isHttpUrl(pageUrl))
        return;
    if (browser::util::getEnv("WB_NO_FAVICON") == "1")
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

    WinCairoEngine* engine = this;
    evaluateJavaScript(kIconScript, [engine](const std::string& value, const std::string&) {
        if (value.empty())
            return;
        std::string pageUrl = engine->url();
        if (pageUrl.empty())
            return;
        // Keep PNG/ICO/SVG bytes as they are; anything else is stored with an .ico name.
        std::string extension = ".ico";
        std::string lower = browser::util::toLower(value.substr(0, value.find_first_of("?#")));
        if (browser::util::endsWith(lower, ".png"))
            extension = ".png";
        else if (browser::util::endsWith(lower, ".svg"))
            extension = ".svg";
        std::string targetPath = browser::util::pathJoin(engine->faviconCacheDir(), browser::util::fnv1aHex(browser::originFromUrl(pageUrl)) + extension);
        int id = ++engine->faviconSequence_;
        engine->pendingFavicons_[id] = targetPath;
        HWND notifyWindow = engine->viewHwnd_;
        std::shared_ptr<std::atomic<bool>> alive = engine->alive_;
        std::wstring wideUrl = utf8ToWide(value);
        std::wstring widePath = pathToWide(targetPath);
        std::thread([id, notifyWindow, wideUrl, widePath, alive]() {
            HRESULT hr = URLDownloadToFileW(nullptr, wideUrl.c_str(), widePath.c_str(), 0, nullptr);
            if (alive && alive->load() && notifyWindow) {
                if (SUCCEEDED(hr))
                    PostMessageW(notifyWindow, g_faviconDoneMessage, static_cast<WPARAM>(id), 0);
                else
                    PostMessageW(notifyWindow, g_faviconFailedMessage, static_cast<WPARAM>(id), 0);
            }
        }).detach();
    });
}

// ------------------------------------------------------------------------------------------------
// Window subclass: keys, focus and favicon completion messages
// ------------------------------------------------------------------------------------------------

LRESULT CALLBACK WinCairoEngine::viewSubclassProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR subclassId, DWORD_PTR refData)
{
    auto* engine = reinterpret_cast<WinCairoEngine*>(refData);
    if (engine) {
        LRESULT result = 0;
        if (engine->handleSubclassMessage(hwnd, message, wParam, lParam, result))
            return result;
    }
    return DefSubclassProc(hwnd, message, wParam, lParam);
}

LRESULT WinCairoEngine::handleSubclassMessage(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, LRESULT& result)
{
    if (message == g_faviconDoneMessage) {
        int id = static_cast<int>(wParam);
        auto it = pendingFavicons_.find(id);
        if (it != pendingFavicons_.end()) {
            std::string path = it->second;
            pendingFavicons_.erase(it);
            if (callbacks_.onFaviconChanged)
                callbacks_.onFaviconChanged(path);
        }
        result = 0;
        return true;
    }
    if (message == g_faviconFailedMessage) {
        pendingFavicons_.erase(static_cast<int>(wParam));
        result = 0;
        return true;
    }
    switch (message) {
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
        swallowNextChar_ = false;
        if (!callbacks_.onKeyEvent)
            return false;
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        bool meta = ((GetKeyState(VK_LWIN) | GetKeyState(VK_RWIN)) & 0x8000) != 0;
        std::string token = keyTokenFromVirtualKey(wParam);
        if (token.empty())
            return false;
        std::string spec = browser::portableEventSpec(token, ctrl, alt, shift, meta, false);
        if (spec.empty())
            return false;
        std::string text;
        if (!ctrl && !alt && !meta) {
            BYTE keyboardState[256] = {};
            if (GetKeyboardState(keyboardState)) {
                wchar_t buffer[8] = {};
                UINT scanCode = static_cast<UINT>(MapVirtualKeyW(static_cast<UINT>(wParam), MAPVK_VK_TO_VSC));
                int count = ToUnicode(static_cast<UINT>(wParam), scanCode, keyboardState, buffer, 8, 0);
                if (count > 0 && buffer[0] >= 0x20 && buffer[0] != 0x7F)
                    text = wideToUtf8(buffer, static_cast<size_t>(count));
            }
        }
        if (callbacks_.onKeyEvent(spec, text)) {
            // Swallow the WM_CHAR that the message loop generates for this key press.
            swallowNextChar_ = true;
            result = 0;
            return true;
        }
        return false;
    }
    case WM_CHAR:
        if (swallowNextChar_) {
            swallowNextChar_ = false;
            result = 0;
            return true;
        }
        return false;
    case WM_SETFOCUS:
        // The page got keyboard focus; let the host move its own focus to the web view and keep
        // the native focus on the WKView window so typing reaches the page.
        if (!inPageFocusCallback_) {
            inPageFocusCallback_ = true;
            if (callbacks_.onPageFocused)
                callbacks_.onPageFocused();
            if (attached_ && viewHwnd_ && GetFocus() != viewHwnd_)
                SetFocus(viewHwnd_);
            inPageFocusCallback_ = false;
        }
        return false;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
        if (callbacks_.onPageFocused)
            callbacks_.onPageFocused();
        if (attached_ && viewHwnd_)
            SetFocus(viewHwnd_);
        return false;
    default:
        break;
    }
    return false;
}

// ------------------------------------------------------------------------------------------------
// Navigation client callbacks
// ------------------------------------------------------------------------------------------------

void WinCairoEngine::navDecidePolicyForNavigationAction(WKPageRef, WKNavigationActionRef navigationAction, WKFramePolicyListenerRef listener, WKTypeRef, const void* clientInfo)
{
    WinCairoEngine* engine = engineFrom(clientInfo);
    if (!engine || !listener)
        return;
    std::string target;
    bool isMainFrame = true;
    bool userGesture = false;
    bool shouldDownload = false;
    if (navigationAction) {
        WkPtr<WKURLRequestRef> request(WKNavigationActionCopyRequest(navigationAction));
        target = wkToStd(request.get());
        WKFrameInfoRef frameInfo = WKNavigationActionCopyTargetFrameInfo(navigationAction);
        if (frameInfo) {
            isMainFrame = WKFrameInfoGetIsMainFrame(frameInfo);
            WKRelease(frameInfo);
        }
        WKFrameNavigationType navigationType = WKNavigationActionGetNavigationType(navigationAction);
        userGesture = navigationType == kWKFrameNavigationTypeLinkClicked || navigationType == kWKFrameNavigationTypeFormSubmitted
            || navigationType == kWKFrameNavigationTypeBackForward || navigationType == kWKFrameNavigationTypeReload
            || navigationType == kWKFrameNavigationTypeFormResubmitted || WKNavigationActionHasUnconsumedUserGesture(navigationAction);
        shouldDownload = WKNavigationActionShouldPerformDownload(navigationAction);
    }
    bool allow = true;
    if (engine->callbacks_.onNavigationPolicy)
        allow = engine->callbacks_.onNavigationPolicy(target, isMainFrame, userGesture);
    if (!allow) {
        WKFramePolicyListenerIgnore(listener);
        return;
    }
    if (shouldDownload) {
        WKFramePolicyListenerDownload(listener);
        return;
    }
    WKFramePolicyListenerUse(listener);
}

void WinCairoEngine::navDecidePolicyForNavigationResponse(WKPageRef, WKNavigationResponseRef navigationResponse, WKFramePolicyListenerRef listener, WKTypeRef, const void* clientInfo)
{
    (void)clientInfo;
    if (!listener)
        return;
    bool canShow = WKNavigationResponseCanShowMIMEType(navigationResponse);
    bool isMainFrame = true;
    WKFrameInfoRef frameInfo = WKNavigationResponseCopyFrameInfo(navigationResponse);
    if (frameInfo) {
        isMainFrame = WKFrameInfoGetIsMainFrame(frameInfo);
        WKRelease(frameInfo);
    }
    if (canShow || !isMainFrame) {
        WKFramePolicyListenerUse(listener);
        return;
    }
    // Main-frame response WebKit cannot render: hand it to the download client (the host decides
    // the destination in onDownloadRequested).
    WKFramePolicyListenerDownload(listener);
}

void WinCairoEngine::navDidStartProvisionalNavigation(WKPageRef, WKNavigationRef, WKTypeRef, const void* clientInfo)
{
    WinCairoEngine* engine = engineFrom(clientInfo);
    if (!engine)
        return;
    engine->loading_ = true;
    if (engine->callbacks_.onLoadStarted)
        engine->callbacks_.onLoadStarted();
    if (engine->callbacks_.onLoadingChanged)
        engine->callbacks_.onLoadingChanged(true);
}

void WinCairoEngine::navDidReceiveServerRedirectForProvisionalNavigation(WKPageRef page, WKNavigationRef, WKTypeRef, const void* clientInfo)
{
    WinCairoEngine* engine = engineFrom(clientInfo);
    if (!engine)
        return;
    (void)page;
    if (engine->callbacks_.onUrlChanged)
        engine->callbacks_.onUrlChanged(engine->url());
}

void WinCairoEngine::navDidFailProvisionalNavigation(WKPageRef, WKNavigationRef, WKErrorRef error, WKTypeRef, const void* clientInfo)
{
    WinCairoEngine* engine = engineFrom(clientInfo);
    if (!engine)
        return;
    std::string message = wkErrorText(error, "Load failed");
    engine->loading_ = false;
    if (engine->callbacks_.onLoadingChanged)
        engine->callbacks_.onLoadingChanged(false);
    if (engine->callbacks_.onLoadFinished)
        engine->callbacks_.onLoadFinished(false, message);
}

void WinCairoEngine::navDidCommitNavigation(WKPageRef, WKNavigationRef, WKTypeRef, const void* clientInfo)
{
    WinCairoEngine* engine = engineFrom(clientInfo);
    if (!engine)
        return;
    if (engine->callbacks_.onUrlChanged)
        engine->callbacks_.onUrlChanged(engine->url());
    if (engine->callbacks_.onNavigationStateChanged)
        engine->callbacks_.onNavigationStateChanged(engine->canGoBack(), engine->canGoForward());
}

void WinCairoEngine::navDidFinishNavigation(WKPageRef, WKNavigationRef, WKTypeRef, const void* clientInfo)
{
    WinCairoEngine* engine = engineFrom(clientInfo);
    if (!engine)
        return;
    engine->loading_ = false;
    if (engine->callbacks_.onProgress)
        engine->callbacks_.onProgress(1.0);
    if (engine->callbacks_.onUrlChanged)
        engine->callbacks_.onUrlChanged(engine->url());
    if (engine->callbacks_.onTitleChanged)
        engine->callbacks_.onTitleChanged(engine->title());
    if (engine->callbacks_.onLoadingChanged)
        engine->callbacks_.onLoadingChanged(false);
    if (engine->callbacks_.onNavigationStateChanged)
        engine->callbacks_.onNavigationStateChanged(engine->canGoBack(), engine->canGoForward());
    if (engine->callbacks_.onLoadFinished)
        engine->callbacks_.onLoadFinished(true, std::string());
    engine->requestFavicon();
}

void WinCairoEngine::navDidFailNavigation(WKPageRef, WKNavigationRef, WKErrorRef error, WKTypeRef, const void* clientInfo)
{
    WinCairoEngine* engine = engineFrom(clientInfo);
    if (!engine)
        return;
    std::string message = wkErrorText(error, "Load failed");
    engine->loading_ = false;
    if (engine->callbacks_.onLoadingChanged)
        engine->callbacks_.onLoadingChanged(false);
    if (engine->callbacks_.onLoadFinished)
        engine->callbacks_.onLoadFinished(false, message);
}

void WinCairoEngine::navDidSameDocumentNavigation(WKPageRef, WKNavigationRef, WKSameDocumentNavigationType, WKTypeRef, const void* clientInfo)
{
    WinCairoEngine* engine = engineFrom(clientInfo);
    if (!engine)
        return;
    if (engine->callbacks_.onUrlChanged)
        engine->callbacks_.onUrlChanged(engine->url());
    if (engine->callbacks_.onNavigationStateChanged)
        engine->callbacks_.onNavigationStateChanged(engine->canGoBack(), engine->canGoForward());
}

void WinCairoEngine::navWebProcessDidTerminate(WKPageRef, WKProcessTerminationReason, const void* clientInfo)
{
    WinCairoEngine* engine = engineFrom(clientInfo);
    if (!engine)
        return;
    engine->loading_ = false;
    if (engine->callbacks_.onLoadingChanged)
        engine->callbacks_.onLoadingChanged(false);
    if (engine->callbacks_.onProcessTerminated)
        engine->callbacks_.onProcessTerminated("Web content process terminated");
}

void WinCairoEngine::navNavigationActionDidBecomeDownload(WKPageRef, WKNavigationActionRef, WKDownloadRef download, const void* clientInfo)
{
    if (WinCairoEngine* engine = engineFrom(clientInfo))
        engine->setDownloadClient(download);
}

void WinCairoEngine::navNavigationResponseDidBecomeDownload(WKPageRef, WKNavigationResponseRef, WKDownloadRef download, const void* clientInfo)
{
    if (WinCairoEngine* engine = engineFrom(clientInfo))
        engine->setDownloadClient(download);
}

void WinCairoEngine::navContextMenuDidCreateDownload(WKPageRef, WKDownloadRef download, const void* clientInfo)
{
    if (WinCairoEngine* engine = engineFrom(clientInfo))
        engine->setDownloadClient(download);
}

// ------------------------------------------------------------------------------------------------
// Download client callbacks
// ------------------------------------------------------------------------------------------------

WKStringRef WinCairoEngine::downloadDecideDestination(WKDownloadRef download, WKURLResponseRef response, WKStringRef suggestedFilename, const void* clientInfo)
{
    WinCairoEngine* engine = engineFrom(clientInfo);
    if (!engine || !download)
        return nullptr;
    void* key = const_cast<void*>(static_cast<const void*>(download));
    auto it = engine->downloads_.find(key);
    if (it == engine->downloads_.end()) {
        engine->setDownloadClient(download);
        it = engine->downloads_.find(key);
        if (it == engine->downloads_.end())
            return nullptr;
    }
    DownloadState& state = it->second;
    if (state.url.empty()) {
        WkPtr<WKURLRef> responseUrl(WKURLResponseCopyURL(response));
        state.url = wkToStd(responseUrl.get());
        if (state.url.empty()) {
            WkPtr<WKURLRequestRef> request(WKDownloadCopyRequest(download));
            state.url = wkToStd(request.get());
        }
    }
    std::string suggested = suggestedFilename ? wkToStd(suggestedFilename) : std::string();
    if (suggested.empty()) {
        WkPtr<WKURLRef> responseUrl(WKURLResponseCopyURL(response));
        std::string path = wkToStd(responseUrl.get());
        path = path.substr(0, path.find('?'));
        suggested = browser::util::baseName(path);
        if (suggested.empty())
            suggested = "download";
    }
    WkPtr<WKStringRef> mimeString(WKURLResponseCopyMIMEType(response));
    std::string mime = wkToStd(mimeString.get());
    std::string destination;
    if (engine->callbacks_.onDownloadRequested)
        destination = engine->callbacks_.onDownloadRequested(state.url, browser::util::sanitizeFilename(suggested), mime);
    if (destination.empty()) {
        // Cancelled by the host (or no handler): returning null cancels the download.
        if (engine->callbacks_.onDownloadProgress)
            engine->callbacks_.onDownloadProgress(state.url, std::string(), 0, -1, true, false, "Download cancelled");
        engine->downloads_.erase(it);
        return nullptr;
    }
    state.path = destination;
    uint32_t expectedLength = response ? WKURLResponseGetExpectedContentLength(response) : 0;
    state.total = expectedLength > 0 ? static_cast<long long>(expectedLength) : -1;
    // The returned WKStringRef is adopted by WebKit (create rule), so it is not released here.
    return WKStringCreateWithUTF8CString(destination.c_str());
}

void WinCairoEngine::downloadDidWriteData(WKDownloadRef download, long long, long long totalBytesWritten, long long totalBytesExpectedToWrite, const void* clientInfo)
{
    WinCairoEngine* engine = engineFrom(clientInfo);
    if (!engine || !download)
        return;
    void* key = const_cast<void*>(static_cast<const void*>(download));
    auto it = engine->downloads_.find(key);
    if (it == engine->downloads_.end() || it->second.path.empty())
        return;
    DownloadState& state = it->second;
    long long total = totalBytesExpectedToWrite > 0 ? totalBytesExpectedToWrite : state.total;
    if (engine->callbacks_.onDownloadProgress)
        engine->callbacks_.onDownloadProgress(state.url, state.path, totalBytesWritten, total, false, true, std::string());
}

void WinCairoEngine::downloadDidFinish(WKDownloadRef download, const void* clientInfo)
{
    WinCairoEngine* engine = engineFrom(clientInfo);
    if (!engine || !download)
        return;
    void* key = const_cast<void*>(static_cast<const void*>(download));
    auto it = engine->downloads_.find(key);
    if (it == engine->downloads_.end())
        return;
    DownloadState state = it->second;
    engine->downloads_.erase(it);
    if (engine->callbacks_.onDownloadProgress)
        engine->callbacks_.onDownloadProgress(state.url, state.path, 0, state.total, true, true, std::string());
}

void WinCairoEngine::downloadDidFailWithError(WKDownloadRef download, WKErrorRef error, WKDataRef, const void* clientInfo)
{
    WinCairoEngine* engine = engineFrom(clientInfo);
    if (!engine || !download)
        return;
    void* key = const_cast<void*>(static_cast<const void*>(download));
    auto it = engine->downloads_.find(key);
    if (it == engine->downloads_.end())
        return;
    DownloadState state = it->second;
    engine->downloads_.erase(it);
    if (engine->callbacks_.onDownloadProgress)
        engine->callbacks_.onDownloadProgress(state.url, state.path, 0, state.total, true, false, wkErrorText(error, "Download failed"));
}

// ------------------------------------------------------------------------------------------------
// UI client callbacks
// ------------------------------------------------------------------------------------------------

WKPageRef WinCairoEngine::uiCreateNewPage(WKPageRef, WKPageConfigurationRef, WKNavigationActionRef navigationAction, WKWindowFeaturesRef, const void* clientInfo)
{
    WinCairoEngine* engine = engineFrom(clientInfo);
    if (!engine || !navigationAction)
        return nullptr;
    WkPtr<WKURLRequestRef> request(WKNavigationActionCopyRequest(navigationAction));
    std::string target = wkToStd(request.get());
    WKFrameNavigationType navigationType = WKNavigationActionGetNavigationType(navigationAction);
    bool userGesture = navigationType == kWKFrameNavigationTypeLinkClicked || navigationType == kWKFrameNavigationTypeFormSubmitted
        || navigationType == kWKFrameNavigationTypeFormResubmitted || WKNavigationActionHasUnconsumedUserGesture(navigationAction);
    // New windows become tabs in this browser (or are blocked); returning null means no page is
    // created inside this view.
    engine->handleNewWindowRequested(target, userGesture);
    return nullptr;
}

void WinCairoEngine::uiRunJavaScriptAlert(WKPageRef, WKStringRef alertText, WKFrameRef, WKSecurityOriginRef, WKPageRunJavaScriptAlertResultListenerRef listener, const void* clientInfo)
{
    WinCairoEngine* engine = engineFrom(clientInfo);
    browser::ScriptDialogRequest request;
    request.type = browser::ScriptDialogType::Alert;
    request.message = wkToStd(alertText);
    if (engine)
        request.url = engine->url();
    bool accepted = true;
    std::string response;
    bool handled = engine && engine->callbacks_.onScriptDialog && engine->callbacks_.onScriptDialog(request, accepted, response);
    if (!handled) {
        // Fallback when the host has no dialog callback: a native message box.
        MessageBoxW(engine ? engine->parentHwnd_ : nullptr, pathToWide(request.message).c_str(), L"JavaScript", MB_OK | MB_ICONINFORMATION);
    }
    if (listener)
        WKPageRunJavaScriptAlertResultListenerCall(listener);
}

void WinCairoEngine::uiRunJavaScriptConfirm(WKPageRef, WKStringRef message, WKFrameRef, WKSecurityOriginRef, WKPageRunJavaScriptConfirmResultListenerRef listener, const void* clientInfo)
{
    WinCairoEngine* engine = engineFrom(clientInfo);
    browser::ScriptDialogRequest request;
    request.type = browser::ScriptDialogType::Confirm;
    request.message = wkToStd(message);
    if (engine)
        request.url = engine->url();
    bool accepted = false;
    std::string response;
    bool handled = engine && engine->callbacks_.onScriptDialog && engine->callbacks_.onScriptDialog(request, accepted, response);
    if (!handled) {
        int result = MessageBoxW(engine ? engine->parentHwnd_ : nullptr, pathToWide(request.message).c_str(), L"JavaScript", MB_OKCANCEL | MB_ICONQUESTION);
        accepted = result == IDOK;
    }
    if (listener)
        WKPageRunJavaScriptConfirmResultListenerCall(listener, accepted);
}

void WinCairoEngine::uiRunJavaScriptPrompt(WKPageRef, WKStringRef message, WKStringRef defaultValue, WKFrameRef, WKSecurityOriginRef, WKPageRunJavaScriptPromptResultListenerRef listener, const void* clientInfo)
{
    WinCairoEngine* engine = engineFrom(clientInfo);
    browser::ScriptDialogRequest request;
    request.type = browser::ScriptDialogType::Prompt;
    request.message = wkToStd(message);
    request.defaultText = wkToStd(defaultValue);
    if (engine)
        request.url = engine->url();
    bool accepted = false;
    std::string response = request.defaultText;
    bool handled = engine && engine->callbacks_.onScriptDialog && engine->callbacks_.onScriptDialog(request, accepted, response);
    if (!handled) {
        // No host dialog callback: cancel the prompt (the WinCairo C API has no built-in prompt
        // panel; the desktop host always installs onScriptDialog, and the "__safariExt__" prompt
        // transport used by the extension shim is answered through it).
        if (listener)
            WKPageRunJavaScriptPromptResultListenerCall(listener, nullptr);
        return;
    }
    if (accepted) {
        WkPtr<WKStringRef> resultString(WKStringCreateWithUTF8CString(response.c_str()));
        if (listener)
            WKPageRunJavaScriptPromptResultListenerCall(listener, resultString.get());
    } else if (listener) {
        WKPageRunJavaScriptPromptResultListenerCall(listener, nullptr);
    }
}

void WinCairoEngine::uiRunOpenPanel(WKPageRef, WKFrameRef, WKOpenPanelParametersRef parameters, WKOpenPanelResultListenerRef listener, const void* clientInfo)
{
    (void)clientInfo;
    if (!listener)
        return;
    bool multiple = parameters ? WKOpenPanelParametersGetAllowsMultipleFiles(parameters) : false;
    // NOTE: GetOpenFileNameW selects files only; folder-only pickers (allowsDirectories) are not
    // available through it. The dialog still lets the user pick files for <input type="file">.
    std::vector<wchar_t> buffer(multiple ? 65536 : MAX_PATH, L'\0');
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFile = buffer.data();
    ofn.nMaxFile = static_cast<DWORD>(buffer.size());
    ofn.lpstrFilter = L"All Files\0*.*\0";
    ofn.nFilterIndex = 1;
    ofn.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (multiple)
        ofn.Flags |= OFN_ALLOWMULTISELECT;
    if (!GetOpenFileNameW(&ofn)) {
        WKOpenPanelResultListenerCancel(listener);
        return;
    }
    std::vector<std::string> paths;
    if (multiple && buffer[static_cast<size_t>(ofn.nFileOffset) - 1] == L'\0' && buffer[ofn.nFileOffset] != L'\0') {
        // Multi-select layout: directory followed by null-separated file names.
        std::wstring directory(buffer.data());
        const wchar_t* name = buffer.data() + directory.size() + 1;
        while (*name) {
            std::wstring full = directory;
            if (!full.empty() && full.back() != L'\\' && full.back() != L'/')
                full.push_back(L'\\');
            full += name;
            paths.push_back(wideToUtf8(full.c_str(), full.size()));
            name += wcslen(name) + 1;
        }
    } else {
        std::wstring full(buffer.data());
        paths.push_back(wideToUtf8(full.c_str(), full.size()));
    }
    std::vector<WKTypeRef> values;
    values.reserve(paths.size());
    for (const std::string& path : paths) {
        WKURLRef url = WKURLCreateWithUTF8CString(browser::fileUrlFromPath(path).c_str());
        if (url)
            values.push_back(url);
    }
    if (values.empty()) {
        WKOpenPanelResultListenerCancel(listener);
        return;
    }
    WKArrayRef urls = WKArrayCreate(values.data(), values.size());
    WKOpenPanelResultListenerChooseFiles(listener, urls, nullptr);
    if (urls)
        WKRelease(urls);
    for (WKTypeRef value : values)
        WKRelease(value);
}

void WinCairoEngine::uiMouseDidMoveOverElement(WKPageRef, WKHitTestResultRef hitTestResult, WKEventModifiers, WKTypeRef, const void* clientInfo)
{
    WinCairoEngine* engine = engineFrom(clientInfo);
    if (!engine || !engine->callbacks_.onHoverLink)
        return;
    std::string link;
    if (hitTestResult) {
        WkPtr<WKURLRef> linkUrl(WKHitTestResultCopyAbsoluteLinkURL(hitTestResult));
        if (linkUrl)
            link = wkToStd(linkUrl.get());
    }
    engine->callbacks_.onHoverLink(link);
}

// ------------------------------------------------------------------------------------------------
// State client callbacks
// ------------------------------------------------------------------------------------------------

void WinCairoEngine::stateWillChangeResponsive(const void* clientInfo)
{
    if (WinCairoEngine* engine = engineFrom(clientInfo))
        engine->pendingResponsiveChange_ = true;
}

void WinCairoEngine::stateDidChangeResponsive(const void* clientInfo)
{
    WinCairoEngine* engine = engineFrom(clientInfo);
    if (engine && engine->pendingResponsiveChange_) {
        engine->pendingResponsiveChange_ = false;
        engine->responsive_ = !engine->responsive_;
    }
}

void WinCairoEngine::stateDidChangeTitle(const void* clientInfo)
{
    WinCairoEngine* engine = engineFrom(clientInfo);
    if (engine && engine->callbacks_.onTitleChanged)
        engine->callbacks_.onTitleChanged(engine->title());
}

void WinCairoEngine::stateDidChangeIsLoading(const void* clientInfo)
{
    WinCairoEngine* engine = engineFrom(clientInfo);
    if (!engine)
        return;
    // WKPage has no public "is loading" getter in the C API, so the state is derived from the
    // navigation callbacks and from this change notification (a title/URL update while loading is
    // only reported when the state actually changes).
    bool loading = engine->loading_;
    if (engine->callbacks_.onLoadingChanged)
        engine->callbacks_.onLoadingChanged(loading);
}

void WinCairoEngine::stateDidChangeEstimatedProgress(const void* clientInfo)
{
    WinCairoEngine* engine = engineFrom(clientInfo);
    if (engine && engine->callbacks_.onProgress)
        engine->callbacks_.onProgress(engine->estimatedProgress());
}

void WinCairoEngine::stateDidChangeActiveURL(const void* clientInfo)
{
    WinCairoEngine* engine = engineFrom(clientInfo);
    if (engine && engine->callbacks_.onUrlChanged)
        engine->callbacks_.onUrlChanged(engine->url());
}

// ------------------------------------------------------------------------------------------------
// Script message handler
// ------------------------------------------------------------------------------------------------

void WinCairoEngine::scriptMessageReceived(WKScriptMessageRef message, WKCompletionListenerRef, const void* context)
{
    if (WinCairoEngine* engine = engineFrom(context))
        engine->handleScriptMessage(message);
}

// ------------------------------------------------------------------------------------------------

namespace browser {

std::unique_ptr<BrowserEngine> createBrowserEngine(const EngineOptions& options)
{
    return std::make_unique<WinCairoEngine>(options);
}

} // namespace browser

#endif // _WIN32
