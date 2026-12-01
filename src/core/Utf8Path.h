#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <utility>

namespace Utf8Path {
inline std::filesystem::path fromUtf8(std::string_view value) {
    std::u8string encoded;
    encoded.reserve(value.size());
    for (char byte : value) {
        encoded.push_back(static_cast<char8_t>(static_cast<unsigned char>(byte)));
    }
    return std::filesystem::path(std::move(encoded));
}

inline std::string toUtf8(const std::filesystem::path& path) {
    const std::u8string encoded = path.u8string();
    return std::string(reinterpret_cast<const char*>(encoded.data()), encoded.size());
}
}