// Linux engine: WebKitGTK (webkit2gtk-4.1). The WebKitWebView lives inside a GTK toplevel that
// is reparented into the X11 window of the Qt widget that hosts it. Qt owns the main loop, so
// the GTK/GLib main context is pumped from linuxPumpGtkEvents().
#ifndef _WIN32
#ifndef __APPLE__

#include "browser/engine.hpp"
#include "browser/json.hpp"
#include "browser/shortcuts.hpp"
#include "browser/url.hpp"
#include "browser/util.hpp"

#include <X11/Xlib.h>
#include <cairo.h>
#include <gdk/gdkx.h>
#include <gtk/gtk.h>
#include <libsoup/soup.h>
#include <webkit2/webkit2.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <memory>
#include <string>

namespace browser {

namespace {

void ensureGtkInitialized()
{
    static bool initialized = false;
    if (initialized)
        return;
    initialized = true;
    int argc = 1;
    char name[] = "webkit-browser";
    char* argvData[] = { name, nullptr };
    char** argv = argvData;
    gtk_init(&argc, &argv);
}

std::string keyTokenFromKeyval(guint keyval)
{
    switch (keyval) {
    case GDK_KEY_Escape: return "Escape";
    case GDK_KEY_Tab:
    case GDK_KEY_ISO_Left_Tab: return "Tab";
    case GDK_KEY_Left: return "Left";
    case GDK_KEY_Right: return "Right";
    case GDK_KEY_Up: return "Up";
    case GDK_KEY_Down: return "Down";
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter: return "Enter";
    case GDK_KEY_BackSpace: return "Backspace";
    case GDK_KEY_Delete: return "Delete";
    case GDK_KEY_Home: return "Home";
    case GDK_KEY_End: return "End";
    case GDK_KEY_Page_Up: return "PageUp";
    case GDK_KEY_Page_Down: return "PageDown";
    case GDK_KEY_plus:
    case GDK_KEY_KP_Add: return "Plus";
    case GDK_KEY_minus:
    case GDK_KEY_KP_Subtract: return "Minus";
    case GDK_KEY_equal: return "=";
    case GDK_KEY_comma: return ",";
    case GDK_KEY_bracketleft: return "[";
    case GDK_KEY_bracketright: return "]";
    default: break;
    }
    if (keyval >= GDK_KEY_F1 && keyval <= GDK_KEY_F12) {
        char buf[8];
        std::snprintf(buf, sizeof(buf), "F%u", static_cast<unsigned>(keyval - GDK_KEY_F1 + 1));
        return buf;
    }
    gunichar ch = gdk_keyval_to_unicode(gdk_keyval_to_lower(keyval));
    if (ch >= 0x21 && ch <= 0x7E) {
        char c = static_cast<char>(ch);
        if (c >= 'a' && c <= 'z')
            c = static_cast<char>(c - 'a' + 'A');
        return std::string(1, c);
    }
    return std::string();
}

class WebKitGtkEngine : public BrowserEngine {
public:
    explicit WebKitGtkEngine(const EngineOptions& options)
        : options_(options)
    {
        ensureGtkInitialized();

        // Profile: persistent directory or ephemeral (private browsing).
        if (options_.privateMode) {
            context_ = webkit_web_context_new_ephemeral();
        } else if (!options_.dataDirectory.empty()) {
            std::string websiteData = util::pathJoin(options_.dataDirectory, "webkit-data");
            std::string cacheDir = util::pathJoin(websiteData, "cache");
            util::ensureDir(websiteData);
            util::ensureDir(cacheDir);
            WebKitWebsiteDataManager* manager = webkit_website_data_manager_new(
                "base-data-directory", websiteData.c_str(),
                "base-cache-directory", cacheDir.c_str(),
                nullptr);
            context_ = webkit_web_context_new_with_website_data_manager(manager);
            g_object_unref(manager);
        } else {
            context_ = webkit_web_context_new();
        }
        webkit_website_data_manager_set_itp_enabled(webkit_web_context_get_website_data_manager(context_), options_.blockCrossSiteTracking ? TRUE : FALSE);
        std::string faviconDir = util::pathJoin(options_.dataDirectory.empty() ? util::getEnv("TMPDIR") : options_.dataDirectory, "favicons");
        if (faviconDir.rfind("favicons", 0) == 0)
            faviconDir = util::pathJoin(util::getEnv("TMPDIR").empty() ? "/tmp" : util::getEnv("TMPDIR"), "webkit-browser-favicons");
        util::ensureDir(faviconDir);
        webkit_web_context_set_favicon_database_directory(context_, faviconDir.c_str());

        // Custom schemes used by the start page, extension pages and host-provided schemes.
        WebKitSecurityManager* security = webkit_web_context_get_security_manager(context_);
        webkit_web_context_register_uri_scheme(context_, "safari-ext", &WebKitGtkEngine::uriSchemeRequested, this, nullptr);
        webkit_web_context_register_uri_scheme(context_, "safari-start", &WebKitGtkEngine::uriSchemeRequested, this, nullptr);
        webkit_security_manager_register_uri_scheme_as_secure(security, "safari-ext");
        webkit_security_manager_register_uri_scheme_as_cors_enabled(security, "safari-ext");
        webkit_security_manager_register_uri_scheme_as_secure(security, "safari-start");
        webkit_security_manager_register_uri_scheme_as_cors_enabled(security, "safari-start");

        // Settings
        settings_ = webkit_settings_new();
        webkit_settings_set_enable_javascript(settings_, options_.javaScript ? TRUE : FALSE);
        webkit_settings_set_enable_developer_extras(settings_, options_.developerExtras ? TRUE : FALSE);
        webkit_settings_set_enable_back_forward_navigation_gestures(settings_, TRUE);
        webkit_settings_set_enable_smooth_scrolling(settings_, TRUE);
        webkit_settings_set_javascript_can_access_clipboard(settings_, FALSE);
        webkit_settings_set_javascript_can_open_windows_automatically(settings_, options_.blockPopups ? FALSE : TRUE);
        webkit_settings_set_enable_media(settings_, TRUE);
        webkit_settings_set_enable_webaudio(settings_, TRUE);
        webkit_settings_set_enable_webgl(settings_, TRUE);
        webkit_settings_set_enable_fullscreen(settings_, TRUE);
        webkit_settings_set_allow_file_access_from_file_urls(settings_, TRUE);
        if (!options_.userAgent.empty())
            webkit_settings_set_user_agent(settings_, options_.userAgent.c_str());
        else
            webkit_settings_set_user_agent(settings_, nullptr);
#if WEBKIT_CHECK_VERSION(2, 30, 0)
        webkit_website_data_manager_set_itp_enabled(webkit_web_context_get_website_data_manager(context_),
            options_.blockCrossSiteTracking ? TRUE : FALSE);
#endif

        // User content manager: script message handler for the extension runtime.
        ucm_ = webkit_user_content_manager_new();
        webkit_user_content_manager_register_script_message_handler(ucm_, "safariExt");
        g_signal_connect(ucm_, "script-message-received::safariExt", G_CALLBACK(&WebKitGtkEngine::scriptMessageReceived), this);

        g_signal_connect(context_, "download-started", G_CALLBACK(&WebKitGtkEngine::downloadStarted), this);

        webView_ = WEBKIT_WEB_VIEW(g_object_new(WEBKIT_TYPE_WEB_VIEW,
            "web-context", context_,
            "user-content-manager", ucm_,
            "settings", settings_,
            nullptr));
        g_object_ref_sink(webView_);

        g_signal_connect(webView_, "load-changed", G_CALLBACK(&WebKitGtkEngine::loadChanged), this);
        g_signal_connect(webView_, "load-failed", G_CALLBACK(&WebKitGtkEngine::loadFailed), this);
        g_signal_connect(webView_, "decide-policy", G_CALLBACK(&WebKitGtkEngine::decidePolicy), this);
        g_signal_connect(webView_, "create", G_CALLBACK(&WebKitGtkEngine::createWebView), this);
        g_signal_connect(webView_, "script-dialog", G_CALLBACK(&WebKitGtkEngine::scriptDialog), this);
        g_signal_connect(webView_, "mouse-target-changed", G_CALLBACK(&WebKitGtkEngine::mouseTargetChanged), this);
        g_signal_connect(webView_, "permission-request", G_CALLBACK(&WebKitGtkEngine::permissionRequested), this);
        g_signal_connect(webView_, "web-process-terminated", G_CALLBACK(&WebKitGtkEngine::webProcessTerminated), this);
        g_signal_connect(webView_, "notify::uri", G_CALLBACK(&WebKitGtkEngine::uriChanged), this);
        g_signal_connect(webView_, "notify::title", G_CALLBACK(&WebKitGtkEngine::titleChanged), this);
        g_signal_connect(webView_, "notify::estimated-load-progress", G_CALLBACK(&WebKitGtkEngine::progressChanged), this);
        g_signal_connect(webView_, "notify::is-loading", G_CALLBACK(&WebKitGtkEngine::loadingChanged), this);

        // Realize an (unmapped) toplevel so hidden views (extension backgrounds, background tabs)
        // still run their web process. attachTo() reparents this window into the browser UI.
        ensureWindow();

        if (!options_.contentBlockerJson.empty() && options_.contentBlockerJson != "[]")
            installContentBlocker(options_.contentBlockerJson);
    }

