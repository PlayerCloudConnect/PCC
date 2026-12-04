#!/usr/bin/env bash
set -uo pipefail
cd ~/pcc-libbuild/SDL 2>/dev/null || { echo "no SDL clone"; exit 0; }

echo "=== joystick backends present ==="
ls -1 src/joystick 2>/dev/null

echo
echo "=== ps5 joystick/pad source? ==="
find src -iname '*ps5*' 2>/dev/null
echo "--- grep ScePad usage in src ---"
grep -rln 'scePad' src 2>/dev/null | head

echo
echo "=== SDL_ps5remote.c: what it pumps (buttons? which API?) ==="
grep -nE 'scePad|SDL_SendJoystick|SDL_SendGameController|SDL_PrivateJoystick|ReadState|buttons|Open|Init' src/video/ps5/SDL_ps5remote.c 2>/dev/null | head -40

echo
echo "=== how is joystick enabled in the build config? ==="
grep -rnE 'SDL_JOYSTICK_[A-Z0-9_]+ ' include/SDL_config.h build/include*/SDL_config.h build/include/build_config/SDL_build_config.h 2>/dev/null | head
echo "--- cmake-detected config in our build dir ---"
find ~/pcc-libbuild/SDL/build -name 'SDL_config*.h' -o -name 'SDL_build_config.h' 2>/dev/null | head
echo "=== DONE ==="
