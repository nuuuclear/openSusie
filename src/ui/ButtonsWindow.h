#pragma once

#include <SDL3/SDL.h>

#include "core/Subroutine.h"
#include "ButtonPanel.h"
#include "WindowTitlebar.h"

class Button;

class ButtonsWindow : public Subroutine {
public:
    explicit ButtonsWindow(App* app);
    ~ButtonsWindow() override;

    void event(const SDL_Event& event) override;
    void draw() override;
private:
    SDL_Texture* buttonTexture = nullptr;

    ButtonPanel buttons;
    WindowTitlebar titlebar;

    float mouseX = 0.0f;
    float mouseY = 0.0f;

    void activateButton(const Button& button);
};