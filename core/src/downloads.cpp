#include "browser/downloads.hpp"
#include "browser/json.hpp"
#include "browser/util.hpp"

#include <algorithm>

namespace browser {

double DownloadItem::progress() const
{
    if (state == "completed")
        return 1.0;
    if (totalBytes <= 0)
        return -1.0;
    double value = static_cast<double>(receivedBytes) / static_cast<double>(totalBytes);
    return std::max(0.0, std::min(1.0, value));
}

DownloadStore::DownloadStore(std::string file, bool memoryOnly)
    : file_(std::move(file))
    , memoryOnly_(memoryOnly)
{
    if (!memoryOnly_ && !file_.empty())
        load();
}

void DownloadStore::load()
{
    items_.clear();
    idCounter_ = 0;
    std::string text;
    if (memoryOnly_ || file_.empty() || !util::readFile(file_, text))
        return;
    Json root = Json::parse(text);
    if (!root.isObject())
        return;
    idCounter_ = root.getInt("nextId", 0);
    Json nodeArray = root.getArray("items");
    for (const Json& node : nodeArray.items()) {
        DownloadItem item;
        item.id = node.getString("id");
        item.url = node.getString("url");
        item.filename = node.getString("filename");
        item.path = node.getString("path");
        item.mime = node.getString("mime");
        item.totalBytes = node.getInt("totalBytes", -1);
        item.receivedBytes = node.getInt("receivedBytes", 0);
        item.startedAt = node.getInt("startedAt");
        item.finishedAt = node.getInt("finishedAt");
        item.state = node.getString("state", "failed");
        item.error = node.getString("error");
        if (item.id.empty())
            continue;
        // A download that was running when the app last exited did not survive.
        if (item.state == "in_progress") {
            item.state = "failed";
            item.error = "Interrupted";
        }
        items_.push_back(std::move(item));
    }
    for (const auto& item : items_) {
        if (util::startsWith(item.id, "dl")) {
            long long n = std::atoll(item.id.c_str() + 2);
            if (n > idCounter_)
                idCounter_ = n;
        }
    }
}

void DownloadStore::save() const
{
    if (memoryOnly_ || file_.empty())
        return;
    Json root = Json::object();
    root["nextId"] = idCounter_;
    Json array = Json::array();
    for (const auto& item : items_) {
        Json node = Json::object();
        node["id"] = item.id;
        node["url"] = item.url;
        node["filename"] = item.filename;
        node["path"] = item.path;
        node["mime"] = item.mime;
        node["totalBytes"] = item.totalBytes;
        node["receivedBytes"] = item.receivedBytes;
        node["startedAt"] = item.startedAt;
        node["finishedAt"] = item.finishedAt;
        node["state"] = item.state;
        node["error"] = item.error;
        array.push(std::move(node));
    }
    root["items"] = std::move(array);
    util::writeFileAtomic(file_, root.dump(1));
}

DownloadItem DownloadStore::begin(const std::string& url, const std::string& filename, const std::string& path, long long totalBytes, const std::string& mime)
{
    DownloadItem item;
    item.id = "dl" + std::to_string(++idCounter_);
    item.url = url;
    item.filename = util::sanitizeFilename(filename);
    item.path = path;
    item.mime = mime;
    item.totalBytes = totalBytes;
    item.receivedBytes = 0;
    item.startedAt = util::nowSeconds();
    item.state = "in_progress";
    items_.insert(items_.begin(), item);
    save();
    return item;
}

DownloadItem* DownloadStore::find(const std::string& id)
{
    for (auto& item : items_) {
        if (item.id == id)
            return &item;
    }
    return nullptr;
}

const DownloadItem* DownloadStore::find(const std::string& id) const
{
    for (const auto& item : items_) {
        if (item.id == id)
            return &item;
    }
    return nullptr;
}

DownloadItem* DownloadStore::findByUrl(const std::string& url, bool activeOnly)
{
    for (auto& item : items_) {
        if (item.url == url && (!activeOnly || item.isActive()))
            return &item;
    }
    return nullptr;
}

DownloadItem* DownloadStore::findByPath(const std::string& path)
{
    for (auto& item : items_) {
        if (item.path == path)
            return &item;
    }
    return nullptr;
}

DownloadItem* DownloadStore::updateProgress(const std::string& id, long long receivedBytes, long long totalBytes)
{
    DownloadItem* item = find(id);
    if (!item)
        return nullptr;
    item->receivedBytes = std::max(0LL, receivedBytes);
    if (totalBytes > 0)
        item->totalBytes = totalBytes;
    return item;
}

DownloadItem* DownloadStore::finish(const std::string& id, bool ok, const std::string& error)
{
    DownloadItem* item = find(id);
    if (!item)
        return nullptr;
    item->finishedAt = util::nowSeconds();
    item->state = ok ? "completed" : "failed";
    item->error = ok ? std::string() : (error.empty() ? "Download failed" : error);
    if (ok && item->totalBytes > 0)
        item->receivedBytes = item->totalBytes;
    save();
    return item;
}

DownloadItem* DownloadStore::cancel(const std::string& id)
{
    DownloadItem* item = find(id);
    if (!item)
        return nullptr;
    if (item->isActive()) {
        item->state = "cancelled";
        item->finishedAt = util::nowSeconds();
        save();
    }
    return item;
}

bool DownloadStore::remove(const std::string& id)
{
    for (auto it = items_.begin(); it != items_.end(); ++it) {
        if (it->id == id) {
            if (it->isActive())
                return false;
            items_.erase(it);
            save();
            return true;
        }
    }
    return false;
}

void DownloadStore::clearFinished()
{
    items_.erase(std::remove_if(items_.begin(), items_.end(), [](const DownloadItem& item) { return !item.isActive(); }), items_.end());
    save();
}

std::vector<DownloadItem> DownloadStore::active() const
{
    std::vector<DownloadItem> result;
    for (const auto& item : items_) {
        if (item.isActive())
            result.push_back(item);
    }
    return result;
}

std::size_t DownloadStore::activeCount() const
{
    std::size_t count = 0;
    for (const auto& item : items_) {
        if (item.isActive())
            ++count;
    }
    return count;
}

} // namespace browser
