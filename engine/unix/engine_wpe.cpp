// Unix-like engine: WPE WebKit 2.54 (wpe-webkit-2.0 + WPEPlatform 2.54) rendered into a plain
// GTK4 widget through WPEPlatformGTK (wpe-platform-gtk-1.0). There is no Qt and no WebKitGTK,
// and no X11 embedding: the host GTK window hands the engine a GtkBox container and the engine
// appends the WPE view widget to it, sharing one WPE display and one network session per profile
// between all tabs.
#ifndef _WIN32
#ifndef __APPLE__

#include "browser/engine.hpp"
#include "browser/json.hpp"
#include "browser/shortcuts.hpp"
#include "browser/url.hpp"
#include "browser/util.hpp"

#include <jsc/jsc.h>
#include <wpe/webkit.h>
#include <wpe-view-gtk.h>
#include <wpe-display-gtk.h>
#include <wpe-toplevel-gtk.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>

namespace browser {

namespace {

// One WPE display and one network session per profile are shared by every tab. This keeps a
// single compositor connection, a single set of caches and one network process per profile
// instead of duplicating them per tab.
WPEDisplay* sharedWpeDisplay()
{
    static WPEDisplay* display = nullptr;
    static bool attempted = false;
    if (attempted)
        return display;
    attempted = true;
    display = wpe_display_gtk_new();
    if (!display) {
        std::fprintf(stderr, "gwb: could not create the WPE GTK display\n");
        return nullptr;
    }
    // Views are attached to a WPEToplevel created for the host browser window in attachTo().
    wpe_settings_set_boolean(wpe_display_get_settings(display), WPE_SETTING_CREATE_VIEWS_WITH_A_TOPLEVEL, FALSE,
        WPE_SETTINGS_SOURCE_APPLICATION, nullptr);
    GError* error = nullptr;
    if (!wpe_display_connect(display, &error)) {
        std::fprintf(stderr, "gwb: WPE display connection failed: %s\n", error && error->message ? error->message : "unknown error");
        g_clear_error(&error);
        g_object_unref(display);
        display = nullptr;
    }
    return display;
}

WebKitNetworkSession* sharedNetworkSession(const EngineOptions& options)
{
    static std::map<std::string, WebKitNetworkSession*> sessions;
    std::string key;
    if (options.privateMode) {
        key = std::string(1, '\x01') + "private";
    } else if (!options.dataDirectory.empty()) {
        key = options.dataDirectory;
    } else {
        key = std::string(1, '\x01') + "default";
    }
    auto it = sessions.find(key);
    if (it != sessions.end())
        return static_cast<WebKitNetworkSession*>(g_object_ref(it->second));

    WebKitNetworkSession* session = nullptr;
    if (options.privateMode || options.dataDirectory.empty()) {
        session = webkit_network_session_new_ephemeral();
    } else {
        std::string websiteData = util::pathJoin(options.dataDirectory, "webkit-data");
        std::string cacheDir = util::pathJoin(options.dataDirectory, "webkit-cache");
        util::ensureDir(websiteData);
        util::ensureDir(cacheDir);
        session = webkit_network_session_new(websiteData.c_str(), cacheDir.c_str());
    }
    if (!session)
        return nullptr;
    sessions.emplace(key, session);
    return static_cast<WebKitNetworkSession*>(g_object_ref(session));
}

class WpeEngine : public BrowserEngine {
public:
    explicit WpeEngine(const EngineOptions& options)
        : options_(options)
    {
        display_ = sharedWpeDisplay();
        if (!display_)
            throw std::runtime_error("WPE display is not available (is a graphical session running?)");

        session_ = sharedNetworkSession(options_);
        webkit_network_session_set_itp_enabled(session_, options_.blockCrossSiteTracking ? TRUE : FALSE);

        context_ = webkit_web_context_new();

        settings_ = webkit_settings_new();
        webkit_settings_set_enable_javascript(settings_, options_.javaScript ? TRUE : FALSE);
        webkit_settings_set_enable_developer_extras(settings_, options_.developerExtras ? TRUE : FALSE);
        webkit_settings_set_enable_smooth_scrolling(settings_, FALSE);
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

        ucm_ = webkit_user_content_manager_new();

        webView_ = WEBKIT_WEB_VIEW(g_object_new(WEBKIT_TYPE_WEB_VIEW,
            "display", display_,
            "web-context", context_,
            "network-session", session_,
            "settings", settings_,
            "user-content-manager", ucm_,
            nullptr));
        g_object_ref_sink(webView_);

        WPEView* wpeView = webkit_web_view_get_wpe_view(webView_);
        if (wpeView && WPE_IS_VIEW_GTK(wpeView)) {
            widget_ = wpe_view_gtk_get_widget(WPE_VIEW_GTK(wpeView));
            if (widget_) {
                // Keep our own reference so reparenting and teardown are deterministic.
                g_object_ref_sink(widget_);
                g_object_add_weak_pointer(G_OBJECT(widget_), reinterpret_cast<gpointer*>(&widget_));
                gtk_widget_set_hexpand(widget_, TRUE);
                gtk_widget_set_vexpand(widget_, TRUE);
                gtk_widget_set_focusable(widget_, TRUE);
            }
        }

        g_signal_connect(webView_, "load-changed", G_CALLBACK(&WpeEngine::loadChanged), this);
        g_signal_connect(webView_, "load-failed", G_CALLBACK(&WpeEngine::loadFailed), this);
        g_signal_connect(webView_, "decide-policy", G_CALLBACK(&WpeEngine::decidePolicy), this);
        g_signal_connect(webView_, "create", G_CALLBACK(&WpeEngine::createWebView), this);
        g_signal_connect(webView_, "script-dialog", G_CALLBACK(&WpeEngine::scriptDialog), this);
        g_signal_connect(webView_, "permission-request", G_CALLBACK(&WpeEngine::permissionRequested), this);
        g_signal_connect(webView_, "web-process-terminated", G_CALLBACK(&WpeEngine::webProcessTerminated), this);
        g_signal_connect(webView_, "notify::uri", G_CALLBACK(&WpeEngine::uriChanged), this);
        g_signal_connect(webView_, "notify::title", G_CALLBACK(&WpeEngine::titleChanged), this);
        g_signal_connect(webView_, "notify::estimated-load-progress", G_CALLBACK(&WpeEngine::progressChanged), this);
        g_signal_connect(webView_, "notify::is-loading", G_CALLBACK(&WpeEngine::loadingChanged), this);

        if (!options_.contentBlockerJson.empty() && options_.contentBlockerJson != "[]")
            installContentBlocker(options_.contentBlockerJson);
    }

