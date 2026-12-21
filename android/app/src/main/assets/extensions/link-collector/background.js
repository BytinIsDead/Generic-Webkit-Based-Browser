// Link Collector background page: stores collected links, keeps the badge in sync
// and blocks main-frame requests to known ad hosts.
var MAX_LINKS = 50;

function refreshBadge() {
  chrome.storage.local.get({ links: [] }, function (items) {
    var count = items.links ? items.links.length : 0;
    chrome.browserAction.setBadgeText({ text: count ? String(count) : "" });
    chrome.browserAction.setBadgeBackgroundColor({ color: "#0071e3" });
  });
}

chrome.runtime.onInstalled.addListener(function () { refreshBadge(); });
chrome.runtime.onStartup.addListener(function () { refreshBadge(); });

chrome.runtime.onMessage.addListener(function (message, sender, sendResponse) {
  if (!message || message.type !== "link-collector:add") return false;
  chrome.storage.local.get({ links: [] }, function (items) {
    var links = items.links || [];
    links.unshift({
      url: message.url,
      title: message.title || message.url,
      page: sender.tab ? sender.tab.url : "",
      addedAt: Date.now()
    });
    if (links.length > MAX_LINKS) links = links.slice(0, MAX_LINKS);
    chrome.storage.local.set({ links: links }, function () {
      refreshBadge();
      sendResponse({ ok: true, count: links.length });
    });
  });
  return true; // sendResponse will be called asynchronously
});

// Manifest V2 blocking webRequest filter. The browser applies it to main-frame navigations.
chrome.webRequest.onBeforeRequest.addListener(
  function () { return { cancel: true }; },
  { urls: ["*://*.doubleclick.net/*", "*://ads.example.com/*"], types: ["main_frame"] },
  ["blocking"]
);
