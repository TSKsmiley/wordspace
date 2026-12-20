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
rsync -avL --progress build-frame/ "$HOST":~/wordspace/
# The launcher Steam's non-Steam game entry runs (logs go to ~/wordspace/logs/)
rsync -av tools/frame_launch.sh "$HOST":~/wordspace/launch.sh
# SteamVR app manifest, so SteamVR knows the shortcut is a VR app (no floating desktop-game panel)
rsync -av tools/frame_vr_manifest.vrmanifest "$HOST":~/wordspace/wordspace.vrmanifest
rsync -av tools/frame_vr_manifest.sh "$HOST":~/wordspace/frame_vr_manifest.sh
ssh "$HOST" 'XDG_RUNTIME_DIR=/run/user/$(id -u) ~/wordspace/frame_vr_manifest.sh'

# Speech model: base.en runs well on the headset's CPU (small.en too, if present, but slower)
rsync -avL --progress game/models/ggml-base.en.bin "$HOST":.local/share/godot/app_userdata/Wordspace/models/

# Voices: every installed piper voice, so the in-VR voice menu lists them all
# (VOICES="a b ..." to send only some)
if [ -z "${VOICES:-}" ]; then
  VOICES=$(ls "$HOME/.local/share/wordspace-piper/"*.onnx 2>/dev/null | xargs -n1 basename | sed 's/\.onnx$//')
fi
FILES=()
for v in $VOICES; do
  FILES+=("$HOME/.local/share/wordspace-piper/$v.onnx" "$HOME/.local/share/wordspace-piper/$v.onnx.json")
done
rsync -avL --progress "${FILES[@]}" "$HOST":.local/share/wordspace-piper/

echo "Deployed Wordspace $(sed -n 's/^version=//p' build-frame/VERSION 2>/dev/null)."
echo "Start it on the headset with: ssh $HOST '~/wordspace/wordspace.arm64'"
