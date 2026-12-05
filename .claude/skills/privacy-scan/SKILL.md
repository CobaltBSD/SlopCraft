---
name: privacy-scan
description: Check SlopCraft's tracked files, its git history, and built binaries for secrets and private details - credentials, tokens, e-mail addresses, home directory paths, user and host names, LAN addresses, hardware models - before a commit or a release. Use before every commit that adds files or documentation, before publishing binaries, and when asked whether the repository is clean.
---

# Private details and secrets

The repository is public. The rule is stricter than "no passwords": nothing in it may identify the people or the
machines that built it.

## What must not be there

- credentials, tokens, private keys;
- personal e-mail addresses;
- user names and home directory paths (`C:\Users\<name>`, `/home/<name>`), host names;
- LAN addresses of real machines;
- hardware and system details of the machines used: CPU and GPU models, driver versions, OS editions.

Write "a 4-core desktop with a discrete GPU" in documentation and measurements. Paths in examples are relative to
the tree or use a placeholder.

## Scan the tree

```sh
python .claude/skills/privacy-scan/privacy_scan.py              # tracked files
python .claude/skills/privacy-scan/privacy_scan.py --staged     # what the next commit would add
python .claude/skills/privacy-scan/privacy_scan.py --history    # every blob any commit reaches, and commit authors
```

It prints hits grouped by kind, each with file, line and a short excerpt (never a whole secret). The built-in
patterns are generic. Names that only matter locally (the maintainer's user name, host names, a GPU model) go one
regular expression per line into `.git/info/private-patterns`, which is inside `.git` and so can never be
committed. Do not add such names to the script.

Judge every hit:

- **Test fixtures are expected**: loopback and documentation addresses and made-up passwords in `tests/`, command
  selectors that look like e-mail addresses. They stay.
- **`README.md` and `docs/DESIGN.md`** are the maintainer's own text. Report a hit there; do not edit it.
- **Merges bring things back.** A branch made before a clean-up carries the old text, and a three-way merge can
  reintroduce it in a hunk that otherwise looks like a line-number change. Scan after every merge.
- Anything else is removed or rewritten generically before the commit.

## History

A detail that was committed once stays in history after it is removed from the files. Rewriting history is the
maintainer's decision, never an agent's: report what the history scan finds and where, and stop there.

## Binaries

A compiled dependency can embed the absolute path of the checkout through `__FILE__`, and with it the builder's
user name. `tools/deps/fetch.sh` passes `-ffile-prefix-map` for that reason; a library added later needs the same.
Before a release, scan each binary:

```sh
python .claude/skills/privacy-scan/bin_strings.py build/slopcraft.exe build/slopcraft-server.exe
```

It reports strings that look like home directory paths, plus the local patterns. Scan the binary that ships, which
is the stripped one: an unstripped build carries the checkout path in its debug information by design, and
hundreds of hits there mean only that. After stripping the result must be zero hits. Paths of hosted build
services inside a prebuilt toolchain's runtime are ignored.

Screenshots and logs from test runs show absolute paths of scratch directories. They stay under `build/`; look at
one before attaching it anywhere.

## Never print a secret

When a tool needs a stored credential, let the tool read it (a credential helper, an environment variable set by
the user). Do not echo it, log it, write it to a file in the tree or put it in a command line that is recorded.
