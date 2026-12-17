#!/usr/bin/env bash
# Says whether the headset runs the latest build: reads ~/wordspace/VERSION on the Frame and
# compares its commit with this checkout's origin/master (fetched first).
# Usage: tools/frame_version.sh [ssh-host]   (default host: frame)
set -euo pipefail
cd "$(dirname "$0")/.."
HOST="${1:-frame}"
INFO="$(ssh "$HOST" 'cat ~/wordspace/VERSION 2>/dev/null' || true)"
if [ -z "$INFO" ]; then
  echo "No ~/wordspace/VERSION on $HOST: the build there predates version numbers (or none is installed)."
  exit 2
fi
VER="$(sed -n 's/^version=//p' <<<"$INFO")"
COMMIT="$(sed -n 's/^commit=//p' <<<"$INFO")"
BUILT="$(sed -n 's/^built=//p' <<<"$INFO")"
echo "Frame:  Wordspace $VER (built $BUILT)"

git fetch -q origin master 2>/dev/null || echo "(could not fetch origin; comparing with the last fetched master)"
LATEST="$(git rev-parse origin/master)"
echo "master: $(git describe --tags --match 'v*' --always origin/master) ($(git rev-parse --short=7 origin/master))"
if [ "$COMMIT" = "$LATEST" ]; then
  case "$VER" in *dirty*) echo "Up to date with master, but built with uncommitted changes."; exit 0;; esac
  echo "Up to date."
elif git cat-file -e "$COMMIT^{commit}" 2>/dev/null; then
  if git merge-base --is-ancestor "$COMMIT" "$LATEST"; then
    echo "Behind master by $(git rev-list --count "$COMMIT..$LATEST") commit(s). Update: tools/build_frame.sh && tools/deploy_frame.sh"
  else
    echo "Built from a commit that is not on master (a branch build)."
  fi
  exit 1
else
  echo "Built from commit $COMMIT, which this checkout does not know."
  exit 1
fi
