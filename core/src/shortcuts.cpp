#include "browser/shortcuts.hpp"
#include "browser/util.hpp"

#include <algorithm>
#include <cctype>
#include <set>

namespace browser {

namespace {

bool isNamedKey(const std::string& key)
{
    static const char* names[] = { "Escape", "Tab", "Left", "Right", "Up", "Down", "Space", "Enter", "Backspace", "Delete", "Home", "End", "PageUp", "PageDown",
        "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12", "Plus", "Minus" };
    for (const char* name : names) {
        if (key == name)
            return true;
    }
    return false;
}

bool isSingleCharKey(const std::string& key)
{
    return key.size() == 1 && static_cast<unsigned char>(key[0]) >= 0x21 && static_cast<unsigned char>(key[0]) <= 0x7E;
}

struct Binding {
    bool hasKey = false;
    bool primary = false;
    bool control = false;
    bool alt = false;
    bool shift = false;
    bool meta = false;
    std::string key;
};

bool parseBinding(const std::string& raw, Binding& out)
{
    out = Binding();
    std::string spec = util::trim(raw);
    if (spec.empty())
        return false;
    auto parts = util::split(spec, '+');
    // "Primary++" style specs are not supported; use "Plus" for the plus key.
    for (std::size_t i = 0; i < parts.size(); ++i) {
        std::string token = util::trim(parts[i]);
        if (token.empty())
            return false;
        std::string lower = util::toLower(token);
        if (i + 1 < parts.size()) {
            if (lower == "primary" || lower == "cmdorctrl" || lower == "commandorcontrol")
                out.primary = true;
            else if (lower == "ctrl" || lower == "control")
                out.control = true;
            else if (lower == "alt" || lower == "option" || lower == "opt")
                out.alt = true;
            else if (lower == "shift")
                out.shift = true;
            else if (lower == "cmd" || lower == "command")
                out.primary = true;
            else if (lower == "meta" || lower == "super" || lower == "win")
                out.meta = true;
            else
                return false;
        } else {
            out.key = normalizeKeyToken(token);
            if (out.key.empty())
                return false;
            out.hasKey = true;
        }
    }
    if (!out.hasKey)
        return false;
    bool hasModifier = out.primary || out.control || out.alt || out.shift || out.meta;
    if (!hasModifier) {
        // Unmodified single characters would steal typing; only function/navigation keys may stand alone.
        if (!out.key.empty() && out.key[0] == 'F' && out.key.size() > 1 && isNamedKey(out.key))
            return true;
        return out.key == "Escape" || out.key == "Tab" || out.key == "Left" || out.key == "Right" || out.key == "Up" || out.key == "Down" || out.key == "Home" || out.key == "End" || out.key == "PageUp" || out.key == "PageDown" || out.key == "Delete" || out.key == "Backspace" || out.key == "Enter";
    }
    return true;
}

std::string formatBinding(const Binding& b)
{
    std::vector<std::string> tokens;
    if (b.primary)
        tokens.push_back("Primary");
    if (b.control)
        tokens.push_back("Control");
    if (b.alt)
        tokens.push_back("Alt");
    if (b.shift)
        tokens.push_back("Shift");
    if (b.meta)
        tokens.push_back("Meta");
    tokens.push_back(b.key);
    return util::join(tokens, "+");
}

} // namespace

std::string normalizeKeyToken(const std::string& token)
{
    std::string t = util::trim(token);
    if (t.empty())
        return std::string();
    if (t.size() == 1) {
        char c = t[0];
        if (c == '+')
            return "Plus";
        if (c == '-')
            return "Minus";
        if (std::isalpha(static_cast<unsigned char>(c)))
            return std::string(1, static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        if (c >= 0x21 && c <= 0x7E)
            return t;
        return std::string();
    }
    std::string lower = util::toLower(t);
    if (lower == "esc" || lower == "escape")
        return "Escape";
    if (lower == "tab")
        return "Tab";
    if (lower == "left" || lower == "leftarrow")
        return "Left";
    if (lower == "right" || lower == "rightarrow")
        return "Right";
    if (lower == "up" || lower == "uparrow")
        return "Up";
    if (lower == "down" || lower == "downarrow")
        return "Down";
    if (lower == "space" || lower == "spacebar")
        return "Space";
    if (lower == "enter" || lower == "return")
        return "Enter";
    if (lower == "backspace" || lower == "delete" || lower == "del")
        return lower == "backspace" ? "Backspace" : "Delete";
    if (lower == "home")
        return "Home";
    if (lower == "end")
        return "End";
    if (lower == "pageup" || lower == "pgup")
        return "PageUp";
    if (lower == "pagedown" || lower == "pgdown")
        return "PageDown";
    if (lower == "plus")
        return "Plus";
    if (lower == "minus")
        return "Minus";
    if (lower.size() >= 2 && lower[0] == 'f') {
        bool digits = std::all_of(lower.begin() + 1, lower.end(), [](unsigned char c) { return std::isdigit(c); });
        if (digits) {
            int n = std::atoi(lower.c_str() + 1);
            if (n >= 1 && n <= 12)
                return "F" + std::to_string(n);
        }
    }
    if (isSingleCharKey(t))
        return t;
    return std::string();
}

const std::vector<ShortcutAction>& shortcutActions()
{
    static const std::vector<ShortcutAction> actions = {
        { "newTab", "New Tab", "Primary+T" },
        { "newPrivateTab", "New Private Tab", "Primary+Shift+N" },
        { "closeTab", "Close Tab", "Primary+W" },
        { "reopenTab", "Reopen Closed Tab", "Primary+Shift+T" },
        { "nextTab", "Show Next Tab", "Control+Tab" },
        { "previousTab", "Show Previous Tab", "Control+Shift+Tab" },
        { "focusAddress", "Open Smart Search Field", "Primary+L" },
        { "reload", "Reload Page", "Primary+R" },
        { "hardReload", "Reload Page From Origin", "Primary+Alt+R" },
        { "stop", "Stop Loading", "Escape" },
        { "back", "Back", "Primary+[,Alt+Left" },
        { "forward", "Forward", "Primary+],Alt+Right" },
        { "find", "Find on Page", "Primary+F" },
        { "findNext", "Find Next", "Primary+G" },
        { "findPrevious", "Find Previous", "Primary+Shift+G" },
        { "zoomIn", "Zoom In", "Primary+=" },
        { "zoomOut", "Zoom Out", "Primary+Minus" },
        { "zoomReset", "Actual Size", "Primary+0" },
        { "addBookmark", "Add Bookmark", "Primary+D" },
        { "addToReadingList", "Add to Reading List", "Primary+Shift+D" },
        { "toggleSidebar", "Show/Hide Sidebar", "Primary+Shift+L" },
        { "toggleBookmarksBar", "Show/Hide Bookmarks Bar", "Primary+Shift+B" },
        { "showHistory", "Show History", "Primary+Y" },
        { "showBookmarks", "Show Bookmarks", "Primary+Alt+B" },
        { "showReadingList", "Show Reading List", "Primary+Alt+L" },
        { "showDownloads", "Show Downloads", "Primary+Shift+J" },
        { "readerMode", "Show Reader", "Primary+Shift+R" },
        { "autofill", "AutoFill", "Primary+Shift+A" },
        { "preferences", "Settings", "Primary+," },
        { "share", "Share", "Primary+Shift+S" },
        { "home", "Home", "Primary+Shift+H" },
    };
    return actions;
}

std::string shortcutLabel(const std::string& action)
{
    for (const auto& a : shortcutActions()) {
        if (a.id == action)
            return a.label;
    }
    return action;
}

std::string defaultShortcut(const std::string& action)
{
    for (const auto& a : shortcutActions()) {
        if (a.id == action)
            return a.defaultSpec;
    }
    return std::string();
}

std::map<std::string, std::string> defaultShortcuts()
{
    std::map<std::string, std::string> result;
    for (const auto& a : shortcutActions())
        result[a.id] = a.defaultSpec;
    return result;
}

std::string normalizeShortcut(const std::string& spec)
{
    std::vector<std::string> parts;
    for (const auto& raw : util::split(spec, ',')) {
        std::string piece = util::trim(raw);
        if (piece.empty())
            continue;
        Binding b;
        if (!parseBinding(piece, b))
            return std::string();
        parts.push_back(formatBinding(b));
    }
    if (parts.empty())
        return std::string();
    return util::join(parts, ",");
}

bool isValidShortcut(const std::string& spec)
{
    return !normalizeShortcut(spec).empty();
}

std::vector<std::string> shortcutBindings(const std::string& spec)
{
    std::vector<std::string> result;
    for (const auto& raw : util::split(spec, ',')) {
        std::string piece = util::trim(raw);
        if (piece.empty())
            continue;
        Binding b;
        if (parseBinding(piece, b))
            result.push_back(formatBinding(b));
    }
    return result;
}

namespace {
void addModifiers(const Binding& binding, std::set<std::string>& out)
{
    if (binding.primary)
        out.insert("Primary");
    if (binding.control)
        out.insert("Control");
    if (binding.alt)
        out.insert("Alt");
    if (binding.shift)
        out.insert("Shift");
    if (binding.meta)
        out.insert("Meta");
}
} // namespace

bool shortcutMatches(const std::string& spec, const std::string& eventSpec)
{
    Binding event;
    if (!parseBinding(eventSpec, event))
        return false;
    std::set<std::string> eventModifiers;
    addModifiers(event, eventModifiers);
    for (const auto& bindingText : shortcutBindings(spec)) {
        Binding binding;
        if (!parseBinding(bindingText, binding))
            continue;
        if (binding.key != event.key)
            continue;
        std::set<std::string> needed;
        addModifiers(binding, needed);
        bool allPresent = true;
        for (const auto& modifier : needed) {
            if (!eventModifiers.count(modifier)) {
                allPresent = false;
                break;
            }
        }
        if (!allPresent)
            continue;
        // On non-Apple platforms a Ctrl press reports both Primary and Control. The
        // counterpart modifier may be ignored, but Shift/Alt/Meta must match exactly.
        bool exactEnough = true;
        for (const auto& modifier : eventModifiers) {
            if (needed.count(modifier))
                continue;
            if (modifier == "Primary" || modifier == "Control")
                continue;
            exactEnough = false;
            break;
        }
        if (exactEnough)
            return true;
    }
    return false;
}

std::string portableEventSpec(const std::string& key, bool ctrl, bool alt, bool shift, bool meta, bool isMac)
{
    Binding b;
    b.key = normalizeKeyToken(key);
    if (b.key.empty())
        return std::string();
    if (isMac) {
        b.primary = ctrl; // Qt ControlModifier is Command on macOS
        b.control = meta; // Qt MetaModifier is the physical Control key on macOS
    } else {
        // Ctrl is both "Primary" and "Control" on Windows, Linux and Android.
        b.primary = ctrl;
        b.control = ctrl;
        b.meta = meta;
    }
    b.alt = alt;
    b.shift = shift;
    return formatBinding(b);
}

std::string displayShortcut(const std::string& spec, const std::string& platform)
{
    auto bindings = shortcutBindings(spec);
    if (bindings.empty())
        return std::string();
    Binding b;
    if (!parseBinding(bindings.front(), b))
        return bindings.front();
    bool apple = platform == "macos" || platform == "ios";
    std::string key = b.key;
    if (apple) {
        std::string out;
        if (b.control)
            out += "\u2303";
        if (b.alt)
            out += "\u2325";
        if (b.shift)
            out += "\u21E7";
        if (b.primary || b.meta)
            out += "\u2318";
        if (key == "Escape")
            key = "\u238B";
        else if (key == "Tab")
            key = "\u21E5";
        else if (key == "Left")
            key = "\u2190";
        else if (key == "Right")
            key = "\u2192";
        else if (key == "Up")
            key = "\u2191";
        else if (key == "Down")
            key = "\u2193";
        else if (key == "Enter")
            key = "\u21A9";
        else if (key == "Backspace")
            key = "\u232B";
        else if (key == "Delete")
            key = "\u2326";
        else if (key == "Space")
            key = "Space";
        return out + key;
    }
    std::vector<std::string> tokens;
    if (b.primary || b.control)
        tokens.push_back("Ctrl");
    if (b.alt)
        tokens.push_back("Alt");
    if (b.shift)
        tokens.push_back("Shift");
    if (b.meta)
        tokens.push_back("Meta");
    if (key == "Escape")
        key = "Esc";
    else if (key == "Plus")
        key = "+";
    else if (key == "Minus")
        key = "-";
    else if (key == "Left" || key == "Right" || key == "Up" || key == "Down")
        key = key + " Arrow";
    tokens.push_back(key);
    return util::join(tokens, "+");
}

std::string toQtKeySequence(const std::string& spec)
{
    auto bindings = shortcutBindings(spec);
    if (bindings.empty())
        return std::string();
    Binding b;
    if (!parseBinding(bindings.front(), b))
        return std::string();
    std::vector<std::string> tokens;
    if (b.primary || b.control)
        tokens.push_back("Ctrl");
    if (b.alt)
        tokens.push_back("Alt");
    if (b.shift)
        tokens.push_back("Shift");
    if (b.meta)
        tokens.push_back("Meta");
    std::string key = b.key;
    if (key == "Plus")
        key = "+";
    else if (key == "Minus")
        key = "-";
    else if (key == "Escape")
        key = "Esc";
    tokens.push_back(key);
    return util::join(tokens, "+");
}

std::string toWebKeySpec(const std::string& spec)
{
    auto bindings = shortcutBindings(spec);
    if (bindings.empty())
        return std::string();
    Binding b;
    if (!parseBinding(bindings.front(), b))
        return std::string();
    std::vector<std::string> tokens;
    if (b.primary || b.control)
        tokens.push_back("ctrl");
    if (b.alt)
        tokens.push_back("alt");
    if (b.shift)
        tokens.push_back("shift");
    if (b.meta)
        tokens.push_back("meta");
    tokens.push_back(util::toLower(b.key));
    return util::join(tokens, "+");
}

} // namespace browser
