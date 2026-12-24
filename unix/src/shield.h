// GWB Shield for the Unix-like (WPE WebKit + X11/cairo) port: settings, native content blocker
// rules and filter-list downloads. Uses only the shared core plus libsoup 3 for downloads.
#pragma once

#include "browser/adblock.hpp"
#include "browser/content_blocker.hpp"
#include "browser/settings.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace gwb {

struct UnixPaths {
    std::string dataDir;
    std::string downloadsDir;
    std::string resourcesDir;
};

UnixPaths resolveUnixPaths();
std::string findResourcesDir();

class UnixShield {
public:
    explicit UnixShield(const UnixPaths& paths);
    ~UnixShield();

    UnixShield(const UnixShield&) = delete;
    UnixShield& operator=(const UnixShield&) = delete;

    const UnixPaths& paths() const { return paths_; }
    std::string settingsPath() const;
    std::string filtersDir() const;

    browser::Settings settings;

    bool saveSettings();
    void loadRules(bool force = false);

    // Combined WebKit content-blocker JSON: built-in rules + compiled filter lists + allowlist
    // exceptions. Returns an empty string when the shield is disabled in settings.
    std::string effectiveRulesJson();

    bool hostAllowed(const std::string& host) const;
    bool setHostAllowed(const std::string& host, bool allowed);

    void updateLists(std::function<void(bool, const std::string&)> done);
    bool updateInProgress() const { return updateInProgress_; }
    void finishListUpdate() { updateInProgress_ = false; }

    std::string statsSummary() const;
    std::string listSourcesSummary() const;

    std::size_t baseRuleCount() const { return baseRuleCount_; }
    const browser::AdblockStats& stats() const { return adblockStats_; }
    bool baseLoaded() const { return baseLoaded_; }

private:
    UnixPaths paths_;
    browser::ContentBlocker base_;
    std::string baseRulesJson_ = "[]";
    std::string adblockRulesJson_ = "[]";
    std::string adblockSignature_;
    browser::AdblockStats adblockStats_;
    std::size_t baseRuleCount_ = 0;
    bool baseLoaded_ = false;
    std::string combinedCache_;
    std::string combinedKey_;
    bool updateInProgress_ = false;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace gwb
