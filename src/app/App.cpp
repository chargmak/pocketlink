#include "app/App.h"

#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <sstream>
#include <thread>
#if defined(__linux__) && !defined(__ANDROID__)
#include <unistd.h>
#endif

#include "net/Http.h"
#if defined(SDL_PLATFORM_IOS)
#include "app/IosBridge.h"
#endif
#include "net/WebSocket.h"

namespace pl {

namespace {
constexpr size_t kMaxRecent = 10;
constexpr uint64_t kNs = 1'000'000'000ull;

const SDL_DialogFileFilter kRomFilters[] = {
    {"Game Boy / Color / Advance ROMs", "gb;gbc;gba;sgb;agb;cgb;bin"},
    {"All files", "*"},
};
}  // namespace

namespace {
// Everything SDL_Log writes also goes to a log file in the app's folder (this
// run; the run before is kept too), so a problem can be sent with Help > Send
// log. The Brick's launch script already sends everything else (stderr) to
// log.txt, so the app keeps its own app-log.txt there.
#if defined(PL_BRICK)
constexpr const char* kLogName = "app-log";
#else
constexpr const char* kLogName = "log";
#endif
std::FILE* gLogFile = nullptr;
SDL_LogOutputFunction gDefaultLog = nullptr;
void* gDefaultLogData = nullptr;
void SDLCALL logToFile(void*, int category, SDL_LogPriority priority, const char* message) {
#if defined(PL_BRICK)
    // Write each line through at once: the player may switch the Brick off
    // instead of quitting, and the text would otherwise never reach the card.
    (void)category, (void)priority;
    std::fprintf(stderr, "%s\n", message);
    std::fflush(stderr);
#else
    if (gDefaultLog) gDefaultLog(gDefaultLogData, category, priority, message);
#endif
    if (gLogFile) {
        std::fprintf(gLogFile, "%s\n", message);
        std::fflush(gLogFile);
#if defined(PL_BRICK)
        fdatasync(fileno(gLogFile));
#endif
    }
}
}  // namespace


bool App::init(int argc, char** argv) {
#if defined(PL_BRICK)
    // Players switch the Brick off instead of quitting; anything still only
    // in memory then never reaches the SD card (and FAT can get damaged).
    // Push saves and settings to the card every few seconds, off the game thread.
    std::thread([] {
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(3));
            ::sync();
        }
    }).detach();
#endif
    SDL_SetAppMetadata("PocketLink", updater::currentVersion(), "app.pocketlink");
#if defined(PL_BRICK)
    // No window system: SDL draws into memory, we copy it to the screen.
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    handheld_ = true;
#endif
    if (SDL_getenv("PL_DEBUG_HANDHELD")) handheld_ = true;  // preview the Brick UI on a PC
    if (handheld_) {
        mobile_ = true;
        showMenu_ = false;
    }
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        SDL_Log("SDL_Init failed: %s", SDL_GetError());
        return false;
    }
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) SDL_Log("No sound: %s", SDL_GetError());  // play on without it
#if defined(SDL_PLATFORM_ANDROID) || defined(SDL_PLATFORM_IOS)
    mobile_ = true;
    showMenu_ = false;
#endif
    if (SDL_getenv("PL_DEBUG_MOBILE")) {  // preview the phone UI on a PC (screenshots/tests)
        mobile_ = true;
        showMenu_ = false;
    }
    paths_ = AppPaths::create();
    if (!gLogFile) {
        // Keep the last run's log too: players often restart before sending it.
        const std::string base = paths_.data + kLogName;
        SDL_RenamePath((base + ".txt").c_str(), (base + "-previous.txt").c_str());
        gLogFile = std::fopen((base + ".txt").c_str(), "w");
        SDL_GetLogOutputFunction(&gDefaultLog, &gDefaultLogData);
        SDL_SetLogOutputFunction(logToFile, nullptr);
        SDL_Log("PocketLink %s on %s", updater::currentVersion(), SDL_GetPlatform());
    }
    net::initPlatform();
    net::initWebSocketPlatform();
    sync_ = std::make_unique<SaveSync>(paths_.data + "sync.json");
    if (sync_->deviceName().empty()) {
        std::string def = SDL_GetPlatform();
        if (def == "Windows") def = "Windows PC";
#if defined(PL_BRICK)
        def = "TrimUI Brick";
#endif
        sync_->setDeviceName(def);
    }
    SDL_strlcpy(serverBuf_, sync_->paired() ? sync_->server().c_str() : PL_SERVER_URL, sizeof(serverBuf_));
    SDL_strlcpy(deviceBuf_, sync_->deviceName().c_str(), sizeof(deviceBuf_));
    pendingLock_ = SDL_CreateMutex();
    loadSettings();
    updater::cleanupAfterUpdate();
    if (updater::currentBuild() > 0 && *updater::platformKey()) startUpdateCheck(false);

    SDL_WindowFlags wflags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (mobile_ && !handheld_) wflags |= SDL_WINDOW_FULLSCREEN;
    int winW = 240 * scale_, winH = 160 * scale_ + 20;
#if defined(PL_BRICK)
    std::string fbError;
    if (!fb_.open(SDL_getenv("PL_FB") ? SDL_getenv("PL_FB") : "/dev/fb0", &fbError)) {
        SDL_Log("Screen: %s", fbError.c_str());
        return false;
    }
    winW = fb_.width();
    winH = fb_.height();
#else
    if (handheld_) winW = 1024, winH = 768;
#endif
    window_ = SDL_CreateWindow("PocketLink", winW, winH, handheld_ ? 0 : wflags);
    if (!window_) {
        SDL_Log("SDL_CreateWindow failed: %s", SDL_GetError());
        return false;
    }
#if defined(PL_BRICK)
    renderer_ = SDL_CreateSoftwareRenderer(fb_.surface());
#else
    renderer_ = SDL_CreateRenderer(window_, nullptr);
#endif
    if (!renderer_) {
        SDL_Log("SDL_CreateRenderer failed: %s", SDL_GetError());
        return false;
    }
    SDL_SetRenderVSync(renderer_, 0);  // we pace to the console's refresh rate ourselves

    SDL_AudioSpec spec{SDL_AUDIO_S16, 2, audioRate_};
    audio_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (audio_) {
        SDL_ResumeAudioStreamDevice(audio_);
    } else {
        SDL_Log("No audio: %s", SDL_GetError());
    }
    core_.setAudioRate(audioRate_);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::StyleColorsDark();
    // Scale the UI for high-DPI screens; phones get bigger touch targets.
    float uiScale = SDL_GetWindowDisplayScale(window_);
    if (mobile_) uiScale = std::max(uiScale, 2.0f) * 1.2f;
    if (handheld_) uiScale = 2.2f;  // Brick: 1024x768 on a 3.2" screen, read at arm's length
    if (uiScale > 1.01f) {
        ImGui::GetStyle().ScaleAllSizes(uiScale);
        ImGui::GetIO().FontGlobalScale = uiScale;
    }
    touch_.setVisible((mobile_ && !handheld_) || SDL_getenv("PL_DEBUG_TOUCH"));
    if (mobile_) ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;  // menus with a controller
    if (handheld_) {
        // Nintendo layout: the right button (A) confirms, the bottom one (B) goes back.
        ImGui::GetIO().ConfigNavSwapGamepadButtons = true;
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
        ImGui::GetIO().MouseDrawCursor = false;
    }
    refreshLibrary();
    ImGui_ImplSDL3_InitForSDLRenderer(window_, renderer_);
    ImGui_ImplSDLRenderer3_Init(renderer_);
    // Controller buttons reach the menus as events (see handleEvent), not by
    // reading the buttons once a frame: a quick tap between two frames still counts.
    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_Manual, nullptr, 0);

    if (argc > 1) openRom(argv[1]);
    if (const char* imp = SDL_getenv("PL_DEBUG_IMPORT")) importSave(imp);
    if (const char* page = SDL_getenv("PL_DEBUG_PAGE")) {  // e.g. menu, sync, display, help
        std::string p = page;
        showMenu_ = p == "menu";
        showSync_ = p == "sync";
        showDisplay_ = p == "display";
        showCheats_ = p == "cheats";
        showAbout_ = p == "help";
        if (p.rfind("link", 0) == 0) openLinkPage();
        if (p == "keyboard" || p == "keyboard-name") {  // handheld on-screen keyboard, over the Link page
            openLinkPage();
            osk_.open = true;
            osk_.buf = p == "keyboard" ? linkCode_ : playerName_;
            osk_.size = p == "keyboard" ? sizeof(linkCode_) : sizeof(playerName_);
            osk_.label = p == "keyboard" ? "Code from the host" : "Your name";
            osk_.kind.upperOnly = p == "keyboard";
            osk_.shift = p == "keyboard" || !playerName_[0];
            osk_.focusFirst = true;
        }
        if (p == "link-host") linkStart(LinkHow::HostOnline);
        if (p == "link-host-wifi") linkStart(LinkHow::HostWifi);
        if (p == "link-join" && SDL_getenv("PL_DEBUG_CODE")) {
            SDL_strlcpy(linkCode_, SDL_getenv("PL_DEBUG_CODE"), sizeof(linkCode_));
            linkStart(LinkHow::Join);
        }
    }
    if (const char* sz = SDL_getenv("PL_DEBUG_SIZE")) {
        int w = 0, h = 0;
        if (SDL_sscanf(sz, "%dx%d", &w, &h) == 2) SDL_SetWindowSize(window_, w, h);
    }
    return true;
}

