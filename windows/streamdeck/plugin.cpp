// The Stream Deck plugin. It never talks to the Peak itself: every key press goes to Puffy Companion
// over a local pipe, and the companion enforces the safety rules.
//
// Stream Deck starts it with: -port N -pluginUUID U -registerEvent E -info JSON

#include "ipc/pipe.h"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <winhttp.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

using namespace winrt::Windows::Data::Json;

namespace {

constexpr const char* sessionAction = "dev.puffy.peak.session";
constexpr const char* profileAction = "dev.puffy.peak.profile";
constexpr const char* heatAction = "dev.puffy.peak.heat";
constexpr const char* timeAction = "dev.puffy.peak.time";
constexpr const char* sessionDial = "dev.puffy.peak.dial.session";
constexpr const char* boostDial = "dev.puffy.peak.dial.boost";
constexpr const char* statusDial = "dev.puffy.peak.dial.status";
constexpr const char* cleanAction = "dev.puffy.peak.clean";
constexpr const char* batteryAction = "dev.puffy.peak.battery";
constexpr const char* cleanDial = "dev.puffy.peak.dial.clean";
constexpr ULONGLONG turnMilliseconds = 400;
constexpr ULONGLONG holdMilliseconds = 600;
// Cleaning can't ask whether the chamber is empty, so it takes a longer, deliberate hold.
constexpr ULONGLONG cleanHoldMilliseconds = 2000;
constexpr ULONGLONG cleanedNoteMilliseconds = 2 * 60 * 1000;

std::mutex logMutex;
std::ofstream logFile;

void log(const std::string& line) {
    std::lock_guard lock(logMutex);
    if (logFile) logFile << line << std::endl;
}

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

std::string xml(const std::string& text) {
    std::string out;
    for (const char c : text) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&apos;"; break;
        default: out += c;
        }
    }
    return out;
}

std::string base64(const std::string& data) {
    static constexpr char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    size_t i = 0;
    for (; i + 2 < data.size(); i += 3) {
        const uint32_t n = static_cast<uint8_t>(data[i]) << 16 | static_cast<uint8_t>(data[i + 1]) << 8 | static_cast<uint8_t>(data[i + 2]);
        out += {table[n >> 18], table[(n >> 12) & 63], table[(n >> 6) & 63], table[n & 63]};
    }
    if (i + 1 == data.size()) {
        const uint32_t n = static_cast<uint8_t>(data[i]) << 16;
        out += {table[n >> 18], table[(n >> 12) & 63], '=', '='};
    } else if (i + 2 == data.size()) {
        const uint32_t n = static_cast<uint8_t>(data[i]) << 16 | static_cast<uint8_t>(data[i + 1]) << 8;
        out += {table[n >> 18], table[(n >> 12) & 63], table[(n >> 6) & 63], '='};
    }
    return out;
}

std::string narrow(const winrt::hstring& text) { return winrt::to_string(text); }

std::string format(const char* pattern, double value) {
    char text[32];
    std::snprintf(text, sizeof(text), pattern, value);
    return text;
}

std::string shortened(const std::string& text, size_t limit) {
    if (text.size() <= limit) return text;
    size_t end = limit - 1;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) --end;
    return text.substr(0, end) + "\xE2\x80\xA6";
}

struct Profile {
    int slot = 0;
    std::string name;
    double fahrenheit = 0;
    double seconds = 0;
    std::vector<std::string> colors;
};

struct State {
    bool linked = false;
    std::string connection = "disconnected";
    std::string state;
    bool heating = false;
    bool active = false;
    bool canStart = false;
    std::optional<double> fahrenheit;
    std::optional<double> target;
    std::optional<double> elapsed;
    std::optional<double> total;
    std::optional<int> selected;
    std::optional<double> battery;
    std::string name;
    std::string fault;
    bool stopUnconfirmed = false;
    bool cleaning = false;
    int cleaningsFinished = 0;
    std::string charge;
    std::optional<double> timeToFull;
    std::optional<int> sessionsLeft;
    std::vector<Profile> profiles;

    const Profile* profile(int slot) const {
        for (const auto& p : profiles) {
            if (p.slot == slot) return &p;
        }
        return nullptr;
    }
};

std::optional<double> optionalNumber(const JsonObject& object, const wchar_t* key) {
    if (!object.HasKey(key)) return std::nullopt;
    const auto value = object.GetNamedValue(key);
    if (value.ValueType() != JsonValueType::Number) return std::nullopt;
    return value.GetNumber();
}

State parseState(const JsonObject& o) {
    State s;
    s.linked = true;
    s.connection = narrow(o.GetNamedString(L"connection", L"disconnected"));
    s.state = narrow(o.GetNamedString(L"state", L""));
    s.heating = o.GetNamedBoolean(L"heating", false);
    s.active = o.GetNamedBoolean(L"active", false);
    s.canStart = o.GetNamedBoolean(L"canStart", false);
    s.fahrenheit = optionalNumber(o, L"fahrenheit");
    s.target = optionalNumber(o, L"target");
    s.elapsed = optionalNumber(o, L"elapsed");
    s.total = optionalNumber(o, L"total");
    if (const auto selected = optionalNumber(o, L"selected")) s.selected = static_cast<int>(*selected);
    s.battery = optionalNumber(o, L"battery");
    s.name = narrow(o.GetNamedString(L"name", L""));
    if (o.HasKey(L"fault") && o.GetNamedValue(L"fault").ValueType() == JsonValueType::String) {
        s.fault = narrow(o.GetNamedString(L"fault"));
    }
    s.stopUnconfirmed = o.GetNamedBoolean(L"stopUnconfirmed", false);
    s.cleaning = o.GetNamedBoolean(L"cleaning", false);
    s.cleaningsFinished = static_cast<int>(o.GetNamedNumber(L"cleaningsFinished", 0));
    s.charge = narrow(o.GetNamedString(L"charge", L""));
    s.timeToFull = optionalNumber(o, L"timeToFull");
    if (const auto left = optionalNumber(o, L"sessionsLeft")) s.sessionsLeft = static_cast<int>(*left);
    for (const auto& item : o.GetNamedArray(L"profiles", JsonArray())) {
        const auto p = item.GetObject();
        Profile profile;
        profile.slot = static_cast<int>(p.GetNamedNumber(L"slot", 0));
        profile.name = narrow(p.GetNamedString(L"name", L""));
        profile.fahrenheit = p.GetNamedNumber(L"fahrenheit", 0);
        profile.seconds = p.GetNamedNumber(L"seconds", 0);
        for (const auto& color : p.GetNamedArray(L"colors", JsonArray())) profile.colors.push_back(narrow(color.GetString()));
        s.profiles.push_back(profile);
    }
    return s;
}

