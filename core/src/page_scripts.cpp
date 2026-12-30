#include "browser/page_scripts.hpp"
#include "browser/json.hpp"
#include "browser/util.hpp"
#include "generated/scripts.inc"

namespace browser {
namespace page_scripts {

using util::jsString;

std::string findInstallJs()
{
    return scripts::findJs() + "\n;\"ok\";";
}

std::string findSearchJs(const std::string& query, bool forward, bool matchCase)
{
    return "window.__safariFind(" + jsString(query) + "," + (forward ? "true" : "false") + "," + (matchCase ? "true" : "false") + ");";
}

std::string findClearJs()
{
    return "window.__safariFindClear();";
}

FindResult parseFindResult(const std::string& jsonText)
{
    FindResult result;
    // The result may arrive as a JSON string value ("{\"count\":2,...}").
    std::string text = util::trim(jsonText);
    Json parsed = Json::parse(text);
    if (parsed.isString())
        parsed = Json::parse(parsed.asString());
    if (!parsed.isObject())
        return result;
    result.valid = true;
    result.count = static_cast<int>(parsed.getInt("count", 0));
    result.index = static_cast<int>(parsed.getInt("index", -1));
    return result;
}

std::string readerInstallJs()
{
    return scripts::readerJs() + "\n;\"ok\";";
}

std::string readerCheckJs()
{
    return "window.__safariReader.check();";
}

std::string readerOpenJs(const std::string& theme, int fontSizePercent)
{
    return "window.__safariReader.open(" + jsString(theme) + "," + std::to_string(fontSizePercent) + ");";
}

std::string readerCloseJs()
{
    return "window.__safariReader.close();";
}

bool parseReaderAvailable(const std::string& jsonText)
{
    Json parsed = Json::parse(jsonText);
    if (parsed.isString())
        parsed = Json::parse(parsed.asString());
    return parsed.getBool("available", false);
}

std::string autofillFillJs(const AutofillProfile& profile)
{
    Json p = profile.toJson();
    p.erase("id");
    return scripts::autofillJs() + "\n;window.__safariAutofill.fill(" + p.dump(-1) + ");";
}

std::string autofillCaptureJs()
{
    return scripts::autofillJs() + "\n;window.__safariAutofill.capture();";
}

AutofillProfile parseAutofillCapture(const std::string& jsonText)
{
    Json parsed = Json::parse(jsonText);
    if (parsed.isString())
        parsed = Json::parse(parsed.asString());
    AutofillProfile profile = AutofillProfile::fromJson(parsed);
    if (profile.label.empty())
        profile.label = "Captured";
    return profile;
}

std::string faviconDiscoveryJs()
{
    return scripts::faviconJs();
}

std::vector<std::string> parseFaviconCandidates(const std::string& jsonText)
{
    std::vector<std::string> result;
    Json parsed = Json::parse(jsonText);
    if (parsed.isString())
        parsed = Json::parse(parsed.asString());
    Json itemArray = parsed.getArray("icons");
    for (const Json& item : itemArray.items()) {
        if (item.isString() && !item.asString().empty())
            result.push_back(item.asString());
    }
    return result;
}

std::string injectCssJs(const std::string& css, const std::string& attribute)
{
    return "(function(){var s=document.createElement('style');s.setAttribute('data-safari-style'," + jsString(attribute) + ");s.textContent=" + jsString(css) + ";(document.head||document.documentElement).appendChild(s);return 'ok';})()";
}

std::string removeCssJs(const std::string& css, const std::string& attribute)
{
    return "(function(){var a=" + jsString(attribute) + ";var c=" + jsString(css) + ";document.querySelectorAll('style[data-safari-style]').forEach(function(s){if(s.getAttribute('data-safari-style')!==a)return;if(!c||s.textContent===c)s.remove();});return 'ok';})()";
}

std::string blockerStartJs(const std::string& rulesJson)
{
    std::string trimmed = util::trim(rulesJson);
    if (trimmed.empty() || trimmed == "{}" || trimmed == "[]" || trimmed == "null")
        return std::string();
    // Lite payload: precomputed hiding CSS only. Parse it with the small bootstrap instead of
    // the full blocker engine (procedural filters, style filters, HTML filters, scriptlets).
    if (trimmed.rfind("{\"lite\":1,", 0) == 0)
        return "var __gwbRules=" + trimmed + ";\n" + scripts::blockerLiteJs();
    return "var __gwbRules=" + trimmed + ";\n" + scripts::blockerJs();
}

std::string startPageHtml(const StartPageData& data)
{
    auto shortcut = [&](const std::string& action) -> std::string {
        auto it = data.shortcutDisplay.find(action);
        return it == data.shortcutDisplay.end() ? std::string() : it->second;
    };

    std::string html;
    html += "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">";
    html += "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">";
    html += "<title>Start Page</title><style>";
    html += R"CSS(
:root { color-scheme: light dark; --bg:#f5f5f7; --card:#ffffff; --text:#1d1d1f; --muted:#6e6e73; --line:rgba(0,0,0,0.08); --tile:#ffffff; --accent:#0071e3; --hover:rgba(0,0,0,0.06); }
@media (prefers-color-scheme: dark) { :root { --bg:#1c1c1e; --card:#2c2c2e; --text:#f5f5f7; --muted:#98989d; --line:rgba(255,255,255,0.1); --tile:#2c2c2e; --accent:#0a84ff; --hover:rgba(255,255,255,0.08); } }
* { box-sizing: border-box; }
html, body { margin: 0; padding: 0; background: var(--bg); color: var(--text); font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", "Helvetica Neue", Roboto, Arial, sans-serif; -webkit-font-smoothing: antialiased; }
body { min-height: 100vh; padding: 34px 28px 60px; }
.wrap { max-width: 980px; margin: 0 auto; }
.private-banner { display: flex; align-items: center; gap: 12px; background: var(--card); border: 1px solid var(--line); border-radius: 14px; padding: 14px 18px; margin-bottom: 26px; }
.private-banner .shield { width: 34px; height: 34px; border-radius: 9px; background: linear-gradient(160deg, #3a3a3c, #1c1c1e); color: #fff; display: flex; align-items: center; justify-content: center; font-size: 17px; flex: none; }
.private-banner strong { display: block; font-size: 15px; }
.private-banner span { font-size: 13px; color: var(--muted); }
h2 { font-size: 21px; letter-spacing: -0.01em; margin: 0 0 16px 2px; font-weight: 700; }
.grid { display: grid; grid-template-columns: repeat(auto-fill, minmax(112px, 1fr)); gap: 16px; margin-bottom: 34px; }
.tile { display: flex; flex-direction: column; align-items: center; gap: 8px; text-decoration: none; color: var(--text); padding: 8px 4px 10px; border-radius: 14px; transition: background 0.15s ease, transform 0.15s ease; }
.tile:hover { background: var(--hover); transform: translateY(-1px); }
.tile .icon { width: 64px; height: 64px; border-radius: 15px; background: var(--card); box-shadow: 0 1px 3px rgba(0,0,0,0.14), 0 0 0 1px var(--line); display: flex; align-items: center; justify-content: center; font-size: 26px; font-weight: 700; color: var(--accent); overflow: hidden; position: relative; }
.tile .icon img { position: absolute; inset: 0; width: 100%; height: 100%; object-fit: cover; background: var(--card); }
.tile .name { font-size: 12.5px; text-align: center; line-height: 1.25; max-width: 104px; overflow: hidden; display: -webkit-box; -webkit-line-clamp: 2; -webkit-box-orient: vertical; word-break: break-word; }
.tile .host { font-size: 11px; color: var(--muted); max-width: 104px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.bar { display: flex; flex-wrap: wrap; gap: 10px 18px; padding: 16px 4px 0; border-top: 1px solid var(--line); }
.bar a { color: var(--muted); text-decoration: none; font-size: 13px; display: inline-flex; align-items: center; gap: 6px; }
.bar a:hover { color: var(--text); }
.bar kbd { font-family: inherit; font-size: 11px; background: var(--hover); padding: 2px 6px; border-radius: 5px; color: var(--muted); }
.bm-row { display: flex; flex-wrap: wrap; gap: 10px; margin-bottom: 30px; }
.bm { display: inline-flex; align-items: center; gap: 8px; text-decoration: none; color: var(--text); background: var(--card); border: 1px solid var(--line); border-radius: 10px; padding: 8px 12px; font-size: 13px; max-width: 240px; }
.bm:hover { background: var(--hover); }
.bm .dot { width: 22px; height: 22px; border-radius: 6px; background: var(--hover); display: inline-flex; align-items: center; justify-content: center; font-size: 11px; font-weight: 700; color: var(--accent); flex: none; overflow: hidden; }
.bm .dot img { width: 100%; height: 100%; object-fit: cover; }
.bm span.t { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.empty { color: var(--muted); font-size: 14px; margin-bottom: 30px; }
@media (max-width: 520px) { body { padding: 22px 16px 44px; } .grid { grid-template-columns: repeat(auto-fill, minmax(92px, 1fr)); gap: 12px; } .tile .icon { width: 56px; height: 56px; border-radius: 13px; } }
)CSS";
    html += "</style></head><body><div class=\"wrap\">";

    if (data.privateMode) {
        html += "<div class=\"private-banner\"><div class=\"shield\">&#9679;</div><div><strong>Private Browsing</strong>";
        html += "<span>History, cookies and site data from this tab are not saved.</span></div></div>";
    }

    html += "<h2>Favorites</h2>";
    if (data.topSites.empty()) {
        html += "<div class=\"empty\">Websites you visit often will appear here as Top Sites.</div>";
    } else {
        html += "<div class=\"grid\">";
        for (const auto& site : data.topSites) {
            std::string host = hostFromUrl(site.url);
            std::string title = site.title.empty() ? host : site.title;
            std::string letter = "?";
            for (char c : host) {
                if (std::isalnum(static_cast<unsigned char>(c))) {
                    letter = util::toUpper(std::string(1, c));
                    break;
                }
            }
            std::string iconUrl = originFromUrl(site.url) + "/favicon.ico";
            html += "<a class=\"tile\" href=\"" + util::htmlEscape(site.url) + "\" title=\"" + util::htmlEscape(title) + "\">";
            html += "<span class=\"icon\">" + util::htmlEscape(letter) + "<img loading=\"lazy\" src=\"" + util::htmlEscape(iconUrl) + "\" alt=\"\" onerror=\"this.remove()\"></span>";
            html += "<span class=\"name\">" + util::htmlEscape(title) + "</span><span class=\"host\">" + util::htmlEscape(host) + "</span></a>";
        }
        html += "</div>";
    }

    if (!data.bookmarksBar.empty()) {
        html += "<h2>Bookmarks Bar</h2><div class=\"bm-row\">";
        for (const auto& bm : data.bookmarksBar) {
            std::string host = hostFromUrl(bm.url);
            std::string letter = host.empty() ? "#" : util::toUpper(host.substr(0, 1));
            html += "<a class=\"bm\" href=\"" + util::htmlEscape(bm.url) + "\" title=\"" + util::htmlEscape(bm.url) + "\">";
            html += "<span class=\"dot\">" + util::htmlEscape(letter) + "<img loading=\"lazy\" src=\"" + util::htmlEscape(originFromUrl(bm.url) + "/favicon.ico") + "\" alt=\"\" onerror=\"this.remove()\"></span>";
            html += "<span class=\"t\">" + util::htmlEscape(bm.title) + "</span></a>";
        }
        html += "</div>";
    }

    auto link = [&](const std::string& target, const std::string& label, const std::string& action) {
        std::string out = "<a href=\"safari-start://" + target + "\">" + util::htmlEscape(label);
        std::string key = shortcut(action);
        if (!key.empty())
            out += "<kbd>" + util::htmlEscape(key) + "</kbd>";
        out += "</a>";
        return out;
    };
    html += "<div class=\"bar\">";
    html += link("history", "History", "showHistory");
    if (!data.lean) {
        html += link("bookmarks", "Bookmarks", "showBookmarks");
        html += link("reading-list", "Reading List", "showReadingList");
        html += link("downloads", "Downloads", "showDownloads");
    }
    html += link("settings", "Settings", "preferences");
    html += link("private-tab", "New Private Tab", "newPrivateTab");
    html += "</div>";

    html += "</div></body></html>";
    return html;
}

} // namespace page_scripts
} // namespace browser
