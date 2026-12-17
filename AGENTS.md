# AGENTS.md

Instructions for AI coding agents (and humans) working in this repository.
Termica is a native terminal emulator in strict C23, built on libghostty-vt,
SDL3 and Lua 5.4, with Zig 0.17.1 as the only build tool. Read
[README.md](README.md) for the product, [DESIGN.md](DESIGN.md) for the
architecture, and [docs/building.md](docs/building.md) for every build option.

## Platforms

- **Windows 11** (x64 and arm64) is the primary platform and the only one
  every change is gated on.
- **Linux** (Debian/Ubuntu, arm64 and amd64) is built and packaged on the
  Orange Pi build host (see [Releasing](#releasing)). It must keep compiling,
  but its self test is not a gate yet: as of 0.5.3, 7 of about 1340 checks
  fail there.
- **macOS** is kept compiling where practical. Keep POSIX code paths
  (`#ifdef __linux__`, `__APPLE__`, `_WIN32`) intact even when a change
  targets Windows.

## Source layout

| Folder | Holds |
|---|---|
| `src/app` | Program entry, app state, input, dialogs and the UI flows built from them |
| `src/term` | Terminal model on libghostty-vt: PTY, links, search, recording, export |
| `src/mux` | Multiplexer: sessions, layouts, the mux server and client, IPC protocol |
| `src/config` | Settings, key bindings, themes, projects, plugins, i18n |
| `src/platform` | OS services: clipboard, fonts, notifications, IPC, JSON, SHA-256, file workers |
| `src/ui` | Rendering, chrome, status bar, palette, colors, geometry |
| `src/scripting` | The Lua engine and its UI and render bindings |
| `build-support/` | Zig build helpers and the SDL/graphics dependency recipe |
| `scripts/` | Release packaging: `package.ps1` (Windows), `package-linux.sh` (Linux) |
| `tools/` | Developer checks: reference generator, duplication check, verifiers |

Self tests live next to their module as `*_test.c` (`*_posix_test.c` for
POSIX-only ones). Each module exports an `<module>_selftest()` that
`src/app/selftest.c` calls.

## Coding rules

- Project C is strict C23 (`-std=c23 -Wall -Wextra -pedantic`). Vendored C
  (Lua, Clay, tomlc17) keeps its own standard on its own target.
- Under strict C23, glibc hides POSIX declarations. A source file that calls
  POSIX functions (`setenv`, `lstat`, `kill`, `posix_openpt`, ...) starts
  with, before any `#include`:

  ```c
  #if defined(__linux__) && !defined(_GNU_SOURCE)
  #define _GNU_SOURCE /* <the functions it needs> */
  #endif
  ```

- A function declared in a shared header must have a definition on every
  platform, even if it is a stub that returns 0 or false.
- A test that `#include`s a `.c` file to intercept calls must rename every
  public function of that file with `#define`. Add a rename when you add a
  public function to such a file.
- Read [DESIGN.md](DESIGN.md) before changing `pty.c`, `term.c`, or the
  input and render paths.
- Text files are LF in the working tree on every platform (`.gitattributes`).
  Scripts sent to the Linux host over `ssh` from PowerShell pick up CRLF:
  copy them with `scp`, or pipe them base64-encoded.

## Avoiding duplication

There is no CI duplication check. Prevent duplication while writing code:

1. **Search before you write.** Before adding a helper (path handling, string
   escaping, UTF-8, JSON, hashing, process spawning, file I/O, list or menu
   UI), search the codebase for an existing one. Most of these exist already:
   `src/platform/json.h`, `sha256.h`, `fs_worker.h`, `src/term/shell_path.h`,
   `src/ui/geometry.h`, `colors.h`, `panel.h`, `palette.h`, `dialogs.h`.
2. **Reuse, then extend.** If an existing function almost fits, add a
   parameter or a small variant next to it rather than copying it into the
   new feature.
3. **Extract on the second copy.** When a feature needs logic that already
   exists elsewhere as a `static` function, move it into the right shared
   module (by layer: `platform` for OS services, `ui` for drawing, `config`
   for parsing) with a header, and call it from both places in the same
   change. Do not wait for a third copy.
4. **One home per concept.** Each setting, key binding, message string or
   protocol constant has a single definition. Generated references come from
   it (`python tools/generate-reference.py --check` must pass).
5. **Platform code shares its policy.** When Windows and POSIX
   implementations differ only in the OS call, keep the shared validation and
   formatting in one function and put only the OS call behind `#ifdef`. For
   example, in `desktop_signal.c` both notification backends validate text
   with the shared `xml_text`.
6. **Tests share fixtures.** Put repeated test setup in a helper inside the
   test file, or in a shared test helper when several test files need it.
7. **Check before merging.** Before merging a feature branch, run
   `python tools/check-duplication.py --base feat/app-improvements` and
   handle every new candidate: merge the copies, or say in the commit message
   why the repetition is intentional.

## Branches

- `main` holds released code only. `feat/app-improvements` is the
  integration branch; all work lands there first.
- Work on an item branch off `feat/app-improvements` (`feat/ip-123-name`,
  `fix/short-name`). Merge it back with `git merge --no-ff`, push the
  integration branch, then delete the item branch locally and remotely. The
  remote should hold only `main` and `feat/app-improvements`.
- Stage files by name. Never `git add -A`: `.claude/worktrees/` holds local
  worktrees that would be committed as a broken submodule.
- Before merging an item branch, run the gates:

  ```sh
  zig build
  zig build test
  zig build window-test                        # Windows
  zig build test -Dsanitize=true -Doptimize=Debug
  python tools/generate-reference.py --check
  python tools/check-duplication.py --base feat/app-improvements
  ```

  If `zig-out\bin\termica.exe` is running, it is locked: build with
  `--prefix <temp dir>` instead.
- Add user-visible changes to the `## Unreleased` section of
  [CHANGELOG.md](CHANGELOG.md) (`Added`, `Changed`, `Fixed`).

## Continuous integration

GitHub Actions runs nothing on push or pull request.

- The code duplication workflow is removed. Its check runs locally (see
  [Avoiding duplication](#avoiding-duplication)).
- `.github/workflows/release.yml` (Windows zips) runs only when started by
  hand from the Actions tab (`workflow_dispatch`).

Tests and packages are built on developer machines and on the Linux build
host.

## Releasing

The version lives only in `.version` of `build.zig.zon`. A normal build is
`<version>-dev`; `-Drelease=true` drops the suffix. A release is tag
`v<version>` on `main`, with these assets:

| Asset | Built by |
|---|---|
| `termica-<version>-linux-arm64.deb`, `.tar.gz` and their `.sha256` | Orange Pi build host, `scripts/package-linux.sh --publish` |
| `termica-<version>-windows-{x64,arm64}.zip`, `.sha256`, signed `SHA256SUMS` | Release workflow, started by hand |

`termica update` (Windows) installs only packages listed in a `SHA256SUMS`
signed with `TERMICA_UPDATE_SIGNING_KEY`, so only the workflow may write that
file. The Linux script never uploads it.

### 1. Prepare the release on the integration branch

1. On `feat/app-improvements`, bump `.version` in `build.zig.zon` and rename
   `## Unreleased` in `CHANGELOG.md` to `## <version> — <YYYY-MM-DD>`.
2. Open a pull request from `feat/app-improvements` to `main` and
   squash-merge it.
3. Reconcile the integration branch, which now conflicts with the squashed
   `main`. Check that `git rev-parse origin/main^{tree}` equals
   `git rev-parse feat/app-improvements^{tree}`, then run
   `git merge -s ours --no-ff origin/main` and push.

### 2. Build and publish the Linux packages on the build host

The build host is an Orange Pi 5 running Armbian (Ubuntu 24.04, aarch64),
reached as `ssh opi5`. Zig 0.17.1 is in `~/.local/bin`, and the checkout is
`~/sandbox/termica`. `gh` must be logged in once with `gh auth login`.

```sh
cd ~/sandbox/termica
git fetch origin && git switch main && git pull --ff-only
rm -rf ../termica-stage
zig build -Drelease=true --prefix "$HOME/sandbox/termica-stage"
xvfb-run -a ../termica-stage/bin/termica --selftest   # review failures; not yet a gate
scripts/package-linux.sh --publish . ../termica-stage ../dist
```

`--publish` checks that the stage is a release build of `build.zig.zon`'s
version, made from `HEAD`, and that `HEAD` is a clean `origin/main`. It then
uploads the four Linux files to release `v<version>`, creating the release on
`HEAD` with generated notes if it does not exist yet. Re-running it replaces
the Linux files (`--clobber`). Without `--publish`, the script only writes
the packages to `../dist`.

To build from the integration branch for testing, switch to
`feat/app-improvements` and run the same build and script without
`--publish`.

### 3. Add the Windows zips (optional)

In GitHub, open **Actions > Release > Run workflow** and pick `main`. The
Linux step has usually created the release already, so check
**replace_assets**; otherwise the run publishes nothing. If the workflow runs
first, it creates the release and the Linux script then uploads into it.

### 4. Afterwards

- Switch the build host back to `feat/app-improvements` for test builds.
- Pull requests to `main` get no automatic checks. Run the gates locally
  before opening one.
