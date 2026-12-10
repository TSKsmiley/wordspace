#!/usr/bin/env bash
# Downloads the whisper speech model into game/models/ (not committed to git).
# Usage: tools/download_model.sh [base.en|small.en|tiny.en]
set -euo pipefail
MODEL="${1:-base.en}"
DIR="$(cd "$(dirname "$0")/.." && pwd)/game/models"
mkdir -p "$DIR"
URL="https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-${MODEL}.bin"
echo "Downloading ggml-${MODEL}.bin to $DIR"
curl -L --fail -o "$DIR/ggml-${MODEL}.bin" "$URL"
