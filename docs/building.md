# Building, installing, and running

## Requirements

- **All platforms:** Official **Zig 0.17.1**, exactly, and `curl` on `PATH`. Zig supplies the C/C++ compiler and native build system; no separate compiler, CMake, or Ninja is required. Git is optional: without it the build uses a fallback revision.
- **Windows:** Windows 10 1809 or later (Mica and Acrylic require Windows 11 22H2+); PowerShell 7 for the helper scripts. Windows x86_64 and aarch64 targets are supported. WinRT headers are a pinned build dependency; no separate Windows SDK installation is required. `curl` (included in current Windows) downloads the bundled ConPTY.
- **Linux:** An X11 or Wayland desktop, Fontconfig and GIO development packages, and the desktop runtime libraries needed by SDL. SDL's platform headers, Wayland protocols, PNG and zlib are pinned build dependencies.
- **macOS:** Xcode command-line tools and the macOS SDK. PNG and zlib are pinned build dependencies.

Download the official 0.17.1 archive from <https://ziglang.org/download/> and extract it. Native PowerShell builds select an explicit `-ZigPath`, otherwise the matching `build/tools/zig-<arch>-windows-0.17.1/zig.exe` if present, then `zig` on `PATH`. Every selected compiler must report `0.17.1`. The wrappers refresh persisted Windows PATH entries, but never download or replace a compiler. For direct `zig build` commands, put that compiler on `PATH` first.

## Building on Windows

```powershell
# run.ps1 builds first; use -NoBuild to launch an existing installation
pwsh -File ./build.ps1
pwsh -File ./run.ps1
```

Or use the native build directly:

```powershell
zig build
.\zig-out\bin\termica.exe
zig build run -- --version
zig build -Doptimize=Debug
zig build -Dtarget=aarch64-windows-gnu
```

The default is **ReleaseFast**. The version comes from `.version` in `build.zig.zon` (currently **0.3.3**): normal builds are `0.3.3-dev`, and `-Drelease=true` produces `0.3.3`. Optimization choices are `Debug`, `ReleaseSafe`, `ReleaseFast`, and `ReleaseSmall`. The wrapper equivalents are `-Optimize Debug`, `-Target aarch64-windows-gnu`, and `-Sanitize $true`.

`build.ps1 -BuildDir <directory>` (also `-Prefix`) selects a development install prefix; pass the same `-BuildDir` to `run.ps1`. Native `run.ps1` builds first and accepts `-Optimize`, `-Sanitize`, and `-ZigPath`; `-NoBuild` skips compilation. `build.ps1 -Release` delegates to release packaging with the same compiler selection; its temporary package layout is independent of `-BuildDir`.

Windows installs `ghostty-vt.dll`, `conpty.dll`, and `OpenConsole.exe` beside `zig-out/bin/termica.exe`. The latter two forward Kitty graphics APC sequences; `zig build -Dbundle-conpty=false` selects the inbox ConPTY instead. Release packaging requires the bundled ConPTY.

### Dependency packages and cache recovery

Dependency URLs and content hashes are pinned in `build.zig.zon` and `build-support/graphics/build.zig.zon`; platform libraries and resources are assembled by the native build. The first build fetches SDL3 3.4.20, SDL3_ttf 3.2.2, Lua 5.4.7, Clay 0.14, tomlc17, bitmap PNG and PlutoSVG support, and libghostty-vt 1.0.1. Cached `curl` steps download the PCRE2 10.46 source archive and, on Windows, ConPTY 1.25.261109001; a Zig host tool verifies their pinned SHA-256 before extraction. Do not replace a hash to bypass a download or integrity failure: version/URL and hash updates belong together.

```sh
zig build --fetch
zig build --help
zig env
```

`--fetch` fetches the package dependency tree and exits without compiling; it does not execute the PCRE2 or ConPTY archive steps. Zig stores unpacked packages in `zig-pkg` and compressed packages in its global cache (`global_cache_dir` from `zig env`), separate from `.zig-cache` and installed `zig-out`. If a cached package is incomplete, remove only the affected package entry and fetch again with network access. For an isolated cache use `zig build --fetch --global-cache-dir <directory>` and pass the same option to subsequent builds. `--cache-dir <directory>` redirects the local compilation cache. To build offline, complete a build first so that the archive steps are cached too. Removing `.zig-cache` clears compilation state and the archive downloads, not package-manager downloads.


## Installing or packaging a release (Windows)

### Install from a release zip

