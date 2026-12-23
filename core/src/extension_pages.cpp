#include "browser/extension_pages.hpp"
#include "browser/url.hpp"
#include "browser/util.hpp"
#include "generated/scripts.inc"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>

namespace browser {
namespace extpages {

namespace {

bool pathWithinDirectory(const std::filesystem::path& root, const std::filesystem::path& file)
{
    auto rootIt = root.begin();
    auto fileIt = file.begin();
    for (; rootIt != root.end(); ++rootIt, ++fileIt) {
        if (fileIt == file.end() || *rootIt != *fileIt)
            return false;
    }
    return fileIt != file.end();
}

std::string readExtFile(const ExtensionManifest& manifest, const std::string& rel, bool* ok = nullptr)
{
    if (ok)
        *ok = false;
    std::string safe = ExtensionManifest::safeRelativePath(rel);
    if (safe.empty() || manifest.directory.empty())
        return std::string();
    std::error_code ec;
    std::filesystem::path root = std::filesystem::weakly_canonical(std::filesystem::path(manifest.directory), ec);
    if (ec)
        root = std::filesystem::path(manifest.directory).lexically_normal();
    std::filesystem::path file = std::filesystem::weakly_canonical(root / std::filesystem::path(safe), ec);
    if (ec || !pathWithinDirectory(root, file))
        return std::string(); // symbolic links and paths outside the extension are refused
    if (!std::filesystem::is_regular_file(file, ec) || ec) {
        // Fall back to the unresolved path when the canonical form is unavailable.
        if (!util::fileExists(util::pathJoin(manifest.directory, safe)))
            return std::string();
    } else {
        std::uintmax_t size = std::filesystem::file_size(file, ec);
        if (ec || size > 32ull * 1024 * 1024)
            return std::string();
    }
    std::string text;
    bool found = util::readFile(util::pathJoin(manifest.directory, safe), text);
    if (found && text.size() > 32ull * 1024 * 1024)
        return std::string();
    if (ok)
        *ok = found;
    return found ? text : std::string();
}

std::string normalizeRel(const std::string& directory, const std::string& value)
{
    std::string v = util::replaceAll(util::trim(value), "\\", "/");
    std::size_t cut = v.find_first_of("?#");
    if (cut != std::string::npos)
        v = v.substr(0, cut);
    std::vector<std::string> parts;
    if (!util::startsWith(v, "/")) {
        for (const auto& part : util::split(directory, '/')) {
            if (!part.empty() && part != ".")
                parts.push_back(part);
        }
    }
    for (const auto& part : util::split(v, '/')) {
        if (part.empty() || part == ".")
            continue;
        if (part == "..") {
            if (!parts.empty())
                parts.pop_back();
        } else {
            parts.push_back(part);
        }
    }
    return util::join(parts, "/");
}

// Resolves a resource reference inside an HTML/CSS file to an extension-relative path.
// Returns "" for external URLs (http, https, data, #, ...).
std::string localReference(const ExtensionManifest& manifest, const std::string& baseDirectory, const std::string& value)
{
    std::string v = util::trim(value);
    if (v.empty())
        return std::string();
    std::string lower = util::toLower(v);
    if (util::startsWith(lower, "http://") || util::startsWith(lower, "https://") || util::startsWith(lower, "data:") || util::startsWith(lower, "blob:") || util::startsWith(lower, "//") || v.front() == '#' || util::startsWith(lower, "mailto:") || util::startsWith(lower, "javascript:"))
        return std::string();
    if (util::startsWith(lower, "safari-ext://")) {
        std::string rest = v.substr(std::string("safari-ext://").size());
        std::size_t slash = rest.find('/');
        if (slash == std::string::npos)
            return std::string();
        return normalizeRel("", rest.substr(slash + 1));
    }
    if (util::startsWith(lower, "safari-ext:/")) {
        std::string rest = v.substr(std::string("safari-ext:/").size());
        if (!rest.empty() && rest.front() != '/')
            rest = "/" + rest;
        std::size_t slash = rest.find('/', 1);
        if (slash != std::string::npos)
            return normalizeRel("", rest.substr(slash + 1));
        return std::string();
    }
    return normalizeRel(baseDirectory, v);
}

std::size_t findTag(const std::string& lower, const std::string& tagName, std::size_t from = 0)
{
    std::string needle = "<" + tagName;
    while (true) {
        std::size_t pos = lower.find(needle, from);
        if (pos == std::string::npos)
            return pos;
        std::size_t after = pos + needle.size();
        if (after >= lower.size() || lower[after] == '>' || std::isspace(static_cast<unsigned char>(lower[after])) || lower[after] == '/')
            return pos;
        from = pos + 1;
    }
}

std::string attrValue(const std::string& tag, const std::string& name)
{
    std::string lower = util::toLower(tag);
    std::string needle = name + "=";
    std::size_t pos = 0;
    while (true) {
        pos = lower.find(needle, pos);
        if (pos == std::string::npos)
            return std::string();
        if (pos > 0) {
            char before = lower[pos - 1];
            if (!std::isspace(static_cast<unsigned char>(before)) && before != '<')
            {
                pos += needle.size();
                continue;
            }
        }
        std::size_t v = pos + needle.size();
        if (v >= tag.size())
            return std::string();
        if (tag[v] == '"' || tag[v] == '\'') {
            char quote = tag[v];
            std::size_t end = tag.find(quote, v + 1);
            if (end == std::string::npos)
                return std::string();
            return util::trim(tag.substr(v + 1, end - v - 1));
        }
        std::size_t end = v;
        while (end < tag.size() && !std::isspace(static_cast<unsigned char>(tag[end])) && tag[end] != '>')
            ++end;
        return util::trim(tag.substr(v, end - v));
    }
}

std::string inlineHtmlResources(const ExtensionManifest& manifest, const std::string& html, const std::string& htmlRel)
{
    std::string directory = util::dirName(htmlRel);
    std::string lower = util::toLower(html);
    std::string out;
    out.reserve(html.size() + 1024);
    std::size_t pos = 0;

    // Style sheets: <link rel="stylesheet" href="..."> -> <style>...</style>
    while (true) {
        std::size_t linkPos = findTag(lower, "link", pos);
        if (linkPos == std::string::npos)
            break;
        std::size_t tagEnd = lower.find('>', linkPos);
        if (tagEnd == std::string::npos)
            break;
        out += html.substr(pos, linkPos - pos);
        std::string tag = html.substr(linkPos, tagEnd - linkPos + 1);
        std::string rel = util::toLower(attrValue(tag, "rel"));
        std::string href = attrValue(tag, "href");
        bool inlined = false;
        if (rel.find("stylesheet") != std::string::npos && !href.empty()) {
            std::string r = localReference(manifest, directory, href);
            bool ok = false;
            std::string css = r.empty() ? std::string() : readExtFile(manifest, r, &ok);
            if (ok) {
                out += "<style data-from=\"" + util::htmlEscape(href) + "\">" + css + "</style>";
                inlined = true;
            }
        }
        if (!inlined)
            out += tag;
        pos = tagEnd + 1;
    }
    out += html.substr(pos);
    std::string result = out;

    // Scripts: <script src="..."></script> -> <script>...</script>
    lower = util::toLower(result);
    out.clear();
    pos = 0;
    while (true) {
        std::size_t scriptPos = findTag(lower, "script", pos);
        if (scriptPos == std::string::npos)
            break;
        std::size_t tagEnd = lower.find('>', scriptPos);
        if (tagEnd == std::string::npos)
            break;
        std::size_t closePos = lower.find("</script", tagEnd);
        if (closePos == std::string::npos)
            break;
        out += result.substr(pos, scriptPos - pos);
        std::string tag = result.substr(scriptPos, tagEnd - scriptPos + 1);
        std::string src = attrValue(tag, "src");
        bool inlined = false;
        if (!src.empty()) {
            std::string r = localReference(manifest, directory, src);
            bool ok = false;
            std::string code = r.empty() ? std::string() : readExtFile(manifest, r, &ok);
            if (ok) {
                out += "<script data-from=\"" + util::htmlEscape(src) + "\">" + code + "</script>";
                inlined = true;
            }
        }
        if (!inlined)
            out += result.substr(scriptPos, closePos - scriptPos);
        pos = closePos;
    }
    out += result.substr(pos);
    result = out;

    // Images: <img src="..."> -> data: URL
    lower = util::toLower(result);
    out.clear();
    pos = 0;
    while (true) {
        std::size_t imgPos = findTag(lower, "img", pos);
        if (imgPos == std::string::npos)
            break;
        std::size_t tagEnd = lower.find('>', imgPos);
        if (tagEnd == std::string::npos)
            break;
        out += result.substr(pos, imgPos - pos);
        std::string tag = result.substr(imgPos, tagEnd - imgPos + 1);
        std::string src = attrValue(tag, "src");
        bool inlined = false;
        if (!src.empty()) {
            std::string r = localReference(manifest, directory, src);
            bool ok = false;
            std::string bytes = r.empty() ? std::string() : readExtFile(manifest, r, &ok);
            if (ok) {
                std::string newTag = util::replaceAll(tag, src, util::dataUrl(util::mimeTypeForExtension(util::extensionOf(r)), bytes));
                out += newTag;
                inlined = true;
            }
        }
        if (!inlined)
            out += tag;
        pos = tagEnd + 1;
    }
    out += result.substr(pos);
    return out;
}

std::string injectBootstrap(const std::string& html, const std::string& bootstrap)
{
    std::string tag = "<script data-safari-ext-bootstrap=\"1\">" + bootstrap + "</script>";
    std::string lower = util::toLower(html);
    std::size_t head = findTag(lower, "head");
    if (head != std::string::npos) {
        std::size_t end = lower.find('>', head);
        if (end != std::string::npos)
            return html.substr(0, end + 1) + tag + html.substr(end + 1);
    }
    return tag + html;
}

std::string injectIntoHead(const std::string& html, const std::string& tag)
{
    std::string lower = util::toLower(html);
    std::size_t head = findTag(lower, "head");
    if (head != std::string::npos) {
        std::size_t end = lower.find('>', head);
        if (end != std::string::npos)
            return html.substr(0, end + 1) + tag + html.substr(end + 1);
    }
    return tag + html;
}

std::string cspMetaTag(const ExtensionManifest& manifest)
{
    return "<meta http-equiv=\"Content-Security-Policy\" content=\"" + util::htmlEscape(contentSecurityPolicyFor(manifest)) + "\">";
}

std::string backgroundPageHtml(const ExtensionManifest& manifest, bool inlineScripts, const std::string& bootstrap)
{
    std::string html = "<!doctype html><html><head><meta charset=\"utf-8\">";
    if (!inlineScripts)
        html += cspMetaTag(manifest);
    html += "<title>" + util::htmlEscape(manifest.name) + " (background)</title></head><body>";
    if (inlineScripts) {
        html += "<script>" + bootstrap + "</script>";
        for (const auto& script : manifest.backgroundScripts) {
            bool ok = false;
            std::string code = readExtFile(manifest, script, &ok);
            if (ok)
                html += "<script data-from=\"" + util::htmlEscape(script) + "\">" + code + "</script>";
        }
    } else {
        for (const auto& script : manifest.backgroundScripts)
            html += "<script src=\"safari-ext://" + manifest.id + "/" + util::htmlEscape(script) + "\"></script>";
    }
    html += "</body></html>";
    return html;
}

} // namespace

namespace {
// manifest.json as exposed to the extension: localized name and description are resolved.
Json resolvedManifest(const ExtensionManifest& manifest)
{
    Json raw = manifest.raw;
    if (raw.isObject()) {
        raw.set("name", manifest.name);
        if (!manifest.description.empty())
            raw.set("description", manifest.description);
    }
    return raw;
}
} // namespace

std::string contentSecurityPolicyFor(const ExtensionManifest& manifest)
{
    const std::string fallback = "script-src 'self'; object-src 'self'";
    std::string policy = util::trim(manifest.contentSecurityPolicy);
    if (policy.empty())
        return fallback;
    // Manifest V2 extension pages may not load remote code, inline scripts or eval.
    static const char* forbidden[] = { "'unsafe-inline'", "'unsafe-eval'", "wasm-unsafe-eval", "http:", "https:", "data:", "blob:", "filesystem:", "*" };
    std::string lower = util::toLower(policy);
    for (const char* token : forbidden) {
        if (lower.find(token) != std::string::npos)
            return fallback;
    }
    std::string result;
    bool hasScript = false;
    bool hasObject = false;
    for (const auto& rawDirective : util::split(policy, ';')) {
        std::string directive = util::trim(rawDirective);
        if (directive.empty())
            continue;
        std::vector<std::string> parts;
        for (const auto& part : util::split(directive, ' ')) {
            std::string trimmed = util::trim(part);
            if (!trimmed.empty())
                parts.push_back(util::toLower(trimmed));
        }
        if (parts.empty())
            continue;
        const std::string& name = parts.front();
        bool controlled = name == "script-src" || name == "object-src" || name == "default-src" || name == "worker-src";
        if (controlled) {
            bool safe = true;
            for (std::size_t i = 1; i < parts.size(); ++i) {
                if (parts[i] != "'self'" && parts[i] != "'none'")
                    safe = false;
            }
            if (!safe)
                return fallback;
        }
        if (name == "script-src")
            hasScript = true;
        if (name == "object-src")
            hasObject = true;
        if (!result.empty())
            result += "; ";
        result += util::join(parts, " ");
    }
    if (!hasScript) {
        if (!result.empty())
            result += "; ";
        result += "script-src 'self'";
    }
    if (!hasObject) {
        if (!result.empty())
            result += "; ";
        result += "object-src 'self'";
    }
    return result.empty() ? fallback : result;
}

std::string manifestJson(const ExtensionManifest& manifest)
{
    return resolvedManifest(manifest).dump(-1);
}

std::string messagesJson(const ExtensionManifest& manifest)
{
    return manifest.messages.isObject() ? manifest.messages.dump(-1) : std::string("{}");
}

std::string bootstrapJs(const ExtensionManifest& manifest, const std::string& contextId, const std::string& contextType, int tabId, const std::string& pageUrl, const std::string& transport, const std::string& token)
{
    Json boot = Json::object();
    boot["extId"] = manifest.id;
    boot["contextId"] = contextId;
    boot["token"] = token;
    boot["contextType"] = contextType;
    boot["tabId"] = tabId;
    boot["url"] = pageUrl;
    boot["transport"] = transport.empty() ? "webkit" : transport;
    boot["manifest"] = resolvedManifest(manifest);
    Json messages = Json::object();
    if (manifest.messages.isObject())
        messages = manifest.messages;
    boot["messages"] = std::move(messages);
    // Wrap the shim in a function scope so the boot factory (and the capability token it
    // receives) never sits on the page's global object.
    return "(function(){\n" + scripts::shimJs() + "\nvar __safariExtApi = __safariExtBootImpl(" + boot.dump(-1)
        + ");window.__safariExtChrome = __safariExtApi;window.chrome = window.chrome || __safariExtApi;window.browser = window.browser || __safariExtApi;\n})();";
}

std::string contextIdForContent(int tabId, const std::string& extensionId, const std::string& runAt)
{
    std::string stage = runAt == "document_start" ? "s" : (runAt == "document_end" ? "e" : "i");
    return "cs-" + std::to_string(tabId) + "-" + extensionId + "-" + stage;
}

std::vector<Injection> contentScriptInjections(const ExtensionStore& store, const std::string& pageUrl, int tabId, const std::string& runAt, const std::string& transport)
{
    std::vector<Injection> injections;
    if (!isWebUrl(pageUrl))
        return injections;
    for (const ExtensionRecord* record : store.list()) {
        if (!record->enabled)
            continue;
        const ExtensionManifest& manifest = record->manifest;
        bool hasJs = false;
        bool hasCss = false;
        std::string cssBundle;
        std::string jsBundle;
        for (const auto& cs : manifest.contentScripts) {
            if (cs.runAt != runAt)
                continue;
            if (!matchesAnyPattern(cs.matches, pageUrl))
                continue;
            if (!cs.excludeMatches.empty() && excludedByPatterns(cs.excludeMatches, pageUrl))
                continue;
            for (const auto& cssFile : cs.css) {
                bool ok = false;
                std::string css = readExtFile(manifest, cssFile, &ok);
                if (ok) {
                    hasCss = true;
                    cssBundle += "\n/* " + cssFile + " */\n" + css + "\n";
                }
            }
            for (const auto& jsFile : cs.js) {
                bool ok = false;
                std::string code = readExtFile(manifest, jsFile, &ok);
                if (ok) {
                    hasJs = true;
                    jsBundle += "\n/* " + jsFile + " */\n" + code + "\n;\n";
                }
            }
        }
        if (!hasJs && !hasCss)
            continue;
        std::string contextId = contextIdForContent(tabId, manifest.id, runAt);
        std::string token = util::randomHex(16);
        Json boot = Json::object();
        boot["extId"] = manifest.id;
        boot["contextId"] = contextId;
        boot["token"] = token;
        boot["contextType"] = "content";
        boot["tabId"] = tabId;
        boot["url"] = pageUrl;
        boot["transport"] = transport.empty() ? "webkit" : transport;
        boot["manifest"] = resolvedManifest(manifest);
        Json messages = Json::object();
        if (manifest.messages.isObject())
            messages = manifest.messages;
        boot["messages"] = std::move(messages);

        std::string js;
        js.reserve(scripts::shimJs().size() + jsBundle.size() + cssBundle.size() + 4096);
        js += "(function(){\n";
        js += scripts::shimJs();
        js += "\nvar chrome = __safariExtBootImpl(" + boot.dump(-1) + ");\nvar browser = chrome;\n";
        if (hasCss) {
            js += "(function(){var s=document.createElement('style');s.setAttribute('data-safari-ext'," + util::jsString(manifest.id) + ");s.textContent=" + util::jsString(cssBundle) + ";(document.head||document.documentElement).appendChild(s);})();\n";
        }
        if (hasJs) {
            // Give the extension its own chrome/browser names without writing them onto the page's
            // window object. Window methods are bound to the real window so DOM brand checks pass.
            js += "var __safariExtExtra = {};\n";
            js += "var __safariExtGlobal = new Proxy(window, {\n";
            js += "  get: function(t, p) {\n";
            js += "    if (p === 'chrome' || p === 'browser') return chrome;\n";
            js += "    if (p === 'window' || p === 'self' || p === 'globalThis') return __safariExtGlobal;\n";
            js += "    if (Object.prototype.hasOwnProperty.call(__safariExtExtra, p)) return __safariExtExtra[p];\n";
            js += "    var v = Reflect.get(t, p, t);\n";
            js += "    return typeof v === 'function' ? v.bind(t) : v;\n";
            js += "  },\n";
            js += "  set: function(t, p, v) {\n";
            js += "    if (p === 'chrome' || p === 'browser') return true;\n";
            js += "    if (Object.prototype.hasOwnProperty.call(t, p)) { try { return Reflect.set(t, p, v, t); } catch (e) {} }\n";
            js += "    __safariExtExtra[p] = v; return true;\n";
            js += "  },\n";
            js += "  has: function(t, p) { return Object.prototype.hasOwnProperty.call(__safariExtExtra, p) || (p in t); }\n";
            js += "});\n";
            js += "(function(self, globalThis, window, chrome, browser){\n";
            js += "try {\n" + jsBundle + "\n} catch (e) { console.error('[safari-ext] content script error in " + manifest.id + ":', e); }\n";
            js += "}).call(__safariExtGlobal, __safariExtGlobal, __safariExtGlobal, __safariExtGlobal, chrome, browser);\n";
        }
        js += "})();";
        Injection injection;
        injection.extensionId = manifest.id;
        injection.contextId = contextId;
        injection.token = std::move(token);
        injection.runAt = runAt;
        injection.js = std::move(js);
        injections.push_back(std::move(injection));
    }
    return injections;
}

SchemeReply serveSchemeRequest(const ExtensionStore& store, const std::string& url, bool inlineResources, const std::string& transport, int tabId)
{
    SchemeReply reply;
    ParsedUrl parsed = parseUrl(url);
    if (parsed.scheme != kExtensionScheme)
        return reply;
    const ExtensionManifest* manifest = store.enabledManifest(parsed.host);
    if (!manifest)
        return reply;
    std::string path = parsed.path;
    if (path.empty() || path == "/")
        path = "/";
    std::string rel = ExtensionManifest::safeRelativePath(path.substr(1));
    if (rel.empty() && path != "/") {
        reply.found = true;
        reply.mime = "text/plain";
        reply.body = "Not found";
        return reply;
    }

    if (rel == "_generated_background_page.html" || (path == "/" && manifest->hasBackground() && manifest->backgroundPage.empty())) {
        std::string bootstrap = bootstrapJs(*manifest, "bg", "background", -1, url, transport);
        reply.found = true;
        reply.mime = "text/html";
        reply.body = backgroundPageHtml(*manifest, inlineResources, bootstrap);
        return reply;
    }
    if (rel.empty()) {
        // Root of the extension: serve the background page when present, otherwise the popup.
        if (manifest->hasBackground() && manifest->backgroundPage.empty()) {
            std::string bootstrap = bootstrapJs(*manifest, "bg", "background", -1, url, transport);
            reply.found = true;
            reply.mime = "text/html";
            reply.body = backgroundPageHtml(*manifest, inlineResources, bootstrap);
            return reply;
        }
        rel = manifest->popup;
        if (rel.empty())
            return reply;
    }

    bool ok = false;
    std::string content = readExtFile(*manifest, rel, &ok);
    if (!ok)
        return reply;
    std::string extension = util::extensionOf(rel);
    reply.found = true;
    if (extension == "html" || extension == "htm") {
        reply.mime = "text/html; charset=utf-8";
        std::string bootstrap = bootstrapJs(*manifest, "page", "page", tabId, url, transport);
        if (inlineResources) {
            std::string inlined = inlineHtmlResources(*manifest, content, rel);
            reply.body = injectBootstrap(inlined, bootstrap);
        } else {
            // Raw extension pages get the effective CSP; the bootstrap arrives as a document-start
            // user script and is not subject to the page policy on the desktop engines.
            reply.body = injectIntoHead(content, cspMetaTag(*manifest));
        }
        return reply;
    }
    reply.mime = util::mimeTypeForExtension(extension);
    reply.body = std::move(content);
    return reply;
}

} // namespace extpages
} // namespace browser
