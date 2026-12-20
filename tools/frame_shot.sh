#!/usr/bin/env bash
# Grabs what the Steam Frame's compositor shows (gamescope's PipeWire video node), from the PC:
# one picture, a short video, or a recording you start and stop. Unlike capture_view (a camera
# inside the app), this is the real output, so it shows foveation, passthrough and overlays.
#
#   tools/frame_shot.sh [--host frame] [--out DIR]          one picture (path printed)
#   tools/frame_shot.sh --video SECONDS                     a short MP4 (path printed)
#   tools/frame_shot.sh --start                             start recording on the headset (~/wordspace/recordings/rec-*.mp4)
#   tools/frame_shot.sh --stop [--fetch]                    stop it gracefully (and copy it here)
#   tools/frame_shot.sh --install                           build tools/pwcap/pwcap.cpp for arm64, copy it to the headset
#
# The capture program (pwcap, ~/.local/bin/wordspace-pwcap on the headset) must stop gracefully:
# killing a capture abruptly crashed gamescope on 2026-12-20 (issue #62), so this script only uses
# pwcap 2 or newer, which pauses the stream and waits before disconnecting, and it only ever stops
# it with SIGINT (never SIGKILL, never by ending the ssh session). gamescope only sends frames while
# something draws: with nothing on screen or the headset in standby, this fails with "no frames".
# In SteamVR's own home gamescope draws nothing either (2026-12-20: 0 frames with the headset worn);
# with Wordspace running it does (its flat window).
set -uo pipefail
cd "$(dirname "$0")/.."
HOST=frame
OUT=/tmp/frame-shots
MODE=shot
VIDEO=0
FETCH=0
while [ $# -gt 0 ]; do
	case "$1" in
	--host) HOST=$2; shift ;;
	--out) OUT=$2; shift ;;
	--video) MODE=video; VIDEO=$2; shift ;;
	--start) MODE=start ;;
	--stop) MODE=stop ;;
	--fetch) FETCH=1 ;;
	--install) MODE=install ;;
	-h | --help) sed -n '2,16p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
	*) echo "unknown option $1" >&2; exit 2 ;;
	esac
	shift
done
mkdir -p "$OUT"
# Until the graceful pwcap has been stopped many times on the headset without trouble (issue #62),
# captures need WORDSPACE_ALLOW_PWCAP=1, and only with nobody wearing the headset.
if [ "$MODE" != install ] && [ "${WORDSPACE_ALLOW_PWCAP:-0}" != 1 ]; then
	echo "frame_shot.sh captures are on hold until the safe-stop test passes on the headset (issue #62)" >&2
	exit 3
fi
PW='~/.local/bin/wordspace-pwcap'

if [ $MODE = install ]; then
	# Linked against the Frame's own libpipewire, so the binary matches what runs there.
	LIB=$(mktemp -d)
	scp -q "$HOST:/usr/lib/libpipewire-0.3.so.0" "$LIB/libpipewire-0.3.so.0" || { echo "could not copy libpipewire from $HOST" >&2; exit 1; }
	ln -sf libpipewire-0.3.so.0 "$LIB/libpipewire-0.3.so"
	aarch64-linux-gnu-g++ -O2 -std=c++17 -o "$LIB/pwcap" tools/pwcap/pwcap.cpp \
		-I/usr/include/pipewire-0.3 -I/usr/include/spa-0.2 -L"$LIB" -lpipewire-0.3 -lpthread -Wl,--allow-shlib-undefined || exit 1
	ssh "$HOST" 'mkdir -p ~/.local/bin' && scp -q "$LIB/pwcap" "$HOST:.local/bin/wordspace-pwcap" && rm -rf "$LIB"
	ssh "$HOST" "$PW --version"
	exit $?
fi

