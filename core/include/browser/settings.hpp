// Persistent browser preferences shared by all platforms.
#pragma once

#include "browser/json.hpp"
#include "browser/url.hpp"

#include <map>
#include <string>
#include <vector>

namespace browser {

// Removes control characters and whitespace that must not reach an HTTP header, and limits the
// length. Empty means "use the engine's default user agent".
std::string sanitizeUserAgent(const std::string& value);

// Normalizes a host name or URL to a lowercase ASCII domain used by the shield allowlist.
// Returns an empty string when the input is not a usable domain.
std::string normalizeBlockerDomain(const std::string& input);

// Upper bound for blockerAllowlist entries (also caps the trailing content-blocker exception rules).
constexpr std::size_t kMaxBlockerAllowlistEntries = 400;

struct Settings {
    std::string homepage = "about:start";
    SearchEngine searchEngine = SearchEngine::Google;
    std::string downloadDirectory; // empty = platform Downloads folder
    bool restoreSession = true;
    bool blockPopups = true;
    bool enableJavaScript = true;
    bool enableExtensions = true;
    bool blockCrossSiteTracking = true;
    std::string userAgent; // empty = default user agent of the WebKit port
    bool clearOnExit = false;
    bool sleepBackgroundTabs = true; // unload the engine of idle background tabs and reload on wake
    bool autofillEnabled = true;
    bool askWhereToSave = false;
    bool bookmarksBarVisible = true;
    bool sidebarVisible = false;
    bool showFullUrl = false;
    bool enableContentBlocker = true;
    bool enableCosmeticFiltering = true; // extended in-page engine (procedural filters, scriptlets)
    bool httpsOnly = false;              // upgrade http:// navigations to https://
    std::vector<std::string> blockerAllowlist; // sites where the shield is turned off
    std::string readerTheme = "light"; // light | sepia | dark
    int readerFontSize = 100;          // percent
    double defaultZoom = 1.0;
    std::map<std::string, std::string> shortcuts; // per-action overrides

    // Returns the effective binding for an action (override or default).
    std::string shortcutFor(const std::string& action) const;
    // Sets an override. An empty spec or an invalid spec returns false and leaves the map unchanged.
    bool setShortcut(const std::string& action, const std::string& spec);
    void resetShortcut(const std::string& action);
    void resetAllShortcuts();
    std::string readerThemeCss() const;
    // True when host (or a parent domain of it) is in blockerAllowlist.
    bool isBlockerAllowed(const std::string& host) const;
    // Adds or removes host from the allowlist. Returns true when the list changed.
    bool setBlockerAllowed(const std::string& host, bool allowed);

    Json toJson() const;
    void fromJson(const Json& json);

    void load(const std::string& file);
    void save(const std::string& file) const;
};

} // namespace browser
