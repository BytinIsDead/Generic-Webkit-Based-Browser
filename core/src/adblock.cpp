#include "browser/adblock.hpp"
#include "browser/json.hpp"
#include "browser/settings.hpp"
#include "browser/util.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <functional>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace browser {

namespace {

// Bump when the compiled output changes so cached filter lists are rebuilt.
constexpr const char* kAdblockCompilerVersion = "gwb-adblock-5";
constexpr std::size_t kMaxUrlFilterLength = 900;
constexpr std::size_t kMaxSelectorLength = 1024;

bool isAsciiAlphaNum(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

bool isValidDomain(const std::string& domain)
{
    if (domain.empty() || domain.size() > 253)
        return false;
    if (domain.front() == '.' || domain.back() == '.')
        return false;
    if (domain.find("..") != std::string::npos)
        return false;
    bool hasLabel = false;
    for (char c : domain) {
        if (c == '.') {
            if (!hasLabel)
                return false;
            hasLabel = false;
            continue;
        }
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'))
            return false;
        hasLabel = true;
    }
    return hasLabel;
}

// Domain pattern as written in a filter list: plain domain, or labels containing '*' (uBO
// entity syntax such as "example.*", or a leading "*."). Stored lowercase.
bool isValidDomainPattern(const std::string& pattern)
{
    if (pattern.empty() || pattern.size() > 253)
        return false;
    if (pattern.front() == '.' || pattern.back() == '.')
        return false;
    if (pattern.find("..") != std::string::npos)
        return false;
    if (pattern.find('*') == std::string::npos)
        return isValidDomain(pattern);
    bool hasLabel = false;
    bool hasNonWildcard = false;
    for (char c : pattern) {
        if (c == '.') {
            if (!hasLabel)
                return false;
            hasLabel = false;
            continue;
        }
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '*'))
            return false;
        if (c != '*')
            hasNonWildcard = true;
        hasLabel = true;
    }
    return hasLabel && hasNonWildcard;
}

// ABP separator (^): any character that is not a letter, digit, "_", "-", "." or "%".
constexpr const char* kSeparatorRegex = "[^a-zA-Z0-9_.%-]";

// Converts one ABP/uBO network pattern to a WebKit url-filter regex. Returns "" when the pattern
// is unsupported (regex filters, alternation, non-ASCII, empty).
std::string convertNetworkPattern(const std::string& rawPattern)
{
    if (rawPattern.empty())
        return std::string();
    if (rawPattern[0] == '/')
        return std::string(); // /regex/ filters cannot be expressed safely

    std::string pattern = rawPattern;
    bool hostAnchor = false;
    bool startAnchor = false;
    bool endAnchor = false;

    if (pattern.rfind("||", 0) == 0) {
        hostAnchor = true;
        startAnchor = true;
        pattern.erase(0, 2);
    } else if (pattern[0] == '|') {
        startAnchor = true;
        pattern.erase(0, 1);
    }
    if (!pattern.empty() && pattern.back() == '|') {
        endAnchor = true;
        pattern.pop_back();
    }
    if (pattern.empty())
        return std::string();

    std::string out;
    if (hostAnchor)
        out = "^[a-z][a-z0-9+.-]*://([^/]*\\.)?";
    else if (startAnchor)
        out = "^";

    std::size_t literalCount = 0;
    for (char c : pattern) {
        unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x21 || u > 0x7e)
            return std::string(); // non-ASCII, spaces and control characters are not supported
        if (c == '*') {
            out += ".*";
        } else if (c == '^') {
            out += kSeparatorRegex;
        } else if (c == '|') {
            return std::string(); // WebKit has no alternation; only | anchors are supported
        } else {
            if (std::strchr("+.?()[]{}^$\\", c))
                out.push_back('\\');
            out.push_back(c);
            ++literalCount;
        }
    }
    if (literalCount == 0)
        return std::string(); // would match everything
    if (endAnchor)
        out += "$";
    if (out.size() > kMaxUrlFilterLength)
        return std::string();
    return out;
}

bool parseDomainList(const std::string& value, char separator, std::vector<std::string>& include, std::vector<std::string>& exclude)
{
    for (const std::string& rawPart : util::split(value, separator)) {
        std::string part = util::trim(rawPart);
        if (part.empty())
            continue;
        bool negative = false;
        if (part[0] == '~') {
            negative = true;
            part.erase(0, 1);
        }
        part = util::toLower(part);
        if (part.rfind("*.", 0) == 0)
            part.erase(0, 2);
        while (!part.empty() && part.back() == '.')
            part.pop_back();
        if (!isValidDomainPattern(part))
            return false;
        std::vector<std::string>& target = negative ? exclude : include;
        if (std::find(target.begin(), target.end(), part) == target.end())
            target.push_back(part);
    }
    return true;
}

bool domainsArePlain(const std::vector<std::string>& domains)
{
    for (const auto& d : domains) {
        if (d.find('*') != std::string::npos || !isValidDomain(d))
            return false;
    }
    return true;
}

std::string webkitDomain(const std::string& domain)
{
    return "*" + domain;
}

bool domainCovers(const std::string& entry, const std::string& host)
{
    if (entry.empty() || host.size() < entry.size())
        return false;
    if (host == entry)
        return true;
    return host.size() > entry.size() && host.compare(host.size() - entry.size(), entry.size(), entry) == 0
        && host[host.size() - entry.size() - 1] == '.';
}

bool addUniqueString(std::vector<std::string>& list, const std::string& value)
{
    if (std::find(list.begin(), list.end(), value) != list.end())
        return false;
    list.push_back(value);
    return true;
}

// Returns the host (or, with allowWildcard, the domain pattern such as "example.*") of a
// pure host-anchored pattern ("||example.com^", "||example.com").
std::string pureHostFromPattern(const std::string& pattern, bool allowWildcard = false)
{
    if (pattern.rfind("||", 0) != 0)
        return std::string();
    std::string host = pattern.substr(2);
    if (!host.empty() && (host.back() == '^' || host.back() == '|'))
        host.pop_back();
    if (host.empty() || host.find_first_of("/?:${}[]\\") != std::string::npos)
        return std::string();
    host = util::toLower(host);
    if (allowWildcard && host.find('*') != std::string::npos)
        return isValidDomainPattern(host) ? host : std::string();
    if (host.find('*') != std::string::npos)
        return std::string();
    return isValidDomain(host) ? host : std::string();
}

