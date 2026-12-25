// Windows frontend: a native Win32 (GDI+) window with a Safari 2-style brushed-metal toolbar and
// a tab strip below it (the tab strip appears when two or more tabs are open).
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

// Safari-like palette: old-Safari Aqua metal with Safari blue accents.
constexpr unsigned int kAccent = 0x2f7be8;
constexpr unsigned int kAccentTop = 0x6fb0ff;
constexpr unsigned int kAccentBottom = 0x1d56b5;
constexpr unsigned int kFocusRing = 0x6ba8f8;
constexpr unsigned int kInk = 0x1c1c1e;
constexpr unsigned int kMuted = 0x5c5d5f;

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

// Glossy Aqua-style fill (vertical gradient) with an optional border.
void fillGlossRect(Gdiplus::Graphics& g, const Rect& r, int radius, unsigned int topColor, unsigned int bottomColor,
    unsigned int borderColor = 0, float borderAlpha = 1.0f)
{
    if (!r.valid())
        return;
    Gdiplus::GraphicsPath path;
    addRoundRect(path, r, static_cast<float>(S(radius)));
    Gdiplus::LinearGradientBrush brush(Gdiplus::Point(r.x, r.y), Gdiplus::Point(r.x, r.y + r.h), colorOf(topColor),
        colorOf(bottomColor));
    g.FillPath(&brush, &path);
    if (borderColor != 0) {
        Gdiplus::Pen pen(colorOf(borderColor, borderAlpha), static_cast<float>(std::max(1, S(1))));
        g.DrawPath(&pen, &path);
    }
}

// Rounded top corners only (old-Safari tabs sit on the tab strip bottom edge).
void addTopRoundRect(Gdiplus::GraphicsPath& path, const Rect& r, float radius)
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
    path.AddLine(x + w, y + h, x, y + h);
    path.CloseFigure();
}

// One cached brushed-aluminium tile. It is generated once and stretched over the chrome, so
// painting the window stays cheap even on low-end machines.
Gdiplus::Bitmap* brushedMetalBitmap()
{
    static Gdiplus::Bitmap* bitmap = nullptr;
    if (bitmap)
        return bitmap;
    int w = std::max(64, S(512));
    int h = std::max(48, S(96));
    bitmap = new Gdiplus::Bitmap(w, h, PixelFormat32bppPARGB);
    if (!bitmap || bitmap->GetLastStatus() != Gdiplus::Ok) {
        delete bitmap;
        bitmap = nullptr;
        return nullptr;
    }
    Gdiplus::Graphics g(bitmap);
    g.SetSmoothingMode(Gdiplus::SmoothingModeNone);
    Gdiplus::LinearGradientBrush base(Gdiplus::Point(0, 0), Gdiplus::Point(0, h), colorOf(0xdfe0df), colorOf(0xc5c6c5));
    g.FillRectangle(&base, 0, 0, w, h);
    // Gentle old-Safari roll: brighter upper half, darker lower edge.
    fillRect(g, Rect { 0, 0, w, std::max(1, h * 3 / 10) }, 0xffffff, 0.08f);
    fillRect(g, Rect { 0, h * 85 / 100, w, std::max(1, h - h * 85 / 100) }, 0x000000, 0.06f);

    unsigned int state = 0x85ebca6bu;
    auto next = [&state]() {
        state = state * 1664525u + 1013904223u;
        return state;
    };
    // Fine horizontal grain, then short light and dark streaks.
    for (int y = 0; y < h; ++y) {
        int delta = static_cast<int>(next() % 5u) - 2;
        Gdiplus::Color line = delta >= 0 ? colorOf(0xffffff, static_cast<float>(8 + delta * 2) / 255.0f)
                                         : colorOf(0x000000, static_cast<float>((-delta) * 4) / 255.0f);
        Gdiplus::Pen pen(line, 1.0f);
        g.DrawLine(&pen, 0, y, w, y);
    }
    int streaks = std::max(400, w * 5);
    for (int i = 0; i < streaks; ++i) {
        int y = static_cast<int>(next() % static_cast<unsigned int>(h));
        int x = static_cast<int>(next() % static_cast<unsigned int>(w));
        int length = std::max(8, static_cast<int>(next() % static_cast<unsigned int>(std::max(16, w / 2))));
        bool light = (next() & 1u) != 0;
        Gdiplus::Pen pen(light ? colorOf(0xffffff, 4.0f / 255.0f) : colorOf(0x000000, 5.0f / 255.0f), 1.0f);
        g.DrawLine(&pen, x, y, x + length, y);
        if (x + length > w)
            g.DrawLine(&pen, 0, y, x + length - w, y);
    }
    return bitmap;
}

void drawBrushedMetal(Gdiplus::Graphics& g, const Rect& r)
{
    if (!r.valid())
        return;
    Gdiplus::Bitmap* bitmap = brushedMetalBitmap();
    if (!bitmap) {
        fillRect(g, r, 0xd6d7d6);
        return;
    }
    g.DrawImage(bitmap, Gdiplus::Rect(r.x, r.y, r.w, r.h), 0, 0, bitmap->GetWidth(), bitmap->GetHeight(), Gdiplus::UnitPixel);
}

// Smart search field icons: padlock for HTTPS, warning triangle for HTTP.
void drawSecurityIcon(Gdiplus::Graphics& g, const Rect& area, int state)
{
    if (state == 0 || !area.valid())
        return;
    float u = static_cast<float>(S(1));
    float cx = static_cast<float>(area.x) + static_cast<float>(area.w) / 2.0f;
    float cy = static_cast<float>(area.y) + static_cast<float>(area.h) / 2.0f;
    if (state == 1) {
        Gdiplus::Pen pen(colorOf(0x4a4a4f), std::max(1.0f, 1.6f * u));
        g.DrawArc(&pen, cx - 3.2f * u, cy - 6.2f * u, 6.4f * u, 7.4f * u, 180.0f, 180.0f);
        Gdiplus::SolidBrush brush(colorOf(0x4a4a4f));
        Gdiplus::GraphicsPath body;
        addRoundRect(body, Rect { static_cast<int>(cx - 4.6f * u), static_cast<int>(cy - 0.4f * u),
            static_cast<int>(9.2f * u), static_cast<int>(6.4f * u) }, 1.6f * u);
        g.FillPath(&brush, &body);
    } else {
        Gdiplus::PointF pts[3] = { { cx, cy - 6.0f * u }, { cx + 6.2f * u, cy + 5.2f * u }, { cx - 6.2f * u, cy + 5.2f * u } };
        Gdiplus::SolidBrush brush(colorOf(0xc27c00));
        g.FillPolygon(&brush, pts, 3);
        Gdiplus::Pen pen(colorOf(0xffffff), std::max(1.0f, 1.4f * u));
        g.DrawLine(&pen, cx, cy - 2.2f * u, cx, cy + 1.4f * u);
        g.DrawLine(&pen, cx, cy + 3.0f * u, cx, cy + 3.5f * u);
    }
}

