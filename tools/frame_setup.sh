#!/usr/bin/env bash
# One-time setup ON THE STEAM FRAME (run over ssh: ssh frame 'bash -s' < tools/frame_setup.sh).
# Installs, all inside your home folder (SteamOS keeps / read-only; no sudo):
#  - Claude Code (native arm64 build)
#  - piper for the spoken replies, in ~/.local/share/wordspace-piper/venv
# and checks for the Claude login token.
set -euo pipefail

if command -v claude >/dev/null || [ -x "$HOME/.local/bin/claude" ]; then
  echo "Claude Code already installed: $("$HOME/.local/bin/claude" --version 2>/dev/null || claude --version)"
else
  echo "Installing Claude Code"
  curl -fsSL https://claude.ai/install.sh | bash
fi

PIPER_HOME="$HOME/.local/share/wordspace-piper"
if [ ! -x "$PIPER_HOME/venv/bin/piper" ]; then
  echo "Installing piper"
  mkdir -p "$PIPER_HOME"
  python3 -m venv "$PIPER_HOME/venv"
  "$PIPER_HOME/venv/bin/pip" install --quiet piper-tts
fi

ENV_FILE="$HOME/.config/wordspace/claude.env"
if [ ! -f "$ENV_FILE" ]; then
  cat <<MSG
No Claude login on the headset yet. On your PC run:
  claude setup-token
and put the token it prints on the headset:
  mkdir -p ~/.config/wordspace && echo 'CLAUDE_CODE_OAUTH_TOKEN=<token>' > $ENV_FILE && chmod 600 $ENV_FILE
(This uses your Claude subscription, not an API key.)
MSG
else
  chmod 600 "$ENV_FILE"
  grep -q '^CLAUDE_CODE_OAUTH_TOKEN=' "$ENV_FILE" && echo "Claude login token found, reusing it." || echo "Warning: $ENV_FILE has no CLAUDE_CODE_OAUTH_TOKEN line."
fi
echo "Setup done."
