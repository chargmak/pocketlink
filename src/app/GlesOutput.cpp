#include "app/GlesOutput.h"

#if defined(__linux__) && !defined(__ANDROID__)
#include <dlfcn.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <type_traits>
#include <vector>

namespace pl {
namespace {

// Just the EGL / GLES 2 names we use, so no headers are needed to build.
using EGLint = int32_t;
using EGLBoolean = unsigned;
using EGLenum = unsigned;
using GLenum = unsigned;
using GLuint = unsigned;
using GLint = int;
using GLsizei = int;
using GLfloat = float;
using GLchar = char;

constexpr EGLint EGL_NONE = 0x3038, EGL_RED_SIZE = 0x3024, EGL_GREEN_SIZE = 0x3023, EGL_BLUE_SIZE = 0x3022,
                 EGL_SURFACE_TYPE = 0x3033, EGL_WINDOW_BIT = 0x0004, EGL_PBUFFER_BIT = 0x0001,
                 EGL_RENDERABLE_TYPE = 0x3040, EGL_OPENGL_ES2_BIT = 0x0004, EGL_CONTEXT_CLIENT_VERSION = 0x3098,
                 EGL_WIDTH = 0x3057, EGL_HEIGHT = 0x3056;
constexpr EGLenum EGL_OPENGL_ES_API = 0x30A0;
constexpr GLenum GL_LINEAR = 0x2601, GL_TEXTURE_2D = 0x0DE1, GL_RGBA = 0x1908, GL_UNSIGNED_BYTE = 0x1401,
                 GL_TEXTURE_MIN_FILTER = 0x2801, GL_TEXTURE_MAG_FILTER = 0x2800, GL_NEAREST = 0x2600,
                 GL_TEXTURE_WRAP_S = 0x2802, GL_TEXTURE_WRAP_T = 0x2803, GL_CLAMP_TO_EDGE = 0x812F,
                 GL_FRAGMENT_SHADER = 0x8B30, GL_VERTEX_SHADER = 0x8B31, GL_COMPILE_STATUS = 0x8B81,
                 GL_LINK_STATUS = 0x8B82, GL_TRIANGLE_STRIP = 0x0005, GL_FLOAT = 0x1406,
                 GL_COLOR_BUFFER_BIT = 0x4000, GL_TEXTURE0 = 0x84C0, GL_UNPACK_ALIGNMENT = 0x0CF5,
                 GL_PACK_ALIGNMENT = 0x0D05;

struct Fns {
    void* (*eglGetDisplay)(void*);
    EGLBoolean (*eglInitialize)(void*, EGLint*, EGLint*);
    EGLBoolean (*eglBindAPI)(EGLenum);
    EGLBoolean (*eglChooseConfig)(void*, const EGLint*, void**, EGLint, EGLint*);
    void* (*eglCreateWindowSurface)(void*, void*, void*, const EGLint*);
    void* (*eglCreatePbufferSurface)(void*, void*, const EGLint*);
    void* (*eglCreateContext)(void*, void*, void*, const EGLint*);
    EGLBoolean (*eglMakeCurrent)(void*, void*, void*, void*);
    EGLBoolean (*eglSwapBuffers)(void*, void*);
    EGLBoolean (*eglSwapInterval)(void*, EGLint);
    EGLBoolean (*eglQuerySurface)(void*, void*, EGLint, EGLint*);
    EGLBoolean (*eglDestroySurface)(void*, void*);
    EGLBoolean (*eglDestroyContext)(void*, void*);
    EGLBoolean (*eglTerminate)(void*);
    EGLint (*eglGetError)();

