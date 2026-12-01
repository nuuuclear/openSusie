#include "FileAssociations.h"
#include "core/Utf8Path.h"

#include <CoreServices/CoreServices.h>
#include <SDL3/SDL.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <utility>

namespace {
std::string toUtf8(CFStringRef value) {
    if (!value) return {};
    const CFIndex length = CFStringGetLength(value);
    const CFIndex capacity = CFStringGetMaximumSizeForEncoding(length, kCFStringEncodingUTF8) + 1;
    std::string result(static_cast<std::size_t>(capacity), '\0');
    if (!CFStringGetCString(value, result.data(), capacity, kCFStringEncodingUTF8)) return {};
    result.resize(std::char_traits<char>::length(result.c_str()));
    return result;
}

CFStringRef fromUtf8(const std::string& value) {
    return CFStringCreateWithCString(kCFAllocatorDefault, value.c_str(), kCFStringEncodingUTF8);
}

std::filesystem::path statePath() {
    char* preferencePath = SDL_GetPrefPath("openSusie", "openSusie");
    if (!preferencePath) return {};
    const std::filesystem::path result = std::filesystem::path(preferencePath) / "file-associations";
    SDL_free(preferencePath);
    return result;
}

CFURLRef quickLookGeneratorUrl(CFBundleRef appBundle) {
    CFURLRef appUrl = CFBundleCopyBundleURL(appBundle);
    if (!appUrl) return nullptr;
    CFStringRef appPathString = CFURLCopyFileSystemPath(appUrl, kCFURLPOSIXPathStyle);
    CFRelease(appUrl);
    if (!appPathString) return nullptr;

    const std::filesystem::path appPath = Utf8Path::fromUtf8(toUtf8(appPathString));
    CFRelease(appPathString);
    const std::filesystem::path generatorPath = appPath
        / "Contents" / "Library" / "QuickLook" / "openSusie.qlgenerator";
    CFStringRef generatorPathString = fromUtf8(generatorPath.string());
    if (!generatorPathString) return nullptr;
    CFURLRef generatorUrl = CFURLCreateWithFileSystemPath(
        kCFAllocatorDefault,
        generatorPathString,
        kCFURLPOSIXPathStyle,
        true
    );
    CFRelease(generatorPathString);
    return generatorUrl;
}

std::map<std::string, std::string> readState(const std::filesystem::path& path) {
    std::map<std::string, std::string> state;
    std::ifstream input(path);
    std::string line;
    while (std::getline(input, line)) {
        const std::size_t separator = line.find('\t');
        if (separator != std::string::npos) {
            state[line.substr(0, separator)] = line.substr(separator + 1);
        }
    }
    return state;
}

bool writeState(const std::filesystem::path& path, const std::map<std::string, std::string>& state) {
    std::error_code fileError;
    std::filesystem::create_directories(path.parent_path(), fileError);
    if (fileError) return false;
    std::ofstream output(path, std::ios::trunc);
    if (!output) return false;
    for (const auto& [extension, previousHandler] : state) {
        output << extension << '\t' << previousHandler << '\n';
    }
    return output.good();
}

std::string defaultHandler(CFStringRef contentType) {
    CFStringRef handler = LSCopyDefaultRoleHandlerForContentType(contentType, kLSRolesAll);
    if (!handler) return {};
    const std::string result = toUtf8(handler);
    CFRelease(handler);
    return result;
}
} // namespace

