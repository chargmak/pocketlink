#pragma once

#include <SDL3/SDL.h>
#include <imgui.h>

#include <deque>
#include <memory>
#include <map>
#include <string>
#include <vector>

#include "app/FbDisplay.h"
#include "app/Input.h"
#include "app/Paths.h"
#include "app/TouchControls.h"
#include "core/EmuCore.h"
#include "link/LinkSession.h"
#include "sync/SaveSync.h"
#include "update/Updater.h"

#include <future>

namespace pl {

// What a text field accepts (shapes the handheld on-screen keyboard).
struct TextKind {
    bool upperOnly = false;  // codes: capitals and digits
    bool multiline = false;  // cheat codes
};

class App {
public:
    bool init(int argc, char** argv);
    void run();
    void shutdown();
    int exitCode() const { return restart_ ? 42 : 0; }  // 42: launch.sh starts the app again (after an update)

    // Called from the file dialog callback (may be another thread).
    void requestOpen(const std::string& path);
    void requestImportSave(const std::string& path);

private:
    void handleEvent(const SDL_Event& e);
    void debugPad();
    void runLinkTicks();
    int linkPendingTicks_ = 0;        // linked frames waiting to run (see render)
    uint16_t linkPendingKeys_ = 0;
    uint64_t linkTickNs_ = 0;         // time spent running them, for the perf log
    std::vector<uint32_t> linkFront_;  // the picture being shown while the next frames run
    const std::string& gameLabel(const std::string& path);
    std::map<std::string, std::string> gameLabels_;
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
    bool applyCloudSave(const std::vector<uint8_t>& data, std::string* problem = nullptr);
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
    // Link cable (online play with friends)
    bool linkPlaying() const { return link_.state() == LinkSession::State::Playing; }
    bool linkBusy() const;  // connecting, in the lobby or sending files
    bool hasScreen() const { return core_.loaded() || linkPlaying(); }
    void openLinkPage();
    enum class LinkHow { HostOnline, HostWifi, Join };
    void linkStart(LinkHow how);
    void pollNearby();  // games hosted on this Wi-Fi, refreshed while the link page is open
    void pollLink();
    void stepLink();
    void writeLinkSave(bool backup);
    void finishLink();
    void cancelLink();
    void drawLinkPage();
    void drawLinkMenu();
    void drawLinkStatus();
    bool button(const char* label, float widthFrac = 1.0f);
    // Phone UI (full-screen pages instead of the PC menu bar and windows)
    bool beginPage(const char* title, bool* open);
    void drawMobileHome();
    void drawMobileMenu();
    void drawDisplayOptions();
    void drawCheats();
    void drawFilterChoice();
    bool bigButton(const char* label, float widthFrac = 1.0f);
    // Handhelds with only buttons (TrimUI Brick): games from the SD card,
    // an on-screen keyboard, button hints.
    bool textField(const char* label, const char* id, char* buf, size_t size, TextKind kind = {});
    void drawKeyboard();
    void drawButtonHints(const char* text);
    ImVec2 pageSize() const;
    void scanSdCardGames();
    void quitToLauncher();
    bool anyPageOpen() const {
        return showSync_ || showUpdate_ || showAbout_ || showDisplay_ || showLink_ || showCheats_;
    }
    void closeGame();
    bool closeTopPage();
    void stepEmulation();
    void perf(uint64_t emuNs, uint64_t drawNs);
    uint64_t perfDirect_ = 0;  // frames drawn straight to the screen (handhelds)
    uint64_t perfEmu_ = 0, perfDraw_ = 0, perfMaxDraw_ = 0, perfLoops_ = 0, perfSince_ = 0;
    uint32_t perfFrame_ = 0;
    void pushAudio();
    void render();
    void drawUi();
    void showOpenDialog();
    void showImportSaveDialog();
    void importSave(const std::string& path);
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
    bool handheld_ = false;  // buttons only, no touch, no keyboard (TrimUI Brick)
    FbDisplay fb_;
    struct Keyboard {
        bool open = false;
        char* buf = nullptr;
        size_t size = 0;
        std::string label;
        TextKind kind;
        bool shift = true;
        bool focusFirst = false;
    } osk_;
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
    std::future<std::string> logSend_;  // handhelds: "Send log" (result: code or "error: ...")
    std::string logResult_;
    void sendLog();
    bool updateCheckManual_ = false;
    std::optional<UpdateInfo> update_;
    bool showUpdate_ = false;
    std::future<std::string> updateDownload_;  // empty string = success
    std::string updateFile_;
    std::string updateError_;

    bool running_ = true;
    bool restart_ = false;
    bool paused_ = false;
    bool fastForward_ = false;   // toggled
    bool holdFast_ = false;      // Tab held
    int fastSpeed_ = 4;
    int scale_ = 3;
    bool integerScale_ = true;
    bool showMenu_ = true;
    bool showAbout_ = false;
    bool showDisplay_ = false;
    bool showCheats_ = false;
    bool holdRewind_ = false;     // ` key or left stick click held
    int filter_ = 0;              // 0 sharp pixels, 1 smooth, 2 LCD grid
    char cheatName_[64] = {};
    char cheatCode_[2048] = {};
    std::string cheatError_;
    int stateSlot_ = 1;
    unsigned texW_ = 0, texH_ = 0;

    uint64_t nextFrameNs_ = 0;
    std::deque<std::string> recent_;
    std::string toast_;
    uint64_t toastUntil_ = 0;

    LinkSession link_;
    LinkSession::State linkPrev_ = LinkSession::State::Idle;
    bool showLink_ = false;
    bool linkConfirmLeave_ = false;
    char linkCode_[8] = {};
    std::vector<LinkSession::NearbyGame> nearby_;
    std::future<std::vector<LinkSession::NearbyGame>> nearbyFut_;
    uint64_t nearbyNextNs_ = 0;
    char playerName_[25] = {};
    std::string linkRomPath_, linkSavePath_, linkEnded_;
    std::vector<uint8_t> linkLastSave_;
    uint64_t linkNextSaveNs_ = 0;
    uint64_t linkWaitSinceNs_ = 0;
    uint64_t linkNextLogNs_ = 0;
    bool linkLoggedDesync_ = false;

    SDL_Mutex* pendingLock_ = nullptr;
    std::string pendingOpen_;
    std::string pendingImport_;
};

}  // namespace pl