bool isCssIdentStart(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

bool isCssIdentChar(unsigned char c)
{
    return isCssIdentStart(c) || (c >= '0' && c <= '9') || c == '-';
}

bool parseCssIdent(const std::string& text, std::size_t& pos)
{
    if (pos >= text.size() || !isCssIdentStart(static_cast<unsigned char>(text[pos])))
        return false;
    ++pos;
    while (pos < text.size() && isCssIdentChar(static_cast<unsigned char>(text[pos])))
        ++pos;
    return true;
}

// True for a plain CSS selector made of type/universal selectors, classes, ids and attribute
// selectors joined by combinators. Pseudo-classes, escapes, selector lists, namespaces and
// malformed selectors return false so they are emitted as one rule each and cannot drop a
// neighboring selector from a native batch.
bool isPlainBatchableSelector(const std::string& selector)
{
    const std::size_t n = selector.size();
    std::size_t pos = 0;
    if (n == 0)
        return false;
    auto skipSpaces = [&]() {
        while (pos < n && selector[pos] == ' ')
            ++pos;
    };
    auto parseCompound = [&]() -> bool {
        bool consumed = false;
        if (pos < n && selector[pos] == '*') {
            ++pos;
            consumed = true;
        } else if (pos < n && isCssIdentStart(static_cast<unsigned char>(selector[pos]))) {
            parseCssIdent(selector, pos);
            consumed = true;
        }
        while (pos < n) {
            char c = selector[pos];
            if (c == '.' || c == '#') {
                ++pos;
                if (!parseCssIdent(selector, pos))
                    return false;
                consumed = true;
            } else if (c == '[') {
                ++pos;
                skipSpaces();
                if (!parseCssIdent(selector, pos))
                    return false;
                skipSpaces();
                if (pos < n && selector[pos] == ']') {
                    ++pos;
                    consumed = true;
                    continue;
                }
                if (pos >= n)
                    return false;
                char op = selector[pos];
                if (op == '=') {
                    ++pos;
                } else if (op == '~' || op == '|' || op == '^' || op == '$' || op == '*') {
                    if (pos + 1 >= n || selector[pos + 1] != '=')
                        return false;
                    pos += 2;
                } else {
                    return false;
                }
                skipSpaces();
                if (pos >= n)
                    return false;
                if (selector[pos] == '"' || selector[pos] == '\'') {
                    char quote = selector[pos++];
                    std::size_t valueStart = pos;
                    while (pos < n && selector[pos] != quote) {
                        unsigned char vc = static_cast<unsigned char>(selector[pos]);
                        if (vc < 0x20 || vc >= 0x7f || vc == '\\')
                            return false;
                        ++pos;
                    }
                    if (pos >= n || pos == valueStart)
                        return false;
                    ++pos;
                } else if (!parseCssIdent(selector, pos)) {
                    return false;
                }
                skipSpaces();
                if (pos >= n || selector[pos] != ']')
                    return false;
                ++pos;
                consumed = true;
            } else {
                break;
            }
        }
        return consumed;
    };

    if (!parseCompound())
        return false;
    for (;;) {
        std::size_t beforeSpace = pos;
        skipSpaces();
        if (pos >= n)
            return true;
        char c = selector[pos];
        if (c == '>' || c == '+' || c == '~') {
            ++pos;
            skipSpaces();
        } else if (pos == beforeSpace) {
            return false;
        }
        if (!parseCompound())
            return false;
    }
}

// ---- scriptlet parsing -----------------------------------------------------------------------

std::string canonicalScriptletName(const std::string& rawName)
{
    std::string name = util::toLower(util::trim(rawName));
    if (name.rfind("ubo-", 0) == 0)
        name.erase(0, 4);
    if (name.size() > 3 && name.compare(name.size() - 3, 3, ".js") == 0)
        name.resize(name.size() - 3);
    static const std::pair<const char*, const char*> aliases[] = {
        { "set", "set-constant" },
        { "set-constant", "set-constant" },
        { "aopr", "abort-on-property-read" },
        { "abort-on-property-read", "abort-on-property-read" },
        { "aopw", "abort-on-property-write" },
        { "abort-on-property-write", "abort-on-property-write" },
        { "acs", "abort-current-script" },
        { "acis", "abort-current-script" },
        { "abort-current-script", "abort-current-script" },
        { "abort-current-inline-script", "abort-current-script" },
        { "set-local-storage-item", "set-local-storage-item" },
        { "set-session-storage-item", "set-session-storage-item" },
        { "remove-cookie", "remove-cookie" },
        { "cookie-remover", "remove-cookie" },
        { "set-cookie", "set-cookie" },
        { "json-prune", "json-prune" },
        { "json-prune-fetch-response", "json-prune-fetch-response" },
        { "no-fetch-if", "prevent-fetch" },
        { "prevent-fetch", "prevent-fetch" },
        { "no-xhr-if", "prevent-xhr" },
        { "prevent-xhr", "prevent-xhr" },
        { "nostif", "prevent-setTimeout" },
        { "no-setTimeout-if", "prevent-setTimeout" },
        { "setTimeout-defuser", "prevent-setTimeout" },
        { "prevent-setTimeout", "prevent-setTimeout" },
        { "nosiif", "prevent-setInterval" },
        { "no-setInterval-if", "prevent-setInterval" },
        { "setInterval-defuser", "prevent-setInterval" },
        { "prevent-setInterval", "prevent-setInterval" },
        { "nano-stb", "adjust-setTimeout" },
        { "nano-setTimeout-booster", "adjust-setTimeout" },
        { "adjust-setTimeout", "adjust-setTimeout" },
        { "nano-sib", "adjust-setInterval" },
        { "nano-setInterval-booster", "adjust-setInterval" },
        { "adjust-setInterval", "adjust-setInterval" },
        { "norafif", "prevent-requestAnimationFrame" },
        { "no-requestAnimationFrame-if", "prevent-requestAnimationFrame" },
        { "prevent-requestAnimationFrame", "prevent-requestAnimationFrame" },
        { "aeld", "prevent-addEventListener" },
        { "addEventListener-defuser", "prevent-addEventListener" },
        { "prevent-addEventListener", "prevent-addEventListener" },
        { "nowoif", "prevent-window-open" },
        { "no-window-open-if", "prevent-window-open" },
        { "window.open-defuser", "prevent-window-open" },
        { "prevent-window-open", "prevent-window-open" },
        { "noeval-if", "prevent-eval-if" },
        { "prevent-eval-if", "prevent-eval-if" },
        { "noeval", "noeval" },
        { "nowebrtc", "nowebrtc" },
        { "ra", "remove-attr" },
        { "remove-attr", "remove-attr" },
        { "rc", "remove-class" },
        { "remove-class", "remove-class" },
        { "set-attr", "set-attr" },
        { "rmnt", "remove-node-text" },
        { "remove-node-text", "remove-node-text" },
        { "rpnt", "replace-node-text" },
        { "replace-node-text", "replace-node-text" },
        { "disable-newtab-links", "disable-newtab-links" },
    };
    for (const auto& alias : aliases) {
        if (name == alias.first)
            return alias.second;
    }
    return std::string();
}

std::string unquoteScriptletArg(const std::string& raw)
{
    std::string value = util::trim(raw);
    if (value.size() >= 2) {
        char quote = value.front();
        if ((quote == '\'' || quote == '"') && value.back() == quote) {
            std::string inner = value.substr(1, value.size() - 2);
            std::string out;
            out.reserve(inner.size());
            for (std::size_t i = 0; i < inner.size(); ++i) {
                if (inner[i] == '\\' && i + 1 < inner.size()) {
                    out.push_back(inner[++i]);
                } else {
                    out.push_back(inner[i]);
                }
            }
            return out;
        }
    }
    return value;
}

// Splits scriptlet arguments on commas that are outside quotes and /regex/ literals. Empty
// tokens are kept because uBO uses them as placeholders ("##+js(nostif, , 101-250)").
bool splitScriptletArgs(const std::string& text, std::vector<std::string>& out)
{
    out.clear();
    std::string current;
    char quote = 0;
    bool regex = false;
    bool regexClosed = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        char c = text[i];
        if (quote) {
            current.push_back(c);
            if (c == '\\' && i + 1 < text.size())
                current.push_back(text[++i]);
            else if (c == quote)
                quote = 0;
            continue;
        }
        if (regex) {
            current.push_back(c);
            if (c == '\\' && i + 1 < text.size()) {
                current.push_back(text[++i]);
            } else if (c == '/') {
                regex = false;
                regexClosed = true;
            }
            continue;
        }
        if (c == ',') {
            out.push_back(unquoteScriptletArg(current));
            current.clear();
            regexClosed = false;
            continue;
        }
        if ((c == '\'' || c == '"') && util::trim(current).empty()) {
            quote = c;
            current.push_back(c);
            continue;
        }
        if (c == '/' && util::trim(current).empty()) {
            regex = true;
            regexClosed = false;
            current.push_back(c);
            continue;
        }
        if (regexClosed && std::isalpha(static_cast<unsigned char>(c))) {
            current.push_back(c); // regex flags
            continue;
        }
        if (regexClosed && c != ' ' && c != ',') {
            // Not a regex after all (for example a path "/ads/"). Keep parsing normally.
            regexClosed = false;
        }
        current.push_back(c);
    }
    if (!util::trim(current).empty() || !out.empty())
        out.push_back(unquoteScriptletArg(current));
    if (out.empty() && !util::trim(text).empty())
        return false;
    return true;
}

std::string scriptletKey(const std::string& name, const std::vector<std::string>& args)
{
    std::string key = name;
    for (const auto& arg : args) {
        key += '\x1f';
        key += arg;
    }
    return key;
}

// ---- network options -------------------------------------------------------------------------

struct NetworkOptions {
    std::vector<std::string> includeDomains; // lowercased patterns from domain=/from=
    std::vector<std::string> excludeDomains;
    std::vector<std::string> positiveTypes; // WebKit resource-type names
    std::vector<std::string> negativeTypes;
    std::vector<std::string> loadTypes;
    bool important = false;
    bool matchCase = false;
    bool badfilter = false;
    bool elemHide = false;
    bool genericHide = false;
    bool specificHide = false;
    bool genericBlock = false;
    bool hasDocumentType = false;
    bool nativeUnsupported = false;
};

bool mapResourceType(const std::string& name, std::vector<std::string>& types)
{
    const char* type = nullptr;
    if (name == "script")
        type = "script";
    else if (name == "image" || name == "imageset")
        type = "image";
    else if (name == "stylesheet" || name == "css")
        type = "style-sheet";
    else if (name == "font")
        type = "font";
    else if (name == "media")
        type = "media";
    else if (name == "object" || name == "object-subrequest")
        type = "other";
    else if (name == "xmlhttprequest" || name == "xhr")
        type = "fetch";
    else if (name == "websocket")
        type = "websocket";
    else if (name == "ping" || name == "beacon")
        type = "ping";
    else if (name == "other")
        type = "other";
    else if (name == "subdocument" || name == "frame")
        type = "child-document";
    else if (name == "document" || name == "doc")
        type = "top-document";
    else if (name == "popup" || name == "popunder")
        type = "popup";
    else
        return false;
    if (std::find(types.begin(), types.end(), std::string(type)) == types.end())
        types.push_back(type);
    return true;
}

bool parseNetworkOptions(const std::string& optionsText, NetworkOptions& options)
{
    if (optionsText.empty())
        return true;
    for (const std::string& raw : util::split(optionsText, ',')) {
        std::string opt = util::trim(raw);
        if (opt.empty())
            continue;
        std::string lower = util::toLower(opt);
        std::string name = lower;
        std::string value;
        std::size_t eq = lower.find('=');
        if (eq != std::string::npos) {
            name = lower.substr(0, eq);
            value = opt.substr(eq + 1);
        }
        if (name == "domain" || name == "from") {
            if (!parseDomainList(util::toLower(value), '|', options.includeDomains, options.excludeDomains))
                return false;
            continue;
        }
        if (name == "to" || name == "denyallow") {
            options.nativeUnsupported = true;
            continue;
        }
        if (name == "redirect" || name == "redirect-rule" || name == "rewrite" || name == "csp" || name == "removeparam"
            || name == "removeheader" || name == "permissions" || name == "urlskip" || name == "header" || name == "replace") {
            options.nativeUnsupported = true;
            continue;
        }
        if (name == "method" && eq != std::string::npos) {
            options.nativeUnsupported = true;
            continue;
        }
        if (lower == "empty" || lower == "mp4" || lower == "ipaddress" || lower == "strict1p" || lower == "strict-first-party"
            || lower == "strict3p" || lower == "strict-third-party" || lower == "cname" || lower == "webrtc"
            || lower == "inline-script" || lower == "inline-font") {
            options.nativeUnsupported = true;
            continue;
        }
        if (lower == "third-party" || lower == "3p") {
            addUniqueString(options.loadTypes, "third-party");
            continue;
        }
        if (lower == "first-party" || lower == "1p" || lower == "~third-party") {
            addUniqueString(options.loadTypes, "first-party");
            continue;
        }
        if (lower == "~first-party") {
            addUniqueString(options.loadTypes, "third-party");
            continue;
        }
        if (lower == "important") {
            options.important = true;
            continue;
        }
        if (lower == "match-case") {
            options.matchCase = true;
            continue;
        }
        if (lower == "badfilter") {
            options.badfilter = true;
            continue;
        }
        if (lower == "elemhide" || lower == "ehide") {
            options.elemHide = true;
            continue;
        }
        if (lower == "generichide" || lower == "ghide") {
            options.genericHide = true;
            continue;
        }
        if (lower == "specifichide" || lower == "shide") {
            options.specificHide = true;
            continue;
        }
        if (lower == "genericblock") {
            options.genericBlock = true;
            continue;
        }
        if (lower == "all") {
            continue; // no resource-type restriction
        }
        bool negative = false;
        std::string typeName = lower;
        if (!typeName.empty() && typeName[0] == '~') {
            negative = true;
            typeName.erase(0, 1);
        }
        std::vector<std::string> mapped;
        if (!mapResourceType(typeName, mapped))
            return false; // unknown option: skip the rule instead of making it broader
        if (typeName == "document" || typeName == "doc")
            options.hasDocumentType = !negative;
        for (const auto& t : mapped) {
            if (negative)
                addUniqueString(options.negativeTypes, t);
            else
                addUniqueString(options.positiveTypes, t);
        }
    }
    if (options.loadTypes.size() > 1)
        options.loadTypes.clear(); // both first-party and third-party = any
    return true;
}

std::string canonicalNetworkKey(bool exception, const std::string& pattern, const std::string& optionsText)
{
    std::vector<std::string> parts;
    for (const std::string& raw : util::split(optionsText, ',')) {
        std::string opt = util::toLower(util::trim(raw));
        if (opt.empty() || opt == "badfilter")
            continue;
        parts.push_back(opt);
    }
    std::sort(parts.begin(), parts.end());
    std::string key = exception ? "@@" : "";
    key += pattern;
    key += "$";
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i)
            key += ',';
        key += parts[i];
    }
    return key;
}

// ---- cosmetic filter parsing -----------------------------------------------------------------

enum class CosmeticKind { Css, Procedural, Style, Html, Scriptlet };