// Uninstalling Puffy Companion leaves this file (see app/system.cpp). Stream Deck keeps a running
// plugin's files locked, so a short-lived command deletes the folder once this process has exited. If
// Stream Deck starts the plugin again meanwhile, it sees the file and exits again.
bool removeIfUninstalled() {
    const std::wstring marker = puffy::ipc::dataFolder() + L"\\remove-plugin";
    if (GetFileAttributesW(marker.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring folder = exe;
    folder = folder.substr(0, folder.find_last_of(L'\\'));
    // Never delete anything but the installed plugin's own folder.
    const std::wstring expected = L"\\Plugins\\dev.puffy.peak.sdPlugin";
    if (folder.size() < expected.size() || _wcsicmp(folder.c_str() + folder.size() - expected.size(), expected.c_str()) != 0) {
        return false;
    }
    const std::wstring parent = folder.substr(0, folder.find_last_of(L'\\'));
    std::wstring command = L"cmd.exe /d /c for /l %i in (1,1,20) do (ping -n 2 127.0.0.1 >nul & rmdir /s /q \"" + folder +
                           L"\" 2>nul & if not exist \"" + folder + L"\" (del /q \"" + marker + L"\" & exit))";
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                       parent.c_str(), &startup, &process)) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
    return true;
}

constexpr const char* orange = "#ff7a1a";
constexpr const char* red = "#ff453a";
constexpr const char* green = "#30d158";
constexpr const char* white = "#ffffff";
constexpr const char* gray = "#98989d";
constexpr const char* dim = "#48484a";

std::string text(int x, int y, int size, const char* color, const std::string& value, bool bold = false) {
    return "<text x='" + std::to_string(x) + "' y='" + std::to_string(y) + "' font-family='Segoe UI, sans-serif' font-size='" +
           std::to_string(size) + "' font-weight='" + (bold ? "600" : "400") + "' fill='" + color +
           "' text-anchor='middle'>" + xml(value) + "</text>";
}

std::string colorBar(const std::vector<std::string>& colors, int y, int height, double opacity = 1, int left = 20,
                     int width = 104) {
    if (colors.empty()) return "";
    std::string out;
    const int count = static_cast<int>(colors.size());
    const int gap = count > 1 ? 4 : 0;
    const int segment = (width - gap * (count - 1)) / count;
    for (int i = 0; i < count; ++i) {
        const bool off = colors[static_cast<size_t>(i)] == "#000000";
        out += "<rect x='" + std::to_string(left + i * (segment + gap)) + "' y='" + std::to_string(y) + "' width='" +
               std::to_string(segment) + "' height='" + std::to_string(height) + "' rx='4' fill='" +
               (off ? std::string("#2c2c2e") : colors[static_cast<size_t>(i)]) + "' opacity='" + format("%.2f", opacity) + "'/>";
    }
    return out;
}

std::string svg(const std::string& body, int width = 144, int height = 144) {
    const auto w = std::to_string(width);
    const auto h = std::to_string(height);
    const std::string document = "<svg xmlns='http://www.w3.org/2000/svg' width='" + w + "' height='" + h +
                                 "' viewBox='0 0 " + w + " " + h + "'><rect width='" + w + "' height='" + h +
                                 "' fill='#000'/>" + body + "</svg>";
    return "data:image/svg+xml;base64," + base64(document);
}

std::string offline(const State& s) {
    if (!s.linked) return svg(text(72, 66, 26, white, "Puffy", true) + text(72, 98, 17, gray, "Open app"));
    if (s.connection == "connecting") return svg(text(72, 66, 26, white, "Puffy", true) + text(72, 98, 17, gray, "Connecting"));
    return svg(text(72, 66, 26, white, "Puffy", true) + text(72, 98, 17, gray, "No Peak"));
}

std::string degrees(double fahrenheit) { return format("%.0f", fahrenheit) + "\xC2\xB0"; }

std::string ring(double progress) {
    const double circumference = 2 * 3.14159265 * 62;
    return "<circle cx='72' cy='72' r='62' fill='none' stroke='#2c2c2e' stroke-width='8'/>"
           "<circle cx='72' cy='72' r='62' fill='none' stroke='" + std::string(orange) +
           "' stroke-width='8' stroke-linecap='round' transform='rotate(-90 72 72)' stroke-dasharray='" +
           format("%.1f", circumference * std::clamp(progress, 0.0, 1.0)) + " 999'/>";
}

std::string sessionRing(const State& s) {
    return s.elapsed && s.total && *s.total > 0 ? ring(*s.elapsed / *s.total) : "";
}

