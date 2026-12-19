#!/usr/bin/env bash
# Downloads a curated set of piper voices into ~/.local/share/wordspace-piper/ so
# people can pick one they like in the voice menu (some voices annoy some people).
# All are medium quality (ryan is high) and run on the Steam Frame's CPU.
# Men and women, American, British, Scottish and Northern English accents.
# Usage: tools/download_voices.sh [voice ...]   (default: the whole set)
# Then tools/deploy_frame.sh sends every installed voice to the headset.
set -euo pipefail
DIR="${PIPER_HOME:-$HOME/.local/share/wordspace-piper}"
BASE="https://huggingface.co/rhasspy/piper-voices/resolve/main/en"
VOICES=("$@")
if [ ${#VOICES[@]} -eq 0 ]; then
  VOICES=(
    en_US-ryan-high en_US-libritts_r-medium en_US-lessac-medium
    en_US-amy-medium en_US-kristin-medium en_US-hfc_female-medium
    en_US-joe-medium en_US-john-medium en_US-norman-medium
    en_GB-alba-medium en_GB-cori-medium en_GB-alan-medium en_GB-northern_english_male-medium
  )
fi
mkdir -p "$DIR"
for v in "${VOICES[@]}"; do
  # en_US-hfc_female-medium -> en_US/hfc_female/medium/
  lang="${v%%-*}"; rest="${v#*-}"; quality="${rest##*-}"; speaker="${rest%-*}"
  for ext in onnx onnx.json; do
    out="$DIR/$v.$ext"
    if [ -s "$out" ]; then continue; fi
    echo "Downloading $v.$ext"
    curl -fL --retry 3 -o "$out.part" "$BASE/$lang/$speaker/$quality/$v.$ext"
    mv "$out.part" "$out"
  done
done
echo "Voices in $DIR:"; ls "$DIR"/*.onnx | xargs -n1 basename