struct CosmeticEntry {
    bool exception = false;
    CosmeticKind kind = CosmeticKind::Css;
    std::vector<std::string> include;
    std::vector<std::string> exclude;
    std::string raw;      // selector text as written (after the marker); used by #@# exceptions
    std::string selector; // CSS selector / procedural selector / HTML selector (no leading ^)
    std::string css;      // style declarations for style filters
    std::string scriptlet; // canonical scriptlet name
    std::vector<std::string> args;

    bool generic() const { return include.empty(); }
};

bool hasProceduralToken(const std::string& selector)
{
    static const char* tokens[] = {
        ":has-text(", ":matches-css(", ":matches-css-before(", ":matches-css-after(", ":matches-attr(",
        ":matches-path(", ":matches-prop(", ":matches-media(", ":upward(", ":xpath(", ":nth-ancestor(",
        ":min-text-length(", ":watch-attr(", ":remove(", ":others(", ":if(", ":if-not(", ":spath(",
        ":shadow(", ":remove-attr(", ":remove-class(", ":-abp-", ":contains("
    };
    for (const char* token : tokens) {
        if (selector.find(token) != std::string::npos)
            return true;
    }
    return false;
}

bool selectorHasBraces(const std::string& selector)
{
    return selector.find('{') != std::string::npos || selector.find('}') != std::string::npos
        || selector.find('\n') != std::string::npos || selector.find('\r') != std::string::npos;
}

std::string translateAbpSelector(const std::string& selector)
{
    std::string out = selector;
    auto replaceAll = [&out](const std::string& from, const std::string& to) {
        std::size_t pos = 0;
        while ((pos = out.find(from, pos)) != std::string::npos) {
            out.replace(pos, from.size(), to);
            pos += to.size();
        }
    };
    replaceAll(":-abp-has(", ":has(");
    replaceAll(":-abp-contains(", ":has-text(");
    replaceAll(":-abp-properties(", ":matches-css(");
    return out;
}

bool findCosmeticMarker(const std::string& line, std::size_t& markerPos, std::string& marker)
{
    static const char* markers[] = { "##+js(", "#@#+js(", "#@?#", "#@$#", "#@%#", "##^", "#@#", "#?#", "#$#", "#%#", "##" };
    bool found = false;
    std::size_t bestPos = std::string::npos;
    std::string best;
    for (const char* candidate : markers) {
        std::size_t pos = line.find(candidate);
        if (pos == std::string::npos)
            continue;
        if (!found || pos < bestPos || (pos == bestPos && std::strlen(candidate) > best.size())) {
            found = true;
            bestPos = pos;
            best = candidate;
        }
    }
    if (!found)
        return false;
    markerPos = bestPos;
    marker = best;
    return true;
}

// Returns false when the line is not a cosmetic filter. Sets unsupported when a marker was found
// but the filter cannot be used (skipped is counted by the caller).
bool parseCosmeticLine(const std::string& line, std::size_t markerPos, const std::string& marker, CosmeticEntry& entry, bool& unsupported)
{
    unsupported = false;
    std::string domainPart = util::toLower(util::trim(line.substr(0, markerPos)));
    std::string rest = line.substr(markerPos + marker.size());
    bool exception = marker.rfind("#@", 0) == 0;

    auto parseDomains = [&entry, &domainPart]() -> bool {
        if (domainPart.empty())
            return true;
        return parseDomainList(domainPart, ',', entry.include, entry.exclude);
    };

    if (marker == "##+js(" || marker == "#@#+js(") {
        std::string argsText = util::trim(rest);
        if (!argsText.empty() && argsText.back() == ')')
            argsText.pop_back();
        std::vector<std::string> tokens;
        if (!splitScriptletArgs(argsText, tokens) || tokens.empty()) {
            unsupported = true;
            return true;
        }
        std::string canonical = canonicalScriptletName(tokens[0]);
        if (canonical.empty()) {
            unsupported = true; // unknown, trusted-* or unsupported scriptlet
            return true;
        }
        entry.exception = exception;
        entry.kind = CosmeticKind::Scriptlet;
        entry.scriptlet = canonical;
        entry.args.assign(tokens.begin() + 1, tokens.end());
        entry.raw = util::trim(rest);
        if (!parseDomains()) {
            unsupported = true;
            return true;
        }
        if (!exception && entry.include.empty()) {
            unsupported = true; // uBO ignores generic scriptlet filters
            return true;
        }
        return true;
    }

    if (marker == "#%#" || marker == "#@%#") {
        std::string content = util::trim(rest);
        const std::string prefix = "//scriptlet(";
        if (content.empty() || content.rfind(prefix, 0) != 0 || content.back() != ')') {
            unsupported = true;
            return true;
        }
        std::string argsText = content.substr(prefix.size(), content.size() - prefix.size() - 1);
        std::vector<std::string> tokens;
        if (!splitScriptletArgs(argsText, tokens) || tokens.empty()) {
            unsupported = true;
            return true;
        }
        std::string canonical = canonicalScriptletName(tokens[0]);
        if (canonical.empty()) {
            unsupported = true;
            return true;
        }
        entry.exception = exception;
        entry.kind = CosmeticKind::Scriptlet;
        entry.scriptlet = canonical;
        entry.args.assign(tokens.begin() + 1, tokens.end());
        entry.raw = content;
        if (!parseDomains()) {
            unsupported = true;
            return true;
        }
        if (!exception && entry.include.empty()) {
            unsupported = true;
            return true;
        }
        return true;
    }

    if (marker == "##^" || (marker == "#@#" && !rest.empty() && rest[0] == '^')) {
        std::string selector = util::trim(marker == "##^" ? rest : rest.substr(1));
        if (selector.empty() || selector.size() > kMaxSelectorLength || selector == "#" || selectorHasBraces(selector)) {
            unsupported = true;
            return true;
        }
        entry.exception = exception;
        entry.kind = CosmeticKind::Html;
        entry.selector = selector;
        entry.raw = "^" + selector;
        if (!parseDomains()) {
            unsupported = true;
            return true;
        }
        return true;
    }

    if (marker == "#?#" || marker == "#@?#") {
        std::string raw = util::trim(rest);
        if (raw.empty() || raw.size() > kMaxSelectorLength || raw == "#" || selectorHasBraces(raw)) {
            unsupported = true;
            return true;
        }
        std::string selector = translateAbpSelector(raw);
        if (selector.find(":-abp-") != std::string::npos) {
            unsupported = true;
            return true;
        }
        entry.exception = exception;
        entry.raw = raw;
        if (hasProceduralToken(selector)) {
            entry.kind = CosmeticKind::Procedural;
            entry.selector = selector;
        } else {
            entry.kind = CosmeticKind::Css;
            entry.selector = selector;
        }
        if (!parseDomains()) {
            unsupported = true;
            return true;
        }
        return true;
    }

    if (marker == "#$#" || marker == "#@$#") {
        std::string raw = util::trim(rest);
        entry.exception = exception;
        entry.raw = raw;
        if (raw.empty() || raw.size() > kMaxSelectorLength) {
            unsupported = true;
            return true;
        }
        if (exception) {
            entry.kind = CosmeticKind::Css;
            entry.selector = raw;
            if (!parseDomains()) {
                unsupported = true;
                return true;
            }
            return true;
        }
        std::size_t brace = raw.find('{');
        if (brace == std::string::npos || raw.back() != '}') {
            unsupported = true;
            return true;
        }
        std::string selector = util::trim(raw.substr(0, brace));
        std::string css = util::trim(raw.substr(brace + 1, raw.size() - brace - 2));
        if (selector.empty() || selector == "#" || css.empty() || css.find('{') != std::string::npos || css.find('}') != std::string::npos) {
            unsupported = true;
            return true;
        }
        if (hasProceduralToken(selector)) {
            entry.kind = CosmeticKind::Procedural;
            entry.selector = selector + ":style(" + css + ")";
        } else {
            entry.kind = CosmeticKind::Style;
            entry.selector = selector;
            entry.css = css;
        }
        if (!parseDomains()) {
            unsupported = true;
            return true;
        }
        return true;
    }

    // "##" and "#@#"
    std::string raw = util::trim(rest);
    if (raw.empty() || raw.size() > kMaxSelectorLength || raw == "#") {
        unsupported = true;
        return true;
    }
    entry.exception = exception;
    entry.raw = raw;

    // :style(...) pseudo-operator (style filter written as a cosmetic filter).
    std::size_t stylePos = raw.rfind(":style(");
    if (!exception && stylePos != std::string::npos && raw.back() == ')') {
        std::string base = util::trim(raw.substr(0, stylePos));
        std::string css = util::trim(raw.substr(stylePos + 7, raw.size() - stylePos - 8));
        if (base.empty() || base == "#" || css.empty() || selectorHasBraces(base) || css.find('{') != std::string::npos
            || css.find('}') != std::string::npos) {
            unsupported = true;
            return true;
        }
        if (hasProceduralToken(base)) {
            entry.kind = CosmeticKind::Procedural;
            entry.selector = raw;
        } else {
            entry.kind = CosmeticKind::Style;
            entry.selector = base;
            entry.css = css;
        }
        if (!parseDomains()) {
            unsupported = true;
            return true;
        }
        return true;
    }

    if (selectorHasBraces(raw) || raw[0] == '+' || raw[0] == '^') {
        unsupported = true;
        return true;
    }
    if (exception) {
        // Cosmetic exception (#@#selector): disables matching cosmetic rules on its domains.
        entry.kind = CosmeticKind::Css;
        entry.selector = raw;
        if (!parseDomains()) {
            unsupported = true;
            return true;
        }
        return true;
    }
    if (hasProceduralToken(raw)) {
        entry.kind = CosmeticKind::Procedural;
        entry.selector = raw;
    } else {
        entry.kind = CosmeticKind::Css;
        entry.selector = raw;
    }
    if (!parseDomains()) {
        unsupported = true;
        return true;
    }
    return true;
}

// ---- native content-blocker accumulation -----------------------------------------------------

struct CompiledRule {
    std::string action; // block | ignore-previous-rules | css-display-none
    std::string selector;
    std::string urlFilter;
    bool urlFilterCaseSensitive = false;
    std::vector<std::string> ifDomains;
    std::vector<std::string> unlessDomains;
    std::vector<std::string> ifTopURL;
    std::vector<std::string> unlessTopURL;
    std::vector<std::string> resourceTypes;
    std::vector<std::string> loadTypes;

    std::string key() const
    {
        std::string out = action;
        out += '\x1f';
        out += selector;
        out += '\x1f';
        out += urlFilter;
        out += urlFilterCaseSensitive ? "\x1f" "C" : "\x1f" "I";
        for (const auto& d : ifDomains) {
            out += d;
            out += ',';
        }
        out += '\x1f';
        for (const auto& d : unlessDomains) {
            out += d;
            out += ',';
        }
        out += '\x1f';
        for (const auto& d : ifTopURL) {
            out += d;
            out += ',';
        }
        out += '\x1f';
        for (const auto& d : unlessTopURL) {
            out += d;
            out += ',';
        }
        out += '\x1f';
        for (const auto& t : resourceTypes) {
            out += t;
            out += ',';
        }
        out += '\x1f';
        for (const auto& t : loadTypes) {
            out += t;
            out += ',';
        }
        return out;
    }
};

