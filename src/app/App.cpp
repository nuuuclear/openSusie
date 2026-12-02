#include "App.h"

#include <utility>
#include <filesystem>
#include <stdexcept>

#include "core/Paths.h"
#include "ui/NativeMenu.h"
#include "viewer/Viewer.h"

namespace {
constexpr Uint32 SplashDurationMs = 2000;

void showSplash(const std::filesystem::path& path) {
    SDL_Surface* surface = SDL_LoadBMP(path.string().c_str());
    if (!surface) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Could not load splash image: %s", SDL_GetError());
        return;
    }

    SDL_Window* window = SDL_CreateWindow(
        "openSusie",
        surface->w,
        surface->h,
        SDL_WINDOW_BORDERLESS | SDL_WINDOW_ALWAYS_ON_TOP | SDL_WINDOW_TRANSPARENT | SDL_WINDOW_HIDDEN
    );

    if (!window) {
        SDL_DestroySurface(surface);
        return;
    }

    SDL_Renderer* renderer = nullptr;
    const int driverCount = SDL_GetNumRenderDrivers();
    for (int i = 0; i < driverCount; ++i) {
        const char* driver = SDL_GetRenderDriver(i);
        if (driver && SDL_strcasecmp(driver, "software") != 0) {
            renderer = SDL_CreateRenderer(window, driver);
            if (renderer) break;
        }
    }
    if (!renderer) {
        renderer = SDL_CreateRenderer(window, "software");
    }
    if (!renderer) {
        SDL_DestroyWindow(window);
        SDL_DestroySurface(surface);
        return;
    }

    SDL_SetRenderVSync(renderer, 1);

    SDL_Texture* texture = SDL_CreateTextureFromSurface(renderer, surface);
    SDL_DestroySurface(surface);
    if (!texture) {
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(window);
        return;
    }

    SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
    SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);

    SDL_ShowWindow(window);

    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 0);
    SDL_RenderClear(renderer);
    SDL_RenderTexture(renderer, texture, nullptr, nullptr);
    SDL_RenderPresent(renderer);
    
    SDL_Delay(SplashDurationMs);

    SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
}

} // namespace

App::App() = default;

App::~App() {
    SDL_RemoveEventWatch(App::eventWatch, this);

    subroutines.clear();
    viewers.clear();
    menus.clear();
    pluginManager.unloadPlugins();
    userInterface.shutdown();
    SDL_Quit();
}

bool App::init(const AppConfig& config) {
    viewerWidth = config.windowWidth;
    viewerHeight = config.windowHeight;

    SDL_SetHint(SDL_HINT_RENDER_VSYNC, "1");

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Video failed to init: %s", SDL_GetError());
        return false;
    }

    const char* basePath = SDL_GetBasePath();

    if (!basePath) {
        throw std::runtime_error("Could not determine application path");
    }

    std::filesystem::path root(basePath);
    filesys.set(Paths::Resources, root / "resources");
    filesys.set(Paths::Plugins, root / "plugins");

    showSplash(filesys.resolve(Paths::Resources, "BMTITLE.bmp"));

    if (!userInterface.initialize(
        config.title,
        config.windowWidth,
        config.windowHeight,
        filesys
    )) {
        return false;
    }

    SDL_AddEventWatch(App::eventWatch, this);

    lastCounter = SDL_GetPerformanceCounter();
    deltaTime = 0.0;

    running = true;
    return true;
}

void App::run() {
    draw();
    while (running) {
        step();
    }
}

void App::quit() {
    running = false;
}

void App::addSubroutine(std::unique_ptr<Subroutine> subroutine) {
    if (!subroutine) return;

    subroutines.push_back(std::move(subroutine));
}

