#include "app_context.h"

#include "browser/url.hpp"
#include "browser/util.hpp"

#include <climits>
#include <cstdlib>
#include <filesystem>
#include <mach-o/dyld.h>
#include <unistd.h>

using namespace browser;

namespace {

std::string findResourcesDir()
{
    std::string env = util::getEnv("WEBKIT_BROWSER_RESOURCES");
    if (!env.empty() && util::fileExists(util::pathJoin(env, "content-blocker.json")))
        return env;

    std::vector<std::string> candidates;
    char exePath[PATH_MAX];
    uint32_t size = sizeof(exePath);
    if (_NSGetExecutablePath(exePath, &size) == 0) {
        char resolved[PATH_MAX];
        std::string base = realpath(exePath, resolved) ? resolved : exePath;
        std::string dir = util::dirName(base);
        candidates.push_back(util::pathJoin(dir, "resources"));
        candidates.push_back(util::pathJoin(dir, "../Resources/resources"));
        candidates.push_back(util::pathJoin(dir, "../resources"));
        candidates.push_back(util::pathJoin(dir, "../share/webkit-browser/resources"));
    }
    candidates.push_back(util::pathJoin(std::string(WB_RESOURCES_DIR), ""));
    candidates.push_back("resources");
    for (const std::string& candidate : candidates) {
        if (util::fileExists(util::pathJoin(candidate, "content-blocker.json")))
            return candidate;
    }
    return candidates.empty() ? std::string("resources") : candidates.front();
}

std::string homeDirectory()
{
    std::string home = util::getEnv("HOME");
    if (home.empty())
        home = "/tmp";
    return home;
}

AppPaths resolvePaths(const std::string& overrideDir)
{
    AppPaths paths;
    if (!overrideDir.empty())
        paths.dataDir = overrideDir;
    else if (!util::getEnv("WEBKIT_BROWSER_DATA_DIR").empty())
        paths.dataDir = util::getEnv("WEBKIT_BROWSER_DATA_DIR");
    else
        paths.dataDir = util::pathJoin(homeDirectory(), "Library/Application Support/GWB");
    paths.profileDir = util::pathJoin(paths.dataDir, "profile");
    std::string temp = util::getEnv("TMPDIR");
    if (temp.empty())
        temp = "/tmp";
    paths.privateProfileDir = util::pathJoin(temp, "webkit-browser-private-" + std::to_string(util::nowMillis()));
    paths.extensionsDir = util::pathJoin(paths.dataDir, "extensions");
    // WKWebViewEngine stores favicons under <options.dataDirectory>/favicon-cache; the AppKit
    // frontend passes the data directory so the native WKWebExtension loader finds extensions.
    paths.faviconCacheDir = util::pathJoin(paths.dataDir, "favicon-cache");
    paths.resourcesDir = findResourcesDir();
    paths.downloadsDirDefault = util::pathJoin(homeDirectory(), "Downloads");
    util::ensureDir(paths.dataDir);
    util::ensureDir(paths.profileDir);
    util::ensureDir(paths.extensionsDir);
    util::ensureDir(paths.faviconCacheDir);
    util::ensureDir(paths.downloadsDirDefault);
    return paths;
}

} // namespace

