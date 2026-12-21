// Builds the JavaScript and HTML that host Manifest V2 extensions on platforms
// without WKWebExtension (Linux/WebKitGTK, Windows/WinCairo, Android/WPE).
#pragma once

#include "browser/extensions.hpp"

#include <string>
#include <vector>

namespace browser {
namespace extpages {

struct Injection {
    std::string extensionId;
    std::string contextId;
    std::string runAt;
    std::string js;
};

// JS that installs the shim and boots one extension context ("content", "page" or "background").
// Used as a document-start user script for extension pages. The chrome object is available as
// the completion value / window.__safariExtChrome afterwards.
std::string bootstrapJs(const ExtensionManifest& manifest, const std::string& contextId, const std::string& contextType, int tabId, const std::string& pageUrl, const std::string& transport);

std::string contextIdForContent(int tabId, const std::string& extensionId, const std::string& runAt);

// Content scripts that must run for a page URL at the given stage ("document_start", "document_end", "document_idle").
std::vector<Injection> contentScriptInjections(const ExtensionStore& store, const std::string& pageUrl, int tabId, const std::string& runAt, const std::string& transport);

struct SchemeReply {
    bool found = false;
    std::string body;
    std::string mime;
};

// Serves safari-ext://<extensionId>/<path>. With inlineResources the HTML is self-contained
// (scripts, styles and images are inlined) for platforms without a custom scheme handler.
SchemeReply serveSchemeRequest(const ExtensionStore& store, const std::string& url, bool inlineResources, const std::string& transport, int tabId);

// manifest.json JSON as returned by chrome.runtime.getManifest().
std::string manifestJson(const ExtensionManifest& manifest);
// _locales messages as JSON object.
std::string messagesJson(const ExtensionManifest& manifest);

} // namespace extpages
} // namespace browser
