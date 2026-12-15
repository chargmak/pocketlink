#pragma once

#include <SDL3/SDL.h>

#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "app/Input.h"
#include "app/Paths.h"
#include "app/TouchControls.h"
#include "core/EmuCore.h"
#include "sync/SaveSync.h"
#include "update/Updater.h"

#include <future>

namespace pl {

class App {
public:
    bool init(int argc, char** argv);
    void run();
    void shutdown();

    // Called from the file dialog callback (may be another thread).
    void requestOpen(const std::string& path);

private:
    void handleEvent(const SDL_Event& e);
    void handleHotkey(const SDL_KeyboardEvent& k);
    void openRom(const std::string& path);
    void saveState();
    void loadState();
    void toggleFullscreen();
    std::string importRom(const std::string& uri);
    void refreshLibrary();
    void onBackground();
    void onForeground();
    void debugScreenshot();
    // Save sync
    CorePaths corePaths() const;
    void syncOnLoad();
    void applyCloudSave(const std::vector<uint8_t>& data);
    void backupFile(const std::string& path, const std::vector<uint8_t>* contents = nullptr);
    void startPush();
    void pushNow();  // blocking, used on exit / background / switching games
    void pollSync();
    void drawSyncWindow();
    void drawConflict();
    // Updates
    std::string serverUrl() const;
    void startUpdateCheck(bool manual);
    void pollUpdates();
    void drawUpdateWindow();
    // Phone UI (full-screen pages instead of the PC menu bar and windows)
    bool beginPage(const char* title, bool* open);
    void drawMobileHome();
    void drawMobileMenu();
    void drawDisplayOptions();
    bool bigButton(const char* label, float widthFrac = 1.0f);
    void closeGame();
    bool closeTopPage();
    void stepEmulation();
    void pushAudio();
    void render();
    void drawUi();
    void showOpenDialog();
    void toast(std::string msg);
    void loadSettings();
    void saveSettings();
    void resizeWindowToScale();

    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    SDL_Texture* screen_ = nullptr;
    SDL_AudioStream* audio_ = nullptr;
    int audioRate_ = 48000;

    AppPaths paths_;
    EmuCore core_;
    Input input_;
    TouchControls touch_;
    bool mobile_ = false;
    bool pausedByBackground_ = false;
    std::vector<std::string> library_;
    Rect gameRect_;

    std::unique_ptr<SaveSync> sync_;
    std::string cloudName_;
    std::future<SaveSync::Result> pushJob_;
    uint64_t nextPushNs_ = 0;
    bool showSync_ = false;
    bool conflict_ = false;
    std::string conflictDevice_;
    std::string syncStatus_;
    std::string syncError_;
    std::string pairCode_;
    char serverBuf_[256] = {};
    char codeBuf_[16] = {};
    char deviceBuf_[64] = {};

    struct UpdateCheck {
        std::optional<UpdateInfo> info;
        std::string error;
    };
    std::future<UpdateCheck> updateCheck_;
    bool updateCheckManual_ = false;
    std::optional<UpdateInfo> update_;
    bool showUpdate_ = false;
    std::future<std::string> updateDownload_;  // empty string = success
    std::string updateFile_;
    std::string updateError_;

    bool running_ = true;
    bool paused_ = false;
    bool fastForward_ = false;   // toggled
    bool holdFast_ = false;      // Tab held
    int fastSpeed_ = 4;
    int scale_ = 3;
    bool integerScale_ = true;
    bool showMenu_ = true;
    bool showAbout_ = false;
    bool showDisplay_ = false;
    int stateSlot_ = 1;
    unsigned texW_ = 0, texH_ = 0;

    uint64_t nextFrameNs_ = 0;
    std::deque<std::string> recent_;
    std::string toast_;
    uint64_t toastUntil_ = 0;

    SDL_Mutex* pendingLock_ = nullptr;
    std::string pendingOpen_;
};

}  // namespace pl