    ~WebKitGtkEngine() override
    {
        alive_->store(false);
        callbacks_ = {};
        // Order matters: destroy the GTK toplevel (and with it the web view) before dropping the
        // objects the view still references (content filter store, context, settings).
        for (auto& item : downloads_)
            webkit_download_cancel(item.second.download);
        downloads_.clear();
        if (window_) {
            gtk_widget_destroy(window_);
            window_ = nullptr;
        }
        if (webView_) {
            g_object_unref(webView_);
            webView_ = nullptr;
        }
        if (docStartScript_) {
            g_object_unref(docStartScript_);
            docStartScript_ = nullptr;
        }
        if (ucm_) {
            g_object_unref(ucm_);
            ucm_ = nullptr;
        }
        if (settings_) {
            g_object_unref(settings_);
            settings_ = nullptr;
        }
        if (filterStore_) {
            g_object_unref(filterStore_);
            filterStore_ = nullptr;
        }
        if (context_) {
            g_object_unref(context_);
            context_ = nullptr;
        }
    }

    void setCallbacks(EngineCallbacks callbacks) override { callbacks_ = std::move(callbacks); }

    void ensureWindow()
    {
        if (window_)
            return;
        window_ = gtk_window_new(GTK_WINDOW_TOPLEVEL);
        gtk_window_set_decorated(GTK_WINDOW(window_), FALSE);
        gtk_window_set_skip_taskbar_hint(GTK_WINDOW(window_), TRUE);
        gtk_window_set_skip_pager_hint(GTK_WINDOW(window_), TRUE);
        gtk_window_set_default_size(GTK_WINDOW(window_), 800, 600);
        gtk_container_add(GTK_CONTAINER(window_), GTK_WIDGET(webView_));
        gtk_widget_realize(window_);
        gtk_widget_realize(GTK_WIDGET(webView_));
    }

