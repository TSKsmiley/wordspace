#!/usr/bin/env bash
# Dev bridge: call Wordspace's MCP tools on the running app on the Steam Frame, from the PC.
# Opens (and reuses) an ssh tunnel from localhost:$LOCAL_PORT to the app's MCP server on the
# headset (127.0.0.1:7878 there), so a developer or a Claude thread can look at and drive the
# live app: scene tree, inspect, performance, capture_view, device info, test input.
#
#   tools/frame_mcp.sh TOOL ['{"json":"args"}']   call a tool; text is printed, images saved (path printed)
#   tools/frame_mcp.sh --list                      the tools Claude sees (test_*/dev_* are unlisted)
#   tools/frame_mcp.sh --wait [SECONDS]            wait until the app answers (default 60 s)
#   tools/frame_mcp.sh --close                     close the tunnel
# Options (before the command): --host HOST (default frame), --port N (app's MCP port, default 7878),
#   --out DIR (where images go, default /tmp/frame-mcp).
#
# Unlisted tools answer only when the app runs in dev mode (dev_mode = true in settings.cfg on the
# headset, tools/frame_logs.sh --dev-mode on) or with --test-tools: dev_device_info (hardware,
# OpenXR runtime, controller model part names), test_look, test_input, test_lobby, test_tutorial...
set -euo pipefail
HOST=frame
PORT=7878
OUT=/tmp/frame-mcp
while [ $# -gt 0 ]; do
	case "$1" in
	--host) HOST=$2; shift 2 ;;
	--port) PORT=$2; shift 2 ;;
	--out) OUT=$2; shift 2 ;;
	*) break ;;
	esac
done
LOCAL_PORT=${LOCAL_PORT:-$((PORT + 10000))}
SOCK="/tmp/wordspace-mcp-$HOST-$PORT.sock"
URL="http://127.0.0.1:$LOCAL_PORT/mcp"

tunnel() {
	if ssh -S "$SOCK" -O check "$HOST" 2>/dev/null; then
		return 0
	fi
	rm -f "$SOCK"
	ssh -f -N -M -S "$SOCK" -o ExitOnForwardFailure=yes -o ConnectTimeout=8 -o ServerAliveInterval=15 \
		-L "$LOCAL_PORT:127.0.0.1:$PORT" "$HOST"
}

rpc() { # METHOD PARAMS-JSON
	curl -s -m "${TIMEOUT:-60}" -H "Content-Type: application/json" "$URL" \
		-d "$(jq -nc --arg m "$1" --argjson p "$2" '{jsonrpc:"2.0",id:1,method:$m,params:$p}')"
}

case "${1:-}" in
"" | -h | --help)
	sed -n '2,17p' "$0" | sed 's/^# \{0,1\}//'
	exit 0 ;;
--close)
	ssh -S "$SOCK" -O exit "$HOST" 2>/dev/null || true
	rm -f "$SOCK"
	exit 0 ;;
--wait)
	tunnel
	end=$(( $(date +%s) + ${2:-60} ))
	while [ "$(date +%s)" -lt "$end" ]; do
		if TIMEOUT=5 rpc tools/list '{}' | jq -e '.result.tools | length > 0' >/dev/null 2>&1; then
			echo "app is answering on $HOST:$PORT"
			exit 0
		fi
		sleep 2
	done
	echo "no answer from the app on $HOST:$PORT (is it running? ssh $HOST 'pgrep -af wordspace.arm64')" >&2
	exit 1 ;;
--list)
	tunnel
	rpc tools/list '{}' | jq -r '.result.tools[] | "\(.name): \(.description | split(". ")[0])"'
	exit 0 ;;
esac

TOOL=$1
ARGS=${2:-'{}'}
tunnel
RES=$(rpc tools/call "$(jq -nc --arg n "$TOOL" --argjson a "$ARGS" '{name:$n,arguments:$a}')") || {
	echo "no answer from the app on $HOST:$PORT (is it running?)" >&2
	exit 1
}
if ! jq -e '.result' >/dev/null 2>&1 <<<"$RES"; then
	echo "$RES" >&2
	exit 1
fi
mkdir -p "$OUT"
n=0
while IFS= read -r img; do
	n=$((n + 1))
	f="$OUT/$TOOL-$(date +%Y%m%d-%H%M%S)-$n.jpg"
	base64 -d <<<"$img" >"$f"
	echo "image: $f"
done < <(jq -r '.result.content[] | select(.type=="image") | .data' <<<"$RES")
jq -r '.result.content[] | select(.type=="text") | .text | (try (fromjson) catch .)' <<<"$RES"
jq -e '.result.isError != true' >/dev/null <<<"$RES"
