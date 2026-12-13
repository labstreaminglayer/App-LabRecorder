#!/bin/sh
# Regenerates the icon files from the two SVGs (macOS: needs rsvg-convert and iconutil).
# LabRecorder-small.svg is a simplified drawing for 32 px and below.
set -e
cd "$(dirname "$0")"
tmp=$(mktemp -d)
png() { rsvg-convert -w "$2" -h "$2" "$1" -o "$3"; }
set_dir="$tmp/LabRecorder.iconset"; mkdir "$set_dir"
png LabRecorder-small.svg 16 "$set_dir/icon_16x16.png"
png LabRecorder-small.svg 32 "$set_dir/icon_16x16@2x.png"
png LabRecorder-small.svg 32 "$set_dir/icon_32x32.png"
for s in 128 256 512; do
	png LabRecorder.svg $s "$set_dir/icon_${s}x${s}.png"
	png LabRecorder.svg $((s * 2)) "$set_dir/icon_${s}x${s}@2x.png"
done
png LabRecorder.svg 64 "$set_dir/icon_32x32@2x.png"
iconutil -c icns "$set_dir" -o LabRecorder.icns
png LabRecorder.svg 256 LabRecorder.png
for s in 16 24 32; do png LabRecorder-small.svg $s "$tmp/$s.png"; done
for s in 48 64 256; do png LabRecorder.svg $s "$tmp/$s.png"; done
# An .ico of PNG images (Windows Vista and later).
python3 - "$tmp" <<'PY'
import struct, sys
sizes = [16, 24, 32, 48, 64, 256]
data = [open(f"{sys.argv[1]}/{s}.png", "rb").read() for s in sizes]
out = struct.pack("<HHH", 0, 1, len(sizes))
offset = 6 + 16 * len(sizes)
for s, d in zip(sizes, data):
    out += struct.pack("<BBBBHHII", s % 256, s % 256, 0, 0, 1, 32, len(d), offset)
    offset += len(d)
open("LabRecorder.ico", "wb").write(out + b"".join(data))
PY
rm -r "$tmp"
