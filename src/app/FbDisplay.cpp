#include "app/FbDisplay.h"

#if defined(__linux__) && !defined(__ANDROID__)
#include <fcntl.h>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace pl {

FbDisplay::~FbDisplay() { close(); }

bool FbDisplay::open(const char* device, std::string* error) {
    auto fail = [&](const std::string& msg) {
        if (error) *error = msg;
        close();
        return false;
    };
    fd_ = ::open(device, O_RDWR | (std::getenv("PL_FB_SIZE") ? O_CREAT : 0), 0644);
    if (fd_ < 0) return fail(std::string("can't open ") + device);
    fb_var_screeninfo v{};
    fb_fix_screeninfo f{};
    if (ioctl(fd_, FBIOGET_VSCREENINFO, &v) < 0 || ioctl(fd_, FBIOGET_FSCREENINFO, &f) < 0) {
        // Testing without the device: PL_FB=<file> PL_FB_SIZE=1024x768 draws into a plain file.
        int w = 0, h = 0;
        const char* sz = std::getenv("PL_FB_SIZE");
        if (!sz || std::sscanf(sz, "%dx%d", &w, &h) != 2 || w <= 0 || h <= 0) return fail("can't read the screen mode");
        v.xres = v.xres_virtual = static_cast<uint32_t>(w);
        v.yres = v.yres_virtual = static_cast<uint32_t>(h);
        v.bits_per_pixel = 32;
        v.red.offset = 16, v.green.offset = 8, v.blue.offset = 0;
        v.red.length = v.green.length = v.blue.length = 8;
        f.line_length = static_cast<uint32_t>(w * 4);
        f.smem_len = static_cast<uint32_t>(w * h * 4);
        if (ftruncate(fd_, f.smem_len) != 0) return fail("can't size the test screen file");
    }
    // Ask for 32-bit colour if it's something else; fine if the driver says no.
    if (v.bits_per_pixel != 32 && v.bits_per_pixel != 16) {
        v.bits_per_pixel = 32;
        ioctl(fd_, FBIOPUT_VSCREENINFO, &v);
        ioctl(fd_, FBIOGET_VSCREENINFO, &v);
        ioctl(fd_, FBIOGET_FSCREENINFO, &f);
    }
    xres_ = static_cast<int>(v.xres);
    yres_ = static_cast<int>(v.yres);
    bpp_ = static_cast<int>(v.bits_per_pixel);
    stride_ = static_cast<int>(f.line_length);
    if (bpp_ != 32 && bpp_ != 16) return fail("unsupported screen colour depth " + std::to_string(bpp_));
    rOff_ = static_cast<int>(v.red.offset);
    gOff_ = static_cast<int>(v.green.offset);
    bOff_ = static_cast<int>(v.blue.offset);
    rLen_ = static_cast<int>(v.red.length);
    gLen_ = static_cast<int>(v.green.length);
    bLen_ = static_cast<int>(v.blue.length);
    // Page flipping (FBIOPAN_DISPLAY) waits for the screen's refresh on some
    // drivers, which made games stutter on the Brick: draw to the visible page
    // unless PL_FB_FLIP=1 asks for flipping.
    const char* flipEnv = std::getenv("PL_FB_FLIP");
    const bool wantFlip = flipEnv && flipEnv[0] == '1';
    pages_ = wantFlip && v.yres_virtual >= v.yres * 2 ? 2 : 1;
    page_ = static_cast<int>(v.yoffset / (v.yres ? v.yres : 1)) % pages_;
    mapSize_ = static_cast<size_t>(stride_) * v.yres_virtual;
    if (f.smem_len && mapSize_ > f.smem_len) mapSize_ = f.smem_len;
    void* m = mmap(nullptr, mapSize_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
    if (m == MAP_FAILED) return fail("can't map the screen memory");
    map_ = static_cast<uint8_t*>(m);
    if (static_cast<size_t>(stride_) * yres_ * pages_ > mapSize_) pages_ = 1;

    // The app always draws landscape. PL_FB_ROTATE=0/1 overrides the guess.
    rotate_ = yres_ > xres_;
    if (const char* r = std::getenv("PL_FB_ROTATE")) rotate_ = std::atoi(r) != 0;
    int w = rotate_ ? yres_ : xres_, h = rotate_ ? xres_ : yres_;
    surface_ = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_XRGB8888);
    if (!surface_) return fail("out of memory");
    // Prefer the GPU: filling this framebuffer from the CPU is slow on the
    // Brick. PL_GL=0 turns it off; PL_GL_PBUFFER=1 tests it off-screen.
    const char* glEnv = std::getenv("PL_GL");
    if (!rotate_ && !(glEnv && glEnv[0] == '0')) {
        std::string glErr;
        const char* pb = std::getenv("PL_GL_PBUFFER");
        if (!gl_.open(pb && pb[0] == '1', &glErr)) SDL_Log("GPU drawing not available: %s", glErr.c_str());
    }
    if (!gl_.isOpen()) benchmark();
    SDL_Log("Screen %s: %dx%d, %d bpp (r%d g%d b%d), stride %d, %d page(s)%s", device, xres_, yres_, bpp_, rOff_,
            gOff_, bOff_, stride_, pages_, rotate_ ? ", rotated" : "");
    return true;
}

