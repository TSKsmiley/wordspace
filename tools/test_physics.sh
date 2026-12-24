#!/usr/bin/env bash
# Test for the add_physics tool: bodies and fitted shapes, old colliders cleared,
# rigid bodies falling, scale moved off the body, errors for bad requests.
# Starts the app headless and flatscreen without Claude. Needs: godot 4.7, curl, jq.
#
#   tools/test_physics.sh [path/to/godot]
set -u
GODOT=${1:-godot}
OUT=${OUT:-/tmp/wordspace-physics}
PORT=${PORT:-7878}
cd "$(dirname "$0")/.."
mkdir -p "$OUT"
if [ ! -f game/.godot/extension_list.cfg ]; then
	timeout 120 "$GODOT" --headless --path game --import >/dev/null 2>&1
fi
if curl -s -o /dev/null "localhost:$PORT/mcp"; then
	echo "Port $PORT is already in use; close the running Wordspace first." >&2
	exit 1
fi
export XDG_DATA_HOME="$OUT/userdata"
rm -rf "$XDG_DATA_HOME"
setsid "$GODOT" --headless --path game --xr-mode off -- --flat --no-lobby --fresh --port="$PORT" --claude=/bin/false >"$OUT/godot.log" 2>&1 &
APP=$!
trap 'kill -- -$APP 2>/dev/null' EXIT

call() {
	curl -s -m 30 -H "Content-Type: application/json" "localhost:$PORT/mcp" -d "$(jq -nc --arg n "$1" --argjson a "$2" '{jsonrpc:"2.0",id:1,method:"tools/call",params:{name:$n,arguments:$a}}')"
}
for _ in $(seq 90); do
	call get_events '{"limit":1}' | jq -e '.result.isError == false' >/dev/null 2>&1 && break
	sleep 0.5
done

PASS=0
FAIL=0
check() { # NAME TOOL ARGS JQ-EXPR on {isError, value}
	local res
	res=$(call "$2" "$3" | jq -c '.result | {isError, value: ([.content[] | select(.type=="text") | .text][0] | (try fromjson catch .))}')
	if echo "$res" | jq -e "$4" >/dev/null 2>&1; then
		PASS=$((PASS + 1))
		echo "ok   $1"
	else
		FAIL=$((FAIL + 1))
		echo "FAIL $1: $res"
	fi
}
box() { # name x y z size(x,y,z)
	jq -nc --arg n "$1" --argjson p "[$2,$3,$4]" --argjson s "$5" '{type:"MeshInstance3D",name:$n,position:$p,properties:{mesh:{type:"BoxMesh",size:$s}}}'
}

# A table: a plain Node3D with a top and a leg.
check "make a table" create_node "{\"node\":{\"type\":\"Node3D\",\"name\":\"table\",\"position\":[0,0,-2],\"children\":[$(box top 0 0.75 0 '[1.2,0.05,0.8]'),$(box leg 0 0.37 0 '[0.1,0.74,0.1]')]}}" '.isError == false'
check "static box on the table" add_physics '{"path":"table"}' '.value.class == "StaticBody3D" and (.value.shapes | length == 1) and .value.shapes[0].shape == "box" and (.value.shapes[0].size[0] > 1.19 and .value.shapes[0].size[1] > 0.77)'
check "same id after becoming a body" inspect '{"path":"table"}' '.isError == false and (tostring | test("StaticBody3D"))'
check "parts: one hull per mesh" add_physics '{"path":"table","shape":"parts","detail":16}' '.value.class == "StaticBody3D" and (.value.shapes | length == 2) and all(.value.shapes[]; .shape == "convex" and .points <= 16) and .value.old_colliders_removed == 1'
check "exact refused for rigid" add_physics '{"path":"table","shape":"exact","body":"rigid"}' '.isError == true'
check "exact on static" add_physics '{"path":"table","shape":"exact"}' '.value.shapes[0].triangles == 24'
check "bad shape refused" add_physics '{"path":"table","shape":"blob"}' '.isError == true'
check "unknown object refused" add_physics '{"path":"nothing_here"}' '.isError == true'
check "none turns it back into a Node3D" add_physics '{"path":"table","body":"none"}' '.value.colliders_removed == 1'
check "  ...with its parts" inspect '{"path":"table"}' '(tostring | test("Node3D")) and (tostring | test("top"))'

# A ball: a lone mesh with an old create_node collider, made rigid.
check "make a ball with an old collider" create_node '{"node":{"type":"MeshInstance3D","name":"ball","position":[1,3,-2],"collision":"convex","properties":{"mesh":{"type":"SphereMesh","radius":0.2,"height":0.4}}}}' '.isError == false'
check "rigid sphere" add_physics '{"path":"ball","body":"rigid","shape":"sphere","mass":2,"bounce":0.5}' '.value.class == "RigidBody3D" and .value.old_colliders_removed == 1 and (.value.shapes[0].radius | . > 0.19 and . < 0.21)'
sleep 1.5
check "the ball fell" inspect '{"path":"ball","properties":["position","mass"]}' '[.. | numbers] as $n | (tostring | test("mass"))'
Y=$(call inspect '{"path":"ball","properties":["position"]}' | jq -r '.result.content[0].text' | jq -r '[.. | objects | select(has("position")) | .position][0][1] // empty')
if [ -n "$Y" ] && awk "BEGIN{exit !($Y < 2.5)}"; then PASS=$((PASS + 1)); echo "ok   the ball is lower than it started ($Y)"; else FAIL=$((FAIL + 1)); echo "FAIL the ball is lower than it started (y=$Y)"; fi

# A scaled crate: the body loses the scale, the parts keep their size.
check "make a scaled crate" create_node "{\"node\":{\"type\":\"Node3D\",\"name\":\"crate\",\"position\":[-1,0.5,-2],\"scale\":[2,2,2],\"children\":[$(box body 0 0 0 '[0.5,0.5,0.5]')]}}" '.size[0] > 0.99 or .value.size[0] > 0.99'
check "kinematic convex crate" add_physics '{"path":"crate","body":"kinematic","shape":"convex"}' '.value.class == "AnimatableBody3D" and .value.shapes[0].points == 8'
check "  ...body is unscaled" inspect '{"path":"crate","properties":["scale"]}' '.value.properties.scale == [1,1,1]'
check "  ...size kept" query_region '{"center":[-1,0.5,-2],"radius":0.3}' '[.value.nodes[] | select(.id == "crate") | .size[0]] | .[0] > 0.99'

echo "$PASS passed, $FAIL failed. Log: $OUT/godot.log"
[ "$FAIL" = 0 ]
