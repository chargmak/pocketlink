#pragma once

#include <SDL3/SDL.h>

#include <cstdint>
#include <map>
#include <set>

struct ImDrawList;

namespace pl {

struct Rect { float x = 0, y = 0, w = 0, h = 0; };

// On-screen Game Boy controls for phones/tablets (and touch screen laptops).
// Coordinates are window points (the same space ImGui uses).
class TouchControls {
public:
    enum Action { None = 0, ActMenu, ActFastForward };

    // Recompute the layout for the window size and the console's aspect ratio.
    // Returns where the game screen should go.
    Rect layout(float winW, float winH, float topInset, float gameW, float gameH);
    // Moves the controls laid out above by (dx, dy): the phone's safe area
    // (notch, rounded corners, home bar) needn't start at the window's corner.
    void shift(float dx, float dy);

    // Returns a one-shot action (menu / fast-forward toggle) if a touch hit one.
    Action handleEvent(const SDL_Event& e, float winW, float winH);
    uint32_t keys() const;
    void draw(ImDrawList* dl, bool showL_R) const;

    bool visible() const { return visible_; }
    // Fast-forward makes no sense while linked (everyone runs in step): hide >>.
    void setFastForwardShown(bool v) { ffShown_ = v; }
    // << rewinds while held (hidden when rewind is off or while linked).
    void setRewindShown(bool v) { rewShown_ = v; if (!v) rewFingers_.clear(); }
    bool rewinding() const { return !rewFingers_.empty(); }
    void setVisible(bool v) { visible_ = v; if (!v) { fingers_.clear(); tapping_.clear(); rewFingers_.clear(); } }

private:
    struct Circle { float x, y, r; };
    uint32_t keysAt(float x, float y) const;

    bool visible_ = false;
    bool ffShown_ = true;
    bool rewShown_ = true;
    std::set<SDL_FingerID> rewFingers_;
    std::map<SDL_FingerID, uint32_t> fingers_;  // keys held by each finger
    std::map<SDL_FingerID, int> tapping_;       // finger that went down on = or >> (Action)
    Circle dpad_{}, a_{}, b_{}, l_{}, r_{}, start_{}, select_{}, menu_{}, ff_{}, rew_{};
};

}  // namespace pl
