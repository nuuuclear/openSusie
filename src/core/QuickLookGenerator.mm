#include "ThumbnailGenerator.h"
#include "core/Utf8Path.h"

#include <CoreGraphics/CoreGraphics.h>
#include <CoreServices/CoreServices.h>
#include <QuickLook/QuickLook.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>

namespace {
bool urlPath(CFURLRef url, std::filesystem::path& path) {
    CFStringRef value = CFURLCopyFileSystemPath(url, kCFURLPOSIXPathStyle);
    if (!value) return false;
    const CFIndex length = CFStringGetLength(value);
    const CFIndex capacity = CFStringGetMaximumSizeForEncoding(length, kCFStringEncodingUTF8) + 1;
    std::string utf8(static_cast<std::size_t>(capacity), '\0');
    const bool success = CFStringGetCString(value, utf8.data(), capacity, kCFStringEncodingUTF8);
    CFRelease(value);
    if (!success) return false;
    utf8.resize(std::char_traits<char>::length(utf8.c_str()));
    path = Utf8Path::fromUtf8(utf8);
    return true;
}

bool pluginDirectory(std::filesystem::path& path) {
    CFBundleRef bundle = CFBundleGetBundleWithIdentifier(CFSTR("com.opensusie.quicklook"));
    if (!bundle) return false;

    CFURLRef bundleUrl = CFBundleCopyBundleURL(bundle);
    if (!bundleUrl) return false;
    std::filesystem::path generatorPath;
    const bool success = urlPath(bundleUrl, generatorPath);
    CFRelease(bundleUrl);
    if (!success) return false;

    const std::filesystem::path appBundle = generatorPath
        .parent_path().parent_path().parent_path().parent_path();
    path = appBundle / "Contents" / "MacOS" / "plugins";
    return true;
}

} // namespace

extern "C" OSStatus GenerateThumbnailForURL(
    void*,
    QLThumbnailRequestRef thumbnailRequest,
    CFURLRef url,
    CFStringRef,
    CFDictionaryRef options,
    CGSize maximumSize
) {
    std::filesystem::path imagePath;
    std::filesystem::path pluginsPath;
    if (!urlPath(url, imagePath) || !pluginDirectory(pluginsPath)) return noErr;

    const int width = static_cast<int>(std::ceil(maximumSize.width));
    const int height = static_cast<int>(std::ceil(maximumSize.height));
    ThumbnailGenerator::Image image;
    std::string error;
    if (!ThumbnailGenerator::create(imagePath, pluginsPath, width, height, image, error)) return noErr;

    CFDataRef pixelData = CFDataCreate(
        kCFAllocatorDefault,
        image.pixels.data(),
        static_cast<CFIndex>(image.pixels.size())
    );
    if (!pixelData) return memFullErr;
    CGDataProviderRef provider = CGDataProviderCreateWithCFData(pixelData);
    CFRelease(pixelData);
    if (!provider) return memFullErr;

    CGColorSpaceRef colorSpace = CGColorSpaceCreateDeviceRGB();
    if (!colorSpace) {
        CGDataProviderRelease(provider);
        return memFullErr;
    }

    CGImageRef cgImage = CGImageCreate(
        image.width,
        image.height,
        8,
        32,
        static_cast<std::size_t>(image.width) * 4,
        colorSpace,
        kCGBitmapByteOrder32Big | kCGImageAlphaLast,
        provider,
        nullptr,
        false,
        kCGRenderingIntentDefault
    );
    CGColorSpaceRelease(colorSpace);
    CGDataProviderRelease(provider);
    if (!cgImage) return memFullErr;

    QLThumbnailRequestSetImage(thumbnailRequest, cgImage, options);
    CGImageRelease(cgImage);
    return noErr;
}

extern "C" void CancelThumbnailGeneration(void*, QLThumbnailRequestRef) {}