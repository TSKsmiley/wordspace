#!/usr/bin/env bash
# Fails if the extension exports C++ standard library symbols. godot-cpp links libstdc++
# statically; exported, those symbols replace the system's for every library in the process,
# and SteamVR's vrclient.so crashed in xrCreateInstance (fixed by -Wl,--exclude-libs,ALL).
#   tools/check_exports.sh game/bin/libwordspace*.so
set -u
bad=0
PAT='^_ZN?K?St|^_ZTI|^_ZTS|^__cxa_|^__gxx_|^_Zn[wa]|^_Zd[la]|^_ZSt'
for so in "$@"; do
	# Strong (T/D/B/R) definitions only: weak template instances (W/V) of our own code are fine.
	syms() { nm -D --defined-only "$so" | awk '$2 ~ /^[TDBRtdbr]$/ {print $3}' | grep -E "$PAT"; }
	n=$(syms | wc -l)
	echo "$so: $n exported libstdc++ symbols"
	if [ "$n" -gt 0 ]; then
		syms | head -5
		bad=1
	fi
done
exit $bad
