#!/usr/bin/env bash
# Copies Aurora's thunder clips and renders their muffled copies, heard indoors and far off.
# If an output file changes, change its fixed UUID in indra/newview/idweatheraudio.cpp too: caches keep the old copy under the old UUID.
# Usage: make_thunder_sounds.sh [aurora-rain-assets-dir]
set -euo pipefail

src=${1:-$HOME/Work/Aurora-Viewer/assets/rain}
out=$(cd "$(dirname "$0")/../.." && pwd)/indra/newview/app_settings/weather/sounds
mkdir -p "$out"

enc=(-c:a libvorbis -q:a 4 -ar 48000 -ac 1)
muffle='lowpass=f=900:p=1,lowpass=f=900:p=1,volume=-9dB'

for name in crack-1 crack-2 double roll far; do
  cp "$src/thunder-$name.ogg" "$out/thunder-$name.ogg"
  ffmpeg -v error -y -i "$src/thunder-$name.ogg" -af "$muffle" "${enc[@]}" "$out/thunder-$name-muffled.ogg"
done
