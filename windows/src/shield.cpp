#include "shield.h"

#include "browser/json.hpp"
#include "browser/page_scripts.hpp"
#include "browser/url.hpp"
#include "browser/util.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <winhttp.h>

#include <cstdio>
#include <map>
#include <memory>
#include <thread>
#include <vector>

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

#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4
#endif

std::string envUtf8(const wchar_t* name)
{
    DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0)
        return std::string();
    std::wstring buffer(static_cast<std::size_t>(needed), L'\0');
    DWORD written = GetEnvironmentVariableW(name, &buffer[0], needed);
    if (written == 0)
        return std::string();
    buffer.resize(written);
    return narrow(buffer.data(), buffer.size());
}

std::string exeDirectory()
{
    wchar_t buffer[4096];
    DWORD length = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(sizeof(buffer) / sizeof(buffer[0])));
    if (length == 0)
        return std::string();
    std::wstring path(buffer, length);
    std::size_t slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos)
        path.resize(slash);
    return narrow(path.data(), path.size());
}

bool looksLikeFilterList(const std::string& body)
{
    if (body.size() < 256)
        return false;
    std::string head = body.substr(0, body.size() < 4096 ? body.size() : 4096);
    if (head.find("[Adblock") != std::string::npos)
        return true;
    std::size_t index = 0;
    while (index < head.size() && (head[index] == ' ' || head[index] == '\t' || head[index] == '\r' || head[index] == '\n'))
        ++index;
    return index < head.size() && head[index] == '!';
}

// Downloads one filter list over HTTP(S) with WinHTTP. The returned body is only accepted by the
// caller when the status code is 2xx and the content looks like a filter list.
bool httpGet(HINTERNET session, const std::string& url, std::string& body)
{
    std::wstring wide = widen(url);
    URL_COMPONENTS parts = {};
    parts.dwStructSize = sizeof(parts);
    wchar_t host[256] = {};
    wchar_t path[4096] = {};
    wchar_t extra[4096] = {};
    parts.lpszHostName = host;
    parts.dwHostNameLength = static_cast<DWORD>(sizeof(host) / sizeof(host[0]) - 1);
    parts.lpszUrlPath = path;
    parts.dwUrlPathLength = static_cast<DWORD>(sizeof(path) / sizeof(path[0]) - 1);
    parts.lpszExtraInfo = extra;
    parts.dwExtraInfoLength = static_cast<DWORD>(sizeof(extra) / sizeof(extra[0]) - 1);
    if (!WinHttpCrackUrl(wide.c_str(), static_cast<DWORD>(wide.size()), 0, &parts))
        return false;
    if (parts.nScheme != INTERNET_SCHEME_HTTPS && parts.nScheme != INTERNET_SCHEME_HTTP)
        return false;

    HINTERNET connection = WinHttpConnect(session, host, parts.nPort, 0);
    if (!connection)
        return false;
    std::wstring requestPath = std::wstring(path) + std::wstring(extra);
    DWORD flags = parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET request = WinHttpOpenRequest(connection, L"GET", requestPath.c_str(), nullptr, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    bool ok = false;
    if (request) {
        ok = WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) != FALSE
            && WinHttpReceiveResponse(request, nullptr) != FALSE;
        DWORD status = 0;
        DWORD statusSize = sizeof(status);
        if (ok) {
            ok = WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                     WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX) != FALSE
                && status >= 200 && status < 300;
        }
        std::string data;
        while (ok) {
            DWORD available = 0;
            if (!WinHttpQueryDataAvailable(request, &available)) {
                ok = false;
                break;
            }
            if (available == 0)
                break;
            if (data.size() + available > 32u * 1024u * 1024u) {
                ok = false;
                break;
            }
            std::string chunk(available, '\0');
            DWORD read = 0;
            if (!WinHttpReadData(request, &chunk[0], available, &read)) {
                ok = false;
                break;
            }
            chunk.resize(read);
            data.append(chunk);
            if (read == 0)
                break;
        }
        if (ok)
            body = std::move(data);
        WinHttpCloseHandle(request);
    }
    WinHttpCloseHandle(connection);
    return ok;
}

} // namespace

