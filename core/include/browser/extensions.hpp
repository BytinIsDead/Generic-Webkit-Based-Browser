// Manifest V2 extension model: manifest parser, match patterns and the extension store.
// Apple platforms use WKWebExtension instead (see engine/apple); this code powers the
// Manifest V2 runtime used on Linux, Windows and Android.
#pragma once

#include "browser/json.hpp"

#include <map>
#include <string>
#include <vector>

namespace browser {

struct ContentScript {
    std::vector<std::string> matches;
    std::vector<std::string> excludeMatches;
    std::vector<std::string> js;
    std::vector<std::string> css;
    std::string runAt = "document_idle"; // document_start | document_end | document_idle
    bool allFrames = false;
    bool matchAboutBlank = false;
};

struct ExtensionManifest {
    bool valid = false;
    std::string error;
    std::string id;
    std::string directory;
    int manifestVersion = 0;
    std::string name;
    std::string version;
    std::string description;
    std::string defaultLocale;
    std::string defaultTitle;
    std::string popup;
    std::string optionsPage;
    std::map<std::string, std::string> icons; // size ("16", "48", "128") -> relative path
    std::vector<std::string> permissions;
    std::vector<std::string> optionalPermissions;
    std::vector<std::string> hostPermissions;
    std::vector<std::string> webAccessibleResources; // normalized extension-relative globs
    std::string contentSecurityPolicy;                // manifest content_security_policy (MV2 string)
    std::string incognito;
    std::vector<std::string> backgroundScripts;
    std::string backgroundPage;
    std::vector<ContentScript> contentScripts;
    Json raw;      // manifest.json
    Json messages; // merged _locales messages

    bool hasPermission(const std::string& permission) const;
    // True when the extension was granted a host permission pattern (MV2 "permissions" /
    // host_permissions) that matches the URL.
    bool hasHostPermission(const std::string& url) const;
    // True when the extension exposes the path to web pages through web_accessible_resources.
    bool isWebAccessibleResource(const std::string& path) const;
    bool hasBackground() const { return !backgroundPage.empty() || !backgroundScripts.empty(); }
    // Best icon path ("48" preferred), or "" when none is declared.
    std::string iconPath() const;
    // Relative path safe to resolve inside the extension directory ("" when invalid).
    static std::string safeRelativePath(const std::string& path);
};

struct ExtensionRecord {
    ExtensionManifest manifest;
    bool enabled = true;
    long long installedAt = 0;
};

// Chrome-compatible match patterns: "<all_urls>", "*://*.example.com/*", "https://example.com/path*".
bool isValidMatchPattern(const std::string& pattern);
bool matchPattern(const std::string& pattern, const std::string& url);
bool matchesAnyPattern(const std::vector<std::string>& patterns, const std::string& url);
bool excludedByPatterns(const std::vector<std::string>& patterns, const std::string& url);

std::string extensionIdForDirectory(const std::string& directory);
ExtensionManifest parseExtensionManifest(const std::string& manifestText, const std::string& directory, const std::string& id, std::string* error = nullptr);
ExtensionManifest loadExtensionFromDirectory(const std::string& directory, std::string* error = nullptr);

class ExtensionStore {
public:
    ExtensionStore(std::string extensionsDir, std::string stateFile = std::string());

    void loadAll();
    std::vector<const ExtensionRecord*> list() const;
    const ExtensionRecord* find(const std::string& id) const;
    const ExtensionManifest* enabledManifest(const std::string& id) const;
    bool setEnabled(const std::string& id, bool enabled);
    bool isEnabled(const std::string& id) const;
    // Copies an unpacked extension directory into the extensions directory and enables it.
    bool installFromDirectory(const std::string& sourceDirectory, std::string* error = nullptr, bool enable = true);
    bool uninstall(const std::string& id);
    std::string directoryFor(const std::string& id) const;
    std::string extensionsDir() const { return extensionsDir_; }
    std::size_t enabledCount() const;

private:
    void saveState() const;

    std::string extensionsDir_;
    std::string stateFile_;
    std::vector<ExtensionRecord> records_;
};

} // namespace browser
