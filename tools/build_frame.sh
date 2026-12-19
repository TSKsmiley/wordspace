#!/usr/bin/env bash
# Builds Wordspace for the Steam Frame (Linux arm64) on the PC:
#  1. cross-compiles the C++ extension (release, speech on the CPU)
#  2. exports the game with the matching Godot export template
# Output: build-frame/ (wordspace.arm64, wordspace.pck, the .so, VERSION). Then tools/deploy_frame.sh.
# Needs: aarch64-linux-gnu-gcc (pacman: aarch64-linux-gnu-gcc), godot on PATH.
set -euo pipefail
cd "$(dirname "$0")/.."
GODOT="${GODOT:-godot}"
JOBS="${JOBS:-4}"   # never a bare -j: an unbounded build once ran the PC out of memory

# Export templates must match the editor's exact version (e.g. 4.7.2.stable).
VER="$("$GODOT" --version | sed -E 's/^([0-9]+\.[0-9]+(\.[0-9]+)?\.[a-z]+[0-9]*).*/\1/')"
TPL="$HOME/.local/share/godot/export_templates/$VER"
if [ ! -f "$TPL/linux_release.arm64" ]; then
  TAG="$(echo "$VER" | sed -E 's/\.([a-z]+[0-9]*)$/-\1/')"   # 4.7.2.stable -> 4.7.2-stable
  echo "Downloading Godot $TAG export templates (about 1.2 GB, kept only the Linux ones)"
  TMP="$(mktemp -d)"
  curl -L --fail -o "$TMP/t.tpz" "https://github.com/godotengine/godot/releases/download/$TAG/Godot_v${TAG}_export_templates.tpz"
  mkdir -p "$TPL"
  unzip -o -j -q "$TMP/t.tpz" templates/linux_release.arm64 templates/linux_debug.arm64 templates/version.txt -d "$TPL"
  rm -rf "$TMP"
fi

RUN=()
command -v systemd-run >/dev/null && RUN=(systemd-run --user --scope -p MemoryMax=16G --quiet)
cmake -S . -B build-arm64-release -DCMAKE_TOOLCHAIN_FILE=cmake/aarch64-linux-gnu.cmake \
  -DGODOTCPP_TARGET=template_release -DCMAKE_BUILD_TYPE=Release -DWORDSPACE_GPU_SPEECH=OFF
"${RUN[@]}" nice cmake --build build-arm64-release -j"$JOBS"

mkdir -p build-frame
"$GODOT" --headless --path game --import >/dev/null 2>&1 || true
"$GODOT" --headless --path game --export-release "Steam Frame (Linux arm64)" ../build-frame/wordspace.arm64
# VERSION goes to ~/wordspace/VERSION on the headset; tools/frame_version.sh compares it with git.
cp build-arm64-release/VERSION build-frame/VERSION
echo "Built build-frame/ ($(sed -n 's/^version=//p' build-frame/VERSION)). Next: tools/deploy_frame.sh"
