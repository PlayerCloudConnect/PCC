#!/usr/bin/env bash
set -uo pipefail
# Needs the console's address: PS5_HOST=192.168.1.50 ./the-script.sh
if [ -z "${PS5_HOST:-}" ]; then
    echo "set PS5_HOST to the console address, e.g. PS5_HOST=192.168.1.50" >&2
    exit 2
fi
H=http://${PS5_HOST}:8080
echo "=== /data/homebrew (fresh) — look for PCC ==="
curl -s -m 8 "$H/fs/data/homebrew/" | grep -oiE 'homebrew/[^"<]+' | grep -i pcc || echo "  no PCC under /data/homebrew"
echo
for m in usb0 usb1 usb2 ext0 ext1; do
  echo "=== /mnt/$m/homebrew ==="
  curl -s -m 6 "$H/fs/mnt/$m/homebrew/" | grep -oiE 'homebrew/[^"<]+' | head -20 || true
done
echo
echo "=== direct checks for a PCC dir in each root ==="
for p in data/homebrew/PCC mnt/usb0/homebrew/PCC mnt/usb1/homebrew/PCC mnt/ext0/homebrew/PCC; do
  echo -n "/$p -> "
  curl -s -m 6 -o /dev/null -w '%{http_code}\n' "$H/fs/$p/"
done
echo "=== DONE ==="
