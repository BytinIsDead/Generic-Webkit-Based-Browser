// Appearance: classic Safari brushed metal chrome (light and dark graphite variants) with an
// Aqua-style style sheet; brightness follows the system unless overridden.
#pragma once

#include <QString>

namespace theme {

bool systemPrefersDark();
// Builds the application style sheet. privateMode uses a darker chrome and a purple accent.
QString buildStyleSheet(bool dark, bool privateMode);
QString accentColor(bool privateMode);

} // namespace theme
