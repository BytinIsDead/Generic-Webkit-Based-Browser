// Windows frontend: an SDL3 window with a Safari 2-style brushed-metal toolbar and a tab strip
// below it (the tab strip appears when two or more tabs are open). No Qt. Every page is a WebKit
// Windows port (WinCairo) view from engine/windows/engine_wincairo.cpp embedded as a child HWND of
// the SDL3 window. SDL3 owns the window, input, timers and rendering; the browser chrome (tabs,
// toolbar, menus, panels, dialogs) is drawn through the SDL_Renderer-based GDI+ work-alike in
// sdl_gdiplus.h (SDL_RenderGeometry shapes and stb_truetype text). One native EDIT control is
// reused for the address bar, the settings text fields and JavaScript prompt dialogs. Win32 is
// used only where WebKit or Windows requires it: the parent HWND for WKView, the EDIT control,
// memory-pressure checks and opening Explorer. Shared core code provides URL handling, settings,
// history, the start page and GWB Shield filter compilation; WinHTTP downloads filter lists.
// Windows GPU acceleration (WinCairo GPU process + accelerated compositing via ANGLE) is built
// into the WebKit runtime and used automatically by the embedded WKView.
//
// Project headers first: windows.h defines macros (such as small and min/max) that clash with the
// shared core headers.
#include "browser/bookmarks.hpp"
#include "browser/downloads.hpp"
#include "browser/engine.hpp"
#include "browser/history.hpp"
#include "browser/json.hpp"
#include "browser/page_scripts.hpp"
#include "browser/settings.hpp"
#include "browser/shortcuts.hpp"
#include "browser/url.hpp"
#include "browser/util.hpp"
#include "shield.h"
#include "settings_window.h"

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
#include "sdl_gdiplus.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <exception>
#include <map>
#include <memory>
#include <string>
#include <vector>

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
    int index = 0;
};