std::wstring widen(const std::string& text)
{
    if (text.empty())
        return std::wstring();
    int length = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
    if (length <= 0)
        return std::wstring();
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), &wide[0], length);
    return wide;
}

std::string narrow(const wchar_t* text, std::size_t length)
{
    if (!text || length == 0)
        return std::string();
    int size = WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length), nullptr, 0, nullptr, nullptr);
    if (size <= 0)
        return std::string();
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length), &out[0], size, nullptr, nullptr);
    return out;
}

std::string findResourcesDir()
{
    std::string env = envUtf8(L"WEBKIT_BROWSER_RESOURCES");
    if (!env.empty() && util::fileExists(util::pathJoin(env, "content-blocker.json")))
        return env;
    std::string exeDir = exeDirectory();
    std::vector<std::string> candidates;
    if (!exeDir.empty()) {
        candidates.push_back(util::pathJoin(exeDir, "resources"));
        candidates.push_back(util::pathJoin(exeDir, "../resources"));
        candidates.push_back(util::pathJoin(exeDir, "../share/webkit-browser/resources"));
    }
    candidates.push_back("resources");
#ifdef WB_RESOURCES_DIR
    candidates.push_back(WB_RESOURCES_DIR);
#endif
    for (const std::string& dir : candidates) {
        if (!dir.empty() && util::fileExists(util::pathJoin(dir, "content-blocker.json")))
            return dir;
    }
    return env;
}

WindowsPaths resolveWindowsPaths()
{
    WindowsPaths paths;
    std::string overrideDir = envUtf8(L"WEBKIT_BROWSER_DATA_DIR");
    if (!overrideDir.empty()) {
        paths.dataDir = overrideDir;
    } else {
        std::string local = envUtf8(L"LOCALAPPDATA");
        std::string roaming = envUtf8(L"APPDATA");
        std::string exeDir = exeDirectory();
        if (!local.empty())
            paths.dataDir = util::pathJoin(local, "GWB");
        else if (!roaming.empty())
            paths.dataDir = util::pathJoin(roaming, "GWB");
        else if (!exeDir.empty())
            paths.dataDir = util::pathJoin(exeDir, "data");
        else
            paths.dataDir = "data";
    }
    std::string profile = envUtf8(L"USERPROFILE");
    if (!profile.empty())
        paths.downloadsDir = util::pathJoin(profile, "Downloads");
    else
        paths.downloadsDir = util::pathJoin(paths.dataDir, "downloads");
    paths.resourcesDir = findResourcesDir();
    util::ensureDir(paths.dataDir);
    util::ensureDir(util::pathJoin(paths.dataDir, "filters"));
    return paths;
}

WindowsShield::WindowsShield(const WindowsPaths& paths)
    : paths_(paths)
{
    util::ensureDir(paths_.dataDir);
    util::ensureDir(filtersDir());
    settings.load(settingsPath());
}

WindowsShield::~WindowsShield()
{
    alive_->store(false);
}

std::string WindowsShield::settingsPath() const
{
    return util::pathJoin(paths_.dataDir, "settings.json");
}

std::string WindowsShield::filtersDir() const
{
    return util::pathJoin(paths_.dataDir, "filters");
}

bool WindowsShield::saveSettings()
{
    util::ensureDir(paths_.dataDir);
    settings.save(settingsPath());
    combinedKey_.clear();
    return util::fileExists(settingsPath());
}