std::string sessionImage(const State& s, int slot, bool hold) {
    if (s.connection != "connected") return offline(s);
    if (s.stopUnconfirmed) return svg(text(72, 64, 26, red, "CHECK", true) + text(72, 96, 16, gray, "stop unconfirmed"));
    if (s.heating) {
        std::string body = sessionRing(s);
        body += text(72, 48, 15, gray, s.cleaning ? "CLEANING" : s.state == "preheating" ? "HEATING" : "READY", true);
        body += text(72, 88, 40, orange, s.fahrenheit ? degrees(*s.fahrenheit) : "--", true);
        body += text(72, 118, 18, red, "STOP", true);
        return svg(body);
    }
    const int chosen = slot >= 0 ? slot : s.selected.value_or(0);
    const auto* profile = s.profile(chosen);
    if (!profile) return offline(s);
    std::string body = colorBar(profile->colors, 16, 12);
    body += text(72, 56, 20, white, shortened(profile->name, 10), true);
    body += text(72, 92, 32, white, degrees(profile->fahrenheit), true);
    body += text(72, 124, 17, s.canStart ? orange : dim, hold ? "HOLD TO START" : "START", true);
    if (!s.fault.empty()) body += text(72, 124, 17, red, s.fault == "tooHot" ? "STOPPED: HOT" : "STOPPED", true);
    return svg(body);
}

std::string profileImage(const State& s, int slot) {
    if (s.connection != "connected") return offline(s);
    const auto* profile = s.profile(slot);
    if (!profile) return offline(s);
    const bool selected = s.selected == slot;
    const double opacity = s.heating && !selected ? 0.4 : 1;
    std::string body;
    if (selected) body += "<rect x='4' y='4' width='136' height='136' rx='18' fill='none' stroke='" + std::string(orange) + "' stroke-width='6'/>";
    body += colorBar(profile->colors, 22, 14, opacity);
    body += text(72, 74, 22, s.heating && !selected ? dim : white, shortened(profile->name, 10), true);
    body += text(72, 108, 20, s.heating && !selected ? dim : gray,
                 degrees(profile->fahrenheit) + " \xC2\xB7 " + format("%.0f", profile->seconds) + "s");
    return svg(body);
}

std::string heatImage(const State& s) {
    if (s.connection != "connected") return offline(s);
    std::string body = text(72, 82, 44, s.heating && !s.cleaning ? white : dim, "+10\xC2\xB0", true);
    if (s.heating && s.target) body += text(72, 118, 17, gray, "to " + degrees(*s.target));
    return svg(body);
}

std::string cleanImage(const State& s, double fahrenheit, bool justCleaned) {
    if (s.connection != "connected") return offline(s);
    if (s.stopUnconfirmed) return svg(text(72, 64, 26, red, "CHECK", true) + text(72, 96, 16, gray, "stop unconfirmed"));
    if (s.heating && s.cleaning) {
        std::string body = sessionRing(s);
        body += text(72, 48, 15, gray, "CLEANING", true);
        body += text(72, 88, 40, orange, s.fahrenheit ? degrees(*s.fahrenheit) : "--", true);
        body += text(72, 118, 18, red, "STOP", true);
        return svg(body);
    }
    if (s.heating) return svg(text(72, 66, 26, dim, "Clean", true) + text(72, 98, 16, dim, "after the session"));
    if (s.fault == "cleaningNotFollowed") {
        return svg(text(72, 58, 24, red, "STOPPED", true) + text(72, 88, 15, gray, "heated more") + text(72, 108, 15, gray, "than it should"));
    }
    if (justCleaned) {
        return svg(text(72, 54, 26, green, "Clean", true) + text(72, 86, 16, white, "Once it's warm,") +
                   text(72, 108, 16, white, "wipe with a swab"));
    }
    std::string body = text(72, 50, 22, white, "Clean", true);
    body += text(72, 90, 32, white, degrees(fahrenheit), true);
    body += text(72, 124, 16, s.canStart ? orange : dim, "HOLD 2 S", true);
    return svg(body);
}

const char* batteryColor(double percent) { return percent < 12 ? red : percent < 30 ? orange : green; }

std::string duration(double seconds) {
    const int minutes = static_cast<int>(std::ceil(seconds / 60));
    if (minutes < 60) return std::to_string(minutes) + " min";
    return std::to_string(minutes / 60) + " h " + std::to_string(minutes % 60) + " min";
}

std::string batteryImage(const State& s) {
    if (s.connection != "connected") return offline(s);
    if (!s.battery) return svg(text(72, 66, 24, white, "Battery", true) + text(72, 98, 17, gray, "--"));
    const double percent = std::clamp(*s.battery, 0.0, 100.0);
    const char* color = batteryColor(percent);
    const bool charging = s.charge == "charging" || s.charge == "toppingUp";
    std::string body = "<rect x='30' y='18' width='76' height='36' rx='7' fill='none' stroke='" + std::string(gray) +
                       "' stroke-width='4'/><rect x='108' y='28' width='7' height='16' rx='2' fill='" + gray + "'/>";
    body += "<rect x='36' y='24' width='" + format("%.1f", 64 * percent / 100) + "' height='24' rx='3' fill='" + color + "'/>";
    if (charging) body += "<path d='M74 20 L60 38 L70 38 L64 52 L80 33 L70 33 Z' fill='#fff' stroke='#000' stroke-width='2'/>";
    body += text(72, 98, 36, white, format("%.0f", percent) + "%", true);
    std::string detail;
    if (charging && s.timeToFull && *s.timeToFull > 0) detail = duration(*s.timeToFull) + " to full";
    else if (charging) detail = "Charging";
    else if (s.charge == "full") detail = "Full";
    else if (s.charge == "paused") detail = "Too warm to charge";
    else if (percent < 12) detail = "Too low to heat";
    else if (s.sessionsLeft) detail = "~" + std::to_string(*s.sessionsLeft) + (*s.sessionsLeft == 1 ? " session" : " sessions");
    if (!detail.empty()) body += text(72, 126, 16, percent < 12 && !charging ? red : gray, detail);
    return svg(body);
}

std::string timeImage(const State& s) {
    if (s.connection != "connected") return offline(s);
    std::string body = text(72, 82, 44, s.active ? white : dim, "+10s", true);
    if (s.active && s.elapsed && s.total) body += text(72, 118, 17, gray, format("%.0f s left", std::max(0.0, *s.total - *s.elapsed)));
    return svg(body);
}

std::string dialSvg(const std::string& body) { return svg(body, 200, 100); }

