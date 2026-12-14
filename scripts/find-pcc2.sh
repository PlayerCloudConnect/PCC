#!/usr/bin/env bash
set -uo pipefail
# Needs the console's address: PS5_HOST=192.168.1.50 ./the-script.sh
if [ -z "${PS5_HOST:-}" ]; then
    echo "set PS5_HOST to the console address, e.g. PS5_HOST=192.168.1.50" >&2
    exit 2
fi
H=http://${PS5_HOST}:8080
echo "=== FULL fresh /data/homebrew listing ==="
curl -s -m 8 "$H/fs/data/homebrew/" | grep -oiE 'homebrew/[^"<]+'
echo
echo "=== any entry containing pcc / eboot / \\.elf at top of /data/homebrew ==="
curl -s -m 8 "$H/fs/data/homebrew/" | grep -oiE 'homebrew/[^"<]+' | grep -iE 'pcc|eboot|\.elf|homebrew\.js' || echo "  none"
echo
echo "=== probe exact candidates (case variants) ==="
for p in data/homebrew/PCC data/homebrew/pcc data/homebrew/Pcc "data/homebrew/PCC " data/homebrew/pcc.elf data/homebrew/pcc/pcc.elf; do
  echo -n "/$p -> "
  curl -s -m 6 -o /dev/null -w '%{http_code}\n' "$H/fs/$p"
done
echo "=== DONE ==="
