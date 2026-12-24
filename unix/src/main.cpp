// Unix-like frontend: a native X11 (Xlib + cairo) window with Firefox-style tabs in a
// client-side title bar. No Qt, no GTK, no WPEPlatformGTK. Every page is a WPE WebKit view from
// engine/unix/engine_wpe.cpp using the custom X11 WPEPlatform display in engine/unix/wpe_x11.cpp.
// The browser chrome is drawn directly with cairo; web frames are painted by the engine into the
// X11 window. Shared core code provides URL handling, settings, history, the start page and GWB
// Shield filter compilation.
// Project headers first: Xlib defines macros such as Bool and Status that clash with the
// shared core headers (browser::Json::Type::Bool).
#include "browser/engine.hpp"
#include "browser/history.hpp"
#include "browser/json.hpp"
#include "browser/page_scripts.hpp"
#include "browser/settings.hpp"
#include "browser/url.hpp"
#include "browser/util.hpp"
#include "shield.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/Xatom.h>
#include <cairo/cairo-xlib.h>
#include <cairo/cairo.h>
#include <glib.h>
#include <glib-unix.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace browser;

// ---------------------------------------------------------------------------------------------
// Small drawing helpers
// ---------------------------------------------------------------------------------------------

struct Rect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    bool contains(int px, int py) const { return w > 0 && h > 0 && px >= x && py >= y && px < x + w && py < y + h; }
    bool valid() const { return w > 0 && h > 0; }
};

struct TabRect {
    Rect rect;
    Rect close;
    int id = 0;
};

static void setColor(cairo_t* cr, unsigned int rgb, double alpha = 1.0)
{
    cairo_set_source_rgba(cr, ((rgb >> 16) & 0xff) / 255.0, ((rgb >> 8) & 0xff) / 255.0, (rgb & 0xff) / 255.0, alpha);
}

static void fillRect(cairo_t* cr, const Rect& r, unsigned int rgb, double alpha = 1.0)
{
    if (!r.valid())
        return;
    setColor(cr, rgb, alpha);
    cairo_rectangle(cr, r.x, r.y, r.w, r.h);
    cairo_fill(cr);
}

static void roundedPath(cairo_t* cr, double x, double y, double w, double h, double radius)
{
    double r = std::min(radius, std::min(w, h) / 2.0);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2.0, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2.0);
    cairo_arc(cr, x + r, y + h - r, r, G_PI / 2.0, G_PI);
    cairo_arc(cr, x + r, y + r, r, G_PI, 3.0 * G_PI / 2.0);
    cairo_close_path(cr);
}

static void fillRoundedRect(cairo_t* cr, const Rect& r, double radius, unsigned int rgb, double alpha = 1.0)
{
    if (!r.valid())
        return;
    roundedPath(cr, r.x, r.y, r.w, r.h, radius);
    setColor(cr, rgb, alpha);
    cairo_fill(cr);
}

static void strokeRoundedRect(cairo_t* cr, const Rect& r, double radius, double lineWidth, unsigned int rgb, double alpha = 1.0)
{
    if (!r.valid())
        return;
    roundedPath(cr, r.x, r.y, r.w, r.h, radius);
    setColor(cr, rgb, alpha);
    cairo_set_line_width(cr, lineWidth);
    cairo_stroke(cr);
}

static void selectFont(cairo_t* cr, double size, bool bold, bool italic = false)
{
    cairo_select_font_face(cr, "sans-serif",
        italic ? CAIRO_FONT_SLANT_ITALIC : CAIRO_FONT_SLANT_NORMAL,
        bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, size);
}

static double textWidth(cairo_t* cr, const std::string& text)
{
    cairo_text_extents_t ext;
    cairo_text_extents(cr, text.c_str(), &ext);
    return ext.x_advance;
}

static double baselineFor(const Rect& r, double ascent, double descent)
{
    return r.y + (r.h - (ascent + descent)) / 2.0 + ascent;
}

// Truncate a UTF-8 string on a code point boundary and append an ellipsis when needed.
static std::string ellipsize(cairo_t* cr, const std::string& text, double maxWidth)
{
    if (maxWidth <= 0)
        return std::string();
    if (textWidth(cr, text) <= maxWidth)
        return text;
    std::string suffix = "\xe2\x80\xa6";
    double suffixWidth = textWidth(cr, suffix);
    if (suffixWidth >= maxWidth)
        return suffix;
    size_t length = text.size();
    while (length > 0) {
        --length;
        while (length > 0 && (static_cast<unsigned char>(text[length]) & 0xC0) == 0x80)
            --length;
        std::string candidate = text.substr(0, length) + suffix;
        if (textWidth(cr, candidate) <= maxWidth)
            return candidate;
    }
    return suffix;
}

static void drawTextEllipsized(cairo_t* cr, const Rect& area, const std::string& text, double size, bool bold, bool italic,
    unsigned int rgb, int padding, double alpha = 1.0)
{
    if (!area.valid() || text.empty())
        return;
    selectFont(cr, size, bold, italic);
    cairo_font_extents_t fe;
    cairo_font_extents(cr, &fe);
    std::string clipped = ellipsize(cr, text, area.w - 2.0 * padding);
    setColor(cr, rgb, alpha);
    cairo_move_to(cr, area.x + padding, baselineFor(area, fe.ascent, fe.descent));
    cairo_show_text(cr, clipped.c_str());
}

static void drawTextCentered(cairo_t* cr, const Rect& area, const std::string& text, double size, bool bold, unsigned int rgb,
    double alpha = 1.0)
{
    if (!area.valid())
        return;
    selectFont(cr, size, bold);
    cairo_font_extents_t fe;
    cairo_font_extents(cr, &fe);
    double width = textWidth(cr, text);
    setColor(cr, rgb, alpha);
    cairo_move_to(cr, area.x + (area.w - width) / 2.0, baselineFor(area, fe.ascent, fe.descent));
    cairo_show_text(cr, text.c_str());
}

static void drawTextLeft(cairo_t* cr, const Rect& area, const std::string& text, double size, bool bold, unsigned int rgb,
    int padding = 8, double alpha = 1.0)
{
    if (!area.valid())
        return;
    selectFont(cr, size, bold);
    cairo_font_extents_t fe;
    cairo_font_extents(cr, &fe);
    setColor(cr, rgb, alpha);
    cairo_move_to(cr, area.x + padding, baselineFor(area, fe.ascent, fe.descent));
    cairo_show_text(cr, text.c_str());
}

static std::vector<std::string> wrapText(cairo_t* cr, const std::string& text, double size, double maxWidth, size_t maxLines)
{
    selectFont(cr, size, false);
    cairo_font_extents_t fe;
    cairo_font_extents(cr, &fe);
    std::vector<std::string> lines;
    if (maxWidth <= 4 || maxLines == 0)
        return lines;
    std::string current;
    auto pushCurrent = [&]() {
        lines.push_back(current);
        current.clear();
    };
    size_t i = 0;
    while (i < text.size() && lines.size() < maxLines) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        if (c == '\n') {
            pushCurrent();
            ++i;
            continue;
        }
        if (c == '\r') {
            ++i;
            continue;
        }
        // Copy one UTF-8 code point.
        size_t length = 1;
        if (c >= 0xF0)
            length = 4;
        else if (c >= 0xE0)
            length = 3;
        else if (c >= 0xC0)
            length = 2;
        if (i + length > text.size())
            length = 1;
        std::string next = current + text.substr(i, length);
        if (!current.empty() && textWidth(cr, next) > maxWidth) {
            pushCurrent();
            if (lines.size() >= maxLines)
                break;
            if (text[i] == ' ')
                ++i;
            else
                i += length;
            continue;
        }
        current = next;
        i += length;
    }
    if (lines.size() < maxLines && (!current.empty() || text.empty()))
        lines.push_back(current);
    if (lines.size() == maxLines && i < text.size() && !lines.empty())
        lines.back() = ellipsize(cr, lines.back() + "\xe2\x80\xa6", maxWidth);
    return lines;
}

static int drawWrappedText(cairo_t* cr, const std::string& text, int x, int y, int maxWidth, size_t maxLines, double size,
    double lineHeight, unsigned int rgb, double alpha = 1.0)
{
    auto lines = wrapText(cr, text, size, maxWidth, maxLines);
    selectFont(cr, size, false);
    setColor(cr, rgb, alpha);
    cairo_font_extents_t fe;
    cairo_font_extents(cr, &fe);
    int drawY = y;
    for (const auto& line : lines) {
        cairo_move_to(cr, x, drawY + fe.ascent);
        cairo_show_text(cr, line.c_str());
        drawY += static_cast<int>(lineHeight);
    }
    return drawY;
}

static void drawPanel(cairo_t* cr, const Rect& r)
{
    fillRoundedRect(cr, r, 10, 0xffffff);
    strokeRoundedRect(cr, r, 10, 1, 0xb9b9c6);
}

// ---------------------------------------------------------------------------------------------
// Browser window
// ---------------------------------------------------------------------------------------------

struct Tab {
    int id = 0;
    bool privateMode = false;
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
    bool active = false;
    ScriptDialogType type = ScriptDialogType::Alert;
    std::string title;
    std::string message;
    std::string text;
    bool field = false;
    bool accepted = false;
    GMainLoop* loop = nullptr;
};

class BrowserWindow {
public:
    enum class Overlay { NoOverlay, Menu, Shield, Settings, History, Dialog };
    enum class Focus { Web, Address, SettingsField, DialogField };
    enum class SettingField { NoField, Homepage, UserAgent };
    enum class ToggleSetting { JavaScript, Popups, Tracking, Shield, RestoreSession, ClearOnExit };

    static constexpr int kSettingRows = 9;
    enum MenuAction { MenuNewTab = 0, MenuNewPrivateTab, MenuHistory, MenuSettings, MenuQuit, MenuActionCount };

    explicit BrowserWindow(const std::string& initialUrl)
        : paths_(gwb::resolveUnixPaths())
        , shield_(paths_)
        , history_(util::pathJoin(paths_.dataDir, "history.json"), false)
        , alive_(std::make_shared<bool>(true))
    {
        shield_.loadRules();
        history_.load();
        dpy_ = XOpenDisplay(nullptr);
        if (!dpy_)
            throw std::runtime_error("cannot open the X11 display (is DISPLAY set?)");
        screen_ = DefaultScreen(dpy_);
        root_ = RootWindow(dpy_, screen_);
        initAtoms();
        createWindow();
        layout();
        restoreSession(initialUrl);
        XMapRaised(dpy_, win_);
        XFlush(dpy_);
        focusActiveContent();
    }

    ~BrowserWindow()
    {
        if (alive_)
            *alive_ = false;
        closing_ = true;
        removeSource(bannerTimer_);
        removeSource(closeIdle_);
        removeSource(openIdle_);
        removeSource(actionIdle_);
        removeSource(redrawIdle_);
        removeSource(shutdownIdle_);
        for (auto& tab : tabs_) {
            removeSource(tab->crashTimer);
        }
        tabs_.clear();
        if (loop_) {
            g_main_loop_unref(loop_);
            loop_ = nullptr;
        }
        if (watchSource_) {
            g_source_destroy(watchSource_);
            watchSource_ = nullptr;
        }
    }

    void run()
    {
        loop_ = g_main_loop_new(nullptr, FALSE);
        watchSource_ = g_unix_fd_source_new(ConnectionNumber(dpy_), static_cast<GIOCondition>(G_IO_IN | G_IO_HUP | G_IO_ERR));
        g_source_set_callback(watchSource_, &BrowserWindow::onX11Ready, this, nullptr);
        g_source_attach(watchSource_, nullptr);
        requestRedraw();
        g_main_loop_run(loop_);
    }

private:
    // ---- atoms, window, CSD --------------------------------------------------------------------

