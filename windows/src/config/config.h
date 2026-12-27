#pragma once

#include "device/peak_pro.h"

#include <chrono>
#include <string>
#include <vector>

// %LOCALAPPDATA%\Puffy\config.ini, which people edit by hand. What Puffy remembers by itself is in
// companion.ini.
namespace puffy::config {

enum class Updates { automatic, notify, off };

struct Config {
    Polling polling;
    std::chrono::seconds reconnect{3};
    std::chrono::seconds scan{6};
    Updates updates = Updates::automatic;
    std::chrono::hours checkEvery{24};
    bool closeQuits = false;
    bool cleaningNotice = true;

    bool operator==(const Config&) const = default;
};

struct Parsed {
    Config config;
    // One sentence per line Puffy couldn't use. The default stands in for each.
    std::vector<std::string> problems;
};

Parsed parse(const std::string& text);

// The file Puffy writes when there is none: every setting at its default, explained.
std::string defaultText();

}  // namespace puffy::config
