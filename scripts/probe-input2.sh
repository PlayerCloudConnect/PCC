#!/usr/bin/env bash
set -uo pipefail
cd ~/pcc-libbuild/SDL || { echo "no SDL clone"; exit 0; }
CFG=build/include-config-release/SDL2/SDL_config.h

echo "=== JOYSTICK/HIDAPI flags in our built config ==="
grep -nE 'SDL_JOYSTICK|SDL_HIDAPI|SDL_HAVE_MACHINE' "$CFG" 2>/dev/null | head -30

echo
echo "=== SDL_ps5joystick.c: open + button map + axes ==="
grep -nE 'scePad(Open|ReadState|Init|GetHandle)|SDL_CONTROLLER|SDL_GAMEPAD|PrivateJoystick(Button|Axis|Hat)|NumberOfButtons|naxes|nbuttons|nhats|->buttons|GUID|PS5_PAD_PORT_TYPE|JoystickOpen' src/joystick/ps5/SDL_ps5joystick.c 2>/dev/null | head -50

echo
echo "=== does the ps5 joystick get auto-added (SDL_SYS_JoystickDetect / instance count)? ==="
grep -nE 'JoystickGetCount|JoystickDetect|NumJoysticks|SDL_numjoysticks|AddJoystick' src/joystick/ps5/SDL_ps5joystick.c 2>/dev/null | head
echo "=== DONE ==="
