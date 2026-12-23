#include "dialogs.h"

#include "icons.h"
#include "browser/page_scripts.hpp"
#include "browser/shortcuts.hpp"
#include "browser/url.hpp"
#include "browser/util.hpp"
#include "qt_shortcuts.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QTableWidget>
#include <QToolButton>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

using namespace browser;

namespace {

QString faviconFor(const AppContext& ctx, const std::string& url)
{
    if (url.empty())
        return QString();
    std::string path = util::pathJoin(ctx.paths.faviconCacheDir, util::fnv1aHex(originFromUrl(url)) + ".png");
    return util::fileExists(path) ? QString::fromStdString(path) : QString();
}

QIcon listIcon(const AppContext& ctx, const std::string& title, const std::string& url)
{
    return QIcon(faviconPixmap(faviconFor(ctx, url), QString::fromStdString(title), QString::fromStdString(url), 16));
}

QString timeLabel(long long seconds)
{
    QDateTime when = QDateTime::fromSecsSinceEpoch(seconds);
    QDate today = QDate::currentDate();
    QDate date = when.date();
    QString time = QLocale().toString(when.time(), QLocale::ShortFormat);
    if (date == today)
        return QStringLiteral("Today ") + time;
    if (date == today.addDays(-1))
        return QStringLiteral("Yesterday ") + time;
    return QLocale().toString(when, QLocale::ShortFormat);
}

QLabel* hintLabel(const QString& text, QWidget* parent)
{
    auto* label = new QLabel(text, parent);
    label->setObjectName("hint");
    label->setWordWrap(true);
    return label;
}

QWidget* rowWithStretch(std::initializer_list<QWidget*> widgets)
{
    auto* row = new QWidget;
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    for (QWidget* widget : widgets)
        layout->addWidget(widget);
    layout->addStretch(1);
    return row;
}

QTableWidgetItem* readOnlyItem(const QString& text)
{
    auto* item = new QTableWidgetItem(text);
    item->setFlags(item->flags() & ~Qt::ItemIsEditable);
    return item;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// Downloads
// ---------------------------------------------------------------------------------------------

DownloadsDialog::DownloadsDialog(QWidget* parent, AppContext& ctx)
    : QDialog(parent)
    , ctx_(ctx)
{
    setWindowTitle(QStringLiteral("Downloads"));
    resize(720, 440);
    setMinimumSize(540, 320);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(8);

    table_ = new QTableWidget(0, 4, this);
    table_->setHorizontalHeaderLabels({ QStringLiteral("Name"), QStringLiteral("Size"), QStringLiteral("Progress"), QStringLiteral("Status") });
    table_->verticalHeader()->setVisible(false);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setShowGrid(false);
    table_->setAlternatingRowColors(true);
    table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Fixed);
    table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    table_->setColumnWidth(2, 150);
    table_->verticalHeader()->setDefaultSectionSize(34);
    layout->addWidget(table_, 1);

    empty_ = new QLabel(QStringLiteral("No downloads yet.\nFiles you download appear here with live progress."), this);
    empty_->setAlignment(Qt::AlignCenter);
    empty_->setObjectName("hint");
    layout->addWidget(empty_, 1);

    auto* buttons = new QHBoxLayout;
    auto* openButton = new QPushButton(QStringLiteral("Open"), this);
    auto* revealButton = new QPushButton(QStringLiteral("Show in Folder"), this);
    auto* removeButton = new QPushButton(QStringLiteral("Remove"), this);
    clearButton_ = new QPushButton(QStringLiteral("Clear Finished"), this);
    auto* closeButton = new QPushButton(QStringLiteral("Close"), this);
    closeButton->setDefault(true);
    buttons->addWidget(openButton);
    buttons->addWidget(revealButton);
    buttons->addWidget(removeButton);
    buttons->addWidget(clearButton_);
    buttons->addStretch(1);
    buttons->addWidget(closeButton);
    layout->addLayout(buttons);

    auto selectedItem = [this]() -> DownloadItem* {
        int row = table_->currentRow();
        if (row < 0)
            return nullptr;
        QTableWidgetItem* item = table_->item(row, 0);
        if (!item)
            return nullptr;
        return ctx_.downloads.find(item->data(Qt::UserRole).toString().toStdString());
    };
    auto openSelected = [this, selectedItem]() {
        DownloadItem* item = selectedItem();
        if (item && util::fileExists(item->path))
            QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromStdString(item->path)));
    };
    connect(table_, &QTableWidget::cellDoubleClicked, this, [openSelected](int, int) { openSelected(); });
    connect(openButton, &QPushButton::clicked, this, [openSelected]() { openSelected(); });
    connect(revealButton, &QPushButton::clicked, this, [this, selectedItem]() {
        DownloadItem* item = selectedItem();
        if (!item)
            return;
        QString path = QString::fromStdString(item->path);
        QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
    });
    connect(removeButton, &QPushButton::clicked, this, [this, selectedItem]() {
        DownloadItem* item = selectedItem();
        if (!item)
            return;
        ctx_.downloads.remove(item->id);
        ctx_.downloads.save();
        refresh();
    });
    connect(clearButton_, &QPushButton::clicked, this, [this]() {
        ctx_.downloads.clearFinished();
        ctx_.downloads.save();
        refresh();
    });
    connect(closeButton, &QPushButton::clicked, this, [this]() { accept(); });

    refresh();
}

void DownloadsDialog::refresh()
{
    std::vector<DownloadItem> items = ctx_.downloads.items();
    table_->setRowCount(0);
    bool any = !items.empty();
    table_->setVisible(any);
    empty_->setVisible(!any);
    int finished = 0;
    for (const auto& item : items) {
        if (!item.isActive())
            ++finished;
    }
    clearButton_->setEnabled(finished > 0);

    int row = 0;
    for (auto it = items.rbegin(); it != items.rend(); ++it) {
        const DownloadItem& item = *it;
        table_->insertRow(row);
        QTableWidgetItem* name = readOnlyItem(QString::fromStdString(item.filename));
        name->setData(Qt::UserRole, QString::fromStdString(item.id));
        name->setToolTip(QString::fromStdString(item.url));
        table_->setItem(row, 0, name);

        QString size;
        if (item.totalBytes > 0)
            size = QString::fromStdString(util::formatBytes(item.totalBytes));
        else if (item.receivedBytes > 0)
            size = QString::fromStdString(util::formatBytes(item.receivedBytes));
        else
            size = QStringLiteral("—");
        table_->setItem(row, 1, readOnlyItem(size));

        auto* holder = new QWidget(table_);
        auto* holderLayout = new QHBoxLayout(holder);
        holderLayout->setContentsMargins(4, 5, 8, 5);
        auto* bar = new QProgressBar(holder);
        bar->setTextVisible(false);
        bar->setFixedHeight(12);
        double progress = item.progress();
        if (item.state == "completed") {
            bar->setRange(0, 100);
            bar->setValue(100);
        } else if (progress >= 0.0) {
            bar->setRange(0, 100);
            bar->setValue(static_cast<int>(progress * 100.0));
        } else {
            bar->setRange(0, 0);
        }
        holderLayout->addWidget(bar);
        table_->setCellWidget(row, 2, holder);

        QString status;
        if (item.state == "in_progress")
            status = progress >= 0.0 ? QStringLiteral("Downloading %1%").arg(static_cast<int>(progress * 100.0)) : QStringLiteral("Downloading…");
        else if (item.state == "completed")
            status = QStringLiteral("Completed");
        else if (item.state == "cancelled")
            status = QStringLiteral("Cancelled");
        else
            status = item.error.empty() ? QStringLiteral("Failed") : QStringLiteral("Failed: %1").arg(QString::fromStdString(item.error));
        table_->setItem(row, 3, readOnlyItem(status));
        ++row;
    }
}

