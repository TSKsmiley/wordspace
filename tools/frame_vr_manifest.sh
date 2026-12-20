#!/usr/bin/env bash
# Registers Wordspace with SteamVR on the Steam Frame as a VR (scene) app.
# Steam's generated ~/.local/share/Steam/config/steamapps.vrmanifest leaves non-Steam shortcuts out
# (vrserver: "must specify binary_path for launch_type binary. Skipping"), so SteamVR doesn't know
# Wordspace is a VR app and Steam shows its window as a floating desktop-game panel. The app_key is
# the shortcut's Steam app id (steam.app.<appid>), the key SteamVR gives the process Steam starts.
# SteamVR's arm64 build only reads binary_path_linux_arm. Run on the headset (deploy_frame.sh does);
# undo with --remove.
#   tools/frame_vr_manifest.sh [--remove]   (on the headset: ~/wordspace/frame_vr_manifest.sh)
set -euo pipefail
DIR="$HOME/wordspace"
MANIFEST="$DIR/wordspace.vrmanifest"
CONF="$HOME/.config/openvr/config/appconfig.json"
VRCMD=/opt/steamvr/bin/linuxarm64/vrcmd
[ -f "$CONF" ] && [ ! -f "$CONF.before-wordspace" ] && cp -a "$CONF" "$CONF.before-wordspace"
if [ "${1:-}" = "--remove" ]; then
	python3 - "$CONF" "$MANIFEST" <<'P'
import json, sys
conf, manifest = sys.argv[1], sys.argv[2]
d = json.load(open(conf))
d["manifest_paths"] = [p for p in d.get("manifest_paths", []) if p != manifest]
json.dump(d, open(conf, "w"), indent=3)
P
	echo "Removed $MANIFEST from $CONF (takes effect when SteamVR restarts)"
	exit 0
fi
[ -f "$MANIFEST" ] || { echo "no $MANIFEST" >&2; exit 1; }
if pgrep -x vrserver >/dev/null; then
	"$VRCMD" --appmanifest "$MANIFEST" || true
fi
# Also list it in appconfig.json, so it is there at the next SteamVR start whether or not vrcmd could reach SteamVR.
python3 - "$CONF" "$MANIFEST" <<'P'
import json, os, sys
conf, manifest = sys.argv[1], sys.argv[2]
d = json.load(open(conf)) if os.path.exists(conf) else {}
paths = d.setdefault("manifest_paths", [])
if manifest not in paths:
	paths.append(manifest)
json.dump(d, open(conf, "w"), indent=3)
P
grep -q "$MANIFEST" "$CONF" && echo "Registered $MANIFEST with SteamVR"
