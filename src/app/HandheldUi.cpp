// Handheld UI (TrimUI Brick): everything works with the built-in buttons.
// Games come from the SD card's Roms folders, text is typed on an on-screen
// keyboard, and each page shows which button does what.
#include "app/App.h"

#include <imgui.h>

#include <algorithm>
#include <cstring>
#include <string>

namespace pl {

namespace {

bool isRom(const std::string& name) {
    size_t dot = name.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string ext = name.substr(dot + 1);
    for (auto& c : ext) c = static_cast<char>(SDL_tolower(static_cast<unsigned char>(c)));
    return ext == "gb" || ext == "gbc" || ext == "gba" || ext == "sgb";
}

// Adds ROMs in `dir` and one level of sub-folders (some people sort by series).
void scanDir(const std::string& dir, int depth, std::vector<std::string>* out) {
    int count = 0;
    char** files = SDL_GlobDirectory(dir.c_str(), nullptr, 0, &count);
    for (int i = 0; files && i < count; ++i) {
        std::string name = files[i];
        if (name.empty() || name[0] == '.') continue;
        std::string path = dir + "/" + name;
        SDL_PathInfo info;
        if (!SDL_GetPathInfo(path.c_str(), &info)) continue;
        if (info.type == SDL_PATHTYPE_FILE && isRom(name)) out->push_back(path);
        else if (info.type == SDL_PATHTYPE_DIRECTORY && depth > 0) scanDir(path, depth - 1, out);
    }
    SDL_free(files);
}

}  // namespace

// Stock TrimUI OS (and NextUI) keep games in /mnt/SDCARD/Roms/<SYSTEM>/;
// folder names differ between systems, so take every Game Boy-looking file.
void App::scanSdCardGames() {
    const char* root = SDL_getenv("PL_ROMS_DIR");
    std::string roms = root ? root : "/mnt/SDCARD/Roms";
    int count = 0;
    char** dirs = SDL_GlobDirectory(roms.c_str(), nullptr, 0, &count);
    for (int i = 0; dirs && i < count; ++i) {
        std::string name = dirs[i];
        std::string upper = name;
        for (auto& c : upper) c = static_cast<char>(SDL_toupper(static_cast<unsigned char>(c)));
        // Only Game Boy folders: GB, GBC, GBA, SGB, "Game Boy Advance (GBA)", ...
        if (upper.find("GB") == std::string::npos && upper.find("GAME BOY") == std::string::npos) continue;
        scanDir(roms + "/" + name, 1, &library_);
    }
    SDL_free(dirs);
    std::sort(library_.begin(), library_.end(), [](const std::string& a, const std::string& b) {
        return SDL_strcasecmp(fileName(a).c_str(), fileName(b).c_str()) < 0;
    });
    library_.erase(std::unique(library_.begin(), library_.end()), library_.end());
}

void App::quitToLauncher() {
    if (core_.loaded()) closeGame();
    running_ = false;
}

// A line at the bottom of the screen saying what the buttons do.
void App::drawButtonHints(const char* text) {
    if (!handheld_) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float h = ImGui::GetTextLineHeight() + ImGui::GetStyle().WindowPadding.y * 2;
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x, vp->WorkPos.y + vp->WorkSize.y - h));
    ImGui::SetNextWindowSize(ImVec2(vp->WorkSize.x, h));
    ImGui::SetNextWindowBgAlpha(0.9f);
    ImGui::Begin("##hints", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings);
    ImGui::SetCursorPosX((vp->WorkSize.x - ImGui::CalcTextSize(text).x) / 2);
    ImGui::TextDisabled("%s", text);
    ImGui::End();
}

// Phones and PCs type into a normal text box. Handhelds show the text on a
// button that opens the on-screen keyboard.
bool App::textField(const char* label, const char* id, char* buf, size_t size, TextKind kind) {
    if (!handheld_) {
        if (kind.multiline)
            return ImGui::InputTextMultiline(id, buf, size, ImVec2(-1, ImGui::GetTextLineHeight() * 5));
        ImGuiInputTextFlags f = kind.upperOnly ? ImGuiInputTextFlags_CharsUppercase | ImGuiInputTextFlags_CharsNoBlank : 0;
        return ImGui::InputText(id, buf, size, f);
    }
    ImGui::PushID(id);
    std::string shown = buf[0] ? std::string(buf) : std::string("(press A to type)");
    if (kind.multiline) std::replace(shown.begin(), shown.end(), '\n', ' ');
    if (shown.size() > 40) shown = shown.substr(0, 37) + "...";
    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
    if (ImGui::Button(shown.c_str(), ImVec2(-1, ImGui::GetFrameHeight() * 1.5f))) {
        osk_.open = true;
        osk_.buf = buf;
        osk_.size = size;
        osk_.label = label;
        osk_.kind = kind;
        osk_.shift = true;
        osk_.focusFirst = true;
    }
    ImGui::PopStyleVar();
    ImGui::PopID();
    return false;  // edits are made by the keyboard page, straight into buf
}

