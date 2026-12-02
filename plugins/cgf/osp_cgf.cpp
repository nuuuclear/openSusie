#include "SusieExport.h"
#include "SusieImage.h"

#define CGF_MAX_PIXELS ((size_t)1 << 26)
#define CGF_IMPLEMENTATION
#include "cgf.h"

#include <cstdint>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <vector>

namespace {
const char* const PluginInfo[] = {
    "00IN",
    "CGF image decoder and encoder",
    "*.cgf",
    "CGF images"
};

const std::vector<std::string> Extensions = {".cgf"};
constexpr std::uint32_t MaxFrameCount = 100000;

struct CgfInput {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
    std::vector<std::uint8_t> ownedData;
};

struct CgfMetadata {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t frameCount = 0;
    std::size_t pixelCount = 0;
};

struct CgfAnimation {
    std::vector<std::uint8_t> data;
    CgfMetadata metadata;
};

std::uint32_t readUint32(const std::uint8_t* bytes) {
    return static_cast<std::uint32_t>(bytes[0])
        | (static_cast<std::uint32_t>(bytes[1]) << 8)
        | (static_cast<std::uint32_t>(bytes[2]) << 16)
        | (static_cast<std::uint32_t>(bytes[3]) << 24);
}

template<typename PathChar>
bool readFile(const PathChar* path, std::vector<std::uint8_t>& data) {
    if (!path || !*path) return false;

    try {
        std::ifstream file{std::filesystem::path(path), std::ios::binary};
        if (!file) return false;

        file.seekg(0, std::ios::end);
        const std::streamoff fileSize = static_cast<std::streamoff>(file.tellg());
        if (!file
        ||  fileSize <= 0
        ||  static_cast<std::uintmax_t>(fileSize) > std::numeric_limits<std::size_t>::max()
        ||  fileSize > std::numeric_limits<std::streamsize>::max()
        ) {
            return false;
        }

        data.resize(static_cast<std::size_t>(fileSize));
        file.seekg(0, std::ios::beg);
        file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));

        return file.gcount()
            == static_cast<std::streamsize>(data.size());

    } catch (const std::filesystem::filesystem_error&) {
        return false;
    }
}

template<typename PathChar>
int loadInput(
    const PathChar* source,
    std::size_t sourceSize,
    unsigned int flags,
    CgfInput& input
) {
    if (!source) return SPI_NOT_SUPPORT;

    if (flags & SPI_INPUT_MEMORY) {
        if (sourceSize == 0) return SPI_NOT_SUPPORT;
        input.data = reinterpret_cast<const std::uint8_t*>(source);
        input.size = sourceSize;
        return SPI_ALL_RIGHT;
    }

    if (!readFile(source, input.ownedData)) return SPI_FILE_READ_ERROR;
    input.data = input.ownedData.data();
    input.size = input.ownedData.size();
    return SPI_ALL_RIGHT;
}

bool readMetadata(const std::uint8_t* data, std::size_t size, CgfMetadata& metadata) {
    if (!data || !cgf_verify_memory(data, size)) return false;

    const std::uint32_t width = readUint32(data + 8);
    const std::uint32_t height = readUint32(data + 12);
    const std::uint32_t frameCount = readUint32(data + 16);
    if (!width
    ||  !height
    ||  !frameCount
    ||  width > static_cast<std::uint32_t>(std::numeric_limits<int>::max())
    ||  height > static_cast<std::uint32_t>(std::numeric_limits<int>::max())
    ||  frameCount > MaxFrameCount
    ||  static_cast<std::size_t>(width) > CGF_MAX_PIXELS / height
    ) {
        return false;
    }

    metadata.width = width;
    metadata.height = height;
    metadata.frameCount = frameCount;
    metadata.pixelCount = static_cast<std::size_t>(width) * height;
    return true;
}

