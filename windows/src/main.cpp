// Windows frontend: a native Win32 (GDI+) window with Firefox-style tabs in a custom title bar.
// No Qt. Every page is a WebKit Windows port (WinCairo) view from engine/windows/engine_wincairo.cpp
// embedded as a child HWND. The browser chrome (tabs, toolbar, menus, panels, dialogs) is drawn
// with GDI+ on the parent window; one native EDIT control is reused for the address bar, the
// settings text fields and JavaScript prompt dialogs. Shared core code provides URL handling,
// settings, history, the start page and GWB Shield filter compilation; WinHTTP downloads filter
// lists. Windows GPU acceleration (WinCairo GPU process + accelerated compositing via ANGLE) is
// built into the WebKit runtime and used automatically by the embedded WKView.
//
// Project headers first: windows.h defines macros (such as small and min/max) that clash with the
// shared core headers.
#include "browser/engine.hpp"
#include "browser/history.hpp"
#include "browser/json.hpp"
#include "browser/page_scripts.hpp"
#include "browser/settings.hpp"
#include "browser/shortcuts.hpp"
#include "browser/url.hpp"
#include "browser/util.hpp"
#include "shield.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <shellapi.h>
#include <objbase.h>
#include <gdiplus.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <exception>
#include <memory>
#include <string>
#include <vector>

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")

