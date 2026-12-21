#include "browser/url.hpp"
#include "browser/util.hpp"

#include <algorithm>
#include <cctype>

namespace browser {

namespace {

bool isSchemeChar(char c, bool first)
{
    unsigned char u = static_cast<unsigned char>(c);
    if (std::isalpha(u))
        return true;
    if (first)
        return false;
    return std::isdigit(u) || c == '+' || c == '-' || c == '.';
}

std::string extractScheme(const std::string& text)
{
    std::size_t colon = text.find(':');
    if (colon == std::string::npos || colon == 0)
        return std::string();
    for (std::size_t i = 0; i < colon; ++i) {
        if (!isSchemeChar(text[i], i == 0))
            return std::string();
    }
    return util::toLower(text.substr(0, colon));
}

bool isIpv4(const std::string& host)
{
    int parts = 0;
    std::string current;
    for (char c : host) {
        if (c == '.') {
            if (current.empty() || current.size() > 3)
                return false;
            for (char d : current) {
                if (!std::isdigit(static_cast<unsigned char>(d)))
                    return false;
            }
            if (std::stoi(current) > 255)
                return false;
            ++parts;
            current.clear();
        } else {
            current.push_back(c);
        }
    }
    if (current.empty() || current.size() > 3)
        return false;
    for (char d : current) {
        if (!std::isdigit(static_cast<unsigned char>(d)))
            return false;
    }
    if (std::stoi(current) > 255)
        return false;
    return parts == 3;
}

// Returns the scheme to prepend when the text looks like a host, or "" when it is not a host.
std::string schemeForBareHost(const std::string& text)
{
    std::string authority = text.substr(0, text.find_first_of("/?#"));
    if (authority.empty())
        return std::string();
    for (char c : authority) {
        if (static_cast<unsigned char>(c) > 0x7F)
            return std::string();
    }
    std::string host = authority;
    std::string port;
    if (!host.empty() && host.front() == '[') {
        // IPv6 literal, optionally with a port.
        std::size_t close = host.find(']');
        if (close == std::string::npos)
            return std::string();
        if (close + 1 < host.size() && host[close + 1] == ':')
            port = host.substr(close + 2);
        host = host.substr(1, close - 1);
        for (char c : port) {
            if (!std::isdigit(static_cast<unsigned char>(c)))
                return std::string();
        }
        if (host.find(':') == std::string::npos)
            return std::string();
        for (char c : host) {
            if (!std::isxdigit(static_cast<unsigned char>(c)) && c != ':' && c != '.')
                return std::string();
        }
        return "http://";
    }
    std::size_t colon = host.rfind(':');
    if (colon != std::string::npos) {
        port = host.substr(colon + 1);
        host = host.substr(0, colon);
        if (port.empty() || port.size() > 5)
            return std::string();
        for (char c : port) {
            if (!std::isdigit(static_cast<unsigned char>(c)))
                return std::string();
        }
    }
    if (host.empty())
        return std::string();
    for (char c : host) {
        unsigned char u = static_cast<unsigned char>(c);
        if (!(std::isalnum(u) || c == '-' || c == '.' || c == '_'))
            return std::string();
    }
    if (host.front() == '.' || host.back() == '.' || host.find("..") != std::string::npos)
        return std::string();
    std::string lower = util::toLower(host);
    if (lower == "localhost" || util::endsWith(lower, ".localhost"))
        return "http://";
    if (isIpv4(lower))
        return "http://";
    if (lower.find('.') == std::string::npos)
        return std::string();
    std::string lastLabel = lower.substr(lower.rfind('.') + 1);
    if (lastLabel.size() < 2)
        return std::string();
    if (std::all_of(lastLabel.begin(), lastLabel.end(), [](unsigned char c) { return std::isdigit(c); }))
        return std::string();
    return "https://";
}

} // namespace

ParsedUrl parseUrl(const std::string& url)
{
    ParsedUrl result;
    std::string rest = util::trim(url);
    if (rest.empty())
        return result;
    std::size_t hash = rest.find('#');
    if (hash != std::string::npos) {
        result.fragment = rest.substr(hash + 1);
        rest = rest.substr(0, hash);
    }
    std::size_t question = rest.find('?');
    if (question != std::string::npos) {
        result.query = rest.substr(question + 1);
        rest = rest.substr(0, question);
    }
    result.scheme = extractScheme(rest);
    if (result.scheme.empty()) {
        result.path = rest;
        result.valid = false;
        return result;
    }
    rest = rest.substr(result.scheme.size() + 1);
    result.valid = true;
    if (util::startsWith(rest, "//")) {
        rest = rest.substr(2);
        std::size_t slash = rest.find('/');
        std::string authority = slash == std::string::npos ? rest : rest.substr(0, slash);
        result.path = slash == std::string::npos ? "/" : rest.substr(slash);
        std::size_t at = authority.rfind('@');
        if (at != std::string::npos) {
            result.userInfo = authority.substr(0, at);
            authority = authority.substr(at + 1);
        }
        if (!authority.empty() && authority.front() == '[') {
            std::size_t close = authority.find(']');
            if (close != std::string::npos) {
                result.host = util::toLower(authority.substr(0, close + 1));
                if (close + 1 < authority.size() && authority[close + 1] == ':')
                    result.port = std::atoi(authority.substr(close + 2).c_str());
            } else {
                result.host = util::toLower(authority);
            }
        } else {
            std::size_t colon = authority.rfind(':');
            if (colon != std::string::npos) {
                result.host = util::toLower(authority.substr(0, colon));
                result.port = std::atoi(authority.substr(colon + 1).c_str());
            } else {
                result.host = util::toLower(authority);
            }
        }
    } else {
        result.path = rest;
    }
    if (result.path.empty())
        result.path = "/";
    return result;
}

std::string searchUrl(SearchEngine engine, const std::string& query)
{
    std::string q = util::urlEncode(query);
    switch (engine) {
    case SearchEngine::DuckDuckGo: return "https://duckduckgo.com/?q=" + q + "&ia=web";
    case SearchEngine::Bing: return "https://www.bing.com/search?q=" + q;
    case SearchEngine::Brave: return "https://search.brave.com/search?q=" + q;
    case SearchEngine::Ecosia: return "https://www.ecosia.org/search?q=" + q;
    case SearchEngine::Startpage: return "https://www.startpage.com/sp/search?query=" + q;
    case SearchEngine::Google:
    default: return "https://www.google.com/search?q=" + q;
    }
}

std::string searchEngineId(SearchEngine engine)
{
    switch (engine) {
    case SearchEngine::DuckDuckGo: return "duckduckgo";
    case SearchEngine::Bing: return "bing";
    case SearchEngine::Brave: return "brave";
    case SearchEngine::Ecosia: return "ecosia";
    case SearchEngine::Startpage: return "startpage";
    case SearchEngine::Google:
    default: return "google";
    }
}

std::string searchEngineName(SearchEngine engine)
{
    switch (engine) {
    case SearchEngine::DuckDuckGo: return "DuckDuckGo";
    case SearchEngine::Bing: return "Bing";
    case SearchEngine::Brave: return "Brave Search";
    case SearchEngine::Ecosia: return "Ecosia";
    case SearchEngine::Startpage: return "Startpage";
    case SearchEngine::Google:
    default: return "Google";
    }
}

SearchEngine parseSearchEngine(const std::string& id, bool* known)
{
    std::string lower = util::toLower(id);
    if (known)
        *known = true;
    if (lower == "duckduckgo" || lower == "ddg")
        return SearchEngine::DuckDuckGo;
    if (lower == "bing")
        return SearchEngine::Bing;
    if (lower == "brave")
        return SearchEngine::Brave;
    if (lower == "ecosia")
        return SearchEngine::Ecosia;
    if (lower == "startpage")
        return SearchEngine::Startpage;
    if (lower == "google")
        return SearchEngine::Google;
    if (known)
        *known = false;
    return SearchEngine::Google;
}

AddressInput classifyInput(const std::string& text, SearchEngine engine)
{
    AddressInput result;
    std::string value = util::trim(text);
    if (value.empty() || value == kStartPageUrl) {
        result.kind = InputKind::StartPage;
        result.url = kStartPageUrl;
        return result;
    }

    auto asSearch = [&]() {
        result.kind = InputKind::Search;
        result.query = value;
        result.url = searchUrl(engine, value);
        result.display = value;
        return result;
    };

    std::string scheme = extractScheme(value);
    bool hasWhitespace = std::any_of(value.begin(), value.end(), [](unsigned char c) { return std::isspace(c); });

    // "example.com:8080" and "localhost:3000/path" are host:port, not scheme URLs.
    bool digitAfterColon = !scheme.empty() && value.size() > scheme.size() + 1 && std::isdigit(static_cast<unsigned char>(value[scheme.size() + 1]));
    if (!scheme.empty() && !hasWhitespace && !digitAfterColon) {
        static const char* knownSchemes[] = { "http", "https", "ftp", "file", "about", "safari-ext", "safari-start", "view-source", "blob", "ws", "wss", "mailto", "tel" };
        bool known = false;
        for (const char* s : knownSchemes) {
            if (scheme == s) {
                known = true;
                break;
            }
        }
        // Never run javascript:/data: text typed by the user in the address bar.
        if (scheme == "javascript" || scheme == "data" || scheme == "vbscript")
            return asSearch();
        if (known) {
            if ((scheme == "http" || scheme == "https") && hostFromUrl(value).empty())
                return asSearch();
            if (scheme == "about" && value != kStartPageUrl && value.rfind("about:", 0) != 0)
                return asSearch();
            result.kind = InputKind::Url;
            result.url = value;
            result.display = value;
            return result;
        }
        // Unknown scheme: treat "name://..." or "name:..." as a custom scheme URL if it looks structured.
        if (value.find("://") != std::string::npos || value.find(':') == scheme.size()) {
            std::string after = value.substr(scheme.size() + 1);
            if (!after.empty() && after.find(' ') == std::string::npos && (after.find("//") == 0 || after.find('/') != std::string::npos)) {
                // "foo:bar" without slashes is usually a search ("ratio:test"); only keep hierarchical URLs.
                if (after.rfind("//", 0) == 0) {
                    result.kind = InputKind::Url;
                    result.url = value;
                    result.display = value;
                    return result;
                }
            }
        }
        return asSearch();
    }

    if (hasWhitespace)
        return asSearch();

    std::string prefix = schemeForBareHost(value);
    if (!prefix.empty()) {
        result.kind = InputKind::Url;
        result.url = prefix + value;
        result.display = result.url;
        return result;
    }
    return asSearch();
}

std::string schemeFromUrl(const std::string& url)
{
    return parseUrl(url).scheme;
}

std::string hostFromUrl(const std::string& url)
{
    return parseUrl(url).host;
}

std::string originFromUrl(const std::string& url)
{
    ParsedUrl parsed = parseUrl(url);
    if (!parsed.valid || parsed.host.empty())
        return std::string();
    std::string origin = parsed.scheme + "://" + parsed.host;
    if (parsed.port > 0 && parsed.port != 80 && parsed.port != 443)
        origin += ":" + std::to_string(parsed.port);
    return origin;
}

std::string faviconUrlForPage(const std::string& pageUrl)
{
    std::string origin = originFromUrl(pageUrl);
    if (origin.empty())
        return std::string();
    return origin + "/favicon.ico";
}

std::string displayAddress(const std::string& url, bool fullUrl)
{
    if (isStartPageUrl(url) || url.empty())
        return std::string();
    if (fullUrl)
        return url;
    ParsedUrl parsed = parseUrl(url);
    if (!parsed.valid || parsed.host.empty())
        return url;
    std::string host = parsed.host;
    if (util::startsWith(host, "www."))
        host = host.substr(4);
    std::string path = parsed.path;
    if (path == "/")
        path.clear();
    if (!parsed.query.empty())
        path += "?" + parsed.query;
    return host + path;
}

bool isHttpsUrl(const std::string& url)
{
    return util::startsWith(util::toLower(url), "https://");
}

bool isHttpUrl(const std::string& url)
{
    return util::startsWith(util::toLower(url), "http://");
}

bool isStartPageUrl(const std::string& url)
{
    return url.empty() || url == kStartPageUrl || url == "about:blank";
}

bool isInternalUrl(const std::string& url)
{
    std::string scheme = schemeFromUrl(url);
    return scheme == "about" || scheme == "safari-start" || scheme == "safari-ext" || scheme == "data" || scheme == "javascript" || scheme == "blob";
}

bool isWebUrl(const std::string& url)
{
    std::string scheme = schemeFromUrl(url);
    return scheme == "http" || scheme == "https" || scheme == "file" || scheme == "ftp";
}

bool isBlockableScheme(const std::string& url)
{
    std::string scheme = schemeFromUrl(url);
    return scheme == "http" || scheme == "https";
}

std::string fileUrlFromPath(const std::string& path)
{
    std::string p = util::replaceAll(path, "\\", "/");
    if (!p.empty() && p.front() != '/')
        p = "/" + p;
    std::string encoded;
    for (char c : p) {
        if (c == ' ' || c == '#' || c == '?' || c == '%' || static_cast<unsigned char>(c) > 0x7F) {
            encoded += util::urlEncode(std::string(1, c));
        } else {
            encoded.push_back(c);
        }
    }
    return "file://" + encoded;
}

std::string filePathFromUrl(const std::string& url)
{
    ParsedUrl parsed = parseUrl(url);
    if (parsed.scheme != "file")
        return std::string();
    std::string path = parsed.path;
    std::string out;
    for (std::size_t i = 0; i < path.size(); ++i) {
        if (path[i] == '%' && i + 2 < path.size() && std::isxdigit(static_cast<unsigned char>(path[i + 1])) && std::isxdigit(static_cast<unsigned char>(path[i + 2]))) {
            out.push_back(static_cast<char>(std::stoi(path.substr(i + 1, 2), nullptr, 16)));
            i += 2;
        } else {
            out.push_back(path[i]);
        }
    }
    return out;
}

std::string stripFragment(const std::string& url)
{
    std::size_t hash = url.find('#');
    return hash == std::string::npos ? url : url.substr(0, hash);
}

std::string urlWithoutScheme(const std::string& url)
{
    ParsedUrl parsed = parseUrl(url);
    if (!parsed.valid || parsed.host.empty())
        return url;
    std::string out = parsed.host;
    if (parsed.path != "/" || !parsed.query.empty())
        out += parsed.path;
    if (!parsed.query.empty())
        out += "?" + parsed.query;
    return out;
}

} // namespace browser