void App::drawKeyboard() {
    if (!osk_.open || !osk_.buf) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(pageSize());
    ImGui::SetNextWindowFocus();
    ImGui::Begin("##keyboard", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::TextUnformatted(osk_.label.c_str());
    // The text so far, with a cursor.
    std::string shown = std::string(osk_.buf) + "_";
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
    ImGui::BeginChild("##text", ImVec2(0, ImGui::GetTextLineHeightWithSpacing() * (osk_.kind.multiline ? 4.5f : 1.8f)),
                      ImGuiChildFlags_None, ImGuiWindowFlags_NoNav);
    ImGui::SetWindowFontScale(osk_.kind.multiline ? 1.0f : 1.3f);
    ImGui::TextWrapped("%s", shown.c_str());
    ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::Spacing();

    auto type = [&](const char* s) {
        size_t len = std::strlen(osk_.buf), add = std::strlen(s);
        if (len + add + 1 > osk_.size) return;
        std::memcpy(osk_.buf + len, s, add + 1);
    };
    auto backspace = [&] {
        size_t len = std::strlen(osk_.buf);
        if (len) osk_.buf[len - 1] = 0;
    };

    static const char* kRows[] = {"1234567890", "QWERTYUIOP", "ASDFGHJKL-", "ZXCVBNM._'"};
    const float sp = ImGui::GetStyle().ItemSpacing.x;
    const float keyW = (ImGui::GetContentRegionAvail().x - sp * 9) / 10.0f;
    const float keyH = ImGui::GetFrameHeight() * 1.5f;
    const bool lower = !osk_.kind.upperOnly && !osk_.shift;
    for (const char* row : kRows) {
        for (int i = 0; row[i]; ++i) {
            char c = row[i];
            if (lower) c = static_cast<char>(SDL_tolower(static_cast<unsigned char>(c)));
            char label[2] = {c, 0};
            if (i) ImGui::SameLine();
            if (ImGui::Button(label, ImVec2(keyW, keyH))) {
                type(label);
                // Names: capital first letter, then small letters, like a phone.
                if (!osk_.kind.upperOnly && osk_.shift && SDL_isalpha(c)) osk_.shift = false;
            }
            if (osk_.focusFirst && row == kRows[1] && i == 0) {
                ImGui::SetItemDefaultFocus();
                ImGui::SetKeyboardFocusHere(-1);
                osk_.focusFirst = false;
            }
        }
    }
    ImGui::Spacing();
    const int extras = (osk_.kind.upperOnly ? 0 : 1) + (osk_.kind.multiline ? 1 : 0);
    const float wideW = (ImGui::GetContentRegionAvail().x - sp * (2 + extras)) / (3 + extras);
    if (!osk_.kind.upperOnly) {
        if (ImGui::Button(osk_.shift ? "ABC" : "abc", ImVec2(wideW, keyH))) osk_.shift = !osk_.shift;
        ImGui::SameLine();
    }
    if (ImGui::Button("Space", ImVec2(wideW, keyH))) type(" ");
    ImGui::SameLine();
    if (osk_.kind.multiline) {
        if (ImGui::Button("New line", ImVec2(wideW, keyH))) type("\n");
        ImGui::SameLine();
    }
    if (ImGui::Button("Delete", ImVec2(wideW, keyH))) backspace();
    ImGui::SameLine();
    if (ImGui::Button("Done", ImVec2(wideW, keyH))) osk_.open = false;
    ImGui::End();

    // Shortcuts on the other buttons.
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown, false)) backspace();       // B
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceLeft, false)) type(" ");         // Y
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceUp, false) && !osk_.kind.upperOnly) osk_.shift = !osk_.shift;  // X
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false)) osk_.open = false;
    drawButtonHints(osk_.kind.upperOnly ? "A type   B delete   Y space   START done"
                                        : "A type   B delete   Y space   X capitals   START done");
}

}  // namespace pl
