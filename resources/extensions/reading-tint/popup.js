// Reading Tint popup: stores the preference and tells the active tab to update.
(function () {
  var button = document.getElementById("toggle");
  var status = document.getElementById("status");
  var enabled = false;

  function render() {
    button.textContent = enabled ? "Turn Off" : "Turn On";
    button.className = enabled ? "off" : "";
  }

  function notifyActiveTab() {
    chrome.tabs.query({ active: true, currentWindow: true }, function (tabs) {
      var tab = tabs && tabs[0];
      if (!tab) {
        status.textContent = "No active tab.";
        return;
      }
      chrome.tabs.sendMessage(tab.id, { type: "reading-tint:set", enabled: enabled }, function (response) {
        if (chrome.runtime.lastError) status.textContent = "Open a regular web page to apply the tint.";
        else status.textContent = enabled ? "Tint is on for this tab." : "Tint is off for this tab.";
      });
    });
  }

  chrome.storage.local.get({ tintEnabled: false }, function (items) {
    enabled = !!items.tintEnabled;
    render();
  });

  button.addEventListener("click", function () {
    enabled = !enabled;
    render();
    var items = {};
    items.tintEnabled = enabled;
    chrome.storage.local.set(items, function () {
      notifyActiveTab();
    });
  });

  chrome.storage.onChanged.addListener(function (changes) {
    if (changes.tintEnabled) {
      enabled = !!changes.tintEnabled.newValue;
      render();
    }
  });
})();