bool decodeFrame(
    const std::uint8_t* data,
    std::size_t size,
    const CgfMetadata& metadata,
    std::uint32_t frameIndex,
    std::vector<std::uint32_t>& pixels,
    std::uint32_t* durationMs = nullptr
) {
    pixels.resize(metadata.pixelCount);
    cgf_frame_info frameInfo{};
    if (!cgf_load_frame_memory(
            data, size, frameIndex, pixels.data(), pixels.size(), &frameInfo
        )) {
        
        return false;
    }

    if (durationMs)
        *durationMs = frameInfo.duration;
    
    return true;
}

void convertPixelsToRgba(std::vector<std::uint32_t>& pixels) {
    auto* rgba = reinterpret_cast<std::uint8_t*>(pixels.data());
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        const std::uint32_t pixel = pixels[i];
        rgba[i * 4 + 0] = static_cast<std::uint8_t>(pixel >> 24);
        rgba[i * 4 + 1] = static_cast<std::uint8_t>(pixel >> 16);
        rgba[i * 4 + 2] = static_cast<std::uint8_t>(pixel >> 8);
        rgba[i * 4 + 3] = static_cast<std::uint8_t>(pixel);
    }
}

template<typename BufferChar>
int checkInput(const BufferChar* buffer, std::size_t bufferSize, unsigned int flags) {
    if (!buffer || ((flags & SPI_INPUT_MEMORY) && bufferSize == 0)) {
        return SPI_NOT_SUPPORT;
    }
    return SPI_ALL_RIGHT;
}

template<typename BufferChar>
int getPictureInfo(
    const BufferChar* buffer,
    std::size_t bufferSize,
    unsigned int flags,
    SusiePictureInfo* pictureInfo
) {
    const int inputResult = checkInput(buffer, bufferSize, flags);
    if (inputResult != SPI_ALL_RIGHT) return inputResult;
    if (!pictureInfo) return SPI_OTHER_ERROR;

    try {
        CgfInput input;
        const int loadResult = loadInput(buffer, bufferSize, flags, input);
        if (loadResult != SPI_ALL_RIGHT) return loadResult;

        CgfMetadata metadata;
        std::vector<std::uint32_t> firstFrame;
        if (!readMetadata(input.data, input.size, metadata)
            || !decodeFrame(input.data, input.size, metadata, 0, firstFrame)) {
            return SPI_NOT_SUPPORT;
        }

        SusieSetPictureInfo(
            pictureInfo,
            static_cast<int>(metadata.width),
            static_cast<int>(metadata.height)
        );
        return SPI_ALL_RIGHT;
    } catch (const std::bad_alloc&) {
        return SPI_NO_MEMORY;
    } catch (const std::length_error&) {
        return SPI_NO_MEMORY;
    }
}

template<typename BufferChar>
int getPicture(
    const BufferChar* buffer,
    std::size_t bufferSize,
    unsigned int flags,
    HANDLE* bitmapInfo,
    HANDLE* bitmapData,
    SusieProgressCallback progress,
    std::intptr_t userData
) {
    if (!bitmapInfo || !bitmapData) return SPI_OTHER_ERROR;
    *bitmapInfo = nullptr;
    *bitmapData = nullptr;

    const int inputResult = checkInput(buffer, bufferSize, flags);
    if (inputResult != SPI_ALL_RIGHT) return inputResult;
    if (!SusieReportProgress(progress, 0, 1, userData)) return SPI_ABORT;

    try {
        CgfInput input;
        const int loadResult = loadInput(buffer, bufferSize, flags, input);
        if (loadResult != SPI_ALL_RIGHT) return loadResult;

        CgfMetadata metadata;
        std::vector<std::uint32_t> pixels;
        if (!readMetadata(input.data, input.size, metadata)
            || !decodeFrame(input.data, input.size, metadata, 0, pixels)) {
            return SPI_NOT_SUPPORT;
        }
        convertPixelsToRgba(pixels);

        if (!SusieWriteRgbaDib(
                reinterpret_cast<const std::uint8_t*>(pixels.data()),
                static_cast<int>(metadata.width),
                static_cast<int>(metadata.height),
                bitmapInfo,
                bitmapData
            )) {
            return SPI_NO_MEMORY;
        }
        if (!SusieReportProgress(progress, 1, 1, userData)) {
            SusieReleasePicture(bitmapInfo, bitmapData);
            return SPI_ABORT;
        }
        return SPI_ALL_RIGHT;
    } catch (const std::bad_alloc&) {
        return SPI_NO_MEMORY;
    } catch (const std::length_error&) {
        return SPI_NO_MEMORY;
    }
}

