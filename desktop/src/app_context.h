// Shared application state for the desktop browser (Linux, Windows, macOS).
#pragma once

#include "browser/adblock.hpp"
#include "browser/autofill.hpp"
#include "browser/bookmarks.hpp"
#include "browser/content_blocker.hpp"
#include "browser/downloads.hpp"
#include "browser/extension_runtime.hpp"
#include "browser/extensions.hpp"
#include "browser/history.hpp"
#include "browser/session.hpp"
#include "browser/settings.hpp"

#include <memory>
#include <string>

struct AppPaths {
    std::string dataDir;           // settings, history, bookmarks, ...
    std::string profileDir;        // persistent WebKit profile (cookies, cache)
    std::string privateProfileDir; // scratch directory for private browsing
    std::string downloadsDirDefault;
    std::string extensionsDir;
    std::string resourcesDir;      // bundled resources (sample extensions, content-blocker.json)
    std::string faviconCacheDir;
};

class AppContext {
public:
    explicit AppContext(const std::string& dataDirOverride = std::string());

    // "linux", "macos" or "windows"
    static std::string platformName();

    AppPaths paths;

    browser::Settings settings;
    browser::HistoryStore history;
    browser::HistoryStore privateHistory;
    browser::BookmarkStore bookmarks;
    browser::DownloadStore downloads;
    browser::SessionStore session;
    browser::AutofillStore autofill;
    browser::ContentBlocker blocker;
    bool contentBlockerLoaded = false;
    // Native filter-list rules compiled from the built-in lists, downloaded/extension lists and
    // <dataDir>/filters/*.txt, cached in <dataDir>/adblock-cache.json.
    std::vector<std::string> adblockLists;
    std::string adblockRulesJson = "[]";
    std::string adblockSignature;
    browser::AdblockStats adblockStats;
    bool adblockCached = false;
    std::unique_ptr<browser::ExtensionStore> extensions;
    std::unique_ptr<browser::ExtensionRuntime> extensionRuntime;

    browser::HistoryStore& historyFor(bool privateMode) { return privateMode ? privateHistory : history; }
    std::string downloadDirectory() const;
    std::string uniqueDownloadPath(const std::string& filename) const;
    void saveAll();
    // Recreates the extension runtime (persisted storage survives), rescans installed extensions
    // and refreshes the native ad-blocking filter lists.
    void reloadExtensions();
    // Recomputes the filter list signature; loads the cached rules or compiles the lists.
    // With force=true the cache is ignored and the lists are compiled again.
    void refreshAdblock(bool force = false);
    // User content-blocker rules, compiled filter lists and per-site allowlist exceptions
    // ("" when the content blocker is off).
    std::string combinedContentBlockerJson() const;
    // Applies the "clear when quitting" privacy option. Call after all engines are destroyed.
    void applyClearOnExit();

private:
    mutable std::string combinedBlockerCache_;
    mutable std::string combinedBlockerCacheKey_;
};
