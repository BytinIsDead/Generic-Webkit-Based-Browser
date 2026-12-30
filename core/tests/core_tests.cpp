// Self-contained tests for the shared browser core. No test framework is required.
// Build: g++ -std=c++17 -Icore/include core/src/*.cpp core/tests/core_tests.cpp -o core_tests
#include "browser/adblock.hpp"
#include "browser/autofill.hpp"
#include "browser/bookmarks.hpp"
#include "browser/cookies.hpp"
#include "browser/content_blocker.hpp"
#include "browser/downloads.hpp"
#include "browser/extension_pages.hpp"
#include "browser/extension_runtime.hpp"
#include "browser/extensions.hpp"
#include "browser/history.hpp"
#include "browser/json.hpp"
#include "browser/page_scripts.hpp"
#include "browser/session.hpp"
#include "browser/settings.hpp"
#include "browser/shortcuts.hpp"
#include "browser/url.hpp"
#include "browser/util.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>

#ifndef WB_RESOURCES_DIR
#define WB_RESOURCES_DIR "resources"
#endif

using namespace browser;

static int gChecks = 0;
static int gFailures = 0;

#define CHECK(cond)                                                                                  \
    do {                                                                                             \
        ++gChecks;                                                                                   \
        if (!(cond)) {                                                                               \
            ++gFailures;                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                     \
        }                                                                                            \
    } while (0)

#define CHECK_EQ(actual, expected)                                                                   \
    do {                                                                                             \
        ++gChecks;                                                                                   \
        auto a_ = (actual);                                                                          \
        auto e_ = (expected);                                                                        \
        if (!(a_ == e_)) {                                                                           \
            ++gFailures;                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #actual);                   \
        }                                                                                            \
    } while (0)

static std::string gTempRoot;
static int gTempCounter = 0;

static std::string tempPath(const std::string& name)
{
    std::string dir = util::pathJoin(gTempRoot, "t" + std::to_string(++gTempCounter));
    util::ensureDir(dir);
    return util::pathJoin(dir, name);
}

static void testJson()
{
    Json value = Json::parse("{\"a\":1,\"b\":[true,null,\"x\\u00e9\\ud83d\\ude00\"],\"c\":{\"d\":-2.5e2}}");
    CHECK(value.isObject());
    CHECK_EQ(value.getInt("a"), 1);
    CHECK_EQ(value.at("b").size(), std::size_t(3));
    CHECK(value.at("b").at(std::size_t(0)).asBool());
    CHECK(value.at("b").at(std::size_t(1)).isNull());
    CHECK_EQ(value.at("b").at(std::size_t(2)).asString(), std::string("x\xc3\xa9\xf0\x9f\x98\x80"));
    CHECK_EQ(value.at("c").getDouble("d"), -250.0);

    Json copy = Json::parse(value.dump());
    CHECK(copy == value);
    CHECK_EQ(Json::parse(value.dump(2)).getString("a", "missing"), std::string("missing")); // "a" is a number
    CHECK_EQ(Json(42).dump(), std::string("42"));
    CHECK_EQ(Json("a\"b\n").dump(), std::string("\"a\\\"b\\n\""));
    CHECK_EQ(Json(3.5).dump(), std::string("3.5"));

    std::string error;
    Json bad = Json::parse("{\"a\": }", &error);
    CHECK(!error.empty());
    CHECK(bad.isNull());
    error.clear();
    Json::parse("[1,2", &error);
    CHECK(!error.empty());

    Json obj = Json::object();
    obj["k"] = "v";
    obj.set("k", 5);
    CHECK_EQ(obj.size(), std::size_t(1));
    CHECK_EQ(obj.getInt("k"), 5);
    CHECK(obj.contains("k"));
    CHECK(obj.erase("k"));
    CHECK(!obj.contains("k"));
    CHECK_EQ(Json::parse("{\"x\":1,\"x\":2}").getInt("x"), 2); // last value wins
    CHECK(Json::parse("[]").isArray());
    CHECK(Json::parse("  \"hi\" ").asString() == "hi");
    error.clear();
    Json::parse("\"unterminated", &error);
    CHECK(!error.empty());
}

static void testUrl()
{
    // URL vs search detection
    AddressInput a = classifyInput("https://example.com/path?q=1", SearchEngine::Google);
    CHECK(a.kind == InputKind::Url);
    CHECK_EQ(a.url, std::string("https://example.com/path?q=1"));
    CHECK_EQ(a.display, std::string("https://example.com/path?q=1"));

    a = classifyInput("example.com", SearchEngine::Google);
    CHECK(a.kind == InputKind::Url);
    CHECK_EQ(a.url, std::string("https://example.com"));

    a = classifyInput("localhost:8080/api", SearchEngine::Google);
    CHECK(a.kind == InputKind::Url);
    CHECK_EQ(a.url, std::string("http://localhost:8080/api"));

    a = classifyInput("127.0.0.1:3000", SearchEngine::Google);
    CHECK(a.kind == InputKind::Url);
    CHECK_EQ(a.url, std::string("http://127.0.0.1:3000"));

    a = classifyInput("what is webkit", SearchEngine::Google);
    CHECK(a.kind == InputKind::Search);
    CHECK_EQ(a.query, std::string("what is webkit"));
    CHECK_EQ(a.url, std::string("https://www.google.com/search?q=what%20is%20webkit"));

    a = classifyInput("what is webkit", SearchEngine::DuckDuckGo);
    CHECK(a.kind == InputKind::Search);
    CHECK_EQ(a.url, std::string("https://duckduckgo.com/?q=what%20is%20webkit&ia=web"));
    CHECK_EQ(util::toLower(a.url).find("google"), std::string::npos);

    a = classifyInput("webkit.org", SearchEngine::DuckDuckGo);
    CHECK(a.kind == InputKind::Url);
    CHECK_EQ(a.url, std::string("https://webkit.org"));

    a = classifyInput("javascript:alert(1)", SearchEngine::Google);
    CHECK(a.kind == InputKind::Search);
    CHECK(util::startsWith(a.url, "https://www.google.com/search?q=javascript"));

    a = classifyInput("file:///tmp/page.html", SearchEngine::Google);
    CHECK(a.kind == InputKind::Url);
    CHECK_EQ(a.url, std::string("file:///tmp/page.html"));

    a = classifyInput("about:start", SearchEngine::Google);
    CHECK(a.kind == InputKind::StartPage);
    CHECK(isStartPageUrl(a.url));

    a = classifyInput("   ", SearchEngine::Google);
    CHECK(a.kind == InputKind::StartPage);
    CHECK_EQ(a.url, std::string("about:start"));

    a = classifyInput("hello", SearchEngine::Google);
    CHECK(a.kind == InputKind::Search);

    a = classifyInput("myapp://open/settings", SearchEngine::Google);
    CHECK(a.kind == InputKind::Url);
    CHECK_EQ(a.url, std::string("myapp://open/settings"));

    a = classifyInput("ratio:test", SearchEngine::Google);
    CHECK(a.kind == InputKind::Search);

    // Parsing and helpers
    ParsedUrl parsed = parseUrl("https://user@Example.com:8443/a/b?x=1#frag");
    CHECK(parsed.valid);
    CHECK_EQ(parsed.scheme, std::string("https"));
    CHECK_EQ(parsed.host, std::string("example.com"));
    CHECK_EQ(parsed.port, 8443);
    CHECK_EQ(parsed.path, std::string("/a/b"));
    CHECK_EQ(parsed.query, std::string("x=1"));
    CHECK_EQ(parsed.fragment, std::string("frag"));
    CHECK_EQ(originFromUrl("https://www.example.com/a"), std::string("https://www.example.com"));
    CHECK_EQ(originFromUrl("http://example.com:8080/a"), std::string("http://example.com:8080"));
    CHECK_EQ(faviconUrlForPage("https://example.com/a/b"), std::string("https://example.com/favicon.ico"));
    CHECK_EQ(displayAddress("https://www.example.com/", false), std::string("example.com"));
    CHECK_EQ(displayAddress("https://www.example.com/a?b=1", false), std::string("example.com/a?b=1"));
    CHECK_EQ(displayAddress("https://www.example.com/a", true), std::string("https://www.example.com/a"));
    CHECK_EQ(displayAddress("about:start", true), std::string(""));
    CHECK(isHttpsUrl("https://x.test"));
    CHECK(isHttpUrl("http://x.test"));
    CHECK(!isHttpUrl("https://x.test"));
    CHECK(isWebUrl("https://x.test"));
    CHECK(!isWebUrl("safari-ext://abc/popup.html"));
    CHECK(isInternalUrl("safari-ext://abc/popup.html"));
    CHECK_EQ(filePathFromUrl(fileUrlFromPath("/tmp/a b.html")), std::string("/tmp/a b.html"));

    CHECK_EQ(searchEngineId(SearchEngine::Brave), std::string("brave"));
    bool known = true;
    CHECK(parseSearchEngine("nope", &known) == SearchEngine::Google);
    CHECK(!known);
    CHECK(parseSearchEngine("DuckDuckGo", &known) == SearchEngine::DuckDuckGo);
    CHECK(known);
    CHECK_EQ(searchUrl(SearchEngine::Bing, "a b"), std::string("https://www.bing.com/search?q=a%20b"));
}

static void testShortcuts()
{
    CHECK_EQ(normalizeShortcut("shift+primary+t"), std::string("Primary+Shift+T"));
    CHECK_EQ(normalizeShortcut("cmd+t"), std::string("Primary+T"));
    CHECK_EQ(normalizeShortcut("Control+Tab"), std::string("Control+Tab"));
    CHECK_EQ(normalizeShortcut("Primary+="), std::string("Primary+="));
    CHECK_EQ(normalizeShortcut("ctrl+minus"), std::string("Control+Minus"));
    CHECK_EQ(normalizeShortcut("Primary+[ , alt+Left"), std::string("Primary+[,Alt+Left"));
    CHECK(isValidShortcut("Primary+Shift+N"));
    CHECK(!isValidShortcut(""));
    CHECK(!isValidShortcut("T"));          // bare typing key is rejected
    CHECK(!isValidShortcut("Primary+"));   // missing key
    CHECK(!isValidShortcut("Bogus+T"));    // unknown token
    CHECK(isValidShortcut("Escape"));
    CHECK(isValidShortcut("F5"));
    CHECK(!isValidShortcut("Primary+Shift"));

    std::string mac = displayShortcut("Primary+Shift+T", "macos");
    CHECK_EQ(mac, std::string("\xE2\x87\xA7\xE2\x8C\x98T"));
    CHECK_EQ(displayShortcut("Primary+T", "linux"), std::string("Ctrl+T"));
    CHECK_EQ(displayShortcut("Primary+T", "windows"), std::string("Ctrl+T"));
    CHECK_EQ(displayShortcut("Primary+T", "android"), std::string("Ctrl+T"));
    CHECK_EQ(displayShortcut("Primary+[,Alt+Left", "linux"), std::string("Ctrl+["));
    CHECK_EQ(toQtKeySequence("Primary+Shift+T"), std::string("Ctrl+Shift+T"));
    CHECK_EQ(toWebKeySpec("Primary+Shift+T"), std::string("ctrl+shift+t"));

    // Event matching
    std::string eventLinux = portableEventSpec("t", true, false, true, false, false);
    CHECK_EQ(eventLinux, std::string("Primary+Control+Shift+T"));
    CHECK(shortcutMatches("Primary+Shift+T", eventLinux));
    CHECK(shortcutMatches("control+shift+tab", portableEventSpec("Tab", true, false, true, false, false))); // Ctrl is Primary and Control off Apple
    CHECK(shortcutMatches("Primary+Shift+Tab", portableEventSpec("Tab", true, false, true, false, false)));
    CHECK(shortcutMatches("Control+Shift+Tab", portableEventSpec("Tab", true, false, true, false, false)));
    CHECK(!shortcutMatches("Alt+Shift+Tab", portableEventSpec("Tab", true, false, true, false, false)));
    CHECK(shortcutMatches("Primary+Shift+T", portableEventSpec("t", true, false, true, false, false)));
    CHECK(!shortcutMatches("Primary+T", portableEventSpec("t", true, false, true, false, false)));
    std::string eventMac = portableEventSpec("t", true, false, false, false, true);
    CHECK_EQ(eventMac, std::string("Primary+T"));
    CHECK(shortcutMatches("Primary+T", eventMac));
    std::string eventMacControl = portableEventSpec("t", false, false, false, true, true);
    CHECK_EQ(eventMacControl, std::string("Control+T"));
    CHECK(shortcutMatches("Control+T", eventMacControl));
    CHECK(!shortcutMatches("Primary+T", eventMacControl));

    Settings settings;
    CHECK_EQ(settings.shortcutFor("newTab"), std::string("Primary+T"));
    CHECK(settings.setShortcut("newTab", "primary+alt+n"));
    CHECK_EQ(settings.shortcutFor("newTab"), std::string("Primary+Alt+N"));
    CHECK(!settings.setShortcut("newTab", "garbage+"));
    CHECK_EQ(settings.shortcutFor("newTab"), std::string("Primary+Alt+N"));
    CHECK(settings.setShortcut("newTab", ""));
    CHECK_EQ(settings.shortcutFor("newTab"), std::string("Primary+T"));
    CHECK(settings.setShortcut("find", "Primary+F"));
    settings.resetAllShortcuts();
    CHECK(settings.shortcuts.empty());
    CHECK(!shortcutActions().empty());
    CHECK_EQ(shortcutLabel("readerMode"), std::string("Show Reader"));
}

static void testHistory()
{
    std::string file = tempPath("history.json");
    HistoryStore history(file);
    history.addVisit("https://webkit.org/", "WebKit", 1000);
    history.addVisit("https://webkit.org/", "WebKit", 1100); // merged
    history.addVisit("https://example.com/a", "Example A", 2000);
    history.addVisit("https://news.example.com/", "Daily News", 3000);
    history.addVisit("about:start", "Start", 3100);
    history.addVisit("javascript:alert(1)", "x", 3200);
    CHECK_EQ(history.size(), std::size_t(3));
    CHECK_EQ(history.entries().front().url, std::string("https://news.example.com/"));
    CHECK_EQ(history.entries().back().visitCount, 2);

    history.updateTitle("https://webkit.org/", "WebKit — Open Source Web Browser Engine", 1200);
    std::vector<HistoryEntry> found = history.search("webkit");
    CHECK_EQ(found.size(), std::size_t(1));
    CHECK_EQ(found.front().title, std::string("WebKit — Open Source Web Browser Engine"));

    found = history.search("news daily");
    CHECK_EQ(found.size(), std::size_t(1));
    CHECK_EQ(found.front().url, std::string("https://news.example.com/"));
    CHECK(history.search("example").size() >= 1);
    CHECK_EQ(history.search("no-such-term").size(), std::size_t(0));
    CHECK_EQ(history.search("").size(), std::size_t(3));

    std::vector<SiteScore> tops = history.topSites(5);
    CHECK(tops.size() >= 2);
    CHECK_EQ(tops.front().url, std::string("https://webkit.org/"));

    history.save();
    HistoryStore reloaded(file);
    CHECK_EQ(reloaded.size(), std::size_t(3));
    CHECK_EQ(reloaded.entries().front().url, std::string("https://news.example.com/"));

    std::string id = reloaded.entries().front().id;
    CHECK(reloaded.remove(id));
    CHECK_EQ(reloaded.size(), std::size_t(2));
    reloaded.clear();
    CHECK_EQ(reloaded.size(), std::size_t(0));

    // Private browsing history is never persisted.
    HistoryStore privateHistory(file, true);
    privateHistory.addVisit("https://secret.example/", "Secret", 5000);
    CHECK_EQ(privateHistory.size(), std::size_t(1));
    HistoryStore after(file);
    CHECK_EQ(after.size(), std::size_t(0));
}