    void initAtoms()
    {
        wmProtocols_ = XInternAtom(dpy_, "WM_PROTOCOLS", False);
        wmDelete_ = XInternAtom(dpy_, "WM_DELETE_WINDOW", False);
        netSupported_ = XInternAtom(dpy_, "_NET_SUPPORTED", False);
        netWmState_ = XInternAtom(dpy_, "_NET_WM_STATE", False);
        netWmStateMaxVert_ = XInternAtom(dpy_, "_NET_WM_STATE_MAXIMIZED_VERT", False);
        netWmStateMaxHorz_ = XInternAtom(dpy_, "_NET_WM_STATE_MAXIMIZED_HORZ", False);
        netWmMoveresize_ = XInternAtom(dpy_, "_NET_WM_MOVERESIZE", False);
        netWmName_ = XInternAtom(dpy_, "_NET_WM_NAME", False);
        motifHints_ = XInternAtom(dpy_, "_MOTIF_WM_HINTS", False);
        utf8String_ = XInternAtom(dpy_, "UTF8_STRING", False);
    }

    bool wmSupports(Atom feature) const
    {
        Atom actualType = None;
        int actualFormat = 0;
        unsigned long nItems = 0;
        unsigned long bytesAfter = 0;
        unsigned char* data = nullptr;
        if (XGetWindowProperty(dpy_, root_, netSupported_, 0, 4096, False, XA_ATOM, &actualType, &actualFormat, &nItems,
                &bytesAfter, &data) != Success || !data)
            return false;
        bool found = false;
        for (unsigned long i = 0; i < nItems; ++i) {
            if (static_cast<Atom>(reinterpret_cast<unsigned long*>(data)[i]) == feature) {
                found = true;
                break;
            }
        }
        XFree(data);
        return found;
    }

    void createWindow()
    {
        XSetWindowAttributes attrs;
        std::memset(&attrs, 0, sizeof(attrs));
        attrs.background_pixel = 0xffffff;
        attrs.border_pixel = 0;
        attrs.event_mask = ExposureMask | StructureNotifyMask | KeyPressMask | KeyReleaseMask | ButtonPressMask
            | ButtonReleaseMask | PointerMotionMask | EnterWindowMask | LeaveWindowMask | FocusChangeMask | PropertyChangeMask;
        win_ = XCreateWindow(dpy_, root_, 80, 60, static_cast<unsigned int>(width_), static_cast<unsigned int>(height_), 0,
            CopyFromParent, InputOutput, CopyFromParent, CWBackPixel | CWBorderPixel | CWEventMask, &attrs);
        XSetWMProtocols(dpy_, win_, &wmDelete_, 1);
        XStoreName(dpy_, win_, "GWB");
        XClassHint classHint;
        classHint.res_name = const_cast<char*>("gwb");
        classHint.res_class = const_cast<char*>("GWB");
        XSetClassHint(dpy_, win_, &classHint);
        XSizeHints* sizeHints = XAllocSizeHints();
        if (sizeHints) {
            sizeHints->flags = PMinSize;
            sizeHints->min_width = 480;
            sizeHints->min_height = 360;
            XSetWMNormalHints(dpy_, win_, sizeHints);
            XFree(sizeHints);
        }

        // Firefox-style client-side title bar when the window manager supports EWMH move/resize.
        csd_ = wmSupports(netWmMoveresize_) && wmSupports(netWmState_);
        if (csd_) {
            unsigned long hints[5] = { 2, 0, 0, 0, 0 }; // flags = decorations, decorations = 0
            XChangeProperty(dpy_, win_, motifHints_, motifHints_, 32, PropModeReplace, reinterpret_cast<unsigned char*>(hints), 5);
        }
        native_.display = dpy_;
        native_.window = static_cast<unsigned long>(win_);
        updateMaximizedState();
    }

    void setWindowTitle(const std::string& title)
    {
        if (!win_ || title == windowTitle_)
            return;
        windowTitle_ = title;
        XStoreName(dpy_, win_, title.c_str());
        XChangeProperty(dpy_, win_, netWmName_, utf8String_, 8, PropModeReplace,
            reinterpret_cast<const unsigned char*>(title.data()), static_cast<int>(title.size()));
    }

    void updateMaximizedState()
    {
        Atom actualType = None;
        int actualFormat = 0;
        unsigned long nItems = 0;
        unsigned long bytesAfter = 0;
        unsigned char* data = nullptr;
        bool maximized = false;
        if (XGetWindowProperty(dpy_, win_, netWmState_, 0, 64, False, XA_ATOM, &actualType, &actualFormat, &nItems, &bytesAfter,
                &data) == Success && data) {
            for (unsigned long i = 0; i < nItems; ++i) {
                Atom atom = static_cast<Atom>(reinterpret_cast<unsigned long*>(data)[i]);
                if (atom == netWmStateMaxVert_ || atom == netWmStateMaxHorz_)
                    maximized = true;
            }
            XFree(data);
        }
        if (maximized != maximized_) {
            maximized_ = maximized;
            requestRedraw();
        }
    }

    void toggleMaximize()
    {
        if (!csd_)
            return;
        XEvent message;
        std::memset(&message, 0, sizeof(message));
        message.xclient.type = ClientMessage;
        message.xclient.window = win_;
        message.xclient.message_type = netWmState_;
        message.xclient.format = 32;
        message.xclient.data.l[0] = maximized_ ? 0 : 1; // _NET_WM_STATE_REMOVE / ADD
        message.xclient.data.l[1] = static_cast<long>(netWmStateMaxVert_);
        message.xclient.data.l[2] = static_cast<long>(netWmStateMaxHorz_);
        message.xclient.data.l[3] = 1;
        XSendEvent(dpy_, root_, False, SubstructureRedirectMask | SubstructureNotifyMask, &message);
        XFlush(dpy_);
    }

    void sendMoveResize(unsigned int button)
    {
        Window rootReturn = 0;
        Window childReturn = 0;
        int rootX = 0;
        int rootY = 0;
        int winX = 0;
        int winY = 0;
        unsigned int mask = 0;
        if (!XQueryPointer(dpy_, win_, &rootReturn, &childReturn, &rootX, &rootY, &winX, &winY, &mask))
            return;
        XEvent message;
        std::memset(&message, 0, sizeof(message));
        message.xclient.type = ClientMessage;
        message.xclient.window = win_;
        message.xclient.message_type = netWmMoveresize_;
        message.xclient.format = 32;
        message.xclient.data.l[0] = rootX;
        message.xclient.data.l[1] = rootY;
        message.xclient.data.l[2] = 8; // _NET_WM_MOVERESIZE_MOVE
        message.xclient.data.l[3] = static_cast<long>(button);
        message.xclient.data.l[4] = 1; // application source indication
        XSendEvent(dpy_, root_, False, SubstructureRedirectMask | SubstructureNotifyMask, &message);
        XFlush(dpy_);
    }

    // ---- event loop and redraw scheduling -------------------------------------------------------

    static gboolean onX11Ready(gpointer data)
    {
        auto* self = static_cast<BrowserWindow*>(data);
        self->processEvents();
        return self->closing_ ? G_SOURCE_REMOVE : G_SOURCE_CONTINUE;
    }

    void processEvents()
    {
        while (XPending(dpy_) > 0 && !closing_) {
            XEvent event;
            XNextEvent(dpy_, &event);
            handleEvent(event);
        }
        if (dpy_)
            XFlush(dpy_);
    }

    void requestRedraw()
    {
        if (closing_ || redrawIdle_)
            return;
        needRedraw_ = true;
        redrawIdle_ = g_idle_add(&BrowserWindow::onRedrawIdle, this);
    }

    static gboolean onRedrawIdle(gpointer data)
    {
        auto* self = static_cast<BrowserWindow*>(data);
        self->redrawIdle_ = 0;
        if (!self->closing_ && self->needRedraw_) {
            self->needRedraw_ = false;
            self->draw();
        }
        return G_SOURCE_REMOVE;
    }

    static void removeSource(guint& id)
    {
        if (id) {
            g_source_remove(id);
            id = 0;
        }
    }

    // ---- layout ----------------------------------------------------------------------------------

    void layout()
    {
        tabBarR_ = { 0, 0, width_, kTabBarHeight };
        toolbarR_ = { 0, kTabBarHeight, width_, kToolbarHeight };
        progressR_ = { 0, kTabBarHeight + kToolbarHeight - 3, width_, 3 };
        int bannerHeight = banner_.empty() ? 0 : kToolbarHeight - 14;
        bannerR_ = { 0, kTabBarHeight + kToolbarHeight, width_, bannerHeight };
        int contentY = kTabBarHeight + kToolbarHeight + bannerHeight;
        contentR_ = { 0, contentY, width_, std::max(0, height_ - contentY) };

        if (csd_) {
            closeR_ = { width_ - 40, 0, 40, kTabBarHeight };
            maxR_ = { width_ - 80, 0, 40, kTabBarHeight };
            minR_ = { width_ - 120, 0, 40, kTabBarHeight };
        } else {
            closeR_ = maxR_ = minR_ = Rect();
        }

        int tabsX = csd_ ? 6 : 4;
        int tabsRight = width_ - (csd_ ? 124 : 6) - 34;
        int available = std::max(40, tabsRight - tabsX);
        int count = static_cast<int>(tabs_.size());
        int tabWidth = count > 0 ? std::min(210, std::max(1, available / count)) : 0;
        if (count > 0 && tabWidth * count > available)
            tabWidth = std::max(1, available / count);
        int x = tabsX;
        tabRects_.clear();
        for (const auto& tab : tabs_) {
            Rect rect { x, 0, tabWidth, kTabBarHeight };
            Rect close { x + tabWidth - 24, (kTabBarHeight - 20) / 2, 20, 20 };
            tabRects_.push_back(TabRect { rect, close, tab->id });
            x += tabWidth;
        }
        plusR_ = { std::min(x + 2, std::max(tabsX, width_ - (csd_ ? 124 : 0) - 32)), 0, 28, kTabBarHeight };

        int buttonY = kTabBarHeight + (kToolbarHeight - 32) / 2;
        int bx = 6;
        backR_ = { bx, buttonY, 32, 32 };
        forwardR_ = { bx + 34, buttonY, 32, 32 };
        reloadR_ = { bx + 68, buttonY, 32, 32 };
        homeR_ = { bx + 102, buttonY, 32, 32 };
        menuR_ = { width_ - 40, buttonY, 32, 32 };
        shieldR_ = { menuR_.x - 4 - 72, buttonY, 72, 32 };
        int addressX = homeR_.x + homeR_.w + 6;
        int addressW = std::max(60, shieldR_.x - 6 - addressX);
        addressR_ = { addressX, buttonY, addressW, 32 };

        if (overlay_ != Overlay::NoOverlay)
            layoutOverlay();
    }

    void syncActiveBounds()
    {
        Tab* tab = activeTab();
        if (tab && tab->engine && contentR_.valid())
            tab->engine->setBounds(contentR_.x, contentR_.y, contentR_.w, contentR_.h);
    }

    void layoutOverlay()
    {
        if (overlay_ == Overlay::Menu)
            computeMenuLayout();
        else if (overlay_ == Overlay::Shield)
            computeShieldLayout();
        else if (overlay_ == Overlay::Settings)
            computeSettingsLayout();
        else if (overlay_ == Overlay::History)
            computeHistoryLayout();
        else if (overlay_ == Overlay::Dialog)
            computeDialogLayout();
    }

    void computeMenuLayout()
    {
        int w = 220;
        int itemHeight = 32;
        int separatorHeight = 7;
        int height = 5 * itemHeight + 2 * separatorHeight + 8;
        int x = std::max(4, std::min(width_ - w - 4, menuR_.x + menuR_.w - w));
        int y = toolbarR_.y + toolbarR_.h + 2;
        menuPanelR_ = { x, y, w, height };
        for (Rect& action : menuActionRects_)
            action = Rect();
        int cursorY = y + 4;
        for (int action = 0; action < MenuActionCount; ++action) {
            menuActionRects_[action] = { x + 4, cursorY, w - 8, itemHeight - 4 };
            cursorY += itemHeight;
            if (action == MenuNewPrivateTab || action == MenuSettings)
                cursorY += separatorHeight;
        }
    }

