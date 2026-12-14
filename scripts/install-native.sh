#!/usr/bin/env bash
# Install a native PCC build on the console, body and tile.
#
#   PS5_HOST=192.168.1.50 TITLEID=PPSA99779 scripts/install-native.sh
#
# THE LAYOUT, READ OFF THE CONSOLE RATHER THAN ASSUMED
# ----------------------------------------------------
# The SDK's install_app sample puts the app in /system_ex over FTP. That is
# not the arrangement running here. On this console, under the tile that
# works:
#
#   /system_ex/app/<ID>/            EMPTY
#   /data/homebrew/<ID>/            the body: eboot.bin, sce_module, sce_sys
#   /user/app/<ID>/mount.lnk        the bare path above, no newline
#   /user/app/<ID>/sce_sys/         param.json + icon0.png
#
# PPSA50011 (PS5X360) and PPSA99193 (mkw-pit-stop) are laid out the same way.
# So: pccput over elfldr for the body, pccstage for the /user/app half, and
# websrv to verify - never FTP, which serves stale content on read and once
# cost a whole wrong diagnosis.
set -euo pipefail

ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
if [ -z "${PS5_HOST:-}" ]; then
    echo "set PS5_HOST to the console address, e.g. PS5_HOST=192.168.1.50" >&2
    exit 2
fi
TITLEID="${TITLEID:-$(make -C "$ROOT" --no-print-directory print-TITLEID)}"
WEB="http://${PS5_HOST}:8080/fs"
APP="$ROOT/dist/$TITLEID"

[ -f "$APP/eboot.bin" ] || { echo "no $APP/eboot.bin - run scripts/build-native.sh" >&2; exit 2; }
[ -f "$APP/sce_module/libc.prx" ] || { echo "no libc.prx in $APP" >&2; exit 2; }

# Refuse to install something older than the sources.
#
# This has gone wrong three times in one day: a build failed, the install step
# ran anyway because it was a separate command, and a console launch was spent
# on the previous binary. The log then describes code that is not the code you
# just wrote, which is worse than no log - it sent one diagnosis after the
# image decoder and another after a phantom packet id.
newest=$(find "$ROOT/src" "$ROOT/native" -type f \( -name '*.c' -o -name '*.h'          -o -name '*.cpp' \) -newer "$APP/eboot.bin" -print -quit 2>/dev/null || true)
if [ -n "$newest" ]; then
    echo "REFUSING: $newest is newer than $APP/eboot.bin" >&2
    echo "The build did not run, or it failed. Build first, then install." >&2
    exit 1
fi

say() { printf '\n== %s\n' "$*"; }

say "pushing the body to /data/homebrew/$TITLEID ($(du -sh "$APP" | cut -f1))"
# prospero-deploy stays attached to what it injected and never returns, so the
# receiver launch is capped and backgrounded; it is up long before the cap.
timeout 20 make -C "$ROOT/tools/pccput" deploy PS5_HOST="$PS5_HOST" >/dev/null 2>&1 &
sleep 4
python3 "$ROOT/scripts/deploy.py" "$PS5_HOST" "$APP"
wait || true

say "writing /user/app/$TITLEID (pccstage)"
# Rebuilt every time: the title id is a compile-time -D and a stale binary
# installs the previous title. That is not theoretical - it wrote PCC's own
# tile once today when asked for another id.
rm -f "$ROOT/tools/pccstage/pccstage.elf"
make -C "$ROOT/tools/pccstage" TITLEID="$TITLEID" >/dev/null
timeout 25 make -C "$ROOT/tools/pccstage" deploy PS5_HOST="$PS5_HOST" TITLEID="$TITLEID" || true

say "verifying through websrv"
fail=0
check() {
    local want got
    want=$(stat -c%s "$APP/$1")
    got=$(curl -s -o /dev/null -w '%{size_download}' "$WEB/data/homebrew/$TITLEID/$1")
    if [ "$want" = "$got" ]; then
        printf '   %-28s %s bytes, matches\n' "$1" "$got"
    else
        printf '   %-28s MISMATCH local %s console %s\n' "$1" "$want" "$got"
        fail=1
    fi
}
check eboot.bin
check sce_module/libc.prx
check sce_sys/param.json
link=$(curl -s "$WEB/user/app/$TITLEID/mount.lnk")
if [ "$link" = "/data/homebrew/$TITLEID" ]; then
    printf '   %-28s %s\n' "mount.lnk" "$link"
else
    printf '   %-28s UNEXPECTED: %s\n' "mount.lnk" "$link"
    fail=1
fi

# Leave the tree as the payload tooling expects to find it.
rm -f "$ROOT/tools/pccstage/pccstage.elf"
make -C "$ROOT/tools/pccstage" TITLEID=PPSA99777 >/dev/null

[ "$fail" = 0 ] || exit 1

# Traces are NOT deleted here, and that is deliberate.
#
# This used to delete them on every install, to stop a stale log being read as
# if it belonged to the run you just did - which had already caused two wrong
# diagnoses. But deleting them while PCC is RUNNING unlinks files the process
# still has open, so it carries on writing to an inode nothing can reach and
# that session's output is lost for good. That happened: an install went out
# mid-session and took the log of a successful sign-in with it.
#
# It was never needed anyway. PCC truncates both logs itself at startup -
# redirect_stdio opens the stdout log O_TRUNC, and boot_log does the same -
# so every launch already begins with a clean slate, whether or not anything
# was installed. The guard above, which refuses to install a binary older
# than the sources, is what actually prevents reading a log from the wrong
# build.

say "done - the tile should be on the home screen"
echo "   PCC writes its own boot trace; read it with:"
echo "   curl $WEB/data/pcc/boot.log"
