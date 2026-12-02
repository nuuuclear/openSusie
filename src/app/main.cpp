#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>

#include "app/App.h"
#include "app/InstanceRelay.h"
#include "ui/ButtonsWindow.h"
#include "viewer/Viewer.h"
#include "Core/Paths.h"
#include "core/ThumbnailGenerator.h"
#include "core/Utf8Path.h"

#include <charconv>
#include <filesystem>
#include <iostream>
#include <memory>
#include <vector>

namespace {
int createThumbnail(char* const* argv) {
    int size = 0;
    const std::string sizeArgument(argv[4]);
    const auto parsed = std::from_chars(
        sizeArgument.data(),
        sizeArgument.data() + sizeArgument.size(),
        size
    );
    if (parsed.ec != std::errc{} || parsed.ptr != sizeArgument.data() + sizeArgument.size()) {
        std::cerr << "Invalid thumbnail size.\n";
        return 2;
    }

    const char* basePath = SDL_GetBasePath();
    if (!basePath) {
        std::cerr << "Could not determine the openSusie application directory: "
                  << SDL_GetError() << '\n';
        return 1;
    }
    const std::filesystem::path pluginDirectory = Utf8Path::fromUtf8(basePath) / "plugins";

    ThumbnailGenerator::Image thumbnail;
    std::string error;
    if (!ThumbnailGenerator::create(
            Utf8Path::fromUtf8(argv[2]),
            pluginDirectory,
            size,
            size,
            thumbnail,
            error
        )
        || !ThumbnailGenerator::writePng(
            thumbnail,
            Utf8Path::fromUtf8(argv[3]),
            error
        )) {
        std::cerr << "Could not generate thumbnail: " << error << '\n';
        return 1;
    }

    return 0;
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 5 && std::string(argv[1]) == "--thumbnail") {
        return createThumbnail(argv);
    }

    std::vector<std::string> startupPaths;
    startupPaths.reserve(argc > 1 ? static_cast<std::size_t>(argc - 1) : 0);
    for (int i = 1; i < argc; ++i) {
        startupPaths.emplace_back(argv[i]);
    }

    InstanceRelay instanceRelay;
    const InstanceRelay::Result relayResult = instanceRelay.startOrForward(startupPaths);
    if (relayResult == InstanceRelay::Result::Forwarded) {
        return 0;
    }
    if (relayResult == InstanceRelay::Result::Failed) {
        return 1;
    }

    AppConfig config;
    config.title = "openSusie";

    App app;

    if (!app.init(config)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "App failed to initialize: %s", SDL_GetError());

        return 1;
    }

    instanceRelay.setHandler([&app](const std::vector<std::string>& paths) {
        if (paths.empty()) {
            app.requestActivate();
            return;
        }
        for (const std::string& path : paths) {
            app.requestOpenImage(path);
        }
    });

    Viewer* viewer = app.createViewer();
    if (!viewer) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Could not create the initial viewer");
        return 1;
    }

    if (!startupPaths.empty()) {
        viewer->present(startupPaths.front());
        for (std::size_t i = 1; i < startupPaths.size(); ++i) {
            app.openImage(startupPaths[i]);
        }
    }

    app.addSubroutine(std::make_unique<ButtonsWindow>(&app));

    app.run();
    instanceRelay.stop();
    
    return 0;
}
