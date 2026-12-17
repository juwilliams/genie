# Genie

Genie is a personal, 64-bit C++20 engine that runs The Sims 2 from a copy of the game you own.
It reads game data from your own install at runtime. No game data is stored in this repository.

## Status

* Step 1 (done): CMake project, SDL3 window and event loop, logging, JSON config.
* Step 2 (done): DBPF package reader, RefPack decompression, resource index, STR# strings, JPG/PNG/TGA/BMP images, `genie-pkg` tool.
* Step 3 (done): Main menu and neighborhood chooser.
* Step 4 (done): Neighborhood viewer. Terrain, water, the game's terrain textures, roads, trees, props, bridges and
  lot buildings (each lot's neighborhood "imposter" model) are drawn.

## Building on Windows

Requirements: Visual Studio 2022 or 2026 with the "Desktop development with C++" workload (includes CMake and Ninja). Git is not required to build.
SDL3 and nlohmann/json are downloaded automatically on the first configure.

From a 64-bit Visual Studio developer shell (PowerShell example for VS 2026):

```
Set-ExecutionPolicy -Scope Process -ExecutionPolicy Bypass -Force
& "C:\Program Files\Microsoft Visual Studio\18\Community\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64
```

Then:

```
cmake --preset windows-x64-debug
cmake --build --preset windows-x64-debug
ctest --preset windows-x64-debug
```

Or open the folder in Visual Studio and pick the `windows-x64-debug` preset.
`cmake --preset vs-x64` generates a Visual Studio 2026 solution instead (needs CMake 4.2+, which VS 2026 ships).

## Running

1. Copy `config.example.json` to `config.json` in the repo root and set `gameDataPath` to your Sims 2 folder.
2. Run `build\windows-x64-debug\src\genie.exe` from the repo root, or pass `--config path\to\config.json`.
3. Press Esc or close the window to quit. A log is written to `genie.log` in the working folder.

`--frames N` exits after N frames, which is useful for smoke tests. `--hood N001` opens a neighborhood directly.

In a neighborhood: left-drag or Q/E rotates, right-drag or WASD/arrow keys pans, and the mouse wheel zooms. Pointing at a lot
highlights it and shows its name; clicking opens the lot view (the camera moves to that lot, and the lot's own objects,
floors and walls replace its neighborhood model; roofs, fences and window/door cutouts are not drawn yet). Esc leaves the lot view, and
Esc again returns to the menu.

On startup genie indexes every `.package` under `TSData/Res` and logs the counts to `genie.log`.

## genie-pkg

`build\windows-x64-debug\src\genie-pkg.exe <command> <file-or-folder>` inspects packages:

* `list`: every resource key and size
* `verify`: parse and decompress everything, reporting failures
* `types`: resource counts per type id
* `strings`: parse STR# text tables (prints counts only)
* `images`: decode raw image resources and report formats
* `scenegraph`: parse 3D model resources (CRES, SHPE, GMND, GMDC, TXMT) and report counts
* `hood <game-folder> <N001>`: load a neighborhood's decorations, lot buildings, lot floors and walls, and every model and texture they use

## Integration tests

Set `GENIE_GAME_DATA` to your install folder before configuring, and `ctest` will also verify your real packages:

```
$env:GENIE_GAME_DATA = "C:/private-servers/wowsims/content/sims2"
cmake --preset windows-x64-debug --fresh
```

## Layout

* `src/core`: logging and config.
* `src/platform`: window and OS layer (SDL3).
* `src/app`: application lifecycle and main loop.
* `src/content`: DBPF packages, RefPack, resource index, strings, images.
* `src/tools`: `genie-pkg` command-line inspector.
* `thirdparty/stb`: stb_image (public domain).
* `tests`: unit tests (`genie_tests`).