static void testBookmarks()
{
    std::string file = tempPath("bookmarks.json");
    BookmarkStore store(file);
    CHECK(store.folder(BookmarkStore::kBookmarksBarId) != nullptr);

    std::string folderId = store.addFolder("Work", "");
    std::string nestedId = store.addFolder("Docs", folderId);
    CHECK_EQ(store.childFolders("").size(), std::size_t(2));
    CHECK_EQ(store.pathForFolder(nestedId), std::string("Work / Docs"));
    CHECK(store.renameFolder(folderId, "Job"));
    CHECK_EQ(store.pathForFolder(nestedId), std::string("Job / Docs"));
    CHECK(!store.renameFolder(BookmarkStore::kBookmarksBarId, "X"));

    std::string b1 = store.addBookmark("https://a.example/", "Alpha", folderId);
    std::string b2 = store.addBookmark("https://b.example/", "Beta", folderId);
    std::string b3 = store.addBookmark("https://c.example/", "Gamma", "bar");
    std::string b4 = store.addBookmark("https://d.example/", "Delta", "missing-folder"); // falls back to bar
    CHECK_EQ(store.bookmarksIn(folderId).size(), std::size_t(2));
    CHECK_EQ(store.bookmarksIn(folderId).front().id, b1);
    CHECK_EQ(store.bookmarksIn("bar").size(), std::size_t(2));
    CHECK_EQ(store.findByUrl("https://c.example/")->id, b3);
    CHECK(store.isBookmarked("https://c.example/#frag"));
    CHECK(store.moveBookmark(b4, nestedId));
    CHECK_EQ(store.bookmarksIn(nestedId).size(), std::size_t(1));
    CHECK_EQ(store.search("alp").front().id, b1);
    CHECK_EQ(store.search("").size(), std::size_t(4));
    CHECK(store.updateBookmark(b2, "Beta 2", ""));
    CHECK_EQ(store.bookmark(b2)->title, std::string("Beta 2"));

    store.save();
    BookmarkStore reloaded(file);
    CHECK_EQ(reloaded.bookmarks().size(), std::size_t(4));
    CHECK_EQ(reloaded.folders().size(), std::size_t(3));
    CHECK(reloaded.removeFolder(folderId));
    CHECK_EQ(reloaded.bookmarks().size(), std::size_t(1)); // the folder, its nested folder and their three bookmarks are gone
    CHECK_EQ(reloaded.bookmarks().front().id, b3);
    CHECK(reloaded.removeBookmark(b3));
    CHECK_EQ(reloaded.bookmarks().size(), std::size_t(0));

    // Reading list
    std::string r1 = store.addToReadingList("https://long.example/story", "Long Story", "Once upon a time");
    std::string r2 = store.addToReadingList("https://long.example/story", "Long Story", "Once upon a time");
    CHECK_EQ(r1, r2);
    CHECK_EQ(store.readingList().size(), std::size_t(1));
    CHECK_EQ(store.unreadCount(), std::size_t(1));
    CHECK(store.setReadingItemRead(r1, true));
    CHECK_EQ(store.unreadCount(), std::size_t(0));
    store.addToReadingList("https://other.example/", "Other", "");
    CHECK_EQ(store.readingList().size(), std::size_t(2));
    CHECK(store.removeFromReadingList(r2));
    CHECK_EQ(store.readingList().size(), std::size_t(1));
    BookmarkStore reloaded2(file);
    CHECK_EQ(reloaded2.readingList().size(), std::size_t(1));
}

static void testDownloadsAndSession()
{
    std::string file = tempPath("downloads.json");
    DownloadStore downloads(file);
    DownloadItem d1 = downloads.begin("https://example.com/file.zip", "file.zip", "/tmp/file.zip", 1000);
    CHECK_EQ(d1.state, std::string("in_progress"));
    CHECK(d1.isActive());
    downloads.updateProgress(d1.id, 400, 1000);
    CHECK_EQ(downloads.find(d1.id)->progress(), 0.4);
    DownloadItem d2 = downloads.begin("https://example.com/unknown.bin", "unknown.bin", "/tmp/unknown.bin", -1);
    CHECK(d2.progress() < 0);
    downloads.finish(d2.id, false, "Network error");
    CHECK_EQ(downloads.find(d2.id)->state, std::string("failed"));
    CHECK_EQ(downloads.activeCount(), std::size_t(1));
    CHECK(!downloads.remove(d1.id)); // active downloads cannot be removed
    downloads.save();

    DownloadStore reloaded(file);
    CHECK_EQ(reloaded.find(d1.id)->state, std::string("failed")); // interrupted on exit
    CHECK_EQ(reloaded.find(d2.id)->error, std::string("Network error"));
    DownloadItem d3 = reloaded.begin("https://example.com/a.txt", "a.txt", "/tmp/a.txt", 10);
    reloaded.updateProgress(d3.id, 10, 10);
    reloaded.finish(d3.id, true);
    CHECK_EQ(reloaded.find(d3.id)->progress(), 1.0);
    CHECK_EQ(reloaded.findByUrl("https://example.com/a.txt")->id, d3.id);
    std::size_t before = reloaded.items().size();
    reloaded.clearFinished();
    CHECK_EQ(reloaded.items().size(), std::size_t(0));
    CHECK_EQ(before, std::size_t(3));

    std::string sessionFile = tempPath("session.json");
    SessionStore session(sessionFile);
    CHECK(!session.hasSavedSession());
    std::vector<SessionTab> tabs = { { "https://a.example/", "A", false }, { "https://private.example/", "P", true }, { "https://b.example/", "B", false } };
    session.save(tabs, 2);
    SessionStore restored(sessionFile);
    CHECK(restored.hasSavedSession());
    CHECK_EQ(restored.tabs().size(), std::size_t(2));
    CHECK_EQ(restored.activeIndex(), 1); // "b" was active, private tab skipped
    CHECK_EQ(restored.tabs().at(1).url, std::string("https://b.example/"));
    session.save(tabs, 1); // active tab is private -> first persisted tab
    SessionStore restored2(sessionFile);
    CHECK_EQ(restored2.activeIndex(), 0);
    restored.clear();
    CHECK(!restored.hasSavedSession());
}

static void testSettingsAndAutofill()
{
    std::string file = tempPath("settings.json");
    Settings settings;
    settings.homepage = "https://example.org";
    settings.searchEngine = SearchEngine::DuckDuckGo;
    settings.downloadDirectory = "/tmp/downloads";
    settings.blockPopups = false;
    settings.readerTheme = "sepia";
    settings.readerFontSize = 130;
    settings.defaultZoom = 1.25;
    settings.sleepBackgroundTabs = false;
    settings.enableCosmeticFiltering = false;
    settings.httpsOnly = true;
    settings.userAgent = "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/605.1.15 Custom/1.0";
    CHECK(settings.setShortcut("newTab", "Primary+Alt+T"));
    CHECK(settings.setBlockerAllowed("https://Ads.Example.com/path", true));
    CHECK(settings.isBlockerAllowed("ads.example.com"));
    CHECK(settings.isBlockerAllowed("img.ads.example.com"));
    CHECK(!settings.isBlockerAllowed("example.com"));
    CHECK(!settings.setBlockerAllowed("ads.example.com", true));
    CHECK(settings.setBlockerAllowed("tracker.test", true));
    CHECK_EQ(settings.blockerAllowlist.size(), std::size_t(2));
    CHECK_EQ(normalizeBlockerDomain(" HTTPS://User@WWW.Example.COM:8080/a?b#c "), std::string("www.example.com"));
    CHECK_EQ(normalizeBlockerDomain("bad domain"), std::string());
    CHECK_EQ(normalizeBlockerDomain("*.example.org."), std::string("example.org"));
    settings.save(file);

    Settings loaded;
    loaded.load(file);
    CHECK_EQ(loaded.homepage, std::string("https://example.org"));
    CHECK(loaded.searchEngine == SearchEngine::DuckDuckGo);
    CHECK_EQ(loaded.downloadDirectory, std::string("/tmp/downloads"));
    CHECK(!loaded.blockPopups);
    CHECK_EQ(loaded.readerTheme, std::string("sepia"));
    CHECK_EQ(loaded.blockerAllowlist.size(), std::size_t(2));
    CHECK(loaded.isBlockerAllowed("ADS.EXAMPLE.COM"));
    CHECK(loaded.isBlockerAllowed("mar.ads.example.com"));
    CHECK(loaded.setBlockerAllowed("img.ads.example.com", false));
    CHECK(!loaded.isBlockerAllowed("ads.example.com")); // removing a subdomain removes the covering entry
    CHECK_EQ(loaded.readerFontSize, 130);
    CHECK_EQ(loaded.defaultZoom, 1.25);
    CHECK(!loaded.sleepBackgroundTabs);
    CHECK(!loaded.enableCosmeticFiltering);
    CHECK(loaded.httpsOnly);
    CHECK_EQ(loaded.userAgent, std::string("Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/605.1.15 Custom/1.0"));
    CHECK_EQ(loaded.shortcutFor("newTab"), std::string("Primary+Alt+T"));
    CHECK_EQ(loaded.shortcutFor("closeTab"), std::string("Primary+W"));
    CHECK(loaded.readerThemeCss().find("f4ecd8") != std::string::npos);

    Json hostile = Json::object();
    hostile["searchEngine"] = "nonsense";
    hostile["readerTheme"] = "neon";
    hostile["readerFontSize"] = 9999;
    hostile["defaultZoom"] = 99;
    hostile["userAgent"] = std::string("Bad\r\nX-Injected: 1\t") + std::string(700, 'A');
    hostile["shortcuts"] = Json::parse("{\"newTab\":\"bad+\",\"unknownAction\":\"Primary+Q\"}");
    hostile["blockerAllowlist"] = Json::parse("[\"Good.Example.com\",\"bad domain\",\"\",\"good.example.com\",\"*ok.test\"]");
    Settings sanitized;
    sanitized.fromJson(hostile);
    CHECK(sanitized.searchEngine == SearchEngine::Google);
    CHECK_EQ(sanitized.readerTheme, std::string("light"));
    CHECK_EQ(sanitized.readerFontSize, 100);
    CHECK_EQ(sanitized.defaultZoom, 1.0);
    CHECK(sanitized.shortcuts.empty());
    CHECK_EQ(sanitized.userAgent.size(), std::size_t(512));
    CHECK(sanitized.sleepBackgroundTabs);
    CHECK(sanitized.enableCosmeticFiltering);
    CHECK(!sanitized.httpsOnly);
    CHECK(sanitized.userAgent.find('\r') == std::string::npos);
    CHECK(sanitized.userAgent.find('\n') == std::string::npos);
    CHECK(sanitized.userAgent.find("X-Injected:") == 0 || sanitized.userAgent.find("X-Injected") == 0 || sanitized.userAgent.find("X-Injected") != std::string::npos);
    CHECK_EQ(sanitizeUserAgent("  Custom UA  "), std::string("Custom UA"));
    CHECK_EQ(sanitized.blockerAllowlist.size(), std::size_t(2));
    CHECK(sanitized.isBlockerAllowed("sub.good.example.com"));
    CHECK(sanitized.isBlockerAllowed("ok.test"));

    std::string autofillFile = tempPath("autofill.json");
    AutofillStore autofill(autofillFile);
    AutofillProfile profile;
    profile.label = "Home";
    profile.fullName = "Ada Lovelace";
    profile.email = "ada@example.com";
    profile.phone = "+44 20 7946 0000";
    profile.addressLine = "12 St James's Square";
    profile.city = "London";
    profile.postalCode = "SW1Y 4LB";
    profile.country = "United Kingdom";
    std::string id = autofill.addProfile(profile);
    CHECK_EQ(autofill.defaultProfileId(), id);
    profile.id = id;
    profile.city = "London";
    profile.email = "ada@analytical.example";
    CHECK(autofill.updateProfile(profile));
    AutofillStore reloaded(autofillFile);
    CHECK_EQ(reloaded.profiles().size(), std::size_t(1));
    CHECK_EQ(reloaded.defaultProfile()->email, std::string("ada@analytical.example"));
    CHECK(reloaded.removeProfile(id));
    CHECK(reloaded.defaultProfile() == nullptr);
}

static void testContentBlocker()
{
    std::string rulesPath = util::pathJoin(WB_RESOURCES_DIR, "content-blocker.json");
    ContentBlocker blocker;
    std::string error;
    CHECK(blocker.loadFromFile(rulesPath, &error));
    if (!error.empty())
        std::fprintf(stderr, "content blocker load error: %s\n", error.c_str());
    CHECK_EQ(blocker.ruleCount(), std::size_t(6));

    CHECK(blocker.shouldBlock("https://ad.doubleclick.net/ad.js", "https://site.example/", "script"));
    CHECK(blocker.shouldBlock("https://ad.doubleclick.net/ad.js", "https://site.example/", "document"));
    CHECK(!blocker.shouldBlock("https://doubleclick.net.evil.example/x", "https://site.example/", "image"));
    CHECK(blocker.shouldBlock("https://ads.example.com/banner.png", "https://site.example/", "image"));
    CHECK(!blocker.shouldBlock("https://ads.example.com/banner.png", "https://ads.example.com/", "image")); // first-party not blocked
    CHECK(blocker.shouldBlock("https://cdn.ads.example.net/x.jpg", "https://news.example.com/story", "image"));
    CHECK(!blocker.shouldBlock("https://cdn.ads.example.net/x.jpg", "https://other.example.com/story", "image"));

    ContentBlockerDecision decision = blocker.evaluate("https://cdn.ads.example.net/x.jpg", "https://news.example.com/story", "image");
    CHECK(decision.blocked);
    CHECK_EQ(decision.hiddenSelectors.size(), std::size_t(1));
    if (!decision.hiddenSelectors.empty())
        CHECK(decision.hiddenSelectors.front().find(".ad-banner") != std::string::npos);
    CHECK_EQ(blocker.cssForPage("https://news.example.com/story").find(".newsletter-popup") != std::string::npos, true);
    CHECK_EQ(blocker.cssForPage("https://other.example/").find("ad-banner") != std::string::npos, false);

    // ignore-previous-rules
    ContentBlocker overrideBlocker;
    CHECK(overrideBlocker.loadRules(Json::parse("[{\"trigger\":{\"url-filter\":\".*\"},\"action\":{\"type\":\"block\"}},{\"trigger\":{\"url-filter\":\"example\\\\.com/ok\",\"if-domain\":[\"example.com\"]},\"action\":{\"type\":\"ignore-previous-rules\"}}]")));
    CHECK(overrideBlocker.shouldBlock("https://example.com/no", "https://example.com/", "document"));
    CHECK(!overrideBlocker.shouldBlock("https://example.com/ok", "https://example.com/", "document"));

    // Invalid rules
    ContentBlocker bad;
    CHECK(!bad.loadRules(Json::parse("{}"), &error));
    CHECK(!bad.loadRules(Json::parse("[{\"trigger\":{},\"action\":{\"type\":\"explode\"}}]"), &error));
    CHECK(!bad.loadRules(Json::parse("[{\"trigger\":{},\"action\":{\"type\":\"css-display-none\"}}]"), &error));
    CHECK(!bad.loadRules(Json::parse("[{\"trigger\":{\"url-filter\":\"[\"},\"action\":{\"type\":\"block\"}}]"), &error));

    // Round trip through normalized JSON
    ContentBlocker roundTrip;
    CHECK(roundTrip.loadRules(Json::parse(blocker.rulesJson()), &error));
    CHECK_EQ(roundTrip.ruleCount(), blocker.ruleCount());
    CHECK(roundTrip.shouldBlock("https://ads.example.com/x", "https://site.example/", "fetch"));
}