// Converts a domain pattern (for example "example.com", "example.*" or "foo.*.bar") to a
// top-URL regex for the WebKit URLFilterParser regex subset. The format mirrors WebKit's own
// getDomainList output for plain domains (scheme prefix, subdomain prefix, host boundary) and
// uses the label-wise "*" wildcard semantics of ExtendedBlocker::domainMatches for wildcard
// patterns. A leading "^" anchors the match at the start of the top-level URL.
std::string domainPatternTopURLRegex(const std::string& pattern)
{
    std::string out = "^[a-z][a-z+.-]*:\\/\\/([^/]*\\.)*";
    std::vector<std::string> labels = util::split(pattern, '.');
    for (std::size_t i = 0; i < labels.size(); ++i) {
        const std::string& label = labels[i];
        bool last = i + 1 == labels.size();
        if (label == "*") {
            out += last ? "[^/]+" : "([^/]+\\.)+";
            continue;
        }
        for (char c : label) {
            if (c == '*' || c == '\\' || c == '.' || c == '+' || c == '?' || c == '(' || c == ')' || c == '['
                || c == ']' || c == '{' || c == '}' || c == '^' || c == '$' || c == '|')
                out.push_back('\\');
            out.push_back(c);
        }
        if (!last)
            out += "\\.";
    }
    out += "[:/]";
    return out;
}

// Adds the single top-URL condition WebKit allows per trigger. Plain domains use the compact
// *domain if-domain/unless-domain form; any wildcard pattern in the list switches the whole
// list to if-top-url/unless-top-url regexes.
void applyDomainCondition(CompiledRule& rule, const std::vector<std::string>& include,
    const std::vector<std::string>& exclude)
{
    if (!include.empty()) {
        if (domainsArePlain(include)) {
            for (const auto& d : include)
                rule.ifDomains.push_back(webkitDomain(d));
        } else {
            for (const auto& d : include)
                rule.ifTopURL.push_back(domainPatternTopURLRegex(d));
        }
    } else if (!exclude.empty()) {
        if (domainsArePlain(exclude)) {
            for (const auto& d : exclude)
                rule.unlessDomains.push_back(webkitDomain(d));
        } else {
            for (const auto& d : exclude)
                rule.unlessTopURL.push_back(domainPatternTopURLRegex(d));
        }
    }
}

struct Accumulator {
    std::vector<CompiledRule> blocks;      // host-anchored (||host...) rules
    std::vector<CompiledRule> blocksOther; // path / keyword rules, fill the remaining cap
    std::vector<CompiledRule> cosmetics;   // specific CSS rules (one condition group per rule)
    std::vector<CompiledRule> genericCosmetics; // generic CSS rules and selector batches
    std::vector<CompiledRule> genericHideCancels; // $generichide ignore-previous actions
    std::vector<CompiledRule> elemHideCancels;    // $elemhide ignore-previous actions
    std::vector<CompiledRule> exceptions;
    // $important block rules must come after ignore-previous-rules exceptions to win in WebKit.
    std::vector<CompiledRule> importantBlocks;
    std::vector<CompiledRule> importantExceptions;
    std::unordered_set<std::string> seen;
    AdblockStats stats;
    bool lastAddTruncated = false;

    bool addUnique(CompiledRule rule, std::vector<CompiledRule>& target, std::size_t cap)
    {
        lastAddTruncated = false;
        if (target.size() >= cap) {
            ++stats.truncated;
            lastAddTruncated = true;
            return false;
        }
        if (!seen.insert(rule.key()).second) {
            ++stats.skipped;
            return false;
        }
        target.push_back(std::move(rule));
        return true;
    }
};

const char* kAllNativeTypes[] = { "top-document", "child-document", "image", "style-sheet", "script", "font", "media",
    "svg-document", "raw", "popup" };

std::vector<std::string> finalResourceTypes(const NetworkOptions& options)
{
    std::vector<std::string> result;
    if (!options.positiveTypes.empty()) {
        for (const auto& t : options.positiveTypes) {
            if (std::find(options.negativeTypes.begin(), options.negativeTypes.end(), t) == options.negativeTypes.end())
                addUniqueString(result, t);
        }
        return result;
    }
    if (options.negativeTypes.empty())
        return result; // no restriction
    for (const char* t : kAllNativeTypes) {
        if (std::find(options.negativeTypes.begin(), options.negativeTypes.end(), std::string(t)) == options.negativeTypes.end())
            addUniqueString(result, t);
    }
    return result;
}

Json ruleToJson(const CompiledRule& rule)
{
    Json node = Json::object();
    Json trigger = Json::object();
    trigger["url-filter"] = rule.urlFilter;
    if (rule.urlFilterCaseSensitive)
        trigger["url-filter-is-case-sensitive"] = true;
    if (!rule.ifDomains.empty()) {
        Json domains = Json::array();
        for (const auto& d : rule.ifDomains)
            domains.push(d);
        trigger["if-domain"] = std::move(domains);
    } else if (!rule.unlessDomains.empty()) {
        Json domains = Json::array();
        for (const auto& d : rule.unlessDomains)
            domains.push(d);
        trigger["unless-domain"] = std::move(domains);
    } else if (!rule.ifTopURL.empty()) {
        Json regexes = Json::array();
        for (const auto& regex : rule.ifTopURL)
            regexes.push(regex);
        trigger["if-top-url"] = std::move(regexes);
    } else if (!rule.unlessTopURL.empty()) {
        Json regexes = Json::array();
        for (const auto& regex : rule.unlessTopURL)
            regexes.push(regex);
        trigger["unless-top-url"] = std::move(regexes);
    }
    if (!rule.resourceTypes.empty()) {
        Json types = Json::array();
        for (const auto& t : rule.resourceTypes)
            types.push(t);
        trigger["resource-type"] = std::move(types);
    }
    if (!rule.loadTypes.empty()) {
        Json types = Json::array();
        for (const auto& t : rule.loadTypes)
            types.push(t);
        trigger["load-type"] = std::move(types);
    }
    Json action = Json::object();
    action["type"] = rule.action;
    if (rule.action == "css-display-none")
        action["selector"] = rule.selector;
    node["trigger"] = std::move(trigger);
    node["action"] = std::move(action);
    return node;
}

bool stripArray(const std::string& text, std::string& out)
{
    std::string value = util::trim(text);
    if (value.size() < 2 || value.front() != '[' || value.back() != ']')
        return false;
    out = value.substr(1, value.size() - 2);
    return true;
}

// ---- parsed network entry --------------------------------------------------------------------

struct ParsedNetwork {
    bool exception = false;
    std::string pattern;
    NetworkOptions options;
    std::string canonical;
    bool fromHosts = false;
};

struct HideControls {
    bool disableAllCosmetic = false;
    bool disableGenericCosmetic = false;
    bool disableSpecificCosmetic = false;
    std::vector<std::string> allDomains;
    std::vector<std::string> genericDomains;
    std::vector<std::string> specificDomains;
};

struct ExtWriter {
    Json rules = Json::array();
    AdblockStats* stats = nullptr;
    std::size_t total = 0;
    std::size_t cssCount = 0;
    std::size_t proceduralCount = 0;
    std::size_t styleCount = 0;
    std::size_t htmlCount = 0;
    std::size_t scriptletCount = 0;
    std::size_t exceptionCount = 0;
    std::size_t scriptletExceptionCount = 0;

    Json base(const char* type, const std::vector<std::string>& include, const std::vector<std::string>& exclude) const
    {
        Json node = Json::object();
        node["type"] = type;
        if (!include.empty()) {
            Json d = Json::array();
            for (const auto& domain : include)
                d.push(domain);
            node["d"] = std::move(d);
        }
        if (!exclude.empty()) {
            Json x = Json::array();
            for (const auto& domain : exclude)
                x.push(domain);
            node["x"] = std::move(x);
        }
        return node;
    }

    bool canAdd(std::size_t& counter, std::size_t cap)
    {
        if (total >= AdblockCompiler::kMaxExtendedTotalRules || counter >= cap) {
            if (stats)
                ++stats->truncated;
            return false;
        }
        return true;
    }

    template <typename Fill>
    bool add(const char* type, std::size_t& counter, std::size_t cap, const std::vector<std::string>& include,
        const std::vector<std::string>& exclude, Fill&& fill)
    {
        if (!canAdd(counter, cap))
            return false;
        Json node = base(type, include, exclude);
        fill(node);
        rules.push(std::move(node));
        ++counter;
        ++total;
        return true;
    }
};

} // namespace

// ---- AdblockCompiler -------------------------------------------------------------------------

void AdblockCompiler::addFilterList(const std::string& text)
{
    if (text.empty())
        return;
    lists_.push_back(text);
}

