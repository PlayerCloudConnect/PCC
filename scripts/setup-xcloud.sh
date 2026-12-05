#!/usr/bin/env bash
# PCC — fetch the sources needed for the Xbox Cloud Gaming backend.
#
# xCloud is WebRTC: the session is negotiated over plain HTTPS (an SDP offer
# POSTed to Microsoft's GSSV service, the answer and the ICE candidates
# polled back), and then video, audio and controller input ride a WebRTC
# connection. So the one real dependency is a WebRTC stack.
#
#   libdatachannel  WebRTC data channels and media, in C++17. Small, static,
#                   and built on libjuice (ICE), usrsctp (the data channels)
#                   and libsrtp (media), all of which come as submodules.
#                   Crypto is OpenSSL, which is already in the sysroot.
#
# This is the same library RafaelNGP/psbox-cloud-gaming uses for its own xCloud
# client, so it is known to work on a PS5 - though as a native app rather than
# a payload. See docs/xcloud.md.
#
# Note this is PCC's first C++ dependency. The SDK ships libc++ and has its own
# C++ samples, so that is expected to be fine, but it is new ground.
set -euo pipefail

ROOT="$HOME/pcc-xcloud"
mkdir -p "$ROOT"

if [ -d "$ROOT/libdatachannel/.git" ]; then
    echo "=== libdatachannel: already present, fetching ==="
    git -C "$ROOT/libdatachannel" fetch --all --tags --prune
    git -C "$ROOT/libdatachannel" submodule update --init --recursive
else
    echo "=== libdatachannel: cloning ==="
    git -C "$ROOT" clone --recurse-submodules \
        https://github.com/paullouisageneau/libdatachannel.git libdatachannel
fi

echo
echo "=== source ==="
printf '%-16s %s\n' libdatachannel \
    "$(git -C "$ROOT/libdatachannel" rev-parse --short HEAD)"
echo "--- submodules ---"
git -C "$ROOT/libdatachannel" submodule status | sed 's/^/    /'
# Three things this console needs that upstream does not. Both scripts are
# idempotent and refuse to apply if the code they patch has changed, so a
# fetch that moves either project forward fails loudly rather than silently
# producing a library that does not work here. See docs/xcloud.md.
echo
echo "=== patches ==="
python3 "$(dirname "$0")/patch-libjuice.py"
python3 "$(dirname "$0")/patch-libdatachannel.py"
echo "=== SETUP COMPLETE - now run scripts/build-xcloud.sh ==="
