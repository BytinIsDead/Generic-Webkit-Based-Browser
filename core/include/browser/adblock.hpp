// Ad blocking filter-list compiler: turns Adblock Plus / uBlock Origin filter lists into
// WebKit content blocker JSON (the format WKContentRuleList and WebKitUserContentFilter use)
// plus an "extended rules" JSON for the in-page engine (procedural cosmetic filters, style
// filters, HTML filters, scriptlets and their exceptions).
//
// Supported uBO / ABP syntax:
//   * network filters (||host^, wildcards, separators, | anchors, /regex/) with resource-type
//     options (script, image, stylesheet/css, font, media, object, xmlhttprequest/xhr,
//     websocket, ping/beacon, document, subdocument/frame, popup, other), negated types,
//     load-type (first-party/third-party), domain=/from=, match-case and important
//   * exception filters (@@...) compiled to ignore-previous-rules; $document exceptions on a
//     host become site-wide allowlist rules; $elemhide/$generichide/$specifichide exceptions
//     are honored by the extended engine
//   * cosmetic filters (##selector, domain##selector, ~domain##selector), cosmetic
//     exceptions (#@#), ABP extended selectors (#?#), procedural operators (:has-text,
//     :matches-css, :upward, :xpath, :nth-ancestor, :matches-attr, :matches-path, :remove,
//     :style, ...), style filters (#$#, ##selector:style(...)), HTML filters (##^selector),
//     scriptlets (##+js(name, args...)) and AdGuard scriptlet syntax (#%#//scriptlet(...))
//   * hosts-file lines (0.0.0.0 domain, 127.0.0.1 domain, :: domain)
//   * $badfilter removes the matching rule from the lists
// Rules are de-duplicated, sanitized for the WebKit parser (ASCII, no alternation, valid domains)
// and capped so a list always stays below WebKit's 150,000-rule limit. Options that WebKit
// content blockers cannot express (redirect=, removeparam, csp=, to=, denyallow=, method=,
// strict1p/strict3p, ...) are counted in stats.extendedNetworkRules and do not produce a
// broader blocking rule.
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

    // Extended (in-page) engine rules: procedural cosmetic filters, style filters, HTML
    // filters, scriptlets, cosmetic exceptions and document/elemhide exceptions.
    std::size_t extendedCssRules = 0;
    std::size_t proceduralRules = 0;
    std::size_t styleRules = 0;
    std::size_t htmlRules = 0;
    std::size_t scriptletRules = 0;
    std::size_t cosmeticExceptionRules = 0;
    std::size_t scriptletExceptionRules = 0;
    // Network filters that WebKit content blockers cannot express (regex, redirect=, ...),
    // hosts-file lines converted to network filters, and rules removed by $badfilter.
    std::size_t extendedNetworkRules = 0;
    std::size_t hostsRules = 0;
    std::size_t badfilterRules = 0;

    // WebKit content-blocker rule count (network + exceptions + cosmetic css-display-none).
    std::size_t totalRules() const { return networkRules + exceptionRules + cosmeticRules; }
    // Rules handled by the extended in-page engine.
    std::size_t extendedTotalRules() const
    {
        return extendedCssRules + proceduralRules + styleRules + htmlRules + scriptletRules
            + cosmeticExceptionRules + scriptletExceptionRules;
    }
};

struct AdblockCompileResult {
    bool ok = false;
    std::string error;
    // WebKit content blocker JSON array.
    std::string rulesJson = "[]";
    // Extended rules JSON: {"version":1,"rules":[{"type":"css|procedural|style|html|scriptlet|...",...}]}
    std::string extendedJson = "{}";
    AdblockStats stats;
};

class AdblockCompiler {
public:
    // Upper bounds used while compiling. The sum (149,000) stays below WebKit's
    // 150,000-rule cap (Settings allowlist exceptions add at most 400 more).
    static constexpr std::size_t kMaxNetworkRules = 120000;
    static constexpr std::size_t kMaxHostAnchoredRules = 116000;
    static constexpr std::size_t kMaxExceptionRules = 10000;
    static constexpr std::size_t kMaxCosmeticRules = 14000;
    static constexpr std::size_t kMaxGenericCosmeticRules = 5000;
    // Extended engine caps.
    static constexpr std::size_t kMaxExtendedCssRules = 12000;
    static constexpr std::size_t kMaxProceduralRules = 12000;
    static constexpr std::size_t kMaxStyleRules = 6000;
    static constexpr std::size_t kMaxHtmlRules = 3000;
    static constexpr std::size_t kMaxScriptletRules = 12000;
    static constexpr std::size_t kMaxCosmeticExceptionRules = 6000;
    static constexpr std::size_t kMaxExtendedTotalRules = 60000;

