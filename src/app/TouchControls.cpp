#include "app/TouchControls.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>

#include "core/EmuCore.h"

namespace pl {

namespace {
bool inside(float x, float y, float cx, float cy, float r) {
    float dx = x - cx, dy = y - cy;
    return dx * dx + dy * dy <= r * r;
}
}  // namespace

void TouchControls::shift(float dx, float dy) {
    for (Circle* c : {&dpad_, &a_, &b_, &l_, &r_, &start_, &select_, &menu_, &ff_, &rew_}) {
        c->x += dx;
        c->y += dy;
    }
}

Rect TouchControls::layout(float W, float H, float top, float gw, float gh) {
    Rect game;
    const float u = std::min(W, H);  // base unit: the short side
    if (!visible_) {
        float s = std::min(W / gw, (H - top) / gh);
        game = {(W - gw * s) / 2, top + (H - top - gh * s) / 2, gw * s, gh * s};
        return game;
    }

    if (H > W) {
        // Portrait: game across the top, controls underneath.
        float s = W / gw;
        game = {0, top, gw * s, gh * s};
        float ctrlTop = game.y + game.h;
        float ctrlH = H - ctrlTop;
        float cy = ctrlTop + ctrlH * 0.42f;
        dpad_ = {W * 0.25f, cy, u * 0.17f};
        a_ = {W * 0.85f, cy - u * 0.06f, u * 0.085f};
        b_ = {W * 0.64f, cy + u * 0.06f, u * 0.085f};
        l_ = {W * 0.12f, ctrlTop + u * 0.07f, u * 0.07f};
        r_ = {W * 0.88f, ctrlTop + u * 0.07f, u * 0.07f};
        select_ = {W * 0.40f, H - ctrlH * 0.13f, u * 0.055f};
        start_ = {W * 0.60f, H - ctrlH * 0.13f, u * 0.055f};
    } else {
        // Landscape: a control column on each side, game in the middle.
        const float cw = std::min(W * 0.22f, H * 0.5f);
        float s = std::min((W - 2 * cw) / gw, (H - top) / gh);
        game = {(W - gw * s) / 2, top + (H - top - gh * s) / 2, gw * s, gh * s};
        const float lx = cw * 0.5f, rx = W - cw * 0.5f;
        l_ = {lx, top + H * 0.12f, cw * 0.16f};
        r_ = {rx, top + H * 0.12f, cw * 0.16f};
        dpad_ = {lx, H * 0.58f, cw * 0.38f};
        a_ = {W - cw * 0.27f, H * 0.52f, cw * 0.19f};
        b_ = {W - cw * 0.72f, H * 0.66f, cw * 0.19f};
        select_ = {lx, H * 0.91f, cw * 0.12f};
        start_ = {rx, H * 0.91f, cw * 0.12f};
        ff_ = {lx + cw * 0.15f, top + H * 0.27f, cw * 0.11f};
        rew_ = {lx - cw * 0.15f, top + H * 0.27f, cw * 0.11f};
        menu_ = {rx, top + H * 0.27f, cw * 0.11f};
        return game;
    }
    menu_ = {W - u * 0.06f, top + u * 0.06f, u * 0.045f};
    ff_ = {W - u * 0.17f, top + u * 0.06f, u * 0.045f};
    rew_ = {W - u * 0.28f, top + u * 0.06f, u * 0.045f};
    if (H > W) {  // keep the small buttons off the game picture
        menu_.y = ff_.y = rew_.y = game.y + game.h + u * 0.06f;
        menu_.x = W * 0.5f + u * 0.12f;
        ff_.x = W * 0.5f;
        rew_.x = W * 0.5f - u * 0.12f;
    }
    return game;
}

uint32_t TouchControls::keysAt(float x, float y) const {
    uint32_t k = 0;
    // D-pad: 8-way by angle, generous outer radius so thumbs can slide.
    if (inside(x, y, dpad_.x, dpad_.y, dpad_.r * 1.5f)) {
        float dx = x - dpad_.x, dy = y - dpad_.y;
        if (std::hypot(dx, dy) > dpad_.r * 0.15f) {
            float ang = std::atan2(-dy, dx) * 180.0f / 3.14159265f;  // 0 = right, 90 = up
            if (ang < 0) ang += 360.0f;
            int sector = static_cast<int>((ang + 22.5f) / 45.0f) % 8;
            static const uint32_t map[8] = {
                KeyRight, KeyRight | KeyUp, KeyUp, KeyUp | KeyLeft,
                KeyLeft, KeyLeft | KeyDown, KeyDown, KeyDown | KeyRight};
            k |= map[sector];
        }
        return k;
    }
    // A and B: touching between them presses both (like a real thumb).
    bool hitA = inside(x, y, a_.x, a_.y, a_.r * 1.35f);
    bool hitB = inside(x, y, b_.x, b_.y, b_.r * 1.35f);
    if (hitA) k |= KeyA;
    if (hitB) k |= KeyB;
    if (inside(x, y, l_.x, l_.y, l_.r * 1.4f)) k |= KeyL;
    if (inside(x, y, r_.x, r_.y, r_.r * 1.4f)) k |= KeyR;
    if (inside(x, y, start_.x, start_.y, start_.r * 1.5f)) k |= KeyStart;
    if (inside(x, y, select_.x, select_.y, select_.r * 1.5f)) k |= KeySelect;
    return k;
}

TouchControls::Action TouchControls::handleEvent(const SDL_Event& e, float W, float H) {
    switch (e.type) {
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_MOTION: {
        visible_ = true;
        float x = e.tfinger.x * W, y = e.tfinger.y * H;
        // = and >> act when the finger lifts: if the menu opened on touch-down,
        // the same tap would land on whatever menu button appears under it.
        if (e.type == SDL_EVENT_FINGER_DOWN) {
            if (inside(x, y, menu_.x, menu_.y, menu_.r * 1.4f)) {
                tapping_[e.tfinger.fingerID] = ActMenu;
                return None;
            }
            if (rewShown_ && inside(x, y, rew_.x, rew_.y, rew_.r * 1.4f)) {
                rewFingers_.insert(e.tfinger.fingerID);
                return None;
            }
            if (ffShown_ && inside(x, y, ff_.x, ff_.y, ff_.r * 1.4f)) {
                tapping_[e.tfinger.fingerID] = ActFastForward;
                return None;
            }
        }
        if (tapping_.count(e.tfinger.fingerID) || rewFingers_.count(e.tfinger.fingerID)) break;
        fingers_[e.tfinger.fingerID] = keysAt(x, y);
        break;
    }
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED: {
        fingers_.erase(e.tfinger.fingerID);
        rewFingers_.erase(e.tfinger.fingerID);
        auto t = tapping_.find(e.tfinger.fingerID);
        if (t != tapping_.end()) {
            Action a = static_cast<Action>(t->second);
            tapping_.erase(t);
            if (e.type == SDL_EVENT_FINGER_UP) return a;
        }
        break;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        setVisible(false);  // a controller is in use; get out of the way
        break;
    default:
        break;
    }
    return None;
}

uint32_t TouchControls::keys() const {
    uint32_t k = 0;
    for (const auto& [id, keys] : fingers_) k |= keys;
    return k;
}

void TouchControls::draw(ImDrawList* dl, bool showLR) const {
    if (!visible_) return;
    const uint32_t held = keys();
    const ImU32 fill = IM_COL32(255, 255, 255, 40), on = IM_COL32(255, 255, 255, 120);
    const ImU32 edge = IM_COL32(255, 255, 255, 110), text = IM_COL32(255, 255, 255, 200);

    auto button = [&](const Circle& c, const char* label, bool pressed) {
        dl->AddCircleFilled({c.x, c.y}, c.r, pressed ? on : fill, 32);
        dl->AddCircle({c.x, c.y}, c.r, edge, 32, 2.0f);
        ImVec2 ts = ImGui::CalcTextSize(label);
        dl->AddText({c.x - ts.x / 2, c.y - ts.y / 2}, text, label);
    };

    // D-pad as a plus shape
    const float r = dpad_.r, t = r * 0.36f;
    auto arm = [&](float x0, float y0, float x1, float y1, uint32_t key) {
        dl->AddRectFilled({x0, y0}, {x1, y1}, (held & key) ? on : fill, 6.0f);
        dl->AddRect({x0, y0}, {x1, y1}, edge, 6.0f, 0, 2.0f);
    };
    const float cx = dpad_.x, cy = dpad_.y;
    arm(cx - t, cy - r, cx + t, cy - t, KeyUp);
    arm(cx - t, cy + t, cx + t, cy + r, KeyDown);
    arm(cx - r, cy - t, cx - t, cy + t, KeyLeft);
    arm(cx + t, cy - t, cx + r, cy + t, KeyRight);
    dl->AddRectFilled({cx - t, cy - t}, {cx + t, cy + t}, fill);

    button(a_, "A", held & KeyA);
    button(b_, "B", held & KeyB);
    if (showLR) {
        button(l_, "L", held & KeyL);
        button(r_, "R", held & KeyR);
    }
    button(select_, "SEL", held & KeySelect);
    button(start_, "START", held & KeyStart);
    button(menu_, "=", false);
    if (ffShown_) button(ff_, ">>", false);
    if (rewShown_) button(rew_, "<<", rewinding());
}

}  // namespace pl
