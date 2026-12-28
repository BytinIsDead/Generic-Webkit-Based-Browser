// Separate top-level Settings window for the Windows port (SDL3). It owns its own SDL window and
// SDL_Renderer, paints its sidebar and content through the SDL_Renderer GDI+ work-alike in
// sdl_gdiplus.h and uses native EDIT controls parented to the SDL window HWND for editable fields
// (homepage, user agent, my filters, trusted sites, downloads folder).
#pragma once

#include "shield.h"
#include "sdl_gdiplus.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>

#include <functional>
#include <string>
#include <vector>

namespace gwb {

class SettingsWindow {
public:
    struct Rect {
        int x = 0;
        int y = 0;
        int w = 0;
        int h = 0;
        bool contains(int px, int py) const { return w > 0 && h > 0 && px >= x && py >= y && px < x + w && py < y + h; }
        bool valid() const { return w > 0 && h > 0; }
    };

    struct Callbacks {
        std::function<void()> onApplySettings; // apply changed settings to open engines
        std::function<void()> onShieldReload;  // reload rules and reapply them to tabs
        std::function<void()> onClearHistory;
        std::function<void()> onUnloadTabs;
        std::function<void()> onUpdateLists;
        std::function<std::string()> currentHost; // host of the active tab (for "Trust current site")
    };

    SettingsWindow(WindowsShield& shield, Callbacks callbacks);
    ~SettingsWindow();
    SettingsWindow(const SettingsWindow&) = delete;
    SettingsWindow& operator=(const SettingsWindow&) = delete;

    bool create(HWND owner);
    void show(const std::string& section);
    void hide();
    void destroy();
    void notifyChanged();
    bool isVisible() const;
    HWND hwnd() const { return hwnd_; }
    SDL_WindowID windowId() const;
    void handleSdlEvent(const SDL_Event& event);
    void renderIfNeeded();

private:
    enum Section { General = 0, Appearance, Privacy, Shield, Tabs, Downloads, Shortcuts, About, SectionCount };
    enum ShieldTab { ListsTab = 0, FiltersTab, TrustedTab };
    enum HoverId {
        HoverNone = 0,
        HoverDone = 100,
        HoverSectionBase = 200,
        HoverShieldTabBase = 220,
        HoverRowBase = 300,
        HoverButtonBase = 400,
        HoverTrustedRemoveBase = 500
    };
    static constexpr int kMaxRows = 12;
    static constexpr int kMaxTrustedVisible = 8;

    static LRESULT CALLBACK editSubclassProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR ref);

    void layout();
    void paint();
    void releaseCanvas();
    void invalidate();
    void updateEditVisibility();
    void loadEditsFromSettings();
    void commitFields();
    void addTrusted(const std::string& raw);
    void removeTrusted(const std::string& domain);
    void saveMyFilters();
    void openFolder(const std::string& path);
    int hoverAt(int x, int y);
    void handleClick(int x, int y);
    void changeSection(Section section);
    void changeShieldTab(ShieldTab tab);

    WindowsShield& shield_;
    Callbacks callbacks_;
    HWND owner_ = nullptr;
    HWND hwnd_ = nullptr;
    HWND homepageEdit_ = nullptr;
    HWND userAgentEdit_ = nullptr;
    HWND downloadDirEdit_ = nullptr;
    HWND myFiltersEdit_ = nullptr;
    HWND trustedEdit_ = nullptr;
    HFONT font_ = nullptr;

    int width_ = 740;
    int height_ = 540;
    SDL_Window* sdlWindow_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    SDL_Texture* canvas_ = nullptr;
    int canvasW_ = 0;
    int canvasH_ = 0;
    bool dirty_ = false;

    Section section_ = General;
    ShieldTab shieldTab_ = ListsTab;
    int hoverKey_ = HoverNone;
    int trustedScroll_ = 0;
    std::string statusMessage_;
    std::vector<std::string> visibleTrusted_;

    Rect sidebarR_[SectionCount];
    Rect contentR_;
    Rect titleR_;
    Rect doneR_;
    Rect statusR_;
    Rect shieldTabR_[3];
    Rect rowR_[kMaxRows];
    Rect homepageR_;
    Rect userAgentR_;
    Rect downloadDirR_;
    Rect myFiltersR_;
    Rect trustedR_;
    Rect buttonR_[6];
    Rect smallButtonR_[4]; // theme cycle, font -, font +, zoom -, zoom + (first 4 used per layout)
    Rect fontMinusR_;
    Rect fontPlusR_;
    Rect zoomMinusR_;
    Rect zoomPlusR_;
    Rect trustedRemoveR_[kMaxTrustedVisible];
    int rowCount_ = 0;
    int trustedVisibleCount_ = 0;
};

} // namespace gwb
