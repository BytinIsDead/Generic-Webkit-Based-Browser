// Shared application state for the desktop browser (Linux, Windows, macOS).
#pragma once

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
    std::unique_ptr<browser::ExtensionStore> extensions;
    std::unique_ptr<browser::ExtensionRuntime> extensionRuntime;

    browser::HistoryStore& historyFor(bool privateMode) { return privateMode ? privateHistory : history; }
    std::string downloadDirectory() const;
    std::string uniqueDownloadPath(const std::string& filename) const;
    void saveAll();
    // Recreates the extension runtime (persisted storage survives) and rescans installed extensions.
    void reloadExtensions();
    // Applies the "clear when quitting" privacy option. Call after all engines are destroyed.
    void applyClearOnExit();
};
