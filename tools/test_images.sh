#!/usr/bin/env bash
# Tests for pictures in the world (src/world_images.cpp, src/image_loader.cpp): import_image from a
# URL (local server), a file and SVG text; add_image panels and sprites; apply_image on materials,
# Sprite3D and Decal; "images/x.png" as a resource value; sky.image; a behavior that load()s a picture;
# and that all of it comes back after save, quit and relaunch.
#
#   tools/test_images.sh [path/to/godot]    # screenshots land in $OUT (default /tmp/wordspace-images)
set -u
GODOT=${1:-godot}
OUT=${OUT:-/tmp/wordspace-images}
PORT=${PORT:-7878}
SRV_PORT=8766
cd "$(dirname "$0")/.."
mkdir -p "$OUT"

if [ ! -f game/.godot/extension_list.cfg ]; then
	timeout 120 "$GODOT" --headless --path game --import >/dev/null 2>&1
fi
if [ -n "${DISPLAY:-}" ]; then
	RUN=("$GODOT")
elif command -v xvfb-run >/dev/null; then
	RUN=(xvfb-run -a -s "-screen 0 1280x720x24" "$GODOT" --rendering-driver opengl3)
else
	RUN=("$GODOT" --headless)
fi
if curl -s -o /dev/null "localhost:$PORT/mcp"; then
	echo "Port $PORT is already in use; close the running Wordspace first." >&2
	exit 1
fi