    void (*glGenTextures)(GLsizei, GLuint*);
    void (*glDeleteTextures)(GLsizei, const GLuint*);
    void (*glBindTexture)(GLenum, GLuint);
    void (*glTexParameteri)(GLenum, GLenum, GLint);
    void (*glTexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
    void (*glTexSubImage2D)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*);
    void (*glPixelStorei)(GLenum, GLint);
    GLuint (*glCreateShader)(GLenum);
    void (*glShaderSource)(GLuint, GLsizei, const GLchar* const*, const GLint*);
    void (*glCompileShader)(GLuint);
    void (*glGetShaderiv)(GLuint, GLenum, GLint*);
    void (*glGetShaderInfoLog)(GLuint, GLsizei, GLsizei*, GLchar*);
    GLuint (*glCreateProgram)();
    void (*glAttachShader)(GLuint, GLuint);
    void (*glLinkProgram)(GLuint);
    void (*glGetProgramiv)(GLuint, GLenum, GLint*);
    void (*glDeleteShader)(GLuint);
    void (*glDeleteProgram)(GLuint);
    void (*glUseProgram)(GLuint);
    GLint (*glGetAttribLocation)(GLuint, const GLchar*);
    GLint (*glGetUniformLocation)(GLuint, const GLchar*);
    void (*glUniform1i)(GLint, GLint);
    void (*glUniform2f)(GLint, GLfloat, GLfloat);
    void (*glEnableVertexAttribArray)(GLuint);
    void (*glVertexAttribPointer)(GLuint, GLint, GLenum, unsigned char, GLsizei, const void*);
    void (*glViewport)(GLint, GLint, GLsizei, GLsizei);
    void (*glClearColor)(GLfloat, GLfloat, GLfloat, GLfloat);
    void (*glClear)(unsigned);
    void (*glActiveTexture)(GLenum);
    void (*glDrawArrays)(GLenum, GLint, GLsizei);
    void (*glReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*);
    void (*glFinish)();
};
Fns f;

void* openLib(const char* const* names) {
    for (const char* const* n = names; *n; ++n)
        if (void* h = dlopen(*n, RTLD_NOW | RTLD_GLOBAL)) return h;
    return nullptr;
}

const char* kVertex = R"(
attribute vec2 aPos;
attribute vec2 aUv;
varying vec2 vUv;
void main() { vUv = aUv; gl_Position = vec4(aPos, 0.0, 1.0); }
)";
const char* kFragment = R"(
precision mediump float;
varying vec2 vUv;
uniform sampler2D uTex;
uniform int uBgr;
uniform int uGrid;
uniform vec2 uSize;
void main() {
    vec3 c = texture2D(uTex, vUv).rgb;
    if (uBgr == 1) c = c.bgr;
    if (uGrid == 1) {
        vec2 p = fract(vUv * uSize);
        if (p.x > 0.75 || p.y > 0.75) c *= 0.7;
    }
    gl_FragColor = vec4(c, 1.0);
}
)";

}  // namespace

GlesOutput::~GlesOutput() { close(); }

bool GlesOutput::loadFunctions() {
    static const char* eglNames[] = {"libEGL.so.1", "libEGL.so", nullptr};
    static const char* glesNames[] = {"libGLESv2.so.2", "libGLESv2.so", nullptr};
    egl_ = openLib(eglNames);
    gles_ = openLib(glesNames);
    if (!egl_ || !gles_) return false;
    bool ok = true;
    auto get = [&](auto& fn, void* lib, const char* name) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(dlsym(lib, name));
        if (!fn) ok = false;
    };
#define E(n) get(f.n, egl_, #n)
#define G(n) get(f.n, gles_, #n)
    E(eglGetDisplay); E(eglInitialize); E(eglBindAPI); E(eglChooseConfig); E(eglCreateWindowSurface);
    E(eglCreatePbufferSurface); E(eglCreateContext); E(eglMakeCurrent); E(eglSwapBuffers); E(eglSwapInterval);
    E(eglQuerySurface); E(eglDestroySurface); E(eglDestroyContext); E(eglTerminate); E(eglGetError);
    G(glGenTextures); G(glDeleteTextures); G(glBindTexture); G(glTexParameteri); G(glTexImage2D);
    G(glTexSubImage2D); G(glPixelStorei); G(glCreateShader); G(glShaderSource); G(glCompileShader);
    G(glGetShaderiv); G(glGetShaderInfoLog); G(glCreateProgram); G(glAttachShader); G(glLinkProgram);
    G(glGetProgramiv); G(glDeleteShader); G(glDeleteProgram); G(glUseProgram); G(glGetAttribLocation);
    G(glGetUniformLocation); G(glUniform1i); G(glUniform2f); G(glEnableVertexAttribArray); G(glVertexAttribPointer);
    G(glViewport); G(glClearColor); G(glClear); G(glActiveTexture); G(glDrawArrays); G(glReadPixels);
    G(glFinish);
#undef E
#undef G
    return ok;
}

