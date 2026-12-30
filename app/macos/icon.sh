#!/bin/sh
set -eu
d="$2/Pontella.iconset"
mkdir -p "$d"
for n in 16 32 128 256 512; do
  for scale in 1 2; do
    px=$((n * scale))
    suffix=""
    if [ "$scale" = 2 ]; then suffix="@2x"; fi
    src="$1/pontella-$px.png"
    if [ ! -f "$src" ]; then src="$1/pontella-256.png"; fi
    sips -z "$px" "$px" "$src" --out "$d/icon_${n}x${n}${suffix}.png" >/dev/null
  done
done
iconutil -c icns "$d" -o "$2/Pontella.icns"
