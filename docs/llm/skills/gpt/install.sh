#!/bin/sh
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
DEST="${1:-${HOME}/.local/share/paxsy-llm/gpt}"
mkdir -p "$DEST"
cp "$HERE/GPT_INSTRUCTIONS.md" "$DEST/"
rm -rf "$DEST/knowledge"
cp -R "$HERE/knowledge" "$DEST/knowledge"
printf 'Staged Paxsy skill for GPT / ChatGPT bundle at %s\n' "$DEST"
printf '%s\n' 'Paste the prompt into the assistant configuration and upload knowledge files manually.'
