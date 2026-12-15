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

private:
    void openGamepad(SDL_JoystickID id);
    SDL_Gamepad* pad_ = nullptr;
};

}  // namespace pl
