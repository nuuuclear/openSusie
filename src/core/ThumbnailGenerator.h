#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace ThumbnailGenerator {
struct Image {
    std::vector<std::uint8_t> pixels;
    int width = 0;
    int height = 0;
};

bool create(
    const std::filesystem::path& imagePath,
    const std::filesystem::path& pluginDirectory,
    int maxWidth,
    int maxHeight,
    Image& thumbnail,
    std::string& error
);

bool writePng(const Image& image, const std::filesystem::path& outputPath, std::string& error);
}
