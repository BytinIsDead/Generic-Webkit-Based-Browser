// Unix-like frontend: a native GTK4 window (no Qt) with the tabs in the client-side title bar
// (the Firefox window layout on Unix) and a compact navigation toolbar. Every page is a WPE
// WebKit view from engine/unix/engine_wpe.cpp. Shared core code provides URL handling, settings,
// history, the start page and GWB Shield filter compilation.
#include <gtk/gtk.h>
#include <gdk/gdkkeysyms.h>
#include <pango/pango.h>

#include "browser/engine.hpp"
#include "browser/history.hpp"
#include "browser/json.hpp"
#include "browser/page_scripts.hpp"
#include "browser/settings.hpp"
#include "browser/url.hpp"
#include "browser/util.hpp"
#include "shield.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace browser;

struct Tab {
    int id = 0;
    bool privateMode = false;
    GtkWidget* page = nullptr;
    GtkWidget* tabBox = nullptr;
    GtkWidget* titleLabel = nullptr;
    GtkWidget* closeButton = nullptr;
    std::unique_ptr<BrowserEngine> engine;
    std::string url;
    std::string pendingUrl;
    std::string title;
    bool loading = false;
    bool canBack = false;
    bool canForward = false;
    double progress = 0.0;
    double zoom = 1.0;
    int crashCount = 0;
    guint crashTimer = 0;
};

struct PendingOpen {
    std::string url;
    bool privateMode = false;
    bool focusAddress = false;
};

struct CrashReloadCtx {
    class BrowserWindow* win = nullptr;
    int tabId = 0;
};

struct DialogState {
    GMainLoop* loop = nullptr;
    GtkWidget* entry = nullptr;
    bool prompt = false;
    bool accepted = false;
    std::string response;
};

static void dialogButtonClicked(GtkButton* button, gpointer data)
{
    auto* state = static_cast<DialogState*>(data);
    state->accepted = g_object_get_data(G_OBJECT(button), "gwb-yes") != nullptr;
    if (state->loop && g_main_loop_is_running(state->loop))
        g_main_loop_quit(state->loop);
}

static gboolean dialogCloseRequest(GtkWindow*, gpointer data)
{
    auto* state = static_cast<DialogState*>(data);
    state->accepted = false;
    if (state->loop && g_main_loop_is_running(state->loop))
        g_main_loop_quit(state->loop);
    return TRUE; // the caller destroys the dialog after the loop ends
}

