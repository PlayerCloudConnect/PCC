#!/usr/bin/env bash
# PCC — cross-compile ihslib (Steam Remote Play) for the ps5-payload SDK.
#
# Produces libihslib.a plus the libprotobuf-c.a it needs. Run
# scripts/setup-steam.sh first.
#
# Three things this has to arrange that are not obvious:
#
#  1. protobuf-c: only the RUNTIME is wanted. Its own build system wants a C++
#     protobuf and a code generator, none of which we need because ihslib ships
#     its generated sources - so the single runtime translation unit is compiled
#     directly instead of running that build at all.
#  2. pkg-config files: ihslib looks for SDL2 and protobuf-c through
#     pkg_check_modules, and prospero-pkg-config is hardwired to the sysroot's
#     pkgconfig directory, which has neither (SDL2 here was hand-built). Both
#     .pc files are written if missing.
#  3. The same force-included socket headers as the chiaki build: the PS5 libc
#     does not pull socket declarations in transitively the way glibc does.
set -euo pipefail

export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
ROOT="$HOME/pcc-steam"
IHS_SRC="$ROOT/ihslib"
PBC_SRC="$ROOT/protobuf-c"
BUILD="$ROOT/build/ihslib"
SDK_HB="$PS5_PAYLOAD_SDK/target/user/homebrew"

mkdir -p "$ROOT/build"

# Output goes to the terminal rather than being redirected into a log from
# inside the script, so whoever runs it sees what it is doing. Pipe it into
# tee yourself if you want a copy.

# WSL leaks the Windows PATH, whose "(x86)" parentheses break /bin/sh inside
# generated build rules. Same fix as build-chiaki.sh, and it must be set before
# configure so the generated makefiles capture the clean PATH.
export PATH="$PS5_PAYLOAD_SDK/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"

source "$PS5_PAYLOAD_SDK/toolchain/prospero.sh"

[ -d "$IHS_SRC" ] || { echo "ERROR: $IHS_SRC missing - run scripts/setup-steam.sh"; exit 1; }
[ -d "$PBC_SRC" ] || { echo "ERROR: $PBC_SRC missing - run scripts/setup-steam.sh"; exit 1; }

# ---------------------------------------------------------------- protobuf-c
echo "=== build the protobuf-c runtime ==="
PBC_OUT="$ROOT/build/protobuf-c"
mkdir -p "$PBC_OUT"

# protobuf-c.c needs its own generated config for PACKAGE_VERSION etc. when
# built outside autotools; the runtime only reads a couple of defines, so
# supply them on the command line rather than running configure for a
# cross-target.
"$CC" -c -O2 -fPIC \
    -I"$PBC_SRC" \
    -DPACKAGE_VERSION='"1.5.0"' \
    -DHAVE_PROTO3=1 \
    -o "$PBC_OUT/protobuf-c.o" \
    "$PBC_SRC/protobuf-c/protobuf-c.c"
"$AR" rcs "$PBC_OUT/libprotobuf-c.a" "$PBC_OUT/protobuf-c.o"
"$RANLIB" "$PBC_OUT/libprotobuf-c.a" 2>/dev/null || true

install -d "$SDK_HB/include/protobuf-c" "$SDK_HB/lib/pkgconfig"
install -m 644 "$PBC_SRC/protobuf-c/protobuf-c.h" "$SDK_HB/include/protobuf-c/protobuf-c.h"
install -m 644 "$PBC_OUT/libprotobuf-c.a" "$SDK_HB/lib/libprotobuf-c.a"

cat > "$SDK_HB/lib/pkgconfig/libprotobuf-c.pc" <<'PC'
prefix=/user/homebrew
exec_prefix=${prefix}
libdir=${exec_prefix}/lib
includedir=${prefix}/include

Name: libprotobuf-c
Description: Protocol Buffers C runtime (PCC cross-build, runtime only)
Version: 1.5.0
Libs: -L${libdir} -lprotobuf-c
Cflags: -I${includedir}
PC
echo "installed: $SDK_HB/lib/libprotobuf-c.a"

# ---------------------------------------------------------------------- mbedTLS
# Required in practice, not optional: ihslib's frame_crypto.c includes
# <mbedtls/md.h> whichever backend CMake selects, so the OpenSSL path does not
# build. Recipe (version, the three config switches, the cmake flags) is the
# pacbrew one for this SDK, which is a combination already proven here.
MBEDTLS_VER=3.6.4
MBED_SRC="$ROOT/mbedtls-$MBEDTLS_VER"

