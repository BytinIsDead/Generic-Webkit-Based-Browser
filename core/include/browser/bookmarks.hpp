// Bookmarks (with folders) and the Reading List.
#pragma once

#include <string>
#include <vector>

namespace browser {

struct BookmarkFolder {
    std::string id;
    std::string title;
    std::string parentId; // "" for top level
    int position = 0;
};

struct Bookmark {
    std::string id;
    std::string folderId; // "bar" = bookmarks bar, "" = top level
    std::string title;
    std::string url;
    long long addedAt = 0;
    int position = 0;
};

struct ReadingItem {
    std::string id;
    std::string url;
    std::string title;
    std::string excerpt;
    long long addedAt = 0;
    bool read = false;
};

class BookmarkStore {
public:
    inline static const char* kBookmarksBarId = "bar";

    explicit BookmarkStore(std::string file = std::string(), bool memoryOnly = false);

    void load();
    void save() const;

    // Folders
    const std::vector<BookmarkFolder>& folders() const { return folders_; }
    const BookmarkFolder* folder(const std::string& id) const;
    std::string addFolder(const std::string& title, const std::string& parentId = std::string());
    bool renameFolder(const std::string& id, const std::string& title);
    bool removeFolder(const std::string& id);
    std::vector<std::string> childFolders(const std::string& parentId) const;

    // Bookmarks
    const std::vector<Bookmark>& bookmarks() const { return bookmarks_; }
    const Bookmark* bookmark(const std::string& id) const;
    std::string addBookmark(const std::string& url, const std::string& title, const std::string& folderId = "bar");
    bool updateBookmark(const std::string& id, const std::string& title, const std::string& url);
    bool moveBookmark(const std::string& id, const std::string& folderId);
    bool removeBookmark(const std::string& id);
    std::vector<Bookmark> bookmarksIn(const std::string& folderId) const;
    const Bookmark* findByUrl(const std::string& url) const;
    bool isBookmarked(const std::string& url) const { return findByUrl(url) != nullptr; }
    std::vector<Bookmark> search(const std::string& query) const;
    std::string pathForFolder(const std::string& folderId) const;

    // Reading list
    const std::vector<ReadingItem>& readingList() const { return readingList_; }
    const ReadingItem* readingItem(const std::string& id) const;
    const ReadingItem* readingItemByUrl(const std::string& url) const;
    std::string addToReadingList(const std::string& url, const std::string& title, const std::string& excerpt = std::string());
    bool removeFromReadingList(const std::string& id);
    bool setReadingItemRead(const std::string& id, bool read);
    std::size_t unreadCount() const;

private:
    std::string nextId(const char* prefix, long long& counter) const;

    std::string file_;
    bool memoryOnly_ = false;
    std::vector<BookmarkFolder> folders_;
    std::vector<Bookmark> bookmarks_;
    std::vector<ReadingItem> readingList_;
    long long idCounter_ = 0;
};

} // namespace browser
