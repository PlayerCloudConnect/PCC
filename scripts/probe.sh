#!/usr/bin/env bash
# Probe the ps5-payload SDK toolchain to learn install paths / tool vars.
set -e
export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
source "$PS5_PAYLOAD_SDK/toolchain/prospero.sh"
echo "PREFIX=$PREFIX"
echo "DESTDIR=$DESTDIR"
echo "CC=$CC"
echo "CXX=$CXX"
echo "CMAKE=$CMAKE"
echo "MAKE=$MAKE"
echo "CONFIGURE_HOST=$CONFIGURE_HOST"
echo "PS5_CROSS_FIX_ROOT=$PS5_CROSS_FIX_ROOT"
echo "PKG_CONFIG=$PKG_CONFIG"
echo "---prospero.sh vars---"
set | grep -iE '^(PREFIX|DESTDIR|PS5_|CMAKE|MAKE|CONFIGURE|PKG_CONFIG)=' || true
