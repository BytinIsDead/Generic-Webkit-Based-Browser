package com.webkitbrowser.android

import java.util.Locale

/**
 * Safari-style start page: Favorites (Top Sites) grid, bookmarks bar, and internal shortcut links.
 * The page is generated as self-contained HTML (favicons are inlined as data: URLs) and loaded with
 * WPEView.loadHtml(). Link clicks call prompt("__wbOpen__…") so BrowserController can open tabs and
 * internal screens; WPEView 0.3.3 has no navigation interception callback.
 */
object StartPage {
    private fun esc(s: String): String =
        s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;").replace("\"", "&quot;").replace("'", "&#39;")

    private fun tileHtml(title: String, url: String, faviconData: String): String {
        val host = UrlHelper.displayUrl(url).ifEmpty { url }
        val icon = if (faviconData.isNotEmpty()) {
            "<img src=\"$faviconData\" alt=\"\">"
        } else {
            "<span class=\"letter\">${esc(title.take(1).uppercase(Locale.US).ifEmpty { "•" })}</span>"
        }
        return "<a class=\"tile\" href=\"${esc(url)}\" data-external=\"${esc(url)}\"><span class=\"tileIcon\">$icon</span>" +
            "<span class=\"tileTitle\">${esc(title)}</span><span class=\"tileHost\">${esc(host)}</span></a>"
    }

    fun html(repo: BrowserRepository, favicons: FaviconStore, privateMode: Boolean): String {
        val favorites = mutableListOf<Triple<String, String, String>>() // title, url, favicon key
        val seen = mutableSetOf<String>()

        // Bookmarks in the bookmarks bar come first.
        for (b in repo.bookmarksInFolder("bar")) {
            if (favorites.size >= 8) break
            if (!UrlHelper.isWebUrl(b.url) || seen.contains(b.url)) continue
            seen.add(b.url)
            favorites.add(Triple(b.title, b.url, favicons.keyForHost(b.url)))
        }
        // Then most visited history entries as Top Sites.
        for (h in repo.topSites(24)) {
            if (favorites.size >= 8) break
            if (seen.contains(h.url)) continue
            seen.add(h.url)
            favorites.add(Triple(h.title, h.url, favicons.keyForHost(h.url)))
        }
        // Default suggestions when there is no history yet.
        if (favorites.isEmpty()) {
            for ((t, u) in listOf("Apple" to "https://www.apple.com/", "WebKit" to "https://webkit.org/", "Wikipedia" to "https://www.wikipedia.org/")) {
                favorites.add(Triple(t, u, favicons.keyForHost(u)))
            }
        }

        val sb = StringBuilder()
        sb.append("<!doctype html><html><head><meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">")
        sb.append("<title>Start Page</title><style>")
        sb.append(
            """
:root { color-scheme: light dark; --bg:#f5f5f7; --card:#ffffff; --text:#1d1d1f; --muted:#6e6e73; --line:#d2d2d7; --accent:#0071e3; }
@media (prefers-color-scheme: dark) { :root { --bg:#1c1c1e; --card:#2c2c2e; --text:#f5f5f7; --muted:#98989d; --line:#3a3a3c; --accent:#0a84ff; } }
* { box-sizing: border-box; -webkit-tap-highlight-color: transparent; }
body { margin:0; background:var(--bg); color:var(--text); font-family:-apple-system,BlinkMacSystemFont,'Helvetica Neue',Roboto,sans-serif; padding:18px 16px 32px; }
h2 { font-size:20px; font-weight:700; margin:8px 4px 12px; letter-spacing:-0.01em; }
h3 { font-size:13px; font-weight:600; color:var(--muted); text-transform:uppercase; letter-spacing:0.04em; margin:22px 4px 10px; }
.grid { display:grid; grid-template-columns:repeat(auto-fill, minmax(84px, 1fr)); gap:14px 8px; }
.tile { display:flex; flex-direction:column; align-items:center; text-decoration:none; color:inherit; padding:6px 2px; border-radius:14px; }
.tile:active { background:rgba(127,127,127,0.16); }
.tileIcon { width:60px; height:60px; border-radius:14px; background:var(--card); box-shadow:0 1px 3px rgba(0,0,0,0.12); display:flex; align-items:center; justify-content:center; overflow:hidden; }
.tileIcon img { width:36px; height:36px; object-fit:contain; }
.letter { font-size:28px; font-weight:600; color:var(--accent); }
.tileTitle { margin-top:6px; font-size:12px; font-weight:500; text-align:center; max-width:92px; white-space:nowrap; overflow:hidden; text-overflow:ellipsis; }
.tileHost { font-size:10px; color:var(--muted); max-width:92px; white-space:nowrap; overflow:hidden; text-overflow:ellipsis; }
.bar { display:flex; flex-wrap:wrap; gap:8px; }
.bar a { display:inline-flex; align-items:center; gap:6px; padding:8px 12px; background:var(--card); border:1px solid var(--line); border-radius:10px; text-decoration:none; color:inherit; font-size:13px; max-width:200px; }
.bar a span { overflow:hidden; text-overflow:ellipsis; white-space:nowrap; }
.bar .dot { width:18px; height:18px; border-radius:5px; background:var(--accent); color:#fff; font-size:11px; font-weight:700; display:inline-flex; align-items:center; justify-content:center; flex:none; }
.links { display:flex; flex-wrap:wrap; gap:8px 18px; margin-top:26px; padding-top:16px; border-top:1px solid var(--line); }
.links a { color:var(--accent); text-decoration:none; font-size:14px; }
.links a:active { opacity:0.6; }
.private { margin:0 4px 10px; padding:8px 12px; border-radius:10px; background:rgba(110,110,115,0.16); color:var(--muted); font-size:13px; }
""".trimIndent()
        )
        sb.append("</style></head><body>")
        if (privateMode) sb.append("<div class=\"private\">Private Browsing: history, cookies and form data are not saved.</div>")
        sb.append("<h2>Favorites</h2><div class=\"grid\">")
        for ((title, url, key) in favorites) {
            val bmp = favicons.loadCached(key)
            val data = if (bmp != null) favicons.dataUrl(key) else ""
            sb.append(tileHtml(title, url, data))
        }
        sb.append("</div>")

        val bar = repo.bookmarksInFolder("bar")
        if (bar.isNotEmpty()) {
            sb.append("<h3>Bookmarks Bar</h3><div class=\"bar\">")
            for (b in bar.take(8)) {
                sb.append("<a href=\"${esc(b.url)}\" data-external=\"${esc(b.url)}\"><span class=\"dot\">${esc(b.title.take(1).uppercase(Locale.US))}</span><span>${esc(b.title)}</span></a>")
            }
            sb.append("</div>")
        }

        val readingCount = repo.readingList.size
        sb.append("<h3>Quick Links</h3><div class=\"links\">")
        sb.append("<a href=\"#\" data-action=\"history\">History</a>")
        sb.append("<a href=\"#\" data-action=\"bookmarks\">Bookmarks</a>")
        sb.append("<a href=\"#\" data-action=\"reading\">Reading List${if (readingCount > 0) " ($readingCount)" else ""}</a>")
        sb.append("<a href=\"#\" data-action=\"downloads\">Downloads</a>")
        sb.append("<a href=\"#\" data-action=\"settings\">Settings</a>")
        sb.append("<a href=\"#\" data-action=\"private\">New Private Tab</a>")
        sb.append("</div>")

        sb.append(
            """
<script>
(function () {
  if (window.__wbStartPage) return;
  window.__wbStartPage = true;
  document.addEventListener('click', function (e) {
    var a = e.target && e.target.closest ? e.target.closest('a') : null;
    if (!a) return;
    e.preventDefault();
    var action = a.getAttribute('data-action') || '';
    var url = a.getAttribute('data-external') || a.getAttribute('href') || '';
    try {
      window.prompt('__wbOpen__' + JSON.stringify({ action: action, url: url }));
    } catch (err) {}
  }, true);
})();
</script>
""".trimIndent()
        )
        sb.append("</body></html>")
        return sb.toString()
    }
}