static void testExtensions()
{
    // Match patterns
    CHECK(matchPattern("<all_urls>", "https://example.com/x"));
    CHECK(matchPattern("<all_urls>", "file:///tmp/a.html"));
    CHECK(!matchPattern("<all_urls>", "safari-ext://abc/popup.html"));
    CHECK(matchPattern("*://*.example.com/*", "https://a.example.com/x"));
    CHECK(matchPattern("*://*.example.com/*", "http://example.com/"));
    CHECK(!matchPattern("*://*.example.com/*", "https://notexample.com/"));
    CHECK(!matchPattern("https://example.com/*", "http://example.com/"));
    CHECK(matchPattern("https://example.com/docs/*", "https://example.com/docs/a/b"));
    CHECK(!matchPattern("https://example.com/docs/*", "https://example.com/other"));
    CHECK(matchPattern("http://*/*", "http://x.test/"));
    CHECK(isValidMatchPattern("<all_urls>"));
    CHECK(isValidMatchPattern("*://*.example.com/*"));
    CHECK(!isValidMatchPattern("example.com/*"));
    CHECK(!isValidMatchPattern("https://example.com"));
    CHECK(!isValidMatchPattern("ftp:/x"));
    CHECK(!isValidMatchPattern("*://foo.*.com/*"));

    // Sample extensions that ship with the browser
    std::string extRoot = util::pathJoin(WB_RESOURCES_DIR, "extensions");
    std::string error;
    ExtensionManifest tint = loadExtensionFromDirectory(util::pathJoin(extRoot, "reading-tint"), &error);
    CHECK(tint.valid);
    if (!tint.valid)
        std::fprintf(stderr, "reading-tint error: %s\n", error.c_str());
    CHECK_EQ(tint.manifestVersion, 2);
    CHECK_EQ(tint.name, std::string("Reading Tint"));
    CHECK_EQ(tint.popup, std::string("popup.html"));
    CHECK_EQ(tint.contentScripts.size(), std::size_t(1));
    CHECK_EQ(tint.contentScripts.front().runAt, std::string("document_end"));
    CHECK(tint.hasPermission("storage"));
    CHECK(tint.iconPath().size() > 0);

    ExtensionManifest collector = loadExtensionFromDirectory(util::pathJoin(extRoot, "link-collector"), &error);
    CHECK(collector.valid);
    if (!collector.valid)
        std::fprintf(stderr, "link-collector error: %s\n", error.c_str());
    CHECK_EQ(collector.name, std::string("Link Collector")); // resolved from _locales
    CHECK_EQ(collector.description, std::string("Shift+click a link to save it to a reading queue in the toolbar."));
    CHECK_EQ(collector.defaultTitle, std::string("Collected Links"));
    CHECK_EQ(collector.backgroundScripts.size(), std::size_t(1));
    CHECK_EQ(collector.backgroundScripts.front(), std::string("background.js"));
    CHECK(collector.hasPermission("webRequestBlocking"));
    CHECK_EQ(collector.id, extensionIdForDirectory(util::pathJoin(extRoot, "link-collector")));

    // Invalid manifests
    auto parseText = [&](const std::string& text) {
        std::string dir = tempPath("ext");
        return parseExtensionManifest(text, dir, "testid", &error);
    };
    CHECK(!parseText("not json").valid);
    CHECK(!parseText("{\"manifest_version\":3,\"name\":\"X\",\"version\":\"1\",\"background\":{\"service_worker\":\"bg.js\"}}").valid);
    CHECK(error.find("Manifest V3") != std::string::npos || error.find("Manifest V3") != std::string::npos);
    CHECK(!parseText("{\"manifest_version\":2,\"version\":\"1\"}").valid);
    CHECK(!parseText("{\"manifest_version\":2,\"name\":\"X\",\"version\":\"1\",\"content_scripts\":[{\"matches\":[\"bad\"],\"js\":[\"a.js\"]}]}").valid);
    CHECK(!parseText("{\"manifest_version\":2,\"name\":\"X\",\"version\":\"1\",\"content_scripts\":[{\"matches\":[\"<all_urls>\"],\"js\":[\"../../etc/passwd\"]}]}").valid);
    CHECK(!parseText("{\"manifest_version\":2,\"name\":\"X\",\"version\":\"1\",\"content_scripts\":[{\"matches\":[\"<all_urls>\"],\"js\":[\"missing.js\"]}]}").valid);
    CHECK(!parseText("{\"manifest_version\":2,\"name\":\"X\",\"version\":\"1\",\"background\":{\"scripts\":[\"missing.js\"]}}").valid);

    // Store install / enable / disable / uninstall
    std::string extDir = tempPath("exts");
    std::string stateFile = util::pathJoin(extDir, "state.json");
    util::ensureDir(extDir);
    ExtensionStore store(extDir, stateFile);
    store.loadAll();
    CHECK_EQ(store.list().size(), std::size_t(0));
    CHECK(store.installFromDirectory(util::pathJoin(extRoot, "reading-tint"), &error));
    CHECK(store.installFromDirectory(util::pathJoin(extRoot, "link-collector"), &error));
    CHECK_EQ(store.list().size(), std::size_t(2));
    CHECK_EQ(store.enabledCount(), std::size_t(2));
    CHECK(store.directoryFor(tint.id).find("reading-tint") != std::string::npos);
    CHECK(store.setEnabled(tint.id, false));
    CHECK(!store.isEnabled(tint.id));
    CHECK(store.enabledManifest(tint.id) == nullptr);
    // Installing twice replaces, not duplicates
    CHECK(store.installFromDirectory(util::pathJoin(extRoot, "reading-tint"), &error, true));
    CHECK_EQ(store.list().size(), std::size_t(2));
    CHECK(store.isEnabled(tint.id));
    ExtensionStore reloaded(extDir, stateFile);
    reloaded.loadAll();
    CHECK_EQ(reloaded.list().size(), std::size_t(2));
    CHECK(reloaded.isEnabled(collector.id));
    CHECK(reloaded.uninstall(collector.id));
    CHECK_EQ(reloaded.list().size(), std::size_t(1));
    CHECK(!reloaded.uninstall("nope"));

    // Injection plan
    std::string extDir2 = tempPath("exts2");
    util::ensureDir(extDir2);
    ExtensionStore store2(extDir2, util::pathJoin(extDir2, "state.json"));
    store2.loadAll();
    CHECK(store2.installFromDirectory(util::pathJoin(extRoot, "reading-tint"), &error));
    CHECK(store2.installFromDirectory(util::pathJoin(extRoot, "link-collector"), &error));
    auto idle = extpages::contentScriptInjections(store2, "https://example.com/page", 7, "document_idle", "webkit");
    CHECK_EQ(idle.size(), std::size_t(1)); // link-collector runs at document_idle
    CHECK_EQ(idle.front().extensionId, collector.id);
    CHECK(idle.front().js.find("__safariExtBoot") != std::string::npos);
    CHECK(idle.front().js.find("link-collector:add") != std::string::npos);
    auto end = extpages::contentScriptInjections(store2, "https://example.com/page", 7, "document_end", "webkit");
    CHECK_EQ(end.size(), std::size_t(1)); // reading-tint at document_end
    CHECK(end.front().js.find("data-reading-tint") != std::string::npos);
    CHECK_EQ(extpages::contentScriptInjections(store2, "https://www.google.com/search?q=x", 7, "document_end", "webkit").size(), std::size_t(0)); // excluded
    CHECK_EQ(extpages::contentScriptInjections(store2, "about:blank", 7, "document_end", "webkit").size(), std::size_t(0));
    CHECK_EQ(extpages::contentScriptInjections(store2, "https://example.com/", 7, "document_start", "webkit").size(), std::size_t(0));
    CHECK_EQ(end.front().contextId, extpages::contextIdForContent(7, tint.id, "document_end"));

    // Extension pages: popup served as file (desktop) and inlined (Android)
    std::string popupUrl = "safari-ext://" + tint.id + "/popup.html";
    extpages::SchemeReply raw = extpages::serveSchemeRequest(store2, popupUrl, false, "webkit", 3);
    CHECK(raw.found);
    CHECK(raw.mime.rfind("text/html", 0) == 0);
    CHECK(raw.body.find("<script src=\"popup.js\">") != std::string::npos);
    CHECK(raw.body.find("__safariExtBoot") == std::string::npos);
    extpages::SchemeReply inlined = extpages::serveSchemeRequest(store2, popupUrl, true, "prompt", 3);
    CHECK(inlined.found);
    CHECK(inlined.body.find("__safariExtBoot") != std::string::npos);
    CHECK(inlined.body.find("\"transport\":\"prompt\"") != std::string::npos);
    CHECK(inlined.body.find("<script src=") == std::string::npos);
    CHECK(inlined.body.find("reading-tint:set") != std::string::npos); // popup.js inlined
    CHECK(inlined.body.find("<style data-from=\"popup.css\">") != std::string::npos);
    extpages::SchemeReply js = extpages::serveSchemeRequest(store2, "safari-ext://" + tint.id + "/popup.js", false, "webkit", 3);
    CHECK(js.found);
    CHECK(js.mime.find("javascript") != std::string::npos);
    extpages::SchemeReply traversal = extpages::serveSchemeRequest(store2, "safari-ext://" + tint.id + "/../manifest.json", false, "webkit", 3);
    CHECK(traversal.found && traversal.body == "Not found"); // directory traversal is refused
    CHECK(!extpages::serveSchemeRequest(store2, "safari-ext://unknown/popup.html", false, "webkit", 3).found);
    extpages::SchemeReply bg = extpages::serveSchemeRequest(store2, "safari-ext://" + collector.id + "/_generated_background_page.html", true, "prompt", -1);
    CHECK(bg.found);
    CHECK(bg.body.find("background.js") == std::string::npos || bg.body.find("<script src=") == std::string::npos);
    CHECK(bg.body.find("webRequest.onBeforeRequest") != std::string::npos); // background.js inlined
    extpages::SchemeReply bgRaw = extpages::serveSchemeRequest(store2, "safari-ext://" + collector.id + "/_generated_background_page.html", false, "webkit", -1);
    CHECK(bgRaw.body.find("<script src=\"safari-ext://" + collector.id + "/background.js\"></script>") != std::string::npos);
}

static void testExtensionRuntime()
{
    std::string extRoot = util::pathJoin(WB_RESOURCES_DIR, "extensions");
    std::string extDir = tempPath("exts");
    util::ensureDir(extDir);
    ExtensionStore store(extDir, util::pathJoin(extDir, "state.json"));
    store.loadAll();
    std::string error;
    CHECK(store.installFromDirectory(util::pathJoin(extRoot, "link-collector"), &error));
    const ExtensionRecord* record = store.list().front();
    const std::string extId = record->manifest.id;

    ExtensionRuntime runtime(store, util::pathJoin(extDir, "runtime-state.json"));
    int nextTabId = 100;
    Json fakeTabs = Json::array();
    {
        Json tab = Json::object();
        tab["id"] = 1;
        tab["index"] = 0;
        tab["windowId"] = 1;
        tab["active"] = true;
        tab["url"] = "https://example.com/";
        tab["title"] = "Example";
        tab["status"] = "complete";
        fakeTabs.push(tab);
    }
    runtime.setHostCall([&](const std::string& op, const Json& args, const std::string&) -> Json {
        if (op == "tabs.query")
            return fakeTabs;
        if (op == "tabs.get") {
            for (const Json& tab : fakeTabs.items()) {
                if (tab.getInt("id") == args.getInt("tabId"))
                    return tab;
            }
            return Json();
        }
        if (op == "tabs.create" || op == "windows.create") {
            Json tab = Json::object();
            tab["id"] = ++nextTabId;
            tab["index"] = static_cast<int>(fakeTabs.size());
            tab["windowId"] = 1;
            tab["active"] = args.getBool("active", true);
            tab["url"] = args.getString("url");
            tab["title"] = "";
            tab["status"] = "loading";
            fakeTabs.push(tab);
            return tab;
        }
        if (op == "tabs.update") {
            for (Json& tab : fakeTabs.items()) {
                if (tab.getInt("id") == args.getInt("tabId") && args.at("props").isObject()) {
                    if (args.at("props").contains("url"))
                        tab["url"] = args.at("props").getString("url");
                }
            }
            return Json();
        }
        if (op == "tabs.remove") {
            Json kept = Json::array();
            for (const Json& tab : fakeTabs.items()) {
                if (tab.getInt("id") != args.getInt("tabId"))
                    kept.push(tab);
            }
            fakeTabs = kept;
            return Json();
        }
        if (op == "tabs.executeScript")
            return Json();
        return Json();
    });

    auto send = [&](const std::string& contextId, const std::string& method, const Json& params, long long now = 0) -> std::string {
        Json req = Json::object();
        req["id"] = 1;
        req["method"] = method;
        req["params"] = params;
        return runtime.handleRequest(extId, contextId, req.dump(-1), now);
    };
    auto parseResponse = [](const std::string& text) { return Json::parse(text); };

    // Unregistered context is rejected
    CHECK(parseResponse(send("bg", "storage.local.get", Json::parse("{\"keys\":null}"))).getBool("ok") == false);

    // Register background and content contexts
    runtime.registerContext(extId, "bg", -1, "background", "safari-ext://" + extId + "/_generated_background_page.html");
    runtime.registerContext(extId, extpages::contextIdForContent(1, extId, "document_idle"), 1, "content", "https://example.com/");
    std::vector<ExtensionOutbound> startup = runtime.takeOutbound();
    bool sawInstalled = false, sawStartup = false;
    for (const auto& out : startup) {
        if (out.js.find("runtime.onInstalled") != std::string::npos && out.js.find("install") != std::string::npos)
            sawInstalled = true;
        if (out.js.find("runtime.onStartup") != std::string::npos)
            sawStartup = true;
    }
    CHECK(sawInstalled);
    CHECK(sawStartup);
    // Second registration in the same version does not fire onInstalled again
    runtime.unregisterContext(extId, "bg");
    runtime.registerContext(extId, "bg", -1, "background", "safari-ext://" + extId + "/_generated_background_page.html");
    startup = runtime.takeOutbound();
    sawInstalled = false;
    for (const auto& out : startup) {
        if (out.js.find("runtime.onInstalled") != std::string::npos)
            sawInstalled = true;
    }
    CHECK(!sawInstalled);

    // storage set/get + onChanged broadcast
    Json setParams = Json::parse("{\"items\":{\"links\":[{\"url\":\"https://a.example/\"}],\"tintEnabled\":true}}");
    std::string contentCtx = extpages::contextIdForContent(1, extId, "document_idle");
    CHECK(parseResponse(send(contentCtx, "storage.local.set", setParams)).getBool("ok"));
    std::vector<ExtensionOutbound> events = runtime.takeOutbound();
    bool sawStorageEvent = false;
    for (const auto& out : events) {
        if (out.js.find("storage.onChanged") != std::string::npos && out.js.find("tintEnabled") != std::string::npos)
            sawStorageEvent = true;
    }
    CHECK(sawStorageEvent);
    Json got = parseResponse(send(contentCtx, "storage.local.get", Json::parse("{\"keys\":{\"tintEnabled\":false,\"missing\":42}}")));
    CHECK(got.getBool("ok"));
    CHECK(got.at("result").getBool("tintEnabled"));
    CHECK_EQ(got.at("result").getInt("missing"), 42);
    CHECK(!got.at("result").contains("links")); // defaults only for missing keys
    got = parseResponse(send(contentCtx, "storage.local.get", Json::parse("{\"keys\":null}")));
    CHECK(got.at("result").contains("links"));
    got = parseResponse(send(contentCtx, "storage.local.remove", Json::parse("{\"keys\":\"tintEnabled\"}")));
    CHECK(got.getBool("ok"));
    runtime.takeOutbound();
    got = parseResponse(send(contentCtx, "storage.local.get", Json::parse("{\"keys\":\"tintEnabled\"}")));
    CHECK(!got.at("result").contains("tintEnabled"));
    got = parseResponse(send(contentCtx, "storage.local.clear", Json::object()));
    CHECK(got.getBool("ok"));
    runtime.takeOutbound();

    // runtime.sendMessage from content -> background, async response back
    Json msgParams = Json::object();
    msgParams["message"] = Json::parse("{\"type\":\"link-collector:add\",\"url\":\"https://a.example/\",\"title\":\"A\"}");
    std::string deferred = send(contentCtx, "runtime.sendMessage", msgParams, 1000);
    CHECK_EQ(deferred, std::string()); // response arrives later
    CHECK_EQ(runtime.pendingCount(), std::size_t(1));
    std::vector<ExtensionOutbound> fanout = runtime.takeOutbound();
    CHECK_EQ(fanout.size(), std::size_t(1));
    CHECK_EQ(fanout.front().contextId, std::string("bg"));
    CHECK(fanout.front().js.find("runtime.onMessage") != std::string::npos);
    CHECK(fanout.front().js.find("link-collector:add") != std::string::npos);
    // Extract the generated messageId
    std::string js = fanout.front().js;
    std::size_t idPos = js.find("m1");
    CHECK(idPos != std::string::npos);
    Json respondParams = Json::parse("{\"messageId\":\"m1\",\"response\":{\"ok\":true,\"count\":1}}");
    CHECK_EQ(send("bg", "runtime._respond", respondParams), std::string());
    std::vector<ExtensionOutbound> replies = runtime.takeOutbound();
    CHECK_EQ(replies.size(), std::size_t(1));
    CHECK_EQ(replies.front().contextId, contentCtx);
    CHECK(replies.front().js.find("\\\"ok\\\":true") != std::string::npos);
    CHECK(replies.front().js.find("\\\"count\\\":1") != std::string::npos);
    CHECK_EQ(runtime.pendingCount(), std::size_t(0));

    // No receiver -> immediate null result
    runtime.unregisterContext(extId, "bg");
    got = parseResponse(send(contentCtx, "runtime.sendMessage", msgParams, 2000));
    CHECK(got.getBool("ok"));
    CHECK(got.at("result").isNull());
    CHECK_EQ(runtime.pendingCount(), std::size_t(0));
    runtime.registerContext(extId, "bg", -1, "background", "safari-ext://" + extId + "/_generated_background_page.html");
    runtime.takeOutbound();

    // Send to a tab -> content script
    runtime.registerContext(extId, contentCtx, 1, "content", "https://example.com/");
    Json tabMsg = Json::object();
    tabMsg["tabId"] = 1;
    tabMsg["message"] = Json::parse("{\"type\":\"hello\"}");
    CHECK_EQ(send("bg", "tabs.sendMessage", tabMsg, 3000), std::string());
    fanout = runtime.takeOutbound();
    CHECK_EQ(fanout.size(), std::size_t(1));
    CHECK_EQ(fanout.front().contextId, contentCtx);
    CHECK(fanout.front().js.find("sender") != std::string::npos);
    got = parseResponse(send("bg", "tabs.sendMessage", Json::parse("{\"tabId\":99,\"message\":null}")));
    CHECK(!got.getBool("ok")); // receiving end does not exist

    // Timeout for unanswered messages
    runtime.expirePending(3000 + 6000, 5000);
    replies = runtime.takeOutbound();
    CHECK_EQ(replies.size(), std::size_t(1));
    CHECK(replies.front().js.find("\\\"pendingId\\\":1") != std::string::npos);
    CHECK_EQ(runtime.pendingCount(), std::size_t(0));

    // browserAction state
    CHECK(parseResponse(send("bg", "browserAction.setBadgeText", Json::parse("{\"details\":{\"text\":\"3\"}}"))).getBool("ok"));
    CHECK(parseResponse(send("bg", "browserAction.setBadgeBackgroundColor", Json::parse("{\"details\":{\"color\":[0,113,227,255]}}"))).getBool("ok"));
    CHECK(parseResponse(send("bg", "browserAction.setTitle", Json::parse("{\"details\":{\"title\":\"Collected (3)\"}}"))).getBool("ok"));
    CHECK_EQ(runtime.actionState(extId).badgeText, std::string("3"));
    CHECK_EQ(runtime.actionState(extId).badgeColor, std::string("rgba(0,113,227,1.00)"));
    CHECK_EQ(runtime.actionState(extId).title, std::string("Collected (3)"));
    got = parseResponse(send("bg", "browserAction.getBadgeText", Json::object()));
    CHECK_EQ(got.getString("result"), std::string("3"));
    got = parseResponse(send("bg", "browserAction.getPopup", Json::object()));
    CHECK_EQ(got.getString("result"), std::string("popup.html")); // manifest default
    CHECK(parseResponse(send("bg", "browserAction.setPopup", Json::parse("{\"details\":{\"popup\":\"popup.html\"}}"))).getBool("ok"));

    // tabs API
    got = parseResponse(send("bg", "tabs.query", Json::parse("{\"queryInfo\":{\"active\":true}}")));
    CHECK(got.getBool("ok"));
    CHECK_EQ(got.at("result").size(), std::size_t(1));
    got = parseResponse(send("bg", "tabs.query", Json::parse("{\"queryInfo\":{\"url\":\"https://example.com/*\"}}")));
    CHECK_EQ(got.at("result").size(), std::size_t(1));
    got = parseResponse(send("bg", "tabs.query", Json::parse("{\"queryInfo\":{\"url\":\"https://other.example/*\"}}")));
    CHECK_EQ(got.at("result").size(), std::size_t(0));
    got = parseResponse(send("bg", "tabs.create", Json::parse("{\"props\":{\"url\":\"https://new.example/\",\"active\":true}}")));
    CHECK(got.getBool("ok"));
    CHECK_EQ(got.at("result").getInt("id"), 101);
    CHECK_EQ(got.at("result").getString("url"), std::string("https://new.example/"));
    got = parseResponse(send("bg", "tabs.get", Json::parse("{\"tabId\":101}")));
    CHECK_EQ(got.at("result").getString("url"), std::string("https://new.example/"));
    got = parseResponse(send("bg", "tabs.get", Json::parse("{\"tabId\":555}")));
    CHECK(!got.getBool("ok"));
    CHECK(parseResponse(send("bg", "tabs.update", Json::parse("{\"tabId\":101,\"props\":{\"url\":\"https://updated.example/\"}}"))).getBool("ok"));
    CHECK(parseResponse(send("bg", "tabs.remove", Json::parse("{\"tabId\":101}"))).getBool("ok"));
    CHECK(!parseResponse(send("bg", "tabs.get", Json::parse("{\"tabId\":101}"))).getBool("ok"));
    got = parseResponse(send("bg", "tabs.executeScript", Json::parse("{\"tabId\":1,\"details\":{\"code\":\"document.title = 'x';\"}}")));
    CHECK(got.getBool("ok"));
    CHECK(got.at("result").isArray());

    // webRequest blocking filter
    Json filter = Json::parse("{\"filter\":{\"urls\":[\"*://*.doubleclick.net/*\"],\"types\":[\"main_frame\"]}}");
    CHECK(parseResponse(send("bg", "webRequest.addBlockingListener", filter)).getBool("ok"));
    std::string blocker;
    CHECK(runtime.shouldBlockUrl("https://ad.doubleclick.net/x", "https://site.example/", "document", &blocker));
    CHECK_EQ(blocker, extId);
    CHECK(!runtime.shouldBlockUrl("https://ad.doubleclick.net/x", "https://site.example/", "script"));
    CHECK(!runtime.shouldBlockUrl("https://example.com/", "https://site.example/", "document"));

    // Events relayed to background
    runtime.tabEvent("tabs.onUpdated", 1, Json::parse("{\"status\":\"complete\"}"), fakeTabs.at(std::size_t(0)));
    events = runtime.takeOutbound();
    bool sawTabUpdate = false;
    for (const auto& out : events) {
        if (out.contextId == "bg" && out.js.find("tabs.onUpdated") != std::string::npos)
            sawTabUpdate = true;
    }
    CHECK(sawTabUpdate);
    runtime.actionClicked(extId, fakeTabs.at(std::size_t(0)));
    events = runtime.takeOutbound();
    CHECK_EQ(events.size(), std::size_t(1));
    CHECK(events.front().js.find("browserAction.onClicked") != std::string::npos);

    // State persists across instances
    runtime.save();
    ExtensionRuntime reloaded(store, util::pathJoin(extDir, "runtime-state.json"));
    CHECK_EQ(reloaded.actionState(extId).badgeText, std::string("3"));
    CHECK_EQ(reloaded.actionState(extId).badgeColor, std::string("rgba(0,113,227,1.00)"));

    // Disabled extensions stop working
    CHECK(store.setEnabled(extId, false));
    got = parseResponse(send("content", "storage.local.get", Json::parse("{\"keys\":null}")));
    CHECK(!got.getBool("ok"));
    CHECK(!reloaded.shouldBlockUrl("https://ad.doubleclick.net/x", "https://site.example/", "document"));
    got = parseResponse(send("bg", "runtime.getManifest", Json::object()));
    CHECK(!got.getBool("ok"));
    CHECK(store.setEnabled(extId, true));
    got = parseResponse(send("bg", "runtime._hello", Json::object()));
    CHECK(got.getBool("ok"));
    CHECK_EQ(extpages::serveSchemeRequest(store, "safari-ext://" + extId + "/manifest.json", false, "webkit", -1).body.find("Link Collector"), std::string::npos); // manifest.json is never served to pages
    Json manifestForBoot = Json::parse(extpages::manifestJson(store.find(extId)->manifest));
    CHECK_EQ(manifestForBoot.getString("name"), std::string("Link Collector"));
    got = parseResponse(send("bg", "nonexistent.method", Json::object()));
    CHECK(!got.getBool("ok"));
}

