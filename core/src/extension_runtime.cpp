#include "browser/extension_runtime.hpp"
#include "browser/extension_pages.hpp"
#include "browser/url.hpp"
#include "browser/util.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>

namespace browser {

namespace {

std::vector<std::string> jsonStrings(const Json& value)
{
    std::vector<std::string> result;
    if (value.isString()) {
        result.push_back(value.asString());
    } else if (value.isArray()) {
        for (const Json& item : value.items()) {
            if (item.isString())
                result.push_back(item.asString());
        }
    }
    return result;
}

constexpr std::size_t kMaxRequestBytes = 4ull * 1024 * 1024;
constexpr std::size_t kMaxLocalStorageBytes = 5ull * 1024 * 1024;
constexpr std::size_t kMaxSyncStorageBytes = 102400;
constexpr std::size_t kMaxSyncItemBytes = 8192;
constexpr std::size_t kMaxSyncItems = 512;
constexpr std::size_t kMaxPendingMessages = 512;
constexpr std::size_t kMaxBlockingFilters = 1024;

std::size_t serializedSize(const Json& value)
{
    return value.dump(-1).size();
}

struct MatchPatternParts {
    std::string scheme;
    std::string host;
    std::string path;
    bool valid = false;
};

MatchPatternParts parsePatternParts(const std::string& pattern)
{
    MatchPatternParts parts;
    if (pattern == "<all_urls>") {
        parts.scheme = "*";
        parts.host = "*";
        parts.path = "/*";
        parts.valid = true;
        return parts;
    }
    std::size_t sep = pattern.find("://");
    if (sep == std::string::npos)
        return parts;
    parts.scheme = util::toLower(pattern.substr(0, sep));
    std::string rest = pattern.substr(sep + 3);
    std::size_t slash = rest.find('/');
    if (slash == std::string::npos)
        return parts;
    parts.host = util::toLower(rest.substr(0, slash));
    parts.path = rest.substr(slash);
    parts.valid = true;
    return parts;
}

bool permissionPatternCovers(const std::string& permission, const std::string& filterPattern)
{
    if (permission == "<all_urls>")
        return true;
    MatchPatternParts filter = parsePatternParts(filterPattern);
    MatchPatternParts grant = parsePatternParts(permission);
    if (!filter.valid || !grant.valid)
        return false;
    if (filter.scheme == "*") {
        if (grant.scheme != "*")
            return false;
    } else if (grant.scheme != "*" && grant.scheme != filter.scheme) {
        return false;
    }
    if (filter.scheme == "file")
        return true;
    if (filter.host == "*") {
        if (grant.host != "*")
            return false;
    } else if (filter.host.size() > 2 && filter.host[0] == '*' && filter.host[1] == '.') {
        std::string suffix = filter.host.substr(1);
        if (grant.host != "*" && grant.host != filter.host && grant.host != suffix.substr(1))
            return false;
    } else {
        bool exact = grant.host == filter.host;
        bool wildcard = false;
        if (grant.host.size() > 2 && grant.host[0] == '*' && grant.host[1] == '.') {
            // "*.example.com" covers both subdomains and example.com itself.
            std::string suffix = grant.host.substr(1); // ".example.com"
            wildcard = filter.host == suffix.substr(1) || (filter.host.size() > suffix.size() && util::endsWith(filter.host, suffix));
        }
        if (grant.host != "*" && !exact && !wildcard)
            return false;
    }
    return true;
}

bool manifestCoversFilter(const ExtensionManifest& manifest, const std::string& filterPattern)
{
    for (const auto& permission : manifest.permissions) {
        if (permissionPatternCovers(permission, filterPattern))
            return true;
    }
    for (const auto& permission : manifest.hostPermissions) {
        if (permissionPatternCovers(permission, filterPattern))
            return true;
    }
    return false;
}

bool isBroadFilterPattern(const std::string& pattern)
{
    if (pattern == "<all_urls>")
        return true;
    MatchPatternParts parts = parsePatternParts(pattern);
    if (!parts.valid)
        return false;
    if (parts.scheme == "file" && parts.host.empty())
        return true;
    return parts.host == "*" && (parts.scheme == "*" || parts.scheme == "http" || parts.scheme == "https");
}

bool isAllowedTabUrl(const std::string& url, const std::string& extensionId)
{
    if (url.empty())
        return true;
    std::string scheme = util::toLower(schemeFromUrl(url));
    if (scheme == "http" || scheme == "https" || scheme == "about" || scheme == "safari-start" || scheme == "mailto")
        return true;
    if (scheme == "safari-ext") {
        ParsedUrl parsed = parseUrl(url);
        return parsed.valid && parsed.host == extensionId;
    }
    return false;
}

bool readExtensionFileSafe(const ExtensionManifest& manifest, const std::string& rel, std::string& out)
{
    std::string safe = ExtensionManifest::safeRelativePath(rel);
    if (safe.empty() || manifest.directory.empty())
        return false;
    std::error_code ec;
    std::filesystem::path root = std::filesystem::weakly_canonical(std::filesystem::path(manifest.directory), ec);
    if (ec)
        root = std::filesystem::path(manifest.directory).lexically_normal();
    std::filesystem::path file = std::filesystem::weakly_canonical(root / std::filesystem::path(safe), ec);
    if (ec)
        return false;
    auto rootIt = root.begin();
    auto fileIt = file.begin();
    for (; rootIt != root.end(); ++rootIt, ++fileIt) {
        if (fileIt == file.end() || *rootIt != *fileIt)
            return false;
    }
    if (fileIt == file.end())
        return false;
    if (!std::filesystem::is_regular_file(file, ec) || ec || std::filesystem::file_size(file, ec) > 32ull * 1024 * 1024 || ec)
        return false;
    return util::readFile(file.string(), out);
}

// Chromium hides the url/title/favicon of tabs the extension cannot access.
Json tabWithPermissions(const Json& tab, const ExtensionManifest& manifest)
{
    Json copy = tab;
    if (!manifest.hasPermission("tabs")) {
        std::string url = tab.getString("url");
        if (url.empty() || !manifest.hasHostPermission(url)) {
            copy.erase("url");
            copy.erase("title");
            copy.erase("favIconUrl");
        }
    }
    return copy;
}

std::string colorToString(const Json& value)
{
    if (value.isString())
        return value.asString();
    if (value.isArray() && value.size() >= 3) {
        int r = static_cast<int>(value.at(std::size_t(0)).asInt());
        int g = static_cast<int>(value.at(std::size_t(1)).asInt());
        int b = static_cast<int>(value.at(std::size_t(2)).asInt());
        // Chrome passes alpha as 0..255; accept both 0..255 and 0..1 fractions.
        double a = 1.0;
        if (value.size() >= 4) {
            a = value.at(std::size_t(3)).asDouble(255.0);
            if (a > 1.0)
                a /= 255.0;
        }
        char buf[48];
        std::snprintf(buf, sizeof(buf), "rgba(%d,%d,%d,%.2f)", r, g, b, a);
        return buf;
    }
    return std::string();
}

std::string iconPathFrom(const Json& value)
{
    if (value.isString())
        return ExtensionManifest::safeRelativePath(value.asString());
    if (value.isObject()) {
        std::string fallback;
        for (const auto& member : value.members()) {
            std::string path = ExtensionManifest::safeRelativePath(member.second.str());
            if (path.empty())
                continue;
            if (member.first == "19" || member.first == "38")
                return path;
            if (fallback.empty())
                fallback = path;
        }
        return fallback;
    }
    return std::string();
}

std::string responseOk(int id, const Json& result)
{
    Json response = Json::object();
    response["id"] = id;
    response["ok"] = true;
    response["result"] = result;
    return response.dump(-1);
}

std::string responseError(int id, const std::string& error)
{
    Json response = Json::object();
    response["id"] = id;
    response["ok"] = false;
    response["error"] = error;
    return response.dump(-1);
}

} // namespace

ExtensionRuntime::ExtensionRuntime(ExtensionStore& store, std::string stateFile)
    : store_(store)
    , stateFile_(std::move(stateFile))
{
    loadState();
}

void ExtensionRuntime::setHostCall(HostCall call)
{
    hostCall_ = std::move(call);
}

void ExtensionRuntime::loadState()
{
    if (stateFile_.empty())
        return;
    std::string text;
    if (!util::readFile(stateFile_, text))
        return;
    Json root = Json::parse(text);
    if (!root.isObject())
        return;
    if (root.at("storage").isObject()) {
        storage_ = root.at("storage");
        // Session storage is memory-only and is never restored from disk.
        for (auto& member : storage_.members())
            member.second.erase("session");
    }
    const Json& actions = root.at("action");
    if (actions.isObject()) {
        for (const auto& member : actions.members()) {
            ExtensionActionState state;
            state.title = member.second.getString("title");
            state.badgeText = member.second.getString("badgeText");
            state.badgeColor = member.second.getString("badgeColor", "#000000");
            state.popup = member.second.getString("popup");
            state.icon = member.second.getString("icon");
            actions_[member.first] = state;
        }
    }
    const Json& installed = root.at("installed");
    if (installed.isObject()) {
        for (const auto& member : installed.members()) {
            if (member.second.isString())
                installedVersions_[member.first] = member.second.asString();
        }
    }
}

void ExtensionRuntime::save() const
{
    if (stateFile_.empty())
        return;
    Json root = Json::object();
    Json persistedStorage = storage_;
    for (auto& member : persistedStorage.members())
        member.second.erase("session");
    root["storage"] = std::move(persistedStorage);
    Json actions = Json::object();
    for (const auto& pair : actions_) {
        Json node = Json::object();
        node["title"] = pair.second.title;
        node["badgeText"] = pair.second.badgeText;
        node["badgeColor"] = pair.second.badgeColor;
        node["popup"] = pair.second.popup;
        node["icon"] = pair.second.icon;
        actions[pair.first] = std::move(node);
    }
    root["action"] = std::move(actions);
    Json installed = Json::object();
    for (const auto& pair : installedVersions_)
        installed[pair.first] = pair.second;
    root["installed"] = std::move(installed);
    util::writeFileAtomic(stateFile_, root.dump(1));
}

std::string ExtensionRuntime::registerContext(const std::string& extensionId, const std::string& contextId, int tabId, const std::string& kind, const std::string& url, const std::string& token)
{
    for (auto& context : contexts_) {
        if (context.extensionId == extensionId && context.contextId == contextId) {
            context.tabId = tabId;
            context.kind = kind;
            context.url = url;
            if (!token.empty())
                context.token = token;
            if (context.token.empty())
                context.token = util::randomHex(16);
            return context.token;
        }
    }
    Context context;
    context.extensionId = extensionId;
    context.contextId = contextId;
    context.kind = kind;
    context.url = url;
    context.token = token.empty() ? util::randomHex(16) : token;
    context.tabId = tabId;
    contexts_.push_back(context);

    if (kind == "background") {
        const ExtensionRecord* record = store_.find(extensionId);
        if (record) {
            auto it = installedVersions_.find(extensionId);
            Json installedDetails = Json::object();
            if (it == installedVersions_.end()) {
                installedDetails["reason"] = "install";
                installedDetails["previousVersion"] = "";
            } else if (it->second != record->manifest.version) {
                installedDetails["reason"] = "update";
                installedDetails["previousVersion"] = it->second;
            }
            if (!installedDetails.isNull() && installedDetails.contains("reason")) {
                installedDetails["temporary"] = false;
                installedVersions_[extensionId] = record->manifest.version;
                save();
                enqueueEvent(extensionId, contextId, "runtime.onInstalled", installedDetails);
            }
            Json startupDetails = Json::object();
            enqueueEvent(extensionId, contextId, "runtime.onStartup", startupDetails);
        }
    }
    return context.token;
}

std::string ExtensionRuntime::contextToken(const std::string& extensionId, const std::string& contextId) const
{
    for (const auto& context : contexts_) {
        if (context.extensionId == extensionId && context.contextId == contextId)
            return context.token;
    }
    return std::string();
}

void ExtensionRuntime::unregisterContext(const std::string& extensionId, const std::string& contextId)
{
    contexts_.erase(std::remove_if(contexts_.begin(), contexts_.end(), [&](const Context& c) { return c.extensionId == extensionId && c.contextId == contextId; }), contexts_.end());
}

void ExtensionRuntime::unregisterTab(int tabId)
{
    contexts_.erase(std::remove_if(contexts_.begin(), contexts_.end(), [&](const Context& c) { return c.tabId == tabId && c.kind == "content"; }), contexts_.end());
}

bool ExtensionRuntime::isRegistered(const std::string& extensionId, const std::string& contextId) const
{
    for (const auto& context : contexts_) {
        if (context.extensionId == extensionId && context.contextId == contextId)
            return true;
    }
    return false;
}

std::vector<ExtensionContextInfo> ExtensionRuntime::contextsForTab(int tabId, const std::string& kind) const
{
    std::vector<ExtensionContextInfo> result;
    for (const auto& context : contexts_) {
        if (context.tabId != tabId)
            continue;
        if (!kind.empty() && context.kind != kind)
            continue;
        ExtensionContextInfo info;
        info.extensionId = context.extensionId;
        info.contextId = context.contextId;
        info.kind = context.kind;
        info.url = context.url;
        info.tabId = context.tabId;
        result.push_back(std::move(info));
    }
    return result;
}

Json ExtensionRuntime::senderFor(const Context& context) const
{
    Json sender = Json::object();
    sender["id"] = context.extensionId;
    if (context.kind != "background")
        sender["url"] = context.url;
    if (context.kind == "content" && context.tabId >= 0) {
        Json tab = Json::object();
        tab["id"] = context.tabId;
        tab["url"] = context.url;
        sender["tab"] = std::move(tab);
    }
    return sender;
}

void ExtensionRuntime::enqueueEvent(const std::string& extensionId, const std::string& contextId, const std::string& event, const Json& data)
{
    Json message = Json::object();
    message["event"] = event;
    message["data"] = data;
    ExtensionOutbound outbound;
    outbound.extensionId = extensionId;
    outbound.contextId = contextId;
    outbound.js = "window.__safariExtDeliver && window.__safariExtDeliver(" + util::jsString(contextId) + ",JSON.parse(" + util::jsString(message.dump(-1)) + "));";
    outbound_.push_back(std::move(outbound));
}

void ExtensionRuntime::enqueueEventToExtension(const std::string& extensionId, const std::string& event, const Json& data, const std::string& exceptContextId)
{
    // Copy: enqueueEvent may grow outbound_ but never contexts_.
    std::vector<Context> targets = contexts_;
    for (const auto& context : targets) {
        if (context.extensionId != extensionId)
            continue;
        if (!exceptContextId.empty() && context.contextId == exceptContextId)
            continue;
        enqueueEvent(extensionId, context.contextId, event, data);
    }
}

std::vector<ExtensionOutbound> ExtensionRuntime::takeOutbound()
{
    std::vector<ExtensionOutbound> result;
    result.swap(outbound_);
    return result;
}

const ExtensionActionState& ExtensionRuntime::actionState(const std::string& extensionId) const
{
    static const ExtensionActionState empty;
    auto it = actions_.find(extensionId);
    return it == actions_.end() ? empty : it->second;
}

Json ExtensionRuntime::getStorage(const std::string& extensionId, const std::string& area) const
{
    const Json& ext = storage_.at(extensionId);
    const Json& areaNode = ext.at(area);
    return areaNode.isObject() ? areaNode : Json::object();
}

Json ExtensionRuntime::storageGetArea(const std::string& extensionId, const std::string& area, const Json& keys) const
{
    Json areaNode = getStorage(extensionId, area);
    if (keys.isNull()) {
        return areaNode;
    }
    Json result = Json::object();
    if (keys.isString()) {
        std::string key = keys.asString();
        if (areaNode.contains(key))
            result[key] = areaNode.at(key);
        return result;
    }
    if (keys.isArray()) {
        for (const Json& key : keys.items()) {
            if (key.isString() && areaNode.contains(key.asString()))
                result[key.asString()] = areaNode.at(key.asString());
        }
        return result;
    }
    if (keys.isObject()) {
        for (const auto& member : keys.members())
            result[member.first] = areaNode.contains(member.first) ? areaNode.at(member.first) : member.second;
        return result;
    }
    return result;
}

Json ExtensionRuntime::filterTabs(const Json& tabs, const Json& queryInfo) const
{
    Json result = Json::array();
    if (!tabs.isArray())
        return result;
    for (const Json& tab : tabs.items()) {
        if (!tab.isObject())
            continue;
        if (queryInfo.contains("active") && tab.getBool("active") != queryInfo.getBool("active"))
            continue;
        if (queryInfo.contains("highlighted") && tab.getBool("highlighted", tab.getBool("active")) != queryInfo.getBool("highlighted"))
            continue;
        if (queryInfo.contains("pinned") && tab.getBool("pinned") != queryInfo.getBool("pinned"))
            continue;
        if (queryInfo.contains("status") && tab.getString("status") != queryInfo.getString("status"))
            continue;
        if (queryInfo.contains("windowId") && tab.getInt("windowId") != queryInfo.getInt("windowId"))
            continue;
        if (queryInfo.getBool("currentWindow", false) || queryInfo.getBool("lastFocusedWindow", false)) {
            if (tab.getInt("windowId", 1) != 1)
                continue;
        }
        if (queryInfo.contains("index") && tab.getInt("index") != queryInfo.getInt("index"))
            continue;
        if (queryInfo.contains("title")) {
            std::string title = queryInfo.getString("title");
            if (!util::containsIgnoreCase(tab.getString("title"), title))
                continue;
        }
        if (queryInfo.contains("url")) {
            const Json& urlQuery = queryInfo.at("url");
            bool matched = false;
            std::string tabUrl = tab.getString("url");
            if (urlQuery.isString()) {
                std::string pattern = urlQuery.asString();
                matched = pattern.find('*') != std::string::npos ? matchPattern(pattern, tabUrl) : (tabUrl == pattern || tabUrl.find(pattern) != std::string::npos);
            } else if (urlQuery.isArray()) {
                for (const Json& pattern : urlQuery.items()) {
                    if (pattern.isString() && matchPattern(pattern.asString(), tabUrl)) {
                        matched = true;
                        break;
                    }
                }
            }
            if (!matched)
                continue;
        }
        result.push(std::move(tab));
    }
    return result;
}

std::string ExtensionRuntime::handleRequest(const std::string& extensionId, const std::string& contextId, const std::string& requestJson, long long nowMs)
{
    return handleRequestInternal(extensionId, contextId, requestJson, nowMs);
}

std::string ExtensionRuntime::handleRequestWithToken(const std::string& extensionId, const std::string& contextId, const std::string& token, const std::string& requestJson, long long nowMs)
{
    int requestId = 0;
    {
        std::string parseError;
        Json request = Json::parse(requestJson, &parseError);
        if (parseError.empty() && request.isObject())
            requestId = static_cast<int>(request.getInt("id", 0));
    }
    const Context* target = nullptr;
    for (const auto& context : contexts_) {
        if (context.extensionId == extensionId && context.contextId == contextId) {
            target = &context;
            break;
        }
    }
    if (!target)
        return responseError(requestId, "Unknown extension context: " + contextId);
    if (token.empty() || target->token.empty() || token != target->token)
        return responseError(requestId, "Invalid extension context token");
    return handleRequestInternal(extensionId, contextId, requestJson, nowMs);
}

std::string ExtensionRuntime::handleRequestInternal(const std::string& extensionId, const std::string& contextId, const std::string& requestJson, long long nowMs)
{
    if (requestJson.size() > kMaxRequestBytes)
        return responseError(0, "Extension request is too large");
    std::string parseError;
    Json request = Json::parse(requestJson, &parseError);
    if (!parseError.empty() || !request.isObject())
        return responseError(0, "Invalid extension request");
    int id = static_cast<int>(request.getInt("id", 0));
    std::string method = request.getString("method");
    Json params = request.at("params");
    if (!params.isObject() && !params.isArray())
        params = Json::object();

    const ExtensionRecord* record = store_.find(extensionId);
    if (!record)
        return responseError(id, "Unknown extension: " + extensionId);
    if (!record->enabled)
        return responseError(id, "Extension is disabled: " + record->manifest.name);

    const Context* senderContext = nullptr;
    for (const auto& context : contexts_) {
        if (context.extensionId == extensionId && context.contextId == contextId) {
            senderContext = &context;
            break;
        }
    }
    if (!senderContext)
        return responseError(id, "Unknown extension context: " + contextId);
    const Context sender = *senderContext;
    const ExtensionManifest& manifest = record->manifest;

    // ---- messaging -----------------------------------------------------------
    if (method == "runtime.sendMessage") {
        if (pending_.size() >= kMaxPendingMessages)
            return responseError(id, "Too many pending extension messages");
        Json targets = Json::array();
        for (const auto& context : contexts_) {
            if (context.extensionId != extensionId)
                continue;
            // runtime.sendMessage reaches extension pages (background/popup), never content
            // scripts of other tabs; tabs.sendMessage is the content-script channel.
            if (context.kind == "content")
                continue;
            if (context.contextId == contextId)
                continue;
            targets.push(std::move(context.contextId));
        }
        if (targets.size() == 0)
            return responseOk(id, Json());
        std::string messageId = "m" + std::to_string(++messageCounter_);
        Pending pending;
        pending.extensionId = extensionId;
        pending.contextId = contextId;
        pending.kind = "runtime";
        pending.requestId = id;
        pending.createdAt = nowMs;
        pending_[messageId] = pending;
        Json eventData = Json::object();
        eventData["message"] = params.at("message");
        eventData["messageId"] = messageId;
        eventData["sender"] = senderFor(sender);
        for (const Json& target : targets.items())
            enqueueEvent(extensionId, target.asString(), "runtime.onMessage", eventData);
        return std::string();
    }

    if (method == "runtime._respond") {
        std::string messageId = params.getString("messageId");
        auto it = pending_.find(messageId);
        if (it == pending_.end())
            return std::string();
        if (it->second.extensionId != extensionId)
            return responseError(id, "Not allowed to answer this message");
        // Only the context kind that can receive that message kind may answer it.
        if ((it->second.kind == "tabs") != (sender.kind == "content"))
            return responseError(id, "Not allowed to answer this message");
        Pending pending = it->second;
        pending_.erase(it);
        Json message = Json::object();
        message["pendingId"] = pending.requestId;
        message["ok"] = true;
        message["result"] = params.at("response");
        ExtensionOutbound outbound;
        outbound.extensionId = pending.extensionId;
        outbound.contextId = pending.contextId;
        outbound.js = "window.__safariExtDeliver && window.__safariExtDeliver(" + util::jsString(pending.contextId) + ",JSON.parse(" + util::jsString(message.dump(-1)) + "));";
        outbound_.push_back(std::move(outbound));
        return std::string();
    }

    // ---- storage ---------------------------------------------------------------
    if (method.rfind("storage.", 0) == 0) {
        std::vector<std::string> bits = util::split(method, '.');
        if (bits.size() != 3)
            return responseError(id, "Unsupported chrome API: " + method);
        std::string area = bits[1];
        std::string op = bits[2];
        if (area != "local" && area != "sync" && area != "session")
            return responseError(id, "Unknown storage area: " + area);
        if (!manifest.hasPermission("storage"))
            return responseError(id, "The \"storage\" permission is required to use storage");
        Json& extStorage = storage_[extensionId];
        if (!extStorage.isObject())
            extStorage = Json::object();
        if (!extStorage.at(area).isObject())
            extStorage[area] = Json::object();
        Json& areaNode = extStorage[area];
        if (op == "get")
            return responseOk(id, storageGetArea(extensionId, area, params.at("keys")));
        if (op == "getBytesInUse") {
            const Json& keys = params.at("keys");
            auto bytesFor = [&](const std::string& key) -> std::size_t {
                if (!areaNode.contains(key))
                    return 0;
                return key.size() + serializedSize(areaNode.at(key));
            };
            std::size_t total = 0;
            if (keys.isString()) {
                total = bytesFor(keys.asString());
            } else if (keys.isArray()) {
                for (const Json& key : keys.items()) {
                    if (key.isString())
                        total += bytesFor(key.asString());
                }
            } else {
                for (const auto& member : areaNode.members())
                    total += member.first.size() + serializedSize(member.second);
            }
            return responseOk(id, static_cast<long long>(total));
        }
        Json changes = Json::object();
        if (op == "set") {
            const Json& items = params.at("items");
            if (!items.isObject())
                return responseError(id, "storage.set needs an object of items");
            Json candidate = areaNode;
            for (const auto& member : items.members()) {
                if (member.first.empty() || member.first == "__proto__" || member.first == "constructor" || member.first == "prototype")
                    return responseError(id, "Invalid storage key: " + member.first);
                if (area == "sync" && serializedSize(member.second) > kMaxSyncItemBytes)
                    return responseError(id, "QUOTA_BYTES_PER_ITEM quota exceeded");
                Json change = Json::object();
                if (areaNode.contains(member.first))
                    change["oldValue"] = areaNode.at(member.first);
                change["newValue"] = member.second;
                changes[member.first] = std::move(change);
                candidate.set(member.first, member.second);
            }
            if (area == "sync") {
                if (candidate.members().size() > kMaxSyncItems)
                    return responseError(id, "MAX_ITEMS quota exceeded");
                if (serializedSize(candidate) > kMaxSyncStorageBytes)
                    return responseError(id, "QUOTA_BYTES quota exceeded");
            } else if (area == "local" && !manifest.hasPermission("unlimitedStorage") && serializedSize(candidate) > kMaxLocalStorageBytes) {
                return responseError(id, "QUOTA_BYTES quota exceeded");
            }
            areaNode = std::move(candidate);
        } else if (op == "remove") {
            for (const auto& key : jsonStrings(params.at("keys"))) {
                if (areaNode.contains(key)) {
                    Json change = Json::object();
                    change["oldValue"] = areaNode.at(key);
                    changes[key] = std::move(change);
                    areaNode.erase(key);
                }
            }
        } else if (op == "clear") {
            for (const auto& member : areaNode.members()) {
                Json change = Json::object();
                change["oldValue"] = member.second;
                changes[member.first] = std::move(change);
            }
            areaNode = Json::object();
        } else {
            return responseError(id, "Unsupported storage method: " + op);
        }
        if (area != "session")
            save();
        if (changes.size() > 0) {
            Json eventData = Json::object();
            eventData["changes"] = changes;
            eventData["areaName"] = area;
            enqueueEventToExtension(extensionId, "storage.onChanged", eventData);
        }
        return responseOk(id, Json());
    }

    // ---- browserAction / pageAction ---------------------------------------------
    if (method.rfind("browserAction.", 0) == 0) {
        std::string op = method.substr(std::string("browserAction.").size());
        Json details = params.at("details");
        ExtensionActionState& state = actions_[extensionId];
        if (op == "setTitle") {
            state.title = details.getString("title");
            save();
            return responseOk(id, Json());
        }
        if (op == "getTitle")
            return responseOk(id, state.title.empty() ? (manifest.defaultTitle.empty() ? manifest.name : manifest.defaultTitle) : state.title);
        if (op == "setBadgeText") {
            state.badgeText = details.getString("text");
            save();
            return responseOk(id, Json());
        }
        if (op == "getBadgeText")
            return responseOk(id, state.badgeText);
        if (op == "setBadgeBackgroundColor") {
            std::string color = colorToString(details.at("color"));
            if (!color.empty()) {
                state.badgeColor = color;
                save();
            }
            return responseOk(id, Json());
        }
        if (op == "setIcon") {
            const Json& icon = details.at("path").isNull() ? details.at("icon") : details.at("path");
            std::string path = iconPathFrom(icon);
            if (!path.empty()) {
                state.icon = path;
                save();
            }
            return responseOk(id, Json());
        }
        if (op == "setPopup") {
            std::string popup = ExtensionManifest::safeRelativePath(details.getString("popup"));
            state.popup = popup;
            save();
            return responseOk(id, Json());
        }
        if (op == "getPopup")
            return responseOk(id, state.popup.empty() ? manifest.popup : state.popup);
        return responseError(id, "Unsupported browserAction method: " + op);
    }

    // ---- tabs / windows ------------------------------------------------------------
    if (method == "tabs.query" || method == "tabs.get" || method == "tabs.create" || method == "tabs.update" || method == "tabs.remove" || method == "tabs.reload" || method == "tabs.executeScript" || method == "tabs.insertCSS" || method == "tabs.removeCSS" || method == "windows.create" || method == "windows.get" || method == "windows.update" || method == "windows.getAll") {
        if (!hostCall_)
            return responseError(id, "The browser does not provide the tabs API on this platform");
        if (method == "tabs.query") {
            Json tabs = hostCall_("tabs.query", params.at("queryInfo"), extensionId);
            Json filtered = filterTabs(tabs, params.at("queryInfo"));
            Json visible = Json::array();
            for (const Json& tab : filtered.items())
                visible.push(tabWithPermissions(tab, manifest));
            return responseOk(id, visible);
        }
        if (method == "tabs.get") {
            int tabId = static_cast<int>(params.getInt("tabId", -1));
            Json tab = hostCall_("tabs.get", params, extensionId);
            if (!tab.isObject() || tab.isNull())
                return responseError(id, "No tab with id: " + std::to_string(tabId));
            return responseOk(id, tabWithPermissions(tab, manifest));
        }
        if (method == "tabs.create" || method == "windows.create") {
            Json props = method == "tabs.create" ? params.at("props") : (params.at("props").isObject() ? params.at("props") : params);
            if (!props.isObject())
                props = Json::object();
            std::string targetUrl = props.getString("url");
            if (!targetUrl.empty() && !isAllowedTabUrl(targetUrl, extensionId))
                return responseError(id, "The extension cannot navigate to this URL: " + targetUrl);
            Json tab = hostCall_(method, props, extensionId);
            if (!tab.isObject())
                return responseError(id, "The browser could not create a tab");
            return responseOk(id, method == "tabs.create" ? tabWithPermissions(tab, manifest) : tab);
        }
        if (method == "tabs.update") {
            Json props = params.at("props").isObject() ? params.at("props") : Json::object();
            std::string targetUrl = props.getString("url");
            if (!targetUrl.empty() && !isAllowedTabUrl(targetUrl, extensionId))
                return responseError(id, "The extension cannot navigate to this URL: " + targetUrl);
            Json result = hostCall_(method, params, extensionId);
            return responseOk(id, result.isObject() && !result.isNull() ? tabWithPermissions(result, manifest) : Json());
        }
        if (method == "tabs.reload" || method == "tabs.remove") {
            Json result = hostCall_(method, params, extensionId);
            return responseOk(id, result.isNull() ? Json() : result);
        }
        if (method == "windows.get" || method == "windows.update" || method == "windows.getAll") {
            Json result = hostCall_(method, params, extensionId);
            if (result.isNull()) {
                if (method == "windows.getAll")
                    return responseOk(id, Json::array());
                return responseError(id, "No window with the requested id");
            }
            return responseOk(id, result);
        }
        int tabId = static_cast<int>(params.getInt("tabId", -1));
        if (tabId < 0)
            return responseError(id, "No tab with id: " + std::to_string(tabId));
        Json tabQuery = Json::object();
        tabQuery["tabId"] = tabId;
        Json tab = hostCall_("tabs.get", tabQuery, extensionId);
        std::string tabUrl = tab.isObject() ? tab.getString("url") : std::string();
        if (tabUrl.empty() || !manifest.hasHostPermission(tabUrl))
            return responseError(id, "Cannot access the page: the extension does not have host permission for it");
        if (method == "tabs.insertCSS" || method == "tabs.removeCSS") {
            Json hostParams = params;
            if (method == "tabs.insertCSS") {
                // Read stylesheet files here with the same canonical containment as executeScript,
                // instead of letting the host read an unchecked path.
                Json details = params.at("details");
                if (!details.isObject())
                    details = Json::object();
                if (details.getString("code").empty() && !details.getString("file").empty()) {
                    std::string css;
                    if (!readExtensionFileSafe(manifest, details.getString("file"), css))
                        return responseError(id, "Stylesheet file not found or not allowed: " + details.getString("file"));
                    details["code"] = css;
                    hostParams["details"] = details;
                }
            }
            Json result = hostCall_(method, hostParams, extensionId);
            return responseOk(id, result.isNull() ? Json() : result);
        }
        if (method == "tabs.executeScript") {
            Json details = params.at("details");
            if (!details.isObject())
                details = Json::object();
            std::string code = details.getString("code");
            if (code.empty() && !details.getString("file").empty()) {
                std::string rel = details.getString("file");
                if (!readExtensionFileSafe(manifest, rel, code))
                    return responseError(id, "Script file not found or not allowed: " + rel);
            }
            if (code.empty())
                return responseError(id, "tabs.executeScript needs code or file");
            Json args = Json::object();
            args["tabId"] = tabId;
            args["code"] = code;
            args["runAt"] = details.getString("runAt", "document_idle");
            hostCall_("tabs.executeScript", args, extensionId);
            // Return values from injected code are not relayed back to the extension.
            Json results = Json::array();
            results.push(Json());
            return responseOk(id, results);
        }
    }

    if (method == "tabs.sendMessage") {
        if (pending_.size() >= kMaxPendingMessages)
            return responseError(id, "Too many pending extension messages");
        int tabId = static_cast<int>(params.getInt("tabId", -1));
        Json targets = Json::array();
        for (const auto& context : contexts_) {
            if (context.extensionId != extensionId || context.tabId != tabId || context.kind != "content")
                continue;
            targets.push(std::move(context.contextId));
        }
        if (targets.size() == 0)
            return responseError(id, "Could not establish connection. Receiving end does not exist.");
        std::string messageId = "m" + std::to_string(++messageCounter_);
        Pending pending;
        pending.extensionId = extensionId;
        pending.contextId = contextId;
        pending.kind = "tabs";
        pending.requestId = id;
        pending.createdAt = nowMs;
        pending_[messageId] = pending;
        Json eventData = Json::object();
        eventData["message"] = params.at("message");
        eventData["messageId"] = messageId;
        eventData["sender"] = senderFor(sender);
        for (const Json& target : targets.items())
            enqueueEvent(extensionId, target.asString(), "runtime.onMessage", eventData);
        return std::string();
    }

    // ---- webRequest blocking -------------------------------------------------------
    if (method == "webRequest.addBlockingListener") {
        if (sender.kind == "content")
            return responseError(id, "webRequest listeners must be registered from an extension page");
        if (!manifest.hasPermission("webRequest") || !manifest.hasPermission("webRequestBlocking"))
            return responseError(id, "The webRequestBlocking permission is required for blocking listeners");
        Json filter = params.at("filter");
        if (!filter.isObject())
            return responseError(id, "webRequest listeners need a filter object");
        BlockingFilter rule;
        rule.urls = jsonStrings(filter.at("urls"));
        rule.types = jsonStrings(filter.at("types"));
        if (rule.urls.empty())
            return responseError(id, "webRequest listeners need at least one URL pattern");
        std::size_t existingPatterns = 0;
        for (const auto& existing : blocking_[extensionId])
            existingPatterns += existing.urls.size();
        if (blocking_[extensionId].size() >= kMaxBlockingFilters || existingPatterns + rule.urls.size() > 4096)
            return responseError(id, "Too many webRequest filters");
        for (const auto& pattern : rule.urls) {
            if (!isValidMatchPattern(pattern))
                return responseError(id, "Invalid webRequest URL pattern: " + pattern);
            // The runtime applies filters declaratively. A filter that matches every URL would
            // block all browsing because the extension listener cannot veto it here.
            if (isBroadFilterPattern(pattern))
                return responseError(id, "Blocking every URL is not allowed for declarative webRequest filters: " + pattern);
            if (!manifestCoversFilter(manifest, pattern))
                return responseError(id, "The extension does not have host permission for webRequest filter: " + pattern);
        }
        blocking_[extensionId].push_back(std::move(rule));
        return responseOk(id, Json());
    }

    if (method == "runtime._hello")
        return responseOk(id, Json());

    return responseError(id, "Unsupported chrome API: " + method);
}

void ExtensionRuntime::tabEvent(const std::string& event, int tabId, const Json& changeInfo, const Json& tab)
{
    for (const auto& context : contexts_) {
        if (context.kind != "background")
            continue;
        if (event == "tabs.onUpdated" || event == "tabs.onRemoved") {
            if (!store_.isEnabled(context.extensionId))
                continue;
            if (changeInfo.isObject()) {
                Json data = Json::object();
                data["tabId"] = tabId;
                data["changeInfo"] = changeInfo;
                data["tab"] = tab;
                enqueueEvent(context.extensionId, context.contextId, event, data);
            } else {
                Json args = Json::array();
                args.push(tabId);
                if (event == "tabs.onRemoved") {
                    Json removeInfo = Json::object();
                    removeInfo["windowId"] = tab.getInt("windowId", 1);
                    removeInfo["isWindowClosing"] = false;
                    args.push(std::move(removeInfo));
                }
                Json data = Json::object();
                data["args"] = std::move(args);
                enqueueEvent(context.extensionId, context.contextId, event, data);
            }
            continue;
        }
        if (!store_.isEnabled(context.extensionId))
            continue;
        Json args = Json::array();
        if (event == "tabs.onActivated") {
            Json info = Json::object();
            info["tabId"] = tabId;
            info["windowId"] = tab.getInt("windowId", 1);
            args.push(std::move(info));
        } else {
            args.push(tab);
        }
        Json data = Json::object();
        data["args"] = std::move(args);
        enqueueEvent(context.extensionId, context.contextId, event, data);
    }
}

void ExtensionRuntime::tabRemoved(int tabId, const Json& tab)
{
    tabEvent("tabs.onRemoved", tabId, Json(), tab);
    unregisterTab(tabId);
}

void ExtensionRuntime::actionClicked(const std::string& extensionId, const Json& tab)
{
    Json data = Json::object();
    data["tab"] = tab;
    for (const auto& context : contexts_) {
        if (context.extensionId == extensionId && context.kind == "background")
            enqueueEvent(extensionId, context.contextId, "browserAction.onClicked", data);
    }
}

void ExtensionRuntime::expirePending(long long nowMs, long long timeoutMs)
{
    std::vector<std::string> expired;
    for (const auto& pair : pending_) {
        if (nowMs - pair.second.createdAt > timeoutMs)
            expired.push_back(pair.first);
    }
    for (const auto& messageId : expired) {
        Pending pending = pending_[messageId];
        pending_.erase(messageId);
        Json message = Json::object();
        message["pendingId"] = pending.requestId;
        message["ok"] = true;
        message["result"] = Json();
        ExtensionOutbound outbound;
        outbound.extensionId = pending.extensionId;
        outbound.contextId = pending.contextId;
        outbound.js = "window.__safariExtDeliver && window.__safariExtDeliver(" + util::jsString(pending.contextId) + ",JSON.parse(" + util::jsString(message.dump(-1)) + "));";
        outbound_.push_back(std::move(outbound));
    }
}

bool ExtensionRuntime::shouldBlockUrl(const std::string& url, const std::string& pageUrl, const std::string& resourceType, std::string* blockingExtension) const
{
    (void)pageUrl;
    if (!isBlockableScheme(url))
        return false;
    for (const auto& pair : blocking_) {
        const ExtensionManifest* manifest = store_.enabledManifest(pair.first);
        if (!manifest)
            continue;
        if (!manifest->hasHostPermission(url))
            continue;
        for (const auto& filter : pair.second) {
            if (!filter.urls.empty() && !matchesAnyPattern(filter.urls, url))
                continue;
            if (!filter.types.empty()) {
                bool typeMatch = false;
                for (const auto& type : filter.types) {
                    std::string t = util::toLower(type);
                    if (t == resourceType)
                        typeMatch = true;
                    else if (resourceType == "document" && (t == "main_frame" || t == "sub_frame"))
                        typeMatch = true;
                    else if (resourceType == "fetch" && t == "xmlhttprequest")
                        typeMatch = true;
                    else if (resourceType == "script" && t == "script")
                        typeMatch = true;
                    else if (resourceType == "image" && t == "image")
                        typeMatch = true;
                }
                if (!typeMatch)
                    continue;
            }
            if (blockingExtension)
                *blockingExtension = pair.first;
            return true;
        }
    }
    return false;
}

void ExtensionRuntime::reset()
{
    contexts_.clear();
    outbound_.clear();
    pending_.clear();
    blocking_.clear();
    // storage.session is memory-only and tied to the extension host lifetime.
    for (auto& member : storage_.members())
        member.second.erase("session");
}

} // namespace browser
