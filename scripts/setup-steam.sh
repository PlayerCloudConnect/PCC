#!/usr/bin/env bash
# PCC — fetch the sources needed for the Steam Remote Play backend.
#
#   ihslib      the Steam In-Home Streaming protocol (discovery, authorization,
#               streaming), LGPL-3.0, a reverse-engineering of the Steam Link
#               hardware. Plain C11 + CMake, and it hands the application
#               ENCODED video/audio buffers, which is the same shape libchiaki
#               gives us - so PCC's existing FFmpeg decode, SDL audio sink and
#               pad handling carry it unchanged.
#   protobuf-c  ihslib's one dependency we do not already have. Only the
#               runtime is needed: ihslib ships its generated .pb-c.c sources,
#               so the protoc-c code generator never runs here.
#
# Crypto comes from the OpenSSL already in the sysroot (ihslib prefers mbedTLS
# and falls back to OpenSSL), and threads come from SDL2, which we have.
set -euo pipefail

ROOT="$HOME/pcc-steam"
mkdir -p "$ROOT"

clone_or_update() {
    local url="$1" dir="$2" ref="${3:-}"
    if [ -d "$ROOT/$dir/.git" ]; then
        echo "=== $dir: already present, fetching ==="
        git -C "$ROOT/$dir" fetch --all --tags --prune
    else
        echo "=== $dir: cloning $url ==="
        git -C "$ROOT" clone --recurse-submodules "$url" "$dir"
    fi
    if [ -n "$ref" ]; then
        git -C "$ROOT/$dir" checkout "$ref"
        git -C "$ROOT/$dir" submodule update --init --recursive
    fi
}

# ihslib. We build the cnapolit fork's `satelight` branch, not upstream,
# because upstream does not work against current Steam - measured, not
# assumed. With upstream, discovery broadcasts left the console and Steam
# never answered, while a passive listener proved that unicast AND broadcast
# packets from the PC do reach the console on the discovery port. So the path
# was open and the request was being declined.
#
# The fork carries exactly the commits that matter for that: "Pair with
# current Steam through its key exchange", and "unicast discovery" for hosts
# that broadcasts do not reach (plus a game id on stream requests, which is
# how a specific game gets launched). Upstream is kept as a remote for
# comparison.
clone_or_update https://github.com/mariotaku/ihslib.git ihslib
if ! git -C "$ROOT/ihslib" remote | grep -qx fork; then
    git -C "$ROOT/ihslib" remote add fork https://github.com/cnapolit/ihslib.git
fi
git -C "$ROOT/ihslib" fetch fork
git -C "$ROOT/ihslib" checkout -B satelight fork/satelight
clone_or_update https://github.com/protobuf-c/protobuf-c.git protobuf-c

# mbedTLS. ihslib can be configured against either mbedTLS or OpenSSL, but its
# src/session/frame_crypto.c includes <mbedtls/md.h> unconditionally, so the
# OpenSSL path does not actually build - mbedTLS is effectively required. The
# version, the config switches and the cmake flags below are lifted from the
# pacbrew recipe for this SDK (pacbrew-repo/mbedtls/PKGBUILD), including the
# checksum, so this is a combination already known to work on the PS5.
MBEDTLS_VER=3.6.4
MBEDTLS_SHA=ec35b18a6c593cf98c3e30db8b98ff93e8940a8c4e690e66b41dfc011d678110
MBEDTLS_TAR="$ROOT/mbedtls-$MBEDTLS_VER.tar.bz2"

if [ ! -d "$ROOT/mbedtls-$MBEDTLS_VER" ]; then
    if [ ! -f "$MBEDTLS_TAR" ]; then
        echo "=== fetching mbedtls $MBEDTLS_VER ==="
        curl -fL -o "$MBEDTLS_TAR" \
            "https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-${MBEDTLS_VER}/mbedtls-${MBEDTLS_VER}.tar.bz2"
    fi
    echo "=== verifying mbedtls tarball ==="
    echo "$MBEDTLS_SHA  $MBEDTLS_TAR" | sha256sum -c -
    # Extracted with python3 rather than tar: this WSL has no bzip2 binary, and
    # python3's bz2 is built in. We need python3 anyway for mbedtls'
    # scripts/config.py. filter='data' refuses absolute paths and traversal.
    echo "=== extracting ==="
    python3 - "$MBEDTLS_TAR" "$ROOT" <<'PY'
import sys, tarfile
with tarfile.open(sys.argv[1], 'r:bz2') as tf:
    try:
        tf.extractall(sys.argv[2], filter='data')
    except TypeError:          # filter= predates 3.12
        tf.extractall(sys.argv[2])
PY
fi

echo
echo "=== sources ==="
for d in ihslib protobuf-c; do
    printf '%-12s %s\n' "$d" "$(git -C "$ROOT/$d" rev-parse --short HEAD 2>/dev/null || echo '?')"
done
printf '%-12s %s\n' mbedtls "$MBEDTLS_VER (verified)"
echo "=== SETUP COMPLETE - now run scripts/build-steam.sh ==="
