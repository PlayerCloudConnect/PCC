#!/usr/bin/env bash
# Build PCC as a real native PS5 app: dist/<TITLEID>/ with a home-screen tile.
#
#   scripts/build-native.sh
#
# WHAT THIS IS, AND WHAT IT REPLACES
# ----------------------------------
# scripts/make-native.py tried to turn the finished payload into a native app
# by patching it - ELF type, module names, the ABI bytes, a PROCPARAM segment.
# Six attempts, every one dead before main(). That approach cannot work: the
# PS5 loader resolves imports by NID hash, and no edit puts NIDs into a file
# that has none.
#
# This links a native binary from the start, with BlackBearReloaded's
# ps5-native-tool, which is what the native homebrew apps that do launch from
# the home screen use. Proven on the console first by tools/nativeproof -
# display memory, SDL, and a 976 MiB heap - before being pointed at PCC's own
# 43 MB. See docs/native-app.md.
#
# The objects are the SAME objects the payload build compiles. Only the link
# differs, because that is the only thing that actually differs: a title needs
# its own CRT, linker script, heap and symbol visibility.
#
# NEEDS
#   PS5_PAYLOAD_SDK        the payload SDK
#   PCC_NATIVE_TOOLING     a PS5_Vulkan or ps5-forwarder-manager checkout,
#                          for tooling/native (GPL-3.0-or-later: the CRT,
#                          ps5-pie.ld and the converter's source)
#   PCC_NATIVE_TOOL        the built ps5-native-tool
set -euo pipefail

ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
SDK=${PS5_PAYLOAD_SDK:?PS5_PAYLOAD_SDK is not set}
TOOLING=${PCC_NATIVE_TOOLING:-$HOME/ps5proof/vk}
TOOL=${PCC_NATIVE_TOOL:-$TOOLING/build/host/ps5-native-tool}
NATIVE=$TOOLING/tooling/native
# PCC needs the unwinder, so it needs the linker script that declares where
# the unwind tables are. The SDK's libunwind finds them through four boundary
# symbols - __eh_frame_start/end and __eh_frame_hdr_start/end - which the
# payload linker script defines and ps5-pie.ld does not; linking against
# ps5-pie.ld alone leaves exactly those four undefined, and nothing else.
#
# Not fixed by editing ps5-pie.ld, and not by --defsym: these need real
# section addresses and a zero would break unwinding silently. Upstream
# already has the variant, written for their own shader compiler's C++ - it
# INCLUDEs ps5-pie.ld and adds the four PROVIDE lines. Hence the -L below, so
# that INCLUDE resolves.
LDSCRIPT=$TOOLING/tooling/psbc/ps5-pie-unwind.ld

OUT=$ROOT/build/native
# An env TITLEID wins, so a native build can be tested under a spare id while
# the working tile keeps its own.
TITLEID=${TITLEID:-$(make -C "$ROOT" --no-print-directory print-TITLEID)}
VERSION=$(make -C "$ROOT" --no-print-directory print-VERSION)
APP=$ROOT/dist/$TITLEID

for f in "$NATIVE/app_crt.cpp" "$LDSCRIPT" "$TOOL"; do
    [ -e "$f" ] || { echo "missing: $f" >&2; exit 2; }
done
mkdir -p "$OUT"

say() { printf '\n== %s\n' "$*"; }

# ---- PCC's own objects, from the Makefile that owns them ------------------
# PCC's objects, kept apart from the payload's and compiled with
# PCC_NATIVE_APP. That define is what lets src/main.c exit the way a title
# must - a call the payload must never make, because there it would be aimed
# at the SceSysCore process websrv hijacked.
NATIVE_BUILD=build/native-obj
# PCC_NATIVE_EXTRA_CFLAGS lets a diagnostic build turn one thing off without
# editing sources, e.g.
#   PCC_NATIVE_EXTRA_CFLAGS=-DPCC_STEAM_NO_HID=1 scripts/build-native.sh
MAKEARGS=(BUILD="$NATIVE_BUILD"
          PCC_EXTRA_CFLAGS="-DPCC_NATIVE_APP=1 ${PCC_NATIVE_EXTRA_CFLAGS:-}")

