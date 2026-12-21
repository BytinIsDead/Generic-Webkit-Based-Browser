// Find on Page with match highlighting (CSS Custom Highlight API).
// Installed once per page load: window.__safariFind(query, forward, matchCase) -> JSON string
//                                        window.__safariFindClear() -> JSON string
(function () {
  if (window.__safariFindInstalled) return;
  window.__safariFindInstalled = true;

  var HIGHLIGHT = "safari-find";
  var CURRENT = "safari-find-current";
  var state = { query: "", matchCase: false, ranges: [], index: -1 };

  function ensureStyles() {
    if (document.getElementById("__safari-find-style")) return;
    var style = document.createElement("style");
    style.id = "__safari-find-style";
    style.textContent =
      "::highlight(safari-find){background-color:#ffe066;color:#000;}" +
      "::highlight(safari-find-current){background-color:#ff9f0a;color:#000;}";
    (document.head || document.documentElement).appendChild(style);
  }

  function collect(query, matchCase) {
    var ranges = [];
    if (!query) return ranges;
    var root = document.body || document.documentElement;
    if (!root || !document.createTreeWalker) return ranges;
    var walker = document.createTreeWalker(root, NodeFilter.SHOW_TEXT, {
      acceptNode: function (node) {
        if (!node.nodeValue) return NodeFilter.FILTER_REJECT;
        var parent = node.parentElement;
        if (!parent) return NodeFilter.FILTER_REJECT;
        var tag = parent.tagName;
        if (tag === "SCRIPT" || tag === "STYLE" || tag === "NOSCRIPT" || tag === "TEMPLATE" || tag === "TEXTAREA") return NodeFilter.FILTER_REJECT;
        if (parent.isContentEditable) return NodeFilter.FILTER_REJECT;
        return NodeFilter.FILTER_ACCEPT;
      }
    });
    var needle = matchCase ? query : query.toLowerCase();
    var node;
    while ((node = walker.nextNode())) {
      var text = matchCase ? node.nodeValue : node.nodeValue.toLowerCase();
      var from = 0;
      while (true) {
        var at = text.indexOf(needle, from);
        if (at < 0) break;
        var range = document.createRange();
        range.setStart(node, at);
        range.setEnd(node, at + needle.length);
        ranges.push(range);
        from = at + needle.length;
        if (ranges.length >= 5000) break;
      }
      if (ranges.length >= 5000) break;
    }
    return ranges;
  }

  function paint() {
    if (!window.CSS || !CSS.highlights || typeof Highlight === "undefined") return false;
    CSS.highlights.delete(HIGHLIGHT);
    CSS.highlights.delete(CURRENT);
    if (!state.ranges.length) return true;
    var all = new Highlight();
    for (var i = 0; i < state.ranges.length; i++) all.add(state.ranges[i]);
    CSS.highlights.set(HIGHLIGHT, all);
    var current = state.ranges[state.index];
    if (current) {
      var one = new Highlight();
      one.add(current);
      CSS.highlights.set(CURRENT, one);
    }
    return true;
  }

  function reveal() {
    var range = state.ranges[state.index];
    if (!range) return;
    var node = range.startContainer;
    var el = node && (node.parentElement || (node.nodeType === 1 ? node : null));
    if (el && el.scrollIntoView) {
      try { el.scrollIntoView({ block: "center", inline: "nearest" }); } catch (e) { el.scrollIntoView(); }
    }
  }

  function result() {
    return JSON.stringify({ count: state.ranges.length, index: state.index, query: state.query });
  }

  window.__safariFind = function (query, forward, matchCase) {
    ensureStyles();
    query = String(query === null || query === undefined ? "" : query);
    forward = forward !== false;
    matchCase = !!matchCase;
    if (query !== state.query || matchCase !== state.matchCase) {
      state.query = query;
      state.matchCase = matchCase;
      state.ranges = collect(query, matchCase);
      state.index = state.ranges.length ? (forward ? 0 : state.ranges.length - 1) : -1;
    } else if (state.ranges.length) {
      var step = forward ? 1 : -1;
      state.index = (state.index + step + state.ranges.length) % state.ranges.length;
    }
    paint();
    reveal();
    return result();
  };

  window.__safariFindClear = function () {
    state.query = "";
    state.ranges = [];
    state.index = -1;
    if (window.CSS && CSS.highlights) {
      CSS.highlights.delete(HIGHLIGHT);
      CSS.highlights.delete(CURRENT);
    }
    return result();
  };
})();
