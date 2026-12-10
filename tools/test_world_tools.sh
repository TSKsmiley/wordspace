#!/usr/bin/env bash
# Smoke test for the scene-awareness and world-editing MCP tools.
# Starts the app flatscreen without Claude, calls the tools over MCP, checks the
# answers and saves screenshots. Needs: godot 4.7, curl, jq; xvfb-run for real
# screenshots on a machine without a display (otherwise runs --headless and
# only checks that capture_view fails cleanly).
#
#   tools/test_world_tools.sh [path/to/godot]    # screenshots land in $OUT (default /tmp/wordspace-test)
set -u
GODOT=${1:-godot}
OUT=${OUT:-/tmp/wordspace-test}
PORT=7878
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
# A stand-in for the model library (Poly Haven's API shape), serving Khronos' BoxTextured
# sample with its texture in a sub-folder, the way library models come.
MOCK_PORT=8765
MOCK=""
if [ "${SKIP_NET:-0}" != 1 ] && command -v python3 >/dev/null; then
	M="$OUT/library-mock"
	rm -rf "$M" && mkdir -p "$M/files" "$M/dl/textures"
	K=https://raw.githubusercontent.com/KhronosGroup/glTF-Sample-Assets/main/Models/BoxTextured/glTF
	if curl -sf "$K/BoxTextured.gltf" | sed 's#"CesiumLogoFlat.png"#"textures/CesiumLogoFlat.png"#' >"$M/dl/test_crate_1k.gltf" &&
		curl -sf -o "$M/dl/BoxTextured0.bin" "$K/BoxTextured0.bin" &&
		curl -sf -o "$M/dl/textures/CesiumLogoFlat.png" "$K/CesiumLogoFlat.png"; then
		U="http://127.0.0.1:$MOCK_PORT/dl"
		cat >"$M/assets" <<JSON
{"test_crate": {"name": "Wooden Crate", "categories": ["props", "containers"], "tags": ["box", "crate", "wood", "storage"], "download_count": 500},
 "armchair_01": {"name": "Armchair 01", "categories": ["furniture", "seating"], "tags": ["chair", "sofa"], "download_count": 900}}
JSON
		cat >"$M/files/test_crate" <<JSON
{"gltf": {"1k": {"gltf": {"url": "$U/test_crate_1k.gltf", "size": 1, "md5": "x",
  "include": {"BoxTextured0.bin": {"url": "$U/BoxTextured0.bin", "size": 1, "md5": "x"},
              "textures/CesiumLogoFlat.png": {"url": "$U/textures/CesiumLogoFlat.png", "size": 1, "md5": "x"},
              "../escape.png": {"url": "$U/textures/CesiumLogoFlat.png", "size": 1, "md5": "x"}}}}}}
JSON
		(cd "$M" && setsid python3 -m http.server "$MOCK_PORT" --bind 127.0.0.1 --protocol HTTP/1.1 >"$OUT/mock.log" 2>&1) &
		MOCK=$!
		export WORDSPACE_LIBRARY_API="http://127.0.0.1:$MOCK_PORT"
		rm -rf "${XDG_DATA_HOME:-$HOME/.local/share}/godot/app_userdata/Wordspace/worlds/default/models/library/test_crate"
	fi
fi

if curl -s -o /dev/null "localhost:$PORT/mcp"; then
	echo "Port $PORT is already in use; close the running Wordspace first." >&2
	exit 1
fi
setsid "${RUN[@]}" --path game --xr-mode off -- --flat --claude=/bin/false --say="put a lamp there" >"$OUT/godot.log" 2>&1 &
APP=$!
trap 'kill -- -$APP 2>/dev/null; [ -n "$MOCK" ] && kill -- -$MOCK 2>/dev/null' EXIT

for _ in $(seq 60); do
	curl -s -o /dev/null "localhost:$PORT/mcp" -d '{"jsonrpc":"2.0","id":0,"method":"ping"}' && break
	sleep 0.5
done

PASS=0
FAIL=0
# call TOOL JSON -> prints the first text content (or the image description)
call() {
	curl -s "localhost:$PORT/mcp" -d "$(jq -nc --arg n "$1" --argjson a "$2" '{jsonrpc:"2.0",id:1,method:"tools/call",params:{name:$n,arguments:$a}}')"
}
# check NAME TOOL ARGS JQ-EXPR: passes when the expression is true on {isError, value}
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
shot() {
	call capture_view "$2" | jq -r '.result.content[] | select(.type=="image") | .data' | base64 -d >"$OUT/$1.jpg"
}

check "tree lists the rig and Objects" get_scene_tree '{"max_depth":2}' \
	'.isError == false and ([.value.tree.children[].name] | index("Objects") != null) and ([.. | .tags? // empty | .[]] | index("user_head") != null)'
check "create a lamp with nested parts" create_node '{"node":{"type":"Node3D","name":"lamp","position":[0,0,-2],"children":[
	{"type":"MeshInstance3D","name":"pole","position":[0,0.75,0],"properties":{"mesh":{"type":"CylinderMesh","top_radius":0.03,"bottom_radius":0.05,"height":1.5},"material_override":{"type":"StandardMaterial3D","albedo_color":"#333333","metallic":0.8}},"collision":"convex"},
	{"type":"MeshInstance3D","name":"shade","position":[0,1.55,0],"properties":{"mesh":{"type":"SphereMesh","radius":0.2,"height":0.3},"material_override":{"type":"StandardMaterial3D","albedo_color":"#ffd27f","emission_enabled":true,"emission":"#ffb347"}},"collision":"convex"},
	{"type":"OmniLight3D","position":[0,1.5,0],"properties":{"light_color":"#ffcc88","omni_range":4,"light_energy":2}}]}}' \
	'.isError == false and .value.id == "lamp" and .value.nodes_created == 4'
