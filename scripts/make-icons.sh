#!/usr/bin/env bash
# PCC — render the home screen's tile icons to PNG.
#
# The sources are vector and openly licensed, which matters because PCC is
# AGPL and everything in it has to be redistributable:
#
#   Lucide (ISC)        the seven generic symbols
#   Simple Icons (CC0)  the Steam and Xbox marks
#
# Brand marks are used to name the service each tile connects to, which is
# what they are for. They are not altered beyond colour.
#
# Lucide draws with strokes and Simple Icons with fills, so each needs the
# theme colour applied differently. Everything lands at 160x160 with alpha,
# which is the tile icon size; PCC tints nothing at runtime.
set -euo pipefail

cd "$(dirname "$0")/../assets/icons"

INK="#f4f1ea"          # the theme's warm ivory, not pure white
SIZE=160

render() {
    local src="$1" out="$2"
    rsvg-convert -w "$SIZE" -h "$SIZE" -o "$out" "$src"
    printf '  %-18s %s bytes\n' "$out" "$(stat -c%s "$out")"
}

echo "=== lucide (stroked) ==="
for pair in "gamepad-2:remote-play" "link-2:paired" "cloud:cloud" \
            "settings:settings" "key-round:signin" "circle-help:about" \
            "log-out:exit"; do
    name="${pair%%:*}"
    out="${pair##*:}"
    sed "s/currentColor/$INK/g" "src/$name.svg" > "src/.tmp.svg"
    render "src/.tmp.svg" "$out.png"
done

echo "=== simple icons (filled) ==="
for pair in "si-steam:steam" "si-xbox:xbox"; do
    name="${pair%%:*}"
    out="${pair##*:}"
    # No fill attribute at all, so these default to black: set one on the root.
    sed "s|<svg |<svg fill=\"$INK\" |" "src/$name.svg" > "src/.tmp.svg"
    render "src/.tmp.svg" "$out.png"
done

rm -f src/.tmp.svg
echo "=== done ==="
