#include "shield.h"

#include "browser/json.hpp"
#include "browser/url.hpp"
#include "browser/util.hpp"

#include <libsoup/soup.h>

#include <cstdio>
#include <map>
#include <memory>

namespace gwb {

using namespace browser;

namespace {

struct ListSource {
    const char* fileName;
    const char* url;
    const char* label;
};

const ListSource kListSources[] = {
    { "ublock-filters.txt", "https://ublockorigin.github.io/uAssets/filters/filters.min.txt", "uBlock Origin filters" },
    { "ublock-quick-fixes.txt", "https://ublockorigin.github.io/uAssets/filters/quick-fixes.min.txt", "uBlock Origin quick fixes" },
    { "ublock-unbreak.txt", "https://ublockorigin.github.io/uAssets/filters/unbreak.min.txt", "uBlock Origin unbreak" },
    { "ublock-privacy.txt", "https://ublockorigin.github.io/uAssets/filters/privacy.min.txt", "uBlock Origin privacy" },
    { "ublock-badware.txt", "https://ublockorigin.github.io/uAssets/filters/badware.min.txt", "uBlock Origin badware" },
    { "easylist.txt", "https://easylist.to/easylist/easylist.txt", "EasyList" },
    { "easyprivacy.txt", "https://easylist.to/easylist/easyprivacy.txt", "EasyPrivacy" },
};

std::string homeDir()
{
    std::string home = util::getEnv("HOME");
    if (home.empty())
        home = "/tmp";
    return home;
}

} // namespace

std::string findResourcesDir()
{
    std::string env = util::getEnv("WEBKIT_BROWSER_RESOURCES");
    if (!env.empty() && util::fileExists(util::pathJoin(env, "content-blocker.json")))
        return env;
    std::string candidates[] = {
#ifdef WB_RESOURCES_DIR
        WB_RESOURCES_DIR,
#endif
        "/usr/local/share/webkit-browser/resources",
        "/usr/share/webkit-browser/resources",
        "/opt/local/share/webkit-browser/resources",
    };
    for (const std::string& dir : candidates) {
        if (!dir.empty() && util::fileExists(util::pathJoin(dir, "content-blocker.json")))
            return dir;
    }
    return env;
}

UnixPaths resolveUnixPaths()
{
    UnixPaths paths;
    std::string overrideDir = util::getEnv("WEBKIT_BROWSER_DATA_DIR");
    if (!overrideDir.empty()) {
        paths.dataDir = overrideDir;
    } else {
        std::string xdg = util::getEnv("XDG_DATA_HOME");
        if (!xdg.empty())
            paths.dataDir = util::pathJoin(xdg, "gwb");
        else
            paths.dataDir = util::pathJoin(homeDir(), ".local/share/gwb");
    }
    paths.downloadsDir = util::pathJoin(homeDir(), "Downloads");
    paths.resourcesDir = findResourcesDir();
    util::ensureDir(paths.dataDir);
    util::ensureDir(util::pathJoin(paths.dataDir, "filters"));
    return paths;
}

UnixShield::UnixShield(const UnixPaths& paths)
    : paths_(paths)
{
    util::ensureDir(paths_.dataDir);
    util::ensureDir(filtersDir());
    settings.load(settingsPath());
}

UnixShield::~UnixShield()
{
    *alive_ = false;
}

std::string UnixShield::settingsPath() const
{
    return util::pathJoin(paths_.dataDir, "settings.json");
}

std::string UnixShield::filtersDir() const
{
    return util::pathJoin(paths_.dataDir, "filters");
}

bool UnixShield::saveSettings()
{
    util::ensureDir(paths_.dataDir);
    settings.save(settingsPath());
    combinedKey_.clear();
    return util::fileExists(settingsPath());
}

void UnixShield::loadRules(bool force)
{
    // Built-in rules (resources/content-blocker.json, with an optional user override).
    std::string userRules = util::pathJoin(paths_.dataDir, "content-blocker.json");
    std::string rulesPath = util::fileExists(userRules) ? userRules : util::pathJoin(paths_.resourcesDir, "content-blocker.json");
    base_ = ContentBlocker();
    baseLoaded_ = false;
    baseRulesJson_ = "[]";
    baseRuleCount_ = 0;
    if (!rulesPath.empty() && util::fileExists(rulesPath)) {
        baseLoaded_ = base_.loadFromFile(rulesPath);
        if (baseLoaded_) {
            baseRuleCount_ = base_.ruleCount();
            baseRulesJson_ = base_.rulesJson();
        }
    }

    std::string bundledDir = paths_.resourcesDir.empty() ? std::string() : util::pathJoin(paths_.resourcesDir, "filters");
    std::vector<std::string> files = discoverFilterLists(paths_.dataDir, {}, bundledDir);
    std::string signature = filterListsSignature(files);
    if (!force && signature == adblockSignature_ && !adblockRulesJson_.empty()) {
        combinedKey_.clear();
        return;
    }

    const std::string cachePath = util::pathJoin(paths_.dataDir, "adblock-cache.json");
    const std::string sigPath = util::pathJoin(paths_.dataDir, "adblock-cache.sig");
    const std::string statsPath = util::pathJoin(paths_.dataDir, "adblock-cache.stats");
    std::string cachedSig;
    std::string cachedJson;
    if (!force && util::readFile(sigPath, cachedSig) && util::trim(cachedSig) == signature
        && util::readFile(cachePath, cachedJson) && cachedJson.size() > 1) {
        adblockRulesJson_ = cachedJson;
        adblockStats_ = AdblockStats();
        adblockStats_.lists = files.size();
        std::string statsJson;
        if (util::readFile(statsPath, statsJson)) {
            std::string parseError;
            Json stats = Json::parse(statsJson, &parseError);
            if (parseError.empty() && stats.isObject()) {
                adblockStats_.lines = static_cast<std::size_t>(stats.getInt("lines", 0));
                adblockStats_.networkRules = static_cast<std::size_t>(stats.getInt("networkRules", 0));
                adblockStats_.exceptionRules = static_cast<std::size_t>(stats.getInt("exceptionRules", 0));
                adblockStats_.cosmeticRules = static_cast<std::size_t>(stats.getInt("cosmeticRules", 0));
                adblockStats_.skipped = static_cast<std::size_t>(stats.getInt("skipped", 0));
                adblockStats_.truncated = static_cast<std::size_t>(stats.getInt("truncated", 0));
            }
        }
        if (adblockStats_.totalRules() == 0) {
            auto countOf = [&cachedJson](const std::string& needle) {
                std::size_t count = 0;
                for (std::size_t pos = cachedJson.find(needle); pos != std::string::npos; pos = cachedJson.find(needle, pos + needle.size()))
                    ++count;
                return count;
            };
            adblockStats_.networkRules = countOf("\"type\":\"block\"");
            adblockStats_.exceptionRules = countOf("\"type\":\"ignore-previous-rules\"");
            adblockStats_.cosmeticRules = countOf("\"type\":\"css-display-none\"");
        }
        adblockSignature_ = signature;
        combinedKey_.clear();
        return;
    }

    AdblockCompileResult result = compileAdblockFilterFiles(files);
    adblockStats_ = result.stats;
    adblockStats_.lists = files.size();
    adblockRulesJson_ = result.rulesJson.empty() ? std::string("[]") : result.rulesJson;
    adblockSignature_ = signature;
    combinedKey_.clear();
    if (!files.empty()) {
        util::writeFileAtomic(cachePath, adblockRulesJson_);
        util::writeFileAtomic(sigPath, signature);
        Json stats = Json::object();
        stats["lists"] = static_cast<long long>(adblockStats_.lists);
        stats["lines"] = static_cast<long long>(adblockStats_.lines);
        stats["networkRules"] = static_cast<long long>(adblockStats_.networkRules);
        stats["exceptionRules"] = static_cast<long long>(adblockStats_.exceptionRules);
        stats["cosmeticRules"] = static_cast<long long>(adblockStats_.cosmeticRules);
        stats["skipped"] = static_cast<long long>(adblockStats_.skipped);
        stats["truncated"] = static_cast<long long>(adblockStats_.truncated);
        util::writeFileAtomic(statsPath, stats.dump(-1));
    }
}

std::string UnixShield::effectiveRulesJson()
{
    if (!settings.enableContentBlocker)
        return std::string();
    std::string key = adblockSignature_;
    key += "|";
    key += std::to_string(baseRuleCount_);
    for (const auto& domain : settings.blockerAllowlist) {
        key += "|";
        key += domain;
    }
    if (!combinedCache_.empty() && key == combinedKey_)
        return combinedCache_;
    std::string combined = baseRulesJson_;
    if (!adblockRulesJson_.empty() && adblockRulesJson_ != "[]")
        combined = mergeContentBlockerJson(combined, adblockRulesJson_);
    if (!settings.blockerAllowlist.empty()) {
        std::string allowlist = buildAllowlistExceptionsJson(settings.blockerAllowlist);
        if (allowlist != "[]")
            combined = mergeContentBlockerJson(combined, allowlist);
    }
    combinedKey_ = key;
    combinedCache_ = combined;
    return combinedCache_;
}

bool UnixShield::hostAllowed(const std::string& host) const
{
    return settings.isBlockerAllowed(host);
}

bool UnixShield::setHostAllowed(const std::string& host, bool allowed)
{
    if (!settings.setBlockerAllowed(host, allowed))
        return false;
    saveSettings();
    return true;
}

std::string UnixShield::statsSummary() const
{
    std::string out = "Built-in rules: " + std::to_string(baseRuleCount_);
    if (!baseLoaded_)
        out += " (not loaded)";
    out += "\nFilter lists: " + std::to_string(adblockStats_.lists) + " (" + std::to_string(adblockStats_.totalRules()) + " rules)";
    out += "\nAllowlisted sites: " + std::to_string(settings.blockerAllowlist.size());
    return out;
}

std::string UnixShield::listSourcesSummary() const
{
    std::string out;
    for (const auto& source : kListSources) {
        if (!out.empty())
            out += ", ";
        out += source.label;
    }
    return out;
}

namespace {

struct UpdateState {
    UnixShield* shield = nullptr;
    std::shared_ptr<bool> alive;
    std::function<void(bool, const std::string&)> done;
    SoupSession* session = nullptr;
    int pending = 0;
    int total = 0;
    int succeeded = 0;
    std::vector<std::string> failed;
};

struct DownloadContext {
    std::shared_ptr<UpdateState> state;
    SoupMessage* message = nullptr;
    std::string target;
    std::string label;
};

void onListDownloaded(GObject* source, GAsyncResult* result, gpointer data)
{
    auto* ctx = static_cast<DownloadContext*>(data);
    std::shared_ptr<UpdateState> state = ctx->state;
    GError* error = nullptr;
    GBytes* bytes = soup_session_send_and_read_finish(SOUP_SESSION(source), result, &error);

    bool ok = false;
    if (!error && bytes) {
        gsize size = 0;
        const char* raw = static_cast<const char*>(g_bytes_get_data(bytes, &size));
        int status = soup_message_get_status(ctx->message);
        bool httpOk = status >= 200 && status < 300;
        bool looksLikeList = false;
        if (size >= 256 && raw) {
            std::string head(raw, size < 4096 ? size : 4096);
            if (head.find("[Adblock") != std::string::npos)
                looksLikeList = true;
            else {
                std::size_t i = 0;
                while (i < head.size() && (head[i] == ' ' || head[i] == '\t' || head[i] == '\r' || head[i] == '\n'))
                    ++i;
                if (i < head.size() && head[i] == '!')
                    looksLikeList = true;
            }
        }
        if (httpOk && looksLikeList && util::writeFileAtomic(ctx->target, std::string(raw, size)))
            ok = true;
    }
    if (ok)
        ++state->succeeded;
    else
        state->failed.push_back(ctx->label);
    if (error)
        g_error_free(error);
    if (bytes)
        g_bytes_unref(bytes);
    if (ctx->message)
        g_object_unref(ctx->message);
    delete ctx;

    if (--state->pending > 0)
        return;

    std::string summary = "Updated " + std::to_string(state->succeeded) + " of " + std::to_string(state->total) + " filter lists.";
    if (!state->failed.empty()) {
        summary += " Failed: ";
        for (std::size_t i = 0; i < state->failed.size(); ++i) {
            if (i)
                summary += ", ";
            summary += state->failed[i];
        }
        summary += ".";
    }
    if (state->succeeded == 0)
        summary = "Could not download the filter lists. Check the network connection and try again.";
    else
        util::writeFileAtomic(util::pathJoin(util::pathJoin(state->shield->paths().dataDir, "filters"), ".gwb-lists-updated"),
            std::to_string(util::nowMillis()));

    if (state->alive && *state->alive && state->shield) {
        state->shield->finishListUpdate();
        if (state->succeeded > 0)
            state->shield->loadRules(true);
        auto done = std::move(state->done);
        if (done)
            done(state->succeeded > 0, summary);
    }
    if (state->session)
        g_object_unref(state->session);
}

} // namespace

void UnixShield::updateLists(std::function<void(bool, const std::string&)> done)
{
    if (updateInProgress_) {
        if (done)
            done(false, "Filter list update is already running.");
        return;
    }
    updateInProgress_ = true;
    util::ensureDir(filtersDir());

    auto state = std::make_shared<UpdateState>();
    state->shield = this;
    state->alive = alive_;
    state->done = std::move(done);
    state->total = static_cast<int>(sizeof(kListSources) / sizeof(kListSources[0]));
    state->pending = state->total;
    state->session = soup_session_new();
    soup_session_set_timeout(state->session, 30);
    g_object_set(state->session, "user-agent", "GWB-Shield/1.0 (filter list updater)", nullptr);

    for (int i = 0; i < state->total; ++i) {
        const ListSource& source = kListSources[i];
        SoupMessage* message = soup_message_new("GET", source.url);
        if (!message) {
            --state->pending;
            state->failed.emplace_back(source.label);
            continue;
        }
        auto* ctx = new DownloadContext;
        ctx->state = state;
        ctx->message = message;
        ctx->target = util::pathJoin(filtersDir(), source.fileName);
        ctx->label = source.label;
        soup_session_send_and_read_async(state->session, message, G_PRIORITY_DEFAULT, nullptr, onListDownloaded, ctx);
    }
    if (state->pending == 0) {
        updateInProgress_ = false;
        auto notify = std::move(state->done);
        state->done = nullptr;
        if (notify)
            notify(false, "Could not start the filter list download.");
        if (state->session) {
            g_object_unref(state->session);
            state->session = nullptr;
        }
    }
}

} // namespace gwb
