# Paxsy LLM Skill Packages

Three platform-targeted bundles are provided. Every bundle includes all four canonical user documents: one complete language specification, the standard-library reference, the toolchain user manual, and the code style guide so that an assistant can write code from the actual Paxsy rules instead of a short summary.

- [GPT / ChatGPT](gpt/README.md) — custom GPT instructions plus knowledge files.
- [Claude](claude/README.md) — Claude Skills-compatible directory with `SKILL.md` and references.
- [Grok](grok/README.md) — custom agent/system instructions plus knowledge files.
- [Shared source](shared/README.md) — platform-neutral skill rules.

The GPT and Grok bundles require manual upload/paste into hosted assistant settings; local scripts cannot modify hosted accounts. Claude's package can be installed into a supported local skills directory.
