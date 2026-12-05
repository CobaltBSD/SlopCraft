#!/usr/bin/env python3
"""fp_renumber.py [--dry]: move reviewed false positives to the line numbers their citations have now.

cite_fp.txt keys an entry by report|key|path|line, so a reviewed citation is flagged again whenever its target
moves. For every citation cite_check.py flags, this looks for reviewed entries with the same report, key and path
whose own number is no longer cited anywhere in that report (stale entries), pairs the flagged numbers with the
stale ones in ascending order - code moves keep their order - and rewrites the entries. A group whose counts do not
match is left alone and printed.

Every move is printed. CHECK THEM: a move is right only if the citation still points into the code the entry's
reason names. A flagged citation with no stale entry prints "NO ENTRY" and has to be opened and judged.
"""
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
FP = os.path.join(HERE, 'cite_fp.txt')


def main():
    dry = '--dry' in sys.argv
    env = dict(os.environ, PYTHONIOENCODING='utf-8')
    out = subprocess.run([sys.executable, os.path.join(HERE, 'cite_check.py'), ROOT], capture_output=True,
                         encoding='utf-8', errors='replace', env=env).stdout
    with open(FP, encoding='utf-8') as f:
        fp = f.read().split('\n')
    # the flagged citations, by (report, key, path)
    flagged = {}
    for m in re.finditer(r'^SUS (\S+?):(\d+) (\S+?):(\d+).*\n   key: (.*)$', out, re.M):
        md, _, path, num, key = m.group(1), m.group(2), m.group(3), int(m.group(4)), m.group(5).strip()
        flagged.setdefault((md, key, path), set()).add(num)
    texts = {}
    moved = 0
    for (md, key, path), nums in sorted(flagged.items()):
        if md not in texts:
            with open(os.path.join(ROOT, 'docs', 'parity', md), encoding='utf-8') as f:
                texts[md] = f.read()
        cited = {int(n) for n in re.findall(re.escape(path) + r':(\d+)', texts[md])}
        stale = []
        for i, e in enumerate(fp):
            if '\t' not in e:
                continue
            k = e.split('\t', 1)[0].rsplit('|', 2)
            # cite_check prints at most 150 characters of a key
            same = k[0] == md + '|' + key or (len(key) >= 150 and k[0].startswith(md + '|' + key))
            if len(k) == 3 and same and k[1] == path and k[2].isdigit() and int(k[2]) not in cited:
                stale.append((int(k[2]), i))
        stale.sort()
        nums = sorted(nums)
        if not stale:
            for n in nums:
                print('NO ENTRY: %s %s %s:%d' % (md, key[:70], path, n))
            continue
        if len(stale) != len(nums):
            print('UNCLEAR: %s %s %s: flagged %s, stale entries %s - left alone' %
                  (md, key[:70], path, nums, [s[0] for s in stale]))
            continue
        for n, (old, i) in zip(nums, stale):
            head, reason = fp[i].split('\t', 1)
            fp[i] = '%s|%d\t%s' % (head.rsplit('|', 1)[0], n, reason)
            print('moved %s %s:%d -> %d (%+d)  %s' % (md, path, old, n, n - old, reason[:60]))
            moved += 1
    if moved and not dry:
        with open(FP, 'w', encoding='utf-8', newline='\n') as f:
            f.write('\n'.join(fp))
    print('fp_renumber: %d moved%s' % (moved, ' (dry run, nothing written)' if dry else ''))


if __name__ == '__main__':
    main()