std::string dialOffline(const State& s) {
    const char* detail = !s.linked ? "Open Puffy Companion" : s.connection == "connecting" ? "Connecting" : "No Peak";
    return dialSvg(text(100, 46, 22, white, "Puffy", true) + text(100, 74, 15, gray, detail));
}

std::string progressBar(const State& s, int y) {
    if (!s.elapsed || !s.total || *s.total <= 0) return "";
    const double progress = std::clamp(*s.elapsed / *s.total, 0.0, 1.0);
    return "<rect x='16' y='" + std::to_string(y) + "' width='168' height='6' rx='3' fill='#2c2c2e'/>"
           "<rect x='16' y='" + std::to_string(y) + "' width='" + format("%.1f", 168 * progress) +
           "' height='6' rx='3' fill='" + orange + "'/>";
}

std::string sessionDialImage(const State& s, int shown, bool hold) {
    if (s.connection != "connected") return dialOffline(s);
    if (s.stopUnconfirmed) return dialSvg(text(100, 46, 22, red, "CHECK THE PEAK", true) + text(100, 74, 14, gray, "push to stop again"));
    if (s.heating) {
        std::string body = text(100, 24, 13, gray, s.cleaning ? "CLEANING" : s.state == "preheating" ? "HEATING" : "READY", true);
        body += text(100, 60, 34, orange, s.fahrenheit ? degrees(*s.fahrenheit) : "--", true);
        body += progressBar(s, 72);
        body += text(100, 94, 13, red, "PUSH TO STOP", true);
        return dialSvg(body);
    }
    const auto* profile = s.profile(shown);
    if (!profile) return dialOffline(s);
    std::string body = colorBar(profile->colors, 8, 8, 1, 40, 120);
    body += text(100, 40, 19, white, shortened(profile->name, 14), true);
    body += text(100, 66, 17, gray, degrees(profile->fahrenheit) + " \xC2\xB7 " + format("%.0f", profile->seconds) + " s");
    if (!s.fault.empty()) {
        body += text(100, 92, 13, red, s.fault == "tooHot" ? "STOPPED: TOO HOT" : "STOPPED", true);
    } else {
        body += text(100, 92, 13, s.canStart ? orange : dim, hold ? "TURN \xC2\xB7 HOLD TO START" : "TURN \xC2\xB7 PUSH TO START", true);
    }
    return dialSvg(body);
}

std::string boostDialImage(const State& s) {
    if (s.connection != "connected") return dialOffline(s);
    if (!s.heating) {
        return dialSvg(text(100, 44, 20, dim, "Boost", true) + text(100, 70, 13, dim, "push +10\xC2\xB0 \xC2\xB7 turn +10 s"));
    }
    std::string body = text(100, 24, 13, gray, "TARGET", true);
    body += text(100, 56, 30, white, s.target ? degrees(*s.target) : "--", true);
    if (s.active && s.elapsed && s.total) {
        body += text(100, 78, 14, gray, format("%.0f s left", std::max(0.0, *s.total - *s.elapsed)));
    }
    body += text(100, 95, 12, orange, s.active ? "PUSH +10\xC2\xB0 \xC2\xB7 TURN +10 s" : "PUSH +10\xC2\xB0", true);
    return dialSvg(body);
}

std::string statusDialImage(const State& s) {
    if (s.connection != "connected") return dialOffline(s);
    std::string body = text(100, 24, 14, gray, shortened(s.name, 18), true);
    body += text(100, 60, 32, s.heating ? orange : white, s.fahrenheit ? degrees(*s.fahrenheit) : "--", true);
    std::string detail = s.state;
    if (s.battery) detail += " \xC2\xB7 " + format("%.0f", *s.battery) + "%";
    body += text(100, 88, 15, s.battery && *s.battery < 12 ? red : gray, detail);
    return dialSvg(body);
}

std::string cleanDialImage(const State& s, double fahrenheit, bool justCleaned) {
    if (s.connection != "connected") return dialOffline(s);
    if (s.stopUnconfirmed) return dialSvg(text(100, 46, 22, red, "CHECK THE PEAK", true) + text(100, 74, 14, gray, "push to stop again"));
    if (s.heating && s.cleaning) {
        std::string body = text(100, 24, 13, gray, "CLEANING", true);
        body += text(100, 60, 34, orange, s.fahrenheit ? degrees(*s.fahrenheit) : "--", true);
        body += progressBar(s, 72);
        body += text(100, 94, 13, red, "PUSH TO STOP", true);
        return dialSvg(body);
    }
    if (s.heating) return dialSvg(text(100, 44, 20, dim, "Clean", true) + text(100, 70, 13, dim, "after the session"));
    if (s.fault == "cleaningNotFollowed") {
        return dialSvg(text(100, 40, 18, red, "CLEANING STOPPED", true) + text(100, 68, 13, gray, "the Peak heated more than it should"));
    }
    if (justCleaned) {
        return dialSvg(text(100, 34, 20, green, "Cleaning is done", true) + text(100, 62, 14, white, "When it's just warm,") +
                       text(100, 82, 14, white, "wipe it with a dry swab"));
    }
    std::string body = text(100, 20, 13, gray, "CLEAN", true);
    const double choices[] = {300, 325, 350};
    for (int i = 0; i < 3; ++i) {
        const int x = 40 + i * 60;
        const bool chosen = std::abs(choices[i] - fahrenheit) < 1;
        if (chosen) body += "<rect x='" + std::to_string(x - 28) + "' y='32' width='56' height='32' rx='8' fill='#fff'/>";
        body += text(x, 55, chosen ? 19 : 16, chosen ? "#000" : gray, degrees(choices[i]), chosen);
    }
    body += text(100, 90, 13, s.canStart ? orange : dim, "TURN \xC2\xB7 HOLD 2 S TO START", true);
    return dialSvg(body);
}

