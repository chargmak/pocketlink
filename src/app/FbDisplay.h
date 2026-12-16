// Screen output for handhelds where SDL can't open a window (TrimUI Brick):
// SDL's software renderer draws into `surface()`, and present() copies that
// to the Linux framebuffer (/dev/fb0), converting the pixel format and
// rotating if the panel is mounted sideways.
#pragma once

#include <SDL3/SDL.h>

#include "app/GlesOutput.h"

#include <cstdint>
#include <string>
#include <vector>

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
    // Fast path while just playing: scale the console's picture (mGBA's
    // 0x00BBGGRR pixels) by a whole number straight onto the screen, skipping
    // the renderer. Returns false if it can't (rotated panel), so the caller
    // draws the normal way.
    bool blitGame(const uint32_t* pixels, int w, int h, int filter = 0);  // filter needs the GPU
    bool usingGpu() const { return gl_.isOpen(); }
    GlesOutput& gpu() { return gl_; }  // whole frames, menus included (see GlesOutput::drawFrame)
    void countGpuFrame() { ++frames_; }
    void clear();  // blank the screen (on exit, so the launcher redraws cleanly)
    // Time spent copying to the screen and flipping since the last call (for the log).
    void takeStats(uint64_t* copyNs, uint64_t* flipNs, uint64_t* frames, uint64_t* bytes);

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
    int lastW_ = 0, lastH_ = 0, clearPages_ = 0;
    uint32_t* row_ = nullptr;
    size_t rowCap_ = 0;
    GlesOutput gl_;          // drawing through the GPU, when it works
    bool useWrite_ = false;  // write() to the device instead of storing into the mapping
    uint64_t copyNs_ = 0, flipNs_ = 0, frames_ = 0, bytes_ = 0;
    std::vector<uint32_t> prev_;  // last game picture, to skip rows that didn't change
    void put(size_t offset, const void* src, size_t len);
    void benchmark();
    int target() const { return pages_ > 1 ? 1 - page_ : page_; }
    void flip(int target);
};

}  // namespace pl