static void testExtensionSecurity()
{
    // Root-relative paths (used by real Manifest V2 extensions such as uBlock Origin) are
    // resolved relative to the extension root; traversal, schemes and drive letters are refused.
    CHECK_EQ(ExtensionManifest::safeRelativePath("/js/vapi.js"), std::string("js/vapi.js"));
    CHECK_EQ(ExtensionManifest::safeRelativePath("//js/./vapi.js"), std::string("js/vapi.js"));
    CHECK(ExtensionManifest::safeRelativePath("../x.js").empty());
    CHECK(ExtensionManifest::safeRelativePath("js/../../x.js").empty());
    CHECK(ExtensionManifest::safeRelativePath("C:/x.js").empty());
    CHECK(ExtensionManifest::safeRelativePath("http://x/y.js").empty());
    CHECK(ExtensionManifest::safeRelativePath("js/ok.js").size() > 0);
    CHECK(ExtensionManifest::safeRelativePath("js\\ok.js").size() > 0);

    // A trimmed-down extension shaped like uBlock Origin 1.78: root-relative content scripts,
    // background page with module scripts, options_ui, CSP, web_accessible_resources, and the
    // MV2 permissions uBO declares.
    std::string src = tempPath("ubo-mini-src");
    util::ensureDir(util::pathJoin(src, "js/scriptlets"));
    util::ensureDir(util::pathJoin(src, "web_accessible_resources"));
    util::writeFileAtomic(util::pathJoin(src, "background.html"), "<!doctype html><html><head><title>bg</title></head><body><script src=\"/js/start.js\"></script></body></html>");
    util::writeFileAtomic(util::pathJoin(src, "popup.html"), "<!doctype html><html><head><title>popup</title></head><body><script src=\"/js/popup.js\"></script></body></html>");
    util::writeFileAtomic(util::pathJoin(src, "dashboard.html"), "<!doctype html><html><head><title>dashboard</title></head><body></body></html>");
    util::writeFileAtomic(util::pathJoin(src, "js/vapi.js"), "self.vAPI = self.vAPI || {};");
    util::writeFileAtomic(util::pathJoin(src, "js/vapi-client.js"), "self.vAPI.messaging = {};");
    util::writeFileAtomic(util::pathJoin(src, "js/contentscript.js"), "self.vAPI.contentscript = true;");
    util::writeFileAtomic(util::pathJoin(src, "js/scriptlets/subscriber.js"), "self.vAPI.subscriber = true;");
    util::writeFileAtomic(util::pathJoin(src, "js/start.js"), "export const ready = true;");
    util::writeFileAtomic(util::pathJoin(src, "style.css"), "#ad{display:none!important;}");
    util::writeFileAtomic(util::pathJoin(src, "web_accessible_resources/scriptlet.js"), "export default 1;");
    util::writeFileAtomic(util::pathJoin(src, "manifest.json"),
        "{"
        "\"manifest_version\":2,"
        "\"name\":\"uBO Mini\","
        "\"version\":\"1.78.0\","
        "\"description\":\"uBlock Origin shaped test extension\","
        "\"background\":{\"page\":\"background.html\"},"
        "\"browser_action\":{\"default_title\":\"Mini\",\"default_popup\":\"popup.html\"},"
        "\"options_ui\":{\"page\":\"dashboard.html\",\"open_in_tab\":true},"
        "\"content_security_policy\":\"script-src 'self'; object-src 'self'\","
        "\"web_accessible_resources\":[\"/web_accessible_resources/*\"],"
        "\"permissions\":[\"alarms\",\"contextMenus\",\"privacy\",\"storage\",\"tabs\",\"unlimitedStorage\",\"webNavigation\",\"webRequest\",\"webRequestBlocking\",\"<all_urls>\"],"
        "\"content_scripts\":["
        "{\"matches\":[\"http://*/*\",\"https://*/*\"],\"js\":[\"/js/vapi.js\",\"/js/vapi-client.js\",\"/js/contentscript.js\"],\"run_at\":\"document_start\",\"all_frames\":true},"
        "{\"matches\":[\"https://example.com/*\"],\"js\":[\"js/scriptlets/subscriber.js\"],\"run_at\":\"document_idle\"}"
        "]"
        "}");
    std::string error;
    ExtensionManifest shaped = loadExtensionFromDirectory(src, &error);
    CHECK(shaped.valid);
    if (!shaped.valid)
        std::fprintf(stderr, "ubo-mini error: %s\n", error.c_str());
    CHECK_EQ(shaped.backgroundPage, std::string("background.html"));
    CHECK_EQ(shaped.optionsPage, std::string("dashboard.html"));
    CHECK_EQ(shaped.webAccessibleResources.size(), std::size_t(1));
    if (!shaped.webAccessibleResources.empty())
        CHECK_EQ(shaped.webAccessibleResources.front(), std::string("web_accessible_resources/*"));
    CHECK(shaped.hasHostPermission("https://example.com/page"));
    CHECK(shaped.hasHostPermission("http://plain.example/"));
    CHECK(shaped.isWebAccessibleResource("/web_accessible_resources/scriptlet.js"));
    CHECK(!shaped.isWebAccessibleResource("/js/start.js"));
    CHECK_EQ(shaped.contentScripts.front().js.front(), std::string("js/vapi.js"));
    CHECK_EQ(shaped.contentSecurityPolicy, std::string("script-src 'self'; object-src 'self'"));
    CHECK(!loadExtensionFromDirectory(src, &error).contentScripts.empty());

    std::string extDir = tempPath("exts-sec");
    util::ensureDir(extDir);
    ExtensionStore store(extDir, util::pathJoin(extDir, "state.json"));
    store.loadAll();
    CHECK(store.installFromDirectory(src, &error));
    const ExtensionRecord* record = store.find(shaped.id);
    CHECK(record != nullptr);
    if (record)
        CHECK(record->enabled);
    const ExtensionManifest& m = record->manifest;

    // CSP: unsafe directives are replaced by the strict MV2 policy; safe directives are kept.
    ExtensionManifest cspManifest = m;
    cspManifest.contentSecurityPolicy = "script-src 'self' 'unsafe-eval'; object-src 'self'";
    CHECK(extpages::contentSecurityPolicyFor(cspManifest).find("unsafe-eval") == std::string::npos);
    CHECK(extpages::contentSecurityPolicyFor(cspManifest).find("script-src 'self'; object-src 'self'") != std::string::npos);
    cspManifest.contentSecurityPolicy = "script-src 'self'; object-src 'self'; connect-src 'self'";
    CHECK(extpages::contentSecurityPolicyFor(cspManifest).find("connect-src 'self'") != std::string::npos);
    cspManifest.contentSecurityPolicy = "default-src 'self'";
    std::string effective = extpages::contentSecurityPolicyFor(cspManifest);
    CHECK(effective.find("script-src 'self'") != std::string::npos);
    CHECK(effective.find("object-src 'self'") != std::string::npos);
    cspManifest.contentSecurityPolicy = "script-src 'self' https://cdn.example/x.js; object-src 'self'";
    CHECK(extpages::contentSecurityPolicyFor(cspManifest).find("cdn.example") == std::string::npos);
    CHECK(extpages::contentSecurityPolicyFor(cspManifest).find("script-src 'self'; object-src 'self'") != std::string::npos);

    // Raw extension pages get the CSP meta tag and root-relative scripts stay inside the extension.
    auto popupRaw = extpages::serveSchemeRequest(store, "safari-ext://" + m.id + "/popup.html", false, "webkit", 3);
    CHECK(popupRaw.found);
    CHECK(popupRaw.body.find("Content-Security-Policy") != std::string::npos);
    CHECK(popupRaw.body.find("object-src") != std::string::npos);
    auto inlinedPopup = extpages::serveSchemeRequest(store, "safari-ext://" + m.id + "/popup.html", true, "prompt", 3);
    CHECK(inlinedPopup.found);
    auto bgRaw = extpages::serveSchemeRequest(store, "safari-ext://" + m.id + "/background.html", false, "webkit", -1);
    CHECK(bgRaw.found);
    CHECK(bgRaw.body.find("Content-Security-Policy") != std::string::npos);

    // Content script plan: injected bundle carries a random per-context token.
    auto plan = extpages::contentScriptInjections(store, "https://example.com/page", 3, "document_start", "webkit");
    CHECK_EQ(plan.size(), std::size_t(1));
    if (!plan.empty()) {
        CHECK_EQ(plan.front().contextId, extpages::contextIdForContent(3, m.id, "document_start"));
        CHECK_EQ(plan.front().token.size(), std::size_t(32));
        CHECK(plan.front().js.find("\"token\":\"") != std::string::npos);
        CHECK(plan.front().js.find("self.vAPI.contentscript") != std::string::npos);
        CHECK(plan.front().js.size() > std::size_t(2000));
    }
    auto secondPlan = extpages::contentScriptInjections(store, "https://example.com/page", 3, "document_start", "webkit");
    if (!plan.empty() && !secondPlan.empty())
        CHECK(plan.front().token != secondPlan.front().token);

    // Runtime with security checks.
    std::string runtimePath = util::pathJoin(extDir, "runtime-state.json");
    ExtensionRuntime runtime(store, runtimePath);
    std::vector<std::string> ops;
    std::string lastInsertCss;
    Json tab = Json::parse("{\"id\":1,\"index\":0,\"windowId\":1,\"active\":true,\"url\":\"https://example.com/\",\"title\":\"Example\",\"status\":\"complete\"}");
    Json fakeTabs = Json::array();
    fakeTabs.push(tab);
    runtime.setHostCall([&](const std::string& op, const Json& args, const std::string&) -> Json {
        ops.push_back(op);
        if (op == "tabs.query")
            return fakeTabs;
        if (op == "tabs.get")
            return tab;
        if (op == "tabs.insertCSS" && args.at("details").isObject())
            lastInsertCss = args.at("details").getString("code");
        if (op == "tabs.create" || op == "windows.create") {
            Json copy = tab;
            copy["url"] = args.getString("url", "");
            return copy;
        }
        if (op == "windows.getAll") {
            Json list = Json::array();
            Json win = Json::object();
            win["id"] = 1;
            list.push(win);
            return list;
        }
        if (op == "windows.get" || op == "windows.update") {
            Json win = Json::object();
            win["id"] = 1;
            win["focused"] = true;
            return win;
        }
        return Json(nullptr);
    });
    auto callFor = [&](const std::string& extensionId, const std::string& ctx, const std::string& token, const std::string& method, const Json& params) {
        Json req = Json::object();
        req["id"] = 1;
        req["method"] = method;
        req["params"] = params;
        return Json::parse(runtime.handleRequestWithToken(extensionId, ctx, token, req.dump(-1), 1000));
    };
    runtime.registerContext(m.id, "bg", -1, "background", "safari-ext://" + m.id + "/background.html", "tok-ubo");
    runtime.takeOutbound();
    auto bgCall = [&](const std::string& method, const Json& params) { return callFor(m.id, "bg", "tok-ubo", method, params); };
    CHECK_EQ(runtime.contextToken(m.id, "bg"), std::string("tok-ubo"));
    Json r = callFor(m.id, "bg", "wrong-token", "runtime._hello", Json::object());
    CHECK(!r.getBool("ok"));
    CHECK(r.getString("error").find("token") != std::string::npos);
    r = callFor(m.id, "bg", "", "runtime._hello", Json::object());
    CHECK(!r.getBool("ok"));
    CHECK(bgCall("runtime._hello", Json::object()).getBool("ok"));

    // Storage: sync quotas, reserved keys, getBytesInUse, session area (not persisted).
    r = bgCall("storage.sync.set", Json::parse("{\"items\":{\"big\":\"" + std::string(9000, 'x') + "\"}}"));
    CHECK(!r.getBool("ok"));
    CHECK(r.getString("error").find("QUOTA_BYTES_PER_ITEM") != std::string::npos);
    CHECK(bgCall("storage.sync.set", Json::parse("{\"items\":{\"theme\":\"dark\"}}")).getBool("ok"));
    r = bgCall("storage.sync.getBytesInUse", Json::parse("{\"keys\":\"theme\"}"));
    CHECK(r.getBool("ok"));
    CHECK(r.at("result").asInt() > 0);
    r = bgCall("storage.local.set", Json::parse("{\"items\":{\"__proto__\":{\"polluted\":true}}}"));
    CHECK(!r.getBool("ok"));
    CHECK(r.getString("error").find("Invalid storage key") != std::string::npos);
    CHECK(bgCall("storage.session.set", Json::parse("{\"items\":{\"ephemeral\":42}}")).getBool("ok"));
    r = bgCall("storage.session.get", Json::parse("{\"keys\":\"ephemeral\"}"));
    CHECK(r.getBool("ok"));
    CHECK_EQ(r.at("result").getInt("ephemeral", 0), 42);
    r = bgCall("storage.local.set", Json::parse("{\"items\":{\"remembered\":\"yes\"}}"));
    CHECK(r.getBool("ok"));
    runtime.save();
    ExtensionRuntime reloaded(store, runtimePath);
    CHECK(!reloaded.getStorage(m.id, "session").contains("ephemeral"));
    CHECK_EQ(reloaded.getStorage(m.id, "local").getString("remembered"), std::string("yes"));

    // Declarative webRequest filters: broad filters are refused; specific, host-permitted ones work.
    r = bgCall("webRequest.addBlockingListener", Json::parse("{\"filter\":{\"urls\":[\"http://*/*\"]}}"));
    CHECK(!r.getBool("ok"));
    CHECK(r.getString("error").find("every URL") != std::string::npos);
    r = bgCall("webRequest.addBlockingListener", Json::parse("{\"filter\":{\"urls\":[\"<all_urls>\"]}}"));
    CHECK(!r.getBool("ok"));
    r = bgCall("webRequest.addBlockingListener", Json::parse("{\"filter\":{\"urls\":[\"https://ads.example/*\"],\"types\":[\"main_frame\"]}}"));
    CHECK(r.getBool("ok"));
    CHECK(runtime.shouldBlockUrl("https://ads.example/ad.js", "https://example.com/", "document"));
    CHECK(!runtime.shouldBlockUrl("https://good.example/", "https://example.com/", "document"));

    // Tab navigation schemes and API host checks.
    r = bgCall("tabs.create", Json::parse("{\"props\":{\"url\":\"javascript:alert(1)\"}}"));
    CHECK(!r.getBool("ok"));
    r = bgCall("tabs.create", Json::parse("{\"props\":{\"url\":\"data:text/html,<b>x</b>\"}}"));
    CHECK(!r.getBool("ok"));
    r = bgCall("tabs.create", Json::parse("{\"props\":{\"url\":\"file:///etc/passwd\"}}"));
    CHECK(!r.getBool("ok"));
    CHECK(bgCall("tabs.create", Json::parse("{\"props\":{\"url\":\"https://new.example/\"}}")).getBool("ok"));
    r = bgCall("tabs.update", Json::parse("{\"tabId\":1,\"props\":{\"url\":\"file:///tmp/x\"}}"));
    CHECK(!r.getBool("ok"));
    ops.clear();
    r = bgCall("tabs.executeScript", Json::parse("{\"tabId\":1,\"details\":{\"code\":\"1+1\"}}"));
    CHECK(r.getBool("ok"));
    CHECK(r.at("result").isArray());
    CHECK(bgCall("tabs.insertCSS", Json::parse("{\"tabId\":1,\"details\":{\"code\":\"body{color:red}\"}}")).getBool("ok"));
    CHECK(bgCall("tabs.removeCSS", Json::parse("{\"tabId\":1,\"details\":{\"code\":\"body{color:red}\"}}")).getBool("ok"));
    auto sawOp = [&](const std::string& name) { return std::find(ops.begin(), ops.end(), name) != ops.end(); };
    CHECK(sawOp("tabs.executeScript"));
    CHECK(sawOp("tabs.insertCSS"));
    CHECK(sawOp("tabs.removeCSS"));
    r = bgCall("tabs.insertCSS", Json::parse("{\"tabId\":1,\"details\":{\"file\":\"/style.css\"}}"));
    CHECK(r.getBool("ok"));
    CHECK(lastInsertCss.find("#ad") != std::string::npos);
    r = bgCall("tabs.insertCSS", Json::parse("{\"tabId\":1,\"details\":{\"file\":\"../manifest.json\"}}"));
    CHECK(!r.getBool("ok"));
    r = bgCall("windows.get", Json::parse("{\"windowId\":1}"));
    CHECK(r.getBool("ok"));
    CHECK_EQ(r.at("result").getInt("id", 0), 1);
    r = bgCall("windows.getAll", Json::object());
    CHECK(r.getBool("ok"));
    CHECK_EQ(r.at("result").size(), std::size_t(1));
    CHECK(bgCall("windows.update", Json::parse("{\"windowId\":1,\"props\":{\"focused\":true}}")).getBool("ok"));

    // Extension without permissions: no storage, no tabs URL/title, no script injection, no blocking.
    std::string src2 = tempPath("noperm-src");
    util::ensureDir(src2);
    util::writeFileAtomic(util::pathJoin(src2, "bg.js"), "self.noPerm = true;");
    util::writeFileAtomic(util::pathJoin(src2, "manifest.json"),
        "{\"manifest_version\":2,\"name\":\"No Perm\",\"version\":\"1.0\",\"background\":{\"scripts\":[\"bg.js\"]}}");
    ExtensionManifest noPerm = loadExtensionFromDirectory(src2, &error);
    CHECK(noPerm.valid);
    CHECK(store.installFromDirectory(src2, &error));
    runtime.registerContext(noPerm.id, "bg", -1, "background", "safari-ext://" + noPerm.id + "/_generated_background_page.html", "tok-np");
    runtime.takeOutbound();
    auto npCall = [&](const std::string& method, const Json& params) { return callFor(noPerm.id, "bg", "tok-np", method, params); };
    r = npCall("storage.local.get", Json::parse("{\"keys\":null}"));
    CHECK(!r.getBool("ok"));
    CHECK(r.getString("error").find("storage") != std::string::npos);
    r = npCall("tabs.query", Json::parse("{\"queryInfo\":{}}"));
    CHECK(r.getBool("ok"));
    CHECK_EQ(r.at("result").size(), std::size_t(1));
    if (r.at("result").isArray() && r.at("result").size() > 0) {
        const Json& visible = r.at("result").at(std::size_t(0));
        CHECK_EQ(visible.getInt("id", 0), 1);
        CHECK(!visible.contains("url"));
        CHECK(!visible.contains("title"));
    }
    r = npCall("tabs.executeScript", Json::parse("{\"tabId\":1,\"details\":{\"code\":\"1+1\"}}"));
    CHECK(!r.getBool("ok"));
    CHECK(r.getString("error").find("host permission") != std::string::npos);
    r = npCall("webRequest.addBlockingListener", Json::parse("{\"filter\":{\"urls\":[\"https://example.com/*\"]}}"));
    CHECK(!r.getBool("ok"));
    CHECK(r.getString("error").find("webRequestBlocking") != std::string::npos);

    // A wildcard host permission covers the bare domain and its subdomains, nothing else.
    std::string src3 = tempPath("wild-src");
    util::ensureDir(src3);
    util::writeFileAtomic(util::pathJoin(src3, "bg.js"), "self.wild = true;");
    util::writeFileAtomic(util::pathJoin(src3, "manifest.json"),
        "{\"manifest_version\":2,\"name\":\"Wild\",\"version\":\"1.0\",\"background\":{\"scripts\":[\"bg.js\"]},\"permissions\":[\"webRequest\",\"webRequestBlocking\",\"https://*.example.com/*\"]}");
    ExtensionManifest wild = loadExtensionFromDirectory(src3, &error);
    CHECK(wild.valid);
    CHECK(store.installFromDirectory(src3, &error));
    runtime.registerContext(wild.id, "bg", -1, "background", "safari-ext://" + wild.id + "/_generated_background_page.html", "tok-wild");
    runtime.takeOutbound();
    auto wildCall = [&](const std::string& method, const Json& params) { return callFor(wild.id, "bg", "tok-wild", method, params); };
    r = wildCall("webRequest.addBlockingListener", Json::parse("{\"filter\":{\"urls\":[\"https://example.com/*\"]}}"));
    CHECK(r.getBool("ok"));
    r = wildCall("webRequest.addBlockingListener", Json::parse("{\"filter\":{\"urls\":[\"https://other.example.org/*\"]}}"));
    CHECK(!r.getBool("ok"));
    CHECK(r.getString("error").find("host permission") != std::string::npos);

    // reset() drops live contexts and memory-only session storage but keeps persisted areas.
    runtime.reset();
    CHECK(!runtime.getStorage(shaped.id, "session").contains("ephemeral"));
    CHECK_EQ(runtime.getStorage(shaped.id, "local").getString("remembered"), std::string("yes"));
}

