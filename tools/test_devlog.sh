#!/usr/bin/env bash
# Test for the session log (src/devlog.*): development mode logs requests, Claude's turns,
# tool calls, world events and perf samples; normal mode logs only the minimum (start, errors,
# end); a crash and an unclean exit are recorded; old sessions are pruned.
# Starts the app headless and flatscreen with a stand-in for Claude Code that answers every
# request with a reply, one tool call (made over MCP) and a result. Needs: godot 4.7, curl, jq.
#
#   tools/test_devlog.sh [path/to/godot]
set -u
GODOT=${1:-godot}
OUT=${OUT:-/tmp/wordspace-devlog}
PORT=${PORT:-7878}
cd "$(dirname "$0")/.."
if [ ! -f game/.godot/extension_list.cfg ]; then
	timeout 120 "$GODOT" --headless --path game --import >/dev/null 2>&1
fi
if curl -s -o /dev/null "localhost:$PORT/mcp"; then
	echo "Port $PORT is already in use; close the running Wordspace first." >&2
	exit 1
fi
rm -rf "$OUT"
mkdir -p "$OUT/cfg/wordspace"
export XDG_DATA_HOME="$OUT/data" XDG_CONFIG_HOME="$OUT/cfg"
LOGS="$XDG_DATA_HOME/wordspace/logs"

# Stand-in for `claude -p --input-format stream-json --output-format stream-json`.
MOCK="$OUT/mock-claude"
cat >"$MOCK" <<EOF
#!/usr/bin/env bash
echo '{"type":"system","subtype":"init","session_id":"test-session","model":"mock-model","claude_code_version":"0.0.0","mcp_servers":[{"name":"wordspace","status":"connected"}]}'
while read -r line; do
	echo '{"type":"assistant","message":{"content":[{"type":"tool_use","name":"mcp__wordspace__spawn_cube","input":{"position":[0,1,-2]}}]}}'
	curl -s -m 10 -H "Content-Type: application/json" localhost:$PORT/mcp -d '{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"spawn_cube","arguments":{"position":[0,1,-2],"color":"blue"}}}' >/dev/null
	echo '{"type":"assistant","message":{"content":[{"type":"text","text":"Made a blue cube."}]}}'
	echo '{"type":"result","subtype":"success","duration_ms":1234,"duration_api_ms":1000,"num_turns":2,"is_error":false,"result":"Made a blue cube."}'
	echo "mock stderr line" >&2
done
EOF
chmod +x "$MOCK"