# Test pictures, made here so the test needs no internet: a 64x32 PNG with a gradient, a JPG,
# a PNG with transparent corners, and a web page pretending to be a picture.
PICS="$OUT/pics"
rm -rf "$PICS" && mkdir -p "$PICS"
python3 - "$PICS" <<'PY'
import struct, sys, zlib
d = sys.argv[1]
def png(path, w, h, px):  # px(x, y) -> (r, g, b, a)
    raw = b"".join(b"\0" + b"".join(bytes(px(x, y)) for x in range(w)) for y in range(h))
    def chunk(t, data): return struct.pack(">I", len(data)) + t + data + struct.pack(">I", zlib.crc32(t + data))
    open(path, "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))
png(f"{d}/sunset poster.png", 64, 32, lambda x, y: (255, 4 * x, 8 * y, 255))
png(f"{d}/brick.png", 32, 32, lambda x, y: (160, 60, 40, 255) if (y % 8 and (x + (y // 8) * 4) % 16) else (200, 200, 200, 255))
png(f"{d}/badge.png", 32, 32, lambda x, y: (40, 120, 255, 255 if (x - 16) ** 2 + (y - 16) ** 2 < 200 else 0))
png(f"{d}/sky.png", 128, 64, lambda x, y: (40 + y, 80 + y, 255, 255))
open(f"{d}/page.html", "w").write("<!DOCTYPE html><html><body><img src='cat.jpg'></body></html>")
PY
# A JPG too, when ImageMagick or ffmpeg is around to make one.
if command -v convert >/dev/null; then convert "$PICS/brick.png" "$PICS/brick.jpg"
elif command -v ffmpeg >/dev/null; then ffmpeg -loglevel error -y -i "$PICS/brick.png" "$PICS/brick.jpg"; fi
pkill -f "[h]ttp.server $SRV_PORT" 2>/dev/null
(cd "$PICS" && setsid python3 -m http.server "$SRV_PORT" --bind 127.0.0.1 >"$OUT/server.log" 2>&1) &
SRV=$!
U="http://127.0.0.1:$SRV_PORT"

export XDG_DATA_HOME="$OUT/userdata"
rm -rf "$XDG_DATA_HOME"
WORLD="$XDG_DATA_HOME/godot/app_userdata/Wordspace/worlds/default"
APP=""
start_app() {
	setsid "${RUN[@]}" --path game --xr-mode off -- --flat --no-lobby --port="$PORT" --claude=/bin/false "$@" >>"$OUT/godot.log" 2>&1 &
	APP=$!
	for _ in $(seq 90); do
		curl -s -m 15 "localhost:$PORT/mcp" -d '{"jsonrpc":"2.0","id":0,"method":"tools/call","params":{"name":"get_events","arguments":{"limit":1}}}' |
			jq -e '.result.isError == false' >/dev/null 2>&1 && return
		sleep 0.5
	done
}
stop_app() {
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
trap 'kill -- -$APP 2>/dev/null; kill -- -$SRV 2>/dev/null' EXIT
: >"$OUT/godot.log"

PASS=0
FAIL=0
call() {
	curl -s -H "Content-Type: application/json" "localhost:$PORT/mcp" -d "$(jq -nc --arg n "$1" --argjson a "$2" '{jsonrpc:"2.0",id:1,method:"tools/call",params:{name:$n,arguments:$a}}')"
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
ok() { PASS=$((PASS + 1)); echo "ok   $1"; }
bad() { FAIL=$((FAIL + 1)); echo "FAIL $1"; }
shot() {
	call capture_view "$2" | jq -r '.result.content[] | select(.type=="image") | .data' | base64 -d >"$OUT/$1.jpg"
}

start_app
check "tools are listed" list_images '{}' '.isError == false and .value.images == []'
check "import from a URL" import_image "{\"url\":\"$U/sunset%20poster.png\"}" \
	'.isError == false and .value.image == "images/sunset_poster.png" and .value.width == 64 and .value.height == 32 and .value.has_alpha == false'
check "same picture again is stored once" import_image "{\"url\":\"$U/sunset%20poster.png\"}" '.value.image == "images/sunset_poster.png" and .value.already_there == true'
check "import a file on disk under a name" import_image "{\"path\":\"$PICS/brick.png\",\"name\":\"Brick Wall\"}" '.isError == false and .value.image == "images/brick_wall.png"'
check "another picture under a taken name gets a new name" import_image "{\"path\":\"$PICS/badge.png\",\"name\":\"brick wall\"}" '.value.image == "images/brick_wall_2.png" and .value.has_alpha == true'
call import_image "{\"path\":\"$PICS/badge.png\",\"name\":\"badge\"}" >/dev/null
call import_image "{\"path\":\"$PICS/sky.png\",\"name\":\"sky\"}" >/dev/null
if [ -f "$PICS/brick.jpg" ]; then
	check "import a JPG" import_image "{\"url\":\"$U/brick.jpg\"}" '.isError == false and .value.format == "jpg" and .value.width == 32'
fi
check "SVG Claude writes" import_image '{"svg_text":"<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"100\" height=\"50\"><rect width=\"100\" height=\"50\" fill=\"#2a6\"/><text x=\"10\" y=\"35\" font-size=\"30\">EXIT</text></svg>","name":"exit sign","svg_size":512}' \
	'.isError == false and .value.image == "images/exit_sign.svg" and .value.width == 512 and .value.height == 256'
check "a web page is refused with a hint" import_image "{\"url\":\"$U/page.html\"}" '.isError == true and (.value | test("web page"))'
check "a missing URL fails cleanly" import_image "{\"url\":\"$U/nope.png\"}" '.isError == true'
check "a missing file fails cleanly" import_image '{"path":"/nonexistent/cat.png"}' '.isError == true'
check "base64 data URL" import_image "$(jq -nc --arg d "data:image/png;base64,$(base64 -w0 "$PICS/badge.png")" '{url:$d,name:"badge"}')" '.value.already_there == true'
check "list_images" list_images '{}' '[.value.images[].image] | (index("images/sunset_poster.png") != null and index("images/exit_sign.svg") != null)'

check "hang a poster" add_image '{"image":"images/sunset_poster.png","position":[0,1.4,-2],"width":1.6,"name":"poster"}' \
	'.isError == false and .value.id == "poster" and .value.size == [1.6, 0.8]'
check "the poster faces the user and can be pointed at" inspect '{"path":"poster"}' '.isError == false and .value.children[0].class == "StaticBody3D"'
check "the poster uses the picture by path" inspect '{"path":"poster","properties":["mesh"],"depth":3}' 'tostring | test("user://worlds/default/images/sunset_poster.png")'
check "billboard sprite with transparency" add_image '{"image":"badge.png","position":[1.2,1.5,-2],"height":0.3,"billboard":true,"unshaded":true,"name":"marker"}' '.isError == false and .value.size == [0.3, 0.3]'
check "unknown picture fails" add_image '{"image":"images/nope.png"}' '.isError == true'
check "path outside the world folder is refused" add_image '{"image":"../../secret.png"}' '.isError == true'

check "a box to texture" create_node '{"node":{"type":"MeshInstance3D","name":"crate","position":[-1.2,0.5,-2],"properties":{"mesh":{"type":"BoxMesh"},"material_override":{"type":"StandardMaterial3D","albedo_color":"#ff0000"}}}}' '.isError == false'
check "albedo on the box" apply_image '{"path":"crate","image":"images/brick_wall.png","tile":[2,2]}' '.isError == false and .value.materials == 1'
check "normal map adds to the same material" apply_image '{"path":"crate","image":"images/brick_wall.png","map":"normal","strength":0.5}' '.isError == false'
check "box material has both maps, white albedo" inspect '{"path":"crate","properties":["material_override"],"depth":2}' \
	'(tostring | test("albedo_texture")) and (tostring | test("normal_texture")) and (tostring | test("#ff0000") | not)'
check "real-size texture on any shape (triplanar)" apply_image '{"path":"crate","image":"images/brick_wall.png","tile_metres":0.5}' '.isError == false'
check "unknown map refused" apply_image '{"path":"crate","image":"images/brick_wall.png","map":"glitter"}' '.isError == true'
check "picture on the floor" apply_image '{"path":"floor","image":"images/brick_wall.png","tile":[30,30]}' '.isError == false and .value.meshes >= 1'
check "Decal with a picture" create_node '{"node":{"type":"Decal","name":"graffiti","position":[0,0,-1],"properties":{"size":[1,0.5,1]}}}' '.isError == false'
check "apply_image on a Decal" apply_image '{"path":"graffiti","image":"images/exit_sign.svg"}' '.isError == false and (.value.applied | test("Decal"))'
check "images/x.png works as a resource value" create_node '{"node":{"type":"Sprite3D","name":"icon","position":[0,2,-2],"properties":{"texture":"images/badge.png","pixel_size":0.01}}}' '.isError == false'
check "the Sprite3D got the picture" inspect '{"path":"icon","properties":["texture"]}' 'tostring | test("images/badge.png")'
check "picture as the sky" set_environment '{"sky":{"image":"images/sky.png"}}' '.isError == false and .value.sky.image == "images/sky.png" and .value.sky.type == "PanoramaSkyMaterial"'

mkdir -p "$WORLD/behaviors"
cat >"$WORLD/behaviors/slideshow.gd" <<'GD'
extends Behavior
var pics = [load("user://worlds/default/images/sunset_poster.png"), load("user://worlds/default/images/brick_wall.png")]
func _ready():
	target.mesh.material.albedo_texture = pics[1]
	log_event("slideshow", {"size": pics[1].get_width()})
GD
check "a behavior load()s a picture" attach_behavior '{"object_id":"poster","script":"behaviors/slideshow.gd"}' '.isError == false'
sleep 0.5
check "the behavior saw the picture" get_events '{"types":["slideshow"]}' '[.value.events[].size] | index(32) != null'
call apply_image '{"path":"poster","image":"images/sunset_poster.png"}' >/dev/null
call detach_behavior '{"object_id":"poster"}' >/dev/null
shot pictures '{"from":"custom","position":[0,1.6,1],"look_at":[0,1.2,-2]}'
if [ -s "$OUT/pictures.jpg" ]; then ok "screenshot of the pictures"; else bad "screenshot of the pictures"; fi
check "save the world" save_world '{"name":"Gallery"}' '.isError == false'
stop_app
SIZE=$(stat -c %s "$XDG_DATA_HOME/godot/app_userdata/Wordspace/saves/gallery/objects.scn" 2>/dev/null || echo 0)
if [ "$SIZE" -gt 0 ] && [ "$SIZE" -lt 200000 ]; then ok "the save refers to the pictures instead of copying them ($SIZE bytes)"; else bad "save size $SIZE"; fi

start_app
check "poster is back with its picture" inspect '{"path":"poster","properties":["mesh"],"depth":3}' 'tostring | test("sunset_poster.png")'
check "crate keeps both maps" inspect '{"path":"crate","properties":["material_override"],"depth":2}' '(tostring | test("albedo_texture")) and (tostring | test("normal_texture"))'
check "sprite keeps its picture" inspect '{"path":"icon","properties":["texture"]}' 'tostring | test("images/badge.png")'
check "sky picture is back" set_environment '{}' '.value.sky.image == "images/sky.png"'
shot pictures_after_restart '{"from":"custom","position":[0,1.6,1],"look_at":[0,1.2,-2]}'
stop_app

echo "$PASS passed, $FAIL failed. Log and screenshots: $OUT"
[ "$FAIL" = 0 ]
