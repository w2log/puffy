#include "config/config.h"

#include <algorithm>
#include <charconv>
#include <functional>
#include <sstream>

namespace puffy::config {

namespace {

std::string trimmed(std::string text) {
    const auto isSpace = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
    while (!text.empty() && isSpace(text.back())) text.pop_back();
    text.erase(text.begin(), std::find_if_not(text.begin(), text.end(), isSpace));
    return text;
}

std::string lowercase(std::string text) {
    for (char& c : text) {
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    }
    return text;
}

struct Setting {
    const char* section;
    const char* key;
    // Returns what the value has to be when it can't be used, or nothing.
    std::function<std::string(Config&, const std::string&)> set;
};

template <class Duration>
Setting number(const char* section, const char* key, int64_t least, int64_t most, std::function<Duration&(Config&)> field) {
    return {section, key, [=](Config& config, const std::string& value) -> std::string {
                int64_t n = 0;
                const auto end = value.data() + value.size();
                const auto read = std::from_chars(value.data(), end, n);
                if (read.ec != std::errc() || read.ptr != end || n < least || n > most) {
                    return "a whole number from " + std::to_string(least) + " to " + std::to_string(most);
                }
                field(config) = Duration(static_cast<typename Duration::rep>(n));
                return {};
            }};
}

const std::vector<Setting>& settings() {
    using std::chrono::hours;
    using std::chrono::milliseconds;
    using std::chrono::seconds;
    using P = Polling;
    static const std::vector<Setting> all = {
        number<milliseconds>("polling", "default", P::least.count(), P::most.count(),
                             [](Config& c) -> milliseconds& { return c.polling.normal; }),
        number<milliseconds>("polling", "idle", P::least.count(), P::most.count(),
                             [](Config& c) -> milliseconds& { return c.polling.idle; }),
        number<seconds>("polling", "idle_after", 10, 3600, [](Config& c) -> seconds& { return c.polling.idleAfter; }),
        number<milliseconds>("polling", "heating", P::heatingLeast.count(), P::heatingMost.count(),
                             [](Config& c) -> milliseconds& { return c.polling.heating; }),
        number<seconds>("polling", "battery", 1, 600, [](Config& c) -> seconds& { return c.polling.battery; }),
        number<seconds>("polling", "device_settings", 10, 3600, [](Config& c) -> seconds& { return c.polling.settings; }),
        number<seconds>("connection", "reconnect", 1, 300, [](Config& c) -> seconds& { return c.reconnect; }),
        number<seconds>("connection", "search", 3, 30, [](Config& c) -> seconds& { return c.scan; }),
        {"updates", "mode", [](Config& c, const std::string& value) -> std::string {
             if (value == "automatic") c.updates = Updates::automatic;
             else if (value == "notify") c.updates = Updates::notify;
             else if (value == "off") c.updates = Updates::off;
             else return "automatic, notify or off";
             return {};
         }},
        number<hours>("updates", "check_every", 1, 720, [](Config& c) -> hours& { return c.checkEvery; }),
        {"window", "close_button", [](Config& c, const std::string& value) -> std::string {
             if (value != "hide" && value != "quit") return "hide or quit";
             c.closeQuits = value == "quit";
             return {};
         }},
        {"notifications", "cleaning_done", [](Config& c, const std::string& value) -> std::string {
             if (value != "on" && value != "off") return "on or off";
             c.cleaningNotice = value == "on";
             return {};
         }},
    };
    return all;
}

}  // namespace

Parsed parse(const std::string& text) {
    Parsed parsed;
    std::istringstream lines(text.starts_with("\xEF\xBB\xBF") ? text.substr(3) : text);
    std::string line;
    std::string section;
    for (int at = 1; std::getline(lines, line); ++at) {
        line = lowercase(trimmed(line.substr(0, line.find_first_of("#;"))));
        if (line.empty()) continue;
        const auto problem = [&](const std::string& what) {
            parsed.problems.push_back("Line " + std::to_string(at) + ": " + what);
        };
        if (line.front() == '[' && line.back() == ']') {
            section = trimmed(line.substr(1, line.size() - 2));
            const bool known = std::any_of(settings().begin(), settings().end(), [&](const Setting& s) { return s.section == section; });
            if (!known) problem("there's no section [" + section + "].");
            continue;
        }
        const auto equals = line.find('=');
        if (equals == std::string::npos) {
            problem("a setting looks like name = value.");
            continue;
        }
        const auto key = trimmed(line.substr(0, equals));
        const auto value = trimmed(line.substr(equals + 1));
        const auto found = std::find_if(settings().begin(), settings().end(),
                                        [&](const Setting& s) { return s.section == section && s.key == key; });
        if (found == settings().end()) {
            problem("there's no setting " + key + (section.empty() ? "." : " in [" + section + "]."));
            continue;
        }
        if (const auto wanted = found->set(parsed.config, value); !wanted.empty()) problem(key + " has to be " + wanted + ".");
    }
    return parsed;
}

std::string defaultText() {
    return R"(# Settings for Puffy Companion. Save this file and Puffy uses it right away.
# Delete a line, or the whole file, to go back to the defaults.
#
# Puffy's safety limits (temperature, time, the 600 F cutoff) aren't settings.

[polling]
# How often Puffy reads the Peak, in milliseconds. 1000 is one second.
# Connected and not heating (500 to 5000)
default = 1000
# Connected, but not used for a while (500 to 5000). A higher number asks less of the Peak.
idle = 1000
# How long that while is, in seconds (10 to 3600). Opening Puffy counts as using it.
idle_after = 60
# While heating (200 to 500)
heating = 300
# How often to read the battery, in seconds (1 to 600), when not heating
battery = 3
# How often to read lights, charge limit and the rest, in seconds (10 to 3600), when not heating
device_settings = 30

[connection]
# Seconds between tries when the Peak is out of reach (1 to 300)
reconnect = 3
# How long Find Peak searches, in seconds (3 to 30)
search = 6

[updates]
# automatic: download updates from GitHub and install them while Puffy isn't being used
# notify: say when there's an update, and install it only when you click
# off: never check by itself
mode = automatic
# Hours between checks (1 to 720)
check_every = 24

[window]
# What the X does. hide: Puffy keeps running in the notification area. quit: Puffy closes
close_button = hide

[notifications]
# Say when cleaning is done, if the window isn't in front (on or off)
cleaning_done = on
)";
}

}  // namespace puffy::config