    // Adds the text of one filter list (EasyList, EasyPrivacy, uBlock/ABP syntax).
    void addFilterList(const std::string& text);

    // Compiles all added lists to a JSON array of WebKit content blocker rules.
    std::string compileToJson(AdblockStats* stats = nullptr) const;

    // Compiles the WebKit content-blocker JSON and the extended rules JSON in one pass.
    void compile(AdblockCompileResult& result) const;

    std::size_t listCount() const { return lists_.size(); }

private:
    std::vector<std::string> lists_;
};

// Parsed extended rules (procedural/cosmetic/style/HTML filters, scriptlets and their
// exceptions). The frontend loads this once and asks for the rules that apply to a host, so
// each page only receives a small document-start script for its own domain.
class ExtendedBlocker {
public:
    bool loadJson(const std::string& json);
    void clear();
    bool empty() const { return rules_.empty(); }
    std::size_t ruleCount() const { return rules_.size(); }
    // Compact JSON with the work that applies to host after host matching, cosmetic
    // exceptions and hide controls ($elemhide/$generichide/$specifichide) are resolved here.
    // Hiding CSS is prebuilt as "cssS"/"cssG" selector-list strings so the page script never
    // iterates every selector. Hosts that only need CSS get a "lite":1 payload, emitted as the
    // first JSON member so blockerStartJs can dispatch on it without parsing the CSS text; it is
    // handled by the small resources/js/blocker-lite.js bootstrap, not the full blocker engine.
    // Returns "{}" when nothing is left for the page (for example only exceptions or hide
    // controls), so no document-start script is injected.
    std::string rulesJsonForHost(const std::string& host) const;
    // True when host matches a domain pattern: plain domains match the domain and its
    // subdomains; a leading "*." is accepted; "*" labels (for example "example.*") match
    // one or more labels.
    static bool domainMatches(const std::string& host, const std::string& pattern);

    // Canonical scriptlet names implemented by the page engine ("" when unsupported).
    static std::string canonicalScriptlet(const std::string& rawName);

private:
    struct Rule {
        std::string type; // css | procedural | style | html | scriptlet | cosmeticException |
                          // scriptletException | elemhide | generichide | specifichide | document
        std::vector<std::string> include;
        std::vector<std::string> exclude;
        std::string selector;
        std::string raw;
        std::string css;
        std::string scriptlet;
        std::vector<std::string> args;
    };
    std::vector<Rule> rules_;
};

// Discovers filter list files: optional <dataDir>/filters/*.txt, optional bundledDir/*.txt
// (the browser's built-in lists), plus lists bundled with enabled extensions (uBlock Origin
// layout: assets/ublock/*.min.txt, assets/thirdparties/easylist/*.txt, and any
// <extension>/filters/*.txt). Inside a filters directory uBO-style lists come first, then the
// user's my-filters.txt, then other lists.
std::vector<std::string> discoverFilterLists(const std::string& dataDir, const std::vector<std::string>& extensionDirs,
    const std::string& bundledDir = std::string());

// Stable signature of the discovered list files (paths and contents) and the compiler
// version, used to validate the cache.
std::string filterListsSignature(const std::vector<std::string>& files);

// Reads and compiles filter list files. ok is true with "[]" when there is nothing to compile.
AdblockCompileResult compileAdblockFilterFiles(const std::vector<std::string>& files);

// Joins two JSON content-blocker rule arrays ("[]" or "" act as empty). Invalid input is ignored.
std::string mergeContentBlockerJson(const std::string& first, const std::string& second);

// Builds WebKit content-blocker exception rules (ignore-previous-rules with if-domain) for a
// per-site allowlist. Appended after the blocking rules, they suppress blocking for the listed
// domains (and their subdomains). Invalid entries are skipped and the count is capped at
// kMaxBlockerAllowlistEntries (Settings).
std::string buildAllowlistExceptionsJson(const std::vector<std::string>& domains);

} // namespace browser