void drawShieldIcon(Gdiplus::Graphics& g, const Rect& area, bool off)
{
    if (!area.valid())
        return;
    float u = static_cast<float>(S(1));
    float cx = static_cast<float>(area.x) + static_cast<float>(area.w) / 2.0f;
    float cy = static_cast<float>(area.y) + static_cast<float>(area.h) / 2.0f;
    Gdiplus::PointF pts[6] = {
        { cx, cy - 6.2f * u },
        { cx + 5.2f * u, cy - 4.2f * u },
        { cx + 4.8f * u, cy + 1.2f * u },
        { cx, cy + 6.2f * u },
        { cx - 4.8f * u, cy + 1.2f * u },
        { cx - 5.2f * u, cy - 4.2f * u },
    };
    Gdiplus::SolidBrush brush(colorOf(off ? 0xc27c00 : 0x4a4a4f));
    g.FillPolygon(&brush, pts, 6);
}

void drawTabGlobe(Gdiplus::Graphics& g, const Rect& area, unsigned int rgb)
{
    if (!area.valid())
        return;
    float u = static_cast<float>(S(1));
    float cx = static_cast<float>(area.x) + static_cast<float>(area.w) / 2.0f;
    float cy = static_cast<float>(area.y) + static_cast<float>(area.h) / 2.0f;
    Gdiplus::Pen pen(colorOf(rgb), std::max(1.0f, 1.3f * u));
    g.DrawEllipse(&pen, cx - 5.0f * u, cy - 5.0f * u, 10.0f * u, 10.0f * u);
    g.DrawEllipse(&pen, cx - 2.4f * u, cy - 5.0f * u, 4.8f * u, 10.0f * u);
    g.DrawLine(&pen, cx - 5.0f * u, cy, cx + 5.0f * u, cy);
}