if [ $MODE = stop ]; then
	# SIGINT to pwcap only: it pauses, disconnects and exits; ffmpeg then reaches the end of its
	# input and finishes the file. Never stop ffmpeg first.
	F=$(ssh "$HOST" 'pkill -INT -f "^[^ ]*wordspace-pwcap " || echo "no capture was running" >&2
		for _ in $(seq 20); do pgrep -f "^[^ ]*wordspace-pwcap " >/dev/null || break; sleep 0.5; done
		for _ in $(seq 40); do pgrep -f "[f]fmpeg-wordspace-rec" >/dev/null || break; sleep 0.5; done
		# ffmpeg still waiting to open the fifo (no frames ever came): give it end-of-file.
		pgrep -f "[f]fmpeg-wordspace-rec" >/dev/null && [ -p /tmp/wordspace-pwcap.fifo ] && timeout 5 sh -c ": >/tmp/wordspace-pwcap.fifo"
		F=$(cat /tmp/wordspace-rec.path 2>/dev/null); rm -f /tmp/wordspace-rec.path /tmp/wordspace-pwcap.fifo
		if [ -n "$F" ] && { [ ! -s "$F" ] || grep -q "stopped after 0 frames" /tmp/wordspace-pwcap.err 2>/dev/null; }; then rm -f "$F"; echo "no frames were recorded (nothing drawing, or the headset in standby)" >&2; F=""; fi
		echo "$F"')
	[ -n "$F" ] || exit 1
	echo "$HOST:$F"
	if [ $FETCH = 1 ]; then scp -q "$HOST:$F" "$OUT/" && echo "$OUT/$(basename "$F")"; fi
	exit 0
fi

# shellcheck disable=SC2087 # expanded here on purpose: MODE, VIDEO, PW
ssh -o ConnectTimeout=8 "$HOST" bash -s <<EOF
set -u
export XDG_RUNTIME_DIR=/run/user/\$(id -u)
PW=$PW
\$PW --version 2>/dev/null | grep -q '^pwcap [2-9]' || { echo "the headset has no graceful pwcap yet: run tools/frame_shot.sh --install" >&2; exit 1; }
if pgrep -f "^[^ ]*wordspace-pwcap " >/dev/null; then echo "a capture is already running (tools/frame_shot.sh --stop)" >&2; exit 1; fi
id=\$(pw-dump 2>/dev/null | python3 -c 'import json,sys
for o in json.load(sys.stdin):
    if o.get("info",{}).get("props",{}).get("node.name")=="gamescope": print(o["id"]); break')
[ -n "\$id" ] || { echo "no gamescope video node in PipeWire" >&2; exit 1; }
mkdir -p ~/wordspace/recordings
cd ~/wordspace/recordings
rm -f /tmp/wordspace-shot.* /tmp/wordspace-pwcap.err /tmp/wordspace-pwcap.fifo
case "$MODE" in
shot)
	# A few frames, then pwcap stops by itself (gracefully); SIGINT if it hangs, never SIGKILL.
	timeout -s INT 20 \$PW \$id 5 --frames 3 2>/tmp/wordspace-pwcap.err >/tmp/wordspace-shot.raw
	SIZE=\$(sed -n 's/^size \([0-9]*x[0-9]*\).*/\1/p' /tmp/wordspace-pwcap.err | head -1)
	[ -n "\$SIZE" ] || { echo "pwcap got no stream: \$(tr '\n' ' ' </tmp/wordspace-pwcap.err)" >&2; exit 1; }
	W=\${SIZE%x*}; H=\${SIZE#*x}
	[ "\$(stat -c %s /tmp/wordspace-shot.raw)" -ge \$((W * H * 4)) ] || { echo "no frames (nothing drawing, or the headset is in standby)" >&2; exit 1; }
	tail -c \$((W * H * 4)) /tmp/wordspace-shot.raw | ffmpeg -y -loglevel error -f rawvideo -pix_fmt bgr0 -s \$SIZE -i - -frames:v 1 -pix_fmt yuvj420p /tmp/wordspace-shot.jpg
	rm -f /tmp/wordspace-shot.raw ;;
video | start)
	# pwcap writes into a fifo; ffmpeg starts once pwcap has said the size. Both detached (setsid),
	# so the ssh session ending never stops them; only --stop (SIGINT) or --frames does.
	FPS=30
	F=\$HOME/wordspace/recordings/rec-\$(date +%Y%m%d-%H%M%S).mp4
	echo "\$F" >/tmp/wordspace-rec.path
	mkfifo /tmp/wordspace-pwcap.fifo
	FRAMES=""
	[ "$MODE" = video ] && FRAMES="--frames \$(( $VIDEO * FPS ))"
	setsid nohup \$PW \$id \$FPS \$FRAMES --out /tmp/wordspace-pwcap.fifo 2>/tmp/wordspace-pwcap.err >/dev/null </dev/null &
	for _ in \$(seq 50); do grep -q '^size ' /tmp/wordspace-pwcap.err 2>/dev/null && break; sleep 0.2; done
	SIZE=\$(sed -n 's/^size \([0-9]*x[0-9]*\).*/\1/p' /tmp/wordspace-pwcap.err | head -1)
	if [ -z "\$SIZE" ]; then
		pkill -INT -f "^[^ ]*wordspace-pwcap "
		for _ in \$(seq 20); do pgrep -f "^[^ ]*wordspace-pwcap " >/dev/null || break; sleep 0.5; done
		rm -f /tmp/wordspace-rec.path /tmp/wordspace-pwcap.fifo
		echo "pwcap got no stream: \$(tr '\n' ' ' </tmp/wordspace-pwcap.err)" >&2; exit 1
	fi
	setsid nohup bash -c "exec -a ffmpeg-wordspace-rec ffmpeg -y -loglevel error -f rawvideo -pix_fmt bgr0 -s \$SIZE -r \$FPS -i /tmp/wordspace-pwcap.fifo -c:v libx264 -preset ultrafast -pix_fmt yuv420p \$F" >ffmpeg.log 2>&1 </dev/null &
	if [ "$MODE" = video ]; then
		for _ in \$(seq \$(( ($VIDEO + 10) * 2 ))); do pgrep -f "^[^ ]*wordspace-pwcap " >/dev/null || break; sleep 0.5; done
		pkill -INT -f "^[^ ]*wordspace-pwcap " 2>/dev/null
		for _ in \$(seq 20); do pgrep -f "[f]fmpeg-wordspace-rec" >/dev/null || break; sleep 0.5; done
		pgrep -f "[f]fmpeg-wordspace-rec" >/dev/null && timeout 5 sh -c ": >/tmp/wordspace-pwcap.fifo"
		rm -f /tmp/wordspace-rec.path /tmp/wordspace-pwcap.fifo
		{ [ -s "\$F" ] && ! grep -q "stopped after 0 frames" /tmp/wordspace-pwcap.err; } || { rm -f "\$F"; echo "no frames were recorded (nothing drawing, or the headset in standby) \$(tail -3 ffmpeg.log)" >&2; exit 1; }
	fi ;;
esac
EOF
[ $? = 0 ] || exit 1
case $MODE in
shot)
	F="$OUT/frame-$(date +%Y%m%d-%H%M%S).jpg"
	scp -q "$HOST:/tmp/wordspace-shot.jpg" "$F" && echo "$F" ;;
video)
	R=$(ssh "$HOST" 'ls -t ~/wordspace/recordings/rec-*.mp4 | head -1') # the one just made (checked above)
	scp -q "$HOST:$R" "$OUT/" && echo "$OUT/$(basename "$R")" ;;
start)
	echo "recording on $HOST: $(ssh "$HOST" 'cat /tmp/wordspace-rec.path') (stop with tools/frame_shot.sh --stop)" ;;
esac
