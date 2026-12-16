#include "app/GlesOutput.h"

#if defined(__linux__) && !defined(__ANDROID__)
#include <dlfcn.h>

#include <SDL3/SDL.h>
#include <imgui.h>

#include <algorithm>
#include <cstring>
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
                 GL_PACK_ALIGNMENT = 0x0D05, GL_BLEND = 0x0BE2, GL_SCISSOR_TEST = 0x0C11, GL_SRC_ALPHA = 0x0302,
                 GL_ONE_MINUS_SRC_ALPHA = 0x0303, GL_ONE = 1, GL_TRIANGLES = 0x0004, GL_UNSIGNED_SHORT = 0x1403,
                 GL_UNSIGNED_INT = 0x1405;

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
    void (*glEnable)(GLenum);
    void (*glDisable)(GLenum);
    void (*glBlendFuncSeparate)(GLenum, GLenum, GLenum, GLenum);
    void (*glScissor)(GLint, GLint, GLsizei, GLsizei);
    void (*glDrawElements)(GLenum, GLsizei, GLenum, const void*);
    void (*glDisableVertexAttribArray)(GLuint);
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

// Menus: Dear ImGui's triangles in screen pixels, coloured and textured (font).
const char* kUiVertex = R"(
attribute vec2 aPos;
attribute vec2 aUv;
attribute vec4 aCol;
uniform vec2 uSize;
varying vec2 vUv;
varying vec4 vCol;
void main() {
    vUv = aUv;
    vCol = aCol;
    gl_Position = vec4(aPos.x / uSize.x * 2.0 - 1.0, 1.0 - aPos.y / uSize.y * 2.0, 0.0, 1.0);
}
)";
const char* kUiFragment = R"(
precision mediump float;
varying vec2 vUv;
varying vec4 vCol;
uniform sampler2D uTex;
void main() { gl_FragColor = vCol * texture2D(uTex, vUv); }
)";