    void attachTo(NativeHandle parent) override
    {
        ensureWindow();
        if (!parent.isValid())
            return;
        GdkWindow* gdkWindow = gtk_widget_get_window(window_);
        if (!gdkWindow)
            return;
        Display* display = GDK_DISPLAY_XDISPLAY(gdk_window_get_display(gdkWindow));
        XID xid = GDK_WINDOW_XID(gdkWindow);
        XReparentWindow(display, xid, static_cast<Window>(reinterpret_cast<uintptr_t>(parent.value)), 0, 0);
        XSync(display, False);
        g_signal_connect(window_, "key-press-event", G_CALLBACK(&WebKitGtkEngine::windowKeyPress), this);
        g_signal_connect(window_, "button-press-event", G_CALLBACK(&WebKitGtkEngine::windowButtonPress), this);
        attached_ = true;
        if (visible_)
            gtk_widget_show_all(window_);
    }

    void setBounds(int x, int y, int width, int height) override
    {
        (void)x;
        (void)y;
        if (!window_ || width <= 0 || height <= 0)
            return;
        gtk_window_resize(GTK_WINDOW(window_), width, height);
    }

    void setVisible(bool visible) override
    {
        visible_ = visible;
        if (!window_ || !attached_)
            return;
        if (visible)
            gtk_widget_show_all(window_);
        else
            gtk_widget_hide(window_);
    }

    void setFocus() override
    {
        // X input focus goes to the embedded GTK window so keys reach the page; Qt chrome widgets
        // take the X focus back through QApplication::focusChanged (see MainWindow).
        if (attached_ && window_) {
            if (GdkWindow* gdkWindow = gtk_widget_get_window(window_)) {
                Display* display = GDK_DISPLAY_XDISPLAY(gdk_window_get_display(gdkWindow));
                XSetInputFocus(display, GDK_WINDOW_XID(gdkWindow), RevertToParent, CurrentTime);
                XFlush(display);
            }
        }
        gtk_widget_grab_focus(GTK_WIDGET(webView_));
    }

    void loadUrl(const std::string& url) override
    {
        if (contentFilterPending_) {
            // The first navigation waits until the native content filter is compiled so the
            // very first page load is already filtered.
            pendingUrl_ = url;
            hasPendingUrl_ = true;
            hasPendingHtml_ = false;
            pendingHtml_.clear();
            pendingHtmlBase_.clear();
            return;
        }
        webkit_web_view_load_uri(webView_, url.c_str());
    }
    void loadHtml(const std::string& html, const std::string& baseUrl) override
    {
        if (contentFilterPending_) {
            pendingHtml_ = html;
            pendingHtmlBase_ = baseUrl;
            hasPendingHtml_ = true;
            hasPendingUrl_ = false;
            pendingUrl_.clear();
            return;
        }
        webkit_web_view_load_html(webView_, html.c_str(), baseUrl.empty() ? nullptr : baseUrl.c_str());
    }
    void reload() override
    {
        if (!contentFilterPending_)
            webkit_web_view_reload(webView_);
    }
    void reloadIgnoringCache() override
    {
        if (!contentFilterPending_)
            webkit_web_view_reload_bypass_cache(webView_);
    }
    void stopLoading() override
    {
        hasPendingUrl_ = false;
        hasPendingHtml_ = false;
        pendingUrl_.clear();
        pendingHtml_.clear();
        webkit_web_view_stop_loading(webView_);
    }
    void goBack() override { webkit_web_view_go_back(webView_); }
    void goForward() override { webkit_web_view_go_forward(webView_); }
    bool canGoBack() const override { return webkit_web_view_can_go_back(webView_) == TRUE; }
    bool canGoForward() const override { return webkit_web_view_can_go_forward(webView_) == TRUE; }
    std::string url() const override
    {
        const gchar* uri = webkit_web_view_get_uri(webView_);
        return uri ? std::string(uri) : std::string();
    }
    std::string title() const override
    {
        const gchar* title = webkit_web_view_get_title(webView_);
        return title ? std::string(title) : std::string();
    }
    bool isLoading() const override { return webkit_web_view_is_loading(webView_) == TRUE; }
    double estimatedProgress() const override { return webkit_web_view_get_estimated_load_progress(webView_); }
    std::string userAgent() const override
    {
        const gchar* ua = webkit_settings_get_user_agent(settings_);
        return ua ? std::string(ua) : std::string();
    }
    void setUserAgent(const std::string& userAgent) override
    {
        options_.userAgent = userAgent;
        // Passing NULL restores the default user agent of WebKitGTK.
        webkit_settings_set_user_agent(settings_, userAgent.empty() ? nullptr : userAgent.c_str());
    }
    void setJavaScriptEnabled(bool enabled) override
    {
        options_.javaScript = enabled;
        webkit_settings_set_enable_javascript(settings_, enabled ? TRUE : FALSE);
    }
    void setBlockPopups(bool block) override
    {
        options_.blockPopups = block;
        webkit_settings_set_javascript_can_open_windows_automatically(settings_, block ? FALSE : TRUE);
    }
    void setBlockCrossSiteTracking(bool block) override
    {
        options_.blockCrossSiteTracking = block;
#if WEBKIT_CHECK_VERSION(2, 30, 0)
        webkit_website_data_manager_set_itp_enabled(webkit_web_context_get_website_data_manager(context_), block ? TRUE : FALSE);
#else
        (void)block;
#endif
    }
    bool supportsNativeResponsiveness() const override { return true; }
    bool isResponsive() const override
    {
#if WEBKIT_CHECK_VERSION(2, 34, 0)
        return webView_ ? webkit_web_view_get_is_web_process_responsive(webView_) != FALSE : true;
#else
        return true;
#endif
    }
    void setZoom(double factor) override { webkit_web_view_set_zoom_level(webView_, factor); }
    double zoom() const override { return webkit_web_view_get_zoom_level(webView_); }

