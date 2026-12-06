#!/usr/bin/env bash
# Generate sce_module/libc.prx, the C library companion a native title carries.
#
#   ./mklibc.sh <out.prx>
#
# WHY NOT TAKE IT OFF THE CONSOLE
# -------------------------------
# PCC's first native attempt copied Sony's libc.prx from an installed app
# (PPSA99350) and kept it out of git as "not ours to redistribute". That is
# correct and it is also a dead end: a store package has to contain every file
# it needs, and PCC cannot ship Sony's code.
#
# BlackBearReloaded's tooling generates the module instead. It contains no
# instructions copied from a console module - a few dozen bytes of its own
# machine code plus the loader metadata (NIDs, symbol types, imports) recorded
# in two manifests. It is GPL-3.0-or-later, so PCC can ship it.
#
# This does what tools/rebuild-libc.sh does, with the dependency fetch taken
# out: it builds the generator, runs it TWICE, and refuses to install anything
# unless both copies are byte-identical AND match the digests recorded
# upstream. Reproducibility is the whole claim being checked here - a module
# that cannot be rebuilt bit for bit is a binary blob whatever its licence.
set -euo pipefail

TOOLING=${PROOF_TOOLING:-$HOME/ps5proof/vk}
TOOL=${PROOF_NATIVE_TOOL:-$TOOLING/build/host/ps5-native-tool}
CXX=${CXX:-/opt/ps5-payload-sdk/bin/clang++}
NATIVE=$TOOLING/tooling/native

# Recorded in tools/rebuild-libc.sh and runtime/README.md upstream, and the
# second is the "Runtime SHA-256" of the hardware-validated baseline in
# docs/NATIVE_TOOLING.md.
EXPECT_RAW=8ee6e124993e1af26420cb455890fd002f5d6c7e78883c860ce45734e7d002bb
EXPECT_SIGNED=e6ff45d16adf687855cc3b33b0c8a4132b6504360b221e0a34c7e99fb3ba0036
EXPECT_SIZE=1284674

[ $# -eq 1 ] || { echo "usage: $0 <out.prx>" >&2; exit 2; }
OUT=$1
WORK=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)/build/runtime
mkdir -p "$WORK"

echo "== building the generator"
"$CXX" -std=c++20 -O2 -Wall -Wextra -Werror \
    "$NATIVE/libc_builder.cpp" -o "$WORK/libc-builder"

echo "== generating twice"
for copy in a b; do
    "$WORK/libc-builder" "$NATIVE/runtime/api-surface.txt" \
        "$NATIVE/runtime/imports.txt" "$WORK/libc-$copy.raw.elf"
done
cmp --silent "$WORK/libc-a.raw.elf" "$WORK/libc-b.raw.elf" \
    || { echo "the two generated copies differ - not reproducible" >&2; exit 2; }

raw=$(sha256sum "$WORK/libc-a.raw.elf" | cut -d' ' -f1)
[ "$raw" = "$EXPECT_RAW" ] \
    || { echo "raw digest mismatch: $raw" >&2; exit 2; }

echo "== signing twice"
for copy in a b; do
    "$TOOL" self --sign --in "$WORK/libc-$copy.raw.elf" \
        --out "$WORK/libc-$copy.prx" > /dev/null
done
cmp --silent "$WORK/libc-a.prx" "$WORK/libc-b.prx" \
    || { echo "the two signed copies differ - not reproducible" >&2; exit 2; }

signed=$(sha256sum "$WORK/libc-a.prx" | cut -d' ' -f1)
[ "$signed" = "$EXPECT_SIGNED" ] \
    || { echo "signed digest mismatch: $signed" >&2; exit 2; }
[ "$(stat -c %s "$WORK/libc-a.prx")" = "$EXPECT_SIZE" ] \
    || { echo "signed size mismatch" >&2; exit 2; }

# Upstream's own checks, kept: the module must carry its attribution and must
# not contain strings that would mean console code had been copied in.
grep -aFq BlackBearReloaded "$WORK/libc-a.prx" \
    || { echo "missing attribution marker" >&2; exit 2; }
for bad in "W:/Build" J013 Prospero_Release sys/internal; do
    if grep -aFq "$bad" "$WORK/libc-a.prx"; then
        echo "generated module contains console text: $bad" >&2
        exit 2
    fi
done

mkdir -p "$(dirname "$OUT")"
cp "$WORK/libc-a.prx" "$OUT"
echo "raw    $raw"
echo "signed $signed"
echo "LIBC OK: $OUT"