void App::shutdown() {
    if (linkPlaying()) writeLinkSave(true);
    link_.leave();
    if (core_.loaded()) core_.saveState(0);  // "resume" point for next time
    pushNow();
    core_.unload();
    saveSettings();
    fb_.gpu().releaseUiTextures();  // before the CPU renderer frees "its" textures
    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    if (audio_) SDL_DestroyAudioStream(audio_);
    if (screen_) SDL_DestroyTexture(screen_);
    if (renderer_) SDL_DestroyRenderer(renderer_);
    if (window_) SDL_DestroyWindow(window_);
    fb_.clear();  // leave a black screen for the launcher to draw on
    fb_.close();
    SDL_DestroyMutex(pendingLock_);
    SDL_Quit();
}

void App::requestImportSave(const std::string& path) {
    SDL_LockMutex(pendingLock_);
    pendingImport_ = path;
    SDL_UnlockMutex(pendingLock_);
}

void App::requestOpen(const std::string& path) {
    SDL_LockMutex(pendingLock_);
    pendingOpen_ = path;
    SDL_UnlockMutex(pendingLock_);
}

// Tests: PL_DEBUG_PAD="right,right,down,a" presses controller buttons, one
// every few frames, as if someone held a controller (handheld menus, keyboard).
void App::debugPad() {
    static const char* list = SDL_getenv("PL_DEBUG_PAD");
    static int loop = 0;
    static size_t pos = 0;
    static int held = -1;
    if (!list) return;
    ++loop;
    auto push = [](int button, bool down) {
        SDL_Event ev{};
        ev.type = down ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP;
        ev.gbutton.button = static_cast<Uint8>(button);
        ev.gbutton.down = down;
        SDL_PushEvent(&ev);
    };
    if (held >= 0 && loop % 8 == 3) {
        push(held, false);
        held = -1;
    }
    if (loop < 20 || loop % 8 != 0 || !list[pos]) return;
    std::string name;
    while (list[pos] && list[pos] != ',') name += list[pos++];
    if (list[pos] == ',') ++pos;
    // Handheld names: a = right face button, b = bottom (Nintendo layout, like the Brick).
    static const std::pair<const char*, int> names[] = {
        {"up", SDL_GAMEPAD_BUTTON_DPAD_UP},     {"down", SDL_GAMEPAD_BUTTON_DPAD_DOWN},
        {"left", SDL_GAMEPAD_BUTTON_DPAD_LEFT}, {"right", SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
        {"a", SDL_GAMEPAD_BUTTON_EAST},         {"b", SDL_GAMEPAD_BUTTON_SOUTH},
        {"start", SDL_GAMEPAD_BUTTON_START}};
    for (const auto& [n, b] : names)
        if (name == n) {
            push(b, true);
            held = b;
        }
}

void App::run() {
    nextFrameNs_ = SDL_GetTicksNS();
    while (running_) {
        SDL_Event e;
        debugPad();
        while (SDL_PollEvent(&e)) handleEvent(e);

        std::string pending;
        SDL_LockMutex(pendingLock_);
        pending.swap(pendingOpen_);
        std::string importPath;
        importPath.swap(pendingImport_);
        SDL_UnlockMutex(pendingLock_);
        if (!pending.empty()) openRom(pending);
        if (!importPath.empty()) importSave(importPath);

        pollLink();
        const uint64_t t0 = SDL_GetTicksNS();
        stepEmulation();
        const uint64_t t1 = SDL_GetTicksNS();
        pollSync();
        pollUpdates();
        render();
        runLinkTicks();  // if render didn't (no picture this time)
        const uint64_t t2 = SDL_GetTicksNS();
        perf(t1 - t0 + linkTickNs_, t2 - t1);
        linkTickNs_ = 0;

        // Sleep until the next emulated frame is due.
        uint64_t now = SDL_GetTicksNS();
        if (linkPlaying() || (core_.loaded() && !paused_)) {
            if (nextFrameNs_ > now) SDL_DelayPrecise(nextFrameNs_ - now);
        } else if (linkBusy()) {
            SDL_Delay(5);  // keep the network moving
        } else {
            SDL_Delay(16);
        }
    }
}

// Handhelds: write how long emulation and drawing take to the log every 10 s,
// so a slow device can be diagnosed from log.txt.
void App::perf(uint64_t emuNs, uint64_t drawNs) {
    if (!handheld_ && !SDL_getenv("PL_DEBUG_PERF")) return;
    perfEmu_ += emuNs;
    perfDraw_ += drawNs;
    perfMaxDraw_ = std::max(perfMaxDraw_, drawNs);
    ++perfLoops_;
    const uint64_t now = SDL_GetTicksNS();
    if (!perfSince_) perfSince_ = now;
    if (now - perfSince_ < 10 * kNs) return;
    const uint32_t frame = linkPlaying() ? link_.engine().frame(link_.localPlayer()) : core_.frameCount();
    SDL_Log("perf: %llu loops, emulation %.1f ms, drawing %.1f ms (max %.1f), %.1f game fps",
            (unsigned long long) perfLoops_, perfEmu_ / 1e6 / perfLoops_, perfDraw_ / 1e6 / perfLoops_,
            perfMaxDraw_ / 1e6, (frame >= perfFrame_ ? frame - perfFrame_ : frame) * 1e9 / double(now - perfSince_));
#if defined(PL_BRICK)
    uint64_t copyNs = 0, flipNs = 0, frames = 0, bytes = 0;
    fb_.takeStats(&copyNs, &flipNs, &frames, &bytes);
    if (frames)
        SDL_Log("screen: %llu frames (%llu game only), copy %.1f ms, flip %.1f ms, %.0f KB per frame%s%s%s%s%s",
                (unsigned long long) frames, (unsigned long long) perfDirect_, copyNs / 1e6 / frames,
                flipNs / 1e6 / frames, bytes / 1024.0 / frames, showMenu_ ? ", menu" : "",
                anyPageOpen() ? ", page" : "", filter_ ? ", filter" : "", conflict_ ? ", conflict" : "", osk_.open ? ", keyboard" : "");
    perfDirect_ = 0;
#endif
    perfFrame_ = frame;
    perfEmu_ = perfDraw_ = perfMaxDraw_ = perfLoops_ = 0;
    perfSince_ = now;
}

void App::handleEvent(const SDL_Event& e) {
    ImGui_ImplSDL3_ProcessEvent(&e);
    if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
        static const ImGuiKey keys[] = {
            ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceRight, ImGuiKey_GamepadFaceLeft, ImGuiKey_GamepadFaceUp,
            ImGuiKey_GamepadBack,     ImGuiKey_None,             ImGuiKey_GamepadStart,    ImGuiKey_GamepadL3,
            ImGuiKey_GamepadR3,       ImGuiKey_GamepadL1,        ImGuiKey_GamepadR1,       ImGuiKey_GamepadDpadUp,
            ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadDpadLeft,  ImGuiKey_GamepadDpadRight};  // SDL_GamepadButton order
        if (e.gbutton.button < sizeof(keys) / sizeof(keys[0]) && keys[e.gbutton.button] != ImGuiKey_None)
            ImGui::GetIO().AddKeyEvent(keys[e.gbutton.button], e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN);
    } else if (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
        ImGuiIO& io = ImGui::GetIO();
        const float v = e.gaxis.value / 32767.0f;
        auto stick = [&](ImGuiKey neg, ImGuiKey pos) {
            io.AddKeyAnalogEvent(neg, v < -0.25f, v < -0.25f ? -v : 0.0f);
            io.AddKeyAnalogEvent(pos, v > 0.25f, v > 0.25f ? v : 0.0f);
        };
        switch (e.gaxis.axis) {
        case SDL_GAMEPAD_AXIS_LEFTX: stick(ImGuiKey_GamepadLStickLeft, ImGuiKey_GamepadLStickRight); break;
        case SDL_GAMEPAD_AXIS_LEFTY: stick(ImGuiKey_GamepadLStickUp, ImGuiKey_GamepadLStickDown); break;
        case SDL_GAMEPAD_AXIS_LEFT_TRIGGER: io.AddKeyAnalogEvent(ImGuiKey_GamepadL2, v > 0.3f, v > 0 ? v : 0); break;
        case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: io.AddKeyAnalogEvent(ImGuiKey_GamepadR2, v > 0.3f, v > 0 ? v : 0); break;
        default: break;
        }
    }
    input_.handleEvent(e);
    if (hasScreen() && !ImGui::GetIO().WantCaptureMouse) {
        int w, h;
        SDL_GetWindowSize(window_, &w, &h);
        switch (touch_.handleEvent(e, float(w), float(h))) {
        case TouchControls::ActMenu: showMenu_ = !showMenu_; break;
        case TouchControls::ActFastForward:
            if (!linkPlaying()) fastForward_ = !fastForward_;
            break;
        default: break;
        }
    } else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        touch_.setVisible(false);
    }
    if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && e.gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE) {
        if (osk_.open) osk_.open = false;
        else if (!(mobile_ && closeTopPage()) && hasScreen()) showMenu_ = !showMenu_;
    }
    // Handhelds: B goes back a page, or from the game menu back to the game.
    if (handheld_ && !osk_.open && e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
        e.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH && !(hasScreen() && !showMenu_ && !anyPageOpen())) {
        if (!closeTopPage() && hasScreen() && showMenu_) showMenu_ = false;
    }
    switch (e.type) {
    case SDL_EVENT_WILL_ENTER_BACKGROUND:
        onBackground();
        break;
    case SDL_EVENT_DID_ENTER_FOREGROUND:
        onForeground();
        break;
    case SDL_EVENT_QUIT:
        running_ = false;
        break;
    case SDL_EVENT_DROP_FILE:
        if (e.drop.data) openRom(e.drop.data);
        break;
    case SDL_EVENT_KEY_DOWN:
        if (!ImGui::GetIO().WantCaptureKeyboard) handleHotkey(e.key);
        if (e.key.scancode == SDL_SCANCODE_TAB) holdFast_ = true;
        if (e.key.scancode == SDL_SCANCODE_GRAVE && !ImGui::GetIO().WantCaptureKeyboard) holdRewind_ = true;
        break;
    case SDL_EVENT_KEY_UP:
        if (e.key.scancode == SDL_SCANCODE_TAB) holdFast_ = false;
        if (e.key.scancode == SDL_SCANCODE_GRAVE) holdRewind_ = false;
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        if (e.gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_STICK) fastForward_ = !fastForward_;
        if (e.gbutton.button == SDL_GAMEPAD_BUTTON_LEFT_STICK) holdRewind_ = true;
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
        if (e.gbutton.button == SDL_GAMEPAD_BUTTON_LEFT_STICK) holdRewind_ = false;
        break;
    default:
        break;
    }
}

