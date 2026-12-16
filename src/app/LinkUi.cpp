// Link cable: host or join an online session with a code, then play with
// every console emulated on this device (see link/LinkSession.h).
// PC: a normal window plus a "Link" menu. Phone: full-screen pages and a
// link-specific game menu.
#include "app/App.h"

#include <algorithm>
#include <chrono>
#include <future>

#include <imgui.h>

#include <string>

#if defined(PL_BRICK)
#include <linux/wireless.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#endif

namespace pl {

namespace {
constexpr uint64_t kNs = 1'000'000'000ull;

#if defined(PL_BRICK)
// The Brick's Wi-Fi dozes between packets to save power, which adds up to a few
// hundred ms to every button exchange. Keep it awake while a link session runs.
void brickWifiPowerSave(bool on) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return;
    for (const char* ifname : {"wlan0", "wlan1"}) {
        iwreq req;
        std::memset(&req, 0, sizeof(req));
        std::strncpy(req.ifr_name, ifname, IFNAMSIZ - 1);
        req.u.power.disabled = on ? 0 : 1;
        if (!on) req.u.power.flags = IW_POWER_ON;
        const int rc = ioctl(fd, SIOCSIWPOWER, &req);
        SDL_Log("wifi: %s power saving %s (%s)", ifname, on ? "on" : "off", rc == 0 ? "ok" : std::strerror(errno));
    }
    close(fd);
    // Newer drivers only listen to nl80211; use iw when the system has it.
    std::system(on ? "iw dev wlan0 set power_save on >/dev/null 2>&1"
                   : "iw dev wlan0 set power_save off >/dev/null 2>&1");
}
#endif
// Game Boy and GBA both refresh at 4194304 / 70224 Hz.
constexpr double kLinkFps = 4194304.0 / 70224.0;
}  // namespace

bool App::button(const char* label, float widthFrac) {
    return mobile_ ? bigButton(label, widthFrac) : ImGui::Button(label);
}

bool App::linkBusy() const {
    auto s = link_.state();
    return s == LinkSession::State::Connecting || s == LinkSession::State::Lobby ||
           s == LinkSession::State::Transferring;
}

void App::openLinkPage() {
    if (link_.state() == LinkSession::State::Ended) {
        link_.leave();
        linkEnded_.clear();
    }
    if (!playerName_[0]) SDL_strlcpy(playerName_, "Player", sizeof(playerName_));
    showLink_ = true;
    showMenu_ = mobile_ ? false : showMenu_;
}

void App::linkStart(LinkHow how) {
    if (!core_.loaded()) return;
    size_t size = 0;
    void* rom = SDL_LoadFile(core_.romPath().c_str(), &size);
    if (!rom) {
        linkEnded_ = "Can't read this game's file.";
        return;
    }
    pushNow();  // the cloud has the save we start from
    LinkGame g;
    g.rom.assign(static_cast<uint8_t*>(rom), static_cast<uint8_t*>(rom) + size);
    SDL_free(rom);
    g.save = core_.saveData();
    g.crc = core_.romCrc32();
    g.gba = core_.system() == System::GBA;
    g.title = core_.title().empty() ? fileName(core_.romPath()) : core_.title();
    linkRomPath_ = core_.romPath();
    linkSavePath_ = core_.savePath();
    linkLastSave_ = g.save;
    linkEnded_.clear();
    paused_ = true;  // the game waits while we're in the lobby, so its save can't change
    saveSettings();
    std::string server = serverUrl();
    if (const char* dbg = SDL_getenv("PL_DEBUG_LINK_SERVER")) server = dbg;  // local test server
    nearby_.clear();
    if (how == LinkHow::HostOnline) link_.host(server, playerName_, updater::currentBuild(), std::move(g));
    else if (how == LinkHow::HostWifi) link_.hostLan(server, playerName_, updater::currentBuild(), std::move(g));
    else link_.join(server, linkCode_, playerName_, updater::currentBuild(), std::move(g));
}

void App::pollNearby() {
    if (nearbyFut_.valid() &&
        nearbyFut_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        nearby_ = nearbyFut_.get();
    }
    const auto st = link_.state();
    const bool looking = showLink_ && core_.loaded() && (st == LinkSession::State::Idle || st == LinkSession::State::Ended);
    if (!looking || nearbyFut_.valid()) return;
    const uint64_t now = SDL_GetTicksNS();
    if (now < nearbyNextNs_) return;
    nearbyNextNs_ = now + 4 * kNs;
    std::string server = serverUrl();
    if (const char* dbg = SDL_getenv("PL_DEBUG_LINK_SERVER")) server = dbg;
    nearbyFut_ = std::async(std::launch::async, [server] { return LinkSession::nearby(server, nullptr); });
}

