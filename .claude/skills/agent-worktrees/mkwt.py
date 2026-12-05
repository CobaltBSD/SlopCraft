#!/usr/bin/env python3
"""mkwt.py NAME ... : make one git worktree per agent, under $SC_WT/NAME (default: <main tree>-wt/NAME).

Each is branch agent/NAME at HEAD with the main tree's uncommitted work (tracked changes and untracked files) laid
over it and committed there as "agent baseline", tagged agent-baseline-NAME - so `git diff agent-baseline-NAME` in
the worktree is exactly that agent's work, which is what mergewt.py merges back. The big untracked directories (the
game files, the toolchains under tools/, the prebuilt dependencies) are linked from the main tree, and the small
build inputs the suites read are copied.

NEVER delete a worktree with rm -rf: the links lead into the main tree. Use rmwt.py.
"""
import os
import shutil
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wtlib  # noqa: E402


def main(names):
    if not names:
        sys.exit(__doc__)
    MAIN = wtlib.main_tree()
    WT = wtlib.wt_root(MAIN)
    os.makedirs(WT, exist_ok=True)
    diff = wtlib.run('git', 'diff', 'HEAD', '--binary', cwd=MAIN).stdout
    untracked = wtlib.run('git', 'ls-files', '--others', '--exclude-standard', '-z', cwd=MAIN).stdout.decode()
    # never the linked trees: they hold the player's game files, and are linked below, never copied or committed
    untracked = [u for u in untracked.split('\0') if u and not any(u.startswith(j + '/') for j in wtlib.LINKS)]
    for name in names:
        dst = WT + '/' + name
        if os.path.exists(dst):
            sys.exit(dst + ' exists')
        wtlib.run('git', 'worktree', 'add', '-q', '-b', 'agent/' + name, dst, 'HEAD', cwd=MAIN)
        if diff.strip():
            wtlib.run('git', 'apply', '--whitespace=nowarn', '-', cwd=dst, input=diff)
        for u in untracked:
            os.makedirs(os.path.dirname(dst + '/' + u) or '.', exist_ok=True)
            shutil.copy2(MAIN + '/' + u, dst + '/' + u)
        wtlib.run('git', 'add', '-A', cwd=dst)
        wtlib.run('git', '-c', 'user.name=agent', '-c', 'user.email=agent@localhost', 'commit', '-q', '--no-verify',
                  '--allow-empty', '-m', 'agent baseline', cwd=dst)
        wtlib.run('git', 'tag', 'agent-baseline-' + name, cwd=dst)
        os.makedirs(dst + '/build/tmp', exist_ok=True)
        links = list(wtlib.LINKS)
        for d in wtlib.LINK_PARENTS:
            if not os.path.isdir(MAIN + '/' + d):
                continue
            for e in sorted(os.listdir(MAIN + '/' + d)):
                if os.path.isdir(MAIN + '/' + d + '/' + e) and not os.path.exists(dst + '/' + d + '/' + e):
                    links.append(d + '/' + e)
        for j in dict.fromkeys(links):
            if os.path.exists(MAIN + '/' + j) and not os.path.exists(dst + '/' + j):
                os.makedirs(os.path.dirname(dst + '/' + j), exist_ok=True)
                wtlib.make_link(MAIN + '/' + j, dst + '/' + j)
        for c in wtlib.COPIES:
            s = MAIN + '/' + c
            if os.path.isdir(s):
                shutil.copytree(s, dst + '/' + c)
            elif os.path.isfile(s):
                os.makedirs(os.path.dirname(dst + '/' + c), exist_ok=True)
                shutil.copy2(s, dst + '/' + c)
        print('made', dst)


if __name__ == '__main__':
    main(sys.argv[1:])