// ---------------------------------------------------------------------------------------------
// History
// ---------------------------------------------------------------------------------------------

void dialogs::showHistory(QWidget* parent, AppContext& ctx, const std::function<void(const std::string&)>& openUrl)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(QStringLiteral("History"));
    dialog.resize(760, 560);
    auto* layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(8);

    auto* search = new QLineEdit(&dialog);
    search->setPlaceholderText(QStringLiteral("Search History"));
    search->setClearButtonEnabled(true);
    layout->addWidget(search);

    auto* list = new QListWidget(&dialog);
    list->setAlternatingRowColors(true);
    layout->addWidget(list, 1);

    auto* buttons = new QHBoxLayout;
    auto* clearButton = new QPushButton(QStringLiteral("Clear History…"), &dialog);
    auto* removeButton = new QPushButton(QStringLiteral("Remove"), &dialog);
    auto* doneButton = new QPushButton(QStringLiteral("Done"), &dialog);
    doneButton->setDefault(true);
    buttons->addWidget(clearButton);
    buttons->addWidget(removeButton);
    buttons->addStretch(1);
    buttons->addWidget(doneButton);
    layout->addLayout(buttons);

    std::string pendingUrl;
    auto populate = [&]() {
        list->clear();
        std::string query = search->text().toStdString();
        std::vector<HistoryEntry> entries = ctx.history.search(query, 500);
        for (const auto& entry : entries) {
            QString title = QString::fromStdString(entry.title.empty() ? entry.url : entry.title);
            auto* item = new QListWidgetItem(listIcon(ctx, entry.title, entry.url), title + "\n" + QString::fromStdString(entry.url));
            item->setData(Qt::UserRole, QString::fromStdString(entry.url));
            item->setData(Qt::UserRole + 1, QString::fromStdString(entry.id));
            item->setToolTip(QStringLiteral("%1 · visited %2 time(s)").arg(timeLabel(entry.visitedAt)).arg(entry.visitCount));
            list->addItem(item);
        }
        if (entries.empty())
            list->addItem(query.empty() ? QStringLiteral("No history yet.") : QStringLiteral("No matching pages."));
    };
    populate();

    QObject::connect(search, &QLineEdit::textChanged, &dialog, [&](const QString&) { populate(); });
    auto openSelected = [&]() {
        QListWidgetItem* item = list->currentItem();
        if (!item || item->data(Qt::UserRole).toString().isEmpty())
            return;
        pendingUrl = item->data(Qt::UserRole).toString().toStdString();
        dialog.accept();
    };
    QObject::connect(list, &QListWidget::itemDoubleClicked, &dialog, [&](QListWidgetItem*) { openSelected(); });
    QObject::connect(removeButton, &QPushButton::clicked, &dialog, [&]() {
        QListWidgetItem* item = list->currentItem();
        if (!item || item->data(Qt::UserRole + 1).toString().isEmpty())
            return;
        ctx.history.remove(item->data(Qt::UserRole + 1).toString().toStdString());
        ctx.history.save();
        populate();
    });
    QObject::connect(clearButton, &QPushButton::clicked, &dialog, [&]() {
        if (QMessageBox::question(&dialog, QStringLiteral("Clear History"), QStringLiteral("Clear all browsing history? Reading list, bookmarks and cookies are not affected.")) != QMessageBox::Yes)
            return;
        ctx.history.clear();
        ctx.history.save();
        populate();
    });
    QObject::connect(doneButton, &QPushButton::clicked, &dialog, [&]() { dialog.accept(); });

    dialog.exec();
    if (!pendingUrl.empty() && openUrl)
        openUrl(pendingUrl);
}

// ---------------------------------------------------------------------------------------------
// Bookmarks manager
// ---------------------------------------------------------------------------------------------