void App::cancelLink() {
    link_.leave();
    if (core_.loaded()) {
        paused_ = false;
        nextFrameNs_ = SDL_GetTicksNS();
    }
}

// Called every loop: network, plus what happens when the session changes state.
void App::pollLink() {
    link_.update();
    auto now = link_.state();
    if (now != linkPrev_) {
        SDL_Log("link: state %d -> %d %s%s", int(linkPrev_), int(now), link_.error().c_str(),
                now == LinkSession::State::Playing && link_.engine().wirelessAdapter() ? " (Wireless Adapter)" : "");
#if defined(PL_BRICK)
        {
            const bool wasIdle = linkPrev_ == LinkSession::State::Idle || linkPrev_ == LinkSession::State::Ended;
            const bool isIdle = now == LinkSession::State::Idle || now == LinkSession::State::Ended;
            if (wasIdle != isIdle) brickWifiPowerSave(isIdle);
        }
#endif
        if (now == LinkSession::State::Playing) {
            // The engine has every console now; ours comes back after the session.
            core_.unload();
            if (audio_) SDL_ClearAudioStream(audio_);
            link_.engine().setAudioRate(audioRate_);
            showLink_ = false;
            showMenu_ = !mobile_ && showMenu_;
            nextFrameNs_ = SDL_GetTicksNS();
            linkNextSaveNs_ = SDL_GetTicksNS() + 15 * kNs;
            toast("Linked! Have fun.");
        } else if (now == LinkSession::State::Ended) {
            linkEnded_ = link_.error();
            if (linkPrev_ == LinkSession::State::Playing) {
                finishLink();
            } else if (core_.loaded()) {
                paused_ = false;
            }
            showLink_ = true;
        }
        linkPrev_ = now;
    }
    if (SDL_getenv("PL_DEBUG_AUTOSTART") && link_.canStart(nullptr)) link_.start();  // headless tests
    if (link_.state() == LinkSession::State::Lobby && link_.isHost() && SDL_getenv("PL_DEBUG_CODE_FILE")) {
        static bool written = false;
        if (!written) written = SDL_SaveFile(SDL_getenv("PL_DEBUG_CODE_FILE"), link_.code().c_str(), 6);
    }
    // Leaving the page (Back) before the game starts leaves the session.
    if (!showLink_ && linkBusy()) cancelLink();
}

void App::stepLink() {
    uint64_t now = SDL_GetTicksNS();
    // Keep in step with the other players: run a little slower when ahead of
    // them and a little faster when behind (at most a few percent, which
    // nobody notices), so their buttons are always here in time.
    // Within a frame either way is normal (measuring isn't exact), so leave it.
    double adv = std::clamp(link_.clockAdvantage(), -4.0, 4.0);
    double off = adv > 1.0 ? adv - 1.0 : adv < -1.0 ? adv + 1.0 : 0.0;
    double speed = 1.0 - off * 0.02;
    const uint64_t frameNs = static_cast<uint64_t>(kNs / (kLinkFps * speed));
    if (now < nextFrameNs_) return;
    if (now - nextFrameNs_ > frameNs * 8) nextFrameNs_ = now;  // way behind (window dragged?): skip ahead
    // While the phone menu covers the game, keep playing with no buttons held:
    // pausing here would freeze everyone else's game too.
    uint16_t keys = (mobile_ && showMenu_) ? 0 : static_cast<uint16_t>(input_.keys() | touch_.keys());
    // Catch up if this loop ran late (a slow frame shouldn't slow everyone down).
    // The frames themselves run while this frame's picture is put on the
    // screen (see render), so emulating and drawing overlap.
    runLinkTicks();  // any left over (nothing was drawn last time)
    for (int i = 0; i < 3 && now >= nextFrameNs_; ++i) {
        ++linkPendingTicks_;
        nextFrameNs_ += frameNs;
    }
    linkPendingKeys_ = keys;
    linkWaitSinceNs_ = link_.waiting() ? (linkWaitSinceNs_ ? linkWaitSinceNs_ : now) : 0;

    int16_t buf[4096 * 2];
    size_t n = link_.engine().readAudio(buf, 4096);
    if (audio_ && n && SDL_GetAudioStreamQueued(audio_) <= audioRate_ / 10 * 4) {
        SDL_PutAudioStreamData(audio_, buf, static_cast<int>(n * 4));
    }

    if (now >= linkNextSaveNs_) {
        linkNextSaveNs_ = now + 15 * kNs;
        writeLinkSave(false);
    }

    // A line in the log every 10 s, so a report of a dropped link can be traced.
    if (now >= linkNextLogNs_ || link_.desynced() != linkLoggedDesync_) {
        linkNextLogNs_ = now + 10 * kNs;
        linkLoggedDesync_ = link_.desynced();
        std::string pings;
        for (const auto& p : link_.peers()) pings += " " + p.name + "=" + std::to_string(p.pingMs) + "ms";
        SDL_Log("link: frame %u, delay %d, ahead %.1f, waiting %s, %s, ping%s",
                link_.engine().frame(link_.localPlayer()), link_.inputDelay(), link_.clockAdvantage(),
                link_.waiting() ? "yes" : "no", link_.desynced() ? "OUT OF SYNC" : "in sync", pings.c_str());
    }
}