Viewer* App::createViewer(bool additionalWindow) {
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;

    if (!additionalWindow && viewers.empty()) {
        window = userInterface.viewerWindow();
        renderer = userInterface.viewerRenderer();
    } else {
        window = userInterface.createViewerWindow(
            "openSusie",
            viewerWidth,
            viewerHeight
        );
        if (window) {
            for (const UI::WindowData& data : userInterface.windows()) {
                if (data.window == window) {
                    renderer = data.renderer;
                    break;
                }
            }
        }
    }

    if (!window || !renderer) {
        SDL_LogError(
            SDL_LOG_CATEGORY_APPLICATION,
            "Could not create viewer window: %s",
            SDL_GetError()
        );
        return nullptr;
    }

    if (!pluginsLoaded) {
        pluginManager.loadPluginsFromFolder(filesys.resolve(Paths::Plugins));
        pluginsLoaded = true;
    }

    auto viewer = std::make_unique<Viewer>(this, window, renderer, pluginManager);
    viewer->initializePlugins();

    auto menu = std::make_unique<NativeMenu>(this, viewer.get());
    viewer->setNativeMenu(menu.get());

    Viewer* result = viewer.get();
    menus.push_back(std::move(menu));
    viewers.push_back(std::move(viewer));
    setActiveViewer(result);
    return result;
}

Viewer* App::activeViewer() const {
    return focusedViewer;
}

void App::openImage(const std::string& imagePath) {
    if (imagePath.empty()) return;

    Viewer* previousViewer = focusedViewer;
    Viewer* viewer = createViewer(true);
    if (viewer) {
        viewer->present(imagePath);
        if (!viewer->hasImage()) {
            userInterface.setViewerVisible(viewer->window(), false);
            if (previousViewer) {
                setActiveViewer(previousViewer);
            }
        }
    }
}

void App::requestOpenImage(const std::string& imagePath) {
    if (imagePath.empty()) return;

    SDL_Event event{};
    event.type = SDL_EVENT_USER;
    event.user.code = AppOpenImageEventCode;
    event.user.data1 = new std::string(imagePath);
    if (!SDL_PushEvent(&event)) {
        delete static_cast<std::string*>(event.user.data1);
        SDL_LogError(
            SDL_LOG_CATEGORY_APPLICATION,
            "Could not queue image open request: %s",
            SDL_GetError()
        );
    }
}

void App::requestNewViewer() {
    SDL_Event event{};
    event.type = SDL_EVENT_USER;
    event.user.code = AppNewViewerEventCode;
    if (!SDL_PushEvent(&event)) {
        SDL_LogError(
            SDL_LOG_CATEGORY_APPLICATION,
            "Could not queue new viewer request: %s",
            SDL_GetError()
        );
    }
}

void App::requestActivate() {
    SDL_Event event{};
    event.type = SDL_EVENT_USER;
    event.user.code = AppActivateEventCode;
    if (!SDL_PushEvent(&event)) {
        SDL_LogError(
            SDL_LOG_CATEGORY_APPLICATION,
            "Could not queue activation request: %s",
            SDL_GetError()
        );
    }
}

void App::setActiveViewer(Viewer* viewer) {
    if (!viewer) return;
    focusedViewer = viewer;
    userInterface.setActiveViewerWindow(viewer->window());
}

