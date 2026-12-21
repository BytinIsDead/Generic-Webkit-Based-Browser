// Session / tab state restoration across relaunches.
#pragma once

#include <string>
#include <vector>

namespace browser {

struct SessionTab {
    std::string url;
    std::string title;
    bool privateMode = false;
};

class SessionStore {
public:
    explicit SessionStore(std::string file = std::string(), bool memoryOnly = false);

    void load();
    void save(const std::vector<SessionTab>& tabs, int activeIndex) const;
    void clear();
    const std::vector<SessionTab>& tabs() const { return tabs_; }
    int activeIndex() const { return activeIndex_; }
    bool hasSavedSession() const { return hasSaved_; }

private:
    std::string file_;
    bool memoryOnly_ = false;
    bool hasSaved_ = false;
    std::vector<SessionTab> tabs_;
    int activeIndex_ = 0;
};

} // namespace browser
