#!/usr/bin/env python3
r"""privacy_scan.py [--staged | --history]: scan the repository for secrets and private details.

  (no option)   the tracked files, as they are in the working tree
  --staged      the files staged for the next commit, as staged
  --history     every blob any commit reaches, and the commits' author and committer lines

Kinds: private keys, access tokens, passwords in assignments, e-mail addresses, home directory paths, LAN addresses,
hardware model names. Hits are printed grouped by kind as file:line: match | line, the match cut short so a whole
secret is never printed. Exit status 1 when there are hits, 0 when there are none.

Names that matter only on one machine (a user name, a host name, a GPU model) go into .git/info/private-patterns,
one regular expression per line ("#" starts a comment). That file is inside .git and cannot be committed; this
script must never contain such names itself.

A hit is something to judge, not a verdict: tests/ holds loopback addresses and made-up passwords on purpose.
"""
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))

PATS = [
    ('private-key', re.compile(r'-----BEGIN [A-Z ]*PRIVATE KEY-----')),
    ('token', re.compile(r'\b(?:ghp|gho|ghu|ghs|ghr)_[A-Za-z0-9]{30,}\b|\bgithub_pat_[A-Za-z0-9_]{30,}\b|'
                         r'\bAKIA[0-9A-Z]{16}\b|\bsk-[A-Za-z0-9_-]{20,}\b|\bxox[baprs]-[A-Za-z0-9-]{10,}\b|'
                         r'(?i:authorization:\s*bearer\s+[A-Za-z0-9._-]{20,})')),
    ('password', re.compile(r'(?i)\b(?:password|passwd|pwd|secret|api[_-]?key|access[_-]?token)\b\s*[:=]\s*'
                            r'["\']?[^\s"\'<>{}$%()\[\],;]{6,}')),
    ('email', re.compile(r'\b[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}\b')),
    ('home-path', re.compile(r'(?i)\b[A-Z]:[\\/]+Users[\\/]+[A-Za-z0-9._-]+|/home/[a-z][a-z0-9._-]+|'
                             r'/Users/[A-Za-z][A-Za-z0-9._-]+')),
    ('lan-address', re.compile(r'\b(?:192\.168|10\.\d{1,3}|172\.(?:1[6-9]|2\d|3[01]))\.\d{1,3}\.\d{1,3}\b')),
    ('hardware', re.compile(r'(?i)\bradeon\b|\bgeforce\b|\b[GR]TX ?\d{3,4}\b|\bRX ?\d{3,4}\b|\bryzen\b|'
                            r'\bi[3579]-\d{4,5}[A-Z]*\b|\bxeon\b|\bthreadripper\b')),
]
# addresses that are not anybody's: the tools' own, documentation domains, command selectors and file names that
# only look like addresses
ALLOW_EMAIL = re.compile(r'(?i)noreply@|@example\.(?:com|org|net)|@mojang\.com|@minecraft\.net|@localhost|'
                         r'@users\.noreply\.github\.com|@openbsd\.org|@gnu\.org|@lists\.|@[0-9]|\.png\b|\.lang\b|'
                         r'@[paers]\b')
# this skill's own files name the patterns they look for
SKIP = ('.claude/skills/privacy-scan/', 'tools/src-mcp/')


def local_patterns():
    p = subprocess.run(['git', 'rev-parse', '--path-format=absolute', '--git-common-dir'], cwd=ROOT,
                       capture_output=True).stdout.decode().strip()
    out = []
    try:
        with open(os.path.join(p, 'info', 'private-patterns'), encoding='utf-8') as f:
            for line in f:
                line = line.strip()
                if line and not line.startswith('#'):
                    out.append(re.compile(line))
    except OSError:
        pass
    return out


def git(*a):
    return subprocess.run(('git',) + a, cwd=ROOT, capture_output=True).stdout


def scan(name, data, pats, out):
    if b'\0' in data[:8000]:
        return
    for i, line in enumerate(data.decode('utf-8', 'replace').split('\n'), 1):
        line = line[:4000]
        for kind, pat in pats:
            for m in pat.finditer(line):
                t = m.group(0)
                if kind == 'email' and ALLOW_EMAIL.search(t):
                    continue
                out.append((kind, name, i, t[:40], line.strip()[:110]))


def main():
    pats = list(PATS)
    local = local_patterns()
    pats += [('local', p) for p in local]     # one by one: a line may carry its own (?i)
    out = []
    if '--history' in sys.argv:
        seen = {}
        for l in git('rev-list', '--all', '--objects').decode('utf-8', 'replace').split('\n'):
            p = l.split(' ', 1)
            if len(p) == 2 and p[0] not in seen:
                seen[p[0]] = p[1]
        proc = subprocess.Popen(['git', 'cat-file', '--batch'], cwd=ROOT, stdin=subprocess.PIPE,
                                stdout=subprocess.PIPE)
        for h, name in seen.items():
            proc.stdin.write((h + '\n').encode())
            proc.stdin.flush()
            hdr = proc.stdout.readline().split()
            if len(hdr) < 3:
                continue
            size = int(hdr[2])
            data = proc.stdout.read(size)
            proc.stdout.read(1)
            if hdr[1] == b'blob' and size < 3000000 and not name.startswith(SKIP):
                scan(name + '@' + h[:8], data, pats, out)
        proc.stdin.close()
        for l in git('log', '--all', '--format=%an <%ae> / %cn <%ce>').decode('utf-8', 'replace').split('\n'):
            if l:
                out.append(('commit-author', 'commit', 0, l[:80], ''))
    elif '--staged' in sys.argv:
        for f in git('diff', '--cached', '--name-only', '--diff-filter=ACMR', '-z').decode().split('\0'):
            if f and not f.startswith(SKIP):
                scan(f, git('show', ':' + f), pats, out)
    else:
        for f in git('ls-files', '-z').decode().split('\0'):
            if not f or f.startswith(SKIP):
                continue
            try:
                with open(os.path.join(ROOT, f), 'rb') as fh:
                    scan(f, fh.read(), pats, out)
            except OSError:
                pass
    kinds = {}
    for kind, name, i, t, line in out:
        kinds.setdefault(kind, []).append((name, i, t, line))
    for kind, hits in kinds.items():
        uniq = {}
        for name, i, t, line in hits:
            uniq.setdefault(t if kind in ('commit-author', 'email', 'lan-address', 'hardware', 'local') else (name, i),
                            (name, i, t, line))
        print('== %s: %d hits, %d distinct' % (kind, len(hits), len(uniq)))
        for name, i, t, line in list(uniq.values())[:40]:
            print('   %s:%d: %s | %s' % (name, i, t, line))
    real = sum(len(v) for k, v in kinds.items() if k != 'commit-author')
    print('privacy_scan: %d hit(s)%s' % (real, '' if local else ' (no .git/info/private-patterns: generic patterns only)'))
    return 1 if real else 0


if __name__ == '__main__':
    sys.exit(main())