void dialogs::showBookmarks(QWidget* parent, AppContext& ctx, const std::string& currentUrl, const std::string& currentTitle,
    const std::function<void(const std::string&)>& openUrl)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(QStringLiteral("Bookmarks"));
    dialog.resize(900, 580);
    auto* outer = new QVBoxLayout(&dialog);
    outer->setContentsMargins(12, 12, 12, 12);
    outer->setSpacing(8);
    auto* splitter = new QSplitter(Qt::Horizontal, &dialog);
    outer->addWidget(splitter, 1);

    auto* tree = new QTreeWidget(splitter);
    tree->setHeaderHidden(true);
    tree->setMinimumWidth(190);
    tree->setMaximumWidth(280);
    auto* right = new QWidget(splitter);
    auto* rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(8, 0, 0, 0);
    rightLayout->setSpacing(8);
    auto* folderLabel = new QLabel(QStringLiteral("Bookmarks Bar"), right);
    folderLabel->setStyleSheet(QStringLiteral("font-weight: 600; font-size: 14px;"));
    rightLayout->addWidget(folderLabel);
    auto* list = new QListWidget(right);
    list->setAlternatingRowColors(true);
    rightLayout->addWidget(list, 1);
    splitter->setStretchFactor(1, 1);

    auto* buttons = new QHBoxLayout;
    auto* addButton = new QPushButton(QStringLiteral("Add Bookmark…"), &dialog);
    auto* editButton = new QPushButton(QStringLiteral("Edit…"), &dialog);
    auto* deleteButton = new QPushButton(QStringLiteral("Delete"), &dialog);
    auto* newFolderButton = new QPushButton(QStringLiteral("New Folder…"), &dialog);
    auto* renameFolderButton = new QPushButton(QStringLiteral("Rename Folder…"), &dialog);
    auto* deleteFolderButton = new QPushButton(QStringLiteral("Delete Folder"), &dialog);
    auto* doneButton = new QPushButton(QStringLiteral("Done"), &dialog);
    doneButton->setDefault(true);
    buttons->addWidget(addButton);
    buttons->addWidget(editButton);
    buttons->addWidget(deleteButton);
    buttons->addWidget(newFolderButton);
    buttons->addWidget(renameFolderButton);
    buttons->addWidget(deleteFolderButton);
    buttons->addStretch(1);
    buttons->addWidget(doneButton);
    outer->addLayout(buttons);

    std::string currentFolder = BookmarkStore::kBookmarksBarId;

    auto refreshList = [&]() {
        list->clear();
        std::vector<Bookmark> items = ctx.bookmarks.bookmarksIn(currentFolder);
        for (const auto& bookmark : items) {
            QString title = QString::fromStdString(bookmark.title.empty() ? bookmark.url : bookmark.title);
            auto* item = new QListWidgetItem(listIcon(ctx, bookmark.title, bookmark.url), title + "\n" + QString::fromStdString(bookmark.url));
            item->setData(Qt::UserRole, QString::fromStdString(bookmark.id));
            item->setData(Qt::UserRole + 1, QString::fromStdString(bookmark.url));
            list->addItem(item);
        }
        if (items.empty())
            list->addItem(QStringLiteral("No bookmarks in this folder."));
        const BookmarkFolder* folder = ctx.bookmarks.folder(currentFolder);
        folderLabel->setText(currentFolder == BookmarkStore::kBookmarksBarId ? QStringLiteral("Bookmarks Bar")
                                                                               : (currentFolder.empty() ? QStringLiteral("Bookmarks") : QString::fromStdString(folder ? folder->title : currentFolder)));
    };

    std::function<void(QTreeWidgetItem*, const std::string&)> addChildren = [&](QTreeWidgetItem* parentItem, const std::string& parentId) {
        for (const auto& folderId : ctx.bookmarks.childFolders(parentId)) {
            const BookmarkFolder* folder = ctx.bookmarks.folder(folderId);
            if (!folder)
                continue;
            auto* item = new QTreeWidgetItem(parentItem, QStringList(QString::fromStdString(folder->title)));
            item->setIcon(0, makeIcon(IconKind::Folder, QColor(100, 100, 110), 16));
            item->setData(0, Qt::UserRole, QString::fromStdString(folder->id));
            addChildren(item, folderId);
        }
    };
    std::function<void()> rebuildTree = [&]() {
        tree->clear();
        auto* barItem = new QTreeWidgetItem(tree, QStringList(QStringLiteral("Bookmarks Bar")));
        barItem->setIcon(0, makeIcon(IconKind::Folder, QColor(100, 100, 110), 16));
        barItem->setData(0, Qt::UserRole, QString::fromLatin1(BookmarkStore::kBookmarksBarId));
        addChildren(barItem, BookmarkStore::kBookmarksBarId);
        auto* topItem = new QTreeWidgetItem(tree, QStringList(QStringLiteral("Other Bookmarks")));
        topItem->setIcon(0, makeIcon(IconKind::Folder, QColor(100, 100, 110), 16));
        topItem->setData(0, Qt::UserRole, QString());
        addChildren(topItem, std::string());
        tree->expandAll();
    };
    rebuildTree();
    auto selectFolder = [&](const std::string& folderId) {
        for (int i = 0; i < tree->topLevelItemCount(); ++i) {
            QTreeWidgetItem* top = tree->topLevelItem(i);
            if (top->data(0, Qt::UserRole).toString().toStdString() == folderId) {
                tree->setCurrentItem(top);
                return;
            }
        }
    };
    selectFolder(currentFolder);
    refreshList();

    QObject::connect(tree, &QTreeWidget::currentItemChanged, &dialog, [&](QTreeWidgetItem* current, QTreeWidgetItem*) {
        if (!current)
            return;
        currentFolder = current->data(0, Qt::UserRole).toString().toStdString();
        refreshList();
    });

    auto selectedBookmarkId = [&]() -> std::string {
        QListWidgetItem* item = list->currentItem();
        if (!item)
            return std::string();
        return item->data(Qt::UserRole).toString().toStdString();
    };

    QObject::connect(list, &QListWidget::itemDoubleClicked, &dialog, [&](QListWidgetItem* item) {
        std::string url = item->data(Qt::UserRole + 1).toString().toStdString();
        if (url.empty())
            return;
        if (openUrl)
            openUrl(url);
        dialog.accept();
    });

    QObject::connect(addButton, &QPushButton::clicked, &dialog, [&]() {
        bool ok = false;
        QString title = QInputDialog::getText(&dialog, QStringLiteral("Add Bookmark"), QStringLiteral("Title:"), QLineEdit::Normal, QString::fromStdString(currentTitle), &ok);
        if (!ok)
            return;
        QString url = QInputDialog::getText(&dialog, QStringLiteral("Add Bookmark"), QStringLiteral("Address:"), QLineEdit::Normal, QString::fromStdString(currentUrl), &ok);
        if (!ok || url.trimmed().isEmpty())
            return;
        ctx.bookmarks.addBookmark(url.trimmed().toStdString(), title.trimmed().isEmpty() ? url.trimmed().toStdString() : title.trimmed().toStdString(), currentFolder);
        ctx.bookmarks.save();
        refreshList();
    });
    QObject::connect(editButton, &QPushButton::clicked, &dialog, [&]() {
        std::string id = selectedBookmarkId();
        const Bookmark* bookmark = id.empty() ? nullptr : ctx.bookmarks.bookmark(id);
        if (!bookmark)
            return;
        bool ok = false;
        QString title = QInputDialog::getText(&dialog, QStringLiteral("Edit Bookmark"), QStringLiteral("Title:"), QLineEdit::Normal, QString::fromStdString(bookmark->title), &ok);
        if (!ok)
            return;
        QString url = QInputDialog::getText(&dialog, QStringLiteral("Edit Bookmark"), QStringLiteral("Address:"), QLineEdit::Normal, QString::fromStdString(bookmark->url), &ok);
        if (!ok || url.trimmed().isEmpty())
            return;
        ctx.bookmarks.updateBookmark(id, title.trimmed().toStdString(), url.trimmed().toStdString());
        ctx.bookmarks.save();
        refreshList();
    });
    QObject::connect(deleteButton, &QPushButton::clicked, &dialog, [&]() {
        std::string id = selectedBookmarkId();
        if (id.empty())
            return;
        ctx.bookmarks.removeBookmark(id);
        ctx.bookmarks.save();
        refreshList();
    });
    QObject::connect(newFolderButton, &QPushButton::clicked, &dialog, [&]() {
        bool ok = false;
        QString title = QInputDialog::getText(&dialog, QStringLiteral("New Folder"), QStringLiteral("Folder name:"), QLineEdit::Normal, QStringLiteral("New Folder"), &ok);
        if (!ok || title.trimmed().isEmpty())
            return;
        ctx.bookmarks.addFolder(title.trimmed().toStdString(), currentFolder);
        ctx.bookmarks.save();
        rebuildTree();
        refreshList();
    });
    QObject::connect(renameFolderButton, &QPushButton::clicked, &dialog, [&]() {
        if (currentFolder == BookmarkStore::kBookmarksBarId || currentFolder.empty()) {
            QMessageBox::information(&dialog, QStringLiteral("Rename Folder"), QStringLiteral("The built-in bookmark folders cannot be renamed."));
            return;
        }
        const BookmarkFolder* folder = ctx.bookmarks.folder(currentFolder);
        if (!folder)
            return;
        bool ok = false;
        QString title = QInputDialog::getText(&dialog, QStringLiteral("Rename Folder"), QStringLiteral("Folder name:"), QLineEdit::Normal, QString::fromStdString(folder->title), &ok);
        if (!ok || title.trimmed().isEmpty())
            return;
        ctx.bookmarks.renameFolder(currentFolder, title.trimmed().toStdString());
        ctx.bookmarks.save();
        rebuildTree();
        refreshList();
    });
    QObject::connect(deleteFolderButton, &QPushButton::clicked, &dialog, [&]() {
        if (currentFolder == BookmarkStore::kBookmarksBarId || currentFolder.empty()) {
            QMessageBox::information(&dialog, QStringLiteral("Delete Folder"), QStringLiteral("The built-in bookmark folders cannot be deleted."));
            return;
        }
        if (!ctx.bookmarks.childFolders(currentFolder).empty() || !ctx.bookmarks.bookmarksIn(currentFolder).empty()) {
            QMessageBox::information(&dialog, QStringLiteral("Delete Folder"), QStringLiteral("Move or delete the bookmarks and subfolders in this folder first."));
            return;
        }
        if (QMessageBox::question(&dialog, QStringLiteral("Delete Folder"), QStringLiteral("Delete this folder?")) != QMessageBox::Yes)
            return;
        ctx.bookmarks.removeFolder(currentFolder);
        ctx.bookmarks.save();
        currentFolder = BookmarkStore::kBookmarksBarId;
        rebuildTree();
        selectFolder(currentFolder);
        refreshList();
    });
    QObject::connect(doneButton, &QPushButton::clicked, &dialog, [&]() { dialog.accept(); });

    dialog.exec();
}

