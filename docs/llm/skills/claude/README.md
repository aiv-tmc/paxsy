# Paxsy skill for Claude

This package follows the Claude Skills directory convention. Install the `paxsy-language/` directory into a project `.claude/skills/` folder or your user-level Claude skills directory. The skill contains its own `SKILL.md` and complete references.

## Install

```sh
./install.sh          # project-local .claude/skills
./install.sh --global # ~/.claude/skills
```

Then ask Claude to use the `paxsy-language` skill. The skill is self-contained and includes the four canonical user documents.
