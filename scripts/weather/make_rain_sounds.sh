#!/usr/bin/env bash
# Renders the rain loops the viewer's audio engine plays, from Aurora's recordings.
# If an output file changes, change its fixed UUID in indra/newview/idweatheraudio.cpp too: caches keep the old copy under the old UUID.
# Usage: make_rain_sounds.sh [aurora-rain-assets-dir]
set -euo pipefail

src=${1:-$HOME/Work/Aurora-Viewer/assets/rain}
out=$(cd "$(dirname "$0")/../.." && pwd)/indra/newview/app_settings/weather/sounds
mkdir -p "$out"

enc=(-c:a libvorbis -q:a 4 -ar 48000)
mono='pan=mono|c0=0.5*c0+0.5*c1'

# Occlusion 0.8 (736.0 Hz, -9.6 dB) and 1.0 (600 Hz, -12 dB): Aurora's mixer.rs occlusion_cutoff/gain.
lp08='lowpass=f=736.02:p=1,lowpass=f=736.02:p=1,volume=-9.6dB'
lp10='lowpass=f=600:p=1,lowpass=f=600:p=1,volume=-12dB'

# render <in> <fraction> <output-filter-chain> <out>
# Starts the loop at <fraction> of its length; the seam stays where the source's was.
render() {
  local in=$1 frac=$2 post=$3 dst=$4 len start
  len=$(ffprobe -v error -show_entries format=duration -of csv=p=0 "$in")
  start=$(awk -v l="$len" -v f="$frac" 'BEGIN{printf "%.6f", l*f}')
  ffmpeg -v error -y -i "$in" -filter_complex \
    "[0:a]atrim=start=$start,asetpts=PTS-STARTPTS[b];[0:a]atrim=end=$start,asetpts=PTS-STARTPTS[a];[b][a]concat=n=2:v=0:a=1,${post}[o]" \
    -map '[o]' "${enc[@]}" "$dst"
}

i=0
for f in 0 0.25 0.5 0.75; do
  render "$src/rain-light.ogg" "$f" "$mono" "$out/rain-light-$i.ogg"; i=$((i + 1))
done
i=0
for f in 0.13 0.38 0.63 0.88; do
  render "$src/rain-heavy.ogg" "$f" "$mono" "$out/rain-heavy-$i.ogg"; i=$((i + 1))
done

render "$src/rain-roof.ogg" 0 anull "$out/rain-roof.ogg"
render "$src/rain-light.ogg" 0.4 "$lp08" "$out/rain-roof-patter.ogg"
render "$src/rain-light.ogg" 0 "$lp10" "$out/rain-muffled-light.ogg"
render "$src/rain-heavy.ogg" 0 "$lp10" "$out/rain-muffled-heavy.ogg"