    ~WpeEngine() override
    {
        alive_->store(false);
        callbacks_ = {};
        if (webView_) {
            WPEView* wpeView = webkit_web_view_get_wpe_view(webView_);
            if (wpeView && toplevel_)
                wpe_view_set_toplevel(wpeView, nullptr);
        }
        if (widget_) {
            g_object_remove_weak_pointer(G_OBJECT(widget_), reinterpret_cast<gpointer*>(&widget_));
            if (gtk_widget_get_parent(widget_))
                gtk_widget_unparent(widget_);
            g_object_unref(widget_);
            widget_ = nullptr;
        }
        if (toplevel_) {
            g_object_unref(toplevel_);
            toplevel_ = nullptr;
        }
        if (webView_) {
            g_object_unref(webView_);
            webView_ = nullptr;
        }
        if (docStartScript_) {
            webkit_user_script_unref(docStartScript_);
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
        if (session_) {
            g_object_unref(session_);
            session_ = nullptr;
        }
    }

    void setCallbacks(EngineCallbacks callbacks) override { callbacks_ = std::move(callbacks); }

    // parent.value is the GtkBox of the tab page. The WPE widget is appended to it and the WPE
    // toplevel is bound to the GtkWindow that contains the box (Firefox-style client-side window).
    void attachTo(NativeHandle parent) override
    {
        if (!widget_ || !parent.isValid())
            return;
        GtkWidget* container = GTK_WIDGET(parent.value);
        if (!GTK_IS_BOX(container)) {
            std::fprintf(stderr, "gwb: engine attachTo expects a GtkBox container\n");
            return;
        }
        if (gtk_widget_get_parent(widget_) != container) {
            if (gtk_widget_get_parent(widget_))
                gtk_widget_unparent(widget_);
            gtk_box_append(GTK_BOX(container), widget_);
        }
        attached_ = true;
        ensureToplevel();
        gtk_widget_set_visible(widget_, visible_ ? TRUE : FALSE);
    }

    void setBounds(int, int, int, int) override
    {
        // GTK allocation drives the WPE widget through the tab page container.
    }

    void setVisible(bool visible) override
    {
        visible_ = visible;
        if (widget_)
            gtk_widget_set_visible(widget_, visible ? TRUE : FALSE);
        if (visible)
            ensureToplevel();
    }

    void setFocus() override
    {
        ensureToplevel();
        if (widget_)
            gtk_widget_grab_focus(widget_);
    }

    void loadUrl(const std::string& url) override
    {
        if (contentFilterPending_) {
            pendingUrl_ = url;
            hasPendingUrl_ = true;
            hasPendingHtml_ = false;
            pendingHtml_.clear();
            pendingHtmlBase_.clear();
            return;
        }
        if (webView_)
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
        if (webView_)
            webkit_web_view_load_html(webView_, html.c_str(), baseUrl.empty() ? nullptr : baseUrl.c_str());
    }

    void reload() override
    {
        if (!contentFilterPending_ && webView_)
            webkit_web_view_reload(webView_);
    }

    void reloadIgnoringCache() override
    {
        if (!contentFilterPending_ && webView_)
            webkit_web_view_reload_bypass_cache(webView_);
    }

    void stopLoading() override
    {
        hasPendingUrl_ = false;
        hasPendingHtml_ = false;
        pendingUrl_.clear();
        pendingHtml_.clear();
        if (webView_)
            webkit_web_view_stop_loading(webView_);
    }

    void goBack() override
    {
        if (webView_)
            webkit_web_view_go_back(webView_);
    }
    void goForward() override
    {
        if (webView_)
            webkit_web_view_go_forward(webView_);
    }
    bool canGoBack() const override { return webView_ && webkit_web_view_can_go_back(webView_) == TRUE; }
    bool canGoForward() const override { return webView_ && webkit_web_view_can_go_forward(webView_) == TRUE; }
    std::string url() const override
    {
        if (!webView_)
            return std::string();
        const gchar* uri = webkit_web_view_get_uri(webView_);
        return uri ? std::string(uri) : std::string();
    }
    std::string title() const override
    {
        if (!webView_)
            return std::string();
        const gchar* title = webkit_web_view_get_title(webView_);
        return title ? std::string(title) : std::string();
    }
    bool isLoading() const override { return webView_ && webkit_web_view_is_loading(webView_) == TRUE; }
    double estimatedProgress() const override { return webView_ ? webkit_web_view_get_estimated_load_progress(webView_) : 0.0; }
    std::string userAgent() const override
    {
        if (!settings_)
            return std::string();
        const gchar* ua = webkit_settings_get_user_agent(settings_);
        return ua ? std::string(ua) : std::string();
    }
    void setUserAgent(const std::string& userAgent) override
    {
        options_.userAgent = userAgent;
        if (settings_)
            webkit_settings_set_user_agent(settings_, userAgent.empty() ? nullptr : userAgent.c_str());
    }
    void setJavaScriptEnabled(bool enabled) override
    {
        options_.javaScript = enabled;
        if (settings_)
            webkit_settings_set_enable_javascript(settings_, enabled ? TRUE : FALSE);
    }
    void setBlockPopups(bool block) override
    {
        options_.blockPopups = block;
        if (settings_)
            webkit_settings_set_javascript_can_open_windows_automatically(settings_, block ? FALSE : TRUE);
    }
    void setBlockCrossSiteTracking(bool block) override
    {
        options_.blockCrossSiteTracking = block;
        if (session_)
            webkit_network_session_set_itp_enabled(session_, block ? TRUE : FALSE);
    }
    bool supportsNativeResponsiveness() const override { return true; }
    bool isResponsive() const override
    {
        return webView_ ? webkit_web_view_get_is_web_process_responsive(webView_) != FALSE : true;
    }
    void setZoom(double factor) override
    {
        if (webView_)
            webkit_web_view_set_zoom_level(webView_, factor);
    }
    double zoom() const override { return webView_ ? webkit_web_view_get_zoom_level(webView_) : 1.0; }

    void evaluateJavaScript(const std::string& script, std::function<void(const std::string&, const std::string&)> callback) override
    {
        if (!webView_) {
            if (callback)
                callback(std::string(), "No web view");
            return;
        }
        auto* context = new JsCallbackContext { std::move(callback), alive_ };
        webkit_web_view_evaluate_javascript(webView_, script.c_str(), static_cast<gssize>(script.size()), nullptr, nullptr, nullptr,
            &WpeEngine::javaScriptFinished, context);
    }

    void setDocumentStartScript(const std::string& js) override
    {
        if (!ucm_)
            return;
        if (docStartScript_) {
            webkit_user_content_manager_remove_script(ucm_, docStartScript_);
            webkit_user_script_unref(docStartScript_);
            docStartScript_ = nullptr;
        }
        if (js.empty())
            return;
        WebKitUserScript* script = webkit_user_script_new(js.c_str(), WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
            WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START, nullptr, nullptr);
        webkit_user_content_manager_add_script(ucm_, script);
        docStartScript_ = webkit_user_script_ref(script);
        webkit_user_script_unref(script);
    }

    bool installContentBlocker(const std::string& rulesJson) override
    {
        if (!ucm_)
            return false;
        if (rulesJson.empty() || rulesJson == "[]") {
            // Empty rules explicitly clear a previously installed blocker.
            ++filterGeneration_;
            contentFilterPending_ = false;
            webkit_user_content_manager_remove_all_filters(ucm_);
            filterInstalled_ = false;
            flushPendingLoad();
            return true;
        }
        if (!filterStore_) {
            std::string storeDir = util::pathJoin(options_.dataDirectory.empty() ? util::getEnv("TMPDIR").empty() ? "/tmp" : util::getEnv("TMPDIR") : options_.dataDirectory, "content-filters");
            util::ensureDir(storeDir);
            filterStore_ = webkit_user_content_filter_store_new(storeDir.c_str());
        }
        contentFilterPending_ = true;
        uint64_t generation = ++filterGeneration_;
        GBytes* bytes = g_bytes_new(rulesJson.data(), rulesJson.size());
        auto* ctx = new FilterSaveContext { this, alive_, generation };
        webkit_user_content_filter_store_save(filterStore_, "safari-blocker", bytes, nullptr, &WpeEngine::filterSaved, ctx);
        g_bytes_unref(bytes);
        return true;
    }

    std::string engineName() const override { return "WPE WebKit"; }

    // ---- signal handlers ----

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
        }
    }

