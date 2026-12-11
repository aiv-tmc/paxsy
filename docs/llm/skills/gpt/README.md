# Paxsy skill for GPT / ChatGPT

This is a portable assistant configuration and knowledge bundle. It contains platform-specific instructions plus the four canonical user documents: language specification, standard-library reference, toolchain user manual, and code style guide.

## Install / configure

1. Open the assistant's custom instructions or agent configuration.
2. Paste the contents of `GPT_INSTRUCTIONS.md` into its instruction/system-prompt field.
3. Upload the files under `knowledge/` as knowledge/reference documents. Keep all four canonical documents together.
4. Ask the assistant to use the Paxsy references before generating code.

Hosted GPT/Grok accounts do not expose a universal local `install.sh` API; this package cannot upload files or modify a hosted account automatically. The included installer only stages the bundle locally for convenient access.
