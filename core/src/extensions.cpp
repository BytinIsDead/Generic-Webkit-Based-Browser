#include "browser/extensions.hpp"
#include "browser/url.hpp"
#include "browser/util.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <functional>

namespace browser {

namespace {

std::vector<std::string> stringArray(const Json& value)
{
    std::vector<std::string> result;
    if (value.isArray()) {
        for (const Json& item : value.items()) {
            if (item.isString() && !item.asString().empty())
                result.push_back(item.asString());
        }
    }
    return result;
}

std::string resolveMessagePlaceholders(const std::string& input, const Json& messages, int depth = 0)
{
    if (depth > 4 || input.find("__MSG_") == std::string::npos)
        return input;
    std::string out;
    std::size_t pos = 0;
    while (pos < input.size()) {
        std::size_t start = input.find("__MSG_", pos);
        if (start == std::string::npos) {
            out += input.substr(pos);
            break;
        }
        std::size_t end = input.find("__", start + 6);
        if (end == std::string::npos) {
            out += input.substr(pos);
            break;
        }
        out += input.substr(pos, start - pos);
        std::string key = input.substr(start + 6, end - start - 6);
        std::string value;
        for (const auto& member : messages.members()) {
            if (util::toLower(member.first) == util::toLower(key)) {
                value = member.second.getString("message");
                break;
            }
        }
        out += value.empty() ? input.substr(start, end + 2 - start) : resolveMessagePlaceholders(value, messages, depth + 1);
        pos = end + 2;
    }
    return out;
}

bool globMatch(const std::string& pattern, std::size_t p, const std::string& text, std::size_t t)
{
    while (p < pattern.size()) {
        if (pattern[p] == '*') {
            while (p < pattern.size() && pattern[p] == '*')
                ++p;
            if (p == pattern.size())
                return true;
            for (std::size_t i = t; i <= text.size(); ++i) {
                if (globMatch(pattern, p, text, i))
                    return true;
            }
            return false;
        }
        if (t >= text.size() || pattern[p] != text[t])
            return false;
        ++p;
        ++t;
    }
    return t == text.size();
}

std::filesystem::path canonicalPath(const std::string& path)
{
    std::error_code ec;
    std::filesystem::path result = std::filesystem::weakly_canonical(std::filesystem::path(path), ec);
    return ec ? std::filesystem::path(path).lexically_normal() : result;
}

bool isPathWithin(const std::filesystem::path& root, const std::filesystem::path& candidate)
{
    auto rootIt = root.begin();
    auto candidateIt = candidate.begin();
    for (; rootIt != root.end(); ++rootIt, ++candidateIt) {
        if (candidateIt == candidate.end() || *rootIt != *candidateIt)
            return false;
    }
    return candidateIt != candidate.end();
}

// Copies an unpacked extension without following symbolic links and with hard size limits.
bool copyExtensionTree(const std::filesystem::path& source, const std::filesystem::path& target, std::string* error)
{
    constexpr std::uintmax_t kMaxExtensionBytes = 128ull * 1024 * 1024;
    constexpr std::size_t kMaxExtensionFiles = 4096;
    std::error_code ec;
    std::filesystem::create_directories(target, ec);
    if (ec) {
        if (error)
            *error = "Cannot create extension directory: " + ec.message();
        return false;
    }
    std::uintmax_t totalBytes = 0;
    std::size_t fileCount = 0;
    std::filesystem::recursive_directory_iterator it(source, std::filesystem::directory_options::skip_permission_denied, ec);
    std::filesystem::recursive_directory_iterator end;
    for (; !ec && it != end; it.increment(ec)) {
        const std::filesystem::directory_entry& entry = *it;
        std::error_code statusError;
        std::filesystem::file_status status = entry.symlink_status(statusError);
        if (statusError || std::filesystem::is_symlink(status)) {
            if (error)
                *error = "Extensions cannot contain symbolic links: " + entry.path().filename().generic_string();
            return false;
        }
        std::filesystem::path relative = std::filesystem::relative(entry.path(), source, statusError);
        if (statusError || relative.empty() || *relative.begin() == ".." || relative.is_absolute()) {
            if (error)
                *error = "Extension contains an invalid path";
            return false;
        }
        std::filesystem::path destination = target / relative;
        if (std::filesystem::is_directory(status)) {
            std::filesystem::create_directories(destination, statusError);
            if (statusError) {
                if (error)
                    *error = "Cannot copy extension directory: " + statusError.message();
                return false;
            }
            continue;
        }
        if (!std::filesystem::is_regular_file(status)) {
            if (error)
                *error = "Extensions can only contain regular files and directories";
            return false;
        }
        if (++fileCount > kMaxExtensionFiles) {
            if (error)
                *error = "Extension contains too many files";
            return false;
        }
        std::uintmax_t size = std::filesystem::file_size(entry.path(), statusError);
        if (statusError) {
            if (error)
                *error = "Cannot read extension file size: " + statusError.message();
            return false;
        }
        totalBytes += size;
        if (totalBytes > kMaxExtensionBytes) {
            if (error)
                *error = "Extension is larger than the 128 MiB limit";
            return false;
        }
        std::filesystem::create_directories(destination.parent_path(), statusError);
        std::filesystem::copy_file(entry.path(), destination, std::filesystem::copy_options::overwrite_existing, statusError);
        if (statusError) {
            if (error)
                *error = "Cannot copy extension files: " + statusError.message();
            return false;
        }
    }
    if (ec) {
        if (error)
            *error = "Cannot read extension files: " + ec.message();
        return false;
    }
    return true;
}

std::string bestIconFrom(const Json& value)
{
    if (value.isString())
        return value.asString();
    if (value.isObject()) {
        std::string best;
        int bestSize = -1;
        for (const auto& member : value.members()) {
            if (!member.second.isString())
                continue;
            int size = std::atoi(member.first.c_str());
            if (size == 0)
                size = 16;
            // Prefer the icon closest to 48 px.
            int distance = std::abs(size - 48);
            if (best.empty() || distance < std::abs(bestSize - 48)) {
                best = member.second.asString();
                bestSize = size;
            }
        }
        return best;
    }
    return std::string();
}

} // namespace

bool ExtensionManifest::hasPermission(const std::string& permission) const
{
    for (const auto& p : permissions) {
        if (p == permission)
            return true;
    }
    for (const auto& p : hostPermissions) {
        if (p == permission)
            return true;
    }
    return false;
}

std::string ExtensionManifest::iconPath() const
{
    if (icons.empty())
        return std::string();
    auto pick = [&](const char* key) -> std::string {
        auto it = icons.find(key);
        return it == icons.end() ? std::string() : it->second;
    };
    for (const char* key : { "48", "128", "32", "16", "64" }) {
        std::string path = pick(key);
        if (!path.empty())
            return path;
    }
    return icons.begin()->second;
}

bool ExtensionManifest::hasHostPermission(const std::string& url) const
{
    auto covers = [&](const std::vector<std::string>& list) {
        for (const auto& pattern : list) {
            if (pattern == "<all_urls>")
                return true;
            if (pattern.find("://") != std::string::npos && isValidMatchPattern(pattern) && matchPattern(pattern, url))
                return true;
        }
        return false;
    };
    return covers(permissions) || covers(hostPermissions);
}

bool ExtensionManifest::isWebAccessibleResource(const std::string& path) const
{
    std::string rel = safeRelativePath(path);
    if (rel.empty())
        return false;
    for (const auto& pattern : webAccessibleResources) {
        if (globMatch(pattern, 0, rel, 0))
            return true;
    }
    return false;
}

std::string ExtensionManifest::safeRelativePath(const std::string& path)
{
    std::string p = util::trim(path);
    if (p.empty())
        return std::string();
    p = util::replaceAll(p, "\\", "/");
    for (unsigned char c : p) {
        if (c < 0x20 || c == 0x7f)
            return std::string();
    }
    // Chromium treats a leading "/" in manifest and page paths as the extension root.
    std::size_t start = 0;
    while (start < p.size() && p[start] == '/')
        ++start;
    p = p.substr(start);
    if (p.empty())
        return std::string();
    std::vector<std::string> parts;
    for (const auto& part : util::split(p, '/')) {
        if (part.empty() || part == ".")
            continue;
        if (part == "..")
            return std::string();
        // Reject drive letters, NTFS streams and URL schemes in file paths.
        if (part.find(':') != std::string::npos)
            return std::string();
        parts.push_back(part);
    }
    if (parts.empty())
        return std::string();
    return util::join(parts, "/");
}

bool validateMatchPattern(const std::string& pattern, bool* matchesAllSchemes)
{
    if (pattern == "<all_urls>") {
        if (matchesAllSchemes)
            *matchesAllSchemes = true;
        return true;
    }
    std::size_t sep = pattern.find("://");
    if (sep == std::string::npos)
        return false;
    std::string scheme = pattern.substr(0, sep);
    if (scheme != "*" && scheme != "http" && scheme != "https" && scheme != "file" && scheme != "ftp")
        return false;
    std::string rest = pattern.substr(sep + 3);
    std::size_t slash = rest.find('/');
    if (slash == std::string::npos)
        return false;
    std::string host = rest.substr(0, slash);
    if (scheme == "file") {
        if (!host.empty())
            return false;
    } else {
        if (host.empty() || host.find(':') != std::string::npos)
            return false;
        if (host != "*") {
            std::string h = host;
            if (util::startsWith(h, "*."))
                h = h.substr(2);
            if (h.empty() || h.front() == '.' || h.back() == '.' || h.find('*') != std::string::npos || h.find("..") != std::string::npos)
                return false;
        }
    }
    return true;
}

bool isValidMatchPattern(const std::string& pattern)
{
    return validateMatchPattern(pattern, nullptr);
}

bool matchPattern(const std::string& pattern, const std::string& url)
{
    ParsedUrl parsed = parseUrl(url);
    if (!parsed.valid)
        return false;
    std::string scheme = parsed.scheme;
    std::string host = parsed.host;
    if (pattern == "<all_urls>")
        return scheme == "http" || scheme == "https" || scheme == "file" || scheme == "ftp";
    std::size_t sep = pattern.find("://");
    if (sep == std::string::npos)
        return false;
    std::string pScheme = pattern.substr(0, sep);
    std::string rest = pattern.substr(sep + 3);
    std::size_t slash = rest.find('/');
    if (slash == std::string::npos)
        return false;
    std::string pHost = rest.substr(0, slash);
    std::string pPath = rest.substr(slash);

    if (pScheme == "*") {
        if (scheme != "http" && scheme != "https")
            return false;
    } else if (pScheme != scheme) {
        return false;
    }
    if (scheme != "file") {
        if (host.empty())
            return false;
        if (pHost != "*") {
            if (util::startsWith(pHost, "*.")) {
                std::string suffix = util::toLower(pHost.substr(1)); // ".example.com"
                std::string h = util::toLower(host);
                if (h != suffix.substr(1) && !util::endsWith(h, suffix))
                    return false;
            } else if (util::toLower(host) != util::toLower(pHost)) {
                return false;
            }
        }
    }
    std::string path = parsed.path;
    if (!parsed.query.empty())
        path += "?" + parsed.query;
    if (pPath == "/*" || pPath == "/")
        return true;
    return globMatch(pPath, 0, path, 0);
}

bool matchesAnyPattern(const std::vector<std::string>& patterns, const std::string& url)
{
    for (const auto& pattern : patterns) {
        if (matchPattern(pattern, url))
            return true;
    }
    return false;
}

bool excludedByPatterns(const std::vector<std::string>& patterns, const std::string& url)
{
    return matchesAnyPattern(patterns, url);
}

std::string extensionIdForDirectory(const std::string& directory)
{
    // Derived from the folder name so an extension keeps its id when installed or moved.
    std::string clean = util::replaceAll(directory, "\\", "/");
    while (clean.size() > 1 && clean.back() == '/')
        clean.pop_back();
    std::string name = util::baseName(clean);
    if (name.empty() || name == "." || name == "..")
        name = clean;
    return "wb" + util::fnv1aHex(util::toLower(name)).substr(0, 14);
}

ExtensionManifest parseExtensionManifest(const std::string& manifestText, const std::string& directory, const std::string& id, std::string* error)
{
    ExtensionManifest m;
    m.directory = directory;
    m.id = id;
    auto fail = [&](const std::string& message) {
        m.valid = false;
        m.error = message;
        if (error)
            *error = message;
        return m;
    };

    std::string parseError;
    Json root = Json::parse(manifestText, &parseError);
    if (!parseError.empty())
        return fail("manifest.json is not valid JSON: " + parseError);
    if (!root.isObject())
        return fail("manifest.json must contain a JSON object");
    m.raw = root;

    m.manifestVersion = static_cast<int>(root.getInt("manifest_version", 0));
    if (m.manifestVersion == 0)
        return fail("manifest.json is missing manifest_version");
    if (m.manifestVersion == 3)
        return fail("Manifest V3 extensions are not supported by the built-in runtime (only on Apple platforms with WKWebExtension)");
    if (m.manifestVersion != 2)
        return fail("Unsupported manifest_version " + std::to_string(m.manifestVersion));

    m.defaultLocale = root.getString("default_locale");
    if (!m.defaultLocale.empty()) {
        std::string localePath = util::pathJoin(directory, "_locales/" + m.defaultLocale + "/messages.json");
        std::string text;
        if (util::readFile(localePath, text)) {
            std::string locError;
            Json messages = Json::parse(text, &locError);
            if (locError.empty() && messages.isObject())
                m.messages = std::move(messages);
        }
    }

    m.name = resolveMessagePlaceholders(root.getString("name"), m.messages);
    m.version = root.getString("version");
    m.description = resolveMessagePlaceholders(root.getString("description"), m.messages);
    if (m.name.empty())
        return fail("manifest.json is missing a name");
    if (m.version.empty())
        return fail("manifest.json is missing a version");

    m.permissions = stringArray(root.at("permissions"));
    m.optionalPermissions = stringArray(root.at("optional_permissions"));
    m.hostPermissions = stringArray(root.at("host_permissions"));
    auto validateHostPatterns = [&](const std::vector<std::string>& list, const char* what) -> std::string {
        for (const auto& pattern : list) {
            if (pattern == "<all_urls>" || pattern.find("://") == std::string::npos)
                continue;
            if (!isValidMatchPattern(pattern))
                return std::string("invalid ") + what + " pattern: " + pattern;
        }
        return std::string();
    };
    for (const auto& list : { std::cref(m.permissions), std::cref(m.optionalPermissions), std::cref(m.hostPermissions) }) {
        std::string patternError = validateHostPatterns(list.get(), "host permission");
        if (!patternError.empty())
            return fail(patternError);
    }
    m.contentSecurityPolicy = root.getString("content_security_policy");
    m.incognito = root.getString("incognito");
    for (const auto& raw : stringArray(root.at("web_accessible_resources"))) {
        std::string rel = ExtensionManifest::safeRelativePath(raw);
        if (rel.empty())
            return fail("web_accessible_resources path is not allowed: " + raw);
        m.webAccessibleResources.push_back(rel);
    }
    m.defaultTitle = resolveMessagePlaceholders(root.getString("default_title"), m.messages);

    const Json& icons = root.at("icons");
    if (icons.isObject()) {
        for (const auto& member : icons.members()) {
            std::string rel = ExtensionManifest::safeRelativePath(member.second.str());
            if (!rel.empty())
                m.icons[member.first] = rel;
        }
    }

    // Background: "scripts" (MV2) or "page" (MV2).
    const Json& background = root.at("background");
    if (background.isObject()) {
        for (const auto& script : stringArray(background.at("scripts"))) {
            std::string rel = ExtensionManifest::safeRelativePath(script);
            if (rel.empty())
                return fail("background script path is not allowed: " + script);
            m.backgroundScripts.push_back(rel);
        }
        std::string rawPage = background.getString("page");
        if (!rawPage.empty()) {
            std::string page = ExtensionManifest::safeRelativePath(rawPage);
            if (page.empty())
                return fail("background page path is not allowed: " + rawPage);
            m.backgroundPage = page;
        }
        if (m.backgroundScripts.empty() && !m.backgroundPage.empty()) {
            // A background page is loaded as-is; its scripts run from its own HTML.
        }
    }

    // browser_action / page_action.
    const Json& action = root.at("browser_action").isObject() ? root.at("browser_action") : root.at("page_action");
    if (action.isObject()) {
        std::string rawPopup = action.getString("default_popup");
        if (!rawPopup.empty()) {
            std::string popup = ExtensionManifest::safeRelativePath(rawPopup);
            if (popup.empty())
                return fail("browser action popup path is not allowed: " + rawPopup);
            m.popup = popup;
        }
        std::string title = resolveMessagePlaceholders(action.getString("default_title"), m.messages);
        if (!title.empty())
            m.defaultTitle = title;
        std::string icon = ExtensionManifest::safeRelativePath(bestIconFrom(action.at("default_icon")));
        if (!icon.empty())
            m.icons["action"] = icon;
    }
    std::string rawOptions = root.getString("options_page");
    const Json& optionsUi = root.at("options_ui");
    if (rawOptions.empty() && optionsUi.isObject())
        rawOptions = optionsUi.getString("page");
    if (!rawOptions.empty()) {
        m.optionsPage = ExtensionManifest::safeRelativePath(rawOptions);
        if (m.optionsPage.empty())
            return fail("options page path is not allowed: " + rawOptions);
    }

    // Content scripts.
    const Json& scripts = root.at("content_scripts");
    if (scripts.isArray()) {
        for (const Json& node : scripts.items()) {
            if (!node.isObject())
                return fail("content_scripts entries must be objects");
            ContentScript cs;
            cs.matches = stringArray(node.at("matches"));
            cs.excludeMatches = stringArray(node.at("exclude_matches"));
            if (cs.matches.empty())
                return fail("a content script has no matches");
            for (const auto& pattern : cs.matches) {
                if (!isValidMatchPattern(pattern))
                    return fail("invalid match pattern: " + pattern);
            }
            for (const auto& pattern : cs.excludeMatches) {
                if (!isValidMatchPattern(pattern))
                    return fail("invalid exclude_matches pattern: " + pattern);
            }
            for (const auto& file : stringArray(node.at("js"))) {
                std::string rel = ExtensionManifest::safeRelativePath(file);
                if (rel.empty())
                    return fail("content script path is not allowed: " + file);
                if (!util::fileExists(util::pathJoin(directory, rel)))
                    return fail("content script file not found: " + rel);
                cs.js.push_back(rel);
            }
            for (const auto& file : stringArray(node.at("css"))) {
                std::string rel = ExtensionManifest::safeRelativePath(file);
                if (rel.empty())
                    return fail("content script stylesheet path is not allowed: " + file);
                if (!util::fileExists(util::pathJoin(directory, rel)))
                    return fail("content script stylesheet file not found: " + rel);
                cs.css.push_back(rel);
            }
            if (cs.js.empty() && cs.css.empty())
                return fail("a content script has no js or css files");
            std::string runAt = node.getString("run_at", "document_idle");
            if (runAt != "document_start" && runAt != "document_end" && runAt != "document_idle")
                runAt = "document_idle";
            cs.runAt = runAt;
            cs.allFrames = node.getBool("all_frames", false);
            cs.matchAboutBlank = node.getBool("match_about_blank", false);
            m.contentScripts.push_back(std::move(cs));
        }
    }

    for (const auto& file : m.backgroundScripts) {
        if (!util::fileExists(util::pathJoin(directory, file)))
            return fail("background script file not found: " + file);
    }
    if (!m.backgroundPage.empty() && !util::fileExists(util::pathJoin(directory, m.backgroundPage)))
        return fail("background page not found: " + m.backgroundPage);
    if (!m.popup.empty() && !util::fileExists(util::pathJoin(directory, m.popup)))
        return fail("browser action popup not found: " + m.popup);

    m.valid = true;
    if (error)
        error->clear();
    return m;
}

ExtensionManifest loadExtensionFromDirectory(const std::string& directory, std::string* error)
{
    std::string text;
    if (!util::readFile(util::pathJoin(directory, "manifest.json"), text)) {
        if (error)
            *error = "manifest.json not found in " + directory;
        ExtensionManifest m;
        m.directory = directory;
        m.id = extensionIdForDirectory(directory);
        m.error = error ? *error : "manifest.json not found";
        return m;
    }
    return parseExtensionManifest(text, directory, extensionIdForDirectory(directory), error);
}

ExtensionStore::ExtensionStore(std::string extensionsDir, std::string stateFile)
    : extensionsDir_(std::move(extensionsDir))
    , stateFile_(std::move(stateFile))
{
}

void ExtensionStore::saveState() const
{
    if (stateFile_.empty())
        return;
    Json root = Json::object();
    Json states = Json::object();
    for (const auto& record : records_) {
        Json state = Json::object();
        state["enabled"] = record.enabled;
        states[record.manifest.id] = std::move(state);
    }
    root["extensions"] = std::move(states);
    util::writeFileAtomic(stateFile_, root.dump(1));
}

void ExtensionStore::loadAll()
{
    std::map<std::string, bool> enabledStates;
    if (!stateFile_.empty()) {
        std::string text;
        if (util::readFile(stateFile_, text)) {
            Json root = Json::parse(text);
            const Json& states = root.at("extensions");
            if (states.isObject()) {
                for (const auto& member : states.members())
                    enabledStates[member.first] = member.second.getBool("enabled", true);
            }
        }
    }
    std::vector<ExtensionRecord> loaded;
    std::error_code ec;
    if (!extensionsDir_.empty() && std::filesystem::is_directory(extensionsDir_, ec)) {
        std::vector<std::filesystem::path> dirs;
        for (const auto& entry : std::filesystem::directory_iterator(extensionsDir_, ec)) {
            std::error_code statusError;
            std::filesystem::file_status status = entry.symlink_status(statusError);
            if (!statusError && std::filesystem::is_directory(status))
                dirs.push_back(entry.path());
        }
        std::sort(dirs.begin(), dirs.end());
        for (const auto& dir : dirs) {
            std::string error;
            ExtensionManifest manifest = loadExtensionFromDirectory(dir.generic_string(), &error);
            if (!manifest.valid)
                continue;
            ExtensionRecord record;
            record.manifest = std::move(manifest);
            auto it = enabledStates.find(record.manifest.id);
            record.enabled = it == enabledStates.end() ? true : it->second;
            loaded.push_back(std::move(record));
        }
    }
    records_ = std::move(loaded);
}

std::vector<const ExtensionRecord*> ExtensionStore::list() const
{
    std::vector<const ExtensionRecord*> result;
    for (const auto& record : records_)
        result.push_back(&record);
    std::sort(result.begin(), result.end(), [](const ExtensionRecord* a, const ExtensionRecord* b) {
        return util::toLower(a->manifest.name) < util::toLower(b->manifest.name);
    });
    return result;
}

const ExtensionRecord* ExtensionStore::find(const std::string& id) const
{
    for (const auto& record : records_) {
        if (record.manifest.id == id)
            return &record;
    }
    return nullptr;
}

const ExtensionManifest* ExtensionStore::enabledManifest(const std::string& id) const
{
    const ExtensionRecord* record = find(id);
    if (!record || !record->enabled)
        return nullptr;
    return &record->manifest;
}

bool ExtensionStore::setEnabled(const std::string& id, bool enabled)
{
    for (auto& record : records_) {
        if (record.manifest.id == id) {
            record.enabled = enabled;
            saveState();
            return true;
        }
    }
    return false;
}

bool ExtensionStore::isEnabled(const std::string& id) const
{
    const ExtensionRecord* record = find(id);
    return record && record->enabled;
}

std::string ExtensionStore::directoryFor(const std::string& id) const
{
    const ExtensionRecord* record = find(id);
    return record ? record->manifest.directory : std::string();
}

std::size_t ExtensionStore::enabledCount() const
{
    std::size_t count = 0;
    for (const auto& record : records_) {
        if (record.enabled)
            ++count;
    }
    return count;
}

bool ExtensionStore::installFromDirectory(const std::string& sourceDirectory, std::string* error, bool enable)
{
    std::string manifestText;
    if (!util::readFile(util::pathJoin(sourceDirectory, "manifest.json"), manifestText)) {
        if (error)
            *error = "No manifest.json found in " + sourceDirectory;
        return false;
    }
    // Validate before copying.
    std::string validationError;
    ExtensionManifest candidate = parseExtensionManifest(manifestText, sourceDirectory, "pending", &validationError);
    if (!candidate.valid) {
        if (error)
            *error = validationError;
        return false;
    }
    if (!util::ensureDir(extensionsDir_)) {
        if (error)
            *error = "Cannot create extensions directory " + extensionsDir_;
        return false;
    }
    std::string cleanSource = util::replaceAll(sourceDirectory, "\\", "/");
    while (cleanSource.size() > 1 && cleanSource.back() == '/')
        cleanSource.pop_back();
    std::string targetName = util::sanitizeFilename(util::baseName(cleanSource));
    if (targetName.empty() || targetName == "." || targetName == "..")
        targetName = util::sanitizeFilename(extensionIdForDirectory(sourceDirectory));
    std::string targetDir = util::pathJoin(extensionsDir_, targetName);
    std::filesystem::path canonicalRoot = canonicalPath(extensionsDir_);
    std::filesystem::path canonicalTarget = canonicalPath(targetDir);
    std::filesystem::path canonicalSource = canonicalPath(sourceDirectory);
    if (canonicalTarget.parent_path() != canonicalRoot) {
        if (error)
            *error = "Invalid extension install target";
        return false;
    }
    // Reinstalling the already-installed directory: keep the files and just reload the record.
    if (canonicalSource != canonicalTarget) {
        std::error_code ec;
        std::filesystem::remove_all(targetDir, ec);
        if (!copyExtensionTree(std::filesystem::path(sourceDirectory), std::filesystem::path(targetDir), error))
            return false;
    }
    ExtensionManifest installed = loadExtensionFromDirectory(targetDir, &validationError);
    if (!installed.valid) {
        if (error)
            *error = validationError;
        return false;
    }
    records_.erase(std::remove_if(records_.begin(), records_.end(), [&](const ExtensionRecord& r) { return r.manifest.id == installed.id; }), records_.end());
    ExtensionRecord record;
    record.manifest = std::move(installed);
    record.enabled = enable;
    record.installedAt = util::nowSeconds();
    records_.push_back(std::move(record));
    saveState();
    return true;
}

bool ExtensionStore::uninstall(const std::string& id)
{
    for (auto it = records_.begin(); it != records_.end(); ++it) {
        if (it->manifest.id == id) {
            // Only delete directories that are really inside the extensions directory.
            std::filesystem::path root = canonicalPath(extensionsDir_);
            std::filesystem::path directory = canonicalPath(it->manifest.directory);
            if (!root.empty() && isPathWithin(root, directory)) {
                std::error_code ec;
                std::filesystem::remove_all(it->manifest.directory, ec);
            }
            records_.erase(it);
            saveState();
            return true;
        }
    }
    return false;
}

} // namespace browser
