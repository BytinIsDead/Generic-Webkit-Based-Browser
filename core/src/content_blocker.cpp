#include "browser/content_blocker.hpp"
#include "browser/url.hpp"
#include "browser/util.hpp"

#include <regex>

namespace browser {

namespace {

bool domainMatches(const std::string& pattern, const std::string& host)
{
    std::string p = util::toLower(pattern);
    std::string h = util::toLower(host);
    if (p.empty())
        return false;
    if (p == "*")
        return true;
    // WebKit content blockers write wildcard domains as "*example.com" (and sometimes "*.example.com").
    if (!p.empty() && p.front() == '*')
        p = p.substr(1);
    if (!p.empty() && p.front() == '.')
        p = p.substr(1);
    if (p.empty())
        return false;
    if (h == p)
        return true;
    return h.size() > p.size() && util::endsWith(h, "." + p);
}

std::string normalizeResourceType(const std::string& type)
{
    std::string t = util::toLower(type);
    if (t == "document" || t == "main_frame" || t == "sub_frame")
        return "document";
    if (t == "stylesheet" || t == "style-sheet" || t == "style")
        return "style-sheet";
    if (t == "image" || t == "imageset")
        return "image";
    if (t == "script")
        return "script";
    if (t == "font")
        return "font";
    if (t == "media")
        return "media";
    if (t == "xmlhttprequest" || t == "fetch" || t == "xhr")
        return "fetch";
    if (t == "svg-document" || t == "svg")
        return "svg-document";
    return "raw";
}

std::vector<std::string> stringList(const Json& value)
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

} // namespace

bool ContentBlocker::loadRules(const Json& json, std::string* error)
{
    const Json* array = nullptr;
    if (json.isArray())
        array = &json;
    else if (json.isObject() && json.at("rules").isArray())
        array = &json.at("rules");
    else {
        if (error)
            *error = "Content blocker rules must be a JSON array";
        return false;
    }
    std::vector<ContentBlockerRule> parsed;
    int index = 0;
    for (const Json& node : array->items()) {
        ++index;
        if (!node.isObject()) {
            if (error)
                *error = "Rule " + std::to_string(index) + " is not an object";
            return false;
        }
        const Json& trigger = node.at("trigger");
        const Json& action = node.at("action");
        if (!trigger.isObject() || !action.isObject()) {
            if (error)
                *error = "Rule " + std::to_string(index) + " needs a trigger and an action";
            return false;
        }
        ContentBlockerRule rule;
        rule.actionType = action.getString("type");
        rule.selector = action.getString("selector");
        if (rule.actionType != "block" && rule.actionType != "block-cookies" && rule.actionType != "css-display-none" && rule.actionType != "ignore-previous-rules") {
            if (error)
                *error = "Rule " + std::to_string(index) + " has an unsupported action type: " + rule.actionType;
            return false;
        }
        if (rule.actionType == "css-display-none" && rule.selector.empty()) {
            if (error)
                *error = "Rule " + std::to_string(index) + " hides nothing (missing selector)";
            return false;
        }
        rule.urlFilter = trigger.getString("url-filter");
        rule.urlFilterCaseSensitive = trigger.getBool("url-filter-is-case-sensitive", false);
        rule.ifDomain = stringList(trigger.at("if-domain"));
        rule.unlessDomain = stringList(trigger.at("unless-domain"));
        rule.resourceTypes = stringList(trigger.at("resource-type"));
        rule.loadTypes = stringList(trigger.at("load-type"));
        if (!rule.urlFilter.empty() && rule.urlFilter != ".*") {
            try {
                std::regex re(rule.urlFilter, rule.urlFilterCaseSensitive ? std::regex::ECMAScript : (std::regex::ECMAScript | std::regex::icase));
                (void)re;
            } catch (const std::regex_error&) {
                if (error)
                    *error = "Rule " + std::to_string(index) + " has an invalid url-filter";
                return false;
            }
        }
        parsed.push_back(std::move(rule));
    }
    rules_ = std::move(parsed);
    return true;
}

bool ContentBlocker::loadFromFile(const std::string& path, std::string* error)
{
    std::string text;
    if (!util::readFile(path, text)) {
        if (error)
            *error = "Cannot read " + path;
        return false;
    }
    std::string parseError;
    Json json = Json::parse(text, &parseError);
    if (!parseError.empty()) {
        if (error)
            *error = parseError;
        return false;
    }
    return loadRules(json, error);
}

ContentBlockerDecision ContentBlocker::evaluate(const std::string& url, const std::string& pageUrl, const std::string& resourceType) const
{
    ContentBlockerDecision decision;
    std::string host = hostFromUrl(url);
    std::string pageHost = hostFromUrl(pageUrl);
    std::string type = normalizeResourceType(resourceType);
    bool thirdParty = !pageHost.empty() && !host.empty() && host != pageHost && !util::endsWith(host, "." + pageHost) && !util::endsWith(pageHost, "." + host);
    std::string lowerUrl = util::toLower(url);

    for (const auto& rule : rules_) {
        bool matches = true;
        if (!rule.urlFilter.empty() && rule.urlFilter != ".*") {
            try {
                std::regex re(rule.urlFilter, rule.urlFilterCaseSensitive ? std::regex::ECMAScript : (std::regex::ECMAScript | std::regex::icase));
                matches = std::regex_search(rule.urlFilterCaseSensitive ? url : lowerUrl, re);
            } catch (const std::regex_error&) {
                matches = false;
            }
        }
        if (!matches)
            continue;
        if (!rule.ifDomain.empty()) {
            bool any = false;
            for (const auto& domain : rule.ifDomain) {
                if (domainMatches(domain, pageHost) || domainMatches(domain, host)) {
                    any = true;
                    break;
                }
            }
            if (!any)
                continue;
        }
        if (!rule.unlessDomain.empty()) {
            bool excluded = false;
            for (const auto& domain : rule.unlessDomain) {
                if (domainMatches(domain, pageHost) || domainMatches(domain, host)) {
                    excluded = true;
                    break;
                }
            }
            if (excluded)
                continue;
        }
        if (!rule.resourceTypes.empty()) {
            bool any = false;
            for (const auto& rt : rule.resourceTypes) {
                if (normalizeResourceType(rt) == type) {
                    any = true;
                    break;
                }
            }
            if (!any)
                continue;
        }
        if (!rule.loadTypes.empty()) {
            bool any = false;
            for (const auto& lt : rule.loadTypes) {
                std::string l = util::toLower(lt);
                if ((l == "third-party" && thirdParty) || (l == "first-party" && !thirdParty)) {
                    any = true;
                    break;
                }
            }
            if (!any)
                continue;
        }

        if (rule.actionType == "ignore-previous-rules") {
            decision.blocked = false;
            decision.hiddenSelectors.clear();
            return decision;
        }
        if (rule.actionType == "block" || rule.actionType == "block-cookies") {
            decision.blocked = true;
        } else if (rule.actionType == "css-display-none") {
            if (!rule.selector.empty())
                decision.hiddenSelectors.push_back(rule.selector);
        }
    }
    return decision;
}

bool ContentBlocker::shouldBlock(const std::string& url, const std::string& pageUrl, const std::string& resourceType) const
{
    return evaluate(url, pageUrl, resourceType).blocked;
}

std::string ContentBlocker::cssForPage(const std::string& pageUrl) const
{
    // Rules with a url-filter are applied natively where the engine supports content filters.
    std::string css;
    for (const auto& rule : rules_) {
        if (rule.actionType != "css-display-none" || rule.selector.empty())
            continue;
        if (!rule.urlFilter.empty() && rule.urlFilter != ".*")
            continue;
        std::string host = hostFromUrl(pageUrl);
        if (!rule.ifDomain.empty()) {
            bool any = false;
            for (const auto& domain : rule.ifDomain) {
                if (domainMatches(domain, host)) {
                    any = true;
                    break;
                }
            }
            if (!any)
                continue;
        }
        bool excluded = false;
        for (const auto& domain : rule.unlessDomain) {
            if (domainMatches(domain, host)) {
                excluded = true;
                break;
            }
        }
        if (excluded)
            continue;
        css += rule.selector + " { display: none !important; }\n";
    }
    return css;
}

std::string ContentBlocker::rulesJson() const
{
    Json array = Json::array();
    for (const auto& rule : rules_) {
        Json node = Json::object();
        Json trigger = Json::object();
        trigger["url-filter"] = rule.urlFilter.empty() ? ".*" : rule.urlFilter;
        if (rule.urlFilterCaseSensitive)
            trigger["url-filter-is-case-sensitive"] = true;
        if (!rule.ifDomain.empty()) {
            Json domains = Json::array();
            for (const auto& d : rule.ifDomain)
                domains.push(d);
            trigger["if-domain"] = std::move(domains);
        }
        if (!rule.unlessDomain.empty()) {
            Json domains = Json::array();
            for (const auto& d : rule.unlessDomain)
                domains.push(d);
            trigger["unless-domain"] = std::move(domains);
        }
        if (!rule.resourceTypes.empty()) {
            Json types = Json::array();
            for (const auto& t : rule.resourceTypes)
                types.push(normalizeResourceType(t));
            trigger["resource-type"] = std::move(types);
        }
        if (!rule.loadTypes.empty()) {
            Json types = Json::array();
            for (const auto& t : rule.loadTypes) {
                std::string l = util::toLower(t);
                types.push(std::string(l == "first-party" ? "first-party" : "third-party"));
            }
            trigger["load-type"] = std::move(types);
        }
        Json action = Json::object();
        action["type"] = rule.actionType;
        if (rule.actionType == "css-display-none")
            action["selector"] = rule.selector;
        node["trigger"] = std::move(trigger);
        node["action"] = std::move(action);
        array.push(std::move(node));
    }
    return array.dump(-1);
}

} // namespace browser
