# SE Launcher

**SE Launcher** (*Source Engine Launcher*) is a small, frameless Windows
launcher for **Source Advanced V1**. Distribute one file: `PreLauncher.exe`.
It contains the setup UI and a compressed copy of `SELauncher.exe`, its asset
DLL, and the FFmpeg runtime. Setup extracts those files to the chosen folder,
writes a fresh configuration, and can create a "Source Advanced" desktop
shortcut. The installed launcher checks for launcher and game updates on boot,
shows what changed, lets you configure the launch, and starts `hl2_launcher.exe`.

Written in **C++17**, with the UI in **[RmlUi 5.1](https://github.com/mikke89/RmlUi)**
drawn by a hand-written **Direct3D 11** backend. The window is a frameless
890×500 panel that runs on **Windows 7 SP1 → Windows 11**.

## Features

- **Pre-launcher** — a single-file installer: pick a folder, check it is
  writable and has space for the launcher payload, then install and optionally
  create the **"Source Advanced"** desktop shortcut. No adjacent launcher EXE
  or resource folder is needed.
- **Boot check in two phases** (launcher update, then game files) with a spinner,
  status line and an automatic install; **PLAY** stays disabled until it is done.
- **Updates tab** — a date-ordered changelog of every entry. Entries newer than
  the installed version carry a green-outlined **NEW** badge that disappears once
  you open that date's notes (and stays gone across restarts).
- **Settings tab** — resolution presets *plus* custom width × height, DirectX
  level, language (**EN / ZH / PT / RU**), developer console, windowed mode, the
  install folder, and free-form extra launch arguments.
- **Background** — the static photo banner, or a **looping `.mp4` with sound**
  (toggleable on the fly). Video scaling uses FFmpeg's fast bilinear path,
  caps video decoding at two worker threads, and gives WASAPI a 250 ms shared
  buffer to ride through short CPU spikes. Audio drives the video clock while
  it is playing so brief decode delays do not make the picture run ahead. The
  UI is paced at 60Hz; the bundled clip itself is 30fps, so its motion has 30
  unique frames per second.
- **PLAY** starts the game and closes the launcher.
- **Embedded UI** — RML, CSS, fonts, art, and the bundled background video are
  compiled into `SELauncherAssets.dll`; the installer embeds its own setup UI.
  The Updates tab still reads server notes dynamically. Embedding discourages
  casual edits but does not prevent someone from patching a local executable.

## Dependencies

| Dependency | Version | Role |
| ---------- | ------- | ---- |
| [RmlUi](https://github.com/mikke89/RmlUi) | **5.1** (MIT) | UI engine, built as a static library |
| [FreeType](https://freetype.org) | **2.13.3** (FTL/GPLv2) | Font engine, built static into `third_party/prefix` |
| [FFmpeg](https://ffmpeg.org) | **9.0** LGPL **shared** (BtbN) | Background video/audio; extracted to `SELauncher/` and late-bound with `LoadLibraryW` |
| Direct3D 11 / WIC / WASAPI | OS | Rendering, images, audio — all built into Windows |

Third-party sources and binaries are **not** tracked — see `.gitignore`. One
script fetches all of them.

The update host is public to every installed client. Do not put its address in
`launcher_config.json` or move it to a DLL expecting secrecy: users can inspect
the executable or network requests. To hide and protect the VPS origin, front
it with a domain and proxy/CDN, use HTTPS, and restrict the VPS firewall to the
proxy while rate-limiting update requests. Build against that host with
`-DSE_UPDATE_BASE_URL=https://updates.example.com/`.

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

Output: **`build/launcher/Release/PreLauncher.exe`** is the complete
distribution. The build directory also contains the launcher and runtime files
for local development:

```
PreLauncher.exe     <- the only file to distribute
SELauncher.exe      <- build output; installed by PreLauncher
SELauncher/         <- build output; asset DLL and FFmpeg runtime
```

The UI files are no longer copied beside the launcher. The installed `SELauncher/`
folder contains `SELauncherAssets.dll`, FFmpeg DLLs, the FFmpeg license, and
runtime state such as `launcher_config.json` and cached `updates.json`.

Use `-Generator "Visual Studio 17 2022"` (or `16 2019`) with newer toolsets — the
FreeType build and the launcher must use the same generator.

## Project layout

```
SELauncher/
├─ CMakeLists.txt              root build (RmlUi + FreeType + PreLauncher/SELauncher targets)
├─ src/                        sources
│  ├─ App.*                    UI logic: tabs, update flow, settings, PLAY
│  ├─ Assets.*                 Embedded resource loader + RmlUi file interface
│  ├─ Config.*                 settings model + JSON load/save
│  ├─ Updates.*                update database and version compare
│  ├─ Launch.*                 spawns and tracks hl2_launcher.exe
│  ├─ Platform.*               Win32 helpers: paths, UTF-8 I/O, folder picker, shortcut
│  ├─ PreLauncher.*            installer window: CAB extraction, shortcut
│  ├─ PreLauncherMain.cpp      installer entry point (shared RmlUi/D3D11 shell)
│  ├─ VideoPlayer.*            FFmpeg + WASAPI looping video background
│  ├─ RenderInterface_D3D11.*  Direct3D 11 render interface (incl. WIC images)
│  └─ main.cpp                 launcher window, input, main loop
├─ scripts/build-installer-payload.ps1  compressed one-file installer package
├─ resources/
│  ├─ icon.ico                 app / window icon
│  └─ ui/                      index.rml, setup.rml, launcher.css, setup.css, fonts, art, video
├─ scripts/get_dependencies.ps1
├─ third_party/                RmlUi, FreeType, FFmpeg (fetched, gitignored)
└─ .github/workflows/build.yml GitHub Actions build
```

## License / credits

- Application and UI code: original work in this repository.
- **RmlUi** — MIT · **FreeType** — FTL / GPLv2 · **FFmpeg** — LGPL 2.1+
