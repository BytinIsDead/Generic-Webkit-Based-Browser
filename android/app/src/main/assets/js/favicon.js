// Discovers favicon candidates for the current page.
// Returns a JSON string: {"icons":["https://...", ...]}
(function () {
  var icons = [];
  function add(href) {
    if (!href) return;
    try {
      var absolute = new URL(href, document.baseURI).href;
      if (!/^https?:|^data:/i.test(absolute)) return;
      if (absolute.length > 200000) return;
      if (icons.indexOf(absolute) < 0) icons.push(absolute);
    } catch (e) { /* ignore */ }
  }
  var links = document.querySelectorAll('link[rel~="icon"], link[rel="shortcut icon"], link[rel="apple-touch-icon"], link[rel="apple-touch-icon-precomposed"], link[rel="mask-icon"]');
  var large = [];
  var other = [];
  for (var i = 0; i < links.length; i++) {
    var rel = String(links[i].getAttribute("rel") || "").toLowerCase();
    var sizes = String(links[i].getAttribute("sizes") || "");
    var href = links[i].getAttribute("href");
    if (rel.indexOf("mask-icon") >= 0) continue;
    if (/%s/i.test(href || "")) continue;
    // Try larger declared icons before smaller ones and before the /favicon.ico fallback.
    if (/(^|\s)(32x32|48x48|64x64|96x96|128x128|180x180|192x192)(\s|$)/i.test(sizes)) large.push(href);
    else other.push(href);
  }
  for (var a = 0; a < large.length; a++) add(large[a]);
  for (var b = 0; b < other.length; b++) add(other[b]);
  if (location.protocol === "http:" || location.protocol === "https:") {
    add(location.origin + "/favicon.ico");
  }
  JSON.stringify({ icons: icons.slice(0, 6) });
})();