bool GlesOutput::open(bool pbuffer, std::string* error) {
    auto fail = [&](const std::string& msg) {
        if (error) *error = msg;
        close();
        return false;
    };
    if (!loadFunctions()) return fail("no OpenGL ES libraries");
    dpy_ = f.eglGetDisplay(nullptr);  // EGL_DEFAULT_DISPLAY
    if (!dpy_ || !f.eglInitialize(dpy_, nullptr, nullptr)) return fail("EGL didn't start");
    f.eglBindAPI(EGL_OPENGL_ES_API);
    const EGLint attrs[] = {EGL_RED_SIZE,        8,
                            EGL_GREEN_SIZE,      8,
                            EGL_BLUE_SIZE,       8,
                            EGL_SURFACE_TYPE,    pbuffer ? EGL_PBUFFER_BIT : EGL_WINDOW_BIT,
                            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                            EGL_NONE};
    void* cfg = nullptr;
    EGLint n = 0;
    if (!f.eglChooseConfig(dpy_, attrs, &cfg, 1, &n) || n < 1) return fail("no suitable EGL config");
    if (pbuffer) {
        const EGLint pb[] = {EGL_WIDTH, 1024, EGL_HEIGHT, 768, EGL_NONE};
        surf_ = f.eglCreatePbufferSurface(dpy_, cfg, pb);
    } else {
        // The PowerVR "NULL window system" draws to the whole screen; it takes
        // no native window (the Brick's own SDL2 passes none either).
        surf_ = f.eglCreateWindowSurface(dpy_, cfg, nullptr, nullptr);
    }
    if (!surf_) return fail("can't create the EGL surface (error " + std::to_string(f.eglGetError()) + ")");
    const EGLint ctxAttrs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    ctx_ = f.eglCreateContext(dpy_, cfg, nullptr, ctxAttrs);
    if (!ctx_) return fail("can't create the GLES context");
    if (!f.eglMakeCurrent(dpy_, surf_, surf_, ctx_)) return fail("can't use the GLES context");
    f.eglQuerySurface(dpy_, surf_, EGL_WIDTH, &w_);
    f.eglQuerySurface(dpy_, surf_, EGL_HEIGHT, &h_);
    if (w_ <= 0 || h_ <= 0) return fail("the GPU's screen has no size");
    // Don't wait for the screen's refresh in eglSwapBuffers: the app paces
    // itself to the console's 59.7 fps. PL_GL_VSYNC=1 to try waiting.
    const char* vs = SDL_getenv("PL_GL_VSYNC");
    f.eglSwapInterval(dpy_, vs && vs[0] == '1' ? 1 : 0);
    if (!buildProgram(error)) {
        std::string e = error ? *error : "";
        return fail(e);
    }
    f.glGenTextures(1, &gameTex_);
    f.glGenTextures(1, &uiTex_);
    for (GLuint t : {gameTex_, uiTex_}) {
        f.glBindTexture(GL_TEXTURE_2D, t);
        f.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        f.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        f.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        f.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    f.glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    f.glViewport(0, 0, w_, h_);
    f.glClearColor(0, 0, 0, 1);
    SDL_Log("GPU screen: %dx%d%s", w_, h_, pbuffer ? " (off-screen test)" : "");
    return true;
}

bool GlesOutput::buildProgram(std::string* error) {
    auto compile = [&](GLenum type, const char* src) -> GLuint {
        GLuint s = f.glCreateShader(type);
        f.glShaderSource(s, 1, &src, nullptr);
        f.glCompileShader(s);
        GLint ok = 0;
        f.glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[512] = {};
            f.glGetShaderInfoLog(s, sizeof(log) - 1, nullptr, log);
            if (error) *error = std::string("shader didn't compile: ") + log;
            f.glDeleteShader(s);
            return 0;
        }
        return s;
    };
    GLuint vs = compile(GL_VERTEX_SHADER, kVertex);
    if (!vs) return false;
    GLuint fs = compile(GL_FRAGMENT_SHADER, kFragment);
    if (!fs) {
        f.glDeleteShader(vs);
        return false;
    }
    prog_ = f.glCreateProgram();
    f.glAttachShader(prog_, vs);
    f.glAttachShader(prog_, fs);
    f.glLinkProgram(prog_);
    f.glDeleteShader(vs);
    f.glDeleteShader(fs);
    GLint ok = 0;
    f.glGetProgramiv(prog_, GL_LINK_STATUS, &ok);
    if (!ok) {
        if (error) *error = "shader didn't link";
        return false;
    }
    f.glUseProgram(prog_);
    locPos_ = f.glGetAttribLocation(prog_, "aPos");
    locUv_ = f.glGetAttribLocation(prog_, "aUv");
    locTex_ = f.glGetUniformLocation(prog_, "uTex");
    locBgr_ = f.glGetUniformLocation(prog_, "uBgr");
    locGrid_ = f.glGetUniformLocation(prog_, "uGrid");
    locSize_ = f.glGetUniformLocation(prog_, "uSize");
    f.glUniform1i(locTex_, 0);
    f.glActiveTexture(GL_TEXTURE0);
    return locPos_ >= 0 && locUv_ >= 0;
}

