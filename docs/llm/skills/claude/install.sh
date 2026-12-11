#!/bin/sh
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
if [ "${1:-}" = "--global" ]; then DEST="${HOME}/.claude/skills"; elif [ -n "${1:-}" ]; then echo "usage: $0 [--global]" >&2; exit 2; else DEST="${PWD}/.claude/skills"; fi
mkdir -p "$DEST"
rm -rf "$DEST/paxsy-language"
cp -R "$HERE/paxsy-language" "$DEST/paxsy-language"
printf 'Installed Paxsy skill to %s\n' "$DEST/paxsy-language"