AppContext::AppContext(const std::string& dataDirOverride)
    : paths(resolvePaths(dataDirOverride))
    , history(util::pathJoin(paths.dataDir, "history.json"))
    , privateHistory(std::string(), true)
    , bookmarks(util::pathJoin(paths.dataDir, "bookmarks.json"))
    , downloads(util::pathJoin(paths.dataDir, "downloads.json"))
    , session(util::pathJoin(paths.dataDir, "session.json"))
    , autofill(util::pathJoin(paths.dataDir, "autofill.json"))
    , extensions(std::make_unique<ExtensionStore>(paths.extensionsDir, util::pathJoin(paths.dataDir, "extensions-state.json")))
{
    settings.load(util::pathJoin(paths.dataDir, "settings.json"));
    history.load();
    bookmarks.load();
    downloads.load();
    session.load();
    autofill.load();

    // Downloads that were still running when the browser last exited can never finish.
    std::vector<std::string> stale;
    for (const auto& item : downloads.items()) {
        if (item.isActive())
            stale.push_back(item.id);
    }
    for (const auto& id : stale)
        downloads.finish(id, false, "Interrupted");
    if (!stale.empty())
        downloads.save();

    // Content blocker rules: user file in the data directory first, bundled sample otherwise.
    std::string userRules = util::pathJoin(paths.dataDir, "content-blocker.json");
    std::string rulesPath = util::fileExists(userRules) ? userRules : util::pathJoin(paths.resourcesDir, "content-blocker.json");
    if (util::fileExists(rulesPath))
        contentBlockerLoaded = blocker.loadFromFile(rulesPath);

    extensions->loadAll();
    reloadExtensions();
}

std::string AppContext::platformName()
{
    return "macos";
}

std::string AppContext::downloadDirectory() const
{
    std::string dir = settings.downloadDirectory.empty() ? paths.downloadsDirDefault : settings.downloadDirectory;
    util::ensureDir(dir);
    return dir;
}

std::string AppContext::uniqueDownloadPath(const std::string& filename) const
{
    std::string dir = downloadDirectory();
    std::string safe = util::sanitizeFilename(filename.empty() ? "download" : filename);
    if (safe.empty())
        safe = "download";
    std::string candidate = util::pathJoin(dir, safe);
    if (!util::fileExists(candidate))
        return candidate;
    std::string stem = safe;
    std::string ext;
    std::size_t dot = safe.find_last_of('.');
    if (dot != std::string::npos && dot > 0) {
        stem = safe.substr(0, dot);
        ext = safe.substr(dot);
    }
    for (int i = 1; i < 10000; ++i) {
        candidate = util::pathJoin(dir, stem + " (" + std::to_string(i) + ")" + ext);
        if (!util::fileExists(candidate))
            return candidate;
    }
    return util::pathJoin(dir, std::to_string(util::nowMillis()) + "-" + safe);
}

void AppContext::saveAll()
{
    settings.save(util::pathJoin(paths.dataDir, "settings.json"));
    history.save();
    bookmarks.save();
    downloads.save();
    autofill.save();
    if (extensionRuntime)
        extensionRuntime->save();
}

void AppContext::reloadExtensions()
{
    extensions->loadAll();
    extensionRuntime = std::make_unique<ExtensionRuntime>(*extensions, util::pathJoin(paths.dataDir, "extension-state.json"));
    refreshAdblock();
}

