---
name: agent-worktrees
description: Run several agents on SlopCraft in parallel without them overwriting each other - one git worktree per agent with the untracked toolchains and game files linked in, a three-way merge of each agent's work back into the main tree, conflict resolution order, and safe removal. Use when coordinating more than one agent, when briefing a sub-agent, or when cleaning up worktrees.
---

# Parallel agents in worktrees

Two agents editing one tree overwrite each other's files and fight over `src/*.o`. Give each agent its own
worktree, let none of them commit, and merge their work into the main tree yourself.

## Limits

- **At most three agents at once**, and each runs one heavy job at a time. Builds and game runs from several agents
  add up; check free memory before starting another.
- **Scope each agent narrowly** and tell it which files other agents are editing. Two agents in the same file means
  a conflict you resolve by hand.
- **Agents cost tokens.** Do a small job yourself. Ask for targeted checks and a short report.

## Make

```sh
python .claude/skills/agent-worktrees/mkwt.py NAME [NAME ...]
```

Each worktree is created under `$SC_WT/NAME` (default: a directory named like the main tree with `-wt` appended,
beside it) on branch `agent/NAME`. The main tree's uncommitted work is included and committed there as the
baseline, tagged `agent-baseline-NAME`, so `git diff agent-baseline-NAME` in the worktree is exactly the agent's
work. The untracked directories a build needs (`assets/`, `libraries/`, `resources/`, everything under `tools/`,
`build/deps`) are linked from the main tree; small test inputs under `build/` are copied.

To continue unfinished work from an older worktree on top of the current tree: make a fresh worktree, then
`git diff agent-baseline-OLD > old.patch` in the old one and `git apply --3way old.patch` in the new one.

## Brief

A sub-agent knows only what its prompt says. Give it:

- its worktree path, and that it works only there: never in the main tree, never committing, never switching
  branches, never `git stash`;
- the goal in the user's own words, what already exists, and what "done" means as checkable items;
- `AGENTS.md` to read first (the rules are mandatory), and the skills that apply;
- which files other agents are working in;
- the testing limits that matter for the task (no window, no downloads, no d3d12 driver, scratch directories only);
- the checks to finish with (`make -j4` with no warnings, the suites that cover its change, `make envcheck`, the
  parity steps) and a line limit for the report, which must list what was not verified.

## Merge

```sh
python .claude/skills/agent-worktrees/mergewt.py NAME --dry             # what would happen
python .claude/skills/agent-worktrees/mergewt.py NAME --apply-deletes
```

A three-way merge per file between the baseline, the worktree and the main tree as it is now. Clean merges are
written. Conflicting files are written with markers (`<<<<<<< main` ... `>>>>>>> NAME`) and listed.

Then, in this order:

1. **Resolve every conflict.** `grep -rlE '^(<<<<<<<|>>>>>>>) ' src tests docs tools/gen java Makefile` must print
   nothing. Two agents each adding a function at the same place is a union: keep both, and check the braces
   between them. For conflicts in `docs/parity/*.md` and `tools/gen/parity_cite.json` see `parity-docs`.
2. **Read what the agent said it changed in behaviour** and decide whether you accept it. An agent's report is a
   claim, not a result.
3. **Regenerate and audit the parity citations** (`parity-docs`).
4. **Build and run the suites the merge touched**, in the main tree. Passing in the worktree does not mean passing
   after the merge.
5. After the last merge of a round, run the full verification (`build-verify`).

Merge agents one at a time. Nothing is committed by these scripts.

## Remove

```sh
python .claude/skills/agent-worktrees/rmwt.py NAME --dry
python .claude/skills/agent-worktrees/rmwt.py NAME
```

**Never delete a worktree with `rm -rf` or a file manager.** Its `assets`, `libraries`, `resources` and `tools`
entries are links into the main tree, and a recursive delete follows them into the player's game files and the
toolchains. `rmwt.py` removes the links first, checks that none is left, and only then removes the worktree, its
branch and its tag. Unmerged work in it is lost, so merge first.

## Shared scratch space

Agents that share a scratch directory prefix their files with their own name and never overwrite a file they did
not create. Long-lived helper scripts belong in the repository (a skill's directory), not in a temporary directory
that a cleanup can empty.