void AdblockCompiler::compile(AdblockCompileResult& result) const
{
    result = AdblockCompileResult();
    Accumulator acc;
    std::vector<CosmeticEntry> cosmetics;
    std::vector<ParsedNetwork> networks;
    std::unordered_set<std::string> badfilterKeys;

    // Pass 1: split all lists into lines, expand hosts-file lines and collect filters.
    for (const auto& list : lists_) {
        std::size_t pos = 0;
        while (pos <= list.size()) {
            std::size_t end = list.find('\n', pos);
            if (end == std::string::npos)
                end = list.size();
            std::string line = list.substr(pos, end - pos);
            if (end == list.size())
                pos = list.size() + 1;
            else
                pos = end + 1;

            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            line = util::trim(line);
            if (line.empty())
                continue;
            ++acc.stats.lines;
            if (line[0] == '!' || line[0] == '[')
                continue;

            std::size_t markerPos = 0;
            std::string marker;
            if (findCosmeticMarker(line, markerPos, marker)) {
                CosmeticEntry entry;
                bool unsupported = false;
                parseCosmeticLine(line, markerPos, marker, entry, unsupported);
                if (unsupported)
                    ++acc.stats.skipped;
                else
                    cosmetics.push_back(std::move(entry));
                continue;
            }
            if (line[0] == '#')
                continue; // hosts-file comment

            // Hosts-file line: "0.0.0.0 domain", "127.0.0.1 domain", ":: domain", "::1 domain".
            {
                std::string hostsLine = line;
                std::size_t hash = hostsLine.find('#');
                if (hash != std::string::npos)
                    hostsLine = util::trim(hostsLine.substr(0, hash));
                for (char& hc : hostsLine) {
                    if (hc == '\t')
                        hc = ' ';
                }
                std::vector<std::string> tokens = util::split(hostsLine, ' ');
                std::vector<std::string> clean;
                for (const auto& t : tokens) {
                    if (!util::trim(t).empty())
                        clean.push_back(util::trim(t));
                }
                if (clean.size() >= 2) {
                    std::string first = clean[0];
                    bool ipLike = first == "0.0.0.0" || first == "127.0.0.1" || first == "::" || first == "::1"
                        || first == "0:0:0:0:0:0:0:0";
                    if (ipLike) {
                        for (std::size_t i = 1; i < clean.size(); ++i) {
                            std::string host = util::toLower(clean[i]);
                            if (host == "localhost" || host == "localhost.localdomain" || host == "broadcasthost"
                                || host == "local" || host == "ip6-localhost" || host == "ip6-loopback")
                                continue;
                            if (!isValidDomain(host))
                                continue;
                            ParsedNetwork parsed;
                            parsed.pattern = "||" + host + "^";
                            parsed.fromHosts = true;
                            parsed.canonical = canonicalNetworkKey(false, parsed.pattern, std::string());
                            networks.push_back(std::move(parsed));
                            ++acc.stats.hostsRules;
                        }
                        continue;
                    }
                }
            }

            bool exception = false;
            std::string rest = line;
            if (rest.rfind("@@", 0) == 0) {
                exception = true;
                rest.erase(0, 2);
            }
            if (rest.empty() || rest[0] == '$') {
                ++acc.stats.skipped;
                continue;
            }
            std::string pattern = rest;
            std::string optionsText;
            // Option separator: the last '$' outside a /regex/ literal.
            std::size_t dollar = std::string::npos;
            if (!rest.empty() && rest[0] == '/') {
                std::size_t close = rest.rfind('/');
                if (close != std::string::npos && close > 0 && close + 1 < rest.size() && rest[close + 1] == '$')
                    dollar = close + 1;
            } else {
                dollar = rest.rfind('$');
            }
            if (dollar != std::string::npos && dollar > 0) {
                std::string candidate = rest.substr(dollar + 1);
                char first = candidate.empty() ? '\0' : candidate[0];
                bool looksLikeOptions = isAsciiAlphaNum(first) || first == '~' || first == '!';
                if (looksLikeOptions) {
                    pattern = rest.substr(0, dollar);
                    optionsText = candidate;
                }
            }
            if (pattern.empty()) {
                ++acc.stats.skipped;
                continue;
            }
            ParsedNetwork parsed;
            parsed.exception = exception;
            parsed.pattern = pattern;
            if (!parseNetworkOptions(optionsText, parsed.options)) {
                ++acc.stats.skipped;
                continue;
            }
            parsed.canonical = canonicalNetworkKey(exception, pattern, optionsText);
            if (parsed.options.badfilter) {
                badfilterKeys.insert(parsed.canonical);
                continue; // counted when the matching rule is removed
            }
            networks.push_back(std::move(parsed));
        }
    }
    acc.stats.lists = lists_.size();

    // Pass 2: emit network rules (native content blocker + extended cosmetic controls).
    ExtWriter ext;
    ext.stats = &acc.stats;
    HideControls hide;

    auto pushNativeException = [&acc](CompiledRule rule, bool important = false) {
        std::vector<CompiledRule>& target = important ? acc.importantExceptions : acc.exceptions;
        const std::size_t cap = important ? std::size_t(100) : AdblockCompiler::kMaxExceptionRules;
        if (acc.addUnique(std::move(rule), target, cap))
            ++acc.stats.exceptionRules;
    };

    for (ParsedNetwork& parsed : networks) {
        if (!parsed.canonical.empty() && badfilterKeys.count(parsed.canonical)) {
            ++acc.stats.badfilterRules;
            continue;
        }
        NetworkOptions& options = parsed.options;

        // Cosmetic-control exceptions: @@||example.com^$elemhide / $generichide / $specifichide.
        if (parsed.exception && (options.elemHide || options.genericHide || options.specificHide)) {
            std::vector<std::string> include = options.includeDomains;
            std::vector<std::string> exclude = options.excludeDomains;
            if (include.empty() && exclude.empty()) {
                std::string host = pureHostFromPattern(parsed.pattern, true);
                if (!host.empty())
                    include.push_back(host);
            }
            if (include.empty() && exclude.empty()) {
                ++acc.stats.skipped;
                continue;
            }
            auto recordControl = [&](const char* type, bool& disableFlag, std::vector<std::string>& domains) {
                // Wildcard include patterns are supported natively as top-URL regex conditions.
                // Exclude domains are ignored by the native hide-control rule: it then cancels
                // hiding too broadly on those domains (under-hiding) instead of hiding where an
                // exception applies. An include-less control (all sites except some) cannot be
                // expressed as one WebKit condition; the extended engine handles that list.
                if (include.empty())
                    disableFlag = true;
                for (const auto& d : include)
                    addUniqueString(domains, d);
                if (ext.add(type, ext.exceptionCount, AdblockCompiler::kMaxCosmeticExceptionRules, include, exclude, [](Json&) {}))
                    ++acc.stats.cosmeticExceptionRules;
            };
            if (options.elemHide)
                recordControl("elemhide", hide.disableAllCosmetic, hide.allDomains);
            if (options.genericHide)
                recordControl("generichide", hide.disableGenericCosmetic, hide.genericDomains);
            if (options.specificHide)
                recordControl("specifichide", hide.disableSpecificCosmetic, hide.specificDomains);
            continue;
        }
        if (parsed.exception && options.genericBlock) {
            ++acc.stats.extendedNetworkRules;
            continue;
        }

        // $document exceptions on a host anchor become site-wide allowlist rules (uBO behavior).
        if (parsed.exception && options.hasDocumentType && options.positiveTypes.size() == 1 && options.negativeTypes.empty()
            && !options.elemHide && !options.genericHide && !options.specificHide) {
            std::string host = pureHostFromPattern(parsed.pattern);
            if (!host.empty()) {
                std::vector<std::string> include = options.includeDomains;
                std::vector<std::string> exclude = options.excludeDomains;
                if (include.empty())
                    include.push_back(host);
                bool plain = domainsArePlain(include) && domainsArePlain(exclude);
                if (plain && exclude.empty()) {
                    CompiledRule rule;
                    rule.action = "ignore-previous-rules";
                    rule.urlFilter = ".*";
                    for (const auto& d : include)
                        rule.ifDomains.push_back(webkitDomain(d));
                    pushNativeException(std::move(rule));
                } else if (!plain) {
                    ++acc.stats.extendedNetworkRules;
                }
                // The extended engine disables itself for these sites too.
                if (ext.add("document", ext.exceptionCount, AdblockCompiler::kMaxCosmeticExceptionRules, include, exclude,
                        [](Json&) {}))
                    ++acc.stats.cosmeticExceptionRules;
                continue;
            }
        }

        std::string urlFilter = convertNetworkPattern(parsed.pattern);
        bool isRegex = parsed.pattern.size() >= 2 && parsed.pattern.front() == '/' && parsed.pattern.back() == '/';
        if (urlFilter.empty()) {
            if (isRegex)
                ++acc.stats.extendedNetworkRules;
            else
                ++acc.stats.skipped;
            continue;
        }
        if (options.nativeUnsupported) {
            ++acc.stats.extendedNetworkRules;
            continue;
        }

        CompiledRule base;
        base.urlFilter = urlFilter;
        base.urlFilterCaseSensitive = options.matchCase;
        base.resourceTypes = finalResourceTypes(options);
        if (!options.positiveTypes.empty() && base.resourceTypes.empty()) {
            ++acc.stats.skipped; // positive types all negated
            continue;
        }
        base.loadTypes = options.loadTypes;

        if (!options.includeDomains.empty() && !options.excludeDomains.empty()) {
            if (!domainsArePlain(options.includeDomains) || !domainsArePlain(options.excludeDomains)) {
                ++acc.stats.extendedNetworkRules;
                continue;
            }
        } else if (!domainsArePlain(options.includeDomains) || !domainsArePlain(options.excludeDomains)) {
            ++acc.stats.extendedNetworkRules;
            continue;
        }

        if (parsed.exception) {
            if (!options.includeDomains.empty() && !options.excludeDomains.empty()) {
                ++acc.stats.skipped; // WebKit allows one domain condition per rule
                continue;
            }
            CompiledRule rule = base;
            rule.action = "ignore-previous-rules";
            for (const auto& d : options.includeDomains)
                rule.ifDomains.push_back(webkitDomain(d));
            for (const auto& d : options.excludeDomains)
                rule.unlessDomains.push_back(webkitDomain(d));
            pushNativeException(std::move(rule));
            continue;
        }

        bool hostAnchored = parsed.pattern.rfind("||", 0) == 0;
        const bool important = options.important;
        std::vector<CompiledRule>& target = important ? acc.importantBlocks : (hostAnchored ? acc.blocks : acc.blocksOther);
        const std::size_t cap = important ? std::size_t(300)
            : (hostAnchored ? AdblockCompiler::kMaxHostAnchoredRules
                            : (AdblockCompiler::kMaxNetworkRules - AdblockCompiler::kMaxHostAnchoredRules));
        if (target.size() >= cap) {
            ++acc.stats.truncated;
            continue;
        }
        if (!options.includeDomains.empty() && !options.excludeDomains.empty()) {
            CompiledRule block = base;
            block.action = "block";
            for (const auto& d : options.includeDomains)
                block.ifDomains.push_back(webkitDomain(d));
            if (acc.addUnique(block, target, cap)) {
                ++acc.stats.networkRules;
                CompiledRule cancel = base;
                cancel.action = "ignore-previous-rules";
                for (const auto& d : options.excludeDomains)
                    cancel.ifDomains.push_back(webkitDomain(d));
                pushNativeException(std::move(cancel), important);
            }
            continue;
        }
        CompiledRule rule = base;
        rule.action = "block";
        for (const auto& d : options.includeDomains)
            rule.ifDomains.push_back(webkitDomain(d));
        for (const auto& d : options.excludeDomains)
            rule.unlessDomains.push_back(webkitDomain(d));
        if (acc.addUnique(std::move(rule), target, cap))
            ++acc.stats.networkRules;
    }

    // Pass 3: collect cosmetic exceptions and hide controls. CSS exceptions are classified so
    // native generic CSS can carry "unless" conditions itself; the extended engine still gets
    // every exception rule for its own resolution.
    struct CssExceptionInfo {
        bool global = false; // #@#selector with no domain: disabled everywhere
        bool hard = false;   // #@#selector,~domain: only resolvable in the page engine
        std::vector<std::string> domains; // domains where the selector is excepted
    };
    std::unordered_map<std::string, CssExceptionInfo> cssExceptions;
    std::unordered_set<std::string> scriptletExceptions;
    for (const CosmeticEntry& entry : cosmetics) {
        if (!entry.exception)
            continue;
        if (entry.kind == CosmeticKind::Scriptlet) {
            scriptletExceptions.insert(scriptletKey(entry.scriptlet, entry.args));
        } else if (entry.kind == CosmeticKind::Css) {
            CssExceptionInfo& info = cssExceptions[entry.raw];
            if (entry.include.empty() && entry.exclude.empty()) {
                info.global = true;
            } else if (entry.include.empty()) {
                info.hard = true;
            } else {
                // #@#selector,domain=site|~sub.site: ignoring the exclude domains makes the
                // native rule under-hide on them instead of hiding where an exception applies.
                for (const auto& d : entry.include)
                    addUniqueString(info.domains, d);
            }
        }
    }

    // Pass 4: emit extended rules for exceptions, scriptlets, procedural/style/HTML filters and
    // CSS rules that the native content blocker cannot express (or that overflow its caps).
    for (const CosmeticEntry& entry : cosmetics) {
        if (entry.exception) {
            if (entry.kind == CosmeticKind::Scriptlet) {
                bool added = ext.add("scriptletException", ext.scriptletExceptionCount,
                    AdblockCompiler::kMaxScriptletRules, entry.include, entry.exclude, [&entry](Json& node) {
                        node["n"] = entry.scriptlet;
                        if (!entry.args.empty()) {
                            Json args = Json::array();
                            for (const auto& arg : entry.args)
                                args.push(arg);
                            node["a"] = std::move(args);
                        }
                    });
                if (added)
                    ++acc.stats.scriptletExceptionRules;
                continue;
            }
            bool added = ext.add("cosmeticException", ext.exceptionCount, AdblockCompiler::kMaxCosmeticExceptionRules,
                entry.include, entry.exclude, [&entry](Json& node) { node["s"] = entry.raw; });
            if (added)
                ++acc.stats.cosmeticExceptionRules;
            continue;
        }

        switch (entry.kind) {
        case CosmeticKind::Scriptlet: {
            bool added = ext.add("scriptlet", ext.scriptletCount, AdblockCompiler::kMaxScriptletRules, entry.include,
                entry.exclude, [&entry](Json& node) {
                    node["n"] = entry.scriptlet;
                    if (!entry.args.empty()) {
                        Json args = Json::array();
                        for (const auto& arg : entry.args)
                            args.push(arg);
                        node["a"] = std::move(args);
                    }
                });
            if (added)
                ++acc.stats.scriptletRules;
            break;
        }
        case CosmeticKind::Html: {
            bool added = ext.add("html", ext.htmlCount, AdblockCompiler::kMaxHtmlRules, entry.include, entry.exclude,
                [&entry](Json& node) {
                    node["s"] = entry.selector;
                    node["r"] = entry.raw;
                });
            if (added)
                ++acc.stats.htmlRules;
            break;
        }
        case CosmeticKind::Procedural: {
            if (entry.generic()) {
                ++acc.stats.skipped; // uBO discards generic procedural filters
                break;
            }
            bool added = ext.add("procedural", ext.proceduralCount, AdblockCompiler::kMaxProceduralRules, entry.include,
                entry.exclude, [&entry](Json& node) {
                    node["s"] = entry.selector;
                    if (entry.raw != entry.selector)
                        node["r"] = entry.raw;
                });
            if (added)
                ++acc.stats.proceduralRules;
            break;
        }
        case CosmeticKind::Style: {
            bool added = ext.add("style", ext.styleCount, AdblockCompiler::kMaxStyleRules, entry.include, entry.exclude,
                [&entry](Json& node) {
                    node["s"] = entry.selector;
                    node["c"] = entry.css;
                    node["r"] = entry.raw;
                });
            if (added)
                ++acc.stats.styleRules;
            break;
        }
        case CosmeticKind::Css:
            break;
        }
    }

    // CSS rules: native content blocker first (generic rules batched by condition, specific
    // rules batched by include condition), extended CSS only for what WebKit cannot express
    // safely or that overflows the caps.
    struct CssGroup {
        std::vector<std::string> include;
        std::vector<std::string> exclude;
        std::vector<const CosmeticEntry*> entries;
    };
    std::vector<CssGroup> genericGroups;
    std::vector<CssGroup> specificGroups;
    std::unordered_map<std::string, std::size_t> genericGroupIndex;
    std::unordered_map<std::string, std::size_t> specificGroupIndex;
    std::vector<const CosmeticEntry*> fallbackCss;

    auto normalizedKey = [](const std::vector<std::string>& include, const std::vector<std::string>& exclude) {
        std::string key;
        for (const auto& d : include) {
            key += d;
            key += ',';
        }
        key += '\x1f';
        for (const auto& d : exclude) {
            key += d;
            key += ',';
        }
        return key;
    };
    auto normalizedCopy = [](const std::vector<std::string>& domains) {
        std::vector<std::string> out = domains;
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    };
    auto addToGroup = [&](std::vector<CssGroup>& groups, std::unordered_map<std::string, std::size_t>& index,
                          const std::vector<std::string>& include, const std::vector<std::string>& exclude,
                          const CosmeticEntry& entry) {
        std::vector<std::string> inc = normalizedCopy(include);
        std::vector<std::string> exc = normalizedCopy(exclude);
        std::string key = normalizedKey(inc, exc);
        auto found = index.find(key);
        if (found == index.end()) {
            index[key] = groups.size();
            CssGroup group;
            group.include = std::move(inc);
            group.exclude = std::move(exc);
            group.entries.push_back(&entry);
            groups.push_back(std::move(group));
        } else {
            groups[found->second].entries.push_back(&entry);
        }
    };

    for (const CosmeticEntry& entry : cosmetics) {
        if (entry.exception || entry.kind != CosmeticKind::Css)
            continue;
        bool generic = entry.generic();
        bool wildcard = !domainsArePlain(entry.include) || !domainsArePlain(entry.exclude);
        bool both = !entry.include.empty() && !entry.exclude.empty();
        auto exIt = cssExceptions.find(entry.raw);
        const CssExceptionInfo* exception = exIt == cssExceptions.end() ? nullptr : &exIt->second;

        if (generic) {
            if (exception && exception->global)
                continue; // disabled everywhere: neither native nor extended CSS is needed
            bool nativeOk = !hide.disableAllCosmetic && !hide.disableGenericCosmetic;
            if (!nativeOk || (exception && exception->hard)) {
                fallbackCss.push_back(&entry);
                continue;
            }
            std::vector<std::string> exclude = entry.exclude;
            if (exception) {
                for (const auto& d : exception->domains)
                    addUniqueString(exclude, d);
            }
            addToGroup(genericGroups, genericGroupIndex, {}, exclude, entry);
            continue;
        }

        bool nativeOk = !hide.disableAllCosmetic && !hide.disableSpecificCosmetic;
        if (nativeOk && (both || exception))
            nativeOk = false;
        if (nativeOk && wildcard && !hide.specificDomains.empty())
            nativeOk = false;
        if (nativeOk && !hide.specificDomains.empty()) {
            // $specifichide,domain=S: a specific rule whose include overlaps S is left to the
            // page engine, which resolves the hide control per host. Wildcard includes were
            // already sent to the engine above.
            for (const auto& inc : entry.include) {
                for (const auto& sh : hide.specificDomains) {
                    if (inc.find('*') != std::string::npos || sh.find('*') != std::string::npos
                        || domainCovers(sh, inc) || domainCovers(inc, sh)) {
                        nativeOk = false;
                        break;
                    }
                }
                if (!nativeOk)
                    break;
            }
        }
        if (!nativeOk) {
            fallbackCss.push_back(&entry);
            continue;
        }
        addToGroup(specificGroups, specificGroupIndex, entry.include, {}, entry);
    }

    constexpr std::size_t kNativeSelectorBatch = 256;
    constexpr std::size_t kNativeBatchMaxChars = 24000;
    auto emitCssGroups = [&](const std::vector<CssGroup>& groups, bool generic) {
        std::vector<CompiledRule>& target = generic ? acc.genericCosmetics : acc.cosmetics;
        const std::size_t cap = generic ? AdblockCompiler::kMaxGenericCosmeticRules : AdblockCompiler::kMaxCosmeticRules;
        for (const CssGroup& group : groups) {
            std::unordered_set<std::string> seenSelectors;
            std::string batch;
            std::vector<const CosmeticEntry*> batchEntries;
            auto emitRule = [&](const std::string& selector, const std::vector<const CosmeticEntry*>& entries) {
                CompiledRule rule;
                rule.action = "css-display-none";
                rule.selector = selector;
                rule.urlFilter = ".*";
                applyDomainCondition(rule, group.include, group.exclude);
                bool added = acc.addUnique(std::move(rule), target, cap);
                if (added) {
                    ++acc.stats.cosmeticRules;
                } else if (acc.lastAddTruncated) {
                    for (const CosmeticEntry* entry : entries)
                        fallbackCss.push_back(entry);
                }
            };
            auto flush = [&]() {
                if (batchEntries.empty())
                    return;
                emitRule(batch, batchEntries);
                batch.clear();
                batchEntries.clear();
            };
            for (const CosmeticEntry* entry : group.entries) {
                if (!seenSelectors.insert(entry->selector).second)
                    continue;
                if (!isPlainBatchableSelector(entry->selector)) {
                    flush();
                    emitRule(entry->selector, { entry });
                    continue;
                }
                if (!batchEntries.empty()
                    && (batchEntries.size() >= kNativeSelectorBatch
                        || batch.size() + 1 + entry->selector.size() > kNativeBatchMaxChars)) {
                    flush();
                }
                if (!batchEntries.empty())
                    batch.push_back(',');
                batch += entry->selector;
                batchEntries.push_back(entry);
            }
            flush();
        }
    };
    emitCssGroups(genericGroups, true);
    emitCssGroups(specificGroups, false);

    for (const CosmeticEntry* entry : fallbackCss) {
        bool added = ext.add("css", ext.cssCount, AdblockCompiler::kMaxExtendedCssRules, entry->include, entry->exclude,
            [entry](Json& node) {
                node["s"] = entry->selector;
                if (entry->raw != entry->selector)
                    node["r"] = entry->raw;
            });
        if (added)
            ++acc.stats.extendedCssRules;
    }

    // Hide controls become WebKit ignore-previous-rules actions. Their position matters:
    //   1. generic CSS rules are cancelled by $generichide rules (specific CSS below survives),
    //   2. specific CSS rules are cancelled by $elemhide rules,
    //   3. network rules come after them and are not affected.
    // Plain domains use if-domain; wildcard domain patterns use if-top-url regexes as a separate
    // rule because WebKit allows only one condition kind per trigger.
    auto addHideCancelRules = [&](std::vector<CompiledRule>& target, const std::vector<std::string>& domains) {
        std::vector<std::string> plain;
        std::vector<std::string> wildcard;
        for (const auto& d : domains) {
            if (d.find('*') == std::string::npos)
                plain.push_back(d);
            else
                wildcard.push_back(d);
        }
        auto addFor = [&](const std::vector<std::string>& list) {
            if (list.empty())
                return;
            CompiledRule rule;
            rule.action = "ignore-previous-rules";
            rule.urlFilter = ".*";
            applyDomainCondition(rule, list, {});
            if (acc.addUnique(std::move(rule), target, 2))
                ++acc.stats.exceptionRules;
        };
        addFor(plain);
        addFor(wildcard);
    };
    if (!hide.disableAllCosmetic && !hide.disableGenericCosmetic)
        addHideCancelRules(acc.genericHideCancels, hide.genericDomains);
    if (!hide.disableAllCosmetic)
        addHideCancelRules(acc.elemHideCancels, hide.allDomains);

    // Build native rules JSON. Cosmetic sections come before the network rules so the
    // hide-control ignore actions only cancel CSS actions, never blocking rules. The first rule
    // of the specific-CSS, $elemhide and network sections carries a "gwb-section" marker that
    // composeContentBlockerJson() uses to insert base rules and then removes.
    Json array = Json::array();
    auto pushRules = [&array](const std::vector<CompiledRule>& rules, const char* marker) {
        bool first = true;
        for (const auto& rule : rules) {
            Json node = ruleToJson(rule);
            if (first && marker)
                node["gwb-section"] = marker;
            array.push(std::move(node));
            first = false;
        }
    };
    pushRules(acc.genericCosmetics, nullptr);
    pushRules(acc.genericHideCancels, nullptr);
    pushRules(acc.cosmetics, "specific-css");
    pushRules(acc.elemHideCancels, "elemhide");
    bool networkMarked = false;
    auto pushNetwork = [&](const std::vector<CompiledRule>& rules) {
        for (const auto& rule : rules) {
            Json node = ruleToJson(rule);
            if (!networkMarked) {
                node["gwb-section"] = "network";
                networkMarked = true;
            }
            array.push(std::move(node));
        }
    };
    pushNetwork(acc.blocks);
    pushNetwork(acc.blocksOther);
    pushNetwork(acc.exceptions);
    pushNetwork(acc.importantBlocks);
    pushNetwork(acc.importantExceptions);

    result.rulesJson = array.dump(-1);
    Json extended = Json::object();
    extended["version"] = 1;
    extended["compiler"] = kAdblockCompilerVersion;
    extended["rules"] = std::move(ext.rules);
    result.extendedJson = extended.dump(-1);
    result.stats = acc.stats;
    result.ok = true;
}