// ---------------------------------------------------------------------------------------------
// Reading list
// ---------------------------------------------------------------------------------------------

void dialogs::showReadingList(QWidget* parent, AppContext& ctx, const std::function<void(const std::string&)>& openUrl)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(QStringLiteral("Reading List"));
    dialog.resize(720, 520);
    auto* layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(8);
    auto* list = new QListWidget(&dialog);
    list->setAlternatingRowColors(true);
    layout->addWidget(list, 1);
    auto* buttons = new QHBoxLayout;
    auto* openButton = new QPushButton(QStringLiteral("Open"), &dialog);
    auto* toggleButton = new QPushButton(QStringLiteral("Mark Read / Unread"), &dialog);
    auto* removeButton = new QPushButton(QStringLiteral("Remove"), &dialog);
    auto* doneButton = new QPushButton(QStringLiteral("Done"), &dialog);
    doneButton->setDefault(true);
    buttons->addWidget(openButton);
    buttons->addWidget(toggleButton);
    buttons->addWidget(removeButton);
    buttons->addStretch(1);
    buttons->addWidget(doneButton);
    layout->addLayout(buttons);

    std::string pendingUrl;
    auto populate = [&]() {
        list->clear();
        std::vector<ReadingItem> items = ctx.bookmarks.readingList();
        for (auto it = items.rbegin(); it != items.rend(); ++it) {
            const ReadingItem& entry = *it;
            QString title = QString::fromStdString(entry.title.empty() ? entry.url : entry.title);
            QString text = title + "\n" + QString::fromStdString(entry.url);
            if (!entry.excerpt.empty())
                text += "\n" + QString::fromStdString(entry.excerpt);
            auto* item = new QListWidgetItem(listIcon(ctx, entry.title, entry.url), text);
            item->setData(Qt::UserRole, QString::fromStdString(entry.id));
            item->setData(Qt::UserRole + 1, QString::fromStdString(entry.url));
            QFont font = item->font();
            font.setBold(!entry.read);
            item->setFont(font);
            item->setToolTip(entry.read ? QStringLiteral("Read") : QStringLiteral("Unread"));
            list->addItem(item);
        }
        if (items.empty())
            list->addItem(QStringLiteral("Your Reading List is empty. Press the shortcut or use the Share menu to save pages for later."));
    };
    populate();

    auto selectedId = [&]() -> std::string {
        QListWidgetItem* item = list->currentItem();
        return item ? item->data(Qt::UserRole).toString().toStdString() : std::string();
    };
    QObject::connect(list, &QListWidget::itemDoubleClicked, &dialog, [&](QListWidgetItem* item) {
        std::string url = item->data(Qt::UserRole + 1).toString().toStdString();
        if (url.empty())
            return;
        pendingUrl = url;
        dialog.accept();
    });
    QObject::connect(openButton, &QPushButton::clicked, &dialog, [&]() {
        QListWidgetItem* item = list->currentItem();
        if (!item)
            return;
        std::string url = item->data(Qt::UserRole + 1).toString().toStdString();
        if (url.empty())
            return;
        pendingUrl = url;
        dialog.accept();
    });
    QObject::connect(toggleButton, &QPushButton::clicked, &dialog, [&]() {
        std::string id = selectedId();
        const ReadingItem* entry = id.empty() ? nullptr : ctx.bookmarks.readingItem(id);
        if (!entry)
            return;
        ctx.bookmarks.setReadingItemRead(id, !entry->read);
        ctx.bookmarks.save();
        populate();
    });
    QObject::connect(removeButton, &QPushButton::clicked, &dialog, [&]() {
        std::string id = selectedId();
        if (id.empty())
            return;
        ctx.bookmarks.removeFromReadingList(id);
        ctx.bookmarks.save();
        populate();
    });
    QObject::connect(doneButton, &QPushButton::clicked, &dialog, [&]() { dialog.accept(); });

    dialog.exec();
    if (!pendingUrl.empty() && openUrl)
        openUrl(pendingUrl);
}

// ---------------------------------------------------------------------------------------------
// Preferences
// ---------------------------------------------------------------------------------------------

PreferencesDialog::PreferencesDialog(QWidget* parent, AppContext& ctx, std::function<std::string()> currentUrl)
    : QDialog(parent)
    , ctx_(ctx)
    , currentUrl_(std::move(currentUrl))
{
    setWindowTitle(QStringLiteral("Settings"));
    resize(860, 640);
    setMinimumSize(760, 540);
    auto* outer = new QHBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    auto* categories = new QListWidget(this);
    categories->setObjectName("prefCategories");
    categories->setFixedWidth(180);
    categories->addItems({ QStringLiteral("General"), QStringLiteral("Privacy & Security"), QStringLiteral("AutoFill"), QStringLiteral("Extensions"), QStringLiteral("Shortcuts") });
    outer->addWidget(categories);

    auto* right = new QVBoxLayout;
    right->setContentsMargins(16, 14, 16, 12);
    right->setSpacing(10);
    auto* stack = new QStackedWidget(this);
    stack->addWidget(buildGeneralPage());
    stack->addWidget(buildPrivacyPage());
    stack->addWidget(buildAutofillPage());
    stack->addWidget(buildExtensionsPage());
    stack->addWidget(buildShortcutsPage());
    right->addWidget(stack, 1);

    auto* buttons = new QHBoxLayout;
    buttons->addStretch(1);
    auto* cancelButton = new QPushButton(QStringLiteral("Cancel"), this);
    auto* okButton = new QPushButton(QStringLiteral("OK"), this);
    okButton->setDefault(true);
    buttons->addWidget(cancelButton);
    buttons->addWidget(okButton);
    right->addLayout(buttons);
    outer->addLayout(right, 1);

    connect(categories, &QListWidget::currentRowChanged, this, [stack](int row) {
        if (row >= 0)
            stack->setCurrentIndex(row);
    });
    categories->setCurrentRow(0);
    connect(okButton, &QPushButton::clicked, this, [this]() { accept(); });
    connect(cancelButton, &QPushButton::clicked, this, [this]() { reject(); });
}

