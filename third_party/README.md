# third_party

Everything in this folder is **fetched, not committed** (see `../.gitignore`).
Run the helper script from the repository root to recreate the exact layout the
top-level `CMakeLists.txt` expects:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\get_dependencies.ps1
```

It produces:

| Path      | Contents                                                              |
| --------- | --------------------------------------------------------------------- |
| `RmlUi/`     | [RmlUi](https://github.com/mikke89/RmlUi) **5.1** (MIT) — built as a static library via `add_subdirectory` |
| `freetype/`  | [FreeType](https://gitlab.freedesktop.org/freetype/freetype) **VER-2-13-3** (FTL/GPLv2) — source |
| `prefix/`    | FreeType build output: `lib/freetype.lib` + `include/freetype2/` (the launcher's CMake points here) |
| `ffmpeg/`    | FFmpeg **9.0** LGPL **shared** (BtbN win64 build): `include/` + the five late-bound DLLs (`avcodec`, `avformat`, `avutil`, `swresample`, `swscale`) |

The script is idempotent — re-running it skips what already exists. Pass
`-Force` to re-clone and re-build from scratch, and `-Generator "Visual Studio
17 2022"` (etc.) if you are not on Visual Studio 2017.
