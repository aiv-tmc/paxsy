# Paxsy for LLMs

This section provides a grounded workflow and installable knowledge/skill bundles for AI coding assistants. The full language specification is bundled with each platform package so the model can write Paxsy without relying on generic language assumptions.

- [LLM Integration Guide](LLMIntegrationGuide.md) — authoritative workflow and prompt requirements.
- [GPT skill package](skills/gpt/README.md) — custom GPT / ChatGPT knowledge and instruction bundle.
- [Claude skill package](skills/claude/README.md) — Claude Skills-compatible `SKILL.md` bundle.
- [Grok skill package](skills/grok/README.md) — Grok custom-agent instructions and knowledge bundle.
- [Shared skill source](skills/shared/README.md) — platform-neutral rules used by all three.
- [Recovery architecture](RecoveryArchitecture.md) — optional technical context for the source-recovery subsystem.

Each package includes the four canonical user documents and an optional compiler-recovery architecture reference: language specification, standard-library reference, toolchain user manual, and code style guide. Platform upload/import steps differ; a local installer cannot modify a hosted assistant account automatically.