QWidget* PreferencesDialog::buildGeneralPage()
{
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(10);

    auto* homeGroup = new QGroupBox(QStringLiteral("Homepage"), page);
    auto* homeLayout = new QVBoxLayout(homeGroup);
    homepage_ = new QLineEdit(QString::fromStdString(ctx_.settings.homepage), homeGroup);
    homepage_->setPlaceholderText(QStringLiteral("about:start or a web address"));
    auto* useStart = new QPushButton(QStringLiteral("Start Page"), homeGroup);
    auto* useCurrent = new QPushButton(QStringLiteral("Current Page"), homeGroup);
    homeLayout->addWidget(homepage_);
    homeLayout->addWidget(rowWithStretch({ useStart, useCurrent, hintLabel(QStringLiteral("about:start opens the built-in Start Page with Top Sites."), homeGroup) }));
    connect(useStart, &QPushButton::clicked, this, [this]() { homepage_->setText(QStringLiteral("about:start")); });
    connect(useCurrent, &QPushButton::clicked, this, [this]() {
        std::string url = currentUrl_ ? currentUrl_() : std::string();
        if (!url.empty())
            homepage_->setText(QString::fromStdString(url));
    });
    layout->addWidget(homeGroup);

    auto* searchGroup = new QGroupBox(QStringLiteral("Search"), page);
    auto* searchLayout = new QVBoxLayout(searchGroup);
    searchEngine_ = new QComboBox(searchGroup);
    searchEngine_->addItems({ QStringLiteral("Google"), QStringLiteral("DuckDuckGo"), QStringLiteral("Bing"), QStringLiteral("Brave Search"), QStringLiteral("Ecosia"), QStringLiteral("Startpage") });
    searchEngine_->setCurrentIndex(static_cast<int>(ctx_.settings.searchEngine));
    searchLayout->addWidget(rowWithStretch({ new QLabel(QStringLiteral("Search engine:"), searchGroup), searchEngine_ }));
    searchLayout->addWidget(hintLabel(QStringLiteral("The smart search field searches with this engine when the text is not a web address."), searchGroup));
    layout->addWidget(searchGroup);

    auto* downloadGroup = new QGroupBox(QStringLiteral("Downloads"), page);
    auto* downloadLayout = new QVBoxLayout(downloadGroup);
    downloadDir_ = new QLineEdit(QString::fromStdString(ctx_.settings.downloadDirectory), downloadGroup);
    downloadDir_->setPlaceholderText(QString::fromStdString(ctx_.paths.downloadsDirDefault));
    auto* chooseDir = new QPushButton(QStringLiteral("Choose…"), downloadGroup);
    downloadLayout->addWidget(rowWithStretch({ new QLabel(QStringLiteral("Save files to:"), downloadGroup), downloadDir_, chooseDir }));
    askWhereToSave_ = new QCheckBox(QStringLiteral("Ask where to save each file before downloading"), downloadGroup);
    askWhereToSave_->setChecked(ctx_.settings.askWhereToSave);
    downloadLayout->addWidget(askWhereToSave_);
    downloadLayout->addWidget(hintLabel(QStringLiteral("Leave the folder empty to use the system Downloads folder."), downloadGroup));
    connect(chooseDir, &QPushButton::clicked, this, [this, downloadDir = downloadDir_]() {
        QString start = downloadDir->text().trimmed().isEmpty() ? QString::fromStdString(ctx_.paths.downloadsDirDefault) : downloadDir->text().trimmed();
        QString dir = QFileDialog::getExistingDirectory(this, QStringLiteral("Choose Download Folder"), start);
        if (!dir.isEmpty())
            downloadDir->setText(dir);
    });
    layout->addWidget(downloadGroup);

    auto* startupGroup = new QGroupBox(QStringLiteral("Tabs & Appearance"), page);
    auto* startupLayout = new QVBoxLayout(startupGroup);
    restoreSession_ = new QCheckBox(QStringLiteral("Reopen tabs from the last session when the browser starts"), startupGroup);
    restoreSession_->setChecked(ctx_.settings.restoreSession);
    showFullUrl_ = new QCheckBox(QStringLiteral("Show the full website address in the smart search field"), startupGroup);
    showFullUrl_->setChecked(ctx_.settings.showFullUrl);
    bookmarksBar_ = new QCheckBox(QStringLiteral("Show the Bookmarks Bar"), startupGroup);
    bookmarksBar_->setChecked(ctx_.settings.bookmarksBarVisible);
    startupLayout->addWidget(restoreSession_);
    startupLayout->addWidget(showFullUrl_);
    startupLayout->addWidget(bookmarksBar_);
    layout->addWidget(startupGroup);

    auto* userAgentGroup = new QGroupBox(QStringLiteral("Custom User Agent"), page);
    auto* userAgentLayout = new QVBoxLayout(userAgentGroup);
    userAgent_ = new QLineEdit(QString::fromStdString(ctx_.settings.userAgent), userAgentGroup);
    userAgent_->setPlaceholderText(QStringLiteral("Default WebKit user agent"));
    userAgentLayout->addWidget(userAgent_);
    userAgentLayout->addWidget(hintLabel(QStringLiteral("Leave empty to use the WebKit default. The value is sent as the User-Agent header and returned by navigator.userAgent. It applies to open tabs when you click OK."), userAgentGroup));
    layout->addWidget(userAgentGroup);

    auto* readerGroup = new QGroupBox(QStringLiteral("Reader"), page);
    auto* readerLayout = new QVBoxLayout(readerGroup);
    readerTheme_ = new QComboBox(readerGroup);
    readerTheme_->addItem(QStringLiteral("White"), QStringLiteral("light"));
    readerTheme_->addItem(QStringLiteral("Sepia"), QStringLiteral("sepia"));
    readerTheme_->addItem(QStringLiteral("Dark"), QStringLiteral("dark"));
    int themeIndex = readerTheme_->findData(QString::fromStdString(ctx_.settings.readerTheme));
    readerTheme_->setCurrentIndex(themeIndex >= 0 ? themeIndex : 0);
    readerFontSize_ = new QSpinBox(readerGroup);
    readerFontSize_->setRange(70, 200);
    readerFontSize_->setSingleStep(10);
    readerFontSize_->setSuffix(QStringLiteral("%"));
    readerFontSize_->setValue(ctx_.settings.readerFontSize);
    readerLayout->addWidget(rowWithStretch({ new QLabel(QStringLiteral("Theme:"), readerGroup), readerTheme_, new QLabel(QStringLiteral("Text size:"), readerGroup), readerFontSize_ }));
    layout->addWidget(readerGroup);
    layout->addStretch(1);
    return page;
}