template<typename PathChar>
int saveFile(const PathChar* path, const void* data, std::size_t size) {
    if (!path || !*path) return SPI_OTHER_ERROR;
    if (size > static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max())) {
        return SPI_FILE_WRITE_ERROR;
    }

    try {
        std::ofstream file{std::filesystem::path(path), std::ios::binary};
        if (!file) return SPI_FILE_WRITE_ERROR;
        file.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
        file.close();
        return file ? SPI_ALL_RIGHT : SPI_FILE_WRITE_ERROR;
    } catch (const std::filesystem::filesystem_error&) {
        return SPI_FILE_WRITE_ERROR;
    }
}

template<typename PathChar>
int createPicture(
    const PathChar* path,
    unsigned int flags,
    void** bitmapInfo,
    void** bitmapData,
    SusiePictureInfo* pictureInfo,
    SusieProgressCallback progress,
    std::intptr_t userData,
    const std::vector<std::uint8_t>& rgba,
    int width,
    int height
) {
    if (!path || !bitmapInfo || !bitmapData)
        return SPI_OTHER_ERROR;
    if (flags & SPI_OUTPUT_MEMORY)
        return SPI_NOT_SUPPORT;
    if (width <= 0 || height <= 0 || static_cast<std::size_t>(width) > CGF_MAX_PIXELS / height) 
        return SPI_NOT_SUPPORT;
    if (!SusieReportProgress(progress, 0, 1, userData))
        return SPI_ABORT;

    if (pictureInfo) {
        SusieSetPictureInfo(pictureInfo, width, height);
    }

    try {
        const std::size_t pixelCount = static_cast<std::size_t>(width) * height;
        if (rgba.size() != pixelCount * 4) return SPI_OTHER_ERROR;

        std::unique_ptr<cgf_image, decltype(&cgf_free)> image(
            cgf_create(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), 1, 0),
            &cgf_free
        );

        if (!image) return SPI_NO_MEMORY;

        for (std::size_t i = 0; i < pixelCount; ++i) {
            image->pixels[i] = (static_cast<std::uint32_t>(rgba[i * 4 + 0]) << 24)
                | (static_cast<std::uint32_t>(rgba[i * 4 + 1]) << 16)
                | (static_cast<std::uint32_t>(rgba[i * 4 + 2]) << 8)
                | rgba[i * 4 + 3];
        }

        cgf_options options = cgf_default_options();
        void* encodedData = nullptr;
        std::size_t encodedSize = 0;
        if (!cgf_save_memory(image.get(), &options, &encodedData, &encodedSize)) {
            return SPI_NO_MEMORY;
        }
        std::unique_ptr<void, decltype(&cgf_free_memory)> encoded(
            encodedData, &cgf_free_memory
        );

        const int writeResult = saveFile(path, encodedData, encodedSize);
        if (writeResult != SPI_ALL_RIGHT) return writeResult;
        return SusieReportProgress(progress, 1, 1, userData)
            ? SPI_ALL_RIGHT
            : SPI_ABORT;
    } catch (const std::bad_alloc&) {
        return SPI_NO_MEMORY;
    } catch (const std::length_error&) {
        return SPI_NO_MEMORY;
    }
}

