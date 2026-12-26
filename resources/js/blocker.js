// Extended content-blocker engine (uBlock Origin-style cosmetic filters, procedural
// selectors, style filters, HTML filters and scriptlets). Injected at document start with a
// lexical `__gwbRules` object that contains only the rules for the current host, prepared by
// ExtendedBlocker::rulesJsonForHost in the browser core.
(function () {
    'use strict';
    var R = (typeof __gwbRules !== 'undefined') ? __gwbRules : null;
    if (!R || typeof R !== 'object' || R.disabled) return;
    if (window.__gwbBlocker) return;
    window.__gwbBlocker = true;

    var doc = document;
    var W = window;
    var elemhide = !!R.elemhide;
    var generichide = !!R.generichide;
    var specifichide = !!R.specifichide;
    var cssRules = R.css || [];
    var proceduralRules = R.procedural || [];
    var styleRules = R.style || [];
    var htmlRules = R.html || [];
    var scriptlets = R.scriptlets || [];
    var cosmeticExceptions = R.cosmeticExceptions || [];
    var scriptletExceptions = R.scriptletExceptions || [];

    var exceptionSet = {};
    (function () {
        for (var i = 0; i < cosmeticExceptions.length; i++) {
            var s = cosmeticExceptions[i] && cosmeticExceptions[i].s;
            if (typeof s === 'string') {
                exceptionSet[s] = true;
                exceptionSet[s.replace(/^\^/, '')] = true;
            }
        }
    })();

    function noop() {}
    function revalue(v) { return v; }

    // ---- argument helpers -----------------------------------------------------------------
    function toRegex(text) {
        if (typeof text !== 'string' || text.length < 2) return null;
        text = text.replace(/^\s+|\s+$/g, '');
        if (text.charAt(0) !== '/') return null;
        var last = text.lastIndexOf('/');
        if (last <= 0) return null;
        var body = text.slice(1, last);
        var flags = text.slice(last + 1);
        try {
            if (/^[gimsuy]*$/.test(flags)) return new RegExp(body, flags.replace(/g/g, ''));
        } catch (e) { return null; }
        return null;
    }

    function argMatches(pattern, str) {
        if (pattern === undefined || pattern === null) return true;
        pattern = String(pattern);
        if (pattern === '' || pattern === '*' || pattern === ' ') return true;
        var re = toRegex(pattern);
        if (re) return re.test(str);
        // uBO treats a bare pattern as a regular expression when it parses, else as substring.
        try { return new RegExp(pattern).test(str); } catch (e) { return str.indexOf(pattern) !== -1; }
    }

    function argExactOrRegex(pattern, str) {
        if (pattern === undefined || pattern === null || pattern === '' || pattern === '*') return true;
        pattern = String(pattern);
        var re = toRegex(pattern);
        if (re) return re.test(str);
        return str === pattern;
    }

    function toNumber(value, fallback) {
        if (value === undefined || value === null || value === '' || value === '*') return fallback;
        var n = parseInt(value, 10);
        return isNaN(n) ? fallback : n;
    }

    function delayMatches(pattern, delay) {
        if (pattern === undefined || pattern === null || pattern === '' || pattern === ' ' || pattern === '*') return true;
        pattern = String(pattern).replace(/^\s+|\s+$/g, '');
        var re = toRegex(pattern);
        if (re) return re.test(String(delay));
        var range = /^(\d+)\s*-\s*(\d+)$/.exec(pattern);
        if (range) return delay >= parseInt(range[1], 10) && delay <= parseInt(range[2], 10);
        var n = parseInt(pattern, 10);
        if (!isNaN(n) && /^\d+$/.test(pattern)) return delay === n;
        return argMatches(pattern, String(delay));
    }

    // ---- scriptlet helpers ----------------------------------------------------------------
    function chainParts(prop) {
        return String(prop).split('.').filter(function (p) { return p.length > 0; });
    }

    function ownerObject(parts, create) {
        var owner = W;
        for (var i = 0; i < parts.length - 1; i++) {
            var key = parts[i];
            var next = owner[key];
            if (next === undefined || next === null || (typeof next !== 'object' && typeof next !== 'function')) {
                if (!create) return null;
                try {
                    next = {};
                    Object.defineProperty(owner, key, { value: next, writable: true, configurable: true });
                } catch (e) { return null; }
            }
            owner = next;
        }
        return owner;
    }

    function defineTrap(prop, descriptor, chain) {
        var parts = chainParts(prop);
        if (!parts.length) return;
        var owner = ownerObject(parts, true);
        if (!owner) return;
        var key = parts[parts.length - 1];
        if (chain !== false && parts.length === 1) {
            // Trap the global.
        }
        try {
            Object.defineProperty(owner, key, descriptor);
        } catch (e) {}
    }

    function constantValue(token) {
        switch (token) {
        case 'undefined': return undefined;
        case 'null': return null;
        case 'true': return true;
        case 'false': return false;
        case 'noopFunc': return noop;
        case 'trueFunc': return function () { return true; };
        case 'falseFunc': return function () { return false; };
        case 'noopStr': return '';
        case 'emptyStr': return '';
        case 'noopArr': return [];
        case 'emptyArr': return [];
        case 'noopObj': return {};
        case 'emptyObj': return {};
        case 'noopPromiseResolve': return function () { return Promise.resolve(); };
        case 'noopPromiseReject': return function () { return Promise.reject(); };
        case 'noopDataURL': return 'data:,';
        case 'NaN': return NaN;
        default: break;
        }
        if (token && token.charAt(0) === '-' && /^-?\d+$/.test(token)) return parseInt(token, 10);
        if (token && /^\d+$/.test(token)) return parseInt(token, 10);
        return token;
    }

    function prunePath(obj, tokens, index) {
        if (obj === null || typeof obj !== 'object' || index >= tokens.length) return;
        var token = tokens[index];
        var last = index === tokens.length - 1;
        var keys;
        if (token === '*') {
            keys = Object.keys(obj);
            for (var i = 0; i < keys.length; i++) {
                if (last) delete obj[keys[i]];
                else prunePath(obj[keys[i]], tokens, index + 1);
            }
            return;
        }
        if (token === '[-]') {
            if (!Array.isArray(obj)) return;
            if (last) { obj.length = 0; return; }
            for (var j = 0; j < obj.length; j++) prunePath(obj[j], tokens, index + 1);
            return;
        }
        if (!(token in obj)) return;
        if (last) delete obj[token];
        else prunePath(obj[token], tokens, index + 1);
    }

    function pruneObject(obj) {
        var args = Array.prototype.slice.call(arguments);
        var tokens = [];
        for (var a = 0; a < args.length; a++) {
            if (typeof args[a] !== 'string') continue;
            var pieces = args[a].split(/\s+/);
            for (var p = 0; p < pieces.length; p++) if (pieces[p]) tokens.push(pieces[p]);
        }
        for (var t = 0; t < tokens.length; t++) {
            var parts = tokens[t].split('.');
            prunePath(obj, parts, 0);
        }
        return obj;
    }

    function pruneJsonString(text) {
        try {
            var data = JSON.parse(text);
            var args = Array.prototype.slice.call(arguments, 1);
            pruneObject.apply(null, [data].concat(args));
            return JSON.stringify(data);
        } catch (e) { return text; }
    }

    function fakeWindow() {
        var fake = {
            closed: false, name: '', opener: null,
            focus: noop, blur: noop, close: noop, postMessage: noop, print: noop, stop: noop,
            location: { href: 'about:blank', replace: noop, assign: noop, reload: noop },
            document: { write: noop, writeln: noop, open: noop, close: noop, body: null, documentElement: null }
        };
        return fake;
    }

    function onReady(fn) {
        if (doc.readyState === 'loading') doc.addEventListener('DOMContentLoaded', fn, true);
        else fn();
    }

    function observe(fn, attributes, attributeFilter) {
        var timer = null;
        function schedule() {
            if (timer) return;
            timer = W.setTimeout(function () { timer = null; try { fn(); } catch (e) {} }, 100);
        }
        function start() {
            var root = doc.documentElement || doc;
            if (!root) { onReady(start); return; }
            if (typeof MutationObserver !== 'function') return;
            var mo = new MutationObserver(schedule);
            var config = { childList: true, subtree: true };
            if (attributes) { config.attributes = true; if (attributeFilter) config.attributeFilter = attributeFilter; }
            try { mo.observe(root, config); } catch (e) {}
        }
        onReady(function () { try { fn(); } catch (e) {} start(); });
    }

    // ---- scriptlet implementations --------------------------------------------------------
    var scriptletImpl = {
        'set-constant': function (prop) {
            var value = constantValue(arguments[1] === undefined ? 'undefined' : String(arguments[1]));
            var parts = chainParts(prop);
            if (!parts.length) return;
            function trap(owner, key, chainable) {
                var current = value;
                try {
                    Object.defineProperty(owner, key, {
                        configurable: false,
                        get: function () { return current; },
                        set: function (v) {
                            if (chainable && v && typeof v === 'object') {
                                // Allow page code to build deeper chains on the trapped object.
                                current = v;
                                return;
                            }
                            // Ignore writes so the page cannot replace the constant.
                        }
                    });
                } catch (e) {}
            }
            if (parts.length === 1) {
                trap(W, parts[0], value && typeof value === 'object');
                return;
            }
            var owner = ownerObject(parts, true);
            if (owner) trap(owner, parts[parts.length - 1], false);
        },
        'abort-on-property-read': function (prop) {
            var parts = chainParts(prop);
            if (!parts.length) return;
            var abort = function () { throw new ReferenceError('aborted'); };
            var owner = parts.length === 1 ? W : ownerObject(parts, true);
            if (!owner) return;
            try {
                Object.defineProperty(owner, parts[parts.length - 1], {
                    configurable: false, get: abort, set: noop
                });
            } catch (e) {}
        },
        'abort-on-property-write': function (prop) {
            var parts = chainParts(prop);
            if (!parts.length) return;
            var owner = parts.length === 1 ? W : ownerObject(parts, true);
            if (!owner) return;
            try {
                Object.defineProperty(owner, parts[parts.length - 1], {
                    configurable: false,
                    get: function () { return undefined; },
                    set: function () { throw new TypeError('aborted'); }
                });
            } catch (e) {}
        },
        'abort-current-script': function (prop, search) {
            var parts = chainParts(prop || '');
            var key = parts.length ? parts[parts.length - 1] : null;
            var owner = parts.length > 1 ? ownerObject(parts, true) : (key ? W : null);
            var abort = function () { throw new ReferenceError('aborted'); };
            var currentScriptText = function () {
                try {
                    var cs = doc.currentScript;
                    return cs ? (cs.textContent || cs.src || '') : '';
                } catch (e) { return ''; }
            };
            if (key && owner) {
                var searching = search !== undefined && search !== null && String(search) !== '' && String(search) !== '*';
                try {
                    var desc = Object.getOwnPropertyDescriptor(owner, key);
                    var backup = desc && desc.get ? desc.get : undefined;
                    Object.defineProperty(owner, key, {
                        configurable: true,
                        get: function () {
                            if (!searching || argMatches(search, currentScriptText())) abort();
                            return backup ? backup.call(this) : undefined;
                        },
                        set: function () { abort(); }
                    });
                } catch (e) {}
            }
            // Also cover scripts that access the property directly through a global lookup.
            try {
                var origEval = W.eval;
                W.eval = function (code) {
                    if (argMatches(search || '*', String(code))) abort();
                    return origEval.call(W, code);
                };
            } catch (e) {}
        },
        'set-cookie': function (name, value) {
            if (!name) return;
            try { doc.cookie = String(name) + '=' + (value === undefined ? '' : String(value)) + '; path=/'; } catch (e) {}
        },
        'remove-cookie': function (pattern) {
            if (!pattern || !doc.cookie) return;
            var remove = function () {
                try {
                    var cookies = doc.cookie.split(';');
                    for (var i = 0; i < cookies.length; i++) {
                        var name = cookies[i].split('=')[0].replace(/^\s+|\s+$/g, '');
                        if (name && argMatches(pattern, name)) {
                            doc.cookie = name + '=; expires=Thu, 01 Jan 1970 00:00:00 GMT; path=/';
                            doc.cookie = name + '=; expires=Thu, 01 Jan 1970 00:00:00 GMT; path=/; domain=' + location.hostname;
                            doc.cookie = name + '=; expires=Thu, 01 Jan 1970 00:00:00 GMT; path=/; domain=.' + location.hostname.replace(/^www\./, '');
                        }
                    }
                } catch (e) {}
            };
            remove();
            W.setInterval(remove, 2000);
        },
        'set-local-storage-item': function (key, value) { setStorageItem(W.localStorage, key, value); },
        'set-session-storage-item': function (key, value) { setStorageItem(W.sessionStorage, key, value); },
        'json-prune': function () {
            var args = Array.prototype.slice.call(arguments);
            if (args.length && String(args[0]).charAt(0) === '!') return; // not implemented
            var origParse = JSON.parse;
            if (!origParse || origParse.__gwbPruned) return;
            var patched = function (text, reviver) {
                var result = origParse.call(JSON, text, reviver);
                try {
                    if (result && typeof result === 'object') pruneObject.apply(null, [result].concat(args));
                } catch (e) {}
                return result;
            };
            patched.__gwbPruned = true;
            try { JSON.parse = patched; } catch (e) {}
            if (W.Response && W.Response.prototype && W.Response.prototype.json && !W.Response.prototype.json.__gwbPruned) {
                var origJson = W.Response.prototype.json;
                var patchedJson = function () {
                    return origJson.apply(this, arguments).then(function (data) {
                        try {
                            if (data && typeof data === 'object') pruneObject.apply(null, [data].concat(args));
                        } catch (e) {}
                        return data;
                    });
                };
                patchedJson.__gwbPruned = true;
                try { W.Response.prototype.json = patchedJson; } catch (e) {}
            }
        },
        'json-prune-fetch-response': function () {
            var args = Array.prototype.slice.call(arguments);
            var origFetch = W.fetch;
            if (typeof origFetch !== 'function' || origFetch.__gwbPruned) return;
            var patched = function (input) {
                var reqUrl = '';
                try { reqUrl = typeof input === 'string' ? input : (input && input.url) || ''; } catch (e) {}
                return origFetch.apply(this, arguments).then(function (resp) {
                    try {
                        if (args.length && !argMatches(String(args[0]), reqUrl)) return resp;
                        var clone = resp.clone();
                        return clone.json().then(function (data) {
                            try {
                                if (data && typeof data === 'object') pruneObject.apply(null, [data].concat(args));
                            } catch (e) {}
                            var body = JSON.stringify(data);
                            var init = { status: resp.status, statusText: resp.statusText, headers: resp.headers };
                            return new Response(body, init);
                        });
                    } catch (e) { return resp; }
                });
            };
            patched.__gwbPruned = true;
            try { W.fetch = patched; } catch (e) {}
        },
        'prevent-fetch': function () {
            var args = Array.prototype.slice.call(arguments);
            var origFetch = W.fetch;
            if (typeof origFetch !== 'function' || origFetch.__gwbPrevented) return;
            var patched = function (input, init) {
                var url = '';
                try { url = typeof input === 'string' ? input : (input && input.url) || ''; } catch (e) {}
                var props = args.slice();
                if (props.length && String(props[0]).charAt(0) === '!') props.shift();
                var method = init && init.method ? String(init.method).toUpperCase() : (input && input.method ? String(input.method).toUpperCase() : 'GET');
                if (props.length && String(props[0]).indexOf('method:') === 0) {
                    if (props[0].slice(7).toUpperCase() !== method) return origFetch.apply(this, arguments);
                    props.shift();
                }
                var blocked = props.length === 0;
                for (var i = 0; i < props.length; i++) {
                    if (argMatches(String(props[i]), url)) { blocked = true; break; }
                }
                if (!blocked) return origFetch.apply(this, arguments);
                var body = '';
                // Optional response body in parentheses, e.g. prevent-fetch(ads, , '{"ok":true}').
                for (var j = 0; j < props.length; j++) {
                    var p = String(props[j]);
                    if (p && p !== '*' && !argMatches(p, url) && (p.charAt(0) === '{' || p.charAt(0) === '[')) body = p;
                }
                if (typeof W.Response === 'function') {
                    try { return Promise.resolve(new W.Response(body, { status: 200, headers: { 'Content-Type': 'application/json' } })); } catch (e) {}
                }
                return Promise.resolve({ ok: true, status: 200, json: function () { try { return Promise.resolve(JSON.parse(body || '{}')); } catch (e) { return Promise.resolve({}); } }, text: function () { return Promise.resolve(body); } });
            };
            patched.__gwbPrevented = true;
            try { W.fetch = patched; } catch (e) {}
        },
        'prevent-xhr': function () {
            var args = Array.prototype.slice.call(arguments);
            var XHR = W.XMLHttpRequest;
            if (!XHR || !XHR.prototype || XHR.prototype.__gwbPrevented) return;
            var origOpen = XHR.prototype.open;
            var origSend = XHR.prototype.send;
            var blockedUrl = null;
            XHR.prototype.open = function (method, url) {
                var u = String(url || '');
                var blocked = false;
                if (args.length === 0) blocked = true;
                else {
                    for (var i = 0; i < args.length; i++) {
                        var p = String(args[i]);
                        if (p && p.charAt(0) === '!' && p.slice(1).toLowerCase() === String(method).toLowerCase()) continue;
                        if (argMatches(p, u)) { blocked = true; break; }
                    }
                }
                this.__gwbBlocked = blocked;
                this.__gwbUrl = u;
                if (blocked) return;
                return origOpen.apply(this, arguments);
            };
            XHR.prototype.send = function () {
                if (!this.__gwbBlocked) return origSend.apply(this, arguments);
                var xhr = this;
                W.setTimeout(function () {
                    try {
                        Object.defineProperty(xhr, 'readyState', { configurable: true, value: 4 });
                        Object.defineProperty(xhr, 'status', { configurable: true, value: 200 });
                        Object.defineProperty(xhr, 'responseText', { configurable: true, value: '' });
                        Object.defineProperty(xhr, 'response', { configurable: true, value: '' });
                        if (typeof xhr.onreadystatechange === 'function') xhr.onreadystatechange();
                        if (typeof xhr.onload === 'function') xhr.onload();
                        xhr.dispatchEvent(new Event('load'));
                    } catch (e) {}
                }, 1);
            };
            XHR.prototype.__gwbPrevented = true;
        },
        'prevent-setTimeout': function (pattern, delay) {
            var orig = W.setTimeout;
            if (typeof orig !== 'function' || orig.__gwbPrevented) return;
            var patched = function (handler, timeout) {
                var text = typeof handler === 'function' ? Function.prototype.toString.call(handler) : String(handler);
                var ms = timeout === undefined ? 0 : Number(timeout);
                if (argMatches(pattern, text) && delayMatches(delay, ms)) {
                    return 0;
                }
                return orig.apply(W, arguments);
            };
            patched.__gwbPrevented = true;
            try { W.setTimeout = patched; } catch (e) {}
        },
        'prevent-setInterval': function (pattern, delay) {
            var orig = W.setInterval;
            if (typeof orig !== 'function' || orig.__gwbPrevented) return;
            var patched = function (handler, timeout) {
                var text = typeof handler === 'function' ? Function.prototype.toString.call(handler) : String(handler);
                var ms = timeout === undefined ? 0 : Number(timeout);
                if (argMatches(pattern, text) && delayMatches(delay, ms)) return 0;
                return orig.apply(W, arguments);
            };
            patched.__gwbPrevented = true;
            try { W.setInterval = patched; } catch (e) {}
        },
        'adjust-setTimeout': function (pattern, delay, boost) {
            var orig = W.setTimeout;
            if (typeof orig !== 'function' || orig.__gwbBoosted) return;
            var factor = Math.min(1, Math.max(0.001, parseFloat(boost)));
            if (isNaN(factor)) factor = 0.05;
            var patched = function (handler, timeout) {
                var text = typeof handler === 'function' ? Function.prototype.toString.call(handler) : String(handler);
                var ms = timeout === undefined ? 0 : Number(timeout);
                if (argMatches(pattern, text) && delayMatches(delay, ms)) {
                    arguments[1] = Math.round(ms * factor);
                }
                return orig.apply(W, arguments);
            };
            patched.__gwbBoosted = true;
            try { W.setTimeout = patched; } catch (e) {}
        },
        'adjust-setInterval': function (pattern, delay, boost) {
            var orig = W.setInterval;
            if (typeof orig !== 'function' || orig.__gwbBoosted) return;
            var factor = Math.min(1, Math.max(0.001, parseFloat(boost)));
            if (isNaN(factor)) factor = 0.05;
            var patched = function (handler, timeout) {
                var text = typeof handler === 'function' ? Function.prototype.toString.call(handler) : String(handler);
                var ms = timeout === undefined ? 0 : Number(timeout);
                if (argMatches(pattern, text) && delayMatches(delay, ms)) {
                    arguments[1] = Math.round(ms * factor);
                }
                return orig.apply(W, arguments);
            };
            patched.__gwbBoosted = true;
            try { W.setInterval = patched; } catch (e) {}
        },
        'prevent-requestAnimationFrame': function (pattern) {
            var orig = W.requestAnimationFrame;
            if (typeof orig !== 'function' || orig.__gwbPrevented) return;
            var patched = function (callback) {
                var text = typeof callback === 'function' ? Function.prototype.toString.call(callback) : String(callback);
                if (argMatches(pattern, text)) return 0;
                return orig.apply(W, arguments);
            };
            patched.__gwbPrevented = true;
            try { W.requestAnimationFrame = patched; } catch (e) {}
        },
        'prevent-addEventListener': function (type, pattern) {
            var proto = W.EventTarget && W.EventTarget.prototype;
            if (!proto || !proto.addEventListener || proto.addEventListener.__gwbPrevented) return;
            var orig = proto.addEventListener;
            var patched = function (eventType, listener) {
                var t = String(eventType || '');
                if (argMatches(type, t)) {
                    if (pattern === undefined || pattern === null || String(pattern) === '') return;
                    var text = listener ? String(listener) : '';
                    if (typeof listener === 'function') {
                        try { text = listener.toString(); } catch (e) {}
                    }
                    if (argMatches(pattern, text)) return;
                }
                return orig.apply(this, arguments);
            };
            patched.__gwbPrevented = true;
            try { proto.addEventListener = patched; } catch (e) {}
        },
        'prevent-window-open': function (pattern) {
            var orig = W.open;
            if (typeof orig !== 'function' || orig.__gwbPrevented) return;
            var patched = function (url, target) {
                var u = url === undefined ? '' : String(url);
                if (argMatches(pattern, u)) return fakeWindow();
                return orig.apply(W, arguments);
            };
            patched.__gwbPrevented = true;
            try { W.open = patched; } catch (e) {}
        },
        'prevent-eval-if': function (pattern) {
            var orig = W.eval;
            if (typeof orig !== 'function' || orig.__gwbPrevented) return;
            var patched = function (code) {
                if (argMatches(pattern, String(code))) return undefined;
                return orig.call(W, code);
            };
            patched.__gwbPrevented = true;
            try { W.eval = patched; } catch (e) {}
        },
        'noeval': function () {
            try { W.eval = function () { return undefined; }; } catch (e) {}
        },
        'nowebrtc': function () {
            var fake = function () {
                this.createOffer = noop;
                this.createAnswer = noop;
                this.setLocalDescription = noop;
                this.setRemoteDescription = noop;
                this.addIceCandidate = noop;
                this.close = noop;
                this.createDataChannel = function () { return { close: noop, send: noop }; };
            };
            try { W.RTCPeerConnection = fake; } catch (e) {}
            try { W.webkitRTCPeerConnection = fake; } catch (e) {}
            if (W.navigator) {
                try {
                    Object.defineProperty(W.navigator, 'getUserMedia', { value: undefined, configurable: true });
                    Object.defineProperty(W.navigator, 'webkitGetUserMedia', { value: undefined, configurable: true });
                } catch (e) {}
            }
        },
        'remove-attr': function (attrs, selector, mode) {
            if (!attrs) return;
            var re = toRegex(attrs);
            var names = re ? null : String(attrs).split(/\s+/).filter(function (n) { return n.length > 0; });
            var sel = selector && String(selector) !== '*' ? String(selector) : '*';
            var action = function (element) {
                try {
                    if (re) {
                        for (var i = element.attributes.length - 1; i >= 0; i--) {
                            var a = element.attributes[i];
                            if (re.test(a.name)) element.removeAttribute(a.name);
                        }
                    } else {
                        for (var j = 0; j < names.length; j++) {
                            if (element.hasAttribute(names[j])) element.removeAttribute(names[j]);
                        }
                    }
                } catch (e) {}
            };
            var run = function () {
                var nodes;
                try { nodes = doc.querySelectorAll(sel); } catch (e) { return; }
                for (var i = 0; i < nodes.length; i++) action(nodes[i]);
            };
            if (mode && String(mode) === 'complete') {
                W.addEventListener('load', function () { run(); }, true);
                return;
            }
            observe(run, true, re ? null : names);
        },
        'remove-class': function (classes, selector, mode) {
            if (!classes) return;
            var re = toRegex(classes);
            var names = re ? null : String(classes).split(/\s+/).filter(function (n) { return n.length > 0; });
            var sel = selector && String(selector) !== '*' ? String(selector) : '*';
            var run = function () {
                var nodes;
                try { nodes = doc.querySelectorAll(sel); } catch (e) { return; }
                for (var i = 0; i < nodes.length; i++) {
                    var el = nodes[i];
                    try {
                        if (el.classList) {
                            if (re) {
                                for (var k = el.classList.length - 1; k >= 0; k--) {
                                    if (re.test(el.classList[k])) el.classList.remove(el.classList[k]);
                                }
                            } else {
                                for (var j = 0; j < names.length; j++) el.classList.remove(names[j]);
                            }
                        }
                    } catch (e) {}
                }
            };
            if (mode && String(mode) === 'complete') {
                W.addEventListener('load', function () { run(); }, true);
                return;
            }
            observe(run, true, ['class']);
        },
        'set-attr': function (selector, attr, value) {
            if (!selector || !attr) return;
            var apply = function () {
                var nodes;
                try { nodes = doc.querySelectorAll(String(selector)); } catch (e) { return; }
                for (var i = 0; i < nodes.length; i++) {
                    try {
                        if (value === undefined || value === null) nodes[i].setAttribute(String(attr), '');
                        else nodes[i].setAttribute(String(attr), String(value));
                    } catch (e) {}
                }
            };
            apply();
            observe(apply, false);
        },
        'remove-node-text': function (nodeSelector, text) {
            var sel = nodeSelector && String(nodeSelector) !== '*' ? String(nodeSelector) : '*';
            var process = function () {
                var walker;
                try {
                    walker = doc.createTreeWalker(doc.documentElement, 4 /* SHOW_TEXT */, null, false);
                } catch (e) { return; }
                var node;
                while ((node = walker.nextNode())) {
                    var parent = node.parentNode;
                    if (!parent || parent.nodeType !== 1) continue;
                    if (node.nodeValue && argMatches(text, node.nodeValue)) {
                        try {
                            if (sel === '*' || parent.matches(sel) || (parent.closest && parent.closest(sel))) {
                                node.nodeValue = '';
                                if (parent.tagName === 'SCRIPT' || parent.tagName === 'STYLE') parent.remove();
                            }
                        } catch (e) {}
                    }
                }
            };
            process();
            observe(process, false);
        },
        'replace-node-text': function (nodeSelector, pattern, replacement) {
            var sel = nodeSelector && String(nodeSelector) !== '*' ? String(nodeSelector) : '*';
            var re = null;
            try { re = pattern ? new RegExp(String(pattern), 'g') : null; } catch (e) { re = null; }
            var process = function () {
                var walker;
                try {
                    walker = doc.createTreeWalker(doc.documentElement, 4, null, false);
                } catch (e) { return; }
                var node;
                while ((node = walker.nextNode())) {
                    var parent = node.parentNode;
                    if (!parent || parent.nodeType !== 1 || !node.nodeValue) continue;
                    if (!argMatches(pattern, node.nodeValue)) continue;
                    try {
                        if (sel !== '*' && !(parent.matches(sel) || (parent.closest && parent.closest(sel)))) continue;
                        var rep = replacement === undefined ? '' : String(replacement);
                        if (re) {
                            re.lastIndex = 0;
                            node.nodeValue = node.nodeValue.replace(re, rep);
                        } else if (String(pattern)) {
                            node.nodeValue = node.nodeValue.split(String(pattern)).join(rep);
                        }
                    } catch (e) {}
                }
            };
            process();
            observe(process, false);
        },
        'disable-newtab-links': function () {
            doc.addEventListener('click', function (ev) {
                var target = ev.target;
                while (target && target.nodeType === 1) {
                    if (target.tagName === 'A' && target.target === '_blank') {
                        target.target = '_self';
                        break;
                    }
                    target = target.parentNode;
                }
            }, true);
        }
    };

    function scriptletKey(name, args) {
        return name + '\u001f' + (args || []).join('\u001f');
    }

    (function runScriptlets() {
        var excepted = {};
        for (var e = 0; e < scriptletExceptions.length; e++) {
            var ex = scriptletExceptions[e];
            if (ex && typeof ex.n === 'string') excepted[scriptletKey(ex.n, ex.a || [])] = true;
        }
        var ran = {};
        for (var i = 0; i < scriptlets.length; i++) {
            var rule = scriptlets[i];
            if (!rule || typeof rule.n !== 'string') continue;
            var args = rule.a || [];
            var key = scriptletKey(rule.n, args);
            if (excepted[key] || ran[key]) continue;
            ran[key] = true;
            var impl = scriptletImpl[rule.n];
            if (typeof impl !== 'function') continue;
            try { impl.apply(null, args); } catch (err) {}
        }
    })();

    // ---- cosmetic CSS injection -----------------------------------------------------------
    function escapeCssIdent(s) {
        return String(s).replace(/[^a-zA-Z0-9_-]/g, '\\$&');
    }

    var injectedCss = [];
    function injectStyle(css, key) {
        if (!css) return;
        try {
            var style = doc.createElement('style');
            style.setAttribute('data-gwb-blocker', key || 'css');
            style.textContent = css;
            var root = doc.head || doc.documentElement;
            if (root) root.appendChild(style);
            else doc.addEventListener('DOMContentLoaded', function () {
                var r = doc.head || doc.documentElement;
                if (r) r.appendChild(style);
            }, true);
        } catch (e) {}
    }

    function selectorExcepted(rule) {
        if (!rule) return true;
        var raw = rule.r || rule.s;
        var plain = typeof rule.s === 'string' ? rule.s.replace(/^\^/, '') : rule.s;
        var plainRaw = typeof raw === 'string' ? raw.replace(/^\^/, '') : raw;
        return !!(exceptionSet[rule.s] || exceptionSet[raw] || exceptionSet[plain] || exceptionSet[plainRaw]);
    }

    (function applyCosmeticCss() {
        if (elemhide) return;
        var specific = [];
        var generic = [];
        for (var i = 0; i < cssRules.length; i++) {
            var rule = cssRules[i];
            if (!rule || typeof rule.s !== 'string' || selectorExcepted(rule)) continue;
            if (rule.g) {
                if (!generichide) generic.push(rule.s);
            } else {
                if (!specifichide) specific.push(rule.s);
            }
        }
        // One rule per selector: a selector the CSS parser rejects then only drops its own rule
        // instead of invalidating a whole selector list.
        function ruleText(selectors) {
            var out = [];
            for (var k = 0; k < selectors.length; k++) out.push(selectors[k] + '{display:none!important}');
            return out.join('\n');
        }
        if (specific.length) injectStyle(ruleText(specific), 'css-specific');
        if (generic.length) injectStyle(ruleText(generic), 'css-generic');
    })();

    (function applyStyleFilters() {
        if (elemhide) return;
        var css = [];
        for (var i = 0; i < styleRules.length; i++) {
            var rule = styleRules[i];
            if (!rule || typeof rule.s !== 'string' || typeof rule.c !== 'string') continue;
            if (selectorExcepted(rule)) continue;
            if (rule.g ? generichide : specifichide) continue;
            css.push(rule.s + '{' + rule.c + '}');
        }
        if (css.length) injectStyle(css.join('\n'), 'style');
    })();

    // ---- procedural selector engine -------------------------------------------------------
    var PROCEDURAL_TOKENS = [':has-text(', ':matches-css(', ':matches-css-before(', ':matches-css-after(',
        ':matches-attr(', ':matches-path(', ':matches-prop(', ':upward(', ':xpath(', ':nth-ancestor(',
        ':min-text-length(', ':watch-attr(', ':remove(', ':others(', ':if(', ':if-not(', ':spath(',
        ':shadow(', ':remove-attr(', ':remove-class(', ':style(', ':contains(', ':-abp-'];

    function firstProceduralIndex(selector) {
        var best = -1;
        for (var i = 0; i < PROCEDURAL_TOKENS.length; i++) {
            var pos = selector.indexOf(PROCEDURAL_TOKENS[i]);
            if (pos !== -1 && (best === -1 || pos < best)) best = pos;
        }
        return best;
    }

    // Reads a balanced parenthesized argument starting at text[start] === '('.
    function readParen(text, start) {
        var depth = 0;
        var quote = null;
        var inClass = false;
        for (var i = start; i < text.length; i++) {
            var c = text.charAt(i);
            if (quote) {
                if (c === '\\') { i++; continue; }
                if (c === quote) quote = null;
                continue;
            }
            if (c === '\\') { i++; continue; }
            if (c === '"' || c === "'") { quote = c; continue; }
            if (c === '[') inClass = true;
            else if (c === ']') inClass = false;
            if (inClass) continue;
            if (c === '(') depth++;
            else if (c === ')') {
                depth--;
                if (depth === 0) return { arg: text.slice(start + 1, i), end: i + 1 };
            }
        }
        return null;
    }

    function parseProcedural(selector) {
        var start = firstProceduralIndex(selector);
        if (start === -1) return null;
        var base = selector.slice(0, start).replace(/^\s+|\s+$/g, '');
        var tokens = [];
        var i = start;
        while (i < selector.length) {
            while (i < selector.length && /\s/.test(selector.charAt(i))) i++;
            if (i >= selector.length) break;
            if (selector.charAt(i) !== ':') {
                // Trailing plain pseudo/class after procedural operators: not supported.
                return null;
            }
            var nameStart = i + 1;
            var p = nameStart;
            while (p < selector.length && /[a-zA-Z0-9_-]/.test(selector.charAt(p))) p++;
            var name = selector.slice(nameStart, p).toLowerCase();
            if (name === 'abp-has' && selector.charAt(p) === '(') name = 'has';
            if (name === 'abp-contains' && selector.charAt(p) === '(') name = 'has-text';
            if (name === 'abp-properties' && selector.charAt(p) === '(') name = 'matches-css';
            if (selector.charAt(p) !== '(') return null;
            var paren = readParen(selector, p);
            if (!paren) return null;
            tokens.push({ name: name, arg: paren.arg });
            i = paren.end;
        }
        if (!tokens.length) return null;
        return { base: base || '*', tokens: tokens };
    }

    function textOf(el) {
        try { return el.textContent || ''; } catch (e) { return ''; }
    }

    function matchesSimple(el, selector) {
        try {
            var matches = el.matches || el.webkitMatchesSelector || el.msMatchesSelector;
            if (matches) return matches.call(el, selector);
            return Array.prototype.indexOf.call(doc.querySelectorAll(selector), el) !== -1;
        } catch (e) { return false; }
    }

    function parseCssDeclaration(spec) {
        var idx = spec.indexOf(':');
        if (idx === -1) return { prop: spec.replace(/^\s+|\s+$/g, ''), value: null };
        return { prop: spec.slice(0, idx).replace(/^\s+|\s+$/g, ''), value: spec.slice(idx + 1).replace(/^\s+|\s+$/g, '') };
    }

    function computedCssMatch(el, pseudo, spec) {
        var parsed = parseCssDeclaration(spec);
        var prop = parsed.prop;
        var value = parsed.value;
        var get = function (node, p) {
            try {
                var cs = W.getComputedStyle(node, pseudo || null);
                if (!cs) return '';
                var v = cs.getPropertyValue(p);
                if (!v && /[A-Z]/.test(p)) {
                    var kebab = p.replace(/([A-Z])/g, function (m) { return '-' + m.toLowerCase(); });
                    v = cs.getPropertyValue(kebab);
                }
                return v || '';
            } catch (e) { return ''; }
        };
        if (value === null) return !!get(el, prop);
        if (argMatches(value, get(el, prop))) return true;
        // uBO also allows matching any computed property when the spec has no property name regex.
        if (pseudo) return false;
        var cs = null;
        try { cs = W.getComputedStyle(el); } catch (e) {}
        if (!cs) return false;
        for (var i = 0; i < cs.length; i++) {
            var name = cs[i];
            if (argMatches(prop, name) && argMatches(value, cs.getPropertyValue(name))) return true;
        }
        return false;
    }

    function matchesAttrMatch(el, spec) {
        // Forms: attr / attr="value" / attr="value" (with regex value) / [attr="value"].
        var s = spec.replace(/^\s+|\s+$/g, '');
        if (s.charAt(0) === '[') {
            try { return matchesSimple(el, s); } catch (e) { return false; }
        }
        var m = /^([^\s=~|^$*]+)\s*(?:([~|^$*]?=)\s*(.*))?$/.exec(s);
        if (!m) return false;
        var name = m[1];
        var op = m[2];
        var expected = m[3];
        if (!el.hasAttribute || !el.hasAttribute(name)) {
            // Try regex attribute-name matching across all attributes.
            if (!op && el.attributes) {
                for (var i = 0; i < el.attributes.length; i++) {
                    if (argMatches(name, el.attributes[i].name)) return true;
                }
            }
            return false;
        }
        if (!op) return true;
        var actual = el.getAttribute(name) || '';
        if (op === '=') {
            if (expected === undefined) return true;
            var val = expected.replace(/^["']|["']$/g, '');
            return argMatches(val, actual);
        }
        var stripped = (expected || '').replace(/^["']|["']$/g, '');
        if (op === '^=') return actual.indexOf(stripped) === 0;
        if (op === '$=') return actual.length >= stripped.length && actual.lastIndexOf(stripped) === actual.length - stripped.length;
        if (op === '*=') return actual.indexOf(stripped) !== -1;
        if (op === '~=') return (' ' + actual + ' ').indexOf(' ' + stripped + ' ') !== -1;
        if (op === '|=') return actual === stripped || actual.indexOf(stripped + '-') === 0;
        return false;
    }

    function runProceduralToken(list, token) {
        var name = token.name;
        var arg = token.arg;
        var out = [];
        var i, el;
        if (name === 'has-text' || name === 'contains') {
            for (i = 0; i < list.length; i++) {
                el = list[i];
                if (argMatches(arg, textOf(el))) out.push(el);
            }
            return out;
        }
        if (name === 'min-text-length') {
            var min = toNumber(arg, 0);
            for (i = 0; i < list.length; i++) {
                if (textOf(list[i]).length >= min) out.push(list[i]);
            }
            return out;
        }
        if (name === 'matches-css' || name === 'matches-css-before' || name === 'matches-css-after') {
            var pseudo = name === 'matches-css-before' ? ':before' : (name === 'matches-css-after' ? ':after' : null);
            for (i = 0; i < list.length; i++) {
                if (computedCssMatch(list[i], pseudo, arg)) out.push(list[i]);
            }
            return out;
        }
        if (name === 'matches-attr') {
            for (i = 0; i < list.length; i++) {
                if (matchesAttrMatch(list[i], arg)) out.push(list[i]);
            }
            return out;
        }
        if (name === 'matches-path') {
            var path = '';
            try { path = location.pathname + location.search; } catch (e) {}
            return argMatches(arg, path) ? list.slice() : out;
        }
        if (name === 'upward') {
            var trimmed = arg.replace(/^\s+|\s+$/g, '');
            var isNumeric = /^\d+$/.test(trimmed);
            var n = isNumeric ? parseInt(trimmed, 10) : 0;
            for (i = 0; i < list.length; i++) {
                el = list[i];
                if (isNumeric) {
                    var ancestor = el;
                    for (var k = 0; k < n && ancestor; k++) ancestor = ancestor.parentElement;
                    if (ancestor && out.indexOf(ancestor) === -1) out.push(ancestor);
                } else {
                    try {
                        var found = el.closest ? el.closest(trimmed) : null;
                        if (found && out.indexOf(found) === -1) out.push(found);
                    } catch (e) {}
                }
            }
            return out;
        }
        if (name === 'nth-ancestor') {
            var steps = toNumber(arg, 1);
            for (i = 0; i < list.length; i++) {
                el = list[i];
                for (var s = 0; s < steps && el; s++) el = el.parentElement;
                if (el && out.indexOf(el) === -1) out.push(el);
            }
            return out;
        }
        if (name === 'xpath') {
            for (i = 0; i < list.length; i++) {
                el = list[i];
                try {
                    var result = doc.evaluate(arg, el, null, XPathResult.ORDERED_NODE_SNAPSHOT_TYPE, null);
                    for (var x = 0; x < result.snapshotLength; x++) {
                        var node = result.snapshotItem(x);
                        if (node && node.nodeType === 1 && out.indexOf(node) === -1) out.push(node);
                    }
                } catch (e) {}
            }
            return out;
        }
        if (name === 'if' || name === 'if-not') {
            var match = false;
            for (i = 0; i < list.length; i++) {
                el = list[i];
                match = matchesSimple(el, arg);
                if (name === 'if-not') match = !match;
                if (match) out.push(el);
            }
            return out;
        }
        if (name === 'has') {
            for (i = 0; i < list.length; i++) {
                el = list[i];
                try {
                    if (matchesSimple(el, arg)) { out.push(el); continue; }
                    if (el.querySelector && el.querySelector(arg)) out.push(el);
                } catch (e) {}
            }
            return out;
        }
        if (name === 'matches-prop') {
            // :matches-prop(prop, value)
            var parts = arg.split(',');
            if (parts.length >= 2) {
                for (i = 0; i < list.length; i++) {
                    el = list[i];
                    try {
                        var v = null;
                        var pathParts = parts[0].replace(/^\s+|\s+$/g, '').split('.');
                        var obj = el;
                        for (var p = 0; p < pathParts.length && obj != null; p++) obj = obj[pathParts[p]];
                        if (obj !== undefined) v = String(obj);
                        if (v !== null && argMatches(parts.slice(1).join(','), v)) out.push(el);
                    } catch (e) {}
                }
            }
            return out;
        }
        // :style(), :remove() and unknown tokens do not filter the set.
        return list.slice();
    }

    function applyProceduralEffects(list, parsed) {
        var actionCss = '';
        var remove = false;
        for (var i = 0; i < parsed.tokens.length; i++) {
            var t = parsed.tokens[i];
            if (t.name === 'style') actionCss += t.arg + ';';
            else if (t.name === 'remove') remove = true;
            else if (t.name === 'remove-attr') {
                var raParts = t.arg.split(',');
                var attrs = (raParts[0] || '').replace(/^\s+|\s+$/g, '');
                var rsel = (raParts[1] || '').replace(/^\s+|\s+$/g, '');
                for (var a = 0; a < list.length; a++) {
                    if (rsel && !matchesSimple(list[a], rsel) && !(list[a].closest && list[a].closest(rsel))) continue;
                    var names = attrs.split(/\s+/);
                    for (var n = 0; n < names.length; n++) if (names[n]) list[a].removeAttribute(names[n]);
                }
            } else if (t.name === 'remove-class') {
                var rcParts = t.arg.split(',');
                var classes = (rcParts[0] || '').replace(/^\s+|\s+$/g, '');
                var csel = (rcParts[1] || '').replace(/^\s+|\s+$/g, '');
                for (var c = 0; c < list.length; c++) {
                    if (csel && !matchesSimple(list[c], csel) && !(list[c].closest && list[c].closest(csel))) continue;
                    var cls = classes.split(/\s+/);
                    for (var q = 0; q < cls.length; q++) if (cls[q] && list[c].classList) list[c].classList.remove(cls[q]);
                }
            }
        }
        for (var j = 0; j < list.length; j++) {
            var el = list[j];
            if (!el || el.nodeType !== 1) continue;
            try {
                if (actionCss) {
                    var existing = el.getAttribute('style') || '';
                    if (existing.indexOf(actionCss) === -1) el.setAttribute('style', existing + (existing && existing.slice(-1) !== ';' ? ';' : '') + actionCss);
                }
                if (remove) hideElement(el);
            } catch (e) {}
        }
    }

    function hideElement(el) {
        if (!el || el.nodeType !== 1) return;
        try {
            el.setAttribute('data-gwb-hide', '1');
            el.style.setProperty('display', 'none', 'important');
        } catch (e) {}
    }

    function proceduralMatches(selector) {
        var parsed = parseProcedural(selector);
        if (!parsed) return [];
        var list;
        try { list = Array.prototype.slice.call(doc.querySelectorAll(parsed.base)); } catch (e) { return []; }
        for (var i = 0; i < parsed.tokens.length && list.length; i++) {
            list = runProceduralToken(list, parsed.tokens[i]);
        }
        return list;
    }

    function evaluateProcedural(selector, removeOnly) {
        var parsed = parseProcedural(selector);
        if (!parsed) return;
        var list;
        try { list = Array.prototype.slice.call(doc.querySelectorAll(parsed.base)); } catch (e) { return; }
        for (var i = 0; i < parsed.tokens.length && list.length; i++) {
            list = runProceduralToken(list, parsed.tokens[i]);
        }
        if (!list.length) return;
        if (removeOnly) {
            for (var r = 0; r < list.length; r++) {
                try { if (list[r] && list[r].remove) list[r].remove(); } catch (e) {}
            }
            return;
        }
        applyProceduralEffects(list, parsed);
    }

    var activeProcedural = [];
    (function collectProcedural() {
        if (elemhide) return;
        for (var i = 0; i < proceduralRules.length; i++) {
            var rule = proceduralRules[i];
            if (!rule || typeof rule.s !== 'string') continue;
            if (selectorExcepted(rule)) continue;
            if (rule.g ? generichide : specifichide) continue;
            activeProcedural.push(rule.s);
        }
        var run = function () {
            for (var k = 0; k < activeProcedural.length; k++) {
                try { evaluateProcedural(activeProcedural[k]); } catch (e) {}
            }
        };
        run();
        if (activeProcedural.length) observe(run, false);
    })();

    // ---- HTML filters ---------------------------------------------------------------------
    (function runHtmlFilters() {
        if (elemhide || !htmlRules.length) return;
        var selectors = [];
        for (var i = 0; i < htmlRules.length; i++) {
            var rule = htmlRules[i];
            if (!rule || typeof rule.s !== 'string') continue;
            if (selectorExcepted(rule)) continue;
            if (rule.g ? generichide : specifichide) continue;
            var sel = rule.s;
            if (sel.charAt(0) === '^') sel = sel.slice(1);
            // Response-header filters (#^responseheader(...)) are not supported.
            if (sel.indexOf('responseheader(') !== -1 || sel.indexOf('+js(') !== -1) continue;
            selectors.push(sel);
        }
        if (!selectors.length) return;
        var remove = function () {
            for (var k = 0; k < selectors.length; k++) {
                var selector = selectors[k];
                try {
                    if (firstProceduralIndex(selector) !== -1) {
                        evaluateProcedural(selector, true);
                        continue;
                    }
                    var nodes = doc.querySelectorAll(selector);
                    for (var n = 0; n < nodes.length; n++) {
                        if (nodes[n] && nodes[n].remove) nodes[n].remove();
                    }
                } catch (e) {}
            }
        };
        remove();
        observe(remove, false);
    })();
})();
