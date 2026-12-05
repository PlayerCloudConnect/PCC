#!/usr/bin/env bash
# PCC — cross-compile libdatachannel (WebRTC) for the ps5-payload SDK.
#
# Run scripts/setup-xcloud.sh first. Produces libdatachannel-static.a plus its
# bundled libjuice, usrsctp and libsrtp archives.
#
# Choices worth stating:
#   - OpenSSL, not mbedTLS. Both are in the sysroot now, and libdatachannel
#     takes either, but OpenSSL is what the rest of PCC already links (chiaki
#     pulls it in), so this keeps one crypto library in the binary.
#   - No websocket support. xCloud negotiates over plain HTTPS - the SDP offer
#     is POSTed and the answer polled - so the websocket client would only add
#     surface.
#   - The same force-included socket headers as the chiaki and ihslib builds:
#     the PS5's libc does not pull socket declarations in transitively the way
#     glibc does.
#
# Output goes to the terminal rather than a log file, so whoever runs it can
# see what it is doing. Pipe it into tee if you want a copy.
set -euo pipefail

export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
ROOT="$HOME/pcc-xcloud"
SRC="$ROOT/libdatachannel"
BUILD="$ROOT/build/libdatachannel"
SDK_HB="$PS5_PAYLOAD_SDK/target/user/homebrew"

mkdir -p "$ROOT/build"

# WSL leaks the Windows PATH, whose "(x86)" parentheses break /bin/sh inside
# generated build rules. Set before configure so the makefiles capture it.
export PATH="$PS5_PAYLOAD_SDK/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"

source "$PS5_PAYLOAD_SDK/toolchain/prospero.sh"

[ -d "$SRC" ] || { echo "ERROR: $SRC missing - run scripts/setup-xcloud.sh"; exit 1; }

FORCE_INC="-include sys/socket.h -include netinet/in.h -include arpa/inet.h -include netdb.h -include unistd.h"

echo "=== configure libdatachannel ==="
rm -rf "$BUILD"
"$CMAKE" -S "$SRC" -B "$BUILD" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_FLAGS="$FORCE_INC" \
    -DCMAKE_CXX_FLAGS="$FORCE_INC" \
    -DCMAKE_PREFIX_PATH=/user/homebrew \
    -DOPENSSL_ROOT_DIR=/user/homebrew \
    -DBUILD_SHARED_LIBS=OFF \
    -DUSE_MBEDTLS=OFF \
    -DUSE_GNUTLS=OFF \
    -DUSE_NICE=OFF \
    -DNO_WEBSOCKET=ON \
    -DNO_EXAMPLES=ON \
    -DNO_TESTS=ON

echo "=== build libdatachannel ==="
"$CMAKE" --build "$BUILD" --target datachannel-static -j"$(nproc)"

echo "=== result ==="
find "$BUILD" -name '*.a' -exec ls -la {} +
echo "=== XCLOUD LIB BUILD COMPLETE ==="