Extract `termica-<version>-windows-<arch>.zip` and run inside the extracted directory:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\install.ps1
```

This installs per-user into `%LOCALAPPDATA%\Programs\termica` without elevation, adds it to the user `PATH`, creates a Start menu shortcut, seeds missing starter configs and bundled Lua modules (`examples/modules/`, including `folder_tree.lua`) into `%APPDATA%\termica`, and registers Termica under **Settings > Apps**. Re-run from a newer zip to upgrade. Options: `-NoPath`, `-NoShortcut`, `-InstallDir <dir>`.

Uninstall from **Settings > Apps**, or with:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File "$env:LOCALAPPDATA\Programs\termica\install.ps1" -Uninstall
```

Configuration files in `%APPDATA%\termica` are preserved across upgrades and uninstalls. Release binaries are unsigned, so Windows may display a SmartScreen prompt on downloaded zips.

### Build and install in one step

```powershell
pwsh -File ./build.ps1 -Install
```

Builds the release package exactly like `-Release` (including the staged `--selftest`), writes the zip and `.sha256`, then runs `install.ps1` directly from the staged package. Close any running Termica from the install directory first. Accepts `-InstallDir <dir>`, `-NoPath`, and `-NoShortcut`, which are only valid with `-Install`.

### Package a release zip

```powershell
pwsh -File ./build.ps1 -Release
```

Runs `zig build -Drelease=true --prefix <stage>`, checks staged `bin/VERSION` and `bin/ARCH`, flattens the executable and runtime dependencies beside starter configs, `examples/` (including `examples/modules/folder_tree.lua`), `integrations/`, installed licenses (including `licenses/clay.txt`), and installer, runs the full `--selftest` from that layout, and writes `dist\termica-<version>-windows-<arch>.zip` with its `.sha256`. The self test must prove the bundled ConPTY loaded. `scripts/package.ps1` accepts `-OutputDir`, optional `-Target x86_64-windows-gnu` or `-Target aarch64-windows-gnu`, and explicit `-SkipSelfTest` for hosts unable to execute the target. Cross-compilation does not silently skip validation.

### Published releases

Release builds are made on the project's Orange Pi build host (see [Packaging a Linux release](#packaging-a-linux-release)), not by GitHub Actions. Pushes and pull requests no longer start [`.github/workflows/release.yml`](../.github/workflows/release.yml).

The workflow can still be run by hand from the Actions tab. It runs `scripts/package.ps1` for x64 (`windows-latest`) and arm64 (`windows-11-arm`), each with the full staged self test, and keeps the zips as workflow artifacts. Run on `main` with a `.version` in `build.zig.zon` that has no GitHub Release yet, it creates release `v<version>` with both zips, their `.sha256` files and generated notes. Check **replace_assets** to rebuild the assets of an existing release.

## Linux, macOS, and WSLg

Install the native system development packages listed above and use Zig 0.17.1:

```sh
zig build
./zig-out/bin/termica --selftest                           # Linux
./zig-out/bin/termica                                      # Linux
./zig-out/Termica.app/Contents/MacOS/termica --selftest     # macOS
open zig-out/Termica.app                                  # macOS
zig build --prefix /path/to/stage
```

### Packaging a Linux release

On Debian or Ubuntu (x86_64 or aarch64), install the build prerequisites plus `dpkg-dev` and `fakeroot`, build a release into a staging prefix, then package it:

```sh
sudo apt install build-essential pkg-config curl xz-utils libfontconfig-dev libglib2.0-dev dpkg-dev fakeroot
zig build -Drelease=true --prefix "$PWD/stage"
xvfb-run -a ./stage/bin/termica --selftest                 # optional; needs xvfb
scripts/package-linux.sh . stage dist
```

This writes `dist/termica-<version>-linux-<arch>.deb` and `.tar.gz`, each with a `.sha256`; `<arch>` is `arm64` or `amd64`. The binary is stripped in both. The tarball is the staged prefix plus `termica.png`. The `.deb` installs the prefix as `/opt/termica`, links `/usr/bin/termica`, and adds a desktop entry and hicolor icons. Its `Depends` come from `dpkg-shlibdeps` (libc, Fontconfig, GLib). The X11, Wayland, xkbcommon, libdecor and GL libraries that SDL opens at runtime are listed under `Recommends`. Install it with `sudo apt install ./termica-<version>-linux-<arch>.deb`.