namespace {

using namespace browser;
using gwb::narrow;
using gwb::widen;

// ---------------------------------------------------------------------------------------------
// Drawing helpers (GDI+)
// ---------------------------------------------------------------------------------------------

double g_scale = 1.0;

int S(int value)
{
    return static_cast<int>(std::lround(static_cast<double>(value) * g_scale));
}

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

Gdiplus::Color colorOf(unsigned int rgb, float alpha = 1.0f)
{
    float clamped = std::max(0.0f, std::min(1.0f, alpha));
    return Gdiplus::Color(static_cast<BYTE>(std::lround(clamped * 255.0f)), static_cast<BYTE>((rgb >> 16) & 0xff),
        static_cast<BYTE>((rgb >> 8) & 0xff), static_cast<BYTE>(rgb & 0xff));
}

void fillRect(Gdiplus::Graphics& g, const Rect& r, unsigned int rgb, float alpha = 1.0f)
{
    if (!r.valid())
        return;
    Gdiplus::SolidBrush brush(colorOf(rgb, alpha));
    g.FillRectangle(&brush, r.x, r.y, r.w, r.h);
}

void addRoundRect(Gdiplus::GraphicsPath& path, const Rect& r, float radius)
{
    float rad = std::min(radius, std::min(static_cast<float>(r.w), static_cast<float>(r.h)) / 2.0f);
    float x = static_cast<float>(r.x);
    float y = static_cast<float>(r.y);
    float w = static_cast<float>(r.w);
    float h = static_cast<float>(r.h);
    if (rad <= 0.0f) {
        path.AddRectangle(Gdiplus::RectF(x, y, w, h));
        return;
    }
    float d = rad * 2.0f;
    path.AddArc(x, y, d, d, 180.0f, 90.0f);
    path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
    path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

void fillRoundedRect(Gdiplus::Graphics& g, const Rect& r, int radius, unsigned int rgb, float alpha = 1.0f)
{
    if (!r.valid())
        return;
    Gdiplus::GraphicsPath path;
    addRoundRect(path, r, static_cast<float>(S(radius)));
    Gdiplus::SolidBrush brush(colorOf(rgb, alpha));
    g.FillPath(&brush, &path);
}

void strokeRoundedRect(Gdiplus::Graphics& g, const Rect& r, int radius, int lineWidth, unsigned int rgb, float alpha = 1.0f)
{
    if (!r.valid())
        return;
    Gdiplus::GraphicsPath path;
    addRoundRect(path, r, static_cast<float>(S(radius)));
    Gdiplus::Pen pen(colorOf(rgb, alpha), static_cast<float>(std::max(1, S(lineWidth))));
    g.DrawPath(&pen, &path);
}

Gdiplus::FontFamily* uiFontFamily()
{
    static Gdiplus::FontFamily* family = new Gdiplus::FontFamily(L"Segoe UI");
    return family;
}

int fontPx(double logicalSize)
{
    return std::max(8, S(static_cast<int>(std::lround(logicalSize))));
}

Gdiplus::FontStyle fontStyleOf(bool bold, bool italic)
{
    int style = Gdiplus::FontStyleRegular;
    if (bold)
        style |= Gdiplus::FontStyleBold;
    if (italic)
        style |= Gdiplus::FontStyleItalic;
    return static_cast<Gdiplus::FontStyle>(style);
}

void drawTextEllipsized(Gdiplus::Graphics& g, const Rect& area, const std::string& text, double size, bool bold, bool italic,
    unsigned int rgb, int paddingLogical, float alpha = 1.0f)
{
    if (!area.valid() || text.empty())
        return;
    int pad = S(paddingLogical);
    Gdiplus::RectF layout(static_cast<Gdiplus::REAL>(area.x + pad), static_cast<Gdiplus::REAL>(area.y),
        static_cast<Gdiplus::REAL>(std::max(1, area.w - 2 * pad)), static_cast<Gdiplus::REAL>(area.h));
    Gdiplus::Font font(uiFontFamily(), static_cast<Gdiplus::REAL>(fontPx(size)), fontStyleOf(bold, italic), Gdiplus::UnitPixel);
    Gdiplus::StringFormat format;
    format.SetAlignment(Gdiplus::StringAlignmentNear);
    format.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    format.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    format.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    Gdiplus::SolidBrush brush(colorOf(rgb, alpha));
    std::wstring wide = widen(text);
    g.DrawString(wide.c_str(), -1, &font, layout, &format, &brush);
}

void drawTextCentered(Gdiplus::Graphics& g, const Rect& area, const std::string& text, double size, bool bold, unsigned int rgb,
    float alpha = 1.0f)
{
    if (!area.valid() || text.empty())
        return;
    Gdiplus::RectF layout(static_cast<Gdiplus::REAL>(area.x + S(2)), static_cast<Gdiplus::REAL>(area.y),
        static_cast<Gdiplus::REAL>(std::max(1, area.w - S(4))), static_cast<Gdiplus::REAL>(area.h));
    Gdiplus::Font font(uiFontFamily(), static_cast<Gdiplus::REAL>(fontPx(size)), fontStyleOf(bold, false), Gdiplus::UnitPixel);
    Gdiplus::StringFormat format;
    format.SetAlignment(Gdiplus::StringAlignmentCenter);
    format.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    format.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    format.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    Gdiplus::SolidBrush brush(colorOf(rgb, alpha));
    std::wstring wide = widen(text);
    g.DrawString(wide.c_str(), -1, &font, layout, &format, &brush);
}

void drawTextLeft(Gdiplus::Graphics& g, const Rect& area, const std::string& text, double size, bool bold, unsigned int rgb,
    int paddingLogical = 8, float alpha = 1.0f)
{
    drawTextEllipsized(g, area, text, size, bold, false, rgb, paddingLogical, alpha);
}

void drawWrappedText(Gdiplus::Graphics& g, const Rect& area, const std::string& text, double size, unsigned int rgb, float alpha = 1.0f)
{
    if (!area.valid() || text.empty())
        return;
    Gdiplus::RectF layout(static_cast<Gdiplus::REAL>(area.x), static_cast<Gdiplus::REAL>(area.y),
        static_cast<Gdiplus::REAL>(area.w), static_cast<Gdiplus::REAL>(area.h));
    Gdiplus::Font font(uiFontFamily(), static_cast<Gdiplus::REAL>(fontPx(size)), Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::StringFormat format;
    format.SetAlignment(Gdiplus::StringAlignmentNear);
    format.SetLineAlignment(Gdiplus::StringAlignmentNear);
    format.SetTrimming(Gdiplus::StringTrimmingEllipsisWord);
    Gdiplus::SolidBrush brush(colorOf(rgb, alpha));
    std::wstring wide = widen(text);
    g.DrawString(wide.c_str(), -1, &font, layout, &format, &brush);
}

void drawPanel(Gdiplus::Graphics& g, const Rect& r)
{
    fillRoundedRect(g, r, 10, 0xffffff);
    strokeRoundedRect(g, r, 10, 1, 0xb9b9c6);
}

void drawChromeButton(Gdiplus::Graphics& g, const Rect& r, int kind, unsigned int rgb)
{
    float cx = static_cast<float>(r.x) + static_cast<float>(r.w) / 2.0f;
    float cy = static_cast<float>(r.y) + static_cast<float>(r.h) / 2.0f;
    float u = static_cast<float>(S(1));
    float lw = std::max(1.0f, 2.0f * u);
    Gdiplus::Pen pen(colorOf(rgb), lw);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    if (kind == 0 || kind == 1) {
        float dir = kind == 0 ? 1.0f : -1.0f;
        Gdiplus::PointF pts[3] = {
            { cx + dir * 3.0f * u, cy - 6.0f * u },
            { cx - dir * 4.0f * u, cy },
            { cx + dir * 3.0f * u, cy + 6.0f * u },
        };
        g.DrawLines(&pen, pts, 3);
    } else if (kind == 2) {
        g.DrawArc(&pen, cx - 6.2f * u, cy - 6.2f * u, 12.4f * u, 12.4f * u, -60.0f, 320.0f);
        Gdiplus::PointF pts[3] = {
            { cx + 1.0f * u, cy - 8.0f * u },
            { cx + 6.0f * u, cy - 5.0f * u },
            { cx + 2.0f * u, cy - 1.0f * u },
        };
        g.DrawLines(&pen, pts, 3);
    } else {
        Gdiplus::PointF pts[3] = {
            { cx - 7.0f * u, cy },
            { cx, cy - 6.5f * u },
            { cx + 7.0f * u, cy },
        };
        g.DrawLines(&pen, pts, 3);
        g.DrawRectangle(&pen, cx - 4.5f * u, cy, 9.0f * u, 6.0f * u);
    }
}

// ---------------------------------------------------------------------------------------------
// Key helpers
// ---------------------------------------------------------------------------------------------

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

std::string sanitizeFileName(const std::string& suggested)
{
    std::string name;
    for (char c : suggested) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (uc < 0x20 || c == '<' || c == '>' || c == ':' || c == '"' || c == '/' || c == '\\' || c == '|' || c == '?' || c == '*')
            continue;
        name.push_back(c == '\t' ? ' ' : c);
    }
    name = util::trim(name);
    while (!name.empty() && (name.back() == '.' || name.back() == ' '))
        name.pop_back();
    if (name.empty() || name == "." || name == "..")
        name = "download.bin";
    if (name.size() > 180)
        name.resize(180);
    return name;
}

std::string uniqueDownloadPath(const std::string& dir, const std::string& fileName)
{
    std::string candidate = util::pathJoin(dir, fileName);
    if (!util::fileExists(candidate))
        return candidate;
    std::string stem = fileName;
    std::string extension;
    std::size_t dot = fileName.find_last_of('.');
    if (dot != std::string::npos && dot > 0) {
        stem = fileName.substr(0, dot);
        extension = fileName.substr(dot);
    }
    for (int index = 1; index < 10000; ++index) {
        candidate = util::pathJoin(dir, stem + " (" + std::to_string(index) + ")" + extension);
        if (!util::fileExists(candidate))
            return candidate;
    }
    return util::pathJoin(dir, std::to_string(util::nowMillis()) + "-" + fileName);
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
};

struct PendingOpen {
    std::string url;
    bool privateMode = false;
    bool focusAddress = false;
};

struct DialogState {
    bool active = false;
    bool finished = false;
    ScriptDialogType type = ScriptDialogType::Alert;
    std::string title;
    std::string message;
    std::string text;
    bool field = false;
    bool accepted = false;
};

constexpr UINT kMsgOpenUrl = WM_APP + 1;
constexpr UINT kMsgCloseTab = WM_APP + 2;
constexpr UINT kMsgAction = WM_APP + 3;
constexpr UINT kMsgFilterDone = WM_APP + 4;
constexpr UINT kMsgShutdown = WM_APP + 5;
constexpr UINT kMsgCrashReload = WM_APP + 6;
constexpr UINT_PTR kTimerBanner = 1;
constexpr UINT_PTR kTimerCrash = 2;

class BrowserWindow {
public:
    enum class Overlay { NoOverlay, Menu, Shield, Settings, History, Dialog };
    enum class Focus { Web, Address, SettingsField, DialogField };
    enum class SettingField { NoField, Homepage, UserAgent };
    enum class EditMode { None, Address, SettingsHomepage, SettingsUserAgent, DialogPrompt };
    enum class ToggleSetting { JavaScript, Popups, Tracking, Shield, RestoreSession, ClearOnExit };

    static constexpr int kSettingRows = 9;
    enum MenuAction { MenuNewTab = 0, MenuNewPrivateTab, MenuHistory, MenuSettings, MenuQuit, MenuActionCount };

    BrowserWindow()
        : paths_(gwb::resolveWindowsPaths())
        , shield_(paths_)
        , history_(util::pathJoin(paths_.dataDir, "history.json"), false)
        , alive_(std::make_shared<bool>(true))
    {
    }

    ~BrowserWindow()
    {
        if (alive_)
            *alive_ = false;
        tabs_.clear();
    }

    bool create(const std::string& initialUrl)
    {
        shield_.loadRules();
        history_.load();
        editFont_ = CreateFontW(-S(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
            CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        if (!createWindow())
            return false;
        RECT client = {};
        GetClientRect(hwnd_, &client);
        width_ = std::max(1, static_cast<int>(client.right - client.left));
        height_ = std::max(1, static_cast<int>(client.bottom - client.top));
        layout();
        restoreSession(initialUrl);
        return true;
    }

    void show()
    {
        ShowWindow(hwnd_, SW_SHOW);
        UpdateWindow(hwnd_);
        SetForegroundWindow(hwnd_);
        focusWeb();
    }

private:
    // ---- window creation and messages ---------------------------------------------------------

    bool createWindow()
    {
        static bool classRegistered = false;
        HINSTANCE instance = GetModuleHandleW(nullptr);
        if (!classRegistered) {
            WNDCLASSEXW wc = {};
            wc.cbSize = sizeof(wc);
            wc.style = CS_HREDRAW | CS_VREDRAW;
            wc.lpfnWndProc = &BrowserWindow::windowProc;
            wc.hInstance = instance;
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
            wc.lpszClassName = L"GWBWindow";
            if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
                return false;
            classRegistered = true;
        }
        RECT work = {};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        int workW = static_cast<int>(work.right - work.left);
        int workH = static_cast<int>(work.bottom - work.top);
        int windowW = std::max(S(480), std::min(S(1280), workW));
        int windowH = std::max(S(360), std::min(S(800), workH));
        int windowX = work.left + (workW - windowW) / 2;
        int windowY = work.top + (workH - windowH) / 2;
        hwnd_ = CreateWindowExW(0, L"GWBWindow", L"GWB", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, windowX, windowY, windowW,
            windowH, nullptr, nullptr, instance, this);
        if (!hwnd_)
            return false;
        edit_ = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL, 0, 0, S(10), S(10), hwnd_, nullptr, instance, nullptr);
        if (edit_) {
            SendMessageW(edit_, WM_SETFONT, reinterpret_cast<WPARAM>(editFont_), TRUE);
            SendMessageW(edit_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(3), S(3)));
            SetWindowSubclass(edit_, &BrowserWindow::editSubclassProc, 1, reinterpret_cast<DWORD_PTR>(this));
            ShowWindow(edit_, SW_HIDE);
        }
        width_ = windowW;
        height_ = windowH;
        return true;
    }

    static LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
    {
        BrowserWindow* self = nullptr;
        if (message == WM_NCCREATE) {
            auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = static_cast<BrowserWindow*>(create->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            if (self)
                self->hwnd_ = hwnd;
        } else {
            self = reinterpret_cast<BrowserWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (!self)
            return DefWindowProcW(hwnd, message, wParam, lParam);
        return self->handleMessage(hwnd, message, wParam, lParam);
    }

    static LRESULT CALLBACK editSubclassProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR subclassId, DWORD_PTR refData)
    {
        BrowserWindow* self = reinterpret_cast<BrowserWindow*>(refData);
        if (self && message == WM_KEYDOWN)
            return self->handleEditKey(hwnd, wParam, lParam);
        if (message == WM_NCDESTROY)
            RemoveWindowSubclass(hwnd, &BrowserWindow::editSubclassProc, subclassId);
        return DefSubclassProc(hwnd, message, wParam, lParam);
    }

    LRESULT handleMessage(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
    {
        switch (message) {
        case WM_NCCREATE:
            return TRUE;
        case WM_NCCALCSIZE:
            if (wParam)
                return 0;
            break;
        case WM_NCACTIVATE:
            return TRUE;
        case WM_NCPAINT:
            return 0;
        case WM_GETMINMAXINFO: {
            auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
            info->ptMinTrackSize.x = S(480);
            info->ptMinTrackSize.y = S(360);
            HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
            MONITORINFO monitorInfo = { sizeof(monitorInfo) };
            if (GetMonitorInfoW(monitor, &monitorInfo)) {
                info->ptMaxPosition.x = monitorInfo.rcWork.left - monitorInfo.rcMonitor.left;
                info->ptMaxPosition.y = monitorInfo.rcWork.top - monitorInfo.rcMonitor.top;
                info->ptMaxSize.x = monitorInfo.rcWork.right - monitorInfo.rcWork.left;
                info->ptMaxSize.y = monitorInfo.rcWork.bottom - monitorInfo.rcWork.top;
            }
            return 0;
        }
        case WM_NCHITTEST: {
            POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            ScreenToClient(hwnd_, &pt);
            RECT rc = {};
            GetClientRect(hwnd_, &rc);
            int cw = static_cast<int>(rc.right - rc.left);
            int ch = static_cast<int>(rc.bottom - rc.top);
            bool zoomed = IsZoomed(hwnd_) != FALSE;
            if (!zoomed) {
                const int border = S(6);
                bool left = pt.x < border;
                bool right = pt.x >= cw - border;
                bool top = pt.y < border;
                bool bottom = pt.y >= ch - border;
                if (top && left)
                    return HTTOPLEFT;
                if (top && right)
                    return HTTOPRIGHT;
                if (bottom && left)
                    return HTBOTTOMLEFT;
                if (bottom && right)
                    return HTBOTTOMRIGHT;
                if (left)
                    return HTLEFT;
                if (right)
                    return HTRIGHT;
                if (top)
                    return HTTOP;
                if (bottom)
                    return HTBOTTOM;
            }
            if (tabBarR_.contains(pt.x, pt.y)) {
                if (closeR_.contains(pt.x, pt.y) || maxR_.contains(pt.x, pt.y) || minR_.contains(pt.x, pt.y))
                    return HTCLIENT;
                if (overlay_ == Overlay::Dialog)
                    return HTCAPTION;
                if (overlay_ != Overlay::NoOverlay)
                    return HTCLIENT;
                for (const auto& tabRect : tabRects_) {
                    if (tabRect.rect.contains(pt.x, pt.y))
                        return HTCLIENT;
                }
                if (plusR_.contains(pt.x, pt.y))
                    return HTCLIENT;
                return HTCAPTION;
            }
            return HTCLIENT;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_SIZE:
            if (wParam != SIZE_MINIMIZED) {
                int newWidth = LOWORD(lParam);
                int newHeight = HIWORD(lParam);
                if (newWidth > 0 && newHeight > 0 && (newWidth != width_ || newHeight != height_)) {
                    width_ = newWidth;
                    height_ = newHeight;
                    layout();
                    invalidate();
                }
            }
            return 0;
        case WM_PAINT:
            paint();
            return 0;
        case WM_TIMER:
            if (wParam == kTimerBanner) {
                KillTimer(hwnd_, kTimerBanner);
                clearBannerNow();
            } else if (wParam == kTimerCrash) {
                KillTimer(hwnd_, kTimerCrash);
                if (!closing_) {
                    Tab* tab = findTab(crashTabId_);
                    if (tab && tab->engine) {
                        if (isStartPageUrl(tab->url))
                            loadStartPage(*tab);
                        else
                            tab->engine->reload();
                    }
                }
                crashTabId_ = 0;
            }
            return 0;
        case WM_MOUSEWHEEL:
            if (overlay_ == Overlay::History) {
                POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
                ScreenToClient(hwnd_, &pt);
                computeHistoryLayout();
                if (historyPanelR_.contains(pt.x, pt.y)) {
                    int delta = GET_WHEEL_DELTA_WPARAM(wParam);
                    int steps = delta / WHEEL_DELTA;
                    if (steps == 0)
                        steps = delta > 0 ? 1 : -1;
                    handleHistoryScroll(-steps * 3);
                    return 0;
                }
            }
            break;
        case WM_LBUTTONDOWN:
            if (!closing_)
                handleClick(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            return 0;
        case WM_KEYDOWN:
            if (handleParentKey(wParam))
                return 0;
            break;
        case WM_SETFOCUS:
            if (focus_ == Focus::Web && overlay_ == Overlay::NoOverlay && editMode_ == EditMode::None && !closing_) {
                Tab* tab = activeTab();
                if (tab && tab->engine)
                    tab->engine->setFocus();
            }
            return 0;
        case WM_CLOSE:
            requestClose();
            return 0;
        case WM_DESTROY:
            if (!closing_)
                prepareForExit();
            if (edit_) {
                RemoveWindowSubclass(edit_, &BrowserWindow::editSubclassProc, 1);
                edit_ = nullptr;
            }
            if (editFont_) {
                DeleteObject(editFont_);
                editFont_ = nullptr;
            }
            hwnd_ = nullptr;
            PostQuitMessage(0);
            return 0;
        case kMsgOpenUrl: {
            std::unique_ptr<PendingOpen> pending(reinterpret_cast<PendingOpen*>(wParam));
            if (pending && !closing_) {
                std::string target = pending->url.empty() ? resolveHomepage() : pending->url;
                Tab* tab = createTab(target, pending->privateMode, true, pending->focusAddress);
                if (tab && !pending->focusAddress)
                    focusWeb();
            }
            return 0;
        }
        case kMsgCloseTab:
            closeTabById(static_cast<int>(wParam));
            return 0;
        case kMsgAction: {
            std::unique_ptr<std::string> action(reinterpret_cast<std::string*>(wParam));
            if (action && !closing_)
                performAction(*action);
            return 0;
        }
        case kMsgFilterDone: {
            std::unique_ptr<std::string> summary(reinterpret_cast<std::string*>(lParam));
            shield_.finishListUpdate();
            bool ok = wParam != 0;
            showBanner(summary ? *summary : std::string(), !ok, 5000);
            if (ok) {
                shield_.loadRules(true);
                applyRulesToTabs(true);
            }
            return 0;
        }
        case kMsgShutdown:
            if (!closing_) {
                prepareForExit();
                if (hwnd_)
                    DestroyWindow(hwnd_);
            }
            return 0;
        case kMsgCrashReload:
            return 0;
        default:
            break;
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    // ---- layout ---------------------------------------------------------------------------------

    void layout()
    {
        const int tabBarHeight = S(38);
        const int toolbarHeight = S(40);
        tabBarR_ = { 0, 0, width_, tabBarHeight };
        toolbarR_ = { 0, tabBarHeight, width_, toolbarHeight };
        progressR_ = { 0, tabBarHeight + toolbarHeight - S(3), width_, S(3) };
        int bannerHeight = banner_.empty() ? 0 : std::max(S(22), toolbarHeight - S(14));
        bannerR_ = { 0, tabBarHeight + toolbarHeight, width_, bannerHeight };
        int contentY = tabBarHeight + toolbarHeight + bannerHeight;
        contentR_ = { 0, contentY, width_, std::max(0, height_ - contentY) };

        closeR_ = { width_ - S(46), 0, S(46), tabBarHeight };
        maxR_ = { width_ - S(92), 0, S(46), tabBarHeight };
        minR_ = { width_ - S(138), 0, S(46), tabBarHeight };

        int tabsX = S(6);
        int tabsRight = width_ - S(142) - S(34);
        int available = std::max(S(40), tabsRight - tabsX);
        int count = static_cast<int>(tabs_.size());
        int tabWidth = count > 0 ? std::min(S(210), std::max(1, available / count)) : 0;
        if (count > 0 && tabWidth * count > available)
            tabWidth = std::max(1, available / count);
        int x = tabsX;
        tabRects_.clear();
        for (const auto& tab : tabs_) {
            Rect rect { x, 0, tabWidth, tabBarHeight };
            Rect close { x + tabWidth - S(24), (tabBarHeight - S(20)) / 2, S(20), S(20) };
            tabRects_.push_back(TabRect { rect, close, tab->id });
            x += tabWidth;
        }
        plusR_ = { std::min(x + S(2), std::max(tabsX, width_ - S(142) - S(32))), 0, S(28), tabBarHeight };

        int buttonY = tabBarHeight + (toolbarHeight - S(32)) / 2;
        int bx = S(6);
        backR_ = { bx, buttonY, S(32), S(32) };
        forwardR_ = { bx + S(34), buttonY, S(32), S(32) };
        reloadR_ = { bx + S(68), buttonY, S(32), S(32) };
        homeR_ = { bx + S(102), buttonY, S(32), S(32) };
        menuR_ = { width_ - S(40), buttonY, S(32), S(32) };
        shieldR_ = { menuR_.x - S(4) - S(72), buttonY, S(72), S(32) };
        int addressX = homeR_.x + homeR_.w + S(6);
        int addressW = std::max(S(60), shieldR_.x - S(6) - addressX);
        addressR_ = { addressX, buttonY, addressW, S(32) };

        if (overlay_ != Overlay::NoOverlay)
            layoutOverlay();
        syncEditRect();
        syncActiveBounds();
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
        int w = S(220);
        int itemHeight = S(32);
        int separatorHeight = S(7);
        int height = S(5 * 32 + 2 * 7 + 8);
        int x = std::max(S(4), std::min(width_ - w - S(4), menuR_.x + menuR_.w - w));
        int y = toolbarR_.y + toolbarR_.h + S(2);
        menuPanelR_ = { x, y, w, height };
        for (Rect& action : menuActionRects_)
            action = Rect();
        int cursorY = y + S(4);
        for (int action = 0; action < MenuActionCount; ++action) {
            menuActionRects_[action] = { x + S(4), cursorY, w - S(8), itemHeight - S(4) };
            cursorY += itemHeight;
            if (action == MenuNewPrivateTab || action == MenuSettings)
                cursorY += separatorHeight;
        }
    }

    void computeShieldLayout()
    {
        int w = S(320);
        int h = S(236);
        int x = std::max(S(4), std::min(width_ - w - S(4), shieldR_.x + shieldR_.w - w));
        int y = toolbarR_.y + toolbarR_.h + S(2);
        shieldPanelR_ = { x, y, w, h };
        shieldSiteR_ = { x + S(10), y + S(48), w - S(20), S(30) };
        shieldGlobalR_ = { x + S(10), y + S(82), w - S(20), S(30) };
        shieldUpdateR_ = { x + S(10), y + h - S(78), w - S(20), S(30) };
        shieldSettingsR_ = { x + S(10), y + h - S(42), w - S(20), S(30) };
    }

    void computeSettingsLayout()
    {
        int w = std::min(S(600), std::max(S(300), width_ - S(24)));
        int h = std::min(S(470), std::max(S(260), height_ - S(24)));
        int x = (width_ - w) / 2;
        int y = std::max(S(8), (height_ - h) / 2);
        settingsPanelR_ = { x, y, w, h };
        settingsRowHeight_ = std::max(S(24), std::min(S(34), (h - S(44) - S(52)) / kSettingRows));
        for (int i = 0; i < kSettingRows; ++i)
            settingsRowR_[i] = { x + S(12), y + S(44) + i * settingsRowHeight_, w - S(24), settingsRowHeight_ };
        int fieldX = x + std::max(S(170), w / 2 - S(10));
        settingsFieldR_[0] = { fieldX, settingsRowR_[1].y + S(3), x + w - S(22) - fieldX, settingsRowHeight_ - S(6) };
        settingsFieldR_[1] = { fieldX, settingsRowR_[2].y + S(3), x + w - S(22) - fieldX, settingsRowHeight_ - S(6) };
        int footerY = y + h - S(46);
        settingsClearR_ = { x + S(12), footerY + S(8), S(160), S(30) };
        settingsDoneR_ = { x + w - S(12) - S(90), footerY + S(8), S(90), S(30) };
    }

    void computeHistoryLayout()
    {
        int w = std::min(S(690), std::max(S(320), width_ - S(24)));
        int h = std::min(S(520), std::max(S(280), height_ - S(24)));
        int x = (width_ - w) / 2;
        int y = std::max(S(8), (height_ - h) / 2);
        historyPanelR_ = { x, y, w, h };
        historyListR_ = { x + S(10), y + S(44), w - S(20), h - S(44) - S(52) };
        historyClearR_ = { x + S(12), y + h - S(42), S(140), S(30) };
        historyCloseR_ = { x + w - S(12) - S(90), y + h - S(42), S(90), S(30) };
        historyRowHeight_ = S(30);
    }

    void computeDialogLayout()
    {
        int w = std::min(S(480), std::max(S(300), width_ - S(30)));
        int h = S(dialog_.field ? 236 : 200);
        int x = (width_ - w) / 2;
        int y = std::max(S(8), (height_ - h) / 2);
        dialogPanelR_ = { x, y, w, h };
        dialogFieldR_ = dialog_.field ? Rect { x + S(20), y + h - S(112), w - S(40), S(30) } : Rect();
        int buttonY = y + h - S(48);
        bool hasCancel = dialog_.type != ScriptDialogType::Alert;
        dialogOkR_ = { x + w - S(20) - S(86), buttonY, S(86), S(30) };
        dialogCancelR_ = hasCancel ? Rect { dialogOkR_.x - S(8) - S(86), buttonY, S(86), S(30) } : Rect();
    }

    Rect addressEditRect() const
    {
        return Rect { addressR_.x + S(12), addressR_.y + S(6), std::max(S(10), addressR_.w - S(24)), std::max(S(10), addressR_.h - S(12)) };
    }

    Rect settingsEditRect(int index) const
    {
        const Rect& field = settingsFieldR_[index];
        return Rect { field.x + S(7), field.y + S(4), std::max(S(10), field.w - S(14)), std::max(S(10), field.h - S(8)) };
    }

    Rect dialogEditRect() const
    {
        return Rect { dialogFieldR_.x + S(8), dialogFieldR_.y + S(5), std::max(S(10), dialogFieldR_.w - S(16)),
            std::max(S(10), dialogFieldR_.h - S(10)) };
    }

    void syncEditRect()
    {
        if (!edit_ || editMode_ == EditMode::None)
            return;
        Rect r;
        switch (editMode_) {
        case EditMode::Address: r = addressEditRect(); break;
        case EditMode::SettingsHomepage: r = settingsEditRect(0); break;
        case EditMode::SettingsUserAgent: r = settingsEditRect(1); break;
        case EditMode::DialogPrompt: r = dialogEditRect(); break;
        default: return;
        }
        MoveWindow(edit_, r.x, r.y, std::max(S(10), r.w), std::max(S(10), r.h), TRUE);
    }

    // ---- text editing (native EDIT control) ------------------------------------------------------

    void showEdit(EditMode mode, const std::string& text, const Rect& rect, bool selectAll)
    {
        if (!edit_)
            return;
        editMode_ = mode;
        std::wstring wide = widen(text);
        SetWindowTextW(edit_, wide.c_str());
        MoveWindow(edit_, rect.x, rect.y, std::max(S(10), rect.w), std::max(S(10), rect.h), TRUE);
        ShowWindow(edit_, SW_SHOW);
        SendMessageW(edit_, WM_SETFONT, reinterpret_cast<WPARAM>(editFont_), TRUE);
        SetFocus(edit_);
        SendMessageW(edit_, EM_SETSEL, selectAll ? 0 : static_cast<WPARAM>(wide.size()), selectAll ? -1 : static_cast<LPARAM>(wide.size()));
    }

    void hideEdit()
    {
        if (editMode_ == EditMode::None)
            return;
        editMode_ = EditMode::None;
        if (!edit_)
            return;
        bool hadFocus = GetFocus() == edit_;
        ShowWindow(edit_, SW_HIDE);
        if (hadFocus && !closing_ && hwnd_)
            SetFocus(hwnd_);
    }

    std::string readEditText() const
    {
        if (!edit_)
            return std::string();
        int length = GetWindowTextLengthW(edit_);
        if (length <= 0)
            return std::string();
        std::wstring buffer(static_cast<std::size_t>(length) + 1, L'\0');
        int copied = GetWindowTextW(edit_, &buffer[0], length + 1);
        if (copied <= 0)
            return std::string();
        buffer.resize(static_cast<std::size_t>(copied));
        return narrow(buffer.data(), buffer.size());
    }

    bool editKeyIsNative(WPARAM vk) const
    {
        switch (vk) {
        case 'A': case 'C': case 'V': case 'X': case 'Y': case 'Z':
        case VK_BACK: case VK_DELETE: case VK_LEFT: case VK_RIGHT: case VK_HOME: case VK_END:
            return true;
        default:
            return false;
        }
    }

    bool tryEditBrowserShortcut(WPARAM vk)
    {
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        if (!ctrl || alt || editKeyIsNative(vk))
            return false;
        std::string token = keyTokenFromVirtualKey(vk);
        if (token.empty())
            return false;
        std::string spec = portableEventSpec(token, ctrl, alt, shift, false, false);
        return !spec.empty() && handleShortcutSpec(spec);
    }

    LRESULT handleEditKey(HWND hwnd, WPARAM vk, LPARAM lParam)
    {
        if (editMode_ == EditMode::Address) {
            if (vk == VK_RETURN) {
                commitAddressEdit();
                return 0;
            }
            if (vk == VK_ESCAPE) {
                cancelAddressEdit();
                return 0;
            }
            if (tryEditBrowserShortcut(vk))
                return 0;
            return DefSubclassProc(hwnd, WM_KEYDOWN, vk, lParam);
        }
        if (editMode_ == EditMode::SettingsHomepage || editMode_ == EditMode::SettingsUserAgent) {
            if (vk == VK_RETURN || vk == VK_ESCAPE) {
                commitSettingsField();
                invalidate();
                return 0;
            }
            if (vk == VK_TAB) {
                bool homepage = editMode_ == EditMode::SettingsHomepage;
                commitSettingsField();
                setSettingsField(homepage ? SettingField::UserAgent : SettingField::Homepage);
                return 0;
            }
            if (tryEditBrowserShortcut(vk))
                return 0;
            return DefSubclassProc(hwnd, WM_KEYDOWN, vk, lParam);
        }
        if (editMode_ == EditMode::DialogPrompt) {
            if (vk == VK_RETURN) {
                finishDialog(true);
                return 0;
            }
            if (vk == VK_ESCAPE) {
                finishDialog(false);
                return 0;
            }
            return DefSubclassProc(hwnd, WM_KEYDOWN, vk, lParam);
        }
        return DefSubclassProc(hwnd, WM_KEYDOWN, vk, lParam);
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

    bool isActive(const Tab* tab) const { return tab && activeTab() == tab; }

    std::string resolveHomepage() const
    {
        if (shield_.settings.homepage.empty() || isStartPageUrl(shield_.settings.homepage))
            return kStartPageUrl;
        AddressInput input = classifyInput(shield_.settings.homepage, shield_.settings.searchEngine);
        return input.kind == InputKind::StartPage || input.url.empty() ? std::string(kStartPageUrl) : input.url;
    }

    std::string currentAddressText() const
    {
        Tab* tab = activeTab();
        if (!tab)
            return std::string();
        if (tab->url.empty() || isStartPageUrl(tab->url) || tab->url == "about:blank")
            return std::string();
        return displayAddress(tab->url, shield_.settings.showFullUrl);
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
                invalidate();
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
                tab->url = kStartPageUrl;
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
                invalidate();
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
            if (closing_ || url.empty() || url == "about:blank" || !hwnd_)
                return;
            auto* pending = new PendingOpen { url, false, false };
            if (!PostMessageW(hwnd_, kMsgOpenUrl, reinterpret_cast<WPARAM>(pending), 0))
                delete pending;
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
        cb.onDownloadRequested = [this](const std::string&, const std::string& suggestedFilename, const std::string&) -> std::string {
            if (closing_)
                return std::string();
            std::string dir = shield_.settings.downloadDirectory.empty() ? paths_.downloadsDir : shield_.settings.downloadDirectory;
            util::ensureDir(dir);
            std::string fileName = sanitizeFileName(suggestedFilename);
            std::string target = uniqueDownloadPath(dir, fileName);
            showBanner("Downloading " + fileName + u8"\u2026", false, 0);
            return target;
        };
        cb.onDownloadProgress = [this](const std::string&, const std::string& path, long long, long long, bool finished, bool ok,
                                    const std::string& error) {
            if (closing_ || !finished)
                return;
            if (ok) {
                std::string fileName = path;
                std::size_t slash = fileName.find_last_of("/\\");
                if (slash != std::string::npos)
                    fileName = fileName.substr(slash + 1);
                showBanner("Downloaded " + fileName, false, 4000);
            } else {
                showBanner("Download failed" + (error.empty() ? std::string() : ": " + error), true, 5000);
            }
        };
        cb.onKeyEvent = [this](const std::string& eventSpec, const std::string&) -> bool {
            if (closing_)
                return false;
            return handleShortcutSpec(eventSpec);
        };
        cb.onPageFocused = [this]() { focusWebOnContentClick(); };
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
                showBanner(reason + u8" \u2014 reloading\u2026", true, 3000);
                if (hwnd_) {
                    KillTimer(hwnd_, kTimerCrash);
                    crashTabId_ = tabId;
                    SetTimer(hwnd_, kTimerCrash, 800, nullptr);
                }
            } else {
                showBanner(reason + u8" \u2014 reload the page manually.", true, 0);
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
        options.nativeDisplay = nullptr;
        try {
            tab.engine = createBrowserEngine(options);
        } catch (const std::exception& exception) {
            showBanner(std::string("Could not start the WebKit engine: ") + exception.what(), true, 0);
            return false;
        }
        tab.engine->setCallbacks(makeCallbacks(tab.id));
        tab.engine->attachTo(NativeHandle(hwnd_));
        tab.engine->setBounds(contentR_.x, contentR_.y, contentR_.w, contentR_.h);
        tab.engine->setVisible(isActive(&tab));
        if (tab.zoom != 1.0)
            tab.engine->setZoom(tab.zoom);
        std::string target = tab.pendingUrl.empty() ? tab.url : tab.pendingUrl;
        if (target.empty() || isStartPageUrl(target))
            loadStartPage(tab);
        else
            tab.engine->loadUrl(target);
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
        data.platform = "windows";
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
        hideEdit();
        activeIndex_ = index;
        Tab* tab = tabs_[static_cast<std::size_t>(index)].get();
        overlay_ = Overlay::NoOverlay;
        focus_ = Focus::Web;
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
        updateChrome();
        if (tab->engine)
            tab->engine->setFocus();
        invalidate();
    }

    void closeTab(int index)
    {
        if (closing_ || index < 0 || index >= static_cast<int>(tabs_.size()))
            return;
        hideEdit();
        bool wasActive = index == activeIndex_;
        std::unique_ptr<Tab> owned = std::move(tabs_[static_cast<std::size_t>(index)]);
        tabs_.erase(tabs_.begin() + index);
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
            layout();
            invalidate();
        }
    }

    void closeTabById(int id)
    {
        for (std::size_t i = 0; i < tabs_.size(); ++i) {
            if (tabs_[i]->id == id) {
                closeTab(static_cast<int>(i));
                return;
            }
        }
    }

    void scheduleCloseTab(int id)
    {
        if (hwnd_)
            PostMessageW(hwnd_, kMsgCloseTab, static_cast<WPARAM>(id), 0);
    }

    void scheduleOpenUrl(const std::string& url, bool privateMode, bool focusAddress)
    {
        if (!hwnd_)
            return;
        auto* pending = new PendingOpen { url, privateMode, focusAddress };
        if (!PostMessageW(hwnd_, kMsgOpenUrl, reinterpret_cast<WPARAM>(pending), 0))
            delete pending;
    }

    void scheduleAction(const std::string& action)
    {
        if (!hwnd_)
            return;
        auto* copy = new std::string(action);
        if (!PostMessageW(hwnd_, kMsgAction, reinterpret_cast<WPARAM>(copy), 0))
            delete copy;
    }

    void performAction(const std::string& action)
    {
        if (action == "settings")
            openOverlay(Overlay::Settings);
        else if (action == "history")
            openOverlay(Overlay::History);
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

    void finishDialog(bool accepted)
    {
        if (!dialog_.active)
            return;
        if (dialog_.field && accepted && editMode_ == EditMode::DialogPrompt)
            dialog_.text = readEditText();
        dialog_.accepted = accepted;
        dialog_.finished = true;
    }

    bool runScriptDialog(const ScriptDialogRequest& request, bool& accepted, std::string& response)
    {
        if (closing_ || !hwnd_)
            return false;
        if (overlay_ == Overlay::Settings)
            commitSettingsField();
        hideEdit();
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
        computeDialogLayout();
        setEngineShown(false);
        hideEdit();
        if (dialog_.field) {
            focus_ = Focus::DialogField;
            showEdit(EditMode::DialogPrompt, dialog_.text, dialogEditRect(), true);
        } else {
            focus_ = Focus::Web;
            SetFocus(hwnd_);
        }
        invalidate();

        MSG msg;
        bool quitSeen = false;
        while (!dialog_.finished && IsWindow(hwnd_)) {
            BOOL result = GetMessageW(&msg, nullptr, 0, 0);
            if (result <= 0) {
                if (result == 0) {
                    PostQuitMessage(static_cast<int>(msg.wParam));
                    quitSeen = true;
                } else if (result < 0) {
                    quitSeen = true;
                }
                dialog_.accepted = false;
                dialog_.finished = true;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        accepted = dialog_.accepted;
        response = dialog_.field && dialog_.accepted ? dialog_.text : std::string();
        hideEdit();
        bool shutdown = pendingShutdown_;
        dialog_.active = false;
        dialog_.finished = false;
        overlay_ = Overlay::NoOverlay;
        focus_ = Focus::Web;
        if (!shutdown && !closing_ && IsWindow(hwnd_)) {
            setEngineShown(true);
            Tab* tab = activeTab();
            if (tab && tab->engine)
                tab->engine->setFocus();
            invalidate();
        }
        if (shutdown && IsWindow(hwnd_))
            PostMessageW(hwnd_, kMsgShutdown, 0, 0);
        if (quitSeen) {
            accepted = false;
            response.clear();
            return false;
        }
        return true;
    }

    // ---- settings, shield and overlays -----------------------------------------------------------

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
        showBanner(u8"Updating filter lists\u2026", false, 0);
        HWND target = hwnd_;
        shield_.updateLists([target](bool ok, const std::string& summary) {
            if (!target || !IsWindow(target))
                return;
            auto* copy = new std::string(summary);
            if (!PostMessageW(target, kMsgFilterDone, ok ? 1 : 0, reinterpret_cast<LPARAM>(copy)))
                delete copy;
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
        invalidate();
    }

    void commitSettingsField()
    {
        if (editMode_ == EditMode::SettingsHomepage) {
            shield_.settings.homepage = util::trim(readEditText());
            shield_.saveSettings();
            hideEdit();
        } else if (editMode_ == EditMode::SettingsUserAgent) {
            shield_.settings.userAgent = sanitizeUserAgent(readEditText());
            shield_.saveSettings();
            applySettingsToTabs();
            hideEdit();
        }
        settingsField_ = SettingField::NoField;
    }

    void setSettingsField(SettingField field)
    {
        if (settingsField_ == field && (editMode_ == EditMode::SettingsHomepage || editMode_ == EditMode::SettingsUserAgent))
            return;
        commitSettingsField();
        settingsField_ = field;
        focus_ = Focus::SettingsField;
        computeSettingsLayout();
        if (field == SettingField::Homepage)
            showEdit(EditMode::SettingsHomepage, shield_.settings.homepage, settingsEditRect(0), true);
        else if (field == SettingField::UserAgent)
            showEdit(EditMode::SettingsUserAgent, shield_.settings.userAgent, settingsEditRect(1), true);
        invalidate();
    }

    void setEngineShown(bool shown)
    {
        Tab* tab = activeTab();
        if (!tab || !tab->engine)
            return;
        if (shown) {
            if (contentR_.valid())
                tab->engine->setBounds(contentR_.x, contentR_.y, contentR_.w, contentR_.h);
            tab->engine->setVisible(true);
        } else {
            tab->engine->setVisible(false);
        }
    }

    void openOverlay(Overlay overlay)
    {
        if (overlay_ == Overlay::Dialog || closing_)
            return;
        if (overlay_ == Overlay::Settings)
            commitSettingsField();
        hideEdit();
        if (overlay == Overlay::History) {
            historyEntries_ = history_.recent(200);
            historyScroll_ = 0;
        }
        overlay_ = overlay;
        focus_ = Focus::Web;
        settingsField_ = SettingField::NoField;
        setEngineShown(false);
        layoutOverlay();
        SetFocus(hwnd_);
        invalidate();
    }

    void closeOverlay()
    {
        if (overlay_ == Overlay::Dialog)
            return;
        if (overlay_ == Overlay::Settings)
            commitSettingsField();
        overlay_ = Overlay::NoOverlay;
        settingsField_ = SettingField::NoField;
        focusWeb();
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
        if (overlay_ == Overlay::Dialog || closing_)
            return;
        if (editMode_ == EditMode::SettingsHomepage || editMode_ == EditMode::SettingsUserAgent)
            commitSettingsField();
        overlay_ = Overlay::NoOverlay;
        settingsField_ = SettingField::NoField;
        focus_ = Focus::Address;
        Tab* tab = activeTab();
        if (tab && tab->engine) {
            setEngineShown(true);
            tab->engine->releaseFocus();
        }
        addressText_ = currentAddressText();
        layout();
        showEdit(EditMode::Address, addressText_, addressEditRect(), true);
        invalidate();
    }

    void commitAddressEdit()
    {
        if (editMode_ != EditMode::Address)
            return;
        std::string text = util::trim(readEditText());
        hideEdit();
        focus_ = Focus::Web;
        if (text.empty()) {
            focusWeb();
            return;
        }
        Tab* tab = activeTab();
        if (tab)
            navigateTab(*tab, text);
        focusWeb();
    }

    void cancelAddressEdit()
    {
        if (editMode_ != EditMode::Address)
            return;
        hideEdit();
        focus_ = Focus::Web;
        focusWeb();
    }

    void focusWeb()
    {
        if (overlay_ == Overlay::Dialog || closing_)
            return;
        if (editMode_ == EditMode::SettingsHomepage || editMode_ == EditMode::SettingsUserAgent)
            commitSettingsField();
        if (editMode_ != EditMode::None)
            hideEdit();
        overlay_ = Overlay::NoOverlay;
        settingsField_ = SettingField::NoField;
        focus_ = Focus::Web;
        addressText_ = currentAddressText();
        layout();
        setEngineShown(true);
        Tab* tab = activeTab();
        if (tab && tab->engine)
            tab->engine->setFocus();
        invalidate();
    }

    void focusWebOnContentClick()
    {
        if (closing_ || overlay_ == Overlay::Dialog)
            return;
        bool changed = false;
        if (editMode_ != EditMode::None) {
            hideEdit();
            changed = true;
        }
        if (focus_ != Focus::Web) {
            focus_ = Focus::Web;
            changed = true;
        }
        if (overlay_ != Overlay::NoOverlay) {
            overlay_ = Overlay::NoOverlay;
            setEngineShown(true);
            changed = true;
        }
        if (changed) {
            addressText_ = currentAddressText();
            invalidate();
        }
    }

    void updateChrome()
    {
        if (closing_ || !hwnd_)
            return;
        Tab* tab = activeTab();
        if (!tab) {
            SetWindowTextW(hwnd_, L"GWB");
            return;
        }
        if (focus_ != Focus::Address && editMode_ != EditMode::Address)
            addressText_ = currentAddressText();
        std::string title = tab->title.empty() ? hostFromUrl(tab->url) : tab->title;
        if (title.empty())
            title = "GWB";
        if (tab->privateMode)
            title = "Private " + std::string(u8"\u2014") + " " + title;
        std::string windowTitle = title == "GWB" ? title : title + " " + std::string(u8"\u2014") + " GWB";
        SetWindowTextW(hwnd_, widen(windowTitle).c_str());
        layout();
        invalidate();
    }

    void invalidate()
    {
        if (hwnd_)
            InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void clearBannerNow()
    {
        if (banner_.empty())
            return;
        banner_.clear();
        bannerError_ = false;
        layout();
        invalidate();
    }

    void hideBanner()
    {
        if (hwnd_)
            KillTimer(hwnd_, kTimerBanner);
        clearBannerNow();
    }

    void showBanner(const std::string& message, bool error, int autoHideMs)
    {
        if (closing_)
            return;
        banner_ = message;
        bannerError_ = error;
        layout();
        invalidate();
        if (hwnd_) {
            KillTimer(hwnd_, kTimerBanner);
            if (autoHideMs > 0)
                SetTimer(hwnd_, kTimerBanner, static_cast<UINT>(autoHideMs), nullptr);
        }
    }

    // ---- session ---------------------------------------------------------------------------------

    void saveSession()
    {
        if (closing_ && tabs_.empty())
            return;
        Json root = Json::object();
        Json jsonTabs = Json::array();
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
            jsonTabs.push(item);
            if (tab.get() == current)
                active = normalIndex;
            ++normalIndex;
        }
        root["tabs"] = jsonTabs;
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
                    Json jsonTabs = root.getArray("tabs");
                    for (const auto& item : jsonTabs.items()) {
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
            pendingShutdown_ = true;
            finishDialog(false);
            return;
        }
        prepareForExit();
        if (hwnd_)
            DestroyWindow(hwnd_);
    }

    void prepareForExit()
    {
        if (closing_)
            return;
        saveSession();
        closing_ = true;
        if (alive_)
            *alive_ = false;
        if (shield_.settings.clearOnExit)
            history_.clear();
        history_.save();
        shield_.saveSettings();
        if (hwnd_) {
            KillTimer(hwnd_, kTimerBanner);
            KillTimer(hwnd_, kTimerCrash);
        }
        hideEdit();
        tabs_.clear();
        activeIndex_ = -1;
        overlay_ = Overlay::NoOverlay;
        dialog_.active = false;
        dialog_.finished = false;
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
        if (overlay_ != Overlay::NoOverlay && overlay_ != Overlay::Dialog)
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
        if (overlay_ != Overlay::NoOverlay && overlay_ != Overlay::Dialog)
            closeOverlay();
        Tab* tab = activeTab();
        if (tab) {
            navigateTab(*tab, resolveHomepage());
            focusWeb();
        }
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

    void handleHistoryScroll(int delta)
    {
        computeHistoryLayout();
        int visibleRows = std::max(1, historyListR_.h / historyRowHeight_);
        int maxScroll = std::max(0, static_cast<int>(historyEntries_.size()) - visibleRows);
        historyScroll_ = std::max(0, std::min(maxScroll, historyScroll_ + delta));
        invalidate();
    }

    // ---- keyboard shortcuts ----------------------------------------------------------------------

    bool handleShortcutSpec(const std::string& spec)
    {
        if (spec.empty())
            return false;
        auto matches = [&spec](const char* shortcut) { return shortcutMatches(shortcut, spec); };
        if (matches("Primary+T")) {
            newTabAction(false);
            return true;
        }
        if (matches("Primary+Shift+P")) {
            newTabAction(true);
            return true;
        }
        if (matches("Primary+W")) {
            if (Tab* tab = activeTab())
                scheduleCloseTab(tab->id);
            return true;
        }
        if (matches("Control+Tab")) {
            cycleTab(1);
            return true;
        }
        if (matches("Control+Shift+Tab")) {
            cycleTab(-1);
            return true;
        }
        if (matches("Primary+L")) {
            focusAddressBar();
            return true;
        }
        if (matches("Primary+Shift+R")) {
            Tab* tab = activeTab();
            if (tab && tab->engine)
                tab->engine->reloadIgnoringCache();
            return true;
        }
        if (matches("Primary+R")) {
            reloadActive();
            return true;
        }
        if (matches("Primary+[")) {
            goBack();
            return true;
        }
        if (matches("Primary+]" )) {
            goForward();
            return true;
        }
        if (matches("Alt+Left")) {
            goBack();
            return true;
        }
        if (matches("Alt+Right")) {
            goForward();
            return true;
        }
        if (matches("Primary+H")) {
            openOverlay(Overlay::History);
            return true;
        }
        if (matches("Primary+,")) {
            openOverlay(Overlay::Settings);
            return true;
        }
        if (matches("Primary+=")) {
            changeZoom(1.1);
            return true;
        }
        if (matches("Primary+Minus")) {
            changeZoom(1.0 / 1.1);
            return true;
        }
        if (matches("Primary+0")) {
            changeZoom(0.0);
            return true;
        }
        if (matches("Primary+Shift+H") || matches("Alt+Home")) {
            goHome();
            return true;
        }
        if (spec == "Escape") {
            Tab* tab = activeTab();
            if (tab && tab->loading && tab->engine) {
                tab->engine->stopLoading();
                return true;
            }
            return false;
        }
        if (spec == "F5") {
            reloadActive();
            return true;
        }
        if (spec == "F11") {
            if (hwnd_)
                ShowWindow(hwnd_, IsZoomed(hwnd_) ? SW_RESTORE : SW_MAXIMIZE);
            return true;
        }
        return false;
    }

    bool handleParentKey(WPARAM vk)
    {
        if (overlay_ == Overlay::Dialog) {
            if (editMode_ == EditMode::DialogPrompt) {
                if (vk == VK_RETURN) {
                    finishDialog(true);
                    return true;
                }
                if (vk == VK_ESCAPE) {
                    finishDialog(false);
                    return true;
                }
                return false;
            }
            if (vk == VK_RETURN) {
                finishDialog(true);
                return true;
            }
            if (vk == VK_ESCAPE) {
                finishDialog(dialog_.type == ScriptDialogType::Alert);
                return true;
            }
            return false;
        }
        if (overlay_ == Overlay::Menu || overlay_ == Overlay::Shield) {
            if (vk == VK_ESCAPE) {
                closeOverlay();
                return true;
            }
            return false;
        }
        if (overlay_ == Overlay::History) {
            if (vk == VK_ESCAPE) {
                closeOverlay();
                return true;
            }
            if (vk == VK_DOWN) {
                handleHistoryScroll(1);
                return true;
            }
            if (vk == VK_UP) {
                handleHistoryScroll(-1);
                return true;
            }
            if (vk == VK_NEXT || vk == VK_PRIOR) {
                computeHistoryLayout();
                int rows = std::max(1, historyListR_.h / historyRowHeight_);
                handleHistoryScroll(vk == VK_NEXT ? rows - 1 : -(rows - 1));
                return true;
            }
            return false;
        }
        if (overlay_ == Overlay::Settings) {
            if (vk == VK_ESCAPE) {
                closeOverlay();
                return true;
            }
            return false;
        }
        if (focus_ == Focus::Address)
            return false;
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        bool meta = ((GetKeyState(VK_LWIN) | GetKeyState(VK_RWIN)) & 0x8000) != 0;
        std::string token = keyTokenFromVirtualKey(vk);
        if (token.empty())
            return false;
        if (!(ctrl || alt || vk == VK_F5 || vk == VK_F11 || vk == VK_ESCAPE))
            return false;
        std::string spec = portableEventSpec(token, ctrl, alt, shift, meta, false);
        if (spec.empty())
            return false;
        return handleShortcutSpec(spec);
    }

    // ---- mouse -----------------------------------------------------------------------------------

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

    void toggleMaximize()
    {
        if (hwnd_)
            ShowWindow(hwnd_, IsZoomed(hwnd_) ? SW_RESTORE : SW_MAXIMIZE);
    }

    void handleClick(int x, int y)
    {
        // Window buttons always work, also while an overlay or dialog is open.
        if (closeR_.contains(x, y)) {
            requestClose();
            return;
        }
        if (maxR_.contains(x, y)) {
            toggleMaximize();
            return;
        }
        if (minR_.contains(x, y)) {
            ShowWindow(hwnd_, SW_MINIMIZE);
            return;
        }

        if (overlay_ == Overlay::Dialog) {
            computeDialogLayout();
            if (dialog_.field && dialogFieldR_.contains(x, y)) {
                if (editMode_ != EditMode::DialogPrompt) {
                    focus_ = Focus::DialogField;
                    showEdit(EditMode::DialogPrompt, dialog_.text, dialogEditRect(), false);
                }
                return;
            }
            if (dialogOkR_.contains(x, y)) {
                finishDialog(true);
                return;
            }
            if (dialogCancelR_.valid() && dialogCancelR_.contains(x, y)) {
                finishDialog(false);
                return;
            }
            return;
        }
        if (overlay_ == Overlay::Menu) {
            int action = menuActionAt(x, y);
            if (action >= 0)
                performMenuAction(action);
            else
                closeOverlay();
            return;
        }
        if (overlay_ == Overlay::Shield) {
            computeShieldLayout();
            if (!shieldPanelR_.contains(x, y)) {
                closeOverlay();
                return;
            }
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
                    invalidate();
                }
            };
            if (shieldSiteR_.contains(x, y)) {
                switchSite();
            } else if (shieldGlobalR_.contains(x, y)) {
                toggleSetting(ToggleSetting::Shield);
                layoutOverlay();
                invalidate();
            } else if (shieldUpdateR_.contains(x, y)) {
                closeOverlay();
                updateFilterLists();
            } else if (shieldSettingsR_.contains(x, y)) {
                openOverlay(Overlay::Settings);
            }
            return;
        }
        if (overlay_ == Overlay::Settings) {
            computeSettingsLayout();
            if (!settingsPanelR_.contains(x, y)) {
                closeOverlay();
                return;
            }
            if (settingsClearR_.contains(x, y)) {
                clearHistoryNow();
                invalidate();
                return;
            }
            if (settingsDoneR_.contains(x, y)) {
                closeOverlay();
                return;
            }
            if (settingsRowR_[0].contains(x, y)) {
                int next = (static_cast<int>(shield_.settings.searchEngine) + 1) % 6;
                shield_.settings.searchEngine = static_cast<SearchEngine>(next);
                shield_.saveSettings();
                invalidate();
                return;
            }
            if (settingsRowR_[1].contains(x, y)) {
                setSettingsField(SettingField::Homepage);
                return;
            }
            if (settingsRowR_[2].contains(x, y)) {
                setSettingsField(SettingField::UserAgent);
                return;
            }
            static const ToggleSetting rowToggles[6] = { ToggleSetting::JavaScript, ToggleSetting::Popups, ToggleSetting::Tracking,
                ToggleSetting::Shield, ToggleSetting::RestoreSession, ToggleSetting::ClearOnExit };
            for (int i = 0; i < 6; ++i) {
                if (settingsRowR_[3 + i].contains(x, y)) {
                    toggleSetting(rowToggles[i]);
                    return;
                }
            }
            return;
        }
        if (overlay_ == Overlay::History) {
            computeHistoryLayout();
            if (!historyPanelR_.contains(x, y)) {
                closeOverlay();
                return;
            }
            if (historyClearR_.contains(x, y)) {
                clearHistoryNow();
                computeHistoryLayout();
                invalidate();
                return;
            }
            if (historyCloseR_.contains(x, y)) {
                closeOverlay();
                return;
            }
            if (historyListR_.contains(x, y)) {
                int row = (y - historyListR_.y + historyScroll_ * historyRowHeight_) / historyRowHeight_;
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

        if (tabBarR_.contains(x, y)) {
            for (std::size_t i = 0; i < tabRects_.size() && i < tabs_.size(); ++i) {
                if (tabRects_[i].close.contains(x, y)) {
                    scheduleCloseTab(tabRects_[i].id);
                    return;
                }
                if (tabRects_[i].rect.contains(x, y)) {
                    selectTab(static_cast<int>(i));
                    return;
                }
            }
            if (plusR_.contains(x, y)) {
                newTabAction(false);
                return;
            }
            return;
        }

        if (toolbarR_.contains(x, y)) {
            if (backR_.contains(x, y))
                goBack();
            else if (forwardR_.contains(x, y))
                goForward();
            else if (reloadR_.contains(x, y))
                reloadActive();
            else if (homeR_.contains(x, y))
                goHome();
            else if (addressR_.contains(x, y))
                focusAddressBar();
            else if (shieldR_.contains(x, y))
                toggleOverlay(Overlay::Shield);
            else if (menuR_.contains(x, y))
                toggleOverlay(Overlay::Menu);
            return;
        }

        if (bannerR_.valid() && bannerR_.contains(x, y)) {
            hideBanner();
            return;
        }

        if (contentR_.contains(x, y)) {
            focusWebOnContentClick();
            Tab* tab = activeTab();
            if (tab && tab->engine)
                tab->engine->setFocus();
        }
    }

    // ---- drawing ---------------------------------------------------------------------------------

    void paint()
    {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd_, &ps);
        if (hdc && width_ > 0 && height_ > 0) {
            HDC memoryDc = CreateCompatibleDC(hdc);
            HBITMAP bitmap = CreateCompatibleBitmap(hdc, width_, height_);
            if (memoryDc && bitmap) {
                HGDIOBJ oldBitmap = SelectObject(memoryDc, bitmap);
                {
                    Gdiplus::Graphics g(memoryDc);
                    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
                    drawChromeBase(g);
                    if (overlay_ != Overlay::NoOverlay)
                        drawOverlay(g);
                }
                BitBlt(hdc, 0, 0, width_, height_, memoryDc, 0, 0, SRCCOPY);
                SelectObject(memoryDc, oldBitmap);
            }
            if (bitmap)
                DeleteObject(bitmap);
            if (memoryDc)
                DeleteDC(memoryDc);
        }
        EndPaint(hwnd_, &ps);
    }

    void drawChromeBase(Gdiplus::Graphics& g)
    {
        fillRect(g, Rect { 0, 0, width_, height_ }, 0xf9f9fb);
        fillRect(g, tabBarR_, 0xdee1e6);
        fillRect(g, Rect { 0, tabBarR_.y + tabBarR_.h - S(1), width_, std::max(1, S(1)) }, 0xb9b9c6);

        // Tabs in the title bar (Firefox-style).
        Tab* active = activeTab();
        for (std::size_t i = 0; i < tabRects_.size() && i < tabs_.size(); ++i) {
            const Tab& tab = *tabs_[i];
            const TabRect& tabRect = tabRects_[i];
            bool isCurrent = active == &tab;
            if (isCurrent)
                fillRoundedRect(g, Rect { tabRect.rect.x + S(1), S(5), tabRect.rect.w - S(2), tabRect.rect.h - S(4) }, 8, 0xf9f9fb);
            std::string label = tab.title;
            if (label.empty())
                label = isStartPageUrl(tab.url) || tab.url.empty() ? (tab.privateMode ? "New Private Tab" : "New Tab") : hostFromUrl(tab.url);
            if (tab.privateMode)
                label = "Private " + std::string(u8"\u00B7") + " " + label;
            Rect titleArea { tabRect.rect.x + S(10), tabRect.rect.y, std::max(S(10), tabRect.rect.w - S(34)), tabRect.rect.h };
            drawTextEllipsized(g, titleArea, label, 12.5, isCurrent, tab.privateMode, isCurrent ? 0x15141a : 0x3c3c48, 0);
            drawTextCentered(g, tabRect.close, u8"\u00D7", 15.0, false, isCurrent ? 0x3c3c48 : 0x6a6a78);
        }
        if (plusR_.valid())
            drawTextCentered(g, plusR_, "+", 20.0, false, 0x2b2b36);

        // Window buttons (minimize, maximize/restore, close).
        {
            float cap = static_cast<float>(S(1.5));
            Gdiplus::Pen pen(colorOf(0x2b2b36), std::max(1.0f, cap));
            pen.SetLineJoin(Gdiplus::LineJoinRound);
            float minCx = static_cast<float>(minR_.x) + static_cast<float>(minR_.w) / 2.0f;
            float minCy = static_cast<float>(minR_.y) + static_cast<float>(minR_.h) / 2.0f;
            g.DrawLine(&pen, minCx - 6.0f * static_cast<float>(S(1)), minCy + 4.0f * static_cast<float>(S(1)), minCx + 6.0f * static_cast<float>(S(1)),
                minCy + 4.0f * static_cast<float>(S(1)));
            float u = static_cast<float>(S(1));
            float cx = static_cast<float>(maxR_.x) + static_cast<float>(maxR_.w) / 2.0f;
            float cy = static_cast<float>(maxR_.y) + static_cast<float>(maxR_.h) / 2.0f;
            if (IsZoomed(hwnd_)) {
                g.DrawRectangle(&pen, cx - 4.0f * u, cy - 6.0f * u, 9.0f * u, 9.0f * u);
                Gdiplus::PointF pts[3] = { { cx - 6.0f * u, cy - 3.0f * u }, { cx - 6.0f * u, cy + 5.0f * u }, { cx + 2.0f * u, cy + 5.0f * u } };
                g.DrawLines(&pen, pts, 3);
            } else {
                g.DrawRectangle(&pen, cx - 5.0f * u, cy - 5.0f * u, 10.0f * u, 10.0f * u);
            }
            float ccx = static_cast<float>(closeR_.x) + static_cast<float>(closeR_.w) / 2.0f;
            float ccy = static_cast<float>(closeR_.y) + static_cast<float>(closeR_.h) / 2.0f;
            g.DrawLine(&pen, ccx - 5.0f * u, ccy - 5.0f * u, ccx + 5.0f * u, ccy + 5.0f * u);
            g.DrawLine(&pen, ccx + 5.0f * u, ccy - 5.0f * u, ccx - 5.0f * u, ccy + 5.0f * u);
        }

        // Toolbar.
        fillRect(g, toolbarR_, 0xf9f9fb);
        fillRect(g, Rect { 0, toolbarR_.y + toolbarR_.h - S(1), width_, std::max(1, S(1)) }, 0xd0d0da);

        unsigned int backColor = active && active->canBack ? 0x1c1b22 : 0x9a9aa6;
        unsigned int forwardColor = active && active->canForward ? 0x1c1b22 : 0x9a9aa6;
        drawChromeButton(g, backR_, 0, backColor);
        drawChromeButton(g, forwardR_, 1, forwardColor);
        if (active && active->loading)
            drawTextCentered(g, reloadR_, u8"\u00D7", 17.0, false, 0x1c1b22);
        else
            drawChromeButton(g, reloadR_, 2, 0x1c1b22);
        drawChromeButton(g, homeR_, 3, 0x1c1b22);

        // Address / search field.
        bool addressFocused = focus_ == Focus::Address && editMode_ == EditMode::Address;
        fillRoundedRect(g, addressR_, 9, 0xffffff);
        strokeRoundedRect(g, addressR_, 9, 1, addressFocused ? 0x0060df : 0xc5c5d0);
        if (editMode_ == EditMode::Address) {
            // The native EDIT control draws the text.
        } else if (active && !addressText_.empty()) {
            drawTextEllipsized(g, addressR_, addressText_, 13.0, false, false, 0x1c1b22, 12);
        } else if (active) {
            drawTextEllipsized(g, addressR_, "Search or enter address", 13.0, false, false, 0x80808c, 12);
        }

        // Shield button.
        bool web = active && !hostFromUrl(active->url).empty() && (isHttpUrl(active->url) || isHttpsUrl(active->url));
        bool shieldOff = (web && shield_.hostAllowed(hostFromUrl(active->url))) || !shield_.settings.enableContentBlocker;
        fillRoundedRect(g, shieldR_, 15, shieldOff ? 0xfbeadb : 0xe8e8ef);
        drawTextCentered(g, shieldR_, shieldOff ? "Shield off" : "Shield", 11.5, true, shieldOff ? 0xb35c00 : 0x1c1b22);

        // Menu button (three lines).
        {
            float u = static_cast<float>(S(1));
            Gdiplus::Pen pen(colorOf(0x1c1b22), std::max(1.0f, 1.6f * u));
            for (int line = -1; line <= 1; ++line) {
                float ly = static_cast<float>(menuR_.y) + static_cast<float>(menuR_.h) / 2.0f + static_cast<float>(line) * 4.5f * u;
                g.DrawLine(&pen, static_cast<float>(menuR_.x) + 9.0f * u, ly, static_cast<float>(menuR_.x + menuR_.w) - 9.0f * u, ly);
            }
        }

        // Loading progress line.
        if (active && active->loading) {
            double fraction = std::max(0.03, std::min(1.0, active->progress > 0.0 ? active->progress : 0.1));
            fillRect(g, Rect { progressR_.x, progressR_.y, static_cast<int>(progressR_.w * fraction), progressR_.h }, 0x0060df);
        }

        // Banner.
        if (!banner_.empty() && bannerR_.valid()) {
            fillRect(g, bannerR_, bannerError_ ? 0xb3261e : 0xdbe7fb);
            drawTextEllipsized(g, bannerR_, banner_, 12.5, false, false, bannerError_ ? 0xffffff : 0x15335e, 12);
        }

        fillRect(g, contentR_, 0xffffff);
    }

    void drawOverlay(Gdiplus::Graphics& g)
    {
        if (overlay_ == Overlay::Menu)
            drawMenuOverlay(g);
        else if (overlay_ == Overlay::Shield)
            drawShieldOverlay(g);
        else if (overlay_ == Overlay::Settings)
            drawSettingsOverlay(g);
        else if (overlay_ == Overlay::History)
            drawHistoryOverlay(g);
        else if (overlay_ == Overlay::Dialog)
            drawDialogOverlay(g);
    }

    void drawMenuOverlay(Gdiplus::Graphics& g)
    {
        computeMenuLayout();
        drawPanel(g, menuPanelR_);
        static const char* labels[MenuActionCount] = { "New Tab", "New Private Tab", "History", "Settings", "Quit" };
        for (int action = 0; action < MenuActionCount; ++action) {
            Rect r = menuActionRects_[action];
            fillRoundedRect(g, r, 6, 0xf1f1f6);
            drawTextLeft(g, r, labels[action], 13.0, false, 0x1c1b22, 12);
        }
        int firstSepY = menuActionRects_[MenuNewPrivateTab].y + menuActionRects_[MenuNewPrivateTab].h + S(4);
        int secondSepY = menuActionRects_[MenuSettings].y + menuActionRects_[MenuSettings].h + S(4);
        fillRect(g, Rect { menuPanelR_.x + S(10), firstSepY, menuPanelR_.w - S(20), std::max(1, S(1)) }, 0xd5d5de);
        fillRect(g, Rect { menuPanelR_.x + S(10), secondSepY, menuPanelR_.w - S(20), std::max(1, S(1)) }, 0xd5d5de);
    }

    void drawShieldOverlay(Gdiplus::Graphics& g)
    {
        computeShieldLayout();
        drawPanel(g, shieldPanelR_);
        Tab* tab = activeTab();
        std::string host = tab ? hostFromUrl(tab->url) : std::string();
        bool web = tab && !host.empty() && (isHttpUrl(tab->url) || isHttpsUrl(tab->url));
        Rect header { shieldPanelR_.x + S(12), shieldPanelR_.y + S(8), shieldPanelR_.w - S(24), S(20) };
        drawTextLeft(g, header, "GWB Shield", 14.5, true, 0x15141a, 2);
        Rect hostLine { shieldPanelR_.x + S(12), shieldPanelR_.y + S(26), shieldPanelR_.w - S(24), S(18) };
        drawTextEllipsized(g, hostLine, web ? host : std::string("No website in this tab"), 11.5, false, false, 0x6a6a78, 2);

        fillRoundedRect(g, shieldSiteR_, 6, 0xf1f1f6);
        bool allowed = web && shield_.hostAllowed(host);
        drawTextLeft(g, shieldSiteR_, "Shield on this site", 12.5, false, web ? 0x1c1b22 : 0x9a9aa6, 10);
        drawTextLeft(g, Rect { shieldSiteR_.x + shieldSiteR_.w - S(60), shieldSiteR_.y, S(50), shieldSiteR_.h },
            web ? (allowed ? "OFF" : "ON") : u8"\u2014", 12.5, true, web ? (allowed ? 0xb35c00 : 0x1c7c3a) : 0x9a9aa6, 0);

        fillRoundedRect(g, shieldGlobalR_, 6, 0xf1f1f6);
        drawTextLeft(g, shieldGlobalR_, "Shield globally", 12.5, false, 0x1c1b22, 10);
        drawTextLeft(g, Rect { shieldGlobalR_.x + shieldGlobalR_.w - S(60), shieldGlobalR_.y, S(50), shieldGlobalR_.h },
            shield_.settings.enableContentBlocker ? "ON" : "OFF", 12.5, true, shield_.settings.enableContentBlocker ? 0x1c7c3a : 0xb35c00, 0);

        Rect statsArea { shieldPanelR_.x + S(14), shieldPanelR_.y + S(118), shieldPanelR_.w - S(28),
            std::max(S(10), shieldUpdateR_.y - (shieldPanelR_.y + S(118)) - S(6)) };
        drawWrappedText(g, statsArea, shield_.statsSummary(), 11.5, 0x3c3c48);

        fillRoundedRect(g, shieldUpdateR_, 6, 0x0060df);
        drawTextCentered(g, shieldUpdateR_, shield_.updateInProgress() ? u8"Updating filter lists\u2026" : "Update filter lists", 12.5, true, 0xffffff);
        fillRoundedRect(g, shieldSettingsR_, 6, 0xf1f1f6);
        drawTextCentered(g, shieldSettingsR_, u8"Shield settings\u2026", 12.5, false, 0x1c1b22);
    }

    void drawSettingsOverlay(Gdiplus::Graphics& g)
    {
        computeSettingsLayout();
        drawPanel(g, settingsPanelR_);
        Rect header { settingsPanelR_.x + S(16), settingsPanelR_.y + S(10), settingsPanelR_.w - S(32), S(26) };
        drawTextLeft(g, header, "Settings", 16.0, true, 0x15141a, 2);

        static const char* labels[kSettingRows] = { "Search engine", "Homepage", "Custom User-Agent", "Enable JavaScript",
            "Block pop-ups", "Block cross-site tracking", "GWB Shield", "Restore session on start", "Clear history on exit" };
        const Settings& s = shield_.settings;
        bool toggles[6] = { s.enableJavaScript, s.blockPopups, s.blockCrossSiteTracking, s.enableContentBlocker, s.restoreSession,
            s.clearOnExit };
        for (int i = 0; i < kSettingRows; ++i) {
            Rect row = settingsRowR_[i];
            if (i > 0)
                fillRect(g, Rect { row.x, row.y, row.w, std::max(1, S(1)) }, 0xe6e6ee);
            drawTextLeft(g, row, labels[i], 12.5, false, 0x1c1b22, 6);
            if (i == 0) {
                std::string value = searchEngineName(s.searchEngine) + "  " + std::string(u8"\u203A");
                drawTextLeft(g, Rect { row.x + std::max(S(170), settingsPanelR_.w / 2 - S(16)), row.y, row.w, row.h }, value, 12.5, false,
                    0x0060df, 0);
            } else if (i == 1 || i == 2) {
                bool editing = (i == 1 && editMode_ == EditMode::SettingsHomepage)
                    || (i == 2 && editMode_ == EditMode::SettingsUserAgent);
                Rect field = settingsFieldR_[i - 1];
                fillRoundedRect(g, field, 6, 0xffffff);
                strokeRoundedRect(g, field, 6, 1, editing ? 0x0060df : 0xc5c5d0);
                if (!editing) {
                    std::string text;
                    bool placeholder = false;
                    if (i == 1) {
                        text = s.homepage.empty() ? std::string("about:start") : s.homepage;
                        placeholder = s.homepage.empty();
                    } else {
                        text = s.userAgent.empty() ? std::string("(default)") : s.userAgent;
                        placeholder = s.userAgent.empty();
                    }
                    drawTextEllipsized(g, field, text, 12.5, false, false, placeholder ? 0x80808c : 0x1c1b22, 7);
                }
            } else {
                bool on = toggles[i - 3];
                Rect pill { row.x + row.w - S(56), row.y + (row.h - S(22)) / 2, S(48), S(22) };
                fillRoundedRect(g, pill, 11, on ? 0x0060df : 0xb9b9c6);
                drawTextCentered(g, pill, on ? "ON" : "OFF", 10.5, true, on ? 0xffffff : 0x2b2b36);
            }
        }
        fillRoundedRect(g, settingsClearR_, 6, 0xf1f1f6);
        drawTextCentered(g, settingsClearR_, "Clear history now", 12.5, false, 0x1c1b22);
        fillRoundedRect(g, settingsDoneR_, 6, 0x0060df);
        drawTextCentered(g, settingsDoneR_, "Done", 12.5, true, 0xffffff);
    }

    void drawHistoryOverlay(Gdiplus::Graphics& g)
    {
        computeHistoryLayout();
        drawPanel(g, historyPanelR_);
        Rect header { historyPanelR_.x + S(16), historyPanelR_.y + S(10), historyPanelR_.w - S(32), S(26) };
        drawTextLeft(g, header, "History", 16.0, true, 0x15141a, 2);
        if (historyEntries_.empty()) {
            drawTextLeft(g, Rect { historyListR_.x + S(6), historyListR_.y + S(8), historyListR_.w, S(24) }, "No history yet.", 13.0, false,
                0x6a6a78, 0);
        } else {
            g.SetClip(Gdiplus::Rect(historyListR_.x, historyListR_.y, historyListR_.w, historyListR_.h));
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
                drawTextEllipsized(g, Rect { rowRect.x, rowRect.y + S(1), rowRect.w - S(10), S(17) }, title, 12.5, false, false, 0x1c1b22, 6);
                drawTextEllipsized(g, Rect { rowRect.x, rowRect.y + S(14), rowRect.w - S(10), S(15) }, entry.url, 10.5, false, false, 0x6a6a78, 6);
                fillRect(g, Rect { rowRect.x, rowRect.y + rowRect.h - std::max(1, S(1)), rowRect.w, std::max(1, S(1)) }, 0xe6e6ee);
            }
            if (maxScroll > 0) {
                int thumb = std::max(S(20), historyListR_.h * visibleRows / static_cast<int>(historyEntries_.size()));
                int track = historyListR_.h - thumb;
                int y = historyListR_.y + (maxScroll > 0 ? track * historyScroll_ / maxScroll : 0);
                fillRoundedRect(g, Rect { historyListR_.x + historyListR_.w - S(5), y, S(4), thumb }, 2, 0xc5c5d0);
            }
            g.ResetClip();
        }
        fillRoundedRect(g, historyClearR_, 6, 0xf1f1f6);
        drawTextCentered(g, historyClearR_, "Clear history", 12.5, false, 0x1c1b22);
        fillRoundedRect(g, historyCloseR_, 6, 0x0060df);
        drawTextCentered(g, historyCloseR_, "Close", 12.5, true, 0xffffff);
    }

    void drawDialogOverlay(Gdiplus::Graphics& g)
    {
        computeDialogLayout();
        int scrimTop = tabBarR_.y + tabBarR_.h;
        fillRect(g, Rect { 0, scrimTop, width_, height_ - scrimTop }, 0x000000, 0.38f);
        drawPanel(g, dialogPanelR_);
        Rect titleRect { dialogPanelR_.x + S(20), dialogPanelR_.y + S(12), dialogPanelR_.w - S(40), S(22) };
        drawTextLeft(g, titleRect, dialog_.title, 14.5, true, 0x15141a, 0);
        int messageTop = dialogPanelR_.y + S(42);
        int messageBottom = dialog_.field ? dialogFieldR_.y - S(6) : dialogOkR_.y - S(8);
        Rect messageRect { dialogPanelR_.x + S(20), messageTop, dialogPanelR_.w - S(40), std::max(S(20), messageBottom - messageTop) };
        drawWrappedText(g, messageRect, dialog_.message, 12.5, 0x1c1b22);

        if (dialog_.field) {
            fillRoundedRect(g, dialogFieldR_, 6, 0xffffff);
            strokeRoundedRect(g, dialogFieldR_, 6, 1, editMode_ == EditMode::DialogPrompt ? 0x0060df : 0xc5c5d0);
        }
        if (dialogCancelR_.valid()) {
            fillRoundedRect(g, dialogCancelR_, 6, 0xf1f1f6);
            drawTextCentered(g, dialogCancelR_, "Cancel", 12.5, false, 0x1c1b22);
        }
        fillRoundedRect(g, dialogOkR_, 6, 0x0060df);
        drawTextCentered(g, dialogOkR_, "OK", 12.5, true, 0xffffff);
    }

    // ---- state -----------------------------------------------------------------------------------

    gwb::WindowsPaths paths_;
    gwb::WindowsShield shield_;
    HistoryStore history_;
    std::shared_ptr<bool> alive_;

    HWND hwnd_ = nullptr;
    HWND edit_ = nullptr;
    HFONT editFont_ = nullptr;
    bool closing_ = false;
    bool pendingShutdown_ = false;
    int width_ = 1280;
    int height_ = 800;
    int crashTabId_ = 0;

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
    int settingsRowHeight_ = 34;
    Rect historyPanelR_;
    Rect historyListR_;
    Rect historyClearR_;
    Rect historyCloseR_;
    int historyRowHeight_ = 30;
    int historyScroll_ = 0;
    std::vector<HistoryEntry> historyEntries_;
    Rect dialogPanelR_;
    Rect dialogFieldR_;
    Rect dialogOkR_;
    Rect dialogCancelR_;

    std::vector<std::unique_ptr<Tab>> tabs_;
    int activeIndex_ = -1;
    int nextTabId_ = 1;

    std::string banner_;
    bool bannerError_ = false;
    std::string addressText_;
    Overlay overlay_ = Overlay::NoOverlay;
    DialogState dialog_;
    Focus focus_ = Focus::Web;
    SettingField settingsField_ = SettingField::NoField;
    EditMode editMode_ = EditMode::None;
};

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    SetProcessDPIAware();
    {
        HDC screen = GetDC(nullptr);
        if (screen) {
            int dpi = GetDeviceCaps(screen, LOGPIXELSX);
            if (dpi > 0)
                g_scale = static_cast<double>(dpi) / 96.0;
            ReleaseDC(nullptr, screen);
        }
        g_scale = std::max(1.0, std::min(3.0, g_scale));
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    Gdiplus::GdiplusStartupInput gdiplusInput;
    ULONG_PTR gdiplusToken = 0;
    if (Gdiplus::GdiplusStartup(&gdiplusToken, &gdiplusInput, nullptr) != Gdiplus::Ok) {
        MessageBoxW(nullptr, L"Could not start GDI+.", L"GWB", MB_ICONERROR);
        CoUninitialize();
        return 1;
    }

    std::string initialUrl;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv && i < argc; ++i) {
        std::string arg = narrow(argv[i], std::wcslen(argv[i]));
        if (!arg.empty() && arg[0] != '-') {
            initialUrl = arg;
            break;
        }
    }
    if (argv)
        LocalFree(argv);

    int exitCode = 0;
    {
        try {
            BrowserWindow window;
            if (!window.create(initialUrl)) {
                MessageBoxW(nullptr, L"Could not create the browser window.", L"GWB", MB_ICONERROR);
                exitCode = 1;
            } else {
                window.show();
                MSG msg;
                while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
                exitCode = static_cast<int>(msg.wParam);
            }
        } catch (const std::exception& exception) {
            std::fprintf(stderr, "gwb: %s\n", exception.what());
            MessageBoxW(nullptr, widen(std::string("gwb: ") + exception.what()).c_str(), L"GWB", MB_ICONERROR);
            exitCode = 1;
        }
    }
    Gdiplus::GdiplusShutdown(gdiplusToken);
    CoUninitialize();
    return exitCode;
}
