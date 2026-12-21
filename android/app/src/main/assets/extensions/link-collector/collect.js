// Link Collector content script: Shift+click a link to save it to the queue.
(function () {
  function toast(text) {
    var note = document.createElement("div");
    note.textContent = text;
    note.style.cssText = "position:fixed;left:50%;bottom:26px;transform:translateX(-50%);z-index:2147483647;background:rgba(28,28,30,0.92);color:#fff;font:13px/1.3 -apple-system,BlinkMacSystemFont,'Segoe UI',sans-serif;padding:9px 15px;border-radius:10px;pointer-events:none;opacity:0;transition:opacity 0.2s ease;";
    document.documentElement.appendChild(note);
    requestAnimationFrame(function () { note.style.opacity = "1"; });
    setTimeout(function () {
      note.style.opacity = "0";
      setTimeout(function () { if (note.parentNode) note.parentNode.removeChild(note); }, 250);
    }, 1600);
  }

  document.addEventListener("click", function (event) {
    if (!event.shiftKey || event.button !== 0) return;
    var anchor = event.target && event.target.closest ? event.target.closest("a[href]") : null;
    if (!anchor || !/^https?:/i.test(anchor.href)) return;
    event.preventDefault();
    event.stopPropagation();
    var url = anchor.href;
    var title = (anchor.textContent || "").replace(/\s+/g, " ").trim().slice(0, 140) || url;
    chrome.runtime.sendMessage({ type: "link-collector:add", url: url, title: title }, function (response) {
      if (chrome.runtime.lastError) {
        toast("Link Collector is not available");
        return;
      }
      toast("Saved to Link Collector (" + (response && response.count ? response.count : 1) + ")");
    });
  }, true);
})();