struct MenuDef {
    int action = 0;
    const char* label = "";
    const char* shortcut = "";
    bool separatorBefore = false;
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

void drawTextRight(Gdiplus::Graphics& g, const Rect& area, const std::string& text, double size, bool bold, unsigned int rgb,
    int paddingLogical = 8, float alpha = 1.0f)
{
    if (!area.valid() || text.empty())
        return;
    int pad = S(paddingLogical);
    Gdiplus::RectF layout(static_cast<Gdiplus::REAL>(area.x + pad), static_cast<Gdiplus::REAL>(area.y),
        static_cast<Gdiplus::REAL>(std::max(1, area.w - 2 * pad)), static_cast<Gdiplus::REAL>(area.h));
    Gdiplus::Font* font = uiFont(size, bold, false);
    Gdiplus::StringFormat format;
    format.SetAlignment(Gdiplus::StringAlignmentFar);
    format.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    format.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    format.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    Gdiplus::SolidBrush brush(colorOf(rgb, alpha));
    std::wstring wide = widen(text);
    g.DrawString(wide.c_str(), -1, font, layout, &format, &brush);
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

void drawAquaButton(Gdiplus::Graphics& g, const Rect& r, const std::string& label, bool primary, bool enabled = true, bool hovered = false)
{
    if (primary)
        fillGlossRect(g, r, 6, enabled ? (hovered ? 0x8cc2ff : kAccentTop) : 0xb9c7dd,
            enabled ? (hovered ? 0x2f6fd8 : kAccentBottom) : 0xa6b4c8, hovered ? kFocusRing : 0x123f88);
    else
        fillGlossRect(g, r, 6, enabled ? 0xffffff : 0xf2f2f2, enabled ? (hovered ? 0xbfe0ff : 0xd0d2d2) : 0xe4e4e4,
            hovered ? kFocusRing : 0x8a8b8c);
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
    } else if (kind == 4 || kind == 5) {
        float dir = kind == 4 ? -1.0f : 1.0f;
        Gdiplus::PointF pts[3] = {
            { cx - 6.0f * u, cy - dir * 3.0f * u },
            { cx, cy + dir * 3.5f * u },
            { cx + 6.0f * u, cy - dir * 3.0f * u },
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

void drawHoverRing(Gdiplus::Graphics& g, const Rect& r, int radius)
{
    if (!r.valid())
        return;
    fillRoundedRect(g, r, radius, 0xffffff, 0.32f);
    strokeRoundedRect(g, r, radius, 1, kFocusRing, 0.95f);
}

void drawStarIcon(Gdiplus::Graphics& g, const Rect& area, bool filled, bool hovered)
{
    if (!area.valid())
        return;
    float u = static_cast<float>(S(1));
    float cx = static_cast<float>(area.x) + static_cast<float>(area.w) / 2.0f;
    float cy = static_cast<float>(area.y) + static_cast<float>(area.h) / 2.0f;
    if (hovered) {
        float rad = 8.5f * u;
        Gdiplus::SolidBrush hover(colorOf(kFocusRing, 0.30f));
        g.FillEllipse(&hover, cx - rad, cy - rad, rad * 2.0f, rad * 2.0f);
    }
    Gdiplus::PointF pts[10];
    for (int i = 0; i < 10; ++i) {
        double angle = -1.57079632679 + static_cast<double>(i) * 0.62831853071;
        float radius = (i % 2 == 0) ? 6.4f * u : 2.8f * u;
        pts[i] = Gdiplus::PointF(cx + static_cast<float>(std::cos(angle)) * radius, cy + static_cast<float>(std::sin(angle)) * radius);
    }
    if (filled) {
        Gdiplus::SolidBrush fill(colorOf(0xf2a51f));
        g.FillPolygon(&fill, pts, 10);
        Gdiplus::Pen edge(colorOf(0xb37712), std::max(1.0f, 1.0f * u));
        edge.SetLineJoin(Gdiplus::LineJoinRound);
        g.DrawPolygon(&edge, pts, 10);
    } else {
        Gdiplus::Pen edge(colorOf(hovered ? 0x2f7be8 : 0x6f7073), std::max(1.0f, 1.3f * u));
        edge.SetLineJoin(Gdiplus::LineJoinRound);
        g.DrawPolygon(&edge, pts, 10);
    }
}

void drawReaderIcon(Gdiplus::Graphics& g, const Rect& area, bool active, bool hovered)
{
    if (!area.valid())
        return;
    int w = S(18);
    int h = S(16);
    Rect badge { area.x + (area.w - w) / 2, area.y + (area.h - h) / 2, w, h };
    if (active)
        fillGlossRect(g, badge, 4, 0x6fb0ff, kAccentBottom, 0x123f88);
    else
        fillGlossRect(g, badge, 4, 0xffffff, 0xe9e9e9, hovered ? kFocusRing : 0x8a8b8c);
    if (hovered)
        strokeRoundedRect(g, badge, 4, 1, kFocusRing, 0.9f);
    drawTextCentered(g, badge, "R", 11.5, true, active ? 0xffffff : kInk);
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
    std::string faviconPath;     // cached icon file reported by the engine (may be empty)
    std::string hoverLink;       // link under the pointer, shown in the status bar
    bool loading = false;
    bool canBack = false;
    bool canForward = false;
    double progress = 0.0;
    double zoom = 1.0;
    int crashCount = 0;
    bool suspended = false;      // engine freed to save RAM; reloads when selected
    bool downloading = false;    // never suspend a tab with an active download
    bool readerAvailable = false;
    bool readerOpen = false;
    ULONGLONG lastActiveMs = 0;  // GetTickCount64() when the tab stopped being active
};

struct PendingOpen {
    std::string url;
    bool privateMode = false;
    bool focusAddress = false;
};

struct ClosedTab {
    std::string url;
    std::string title;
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

// Custom SDL events posted from WebKit callbacks and worker threads.
enum SdlUserEventType : Uint32 {
    kSdlEventOpenUrl = SDL_EVENT_USER + 1,
    kSdlEventCloseTab,
    kSdlEventAction,
    kSdlEventFilterDone,
    kSdlEventShutdown,
    kSdlEventTimerBanner,
    kSdlEventTimerCrash,
    kSdlEventTimerSleep,
};
constexpr int kTimerBanner = 0;
constexpr int kTimerCrash = 1;
constexpr int kTimerSleep = 2;
constexpr int kTimerCount = 3;
constexpr Uint32 kSleepSweepMs = 15000;

bool pushSdlUserEvent(Uint32 type, void* data1 = nullptr, void* data2 = nullptr)
{
    SDL_Event event;
    SDL_zero(event);
    event.type = type;
    event.user.data1 = data1;
    event.user.data2 = data2;
    return SDL_PushEvent(&event);
}

struct UiTimerFire {
    int kind = 0;
    unsigned long long generation = 0;
};

Uint32 SDLCALL uiTimerCallback(void* userdata, SDL_TimerID, Uint32)
{
    std::unique_ptr<UiTimerFire> fire(static_cast<UiTimerFire*>(userdata));
    if (!fire)
        return 0;
    Uint32 type = kSdlEventTimerBanner;
    if (fire->kind == kTimerCrash)
        type = kSdlEventTimerCrash;
    else if (fire->kind == kTimerSleep)
        type = kSdlEventTimerSleep;
    pushSdlUserEvent(type, reinterpret_cast<void*>(static_cast<uintptr_t>(fire->generation)), nullptr);
    return 0;
}

// Translates an SDL key code to the Windows virtual-key code that the browser shortcuts use.
WPARAM vkFromSdlKey(SDL_Keycode key)
{
    if (key >= SDLK_A && key <= SDLK_Z)
        return static_cast<WPARAM>(key - SDLK_A + 'A');
    if (key >= SDLK_0 && key <= SDLK_9)
        return static_cast<WPARAM>(key);
    if (key >= SDLK_F1 && key <= SDLK_F12)
        return static_cast<WPARAM>(VK_F1 + (key - SDLK_F1));
    switch (key) {
    case SDLK_RETURN: case SDLK_KP_ENTER: return VK_RETURN;
    case SDLK_TAB: return VK_TAB;
    case SDLK_ESCAPE: return VK_ESCAPE;
    case SDLK_BACKSPACE: return VK_BACK;
    case SDLK_DELETE: return VK_DELETE;
    case SDLK_LEFT: return VK_LEFT;
    case SDLK_RIGHT: return VK_RIGHT;
    case SDLK_UP: return VK_UP;
    case SDLK_DOWN: return VK_DOWN;
    case SDLK_HOME: return VK_HOME;
    case SDLK_END: return VK_END;
    case SDLK_PAGEUP: return VK_PRIOR;
    case SDLK_PAGEDOWN: return VK_NEXT;
    case SDLK_SPACE: return VK_SPACE;
    case SDLK_MINUS: return VK_OEM_MINUS;
    case SDLK_EQUALS: return VK_OEM_PLUS;
    case SDLK_COMMA: return VK_OEM_COMMA;
    case SDLK_PERIOD: return VK_OEM_PERIOD;
    case SDLK_SEMICOLON: return VK_OEM_1;
    case SDLK_SLASH: return VK_OEM_2;
    case SDLK_GRAVE: return VK_OEM_3;
    case SDLK_LEFTBRACKET: return VK_OEM_4;
    case SDLK_BACKSLASH: return VK_OEM_5;
    case SDLK_RIGHTBRACKET: return VK_OEM_6;
    case SDLK_APOSTROPHE: return VK_OEM_7;
    case SDLK_KP_PLUS: return VK_ADD;
    case SDLK_KP_MINUS: return VK_SUBTRACT;
    case SDLK_LSHIFT: case SDLK_RSHIFT: return VK_SHIFT;
    case SDLK_LCTRL: case SDLK_RCTRL: return VK_CONTROL;
    case SDLK_LALT: case SDLK_RALT: return VK_MENU;
    case SDLK_LGUI: return VK_LWIN;
    case SDLK_RGUI: return VK_RWIN;
    default: return 0;
    }
}

SDL_WindowID eventWindowId(const SDL_Event& event)
{
    switch (event.type) {
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_EXPOSED:
    case SDL_EVENT_WINDOW_SHOWN:
    case SDL_EVENT_WINDOW_RESTORED:
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
    case SDL_EVENT_WINDOW_FOCUS_LOST:
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
    case SDL_EVENT_WINDOW_MOUSE_ENTER:
    case SDL_EVENT_WINDOW_MINIMIZED:
    case SDL_EVENT_WINDOW_MAXIMIZED:
    case SDL_EVENT_WINDOW_HIDDEN:
        return event.window.windowID;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        return event.key.windowID;
    case SDL_EVENT_MOUSE_MOTION:
        return event.motion.windowID;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        return event.button.windowID;
    case SDL_EVENT_MOUSE_WHEEL:
        return event.wheel.windowID;
    default:
        return 0;
    }
}
// Idle limits: 2 minutes when hardware is low (fewer than 2 CPU cores or 4 GB RAM or less),
// 15 minutes otherwise, and about 10 seconds when memory is nearly full.
constexpr ULONGLONG kSleepIdleLowEndMs = 2ULL * 60ULL * 1000ULL;
constexpr ULONGLONG kSleepIdleNormalMs = 15ULL * 60ULL * 1000ULL;
constexpr ULONGLONG kSleepPressureIdleMs = 10ULL * 1000ULL;

enum HoverId : int {
    HoverNone = 0,
    HoverBack = 1,
    HoverForward,
    HoverReload,
    HoverNewTab,
    HoverShield,
    HoverMenu,
    HoverAddressReader,
    HoverAddressStar,
    HoverTabScrollLeft,
    HoverTabScrollRight,
    HoverStatusZoom,
    HoverTabBase = 1000,       // + tab index * 2 (tab), + 1 (close box)
    HoverMenuItemBase = 3000,  // + menu action
    HoverHistoryRowBase = 3400,
    HoverHistoryClear = 3500,
    HoverHistoryClose = 3501,
    HoverBookmarksRowBase = 3600, // + row * 2 (row), + 1 (remove button)
    HoverBookmarksAdd = 3700,
    HoverBookmarksDone = 3701,
    HoverDownloadsRowBase = 3800,
    HoverDownloadsFolder = 3900,
    HoverDownloadsClear = 3901,
    HoverDownloadsDone = 3902,
    HoverShieldSite = 4000,
    HoverShieldGlobal = 4001,
    HoverShieldUpdate = 4002,
    HoverShieldSettings = 4003,
    HoverFindPrev = 4100,
    HoverFindNext = 4101,
    HoverFindCase = 4102,
    HoverFindDone = 4103,
    HoverDialogOk = 4200,
    HoverDialogCancel = 4201,
    HoverTabSearchRowBase = 4300,
    HoverTabSearchDone = 4400
};

class BrowserWindow {
public:
    enum class Overlay { NoOverlay, Menu, Shield, History, Bookmarks, Downloads, Dialog, TabSearch };
    enum class Focus { Web, Address, Search, Find, TabSearch, HistorySearch, DialogField };
    enum class EditMode { None, Address, Search, Find, TabSearch, HistorySearch, DialogPrompt };
    enum class ToggleSetting { Shield };

    enum MenuAction { MenuNewTab = 0, MenuNewPrivateTab, MenuReopenTab, MenuSearchTabs, MenuDuplicateTab, MenuBookmarks, MenuDownloads, MenuHistory, MenuFind, MenuReader, MenuSettings, MenuQuit, MenuActionCount };

    BrowserWindow()
        : paths_(gwb::resolveWindowsPaths())
        , shield_(paths_)
        , history_(util::pathJoin(paths_.dataDir, "history.json"), false)
        , bookmarks_(util::pathJoin(paths_.dataDir, "bookmarks.json"), false)
        , downloads_(util::pathJoin(paths_.dataDir, "downloads.json"), false)
        , alive_(std::make_shared<std::atomic<bool>>(true))
    {
        lowEnd_ = util::lowEndDevice();
        unloadLowHardware_ = util::tabUnloadLowHardware();
    }

    ~BrowserWindow()
    {
        if (alive_)
            alive_->store(false);
        if (settingsWindow_) {
            settingsWindow_->destroy();
            settingsWindow_.reset();
        }
        tabs_.clear();
        for (auto& entry : faviconCache_)
            delete entry.second;
        faviconCache_.clear();
        if (sdlWindow_ || renderer_ || edit_ || editFont_ || hwnd_)
            destroyWindow();
        if (lowMemory_) {
            CloseHandle(lowMemory_);
            lowMemory_ = nullptr;
        }
    }

    bool create(const std::string& initialUrl)
    {
        shield_.loadRules();
        history_.load();
        bookmarks_.load();
        downloads_.load();
        editFont_ = CreateFontW(-S(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
            CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        if (!createWindow())
            return false;
        lowMemory_ = CreateMemoryResourceNotification(LowMemoryResourceNotification);
        int pixelW = 0;
        int pixelH = 0;
        SDL_GetWindowSizeInPixels(sdlWindow_, &pixelW, &pixelH);
        width_ = std::max(1, pixelW);
        height_ = std::max(1, pixelH);
        layout();
        restoreSession(initialUrl);
        return true;
    }

    void show()
    {
        if (!sdlWindow_)
            return;
        SDL_ShowWindow(sdlWindow_);
        SDL_RaiseWindow(sdlWindow_);
        focusWeb();
        setUiTimer(kTimerSleep, kSleepSweepMs);
        invalidate();
    }

    int run()
    {
        while (!quit_ && sdlWindow_) {
            paint();
            if (settingsWindow_)
                settingsWindow_->renderIfNeeded();
            SDL_Event event;
            if (!SDL_WaitEventTimeout(&event, 100)) {
                if (closing_)
                    break;
                continue;
            }
            dispatchSdlEvent(event);
            while (!quit_ && sdlWindow_ && SDL_PollEvent(&event))
                dispatchSdlEvent(event);
        }
        return 0;
    }

private:
    // ---- window creation and messages ---------------------------------------------------------

    bool createWindow()
    {
        SDL_DisplayID display = SDL_GetPrimaryDisplay();
        SDL_Rect work = { 0, 0, 1280, 800 };
        if (display)
            SDL_GetDisplayUsableBounds(display, &work);
        int workW = work.w > 0 ? work.w : 1280;
        int workH = work.h > 0 ? work.h : 800;
        int windowW = std::max(S(480), std::min(S(1280), workW));
        int windowH = std::max(S(360), std::min(S(800), workH));
        sdlWindow_ = SDL_CreateWindow("GWB", windowW, windowH, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN);
        if (!sdlWindow_)
            return false;
        SDL_SetWindowMinimumSize(sdlWindow_, S(480), S(360));
        SDL_SetWindowPosition(sdlWindow_, work.x + (workW - windowW) / 2, work.y + (workH - windowH) / 2);
        windowId_ = SDL_GetWindowID(sdlWindow_);
        SDL_PropertiesID properties = SDL_GetWindowProperties(sdlWindow_);
        hwnd_ = static_cast<HWND>(SDL_GetPointerProperty(properties, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
        if (!hwnd_) {
            SDL_DestroyWindow(sdlWindow_);
            sdlWindow_ = nullptr;
            return false;
        }
        renderer_ = SDL_CreateRenderer(sdlWindow_, nullptr);
        if (!renderer_)
            renderer_ = SDL_CreateRenderer(sdlWindow_, "software");
        if (!renderer_) {
            SDL_DestroyWindow(sdlWindow_);
            sdlWindow_ = nullptr;
            hwnd_ = nullptr;
            return false;
        }
        SDL_SetRenderVSync(renderer_, 0);
        SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
        HINSTANCE instance = GetModuleHandleW(nullptr);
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

    void setUiTimer(int kind, Uint32 ms)
    {
        if (kind < 0 || kind >= kTimerCount)
            return;
        killUiTimer(kind);
        UiTimerSlot& slot = timers_[kind];
        slot.generation++;
        slot.active = true;
        auto* fire = new UiTimerFire { kind, slot.generation };
        slot.id = SDL_AddTimer(ms, &uiTimerCallback, fire);
        if (!slot.id) {
            delete fire;
            slot.active = false;
        }
    }

    void killUiTimer(int kind)
    {
        if (kind < 0 || kind >= kTimerCount)
            return;
        UiTimerSlot& slot = timers_[kind];
        if (slot.id)
            SDL_RemoveTimer(slot.id);
        slot.id = 0;
        slot.active = false;
        slot.generation++;
    }

    void handleUiTimer(int kind, unsigned long long generation)
    {
        if (kind < 0 || kind >= kTimerCount)
            return;
        UiTimerSlot& slot = timers_[kind];
        if (!slot.active || slot.generation != generation)
            return;
        slot.active = false;
        slot.id = 0;
        if (kind == kTimerBanner) {
            clearBannerNow();
        } else if (kind == kTimerCrash) {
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
        } else if (kind == kTimerSleep) {
            suspendIdleTabs();
            if (!closing_ && sdlWindow_)
                setUiTimer(kTimerSleep, kSleepSweepMs);
        }
    }

    void destroyWindow()
    {
        for (int kind = 0; kind < kTimerCount; ++kind)
            killUiTimer(kind);
        if (settingsWindow_) {
            settingsWindow_->destroy();
            settingsWindow_.reset();
        }
        if (edit_) {
            RemoveWindowSubclass(edit_, &BrowserWindow::editSubclassProc, 1);
            edit_ = nullptr;
        }
        releaseCanvas();
        if (renderer_) {
            Gdiplus::ReleaseRenderer(renderer_);
            SDL_DestroyRenderer(renderer_);
            renderer_ = nullptr;
        }
        if (sdlWindow_) {
            SDL_DestroyWindow(sdlWindow_);
            sdlWindow_ = nullptr;
        }
        if (editFont_) {
            DeleteObject(editFont_);
            editFont_ = nullptr;
        }
        windowId_ = 0;
        hwnd_ = nullptr;
        quit_ = true;
    }

    static LRESULT CALLBACK editSubclassProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR subclassId, DWORD_PTR refData)
    {
        BrowserWindow* self = reinterpret_cast<BrowserWindow*>(refData);
        if (self && message == WM_KEYDOWN)
            return self->handleEditKey(hwnd, wParam, lParam);
        if (self && message == WM_KEYUP) {
            LRESULT result = DefSubclassProc(hwnd, message, wParam, lParam);
            self->afterEditChanged();
            return result;
        }
        if (message == WM_NCDESTROY)
            RemoveWindowSubclass(hwnd, &BrowserWindow::editSubclassProc, subclassId);
        return DefSubclassProc(hwnd, message, wParam, lParam);
    }

    void dispatchSdlEvent(const SDL_Event& event)
    {
        if (event.type >= kSdlEventOpenUrl && event.type <= kSdlEventTimerSleep) {
            handleUserEvent(event);
            return;
        }
        if (event.type == SDL_EVENT_QUIT) {
            if (dialog_.active) {
                pendingShutdown_ = true;
                finishDialog(false);
            } else {
                requestClose();
            }
            return;
        }
        if (!sdlWindow_)
            return;
        if (settingsWindow_ && eventWindowId(event) == settingsWindow_->windowId()) {
            settingsWindow_->handleSdlEvent(event);
            return;
        }
        switch (event.type) {
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            if (event.window.windowID == windowId_)
                requestClose();
            return;
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        case SDL_EVENT_WINDOW_RESIZED:
            if (event.window.windowID == windowId_)
                handleResize();
            return;
        case SDL_EVENT_WINDOW_EXPOSED:
        case SDL_EVENT_WINDOW_SHOWN:
        case SDL_EVENT_WINDOW_RESTORED:
        case SDL_EVENT_WINDOW_MAXIMIZED:
            if (event.window.windowID == windowId_)
                invalidate();
            return;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            if (event.window.windowID == windowId_ && focus_ == Focus::Web && overlay_ == Overlay::NoOverlay
                && editMode_ == EditMode::None && !closing_) {
                Tab* tab = activeTab();
                if (tab && tab->engine)
                    tab->engine->setFocus();
            }
            return;
        case SDL_EVENT_WINDOW_MOUSE_LEAVE:
            if (event.window.windowID == windowId_ && hoverKey_ != HoverNone) {
                hoverKey_ = HoverNone;
                invalidate();
            }
            return;
        case SDL_EVENT_MOUSE_MOTION:
            if (event.motion.windowID != windowId_)
                return;
            {
                int key = hoverKeyAt(static_cast<int>(std::lround(event.motion.x)), static_cast<int>(std::lround(event.motion.y)));
                if (key != hoverKey_) {
                    hoverKey_ = key;
                    invalidate();
                }
            }
            return;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (event.button.windowID != windowId_ || closing_)
                return;
            {
                int x = static_cast<int>(std::lround(event.button.x));
                int y = static_cast<int>(std::lround(event.button.y));
                if (event.button.button == SDL_BUTTON_LEFT)
                    handleClick(x, y);
                else if (event.button.button == SDL_BUTTON_MIDDLE)
                    handleMiddleClick(x, y);
            }
            return;
        case SDL_EVENT_MOUSE_WHEEL:
            if (event.wheel.windowID == windowId_)
                handleWheel(event);
            return;
        case SDL_EVENT_KEY_DOWN:
            if (event.key.windowID != windowId_)
                return;
            {
                WPARAM vk = vkFromSdlKey(event.key.key);
                if (vk)
                    handleParentKey(vk, true, event.key.mod);
            }
            return;
        default:
            return;
        }
    }

    void handleResize()
    {
        if (!sdlWindow_)
            return;
        int newWidth = 0;
        int newHeight = 0;
        SDL_GetWindowSizeInPixels(sdlWindow_, &newWidth, &newHeight);
        if (newWidth > 0 && newHeight > 0 && (newWidth != width_ || newHeight != height_)) {
            width_ = newWidth;
            height_ = newHeight;
            releaseCanvas();
            layout();
            int previousOffset = tabOffset_;
            ensureActiveTabVisible();
            if (tabOffset_ != previousOffset)
                layout();
            invalidate();
        }
    }

    void handleWheel(const SDL_Event& event)
    {
        float wheelY = event.wheel.y;
        if (event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED)
            wheelY = -wheelY;
        int steps = static_cast<int>(std::lround(wheelY));
        if (steps == 0) {
            if (wheelY == 0.0f)
                return;
            steps = wheelY > 0.0f ? 1 : -1;
        }
        int x = static_cast<int>(std::lround(event.wheel.mouse_x));
        int y = static_cast<int>(std::lround(event.wheel.mouse_y));
        if (overlay_ == Overlay::History) {
            computeHistoryLayout();
            if (historyPanelR_.contains(x, y)) {
                handleHistoryScroll(-steps * 3);
                return;
            }
        } else if (overlay_ == Overlay::Bookmarks) {
            computeBookmarksLayout();
            if (bookmarksPanelR_.contains(x, y)) {
                handleBookmarkScroll(-steps * 3);
                return;
            }
        } else if (overlay_ == Overlay::Downloads) {
            computeDownloadsLayout();
            if (downloadsPanelR_.contains(x, y)) {
                handleDownloadScroll(-steps * 3);
                return;
            }
        } else if (overlay_ == Overlay::NoOverlay && tabBarR_.valid() && tabBarR_.contains(x, y)) {
            scrollTabs(steps > 0 ? -1 : 1);
            return;
        }
    }

    void handleUserEvent(const SDL_Event& event)
    {
        if (event.type == kSdlEventOpenUrl) {
            std::unique_ptr<PendingOpen> pending(static_cast<PendingOpen*>(event.user.data1));
            if (pending && !closing_) {
                std::string target = pending->url.empty() ? resolveHomepage() : pending->url;
                Tab* tab = createTab(target, pending->privateMode, true, pending->focusAddress);
                if (tab && !pending->focusAddress)
                    focusWeb();
            }
        } else if (event.type == kSdlEventCloseTab) {
            if (!closing_)
                closeTabById(static_cast<int>(reinterpret_cast<intptr_t>(event.user.data1)));
        } else if (event.type == kSdlEventAction) {
            std::unique_ptr<std::string> action(static_cast<std::string*>(event.user.data1));
            if (action && !closing_)
                performAction(*action);
        } else if (event.type == kSdlEventFilterDone) {
            std::unique_ptr<std::string> summary(static_cast<std::string*>(event.user.data1));
            bool ok = event.user.data2 != nullptr;
            shield_.finishListUpdate();
            showBanner(summary ? *summary : std::string(), !ok, 5000);
            if (ok) {
                shield_.loadRules(true);
                scriptCache_.clear();
                applyRulesToTabs(true);
            }
            if (settingsWindow_)
                settingsWindow_->notifyChanged();
        } else if (event.type == kSdlEventShutdown) {
            if (!closing_) {
                prepareForExit();
                destroyWindow();
            }
        } else if (event.type == kSdlEventTimerBanner) {
            handleUiTimer(kTimerBanner, static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(event.user.data1)));
        } else if (event.type == kSdlEventTimerCrash) {
            handleUiTimer(kTimerCrash, static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(event.user.data1)));
        } else if (event.type == kSdlEventTimerSleep) {
            handleUiTimer(kTimerSleep, static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(event.user.data1)));
        }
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
        findBarR_ = { 0, chromeBottom + bannerHeight, width_, findVisible_ ? S(30) : 0 };
        int contentY = chromeBottom + bannerHeight + findBarR_.h;
        int statusHeight = S(22);
        statusBarR_ = { 0, std::max(0, height_ - statusHeight), width_, statusHeight };
        contentR_ = { 0, contentY, width_, std::max(0, statusBarR_.y - contentY) };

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
        computeFindLayout();

        // Old-Safari tab strip: below the toolbar, shown when two or more tabs are open. Classic
        // Mac Safari 2 tabs have the close box on the left. When the tabs do not fit they keep a
        // readable width and scroll with the two arrow buttons at the right end.
        tabRects_.clear();
        tabLeftR_ = Rect();
        tabRightR_ = Rect();
        int count = static_cast<int>(tabs_.size());
        if (showTabs && count > 0) {
            int tabsX = S(8);
            int fullAvailable = std::max(S(40), width_ - S(16));
            bool overflow = count * S(96) > fullAvailable;
            int arrowsWidth = overflow ? S(48) : 0;
            int tabArea = std::max(S(40), fullAvailable - arrowsWidth);
            int tabWidth = overflow ? S(132) : std::min(S(200), std::max(S(48), tabArea / count));
            if (overflow) {
                int visibleCount = std::max(1, tabArea / tabWidth);
                tabOffset_ = std::max(0, std::min(std::max(0, count - visibleCount), tabOffset_));
                int x = tabsX;
                int last = std::min(count, tabOffset_ + visibleCount);
                for (int index = tabOffset_; index < last; ++index) {
                    const auto& tab = tabs_[static_cast<std::size_t>(index)];
                    Rect rect { x, tabBarR_.y, tabWidth, tabBarR_.h };
                    Rect close { x + S(4), tabBarR_.y + (tabBarR_.h - S(18)) / 2, S(18), S(18) };
                    tabRects_.push_back(TabRect { rect, close, tab->id, index });
                    x += tabWidth;
                }
                int arrowY = tabBarR_.y + (tabBarR_.h - S(20)) / 2;
                tabLeftR_ = { tabsX + tabArea + S(2), arrowY, S(20), S(20) };
                tabRightR_ = { tabLeftR_.x + S(22), arrowY, S(20), S(20) };
            } else {
                tabOffset_ = 0;
                int x = tabsX;
                for (int index = 0; index < count; ++index) {
                    const auto& tab = tabs_[static_cast<std::size_t>(index)];
                    Rect rect { x, tabBarR_.y, tabWidth, tabBarR_.h };
                    Rect close { x + S(4), tabBarR_.y + (tabBarR_.h - S(18)) / 2, S(18), S(18) };
                    tabRects_.push_back(TabRect { rect, close, tab->id, index });
                    x += tabWidth;
                }
            }
        } else {
            tabOffset_ = 0;
        }

        if (overlay_ != Overlay::NoOverlay)
            layoutOverlay();
        syncEditRect();
        syncActiveBounds();
    }

    void computeFindLayout()
    {
        if (!findVisible_) {
            findEditR_ = Rect();
            findCountR_ = Rect();
            findCaseR_ = Rect();
            findPrevR_ = Rect();
            findNextR_ = Rect();
            findDoneR_ = Rect();
            return;
        }
        int y = findBarR_.y;
        int h = findBarR_.h;
        int labelW = S(40);
        int editW = std::min(S(280), std::max(S(130), width_ / 3));
        findEditR_ = { S(8) + labelW, y + S(3), editW, h - S(6) };
        int right = findEditR_.x + findEditR_.w;
        findCountR_ = { right + S(8), y, S(110), h };
        right += S(8) + S(110) + S(4);
        int by = y + (h - S(22)) / 2;
        findCaseR_ = { right, by, S(28), S(22) };
        findPrevR_ = { findCaseR_.x + S(32), by, S(26), S(22) };
        findNextR_ = { findPrevR_.x + S(28), by, S(26), S(22) };
        int doneW = S(50);
        findDoneR_ = { std::max(findNextR_.x + findNextR_.w + S(8), width_ - S(10) - doneW), by, doneW, S(22) };
    }

    Rect findTextRect() const
    {
        return Rect { findEditR_.x + S(6), findEditR_.y + S(4), std::max(S(10), findEditR_.w - S(12)),
            std::max(S(10), findEditR_.h - S(8)) };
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
        else if (overlay_ == Overlay::TabSearch)
            computeTabSearchLayout();
        else if (overlay_ == Overlay::History)
            computeHistoryLayout();
        else if (overlay_ == Overlay::Bookmarks)
            computeBookmarksLayout();
        else if (overlay_ == Overlay::Downloads)
            computeDownloadsLayout();
        else if (overlay_ == Overlay::Dialog)
            computeDialogLayout();
    }

    static const std::vector<MenuDef>& menuDefs()
    {
        static const std::vector<MenuDef> defs = {
            { MenuNewTab, "New Tab", "Ctrl+T", false },
            { MenuNewPrivateTab, "New Private Tab", "Ctrl+Shift+P", false },
            { MenuReopenTab, "Reopen Closed Tab", "Ctrl+Shift+T", true },
            { MenuSearchTabs, "Search Tabs", "Ctrl+Shift+A", false },
            { MenuDuplicateTab, "Duplicate Tab", "Alt+Shift+D", false },
            { MenuBookmarks, "Bookmarks", "Ctrl+Alt+B", true },
            { MenuDownloads, "Downloads", "Ctrl+Shift+J", false },
            { MenuHistory, "History", "Ctrl+H", false },
            { MenuFind, "Find on Page", "Ctrl+F", true },
            { MenuReader, "Reader", "Ctrl+Shift+R", false },
            { MenuSettings, "Settings", "Ctrl+,", true },
            { MenuQuit, "Quit", "", true },
        };
        return defs;
    }

    void computeMenuLayout()
    {
        int w = S(236);
        int itemHeight = S(28);
        int separatorHeight = S(7);
        int pad = S(4);
        int height = pad * 2;
        for (const MenuDef& def : menuDefs()) {
            if (def.separatorBefore)
                height += separatorHeight;
            height += itemHeight;
        }
        int x = std::max(S(4), std::min(width_ - w - S(4), menuR_.x + menuR_.w - w));
        int y = toolbarR_.y + toolbarR_.h + S(2);
        if (y + height > height_ - S(4))
            y = std::max(S(2), height_ - S(4) - height);
        menuPanelR_ = { x, y, w, height };
        for (Rect& action : menuActionRects_)
            action = Rect();
        menuSeparators_.clear();
        int cursorY = y + pad;
        for (const MenuDef& def : menuDefs()) {
            if (def.separatorBefore) {
                menuSeparators_.push_back(Rect { x + S(10), cursorY + separatorHeight / 2, w - S(20), std::max(1, S(1)) });
                cursorY += separatorHeight;
            }
            menuActionRects_[def.action] = { x + S(4), cursorY + S(1), w - S(8), itemHeight - S(2) };
            cursorY += itemHeight;
        }
    }

    void computeShieldLayout()
    {
        int w = S(320);
        int h = S(332);
        int x = std::max(S(4), std::min(width_ - w - S(4), shieldR_.x + shieldR_.w - w));
        int y = toolbarR_.y + toolbarR_.h + S(2);
        shieldPanelR_ = { x, y, w, h };
        shieldSiteR_ = { x + S(10), y + S(48), w - S(20), S(30) };
        shieldGlobalR_ = { x + S(10), y + S(82), w - S(20), S(30) };
        shieldUpdateR_ = { x + S(10), y + h - S(78), w - S(20), S(30) };
        shieldSettingsR_ = { x + S(10), y + h - S(42), w - S(20), S(30) };
    }

    void computeTabSearchLayout()
    {
        int w = std::min(S(560), std::max(S(320), width_ - S(24)));
        int h = std::min(S(460), std::max(S(260), height_ - S(24)));
        int x = (width_ - w) / 2;
        int y = std::max(S(8), (height_ - h) / 2);
        tabSearchPanelR_ = { x, y, w, h };
        tabSearchEditR_ = { x + S(14), y + S(44), w - S(28), S(28) };
        tabSearchListR_ = { x + S(10), y + S(80), w - S(20), std::max(S(40), h - S(80) - S(50)) };
        tabSearchDoneR_ = { x + w - S(12) - S(80), y + h - S(40), S(80), S(28) };
    }

    void computeBookmarksLayout()
    {
        int w = std::min(S(660), std::max(S(320), width_ - S(24)));
        int h = std::min(S(520), std::max(S(280), height_ - S(24)));
        int x = (width_ - w) / 2;
        int y = std::max(S(8), (height_ - h) / 2);
        bookmarksPanelR_ = { x, y, w, h };
        bookmarksListR_ = { x + S(10), y + S(44), w - S(20), h - S(44) - S(52) };
        bookmarksAddR_ = { x + S(12), y + h - S(42), S(150), S(30) };
        bookmarksDoneR_ = { x + w - S(12) - S(90), y + h - S(42), S(90), S(30) };
        bookmarksRowHeight_ = S(44);
    }

    void computeDownloadsLayout()
    {
        int w = std::min(S(660), std::max(S(320), width_ - S(24)));
        int h = std::min(S(520), std::max(S(280), height_ - S(24)));
        int x = (width_ - w) / 2;
        int y = std::max(S(8), (height_ - h) / 2);
        downloadsPanelR_ = { x, y, w, h };
        downloadsListR_ = { x + S(10), y + S(44), w - S(20), h - S(44) - S(52) };
        int by = y + h - S(42);
        downloadsFolderR_ = { x + S(12), by, S(110), S(30) };
        downloadsClearR_ = { downloadsFolderR_.x + downloadsFolderR_.w + S(6), by, S(100), S(30) };
        downloadsDoneR_ = { x + w - S(10) - S(70), by, S(70), S(30) };
        downloadsRowHeight_ = S(50);
    }

    void computeHistoryLayout()
    {
        int w = std::min(S(690), std::max(S(320), width_ - S(24)));
        int h = std::min(S(520), std::max(S(280), height_ - S(24)));
        int x = (width_ - w) / 2;
        int y = std::max(S(8), (height_ - h) / 2);
        historyPanelR_ = { x, y, w, h };
        historySearchR_ = { x + S(12), y + S(42), w - S(24), S(28) };
        historyListR_ = { x + S(10), y + S(78), w - S(20), h - S(78) - S(52) };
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

    bool addressBookmarkable() const
    {
        Tab* tab = activeTab();
        return tab && (isHttpUrl(tab->url) || isHttpsUrl(tab->url));
    }

    bool addressReaderVisible() const
    {
        Tab* tab = activeTab();
        return tab && (tab->readerAvailable || tab->readerOpen);
    }

    Rect addressSecurityRect() const { return Rect { addressR_.x + addressR_.w - S(22), addressR_.y, S(18), addressR_.h }; }
    Rect addressStarRect() const { return Rect { addressR_.x + addressR_.w - S(42), addressR_.y, S(18), addressR_.h }; }
    Rect addressReaderRect() const { return Rect { addressR_.x + addressR_.w - S(64), addressR_.y, S(20), addressR_.h }; }

    Rect addressEditRect() const
    {
        int left = addressR_.x + S(24);
        int right = addressR_.x + addressR_.w - S(24);
        if (addressBookmarkable())
            right -= S(20);
        if (addressReaderVisible())
            right -= S(22);
        return Rect { left, addressR_.y + S(5), std::max(S(10), right - left), std::max(S(10), addressR_.h - S(10)) };
    }

    Rect searchEditRect() const
    {
        int left = searchR_.x + S(24);
        int right = searchR_.x + searchR_.w - S(8);
        return Rect { left, searchR_.y + S(5), std::max(S(10), right - left), std::max(S(10), searchR_.h - S(10)) };
    }

    Rect tabSearchEditRect() const
    {
        return Rect { tabSearchEditR_.x + S(7), tabSearchEditR_.y + S(4), std::max(S(10), tabSearchEditR_.w - S(14)),
            std::max(S(10), tabSearchEditR_.h - S(8)) };
    }

    Rect historySearchEditRect() const
    {
        return Rect { historySearchR_.x + S(7), historySearchR_.y + S(4), std::max(S(10), historySearchR_.w - S(14)),
            std::max(S(10), historySearchR_.h - S(8)) };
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
        case EditMode::Find: r = findTextRect(); break;
        case EditMode::TabSearch: r = tabSearchEditRect(); break;
        case EditMode::HistorySearch: r = historySearchEditRect(); break;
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
        if (editMode_ == EditMode::Find && edit_)
            findQuery_ = util::trim(readEditText());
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
        if (editMode_ == EditMode::TabSearch) {
            if (vk == VK_RETURN) {
                if (!tabSearchIndices_.empty()) {
                    int selected = hoverKey_ - HoverTabSearchRowBase;
                    if (selected < 0 || selected >= static_cast<int>(tabSearchIndices_.size()))
                        selected = 0;
                    activateTabSearchResult(selected);
                }
                return 0;
            }
            if (vk == VK_ESCAPE) {
                closeOverlay();
                return 0;
            }
            if (vk == VK_DOWN || vk == VK_UP) {
                int count = static_cast<int>(tabSearchIndices_.size());
                if (count > 0) {
                    int current = hoverKey_ - HoverTabSearchRowBase;
                    if (current < 0 || current >= count)
                        current = vk == VK_DOWN ? -1 : count;
                    int next = vk == VK_DOWN ? current + 1 : current - 1;
                    next = std::max(0, std::min(count - 1, next));
                    hoverKey_ = HoverTabSearchRowBase + next;
                    computeTabSearchLayout();
                    int visibleRows = std::max(1, tabSearchListR_.h / std::max(1, S(30)));
                    if (next < tabSearchScroll_)
                        tabSearchScroll_ = next;
                    if (next >= tabSearchScroll_ + visibleRows)
                        tabSearchScroll_ = next - visibleRows + 1;
                    invalidate();
                }
                return 0;
            }
            if (tryEditBrowserShortcut(vk))
                return 0;
            return DefSubclassProc(hwnd, WM_KEYDOWN, vk, lParam);
        }
        if (editMode_ == EditMode::HistorySearch) {
            if (vk == VK_ESCAPE) {
                closeOverlay();
                return 0;
            }
            if (vk == VK_DOWN) {
                handleHistoryScroll(1);
                return 0;
            }
            if (vk == VK_UP) {
                handleHistoryScroll(-1);
                return 0;
            }
            if (tryEditBrowserShortcut(vk))
                return 0;
            return DefSubclassProc(hwnd, WM_KEYDOWN, vk, lParam);
        }
        if (editMode_ == EditMode::Find) {
            bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            if (vk == VK_RETURN || vk == VK_F3) {
                findStep(shift ? false : true, false);
                return 0;
            }
            if (vk == VK_ESCAPE) {
                closeFindBar();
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
            if (shield_.settings.httpsOnly && !isStartPageUrl(target)) {
                std::string upgraded = upgradeToHttps(target);
                if (!upgraded.empty())
                    target = upgraded;
            }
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
            tab->hoverLink.clear();
            tab->readerAvailable = false;
            tab->readerOpen = false;
            hideBanner();
            if (isActive(tab)) {
                if (findVisible_) {
                    findCount_ = 0;
                    findIndex_ = -1;
                    findStatus_.clear();
                }
                updateChrome();
            }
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
            else if (tabBarR_.valid())
                invalidateRect(tabBarR_);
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
            if (ok) {
                checkReaderAvailability(tabId);
                if (isActive(tab) && findVisible_ && !findQuery_.empty())
                    runFind(findQuery_, true, findCase_);
            }
            if (isActive(tab))
                updateChrome();
        };
        cb.onHoverLink = [this, tabId](const std::string& link) {
            if (closing_)
                return;
            Tab* tab = findTab(tabId);
            if (!tab || tab->hoverLink == link)
                return;
            tab->hoverLink = link;
            if (isActive(tab) && statusBarR_.valid())
                invalidateRect(statusBarR_);
        };
        cb.onFaviconChanged = [this, tabId](const std::string& path) {
            if (closing_ || path.empty())
                return;
            Tab* tab = findTab(tabId);
            if (!tab)
                return;
            invalidateFavicon(path);
            tab->faviconPath = path;
            if (isActive(tab))
                invalidate();
            else if (tabBarR_.valid())
                invalidateRect(tabBarR_);
        };
        cb.onNewTabRequested = [this](const std::string& url, bool, bool) {
            if (closing_ || url.empty() || url == "about:blank" || !sdlWindow_)
                return;
            auto* pending = new PendingOpen { url, false, false };
            if (!pushSdlUserEvent(kSdlEventOpenUrl, pending, nullptr))
                delete pending;
        };
        cb.onPopupBlocked = [this](const std::string& url) {
            if (closing_)
                return;
            showBanner("Popup blocked: " + url, false, 2500);
        };
        cb.onNavigationPolicy = [this, tabId](const std::string& url, bool isMainFrame, bool) -> bool {
            if (util::startsWith(url, "safari-start://")) {
                handleStartPageLink(url);
                return false;
            }
            if (isMainFrame && shield_.settings.httpsOnly) {
                std::string upgraded = upgradeToHttps(url);
                if (!upgraded.empty()) {
                    scheduleAction("https:" + upgraded);
                    return false;
                }
            }
            if (isMainFrame) {
                Tab* tab = findTab(tabId);
                if (tab && tab->engine)
                    tab->engine->setDocumentStartScript(scriptForHostCached(hostFromUrl(url)));
            }
            return true;
        };
        cb.onDownloadRequested = [this, tabId](const std::string& url, const std::string& suggestedFilename, const std::string& mime) -> std::string {
            if (closing_)
                return std::string();
            if (Tab* tab = findTab(tabId))
                tab->downloading = true;
            std::string dir = shield_.settings.downloadDirectory.empty() ? paths_.downloadsDir : shield_.settings.downloadDirectory;
            util::ensureDir(dir);
            std::string fileName = sanitizeFileName(suggestedFilename);
            std::string target = uniqueDownloadPath(dir, fileName);
            downloads_.begin(url, fileName, target, -1, mime);
            showBanner("Downloading " + fileName + u8"\u2026", false, 0);
            if (overlay_ == Overlay::Downloads)
                invalidate();
            return target;
        };
        cb.onDownloadProgress = [this, tabId](const std::string& url, const std::string& path, long long received, long long total, bool finished, bool ok,
                                    const std::string& error) {
            if (closing_)
                return;
            DownloadItem* item = downloads_.findByPath(path);
            if (!item && !url.empty())
                item = downloads_.findByUrl(url, false);
            if (item) {
                if (finished)
                    downloads_.finish(item->id, ok, error);
                else {
                    downloads_.updateProgress(item->id, received, total);
                    downloads_.save();
                }
            }
            if (overlay_ == Overlay::Downloads)
                invalidate();
            if (!finished)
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
                if (sdlWindow_) {
                    killUiTimer(kTimerCrash);
                    crashTabId_ = tabId;
                    setUiTimer(kTimerCrash, 800);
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
        tab.hoverLink.clear();
        tab.readerAvailable = false;
        tab.readerOpen = false;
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
        ULONGLONG idleLimit = pressure ? kSleepPressureIdleMs : (unloadLowHardware_ ? kSleepIdleLowEndMs : kSleepIdleNormalMs);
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
        else {
            tab.engine->setDocumentStartScript(scriptForHostCached(hostFromUrl(target)));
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
        tab.engine->setDocumentStartScript("");
        page_scripts::StartPageData data;
        data.privateMode = tab.privateMode;
        data.searchEngine = shield_.settings.searchEngine;
        data.platform = "windows";
        data.lean = true;
        if (!tab.privateMode)
            data.topSites = history_.topSites(lowEnd_ ? 6 : 12);
        if (!tab.privateMode && shield_.settings.bookmarksBarVisible)
            data.bookmarksBar = bookmarks_.bookmarksIn(BookmarkStore::kBookmarksBarId);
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
        if (shield_.settings.httpsOnly) {
            std::string upgraded = upgradeToHttps(target);
            if (!upgraded.empty())
                target = upgraded;
        }
        tab.pendingUrl = target;
        tab.url = target;
        tab.title = hostFromUrl(target);
        tab.loading = true;
        tab.progress = 0.1;
        hideBanner();
        if (tab.engine) {
            tab.engine->setDocumentStartScript(scriptForHostCached(hostFromUrl(target)));
            tab.engine->loadUrl(target);
        } else if (isActive(&tab)) {
            activateEngine(tab);
        }
        if (isActive(&tab))
            updateChrome();
    }

    void selectTab(int index)
    {
        if (closing_ || index < 0 || index >= static_cast<int>(tabs_.size()))
            return;
        int previousIndex = activeIndex_;
        if (previousIndex != index && findVisible_) {
            if (Tab* previous = activeTab()) {
                if (previous->engine && !isStartPageUrl(previous->url))
                    previous->engine->evaluateJavaScript(page_scripts::findClearJs(), nullptr);
            }
            if (editMode_ == EditMode::Find)
                hideEdit();
            resetFindState();
        }
        hideEdit();
        ULONGLONG now = GetTickCount64();
        if (Tab* previous = activeTab()) {
            previous->lastActiveMs = now;
            previous->hoverLink.clear();
        }
        activeIndex_ = index;
        Tab* tab = tabs_[static_cast<std::size_t>(index)].get();
        tab->lastActiveMs = now;
        ensureActiveTabVisible();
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
            if (!isStartPageUrl(tab->url))
                tab->engine->setDocumentStartScript(scriptForHostCached(hostFromUrl(tab->url)));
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
        pushClosedTab(*owned);
        if (wasActive && findVisible_) {
            resetFindState();
            hideEdit();
        }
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
        } else {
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
        if (sdlWindow_)
            pushSdlUserEvent(kSdlEventCloseTab, reinterpret_cast<void*>(static_cast<intptr_t>(id)), nullptr);
    }

    void scheduleOpenUrl(const std::string& url, bool privateMode, bool focusAddress)
    {
        if (!sdlWindow_)
            return;
        auto* pending = new PendingOpen { url, privateMode, focusAddress };
        if (!pushSdlUserEvent(kSdlEventOpenUrl, pending, nullptr))
            delete pending;
    }

    void scheduleAction(const std::string& action)
    {
        if (!sdlWindow_)
            return;
        auto* copy = new std::string(action);
        if (!pushSdlUserEvent(kSdlEventAction, copy, nullptr))
            delete copy;
    }

    void performAction(const std::string& action)
    {
        if (util::startsWith(action, "https:")) {
            if (Tab* tab = activeTab())
                navigateTab(*tab, action.substr(6));
        } else if (action == "settings")
            openSettingsWindow();
        else if (action == "history")
            openOverlay(Overlay::History);
        else if (action == "bookmarks")
            openOverlay(Overlay::Bookmarks);
        else if (action == "downloads")
            openOverlay(Overlay::Downloads);
        else if (action == "find")
            openFindBar();
        else if (action == "reader")
            toggleReader();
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
        else if (target == "bookmarks")
            scheduleAction("bookmarks");
        else if (target == "downloads")
            scheduleAction("downloads");
    }

    // ---- tab strip scrolling ----------------------------------------------------------------------

    void ensureActiveTabVisible()
    {
        int count = static_cast<int>(tabs_.size());
        if (count <= 1 || activeIndex_ < 0)
            return;
        int fullAvailable = std::max(S(40), width_ - S(16));
        if (count * S(96) <= fullAvailable)
            return;
        int tabArea = std::max(S(40), fullAvailable - S(48));
        int visibleCount = std::max(1, tabArea / S(132));
        if (activeIndex_ < tabOffset_)
            tabOffset_ = activeIndex_;
        if (activeIndex_ >= tabOffset_ + visibleCount)
            tabOffset_ = activeIndex_ - visibleCount + 1;
        tabOffset_ = std::max(0, tabOffset_);
    }

    void scrollTabs(int delta)
    {
        int count = static_cast<int>(tabs_.size());
        if (count <= 1 || !tabBarR_.valid())
            return;
        int fullAvailable = std::max(S(40), width_ - S(16));
        if (count * S(96) <= fullAvailable)
            return;
        int tabArea = std::max(S(40), fullAvailable - S(48));
        int visibleCount = std::max(1, tabArea / S(132));
        int next = std::max(0, std::min(std::max(0, count - visibleCount), tabOffset_ + delta));
        if (next != tabOffset_) {
            tabOffset_ = next;
            layout();
            invalidate();
        }
    }

    // ---- Find on Page ---------------------------------------------------------------------------

    std::string currentFindText() const
    {
        if (editMode_ == EditMode::Find && edit_)
            return util::trim(readEditText());
        return findQuery_;
    }

    void resetFindState()
    {
        findVisible_ = false;
        findQuery_.clear();
        findCount_ = 0;
        findIndex_ = -1;
        findStatus_.clear();
        findCase_ = false;
    }

    void openFindBar()
    {
        if (closing_ || overlay_ == Overlay::Dialog)
            return;
        if (overlay_ != Overlay::NoOverlay)
            closeOverlay();
        if (editMode_ != EditMode::None && editMode_ != EditMode::Find)
            hideEdit();
        findVisible_ = true;
        focus_ = Focus::Find;
        layout();
        if (Tab* tab = activeTab()) {
            if (tab->engine)
                tab->engine->releaseFocus();
        }
        showEdit(EditMode::Find, findQuery_, findTextRect(), true);
        invalidate();
    }

    void closeFindBar()
    {
        if (!findVisible_ && editMode_ != EditMode::Find)
            return;
        if (Tab* tab = activeTab()) {
            if (tab->engine && !isStartPageUrl(tab->url))
                tab->engine->evaluateJavaScript(page_scripts::findClearJs(), nullptr);
        }
        hideEdit();
        resetFindState();
        focus_ = Focus::Web;
        layout();
        if (Tab* tab = activeTab()) {
            if (tab->engine)
                tab->engine->setFocus();
        }
        invalidate();
    }

    void runFind(const std::string& text, bool forward, bool matchCase)
    {
        if (closing_)
            return;
        findQuery_ = util::trim(text);
        findCase_ = matchCase;
        Tab* tab = activeTab();
        if (findQuery_.empty()) {
            findCount_ = 0;
            findIndex_ = -1;
            findStatus_.clear();
            if (tab && tab->engine)
                tab->engine->evaluateJavaScript(page_scripts::findClearJs(), nullptr);
            invalidateRect(findBarR_);
            return;
        }
        if (!tab || !tab->engine || isStartPageUrl(tab->url)) {
            findCount_ = 0;
            findIndex_ = -1;
            findStatus_ = "Not available";
            invalidateRect(findBarR_);
            return;
        }
        int tabId = tab->id;
        std::string query = findQuery_;
        findStatus_.clear();
        std::string script = page_scripts::findInstallJs() + "\n" + page_scripts::findSearchJs(query, forward, matchCase);
        tab->engine->evaluateJavaScript(script, [this, tabId, query, matchCase](const std::string& value, const std::string& error) {
            if (closing_)
                return;
            Tab* tab = findTab(tabId);
            if (!tab || !findVisible_ || findQuery_ != query || findCase_ != matchCase)
                return;
            if (!error.empty()) {
                findCount_ = 0;
                findIndex_ = -1;
                findStatus_ = "Not available";
            } else {
                page_scripts::FindResult result = page_scripts::parseFindResult(value);
                findCount_ = result.valid ? result.count : 0;
                findIndex_ = result.valid ? result.index : -1;
                if (!result.valid)
                    findStatus_ = "Not available";
                else if (result.count <= 0)
                    findStatus_ = "Not found";
                else
                    findStatus_.clear();
            }
            invalidateRect(findBarR_);
        });
        invalidateRect(findBarR_);
    }

    void findStep(bool forward, bool fromShortcut)
    {
        if (!findVisible_) {
            if (!fromShortcut)
                return;
            openFindBar();
            if (findQuery_.empty())
                return;
        }
        std::string text = currentFindText();
        if (text.empty()) {
            openFindBar();
            return;
        }
        runFind(text, forward, findCase_);
    }

    void toggleFindCase()
    {
        if (editMode_ == EditMode::Find)
            findQuery_ = currentFindText();
        findCase_ = !findCase_;
        if (!findQuery_.empty())
            runFind(findQuery_, true, findCase_);
        else
            invalidateRect(findBarR_);
    }

    // ---- Reader mode ----------------------------------------------------------------------------

    void checkReaderAvailability(int tabId)
    {
        Tab* tab = findTab(tabId);
        if (!tab || !tab->engine || !(isHttpUrl(tab->url) || isHttpsUrl(tab->url)))
            return;
        std::string checkedUrl = tab->url;
        std::string script = page_scripts::readerInstallJs() + "\n" + page_scripts::readerCheckJs();
        tab->engine->evaluateJavaScript(script, [this, tabId, checkedUrl](const std::string& value, const std::string& error) {
            if (closing_)
                return;
            Tab* tab = findTab(tabId);
            if (!tab || tab->url != checkedUrl)
                return;
            bool available = error.empty() && page_scripts::parseReaderAvailable(value);
            if (tab->readerAvailable == available && (available || !tab->readerOpen))
                return;
            tab->readerAvailable = available;
            if (!available)
                tab->readerOpen = false;
            if (isActive(tab)) {
                layout();
                invalidate();
            }
        });
    }

    void toggleReader()
    {
        if (closing_ || overlay_ == Overlay::Dialog)
            return;
        Tab* tab = activeTab();
        if (!tab || !tab->engine || isStartPageUrl(tab->url))
            return;
        if (!tab->readerOpen && !tab->readerAvailable) {
            showBanner("Reader is not available on this page.", false, 2500);
            return;
        }
        int tabId = tab->id;
        std::string openCall = page_scripts::readerOpenJs(shield_.settings.readerTheme, shield_.settings.readerFontSize);
        if (!openCall.empty() && openCall.back() == ';')
            openCall.pop_back();
        // Toggle from the page's real state so an in-page Done/Escape close stays in sync.
        std::string script = page_scripts::readerInstallJs() + "\n"
            + "(function(){ var r = window.__safariReader;"
              " if (!r) return JSON.stringify({ ok: false, open: false, reason: \"Reader is not available\" });"
              " if (r.isOpen && r.isOpen() === \"true\") { r.close(); return JSON.stringify({ ok: true, open: false }); }"
              " var result = JSON.parse(" + openCall + ");"
              " result.open = !!result.ok; return JSON.stringify(result); })()";
        tab->engine->evaluateJavaScript(script, [this, tabId](const std::string& value, const std::string& error) {
            if (closing_)
                return;
            Tab* tab = findTab(tabId);
            if (!tab)
                return;
            if (!error.empty()) {
                showBanner("Reader could not open: " + error, true, 3000);
                if (isActive(tab))
                    invalidate();
                return;
            }
            std::string parseError;
            Json parsed = Json::parse(value, &parseError);
            if (parsed.isString()) {
                parseError.clear();
                parsed = Json::parse(parsed.asString(), &parseError);
            }
            if (!parseError.empty() || !parsed.isObject()) {
                showBanner("Reader could not open.", true, 3000);
                if (isActive(tab))
                    invalidate();
                return;
            }
            tab->readerOpen = parsed.getBool("open", false);
            if (!parsed.getBool("ok", false)) {
                std::string reason = parsed.getString("reason", "No article found on this page");
                showBanner("Reader could not open: " + reason, false, 3000);
            }
            if (isActive(tab))
                invalidate();
        });
        invalidate();
    }

    // ---- Bookmarks ------------------------------------------------------------------------------

    void refreshBookmarkEntries()
    {
        bookmarkEntries_ = bookmarks_.bookmarks();
        std::sort(bookmarkEntries_.begin(), bookmarkEntries_.end(), [](const Bookmark& a, const Bookmark& b) {
            if (a.addedAt != b.addedAt)
                return a.addedAt > b.addedAt;
            return a.position < b.position;
        });
        int visibleRows = std::max(1, bookmarksListR_.h / std::max(1, bookmarksRowHeight_));
        int maxScroll = std::max(0, static_cast<int>(bookmarkEntries_.size()) - visibleRows);
        bookmarkScroll_ = std::max(0, std::min(maxScroll, bookmarkScroll_));
    }

    void toggleBookmark()
    {
        if (closing_ || overlay_ == Overlay::Dialog)
            return;
        Tab* tab = activeTab();
        if (!tab || !(isHttpUrl(tab->url) || isHttpsUrl(tab->url))) {
            showBanner("This page cannot be bookmarked.", false, 2500);
            return;
        }
        const Bookmark* existing = bookmarks_.findByUrl(tab->url);
        if (existing) {
            bookmarks_.removeBookmark(existing->id);
            showBanner("Bookmark removed.", false, 2200);
        } else {
            bookmarks_.addBookmark(tab->url, tab->title.empty() ? hostFromUrl(tab->url) : tab->title, BookmarkStore::kBookmarksBarId);
            showBanner("Bookmark added.", false, 2200);
        }
        refreshBookmarkEntries();
        invalidate();
    }

    void removeBookmarkById(const std::string& id)
    {
        if (!bookmarks_.removeBookmark(id))
            return;
        computeBookmarksLayout();
        refreshBookmarkEntries();
        invalidate();
    }

    void handleBookmarkScroll(int delta)
    {
        computeBookmarksLayout();
        int visibleRows = std::max(1, bookmarksListR_.h / std::max(1, bookmarksRowHeight_));
        int maxScroll = std::max(0, static_cast<int>(bookmarkEntries_.size()) - visibleRows);
        bookmarkScroll_ = std::max(0, std::min(maxScroll, bookmarkScroll_ + delta));
        invalidate();
    }

    // ---- Downloads ------------------------------------------------------------------------------

    void handleDownloadScroll(int delta)
    {
        computeDownloadsLayout();
        int visibleRows = std::max(1, downloadsListR_.h / std::max(1, downloadsRowHeight_));
        int maxScroll = std::max(0, static_cast<int>(downloads_.items().size()) - visibleRows);
        downloadScroll_ = std::max(0, std::min(maxScroll, downloadScroll_ + delta));
        invalidate();
    }

    void openDownloadsFolder()
    {
        std::string dir = shield_.settings.downloadDirectory.empty() ? paths_.downloadsDir : shield_.settings.downloadDirectory;
        util::ensureDir(dir);
        std::wstring params = L"\"" + widen(dir) + L"\"";
        ShellExecuteW(hwnd_, L"open", L"explorer.exe", params.c_str(), nullptr, SW_SHOWNORMAL);
    }

    void showDownloadInFolder(const DownloadItem& item)
    {
        if (item.path.empty())
            return;
        std::wstring params;
        if (util::fileExists(item.path)) {
            params = L"/select,\"" + widen(item.path) + L"\"";
        } else {
            std::string dir = util::dirName(item.path);
            if (dir.empty() || !util::fileExists(dir)) {
                showBanner("The downloaded file is no longer there.", false, 2500);
                return;
            }
            params = L"\"" + widen(dir) + L"\"";
        }
        ShellExecuteW(hwnd_, L"open", L"explorer.exe", params.c_str(), nullptr, SW_SHOWNORMAL);
    }

    // ---- recently closed tabs -------------------------------------------------------------------

    void pushClosedTab(const Tab& tab)
    {
        if (tab.privateMode)
            return;
        std::string url = tab.pendingUrl.empty() ? tab.url : tab.pendingUrl;
        if (url.empty() || url == "about:blank")
            url = tab.url;
        if (url.empty() || url == "about:blank")
            return;
        closedTabs_.push_back(ClosedTab { url, tab.title });
        if (closedTabs_.size() > 20)
            closedTabs_.erase(closedTabs_.begin());
    }

    void reopenClosedTab()
    {
        if (closing_)
            return;
        if (closedTabs_.empty()) {
            showBanner("No closed tabs to reopen.", false, 2000);
            return;
        }
        ClosedTab entry = closedTabs_.back();
        closedTabs_.pop_back();
        if (overlay_ != Overlay::NoOverlay && overlay_ != Overlay::Dialog)
            closeOverlay();
        createTab(entry.url, false, true, false);
        focusWeb();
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
        paint();
        if (settingsWindow_)
            settingsWindow_->renderIfNeeded();

        while (!dialog_.finished && sdlWindow_) {
            SDL_Event event;
            if (!SDL_WaitEventTimeout(&event, 100)) {
                paint();
                if (settingsWindow_)
                    settingsWindow_->renderIfNeeded();
                continue;
            }
            dispatchSdlEvent(event);
            while (!dialog_.finished && sdlWindow_ && SDL_PollEvent(&event))
                dispatchSdlEvent(event);
            paint();
            if (settingsWindow_)
                settingsWindow_->renderIfNeeded();
        }
        accepted = dialog_.accepted;
        response = dialog_.field && dialog_.accepted ? dialog_.text : std::string();
        hideEdit();
        bool shutdown = pendingShutdown_;
        dialog_.active = false;
        dialog_.finished = false;
        overlay_ = Overlay::NoOverlay;
        focus_ = Focus::Web;
        if (!shutdown && !closing_ && sdlWindow_) {
            setEngineShown(true);
            Tab* tab = activeTab();
            if (tab && tab->engine)
                tab->engine->setFocus();
            invalidate();
        }
        if (shutdown && sdlWindow_)
            pushSdlUserEvent(kSdlEventShutdown, nullptr, nullptr);
        paint();
        if (settingsWindow_)
            settingsWindow_->renderIfNeeded();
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
        addressText_ = currentAddressText();
        if (hwnd_)
            invalidate();
    }

    void applyRulesToTabs(bool reloadActiveTab)
    {
        if (closing_)
            return;
        scriptCache_.clear();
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
        std::shared_ptr<std::atomic<bool>> alive = alive_;
        shield_.updateLists([alive](bool ok, const std::string& summary) {
            if (!alive || !alive->load())
                return;
            auto* copy = new std::string(summary);
            if (!pushSdlUserEvent(kSdlEventFilterDone, copy, ok ? reinterpret_cast<void*>(1) : nullptr))
                delete copy;
        });
    }

    void toggleSetting(ToggleSetting which)
    {
        if (which != ToggleSetting::Shield)
            return;
        shield_.settings.enableContentBlocker = !shield_.settings.enableContentBlocker;
        shield_.saveSettings();
        applyRulesToTabs(true);
        invalidate();
    }

    std::string scriptForHostCached(const std::string& host)
    {
        if (host.empty() || !shield_.settings.enableContentBlocker || !shield_.settings.enableCosmeticFiltering)
            return std::string();
        std::string key = host + "|" + (shield_.settings.enableContentBlocker ? "1" : "0") + (shield_.settings.enableCosmeticFiltering ? "1" : "0");
        auto it = scriptCache_.find(key);
        if (it != scriptCache_.end())
            return it->second;
        std::string script = shield_.scriptForHost(host);
        if (scriptCache_.size() >= 96)
            scriptCache_.clear();
        scriptCache_[key] = script;
        return script;
    }

    // HTTPS-Only mode: returns the https:// form of an http:// URL, or an empty string when
    // the URL is already HTTPS or points to a local address.
    std::string upgradeToHttps(const std::string& url) const
    {
        if (url.rfind("http://", 0) != 0)
            return std::string();
        std::string host = util::toLower(hostFromUrl(url));
        bool localSuffix = host.size() > 6 && host.compare(host.size() - 6, 6, ".local") == 0;
        if (host.empty() || host == "localhost" || host == "::1" || host == "[::1]" || localSuffix
            || util::startsWith(host, "127.") || util::startsWith(host, "10.") || util::startsWith(host, "192.168."))
            return std::string();
        if (util::startsWith(host, "172.")) {
            int second = std::atoi(host.c_str() + 4);
            if (second >= 16 && second <= 31)
                return std::string();
        }
        if (host.find('.') == std::string::npos)
            return std::string();
        return "https://" + url.substr(7);
    }

    void unloadBackgroundTabsNow()
    {
        bool changed = false;
        for (auto& tab : tabs_) {
            if (!tab->engine || isActive(tab.get()) || tab->loading || tab->downloading || tab->id == crashTabId_)
                continue;
            suspendTab(*tab);
            if (tab->suspended)
                changed = true;
        }
        if (changed)
            invalidate();
        showBanner(changed ? "Background tabs unloaded." : "No background tabs to unload.", false, 2500);
    }

    void openSettingsWindow(const std::string& section = std::string())
    {
        if (closing_ || !hwnd_)
            return;
        if (!settingsWindow_) {
            gwb::SettingsWindow::Callbacks cb;
            cb.onApplySettings = [this]() { applySettingsToTabs(); };
            cb.onShieldReload = [this]() {
                shield_.loadRules(true);
                scriptCache_.clear();
                applyRulesToTabs(true);
                if (settingsWindow_)
                    settingsWindow_->notifyChanged();
            };
            cb.onClearHistory = [this]() { clearHistoryNow(); };
            cb.onUnloadTabs = [this]() { unloadBackgroundTabsNow(); };
            cb.onUpdateLists = [this]() { updateFilterLists(); };
            cb.currentHost = [this]() {
                Tab* tab = activeTab();
                return tab ? hostFromUrl(tab->url) : std::string();
            };
            settingsWindow_ = std::make_unique<gwb::SettingsWindow>(shield_, cb);
            settingsWindow_->create(hwnd_);
        }
        if (overlay_ != Overlay::NoOverlay && overlay_ != Overlay::Dialog)
            closeOverlay();
        focus_ = Focus::Web;
        if (settingsWindow_)
            settingsWindow_->show(section);
    }

    void duplicateActiveTab()
    {
        Tab* tab = activeTab();
        if (!tab)
            return;
        std::string url = tab->url;
        bool privateMode = tab->privateMode;
        if (overlay_ != Overlay::NoOverlay && overlay_ != Overlay::Dialog)
            closeOverlay();
        createTab(url, privateMode, true, false);
        focusWeb();
    }

    // ---- Tab Search -------------------------------------------------------------------------------

    void refreshTabSearch()
    {
        std::string query = editMode_ == EditMode::TabSearch && edit_ ? util::toLower(util::trim(readEditText())) : util::toLower(util::trim(tabSearchQuery_));
        tabSearchIndices_.clear();
        tabSearchScroll_ = 0;
        for (std::size_t i = 0; i < tabs_.size(); ++i) {
            const Tab& tab = *tabs_[i];
            std::string haystack = util::toLower(tab.title + " " + tab.url + " " + hostFromUrl(tab.url));
            if (query.empty() || haystack.find(query) != std::string::npos)
                tabSearchIndices_.push_back(static_cast<int>(i));
        }
        computeTabSearchLayout();
        invalidate();
    }

    void openTabSearch()
    {
        if (closing_ || overlay_ == Overlay::Dialog)
            return;
        hideEdit();
        if (overlay_ != Overlay::NoOverlay)
            closeOverlay();
        if (findVisible_) {
            if (Tab* tab = activeTab()) {
                if (tab->engine && !isStartPageUrl(tab->url))
                    tab->engine->evaluateJavaScript(page_scripts::findClearJs(), nullptr);
            }
            resetFindState();
        }
        overlay_ = Overlay::TabSearch;
        focus_ = Focus::TabSearch;
        tabSearchQuery_.clear();
        hoverKey_ = HoverNone;
        setEngineShown(false);
        layout();
        computeTabSearchLayout();
        refreshTabSearch();
        showEdit(EditMode::TabSearch, "", tabSearchEditRect(), true);
        invalidate();
    }

    void activateTabSearchResult(int row)
    {
        if (row < 0 || row >= static_cast<int>(tabSearchIndices_.size()))
            return;
        int tabIndex = tabSearchIndices_[static_cast<std::size_t>(row)];
        closeOverlay();
        selectTab(tabIndex);
    }

    void afterEditChanged()
    {
        if (editMode_ == EditMode::TabSearch)
            refreshTabSearch();
        else if (editMode_ == EditMode::HistorySearch)
            refreshHistoryFromEdit();
    }

    void refreshHistoryFromEdit()
    {
        std::string query = edit_ ? util::toLower(util::trim(readEditText())) : std::string();
        historyQuery_ = query;
        historyEntries_.clear();
        for (const HistoryEntry& entry : historyAll_) {
            if (query.empty() || util::toLower(entry.title + " " + entry.url).find(query) != std::string::npos)
                historyEntries_.push_back(entry);
        }
        historyScroll_ = 0;
        computeHistoryLayout();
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
        hideEdit();
        if (findVisible_) {
            if (Tab* tab = activeTab()) {
                if (tab->engine && !isStartPageUrl(tab->url))
                    tab->engine->evaluateJavaScript(page_scripts::findClearJs(), nullptr);
            }
            resetFindState();
        }
        bool historySearchFocus = false;
        if (overlay == Overlay::History) {
            historyAll_ = history_.recent(200);
            historyEntries_ = historyAll_;
            historyQuery_.clear();
            historyScroll_ = 0;
            historySearchFocus = true;
        } else if (overlay == Overlay::Bookmarks) {
            computeBookmarksLayout();
            bookmarkScroll_ = 0;
            refreshBookmarkEntries();
        } else if (overlay == Overlay::Downloads) {
            computeDownloadsLayout();
            downloadScroll_ = 0;
        }
        hoverKey_ = HoverNone;
        overlay_ = overlay;
        focus_ = Focus::Web;
        setEngineShown(false);
        layout();
        SetFocus(hwnd_);
        if (historySearchFocus) {
            focus_ = Focus::HistorySearch;
            showEdit(EditMode::HistorySearch, "", historySearchEditRect(), true);
        }
        invalidate();
    }

    void closeOverlay()
    {
        if (overlay_ == Overlay::Dialog)
            return;
        if (overlay_ != Overlay::NoOverlay)
            hideEdit();
        hoverKey_ = HoverNone;
        overlay_ = Overlay::NoOverlay;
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
        if (editMode_ == EditMode::Find)
            findQuery_ = currentFindText();
        overlay_ = Overlay::NoOverlay;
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
        if (editMode_ == EditMode::Find)
            findQuery_ = currentFindText();
        overlay_ = Overlay::NoOverlay;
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
        if (editMode_ != EditMode::None)
            hideEdit();
        overlay_ = Overlay::NoOverlay;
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
            if (sdlWindow_)
                SDL_SetWindowTitle(sdlWindow_, "GWB");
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
        if (sdlWindow_)
            SDL_SetWindowTitle(sdlWindow_, windowTitle.c_str());
        layout();
        invalidate();
    }

    void invalidate()
    {
        if (!sdlWindow_)
            return;
        dirty_ = true;
        dirtyRect_ = Rect { 0, 0, width_, height_ };
    }

    void invalidateRect(const Rect& r)
    {
        if (!sdlWindow_ || !r.valid())
            return;
        int left = std::max(0, r.x);
        int top = std::max(0, r.y);
        int right = std::min(width_, r.x + r.w);
        int bottom = std::min(height_, r.y + r.h);
        if (right <= left || bottom <= top)
            return;
        Rect clipped { left, top, right - left, bottom - top };
        if (!dirty_) {
            dirty_ = true;
            dirtyRect_ = clipped;
            return;
        }
        int unitedLeft = std::min(dirtyRect_.x, clipped.x);
        int unitedTop = std::min(dirtyRect_.y, clipped.y);
        int unitedRight = std::max(dirtyRect_.x + dirtyRect_.w, clipped.x + clipped.w);
        int unitedBottom = std::max(dirtyRect_.y + dirtyRect_.h, clipped.y + clipped.h);
        dirtyRect_ = Rect { unitedLeft, unitedTop, unitedRight - unitedLeft, unitedBottom - unitedTop };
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
        killUiTimer(kTimerBanner);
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
        killUiTimer(kTimerBanner);
        if (autoHideMs > 0)
            setUiTimer(kTimerBanner, static_cast<Uint32>(autoHideMs));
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
        destroyWindow();
    }

    void prepareForExit()
    {
        if (closing_)
            return;
        saveSession();
        closing_ = true;
        if (alive_)
            alive_->store(false);
        if (shield_.settings.clearOnExit)
            history_.clear();
        history_.save();
        shield_.saveSettings();
        killUiTimer(kTimerBanner);
        killUiTimer(kTimerCrash);
        killUiTimer(kTimerSleep);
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
        if (statusBarR_.valid())
            invalidateRect(statusBarR_);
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
        if (matches("Primary+Shift+P") || matches("Primary+Shift+N")) {
            newTabAction(true);
            return true;
        }
        if (matches("Primary+W")) {
            if (Tab* tab = activeTab())
                scheduleCloseTab(tab->id);
            return true;
        }
        if (matches("Primary+Shift+T")) {
            reopenClosedTab();
            return true;
        }
        if (matches("Primary+Shift+A")) {
            openTabSearch();
            return true;
        }
        if (matches("Alt+Shift+D")) {
            duplicateActiveTab();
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
        if (matches("Primary+Alt+R")) {
            Tab* tab = activeTab();
            if (tab && tab->engine)
                tab->engine->reloadIgnoringCache();
            return true;
        }
        if (matches("Primary+R")) {
            reloadActive();
            return true;
        }
        if (matches("Primary+F")) {
            openFindBar();
            return true;
        }
        if (matches("Primary+G") || matches("Primary+Shift+G") || matches("F3") || matches("Shift+F3")) {
            bool forward = !matches("Primary+Shift+G") && !matches("Shift+F3");
            findStep(forward, true);
            return true;
        }
        if (matches("Primary+D")) {
            toggleBookmark();
            return true;
        }
        if (matches("Primary+Alt+B") || matches("Primary+B")) {
            toggleOverlay(Overlay::Bookmarks);
            return true;
        }
        if (matches("Primary+Shift+J")) {
            toggleOverlay(Overlay::Downloads);
            return true;
        }
        if (matches("Primary+Shift+R")) {
            toggleReader();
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
        if (matches("Primary+H") || matches("Primary+Y")) {
            openOverlay(Overlay::History);
            return true;
        }
        if (matches("Primary+,")) {
            openSettingsWindow();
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
            if (overlay_ == Overlay::NoOverlay && findVisible_) {
                closeFindBar();
                return true;
            }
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
            if (sdlWindow_) {
                if (SDL_GetWindowFlags(sdlWindow_) & SDL_WINDOW_MAXIMIZED)
                    SDL_RestoreWindow(sdlWindow_);
                else
                    SDL_MaximizeWindow(sdlWindow_);
            }
            return true;
        }
        return false;
    }

    bool handleParentKey(WPARAM vk, bool sdlModifiers = false, SDL_Keymod sdlMods = SDL_KMOD_NONE)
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
        if (overlay_ == Overlay::Bookmarks || overlay_ == Overlay::Downloads) {
            if (vk == VK_ESCAPE) {
                closeOverlay();
                return true;
            }
            if (vk == VK_DOWN || vk == VK_UP) {
                if (overlay_ == Overlay::Bookmarks)
                    handleBookmarkScroll(vk == VK_DOWN ? 1 : -1);
                else
                    handleDownloadScroll(vk == VK_DOWN ? 1 : -1);
                return true;
            }
            if (vk == VK_NEXT || vk == VK_PRIOR) {
                bool down = vk == VK_NEXT;
                if (overlay_ == Overlay::Bookmarks) {
                    computeBookmarksLayout();
                    int rows = std::max(1, bookmarksListR_.h / std::max(1, bookmarksRowHeight_));
                    handleBookmarkScroll(down ? rows - 1 : -(rows - 1));
                } else {
                    computeDownloadsLayout();
                    int rows = std::max(1, downloadsListR_.h / std::max(1, downloadsRowHeight_));
                    handleDownloadScroll(down ? rows - 1 : -(rows - 1));
                }
                return true;
            }
            return false;
        }
        if (overlay_ == Overlay::TabSearch) {
            if (vk == VK_ESCAPE) {
                closeOverlay();
                return true;
            }
            if (vk == VK_RETURN && editMode_ != EditMode::TabSearch) {
                if (!tabSearchIndices_.empty())
                    activateTabSearchResult(0);
                return true;
            }
            return false;
        }
        if (focus_ == Focus::Address || focus_ == Focus::Search || focus_ == Focus::Find || focus_ == Focus::TabSearch || focus_ == Focus::HistorySearch)
            return false;
        // SDL sends the modifier state sampled at key-down time; GetKeyState can be stale
        // because the Windows message pump dispatches later messages before the SDL event runs.
        bool ctrl = sdlModifiers ? (sdlMods & SDL_KMOD_CTRL) != 0 : (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        bool alt = sdlModifiers ? (sdlMods & SDL_KMOD_ALT) != 0 : (GetKeyState(VK_MENU) & 0x8000) != 0;
        bool shift = sdlModifiers ? (sdlMods & SDL_KMOD_SHIFT) != 0 : (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        bool meta = sdlModifiers ? (sdlMods & SDL_KMOD_GUI) != 0 : ((GetKeyState(VK_LWIN) | GetKeyState(VK_RWIN)) & 0x8000) != 0;
        std::string token = keyTokenFromVirtualKey(vk);
        if (token.empty())
            return false;
        if (!(ctrl || alt || vk == VK_F3 || vk == VK_F5 || vk == VK_F11 || vk == VK_ESCAPE))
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
        case MenuReopenTab:
            reopenClosedTab();
            break;
        case MenuSearchTabs:
            openTabSearch();
            break;
        case MenuDuplicateTab:
            duplicateActiveTab();
            break;
        case MenuBookmarks:
            openOverlay(Overlay::Bookmarks);
            break;
        case MenuDownloads:
            openOverlay(Overlay::Downloads);
            break;
        case MenuHistory:
            openOverlay(Overlay::History);
            break;
        case MenuFind:
            openFindBar();
            break;
        case MenuReader:
            toggleReader();
            break;
        case MenuSettings:
            openSettingsWindow();
            break;
        case MenuQuit:
            requestClose();
            break;
        default:
            break;
        }
    }

    // Returns a stable id for the control under the pointer, so hover highlights repaint only
    // when the pointer moves to or from a control.
    int hoverKeyAt(int x, int y)
    {
        if (overlay_ == Overlay::Dialog) {
            computeDialogLayout();
            if (dialogOkR_.contains(x, y))
                return HoverDialogOk;
            if (dialogCancelR_.valid() && dialogCancelR_.contains(x, y))
                return HoverDialogCancel;
            return HoverNone;
        }
        if (overlay_ == Overlay::Menu) {
            computeMenuLayout();
            if (menuPanelR_.contains(x, y))
                return menuActionAt(x, y) >= 0 ? HoverMenuItemBase + menuActionAt(x, y) : HoverNone;
            return HoverNone;
        }
        if (overlay_ == Overlay::Shield) {
            computeShieldLayout();
            if (!shieldPanelR_.contains(x, y))
                return HoverNone;
            if (shieldSiteR_.contains(x, y))
                return HoverShieldSite;
            if (shieldGlobalR_.contains(x, y))
                return HoverShieldGlobal;
            if (shieldUpdateR_.contains(x, y))
                return HoverShieldUpdate;
            if (shieldSettingsR_.contains(x, y))
                return HoverShieldSettings;
            return HoverNone;
        }
        if (overlay_ == Overlay::TabSearch) {
            computeTabSearchLayout();
            if (!tabSearchPanelR_.contains(x, y))
                return HoverNone;
            if (tabSearchDoneR_.contains(x, y))
                return HoverTabSearchDone;
            if (tabSearchListR_.contains(x, y)) {
                int row = (y - tabSearchListR_.y) / std::max(1, S(30)) + tabSearchScroll_;
                if (row >= 0 && row < static_cast<int>(tabSearchIndices_.size()))
                    return HoverTabSearchRowBase + row;
            }
            return HoverNone;
        }
        if (overlay_ == Overlay::History) {
            computeHistoryLayout();
            if (!historyPanelR_.contains(x, y))
                return HoverNone;
            if (historyClearR_.contains(x, y))
                return HoverHistoryClear;
            if (historyCloseR_.contains(x, y))
                return HoverHistoryClose;
            if (historyListR_.contains(x, y)) {
                int row = (y - historyListR_.y) / std::max(1, historyRowHeight_) + historyScroll_;
                if (row >= 0 && row < static_cast<int>(historyEntries_.size()))
                    return HoverHistoryRowBase + row;
            }
            return HoverNone;
        }
        if (overlay_ == Overlay::Bookmarks) {
            computeBookmarksLayout();
            if (!bookmarksPanelR_.contains(x, y))
                return HoverNone;
            if (bookmarksAddR_.contains(x, y))
                return HoverBookmarksAdd;
            if (bookmarksDoneR_.contains(x, y))
                return HoverBookmarksDone;
            if (bookmarksListR_.contains(x, y)) {
                int visibleRow = (y - bookmarksListR_.y) / std::max(1, bookmarksRowHeight_);
                int row = visibleRow + bookmarkScroll_;
                if (row >= 0 && row < static_cast<int>(bookmarkEntries_.size())) {
                    Rect removeR { bookmarksListR_.x + bookmarksListR_.w - S(32),
                        bookmarksListR_.y + visibleRow * bookmarksRowHeight_ + (bookmarksRowHeight_ - S(24)) / 2, S(24), S(24) };
                    return removeR.contains(x, y) ? HoverBookmarksRowBase + row * 2 + 1 : HoverBookmarksRowBase + row * 2;
                }
            }
            return HoverNone;
        }
        if (overlay_ == Overlay::Downloads) {
            computeDownloadsLayout();
            if (!downloadsPanelR_.contains(x, y))
                return HoverNone;
            if (downloadsFolderR_.contains(x, y))
                return HoverDownloadsFolder;
            if (downloadsClearR_.contains(x, y))
                return HoverDownloadsClear;
            if (downloadsDoneR_.contains(x, y))
                return HoverDownloadsDone;
            if (downloadsListR_.contains(x, y)) {
                int row = (y - downloadsListR_.y) / std::max(1, downloadsRowHeight_) + downloadScroll_;
                if (row >= 0 && row < static_cast<int>(downloads_.items().size()))
                    return HoverDownloadsRowBase + row;
            }
            return HoverNone;
        }
        if (findBarR_.valid() && findBarR_.contains(x, y)) {
            if (findCaseR_.contains(x, y))
                return HoverFindCase;
            if (findPrevR_.contains(x, y))
                return HoverFindPrev;
            if (findNextR_.contains(x, y))
                return HoverFindNext;
            if (findDoneR_.contains(x, y))
                return HoverFindDone;
            return HoverNone;
        }
        if (statusBarR_.valid() && statusBarR_.contains(x, y)) {
            Tab* tab = activeTab();
            if (tab && std::fabs(tab->zoom - 1.0) > 0.001
                && Rect { width_ - S(70), statusBarR_.y, S(62), statusBarR_.h }.contains(x, y))
                return HoverStatusZoom;
            return HoverNone;
        }
        if (tabBarR_.valid() && tabBarR_.contains(x, y)) {
            if (tabLeftR_.valid() && tabLeftR_.contains(x, y))
                return HoverTabScrollLeft;
            if (tabRightR_.valid() && tabRightR_.contains(x, y))
                return HoverTabScrollRight;
            for (const TabRect& tabRect : tabRects_) {
                if (tabRect.close.contains(x, y))
                    return HoverTabBase + tabRect.index * 2 + 1;
                if (tabRect.rect.contains(x, y))
                    return HoverTabBase + tabRect.index * 2;
            }
            return HoverNone;
        }
        if (toolbarR_.contains(x, y)) {
            if (addressReaderVisible() && addressReaderRect().contains(x, y))
                return HoverAddressReader;
            if (addressBookmarkable() && addressStarRect().contains(x, y))
                return HoverAddressStar;
            if (backR_.contains(x, y))
                return HoverBack;
            if (forwardR_.contains(x, y))
                return HoverForward;
            if (reloadR_.contains(x, y))
                return HoverReload;
            if (newTabR_.contains(x, y))
                return HoverNewTab;
            if (shieldR_.contains(x, y))
                return HoverShield;
            if (menuR_.contains(x, y))
                return HoverMenu;
            return HoverNone;
        }
        return HoverNone;
    }

    void handleMiddleClick(int x, int y)
    {
        if (overlay_ != Overlay::NoOverlay || !tabBarR_.valid() || !tabBarR_.contains(x, y))
            return;
        for (const TabRect& tabRect : tabRects_) {
            if (tabRect.rect.contains(x, y)) {
                scheduleCloseTab(tabRect.id);
                return;
            }
        }
    }

    void refocusFindEdit()
    {
        if (!findVisible_ || !edit_)
            return;
        focus_ = Focus::Find;
        showEdit(EditMode::Find, findQuery_, findTextRect(), false);
    }

    void handleClick(int x, int y)
    {
        hoverKey_ = HoverNone;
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
                openSettingsWindow("shield");
            }
            return;
        }
        if (overlay_ == Overlay::TabSearch) {
            computeTabSearchLayout();
            if (!tabSearchPanelR_.contains(x, y)) {
                closeOverlay();
                return;
            }
            if (tabSearchDoneR_.contains(x, y)) {
                closeOverlay();
                return;
            }
            if (tabSearchEditR_.contains(x, y)) {
                focus_ = Focus::TabSearch;
                if (editMode_ != EditMode::TabSearch)
                    showEdit(EditMode::TabSearch, tabSearchQuery_, tabSearchEditRect(), false);
                return;
            }
            if (tabSearchListR_.contains(x, y)) {
                int row = (y - tabSearchListR_.y) / std::max(1, S(30)) + tabSearchScroll_;
                if (row >= 0 && row < static_cast<int>(tabSearchIndices_.size()))
                    activateTabSearchResult(row);
            }
            return;
        }
        if (overlay_ == Overlay::History) {
            computeHistoryLayout();
            if (!historyPanelR_.contains(x, y)) {
                closeOverlay();
                return;
            }
            if (historySearchR_.contains(x, y)) {
                focus_ = Focus::HistorySearch;
                if (editMode_ != EditMode::HistorySearch)
                    showEdit(EditMode::HistorySearch, historyQuery_, historySearchEditRect(), false);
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

        if (overlay_ == Overlay::Bookmarks) {
            computeBookmarksLayout();
            if (!bookmarksPanelR_.contains(x, y)) {
                closeOverlay();
                return;
            }
            if (bookmarksAddR_.contains(x, y)) {
                Tab* tab = activeTab();
                if (tab && (isHttpUrl(tab->url) || isHttpsUrl(tab->url)) && !bookmarks_.isBookmarked(tab->url)) {
                    bookmarks_.addBookmark(tab->url, tab->title.empty() ? hostFromUrl(tab->url) : tab->title, BookmarkStore::kBookmarksBarId);
                }
                refreshBookmarkEntries();
                invalidate();
                return;
            }
            if (bookmarksDoneR_.contains(x, y)) {
                closeOverlay();
                return;
            }
            if (bookmarksListR_.contains(x, y)) {
                int visibleRow = (y - bookmarksListR_.y) / std::max(1, bookmarksRowHeight_);
                int row = visibleRow + bookmarkScroll_;
                if (row >= 0 && row < static_cast<int>(bookmarkEntries_.size())) {
                    const Bookmark entry = bookmarkEntries_[static_cast<std::size_t>(row)];
                    Rect removeR { bookmarksListR_.x + bookmarksListR_.w - S(32),
                        bookmarksListR_.y + visibleRow * bookmarksRowHeight_ + (bookmarksRowHeight_ - S(24)) / 2, S(24), S(24) };
                    if (removeR.contains(x, y)) {
                        removeBookmarkById(entry.id);
                        return;
                    }
                    closeOverlay();
                    if (Tab* tab = activeTab()) {
                        navigateTab(*tab, entry.url);
                        focusWeb();
                    }
                }
            }
            return;
        }
        if (overlay_ == Overlay::Downloads) {
            computeDownloadsLayout();
            if (!downloadsPanelR_.contains(x, y)) {
                closeOverlay();
                return;
            }
            if (downloadsFolderR_.contains(x, y)) {
                openDownloadsFolder();
                return;
            }
            if (downloadsClearR_.contains(x, y)) {
                downloads_.clearFinished();
                computeDownloadsLayout();
                downloadScroll_ = 0;
                invalidate();
                return;
            }
            if (downloadsDoneR_.contains(x, y)) {
                closeOverlay();
                return;
            }
            if (downloadsListR_.contains(x, y)) {
                int row = (y - downloadsListR_.y) / std::max(1, downloadsRowHeight_) + downloadScroll_;
                if (row >= 0 && row < static_cast<int>(downloads_.items().size())) {
                    const DownloadItem& item = downloads_.items()[static_cast<std::size_t>(row)];
                    if (!item.isActive())
                        showDownloadInFolder(item);
                }
            }
            return;
        }

        if (findBarR_.valid() && findBarR_.contains(x, y)) {
            computeFindLayout();
            if (findEditR_.contains(x, y) && editMode_ != EditMode::Find) {
                focus_ = Focus::Find;
                showEdit(EditMode::Find, findQuery_, findTextRect(), true);
                invalidate();
                return;
            }
            if (findCaseR_.contains(x, y)) {
                toggleFindCase();
                refocusFindEdit();
                return;
            }
            if (findPrevR_.contains(x, y)) {
                findStep(false, false);
                refocusFindEdit();
                return;
            }
            if (findNextR_.contains(x, y)) {
                findStep(true, false);
                refocusFindEdit();
                return;
            }
            if (findDoneR_.contains(x, y)) {
                closeFindBar();
                return;
            }
            return;
        }

        if (statusBarR_.valid() && statusBarR_.contains(x, y)) {
            Tab* tab = activeTab();
            if (tab && std::fabs(tab->zoom - 1.0) > 0.001
                && Rect { width_ - S(70), statusBarR_.y, S(62), statusBarR_.h }.contains(x, y))
                changeZoom(0.0);
            return;
        }

        if (tabBarR_.valid() && tabBarR_.contains(x, y)) {
            if (tabLeftR_.valid() && tabLeftR_.contains(x, y)) {
                scrollTabs(-1);
                return;
            }
            if (tabRightR_.valid() && tabRightR_.contains(x, y)) {
                scrollTabs(1);
                return;
            }
            for (const TabRect& tabRect : tabRects_) {
                if (tabRect.close.contains(x, y)) {
                    scheduleCloseTab(tabRect.id);
                    return;
                }
                if (tabRect.rect.contains(x, y)) {
                    selectTab(tabRect.index);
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
            else if (addressReaderVisible() && addressReaderRect().contains(x, y))
                toggleReader();
            else if (addressBookmarkable() && addressStarRect().contains(x, y))
                toggleBookmark();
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

    Gdiplus::Bitmap* faviconFor(const std::string& path)
    {
        if (path.empty())
            return nullptr;
        auto it = faviconCache_.find(path);
        if (it != faviconCache_.end())
            return it->second;
        Gdiplus::Bitmap* bitmap = nullptr;
        if (util::fileExists(path)) {
            std::wstring wide = widen(path);
            Gdiplus::Bitmap* loaded = new Gdiplus::Bitmap(wide.c_str());
            if (loaded->GetLastStatus() == Gdiplus::Ok && loaded->GetWidth() > 0 && loaded->GetHeight() > 0) {
                // Copy the pixels so the icon file is closed and can be replaced by a refresh.
                Gdiplus::Bitmap* copy = loaded->Clone(0, 0, static_cast<INT>(loaded->GetWidth()), static_cast<INT>(loaded->GetHeight()), PixelFormat32bppPARGB);
                if (copy && copy->GetLastStatus() == Gdiplus::Ok)
                    bitmap = copy;
                else
                    delete copy;
            }
            delete loaded;
        }
        faviconCache_[path] = bitmap;
        return bitmap;
    }

    void invalidateFavicon(const std::string& path)
    {
        auto it = faviconCache_.find(path);
        if (it == faviconCache_.end())
            return;
        delete it->second;
        faviconCache_.erase(it);
    }

    void drawSiteIcon(Gdiplus::Graphics& g, const Rect& area, const std::string& faviconPath, unsigned int fallbackRgb)
    {
        Gdiplus::Bitmap* bitmap = faviconFor(faviconPath);
        if (!bitmap) {
            drawTabGlobe(g, area, fallbackRgb);
            return;
        }
        Gdiplus::GraphicsState state = g.Save();
        if (!lowEnd_)
            g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBilinear);
        int size = std::min(area.w, area.h);
        int x = area.x + (area.w - size) / 2;
        int y = area.y + (area.h - size) / 2;
        g.DrawImage(bitmap, Gdiplus::Rect(x, y, size, size));
        g.Restore(state);
    }

    void releaseCanvas()
    {
        if (canvas_) {
            SDL_DestroyTexture(canvas_);
            canvas_ = nullptr;
        }
        canvasW_ = 0;
        canvasH_ = 0;
    }

    void ensureCanvas()
    {
        if (!renderer_)
            return;
        if (canvas_ && canvasW_ == width_ && canvasH_ == height_)
            return;
        releaseCanvas();
        int canvasW = std::max(1, width_);
        int canvasH = std::max(1, height_);
        canvas_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, canvasW, canvasH);
        if (canvas_) {
            SDL_SetTextureBlendMode(canvas_, SDL_BLENDMODE_NONE);
            canvasW_ = canvasW;
            canvasH_ = canvasH;
            dirty_ = true;
            dirtyRect_ = Rect { 0, 0, width_, height_ };
        }
    }

    void paint()
    {
        if (!renderer_ || !sdlWindow_ || width_ <= 0 || height_ <= 0)
            return;
        if (!dirty_)
            return;
        ensureCanvas();
        if (!canvas_) {
            dirty_ = false;
            return;
        }
        int left = std::max(0, dirtyRect_.x);
        int top = std::max(0, dirtyRect_.y);
        int right = std::min(width_, dirtyRect_.x + dirtyRect_.w);
        int bottom = std::min(height_, dirtyRect_.y + dirtyRect_.h);
        dirty_ = false;
        dirtyRect_ = Rect {};
        if (right <= left || bottom <= top)
            return;
        if (!SDL_SetRenderTarget(renderer_, canvas_))
            return;
        {
            Gdiplus::Graphics g(renderer_);
            // Low-end machines skip shape anti-aliasing; the canvas texture is reused.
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
        SDL_SetRenderTarget(renderer_, nullptr);
        SDL_SetRenderClipRect(renderer_, nullptr);
        SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
        SDL_RenderClear(renderer_);
        SDL_RenderTexture(renderer_, canvas_, nullptr, nullptr);
        SDL_RenderPresent(renderer_);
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
        for (const TabRect& tabRect : tabRects_) {
            if (tabRect.index < 0 || tabRect.index >= static_cast<int>(tabs_.size()))
                continue;
            const Tab& tab = *tabs_[static_cast<std::size_t>(tabRect.index)];
            bool isCurrent = active == &tab;
            bool tabHover = hoverKey_ == HoverTabBase + tabRect.index * 2;
            bool closeHover = hoverKey_ == HoverTabBase + tabRect.index * 2 + 1;
            Rect tabBody { tabRect.rect.x + S(1), tabRect.rect.y + S(3), tabRect.rect.w - S(2), tabRect.rect.h - S(3) };
            Gdiplus::GraphicsPath tabPath;
            addTopRoundRect(tabPath, tabBody, static_cast<float>(S(7)));
            if (isCurrent) {
                Gdiplus::LinearGradientBrush fill(Gdiplus::Point(0, tabBody.y), Gdiplus::Point(0, tabBody.y + tabBody.h),
                    colorOf(0xfefefe), colorOf(0xdadbdb));
                g.FillPath(&fill, &tabPath);
                Gdiplus::Pen border(colorOf(0x767778), static_cast<float>(std::max(1, S(1))));
                g.DrawPath(&border, &tabPath);
                // Soft top highlight like Safari 2's active tab.
                Gdiplus::Pen top(colorOf(0xffffff, 0.85f), static_cast<float>(std::max(1, S(1))));
                g.DrawLine(&top, tabBody.x + S(4), tabBody.y + S(1), tabBody.x + tabBody.w - S(4), tabBody.y + S(1));
            } else {
                Gdiplus::LinearGradientBrush fill(Gdiplus::Point(0, tabBody.y), Gdiplus::Point(0, tabBody.y + tabBody.h),
                    colorOf(0xffffff, tabHover ? 0.62f : 0.30f), colorOf(0xffffff, tabHover ? 0.22f : 0.05f));
                g.FillPath(&fill, &tabPath);
                Gdiplus::Pen border(colorOf(tabHover ? 0x4f7fbd : 0x4a4a4a, tabHover ? 0.55f : 0.30f), static_cast<float>(std::max(1, S(1))));
                g.DrawPath(&border, &tabPath);
            }
            Rect iconArea { tabRect.rect.x + S(24), tabRect.rect.y + (tabRect.rect.h - S(16)) / 2, S(16), S(16) };
            drawSiteIcon(g, iconArea, tab.faviconPath, isCurrent ? 0x4a4a4f : kMuted);
            std::string label = tab.title;
            if (label.empty())
                label = isStartPageUrl(tab.url) || tab.url.empty() ? (tab.privateMode ? "New Private Tab" : "New Tab") : hostFromUrl(tab.url);
            if (tab.privateMode)
                label = "Private " + std::string(u8"\u00B7") + " " + label;
            int titleLeft = tabRect.rect.x + S(44);
            int titleRight = tabRect.rect.x + tabRect.rect.w - (tab.suspended ? S(20) : S(6));
            Rect titleArea { titleLeft, tabRect.rect.y, std::max(S(8), titleRight - titleLeft), tabRect.rect.h };
            unsigned int titleColor = tab.suspended ? 0x8a8a8e : (isCurrent ? 0x1a1a1a : 0x3c3d3f);
            drawTextEllipsized(g, titleArea, label, 12.5, isCurrent, tab.privateMode, titleColor, 0);
            if (tab.suspended)
                drawTextCentered(g, Rect { tabRect.rect.x + tabRect.rect.w - S(20), tabRect.rect.y, S(14), tabRect.rect.h }, "z", 11.0, true, kMuted);
            // Classic Mac Safari 2 tab: the close box sits on the left edge.
            if (closeHover) {
                float rad = static_cast<float>(S(8));
                float cx = static_cast<float>(tabRect.close.x) + static_cast<float>(tabRect.close.w) / 2.0f;
                float cy = static_cast<float>(tabRect.close.y) + static_cast<float>(tabRect.close.h) / 2.0f;
                Gdiplus::SolidBrush hover(colorOf(0xd9534f));
                g.FillEllipse(&hover, cx - rad, cy - rad, rad * 2.0f, rad * 2.0f);
            }
            drawTextCentered(g, tabRect.close, u8"\u00D7", 15.0, false, closeHover ? 0xffffff : (isCurrent ? 0x3c3d3f : kMuted));
        }
        if (tabLeftR_.valid()) {
            bool leftHover = hoverKey_ == HoverTabScrollLeft;
            bool rightHover = hoverKey_ == HoverTabScrollRight;
            fillGlossRect(g, tabLeftR_, 5, leftHover ? 0xe8f1ff : 0xffffff, leftHover ? 0xbcd9ff : 0xd2d4d4, leftHover ? kFocusRing : 0x777879);
            drawChromeButton(g, tabLeftR_, 0, kInk);
            fillGlossRect(g, tabRightR_, 5, rightHover ? 0xe8f1ff : 0xffffff, rightHover ? 0xbcd9ff : 0xd2d4d4, rightHover ? kFocusRing : 0x777879);
            drawChromeButton(g, tabRightR_, 1, kInk);
        }

        // Toolbar: conjoined glossy back/forward capsule.
        fillGlossRect(g, Rect { backR_.x, backR_.y, backR_.w * 2, backR_.h }, 6, 0xffffff, 0xd2d4d4, 0x777879);
        fillRect(g, Rect { backR_.x + backR_.w, backR_.y + S(2), std::max(1, S(1)), backR_.h - S(4) }, 0x777879, 0.7f);
        unsigned int backColor = active && active->canBack ? kInk : 0x9a9a9e;
        unsigned int forwardColor = active && active->canForward ? kInk : 0x9a9a9e;
        if (hoverKey_ == HoverBack)
            drawHoverRing(g, backR_, 6);
        if (hoverKey_ == HoverForward)
            drawHoverRing(g, forwardR_, 6);
        drawChromeButton(g, backR_, 0, backColor);
        drawChromeButton(g, forwardR_, 1, forwardColor);

        // Safari 2 Stop/Reload button: a separate glossy Aqua square next to the capsule.
        fillGlossRect(g, reloadR_, 6, 0xffffff, 0xd2d4d4, 0x777879);
        if (hoverKey_ == HoverReload)
            drawHoverRing(g, reloadR_, 6);
        if (active && active->loading)
            drawTextCentered(g, reloadR_, u8"\u00D7", 15.0, false, kInk);
        else
            drawChromeButton(g, reloadR_, 2, kInk);

        // New Tab "+", Shield and menu buttons (glossy Aqua squares).
        fillGlossRect(g, newTabR_, 6, 0xffffff, 0xd2d4d4, 0x777879);
        if (hoverKey_ == HoverNewTab)
            drawHoverRing(g, newTabR_, 6);
        drawTextCentered(g, newTabR_, "+", 20.0, false, kInk);
        fillGlossRect(g, shieldR_, 6, 0xffffff, 0xd2d4d4, 0x777879);
        if (hoverKey_ == HoverShield)
            drawHoverRing(g, shieldR_, 6);
        bool web = active && !hostFromUrl(active->url).empty() && (isHttpUrl(active->url) || isHttpsUrl(active->url));
        bool https = active && isHttpsUrl(active->url);
        bool shieldOff = (web && shield_.hostAllowed(hostFromUrl(active->url))) || !shield_.settings.enableContentBlocker;
        drawShieldIcon(g, shieldR_, shieldOff);
        fillGlossRect(g, menuR_, 6, 0xffffff, 0xd2d4d4, 0x777879);
        if (hoverKey_ == HoverMenu)
            drawHoverRing(g, menuR_, 6);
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
        drawSiteIcon(g, Rect { addressR_.x + S(6), addressR_.y, S(16), addressR_.h }, active ? active->faviconPath : std::string(),
            web ? 0x4a4a4f : 0x8a8a8e);
        drawSecurityIcon(g, addressSecurityRect(), web ? (https ? 1 : 2) : 0);
        bool showStar = addressBookmarkable();
        bool showReader = addressReaderVisible();
        if (showStar) {
            bool bookmarked = active && bookmarks_.isBookmarked(active->url);
            drawStarIcon(g, addressStarRect(), bookmarked, hoverKey_ == HoverAddressStar);
        }
        if (showReader)
            drawReaderIcon(g, addressReaderRect(), active && active->readerOpen, hoverKey_ == HoverAddressReader);
        int addressTextLeft = addressR_.x + S(25);
        int addressTextRight = addressR_.x + addressR_.w - S(24);
        if (showStar)
            addressTextRight -= S(20);
        if (showReader)
            addressTextRight -= S(22);
        int addressTextWidth = std::max(S(10), addressTextRight - addressTextLeft);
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

        // Find bar (Safari-style bar above the page).
        if (findVisible_ && findBarR_.valid()) {
            Gdiplus::LinearGradientBrush bar(Gdiplus::Point(0, findBarR_.y), Gdiplus::Point(0, findBarR_.y + findBarR_.h),
                colorOf(0xf7f7f7), colorOf(0xe3e3e3));
            g.FillRectangle(&bar, findBarR_.x, findBarR_.y, findBarR_.w, findBarR_.h);
            fillRect(g, Rect { 0, findBarR_.y, width_, std::max(1, S(1)) }, 0x9c9d9e, 0.7f);
            fillRect(g, Rect { 0, findBarR_.y + findBarR_.h - std::max(1, S(1)), width_, std::max(1, S(1)) }, 0x9c9d9e, 0.7f);
            drawTextLeft(g, Rect { S(8), findBarR_.y, S(40), findBarR_.h }, "Find:", 12.5, false, kInk, 0);
            fillGlossRect(g, findEditR_, 5, 0xffffff, 0xf4f4f4,
                focus_ == Focus::Find && editMode_ == EditMode::Find ? kFocusRing : 0x8a8b8c);
            if (editMode_ != EditMode::Find) {
                if (findQuery_.empty())
                    drawTextEllipsized(g, findEditR_, "Search this page", 12.5, false, false, 0x8a8a8e, 7);
                else
                    drawTextEllipsized(g, findEditR_, findQuery_, 12.5, false, false, 0x111111, 7);
            }
            std::string countText = findStatus_;
            if (countText.empty() && findCount_ > 0)
                countText = std::to_string(std::max(0, findIndex_) + 1) + " of " + std::to_string(findCount_);
            drawTextLeft(g, findCountR_, countText, 12.0, false, findStatus_ == "Not found" ? 0xb3261e : kMuted, 0);
            fillGlossRect(g, findCaseR_, 5, findCase_ ? 0x8cc2ff : 0xffffff, findCase_ ? kAccentBottom : 0xd2d4d4,
                hoverKey_ == HoverFindCase ? kFocusRing : 0x8a8b8c);
            drawTextCentered(g, findCaseR_, "Aa", 11.5, true, findCase_ ? 0xffffff : kInk);
            fillGlossRect(g, findPrevR_, 5, 0xffffff, 0xd2d4d4, hoverKey_ == HoverFindPrev ? kFocusRing : 0x8a8b8c);
            drawChromeButton(g, findPrevR_, 4, kInk);
            fillGlossRect(g, findNextR_, 5, 0xffffff, 0xd2d4d4, hoverKey_ == HoverFindNext ? kFocusRing : 0x8a8b8c);
            drawChromeButton(g, findNextR_, 5, kInk);
            drawAquaButton(g, findDoneR_, "Done", false, true, hoverKey_ == HoverFindDone);
        }

        // Status bar: link target on the left, zoom level on the right (click to reset).
        if (statusBarR_.valid()) {
            Gdiplus::LinearGradientBrush status(Gdiplus::Point(0, statusBarR_.y), Gdiplus::Point(0, statusBarR_.y + statusBarR_.h),
                colorOf(0xf4f4f4), colorOf(0xd9d9d9));
            g.FillRectangle(&status, statusBarR_.x, statusBarR_.y, statusBarR_.w, statusBarR_.h);
            fillRect(g, Rect { 0, statusBarR_.y, width_, std::max(1, S(1)) }, 0x8e8f90, 0.8f);
            std::string leftText;
            if (active && !active->hoverLink.empty()) {
                leftText = active->hoverLink;
            } else if (active && active->loading) {
                std::string host = hostFromUrl(active->url);
                leftText = host.empty() ? std::string(u8"Loading\u2026") : "Loading " + host + u8"\u2026";
            }
            if (!leftText.empty())
                drawTextEllipsized(g, Rect { S(8), statusBarR_.y, std::max(S(20), width_ - S(90)), statusBarR_.h }, leftText, 11.5,
                    false, false, kInk, 0);
            if (active && std::fabs(active->zoom - 1.0) > 0.001) {
                char buffer[32];
                std::snprintf(buffer, sizeof(buffer), "%d%%", static_cast<int>(std::lround(active->zoom * 100.0)));
                Rect zoomR { width_ - S(70), statusBarR_.y, S(62), statusBarR_.h };
                if (hoverKey_ == HoverStatusZoom)
                    fillRoundedRect(g, Rect { zoomR.x + S(4), zoomR.y + S(2), zoomR.w - S(8), zoomR.h - S(4) }, 4, 0xffffff, 0.75f);
                drawTextRight(g, zoomR, buffer, 11.5, true, kAccent, 8);
            }
        }

        fillRect(g, contentR_, 0xffffff);
    }

    void drawOverlay(Gdiplus::Graphics& g)
    {
        if (overlay_ == Overlay::Menu)
            drawMenuOverlay(g);
        else if (overlay_ == Overlay::Shield)
            drawShieldOverlay(g);
        else if (overlay_ == Overlay::TabSearch)
            drawTabSearchOverlay(g);
        else if (overlay_ == Overlay::History)
            drawHistoryOverlay(g);
        else if (overlay_ == Overlay::Bookmarks)
            drawBookmarksOverlay(g);
        else if (overlay_ == Overlay::Downloads)
            drawDownloadsOverlay(g);
        else if (overlay_ == Overlay::Dialog)
            drawDialogOverlay(g);
    }

    void drawMenuOverlay(Gdiplus::Graphics& g)
    {
        computeMenuLayout();
        drawPanel(g, menuPanelR_);
        for (const MenuDef& def : menuDefs()) {
            Rect r = menuActionRects_[def.action];
            if (!r.valid())
                continue;
            bool hovered = hoverKey_ == HoverMenuItemBase + def.action;
            if (hovered)
                fillGlossRect(g, r, 6, 0x5ea2ff, kAccentBottom, 0x123f88);
            else
                fillGlossRect(g, r, 6, 0xffffff, 0xe9e9e9, 0);
            bool readerDim = def.action == MenuReader && !addressReaderVisible();
            drawTextLeft(g, r, def.label, 13.0, false, hovered ? 0xffffff : (readerDim ? 0x8a8a8e : kInk), 12);
            if (def.shortcut[0] != '\0')
                drawTextRight(g, r, def.shortcut, 11.5, false, hovered ? 0xeaf3ff : kMuted, 12);
        }
        for (const Rect& sep : menuSeparators_)
            fillRect(g, sep, 0xd5d5d8);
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

        drawAquaButton(g, shieldUpdateR_, shield_.updateInProgress() ? u8"Updating filter lists\u2026" : "Update filter lists", true, true,
            hoverKey_ == HoverShieldUpdate);
        drawAquaButton(g, shieldSettingsR_, u8"Shield settings\u2026", false, true, hoverKey_ == HoverShieldSettings);
    }

    void drawTabSearchOverlay(Gdiplus::Graphics& g)
    {
        computeTabSearchLayout();
        drawPanel(g, tabSearchPanelR_);
        Rect header { tabSearchPanelR_.x + S(16), tabSearchPanelR_.y + S(10), tabSearchPanelR_.w - S(32), S(26) };
        drawTextLeft(g, header, "Search Tabs", 16.0, true, kInk, 2);
        fillGlossRect(g, tabSearchEditR_, 5, 0xffffff, 0xf4f4f4,
            focus_ == Focus::TabSearch && editMode_ == EditMode::TabSearch ? kFocusRing : 0x8a8b8c);
        if (editMode_ != EditMode::TabSearch) {
            if (tabSearchQuery_.empty())
                drawTextEllipsized(g, tabSearchEditR_, "Type to filter open tabs", 12.5, false, false, 0x7a7a7e, 8);
            else
                drawTextEllipsized(g, tabSearchEditR_, tabSearchQuery_, 12.5, false, false, kInk, 8);
        }
        if (tabSearchIndices_.empty()) {
            drawTextLeft(g, Rect { tabSearchListR_.x + S(6), tabSearchListR_.y + S(8), tabSearchListR_.w, S(24) },
                tabs_.empty() ? "No open tabs." : "No tabs match your search.", 12.5, false, kMuted, 0);
        } else {
            Gdiplus::GraphicsState clipState = g.Save();
            g.SetClip(Gdiplus::Rect(tabSearchListR_.x, tabSearchListR_.y, tabSearchListR_.w, tabSearchListR_.h));
            int rowH = std::max(1, S(30));
            int visibleRows = std::max(1, tabSearchListR_.h / rowH);
            int maxScroll = std::max(0, static_cast<int>(tabSearchIndices_.size()) - visibleRows);
            tabSearchScroll_ = std::max(0, std::min(maxScroll, tabSearchScroll_));
            for (int row = 0; row < visibleRows; ++row) {
                int index = tabSearchScroll_ + row;
                if (index >= static_cast<int>(tabSearchIndices_.size()))
                    break;
                int tabIndex = tabSearchIndices_[static_cast<std::size_t>(index)];
                if (tabIndex < 0 || tabIndex >= static_cast<int>(tabs_.size()))
                    continue;
                const Tab& tab = *tabs_[static_cast<std::size_t>(tabIndex)];
                Rect rowRect { tabSearchListR_.x, tabSearchListR_.y + row * rowH, tabSearchListR_.w, rowH };
                if (hoverKey_ == HoverTabSearchRowBase + index)
                    fillGlossRect(g, rowRect, 5, 0x6fb0ff, 0x2f6fd8, 0x123f88);
                bool hov = hoverKey_ == HoverTabSearchRowBase + index;
                std::string title = tab.title.empty() ? hostFromUrl(tab.url) : tab.title;
                if (title.empty())
                    title = "New Tab";
                if (tab.privateMode)
                    title = "Private " + std::string(u8"\u00B7") + " " + title;
                if (tabIndex == activeIndex_)
                    title += "  (current)";
                std::string detail = tab.suspended ? "(unloaded) " + displayAddress(tab.url, true) : displayAddress(tab.url, true);
                drawTextEllipsized(g, Rect { rowRect.x + S(4), rowRect.y + S(1), rowRect.w - S(12), S(17) }, title, 12.5, true, false,
                    hov ? 0xffffff : kInk, 0);
                drawTextEllipsized(g, Rect { rowRect.x + S(4), rowRect.y + S(15), rowRect.w - S(12), S(14) }, detail, 10.5, false, false,
                    hov ? 0xeaf3ff : kMuted, 0);
                fillRect(g, Rect { rowRect.x, rowRect.y + rowRect.h - std::max(1, S(1)), rowRect.w, std::max(1, S(1)) }, 0xdcdcde);
            }
            if (maxScroll > 0) {
                int thumb = std::max(S(20), tabSearchListR_.h * visibleRows / static_cast<int>(tabSearchIndices_.size()));
                int track = tabSearchListR_.h - thumb;
                int y = tabSearchListR_.y + (maxScroll > 0 ? track * tabSearchScroll_ / maxScroll : 0);
                fillRoundedRect(g, Rect { tabSearchListR_.x + tabSearchListR_.w - S(5), y, S(4), thumb }, 2, 0xb9babc);
            }
            g.Restore(clipState);
        }
        drawAquaButton(g, tabSearchDoneR_, "Done", true, true, hoverKey_ == HoverTabSearchDone);
    }

    void drawHistoryOverlay(Gdiplus::Graphics& g)
    {
        computeHistoryLayout();
        drawPanel(g, historyPanelR_);
        Rect header { historyPanelR_.x + S(16), historyPanelR_.y + S(10), historyPanelR_.w - S(32), S(26) };
        drawTextLeft(g, header, "History", 16.0, true, kInk, 2);
        fillGlossRect(g, historySearchR_, 5, 0xffffff, 0xf4f4f4,
            focus_ == Focus::HistorySearch && editMode_ == EditMode::HistorySearch ? kFocusRing : 0x8a8b8c);
        if (editMode_ != EditMode::HistorySearch) {
            if (historyQuery_.empty())
                drawTextEllipsized(g, historySearchR_, "Search history", 12.5, false, false, 0x7a7a7e, 8);
            else
                drawTextEllipsized(g, historySearchR_, historyQuery_, 12.5, false, false, kInk, 8);
        }
        if (historyAll_.empty()) {
            drawTextLeft(g, Rect { historyListR_.x + S(6), historyListR_.y + S(8), historyListR_.w, S(24) }, "No history yet.", 13.0, false,
                kMuted, 0);
        } else if (historyEntries_.empty()) {
            drawTextLeft(g, Rect { historyListR_.x + S(6), historyListR_.y + S(8), historyListR_.w, S(24) }, "No history entries match your search.", 13.0, false,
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
                if (hoverKey_ == HoverHistoryRowBase + index)
                    fillRect(g, rowRect, 0xeaf3ff);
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
        drawAquaButton(g, historyClearR_, "Clear history", false, true, hoverKey_ == HoverHistoryClear);
        drawAquaButton(g, historyCloseR_, "Close", true, true, hoverKey_ == HoverHistoryClose);
    }

    void drawBookmarksOverlay(Gdiplus::Graphics& g)
    {
        computeBookmarksLayout();
        drawPanel(g, bookmarksPanelR_);
        Rect header { bookmarksPanelR_.x + S(16), bookmarksPanelR_.y + S(10), bookmarksPanelR_.w - S(32), S(26) };
        drawTextLeft(g, header, "Bookmarks", 16.0, true, kInk, 2);
        if (bookmarkEntries_.empty()) {
            drawTextLeft(g, Rect { bookmarksListR_.x + S(6), bookmarksListR_.y + S(8), bookmarksListR_.w, S(24) },
                "No bookmarks yet. Press Ctrl+D or click the star in the address field to add this page.", 12.5, false, kMuted, 0);
        } else {
            Gdiplus::GraphicsState clipState = g.Save();
            g.SetClip(Gdiplus::Rect(bookmarksListR_.x, bookmarksListR_.y, bookmarksListR_.w, bookmarksListR_.h));
            int visibleRows = std::max(1, bookmarksListR_.h / std::max(1, bookmarksRowHeight_));
            int maxScroll = std::max(0, static_cast<int>(bookmarkEntries_.size()) - visibleRows);
            bookmarkScroll_ = std::max(0, std::min(maxScroll, bookmarkScroll_));
            for (int visible = 0; visible < visibleRows; ++visible) {
                int index = bookmarkScroll_ + visible;
                if (index >= static_cast<int>(bookmarkEntries_.size()))
                    break;
                const Bookmark& entry = bookmarkEntries_[static_cast<std::size_t>(index)];
                Rect rowRect { bookmarksListR_.x, bookmarksListR_.y + visible * bookmarksRowHeight_, bookmarksListR_.w, bookmarksRowHeight_ };
                bool rowHover = hoverKey_ == HoverBookmarksRowBase + index * 2;
                if (rowHover)
                    fillRect(g, rowRect, 0xeaf3ff);
                int textWidth = std::max(S(20), rowRect.w - S(40));
                std::string title = entry.title.empty() ? entry.url : entry.title;
                drawTextEllipsized(g, Rect { rowRect.x, rowRect.y + S(3), textWidth, S(19) }, title, 12.5, true, false, kInk, 8);
                drawTextEllipsized(g, Rect { rowRect.x, rowRect.y + S(20), textWidth, S(17) }, entry.url, 10.5, false, false, kMuted, 8);
                Rect removeR { bookmarksListR_.x + bookmarksListR_.w - S(32),
                    bookmarksListR_.y + visible * bookmarksRowHeight_ + (bookmarksRowHeight_ - S(24)) / 2, S(24), S(24) };
                bool removeHover = hoverKey_ == HoverBookmarksRowBase + index * 2 + 1;
                if (removeHover)
                    fillRoundedRect(g, removeR, 6, 0xd9534f, 0.9f);
                drawTextCentered(g, removeR, u8"\u00D7", 15.0, false, removeHover ? 0xffffff : kMuted);
                fillRect(g, Rect { rowRect.x, rowRect.y + rowRect.h - std::max(1, S(1)), rowRect.w, std::max(1, S(1)) }, 0xdcdcde);
            }
            if (maxScroll > 0) {
                int thumb = std::max(S(20), bookmarksListR_.h * visibleRows / static_cast<int>(bookmarkEntries_.size()));
                int track = bookmarksListR_.h - thumb;
                int y = bookmarksListR_.y + (maxScroll > 0 ? track * bookmarkScroll_ / maxScroll : 0);
                fillRoundedRect(g, Rect { bookmarksListR_.x + bookmarksListR_.w - S(5), y, S(4), thumb }, 2, 0xb9babc);
            }
            g.Restore(clipState);
        }
        bool canAdd = false;
        if (Tab* tab = activeTab())
            canAdd = (isHttpUrl(tab->url) || isHttpsUrl(tab->url)) && !bookmarks_.isBookmarked(tab->url);
        drawAquaButton(g, bookmarksAddR_, "Add this page", false, canAdd, hoverKey_ == HoverBookmarksAdd);
        drawAquaButton(g, bookmarksDoneR_, "Done", true, true, hoverKey_ == HoverBookmarksDone);
    }

    void drawDownloadsOverlay(Gdiplus::Graphics& g)
    {
        computeDownloadsLayout();
        drawPanel(g, downloadsPanelR_);
        Rect header { downloadsPanelR_.x + S(16), downloadsPanelR_.y + S(10), downloadsPanelR_.w - S(32), S(26) };
        drawTextLeft(g, header, "Downloads", 16.0, true, kInk, 2);
        const auto& items = downloads_.items();
        if (items.empty()) {
            drawTextLeft(g, Rect { downloadsListR_.x + S(6), downloadsListR_.y + S(8), downloadsListR_.w, S(24) },
                "No downloads yet.", 12.5, false, kMuted, 0);
        } else {
            Gdiplus::GraphicsState clipState = g.Save();
            g.SetClip(Gdiplus::Rect(downloadsListR_.x, downloadsListR_.y, downloadsListR_.w, downloadsListR_.h));
            int visibleRows = std::max(1, downloadsListR_.h / std::max(1, downloadsRowHeight_));
            int maxScroll = std::max(0, static_cast<int>(items.size()) - visibleRows);
            downloadScroll_ = std::max(0, std::min(maxScroll, downloadScroll_));
            for (int visible = 0; visible < visibleRows; ++visible) {
                int index = downloadScroll_ + visible;
                if (index >= static_cast<int>(items.size()))
                    break;
                const DownloadItem& item = items[static_cast<std::size_t>(index)];
                Rect rowRect { downloadsListR_.x, downloadsListR_.y + visible * downloadsRowHeight_, downloadsListR_.w, downloadsRowHeight_ };
                if (hoverKey_ == HoverDownloadsRowBase + index && !item.isActive())
                    fillRect(g, rowRect, 0xeaf3ff);
                int textWidth = std::max(S(20), rowRect.w - S(12));
                drawTextEllipsized(g, Rect { rowRect.x, rowRect.y + S(3), textWidth, S(19) }, item.filename.empty() ? item.url : item.filename,
                    12.5, true, false, kInk, 8);
                std::string detail;
                if (item.state == "completed") {
                    detail = "Completed";
                    if (item.totalBytes > 0)
                        detail += " \u00B7 " + util::formatBytes(item.totalBytes);
                    detail += " \u00B7 click to show in folder";
                } else if (item.state == "failed") {
                    detail = "Failed" + (item.error.empty() ? std::string() : " \u00B7 " + item.error);
                } else if (item.state == "cancelled") {
                    detail = "Cancelled";
                } else {
                    double progress = item.progress();
                    detail = "Downloading";
                    if (item.totalBytes > 0 && progress >= 0.0) {
                        detail += " \u00B7 " + std::to_string(static_cast<int>(std::lround(progress * 100.0))) + "%";
                        detail += " \u00B7 " + util::formatBytes(item.receivedBytes) + " of " + util::formatBytes(item.totalBytes);
                    } else if (item.receivedBytes > 0) {
                        detail += " \u00B7 " + util::formatBytes(item.receivedBytes);
                    }
                }
                drawTextEllipsized(g, Rect { rowRect.x, rowRect.y + S(21), textWidth, S(16) }, detail, 10.5, false, false,
                    item.state == "failed" ? 0xb3261e : kMuted, 8);
                if (item.isActive()) {
                    Rect bar { rowRect.x + S(8), rowRect.y + rowRect.h - S(10), rowRect.w - S(16), S(4) };
                    fillRoundedRect(g, bar, 2, 0xc9cbcd);
                    double progress = item.progress();
                    if (progress > 0.0) {
                        Rect filled { bar.x, bar.y, std::max(S(3), static_cast<int>(bar.w * std::min(1.0, progress))), bar.h };
                        fillRoundedRect(g, filled, 2, kAccent);
                    }
                }
                fillRect(g, Rect { rowRect.x, rowRect.y + rowRect.h - std::max(1, S(1)), rowRect.w, std::max(1, S(1)) }, 0xdcdcde);
            }
            if (maxScroll > 0) {
                int thumb = std::max(S(20), downloadsListR_.h * visibleRows / static_cast<int>(items.size()));
                int track = downloadsListR_.h - thumb;
                int y = downloadsListR_.y + (maxScroll > 0 ? track * downloadScroll_ / maxScroll : 0);
                fillRoundedRect(g, Rect { downloadsListR_.x + downloadsListR_.w - S(5), y, S(4), thumb }, 2, 0xb9babc);
            }
            g.Restore(clipState);
        }
        bool anyFinished = false;
        for (const DownloadItem& item : items) {
            if (!item.isActive()) {
                anyFinished = true;
                break;
            }
        }
        drawAquaButton(g, downloadsFolderR_, "Open folder", false, true, hoverKey_ == HoverDownloadsFolder);
        drawAquaButton(g, downloadsClearR_, "Clear list", false, anyFinished, hoverKey_ == HoverDownloadsClear);
        drawAquaButton(g, downloadsDoneR_, "Done", true, true, hoverKey_ == HoverDownloadsDone);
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
            drawAquaButton(g, dialogCancelR_, "Cancel", false, true, hoverKey_ == HoverDialogCancel);
        drawAquaButton(g, dialogOkR_, "OK", true, true, hoverKey_ == HoverDialogOk);
    }

    // ---- state -----------------------------------------------------------------------------------

    gwb::WindowsPaths paths_;
    gwb::WindowsShield shield_;
    HistoryStore history_;
    BookmarkStore bookmarks_;
    DownloadStore downloads_;
    std::shared_ptr<std::atomic<bool>> alive_;

    HWND hwnd_ = nullptr;
    HWND edit_ = nullptr;
    HFONT editFont_ = nullptr;
    bool closing_ = false;
    bool pendingShutdown_ = false;
    int width_ = 1280;
    int height_ = 800;
    int crashTabId_ = 0;
    bool lowEnd_ = false;
    bool unloadLowHardware_ = false;
    HANDLE lowMemory_ = nullptr;
    int lastBoundsTabId_ = 0;
    Rect lastBoundsRect_;
    SDL_Window* sdlWindow_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    SDL_Texture* canvas_ = nullptr;
    int canvasW_ = 0;
    int canvasH_ = 0;
    SDL_WindowID windowId_ = 0;
    bool dirty_ = false;
    Rect dirtyRect_;
    bool quit_ = false;
    struct UiTimerSlot {
        SDL_TimerID id = 0;
        unsigned long long generation = 0;
        bool active = false;
    };
    UiTimerSlot timers_[kTimerCount];

    Rect tabBarR_;
    Rect toolbarR_;
    Rect progressR_;
    Rect bannerR_;
    Rect findBarR_;
    Rect statusBarR_;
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
    int tabOffset_ = 0;
    Rect tabLeftR_;
    Rect tabRightR_;

    Rect findEditR_;
    Rect findCountR_;
    Rect findCaseR_;
    Rect findPrevR_;
    Rect findNextR_;
    Rect findDoneR_;

    Rect menuPanelR_;
    Rect menuActionRects_[MenuActionCount];
    std::vector<Rect> menuSeparators_;
    Rect shieldPanelR_;
    Rect shieldSiteR_;
    Rect shieldGlobalR_;
    Rect shieldUpdateR_;
    Rect shieldSettingsR_;
    Rect tabSearchPanelR_;
    Rect tabSearchListR_;
    Rect tabSearchEditR_;
    Rect tabSearchDoneR_;
    int tabSearchScroll_ = 0;
    std::vector<int> tabSearchIndices_;
    std::string tabSearchQuery_;
    Rect historyPanelR_;
    Rect historyListR_;
    Rect historySearchR_;
    Rect historyClearR_;
    Rect historyCloseR_;
    int historyRowHeight_ = 30;
    int historyScroll_ = 0;
    std::vector<HistoryEntry> historyEntries_;
    std::vector<HistoryEntry> historyAll_;
    std::string historyQuery_;
    std::map<std::string, std::string> scriptCache_;
    std::unique_ptr<gwb::SettingsWindow> settingsWindow_;
    Rect bookmarksPanelR_;
    Rect bookmarksListR_;
    Rect bookmarksAddR_;
    Rect bookmarksDoneR_;
    int bookmarksRowHeight_ = 44;
    int bookmarkScroll_ = 0;
    std::vector<Bookmark> bookmarkEntries_;
    Rect downloadsPanelR_;
    Rect downloadsListR_;
    Rect downloadsFolderR_;
    Rect downloadsClearR_;
    Rect downloadsDoneR_;
    int downloadsRowHeight_ = 50;
    int downloadScroll_ = 0;
    std::map<std::string, Gdiplus::Bitmap*> faviconCache_;
    std::vector<ClosedTab> closedTabs_;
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
    bool findVisible_ = false;
    std::string findQuery_;
    int findCount_ = 0;
    int findIndex_ = -1;
    bool findCase_ = false;
    std::string findStatus_;
    int hoverKey_ = HoverNone;
    Overlay overlay_ = Overlay::NoOverlay;
    DialogState dialog_;
    Focus focus_ = Focus::Web;
    EditMode editMode_ = EditMode::None;
};

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    // JavaScriptCore reads JSC_* options from the environment when WebKitWebProcess starts.
    // Apply the tuning defaults before the window (and its web process) is created; values
    // already present in the environment are kept.
    browser::util::applyJscTuningEnv();
    SDL_SetHint("SDL_WINDOWS_DPI_AWARENESS", "system");
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::string message = std::string("Could not start SDL3: ") + SDL_GetError();
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "GWB", message.c_str(), nullptr);
        CoUninitialize();
        return 1;
    }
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
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "GWB", "Could not create the browser window.", nullptr);
                exitCode = 1;
            } else {
                window.show();
                exitCode = window.run();
            }
        } catch (const std::exception& exception) {
            std::fprintf(stderr, "gwb: %s\n", exception.what());
            std::string message = std::string("gwb: ") + exception.what();
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "GWB", message.c_str(), nullptr);
            exitCode = 1;
        }
    }
    SDL_Quit();
    CoUninitialize();
    return exitCode;
}
