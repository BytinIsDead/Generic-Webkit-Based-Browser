// Native half of the Manifest V2 extension runtime: chrome.* API dispatch, messaging,
// storage, browser action state and webRequest blocking filters.
// The JavaScript half is resources/js/shim.js.
#pragma once

#include "browser/extensions.hpp"

#include <functional>
#include <map>
#include <string>
#include <vector>

namespace browser {

struct ExtensionOutbound {
    std::string extensionId;
    std::string contextId;
    std::string js; // evaluate in the context's page
};

struct ExtensionActionState {
    std::string title;
    std::string badgeText;
    std::string badgeColor = "#000000";
    std::string popup; // relative path override ("" = manifest default)
    std::string icon;  // relative path override
};

struct ExtensionContextInfo {
    std::string extensionId;
    std::string contextId;
    std::string kind; // content | page | background
    std::string url;
    int tabId = -1;
};

class ExtensionRuntime {
public:
    // Performs browser operations on behalf of an extension:
    //   "tabs.query"        args {queryInfo}            -> array of tab objects
    //   "tabs.get"          args {tabId}                -> tab object or null
    //   "tabs.create"       args = props                -> tab object
    //   "tabs.update"       args {tabId, props}         -> tab object
    //   "tabs.remove"       args {tabId}                -> null
    //   "tabs.reload"       args {tabId}                -> null
    //   "tabs.executeScript" args {tabId, code, runAt}  -> null
    //   "tabs.insertCSS"    args {tabId, code}          -> null
    //   "windows.create"    args = props                -> tab object
    using HostCall = std::function<Json(const std::string& operation, const Json& args, const std::string& extensionId)>;

    ExtensionRuntime(ExtensionStore& store, std::string stateFile = std::string());
    void setHostCall(HostCall call);

    // Contexts. registerContext returns the capability token required by handleRequestWithToken;
    // callers may pass their own token (for example the token embedded in a content script).
    std::string registerContext(const std::string& extensionId, const std::string& contextId, int tabId, const std::string& kind, const std::string& url, const std::string& token = std::string());
    std::string contextToken(const std::string& extensionId, const std::string& contextId) const;
    void unregisterContext(const std::string& extensionId, const std::string& contextId);
    void unregisterTab(int tabId);
    bool isRegistered(const std::string& extensionId, const std::string& contextId) const;
    std::vector<ExtensionContextInfo> contextsForTab(int tabId, const std::string& kind = std::string()) const;

    // JavaScript -> native. Returns the JSON response, or "" when the response will be
    // delivered later through takeOutbound() (runtime.sendMessage / tabs.sendMessage).
    // handleRequest is for trusted native callers; handleRequestWithToken verifies the
    // per-context capability token sent by the page-side shim.
    std::string handleRequest(const std::string& extensionId, const std::string& contextId, const std::string& requestJson, long long nowMs = 0);
    std::string handleRequestWithToken(const std::string& extensionId, const std::string& contextId, const std::string& token, const std::string& requestJson, long long nowMs = 0);
    std::vector<ExtensionOutbound> takeOutbound();

    // Host events relayed to extension contexts.
    void tabEvent(const std::string& event, int tabId, const Json& changeInfo, const Json& tab);
    void tabRemoved(int tabId, const Json& tab);
    void actionClicked(const std::string& extensionId, const Json& tab);
    void expirePending(long long nowMs, long long timeoutMs = 5000);

    const ExtensionActionState& actionState(const std::string& extensionId) const;
    Json getStorage(const std::string& extensionId, const std::string& area) const;

    // Main-frame webRequest blocking filters registered through chrome.webRequest.onBeforeRequest.
    bool shouldBlockUrl(const std::string& url, const std::string& pageUrl, const std::string& resourceType = "document", std::string* blockingExtension = nullptr) const;

    void save() const;
    // Drops all contexts, queued messages and blocking filters (storage and action state are kept).
    void reset();
    std::size_t pendingCount() const { return pending_.size(); }

private:
    struct Context {
        std::string extensionId;
        std::string contextId;
        std::string kind;
        std::string url;
        std::string token; // unguessable capability token
        int tabId = -1;
    };
    struct Pending {
        std::string extensionId;
        std::string contextId; // requester
        std::string kind;      // "runtime" or "tabs" (which kind of context may answer)
        int requestId = 0;
        long long createdAt = 0;
    };
    struct BlockingFilter {
        std::vector<std::string> urls;
        std::vector<std::string> types;
    };

    std::string handleRequestInternal(const std::string& extensionId, const std::string& contextId, const std::string& requestJson, long long nowMs);
    void loadState();
    void enqueueEvent(const std::string& extensionId, const std::string& contextId, const std::string& event, const Json& data);
    void enqueueEventToExtension(const std::string& extensionId, const std::string& event, const Json& data, const std::string& exceptContextId = std::string());
    Json senderFor(const Context& context) const;
    Json filterTabs(const Json& tabs, const Json& queryInfo) const;
    Json storageGetArea(const std::string& extensionId, const std::string& area, const Json& keys) const;

    ExtensionStore& store_;
    std::string stateFile_;
    HostCall hostCall_;

    std::vector<Context> contexts_;
    std::vector<ExtensionOutbound> outbound_;
    std::map<std::string, Pending> pending_;
    long long messageCounter_ = 0;

    Json storage_ = Json::object();               // extId -> {local:{}, sync:{}}
    std::map<std::string, ExtensionActionState> actions_;
    std::map<std::string, std::string> installedVersions_;
    std::map<std::string, std::vector<BlockingFilter>> blocking_;
};

} // namespace browser
