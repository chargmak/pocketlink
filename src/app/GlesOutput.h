// Screen output through the GPU (OpenGL ES 2 over EGL), for handhelds where
// the framebuffer is too slow to fill from the CPU (TrimUI Brick: PowerVR
// GE8300 with the "NULL window system" EGL, which draws straight to the
// screen). The device's libEGL/libGLESv2 are loaded at run time, so the same
// binary still starts (using the plain framebuffer) where they're missing.
#pragma once

#include <cstdint>
#include <string>

struct ImDrawData;

namespace pl {

class GlesOutput {
public:
    ~GlesOutput();
    // Opens the GPU's window on the whole screen. `pbuffer` draws off-screen
    // instead (tests on a PC). Returns false with a reason if it can't.
    bool open(bool pbuffer, std::string* error);
    void close();
    bool isOpen() const { return ctx_ != nullptr; }
    int width() const { return w_; }
    int height() const { return h_; }

    // The console's picture (mGBA's 0x00BBGGRR pixels), scaled by a whole
    // number and centred, on black.
    // filter: 0 sharp pixels, 1 smooth, 2 LCD grid (thin dark lines between pixels).
    void drawGame(const uint32_t* pixels, int w, int h, int filter = 0);
    // A whole-screen picture in XRGB8888 (the menus drawn by the CPU).
    void drawScreen(const void* pixels, int w, int h, int pitch);
    // A whole frame drawn by the GPU: the console's picture in the pixel
    // rectangle x, y, w, h (game may be null), then the menus (Dear ImGui's
    // draw lists) on top. Far faster than drawing the menus with the CPU.
    void drawFrame(const uint32_t* game, int gw, int gh, int filter, float x, float y, float w, float h,
                   ImDrawData* ui);
    // Frees the menu textures (font) before Dear ImGui's own renderer shuts down.
    void releaseUiTextures();
    // Tests: read back the screen as 0xAARRGGBB rows (top first).
    bool readPixels(uint32_t* out);

private:
    void* egl_ = nullptr;  // dlopen handles
    void* gles_ = nullptr;
    void* dpy_ = nullptr;
    void* surf_ = nullptr;
    void* ctx_ = nullptr;
    int w_ = 0, h_ = 0;
    unsigned prog_ = 0, gameTex_ = 0, uiTex_ = 0;
    int locPos_ = -1, locUv_ = -1, locTex_ = -1, locBgr_ = -1, locGrid_ = -1, locSize_ = -1;
    int gameFilter_ = -1;
    int gameW_ = 0, gameH_ = 0, uiW_ = 0, uiH_ = 0;
    unsigned uiProg_ = 0;
    int uPos_ = -1, uUv_ = -1, uCol_ = -1, uTex_ = -1, uSize_ = -1;
    bool buildUiProgram(std::string* error);
    void drawImGui(ImDrawData* dd);
    void uploadGame(const uint32_t* pixels, int w, int h, int filter);
    bool loadFunctions();
    bool buildProgram(std::string* error);
    void drawQuad(unsigned tex, bool bgr, float x0, float y0, float x1, float y1);
    void swap();
};

}  // namespace pl
