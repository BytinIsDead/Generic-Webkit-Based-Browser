// BrowserEngine: the common abstraction over every WebKit port used by the browser.
//
//   Unix-like (BSD, illumos/Solaris/OpenIndiana, other Unix): engine/unix/engine_wpe.cpp
//             WPE WebKit 2.54 + a custom WPEPlatform X11 display (WPEBuffer SHM) inside a raw
//             Xlib + cairo Safari-style window (old-Safari brushed-metal chrome; no Qt, no GTK, no WebKitGTK)
//   Windows -> engine/windows/engine_wincairo.cpp   (WebKit Windows port, WKView in an HWND)
//   macOS   -> engine/apple/engine_wkwebview.mm     (WKWebView from the system WebKit)
//   iOS     -> ios/Sources/...                      (WKWebView + WKWebExtension, Swift)
//   Android -> android/app/src/main/...             (WPE WebKit through org.wpewebkit.wpeview)
//
// The UI layer only talks to this interface, so tabs, history, settings and the start page
// behave the same on every platform.
#pragma once

#include "browser/cookies.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace browser {

enum class ScriptDialogType { Alert = 0, Confirm = 1, Prompt = 2, BeforeUnload = 3 };

struct ScriptDialogRequest {
    ScriptDialogType type = ScriptDialogType::Alert;
    std::string message;
    std::string defaultText;
    std::string url;
};

struct EngineCallbacks {
    std::function<void()> onLoadStarted;
    std::function<void(double)> onProgress; // 0..1
    std::function<void(const std::string&)> onUrlChanged;
    std::function<void(const std::string&)> onTitleChanged;
    std::function<void(bool)> onLoadingChanged;
    std::function<void(bool canGoBack, bool canGoForward)> onNavigationStateChanged;
    std::function<void(const std::string&)> onHoverLink;    // "" when the pointer leaves a link
    std::function<void(const std::string&)> onFaviconChanged; // local file path of a PNG icon
    std::function<void(bool ok, const std::string& error)> onLoadFinished;
    // target="_blank", window.open() or a shift/cmd click. The host opens a tab.
    std::function<void(const std::string& url, bool userGesture, bool foreground)> onNewTabRequested;
    std::function<void(const std::string& url)> onPopupBlocked;
    // Return true to allow a navigation, false to cancel it.
    std::function<bool(const std::string& url, bool isMainFrame, bool userGesture)> onNavigationPolicy;
    // Downloads. onDownloadRequested returns the destination file path, or "" to cancel.
    std::function<std::string(const std::string& url, const std::string& suggestedFilename, const std::string& mime)> onDownloadRequested;
    std::function<void(const std::string& url, const std::string& path, long long received, long long total, bool finished, bool ok, const std::string& error)> onDownloadProgress;
    // WebKit script message handler "safariExt". jsonMessage is the JSON string posted by
    // resources/js/shim.js. The returned string is a JSON response envelope delivered back to the
    // page ("" = nothing to deliver). synchronous is true when the platform uses a blocking bridge.
    std::function<std::string(const std::string& jsonMessage, bool synchronous)> onScriptMessage;
    // JavaScript dialogs. Return true when handled; accepted and response go back to the page.
    std::function<bool(const ScriptDialogRequest&, bool& accepted, std::string& response)> onScriptDialog;
    // A key was pressed inside the web view. eventSpec is a portable event spec from
    // browser::portableEventSpec(); text is the printable UTF-8 text the key produces (empty for
    // non-printing keys or when Ctrl/Alt/Meta is held). Return true when the browser handled the
    // key (the page does not see it).
    std::function<bool(const std::string& eventSpec, const std::string& text)> onKeyEvent;
    // The user interacted with the page content (for example a mouse click), so the host can move
    // keyboard focus back to the web view.
    std::function<void()> onPageFocused;
    // Unix-like X11: a new frame or layout state is ready and the host should repaint.
    std::function<void()> onNeedsRepaint;
    // Custom URL schemes. Return true and fill mime/body to serve the request.
    std::function<bool(const std::string& url, std::string& mime, std::string& body)> onSchemeRequest;
    std::function<void(const std::string& reason)> onProcessTerminated;
};

