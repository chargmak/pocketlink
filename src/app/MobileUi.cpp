// Phone UI: full-screen pages with large touch targets instead of the PC menu
// bar and floating windows. Also works with a controller (ImGui gamepad nav).
#include "app/App.h"

#include <imgui.h>

#include <algorithm>
#include <string>
#include <vector>

namespace pl {


// Full screen, minus the button hints line on handhelds.
ImVec2 App::pageSize() const {
    ImVec2 sz = ImGui::GetMainViewport()->WorkSize;
    if (handheld_) sz.y -= ImGui::GetTextLineHeight() + ImGui::GetStyle().WindowPadding.y * 2;
    return sz;
}

bool App::bigButton(const char* label, float widthFrac) {
    float w = ImGui::GetContentRegionAvail().x * widthFrac;
    if (widthFrac < 1.0f) w -= ImGui::GetStyle().ItemSpacing.x * (1.0f - widthFrac);
    return ImGui::Button(label, ImVec2(w, ImGui::GetFrameHeight() * 1.7f));
}

// PC: a normal window. Phone: a full-screen page with a Back button.
// Returns false (and has already ended the window) when nothing should be drawn.
bool App::beginPage(const char* title, bool* open) {
    if (!mobile_) {
        ImGui::SetNextWindowSize(ImVec2(440 * ImGui::GetIO().FontGlobalScale, 0), ImGuiCond_Appearing);
        if (!ImGui::Begin(title, open, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse)) {
            ImGui::End();
            return false;
        }
        return true;
    }
    if (handheld_ && !osk_.open) drawButtonHints("A choose   B back");
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(pageSize());
    // The on-screen keyboard sits on top of the page and takes the controller.
    // Taking focus back here every frame would cancel each D-pad move there.
    if (!osk_.open) ImGui::SetNextWindowFocus();
    std::string id = std::string("##page_") + title;
    ImGui::Begin(id.c_str(), nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    if (!handheld_) {  // handhelds go back with B
        if (ImGui::Button("<  Back", ImVec2(0, ImGui::GetFrameHeight() * 1.4f))) *open = false;
        ImGui::SameLine();
    }
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(title);
    ImGui::Separator();
    ImGui::Spacing();
    return true;
}

// The name shown in the games list: the file name without its extension, or
// the title inside the game when the file has no proper name (older Android
// imports were named after a number from the file picker).
const std::string& App::gameLabel(const std::string& path) {
    auto it = gameLabels_.find(path);
    if (it != gameLabels_.end()) return it->second;
    std::string name = fileName(path);
    // Older Android builds saved some games next to the roms folder as "roms<name>".
    if (path.rfind(paths_.roms, 0) != 0 && path.rfind(paths_.data + "roms", 0) == 0 && name.rfind("roms", 0) == 0)
        name = name.substr(4);
    if (hasRomExtension(name)) {
        name.resize(name.find_last_of('.'));
    } else {
        unsigned char head[0x150] = {};
        size_t got = 0;
        if (SDL_IOStream* io = SDL_IOFromFile(path.c_str(), "rb")) {
            got = SDL_ReadIO(io, head, sizeof head);
            SDL_CloseIO(io);
        }
        std::string title = romHeaderTitle(head, got);
        if (!title.empty()) name = title;
    }
    return gameLabels_[path] = name;
}

bool App::closeTopPage() {
    for (bool* p : {&showSync_, &showUpdate_, &showAbout_, &showDisplay_, &showLink_, &showCheats_}) {
        if (*p) {
            *p = false;
            return true;
        }
    }
    return false;
}

void App::closeGame() {
    if (!core_.loaded()) return;
    core_.saveState(0);  // "Continue" point
    pushNow();
    core_.unload();
    showMenu_ = false;
    refreshLibrary();
}

void App::drawMobileHome() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(pageSize());
    ImGui::Begin("##home", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::SetWindowFontScale(1.4f);
    ImGui::TextUnformatted("PocketLink");
    ImGui::SetWindowFontScale(1.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("Game Boy, Game Boy Color and Game Boy Advance");
    ImGui::PopStyleColor();
    ImGui::Spacing();
    if (update_ && bigButton(("Update to " + update_->version).c_str())) showUpdate_ = true;
    if (!handheld_ && bigButton("Add a game")) showOpenDialog();  // handhelds: games come from the SD card

    std::vector<std::string> shown(recent_.begin(), recent_.end());
    for (const auto& l : library_)
        if (std::find(shown.begin(), shown.end(), l) == shown.end()) shown.push_back(l);

    ImGui::Spacing();
    ImGui::SeparatorText("Your games");
    const float footer = ImGui::GetFrameHeight() * 1.7f + ImGui::GetStyle().ItemSpacing.y * 2;
    ImGui::BeginChild("##games", ImVec2(0, -footer));
    if (shown.empty() && handheld_)
        ImGui::TextWrapped("No games found. Copy your .gb, .gbc and .gba games to the Roms folder on the SD card "
                           "(for example Roms/GBA), then open PocketLink again.");
    else if (shown.empty())
        ImGui::TextWrapped("Tap \"Add a game\" and pick a .gb, .gbc or .gba file.");
    const float row = ImGui::GetFrameHeight() * 1.6f;
    for (const auto& r : shown) {
        ImGui::PushID(r.c_str());
        if (ImGui::Selectable("##g", false, 0, ImVec2(0, row))) requestOpen(r);
        ImGui::SameLine();
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (row - ImGui::GetTextLineHeight()) / 2);
        ImGui::TextUnformatted(gameLabel(r).c_str());
        ImGui::PopID();
    }
    ImGui::EndChild();

    if (handheld_) {
        if (bigButton("Save sync", 1.0f / 3)) showSync_ = true;
        ImGui::SameLine();
        if (bigButton("Help", 0.5f)) showAbout_ = true;
        ImGui::SameLine();
        if (bigButton("Exit", 1.0f)) quitToLauncher();
    } else {
        if (bigButton("Save sync", 0.5f)) showSync_ = true;
        ImGui::SameLine();
        if (bigButton("Help", 1.0f)) showAbout_ = true;
    }
    ImGui::End();
    if (!anyPageOpen()) drawButtonHints("A open   D-pad move");
}

// [-]  label  [+] row with large touch targets.
static void stepper(const char* id, const char* label, int& value, int lo, int hi, int step) {
    ImGui::PushID(id);
    const float h = ImGui::GetFrameHeight() * 1.7f;
    const float sp = ImGui::GetStyle().ItemSpacing.x;
    const float mid = ImGui::GetContentRegionAvail().x - 2 * (h + sp);
    if (ImGui::Button("-", ImVec2(h, h)) && value - step >= lo) value -= step;
    ImGui::SameLine();
    ImGui::BeginDisabled();
    ImGui::Button(label, ImVec2(mid, h));
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("+", ImVec2(h, h)) && value + step <= hi) value += step;
    ImGui::PopID();
}

void App::drawMobileMenu() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(pageSize());
    ImGui::SetNextWindowBgAlpha(0.97f);
    ImGui::Begin("##gamemenu", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::TextDisabled("%s", core_.title().c_str());
    ImGui::Spacing();
    if (handheld_) {  // no home screen gesture on a handheld: leaving is one press away
        if (bigButton("Resume", 0.5f)) showMenu_ = false;
        ImGui::SameLine();
        if (bigButton("Exit PocketLink", 1.0f)) quitToLauncher();
    } else if (bigButton("Resume")) {
        showMenu_ = false;
    }

    ImGui::SeparatorText("Save states");
    if (bigButton("Save state", 0.5f)) { saveState(); showMenu_ = false; }
    ImGui::SameLine();
    if (bigButton("Load state", 1.0f)) { loadState(); showMenu_ = false; }
    stepper("slot", ("Slot " + std::to_string(stateSlot_)).c_str(), stateSlot_, 1, 9, 1);

    ImGui::SeparatorText("Speed");
    if (bigButton(fastForward_ ? "Fast-forward: on" : "Fast-forward: off")) fastForward_ = !fastForward_;
    if (handheld_) ImGui::TextDisabled("Or hold R2 to fast-forward for a moment.");
    stepper("speed", ("Speed " + std::to_string(fastSpeed_) + "x").c_str(), fastSpeed_, 2, 10, 1);
    const char* rewindOn = handheld_ ? "Rewind: on (hold L2)" : "Rewind: on (hold <<)";
    if (bigButton(core_.rewindEnabled() ? rewindOn : "Rewind: off")) {
        core_.setRewindEnabled(!core_.rewindEnabled());
        saveSettings();
    }

    ImGui::SeparatorText("More");
    if (bigButton("Link with friends")) openLinkPage();
    if (bigButton("Display", 0.5f)) showDisplay_ = true;
    ImGui::SameLine();
    if (bigButton("Cheats", 1.0f)) showCheats_ = true;
    if (bigButton(sync_->paired() ? "Save sync: on" : "Set up save sync")) showSync_ = true;
    if (!handheld_ && bigButton("Import a save file")) showImportSaveDialog();  // no file picker on handhelds
    if (update_ && bigButton(("Update to " + update_->version).c_str())) showUpdate_ = true;
    if (bigButton("Restart game", 0.5f)) { core_.reset(); showMenu_ = false; }
    ImGui::SameLine();
    if (bigButton("Change game", 1.0f)) closeGame();
    if (bigButton("Help")) showAbout_ = true;
    ImGui::End();
    if (!anyPageOpen()) drawButtonHints("A choose   B or MENU back to the game");
}

void App::drawDisplayOptions() {
    if (!showDisplay_ || !beginPage("Display", &showDisplay_)) return;
    ImGui::SeparatorText("Screen");
    const char* names[] = {"Sharp", "Smooth", "LCD grid"};
    for (int i = 0; i < 3; ++i) {
        if (i) ImGui::SameLine();
        const bool on = filter_ == i;
        if (on) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        if (bigButton(names[i], i == 2 ? 1.0f : 1.0f / (3 - i))) {
            filter_ = i;
            saveSettings();
        }
        if (on) ImGui::PopStyleColor();
    }
    ImGui::TextWrapped("Smooth softens the pixels. LCD grid draws the thin gaps between pixels of a real "
                       "Game Boy screen.");
    if (core_.system() == System::GB) {
        ImGui::SeparatorText("Super Game Boy");
        bool border = core_.sgbBorder();
        if (ImGui::Checkbox("Super Game Boy border", &border)) {
            core_.setSgbBorder(border);
            saveSettings();
        }
        ImGui::TextWrapped("Shows the decorative frame that some Game Boy games (like Pokemon Red and Blue) "
                           "draw on a Super Game Boy. Turn it off to make the game bigger.");
    }
    ImGui::End();
}

}  // namespace pl