QWidget* PreferencesDialog::buildPrivacyPage()
{
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(10);

    auto* group = new QGroupBox(QStringLiteral("Privacy & Security"), page);
    auto* groupLayout = new QVBoxLayout(group);
    blockPopups_ = new QCheckBox(QStringLiteral("Block pop-up windows"), group);
    blockPopups_->setChecked(ctx_.settings.blockPopups);
    blockCrossSite_ = new QCheckBox(QStringLiteral("Prevent cross-site tracking"), group);
    blockCrossSite_->setChecked(ctx_.settings.blockCrossSiteTracking);
    blockCrossSite_->setToolTip(QStringLiteral("Uses WebKit's native tracking prevention (ITP) where the WebKit port exposes it. macOS and iOS apply WebKit's built-in tracking prevention."));
    contentBlocker_ = new QCheckBox(QStringLiteral("Block ads and trackers (content blocker + filter lists)"), group);
    contentBlocker_->setToolTip(QStringLiteral("GWB Shield: built-in uBlock Origin inspired blocker. Compiles the built-in list, downloaded EasyList/EasyPrivacy/uBO lists and <data folder>/filters/*.txt into native WebKit content-blocker rules. Configure it from the shield button in the address bar."));
    contentBlocker_->setChecked(ctx_.settings.enableContentBlocker);
    enableJs_ = new QCheckBox(QStringLiteral("Enable JavaScript"), group);
    enableJs_->setChecked(ctx_.settings.enableJavaScript);
    clearOnExit_ = new QCheckBox(QStringLiteral("Clear history and website data when quitting"), group);
    clearOnExit_->setChecked(ctx_.settings.clearOnExit);
    groupLayout->addWidget(blockPopups_);
    groupLayout->addWidget(blockCrossSite_);
    groupLayout->addWidget(contentBlocker_);
    groupLayout->addWidget(enableJs_);
    groupLayout->addWidget(clearOnExit_);
    layout->addWidget(group);

    auto* note = hintLabel(QStringLiteral("Pop-ups opened without a click are blocked. When a pop-up is blocked, an icon appears at the right of the smart search field; click it to show the blocked page in a new tab.\n\n"
                                          "GWB Shield is the built-in ad and tracker blocker, inspired by uBlock Origin. It compiles the built-in list in the resources folder, any filter lists you download (EasyList, EasyPrivacy, uBlock Origin lists) or install with extensions, and <data folder>/filters/*.txt into one native WebKit content filter; main-frame navigations are checked as well. Click the shield button in the address bar for the per-site switch, rule counts, custom filters and the allowlist.\n\n"
                                          "Use File > Import Cookies from Firefox… to copy the cookies of your Firefox profile (cookies.sqlite, including its -wal file while Firefox is running) into GWB so you stay signed in."),
        page);
    layout->addWidget(note);
    layout->addStretch(1);
    return page;
}

QWidget* PreferencesDialog::buildAutofillPage()
{
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(10);

    autofill_ = new QCheckBox(QStringLiteral("Enable AutoFill"), page);
    autofill_->setChecked(ctx_.settings.autofillEnabled);
    layout->addWidget(autofill_);

    auto* topRow = new QHBoxLayout;
    profileCombo_ = new QComboBox(page);
    profileCombo_->setMinimumWidth(180);
    auto* newButton = new QPushButton(QStringLiteral("New"), page);
    auto* deleteButton = new QPushButton(QStringLiteral("Delete"), page);
    auto* defaultButton = new QPushButton(QStringLiteral("Set Default"), page);
    topRow->addWidget(new QLabel(QStringLiteral("Profile:"), page));
    topRow->addWidget(profileCombo_);
    topRow->addWidget(newButton);
    topRow->addWidget(deleteButton);
    topRow->addWidget(defaultButton);
    topRow->addStretch(1);
    layout->addLayout(topRow);

    auto* form = new QFormLayout;
    form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
    form->setHorizontalSpacing(10);
    form->setVerticalSpacing(7);
    auto makeField = [&](const QString& label, QLineEdit*& target) {
        target = new QLineEdit(page);
        form->addRow(label, target);
    };
    makeField(QStringLiteral("Label (e.g. Home):"), profileLabel_);
    makeField(QStringLiteral("Full name:"), profileName_);
    makeField(QStringLiteral("Email:"), profileEmail_);
    makeField(QStringLiteral("Phone:"), profilePhone_);
    makeField(QStringLiteral("Organization:"), profileOrg_);
    makeField(QStringLiteral("Address:"), profileAddress_);
    makeField(QStringLiteral("City:"), profileCity_);
    makeField(QStringLiteral("Postal code:"), profilePostal_);
    makeField(QStringLiteral("Country:"), profileCountry_);
    layout->addLayout(form);

    auto* saveRow = new QHBoxLayout;
    auto* saveButton = new QPushButton(QStringLiteral("Save Profile"), page);
    saveButton->setDefault(true);
    std::string shortcut = util::toLower(ctx_.settings.shortcutFor("autofill"));
    saveRow->addWidget(saveButton);
    saveRow->addWidget(hintLabel(QStringLiteral("AutoFill (%1) fills the default profile into forms on the current page.").arg(QString::fromStdString(displayShortcut(ctx_.settings.shortcutFor("autofill"), ctx_.platformName()))), page), 1);
    layout->addLayout(saveRow);
    layout->addStretch(1);

    auto loadProfile = [this]() {
        std::string id = profileCombo_->currentIndex() >= 0 ? profileCombo_->currentData().toString().toStdString() : std::string();
        editingProfileId_ = id;
        const AutofillProfile* profile = id.empty() ? nullptr : ctx_.autofill.find(id);
        QLineEdit* fields[] = { profileLabel_, profileName_, profileEmail_, profilePhone_, profileOrg_, profileAddress_, profileCity_, profilePostal_, profileCountry_ };
        for (QLineEdit* field : fields)
            field->clear();
        if (!profile)
            return;
        profileLabel_->setText(QString::fromStdString(profile->label));
        profileName_->setText(QString::fromStdString(profile->fullName));
        profileEmail_->setText(QString::fromStdString(profile->email));
        profilePhone_->setText(QString::fromStdString(profile->phone));
        profileOrg_->setText(QString::fromStdString(profile->organization));
        profileAddress_->setText(QString::fromStdString(profile->addressLine));
        profileCity_->setText(QString::fromStdString(profile->city));
        profilePostal_->setText(QString::fromStdString(profile->postalCode));
        profileCountry_->setText(QString::fromStdString(profile->country));
    };
    auto refreshCombo = [this, loadProfile](const std::string& selectId) {
        QSignalBlocker blocker(profileCombo_);
        profileCombo_->clear();
        const std::string& defaultId = ctx_.autofill.defaultProfileId();
        int selectIndex = -1;
        int index = 0;
        for (const auto& profile : ctx_.autofill.profiles()) {
            QString label = QString::fromStdString(profile.label.empty() ? (profile.fullName.empty() ? profile.email : profile.fullName) : profile.label);
            if (profile.id == defaultId)
                label += QStringLiteral("  (default)");
            profileCombo_->addItem(label, QString::fromStdString(profile.id));
            if (profile.id == selectId || (selectId.empty() && profile.id == defaultId))
                selectIndex = index;
            ++index;
        }
        if (profileCombo_->count() == 0) {
            profileCombo_->addItem(QStringLiteral("(no profile yet)"), QString());
            selectIndex = 0;
        }
        profileCombo_->setCurrentIndex(selectIndex >= 0 ? selectIndex : 0);
        loadProfile();
    };
    refreshCombo(std::string());

    connect(profileCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [loadProfile](int) { loadProfile(); });
    connect(newButton, &QPushButton::clicked, this, [this, loadProfile]() {
        QSignalBlocker blocker(profileCombo_);
        profileCombo_->setCurrentIndex(-1);
        blocker.unblock();
        editingProfileId_.clear();
        QLineEdit* fields[] = { profileLabel_, profileName_, profileEmail_, profilePhone_, profileOrg_, profileAddress_, profileCity_, profilePostal_, profileCountry_ };
        for (QLineEdit* field : fields)
            field->clear();
        profileLabel_->setFocus();
    });
    connect(saveButton, &QPushButton::clicked, this, [this, refreshCombo]() {
        AutofillProfile profile;
        profile.id = editingProfileId_;
        profile.label = profileLabel_->text().trimmed().toStdString();
        profile.fullName = profileName_->text().trimmed().toStdString();
        profile.email = profileEmail_->text().trimmed().toStdString();
        profile.phone = profilePhone_->text().trimmed().toStdString();
        profile.organization = profileOrg_->text().trimmed().toStdString();
        profile.addressLine = profileAddress_->text().trimmed().toStdString();
        profile.city = profileCity_->text().trimmed().toStdString();
        profile.postalCode = profilePostal_->text().trimmed().toStdString();
        profile.country = profileCountry_->text().trimmed().toStdString();
        if (profile.empty()) {
            QMessageBox::information(this, QStringLiteral("AutoFill"), QStringLiteral("Fill in at least one field before saving the profile."));
            return;
        }
        if (editingProfileId_.empty()) {
            std::string id = ctx_.autofill.addProfile(profile);
            editingProfileId_ = id;
            if (ctx_.autofill.defaultProfileId().empty())
                ctx_.autofill.setDefaultProfile(id);
        } else {
            ctx_.autofill.updateProfile(profile);
        }
        ctx_.autofill.save();
        refreshCombo(editingProfileId_);
    });
    connect(deleteButton, &QPushButton::clicked, this, [this, refreshCombo]() {
        if (editingProfileId_.empty())
            return;
        if (QMessageBox::question(this, QStringLiteral("AutoFill"), QStringLiteral("Delete this AutoFill profile?")) != QMessageBox::Yes)
            return;
        ctx_.autofill.removeProfile(editingProfileId_);
        ctx_.autofill.save();
        editingProfileId_.clear();
        refreshCombo(std::string());
    });
    connect(defaultButton, &QPushButton::clicked, this, [this, refreshCombo]() {
        if (editingProfileId_.empty())
            return;
        ctx_.autofill.setDefaultProfile(editingProfileId_);
        ctx_.autofill.save();
        refreshCombo(editingProfileId_);
    });
    return page;
}