template<typename PathChar>
int createPictureFromDib(
    const PathChar* path,
    unsigned int flags,
    void** bitmapInfo,
    void** bitmapData,
    SusiePictureInfo* pictureInfo,
    SusieProgressCallback progress,
    std::intptr_t userData
) {
    if (flags & SPI_OUTPUT_MEMORY) return SPI_NOT_SUPPORT;
    if (!path || !bitmapInfo || !bitmapData) return SPI_OTHER_ERROR;

    try {
        std::vector<std::uint8_t> rgba;
        int width = 0;
        int height = 0;
        if (!SusieConvertDibToRgba(*bitmapInfo, *bitmapData, rgba, width, height)) {
            return SPI_NOT_SUPPORT;
        }
        return createPicture(
            path, flags, bitmapInfo, bitmapData, pictureInfo, progress, userData,
            rgba, width, height
        );
    } catch (const std::bad_alloc&) {
        return SPI_NO_MEMORY;
    } catch (const std::length_error&) {
        return SPI_NO_MEMORY;
    }
}
} // namespace

SUSIE_EXPORT int WINAPI GetPluginInfo(int infoNumber, LPSTR buffer, int bufferLength) {
    return SusieWritePluginInfo(
        infoNumber, buffer, bufferLength, PluginInfo,
        static_cast<int>(sizeof(PluginInfo) / sizeof(PluginInfo[0]))
    );
}

SUSIE_EXPORT int WINAPI IsSupported(LPCSTR filename, DWORD_PTR) {
    return SusieHasFileExtension(filename, Extensions) ? 1 : 0;
}

SUSIE_EXPORT int WINAPI IsSupportedW(LPCWSTR filename, DWORD_PTR) {
    if (!filename) return 0;

    const wchar_t* extension = nullptr;
    for (const wchar_t* cursor = filename; *cursor; ++cursor) {
        if (*cursor == L'/' || *cursor == L'\\') {
            extension = nullptr;
        } else if (*cursor == L'.') {
            extension = cursor;
        }
    }

    return extension
        && extension[1]
        && std::towlower(extension[0]) == L'.'
        && std::towlower(extension[1]) == L'c'
        && extension[2]
        && std::towlower(extension[2]) == L'g'
        && extension[3]
        && std::towlower(extension[3]) == L'f'
        && extension[4] == L'\0';
}

SUSIE_EXPORT int WINAPI GetPictureInfo(
    LPCSTR buffer,
    std::size_t bufferSize,
    unsigned int flags,
    SusiePictureInfo* pictureInfo
) {
    return getPictureInfo(buffer, bufferSize, flags, pictureInfo);
}

SUSIE_EXPORT int WINAPI GetPictureInfoW(
    LPCWSTR buffer,
    std::size_t bufferSize,
    unsigned int flags,
    SusiePictureInfo* pictureInfo
) {
    return getPictureInfo(buffer, bufferSize, flags, pictureInfo);
}

SUSIE_EXPORT int WINAPI GetPicture(
    LPCSTR buffer,
    std::size_t bufferSize,
    unsigned int flags,
    HANDLE* bitmapInfo,
    HANDLE* bitmapData,
    SusieProgressCallback progress,
    std::intptr_t userData
) {
    return getPicture(
        buffer, bufferSize, flags, bitmapInfo, bitmapData, progress, userData
    );
}

SUSIE_EXPORT int WINAPI GetPictureW(
    LPCWSTR buffer,
    std::size_t bufferSize,
    unsigned int flags,
    HANDLE* bitmapInfo,
    HANDLE* bitmapData,
    SusieProgressCallback progress,
    std::intptr_t userData
) {
    return getPicture(
        buffer, bufferSize, flags, bitmapInfo, bitmapData, progress, userData
    );
}

SUSIE_EXPORT std::uint32_t WINAPI OpenSusieGetAnimationApiVersion() {
    return SUSIE_ANIMATION_API_VERSION;
}

