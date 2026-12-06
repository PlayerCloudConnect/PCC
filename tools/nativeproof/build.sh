#!/usr/bin/env bash
# Build the display-memory probe as a real native PS5 title.
#
#   ./build.sh            -> dist/PPSA99778/{eboot.bin,sce_sys,sce_module}
#
# WHAT THIS IS NOT
# ----------------
# Not the five failed attempts repeated. Those patched a payload after the
# fact - e_type, module names, PROCPARAM, the ABI bytes - and every one died
# before main() because a payload's dynamic imports are plain ELF symbol
# names and Sony's loader resolves imports by NID hash. No amount of patching
# puts NIDs in a file that has none.
#
# This links the binary the way the loader wants in the first place, with
# BlackBearReloaded's ps5-native-tool, which is what the three native PS5
# homebrew apps that do launch from the home screen use. The converter and
# its CRT are GPL-3.0-or-later and live outside this repo; PROOF_TOOLING
# points at a checkout.
#
# Needs, in WSL:
#   PS5_PAYLOAD_SDK            the payload SDK (clang, lld, stubs, SDL2)
#   PROOF_TOOLING              a PS5_Vulkan or ps5-forwarder-manager checkout
#   PROOF_NATIVE_TOOL          the built ps5-native-tool
set -euo pipefail

SDK=${PS5_PAYLOAD_SDK:-/opt/ps5-payload-sdk}
TOOLING=${PROOF_TOOLING:-$HOME/ps5proof/vk}
TOOL=${PROOF_NATIVE_TOOL:-$TOOLING/build/host/ps5-native-tool}

NATIVE=$TOOLING/tooling/native
HB=$SDK/target/user/homebrew
HERE=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
# The native app's production pieces - heap, support, symbol map,
# libc.prx generator - live in native/, not here. This probe uses the
# same files the real build does, deliberately: a probe that proves
# something about different code proves nothing.
NATIVEDIR=$HERE/../../native
OUT=$HERE/build
TITLEID=${TITLEID:-PPSA99778}
APP=$HERE/dist/$TITLEID

for f in "$NATIVE/app_crt.cpp" "$NATIVE/ps5-pie.ld" "$TOOL"; do
    [ -e "$f" ] || { echo "missing: $f" >&2; exit 2; }
done

mkdir -p "$OUT"

# clang with the SDK sysroot and NOTHING else - no crt1.o, no payload linker
# script. The SDK's own prospero-clang wrapper adds both, which is right for a
# payload and wrong here: app_crt.cpp below is the entry point.
cc() { PS5_PAYLOAD_SDK="$SDK" PS5_CLANG="$SDK/bin/clang" sh "$TOOLING/tooling/prospero-clang18" "$@"; }

echo "== compiling"
# Exceptions and RTTI off, which is the profile the converter's runtime is
# documented against. PCC's own C sources do not use either; the xCloud
# backend does, and that is the one part this probe deliberately leaves out.
cc -std=c++20 -O2 -fno-exceptions -fno-rtti -c "$NATIVE/app_crt.cpp" -o "$OUT/app_crt.o"
cc -std=c++20 -O2 -fno-exceptions -fno-rtti -c "$NATIVE/app_cpp_runtime.cpp" -o "$OUT/app_cpp_runtime.o"
cc -std=gnu11 -O2 -Wall -I"$HB/include" -I"$HB/include/SDL2" -D_REENTRANT -D_THREAD_SAFE \
   -c "$HERE/probe.c" -o "$OUT/probe.o"
cc -std=gnu11 -O2 -Wall -c "$NATIVEDIR/support.c" -o "$OUT/support.o"
# PCC's own heap. -I"$HERE" so pcc_heap.c can include vendor/dlmalloc/malloc.c
# by its repository path. NOT -Wall here: malloc.c is vendored unmodified and
# warns under this compiler, and the alternative is editing a file whose whole
# value is that it is the author's.
cc -std=gnu11 -O2 -I"$NATIVEDIR" -c "$NATIVEDIR/pcc_heap.c" -o "$OUT/pcc_heap.o"

# The interposed symbols come from native/wrapped.txt - one list for this
# build and for the probe, so the probe cannot prove something about a
# different set of wraps.
WRAPS=()
while read -r sym; do
    sym=${sym%#*}
    sym=${sym// /}
    [ -n "$sym" ] && WRAPS+=("--wrap=$sym")
done < "$NATIVEDIR/wrapped.txt"

echo "== linking the intermediate PIE"
rm -f "$OUT/llvm-pie.elf"
"$SDK/bin/prospero-lld" -T "$NATIVE/ps5-pie.ld" \
    --gc-sections --eh-frame-hdr --no-dynamic-linker \
    --error-limit=0     "${WRAPS[@]}" \
    --wrap=malloc --wrap=calloc --wrap=realloc --wrap=free \
    --wrap=posix_memalign --wrap=memalign --wrap=strdup \
    --version-script "$NATIVEDIR/app-local.map" --exclude-libs=ALL -e _start \
    -o "$OUT/llvm-pie.elf" \
    "$OUT/app_crt.o" "$OUT/app_cpp_runtime.o" "$OUT/probe.o" "$OUT/support.o" \
    "$OUT/pcc_heap.o" \
    --start-group \
        "$HB/lib/libSDL2.a" "$HB/lib/libm.a" \
        "$SDK/target/lib/libc.a" "$SDK/target/lib/libpthread.a" \
    --end-group \
    --as-needed "$SDK"/target/lib/*.so \
    > "$OUT/link.txt" 2>&1 || true
if [ ! -f "$OUT/llvm-pie.elf" ]; then
    echo "LINK FAILED - $(grep -c 'undefined symbol' "$OUT/link.txt" || true) undefined:"
    grep -E "undefined symbol|duplicate symbol|error:" "$OUT/link.txt" \
        | sed -E 's/^ld.lld: error: //' | sort | uniq -c | sort -rn \
        | cut -c1-140 | head -"${PROOF_ERRS:-60}"
    exit 1
fi
ls -la "$OUT/llvm-pie.elf"

echo "== converting to a PS5 executable"
"$TOOL" link --in "$OUT/llvm-pie.elf" --out "$OUT/eboot.elf" \
    --stub-dir "$SDK/target/lib" \
    --module-sdk 0x02000009 --companion-sdk 0x08050001 --file-name eboot.elf

echo "== wrapping as a development FSELF"
rm -rf "$APP"
mkdir -p "$APP/sce_sys" "$APP/sce_module"
"$TOOL" self --sign --in "$OUT/eboot.elf" --out "$APP/eboot.bin" --magic 0x1D3D154F

python3 "$HERE/mkparam.py" "$TITLEID" "$APP/sce_sys/param.json"
cp "$HERE/../../assets/icon0.png" "$APP/sce_sys/icon0.png"

# The loader expects a C library companion next to eboot.bin. Generated by
# mklibc.sh, not taken off the console: PCC cannot ship Sony's libc.prx, and
# the generated one is GPL and reproduces byte for byte. Cached in build/,
# because this folder is rebuilt from scratch every run.
if [ ! -f "$OUT/libc.prx" ]; then
    bash "$NATIVEDIR/mklibc.sh" "$OUT/libc.prx"
fi
cp "$OUT/libc.prx" "$APP/sce_module/libc.prx"

"$TOOL" self --inspect --file "$APP/eboot.bin"
du -sh "$APP"
echo "BUILD OK: $APP"
