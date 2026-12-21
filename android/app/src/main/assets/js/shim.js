// WebKit Browser Manifest V2 runtime shim.
// Injected into extension content scripts and extension pages (background, popup, options).
// Native side: browser::ExtensionRuntime (core/src/extension_runtime.cpp).
// Transport:
//   "webkit" -> window.webkit.messageHandlers.safariExt.postMessage(JSON string)
//               responses/events arrive via window.__safariExtDeliver(contextId, message)
//   "prompt" -> window.prompt("__safariExt__" + JSON string) returns the JSON response
//               (used on Android/WPE where no script message handler exists).
(function () {
  if (window.__safariExtLibInstalled) return;
  window.__safariExtLibInstalled = true;

  var contexts = {};

  window.__safariExtDeliver = function (contextId, message) {
    var ctx = contexts[contextId];
    if (ctx) {
      try { ctx.deliver(message); } catch (e) { console.error("[safari-ext] delivery failed:", e); }
    }
  };

  function makeEvent() {
    var list = [];
    return {
      addListener: function (fn) { if (typeof fn === "function" && list.indexOf(fn) < 0) list.push(fn); },
      removeListener: function (fn) { var i = list.indexOf(fn); if (i >= 0) list.splice(i, 1); },
      hasListener: function (fn) { return list.indexOf(fn) >= 0; },
      _listeners: function () { return list.slice(); }
    };
  }

  function noop() {}

  window.__safariExtBoot = function (boot) {
    var extId = boot.extId;
    var contextId = boot.contextId;
    var transport = boot.transport || "webkit";
    var manifest = boot.manifest || {};
    var messages = boot.messages || {};
    var pending = {};
    var nextId = 0;
    var lastError;

    var ev = {
      onMessage: makeEvent(),
      onInstalled: makeEvent(),
      onStartup: makeEvent(),
      onStorageChanged: makeEvent(),
      onActionClicked: makeEvent(),
      onTabCreated: makeEvent(),
      onTabUpdated: makeEvent(),
      onTabActivated: makeEvent(),
      onTabRemoved: makeEvent()
    };

    function send(method, params, callback) {
      if (typeof params === "function") {
        callback = params;
        params = null;
      }
      var id = ++nextId;
      var req = { id: id, method: method, params: params === undefined ? null : params };
      var envelope = JSON.stringify({ ext: extId, ctx: contextId, req: req });
      var promise = new Promise(function (resolve, reject) {
        if (transport === "prompt") {
          var text = null;
          try { text = window.prompt("__safariExt__" + envelope); } catch (e) { text = null; }
          var resp = null;
          try { resp = text ? JSON.parse(text) : null; } catch (e2) { resp = null; }
          if (resp && resp.ok) resolve(resp.result === undefined ? undefined : resp.result);
          else reject(new Error(resp && resp.error ? resp.error : "The browser did not answer the extension request"));
          return;
        }
        pending[id] = { resolve: resolve, reject: reject };
        try {
          window.webkit.messageHandlers.safariExt.postMessage(envelope);
        } catch (e3) {
          delete pending[id];
          reject(new Error("Native extension bridge is unavailable"));
        }
      });
      if (typeof callback === "function") {
        promise.then(function (result) {
          lastError = undefined;
          try { callback(result); } catch (e) { setTimeout(function () { throw e; }, 0); }
        }, function (err) {
          lastError = { message: err && err.message ? err.message : String(err) };
          try { callback(undefined); } catch (e) { setTimeout(function () { throw e; }, 0); }
          lastError = undefined;
        });
      }
      return promise;
    }

    function fireOnMessage(data) {
      var listeners = ev.onMessage._listeners();
      var responded = false;
      var responseValue;
      var asyncMode = false;
      function sendResponse(value) {
        if (responded) return;
        responded = true;
        responseValue = value;
        if (asyncMode) {
          send("runtime._respond", { messageId: data.messageId, response: value === undefined ? null : value });
        }
      }
      for (var i = 0; i < listeners.length; i++) {
        try {
          if (listeners[i](data.message, data.sender, sendResponse) === true) asyncMode = true;
        } catch (e) {
          console.error("[safari-ext] onMessage listener failed:", e);
        }
      }
      if (!asyncMode) {
        send("runtime._respond", { messageId: data.messageId, response: responded && responseValue !== undefined ? responseValue : null });
      } else if (responded) {
        send("runtime._respond", { messageId: data.messageId, response: responseValue === undefined ? null : responseValue });
      }
    }

    function dispatchEvent(name, data) {
      var list = ev[name]._listeners();
      for (var i = 0; i < list.length; i++) {
        try {
          switch (name) {
            case "onMessage":
              // handled by fireOnMessage
              break;
            case "onStorageChanged":
              list[i](data.changes || {}, data.areaName || "local");
              break;
            case "onActionClicked":
              list[i](data.tab || {});
              break;
            case "onTabCreated":
            case "onTabActivated":
            case "onTabRemoved":
              list[i].apply(null, data.args || []);
              break;
            case "onTabUpdated":
              list[i](data.tabId, data.changeInfo || {}, data.tab || {});
              break;
            case "onInstalled":
            case "onStartup":
              list[i](data.details || {});
              break;
          }
        } catch (e) {
          console.error("[safari-ext] listener for " + name + " failed:", e);
        }
      }
    }

    function deliver(message) {
      if (!message) return;
      if (message.pendingId !== undefined) {
        var p = pending[message.pendingId];
        if (p) {
          delete pending[message.pendingId];
          if (message.ok) p.resolve(message.result === undefined ? undefined : message.result);
          else p.reject(new Error(message.error || "Unknown extension error"));
        }
        return;
      }
      if (message.event === "runtime.onMessage") {
        fireOnMessage(message.data || {});
        return;
      }
      if (message.event === "storage.onChanged") {
        dispatchEvent("onStorageChanged", message.data || {});
        return;
      }
      if (message.event === "browserAction.onClicked") {
        dispatchEvent("onActionClicked", message.data || {});
        return;
      }
      if (message.event === "tabs.onCreated") { dispatchEvent("onTabCreated", message.data || {}); return; }
      if (message.event === "tabs.onUpdated") { dispatchEvent("onTabUpdated", message.data || {}); return; }
      if (message.event === "tabs.onActivated") { dispatchEvent("onTabActivated", message.data || {}); return; }
      if (message.event === "tabs.onRemoved") { dispatchEvent("onTabRemoved", message.data || {}); return; }
      if (message.event === "runtime.onInstalled") { dispatchEvent("onInstalled", message.data || {}); return; }
      if (message.event === "runtime.onStartup") { dispatchEvent("onStartup", message.data || {}); return; }
    }

    contexts[contextId] = { deliver: deliver };

    // ---- chrome.* namespaces -------------------------------------------------

    function storageArea(area) {
      return {
        get: function (keys, cb) {
          if (typeof keys === "function") { cb = keys; keys = null; }
          return send("storage." + area + ".get", { keys: keys === undefined ? null : keys }, cb).then(function (r) { return r || {}; });
        },
        set: function (items, cb) {
          return send("storage." + area + ".set", { items: items || {} }, cb).then(noop);
        },
        remove: function (keys, cb) {
          return send("storage." + area + ".remove", { keys: keys }, cb).then(noop);
        },
        clear: function (cb) {
          return send("storage." + area + ".clear", {}, cb).then(noop);
        }
      };
    }

    function actionNamespace() {
      function call(method, details, cb) {
        if (typeof details === "function") { cb = details; details = {}; }
        return send("browserAction." + method, { details: details || {} }, cb);
      }
      return {
        setTitle: function (details, cb) { return call("setTitle", details, cb).then(noop); },
        getTitle: function (details, cb) { return call("getTitle", details, cb); },
        setBadgeText: function (details, cb) { return call("setBadgeText", details, cb).then(noop); },
        getBadgeText: function (details, cb) { return call("getBadgeText", details, cb); },
        setBadgeBackgroundColor: function (details, cb) { return call("setBadgeBackgroundColor", details, cb).then(noop); },
        setIcon: function (details, cb) { return call("setIcon", details, cb).then(noop); },
        setPopup: function (details, cb) { return call("setPopup", details, cb).then(noop); },
        getPopup: function (details, cb) { return call("getPopup", details, cb); },
        onClicked: ev.onActionClicked
      };
    }

    function messageArg(args) {
      var cb = null;
      if (args.length && typeof args[args.length - 1] === "function") cb = args.pop();
      var message = args.length ? args[0] : undefined;
      return { message: message === undefined ? null : message, callback: cb };
    }

    var chrome = {};

    chrome.runtime = {
      id: extId,
      get lastError() { return lastError; },
      getManifest: function () { return JSON.parse(JSON.stringify(manifest)); },
      getURL: function (path) {
        return "safari-ext://" + extId + "/" + String(path === undefined ? "" : path).replace(/^\/+/, "");
      },
      sendMessage: function () {
        var a = messageArg(Array.prototype.slice.call(arguments));
        return send("runtime.sendMessage", { message: a.message }, a.callback);
      },
      onMessage: ev.onMessage,
      onInstalled: ev.onInstalled,
      onStartup: ev.onStartup
    };

    chrome.storage = {
      local: storageArea("local"),
      sync: storageArea("sync"),
      onChanged: ev.onStorageChanged
    };

    chrome.tabs = {
      query: function (info, cb) {
        if (typeof info === "function") { cb = info; info = {}; }
        return send("tabs.query", { queryInfo: info || {} }, cb);
      },
      get: function (tabId, cb) { return send("tabs.get", { tabId: tabId }, cb); },
      create: function (props, cb) {
        if (typeof props === "function") { cb = props; props = {}; }
        return send("tabs.create", { props: props || {} }, cb);
      },
      update: function (tabId, props, cb) {
        if (typeof tabId === "object" && tabId !== null) { cb = props; props = tabId; tabId = undefined; }
        if (typeof props === "function") { cb = props; props = {}; }
        return send("tabs.update", { tabId: tabId === undefined ? null : tabId, props: props || {} }, cb);
      },
      remove: function (tabIds, cb) { return send("tabs.remove", { tabIds: tabIds }, cb).then(noop); },
      reload: function (tabId, cb) {
        if (typeof tabId === "function") { cb = tabId; tabId = undefined; }
        return send("tabs.reload", { tabId: tabId === undefined ? null : tabId }, cb).then(noop);
      },
      sendMessage: function (tabId, message, cb) {
        if (typeof message === "function") { cb = message; message = null; }
        return send("tabs.sendMessage", { tabId: tabId, message: message === undefined ? null : message }, cb);
      },
      executeScript: function (tabId, details, cb) {
        if (typeof details === "function") { cb = details; details = {}; }
        return send("tabs.executeScript", { tabId: tabId, details: details || {} }, cb);
      },
      insertCSS: function (tabId, details, cb) {
        if (typeof details === "function") { cb = details; details = {}; }
        return send("tabs.insertCSS", { tabId: tabId, details: details || {} }, cb).then(noop);
      },
      onCreated: ev.onTabCreated,
      onUpdated: ev.onTabUpdated,
      onActivated: ev.onTabActivated,
      onRemoved: ev.onTabRemoved
    };

    chrome.browserAction = actionNamespace();
    chrome.pageAction = actionNamespace();

    chrome.windows = {
      create: function (props, cb) {
        if (typeof props === "function") { cb = props; props = {}; }
        return send("windows.create", { props: props || {} }, cb);
      }
    };

    chrome.i18n = {
      getMessage: function (name, substitutions) {
        var entry = messages[name];
        if (!entry && name) {
          var lower = String(name).toLowerCase();
          for (var key in messages) {
            if (Object.prototype.hasOwnProperty.call(messages, key) && key.toLowerCase() === lower) { entry = messages[key]; break; }
          }
        }
        if (!entry) return "";
        var message = entry.message || "";
        var subs = substitutions === undefined ? [] : (Array.isArray(substitutions) ? substitutions : [substitutions]);
        message = message.replace(/\$\$|\$([1-9])/g, function (match, index) {
          if (match === "$$") return "$";
          var value = subs[Number(index) - 1];
          return value === undefined || value === null ? "" : String(value);
        });
        return message;
      },
      getUILanguage: function () { return navigator.language || "en-US"; }
    };

    chrome.webRequest = {
      onBeforeRequest: {
        addListener: function (fn, filter, extraInfo) {
          var blocking = Array.isArray(extraInfo) && extraInfo.indexOf("blocking") >= 0;
          if (blocking) send("webRequest.addBlockingListener", { filter: filter || {} }).then(noop, noop);
        },
        removeListener: noop,
        hasListener: function () { return false; }
      },
      onBeforeSendHeaders: { addListener: noop, removeListener: noop, hasListener: function () { return false; } },
      onCompleted: { addListener: noop, removeListener: noop, hasListener: function () { return false; } },
      onErrorOccurred: { addListener: noop, removeListener: noop, hasListener: function () { return false; } }
    };

    // Legacy chrome.extension aliases used by older Manifest V2 extensions.
    chrome.extension = {
      getURL: chrome.runtime.getURL,
      getManifest: chrome.runtime.getManifest,
      sendMessage: chrome.runtime.sendMessage,
      onMessage: ev.onMessage,
      onInstalled: ev.onInstalled,
      onStartup: ev.onStartup
    };

    return chrome;
  };
})();