namespace FileAssociations {
bool setEnabled(bool enabled, const std::vector<std::string>& extensions, std::string& error) {
    CFBundleRef bundle = CFBundleGetMainBundle();
    CFStringRef bundleIdentifier = bundle ? CFBundleGetIdentifier(bundle) : nullptr;
    if (!bundleIdentifier) {
        error = "Could not determine the openSusie bundle identifier.";
        return false;
    }

    CFURLRef bundleUrl = CFBundleCopyBundleURL(bundle);
    if (!bundleUrl || LSRegisterURL(bundleUrl, true) != noErr) {
        if (bundleUrl) CFRelease(bundleUrl);
        error = "Could not register the openSusie application with Launch Services.";
        return false;
    }
    CFRelease(bundleUrl);

    CFURLRef generatorUrl = quickLookGeneratorUrl(bundle);
    if (!generatorUrl) {
        error = "Could not locate the openSusie Quick Look thumbnail generator.";
        return false;
    }
    const std::filesystem::path generatorPath = [&]() {
        CFStringRef path = CFURLCopyFileSystemPath(generatorUrl, kCFURLPOSIXPathStyle);
        if (!path) return std::filesystem::path{};
        const std::filesystem::path result = Utf8Path::fromUtf8(toUtf8(path));
        CFRelease(path);
        return result;
    }();
    if (enabled && !std::filesystem::exists(generatorPath)) {
        CFRelease(generatorUrl);
        error = "The openSusie Quick Look thumbnail generator is missing.";
        return false;
    }
    if (enabled) {
        if (LSRegisterURL(generatorUrl, true) != noErr) {
            CFRelease(generatorUrl);
            error = "Could not register the openSusie Quick Look thumbnail generator.";
            return false;
        }
    } else {
        LSUnregisterURL(generatorUrl);
    }
    CFRelease(generatorUrl);

    const std::filesystem::path path = statePath();
    if (path.empty()) {
        error = "Could not locate the openSusie preferences directory.";
        return false;
    }

    std::map<std::string, std::string> state = readState(path);
    const std::string ownIdentifier = toUtf8(bundleIdentifier);
    if (enabled) {
        if (extensions.empty()) {
            error = "No image formats are currently supported by the loaded plugins.";
            return false;
        }

        std::map<std::string, std::string> retainedState;
        for (const auto& [extension, previousHandler] : state) {
            if (std::find(extensions.begin(), extensions.end(), extension) != extensions.end()) {
                retainedState.emplace(extension, previousHandler);
                continue;
            }

            CFStringRef extensionTag = fromUtf8(extension);
            if (!extensionTag) continue;
            CFStringRef contentType = UTTypeCreatePreferredIdentifierForTag(
                kUTTagClassFilenameExtension,
                extensionTag,
                CFSTR("public.data")
            );
            CFRelease(extensionTag);
            if (!contentType) continue;
            if (defaultHandler(contentType) == ownIdentifier) {
                CFStringRef previous = previousHandler == "-" ? nullptr : fromUtf8(previousHandler);
                const OSStatus status = LSSetDefaultRoleHandlerForContentType(
                    contentType,
                    kLSRolesAll,
                    previous
                );
                if (previous) CFRelease(previous);
                if (status != noErr) {
                    CFRelease(contentType);
                    error = "Launch Services could not remove the obsolete ." + extension + " association.";
                    return false;
                }
            }
            CFRelease(contentType);
        }
        state = std::move(retainedState);

        for (const std::string& extension : extensions) {
            if (extension.empty()) continue;
            CFStringRef extensionTag = fromUtf8(extension);
            if (!extensionTag) continue;
            CFStringRef contentType = UTTypeCreatePreferredIdentifierForTag(
                kUTTagClassFilenameExtension,
                extensionTag,
                CFSTR("public.data")
            );
            CFRelease(extensionTag);
            if (!contentType) continue;

            if (state.find(extension) == state.end()) {
                const std::string previousHandler = defaultHandler(contentType);
                state[extension] = previousHandler.empty() ? "-" : previousHandler;
            }
            const OSStatus status = LSSetDefaultRoleHandlerForContentType(
                contentType,
                kLSRolesAll,
                bundleIdentifier
            );
            CFRelease(contentType);
            if (status != noErr) {
                error = "Launch Services could not register ." + extension + ".";
                return false;
            }
        }

        if (!writeState(path, state)) {
            error = "Could not save the previous Launch Services associations.";
            return false;
        }
    } else {
        for (const auto& [extension, previousHandler] : state) {
            CFStringRef extensionTag = fromUtf8(extension);
            if (!extensionTag) continue;
            CFStringRef contentType = UTTypeCreatePreferredIdentifierForTag(
                kUTTagClassFilenameExtension,
                extensionTag,
                CFSTR("public.data")
            );
            CFRelease(extensionTag);
            if (!contentType) continue;

            if (defaultHandler(contentType) == ownIdentifier) {
                CFStringRef previous = previousHandler == "-" ? nullptr : fromUtf8(previousHandler);
                const OSStatus status = LSSetDefaultRoleHandlerForContentType(
                    contentType,
                    kLSRolesAll,
                    previous
                );
                if (previous) CFRelease(previous);
                if (status != noErr) {
                    CFRelease(contentType);
                    error = "Launch Services could not restore the previous ." + extension + " handler.";
                    return false;
                }
            }
            CFRelease(contentType);
        }
        std::error_code fileError;
        std::filesystem::remove(path, fileError);
        if (fileError) {
            error = "Could not remove the saved Launch Services associations: " + fileError.message();
            return false;
        }
    }

    return true;
}
} // namespace FileAssociations