static void testStartPageAndScripts()
{
    page_scripts::StartPageData data;
    SiteScore site;
    site.url = "https://webkit.org/";
    site.title = "WebKit & <Friends>";
    data.topSites.push_back(site);
    Bookmark bm;
    bm.url = "https://example.com/a?b=1&c=2";
    bm.title = "Example \"quoted\"";
    data.bookmarksBar.push_back(bm);
    data.privateMode = true;
    data.shortcutDisplay["showHistory"] = "Ctrl+Y";
    std::string html = page_scripts::startPageHtml(data);
    CHECK(html.find("<!doctype html>") == 0);
    CHECK(html.find("WebKit &amp; &lt;Friends&gt;") != std::string::npos);
    CHECK(html.find("href=\"https://webkit.org/\"") != std::string::npos);
    CHECK(html.find("Example &quot;quoted&quot;") != std::string::npos);
    CHECK(html.find("safari-start://history") != std::string::npos);
    CHECK(html.find("Ctrl+Y") != std::string::npos);
    CHECK(html.find("Private Browsing") != std::string::npos);
    CHECK(html.find("prefers-color-scheme: dark") != std::string::npos);

    page_scripts::FindResult find = page_scripts::parseFindResult("\"{\\\"count\\\":3,\\\"index\\\":1}\"");
    CHECK(find.valid);
    CHECK_EQ(find.count, 3);
    CHECK_EQ(find.index, 1);
    CHECK(page_scripts::parseFindResult("{\"count\":0,\"index\":-1}").valid);
    CHECK(!page_scripts::parseReaderAvailable("\"{\\\"available\\\":true}\"") == false);

    std::string findJs = page_scripts::findSearchJs("a\"b</script>", true, false);
    CHECK(findJs.find("window.__safariFind(\"a\\\"b\\u003c/script\\u003e\"") != std::string::npos);
    CHECK(page_scripts::findInstallJs().find("__safariFind") != std::string::npos);
    CHECK(page_scripts::readerOpenJs("sepia", 120).find("window.__safariReader.open(\"sepia\",120)") != std::string::npos);

    AutofillProfile profile;
    profile.fullName = "Ada";
    profile.email = "ada@example.com";
    std::string fill = page_scripts::autofillFillJs(profile);
    CHECK(fill.find("__safariAutofill.fill") != std::string::npos);
    CHECK(fill.find("ada@example.com") != std::string::npos);
    CHECK(fill.find("\"id\"") == std::string::npos); // the profile id is not exposed to the page
    AutofillProfile captured = page_scripts::parseAutofillCapture("\"{\\\"fullName\\\":\\\"Ada\\\",\\\"email\\\":\\\"ada@example.com\\\"}\"");
    CHECK_EQ(captured.fullName, std::string("Ada"));
    CHECK_EQ(captured.email, std::string("ada@example.com"));
    std::vector<std::string> icons = page_scripts::parseFaviconCandidates("{\"icons\":[\"https://a.test/i.png\",\"\"]}");
    CHECK_EQ(icons.size(), std::size_t(1));
}

static void testHardwarePolicy()
{
    const unsigned long long gib = 1024ULL * 1024ULL * 1024ULL;
    // Tab unloading threshold: fewer than 2 CPU cores, or 4 GB of RAM or less.
    CHECK(util::tabUnloadLowHardware(1, 8 * gib));
    CHECK(util::tabUnloadLowHardware(2, 4 * gib));
    CHECK(util::tabUnloadLowHardware(4, 4 * gib));
    CHECK(util::tabUnloadLowHardware(8, 1 * gib));
    CHECK(!util::tabUnloadLowHardware(2, 8 * gib));
    CHECK(!util::tabUnloadLowHardware(4, 8 * gib));
    CHECK(!util::tabUnloadLowHardware(4, 16 * gib));
    CHECK(!util::tabUnloadLowHardware(4, 4 * gib + 1));
    CHECK(!util::tabUnloadLowHardware(0, 0)); // unknown hardware is not treated as low-end
    // hardwareInfo() is always safe to call and lowEndDevice() stays consistent with it.
    util::HardwareInfo info = util::hardwareInfo();
    const unsigned long long fourGiB = 4ULL * gib;
    bool expectedLowEnd = (info.memoryBytes > 0 && info.memoryBytes <= fourGiB) || (info.cpuCount > 0 && info.cpuCount <= 2);
    if (util::getEnv("GWB_LOW_END").empty()) {
        CHECK_EQ(util::lowEndDevice(), expectedLowEnd);
        CHECK_EQ(util::tabUnloadLowHardware(), util::tabUnloadLowHardware(info.cpuCount, info.memoryBytes));
    }
}

static bool validWebkitDomains(const Json& value, bool requireStar)
{
    if (!value.isArray() || value.size() == 0)
        return false;
    for (const auto& item : value.items()) {
        if (!item.isString())
            return false;
        std::string domain = item.asString();
        if (domain.empty() || domain.size() > 254)
            return false;
        if (requireStar) {
            if (domain[0] != '*')
                return false;
            domain.erase(0, 1);
        }
        if (domain.empty())
            return false;
        bool valid = true;
        for (char c : domain) {
            bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.';
            valid = valid && ok;
        }
        if (!valid)
            return false;
    }
    return true;
}

static void checkWebkitRules(const Json& rules, bool requireStarDomains)
{
    static const char* allowedActions[] = { "block", "ignore-previous-rules", "css-display-none" };
    static const char* allowedTypes[] = { "top-document", "child-document", "image", "style-sheet", "script", "font", "media",
        "svg-document", "raw", "popup", "fetch", "websocket", "ping", "other" };
    for (const auto& rule : rules.items()) {
        CHECK(rule.isObject());
        const Json& trigger = rule.at("trigger");
        const Json& action = rule.at("action");
        CHECK(trigger.isObject());
        CHECK(action.isObject());
        std::string urlFilter = trigger.getString("url-filter");
        CHECK(!urlFilter.empty());
        CHECK(urlFilter.size() <= 900);
        CHECK(urlFilter.find('|') == std::string::npos);
        CHECK(urlFilter.find("{{") == std::string::npos);
        bool asciiOnly = true;
        for (unsigned char c : urlFilter)
            asciiOnly = asciiOnly && c >= 0x20 && c <= 0x7e;
        CHECK(asciiOnly);
        static const char* conditionKeys[] = { "if-domain", "unless-domain", "if-top-url", "unless-top-url" };
        int conditionCount = 0;
        for (const char* key : conditionKeys)
            conditionCount += trigger.contains(key) ? 1 : 0;
        CHECK(conditionCount <= 1);
        if (trigger.contains("if-domain"))
            CHECK(validWebkitDomains(trigger.at("if-domain"), requireStarDomains));
        if (trigger.contains("unless-domain"))
            CHECK(validWebkitDomains(trigger.at("unless-domain"), requireStarDomains));
        static const char* topURLKeys[] = { "if-top-url", "unless-top-url" };
        for (const char* key : topURLKeys) {
            if (!trigger.contains(key))
                continue;
            const Json& regexes = trigger.at(key);
            CHECK(regexes.isArray() && regexes.size() > 0);
            for (const auto& item : regexes.items()) {
                CHECK(item.isString());
                std::string regex = item.asString();
                CHECK(!regex.empty() && regex.size() <= 4096);
                CHECK(regex.find('|') == std::string::npos);
                bool ascii = true;
                for (unsigned char c : regex)
                    ascii = ascii && c >= 0x20 && c <= 0x7e;
                CHECK(ascii);
            }
        }
        if (trigger.contains("resource-type")) {
            const Json& types = trigger.at("resource-type");
            CHECK(types.isArray() && types.size() > 0);
            for (const auto& item : types.items()) {
                bool known = false;
                for (const char* allowed : allowedTypes)
                    known = known || item.asString() == allowed;
                CHECK(known);
            }
        }
        if (trigger.contains("load-type")) {
            const Json& types = trigger.at("load-type");
            CHECK(types.isArray() && types.size() > 0);
            for (const auto& item : types.items())
                CHECK(item.asString() == "first-party" || item.asString() == "third-party");
        }
        std::string actionType = action.getString("type");
        bool knownAction = false;
        for (const char* allowed : allowedActions)
            knownAction = knownAction || actionType == allowed;
        CHECK(knownAction);
        if (actionType == "css-display-none") {
            std::string selector = action.getString("selector");
            CHECK(!selector.empty() && selector.size() <= 32768);
            CHECK(selector.find("{") == std::string::npos);
            CHECK(selector.find('}') == std::string::npos);
            CHECK(selector.find('\n') == std::string::npos);
        }
    }
}

