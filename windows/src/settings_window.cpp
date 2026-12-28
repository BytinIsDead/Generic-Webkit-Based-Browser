#include "settings_window.h"

#include "browser/json.hpp"
#include "browser/page_scripts.hpp"
#include "browser/shortcuts.hpp"
#include "browser/util.hpp"

#include <commctrl.h>
#include <windowsx.h>
#include <shellapi.h>
#include <objbase.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <vector>

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comctl32.lib")

namespace gwb {

using namespace browser;

namespace {

constexpr unsigned int kAccent = 0x2f7be8;
constexpr unsigned int kAccentTop = 0x6fb0ff;
constexpr unsigned int kAccentBottom = 0x1d56b5;
constexpr unsigned int kFocusRing = 0x6ba8f8;
constexpr unsigned int kInk = 0x1c1c1e;
constexpr unsigned int kMuted = 0x5c5d5f;

double g_settingsScale = 1.0;

int P(int value)
{
    return static_cast<int>(std::lround(static_cast<double>(value) * g_settingsScale));
}

Gdiplus::Color colorOf(unsigned int rgb, float alpha = 1.0f)
{
    float clamped = std::max(0.0f, std::min(1.0f, alpha));
    return Gdiplus::Color(static_cast<BYTE>(std::lround(clamped * 255.0f)), static_cast<BYTE>((rgb >> 16) & 0xff),
        static_cast<BYTE>((rgb >> 8) & 0xff), static_cast<BYTE>(rgb & 0xff));
}

void fillRect(Gdiplus::Graphics& g, const SettingsWindow::Rect& r, unsigned int rgb, float alpha = 1.0f)
{
    if (!r.valid())
        return;
    Gdiplus::SolidBrush brush(colorOf(rgb, alpha));
    g.FillRectangle(&brush, r.x, r.y, r.w, r.h);
}

void addRoundRect(Gdiplus::GraphicsPath& path, const SettingsWindow::Rect& r, float radius)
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

void fillRoundedRect(Gdiplus::Graphics& g, const SettingsWindow::Rect& r, int radius, unsigned int rgb, float alpha = 1.0f)
{
    if (!r.valid())
        return;
    Gdiplus::GraphicsPath path;
    addRoundRect(path, r, static_cast<float>(P(radius)));
    Gdiplus::SolidBrush brush(colorOf(rgb, alpha));
    g.FillPath(&brush, &path);
}

void fillGlossRect(Gdiplus::Graphics& g, const SettingsWindow::Rect& r, int radius, unsigned int topColor,
    unsigned int bottomColor, unsigned int borderColor = 0)
{
    if (!r.valid())
        return;
    Gdiplus::GraphicsPath path;
    addRoundRect(path, r, static_cast<float>(P(radius)));
    Gdiplus::LinearGradientBrush brush(Gdiplus::Point(r.x, r.y), Gdiplus::Point(r.x, r.y + r.h), colorOf(topColor),
        colorOf(bottomColor));
    g.FillPath(&brush, &path);
    if (borderColor != 0) {
        Gdiplus::Pen pen(colorOf(borderColor), static_cast<float>(std::max(1, P(1))));
        g.DrawPath(&pen, &path);
    }
}

Gdiplus::FontFamily* uiFontFamily()
{
    static Gdiplus::FontFamily* family = new Gdiplus::FontFamily(L"Segoe UI");
    return family;
}

Gdiplus::Font* uiFont(double logicalSize, bool bold)
{
    static std::map<int, Gdiplus::Font*> cache;
    int px = std::max(8, P(static_cast<int>(std::lround(logicalSize))));
    int key = px * 2 + (bold ? 1 : 0);
    auto it = cache.find(key);
    if (it != cache.end())
        return it->second;
    Gdiplus::Font* font = new Gdiplus::Font(uiFontFamily(), static_cast<Gdiplus::REAL>(px),
        bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    cache[key] = font;
    return font;
}

void drawText(Gdiplus::Graphics& g, const SettingsWindow::Rect& area, const std::string& text, double size, bool bold,
    unsigned int rgb, int align, int paddingLogical = 0, bool ellipsize = true)
{
    if (!area.valid() || text.empty())
        return;
    int pad = P(paddingLogical);
    Gdiplus::RectF layout(static_cast<Gdiplus::REAL>(area.x + pad), static_cast<Gdiplus::REAL>(area.y),
        static_cast<Gdiplus::REAL>(std::max(1, area.w - 2 * pad)), static_cast<Gdiplus::REAL>(area.h));
    Gdiplus::StringFormat format;
    format.SetAlignment(align == 0 ? Gdiplus::StringAlignmentNear : (align == 1 ? Gdiplus::StringAlignmentCenter : Gdiplus::StringAlignmentFar));
    format.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    format.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    if (ellipsize)
        format.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    Gdiplus::SolidBrush brush(colorOf(rgb));
    std::wstring wide = widen(text);
    g.DrawString(wide.c_str(), -1, uiFont(size, bold), layout, &format, &brush);
}

void drawWrapped(Gdiplus::Graphics& g, const SettingsWindow::Rect& area, const std::string& text, double size, unsigned int rgb)
{
    if (!area.valid() || text.empty())
        return;
    Gdiplus::RectF layout(static_cast<Gdiplus::REAL>(area.x), static_cast<Gdiplus::REAL>(area.y),
        static_cast<Gdiplus::REAL>(area.w), static_cast<Gdiplus::REAL>(area.h));
    Gdiplus::StringFormat format;
    format.SetAlignment(Gdiplus::StringAlignmentNear);
    format.SetLineAlignment(Gdiplus::StringAlignmentNear);
    format.SetTrimming(Gdiplus::StringTrimmingEllipsisWord);
    Gdiplus::SolidBrush brush(colorOf(rgb));
    std::wstring wide = widen(text);
    g.DrawString(wide.c_str(), -1, uiFont(size, false), layout, &format, &brush);
}

void drawAquaButton(Gdiplus::Graphics& g, const SettingsWindow::Rect& r, const std::string& label, bool primary, bool enabled,
    bool hovered)
{
    if (primary)
        fillGlossRect(g, r, 6, enabled ? (hovered ? 0x8cc2ff : kAccentTop) : 0xb9c7dd,
            enabled ? (hovered ? 0x2f6fd8 : kAccentBottom) : 0xa6b4c8, hovered ? kFocusRing : 0x123f88);
    else
        fillGlossRect(g, r, 6, enabled ? 0xffffff : 0xf2f2f2, enabled ? (hovered ? 0xbfe0ff : 0xd0d2d2) : 0xe4e4e4,
            hovered ? kFocusRing : 0x8a8b8c);
    drawText(g, r, label, 12.5, primary, primary ? 0xffffff : (enabled ? kInk : 0x9a9a9e), 1);
}

void drawToggle(Gdiplus::Graphics& g, const SettingsWindow::Rect& row, bool on, bool hovered)
{
    SettingsWindow::Rect pill { row.x + row.w - P(58), row.y + (row.h - P(22)) / 2, P(48), P(22) };
    if (on)
        fillGlossRect(g, pill, 11, hovered ? 0x8cc2ff : 0x5ea2ff, hovered ? 0x2f6fd8 : kAccentBottom, hovered ? kFocusRing : 0x123f88);
    else
        fillGlossRect(g, pill, 11, 0xf6f6f6, 0xc9cbcd, hovered ? kFocusRing : 0x8a8b8c);
    drawText(g, pill, on ? "ON" : "OFF", 10.5, true, on ? 0xffffff : 0x2b2b2e, 1);
}

std::string readControlText(HWND control)
{
    if (!control)
        return std::string();
    int length = GetWindowTextLengthW(control);
    if (length <= 0)
        return std::string();
    std::wstring buffer(static_cast<std::size_t>(length) + 1, L'\0');
    int copied = GetWindowTextW(control, &buffer[0], length + 1);
    if (copied <= 0)
        return std::string();
    buffer.resize(static_cast<std::size_t>(copied));
    return narrow(buffer.data(), buffer.size());
}

void setControlText(HWND control, const std::string& text)
{
    if (!control)
        return;
    SetWindowTextW(control, widen(text).c_str());
}

const char* kSectionLabels[8] = { "General", "Appearance", "Privacy", "Shield", "Tabs", "Downloads", "Shortcuts", "About" };
const char* kSearchEngineNames[] = { "Google", "Bing", "DuckDuckGo", "Brave", "Startpage", "Ecosia" };

std::string searchEngineLabel(SearchEngine engine)
{
    int index = static_cast<int>(engine);
    if (index < 0 || index >= 6)
        return "Google";
    return kSearchEngineNames[index];
}

} // namespace

SettingsWindow::SettingsWindow(WindowsShield& shield, Callbacks callbacks)
    : shield_(shield)
    , callbacks_(std::move(callbacks))
{
}

SettingsWindow::~SettingsWindow()
{
    destroy();
}

bool SettingsWindow::create(HWND owner)
{
    if (sdlWindow_)
        return true;
    owner_ = owner;
    SDL_DisplayID display = SDL_GetPrimaryDisplay();
    SDL_Rect work = { 0, 0, 1280, 800 };
    if (display)
        SDL_GetDisplayUsableBounds(display, &work);
    int workW = work.w > 0 ? work.w : 1280;
    int workH = work.h > 0 ? work.h : 800;
    int w = std::max(P(560), std::min(P(760), workW - P(40)));
    int h = std::max(P(420), std::min(P(560), workH - P(40)));
    sdlWindow_ = SDL_CreateWindow("GWB Settings", w, h, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN);
    if (!sdlWindow_)
        return false;
    SDL_SetWindowMinimumSize(sdlWindow_, P(560), P(420));
    SDL_SetWindowPosition(sdlWindow_, work.x + (workW - w) / 2, work.y + (workH - h) / 2);
    SDL_PropertiesID properties = SDL_GetWindowProperties(sdlWindow_);
    hwnd_ = static_cast<HWND>(SDL_GetPointerProperty(properties, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    if (!hwnd_) {
        SDL_DestroyWindow(sdlWindow_);
        sdlWindow_ = nullptr;
        return false;
    }
    if (owner_)
        SetWindowLongPtrW(hwnd_, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(owner_));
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
    int pixelW = 0;
    int pixelH = 0;
    SDL_GetWindowSizeInPixels(sdlWindow_, &pixelW, &pixelH);
    width_ = std::max(1, pixelW);
    height_ = std::max(1, pixelH);
    HINSTANCE instance = GetModuleHandleW(nullptr);
    font_ = CreateFontW(-P(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    auto makeEdit = [this, instance](DWORD style) {
        HWND edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | style, 0, 0, P(10), P(10), hwnd_, nullptr, instance, nullptr);
        if (edit) {
            SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
            SendMessageW(edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(P(4), P(4)));
            SetWindowSubclass(edit, &SettingsWindow::editSubclassProc, 1, reinterpret_cast<DWORD_PTR>(this));
            ShowWindow(edit, SW_HIDE);
        }
        return edit;
    };
    homepageEdit_ = makeEdit(ES_AUTOHSCROLL);
    userAgentEdit_ = makeEdit(ES_AUTOHSCROLL);
    downloadDirEdit_ = makeEdit(ES_AUTOHSCROLL);
    trustedEdit_ = makeEdit(ES_AUTOHSCROLL);
    myFiltersEdit_ = makeEdit(ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | WS_VSCROLL);
    loadEditsFromSettings();
    return true;
}

void SettingsWindow::destroy()
{
    if (sdlWindow_) {
        SDL_Window* window = sdlWindow_;
        sdlWindow_ = nullptr;
        hwnd_ = nullptr;
        homepageEdit_ = userAgentEdit_ = downloadDirEdit_ = myFiltersEdit_ = trustedEdit_ = nullptr;
        releaseCanvas();
        if (renderer_) {
            Gdiplus::ReleaseRenderer(renderer_);
            SDL_DestroyRenderer(renderer_);
            renderer_ = nullptr;
        }
        SDL_DestroyWindow(window);
    } else if (renderer_) {
        Gdiplus::ReleaseRenderer(renderer_);
        SDL_DestroyRenderer(renderer_);
        renderer_ = nullptr;
    }
    if (font_) {
        DeleteObject(font_);
        font_ = nullptr;
    }
    releaseCanvas();
    hwnd_ = nullptr;
    homepageEdit_ = userAgentEdit_ = downloadDirEdit_ = myFiltersEdit_ = trustedEdit_ = nullptr;
}

bool SettingsWindow::isVisible() const
{
    return sdlWindow_ && !(SDL_GetWindowFlags(sdlWindow_) & SDL_WINDOW_HIDDEN);
}

void SettingsWindow::show(const std::string& section)
{
    if (!hwnd_ && !create(owner_))
        return;
    if (!section.empty()) {
        Section wanted = General;
        for (int i = 0; i < SectionCount; ++i) {
            std::string label = util::toLower(kSectionLabels[i]);
            if (section == label) {
                wanted = static_cast<Section>(i);
                break;
            }
        }
        if (wanted == Shield)
            shieldTab_ = ListsTab;
        if (wanted != section_)
            commitFields();
        section_ = wanted;
    }
    loadEditsFromSettings();
    statusMessage_.clear();
    SDL_ShowWindow(sdlWindow_);
    if (SDL_GetWindowFlags(sdlWindow_) & SDL_WINDOW_MINIMIZED)
        SDL_RestoreWindow(sdlWindow_);
    SDL_RaiseWindow(sdlWindow_);
    updateEditVisibility();
    layout();
    invalidate();
    if (section_ == General && homepageEdit_)
        SetFocus(homepageEdit_);
    else if (hwnd_)
        SetFocus(hwnd_);
}

void SettingsWindow::hide()
{
    if (!sdlWindow_)
        return;
    commitFields();
    SDL_HideWindow(sdlWindow_);
}

void SettingsWindow::notifyChanged()
{
    if (isVisible()) {
        loadEditsFromSettings();
        layout();
        invalidate();
    }
}

void SettingsWindow::invalidate()
{
    if (sdlWindow_)
        dirty_ = true;
}

void SettingsWindow::loadEditsFromSettings()
{
    const Settings& s = shield_.settings;
    if (homepageEdit_ && GetFocus() != homepageEdit_)
        setControlText(homepageEdit_, s.homepage.empty() ? std::string("about:start") : s.homepage);
    if (userAgentEdit_ && GetFocus() != userAgentEdit_)
        setControlText(userAgentEdit_, s.userAgent);
    if (downloadDirEdit_ && GetFocus() != downloadDirEdit_)
        setControlText(downloadDirEdit_, s.downloadDirectory);
    if (myFiltersEdit_) {
        std::string path = util::pathJoin(shield_.filtersDir(), "my-filters.txt");
        std::string text;
        if (util::fileExists(path))
            util::readFile(path, text);
        if (GetFocus() != myFiltersEdit_)
            setControlText(myFiltersEdit_, text);
    }
}

void SettingsWindow::commitFields()
{
    Settings& s = shield_.settings;
    bool changed = false;
    if (homepageEdit_) {
        std::string homepage = util::trim(readControlText(homepageEdit_));
        if (homepage.empty())
            homepage = "about:start";
        if (homepage != s.homepage) {
            s.homepage = homepage;
            changed = true;
        }
    }
    if (userAgentEdit_) {
        std::string ua = sanitizeUserAgent(readControlText(userAgentEdit_));
        if (ua != s.userAgent) {
            s.userAgent = ua;
            changed = true;
        }
    }
    if (downloadDirEdit_) {
        std::string dir = util::trim(readControlText(downloadDirEdit_));
        if (dir != s.downloadDirectory) {
            s.downloadDirectory = dir;
            changed = true;
        }
    }
    if (changed) {
        shield_.saveSettings();
        if (callbacks_.onApplySettings)
            callbacks_.onApplySettings();
    }
}

void SettingsWindow::updateEditVisibility()
{
    auto showIf = [](HWND edit, bool visible) {
        if (!edit)
            return;
        ShowWindow(edit, visible ? SW_SHOW : SW_HIDE);
    };
    showIf(homepageEdit_, section_ == General);
    showIf(userAgentEdit_, section_ == General);
    showIf(downloadDirEdit_, section_ == Downloads);
    showIf(myFiltersEdit_, section_ == Shield && shieldTab_ == FiltersTab);
    showIf(trustedEdit_, section_ == Shield && shieldTab_ == TrustedTab);
}

void SettingsWindow::changeSection(Section section)
{
    if (section == section_)
        return;
    commitFields();
    section_ = section;
    statusMessage_.clear();
    loadEditsFromSettings();
    updateEditVisibility();
    layout();
    invalidate();
}

void SettingsWindow::changeShieldTab(ShieldTab tab)
{
    if (tab == shieldTab_)
        return;
    shieldTab_ = tab;
    trustedScroll_ = 0;
    statusMessage_.clear();
    loadEditsFromSettings();
    updateEditVisibility();
    layout();
    invalidate();
}

void SettingsWindow::addTrusted(const std::string& raw)
{
    std::string domain = normalizeBlockerDomain(raw);
    if (domain.empty()) {
        statusMessage_ = "Enter a valid domain (for example example.com).";
        invalidate();
        return;
    }
    if (shield_.settings.setBlockerAllowed(domain, true)) {
        shield_.saveSettings();
        statusMessage_ = "Trusted site added: " + domain;
        if (callbacks_.onShieldReload)
            callbacks_.onShieldReload();
    } else if (shield_.settings.isBlockerAllowed(domain)) {
        statusMessage_ = domain + " is already trusted.";
    } else {
        statusMessage_ = "The trusted sites list is full.";
    }
    if (trustedEdit_)
        setControlText(trustedEdit_, std::string());
    invalidate();
}

void SettingsWindow::removeTrusted(const std::string& domain)
{
    if (shield_.settings.setBlockerAllowed(domain, false)) {
        shield_.saveSettings();
        statusMessage_ = "Trusted site removed: " + domain;
        if (callbacks_.onShieldReload)
            callbacks_.onShieldReload();
    }
    layout();
    invalidate();
}

void SettingsWindow::saveMyFilters()
{
    std::string text = myFiltersEdit_ ? readControlText(myFiltersEdit_) : std::string();
    if (!text.empty() && text.back() != '\n')
        text.push_back('\n');
    std::string dir = shield_.filtersDir();
    util::ensureDir(dir);
    std::string path = util::pathJoin(dir, "my-filters.txt");
    if (util::writeFileAtomic(path, text)) {
        statusMessage_ = "My filters saved. Lists are recompiling...";
        if (callbacks_.onShieldReload)
            callbacks_.onShieldReload();
    } else {
        statusMessage_ = "Could not write my-filters.txt.";
    }
    invalidate();
}

void SettingsWindow::openFolder(const std::string& path)
{
    if (path.empty())
        return;
    ShellExecuteW(nullptr, L"open", widen(path).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void SettingsWindow::layout()
{
    if (!sdlWindow_)
        return;
    int pixelW = 0;
    int pixelH = 0;
    SDL_GetWindowSizeInPixels(sdlWindow_, &pixelW, &pixelH);
    width_ = std::max(1, pixelW);
    height_ = std::max(1, pixelH);
    int sidebarW = P(150);
    int pad = P(18);
    contentR_ = { sidebarW + pad, pad, std::max(P(200), width_ - sidebarW - pad * 2), std::max(P(200), height_ - pad * 2) };
    titleR_ = { contentR_.x, contentR_.y, contentR_.w, P(30) };
    int footerY = height_ - P(46);
    doneR_ = { width_ - pad - P(96), footerY, P(96), P(30) };
    statusR_ = { contentR_.x, footerY, std::max(P(60), width_ - sidebarW - pad * 3 - P(96)), P(30) };
    for (int i = 0; i < SectionCount; ++i)
        sidebarR_[i] = { 0, P(14) + i * P(34), sidebarW, P(32) };
    for (int i = 0; i < kMaxRows; ++i)
        rowR_[i] = Rect();
    for (int i = 0; i < 6; ++i)
        buttonR_[i] = Rect();
    for (int i = 0; i < 3; ++i)
        shieldTabR_[i] = Rect();
    for (int i = 0; i < 4; ++i)
        smallButtonR_[i] = Rect();
    homepageR_ = userAgentR_ = downloadDirR_ = myFiltersR_ = trustedR_ = Rect();
    fontMinusR_ = fontPlusR_ = zoomMinusR_ = zoomPlusR_ = Rect();
    visibleTrusted_.clear();
    trustedVisibleCount_ = 0;
    rowCount_ = 0;

    int x = contentR_.x;
    int w = contentR_.w;
    int y = contentR_.y + P(40);
    int rowH = P(36);
    auto addRow = [&]() {
        if (rowCount_ >= kMaxRows)
            return Rect();
        Rect r { x, y, w, rowH };
        rowR_[rowCount_++] = r;
        y += rowH;
        return r;
    };
    auto moveEdit = [](HWND edit, const Rect& r, bool visible) {
        if (!edit)
            return;
        MoveWindow(edit, r.x, r.y, std::max(P(10), r.w), std::max(P(10), r.h), TRUE);
        ShowWindow(edit, visible ? SW_SHOW : SW_HIDE);
    };

    const Settings& s = shield_.settings;
    switch (section_) {
    case General: {
        addRow();
        smallButtonR_[0] = { x + w - P(300), rowR_[0].y + P(4), P(300), rowR_[0].h - P(8) };
        Rect r = addRow();
        homepageR_ = { x + w - P(300), r.y + P(4), P(300), r.h - P(8) };
        r = addRow();
        userAgentR_ = { x + w - P(300), r.y + P(4), P(300), r.h - P(8) };
        addRow();
        addRow();
        addRow();
        buttonR_[0] = { x, y + P(8), P(160), P(30) };
        moveEdit(homepageEdit_, Rect { homepageR_.x + P(6), homepageR_.y + P(4), homepageR_.w - P(12), homepageR_.h - P(8) }, true);
        moveEdit(userAgentEdit_, Rect { userAgentR_.x + P(6), userAgentR_.y + P(4), userAgentR_.w - P(12), userAgentR_.h - P(8) }, true);
        moveEdit(downloadDirEdit_, Rect(), false);
        moveEdit(myFiltersEdit_, Rect(), false);
        moveEdit(trustedEdit_, Rect(), false);
        break;
    }
    case Appearance: {
        addRow();
        Rect r = addRow();
        smallButtonR_[0] = { x + w - P(150), r.y + P(4), P(150), r.h - P(8) };
        r = addRow();
        fontMinusR_ = { x + w - P(96), r.y + P(4), P(28), r.h - P(8) };
        fontPlusR_ = { x + w - P(30), r.y + P(4), P(28), r.h - P(8) };
        r = addRow();
        zoomMinusR_ = { x + w - P(96), r.y + P(4), P(28), r.h - P(8) };
        zoomPlusR_ = { x + w - P(30), r.y + P(4), P(28), r.h - P(8) };
        moveEdit(homepageEdit_, Rect(), false);
        moveEdit(userAgentEdit_, Rect(), false);
        moveEdit(downloadDirEdit_, Rect(), false);
        moveEdit(myFiltersEdit_, Rect(), false);
        moveEdit(trustedEdit_, Rect(), false);
        break;
    }
    case Privacy: {
        for (int i = 0; i < 5; ++i)
            addRow();
        moveEdit(homepageEdit_, Rect(), false);
        moveEdit(userAgentEdit_, Rect(), false);
        moveEdit(downloadDirEdit_, Rect(), false);
        moveEdit(myFiltersEdit_, Rect(), false);
        moveEdit(trustedEdit_, Rect(), false);
        break;
    }
    case Shield: {
        int tabY = contentR_.y + P(36);
        int tabW = std::min(P(130), (w - P(8)) / 3);
        for (int i = 0; i < 3; ++i)
            shieldTabR_[i] = { x + i * (tabW + P(4)), tabY, tabW, P(28) };
        y = tabY + P(40);
        if (shieldTab_ == ListsTab) {
            buttonR_[0] = { x, footerY - P(42), P(170), P(30) };
            buttonR_[1] = { x + P(178), footerY - P(42), P(170), P(30) };
        } else if (shieldTab_ == FiltersTab) {
            myFiltersR_ = { x, y + P(22), w, std::max(P(80), footerY - P(46) - (y + P(22))) };
            buttonR_[0] = { x, footerY - P(42), P(130), P(30) };
        } else {
            trustedR_ = { x, y + P(26), P(260), P(28) };
            buttonR_[0] = { trustedR_.x + trustedR_.w + P(8), y + P(26), P(70), P(28) };
            buttonR_[1] = { buttonR_[0].x + buttonR_[0].w + P(8), y + P(26), P(150), P(28) };
            int listY = shieldTabR_[0].y + shieldTabR_[0].h + P(98);
            int maxRows = std::max(1, (footerY - P(48) - listY) / P(30));
            int count = static_cast<int>(s.blockerAllowlist.size());
            if (trustedScroll_ > std::max(0, count - maxRows))
                trustedScroll_ = std::max(0, count - maxRows);
            for (int i = 0; i < kMaxTrustedVisible && i < maxRows && trustedScroll_ + i < count; ++i) {
                int listRowY = listY + i * P(30);
                visibleTrusted_.push_back(s.blockerAllowlist[static_cast<std::size_t>(trustedScroll_ + i)]);
                trustedRemoveR_[i] = { x + w - P(78), listRowY + P(2), P(70), P(24) };
            }
            trustedVisibleCount_ = static_cast<int>(visibleTrusted_.size());
        }
        Rect editArea = myFiltersR_.valid() ? myFiltersR_ : Rect();
        if (shieldTab_ == FiltersTab && editArea.valid())
            moveEdit(myFiltersEdit_, Rect { editArea.x + P(4), editArea.y + P(4), editArea.w - P(8), editArea.h - P(8) }, true);
        else
            moveEdit(myFiltersEdit_, Rect(), false);
        if (shieldTab_ == TrustedTab && trustedR_.valid())
            moveEdit(trustedEdit_, Rect { trustedR_.x + P(6), trustedR_.y + P(4), trustedR_.w - P(12), trustedR_.h - P(8) }, true);
        else
            moveEdit(trustedEdit_, Rect(), false);
        moveEdit(homepageEdit_, Rect(), false);
        moveEdit(userAgentEdit_, Rect(), false);
        moveEdit(downloadDirEdit_, Rect(), false);
        break;
    }
    case Tabs: {
        addRow();
        buttonR_[0] = { x, y + P(64), P(200), P(30) };
        moveEdit(homepageEdit_, Rect(), false);
        moveEdit(userAgentEdit_, Rect(), false);
        moveEdit(downloadDirEdit_, Rect(), false);
        moveEdit(myFiltersEdit_, Rect(), false);
        moveEdit(trustedEdit_, Rect(), false);
        break;
    }
    case Downloads: {
        Rect r = addRow();
        downloadDirR_ = { x + P(150), r.y + P(4), w - P(150), r.h - P(8) };
        buttonR_[0] = { x, y + P(12), P(160), P(30) };
        moveEdit(downloadDirEdit_, Rect { downloadDirR_.x + P(6), downloadDirR_.y + P(4), downloadDirR_.w - P(12), downloadDirR_.h - P(8) }, true);
        moveEdit(homepageEdit_, Rect(), false);
        moveEdit(userAgentEdit_, Rect(), false);
        moveEdit(myFiltersEdit_, Rect(), false);
        moveEdit(trustedEdit_, Rect(), false);
        break;
    }
    default:
        moveEdit(homepageEdit_, Rect(), false);
        moveEdit(userAgentEdit_, Rect(), false);
        moveEdit(downloadDirEdit_, Rect(), false);
        moveEdit(myFiltersEdit_, Rect(), false);
        moveEdit(trustedEdit_, Rect(), false);
        break;
    }
}

void SettingsWindow::releaseCanvas()
{
    if (canvas_) {
        SDL_DestroyTexture(canvas_);
        canvas_ = nullptr;
    }
    canvasW_ = 0;
    canvasH_ = 0;
}

void SettingsWindow::paint()
{
    if (!renderer_ || !sdlWindow_ || width_ <= 0 || height_ <= 0)
        return;
    if (!canvas_ || canvasW_ != width_ || canvasH_ != height_) {
        releaseCanvas();
        int canvasW = std::max(1, width_);
        int canvasH = std::max(1, height_);
        canvas_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, canvasW, canvasH);
        if (canvas_) {
            SDL_SetTextureBlendMode(canvas_, SDL_BLENDMODE_NONE);
            canvasW_ = canvasW;
            canvasH_ = canvasH;
        }
    }
    if (!canvas_) {
        dirty_ = false;
        return;
    }
    dirty_ = false;
    if (!SDL_SetRenderTarget(renderer_, canvas_))
        return;
    const Settings& s = shield_.settings;
    int footerY = height_ - P(46);
    {
        Gdiplus::Graphics g(renderer_);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
        fillRect(g, Rect { 0, 0, width_, height_ }, 0xe9eaea);
        // Sidebar: Safari-style brushed grey column.
        Gdiplus::LinearGradientBrush sideBrush(Gdiplus::Point(0, 0), Gdiplus::Point(P(150), 0), colorOf(0xdadcdc), colorOf(0xc6c8c8));
        g.FillRectangle(&sideBrush, 0, 0, P(150), height_);
        fillRect(g, Rect { P(150) - 1, 0, 1, height_ }, 0x9a9b9c);
        drawText(g, Rect { P(14), P(14), P(120), P(26) }, "Settings", 15.0, true, kInk, 0, P(2));
        for (int i = 0; i < SectionCount; ++i) {
            bool active = section_ == static_cast<Section>(i);
            bool hovered = hoverKey_ == HoverSectionBase + i;
            Rect r = sidebarR_[i];
            if (active)
                fillGlossRect(g, Rect { r.x + P(6), r.y, r.w - P(12), r.h }, 6, 0x6fb0ff, 0x2f6fd8, 0x123f88);
            else if (hovered)
                fillGlossRect(g, Rect { r.x + P(6), r.y, r.w - P(12), r.h }, 6, 0xffffff, 0xe1e3e3, 0x9a9b9c);
            drawText(g, r, kSectionLabels[i], 12.5, active, active ? 0xffffff : kInk, 0, P(18));
        }

        // Content panel.
        fillRoundedRect(g, contentR_, 10, 0xffffff);
        Gdiplus::GraphicsPath contentPath;
        addRoundRect(contentPath, contentR_, static_cast<float>(P(10)));
        Gdiplus::Pen contentPen(colorOf(0xb0b1b3), static_cast<float>(std::max(1, P(1))));
        g.DrawPath(&contentPen, &contentPath);
        drawText(g, titleR_, kSectionLabels[static_cast<int>(section_)], 16.5, true, kInk, 0, P(2));
        fillRect(g, Rect { contentR_.x + P(12), contentR_.y + P(34), contentR_.w - P(24), 1 }, 0xdcdcde);

        int x = contentR_.x;
        int w = contentR_.w;
        auto drawRowBase = [&](int index, const std::string& label) -> Rect {
            if (index >= rowCount_)
                return Rect();
            Rect r = rowR_[index];
            if (hoverKey_ == HoverRowBase + index)
                fillRect(g, r, 0xeaf3ff);
            drawText(g, r, label, 12.5, false, kInk, 0, P(8));
            return r;
        };
        auto drawEditField = [&](const Rect& r, bool focused) {
            fillGlossRect(g, r, 6, 0xffffff, 0xf4f4f4, focused ? kFocusRing : 0xb5b6b8);
        };
        auto drawBigRowValue = [&](const Rect& r, const std::string& value) {
            fillGlossRect(g, r, 6, 0xffffff, 0xf4f4f4, 0x8a8b8c);
            drawText(g, r, value, 12.5, false, kAccent, 1, P(6));
        };

        switch (section_) {
        case General: {
            drawRowBase(0, "Search engine");
            drawBigRowValue(smallButtonR_[0], searchEngineLabel(s.searchEngine) + "  " + std::string(u8"\u203A"));
            drawRowBase(1, "Homepage");
            Rect hp = homepageR_;
            drawEditField(hp, GetFocus() == homepageEdit_);
            if (GetFocus() != homepageEdit_ && s.homepage.empty())
                drawText(g, hp, "about:start", 12.5, false, 0x8a8a8e, 0, P(8));
            drawRowBase(2, "Custom User-Agent");
            drawEditField(userAgentR_, GetFocus() == userAgentEdit_);
            if (GetFocus() != userAgentEdit_ && s.userAgent.empty())
                drawText(g, userAgentR_, "(default)", 12.5, false, 0x8a8a8e, 0, P(8));
            drawRowBase(3, "Restore session on start");
            drawToggle(g, rowR_[3], s.restoreSession, hoverKey_ == HoverRowBase + 3);
            drawRowBase(4, "Clear history on exit");
            drawToggle(g, rowR_[4], s.clearOnExit, hoverKey_ == HoverRowBase + 4);
            drawRowBase(5, "Show full URL in address field");
            drawToggle(g, rowR_[5], s.showFullUrl, hoverKey_ == HoverRowBase + 5);
            drawAquaButton(g, buttonR_[0], "Clear history now", false, true, hoverKey_ == HoverButtonBase + 0);
            break;
        }
        case Appearance: {
            drawRowBase(0, "Bookmarks bar on Start Page");
            drawToggle(g, rowR_[0], s.bookmarksBarVisible, hoverKey_ == HoverRowBase + 0);
            drawRowBase(1, "Reader theme");
            drawBigRowValue(smallButtonR_[0], s.readerTheme + "  " + std::string(u8"\u203A"));
            drawRowBase(2, "Reader font size");
            drawText(g, Rect { rowR_[2].x + rowR_[2].w - P(190), rowR_[2].y, P(84), rowR_[2].h }, std::to_string(s.readerFontSize) + "%", 12.5, false, kInk, 2);
            drawAquaButton(g, fontMinusR_, u8"\u2212", false, s.readerFontSize > 70, hoverKey_ == HoverButtonBase + 1);
            drawAquaButton(g, fontPlusR_, "+", false, s.readerFontSize < 200, hoverKey_ == HoverButtonBase + 2);
            drawRowBase(3, "Default page zoom");
            drawText(g, Rect { rowR_[3].x + rowR_[3].w - P(190), rowR_[3].y, P(84), rowR_[3].h },
                std::to_string(static_cast<int>(std::lround(s.defaultZoom * 100.0))) + "%", 12.5, false, kInk, 2);
            drawAquaButton(g, zoomMinusR_, u8"\u2212", false, s.defaultZoom > 0.51, hoverKey_ == HoverButtonBase + 3);
            drawAquaButton(g, zoomPlusR_, "+", false, s.defaultZoom < 2.99, hoverKey_ == HoverButtonBase + 4);
            break;
        }
        case Privacy: {
            drawRowBase(0, "Enable JavaScript");
            drawToggle(g, rowR_[0], s.enableJavaScript, hoverKey_ == HoverRowBase + 0);
            drawRowBase(1, "Block pop-ups");
            drawToggle(g, rowR_[1], s.blockPopups, hoverKey_ == HoverRowBase + 1);
            drawRowBase(2, "Block cross-site tracking");
            drawToggle(g, rowR_[2], s.blockCrossSiteTracking, hoverKey_ == HoverRowBase + 2);
            drawRowBase(3, "HTTPS-Only mode (upgrade http:// to https://)");
            drawToggle(g, rowR_[3], s.httpsOnly, hoverKey_ == HoverRowBase + 3);
            drawRowBase(4, "Extended cosmetic filtering (procedural filters, scriptlets)");
            drawToggle(g, rowR_[4], s.enableCosmeticFiltering, hoverKey_ == HoverRowBase + 4);
            break;
        }
        case Shield: {
            static const char* tabs[3] = { "Filter lists", "My filters", "Trusted sites" };
            for (int i = 0; i < 3; ++i) {
                bool active = shieldTab_ == static_cast<ShieldTab>(i);
                bool hovered = hoverKey_ == HoverShieldTabBase + i;
                if (active)
                    fillGlossRect(g, shieldTabR_[i], 6, 0x8cc2ff, kAccentBottom, 0x123f88);
                else
                    fillGlossRect(g, shieldTabR_[i], 6, hovered ? 0xffffff : 0xf2f3f3, hovered ? 0xd9ecff : 0xd6d7d8, hovered ? kFocusRing : 0x8a8b8c);
                drawText(g, shieldTabR_[i], tabs[i], 12.0, active, active ? 0xffffff : kInk, 1);
            }
            int tabBottom = shieldTabR_[0].y + shieldTabR_[0].h;
            if (shieldTab_ == ListsTab) {
                Rect toggleRow { x, tabBottom + P(10), w, P(32) };
                drawText(g, toggleRow, "GWB Shield (content blocker)", 12.5, false, kInk, 0, P(8));
                drawToggle(g, toggleRow, s.enableContentBlocker, hoverKey_ == HoverButtonBase + 10);
                Rect toggleRow2 { x, tabBottom + P(42), w, P(32) };
                drawText(g, toggleRow2, "Extended cosmetic filtering", 12.5, false, kInk, 0, P(8));
                drawToggle(g, toggleRow2, s.enableCosmeticFiltering, hoverKey_ == HoverButtonBase + 11);
                Rect stats { x + P(4), tabBottom + P(82), w - P(8), std::max(P(40), footerY - P(88) - (tabBottom + P(82))) };
                drawWrapped(g, stats, shield_.statsSummary(), 11.5, 0x2c2c2e);
                drawAquaButton(g, buttonR_[0], shield_.updateInProgress() ? u8"Updating\u2026" : "Update filter lists", true, true,
                    hoverKey_ == HoverButtonBase + 0);
                drawAquaButton(g, buttonR_[1], "Open filters folder", false, true, hoverKey_ == HoverButtonBase + 1);
            } else if (shieldTab_ == FiltersTab) {
                drawText(g, Rect { x, tabBottom + P(8), w, P(20) },
                    "One filter per line (Adblock Plus / uBlock Origin syntax). Saved to filters/my-filters.txt and applied immediately.", 11.5,
                    false, kMuted, 0, P(2), false);
                drawEditField(myFiltersR_, GetFocus() == myFiltersEdit_);
                drawAquaButton(g, buttonR_[0], "Save and apply", true, true, hoverKey_ == HoverButtonBase + 0);
            } else {
                drawText(g, Rect { x, tabBottom + P(6), w, P(20) }, "Sites where GWB Shield is turned off (domain and all subdomains):", 12.0, false, kInk, 0, P(2));
                drawEditField(trustedR_, GetFocus() == trustedEdit_);
                if (GetFocus() != trustedEdit_)
                    drawText(g, trustedR_, "example.com", 12.5, false, 0x8a8a8e, 0, P(8));
                drawAquaButton(g, buttonR_[0], "Add", false, true, hoverKey_ == HoverButtonBase + 0);
                drawAquaButton(g, buttonR_[1], "Trust current site", false, true, hoverKey_ == HoverButtonBase + 1);
                if (s.blockerAllowlist.empty()) {
                    drawText(g, Rect { x + P(2), tabBottom + P(104), w, P(24) }, "No trusted sites yet.", 12.0, false, kMuted, 0, P(2));
                }
                for (int i = 0; i < trustedVisibleCount_; ++i) {
                    Rect row { x, tabBottom + P(98) + i * P(30), w, P(28) };
                    drawText(g, row, visibleTrusted_[static_cast<std::size_t>(i)], 12.5, false, kInk, 0, P(4));
                    fillRect(g, Rect { row.x, row.y + row.h - 1, row.w, 1 }, 0xe3e3e4);
                    drawAquaButton(g, trustedRemoveR_[i], "Remove", false, true, hoverKey_ == HoverTrustedRemoveBase + i);
                }
                if (static_cast<int>(s.blockerAllowlist.size()) > trustedVisibleCount_ + trustedScroll_)
                    drawText(g, Rect { x, contentR_.y + contentR_.h - P(92), w, P(18) }, "Scroll for more sites", 10.5, false, kMuted, 0, P(2));
            }
            break;
        }
        case Tabs: {
            drawRowBase(0, "Unload idle background tabs");
            drawToggle(g, rowR_[0], s.sleepBackgroundTabs, hoverKey_ == HoverRowBase + 0);
            std::string info = "Background tabs are unloaded after 2 minutes on low-end hardware (fewer than 2 CPU cores or 4 GB RAM or less) "
                               "and after 15 minutes otherwise. Unloaded tabs reload when selected again.";
            drawWrapped(g, Rect { x + P(2), rowR_[0].y + rowR_[0].h + P(10), w - P(4), P(60) }, info, 12.0, kMuted);
            drawAquaButton(g, buttonR_[0], "Unload background tabs now", false, true, hoverKey_ == HoverButtonBase + 0);
            break;
        }
        case Downloads: {
            drawRowBase(0, "Download folder");
            drawEditField(downloadDirR_, GetFocus() == downloadDirEdit_);
            if (GetFocus() != downloadDirEdit_ && s.downloadDirectory.empty())
                drawText(g, downloadDirR_, "(default Downloads folder)", 12.5, false, 0x8a8a8e, 0, P(8));
            drawAquaButton(g, buttonR_[0], "Open folder", false, true, hoverKey_ == HoverButtonBase + 0);
            break;
        }
        case Shortcuts: {
            const auto& actions = shortcutActions();
            int colW = std::max(P(150), (w - P(16)) / 2);
            int rowH = P(23);
            int perCol = std::max(1, (footerY - P(10) - (contentR_.y + P(42))) / rowH);
            for (std::size_t i = 0; i < actions.size(); ++i) {
                int col = static_cast<int>(i) / perCol;
                int line = static_cast<int>(i) % perCol;
                if (col > 1)
                    break;
                std::string spec = s.shortcutFor(actions[i].id);
                std::string display = displayShortcut(spec, "windows");
                Rect row { x + col * colW, contentR_.y + P(42) + line * rowH, colW - P(8), rowH };
                drawText(g, row, actions[i].label, 11.5, false, kInk, 0, P(2));
                drawText(g, Rect { row.x + row.w - P(90), row.y, P(90), row.h }, display, 11.0, false, kAccent, 2);
            }
            break;
        }
        case About: {
            std::string about = "GWB \u2014 a lean WebKit browser with an old-Safari look.\n\n"
                "Engine: WebKit (WinCairo) with JIT enabled.\n"
                "Blocker: GWB Shield with uBlock Origin syntax: network and cosmetic filters, procedural selectors, "
                "style and HTML filters, scriptlets, exceptions, hosts-file lines, $badfilter and filter-list updates.\n\n"
                "Data folder: " + shield_.paths().dataDir + "\n"
                "Filter lists folder: " + shield_.filtersDir() + "\n\n"
                "Settings open in this separate window. Ctrl+, opens it; Ctrl+Shift+A searches tabs; Alt+Shift+D duplicates the tab.";
            drawWrapped(g, Rect { x + P(4), contentR_.y + P(44), w - P(8), std::max(P(60), footerY - P(12) - (contentR_.y + P(44))) },
                about, 12.5, kInk);
            break;
        }
        default:
            break;
        }

        if (!statusMessage_.empty())
            drawText(g, statusR_, statusMessage_, 11.5, false, kMuted, 0, P(2));
        drawAquaButton(g, doneR_, "Done", true, true, hoverKey_ == HoverDone);
    }
    SDL_SetRenderTarget(renderer_, nullptr);
    SDL_SetRenderClipRect(renderer_, nullptr);
    SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
    SDL_RenderClear(renderer_);
    SDL_RenderTexture(renderer_, canvas_, nullptr, nullptr);
    SDL_RenderPresent(renderer_);
}

void SettingsWindow::renderIfNeeded()
{
    if (dirty_)
        paint();
}

int SettingsWindow::hoverAt(int x, int y)
{
    if (doneR_.contains(x, y))
        return HoverDone;
    for (int i = 0; i < SectionCount; ++i) {
        if (sidebarR_[i].contains(x, y))
            return HoverSectionBase + i;
    }
    if (section_ == Shield) {
        for (int i = 0; i < 3; ++i) {
            if (shieldTabR_[i].contains(x, y))
                return HoverShieldTabBase + i;
        }
        if (shieldTab_ == ListsTab) {
            Rect toggleRow { contentR_.x, shieldTabR_[0].y + shieldTabR_[0].h + P(10), contentR_.w, P(32) };
            if (toggleRow.contains(x, y))
                return HoverButtonBase + 10;
            Rect toggleRow2 { contentR_.x, shieldTabR_[0].y + shieldTabR_[0].h + P(42), contentR_.w, P(32) };
            if (toggleRow2.contains(x, y))
                return HoverButtonBase + 11;
        }
        for (int i = 0; i < trustedVisibleCount_; ++i) {
            if (trustedRemoveR_[i].contains(x, y))
                return HoverTrustedRemoveBase + i;
        }
    }
    for (int i = 0; i < rowCount_; ++i) {
        if (rowR_[i].contains(x, y)) {
            bool clickable = false;
            if (section_ == General)
                clickable = i == 0 || i >= 3;
            else if (section_ == Appearance)
                clickable = true;
            else if (section_ == Privacy)
                clickable = true;
            else if (section_ == Tabs)
                clickable = i == 0;
            if (clickable)
                return HoverRowBase + i;
        }
    }
    for (int i = 0; i < 6; ++i) {
        if (buttonR_[i].contains(x, y))
            return HoverButtonBase + i;
    }
    if (section_ == Appearance) {
        if (fontMinusR_.contains(x, y))
            return HoverButtonBase + 1;
        if (fontPlusR_.contains(x, y))
            return HoverButtonBase + 2;
        if (zoomMinusR_.contains(x, y))
            return HoverButtonBase + 3;
        if (zoomPlusR_.contains(x, y))
            return HoverButtonBase + 4;
    }
    return HoverNone;
}

void SettingsWindow::handleClick(int x, int y)
{
    Settings& s = shield_.settings;
    int hover = hoverAt(x, y);
    if (doneR_.contains(x, y)) {
        hide();
        return;
    }
    for (int i = 0; i < SectionCount; ++i) {
        if (sidebarR_[i].contains(x, y)) {
            changeSection(static_cast<Section>(i));
            return;
        }
    }
    if (section_ == Shield) {
        for (int i = 0; i < 3; ++i) {
            if (shieldTabR_[i].contains(x, y)) {
                changeShieldTab(static_cast<ShieldTab>(i));
                return;
            }
        }
        if (shieldTab_ == ListsTab) {
            Rect toggleRow { contentR_.x, shieldTabR_[0].y + shieldTabR_[0].h + P(10), contentR_.w, P(32) };
            Rect toggleRow2 { contentR_.x, shieldTabR_[0].y + shieldTabR_[0].h + P(42), contentR_.w, P(32) };
            if (toggleRow.contains(x, y)) {
                s.enableContentBlocker = !s.enableContentBlocker;
                shield_.saveSettings();
                if (callbacks_.onShieldReload)
                    callbacks_.onShieldReload();
                invalidate();
                return;
            }
            if (toggleRow2.contains(x, y)) {
                s.enableCosmeticFiltering = !s.enableCosmeticFiltering;
                shield_.saveSettings();
                if (callbacks_.onShieldReload)
                    callbacks_.onShieldReload();
                invalidate();
                return;
            }
            if (buttonR_[0].contains(x, y)) {
                statusMessage_ = "Updating filter lists...";
                if (callbacks_.onUpdateLists)
                    callbacks_.onUpdateLists();
                invalidate();
                return;
            }
            if (buttonR_[1].contains(x, y)) {
                openFolder(shield_.filtersDir());
                return;
            }
        } else if (shieldTab_ == FiltersTab) {
            if (myFiltersR_.contains(x, y)) {
                if (myFiltersEdit_)
                    SetFocus(myFiltersEdit_);
                return;
            }
            if (buttonR_[0].contains(x, y)) {
                saveMyFilters();
                return;
            }
        } else {
            if (trustedR_.contains(x, y)) {
                if (trustedEdit_)
                    SetFocus(trustedEdit_);
                return;
            }
            if (buttonR_[0].contains(x, y)) {
                addTrusted(trustedEdit_ ? readControlText(trustedEdit_) : std::string());
                return;
            }
            if (buttonR_[1].contains(x, y)) {
                std::string host = callbacks_.currentHost ? callbacks_.currentHost() : std::string();
                if (host.empty())
                    statusMessage_ = "No website in the active tab.";
                else
                    addTrusted(host);
                invalidate();
                return;
            }
            for (int i = 0; i < trustedVisibleCount_; ++i) {
                if (trustedRemoveR_[i].contains(x, y)) {
                    removeTrusted(visibleTrusted_[static_cast<std::size_t>(i)]);
                    return;
                }
            }
        }
        return;
    }
    if (section_ == Appearance) {
        if (rowR_[0].contains(x, y)) {
            s.bookmarksBarVisible = !s.bookmarksBarVisible;
            shield_.saveSettings();
            if (callbacks_.onApplySettings)
                callbacks_.onApplySettings();
            invalidate();
            return;
        }
        if (rowR_[1].contains(x, y)) {
            static const char* themes[3] = { "light", "sepia", "dark" };
            int next = 0;
            for (int i = 0; i < 3; ++i) {
                if (s.readerTheme == themes[i])
                    next = (i + 1) % 3;
            }
            s.readerTheme = themes[next];
            shield_.saveSettings();
            invalidate();
            return;
        }
        if (fontMinusR_.contains(x, y) && s.readerFontSize > 70) {
            s.readerFontSize = std::max(70, s.readerFontSize - 10);
            shield_.saveSettings();
            invalidate();
            return;
        }
        if (fontPlusR_.contains(x, y) && s.readerFontSize < 200) {
            s.readerFontSize = std::min(200, s.readerFontSize + 10);
            shield_.saveSettings();
            invalidate();
            return;
        }
        if (zoomMinusR_.contains(x, y) && s.defaultZoom > 0.51) {
            s.defaultZoom = std::max(0.5, std::round((s.defaultZoom - 0.1) * 10.0) / 10.0);
            shield_.saveSettings();
            invalidate();
            return;
        }
        if (zoomPlusR_.contains(x, y) && s.defaultZoom < 2.99) {
            s.defaultZoom = std::min(3.0, std::round((s.defaultZoom + 0.1) * 10.0) / 10.0);
            shield_.saveSettings();
            invalidate();
            return;
        }
        return;
    }
    if (section_ == General) {
        if (rowR_[0].valid() && rowR_[0].contains(x, y)) {
            int next = (static_cast<int>(s.searchEngine) + 1) % 6;
            s.searchEngine = static_cast<SearchEngine>(next);
            shield_.saveSettings();
            invalidate();
            return;
        }
        if (homepageR_.contains(x, y)) {
            if (homepageEdit_)
                SetFocus(homepageEdit_);
            return;
        }
        if (userAgentR_.contains(x, y)) {
            if (userAgentEdit_)
                SetFocus(userAgentEdit_);
            return;
        }
        for (int i = 3; i <= 5; ++i) {
            if (rowR_[i].valid() && rowR_[i].contains(x, y)) {
                if (i == 3)
                    s.restoreSession = !s.restoreSession;
                else if (i == 4)
                    s.clearOnExit = !s.clearOnExit;
                else
                    s.showFullUrl = !s.showFullUrl;
                shield_.saveSettings();
                if (i == 5 && callbacks_.onApplySettings)
                    callbacks_.onApplySettings();
                invalidate();
                return;
            }
        }
        if (buttonR_[0].contains(x, y)) {
            if (callbacks_.onClearHistory)
                callbacks_.onClearHistory();
            statusMessage_ = "History cleared.";
            invalidate();
            return;
        }
        return;
    }
    if (section_ == Privacy) {
        for (int i = 0; i < 5; ++i) {
            if (rowR_[i].valid() && rowR_[i].contains(x, y)) {
                switch (i) {
                case 0:
                    s.enableJavaScript = !s.enableJavaScript;
                    shield_.saveSettings();
                    if (callbacks_.onApplySettings)
                        callbacks_.onApplySettings();
                    break;
                case 1:
                    s.blockPopups = !s.blockPopups;
                    shield_.saveSettings();
                    if (callbacks_.onApplySettings)
                        callbacks_.onApplySettings();
                    break;
                case 2:
                    s.blockCrossSiteTracking = !s.blockCrossSiteTracking;
                    shield_.saveSettings();
                    if (callbacks_.onApplySettings)
                        callbacks_.onApplySettings();
                    break;
                case 3:
                    s.httpsOnly = !s.httpsOnly;
                    shield_.saveSettings();
                    break;
                case 4:
                    s.enableCosmeticFiltering = !s.enableCosmeticFiltering;
                    shield_.saveSettings();
                    if (callbacks_.onShieldReload)
                        callbacks_.onShieldReload();
                    break;
                default:
                    break;
                }
                invalidate();
                return;
            }
        }
        return;
    }
    if (section_ == Tabs) {
        if (rowR_[0].valid() && rowR_[0].contains(x, y)) {
            s.sleepBackgroundTabs = !s.sleepBackgroundTabs;
            shield_.saveSettings();
            invalidate();
            return;
        }
        if (buttonR_[0].contains(x, y)) {
            if (callbacks_.onUnloadTabs)
                callbacks_.onUnloadTabs();
            statusMessage_ = "Idle background tabs unloaded.";
            invalidate();
            return;
        }
        return;
    }
    if (section_ == Downloads) {
        if (downloadDirR_.contains(x, y)) {
            if (downloadDirEdit_)
                SetFocus(downloadDirEdit_);
            return;
        }
        if (buttonR_[0].contains(x, y)) {
            openFolder(s.downloadDirectory.empty() ? shield_.paths().downloadsDir : s.downloadDirectory);
            return;
        }
        return;
    }
    (void)hover;
}

LRESULT CALLBACK SettingsWindow::editSubclassProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR ref)
{
    SettingsWindow* self = reinterpret_cast<SettingsWindow*>(ref);
    if (self && message == WM_KEYDOWN) {
        if (wParam == VK_ESCAPE) {
            self->hide();
            return 0;
        }
        if (wParam == VK_RETURN && hwnd != self->myFiltersEdit_) {
            if (hwnd == self->trustedEdit_)
                self->addTrusted(readControlText(self->trustedEdit_));
            else {
                self->commitFields();
                if (self->hwnd_)
                    SetFocus(self->hwnd_);
                self->invalidate();
            }
            return 0;
        }
    }
    if (message == WM_NCDESTROY)
        RemoveWindowSubclass(hwnd, &SettingsWindow::editSubclassProc, id);
    return DefSubclassProc(hwnd, message, wParam, lParam);
}

SDL_WindowID SettingsWindow::windowId() const
{
    return sdlWindow_ ? SDL_GetWindowID(sdlWindow_) : 0;
}

void SettingsWindow::handleSdlEvent(const SDL_Event& event)
{
    if (!sdlWindow_)
        return;
    SDL_WindowID id = windowId();
    switch (event.type) {
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        if (event.window.windowID == id)
            hide();
        return;
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_RESIZED:
        if (event.window.windowID == id) {
            int pixelW = 0;
            int pixelH = 0;
            SDL_GetWindowSizeInPixels(sdlWindow_, &pixelW, &pixelH);
            if (pixelW > 0 && pixelH > 0 && (pixelW != width_ || pixelH != height_)) {
                width_ = pixelW;
                height_ = pixelH;
                layout();
                invalidate();
            }
        }
        return;
    case SDL_EVENT_WINDOW_EXPOSED:
    case SDL_EVENT_WINDOW_SHOWN:
    case SDL_EVENT_WINDOW_RESTORED:
    case SDL_EVENT_WINDOW_MAXIMIZED:
        if (event.window.windowID == id)
            invalidate();
        return;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        if (event.window.windowID == id && hoverKey_ != HoverNone) {
            hoverKey_ = HoverNone;
            invalidate();
        }
        return;
    case SDL_EVENT_MOUSE_MOTION:
        if (event.motion.windowID != id)
            return;
        {
            int key = hoverAt(static_cast<int>(std::lround(event.motion.x)), static_cast<int>(std::lround(event.motion.y)));
            if (key != hoverKey_) {
                hoverKey_ = key;
                invalidate();
            }
        }
        return;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (event.button.windowID != id || event.button.button != SDL_BUTTON_LEFT)
            return;
        handleClick(static_cast<int>(std::lround(event.button.x)), static_cast<int>(std::lround(event.button.y)));
        return;
    case SDL_EVENT_MOUSE_WHEEL:
        if (event.wheel.windowID != id)
            return;
        if (section_ == Shield && shieldTab_ == TrustedTab) {
            int x = static_cast<int>(std::lround(event.wheel.mouse_x));
            int y = static_cast<int>(std::lround(event.wheel.mouse_y));
            if (x >= contentR_.x && x < contentR_.x + contentR_.w && y > contentR_.y + P(120)) {
                float wheelY = event.wheel.y;
                if (event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED)
                    wheelY = -wheelY;
                if (wheelY != 0.0f) {
                    int delta = wheelY > 0.0f ? -1 : 1;
                    int maxScroll = std::max(0, static_cast<int>(shield_.settings.blockerAllowlist.size()) - kMaxTrustedVisible);
                    int next = std::max(0, std::min(maxScroll, trustedScroll_ + delta));
                    if (next != trustedScroll_) {
                        trustedScroll_ = next;
                        layout();
                        invalidate();
                    }
                }
            }
        }
        return;
    case SDL_EVENT_KEY_DOWN:
        if (event.key.windowID == id && event.key.key == SDLK_ESCAPE)
            hide();
        return;
    default:
        return;
    }
}

} // namespace gwb
