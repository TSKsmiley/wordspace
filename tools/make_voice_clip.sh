#!/usr/bin/env bash
# Makes a test voice clip with a local text-to-speech tool, for --hear=.
# Usage: tools/make_voice_clip.sh "move this there" out.wav
set -euo pipefail
TEXT="$1"
OUT="${2:-clip.wav}"
PIPER_HOME="${PIPER_HOME:-$HOME/.local/share/wordspace-piper}"
PIPER="$(command -v piper || true)"
[ -z "$PIPER" ] && [ -x "$PIPER_HOME/venv/bin/piper" ] && PIPER="$PIPER_HOME/venv/bin/piper"
PIPER_MODEL="${PIPER_MODEL:-$PIPER_HOME/en_US-lessac-medium.onnx}"
if [ -n "$PIPER" ] && [ -f "$PIPER_MODEL" ]; then
  # piper sounds far more natural than espeak, which whisper often mishears
  echo "$TEXT" | "$PIPER" -m "$PIPER_MODEL" -f "$OUT"
elif command -v espeak-ng >/dev/null; then
  espeak-ng -s 150 -w "$OUT" "$TEXT"
else
  echo "Install piper (pip, with a voice in $PIPER_HOME) or espeak-ng (sudo pacman -S espeak-ng)." >&2
  exit 1
fi
echo "Wrote $OUT"
