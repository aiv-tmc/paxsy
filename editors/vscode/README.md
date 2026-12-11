# Paxsy for Visual Studio Code

This directory contains the VS Code extension source. `package.json` defines extension metadata; `extension.js` contains activation logic; `.vscodeignore` controls packaged files.

Package the extension with `./package.sh` after installing `@vscode/vsce`. The extension is editor support, not the Paxsy compiler; install the `paxsy` executable separately and ensure it is on `PATH` for any compiler-backed features.
