#!/usr/bin/env bash
# Which of the PIE's dynamic imports has no stub to come from.
#
# A native binary's imports are resolved by the loader from the modules it
# declares. The converter builds that import table by matching each undefined
# symbol in the PIE against the SDK's .so stubs. A symbol it cannot match gets
# no module and no NID - the GOT slot stays null, and the first call through it
# jumps to address 0.
#
# That is the shape the probe showed: "reached main" written, then nothing, and
# no SDL error line - so SDL_Init did not fail, it never returned.
set -euo pipefail

SDK=${PS5_PAYLOAD_SDK:-/opt/ps5-payload-sdk}
NM=$SDK/bin/llvm-nm
HERE=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
PIE=${1:-$HERE/build/llvm-pie.elf}
W=$HERE/build

# STRONG undefined only. --undefined-only also lists WEAK undefined symbols
# (nm type "w"), which resolve to zero deliberately and are guarded at the
# call site - the payload SDK's libc has several, kernel_mprotect among them.
# Counting those as missing imports made this tool report a null slot for a
# symbol nothing would ever call, which is exactly the kind of false alarm
# that gets a real one ignored.
"$NM" --undefined-only --format=posix "$PIE"     | awk '$2 == "U" { print $1 }' | sort -u > "$W/undef.txt"
"$NM" --undefined-only --format=posix "$PIE"     | awk '$2 == "w" { print $1 }' | sort -u > "$W/undef-weak.txt"

: > "$W/stubsyms.txt"
for so in "$SDK"/target/lib/*.so; do
    "$NM" --dynamic --defined-only --format=posix "$so" 2>/dev/null \
        | awk '{print $1}' >> "$W/stubsyms.txt"
done
sort -u -o "$W/stubsyms.txt" "$W/stubsyms.txt"

comm -23 "$W/undef.txt" "$W/stubsyms.txt" > "$W/unbound.txt"

printf 'undefined in the PIE : %s strong, %s weak (weak resolve to 0 by design)\n' \
    "$(wc -l < "$W/undef.txt")" "$(wc -l < "$W/undef-weak.txt")"
printf 'exported by stubs    : %s\n' "$(wc -l < "$W/stubsyms.txt")"
printf 'NO STUB, null slot   : %s\n' "$(wc -l < "$W/unbound.txt")"
echo
cat "$W/unbound.txt"
