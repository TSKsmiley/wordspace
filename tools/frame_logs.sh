#!/usr/bin/env bash
# Fetches Wordspace's session logs from the Steam Frame and summarizes the newest ones:
# what was said, what Claude did and how long it took, perf (fps, frame times, GPU busy,
# temperatures, hitches and their causes), errors, warnings and crashes.
#
#   tools/frame_logs.sh [host] [-n N] [--no-timeline]   newest N sessions (default 1) from the Frame (default host: frame)
#   tools/frame_logs.sh --local FILE.jsonl [...]         summarize files already here
#   tools/frame_logs.sh [host] --dev-mode on|off         turn development mode on or off on the headset
#
# Logs are copied to logs-frame/ (git-ignored). Each file is one run; the raw JSON lines have more.
# The headset keeps its newest 30 runs in ~/.local/share/wordspace/logs/. Development mode is set
# by dev_mode = true in ~/.config/wordspace/settings.cfg there; without it only errors are logged.
set -euo pipefail
cd "$(dirname "$0")/.."
SUMMARY=(python3 -I tools/devlog_summary.py)

if [ "${1:-}" = "--local" ]; then
	shift
	exec "${SUMMARY[@]}" "$@"
fi

HOST=frame
if [ $# -gt 0 ] && [[ "$1" != -* ]]; then
	HOST=$1
	shift
fi
N=1
EXTRA=()
while [ $# -gt 0 ]; do
	case "$1" in
	-n) N=$2; shift ;;
	--no-timeline) EXTRA+=(--no-timeline) ;;
	--dev-mode)
		case "${2:-}" in
		on) VALUE=true ;;
		off) VALUE=false ;;
		*) echo "--dev-mode on|off" >&2; exit 2 ;;
		esac
		ssh "$HOST" "mkdir -p ~/.config/wordspace && f=~/.config/wordspace/settings.cfg && touch \$f && \
			grep -v '^[[:space:]]*dev_mode[[:space:]]*=' \$f > \$f.tmp || true; echo 'dev_mode = $VALUE' >> \$f.tmp && mv \$f.tmp \$f && cat \$f"
		echo "Development mode $2 on $HOST from the next start of Wordspace."
		exit 0 ;;
	*) echo "unknown option $1" >&2; exit 2 ;;
	esac
	shift
done

mkdir -p logs-frame
rsync -a "$HOST":.local/share/wordspace/logs/ logs-frame/
mapfile -t FILES < <(ls logs-frame/*.jsonl 2>/dev/null | sort | tail -n "$N")
if [ ${#FILES[@]} -eq 0 ]; then
	echo "No session logs on $HOST yet (Wordspace 0.3.0 or later writes them)." >&2
	exit 1
fi
"${SUMMARY[@]}" "${EXTRA[@]}" "${FILES[@]}"
