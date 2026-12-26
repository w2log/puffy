#pragma once

#include "device/battery_learner.h"

#include <filesystem>
#include <string>

// battery.json, meant to be shared with the iPhone app so samples from both can merge.
namespace puffy::battery {

// `lastSeen` is only for this device, so leave it out of anything sent.
std::string format(const Book& book, bool withLastSeen = true);
// Throws when it can't be read. Skips samples it doesn't understand.
Book parse(const std::string& json);

// Empty when there's no file. An unreadable one is set aside, not overwritten.
Book load(const std::filesystem::path& file);
void save(const std::filesystem::path& file, const Book& book);

std::string isoDate(double unixSeconds);
std::optional<double> parseIsoDate(const std::string& text);

}  // namespace puffy::battery
