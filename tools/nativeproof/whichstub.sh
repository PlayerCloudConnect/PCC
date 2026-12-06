#!/usr/bin/env bash
# Which SDK stub exports each named symbol.
#
#   ./whichstub.sh sceKeyboardInit malloc free
#
# A symbol exported by two modules is one the converter has to choose a module
# for, and a wrong choice binds the import to the wrong library.
#
# NOTE ON THE PIPELINE. The first version of this ended each check with
# `| awk '{print $1}' | grep -qx "$sym"` under `set -o pipefail`. grep -q
# exits the moment it matches, awk takes SIGPIPE, pipefail turns the whole
# pipeline into a failure, and the symbol is reported as NOT FOUND. It only
# showed up on the big stubs - libSceKeyboard.so is small enough that awk
# finishes first and the answer was right, while libSceLibcInternal.so is not,
# so malloc, free and strdup were all reported missing when they are there.
# Hence the symbol list is now cached per stub and then searched, with no
# early-exiting reader in a pipe.
set -euo pipefail

SDK=${PS5_PAYLOAD_SDK:-/opt/ps5-payload-sdk}
CACHE=$(mktemp -d)
trap 'rm -rf "$CACHE"' EXIT

cd "$SDK/target/lib"
for so in *.so; do
    "$SDK/bin/llvm-nm" --dynamic --defined-only --format=posix "$so" 2>/dev/null \
        | awk '{print $1}' | sort -u > "$CACHE/$so.txt"
done

for sym in "$@"; do
    printf '%-28s' "$sym"
    found=""
    for so in *.so; do
        if grep -qx -- "$sym" "$CACHE/$so.txt"; then
            found="$found $so"
        fi
    done
    printf '%s\n' "${found:- NONE}"
done