    void evaluateJavaScript(const std::string& script, std::function<void(const std::string&, const std::string&)> callback) override
    {
        auto* context = new JsCallbackContext { std::move(callback), alive_ };
        webkit_web_view_evaluate_javascript(webView_, script.c_str(), static_cast<gssize>(script.size()), nullptr, nullptr, nullptr,
            &WebKitGtkEngine::javaScriptFinished, context);
    }

    void setDocumentStartScript(const std::string& js) override
    {
        if (docStartScript_)
            webkit_user_content_manager_remove_script(ucm_, docStartScript_);
        docStartScript_ = nullptr;
        if (js.empty())
            return;
        WebKitUserScript* script = webkit_user_script_new(js.c_str(), WEBKIT_USER_CONTENT_INJECT_TOP_FRAME, WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START, nullptr, nullptr);
        webkit_user_content_manager_add_script(ucm_, script);
        webkit_user_script_unref(script);
        docStartScript_ = g_object_ref(script);
    }

    bool installContentBlocker(const std::string& rulesJson) override
    {
        if (rulesJson.empty() || rulesJson == "[]")
            return false;
        if (!filterStore_) {
            std::string storeDir = util::pathJoin(options_.dataDirectory.empty() ? "/tmp" : options_.dataDirectory, "content-filters");
            util::ensureDir(storeDir);
            filterStore_ = webkit_user_content_filter_store_new(storeDir.c_str());
        }
        contentFilterPending_ = true;
        uint64_t generation = ++filterGeneration_;
        GBytes* bytes = g_bytes_new(rulesJson.data(), rulesJson.size());
        auto* ctx = new FilterSaveContext { this, alive_, generation };
        webkit_user_content_filter_store_save(filterStore_, "safari-blocker", bytes, nullptr, &WebKitGtkEngine::filterSaved, ctx);
        g_bytes_unref(bytes);
        return true;
    }

    bool addCookies(const std::vector<ImportedCookie>& cookies) override
    {
        if (cookies.empty() || !context_)
            return false;
        WebKitCookieManager* manager = webkit_website_data_manager_get_cookie_manager(webkit_web_context_get_website_data_manager(context_));
        if (!manager)
            return false;
        long long now = static_cast<long long>(std::time(nullptr));
        std::size_t added = 0;
        for (const auto& item : cookies) {
            int maxAge = -1; // session cookie
            if (item.expiry > 0) {
                long long remaining = item.expiry - now;
                if (remaining <= 0)
                    continue; // already expired in Firefox
                maxAge = remaining > 2147483647LL ? 2147483647 : static_cast<int>(remaining);
            }
            SoupCookie* soupCookie = soup_cookie_new(item.name.c_str(), item.value.c_str(), item.domain.c_str(),
                item.path.empty() ? "/" : item.path.c_str(), maxAge);
            if (!soupCookie)
                continue;
            soup_cookie_set_secure(soupCookie, item.secure ? TRUE : FALSE);
            soup_cookie_set_http_only(soupCookie, item.httpOnly ? TRUE : FALSE);
            SoupSameSitePolicy policy = SOUP_SAME_SITE_POLICY_NONE;
            if (item.sameSite == 1)
                policy = SOUP_SAME_SITE_POLICY_LAX;
            else if (item.sameSite == 2)
                policy = SOUP_SAME_SITE_POLICY_STRICT;
            soup_cookie_set_same_site_policy(soupCookie, policy);
            webkit_cookie_manager_add_cookie(manager, soupCookie, nullptr, nullptr, nullptr);
            soup_cookie_free(soupCookie);
            ++added;
        }
        return added > 0;
    }

    std::string engineName() const override { return "WebKitGTK"; }

    // ---- signal handlers (public because they are called from C callbacks) --------

