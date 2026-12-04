#!/usr/bin/env bash
# PCC Phase 3 — cross-compile libchiaki (chiaki-ngc core) for the ps5-payload SDK.
# Uses prospero-cmake (our proven toolchain) + the prebuilt pacbrew ports for
# openssl/opus/curl/json-c. GUI/CLI/tests/ffmpeg all off; nanopb + jerasure +
# miniupnpc from submodule/external project. Produces libchiaki.a.
#
# Prereqs on the host: protoc + python protobuf (for nanopb codegen), already
# have clang-18/cmake/llvm-ranlib-18.
set -euo pipefail

export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
ROOT="$HOME/pcc-chiaki"
SRC="$ROOT/chiaki-ngc"
PORTS="$ROOT/ports/opt/ps5-payload-sdk/target/user/homebrew"
BUILD="$ROOT/build/chiaki"
LOG="$ROOT/chiaki-build.log"
mkdir -p "$ROOT/build"
exec > >(tee "$LOG") 2>&1

# Sanitize PATH to Linux-only dirs. WSL leaks the Windows PATH (e.g.
# "/mnt/c/Program Files (x86)/...") into the environment; cmake bakes that PATH
# into the nanopb protobuf codegen rule, and the unescaped "(x86)" parentheses
# break /bin/sh ('Syntax error: "(" unexpected'). Must be set BEFORE configure
# so the generated makefile captures the clean PATH.
export PATH="$PS5_PAYLOAD_SDK/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"

source "$PS5_PAYLOAD_SDK/toolchain/prospero.sh"

# The ports must already be installed INTO the SDK sysroot (run install-ports.sh
# first). prospero-cmake's find-root is CMAKE_SYSROOT with MODE=ONLY and
# prospero-pkg-config is hardwired to $SDK/target/user/homebrew, so the deps are
# found via the TARGET-RELATIVE prefix /user/homebrew (re-rooted under sysroot),
# NOT via a host-absolute path (that gets re-rooted into nonsense under ONLY).
SDK_HB="$PS5_PAYLOAD_SDK/target/user/homebrew"
if [ ! -e "$SDK_HB/lib/libcurl.a" ]; then
  echo "ERROR: $SDK_HB/lib/libcurl.a missing — run scripts/install-ports.sh first."
  exit 1
fi

echo "=== configure chiaki-lib ==="
rm -rf "$BUILD"
# Force-include the BSD socket/POSIX headers for the whole build. chiaki's
# non-Win32/non-Switch path assumes glibc pulls these in transitively, but the
# PS5 (FreeBSD-based) libc does not, so send/recv/socket/etc. come up as
# "undeclared function". Force-including fixes that class across every TU
# without touching each file's platform #ifdefs.
CHIAKI_FORCE_INC="-include sys/socket.h -include netinet/in.h -include arpa/inet.h -include netdb.h -include unistd.h"
"$CMAKE" -S "$SRC" -B "$BUILD" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_FLAGS="$CHIAKI_FORCE_INC" \
  -DCMAKE_CXX_FLAGS="$CHIAKI_FORCE_INC" \
  -DCMAKE_PREFIX_PATH=/user/homebrew \
  -DOPENSSL_ROOT_DIR=/user/homebrew \
  -DCHIAKI_ENABLE_TESTS=OFF \
  -DCHIAKI_ENABLE_CLI=OFF \
  -DCHIAKI_ENABLE_GUI=OFF \
  -DCHIAKI_ENABLE_BOREALIS=OFF \
  -DCHIAKI_ENABLE_ANDROID=OFF \
  -DCHIAKI_ENABLE_STEAMDECK_NATIVE=OFF \
  -DCHIAKI_ENABLE_SETSU=OFF \
  -DCHIAKI_ENABLE_SPEEX=OFF \
  -DCHIAKI_ENABLE_STEAM_SHORTCUT=OFF \
  -DCHIAKI_ENABLE_PI_DECODER=OFF \
  -DCHIAKI_ENABLE_FFMPEG_DECODER=OFF \
  -DCHIAKI_USE_SYSTEM_CURL=ON \
  -DCHIAKI_USE_SYSTEM_JERASURE=OFF \
  -DCHIAKI_USE_SYSTEM_NANOPB=OFF \
  -DCHIAKI_LIB_MINIUPNPC_EXTERNAL_PROJECT=ON \
  -DCHIAKI_LIB_ENABLE_OPUS=ON

echo "=== build chiaki-lib ==="
"$CMAKE" --build "$BUILD" --target chiaki-lib -j"$(nproc)"

echo "=== result ==="
find "$BUILD" -name 'libchiaki*.a' -exec ls -la {} +
echo "=== CHIAKI BUILD COMPLETE ==="
