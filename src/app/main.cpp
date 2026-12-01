#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>

#include "app/App.h"
#include "ui/ButtonsWindow.h"
#include "ui/NativeMenu.h"
#include "viewer/Viewer.h"
#include "Core/Paths.h"
#include "core/ThumbnailGenerator.h"
#include "core/Utf8Path.h"

#include <charconv>
#include <filesystem>
#include <iostream>
#include <memory>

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

    AppConfig config;
    config.title = "openSusie";

    App app;

    if (!app.init(config)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "App failed to initialize: %s", SDL_GetError());

        return 1;
    }

    auto viewer = std::make_unique<Viewer>(&app);

    auto pluginsPath = app.getFileSystem().resolve(Paths::Plugins);
    viewer->loadPlugins(pluginsPath.string());

    auto menu = std::make_unique<NativeMenu>(&app, viewer.get());
    viewer->setNativeMenu(menu.get());
    auto buttons = std::make_unique<ButtonsWindow>(&app, viewer.get(), menu.get());

    if (argc > 1) viewer->present(argv[1]);

    app.addSubroutine(std::move(viewer));
    app.addSubroutine(std::move(buttons));

    app.run();
    
    return 0;
}
