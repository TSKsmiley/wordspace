#!/usr/bin/env bash
# Runs every headless test suite and prints a summary. JOBS=6 runs up to six at once, each on its own
# MCP port; the suites that measure frame times (performance, devlog) always run alone, afterwards.
# Used by CI (.github/workflows/ci.yml) and by threads before merging to master.
# Needs a built extension in game/bin/ (cmake --build build), godot, curl, jq, python3; xvfb-run
# for the suites that take screenshots.
#
#   tools/run_tests.sh [path/to/godot] [suite ...]     # e.g. tools/run_tests.sh godot behaviors physics
#
# Each suite's output goes to $OUT/<suite>.log (default /tmp/wordspace-tests). Exit code 1 if any failed.
set -u
GODOT=${1:-${GODOT:-godot}}
shift || true
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
export OUT=${OUT:-/tmp/wordspace-tests}
mkdir -p "$OUT"
cd "$ROOT"
export GODOT

# Never open test windows on the desktop of whoever is using this computer (SHOW_WINDOWS=1 does).
# xvfb-run gives each suite an invisible screen; without it, one gamescope with no output serves them
# all; without either the suites run --headless and skip their screenshots.
if [ -z "${SHOW_WINDOWS:-}" ] && [ -z "${IN_HIDDEN_SCREEN:-}" ]; then
	unset DISPLAY WAYLAND_DISPLAY
	if ! command -v xvfb-run >/dev/null && command -v gamescope >/dev/null; then
		export IN_HIDDEN_SCREEN=1
		rm -f "$OUT/exit_code"
		ulimit -c 0 # gamescope crashes on its way out, after the tests are done
		gamescope --backend headless -W 1280 -H 720 -- bash -c '"$@"; echo $? >"$OUT/exit_code"' _ "$ROOT/tools/run_tests.sh" "$GODOT" "$@" 2>"$OUT/gamescope.log"
		exit "$(cat "$OUT/exit_code" 2>/dev/null || echo 1)" # gamescope's own exit code says nothing about the tests
	fi
fi
# A Wayland window would open on the real desktop, so only the X screen counts in there.
[ -n "${IN_HIDDEN_SCREEN:-}" ] && unset WAYLAND_DISPLAY

ALL=(script_check behaviors world_tools physics performance devlog room_tools lobby locomotion voice_menu cancel images)
SUITES=("$@")
[ ${#SUITES[@]} -eq 0 ] && SUITES=("${ALL[@]}")

run_suite() {
	case "$1" in
	script_check)
		if [ -x build/script_check_test ]; then build/script_check_test
		else echo "build/script_check_test missing (configure with -DWORDSPACE_TESTS=ON)"; return 1; fi ;;
	behaviors) python3 tools/test_behaviors.py --godot "$GODOT" ;;
	world_tools) OUT="$OUT/world_tools" tools/test_world_tools.sh "$GODOT" ;;
	physics) OUT="$OUT/physics" tools/test_physics.sh "$GODOT" ;;
	performance) OUT="$OUT/performance" tools/test_performance.sh "$GODOT" ;;
	devlog) OUT="$OUT/devlog" tools/test_devlog.sh "$GODOT" ;;
	room_tools) rm -rf "$OUT/room_tools/userdata"; XDG_DATA_HOME="$OUT/room_tools/userdata" OUT="$OUT/room_tools" tools/test_room_tools.sh "$GODOT" ;;
	lobby) python3 tools/test_lobby.py --godot "$GODOT" --out "$OUT/lobby" ;;
	locomotion) python3 tools/test_locomotion.py --godot "$GODOT" ;;
	voice_menu) python3 tools/test_voice_menu.py --godot "$GODOT" ;;
	cancel) python3 tools/test_cancel.py --godot "$GODOT" ;;
	images) OUT="$OUT/images" tools/test_images.sh "$GODOT" ;;
	*) echo "unknown suite $1 (known: ${ALL[*]})"; return 1 ;;
	esac
}

# Earlier runs can leave Godot holding a port. The [x] keeps pkill from matching this shell.
stray() { pkill -f "[t]ools/test_" 2>/dev/null; pkill -f "[x]r-mode off" 2>/dev/null; sleep 2; pkill -9 -f "[x]r-mode off" 2>/dev/null; sleep 0.5; }

if [ ! -f game/.godot/extension_list.cfg ]; then
	timeout 180 "$GODOT" --headless --path game --import >/dev/null 2>&1
fi

run_one() { # suite, port: writes $OUT/<suite>.log and $OUT/<suite>.result (exit code, seconds)
	local start code
	start=$(date +%s)
	PORT=$2 timeout 900 bash -c "$(declare -f run_suite); run_suite $1" >"$OUT/$1.log" 2>&1
	code=$?
	echo "$code $(( $(date +%s) - start ))" >"$OUT/$1.result"
}

TOGETHER=() ALONE=()
for s in "${SUITES[@]}"; do
	rm -f "$OUT/$s.result"
	case "$s" in performance | devlog) ALONE+=("$s") ;; *) TOGETHER+=("$s") ;; esac
done
stray
port=7878
for s in "${TOGETHER[@]}"; do
	while [ "$(jobs -rp | wc -l)" -ge "${JOBS:-1}" ]; do wait -n; done
	run_one "$s" $port &
	port=$((port + 1))
	sleep 0.3
done
wait
stray
for s in "${ALONE[@]}"; do run_one "$s" 7878; stray; done

declare -a RESULTS
FAILED=0
for s in "${SUITES[@]}"; do
	echo "::group::$s"
	tail -n 40 "$OUT/$s.log"
	echo "::endgroup::"
	read -r code secs <"$OUT/$s.result"
	if [ "$code" -eq 0 ]; then
		RESULTS+=("ok    $s (${secs}s)")
	else
		RESULTS+=("FAIL  $s (exit $code, ${secs}s): $(grep -m3 -E '^FAIL|FAIL ' "$OUT/$s.log" | tr '\n' ' ' | cut -c1-300)")
		FAILED=$((FAILED + 1))
	fi
done

echo
echo "Test summary (logs in $OUT):"
printf '  %s\n' "${RESULTS[@]}"
if [ -n "${GITHUB_STEP_SUMMARY:-}" ]; then
	{ echo "### Test suites"; echo; printf -- '- `%s`\n' "${RESULTS[@]}"; } >>"$GITHUB_STEP_SUMMARY"
fi
[ $FAILED -eq 0 ]
