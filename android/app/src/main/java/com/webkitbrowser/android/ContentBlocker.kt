package com.webkitbrowser.android

import org.json.JSONArray

/**
 * Safari-style content blocker for Android.
 *
 * The rule set is the shared WebKit content-blocker JSON (assets/content-blocker.json). WPEView
 * 0.3.3 has no Java API for WebKit user content filters or custom URL schemes, so the rules are
 * applied through an injected script after a page loads:
 *  - css-display-none rules become a <style> element (covers elements added later too),
 *  - block rules patch fetch(), XMLHttpRequest, navigator.sendBeacon and window.open so requests to
 *    matching URLs are refused, and remove matching <img>/<script> elements that are already present.
 * The script is rebuilt per page because if-domain/load-type triggers depend on the page URL.
 */
class ContentBlocker(private val rulesJson: String) {
    data class Rule(
        val urlFilter: String,
        val ifDomain: List<String>,
        val unlessDomain: List<String>,
        val resourceTypes: List<String>,
        val loadType: String,
        val actionType: String,
        val selector: String
    )

    val rules: List<Rule> = parse(rulesJson)

    private fun parse(json: String): List<Rule> {
        val out = mutableListOf<Rule>()
        try {
            val arr = JSONArray(json)
            for (i in 0 until arr.length()) {
                val o = arr.optJSONObject(i) ?: continue
                val t = o.optJSONObject("trigger") ?: continue
                val a = o.optJSONObject("action") ?: continue
                val types = mutableListOf<String>()
                val rt = t.optJSONArray("resource-type")
                if (rt != null) for (j in 0 until rt.length()) types.add(rt.optString(j, ""))
                val lt = t.optJSONArray("load-type")
                out.add(
                    Rule(
                        urlFilter = t.optString("url-filter", ""),
                        ifDomain = stringList(t.optJSONArray("if-domain")),
                        unlessDomain = stringList(t.optJSONArray("unless-domain")),
                        resourceTypes = types,
                        loadType = if (lt != null && lt.length() > 0) lt.optString(0, "") else "",
                        actionType = a.optString("type", ""),
                        selector = a.optString("selector", "")
                    )
                )
            }
        } catch (_: Exception) {
        }
        return out
    }

    private fun stringList(arr: JSONArray?): List<String> {
        if (arr == null) return emptyList()
        val list = mutableListOf<String>()
        for (i in 0 until arr.length()) list.add(arr.optString(i, ""))
        return list
    }

    private fun domainMatches(host: String, domains: List<String>): Boolean =
        domains.any { UrlHelper.domainMatches(host, it) }

    /** CSS text for css-display-none rules that apply to the page, or "" when none apply. */
    fun cssForPage(pageUrl: String): String {
        val host = UrlHelper.hostOf(pageUrl)
        val selectors = mutableListOf<String>()
        for (r in rules) {
            if (r.actionType != "css-display-none" || r.selector.isEmpty()) continue
            if (r.ifDomain.isNotEmpty() && !domainMatches(host, r.ifDomain)) continue
            if (r.unlessDomain.isNotEmpty() && domainMatches(host, r.unlessDomain)) continue
            if (r.loadType == "third-party" || r.loadType == "first-party") continue
            selectors.add(r.selector)
        }
        return selectors.joinToString(",")
    }

