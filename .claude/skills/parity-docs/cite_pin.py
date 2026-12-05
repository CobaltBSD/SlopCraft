#!/usr/bin/env python3
"""cite_pin.py SPEC ... : pin parity citations to function definitions.

SPEC is  report|report line|entry key|cited path|number written now|function name , for example

    'rendering.md|151|`net.minecraft.client.renderer.culling.ClippingHelper`|src/render_chunks.c|2823|section_in_frustum'

For each one the number in docs/parity/<report> is rewritten to the line of that function's definition, and the
sidecar tools/gen/parity_cite.json gets a "func" anchor under the new key in place of whatever it held under the old
one - without that, the next parity_cite.py run would move the number back. Run parity_cite.py afterwards.

The entry key is the text between "- " and the first " — " of the entry, exactly as cite_check.py prints it after
"key:". Nothing is written unless every SPEC resolves.
"""
import json
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..'))
SIDE = os.path.join(ROOT, 'tools', 'gen', 'parity_cite.json')


def main(specs):
    if not specs:
        sys.exit(__doc__)
    with open(SIDE, encoding='utf-8') as f:
        side = json.load(f)
    reports = {}
    for spec in specs:
        parts = spec.split('|')
        if len(parts) != 6:
            sys.exit('not report|line|key|path|number|function: ' + spec)
        md, ln, key, path, old, fn = parts
        ln, old = int(ln), int(old)
        with open(os.path.join(ROOT, path), encoding='utf-8', errors='replace') as f:
            src = f.read().split('\n')
        pat = re.compile(r'^\w[\w\s\*]*\b' + re.escape(fn) + r'\(')
        defs = [i + 1 for i, l in enumerate(src) if pat.match(l) and not l.rstrip().endswith(';')]
        if not defs:
            sys.exit('%s: no definition of %s() at the start of a line' % (path, fn))
        num = defs[0]
        p = os.path.join(ROOT, 'docs', 'parity', md)
        if p not in reports:
            with open(p, 'rb') as f:
                reports[p] = f.read().decode('utf-8').split('\n')
        lines = reports[p]
        a, b = '%s:%d' % (path, old), '%s:%d' % (path, num)
        if a not in lines[ln - 1]:
            sys.exit('%s line %d does not cite %s' % (md, ln, a))
        lines[ln - 1] = lines[ln - 1].replace(a, b, 1)
        side.pop('%s|%s|%s|%d' % (md, key, path, old), None)
        side['%s|%s|%s|%d' % (md, key, path, num)] = {'kind': 'func', 'name': fn, 'occ': 0, 'off': 0,
                                                      'text': src[num - 1]}
        print('%s %s -> %s:%d (%s)' % (md, key, path, num, fn))
    for p, lines in reports.items():
        with open(p, 'wb') as f:
            f.write('\n'.join(lines).encode('utf-8'))
    with open(SIDE, 'w', encoding='utf-8', newline='\n') as f:
        json.dump(side, f, indent=0, sort_keys=True, ensure_ascii=False)
        f.write('\n')


if __name__ == '__main__':
    main(sys.argv[1:])
