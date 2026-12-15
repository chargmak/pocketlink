// Cheats page: PC window (Emulation > Cheats...) or phone page (game menu > Cheats).
#include "app/App.h"

#include <imgui.h>

namespace pl {

void App::drawCheats() {
    if (!showCheats_) return;
    if (!core_.loaded()) {
        showCheats_ = false;
        return;
    }
    if (!beginPage("Cheats", &showCheats_)) return;
    const float scale = ImGui::GetIO().FontGlobalScale;
    ImGui::PushTextWrapPos(mobile_ ? 0.0f : ImGui::GetCursorPosX() + 420 * scale);

    auto list = core_.cheats();
    if (list.empty()) ImGui::TextDisabled("No cheats for this game yet.");
    for (size_t i = 0; i < list.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        bool on = list[i].enabled;
        std::string label = list[i].name.empty() ? "Cheat " + std::to_string(i + 1) : list[i].name;
        if (ImGui::Checkbox(label.c_str(), &on)) core_.setCheatEnabled(i, on);
        ImGui::SameLine();
        const float del = mobile_ ? ImGui::GetFrameHeight() * 2.6f : 0.0f;
        if (mobile_) ImGui::SetCursorPosX(ImGui::GetWindowContentRegionMax().x - del);
        if (ImGui::Button("Delete", ImVec2(del, 0))) {
            core_.removeCheat(i);
            ImGui::PopID();
            break;
        }
        ImGui::PopID();
    }

    ImGui::SeparatorText("Add a cheat");
    if (mobile_) ImGui::TextUnformatted("Name");
    ImGui::SetNextItemWidth(mobile_ ? -1.0f : 300 * scale);
    if (handheld_) {
        textField("Cheat name", "##cname", cheatName_, sizeof(cheatName_));
        ImGui::TextUnformatted("Code (one per line)");
        TextKind code;
        code.upperOnly = true;
        code.multiline = true;
        textField("Cheat code", "##ccode", cheatCode_, sizeof(cheatCode_), code);
    } else {
        ImGui::InputText(mobile_ ? "##cname" : "Name", cheatName_, sizeof(cheatName_));
        if (mobile_) ImGui::TextUnformatted("Code (one per line)");
        ImGui::InputTextMultiline(mobile_ ? "##ccode" : "Code", cheatCode_, sizeof(cheatCode_),
                                  ImVec2(mobile_ ? -1.0f : 300 * scale, ImGui::GetTextLineHeight() * 5));
    }
    if (button("Add cheat")) {
        cheatError_.clear();
        std::string name = cheatName_[0] ? cheatName_ : "Cheat " + std::to_string(list.size() + 1);
        if (core_.addCheat(name, cheatCode_, &cheatError_)) {
            cheatName_[0] = cheatCode_[0] = 0;
            toast("Cheat added");
        }
    }
    if (!cheatError_.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.6f, 0.4f, 1.0f));
        ImGui::TextWrapped("%s", cheatError_.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::TextDisabled(core_.system() == System::GBA
                            ? "GameShark, Action Replay and CodeBreaker codes work."
                            : "GameShark and Game Genie codes work.");
    ImGui::TextDisabled("Cheats change the game's memory: save in the game before trying one. They're "
                        "turned off during link sessions.");
    ImGui::PopTextWrapPos();
    ImGui::End();
}

}  // namespace pl
