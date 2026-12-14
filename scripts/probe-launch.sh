#!/usr/bin/env bash
set -uo pipefail
# Needs the console's address: PS5_HOST=192.168.1.50 ./the-script.sh
if [ -z "${PS5_HOST:-}" ]; then
    echo "set PS5_HOST to the console address, e.g. PS5_HOST=192.168.1.50" >&2
    exit 2
fi
H=http://${PS5_HOST}:8080
echo "=== apiClient.js: how launchApp builds the request ==="
curl -s -m 8 "$H/apiClient.js" | grep -niE 'launchApp|/hbldr|/launch|path=|encodeURI|fetch|async' | head -40
echo
echo "=== prerequisite system file for the fake launcher app ==="
echo -n "/system_ex/app/NPXS40106/eboot.bin -> "
curl -s -m 8 -o /dev/null -w '%{http_code}\n' "$H/fs/system_ex/app/NPXS40106/eboot.bin"
echo -n "/system_ex/app/ (listing head) -> "
curl -s -m 8 "$H/fs/system_ex/app/" | grep -oiE 'app/[^"<]+' | head -8
echo "=== DONE ==="
