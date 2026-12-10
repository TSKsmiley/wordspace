#!/usr/bin/env bash
# Copies the Frame build, the speech model and the voices to the headset over ssh.
# Usage: tools/deploy_frame.sh [ssh-host]   (default host: frame, from ~/.ssh/config)
# First time on a headset, also run: ssh frame 'bash -s' < tools/frame_setup.sh
set -euo pipefail
cd "$(dirname "$0")/.."
HOST="${1:-frame}"
[ -x build-frame/wordspace.arm64 ] || { echo "Run tools/build_frame.sh first" >&2; exit 1; }

# The game
ssh "$HOST" 'mkdir -p ~/wordspace ~/.local/share/godot/app_userdata/Wordspace/models ~/.local/share/wordspace-piper'
rsync -av --progress build-frame/ "$HOST":~/wordspace/

# Speech model: base.en runs well on the headset's CPU (small.en too, if present, but slower)
rsync -av --progress game/models/ggml-base.en.bin "$HOST":.local/share/godot/app_userdata/Wordspace/models/

# Voices: every piper voice from the PC (both the good and the performance voice)
rsync -av --progress --include='*.onnx' --include='*.onnx.json' --exclude='*' \
  "$HOME/.local/share/wordspace-piper/" "$HOST":.local/share/wordspace-piper/

echo "Deployed. Start it on the headset with: ssh $HOST '~/wordspace/wordspace.arm64'"