`scripts/package-linux.sh --publish . stage dist` also uploads the four files to GitHub release `v<version>` with `gh` (logged in with `gh auth login`), creating the release if it does not exist yet. It refuses unless the stage is a `-Drelease=true` build of `build.zig.zon`'s version made from `HEAD`, and `HEAD` is a clean checkout of `origin/main`. It never uploads `SHA256SUMS`, which the Windows release workflow signs for `termica update`. The whole release flow is described in [AGENTS.md](../AGENTS.md#releasing).

The macOS app bundle retains its embedded fonts and application identity. `--prefix` changes the installation root; metadata `VERSION` and `ARCH`, README, LICENSE and notices are installed in `bin`, with upstream licenses at the prefix root. SDK/platform search paths can be supplied with `-Dmacos-sdk=...`, `-Dsystem-include-path=...`, `-Dsystem-library-path=...`, and `-Dsystem-framework-path=...`.

From Windows PowerShell, build inside WSL and launch via WSLg:

```powershell
wsl.exe --cd $PWD.Path
# Inside WSL, after installing Linux prerequisites and Zig 0.17.1:
zig build
exit
pwsh -File ./run.ps1 -Wsl
pwsh -File ./run.ps1 -Wsl -WslDistribution Ubuntu -SelfTest
```

`run.ps1` also accepts `-Font`, `-Size`, `-SelfTest`, `-Wsl`, `-WslDistribution`, and `-WslBinary`. WSL launches an existing Linux build and does not use native build options. An explicit `-WslBinary` cannot be combined with `-BuildDir`. WSL arguments are preserved without shell interpolation. On WSLg, when `SDL_VIDEO_X11_XRANDR` is unset, the wrapper disables SDL's X11 RandR probe to avoid broken RandR outputs.

## Command line

```text
termica.exe                          # load termica.lua (or defaults if missing)
termica.exe 18                       # point-size override for this run
termica.exe C:\path\to\Font.ttf 16   # font face/path and size override for this run
termica.exe --selftest               # run headless self-test suite; exit code = failures
termica.exe --version                # print build revision and libghostty-vt version
termica.exe doctor                   # check config, shell, PTY, fonts, backdrop and policies; exit 1 on failure
```

## Development & verification

- Project C sources compile as strict **C23** (`-Wall -Wextra -pedantic`); vendored C dependencies (`lua` and `clay` on C99, `tomlc17` on C17) stay isolated on their own targets.
- Read [DESIGN.md](../DESIGN.md) before modifying `pty.c`, `term.c`, or the input/render paths.
- Run the self-test suite and ASan/UBSan build:

```sh
zig build test
zig build window-test                       # Windows window-level tests
zig build -Dsanitize=true
zig build test -Dsanitize=true
zig build -Doptimize=Debug
```

Zig supplies UBSan but not the AddressSanitizer runtime. `-Dsanitize=true` instruments Termica, Lua and tomlc17 with ASan and UBSan and links a target-compatible external ASan runtime. Windows x86_64 discovers the LLVM-MinGW runtime through `x86_64-w64-mingw32-clang --print-runtime-dir`; alternatively pass `-Dasan-runtime-path=<runtime-directory>` and `-Dasan-dll=<runtime-DLL>`. Windows ARM64 ASan is not supported by LLVM-MinGW. Linux needs `libasan`; macOS uses the runtime shipped with Apple Clang. Normal development and release builds need no external compiler or sanitizer runtime.

- When updating settings, status bar options, or key bindings, verify the generated reference is in sync:

```sh
python tools/generate-reference.py --check
```

### Code duplication review

Run the duplication check before merging a feature branch or opening a pull request; there is no CI job for it. The rules for avoiding duplication in the first place are in [AGENTS.md](../AGENTS.md#avoiding-duplication). The checker uses Git and Python 3.8+ with no third-party packages; neither is needed for a normal build.

```sh
python tools/check-duplication.py --base feat/app-improvements  # a feature branch, against the integration branch
python tools/check-duplication.py --base origin/main            # the integration branch, against main
python tools/check-duplication.py                               # review all candidates in the project
```

Use the ref the branch will merge into. The checker scans tracked and non-ignored new source files across the project, including tests, tools, examples, and integrations. It looks for identical blocks of at least eight lines and 130 non-whitespace characters after trimming line edges and ignoring blank and common standalone comment lines. It doesn't detect renamed or structurally similar code. With `--base`, it reports blocks only when they have more copies than at the merge base.

Review each new candidate. Share an implementation when the copies must stay in sync. Leave intentional repetition separate when combining it would obscure behavior, and note the reason in the commit message. Tool errors fail the check.