PASS=0
FAIL=0
check() { # NAME JQ-EXPR (on the session's lines as one array) FILE
	if jq -se "$2" "$3" >/dev/null 2>&1; then
		PASS=$((PASS + 1))
		echo "ok   $1"
	else
		FAIL=$((FAIL + 1))
		echo "FAIL $1"
	fi
}
wait_mcp() {
	for _ in $(seq 90); do
		curl -s -m 2 -H "Content-Type: application/json" "localhost:$PORT/mcp" -d '{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"get_events","arguments":{"limit":1}}}' | jq -e '.result.isError == false' >/dev/null 2>&1 && return 0
		sleep 0.5
	done
	return 1
}
mcp_ok() { # NAME TOOL JQ-EXPR (on {isError, value}): checks a tool's answer on the running app
	local res
	res=$(curl -s -m 10 -H "Content-Type: application/json" "localhost:$PORT/mcp" -d "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":{\"name\":\"$2\",\"arguments\":{}}}" |
		jq -c '.result | {isError, value: (.content[0].text | (try fromjson catch .))}')
	if echo "$res" | jq -e "$3" >/dev/null 2>&1; then
		PASS=$((PASS + 1)); echo "ok   $1"
	else
		FAIL=$((FAIL + 1)); echo "FAIL $1: ${res:0:300}"
	fi
}
run() { # LOGFILE ARGS... : starts the app in the background, sets APP
	setsid "$GODOT" --headless --path game --xr-mode off -- --flat --no-lobby --fresh --port="$PORT" "--claude=$MOCK" "${@:2}" >"$1" 2>&1 &
	APP=$!
}
newest() { ls "$LOGS"/*.jsonl 2>/dev/null | sort | tail -1; }

# 1. Development mode from the settings file, a spoken request, a clean quit.
printf '# test\ndev_mode = true\n' >"$OUT/cfg/wordspace/settings.cfg"
run "$OUT/run1.log" "--say=make a blue cube"
trap 'kill -- -$APP 2>/dev/null' EXIT
wait_mcp || echo "app did not start"
mcp_ok "dev mode: dev_device_info answers (dev bridge)" dev_device_info \
	'.isError == false and .value.xr_active == false and (.value.version | length > 0) and (.value.gpu | has("adapter")) and (.value.machine.cpu_count > 0)'
mcp_ok "dev mode: test tools answer (test_look)" test_look '.isError == false and (.value | has("forward"))'
if curl -s -m 10 -H "Content-Type: application/json" "localhost:$PORT/mcp" -d '{"jsonrpc":"2.0","id":1,"method":"tools/list","params":{}}' |
	jq -e '[.result.tools[].name] | length > 10 and all(.[]; startswith("test_") or startswith("dev_") | not)' >/dev/null; then
	PASS=$((PASS + 1)); echo "ok   dev and test tools are not listed to Claude"
else
	FAIL=$((FAIL + 1)); echo "FAIL dev and test tools are not listed to Claude"
fi
sleep 11
kill -TERM -- -"$APP"
wait "$APP" 2>/dev/null
F1=$(newest)
echo "dev-mode log: $F1"
check "session_start with version and dev_mode" '.[0].type == "session_start" and (.[0].version | length > 0) and .[0].dev_mode == true and (.[0].device | has("cpu_cores"))' "$F1"
check "the request as spoken" 'any(.[]; .type == "speech" and .text == "make a blue cube")' "$F1"
check "claude_request with context" 'any(.[]; .type == "claude_request" and .spoken == "make a blue cube" and (.context | startswith("<context>")))' "$F1"
check "claude_init (model, MCP)" 'any(.[]; .type == "claude_init" and .model == "mock-model")' "$F1"
check "claude_tool_call with input" 'any(.[]; .type == "claude_tool_call" and .name == "mcp__wordspace__spawn_cube" and .input.position == [0,1,-2])' "$F1"
check "tool run by the app, timed" 'any(.[]; .type == "tool" and .name == "spawn_cube" and (.ms | type == "number") and .args.color == "blue" and .is_error == false)' "$F1"
check "claude_reply" 'any(.[]; .type == "claude_reply" and .text == "Made a blue cube.")' "$F1"
check "claude_turn_done" 'any(.[]; .type == "claude_turn_done" and .duration_ms == 1234 and .num_turns == 2)' "$F1"
check "claude stderr kept" 'any(.[]; .type == "claude_stderr" and .text == "mock stderr line")' "$F1"
check "perf samples" '[.[] | select(.type == "perf")] | length >= 1 and (.[0] | has("fps") and has("p95_ms") and has("cpu_ms_avg") and has("triangles") and has("mode"))' "$F1"
check "console output" 'any(.[]; .type == "print")' "$F1"
check "lines are in time order" '[.[] | .t // 0] as $t | $t == ($t | sort)' "$F1"
check "session_end last" '.[-1].type == "session_end" and .[-1].why == "quit"' "$F1"
check "device report logged once" '[.[] | select(.type == "device")] | length == 1 and (.[0].gpu | has("renderer"))' "$F1"
check "no transcript lines duplicated as prints" 'all(.[]; .type != "print" or ((.text | startswith("[claude] ")) | not))' "$F1"

# 2. A crash in development mode.
run "$OUT/run2.log"
wait_mcp || echo "app did not start"
sleep 1
kill -SEGV "$APP"
wait "$APP" 2>/dev/null
F2=$(newest)
check "crash line" 'any(.[]; .type == "crash" and .signal == 11)' "$F2"
check "engine crash output kept" 'any(.[]; .type == "crash_output")' "$F2"

# 3. Normal mode (no settings): the minimum only, and the crash noticed.
rm "$OUT/cfg/wordspace/settings.cfg"
run "$OUT/run3.log" "--say=make a blue cube" --model=/nonexistent.bin # no speech model: always a warning to keep
wait_mcp || echo "app did not start"
mcp_ok "normal mode: dev_device_info refused" dev_device_info '.isError == true'
mcp_ok "normal mode: test tools refused" test_look '.isError == true'
sleep 7
kill -TERM -- -"$APP"
wait "$APP" 2>/dev/null
F3=$(newest)
check "normal mode: dev_mode false" '.[0].type == "session_start" and .[0].dev_mode == false' "$F3"
check "normal mode: previous crash noticed" 'any(.[]; .type == "unclean_exit")' "$F3"
check "normal mode: no transcripts, requests, perf or prints" 'all(.[]; .type as $x | ["speech", "heard", "claude_request", "claude_reply", "claude_tool_call", "tool", "perf", "print"] | index($x) | not)' "$F3"
check "normal mode: warnings kept" 'any(.[]; .type == "warning")' "$F3"
check "normal mode: claude_init kept" 'any(.[]; .type == "claude_init")' "$F3"
check "normal mode: session_end" '.[-1].type == "session_end"' "$F3"
if grep -q "make a blue cube\|-> claude" "$OUT/run3.log"; then
	FAIL=$((FAIL + 1)); echo "FAIL normal mode: console still shows the request"
else
	PASS=$((PASS + 1)); echo "ok   normal mode: console has no transcript"
fi

# 4. Old sessions are pruned (KEEP_SESSIONS = 30).
for i in $(seq -w 1 40); do echo '{"type":"session_end"}' >"$LOGS/20000101-0000$i.jsonl"; done
run "$OUT/run4.log" --no-dev-mode
wait_mcp || echo "app did not start"
kill -TERM -- -"$APP"
wait "$APP" 2>/dev/null
N=$(ls "$LOGS"/*.jsonl | wc -l)
if [ "$N" -le 30 ]; then
	PASS=$((PASS + 1)); echo "ok   pruned to $N sessions"
else
	FAIL=$((FAIL + 1)); echo "FAIL pruning: $N sessions"
fi

# 5. The PC summary tool reads these files.
if tools/frame_logs.sh --local "$F1" >"$OUT/summary.txt" 2>&1 && grep -q "make a blue cube" "$OUT/summary.txt" && grep -q "fps" "$OUT/summary.txt"; then
	PASS=$((PASS + 1)); echo "ok   frame_logs.sh summarizes a session"
else
	FAIL=$((FAIL + 1)); echo "FAIL frame_logs.sh: $(head -c 2000 "$OUT/summary.txt")"
fi

echo "$PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