std::string AdblockCompiler::compileToJson(AdblockStats* stats) const
{
    AdblockCompileResult result;
    compile(result);
    if (stats)
        *stats = result.stats;
    return result.rulesJson;
}

// ---- filter list discovery and compilation ---------------------------------------------------

std::vector<std::string> discoverFilterLists(const std::string& dataDir, const std::vector<std::string>& extensionDirs,
    const std::string& bundledDir)
{
    std::vector<std::string> files;
    auto addIfFile = [&files](const std::string& path) {
        if (!path.empty() && util::fileExists(path))
            files.push_back(path);
    };
    auto addDirSorted = [&files](const std::string& dir) {
        if (dir.empty())
            return;
        std::error_code ec;
        if (!std::filesystem::is_directory(dir, ec))
            return;
        std::vector<std::string> names;
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            std::error_code entryEc;
            if (!entry.is_regular_file(entryEc))
                continue;
            std::string path = entry.path().generic_string();
            if (util::toLower(util::extensionOf(path)) == "txt")
                names.push_back(path);
        }
        // Priority inside one filters directory: uBO-style curated lists (site fixes), then the
        // user's own filters, then other lists, and finally the browser's built-in fallback list.
        auto rankOf = [](const std::string& path) {
            std::string name = util::toLower(util::baseName(path));
            if (name.rfind("ubo-", 0) == 0 || name.rfind("ublock", 0) == 0)
                return 0;
            if (name == "my-filters.txt")
                return 1;
            if (name.rfind("gwb-", 0) == 0)
                return 3;
            return 2;
        };
        std::sort(names.begin(), names.end(), [&rankOf](const std::string& a, const std::string& b) {
            int rankA = rankOf(a);
            int rankB = rankOf(b);
            if (rankA != rankB)
                return rankA < rankB;
            return a < b;
        });
        files.insert(files.end(), names.begin(), names.end());
    };

    if (!dataDir.empty())
        addDirSorted(util::pathJoin(dataDir, "filters"));
    if (!bundledDir.empty())
        addDirSorted(bundledDir);

    for (const auto& dir : extensionDirs) {
        if (dir.empty())
            continue;
        // uBlock Origin package layout. The curated uBO lists come first so they get priority
        // when a rule budget is reached (they contain the site-specific fixes, e.g. YouTube).
        addIfFile(util::pathJoin(dir, "assets/ublock/filters.min.txt"));
        addIfFile(util::pathJoin(dir, "assets/ublock/quick-fixes.min.txt"));
        addIfFile(util::pathJoin(dir, "assets/ublock/unbreak.min.txt"));
        addIfFile(util::pathJoin(dir, "assets/ublock/privacy.min.txt"));
        addIfFile(util::pathJoin(dir, "assets/ublock/badware.min.txt"));
        addIfFile(util::pathJoin(dir, "assets/thirdparties/easylist/easylist.txt"));
        addIfFile(util::pathJoin(dir, "assets/thirdparties/easylist/easyprivacy.txt"));
        // Other extensions: filter lists placed in a "filters" sub-directory or at the root.
        addDirSorted(util::pathJoin(dir, "filters"));
        addIfFile(util::pathJoin(dir, "easylist.txt"));
        addIfFile(util::pathJoin(dir, "easyprivacy.txt"));
    }
    return files;
}