// Some screens are mapped uncached, so storing into the mapping is slow; the
// kernel's own write() can be much faster. Time both once on a blank screen
// and use the faster one (PL_FB_WRITE=0/1 forces a choice).
void FbDisplay::benchmark() {
    const size_t len = static_cast<size_t>(stride_) * yres_;
    const size_t off = static_cast<size_t>(target()) * len;
    std::vector<uint8_t> zero(len, 0);
    auto time = [&](bool viaWrite) {
        uint64_t best = UINT64_MAX;
        for (int i = 0; i < 3; ++i) {
            const uint64_t t0 = SDL_GetTicksNS();
            if (viaWrite) {
                if (pwrite(fd_, zero.data(), len, static_cast<off_t>(off)) != static_cast<ssize_t>(len)) return UINT64_MAX;
            } else {
                std::memset(map_ + off, 0, len);
            }
            best = std::min(best, SDL_GetTicksNS() - t0);
        }
        return best;
    };
    const uint64_t mapNs = time(false), writeNs = time(true);
    useWrite_ = writeNs < mapNs * 2 / 3;
    if (const char* e = std::getenv("PL_FB_WRITE")) useWrite_ = e[0] == '1' && writeNs != UINT64_MAX;
    auto mbps = [&](uint64_t ns) { return ns == UINT64_MAX || ns == 0 ? 0.0 : len / 1e6 / (ns / 1e9); };
    SDL_Log("Screen speed: mapped %.0f MB/s, write() %.0f MB/s, using %s", mbps(mapNs), mbps(writeNs),
            useWrite_ ? "write()" : "the mapping");
}

void FbDisplay::put(size_t offset, const void* src, size_t len) {
    bytes_ += len;
    if (useWrite_ && pwrite(fd_, src, len, static_cast<off_t>(offset)) == static_cast<ssize_t>(len)) return;
    std::memcpy(map_ + offset, src, len);
}

void FbDisplay::takeStats(uint64_t* copyNs, uint64_t* flipNs, uint64_t* frames, uint64_t* bytes) {
    *copyNs = copyNs_;
    *flipNs = flipNs_;
    *frames = frames_;
    *bytes = bytes_;
    copyNs_ = flipNs_ = frames_ = bytes_ = 0;
}

void FbDisplay::flip(int target) {
    if (pages_ <= 1) return;
    fb_var_screeninfo v{};
    if (ioctl(fd_, FBIOGET_VSCREENINFO, &v) == 0) {
        v.yoffset = static_cast<uint32_t>(target * yres_);
        if (ioctl(fd_, FBIOPAN_DISPLAY, &v) == 0) page_ = target;
        else pages_ = 1;  // no page flipping here: draw straight to the visible page
    }
}

