#!/usr/bin/env bash
# Records a scripted demo run with Godot's Movie Maker (flatscreen, real Claude Code).
# Usage: tools/record_demo.sh demo/showcase.txt out_dir [godot]
# Writes out_dir/run.avi (video + audio of the spoken replies) and out_dir/run.log
# (lines like "[demo t=12.34] heard: ..." on the video's clock), for tools/edit_demo.py.
# Starts from an empty world folder (user://worlds/showcase) on port 7990, so it
# does not touch your default world or a copy of the app on the usual port.
set -euo pipefail
SCRIPT="$(realpath "$1")"
OUT="$(realpath -m "${2:-demo-out}")"
GODOT="${3:-godot}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
USERDIR="${XDG_DATA_HOME:-$HOME/.local/share}/godot/app_userdata/Wordspace"
mkdir -p "$OUT"
rm -rf "$USERDIR/worlds/showcase"
# One Godot at a time on this machine (other test runs take the same lock).
exec 9>/tmp/wordspace-godot.lock
flock 9
# 1080p and sharper Movie Maker frames, only for this run (--resolution alone keeps 1152x648).
[ -e "$ROOT/game/override.cfg" ] && { echo "game/override.cfg exists; move it away first" >&2; exit 1; }
printf '[editor]\nmovie_writer/mjpeg_quality=0.95\n\n[display]\nwindow/size/viewport_width=1920\nwindow/size/viewport_height=1080\n' > "$ROOT/game/override.cfg"
trap 'rm -f "$ROOT/game/override.cfg"' EXIT
"$GODOT" --path "$ROOT/game" --xr-mode off --write-movie "$OUT/run.avi" --fixed-fps 30 -- --flat --world=showcase --fresh --no-lobby --port=7990 --demo="$SCRIPT" 2>&1 | tee "$OUT/run.log"
