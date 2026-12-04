#!/usr/bin/env bash
set -uo pipefail
echo "=== SDK ==="
echo "PS5_PAYLOAD_SDK=${PS5_PAYLOAD_SDK:-/opt/ps5-payload-sdk}"
SDK="${PS5_PAYLOAD_SDK:-/opt/ps5-payload-sdk}"
ls -1 "$SDK" 2>/dev/null | head
echo "--- prospero-clang sysroot/target ---"
"$SDK/bin/prospero-clang" -print-sysroot 2>&1 || true
"$SDK/bin/prospero-clang" -dumpmachine 2>&1 || true

echo
echo "=== host build tools ==="
for t in clang-18 clang++-18 llvm-ranlib-18 cmake protoc python3; do
  printf '%-16s ' "$t"; command -v "$t" || echo MISSING
done
echo "--- clang-18 knows x86_64-sie-ps5 target? ---"
echo 'int main(void){return 0;}' > /tmp/tt.c
clang-18 --target=x86_64-sie-ps5 -c /tmp/tt.c -o /tmp/tt.o 2>&1 | head -5 && echo "compiled OK" || echo "target test failed"
rm -f /tmp/tt.c /tmp/tt.o
echo "--- python protobuf / nanopb generator deps ---"
python3 -c 'import google.protobuf; print("python protobuf", google.protobuf.__version__)' 2>&1 || echo "NO python protobuf"
echo "=== DONE ==="