bool FbDisplay::blitGame(const uint32_t* pixels, int w, int h, int filter) {
    if (!map_ || rotate_ || w <= 0 || h <= 0) return false;
    if (filter != 0 && !gl_.isOpen()) return false;
    const int scale = std::min(xres_ / w, yres_ / h);
    if (scale < 1) return false;
    const int ox = (xres_ - w * scale) / 2, oy = (yres_ - h * scale) / 2;
    const int t = target();
    uint8_t* page = map_ + static_cast<size_t>(t) * yres_ * stride_;
    const uint64_t t0 = SDL_GetTicksNS();
    if (gl_.isOpen()) {
        gl_.drawGame(pixels, w, h, filter);
        copyNs_ += SDL_GetTicksNS() - t0;
        bytes_ += static_cast<size_t>(w) * h * 4;
        ++frames_;
        return true;
    }
    bool all = pages_ > 1;  // with two pages each one is a frame behind: redraw everything
    if (w != lastW_ || h != lastH_) {
        lastW_ = w;
        lastH_ = h;
        clearPages_ = pages_;
        prev_.assign(static_cast<size_t>(w) * h, 0);
        all = true;
    }
    if (clearPages_ > 0) {  // black borders, once per page
        std::memset(page, 0, static_cast<size_t>(stride_) * yres_);
        --clearPages_;
    }
    const size_t rowPx = static_cast<size_t>(w) * scale;
    if (rowCap_ < rowPx) {
        delete[] row_;
        row_ = new uint32_t[rowPx];
        rowCap_ = rowPx;
    }
    const bool plain32 = bpp_ == 32 && rOff_ == 16 && gOff_ == 8 && bOff_ == 0;
    const int bytesPx = bpp_ / 8;
    for (int y = 0; y < h; ++y) {
        const uint32_t* s = pixels + static_cast<size_t>(y) * w;
        uint32_t* old = prev_.data() + static_cast<size_t>(y) * w;
        if (!all && std::memcmp(old, s, static_cast<size_t>(w) * 4) == 0) continue;  // unchanged
        std::memcpy(old, s, static_cast<size_t>(w) * 4);
        // One scaled row, in the screen's format...
        if (bpp_ == 32) {
            uint32_t* r = row_;
            for (int x = 0; x < w; ++x) {
                uint32_t p = s[x];
                uint32_t rgb = ((p & 0xFF) << 16) | (p & 0xFF00) | ((p >> 16) & 0xFF);
                if (!plain32) {
                    uint32_t R = (p & 0xFF), G = (p >> 8) & 0xFF, B = (p >> 16) & 0xFF;
                    rgb = ((R >> (8 - rLen_)) << rOff_) | ((G >> (8 - gLen_)) << gOff_) | ((B >> (8 - bLen_)) << bOff_);
                }
                for (int k = 0; k < scale; ++k) *r++ = rgb;
            }
        } else {
            uint16_t* r = reinterpret_cast<uint16_t*>(row_);
            for (int x = 0; x < w; ++x) {
                uint32_t p = s[x];
                uint32_t R = (p & 0xFF), G = (p >> 8) & 0xFF, B = (p >> 16) & 0xFF;
                uint16_t c = static_cast<uint16_t>(((R >> (8 - rLen_)) << rOff_) | ((G >> (8 - gLen_)) << gOff_) |
                                                   ((B >> (8 - bLen_)) << bOff_));
                for (int k = 0; k < scale; ++k) *r++ = c;
            }
        }
        // ...copied to `scale` screen rows.
        const size_t base = static_cast<size_t>(page - map_);
        for (int k = 0; k < scale; ++k)
            put(base + static_cast<size_t>(oy + y * scale + k) * stride_ + static_cast<size_t>(ox) * bytesPx, row_,
                rowPx * bytesPx);
    }
    const uint64_t t1 = SDL_GetTicksNS();
    flip(t);
    copyNs_ += t1 - t0;
    flipNs_ += SDL_GetTicksNS() - t1;
    ++frames_;
    return true;
}

