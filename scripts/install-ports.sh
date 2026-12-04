#!/usr/bin/env bash
# PCC Phase 3 — install the prebuilt pacbrew ports INTO the SDK sysroot.
#
# Why: prospero-cmake's find-root is CMAKE_SYSROOT (= $SDK/target) with
# FIND_ROOT_PATH_MODE_{LIBRARY,INCLUDE,PACKAGE}=ONLY, and prospero-pkg-config
# HARD-OVERRIDES PKG_CONFIG_PATH/LIBDIR to $SDK/target/user/homebrew. So the
# ONLY place cmake + pkg-config will look for openssl/opus/curl/json-c is the
# SDK's own homebrew tree. The pacbrew tarball is laid out exactly to be
# dropped there (opt/ps5-payload-sdk/target/user/homebrew/...).
#
# We EXCLUDE the UI libs we hand-built (SDL2 / freetype / SDL2_ttf / openlibm)
# so the proven Phase-2 PCC build keeps linking against OUR versions (software
# framebuffer, GL off) instead of pacbrew's GL-enabled SDL2.
set -euo pipefail

SDK=/opt/ps5-payload-sdk
SRC="$HOME/pcc-chiaki/ports/opt/ps5-payload-sdk/target/user/homebrew"
DST="$SDK/target/user/homebrew"

[ -d "$SRC/lib" ] || { echo "ERROR: ports not found at $SRC (run setup-chiaki.sh first)"; exit 1; }
[ -d "$DST/lib" ] || { echo "ERROR: SDK homebrew not found at $DST"; exit 1; }

# Use sudo only if the destination is not writable by us.
SUDO=""
if [ ! -w "$DST/lib" ]; then SUDO="sudo"; fi
echo "=== installing ports -> $DST  (sudo: ${SUDO:-no}) ==="

command -v rsync >/dev/null 2>&1 || { echo "ERROR: rsync not installed (sudo apt install rsync)"; exit 1; }

# --- libraries (keep OUR SDL2/freetype/SDL2_ttf/openlibm) ---
$SUDO rsync -a \
  --exclude 'libSDL2*.a' \
  --exclude 'libfreetype*.a' \
  --exclude 'libSDL2_ttf*.a' \
  --exclude 'libopenlibm*.a' \
  --exclude 'pkgconfig/sdl2.pc' \
  --exclude 'pkgconfig/SDL2.pc' \
  --exclude 'pkgconfig/SDL2_*.pc' \
  --exclude 'pkgconfig/freetype2.pc' \
  --exclude 'pkgconfig/openlibm.pc' \
  "$SRC/lib/" "$DST/lib/"

# --- headers (keep OUR SDL2/freetype headers) ---
$SUDO rsync -a \
  --exclude 'SDL2' --exclude 'SDL2/**' \
  --exclude 'freetype2' --exclude 'freetype2/**' \
  --exclude 'freetype' --exclude 'freetype/**' \
  --exclude 'ft2build.h' \
  "$SRC/include/" "$DST/include/"

# --- libdata/pkgconfig (meson-style .pc for some ports) ---
if [ -d "$SRC/libdata/pkgconfig" ]; then
  $SUDO rsync -a "$SRC/libdata/" "$DST/libdata/" || true
fi

echo
echo "=== verify chiaki deps landed in the SDK ==="
for l in libcurl.a libssl.a libcrypto.a libopus.a libjson-c.a; do
  [ -e "$DST/lib/$l" ] && echo "  OK   $l" || echo "  MISS $l"
done
echo "--- pkg-config files ---"
for p in libcurl.pc openssl.pc opus.pc json-c.pc; do
  [ -e "$DST/lib/pkgconfig/$p" ] && echo "  OK   $p" || echo "  MISS $p"
done
echo "--- headers ---"
for h in curl/curl.h openssl/ssl.h opus/opus.h json-c/json.h; do
  [ -e "$DST/include/$h" ] && echo "  OK   $h" || echo "  MISS $h"
done
echo
echo "=== verify OUR UI libs were preserved ==="
for l in libSDL2.a libSDL2_ttf.a libfreetype.a libm.a; do
  [ -e "$DST/lib/$l" ] && echo "  OK   $l" || echo "  MISS $l"
done
echo "=== INSTALL PORTS DONE ==="
