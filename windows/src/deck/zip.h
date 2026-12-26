#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Just enough zip for Stream Deck files: entries are stored, not compressed.
namespace puffy::zip {

struct Entry {
    // Forward slashes. A name ending in '/' is a folder.
    std::string name;
    std::string data;
};

uint32_t crc32(const std::string& data);

std::string archive(const std::vector<Entry>& entries);

std::vector<Entry> read(const std::string& archive);

}  // namespace puffy::zip