// Runs the frames stepLink asked for. Called on a worker thread from render()
// while the main thread puts the last picture on the screen, or right away.
void App::runLinkTicks() {
    if (!linkPendingTicks_) return;
    const uint64_t t0 = SDL_GetTicksNS();
    for (; linkPendingTicks_ > 0; --linkPendingTicks_) {
        if (!linkPlaying()) {
            linkPendingTicks_ = 0;
            break;
        }
        link_.tick(linkPendingKeys_);
    }
    linkTickNs_ += SDL_GetTicksNS() - t0;
}

// Writes this device's console save back to the game's save file (only if it changed).
void App::writeLinkSave(bool backup) {
    std::vector<uint8_t> s = link_.localSave();
    if (s.empty() || s == linkLastSave_ || linkSavePath_.empty()) return;
    if (backup) backupFile(linkSavePath_);
    SDL_SaveFile(linkSavePath_.c_str(), s.data(), s.size());
    linkLastSave_ = std::move(s);
}

// Ends the session: keeps what happened in the game (trades!) and brings the
// normal single-player game back.
void App::finishLink() {
    writeLinkSave(true);
    std::string why = linkEnded_;
    link_.leave();
    linkPrev_ = LinkSession::State::Idle;
    linkConfirmLeave_ = false;
    if (audio_) SDL_ClearAudioStream(audio_);
    if (!linkRomPath_.empty()) openRom(linkRomPath_);  // also syncs the new save to the cloud
    linkEnded_ = why;
    if (!why.empty()) {
        link_.leave();
        showLink_ = true;
    }
}

// Small notes over the game while linked.
void App::drawLinkStatus() {
    if (!linkPlaying()) return;
    std::string msg;
    bool bad = false;
    if (link_.desynced()) {
        msg = "The games are out of sync. Leave the session and link again.";
        bad = true;
    } else if (linkWaitSinceNs_ && SDL_GetTicksNS() - linkWaitSinceNs_ > kNs / 2) {
        msg = "Waiting for the other players...";
    }
    if (msg.empty()) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x / 2, vp->WorkPos.y + 10), ImGuiCond_Always,
                            ImVec2(0.5f, 0));
    ImGui::SetNextWindowBgAlpha(0.75f);
    ImGui::Begin("##linkstatus", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    if (bad) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.4f, 1.0f));
    ImGui::TextUnformatted(msg.c_str());
    if (bad) ImGui::PopStyleColor();
    ImGui::End();
}

// Phone: the game menu while linked (no save states or speed: everyone plays in step).
void App::drawLinkMenu() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::SetNextWindowBgAlpha(0.97f);
    ImGui::Begin("##linkmenu", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::TextDisabled("Link session %s", link_.code().c_str());
    ImGui::TextWrapped("The game keeps running for the others while this menu is open.");
    ImGui::Spacing();
    if (bigButton("Resume")) showMenu_ = false;
    ImGui::SeparatorText("Players");
    for (const auto& p : link_.peers()) {
        ImGui::BulletText("%s%s", p.name.c_str(), p.slot == link_.mySlot() ? " (you)" : "");
    }
    ImGui::Spacing();
    if (!linkConfirmLeave_) {
        if (bigButton("Leave session")) linkConfirmLeave_ = true;
    } else {
        ImGui::TextWrapped("This ends the session for everyone. Save in the game first if you want to keep "
                           "what happened.");
        if (bigButton("Yes, leave", 0.5f)) {
            linkEnded_.clear();
            finishLink();
            showMenu_ = false;
        }
        ImGui::SameLine();
        if (bigButton("Stay", 1.0f)) linkConfirmLeave_ = false;
    }
    if (bigButton("Help")) showAbout_ = true;
    ImGui::End();
}

