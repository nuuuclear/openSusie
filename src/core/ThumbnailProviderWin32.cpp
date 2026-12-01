#include "ThumbnailGenerator.h"

#define DllGetClassObject openSusieDeclaredDllGetClassObject
#define DllCanUnloadNow openSusieDeclaredDllCanUnloadNow
#include <windows.h>
#include <propsys.h>
#include <shobjidl.h>
#include <thumbcache.h>
#undef DllGetClassObject
#undef DllCanUnloadNow

#include <algorithm>
#include <array>
#include <atomic>
#include <filesystem>
#include <new>
#include <string>

namespace {
constexpr CLSID ThumbnailProviderClassId
    = {0x6a829832, 0x7d90, 0x4c79, {0x9b, 0x3c, 0x27, 0x7f, 0xd4, 0x1e, 0x2a, 0xb6}};

HMODULE moduleHandle = nullptr;
std::atomic<long> activeObjects = 0;
std::atomic<long> serverLocks = 0;

std::filesystem::path modulePath() {
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(moduleHandle, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) return {};
    path.resize(length);
    return path;
}

std::string toUtf8(const std::wstring& value) {
    if (value.empty()) return {};
    const int length = WideCharToMultiByte(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr
    );
    if (length <= 0) return {};
    std::string result(static_cast<std::size_t>(length), '\0');
    if (WideCharToMultiByte(
            CP_UTF8,
            0,
            value.data(),
            static_cast<int>(value.size()),
            result.data(),
            length,
            nullptr,
            nullptr
        ) != length) {
        return {};
    }
    return result;
}

HRESULT copyStreamToTemporaryFile(IStream* stream, std::filesystem::path& path) {
    STATSTG streamInfo{};
    HRESULT result = stream->Stat(&streamInfo, STATFLAG_DEFAULT);
    if (FAILED(result)) return result;

    const std::filesystem::path sourceName(streamInfo.pwcsName ? streamInfo.pwcsName : L"");
    const std::wstring extension = sourceName.extension().wstring();
    CoTaskMemFree(streamInfo.pwcsName);
    if (extension.size() < 2 || extension.size() > 16
        || !std::all_of(extension.begin() + 1, extension.end(), [](wchar_t ch) {
               return (ch >= L'a' && ch <= L'z')
                   || (ch >= L'A' && ch <= L'Z')
                   || (ch >= L'0' && ch <= L'9')
                   || ch == L'-'
                   || ch == L'_';
           })) {
        return E_INVALIDARG;
    }

    GUID id{};
    result = CoCreateGuid(&id);
    if (FAILED(result)) return result;
    wchar_t idString[40]{};
    if (!StringFromGUID2(id, idString, 40)) return E_FAIL;

    std::error_code fileError;
    const std::filesystem::path temporaryDirectory = std::filesystem::temp_directory_path(fileError);
    if (fileError) return HRESULT_FROM_WIN32(static_cast<DWORD>(fileError.value()));
    path = temporaryDirectory / (L"openSusie-" + std::wstring(idString) + extension);

    HANDLE output = CreateFileW(
        path.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_NEW,
        FILE_ATTRIBUTE_TEMPORARY,
        nullptr
    );
    if (output == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());

    LARGE_INTEGER zero{};
    ULARGE_INTEGER originalPosition{};
    result = stream->Seek(zero, STREAM_SEEK_CUR, &originalPosition);
    if (SUCCEEDED(result)) result = stream->Seek(zero, STREAM_SEEK_SET, nullptr);

    std::array<std::uint8_t, 65536> buffer{};
    while (SUCCEEDED(result)) {
        ULONG bytesRead = 0;
        result = stream->Read(buffer.data(), static_cast<ULONG>(buffer.size()), &bytesRead);
        if (FAILED(result) || bytesRead == 0) break;

        DWORD bytesWritten = 0;
        if (!WriteFile(output, buffer.data(), bytesRead, &bytesWritten, nullptr)) {
            result = HRESULT_FROM_WIN32(GetLastError());
            break;
        }
        if (bytesWritten != bytesRead) {
            result = STG_E_WRITEFAULT;
            break;
        }
    }

    LARGE_INTEGER restorePosition{};
    restorePosition.QuadPart = static_cast<LONGLONG>(originalPosition.QuadPart);
    const HRESULT restoreResult = stream->Seek(restorePosition, STREAM_SEEK_SET, nullptr);
    CloseHandle(output);
    if (SUCCEEDED(result) && FAILED(restoreResult)) result = restoreResult;
    if (FAILED(result)) {
        DeleteFileW(path.c_str());
        path.clear();
    }
    return result;
}

class ThumbnailProvider final :
    public IThumbnailProvider,
    public IInitializeWithFile,
    public IInitializeWithStream {
public:
    ThumbnailProvider() {
        ++activeObjects;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID interfaceId, void** object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (IsEqualIID(interfaceId, IID_IUnknown) || IsEqualIID(interfaceId, __uuidof(IThumbnailProvider))) {
            *object = static_cast<IThumbnailProvider*>(this);
        } else if (IsEqualIID(interfaceId, __uuidof(IInitializeWithFile))) {
            *object = static_cast<IInitializeWithFile*>(this);
        } else if (IsEqualIID(interfaceId, __uuidof(IInitializeWithStream))) {
            *object = static_cast<IInitializeWithStream*>(this);
        } else {
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(++references);
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG remaining = static_cast<ULONG>(--references);
        if (remaining == 0) delete this;
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE Initialize(LPCWSTR path, DWORD) override {
        if (!path) return E_POINTER;
        if (!filePath.empty()) return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
        const DWORD attributes = GetFileAttributesW(path);
        if (attributes == INVALID_FILE_ATTRIBUTES) return HRESULT_FROM_WIN32(GetLastError());
        if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) return E_INVALIDARG;
        filePath = path;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Initialize(IStream* stream, DWORD) override {
        if (!stream) return E_POINTER;
        if (!filePath.empty()) return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
        const HRESULT result = copyStreamToTemporaryFile(stream, filePath);
        if (SUCCEEDED(result)) ownsTemporaryFile = true;
        return result;
    }

    HRESULT STDMETHODCALLTYPE GetThumbnail(UINT size, HBITMAP* bitmap, WTS_ALPHATYPE* alphaType) override {
        if (!bitmap || !alphaType) return E_POINTER;
        *bitmap = nullptr;
        *alphaType = WTSAT_UNKNOWN;
        if (filePath.empty() || size == 0) return E_UNEXPECTED;

        const std::filesystem::path providerPath = modulePath();
        if (providerPath.empty()) return E_FAIL;
        const std::filesystem::path pluginDirectory = providerPath.parent_path() / L"plugins";

        ThumbnailGenerator::Image image;
        std::string error;
        if (!ThumbnailGenerator::create(
                filePath,
                pluginDirectory,
                static_cast<int>(std::min<UINT>(size, 2048)),
                static_cast<int>(std::min<UINT>(size, 2048)),
                image,
                error
            )) {
            return E_FAIL;
        }

        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = image.width;
        info.bmiHeader.biHeight = -image.height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;

        void* pixels = nullptr;
        HBITMAP result = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        if (!result || !pixels) {
            if (result) DeleteObject(result);
            return HRESULT_FROM_WIN32(GetLastError());
        }

        auto* bgra = static_cast<std::uint8_t*>(pixels);
        for (std::size_t offset = 0; offset < image.pixels.size(); offset += 4) {
            const std::uint8_t alpha = image.pixels[offset + 3];
            bgra[offset] = static_cast<std::uint8_t>(image.pixels[offset + 2] * alpha / 255);
            bgra[offset + 1] = static_cast<std::uint8_t>(image.pixels[offset + 1] * alpha / 255);
            bgra[offset + 2] = static_cast<std::uint8_t>(image.pixels[offset] * alpha / 255);
            bgra[offset + 3] = alpha;
        }

        *bitmap = result;
        *alphaType = WTSAT_ARGB;
        return S_OK;
    }

private:
    ~ThumbnailProvider() {
        if (ownsTemporaryFile) DeleteFileW(filePath.c_str());
        --activeObjects;
    }

    std::atomic<ULONG> references = 1;
    std::filesystem::path filePath;
    bool ownsTemporaryFile = false;
};

class ThumbnailClassFactory final : public IClassFactory {
public:
    ThumbnailClassFactory() {
        ++activeObjects;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID interfaceId, void** object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (IsEqualIID(interfaceId, IID_IUnknown) || IsEqualIID(interfaceId, IID_IClassFactory)) {
            *object = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(++references);
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG remaining = static_cast<ULONG>(--references);
        if (remaining == 0) delete this;
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID interfaceId, void** object) override {
        if (outer) return CLASS_E_NOAGGREGATION;
        auto* provider = new (std::nothrow) ThumbnailProvider();
        if (!provider) return E_OUTOFMEMORY;
        const HRESULT result = provider->QueryInterface(interfaceId, object);
        provider->Release();
        return result;
    }

    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override {
        if (lock) {
            ++serverLocks;
        } else if (serverLocks.load() > 0) {
            --serverLocks;
        }
        return S_OK;
    }

private:
    ~ThumbnailClassFactory() {
        --activeObjects;
    }

    std::atomic<ULONG> references = 1;
};
} // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        moduleHandle = instance;
        DisableThreadLibraryCalls(instance);
    }

    
    return TRUE;
}

extern "C" __declspec(dllexport) HRESULT __stdcall DllGetClassObject(
    REFCLSID classId,
    REFIID interfaceId,
    void** object
) {
    if (!IsEqualCLSID(classId, ThumbnailProviderClassId)) return CLASS_E_CLASSNOTAVAILABLE;
    auto* factory = new (std::nothrow) ThumbnailClassFactory();
    if (!factory) return E_OUTOFMEMORY;
    const HRESULT result = factory->QueryInterface(interfaceId, object);
    factory->Release();
    return result;
}

extern "C" __declspec(dllexport) HRESULT __stdcall DllCanUnloadNow() {
    return activeObjects.load() == 0 && serverLocks.load() == 0 ? S_OK : S_FALSE;
}