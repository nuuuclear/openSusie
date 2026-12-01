#include "FileAssociations.h"

#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {
std::filesystem::path userDataDirectory() {
    const char* xdgDataHome = std::getenv("XDG_DATA_HOME");
    if (xdgDataHome && *xdgDataHome) return xdgDataHome;
    const char* home = std::getenv("HOME");
    if (home && *home) return std::filesystem::path(home) / ".local" / "share";
    return {};
}

bool validExtension(const std::string& extension) {
    return !extension.empty() && std::all_of(
        extension.begin(),
        extension.end(),
        [](unsigned char ch) {
            return std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.';
        }
    );
}

std::string mimeType(const std::string& extension) {
    return "image/x-opensusie-" + extension;
}

std::string desktopQuote(const std::string& value) {
    std::string escaped;
    escaped.reserve(value.size());
    for (char ch : value) {
        if (ch == '\\' || ch == '"') escaped.push_back('\\');
        if (ch == '%') escaped.push_back('%');
        escaped.push_back(ch);
    }
    return "\"" + escaped + "\"";
}

bool updateMimeDatabase(const std::filesystem::path& mimeDirectory) {
    const pid_t child = fork();
    if (child < 0) return false;
    if (child == 0) {
        execlp("update-mime-database", "update-mime-database", mimeDirectory.c_str(), nullptr);
        _exit(127);
    }

    int status = 0;
    while (waitpid(child, &status, 0) < 0) {
        if (errno != EINTR) return false;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

std::string trim(std::string value) {
    const std::size_t first = value.find_first_not_of(" \t\r");
    if (first == std::string::npos) return {};
    const std::size_t last = value.find_last_not_of(" \t\r");
    return value.substr(first, last - first + 1);
}

bool updateMimeApps(
    const std::filesystem::path& path,
    const std::vector<std::string>& mimeTypes,
    bool enabled
) {
    std::vector<std::string> lines;
    {
        std::ifstream input(path);
        std::string line;
        while (std::getline(input, line)) lines.push_back(std::move(line));
    }

    const std::string sectionName = "[Default Applications]";
    std::vector<std::string> result;
    bool inDefaultSection = false;
    bool foundSection = false;
    for (std::string line : lines) {
        const std::string trimmed = trim(line);
        if (trimmed.size() >= 2 && trimmed.front() == '[' && trimmed.back() == ']') {
            inDefaultSection = trimmed == sectionName;
            foundSection = foundSection || inDefaultSection;
            result.push_back(std::move(line));
            if (inDefaultSection && enabled) {
                for (const std::string& mime : mimeTypes) {
                    result.push_back(mime + "=openSusie.desktop");
                }
            }
            continue;
        }

        if (!inDefaultSection || trimmed.empty() || trimmed.front() == '#') {
            result.push_back(std::move(line));
            continue;
        }

        const std::size_t equals = line.find('=');
        if (equals == std::string::npos) {
            result.push_back(std::move(line));
            continue;
        }

        const std::string key = trim(line.substr(0, equals));
        if (std::find(mimeTypes.begin(), mimeTypes.end(), key) == mimeTypes.end()) {
            result.push_back(std::move(line));
            continue;
        }

        if (enabled) continue;

        std::stringstream applications(line.substr(equals + 1));
        std::string application;
        std::string remaining;
        while (std::getline(applications, application, ';')) {
            application = trim(std::move(application));
            if (application.empty() || application == "openSusie.desktop") continue;
            if (!remaining.empty()) remaining.push_back(';');
            remaining += application;
        }
        if (!remaining.empty()) result.push_back(key + "=" + remaining + ";");
    }

    if (enabled && !foundSection) {
        result.push_back(sectionName);
        for (const std::string& mime : mimeTypes) {
            result.push_back(mime + "=openSusie.desktop");
        }
    }

    std::error_code fileError;
    std::filesystem::create_directories(path.parent_path(), fileError);
    if (fileError) return false;

    std::ofstream output(path, std::ios::trunc);
    if (!output) return false;
    for (const std::string& line : result) output << line << '\n';
    return output.good();
}

std::string xmlEscape(const std::string& value) {
    std::string escaped;
    for (char ch : value) {
        switch (ch) {
            case '&': escaped += "&amp;"; break;
            case '<': escaped += "&lt;"; break;
            case '>': escaped += "&gt;"; break;
            case '"': escaped += "&quot;"; break;
            case '\'': escaped += "&apos;"; break;
            default: escaped.push_back(ch); break;
        }
    }
    return escaped;
}

std::vector<std::string> readRegisteredExtensions(const std::filesystem::path& path) {
    std::vector<std::string> extensions;
    std::ifstream input(path);
    std::string extension;
    while (std::getline(input, extension)) {
        extension = trim(std::move(extension));
        if (validExtension(extension)
            && std::find(extensions.begin(), extensions.end(), extension) == extensions.end()) {
            extensions.push_back(std::move(extension));
        }
    }
    return extensions;
}

bool writeRegisteredExtensions(
    const std::filesystem::path& path,
    const std::vector<std::string>& extensions
) {
    std::ofstream output(path, std::ios::trunc);
    if (!output) return false;
    for (const std::string& extension : extensions) output << extension << '\n';
    return output.good();
}
} // namespace

namespace FileAssociations {
bool setEnabled(bool enabled, const std::vector<std::string>& extensions, std::string& error) {
    const std::filesystem::path dataDirectory = userDataDirectory();
    if (dataDirectory.empty()) {
        error = "Could not locate the user data directory.";
        return false;
    }

    std::vector<std::string> uniqueExtensions;
    std::vector<std::string> mimeTypes;
    for (const std::string& extension : extensions) {
        if (!validExtension(extension)
            || std::find(uniqueExtensions.begin(), uniqueExtensions.end(), extension) != uniqueExtensions.end()) {
            continue;
        }
        uniqueExtensions.push_back(extension);
        mimeTypes.push_back(mimeType(extension));
    }

    const std::filesystem::path applicationsDirectory = dataDirectory / "applications";
    const std::filesystem::path thumbnailerDirectory = dataDirectory / "thumbnailers";
    const std::filesystem::path mimeDirectory = dataDirectory / "mime";
    const std::filesystem::path mimePackage = mimeDirectory / "packages" / "opensusie.xml";
    const std::filesystem::path desktopFile = applicationsDirectory / "openSusie.desktop";
    const std::filesystem::path thumbnailerFile = thumbnailerDirectory / "openSusie.thumbnailer";
    const std::filesystem::path mimeApps = applicationsDirectory / "mimeapps.list";
    const std::filesystem::path extensionState = applicationsDirectory / "openSusie-extensions.list";
    std::error_code fileError;
    const std::vector<std::string> previouslyRegistered = readRegisteredExtensions(extensionState);

    if (enabled) {
        if (uniqueExtensions.empty()) {
            error = "No image formats are currently supported by the loaded plugins.";
            return false;
        }

        std::vector<std::string> previousMimeTypes;
        for (const std::string& extension : previouslyRegistered) {
            previousMimeTypes.push_back(mimeType(extension));
        }
        if (!previousMimeTypes.empty() && !updateMimeApps(mimeApps, previousMimeTypes, false)) {
            error = "Could not remove obsolete user MIME associations.";
            return false;
        }

        std::filesystem::create_directories(mimePackage.parent_path(), fileError);
        if (fileError) {
            error = "Could not create the user MIME package directory: " + fileError.message();
            return false;
        }
        std::filesystem::create_directories(applicationsDirectory, fileError);
        if (fileError) {
            error = "Could not create the user applications directory: " + fileError.message();
            return false;
        }
        std::filesystem::create_directories(thumbnailerDirectory, fileError);
        if (fileError) {
            error = "Could not create the user thumbnailer directory: " + fileError.message();
            return false;
        }

        std::ofstream mimeOutput(mimePackage, std::ios::trunc);
        if (!mimeOutput) {
            error = "Could not write the openSusie MIME package.";
            return false;
        }
        mimeOutput << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                   << "<mime-info xmlns=\"http://www.freedesktop.org/standards/shared-mime-info\">\n";
        for (const std::string& extension : uniqueExtensions) {
            mimeOutput << "  <mime-type type=\"" << xmlEscape(mimeType(extension)) << "\">\n"
                       << "    <comment>Image supported by openSusie</comment>\n"
                       << "    <glob pattern=\"*." << xmlEscape(extension) << "\"/>\n"
                       << "  </mime-type>\n";
        }
        mimeOutput << "</mime-info>\n";
        mimeOutput.close();
        if (!mimeOutput.good()) {
            error = "Could not finish writing the openSusie MIME package.";
            return false;
        }

        std::filesystem::path executable = std::filesystem::read_symlink("/proc/self/exe", fileError);
        if (fileError) {
            error = "Could not determine the openSusie executable path: " + fileError.message();
            return false;
        }
        std::ofstream desktopOutput(desktopFile, std::ios::trunc);
        if (!desktopOutput) {
            error = "Could not write the openSusie desktop entry.";
            return false;
        }
        desktopOutput << "[Desktop Entry]\n"
                      << "Type=Application\n"
                      << "Name=openSusie\n"
                      << "Exec=" << desktopQuote(executable.string()) << " %f\n"
                      << "Icon=openSusie\n"
                      << "Terminal=false\n"
                      << "NoDisplay=true\n"
                      << "MimeType=";
        for (const std::string& mime : mimeTypes) desktopOutput << mime << ';';
        desktopOutput << "\n";
        desktopOutput.close();
        if (!desktopOutput.good()) {
            error = "Could not finish writing the openSusie desktop entry.";
            return false;
        }

        std::ofstream thumbnailerOutput(thumbnailerFile, std::ios::trunc);
        if (!thumbnailerOutput) {
            error = "Could not write the openSusie thumbnailer entry.";
            return false;
        }
        thumbnailerOutput << "[Thumbnailer Entry]\n"
                          << "Exec=" << desktopQuote(executable.string())
                          << " --thumbnail %i %o %s\n"
                          << "MimeType=";
        for (const std::string& mime : mimeTypes) thumbnailerOutput << mime << ';';
        thumbnailerOutput << '\n';
        thumbnailerOutput.close();
        if (!thumbnailerOutput.good()) {
            error = "Could not finish writing the openSusie thumbnailer entry.";
            return false;
        }

        if (!updateMimeDatabase(mimeDirectory)) {
            error = "Could not update the MIME database. Install update-mime-database and try again.";
            return false;
        }
        if (!updateMimeApps(mimeApps, mimeTypes, true)) {
            error = "Could not update the user MIME associations.";
            return false;
        }
        if (!writeRegisteredExtensions(extensionState, uniqueExtensions)) {
            error = "Could not save the registered image extensions.";
            return false;
        }
    } else {
        const std::vector<std::string>& extensionsToRemove
            = previouslyRegistered.empty() ? uniqueExtensions : previouslyRegistered;
        std::vector<std::string> registeredMimeTypes;
        for (const std::string& extension : extensionsToRemove) {
            registeredMimeTypes.push_back(mimeType(extension));
        }
        if (!updateMimeApps(mimeApps, registeredMimeTypes, false)) {
            error = "Could not remove the user MIME associations.";
            return false;
        }
        std::filesystem::remove(mimePackage, fileError);
        if (fileError) {
            error = "Could not remove the openSusie MIME package: " + fileError.message();
            return false;
        }
        std::filesystem::remove(desktopFile, fileError);
        if (fileError) {
            error = "Could not remove the openSusie desktop entry: " + fileError.message();
            return false;
        }
        std::filesystem::remove(thumbnailerFile, fileError);
        if (fileError) {
            error = "Could not remove the openSusie thumbnailer entry: " + fileError.message();
            return false;
        }
        if (!updateMimeDatabase(mimeDirectory)) {
            error = "Could not refresh the MIME database after unregistering openSusie.";
            return false;
        }
        std::filesystem::remove(extensionState, fileError);
        if (fileError) {
            error = "Could not remove the registered extension list: " + fileError.message();
            return false;
        }
    }

    return true;
}
} // namespace FileAssociations