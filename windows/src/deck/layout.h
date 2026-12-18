#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

/// The layout builder: which Puffy action sits on which key or dial, and the Stream Deck profile
/// file that puts them there.
namespace puffy::deck {

struct Device {
    /// Elgato's model code, as Stream Deck's profiles store it.
    std::string model;
    std::string name;
    int columns = 0;
    int rows = 0;
    int dials = 0;

    int keys() const { return columns * rows; }
};

/// Every model the builder knows. Others are left out rather than guessed.
const std::vector<Device>& devices();
const Device* device(const std::string& model);

enum class Slot {
    empty,
    session,
    profile1, profile2, profile3, profile4,
    heat,
    time,
    // Dials only
    sessionDial,
    boostDial,
    statusDial,
    // Added later, so saved layouts keep their codes.
    clean,
    battery,
    cleanDial,
};

bool isDial(Slot slot);
/// Short, for the builder's grid.
const char* label(Slot slot);
/// What a key cycles through when clicked: every key action, then empty.
Slot nextKey(Slot slot);
Slot nextDial(Slot slot);

struct Layout {
    std::string model;
    /// Row by row, left to right.
    std::vector<Slot> keys;
    std::vector<Slot> dials;

    bool operator==(const Layout&) const = default;
};

/// A good start for each device: the profiles in a row, then start, boost and time.
Layout suggested(const Device& device);

/// For saving: "s,p1,p2,…|sd,bd,…". Nil when it doesn't fit the device.
std::string encode(const Layout& layout);
std::optional<Layout> decode(const Device& device, const std::string& text);

struct ProfileOptions {
    std::string name = "Puffy";
    std::string pluginVersion;
    /// The Stream Deck app's own version, written into the file the way its exports do.
    std::string appVersion = "6.5.0";
    /// Makes an uppercase UUID. Injected so tests get the same file every time.
    std::function<std::string()> uuid;
};

/// The files of a Stream Deck profile, as Stream Deck 6.5 and later export and import them.
struct File {
    std::string path;
    std::string data;
};
std::vector<File> profileFiles(const Layout& layout, const ProfileOptions& options);

/// A .streamDeckProfile: open it and Stream Deck offers to import it.
std::string streamDeckProfile(const Layout& layout, const ProfileOptions& options);

}  // namespace puffy::deck