check "inspect shows sub-resources" inspect '{"path":"lamp/shade"}' \
	'.value.properties.mesh.type == "SphereMesh" and .value.properties.material_override.albedo_color == "#ffd27f" and .value.object_id == "lamp"'
check "set a sub-resource property" set_properties '{"path":"lamp/shade","properties":{"material_override:albedo_color":"red","scale":1.5}}' \
	'.isError == false and .value.now["material_override:albedo_color"] == "#ff0000"'
check "custom ArrayMesh geometry + shader" create_node '{"node":{"type":"MeshInstance3D","name":"wedge","position":[-1.2,0,-2.5],"properties":{
	"mesh":{"type":"ArrayMesh","surfaces":[{"vertices":[[0,0,0],[1,0,0],[0,0,-1],[0,1,0]],"indices":[0,2,1, 0,1,3, 0,3,2, 1,2,3]}]},
	"material_override":{"type":"ShaderMaterial","shader":{"type":"Shader","code":"shader_type spatial; void fragment(){ ALBEDO = vec3(0.2, 0.6, 1.0) * (0.6 + 0.4 * sin(TIME)); }"}}},"collision":"convex"}}' \
	'.isError == false and .value.size[1] > 0.9'
check "query_region finds the lamp, nearest first" query_region '{"center":[0,1,-2],"radius":1}' \
	'.value.nodes[0].id == "lamp"'
check "box query finds the wedge" query_region '{"min":[-2,0,-4],"max":[-0.5,2,-1]}' \
	'[.value.nodes[].id] | index("wedge") != null'
check "class info" get_class_info '{"class":"GPUParticles3D","filter":"amount"}' \
	'.value.can_create == true and ([.value.properties[].name] | index("amount") != null)'
check "import inline OBJ" import_model "$(jq -n '{obj_text:"v -0.5 0 -0.5\nv 0.5 0 -0.5\nv 0.5 0 0.5\nv -0.5 0 0.5\nv 0 1 0\nf 1 2 3 4\nf 1 5 2\nf 2 5 3\nf 3 5 4\nf 4 5 1\n", name:"pyramid", position:[1.2,0,-2.5], fit_size:0.8}')" \
	'.isError == false and .value.size[1] > 0.79 and .value.bounds.min[1] > -0.01'
if [ "${SKIP_NET:-0}" != 1 ]; then
	check "import a GLB from a URL" import_model '{"url":"https://raw.githubusercontent.com/KhronosGroup/glTF-Sample-Assets/main/Models/Duck/glTF-Binary/Duck.glb","name":"duck","position":[0.6,0,-1.4],"fit_size":0.4,"rotation_degrees":[0,-60,0]}' \
		'.isError == false and .value.meshes >= 1 and .value.saved_as == "models/Duck.glb"'
	check "reuse the download by path" import_model '{"path":"models/Duck.glb","name":"duck2","position":[-0.6,0,-1.4],"fit_size":0.25}' \
		'.isError == false and .value.id == "duck2"'
fi
if [ -n "$MOCK" ]; then
	check "search the model library" search_models '{"query":"wooden crates"}' \
		'.isError == false and .value.results[0].library_id == "test_crate"'
	check "search ranks by tags too" search_models '{"query":"chair"}' '.value.results[0].library_id == "armchair_01"'
	check "import a library model with its texture folder" import_model '{"library_id":"test_crate","name":"crate","position":[-0.9,0,-1.3]}' \
		'.isError == false and .value.id == "crate" and .value.credit != null and .value.size[1] > 0.9'
	check "library model is cached on disk" import_model '{"library_id":"test_crate","name":"crate2","position":[-2,0,-2],"fit_size":0.5}' \
		'.isError == false and .value.size[1] < 0.51'
	check "unknown library model fails cleanly" import_model '{"library_id":"no_such_thing"}' '.isError == true'
fi
check "refuses scripts through properties" set_properties '{"path":"lamp","properties":{"script":"res://x.gd"}}' '.isError == true'
check "refuses network nodes" create_node '{"node":{"type":"HTTPRequest"}}' '.isError == true'
check "refuses deleting the user's head" delete_node '{"path":"XROrigin3D/XRCamera3D"}' '.isError == true'
check "reparent" reparent_node '{"path":"pyramid","new_parent":"lamp"}' '.isError == false and .value.path == "Objects/lamp/pyramid"'
check "list_objects copes with new objects" list_objects '{}' '.isError == false and ([.value[].id] | index("lamp") != null)'
sleep 1.5 # let gaze dwell on the lamp shade
check "event log has the speech and the look" get_events '{}' \
	'([.value.events[].type] | index("speech") != null) and ([.value.events[] | select(.type=="look") | .object] | index("lamp") != null)'
if [ "$RENDER" = 1 ]; then
	check "screenshot from the user's eyes" capture_view '{}' '.isError == false and .images == 1'
	shot user '{}'
	shot user_hud '{"include_hud":true}'
	shot overview '{"from":"custom","position":[2.5,2.2,0.5],"look_at":[0,0.7,-2]}'
else
	check "screenshot fails cleanly without rendering" capture_view '{}' '.isError == true'
fi
check "delete" delete_node '{"path":"wedge"}' '.isError == false'

echo "$PASS passed, $FAIL failed. Log and screenshots: $OUT"
[ "$FAIL" = 0 ]
