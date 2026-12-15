# PocketLink

A personal Game Boy / Game Boy Color / Game Boy Advance emulator for
Windows (x64 and Arm64) and Android, with link-cable play between devices
(same Wi-Fi or over the internet) and save sync so you can resume on another device.

Emulation is done by [mGBA](https://mgba.io) (MPL-2.0); this project is the app around it.

## Status

| Milestone | State |
|---|---|
| M1 Desktop player (Windows x64/Arm64) | in progress |
| M2 Android app | planned |
| M3 Save sync (Google Drive) | planned |
| M4 Link cable: same Wi-Fi and internet (join code) | planned |
| M5 Polish: 4-player GBA, shaders, cheats, rewind | planned |

## Controls (desktop)

| Console | Keyboard | Gamepad |
|---|---|---|
| D-pad | Arrow keys | D-pad / left stick |
| A / B | X / Z | Right / bottom face button |
| L / R | A / S | Shoulders |
| Start / Select | Enter / Backspace | Start / Back |

Tab (hold) or R3 = fast-forward · F5 / F8 = save / load state · Shift+1..9 = state slot ·
F11 = fullscreen · Esc = show/hide menu · Ctrl+O open · Ctrl+P pause · Ctrl+R reset.
You can also drop a ROM file onto the window.

## Where files live

Windows: `%APPDATA%\PocketLink\PocketLink\`

- `saves/` battery saves (`<rom name>.sav`), the folder that gets synced
- `states/` save states
- `bios/` optional real BIOS files: `gba_bios.bin`, `gb_bios.bin`, `gbc_bios.bin`.
  Without them mGBA's built-in BIOS replacement is used, which works for nearly all games.

No ROMs or BIOS files are included. Use dumps of games you own.

## Building

```
git clone --recursive <repo>
cmake -S . -B build              # add -A ARM64 for Windows on Arm (Snapdragon, RTX Spark)
cmake --build build --config Release
```

CI (GitHub Actions) builds Windows x64 and Arm64 on every push; download them from the
run's artifacts.

## Layout

- `src/core/` platform-independent wrapper around libmgba (shared with Android)
- `src/app/` desktop app: SDL3 + Dear ImGui
- `site/` download website, served by the sync server at its root (`/`); `/download/<platform>` always gives the latest install file
- `tests/` headless core smoke test
- `external/` mGBA 0.10.5, SDL 3.4, Dear ImGui (git submodules)
