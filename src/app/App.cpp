#include "app/App.h"

#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>

namespace pl {

namespace {
constexpr size_t kMaxRecent = 10;
constexpr uint64_t kNs = 1'000'000'000ull;

const SDL_DialogFileFilter kRomFilters[] = {
    {"Game Boy / Color / Advance ROMs", "gb;gbc;gba;sgb;agb;cgb;bin"},
    {"All files", "*"},
};
}  // namespace

bool App::init(int argc, char** argv) {
    SDL_SetAppMetadata("PocketLink", "0.1.0", "app.pocketlink");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD)) {
        SDL_Log("SDL_Init failed: %s", SDL_GetError());
        return false;
    }
    paths_ = AppPaths::create();
    pendingLock_ = SDL_CreateMutex();
    loadSettings();

    window_ = SDL_CreateWindow("PocketLink", 240 * scale_, 160 * scale_ + 20,
                               SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window_) {
        SDL_Log("SDL_CreateWindow failed: %s", SDL_GetError());
        return false;
    }
    renderer_ = SDL_CreateRenderer(window_, nullptr);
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
    ImGui_ImplSDL3_InitForSDLRenderer(window_, renderer_);
    ImGui_ImplSDLRenderer3_Init(renderer_);

    if (argc > 1) openRom(argv[1]);
    return true;
}

void App::shutdown() {
    core_.unload();
    saveSettings();
    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    if (audio_) SDL_DestroyAudioStream(audio_);
    if (screen_) SDL_DestroyTexture(screen_);
    if (renderer_) SDL_DestroyRenderer(renderer_);
    if (window_) SDL_DestroyWindow(window_);
    SDL_DestroyMutex(pendingLock_);
    SDL_Quit();
}

void App::requestOpen(const std::string& path) {
    SDL_LockMutex(pendingLock_);
    pendingOpen_ = path;
    SDL_UnlockMutex(pendingLock_);
}

void App::run() {
    nextFrameNs_ = SDL_GetTicksNS();
    while (running_) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) handleEvent(e);

        std::string pending;
        SDL_LockMutex(pendingLock_);
        pending.swap(pendingOpen_);
        SDL_UnlockMutex(pendingLock_);
        if (!pending.empty()) openRom(pending);

        stepEmulation();
        render();

        // Sleep until the next emulated frame is due.
        uint64_t now = SDL_GetTicksNS();
        if (core_.loaded() && !paused_ && nextFrameNs_ > now) {
            SDL_DelayPrecise(nextFrameNs_ - now);
        } else if (!core_.loaded() || paused_) {
            SDL_Delay(16);
        }
    }
}

void App::handleEvent(const SDL_Event& e) {
    ImGui_ImplSDL3_ProcessEvent(&e);
    input_.handleEvent(e);
    switch (e.type) {
    case SDL_EVENT_QUIT:
        running_ = false;
        break;
    case SDL_EVENT_DROP_FILE:
        if (e.drop.data) openRom(e.drop.data);
        break;
    case SDL_EVENT_KEY_DOWN:
        if (!ImGui::GetIO().WantCaptureKeyboard) handleHotkey(e.key);
        if (e.key.scancode == SDL_SCANCODE_TAB) holdFast_ = true;
        break;
    case SDL_EVENT_KEY_UP:
        if (e.key.scancode == SDL_SCANCODE_TAB) holdFast_ = false;
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        if (e.gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_STICK) fastForward_ = !fastForward_;
        break;
    default:
        break;
    }
}

void App::handleHotkey(const SDL_KeyboardEvent& k) {
    if (k.repeat) return;
    const bool shift = (k.mod & SDL_KMOD_SHIFT) != 0;
    const bool ctrl = (k.mod & SDL_KMOD_CTRL) != 0;
    switch (k.scancode) {
    case SDL_SCANCODE_ESCAPE: showMenu_ = !showMenu_; break;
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
    bool fs = (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) != 0;
    SDL_SetWindowFullscreen(window_, !fs);
}

void App::openRom(const std::string& path) {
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
    SDL_SetWindowTitle(window_, ("PocketLink - " + title).c_str());
    toast(std::string(systemName(core_.system())) + ": " + title);
    resizeWindowToScale();
}

void App::stepEmulation() {
    if (!core_.loaded() || paused_) return;
    uint64_t now = SDL_GetTicksNS();
    const uint64_t frameNs = static_cast<uint64_t>(kNs / core_.fps());
    const bool fast = fastForward_ || holdFast_;

    if (now < nextFrameNs_) return;
    // If we fell far behind (window drag, breakpoint), don't try to catch up.
    if (now - nextFrameNs_ > frameNs * 4) nextFrameNs_ = now;

    const int frames = fast ? fastSpeed_ : 1;
    core_.setKeys(input_.keys());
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
    if (core_.loaded()) {
        if (!screen_ || texW_ != core_.width() || texH_ != core_.height()) {
            if (screen_) SDL_DestroyTexture(screen_);
            texW_ = core_.width();
            texH_ = core_.height();
            screen_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_XBGR8888,
                                        SDL_TEXTUREACCESS_STREAMING, texW_, texH_);
            SDL_SetTextureScaleMode(screen_, SDL_SCALEMODE_NEAREST);
        }
        SDL_UpdateTexture(screen_, nullptr, core_.pixels(), static_cast<int>(texW_ * 4));
    }

    ImGui_ImplSDLRenderer3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    drawUi();
    ImGui::Render();

    SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
    SDL_RenderClear(renderer_);
    if (core_.loaded() && screen_) {
        int ww, wh;
        SDL_GetCurrentRenderOutputSize(renderer_, &ww, &wh);
        float scaleX = ImGui::GetIO().DisplayFramebufferScale.x;
        float menuH = showMenu_ ? ImGui::GetFrameHeight() * scaleX : 0.0f;
        float availH = wh - menuH;
        float s = std::min(ww / float(texW_), availH / float(texH_));
        if (integerScale_ && s >= 1.0f) s = std::floor(s);
        SDL_FRect dst{(ww - texW_ * s) / 2, menuH + (availH - texH_ * s) / 2, texW_ * s, texH_ * s};
        SDL_RenderTexture(renderer_, screen_, nullptr, &dst);
    }
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer_);
    SDL_RenderPresent(renderer_);
}

