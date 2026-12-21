import Foundation

// Builds the Safari-style start page (Top Sites grid, Favorites, Bookmarks Bar, internal links).
// It is served through the safari-start:// custom scheme handled in WebViewContainer.swift so the
// page behaves like a normal web page (back/forward, address bar, tabs) without touching the disk.
enum StartPage {
    static func html(store: BrowserStore, privateMode: Bool) -> String {
        let topSites = store.topSites()
        let title = privateMode ? "Private Browsing" : "Start Page"
        var html = """
        <!DOCTYPE html>
        <html lang="en">
        <head>
        <meta charset="utf-8">
        <meta name="viewport" content="width=device-width, initial-scale=1, viewport-fit=cover">
        <title>\(escape(title))</title>
        <style>
        :root { color-scheme: light dark; --bg: #f5f5f7; --card: #ffffff; --text: #1d1d1f; --muted: #6e6e73; --accent: #0a84ff; --field: #e8e8ed; --border: rgba(0,0,0,0.08); }
        @media (prefers-color-scheme: dark) { :root { --bg: #1c1c1e; --card: #2c2c2e; --text: #f5f5f7; --muted: #98989d; --accent: #0a84ff; --field: #3a3a3c; --border: rgba(255,255,255,0.08); } }
        * { box-sizing: border-box; -webkit-tap-highlight-color: transparent; }
        body { margin: 0; font-family: -apple-system, "SF Pro Text", system-ui, sans-serif; background: var(--bg); color: var(--text); }
        .wrap { max-width: 880px; margin: 0 auto; padding: 28px 22px 40px; }
        .private-banner { display: flex; align-items: center; gap: 10px; background: var(--field); border-radius: 12px; padding: 12px 16px; margin-bottom: 22px; font-size: 14px; color: var(--muted); }
        .private-banner b { color: var(--text); font-weight: 600; }
        h2 { font-size: 22px; font-weight: 700; margin: 0 0 16px; letter-spacing: -0.2px; }
        h3 { font-size: 15px; font-weight: 600; margin: 28px 0 12px; color: var(--muted); }
        .grid { display: grid; grid-template-columns: repeat(auto-fill, minmax(118px, 1fr)); gap: 16px; }
        .tile { display: flex; flex-direction: column; align-items: center; gap: 8px; text-decoration: none; color: var(--text); }
        .icon { width: 64px; height: 64px; border-radius: 16px; background: var(--card); border: 1px solid var(--border); display: flex; align-items: center; justify-content: center; font-size: 28px; font-weight: 700; color: var(--accent); box-shadow: 0 1px 3px rgba(0,0,0,0.06); overflow: hidden; }
        .icon img { width: 40px; height: 40px; object-fit: contain; }
        .name { font-size: 13px; font-weight: 600; text-align: center; max-width: 110px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
        .host { font-size: 11px; color: var(--muted); max-width: 110px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
        .bar { display: flex; flex-wrap: wrap; gap: 10px; }
        .chip { display: inline-flex; align-items: center; gap: 8px; background: var(--card); border: 1px solid var(--border); border-radius: 12px; padding: 9px 14px; text-decoration: none; color: var(--text); font-size: 14px; font-weight: 500; }
        .chip span.dot { width: 22px; height: 22px; border-radius: 6px; background: var(--accent); color: white; display: inline-flex; align-items: center; justify-content: center; font-size: 12px; font-weight: 700; }
        .links { display: flex; flex-wrap: wrap; gap: 8px 18px; margin-top: 30px; padding-top: 18px; border-top: 1px solid var(--border); }
        .links a { color: var(--muted); text-decoration: none; font-size: 13px; }
        .links a:hover { color: var(--accent); }
        .empty { color: var(--muted); font-size: 14px; }
        </style>
        </head>
        <body>
        <div class="wrap">
        """

        if privateMode {
            html += """
            <div class="private-banner"><b>Private Browsing</b><span>Pages you view and data you enter are not saved to this device.</span></div>
            """
        }

        html += "<h2>\(privateMode ? "Private Browsing" : "Favorites")</h2><div class=\"grid\">"
        if topSites.isEmpty {
            html += "<p class=\"empty\">No favorites yet. Tap the bookmark icon in the toolbar to add this site.</p>"
        }
        for site in topSites {
            let icon = faviconTag(for: site.url)
            let letter = firstLetter(site.title.isEmpty ? site.url : site.title)
            html += """
            <a class="tile" href="\(escapeAttr(site.url))" data-href="\(escapeAttr(site.url))">
            <div class="icon">\(icon.isEmpty ? escape(letter) : icon)</div>
            <div class="name">\(escape(site.title.isEmpty ? site.url : site.title))</div>
            <div class="host">\(escape(BrowserURL.host(site.url)))</div>
            </a>
            """
        }
        html += "</div>"

        let barBookmarks = store.bookmarks.filter { $0.folderId == nil }
        if !barBookmarks.isEmpty {
            html += "<h3>Bookmarks Bar</h3><div class=\"bar\">"
            for b in barBookmarks {
                html += "<a class=\"chip\" href=\"\(escapeAttr(b.url))\"><span class=\"dot\">\(escape(firstLetter(b.title)) )</span>\(escape(b.title))</a>"
            }
            html += "</div>"
        }

        html += """
        <div class="links">
        <a href="safari-start://history">History</a>
        <a href="safari-start://bookmarks">Bookmarks</a>
        <a href="safari-start://reading">Reading List</a>
        <a href="safari-start://downloads">Downloads</a>
        <a href="safari-start://settings">Settings</a>
        <a href="safari-start://private">New Private Tab</a>
        </div>
        </div>
        <script>
        document.addEventListener('click', function (event) {
            var el = event.target;
            while (el && el.tagName !== 'A') { el = el.parentElement; }
            if (!el) { return; }
            var href = el.getAttribute('href') || '';
            if (href.indexOf('safari-start://') === 0) {
                event.preventDefault();
                window.location.href = href;
            }
        });
        </script>
        </body>
        </html>
        """
        return html
    }

    private static func firstLetter(_ text: String) -> String {
        if let ch = text.trimmingCharacters(in: .whitespaces).first {
            return String(ch).uppercased()
        }
        return "?"
    }

    private static func faviconTag(for url: String) -> String {
        guard let parsed = URL(string: url), let scheme = parsed.scheme, let host = parsed.host else { return "" }
        return "<img src=\"\(escapeAttr("\(scheme)://\(host)/favicon.ico"))\" alt=\"\" onerror=\"this.remove()\">"
    }

    static func escape(_ text: String) -> String {
        text.replacingOccurrences(of: "&", with: "&amp;")
            .replacingOccurrences(of: "<", with: "&lt;")
            .replacingOccurrences(of: ">", with: "&gt;")
            .replacingOccurrences(of: "\"", with: "&quot;")
            .replacingOccurrences(of: "'", with: "&#39;")
    }

    static func escapeAttr(_ text: String) -> String {
        escape(text).replacingOccurrences(of: "\n", with: " ")
    }
}