    void handleLoadChanged(WebKitLoadEvent event)
    {
        if (event == WEBKIT_LOAD_STARTED) {
            if (callbacks_.onLoadStarted)
                callbacks_.onLoadStarted();
            if (callbacks_.onLoadingChanged)
                callbacks_.onLoadingChanged(true);
        } else if (event == WEBKIT_LOAD_COMMITTED) {
            if (callbacks_.onUrlChanged)
                callbacks_.onUrlChanged(url());
            if (callbacks_.onNavigationStateChanged)
                callbacks_.onNavigationStateChanged(canGoBack(), canGoForward());
        } else if (event == WEBKIT_LOAD_FINISHED) {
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
    }

    gboolean handleLoadFailed(WebKitLoadEvent, const gchar* failingUri, GError* error)
    {
        if (callbacks_.onLoadingChanged)
            callbacks_.onLoadingChanged(false);
        if (callbacks_.onLoadFinished)
            callbacks_.onLoadFinished(false, error && error->message ? error->message : "Load failed");
        (void)failingUri;
        return TRUE; // keep the current view; the host shows the error in the status area
    }

    gboolean handleDecidePolicy(WebKitPolicyDecision* decision, WebKitPolicyDecisionType type)
    {
        if (type != WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION && type != WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION)
            return FALSE;
        WebKitNavigationAction* action = webkit_navigation_policy_decision_get_navigation_action(WEBKIT_NAVIGATION_POLICY_DECISION(decision));
        if (!action)
            return FALSE;
        WebKitURIRequest* request = webkit_navigation_action_get_request(action);
        const gchar* uri = request ? webkit_uri_request_get_uri(request) : nullptr;
        std::string target = uri ? uri : "";
        WebKitNavigationType navType = webkit_navigation_action_get_navigation_type(action);
        bool userGesture = navType == WEBKIT_NAVIGATION_TYPE_LINK_CLICKED || navType == WEBKIT_NAVIGATION_TYPE_FORM_SUBMITTED || navType == WEBKIT_NAVIGATION_TYPE_BACK_FORWARD || navType == WEBKIT_NAVIGATION_TYPE_RELOAD || navType == WEBKIT_NAVIGATION_TYPE_FORM_RESUBMITTED;
        if (type == WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION) {
            webkit_policy_decision_ignore(decision);
            // target="_blank" and window.open(): open a tab, or block when popups are disabled
            // and the script did not come from a user gesture.
            if (options_.blockPopups && !userGesture) {
                if (callbacks_.onPopupBlocked)
                    callbacks_.onPopupBlocked(target);
            } else if (callbacks_.onNewTabRequested) {
                callbacks_.onNewTabRequested(target, userGesture, true);
            }
            return TRUE;
        }
        bool allow = true;
        if (callbacks_.onNavigationPolicy)
            allow = callbacks_.onNavigationPolicy(target, true, userGesture);
        if (allow)
            webkit_policy_decision_use(decision);
        else
            webkit_policy_decision_ignore(decision);
        return TRUE;
    }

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

    gboolean handleScriptDialog(WebKitScriptDialog* dialog)
    {
        if (!callbacks_.onScriptDialog)
            return FALSE;
        WebKitScriptDialogType type = webkit_script_dialog_get_dialog_type(dialog);
        ScriptDialogRequest request;
        request.type = static_cast<ScriptDialogType>(static_cast<int>(type));
        const gchar* message = webkit_script_dialog_get_message(dialog);
        request.message = message ? message : "";
        request.url = url();
        if (type == WEBKIT_SCRIPT_DIALOG_PROMPT) {
            const gchar* defaultText = webkit_script_dialog_prompt_get_default_text(dialog);
            request.defaultText = defaultText ? defaultText : "";
        }
        bool accepted = false;
        std::string response = request.defaultText;
        if (!callbacks_.onScriptDialog(request, accepted, response))
            return FALSE;
        if (type == WEBKIT_SCRIPT_DIALOG_CONFIRM || type == WEBKIT_SCRIPT_DIALOG_BEFORE_UNLOAD_CONFIRM)
            webkit_script_dialog_confirm_set_confirmed(dialog, accepted ? TRUE : FALSE);
        else if (type == WEBKIT_SCRIPT_DIALOG_PROMPT)
            webkit_script_dialog_prompt_set_text(dialog, response.c_str());
        return TRUE;
    }

    void handleDownloadStarted(WebKitDownload* download)
    {
        WebKitURIRequest* request = webkit_download_get_request(download);
        const gchar* requestUri = request ? webkit_uri_request_get_uri(request) : nullptr;
        std::string downloadUrl = requestUri ? requestUri : "";
        std::string suggested = "download";
        if (const gchar* dest = webkit_download_get_destination(download)) {
            std::string name = util::baseName(dest);
            if (!name.empty())
                suggested = name;
        } else if (WebKitURIResponse* response = webkit_download_get_response(download)) {
            const gchar* responseUri = webkit_uri_response_get_uri(response);
            if (responseUri) {
                std::string name = util::baseName(std::string(responseUri).substr(0, std::string(responseUri).find('?')));
                if (!name.empty())
                    suggested = name;
            }
        }
        suggested = util::sanitizeFilename(suggested == "download" ? (hostFromUrl(downloadUrl).empty() ? "download" : hostFromUrl(downloadUrl)) : suggested);
        std::string destination;
        if (callbacks_.onDownloadRequested)
            destination = callbacks_.onDownloadRequested(downloadUrl, suggested, "");
        if (destination.empty()) {
            webkit_download_cancel(download);
            return;
        }
        webkit_download_set_allow_overwrite(download, TRUE);
        webkit_download_set_destination(download, destination.c_str());
        DownloadState state;
        state.download = download;
        state.url = downloadUrl;
        state.path = destination;
        downloads_[download] = state;
        g_signal_connect(download, "received-data", G_CALLBACK(&WebKitGtkEngine::downloadReceivedData), this);
        g_signal_connect(download, "finished", G_CALLBACK(&WebKitGtkEngine::downloadFinished), this);
        g_signal_connect(download, "failed", G_CALLBACK(&WebKitGtkEngine::downloadFailed), this);
    }

    void handleDownloadProgress(WebKitDownload* download, bool finished, bool ok, const std::string& error)
    {
        auto it = downloads_.find(download);
        if (it == downloads_.end())
            return;
        long long received = static_cast<long long>(webkit_download_get_received_data_length(download));
        long long total = -1;
        if (WebKitURIResponse* response = webkit_download_get_response(download)) {
            guint64 length = webkit_uri_response_get_content_length(response);
            if (length > 0)
                total = static_cast<long long>(length);
        }
        if (callbacks_.onDownloadProgress)
            callbacks_.onDownloadProgress(it->second.url, it->second.path, received, total, finished, ok, error);
        if (finished)
            downloads_.erase(it);
    }

    void handleScriptMessage(WebKitJavascriptResult* result)
    {
        JSCValue* value = webkit_javascript_result_get_js_value(result);
        if (!jsc_value_is_string(value))
            return;
        gchar* text = jsc_value_to_string(value);
        std::string message = text ? text : "";
        g_free(text);
        if (!callbacks_.onScriptMessage || message.empty())
            return;
        std::string reply = callbacks_.onScriptMessage(message, false);
        if (reply.empty())
            return;
        // Asynchronous transport: deliver the response to the context that asked for it.
        Json envelope = Json::parse(message);
        std::string contextId = envelope.getString("ctx");
        if (contextId.empty())
            return;
        std::string js = "window.__safariExtDeliver && window.__safariExtDeliver(" + util::jsString(contextId) + ",JSON.parse(" + util::jsString(reply) + "));";
        evaluateJavaScript(js, nullptr);
    }

    gboolean handleKeyPress(GdkEventKey* event)
    {
        if (!callbacks_.onKeyEvent)
            return FALSE;
        GdkModifierType mods = static_cast<GdkModifierType>(event->state & gtk_accelerator_get_default_mod_mask());
        bool ctrl = (mods & GDK_CONTROL_MASK) != 0;
        bool alt = (mods & GDK_MOD1_MASK) != 0;
        bool shift = (mods & GDK_SHIFT_MASK) != 0;
        bool meta = (mods & (GDK_SUPER_MASK | GDK_META_MASK)) != 0;
        std::string token = keyTokenFromKeyval(event->keyval);
        // Ctrl+Shift+= and Ctrl+Shift+- are the shifted forms of zoom in / zoom out.
        if (shift && event->keyval == GDK_KEY_plus)
            token = "=";
        if (token.empty())
            return FALSE;
        std::string spec = portableEventSpec(token, ctrl, alt, shift, meta, false);
        if (spec.empty())
            return FALSE;
        std::string text;
        if (!ctrl && !alt && !meta) {
            gunichar ch = gdk_keyval_to_unicode(event->keyval);
            if (ch >= 0x20 && ch != 0x7f) {
                char buffer[8];
                gint length = g_unichar_to_utf8(ch, buffer);
                text.assign(buffer, static_cast<std::size_t>(length));
            }
        }
        return callbacks_.onKeyEvent(spec, text) ? TRUE : FALSE;
    }

    void handleMouseTarget(WebKitHitTestResult* hit)
    {
        if (!callbacks_.onHoverLink)
            return;
        if (hit && webkit_hit_test_result_context_is_link(hit)) {
            const gchar* uri = webkit_hit_test_result_get_link_uri(hit);
            callbacks_.onHoverLink(uri ? uri : "");
        } else {
            callbacks_.onHoverLink("");
        }
    }

    gboolean handlePermissionRequest(WebKitPermissionRequest* request)
    {
        // Pages never get camera, microphone, geolocation or notifications without a UI prompt.
        webkit_permission_request_deny(request);
        return TRUE;
    }

    void handleProcessTerminated(WebKitWebProcessTerminationReason reason)
    {
        if (callbacks_.onProcessTerminated) {
            const char* text = "Web content process terminated";
            if (reason == WEBKIT_WEB_PROCESS_CRASHED)
                text = "Web content process crashed";
            else if (reason == WEBKIT_WEB_PROCESS_EXCEEDED_MEMORY_LIMIT)
                text = "Web content process ran out of memory";
            callbacks_.onProcessTerminated(text);
        }
    }

    void handleFilterSaved(WebKitUserContentFilter* filter, GError* error, uint64_t generation)
    {
        if (generation != filterGeneration_)
            return; // superseded by a newer compile
        contentFilterPending_ = false;
        if (!error && filter) {
            webkit_user_content_manager_remove_all_filters(ucm_);
            webkit_user_content_manager_add_filter(ucm_, filter);
            filterInstalled_ = true;
        }
        flushPendingLoad();
    }

    void flushPendingLoad()
    {
        if (contentFilterPending_)
            return;
        if (hasPendingUrl_) {
            std::string url = pendingUrl_;
            pendingUrl_.clear();
            hasPendingUrl_ = false;
            webkit_web_view_load_uri(webView_, url.c_str());
        } else if (hasPendingHtml_) {
            std::string html = pendingHtml_;
            std::string base = pendingHtmlBase_;
            pendingHtml_.clear();
            pendingHtmlBase_.clear();
            hasPendingHtml_ = false;
            webkit_web_view_load_html(webView_, html.c_str(), base.empty() ? nullptr : base.c_str());
        }
    }

    bool filterInstalled() const { return filterInstalled_; }

private:
    struct JsCallbackContext {
        std::function<void(const std::string&, const std::string&)> callback;
        std::shared_ptr<std::atomic<bool>> alive;
    };
    struct FilterSaveContext {
        WebKitGtkEngine* engine;
        std::shared_ptr<std::atomic<bool>> alive;
        uint64_t generation;
    };
    struct DownloadState {
        WebKitDownload* download = nullptr;
        std::string url;
        std::string path;
    };

    void requestFavicon()
    {
        if (std::getenv("WB_NO_FAVICON"))
            return;
        std::string pageUrl = url();
        if (pageUrl.empty() || !callbacks_.onFaviconChanged)
            return;
        if (!isHttpsUrl(pageUrl) && !isHttpUrl(pageUrl))
            return;
        std::string faviconDir = util::pathJoin(options_.dataDirectory.empty() ? "/tmp" : options_.dataDirectory, "favicon-cache");
        util::ensureDir(faviconDir);
        std::string targetPath = util::pathJoin(faviconDir, util::fnv1aHex(originFromUrl(pageUrl)) + ".png");
        WebKitFaviconDatabase* database = webkit_web_context_get_favicon_database(context_);
        auto* ctx = new FaviconContext { this, alive_, pageUrl, targetPath };
        webkit_favicon_database_get_favicon(database, pageUrl.c_str(), nullptr, &WebKitGtkEngine::faviconReady, ctx);
    }

    static void faviconReady(GObject* source, GAsyncResult* result, gpointer data)
    {
        auto* ctx = static_cast<FaviconContext*>(data);
        GError* error = nullptr;
        cairo_surface_t* surface = webkit_favicon_database_get_favicon_finish(WEBKIT_FAVICON_DATABASE(source), result, &error);
        if (!error && surface) {
            cairo_surface_write_to_png(surface, ctx->path.c_str());
            cairo_surface_destroy(surface);
            if ((!ctx->alive || ctx->alive->load()) && ctx->engine->callbacks_.onFaviconChanged)
                ctx->engine->callbacks_.onFaviconChanged(ctx->path);
        }
        if (error)
            g_error_free(error);
        delete ctx;
    }

    static void javaScriptFinished(GObject* source, GAsyncResult* result, gpointer data)
    {
        auto* ctx = static_cast<JsCallbackContext*>(data);
        GError* error = nullptr;
        JSCValue* value = webkit_web_view_evaluate_javascript_finish(WEBKIT_WEB_VIEW(source), result, &error);
        const bool alive = !ctx->alive || ctx->alive->load();
        if (alive && ctx->callback) {
            if (error) {
                ctx->callback(std::string(), error->message ? error->message : "JavaScript error");
            } else if (!value || jsc_value_is_undefined(value) || jsc_value_is_null(value)) {
                ctx->callback(std::string(), std::string());
            } else {
                gchar* text = jsc_value_to_string(value);
                ctx->callback(text ? std::string(text) : std::string(), std::string());
                g_free(text);
            }
        }
        if (value)
            g_object_unref(value);
        if (error)
            g_error_free(error);
        delete ctx;
    }

    static void loadChanged(WebKitWebView*, WebKitLoadEvent event, gpointer data)
    {
        static_cast<WebKitGtkEngine*>(data)->handleLoadChanged(event);
    }
    static gboolean loadFailed(WebKitWebView*, WebKitLoadEvent event, const gchar* uri, GError* error, gpointer data)
    {
        return static_cast<WebKitGtkEngine*>(data)->handleLoadFailed(event, uri, error);
    }
    static gboolean decidePolicy(WebKitWebView*, WebKitPolicyDecision* decision, WebKitPolicyDecisionType type, gpointer data)
    {
        return static_cast<WebKitGtkEngine*>(data)->handleDecidePolicy(decision, type);
    }
    static WebKitWebView* createWebView(WebKitWebView*, WebKitNavigationAction* action, gpointer data)
    {
        auto* self = static_cast<WebKitGtkEngine*>(data);
        std::string target;
        if (action) {
            if (WebKitURIRequest* request = webkit_navigation_action_get_request(action)) {
                const gchar* uri = webkit_uri_request_get_uri(request);
                if (uri)
                    target = uri;
            }
        }
        WebKitNavigationType navType = action ? webkit_navigation_action_get_navigation_type(action) : WEBKIT_NAVIGATION_TYPE_OTHER;
        bool userGesture = navType == WEBKIT_NAVIGATION_TYPE_LINK_CLICKED || navType == WEBKIT_NAVIGATION_TYPE_FORM_SUBMITTED;
        // New windows become tabs in this browser; the host opens them through onNewTabRequested
        // (decide-policy ignores the new-window action, so nothing loads inside this view).
        self->handleNewWindowRequested(target, userGesture);
        return nullptr;
    }
    static gboolean scriptDialog(WebKitWebView*, WebKitScriptDialog* dialog, gpointer data)
    {
        return static_cast<WebKitGtkEngine*>(data)->handleScriptDialog(dialog);
    }
    static void downloadStarted(WebKitWebContext*, WebKitDownload* download, gpointer data)
    {
        static_cast<WebKitGtkEngine*>(data)->handleDownloadStarted(download);
    }
    static void downloadReceivedData(WebKitDownload* download, guint64, gpointer data)
    {
        static_cast<WebKitGtkEngine*>(data)->handleDownloadProgress(download, false, true, std::string());
    }
    static void downloadFinished(WebKitDownload* download, gpointer data)
    {
        GError* error = nullptr;
        // "finished" fires for success; a failed download emits "failed" first and is handled there.
        auto* self = static_cast<WebKitGtkEngine*>(data);
        auto it = self->downloads_.find(download);
        if (it == self->downloads_.end())
            return;
        if (g_object_get_data(G_OBJECT(download), "safari-download-failed"))
            return;
        self->handleDownloadProgress(download, true, true, std::string());
        if (error)
            g_error_free(error);
    }
    static void downloadFailed(WebKitDownload* download, GError* error, gpointer data)
    {
        g_object_set_data(G_OBJECT(download), "safari-download-failed", GINT_TO_POINTER(1));
        static_cast<WebKitGtkEngine*>(data)->handleDownloadProgress(download, true, false, error && error->message ? error->message : "Download failed");
    }
    static gboolean windowKeyPress(GtkWidget*, GdkEventKey* event, gpointer data)
    {
        return static_cast<WebKitGtkEngine*>(data)->handleKeyPress(event);
    }
    static gboolean windowButtonPress(GtkWidget*, GdkEventButton*, gpointer data)
    {
        // A click inside the page returns keyboard focus to the page even if a Qt chrome field had it.
        WebKitGtkEngine* engine = static_cast<WebKitGtkEngine*>(data);
        engine->setFocus();
        if (engine->callbacks_.onPageFocused)
            engine->callbacks_.onPageFocused();
        return FALSE;
    }
    static void mouseTargetChanged(WebKitWebView*, WebKitHitTestResult* hit, guint, gpointer data)
    {
        static_cast<WebKitGtkEngine*>(data)->handleMouseTarget(hit);
    }
    static gboolean permissionRequested(WebKitWebView*, WebKitPermissionRequest* request, gpointer data)
    {
        return static_cast<WebKitGtkEngine*>(data)->handlePermissionRequest(request);
    }
    static void webProcessTerminated(WebKitWebView*, WebKitWebProcessTerminationReason reason, gpointer data)
    {
        static_cast<WebKitGtkEngine*>(data)->handleProcessTerminated(reason);
    }
    static void uriChanged(GObject* object, GParamSpec*, gpointer data)
    {
        auto* self = static_cast<WebKitGtkEngine*>(data);
        const gchar* uri = webkit_web_view_get_uri(WEBKIT_WEB_VIEW(object));
        if (self->callbacks_.onUrlChanged)
            self->callbacks_.onUrlChanged(uri ? uri : "");
    }
    static void titleChanged(GObject* object, GParamSpec*, gpointer data)
    {
        auto* self = static_cast<WebKitGtkEngine*>(data);
        const gchar* title = webkit_web_view_get_title(WEBKIT_WEB_VIEW(object));
        if (self->callbacks_.onTitleChanged)
            self->callbacks_.onTitleChanged(title ? title : "");
    }
    static void progressChanged(GObject* object, GParamSpec*, gpointer data)
    {
        auto* self = static_cast<WebKitGtkEngine*>(data);
        if (self->callbacks_.onProgress)
            self->callbacks_.onProgress(webkit_web_view_get_estimated_load_progress(WEBKIT_WEB_VIEW(object)));
    }
    static void loadingChanged(GObject* object, GParamSpec*, gpointer data)
    {
        auto* self = static_cast<WebKitGtkEngine*>(data);
        if (self->callbacks_.onLoadingChanged)
            self->callbacks_.onLoadingChanged(webkit_web_view_is_loading(WEBKIT_WEB_VIEW(object)) == TRUE);
    }
    static void scriptMessageReceived(WebKitUserContentManager*, WebKitJavascriptResult* result, gpointer data)
    {
        static_cast<WebKitGtkEngine*>(data)->handleScriptMessage(result);
    }
    static void filterSaved(GObject* source, GAsyncResult* result, gpointer data)
    {
        auto* ctx = static_cast<FilterSaveContext*>(data);
        if (!ctx->alive || !ctx->alive->load()) {
            delete ctx;
            return;
        }
        GError* error = nullptr;
        WebKitUserContentFilter* filter = webkit_user_content_filter_store_save_finish(WEBKIT_USER_CONTENT_FILTER_STORE(source), result, &error);
        if (std::getenv("WB_DEBUG"))
            fprintf(stderr, "[filter] filter=%p error=%s\n", (void*)filter, error && error->message ? error->message : "(none)");
        ctx->engine->handleFilterSaved(filter, error, ctx->generation);
        if (error)
            g_error_free(error);
        delete ctx;
    }
    static void uriSchemeRequested(WebKitURISchemeRequest* request, gpointer data)
    {
        auto* self = static_cast<WebKitGtkEngine*>(data);
        const gchar* uri = webkit_uri_scheme_request_get_uri(request);
        std::string mime;
        std::string body;
        bool found = self->callbacks_.onSchemeRequest && self->callbacks_.onSchemeRequest(uri ? uri : "", mime, body);
        if (!found) {
            GError* error = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "Not found");
            webkit_uri_scheme_request_finish_error(request, error);
            g_error_free(error);
            return;
        }
        GInputStream* stream = g_memory_input_stream_new_from_data(g_memdup2(body.data(), body.size()), static_cast<gssize>(body.size()), g_free);
        WebKitURISchemeResponse* response = webkit_uri_scheme_response_new(stream, static_cast<gint64>(body.size()));
        webkit_uri_scheme_response_set_content_type(response, mime.empty() ? "application/octet-stream" : mime.c_str());
        webkit_uri_scheme_request_finish_with_response(request, response);
        g_object_unref(response);
        g_object_unref(stream);
    }