void FbDisplay::close() {
    gl_.close();
    delete[] row_;
    row_ = nullptr;
    rowCap_ = 0;
    if (surface_) SDL_DestroySurface(surface_);
    surface_ = nullptr;
    if (map_) munmap(map_, mapSize_);
    map_ = nullptr;
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
}

void FbDisplay::clear() {
    gl_.close();  // hand the screen back before blanking it
    if (!map_) return;
    std::memset(map_, 0, mapSize_);
}

void FbDisplay::present() {
    if (!map_ || !surface_) return;
    const int target = this->target();
    uint8_t* dst = map_ + static_cast<size_t>(target) * yres_ * stride_;
    const uint8_t* src = static_cast<const uint8_t*>(surface_->pixels);
    lastW_ = 0;  // the fast path must redraw its borders next time
    const uint64_t t0 = SDL_GetTicksNS();
    if (gl_.isOpen()) {
        gl_.drawScreen(surface_->pixels, surface_->w, surface_->h, surface_->pitch);
        copyNs_ += SDL_GetTicksNS() - t0;
        bytes_ += static_cast<size_t>(surface_->pitch) * surface_->h;
        ++frames_;
        return;
    }
    const int sp = surface_->pitch;
    const bool plain32 = bpp_ == 32 && rOff_ == 16 && gOff_ == 8 && bOff_ == 0;

    auto convert = [&](uint32_t px) -> uint32_t {
        uint32_t r = (px >> 16) & 0xFF, g = (px >> 8) & 0xFF, b = px & 0xFF;
        return ((r >> (8 - rLen_)) << rOff_) | ((g >> (8 - gLen_)) << gOff_) | ((b >> (8 - bLen_)) << bOff_);
    };

    if (!rotate_) {
        for (int y = 0; y < yres_; ++y) {
            const uint32_t* s = reinterpret_cast<const uint32_t*>(src + y * sp);
            uint8_t* d = dst + static_cast<size_t>(y) * stride_;
            if (plain32) {
                put(static_cast<size_t>(d - map_), s, static_cast<size_t>(xres_) * 4);
            } else if (bpp_ == 32) {
                uint32_t* d32 = reinterpret_cast<uint32_t*>(d);
                for (int x = 0; x < xres_; ++x) d32[x] = convert(s[x]);
            } else {
                uint16_t* d16 = reinterpret_cast<uint16_t*>(d);
                for (int x = 0; x < xres_; ++x) d16[x] = static_cast<uint16_t>(convert(s[x]));
            }
        }
    } else {
        // Screen pixel (x, y) shows picture pixel (y, H-1-x): picture turned 90 degrees.
        const int ph = surface_->h;
        for (int y = 0; y < yres_; ++y) {
            uint8_t* d = dst + static_cast<size_t>(y) * stride_;
            for (int x = 0; x < xres_; ++x) {
                uint32_t px = reinterpret_cast<const uint32_t*>(src + (ph - 1 - x) * sp)[y];
                if (bpp_ == 32) reinterpret_cast<uint32_t*>(d)[x] = plain32 ? px : convert(px);
                else reinterpret_cast<uint16_t*>(d)[x] = static_cast<uint16_t>(convert(px));
            }
        }
    }
    const uint64_t t1 = SDL_GetTicksNS();
    flip(target);
    copyNs_ += t1 - t0;
    flipNs_ += SDL_GetTicksNS() - t1;
    ++frames_;
}

}  // namespace pl

#else
namespace pl {
FbDisplay::~FbDisplay() {}
bool FbDisplay::open(const char*, std::string* error) {
    if (error) *error = "no framebuffer on this system";
    return false;
}
void FbDisplay::close() {}
void FbDisplay::clear() {}
void FbDisplay::present() {}
bool FbDisplay::blitGame(const uint32_t*, int, int, int) { return false; }
void FbDisplay::takeStats(uint64_t* a, uint64_t* b, uint64_t* c, uint64_t* d) { *a = *b = *c = *d = 0; }
}  // namespace pl
#endif
