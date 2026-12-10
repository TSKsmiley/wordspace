#!/usr/bin/env bash
# Makes a test voice clip with a local text-to-speech tool, for --hear=.
# Usage: tools/make_voice_clip.sh "move this there" out.wav
set -euo pipefail
TEXT="$1"
OUT="${2:-clip.wav}"
if command -v piper >/dev/null && [ -n "${PIPER_MODEL:-}" ]; then
  echo "$TEXT" | piper --model "$PIPER_MODEL" --output_file "$OUT"
elif command -v espeak-ng >/dev/null; then
  espeak-ng -s 150 -w "$OUT" "$TEXT"
else
  echo "Install espeak-ng (sudo pacman -S espeak-ng) or piper (set PIPER_MODEL)." >&2
  exit 1
fi
echo "Wrote $OUT"
