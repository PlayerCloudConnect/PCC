#!/usr/bin/env bash
# PCC Phase 2b-2 — add text rendering support to the SDK:
#   1) build openlibm (provides libm.a, which freetype/SDL2_ttf need)
#   2) install the already-built SDL2_ttf static lib + header by hand
# freetype is already installed (libfreetype.a + include/freetype2) from
# scripts/build-libs.sh.
set -euo pipefail

export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
WORK="$HOME/pcc-libbuild"
mkdir -p "$WORK"
LOG="$WORK/textlibs.log"
exec > >(tee "$LOG") 2>&1

source "$PS5_PAYLOAD_SDK/toolchain/prospero.sh"
echo "PREFIX=$PREFIX DESTDIR=$DESTDIR"
LIBDIR="$DESTDIR$PREFIX/lib"
INCDIR="$DESTDIR$PREFIX/include"

echo "=== [1/2] openlibm 0.8.6 (-> libopenlibm.a + libm.a symlink) ==="
cd "$WORK"
[ -f openlibm-0.8.6.tar.gz ] || wget -q -O openlibm-0.8.6.tar.gz \
  https://github.com/JuliaMath/openlibm/archive/refs/tags/v0.8.6.tar.gz
rm -rf openlibm-0.8.6
tar xf openlibm-0.8.6.tar.gz
cd openlibm-0.8.6
rm -rf build
"$CMAKE" -DCMAKE_BUILD_TYPE=Release \
         -DCMAKE_INSTALL_LIBDIR="/user/homebrew/lib" \
         -B build -S .
"$MAKE" -C build
"$MAKE" -C build install
# make -lm resolve to openlibm
ln -sf libopenlibm.a "$LIBDIR/libm.a"
"$PS5_CROSS_FIX_ROOT" "$DESTDIR$PREFIX" || true
echo "=== openlibm installed ==="
ls -la "$LIBDIR"/libopenlibm.a "$LIBDIR"/libm.a

echo
echo "=== [2/2] install SDL2_ttf static lib + header (built earlier) ==="
TTF="$WORK/SDL2_ttf-2.22.0"
if [ ! -f "$TTF/.libs/libSDL2_ttf.a" ]; then
  echo "ERROR: $TTF/.libs/libSDL2_ttf.a not found (was it built?)"; exit 1
fi
cp -v "$TTF/.libs/libSDL2_ttf.a" "$LIBDIR/"
mkdir -p "$INCDIR/SDL2"
cp -v "$TTF/SDL_ttf.h" "$INCDIR/SDL2/"
"$PS5_CROSS_FIX_ROOT" "$DESTDIR$PREFIX" || true
echo "=== SDL2_ttf installed ==="
ls -la "$LIBDIR"/libSDL2_ttf.a "$LIBDIR"/libfreetype.a "$INCDIR/SDL2/SDL_ttf.h"

echo
echo "=== sanity: link a tiny prog using TTF + freetype + m ==="
cat > /tmp/ttftest.c <<'EOF'
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <SDL_ttf.h>
int main(void){ SDL_SetMainReady(); return TTF_Init(); }
EOF
"$CC" -I"$INCDIR" -I"$INCDIR/SDL2" -D_REENTRANT -D_THREAD_SAFE \
  /tmp/ttftest.c "$LIBDIR/libSDL2_ttf.a" "$LIBDIR/libfreetype.a" "$LIBDIR/libSDL2.a" \
  -lm -lSceSystemService -lSceUserService -lScePad -lSceAudioOut \
  -lSceVideoOut -lSceKeyboard -lSceImeDialog -o /tmp/ttftest.elf \
  && echo "LINK OK -> text libs are usable" || echo "LINK FAILED"
rm -f /tmp/ttftest.c /tmp/ttftest.elf
echo "=== PCC TEXT LIBS BUILD COMPLETE ==="
