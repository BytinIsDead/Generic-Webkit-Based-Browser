// Remappable keyboard shortcuts. Bindings are stored as portable specs such as
// "Primary+Shift+T". "Primary" is Command on Apple platforms and Ctrl elsewhere.
#pragma once

#include <map>
#include <string>
#include <vector>

namespace browser {

struct ShortcutAction {
    std::string id;
    std::string label;
    std::string defaultSpec;
};

const std::vector<ShortcutAction>& shortcutActions();
std::string defaultShortcut(const std::string& action);
std::map<std::string, std::string> defaultShortcuts();
std::string shortcutLabel(const std::string& action);

// Normalizes a spec ("shift+primary+t" -> "Primary+Shift+T"). One spec may list
// several bindings separated by commas. Returns "" when the spec is invalid.
std::string normalizeShortcut(const std::string& spec);
bool isValidShortcut(const std::string& spec);
std::vector<std::string> shortcutBindings(const std::string& spec);
bool shortcutMatches(const std::string& spec, const std::string& eventSpec);

// Builds a portable event spec from a key press.
// isMac: Qt-style modifiers where ControlModifier is Command and MetaModifier is Control.
std::string portableEventSpec(const std::string& key, bool ctrl, bool alt, bool shift, bool meta, bool isMac);
std::string normalizeKeyToken(const std::string& token);

// Human readable text: "⌘T" on Apple platforms, "Ctrl+T" elsewhere.
std::string displayShortcut(const std::string& spec, const std::string& platform);
// Converts a portable spec to a Qt key sequence string ("Ctrl+T"; Qt maps Ctrl to Command on macOS).
std::string toQtKeySequence(const std::string& spec);
// Converts a portable spec to a W3C keydown event (used by browser-hosted UI such as the start page).
std::string toWebKeySpec(const std::string& spec);

} // namespace browser