void AppContext::refreshAdblock(bool force)
{
    std::vector<std::string> dirs;
    if (extensions) {
        for (const ExtensionRecord* record : extensions->list()) {
            if (record && record->enabled && !record->manifest.directory.empty())
                dirs.push_back(record->manifest.directory);
        }
    }
    const std::string bundledDir = util::pathJoin(paths.resourcesDir, "filters");
    std::vector<std::string> files = discoverFilterLists(paths.dataDir, dirs, bundledDir);
    std::string signature = filterListsSignature(files);
    adblockLists = files;
    if (!force && signature == adblockSignature && !adblockRulesJson.empty())
        return;

    const std::string cachePath = util::pathJoin(paths.dataDir, "adblock-cache.json");
    const std::string sigPath = util::pathJoin(paths.dataDir, "adblock-cache.sig");
    const std::string statsPath = util::pathJoin(paths.dataDir, "adblock-cache.stats");
    std::string cachedSig;
    std::string cachedJson;
    if (!force && util::readFile(sigPath, cachedSig) && util::trim(cachedSig) == signature
        && util::readFile(cachePath, cachedJson) && cachedJson.size() > 1) {
        adblockRulesJson = cachedJson;
        adblockStats = AdblockStats();
        adblockStats.lists = files.size();
        std::string statsJson;
        if (util::readFile(statsPath, statsJson)) {
            std::string parseError;
            Json stats = Json::parse(statsJson, &parseError);
            if (parseError.empty() && stats.isObject()) {
                adblockStats.lines = static_cast<std::size_t>(stats.getInt("lines", 0));
                adblockStats.networkRules = static_cast<std::size_t>(stats.getInt("networkRules", 0));
                adblockStats.exceptionRules = static_cast<std::size_t>(stats.getInt("exceptionRules", 0));
                adblockStats.cosmeticRules = static_cast<std::size_t>(stats.getInt("cosmeticRules", 0));
                adblockStats.skipped = static_cast<std::size_t>(stats.getInt("skipped", 0));
                adblockStats.truncated = static_cast<std::size_t>(stats.getInt("truncated", 0));
            }
        }
        if (adblockStats.totalRules() == 0) {
            auto countOf = [&cachedJson](const std::string& needle) {
                std::size_t count = 0;
                for (std::size_t pos = cachedJson.find(needle); pos != std::string::npos; pos = cachedJson.find(needle, pos + needle.size()))
                    ++count;
                return count;
            };
            adblockStats.networkRules = countOf("\"type\":\"block\"");
            adblockStats.exceptionRules = countOf("\"type\":\"ignore-previous-rules\"");
            adblockStats.cosmeticRules = countOf("\"type\":\"css-display-none\"");
        }
        adblockSignature = signature;
        adblockCached = true;
        combinedBlockerCacheKey_.clear();
        return;
    }

    AdblockCompileResult result = compileAdblockFilterFiles(files);
    adblockStats = result.stats;
    adblockStats.lists = files.size();
    adblockRulesJson = result.rulesJson.empty() ? std::string("[]") : result.rulesJson;
    adblockSignature = signature;
    adblockCached = false;
    combinedBlockerCacheKey_.clear();
    if (!files.empty()) {
        util::writeFileAtomic(cachePath, adblockRulesJson);
        util::writeFileAtomic(sigPath, signature);
        Json stats = Json::object();
        stats["lists"] = static_cast<long long>(adblockStats.lists);
        stats["lines"] = static_cast<long long>(adblockStats.lines);
        stats["networkRules"] = static_cast<long long>(adblockStats.networkRules);
        stats["exceptionRules"] = static_cast<long long>(adblockStats.exceptionRules);
        stats["cosmeticRules"] = static_cast<long long>(adblockStats.cosmeticRules);
        stats["skipped"] = static_cast<long long>(adblockStats.skipped);
        stats["truncated"] = static_cast<long long>(adblockStats.truncated);
        util::writeFileAtomic(statsPath, stats.dump(-1));
    }
}

std::string AppContext::combinedContentBlockerJson() const
{
    if (!settings.enableContentBlocker)
        return std::string();
    std::string key = adblockSignature;
    key += "|";
    key += std::to_string(blocker.ruleCount());
    for (const auto& domain : settings.blockerAllowlist) {
        key += "|";
        key += domain;
    }
    if (!combinedBlockerCache_.empty() && key == combinedBlockerCacheKey_)
        return combinedBlockerCache_;

    std::string combined = blocker.rulesJson();
    if (!adblockRulesJson.empty() && adblockRulesJson != "[]")
        combined = mergeContentBlockerJson(combined, adblockRulesJson);
    if (!settings.blockerAllowlist.empty()) {
        std::string allowlist = buildAllowlistExceptionsJson(settings.blockerAllowlist);
        if (allowlist != "[]")
            combined = mergeContentBlockerJson(combined, allowlist);
    }
    combinedBlockerCacheKey_ = key;
    combinedBlockerCache_ = combined;
    return combined;
}

void AppContext::applyClearOnExit()
{
    if (!settings.clearOnExit)
        return;
    history.clear();
    privateHistory.clear();
    session.clear();
    std::error_code ec;
    std::filesystem::remove_all(util::pathJoin(paths.profileDir, "webkit-data"), ec);
    std::filesystem::remove_all(paths.faviconCacheDir, ec);
    util::ensureDir(paths.faviconCacheDir);
    downloads.clearFinished();
}
