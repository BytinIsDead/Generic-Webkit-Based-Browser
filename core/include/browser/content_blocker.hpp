// Content blocker rules in the WebKit content blocker JSON format.
// Rules can be handed to WKContentRuleList (Apple) or WebKitUserContentFilter
// (WebKitGTK/WPE), or evaluated directly by this class for requests that the
// engine cannot filter natively (main frame navigation, CSS hiding).
#pragma once

#include "browser/json.hpp"

#include <string>
#include <vector>

namespace browser {

struct ContentBlockerRule {
    std::string actionType; // block | block-cookies | css-display-none | ignore-previous-rules
    std::string selector;
    std::string urlFilter;
    bool urlFilterCaseSensitive = false;
    std::vector<std::string> ifDomain;
    std::vector<std::string> unlessDomain;
    std::vector<std::string> resourceTypes;
    std::vector<std::string> loadTypes;
};

struct ContentBlockerDecision {
    bool blocked = false;
    std::vector<std::string> hiddenSelectors;
};

class ContentBlocker {
public:
    // Parses an array of rules (or an object with a "rules" array). Returns false and sets error on failure.
    bool loadRules(const Json& json, std::string* error = nullptr);
    bool loadFromFile(const std::string& path, std::string* error = nullptr);
    std::size_t ruleCount() const { return rules_.size(); }
    const std::vector<ContentBlockerRule>& rules() const { return rules_; }

    ContentBlockerDecision evaluate(const std::string& url, const std::string& pageUrl, const std::string& resourceType) const;
    bool shouldBlock(const std::string& url, const std::string& pageUrl, const std::string& resourceType = "document") const;
    std::string cssForPage(const std::string& pageUrl) const;
    // Normalized rules JSON (suitable for WKContentRuleList / WebKitUserContentFilter).
    std::string rulesJson() const;

private:
    std::vector<ContentBlockerRule> rules_;
};

} // namespace browser
