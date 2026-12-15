#pragma once
#include <SDL3/SDL.h>
#include <cstdint>

namespace pl {

// Default bindings
//   Keyboard: arrows = D-pad, X = A, Z = B, A = L, S = R, Enter = Start, Backspace = Select
//   Gamepad:  south/east = B/A (Nintendo layout by position), shoulders = L/R
class Input {
public:
    void handleEvent(const SDL_Event& e);
    uint32_t keys() const;
    // Analog triggers (L2/R2) pressed past halfway.
    bool leftTrigger() const;
    bool rightTrigger() const;
    // TrimUI handhelds' built-in controls aren't in SDL's controller list:
    // give SDL a layout for them when they show up.
    static void addBuiltInMapping(SDL_JoystickID id);

private:
    void openGamepad(SDL_JoystickID id);
    SDL_Gamepad* pad_ = nullptr;
};

}  // namespace pl
