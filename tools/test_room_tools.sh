#!/usr/bin/env bash
# Smoke test for mixed reality: passthrough, the ruler and room-modelling MCP tools.
# Starts the app flatscreen without Claude (so passthrough must refuse cleanly),
# measures with the ruler through MCP, builds walls/floor/furniture from the
# measurements and saves a screenshot. Needs: godot 4.7, curl, jq; xvfb-run for
# real screenshots on a machine without a display.
#
#   tools/test_room_tools.sh [path/to/godot]    # screenshots land in $OUT (default /tmp/wordspace-room-test)
set -u
GODOT=${1:-godot}
OUT=${OUT:-/tmp/wordspace-room-test}
PORT=${PORT:-7878}
cd "$(dirname "$0")/.."
mkdir -p "$OUT"

if [ ! -f game/.godot/extension_list.cfg ]; then
	timeout 120 "$GODOT" --headless --path game --import >/dev/null 2>&1
fi
RENDER=1
if [ -n "${DISPLAY:-}" ]; then
	RUN=("$GODOT")
elif command -v xvfb-run >/dev/null; then
	RUN=(xvfb-run -a -s "-screen 0 1280x720x24" "$GODOT" --rendering-driver opengl3)
else
	RUN=("$GODOT" --headless)
	RENDER=0
fi
if curl -s -o /dev/null "localhost:$PORT/mcp"; then
	echo "Port $PORT is already in use; close the running Wordspace first." >&2
	exit 1
fi
# Start from no saved measurements.
rm -f "${XDG_DATA_HOME:-$HOME/.local/share}/godot/app_userdata/Wordspace/worlds/default/measurements.json"
setsid "${RUN[@]}" --path game --xr-mode off -- --flat --no-lobby --port="$PORT" --claude=/bin/false >"$OUT/godot.log" 2>&1 &
APP=$!
trap 'kill -- -$APP 2>/dev/null' EXIT
for _ in $(seq 60); do
	curl -s -o /dev/null "localhost:$PORT/mcp" -d '{"jsonrpc":"2.0","id":0,"method":"ping"}' && break
	sleep 0.5
done

PASS=0
FAIL=0
call() {
	curl -s "localhost:$PORT/mcp" -d "$(jq -nc --arg n "$1" --argjson a "$2" '{jsonrpc:"2.0",id:1,method:"tools/call",params:{name:$n,arguments:$a}}')"
}
check() {
	local res
	res=$(call "$2" "$3" | jq -c '.result | {isError, value: ([.content[] | select(.type=="text") | .text][0] | (try fromjson catch .)), images: [.content[] | select(.type=="image")] | length}')
	if echo "$res" | jq -e "$4" >/dev/null 2>&1; then
		PASS=$((PASS + 1))
		echo "ok   $1"
	else
		FAIL=$((FAIL + 1))
		echo "FAIL $1: ${res:0:400}"
	fi
}

TOOLS=$(curl -s "localhost:$PORT/mcp" -d '{"jsonrpc":"2.0","id":1,"method":"tools/list"}' | jq -c '[.result.tools[].name]')
if echo "$TOOLS" | jq -e 'index("passthrough") and index("ruler") and index("get_measurements") and index("build_room_part")' >/dev/null; then
	PASS=$((PASS + 1)); echo "ok   room tools are offered"
else
	FAIL=$((FAIL + 1)); echo "FAIL room tools missing: $TOOLS"
fi
check "passthrough status off VR" passthrough '{}' '.isError == false and .value.on == false and .value.available == false'
check "passthrough refuses off VR with a reason" passthrough '{"on":true}' '.isError == true and (.value.why_not | length) > 0'
check "mark needs points mode" ruler '{"mark":[0,0,0]}' '.isError == true'
check "ruler on" ruler '{"mode":"points"}' '.isError == false and .value.mode == "points"'
check "first point" ruler '{"mark":[-2,0,-3]}' '.value.first_point == [-2,0,-3]'
check "second point makes a measurement" ruler '{"mark":[2,0,-3]}' '.value.measurements == 1 and (.value | has("first_point") | not)'
call ruler '{"mark":[2,0,-3]}' >/dev/null
call ruler '{"mark":[2,0,1]}' >/dev/null
call ruler '{"mark":[1.2,0,-3]}' >/dev/null
call ruler '{"mark":[1.2,0.74,-3]}' >/dev/null
check "measurements have lengths" get_measurements '{}' \
	'.value.measurements | length == 3 and .[0].length == 4 and .[1].horizontal == 4 and .[2].vertical == 0.74'