    void computeShieldLayout()
    {
        int w = 320;
        int h = 236;
        int x = std::max(4, std::min(width_ - w - 4, shieldR_.x + shieldR_.w - w));
        int y = toolbarR_.y + toolbarR_.h + 2;
        shieldPanelR_ = { x, y, w, h };
        shieldSiteR_ = { x + 10, y + 48, w - 20, 30 };
        shieldGlobalR_ = { x + 10, y + 82, w - 20, 30 };
        shieldUpdateR_ = { x + 10, y + h - 78, w - 20, 30 };
        shieldSettingsR_ = { x + 10, y + h - 42, w - 20, 30 };
    }

    int settingsRowHeight_ = 34;

    void computeSettingsLayout()
    {
        int w = std::min(600, std::max(300, width_ - 24));
        int h = std::min(470, std::max(260, height_ - 24));
        int x = (width_ - w) / 2;
        int y = std::max(8, (height_ - h) / 2);
        settingsPanelR_ = { x, y, w, h };
        settingsRowHeight_ = std::max(24, std::min(34, (h - 44 - 52) / kSettingRows));
        for (int i = 0; i < kSettingRows; ++i) {
            settingsRowR_[i] = { x + 12, y + 44 + i * settingsRowHeight_, w - 24, settingsRowHeight_ };
        }
        int fieldX = x + std::max(170, w / 2 - 10);
        settingsFieldR_[0] = { fieldX, settingsRowR_[1].y + 3, x + w - 22 - fieldX, settingsRowHeight_ - 6 };
        settingsFieldR_[1] = { fieldX, settingsRowR_[2].y + 3, x + w - 22 - fieldX, settingsRowHeight_ - 6 };
        int footerY = y + h - 46;
        settingsClearR_ = { x + 12, footerY + 8, 160, 30 };
        settingsDoneR_ = { x + w - 12 - 90, footerY + 8, 90, 30 };
    }

    int historyRowHeight_ = 30;
    int historyScroll_ = 0;
    std::vector<HistoryEntry> historyEntries_;

    void computeHistoryLayout()
    {
        int w = std::min(690, std::max(320, width_ - 24));
        int h = std::min(520, std::max(280, height_ - 24));
        int x = (width_ - w) / 2;
        int y = std::max(8, (height_ - h) / 2);
        historyPanelR_ = { x, y, w, h };
        historyListR_ = { x + 10, y + 44, w - 20, h - 44 - 52 };
        historyClearR_ = { x + 12, y + h - 42, 140, 30 };
        historyCloseR_ = { x + w - 12 - 90, y + h - 42, 90, 30 };
        historyRowHeight_ = 30;
    }

    void computeDialogLayout()
    {
        int w = std::min(480, std::max(300, width_ - 30));
        int h = dialog_.field ? 236 : 200;
        int x = (width_ - w) / 2;
        int y = std::max(8, (height_ - h) / 2);
        dialogPanelR_ = { x, y, w, h };
        dialogFieldR_ = dialog_.field ? Rect { x + 20, y + h - 112, w - 40, 30 } : Rect();
        int buttonY = y + h - 48;
        bool hasCancel = dialog_.type != ScriptDialogType::Alert;
        dialogOkR_ = { x + w - 20 - 86, buttonY, 86, 30 };
        dialogCancelR_ = hasCancel ? Rect { dialogOkR_.x - 8 - 86, buttonY, 86, 30 } : Rect();
    }

    // ---- tabs, engines, navigation ---------------------------------------------------------------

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
        std::string target = url;
        if (!target.empty() && !isStartPageUrl(target)) {
            AddressInput input = classifyInput(target, shield_.settings.searchEngine);
            target = input.kind == InputKind::StartPage || input.url.empty() ? std::string(kStartPageUrl) : input.url;
        }
        tab->pendingUrl = target.empty() ? std::string(kStartPageUrl) : target;
        tab->url = tab->pendingUrl;
        tab->title = isStartPageUrl(tab->url) ? std::string("Start Page") : hostFromUrl(tab->url);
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
                requestRedraw();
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
                tab->url = kStartPageUrl; // loadHtml() for the start page reports about:blank on some builds
            else
                tab->url = url;
            if (!isStartPageUrl(tab->url) && url != "about:blank")
                tab->pendingUrl = url;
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
                requestRedraw();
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
        cb.onNeedsRepaint = [this, tabId]() {
            if (closing_)
                return;
            Tab* tab = findTab(tabId);
            if (isActive(tab))
                requestRedraw();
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
                removeSource(tab->crashTimer);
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
        options.nativeDisplay = dpy_;
        try {
            tab.engine = createBrowserEngine(options);
        } catch (const std::exception& exception) {
            showBanner(std::string("Could not start the WPE engine: ") + exception.what(), true, 0);
            return false;
        }
        tab.engine->setCallbacks(makeCallbacks(tab.id));
        tab.engine->attachTo(NativeHandle(&native_));
        layout();
        tab.engine->setBounds(contentR_.x, contentR_.y, contentR_.w, contentR_.h);
        tab.engine->setVisible(false);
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
        data.lean = true;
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
        layout();
        for (std::size_t i = 0; i < tabs_.size(); ++i) {
            Tab& item = *tabs_[i];
            bool selected = static_cast<int>(i) == index;
            if (item.engine) {
                if (selected)
                    item.engine->setBounds(contentR_.x, contentR_.y, contentR_.w, contentR_.h);
                item.engine->setVisible(selected);
            }
        }
        overlay_ = Overlay::NoOverlay;
        settingsField_ = SettingField::NoField;
        focus_ = Focus::Web;
        addressSelectAll_ = false;
        updateChrome();
        if (tab->engine)
            tab->engine->setFocus();
        requestRedraw();
    }

    void closeTab(int index)
    {
        if (closing_ || index < 0 || index >= static_cast<int>(tabs_.size()))
            return;
        bool wasActive = index == activeIndex_;
        std::unique_ptr<Tab> owned = std::move(tabs_[static_cast<std::size_t>(index)]);
        tabs_.erase(tabs_.begin() + index);
        removeSource(owned->crashTimer);
        owned->engine.reset();
        if (tabs_.empty()) {
            activeIndex_ = -1;
            requestClose();
            return;
        }
        if (wasActive) {
            activeIndex_ = -1;
            int next = std::min(index, static_cast<int>(tabs_.size()) - 1);
            selectTab(next);
        } else if (index < activeIndex_) {
            --activeIndex_;
            requestRedraw();
        }
    }

    void scheduleCloseTab(int id)
    {
        pendingCloseIds_.push_back(id);
        if (!closeIdle_)
            closeIdle_ = g_idle_add(&BrowserWindow::onCloseTabIdle, this);
    }

    void scheduleOpenUrl(const std::string& url, bool privateMode, bool focusAddress)
    {
        pendingOpens_.push_back(PendingOpen { url, privateMode, focusAddress });
        if (!openIdle_)
            openIdle_ = g_idle_add(&BrowserWindow::onOpenUrlIdle, this);
    }

