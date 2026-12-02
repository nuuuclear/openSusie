#include "InstanceRelay.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <mutex>
#include <thread>
#include <utility>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#else
#include <cerrno>
#include <cstring>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace {
constexpr std::uint32_t MaxFilesPerRequest = 128;
constexpr std::uint32_t MaxPathBytes = 64 * 1024;
constexpr int StartupAttempts = 100;
constexpr auto StartupDelay = std::chrono::milliseconds(50);

#ifdef _WIN32
constexpr wchar_t InstanceMutexName[] = L"Local\\openSusie.SingleInstance";
constexpr wchar_t InstancePipeName[] = L"\\\\.\\pipe\\openSusie.SingleInstance";

bool readExact(HANDLE handle, void* buffer, std::size_t size) {
    auto* bytes = static_cast<unsigned char*>(buffer);
    while (size > 0) {
        DWORD readBytes = 0;
        const DWORD chunk = static_cast<DWORD>(
            size > MAXDWORD ? MAXDWORD : size
        );
        if (!ReadFile(handle, bytes, chunk, &readBytes, nullptr) || readBytes == 0) return false;
        bytes += readBytes;
        size -= readBytes;
    }
    return true;
}

bool writeExact(HANDLE handle, const void* buffer, std::size_t size) {
    const auto* bytes = static_cast<const unsigned char*>(buffer);
    while (size > 0) {
        DWORD writtenBytes = 0;
        const DWORD chunk = static_cast<DWORD>(
            size > MAXDWORD ? MAXDWORD : size
        );
        if (!WriteFile(handle, bytes, chunk, &writtenBytes, nullptr) || writtenBytes == 0) {
            return false;
        }
        bytes += writtenBytes;
        size -= writtenBytes;
    }
    return true;
}

bool sendPaths(HANDLE pipe, const std::vector<std::string>& paths) {
    if (paths.size() > MaxFilesPerRequest) return false;
    const auto count = static_cast<std::uint32_t>(paths.size());
    if (!writeExact(pipe, &count, sizeof(count))) return false;

    for (const std::string& path : paths) {
        if (path.size() > MaxPathBytes) return false;
        const auto length = static_cast<std::uint32_t>(path.size());
        if (!writeExact(pipe, &length, sizeof(length))
        ||  !writeExact(pipe, path.data(), path.size())) {
            return false;
        }
    }
    return true;
}

bool receivePaths(HANDLE pipe, std::vector<std::string>& paths) {
    std::uint32_t count = 0;
    if (!readExact(pipe, &count, sizeof(count))
    ||  count > MaxFilesPerRequest) {
        return false;
    }

    paths.clear();
    paths.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint32_t length = 0;
        if (!readExact(pipe, &length, sizeof(length))
        ||  length > MaxPathBytes) {
            return false;
        }

        std::string path(length, '\0');
        if (!readExact(pipe, path.data(), path.size())
        ||  path.find('\0') != std::string::npos) return false;
        paths.push_back(std::move(path));
    }
    return true;
}

HANDLE connectToInstance() {
    for (int attempt = 0; attempt < StartupAttempts; ++attempt) {
        if (WaitNamedPipeW(InstancePipeName, 100)) {
            HANDLE pipe = CreateFileW(
                InstancePipeName,
                GENERIC_WRITE,
                0,
                nullptr,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL,
                nullptr
            );
            if (pipe != INVALID_HANDLE_VALUE) return pipe;
        }
        Sleep(static_cast<DWORD>(StartupDelay.count()));
    }
    return INVALID_HANDLE_VALUE;
}

#else
std::string socketPath() {
    return "/tmp/openSusie-" + std::to_string(static_cast<unsigned long>(getuid())) + ".sock";
}

bool readExact(int socket, void* buffer, std::size_t size) {
    auto* bytes = static_cast<unsigned char*>(buffer);
    while (size > 0) {
        const ssize_t count = recv(socket, bytes, size, 0);
        if (count <= 0) return false;
        bytes += count;
        size -= static_cast<std::size_t>(count);
    }
    return true;
}

bool writeExact(int socket, const void* buffer, std::size_t size) {
    const auto* bytes = static_cast<const unsigned char*>(buffer);
    while (size > 0) {
        const ssize_t count = send(socket, bytes, size, 0);
        if (count <= 0) return false;
        bytes += count;
        size -= static_cast<std::size_t>(count);
    }
    return true;
}