static void testJscTuningEnv()
{
    static const char* const expected[][2] = {
        { "JSC_thresholdForJITAfterWarmUp", "250" },
        { "JSC_thresholdForJITSoon", "50" },
        { "JSC_thresholdForOptimizeAfterWarmUp", "500" },
        { "JSC_thresholdForOptimizeAfterLongWarmUp", "500" },
        { "JSC_thresholdForOptimizeSoon", "500" },
        { "JSC_thresholdForFTLOptimizeAfterWarmUp", "32000" },
        { "JSC_thresholdForFTLOptimizeSoon", "500" },
        { "JSC_thresholdForBBQOptimizeAfterWarmUp", "50" },
        { "JSC_thresholdForBBQOptimizeSoon", "25" },
        { "JSC_thresholdForOMGOptimizeAfterWarmUp", "12500" },
        { "JSC_thresholdForOMGOptimizeSoon", "125" },
    };
    const std::size_t expectedCount = sizeof(expected) / sizeof(expected[0]);
    std::vector<util::EnvSetting> settings = util::jscTuningEnv();
    CHECK_EQ(settings.size(), expectedCount);
    for (std::size_t i = 0; i < settings.size() && i < expectedCount; ++i) {
        CHECK_EQ(settings[i].name, std::string(expected[i][0]));
        CHECK_EQ(settings[i].value, std::string(expected[i][1]));
    }
#if !defined(_WIN32)
    std::vector<std::string> saved;
    for (const auto& setting : settings)
        saved.push_back(util::getEnv(setting.name));
    // An existing user value is kept; an unset variable is filled in.
    ::setenv("JSC_thresholdForJITAfterWarmUp", "500", 1);
    ::unsetenv("JSC_thresholdForOptimizeAfterWarmUp");
    util::applyJscTuningEnv();
    CHECK_EQ(util::getEnv("JSC_thresholdForJITAfterWarmUp"), std::string("500"));
    CHECK_EQ(util::getEnv("JSC_thresholdForOptimizeAfterWarmUp"), std::string("500"));
    // A second call has nothing left to set.
    CHECK_EQ(util::applyJscTuningEnv(), std::size_t(0));
    for (std::size_t i = 0; i < settings.size(); ++i) {
        if (saved[i].empty())
            ::unsetenv(settings[i].name.c_str());
        else
            ::setenv(settings[i].name.c_str(), saved[i].c_str(), 1);
    }
#endif
}