    void scheduleAction(const std::string& action)
    {
        pendingAction_ = action;
        if (!actionIdle_)
            actionIdle_ = g_idle_add(&BrowserWindow::onActionIdle, this);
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

    // ---- dialogs ---------------------------------------------------------------------------------

    bool runScriptDialog(const ScriptDialogRequest& request, bool& accepted, std::string& response)
    {
        if (closing_)
            return false;
        dialog_ = DialogState();
        dialog_.active = true;
        dialog_.type = request.type;
        dialog_.message = request.message;
        dialog_.text = request.defaultText;
        dialog_.field = request.type == ScriptDialogType::Prompt;
        if (request.type == ScriptDialogType::Confirm)
            dialog_.title = "Confirm";
        else if (request.type == ScriptDialogType::Prompt)
            dialog_.title = "Prompt";
        else if (request.type == ScriptDialogType::BeforeUnload)
            dialog_.title = "Leave site?";
        else
            dialog_.title = "Alert";
        overlay_ = Overlay::Dialog;
        focus_ = Focus::DialogField;
        if (activeTab() && activeTab()->engine)
            activeTab()->engine->releaseFocus();
        computeDialogLayout();
        requestRedraw();
        dialog_.loop = g_main_loop_new(nullptr, FALSE);
        g_main_loop_run(dialog_.loop);
        accepted = dialog_.accepted;
        response = dialog_.field && dialog_.accepted ? dialog_.text : std::string();
        g_main_loop_unref(dialog_.loop);
        dialog_.loop = nullptr;
        dialog_.active = false;
        if (pendingShutdown_ || closing_) {
            // The host asked to close the window while the dialog was open. The idle callback
            // scheduled by requestClose shuts down after WebKit's dialog callback returns.
            accepted = false;
            response.clear();
            return false;
        }
        overlay_ = Overlay::NoOverlay;
        focus_ = Focus::Web;
        if (activeTab() && activeTab()->engine)
            activeTab()->engine->setFocus();
        requestRedraw();
        return true;
    }

    void finishDialog(bool accepted)
    {
        dialog_.accepted = accepted;
        if (dialog_.loop && g_main_loop_is_running(dialog_.loop))
            g_main_loop_quit(dialog_.loop);
    }

    // ---- chrome updates and settings -------------------------------------------------------------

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

    void toggleSetting(ToggleSetting which)
    {
        auto& settings = shield_.settings;
        switch (which) {
        case ToggleSetting::JavaScript:
            settings.enableJavaScript = !settings.enableJavaScript;
            shield_.saveSettings();
            applySettingsToTabs();
            break;
        case ToggleSetting::Popups:
            settings.blockPopups = !settings.blockPopups;
            shield_.saveSettings();
            applySettingsToTabs();
            break;
        case ToggleSetting::Tracking:
            settings.blockCrossSiteTracking = !settings.blockCrossSiteTracking;
            shield_.saveSettings();
            applySettingsToTabs();
            break;
        case ToggleSetting::Shield:
            settings.enableContentBlocker = !settings.enableContentBlocker;
            shield_.saveSettings();
            applyRulesToTabs(true);
            break;
        case ToggleSetting::RestoreSession:
            settings.restoreSession = !settings.restoreSession;
            shield_.saveSettings();
            break;
        case ToggleSetting::ClearOnExit:
            settings.clearOnExit = !settings.clearOnExit;
            shield_.saveSettings();
            break;
        }
        requestRedraw();
    }

    void commitSettingsField()
    {
        if (settingsField_ == SettingField::Homepage) {
            shield_.settings.homepage = util::trim(settingsFieldText_);
            shield_.saveSettings();
        } else if (settingsField_ == SettingField::UserAgent) {
            shield_.settings.userAgent = sanitizeUserAgent(settingsFieldText_);
            shield_.saveSettings();
            applySettingsToTabs();
        }
        settingsField_ = SettingField::NoField;
        settingsFieldText_.clear();
        settingsSelectAll_ = false;
    }

    void setSettingsField(SettingField field)
    {
        if (settingsField_ == field)
            return;
        commitSettingsField();
        settingsField_ = field;
        if (field == SettingField::Homepage)
            settingsFieldText_ = shield_.settings.homepage;
        else if (field == SettingField::UserAgent)
            settingsFieldText_ = shield_.settings.userAgent;
        else
            settingsFieldText_.clear();
        focus_ = Focus::SettingsField;
        settingsSelectAll_ = true;
        requestRedraw();
    }

    // ---- overlay management ----------------------------------------------------------------------

    void notifyPointerLeftContent()
    {
        Tab* tab = activeTab();
        if (tab && tab->engine) {
            XEvent leave;
            std::memset(&leave, 0, sizeof(leave));
            leave.type = LeaveNotify;
            leave.xcrossing.window = win_;
            tab->engine->handleNativeEvent(&leave);
        }
    }

    void openOverlay(Overlay overlay)
    {
        if (overlay_ == Overlay::Dialog)
            return;
        if (overlay_ == Overlay::Settings)
            commitSettingsField();
        if (focus_ == Focus::Web)
            notifyPointerLeftContent();
        if (activeTab() && activeTab()->engine)
            activeTab()->engine->releaseFocus();
        overlay_ = overlay;
        settingsField_ = SettingField::NoField;
        addressSelectAll_ = false;
        if (overlay == Overlay::History) {
            historyEntries_ = history_.recent(200);
            historyScroll_ = 0;
        }
        layoutOverlay();
        requestRedraw();
    }

    void closeOverlay()
    {
        if (overlay_ == Overlay::Dialog)
            return;
        if (overlay_ == Overlay::Settings)
            commitSettingsField();
        overlay_ = Overlay::NoOverlay;
        settingsField_ = SettingField::NoField;
        if (focus_ == Focus::Web && activeTab() && activeTab()->engine)
            activeTab()->engine->setFocus();
        requestRedraw();
    }

    void toggleOverlay(Overlay overlay)
    {
        if (overlay_ == overlay)
            closeOverlay();
        else
            openOverlay(overlay);
    }

    void focusAddressBar()
    {
        Tab* tab = activeTab();
        if (tab && tab->engine && focus_ == Focus::Web)
            tab->engine->releaseFocus();
        overlay_ = Overlay::NoOverlay;
        settingsField_ = SettingField::NoField;
        focus_ = Focus::Address;
        if (tab) {
            addressText_ = tab->url.empty() || isStartPageUrl(tab->url) || tab->url == "about:blank"
                ? std::string()
                : displayAddress(tab->url, shield_.settings.showFullUrl);
        }
        addressSelectAll_ = true;
        requestRedraw();
    }

    void focusWeb()
    {
        if (overlay_ == Overlay::Dialog)
            return;
        overlay_ = Overlay::NoOverlay;
        settingsField_ = SettingField::NoField;
        addressSelectAll_ = false;
        focus_ = Focus::Web;
        Tab* tab = activeTab();
        if (tab && tab->engine) {
            tab->engine->setBounds(contentR_.x, contentR_.y, contentR_.w, contentR_.h);
            tab->engine->setVisible(true);
            tab->engine->setFocus();
        }
        requestRedraw();
    }

    void focusActiveContent() { focusWeb(); }

    void focusWebOnContentClick()
    {
        if (focus_ != Focus::Web) {
            focus_ = Focus::Web;
            settingsField_ = SettingField::NoField;
            addressSelectAll_ = false;
        }
        Tab* tab = activeTab();
        if (tab && tab->engine)
            tab->engine->setFocus();
    }

    void updateChrome()
    {
        if (closing_ || !win_)
            return;
        Tab* tab = activeTab();
        if (!tab) {
            setWindowTitle("GWB");
            return;
        }
        if (focus_ != Focus::Address) {
            addressText_ = tab->url.empty() || isStartPageUrl(tab->url) || tab->url == "about:blank"
                ? std::string()
                : displayAddress(tab->url, shield_.settings.showFullUrl);
        }
        std::string title = tab->title.empty() ? hostFromUrl(tab->url) : tab->title;
        if (title.empty())
            title = "GWB";
        if (tab->privateMode)
            title = "Private — " + title;
        setWindowTitle(title == "GWB" ? title : title + " — GWB");
        layout();
        syncActiveBounds();
        requestRedraw();
    }

    void hideBanner()
    {
        removeSource(bannerTimer_);
        if (!banner_.empty()) {
            banner_.clear();
            bannerError_ = false;
            layout();
            syncActiveBounds();
            requestRedraw();
        }
    }

    void showBanner(const std::string& message, bool error, int autoHideMs)
    {
        if (closing_)
            return;
        banner_ = message;
        bannerError_ = error;
        layout();
        syncActiveBounds();
        requestRedraw();
        removeSource(bannerTimer_);
        if (autoHideMs > 0)
            bannerTimer_ = g_timeout_add(static_cast<guint>(autoHideMs), &BrowserWindow::onBannerTimer, this);
    }

    // ---- session ---------------------------------------------------------------------------------

    void saveSession()
    {
        if (closing_ && tabs_.empty())
            return;
        Json root = Json::object();
        Json tabs = Json::array();
        int active = 0;
        Tab* current = activeTab();
        int normalIndex = 0;
        for (const auto& tab : tabs_) {
            if (tab->privateMode)
                continue;
            std::string url = tab->pendingUrl.empty() ? tab->url : tab->pendingUrl;
            if (tab->url != "about:blank")
                url = tab->url;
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

    void restoreSession(const std::string& initialUrl)
    {
        if (!initialUrl.empty()) {
            createTab(initialUrl, false, true, false);
            return;
        }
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
                        if (!(isStartPageUrl(url) || isWebUrl(url) || isHttpUrl(url) || isHttpsUrl(url)
                                || util::startsWith(url, "about:") || util::startsWith(url, "file:")
                                || url.rfind("data:", 0) == 0))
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

    void requestClose()
    {
        if (closing_)
            return;
        if (dialog_.active) {
            // A script dialog runs a nested main loop inside a WebKit callback; tear the engine
            // down from an idle callback only after that callback has unwound.
            pendingShutdown_ = true;
            finishDialog(false);
            dialog_.accepted = false;
            if (!shutdownIdle_)
                shutdownIdle_ = g_idle_add(&BrowserWindow::onShutdownIdle, this);
            return;
        }
        prepareForExit();
        if (loop_)
            g_main_loop_quit(loop_);
    }

    static gboolean onShutdownIdle(gpointer data)
    {
        auto* self = static_cast<BrowserWindow*>(data);
        self->shutdownIdle_ = 0;
        if (self->pendingShutdown_ && !self->closing_) {
            self->prepareForExit();
            if (self->loop_)
                g_main_loop_quit(self->loop_);
        }
        return G_SOURCE_REMOVE;
    }

    void prepareForExit()
    {
        if (closing_)
            return;
        saveSession();
        closing_ = true;
        *alive_ = false;
        if (shield_.settings.clearOnExit)
            history_.clear();
        history_.save();
        shield_.saveSettings();
        removeSource(bannerTimer_);
        removeSource(closeIdle_);
        removeSource(openIdle_);
        removeSource(actionIdle_);
        removeSource(redrawIdle_);
        for (auto& tab : tabs_)
            removeSource(tab->crashTimer);
        tabs_.clear();
        activeIndex_ = -1;
        overlay_ = Overlay::NoOverlay;
        dialog_.active = false;
    }

    // ---- navigation actions ----------------------------------------------------------------------

    void newTabAction(bool privateMode)
    {
        if (closing_)
            return;
        closeOverlay();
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
        closeOverlay();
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
        closeOverlay();
        Tab* tab = activeTab();
        if (tab)
            navigateTab(*tab, resolveHomepage());
    }

    void cycleTab(int delta)
    {
        if (tabs_.empty())
            return;
        int count = static_cast<int>(tabs_.size());
        int index = (activeIndex_ + delta) % count;
        if (index < 0)
            index += count;
        selectTab(index);
    }

    void changeZoom(double factor)
    {
        Tab* tab = activeTab();
        if (!tab || !tab->engine)
            return;
        if (factor <= 0.0) {
            tab->zoom = shield_.settings.defaultZoom > 0.1 ? shield_.settings.defaultZoom : 1.0;
        } else {
            double zoom = std::round(tab->zoom * factor * 100.0) / 100.0;
            tab->zoom = std::max(0.25, std::min(5.0, zoom));
        }
        tab->engine->setZoom(tab->zoom);
    }

    void clearHistoryNow()
    {
        history_.clear();
        history_.save();
        historyEntries_.clear();
        historyScroll_ = 0;
        showBanner("History cleared.", false, 2500);
    }

    // ---- input -----------------------------------------------------------------------------------

    void handleEvent(XEvent& event)
    {
        switch (event.type) {
        case Expose:
            if (event.xexpose.window == win_ && event.xexpose.count == 0)
                requestRedraw();
            break;
        case ConfigureNotify:
            if (event.xconfigure.window == win_ && event.xconfigure.width > 0 && event.xconfigure.height > 0
                && (event.xconfigure.width != width_ || event.xconfigure.height != height_)) {
                width_ = event.xconfigure.width;
                height_ = event.xconfigure.height;
                layout();
                syncActiveBounds();
                requestRedraw();
            }
            break;
        case ClientMessage:
            if (event.xclient.window == win_) {
                if (event.xclient.message_type == wmProtocols_ && static_cast<Atom>(event.xclient.data.l[0]) == wmDelete_)
                    requestClose();
                else if (event.xclient.message_type == netWmState_)
                    updateMaximizedState();
            }
            break;
        case PropertyNotify:
            if (event.xproperty.window == win_ && event.xproperty.atom == netWmState_)
                updateMaximizedState();
            break;
        case ButtonPress:
            handleButtonPress(event);
            break;
        case ButtonRelease:
            handleButtonRelease(event);
            break;
        case MotionNotify:
            if (overlay_ == Overlay::NoOverlay) {
                Tab* tab = activeTab();
                if (tab && tab->engine)
                    tab->engine->handleNativeEvent(&event);
            }
            break;
        case KeyPress:
            handleKey(event.xkey, true);
            break;
        case KeyRelease:
            handleKey(event.xkey, false);
            break;
        case FocusIn:
            if (event.xfocus.window == win_ && focus_ == Focus::Web) {
                Tab* tab = activeTab();
                if (tab && tab->engine)
                    tab->engine->setFocus();
            }
            break;
        case FocusOut:
            if (event.xfocus.window == win_) {
                Tab* tab = activeTab();
                if (tab && tab->engine)
                    tab->engine->releaseFocus();
            }
            break;
        case LeaveNotify:
            if (event.xcrossing.window == win_ && overlay_ == Overlay::NoOverlay) {
                Tab* tab = activeTab();
                if (tab && tab->engine)
                    tab->engine->handleNativeEvent(&event);
            }
            break;
        default:
            break;
        }
    }

    int menuActionAt(int x, int y) const
    {
        for (int action = 0; action < MenuActionCount; ++action) {
            if (menuActionRects_[action].contains(x, y))
                return action;
        }
        return -1;
    }

    void performMenuAction(int action)
    {
        closeOverlay();
        switch (action) {
        case MenuNewTab:
            newTabAction(false);
            break;
        case MenuNewPrivateTab:
            newTabAction(true);
            break;
        case MenuHistory:
            openOverlay(Overlay::History);
            break;
        case MenuSettings:
            openOverlay(Overlay::Settings);
            break;
        case MenuQuit:
            requestClose();
            break;
        default:
            break;
        }
    }

    void handleButtonPress(XEvent& event)
    {
        XButtonEvent& button = event.xbutton;
        if (button.window != win_)
            return;

        // Wheel buttons scroll the page or the history list; they must never activate overlay
        // buttons or rows (a wheel event carries a button number just like a click).
        if (button.button >= Button4 && button.button <= 7) {
            if (overlay_ == Overlay::History && (button.button == Button4 || button.button == Button5)) {
                computeHistoryLayout();
                if (historyPanelR_.contains(button.x, button.y))
                    handleHistoryScroll(button.button == Button4 ? -1 : 1);
            } else if (overlay_ == Overlay::NoOverlay && contentR_.contains(button.x, button.y)) {
                focusWebOnContentClick();
                Tab* tab = activeTab();
                if (tab && tab->engine)
                    tab->engine->handleNativeEvent(&event);
            }
            return;
        }

        if (overlay_ == Overlay::Dialog) {
            if (csd_ && tabBarR_.contains(button.x, button.y)) {
                if (closeR_.contains(button.x, button.y)) {
                    requestClose();
                    return;
                }
                if (maxR_.contains(button.x, button.y)) {
                    toggleMaximize();
                    return;
                }
                if (minR_.contains(button.x, button.y)) {
                    XIconifyWindow(dpy_, win_, screen_);
                    XFlush(dpy_);
                    return;
                }
            }
            computeDialogLayout();
            if (dialog_.field && dialogFieldR_.contains(button.x, button.y)) {
                focus_ = Focus::DialogField;
                requestRedraw();
                return;
            }
            if (dialogOkR_.contains(button.x, button.y)) {
                finishDialog(true);
                return;
            }
            if (dialogCancelR_.valid() && dialogCancelR_.contains(button.x, button.y)) {
                finishDialog(false);
                return;
            }
            return;
        }
        if (overlay_ == Overlay::Menu) {
            int action = menuActionAt(button.x, button.y);
            if (action >= 0)
                performMenuAction(action);
            else
                closeOverlay();
            return;
        }
        if (overlay_ == Overlay::Shield) {
            computeShieldLayout();
            if (!shieldPanelR_.contains(button.x, button.y)) {
                closeOverlay();
                return;
            }
            if (button.button == Button4 || button.button == Button5)
                return;
            Tab* tab = activeTab();
            auto switchSite = [&]() {
                if (!tab)
                    return;
                std::string host = hostFromUrl(tab->url);
                if (host.empty() || !(isHttpUrl(tab->url) || isHttpsUrl(tab->url)))
                    return;
                if (shield_.setHostAllowed(host, !shield_.hostAllowed(host))) {
                    applyRulesToTabs(true);
                    updateChrome();
                    layoutOverlay();
                    requestRedraw();
                }
            };
            if (shieldSiteR_.contains(button.x, button.y)) {
                switchSite();
            } else if (shieldGlobalR_.contains(button.x, button.y)) {
                toggleSetting(ToggleSetting::Shield);
                layoutOverlay();
            } else if (shieldUpdateR_.contains(button.x, button.y)) {
                closeOverlay();
                updateFilterLists();
            } else if (shieldSettingsR_.contains(button.x, button.y)) {
                openOverlay(Overlay::Settings);
            }
            return;
        }
        if (overlay_ == Overlay::Settings) {
            computeSettingsLayout();
            if (!settingsPanelR_.contains(button.x, button.y)) {
                closeOverlay();
                return;
            }
            if (settingsClearR_.contains(button.x, button.y)) {
                clearHistoryNow();
                return;
            }
            if (settingsDoneR_.contains(button.x, button.y)) {
                closeOverlay();
                return;
            }
            if (settingsRowR_[0].contains(button.x, button.y)) {
                int next = (static_cast<int>(shield_.settings.searchEngine) + 1) % 6;
                shield_.settings.searchEngine = static_cast<SearchEngine>(next);
                shield_.saveSettings();
                requestRedraw();
                return;
            }
            if (settingsRowR_[1].contains(button.x, button.y)) {
                setSettingsField(SettingField::Homepage);
                return;
            }
            if (settingsRowR_[2].contains(button.x, button.y)) {
                setSettingsField(SettingField::UserAgent);
                return;
            }
            static const ToggleSetting rowToggles[6] = { ToggleSetting::JavaScript, ToggleSetting::Popups, ToggleSetting::Tracking,
                ToggleSetting::Shield, ToggleSetting::RestoreSession, ToggleSetting::ClearOnExit };
            for (int i = 0; i < 6; ++i) {
                if (settingsRowR_[3 + i].contains(button.x, button.y)) {
                    toggleSetting(rowToggles[i]);
                    return;
                }
            }
            return;
        }
        if (overlay_ == Overlay::History) {
            computeHistoryLayout();
            if (!historyPanelR_.contains(button.x, button.y)) {
                closeOverlay();
                return;
            }
            if (historyClearR_.contains(button.x, button.y)) {
                clearHistoryNow();
                computeHistoryLayout();
                requestRedraw();
                return;
            }
            if (historyCloseR_.contains(button.x, button.y)) {
                closeOverlay();
                return;
            }
            if (historyListR_.contains(button.x, button.y)) {
                int row = (button.y - historyListR_.y + historyScroll_ * historyRowHeight_) / historyRowHeight_;
                if (row >= 0 && row < static_cast<int>(historyEntries_.size())) {
                    std::string url = historyEntries_[static_cast<std::size_t>(row)].url;
                    closeOverlay();
                    Tab* tab = activeTab();
                    if (tab) {
                        navigateTab(*tab, url);
                        focusWeb();
                    }
                }
            }
            return;
        }

        if (button.button != Button1 && button.button != Button2 && button.button != Button3)
            return;

        if (tabBarR_.contains(button.x, button.y)) {
            if (csd_) {
                if (closeR_.contains(button.x, button.y)) {
                    requestClose();
                    return;
                }
                if (maxR_.contains(button.x, button.y)) {
                    toggleMaximize();
                    return;
                }
                if (minR_.contains(button.x, button.y)) {
                    XIconifyWindow(dpy_, win_, screen_);
                    XFlush(dpy_);
                    return;
                }
            }
            for (std::size_t i = 0; i < tabRects_.size() && i < tabs_.size(); ++i) {
                if (tabRects_[i].close.contains(button.x, button.y)) {
                    scheduleCloseTab(tabRects_[i].id);
                    return;
                }
                if (tabRects_[i].rect.contains(button.x, button.y)) {
                    selectTab(static_cast<int>(i));
                    return;
                }
            }
            if (plusR_.contains(button.x, button.y)) {
                newTabAction(false);
                return;
            }
            if (csd_ && button.x < minR_.x) {
                Time now = button.time;
                bool doubleClick = lastTitleClickTime_ != 0 && (now - lastTitleClickTime_) < 400
                    && std::abs(button.x_root - lastTitleClickX_) < 5 && std::abs(button.y_root - lastTitleClickY_) < 5;
                lastTitleClickTime_ = now;
                lastTitleClickX_ = button.x_root;
                lastTitleClickY_ = button.y_root;
                if (doubleClick) {
                    lastTitleClickTime_ = 0;
                    toggleMaximize();
                } else {
                    sendMoveResize(button.button);
                }
            }
            return;
        }

        if (toolbarR_.contains(button.x, button.y)) {
            if (backR_.contains(button.x, button.y))
                goBack();
            else if (forwardR_.contains(button.x, button.y))
                goForward();
            else if (reloadR_.contains(button.x, button.y))
                reloadActive();
            else if (homeR_.contains(button.x, button.y))
                goHome();
            else if (addressR_.contains(button.x, button.y))
                focusAddressBar();
            else if (shieldR_.contains(button.x, button.y))
                toggleOverlay(Overlay::Shield);
            else if (menuR_.contains(button.x, button.y))
                toggleOverlay(Overlay::Menu);
            return;
        }

        if (bannerR_.valid() && bannerR_.contains(button.x, button.y)) {
            hideBanner();
            return;
        }

        if (contentR_.contains(button.x, button.y)) {
            focusWebOnContentClick();
            Tab* tab = activeTab();
            if (tab && tab->engine)
                tab->engine->handleNativeEvent(&event);
        }
    }

    void handleButtonRelease(XEvent& event)
    {
        XButtonEvent& button = event.xbutton;
        if (button.window != win_ || overlay_ != Overlay::NoOverlay)
            return;
        if (button.button >= Button4 && button.button <= 7)
            return;
        if (focus_ != Focus::Web)
            return;
        Tab* tab = activeTab();
        if (tab && tab->engine)
            tab->engine->handleNativeEvent(&event);
    }

    std::string keyDisplayText(const Tab* tab) const
    {
        if (!tab)
            return std::string();
        return tab->url.empty() || isStartPageUrl(tab->url) || tab->url == "about:blank"
            ? std::string()
            : displayAddress(tab->url, shield_.settings.showFullUrl);
    }

    static void popLastCodePoint(std::string& text)
    {
        if (text.empty())
            return;
        size_t index = text.size() - 1;
        while (index > 0 && (static_cast<unsigned char>(text[index]) & 0xC0) == 0x80)
            --index;
        text.erase(index);
    }

    void appendPrintable(std::string& target, const char* buffer, int length)
    {
        for (int i = 0; i < length; ++i) {
            unsigned char c = static_cast<unsigned char>(buffer[i]);
            if (c >= 0x20 && c <= 0x7e)
                target.push_back(static_cast<char>(c));
        }
    }

    void forwardKeyToPage(const XKeyEvent& key, bool press)
    {
        XEvent out;
        std::memset(&out, 0, sizeof(out));
        out.type = press ? KeyPress : KeyRelease;
        out.xkey = key;
        Tab* tab = activeTab();
        if (tab && tab->engine)
            tab->engine->handleNativeEvent(&out);
    }

    void swallowKeyRelease(const XKeyEvent& key)
    {
        keySwallowed_[key.keycode & 0xff] = true;
    }

    void handleHistoryScroll(int delta)
    {
        computeHistoryLayout();
        int visibleRows = std::max(1, historyListR_.h / historyRowHeight_);
        int maxScroll = std::max(0, static_cast<int>(historyEntries_.size()) - visibleRows);
        historyScroll_ = std::max(0, std::min(maxScroll, historyScroll_ + delta));
        requestRedraw();
    }

    void handleDialogKey(const XKeyEvent& key, KeySym keysym, const char* buffer, int length, bool ctrl, bool alt)
    {
        (void)key;
        if (ctrl && keysym == XK_q) {
            requestClose();
            return;
        }
        if (dialog_.field) {
            if (ctrl && keysym == XK_a) {
                dialog_.text.clear();
                requestRedraw();
                return;
            }
            if (!ctrl && !alt) {
                if (keysym == XK_BackSpace) {
                    popLastCodePoint(dialog_.text);
                    requestRedraw();
                    return;
                }
                if (length > 0) {
                    appendPrintable(dialog_.text, buffer, length);
                    requestRedraw();
                    return;
                }
            }
        }
        if (keysym == XK_Return || keysym == XK_KP_Enter) {
            finishDialog(true);
            return;
        }
        if (keysym == XK_Escape) {
            finishDialog(false);
            return;
        }
    }

    void handleSettingsKey(const XKeyEvent& key, KeySym keysym, const char* buffer, int length, bool ctrl, bool alt)
    {
        (void)key;
        if (settingsField_ != SettingField::NoField) {
            if (ctrl && keysym == XK_a) {
                settingsSelectAll_ = true;
                requestRedraw();
                return;
            }
            if (ctrl && keysym == XK_u) {
                settingsFieldText_.clear();
                settingsSelectAll_ = false;
                requestRedraw();
                return;
            }
            if (!ctrl && !alt) {
                if (keysym == XK_BackSpace) {
                    if (settingsSelectAll_)
                        settingsFieldText_.clear();
                    else
                        popLastCodePoint(settingsFieldText_);
                    settingsSelectAll_ = false;
                    requestRedraw();
                    return;
                }
                if (length > 0) {
                    if (settingsSelectAll_) {
                        settingsFieldText_.clear();
                        settingsSelectAll_ = false;
                    }
                    appendPrintable(settingsFieldText_, buffer, length);
                    requestRedraw();
                    return;
                }
                if (keysym == XK_Return || keysym == XK_KP_Enter) {
                    commitSettingsField();
                    focus_ = Focus::Web;
                    requestRedraw();
                    return;
                }
                if (keysym == XK_Escape) {
                    commitSettingsField();
                    focus_ = Focus::Web;
                    requestRedraw();
                    return;
                }
            }
            return;
        }
        if (keysym == XK_Escape || keysym == XK_Return || keysym == XK_KP_Enter)
            closeOverlay();
    }

    void handleAddressKey(const XKeyEvent& key, KeySym keysym, const char* buffer, int length, bool ctrl, bool alt,
        bool shift, bool meta)
    {
        if (ctrl) {
            if (keysym == XK_a) {
                addressSelectAll_ = true;
                requestRedraw();
                return;
            }
            if (keysym == XK_u) {
                addressText_.clear();
                addressSelectAll_ = false;
                requestRedraw();
                return;
            }
            if (keysym == XK_l) {
                addressText_ = keyDisplayText(activeTab());
                addressSelectAll_ = true;
                requestRedraw();
                return;
            }
            if (keysym == XK_w) {
                swallowKeyRelease(key);
                if (Tab* tab = activeTab())
                    scheduleCloseTab(tab->id);
                return;
            }
            if (keysym == XK_t) {
                swallowKeyRelease(key);
                newTabAction(false);
                return;
            }
            if (keysym == XK_Tab) {
                swallowKeyRelease(key);
                cycleTab(shift ? -1 : 1);
                return;
            }
            if (keysym == XK_q) {
                swallowKeyRelease(key);
                requestClose();
                return;
            }
            return;
        }
        if (alt || meta)
            return;
        switch (keysym) {
        case XK_Escape:
            addressSelectAll_ = false;
            focusWeb();
            return;
        case XK_Return:
        case XK_KP_Enter: {
            std::string text = util::trim(addressText_);
            addressSelectAll_ = false;
            if (!text.empty()) {
                Tab* tab = activeTab();
                if (tab) {
                    navigateTab(*tab, text);
                    focusWeb();
                }
            } else {
                focusWeb();
            }
            return;
        }
        case XK_BackSpace:
            if (addressSelectAll_) {
                addressText_.clear();
                addressSelectAll_ = false;
            } else {
                popLastCodePoint(addressText_);
            }
            requestRedraw();
            return;
        case XK_Delete:
            if (addressSelectAll_) {
                addressText_.clear();
                addressSelectAll_ = false;
                requestRedraw();
            }
            return;
        case XK_Left:
        case XK_Right:
        case XK_Home:
        case XK_End:
            addressSelectAll_ = false;
            requestRedraw();
            return;
        default:
            break;
        }
        if (length > 0) {
            if (addressSelectAll_) {
                addressText_.clear();
                addressSelectAll_ = false;
            }
            appendPrintable(addressText_, buffer, length);
            requestRedraw();
        }
    }

    void handleKey(const XKeyEvent& key, bool press)
    {
        if (key.window != win_)
            return;
        if (!press) {
            unsigned char index = static_cast<unsigned char>(key.keycode & 0xff);
            if (keySwallowed_[index]) {
                keySwallowed_[index] = false;
                return;
            }
            if (overlay_ == Overlay::NoOverlay && focus_ == Focus::Web)
                forwardKeyToPage(key, false);
            return;
        }

        XKeyEvent copy = key;
        char buffer[16];
        std::memset(buffer, 0, sizeof(buffer));
        KeySym translated = NoSymbol;
        int length = XLookupString(&copy, buffer, static_cast<int>(sizeof(buffer) - 1), &translated, nullptr);
        if (length < 0)
            length = 0;
        // XLookupString applies Shift, Caps Lock, AltGr (Mode_switch) and dead keys through XKB.
        KeySym keysym = translated;
        if (keysym == NoSymbol)
            keysym = XLookupKeysym(&copy, (key.state & ShiftMask) ? 1 : 0);
        if (keysym == NoSymbol)
            keysym = XLookupKeysym(&copy, 0);
        // Normalise shifted symbols so Ctrl+Shift+P, Ctrl+Shift+R and Ctrl+Shift+Tab match the
        // unshifted shortcut table; text insertion uses the translated buffer above.
        if (keysym >= XK_A && keysym <= XK_Z)
            keysym = static_cast<KeySym>(keysym - XK_A + XK_a);
        else if (keysym == XK_ISO_Left_Tab)
            keysym = XK_Tab;
        bool ctrl = (key.state & ControlMask) != 0;
        bool shift = (key.state & ShiftMask) != 0;
        bool alt = (key.state & Mod1Mask) != 0;
        bool meta = (key.state & Mod4Mask) != 0;

        if (overlay_ == Overlay::Dialog) {
            handleDialogKey(key, keysym, buffer, length, ctrl, alt);
            return;
        }
        if (overlay_ == Overlay::Menu || overlay_ == Overlay::Shield) {
            if (keysym == XK_Escape)
                closeOverlay();
            return;
        }
        if (overlay_ == Overlay::History) {
            if (keysym == XK_Escape) {
                closeOverlay();
            } else if (keysym == XK_Down) {
                handleHistoryScroll(1);
            } else if (keysym == XK_Up) {
                handleHistoryScroll(-1);
            } else if (keysym == XK_Page_Down) {
                computeHistoryLayout();
                int rows = std::max(1, historyListR_.h / historyRowHeight_);
                handleHistoryScroll(rows - 1);
            } else if (keysym == XK_Page_Up) {
                computeHistoryLayout();
                int rows = std::max(1, historyListR_.h / historyRowHeight_);
                handleHistoryScroll(-(rows - 1));
            }
            return;
        }
        if (overlay_ == Overlay::Settings) {
            handleSettingsKey(key, keysym, buffer, length, ctrl, alt);
            return;
        }
        if (focus_ == Focus::Address) {
            handleAddressKey(key, keysym, buffer, length, ctrl, alt, shift, meta);
            return;
        }

        // Web view focus: browser shortcuts first, then the page.
        if (ctrl && !alt) {
            switch (keysym) {
            case XK_t:
                swallowKeyRelease(key);
                newTabAction(false);
                return;
            case XK_w:
                swallowKeyRelease(key);
                if (Tab* tab = activeTab())
                    scheduleCloseTab(tab->id);
                return;
            case XK_l:
                swallowKeyRelease(key);
                focusAddressBar();
                return;
            case XK_r:
                swallowKeyRelease(key);
                if (shift) {
                    Tab* tab = activeTab();
                    if (tab && tab->engine)
                        tab->engine->reloadIgnoringCache();
                } else {
                    reloadActive();
                }
                return;
            case XK_h:
                swallowKeyRelease(key);
                openOverlay(Overlay::History);
                return;
            case XK_comma:
                swallowKeyRelease(key);
                openOverlay(Overlay::Settings);
                return;
            case XK_q:
                swallowKeyRelease(key);
                requestClose();
                return;
            case XK_Tab:
                swallowKeyRelease(key);
                cycleTab(shift ? -1 : 1);
                return;
            case XK_equal:
            case XK_plus:
            case XK_KP_Add:
                swallowKeyRelease(key);
                changeZoom(1.1);
                return;
            case XK_minus:
            case XK_KP_Subtract:
                swallowKeyRelease(key);
                changeZoom(1.0 / 1.1);
                return;
            case XK_0:
            case XK_KP_0:
                swallowKeyRelease(key);
                changeZoom(0.0);
                return;
            case XK_p:
                if (shift) {
                    swallowKeyRelease(key);
                    newTabAction(true);
                    return;
                }
                break;
            default:
                break;
            }
        }
        if (alt) {
            if (keysym == XK_Left) {
                swallowKeyRelease(key);
                goBack();
                return;
            }
            if (keysym == XK_Right) {
                swallowKeyRelease(key);
                goForward();
                return;
            }
            if (keysym == XK_Home) {
                swallowKeyRelease(key);
                goHome();
                return;
            }
        }
        if (!ctrl && !alt && !meta && keysym == XK_F5) {
            swallowKeyRelease(key);
            reloadActive();
            return;
        }
        if (!ctrl && !alt && !meta && keysym == XK_F11) {
            swallowKeyRelease(key);
            toggleMaximize();
            return;
        }
        focusWebOnContentClick();
        forwardKeyToPage(key, true);
    }

    // ---- drawing ---------------------------------------------------------------------------------

    void draw()
    {
        if (!dpy_ || !win_ || closing_ || width_ <= 0 || height_ <= 0)
            return;
        cairo_surface_t* surface = cairo_xlib_surface_create(dpy_, win_, DefaultVisual(dpy_, screen_), width_, height_);
        cairo_t* cr = cairo_create(surface);
        drawChromeBase(cr);
        cairo_destroy(cr);
        cairo_surface_flush(surface);
        cairo_surface_destroy(surface);

        Tab* tab = activeTab();
        if (tab && tab->engine)
            tab->engine->paintNative(NativeHandle(&native_));

        if (overlay_ != Overlay::NoOverlay) {
            cairo_surface_t* overlaySurface = cairo_xlib_surface_create(dpy_, win_, DefaultVisual(dpy_, screen_), width_, height_);
            cairo_t* overlayCr = cairo_create(overlaySurface);
            drawOverlay(overlayCr);
            cairo_destroy(overlayCr);
            cairo_surface_flush(overlaySurface);
            cairo_surface_destroy(overlaySurface);
        }
        XFlush(dpy_);
    }

    void drawChromeBase(cairo_t* cr)
    {
        fillRect(cr, Rect { 0, 0, width_, height_ }, 0xf9f9fb);
        fillRect(cr, tabBarR_, 0xdee1e6);
        fillRect(cr, Rect { 0, tabBarR_.y + tabBarR_.h - 1, width_, 1 }, 0xb9b9c6);

        // Tabs in the title bar (Firefox-style).
        Tab* active = activeTab();
        for (std::size_t i = 0; i < tabRects_.size() && i < tabs_.size(); ++i) {
            const Tab& tab = *tabs_[i];
            const TabRect& tabRect = tabRects_[i];
            bool isCurrent = active == &tab;
            if (isCurrent) {
                fillRoundedRect(cr, Rect { tabRect.rect.x + 1, 5, tabRect.rect.w - 2, tabRect.rect.h - 4 }, 8, 0xf9f9fb);
            }
            std::string label = tab.title;
            if (label.empty())
                label = isStartPageUrl(tab.url) || tab.url.empty() ? (tab.privateMode ? "New Private Tab" : "New Tab") : hostFromUrl(tab.url);
            if (tab.privateMode)
                label = "Private · " + label;
            Rect titleArea { tabRect.rect.x + 10, tabRect.rect.y, std::max(10, tabRect.rect.w - 34), tabRect.rect.h };
            drawTextEllipsized(cr, titleArea, label, 12.5, isCurrent, tab.privateMode, isCurrent ? 0x15141a : 0x3c3c48, 0);
            drawTextCentered(cr, tabRect.close, "\xc3\x97", 15.0, false, isCurrent ? 0x3c3c48 : 0x6a6a78);
        }
        if (plusR_.valid())
            drawTextCentered(cr, plusR_, "+", 20.0, false, 0x2b2b36);

        // Client-side window buttons.
        if (csd_) {
            cairo_set_line_width(cr, 1.5);
            // minimize
            setColor(cr, 0x2b2b36);
            cairo_move_to(cr, minR_.x + minR_.w / 2.0 - 6, minR_.y + minR_.h / 2.0 + 4);
            cairo_line_to(cr, minR_.x + minR_.w / 2.0 + 6, minR_.y + minR_.h / 2.0 + 4);
            cairo_stroke(cr);
            // maximize / restore
            double cx = maxR_.x + maxR_.w / 2.0;
            double cy = maxR_.y + maxR_.h / 2.0;
            if (maximized_) {
                cairo_rectangle(cr, cx - 4, cy - 6, 9, 9);
                cairo_stroke(cr);
                cairo_move_to(cr, cx - 6, cy - 3);
                cairo_line_to(cr, cx - 6, cy + 5);
                cairo_line_to(cr, cx + 2, cy + 5);
                cairo_stroke(cr);
            } else {
                cairo_rectangle(cr, cx - 5, cy - 5, 10, 10);
                cairo_stroke(cr);
            }
            // close
            double ccx = closeR_.x + closeR_.w / 2.0;
            double ccy = closeR_.y + closeR_.h / 2.0;
            cairo_move_to(cr, ccx - 5, ccy - 5);
            cairo_line_to(cr, ccx + 5, ccy + 5);
            cairo_move_to(cr, ccx + 5, ccy - 5);
            cairo_line_to(cr, ccx - 5, ccy + 5);
            cairo_stroke(cr);
        }

        // Toolbar.
        fillRect(cr, toolbarR_, 0xf9f9fb);
        fillRect(cr, Rect { 0, toolbarR_.y + toolbarR_.h - 1, width_, 1 }, 0xd0d0da);

        unsigned int backColor = active && active->canBack ? 0x1c1b22 : 0x9a9aa6;
        unsigned int forwardColor = active && active->canForward ? 0x1c1b22 : 0x9a9aa6;
        drawChromeButton(cr, backR_, 0, backColor);
        drawChromeButton(cr, forwardR_, 1, forwardColor);
        if (active && active->loading)
            drawTextCentered(cr, reloadR_, "\xc3\x97", 17.0, false, 0x1c1b22);
        else
            drawChromeButton(cr, reloadR_, 2, 0x1c1b22);
        drawChromeButton(cr, homeR_, 3, 0x1c1b22);

        // Address / search field.
        bool addressFocused = focus_ == Focus::Address;
        fillRoundedRect(cr, addressR_, 9, 0xffffff);
        strokeRoundedRect(cr, addressR_, 9, 1, addressFocused ? 0x0060df : 0xc5c5d0);
        if (addressFocused) {
            drawAddressField(cr);
        } else if (active && !addressText_.empty()) {
            drawTextEllipsized(cr, addressR_, addressText_, 13.0, false, false, 0x1c1b22, 10);
        } else if (active) {
            drawTextEllipsized(cr, addressR_, "Search or enter address", 13.0, false, false, 0x80808c, 10);
        }

        // Shield button.
        bool web = active && !hostFromUrl(active->url).empty() && (isHttpUrl(active->url) || isHttpsUrl(active->url));
        bool shieldOff = (web && shield_.hostAllowed(hostFromUrl(active->url))) || !shield_.settings.enableContentBlocker;
        fillRoundedRect(cr, shieldR_, 15, shieldOff ? 0xfbeadb : 0xe8e8ef);
        drawTextCentered(cr, shieldR_, shieldOff ? "Shield off" : "Shield", 11.5, true, shieldOff ? 0xb35c00 : 0x1c1b22);

        // Menu button (three lines).
        setColor(cr, 0x1c1b22);
        cairo_set_line_width(cr, 1.6);
        for (int line = -1; line <= 1; ++line) {
            double ly = menuR_.y + menuR_.h / 2.0 + line * 4.5;
            cairo_move_to(cr, menuR_.x + 9, ly);
            cairo_line_to(cr, menuR_.x + menuR_.w - 9, ly);
        }
        cairo_stroke(cr);

        // Loading progress line.
        if (active && active->loading) {
            double fraction = std::max(0.03, std::min(1.0, active->progress > 0.0 ? active->progress : 0.1));
            fillRect(cr, Rect { progressR_.x, progressR_.y, static_cast<int>(progressR_.w * fraction), progressR_.h }, 0x0060df);
        }

        // Banner.
        if (!banner_.empty() && bannerR_.valid()) {
            fillRect(cr, bannerR_, bannerError_ ? 0xb3261e : 0xdbe7fb);
            drawTextEllipsized(cr, bannerR_, banner_, 12.5, false, false, bannerError_ ? 0xffffff : 0x15335e, 12);
        }

        fillRect(cr, contentR_, 0xffffff);
    }

    void drawChromeButton(cairo_t* cr, const Rect& r, int kind, unsigned int color)
    {
        double cx = r.x + r.w / 2.0;
        double cy = r.y + r.h / 2.0;
        setColor(cr, color);
        cairo_set_line_width(cr, 2.0);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        if (kind == 0) {
            cairo_move_to(cr, cx + 3, cy - 6);
            cairo_line_to(cr, cx - 4, cy);
            cairo_line_to(cr, cx + 3, cy + 6);
            cairo_stroke(cr);
        } else if (kind == 1) {
            cairo_move_to(cr, cx - 3, cy - 6);
            cairo_line_to(cr, cx + 4, cy);
            cairo_line_to(cr, cx - 3, cy + 6);
            cairo_stroke(cr);
        } else if (kind == 2) {
            cairo_arc(cr, cx, cy, 6.2, -G_PI * 0.35, G_PI * 1.45);
            cairo_stroke(cr);
            cairo_move_to(cr, cx + 1, cy - 8);
            cairo_line_to(cr, cx + 6, cy - 5);
            cairo_line_to(cr, cx + 2, cy - 1);
            cairo_stroke(cr);
        } else {
            cairo_move_to(cr, cx - 7, cy);
            cairo_line_to(cr, cx, cy - 6.5);
            cairo_line_to(cr, cx + 7, cy);
            cairo_stroke(cr);
            cairo_rectangle(cr, cx - 4.5, cy, 9, 6);
            cairo_stroke(cr);
        }
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_MITER);
    }

    void drawAddressField(cairo_t* cr)
    {
        Rect inner { addressR_.x + 10, addressR_.y, std::max(10, addressR_.w - 20), addressR_.h };
        if (addressText_.empty() && !addressSelectAll_) {
            drawTextEllipsized(cr, inner, "Search or enter address", 13.0, false, false, 0x80808c, 0);
            return;
        }
        selectFont(cr, 13.0, false);
        cairo_font_extents_t fe;
        cairo_font_extents(cr, &fe);
        double baseline = baselineFor(inner, fe.ascent, fe.descent);
        double textMax = inner.w;
        std::string shown = ellipsize(cr, addressText_.empty() ? std::string(" ") : addressText_, textMax - 8);
        double width = textWidth(cr, shown);
        if (addressSelectAll_ && !addressText_.empty()) {
            setColor(cr, 0x0060df, 0.22);
            cairo_rectangle(cr, inner.x, inner.y + 5, std::min(textMax, width + 4), inner.h - 10);
            cairo_fill(cr);
        }
        setColor(cr, 0x1c1b22);
        cairo_move_to(cr, inner.x, baseline);
        cairo_show_text(cr, shown.c_str());
        if (!addressSelectAll_) {
            setColor(cr, 0x0060df);
            double cursorX = inner.x + std::min(textMax, width + 1.0);
            cairo_rectangle(cr, cursorX, inner.y + 7, 1.5, inner.h - 14);
            cairo_fill(cr);
        }
    }

    void drawOverlay(cairo_t* cr)
    {
        if (overlay_ == Overlay::Menu)
            drawMenuOverlay(cr);
        else if (overlay_ == Overlay::Shield)
            drawShieldOverlay(cr);
        else if (overlay_ == Overlay::Settings)
            drawSettingsOverlay(cr);
        else if (overlay_ == Overlay::History)
            drawHistoryOverlay(cr);
        else if (overlay_ == Overlay::Dialog)
            drawDialogOverlay(cr);
    }

    void drawMenuOverlay(cairo_t* cr)
    {
        computeMenuLayout();
        drawPanel(cr, menuPanelR_);
        static const char* labels[MenuActionCount] = { "New Tab", "New Private Tab", "History", "Settings", "Quit" };
        for (int action = 0; action < MenuActionCount; ++action) {
            Rect r = menuActionRects_[action];
            fillRoundedRect(cr, r, 6, 0xf1f1f6);
            drawTextLeft(cr, r, labels[action], 13.0, false, 0x1c1b22, 12);
        }
        // separator lines
        int firstSepY = menuActionRects_[MenuNewPrivateTab].y + menuActionRects_[MenuNewPrivateTab].h + 4;
        int secondSepY = menuActionRects_[MenuSettings].y + menuActionRects_[MenuSettings].h + 4;
        fillRect(cr, Rect { menuPanelR_.x + 10, firstSepY, menuPanelR_.w - 20, 1 }, 0xd5d5de);
        fillRect(cr, Rect { menuPanelR_.x + 10, secondSepY, menuPanelR_.w - 20, 1 }, 0xd5d5de);
    }

    void drawShieldOverlay(cairo_t* cr)
    {
        computeShieldLayout();
        drawPanel(cr, shieldPanelR_);
        Tab* tab = activeTab();
        std::string host = tab ? hostFromUrl(tab->url) : std::string();
        bool web = tab && !host.empty() && (isHttpUrl(tab->url) || isHttpsUrl(tab->url));
        Rect header { shieldPanelR_.x + 12, shieldPanelR_.y + 8, shieldPanelR_.w - 24, 20 };
        drawTextLeft(cr, header, "GWB Shield", 14.5, true, 0x15141a, 2);
        Rect hostLine { shieldPanelR_.x + 12, shieldPanelR_.y + 26, shieldPanelR_.w - 24, 18 };
        drawTextEllipsized(cr, hostLine, web ? host : std::string("No website in this tab"), 11.5, false, false, 0x6a6a78, 2);

        fillRoundedRect(cr, shieldSiteR_, 6, 0xf1f1f6);
        bool allowed = web && shield_.hostAllowed(host);
        drawTextLeft(cr, shieldSiteR_, "Shield on this site", 12.5, false, web ? 0x1c1b22 : 0x9a9aa6, 10);
        drawTextLeft(cr, Rect { shieldSiteR_.x + shieldSiteR_.w - 60, shieldSiteR_.y, 50, shieldSiteR_.h }, web ? (allowed ? "OFF" : "ON") : "—",
            12.5, true, web ? (allowed ? 0xb35c00 : 0x1c7c3a) : 0x9a9aa6, 0);

        fillRoundedRect(cr, shieldGlobalR_, 6, 0xf1f1f6);
        drawTextLeft(cr, shieldGlobalR_, "Shield globally", 12.5, false, 0x1c1b22, 10);
        drawTextLeft(cr, Rect { shieldGlobalR_.x + shieldGlobalR_.w - 60, shieldGlobalR_.y, 50, shieldGlobalR_.h },
            shield_.settings.enableContentBlocker ? "ON" : "OFF", 12.5, true,
            shield_.settings.enableContentBlocker ? 0x1c7c3a : 0xb35c00, 0);

        Rect statsArea { shieldPanelR_.x + 14, shieldPanelR_.y + 118, shieldPanelR_.w - 28,
            shieldUpdateR_.y - (shieldPanelR_.y + 118) - 6 };
        drawWrappedText(cr, shield_.statsSummary(), statsArea.x, statsArea.y, statsArea.w, 4, 11.5, 15.0, 0x3c3c48);

        fillRoundedRect(cr, shieldUpdateR_, 6, 0x0060df);
        drawTextCentered(cr, shieldUpdateR_, shield_.updateInProgress() ? "Updating filter lists…" : "Update filter lists", 12.5, true, 0xffffff);
        fillRoundedRect(cr, shieldSettingsR_, 6, 0xf1f1f6);
        drawTextCentered(cr, shieldSettingsR_, "Shield settings\xe2\x80\xa6", 12.5, false, 0x1c1b22);
    }

    void drawSettingsOverlay(cairo_t* cr)
    {
        computeSettingsLayout();
        drawPanel(cr, settingsPanelR_);
        Rect header { settingsPanelR_.x + 16, settingsPanelR_.y + 10, settingsPanelR_.w - 32, 26 };
        drawTextLeft(cr, header, "Settings", 16.0, true, 0x15141a, 2);

        static const char* labels[kSettingRows] = { "Search engine", "Homepage", "Custom User-Agent", "Enable JavaScript",
            "Block pop-ups", "Block cross-site tracking", "GWB Shield", "Restore session on start", "Clear history on exit" };
        const Settings& s = shield_.settings;
        bool toggles[6] = { s.enableJavaScript, s.blockPopups, s.blockCrossSiteTracking, s.enableContentBlocker, s.restoreSession,
            s.clearOnExit };
        for (int i = 0; i < kSettingRows; ++i) {
            Rect row = settingsRowR_[i];
            if (i > 0)
                fillRect(cr, Rect { row.x, row.y, row.w, 1 }, 0xe6e6ee);
            drawTextLeft(cr, row, labels[i], 12.5, false, 0x1c1b22, 6);
            if (i == 0) {
                std::string value = searchEngineName(s.searchEngine) + "  \xe2\x80\xba";
                drawTextLeft(cr, Rect { row.x + std::max(170, settingsPanelR_.w / 2 - 16), row.y, row.w, row.h }, value, 12.5, false,
                    0x0060df, 0);
            } else if (i == 1 || i == 2) {
                bool editing = (i == 1 && settingsField_ == SettingField::Homepage)
                    || (i == 2 && settingsField_ == SettingField::UserAgent);
                Rect field = settingsFieldR_[i - 1];
                fillRoundedRect(cr, field, 6, 0xffffff);
                strokeRoundedRect(cr, field, 6, 1, editing ? 0x0060df : 0xc5c5d0);
                std::string text;
                bool placeholder = false;
                if (editing) {
                    text = settingsFieldText_;
                } else if (i == 1) {
                    text = s.homepage.empty() ? std::string("about:start") : s.homepage;
                    placeholder = s.homepage.empty();
                } else {
                    text = s.userAgent.empty() ? std::string("(default)") : s.userAgent;
                    placeholder = s.userAgent.empty();
                }
                selectFont(cr, 12.5, false);
                cairo_font_extents_t fe;
                cairo_font_extents(cr, &fe);
                double baseline = baselineFor(field, fe.ascent, fe.descent);
                double maxWidth = field.w - 16;
                std::string shown = ellipsize(cr, text.empty() ? std::string(" ") : text, maxWidth);
                if (editing && settingsSelectAll_ && !text.empty()) {
                    setColor(cr, 0x0060df, 0.22);
                    cairo_rectangle(cr, field.x + 7, field.y + 4, std::min(maxWidth, textWidth(cr, shown) + 2), field.h - 8);
                    cairo_fill(cr);
                }
                setColor(cr, placeholder ? 0x80808c : 0x1c1b22);
                cairo_move_to(cr, field.x + 8, baseline);
                cairo_show_text(cr, shown.c_str());
            } else {
                bool on = toggles[i - 3];
                Rect pill { row.x + row.w - 56, row.y + (row.h - 22) / 2, 48, 22 };
                fillRoundedRect(cr, pill, 11, on ? 0x0060df : 0xb9b9c6);
                drawTextCentered(cr, pill, on ? "ON" : "OFF", 10.5, true, on ? 0xffffff : 0x2b2b36);
            }
        }
        fillRoundedRect(cr, settingsClearR_, 6, 0xf1f1f6);
        drawTextCentered(cr, settingsClearR_, "Clear history now", 12.5, false, 0x1c1b22);
        fillRoundedRect(cr, settingsDoneR_, 6, 0x0060df);
        drawTextCentered(cr, settingsDoneR_, "Done", 12.5, true, 0xffffff);
    }

    void drawHistoryOverlay(cairo_t* cr)
    {
        computeHistoryLayout();
        drawPanel(cr, historyPanelR_);
        Rect header { historyPanelR_.x + 16, historyPanelR_.y + 10, historyPanelR_.w - 32, 26 };
        drawTextLeft(cr, header, "History", 16.0, true, 0x15141a, 2);
        if (historyEntries_.empty()) {
            drawTextLeft(cr, Rect { historyListR_.x + 6, historyListR_.y + 8, historyListR_.w, 24 }, "No history yet.", 13.0, false, 0x6a6a78, 0);
        } else {
            cairo_save(cr);
            cairo_rectangle(cr, historyListR_.x, historyListR_.y, historyListR_.w, historyListR_.h);
            cairo_clip(cr);
            int visibleRows = std::max(1, historyListR_.h / historyRowHeight_);
            int maxScroll = std::max(0, static_cast<int>(historyEntries_.size()) - visibleRows);
            historyScroll_ = std::max(0, std::min(maxScroll, historyScroll_));
            for (int row = 0; row < visibleRows; ++row) {
                int index = historyScroll_ + row;
                if (index >= static_cast<int>(historyEntries_.size()))
                    break;
                const HistoryEntry& entry = historyEntries_[static_cast<std::size_t>(index)];
                Rect rowRect { historyListR_.x, historyListR_.y + row * historyRowHeight_, historyListR_.w, historyRowHeight_ };
                std::string title = entry.title.empty() ? entry.url : entry.title;
                drawTextEllipsized(cr, Rect { rowRect.x, rowRect.y + 1, rowRect.w - 10, 17 }, title, 12.5, false, false, 0x1c1b22, 6);
                drawTextEllipsized(cr, Rect { rowRect.x, rowRect.y + 14, rowRect.w - 10, 15 }, entry.url, 10.5, false, false, 0x6a6a78, 6);
                fillRect(cr, Rect { rowRect.x, rowRect.y + rowRect.h - 1, rowRect.w, 1 }, 0xe6e6ee);
            }
            if (maxScroll > 0) {
                int visibleRowsNow = visibleRows;
                int thumb = std::max(20, historyListR_.h * visibleRowsNow / static_cast<int>(historyEntries_.size()));
                int track = historyListR_.h - thumb;
                int y = historyListR_.y + (maxScroll > 0 ? track * historyScroll_ / maxScroll : 0);
                fillRoundedRect(cr, Rect { historyListR_.x + historyListR_.w - 5, y, 4, thumb }, 2, 0xc5c5d0);
            }
            cairo_restore(cr);
        }
        fillRoundedRect(cr, historyClearR_, 6, 0xf1f1f6);
        drawTextCentered(cr, historyClearR_, "Clear history", 12.5, false, 0x1c1b22);
        fillRoundedRect(cr, historyCloseR_, 6, 0x0060df);
        drawTextCentered(cr, historyCloseR_, "Close", 12.5, true, 0xffffff);
    }

    void drawDialogOverlay(cairo_t* cr)
    {
        computeDialogLayout();
        setColor(cr, 0x000000, 0.38);
        int scrimTop = (csd_ && tabBarR_.valid()) ? tabBarR_.y + tabBarR_.h : 0;
        cairo_rectangle(cr, 0, scrimTop, width_, height_ - scrimTop);
        cairo_fill(cr);
        drawPanel(cr, dialogPanelR_);
        Rect titleRect { dialogPanelR_.x + 20, dialogPanelR_.y + 12, dialogPanelR_.w - 40, 22 };
        drawTextLeft(cr, titleRect, dialog_.title, 14.5, true, 0x15141a, 0);
        Rect messageRect { dialogPanelR_.x + 20, dialogPanelR_.y + 42, dialogPanelR_.w - 40, dialog_.field ? 70 : 92 };
        drawWrappedText(cr, dialog_.message, messageRect.x, messageRect.y, messageRect.w, 4, 12.5, 17.0, 0x1c1b22);

        if (dialog_.field) {
            fillRoundedRect(cr, dialogFieldR_, 6, 0xffffff);
            strokeRoundedRect(cr, dialogFieldR_, 6, 1, focus_ == Focus::DialogField ? 0x0060df : 0xc5c5d0);
            drawTextEllipsized(cr, dialogFieldR_, dialog_.text, 12.5, false, false, 0x1c1b22, 8);
        }
        if (dialogCancelR_.valid()) {
            fillRoundedRect(cr, dialogCancelR_, 6, 0xf1f1f6);
            drawTextCentered(cr, dialogCancelR_, "Cancel", 12.5, false, 0x1c1b22);
        }
        fillRoundedRect(cr, dialogOkR_, 6, 0x0060df);
        drawTextCentered(cr, dialogOkR_, "OK", 12.5, true, 0xffffff);
    }

    // ---- state -----------------------------------------------------------------------------------

    gwb::UnixPaths paths_;
    gwb::UnixShield shield_;
    HistoryStore history_;
    std::shared_ptr<bool> alive_;

    Display* dpy_ = nullptr;
    int screen_ = 0;
    Window root_ = 0;
    Window win_ = 0;
    X11NativeHandle native_;
    GMainLoop* loop_ = nullptr;
    GSource* watchSource_ = nullptr;
    guint redrawIdle_ = 0;
    guint shutdownIdle_ = 0;
    bool needRedraw_ = false;
    bool closing_ = false;
    bool pendingShutdown_ = false;
    bool csd_ = false;
    bool maximized_ = false;
    bool windowFocused_ = false;
    std::string windowTitle_;
    int width_ = 1280;
    int height_ = 800;
    static constexpr int kTabBarHeight = 38;
    static constexpr int kToolbarHeight = 40;

    Atom wmProtocols_ = None;
    Atom wmDelete_ = None;
    Atom netSupported_ = None;
    Atom netWmState_ = None;
    Atom netWmStateMaxVert_ = None;
    Atom netWmStateMaxHorz_ = None;
    Atom netWmMoveresize_ = None;
    Atom netWmName_ = None;
    Atom motifHints_ = None;
    Atom utf8String_ = None;

    Rect tabBarR_;
    Rect toolbarR_;
    Rect progressR_;
    Rect bannerR_;
    Rect contentR_;
    Rect backR_;
    Rect forwardR_;
    Rect reloadR_;
    Rect homeR_;
    Rect addressR_;
    Rect shieldR_;
    Rect menuR_;
    Rect plusR_;
    Rect minR_;
    Rect maxR_;
    Rect closeR_;
    std::vector<TabRect> tabRects_;

    Rect menuPanelR_;
    Rect menuActionRects_[MenuActionCount];
    Rect shieldPanelR_;
    Rect shieldSiteR_;
    Rect shieldGlobalR_;
    Rect shieldUpdateR_;
    Rect shieldSettingsR_;
    Rect settingsPanelR_;
    Rect settingsRowR_[kSettingRows];
    Rect settingsFieldR_[2];
    Rect settingsClearR_;
    Rect settingsDoneR_;
    Rect historyPanelR_;
    Rect historyListR_;
    Rect historyClearR_;
    Rect historyCloseR_;
    Rect dialogPanelR_;
    Rect dialogFieldR_;
    Rect dialogOkR_;
    Rect dialogCancelR_;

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

    std::string banner_;
    bool bannerError_ = false;
    std::string addressText_;
    bool addressSelectAll_ = false;
    Overlay overlay_ = Overlay::NoOverlay;
    DialogState dialog_;
    Focus focus_ = Focus::Web;
    SettingField settingsField_ = SettingField::NoField;
    std::string settingsFieldText_;
    bool settingsSelectAll_ = false;
    bool keySwallowed_[256] = { false };
    Time lastTitleClickTime_ = 0;
    int lastTitleClickX_ = 0;
    int lastTitleClickY_ = 0;

    // ---- timers and idle callbacks ---------------------------------------------------------------

    static gboolean onBannerTimer(gpointer data)
    {
        auto* self = static_cast<BrowserWindow*>(data);
        self->bannerTimer_ = 0;
        if (!self->banner_.empty()) {
            self->banner_.clear();
            self->layout();
            self->syncActiveBounds();
            self->requestRedraw();
        }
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
        if (action == "settings")
            self->openOverlay(Overlay::Settings);
        else if (action == "history")
            self->openOverlay(Overlay::History);
        else if (action == "update-lists")
            self->updateFilterLists();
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
};

} // namespace

int main(int argc, char** argv)
{
    std::string initialUrl;
    for (int i = 1; i < argc; ++i) {
        if (argv[i] && argv[i][0] != '-') {
            initialUrl = argv[i];
            break;
        }
    }
    try {
        BrowserWindow window(initialUrl);
        window.run();
    } catch (const std::exception& exception) {
        std::fprintf(stderr, "gwb: %s\n", exception.what());
        return 1;
    }
    return 0;
}
