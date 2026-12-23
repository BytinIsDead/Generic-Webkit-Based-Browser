// WebKit Browser Manifest V2 runtime shim.
// Injected into extension content scripts and extension pages (background, popup, options).
// Native side: browser::ExtensionRuntime (core/src/extension_runtime.cpp).
// Transport:
//   "webkit" -> window.webkit.messageHandlers.safariExt.postMessage(JSON string)
//               responses/events arrive via window.__safariExtDeliver(contextId, message)
//   "prompt" -> window.prompt("__safariExt__" + JSON string) returns the JSON response
//               (used on Android/WPE where no script message handler exists).
//
// Security notes:
//   * Every request carries the per-context capability token from boot.token. The native runtime
//     rejects requests whose token does not match the registered context.
//   * chrome.* APIs run with the permissions declared in manifest.json; privileged methods are
//     checked again on the native side (storage, tabs, webRequest, host permissions).
var __safariExtBootImpl = (function () {
  // Shared per-window registry of extension contexts. Kept off the shim's local scope so
  // several content scripts in one document can each register a context, while the boot
  // factory itself stays a local variable that page scripts cannot replace.
  var contexts = null;
  try { contexts = window.__safariExtContexts || null; } catch (e) { contexts = null; }
  if (!contexts) {
    contexts = Object.create(null);
    try {
      Object.defineProperty(window, "__safariExtContexts", { value: contexts, writable: false, configurable: false });
    } catch (e) {
      try { window.__safariExtContexts = contexts; contexts = window.__safariExtContexts || contexts; } catch (e2) {}
    }
  }

  var deliver = function (contextId, message) {
    var ctx = contexts[contextId];
    if (ctx) {
      try { ctx.deliver(message); } catch (e) { console.error("[safari-ext] delivery failed:", e); }
    }
  };
  if (typeof window.__safariExtDeliver !== "function") {
    try {
      Object.defineProperty(window, "__safariExtDeliver", { value: deliver, writable: false, configurable: false });
    } catch (e) {
      try { window.__safariExtDeliver = deliver; } catch (e2) {}
    }
  }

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

  function invokeAsync(fn, args) {
    if (typeof fn !== "function") return;
    try { fn.apply(null, args || []); } catch (e) { setTimeout(function () { throw e; }, 0); }
  }

  var STORAGE_INFO = {
    local: { QUOTA_BYTES: 5242880 },
    sync: {
      QUOTA_BYTES: 102400,
      QUOTA_BYTES_PER_ITEM: 8192,
      MAX_ITEMS: 512,
      MAX_WRITE_OPERATIONS_PER_HOUR: 1800,
      MAX_WRITE_OPERATIONS_PER_MINUTE: 120
    },
    session: { QUOTA_BYTES: 10485760 }
  };

  function bootContext(boot) {
    var extId = boot.extId;
    var contextId = boot.contextId;
    var token = boot.token || "";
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
      onTabRemoved: makeEvent(),
      onAlarm: makeEvent(),
      onMenuClicked: makeEvent()
    };

    function send(method, params, callback) {
      if (typeof params === "function") {
        callback = params;
        params = null;
      }
      var id = ++nextId;
      var req = { id: id, method: method, params: params === undefined ? null : params };
      var envelope = JSON.stringify({ ext: extId, ctx: contextId, token: token, req: req });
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
        // Chrome-style callback: chrome.runtime.lastError is set only while the callback runs.
        // The returned promise resolves after the callback so callers that ignore it never see
        // an unhandled rejection.
        return promise.then(function (result) {
          lastError = undefined;
          invokeAsync(callback, [result]);
        }, function (err) {
          lastError = { message: err && err.message ? err.message : String(err) };
          invokeAsync(callback, [undefined]);
          lastError = undefined;
        });
      }
      return promise;
    }

    function fireOnMessage(data) {
      var listeners = ev.onMessage._listeners();
      var responded = false;
      var finished = false;
      var responseValue;
      var asyncMode = false;
      function finish(value) {
        if (finished) return;
        finished = true;
        send("runtime._respond", {
          messageId: data.messageId,
          response: value === undefined ? null : value
        }).then(noop, noop);
      }
      function sendResponse(value) {
        if (responded) return;
        responded = true;
        responseValue = value;
        if (asyncMode) finish(value);
      }
      for (var i = 0; i < listeners.length; i++) {
        try {
          var ret = listeners[i](data.message, data.sender, sendResponse);
          if (ret === true) {
            asyncMode = true;
          } else if (ret && typeof ret.then === "function") {
            // Promise-returning listeners (WebExtension style) keep the channel open.
            asyncMode = true;
            ret.then(function (value) {
              if (!responded) {
                responded = true;
                finish(value);
              }
            }, function () {
              if (!responded) finish(null);
            });
          }
        } catch (e) {
          console.error("[safari-ext] onMessage listener failed:", e);
        }
      }
      if (!asyncMode) {
        finish(responded ? responseValue : null);
      } else if (responded) {
        finish(responseValue);
      }
    }

    function dispatchEvent(name, data) {
      var list = ev[name]._listeners();
      for (var i = 0; i < list.length; i++) {
        try {
          switch (name) {
            case "onMessage":
              break; // handled by fireOnMessage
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
            case "onAlarm":
              list[i](data.alarm || data || {});
              break;
            case "onMenuClicked":
              list[i](data.info || {}, data.tab || {});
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
      if (message.event === "alarms.onAlarm") { dispatchEvent("onAlarm", message.data || {}); return; }
      if (message.event === "contextMenus.onClicked") { dispatchEvent("onMenuClicked", message.data || {}); return; }
    }

    contexts[contextId] = { deliver: deliver };

    // ---- chrome.storage ------------------------------------------------------

    function storageArea(area) {
      var info = STORAGE_INFO[area] || {};
      function request(op, params, cb) {
        return send("storage." + area + "." + op, params, cb);
      }
      return {
        QUOTA_BYTES: info.QUOTA_BYTES,
        QUOTA_BYTES_PER_ITEM: info.QUOTA_BYTES_PER_ITEM,
        MAX_ITEMS: info.MAX_ITEMS,
        MAX_WRITE_OPERATIONS_PER_HOUR: info.MAX_WRITE_OPERATIONS_PER_HOUR,
        MAX_WRITE_OPERATIONS_PER_MINUTE: info.MAX_WRITE_OPERATIONS_PER_MINUTE,
        get: function (keys, cb) {
          if (typeof keys === "function") { cb = keys; keys = null; }
          var requestPromise = request("get", { keys: keys === undefined ? null : keys }, cb);
          return cb ? requestPromise : requestPromise.then(function (r) { return r || {}; });
        },
        set: function (items, cb) {
          var requestPromise = request("set", { items: items || {} }, cb);
          return cb ? requestPromise : requestPromise.then(noop);
        },
        remove: function (keys, cb) {
          var requestPromise = request("remove", { keys: keys }, cb);
          return cb ? requestPromise : requestPromise.then(noop);
        },
        clear: function (cb) {
          var requestPromise = request("clear", {}, cb);
          return cb ? requestPromise : requestPromise.then(noop);
        },
        getBytesInUse: function (keys, cb) {
          if (typeof keys === "function") { cb = keys; keys = null; }
          var requestPromise = request("getBytesInUse", { keys: keys === undefined ? null : keys }, cb);
          return cb ? requestPromise : requestPromise.then(function (r) { return r || 0; });
        }
      };
    }

    // ---- chrome.browserAction / pageAction ---------------------------------------

    function actionNamespace() {
      function call(method, details, cb) {
        if (typeof details === "function") { cb = details; details = {}; }
        var requestPromise = send("browserAction." + method, { details: details || {} }, cb);
        if (method === "getTitle" || method === "getBadgeText" || method === "getPopup")
          return cb ? requestPromise : requestPromise;
        return cb ? requestPromise : requestPromise.then(noop);
      }
      return {
        setTitle: function (details, cb) { return call("setTitle", details, cb); },
        getTitle: function (details, cb) { return call("getTitle", details, cb); },
        setBadgeText: function (details, cb) { return call("setBadgeText", details, cb); },
        getBadgeText: function (details, cb) { return call("getBadgeText", details, cb); },
        setBadgeBackgroundColor: function (details, cb) { return call("setBadgeBackgroundColor", details, cb); },
        setIcon: function (details, cb) { return call("setIcon", details, cb); },
        setPopup: function (details, cb) { return call("setPopup", details, cb); },
        getPopup: function (details, cb) { return call("getPopup", details, cb); },
        openPopup: function (cb) { if (typeof cb === "function") setTimeout(cb, 0); return Promise.resolve(); },
        onClicked: ev.onActionClicked
      };
    }

    var chrome = {};

    function runtimeSendMessage() {
      var args = Array.prototype.slice.call(arguments);
      var cb = null;
      if (args.length && typeof args[args.length - 1] === "function") cb = args.pop();
      var message = args.length ? args[0] : undefined;
      return send("runtime.sendMessage", { message: message === undefined ? null : message }, cb);
    }

    chrome.runtime = {
      id: extId,
      get lastError() { return lastError; },
      getManifest: function () { return JSON.parse(JSON.stringify(manifest)); },
      getURL: function (path) {
        return "safari-ext://" + extId + "/" + String(path === undefined ? "" : path).replace(/^\/+/, "");
      },
      sendMessage: runtimeSendMessage,
      connect: function () {
        var messageListeners = makeEvent();
        var disconnectListeners = makeEvent();
        return { name: "", sender: {}, onMessage: messageListeners, onDisconnect: disconnectListeners, postMessage: noop, disconnect: noop };
      },
      reload: function () { return Promise.resolve(); },
      onMessage: ev.onMessage,
      onInstalled: ev.onInstalled,
      onStartup: ev.onStartup,
      onConnect: makeEvent(),
      onUpdateAvailable: makeEvent()
    };

    chrome.storage = {
      local: storageArea("local"),
      sync: storageArea("sync"),
      session: storageArea("session"),
      onChanged: ev.onStorageChanged
    };

    chrome.tabs = {
      TAB_ID_NONE: -1,
      query: function (info, cb) {
        if (typeof info === "function") { cb = info; info = {}; }
        return send("tabs.query", { queryInfo: info || {} }, cb);
      },
      get: function (tabId, cb) { return send("tabs.get", { tabId: tabId }, cb); },
      getCurrent: function (cb) {
        var p = send("tabs.query", { queryInfo: { active: true, currentWindow: true } }, cb);
        if (cb) return p;
        return p.then(function (tabs) { return tabs && tabs[0] ? tabs[0] : undefined; });
      },
      create: function (props, cb) {
        if (typeof props === "function") { cb = props; props = {}; }
        return send("tabs.create", { props: props || {} }, cb);
      },
      update: function (tabId, props, cb) {
        if (typeof tabId === "object" && tabId !== null) { cb = props; props = tabId; tabId = undefined; }
        if (typeof props === "function") { cb = props; props = {}; }
        return send("tabs.update", { tabId: tabId === undefined ? null : tabId, props: props || {} }, cb);
      },
      remove: function (tabIds, cb) {
        var requestPromise = send("tabs.remove", { tabIds: tabIds }, cb);
        return cb ? requestPromise : requestPromise.then(noop);
      },
      reload: function (tabId, cb) {
        if (typeof tabId === "function") { cb = tabId; tabId = undefined; }
        var requestPromise = send("tabs.reload", { tabId: tabId === undefined ? null : tabId }, cb);
        return cb ? requestPromise : requestPromise.then(noop);
      },
      sendMessage: function (tabId, message, options, cb) {
        if (typeof message === "function") { cb = message; message = null; options = null; }
        else if (typeof options === "function") { cb = options; options = null; }
        return send("tabs.sendMessage", { tabId: tabId, message: message === undefined ? null : message, frameId: options && options.frameId !== undefined ? options.frameId : null }, cb);
      },
      move: function (tabId, moveProperties, cb) {
        if (typeof moveProperties === "function") { cb = moveProperties; moveProperties = {}; }
        var requestPromise = send("tabs.update", { tabId: tabId, props: {} }, cb);
        return cb ? requestPromise : requestPromise.then(noop);
      },
      executeScript: function (tabId, details, cb) {
        if (typeof details === "function") { cb = details; details = {}; }
        return send("tabs.executeScript", { tabId: tabId, details: details || {} }, cb);
      },
      insertCSS: function (tabId, details, cb) {
        if (typeof details === "function") { cb = details; details = {}; }
        var requestPromise = send("tabs.insertCSS", { tabId: tabId, details: details || {} }, cb);
        return cb ? requestPromise : requestPromise.then(noop);
      },
      removeCSS: function (tabId, details, cb) {
        if (typeof details === "function") { cb = details; details = {}; }
        var requestPromise = send("tabs.removeCSS", { tabId: tabId, details: details || {} }, cb);
        return cb ? requestPromise : requestPromise.then(noop);
      },
      onCreated: ev.onTabCreated,
      onUpdated: ev.onTabUpdated,
      onActivated: ev.onTabActivated,
      onRemoved: ev.onTabRemoved
    };

    chrome.browserAction = actionNamespace();
    chrome.pageAction = actionNamespace();

    chrome.windows = {
      WINDOW_ID_NONE: -1,
      WINDOW_ID_CURRENT: -2,
      onFocusChanged: makeEvent(),
      onCreated: makeEvent(),
      onRemoved: makeEvent(),
      create: function (props, cb) {
        if (typeof props === "function") { cb = props; props = {}; }
        return send("windows.create", { props: props || {} }, cb);
      },
      get: function (windowId, getInfo, cb) {
        if (typeof windowId === "function") { cb = windowId; windowId = undefined; getInfo = {}; }
        else if (typeof windowId === "object" && windowId !== null) { cb = getInfo; getInfo = windowId; windowId = undefined; }
        else if (typeof getInfo === "function") { cb = getInfo; getInfo = {}; }
        return send("windows.get", { windowId: windowId === undefined ? null : windowId, getInfo: getInfo || {} }, cb);
      },
      update: function (windowId, props, cb) {
        if (typeof windowId === "object" && windowId !== null) { cb = props; props = windowId; windowId = undefined; }
        if (typeof props === "function") { cb = props; props = {}; }
        return send("windows.update", { windowId: windowId === undefined ? null : windowId, props: props || {} }, cb);
      },
      getAll: function (getInfo, cb) {
        if (typeof getInfo === "function") { cb = getInfo; getInfo = {}; }
        return send("windows.getAll", { getInfo: getInfo || {} }, cb);
      },
      getCurrent: function (getInfo, cb) {
        if (typeof getInfo === "function") { cb = getInfo; getInfo = {}; }
        return send("windows.get", { windowId: null, getInfo: getInfo || {} }, cb);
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

    // ---- chrome.alarms (scheduled in the extension page) -------------------------

    var alarmTimers = {};
    chrome.alarms = {
      create: function (name, alarmInfo, cb) {
        if (typeof name === "object" && name !== null) { cb = alarmInfo; alarmInfo = name; name = ""; }
        if (typeof alarmInfo === "function") { cb = alarmInfo; alarmInfo = {}; }
        name = name === undefined || name === null ? "" : String(name);
        var info = alarmInfo || {};
        if (alarmTimers[name]) clearTimeout(alarmTimers[name]);
        var delay = 60000;
        if (typeof info.when === "number") delay = Math.max(0, info.when - Date.now());
        else if (typeof info.delayInMinutes === "number") delay = Math.max(0, info.delayInMinutes * 60000);
        else if (typeof info.periodInMinutes === "number") delay = Math.max(0, info.periodInMinutes * 60000);
        var fire = function () {
          delete alarmTimers[name];
          dispatchEvent("onAlarm", { alarm: { name: name, scheduledTime: Date.now(), periodInMinutes: info.periodInMinutes } });
          if (typeof info.periodInMinutes === "number" && info.periodInMinutes > 0)
            alarmTimers[name] = setTimeout(fire, Math.max(1000, info.periodInMinutes * 60000));
        };
        alarmTimers[name] = setTimeout(fire, delay);
        if (typeof cb === "function") setTimeout(function () { invokeAsync(cb, []); }, 0);
        return Promise.resolve();
      },
      clear: function (name, cb) {
        name = name === undefined || name === null ? "" : String(name);
        var existed = !!alarmTimers[name];
        if (alarmTimers[name]) clearTimeout(alarmTimers[name]);
        delete alarmTimers[name];
        var requestPromise = Promise.resolve(existed);
        if (typeof cb === "function") requestPromise.then(function (v) { invokeAsync(cb, [v]); });
        return requestPromise;
      },
      clearAll: function (cb) {
        for (var name in alarmTimers) {
          if (Object.prototype.hasOwnProperty.call(alarmTimers, name)) clearTimeout(alarmTimers[name]);
        }
        alarmTimers = {};
        var requestPromise = Promise.resolve(true);
        if (typeof cb === "function") requestPromise.then(function (v) { invokeAsync(cb, [v]); });
        return requestPromise;
      },
      get: function (name, cb) {
        name = name === undefined || name === null ? "" : String(name);
        var result = alarmTimers[name] ? { name: name, scheduledTime: Date.now() } : undefined;
        var requestPromise = Promise.resolve(result);
        if (typeof cb === "function") requestPromise.then(function (v) { invokeAsync(cb, [v]); });
        return requestPromise;
      },
      getAll: function (cb) {
        var result = [];
        for (var name in alarmTimers) {
          if (Object.prototype.hasOwnProperty.call(alarmTimers, name))
            result.push({ name: name, scheduledTime: Date.now() });
        }
        var requestPromise = Promise.resolve(result);
        if (typeof cb === "function") requestPromise.then(function (v) { invokeAsync(cb, [v]); });
        return requestPromise;
      },
      onAlarm: ev.onAlarm
    };

    // ---- chrome.contextMenus -----------------------------------------------------

    var menuCounter = 0;
    chrome.contextMenus = {
      create: function (props, cb) {
        var id = ++menuCounter;
        if (typeof cb === "function") setTimeout(function () { invokeAsync(cb, []); }, 0);
        return props && props.id !== undefined ? props.id : id;
      },
      update: function (id, props, cb) { if (typeof cb === "function") setTimeout(function () { invokeAsync(cb, []); }, 0); return Promise.resolve(); },
      remove: function (id, cb) { if (typeof cb === "function") setTimeout(function () { invokeAsync(cb, []); }, 0); return Promise.resolve(); },
      removeAll: function (cb) { if (typeof cb === "function") setTimeout(function () { invokeAsync(cb, []); }, 0); return Promise.resolve(); },
      onClicked: ev.onMenuClicked
    };

    // ---- chrome.webNavigation (main-frame view backed by tabs.get) ----------------

    function frameForTab(tabId) {
      return chrome.tabs.get(tabId).then(function (tab) {
        return {
          frameId: 0,
          parentFrameId: -1,
          tabId: tab && tab.id !== undefined ? tab.id : tabId,
          url: (tab && tab.url) || "",
          errorOccurred: false,
          processId: 0
        };
      });
    }

    function frameRequest(method, details, cb) {
      var tabId = details && details.tabId !== undefined ? details.tabId : -1;
      var requestPromise = method === "getAllFrames"
        ? frameForTab(tabId).then(function (frame) { return [frame]; })
        : frameForTab(tabId);
      if (typeof cb === "function") {
        return requestPromise.then(function (value) {
          invokeAsync(cb, [value]);
        }, function (err) {
          lastError = { message: err && err.message ? err.message : String(err) };
          invokeAsync(cb, [undefined]);
          lastError = undefined;
        });
      }
      return requestPromise;
    }

    chrome.webNavigation = {
      getFrame: function (details, cb) { return frameRequest("getFrame", details, cb); },
      getAllFrames: function (details, cb) { return frameRequest("getAllFrames", details, cb); },
      onBeforeNavigate: makeEvent(),
      onCommitted: makeEvent(),
      onCompleted: makeEvent(),
      onDOMContentLoaded: makeEvent(),
      onErrorOccurred: makeEvent(),
      onCreatedNavigationTarget: makeEvent(),
      onHistoryStateUpdated: makeEvent(),
      onReferenceFragmentUpdated: makeEvent()
    };

    // ---- chrome.privacy (toggle state is local to this extension page) -----------

    function privacySetting(defaultValue) {
      var value = defaultValue;
      var changed = makeEvent();
      return {
        get: function (details, cb) {
          if (typeof details === "function") { cb = details; }
          var result = { levelOfControl: "controllable_by_this_extension", value: value };
          var requestPromise = Promise.resolve(result);
          if (typeof cb === "function") requestPromise.then(function (v) { invokeAsync(cb, [v]); });
          return requestPromise;
        },
        set: function (details, cb) {
          if (details && Object.prototype.hasOwnProperty.call(details, "value")) {
            value = details.value;
            changed._listeners().forEach(function (fn) { invokeAsync(fn, [{ value: value, levelOfControl: "controllable_by_this_extension" }]); });
          }
          var requestPromise = Promise.resolve();
          if (typeof cb === "function") requestPromise.then(function () { invokeAsync(cb, []); });
          return requestPromise;
        },
        clear: function (details, cb) {
          value = defaultValue;
          var requestPromise = Promise.resolve();
          if (typeof cb === "function") requestPromise.then(function () { invokeAsync(cb, []); });
          return requestPromise;
        },
        onChanged: changed
      };
    }

    chrome.privacy = {
      network: {
        networkPredictionEnabled: privacySetting(true),
        webRTCIPHandlingPolicy: privacySetting("default")
      },
      websites: {
        hyperlinkAuditingEnabled: privacySetting(true)
      }
    };

    // ---- chrome.webRequest -------------------------------------------------------

    function webRequestEvent(method, supportsBlocking) {
      var listeners = [];
      return {
        addListener: function (fn, filter, extraInfo) {
          if (typeof fn !== "function") return;
          if (listeners.indexOf(fn) < 0) listeners.push(fn);
          var blocking = Array.isArray(extraInfo) && extraInfo.indexOf("blocking") >= 0;
          if (supportsBlocking && blocking) {
            send("webRequest.addBlockingListener", { filter: filter || {} }).then(noop, function (err) {
              console.warn("[safari-ext] webRequest." + method + " filter refused:", err && err.message ? err.message : err);
            });
          } else if (extraInfo && Array.isArray(extraInfo) === false && extraInfo.indexOf && extraInfo.indexOf("blocking") >= 0 && supportsBlocking) {
            send("webRequest.addBlockingListener", { filter: filter || {} }).then(noop, noop);
          }
        },
        removeListener: function (fn) { var i = listeners.indexOf(fn); if (i >= 0) listeners.splice(i, 1); },
        hasListener: function (fn) { return listeners.indexOf(fn) >= 0; }
      };
    }

    var resourceTypes = {
      main_frame: "main_frame", sub_frame: "sub_frame", stylesheet: "stylesheet", script: "script",
      image: "image", font: "font", object: "object", xmlhttprequest: "xmlhttprequest", ping: "ping",
      csp_report: "csp_report", media: "media", websocket: "websocket", webtransport: "webtransport",
      webbundle: "webbundle", other: "other"
    };
    var ResourceType = {};
    for (var rtKey in resourceTypes) {
      if (Object.prototype.hasOwnProperty.call(resourceTypes, rtKey)) {
        ResourceType[rtKey] = resourceTypes[rtKey];
        ResourceType[rtKey.toUpperCase()] = resourceTypes[rtKey];
      }
    }

    chrome.webRequest = {
      onBeforeRequest: webRequestEvent("onBeforeRequest", true),
      onBeforeSendHeaders: webRequestEvent("onBeforeSendHeaders", false),
      onSendHeaders: webRequestEvent("onSendHeaders", false),
      onHeadersReceived: webRequestEvent("onHeadersReceived", false),
      onBeforeRedirect: webRequestEvent("onBeforeRedirect", false),
      onResponseStarted: webRequestEvent("onResponseStarted", false),
      onCompleted: webRequestEvent("onCompleted", false),
      onErrorOccurred: webRequestEvent("onErrorOccurred", false),
      handlerBehaviorChanged: function (cb) {
        var requestPromise = Promise.resolve();
        if (typeof cb === "function") requestPromise.then(function () { invokeAsync(cb, []); });
        return requestPromise;
      },
      MAX_HANDLER_BEHAVIOR_CHANGED_CALLS_PER_10_MINUTES: 20,
      ResourceType: ResourceType
    };

    chrome.commands = {
      getAll: function (cb) {
        var requestPromise = Promise.resolve([]);
        if (typeof cb === "function") requestPromise.then(function (v) { invokeAsync(cb, [v]); });
        return requestPromise;
      },
      onCommand: makeEvent()
    };

    // ---- chrome.dom (shadow DOM helper used by content scripts) -------------------

    chrome.dom = {
      openOrClosedShadowRoot: function (element) {
        if (!element) return null;
        return element.openOrClosedShadowRoot || element.shadowRoot || null;
      }
    };

    // Legacy chrome.extension aliases used by older Manifest V2 extensions.
    chrome.extension = {
      getURL: chrome.runtime.getURL,
      getManifest: chrome.runtime.getManifest,
      sendMessage: runtimeSendMessage,
      onMessage: ev.onMessage,
      onInstalled: ev.onInstalled,
      onStartup: ev.onStartup
    };

    return chrome;
  }
  return bootContext;
})();
