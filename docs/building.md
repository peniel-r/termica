# Building, installing, and running

## Requirements

- **Windows:** Windows 10 1809 or later (Mica and Acrylic require Windows 11 22H2+). Build with CMake ≥ 3.25, Ninja, Git, and `llvm-mingw` (Clang 19+ / C23).
- **Linux:** An X11 or Wayland desktop, a C23-capable C compiler (Clang 19+ or GCC 15+) and C++ compiler (for SDL3), CMake ≥ 3.25, Ninja, Git, Fontconfig, GIO, `libpng`, and X11/Wayland development headers.
- **macOS:** Xcode command-line tools (Clang with C23 support), CMake ≥ 3.25, Ninja, Git, and `libpng`.
- **Unix `libghostty-vt`:** Install the pinned `libghostty-vt` release (`1.0.1`), or put Zig 0.17 on `PATH` so CMake builds it from source.

## Building on Windows

```powershell
# 1. Toolchain (Scoop)
scoop install cmake ninja git mingw-mstorsjo-llvm-ucrt

# 2. Configure & build (first configure downloads SDL3, SDL3_ttf, Lua 5.4,
#    tomlc17, PCRE2, ConPTY, and prebuilt libghostty-vt)
pwsh -File ./build.ps1

# 3. Run
pwsh -File ./run.ps1
```

Or invoke CMake directly:

```powershell
cmake --preset llvm-mingw
cmake --build --preset llvm-mingw
.\build\llvm-mingw\termica.exe
```

> [!NOTE]
> Plain `scoop install llvm` is **not** enough because it lacks a MinGW sysroot.
> `mingw-mstorsjo-llvm-ucrt` provides clang, lld, MinGW-w64 UCRT headers, and
> the `x86_64-w64-mingw32-*` drivers expected by the CMake presets.

The build places `ghostty-vt.dll`, `conpty.dll`, and `OpenConsole.exe` beside `termica.exe` (the last two forward Kitty graphics APC sequences; pass `-DTERMICA_BUNDLE_CONPTY=OFF` to use the inbox ConPTY instead).

### Build presets

| Preset | Toolchain |
|---|---|
| `llvm-mingw` | `llvm-mingw` clang + lld, Release (default) |
| `llvm-mingw-debug` | `llvm-mingw` clang + lld, Debug |
| `release` | `llvm-mingw` without the `-dev` version suffix, for release zips |
| `gcc` | Any MinGW `gcc` (C23-capable) on `PATH` |

```powershell
pwsh -File ./build.ps1 -Preset llvm-mingw-debug
pwsh -File ./run.ps1   -Preset llvm-mingw-debug
```

## Installing or packaging a release (Windows)

### Install from a release zip

Extract `termica-<version>-windows-<arch>.zip` and run inside the extracted directory:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\install.ps1
```

This installs per-user into `%LOCALAPPDATA%\Programs\termica` without elevation, adds it to the user `PATH`, creates a Start menu shortcut, and registers Termica under **Settings > Apps**. Re-run from a newer zip to upgrade. Options: `-NoPath`, `-NoShortcut`, `-InstallDir <dir>`.

Uninstall from **Settings > Apps**, or with:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File "$env:LOCALAPPDATA\Programs\termica\install.ps1" -Uninstall
```

Configuration files in `%APPDATA%\termica` are preserved across upgrades and uninstalls. Release binaries are unsigned, so Windows may display a SmartScreen prompt on downloaded zips.

### Package a release zip

```powershell
pwsh -File ./build.ps1 -Release
```

Builds the `release` preset, runs `--selftest` from the staged layout, and writes `dist\termica-<version>-windows-<arch>.zip` along with its `.sha256` checksum.

## Linux, macOS, and WSLg

Build with a C23-capable native compiler and Zig 0.17 on `PATH` (or pass `-DCMAKE_PREFIX_PATH=/path/to/ghostty-vt`):

```sh
cmake -S . -B build/native -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/native
./build/native/termica --selftest                              # Linux
./build/native/termica                                         # Linux
./build/native/termica.app/Contents/MacOS/termica --selftest   # macOS
open build/native/termica.app                                  # macOS
```

From Windows PowerShell, you can build inside WSL and launch via WSLg:

```powershell
wsl.exe --cd $PWD.Path
# Inside WSL (with Fontconfig, GIO, libpng, X11/Wayland, OpenGL dev packages):
cmake -S . -B build/native -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/native
exit

pwsh -File ./run.ps1 -Wsl
pwsh -File ./run.ps1 -Wsl -WslDistribution Ubuntu -SelfTest
```

`run.ps1` accepts `-Font`, `-Size`, `-Preset`, `-SelfTest`, `-Wsl`, `-WslDistribution`, and `-WslBinary`. On WSLg, when `SDL_VIDEO_X11_XRANDR` is unset, `run.ps1` disables SDL's X11 RandR probe to avoid broken RandR outputs.

## Command line

```text
termica.exe                          # load termica.lua (or defaults if missing)
termica.exe 18                       # point-size override for this run
termica.exe C:\path\to\Font.ttf 16   # font face/path and size override for this run
termica.exe --selftest               # run headless self-test suite; exit code = failures
termica.exe --version                # print build revision and libghostty-vt version
```

## Development & verification

- Project C sources compile as strict **C23** (`-Wall -Wextra -pedantic`); vendored C dependencies (`lua` on C99, `tomlc17` on C17) stay isolated on their own targets.
- Read [DESIGN.md](../DESIGN.md) before modifying `pty.c`, `term.c`, or the input/render paths.
- Run the self-test suite and ASan/UBSan build:

```powershell
.\build\llvm-mingw\termica.exe --selftest

cmake -S . -B build/asan -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo `
  -DCMAKE_C_COMPILER=x86_64-w64-mingw32-clang `
  -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-clang++ `
  -DTERMICA_SANITIZE=ON
cmake --build build/asan
.\build\asan\termica.exe --selftest
```

- When updating settings, status bar options, or key bindings, verify the generated reference is in sync:

```sh
python tools/generate-reference.py --check
```
