// Address bar input classification, search engines and URL helpers.
#pragma once

#include <string>

namespace browser {

enum class SearchEngine { Google, DuckDuckGo, Bing, Brave, Ecosia, Startpage };

struct ParsedUrl {
    bool valid = false;
    std::string scheme;
    std::string host;
    int port = 0;
    std::string path;
    std::string query;
    std::string fragment;
    std::string userInfo;
};

enum class InputKind { Url, Search, StartPage };

struct AddressInput {
    InputKind kind = InputKind::StartPage;
    std::string url;     // URL to load (search URL for searches)
    std::string display; // text to show in the smart search field
    std::string query;   // search terms when kind == Search
};

inline const char* kStartPageUrl = "about:start";
inline const char* kExtensionScheme = "safari-ext";
inline const char* kStartScheme = "safari-start";

ParsedUrl parseUrl(const std::string& url);
AddressInput classifyInput(const std::string& text, SearchEngine engine);
std::string searchUrl(SearchEngine engine, const std::string& query);
std::string searchEngineId(SearchEngine engine);
std::string searchEngineName(SearchEngine engine);
SearchEngine parseSearchEngine(const std::string& id, bool* known = nullptr);

std::string schemeFromUrl(const std::string& url);
std::string hostFromUrl(const std::string& url);
std::string originFromUrl(const std::string& url);
std::string faviconUrlForPage(const std::string& pageUrl);
std::string displayAddress(const std::string& url, bool fullUrl);
bool isHttpsUrl(const std::string& url);
bool isHttpUrl(const std::string& url);
bool isStartPageUrl(const std::string& url);
bool isInternalUrl(const std::string& url); // about:*, safari-start://, safari-ext://, data:, javascript:
bool isWebUrl(const std::string& url);
bool isBlockableScheme(const std::string& url);
std::string fileUrlFromPath(const std::string& path);
std::string filePathFromUrl(const std::string& url);
std::string stripFragment(const std::string& url);
std::string urlWithoutScheme(const std::string& url);

} // namespace browser