check "label a measurement" edit_measurements '{"labels":{"3":"desk height"}}' '.isError == false and .value.changed[0].labelled == 3'
check "add a measurement" edit_measurements '{"add":{"a":[-2,0,-3],"b":[-2,0,1],"label":"left wall"}}' '.value.count == 4 and .value.changed[0].length == 4'
check "delete a measurement" edit_measurements '{"delete":[4]}' '.value.count == 3'
check "back wall on the measured line" build_room_part '{"kind":"wall","from":[-2,0,-3],"to":[2,0,-3],"height":2.4,"align":"left"}' \
	'.isError == false and .value.id == "wall_1" and .value.length == 4 and .value.center[2] < -3'
check "right wall" build_room_part '{"kind":"wall","name":"right_wall","from":[2,0,-3],"to":[2,0,1],"height":2.4,"style":"solid","color":"#c9b8a0"}' \
	'.isError == false and .value.id == "right_wall"'
check "floor from corners" build_room_part '{"kind":"floor","points":[[-2,0,-3],[2,0,-3],[2,0,1],[-2,0,1]]}' \
	'.isError == false and .value.area_m2 == 16'
check "desk block" build_room_part '{"kind":"box","name":"desk","center":[1.2,0.37,-2.6],"size":[1.4,0.74,0.7],"yaw_degrees":0,"style":"solid","color":"#8a6a4a"}' \
	'.isError == false and .value.top_y == 0.74'
check "duplicate name refused" build_room_part '{"kind":"box","name":"desk","center":[0,0,0],"size":[1,1,1]}' '.isError == true'
check "bad polygon refused" build_room_part '{"kind":"floor","points":[[0,0,0],[1,0,0]]}' '.isError == true'
check "room parts are objects" list_objects '{}' '[.value[].id] | (index("wall_1") != null and index("desk") != null and index("floor_1") != null)'
check "rays stop at the real wall" query_region '{"center":[0,1.2,-3],"radius":0.3}' '[.value.nodes[].id] | index("wall_1") != null'
check "hide room parts" set_room_style '{"style":"hidden","ids":["wall_1"]}' '.value.changed == ["wall_1"]'
check "show again" set_room_style '{"style":"ghost"}' '.value.changed | length == 4'
check "events log measurements" get_events '{"types":["measurement","room_part"]}' \
	'[.value.events[].type] | (index("measurement") != null and index("room_part") != null)'
check "hands mode" ruler '{"mode":"hands"}' '.value.mode == "hands"'
check "hands reading" get_measurements '{}' '.value.hands_now != null'
check "ruler off" ruler '{"mode":"off"}' '.value.mode == "off"'
if [ "$RENDER" = 1 ]; then
	call ruler '{"mode":"points"}' >/dev/null
	call ruler '{"mark":[-1.5,0.01,-1]}' >/dev/null
	call ruler '{"mark":[0.5,0.01,-1]}' >/dev/null
	check "screenshot of the room" capture_view '{"from":"custom","position":[0,1.6,1.5],"look_at":[0,0.6,-2]}' '.images == 1'
	call capture_view '{"from":"custom","position":[0,1.6,1.5],"look_at":[0,0.6,-2]}' | jq -r '.result.content[] | select(.type=="image") | .data' | base64 -d >"$OUT/room.jpg"
fi
F="${XDG_DATA_HOME:-$HOME/.local/share}/godot/app_userdata/Wordspace/worlds/default/measurements.json"
if [ -f "$F" ] && jq -e '.measurements | length >= 3' "$F" >/dev/null; then
	PASS=$((PASS + 1)); echo "ok   measurements saved to the world folder"
else
	FAIL=$((FAIL + 1)); echo "FAIL measurements.json missing"
fi
echo "$PASS passed, $FAIL failed"
[ "$FAIL" = 0 ]
