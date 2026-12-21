// Download records with progress tracking.
#pragma once

#include <string>
#include <vector>

namespace browser {

struct DownloadItem {
    std::string id;
    std::string url;
    std::string filename;
    std::string path;
    std::string mime;
    long long totalBytes = 0; // -1 when unknown
    long long receivedBytes = 0;
    long long startedAt = 0;
    long long finishedAt = 0;
    std::string state = "in_progress"; // in_progress | completed | failed | cancelled
    std::string error;

    bool isActive() const { return state == "in_progress"; }
    bool isFinished() const { return state == "completed"; }
    // 0..1, or -1 when the total size is unknown and the download is still running.
    double progress() const;
};

class DownloadStore {
public:
    explicit DownloadStore(std::string file = std::string(), bool memoryOnly = false);

    void load();
    void save() const;

    // Returns a copy of the new record; the store may reallocate its list later.
    DownloadItem begin(const std::string& url, const std::string& filename, const std::string& path, long long totalBytes = -1, const std::string& mime = std::string());
    DownloadItem* updateProgress(const std::string& id, long long receivedBytes, long long totalBytes);
    DownloadItem* finish(const std::string& id, bool ok, const std::string& error = std::string());
    DownloadItem* cancel(const std::string& id);
    bool remove(const std::string& id);
    void clearFinished();
    DownloadItem* find(const std::string& id);
    const DownloadItem* find(const std::string& id) const;
    DownloadItem* findByUrl(const std::string& url, bool activeOnly = false);
    DownloadItem* findByPath(const std::string& path);
    const std::vector<DownloadItem>& items() const { return items_; }
    std::vector<DownloadItem> active() const;
    std::size_t activeCount() const;

private:
    std::string file_;
    bool memoryOnly_ = false;
    std::vector<DownloadItem> items_;
    long long idCounter_ = 0;
};

} // namespace browser
