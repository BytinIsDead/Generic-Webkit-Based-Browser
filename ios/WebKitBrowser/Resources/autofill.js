// Basic form AutoFill: fills identity fields heuristically and captures typed values.
// window.__safariAutofill.fill(profile) -> JSON {count, fields}
// window.__safariAutofill.capture() -> JSON profile-like object
(function () {
  if (window.__safariAutofill) return;

  var FIELD_PATTERNS = [
    ["email", /e-?mail/i],
    ["phone", /phone|telephone|mobile|cell|^tel$|tel-|whatsapp/i],
    ["organization", /company|organi[sz]ation|business|employer/i],
    ["addressLine", /street|address|addr|line1|address-line1|street-address/i],
    ["city", /city|town|locality|address-level2/i],
    ["postalCode", /zip|postal|postcode/i],
    ["country", /country/i],
    ["fullName", /full.?name|^name$|your.?name|customer.?name|contact.?name|^fname$|first.?name|given.?name|^name-/i]
  ];

  var AUTOCOMPLETE_MAP = {
    "name": "fullName", "given-name": "fullName", "family-name": "fullName",
    "email": "email", "tel": "phone", "tel-national": "phone", "tel-local": "phone",
    "organization": "organization", "street-address": "addressLine", "address-line1": "addressLine",
    "address-level2": "city", "postal-code": "postalCode", "country": "country", "country-name": "country"
  };

  function fieldKind(input) {
    if (!input) return null;
    try {
      var type = String(input.type || "text").toLowerCase();
      if (type === "hidden" || type === "password" || type === "submit" || type === "button" || type === "reset" || type === "file" || type === "image" || type === "checkbox" || type === "radio" || type === "search") return null;
      if (type === "email") return "email";
      if (type === "tel") return "phone";
      if (input.tagName !== "INPUT" && input.tagName !== "TEXTAREA") return null;
    } catch (e) { return null; }
    if (input.disabled || input.readOnly) return null;
    if (input.getAttribute && input.getAttribute("data-safari-autofill") === "skip") return null;
    var auto = String(input.getAttribute ? (input.getAttribute("autocomplete") || "") : "").toLowerCase().split(/\s+/);
    for (var i = auto.length - 1; i >= 0; i--) {
      if (AUTOCOMPLETE_MAP[auto[i]]) return AUTOCOMPLETE_MAP[auto[i]];
    }
    var haystack = [input.getAttribute("name"), input.id, input.getAttribute("placeholder"), input.getAttribute("aria-label"), input.getAttribute("title")].join(" ");
    var label = input.labels && input.labels.length ? input.labels[0].textContent : "";
    haystack += " " + (label || "");
    for (var j = 0; j < FIELD_PATTERNS.length; j++) {
      if (FIELD_PATTERNS[j][1].test(haystack)) return FIELD_PATTERNS[j][0];
    }
    return null;
  }

  function setValue(input, value) {
    if (value === undefined || value === null || value === "") return false;
    var proto = input.tagName === "TEXTAREA" ? HTMLTextAreaElement.prototype : HTMLInputElement.prototype;
    var descriptor = Object.getOwnPropertyDescriptor(proto, "value");
    if (descriptor && descriptor.set) descriptor.set.call(input, String(value));
    else input.value = String(value);
    try {
      input.dispatchEvent(new Event("input", { bubbles: true }));
      input.dispatchEvent(new Event("change", { bubbles: true }));
    } catch (e) { /* ignore */ }
    return true;
  }

  function firstName(fullName) {
    var parts = String(fullName || "").trim().split(/\s+/);
    return parts.length ? parts[0] : "";
  }

  function lastName(fullName) {
    var parts = String(fullName || "").trim().split(/\s+/);
    return parts.length > 1 ? parts[parts.length - 1] : "";
  }

  function fill(profile) {
    profile = profile || {};
    var inputs = document.querySelectorAll("input, textarea");
    var filled = [];
    for (var i = 0; i < inputs.length; i++) {
      var input = inputs[i];
      if (input.value) continue;
      var kind = fieldKind(input);
      if (!kind) continue;
      var value = "";
      if (kind === "fullName") {
        var haystack = String(input.getAttribute("name") || "") + " " + String(input.id || "") + " " + String(input.getAttribute("autocomplete") || "");
        value = /first|fname|given/i.test(haystack) ? firstName(profile.fullName) : (/last|lname|family|surname/i.test(haystack) ? lastName(profile.fullName) : profile.fullName);
      } else {
        value = profile[kind];
      }
      if (value === undefined || value === null || value === "") continue;
      if (setValue(input, value)) filled.push(kind);
    }
    return JSON.stringify({ count: filled.length, fields: filled });
  }

  function capture() {
    var out = { fullName: "", email: "", phone: "", organization: "", addressLine: "", city: "", postalCode: "", country: "" };
    var seenFullName = false;
    var inputs = document.querySelectorAll("input, textarea");
    for (var i = 0; i < inputs.length; i++) {
      var input = inputs[i];
      if (!input.value) continue;
      var kind = fieldKind(input);
      if (!kind) continue;
      var value = String(input.value).trim();
      if (!value) continue;
      if (kind === "fullName") {
        var haystack = String(input.getAttribute("name") || "") + " " + String(input.id || "");
        if (/first|fname|given/i.test(haystack) && !seenFullName) out.fullName = value;
        else if (/last|lname|family|surname/i.test(haystack) && !seenFullName) out.fullName = (out.fullName ? out.fullName + " " : "") + value;
        else if (!out.fullName) out.fullName = value;
        seenFullName = true;
      } else if (!out[kind]) {
        out[kind] = value;
      }
    }
    out.label = "AutoFill";
    return JSON.stringify(out);
  }

  window.__safariAutofill = { fill: fill, capture: capture };
})();