void App::step() {
    Sint32 timeoutMs = -1;
    for (const auto& subroutine : subroutines) {
        const Sint32 subroutineTimeout = subroutine->millisecondsUntilUpdate();
        
        if (subroutineTimeout >= 0 && (timeoutMs < 0 || subroutineTimeout < timeoutMs)) {
            timeoutMs = subroutineTimeout;
        }
    }
    for (const auto& viewer : viewers) {
        const Sint32 viewerTimeout = viewer->millisecondsUntilUpdate();
        if (viewerTimeout >= 0 && (timeoutMs < 0 || viewerTimeout < timeoutMs)) {
            timeoutMs = viewerTimeout;
        }
    }

    SDL_Event event;
    const bool receivedEvent = SDL_WaitEventTimeout(&event, timeoutMs);
    if (!receivedEvent && timeoutMs < 0) {
        SDL_LogError(
            SDL_LOG_CATEGORY_APPLICATION,
            "Could not wait for an SDL event: %s",
            SDL_GetError()
        );

        running = false;
        return;
    }

    auto dispatchEvent = [this](const SDL_Event& queuedEvent) {
        switch (queuedEvent.type) {
            case SDL_EVENT_QUIT:
                running = false;
                break;

            // TODO: add a toggle in settings for this
            case SDL_EVENT_KEY_DOWN:
                if (queuedEvent.key.key == SDLK_ESCAPE) {
                    running = false;
                }
                break;
        }

        userInterface.handleEvent(queuedEvent);

        if (queuedEvent.type == SDL_EVENT_USER
        &&  queuedEvent.user.code == AppOpenImageEventCode) {
            std::unique_ptr<std::string> path(
                static_cast<std::string*>(queuedEvent.user.data1)
            );
            openImage(*path);
        } else if (queuedEvent.type == SDL_EVENT_USER
        &&         queuedEvent.user.code == AppNewViewerEventCode) {
            Viewer* viewer = createViewer(true);
            if (viewer) {
                userInterface.setViewerVisible(viewer->window(), true);
                userInterface.raiseWindow(viewer->window());
            }
        } else if (queuedEvent.type == SDL_EVENT_USER
        &&         queuedEvent.user.code == AppActivateEventCode) {
            if (focusedViewer) {
                userInterface.setViewerVisible(focusedViewer->window(), true);
                userInterface.raiseWindow(focusedViewer->window());
            }
            if (SDL_Window* toolbar = userInterface.toolbarWindow()) {
                SDL_ShowWindow(toolbar);
            }
            userInterface.raiseWindow(userInterface.toolbarWindow());
        }

        for (auto& viewer : viewers) {
            viewer->event(queuedEvent);
        }

        for (auto& subroutine : subroutines) {
            subroutine->event(queuedEvent);
        }
    };

    SDL_Event pendingMotion{};
    bool hasPendingMotion = false;
    auto dispatchQueuedEvent = [&](const SDL_Event& queuedEvent) {
        if (queuedEvent.type == SDL_EVENT_MOUSE_MOTION) {
            if (hasPendingMotion
            &&  pendingMotion.motion.windowID != queuedEvent.motion.windowID
            ) {
                dispatchEvent(pendingMotion);
                hasPendingMotion = false;
            }

            pendingMotion = queuedEvent;
            hasPendingMotion = true;
            return;
        }

        if (hasPendingMotion) {
            dispatchEvent(pendingMotion);
            hasPendingMotion = false;
        }
        dispatchEvent(queuedEvent);
    };

    if (receivedEvent) dispatchQueuedEvent(event);
    
    while (SDL_PollEvent(&event)) {
        dispatchQueuedEvent(event);
    }

    if (hasPendingMotion) dispatchEvent(pendingMotion);

    uint64_t currentCounter = SDL_GetPerformanceCounter();

    deltaTime =
        (double)(currentCounter - lastCounter) /
        SDL_GetPerformanceFrequency();

    lastCounter = currentCounter;

    // signal all updates
    for (auto& subroutine : subroutines) {
        subroutine->update(deltaTime);
    }
    for (auto& viewer : viewers) {
        viewer->update(deltaTime);
    }
   
    draw();
}

void App::draw() {
    userInterface.beginFrame();

    // signal all drawing
    for (auto& subroutine : subroutines) {
        subroutine->draw();
    }
    
    for (auto& viewer : viewers) {
        viewer->draw();
    }

    userInterface.present();
}

bool SDLCALL App::eventWatch(void* userdata, SDL_Event* event) {
    App* application = static_cast<App*>(userdata);

    if (event->type == SDL_EVENT_WINDOW_EXPOSED) {
        application->draw();
    }

    return true;
}

FileSystem& App::getFileSystem() {
    return filesys;
}

UI& App::ui() {
    return userInterface;
}