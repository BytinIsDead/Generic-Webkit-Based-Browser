#include "browser/settings.hpp"
#include "browser/shortcuts.hpp"
#include "browser/util.hpp"

#include <algorithm>

namespace browser {

std::string sanitizeUserAgent(const std::string& value)
{
    std::string out;
    out.reserve(value.size());
    for (char c : value) {
        unsigned char u = static_cast<unsigned char>(c);
        if (u == '\t') {
            out.push_back(' ');
            continue;
        }
        if (u < 0x20 || u == 0x7f)
            continue;
        out.push_back(c);
    }
    out = util::trim(out);
    if (out.size() > 512)
        out.resize(512);
    return out;
}

std::string Settings::shortcutFor(const std::string& action) const
{
    auto it = shortcuts.find(action);
    if (it != shortcuts.end() && isValidShortcut(it->second))
        return normalizeShortcut(it->second);
    return defaultShortcut(action);
}

bool Settings::setShortcut(const std::string& action, const std::string& spec)
{
    if (shortcutLabel(action) == action && defaultShortcut(action).empty())
        return false;
    if (util::trim(spec).empty()) {
        shortcuts.erase(action);
        return true;
    }
    std::string normalized = normalizeShortcut(spec);
    if (normalized.empty())
        return false;
    shortcuts[action] = normalized;
    return true;
}

void Settings::resetShortcut(const std::string& action)
{
    shortcuts.erase(action);
}

void Settings::resetAllShortcuts()
{
    shortcuts.clear();
}

std::string Settings::readerThemeCss() const
{
    if (readerTheme == "sepia")
        return "background:#f4ecd8;color:#3b2f1e;";
    if (readerTheme == "dark")
        return "background:#1c1c1e;color:#f2f2f7;";
    return "background:#ffffff;color:#1c1c1e;";
}

Json Settings::toJson() const
{
    Json json = Json::object();
    json["homepage"] = homepage;
    json["searchEngine"] = searchEngineId(searchEngine);
    json["downloadDirectory"] = downloadDirectory;
    json["restoreSession"] = restoreSession;
    json["blockPopups"] = blockPopups;
    json["enableJavaScript"] = enableJavaScript;
    json["enableExtensions"] = enableExtensions;
    json["blockCrossSiteTracking"] = blockCrossSiteTracking;
    json["userAgent"] = userAgent;
    json["clearOnExit"] = clearOnExit;
    json["autofillEnabled"] = autofillEnabled;
    json["askWhereToSave"] = askWhereToSave;
    json["bookmarksBarVisible"] = bookmarksBarVisible;
    json["sidebarVisible"] = sidebarVisible;
    json["showFullUrl"] = showFullUrl;
    json["enableContentBlocker"] = enableContentBlocker;
    json["readerTheme"] = readerTheme;
    json["readerFontSize"] = readerFontSize;
    json["defaultZoom"] = defaultZoom;
    Json sc = Json::object();
    for (const auto& pair : shortcuts)
        sc[pair.first] = pair.second;
    json["shortcuts"] = std::move(sc);
    return json;
}

void Settings::fromJson(const Json& json)
{
    if (!json.isObject())
        return;
    homepage = json.getString("homepage", homepage);
    if (homepage.empty())
        homepage = "about:start";
    bool known = false;
    searchEngine = parseSearchEngine(json.getString("searchEngine", "google"), &known);
    downloadDirectory = json.getString("downloadDirectory", downloadDirectory);
    restoreSession = json.getBool("restoreSession", restoreSession);
    blockPopups = json.getBool("blockPopups", blockPopups);
    enableJavaScript = json.getBool("enableJavaScript", enableJavaScript);
    enableExtensions = json.getBool("enableExtensions", enableExtensions);
    blockCrossSiteTracking = json.getBool("blockCrossSiteTracking", blockCrossSiteTracking);
    userAgent = sanitizeUserAgent(json.getString("userAgent", userAgent));
    clearOnExit = json.getBool("clearOnExit", clearOnExit);
    autofillEnabled = json.getBool("autofillEnabled", autofillEnabled);
    askWhereToSave = json.getBool("askWhereToSave", askWhereToSave);
    bookmarksBarVisible = json.getBool("bookmarksBarVisible", bookmarksBarVisible);
    sidebarVisible = json.getBool("sidebarVisible", sidebarVisible);
    showFullUrl = json.getBool("showFullUrl", showFullUrl);
    enableContentBlocker = json.getBool("enableContentBlocker", enableContentBlocker);
    readerTheme = json.getString("readerTheme", readerTheme);
    if (readerTheme != "light" && readerTheme != "sepia" && readerTheme != "dark")
        readerTheme = "light";
    readerFontSize = static_cast<int>(json.getInt("readerFontSize", readerFontSize));
    if (readerFontSize < 70 || readerFontSize > 200)
        readerFontSize = 100;
    defaultZoom = json.getDouble("defaultZoom", defaultZoom);
    if (defaultZoom < 0.5 || defaultZoom > 3.0)
        defaultZoom = 1.0;
    shortcuts.clear();
    const Json& sc = json.at("shortcuts");
    if (sc.isObject()) {
        for (const auto& member : sc.members()) {
            std::string normalized = normalizeShortcut(member.second.str());
            if (!normalized.empty() && !defaultShortcut(member.first).empty())
                shortcuts[member.first] = normalized;
        }
    }
}

void Settings::load(const std::string& file)
{
    std::string text;
    if (!util::readFile(file, text))
        return;
    std::string error;
    Json json = Json::parse(text, &error);
    if (error.empty())
        fromJson(json);
}

void Settings::save(const std::string& file) const
{
    util::writeFileAtomic(file, toJson().dump(1));
}

} // namespace browser
