# SE Launcher

**SE Launcher** (*Source Engine Launcher*) is a small, frameless Windows
launcher for the **Source Advanced V1** Counter-Strike: Source build
(`@PowerSiderS`). It replaces the old `launcher.bat`: it checks for launcher and
game updates on boot, shows what changed, lets you configure the launch, and
then starts `hl2_launcher.exe`.

Written in **C++17**, with the UI in **[RmlUi 5.1](https://github.com/mikke89/RmlUi)**
drawn by a hand-written **Direct3D 11** backend. The window is a frameless
890×500 panel that runs on **Windows 7 SP1 → Windows 11**.

## Features

- **Boot check in two phases** (launcher update, then game files) with a spinner,
  status line and an automatic install; **PLAY** stays disabled until it is done.
- **Updates tab** — a date-ordered changelog of every entry.
- **Settings tab** — resolution presets *plus* custom width × height, DirectX
  level, language (**EN / ZH / PT / RU**), developer console, windowed mode, the
  install folder, and free-form extra launch arguments.
- **Background** — the static photo banner, or a **looping `.mp4` with sound**
  (toggleable on the fly). Missing files or DLLs silently fall back to the photo.
- **PLAY** spawns the game, minimizes the launcher, and restores it on exit.

## Dependencies

| Dependency | Version | Role |
| ---------- | ------- | ---- |
| [RmlUi](https://github.com/mikke89/RmlUi) | **5.1** (MIT) | UI engine, built as a static library |
| [FreeType](https://freetype.org) | **2.13.3** (FTL/GPLv2) | Font engine, built static into `third_party/prefix` |
| [FFmpeg](https://ffmpeg.org) | **9.0** LGPL **shared** (BtbN) | Background video/audio; DLLs are late-bound with `LoadLibraryW`, never linked |
| Direct3D 11 / WIC / WASAPI | OS | Rendering, images, audio — all built into Windows |

Third-party sources and binaries are **not** tracked — see `.gitignore`. One
script fetches all of them.

## Building

**Requirements:** Visual Studio 2017 or newer (C++ desktop workload), CMake
≥ 3.16 (4.x supported) and a Windows 10 SDK.

```bat
:: 1. fetch RmlUi, FreeType and FFmpeg (clones sources + builds FreeType)
powershell -ExecutionPolicy Bypass -File scripts\get_dependencies.ps1

:: 2. configure and build
cmake -S . -B build/launcher -G "Visual Studio 15 2017" -A x64
cmake --build build/launcher --config Release
```

Output: **`build/launcher/Release/SELauncher.exe`**, with a `SELauncher/` resource
folder (UI + FFmpeg DLLs) next to it. If `SE_GAME_DIR` points at a folder that
contains `hl2_launcher.exe` (it defaults to the sibling game folder), the build
also installs the launcher there.

Use `-Generator "Visual Studio 17 2022"` (or `16 2019`) with newer toolsets — the
FreeType build and the launcher must use the same generator.

## Project layout

```
SELauncher/
├─ CMakeLists.txt              root build (RmlUi + FreeType + launcher target)
├─ src/                        launcher sources
│  ├─ App.*                    UI logic: tabs, update flow, settings, PLAY
│  ├─ Config.*                 settings model + JSON load/save
│  ├─ Updates.*                update database and version compare
│  ├─ Launch.*                 spawns and tracks hl2_launcher.exe
│  ├─ VideoPlayer.*            FFmpeg + WASAPI looping video background
│  ├─ RenderInterface_D3D11.*  Direct3D 11 render interface (incl. WIC images)
│  └─ main.cpp                 window, input, main loop
├─ resources/
│  ├─ icon.ico                 app / window icon
│  └─ ui/                      index.rml, launcher.css, fonts, art, background.mp4
├─ scripts/get_dependencies.ps1
├─ third_party/                RmlUi, FreeType, FFmpeg (fetched, gitignored)
└─ .github/workflows/build.yml GitHub Actions build
```

## License / credits

- Application and UI code: original work in this repository.
- **RmlUi** — MIT · **FreeType** — FTL / GPLv2 · **FFmpeg** — LGPL 2.1+
  (only the shared runtime DLLs are bundled; nothing is linked against them).
