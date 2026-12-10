#!/usr/bin/env bash
# Makes the spoken clips for demo/showcase.txt with piper (not the voice Claude replies in, so it is
# easy to tell from Claude's replies). Each clip gets 0.5 s of silence first.
set -euo pipefail
cd "$(dirname "$0")/clips"
P="${PIPER_HOME:-$HOME/.local/share/wordspace-piper}"
VOICE="$P/en_US-lessac-high.onnx" # venv/bin/python -m piper_tts.download_voices en_US-lessac-high
speak() { echo "$1" | "$P/venv/bin/piper" -m "$VOICE" --length-scale 1.1 -f "$2" 2>/dev/null; }
clip() {
  speak "$2" raw.wav
  ffmpeg -loglevel error -y -i raw.wav -af "adelay=500:all=1,apad=pad_dur=0.3" -ar 16000 -ac 1 "$1.wav"
  rm raw.wav
}
clip sofa "Put a sofa there."
clip tv "Put a TV over there, facing the sofa."
clip button "Add a power button for the TV, right here."
clip spin "Make this one spin slowly."
clip sunset "Now make it sunset."
# "Move this ... over there" with a pause, so the crosshair can move between the words.
speak "Move this" a.wav
speak "over there." b.wav
ffmpeg -loglevel error -y -i a.wav -i b.wav -filter_complex "[0]adelay=500:all=1,apad=pad_dur=0.45[a];[a][1]concat=n=2:v=0:a=1,apad=pad_dur=0.3" -ar 16000 -ac 1 move.wav
rm a.wav b.wav
