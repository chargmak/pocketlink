// Screen output for handhelds where SDL can't open a window (TrimUI Brick):
// SDL's software renderer draws into `surface()`, and present() copies that
// to the Linux framebuffer (/dev/fb0), converting the pixel format and
// rotating if the panel is mounted sideways.
#pragma once

#include <SDL3/SDL.h>

#include <cstdint>
#include <string>

namespace pl {

class FbDisplay {
public:
    ~FbDisplay();
    bool open(const char* device, std::string* error);
    void close();

    SDL_Surface* surface() const { return surface_; }  // what the app draws into (landscape)
    int width() const { return surface_ ? surface_->w : 0; }
    int height() const { return surface_ ? surface_->h : 0; }
    void present();
    void clear();  // blank the screen (on exit, so the launcher redraws cleanly)

private:
    int fd_ = -1;
    uint8_t* map_ = nullptr;
    size_t mapSize_ = 0;
    int xres_ = 0, yres_ = 0, bpp_ = 0, stride_ = 0;
    int pages_ = 1, page_ = 0;
    bool rotate_ = false;  // panel is portrait: turn our landscape picture 90 degrees
    int rOff_ = 16, gOff_ = 8, bOff_ = 0;
    int rLen_ = 8, gLen_ = 8, bLen_ = 8;
    SDL_Surface* surface_ = nullptr;
};

}  // namespace pl