void GlesOutput::drawQuad(unsigned tex, bool bgr, float x0, float y0, float x1, float y1) {
    // Pixel rectangle (top-left origin) to GL's -1..1 with y up.
    const float l = x0 / w_ * 2 - 1, r = x1 / w_ * 2 - 1;
    const float t = 1 - y0 / h_ * 2, b = 1 - y1 / h_ * 2;
    const GLfloat pos[] = {l, t, l, b, r, t, r, b};
    const GLfloat uv[] = {0, 0, 0, 1, 1, 0, 1, 1};  // texture row 0 is the top of the picture
    f.glBindTexture(GL_TEXTURE_2D, tex);
    f.glUniform1i(locBgr_, bgr ? 1 : 0);
    f.glEnableVertexAttribArray(static_cast<GLuint>(locPos_));
    f.glEnableVertexAttribArray(static_cast<GLuint>(locUv_));
    f.glVertexAttribPointer(static_cast<GLuint>(locPos_), 2, GL_FLOAT, 0, 0, pos);
    f.glVertexAttribPointer(static_cast<GLuint>(locUv_), 2, GL_FLOAT, 0, 0, uv);
    f.glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void GlesOutput::swap() { f.eglSwapBuffers(dpy_, surf_); }

void GlesOutput::drawGame(const uint32_t* pixels, int w, int h, int filter) {
    if (!ctx_ || w <= 0 || h <= 0) return;
    f.glBindTexture(GL_TEXTURE_2D, gameTex_);
    if (filter != gameFilter_) {
        const GLint mode = filter == 1 ? GL_LINEAR : GL_NEAREST;
        f.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mode);
        f.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mode);
        gameFilter_ = filter;
    }
    if (w != gameW_ || h != gameH_) {
        f.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        gameW_ = w;
        gameH_ = h;
    } else {
        f.glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    }
    const int scale = std::max(1, std::min(w_ / w, h_ / h));
    const float x0 = float(w_ - w * scale) / 2, y0 = float(h_ - h * scale) / 2;
    f.glClear(GL_COLOR_BUFFER_BIT);
    const bool grid = filter == 2 && scale >= 3;
    f.glUniform1i(locGrid_, grid ? 1 : 0);
    f.glUniform2f(locSize_, float(w), float(h));
    drawQuad(gameTex_, false, x0, y0, x0 + w * scale, y0 + h * scale);
    f.glUniform1i(locGrid_, 0);
    swap();
}

void GlesOutput::drawScreen(const void* pixels, int w, int h, int pitch) {
    if (!ctx_ || w <= 0 || h <= 0) return;
    if (pitch != w * 4) return;  // SDL surfaces we make are tightly packed
    f.glBindTexture(GL_TEXTURE_2D, uiTex_);
    if (w != uiW_ || h != uiH_) {
        f.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        uiW_ = w;
        uiH_ = h;
    } else {
        f.glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    }
    drawQuad(uiTex_, true, 0, 0, float(w_), float(h_));
    swap();
}

bool GlesOutput::readPixels(uint32_t* out) {
    if (!ctx_) return false;
    std::vector<uint8_t> rgba(static_cast<size_t>(w_) * h_ * 4);
    f.glPixelStorei(GL_PACK_ALIGNMENT, 4);
    f.glFinish();
    f.glReadPixels(0, 0, w_, h_, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    for (int y = 0; y < h_; ++y) {
        const uint8_t* s = rgba.data() + static_cast<size_t>(h_ - 1 - y) * w_ * 4;  // GL rows start at the bottom
        for (int x = 0; x < w_; ++x, s += 4)
            out[static_cast<size_t>(y) * w_ + x] = 0xFF000000u | (uint32_t(s[0]) << 16) | (uint32_t(s[1]) << 8) | s[2];
    }
    return true;
}

void GlesOutput::close() {
    if (ctx_ || surf_ || dpy_) {
        if (prog_) f.glDeleteProgram(prog_);
        if (gameTex_) f.glDeleteTextures(1, &gameTex_);
        if (uiTex_) f.glDeleteTextures(1, &uiTex_);
        f.eglMakeCurrent(dpy_, nullptr, nullptr, nullptr);
        if (ctx_) f.eglDestroyContext(dpy_, ctx_);
        if (surf_) f.eglDestroySurface(dpy_, surf_);
        if (dpy_) f.eglTerminate(dpy_);
    }
    prog_ = gameTex_ = uiTex_ = 0;
    ctx_ = surf_ = dpy_ = nullptr;
    gameW_ = gameH_ = uiW_ = uiH_ = 0;
    gameFilter_ = -1;
    // The libraries stay loaded: unloading GPU drivers is often unsafe.
}

}  // namespace pl

#else
namespace pl {
GlesOutput::~GlesOutput() {}
bool GlesOutput::open(bool, std::string* error) {
    if (error) *error = "not available on this system";
    return false;
}
void GlesOutput::close() {}
void GlesOutput::drawGame(const uint32_t*, int, int, int) {}
void GlesOutput::drawScreen(const void*, int, int, int) {}
bool GlesOutput::readPixels(uint32_t*) { return false; }
}  // namespace pl
#endif
