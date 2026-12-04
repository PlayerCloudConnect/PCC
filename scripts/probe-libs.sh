#!/usr/bin/env bash
# Probe what the SDK sysroot provides (libm, libsamplerate) and what SDL2 demands at link time.
set -uo pipefail
export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
source "$PS5_PAYLOAD_SDK/toolchain/prospero.sh"

echo "=== sysroot lib search paths (from clang -print-search-dirs) ==="
"$CC" -print-search-dirs 2>&1 | tr ':' '\n' | grep -iE 'lib|target|homebrew' || true

echo
echo "=== look for libm / libopenlibm / libsamplerate anywhere in the SDK ==="
find /opt/ps5-payload-sdk -iname 'libm.*' -o -iname 'libopenlibm.*' -o -iname 'libsamplerate.*' 2>/dev/null || true

echo
echo "=== homebrew lib dir contents ==="
ls -1 /opt/ps5-payload-sdk/target/user/homebrew/lib 2>&1 || true

echo
echo "=== is libSDL2_ttf.a present (built but maybe not installed)? ==="
find ~/pcc-libbuild/SDL2_ttf-2.22.0 -name 'libSDL2_ttf.a' 2>/dev/null || echo "none in build tree"
ls -1 /opt/ps5-payload-sdk/target/user/homebrew/lib/libSDL2_ttf.a 2>&1 || echo "not installed"

echo
echo "=== sdl2-config --libs (what final link will pull in) ==="
SDLCFG=/opt/ps5-payload-sdk/target/user/homebrew/bin/sdl2-config
if [ -x "$SDLCFG" ]; then "$SDLCFG" --libs 2>&1; else echo "no sdl2-config"; fi

echo
echo "=== SDL2.pc Libs / Libs.private ==="
for pc in /opt/ps5-payload-sdk/target/user/homebrew/lib/pkgconfig/sdl2.pc; do
  [ -f "$pc" ] && grep -iE 'Libs' "$pc"
done

echo
echo "=== does toolchain resolve -lm on a trivial link? ==="
TMPC=$(mktemp /tmp/mtest.XXXX.c)
echo 'int main(void){return 0;}' > "$TMPC"
"$CC" "$TMPC" -lm -o /tmp/mtest.elf 2>&1 && echo "LINK -lm OK" || echo "LINK -lm FAILED"
rm -f "$TMPC" /tmp/mtest.elf
echo "=== PROBE DONE ==="
