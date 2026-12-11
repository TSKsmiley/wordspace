#!/usr/bin/env bash
# Starts Wordspace on the Steam Frame. Steam's "non-Steam game" entry points here, so every
# deploy (which overwrites ~/wordspace) is picked up without re-adding the shortcut.
cd "$HOME/wordspace" || exit 1
mkdir -p logs
exec ./wordspace.arm64 "$@" >"logs/run-$(date +%Y%m%d-%H%M%S).log" 2>&1
