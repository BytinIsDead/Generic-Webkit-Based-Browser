// Lightweight content-blocker bootstrap for hosts that only need precomputed hiding CSS.
// ExtendedBlocker::rulesJsonForHost emits {"lite":1,"cssS":"...","cssG":"..."} for those
// hosts, so the full blocker engine (procedural filters, scriptlets) is not parsed or run.
(function () {
    'use strict';
    var R = (typeof __gwbRules !== 'undefined') ? __gwbRules : null;
    if (!R || typeof R !== 'object' || R.disabled) return;
    if (window.__gwbBlocker) return;
    window.__gwbBlocker = true;

    function inject(css, key) {
        if (!css) return;
        function put() {
            var root = document.head || document.documentElement;
            if (!root) return false;
            try {
                var style = document.createElement('style');
                style.setAttribute('data-gwb-blocker', key);
                style.textContent = css;
                root.appendChild(style);
                return true;
            } catch (e) {
                return false;
            }
        }
        try {
            if (!put())
                document.addEventListener('DOMContentLoaded', function () { put(); }, true);
        } catch (e) {}
    }

    inject(R.cssS, 'css-specific');
    inject(R.cssG, 'css-generic');
})();
