// Reader mode: extracts the main article and shows it in a clean overlay.
// window.__safariReader.check() -> JSON {available, title, excerpt, textLength}
// window.__safariReader.open(theme, fontSizePercent) -> JSON
// window.__safariReader.close() / isOpen() / setTheme(theme, fontSizePercent)
(function () {
  if (window.__safariReader) return;

  var THEMES = {
    light: { background: "#ffffff", color: "#1c1c1e", muted: "#6e6e73", rule: "#e5e5ea", accent: "#0071e3" },
    sepia: { background: "#f4ecd8", color: "#3b2f1e", muted: "#7a6a52", rule: "#e0d3b8", accent: "#9a5b13" },
    dark: { background: "#1c1c1e", color: "#f2f2f7", muted: "#98989d", rule: "#3a3a3c", accent: "#0a84ff" }
  };

  var overlay = null;
  var state = { theme: "light", fontSize: 100 };
  var JUNK_TAGS = {
    SCRIPT: 1, STYLE: 1, NOSCRIPT: 1, TEMPLATE: 1, IFRAME: 1, FORM: 1, BUTTON: 1, INPUT: 1, SELECT: 1,
    TEXTAREA: 1, NAV: 1, ASIDE: 1, FOOTER: 1, HEADER: 1, DIALOG: 1, CANVAS: 1, OBJECT: 1, EMBED: 1, VIDEO: 1, AUDIO: 1, LINK: 1, META: 1
  };
  var JUNK_PATTERN = /(^|[\s_-])(comment|comments|share|sharing|social|related|recommend|promo|advert|advertisement|ads|sidebar|footer|nav|navbar|menu|breadcrumb|cookie|newsletter|subscribe|popup|modal|banner|sponsor|paywall|toolbar|skip-link|author-bio)([\s_-]|$)/i;
  var KEEP_TAGS = { P: 1, H1: 1, H2: 1, H3: 1, H4: 1, H5: 1, H6: 1, UL: 1, OL: 1, LI: 1, PRE: 1, BLOCKQUOTE: 1, TABLE: 1, THEAD: 1, TBODY: 1, TR: 1, TD: 1, TH: 1, FIGURE: 1, FIGCAPTION: 1, IMG: 1, A: 1, STRONG: 1, EM: 1, B: 1, I: 1, U: 1, S: 1, CODE: 1, BR: 1, HR: 1, SPAN: 1, DIV: 1, SUP: 1, SUB: 1, MARK: 1, TIME: 1, PICTURE: 1, SOURCE: 1 };

  function cleanText(text) {
    return String(text || "").replace(/\s+/g, " ").trim();
  }

  function escapeHtml(text) {
    return String(text || "").replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;").replace(/"/g, "&quot;");
  }

  function isHidden(el) {
    if (!el || el.nodeType !== 1) return false;
    if (el.hidden) return true;
    try {
      var style = window.getComputedStyle(el);
      if (style && (style.display === "none" || style.visibility === "hidden")) return true;
    } catch (e) { /* ignore */ }
    return false;
  }

  function linkDensity(el) {
    var text = cleanText(el.textContent).length;
    if (!text) return 0;
    var linkText = 0;
    var links = el.querySelectorAll("a");
    for (var i = 0; i < links.length; i++) linkText += cleanText(links[i].textContent).length;
    return Math.min(1, linkText / text);
  }

  function classId(el) {
    return String(el.className || "") + " " + String(el.id || "");
  }

  function scoreElement(el) {
    var text = cleanText(el.textContent);
    if (text.length < 140) return -1;
    var paragraphs = el.querySelectorAll("p");
    var score = 0;
    for (var i = 0; i < paragraphs.length; i++) {
      var p = paragraphs[i];
      var pt = cleanText(p.textContent);
      if (pt.length < 25) continue;
      var pScore = 1 + (pt.match(/,/g) || []).length + Math.min(3, pt.length / 100);
      var parent = p.parentElement;
      if (parent && parent !== el) score += pScore / 2;
      else score += pScore;
    }
    if (KEEP_TAGS[el.tagName] && el.tagName === "ARTICLE") score *= 1.25;
    if (el.tagName === "MAIN") score *= 1.15;
    if (/article|content|entry|post|story|main|body|text|blog/i.test(classId(el))) score *= 1.3;
    if (JUNK_PATTERN.test(classId(el))) score *= 0.2;
    var density = linkDensity(el);
    score *= Math.max(0.1, 1 - density * 1.5);
    score += Math.min(3, text.length / 800);
    return score;
  }

  function pickArticle() {
    var body = document.body;
    if (!body) return null;
    var best = null;
    var bestScore = 0;
    var nodes = body.querySelectorAll("article, main, [role='main'], section, div, td");
    for (var i = 0; i < nodes.length; i++) {
      var el = nodes[i];
      if (isHidden(el) || JUNK_PATTERN.test(classId(el))) continue;
      var score = scoreElement(el);
      if (score > bestScore) {
        bestScore = score;
        best = el;
      }
    }
    return best;
  }

  function sanitize(source) {
    var clone = source.cloneNode(true);
    var all = clone.querySelectorAll("*");
    for (var i = all.length - 1; i >= 0; i--) {
      var el = all[i];
      var tag = el.tagName;
      if (JUNK_TAGS[tag] || JUNK_PATTERN.test(classId(el)) || el.getAttribute("aria-hidden") === "true") {
        if (el.parentNode) el.parentNode.removeChild(el);
        continue;
      }
      if (!KEEP_TAGS[tag]) {
        // Unwrap unknown containers but keep their children.
        var parent = el.parentNode;
        if (!parent) continue;
        while (el.firstChild) parent.insertBefore(el.firstChild, el);
        parent.removeChild(el);
        continue;
      }
      // Strip attributes.
      var attrs = Array.prototype.slice.call(el.attributes);
      for (var j = 0; j < attrs.length; j++) {
        var name = attrs[j].name.toLowerCase();
        var keep = false;
        if (tag === "A" && name === "href") keep = /^https?:|^mailto:/i.test(attrs[j].value);
        else if (tag === "IMG" && (name === "src" || name === "srcset" || name === "alt")) keep = true;
        else if (tag === "SOURCE" && (name === "srcset" || name === "src" || name === "type")) keep = true;
        else if (tag === "TD" || tag === "TH") keep = name === "colspan" || name === "rowspan";
        else if (tag === "OL") keep = name === "start";
        if (!keep) el.removeAttribute(attrs[j].name);
      }
      if (tag === "IMG") {
        el.removeAttribute("loading");
        if (!el.getAttribute("src") && !el.getAttribute("srcset")) el.parentNode && el.parentNode.removeChild(el);
      }
    }
    // Remove empty containers.
    var remaining = clone.querySelectorAll("div, span, p, li, figure, section");
    for (var k = remaining.length - 1; k >= 0; k--) {
      var node = remaining[k];
      if (!cleanText(node.textContent) && !node.querySelector("img, picture, source, hr, br")) {
        if (node.parentNode) node.parentNode.removeChild(node);
      }
    }
    return clone;
  }

  function titleFor(article) {
    var heading = article ? article.querySelector("h1") : null;
    var headingText = heading ? cleanText(heading.textContent) : "";
    if (headingText.length >= 4 && headingText.length <= 200) return headingText;
    var docTitle = cleanText(document.title);
    var parts = docTitle.split(/\s+[|\-–—:]\s+/);
    return cleanText(parts[0] || docTitle) || "Reader";
  }

  function bylineFor(article) {
    if (!article) return "";
    var meta = document.querySelector("meta[name='author'], meta[property='article:author']");
    if (meta && meta.content) return cleanText(meta.content);
    var el = article.querySelector("[rel='author'], .author, .byline, [itemprop='author']");
    if (el) {
      var text = cleanText(el.textContent);
      if (text && text.length < 80) return text;
    }
    return "";
  }

  function extract() {
    var article = pickArticle();
    if (!article) return null;
    var cleaned = sanitize(article);
    var text = cleanText(cleaned.textContent);
    var paragraphs = cleaned.querySelectorAll("p");
    var paragraphCount = 0;
    var excerpt = "";
    for (var i = 0; i < paragraphs.length; i++) {
      var pt = cleanText(paragraphs[i].textContent);
      if (pt.length >= 40) {
        paragraphCount++;
        if (!excerpt) excerpt = pt.slice(0, 180);
      }
    }
    return { article: article, cleaned: cleaned, textLength: text.length, paragraphCount: paragraphCount, excerpt: excerpt, title: titleFor(article), byline: bylineFor(article) };
  }

  function check() {
    var result = extract();
    if (!result) return { available: false, title: "", excerpt: "", textLength: 0 };
    var available = result.textLength >= 400 && result.paragraphCount >= 2;
    return { available: available, title: result.title, excerpt: result.excerpt, textLength: result.textLength };
  }

  function paintTheme() {
    if (!overlay) return;
    var theme = THEMES[state.theme] || THEMES.light;
    overlay.style.background = theme.background;
    overlay.style.color = theme.color;
    var article = overlay.querySelector(".safari-reader-article");
    if (article) article.style.fontSize = Math.round(19 * state.fontSize / 100) + "px";
  }

  function buildOverlay(result) {
    var el = document.createElement("div");
    el.id = "__safari-reader-overlay";
    el.setAttribute("data-safari-reader", "open");
    el.style.cssText = "position:fixed;top:0;left:0;right:0;bottom:0;z-index:2147483646;overflow-y:auto;-webkit-overflow-scrolling:touch;font-family:-apple-system,BlinkMacSystemFont,'Helvetica Neue',Helvetica,Arial,sans-serif;";
    var bar = document.createElement("div");
    bar.style.cssText = "position:sticky;top:0;display:flex;align-items:center;gap:10px;padding:10px 18px;backdrop-filter:blur(14px);-webkit-backdrop-filter:blur(14px);border-bottom:1px solid rgba(127,127,127,0.25);z-index:2;";
    var title = document.createElement("div");
    title.textContent = "Reader";
    title.style.cssText = "font-weight:600;font-size:14px;flex:1;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;";
    bar.appendChild(title);
    function button(label, titleText, onClick) {
      var b = document.createElement("button");
      b.type = "button";
      b.textContent = label;
      b.title = titleText;
      b.style.cssText = "border:0;border-radius:8px;padding:6px 11px;font-size:14px;cursor:pointer;background:rgba(127,127,127,0.16);color:inherit;font-family:inherit;";
      b.addEventListener("click", onClick);
      bar.appendChild(b);
      return b;
    }
    button("A\u2212", "Smaller text", function () { state.fontSize = Math.max(70, state.fontSize - 10); paintTheme(); });
    button("A+", "Larger text", function () { state.fontSize = Math.min(200, state.fontSize + 10); paintTheme(); });
    button("Sepia", "Sepia theme", function () { state.theme = state.theme === "sepia" ? "light" : "sepia"; paintTheme(); });
    button("Dark", "Dark theme", function () { state.theme = state.theme === "dark" ? "light" : "dark"; paintTheme(); });
    button("Done", "Close Reader", function () { window.__safariReader.close(); });
    el.appendChild(bar);

    var wrap = document.createElement("div");
    wrap.style.cssText = "max-width:680px;margin:0 auto;padding:34px 22px 120px 22px;";
    var h1 = document.createElement("h1");
    h1.textContent = result.title;
    h1.style.cssText = "font-size:30px;line-height:1.2;letter-spacing:-0.01em;margin:0 0 8px 0;font-weight:700;";
    wrap.appendChild(h1);
    if (result.byline) {
      var byline = document.createElement("div");
      byline.textContent = result.byline;
      byline.style.cssText = "font-size:14px;opacity:0.65;margin-bottom:22px;";
      wrap.appendChild(byline);
    }
    var articleEl = document.createElement("div");
    articleEl.className = "safari-reader-article";
    articleEl.style.cssText = "line-height:1.62;font-family:Georgia,'Times New Roman',serif;overflow-wrap:break-word;";
    var style = document.createElement("style");
    style.textContent =
      ".safari-reader-article img,.safari-reader-article picture{max-width:100%;height:auto;display:block;margin:18px auto;border-radius:8px;}" +
      ".safari-reader-article p{margin:0 0 1.1em 0;}" +
      ".safari-reader-article h1,.safari-reader-article h2,.safari-reader-article h3{font-family:-apple-system,BlinkMacSystemFont,'Helvetica Neue',sans-serif;line-height:1.25;margin:1.4em 0 0.5em 0;}" +
      ".safari-reader-article a{text-decoration:underline;}" +
      ".safari-reader-article pre{overflow-x:auto;padding:12px;border-radius:8px;background:rgba(127,127,127,0.14);font-size:0.85em;}" +
      ".safari-reader-article blockquote{margin:1.2em 0;padding-left:16px;border-left:3px solid rgba(127,127,127,0.4);opacity:0.9;}" +
      ".safari-reader-article figure{margin:1.4em 0;}" +
      ".safari-reader-article figcaption{font-family:-apple-system,BlinkMacSystemFont,sans-serif;font-size:0.8em;opacity:0.65;text-align:center;}" +
      ".safari-reader-article table{border-collapse:collapse;width:100%;font-size:0.9em;}" +
      ".safari-reader-article td,.safari-reader-article th{border:1px solid rgba(127,127,127,0.35);padding:6px 8px;}";
    articleEl.appendChild(style);
    articleEl.appendChild(document.importNode(result.cleaned, true));
    wrap.appendChild(articleEl);
    el.appendChild(wrap);
    if (el.addEventListener) {
      el.addEventListener("keydown", function (e) {
        if (e.key === "Escape") { e.preventDefault(); e.stopPropagation(); window.__safariReader.close(); }
      });
    }
    return el;
  }

  window.__safariReader = {
    check: function () { return JSON.stringify(check()); },
    open: function (theme, fontSize) {
      if (overlay) { state.theme = theme || state.theme; state.fontSize = fontSize || state.fontSize; paintTheme(); return JSON.stringify({ ok: true, alreadyOpen: true }); }
      var result = extract();
      if (!result || result.textLength < 200) return JSON.stringify({ ok: false, reason: "No article found on this page" });
      state.theme = THEMES[theme] ? theme : "light";
      state.fontSize = Math.max(70, Math.min(200, Number(fontSize) || 100));
      overlay = buildOverlay(result);
      document.documentElement.appendChild(overlay);
      document.documentElement.style.overflow = "hidden";
      paintTheme();
      return JSON.stringify({ ok: true, title: result.title, textLength: result.textLength });
    },
    close: function () {
      if (overlay && overlay.parentNode) overlay.parentNode.removeChild(overlay);
      overlay = null;
      document.documentElement.style.overflow = "";
      return JSON.stringify({ ok: true });
    },
    isOpen: function () { return overlay ? "true" : "false"; },
    setTheme: function (theme, fontSize) {
      if (THEMES[theme]) state.theme = theme;
      if (fontSize) state.fontSize = Math.max(70, Math.min(200, Number(fontSize) || 100));
      paintTheme();
      return JSON.stringify({ ok: true });
    }
  };
})();
