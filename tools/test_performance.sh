#!/usr/bin/env bash
# Test for the performance tools: profile_performance (frame stats, bottleneck, costly
# behaviors and objects, hints, fresh measurements), set_behavior_enabled and the
# get_performance summary. Builds a laggy world on purpose: a slow behavior, a leaking
# spawner, a million-triangle sphere, shadow-casting lights and a trimesh rigid body.
# Starts the app headless and flatscreen without Claude. Needs: godot 4.7, curl, jq.
#
#   tools/test_performance.sh [path/to/godot]
set -u
GODOT=${1:-godot}
OUT=${OUT:-/tmp/wordspace-perf}
PORT=7878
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
WORLD="$XDG_DATA_HOME/godot/app_userdata/Wordspace/worlds/default"
setsid "$GODOT" --headless --path game --xr-mode off -- --flat --no-lobby --fresh --claude=/bin/false >"$OUT/godot.log" 2>&1 &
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
		echo "FAIL $1: $(echo "$res" | head -c 3000)"
	fi
}

sleep 3
check "listed in tools" get_events '{"limit":1}' '.isError == false'
TOOLS=$(curl -s -m 10 -H "Content-Type: application/json" "localhost:$PORT/mcp" -d '{"jsonrpc":"2.0","id":1,"method":"tools/list"}')
if echo "$TOOLS" | jq -e '[.result.tools[].name] | index("profile_performance") and index("set_behavior_enabled")' >/dev/null; then
	PASS=$((PASS + 1)); echo "ok   tools/list has profile_performance and set_behavior_enabled"
else
	FAIL=$((FAIL + 1)); echo "FAIL tools/list"
fi
check "empty world profiles" profile_performance '{}' '.isError == false and .value.frames > 10 and .value.target_fps > 0 and (.value.frame.fps > 0) and (.value.bottleneck.kind | type == "string") and (.value.per_second | length >= 3) and (.value.behaviors | length == 0)'
check "get_performance has a summary" get_performance '{}' '.value.last_5_seconds.fps > 0 and (.value.last_5_seconds | has("p95_ms"))'

# Heavy geometry: a sphere of about a million triangles.
check "make a heavy sphere" create_node '{"node":{"type":"MeshInstance3D","name":"heavy_ball","position":[0,1,-3],"properties":{"mesh":{"type":"SphereMesh","radial_segments":1024,"rings":512}}}}' '.isError == false'
# Lights with shadows.
for i in 1 2 3; do
	check "shadow light $i" create_node "{\"node\":{\"type\":\"OmniLight3D\",\"name\":\"lamp_$i\",\"position\":[$i,2,-2],\"properties\":{\"shadow_enabled\":true}}}" '.isError == false'
done
# A rigid body with a trimesh collider.
check "trimesh rigid body" create_node '{"node":{"type":"RigidBody3D","name":"bad_body","position":[2,3,-3],"children":[{"type":"CollisionShape3D","name":"shape","properties":{"shape":{"type":"ConcavePolygonShape3D","data":[[0,0,0],[1,0,0],[0,1,0]]}}}]}}' '.isError == false'
check "a cube for behaviors" create_node '{"node":{"type":"MeshInstance3D","name":"slow_cube","position":[-1,1,-2],"properties":{"mesh":{"type":"BoxMesh"}}}}' '.isError == false'
check "a cube for the spawner" create_node '{"node":{"type":"MeshInstance3D","name":"leaky","position":[-2,1,-2],"properties":{"mesh":{"type":"BoxMesh"}}}}' '.isError == false'

mkdir -p "$WORLD/behaviors"
cat >"$WORLD/behaviors/slow.gd" <<'EOF'
extends Behavior

func _tick(delta):
	var t := Time.get_ticks_usec()
	while Time.get_ticks_usec() - t < 1500:
		pass
EOF
cat >"$WORLD/behaviors/leak.gd" <<'EOF'
extends Behavior

func _tick(delta):
	for i in 3:
		add_child(Node3D.new())