    gboolean handleLoadFailed(WebKitLoadEvent, const gchar*, GError* error)
    {
        if (callbacks_.onLoadingChanged)
            callbacks_.onLoadingChanged(false);
        if (callbacks_.onLoadFinished)
            callbacks_.onLoadFinished(false, error && error->message ? error->message : "Load failed");
        return TRUE; // keep the current view; the host shows a banner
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
        bool userGesture = navType == WEBKIT_NAVIGATION_TYPE_LINK_CLICKED || navType == WEBKIT_NAVIGATION_TYPE_FORM_SUBMITTED
            || navType == WEBKIT_NAVIGATION_TYPE_BACK_FORWARD || navType == WEBKIT_NAVIGATION_TYPE_RELOAD
            || navType == WEBKIT_NAVIGATION_TYPE_FORM_RESUBMITTED;
        if (type == WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION) {
            webkit_policy_decision_ignore(decision);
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
            return;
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
        if (contentFilterPending_ || !webView_)
            return;
        if (hasPendingUrl_) {
            std::string pending = pendingUrl_;
            pendingUrl_.clear();
            hasPendingUrl_ = false;
            webkit_web_view_load_uri(webView_, pending.c_str());
        } else if (hasPendingHtml_) {
            std::string html = pendingHtml_;
            std::string base = pendingHtmlBase_;
            pendingHtml_.clear();
            pendingHtmlBase_.clear();
            hasPendingHtml_ = false;
            webkit_web_view_load_html(webView_, html.c_str(), base.empty() ? nullptr : base.c_str());
        }
    }

private:
    struct JsCallbackContext {
        std::function<void(const std::string&, const std::string&)> callback;
        std::shared_ptr<std::atomic<bool>> alive;
    };
    struct FilterSaveContext {
        WpeEngine* engine;
        std::shared_ptr<std::atomic<bool>> alive;
        uint64_t generation;
    };

    void ensureToplevel()
    {
        if (toplevel_ || !widget_ || !webView_ || !display_ || !WPE_IS_DISPLAY_GTK(display_))
            return;
        // Only attach the toplevel once the widget is inside the host window hierarchy, so the
        // WPEPlatformGTK view is not moved out of its tab container.
        GtkRoot* root = gtk_widget_get_root(widget_);
        if (!root || !GTK_IS_WINDOW(root))
            return;
        toplevel_ = wpe_toplevel_gtk_new(WPE_DISPLAY_GTK(display_), 0, GTK_WINDOW(root));
        if (toplevel_) {
            WPEView* wpeView = webkit_web_view_get_wpe_view(webView_);
            if (wpeView)
                wpe_view_set_toplevel(wpeView, toplevel_);
        }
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
        static_cast<WpeEngine*>(data)->handleLoadChanged(event);
    }
    static gboolean loadFailed(WebKitWebView*, WebKitLoadEvent event, const gchar* uri, GError* error, gpointer data)
    {
        return static_cast<WpeEngine*>(data)->handleLoadFailed(event, uri, error);
    }
    static gboolean decidePolicy(WebKitWebView*, WebKitPolicyDecision* decision, WebKitPolicyDecisionType type, gpointer data)
    {
        return static_cast<WpeEngine*>(data)->handleDecidePolicy(decision, type);
    }
    static WebKitWebView* createWebView(WebKitWebView*, WebKitNavigationAction* action, gpointer data)
    {
        auto* self = static_cast<WpeEngine*>(data);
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
        self->handleNewWindowRequested(target, userGesture);
        return nullptr;
    }
    static gboolean scriptDialog(WebKitWebView*, WebKitScriptDialog* dialog, gpointer data)
    {
        return static_cast<WpeEngine*>(data)->handleScriptDialog(dialog);
    }
    static gboolean permissionRequested(WebKitWebView*, WebKitPermissionRequest* request, gpointer data)
    {
        return static_cast<WpeEngine*>(data)->handlePermissionRequest(request);
    }
    static void webProcessTerminated(WebKitWebView*, WebKitWebProcessTerminationReason reason, gpointer data)
    {
        static_cast<WpeEngine*>(data)->handleProcessTerminated(reason);
    }
    static void uriChanged(GObject* object, GParamSpec*, gpointer data)
    {
        auto* self = static_cast<WpeEngine*>(data);
        const gchar* uri = webkit_web_view_get_uri(WEBKIT_WEB_VIEW(object));
        if (self->callbacks_.onUrlChanged)
            self->callbacks_.onUrlChanged(uri ? uri : "");
    }
    static void titleChanged(GObject* object, GParamSpec*, gpointer data)
    {
        auto* self = static_cast<WpeEngine*>(data);
        const gchar* title = webkit_web_view_get_title(WEBKIT_WEB_VIEW(object));
        if (self->callbacks_.onTitleChanged)
            self->callbacks_.onTitleChanged(title ? title : "");
    }
    static void progressChanged(GObject* object, GParamSpec*, gpointer data)
    {
        auto* self = static_cast<WpeEngine*>(data);
        if (self->callbacks_.onProgress)
            self->callbacks_.onProgress(webkit_web_view_get_estimated_load_progress(WEBKIT_WEB_VIEW(object)));
    }
    static void loadingChanged(GObject* object, GParamSpec*, gpointer data)
    {
        auto* self = static_cast<WpeEngine*>(data);
        if (self->callbacks_.onLoadingChanged)
            self->callbacks_.onLoadingChanged(webkit_web_view_is_loading(WEBKIT_WEB_VIEW(object)) == TRUE);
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
            std::fprintf(stderr, "[filter] filter=%p error=%s\n", static_cast<void*>(filter), error && error->message ? error->message : "(none)");
        ctx->engine->handleFilterSaved(filter, error, ctx->generation);
        if (error)
            g_error_free(error);
        delete ctx;
    }

    EngineOptions options_;
    EngineCallbacks callbacks_;
    WPEDisplay* display_ = nullptr;
    WebKitNetworkSession* session_ = nullptr;
    WebKitWebContext* context_ = nullptr;
    WebKitUserContentManager* ucm_ = nullptr;
    WebKitSettings* settings_ = nullptr;
    WebKitWebView* webView_ = nullptr;
    GtkWidget* widget_ = nullptr;
    WPEToplevel* toplevel_ = nullptr;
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
};

} // namespace

std::unique_ptr<BrowserEngine> createBrowserEngine(const EngineOptions& options)
{
    return std::make_unique<WpeEngine>(options);
}

} // namespace browser

#endif // !__APPLE__
#endif // !_WIN32
