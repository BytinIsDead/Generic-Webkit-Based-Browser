// Appearance: light/dark palette that follows the system plus a Safari-like style sheet.
#pragma once

#include <QString>

namespace theme {

bool systemPrefersDark();
// Builds the application style sheet. privateMode uses a darker chrome and a purple accent.
QString buildStyleSheet(bool dark, bool privateMode);
QString accentColor(bool privateMode);

} // namespace theme