    struct FaviconContext {
        WebKitGtkEngine* engine;
        std::shared_ptr<std::atomic<bool>> alive;
        std::string pageUrl;
        std::string path;
    };

    EngineOptions options_;
    EngineCallbacks callbacks_;
    WebKitWebContext* context_ = nullptr;
    WebKitUserContentManager* ucm_ = nullptr;
    WebKitSettings* settings_ = nullptr;
    WebKitWebView* webView_ = nullptr;
    GtkWidget* window_ = nullptr;
    WebKitUserScript* docStartScript_ = nullptr;
    WebKitUserContentFilterStore* filterStore_ = nullptr;
    bool filterInstalled_ = false;
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
    uint64_t filterGeneration_ = 0;
    bool contentFilterPending_ = false;
    bool hasPendingUrl_ = false;
    bool hasPendingHtml_ = false;
    std::string pendingUrl_;
    std::string pendingHtml_;
    std::string pendingHtmlBase_;
    bool attached_ = false;
    bool visible_ = true;
    std::map<WebKitDownload*, DownloadState> downloads_;
};

} // namespace

void linuxPumpGtkEvents()
{
    // Let GLib dispatch GTK/WebKit events without starving Qt: drain at most a bounded number
    // of iterations per call.
    for (int i = 0; i < 400 && g_main_context_pending(nullptr); ++i)
        g_main_context_iteration(nullptr, FALSE);
}

std::unique_ptr<BrowserEngine> createBrowserEngine(const EngineOptions& options)
{
    return std::make_unique<WebKitGtkEngine>(options);
}

} // namespace browser

#endif // !__APPLE__
#endif // !_WIN32