std::string filterListsSignature(const std::vector<std::string>& files)
{
    std::string digest = kAdblockCompilerVersion;
    digest += '|';
    for (const auto& path : files) {
        std::string content;
        if (!util::readFile(path, content))
            content.clear();
        digest += util::fnv1aHex(path + "|" + std::to_string(content.size()) + "|" + util::fnv1aHex(content));
        digest += ';';
    }
    return util::fnv1aHex(digest);
}

AdblockCompileResult compileAdblockFilterFiles(const std::vector<std::string>& files)
{
    AdblockCompileResult result;
    AdblockCompiler compiler;
    for (const auto& path : files) {
        std::string text;
        if (!util::readFile(path, text))
            continue;
        compiler.addFilterList(text);
    }
    compiler.compile(result);
    result.stats.lists = compiler.listCount();
    return result;
}

std::string mergeContentBlockerJson(const std::string& first, const std::string& second)
{
    std::string a;
    std::string b;
    bool hasA = stripArray(first, a) && !util::trim(a).empty();
    bool hasB = stripArray(second, b) && !util::trim(b).empty();
    if (hasA && hasB)
        return "[" + a + "," + b + "]";
    if (hasA)
        return "[" + a + "]";
    if (hasB)
        return "[" + b + "]";
    return "[]";
}

std::string composeContentBlockerJson(const std::string& baseJson, const std::string& compiledJson,
    const std::string& allowlistJson)
{
    auto parseArray = [](const std::string& text) {
        std::string trimmed = util::trim(text);
        if (trimmed.empty())
            return Json::array();
        std::string error;
        Json parsed = Json::parse(trimmed, &error);
        if (!error.empty() || !parsed.isArray())
            return Json::array();
        return parsed;
    };
    Json base = parseArray(baseJson);
    Json compiled = parseArray(compiledJson);
    Json allowlist = parseArray(allowlistJson);

    // Base generic CSS goes before the compiled generic CSS, base specific CSS after the
    // compiled $generichide cancels (so generichide keeps it and elemhide removes it), and base
    // network rules after every hide-control cancel (so hide controls never cancel blocking)
    // but before compiled blocks/exceptions (so filter exceptions still cancel base blocks).
    Json baseGeneric = Json::array();
    Json baseSpecific = Json::array();
    Json baseNetwork = Json::array();
    for (const Json& rule : base.items()) {
        bool css = rule.isObject() && rule.at("action").getString("type") == "css-display-none";
        bool specific = false;
        if (css) {
            const Json& trigger = rule.at("trigger");
            specific = trigger.contains("if-domain") || trigger.contains("if-top-url") || trigger.contains("if-frame-url");
        }
        if (!css)
            baseNetwork.push(rule);
        else if (specific)
            baseSpecific.push(rule);
        else
            baseGeneric.push(rule);
    }

    const std::size_t compiledCount = compiled.items().size();
    std::size_t specificInsert = compiledCount;
    std::size_t networkInsert = compiledCount;
    for (std::size_t i = 0; i < compiledCount; ++i) {
        Json& rule = compiled.items()[i];
        if (!rule.isObject())
            continue;
        std::string marker = rule.getString("gwb-section");
        if (marker.empty())
            continue;
        rule.erase("gwb-section");
        if (specificInsert == compiledCount && (marker == "specific-css" || marker == "elemhide" || marker == "network"))
            specificInsert = i;
        if (marker == "network")
            networkInsert = i;
    }

    Json result = Json::array();
    for (const Json& rule : baseGeneric.items())
        result.push(rule);
    for (std::size_t i = 0; i <= compiledCount; ++i) {
        if (i == specificInsert)
            for (const Json& rule : baseSpecific.items())
                result.push(rule);
        if (i == networkInsert)
            for (const Json& rule : baseNetwork.items())
                result.push(rule);
        if (i < compiledCount)
            result.push(compiled.items()[i]);
    }
    for (const Json& rule : allowlist.items())
        result.push(rule);
    return result.dump(-1);
}

std::string buildAllowlistExceptionsJson(const std::vector<std::string>& domains)
{
    auto validDomain = [](const std::string& domain) {
        if (domain.empty() || domain.size() > 253 || domain.front() == '.' || domain.back() == '.')
            return false;
        bool hasChar = false;
        for (char c : domain) {
            if (c == '.') {
                if (!hasChar)
                    return false;
                hasChar = false;
                continue;
            }
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'))
                return false;
            hasChar = true;
        }
        return hasChar;
    };
    Json array = Json::array();
    std::size_t added = 0;
    for (const auto& raw : domains) {
        std::string domain = util::toLower(util::trim(raw));
        while (!domain.empty() && domain.front() == '*')
            domain.erase(domain.begin());
        if (!validDomain(domain))
            continue;
        Json trigger = Json::object();
        trigger["url-filter"] = ".*";
        Json ifDomain = Json::array();
        ifDomain.push("*" + domain);
        trigger["if-domain"] = ifDomain;
        Json action = Json::object();
        action["type"] = "ignore-previous-rules";
        Json rule = Json::object();
        rule["trigger"] = trigger;
        rule["action"] = action;
        array.push(rule);
        if (++added >= kMaxBlockerAllowlistEntries)
            break;
    }
    return array.dump(-1);
}

// ---- ExtendedBlocker -------------------------------------------------------------------------

std::string ExtendedBlocker::canonicalScriptlet(const std::string& rawName)
{
    return canonicalScriptletName(rawName);
}

