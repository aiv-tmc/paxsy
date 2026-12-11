# Shared Paxsy LLM skill source

This is the platform-neutral source used to build the GPT, Claude and Grok bundles. It includes the four canonical user documents: one complete language specification, standard-library reference, toolchain user manual, and code style guide, not merely a short prompt.

The skill's core rule is to generate only syntax and APIs supported by the supplied language reference and current implementation. It must label unverified or proposed features and never invent compiler options or library functions.
