// Persistent browser preferences shared by all platforms.
#pragma once

#include "browser/json.hpp"
#include "browser/url.hpp"

#include <map>
#include <string>

namespace browser {

// Removes control characters and whitespace that must not reach an HTTP header, and limits the
// length. Empty means "use the engine's default user agent".
std::string sanitizeUserAgent(const std::string& value);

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
    bool autofillEnabled = true;
    bool askWhereToSave = false;
    bool bookmarksBarVisible = true;
    bool sidebarVisible = false;
    bool showFullUrl = false;
    bool enableContentBlocker = true;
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

    Json toJson() const;
    void fromJson(const Json& json);

    void load(const std::string& file);
    void save(const std::string& file) const;
};

} // namespace browser
