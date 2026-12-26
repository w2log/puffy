#include "transfer/saved_profiles.h"

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <algorithm>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace puffy::saved {

using namespace winrt;
using namespace winrt::Windows::Data::Json;

namespace {

constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string toBase64(const Bytes& data) {
    std::string out;
    for (size_t i = 0; i < data.size(); i += 3) {
        const uint32_t chunk = static_cast<uint32_t>(data[i]) << 16 |
                               (i + 1 < data.size() ? static_cast<uint32_t>(data[i + 1]) << 8 : 0) |
                               (i + 2 < data.size() ? data[i + 2] : 0);
        out += alphabet[chunk >> 18 & 63];
        out += alphabet[chunk >> 12 & 63];
        out += i + 1 < data.size() ? alphabet[chunk >> 6 & 63] : '=';
        out += i + 2 < data.size() ? alphabet[chunk & 63] : '=';
    }
    return out;
}

std::optional<Bytes> fromBase64(const std::string& text) {
    Bytes out;
    uint32_t chunk = 0;
    int bits = 0;
    for (char c : text) {
        if (c == '=') break;
        const char* found = std::char_traits<char>::find(alphabet, 64, c);
        if (!found) return std::nullopt;
        chunk = chunk << 6 | static_cast<uint32_t>(found - alphabet);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<uint8_t>(chunk >> bits & 0xff));
        }
    }
    return out;
}

std::optional<double> number(const JsonObject& object, const wchar_t* key) {
    if (!object.HasKey(key)) return std::nullopt;
    const auto value = object.GetNamedValue(key);
    if (value.ValueType() != JsonValueType::Number) return std::nullopt;
    return value.GetNumber();
}

std::optional<std::string> string(const JsonObject& object, const wchar_t* key) {
    if (!object.HasKey(key)) return std::nullopt;
    const auto value = object.GetNamedValue(key);
    if (value.ValueType() != JsonValueType::String) return std::nullopt;
    return to_string(value.GetString());
}

std::optional<Bytes> data(const JsonObject& object, const wchar_t* key) {
    const auto text = string(object, key);
    return text ? fromBase64(*text) : std::nullopt;
}

std::optional<JsonObject> child(const JsonObject& object, const wchar_t* key) {
    if (!object.HasKey(key)) return std::nullopt;
    const auto value = object.GetNamedValue(key);
    if (value.ValueType() != JsonValueType::Object) return std::nullopt;
    return value.GetObject();
}

std::optional<SavedProfile> profileFrom(const JsonObject& object) {
    SavedProfile profile;
    const auto id = string(object, L"id");
    const auto name = string(object, L"name");
    const auto celsius = number(object, L"celsius");
    const auto seconds = number(object, L"seconds");
    if (!id || !name || !celsius || !seconds) return std::nullopt;
    profile.id = *id;
    profile.name = *name;
    profile.celsius = static_cast<float>(*celsius);
    profile.seconds = static_cast<float>(*seconds);
    if (const auto vapor = number(object, L"vapor"); vapor && isVaporLevel(static_cast<float>(*vapor))) {
        profile.vapor = static_cast<float>(*vapor);
    }
    if (const auto boost = child(object, L"boost")) {
        const auto fahrenheit = number(*boost, L"fahrenheit");
        const auto boostSeconds = number(*boost, L"seconds");
        if (fahrenheit && boostSeconds) profile.boost = Boost{static_cast<float>(*fahrenheit), static_cast<float>(*boostSeconds)};
    }
    if (const auto light = child(object, L"light")) {
        if (const auto value = data(*light, L"value"); value && !value->empty()) {
            profile.light = StoredLight{*value, data(*light, L"colors"), data(*light, L"offsets")};
        }
    }
    return profile;
}

JsonObject objectFrom(const SavedProfile& profile) {
    JsonObject object;
    object.SetNamedValue(L"id", JsonValue::CreateStringValue(to_hstring(profile.id)));
    object.SetNamedValue(L"name", JsonValue::CreateStringValue(to_hstring(profile.name)));
    object.SetNamedValue(L"celsius", JsonValue::CreateNumberValue(profile.celsius));
    object.SetNamedValue(L"seconds", JsonValue::CreateNumberValue(profile.seconds));
    if (profile.vapor) object.SetNamedValue(L"vapor", JsonValue::CreateNumberValue(*profile.vapor));
    if (profile.boost) {
        JsonObject boost;
        boost.SetNamedValue(L"fahrenheit", JsonValue::CreateNumberValue(profile.boost->fahrenheit));
        boost.SetNamedValue(L"seconds", JsonValue::CreateNumberValue(profile.boost->seconds));
        object.SetNamedValue(L"boost", boost);
    }
    if (profile.light) {
        JsonObject light;
        light.SetNamedValue(L"value", JsonValue::CreateStringValue(to_hstring(toBase64(profile.light->value))));
        if (profile.light->colors) {
            light.SetNamedValue(L"colors", JsonValue::CreateStringValue(to_hstring(toBase64(*profile.light->colors))));
        }
        if (profile.light->offsets) {
            light.SetNamedValue(L"offsets", JsonValue::CreateStringValue(to_hstring(toBase64(*profile.light->offsets))));
        }
        object.SetNamedValue(L"light", light);
    }
    return object;
}

