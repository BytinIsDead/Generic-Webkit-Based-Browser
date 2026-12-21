// Reading Tint content script: applies the saved tint and answers popup requests.
(function () {
  function apply(enabled) {
    var root = document.documentElement;
    if (!root) return;
    if (enabled) root.setAttribute("data-reading-tint", "on");
    else root.removeAttribute("data-reading-tint");
  }

  chrome.storage.local.get({ tintEnabled: false }, function (items) {
    apply(!!items.tintEnabled);
  });

  chrome.runtime.onMessage.addListener(function (message, sender, sendResponse) {
    if (message && message.type === "reading-tint:set") {
      apply(!!message.enabled);
      sendResponse({ ok: true, enabled: !!message.enabled });
    } else if (message && message.type === "reading-tint:get") {
      sendResponse({ ok: true, enabled: document.documentElement.getAttribute("data-reading-tint") === "on" });
    }
    return false;
  });
})();
