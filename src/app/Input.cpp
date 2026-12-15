#include "app/Input.h"

#include "core/EmuCore.h"

#include <string>

namespace pl {

void Input::openGamepad(SDL_JoystickID id) {
    if (!pad_) pad_ = SDL_OpenGamepad(id);
}

void Input::addBuiltInMapping(SDL_JoystickID id) {
    if (SDL_IsGamepad(id)) return;
    const char* name = SDL_GetJoystickNameForID(id);
    if (!name || !SDL_strcasestr(name, "trimui")) return;
    // Button numbers of the Brick / Smart Pro controls (from their evdev device).
    // SDL names buttons by position: a = bottom (the Brick's B), b = right (A),
    // x = left (Y), y = top (X).
    char guid[64];
    SDL_GUIDToString(SDL_GetJoystickGUIDForID(id), guid, sizeof guid);
    std::string m = std::string(guid) + "," + name +
                    ",a:b0,b:b1,x:b2,y:b3,leftshoulder:b4,rightshoulder:b5,back:b6,start:b7,guide:b8,"
                    "leftstick:b9,rightstick:b10,dpup:h0.1,dpright:h0.2,dpdown:h0.4,dpleft:h0.8,"
                    "leftx:a0,lefty:a1,rightx:a3,righty:a4,lefttrigger:a2,righttrigger:a5,";
    if (SDL_AddGamepadMapping(m.c_str()) < 0) SDL_Log("Gamepad mapping failed: %s", SDL_GetError());
    else SDL_Log("Built-in controls: %s", name);
}

bool Input::leftTrigger() const { return pad_ && SDL_GetGamepadAxis(pad_, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 16000; }
bool Input::rightTrigger() const { return pad_ && SDL_GetGamepadAxis(pad_, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 16000; }

void Input::handleEvent(const SDL_Event& e) {
    if (e.type == SDL_EVENT_JOYSTICK_ADDED) {
        addBuiltInMapping(e.jdevice.which);  // SDL then reports it as a gamepad
    } else if (e.type == SDL_EVENT_GAMEPAD_ADDED) {
        openGamepad(e.gdevice.which);
    } else if (e.type == SDL_EVENT_GAMEPAD_REMOVED && pad_ &&
               SDL_GetGamepadID(pad_) == e.gdevice.which) {
        SDL_CloseGamepad(pad_);
        pad_ = nullptr;
    }
}

uint32_t Input::keys() const {
    uint32_t k = 0;
    const bool* kb = SDL_GetKeyboardState(nullptr);
    if (kb[SDL_SCANCODE_X]) k |= KeyA;
    if (kb[SDL_SCANCODE_Z]) k |= KeyB;
    if (kb[SDL_SCANCODE_A]) k |= KeyL;
    if (kb[SDL_SCANCODE_S]) k |= KeyR;
    if (kb[SDL_SCANCODE_RETURN]) k |= KeyStart;
    if (kb[SDL_SCANCODE_BACKSPACE] || kb[SDL_SCANCODE_RSHIFT]) k |= KeySelect;
    if (kb[SDL_SCANCODE_UP]) k |= KeyUp;
    if (kb[SDL_SCANCODE_DOWN]) k |= KeyDown;
    if (kb[SDL_SCANCODE_LEFT]) k |= KeyLeft;
    if (kb[SDL_SCANCODE_RIGHT]) k |= KeyRight;

    if (pad_) {
        auto btn = [&](SDL_GamepadButton b) { return SDL_GetGamepadButton(pad_, b); };
        // Positional Nintendo layout: right face button = A, bottom = B.
        if (btn(SDL_GAMEPAD_BUTTON_EAST)) k |= KeyA;
        if (btn(SDL_GAMEPAD_BUTTON_SOUTH)) k |= KeyB;
        if (btn(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)) k |= KeyL;
        if (btn(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)) k |= KeyR;
        if (btn(SDL_GAMEPAD_BUTTON_START)) k |= KeyStart;
        if (btn(SDL_GAMEPAD_BUTTON_BACK)) k |= KeySelect;
        if (btn(SDL_GAMEPAD_BUTTON_DPAD_UP)) k |= KeyUp;
        if (btn(SDL_GAMEPAD_BUTTON_DPAD_DOWN)) k |= KeyDown;
        if (btn(SDL_GAMEPAD_BUTTON_DPAD_LEFT)) k |= KeyLeft;
        if (btn(SDL_GAMEPAD_BUTTON_DPAD_RIGHT)) k |= KeyRight;
        constexpr int16_t dead = 16000;
        int16_t x = SDL_GetGamepadAxis(pad_, SDL_GAMEPAD_AXIS_LEFTX);
        int16_t y = SDL_GetGamepadAxis(pad_, SDL_GAMEPAD_AXIS_LEFTY);
        if (x < -dead) k |= KeyLeft;
        if (x > dead) k |= KeyRight;
        if (y < -dead) k |= KeyUp;
        if (y > dead) k |= KeyDown;
    }
    // A real D-pad cannot press opposite directions; some games misbehave if we do.
    if ((k & KeyLeft) && (k & KeyRight)) k &= ~(KeyLeft | KeyRight);
    if ((k & KeyUp) && (k & KeyDown)) k &= ~(KeyUp | KeyDown);
    return k;
}

}  // namespace pl