bool sendPaths(int socket, const std::vector<std::string>& paths) {
    if (paths.size() > MaxFilesPerRequest) return false;
    const auto count = static_cast<std::uint32_t>(paths.size());
    if (!writeExact(socket, &count, sizeof(count))) return false;

    for (const std::string& path : paths) {
        if (path.size() > MaxPathBytes) return false;
        const auto length = static_cast<std::uint32_t>(path.size());
        if (!writeExact(socket, &length, sizeof(length))
        ||  !writeExact(socket, path.data(), path.size())) {
            return false;
        }
    }
    return true;
}

bool receivePaths(int socket, std::vector<std::string>& paths) {
    std::uint32_t count = 0;
    if (!readExact(socket, &count, sizeof(count)) || count > MaxFilesPerRequest) {
        return false;
    }

    paths.clear();
    paths.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint32_t length = 0;
        if (!readExact(socket, &length, sizeof(length)) || length > MaxPathBytes) {
            return false;
        }
        std::string path(length, '\0');
        if (!readExact(socket, path.data(), path.size())
        ||  path.find('\0') != std::string::npos) return false;
        paths.push_back(std::move(path));
    }
    return true;
}

int makeSocket() {
    return static_cast<int>(socket(AF_UNIX, SOCK_STREAM, 0));
}

bool connectToInstance(int socket, const std::string& path) {
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (path.size() >= sizeof(address.sun_path)) return false;
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    return connect(socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0;
}
#endif
} // namespace

struct InstanceRelay::State {
    std::atomic<bool> stopping{false};
    std::mutex mutex;
    std::function<void(const std::vector<std::string>&)> handler;
    std::vector<std::vector<std::string>> pending;
    std::thread serverThread;
#ifdef _WIN32
    HANDLE mutexHandle = nullptr;
#else
    int listener = -1;
    std::string path;
#endif

    void dispatch(std::vector<std::string> paths) {
        std::function<void(const std::vector<std::string>&)> callback;
        {
            std::lock_guard<std::mutex> lock(mutex);
            callback = handler;
            if (!callback) {
                pending.push_back(std::move(paths));
                return;
            }
        }
        callback(paths);
    }
};

InstanceRelay::InstanceRelay() : state(std::make_shared<State>()) {
}

InstanceRelay::~InstanceRelay() {
    stop();
}

InstanceRelay::Result InstanceRelay::startOrForward(const std::vector<std::string>& paths) {
#ifdef _WIN32
    state->mutexHandle = CreateMutexW(nullptr, FALSE, InstanceMutexName);
    if (!state->mutexHandle) {
        std::cerr << "Could not create the openSusie instance mutex.\n";
        return Result::Failed;
    }

    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HANDLE pipe = connectToInstance();
        if (pipe == INVALID_HANDLE_VALUE) {
            std::cerr << "Could not connect to the running openSusie instance.\n";
            return Result::Failed;
        }
        const bool sent = sendPaths(pipe, paths);
        CloseHandle(pipe);
        return sent ? Result::Forwarded : Result::Failed;
    }

    const auto sharedState = state;
    state->serverThread = std::thread([sharedState] {
        while (!sharedState->stopping.load()) {
            HANDLE pipe = CreateNamedPipeW(
                InstancePipeName,
                PIPE_ACCESS_INBOUND,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                1,
                0,
                64 * 1024,
                0,
                nullptr
            );
            if (pipe == INVALID_HANDLE_VALUE) return;

            const bool connected = ConnectNamedPipe(pipe, nullptr)
                || GetLastError() == ERROR_PIPE_CONNECTED;

            if (connected && !sharedState->stopping.load()) {
                std::vector<std::string> received;
                if (receivePaths(pipe, received)) {
                    sharedState->dispatch(std::move(received));
                }
            }

            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
        }
    });
    return Result::Primary;