EOF
SLOW=$(call attach_behavior '{"object_id":"slow_cube","script":"behaviors/slow.gd"}' | jq -r '.result.content[0].text' | jq -r '.behavior_id // .id // empty')
LEAK=$(call attach_behavior '{"object_id":"leaky","script":"behaviors/leak.gd"}' | jq -r '.result.content[0].text' | jq -r '.behavior_id // .id // empty')
if [ -n "$SLOW" ] && [ -n "$LEAK" ]; then PASS=$((PASS + 1)); echo "ok   attached $SLOW and $LEAK"; else FAIL=$((FAIL + 1)); echo "FAIL attach ($SLOW, $LEAK)"; fi
sleep 3

R='.value'
check "slow behavior on top" profile_performance '{"seconds":2}' "$R.behaviors[0].behavior_id == \"$SLOW\" and $R.behaviors[0].avg_ms > 1.2 and $R.behaviors[0].max_ms >= $R.behaviors[0].avg_ms and $R.behaviors[0].object_id == \"slow_cube\""
check "behavior time counted per frame" profile_performance '{"seconds":2}' "$R.cpu_ms.behaviors_tick.avg > 1.2"
check "hint names the slow behavior" profile_performance '{"seconds":2}' "[$R.hints[] | select(test(\"$SLOW\"))] | length == 1"
check "node growth detected" profile_performance '{"seconds":2}' "$R.scene.nodes_change_per_second > 20 and ([$R.hints[] | select(test(\"node count grows\"))] | length == 1)"
check "heavy sphere ranked first" profile_performance '{"top":3}' "$R.objects[0].object_id == \"heavy_ball\" and $R.objects[0].triangles > 500000 and ($R.objects | length <= 3)"
check "heavy sphere hint" profile_performance '{}' "[$R.hints[] | select(test(\"heavy_ball has\"))] | length == 1"
check "shadow lights counted" profile_performance '{"top":30}' "$R.object_totals.shadow_lights == 3 and ([$R.hints[] | select(test(\"cast shadows\"))] | length == 1)"
check "trimesh on a rigid body" profile_performance '{"top":30}' "([$R.objects[] | select(.object_id == \"bad_body\") | .trimesh_colliders_on_moving_bodies] | .[0] == 1) and ([$R.hints[] | select(test(\"bad_body moves with a trimesh\"))] | length == 1)"
check "behavior cost on its object" profile_performance '{"top":30}' "[$R.objects[] | select(.object_id == \"slow_cube\") | .behavior_ms] | .[0] > 1.2"
check "memory and physics reported" profile_performance '{}' "$R.memory_mb.cpu > 0 and ($R.physics | has(\"active_bodies\")) and ($R.hitches | has(\"count\"))"

check "pause the slow behavior" set_behavior_enabled "{\"behavior_id\":\"$SLOW\",\"enabled\":false}" '.isError == false and .value.enabled == false'
check "pause the spawner" set_behavior_enabled "{\"behavior_id\":\"$LEAK\",\"enabled\":false}" '.isError == false and .value.enabled == false'
T0=$(date +%s.%N)
check "fresh measurement after pausing" profile_performance '{"seconds":1.5,"fresh":true}' "$R.fresh == true and $R.window_seconds == 1.5 and $R.cpu_ms.behaviors_tick.avg < 0.3 and ([$R.behaviors[] | select(.behavior_id == \"$SLOW\")][0] | .enabled == false and .ticks == 0) and $R.scene.nodes_change_per_second < 5 and $R.behaviors_paused_or_switched_off == 2"
T1=$(date +%s.%N)
if awk "BEGIN{exit !($T1 - $T0 >= 1.4)}"; then PASS=$((PASS + 1)); echo "ok   fresh waited"; else FAIL=$((FAIL + 1)); echo "FAIL fresh returned too early"; fi
check "resume" set_behavior_enabled "{\"behavior_id\":\"$SLOW\",\"enabled\":true}" '.value.enabled == true'
check "unknown behavior refused" set_behavior_enabled '{"behavior_id":"nope","enabled":false}' '.isError == true'
sleep 1.5
check "resumed behavior ticks again" profile_performance '{"seconds":1}' "[$R.behaviors[] | select(.behavior_id == \"$SLOW\")][0].ticks > 5"
check "bad arguments are clamped" profile_performance '{"seconds":999,"top":-5}' "$R.window_seconds == 30 and ($R.behaviors | length == 1)"
check "undo covers pausing" undo '{}' '.isError == false'

echo "$PASS passed, $FAIL failed. Log: $OUT/godot.log"
[ "$FAIL" = 0 ]
