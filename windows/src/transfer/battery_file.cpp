#include "transfer/battery_file.h"

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace puffy::battery {

using namespace winrt;
using namespace winrt::Windows::Data::Json;

namespace {

constexpr int formatVersion = 1;

std::optional<double> number(const JsonObject& object, const wchar_t* key) {
    if (!object.HasKey(key)) return std::nullopt;
    const auto value = object.GetNamedValue(key);
    if (value.ValueType() != JsonValueType::Number) return std::nullopt;
    const double n = value.GetNumber();
    return std::isfinite(n) ? std::optional(n) : std::nullopt;
}

std::optional<std::string> string(const JsonObject& object, const wchar_t* key) {
    if (!object.HasKey(key)) return std::nullopt;
    const auto value = object.GetNamedValue(key);
    if (value.ValueType() != JsonValueType::String) return std::nullopt;
    return to_string(value.GetString());
}

std::optional<double> date(const JsonObject& object, const wchar_t* key) {
    const auto text = string(object, key);
    return text ? parseIsoDate(*text) : std::nullopt;
}

std::optional<int> whole(const JsonObject& object, const wchar_t* key) {
    const auto n = number(object, key);
    return n ? std::optional(static_cast<int>(std::lround(*n))) : std::nullopt;
}

void put(JsonObject& object, const wchar_t* key, double value) {
    object.SetNamedValue(key, JsonValue::CreateNumberValue(value));
}

void put(JsonObject& object, const wchar_t* key, const std::string& value) {
    object.SetNamedValue(key, JsonValue::CreateStringValue(to_hstring(value)));
}

template <class T>
void put(JsonObject& object, const wchar_t* key, const std::optional<T>& value) {
    if (value) put(object, key, static_cast<double>(*value));
}

std::optional<Sample> sampleFrom(const JsonObject& o) {
    Sample s;
    const auto id = string(o, L"id");
    const auto when = date(o, L"date");
    const auto start = number(o, L"startPercent");
    const auto end = number(o, L"endPercent");
    const auto kind = string(o, L"kind");
    if (!id || id->empty() || !when || !start || !end || !kind) return std::nullopt;
    if (*kind == "watched") {
        s.kind = Sample::Kind::watched;
    } else if (*kind == "missed") {
        s.kind = Sample::Kind::missed;
    } else {
        return std::nullopt;
    }
    s.id = *id;
    s.from = string(o, L"from").value_or("");
    s.date = *when;
    s.startDate = date(o, L"startDate");
    s.startPercent = static_cast<float>(*start);
    s.endPercent = static_cast<float>(*end);
    s.startDabs = whole(o, L"startDabs");
    s.endDabs = whole(o, L"endDabs");
    if (const auto c = number(o, L"celsius")) s.celsius = static_cast<float>(*c);
    if (const auto t = number(o, L"seconds")) s.seconds = static_cast<float>(*t);
    if (s.kind == Sample::Kind::missed && (!s.startDabs || !s.endDabs)) return std::nullopt;
    if (s.startPercent < 0 || s.startPercent > 100 || s.endPercent < 0 || s.endPercent > 100) return std::nullopt;
    return s;
}

JsonObject objectFrom(const Sample& s) {
    JsonObject o;
    put(o, L"id", s.id);
    put(o, L"from", s.from);
    put(o, L"kind", std::string(s.kind == Sample::Kind::watched ? "watched" : "missed"));
    put(o, L"date", isoDate(s.date));
    if (s.startDate) put(o, L"startDate", isoDate(*s.startDate));
    put(o, L"startPercent", s.startPercent);
    put(o, L"endPercent", s.endPercent);
    put(o, L"startDabs", s.startDabs);
    put(o, L"endDabs", s.endDabs);
    put(o, L"celsius", s.celsius);
    put(o, L"seconds", s.seconds);
    return o;
}

std::optional<IdleSample> idleFrom(const JsonObject& o) {
    IdleSample s;
    const auto id = string(o, L"id");
    const auto start = date(o, L"startDate");
    const auto end = date(o, L"date");
    const auto startPercent = number(o, L"startPercent");
    const auto endPercent = number(o, L"endPercent");
    if (!id || id->empty() || !start || !end || *end <= *start || !startPercent || !endPercent) return std::nullopt;
    if (!o.HasKey(L"connected") || o.GetNamedValue(L"connected").ValueType() != JsonValueType::Boolean) return std::nullopt;
    s.id = *id;
    s.from = string(o, L"from").value_or("");
    s.connected = o.GetNamedBoolean(L"connected");
    s.startDate = *start;
    s.date = *end;
    s.startPercent = static_cast<float>(*startPercent);
    s.endPercent = static_cast<float>(*endPercent);
    if (s.startPercent < 0 || s.startPercent > 100 || s.endPercent < 0 || s.endPercent > 100) return std::nullopt;
    return s;
}

JsonObject objectFrom(const IdleSample& s) {
    JsonObject o;
    put(o, L"id", s.id);
    put(o, L"from", s.from);
    o.SetNamedValue(L"connected", JsonValue::CreateBooleanValue(s.connected));
    put(o, L"startDate", isoDate(s.startDate));
    put(o, L"date", isoDate(s.date));
    put(o, L"startPercent", s.startPercent);
    put(o, L"endPercent", s.endPercent);
    return o;
}

}  // namespace

std::string isoDate(double unixSeconds) {
    const auto t = static_cast<std::time_t>(std::floor(unixSeconds));
    std::tm utc{};
    gmtime_s(&utc, &t);
    char text[32];
    std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return text;
}

std::optional<double> parseIsoDate(const std::string& text) {
    std::tm utc{};
    double seconds = 0;
    char zone = 0;
    if (sscanf_s(text.c_str(), "%4d-%2d-%2dT%2d:%2d:%lf%c", &utc.tm_year, &utc.tm_mon, &utc.tm_mday, &utc.tm_hour,
                 &utc.tm_min, &seconds, &zone, 1u) != 7 ||
        zone != 'Z') {
        return std::nullopt;
    }
    utc.tm_year -= 1900;
    utc.tm_mon -= 1;
    utc.tm_sec = 0;
    const std::time_t t = _mkgmtime(&utc);
    if (t == -1) return std::nullopt;
    return static_cast<double>(t) + seconds;
}

std::string format(const Book& book, bool withLastSeen) {
    JsonObject peaks;
    for (const auto& [serial, record] : book.peaks) {
        JsonObject r;
        if (record.resetAt) put(r, L"resetAt", isoDate(*record.resetAt));
        JsonArray samples;
        for (const auto& s : record.samples) samples.Append(objectFrom(s));
        r.SetNamedValue(L"samples", samples);
        JsonArray idle;
        for (const auto& s : record.idle) idle.Append(objectFrom(s));
        r.SetNamedValue(L"idle", idle);
        if (withLastSeen && record.lastSeen) {
            JsonObject seen;
            put(seen, L"date", isoDate(record.lastSeen->date));
            put(seen, L"percent", record.lastSeen->percent);
            put(seen, L"dabs", record.lastSeen->dabs);
            seen.SetNamedValue(L"pluggedIn", JsonValue::CreateBooleanValue(record.lastSeen->pluggedIn));
            r.SetNamedValue(L"lastSeen", seen);
        }
        peaks.SetNamedValue(to_hstring(serial), r);
    }
    JsonObject root;
    put(root, L"version", formatVersion);
    root.SetNamedValue(L"peaks", peaks);
    return to_string(root.Stringify());
}

Book parse(const std::string& json) {
    JsonObject root{nullptr};
    if (!JsonObject::TryParse(to_hstring(json), root)) throw std::runtime_error("The battery readings couldn't be read.");
    const auto version = number(root, L"version");
    if (!version || *version != formatVersion) {
        throw std::runtime_error("These battery readings are from a newer Puffy. Update Puffy Companion.");
    }
    Book book;
    if (!root.HasKey(L"peaks") || root.GetNamedValue(L"peaks").ValueType() != JsonValueType::Object) return book;
    for (const auto& pair : root.GetNamedObject(L"peaks")) {
        if (pair.Value().ValueType() != JsonValueType::Object) continue;
        const auto r = pair.Value().GetObject();
        PeakRecord record;
        record.resetAt = date(r, L"resetAt");
        if (r.HasKey(L"samples") && r.GetNamedValue(L"samples").ValueType() == JsonValueType::Array) {
            for (const auto& value : r.GetNamedArray(L"samples")) {
                if (value.ValueType() != JsonValueType::Object) continue;
                if (auto sample = sampleFrom(value.GetObject())) record.add(std::move(*sample));
            }
        }
        if (r.HasKey(L"idle") && r.GetNamedValue(L"idle").ValueType() == JsonValueType::Array) {
            for (const auto& value : r.GetNamedArray(L"idle")) {
                if (value.ValueType() != JsonValueType::Object) continue;
                if (auto sample = idleFrom(value.GetObject())) record.add(std::move(*sample));
            }
        }
        if (r.HasKey(L"lastSeen") && r.GetNamedValue(L"lastSeen").ValueType() == JsonValueType::Object) {
            const auto o = r.GetNamedObject(L"lastSeen");
            const auto when = date(o, L"date");
            const auto percent = number(o, L"percent");
            const auto dabs = whole(o, L"dabs");
            if (when && percent && dabs) {
                const bool pluggedIn = o.HasKey(L"pluggedIn") && o.GetNamedValue(L"pluggedIn").ValueType() == JsonValueType::Boolean &&
                                       o.GetNamedBoolean(L"pluggedIn");
                record.lastSeen = LastSeen{*when, static_cast<float>(*percent), *dabs, pluggedIn};
            }
        }
        book.peaks[to_string(pair.Key())] = std::move(record);
    }
    return book;
}

Book load(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return {};
    std::stringstream text;
    text << in.rdbuf();
    in.close();
    try {
        return parse(text.str());
    } catch (const std::exception&) {
        std::error_code error;
        const auto copy = file.parent_path() / L"battery-unreadable.json";
        std::filesystem::remove(copy, error);
        std::filesystem::rename(file, copy, error);
        return {};
    }
}

void save(const std::filesystem::path& file, const Book& book) {
    std::error_code error;
    std::filesystem::create_directories(file.parent_path(), error);
    auto temporary = file;
    temporary += L".new";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        if (!out) throw std::runtime_error("Couldn't save the battery readings.");
        out << format(book);
        out.flush();
        if (!out) throw std::runtime_error("Couldn't save the battery readings.");
    }
    std::filesystem::rename(temporary, file, error);
    if (error) throw std::runtime_error("Couldn't save the battery readings.");
}

}  // namespace puffy::battery
