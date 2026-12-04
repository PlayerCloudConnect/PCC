#!/usr/bin/env bash
# Learn the PS5 video driver name and how ps5-payload SDL apps link.
set -uo pipefail
cd ~/pcc-libbuild/SDL 2>/dev/null || { echo "no SDL clone"; exit 0; }

echo "=== ps5 video source files ==="
ls -1 src/video/ps5 2>/dev/null || echo "no src/video/ps5"

echo
echo "=== driver name string (bootstrap .name) ==="
grep -rn 'bootstrap' src/video/ps5 2>/dev/null | head
grep -rEn '\.name *=|"PS5"|"ps5"' src/video/ps5 2>/dev/null | head

echo
echo "=== how is the ps5 driver registered in SDL_video.c ==="
grep -n 'PS5' src/video/SDL_video.c 2>/dev/null | head

echo
echo "=== any README / example for ps5 ==="
ls -1 README* docs 2>/dev/null | head
grep -rn 'SDL_VIDEODRIVER' README* docs 2>/dev/null | head

echo "=== DONE ==="