GLuint compileProgram(const char* vsrc, const char* fsrc, std::string* error) {
    auto compile = [&](GLenum type, const char* src) -> GLuint {
        GLuint sh = f.glCreateShader(type);
        f.glShaderSource(sh, 1, &src, nullptr);
        f.glCompileShader(sh);
        GLint ok = 0;
        f.glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[512] = {};
            f.glGetShaderInfoLog(sh, sizeof(log) - 1, nullptr, log);
            if (error) *error = std::string("shader didn't compile: ") + log;
            f.glDeleteShader(sh);
            return 0;
        }
        return sh;
    };
    GLuint vs = compile(GL_VERTEX_SHADER, vsrc);
    if (!vs) return 0;
    GLuint fs = compile(GL_FRAGMENT_SHADER, fsrc);
    if (!fs) {
        f.glDeleteShader(vs);
        return 0;
    }
    GLuint prog = f.glCreateProgram();
    f.glAttachShader(prog, vs);
    f.glAttachShader(prog, fs);
    f.glLinkProgram(prog);
    f.glDeleteShader(vs);
    f.glDeleteShader(fs);
    GLint ok = 0;
    f.glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        if (error) *error = "shader didn't link";
        f.glDeleteProgram(prog);
        return 0;
    }
    return prog;
}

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
    G(glFinish); G(glEnable); G(glDisable); G(glBlendFuncSeparate); G(glScissor); G(glDrawElements);
    G(glDisableVertexAttribArray);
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
    if (!buildProgram(error) || !buildUiProgram(error)) {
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

bool GlesOutput::buildUiProgram(std::string* error) {
    uiProg_ = compileProgram(kUiVertex, kUiFragment, error);
    if (!uiProg_) return false;
    uPos_ = f.glGetAttribLocation(uiProg_, "aPos");
    uUv_ = f.glGetAttribLocation(uiProg_, "aUv");
    uCol_ = f.glGetAttribLocation(uiProg_, "aCol");
    uTex_ = f.glGetUniformLocation(uiProg_, "uTex");
    uSize_ = f.glGetUniformLocation(uiProg_, "uSize");
    f.glUseProgram(uiProg_);
    f.glUniform1i(uTex_, 0);
    f.glUseProgram(prog_);
    return uPos_ >= 0 && uUv_ >= 0 && uCol_ >= 0;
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

void GlesOutput::uploadGame(const uint32_t* pixels, int w, int h, int filter) {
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
}

void GlesOutput::drawGame(const uint32_t* pixels, int w, int h, int filter) {
    if (!ctx_ || w <= 0 || h <= 0) return;
    uploadGame(pixels, w, h, filter);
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

void GlesOutput::drawFrame(const uint32_t* game, int gw, int gh, int filter, float x, float y, float w, float h,
                           ImDrawData* ui) {
    if (!ctx_) return;
    f.glUseProgram(prog_);
    f.glClear(GL_COLOR_BUFFER_BIT);
    if (game && gw > 0 && gh > 0 && w > 0 && h > 0) {
        uploadGame(game, gw, gh, filter);
        f.glUniform1i(locGrid_, filter == 2 && w / gw >= 3 ? 1 : 0);
        f.glUniform2f(locSize_, float(gw), float(gh));
        drawQuad(gameTex_, false, x, y, x + w, y + h);
        f.glUniform1i(locGrid_, 0);
    }
    if (ui) drawImGui(ui);
    swap();
}

void GlesOutput::drawImGui(ImDrawData* dd) {
    // Fonts and other textures Dear ImGui asks for (created, grown or freed).
    if (dd->Textures) {
        for (ImTextureData* tex : *dd->Textures) {
            if (tex->Status == ImTextureStatus_WantCreate) {
                GLuint id = 0;
                f.glGenTextures(1, &id);
                f.glBindTexture(GL_TEXTURE_2D, id);
                f.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                f.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                f.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                f.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                f.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, tex->Width, tex->Height, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                               tex->GetPixels());
                tex->SetTexID(static_cast<ImTextureID>(id));
                tex->SetStatus(ImTextureStatus_OK);
            } else if (tex->Status == ImTextureStatus_WantUpdates) {
                // GLES 2 has no row length for uploads: copy each changed block into one piece.
                f.glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(tex->TexID));
                std::vector<uint8_t> tmp;
                for (const ImTextureRect& r : tex->Updates) {
                    const int pitch = r.w * tex->BytesPerPixel;
                    tmp.resize(static_cast<size_t>(pitch) * r.h);
                    for (int row = 0; row < r.h; ++row)
                        std::memcpy(tmp.data() + static_cast<size_t>(row) * pitch, tex->GetPixelsAt(r.x, r.y + row), pitch);
                    f.glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                    f.glTexSubImage2D(GL_TEXTURE_2D, 0, r.x, r.y, r.w, r.h, GL_RGBA, GL_UNSIGNED_BYTE, tmp.data());
                    f.glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
                }
                tex->SetStatus(ImTextureStatus_OK);
            } else if (tex->Status == ImTextureStatus_WantDestroy && tex->UnusedFrames > 0) {
                GLuint id = static_cast<GLuint>(tex->TexID);
                if (id) f.glDeleteTextures(1, &id);
                tex->SetTexID(ImTextureID_Invalid);
                tex->SetStatus(ImTextureStatus_Destroyed);
            }
        }
    }

    const float sx = dd->FramebufferScale.x, sy = dd->FramebufferScale.y;
    f.glUseProgram(uiProg_);
    f.glUniform2f(uSize_, float(w_), float(h_));
    f.glEnable(GL_BLEND);
    f.glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    f.glEnable(GL_SCISSOR_TEST);
    f.glEnableVertexAttribArray(static_cast<GLuint>(uPos_));
    f.glEnableVertexAttribArray(static_cast<GLuint>(uUv_));
    f.glEnableVertexAttribArray(static_cast<GLuint>(uCol_));
    const GLenum idxType = sizeof(ImDrawIdx) == 2 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT;
    for (const ImDrawList* list : dd->CmdLists) {
        const ImDrawVert* vtx = list->VtxBuffer.Data;
        const ImDrawIdx* idx = list->IdxBuffer.Data;
        for (const ImDrawCmd& cmd : list->CmdBuffer) {
            if (cmd.UserCallback) {
                if (cmd.UserCallback != ImDrawCallback_ResetRenderState) cmd.UserCallback(list, &cmd);
                continue;
            }
            const float cx0 = (cmd.ClipRect.x - dd->DisplayPos.x) * sx, cy0 = (cmd.ClipRect.y - dd->DisplayPos.y) * sy;
            const float cx1 = (cmd.ClipRect.z - dd->DisplayPos.x) * sx, cy1 = (cmd.ClipRect.w - dd->DisplayPos.y) * sy;
            if (cx1 <= cx0 || cy1 <= cy0) continue;
            f.glScissor(static_cast<GLint>(cx0), static_cast<GLint>(h_ - cy1), static_cast<GLsizei>(cx1 - cx0),
                        static_cast<GLsizei>(cy1 - cy0));
            f.glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(cmd.GetTexID()));
            // Client-side arrays: GLES 2 has no base vertex, so point at this command's first vertex.
            const ImDrawVert* v = vtx + cmd.VtxOffset;
            f.glVertexAttribPointer(static_cast<GLuint>(uPos_), 2, GL_FLOAT, 0, sizeof(ImDrawVert), &v->pos);
            f.glVertexAttribPointer(static_cast<GLuint>(uUv_), 2, GL_FLOAT, 0, sizeof(ImDrawVert), &v->uv);
            f.glVertexAttribPointer(static_cast<GLuint>(uCol_), 4, GL_UNSIGNED_BYTE, 1, sizeof(ImDrawVert), &v->col);
            f.glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(cmd.ElemCount), idxType, idx + cmd.IdxOffset);
        }
    }
    f.glDisableVertexAttribArray(static_cast<GLuint>(uCol_));
    f.glDisable(GL_SCISSOR_TEST);
    f.glDisable(GL_BLEND);
    f.glUseProgram(prog_);
}

void GlesOutput::releaseUiTextures() {
    if (!ctx_ || !ImGui::GetCurrentContext()) return;
    for (ImTextureData* tex : ImGui::GetPlatformIO().Textures) {
        if (tex->TexID == ImTextureID_Invalid) continue;
        GLuint id = static_cast<GLuint>(tex->TexID);
        f.glDeleteTextures(1, &id);
        tex->SetTexID(ImTextureID_Invalid);
        tex->SetStatus(ImTextureStatus_Destroyed);
    }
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
        if (uiProg_) f.glDeleteProgram(uiProg_);
        if (gameTex_) f.glDeleteTextures(1, &gameTex_);
        if (uiTex_) f.glDeleteTextures(1, &uiTex_);
        f.eglMakeCurrent(dpy_, nullptr, nullptr, nullptr);
        if (ctx_) f.eglDestroyContext(dpy_, ctx_);
        if (surf_) f.eglDestroySurface(dpy_, surf_);
        if (dpy_) f.eglTerminate(dpy_);
    }
    prog_ = uiProg_ = gameTex_ = uiTex_ = 0;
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
void GlesOutput::drawFrame(const uint32_t*, int, int, int, float, float, float, float, ImDrawData*) {}
void GlesOutput::releaseUiTextures() {}
bool GlesOutput::readPixels(uint32_t*) { return false; }
}  // namespace pl
#endif