std::string holdKeyImage(double progress, const std::string& title, const std::string& detail, bool started) {
    std::string body = ring(progress);
    if (started) return svg(body + text(72, 80, 22, orange, "STARTING", true));
    body += text(72, 62, 20, white, shortened(title, 10), true);
    body += text(72, 88, 17, gray, detail);
    body += text(72, 108, 11, orange, "KEEP HOLDING", true);
    return svg(body);
}

std::string holdDialImage(double progress, const std::string& title, const std::string& detail, bool started) {
    std::string body = "<rect x='16' y='68' width='168' height='6' rx='3' fill='#2c2c2e'/><rect x='16' y='68' width='" +
                       format("%.1f", 168 * std::clamp(progress, 0.0, 1.0)) + "' height='6' rx='3' fill='" + orange + "'/>";
    if (started) return dialSvg(body + text(100, 50, 22, orange, "STARTING", true));
    body += text(100, 32, 19, white, shortened(title, 14), true);
    body += text(100, 56, 15, gray, detail);
    body += text(100, 94, 13, orange, "KEEP HOLDING", true);
    return dialSvg(body);
}

class Socket {
public:
    ~Socket() { close(); }

    bool connect(int port) {
        session_ = WinHttpOpen(L"Puffy", WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0);
        if (!session_) return false;
        connection_ = WinHttpConnect(session_, L"127.0.0.1", static_cast<INTERNET_PORT>(port), 0);
        if (!connection_) return false;
        HINTERNET request = WinHttpOpenRequest(connection_, L"GET", L"/", nullptr, nullptr, nullptr, 0);
        if (!request) return false;
        WinHttpSetOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0);
        if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) ||
            !WinHttpReceiveResponse(request, nullptr)) {
            WinHttpCloseHandle(request);
            return false;
        }
        socket_ = WinHttpWebSocketCompleteUpgrade(request, 0);
        WinHttpCloseHandle(request);
        return socket_ != nullptr;
    }

    bool send(const std::string& message) {
        std::lock_guard lock(sendMutex_);
        if (!socket_) return false;
        return WinHttpWebSocketSend(socket_, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                                    const_cast<char*>(message.data()), static_cast<DWORD>(message.size())) == NO_ERROR;
    }

    bool receive(std::string& message) {
        message.clear();
        char buffer[8192];
        while (true) {
            DWORD read = 0;
            WINHTTP_WEB_SOCKET_BUFFER_TYPE type{};
            if (WinHttpWebSocketReceive(socket_, buffer, sizeof(buffer), &read, &type) != NO_ERROR) return false;
            if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) return false;
            message.append(buffer, read);
            if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE || type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE) return true;
        }
    }

    void close() {
        if (socket_) WinHttpCloseHandle(socket_);
        if (connection_) WinHttpCloseHandle(connection_);
        if (session_) WinHttpCloseHandle(session_);
        socket_ = connection_ = session_ = nullptr;
    }

private:
    HINTERNET session_ = nullptr;
    HINTERNET connection_ = nullptr;
    HINTERNET socket_ = nullptr;
    std::mutex sendMutex_;
};

struct Key {
    std::string action;
    int slot = -1;
    bool hold = true;
    double fahrenheit = 325;
    ULONGLONG downAt = 0;
    bool fired = false;
    std::string shown;
    bool isDial = false;
    ULONGLONG turnedAt = 0;
    // The profile a session dial was turned to, until the Peak catches up.
    std::optional<int> turnedTo;
};

class Plugin {
public:
    Socket socket;

    void readInfo(const std::string& json) {
        JsonObject info{nullptr};
        if (!JsonObject::TryParse(winrt::to_hstring(json), info)) return;
        std::lock_guard lock(mutex_);
        streamDeckVersion_ = narrow(info.GetNamedObject(L"application", JsonObject()).GetNamedString(L"version", L""));
        pluginVersion_ = narrow(info.GetNamedObject(L"plugin", JsonObject()).GetNamedString(L"version", L""));
        for (const auto& value : info.GetNamedArray(L"devices", JsonArray())) {
            if (value.ValueType() != JsonValueType::Object) continue;
            const auto device = value.GetObject();
            devices_[narrow(device.GetNamedString(L"id", L""))] = {narrow(device.GetNamedString(L"name", L"")),
                                                                    static_cast<int>(device.GetNamedNumber(L"type", 0))};
        }
    }

    void run(const std::string& uuid, const std::string& registerEvent) {
        socket.send("{\"event\":" + quoted(registerEvent) + ",\"uuid\":" + quoted(uuid) + "}");
        log("registered");
        quit_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::thread companion([this] { followCompanion(); });
        std::thread holds([this] { watchHolds(); });
        std::string message;
        while (socket.receive(message)) {
            try {
                handle(message);
            } catch (const winrt::hresult_error&) {
                log("skipped a message from Stream Deck");
            }
        }
        log("Stream Deck closed the connection");
        SetEvent(quit_);
        {
            std::lock_guard lock(mutex_);
            if (channel_) channel_.reset();
        }
        companion.join();
        holds.join();
    }

private:

    void handle(const std::string& message) {
        JsonObject event{nullptr};
        if (!JsonObject::TryParse(winrt::to_hstring(message), event)) return;
        const auto name = narrow(event.GetNamedString(L"event", L""));
        const auto context = narrow(event.GetNamedString(L"context", L""));
        const auto action = narrow(event.GetNamedString(L"action", L""));
        const auto payload = event.GetNamedObject(L"payload", JsonObject());

        if (name == "willAppear" || name == "didReceiveSettings") {
            {
                std::lock_guard lock(mutex_);
                auto& key = keys_[context];
                key.action = action;
                key.isDial = action == sessionDial || action == boostDial || action == statusDial || action == cleanDial;
                applySettings(key, payload.GetNamedObject(L"settings", JsonObject()));
                key.shown.clear();
            }
            redraw();
        } else if (name == "willDisappear") {
            std::lock_guard lock(mutex_);
            keys_.erase(context);
        } else if (name == "keyDown" || name == "dialDown") {
            keyDown(context);
        } else if (name == "keyUp" || name == "dialUp") {
            keyUp(context);
        } else if (name == "dialRotate") {
            turn(context, static_cast<int>(payload.GetNamedNumber(L"ticks", 0)));
        } else if (name == "touchTap") {
            tap(context);
        } else if (name == "propertyInspectorDidAppear" || name == "sendToPlugin") {
            sendProfiles(context, action);
        } else if (name == "deviceDidConnect") {
            const auto info = event.GetNamedObject(L"deviceInfo", JsonObject());
            {
                std::lock_guard lock(mutex_);
                devices_[narrow(event.GetNamedString(L"device", L""))] = {narrow(info.GetNamedString(L"name", L"")),
                                                                         static_cast<int>(info.GetNamedNumber(L"type", 0))};
            }
            sendDevices();
        } else if (name == "deviceDidDisconnect") {
            {
                std::lock_guard lock(mutex_);
                devices_.erase(narrow(event.GetNamedString(L"device", L"")));
            }
            sendDevices();
        }
    }

    void sendDevices() {
        std::shared_ptr<puffy::ipc::Channel> channel;
        JsonObject message;
        {
            std::lock_guard lock(mutex_);
            channel = channel_;
            message.SetNamedValue(L"type", JsonValue::CreateStringValue(L"devices"));
            message.SetNamedValue(L"streamDeck", JsonValue::CreateStringValue(winrt::to_hstring(streamDeckVersion_)));
            message.SetNamedValue(L"plugin", JsonValue::CreateStringValue(winrt::to_hstring(pluginVersion_)));
            JsonArray list;
            for (const auto& [id, device] : devices_) {
                JsonObject item;
                item.SetNamedValue(L"name", JsonValue::CreateStringValue(winrt::to_hstring(device.name)));
                item.SetNamedValue(L"type", JsonValue::CreateNumberValue(device.type));
                list.Append(item);
            }
            message.SetNamedValue(L"devices", list);
        }
        if (channel) channel->writeLine(winrt::to_string(message.Stringify()));
    }

    static void applySettings(Key& key, const JsonObject& settings) {
        const int fallback = key.action == profileAction ? 0 : -1;
        key.slot = static_cast<int>(settings.GetNamedNumber(L"slot", fallback));
        key.hold = settings.GetNamedBoolean(L"hold", true);
        const double fahrenheit = settings.GetNamedNumber(L"fahrenheit", 325);
        key.fahrenheit = fahrenheit == 300 || fahrenheit == 350 ? fahrenheit : 325;
    }

    void keyDown(const std::string& context) {
        State s;
        Key key;
        {
            std::lock_guard lock(mutex_);
            s = state_;
            const auto found = keys_.find(context);
            if (found == keys_.end()) return;
            key = found->second;
        }
        if (!s.linked) return openCompanion();
        if (s.connection != "connected") return command("{\"type\":\"show\"}", context);

        if (key.action == statusDial || key.action == batteryAction) return command("{\"type\":\"show\"}", context);
        if (key.action == boostDial) {
            if (s.heating && !s.cleaning) command("{\"type\":\"addHeat\"}", context);
            else showAlert(context);
            return;
        }
        if (key.action == sessionAction || key.action == sessionDial) {
            if (s.heating || s.stopUnconfirmed) {
                // Stopping never waits for the key to come back up.
                command("{\"type\":\"stop\"}", context);
                return;
            }
            if (!key.hold) return start(context, key, s);
            beginHold(context);
        } else if (key.action == heatAction) {
            if (s.heating && !s.cleaning) command("{\"type\":\"addHeat\"}", context);
            else showAlert(context);
        } else if (key.action == timeAction) {
            if (s.active) command("{\"type\":\"addTime\"}", context);
            else showAlert(context);
        } else if (key.action == cleanAction || key.action == cleanDial) {
            if (s.stopUnconfirmed || (s.heating && s.cleaning)) {
                command("{\"type\":\"stop\"}", context);
                return;
            }
            if (s.heating) return showAlert(context);
            beginHold(context);
        }
    }

    static bool needsHold(const Key& key) {
        return ((key.action == sessionAction || key.action == sessionDial) && key.hold) || key.action == cleanAction ||
               key.action == cleanDial;
    }

    static ULONGLONG holdFor(const Key& key) {
        return key.action == cleanAction || key.action == cleanDial ? cleanHoldMilliseconds : holdMilliseconds;
    }

    void beginHold(const std::string& context) {
        {
            std::lock_guard lock(mutex_);
            auto& key = keys_[context];
            key.downAt = GetTickCount64();
            key.fired = false;
        }
        redraw();
    }

    void start(const std::string& context, const Key& key, const State& s) {
        if (s.connection != "connected" || s.heating || !s.canStart) return showAlert(context);
        if (key.action == cleanAction || key.action == cleanDial) {
            command("{\"type\":\"clean\",\"fahrenheit\":" + format("%.0f", key.fahrenheit) + "}", context);
            return;
        }
        int slot = key.slot >= 0 ? key.slot : s.selected.value_or(-1);
        // A dial starts what it shows, even if the Peak hasn't caught up with the turn yet.
        if (key.action == sessionDial && key.turnedTo) slot = *key.turnedTo;
        if (slot < 0) return showAlert(context);
        command("{\"type\":\"start\",\"slot\":" + std::to_string(slot) + "}", context);
    }

    void watchHolds() {
        while (WaitForSingleObject(quit_, 40) == WAIT_TIMEOUT) {
            std::vector<std::pair<std::string, Key>> ready;
            bool holding = false;
            State s;
            {
                std::lock_guard lock(mutex_);
                s = state_;
                const ULONGLONG now = GetTickCount64();
                for (auto& [context, key] : keys_) {
                    if (key.downAt == 0 || key.fired || !needsHold(key)) continue;
                    holding = true;
                    if (now - key.downAt >= holdFor(key)) {
                        key.fired = true;
                        ready.emplace_back(context, key);
                    }
                }
            }
            if (holding) redraw();
            for (const auto& [context, key] : ready) start(context, key, s);
        }
    }

