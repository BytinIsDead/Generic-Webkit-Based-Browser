// Thin line icons drawn with QPainter (no external icon theme needed).
#pragma once

#include <QColor>
#include <QIcon>
#include <QPixmap>
#include <QString>

enum class IconKind {
    Back,
    Forward,
    Reload,
    Stop,
    Share,
    Plus,
    Sidebar,
    Lock,
    Warning,
    Reader,
    Close,
    Search,
    Download,
    Puzzle,
    Shield,
    Home,
    Book,
    Clock,
    Folder,
    Trash,
    More,
    Star,
    Private,
    Settings
};

QPixmap iconPixmap(IconKind kind, int size, const QColor& color);
QIcon makeIcon(IconKind kind, const QColor& color, int size = 20);
// Rounded letter tile used as favicon fallback for a site.
QPixmap letterTile(const QString& text, const QString& url, int size);
// Favicon image from a local PNG path, or a letter tile when the file is missing.
QPixmap faviconPixmap(const QString& path, const QString& title, const QString& url, int size);