static void testAdblock()
{
    AdblockCompiler compiler;
    compiler.addFilterList(
        "[Adblock Plus 2.0]\n"
        "! comment\n"
        "||ads.example.com^$third-party,script\n"
        "||tracker.test^$xmlhttprequest,domain=news.test|~ok.news.test\n"
        "@@||ads.example.com/allowed.js$script\n"
        "example.com##.ad-banner\n"
        "~quiet.example.com##.promo, .sponsored\n"
        "##+js(set-constant, foo, true)\n"
        "example.com#@#.ad-banner\n"
        "example.com#?#div:has-text(Ad)\n"
        "/regex-[0-9]+/\n"
        "||cdn.test^$redirect=noopjs\n"
        "||pop.test^$popup\n"
        "||Multi.Example.COM^$domain=News.Example.com\n"
        "||wild.test/ads/*^$image\n"
        "###\n"
        "# hosts style comment\n"
        "\n");
    AdblockStats stats;
    std::string json = compiler.compileToJson(&stats);
    std::string error;
    Json parsed = Json::parse(json, &error);
    CHECK(error.empty());
    CHECK(parsed.isArray());
    CHECK_EQ(stats.lists, std::size_t(1));
    CHECK_EQ(parsed.size(), stats.totalRules());
    CHECK_EQ(stats.networkRules, std::size_t(5));
    CHECK_EQ(stats.exceptionRules, std::size_t(2));
    CHECK_EQ(stats.cosmeticRules, std::size_t(1));
    CHECK_EQ(stats.extendedCssRules, std::size_t(1));
    CHECK_EQ(stats.proceduralRules, std::size_t(1));
    CHECK_EQ(stats.cosmeticExceptionRules, std::size_t(1));
    CHECK_EQ(stats.scriptletRules, std::size_t(0)); // generic scriptlet filter is ignored
    CHECK_EQ(stats.extendedNetworkRules, std::size_t(2)); // regex line and $redirect=
    CHECK(stats.skipped >= 2);
    checkWebkitRules(parsed, true);

    bool sawScriptBlock = false;
    bool sawCancel = false;
    bool sawDomainBlock = false;
    bool sawWildcardImage = false;
    bool sawAllow = false;
    bool sawCosmeticUnless = false;
    bool sawPopupBlock = false;
    bool sawXhrBlock = false;
    for (const auto& rule : parsed.items()) {
        const Json& trigger = rule.at("trigger");
        const Json& action = rule.at("action");
        std::string type = action.getString("type");
        std::string urlFilter = trigger.getString("url-filter");
        if (type == "block" && urlFilter == "^[a-z][a-z0-9+.-]*://([^/]*\\.)?ads\\.example\\.com[^a-zA-Z0-9_.%-]") {
            sawScriptBlock = true;
            CHECK(trigger.contains("resource-type"));
            CHECK_EQ(trigger.at("resource-type").at(std::size_t(0)).asString(), std::string("script"));
            CHECK_EQ(trigger.at("load-type").at(std::size_t(0)).asString(), std::string("third-party"));
        }
        if (type == "ignore-previous-rules" && urlFilter.find("allowed\\.js") != std::string::npos)
            sawAllow = true;
        if (type == "ignore-previous-rules" && trigger.contains("if-domain") && trigger.at("if-domain").at(std::size_t(0)).asString() == "*ok.news.test")
            sawCancel = true;
        if (type == "block" && trigger.contains("if-domain")) {
            const std::string& domain = trigger.at("if-domain").at(std::size_t(0)).asString().empty() ? std::string() : trigger.at("if-domain").at(std::size_t(0)).asString();
            if (domain == "*news.example.com") {
                sawDomainBlock = true;
                CHECK_EQ(trigger.at("if-domain").size(), std::size_t(1));
            }
        }
        if (type == "block" && trigger.contains("resource-type") && trigger.at("resource-type").at(std::size_t(0)).asString() == "image" && urlFilter.find("wild\\.test") != std::string::npos)
            sawWildcardImage = true;
        if (type == "block" && trigger.contains("resource-type") && trigger.at("resource-type").at(std::size_t(0)).asString() == "popup"
            && urlFilter.find("pop\\.test") != std::string::npos)
            sawPopupBlock = true;
        if (type == "block" && trigger.contains("resource-type") && trigger.at("resource-type").at(std::size_t(0)).asString() == "fetch"
            && urlFilter.find("tracker\\.test") != std::string::npos)
            sawXhrBlock = true;
        if (type == "css-display-none") {
            std::string selector = action.getString("selector");
            CHECK(selector != ".ad-banner"); // conflicted by a cosmetic exception: handled by the extended engine
            if (selector == ".promo, .sponsored") {
                sawCosmeticUnless = true;
                CHECK(trigger.contains("unless-domain"));
                CHECK_EQ(trigger.at("unless-domain").at(std::size_t(0)).asString(), std::string("*quiet.example.com"));
            }
        }
    }
    CHECK(sawScriptBlock);
    CHECK(sawAllow);
    CHECK(sawCancel);
    CHECK(sawDomainBlock);
    CHECK(sawWildcardImage);
    CHECK(sawCosmeticUnless);
    CHECK(sawPopupBlock);
    CHECK(sawXhrBlock);

    // Extended rules JSON and per-host filtering.
    AdblockCompileResult full;
    compiler.compile(full);
    CHECK(full.ok);
    CHECK_EQ(full.rulesJson, json);
    Json extendedJson = Json::parse(full.extendedJson, &error);
    CHECK(error.empty());
    CHECK(extendedJson.isObject());
    CHECK_EQ(extendedJson.getInt("version"), 1);
    ExtendedBlocker blocker;
    CHECK(blocker.loadJson(full.extendedJson));
    CHECK_EQ(blocker.ruleCount(), std::size_t(3));
    // Cosmetic exceptions and hide controls are resolved before the page script is built:
    // the excepted selector is not sent to the page, and no exception array is needed.
    std::string exampleRules = blocker.rulesJsonForHost("example.com");
    CHECK(exampleRules.find(".ad-banner") == std::string::npos);
    CHECK(exampleRules.find("cosmeticException") == std::string::npos);
    CHECK(exampleRules.find("\"lite\":1") == std::string::npos);
    CHECK(exampleRules.find("procedural") != std::string::npos);
    CHECK(exampleRules.find("div:has-text(Ad)") != std::string::npos);
    CHECK(page_scripts::blockerStartJs(exampleRules).find("json-prune") != std::string::npos);
    CHECK(blocker.rulesJsonForHost("other.test") == "{}");
    CHECK_EQ(ExtendedBlocker::canonicalScriptlet("nostif"), std::string("prevent-setTimeout"));
    CHECK_EQ(ExtendedBlocker::canonicalScriptlet("ubo-set.js"), std::string("set-constant"));
    CHECK_EQ(ExtendedBlocker::canonicalScriptlet("acs"), std::string("abort-current-script"));
    CHECK_EQ(ExtendedBlocker::canonicalScriptlet("trusted-set"), std::string());
    CHECK(ExtendedBlocker::domainMatches("www.example.com", "example.com"));
    CHECK(ExtendedBlocker::domainMatches("example.com", "example.com"));
    CHECK(!ExtendedBlocker::domainMatches("badexample.com", "example.com"));
    CHECK(ExtendedBlocker::domainMatches("a.b.example.co.uk", "example.*"));

    // Advanced uBO syntax: badfilter, hosts lines, scriptlets, exceptions, style, HTML, :style().
    AdblockCompiler advanced;
    advanced.addFilterList(
        "||ads.test^\n"
        "||remove.test^\n"
        "||remove.test^$badfilter\n"
        "0.0.0.0 hostsads.test\n"
        "@@||allow.test^$document\n"
        "@@||clean.test^$elemhide\n"
        "site.test##.ad\n"
        "site.test#@#.ad\n"
        "site.test##+js(nostif, /ads/, 101-250)\n"
        "site.test##+js(nowoif, /pop/)\n"
        "site.test#?#div:has-text(Ad)\n"
        "site.test#$#.x { display:none }\n"
        "site.test##.y:style(display:none)\n"
        "site.test##^script:has-text(ad)\n"
        "~quiet.test##.promo\n"
        "||a.test^$domain=x.test|~y.test\n");
    AdblockCompileResult adv;
    advanced.compile(adv);
    CHECK(adv.ok);
    checkWebkitRules(Json::parse(adv.rulesJson, &error), true);
    CHECK(error.empty());
    CHECK_EQ(adv.stats.badfilterRules, std::size_t(1));
    CHECK_EQ(adv.stats.hostsRules, std::size_t(1));
    CHECK_EQ(adv.stats.networkRules, std::size_t(3)); // ads.test, hostsads.test, a.test
    CHECK_EQ(adv.rulesJson.find("remove") == std::string::npos, true);
    CHECK_EQ(adv.rulesJson.find("hostsads") != std::string::npos, true);
    CHECK_EQ(adv.stats.cosmeticExceptionRules, std::size_t(3)); // elemhide + .ad exception + document disabled
    CHECK_EQ(adv.stats.proceduralRules, std::size_t(1));
    CHECK_EQ(adv.stats.styleRules, std::size_t(2));
    CHECK_EQ(adv.stats.htmlRules, std::size_t(1));
    CHECK_EQ(adv.stats.scriptletRules, std::size_t(2));
    ExtendedBlocker advBlocker;
    CHECK(advBlocker.loadJson(adv.extendedJson));
    std::string siteRules = advBlocker.rulesJsonForHost("www.site.test");
    CHECK(siteRules.find("prevent-setTimeout") != std::string::npos);
    CHECK(siteRules.find("101-250") != std::string::npos);
    CHECK(siteRules.find("prevent-window-open") != std::string::npos);
    CHECK(siteRules.find("div:has-text(Ad)") != std::string::npos);
    CHECK(siteRules.find("script:has-text(ad)") != std::string::npos);
    CHECK(siteRules.find("display:none") != std::string::npos);
    // $elemhide removes all cosmetic rules for the host, so no script is needed there.
    CHECK_EQ(advBlocker.rulesJsonForHost("clean.test"), std::string("{}"));
    CHECK(advBlocker.rulesJsonForHost("allow.test").find("\"disabled\":true") != std::string::npos);
    CHECK(advBlocker.rulesJsonForHost("quiet.test").find(".promo") == std::string::npos);
    CHECK(advBlocker.rulesJsonForHost("site.test").find(".promo") == std::string::npos);
    CHECK(siteRules.find("\"s\":\".ad\"") == std::string::npos); // excepted #@#.ad is dropped
    CHECK(siteRules.find("cosmeticException") == std::string::npos);
    CHECK(siteRules.find("\"lite\":1") == std::string::npos); // scriptlets/style/procedural keep the full engine

    // Generic CSS is native: plain selectors with the same condition become one batched rule
    // (wildcard excludes use unless-top-url), non-plain selectors stay separate, and a hard
    // cosmetic exception keeps the selector out of the native blocker. $generichide/$elemhide
    // become ordered ignore-previous-rules actions. Only leftover CSS needs the lite page
    // bootstrap, and hosts with only native CSS need no document-start script at all.
    AdblockCompiler liteCompiler;
    liteCompiler.addFilterList(
        "~quiet.*##.promo-banner\n"
        "~quiet.*##.sponsor-box\n"
        "~quiet.*##.ad:not(.allowed)\n"
        "~quiet.*##.gone\n"
        "~quiet.*#@#.gone\n"
        "@@||hidden.test^$generichide\n"
        "@@||hidden2.test^$elemhide\n"
        "example.test,~sub.example.test##.specific:not(.ok)\n");
    AdblockCompileResult liteResult;
    liteCompiler.compile(liteResult);
    CHECK(liteResult.ok);
    checkWebkitRules(Json::parse(liteResult.rulesJson, &error), true);
    CHECK(error.empty());
    CHECK_EQ(liteResult.stats.cosmeticRules, std::size_t(2)); // batched generic + non-plain .ad:not
    CHECK_EQ(liteResult.stats.extendedCssRules, std::size_t(2)); // .gone (hard exception) + .specific:not
    Json liteNative = Json::parse(liteResult.rulesJson, &error);
    CHECK(error.empty());
    bool sawLiteBatch = false;
    bool sawLiteNonPlain = false;
    bool sawLiteGenCancel = false;
    bool sawLiteElemCancel = false;
    bool sawLiteGoneNative = false;
    for (const auto& rule : liteNative.items()) {
        const Json& trigger = rule.at("trigger");
        const Json& action = rule.at("action");
        std::string type = action.getString("type");
        if (type == "css-display-none") {
            std::string sel = action.getString("selector");
            if (sel == ".promo-banner,.sponsor-box") {
                sawLiteBatch = true;
                CHECK(trigger.contains("unless-top-url"));
                CHECK(trigger.at("unless-top-url").at(std::size_t(0)).asString().find("quiet") != std::string::npos);
            }
            if (sel == ".ad:not(.allowed)")
                sawLiteNonPlain = true;
            if (sel == ".gone")
                sawLiteGoneNative = true;
        } else if (type == "ignore-previous-rules" && trigger.contains("if-domain")) {
            std::string first = trigger.at("if-domain").at(std::size_t(0)).asString();
            if (first == "*hidden.test")
                sawLiteGenCancel = true;
            if (first == "*hidden2.test")
                sawLiteElemCancel = true;
        }
    }
    CHECK(sawLiteBatch);
    CHECK(sawLiteNonPlain);
    CHECK(sawLiteGenCancel);
    CHECK(sawLiteElemCancel);
    CHECK(!sawLiteGoneNative);
    ExtendedBlocker liteBlocker;
    CHECK(liteBlocker.loadJson(liteResult.extendedJson));
    std::string liteJson = liteBlocker.rulesJsonForHost("example.test");
    CHECK(liteJson.rfind("{\"lite\":1,", 0) == 0);
    CHECK(liteJson.find(".specific:not(.ok){display:none!important}") != std::string::npos);
    CHECK(liteJson.find(".gone") == std::string::npos);
    CHECK(liteJson.find(".promo-banner") == std::string::npos); // native generic CSS is not repeated in the script
    CHECK(liteJson.find("cosmeticException") == std::string::npos);
    std::string liteScript = page_scripts::blockerStartJs(liteJson);
    CHECK(liteScript.find("var __gwbRules=") == 0);
    CHECK(liteScript.find("data-gwb-blocker") != std::string::npos);
    CHECK(liteScript.find("prevent-setTimeout") == std::string::npos); // full blocker engine not loaded
    CHECK(liteScript.find("json-prune") == std::string::npos);
    CHECK_EQ(liteBlocker.rulesJsonForHost("hidden.test"), std::string("{}")); // $generichide removes all generic CSS
    CHECK_EQ(liteBlocker.rulesJsonForHost("hidden2.test"), std::string("{}")); // $elemhide removes all cosmetic CSS
    CHECK_EQ(liteBlocker.rulesJsonForHost("quiet.test"), std::string("{}"));
    CHECK_EQ(liteBlocker.rulesJsonForHost("sub.example.test"), std::string("{}"));
    CHECK_EQ(liteBlocker.rulesJsonForHost("other.test"), std::string("{}")); // native-only hosts need no script

    // Native CSS condition/order pass: wildcard domains become top-URL regexes, a cosmetic
    // exception with include+exclude becomes an unless-domain approximation (under-hides on
    // the excluded subdomain), a global exception drops the selector, wildcard hide-control
    // domains from the filter pattern are parsed, and hide-control cancels sit between generic
    // CSS, specific CSS and network rules.
    AdblockCompiler nativeCompiler;
    nativeCompiler.addFilterList(
        "##.gen-ads\n"
        "site.test##.site-ads\n"
        "##.both\n"
        "site.test,~sub.site.test#@#.both\n"
        "##.glob\n"
        "#@#.glob\n"
        "~quiet.*##.quiet-ok\n"
        "foo.*##.entity-ads\n"
        "@@||hidden.test^$generichide\n"
        "@@||hidden2.test^$elemhide\n"
        "@@||userupload.*^$ghide\n"
        "||ads.test^\n");
    AdblockCompileResult nativeResult;
    nativeCompiler.compile(nativeResult);
    CHECK(nativeResult.ok);
    checkWebkitRules(Json::parse(nativeResult.rulesJson, &error), true);
    CHECK(error.empty());
    CHECK_EQ(nativeResult.stats.cosmeticRules, std::size_t(5));
    CHECK_EQ(nativeResult.stats.exceptionRules, std::size_t(3)); // generichide plain + wildcard, elemhide
    CHECK_EQ(nativeResult.stats.extendedCssRules, std::size_t(0));
    const std::string quietRegex = "^[a-z][a-z+.-]*:\\/\\/([^/]*\\.)*quiet\\.[^/]+[:/]";
    std::string fooRegex = quietRegex;
    fooRegex.replace(fooRegex.find("quiet"), 5, "foo");
    std::string useruploadRegex = quietRegex;
    useruploadRegex.replace(useruploadRegex.find("quiet"), 5, "userupload");
    Json nativeJson = Json::parse(nativeResult.rulesJson, &error);
    CHECK(error.empty());
    std::size_t genAdsPos = std::string::npos;
    std::size_t specificPos = std::string::npos;
    std::size_t genericHidePos = std::string::npos;
    std::size_t genericHideWildPos = std::string::npos;
    std::size_t elemHidePos = std::string::npos;
    std::size_t blockPos = std::string::npos;
    bool sawBothUnless = false;
    bool sawQuietUnlessTop = false;
    bool sawEntityIfTop = false;
    bool sawGlob = false;
    std::size_t ruleIndex = 0;
    for (const auto& rule : nativeJson.items()) {
        const Json& trigger = rule.at("trigger");
        const Json& action = rule.at("action");
        std::string type = action.getString("type");
        if (type == "css-display-none") {
            std::string sel = action.getString("selector");
            if (sel == ".gen-ads")
                genAdsPos = ruleIndex;
            if (sel == ".site-ads") {
                if (specificPos == std::string::npos)
                    specificPos = ruleIndex;
                CHECK(trigger.contains("if-domain"));
                CHECK_EQ(trigger.at("if-domain").at(std::size_t(0)).asString(), std::string("*site.test"));
            }
            if (sel == ".entity-ads") {
                if (specificPos == std::string::npos)
                    specificPos = ruleIndex;
                sawEntityIfTop = trigger.contains("if-top-url")
                    && trigger.at("if-top-url").at(std::size_t(0)).asString() == fooRegex;
            }
            if (sel == ".both") {
                CHECK(trigger.contains("unless-domain"));
                CHECK_EQ(trigger.at("unless-domain").at(std::size_t(0)).asString(), std::string("*site.test"));
                sawBothUnless = true;
            }
            if (sel == ".quiet-ok") {
                CHECK(trigger.contains("unless-top-url"));
                sawQuietUnlessTop = trigger.at("unless-top-url").at(std::size_t(0)).asString() == quietRegex;
            }
            if (sel == ".glob")
                sawGlob = true;
        } else if (type == "ignore-previous-rules") {
            if (trigger.contains("if-domain")) {
                std::string d = trigger.at("if-domain").at(std::size_t(0)).asString();
                if (d == "*hidden.test")
                    genericHidePos = ruleIndex;
                if (d == "*hidden2.test")
                    elemHidePos = ruleIndex;
            }
            if (trigger.contains("if-top-url") && trigger.at("if-top-url").size() == 1
                && trigger.at("if-top-url").at(std::size_t(0)).asString() == useruploadRegex) {
                genericHideWildPos = ruleIndex;
            }
        } else if (type == "block" && trigger.getString("url-filter").find("ads\\.test") != std::string::npos) {
            blockPos = ruleIndex;
        }
        ++ruleIndex;
    }
    CHECK(genAdsPos != std::string::npos);
    CHECK(specificPos != std::string::npos);
    CHECK(genericHidePos != std::string::npos);
    CHECK(genericHideWildPos != std::string::npos);
    CHECK(elemHidePos != std::string::npos);
    CHECK(blockPos != std::string::npos);
    CHECK(genAdsPos < genericHidePos);
    CHECK(genAdsPos < genericHideWildPos);
    CHECK(genericHidePos < specificPos);
    CHECK(genericHideWildPos < specificPos);
    CHECK(specificPos < elemHidePos);
    CHECK(elemHidePos < blockPos);
    CHECK(sawBothUnless);
    CHECK(sawQuietUnlessTop);
    CHECK(sawEntityIfTop);
    CHECK(!sawGlob);
    ExtendedBlocker nativeBlocker;
    CHECK(nativeBlocker.loadJson(nativeResult.extendedJson));
    CHECK_EQ(nativeBlocker.rulesJsonForHost("plain.test"), std::string("{}"));
    CHECK_EQ(nativeBlocker.rulesJsonForHost("site.test"), std::string("{}"));

    // Native selector batching groups only plain attribute/class/id/tag selectors. Malformed or
    // escaped selectors stay on their own rule so they cannot invalidate neighbors.
    AdblockCompiler batchCompiler;
    batchCompiler.addFilterList(
        "~quiet.*##[href^=\"https://ex.com/\"]\n"
        "~quiet.*##.ok5\n"
        "~quiet.*##.ok1\n"
        "~quiet.*##>div\n"
        "~quiet.*##a[title=\"a\\\"]\n"
        "~quiet.*##.ok2\n"
        "~quiet.*##[]\n"
        "~quiet.*##.ok3:not(.allowed)\n"
        "~quiet.*##.ok4\n");
    AdblockCompileResult batchResult;
    batchCompiler.compile(batchResult);
    CHECK(batchResult.ok);
    checkWebkitRules(Json::parse(batchResult.rulesJson, &error), true);
    CHECK(error.empty());
    CHECK_EQ(batchResult.stats.cosmeticRules, std::size_t(7));
    CHECK_EQ(batchResult.stats.extendedCssRules, std::size_t(0));
    Json batchNative = Json::parse(batchResult.rulesJson, &error);
    CHECK(error.empty());
    std::vector<std::string> batchSelectors;
    for (const auto& rule : batchNative.items()) {
        if (rule.at("action").getString("type") == "css-display-none")
            batchSelectors.push_back(rule.at("action").getString("selector"));
    }
    auto hasBatchSelector = [&batchSelectors](const std::string& selector) {
        return std::find(batchSelectors.begin(), batchSelectors.end(), selector) != batchSelectors.end();
    };
    CHECK(hasBatchSelector("[href^=\"https://ex.com/\"],.ok5,.ok1"));
    CHECK(hasBatchSelector(">div"));
    CHECK(hasBatchSelector("a[title=\"a\\\"]"));
    CHECK(hasBatchSelector(".ok2"));
    CHECK(hasBatchSelector("[]"));
    CHECK(hasBatchSelector(".ok3:not(.allowed)"));
    CHECK(hasBatchSelector(".ok4"));

    // $specifichide drops specific CSS but keeps generic CSS; cosmetic exceptions apply to
    // procedural rules; scriptlet exceptions and duplicate scriptlets are resolved in C++.
    AdblockCompiler hostCompiler;
    hostCompiler.addFilterList(
        "~quiet.*##.generic-box\n"
        "spec.example,~sub.spec.example##.specific-box\n"
        "spec2.example,~sub.spec2.example##.specific-only\n"
        "@@||spec.example^$specifichide\n"
        "proc.example#?#div:has-text(Ad)\n"
        "proc.example#@#div:has-text(Ad)\n"
        "proc.example#?#span:has-text(Ad)\n"
        "js.example##+js(set-constant, a, true)\n"
        "js.example##+js(set-constant, a, true)\n"
        "js.example##+js(set-constant, b, true)\n"
        "js.example#@#+js(set-constant, b, true)\n");
    AdblockCompileResult hostResult;
    hostCompiler.compile(hostResult);
    CHECK(hostResult.ok);
    checkWebkitRules(Json::parse(hostResult.rulesJson, &error), true);
    CHECK(error.empty());
    // Generic CSS is native; specific include+exclude rules stay in the page engine, which
    // resolves $specifichide per host.
    Json hostNative = Json::parse(hostResult.rulesJson, &error);
    CHECK(error.empty());
    bool sawGenericBoxNative = false;
    bool sawSpecificNative = false;
    for (const auto& rule : hostNative.items()) {
        if (rule.at("action").getString("type") != "css-display-none")
            continue;
        std::string sel = rule.at("action").getString("selector");
        if (sel == ".generic-box")
            sawGenericBoxNative = true;
        if (sel == ".specific-box" || sel == ".specific-only")
            sawSpecificNative = true;
    }
    CHECK(sawGenericBoxNative);
    CHECK(!sawSpecificNative);
    ExtendedBlocker hostBlocker;
    CHECK(hostBlocker.loadJson(hostResult.extendedJson));
    std::string specRules = hostBlocker.rulesJsonForHost("spec.example");
    CHECK(specRules.find(".specific-box") == std::string::npos);
    CHECK_EQ(specRules, std::string("{}")); // $specifichide drops the in-page specifics; generic CSS is native
    std::string spec2Rules = hostBlocker.rulesJsonForHost("spec2.example");
    CHECK(spec2Rules.rfind("{\"lite\":1,", 0) == 0);
    CHECK(spec2Rules.find(".specific-only") != std::string::npos);
    CHECK(spec2Rules.find(".generic-box") == std::string::npos); // native generic CSS is not sent to the page
    std::string procRules = hostBlocker.rulesJsonForHost("proc.example");
    CHECK(procRules.find("div:has-text(Ad)") == std::string::npos);
    CHECK(procRules.find("span:has-text(Ad)") != std::string::npos);
    CHECK(procRules.find("\"lite\":1") == std::string::npos);
    std::string jsRules = hostBlocker.rulesJsonForHost("js.example");
    CHECK(jsRules.find("\"lite\":1") == std::string::npos);
    CHECK_EQ(jsRules.find("\"n\":\"set-constant\""), jsRules.rfind("\"n\":\"set-constant\""));
    CHECK(jsRules.find("\"a\":[\"a\",\"true\"]") != std::string::npos);
    CHECK(jsRules.find("\"a\":[\"b\",\"true\"]") == std::string::npos);

    // $important blocks are placed after exceptions so WebKit lets them win; tabs separate hosts fields.
    AdblockCompiler importantCompiler;
    importantCompiler.addFilterList(
        "||importantad.test^$important\n"
        "@@||importantad.test^\n"
        "0.0.0.0\ttabsads.test\n");
    AdblockCompileResult importantResult;
    importantCompiler.compile(importantResult);
    CHECK(importantResult.ok);
    checkWebkitRules(Json::parse(importantResult.rulesJson, &error), true);
    CHECK(error.empty());
    std::size_t ignorePos = importantResult.rulesJson.find("ignore-previous-rules");
    std::size_t importantPos = importantResult.rulesJson.rfind("importantad"); // the $important block itself
    CHECK(ignorePos != std::string::npos);
    CHECK(importantPos != std::string::npos);
    CHECK(ignorePos < importantPos);
    CHECK(importantResult.rulesJson.find("tabsads") != std::string::npos);
    CHECK_EQ(importantResult.stats.hostsRules, std::size_t(1));

    CHECK_EQ(mergeContentBlockerJson("[]", "[]"), std::string("[]"));
    CHECK_EQ(mergeContentBlockerJson("", ""), std::string("[]"));
    CHECK_EQ(mergeContentBlockerJson("[{\"a\":1}]", ""), std::string("[{\"a\":1}]"));
    CHECK_EQ(mergeContentBlockerJson("[{\"a\":1}]", "[{\"b\":2}]"), std::string("[{\"a\":1},{\"b\":2}]"));

    // Composition keeps base network rules after hide-control cancels and places base specific
    // CSS between $generichide and $elemhide cancels; compiler section markers are stripped.
    {
    const std::string baseRules =
        "["
        "{\"trigger\":{\"url-filter\":\".*\",\"if-domain\":[\"*baseads.test\"]},\"action\":{\"type\":\"block\"}},"
        "{\"trigger\":{\"url-filter\":\".*\",\"if-domain\":[\"*base-site.test\"]},\"action\":{\"type\":\"css-display-none\",\"selector\":\".base-ad\"}},"
        "{\"trigger\":{\"url-filter\":\".*\"},\"action\":{\"type\":\"css-display-none\",\"selector\":\".base-generic\"}}"
        "]";
    AdblockCompiler composeCompiler;
    composeCompiler.addFilterList(
        "##.generic-a\n"
        "##.generic-b\n"
        "site.test##.specific-a\n"
        "@@||hidden.test^$generichide\n"
        "@@||hidden2.test^$elemhide\n"
        "||compiledads.test^\n"
        "@@||allowed-test.test^\n");
    AdblockCompileResult composeResult;
    composeCompiler.compile(composeResult);
    CHECK(composeResult.ok);
    std::string allowlistJson = buildAllowlistExceptionsJson({ "trusted.test" });
    std::string composed = composeContentBlockerJson(baseRules, composeResult.rulesJson, allowlistJson);
    CHECK(composed.find("gwb-section") == std::string::npos);
    Json composedJson = Json::parse(composed, &error);
    CHECK(error.empty());
    checkWebkitRules(composedJson, true);
    std::size_t baseGenericPos = std::string::npos;
    std::size_t baseSpecificPos = std::string::npos;
    std::size_t baseNetworkPos = std::string::npos;
    std::size_t genericPos = std::string::npos;
    std::size_t specificPos = std::string::npos;
    std::size_t genCancelPos = std::string::npos;
    std::size_t elemCancelPos = std::string::npos;
    std::size_t compiledBlockPos = std::string::npos;
    std::size_t compiledExceptionPos = std::string::npos;
    std::size_t allowlistPos = std::string::npos;
    std::size_t composedIndex = 0;
    for (const auto& rule : composedJson.items()) {
        const Json& trigger = rule.at("trigger");
        const Json& action = rule.at("action");
        std::string type = action.getString("type");
        std::string selector = action.getString("selector");
        std::string domain = trigger.contains("if-domain") ? trigger.at("if-domain").at(std::size_t(0)).asString() : std::string();
        std::string urlFilter = trigger.getString("url-filter");
        if (selector == ".base-generic")
            baseGenericPos = composedIndex;
        if (selector == ".base-ad")
            baseSpecificPos = composedIndex;
        if (selector == ".generic-a,.generic-b")
            genericPos = composedIndex;
        if (selector == ".specific-a")
            specificPos = composedIndex;
        if (type == "block" && domain == "*baseads.test")
            baseNetworkPos = composedIndex;
        if (type == "block" && urlFilter.find("compiledads\\.test") != std::string::npos)
            compiledBlockPos = composedIndex;
        if (type == "ignore-previous-rules" && domain == "*hidden.test")
            genCancelPos = composedIndex;
        if (type == "ignore-previous-rules" && domain == "*hidden2.test")
            elemCancelPos = composedIndex;
        if (type == "ignore-previous-rules" && urlFilter.find("allowed-test\\.test") != std::string::npos)
            compiledExceptionPos = composedIndex;
        if (type == "ignore-previous-rules" && domain == "*trusted.test")
            allowlistPos = composedIndex;
        ++composedIndex;
    }
    CHECK(baseGenericPos != std::string::npos);
    CHECK(baseSpecificPos != std::string::npos);
    CHECK(baseNetworkPos != std::string::npos);
    CHECK(genericPos != std::string::npos);
    CHECK(specificPos != std::string::npos);
    CHECK(genCancelPos != std::string::npos);
    CHECK(elemCancelPos != std::string::npos);
    CHECK(compiledBlockPos != std::string::npos);
    CHECK(compiledExceptionPos != std::string::npos);
    CHECK(allowlistPos != std::string::npos);
    CHECK(baseGenericPos < genericPos);
    CHECK(genericPos < genCancelPos);
    CHECK(genCancelPos < baseSpecificPos);
    CHECK(baseSpecificPos < specificPos);
    CHECK(specificPos < elemCancelPos);
    CHECK(elemCancelPos < baseNetworkPos);
    CHECK(baseNetworkPos < compiledBlockPos);
    CHECK(compiledBlockPos < compiledExceptionPos);
    CHECK(compiledExceptionPos < allowlistPos);

    // A compiled $elemhide-only list still cancels base CSS and leaves base network rules after
    // the cancellation action.
    AdblockCompiler elemOnlyCompiler;
    elemOnlyCompiler.addFilterList("@@||news.example.com^$elemhide\n");
    AdblockCompileResult elemOnlyResult;
    elemOnlyCompiler.compile(elemOnlyResult);
    std::string elemComposed = composeContentBlockerJson(baseRules, elemOnlyResult.rulesJson, "");
    CHECK(elemComposed.find("gwb-section") == std::string::npos);
    Json elemComposedJson = Json::parse(elemComposed, &error);
    CHECK(error.empty());
    std::size_t baseAdPos = std::string::npos;
    std::size_t elemOnlyCancelPos = std::string::npos;
    std::size_t baseAdsBlockPos = std::string::npos;
    composedIndex = 0;
    for (const auto& rule : elemComposedJson.items()) {
        const Json& trigger = rule.at("trigger");
        const Json& action = rule.at("action");
        std::string type = action.getString("type");
        std::string selector = action.getString("selector");
        std::string domain = trigger.contains("if-domain") ? trigger.at("if-domain").at(std::size_t(0)).asString() : std::string();
        if (selector == ".base-ad")
            baseAdPos = composedIndex;
        if (type == "ignore-previous-rules" && domain == "*news.example.com")
            elemOnlyCancelPos = composedIndex;
        if (type == "block" && domain == "*baseads.test")
            baseAdsBlockPos = composedIndex;
        ++composedIndex;
    }
    CHECK(baseAdPos != std::string::npos);
    CHECK(elemOnlyCancelPos != std::string::npos);
    CHECK(baseAdsBlockPos != std::string::npos);
    CHECK(baseAdPos < elemOnlyCancelPos);
    CHECK(elemOnlyCancelPos < baseAdsBlockPos);
    }

    CHECK(discoverFilterLists("", {}).empty());
    CHECK_EQ(filterListsSignature({}).size(), std::size_t(16)); // versioned digest
    CHECK(filterListsSignature({}) != util::fnv1aHex(""));

    // Built-in allowlist exceptions are ignore-previous-rules with if-domain entries.
    Json allow = Json::parse(buildAllowlistExceptionsJson({ "example.com", "Bad Domain", "ads.test" }), &error);
    CHECK(error.empty());
    CHECK(allow.isArray());
    CHECK_EQ(allow.size(), std::size_t(2));
    if (allow.size() == 2) {
        CHECK_EQ(allow.at(std::size_t(0)).at("action").getString("type"), std::string("ignore-previous-rules"));
        CHECK_EQ(allow.at(std::size_t(0)).at("trigger").getString("url-filter"), std::string(".*"));
        CHECK_EQ(allow.at(std::size_t(0)).at("trigger").at("if-domain").at(std::size_t(0)).asString(), std::string("*example.com"));
        CHECK_EQ(allow.at(std::size_t(1)).at("trigger").at("if-domain").at(std::size_t(0)).asString(), std::string("*ads.test"));
    }
    CHECK_EQ(buildAllowlistExceptionsJson({}), std::string("[]"));

    // Bundled lists are discovered after the user's data-dir filters.
    std::string filtersRoot = tempPath("filters-discovery");
    util::ensureDir(util::pathJoin(filtersRoot, "data/filters"));
    util::ensureDir(util::pathJoin(filtersRoot, "bundled"));
    util::writeFileAtomic(util::pathJoin(filtersRoot, "data/filters/mine.txt"), "||mine.test^\n");
    util::writeFileAtomic(util::pathJoin(filtersRoot, "data/filters/ublock-filters.txt"), "||ubo.test^\n");
    util::writeFileAtomic(util::pathJoin(filtersRoot, "data/filters/easylist.txt"), "||easy.test^\n");
    util::writeFileAtomic(util::pathJoin(filtersRoot, "data/filters/my-filters.txt"), "||custom.test^\n");
    util::writeFileAtomic(util::pathJoin(filtersRoot, "bundled/gwb-default.txt"), "||builtin.test^\n");
    std::vector<std::string> discovered = discoverFilterLists(util::pathJoin(filtersRoot, "data"), {}, util::pathJoin(filtersRoot, "bundled"));
    CHECK_EQ(discovered.size(), std::size_t(5));
    if (discovered.size() == 5) {
        CHECK_EQ(util::baseName(discovered[0]), std::string("ublock-filters.txt"));
        CHECK_EQ(util::baseName(discovered[1]), std::string("my-filters.txt"));
        CHECK_EQ(util::baseName(discovered[2]), std::string("easylist.txt"));
        CHECK_EQ(util::baseName(discovered[3]), std::string("mine.txt"));
        CHECK_EQ(util::baseName(discovered[4]), std::string("gwb-default.txt"));
    }
    AdblockCompileResult builtin = compileAdblockFilterFiles({ "resources/filters/gwb-default.txt" });
    CHECK(builtin.ok);
    CHECK(builtin.stats.networkRules > 200);
    CHECK(builtin.stats.cosmeticRules > 0);
    CHECK(builtin.rulesJson.find("css-display-none") != std::string::npos);
    CHECK(builtin.stats.totalRules() <= 149500);
    Json builtinParsed = Json::parse(builtin.rulesJson, &error);
    CHECK(error.empty());
    checkWebkitRules(builtinParsed, true);

    // A host with only cosmetic exceptions and hide controls has no in-page work: "{}"
    // means the frontend injects no document-start blocker script for it.
    AdblockCompiler quietCompiler;
    quietCompiler.addFilterList(
        "example.org#@#.hidden-by-exception\n"
        "@@||example.org^$generichide\n");
    AdblockCompileResult quietResult;
    quietCompiler.compile(quietResult);
    CHECK(quietResult.ok);
    CHECK(quietResult.extendedJson.find("generichide") != std::string::npos);
    ExtendedBlocker quietBlocker;
    CHECK(quietBlocker.loadJson(quietResult.extendedJson));
    CHECK_EQ(quietBlocker.rulesJsonForHost("example.org"), std::string("{}"));
    CHECK_EQ(quietBlocker.rulesJsonForHost("plain.test"), std::string("{}"));

    // Real uBlock Origin package (gitignored build helper, present in the development workspace).
    const std::string uboDir = "build/ubo-release/ext/uBlock0.chromium";
    if (util::fileExists(util::pathJoin(uboDir, "manifest.json"))) {
        std::vector<std::string> files = discoverFilterLists("", { uboDir });
        CHECK(files.size() >= 6);
        AdblockCompileResult result = compileAdblockFilterFiles(files);
        CHECK(result.ok);
        CHECK(result.stats.lists >= 6);
        CHECK(result.stats.networkRules >= 50000);
        CHECK(result.stats.cosmeticRules >= 5000);
        CHECK(result.stats.exceptionRules >= 1000);
        CHECK(result.stats.scriptletRules >= 5000);
        CHECK(result.stats.proceduralRules >= 100);
        CHECK(result.stats.extendedTotalRules() >= 10000);
        CHECK(result.stats.extendedCssRules <= 5000); // most CSS is native now
        CHECK(result.stats.totalRules() <= 149500);
        ExtendedBlocker realBlocker;
        CHECK(realBlocker.loadJson(result.extendedJson));
        std::string youtubeRules = realBlocker.rulesJsonForHost("www.youtube.com");
        CHECK(youtubeRules.find("scriptlets") != std::string::npos);
        CHECK(youtubeRules.find("\"lite\":1") == std::string::npos);
        CHECK(youtubeRules.find("procedural") != std::string::npos);
        CHECK(youtubeRules.find("cosmeticExceptions") == std::string::npos);
        std::string redditRules = realBlocker.rulesJsonForHost("www.reddit.com");
        CHECK(redditRules.find("procedural") != std::string::npos);
        CHECK(redditRules.find("\"lite\":1") == std::string::npos);
        // Generic CSS is native, so an ordinary host has no in-page work and gets no script.
        std::string plainRules = realBlocker.rulesJsonForHost("example.invalid");
        CHECK_EQ(plainRules, std::string("{}"));
        CHECK_EQ(realBlocker.rulesJsonForHost("example.com"), std::string("{}"));
        CHECK_EQ(realBlocker.rulesJsonForHost("news.ycombinator.com"), std::string("{}"));
        CHECK(plainRules.size() < youtubeRules.size());
        CHECK_EQ(files[0].find("/assets/ublock/") != std::string::npos, true);
        Json real = Json::parse(result.rulesJson, &error);
        CHECK(error.empty());
        CHECK(real.isArray());
        if (real.isArray()) {
            CHECK_EQ(real.size(), result.stats.totalRules());
            CHECK(real.size() <= 149500);
            checkWebkitRules(real, true);
            bool sawYoutubeAds = false;
            bool sawDoubleclick = false;
            bool sawTaboola = false;
            bool sawGoogleSyndication = false;
            bool sawNativeCss = false;
            bool sawUnlessTopURL = false;
            bool sawIfTopURLCancel = false;
            std::size_t nativeCssCount = 0;
            for (const auto& rule : real.items()) {
                const Json& trigger = rule.at("trigger");
                const std::string& urlFilter = trigger.getString("url-filter");
                sawYoutubeAds = sawYoutubeAds || urlFilter.find("youtube\\.com/api/stats/ads") != std::string::npos;
                sawDoubleclick = sawDoubleclick || urlFilter.find("doubleclick\\.net") != std::string::npos;
                sawTaboola = sawTaboola || urlFilter.find("taboola\\.com") != std::string::npos;
                sawGoogleSyndication = sawGoogleSyndication || urlFilter.find("googlesyndication\\.com") != std::string::npos;
                std::string type = rule.at("action").getString("type");
                if (type == "css-display-none") {
                    sawNativeCss = true;
                    ++nativeCssCount;
                }
                if (trigger.contains("unless-top-url"))
                    sawUnlessTopURL = true;
                if (type == "ignore-previous-rules" && trigger.contains("if-top-url"))
                    sawIfTopURLCancel = true;
            }
            CHECK(sawYoutubeAds);
            CHECK(sawDoubleclick);
            CHECK(sawTaboola);
            CHECK(sawGoogleSyndication);
            CHECK(sawNativeCss);
            CHECK(nativeCssCount >= 5000);
            CHECK(sawUnlessTopURL);
            CHECK(sawIfTopURLCancel);
        }
        std::string signatureA = filterListsSignature(files);
        CHECK_EQ(signatureA.size(), std::size_t(16));
        std::string signatureB = filterListsSignature(files);
        CHECK_EQ(signatureA, signatureB);
    }
}