void App::drawLinkPage() {
    if (!showLink_) return;
    if (!beginPage(mobile_ ? "Link with friends" : "Link cable", &showLink_)) return;
    const auto state = link_.state();
    const float wrap = mobile_ ? 0.0f : 420 * ImGui::GetIO().FontGlobalScale;
    ImGui::PushTextWrapPos(wrap > 0 ? ImGui::GetCursorPosX() + wrap : 0.0f);  // 0 = window edge

    if (!linkEnded_.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.6f, 0.4f, 1.0f));
        ImGui::TextWrapped("%s", linkEnded_.c_str());
        ImGui::PopStyleColor();
        ImGui::Spacing();
    }

    if (state == LinkSession::State::Idle || state == LinkSession::State::Ended) {
        if (!core_.loaded()) {
            ImGui::TextWrapped("Open the game you want to play together first.");
        } else {
            std::string title = core_.title().empty() ? fileName(core_.romPath()) : core_.title();
            ImGui::TextWrapped("Trade and battle with friends anywhere, as if your consoles were linked with a "
                               "cable. Everyone opens their own game; one of you hosts and the others join "
                               "with the code.");
            ImGui::Spacing();
            ImGui::TextDisabled("Your game: %s", title.c_str());
            if (mobile_) ImGui::TextUnformatted("Your name");
            ImGui::SetNextItemWidth(mobile_ ? -1.0f : 220 * ImGui::GetIO().FontGlobalScale);
            if (handheld_) textField("Your name", "##name", playerName_, sizeof(playerName_));
            else ImGui::InputText(mobile_ ? "##name" : "Your name", playerName_, sizeof(playerName_));
            ImGui::Spacing();
            // Words for this kind of device: a PC may well be on a cable, not Wi-Fi.
            const char* here = mobile_ ? "this Wi-Fi" : "this network";
            if (button("Host a game")) linkStart(LinkHow::HostOnline);
            if (!mobile_) ImGui::SameLine();
            if (button(mobile_ ? "Host on this Wi-Fi" : "Host on this network")) linkStart(LinkHow::HostWifi);
            ImGui::TextDisabled("Everyone together at home? Hosting on %s is faster.", here);
            ImGui::Spacing();

            pollNearby();
            if (!nearby_.empty()) {
                ImGui::SeparatorText(mobile_ ? "Games on this Wi-Fi" : "Games on this network");
                const bool gba = core_.system() == System::GBA;
                for (const auto& n : nearby_) {
                    std::string label = "Join " + n.name + (n.title.empty() ? "" : " (" + n.title + ")") + "##" + n.code;
                    const bool fits = n.gba == gba;  // GBA links with GBA, Game Boy with Game Boy Color
                    ImGui::BeginDisabled(!fits);
                    if (button(label.c_str())) {
                        SDL_strlcpy(linkCode_, n.code.c_str(), sizeof(linkCode_));
                        linkStart(LinkHow::Join);
                    }
                    ImGui::EndDisabled();
                    if (!fits) ImGui::TextDisabled(gba ? "  That's a Game Boy game." : "  That's a GBA game.");
                }
                ImGui::Spacing();
            }
            ImGui::SeparatorText("Join a friend");
            if (mobile_) ImGui::TextUnformatted("Code from the host");
            ImGui::SetNextItemWidth(mobile_ ? -1.0f : 120 * ImGui::GetIO().FontGlobalScale);
            if (handheld_) {
                TextKind code;
                code.upperOnly = true;
                textField("Code from the host", "##code", linkCode_, sizeof(linkCode_), code);
            } else {
                ImGui::InputText(mobile_ ? "##code" : "Code", linkCode_, sizeof(linkCode_),
                                 ImGuiInputTextFlags_CharsUppercase | ImGuiInputTextFlags_CharsNoBlank);
            }
            if (!mobile_) ImGui::SameLine();
            ImGui::BeginDisabled(std::string(linkCode_).size() != 6);
            if (button("Join")) linkStart(LinkHow::Join);
            ImGui::EndDisabled();
            ImGui::Spacing();
            ImGui::TextDisabled(core_.system() == System::GBA
                                    ? "GBA games link up to 4 players. Everyone needs a GBA game."
                                    : "Game Boy and Game Boy Color games link 2 players.");
            ImGui::TextDisabled("Your save is sent to the other players for this session only. They don't "
                                "keep it, and only your own game changes your save.");
        }
    } else if (state == LinkSession::State::Connecting) {
        ImGui::TextUnformatted("Connecting...");
        if (button("Cancel")) showLink_ = false;
    } else if (state == LinkSession::State::Lobby) {
        if (link_.isHost() && link_.lan()) {
            ImGui::TextWrapped(mobile_ ? "Friends on this Wi-Fi will see your game under Games on this Wi-Fi. "
                                         "They can also type this code:"
                                       : "Friends on this network will see your game in their Link window. "
                                         "They can also type this code:");
            ImGui::SetWindowFontScale(2.2f);
            ImGui::TextUnformatted(link_.code().c_str());
            ImGui::SetWindowFontScale(1.0f);
#if defined(_WIN32)
            ImGui::TextDisabled("If Windows asks, allow PocketLink on private networks so friends can connect.");
#endif
        } else if (link_.isHost()) {
            ImGui::TextUnformatted("Send this code to your friends:");
            ImGui::SetWindowFontScale(2.2f);
            ImGui::TextUnformatted(link_.code().c_str());
            ImGui::SetWindowFontScale(1.0f);
            if (!mobile_) ImGui::SameLine();
            if (!handheld_ && button("Copy code")) {
                SDL_SetClipboardText(link_.code().c_str());
                toast("Code copied");
            }
        } else {
            ImGui::Text(link_.lan() ? "Joined %s on this %s" : "Joined %s", link_.code().c_str(),
                        mobile_ ? "Wi-Fi" : "network");
        }
        ImGui::SeparatorText("Players");
        for (const auto& p : link_.peers()) {
            std::string line = p.name + (p.slot == link_.mySlot() ? " (you)" : "");
            line += p.hasHello ? "  -  " + p.title : "  -  ...";
            if (p.slot != link_.mySlot() && p.pingMs >= 0)
                line += "  (" + std::to_string(p.pingMs) + " ms)";
            ImGui::BulletText("%s", line.c_str());
        }
        ImGui::Spacing();
        bool allGba = true;
        for (const auto& p : link_.peers()) allGba = allGba && p.hasHello && p.gba;
        if (link_.isHost() && allGba) {
            bool wireless = link_.wireless();
            if (ImGui::Checkbox("Wireless Adapter", &wireless)) link_.setWireless(wireless);
            ImGui::TextDisabled(wireless ? "Everyone's game gets a Wireless Adapter instead of a link cable. In Pokemon "
                                           "FireRed, LeafGreen and Emerald, that opens the Union Room."
                                         : "Plug a Wireless Adapter into everyone's game instead of a link cable "
                                           "(Pokemon FireRed, LeafGreen and Emerald: Union Room).");
            ImGui::Spacing();
        }
        if (link_.isHost()) {
            std::string why;
            bool ok = link_.canStart(&why);
            if (!why.empty()) ImGui::TextWrapped("%s", why.c_str());
            ImGui::BeginDisabled(!ok);
            if (button("Start")) link_.start();
            ImGui::EndDisabled();
            if (!mobile_) ImGui::SameLine();
        } else {
            ImGui::TextWrapped("Waiting for the host to start...");
        }
        if (button("Leave")) showLink_ = false;
    } else if (state == LinkSession::State::Transferring) {
        ImGui::TextUnformatted("Getting everyone's game and save...");
        ImGui::ProgressBar(link_.transferProgress(), ImVec2(mobile_ ? -1.0f : 300 * ImGui::GetIO().FontGlobalScale, 0));
        if (button("Cancel")) showLink_ = false;
    } else if (state == LinkSession::State::Playing) {
        ImGui::Text(link_.lan() ? "Linked on this %s: session %s" : "Linked: session %s",
                    link_.lan() ? (mobile_ ? "Wi-Fi" : "network") : link_.code().c_str(), link_.code().c_str());
        if (link_.engine().wirelessAdapter()) ImGui::TextDisabled("Wireless Adapter plugged in");
        if (button("Leave session")) {
            linkEnded_.clear();
            finishLink();
            showLink_ = false;
        }
    }
    ImGui::PopTextWrapPos();
    ImGui::End();
}

}  // namespace pl
