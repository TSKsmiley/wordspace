#!/usr/bin/env bash
# Starts Wordspace on the Steam Frame. Steam's "non-Steam game" entry points here, so every
# deploy (which overwrites ~/wordspace) is picked up without re-adding the shortcut.
cd "$HOME/wordspace" || exit 1
mkdir -p logs
# Console output of the last 10 runs (the session logs in ~/.local/share/wordspace/logs/ have more).
ls -1t logs/run-*.log 2>/dev/null | tail -n +10 | xargs -r rm -f
exec ./wordspace.arm64 "$@" >"logs/run-$(date +%Y%m%d-%H%M%S).log" 2>&1
