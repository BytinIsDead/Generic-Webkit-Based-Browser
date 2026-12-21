#include "browser/bookmarks.hpp"
#include "browser/json.hpp"
#include "browser/url.hpp"
#include "browser/util.hpp"

#include <algorithm>
#include <set>

namespace browser {

BookmarkStore::BookmarkStore(std::string file, bool memoryOnly)
    : file_(std::move(file))
    , memoryOnly_(memoryOnly)
{
    folders_.push_back({ kBookmarksBarId, "Bookmarks Bar", "", 0 });
    if (!memoryOnly_ && !file_.empty())
        load();
}

std::string BookmarkStore::nextId(const char* prefix, long long& counter) const
{
    return std::string(prefix) + std::to_string(++counter);
}

void BookmarkStore::load()
{
    folders_.clear();
    bookmarks_.clear();
    readingList_.clear();
    idCounter_ = 0;
    std::string text;
    if (memoryOnly_ || file_.empty() || !util::readFile(file_, text)) {
        folders_.push_back({ kBookmarksBarId, "Bookmarks Bar", "", 0 });
        return;
    }
    Json root = Json::parse(text);
    if (!root.isObject()) {
        folders_.push_back({ kBookmarksBarId, "Bookmarks Bar", "", 0 });
        return;
    }
    idCounter_ = root.getInt("nextId", 0);
    Json foldersArray = root.getArray("folders");
    for (const Json& item : foldersArray.items()) {
        BookmarkFolder folder;
        folder.id = item.getString("id");
        folder.title = item.getString("title");
        folder.parentId = item.getString("parentId");
        folder.position = static_cast<int>(item.getInt("position"));
        if (!folder.id.empty())
            folders_.push_back(std::move(folder));
    }
    if (!folder(kBookmarksBarId))
        folders_.insert(folders_.begin(), { kBookmarksBarId, "Bookmarks Bar", "", 0 });
    Json bookmarksArray = root.getArray("bookmarks");
    for (const Json& item : bookmarksArray.items()) {
        Bookmark bm;
        bm.id = item.getString("id");
        bm.folderId = item.getString("folderId");
        bm.title = item.getString("title");
        bm.url = item.getString("url");
        bm.addedAt = item.getInt("addedAt");
        bm.position = static_cast<int>(item.getInt("position"));
        if (!bm.id.empty() && !bm.url.empty())
            bookmarks_.push_back(std::move(bm));
    }
    Json readingArray = root.getArray("readingList");
    for (const Json& item : readingArray.items()) {
        ReadingItem ri;
        ri.id = item.getString("id");
        ri.url = item.getString("url");
        ri.title = item.getString("title");
        ri.excerpt = item.getString("excerpt");
        ri.addedAt = item.getInt("addedAt");
        ri.read = item.getBool("read");
        if (!ri.id.empty() && !ri.url.empty())
            readingList_.push_back(std::move(ri));
    }
    auto scan = [&](const std::string& id) {
        std::size_t pos = id.find_first_of("0123456789");
        if (pos != std::string::npos) {
            long long n = std::atoll(id.c_str() + pos);
            if (n > idCounter_)
                idCounter_ = n;
        }
    };
    for (const auto& f : folders_)
        scan(f.id);
    for (const auto& b : bookmarks_)
        scan(b.id);
    for (const auto& r : readingList_)
        scan(r.id);
}

void BookmarkStore::save() const
{
    if (memoryOnly_ || file_.empty())
        return;
    Json root = Json::object();
    root["nextId"] = idCounter_;
    Json folders = Json::array();
    for (const auto& f : folders_) {
        Json item = Json::object();
        item["id"] = f.id;
        item["title"] = f.title;
        item["parentId"] = f.parentId;
        item["position"] = f.position;
        folders.push(std::move(item));
    }
    root["folders"] = std::move(folders);
    Json bookmarks = Json::array();
    for (const auto& b : bookmarks_) {
        Json item = Json::object();
        item["id"] = b.id;
        item["folderId"] = b.folderId;
        item["title"] = b.title;
        item["url"] = b.url;
        item["addedAt"] = b.addedAt;
        item["position"] = b.position;
        bookmarks.push(std::move(item));
    }
    root["bookmarks"] = std::move(bookmarks);
    Json reading = Json::array();
    for (const auto& r : readingList_) {
        Json item = Json::object();
        item["id"] = r.id;
        item["url"] = r.url;
        item["title"] = r.title;
        item["excerpt"] = r.excerpt;
        item["addedAt"] = r.addedAt;
        item["read"] = r.read;
        reading.push(std::move(item));
    }
    root["readingList"] = std::move(reading);
    util::writeFileAtomic(file_, root.dump(1));
}

const BookmarkFolder* BookmarkStore::folder(const std::string& id) const
{
    for (const auto& f : folders_) {
        if (f.id == id)
            return &f;
    }
    return nullptr;
}

std::vector<std::string> BookmarkStore::childFolders(const std::string& parentId) const
{
    std::vector<std::pair<int, std::string>> ordered;
    for (const auto& f : folders_) {
        if (f.parentId == parentId)
            ordered.emplace_back(f.position, f.id);
    }
    std::sort(ordered.begin(), ordered.end());
    std::vector<std::string> result;
    for (const auto& item : ordered)
        result.push_back(item.second);
    return result;
}

std::string BookmarkStore::addFolder(const std::string& title, const std::string& parentId)
{
    BookmarkFolder f;
    f.id = nextId("fd", idCounter_);
    f.title = title.empty() ? "New Folder" : title;
    f.parentId = (parentId == kBookmarksBarId) ? std::string() : parentId;
    if (!f.parentId.empty() && !folder(f.parentId))
        f.parentId.clear();
    int maxPos = -1;
    for (const auto& existing : folders_) {
        if (existing.parentId == f.parentId)
            maxPos = std::max(maxPos, existing.position);
    }
    f.position = maxPos + 1;
    folders_.push_back(f);
    save();
    return f.id;
}

bool BookmarkStore::renameFolder(const std::string& id, const std::string& title)
{
    if (id == kBookmarksBarId || title.empty())
        return false;
    for (auto& f : folders_) {
        if (f.id == id) {
            f.title = title;
            save();
            return true;
        }
    }
    return false;
}

bool BookmarkStore::removeFolder(const std::string& id)
{
    if (id.empty() || id == kBookmarksBarId || !folder(id))
        return false;
    // Collect the folder and all descendants.
    std::vector<std::string> toRemove = { id };
    for (std::size_t i = 0; i < toRemove.size(); ++i) {
        for (const auto& f : folders_) {
            if (f.parentId == toRemove[i])
                toRemove.push_back(f.id);
        }
    }
    std::set<std::string> removeSet(toRemove.begin(), toRemove.end());
    folders_.erase(std::remove_if(folders_.begin(), folders_.end(), [&](const BookmarkFolder& f) { return removeSet.count(f.id) > 0; }), folders_.end());
    bookmarks_.erase(std::remove_if(bookmarks_.begin(), bookmarks_.end(), [&](const Bookmark& b) { return removeSet.count(b.folderId) > 0; }), bookmarks_.end());
    save();
    return true;
}

std::string BookmarkStore::pathForFolder(const std::string& folderId) const
{
    std::vector<std::string> parts;
    std::string current = folderId;
    int guard = 0;
    while (!current.empty() && guard++ < 32) {
        const BookmarkFolder* f = folder(current);
        if (!f)
            break;
        parts.insert(parts.begin(), f->title);
        current = f->parentId;
    }
    return util::join(parts, " / ");
}

const Bookmark* BookmarkStore::bookmark(const std::string& id) const
{
    for (const auto& b : bookmarks_) {
        if (b.id == id)
            return &b;
    }
    return nullptr;
}

std::string BookmarkStore::addBookmark(const std::string& url, const std::string& title, const std::string& folderId)
{
    if (url.empty())
        return std::string();
    std::string targetFolder = folderId;
    if (targetFolder != kBookmarksBarId && !targetFolder.empty() && !folder(targetFolder))
        targetFolder = kBookmarksBarId;
    int maxPos = -1;
    for (const auto& b : bookmarks_) {
        if (b.folderId == targetFolder)
            maxPos = std::max(maxPos, b.position);
    }
    Bookmark bm;
    bm.id = nextId("bm", idCounter_);
    bm.folderId = targetFolder;
    bm.title = title.empty() ? displayAddress(url, false) : title;
    bm.url = url;
    bm.addedAt = util::nowSeconds();
    bm.position = maxPos + 1;
    bookmarks_.push_back(bm);
    save();
    return bm.id;
}

bool BookmarkStore::updateBookmark(const std::string& id, const std::string& title, const std::string& url)
{
    for (auto& b : bookmarks_) {
        if (b.id == id) {
            if (!title.empty())
                b.title = title;
            if (!url.empty())
                b.url = url;
            save();
            return true;
        }
    }
    return false;
}

bool BookmarkStore::moveBookmark(const std::string& id, const std::string& folderId)
{
    if (folderId != kBookmarksBarId && !folderId.empty() && !folder(folderId))
        return false;
    for (auto& b : bookmarks_) {
        if (b.id == id) {
            int maxPos = -1;
            for (const auto& other : bookmarks_) {
                if (other.folderId == folderId && other.id != id)
                    maxPos = std::max(maxPos, other.position);
            }
            b.folderId = folderId;
            b.position = maxPos + 1;
            save();
            return true;
        }
    }
    return false;
}

bool BookmarkStore::removeBookmark(const std::string& id)
{
    for (auto it = bookmarks_.begin(); it != bookmarks_.end(); ++it) {
        if (it->id == id) {
            bookmarks_.erase(it);
            save();
            return true;
        }
    }
    return false;
}

std::vector<Bookmark> BookmarkStore::bookmarksIn(const std::string& folderId) const
{
    std::vector<std::pair<int, Bookmark>> ordered;
    for (const auto& b : bookmarks_) {
        if (b.folderId == folderId)
            ordered.emplace_back(b.position, b);
    }
    std::stable_sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<Bookmark> result;
    for (auto& item : ordered)
        result.push_back(std::move(item.second));
    return result;
}

const Bookmark* BookmarkStore::findByUrl(const std::string& url) const
{
    std::string clean = stripFragment(url);
    for (const auto& b : bookmarks_) {
        if (b.url == url || stripFragment(b.url) == clean)
            return &b;
    }
    return nullptr;
}

std::vector<Bookmark> BookmarkStore::search(const std::string& query) const
{
    std::string q = util::toLower(util::trim(query));
    std::vector<std::pair<int, Bookmark>> scored;
    for (const auto& b : bookmarks_) {
        if (q.empty()) {
            scored.emplace_back(0, b);
            continue;
        }
        std::string title = util::toLower(b.title);
        std::string url = util::toLower(b.url);
        bool inTitle = title.find(q) != std::string::npos;
        bool inUrl = url.find(q) != std::string::npos;
        if (!inTitle && !inUrl)
            continue;
        int score = inTitle ? (util::startsWith(title, q) ? 3 : 2) : 1;
        scored.emplace_back(-score, b);
    }
    std::stable_sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<Bookmark> result;
    for (const auto& item : scored)
        result.push_back(item.second);
    return result;
}

const ReadingItem* BookmarkStore::readingItem(const std::string& id) const
{
    for (const auto& r : readingList_) {
        if (r.id == id)
            return &r;
    }
    return nullptr;
}

const ReadingItem* BookmarkStore::readingItemByUrl(const std::string& url) const
{
    std::string clean = stripFragment(url);
    for (const auto& r : readingList_) {
        if (r.url == url || stripFragment(r.url) == clean)
            return &r;
    }
    return nullptr;
}

std::string BookmarkStore::addToReadingList(const std::string& url, const std::string& title, const std::string& excerpt)
{
    if (url.empty() || isStartPageUrl(url))
        return std::string();
    if (const ReadingItem* existing = readingItemByUrl(url)) {
        if (!title.empty())
            const_cast<ReadingItem*>(existing)->title = title;
        if (!excerpt.empty())
            const_cast<ReadingItem*>(existing)->excerpt = excerpt;
        save();
        return existing->id;
    }
    ReadingItem item;
    item.id = nextId("rl", idCounter_);
    item.url = url;
    item.title = title.empty() ? displayAddress(url, false) : title;
    item.excerpt = excerpt;
    item.addedAt = util::nowSeconds();
    item.read = false;
    readingList_.insert(readingList_.begin(), item);
    save();
    return item.id;
}

bool BookmarkStore::removeFromReadingList(const std::string& id)
{
    for (auto it = readingList_.begin(); it != readingList_.end(); ++it) {
        if (it->id == id) {
            readingList_.erase(it);
            save();
            return true;
        }
    }
    return false;
}

bool BookmarkStore::setReadingItemRead(const std::string& id, bool read)
{
    for (auto& r : readingList_) {
        if (r.id == id) {
            r.read = read;
            save();
            return true;
        }
    }
    return false;
}

std::size_t BookmarkStore::unreadCount() const
{
    std::size_t count = 0;
    for (const auto& r : readingList_) {
        if (!r.read)
            ++count;
    }
    return count;
}

} // namespace browser
