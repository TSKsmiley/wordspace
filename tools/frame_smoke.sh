#!/usr/bin/env bash
# Smoke test of the build installed on the Steam Frame, run from the PC after tools/deploy_frame.sh.
# Starts Wordspace on the headset (unless it already runs), waits for it, then checks over the dev
# bridge (tools/frame_mcp.sh): the app answers, its version is the deployed one, the OpenXR session
# and controller models, frame rate, no errors; optionally one real Claude turn ("put a cube in front
# of me") with speech; saves capture_view and, when the headset shows something, the compositor
# picture (tools/frame_shot.sh). Quits the app again if it started it.
#
#   tools/frame_smoke.sh [--host frame] [--claude] [--keep-running] [--out DIR]
#
# Notes: with nobody wearing the headset SteamVR keeps the app in standby (about 1 fps, xr state not
# "focussed"), so frame rate is only reported, not judged. --claude uses the subscription (one short
# turn). The app starts in dev mode for this run (--dev-mode), whatever settings.cfg says.
set -uo pipefail
cd "$(dirname "$0")/.."
HOST=frame
CLAUDE=0
KEEP=0
OUT=""
while [ $# -gt 0 ]; do
	case "$1" in
	--host) HOST=$2; shift ;;
	--claude) CLAUDE=1 ;;
	--keep-running) KEEP=1 ;;
	--out) OUT=$2; shift ;;
	-h | --help) sed -n '2,15p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
	*) echo "unknown option $1" >&2; exit 2 ;;
	esac
	shift
done
OUT=${OUT:-/tmp/frame-smoke-$(date +%Y%m%d-%H%M%S)}
mkdir -p "$OUT"
MCP=(tools/frame_mcp.sh --host "$HOST" --out "$OUT")
PASS=0
FAIL=0
ok() { PASS=$((PASS + 1)); echo "ok    $*"; }
bad() { FAIL=$((FAIL + 1)); echo "FAIL  $*"; }
info() { echo "info  $*"; }

ssh -o ConnectTimeout=8 "$HOST" true 2>/dev/null || { echo "FAIL  $HOST is not reachable over ssh"; exit 1; }
DEPLOYED=$(ssh "$HOST" 'sed -n "s/^version=//p" ~/wordspace/VERSION 2>/dev/null')
info "installed on $HOST: ${DEPLOYED:-unknown}"

STARTED=0
if ssh "$HOST" 'pgrep -f "[w]ordspace.arm64" >/dev/null'; then
	info "Wordspace already runs on $HOST; testing that copy"
else
	EXTRA="--dev-mode"
	[ $CLAUDE = 1 ] && EXTRA="$EXTRA --no-lobby --world=smoke-test --fresh --say=put\\ a\\ small\\ red\\ cube\\ in\\ front\\ of\\ me"
	# The Steam session's environment, so the app opens in the headset like the Steam shortcut does.
	ssh "$HOST" "cd ~/wordspace && rm -rf ~/.local/share/godot/app_userdata/Wordspace/worlds/smoke-test && \
		DISPLAY=:0 XDG_RUNTIME_DIR=/run/user/\$(id -u) DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/\$(id -u)/bus \
		setsid nohup ./launch.sh -- $EXTRA >/dev/null 2>&1 </dev/null &"
	STARTED=1
	info "started Wordspace on $HOST ($EXTRA)"
fi
cleanup() {
	tools/frame_mcp.sh --host "$HOST" --close
	if [ $STARTED = 1 ] && [ $KEEP = 0 ]; then
		ssh "$HOST" 'pkill -TERM -f "[w]ordspace.arm64"; sleep 3; rm -rf ~/.local/share/godot/app_userdata/Wordspace/worlds/smoke-test ~/.local/share/godot/app_userdata/Wordspace/saves/smoke-test' || true
		info "quit Wordspace on $HOST"
	fi
}
trap cleanup EXIT

if "${MCP[@]}" --wait 90 >/dev/null; then ok "app answers over MCP"; else bad "app did not answer within 90 s"; exit 1; fi

