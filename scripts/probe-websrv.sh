#!/usr/bin/env bash
# Discover websrv's upload mechanism / API surface.
set -uo pipefail
# Override for another console: PS5_HOST=192.168.1.50 ./the-script.sh
H=http://${PS5_HOST:-192.168.1.50}:8080

echo "=== index.html referenced scripts ==="
curl -s -m 8 "$H/index.html" | grep -oiE '(src|href)="[^"]+"' | head -40

echo
echo "=== grep app for upload/post/mkdir keywords (scan main.js if present) ==="
for js in main.js app.js bundle.js index.js api.js; do
  code=$(curl -s -m 8 -o /dev/null -w '%{http_code}' "$H/$js")
  if [ "$code" = "200" ]; then
    echo "--- $js (HTTP 200) ---"
    curl -s -m 8 "$H/$js" | grep -noiE 'upload|mkdir|formdata|multipart|method:[^,]*|"(PUT|POST|DELETE)"|/fs|launchApp|fetch\(' | head -40
  fi
done

echo
echo "=== try OPTIONS on /fs ==="
curl -s -m 8 -X OPTIONS -D - -o /dev/null "$H/fs/data/homebrew/" | head -20
echo "=== DONE ==="