    void keyUp(const std::string& context) {
        State s;
        Key key;
        {
            std::lock_guard lock(mutex_);
            s = state_;
            const auto found = keys_.find(context);
            if (found == keys_.end()) return;
            key = found->second;
            found->second.downAt = 0;
            found->second.fired = false;
        }
        redraw();
        if (s.connection != "connected") return;
        if (key.downAt != 0 && needsHold(key)) {
            if (!key.fired && !s.heating) showAlert(context);
        } else if (key.action == profileAction) {
            if (s.heating) return showAlert(context);
            command("{\"type\":\"select\",\"slot\":" + std::to_string(key.slot) + "}", context);
        }
    }

    void turn(const std::string& context, int ticks) {
        if (ticks == 0) return;
        State s;
        Key key;
        {
            std::lock_guard lock(mutex_);
            s = state_;
            const auto found = keys_.find(context);
            if (found == keys_.end()) return;
            key = found->second;
        }
        if (s.connection != "connected") return;
        const ULONGLONG now = GetTickCount64();

        if (key.action == sessionDial) {
            if (s.heating || s.profiles.empty()) return;
            std::vector<int> slots;
            for (const auto& p : s.profiles) slots.push_back(p.slot);
            std::sort(slots.begin(), slots.end());
            const int from = key.turnedTo.value_or(s.selected.value_or(slots.front()));
            auto at = std::find(slots.begin(), slots.end(), from);
            int index = at == slots.end() ? 0 : static_cast<int>(at - slots.begin());
            const int count = static_cast<int>(slots.size());
            index = ((index + ticks) % count + count) % count;
            const int slot = slots[static_cast<size_t>(index)];
            {
                std::lock_guard lock(mutex_);
                auto& stored = keys_[context];
                stored.turnedTo = slot;
                stored.turnedAt = now;
            }
            redraw();
            command("{\"type\":\"select\",\"slot\":" + std::to_string(slot) + "}", context);
        } else if (key.action == cleanDial) {
            if (s.heating) return;
            const double fahrenheit = std::clamp(key.fahrenheit + 25.0 * (ticks > 0 ? 1 : -1), 300.0, 350.0);
            if (fahrenheit == key.fahrenheit) return;
            {
                std::lock_guard lock(mutex_);
                keys_[context].fahrenheit = fahrenheit;
            }
            redraw();
            socket.send("{\"event\":\"setSettings\",\"context\":" + quoted(context) + ",\"payload\":{\"fahrenheit\":" +
                        format("%.0f", fahrenheit) + "}}");
        } else if (key.action == boostDial) {
            // Only forward turns add time, and a fast spin adds it once.
            if (ticks < 0 || !s.active) return;
            if (now - key.turnedAt < turnMilliseconds) return;
            {
                std::lock_guard lock(mutex_);
                keys_[context].turnedAt = now;
            }
            command("{\"type\":\"addTime\"}", context);
        }
    }

    // A tap on the touch strip stops a session. It never starts one.
    void tap(const std::string& context) {
        State s;
        std::string action;
        {
            std::lock_guard lock(mutex_);
            s = state_;
            const auto found = keys_.find(context);
            if (found == keys_.end()) return;
            action = found->second.action;
        }
        if (!s.linked) return openCompanion();
        if (action == statusDial) return command("{\"type\":\"show\"}", context);
        if (action == cleanDial) {
            if ((s.heating && s.cleaning) || s.stopUnconfirmed) command("{\"type\":\"stop\"}", context);
            return;
        }
        if (s.heating || s.stopUnconfirmed) command("{\"type\":\"stop\"}", context);
    }

    void sendProfiles(const std::string& context, const std::string& action) {
        std::string profiles = "[";
        {
            std::lock_guard lock(mutex_);
            for (const auto& p : state_.profiles) {
                if (profiles.size() > 1) profiles += ",";
                profiles += "{\"slot\":" + std::to_string(p.slot) + ",\"name\":" + quoted(p.name) + "}";
            }
        }
        profiles += "]";
        socket.send("{\"event\":\"sendToPropertyInspector\",\"context\":" + quoted(context) + ",\"action\":" + quoted(action) +
                    ",\"payload\":{\"profiles\":" + profiles + "}}");
    }

    void command(const std::string& message, const std::string& context) {
        std::shared_ptr<puffy::ipc::Channel> channel;
        {
            std::lock_guard lock(mutex_);
            channel = channel_;
            lastContext_ = context;
        }
        if (!channel || !channel->writeLine(message)) showAlert(context);
    }

