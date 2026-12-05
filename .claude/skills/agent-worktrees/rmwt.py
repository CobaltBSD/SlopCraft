#!/usr/bin/env python3
"""rmwt.py NAME ... [--dry]: remove agent worktrees made by mkwt.py, safely.

A worktree links the main tree's game files, toolchains and prebuilt dependencies. Deleting it recursively would
follow those links and delete the main tree's files, so this:
  1. removes every link in the worktree (the link itself, never its target);
  2. walks the whole worktree and stops if any link is left anywhere;
  3. only then runs `git worktree remove --force`, and deletes branch agent/NAME and tag agent-baseline-NAME.
Unmerged work in the worktree is lost: merge it first (mergewt.py). --dry prints what would be done.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wtlib  # noqa: E402


def find_links(top):
    """Every link under top, without ever descending into one."""
    found = []
    stack = [top]
    while stack:
        d = stack.pop()
        try:
            entries = os.listdir(d)
        except OSError:
            continue
        for e in entries:
            p = d + '/' + e
            if wtlib.is_link(p):
                found.append(p)
            elif os.path.isdir(p):
                stack.append(p)
    return found


def main(argv):
    names = [a for a in argv if not a.startswith('--')]
    dry = '--dry' in argv
    if not names:
        sys.exit(__doc__)
    MAIN = wtlib.main_tree()
    WT = wtlib.wt_root(MAIN)
    for name in names:
        dst = WT + '/' + name
        if not os.path.isdir(dst):
            print('no worktree', dst)
            continue
        if os.path.normcase(os.path.abspath(dst)) == os.path.normcase(os.path.abspath(MAIN)):
            sys.exit('refusing: that is the main tree')
        links = find_links(dst)
        for p in links:
            print('unlink', p)
            if not dry:
                wtlib.remove_link(p)
        if dry:
            print('would remove worktree %s, branch agent/%s, tag agent-baseline-%s' % (dst, name, name))
            continue
        left = find_links(dst)
        if left:
            sys.exit('links are still there, nothing deleted:\n  ' + '\n  '.join(left))
        wtlib.run('git', 'worktree', 'remove', '--force', dst, cwd=MAIN)
        wtlib.run('git', 'branch', '-D', 'agent/' + name, cwd=MAIN, check=False)
        wtlib.run('git', 'tag', '-d', 'agent-baseline-' + name, cwd=MAIN, check=False)
        print('removed', dst)


if __name__ == '__main__':
    main(sys.argv[1:])
