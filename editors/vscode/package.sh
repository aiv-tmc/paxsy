#!/usr/bin/env sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
if ! command -v vsce >/dev/null 2>&1; then
    echo "vsce is required. Install it with: npm install -g @vscode/vsce" >&2
    exit 1
fi
cd "$ROOT"
vsce package
