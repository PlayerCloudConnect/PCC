#!/usr/bin/env bash
# Install PCC's home-screen tile on the console.
#
# This follows $PS5_PAYLOAD_SDK/samples/install_app/Makefile's `test` target
# step for step, including the order, because the order matters: the system
# copy of param.json goes in AFTER the registration call, not before.
#
# The first attempt at this invented its own arrangement - eboot.bin left in
# /data/homebrew with a mount.lnk pointing at it, and a twenty-key param.json
# copied from a full native app on the console. The tile launched and the
# binary never reached main(). So this one deviates from the sample in
# nothing except the title id and which eboot is installed.
#
#   PS5_HOST=192.168.1.50 ./scripts/install-tile.sh
#
# Needs: the console's FTP server on 2121 and elfldr on 9021, both of which
# the jailbreak payloads provide; and PS5_PAYLOAD_SDK, to build the two
# programs if they are not built already.
set -euo pipefail

if [ -z "${PS5_HOST:-}" ]; then
    echo "set PS5_HOST to the console address, e.g. PS5_HOST=192.168.1.50" >&2
    exit 2
fi
TITLEID="${TITLEID:-PPSA99777}"
FTP="ftp://${PS5_HOST}:2121"

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
LAUNCH="$HERE/tools/pcclaunch"
INSTALL="$HERE/tools/pccstage"   # was tools/pccinstall, renamed

say() { printf '\n== %s\n' "$*"; }

say "building"
make -C "$LAUNCH"  TITLEID="$TITLEID" >/dev/null
make -C "$INSTALL" TITLEID="$TITLEID" >/dev/null
python3 "$LAUNCH/mkparam.py"          "$TITLEID" "$LAUNCH/$TITLEID/param.json"
python3 "$LAUNCH/mkparam.py" --system "$TITLEID" "$LAUNCH/$TITLEID/param.json.system"

# Remount read-write. Without this every write below fails silently-ish.
say "remount rw"
curl -sS -Q "MTRW" "$FTP/" -o /dev/null

say "directories"
for d in "/system_ex/app/$TITLEID" "/system_ex/app/$TITLEID/sce_sys" \
         "/user/app/$TITLEID"      "/user/app/$TITLEID/sce_sys"; do
    curl -sS -Q "MKD $d" "$FTP/" -o /dev/null 2>/dev/null || true
done

# The body goes in /system_ex, where the sample puts it - NOT in
# /data/homebrew behind a mount.lnk. PCC's own 43 MB payload stays on /data;
# this is a 5 KB stub, so /system_ex can hold it.
say "eboot.bin -> /system_ex/app/$TITLEID/"
curl -sS -T "$LAUNCH/$TITLEID/eboot.bin" "$FTP/system_ex/app/$TITLEID/"

say "tile metadata -> /user/app/$TITLEID/sce_sys/"
curl -sS -T "$LAUNCH/$TITLEID/param.json"        "$FTP/user/app/$TITLEID/sce_sys/"
curl -sS -T "$LAUNCH/$TITLEID/sce_sys/icon0.png" "$FTP/user/app/$TITLEID/sce_sys/"

# A leftover from the first attempt. If it is still there the system has two
# contradictory ideas about where this app lives.
say "removing any mount.lnk from the previous arrangement"
curl -sS -Q "DELE /user/app/$TITLEID/mount.lnk" "$FTP/" -o /dev/null 2>/dev/null || true

say "registering (elfldr)"
# prospero-deploy stays attached to the payload it injected and does not
# return on its own, so it is capped. The payload has done its work long
# before the cap; the timeout is not a failure.
timeout 25 make -C "$INSTALL" deploy PS5_HOST="$PS5_HOST" TITLEID="$TITLEID" || true

# After the registration, exactly as the sample does it.
say "system param.json -> /system_ex/app/$TITLEID/sce_sys/param.json"
curl -sS -T "$LAUNCH/$TITLEID/param.json.system" \
     "$FTP/system_ex/app/$TITLEID/sce_sys/param.json"

# Read back through websrv, NOT through FTP.
#
# This is not belt and braces, it is the lesson of an afternoon: the FTP
# server on 2121 serves stale content. It reported this very eboot.bin as a
# 49192-byte file that no build here has ever produced, with a stable sha256,
# while websrv showed the correct 5632 bytes at the same path in the same
# minute. An upload would report success and FTP would keep returning the old
# bytes. A whole wrong diagnosis came out of believing it.
#
# So: write with FTP, because websrv's /fs is read-only. Verify with websrv,
# because FTP cannot be trusted to tell you what is there.
say "verifying through websrv"
WEB="http://${PS5_HOST}:8080/fs"
want=$(stat -c%s "$LAUNCH/$TITLEID/eboot.bin")
got=$(curl -s -o /dev/null -w '%{size_download}'       "$WEB/system_ex/app/$TITLEID/eboot.bin")
if [ "$want" = "$got" ]; then
    printf '   eboot.bin %s bytes, matches the local build
' "$got"
else
    printf '   MISMATCH: local %s bytes, console %s bytes
' "$want" "$got"
    exit 1
fi

say "done - the tile should be on the home screen"
