#!/usr/bin/env bash
set -uo pipefail
# Needs the console's address: PS5_HOST=192.168.1.50 ./the-script.sh
if [ -z "${PS5_HOST:-}" ]; then
    echo "set PS5_HOST to the console address, e.g. PS5_HOST=192.168.1.50" >&2
    exit 2
fi
H=http://${PS5_HOST}:8080
echo "=== /data/homebrew/PCC contents ==="
curl -s -m 8 "$H/fs/data/homebrew/PCC/" | grep -oiE 'PCC/[^"<]+'
echo
echo "=== /data/homebrew/PCC/sce_sys contents ==="
curl -s -m 8 "$H/fs/data/homebrew/PCC/sce_sys/" | grep -oiE 'sce_sys/[^"<]+'
echo
echo "=== pcc.elf first bytes (expect 7f454c46 = ELF) ==="
curl -s -m 8 -r 0-15 "$H/fs/data/homebrew/PCC/pcc.elf" | xxd | head -1
echo
echo "=== homebrew.js size ==="
curl -s -m 8 -o /dev/null -w 'homebrew.js HTTP %{http_code} %{size_download} bytes\n' "$H/fs/data/homebrew/PCC/homebrew.js"
echo "=== DONE ==="