    /**
     * Script that applies the content blocker to the current page. Injected after load; also
     * installs the CSS immediately.
     */
    fun scriptForPage(pageUrl: String): String {
        val css = cssForPage(pageUrl)
        val pageHost = UrlHelper.hostOf(pageUrl)
        // Block rules relevant for the page's domain and load type (first-party or third-party).
        val applicable = mutableListOf<Rule>()
        for (r in rules) {
            if (r.actionType != "block" || r.urlFilter.isEmpty()) continue
            if (r.ifDomain.isNotEmpty() && !domainMatches(pageHost, r.ifDomain)) continue
            if (r.unlessDomain.isNotEmpty() && domainMatches(pageHost, r.unlessDomain)) continue
            if (r.resourceTypes.isNotEmpty() && !r.resourceTypes.contains("raw") && !r.resourceTypes.contains("document") &&
                !r.resourceTypes.contains("image") && !r.resourceTypes.contains("script") && !r.resourceTypes.contains("style-sheet") &&
                !r.resourceTypes.contains("fetch")
            ) continue
            applicable.add(r)
        }
        if (css.isEmpty() && applicable.isEmpty()) return ""

        val sb = StringBuilder()
        sb.append("(function(){\n")
        if (css.isNotEmpty()) {
            sb.append("if(!document.getElementById('wb-content-blocker')){var s=document.createElement('style');s.id='wb-content-blocker';")
            sb.append("s.textContent=").append(jsString("$css{display:none !important}")).append(";(document.head||document.documentElement).appendChild(s);}\n")
        }
        if (applicable.isNotEmpty()) {
            val pageHostJs = jsString(pageHost)
            sb.append("var PAGE_HOST=").append(pageHostJs).append(";\n")
            sb.append("var RULES=[")
            for ((idx, r) in applicable.withIndex()) {
                if (idx > 0) sb.append(",")
                sb.append("{re:").append(jsString(r.urlFilter)).append(",types:")
                    .append(jsArray(r.resourceTypes)).append(",load:").append(jsString(r.loadType)).append("}")
            }
            sb.append("];\n")
            sb.append(
                """
function hostOf(u){try{return new URL(u,location.href).hostname.toLowerCase();}catch(e){return "";}}
function baseDomain(h){var p=h.split(".");return p.length<=2?h:p.slice(p.length-2).join(".");}
function typesOf(u,kind){var out=[kind];if(kind==="fetch"){out.push("raw");}return out;}
function blocked(u,kind){
  if(!u||!/^https?:/i.test(u))return false;
  var h=hostOf(u);
  var third=baseDomain(h)!==baseDomain(PAGE_HOST);
  for(var i=0;i<RULES.length;i++){
    var r=RULES[i];
    if(r.load==="third-party"&&!third)continue;
    if(r.load==="first-party"&&third)continue;
    if(r.types.length&&r.types.indexOf(kind)<0&&!(kind==="fetch"&&(r.types.indexOf("raw")>=0||r.types.indexOf("fetch")>=0)))continue;
    try{if(new RegExp(r.re,"i").test(u))return true;}catch(e){}
  }
  return false;
}
try{var _fetch=window.fetch;if(_fetch){window.fetch=function(input,init){var u=typeof input==="string"?input:(input&&input.url)||"";if(blocked(u,"fetch")){return Promise.reject(new TypeError("Blocked by content blocker"));}return _fetch.apply(this,arguments);};}}catch(e){}
try{var _open=XMLHttpRequest.prototype.open;XMLHttpRequest.prototype.open=function(m,u){if(blocked(String(u),"fetch")){this.__wbBlocked=true;return;}return _open.apply(this,arguments);};var _send=XMLHttpRequest.prototype.send;XMLHttpRequest.prototype.send=function(){if(this.__wbBlocked){return;}return _send.apply(this,arguments);};}catch(e){}
try{if(navigator.sendBeacon){var _sb=navigator.sendBeacon.bind(navigator);navigator.sendBeacon=function(u,d){if(blocked(String(u),"fetch"))return false;return _sb(u,d);};}}catch(e){}
try{var _wopen=window.open;window.open=function(u){if(blocked(String(u||""),"document")){return null;}return _wopen.apply(this,arguments);};}catch(e){}
function scrub(){var imgs=document.querySelectorAll("img[src],script[src],iframe[src],link[href]");for(var i=0;i<imgs.length;i++){var el=imgs[i];var u=el.src||el.href||"";var kind=el.tagName==="IMG"?"image":(el.tagName==="SCRIPT"?"script":(el.tagName==="LINK"?"style-sheet":"document"));if(blocked(u,kind)){if(el.parentNode)el.parentNode.removeChild(el);}}}
try{scrub();}catch(e){}
""".trimIndent()
            )
        }
        sb.append("})();")
        return sb.toString()
    }

    private fun jsArray(items: List<String>): String = "[" + items.joinToString(",") { jsString(it) } + "]"

    companion object {
        fun jsString(s: String): String {
            val sb = StringBuilder("\"")
            for (c in s) {
                when (c) {
                    '\\' -> sb.append("\\\\")
                    '"' -> sb.append("\\\"")
                    '\n' -> sb.append("\\n")
                    '\r' -> sb.append("\\r")
                    '\t' -> sb.append("\\t")
                    '<' -> sb.append("\\u003c")
                    '>' -> sb.append("\\u003e")
                    '&' -> sb.append("\\u0026")
                    '\u2028' -> sb.append("\\u2028")
                    '\u2029' -> sb.append("\\u2029")
                    else -> if (c.code < 0x20) sb.append(String.format("\\u%04x", c.code)) else sb.append(c)
                }
            }
            sb.append("\"")
            return sb.toString()
        }
    }
}