struct EngineOptions {
    bool privateMode = false;
    bool javaScript = true;
    bool blockPopups = true;
    bool blockCrossSiteTracking = false;
    bool developerExtras = false;
    std::string dataDirectory;      // profile directory (cookies, cache); ignored in private mode
    std::string userAgent;          // empty = default user agent of the WebKit port
    std::string contentBlockerJson; // WebKit content blocker JSON array ("" = none); native filtering where supported
    void* nativeDisplay = nullptr;  // Unix-like X11: Xlib Display* opened by the host (shared with the engine)
};

// Native view handle of the container that the engine embeds into:
//   Unix-like: pointer to an X11NativeHandle (the browser X11 window)
//   Windows: HWND   macOS: NSView*
struct NativeHandle {
    void* value = nullptr;
    NativeHandle() = default;
    explicit NativeHandle(void* v)
        : value(v)
    {
    }
    bool isValid() const { return value != nullptr; }
};

// Unix-like X11 native window description used with attachTo(), paintNative() and handleNativeEvent().
// display is an Xlib Display* and window an Xlib Window.
struct X11NativeHandle {
    void* display = nullptr;
    unsigned long window = 0;
};

class BrowserEngine {
public:
    virtual ~BrowserEngine() = default;

    virtual void setCallbacks(EngineCallbacks callbacks) = 0;
    // Embeds the web view into a parent native view. Not needed for hidden pages (extension backgrounds).
    virtual void attachTo(NativeHandle parent) = 0;
    virtual void setBounds(int x, int y, int width, int height) = 0;
    virtual void setVisible(bool visible) = 0;
    virtual void setFocus() = 0;
    // Optional native hooks (Unix-like X11 WPE port). They are no-ops on the other ports.
    // paintNative copies the last presented page frame into the target window at the bounds set
    // with setBounds(). handleNativeEvent forwards an X11 XEvent* (pointer, key, scroll) to the page.
    virtual void paintNative(NativeHandle target) { (void)target; }
    virtual bool handleNativeEvent(void* nativeEvent) { (void)nativeEvent; return false; }
    virtual void releaseFocus() {}

    virtual void loadUrl(const std::string& url) = 0;
    virtual void loadHtml(const std::string& html, const std::string& baseUrl) = 0;
    virtual void reload() = 0;
    virtual void reloadIgnoringCache() = 0;
    virtual void stopLoading() = 0;
    virtual void goBack() = 0;
    virtual void goForward() = 0;
    virtual bool canGoBack() const = 0;
    virtual bool canGoForward() const = 0;
    virtual std::string url() const = 0;
    virtual std::string title() const = 0;
    virtual bool isLoading() const = 0;
    virtual double estimatedProgress() const = 0;
    virtual std::string userAgent() const = 0;

    // Live settings: apply to this view without recreating it. An empty user agent restores
    // the default user agent of the WebKit port.
    virtual void setUserAgent(const std::string& userAgent) = 0;
    virtual void setJavaScriptEnabled(bool enabled) = 0;
    virtual void setBlockPopups(bool block) = 0;
    virtual void setBlockCrossSiteTracking(bool block) = 0;
    // Native detection of a hung web content process. Engines that return false use the host's
    // JavaScript heartbeat fallback.
    virtual bool supportsNativeResponsiveness() const { return false; }
    virtual bool isResponsive() const { return true; }

    virtual void setZoom(double factor) = 0;
    virtual double zoom() const = 0;

    // callback(value, error): value is the JSON/string form of the script result.
    virtual void evaluateJavaScript(const std::string& script, std::function<void(const std::string& value, const std::string& error)> callback = nullptr) = 0;
    // JS that runs before page scripts on every new top-level document (extension shim). "" clears it.
    virtual void setDocumentStartScript(const std::string& js) = 0;
    // Adds a native content blocker (WebKit content blocker JSON). Returns false when the port cannot compile rules.
    virtual bool installContentBlocker(const std::string& rulesJson) { (void)rulesJson; return false; }
    // Adds cookies to this engine's cookie store (used by the Firefox cookie import).
    // Returns false when the port does not accept cookies directly (the host then writes the
    // profile cookie database itself, see MainWindow::importCookiesFromFirefox).
    virtual bool addCookies(const std::vector<ImportedCookie>& cookies) { (void)cookies; return false; }

    virtual std::string engineName() const = 0;
};

// Implemented by the platform engine translation unit (one per platform).
std::unique_ptr<BrowserEngine> createBrowserEngine(const EngineOptions& options);


} // namespace browser
