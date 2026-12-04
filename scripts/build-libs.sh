#!/usr/bin/env bash
# PCC Phase 2 — build SDL2 + freetype + SDL2_ttf into the ps5-payload SDK.
# Replicates the pacbrew PKGBUILD build steps directly (no pacman/makepkg).
set -euo pipefail

export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
WORK="$HOME/pcc-libbuild"
mkdir -p "$WORK"
LOG="$WORK/build.log"
exec > >(tee "$LOG") 2>&1

echo "=== [1/3] SDL2 (software video + input; GL/Vulkan off, no mesa) ==="
cd "$WORK"
[ -d SDL ] || git clone --depth 1 https://github.com/ps5-payload-dev/SDL.git SDL
source "$PS5_PAYLOAD_SDK/toolchain/prospero.sh"
cd SDL
rm -rf build
"$CMAKE" -DCMAKE_BUILD_TYPE=Release \
  -DSDL_SHARED=OFF -DSDL_STATIC=ON \
  -DSDL_OPENGL=OFF -DSDL_OPENGLES=OFF -DSDL_VULKAN=OFF \
  -DSDL_LOADSO=YES -DSDL_LIBSAMPLERATE=OFF \
  -B build -S .
"$MAKE" -C build
"$MAKE" -C build install
"$PS5_CROSS_FIX_ROOT" "$DESTDIR$PREFIX"
echo "=== SDL2 installed ==="

echo
echo "=== [2/3] freetype (lean: no png/zlib/bz2/harfbuzz) ==="
cd "$WORK"
[ -f freetype-2.13.2.tar.gz ] || wget -q http://download.savannah.gnu.org/releases/freetype/freetype-2.13.2.tar.gz
rm -rf freetype-2.13.2
tar xf freetype-2.13.2.tar.gz
source "$PS5_PAYLOAD_SDK/toolchain/prospero.sh"
cd freetype-2.13.2
./configure --prefix="$PREFIX" --host=x86_64-pc-freebsd \
  --enable-static --disable-shared \
  --with-zlib=no --with-bzip2=no --with-png=no --with-harfbuzz=no \
  --enable-freetype-config
"$MAKE"
"$MAKE" install
"$PS5_CROSS_FIX_ROOT" "$DESTDIR$PREFIX"
echo "=== freetype installed ==="

echo
echo "=== [3/3] SDL2_ttf (harfbuzz disabled, per recipe) ==="
cd "$WORK"
[ -f SDL2_ttf-2.22.0.tar.gz ] || wget -q https://libsdl.org/projects/SDL_ttf/release/SDL2_ttf-2.22.0.tar.gz
rm -rf SDL2_ttf-2.22.0
tar xf SDL2_ttf-2.22.0.tar.gz
source "$PS5_PAYLOAD_SDK/toolchain/prospero.sh"
export PATH="$DESTDIR$PREFIX/bin:$PATH"
export PKG_CONFIG_PATH="$DESTDIR$PREFIX/lib/pkgconfig"
cd SDL2_ttf-2.22.0
./configure --prefix="$PREFIX" --host=x86_64-pc-freebsd \
  --enable-static --disable-shared \
  --disable-freetype-builtin --disable-harfbuzz-builtin --disable-harfbuzz
"$MAKE"
"$MAKE" install
"$PS5_CROSS_FIX_ROOT" "$DESTDIR$PREFIX"
echo "=== SDL2_ttf installed ==="

echo
echo "=== DONE — installed libs in $DESTDIR$PREFIX/lib: ==="
ls -la "$DESTDIR$PREFIX/lib" | grep -iE 'SDL2|freetype' || true
echo "=== PCC LIBS BUILD COMPLETE ==="
