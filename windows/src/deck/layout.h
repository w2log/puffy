#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace puffy::deck {

struct Device {
    std::string model;
    std::string name;
    int columns = 0;
    int rows = 0;
    int dials = 0;

    int keys() const { return columns * rows; }
};

const std::vector<Device>& devices();
const Device* device(const std::string& model);

enum class Slot {
    empty,
    session,
    profile1, profile2, profile3, profile4,
    heat,
    time,
    sessionDial,
    boostDial,
    statusDial,
    // Saved layouts store these by number, so only add at the end.
    clean,
    battery,
    cleanDial,
};

bool isDial(Slot slot);
const char* label(Slot slot);
Slot nextKey(Slot slot);
Slot nextDial(Slot slot);

struct Layout {
    std::string model;
    std::vector<Slot> keys;
    std::vector<Slot> dials;

    bool operator==(const Layout&) const = default;
};

Layout suggested(const Device& device);

// "s,p1,p2,…|sd,bd,…". Decoding returns nothing when it doesn't fit the device.
std::string encode(const Layout& layout);
std::optional<Layout> decode(const Device& device, const std::string& text);

struct ProfileOptions {
    std::string name = "Puffy";
    std::string pluginVersion;
    std::string appVersion = "6.5.0";
    // Injected so tests get the same file every time.
    std::function<std::string()> uuid;
};

// As Stream Deck 6.5 and later export and import them.
struct File {
    std::string path;
    std::string data;
};
std::vector<File> profileFiles(const Layout& layout, const ProfileOptions& options);

std::string streamDeckProfile(const Layout& layout, const ProfileOptions& options);

}  // namespace puffy::deck