#else
    const std::string path = socketPath();
    for (int attempt = 0; attempt < StartupAttempts; ++attempt) {
        int client = makeSocket();
        if (client < 0) {
            std::cerr << "Could not create an openSusie local socket.\n";
            return Result::Failed;
        }

        if (connectToInstance(client, path)) {
            const bool sent = sendPaths(client, paths);
            close(client);
            return sent ? Result::Forwarded : Result::Failed;
        }
        const int connectError = errno;
        close(client);

        if (connectError == ENOENT) break;
        std::this_thread::sleep_for(StartupDelay);
    }

    int listener = makeSocket();
    if (listener < 0) {
        std::cerr << "Could not create an openSusie local socket.\n";
        return Result::Failed;
    }

    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (path.size() >= sizeof(address.sun_path)) {
        close(listener);
        return Result::Failed;
    }
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    bool socketBound = bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0;
    int bindError = socketBound ? 0 : errno;
    if (!socketBound) {
        close(listener);
        if (bindError == EADDRINUSE) {
            int client = makeSocket();
            if (client >= 0 && connectToInstance(client, path)) {
                const bool sent = sendPaths(client, paths);
                close(client);
                return sent ? Result::Forwarded : Result::Failed;
            }
            if (client >= 0) close(client);

            struct stat endpoint{};
            if (lstat(path.c_str(), &endpoint) == 0
            &&  S_ISSOCK(endpoint.st_mode)
            &&  endpoint.st_uid == getuid()) {
                unlink(path.c_str());
                listener = makeSocket();
                if (listener >= 0
                &&  bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0) {
                    socketBound = true;
                }
                if (!socketBound && listener >= 0) close(listener);
            }
        }
    }

    if (!socketBound) {
        std::cerr << "Could not start the openSusie instance relay: "
                  << std::strerror(bindError) << '\n';
        return Result::Failed;
    }

    if (chmod(path.c_str(), S_IRUSR | S_IWUSR) != 0) {
        const int chmodError = errno;
        close(listener);
        unlink(path.c_str());
        std::cerr << "Could not secure the openSusie local socket: "
                  << std::strerror(chmodError) << '\n';
        return Result::Failed;
    }
    if (listen(listener, 8) != 0) {
        const int listenError = errno;
        close(listener);
        unlink(path.c_str());
        std::cerr << "Could not listen on the openSusie local socket: "
                  << std::strerror(listenError) << '\n';
        return Result::Failed;
    }

    state->listener = listener;
    state->path = path;
    const auto sharedState = state;
    const int serverSocket = listener;
    state->serverThread = std::thread([sharedState, serverSocket] {
        while (!sharedState->stopping.load()) {
            const int client = accept(serverSocket, nullptr, nullptr);
            if (client < 0) {
                if (sharedState->stopping.load()) break;
                continue;
            }

            std::vector<std::string> received;
            if (receivePaths(client, received)) {
                sharedState->dispatch(std::move(received));
            }
            close(client);
        }
    });
    return Result::Primary;
#endif
}

void InstanceRelay::setHandler(
    std::function<void(const std::vector<std::string>&)> handler
) {
    std::vector<std::vector<std::string>> pending;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->handler = std::move(handler);
        pending.swap(state->pending);
        handler = state->handler;
    }

    if (handler) {
        for (const auto& paths : pending) {
            handler(paths);
        }
    }
}

void InstanceRelay::stop() {
    if (!state || state->stopping.exchange(true)) return;
#ifdef _WIN32
    if (state->serverThread.joinable()) {
        for (int attempt = 0; attempt < StartupAttempts; ++attempt) {
            HANDLE pipe = CreateFileW(
                InstancePipeName,
                GENERIC_WRITE,
                0,
                nullptr,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL,
                nullptr
            );
            if (pipe != INVALID_HANDLE_VALUE) {
                CloseHandle(pipe);
                break;
            }
            if (GetLastError() == ERROR_PIPE_BUSY) break;
            Sleep(10);
        }
    }
#else
    if (state->listener >= 0) {
        shutdown(state->listener, SHUT_RDWR);
        close(state->listener);
        state->listener = -1;
    }
#endif

    if (state->serverThread.joinable()) {
        state->serverThread.join();
    }

#ifdef _WIN32
    if (state->mutexHandle) {
        CloseHandle(state->mutexHandle);
        state->mutexHandle = nullptr;
    }
#else
    if (!state->path.empty()) {
        unlink(state->path.c_str());
    }
#endif
}