say "compiling PCC ($VERSION) for the native target"
make -C "$ROOT" "${MAKEARGS[@]}" objs

# ---- the native CRT and PCC's native-only sources ------------------------
# clang with the SDK sysroot and nothing else: no crt1.o and no payload
# linker script, because app_crt.cpp below is the entry point.
cc() { PS5_PAYLOAD_SDK="$SDK" PS5_CLANG="$SDK/bin/clang" sh "$TOOLING/tooling/prospero-clang18" "$@"; }

say "compiling the native CRT and heap"
cc -std=c++20 -O2 -fno-exceptions -fno-rtti -c "$NATIVE/app_crt.cpp" -o "$OUT/app_crt.o"
cc -std=c++20 -O2 -fno-exceptions -fno-rtti -c "$NATIVE/app_cpp_runtime.cpp" -o "$OUT/app_cpp_runtime.o"
cc -std=gnu11 -O2 -Wall ${PCC_NATIVE_EXTRA_CFLAGS:-} -c "$ROOT/native/support.c" -o "$OUT/support.o"
# No -Wall: vendor/dlmalloc/malloc.c is included unmodified and warns here.
cc -std=gnu11 -O2 -I"$ROOT/native" ${PCC_NATIVE_EXTRA_CFLAGS:-} -c "$ROOT/native/pcc_heap.c" -o "$OUT/pcc_heap.o"

# ---- the link ------------------------------------------------------------
# PCC's library list comes from the Makefile, so there is one definition of
# what PCC links. It is written for the compiler driver, so -Wl, comes off for
# a raw lld invocation, and -L for the SDK's stub directory goes on, which the
# driver would otherwise have supplied.
# -pthread is a compiler-driver flag (it means -lpthread plus -D_REENTRANT);
# pkg-config --static --libs emits it and ld.lld rejects it outright. Mapped
# to the library it stands for; a repeated -lpthread costs the linker nothing.
LIBS=$(make -C "$ROOT" --no-print-directory print-LIBS     | sed -e 's/-Wl,//g' -e 's/-pthread/-lpthread/g')
RTC=$(make -C "$ROOT" --no-print-directory print-RTC_ARCHIVES "${MAKEARGS[@]}")
OBJS=$(make -C "$ROOT" --no-print-directory print-OBJS "${MAKEARGS[@]}")
CXXOBJS=$(make -C "$ROOT" --no-print-directory print-CXXOBJS "${MAKEARGS[@]}")
EXTRA="$(make -C "$ROOT" --no-print-directory print-FFDEC_OBJ "${MAKEARGS[@]}") $(make -C "$ROOT" --no-print-directory print-QR_OBJ "${MAKEARGS[@]}")"

# A title's libkernel is libkernel.prx, NOT libkernel_web.prx. The payload
# default is the browser flavour because payloads are injected into web
# process contexts; the first native attempt asked for libkernel_web and died
# before main() with CE-107750-0.
LIBS=${LIBS/-lkernel_web/-lkernel}

# The C++ and C runtimes, which PCC's payload link never names because it goes
# through the compiler driver and the driver adds them. A raw lld invocation
# does not, which is why the first attempt came back with 161 undefined
# symbols, 142 of them std::.
#
# libunwind and libc++abi are not optional here. PCC's xCloud backend is C++
# with exceptions - libdatachannel's API throws - and the link asks for
# std::current_exception, std::rethrow_exception and std::runtime_error. This
# is the question docs/native-app.md listed as untested: the native tooling's
# documented profile disables exceptions and does not link an unwinder, but
# this SDK ships both archives and ps5-pie.ld lays out .eh_frame and
# .gcc_except_table, so the parts are all here.
#
# One group, because libc++ <-> libc++abi <-> libunwind <-> libc cross-refer.
CXXRT="$SDK/target/lib/libc++.a $SDK/target/lib/libc++abi.a"
CXXRT="$CXXRT $SDK/target/lib/libunwind.a"
CXXRT="$CXXRT $SDK/target/lib/libc++experimental.a"
CXXRT="$CXXRT $SDK/target/lib/libpthread.a $SDK/target/lib/libc.a"

