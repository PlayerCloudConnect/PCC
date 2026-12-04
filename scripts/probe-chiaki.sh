#!/usr/bin/env bash
set -uo pipefail
ROOT="$HOME/pcc-chiaki"

echo "=== pacbrew ports layout ==="
find "$ROOT/ports" -maxdepth 4 -type d -name lib 2>/dev/null | head
echo "--- locate crypto/opus/curl/json archives ---"
find "$ROOT/ports" -name 'libssl*.a' -o -name 'libcrypto*.a' -o -name 'libopus*.a' -o -name 'libcurl*.a' -o -name 'libjson-c*.a' 2>/dev/null | head
echo "--- pkgconfig dir ---"
find "$ROOT/ports" -type d -name pkgconfig 2>/dev/null | head

echo
echo "=== chiaki-ngc: is there ANY PS5 support? ==="
cd "$ROOT/chiaki-ngc"
echo "--- CHIAKI_PS5 occurrences (whole tree) ---"
grep -rl 'CHIAKI_PS5' . 2>/dev/null | head -20
echo "--- CHIAKI_* cmake options in lib/top CMakeLists ---"
grep -nE 'option\(CHIAKI|CHIAKI_ENABLE|CHIAKI_LIB|CHIAKI_USE_SYSTEM' CMakeLists.txt lib/CMakeLists.txt 2>/dev/null | head -40
echo "--- any ps5 / prospero / sie references in sources ---"
grep -rliE 'videodec2|prospero|x86_64-sie-ps5|sceKernelAllocateDirectMemory' lib src 2>/dev/null | head
echo "--- cloud provisioning present? ---"
grep -rl 'chiaki_cloud_provision_session\|CHIAKI_SERVICE_TYPE_PSCLOUD\|cloud_provision' lib 2>/dev/null | head
echo "=== DONE ==="
