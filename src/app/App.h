#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <SDL3/SDL.h>

#include "core/FileSystem.h"
#include "core/Subroutine.h"
#include "plugin/PluginManager.h"
#include "ui/UI.h"

class Viewer;
class NativeMenu;

struct AppConfig {
    std::string title = "title";

    int windowWidth = 256;
    int windowHeight = 240;
};

class App {
public:
    App();
    ~App();

    bool init(const AppConfig& config);
    void run(); // starts it running
    void quit();

    void step();
    void draw();

    FileSystem& getFileSystem();
    UI& ui();

    class Viewer* createViewer(bool additionalWindow = false);
    class Viewer* activeViewer() const;
    void openImage(const std::string& imagePath);
    void requestOpenImage(const std::string& imagePath);
    void requestNewViewer();
    void requestActivate();
    void setActiveViewer(class Viewer* viewer);

    void addSubroutine(std::unique_ptr<Subroutine> subroutine);
private:
    FileSystem filesys;
    UI userInterface;

    std::uint64_t lastCounter;
    double deltaTime;

    bool running = false;
    int viewerWidth = 256;
    int viewerHeight = 240;
    bool pluginsLoaded = false;

    static bool SDLCALL eventWatch(void* userdata, SDL_Event* event);

    PluginManager pluginManager;
    std::vector<std::unique_ptr<Subroutine>> subroutines;
    std::vector<std::unique_ptr<class Viewer>> viewers;
    std::vector<std::unique_ptr<class NativeMenu>> menus;
    class Viewer* focusedViewer = nullptr;
};

inline constexpr Sint32 AppOpenImageEventCode = 0x494D4147;
inline constexpr Sint32 AppNewViewerEventCode = 0x494D4148;
inline constexpr Sint32 AppActivateEventCode = 0x494D4149;