QWidget* PreferencesDialog::buildExtensionsPage()
{
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(10);

    enableExtensions_ = new QCheckBox(QStringLiteral("Enable extensions"), page);
    enableExtensions_->setChecked(ctx_.settings.enableExtensions);
    layout->addWidget(enableExtensions_);
    layout->addWidget(hintLabel(QStringLiteral("Manifest V2 extensions run on the built-in chrome.* compatibility layer: runtime messaging, storage, tabs, browserAction/pageAction, i18n, content scripts and webRequest blocking filters. Extensions are loaded from unpacked folders that contain a manifest.json."), page));

    extensionList_ = new QListWidget(page);
    extensionList_->setAlternatingRowColors(true);
    extensionList_->setMinimumHeight(180);
    layout->addWidget(extensionList_, 1);

    auto* buttons = new QHBoxLayout;
    auto* installButton = new QPushButton(QStringLiteral("Install from Folder…"), page);
    auto* samplesButton = new QPushButton(QStringLiteral("Add Bundled Samples"), page);
    auto* removeButton = new QPushButton(QStringLiteral("Remove"), page);
    buttons->addWidget(installButton);
    buttons->addWidget(samplesButton);
    buttons->addWidget(removeButton);
    buttons->addStretch(1);
    layout->addLayout(buttons);
    extensionInfo_ = hintLabel(QString(), page);
    layout->addWidget(extensionInfo_);

    refreshExtensions();

    connect(extensionList_, &QListWidget::itemChanged, this, [this](QListWidgetItem* item) {
        std::string id = item->data(Qt::UserRole).toString().toStdString();
        bool enabled = item->checkState() == Qt::Checked;
        if (ctx_.extensions->setEnabled(id, enabled)) {
            extensionsChanged_ = true;
            extensionInfo_->setText(QStringLiteral("%1 extension(s) installed, %2 enabled.").arg(ctx_.extensions->list().size()).arg(ctx_.extensions->enabledCount()));
        }
    });
    connect(installButton, &QPushButton::clicked, this, [this]() {
        QString dir = QFileDialog::getExistingDirectory(this, QStringLiteral("Install Extension (folder with manifest.json)"));
        if (dir.isEmpty())
            return;
        std::string error;
        if (ctx_.extensions->installFromDirectory(dir.toStdString(), &error)) {
            extensionsChanged_ = true;
            refreshExtensions();
        } else {
            QMessageBox::warning(this, QStringLiteral("Install Extension"), QString::fromStdString(error.empty() ? "The extension could not be installed." : error));
        }
    });
    connect(samplesButton, &QPushButton::clicked, this, [this]() {
        QDir samples(QString::fromStdString(util::pathJoin(ctx_.paths.resourcesDir, "extensions")));
        int installed = 0;
        for (const QString& entry : samples.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            QString dir = samples.absoluteFilePath(entry);
            if (!QFileInfo::exists(dir + "/manifest.json"))
                continue;
            std::string error;
            if (ctx_.extensions->installFromDirectory(dir.toStdString(), &error)) {
                ++installed;
                extensionsChanged_ = true;
            }
        }
        if (installed == 0)
            QMessageBox::information(this, QStringLiteral("Sample Extensions"), QStringLiteral("No bundled sample extensions were found in:\n%1").arg(samples.absolutePath()));
        else
            refreshExtensions();
    });
    connect(removeButton, &QPushButton::clicked, this, [this]() {
        QListWidgetItem* item = extensionList_->currentItem();
        if (!item)
            return;
        std::string id = item->data(Qt::UserRole).toString().toStdString();
        const browser::ExtensionRecord* record = ctx_.extensions->find(id);
        QString name = record ? QString::fromStdString(record->manifest.name) : QString::fromStdString(id);
        if (QMessageBox::question(this, QStringLiteral("Remove Extension"), QStringLiteral("Remove “%1”? Its extension storage is kept in the extension state file.").arg(name)) != QMessageBox::Yes)
            return;
        ctx_.extensions->uninstall(id);
        extensionsChanged_ = true;
        refreshExtensions();
    });
    return page;
}

