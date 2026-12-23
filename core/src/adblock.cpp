#include "browser/adblock.hpp"
#include "browser/json.hpp"
#include "browser/settings.hpp"
#include "browser/util.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <set>
#include <unordered_set>

namespace browser {

namespace {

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

// Escapes regex metacharacters in a literal run. The WebKit URL filter parser supports literals,
// ".", character classes, groups, "?" "*" "+" quantifiers and "^"/"$" assertions, but no
// alternation, backreferences or arbitrary repetition counts.
std::string escapeRegexLiteral(const std::string& text)
{
    static const char* specials = ".+?()[]{}^$|\\";
    std::string out;
    out.reserve(text.size() + 8);
    for (char c : text) {
        if (std::strchr(specials, c))
            out.push_back('\\');
        out.push_back(c);
    }
    return out;
}

// ABP separator (^): any character that is not a letter, digit, "_", "-", "." or "%".
constexpr const char* kSeparatorRegex = "[^a-zA-Z0-9_.%-]";

// Converts one ABP/uBO network pattern to a WebKit url-filter regex. Returns "" when the pattern
// is unsupported (regex filters, non-ASCII, empty).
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
        if (part.empty() || part[0] == '*' || part.find('*') != std::string::npos)
            return false;
        part = util::toLower(part);
        if (!isValidDomain(part))
            return false;
        std::string webkitDomain = "*" + part;
        std::vector<std::string>& target = negative ? exclude : include;
        if (std::find(target.begin(), target.end(), webkitDomain) == target.end())
            target.push_back(webkitDomain);
    }
    return true;
}

struct NetworkOptions {
    std::vector<std::string> includeDomains;
    std::vector<std::string> excludeDomains;
    std::vector<std::string> resourceTypes;
    std::vector<std::string> loadTypes;
    bool important = false;
};

bool addResourceType(const std::string& name, std::vector<std::string>& types)
{
    std::string type;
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
    else if (name == "xmlhttprequest" || name == "xhr" || name == "websocket" || name == "other" || name == "ping" || name == "beacon" || name == "object" || name == "object-subrequest")
        type = "raw";
    else if (name == "subdocument" || name == "frame" || name == "document" || name == "doc")
        type = "document";
    else
        return false;
    if (std::find(types.begin(), types.end(), type) == types.end())
        types.push_back(type);
    return true;
}

bool parseNetworkOptions(const std::string& optionsText, NetworkOptions& options)
{
    for (const std::string& raw : util::split(optionsText, ',')) {
        std::string opt = util::trim(raw);
        if (opt.empty())
            return false;
        std::string lower = util::toLower(opt);
        if (lower.rfind("domain=", 0) == 0 || lower.rfind("from=", 0) == 0) {
            std::size_t eq = lower.find('=');
            std::string value = util::toLower(opt.substr(eq + 1));
            if (!parseDomainList(value, '|', options.includeDomains, options.excludeDomains))
                return false;
            continue;
        }
        if (lower == "third-party" || lower == "3p") {
            if (std::find(options.loadTypes.begin(), options.loadTypes.end(), std::string("third-party")) == options.loadTypes.end())
                options.loadTypes.push_back("third-party");
            continue;
        }
        if (lower == "first-party" || lower == "1p" || lower == "~third-party") {
            if (std::find(options.loadTypes.begin(), options.loadTypes.end(), std::string("first-party")) == options.loadTypes.end())
                options.loadTypes.push_back("first-party");
            continue;
        }
        if (lower == "important") {
            options.important = true;
            continue;
        }
        if (lower == "all") {
            continue; // no resource-type restriction
        }
        if (!lower.empty() && lower[0] == '~')
            return false; // negated resource types / load types cannot be expressed safely
        // Known-positive resource types.
        std::vector<std::string> probe;
        if (addResourceType(lower, probe)) {
            for (const auto& t : probe) {
                if (std::find(options.resourceTypes.begin(), options.resourceTypes.end(), t) == options.resourceTypes.end())
                    options.resourceTypes.push_back(t);
            }
            continue;
        }
        // Everything else (redirect, csp, removeparam, popup, match-case, badfilter, generichide,
        // elemhide, ...) is skipped so the blocking rule never gets broader than intended.
        return false;
    }
    return true;
}

struct CompiledRule {
    std::string action; // block | ignore-previous-rules | css-display-none
    std::string selector;
    std::string urlFilter;
    std::vector<std::string> ifDomains;
    std::vector<std::string> unlessDomains;
    std::vector<std::string> resourceTypes;
    std::vector<std::string> loadTypes;