    void openCompanion() {
        std::vector<std::wstring> candidates;
        PWSTR programs = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_UserProgramFiles, 0, nullptr, &programs))) {
            candidates.push_back(std::wstring(programs) + L"\\Puffy Companion\\puffy-companion.exe");
        }
        CoTaskMemFree(programs);
        std::ifstream file(puffy::ipc::dataFolder() + L"\\companion.path");
        std::string last;
        std::getline(file, last);
        if (!last.empty()) candidates.emplace_back(winrt::to_hstring(last));
        for (const auto& path : candidates) {
            if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
            ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return;
        }
        log("Puffy Companion isn't installed, and hasn't run here");
    }

    void hear(const std::string& line) {
        JsonObject message{nullptr};
        if (!JsonObject::TryParse(winrt::to_hstring(line), message)) return;
        const auto type = narrow(message.GetNamedString(L"type", L""));
        if (type == "state") {
            {
                std::lock_guard lock(mutex_);
                state_ = parseState(message);
                if (lastFinished_ >= 0 && state_.cleaningsFinished > lastFinished_) cleanedAt_ = GetTickCount64();
                lastFinished_ = state_.cleaningsFinished;
            }
            redraw();
        } else if (type == "error") {
            log("companion: " + narrow(message.GetNamedString(L"message", L"")));
            std::string context;
            {
                std::lock_guard lock(mutex_);
                context = lastContext_;
            }
            if (!context.empty()) showAlert(context);
        }
    }

    void followCompanion() {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        while (WaitForSingleObject(quit_, 0) != WAIT_OBJECT_0) {
            std::shared_ptr<puffy::ipc::Channel> channel = puffy::ipc::connectToCompanion();
            if (!channel && removeIfUninstalled()) {
                log("Puffy Companion was uninstalled, so the plugin removes itself");
                logFile.close();
                ExitProcess(0);
            }
            if (!channel) {
                if (WaitForSingleObject(quit_, 2000) == WAIT_OBJECT_0) return;
                continue;
            }
            log("connected to the companion");
            {
                std::lock_guard lock(mutex_);
                channel_ = channel;
                state_.linked = true;
                lastFinished_ = -1;
            }
            sendDevices();
            redraw();
            std::string line;
            while (channel->readLine(line, quit_)) {
                try {
                    hear(line);
                } catch (const winrt::hresult_error&) {
                    log("skipped a message from the companion");
                }
            }
            log("lost the companion");
            {
                std::lock_guard lock(mutex_);
                channel_.reset();
                state_ = State{};
            }
            redraw();
        }
    }

    void redraw() {
        std::vector<std::tuple<std::string, std::string, bool>> changed;
        {
            std::lock_guard lock(mutex_);
            const ULONGLONG now = GetTickCount64();
            if (cleanedAt_ != 0 && (now - cleanedAt_ > cleanedNoteMilliseconds || state_.heating)) cleanedAt_ = 0;
            const bool justCleaned = cleanedAt_ != 0;
            for (auto& [context, key] : keys_) {
                // The Peak has caught up with the dial, or never will.
                if (key.turnedTo && (state_.selected == key.turnedTo || now - key.turnedAt > 3000 || state_.heating)) {
                    key.turnedTo.reset();
                }
                std::string image;
                if (key.downAt != 0 && needsHold(key) && !state_.heating) {
                    const double progress = static_cast<double>(now - key.downAt) / static_cast<double>(holdFor(key));
                    std::string title = "Clean";
                    std::string detail = degrees(key.fahrenheit);
                    if (key.action == sessionAction || key.action == sessionDial) {
                        int slot = key.slot >= 0 ? key.slot : state_.selected.value_or(0);
                        if (key.action == sessionDial && key.turnedTo) slot = *key.turnedTo;
                        const auto* profile = state_.profile(slot);
                        title = profile ? profile->name : "Start";
                        detail = profile ? degrees(profile->fahrenheit) : "";
                    }
                    image = key.isDial ? holdDialImage(progress, title, detail, key.fired)
                                       : holdKeyImage(progress, title, detail, key.fired);
                } else if (key.action == sessionDial) image = sessionDialImage(state_, key.turnedTo.value_or(state_.selected.value_or(0)), key.hold);
                else if (key.action == boostDial) image = boostDialImage(state_);
                else if (key.action == statusDial) image = statusDialImage(state_);
                else if (key.action == sessionAction) image = sessionImage(state_, key.slot, key.hold);
                else if (key.action == profileAction) image = profileImage(state_, key.slot);
                else if (key.action == heatAction) image = heatImage(state_);
                else if (key.action == timeAction) image = timeImage(state_);
                else if (key.action == cleanAction) image = cleanImage(state_, key.fahrenheit, justCleaned);
                else if (key.action == cleanDial) image = cleanDialImage(state_, key.fahrenheit, justCleaned);
                else if (key.action == batteryAction) image = batteryImage(state_);
                else continue;
                if (image == key.shown) continue;
                key.shown = image;
                changed.emplace_back(context, image, key.isDial);
            }
        }
        for (const auto& [context, image, isDial] : changed) {
            if (isDial) {
                socket.send("{\"event\":\"setFeedback\",\"context\":" + quoted(context) + ",\"payload\":{\"canvas\":" +
                            quoted(image) + "}}");
            } else {
                socket.send("{\"event\":\"setImage\",\"context\":" + quoted(context) + ",\"payload\":{\"image\":" +
                            quoted(image) + ",\"target\":0}}");
            }
        }
    }

    void showAlert(const std::string& context) {
        socket.send("{\"event\":\"showAlert\",\"context\":" + quoted(context) + "}");
    }

    std::mutex mutex_;
    std::map<std::string, Key> keys_;
    struct Device {
        std::string name;
        int type = 0;
    };
    std::map<std::string, Device> devices_;
    std::string streamDeckVersion_;
    std::string pluginVersion_;
    State state_;
    int lastFinished_ = -1;
    ULONGLONG cleanedAt_ = 0;
    std::shared_ptr<puffy::ipc::Channel> channel_;
    std::string lastContext_;
    HANDLE quit_ = nullptr;
};

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    if (removeIfUninstalled()) return 0;
    winrt::init_apartment(winrt::apartment_type::multi_threaded);

    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring folder = exe;
    folder = folder.substr(0, folder.find_last_of(L'\\'));
    logFile.open(folder + L"\\puffy-plugin.log", std::ios::trunc);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int port = 0;
    std::string uuid;
    std::string registerEvent;
    std::string info;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::wstring name = argv[i];
        const std::string value = winrt::to_string(argv[i + 1]);
        if (name == L"-port") port = std::atoi(value.c_str());
        if (name == L"-pluginUUID") uuid = value;
        if (name == L"-registerEvent") registerEvent = value;
        if (name == L"-info") info = value;
    }
    LocalFree(argv);
    if (port == 0 || uuid.empty() || registerEvent.empty()) {
        log("started without Stream Deck's arguments");
        return 1;
    }

    Plugin plugin;
    plugin.readInfo(info);
    if (!plugin.socket.connect(port)) {
        log("couldn't connect to Stream Deck on port " + std::to_string(port));
        return 1;
    }
    plugin.run(uuid, registerEvent);
    return 0;
}
