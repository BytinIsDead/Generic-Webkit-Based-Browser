// GWB Shield for the native Windows (Win32 + GDI+) port: settings, native content blocker rules
// and filter-list downloads. Uses only the shared core plus WinHTTP for downloads.
#pragma once

#include "browser/adblock.hpp"
#include "browser/content_blocker.hpp"
#include "browser/settings.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace gwb {

struct WindowsPaths {
    std::string dataDir;
    std::string downloadsDir;
    std::string resourcesDir;
};

WindowsPaths resolveWindowsPaths();
std::string findResourcesDir();

// UTF-8 <-> UTF-16 helpers shared by the Windows frontend.
std::wstring widen(const std::string& text);
std::string narrow(const wchar_t* text, std::size_t length);

class WindowsShield {
public:
    explicit WindowsShield(const WindowsPaths& paths);
    ~WindowsShield();

    WindowsShield(const WindowsShield&) = delete;
    WindowsShield& operator=(const WindowsShield&) = delete;

    const WindowsPaths& paths() const { return paths_; }
    std::string settingsPath() const;
    std::string filtersDir() const;

    browser::Settings settings;

    bool saveSettings();
    void loadRules(bool force = false);

    // Combined WebKit content-blocker JSON: built-in rules + compiled filter lists + allowlist
    // exceptions. Returns an empty string when the shield is disabled in settings.
    std::string effectiveRulesJson();

    // Document-start script for host with the extended rules that apply to it (procedural
    // filters, style/HTML filters, scriptlets). Empty when the shield, cosmetic filtering or
    // the site allowlist disables it or when there are no rules for this host.
    std::string scriptForHost(const std::string& host) const;
    // Raw per-host extended rules JSON (for caching in the frontend).
    std::string extendedRulesJsonForHost(const std::string& host) const;

    bool hostAllowed(const std::string& host) const;
    bool setHostAllowed(const std::string& host, bool allowed);

    // Starts a background download of all filter lists. done(ok, summary) is called from a worker
    // thread; the caller must marshal it to the UI thread and then call finishListUpdate() there.
    void updateLists(std::function<void(bool, const std::string&)> done);
    bool updateInProgress() const { return updateInProgress_.load(); }
    void finishListUpdate() { updateInProgress_ = false; }

    std::string statsSummary() const;
    std::string listSourcesSummary() const;

    std::size_t baseRuleCount() const { return baseRuleCount_; }
    const browser::AdblockStats& stats() const { return adblockStats_; }
    bool baseLoaded() const { return baseLoaded_; }

private:
    WindowsPaths paths_;
    browser::ContentBlocker base_;
    std::string baseRulesJson_ = "[]";
    std::string adblockRulesJson_ = "[]";
    std::string adblockSignature_;
    browser::ExtendedBlocker extended_;
    bool extendedLoaded_ = false;
    browser::AdblockStats adblockStats_;
    std::size_t baseRuleCount_ = 0;
    bool baseLoaded_ = false;
    std::string combinedCache_;
    std::string combinedKey_;
    std::atomic<bool> updateInProgress_ { false };
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
};

} // namespace gwb