static const char* kCss = R"CSS(
headerbar { min-height: 38px; padding: 3px 6px; }
.tabstrip { border-spacing: 2px; }
.tab { border-radius: 8px; }
.tab.active { background: alpha(currentColor, 0.12); }
.tab button { min-height: 22px; padding: 2px 5px; }
.tab-select label { font-size: 0.92em; }
.tab.private-tab .tab-select label { font-style: italic; }
.tab-close { min-width: 22px; padding: 2px; }
.toolbar { padding: 4px 6px; }
.toolbar button { min-width: 28px; padding: 4px 7px; }
entry.address-bar { border-radius: 9px; padding: 5px 10px; }
.shield-off { color: #b35c00; }
.banner { padding: 6px 12px; }
.error-banner { background: #b3261e; color: #ffffff; }
.info-banner { background: alpha(#3584e4, 0.20); }
progressbar { min-height: 3px; }
progressbar > trough { min-height: 3px; }
progressbar > progress { min-height: 3px; }
.panel-title { font-weight: 700; }
.dim-label { opacity: 0.72; }
)CSS";

class BrowserWindow {
    struct SettingEntryCtx {
        BrowserWindow* win;
        bool userAgent;
    };
    enum class SettingToggle { JavaScript, Popups, Tracking, Shield, RestoreSession, ClearOnExit };
    struct SettingToggleCtx {
        BrowserWindow* win;
        SettingToggle which;
    };

public:
    explicit BrowserWindow(GtkApplication* app)
        : paths_(gwb::resolveUnixPaths())
        , shield_(paths_)
        , history_(util::pathJoin(paths_.dataDir, "history.json"), false)
        , alive_(std::make_shared<bool>(true))
        , app_(app)
    {
        shield_.loadRules();
        history_.load();
        installCss();

        window_ = GTK_WINDOW(gtk_application_window_new(app_));
        gtk_window_set_title(window_, "GWB");
        gtk_window_set_default_size(window_, 1280, 800);
        g_signal_connect(window_, "close-request", G_CALLBACK(&BrowserWindow::onCloseRequest), this);

        GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_window_set_titlebar(window_, buildHeaderBar());
        gtk_window_set_child(window_, root);

        gtk_box_append(GTK_BOX(root), buildToolbar());

        progressRevealer_ = gtk_revealer_new();
        gtk_revealer_set_transition_type(GTK_REVEALER(progressRevealer_), GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
        progressBar_ = gtk_progress_bar_new();
        gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(progressBar_), FALSE);
        gtk_revealer_set_child(GTK_REVEALER(progressRevealer_), progressBar_);
        gtk_revealer_set_reveal_child(GTK_REVEALER(progressRevealer_), FALSE);
        gtk_box_append(GTK_BOX(root), progressRevealer_);

        bannerRevealer_ = gtk_revealer_new();
        gtk_revealer_set_transition_type(GTK_REVEALER(bannerRevealer_), GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
        bannerLabel_ = gtk_label_new("");
        gtk_label_set_xalign(GTK_LABEL(bannerLabel_), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(bannerLabel_), PANGO_ELLIPSIZE_END);
        gtk_widget_set_hexpand(bannerLabel_, TRUE);
        gtk_widget_add_css_class(bannerLabel_, "banner");
        gtk_revealer_set_child(GTK_REVEALER(bannerRevealer_), bannerLabel_);
        gtk_revealer_set_reveal_child(GTK_REVEALER(bannerRevealer_), FALSE);
        gtk_box_append(GTK_BOX(root), bannerRevealer_);

        stack_ = gtk_stack_new();
        gtk_widget_set_hexpand(stack_, TRUE);
        gtk_widget_set_vexpand(stack_, TRUE);
        gtk_box_append(GTK_BOX(root), stack_);

        installActions();
        installAccelerators();
        restoreSession();
    }

    ~BrowserWindow()
    {
        *alive_ = false;
        closing_ = true;
        removeSource(bannerTimer_);
        removeSource(closeIdle_);
        removeSource(openIdle_);
        removeSource(actionIdle_);
        for (auto& tab : tabs_) {
            if (tab->crashTimer) {
                g_source_remove(tab->crashTimer);
                tab->crashTimer = 0;
            }
        }
        tabs_.clear();
    }

    GtkWindow* window() const { return window_; }

    void focusActiveContent()
    {
        Tab* tab = activeTab();
        if (tab && tab->engine)
            tab->engine->setFocus();
        else if (addressEntry_)
            gtk_widget_grab_focus(addressEntry_);
    }

private:
    // ---- window construction -----------------------------------------------------------------

    void installCss()
    {
        GtkCssProvider* provider = gtk_css_provider_new();
        gtk_css_provider_load_from_data(provider, kCss, -1);
        GdkDisplay* display = gdk_display_get_default();
        if (display)
            gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
        g_object_unref(provider);
    }

    GtkWidget* buildHeaderBar()
    {
        headerBar_ = gtk_header_bar_new();
        gtk_header_bar_set_show_title_buttons(GTK_HEADER_BAR(headerBar_), TRUE);

        GtkWidget* titleBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        gtk_widget_set_hexpand(titleBox, TRUE);

        tabStrip_ = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
        gtk_widget_add_css_class(tabStrip_, "tabstrip");
        GtkWidget* scroll = gtk_scrolled_window_new();
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
        gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);
        gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(scroll), 140);
        gtk_widget_set_hexpand(scroll, TRUE);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), tabStrip_);
        gtk_box_append(GTK_BOX(titleBox), scroll);

        GtkWidget* newTab = gtk_button_new_with_label("+");
        gtk_widget_add_css_class(newTab, "flat");
        gtk_widget_set_tooltip_text(newTab, "New tab (Ctrl+T)");
        g_object_set_data(G_OBJECT(newTab), "gwb-win", this);
        g_signal_connect(newTab, "clicked", G_CALLBACK(&BrowserWindow::onNewTabClicked), nullptr);
        gtk_box_append(GTK_BOX(titleBox), newTab);

        gtk_header_bar_set_title_widget(GTK_HEADER_BAR(headerBar_), titleBox);
        return headerBar_;
    }

    GtkWidget* buildToolbar()
    {
        GtkWidget* bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        gtk_widget_add_css_class(bar, "toolbar");

        backButton_ = makeToolButton("←", "Back (Alt+Left)", &BrowserWindow::onBackClicked);
        forwardButton_ = makeToolButton("→", "Forward (Alt+Right)", &BrowserWindow::onForwardClicked);
        reloadLabel_ = gtk_label_new("⟳");
        GtkWidget* reloadButton = gtk_button_new();
        gtk_button_set_child(GTK_BUTTON(reloadButton), reloadLabel_);
        gtk_widget_set_tooltip_text(reloadButton, "Reload (Ctrl+R) / Stop");
        g_object_set_data(G_OBJECT(reloadButton), "gwb-win", this);
        g_signal_connect(reloadButton, "clicked", G_CALLBACK(&BrowserWindow::onReloadClicked), nullptr);
        reloadButton_ = reloadButton;
        GtkWidget* homeButton = makeToolButton("⌂", "Home", &BrowserWindow::onHomeClicked);

        gtk_box_append(GTK_BOX(bar), backButton_);
        gtk_box_append(GTK_BOX(bar), forwardButton_);
        gtk_box_append(GTK_BOX(bar), reloadButton_);
        gtk_box_append(GTK_BOX(bar), homeButton);

        addressEntry_ = gtk_entry_new();
        gtk_widget_add_css_class(addressEntry_, "address-bar");
        gtk_widget_set_hexpand(addressEntry_, TRUE);
        gtk_entry_set_placeholder_text(GTK_ENTRY(addressEntry_), "Search or enter address");
        g_signal_connect(addressEntry_, "activate", G_CALLBACK(&BrowserWindow::onAddressActivate), this);
        GtkEventController* key = gtk_event_controller_key_new();
        gtk_event_controller_set_propagation_phase(key, GTK_PHASE_CAPTURE);
        g_signal_connect(key, "key-pressed", G_CALLBACK(&BrowserWindow::onAddressKeyPressed), this);
        gtk_widget_add_controller(addressEntry_, key);
        gtk_box_append(GTK_BOX(bar), addressEntry_);

        shieldButton_ = gtk_button_new_with_label("Shield");
        gtk_widget_set_tooltip_text(shieldButton_, "GWB Shield");
        g_object_set_data(G_OBJECT(shieldButton_), "gwb-win", this);
        g_signal_connect(shieldButton_, "clicked", G_CALLBACK(&BrowserWindow::onShieldClicked), nullptr);
        gtk_box_append(GTK_BOX(bar), shieldButton_);

        GMenu* menu = g_menu_new();
        GMenu* section = g_menu_new();
        g_menu_append(section, "New Tab", "win.new-tab");
        g_menu_append(section, "New Private Tab", "win.new-private-tab");
        g_menu_append_section(menu, nullptr, G_MENU_MODEL(section));
        g_object_unref(section);
        GMenu* section2 = g_menu_new();
        g_menu_append(section2, "History", "win.history");
        g_menu_append(section2, "Settings", "win.settings");
        g_menu_append_section(menu, nullptr, G_MENU_MODEL(section2));
        g_object_unref(section2);
        GMenu* section3 = g_menu_new();
        g_menu_append(section3, "Quit", "win.quit");
        g_menu_append_section(menu, nullptr, G_MENU_MODEL(section3));
        g_object_unref(section3);
        menuButton_ = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(menuButton_), "☰");
        gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(menuButton_), G_MENU_MODEL(menu));
        g_object_unref(menu);
        gtk_box_append(GTK_BOX(bar), menuButton_);

        return bar;
    }

    GtkWidget* makeToolButton(const char* label, const char* tooltip, void (*callback)(GtkButton*, gpointer))
    {
        GtkWidget* button = gtk_button_new_with_label(label);
        gtk_widget_set_tooltip_text(button, tooltip);
        g_object_set_data(G_OBJECT(button), "gwb-win", this);
        g_signal_connect(button, "clicked", G_CALLBACK(callback), nullptr);
        return button;
    }

    // ---- actions and accelerators ------------------------------------------------------------

    void installActions()
    {
        static const GActionEntry entries[] = {
            { "new-tab", onActionNewTab, nullptr, nullptr, nullptr, { 0 } },
            { "new-private-tab", onActionNewPrivateTab, nullptr, nullptr, nullptr, { 0 } },
            { "close-tab", onActionCloseTab, nullptr, nullptr, nullptr, { 0 } },
            { "focus-address", onActionFocusAddress, nullptr, nullptr, nullptr, { 0 } },
            { "reload", onActionReload, nullptr, nullptr, nullptr, { 0 } },
            { "back", onActionBack, nullptr, nullptr, nullptr, { 0 } },
            { "forward", onActionForward, nullptr, nullptr, nullptr, { 0 } },
            { "home", onActionHome, nullptr, nullptr, nullptr, { 0 } },
            { "next-tab", onActionNextTab, nullptr, nullptr, nullptr, { 0 } },
            { "prev-tab", onActionPrevTab, nullptr, nullptr, nullptr, { 0 } },
            { "zoom-in", onActionZoomIn, nullptr, nullptr, nullptr, { 0 } },
            { "zoom-out", onActionZoomOut, nullptr, nullptr, nullptr, { 0 } },
            { "zoom-reset", onActionZoomReset, nullptr, nullptr, nullptr, { 0 } },
            { "settings", onActionSettings, nullptr, nullptr, nullptr, { 0 } },
            { "history", onActionHistory, nullptr, nullptr, nullptr, { 0 } },
            { "quit", onActionQuit, nullptr, nullptr, nullptr, { 0 } },
        };
        g_action_map_add_action_entries(G_ACTION_MAP(window_), entries, G_N_ELEMENTS(entries), this);
    }

    void installAccelerators()
    {
        accel("win.new-tab", { "<Control>t", nullptr });
        accel("win.new-private-tab", { "<Control><Shift>p", nullptr });
        accel("win.close-tab", { "<Control>w", nullptr });
        accel("win.focus-address", { "<Control>l", nullptr });
        accel("win.reload", { "<Control>r", "F5", nullptr });
        accel("win.back", { "<Alt>Left", nullptr });
        accel("win.forward", { "<Alt>Right", nullptr });
        accel("win.home", { "<Alt>Home", nullptr });
        accel("win.next-tab", { "<Control>Tab", nullptr });
        accel("win.prev-tab", { "<Control><Shift>Tab", nullptr });
        accel("win.zoom-in", { "<Control>plus", "<Control>equal", nullptr });
        accel("win.zoom-out", { "<Control>minus", nullptr });
        accel("win.zoom-reset", { "<Control>0", nullptr });
        accel("win.settings", { "<Control>comma", nullptr });
        accel("win.history", { "<Control>h", nullptr });
        accel("win.quit", { "<Control>q", nullptr });
    }

    void accel(const char* action, const std::vector<const char*>& keys)
    {
        gtk_application_set_accels_for_action(app_, action, keys.data());
    }

    // ---- tabs --------------------------------------------------------------------------------

    Tab* activeTab() const
    {
        if (activeIndex_ < 0 || activeIndex_ >= static_cast<int>(tabs_.size()))
            return nullptr;
        return tabs_[static_cast<std::size_t>(activeIndex_)].get();
    }

    Tab* findTab(int id) const
    {
        for (const auto& tab : tabs_) {
            if (tab->id == id)
                return tab.get();
        }
        return nullptr;
    }

    int indexOfTab(int id) const
    {
        for (std::size_t i = 0; i < tabs_.size(); ++i) {
            if (tabs_[i]->id == id)
                return static_cast<int>(i);
        }
        return -1;
    }

    bool isActive(const Tab* tab) const { return tab && activeTab() == tab; }

    std::string resolveHomepage() const
    {
        if (shield_.settings.homepage.empty() || isStartPageUrl(shield_.settings.homepage))
            return kStartPageUrl;
        AddressInput input = classifyInput(shield_.settings.homepage, shield_.settings.searchEngine);
        return input.kind == InputKind::StartPage || input.url.empty() ? std::string(kStartPageUrl) : input.url;
    }

    Tab* createTab(const std::string& url, bool privateMode, bool foreground, bool focusAddress)
    {
        auto tab = std::make_unique<Tab>();
        tab->id = nextTabId_++;
        tab->privateMode = privateMode;
        tab->zoom = shield_.settings.defaultZoom > 0.1 ? shield_.settings.defaultZoom : 1.0;
        tab->pendingUrl = url.empty() ? std::string(kStartPageUrl) : url;
        tab->url = tab->pendingUrl;
        tab->title = isStartPageUrl(tab->url) ? std::string("Start Page") : hostFromUrl(tab->url);

        tab->page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_widget_set_hexpand(tab->page, TRUE);
        gtk_widget_set_vexpand(tab->page, TRUE);
        gtk_stack_add_child(GTK_STACK(stack_), tab->page);

        tab->tabBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_add_css_class(tab->tabBox, "tab");
        if (privateMode)
            gtk_widget_add_css_class(tab->tabBox, "private-tab");

        GtkWidget* selectButton = gtk_button_new();
        gtk_widget_add_css_class(selectButton, "flat");
        gtk_widget_add_css_class(selectButton, "tab-select");
        tab->titleLabel = gtk_label_new("");
        gtk_label_set_ellipsize(GTK_LABEL(tab->titleLabel), PANGO_ELLIPSIZE_END);
        gtk_label_set_width_chars(GTK_LABEL(tab->titleLabel), 8);
        gtk_label_set_max_width_chars(GTK_LABEL(tab->titleLabel), 20);
        gtk_label_set_xalign(GTK_LABEL(tab->titleLabel), 0.0f);
        gtk_button_set_child(GTK_BUTTON(selectButton), tab->titleLabel);
        g_object_set_data(G_OBJECT(selectButton), "gwb-win", this);
        g_object_set_data(G_OBJECT(selectButton), "gwb-tab-id", GINT_TO_POINTER(tab->id));
        g_signal_connect(selectButton, "clicked", G_CALLBACK(&BrowserWindow::onTabSelectClicked), nullptr);

        tab->closeButton = gtk_button_new_with_label("×");
        gtk_widget_add_css_class(tab->closeButton, "flat");
        gtk_widget_add_css_class(tab->closeButton, "tab-close");
        gtk_widget_set_tooltip_text(tab->closeButton, "Close tab (Ctrl+W)");
        g_object_set_data(G_OBJECT(tab->closeButton), "gwb-win", this);
        g_object_set_data(G_OBJECT(tab->closeButton), "gwb-tab-id", GINT_TO_POINTER(tab->id));
        g_signal_connect(tab->closeButton, "clicked", G_CALLBACK(&BrowserWindow::onTabCloseClicked), nullptr);

        gtk_box_append(GTK_BOX(tab->tabBox), selectButton);
        gtk_box_append(GTK_BOX(tab->tabBox), tab->closeButton);
        gtk_box_append(GTK_BOX(tabStrip_), tab->tabBox);

        updateTabLabel(*tab);
        int index = static_cast<int>(tabs_.size());
        tabs_.push_back(std::move(tab));
        if (foreground) {
            selectTab(index);
            if (focusAddress)
                focusAddressBar();
        }
        return tabs_[static_cast<std::size_t>(index)].get();
    }

    EngineCallbacks makeCallbacks(int tabId)
    {
        EngineCallbacks cb;
        cb.onLoadStarted = [this, tabId]() {
            if (closing_)
                return;
            Tab* tab = findTab(tabId);
            if (!tab)
                return;
            tab->loading = true;
            tab->progress = 0.1;
            hideBanner();
            updateTabLabel(*tab);
            if (isActive(tab))
                updateChrome();
        };
        cb.onProgress = [this, tabId](double progress) {
            if (closing_)
                return;
            Tab* tab = findTab(tabId);
            if (!tab)
                return;
            tab->progress = progress;
            if (isActive(tab))
                updateChrome();
        };
        cb.onUrlChanged = [this, tabId](const std::string& url) {
            if (closing_)
                return;
            Tab* tab = findTab(tabId);
            if (!tab || url.empty())
                return;
            if (isStartPageUrl(url))
                tab->url = kStartPageUrl;
            else if (url == "about:blank" && isStartPageUrl(tab->url))
                tab->url = kStartPageUrl; // loadHtml() for the built-in start page reports about:blank on some WPE builds
            else
                tab->url = url;
            if (!isStartPageUrl(tab->url) && url != "about:blank")
                tab->pendingUrl = url;
            updateTabLabel(*tab);
            if (isActive(tab))
                updateChrome();
        };
        cb.onTitleChanged = [this, tabId](const std::string& title) {
            if (closing_)
                return;
            Tab* tab = findTab(tabId);
            if (!tab)
                return;
            tab->title = title;
            updateTabLabel(*tab);
            if (isActive(tab))
                updateChrome();
        };
        cb.onLoadingChanged = [this, tabId](bool loading) {
            if (closing_)
                return;
            Tab* tab = findTab(tabId);
            if (!tab)
                return;
            tab->loading = loading;
            if (isActive(tab))
                updateChrome();
        };
        cb.onNavigationStateChanged = [this, tabId](bool canBack, bool canForward) {
            if (closing_)
                return;
            Tab* tab = findTab(tabId);
            if (!tab)
                return;
            tab->canBack = canBack;
            tab->canForward = canForward;
            if (isActive(tab))
                updateChrome();
        };
        cb.onLoadFinished = [this, tabId](bool ok, const std::string& error) {
            if (closing_)
                return;
            Tab* tab = findTab(tabId);
            if (!tab)
                return;
            tab->loading = false;
            if (ok) {
                tab->crashCount = 0;
                if (!tab->privateMode && isWebUrl(tab->url) && !tab->url.empty()) {
                    history_.addVisit(tab->url, tab->title.empty() ? hostFromUrl(tab->url) : tab->title);
                    history_.save();
                }
            } else if (!error.empty()) {
                std::string lower = util::toLower(error);
                bool cancelled = lower.find("cancel") != std::string::npos || lower.find("interrupted") != std::string::npos
                    || lower.find("terminated") != std::string::npos;
                if (!cancelled)
                    showBanner("Could not load page: " + error, true, 0);
            }
            if (isActive(tab))
                updateChrome();
        };
        cb.onNewTabRequested = [this](const std::string& url, bool, bool) {
            if (closing_ || url.empty() || url == "about:blank")
                return;
            scheduleOpenUrl(url, false, false);
        };
        cb.onPopupBlocked = [this](const std::string& url) {
            if (closing_)
                return;
            showBanner("Popup blocked: " + url, false, 2500);
        };
        cb.onNavigationPolicy = [this](const std::string& url, bool, bool) -> bool {
            if (util::startsWith(url, "safari-start://")) {
                handleStartPageLink(url);
                return false;
            }
            return true;
        };
        cb.onScriptDialog = [this](const ScriptDialogRequest& request, bool& accepted, std::string& response) -> bool {
            return runScriptDialog(request, accepted, response);
        };
        cb.onProcessTerminated = [this, tabId](const std::string& reason) {
            if (closing_)
                return;
            Tab* tab = findTab(tabId);
            if (!tab)
                return;
            tab->loading = false;
            tab->crashCount++;
            if (tab->crashCount <= 3) {
                showBanner(reason + " — reloading…", true, 3000);
                if (tab->crashTimer)
                    g_source_remove(tab->crashTimer);
                auto* ctx = new CrashReloadCtx { this, tabId };
                tab->crashTimer = g_timeout_add_full(G_PRIORITY_DEFAULT, 800, &BrowserWindow::onCrashReloadTimer, ctx,
                    [](gpointer data) { delete static_cast<CrashReloadCtx*>(data); });
            } else {
                showBanner(reason + " — reload the page manually.", true, 0);
            }
            if (isActive(tab))
                updateChrome();
        };
        return cb;
    }

    bool activateEngine(Tab& tab)
    {
        if (tab.engine)
            return true;
        EngineOptions options;
        options.privateMode = tab.privateMode;
        options.javaScript = shield_.settings.enableJavaScript;
        options.blockPopups = shield_.settings.blockPopups;
        options.blockCrossSiteTracking = shield_.settings.blockCrossSiteTracking;
        options.developerExtras = false;
        options.dataDirectory = paths_.dataDir;
        options.userAgent = shield_.settings.userAgent;
        options.contentBlockerJson = shield_.effectiveRulesJson();
        try {
            tab.engine = createBrowserEngine(options);
        } catch (const std::exception& exception) {
            showBanner(std::string("Could not start the WPE engine: ") + exception.what(), true, 0);
            return false;
        }
        tab.engine->setCallbacks(makeCallbacks(tab.id));
        tab.engine->attachTo(NativeHandle(tab.page));
        if (tab.zoom != 1.0)
            tab.engine->setZoom(tab.zoom);
        std::string target = tab.pendingUrl.empty() ? tab.url : tab.pendingUrl;
        if (target.empty() || isStartPageUrl(target)) {
            loadStartPage(tab);
        } else {
            tab.engine->loadUrl(target);
        }
        return true;
    }

    void loadStartPage(Tab& tab)
    {
        tab.url = kStartPageUrl;
        tab.pendingUrl = kStartPageUrl;
        tab.title = "Start Page";
        tab.canBack = false;
        tab.canForward = false;
        tab.loading = true;
        tab.progress = 0.1;
        hideBanner();
        updateTabLabel(tab);
        if (isActive(&tab))
            updateChrome();
        if (!tab.engine) {
            if (isActive(&tab))
                activateEngine(tab);
            return;
        }
        page_scripts::StartPageData data;
        data.privateMode = tab.privateMode;
        data.searchEngine = shield_.settings.searchEngine;
        data.platform = "unix";
        if (!tab.privateMode)
            data.topSites = history_.topSites(12);
        data.shortcutDisplay["newTab"] = "Ctrl+T";
        data.shortcutDisplay["newPrivateTab"] = "Ctrl+Shift+P";
        data.shortcutDisplay["showHistory"] = "Ctrl+H";
        data.shortcutDisplay["preferences"] = "Ctrl+,";
        std::string html = page_scripts::startPageHtml(data);
        tab.engine->loadHtml(html, kStartPageUrl);
    }

    void navigateTab(Tab& tab, const std::string& text)
    {
        if (text.empty())
            return;
        if (isStartPageUrl(text)) {
            loadStartPage(tab);
            return;
        }
        AddressInput input = classifyInput(text, shield_.settings.searchEngine);
        if (input.kind == InputKind::StartPage)
            return loadStartPage(tab);
        std::string target = input.url.empty() ? text : input.url;
        tab.pendingUrl = target;
        tab.url = target;
        tab.title = hostFromUrl(target);
        tab.loading = true;
        tab.progress = 0.1;
        hideBanner();
        updateTabLabel(tab);
        if (tab.engine)
            tab.engine->loadUrl(target);
        else if (isActive(&tab))
            activateEngine(tab);
        if (isActive(&tab))
            updateChrome();
    }

    void selectTab(int index)
    {
        if (closing_ || index < 0 || index >= static_cast<int>(tabs_.size()))
            return;
        activeIndex_ = index;
        Tab* tab = tabs_[static_cast<std::size_t>(index)].get();
        if (!tab->engine)
            activateEngine(*tab);
        gtk_stack_set_visible_child(GTK_STACK(stack_), tab->page);
        for (std::size_t i = 0; i < tabs_.size(); ++i) {
            Tab& item = *tabs_[i];
            if (item.engine)
                item.engine->setVisible(static_cast<int>(i) == index);
            if (static_cast<int>(i) == index)
                gtk_widget_add_css_class(item.tabBox, "active");
            else
                gtk_widget_remove_css_class(item.tabBox, "active");
        }
        updateChrome();
        if (tab->engine)
            tab->engine->setFocus();
    }

    void closeTab(int index)
    {
        if (closing_ || index < 0 || index >= static_cast<int>(tabs_.size()))
            return;
        bool wasActive = index == activeIndex_;
        std::unique_ptr<Tab> owned = std::move(tabs_[static_cast<std::size_t>(index)]);
        tabs_.erase(tabs_.begin() + index);
        if (owned->crashTimer) {
            g_source_remove(owned->crashTimer);
            owned->crashTimer = 0;
        }
        owned->engine.reset();
        if (owned->tabBox)
            gtk_box_remove(GTK_BOX(tabStrip_), owned->tabBox);
        if (owned->page)
            gtk_stack_remove(GTK_STACK(stack_), owned->page);
        if (tabs_.empty()) {
            activeIndex_ = -1;
            if (window_)
                gtk_window_close(window_);
            return;
        }
        if (wasActive) {
            activeIndex_ = -1;
            int next = std::min(index, static_cast<int>(tabs_.size()) - 1);
            selectTab(next);
        } else if (index < activeIndex_) {
            --activeIndex_;
        }
    }

    void scheduleCloseTab(int id)
    {
        pendingCloseIds_.push_back(id);
        if (!closeIdle_)
            closeIdle_ = g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, &BrowserWindow::onCloseTabIdle, this, nullptr);
    }

    void scheduleOpenUrl(const std::string& url, bool privateMode, bool focusAddress)
    {
        pendingOpens_.push_back(PendingOpen { url, privateMode, focusAddress });
        if (!openIdle_)
            openIdle_ = g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, &BrowserWindow::onOpenUrlIdle, this, nullptr);
    }

    void scheduleAction(const std::string& action)
    {
        pendingAction_ = action;
        if (!actionIdle_)
            actionIdle_ = g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, &BrowserWindow::onActionIdle, this, nullptr);
    }

    void handleStartPageLink(const std::string& url)
    {
        std::string target = url.substr(std::strlen("safari-start://"));
        if (target == "private-tab")
            scheduleOpenUrl(resolveHomepage(), true, true);
        else if (target == "settings")
            scheduleAction("settings");
        else if (target == "history")
            scheduleAction("history");
    }

    bool runScriptDialog(const ScriptDialogRequest& request, bool& accepted, std::string& response)
    {
        const char* title = "Alert";
        if (request.type == ScriptDialogType::Confirm)
            title = "Confirm";
        else if (request.type == ScriptDialogType::Prompt)
            title = "Prompt";
        else if (request.type == ScriptDialogType::BeforeUnload)
            title = "Leave site?";

        GtkWidget* dialog = gtk_window_new();
        gtk_window_set_title(GTK_WINDOW(dialog), title);
        gtk_window_set_transient_for(GTK_WINDOW(dialog), window_);
        gtk_window_set_modal(GTK_WINDOW(dialog), TRUE);
        gtk_window_set_default_size(GTK_WINDOW(dialog), 420, -1);

        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
        gtk_widget_set_margin_start(box, 16);
        gtk_widget_set_margin_end(box, 16);
        gtk_widget_set_margin_top(box, 16);
        gtk_widget_set_margin_bottom(box, 16);
        GtkWidget* label = gtk_label_new(request.message.c_str());
        gtk_label_set_wrap(GTK_LABEL(label), TRUE);
        gtk_label_set_max_width_chars(GTK_LABEL(label), 52);
        gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
        gtk_box_append(GTK_BOX(box), label);

        GtkWidget* entry = nullptr;
        if (request.type == ScriptDialogType::Prompt) {
            entry = gtk_entry_new();
            gtk_editable_set_text(GTK_EDITABLE(entry), request.defaultText.c_str());
            g_signal_connect(entry, "activate", G_CALLBACK(&BrowserWindow::onDialogEntryActivate), nullptr);
            gtk_box_append(GTK_BOX(box), entry);
        }

        GtkWidget* buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_halign(buttons, GTK_ALIGN_END);
        DialogState state;
        state.loop = g_main_loop_new(nullptr, FALSE);
        state.entry = entry;
        state.prompt = request.type == ScriptDialogType::Prompt;

        auto addButton = [&](const char* text, bool yes) {
            GtkWidget* button = gtk_button_new_with_label(text);
            if (yes)
                g_object_set_data(G_OBJECT(button), "gwb-yes", GINT_TO_POINTER(1));
            g_signal_connect(button, "clicked", G_CALLBACK(dialogButtonClicked), &state);
            gtk_box_append(GTK_BOX(buttons), button);
        };
        if (request.type == ScriptDialogType::Confirm || request.type == ScriptDialogType::BeforeUnload) {
            addButton("Cancel", false);
            addButton("OK", true);
        } else if (request.type == ScriptDialogType::Prompt) {
            addButton("Cancel", false);
            addButton("OK", true);
        } else {
            addButton("OK", true);
        }
        gtk_box_append(GTK_BOX(box), buttons);
        gtk_window_set_child(GTK_WINDOW(dialog), box);
        g_signal_connect(dialog, "close-request", G_CALLBACK(dialogCloseRequest), &state);
        if (entry)
            g_object_set_data(G_OBJECT(entry), "gwb-dialog", &state);
        gtk_window_present(GTK_WINDOW(dialog));
        if (entry)
            gtk_widget_grab_focus(entry);
        g_main_loop_run(state.loop);
        accepted = state.accepted;
        if (entry) {
            const char* text = gtk_editable_get_text(GTK_EDITABLE(entry));
            response = text ? text : "";
        }
        g_main_loop_unref(state.loop);
        gtk_window_destroy(GTK_WINDOW(dialog));
        return true;
    }

    // ---- chrome updates ----------------------------------------------------------------------

    void updateTabLabel(Tab& tab)
    {
        if (!tab.titleLabel)
            return;
        std::string text = tab.title;
        if (text.empty()) {
            if (isStartPageUrl(tab.url) || tab.url.empty())
                text = tab.privateMode ? "New Private Tab" : "New Tab";
            else
                text = hostFromUrl(tab.url).empty() ? "Loading…" : hostFromUrl(tab.url);
        }
        if (tab.privateMode)
            text = "Private · " + text;
        gtk_label_set_text(GTK_LABEL(tab.titleLabel), text.c_str());
        std::string tip = !tab.title.empty() ? tab.title : tab.url;
        gtk_widget_set_tooltip_text(tab.tabBox, tip.c_str());
    }

    void updateChrome()
    {
        if (closing_ || !window_)
            return;
        Tab* tab = activeTab();
        if (!tab) {
            gtk_window_set_title(window_, "GWB");
            return;
        }
        gtk_widget_set_sensitive(backButton_, tab->canBack ? TRUE : FALSE);
        gtk_widget_set_sensitive(forwardButton_, tab->canForward ? TRUE : FALSE);
        if (reloadLabel_)
            gtk_label_set_text(GTK_LABEL(reloadLabel_), tab->loading ? "×" : "⟳");
        if (tab->loading) {
            gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(progressBar_), tab->progress > 0.0 ? tab->progress : 0.05);
            gtk_revealer_set_reveal_child(GTK_REVEALER(progressRevealer_), TRUE);
        } else {
            gtk_revealer_set_reveal_child(GTK_REVEALER(progressRevealer_), FALSE);
        }
        if (!gtk_widget_has_focus(addressEntry_)) {
            std::string display = tab->url.empty() || isStartPageUrl(tab->url) || tab->url == "about:blank"
                ? std::string()
                : displayAddress(tab->url, shield_.settings.showFullUrl);
            const char* current = gtk_editable_get_text(GTK_EDITABLE(addressEntry_));
            if (!current || display != current)
                gtk_editable_set_text(GTK_EDITABLE(addressEntry_), display.c_str());
        }
        std::string host = hostFromUrl(tab->url);
        bool web = !host.empty() && (isHttpUrl(tab->url) || isHttpsUrl(tab->url));
        bool blocked = web && shield_.settings.isBlockerAllowed(host);
        if (blocked)
            gtk_widget_add_css_class(shieldButton_, "shield-off");
        else
            gtk_widget_remove_css_class(shieldButton_, "shield-off");
        std::string tip = "GWB Shield";
        if (web)
            tip += blocked ? ": OFF for " + host : ": ON for " + host;
        gtk_widget_set_tooltip_text(shieldButton_, tip.c_str());

        std::string title = tab->title.empty() ? hostFromUrl(tab->url) : tab->title;
        if (title.empty())
            title = "GWB";
        if (tab->privateMode)
            title = "Private — " + title;
        std::string windowTitle = title == "GWB" ? title : title + " — GWB";
        gtk_window_set_title(window_, windowTitle.c_str());
    }

    void focusAddressBar()
    {
        if (!addressEntry_)
            return;
        gtk_widget_grab_focus(addressEntry_);
        gtk_editable_select_region(GTK_EDITABLE(addressEntry_), 0, -1);
    }

    void hideBanner()
    {
        removeSource(bannerTimer_);
        if (bannerRevealer_)
            gtk_revealer_set_reveal_child(GTK_REVEALER(bannerRevealer_), FALSE);
    }

    void showBanner(const std::string& message, bool error, int autoHideMs)
    {
        if (!bannerRevealer_ || !bannerLabel_ || closing_)
            return;
        gtk_label_set_text(GTK_LABEL(bannerLabel_), message.c_str());
        gtk_widget_remove_css_class(bannerLabel_, "error-banner");
        gtk_widget_remove_css_class(bannerLabel_, "info-banner");
        gtk_widget_add_css_class(bannerLabel_, error ? "error-banner" : "info-banner");
        gtk_revealer_set_reveal_child(GTK_REVEALER(bannerRevealer_), TRUE);
        removeSource(bannerTimer_);
        if (autoHideMs > 0) {
            bannerTimer_ = g_timeout_add(static_cast<guint>(autoHideMs), &BrowserWindow::onBannerTimer, this);
        }
    }

    static void removeSource(guint& id)
    {
        if (id) {
            g_source_remove(id);
            id = 0;
        }
    }

    // ---- settings, shield, history -----------------------------------------------------------

    void applySettingsToTabs()
    {
        for (auto& tab : tabs_) {
            if (!tab->engine)
                continue;
            tab->engine->setUserAgent(shield_.settings.userAgent);
            tab->engine->setJavaScriptEnabled(shield_.settings.enableJavaScript);
            tab->engine->setBlockPopups(shield_.settings.blockPopups);
            tab->engine->setBlockCrossSiteTracking(shield_.settings.blockCrossSiteTracking);
        }
    }

    void applyRulesToTabs(bool reloadActiveTab)
    {
        if (closing_)
            return;
        std::string rules = shield_.effectiveRulesJson();
        for (auto& tab : tabs_) {
            if (tab->engine)
                tab->engine->installContentBlocker(rules);
        }
        if (!reloadActiveTab)
            return;
        Tab* tab = activeTab();
        if (!tab)
            return;
        if (!tab->engine) {
            activateEngine(*tab);
        } else if (isStartPageUrl(tab->url)) {
            loadStartPage(*tab);
        } else if (!tab->url.empty() && tab->url != "about:blank") {
            tab->loading = true;
            if (isActive(tab))
                updateChrome();
            tab->engine->loadUrl(tab->url);
        }
    }

    void updateFilterLists()
    {
        if (closing_)
            return;
        if (shield_.updateInProgress()) {
            showBanner("Filter list update is already running.", false, 3000);
            return;
        }
        showBanner("Updating filter lists…", false, 0);
        auto alive = alive_;
        shield_.updateLists([this, alive](bool ok, const std::string& summary) {
            if (!alive || !*alive || closing_)
                return;
            showBanner(summary, !ok, 5000);
            if (ok)
                applyRulesToTabs(true);
        });
    }

    void openShieldPopover()
    {
        if (shieldPopover_) {
            gtk_popover_popdown(GTK_POPOVER(shieldPopover_));
            return;
        }
        Tab* tab = activeTab();
        std::string host = tab ? hostFromUrl(tab->url) : std::string();
        std::string domain = normalizeBlockerDomain(host);
        bool site = tab && !domain.empty() && (isHttpUrl(tab->url) || isHttpsUrl(tab->url));

        GtkWidget* popover = gtk_popover_new();
        shieldPopover_ = popover;
        g_object_add_weak_pointer(G_OBJECT(popover), reinterpret_cast<gpointer*>(&shieldPopover_));
        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_widget_set_size_request(box, 280, -1);
        gtk_widget_set_margin_start(box, 12);
        gtk_widget_set_margin_end(box, 12);
        gtk_widget_set_margin_top(box, 12);
        gtk_widget_set_margin_bottom(box, 12);

        GtkWidget* title = gtk_label_new("GWB Shield");
        gtk_widget_add_css_class(title, "panel-title");
        gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
        gtk_box_append(GTK_BOX(box), title);

        GtkWidget* hostLabel = gtk_label_new(site ? host.c_str() : "No website selected");
        gtk_widget_add_css_class(hostLabel, "dim-label");
        gtk_label_set_xalign(GTK_LABEL(hostLabel), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(hostLabel), PANGO_ELLIPSIZE_END);
        gtk_label_set_max_width_chars(GTK_LABEL(hostLabel), 34);
        gtk_box_append(GTK_BOX(box), hostLabel);

        if (site) {
            GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
            GtkWidget* label = gtk_label_new("Block ads and trackers on this site");
            gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
            gtk_label_set_wrap(GTK_LABEL(label), TRUE);
            gtk_label_set_max_width_chars(GTK_LABEL(label), 24);
            gtk_widget_set_hexpand(label, TRUE);
            GtkWidget* toggle = gtk_switch_new();
            gtk_switch_set_active(GTK_SWITCH(toggle), shield_.hostAllowed(domain) ? FALSE : TRUE);
            g_object_set_data(G_OBJECT(toggle), "gwb-win", this);
            g_object_set_data_full(G_OBJECT(toggle), "gwb-host", g_strdup(domain.c_str()), g_free);
            g_signal_connect(toggle, "notify::active", G_CALLBACK(&BrowserWindow::onShieldSwitchChanged), nullptr);
            gtk_box_append(GTK_BOX(row), label);
            gtk_box_append(GTK_BOX(row), toggle);
            gtk_box_append(GTK_BOX(box), row);
        }
        if (!shield_.settings.enableContentBlocker) {
            GtkWidget* off = gtk_label_new("GWB Shield is turned off in Settings.");
            gtk_widget_add_css_class(off, "dim-label");
            gtk_label_set_xalign(GTK_LABEL(off), 0.0f);
            gtk_label_set_wrap(GTK_LABEL(off), TRUE);
            gtk_box_append(GTK_BOX(box), off);
        }

        GtkWidget* stats = gtk_label_new(shield_.statsSummary().c_str());
        gtk_widget_add_css_class(stats, "dim-label");
        gtk_label_set_xalign(GTK_LABEL(stats), 0.0f);
        gtk_label_set_wrap(GTK_LABEL(stats), TRUE);
        gtk_label_set_max_width_chars(GTK_LABEL(stats), 34);
        gtk_box_append(GTK_BOX(box), stats);

        GtkWidget* update = gtk_button_new_with_label("Update filter lists");
        g_object_set_data(G_OBJECT(update), "gwb-win", this);
        g_signal_connect(update, "clicked", G_CALLBACK(&BrowserWindow::onShieldUpdateClicked), nullptr);
        gtk_box_append(GTK_BOX(box), update);

        GtkWidget* prefs = gtk_button_new_with_label("Shield settings…");
        g_object_set_data(G_OBJECT(prefs), "gwb-win", this);
        g_signal_connect(prefs, "clicked", G_CALLBACK(&BrowserWindow::onShieldSettingsClicked), nullptr);
        gtk_box_append(GTK_BOX(box), prefs);

        gtk_popover_set_child(GTK_POPOVER(popover), box);
        g_signal_connect(popover, "closed", G_CALLBACK(&BrowserWindow::onShieldPopoverClosed), nullptr);
        gtk_widget_set_parent(popover, shieldButton_);
        gtk_popover_popup(GTK_POPOVER(popover));
    }

    void openSettings()
    {
        if (settingsWindow_) {
            gtk_window_present(GTK_WINDOW(settingsWindow_));
            return;
        }
        GtkWidget* window = gtk_window_new();
        settingsWindow_ = window;
        g_object_add_weak_pointer(G_OBJECT(window), reinterpret_cast<gpointer*>(&settingsWindow_));
        gtk_window_set_title(GTK_WINDOW(window), "GWB Settings");
        gtk_window_set_transient_for(GTK_WINDOW(window), window_);
        gtk_window_set_modal(GTK_WINDOW(window), TRUE);
        gtk_window_set_default_size(GTK_WINDOW(window), 560, -1);

        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        gtk_widget_set_margin_start(box, 18);
        gtk_widget_set_margin_end(box, 18);
        gtk_widget_set_margin_top(box, 16);
        gtk_widget_set_margin_bottom(box, 16);

        static const char* kEngineNames[] = { "Google", "DuckDuckGo", "Bing", "Brave", "Ecosia", "Startpage", nullptr };
        GtkWidget* engineDrop = gtk_drop_down_new_from_strings(kEngineNames);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(engineDrop), static_cast<guint>(shield_.settings.searchEngine));
        g_object_set_data(G_OBJECT(engineDrop), "gwb-win", this);
        g_signal_connect(engineDrop, "notify::selected", G_CALLBACK(&BrowserWindow::onSearchEngineChanged), nullptr);
        gtk_box_append(GTK_BOX(box), settingRow("Search engine", engineDrop));

        GtkWidget* homepage = gtk_entry_new();
        gtk_widget_set_size_request(homepage, 300, -1);
        gtk_widget_set_hexpand(homepage, TRUE);
        gtk_editable_set_text(GTK_EDITABLE(homepage), shield_.settings.homepage.c_str());
        auto* homeCtx = new SettingEntryCtx { this, false };
        g_signal_connect_data(homepage, "changed", G_CALLBACK(&BrowserWindow::onSettingEntryChanged), homeCtx,
            [](gpointer data, GClosure*) { delete static_cast<SettingEntryCtx*>(data); }, GConnectFlags(0));
        gtk_box_append(GTK_BOX(box), settingRow("Homepage", homepage));

        GtkWidget* userAgent = gtk_entry_new();
        gtk_widget_set_size_request(userAgent, 300, -1);
        gtk_widget_set_hexpand(userAgent, TRUE);
        gtk_entry_set_placeholder_text(GTK_ENTRY(userAgent), "Default WPE WebKit user agent");
        gtk_editable_set_text(GTK_EDITABLE(userAgent), shield_.settings.userAgent.c_str());
        auto* uaCtx = new SettingEntryCtx { this, true };
        g_signal_connect_data(userAgent, "changed", G_CALLBACK(&BrowserWindow::onSettingEntryChanged), uaCtx,
            [](gpointer data, GClosure*) { delete static_cast<SettingEntryCtx*>(data); }, GConnectFlags(0));
        gtk_box_append(GTK_BOX(box), settingRow("Custom User Agent", userAgent));

        addSettingCheck(box, "Enable JavaScript", shield_.settings.enableJavaScript, SettingToggle::JavaScript);
        addSettingCheck(box, "Block pop-up windows", shield_.settings.blockPopups, SettingToggle::Popups);
        addSettingCheck(box, "Block cross-site trackers", shield_.settings.blockCrossSiteTracking, SettingToggle::Tracking);
        addSettingCheck(box, "GWB Shield (content blocker)", shield_.settings.enableContentBlocker, SettingToggle::Shield);
        addSettingCheck(box, "Restore tabs on startup", shield_.settings.restoreSession, SettingToggle::RestoreSession);
        addSettingCheck(box, "Clear history on exit", shield_.settings.clearOnExit, SettingToggle::ClearOnExit);

        GtkWidget* buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        GtkWidget* updateLists = gtk_button_new_with_label("Update filter lists");
        g_object_set_data(G_OBJECT(updateLists), "gwb-win", this);
        g_signal_connect(updateLists, "clicked", G_CALLBACK(&BrowserWindow::onShieldUpdateClicked), nullptr);
        gtk_box_append(GTK_BOX(buttons), updateLists);
        GtkWidget* clearHistory = gtk_button_new_with_label("Clear history");
        g_object_set_data(G_OBJECT(clearHistory), "gwb-win", this);
        g_signal_connect(clearHistory, "clicked", G_CALLBACK(&BrowserWindow::onClearHistoryClicked), nullptr);
        gtk_box_append(GTK_BOX(buttons), clearHistory);
        GtkWidget* spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_set_hexpand(spacer, TRUE);
        gtk_box_append(GTK_BOX(buttons), spacer);
        GtkWidget* close = gtk_button_new_with_label("Close");
        g_object_set_data(G_OBJECT(close), "gwb-window", window);
        g_signal_connect(close, "clicked", G_CALLBACK(&BrowserWindow::onCloseDialogClicked), nullptr);
        gtk_box_append(GTK_BOX(buttons), close);
        gtk_box_append(GTK_BOX(box), buttons);

        gtk_window_set_child(GTK_WINDOW(window), box);
        gtk_window_present(GTK_WINDOW(window));
    }

    GtkWidget* settingRow(const char* labelText, GtkWidget* control)
    {
        GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
        GtkWidget* label = gtk_label_new(labelText);
        gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
        gtk_widget_set_hexpand(label, TRUE);
        gtk_box_append(GTK_BOX(row), label);
        gtk_box_append(GTK_BOX(row), control);
        return row;
    }

    void addSettingCheck(GtkWidget* box, const char* label, bool active, SettingToggle which)
    {
        GtkWidget* check = gtk_check_button_new_with_label(label);
        gtk_check_button_set_active(GTK_CHECK_BUTTON(check), active ? TRUE : FALSE);
        auto* ctx = new SettingToggleCtx { this, which };
        g_signal_connect_data(check, "toggled", G_CALLBACK(&BrowserWindow::onSettingToggled), ctx,
            [](gpointer data, GClosure*) { delete static_cast<SettingToggleCtx*>(data); }, GConnectFlags(0));
        gtk_box_append(GTK_BOX(box), check);
    }

    void openHistory()
    {
        if (historyWindow_) {
            gtk_window_present(GTK_WINDOW(historyWindow_));
            return;
        }
        GtkWidget* window = gtk_window_new();
        historyWindow_ = window;
        g_object_add_weak_pointer(G_OBJECT(window), reinterpret_cast<gpointer*>(&historyWindow_));
        gtk_window_set_title(GTK_WINDOW(window), "History");
        gtk_window_set_transient_for(GTK_WINDOW(window), window_);
        gtk_window_set_modal(GTK_WINDOW(window), TRUE);
        gtk_window_set_default_size(GTK_WINDOW(window), 640, 460);

        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        gtk_widget_set_margin_start(box, 14);
        gtk_widget_set_margin_end(box, 14);
        gtk_widget_set_margin_top(box, 14);
        gtk_widget_set_margin_bottom(box, 14);

        GtkWidget* list = gtk_list_box_new();
        gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
        std::vector<HistoryEntry> entries = history_.recent(150);
        for (const auto& entry : entries) {
            std::string text = (entry.title.empty() ? entry.url : entry.title) + "  —  " + entry.url;
            GtkWidget* button = gtk_button_new_with_label(text.c_str());
            gtk_widget_add_css_class(button, "flat");
            gtk_label_set_ellipsize(GTK_LABEL(gtk_button_get_child(GTK_BUTTON(button))), PANGO_ELLIPSIZE_END);
            gtk_widget_set_halign(button, GTK_ALIGN_FILL);
            g_object_set_data(G_OBJECT(button), "gwb-win", this);
            g_object_set_data_full(G_OBJECT(button), "gwb-url", g_strdup(entry.url.c_str()), g_free);
            g_object_set_data(G_OBJECT(button), "gwb-window", window);
            g_signal_connect(button, "clicked", G_CALLBACK(&BrowserWindow::onHistoryEntryClicked), nullptr);
            GtkListBoxRow* row = GTK_LIST_BOX_ROW(gtk_list_box_row_new());
            gtk_list_box_row_set_child(row, button);
            gtk_list_box_append(GTK_LIST_BOX(list), GTK_WIDGET(row));
        }
        if (entries.empty()) {
            GtkWidget* empty = gtk_label_new("No history yet.");
            gtk_widget_add_css_class(empty, "dim-label");
            gtk_box_append(GTK_BOX(box), empty);
        }
        GtkWidget* scroll = gtk_scrolled_window_new();
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        gtk_widget_set_vexpand(scroll, TRUE);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), list);
        gtk_box_append(GTK_BOX(box), scroll);

        GtkWidget* buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        GtkWidget* clear = gtk_button_new_with_label("Clear history");
        g_object_set_data(G_OBJECT(clear), "gwb-win", this);
        g_object_set_data(G_OBJECT(clear), "gwb-window", window);
        g_signal_connect(clear, "clicked", G_CALLBACK(&BrowserWindow::onClearHistoryDialogClicked), nullptr);
        gtk_box_append(GTK_BOX(buttons), clear);
        GtkWidget* spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_set_hexpand(spacer, TRUE);
        gtk_box_append(GTK_BOX(buttons), spacer);
        GtkWidget* close = gtk_button_new_with_label("Close");
        g_object_set_data(G_OBJECT(close), "gwb-window", window);
        g_signal_connect(close, "clicked", G_CALLBACK(&BrowserWindow::onCloseDialogClicked), nullptr);
        gtk_box_append(GTK_BOX(buttons), close);
        gtk_box_append(GTK_BOX(box), buttons);

        gtk_window_set_child(GTK_WINDOW(window), box);
        gtk_window_present(GTK_WINDOW(window));
    }

    // ---- session -----------------------------------------------------------------------------

    void saveSession()
    {
        Json root = Json::object();
        Json tabs = Json::array();
        int active = 0;
        int normalIndex = 0;
        Tab* current = activeTab();
        for (const auto& tab : tabs_) {
            if (tab->privateMode)
                continue;
            std::string url = tab->url.empty() ? tab->pendingUrl : tab->url;
            if (url.empty() || url == "about:blank")
                continue;
            Json item = Json::object();
            item["url"] = isStartPageUrl(url) ? std::string(kStartPageUrl) : url;
            tabs.push(item);
            if (tab.get() == current)
                active = normalIndex;
            ++normalIndex;
        }
        root["tabs"] = tabs;
        root["active"] = active;
        util::writeFileAtomic(util::pathJoin(paths_.dataDir, "session.json"), root.dump());
    }

    void restoreSession()
    {
        std::vector<std::string> urls;
        int active = 0;
        if (shield_.settings.restoreSession) {
            std::string raw;
            if (util::readFile(util::pathJoin(paths_.dataDir, "session.json"), raw)) {
                std::string error;
                Json root = Json::parse(raw, &error);
                if (error.empty() && root.isObject()) {
                    Json tabs = root.getArray("tabs");
                    for (const auto& item : tabs.items()) {
                        if (!item.isObject())
                            continue;
                        std::string url = item.getString("url");
                        if (url.empty() || url == "about:blank")
                            continue;
                        if (!(isStartPageUrl(url) || isWebUrl(url) || isHttpUrl(url) || isHttpsUrl(url) || util::startsWith(url, "about:") || util::startsWith(url, "file:") || url.rfind("data:", 0) == 0))
                            continue;
                        urls.push_back(url);
                    }
                    active = static_cast<int>(root.getInt("active", 0));
                }
            }
        }
        if (urls.empty()) {
            createTab(resolveHomepage(), false, true, false);
            return;
        }
        for (const auto& url : urls)
            createTab(url, false, false, false);
        if (active < 0 || active >= static_cast<int>(tabs_.size()))
            active = static_cast<int>(tabs_.size()) - 1;
        selectTab(active);
    }

    void prepareForExit()
    {
        if (closing_)
            return;
        closing_ = true;
        *alive_ = false;
        saveSession();
        if (shield_.settings.clearOnExit)
            history_.clear();
        history_.save();
        shield_.saveSettings();
        removeSource(bannerTimer_);
        removeSource(closeIdle_);
        removeSource(openIdle_);
        removeSource(actionIdle_);
        for (auto& tab : tabs_) {
            if (tab->crashTimer) {
                g_source_remove(tab->crashTimer);
                tab->crashTimer = 0;
            }
        }
        tabs_.clear();
        activeIndex_ = -1;
    }

    // ---- GTK signal callbacks ----------------------------------------------------------------

    static gboolean onCloseRequest(GtkWindow*, gpointer data)
    {
        static_cast<BrowserWindow*>(data)->prepareForExit();
        return FALSE;
    }

    static void onNewTabClicked(GtkButton* button, gpointer)
    {
        auto* self = static_cast<BrowserWindow*>(g_object_get_data(G_OBJECT(button), "gwb-win"));
        if (self && !self->closing_)
            self->newTabAction(false);
    }
    static void onTabSelectClicked(GtkButton* button, gpointer)
    {
        auto* self = static_cast<BrowserWindow*>(g_object_get_data(G_OBJECT(button), "gwb-win"));
        if (!self || self->closing_)
            return;
        int id = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "gwb-tab-id"));
        self->selectTab(self->indexOfTab(id));
    }
    static void onTabCloseClicked(GtkButton* button, gpointer)
    {
        auto* self = static_cast<BrowserWindow*>(g_object_get_data(G_OBJECT(button), "gwb-win"));
        if (!self || self->closing_)
            return;
        int id = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "gwb-tab-id"));
        self->scheduleCloseTab(id);
    }
    static void onBackClicked(GtkButton* button, gpointer)
    {
        auto* self = static_cast<BrowserWindow*>(g_object_get_data(G_OBJECT(button), "gwb-win"));
        if (self)
            self->goBack();
    }
    static void onForwardClicked(GtkButton* button, gpointer)
    {
        auto* self = static_cast<BrowserWindow*>(g_object_get_data(G_OBJECT(button), "gwb-win"));
        if (self)
            self->goForward();
    }
    static void onReloadClicked(GtkButton* button, gpointer)
    {
        auto* self = static_cast<BrowserWindow*>(g_object_get_data(G_OBJECT(button), "gwb-win"));
        if (self)
            self->reloadActive();
    }
    static void onHomeClicked(GtkButton* button, gpointer)
    {
        auto* self = static_cast<BrowserWindow*>(g_object_get_data(G_OBJECT(button), "gwb-win"));
        if (self)
            self->goHome();
    }
    static void onAddressActivate(GtkEntry* entry, gpointer data)
    {
        auto* self = static_cast<BrowserWindow*>(data);
        if (!self || self->closing_)
            return;
        std::string text = gtk_editable_get_text(GTK_EDITABLE(entry));
        Tab* tab = self->activeTab();
        if (tab && !util::trim(text).empty()) {
            self->navigateTab(*tab, util::trim(text));
            if (tab->engine)
                tab->engine->setFocus();
        }
    }
    static gboolean onAddressKeyPressed(GtkEventControllerKey*, guint keyval, guint, GdkModifierType, gpointer data)
    {
        auto* self = static_cast<BrowserWindow*>(data);
        if (keyval == GDK_KEY_Escape) {
            self->focusActiveContent();
            return TRUE;
        }
        return FALSE;
    }
    static void onShieldClicked(GtkButton* button, gpointer)
    {
        auto* self = static_cast<BrowserWindow*>(g_object_get_data(G_OBJECT(button), "gwb-win"));
        if (self && !self->closing_)
            self->openShieldPopover();
    }
    static void onShieldSwitchChanged(GObject* object, GParamSpec*, gpointer)
    {
        auto* self = static_cast<BrowserWindow*>(g_object_get_data(object, "gwb-win"));
        const char* host = static_cast<const char*>(g_object_get_data(object, "gwb-host"));
        if (!self || !host || self->closing_)
            return;
        bool block = gtk_switch_get_active(GTK_SWITCH(object)) != FALSE;
        if (self->shield_.setHostAllowed(host, !block)) {
            self->applyRulesToTabs(true);
            self->updateChrome();
        }
    }
    static void onShieldUpdateClicked(GtkButton* button, gpointer)
    {
        auto* self = static_cast<BrowserWindow*>(g_object_get_data(G_OBJECT(button), "gwb-win"));
        if (!self || self->closing_)
            return;
        // Deferred so the popover (and this button) is not destroyed inside its own signal handler.
        self->scheduleAction("update-lists");
    }
    static void onShieldSettingsClicked(GtkButton* button, gpointer)
    {
        auto* self = static_cast<BrowserWindow*>(g_object_get_data(G_OBJECT(button), "gwb-win"));
        if (!self || self->closing_)
            return;
        self->scheduleAction("settings");
    }
    static void onShieldPopoverClosed(GtkPopover* popover, gpointer)
    {
        if (gtk_widget_get_parent(GTK_WIDGET(popover)))
            gtk_widget_unparent(GTK_WIDGET(popover));
    }
    static void onSearchEngineChanged(GObject* object, GParamSpec*, gpointer)
    {
        auto* self = static_cast<BrowserWindow*>(g_object_get_data(object, "gwb-win"));
        if (!self || self->closing_)
            return;
        guint selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(object));
        if (selected <= static_cast<guint>(SearchEngine::Startpage)) {
            self->shield_.settings.searchEngine = static_cast<SearchEngine>(selected);
            self->shield_.saveSettings();
        }
    }
    static void onSettingEntryChanged(GtkEditable* editable, gpointer data)
    {
        auto* ctx = static_cast<SettingEntryCtx*>(data);
        BrowserWindow* self = ctx ? ctx->win : nullptr;
        if (!self || self->closing_)
            return;
        std::string text = gtk_editable_get_text(editable);
        if (ctx->userAgent) {
            self->shield_.settings.userAgent = sanitizeUserAgent(text);
            self->shield_.saveSettings();
            self->applySettingsToTabs();
        } else {
            self->shield_.settings.homepage = util::trim(text);
            self->shield_.saveSettings();
        }
    }
    static void onSettingToggled(GtkCheckButton* button, gpointer data)
    {
        auto* ctx = static_cast<SettingToggleCtx*>(data);
        BrowserWindow* self = ctx ? ctx->win : nullptr;
        if (!self || self->closing_)
            return;
        bool active = gtk_check_button_get_active(button) != FALSE;
        auto& settings = self->shield_.settings;
        switch (ctx->which) {
        case SettingToggle::JavaScript:
            settings.enableJavaScript = active;
            self->shield_.saveSettings();
            self->applySettingsToTabs();
            break;
        case SettingToggle::Popups:
            settings.blockPopups = active;
            self->shield_.saveSettings();
            self->applySettingsToTabs();
            break;
        case SettingToggle::Tracking:
            settings.blockCrossSiteTracking = active;
            self->shield_.saveSettings();
            self->applySettingsToTabs();
            break;
        case SettingToggle::Shield:
            settings.enableContentBlocker = active;
            self->shield_.saveSettings();
            self->applyRulesToTabs(true);
            break;
        case SettingToggle::RestoreSession:
            settings.restoreSession = active;
            self->shield_.saveSettings();
            break;
        case SettingToggle::ClearOnExit:
            settings.clearOnExit = active;
            self->shield_.saveSettings();
            break;
        }
    }
    static void onCloseDialogClicked(GtkButton* button, gpointer)
    {
        GtkWidget* window = GTK_WIDGET(g_object_get_data(G_OBJECT(button), "gwb-window"));
        if (window)
            gtk_window_close(GTK_WINDOW(window));
    }
    static void onClearHistoryClicked(GtkButton* button, gpointer)
    {
        auto* self = static_cast<BrowserWindow*>(g_object_get_data(G_OBJECT(button), "gwb-win"));
        if (!self || self->closing_)
            return;
        self->history_.clear();
        self->history_.save();
        self->showBanner("History cleared.", false, 2500);
    }
    static void onClearHistoryDialogClicked(GtkButton* button, gpointer)
    {
        auto* self = static_cast<BrowserWindow*>(g_object_get_data(G_OBJECT(button), "gwb-win"));
        GtkWidget* dialog = GTK_WIDGET(g_object_get_data(G_OBJECT(button), "gwb-window"));
        if (self && !self->closing_) {
            self->history_.clear();
            self->history_.save();
        }
        if (dialog)
            gtk_window_close(GTK_WINDOW(dialog));
    }
    static void onHistoryEntryClicked(GtkButton* button, gpointer)
    {
        auto* self = static_cast<BrowserWindow*>(g_object_get_data(G_OBJECT(button), "gwb-win"));
        const char* url = static_cast<const char*>(g_object_get_data(G_OBJECT(button), "gwb-url"));
        GtkWidget* dialog = GTK_WIDGET(g_object_get_data(G_OBJECT(button), "gwb-window"));
        if (self && url && !self->closing_) {
            if (Tab* tab = self->activeTab()) {
                self->navigateTab(*tab, url);
                if (tab->engine)
                    tab->engine->setFocus();
            }
        }
        if (dialog)
            gtk_window_close(GTK_WINDOW(dialog));
    }
    static void onDialogEntryActivate(GtkEntry* entry, gpointer)
    {
        auto* state = static_cast<DialogState*>(g_object_get_data(G_OBJECT(entry), "gwb-dialog"));
        if (!state)
            return;
        state->accepted = true;
        if (state->loop && g_main_loop_is_running(state->loop))
            g_main_loop_quit(state->loop);
    }

    // ---- timers ------------------------------------------------------------------------------

    static gboolean onBannerTimer(gpointer data)
    {
        auto* self = static_cast<BrowserWindow*>(data);
        self->bannerTimer_ = 0;
        if (self->bannerRevealer_)
            gtk_revealer_set_reveal_child(GTK_REVEALER(self->bannerRevealer_), FALSE);
        return G_SOURCE_REMOVE;
    }
    static gboolean onCloseTabIdle(gpointer data)
    {
        auto* self = static_cast<BrowserWindow*>(data);
        self->closeIdle_ = 0;
        std::vector<int> ids;
        ids.swap(self->pendingCloseIds_);
        for (int id : ids) {
            if (self->closing_ || self->tabs_.empty())
                break;
            int index = self->indexOfTab(id);
            if (index >= 0)
                self->closeTab(index);
        }
        return G_SOURCE_REMOVE;
    }
    static gboolean onOpenUrlIdle(gpointer data)
    {
        auto* self = static_cast<BrowserWindow*>(data);
        self->openIdle_ = 0;
        if (self->closing_)
            return G_SOURCE_REMOVE;
        std::vector<PendingOpen> pending;
        pending.swap(self->pendingOpens_);
        for (const auto& item : pending) {
            Tab* tab = self->createTab(item.url, item.privateMode, true, item.focusAddress);
            if (tab && !item.focusAddress && tab->engine)
                tab->engine->setFocus();
        }
        return G_SOURCE_REMOVE;
    }
    static gboolean onActionIdle(gpointer data)
    {
        auto* self = static_cast<BrowserWindow*>(data);
        self->actionIdle_ = 0;
        if (self->closing_)
            return G_SOURCE_REMOVE;
        std::string action = self->pendingAction_;
        self->pendingAction_.clear();
        if (action == "settings") {
            if (self->shieldPopover_)
                gtk_popover_popdown(GTK_POPOVER(self->shieldPopover_));
            self->openSettings();
        } else if (action == "history") {
            self->openHistory();
        } else if (action == "update-lists") {
            if (self->shieldPopover_)
                gtk_popover_popdown(GTK_POPOVER(self->shieldPopover_));
            self->updateFilterLists();
        }
        return G_SOURCE_REMOVE;
    }
    static gboolean onCrashReloadTimer(gpointer data)
    {
        auto* ctx = static_cast<CrashReloadCtx*>(data);
        BrowserWindow* self = ctx->win;
        if (!self || self->closing_)
            return G_SOURCE_REMOVE;
        Tab* tab = self->findTab(ctx->tabId);
        if (!tab)
            return G_SOURCE_REMOVE;
        tab->crashTimer = 0;
        if (!tab->engine)
            return G_SOURCE_REMOVE;
        if (isStartPageUrl(tab->url))
            self->loadStartPage(*tab);
        else
            tab->engine->reload();
        return G_SOURCE_REMOVE;
    }

    // ---- action callbacks --------------------------------------------------------------------

    void newTabAction(bool privateMode)
    {
        if (closing_)
            return;
        Tab* tab = createTab(resolveHomepage(), privateMode, true, true);
        if (tab && !privateMode)
            updateChrome();
    }
    void goBack()
    {
        Tab* tab = activeTab();
        if (tab && tab->engine && tab->canBack)
            tab->engine->goBack();
    }
    void goForward()
    {
        Tab* tab = activeTab();
        if (tab && tab->engine && tab->canForward)
            tab->engine->goForward();
    }
    void reloadActive()
    {
        Tab* tab = activeTab();
        if (!tab)
            return;
        if (!tab->engine) {
            activateEngine(*tab);
            return;
        }
        if (tab->loading)
            tab->engine->stopLoading();
        else if (isStartPageUrl(tab->url))
            loadStartPage(*tab);
        else
            tab->engine->reload();
    }
    void goHome()
    {
        Tab* tab = activeTab();
        if (tab)
            navigateTab(*tab, resolveHomepage());
    }
    static void cycleTab(BrowserWindow* self, int delta)
    {
        if (!self || self->closing_ || self->tabs_.size() < 2)
            return;
        int count = static_cast<int>(self->tabs_.size());
        int index = (self->activeIndex_ + delta) % count;
        if (index < 0)
            index += count;
        self->selectTab(index);
    }
    static void changeZoom(BrowserWindow* self, double factor)
    {
        Tab* tab = self ? self->activeTab() : nullptr;
        if (!tab || !tab->engine)
            return;
        if (factor <= 0.0) {
            tab->zoom = self->shield_.settings.defaultZoom > 0.1 ? self->shield_.settings.defaultZoom : 1.0;
        } else {
            double zoom = tab->zoom * factor;
            zoom = std::round(zoom * 100.0) / 100.0;
            tab->zoom = std::max(0.25, std::min(5.0, zoom));
        }
        tab->engine->setZoom(tab->zoom);
    }

    static void onActionNewTab(GSimpleAction*, GVariant*, gpointer data) { static_cast<BrowserWindow*>(data)->newTabAction(false); }
    static void onActionNewPrivateTab(GSimpleAction*, GVariant*, gpointer data) { static_cast<BrowserWindow*>(data)->newTabAction(true); }
    static void onActionCloseTab(GSimpleAction*, GVariant*, gpointer data)
    {
        auto* self = static_cast<BrowserWindow*>(data);
        if (self && !self->closing_)
            self->closeTab(self->activeIndex_);
    }
    static void onActionFocusAddress(GSimpleAction*, GVariant*, gpointer data)
    {
        auto* self = static_cast<BrowserWindow*>(data);
        if (self && !self->closing_)
            self->focusAddressBar();
    }
    static void onActionReload(GSimpleAction*, GVariant*, gpointer data)
    {
        auto* self = static_cast<BrowserWindow*>(data);
        if (self)
            self->reloadActive();
    }
    static void onActionBack(GSimpleAction*, GVariant*, gpointer data)
    {
        auto* self = static_cast<BrowserWindow*>(data);
        if (self)
            self->goBack();
    }
    static void onActionForward(GSimpleAction*, GVariant*, gpointer data)
    {
        auto* self = static_cast<BrowserWindow*>(data);
        if (self)
            self->goForward();
    }
    static void onActionHome(GSimpleAction*, GVariant*, gpointer data)
    {
        auto* self = static_cast<BrowserWindow*>(data);
        if (self)
            self->goHome();
    }
    static void onActionNextTab(GSimpleAction*, GVariant*, gpointer data) { cycleTab(static_cast<BrowserWindow*>(data), 1); }
    static void onActionPrevTab(GSimpleAction*, GVariant*, gpointer data) { cycleTab(static_cast<BrowserWindow*>(data), -1); }
    static void onActionZoomIn(GSimpleAction*, GVariant*, gpointer data) { changeZoom(static_cast<BrowserWindow*>(data), 1.1); }
    static void onActionZoomOut(GSimpleAction*, GVariant*, gpointer data) { changeZoom(static_cast<BrowserWindow*>(data), 1.0 / 1.1); }
    static void onActionZoomReset(GSimpleAction*, GVariant*, gpointer data) { changeZoom(static_cast<BrowserWindow*>(data), 0.0); }
    static void onActionSettings(GSimpleAction*, GVariant*, gpointer data)
    {
        auto* self = static_cast<BrowserWindow*>(data);
        if (!self || self->closing_)
            return;
        if (self->shieldPopover_)
            gtk_popover_popdown(GTK_POPOVER(self->shieldPopover_));
        self->openSettings();
    }
    static void onActionHistory(GSimpleAction*, GVariant*, gpointer data) { static_cast<BrowserWindow*>(data)->openHistory(); }
    static void onActionQuit(GSimpleAction*, GVariant*, gpointer data)
    {
        auto* self = static_cast<BrowserWindow*>(data);
        if (self && self->window_)
            gtk_window_close(self->window_);
    }

    // ---- state -------------------------------------------------------------------------------

    gwb::UnixPaths paths_;
    gwb::UnixShield shield_;
    HistoryStore history_;
    std::shared_ptr<bool> alive_;
    GtkApplication* app_ = nullptr;
    GtkWindow* window_ = nullptr;
    GtkWidget* headerBar_ = nullptr;
    GtkWidget* tabStrip_ = nullptr;
    GtkWidget* stack_ = nullptr;
    GtkWidget* backButton_ = nullptr;
    GtkWidget* forwardButton_ = nullptr;
    GtkWidget* reloadButton_ = nullptr;
    GtkWidget* reloadLabel_ = nullptr;
    GtkWidget* addressEntry_ = nullptr;
    GtkWidget* shieldButton_ = nullptr;
    GtkWidget* menuButton_ = nullptr;
    GtkWidget* progressRevealer_ = nullptr;
    GtkWidget* progressBar_ = nullptr;
    GtkWidget* bannerRevealer_ = nullptr;
    GtkWidget* bannerLabel_ = nullptr;
    GtkWidget* shieldPopover_ = nullptr;
    GtkWidget* settingsWindow_ = nullptr;
    GtkWidget* historyWindow_ = nullptr;
    std::vector<std::unique_ptr<Tab>> tabs_;
    std::vector<PendingOpen> pendingOpens_;
    std::vector<int> pendingCloseIds_;
    int activeIndex_ = -1;
    int nextTabId_ = 1;
    std::string pendingAction_;
    guint bannerTimer_ = 0;
    guint closeIdle_ = 0;
    guint openIdle_ = 0;
    guint actionIdle_ = 0;
    bool closing_ = false;
};

std::unique_ptr<BrowserWindow> gWindow;

void onActivate(GtkApplication* app, gpointer)
{
    if (gWindow) {
        gtk_window_present(gWindow->window());
        return;
    }
    gWindow = std::make_unique<BrowserWindow>(app);
    gtk_window_present(gWindow->window());
    gWindow->focusActiveContent();
}

} // namespace

int main(int argc, char** argv)
{
    GtkApplication* app = gtk_application_new("com.webkitbrowser.gwb", G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(app, "activate", G_CALLBACK(onActivate), nullptr);
    int status = g_application_run(G_APPLICATION(app), argc, argv);
    gWindow.reset();
    g_object_unref(app);
    return status;
}
