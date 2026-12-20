#!/usr/bin/env bash
# Runs every headless test suite one after another (most share MCP port 7878) and prints a summary.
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

ALL=(script_check behaviors world_tools physics performance devlog room_tools lobby locomotion voice_menu images)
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
	room_tools) OUT="$OUT/room_tools" tools/test_room_tools.sh "$GODOT" ;;
	lobby) python3 tools/test_lobby.py --godot "$GODOT" --out "$OUT/lobby" ;;
	locomotion) python3 tools/test_locomotion.py --godot "$GODOT" ;;
	voice_menu) python3 tools/test_voice_menu.py --godot "$GODOT" ;;
	images) OUT="$OUT/images" tools/test_images.sh "$GODOT" ;;
	*) echo "unknown suite $1 (known: ${ALL[*]})"; return 1 ;;
	esac
}

# Earlier runs can leave Godot holding a port. The [x] keeps pkill from matching this shell.
stray() { pkill -f "[t]ools/test_" 2>/dev/null; pkill -f "[x]r-mode off" 2>/dev/null; sleep 2; pkill -9 -f "[x]r-mode off" 2>/dev/null; sleep 0.5; }

if [ ! -f game/.godot/extension_list.cfg ]; then
	timeout 180 "$GODOT" --headless --path game --import >/dev/null 2>&1
fi

declare -a RESULTS
FAILED=0
for s in "${SUITES[@]}"; do
	stray
	start=$(date +%s)
	echo "::group::$s"
	timeout 900 bash -c "$(declare -f run_suite); run_suite $s" >"$OUT/$s.log" 2>&1
	code=$?
	tail -n 40 "$OUT/$s.log"
	echo "::endgroup::"
	secs=$(( $(date +%s) - start ))
	if [ $code -eq 0 ]; then
		RESULTS+=("ok    $s (${secs}s)")
	else
		RESULTS+=("FAIL  $s (exit $code, ${secs}s): $(grep -m3 -E '^FAIL|FAIL ' "$OUT/$s.log" | tr '\n' ' ' | cut -c1-300)")
		FAILED=$((FAILED + 1))
	fi
done
stray

echo
echo "Test summary (logs in $OUT):"
printf '  %s\n' "${RESULTS[@]}"
if [ -n "${GITHUB_STEP_SUMMARY:-}" ]; then
	{ echo "### Test suites"; echo; printf -- '- `%s`\n' "${RESULTS[@]}"; } >>"$GITHUB_STEP_SUMMARY"
fi
[ $FAILED -eq 0 ]