JsonArray arrayFrom(const std::vector<SavedProfile>& profiles) {
    JsonArray array;
    for (const auto& profile : profiles) array.Append(objectFrom(profile));
    return array;
}

std::vector<SavedProfile> profilesFrom(const JsonArray& array) {
    std::vector<SavedProfile> out;
    for (const auto& value : array) {
        if (value.ValueType() != JsonValueType::Object) continue;
        if (auto profile = profileFrom(value.GetObject())) out.push_back(std::move(*profile));
    }
    return out;
}

}  // namespace

std::vector<SavedProfile> parseList(const std::string& json) {
    JsonArray array{nullptr};
    if (!JsonArray::TryParse(to_hstring(json), array)) throw std::runtime_error("Not a list of profiles.");
    return profilesFrom(array);
}

std::string formatList(const std::vector<SavedProfile>& profiles) { return to_string(arrayFrom(profiles).Stringify()); }

Payload parsePayload(const Bytes& plain) {
    JsonObject object{nullptr};
    if (!JsonObject::TryParse(to_hstring(std::string(plain.begin(), plain.end())), object)) {
        throw std::runtime_error("The profiles couldn't be read.");
    }
    const auto version = number(object, L"version");
    if (!version || *version != 1) throw std::runtime_error("These profiles are from a newer Puffy. Update Puffy Companion.");
    if (!object.HasKey(L"profiles") || object.GetNamedValue(L"profiles").ValueType() != JsonValueType::Array) {
        throw std::runtime_error("The profiles couldn't be read.");
    }
    Payload payload;
    for (auto& profile : profilesFrom(object.GetNamedArray(L"profiles"))) {
        if (const auto problem = profile.problem()) {
            payload.skipped.emplace_back(profile.name, PeakError(*problem).what());
        } else {
            payload.profiles.push_back(std::move(profile));
        }
    }
    return payload;
}

Bytes formatPayload(const std::vector<SavedProfile>& profiles) {
    JsonObject object;
    object.SetNamedValue(L"version", JsonValue::CreateNumberValue(1));
    object.SetNamedValue(L"profiles", arrayFrom(profiles));
    const auto text = to_string(object.Stringify());
    return Bytes(text.begin(), text.end());
}

Library::Library(std::filesystem::path file) : file_(std::move(file)) {
    std::ifstream in(file_, std::ios::binary);
    if (!in) return;
    std::stringstream text;
    text << in.rdbuf();
    in.close();
    try {
        profiles_ = parseList(text.str());
    } catch (const std::exception&) {
        // Set an unreadable file aside instead of overwriting it.
        std::error_code error;
        const auto copy = file_.parent_path() / L"profiles-unreadable.json";
        std::filesystem::remove(copy, error);
        std::filesystem::rename(file_, copy, error);
    }
}

void Library::add(const std::vector<SavedProfile>& received) {
    for (const auto& profile : received) {
        auto known = std::find_if(profiles_.begin(), profiles_.end(), [&](const auto& p) { return p.id == profile.id; });
        if (known != profiles_.end()) {
            *known = profile;
        } else {
            profiles_.push_back(profile);
        }
    }
    write();
}

void Library::remove(const std::string& id) {
    std::erase_if(profiles_, [&](const auto& p) { return p.id == id; });
    write();
}

void Library::write() const {
    std::error_code error;
    std::filesystem::create_directories(file_.parent_path(), error);
    auto temporary = file_;
    temporary += L".new";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        if (!out) throw std::runtime_error("Couldn't save the profiles.");
        out << formatList(profiles_);
        out.flush();
        if (!out) throw std::runtime_error("Couldn't save the profiles.");
    }
    std::filesystem::rename(temporary, file_, error);
    if (error) throw std::runtime_error("Couldn't save the profiles.");
}

}  // namespace puffy::saved
