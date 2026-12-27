#include "update/release.h"

#include <windows.h>
#include <bcrypt.h>

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace puffy::update {

using namespace winrt::Windows::Data::Json;

namespace {

constexpr std::string_view tagPrefix = "windows-v";
constexpr std::string_view setupName = "PuffySetup.exe";
constexpr std::string_view downloads = "https://github.com/w2log/puffy/releases/download/";
constexpr std::string_view digestPrefix = "sha256:";

std::string text(const JsonObject& object, const wchar_t* key) {
    const auto value = object.TryLookup(key);
    return value && value.ValueType() == JsonValueType::String ? winrt::to_string(value.GetString()) : std::string();
}

bool isTrue(const JsonObject& object, const wchar_t* key) {
    const auto value = object.TryLookup(key);
    return value && value.ValueType() == JsonValueType::Boolean && value.GetBoolean();
}

bool isSha256(const std::string& hex) {
    return hex.size() == 64 && hex.find_first_not_of("0123456789abcdef") == std::string::npos;
}

std::optional<Release> setupIn(const JsonObject& release, const std::string& version) {
    const auto assets = release.TryLookup(L"assets");
    if (!assets || assets.ValueType() != JsonValueType::Array) return std::nullopt;
    for (const auto& item : assets.GetArray()) {
        if (item.ValueType() != JsonValueType::Object) continue;
        const auto asset = item.GetObject();
        if (text(asset, L"name") != setupName || text(asset, L"state") != "uploaded") continue;
        const auto url = text(asset, L"browser_download_url");
        const auto digest = text(asset, L"digest");
        const auto size = asset.TryLookup(L"size");
        if (!url.starts_with(downloads) || !digest.starts_with(digestPrefix)) continue;
        if (!size || size.ValueType() != JsonValueType::Number) continue;
        const double bytes = size.GetNumber();
        const Release found{version, url, digest.substr(digestPrefix.size()), bytes >= 1 && bytes <= double(largestSetup) ? static_cast<uint64_t>(bytes) : 0};
        if (isSha256(found.sha256) && found.size > 0) return found;
    }
    return std::nullopt;
}

}  // namespace

std::optional<Version> parseVersion(const std::string& text) {
    int parts[3] = {};
    const char* at = text.data();
    const char* end = at + text.size();
    for (int i = 0; i < 3; ++i) {
        if (i > 0 && (at == end || *at++ != '.')) return std::nullopt;
        const auto read = std::from_chars(at, end, parts[i]);
        if (read.ec != std::errc() || parts[i] < 0) return std::nullopt;
        at = read.ptr;
    }
    if (at != end) return std::nullopt;
    return Version{parts[0], parts[1], parts[2]};
}

std::optional<Release> newerRelease(const std::string& json, const std::string& current) {
    JsonArray releases{nullptr};
    if (!JsonArray::TryParse(winrt::to_hstring(json), releases)) throw std::runtime_error("GitHub's answer wasn't a list of releases.");
    auto newest = parseVersion(current);
    if (!newest) return std::nullopt;
    std::optional<Release> found;
    for (const auto& item : releases) {
        if (item.ValueType() != JsonValueType::Object) continue;
        const auto release = item.GetObject();
        const auto tag = text(release, L"tag_name");
        if (!tag.starts_with(tagPrefix) || isTrue(release, L"draft") || isTrue(release, L"prerelease")) continue;
        const auto name = tag.substr(tagPrefix.size());
        const auto version = parseVersion(name);
        if (!version || *version <= *newest) continue;
        if (auto setup = setupIn(release, name)) {
            found = std::move(setup);
            newest = version;
        }
    }
    return found;
}

std::string sha256(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return {};
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, nullptr, 0, nullptr, 0, 0) < 0) return {};
    std::vector<char> buffer(64 * 1024);
    bool ok = true;
    while (ok && file) {
        file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        ok = BCryptHashData(hash, reinterpret_cast<PUCHAR>(buffer.data()), static_cast<ULONG>(file.gcount()), 0) >= 0;
    }
    UCHAR digest[32] = {};
    ok = ok && file.eof() && BCryptFinishHash(hash, digest, sizeof(digest), 0) >= 0;
    BCryptDestroyHash(hash);
    if (!ok) return {};
    std::string hex;
    for (const auto byte : digest) {
        hex += "0123456789abcdef"[byte >> 4];
        hex += "0123456789abcdef"[byte & 15];
    }
    return hex;
}

bool isIntact(const std::filesystem::path& file, const Release& release) {
    std::error_code error;
    return std::filesystem::file_size(file, error) == release.size && !error && sha256(file) == release.sha256;
}

}  // namespace puffy::update
