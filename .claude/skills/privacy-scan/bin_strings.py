#!/usr/bin/env python3
r"""bin_strings.py FILE ... : look inside built binaries (or any files) for embedded private paths.

A dependency compiled with its absolute source path in __FILE__ carries the builder's home directory, and with it
the user name, into every binary linked against it. This reports the strings that contain a home directory path
(C:\Users\<name>, /home/<name>, /Users/<name>, /root/) or match a line of .git/info/private-patterns, with a count
and a few distinct examples per file. Exit status 1 when anything was found.
"""
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
HOME = rb'(?i)[A-Z]:[\\/]+Users[\\/]+[A-Za-z0-9._-]+|/home/[a-z][a-z0-9._-]+|/Users/[A-Za-z][A-Za-z0-9._-]+|/root/'


# nobody's home: the accounts of hosted build services, which a prebuilt toolchain's runtime carries in its own
# debug strings
CI_HOMES = (b'/home/runner/', b'/Users/runner/')


def local_patterns():
    p = subprocess.run(['git', 'rev-parse', '--path-format=absolute', '--git-common-dir'], cwd=HERE,
                       capture_output=True).stdout.decode().strip()
    out = []
    try:
        with open(os.path.join(p, 'info', 'private-patterns'), encoding='utf-8') as f:
            for line in f:
                line = line.strip()
                if line and not line.startswith('#'):
                    out.append(re.compile(line.encode('utf-8')))
    except OSError:
        pass
    return out


def main(files):
    if not files:
        sys.exit(__doc__)
    pats = [re.compile(HOME)] + local_patterns()     # one by one: a line may carry its own (?i)
    found = 0
    for path in files:
        with open(path, 'rb') as f:
            d = f.read()
        hits = sorted({m.start() for pat in pats for m in pat.finditer(d)
                       if not d.startswith(CI_HOMES, m.start())})
        print('%s: %d bytes, %d hit(s)' % (path, len(d), len(hits)))
        found += len(hits)
        seen = []
        for h in hits:
            a = d.rfind(b'\0', 0, h) + 1
            b = d.find(b'\0', h)
            s = d[a:b if b >= 0 else h + 120][:120]
            if s not in seen:
                seen.append(s)
                if len(seen) <= 6:
                    print('   ', s.decode('utf-8', 'replace'))
    return 1 if found else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
