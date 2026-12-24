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
		cat >"$M/assets_models" <<JSON
{"test_crate": {"name": "Wooden Crate", "categories": ["props", "containers"], "tags": ["box", "crate", "wood", "storage"], "download_count": 500},
 "armchair_01": {"name": "Armchair 01", "categories": ["furniture", "seating"], "tags": ["chair", "sofa"], "download_count": 900}}
JSON
		cat >"$M/files/test_crate" <<JSON
{"gltf": {"1k": {"gltf": {"url": "$U/test_crate_1k.gltf", "size": 1, "md5": "x",
  "include": {"BoxTextured0.bin": {"url": "$U/BoxTextured0.bin", "size": 1, "md5": "x"},
              "textures/CesiumLogoFlat.png": {"url": "$U/textures/CesiumLogoFlat.png", "size": 1, "md5": "x"},
              "../escape.png": {"url": "$U/textures/CesiumLogoFlat.png", "size": 1, "md5": "x"}}}}}}
JSON
		# A sky (tiny flat Radiance .hdr) and a ground texture (maps named like Poly Haven's).
		python3 -c 'import sys; w,h=4,2; sys.stdout.buffer.write(b"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y %d +X %d\n" % (h, w) + bytes([200,160,120,128]) * (w*h))' >"$M/dl/test_sunset_2k.hdr"
		cp "$M/dl/textures/CesiumLogoFlat.png" "$M/dl/textures/grass_diff_1k.png"
		cp "$M/dl/textures/CesiumLogoFlat.png" "$M/dl/textures/grass_nor_gl_1k.png"
		cp "$M/dl/textures/CesiumLogoFlat.png" "$M/dl/textures/grass_arm_1k.png"
		echo '{"test_sunset": {"name": "Sunset Beach", "categories": ["outdoor", "sunrise-sunset"], "tags": ["sunset", "beach", "sea"]}}' >"$M/assets_hdris"
		echo '{"leafy_grass": {"name": "Leafy Grass", "categories": ["terrain"], "tags": ["grass", "leaves", "autumn"], "download_count": 90000},
 "test_grass": {"name": "Grass Meadow", "categories": ["terrain", "natural"], "tags": ["grass", "lawn", "green"], "download_count": 100}}' >"$M/assets_textures"
		cat >"$M/files/test_sunset" <<JSON
{"hdri": {"1k": {"hdr": {"url": "$U/missing.hdr"}}, "2k": {"hdr": {"url": "$U/test_sunset_2k.hdr", "size": 1, "md5": "x"}}}}
JSON
		cat >"$M/files/test_grass" <<JSON
{"gltf": {"1k": {"gltf": {"url": "$U/grass.gltf", "include": {
  "textures/grass_diff_1k.png": {"url": "$U/textures/grass_diff_1k.png"},
  "textures/grass_nor_gl_1k.png": {"url": "$U/textures/grass_nor_gl_1k.png"},
  "textures/grass_arm_1k.png": {"url": "$U/textures/grass_arm_1k.png"},
  "grass.bin": {"url": "$U/missing.bin"}}}}}}
JSON
		cat >"$OUT/mock_server.py" <<'PY'