void App::handleHotkey(const SDL_KeyboardEvent& k) {
    if (k.repeat) return;
    if (linkPlaying() && k.scancode != SDL_SCANCODE_ESCAPE && k.scancode != SDL_SCANCODE_AC_BACK &&
        k.scancode != SDL_SCANCODE_F11)
        return;  // no states, pausing or resets while linked: everyone plays in step
    const bool shift = (k.mod & SDL_KMOD_SHIFT) != 0;
    const bool ctrl = (k.mod & SDL_KMOD_CTRL) != 0;
    switch (k.scancode) {
    case SDL_SCANCODE_ESCAPE:
    case SDL_SCANCODE_AC_BACK:
        if (mobile_) {
            // Back closes the open page first, then toggles the game menu.
            if (!closeTopPage() && hasScreen()) showMenu_ = !showMenu_;
        } else {
            showMenu_ = !showMenu_;
        }
        break;
    case SDL_SCANCODE_F11: toggleFullscreen(); break;
    case SDL_SCANCODE_P: if (ctrl) paused_ = !paused_; break;
    case SDL_SCANCODE_R: if (ctrl) { core_.reset(); toast("Reset"); } break;
    case SDL_SCANCODE_O: if (ctrl) showOpenDialog(); break;
    case SDL_SCANCODE_F5: saveState(); break;
    case SDL_SCANCODE_F8: loadState(); break;
    default:
        if (k.scancode >= SDL_SCANCODE_1 && k.scancode <= SDL_SCANCODE_9 && (shift || ctrl)) {
            // Shift+N selects slot N. Ctrl+N is reserved for later.
            stateSlot_ = 1 + (k.scancode - SDL_SCANCODE_1);
            toast("State slot " + std::to_string(stateSlot_));
        }
        break;
    }
}

void App::saveState() {
    if (core_.saveState(stateSlot_)) toast("Saved state " + std::to_string(stateSlot_));
    else toast("Could not save state");
}

void App::loadState() {
    if (core_.loadState(stateSlot_)) toast("Loaded state " + std::to_string(stateSlot_));
    else toast("State " + std::to_string(stateSlot_) + " is empty");
}

void App::toggleFullscreen() {
    if (mobile_) return;
    bool fs = (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) != 0;
    SDL_SetWindowFullscreen(window_, !fs);
}

void App::openRom(const std::string& requested) {
    std::string path = requested;
#if defined(SDL_PLATFORM_IOS)
    // The Files picker hands us a temporary copy: keep the game in our ROM folder.
    const bool picked = path.rfind(paths_.roms, 0) != 0 && path.find("/tmp/") != std::string::npos;
#else
    const bool picked = path.rfind("content://", 0) == 0;  // Android file picker result
#endif
    if (picked) {
        path = importRom(requested);
        if (path.empty()) return;
    }
    pushNow();  // the game we are leaving
    CorePaths cp = corePaths();

    std::string err;
    if (!core_.load(path, cp, &err)) {
        toast("Can't open " + fileName(path) + ": " + err);
        return;
    }
    core_.setAudioRate(audioRate_);
    if (audio_) SDL_ClearAudioStream(audio_);
    paused_ = false;
    nextFrameNs_ = SDL_GetTicksNS();

    recent_.erase(std::remove(recent_.begin(), recent_.end(), path), recent_.end());
    recent_.push_front(path);
    while (recent_.size() > kMaxRecent) recent_.pop_back();
    saveSettings();

    std::string title = core_.title().empty() ? fileName(path) : core_.title();
    cloudName_ = SaveSync::cloudName(title, core_.romCrc32());
    conflict_ = false;
    syncOnLoad();
    SDL_SetWindowTitle(window_, ("PocketLink - " + title).c_str());
    toast(std::string(systemName(core_.system())) + ": " + title);
    if (!core_.importedSaveFrom().empty()) {
        toast("Using your save from " + displayName(core_.importedSaveFrom()));
        SDL_Log("save copied in from %s", core_.importedSaveFrom().c_str());
    }
    refreshLibrary();
    resizeWindowToScale();
}

void App::stepEmulation() {
    if (linkPlaying()) {
        stepLink();
        return;
    }
    if (!core_.loaded() || paused_ || conflict_) return;
    if (mobile_ && showMenu_) {  // the phone menu covers the game: hold it still
        nextFrameNs_ = SDL_GetTicksNS();
        return;
    }
    uint64_t now = SDL_GetTicksNS();
    const uint64_t frameNs = static_cast<uint64_t>(kNs / core_.fps());
    const bool fast = fastForward_ || holdFast_ || (handheld_ && input_.rightTrigger());

    if (now < nextFrameNs_) return;
    // If we fell far behind (window drag, breakpoint), don't try to catch up.
    if (now - nextFrameNs_ > frameNs * 4) nextFrameNs_ = now;

    if ((holdRewind_ || touch_.rewinding() || (handheld_ && input_.leftTrigger())) && core_.rewindEnabled()) {
        core_.rewindStep();
        if (audio_) SDL_ClearAudioStream(audio_);
        nextFrameNs_ += frameNs;
        return;
    }
    const int frames = fast ? fastSpeed_ : 1;
    core_.setKeys(input_.keys() | touch_.keys());
    for (int i = 0; i < frames; ++i) {
        core_.runFrame();
        pushAudio();
    }
    nextFrameNs_ += frameNs;
}

