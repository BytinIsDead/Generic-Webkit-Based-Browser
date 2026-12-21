// Link Collector popup: lists saved links and clears the queue.
(function () {
  var list = document.getElementById("list");
  var empty = document.getElementById("empty");
  var clear = document.getElementById("clear");

  function render(links) {
    list.innerHTML = "";
    links = links || [];
    empty.className = links.length ? "empty hidden" : "empty";
    for (var i = 0; i < links.length; i++) {
      var li = document.createElement("li");
      var a = document.createElement("a");
      a.href = links[i].url;
      a.textContent = links[i].title || links[i].url;
      a.target = "_blank";
      a.rel = "noopener";
      li.appendChild(a);
      if (links[i].page) {
        var page = document.createElement("div");
        page.className = "page";
        page.textContent = links[i].page;
        li.appendChild(page);
      }
      list.appendChild(li);
    }
  }

  chrome.storage.local.get({ links: [] }, function (items) { render(items.links); });

  chrome.storage.onChanged.addListener(function (changes) {
    if (changes.links) render(changes.links.newValue);
  });

  clear.addEventListener("click", function () {
    chrome.storage.local.set({ links: [] }, function () {
      chrome.browserAction.setBadgeText({ text: "" });
      render([]);
    });
  });
})();
