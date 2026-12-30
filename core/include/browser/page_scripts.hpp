// Page-level scripts (find, Reader, AutoFill, favicons) and the built-in start page.
// Every platform evaluates the same JavaScript so behavior stays consistent.
#pragma once

#include "browser/autofill.hpp"
#include "browser/bookmarks.hpp"
#include "browser/history.hpp"
#include "browser/url.hpp"

#include <map>
#include <string>
#include <vector>

namespace browser {
namespace page_scripts {

struct FindResult {
    int count = 0;
    int index = -1;
    bool valid = false;
};

// Find on Page. Install once per page load, then search or clear as often as needed.
std::string findInstallJs();
std::string findSearchJs(const std::string& query, bool forward, bool matchCase);
std::string findClearJs();
FindResult parseFindResult(const std::string& jsonText);

// Reader mode. Install once per page load (idempotent), then check/open/close.
std::string readerInstallJs();
std::string readerCheckJs();
std::string readerOpenJs(const std::string& theme, int fontSizePercent);
std::string readerCloseJs();
bool parseReaderAvailable(const std::string& jsonText);

// Basic form AutoFill.
std::string autofillFillJs(const AutofillProfile& profile);
std::string autofillCaptureJs();
AutofillProfile parseAutofillCapture(const std::string& jsonText);

// Favicon discovery: returns JSON {"icons":[...]}.
std::string faviconDiscoveryJs();
std::vector<std::string> parseFaviconCandidates(const std::string& jsonText);

// Injects a style sheet with the given CSS (used for content-blocker CSS rules and content script CSS).
std::string injectCssJs(const std::string& css, const std::string& attribute = "safari-injected-style");
// Removes styles with the given attribute. When css is non-empty, only the matching style is removed.
std::string removeCssJs(const std::string& css = std::string(), const std::string& attribute = "safari-injected-style");

// Extended content-blocker page script: injects a document-start script with the per-host
// extended rules JSON (from ExtendedBlocker::rulesJsonForHost). CSS-only hosts get the small
// resources/js/blocker-lite.js bootstrap; other hosts get the full resources/js/blocker.js
// engine. Returns an empty string when rulesJson is empty, "{}" or "[]".
std::string blockerStartJs(const std::string& rulesJson);

// Built-in start page (Top Sites grid, favorites, private banner).
struct StartPageData {
    std::vector<SiteScore> topSites;
    std::vector<Bookmark> bookmarksBar;
    bool privateMode = false;
    SearchEngine searchEngine = SearchEngine::Google;
    std::string platform = "linux";
    std::map<std::string, std::string> shortcutDisplay; // action -> display text
    std::string extensionSummary;                       // e.g. "2 extensions enabled" (optional)
    bool lean = false;                                  // omit links to panels this port does not have
};
std::string startPageHtml(const StartPageData& data);

} // namespace page_scripts
} // namespace browser