# The interposed symbols come from native/wrapped.txt - one list for this
# build and for the probe, so the probe cannot prove something about a
# different set of wraps.
WRAPS=()
while read -r sym; do
    sym=${sym%#*}
    sym=${sym// /}
    [ -n "$sym" ] && WRAPS+=("--wrap=$sym")
done < "$ROOT/native/wrapped.txt"

say "linking"
rm -f "$OUT/llvm-pie.elf"
cd "$ROOT"
"$SDK/bin/prospero-lld" -T "$LDSCRIPT" -L "$NATIVE" \
    --gc-sections --eh-frame-hdr --no-dynamic-linker \
    --error-limit=0 "${WRAPS[@]}" \
    --version-script "$ROOT/native/app-local.map" --exclude-libs=ALL -e _start \
    -o "$OUT/llvm-pie.elf" \
    "$OUT/app_crt.o" "$OUT/app_cpp_runtime.o" "$OUT/support.o" "$OUT/pcc_heap.o" \
    $OBJS $CXXOBJS $EXTRA \
    --start-group $RTC --end-group \
    -L"$SDK/target/lib" $LIBS \
    --start-group $CXXRT --end-group \
    --as-needed "$SDK"/target/lib/*.so \
    > "$OUT/link.txt" 2>&1 || true

if [ ! -f "$OUT/llvm-pie.elf" ]; then
    echo
    echo "LINK FAILED - $(grep -c 'undefined symbol' "$OUT/link.txt" || true) undefined symbols"
    echo "The unique names, which is the list of libc gaps to close:"
    grep -E "undefined symbol" "$OUT/link.txt" \
        | sed -E 's/.*undefined symbol: //' | sort -u > "$OUT/gaps.txt"
    cat "$OUT/gaps.txt"
    echo
    echo "other errors:"
    grep -E "duplicate symbol|error:" "$OUT/link.txt" \
        | grep -v "undefined symbol" | sort -u | head -20 || true
    echo "full log: $OUT/link.txt"
    exit 1
fi
ls -la "$OUT/llvm-pie.elf"

# ---- convert, sign, assemble --------------------------------------------
say "converting to a PS5 executable"
"$TOOL" link --in "$OUT/llvm-pie.elf" --out "$OUT/eboot.elf" \
    --stub-dir "$SDK/target/lib" \
    --module-sdk 0x02000009 --companion-sdk 0x08050001 --file-name eboot.elf

say "assembling $APP"
rm -rf "$APP"
mkdir -p "$APP/sce_sys" "$APP/sce_module"
"$TOOL" self --sign --in "$OUT/eboot.elf" --out "$APP/eboot.bin" --magic 0x1D3D154F

# Generated, not Sony's: see native/mklibc.sh and docs/native-app.md.
if [ ! -f "$OUT/libc.prx" ]; then
    bash "$ROOT/native/mklibc.sh" "$OUT/libc.prx"
fi
cp "$OUT/libc.prx" "$APP/sce_module/libc.prx"

python3 "$ROOT/scripts/mkparam-native.py" "$TITLEID" "$VERSION" "$APP/sce_sys/param.json"
cp "$ROOT/sce_sys/icon0.png" "$APP/sce_sys/icon0.png"

# Everything PCC opens at runtime, relative to its own folder.
for f in font.ttf ca-bundle.crt home-bg.jpg games-bg.jpg; do
    [ -f "$ROOT/assets/$f" ] && cp "$ROOT/assets/$f" "$APP/$f"
done
for d in icons intro; do
    [ -d "$ROOT/assets/$d" ] && cp -r "$ROOT/assets/$d" "$APP/$d"
done

"$TOOL" self --inspect --file "$APP/eboot.bin"
du -sh "$APP"
echo
echo "BUILD OK: $APP"
echo "push it with: python3 scripts/deploy.py <console> dist/$TITLEID"
