#!/usr/bin/env bash
# Package a staged Termica Linux build (zig build -Drelease=true --prefix STAGE)
# into a .deb and a .tar.gz, each with a .sha256.
#
# Usage: package-linux.sh [--publish] <repo-dir> <stage-dir> <output-dir>
#
# --publish also uploads the four files to GitHub release v<version> with gh,
# creating the release on the repo's HEAD if it does not exist yet. It refuses
# unless the stage is a release build (no -dev suffix) of build.zig.zon's
# version, built from that HEAD, and HEAD is a clean checkout of origin/main.
# It never uploads SHA256SUMS: that file and its signature belong to the
# Windows release workflow (termica update verifies them).
set -euo pipefail

PUBLISH=0
if [ "${1:-}" = "--publish" ]; then PUBLISH=1; shift; fi
if [ $# -ne 3 ]; then
  echo "usage: $0 [--publish] <repo-dir> <stage-dir> <output-dir>" >&2; exit 2
fi

REPO=$(realpath "$1"); STAGE=$(realpath "$2"); OUT=$(realpath -m "$3")
VERSION=$(tr -d '[:space:]' < "$STAGE/bin/VERSION")

die() { echo "error: $*" >&2; exit 1; }
if [ "$PUBLISH" = 1 ]; then
  command -v gh >/dev/null || die "gh is not installed"
  gh auth status >/dev/null 2>&1 || die "gh is not logged in (run: gh auth login)"
  case "$VERSION" in *-dev) die "stage is a -dev build; rebuild with -Drelease=true" ;; esac
  ZON_VERSION=$(sed -nE 's/^[[:space:]]*\.version[[:space:]]*=[[:space:]]*"([^"]+)".*/\1/p' "$REPO/build.zig.zon" | head -n1)
  [ "$VERSION" = "$ZON_VERSION" ] || die "stage version $VERSION != build.zig.zon $ZON_VERSION"
  git -C "$REPO" fetch -q origin main
  HEAD_SHA=$(git -C "$REPO" rev-parse HEAD)
  [ "$HEAD_SHA" = "$(git -C "$REPO" rev-parse origin/main)" ] || die "HEAD is not origin/main; release only from main"
  [ -z "$(git -C "$REPO" status --porcelain --untracked-files=no)" ] || die "the checkout has uncommitted changes"
  "$STAGE/bin/termica" --version | grep -q "g${HEAD_SHA:0:12}" ||
    die "stage was not built from HEAD ${HEAD_SHA:0:12}: $("$STAGE/bin/termica" --version)"
fi
ZARCH=$(tr -d '[:space:]' < "$STAGE/bin/ARCH")
case "$ZARCH" in
  aarch64) DEBARCH=arm64 ;;
  x86_64)  DEBARCH=amd64 ;;
  *) echo "unsupported arch $ZARCH" >&2; exit 1 ;;
esac
NAME="termica-$VERSION-linux-$DEBARCH"
mkdir -p "$OUT"
WORK=$(mktemp -d); trap 'rm -rf "$WORK"' EXIT

# --- portable tarball: the staged prefix, binary stripped ---------------------
cp -a "$STAGE" "$WORK/$NAME"
strip --strip-unneeded "$WORK/$NAME/bin/termica"
STAGE="$WORK/$NAME"
cp "$REPO/assets/icons/termica-256.png" "$WORK/$NAME/termica.png"
tar -C "$WORK" -czf "$OUT/$NAME.tar.gz" "$NAME"

# --- .deb: /opt/termica + /usr/bin symlink + desktop entry + icons -----------
ROOT="$WORK/deb"
mkdir -p "$ROOT/opt" "$ROOT/usr/bin" "$ROOT/usr/share/applications" "$ROOT/DEBIAN"
cp -a "$STAGE" "$ROOT/opt/termica"
rm -f "$ROOT/opt/termica/termica.png"
ln -s /opt/termica/bin/termica "$ROOT/usr/bin/termica"
for s in 16 24 32 48 64 128 256 512; do
  d="$ROOT/usr/share/icons/hicolor/${s}x${s}/apps"; mkdir -p "$d"
  cp "$REPO/assets/icons/termica-$s.png" "$d/termica.png"
done
mkdir -p "$ROOT/usr/share/icons/hicolor/scalable/apps"
cp "$REPO/assets/icons/termica.svg" "$ROOT/usr/share/icons/hicolor/scalable/apps/termica.svg"
cat > "$ROOT/usr/share/applications/termica.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=Termica
Comment=GPU-accelerated terminal emulator
Exec=termica
Icon=termica
Terminal=false
Categories=System;TerminalEmulator;
StartupWMClass=termica
EOF

# Shared-library dependencies of the binary, via dpkg-shlibdeps.
mkdir -p "$WORK/shl/debian"
printf 'Source: termica\n\nPackage: termica\nArchitecture: any\n' > "$WORK/shl/debian/control"
DEPS=$(cd "$WORK/shl" && dpkg-shlibdeps -O "$ROOT/opt/termica/bin/termica" 2>/dev/null | sed -n 's/^shlibs:Depends=//p')
# SDL loads its X11/Wayland/GL backends with dlopen, so shlibdeps cannot see them.
RECOMMENDS="libx11-6, libxext6, libxfixes3, libxi6, libxrandr2, libxss1, libxtst6, libxcursor1, libxkbcommon0, libwayland-client0, libwayland-cursor0, libwayland-egl1, libdecor-0-0, libegl1, libgl1"
SIZE=$(du -sk "$ROOT" --exclude=DEBIAN | cut -f1)

cat > "$ROOT/DEBIAN/control" <<EOF
Package: termica
Version: $VERSION
Section: x11
Priority: optional
Architecture: $DEBARCH
Maintainer: Termica maintainers <noreply@termica.invalid>
Installed-Size: $SIZE
Depends: $DEPS
Recommends: $RECOMMENDS
Description: Termica terminal emulator
 GPU-accelerated terminal emulator built on libghostty-vt and SDL3,
 scriptable with Lua.
EOF

find "$ROOT" -type d -exec chmod 755 {} +
fakeroot dpkg-deb --build --root-owner-group "$ROOT" "$OUT/$NAME.deb" >/dev/null

cd "$OUT"
sha256sum "$NAME.deb" > "$NAME.deb.sha256"
sha256sum "$NAME.tar.gz" > "$NAME.tar.gz.sha256"
echo "Depends: $DEPS"
ls -l "$OUT/$NAME".*

if [ "$PUBLISH" = 1 ]; then
  TAG="v$VERSION"
  FILES=("$NAME.deb" "$NAME.deb.sha256" "$NAME.tar.gz" "$NAME.tar.gz.sha256")
  REPO_SLUG=$(cd "$REPO" && gh repo view --json nameWithOwner -q .nameWithOwner)
  if gh release view "$TAG" --repo "$REPO_SLUG" >/dev/null 2>&1; then
    gh release upload "$TAG" "${FILES[@]}" --clobber --repo "$REPO_SLUG"
    echo "Uploaded the Linux $DEBARCH packages to existing release $TAG."
  else
    gh release create "$TAG" "${FILES[@]}" --repo "$REPO_SLUG" \
      --target "$HEAD_SHA" --title "termica $VERSION" --generate-notes
    echo "Created release $TAG with the Linux $DEBARCH packages."
    echo "To add the Windows zips, run the Release workflow on main with replace_assets checked."
  fi
fi
