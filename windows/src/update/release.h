#pragma once

#include <compare>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

// Which of the releases on GitHub is newer than this Puffy Companion, and whether a download is really it.
namespace puffy::update {

struct Version {
    int major = 0;
    int minor = 0;
    int patch = 0;

    auto operator<=>(const Version&) const = default;
};

// Only 1.2.3, nothing around it.
std::optional<Version> parseVersion(const std::string& text);

struct Release {
    std::string version;
    // PuffySetup.exe on GitHub
    std::string url;
    std::string sha256;
    uint64_t size = 0;

    bool operator==(const Release&) const = default;
};

inline constexpr uint64_t largestSetup = 100 * 1024 * 1024;

// From GitHub's list of releases, which the iPhone app shares. Skips drafts, prereleases and any release
// without a setup and its SHA-256. Throws if `json` isn't a list of releases.
std::optional<Release> newerRelease(const std::string& json, const std::string& current);

// Lowercase hex, or empty if the file can't be read.
std::string sha256(const std::filesystem::path& file);

bool isIntact(const std::filesystem::path& file, const Release& release);

}  // namespace puffy::update