import http.server, os, sys
class H(http.server.SimpleHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def translate_path(self, path):
        if path.startswith("/assets?type="):  # one catalog per asset type
            path = "/assets_" + path.split("=", 1)[1]
        return super().translate_path(path)
http.server.ThreadingHTTPServer(("127.0.0.1", int(sys.argv[1])), H).serve_forever()
PY
		pkill -f "mock_server.py $MOCK_PORT" 2>/dev/null
		(cd "$M" && setsid python3 "$OUT/mock_server.py" "$MOCK_PORT" >"$OUT/mock.log" 2>&1) &
		MOCK=$!
		export WORDSPACE_LIBRARY_API="http://127.0.0.1:$MOCK_PORT"
		rm -rf "${XDG_DATA_HOME:-$HOME/.local/share}/godot/app_userdata/Wordspace/worlds/default/models/library/test_crate"
	fi
fi

if curl -s -o /dev/null "localhost:$PORT/mcp"; then
	echo "Port $PORT is already in use; close the running Wordspace first." >&2
	exit 1
fi
# Own user data folder, so saves and the autosave of earlier runs don't leak in.
export XDG_DATA_HOME="$OUT/userdata"
rm -rf "$XDG_DATA_HOME"
WORLD="$XDG_DATA_HOME/godot/app_userdata/Wordspace/worlds/default"
APP=""
start_app() { # extra app args
	setsid "${RUN[@]}" --path game --xr-mode off -- --flat --no-lobby --port="$PORT" --claude=/bin/false "$@" >>"$OUT/godot.log" 2>&1 &
	APP=$!
	# Ready when a tool call gets through the main thread (first frames can be slow
	# while shaders compile into an empty cache).
	for _ in $(seq 90); do
		curl -s -m 15 "localhost:$PORT/mcp" -d '{"jsonrpc":"2.0","id":0,"method":"tools/call","params":{"name":"get_events","arguments":{"limit":1}}}' |
			jq -e '.result.isError == false' >/dev/null 2>&1 && return
		sleep 0.5
	done
}
stop_app() { # asks Godot to quit (it autosaves on the way out), waits for it
	# Signal Godot itself, not the xvfb-run wrapper (that would take the display away mid-save).
	local exe pid
	exe=$(readlink -f "$(command -v "$GODOT")")
	for pid in $(pgrep -f -- "--path game --xr-mode off.*--port=$PORT( |\$)"); do
		[ "$(readlink -f /proc/"$pid"/exe 2>/dev/null)" = "$exe" ] && kill -TERM "$pid"
	done
	for _ in $(seq 60); do
		kill -0 "$APP" 2>/dev/null || break
		sleep 0.25
	done
	kill -- -"$APP" 2>/dev/null
	for pid in $(pgrep -f -- "--path game --xr-mode off.*--port=$PORT( |\$)"); do kill -9 "$pid" 2>/dev/null; done
	sleep 0.5
}
trap 'kill -- -$APP 2>/dev/null; [ -n "$MOCK" ] && kill -- -$MOCK 2>/dev/null' EXIT
: >"$OUT/godot.log"
start_app --say="put a lamp there"

PASS=0
FAIL=0
# call TOOL JSON -> prints the first text content (or the image description)
call() {
	curl -s -H "Content-Type: application/json" "localhost:$PORT/mcp" -d "$(jq -nc --arg n "$1" --argjson a "$2" '{jsonrpc:"2.0",id:1,method:"tools/call",params:{name:$n,arguments:$a}}')"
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

# --- ground and lighting ---------------------------------------------------
check "evening: warm low sun" set_environment '{"time_of_day":17.5}' \
	'.isError == false and .value.sun.elevation < 15 and (.value.sun.color | test("^#ff"))'
check "sunset keeps the ground lit" set_environment '{"time_of_day":18}' '.isError == false and .value.ambient.energy >= 0.6'
check "sunset sun still bright enough" inspect '{"path":"Sun","properties":["light_energy"]}' '.value.properties.light_energy >= 0.35'
check "low sun: ground fill light tops the ground up" set_environment '{"sun":{"elevation":8,"energy":0.7}}' '.isError == false'
check "ground fill is on" inspect '{"path":"WorldEnvironment/GroundFill","properties":["light_energy","visible"]}' '.value.properties.light_energy > 0.3'
check "distant ground turns into the sky (overlay pass on the ring)" inspect '{"path":"floor/Horizon"}' 'tostring | test("next_pass")'
check "floor runs on to the horizon" inspect '{"path":"floor/Horizon"}' '.isError == false and .value.world_bounds.size[0] >= 1000'
check "night: dark sky" set_environment '{"time_of_day":23}' '.isError == false and .value.ambient.energy < 0.3'
check "noon with fog, sun and floor tweaks" set_environment '{"time_of_day":12,"fog":{"density":0.02,"color":"#c0d0e0"},"sun":{"azimuth":90,"elevation":40,"color":"#fff0d0"},"floor":{"color":"#406030","size":60}}' \
	'.isError == false and .value.fog.enabled == true and .value.sun.azimuth == 90 and .value.sun.elevation == 40 and .value.floor.size == 60 and .value.floor.color == "#406030"'
check "fog off" set_environment '{"fog":{"enabled":false}}' '.value.fog.enabled == false'
check "gradient sky colours" set_environment '{"sky":{"top_color":"#102040","horizon_color":"#ff9050"}}' '.value.sky.top_color == "#102040"'
if [ -n "$MOCK" ]; then
	check "search skies" search_models '{"query":"sunset","kind":"sky"}' '.value.results[0].library_id == "test_sunset" and (.value.use_with | test("sky"))'
	check "photographic sky from the library" set_environment '{"sky":{"library_id":"test_sunset","rotation_degrees":45}}' \
		'.isError == false and .value.sky.type == "PanoramaSkyMaterial" and .value.sky.library_id == "test_sunset" and .value.credit != null'
	check "search ground textures" search_models '{"query":"grass","kind":"ground"}' '.value.results[0].library_id == "test_grass"'
	check "grass floor from the library" set_environment '{"floor":{"library_id":"test_grass","tile_metres":3}}' \
		'.isError == false and .value.floor.library_id == "test_grass"'
	check "ground texture uses the ARM map for roughness and occlusion" inspect '{"path":"floor/MeshInstance3D"}' 'tostring | test("roughness_texture_channel[^,]*1")'
	check "sky and floor downloads in one call" set_environment '{"sky":{"library_id":"test_sunset","resolution":"4k"},"floor":{"library_id":"test_grass","resolution":"2k"}}' \
		'.isError == false and .value.sky.library_id == "test_sunset" and .value.floor.library_id == "test_grass"'
	check "back to a gradient sky" set_environment '{"sky":{"top_color":"#2050a0","horizon_color":"#a0c0e0"}}' '.value.sky.type == "ProceduralSkyMaterial"'
fi

# --- world notes (Claude's memory of the world) -------------------------------
check "no notes in a fresh world" world_notes '{}' '.isError == false and .value.notes == ""'
check "add a note" world_notes '{"text":"- lamp: reading lamp the user wanted by the sofa"}' '.isError == false'
check "append another note" world_notes '{"text":"- user calls this room the den"}' '.value.notes | test("lamp.*\\n.*den")'
check "notes too long are refused" world_notes "{\"text\":\"$(printf 'x%.0s' $(seq 9000))\",\"mode\":\"replace\"}" '.isError == true'

# --- save and load ----------------------------------------------------------
mkdir -p "$WORLD/behaviors"
printf 'extends Behavior\nfunc _tick(delta):\n\ttarget.rotate_y(delta * params.get("speed", 1.0))\n' >"$WORLD/behaviors/spin.gd"
check "attach a behavior to save" attach_behavior '{"object_id":"lamp","script":"behaviors/spin.gd","params":{"speed":2.5}}' '.isError == false'
check "sun change is part of the world" set_properties '{"path":"Sun","properties":{"light_color":"#ff8844"}}' '.isError == false'
check "mark the lamp grabbable" set_properties '{"path":"lamp","properties":{"metadata/grabbable":true}}' '.isError == false'
check "save the world by name" save_world '{"name":"Living Room"}' '.isError == false and .value.behaviors == 1'
check "save again without a name uses the current one" save_world '{}' '.isError == false and .value.name == "Living Room"'
check "new world saves the current one into its own slot first" new_world '{}' '.isError == false and (.value.saved_previous_as // .value.previous_world) == "Living Room" and .value.name == "World 1"'
check "after new_world: no objects" list_objects '{}' '.value | length == 0'
check "after new_world: no notes" world_notes '{}' '.value.notes == ""'
check "after new_world: default sun colour" inspect '{"path":"Sun","properties":["light_color"]}' '.value.properties.light_color == "#ffffff" and .value.global_transform.euler_degrees[0] == -50'
check "list worlds" list_worlds '{}' '([.value.worlds[].name] | index("Living Room") != null)'
call spawn_cube '{"position":[0,0.15,-1]}' >/dev/null
check "loading saves World 1 into its own slot" load_world '{"name":"living room"}' '.isError == false and .value.saved_previous_as == "World 1"'
check "World 1 kept its cube" list_worlds '{}' '[.value.worlds[] | select(.name == "World 1") | .objects] == [1]'
check "a new world called like a saved one gets a number" new_world '{"name":"Living Room"}' '.value.name == "Living Room 2"'
check "World 1 is saved under its own name" list_worlds '{}' '([.value.worlds[].name] | index("World 1") != null)'
check "load by a loose name" load_world '{"name":"living room"}' '.isError == false and .value.behaviors_attached == 1 and .value.loaded == "Living Room"'
check "loaded world brings its notes back" world_notes '{}' '.value.notes | test("den")'
check "loaded lamp is still grabbable" inspect '{"path":"lamp"}' '.value.meta.grabbable == true'
check "loaded objects are back" list_objects '{}' '[.value[].id] | (index("lamp") != null and index("pyramid") == null)'
[ "${SKIP_NET:-0}" != 1 ] && check "loaded model kept its mesh" inspect '{"path":"duck"}' '.isError == false and .value.world_bounds != null'
check "loaded floor" set_environment '{}' '.value.floor.size == 60'
check "loaded sun colour" inspect '{"path":"Sun","properties":["light_color"]}' '.value.properties.light_color == "#ff8844"'
check "loaded behavior runs with its params" list_behaviors '{}' '[.value.behaviors[]? // .value[]? | tostring] | join(" ") | test("2.5")'
check "unknown world fails cleanly" load_world '{"name":"kitchen"}' '.isError == true'
call delete_node '{"path":"crate"}' >/dev/null
stop_app
check_file() { if [ -f "$1" ]; then PASS=$((PASS + 1)); echo "ok   $2"; else FAIL=$((FAIL + 1)); echo "FAIL $2"; fi; }
check_file "$XDG_DATA_HOME/godot/app_userdata/Wordspace/saves/living-room/objects.scn" "autosaved into the world's own slot on exit"
if [ -d "$XDG_DATA_HOME/godot/app_userdata/Wordspace/saves/_autosave" ]; then FAIL=$((FAIL + 1)); echo "FAIL no single _autosave slot any more"; else PASS=$((PASS + 1)); echo "ok   no single _autosave slot any more"; fi
check_file "$XDG_DATA_HOME/godot/app_userdata/Wordspace/saves/living-room/CLAUDE.md" "notes saved as CLAUDE.md"
start_app
sleep 1
check "restored the last session on launch" list_worlds '{}' '.value.current_world == "Living Room"'
check "restored objects, minus the one deleted before quitting" list_objects '{}' '[.value[].id] | (index("lamp") != null and index("crate") == null)'
check "restored notes" world_notes '{}' '.value.notes | test("reading lamp")'
check "an environment-only change after a restore" set_environment '{"sky":{"top_color":"#123456"}}' '.isError == false'
check "restored behaviors" list_behaviors '{}' '[.. | strings] | index("behaviors/spin.gd") != null'
stop_app
start_app
check "environment-only change was saved on quit" set_environment '{}' '.value.sky.top_color == "#123456"'
stop_app
start_app --fresh
check "--fresh starts empty" list_objects '{}' '.value | length == 0'
stop_app
if jq -e '.objects > 0' "$XDG_DATA_HOME/godot/app_userdata/Wordspace/saves/living-room/meta.json" >/dev/null; then
	PASS=$((PASS + 1)); echo "ok   quitting an untouched --fresh world keeps the last session"
else
	FAIL=$((FAIL + 1)); echo "FAIL quitting an untouched --fresh world keeps the last session"
fi

stop_app
echo "$PASS passed, $FAIL failed. Log and screenshots: $OUT"
[ "$FAIL" = 0 ]
