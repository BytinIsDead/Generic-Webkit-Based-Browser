// Basic form auto-fill identities.
#pragma once

#include "browser/json.hpp"

#include <string>
#include <vector>

namespace browser {

struct AutofillProfile {
    std::string id;
    std::string label; // e.g. "Home"
    std::string fullName;
    std::string email;
    std::string phone;
    std::string organization;
    std::string addressLine;
    std::string city;
    std::string postalCode;
    std::string country;

    Json toJson() const;
    static AutofillProfile fromJson(const Json& json);
    bool empty() const { return fullName.empty() && email.empty() && phone.empty() && addressLine.empty(); }
};

class AutofillStore {
public:
    explicit AutofillStore(std::string file = std::string(), bool memoryOnly = false);

    void load();
    void save() const;

    const std::vector<AutofillProfile>& profiles() const { return profiles_; }
    const AutofillProfile* find(const std::string& id) const;
    std::string addProfile(const AutofillProfile& profile);
    bool updateProfile(const AutofillProfile& profile);
    bool removeProfile(const std::string& id);
    std::string defaultProfileId() const { return defaultProfileId_; }
    void setDefaultProfile(const std::string& id);
    const AutofillProfile* defaultProfile() const;

private:
    std::string file_;
    bool memoryOnly_ = false;
    std::vector<AutofillProfile> profiles_;
    std::string defaultProfileId_;
    long long idCounter_ = 0;
};

} // namespace browser