void WindowsShield::loadRules(bool force)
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
    const std::string extCachePath = util::pathJoin(paths_.dataDir, "adblock-cache.ext.json");
    auto reloadExtended = [&]() {
        std::string extJson;
        extended_.clear();
        extendedLoaded_ = false;
        if (util::readFile(extCachePath, extJson) && extended_.loadJson(extJson))
            extendedLoaded_ = true;
    };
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
        reloadExtended();
        adblockStats_ = AdblockStats();
        adblockStats_.lists = files.size();
        std::string statsJson;
        if (util::readFile(statsPath, statsJson)) {
            std::string parseError;
            Json stats = Json::parse(statsJson, &parseError);
            if (parseError.empty() && stats.isObject()) {
                auto readStat = [&stats](const char* key) {
                    return static_cast<std::size_t>(stats.getInt(key, 0));
                };
                adblockStats_.lines = readStat("lines");
                adblockStats_.networkRules = readStat("networkRules");
                adblockStats_.exceptionRules = readStat("exceptionRules");
                adblockStats_.cosmeticRules = readStat("cosmeticRules");
                adblockStats_.skipped = readStat("skipped");
                adblockStats_.truncated = readStat("truncated");
                adblockStats_.extendedCssRules = readStat("extendedCssRules");
                adblockStats_.proceduralRules = readStat("proceduralRules");
                adblockStats_.styleRules = readStat("styleRules");
                adblockStats_.htmlRules = readStat("htmlRules");
                adblockStats_.scriptletRules = readStat("scriptletRules");
                adblockStats_.cosmeticExceptionRules = readStat("cosmeticExceptionRules");
                adblockStats_.scriptletExceptionRules = readStat("scriptletExceptionRules");
                adblockStats_.extendedNetworkRules = readStat("extendedNetworkRules");
                adblockStats_.hostsRules = readStat("hostsRules");
                adblockStats_.badfilterRules = readStat("badfilterRules");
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
    extended_.clear();
    extendedLoaded_ = extended_.loadJson(result.extendedJson);
    if (!files.empty()) {
        util::writeFileAtomic(cachePath, adblockRulesJson_);
        util::writeFileAtomic(extCachePath, result.extendedJson);
        util::writeFileAtomic(sigPath, signature);
        Json stats = Json::object();
        stats["lists"] = static_cast<long long>(adblockStats_.lists);
        stats["lines"] = static_cast<long long>(adblockStats_.lines);
        stats["networkRules"] = static_cast<long long>(adblockStats_.networkRules);
        stats["exceptionRules"] = static_cast<long long>(adblockStats_.exceptionRules);
        stats["cosmeticRules"] = static_cast<long long>(adblockStats_.cosmeticRules);
        stats["skipped"] = static_cast<long long>(adblockStats_.skipped);
        stats["truncated"] = static_cast<long long>(adblockStats_.truncated);
        stats["extendedCssRules"] = static_cast<long long>(adblockStats_.extendedCssRules);
        stats["proceduralRules"] = static_cast<long long>(adblockStats_.proceduralRules);
        stats["styleRules"] = static_cast<long long>(adblockStats_.styleRules);
        stats["htmlRules"] = static_cast<long long>(adblockStats_.htmlRules);
        stats["scriptletRules"] = static_cast<long long>(adblockStats_.scriptletRules);
        stats["cosmeticExceptionRules"] = static_cast<long long>(adblockStats_.cosmeticExceptionRules);
        stats["scriptletExceptionRules"] = static_cast<long long>(adblockStats_.scriptletExceptionRules);
        stats["extendedNetworkRules"] = static_cast<long long>(adblockStats_.extendedNetworkRules);
        stats["hostsRules"] = static_cast<long long>(adblockStats_.hostsRules);
        stats["badfilterRules"] = static_cast<long long>(adblockStats_.badfilterRules);
        util::writeFileAtomic(statsPath, stats.dump(-1));
    }
}

std::string WindowsShield::effectiveRulesJson()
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

bool WindowsShield::hostAllowed(const std::string& host) const
{
    return settings.isBlockerAllowed(host);
}

std::string WindowsShield::extendedRulesJsonForHost(const std::string& host) const
{
    if (!settings.enableContentBlocker || !settings.enableCosmeticFiltering)
        return std::string();
    if (host.empty() || !extendedLoaded_ || extended_.empty())
        return std::string();
    if (settings.isBlockerAllowed(host))
        return std::string();
    std::string json = extended_.rulesJsonForHost(host);
    if (json == "{\"disabled\":true}" || json == "{}")
        return std::string();
    return json;
}

std::string WindowsShield::scriptForHost(const std::string& host) const
{
    return page_scripts::blockerStartJs(extendedRulesJsonForHost(host));
}

bool WindowsShield::setHostAllowed(const std::string& host, bool allowed)
{
    if (!settings.setBlockerAllowed(host, allowed))
        return false;
    saveSettings();
    return true;
}

std::string WindowsShield::statsSummary() const
{
    std::string out = "Built-in rules: " + std::to_string(baseRuleCount_);
    if (!baseLoaded_)
        out += " (not loaded)";
    out += "\nFilter lists: " + std::to_string(adblockStats_.lists) + " (" + std::to_string(adblockStats_.totalRules()) + " rules)";
    out += "\nNetwork rules: " + std::to_string(adblockStats_.networkRules) + "  Exception rules: " + std::to_string(adblockStats_.exceptionRules)
        + "  Cosmetic rules: " + std::to_string(adblockStats_.cosmeticRules);
    out += "\nExtended rules: " + std::to_string(adblockStats_.extendedTotalRules()) + " (CSS " + std::to_string(adblockStats_.extendedCssRules)
        + ", procedural " + std::to_string(adblockStats_.proceduralRules) + ", style " + std::to_string(adblockStats_.styleRules)
        + ", HTML " + std::to_string(adblockStats_.htmlRules) + ", scriptlets " + std::to_string(adblockStats_.scriptletRules) + ")";
    out += "\nCosmetic exceptions: " + std::to_string(adblockStats_.cosmeticExceptionRules + adblockStats_.scriptletExceptionRules)
        + "  Hosts rules: " + std::to_string(adblockStats_.hostsRules) + "  Badfilter: " + std::to_string(adblockStats_.badfilterRules);
    out += "\nSkipped: " + std::to_string(adblockStats_.skipped) + "  Truncated: " + std::to_string(adblockStats_.truncated)
        + "  Unsupported network options: " + std::to_string(adblockStats_.extendedNetworkRules);
    out += "\nAllowlisted sites: " + std::to_string(settings.blockerAllowlist.size());
    return out;
}

std::string WindowsShield::listSourcesSummary() const
{
    std::string out;
    for (const auto& source : kListSources) {
        if (!out.empty())
            out += ", ";
        out += source.label;
    }
    return out;
}

void WindowsShield::updateLists(std::function<void(bool, const std::string&)> done)
{
    if (updateInProgress_.exchange(true)) {
        if (done)
            done(false, "Filter list update is already running.");
        return;
    }
    util::ensureDir(filtersDir());

    struct Job {
        WindowsPaths paths;
        std::shared_ptr<std::atomic<bool>> alive;
        std::function<void(bool, const std::string&)> done;
    };
    auto job = std::make_shared<Job>();
    job->paths = paths_;
    job->alive = alive_;
    job->done = std::move(done);

    // The worker only downloads files and reports through the callback; it never touches the
    // shield object. The frontend marshals the callback to the UI thread and resets the update
    // state with finishListUpdate() before reloading the rules.
    std::thread([job]() {
        const int total = static_cast<int>(sizeof(kListSources) / sizeof(kListSources[0]));
        int succeeded = 0;
        std::vector<std::string> failed;
        HINTERNET session = WinHttpOpen(L"GWB-Shield/1.0 (filter list updater)", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
            WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (session)
            WinHttpSetTimeouts(session, 15000, 15000, 30000, 30000);
        const std::string filtersDir = util::pathJoin(job->paths.dataDir, "filters");
        for (int index = 0; index < total; ++index) {
            if (job->alive && !job->alive->load())
                break;
            const ListSource& source = kListSources[index];
            std::string body;
            bool ok = false;
            if (session && httpGet(session, source.url, body) && looksLikeFilterList(body)) {
                std::string target = util::pathJoin(filtersDir, source.fileName);
                ok = util::writeFileAtomic(target, body);
            }
            if (ok)
                ++succeeded;
            else
                failed.push_back(source.label);
        }
        if (session)
            WinHttpCloseHandle(session);

        std::string summary = "Updated " + std::to_string(succeeded) + " of " + std::to_string(total) + " filter lists.";
        if (!failed.empty()) {
            summary += " Failed: ";
            for (std::size_t i = 0; i < failed.size(); ++i) {
                if (i)
                    summary += ", ";
                summary += failed[i];
            }
            summary += ".";
        }
        if (succeeded == 0) {
            summary = "Could not download the filter lists. Check the network connection and try again.";
        } else {
            util::writeFileAtomic(util::pathJoin(filtersDir, ".gwb-lists-updated"), std::to_string(util::nowMillis()));
        }
        if (job->alive && job->alive->load() && job->done)
            job->done(succeeded > 0, summary);
    }).detach();
}

} // namespace gwb
