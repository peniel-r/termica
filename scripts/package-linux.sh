#!/usr/bin/env bash
# Package a staged Termica Linux build (zig build -Drelease=true --prefix STAGE)
# into a .deb and a .tar.gz.
# Usage: package-linux.sh <repo-dir> <stage-dir> <output-dir>
set -euo pipefail

REPO=$(realpath "$1"); STAGE=$(realpath "$2"); OUT=$(realpath -m "$3")
VERSION=$(tr -d '[:space:]' < "$STAGE/bin/VERSION")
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