void App::drawUi() {
    if (showMenu_ && ImGui::BeginMainMenuBar()) {
        if (ImGui::BeginMenu("File")) {
            if (ImGui::MenuItem("Open ROM...", "Ctrl+O")) showOpenDialog();
            if (ImGui::BeginMenu("Recent", !recent_.empty())) {
                for (const auto& r : recent_) {
                    if (ImGui::MenuItem(fileName(r).c_str())) requestOpen(r);
                }
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem("Open data folder")) {
                SDL_OpenURL(("file:///" + paths_.data).c_str());
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Quit")) running_ = false;
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Emulation", core_.loaded())) {
            ImGui::MenuItem("Pause", "Ctrl+P", &paused_);
            if (ImGui::MenuItem("Reset", "Ctrl+R")) core_.reset();
            ImGui::MenuItem("Fast-forward", "Tab (hold)", &fastForward_);
            ImGui::SliderInt("FF speed", &fastSpeed_, 2, 10, "%dx");
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("State", core_.loaded())) {
            if (ImGui::MenuItem("Save state", "F5")) saveState();
            if (ImGui::MenuItem("Load state", "F8")) loadState();
            ImGui::Separator();
            for (int i = 1; i <= 9; ++i) {
                std::string label = "Slot " + std::to_string(i);
                std::string sc = "Shift+" + std::to_string(i);
                if (ImGui::MenuItem(label.c_str(), sc.c_str(), stateSlot_ == i)) stateSlot_ = i;
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("View")) {
            for (int s = 1; s <= 6; ++s) {
                std::string label = std::to_string(s) + "x";
                if (ImGui::MenuItem(label.c_str(), nullptr, scale_ == s)) {
                    scale_ = s;
                    resizeWindowToScale();
                }
            }
            ImGui::MenuItem("Integer scaling", nullptr, &integerScale_);
            if (ImGui::MenuItem("Fullscreen", "F11")) toggleFullscreen();
            ImGui::MenuItem("Hide menu", "Esc", false, false);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Help")) {
            if (ImGui::MenuItem("Controls & about")) showAbout_ = true;
            ImGui::EndMenu();
        }
        if (core_.loaded() && paused_) ImGui::TextDisabled("  Paused");
        else if (fastForward_ || holdFast_) ImGui::TextDisabled("  >> %dx", fastSpeed_);
        ImGui::EndMainMenuBar();
    }

    if (!core_.loaded()) {
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x / 2, vp->WorkPos.y + vp->WorkSize.y / 2),
                                ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::Begin("##welcome", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove);
        ImGui::Text("PocketLink");
        ImGui::TextDisabled("Game Boy / Color / Advance");
        ImGui::Spacing();
        if (ImGui::Button("Open ROM...")) showOpenDialog();
        ImGui::TextDisabled("or drop a ROM file on this window");
        ImGui::End();
    }

    if (showAbout_) {
        ImGui::Begin("Controls & about", &showAbout_, ImGuiWindowFlags_AlwaysAutoResize);
        ImGui::Text("Keyboard: arrows = D-pad, X = A, Z = B, A = L, S = R");
        ImGui::Text("          Enter = Start, Backspace = Select");
        ImGui::Text("Gamepad:  Nintendo layout by position, R3 toggles fast-forward");
        ImGui::Separator();
        ImGui::Text("Tab hold = fast-forward   F5 / F8 = save / load state");
        ImGui::Text("Shift+1..9 = pick state slot   F11 = fullscreen   Esc = menu");
        ImGui::Separator();
        ImGui::TextWrapped("Saves: %s", paths_.saves.c_str());
        ImGui::TextWrapped("Optional BIOS files go in: %s (gba_bios.bin, gb_bios.bin, gbc_bios.bin)",
                           paths_.bios.c_str());
        ImGui::TextDisabled("Emulation core: mGBA (MPL-2.0) by endrift and contributors");
        ImGui::End();
    }

    if (!toast_.empty() && SDL_GetTicksNS() < toastUntil_) {
        const ImGuiViewport* vp = ImGui::GetMainViewport();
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
        this, window_, kRomFilters, SDL_arraysize(kRomFilters),
        startDir.empty() ? nullptr : startDir.c_str(), false);
}

void App::toast(std::string msg) {
    toast_ = std::move(msg);
    toastUntil_ = SDL_GetTicksNS() + 2 * kNs;
}

void App::resizeWindowToScale() {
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
        else if (k == "fastSpeed") fastSpeed_ = std::clamp(std::atoi(v.c_str()), 2, 10);
        else if (k == "recent" && recent_.size() < kMaxRecent) recent_.push_back(v);
    }
}

void App::saveSettings() {
    std::ofstream out(paths_.settings, std::ios::trunc);
    out << "scale=" << scale_ << "\n";
    out << "integerScale=" << (integerScale_ ? 1 : 0) << "\n";
    out << "fastSpeed=" << fastSpeed_ << "\n";
    for (const auto& r : recent_) out << "recent=" << r << "\n";
}

}  // namespace pl
