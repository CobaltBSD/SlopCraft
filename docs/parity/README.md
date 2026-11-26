# Parity reports

One file per domain, written by the audit pass that compares this client against the decompiled 1.12.2 client in
`tools/src-mcp`. The LaTeX manual in `docs/manual` is generated from these, so keep the structure exactly as below —
every entry needs the vanilla name, our file:line, and one line of prose.

```markdown
# <domain> parity

## Coverage
<one paragraph: what vanilla classes/systems this domain covers and how they were enumerated>

## Exact
- `net.minecraft.block.BlockAnvil` — src/blocks_shapes.c:999 — full port incl. fall damage and damage states.

## Simplified
- `net.minecraft.entity.boss.EntityDragon` — src/dragon_fight.c:1593 — single entity instead of MultiPartEntityPart;
  hit boxes and block breaking use tracked part positions, a hit is never attributed to the head.

## Missing
- `net.minecraft.profiler.Snooper` — not implemented — the usage snooper posts to snoop.minecraft.net: telemetry, out of scope.

## Verified by
<tests and scripted runs that cover this domain>
```

Rules for entries:

* "Exact" means the behaviour was ported line by line and, where it is observable, checked against the Java (a test,
  a hand-computed value, or a screenshot comparison). Say which.
* "Simplified" means it works but differs in a way a player or a save file could notice. Describe the difference in
  observable terms, not implementation terms.
* "Missing" means absent. Say whether it is out of scope (online services), blocked (needs something we do not have),
  or simply not done yet.
* Sort each list alphabetically by vanilla class name.
