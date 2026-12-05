#!/usr/bin/env python3
"""mergewt.py NAME [--dry] [--apply-deletes]: merge an agent worktree's work into the main tree, file by file.

A three-way merge per file (git merge-file):
  base   = the file at tag agent-baseline-NAME (what the agent started from)
  theirs = the file in the worktree now, committed or not
  ours   = the file in the main tree now
A clean merge is written. A conflicting file is written WITH conflict markers (<<<<<<< main ... >>>>>>> NAME) and
listed: resolve every one by hand before building or running any generator. A file the agent deleted is only listed
unless --apply-deletes. A binary file both sides changed is left as the main tree's and listed. --dry writes
nothing. Nothing is committed.
"""
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wtlib  # noqa: E402


def read(path):
    try:
        with open(path, 'rb') as f:
            return f.read()
    except (FileNotFoundError, IsADirectoryError, PermissionError):
        return None


def main(argv):
    names = [a for a in argv if not a.startswith('--')]
    if len(names) != 1:
        sys.exit(__doc__)
    name = names[0]
    dry = '--dry' in argv
    dels = '--apply-deletes' in argv
    MAIN = wtlib.main_tree()
    W = wtlib.wt_root(MAIN) + '/' + name
    tag = 'agent-baseline-' + name
    if not os.path.isdir(W):
        sys.exit('no worktree ' + W)

    changed = {}
    raw = wtlib.run('git', 'diff', '--name-status', '--no-renames', '-z', tag, cwd=W).stdout.decode().split('\0')
    i = 0
    while i + 1 < len(raw):
        st, path = raw[i], raw[i + 1]
        i += 2
        if st:
            changed[path] = st[0]
    for path in wtlib.run('git', 'ls-files', '--others', '--exclude-standard', '-z', cwd=W).stdout.decode().split('\0'):
        if path:
            changed[path] = 'A'

    clean, conflicts, deleted, same, binary = [], [], [], [], []
    tmp = tempfile.mkdtemp()
    for path, st in sorted(changed.items()):
        theirs = read(W + '/' + path)
        ours = read(MAIN + '/' + path)
        b = wtlib.run('git', 'show', '%s:%s' % (tag, path), cwd=W, check=False)
        base = b.stdout if b.returncode == 0 else None
        if st == 'D' or theirs is None:
            deleted.append(path)
            if dels and not dry and ours is not None:
                os.remove(MAIN + '/' + path)
            continue
        if ours == theirs:
            same.append(path)
            continue
        if ours is None or (base is not None and ours == base):
            # the main tree has not touched it (or does not have it): take theirs
            if not dry:
                os.makedirs(os.path.dirname(MAIN + '/' + path) or '.', exist_ok=True)
                with open(MAIN + '/' + path, 'wb') as f:
                    f.write(theirs)
            clean.append(path)
            continue
        if b'\0' in theirs[:8000] or b'\0' in ours[:8000]:
            binary.append(path)
            continue
        fo, fb, ft = (os.path.join(tmp, n) for n in ('ours', 'base', 'theirs'))
        for fn, data in ((fo, ours), (fb, base or b''), (ft, theirs)):
            with open(fn, 'wb') as f:
                f.write(data.replace(b'\r\n', b'\n'))
        r = subprocess.run(['git', 'merge-file', '-p', '-L', 'main', '-L', 'base', '-L', name, fo, fb, ft],
                           capture_output=True)
        if r.returncode < 0 or r.returncode > 127:
            sys.exit('git merge-file failed on %s: %s' % (path, r.stderr.decode(errors='replace')))
        if not dry:
            with open(MAIN + '/' + path, 'wb') as f:
                f.write(r.stdout)
        if r.returncode == 0:
            clean.append(path)
        else:
            conflicts.append((path, r.returncode))

    print('merged cleanly (%d):' % len(clean))
    for p in clean:
        print('  ' + p)
    if same:
        print('already the same in the main tree (%d)' % len(same))
    if deleted:
        print('deleted by the agent (%d)%s:' % (len(deleted), ' - applied' if dels and not dry else ' - NOT applied'))
        for p in deleted:
            print('  ' + p)
    if binary:
        print("BINARY, both sides changed - left as the main tree's (%d):" % len(binary))
        for p in binary:
            print('  ' + p)
    if conflicts:
        print('CONFLICTS (%d):' % len(conflicts))
        for p, n in conflicts:
            print('  %s (%d conflicts)' % (p, n))
    if dry:
        print('(dry run: nothing written)')


if __name__ == '__main__':
    main(sys.argv[1:])
