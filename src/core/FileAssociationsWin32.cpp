#include "FileAssociations.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

namespace {
constexpr wchar_t ClassesKey[] = L"Software\\Classes\\";
constexpr wchar_t ThumbnailProviderClassId[] = L"{6A829832-7D90-4C79-9B3C-277FD41E2AB6}";
constexpr wchar_t ThumbnailHandlerInterfaceId[] = L"{E357FCCD-A995-4576-B01F-234630154E96}";

bool setStringValue(HKEY root, const std::wstring& key, const wchar_t* name, const std::wstring& value) {
    HKEY handle = nullptr;
    if (RegCreateKeyExW(root, key.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &handle, nullptr)
        != ERROR_SUCCESS) {
        return false;
    }

    const LONG result = RegSetValueExW(
        handle,
        name,
        0,
        REG_SZ,
        reinterpret_cast<const BYTE*>(value.c_str()),
        static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t))
    );
    RegCloseKey(handle);
    return result == ERROR_SUCCESS;
}

bool ensureKey(HKEY root, const std::wstring& key) {
    HKEY handle = nullptr;
    const LONG result = RegCreateKeyExW(
        root, key.c_str(), 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &handle, nullptr
    );
    if (handle) RegCloseKey(handle);
    return result == ERROR_SUCCESS;
}

std::wstring getDefaultValue(const std::wstring& key) {
    HKEY handle = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_QUERY_VALUE, &handle) != ERROR_SUCCESS) {
        return {};
    }

    DWORD type = 0;
    DWORD bytes = 0;
    std::wstring value;
    if (RegQueryValueExW(handle, nullptr, nullptr, &type, nullptr, &bytes) == ERROR_SUCCESS
        && type == REG_SZ && bytes >= sizeof(wchar_t)) {
        value.resize(bytes / sizeof(wchar_t));
        if (RegQueryValueExW(
                handle,
                nullptr,
                nullptr,
                &type,
                reinterpret_cast<BYTE*>(value.data()),
                &bytes
            ) == ERROR_SUCCESS) {
            while (!value.empty() && value.back() == L'\0') value.pop_back();
        } else {
            value.clear();
        }
    }
    RegCloseKey(handle);
    return value;
}

void removeValue(const std::wstring& key, const wchar_t* name) {
    HKEY handle = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_SET_VALUE, &handle) == ERROR_SUCCESS) {
        RegDeleteValueW(handle, name ? name : L"");
        RegCloseKey(handle);
    }
}

void deleteTree(const std::wstring& key) {
    RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str());
}

std::wstring executablePath() {
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) return {};
    path.resize(length);
    return path;
}

std::vector<std::wstring> readRegisteredExtensions() {
    std::vector<std::wstring> extensions;
    HKEY handle = nullptr;
    const std::wstring key = L"Software\\openSusie\\FileAssociations";
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_QUERY_VALUE, &handle) != ERROR_SUCCESS) {
        return extensions;
    }

    for (DWORD index = 0;; ++index) {
        wchar_t name[256]{};
        DWORD nameLength = 256;
        const LONG result = RegEnumValueW(
            handle, index, name, &nameLength, nullptr, nullptr, nullptr, nullptr
        );
        if (result == ERROR_NO_MORE_ITEMS) break;
        if (result == ERROR_SUCCESS && nameLength > 0) {
            extensions.emplace_back(name, nameLength);
        }
    }
    RegCloseKey(handle);
    return extensions;
}

