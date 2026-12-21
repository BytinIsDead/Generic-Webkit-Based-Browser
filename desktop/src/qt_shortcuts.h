// Helpers between Qt key sequences and the portable shortcut specs of the core.
#pragma once

#include "browser/shortcuts.hpp"

#include <QKeySequence>
#include <QStringList>
#include <string>

inline bool hostIsMac()
{
#ifdef __APPLE__
    return true;
#else
    return false;
#endif
}

// Qt's PortableText uses "Ctrl" for Command on macOS and "Meta" for the physical Control key;
// portableEventSpec(isMac) expects exactly that convention.
inline std::string portableFromQtSequence(const QKeySequence& sequence)
{
    QString text = sequence.toString(QKeySequence::PortableText);
    if (text.isEmpty())
        return std::string();
    QStringList parts = text.split('+');
    if (parts.size() < 2)
        return std::string();
    QString key = parts.takeLast();
    bool ctrl = false, alt = false, shift = false, meta = false;
    for (const QString& modifier : parts) {
        if (modifier == "Ctrl")
            ctrl = true;
        else if (modifier == "Alt")
            alt = true;
        else if (modifier == "Shift")
            shift = true;
        else if (modifier == "Meta")
            meta = true;
        else
            return std::string();
    }
    return browser::portableEventSpec(key.toStdString(), ctrl, alt, shift, meta, hostIsMac());
}