    std::string key() const
    {
        std::string out = action;
        out += '\x1f';
        out += selector;
        out += '\x1f';
        out += urlFilter;
        out += '\x1f';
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

bool isCosmeticLine(const std::string& line, std::size_t& markerPos, std::string& kind)
{
    static const char* markers[] = { "#@#", "#?#", "#@?#", "#$#", "#@$#", "#%#", "#@%#", "##" };
    for (const char* marker : markers) {
        std::size_t pos = line.find(marker);
        if (pos != std::string::npos) {
            markerPos = pos;
            kind = marker;
            return true;
        }
    }
    return false;
}

bool selectorIsUnsupported(const std::string& selector)
{
    if (selector.empty() || selector.size() > kMaxSelectorLength || selector == "#")
        return true;
    if (selector[0] == '^' || selector[0] == '+')
        return true; // uBO HTML filters and scriptlet syntax
    if (selector.find('{') != std::string::npos || selector.find('}') != std::string::npos)
        return true;
    static const char* unsupported[] = {
        "+js(", ":has-text(", ":xpath(", ":upward(", ":remove(", ":style(", ":matches-", ":nth-ancestor(",
        ":min-text-length(", ":watch-attr(", ":others(", ":if(", ":if-not(", ":spath(", ":shadow(",
        ":contains(", ":properties(", ":append(", ":prepend(", ":matches-attr(", ":matches-path(",
        ":matches-prop(", ":matches-media(", ":matches-css(", ":matches-css-before(", ":matches-css-after("
    };
    for (const char* token : unsupported) {
        if (selector.find(token) != std::string::npos)
            return true;
    }
    return false;
}

struct Accumulator {
    std::vector<CompiledRule> blocks;      // host-anchored (||host...) rules, kept first
    std::vector<CompiledRule> blocksOther; // path / keyword rules, fill the remaining cap
    std::vector<CompiledRule> cosmetics;
    std::vector<CompiledRule> genericCosmetics;
    std::vector<CompiledRule> exceptions;
    std::unordered_set<std::string> seen;
    AdblockStats stats;

    bool addUnique(CompiledRule rule, std::vector<CompiledRule>& target, std::size_t cap)
    {
        if (target.size() >= cap) {
            ++stats.truncated;
            return false;
        }
        if (!seen.insert(rule.key()).second) {
            ++stats.skipped;
            return false;
        }
        target.push_back(std::move(rule));
        return true;
    }

    std::size_t networkCount() const { return blocks.size() + blocksOther.size(); }
};

void addNetworkRule(Accumulator& acc, bool exception, const std::string& pattern, const std::string& optionsText)
{
    std::string urlFilter = convertNetworkPattern(pattern);
    if (urlFilter.empty()) {
        ++acc.stats.skipped;
        return;
    }
    NetworkOptions options;
    if (!optionsText.empty() && !parseNetworkOptions(optionsText, options)) {
        ++acc.stats.skipped;
        return;
    }

    CompiledRule base;
    base.urlFilter = urlFilter;
    base.resourceTypes = options.resourceTypes;
    base.loadTypes = options.loadTypes;

    if (exception) {
        if (!options.includeDomains.empty() && !options.excludeDomains.empty()) {
            ++acc.stats.skipped; // WebKit allows one domain condition per rule
            return;
        }
        CompiledRule rule = base;
        rule.action = "ignore-previous-rules";
        rule.ifDomains = options.includeDomains;
        rule.unlessDomains = options.excludeDomains;
        if (acc.addUnique(std::move(rule), acc.exceptions, AdblockCompiler::kMaxExceptionRules))
            ++acc.stats.exceptionRules;
        return;
    }

    // Host-anchored rules are the core of EasyList/EasyPrivacy and are kept before broad path
    // filters. When both allowed and excluded domains are present, block when the allowed domain
    // matches and emit a matching ignore-previous-rules rule for the excluded domains (appended
    // after all blocking and cosmetic rules, so the exclusion wins for load this URL).
    bool hostAnchored = pattern.rfind("||", 0) == 0;
    std::vector<CompiledRule>& target = hostAnchored ? acc.blocks : acc.blocksOther;
    // Host-anchored rules use most of the network budget; path filters get the rest.
    const std::size_t cap = hostAnchored ? AdblockCompiler::kMaxHostAnchoredRules
                                         : (AdblockCompiler::kMaxNetworkRules - AdblockCompiler::kMaxHostAnchoredRules);
    if (target.size() >= cap) {
        ++acc.stats.truncated;
        return;
    }
    if (!options.includeDomains.empty() && !options.excludeDomains.empty()) {
        CompiledRule block = base;
        block.action = "block";
        block.ifDomains = options.includeDomains;
        if (acc.addUnique(block, target, cap)) {
            ++acc.stats.networkRules;
            CompiledRule cancel = base;
            cancel.action = "ignore-previous-rules";
            cancel.ifDomains = options.excludeDomains;
            if (acc.addUnique(std::move(cancel), acc.exceptions, AdblockCompiler::kMaxExceptionRules))
                ++acc.stats.exceptionRules;
        }
        return;
    }

    CompiledRule rule = base;
    rule.action = "block";
    rule.ifDomains = options.includeDomains;
    rule.unlessDomains = options.excludeDomains;
    if (acc.addUnique(std::move(rule), target, cap))
        ++acc.stats.networkRules;
}

void addCosmeticRule(Accumulator& acc, const std::string& domainPart, const std::string& selectorRaw)
{
    std::string selector = util::trim(selectorRaw);
    if (selectorIsUnsupported(selector)) {
        ++acc.stats.skipped;
        return;
    }
    std::vector<std::string> include;
    std::vector<std::string> exclude;
    if (!domainPart.empty() && !parseDomainList(domainPart, ',', include, exclude)) {
        ++acc.stats.skipped;
        return;
    }
    if (!include.empty() && !exclude.empty()) {
        ++acc.stats.skipped; // WebKit allows only one condition per rule
        return;
    }
    CompiledRule rule;
    rule.action = "css-display-none";
    rule.selector = selector;
    rule.urlFilter = ".*";
    rule.ifDomains = include;
    rule.unlessDomains = exclude;
    if (include.empty() && exclude.empty()) {
        if (acc.addUnique(std::move(rule), acc.genericCosmetics, AdblockCompiler::kMaxGenericCosmeticRules))
            ++acc.stats.cosmeticRules;
    } else {
        if (acc.addUnique(std::move(rule), acc.cosmetics, AdblockCompiler::kMaxCosmeticRules))
            ++acc.stats.cosmeticRules;
    }
}

void processLine(Accumulator& acc, const std::string& rawLine)
{
    std::string line = rawLine;
    if (!line.empty() && line.back() == '\r')
        line.pop_back();
    line = util::trim(line);
    if (line.empty())
        return;
    ++acc.stats.lines;
    if (line[0] == '!' || line[0] == '[')
        return;

    std::size_t markerPos = 0;
    std::string marker;
    if (isCosmeticLine(line, markerPos, marker)) {
        if (marker != "##") {
            ++acc.stats.skipped; // cosmetic exceptions, procedural/scriptlet/HTML/style filters
            return;
        }
        std::string domainPart = line.substr(0, markerPos);
        std::string selector = line.substr(markerPos + 2);
        addCosmeticRule(acc, util::toLower(domainPart), selector);
        return;
    }
    if (line[0] == '#')
        return; // hosts-file style comment line

    bool exception = false;
    std::string rest = line;
    if (rest.rfind("@@", 0) == 0) {
        exception = true;
        rest.erase(0, 2);
    }
    if (rest.empty() || rest[0] == '$') {
        ++acc.stats.skipped; // options without a pattern
        return;
    }
    std::string pattern = rest;
    std::string optionsText;
    std::size_t dollar = rest.rfind('$');
    if (dollar != std::string::npos && dollar > 0) {
        std::string candidate = rest.substr(dollar + 1);
        // ABP/uBO option names start with a letter (script, xhr, domain, ...), optionally
        // negated with '~'. Option values may contain ':', '/', escaped characters and so on.
        char first = candidate.empty() ? '\0' : candidate[0];
        bool looksLikeOptions = isAsciiAlphaNum(first) || first == '~';
        if (looksLikeOptions) {
            pattern = rest.substr(0, dollar);
            optionsText = candidate;
        }
    }
    if (pattern.empty()) {
        ++acc.stats.skipped;
        return;
    }
    addNetworkRule(acc, exception, pattern, optionsText);
}

Json ruleToJson(const CompiledRule& rule)
{
    Json node = Json::object();
    Json trigger = Json::object();
    trigger["url-filter"] = rule.urlFilter;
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

} // namespace

void AdblockCompiler::addFilterList(const std::string& text)
{
    if (text.empty())
        return;
    lists_.push_back(text);
}

std::string AdblockCompiler::compileToJson(AdblockStats* stats) const
{
    Accumulator acc;
    for (const auto& list : lists_) {
        std::size_t pos = 0;
        while (pos <= list.size()) {
            std::size_t end = list.find('\n', pos);
            if (end == std::string::npos)
                end = list.size();
            processLine(acc, list.substr(pos, end - pos));
            if (end == list.size())
                break;
            pos = end + 1;
        }
    }
    acc.stats.lists = lists_.size();

    Json array = Json::array();
    for (const auto& rule : acc.blocks)
        array.push(ruleToJson(rule));
    for (const auto& rule : acc.blocksOther)
        array.push(ruleToJson(rule));
    for (const auto& rule : acc.cosmetics)
        array.push(ruleToJson(rule));
    for (const auto& rule : acc.genericCosmetics)
        array.push(ruleToJson(rule));
    for (const auto& rule : acc.exceptions)
        array.push(ruleToJson(rule));

    if (stats)
        *stats = acc.stats;
    return array.dump(-1);
}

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
    std::string digest;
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
    result.rulesJson = compiler.compileToJson(&result.stats);
    result.stats.lists = compiler.listCount();
    result.ok = true;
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

} // namespace browser
