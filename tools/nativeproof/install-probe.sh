#!/usr/bin/env bash
# Install the native probe title on the console, the way PCC's own tile is
# installed - which is the arrangement measured to work here.
#
#   PS5_HOST=192.168.1.50 ./install-probe.sh
#
# THE LAYOUT, READ OFF THE CONSOLE
# --------------------------------
# PCC's tile launches today, so its layout is the template. On this console:
#
#   /system_ex/app/PPSA99777/            EMPTY. Not where the body lives.
#   /data/homebrew/PPSA99777/            the body: eboot.bin, sce_module, sce_sys
#   /user/app/PPSA99777/mount.lnk        the bare path above, no newline
#   /user/app/PPSA99777/sce_sys/         param.json + icon0.png
#
# The first attempt at this script wrote to /system_ex over FTP, which is what
# the SDK's install_app sample does. That is a different arrangement from the
# one running here, and FTP also serves stale content on read. So: elfldr the
# whole way, pccput for the body and pccstage for the /user/app half, exactly
# as scripts/install-tile.sh ended up doing.
#
# The param.json is the FULL twenty-key shape - not the SDK sample's three
# keys. That is not a guess either: the file on the console under PCC's own
# working tile is the twenty-key one, and it launches.
set -euo pipefail

if [ -z "${PS5_HOST:-}" ]; then
    echo "set PS5_HOST to the console address, e.g. PS5_HOST=192.168.1.50" >&2
    exit 2
fi
TITLEID="${TITLEID:-PPSA99778}"
WEB="http://${PS5_HOST}:8080/fs"

HERE="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$HERE/../.."
APP="$HERE/dist/$TITLEID"

[ -f "$APP/eboot.bin" ] || { echo "no $APP/eboot.bin - run ./build.sh" >&2; exit 2; }
[ -f "$APP/sce_module/libc.prx" ] || { echo "no libc.prx - run ./mklibc.sh" >&2; exit 2; }

say() { printf '\n== %s\n' "$*"; }

say "metadata"
python3 "$HERE/mkparam.py" "$TITLEID" "$APP/sce_sys/param.json"

say "pushing the body to /data/homebrew/$TITLEID"
# The receiver is injected with elfldr and waits on 9123. prospero-deploy
# stays attached to what it injected and never returns, so it is capped and
# backgrounded; the receiver is up long before the cap.
timeout 20 make -C "$ROOT/tools/pccput" deploy PS5_HOST="$PS5_HOST" >/dev/null 2>&1 &
sleep 4
python3 "$ROOT/scripts/deploy.py" "$PS5_HOST" "$APP"
wait || true

say "writing /user/app/$TITLEID (pccstage)"
# REBUILT every time, and that matters: the title id is baked in at compile
# time with -DTITLE_ID and the Makefile has no dependency on it, so a stale
# pccstage.elf silently installs the PREVIOUS title. It did exactly that on
# the first run of this script and wrote PCC's own PPSA99777 instead.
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
        printf '   %-30s %s bytes, matches\n' "$1" "$got"
    else
        printf '   %-30s MISMATCH local %s console %s\n' "$1" "$want" "$got"
        fail=1
    fi
}
check eboot.bin
check sce_module/libc.prx
check sce_sys/param.json
link=$(curl -s "$WEB/user/app/$TITLEID/mount.lnk")
if [ "$link" = "/data/homebrew/$TITLEID" ]; then
    printf '   %-30s %s\n' "mount.lnk" "$link"
else
    printf '   %-30s UNEXPECTED: %s\n' "mount.lnk" "$link"
    fail=1
fi

# Leave the tree as PCC's own installer expects to find it.
rm -f "$ROOT/tools/pccstage/pccstage.elf"
make -C "$ROOT/tools/pccstage" TITLEID=PPSA99777 >/dev/null

[ "$fail" = 0 ] || exit 1

say "done - 'PCC Native Probe' should be on the home screen"
echo "   launch it, then read the answer with:"
echo "   curl $WEB/data/pcc-native-probe.log"