// Safari 2 separate Google search field icon.
void drawSearchIcon(Gdiplus::Graphics& g, const Rect& area, unsigned int rgb)
{
    if (!area.valid())
        return;
    float u = static_cast<float>(S(1));
    float cx = static_cast<float>(area.x) + static_cast<float>(area.w) / 2.0f;
    float cy = static_cast<float>(area.y) + static_cast<float>(area.h) / 2.0f;
    Gdiplus::Pen pen(colorOf(rgb), std::max(1.0f, 1.6f * u));
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    g.DrawEllipse(&pen, cx - 5.0f * u, cy - 5.4f * u, 8.0f * u, 8.0f * u);
    g.DrawLine(&pen, cx + 1.8f * u, cy + 2.0f * u, cx + 5.6f * u, cy + 5.8f * u);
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

// Cached GDI+ fonts: the chrome creates text many times per paint, so do not build a new Font
// object for every string.
Gdiplus::Font* uiFont(double logicalSize, bool bold, bool italic)
{
    static Gdiplus::Font* cache[256] = {};
    int px = fontPx(logicalSize);
    int style = (bold ? 1 : 0) | (italic ? 2 : 0);
    int index = px * 4 + style;
    if (index >= 0 && index < 256) {
        if (!cache[index])
            cache[index] = new Gdiplus::Font(uiFontFamily(), static_cast<Gdiplus::REAL>(px), fontStyleOf(bold, italic), Gdiplus::UnitPixel);
        return cache[index];
    }
    return new Gdiplus::Font(uiFontFamily(), static_cast<Gdiplus::REAL>(px), fontStyleOf(bold, italic), Gdiplus::UnitPixel);
}

void drawTextEllipsized(Gdiplus::Graphics& g, const Rect& area, const std::string& text, double size, bool bold, bool italic,
    unsigned int rgb, int paddingLogical, float alpha = 1.0f)
{
    if (!area.valid() || text.empty())
        return;
    int pad = S(paddingLogical);
    Gdiplus::RectF layout(static_cast<Gdiplus::REAL>(area.x + pad), static_cast<Gdiplus::REAL>(area.y),
        static_cast<Gdiplus::REAL>(std::max(1, area.w - 2 * pad)), static_cast<Gdiplus::REAL>(area.h));
    Gdiplus::Font* font = uiFont(size, bold, italic);
    Gdiplus::StringFormat format;
    format.SetAlignment(Gdiplus::StringAlignmentNear);
    format.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    format.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    format.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    Gdiplus::SolidBrush brush(colorOf(rgb, alpha));
    std::wstring wide = widen(text);
    g.DrawString(wide.c_str(), -1, font, layout, &format, &brush);
}

void drawTextCentered(Gdiplus::Graphics& g, const Rect& area, const std::string& text, double size, bool bold, unsigned int rgb,
    float alpha = 1.0f)
{
    if (!area.valid() || text.empty())
        return;
    Gdiplus::RectF layout(static_cast<Gdiplus::REAL>(area.x + S(2)), static_cast<Gdiplus::REAL>(area.y),
        static_cast<Gdiplus::REAL>(std::max(1, area.w - S(4))), static_cast<Gdiplus::REAL>(area.h));
    Gdiplus::Font* font = uiFont(size, bold, false);
    Gdiplus::StringFormat format;
    format.SetAlignment(Gdiplus::StringAlignmentCenter);
    format.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    format.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    format.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    Gdiplus::SolidBrush brush(colorOf(rgb, alpha));
    std::wstring wide = widen(text);
    g.DrawString(wide.c_str(), -1, font, layout, &format, &brush);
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
    Gdiplus::Font* font = uiFont(size, false, false);
    Gdiplus::StringFormat format;
    format.SetAlignment(Gdiplus::StringAlignmentNear);
    format.SetLineAlignment(Gdiplus::StringAlignmentNear);
    format.SetTrimming(Gdiplus::StringTrimmingEllipsisWord);
    Gdiplus::SolidBrush brush(colorOf(rgb, alpha));
    std::wstring wide = widen(text);
    g.DrawString(wide.c_str(), -1, font, layout, &format, &brush);
}

void drawPanel(Gdiplus::Graphics& g, const Rect& r)
{
    fillRoundedRect(g, r, 10, 0xffffff);
    strokeRoundedRect(g, r, 10, 1, 0xb0b1b3);
}

void drawAquaButton(Gdiplus::Graphics& g, const Rect& r, const std::string& label, bool primary, bool enabled = true)
{
    if (primary)
        fillGlossRect(g, r, 6, enabled ? kAccentTop : 0xb9c7dd, enabled ? kAccentBottom : 0xa6b4c8, 0x123f88);
    else
        fillGlossRect(g, r, 6, enabled ? 0xffffff : 0xf2f2f2, enabled ? 0xd0d2d2 : 0xe4e4e4, 0x8a8b8c);
    drawTextCentered(g, r, label, 12.5, primary, primary ? 0xffffff : (enabled ? kInk : 0x9a9a9e));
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
    bool suspended = false;      // engine freed to save RAM; reloads when selected
    bool downloading = false;    // never suspend a tab with an active download
    ULONGLONG lastActiveMs = 0;  // GetTickCount64() when the tab stopped being active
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
constexpr UINT_PTR kTimerSleep = 3;
constexpr UINT kSleepSweepMs = 15000;
constexpr ULONGLONG kSleepIdleLowEndMs = 2ULL * 60ULL * 1000ULL;
constexpr ULONGLONG kSleepIdleNormalMs = 15ULL * 60ULL * 1000ULL;
constexpr ULONGLONG kSleepPressureIdleMs = 10ULL * 1000ULL;

class BrowserWindow {
public:
    enum class Overlay { NoOverlay, Menu, Shield, Settings, History, Dialog };
    enum class Focus { Web, Address, Search, SettingsField, DialogField };
    enum class SettingField { NoField, Homepage, UserAgent };
    enum class EditMode { None, Address, Search, SettingsHomepage, SettingsUserAgent, DialogPrompt };
    enum class ToggleSetting { JavaScript, Popups, Tracking, Shield, RestoreSession, ClearOnExit, UnloadTabs };

    static constexpr int kSettingRows = 10;
    enum MenuAction { MenuNewTab = 0, MenuNewPrivateTab, MenuHistory, MenuSettings, MenuQuit, MenuActionCount };

    BrowserWindow()
        : paths_(gwb::resolveWindowsPaths())
        , shield_(paths_)
        , history_(util::pathJoin(paths_.dataDir, "history.json"), false)
        , alive_(std::make_shared<bool>(true))
    {
        lowEnd_ = util::lowEndDevice();
    }

    ~BrowserWindow()
    {
        if (alive_)
            *alive_ = false;
        tabs_.clear();
        if (lowMemory_) {
            CloseHandle(lowMemory_);
            lowMemory_ = nullptr;
        }
    }

    bool create(const std::string& initialUrl)
    {
        shield_.loadRules();
        history_.load();
        editFont_ = CreateFontW(-S(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
            CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        if (!createWindow())
            return false;
        lowMemory_ = CreateMemoryResourceNotification(LowMemoryResourceNotification);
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
        if (hwnd_)
            SetTimer(hwnd_, kTimerSleep, kSleepSweepMs, nullptr);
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
        case WM_GETMINMAXINFO: {
            auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
            info->ptMinTrackSize.x = S(480);
            info->ptMinTrackSize.y = S(360);
            return 0;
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
            } else if (wParam == kTimerSleep) {
                suspendIdleTabs();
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
            releaseBackBuffer();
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
        const int toolbarHeight = S(44);
        toolbarR_ = { 0, 0, width_, toolbarHeight };
        bool showTabs = tabs_.size() > 1;
        tabBarR_ = { 0, toolbarHeight, width_, showTabs ? S(29) : 0 };
        int chromeBottom = toolbarHeight + tabBarR_.h;
        int bannerHeight = banner_.empty() ? 0 : S(26);
        bannerR_ = { 0, chromeBottom, width_, bannerHeight };
        int contentY = chromeBottom + bannerHeight;
        contentR_ = { 0, contentY, width_, std::max(0, height_ - contentY) };

        // Safari 2 toolbar: conjoined back/forward capsule, Stop/Reload and "+" glossy squares,
        // a rectangular address field with a blue load fill, a separate pill-shaped search field,
        // then the Shield and menu buttons.
        int buttonY = (toolbarHeight - S(28)) / 2;
        backR_ = { S(10), buttonY, S(34), S(28) };
        forwardR_ = { backR_.x + backR_.w, buttonY, S(34), S(28) };
        reloadR_ = { forwardR_.x + forwardR_.w + S(8), buttonY, S(30), S(28) };
        newTabR_ = { reloadR_.x + reloadR_.w + S(6), buttonY, S(28), S(28) };
        menuR_ = { width_ - S(10) - S(30), buttonY, S(30), S(28) };
        shieldR_ = { menuR_.x - S(6) - S(28), buttonY, S(28), S(28) };
        int fieldsLeft = newTabR_.x + newTabR_.w + S(8);
        int fieldsRight = shieldR_.x - S(8);
        int fieldsAvailable = std::max(S(230), fieldsRight - fieldsLeft);
        int searchWidth = std::min(S(200), std::max(S(104), fieldsAvailable / 3));
        searchR_ = { fieldsRight - searchWidth, buttonY, searchWidth, S(28) };
        int addressWidth = std::max(S(120), searchR_.x - S(8) - fieldsLeft);
        addressR_ = { fieldsLeft, buttonY, addressWidth, S(28) };
        // Safari 2 fills the address field with blue while a page loads, so progress repaints only
        // the address field.
        progressR_ = addressR_;

        // Old-Safari tab strip: below the toolbar, shown when two or more tabs are open. Classic
        // Mac Safari 2 tabs have the close box on the left.
        tabRects_.clear();
        if (showTabs) {
            int count = static_cast<int>(tabs_.size());
            int tabsX = S(8);
            int available = std::max(S(40), width_ - S(16));
            int tabWidth = std::min(S(200), std::max(S(48), available / count));
            if (tabWidth * count > available)
                tabWidth = std::max(1, available / count);
            int x = tabsX;
            for (const auto& tab : tabs_) {
                Rect rect { x, tabBarR_.y, tabWidth, tabBarR_.h };
                Rect close { x + S(4), tabBarR_.y + (tabBarR_.h - S(18)) / 2, S(18), S(18) };
                tabRects_.push_back(TabRect { rect, close, tab->id });
                x += tabWidth;
            }
        }

        if (overlay_ != Overlay::NoOverlay)
            layoutOverlay();
        syncEditRect();
        syncActiveBounds();
    }

    // The content area rarely changes (only on resize or banner show/hide). Do not send a new
    // setBounds call to WebKit on every title, URL or progress update.
    void syncActiveBounds()
    {
        Tab* tab = activeTab();
        if (!tab || !tab->engine || !contentR_.valid())
            return;
        if (lastBoundsTabId_ == tab->id && lastBoundsRect_.x == contentR_.x && lastBoundsRect_.y == contentR_.y
            && lastBoundsRect_.w == contentR_.w && lastBoundsRect_.h == contentR_.h)
            return;
        tab->engine->setBounds(contentR_.x, contentR_.y, contentR_.w, contentR_.h);
        lastBoundsTabId_ = tab->id;
        lastBoundsRect_ = contentR_;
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
        int left = addressR_.x + S(24);
        int right = addressR_.x + addressR_.w - S(24);
        return Rect { left, addressR_.y + S(5), std::max(S(10), right - left), std::max(S(10), addressR_.h - S(10)) };
    }

    Rect searchEditRect() const
    {
        int left = searchR_.x + S(24);
        int right = searchR_.x + searchR_.w - S(8);
        return Rect { left, searchR_.y + S(5), std::max(S(10), right - left), std::max(S(10), searchR_.h - S(10)) };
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
        case EditMode::Search: r = searchEditRect(); break;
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
        if (editMode_ == EditMode::Search) {
            if (vk == VK_RETURN) {
                commitSearchEdit();
                return 0;
            }
            if (vk == VK_ESCAPE) {
                cancelSearchEdit();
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
        tab->lastActiveMs = GetTickCount64();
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
                invalidateRect(progressR_);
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
        cb.onDownloadRequested = [this, tabId](const std::string&, const std::string& suggestedFilename, const std::string&) -> std::string {
            if (closing_)
                return std::string();
            if (Tab* tab = findTab(tabId))
                tab->downloading = true;
            std::string dir = shield_.settings.downloadDirectory.empty() ? paths_.downloadsDir : shield_.settings.downloadDirectory;
            util::ensureDir(dir);
            std::string fileName = sanitizeFileName(suggestedFilename);
            std::string target = uniqueDownloadPath(dir, fileName);
            showBanner("Downloading " + fileName + u8"\u2026", false, 0);
            return target;
        };
        cb.onDownloadProgress = [this, tabId](const std::string&, const std::string& path, long long, long long, bool finished, bool ok,
                                    const std::string& error) {
            if (closing_ || !finished)
                return;
            if (Tab* tab = findTab(tabId))
                tab->downloading = false;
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

    void suspendTab(Tab& tab)
    {
        if (!tab.engine || isActive(&tab) || tab.loading || tab.downloading || tab.id == crashTabId_)
            return;
        // Remember the current page. Selecting the tab later rebuilds the engine and reloads it.
        if (!tab.url.empty() && tab.url != "about:blank")
            tab.pendingUrl = tab.url;
        tab.engine.reset();
        tab.suspended = true;
        tab.loading = false;
        tab.progress = 0.0;
        tab.canBack = false;
        tab.canForward = false;
    }

    // Windows signals low physical memory through a memory resource notification; the commit
    // limit check catches a nearly full paging file as well.
    bool memoryPressure() const
    {
        if (lowMemory_) {
            BOOL low = FALSE;
            if (QueryMemoryResourceNotification(lowMemory_, &low) && low)
                return true;
        }
        MEMORYSTATUSEX status = {};
        status.dwLength = sizeof(status);
        if (GlobalMemoryStatusEx(&status)) {
            unsigned long long available = std::min(status.ullAvailPhys, status.ullAvailPageFile);
            if (available < 256ULL * 1024ULL * 1024ULL)
                return true;
        }
        return false;
    }

    void suspendIdleTabs()
    {
        if (closing_ || !hwnd_ || dialog_.active || !shield_.settings.sleepBackgroundTabs)
            return;
        ULONGLONG now = GetTickCount64();
        bool pressure = memoryPressure();
        ULONGLONG idleLimit = pressure ? kSleepPressureIdleMs : (lowEnd_ ? kSleepIdleLowEndMs : kSleepIdleNormalMs);
        bool changed = false;
        for (auto& tab : tabs_) {
            if (!tab->engine || isActive(tab.get()))
                continue;
            if (now - tab->lastActiveMs < idleLimit)
                continue;
            suspendTab(*tab);
            if (tab->suspended)
                changed = true;
        }
        if (changed)
            invalidate();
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
        tab.suspended = false;
        tab.downloading = false;
        tab.lastActiveMs = GetTickCount64();
        tab.engine->setCallbacks(makeCallbacks(tab.id));
        tab.engine->attachTo(NativeHandle(hwnd_));
        tab.engine->setBounds(contentR_.x, contentR_.y, contentR_.w, contentR_.h);
        lastBoundsTabId_ = tab.id;
        lastBoundsRect_ = contentR_;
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
            data.topSites = history_.topSites(lowEnd_ ? 6 : 12);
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
        ULONGLONG now = GetTickCount64();
        int previousIndex = activeIndex_;
        if (Tab* previous = activeTab())
            previous->lastActiveMs = now;
        activeIndex_ = index;
        Tab* tab = tabs_[static_cast<std::size_t>(index)].get();
        tab->lastActiveMs = now;
        overlay_ = Overlay::NoOverlay;
        focus_ = Focus::Web;
        if (previousIndex >= 0 && previousIndex != index && previousIndex < static_cast<int>(tabs_.size())) {
            Tab& previous = *tabs_[static_cast<std::size_t>(previousIndex)];
            if (previous.engine)
                previous.engine->setVisible(false);
        }
        if (!tab->engine)
            activateEngine(*tab);
        layout();
        if (tab->engine) {
            tab->engine->setBounds(contentR_.x, contentR_.y, contentR_.w, contentR_.h);
            tab->engine->setVisible(true);
            lastBoundsTabId_ = tab->id;
            lastBoundsRect_ = contentR_;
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
        case ToggleSetting::UnloadTabs:
            settings.sleepBackgroundTabs = !settings.sleepBackgroundTabs;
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
            if (contentR_.valid()) {
                tab->engine->setBounds(contentR_.x, contentR_.y, contentR_.w, contentR_.h);
                lastBoundsTabId_ = tab->id;
                lastBoundsRect_ = contentR_;
            }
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

    // Safari 2 has a separate Google search field next to the address field. It always searches
    // with the configured search engine, even if the text looks like a URL.
    void focusSearchBar()
    {
        if (overlay_ == Overlay::Dialog || closing_)
            return;
        if (editMode_ == EditMode::SettingsHomepage || editMode_ == EditMode::SettingsUserAgent)
            commitSettingsField();
        overlay_ = Overlay::NoOverlay;
        settingsField_ = SettingField::NoField;
        focus_ = Focus::Search;
        Tab* tab = activeTab();
        if (tab && tab->engine) {
            setEngineShown(true);
            tab->engine->releaseFocus();
        }
        searchText_.clear();
        layout();
        showEdit(EditMode::Search, searchText_, searchEditRect(), true);
        invalidate();
    }

    void commitSearchEdit()
    {
        if (editMode_ != EditMode::Search)
            return;
        std::string text = util::trim(readEditText());
        hideEdit();
        focus_ = Focus::Web;
        if (text.empty()) {
            focusWeb();
            return;
        }
        searchText_ = text;
        Tab* tab = activeTab();
        if (tab)
            navigateTab(*tab, searchUrl(shield_.settings.searchEngine, text));
        focusWeb();
    }

    void cancelSearchEdit()
    {
        if (editMode_ != EditMode::Search)
            return;
        hideEdit();
        searchText_.clear();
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
        if (focus_ != Focus::Address && focus_ != Focus::Search && editMode_ != EditMode::Address && editMode_ != EditMode::Search)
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

    void invalidateRect(const Rect& r)
    {
        if (!hwnd_ || !r.valid())
            return;
        RECT rc = { r.x, r.y, r.x + r.w, r.y + r.h };
        InvalidateRect(hwnd_, &rc, FALSE);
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
            KillTimer(hwnd_, kTimerSleep);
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
        if (focus_ == Focus::Address || focus_ == Focus::Search)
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

    void handleClick(int x, int y)
    {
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
            static const ToggleSetting rowToggles[7] = { ToggleSetting::JavaScript, ToggleSetting::Popups, ToggleSetting::Tracking,
                ToggleSetting::Shield, ToggleSetting::RestoreSession, ToggleSetting::ClearOnExit, ToggleSetting::UnloadTabs };
            for (int i = 0; i < 7; ++i) {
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

        if (tabBarR_.valid() && tabBarR_.contains(x, y)) {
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
            return;
        }

        if (toolbarR_.contains(x, y)) {
            if (backR_.contains(x, y))
                goBack();
            else if (forwardR_.contains(x, y))
                goForward();
            else if (reloadR_.contains(x, y)) {
                if (editMode_ == EditMode::Address || editMode_ == EditMode::Search) {
                    hideEdit();
                    focus_ = Focus::Web;
                }
                reloadActive();
            } else if (newTabR_.contains(x, y))
                newTabAction(false);
            else if (shieldR_.contains(x, y))
                toggleOverlay(Overlay::Shield);
            else if (addressR_.contains(x, y))
                focusAddressBar();
            else if (searchR_.contains(x, y))
                focusSearchBar();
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

    void ensureBackBuffer(HDC reference)
    {
        if (backDc_ && backBitmap_ && backW_ == width_ && backH_ == height_)
            return;
        releaseBackBuffer();
        backDc_ = CreateCompatibleDC(reference);
        if (!backDc_)
            return;
        backBitmap_ = CreateCompatibleBitmap(reference, std::max(1, width_), std::max(1, height_));
        if (!backBitmap_) {
            DeleteDC(backDc_);
            backDc_ = nullptr;
            return;
        }
        backOld_ = SelectObject(backDc_, backBitmap_);
        backW_ = width_;
        backH_ = height_;
    }

    void releaseBackBuffer()
    {
        if (backDc_ && backOld_)
            SelectObject(backDc_, backOld_);
        if (backBitmap_)
            DeleteObject(backBitmap_);
        if (backDc_)
            DeleteDC(backDc_);
        backDc_ = nullptr;
        backBitmap_ = nullptr;
        backOld_ = nullptr;
        backW_ = 0;
        backH_ = 0;
    }

    void paint()
    {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd_, &ps);
        if (hdc && width_ > 0 && height_ > 0) {
            int left = std::max(0, static_cast<int>(ps.rcPaint.left));
            int top = std::max(0, static_cast<int>(ps.rcPaint.top));
            int right = std::min(width_, static_cast<int>(ps.rcPaint.right));
            int bottom = std::min(height_, static_cast<int>(ps.rcPaint.bottom));
            ensureBackBuffer(hdc);
            if (backDc_ && backBitmap_ && right > left && bottom > top) {
                {
                    Gdiplus::Graphics g(backDc_);
                    // Low-end machines skip shape anti-aliasing; the back buffer is reused.
                    g.SetSmoothingMode(lowEnd_ ? Gdiplus::SmoothingModeNone : Gdiplus::SmoothingModeAntiAlias);
                    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
                    // Draw only the invalidated region: progress updates repaint a 3 px strip.
                    Gdiplus::GraphicsState state = g.Save();
                    g.SetClip(Gdiplus::Rect(left, top, right - left, bottom - top));
                    drawChromeBase(g);
                    if (overlay_ != Overlay::NoOverlay)
                        drawOverlay(g);
                    g.Restore(state);
                }
                BitBlt(hdc, left, top, right - left, bottom - top, backDc_, left, top, SRCCOPY);
            }
        }
        EndPaint(hwnd_, &ps);
    }

    void drawChromeBase(Gdiplus::Graphics& g)
    {
        fillRect(g, Rect { 0, 0, width_, height_ }, 0xebebeb);
        int chromeBottom = toolbarR_.y + toolbarR_.h + tabBarR_.h;

        // Old-Safari brushed aluminium chrome: toolbar on top, tab strip below.
        drawBrushedMetal(g, Rect { 0, 0, width_, chromeBottom });
        fillRect(g, Rect { 0, toolbarR_.y + toolbarR_.h - S(1), width_, std::max(1, S(1)) }, 0x9c9d9e, 0.65f);
        if (tabBarR_.valid()) {
            fillRect(g, Rect { 0, tabBarR_.y, width_, std::max(1, S(1)) }, 0xffffff, 0.35f);
            fillRect(g, Rect { 0, tabBarR_.y + tabBarR_.h - S(1), width_, std::max(1, S(1)) }, 0x8e8f90, 0.7f);
        }

        Tab* active = activeTab();

        // Safari tabs: below the toolbar, rounded top corners, hidden with one tab.
        for (std::size_t i = 0; i < tabRects_.size() && i < tabs_.size(); ++i) {
            const Tab& tab = *tabs_[i];
            const TabRect& tabRect = tabRects_[i];
            bool isCurrent = active == &tab;
            Rect tabBody { tabRect.rect.x + S(1), tabRect.rect.y + S(3), tabRect.rect.w - S(2), tabRect.rect.h - S(3) };
            Gdiplus::GraphicsPath tabPath;
            addTopRoundRect(tabPath, tabBody, static_cast<float>(S(7)));
            if (isCurrent) {
                Gdiplus::LinearGradientBrush fill(Gdiplus::Point(0, tabBody.y), Gdiplus::Point(0, tabBody.y + tabBody.h),
                    colorOf(0xfdfdfd), colorOf(0xdfe0e0));
                g.FillPath(&fill, &tabPath);
                Gdiplus::Pen border(colorOf(0x7c7d7e), static_cast<float>(std::max(1, S(1))));
                g.DrawPath(&border, &tabPath);
            } else {
                Gdiplus::LinearGradientBrush fill(Gdiplus::Point(0, tabBody.y), Gdiplus::Point(0, tabBody.y + tabBody.h),
                    colorOf(0xffffff, 0.34f), colorOf(0xffffff, 0.06f));
                g.FillPath(&fill, &tabPath);
                Gdiplus::Pen border(colorOf(0x4a4a4a, 0.32f), static_cast<float>(std::max(1, S(1))));
                g.DrawPath(&border, &tabPath);
            }
            Rect globe { tabRect.rect.x + S(25), tabRect.rect.y + (tabRect.rect.h - S(16)) / 2, S(16), S(16) };
            drawTabGlobe(g, globe, isCurrent ? 0x4a4a4f : kMuted);
            std::string label = tab.title;
            if (label.empty())
                label = isStartPageUrl(tab.url) || tab.url.empty() ? (tab.privateMode ? "New Private Tab" : "New Tab") : hostFromUrl(tab.url);
            if (tab.privateMode)
                label = "Private " + std::string(u8"\u00B7") + " " + label;
            int titleLeft = tabRect.rect.x + S(45);
            int titleRight = tabRect.rect.x + tabRect.rect.w - (tab.suspended ? S(20) : S(6));
            Rect titleArea { titleLeft, tabRect.rect.y, std::max(S(8), titleRight - titleLeft), tabRect.rect.h };
            unsigned int titleColor = tab.suspended ? 0x8a8a8e : (isCurrent ? 0x1a1a1a : 0x3c3d3f);
            drawTextEllipsized(g, titleArea, label, 12.5, false, tab.privateMode, titleColor, 0);
            if (tab.suspended)
                drawTextCentered(g, Rect { tabRect.rect.x + tabRect.rect.w - S(20), tabRect.rect.y, S(14), tabRect.rect.h }, "z", 11.0, true, kMuted);
            // Classic Mac Safari 2 tab: the close box sits on the left edge.
            drawTextCentered(g, tabRect.close, u8"\u00D7", 15.0, false, isCurrent ? 0x3c3d3f : kMuted);
        }

        // Toolbar: conjoined glossy back/forward capsule.
        fillGlossRect(g, Rect { backR_.x, backR_.y, backR_.w * 2, backR_.h }, 6, 0xffffff, 0xd2d4d4, 0x777879);
        fillRect(g, Rect { backR_.x + backR_.w, backR_.y + S(2), std::max(1, S(1)), backR_.h - S(4) }, 0x777879, 0.7f);
        unsigned int backColor = active && active->canBack ? kInk : 0x9a9a9e;
        unsigned int forwardColor = active && active->canForward ? kInk : 0x9a9a9e;
        drawChromeButton(g, backR_, 0, backColor);
        drawChromeButton(g, forwardR_, 1, forwardColor);

        // Safari 2 Stop/Reload button: a separate glossy Aqua square next to the capsule.
        fillGlossRect(g, reloadR_, 6, 0xffffff, 0xd2d4d4, 0x777879);
        if (active && active->loading)
            drawTextCentered(g, reloadR_, u8"\u00D7", 15.0, false, kInk);
        else
            drawChromeButton(g, reloadR_, 2, kInk);

        // New Tab "+", Shield and menu buttons (glossy Aqua squares).
        fillGlossRect(g, newTabR_, 6, 0xffffff, 0xd2d4d4, 0x777879);
        drawTextCentered(g, newTabR_, "+", 20.0, false, kInk);
        fillGlossRect(g, shieldR_, 6, 0xffffff, 0xd2d4d4, 0x777879);
        bool web = active && !hostFromUrl(active->url).empty() && (isHttpUrl(active->url) || isHttpsUrl(active->url));
        bool https = active && isHttpsUrl(active->url);
        bool shieldOff = (web && shield_.hostAllowed(hostFromUrl(active->url))) || !shield_.settings.enableContentBlocker;
        drawShieldIcon(g, shieldR_, shieldOff);
        fillGlossRect(g, menuR_, 6, 0xffffff, 0xd2d4d4, 0x777879);
        {
            float u = static_cast<float>(S(1));
            Gdiplus::Pen pen(colorOf(kInk), std::max(1.0f, 1.6f * u));
            for (int line = -1; line <= 1; ++line) {
                float ly = static_cast<float>(menuR_.y) + static_cast<float>(menuR_.h) / 2.0f + static_cast<float>(line) * 4.5f * u;
                g.DrawLine(&pen, static_cast<float>(menuR_.x) + 9.0f * u, ly, static_cast<float>(menuR_.x + menuR_.w) - 9.0f * u, ly);
            }
        }

        // Safari 2 address field: rectangular white field with a page icon, a padlock/warning on the
        // right and a Safari-blue fill that grows with page load progress.
        bool addressFocused = focus_ == Focus::Address && editMode_ == EditMode::Address;
        fillGlossRect(g, addressR_, 5, 0xffffff, 0xf4f4f4, addressFocused ? kFocusRing : 0x8a8b8c);
        if (active && active->loading) {
            double fraction = std::max(0.03, std::min(1.0, active->progress > 0.0 ? active->progress : 0.1));
            Gdiplus::GraphicsPath clipPath;
            addRoundRect(clipPath, addressR_, static_cast<float>(S(5)));
            Gdiplus::GraphicsState clipState = g.Save();
            g.SetClip(&clipPath, Gdiplus::CombineModeIntersect);
            Gdiplus::LinearGradientBrush loadFill(Gdiplus::Point(addressR_.x, addressR_.y),
                Gdiplus::Point(addressR_.x, addressR_.y + addressR_.h), colorOf(0xb9d6ff), colorOf(0x7db1f5));
            g.FillRectangle(&loadFill, addressR_.x, addressR_.y, static_cast<int>(addressR_.w * fraction), addressR_.h);
            g.Restore(clipState);
        }
        if (addressFocused) {
            Gdiplus::GraphicsPath focusPath;
            addRoundRect(focusPath, addressR_, static_cast<float>(S(5)));
            Gdiplus::Pen focusPen(colorOf(kFocusRing), static_cast<float>(std::max(2, S(2))));
            g.DrawPath(&focusPen, &focusPath);
        }
        drawTabGlobe(g, Rect { addressR_.x + S(6), addressR_.y, S(16), addressR_.h }, web ? 0x4a4a4f : 0x8a8a8e);
        drawSecurityIcon(g, Rect { addressR_.x + addressR_.w - S(22), addressR_.y, S(18), addressR_.h }, web ? (https ? 1 : 2) : 0);
        int addressTextLeft = addressR_.x + S(25);
        int addressTextWidth = std::max(S(10), addressR_.w - S(25) - S(24));
        if (editMode_ == EditMode::Address) {
            // The native EDIT control draws the text.
        } else if (active && !addressText_.empty()) {
            drawTextEllipsized(g, Rect { addressTextLeft, addressR_.y, addressTextWidth, addressR_.h }, addressText_, 13.0, false, false, 0x111111, 0);
        } else if (active) {
            drawTextEllipsized(g, Rect { addressTextLeft, addressR_.y, addressTextWidth, addressR_.h }, "Address", 13.0, false, false, 0x7a7a7e, 0);
        }

        // Safari 2 Google search field: a separate pill-shaped white field to the right of the
        // address field.
        bool searchFocused = focus_ == Focus::Search && editMode_ == EditMode::Search;
        fillGlossRect(g, searchR_, searchR_.h / 2, 0xffffff, 0xf4f4f4, searchFocused ? kFocusRing : 0x8a8b8c);
        if (searchFocused) {
            Gdiplus::GraphicsPath focusPath;
            addRoundRect(focusPath, searchR_, static_cast<float>(searchR_.h / 2));
            Gdiplus::Pen focusPen(colorOf(kFocusRing), static_cast<float>(std::max(2, S(2))));
            g.DrawPath(&focusPen, &focusPath);
        }
        drawSearchIcon(g, Rect { searchR_.x + S(6), searchR_.y, S(18), searchR_.h }, 0x6f7073);
        int searchTextLeft = searchR_.x + S(25);
        int searchTextWidth = std::max(S(10), searchR_.w - S(25) - S(8));
        if (editMode_ != EditMode::Search) {
            if (searchText_.empty())
                drawTextEllipsized(g, Rect { searchTextLeft, searchR_.y, searchTextWidth, searchR_.h },
                    searchEngineName(shield_.settings.searchEngine), 13.0, false, false, 0x7a7a7e, 0);
            else
                drawTextEllipsized(g, Rect { searchTextLeft, searchR_.y, searchTextWidth, searchR_.h }, searchText_, 13.0, false, false, 0x111111, 0);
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
            fillGlossRect(g, r, 6, 0xffffff, 0xe9e9e9, 0);
            drawTextLeft(g, r, labels[action], 13.0, false, kInk, 12);
        }
        int firstSepY = menuActionRects_[MenuNewPrivateTab].y + menuActionRects_[MenuNewPrivateTab].h + S(4);
        int secondSepY = menuActionRects_[MenuSettings].y + menuActionRects_[MenuSettings].h + S(4);
        fillRect(g, Rect { menuPanelR_.x + S(10), firstSepY, menuPanelR_.w - S(20), std::max(1, S(1)) }, 0xd5d5d8);
        fillRect(g, Rect { menuPanelR_.x + S(10), secondSepY, menuPanelR_.w - S(20), std::max(1, S(1)) }, 0xd5d5d8);
    }

    void drawShieldOverlay(Gdiplus::Graphics& g)
    {
        computeShieldLayout();
        drawPanel(g, shieldPanelR_);
        Tab* tab = activeTab();
        std::string host = tab ? hostFromUrl(tab->url) : std::string();
        bool web = tab && !host.empty() && (isHttpUrl(tab->url) || isHttpsUrl(tab->url));
        Rect header { shieldPanelR_.x + S(12), shieldPanelR_.y + S(8), shieldPanelR_.w - S(24), S(20) };
        drawTextLeft(g, header, "GWB Shield", 14.5, true, kInk, 2);
        Rect hostLine { shieldPanelR_.x + S(12), shieldPanelR_.y + S(26), shieldPanelR_.w - S(24), S(18) };
        drawTextEllipsized(g, hostLine, web ? host : std::string("No website in this tab"), 11.5, false, false, kMuted, 2);

        fillGlossRect(g, shieldSiteR_, 6, 0xffffff, 0xe9e9e9, 0xd5d5d8);
        bool allowed = web && shield_.hostAllowed(host);
        drawTextLeft(g, shieldSiteR_, "Shield on this site", 12.5, false, web ? kInk : 0x9a9a9e, 10);
        drawTextLeft(g, Rect { shieldSiteR_.x + shieldSiteR_.w - S(60), shieldSiteR_.y, S(50), shieldSiteR_.h },
            web ? (allowed ? "OFF" : "ON") : u8"\u2014", 12.5, true, web ? (allowed ? 0xb35c00 : 0x1c7c3a) : 0x9a9a9e, 0);

        fillGlossRect(g, shieldGlobalR_, 6, 0xffffff, 0xe9e9e9, 0xd5d5d8);
        drawTextLeft(g, shieldGlobalR_, "Shield globally", 12.5, false, kInk, 10);
        drawTextLeft(g, Rect { shieldGlobalR_.x + shieldGlobalR_.w - S(60), shieldGlobalR_.y, S(50), shieldGlobalR_.h },
            shield_.settings.enableContentBlocker ? "ON" : "OFF", 12.5, true, shield_.settings.enableContentBlocker ? 0x1c7c3a : 0xb35c00, 0);

        Rect statsArea { shieldPanelR_.x + S(14), shieldPanelR_.y + S(118), shieldPanelR_.w - S(28),
            std::max(S(10), shieldUpdateR_.y - (shieldPanelR_.y + S(118)) - S(6)) };
        drawWrappedText(g, statsArea, shield_.statsSummary(), 11.5, 0x2c2c2e);

        drawAquaButton(g, shieldUpdateR_, shield_.updateInProgress() ? u8"Updating filter lists\u2026" : "Update filter lists", true);
        drawAquaButton(g, shieldSettingsR_, u8"Shield settings\u2026", false);
    }

    void drawSettingsOverlay(Gdiplus::Graphics& g)
    {
        computeSettingsLayout();
        drawPanel(g, settingsPanelR_);
        Rect header { settingsPanelR_.x + S(16), settingsPanelR_.y + S(10), settingsPanelR_.w - S(32), S(26) };
        drawTextLeft(g, header, "Settings", 16.0, true, kInk, 2);

        static const char* labels[kSettingRows] = { "Search engine", "Homepage", "Custom User-Agent", "Enable JavaScript",
            "Block pop-ups", "Block cross-site tracking", "GWB Shield", "Restore session on start", "Clear history on exit",
            "Unload idle tabs" };
        const Settings& s = shield_.settings;
        bool toggles[7] = { s.enableJavaScript, s.blockPopups, s.blockCrossSiteTracking, s.enableContentBlocker, s.restoreSession,
            s.clearOnExit, s.sleepBackgroundTabs };
        for (int i = 0; i < kSettingRows; ++i) {
            Rect row = settingsRowR_[i];
            if (i > 0)
                fillRect(g, Rect { row.x, row.y, row.w, std::max(1, S(1)) }, 0xdcdcde);
            drawTextLeft(g, row, labels[i], 12.5, false, kInk, 6);
            if (i == 0) {
                std::string value = searchEngineName(s.searchEngine) + "  " + std::string(u8"\u203A");
                drawTextLeft(g, Rect { row.x + std::max(S(170), settingsPanelR_.w / 2 - S(16)), row.y, row.w, row.h }, value, 12.5, false,
                    kAccent, 0);
            } else if (i == 1 || i == 2) {
                bool editing = (i == 1 && editMode_ == EditMode::SettingsHomepage)
                    || (i == 2 && editMode_ == EditMode::SettingsUserAgent);
                Rect field = settingsFieldR_[i - 1];
                fillGlossRect(g, field, 6, 0xffffff, 0xf4f4f4, editing ? kFocusRing : 0xb5b6b8);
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
                    drawTextEllipsized(g, field, text, 12.5, false, false, placeholder ? 0x8a8a8e : kInk, 7);
                }
            } else {
                bool on = toggles[i - 3];
                Rect pill { row.x + row.w - S(56), row.y + (row.h - S(22)) / 2, S(48), S(22) };
                if (on)
                    fillGlossRect(g, pill, 11, 0x5ea2ff, kAccentBottom, 0x123f88);
                else
                    fillGlossRect(g, pill, 11, 0xf6f6f6, 0xc9cbcd, 0x8a8b8c);
                drawTextCentered(g, pill, on ? "ON" : "OFF", 10.5, true, on ? 0xffffff : 0x2b2b2e);
            }
        }
        drawAquaButton(g, settingsClearR_, "Clear history now", false);
        drawAquaButton(g, settingsDoneR_, "Done", true);
    }

    void drawHistoryOverlay(Gdiplus::Graphics& g)
    {
        computeHistoryLayout();
        drawPanel(g, historyPanelR_);
        Rect header { historyPanelR_.x + S(16), historyPanelR_.y + S(10), historyPanelR_.w - S(32), S(26) };
        drawTextLeft(g, header, "History", 16.0, true, kInk, 2);
        if (historyEntries_.empty()) {
            drawTextLeft(g, Rect { historyListR_.x + S(6), historyListR_.y + S(8), historyListR_.w, S(24) }, "No history yet.", 13.0, false,
                kMuted, 0);
        } else {
            Gdiplus::GraphicsState clipState = g.Save();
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
                drawTextEllipsized(g, Rect { rowRect.x, rowRect.y + S(1), rowRect.w - S(10), S(17) }, title, 12.5, false, false, kInk, 6);
                drawTextEllipsized(g, Rect { rowRect.x, rowRect.y + S(14), rowRect.w - S(10), S(15) }, entry.url, 10.5, false, false, kMuted, 6);
                fillRect(g, Rect { rowRect.x, rowRect.y + rowRect.h - std::max(1, S(1)), rowRect.w, std::max(1, S(1)) }, 0xdcdcde);
            }
            if (maxScroll > 0) {
                int thumb = std::max(S(20), historyListR_.h * visibleRows / static_cast<int>(historyEntries_.size()));
                int track = historyListR_.h - thumb;
                int y = historyListR_.y + (maxScroll > 0 ? track * historyScroll_ / maxScroll : 0);
                fillRoundedRect(g, Rect { historyListR_.x + historyListR_.w - S(5), y, S(4), thumb }, 2, 0xb9babc);
            }
            g.Restore(clipState);
        }
        drawAquaButton(g, historyClearR_, "Clear history", false);
        drawAquaButton(g, historyCloseR_, "Close", true);
    }

    void drawDialogOverlay(Gdiplus::Graphics& g)
    {
        computeDialogLayout();
        int scrimTop = tabBarR_.y + tabBarR_.h;
        fillRect(g, Rect { 0, scrimTop, width_, height_ - scrimTop }, 0x000000, 0.38f);
        drawPanel(g, dialogPanelR_);
        Rect titleRect { dialogPanelR_.x + S(20), dialogPanelR_.y + S(12), dialogPanelR_.w - S(40), S(22) };
        drawTextLeft(g, titleRect, dialog_.title, 14.5, true, kInk, 0);
        int messageTop = dialogPanelR_.y + S(42);
        int messageBottom = dialog_.field ? dialogFieldR_.y - S(6) : dialogOkR_.y - S(8);
        Rect messageRect { dialogPanelR_.x + S(20), messageTop, dialogPanelR_.w - S(40), std::max(S(20), messageBottom - messageTop) };
        drawWrappedText(g, messageRect, dialog_.message, 12.5, kInk);

        if (dialog_.field) {
            fillGlossRect(g, dialogFieldR_, 6, 0xffffff, 0xf4f4f4, editMode_ == EditMode::DialogPrompt ? kFocusRing : 0xb5b6b8);
        }
        if (dialogCancelR_.valid())
            drawAquaButton(g, dialogCancelR_, "Cancel", false);
        drawAquaButton(g, dialogOkR_, "OK", true);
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
    bool lowEnd_ = false;
    HANDLE lowMemory_ = nullptr;
    int lastBoundsTabId_ = 0;
    Rect lastBoundsRect_;
    HDC backDc_ = nullptr;
    HBITMAP backBitmap_ = nullptr;
    HGDIOBJ backOld_ = nullptr;
    int backW_ = 0;
    int backH_ = 0;

    Rect tabBarR_;
    Rect toolbarR_;
    Rect progressR_;
    Rect bannerR_;
    Rect contentR_;
    Rect backR_;
    Rect forwardR_;
    Rect reloadR_;
    Rect newTabR_;
    Rect addressR_;
    Rect searchR_;
    Rect shieldR_;
    Rect menuR_;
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
    std::string searchText_;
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
