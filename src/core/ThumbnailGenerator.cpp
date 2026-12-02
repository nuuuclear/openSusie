#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include "ThumbnailGenerator.h"

#include "plugin/PluginManager.h"
#include "core/Utf8Path.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <string>
#include <utility>

namespace {
void appendPngData(void* context, void* data, int size) {
    auto* bytes = static_cast<std::vector<std::uint8_t>*>(context);
    const auto* start = static_cast<const std::uint8_t*>(data);
    bytes->insert(bytes->end(), start, start + size);
}

std::uint8_t interpolate(
    std::uint8_t topLeft,
    std::uint8_t topRight,
    std::uint8_t bottomLeft,
    std::uint8_t bottomRight,
    double x,
    double y
) {
    const double top = topLeft + (topRight - topLeft) * x;
    const double bottom = bottomLeft + (bottomRight - bottomLeft) * x;
    return static_cast<std::uint8_t>(std::clamp(std::lround(top + (bottom - top) * y), 0l, 255l));
}

bool rgbaBufferSize(int width, int height, std::size_t& size) {
    if (width <= 0 || height <= 0) return false;
    const std::size_t rowPixels = static_cast<std::size_t>(width);
    const std::size_t rows = static_cast<std::size_t>(height);
    if (rowPixels > std::numeric_limits<std::size_t>::max() / 4 / rows) return false;
    size = rowPixels * rows * 4;
    return true;
}
} // namespace

namespace ThumbnailGenerator {
bool create(
    const std::filesystem::path& imagePath,
    const std::filesystem::path& pluginDirectory,
    int maxWidth,
    int maxHeight,
    Image& thumbnail,
    std::string& error
) {
    thumbnail = {};
    if (maxWidth <= 0 || maxWidth > 2048 || maxHeight <= 0 || maxHeight > 2048) {
        error = "Thumbnail dimensions must be between 1 and 2048 pixels.";
        return false;
    }

    PluginManager plugins;
    plugins.loadPluginsFromFolder(pluginDirectory);

    DecodedImage decoded;
    if (!plugins.decodeImage(Utf8Path::toUtf8(imagePath), decoded)) {
        error = "No loaded image plugin could decode the file.";
        return false;
    }

    std::size_t decodedBytes = 0;
    if (!rgbaBufferSize(decoded.width, decoded.height, decodedBytes)
        || decodedBytes != decoded.pixels.size()) {
        error = "The image plugin returned invalid pixel data.";
        return false;
    }

    const double scale = std::min(
        1.0,
        std::min(
            static_cast<double>(maxWidth) / decoded.width,
            static_cast<double>(maxHeight) / decoded.height
        )
    );
    const int outputWidth = std::max(1, static_cast<int>(std::floor(decoded.width * scale)));
    const int outputHeight = std::max(1, static_cast<int>(std::floor(decoded.height * scale)));
    thumbnail.width = outputWidth;
    thumbnail.height = outputHeight;

    if (outputWidth == decoded.width && outputHeight == decoded.height) {
        thumbnail.pixels = std::move(decoded.pixels);
        return true;
    }

    thumbnail.pixels.resize(static_cast<std::size_t>(outputWidth) * outputHeight * 4);
    struct Sample {
        int first;
        int second;
        double fraction;
    };

    std::vector<Sample> horizontalSamples(static_cast<std::size_t>(outputWidth));
    for (int x = 0; x < outputWidth; ++x) {
        const double sourceX = std::clamp(
            (x + 0.5) * decoded.width / outputWidth - 0.5,
            0.0,
            static_cast<double>(decoded.width - 1)
        );
        const int x0 = static_cast<int>(sourceX);
        horizontalSamples[static_cast<std::size_t>(x)] = {
            x0,
            std::min(x0 + 1, decoded.width - 1),
            sourceX - x0
        };
    }

    for (int y = 0; y < outputHeight; ++y) {
        const double sourceY = std::clamp(
            (y + 0.5) * decoded.height / outputHeight - 0.5,
            0.0,
            static_cast<double>(decoded.height - 1)
        );
        const int y0 = static_cast<int>(sourceY);
        const int y1 = std::min(y0 + 1, decoded.height - 1);
        const double fractionY = sourceY - y0;
        const std::size_t sourceRow0 = static_cast<std::size_t>(y0) * decoded.width * 4;
        const std::size_t sourceRow1 = static_cast<std::size_t>(y1) * decoded.width * 4;

        for (int x = 0; x < outputWidth; ++x) {
            const Sample& sample = horizontalSamples[static_cast<std::size_t>(x)];
            const std::size_t source0 = sourceRow0 + static_cast<std::size_t>(sample.first) * 4;
            const std::size_t source1 = sourceRow0 + static_cast<std::size_t>(sample.second) * 4;
            const std::size_t source2 = sourceRow1 + static_cast<std::size_t>(sample.first) * 4;
            const std::size_t source3 = sourceRow1 + static_cast<std::size_t>(sample.second) * 4;
            const std::size_t destination
                = (static_cast<std::size_t>(y) * outputWidth + x) * 4;

            for (int channel = 0; channel < 4; ++channel) {
                const std::size_t offset = static_cast<std::size_t>(channel);
                thumbnail.pixels[destination + offset] = interpolate(
                    decoded.pixels[source0 + offset],
                    decoded.pixels[source1 + offset],
                    decoded.pixels[source2 + offset],
                    decoded.pixels[source3 + offset],
                    sample.fraction,
                    fractionY
                );
            }
        }
    }

    return true;
}

bool writePng(const Image& image, const std::filesystem::path& outputPath, std::string& error) {
    std::size_t imageBytes = 0;
    if (!rgbaBufferSize(image.width, image.height, imageBytes)
        || imageBytes != image.pixels.size()
        || image.width > std::numeric_limits<int>::max() / 4) {
        error = "Cannot write a thumbnail with invalid pixel data.";
        return false;
    }

    std::vector<std::uint8_t> encoded;
    if (!stbi_write_png_to_func(
            appendPngData,
            &encoded,
            image.width,
            image.height,
            4,
            image.pixels.data(),
            image.width * 4
        )) {
        error = "Could not encode the thumbnail as PNG.";
        return false;
    }

    std::ofstream output(outputPath, std::ios::binary | std::ios::trunc);
    if (!output) {
        error = "Could not create the thumbnail file.";
        return false;
    }
    output.write(reinterpret_cast<const char*>(encoded.data()), static_cast<std::streamsize>(encoded.size()));
    if (!output) {
        error = "Could not write the thumbnail file.";
        return false;
    }
    return true;
}
} // namespace ThumbnailGenerator