static void testFirefoxCookies()
{
    FirefoxCookieImportResult main = readFirefoxCookiesFile("core/tests/fixtures/firefox-cookies.sqlite");
    CHECK(main.ok);
    if (!main.ok)
        std::fprintf(stderr, "cookie fixture error: %s\n", main.error.c_str());
    CHECK_EQ(main.cookies.size(), std::size_t(255));
    auto findCookie = [](const std::vector<ImportedCookie>& list, const std::string& name) -> const ImportedCookie* {
        for (const auto& cookie : list) {
            if (cookie.name == name)
                return &cookie;
        }
        return nullptr;
    };
    const ImportedCookie* sid = findCookie(main.cookies, "sid");
    CHECK(sid != nullptr);
    if (sid) {
        CHECK_EQ(sid->value, std::string("abc123"));
        CHECK_EQ(sid->domain, std::string("example.com"));
        CHECK_EQ(sid->path, std::string("/"));
        CHECK(sid->secure);
        CHECK(sid->httpOnly);
        CHECK_EQ(sid->sameSite, 1);
        CHECK_EQ(sid->expiry, 4102444800LL);
    }
    const ImportedCookie* pref = findCookie(main.cookies, "pref");
    CHECK(pref != nullptr);
    if (pref) {
        CHECK_EQ(pref->domain, std::string(".example.com"));
        CHECK(!pref->secure);
        CHECK(!pref->httpOnly);
        CHECK_EQ(pref->sameSite, 2);
    }
    const ImportedCookie* session = findCookie(main.cookies, "session");
    CHECK(session != nullptr);
    if (session) {
        CHECK_EQ(session->expiry, 0LL);
        CHECK_EQ(session->path, std::string("/app"));
        CHECK_EQ(session->domain, std::string(".session.test"));
        CHECK_EQ(session->sameSite, 0);
    }
    const ImportedCookie* utf8 = findCookie(main.cookies, "utf8");
    CHECK(utf8 != nullptr);
    if (utf8)
        CHECK_EQ(utf8->value, std::string("caf\xc3\xa9-\xe2\x98\x83"));
    const ImportedCookie* big = findCookie(main.cookies, "big");
    CHECK(big != nullptr);
    if (big) {
        CHECK_EQ(big->value.size(), std::size_t(5000));
        CHECK_EQ(big->path, std::string("/deep"));
    }
    const ImportedCookie* bulk249 = findCookie(main.cookies, "bulk249");
    CHECK(bulk249 != nullptr);
    if (bulk249)
        CHECK_EQ(bulk249->value, std::string("v249"));

    FirefoxCookieImportResult missing = readFirefoxCookiesFile("core/tests/fixtures/no-such-cookies.sqlite");
    CHECK(!missing.ok);
    CHECK(!missing.error.empty());
    std::string notDb = tempPath("not-a-db.sqlite");
    util::writeFileAtomic(notDb, "this is not a sqlite database");
    FirefoxCookieImportResult bad = readFirefoxCookiesFile(notDb);
    CHECK(!bad.ok);
    CHECK(!bad.error.empty());

    // WAL: the committed frames hold the update and the extra row.
    FirefoxCookieImportResult wal = readFirefoxCookiesFile("core/tests/fixtures/firefox-cookies-wal.sqlite");
    CHECK(wal.ok);
    CHECK_EQ(wal.cookies.size(), std::size_t(2));
    const ImportedCookie* base = findCookie(wal.cookies, "base");
    CHECK(base != nullptr);
    if (base)
        CHECK_EQ(base->value, std::string("updated"));
    const ImportedCookie* walOnly = findCookie(wal.cookies, "walonly");
    CHECK(walOnly != nullptr);
    if (walOnly) {
        CHECK_EQ(walOnly->value, std::string("fromwal"));
        CHECK_EQ(walOnly->domain, std::string(".wal.test"));
        CHECK(walOnly->secure);
        CHECK(walOnly->httpOnly);
        CHECK_EQ(walOnly->sameSite, 1);
    }

    // The same database without its -wal file only contains the checkpointed row.
    std::string walBytes;
    CHECK(util::readFile("core/tests/fixtures/firefox-cookies-wal.sqlite", walBytes));
    std::string plainPath = tempPath("cookies.sqlite");
    util::writeFileAtomic(plainPath, walBytes);
    FirefoxCookieImportResult plain = readFirefoxCookiesFile(plainPath);
    CHECK(plain.ok);
    CHECK_EQ(plain.cookies.size(), std::size_t(1));
    CHECK(findCookie(plain.cookies, "walonly") == nullptr);
}

int main()
{
    gTempRoot = (std::filesystem::temp_directory_path() / "wb-core-tests").generic_string();
    std::error_code ec;
    std::filesystem::remove_all(gTempRoot, ec);
    util::ensureDir(gTempRoot);

    testJson();
    testUrl();
    testShortcuts();
    testHistory();
    testBookmarks();
    testDownloadsAndSession();
    testSettingsAndAutofill();
    testContentBlocker();
    testExtensions();
    testExtensionRuntime();
    testExtensionSecurity();
    testStartPageAndScripts();
    testHardwarePolicy();
    testJscTuningEnv();
    testAdblock();
    testFirefoxCookies();

    std::filesystem::remove_all(gTempRoot, ec);
    if (gFailures == 0) {
        std::printf("core_tests: all %d checks passed\n", gChecks);
        return 0;
    }
    std::fprintf(stderr, "core_tests: %d of %d checks FAILED\n", gFailures, gChecks);
    return 1;
}
