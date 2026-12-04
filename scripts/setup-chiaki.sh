#!/usr/bin/env bash
# PCC Phase 3 setup: fetch the prebuilt pacbrew ports (openssl/opus/curl/json-c
# etc.) and the Chiaki source (chiaki-ngc = chiaki-ng + cloud provisioning).
# Mirrors tertiumndatur/ps5-cloud-play's pinned environment.
set -euo pipefail

ROOT="$HOME/pcc-chiaki"
mkdir -p "$ROOT"
cd "$ROOT"
LOG="$ROOT/setup.log"
exec > >(tee "$LOG") 2>&1

PORTS_URL=https://github.com/ps5-payload-dev/pacbrew-repo/releases/download/v0.40.2/ps5-payload-dev.tar.gz

echo "=== [1/2] pacbrew prebuilt ports v0.40.2 ==="
if [ ! -d ports/user ]; then
  [ -f ports.tar.gz ] || wget -q -O ports.tar.gz "$PORTS_URL"
  mkdir -p ports
  tar xf ports.tar.gz -C ports
fi
echo "ports top-level:"; ls -1 ports
echo "homebrew libs (crypto/opus/curl/json):"
ls -1 ports/user/homebrew/lib 2>/dev/null | grep -iE 'ssl|crypto|opus|curl|json' || echo "  (check layout)"

echo
echo "=== [2/2] Chiaki source (chiaki-ngc, recursive) ==="
if [ ! -d chiaki-ngc/.git ]; then
  git clone --recursive --depth 1 https://github.com/tertiumndatur/chiaki-ngc.git chiaki-ngc
fi
cd chiaki-ngc
echo "chiaki-ngc top-level:"; ls -1
echo "lib dir:"; ls -1 lib 2>/dev/null | head
echo "third-party:"; ls -1 third-party 2>/dev/null | head -20
echo "CHIAKI_PS5 referenced?"; grep -rl 'CHIAKI_PS5' CMakeLists.txt lib/CMakeLists.txt 2>/dev/null || echo "  not in top/lib CMakeLists (check)"
echo "=== SETUP DONE ==="