bool applyExtension(
    const std::wstring& executable,
    const std::wstring& extension,
    bool enabled
) {
    const std::wstring fileExtension = L"." + extension;
    const std::wstring progId = L"openSusie." + extension;
    const std::wstring extensionKey = std::wstring(ClassesKey) + fileExtension;
    const std::wstring progIdKey = std::wstring(ClassesKey) + progId;
    const std::wstring quotedExecutable = L"\"" + executable + L"\"";
    const std::wstring command = quotedExecutable + L" \"%1\"";
    const std::wstring openVerbKey = progIdKey + L"\\shell\\open";
    const std::wstring contextMenuKey
        = std::wstring(ClassesKey) + L"SystemFileAssociations\\" + fileExtension
        + L"\\shell\\openSusie";
    const std::wstring thumbnailKey
        = extensionKey + L"\\ShellEx\\" + ThumbnailHandlerInterfaceId;

    if (enabled) {
        bool succeeded = setStringValue(HKEY_CURRENT_USER, progIdKey, nullptr, L"openSusie image")
            && setStringValue(HKEY_CURRENT_USER, progIdKey + L"\\DefaultIcon", nullptr, quotedExecutable + L",0")
            && setStringValue(HKEY_CURRENT_USER, openVerbKey, L"MultiSelectModel", L"Document")
            && setStringValue(HKEY_CURRENT_USER, openVerbKey + L"\\command", nullptr, command)
            && ensureKey(HKEY_CURRENT_USER, extensionKey + L"\\OpenWithProgids")
            && setStringValue(HKEY_CURRENT_USER, extensionKey + L"\\OpenWithProgids", progId.c_str(), L"")
            && setStringValue(HKEY_CURRENT_USER, contextMenuKey, nullptr, L"Open with openSusie")
            && setStringValue(HKEY_CURRENT_USER, contextMenuKey, L"Icon", quotedExecutable)
            && setStringValue(HKEY_CURRENT_USER, contextMenuKey, L"MultiSelectModel", L"Document")
            && setStringValue(HKEY_CURRENT_USER, contextMenuKey + L"\\command", nullptr, command)
            && ensureKey(HKEY_CURRENT_USER, progIdKey + L"\\SupportedTypes")
            && setStringValue(HKEY_CURRENT_USER, progIdKey + L"\\SupportedTypes", fileExtension.c_str(), L"")
            && setStringValue(
                HKEY_CURRENT_USER,
                thumbnailKey,
                nullptr,
                ThumbnailProviderClassId
            );

        if (succeeded && getDefaultValue(extensionKey).empty()) {
            succeeded = setStringValue(HKEY_CURRENT_USER, extensionKey, nullptr, progId);
        }
        return succeeded;
    }

    if (getDefaultValue(extensionKey) == progId) removeValue(extensionKey, nullptr);
    removeValue(extensionKey + L"\\OpenWithProgids", progId.c_str());
    removeValue(progIdKey + L"\\SupportedTypes", fileExtension.c_str());
    deleteTree(contextMenuKey);
    deleteTree(thumbnailKey);
    deleteTree(progIdKey);
    return true;
}
} // namespace

namespace FileAssociations {
bool setEnabled(bool enabled, const std::vector<std::string>& extensions, std::string& error) {
    if (enabled && extensions.empty()) {
        error = "No image formats are currently supported by the loaded plugins.";
        return false;
    }

    const std::wstring executable = executablePath();
    if (executable.empty()) {
        error = "Could not determine the openSusie executable path.";
        return false;
    }

    const std::wstring stateKey = L"Software\\openSusie\\FileAssociations";
    const std::wstring thumbnailClassKey
        = std::wstring(ClassesKey) + L"CLSID\\" + ThumbnailProviderClassId;
    const std::filesystem::path providerPath
        = std::filesystem::path(executable).parent_path() / L"openSusie_thumbnail_provider.dll";
    if (enabled && !std::filesystem::exists(providerPath)) {
        error = "The openSusie thumbnail provider DLL is missing.";
        return false;
    }

    if (enabled
        && (!setStringValue(HKEY_CURRENT_USER, thumbnailClassKey, nullptr, L"openSusie Thumbnail Provider")
            || !setStringValue(
                HKEY_CURRENT_USER,
                thumbnailClassKey + L"\\InprocServer32",
                nullptr,
                providerPath.wstring()
            )
            || !setStringValue(
                HKEY_CURRENT_USER,
                thumbnailClassKey + L"\\InprocServer32",
                L"ThreadingModel",
                L"Apartment"
            ))) {
        error = "Windows could not register the openSusie thumbnail provider.";
        return false;
    }

    std::vector<std::wstring> requested;
    for (const std::string& extensionValue : extensions) {
        if (extensionValue.empty()) continue;
        std::wstring extension(extensionValue.begin(), extensionValue.end());
        if (std::find(requested.begin(), requested.end(), extension) == requested.end()) {
            requested.push_back(std::move(extension));
        }
    }

    const std::vector<std::wstring> previouslyRegistered = readRegisteredExtensions();
    if (enabled) {
        for (const std::wstring& oldExtension : previouslyRegistered) {
            if (std::find(requested.begin(), requested.end(), oldExtension) == requested.end()) {
                if (!applyExtension(executable, oldExtension, false)) {
                    error = "Windows could not remove an obsolete file association.";
                    return false;
                }
                removeValue(stateKey, oldExtension.c_str());
            }
        }
    }

    std::vector<std::wstring> toRemove = requested;
    if (!enabled) {
        for (const std::wstring& oldExtension : previouslyRegistered) {
            if (std::find(toRemove.begin(), toRemove.end(), oldExtension) == toRemove.end()) {
                toRemove.push_back(oldExtension);
            }
        }
    }

    const std::vector<std::wstring>& updates = enabled ? requested : toRemove;
    bool succeeded = true;
    for (const std::wstring& extension : updates) {
        succeeded = applyExtension(executable, extension, enabled);
        if (!succeeded) break;
        if (enabled) {
            succeeded = setStringValue(HKEY_CURRENT_USER, stateKey, extension.c_str(), L"1");
        } else {
            removeValue(stateKey, extension.c_str());
        }
        if (!succeeded) break;
    }

    if (!succeeded) {
        error = "Windows could not update the per-user file association registry.";
        return false;
    }

    if (!enabled) {
        deleteTree(stateKey);
        deleteTree(thumbnailClassKey);
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return true;
}
} // namespace FileAssociations