template<typename PathChar>
int openAnimation(
    const PathChar* path,
    HANDLE* animationHandle,
    std::uint32_t* frameCount,
    std::uint32_t* loopCount
) {
    if (!animationHandle || !frameCount || !loopCount) return SPI_OTHER_ERROR;
    *animationHandle = nullptr;
    *frameCount = 0;
    *loopCount = 1;
    if (!path) return SPI_NOT_SUPPORT;

    try {
        auto animation = std::make_unique<CgfAnimation>();
        if (!readFile(path, animation->data)
        ||  !readMetadata(animation->data.data(), animation->data.size(), animation->metadata)
        ||  animation->metadata.frameCount < 2
        ) {
            return SPI_NOT_SUPPORT;
        }

        std::vector<std::uint32_t> firstFrame;
        if (!decodeFrame(
                animation->data.data(),
                animation->data.size(),
                animation->metadata,
                0,
                firstFrame
            )) {
            return SPI_NOT_SUPPORT;
        }

        *frameCount = animation->metadata.frameCount;
        *animationHandle = animation.release();
        return SPI_ALL_RIGHT;
    } catch (const std::bad_alloc&) {
        return SPI_NO_MEMORY;
    } catch (const std::length_error&) {
        return SPI_NO_MEMORY;
    }
}

SUSIE_EXPORT int WINAPI OpenSusieOpenAnimation(
    LPCSTR path,
    DWORD_PTR,
    HANDLE* animationHandle,
    std::uint32_t* frameCount,
    std::uint32_t* loopCount
) {
    return openAnimation(path, animationHandle, frameCount, loopCount);
}

SUSIE_EXPORT int WINAPI OpenSusieOpenAnimationW(
    LPCWSTR path,
    DWORD_PTR,
    HANDLE* animationHandle,
    std::uint32_t* frameCount,
    std::uint32_t* loopCount
) {
    return openAnimation(path, animationHandle, frameCount, loopCount);
}

SUSIE_EXPORT int WINAPI OpenSusieGetAnimationFrame(
    HANDLE animationHandle,
    std::uint32_t frameIndex,
    HANDLE* bitmapInfo,
    HANDLE* bitmapData,
    std::uint32_t* durationMs
) {
    if (!bitmapInfo || !bitmapData || !durationMs) return SPI_OTHER_ERROR;
    *bitmapInfo = nullptr;
    *bitmapData = nullptr;
    *durationMs = 0;

    auto* animation = static_cast<CgfAnimation*>(animationHandle);
    if (!animation || frameIndex >= animation->metadata.frameCount) {
        return SPI_NOT_SUPPORT;
    }

    try {
        std::vector<std::uint32_t> pixels;
        std::uint32_t duration = 0;
        if (!decodeFrame(
                animation->data.data(),
                animation->data.size(),
                animation->metadata,
                frameIndex,
                pixels,
                &duration
            )) {
            return SPI_NOT_SUPPORT;
        }
        convertPixelsToRgba(pixels);
        if (!SusieWriteRgbaDib(
                reinterpret_cast<const std::uint8_t*>(pixels.data()),
                static_cast<int>(animation->metadata.width),
                static_cast<int>(animation->metadata.height),
                bitmapInfo,
                bitmapData
            )) {
            return SPI_NO_MEMORY;
        }
        *durationMs = duration;
        return SPI_ALL_RIGHT;
    } catch (const std::bad_alloc&) {
        return SPI_NO_MEMORY;
    } catch (const std::length_error&) {
        return SPI_NO_MEMORY;
    }
}

SUSIE_EXPORT void WINAPI OpenSusieCloseAnimation(HANDLE animationHandle) {
    delete static_cast<CgfAnimation*>(animationHandle);
}

SUSIE_EXPORT int WINAPI CreatePicture(
    LPCSTR path,
    unsigned int flags,
    void** bitmapInfo,
    void** bitmapData,
    SusiePictureInfo* pictureInfo,
    SusieProgressCallback progress,
    std::intptr_t userData
) {
    return createPictureFromDib(
        path, flags, bitmapInfo, bitmapData, pictureInfo, progress, userData
    );
}

SUSIE_EXPORT int WINAPI CreatePictureW(
    LPCWSTR path,
    unsigned int flags,
    void** bitmapInfo,
    void** bitmapData,
    SusiePictureInfo* pictureInfo,
    SusieProgressCallback progress,
    std::intptr_t userData
) {
    return createPictureFromDib(
        path, flags, bitmapInfo, bitmapData, pictureInfo, progress, userData
    );
}