void PreferencesDialog::refreshExtensions()
{
    QSignalBlocker blocker(extensionList_);
    extensionList_->clear();
    for (const browser::ExtensionRecord* record : ctx_.extensions->list()) {
        const auto& manifest = record->manifest;
        QString text = QString::fromStdString(manifest.name);
        if (!manifest.version.empty())
            text += QStringLiteral("  ") + QString::fromStdString(manifest.version);
        if (!manifest.description.empty())
            text += QStringLiteral("\n") + QString::fromStdString(manifest.description);
        auto* item = new QListWidgetItem(text, extensionList_);
        item->setData(Qt::UserRole, QString::fromStdString(manifest.id));
        item->setToolTip(QStringLiteral("ID: %1\nFolder: %2").arg(QString::fromStdString(manifest.id), QString::fromStdString(manifest.directory)));
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(record->enabled ? Qt::Checked : Qt::Unchecked);
        QString icon = QString::fromStdString(manifest.iconPath());
        if (!icon.isEmpty()) {
            QPixmap pix(QString::fromStdString(util::pathJoin(manifest.directory, icon.toStdString())));
            if (!pix.isNull())
                item->setIcon(QIcon(pix));
        }
    }
    extensionInfo_->setText(QStringLiteral("%1 extension(s) installed, %2 enabled. Installed extensions live in %3.")
            .arg(ctx_.extensions->list().size())
            .arg(ctx_.extensions->enabledCount())
            .arg(QString::fromStdString(ctx_.extensions->extensionsDir())));
}

QWidget* PreferencesDialog::buildShortcutsPage()
{
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    layout->addWidget(hintLabel(QStringLiteral("Click a shortcut field and press the new key combination. Changes apply when you click OK. "
                                               "On macOS the Command key is used wherever other platforms use Ctrl."),
        page));
    shortcutList_ = new QListWidget(page);
    layout->addWidget(shortcutList_, 1);
    for (const auto& action : shortcutActions()) {
        auto* item = new QListWidgetItem(shortcutList_);
        auto* row = new QWidget(shortcutList_);
        auto* rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(6, 3, 6, 3);
        rowLayout->setSpacing(8);
        auto* label = new QLabel(QString::fromStdString(action.label), row);
        label->setMinimumWidth(210);
        auto* edit = new QKeySequenceEdit(row);
        edit->setKeySequence(QKeySequence(QString::fromStdString(toQtKeySequence(ctx_.settings.shortcutFor(action.id)))));
        edit->setToolTip(QStringLiteral("Default: %1").arg(QString::fromStdString(displayShortcut(action.defaultSpec, ctx_.platformName()))));
        auto* defaultButton = new QToolButton(row);
        defaultButton->setText(QStringLiteral("Default"));
        defaultButton->setToolTip(QStringLiteral("Restore default: %1").arg(QString::fromStdString(displayShortcut(action.defaultSpec, ctx_.platformName()))));
        rowLayout->addWidget(label);
        rowLayout->addWidget(edit);
        rowLayout->addWidget(defaultButton);
        rowLayout->addStretch(1);
        row->setAutoFillBackground(true);
        item->setSizeHint(QSize(100, 40));
        shortcutList_->setItemWidget(item, row);

        const std::string actionId = action.id;
        connect(edit, &QKeySequenceEdit::keySequenceChanged, this, [this, edit, actionId](const QKeySequence& sequence) {
            std::string spec = portableFromQtSequence(sequence);
            if (spec.empty())
                return; // the user cleared the field: keep the previous binding
            if (!isValidShortcut(spec)) {
                QSignalBlocker blocker(edit);
                edit->setKeySequence(QKeySequence(QString::fromStdString(toQtKeySequence(ctx_.settings.shortcutFor(actionId)))));
                return;
            }
            ctx_.settings.setShortcut(actionId, spec);
        });
        connect(defaultButton, &QToolButton::clicked, this, [this, edit, actionId]() {
            ctx_.settings.resetShortcut(actionId);
            QSignalBlocker blocker(edit);
            edit->setKeySequence(QKeySequence(QString::fromStdString(toQtKeySequence(ctx_.settings.shortcutFor(actionId)))));
        });
    }
    auto* restoreAll = new QPushButton(QStringLiteral("Restore All Defaults"), page);
    auto* buttonRow = new QHBoxLayout;
    buttonRow->addWidget(restoreAll);
    buttonRow->addStretch(1);
    layout->addLayout(buttonRow);
    connect(restoreAll, &QPushButton::clicked, this, [this]() {
        ctx_.settings.resetAllShortcuts();
        for (int i = 0; i < shortcutList_->count() && i < static_cast<int>(shortcutActions().size()); ++i) {
            QWidget* row = shortcutList_->itemWidget(shortcutList_->item(i));
            if (!row)
                continue;
            auto* edit = row->findChild<QKeySequenceEdit*>();
            if (!edit)
                continue;
            QSignalBlocker blocker(edit);
            edit->setKeySequence(QKeySequence(QString::fromStdString(toQtKeySequence(ctx_.settings.shortcutFor(shortcutActions()[static_cast<std::size_t>(i)].id)))));
        }
    });
    return page;
}

void PreferencesDialog::accept()
{
    Settings& s = ctx_.settings;
    std::string homepage = homepage_->text().trimmed().toStdString();
    if (homepage.empty())
        homepage = "about:start";
    s.homepage = homepage;
    s.searchEngine = static_cast<SearchEngine>(searchEngine_->currentIndex());
    s.downloadDirectory = downloadDir_->text().trimmed().toStdString();
    s.askWhereToSave = askWhereToSave_->isChecked();
    s.restoreSession = restoreSession_->isChecked();
    s.showFullUrl = showFullUrl_->isChecked();
    s.bookmarksBarVisible = bookmarksBar_->isChecked();
    s.userAgent = browser::sanitizeUserAgent(userAgent_->text().trimmed().toStdString());
    s.readerTheme = readerTheme_->currentData().toString().toStdString();
    s.readerFontSize = readerFontSize_->value();

    s.blockPopups = blockPopups_->isChecked();
    s.blockCrossSiteTracking = blockCrossSite_->isChecked();
    s.enableContentBlocker = contentBlocker_->isChecked();
    s.enableJavaScript = enableJs_->isChecked();
    s.clearOnExit = clearOnExit_->isChecked();
    s.autofillEnabled = autofill_->isChecked();
    s.enableExtensions = enableExtensions_->isChecked();

    ctx_.autofill.save();
    ctx_.saveAll();
    QDialog::accept();
}