void App::pushAudio() {
    int16_t buf[4096 * 2];
    size_t n = core_.readAudio(buf, 4096);
    if (!audio_ || n == 0) return;
    // Keep latency low: if more than ~100 ms is queued (fast-forward, clock
    // drift) drop this chunk instead of letting the queue grow.
    const int maxQueued = audioRate_ / 10 * 4;
    if (SDL_GetAudioStreamQueued(audio_) > maxQueued) return;
    SDL_PutAudioStreamData(audio_, buf, static_cast<int>(n * 4));
}

void App::render() {
    const bool linked = linkPlaying();
    // Linked: the next frames run on another thread while this picture is put
    // on the screen, so draw from a copy of it.
    const uint32_t* linkPx = nullptr;
    if (linked) {
        const int lp = link_.localPlayer();
        linkFront_.assign(link_.engine().pixels(lp), link_.engine().pixels(lp) + 256 * 224);
        linkPx = linkFront_.data();
    }
    // Runs the waiting linked frames alongside `present` (which must not touch
    // link_ or the engine).
    auto presentWithTicks = [&](auto&& present) {
        if (!linked || !linkPendingTicks_) return present();
        std::thread worker([this] { runLinkTicks(); });
        auto r = present();
        worker.join();
        return r;
    };
#if defined(PL_BRICK)
    // Just playing, nothing drawn over the game: put the picture straight on
    // the screen. Much cheaper than the full renderer on the Brick's CPU,
    // which keeps every frame on time (and the controls feeling immediate).
    {
        const bool linkNote = linked && (link_.desynced() || (linkWaitSinceNs_ && SDL_GetTicksNS() - linkWaitSinceNs_ > kNs / 2));
        const bool toastUp = !toast_.empty() && SDL_GetTicksNS() < toastUntil_;
        if (hasScreen() && !showMenu_ && !anyPageOpen() && !osk_.open && !conflict_ && (filter_ == 0 || fb_.usingGpu()) && !toastUp &&
            !linkNote) {
            const int lp = link_.localPlayer();
            const int w = static_cast<int>(linked ? link_.engine().width(lp) : core_.width());
            const int h = static_cast<int>(linked ? link_.engine().height(lp) : core_.height());
            const uint32_t* px = linked ? linkPx : core_.pixels();
            if (presentWithTicks([&] { return fb_.blitGame(px, w, h, filter_); })) {
                ++perfDirect_;
                return;
            }
        }
    }
#endif
#if defined(PL_BRICK)
    const bool gpu = fb_.usingGpu();  // menus drawn by the GPU too, not the slow CPU renderer
#else
    const bool gpu = false;
#endif
    if (hasScreen() && gpu) {
        const int lp = link_.localPlayer();
        texW_ = linked ? link_.engine().width(lp) : core_.width();
        texH_ = linked ? link_.engine().height(lp) : core_.height();
    } else if (hasScreen()) {
        const int lp = link_.localPlayer();
        const unsigned w = linked ? link_.engine().width(lp) : core_.width();
        const unsigned h = linked ? link_.engine().height(lp) : core_.height();
        const uint32_t* pixels = linked ? linkPx : core_.pixels();
        if (!screen_ || texW_ != w || texH_ != h) {
            if (screen_) SDL_DestroyTexture(screen_);
            texW_ = w;
            texH_ = h;
            screen_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_XBGR8888,
                                        SDL_TEXTUREACCESS_STREAMING, texW_, texH_);
        }
        SDL_SetTextureScaleMode(screen_, filter_ == 1 ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
        SDL_UpdateTexture(screen_, nullptr, pixels, static_cast<int>(texW_ * 4));
    }

    ImGui_ImplSDLRenderer3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    if (SDL_HasGamepad() || SDL_getenv("PL_DEBUG_PAD")) ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_HasGamepad;  // buttons come as events
    ImGui::NewFrame();
    // Phones: keep the game, buttons and pages inside the safe area (clear of
    // the notch or camera cutout, the rounded corners and the home bar).
    SDL_Rect safe{0, 0, 0, 0};
    SDL_GetWindowSize(window_, &safe.w, &safe.h);
    SDL_Rect sa;
    if (mobile_ && !handheld_ && SDL_GetWindowSafeArea(window_, &sa) && sa.w > 0 && sa.h > 0) {
        safe = sa;
        ImGuiViewport* vp = ImGui::GetMainViewport();
        vp->WorkPos = ImVec2(vp->Pos.x + safe.x, vp->Pos.y + safe.y);
        vp->WorkSize = ImVec2(float(safe.w), float(safe.h));
    }
    if (hasScreen()) {
        float top = (showMenu_ && !mobile_) ? ImGui::GetFrameHeight() : 0.0f;
        touch_.setFastForwardShown(!linked);
        touch_.setRewindShown(!linked && core_.rewindEnabled());
        gameRect_ = touch_.layout(float(safe.w), float(safe.h), top, float(texW_), float(texH_));
        gameRect_.x += safe.x;
        gameRect_.y += safe.y;
        touch_.shift(float(safe.x), float(safe.y));
        touch_.draw(ImGui::GetBackgroundDrawList(), linked ? texW_ == 240 : core_.system() == System::GBA);
    }
    drawUi();
    ImGui::Render();

#if defined(PL_BRICK)
    if (gpu) {
        const uint32_t* px = nullptr;
        Rect g{0, 0, 0, 0};
        if (hasScreen()) {
            const int lp = link_.localPlayer();
            px = linked ? linkPx : core_.pixels();
            g = gameRect_;
            const float s = g.w / float(texW_);
            if (integerScale_ && s >= 1.0f) {
                const float si = std::floor(s);
                const float cx = g.x + g.w / 2, cy = g.y + g.h / 2;
                g = {std::floor(cx - texW_ * si / 2), std::floor(cy - texH_ * si / 2), texW_ * si, texH_ * si};
            }
        }
        presentWithTicks([&] {
            fb_.gpu().drawFrame(px, int(texW_), int(texH_), filter_, g.x, g.y, g.w, g.h, ImGui::GetDrawData());
            return true;
        });
        fb_.countGpuFrame();
        return;
    }
#endif

    SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
    SDL_RenderClear(renderer_);
    if (hasScreen() && screen_) {
        int pw, ph, ww, wh;
        SDL_GetCurrentRenderOutputSize(renderer_, &pw, &ph);
        SDL_GetWindowSize(window_, &ww, &wh);
        const float px = ww > 0 ? float(pw) / ww : 1.0f;  // points -> pixels
        Rect g = gameRect_;
        float s = g.w / float(texW_);
        if (integerScale_ && (!mobile_ || handheld_) && !touch_.visible() && s * px >= 1.0f) {
            float si = std::floor(s * px) / px;  // whole device pixels per console pixel
            float cx = g.x + g.w / 2, cy = g.y + g.h / 2;
            g = {cx - texW_ * si / 2, cy - texH_ * si / 2, texW_ * si, texH_ * si};
        }
        SDL_FRect dst{g.x * px, g.y * px, g.w * px, g.h * px};
        SDL_RenderTexture(renderer_, screen_, nullptr, &dst);
        // LCD grid: thin dark lines between the console's pixels, like a real screen.
        const float cell = dst.w / float(texW_);
        if (filter_ == 2 && cell >= 3.0f) {
            SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
            SDL_SetRenderDrawColor(renderer_, 0, 0, 0, cell >= 5.0f ? 90 : 60);
            const float lw = std::max(1.0f, std::floor(cell / 5.0f));
            for (unsigned x = 1; x < texW_; ++x) {
                SDL_FRect r{dst.x + x * cell - lw / 2, dst.y, lw, dst.h};
                SDL_RenderFillRect(renderer_, &r);
            }
            for (unsigned y = 1; y < texH_; ++y) {
                SDL_FRect r{dst.x, dst.y + y * cell - lw / 2, dst.w, lw};
                SDL_RenderFillRect(renderer_, &r);
            }
        }
    }
    presentWithTicks([&] {
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer_);
        debugScreenshot();
        SDL_RenderPresent(renderer_);
        fb_.present();
        return true;
    });
}