bool ExtendedBlocker::domainMatches(const std::string& rawHost, const std::string& rawPattern)
{
    std::string host = util::toLower(util::trim(rawHost));
    std::string pattern = util::toLower(util::trim(rawPattern));
    while (!host.empty() && host.back() == '.')
        host.pop_back();
    if (host.empty() || pattern.empty())
        return false;
    if (pattern == "*")
        return true;
    if (pattern.rfind("*.", 0) == 0)
        pattern.erase(0, 2);
    if (pattern.find('*') == std::string::npos)
        return domainCovers(pattern, host);

    // Label-wise wildcard match; "*" matches one or more labels (uBO entity syntax "example.*").
    std::vector<std::string> hostLabels;
    for (const auto& part : util::split(host, '.')) {
        if (!part.empty())
            hostLabels.push_back(part);
    }
            // Wildcard domain patterns apply to the domain and its subdomains, so the match may
        // start at any label of the host (for example "a.b.example.com" matches "example.*").
        std::vector<std::string> patternLabels;
        for (const auto& part : util::split(pattern, '.')) {
            if (!part.empty())
                patternLabels.push_back(part);
        }
        if (patternLabels.empty() || hostLabels.size() < patternLabels.size())
            return false;
    // Recursive match: returns whether patternLabels[pi..] matches hostLabels[hi..] to the end.
    std::function<bool(std::size_t, std::size_t)> match = [&](std::size_t pi, std::size_t hi) -> bool {
        while (pi < patternLabels.size()) {
            if (patternLabels[pi] == "*") {
                if (pi + 1 == patternLabels.size())
                    return hi < hostLabels.size(); // trailing "*" eats the remaining labels
                for (std::size_t take = 1; hi + take <= hostLabels.size(); ++take) {
                    if (match(pi + 1, hi + take))
                        return true;
                }
                return false;
            }
            if (hi >= hostLabels.size() || patternLabels[pi] != hostLabels[hi])
                return false;
            ++pi;
            ++hi;
        }
        return hi == hostLabels.size();
    };
    for (std::size_t start = 0; start < hostLabels.size(); ++start) {
        if (match(0, start))
            return true;
    }
    return false;
}

void ExtendedBlocker::clear()
{
    rules_.clear();
}

bool ExtendedBlocker::loadJson(const std::string& json)
{
    clear();
    std::string trimmed = util::trim(json);
    if (trimmed.empty() || trimmed == "{}" || trimmed == "[]")
        return true;
    std::string error;
    Json root = Json::parse(trimmed, &error);
    if (!error.empty() || !root.isObject())
        return false;
    const Json& list = root.at("rules");
    if (!list.isArray())
        return true;
    auto readStrings = [](const Json& value) {
        std::vector<std::string> out;
        if (value.isArray()) {
            for (const auto& item : value.items()) {
                if (item.isString())
                    out.push_back(item.asString());
            }
        }
        return out;
    };
    rules_.reserve(list.size());
    for (const auto& item : list.items()) {
        if (!item.isObject())
            continue;
        Rule rule;
        rule.type = item.getString("type");
        if (rule.type.empty())
            continue;
        rule.include = readStrings(item.at("d"));
        rule.exclude = readStrings(item.at("x"));
        rule.selector = item.getString("s");
        rule.raw = item.getString("r");
        rule.css = item.getString("c");
        rule.scriptlet = item.getString("n");
        rule.args = readStrings(item.at("a"));
        if (rule.raw.empty())
            rule.raw = rule.selector;
        rules_.push_back(std::move(rule));
    }
    return true;
}


namespace {

std::string buildHidingCssText(const std::vector<std::string>& selectors)
{
    static constexpr const char* kDeclaration = "{display:none!important}";
    constexpr std::size_t kBatchLimit = 32;
    std::string out;
    std::string batch;
    std::size_t batchCount = 0;
    auto flush = [&]() {
        if (!batchCount)
            return;
        out += batch;
        out += kDeclaration;
        out.push_back('\n');
        batch.clear();
        batchCount = 0;
    };
    for (const std::string& selector : selectors) {
        if (isPlainBatchableSelector(selector)) {
            if (batchCount)
                batch.push_back(',');
            batch += selector;
            if (++batchCount >= kBatchLimit)
                flush();
        } else {
            flush();
            out += selector;
            out += kDeclaration;
            out.push_back('\n');
        }
    }
    flush();
    if (!out.empty() && out.back() == '\n')
        out.pop_back();
    return out;
}

} // namespace

std::string ExtendedBlocker::rulesJsonForHost(const std::string& host) const
{
    std::string normalizedHost = util::toLower(util::trim(host));
    // Strip a :port suffix if present.
    if (!normalizedHost.empty() && normalizedHost.front() != '[') {
        std::size_t colon = normalizedHost.find(':');
        if (colon != std::string::npos)
            normalizedHost.resize(colon);
    }
    while (!normalizedHost.empty() && normalizedHost.back() == '.')
        normalizedHost.pop_back();

    auto applies = [&normalizedHost](const Rule& rule, bool& generic) -> bool {
        generic = rule.include.empty();
        if (!generic) {
            bool matched = false;
            for (const auto& d : rule.include) {
                if (domainMatches(normalizedHost, d)) {
                    matched = true;
                    break;
                }
            }
            if (!matched)
                return false;
        }
        for (const auto& d : rule.exclude) {
            if (domainMatches(normalizedHost, d))
                return false;
        }
        return true;
    };

    bool disabled = false;
    for (const Rule& rule : rules_) {
        if (rule.type != "document")
            continue;
        bool generic = false;
        if (applies(rule, generic)) {
            disabled = true;
            break;
        }
    }
    if (disabled)
        return "{\"disabled\":true}";

    // Resolve hide controls and exceptions for this host here, so the document-start script
    // only receives rules it must run. In particular the page script no longer loops over
    // every generic selector, hides excepted selectors or parses exception arrays.
    struct ActiveRule {
        const Rule* rule = nullptr;
        bool generic = false;
    };
    std::vector<ActiveRule> active;
    bool elemhide = false;
    bool generichide = false;
    bool specifichide = false;
    for (const Rule& rule : rules_) {
        if (rule.type == "document")
            continue;
        bool generic = false;
        if (!applies(rule, generic))
            continue;
        if (rule.type == "elemhide") {
            elemhide = true;
            continue;
        }
        if (rule.type == "generichide") {
            generichide = true;
            continue;
        }
        if (rule.type == "specifichide") {
            specifichide = true;
            continue;
        }
        active.push_back({ &rule, generic });
    }

    auto stripCaret = [](const std::string& text) {
        return !text.empty() && text.front() == '^' ? text.substr(1) : text;
    };
    std::unordered_set<std::string> exceptionSet;
    std::unordered_set<std::string> scriptletExceptionSet;
    for (const ActiveRule& entry : active) {
        const Rule& rule = *entry.rule;
        if (rule.type == "cosmeticException") {
            if (!rule.selector.empty()) {
                exceptionSet.insert(rule.selector);
                exceptionSet.insert(stripCaret(rule.selector));
            }
        } else if (rule.type == "scriptletException") {
            if (!rule.scriptlet.empty())
                scriptletExceptionSet.insert(scriptletKey(rule.scriptlet, rule.args));
        }
    }
    auto selectorExcepted = [&exceptionSet, &stripCaret](const Rule& rule) {
        if (exceptionSet.empty())
            return false;
        return exceptionSet.count(rule.selector) > 0 || exceptionSet.count(rule.raw) > 0
            || exceptionSet.count(stripCaret(rule.selector)) > 0 || exceptionSet.count(stripCaret(rule.raw)) > 0;
    };
    auto canHide = [&](bool generic) {
        if (elemhide)
            return false;
        return generic ? !generichide : !specifichide;
    };
    auto shouldHide = [&](const ActiveRule& entry, const Rule& rule) {
        return !rule.selector.empty() && canHide(entry.generic) && !selectorExcepted(rule);
    };

    std::vector<std::string> specificCss;
    std::vector<std::string> genericCss;
    std::unordered_set<std::string> seenSpecific;
    std::unordered_set<std::string> seenGeneric;
    Json procedural = Json::array();
    Json style = Json::array();
    Json html = Json::array();
    Json scriptlets = Json::array();
    std::unordered_set<std::string> emittedScriptlets;

    for (const ActiveRule& entry : active) {
        const Rule& rule = *entry.rule;
        if (rule.type == "css") {
            if (!shouldHide(entry, rule))
                continue;
            std::unordered_set<std::string>& seen = entry.generic ? seenGeneric : seenSpecific;
            if (seen.insert(rule.selector).second)
                (entry.generic ? genericCss : specificCss).push_back(rule.selector);
        } else if (rule.type == "procedural") {
            if (!shouldHide(entry, rule))
                continue;
            Json node = Json::object();
            node["s"] = rule.selector;
            procedural.push(std::move(node));
        } else if (rule.type == "style") {
            if (!shouldHide(entry, rule))
                continue;
            Json node = Json::object();
            node["s"] = rule.selector;
            node["c"] = rule.css;
            style.push(std::move(node));
        } else if (rule.type == "html") {
            if (!shouldHide(entry, rule))
                continue;
            Json node = Json::object();
            node["s"] = rule.selector;
            html.push(std::move(node));
        } else if (rule.type == "scriptlet") {
            if (rule.scriptlet.empty())
                continue;
            std::string key = scriptletKey(rule.scriptlet, rule.args);
            if (scriptletExceptionSet.count(key) > 0 || !emittedScriptlets.insert(key).second)
                continue;
            Json node = Json::object();
            node["n"] = rule.scriptlet;
            if (!rule.args.empty()) {
                Json args = Json::array();
                for (const auto& arg : rule.args)
                    args.push(arg);
                node["a"] = std::move(args);
            }
            scriptlets.push(std::move(node));
        }
    }

    std::string specificCssText = buildHidingCssText(specificCss);
    std::string genericCssText = buildHidingCssText(genericCss);
    bool hasCss = !specificCssText.empty() || !genericCssText.empty();
    bool hasOther = procedural.size() > 0 || style.size() > 0 || html.size() > 0 || scriptlets.size() > 0;
    // Nothing left for the page: only exceptions, hide controls or document rules applied.
    if (!hasCss && !hasOther)
        return "{}";

    Json out = Json::object();
    // "lite" tells blockerStartJs to inject the small CSS-only bootstrap: no other rule type
    // needs the full blocker engine on this host.
    if (!hasOther)
        out["lite"] = 1;
    if (!specificCssText.empty())
        out["cssS"] = std::move(specificCssText);
    if (!genericCssText.empty())
        out["cssG"] = std::move(genericCssText);
    if (procedural.size() > 0)
        out["procedural"] = std::move(procedural);
    if (style.size() > 0)
        out["style"] = std::move(style);
    if (html.size() > 0)
        out["html"] = std::move(html);
    if (scriptlets.size() > 0)
        out["scriptlets"] = std::move(scriptlets);
    return out.dump(-1);
}

} // namespace browser