if DEV=$("${MCP[@]}" dev_device_info 2>&1); then
	echo "$DEV" >"$OUT/device.json"
	V=$(jq -r .version <<<"$DEV")
	[ -n "$DEPLOYED" ] && [ "$V" = "$DEPLOYED" ] && ok "running version $V" || bad "running version $V, installed $DEPLOYED"
	if [ "$(jq -r .xr_active <<<"$DEV")" = true ]; then
		ok "OpenXR active: $(jq -r '.xr.system_info | [.XRRuntimeName, .XRRuntimeVersion] | join(" ")' <<<"$DEV"), $(jq -r '.xr.refresh_rate' <<<"$DEV") Hz"
	else
		bad "OpenXR not active (flatscreen)"
	fi
	info "controllers: $(jq -r '[.xr.trackers | to_entries[] | select(.key|test("hand")) | "\(.key)=\(.value.profile)"] | join(", ")' <<<"$DEV")"
	info "render models: $(jq -r '.xr.render_models | if .active then "\(.models | length) (\([.models[].top_level_path] | join(", ")))" else "not offered" end' <<<"$DEV")"
	info "GPU: $(jq -r '.gpu | "\(.adapter), \(.renderer), \(.api_version)"' <<<"$DEV")"
else
	bad "dev_device_info: $DEV (is this build older than the dev bridge?)"
fi

PERF=$("${MCP[@]}" get_performance 2>&1) && echo "$PERF" >"$OUT/performance.json"
info "fps $(jq -r '.fps' <<<"$PERF" 2>/dev/null) (target $(jq -r '.target_fps' <<<"$PERF" 2>/dev/null)), foveation $(jq -c '.foveation' <<<"$PERF" 2>/dev/null)"

ERR=$("${MCP[@]}" get_errors '{}' 2>&1)
echo "$ERR" >"$OUT/errors.json"
NERR=$(jq '[.. | objects | select(.type? and (.type|test("error")))] | length' <<<"$ERR" 2>/dev/null || echo "?")
[ "$NERR" = 0 ] && ok "no behavior/runtime errors" || bad "$NERR errors reported by get_errors (see $OUT/errors.json)"

if "${MCP[@]}" capture_view '{}' >"$OUT/capture_view.txt" 2>&1 && grep -q '^image:' "$OUT/capture_view.txt"; then
	ok "capture_view: $(sed -n 's/^image: //p' "$OUT/capture_view.txt" | head -1)"
else
	bad "capture_view gave no image: $(head -c 300 "$OUT/capture_view.txt")"
fi

if [ $CLAUDE = 1 ] && [ $STARTED = 1 ]; then
	found=0
	for _ in $(seq 1 45); do
		if "${MCP[@]}" list_objects '{}' 2>/dev/null | grep -qi cube; then found=1; break; fi
		sleep 2
	done
	[ $found = 1 ] && ok "Claude placed a cube" || bad "no cube after 90 s of the --say request"
fi

if [ -x tools/frame_shot.sh ]; then
	if SHOT=$(tools/frame_shot.sh --host "$HOST" --out "$OUT" 2>&1); then ok "headset picture: $SHOT"; else info "no headset picture: $SHOT"; fi
fi

# The session log on the headset: errors, the xr state, Claude's turn and speech.
LOG=$(ssh "$HOST" 'ls -t ~/.local/share/wordspace/logs/*.jsonl 2>/dev/null | head -1')
if [ -n "$LOG" ]; then
	scp -q "$HOST:$LOG" "$OUT/session.jsonl"
	info "xr states: $(jq -r 'select(.type=="xr") | .event // .state // empty' "$OUT/session.jsonl" 2>/dev/null | tr '\n' ' ')"
	NE=$(jq -r 'select(.type=="error") | .message // .text // tostring' "$OUT/session.jsonl" 2>/dev/null | sort | uniq -c | sort -rn)
	[ -z "$NE" ] && ok "no errors in the session log" || { bad "errors in the session log:"; echo "$NE" | head -10 | sed 's/^/        /'; }
	if [ $CLAUDE = 1 ]; then
		jq -e 'select(.type=="claude_turn_done")' "$OUT/session.jsonl" >/dev/null 2>&1 && ok "Claude turn finished" || bad "no claude_turn_done in the log"
		jq -e 'select(.type=="speech")' "$OUT/session.jsonl" >/dev/null 2>&1 && ok "Claude's reply was spoken" || bad "no speech event in the log"
	fi
fi

echo "$PASS passed, $FAIL failed. Files: $OUT"
[ $FAIL = 0 ]
