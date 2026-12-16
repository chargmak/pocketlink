// Draws a game picture and a menu screen through GlesOutput off-screen and
// checks the pixels that come back. Skips (exit 0) when no GPU libraries.
#include <cstdio>
#include <string>
#include <vector>

#include "app/GlesOutput.h"

#include <imgui.h>

static int fails = 0;
static void check(bool ok, const char* what) {
    std::printf("%s: %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++fails;
}

int main() {
    pl::GlesOutput gl;
    std::string err;
    if (!gl.open(true, &err)) {
        std::printf("skipped: %s\n", err.c_str());
        return 0;
    }
    const int W = gl.width(), H = gl.height();
    check(W == 1024 && H == 768, "surface is 1024x768");
    std::vector<uint32_t> out(static_cast<size_t>(W) * H);

    // GBA picture (mGBA's 0x00BBGGRR): left half red, right half blue, top-left pixel green.
    std::vector<uint32_t> game(240 * 160);
    for (int y = 0; y < 160; ++y)
        for (int x = 0; x < 240; ++x) game[y * 240 + x] = x < 120 ? 0x000000FF : 0x00FF0000;
    game[0] = 0x0000FF00;
    gl.drawGame(game.data(), 240, 160);
    gl.readPixels(out.data());
    // Scale 4 -> 960x640 at (32, 64).
    auto px = [&](int x, int y) { return out[static_cast<size_t>(y) * W + x] & 0xFFFFFF; };
    check(px(0, 0) == 0x000000, "border is black");
    check(px(32, 64) == 0x00FF00 && px(35, 67) == 0x00FF00, "top-left game pixel is green, 4x4");
    check(px(36, 64) == 0xFF0000, "left half is red");
    check(px(32 + 959, 64 + 639) == 0x0000FF, "right half is blue");
    check(px(32 + 960, 64 + 639) == 0x000000 && px(32, 64 + 640) == 0x000000, "nothing outside the picture");
    // Second frame through the update path.
    game[0] = 0x00FFFFFF;
    gl.drawGame(game.data(), 240, 160);
    gl.readPixels(out.data());
    check(px(33, 65) == 0xFFFFFF, "next frame shows the change");

    // LCD grid: the last of every 4 rows/columns is darker.
    for (auto& p : game) p = 0x00FFFFFF;
    gl.drawGame(game.data(), 240, 160, 2);
    gl.readPixels(out.data());
    check(px(32, 64) == 0xFFFFFF && px(35, 64) != 0xFFFFFF && (px(35, 64) & 0xFF) > 0x80, "LCD grid line between pixels");
    // Smooth: a red/blue edge blends.
    for (int y = 0; y < 160; ++y)
        for (int x = 0; x < 240; ++x) game[y * 240 + x] = x < 120 ? 0x000000FF : 0x00FF0000;
    gl.drawGame(game.data(), 240, 160, 1);
    gl.readPixels(out.data());
    const uint32_t mid = px(32 + 480, 300);
    check((mid >> 16) > 0x10 && (mid & 0xFF) > 0x10, "smooth blends the edge");
    gl.drawGame(game.data(), 240, 160, 0);
    gl.readPixels(out.data());
    check(px(32 + 480, 300) == 0x0000FF && px(32 + 479, 300) == 0xFF0000, "sharp again after smooth");

    // Menu screen in XRGB8888.
    std::vector<uint32_t> ui(static_cast<size_t>(W) * H, 0x00112233);
    ui[0] = 0x00FF8000;
    gl.drawScreen(ui.data(), W, H, W * 4);
    gl.readPixels(out.data());
    check(px(500, 500) == 0x112233, "menu colours are right");
    check(px(0, 0) == 0xFF8000, "menu top-left pixel is in place");

    // A whole frame with the menus drawn by the GPU: game at a given place,
    // then a Dear ImGui window (font texture created on the fly) on top.
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(float(W), float(H));
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    for (auto& p : game) p = 0x0000FF00;  // green game
    for (int frame = 0; frame < 3; ++frame) {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(600, 400));
        ImGui::SetNextWindowSize(ImVec2(300, 200));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(1, 0, 0, 1));
        ImGui::Begin("Menu", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoDecoration);
        ImGui::TextUnformatted("Hello");
        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::Render();
        gl.drawFrame(game.data(), 240, 160, 0, 32, 64, 480, 320, ImGui::GetDrawData());
    }
    gl.readPixels(out.data());
    check(px(40, 70) == 0x00FF00, "game drawn where asked");
    check(px(32 + 480, 64) == 0x000000, "only there");
    check(px(880, 580) == 0xFF0000, "menu window drawn on top");
    bool text = false;
    for (int y = 400; y < 440 && !text; ++y)
        for (int x = 600; x < 680; ++x) text |= (px(x, y) & 0xFF00) > 0x8000;  // light text on red
    check(text, "menu text is drawn with the font texture");
    gl.releaseUiTextures();
    ImGui::DestroyContext();

    gl.close();
    std::printf("%d failure(s)\n", fails);
    return fails ? 1 : 0;
}
