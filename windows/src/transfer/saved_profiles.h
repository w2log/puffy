#pragma once

#include "device/peak_pro.h"

#include <filesystem>
#include <string>
#include <vector>

// Saved profiles in the JSON the iPhone app writes to profiles.json: the same keys, numbers and base64
// lights, so they move between the two unchanged.
namespace puffy::saved {

std::vector<SavedProfile> parseList(const std::string& json);
std::string formatList(const std::vector<SavedProfile>& profiles);

struct Payload {
    std::vector<SavedProfile> profiles;
    std::vector<std::pair<std::string, std::string>> skipped;
};

// {"version": 1, "profiles": [...]}. Throws when it can't be read.
Payload parsePayload(const Bytes& plain);
Bytes formatPayload(const std::vector<SavedProfile>& profiles);

class Library {
public:
    explicit Library(std::filesystem::path file);

    const std::vector<SavedProfile>& profiles() const { return profiles_; }
    void add(const std::vector<SavedProfile>& received);
    void remove(const std::string& id);

private:
    void write() const;

    std::filesystem::path file_;
    std::vector<SavedProfile> profiles_;
};

}  // namespace puffy::saved
