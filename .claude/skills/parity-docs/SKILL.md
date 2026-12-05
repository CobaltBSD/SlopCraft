---
name: parity-docs
description: Keep the parity reports in docs/parity honest after code moves or coverage changes - regenerate the file:line citations, audit them for citations that drifted onto unrelated code, pin the ones that drift, and maintain the list of reviewed false positives. Use after any edit to src/ that adds or removes lines, after merging branches, and when writing or changing a parity entry.
---

# Parity reports and their citations

`docs/parity/<domain>.md` lists every vanilla class of a domain under Exact, Simplified or Missing, each with a
`file:line` citation into this tree and one line of prose (`docs/parity/README.md` has the format). The manual's
coverage tables are generated from these files, so the structure must stay exactly as it is.

The citations are line numbers, and line numbers move. Three tools keep them right.

## 1. Regenerate: `tools/gen/parity_cite.py`

```sh
python tools/gen/parity_cite.py            # rewrite the numbers and the sidecar tools/gen/parity_cite.json
python tools/gen/parity_cite.py --check    # must print "0 would change" and "0 unresolved"
```

It rewrites only the numbers. Each citation is tied to an anchor (the enclosing function or table, an offset and
the line's text) kept in the sidecar, and the anchor is looked up in the current tree. Its header comment explains
the resolution order.

**Resolve every merge conflict in the reports and in the sidecar before running it.** For a conflict in the
sidecar take either side whole; the next run rebuilds it. For a conflict in a report where the two sides differ
only in the numbers, take either side. Where the prose differs, merge the prose by hand.

`docs/parity/modding.md` and `docs/parity/README.md` are skipped by the script: move their citations by hand.

## 2. Audit: `cite_check.py`

"0 unresolved" means every citation landed somewhere, not that it landed in the right place. After a large move the
fallbacks ("by approximate position") can put a citation on unrelated code, and `--check` then reports that wrong
answer as stable. So audit:

```sh
PYTHONIOENCODING=utf-8 python .claude/skills/parity-docs/cite_check.py .            # must end "0 suspicious"
PYTHONIOENCODING=utf-8 python .claude/skills/parity-docs/cite_check.py . --suggest  # with candidate targets
```

It compares the words of each entry (class name, method names, quoted strings) with the code at the cited line and
around it, and prints a `SUS` block for each citation where nothing matches: the entry key, the prose around the
citation, the cited line, and the enclosing item. Open each one and decide:

- **The citation is wrong** (it sits on a closing brace, or in a function that has nothing to do with the entry).
  Find the function the entry describes and pin the citation to it (step 3).
- **The citation is right** and the checker simply found no shared word. Add it to `cite_fp.txt` (step 4).
- **A reviewed entry moved.** The citation is the same one that was reviewed before, on the same function, at a new
  line. Renumber the entry (step 4).

Never clear a `SUS` without reading the cited code.

## 3. Pin a citation: `cite_pin.py`

Editing the number in the report is not enough: the next `parity_cite.py` run re-applies the stale anchor from the
sidecar and moves it back. Change both together:

```sh
python .claude/skills/parity-docs/cite_pin.py 'rendering.md|151|`net.minecraft.client.renderer.culling.ClippingHelper`|src/render_chunks.c|2823|section_in_frustum'
```

The fields are: report, line number in the report, the entry key exactly as the `SUS` block prints it, the cited
path, the number written now, and the C function to point at. It rewrites the number to that function's definition
line and replaces the sidecar key with a `func` anchor. Then run `parity_cite.py` and `--check` again.

## 4. Reviewed false positives: `cite_fp.txt`

One line per reviewed citation: `report|key|path|line`, a tab, and the reason it is right. `cite_check.py` skips
them and counts them. The line number is part of the key, so a reviewed entry is flagged again whenever its target
moves. After a regeneration:

```sh
python .claude/skills/parity-docs/fp_renumber.py
```

moves each reviewed entry whose citation was re-flagged at a new line, and prints every move. **Check the moves**: a
move is only right if the citation still points into the function the reason names. The usual sign of a wrong one is
a shift that differs from the other shifts in the same file. When a flagged citation has no reviewed entry it prints
`NO ENTRY`, and that one needs step 2.

## 5. The manual's tables

`python tools/gen/parity_to_tex.py` (or `make docs`) regenerates `docs/manual/ch/gen-*.tex` from the reports. Those
files are not kept in git.

## Order after a merge or a big edit

1. Resolve conflicts in `docs/parity/*.md` and `tools/gen/parity_cite.json`.
2. `parity_cite.py`, then `--check`.
3. `fp_renumber.py`; check its moves.
4. `cite_check.py`; open what is left, pin or record each.
5. Repeat 2 to 4 until `--check` says 0 would change and `cite_check.py` says 0 suspicious.

## Writing an entry

- Cite the function that does the work, at its definition line, not a call site or a table row far from it.
- Exact means the same behaviour in every case that can be observed, including the order of random-number calls.
  If a case differs, the entry is Simplified and says which case.
- Never write hardware names, user names or paths into a report. A measurement names the machine generically.
- "Verified by" names real tests: a suite in `tests/`, a script in `tests/scripts/`, or a described comparison
  against the real client.