if [ ! -f "$SDK_HB/lib/libmbedcrypto.a" ]; then
    [ -d "$MBED_SRC" ] || { echo "ERROR: $MBED_SRC missing - run scripts/setup-steam.sh"; exit 1; }
    echo "=== configure mbedtls $MBEDTLS_VER ==="
    ( cd "$MBED_SRC"
      python3 scripts/config.py set MBEDTLS_HAVE_SSE2
      python3 scripts/config.py set MBEDTLS_THREADING_C
      python3 scripts/config.py set MBEDTLS_THREADING_PTHREAD
      "$CMAKE" -DCMAKE_BUILD_TYPE=Release \
               -DENABLE_TESTING=NO \
               -DENABLE_PROGRAMS=NO \
               -B build -S .
      echo "=== build mbedtls ==="
      "$MAKE" -C build -j"$(nproc)"
      echo "=== install mbedtls into the sysroot ==="
      "$MAKE" -C build DESTDIR="$PS5_PAYLOAD_SDK/target" install )
else
    echo "=== mbedtls already in the sysroot, skipping ==="
fi
ls -la "$SDK_HB/lib"/libmbed*.a

# -------------------------------------------------------------------- SDL2 pc
# SDL2 in this sysroot was hand-built and shipped no pkg-config file, but
# ihslib finds SDL2 only through pkg_check_modules - and without it there is no
# thread backend at all.
if [ ! -f "$SDK_HB/lib/pkgconfig/sdl2.pc" ]; then
    echo "=== writing an sdl2.pc for the hand-built SDL2 ==="
    cat > "$SDK_HB/lib/pkgconfig/sdl2.pc" <<'PC'
prefix=/user/homebrew
exec_prefix=${prefix}
libdir=${exec_prefix}/lib
includedir=${prefix}/include

Name: sdl2
Description: Simple DirectMedia Layer (PCC cross-build)
Version: 2.30.0
Libs: -L${libdir} -lSDL2
Cflags: -I${includedir}/SDL2 -D_REENTRANT
PC
fi

# ---------------------------------------------------------------------- ihslib
echo "=== configure ihslib ==="
rm -rf "$BUILD"
IHS_FORCE_INC="-include sys/socket.h -include netinet/in.h -include arpa/inet.h -include netdb.h -include unistd.h"

# ihslib expects a FindMbedTLS module to set MBEDTLS_FOUND, MBEDTLS_INCLUDE_DIRS
# and MBEDCRYPTO_LIBRARY, and ships none - mbedTLS's own CMake package exports
# different names. Its CMakeLists only calls find_package when MBEDTLS_FOUND is
# false, so handing it the three variables skips the search entirely. These are
# host-absolute on purpose: they become -I and link paths for the compiler,
# which already has --sysroot pointing at the same tree.
"$CMAKE" -S "$IHS_SRC" -B "$BUILD" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_FLAGS="$IHS_FORCE_INC" \
    -DCMAKE_PREFIX_PATH=/user/homebrew \
    -DOPENSSL_ROOT_DIR=/user/homebrew \
    -DMBEDTLS_FOUND=ON \
    -DMBEDTLS_INCLUDE_DIRS="$SDK_HB/include" \
    -DMBEDCRYPTO_LIBRARY="$SDK_HB/lib/libmbedcrypto.a" \
    -DIHSLIB_SAMPLES=OFF \
    -DIHSLIB_CODEGEN=OFF \
    -DIHSLIB_SANITIZE_ADDRESS=OFF \
    -DIHSLIB_SANITIZE_UNDEFINED=OFF \
    -DIHSLIB_SANITIZE_THREAD=OFF

echo "=== available targets ==="
"$CMAKE" --build "$BUILD" --target help 2>/dev/null | head -30 || true

# Only the library. ihslib's CMake has no switch for its test targets, and they
# are built as part of "all" without the protobuf-c include directory the
# library targets get - so "all" fails on tests we have no use for here.
echo "=== build ihslib ==="
"$CMAKE" --build "$BUILD" --target ihslib -j"$(nproc)"

# The gamepad path. ihslib sends controllers as HID reports through a provider,
# and the SDL provider is a separate target - without it there is no pad input
# at all, since the input channel itself only carries keyboard, mouse and touch.
echo "=== build the SDL HID provider (gamepad input) ==="
"$CMAKE" --build "$BUILD" --target ihslib-hid-sdl -j"$(nproc)" || \
    echo "WARNING: ihslib-hid-sdl failed - pad input will be unavailable"

echo "=== result ==="
find "$BUILD" -name '*.a' -exec ls -la {} +
echo "=== STEAM LIB BUILD COMPLETE ==="
