#include "deck/layout.h"

#include "deck/zip.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <sstream>

namespace puffy::deck {

namespace {

constexpr const char* pluginUuid = "dev.puffy.peak";

std::string quoted(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (static_cast<unsigned char>(c) < 0x20) {
            char escaped[8];
            std::snprintf(escaped, sizeof(escaped), "\\u%04x", c);
            out += escaped;
        } else {
            out += c;
        }
    }
    return out + "\"";
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

std::string upper(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return text;
}

struct ActionInfo {
    const char* uuid;
    const char* name;
    /// JSON for the action's settings.
    std::string settings;
};

std::optional<ActionInfo> actionFor(Slot slot) {
    switch (slot) {
    case Slot::session: return ActionInfo{"dev.puffy.peak.session", "Start / Stop", "{\"hold\":true,\"slot\":-1}"};
    case Slot::profile1: return ActionInfo{"dev.puffy.peak.profile", "Profile", "{\"slot\":0}"};
    case Slot::profile2: return ActionInfo{"dev.puffy.peak.profile", "Profile", "{\"slot\":1}"};
    case Slot::profile3: return ActionInfo{"dev.puffy.peak.profile", "Profile", "{\"slot\":2}"};
    case Slot::profile4: return ActionInfo{"dev.puffy.peak.profile", "Profile", "{\"slot\":3}"};
    case Slot::heat: return ActionInfo{"dev.puffy.peak.heat", "+10 \xC2\xB0" "F", "{}"};
    case Slot::time: return ActionInfo{"dev.puffy.peak.time", "+10 s", "{}"};
    case Slot::sessionDial: return ActionInfo{"dev.puffy.peak.dial.session", "Session Dial", "{\"hold\":true}"};
    case Slot::boostDial: return ActionInfo{"dev.puffy.peak.dial.boost", "Boost Dial", "{}"};
    case Slot::statusDial: return ActionInfo{"dev.puffy.peak.dial.status", "Status Dial", "{}"};
    case Slot::clean: return ActionInfo{"dev.puffy.peak.clean", "Clean", "{\"fahrenheit\":325}"};
    case Slot::battery: return ActionInfo{"dev.puffy.peak.battery", "Battery", "{}"};
    case Slot::cleanDial: return ActionInfo{"dev.puffy.peak.dial.clean", "Clean Dial", "{\"fahrenheit\":325}"};
    case Slot::empty: return std::nullopt;
    }
    return std::nullopt;
}

std::string actionJson(Slot slot, const ProfileOptions& options) {
    const auto info = actionFor(slot);
    std::string json = "{\"ActionID\":" + quoted(lower(options.uuid())) + ",\"LinkedTitle\":true,\"Name\":" + quoted(info->name);
    json += ",\"Plugin\":{\"Name\":\"Puffy\",\"UUID\":\"" + std::string(pluginUuid) + "\",\"Version\":" +
            quoted(options.pluginVersion) + "}";
    json += ",\"Resources\":null,\"Settings\":" + info->settings + ",\"State\":0";
    if (isDial(slot)) {
        json += ",\"States\":[{}]";
    } else {
        json += ",\"States\":[{\"FontFamily\":\"\",\"FontSize\":12,\"FontStyle\":\"\",\"FontUnderline\":false,"
                "\"OutlineThickness\":2,\"ShowTitle\":false,\"TitleAlignment\":\"bottom\",\"TitleColor\":\"#ffffff\"}]";
    }
    return json + ",\"UUID\":" + quoted(info->uuid) + "}";
}

const char* code(Slot slot) {
    switch (slot) {
    case Slot::empty: return "-";
    case Slot::session: return "s";
    case Slot::profile1: return "p1";
    case Slot::profile2: return "p2";
    case Slot::profile3: return "p3";
    case Slot::profile4: return "p4";
    case Slot::heat: return "h";
    case Slot::time: return "t";
    case Slot::sessionDial: return "sd";
    case Slot::boostDial: return "bd";
    case Slot::statusDial: return "st";
    case Slot::clean: return "c";
    case Slot::battery: return "b";
    case Slot::cleanDial: return "cd";
    }
    return "-";
}

std::optional<Slot> fromCode(const std::string& text) {
    for (int i = 0; i <= static_cast<int>(Slot::cleanDial); ++i) {
        if (text == code(static_cast<Slot>(i))) return static_cast<Slot>(i);
    }
    return std::nullopt;
}

std::vector<std::string> split(const std::string& text, char separator) {
    std::vector<std::string> parts;
    std::stringstream stream(text);
    std::string part;
    while (std::getline(stream, part, separator)) parts.push_back(part);
    if (!text.empty() && text.back() == separator) parts.emplace_back();
    return parts;
}

}  // namespace

const std::vector<Device>& devices() {
    static const std::vector<Device> all = {
        {"20GBD9901", "Stream Deck +", 4, 2, 4},
        {"20GBA9901", "Stream Deck MK.2", 5, 3, 0},
        {"20GAA9901", "Stream Deck", 5, 3, 0},
        {"20GAA9902", "Stream Deck", 5, 3, 0},
        {"20GAT9901", "Stream Deck XL", 8, 4, 0},
        {"20GAT9902", "Stream Deck XL", 8, 4, 0},
        {"20GAI9901", "Stream Deck Mini", 3, 2, 0},
        {"20GBJ9901", "Stream Deck Neo", 4, 2, 0},
    };
    return all;
}

const Device* device(const std::string& model) {
    for (const auto& d : devices()) {
        if (d.model == model) return &d;
    }
    return nullptr;
}

bool isDial(Slot slot) {
    return slot == Slot::sessionDial || slot == Slot::boostDial || slot == Slot::statusDial || slot == Slot::cleanDial;
}

const char* label(Slot slot) {
    switch (slot) {
    case Slot::empty: return "";
    case Slot::session: return "Start / Stop";
    case Slot::profile1: return "Profile 1";
    case Slot::profile2: return "Profile 2";
    case Slot::profile3: return "Profile 3";
    case Slot::profile4: return "Profile 4";
    case Slot::heat: return "+10 \xC2\xB0" "F";
    case Slot::time: return "+10 s";
    case Slot::sessionDial: return "Session";
    case Slot::boostDial: return "Boost";
    case Slot::statusDial: return "Status";
    case Slot::clean: return "Clean";
    case Slot::battery: return "Battery";
    case Slot::cleanDial: return "Clean";
    }
    return "";
}

Slot nextKey(Slot slot) {
    switch (slot) {
    case Slot::empty: return Slot::session;
    case Slot::session: return Slot::profile1;
    case Slot::profile1: return Slot::profile2;
    case Slot::profile2: return Slot::profile3;
    case Slot::profile3: return Slot::profile4;
    case Slot::profile4: return Slot::heat;
    case Slot::heat: return Slot::time;
    case Slot::time: return Slot::clean;
    case Slot::clean: return Slot::battery;
    default: return Slot::empty;
    }
}

Slot nextDial(Slot slot) {
    switch (slot) {
    case Slot::empty: return Slot::sessionDial;
    case Slot::sessionDial: return Slot::boostDial;
    case Slot::boostDial: return Slot::statusDial;
    case Slot::statusDial: return Slot::cleanDial;
    default: return Slot::empty;
    }
}

Layout suggested(const Device& d) {
    Layout layout{d.model, std::vector<Slot>(static_cast<size_t>(d.keys()), Slot::empty),
                  std::vector<Slot>(static_cast<size_t>(d.dials), Slot::empty)};
    auto at = [&](int column, int row) -> Slot& { return layout.keys[static_cast<size_t>(row * d.columns + column)]; };
    const Slot profiles[] = {Slot::profile1, Slot::profile2, Slot::profile3, Slot::profile4};
    const Slot controls[] = {Slot::session, Slot::heat, Slot::time};
    if (d.columns >= 4 && d.rows >= 2) {
        for (int i = 0; i < 4; ++i) at(i, 0) = profiles[i];
        for (int i = 0; i < 3; ++i) at(i, 1) = controls[i];
        at(3, 1) = Slot::clean;
        if (d.columns >= 5) at(4, 0) = Slot::battery;
    } else {
        // Mini: the controls first, then as many profiles as fit.
        for (int i = 0; i < std::min(3, d.columns); ++i) at(i, 0) = controls[i];
        for (int i = 0; i < std::min(4, d.columns) && d.rows > 1; ++i) at(i, 1) = profiles[i];
    }
    const Slot dials[] = {Slot::sessionDial, Slot::boostDial, Slot::statusDial, Slot::cleanDial};
    for (int i = 0; i < std::min(4, d.dials); ++i) layout.dials[static_cast<size_t>(i)] = dials[i];
    return layout;
}

std::string encode(const Layout& layout) {
    std::string out;
    for (size_t i = 0; i < layout.keys.size(); ++i) out += (i ? "," : "") + std::string(code(layout.keys[i]));
    out += "|";
    for (size_t i = 0; i < layout.dials.size(); ++i) out += (i ? "," : "") + std::string(code(layout.dials[i]));
    return out;
}

std::optional<Layout> decode(const Device& d, const std::string& text) {
    const auto halves = split(text, '|');
    if (halves.size() != 2) return std::nullopt;
    Layout layout{d.model, {}, {}};
    for (const auto& part : split(halves[0], ',')) {
        const auto slot = fromCode(part);
        if (!slot || isDial(*slot)) return std::nullopt;
        layout.keys.push_back(*slot);
    }
    if (!halves[1].empty()) {
        for (const auto& part : split(halves[1], ',')) {
            const auto slot = fromCode(part);
            if (!slot || (*slot != Slot::empty && !isDial(*slot))) return std::nullopt;
            layout.dials.push_back(*slot);
        }
    }
    if (static_cast<int>(layout.keys.size()) != d.keys() || static_cast<int>(layout.dials.size()) != d.dials) return std::nullopt;
    return layout;
}

std::vector<File> profileFiles(const Layout& layout, const ProfileOptions& options) {
    const Device* d = device(layout.model);
    if (!d) return {};
    const std::string profileId = upper(options.uuid());
    const std::string pageId = upper(options.uuid());
    // Stream Deck keeps an empty default page beside the real ones.
    const std::string defaultPageId = upper(options.uuid());
    const std::string root = "Profiles/" + profileId + ".sdProfile/";

    std::string keys;
    for (int row = 0; row < d->rows; ++row) {
        for (int column = 0; column < d->columns; ++column) {
            const Slot slot = layout.keys[static_cast<size_t>(row * d->columns + column)];
            if (slot == Slot::empty) continue;
            if (!keys.empty()) keys += ",";
            keys += quoted(std::to_string(column) + "," + std::to_string(row)) + ":" + actionJson(slot, options);
        }
    }
    std::string controllers = "[{\"Actions\":{" + keys + "},\"Type\":\"Keypad\"}";
    if (d->dials > 0) {
        std::string dials;
        for (int i = 0; i < d->dials; ++i) {
            const Slot slot = layout.dials[static_cast<size_t>(i)];
            if (slot == Slot::empty) continue;
            if (!dials.empty()) dials += ",";
            dials += quoted(std::to_string(i) + ",0") + ":" + actionJson(slot, options);
        }
        controllers += ",{\"Actions\":{" + dials + "},\"Type\":\"Encoder\"}";
    }
    controllers += "]";
    std::string emptyControllers = "[{\"Actions\":{},\"Type\":\"Keypad\"}";
    if (d->dials > 0) emptyControllers += ",{\"Actions\":{},\"Type\":\"Encoder\"}";
    emptyControllers += "]";

    const std::string manifest = "{\"Device\":{\"Model\":" + quoted(d->model) + ",\"UUID\":\"\"},\"Name\":" + quoted(options.name) +
                                 ",\"Pages\":{\"Current\":" + quoted(lower(pageId)) + ",\"Default\":" + quoted(lower(defaultPageId)) +
                                 ",\"Pages\":[" + quoted(lower(pageId)) + "]},\"Version\":\"3.0\"}";
    const std::string package = "{\"AppVersion\":" + quoted(options.appVersion) + ",\"DeviceModel\":" + quoted(d->model) +
                                ",\"DeviceSettings\":null,\"FormatVersion\":1,\"OSType\":\"Windows\",\"OSVersion\":\"10.0\","
                                "\"RequiredPlugins\":[\"" + std::string(pluginUuid) + "\"]}";
    return {
        {"package.json", package},
        {"Profiles/", ""},
        {root, ""},
        {root + "manifest.json", manifest},
        {root + "Images/", ""},
        {root + "Profiles/", ""},
        {root + "Profiles/" + pageId + "/", ""},
        {root + "Profiles/" + pageId + "/Images/", ""},
        {root + "Profiles/" + pageId + "/manifest.json",
         "{\"Controllers\":" + controllers + ",\"Icon\":\"\",\"Name\":" + quoted(options.name) + "}"},
        {root + "Profiles/" + defaultPageId + "/", ""},
        {root + "Profiles/" + defaultPageId + "/Images/", ""},
        {root + "Profiles/" + defaultPageId + "/manifest.json", "{\"Controllers\":" + emptyControllers + ",\"Icon\":\"\",\"Name\":\"\"}"},
    };
}

std::string streamDeckProfile(const Layout& layout, const ProfileOptions& options) {
    std::vector<zip::Entry> entries;
    for (auto& file : profileFiles(layout, options)) entries.push_back({std::move(file.path), std::move(file.data)});
    if (entries.empty()) return {};
    return zip::archive(entries);
}

}  // namespace puffy::deck
