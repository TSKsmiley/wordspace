#!/usr/bin/env bash
# Grabs what the Steam Frame's compositor shows (gamescope's PipeWire video node), from the PC:
# one picture, or a short video. Unlike capture_view (a camera inside the app), this is the real
# output, so it would show foveation warp, passthrough and overlays.
#
#   tools/frame_shot.sh [--host frame] [--out DIR] [--video SECONDS]   prints the saved file's path
#
# Uses ~/wordspace/recordings/pwcap on the headset (reads the gamescope node, writes raw BGRx frames)
# and ffmpeg there. gamescope only sends frames while something draws: with nothing on screen, or the
# headset in standby, this fails with "no frames". Which picture gamescope carries while a VR app runs
# (the in-headset view or only the flat Steam UI) still needs checking with the headset worn.
set -uo pipefail
# DISABLED: on 2026-12-20 stopping a pwcap capture crashed gamescope on the Frame (pipewire.cpp:54
# destroy_buffer assert when the capture disconnected), taking SteamVR and Wordspace down with it.
# Off until pwcap stops gracefully (pause the stream, let gamescope finish its copy, then disconnect).
if [ "${WORDSPACE_ALLOW_PWCAP:-0}" != 1 ]; then
	echo "frame_shot.sh is disabled: stopping the capture crashed gamescope on the headset (issue #62)" >&2
	exit 3
fi
HOST=frame
OUT=/tmp/frame-shots
VIDEO=0
while [ $# -gt 0 ]; do
	case "$1" in
	--host) HOST=$2; shift ;;
	--out) OUT=$2; shift ;;
	--video) VIDEO=$2; shift ;;
	-h | --help) sed -n '2,11p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
	*) echo "unknown option $1" >&2; exit 2 ;;
	esac
	shift
done
mkdir -p "$OUT"
STAMP=$(date +%Y%m%d-%H%M%S)
if [ "$VIDEO" != 0 ]; then EXT=mp4; else EXT=jpg; fi
REMOTE=/tmp/wordspace-shot.$EXT

# shellcheck disable=SC2087 # expanded here on purpose: VIDEO, REMOTE
ssh -o ConnectTimeout=8 "$HOST" bash -s <<EOF
set -u
export XDG_RUNTIME_DIR=/run/user/\$(id -u)
PW=~/wordspace/recordings/pwcap
[ -x "\$PW" ] || { echo "no \$PW on the headset" >&2; exit 1; }
id=\$(pw-dump 2>/dev/null | python3 -c 'import json,sys
for o in json.load(sys.stdin):
    if o.get("info",{}).get("props",{}).get("node.name")=="gamescope": print(o["id"]); break')
[ -n "\$id" ] || { echo "no gamescope video node in PipeWire" >&2; exit 1; }
rm -f /tmp/wordspace-shot.* /tmp/wordspace-shot-err
if [ "$VIDEO" = 0 ]; then FPS=5; SECS=8; else FPS=30; SECS=\$(( $VIDEO + 4 )); fi
# The size comes from pwcap's "size WxH" line once the stream is set up.
timeout \$SECS "\$PW" \$id \$FPS 2>/tmp/wordspace-shot-err >/tmp/wordspace-shot.raw &
for _ in \$(seq 1 30); do grep -q '^size ' /tmp/wordspace-shot-err 2>/dev/null && break; sleep 0.2; done
SIZE=\$(sed -n 's/^size \([0-9]*x[0-9]*\).*/\1/p' /tmp/wordspace-shot-err | head -1)
wait
[ -n "\$SIZE" ] || { echo "pwcap got no stream: \$(tr '\n' ' ' </tmp/wordspace-shot-err)" >&2; exit 1; }
W=\${SIZE%x*}; H=\${SIZE#*x}
[ "\$(stat -c %s /tmp/wordspace-shot.raw)" -ge \$((W * H * 4)) ] || { echo "no frames (nothing drawing, or the headset is in standby)" >&2; exit 1; }
if [ "$VIDEO" = 0 ]; then
	tail -c \$((W * H * 4)) /tmp/wordspace-shot.raw | ffmpeg -y -loglevel error -f rawvideo -pix_fmt bgr0 -s \$SIZE -i - -frames:v 1 -pix_fmt yuvj420p $REMOTE
else
	ffmpeg -y -loglevel error -f rawvideo -pix_fmt bgr0 -s \$SIZE -r \$FPS -i /tmp/wordspace-shot.raw -t $VIDEO -c:v libx264 -preset veryfast -pix_fmt yuv420p $REMOTE
fi
rm -f /tmp/wordspace-shot.raw
[ -s $REMOTE ]
EOF
[ $? = 0 ] || exit 1
scp -q "$HOST:$REMOTE" "$OUT/frame-$STAMP.$EXT" && echo "$OUT/frame-$STAMP.$EXT"
