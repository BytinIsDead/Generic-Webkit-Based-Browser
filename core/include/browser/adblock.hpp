// Ad blocking filter-list compiler: turns Adblock Plus / uBlock Origin filter lists into
// WebKit content blocker JSON (the format WKContentRuleList and WebKitUserContentFilter use).
//
// The compiler accepts the subset of ABP syntax that WebKit can express natively:
//   * network filters (||host^, wildcards, separators, | anchors) with resource-type, load-type
//     (first-party / third-party) and domain= options
//   * exception filters (@@...) compiled to ignore-previous-rules
//   * element hiding rules (##selector, domain##selector, ~domain##selector) compiled to
//     css-display-none actions. Scriptlets (+js), procedural selectors, HTML filters and regex
//     filters are skipped because WebKit content blockers cannot run them.
// Rules are de-duplicated, sanitized for the WebKit parser (ASCII, no alternation, valid domains)
// and capped so a list always stays below WebKit's 150,000-rule limit.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace browser {

struct AdblockStats {
    std::size_t lists = 0;
    std::size_t lines = 0;
    std::size_t networkRules = 0;
    std::size_t exceptionRules = 0;
    std::size_t cosmeticRules = 0;
    std::size_t skipped = 0;
    std::size_t truncated = 0;

    std::size_t totalRules() const { return networkRules + exceptionRules + cosmeticRules; }
};

struct AdblockCompileResult {
    bool ok = false;
    std::string error;
    std::string rulesJson = "[]";
    AdblockStats stats;
};

class AdblockCompiler {
public:
    // Upper bounds used while compiling. The sum (149,500) stays below WebKit's 150,000-rule cap.
    // Host-anchored (||host^) rules get most of the network budget; they are the core of
    // EasyList/EasyPrivacy and are compiled before generic path filters.
    static constexpr std::size_t kMaxNetworkRules = 117500;
    static constexpr std::size_t kMaxHostAnchoredRules = 115500;
    static constexpr std::size_t kMaxExceptionRules = 10000;
    static constexpr std::size_t kMaxCosmeticRules = 16000;
    static constexpr std::size_t kMaxGenericCosmeticRules = 6000;
    // Per-site allowlist exceptions appended after all other rules.
    static constexpr std::size_t kMaxAllowlistRules = 400;

    // Adds the text of one filter list (EasyList, EasyPrivacy, uBlock/ABP syntax).
    void addFilterList(const std::string& text);

    // Compiles all added lists to a JSON array of WebKit content blocker rules.
    std::string compileToJson(AdblockStats* stats = nullptr) const;

    std::size_t listCount() const { return lists_.size(); }

private:
    std::vector<std::string> lists_;
};

// Discovers filter list files: optional <dataDir>/filters/*.txt, optional bundledDir/*.txt
// (the browser's built-in lists), plus lists bundled with enabled extensions (uBlock Origin
// layout: assets/ublock/*.min.txt, assets/thirdparties/easylist/*.txt, and any
// <extension>/filters/*.txt). Inside a filters directory uBO-style lists come first, then the
// user's my-filters.txt, then other lists.
std::vector<std::string> discoverFilterLists(const std::string& dataDir, const std::vector<std::string>& extensionDirs,
    const std::string& bundledDir = std::string());

// Stable signature of the discovered list files (paths and contents), used to validate the cache.
std::string filterListsSignature(const std::vector<std::string>& files);

// Reads and compiles filter list files. ok is true with "[]" when there is nothing to compile.
AdblockCompileResult compileAdblockFilterFiles(const std::vector<std::string>& files);

// Joins two JSON content-blocker rule arrays ("[]" or "" act as empty). Invalid input is ignored.
std::string mergeContentBlockerJson(const std::string& first, const std::string& second);

// Builds WebKit content-blocker exception rules (ignore-previous-rules with if-domain) for a
// per-site allowlist. Appended after the blocking rules, they also suppress css-display-none
// stylesheets for the listed domains (and their subdomains). Invalid entries are skipped and
// the count is capped at AdblockCompiler::kMaxAllowlistRules.
std::string buildAllowlistExceptionsJson(const std::vector<std::string>& domains);

} // namespace browser