void App::drawUi() {
    // Keyboard shortcut hints only make sense on PC.
    auto key = [this](const char* k) -> const char* { return mobile_ ? nullptr : k; };
    if (!mobile_ && showMenu_ && ImGui::BeginMainMenuBar()) {
        if (ImGui::BeginMenu("File")) {
            if (ImGui::MenuItem("Open ROM...", key("Ctrl+O"))) showOpenDialog();
            if (ImGui::BeginMenu("Recent", !recent_.empty())) {
                for (const auto& r : recent_) {
                    if (ImGui::MenuItem(fileName(r).c_str())) requestOpen(r);
                }
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem("Import save file...", nullptr, false, core_.loaded())) showImportSaveDialog();
            if (ImGui::MenuItem("Save sync...")) showSync_ = true;
            // Phones: the app's folder isn't reachable by the user, and apps aren't quit from a menu.
            if (!mobile_) {
                if (ImGui::MenuItem("Open data folder")) {
                    SDL_OpenURL(("file:///" + paths_.data).c_str());
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Quit")) running_ = false;
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Emulation", core_.loaded())) {
            ImGui::MenuItem("Pause", key("Ctrl+P"), &paused_);
            if (ImGui::MenuItem("Reset", key("Ctrl+R"))) core_.reset();
            ImGui::MenuItem("Fast-forward", key("Tab (hold)"), &fastForward_);
            ImGui::SliderInt("FF speed", &fastSpeed_, 2, 10, "%dx");
            bool rw = core_.rewindEnabled();
            if (ImGui::MenuItem("Rewind", key("` (hold)"), &rw)) {
                core_.setRewindEnabled(rw);
                saveSettings();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Cheats...")) showCheats_ = true;
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("State", core_.loaded())) {
            if (ImGui::MenuItem("Save state", key("F5"))) saveState();
            if (ImGui::MenuItem("Load state", key("F8"))) loadState();
            if (ImGui::MenuItem("Resume last session")) {
                if (core_.loadState(0)) toast("Resumed");
                else toast("No saved session for this game");
            }
            ImGui::Separator();
            for (int i = 1; i <= 9; ++i) {
                std::string label = "Slot " + std::to_string(i);
                std::string sc = "Shift+" + std::to_string(i);
                if (ImGui::MenuItem(label.c_str(), key(sc.c_str()), stateSlot_ == i)) stateSlot_ = i;
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("View")) {
            if (!mobile_) {  // window size and pixel-exact scaling don't apply to phones
                for (int s = 1; s <= 6; ++s) {
                    std::string label = std::to_string(s) + "x";
                    if (ImGui::MenuItem(label.c_str(), nullptr, scale_ == s)) {
                        scale_ = s;
                        resizeWindowToScale();
                    }
                }
                ImGui::MenuItem("Integer scaling", nullptr, &integerScale_);
            }
            if (ImGui::BeginMenu("Screen filter")) {
                const char* names[] = {"Sharp pixels", "Smooth", "LCD grid"};
                for (int i = 0; i < 3; ++i) {
                    if (ImGui::MenuItem(names[i], nullptr, filter_ == i)) {
                        filter_ = i;
                        saveSettings();
                    }
                }
                ImGui::EndMenu();
            }
            bool border = core_.sgbBorder();
            if (ImGui::MenuItem("Super Game Boy border", nullptr, &border)) {
                core_.setSgbBorder(border);
                saveSettings();
            }
            if (!mobile_) {  // phones always run fullscreen
                bool fs = (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) != 0;
                if (ImGui::MenuItem("Fullscreen", "F11", fs)) toggleFullscreen();
                ImGui::MenuItem("Hide menu", "Esc", false, false);
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Link")) {
            if (linkPlaying()) {
                if (ImGui::MenuItem("Session info...")) showLink_ = true;
                if (ImGui::MenuItem("Leave link session")) {
                    linkEnded_.clear();
                    finishLink();
                }
            } else if (ImGui::MenuItem("Play online with friends...", nullptr, false, core_.loaded() || linkBusy())) {
                openLinkPage();
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Help")) {
            if (ImGui::MenuItem("Controls & about")) showAbout_ = true;
            if (ImGui::MenuItem("Check for updates", nullptr, false, *updater::platformKey() != 0))
                startUpdateCheck(true);
            ImGui::EndMenu();
        }
        if (update_ && ImGui::MenuItem("Update available!")) showUpdate_ = true;
        if (!syncStatus_.empty()) ImGui::TextDisabled("  %s", syncStatus_.c_str());
        if (linkPlaying()) ImGui::TextDisabled("  Linked (%s)", link_.code().c_str());
        else if (core_.loaded() && paused_) ImGui::TextDisabled("  Paused");
        else if (fastForward_ || holdFast_) ImGui::TextDisabled("  >> %dx", fastSpeed_);
        ImGui::EndMainMenuBar();
    }

    if (mobile_) {
        if (linkPlaying()) {
            if (showMenu_) drawLinkMenu();
        } else if (!core_.loaded()) {
            drawMobileHome();
        } else if (showMenu_) {
            drawMobileMenu();
        }
        drawDisplayOptions();
    } else if (!hasScreen()) {
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x / 2, vp->WorkPos.y + vp->WorkSize.y / 2),
                                ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::Begin("##welcome", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove);
        ImGui::Text("PocketLink");
        ImGui::TextDisabled("Game Boy / Color / Advance");
        ImGui::Spacing();
        if (ImGui::Button("Open ROM...")) showOpenDialog();
        if (!mobile_) ImGui::TextDisabled("or drop a ROM file on this window");
        if (!sync_->paired() && ImGui::Button("Set up save sync...")) showSync_ = true;
        if (update_ && ImGui::Button(("Update to " + update_->version + "...").c_str())) showUpdate_ = true;
        if (!library_.empty() || !recent_.empty()) {
            ImGui::Spacing();
            ImGui::SeparatorText("Your games");
            std::vector<std::string> shown;
            for (const auto& r : recent_) shown.push_back(r);
            for (const auto& l : library_)
                if (std::find(shown.begin(), shown.end(), l) == shown.end()) shown.push_back(l);
            for (const auto& r : shown) {
                if (ImGui::Selectable(fileName(r).c_str())) requestOpen(r);
            }
        }
        ImGui::End();
    }

    drawLinkPage();
    drawCheats();
    drawLinkStatus();
    drawSyncWindow();
    drawConflict();
    drawUpdateWindow();
    drawKeyboard();

    if (showAbout_ && beginPage(mobile_ ? "Help" : "Controls & about", &showAbout_)) {
        if (handheld_) {
            ImGui::TextWrapped("Buttons work like a Game Boy: A, B, Start, Select, L and R.");
            ImGui::TextWrapped("MENU opens the game menu. In menus, A chooses and B goes back.");
            ImGui::TextWrapped("Hold R2 to fast-forward. Hold L2 to rewind the last 30 seconds (turn Rewind "
                               "on in the game menu).");
            ImGui::TextWrapped("Games: put .gb, .gbc and .gba files in the Roms folder on the SD card. Saves "
                               "are kept in the PocketLink folder on the SD card.");
        } else if (mobile_) {
            ImGui::TextWrapped("Touch: the = button opens the game menu, >> turns fast-forward on or off, "
                               "and holding << rewinds the last 30 seconds.");
#if defined(SDL_PLATFORM_IOS)
            ImGui::TextWrapped("Files app: games and saves are in On My iPhone > PocketLink. Put games in the "
                               "roms folder there, or tap \"Add a game\".");
#else
            ImGui::TextWrapped("Back button: opens the game menu, or goes back a page.");
#endif
            ImGui::TextWrapped("Controller: buttons work by position like a Game Boy (right = A, bottom = B). "
                               "The Home button opens the game menu, and the controller can move around menus. "
                               "Hold the left stick down to rewind.");
        } else {
            ImGui::Text("Keyboard: arrows = D-pad, X = A, Z = B, A = L, S = R");
            ImGui::Text("          Enter = Start, Backspace = Select");
            ImGui::Text("Gamepad:  Nintendo layout by position, R3 toggles fast-forward, hold L3 to rewind");
            ImGui::Separator();
            ImGui::Text("Tab hold = fast-forward   ` hold = rewind   F5 / F8 = save / load state");
            ImGui::Text("Shift+1..9 = pick state slot   F11 = fullscreen   Esc = menu");
        }
        if (!mobile_) {
            ImGui::Separator();
            ImGui::TextWrapped("Saves: %s", paths_.saves.c_str());
            ImGui::TextWrapped("Optional BIOS files go in: %s (gba_bios.bin, gb_bios.bin, gbc_bios.bin)",
                               paths_.bios.c_str());
        }
        {
            ImGui::Separator();
            if (logSend_.valid()) {
                ImGui::TextUnformatted("Sending the log...");
            } else if (handheld_ ? ImGui::Button("Send log") : button("Send log")) {
                sendLog();
            }
            if (!logResult_.empty()) {
                ImGui::SameLine();
                ImGui::TextWrapped("%s", logResult_.c_str());
            }
        }
        ImGui::Separator();
        ImGui::TextDisabled("PocketLink %s", updater::currentVersion());
        if (core_.loaded()) ImGui::TextDisabled("Running as: %s", core_.modelName().c_str());
        ImGui::TextDisabled("Emulation core: mGBA (MPL-2.0) by endrift and contributors");
        ImGui::End();
    }

    if (!toast_.empty() && SDL_GetTicksNS() < toastUntil_) {
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        if (touch_.visible() || handheld_)  // bottom: Start/Select buttons or button hints
            ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x / 2, vp->WorkPos.y + 10),
                                    ImGuiCond_Always, ImVec2(0.5f, 0));
        else
            ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + 10, vp->WorkPos.y + vp->WorkSize.y - 10),
                                    ImGuiCond_Always, ImVec2(0, 1));
        ImGui::SetNextWindowBgAlpha(0.7f);
        ImGui::Begin("##toast", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                         ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing);
        ImGui::TextUnformatted(toast_.c_str());
        ImGui::End();
    }
}

void App::showOpenDialog() {
#if defined(SDL_PLATFORM_IOS)
    // iPhone: SDL has no file dialog there; use the Files picker.
    ios::pickFile([](void* userdata, const char* path) { static_cast<App*>(userdata)->requestOpen(path); }, this);
    return;
#endif
    std::string startDir;
    if (!recent_.empty()) {
        const std::string& r = recent_.front();
        size_t pos = r.find_last_of("/\\");
        if (pos != std::string::npos) startDir = r.substr(0, pos);
    }
    SDL_ShowOpenFileDialog(
        [](void* userdata, const char* const* files, int) {
            if (files && files[0]) static_cast<App*>(userdata)->requestOpen(files[0]);
        },
        // Android's picker filters by MIME type and has none for ROMs: show all files.
        this, window_, mobile_ ? nullptr : kRomFilters, mobile_ ? 0 : SDL_arraysize(kRomFilters),
        startDir.empty() ? nullptr : startDir.c_str(), false);
}

void App::showImportSaveDialog() {
#if defined(SDL_PLATFORM_IOS)
    ios::pickFile([](void* userdata, const char* path) { static_cast<App*>(userdata)->requestImportSave(path); },
                  this);
    return;
#endif
    static const SDL_DialogFileFilter kSaveFilters[] = {
        {"Save files", "sav;srm;sa1;fla;eep;sram"},
        {"All files", "*"},
    };
    SDL_ShowOpenFileDialog(
        [](void* userdata, const char* const* files, int) {
            if (files && files[0]) static_cast<App*>(userdata)->requestImportSave(files[0]);
        },
        // Android's picker has no MIME type for saves: show all files.
        this, window_, mobile_ ? nullptr : kSaveFilters, mobile_ ? 0 : SDL_arraysize(kSaveFilters), nullptr, false);
}

// Replaces the open game's save with a file from another emulator or device
// (.sav from mGBA, VBA, other phones; .srm from RetroArch: all the same raw data).
void App::importSave(const std::string& path) {
    if (!core_.loaded()) {
        toast("Open the game first, then import its save");
        return;
    }
    if (linkPlaying()) return;
    size_t size = 0;
    void* raw = SDL_LoadFile(path.c_str(), &size);  // also reads Android content:// files
    if (!raw) {
        toast(std::string("Can't read that file: ") + SDL_GetError());
        return;
    }
    std::vector<uint8_t> data(static_cast<uint8_t*>(raw), static_cast<uint8_t*>(raw) + size);
    SDL_free(raw);
    // Game Boy / GBA saves are 512 bytes to 128 KB (plus a small clock footer).
    if (data.size() < 256 || data.size() > 256 * 1024) {
        toast("That doesn't look like a Game Boy or GBA save file");
        return;
    }
    pushNow();
    std::string problem;
    bool ok = applyCloudSave(data, &problem);  // keeps a backup of the old save, then reloads the game
    if (audio_) SDL_ClearAudioStream(audio_);
    paused_ = false;
    if (mobile_) showMenu_ = false;  // phones: back to the game (on PC this is the menu bar)
    nextFrameNs_ = SDL_GetTicksNS();
    nextPushNs_ = 0;  // send it to the cloud soon, so other devices get it too
    if (ok) {
        toast("Save imported. The game restarted with it (your old save was backed up).");
    } else {
        toast("Import problem: " + problem);
        toastUntil_ = SDL_GetTicksNS() + 8 * kNs;
    }
    SDL_Log("import %s: %zu bytes -> %s", path.c_str(), data.size(), ok ? "ok" : problem.c_str());
}

std::string App::importRom(const std::string& uri) {
    size_t size = 0;
    void* data = SDL_LoadFile(uri.c_str(), &size);
    if (!data) {
        toast(std::string("Can't read file: ") + SDL_GetError());
        return {};
    }
    // Name it like the player's file. Pickers sometimes only give a number
    // ("msf:1000052491"); then name it after the game inside.
    std::string name = contentDisplayName(uri);
    if (name.empty()) name = displayName(uri);
    if (!hasRomExtension(name)) {
        std::string ext;
        std::string title = romHeaderTitle(static_cast<const unsigned char*>(data), size, &ext);
        if (!title.empty()) name = title + ext;
        else if (!ext.empty()) name += ext;
    }
    for (char& c : name)
        if (c == '/' || c == '\\' || c == ':') c = '_';
    std::string dest = paths_.roms + name;
    bool ok = SDL_SaveFile(dest.c_str(), data, size);
    SDL_free(data);
    if (!ok) {
        toast(std::string("Can't import ROM: ") + SDL_GetError());
        return {};
    }
    return dest;
}

void App::refreshLibrary() {
    library_.clear();
    int count = 0;
    char** files = SDL_GlobDirectory(paths_.roms.c_str(), nullptr, 0, &count);
    for (int i = 0; files && i < count; ++i) library_.push_back(paths_.roms + files[i]);
    SDL_free(files);
    std::sort(library_.begin(), library_.end());
    if (handheld_) scanSdCardGames();
}

void App::onBackground() {
    // Phones can kill a backgrounded app at any time: pause and keep a resume point.
    if (linkPlaying()) writeLinkSave(false);
    if (core_.loaded()) {
        core_.saveState(0);
        pushNow();
        if (!paused_) {
            paused_ = true;
            pausedByBackground_ = true;
        }
    }
    saveSettings();
}

void App::onForeground() {
    if (pausedByBackground_) {
        paused_ = false;
        pausedByBackground_ = false;
        nextFrameNs_ = SDL_GetTicksNS();
    }
}

// Developer aid for checking layouts headlessly:
//   PL_DEBUG_SHOT=out.bmp [PL_DEBUG_SIZE=1080x2340] [PL_DEBUG_TOUCH=1] pocketlink rom
void App::debugScreenshot() {
    static const char* out = SDL_getenv("PL_DEBUG_SHOT");
    static int frames = 0;
    static int at = SDL_getenv("PL_DEBUG_SHOT_FRAME") ? SDL_atoi(SDL_getenv("PL_DEBUG_SHOT_FRAME")) : 90;
    if (!out || ++frames != at) return;
    if (SDL_Surface* shot = SDL_RenderReadPixels(renderer_, nullptr)) {
        SDL_SaveBMP(shot, out);
        SDL_DestroySurface(shot);
    }
    running_ = false;
}

CorePaths App::corePaths() const {
    CorePaths cp;
    cp.saveDir = paths_.saves;
    cp.stateDir = paths_.states;
    auto bios = [&](const char* name) {
        std::string p = paths_.bios + name;
        return fileExists(p) ? p : std::string();
    };
    cp.biosGba = bios("gba_bios.bin");
    cp.biosGb = bios("gb_bios.bin");
    cp.biosGbc = bios("gbc_bios.bin");
    // Handhelds: pick up saves from the device's other emulators.
    if (const char* dirs = SDL_getenv("PL_OTHER_SAVES")) {
        std::string all = dirs;
        for (size_t a = 0; a <= all.size();) {
            size_t b = all.find(':', a);
            if (b == std::string::npos) b = all.size();
            if (b > a) cp.otherSaveDirs.push_back(all.substr(a, b - a));
            a = b + 1;
        }
    } else if (handheld_) {
        cp.otherSaveDirs = {"/mnt/SDCARD/RetroArch/.retroarch/saves",  // stock TrimUI OS
                            "/mnt/SDCARD/Saves"};                      // NextUI / MinUI (Saves/GBA ...)
    }
    return cp;
}

// ---------------------------------------------------------------- save sync

void App::syncOnLoad() {
    if (!sync_->paired() || !core_.loaded()) return;
    auto r = sync_->syncOnLoad(cloudName_, core_.saveData());
    switch (r.outcome) {
    case SaveSync::Outcome::Downloaded:
        applyCloudSave(r.data);
        toast("Loaded your latest save from the cloud");
        break;
    case SaveSync::Outcome::Uploaded: toast("Save backed up to the cloud"); break;
    case SaveSync::Outcome::Conflict:
        conflict_ = true;
        conflictDevice_ = r.otherDevice.empty() ? "another device" : r.otherDevice;
        break;
    case SaveSync::Outcome::Offline: toast("Offline: your save will sync later"); break;
    case SaveSync::Outcome::Error: toast("Save sync: " + r.message); break;
    default: break;
    }
    syncStatus_ = r.outcome == SaveSync::Outcome::Offline ? "Offline" : "Synced";
    nextPushNs_ = SDL_GetTicksNS() + 120ull * kNs;
}

void App::backupFile(const std::string& path, const std::vector<uint8_t>* contents) {
    std::string dir = paths_.saves + "backups/";
    SDL_CreateDirectory(dir.c_str());
    char stamp[32];
    std::time_t t = std::time(nullptr);
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", std::localtime(&t));
    std::string name = fileName(path);
    size_t dot = name.find_last_of('.');
    std::string dest = dir + name.substr(0, dot) + "-" + stamp + (dot == std::string::npos ? "" : name.substr(dot));
    if (contents) {
        SDL_SaveFile(dest.c_str(), contents->data(), contents->size());
    } else if (fileExists(path)) {
        size_t size = 0;
        if (void* d = SDL_LoadFile(path.c_str(), &size)) {
            SDL_SaveFile(dest.c_str(), d, size);
            SDL_free(d);
        }
    }
}

bool App::applyCloudSave(const std::vector<uint8_t>& data, std::string* problem) {
    // mGBA has the save file open, so swap it with the game unloaded.
    std::string rom = core_.romPath(), save = core_.savePath();
    backupFile(save);
    core_.unload();
    bool wrote = SDL_SaveFile(save.c_str(), data.data(), data.size());
    std::string writeErr = wrote ? "" : SDL_GetError();
    std::string err;
    if (!core_.load(rom, corePaths(), &err)) {
        toast("Reload failed: " + err);
        if (problem) *problem = "the game didn't reload: " + err;
        return false;
    }
    core_.setAudioRate(audioRate_);
    if (!wrote) {
        if (problem) *problem = "couldn't write " + save + " (" + writeErr + ")";
        return false;
    }
    // Check the game really sees the new save (its cartridge may hold less).
    std::vector<uint8_t> now = core_.saveData();
    size_t n = std::min(now.size(), data.size());
    if (now.empty() || !std::equal(now.begin(), now.begin() + n, data.begin())) {
        if (problem) *problem = "the game didn't take the new save";
        return false;
    }
    if (now.size() + 64 < data.size()) {
        if (problem)
            *problem = "this game only keeps " + std::to_string(now.size() / 1024) + " KB of the " +
                       std::to_string(data.size() / 1024) + " KB save. It's probably from a different game";
        return false;
    }
    return true;
}

void App::startPush() {
    if (!sync_->paired() || !core_.loaded() || conflict_) return;
    if (pushJob_.valid()) return;  // one at a time
    std::vector<uint8_t> data = core_.saveData();
    std::string name = cloudName_;
    pushJob_ = std::async(std::launch::async, [this, name, data] { return sync_->push(name, data); });
}

void App::pushNow() {
    if (pushJob_.valid()) pushJob_.wait();
    pollSync();
    if (!sync_->paired() || !core_.loaded() || conflict_) return;
    auto r = sync_->push(cloudName_, core_.saveData());
    if (r.outcome == SaveSync::Outcome::Uploaded) syncStatus_ = "Synced";
    else if (r.outcome == SaveSync::Outcome::Offline) syncStatus_ = "Offline";
}

void App::pollSync() {
    if (core_.loaded() && sync_->paired() && SDL_GetTicksNS() > nextPushNs_) {
        nextPushNs_ = SDL_GetTicksNS() + 120ull * kNs;  // every 2 minutes; no-op if unchanged
        startPush();
    }
    if (!pushJob_.valid() || pushJob_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    auto r = pushJob_.get();
    switch (r.outcome) {
    case SaveSync::Outcome::Uploaded: syncStatus_ = "Synced"; break;
    case SaveSync::Outcome::Offline: syncStatus_ = "Offline"; break;
    case SaveSync::Outcome::Conflict:
        conflict_ = true;
        conflictDevice_ = r.otherDevice.empty() ? "another device" : r.otherDevice;
        break;
    default: break;
    }
}

void App::drawConflict() {
    if (!conflict_) return;
    ImGui::OpenPopup("Which save do you want?");
    if (ImGui::BeginPopupModal("Which save do you want?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("This game's save was changed on this device and on %s.", conflictDevice_.c_str());
        ImGui::TextDisabled("The one you don't pick is kept as a backup in saves/backups.");
        ImGui::Spacing();
        if (ImGui::Button("Keep this device's save")) {
            std::vector<uint8_t> cloud;
            if (sync_->fetch(cloudName_, &cloud)) backupFile(core_.savePath(), &cloud);
            auto r = sync_->resolve(cloudName_, core_.saveData(), true);
            if (r.outcome == SaveSync::Outcome::Uploaded) {
                conflict_ = false;
                toast("Kept this device's save");
            } else {
                toast("Save sync: " + r.message);
            }
        }
        ImGui::SameLine();
        std::string other = "Use the save from " + conflictDevice_;
        if (ImGui::Button(other.c_str())) {
            auto r = sync_->resolve(cloudName_, core_.saveData(), false);
            if (r.outcome == SaveSync::Outcome::Downloaded) {
                conflict_ = false;
                applyCloudSave(r.data);
                toast("Loaded the save from " + conflictDevice_);
            } else {
                toast("Save sync: " + r.message);
            }
        }
        if (!conflict_) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

void App::drawSyncWindow() {
    if (!showSync_) return;
    if (!beginPage("Save sync", &showSync_)) return;
    // Phones: labels above full-width fields and big buttons; PC: compact form.
    auto field = [this](const char* label, const char* id, char* buf, size_t size, ImGuiInputTextFlags flags = 0) {
        if (handheld_) {
            ImGui::TextUnformatted(label);
            TextKind kind;
            kind.upperOnly = (flags & ImGuiInputTextFlags_CharsUppercase) != 0;
            textField(label, id, buf, size, kind);
            return false;
        }
        if (mobile_) {
            ImGui::TextUnformatted(label);
            ImGui::SetNextItemWidth(-1);
            return ImGui::InputText(id, buf, size, flags);
        }
        return ImGui::InputText(label, buf, size, flags);
    };
    auto button = [this](const char* label) { return mobile_ ? bigButton(label) : ImGui::Button(label); };

    ImGui::TextWrapped("Your battery saves follow you to every device paired with your save account.");
    ImGui::Spacing();
    if (field("This device", "##device", deviceBuf_, sizeof(deviceBuf_))) sync_->setDeviceName(deviceBuf_);
    if (handheld_ && !osk_.open && deviceBuf_[0] && sync_->deviceName() != deviceBuf_) sync_->setDeviceName(deviceBuf_);

    if (!sync_->paired()) {
        if (!mobile_) ImGui::InputText("Server", serverBuf_, sizeof(serverBuf_));  // advanced, PC only
        ImGui::SeparatorText("First device");
        if (button("Create my save account")) {
            syncError_.clear();
            if (sync_->createAccount(serverBuf_, &syncError_)) {
                toast("Save sync is on");
                syncOnLoad();
            }
        }
        ImGui::SeparatorText("Already have an account?");
        ImGui::TextWrapped("On a device that already syncs, open Save sync and get a pairing code.");
        if (mobile_) {
            field("Pairing code", "##code", codeBuf_, sizeof(codeBuf_), ImGuiInputTextFlags_CharsUppercase);
        } else {
            ImGui::SetNextItemWidth(120 * ImGui::GetIO().FontGlobalScale);
            ImGui::InputText("Code", codeBuf_, sizeof(codeBuf_), ImGuiInputTextFlags_CharsUppercase);
            ImGui::SameLine();
        }
        if (button("Join")) {
            syncError_.clear();
            if (sync_->joinWithCode(serverBuf_, codeBuf_, &syncError_)) {
                codeBuf_[0] = 0;
                toast("This device is now paired");
                syncOnLoad();
            }
        }
    } else {
        ImGui::Text("Status: %s", syncStatus_.empty() ? "On" : syncStatus_.c_str());
        if (!mobile_) ImGui::TextDisabled("Server: %s", sync_->server().c_str());
        ImGui::SeparatorText("Pair another device");
        if (button("Get a pairing code")) {
            syncError_.clear();
            pairCode_ = sync_->makePairingCode(&syncError_);
        }
        if (!pairCode_.empty()) {
            if (!mobile_) ImGui::SameLine();
            ImGui::Text("Code: %s  (valid 10 minutes)", pairCode_.c_str());
        }
        ImGui::SeparatorText("This device");
        if (core_.loaded() && button("Sync this game now")) {
            pushNow();
            if (!conflict_) syncOnLoad();
        }
        if (button("Stop syncing on this device")) {
            sync_->unpair();
            syncStatus_.clear();
            toast("Save sync turned off on this device");
        }
    }
    if (!syncError_.empty()) ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "%s", syncError_.c_str());
    ImGui::End();
}

// ---------------------------------------------------------------- updates

std::string App::serverUrl() const {
    return sync_->paired() ? sync_->server() : std::string(PL_SERVER_URL);
}

void App::startUpdateCheck(bool manual) {
    if (updateCheck_.valid() || updateDownload_.valid()) return;
    updateCheckManual_ = manual;
    if (manual) toast("Checking for updates...");
    std::string server = serverUrl();
    updateCheck_ = std::async(std::launch::async, [server] {
        UpdateCheck c;
        c.info = updater::check(server, &c.error);
        return c;
    });
}

// Sends log.txt to our server so a problem can be looked at from afar (on the
// Brick without taking out the SD card). The player passes on the short code shown.
void App::sendLog() {
    std::string server = serverUrl();
    std::string path = paths_.data + kLogName + ".txt";
    logResult_.clear();
    std::fflush(stderr);
    const std::string previous = paths_.data + kLogName + "-previous.txt";
    logSend_ = std::async(std::launch::async, [server, path, previous] {
        auto read = [](const std::string& p) {
            std::ifstream f(p, std::ios::binary);
            std::stringstream ss;
            ss << f.rdbuf();
            return ss.str();
        };
        std::string text = read(path), before = read(previous);
        if (!before.empty()) {
            if (before.size() > 240 * 1024) before = before.substr(before.size() - 240 * 1024);
            text = "=== previous run ===\n" + before + "\n=== this run ===\n" + text;
        }
        if (text.empty()) return std::string("error: the log is empty");
        if (text.size() > 500 * 1024) text = text.substr(text.size() - 500 * 1024);
        net::Request r;
        r.method = "POST";
        r.url = server + "/v1/logs";
        r.headers["content-type"] = "text/plain";
        r.headers["user-agent"] = std::string("PocketLink/") + updater::currentVersion();
        r.body.assign(text.begin(), text.end());
        net::Response resp = net::send(r);
        if (!resp.ok()) return "error: " + (resp.error.empty() ? "server said " + std::to_string(resp.status) : resp.error);
        std::string body = resp.text();
        size_t k = body.find("\"code\":\"");
        if (k == std::string::npos) return std::string("error: unexpected answer");
        return body.substr(k + 8, 6);
    });
}

void App::pollUpdates() {
    using namespace std::chrono_literals;
    if (logSend_.valid() && logSend_.wait_for(0s) == std::future_status::ready) {
        std::string r = logSend_.get();
        logResult_ = r.rfind("error: ", 0) == 0 ? "Couldn't send it: " + r.substr(7) : "Sent. Your code is " + r;
    }
    if (updateCheck_.valid() && updateCheck_.wait_for(0s) == std::future_status::ready) {
        UpdateCheck c = updateCheck_.get();
        if (c.info) {
            update_ = c.info;
            if (updateCheckManual_) showUpdate_ = true;
            else toast("PocketLink " + c.info->version + " is available");
        } else if (updateCheckManual_) {
            toast(c.error.empty() ? std::string("You have the latest version (") + updater::currentVersion() + ")"
                                  : "Update check failed: " + c.error);
        }
    }
    if (updateDownload_.valid() && updateDownload_.wait_for(0s) == std::future_status::ready) {
        updateError_ = updateDownload_.get();
        if (!updateError_.empty()) return;
        // Keep the player's progress safe before the app is replaced.
        if (core_.loaded()) core_.saveState(0);
        pushNow();
        saveSettings();
        std::string err;
        if (!updater::install(updateFile_, &err)) {
            updateError_ = err;
            return;
        }
#if defined(_WIN32)
        running_ = false;  // the new version has been started
#elif defined(PL_BRICK)
        restart_ = true;  // launch.sh starts the new version
        running_ = false;
#else
        showUpdate_ = false;
        toast("Confirm the update in the installer");
#endif
    }
}

void App::drawUpdateWindow() {
    if (!showUpdate_ || !update_) return;
    if (!beginPage("Update", &showUpdate_)) return;
    ImGui::Text("PocketLink %s is available.", update_->version.c_str());
    ImGui::TextDisabled("You have %s.", updater::currentVersion());
    if (!update_->notes.empty()) {
        ImGui::Spacing();
        ImGui::PushTextWrapPos(mobile_ ? 0.0f : ImGui::GetFontSize() * 24);
        ImGui::TextUnformatted(update_->notes.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::Spacing();
    if (updateDownload_.valid()) {
        ImGui::Text("Downloading %.1f MB...", update_->size / 1048576.0);
    } else {
        if (!updateError_.empty()) ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "%s", updateError_.c_str());
#if !defined(SDL_PLATFORM_IOS)
        ImGui::TextDisabled("Your game is saved first. Everyone you link with needs the same version.");
#endif
#if defined(SDL_PLATFORM_IOS)
        // iPhone apps can't replace themselves: SideStore installs the update.
        ImGui::TextWrapped("Open SideStore and update PocketLink there.");
        if (bigButton("Open SideStore")) ios::openSideStore();
        if (false) {
#else
        if (mobile_ ? bigButton("Install now") : ImGui::Button("Install now")) {
#endif
            updateError_.clear();
#if defined(_WIN32)
            updateFile_ = paths_.data + "update.exe";
#else
            updateFile_ = paths_.data + "update.apk";
#endif
            UpdateInfo info = *update_;
            std::string dest = updateFile_;
            updateDownload_ = std::async(std::launch::async, [info, dest] {
                std::string err;
                return updater::download(info, dest, &err) ? std::string() : (err.empty() ? "download failed" : err);
            });
        }
        if (!mobile_) {
            ImGui::SameLine();
            if (ImGui::Button("Later")) showUpdate_ = false;
        }
    }
    ImGui::End();
}

void App::toast(std::string msg) {
    toast_ = std::move(msg);
    toastUntil_ = SDL_GetTicksNS() + 2 * kNs;
}

void App::resizeWindowToScale() {
    if (mobile_) return;
    if (SDL_GetWindowFlags(window_) & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED)) return;
    unsigned w = core_.loaded() ? core_.width() : 240;
    unsigned h = core_.loaded() ? core_.height() : 160;
    int menu = showMenu_ ? static_cast<int>(ImGui::GetFrameHeight()) : 0;
    SDL_SetWindowSize(window_, static_cast<int>(w) * scale_, static_cast<int>(h) * scale_ + menu);
}

// Minimal key=value settings file.
void App::loadSettings() {
    std::ifstream in(paths_.settings);
    std::string line;
    while (std::getline(in, line)) {
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "scale") scale_ = std::clamp(std::atoi(v.c_str()), 1, 6);
        else if (k == "integerScale") integerScale_ = v == "1";
        else if (k == "sgbBorder") core_.setSgbBorder(v == "1");
        else if (k == "playerName") SDL_strlcpy(playerName_, v.c_str(), sizeof(playerName_));
        else if (k == "rewind") core_.setRewindEnabled(v == "1");
        else if (k == "filter") filter_ = std::clamp(std::atoi(v.c_str()), 0, 2);
        else if (k == "fastSpeed") fastSpeed_ = std::clamp(std::atoi(v.c_str()), 2, 10);
        else if (k == "recent" && recent_.size() < kMaxRecent) recent_.push_back(v);
    }
}

void App::saveSettings() {
    std::ofstream out(paths_.settings, std::ios::trunc);
    out << "scale=" << scale_ << "\n";
    out << "integerScale=" << (integerScale_ ? 1 : 0) << "\n";
    out << "sgbBorder=" << (core_.sgbBorder() ? 1 : 0) << "\n";
    out << "fastSpeed=" << fastSpeed_ << "\n";
    out << "rewind=" << (core_.rewindEnabled() ? 1 : 0) << "\n";
    out << "filter=" << filter_ << "\n";
    if (playerName_[0]) out << "playerName=" << playerName_ << "\n";
    for (const auto& r : recent_) out << "recent=" << r << "\n";
}

}  // namespace pl
