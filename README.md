# SlopCraft

A reimplementation of Minecraft 1.12.2 in C: the client, its integrated server and a dedicated server, reading and
writing vanilla 1.12.2 saves and speaking the 1.12.2 protocol, with a LuaJIT modding API and an optional Forge
compatibility layer. It runs on OpenBSD, Linux, FreeBSD, NetBSD and Windows, and uses the game data you already own
(nothing of Minecraft is in this repository).

    make                                                   # build/slopcraft (build/slopcraft.exe on Windows)
    build/slopcraft --import-jar minecraft-1.12.2-client.jar   # once: the default resources
    build/slopcraft

Everything else — building on each system and the libraries it needs, running, the dedicated server, modding,
testing (`make check`), and how each part matches vanilla — is in the manual, which is LaTeX:

    make docs                                              # docs/manual/manual.pdf (needs latexmk or pdflatex)

The option reference is the manual page, `man ./docs/slopcraft.6`. The source is under the Zero-Clause BSD licence
([LICENSE](LICENSE)); [NOTICE](NOTICE) lists the third-party terms.
