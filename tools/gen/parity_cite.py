#!/usr/bin/env python3
"""Refreshes the file:line citations in docs/parity/*.md after the source has moved under them.

Every entry of a parity report cites where the port lives, e.g.

    - `net.minecraft.command.CommandGive` — src/commands.c:3853 — insertion, pickup sound ...

and those numbers go stale whenever code above them is added or removed. This script rewrites ONLY the numbers: the
prose, the paths and every other byte of the reports are left alone, so it can be run over reports that other people
are editing at the same time and the result still merges.

How a citation is resolved. A number only means something against the source it was written against, so each
citation is first turned into an anchor - the top-level C item (function, table, struct, macro) that contained the
cited line in that source, the line's offset inside it and the line's text - and the anchor is then looked up in the
current tree. Where the anchor comes from, in order:

  1. tools/gen/parity_cite.json, the anchors this script recorded on its last run, keyed by report, entry and the
     number now written. That is what makes a second run correct after the source has moved again: the numbers this
     script wrote are only meaningful against the tree it ran on, not against any commit.
  2. git history: the oldest commit whose version of the report has this citation (same entry, same path, same
     number), read against that commit's version of the cited file - the citation was written against it.
  3. otherwise the number was written against the current tree (an uncommitted edit) and is kept as it is.

In the current tree the item is found by name and kind (a function definition, not its prototype); a line inside it
is found by its text (nearest to the old offset), then by a fuzzy match, then by the offset alone. An item that no
longer exists is looked up by the old line's text across the whole file; failing that the citation is left as it is
and listed as unresolved.

Run from anywhere:
    python tools/gen/parity_cite.py            rewrite the reports and the sidecar, print a summary
    python tools/gen/parity_cite.py --check    the same summary, nothing written (exit 1 if anything would change)
    python tools/gen/parity_cite.py -v         also list every changed and every unresolved citation
Then regenerate the manual's tables: python tools/gen/parity_to_tex.py
"""
import bisect
import difflib
import json
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PARITY = 'docs/parity'
SIDECAR = os.path.join(ROOT, 'tools', 'gen', 'parity_cite.json')
# modding.md is owned by the mod API work; README.md describes the format, and its two examples are only examples
SKIP = {'modding.md', 'README.md'}

# path:N, path:N-M, path:N, M, M  (the path may be src/..., or a bare file name meaning src/<name>)
CITE = re.compile(r'(?<![\w/.-])((?:[\w-]+/)*[\w-]+\.(?:c|h|inc)):(\d+)(?:-(\d+))?((?:, \d{2,}(?![\w%.]\d))*)')
KEYWORDS = {'if', 'for', 'while', 'switch', 'return', 'sizeof', 'static', 'const', 'struct', 'union', 'enum',
            'typedef', 'extern', 'inline', 'unsigned', 'signed', 'int', 'char', 'void', 'float', 'double', 'long',
            'short', 'volatile', 'register', 'restrict', '__attribute__', 'SC_INLINE'}


def git(*args):
    r = subprocess.run(['git', '-C', ROOT] + list(args), stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    return r.stdout.decode('utf-8', 'replace') if r.returncode == 0 else None


# ---- a small C scanner: the top-level items of a file and the lines they span -------------------------------------

# The tokens that matter at the top level: comments, string and character literals and preprocessor lines (skipped),
# braces and semicolons. Everything else is read back out of the text between them.
TOKEN = re.compile(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'|^[ \t]*#(?:\\\n|[^\n])*|[{};]',
                   re.S | re.M)
DEFINE = re.compile(r'[ \t]*#\s*define\s+(\w+)')
PPCOND = re.compile(r'#\s*(if|ifdef|ifndef|elif|else|endif)\b')


def scan(text):
    """[(name, kind, start, end)], 1-based lines; start is the line carrying the name."""
    nl = [i for i, c in enumerate(text) if c == '\n']

    def line_of(pos):
        return bisect.bisect_left(nl, pos) + 1

    items = []
    depth = 0
    head = []          # the pieces of declaration text at depth 0 since the last item ended: (offset, text)
    last = 0           # end of the last token seen at depth 0
    pending = None     # a table or type whose closing brace was seen: [name, kind, start, end] until its ';'
    open_kind = None   # the item whose braces we are inside: [name, kind, start]
    cond = []          # per open #if: [depth at the #if, depth at the end of its first branch]
    for m in TOKEN.finditer(text):
        tok = m.group(0)
        c = tok[0]
        if depth == 0 and m.start() > last:
            head.append((last, text[last:m.start()]))
        if c not in '{};':
            t = tok.lstrip()
            if t.startswith('#'):
                d = DEFINE.match(tok)
                if d and depth == 0:
                    items.append((d.group(1), 'macro', line_of(m.start()), line_of(m.end())))
                # "#ifdef _WIN32 / static unsigned __stdcall f(void *p) { / #else / static void *f(void *p) { /
                # #endif" opens one brace, not two: every branch after the first starts at the #if's depth, and
                # the #endif leaves the depth the first branch left
                pp = PPCOND.match(t)
                if pp:
                    k = pp.group(1)
                    if k.startswith('if'):
                        cond.append([depth, None])
                    elif cond and k in ('elif', 'else'):
                        if cond[-1][1] is None:
                            cond[-1][1] = depth
                        depth = cond[-1][0]
                    elif cond:
                        top = cond.pop()
                        if top[1] is not None:
                            depth = top[1]
            elif depth == 0 and (c == '"' or c == "'"):
                head.append((m.start(), '0'))
            if depth == 0:
                last = m.end()
            continue
        if c == '{':
            if depth == 0:
                open_kind = classify(head, line_of, brace=True)
            depth += 1
        elif c == '}':
            depth = max(depth - 1, 0)
            if depth == 0:
                last = m.end()
                if open_kind is not None and open_kind[1] == 'func':
                    items.append((open_kind[0], 'func', open_kind[2], line_of(m.start())))
                    head = []
                else:
                    if open_kind is not None:
                        # data and types end at their ';'; keep the head so a name after the brace is seen
                        pending = [open_kind[0], open_kind[1], open_kind[2], line_of(m.start())]
                        head.append((m.start(), '}'))
                open_kind = None
        elif depth == 0:  # ';'
            last = m.end()
            if pending is not None:
                name, kind, start, _end = pending
                if not name:
                    tail = ''.join(t for _o, t in head)
                    ids = re.findall(r'[A-Za-z_]\w*', tail.rsplit('}', 1)[-1])
                    name = ids[-1] if ids else ''
                if name:
                    items.append((name, kind, start, line_of(m.start())))
                pending = None
            else:
                k = classify(head, line_of, brace=False)
                if k and k[0]:
                    items.append((k[0], k[1], k[2], line_of(m.start())))
            head = []
    return items


def classify(head, line_of, brace):
    """Name, kind and name line of the declaration whose text (at depth 0) is head."""
    s = ''.join(t for _o, t in head)
    if not s.strip():
        return None
    starts = []
    acc = 0
    for o, t in head:
        starts.append((acc, o))
        acc += len(t)

    def at(pos):
        k = bisect.bisect_right([a for a, _o in starts], pos) - 1
        a, o = starts[max(k, 0)]
        return line_of(o + (pos - a))

    stripped = s.strip()
    eq = top_level_index(s, '=')
    if re.match(r'(typedef\s+)?(struct|union|enum)\b', stripped) and eq < 0 and '(' not in s:
        m = re.search(r'\b(?:struct|union|enum)\s+([A-Za-z_]\w*)', s)
        if m and not stripped.startswith('typedef'):
            return [m.group(1), 'type', at(m.start(1))]
        first = re.search(r'\S', s)
        return ['', 'type', at(first.start())]
    if eq >= 0:
        decl = s[:eq]
        m = re.search(r'\(\s*\*\s*([A-Za-z_]\w*)', decl)
        if not m:
            # the last identifier outside [...]: "static const int foo[N][4] =" is foo
            ids = [x for x in re.finditer(r'\[[^\]]*\]|([A-Za-z_]\w*)', decl) if x.group(1)]
            m = ids[-1] if ids else None
        if not m:
            return None
        return [m.group(1), 'data', at(m.start(1))]
    d = 0
    for p, ch in enumerate(s):
        if ch == '(':
            if d == 0:
                m = re.search(r'([A-Za-z_]\w*)\s*$', s[:p])
                if m and m.group(1) not in KEYWORDS:
                    return [m.group(1), 'func' if brace else 'proto', at(m.start(1))]
            d += 1
        elif ch == ')':
            d -= 1
    if '(' in s:
        m = re.search(r'\(\s*\*\s*([A-Za-z_]\w*)', s)
        if m:
            return [m.group(1), 'data', at(m.start(1))]
        return None
    ids = [x for x in re.finditer(r'\[[^\]]*\]|([A-Za-z_]\w*)', s) if x.group(1)]
    if not ids:
        return None
    if brace and ids[-1].group(1) in ('struct', 'union', 'enum'):
        # "static struct {" - an anonymous type's variable: the name follows the closing brace
        return ['', 'data', at(ids[-1].start(1))]
    return [ids[-1].group(1), 'data', at(ids[-1].start(1))]


def top_level_index(s, ch):
    d = 0
    for i, c in enumerate(s):
        if c in '([':
            d += 1
        elif c in ')]':
            d -= 1
        elif c == ch and d == 0:
            return i
    return -1


# ---- anchors -------------------------------------------------------------------------------------------------------

class Source:
    def __init__(self, text):
        self.lines = text.split('\n')
        self.items = scan(text)
        self.items.sort(key=lambda t: (t[2], t[3]))

    def norm(self, n):
        return self.lines[n - 1].strip() if 1 <= n <= len(self.lines) else None

    def anchor(self, n):
        """The anchor of line n: the innermost item containing it, else the next item below it."""
        best = None
        for it in self.items:
            name, kind, start, end = it
            if start <= n <= end and name:
                if best is None or (end - start) < (best[3] - best[2]):
                    best = it
        if best is None:
            for it in self.items:
                if it[2] > n and it[0]:
                    best = it
                    break
        if best is None:
            for it in reversed(self.items):
                if it[0]:
                    best = it
                    break
        if best is None:
            return None
        name, kind, start, end = best
        occ = sum(1 for it in self.items if it[0] == name and it[1] == kind and it[2] < start)
        return {'name': name, 'kind': kind, 'occ': occ, 'off': n - start, 'text': self.norm(n) or '',
                '_span': (start, end)}

    def body(self, a):
        """The identifier parts used in the item of anchor a (for scoring it against the entry)."""
        start, end = a['_span']
        return words(' '.join(self.lines[max(start - 1, 0):min(end, start + 400)]))

    def find_item(self, name, kind, occ):
        same = [it for it in self.items if it[0] == name and it[1] == kind]
        if not same and kind in ('func', 'proto', 'data', 'macro', 'type'):
            pref = ['func', 'data', 'macro', 'type', 'proto']
            for k in pref:
                same = [it for it in self.items if it[0] == name and it[1] == k]
                if same:
                    break
        if not same:
            # renamed with a prefix or a suffix (can_recipe_be_used -> merchant_can_recipe_be_used), if only one was
            same = [it for it in self.items if it[1] != 'proto' and it[0] and
                    (it[0].endswith('_' + name) or it[0].startswith(name + '_'))]
            if len(same) != 1:
                return None
        return same[min(occ, len(same) - 1)]

    def resolve(self, a):
        """(line, how) for anchor a in this source; how is 'exact', 'approx' or None when not found."""
        it = self.find_item(a['name'], a['kind'], a['occ'])
        text = a['text']
        if it is None:
            hits = [i + 1 for i, l in enumerate(self.lines) if l.strip() == text] if len(text) > 12 else []
            if len(hits) == 1:
                return hits[0], 'moved'
            return None, None
        _name, _kind, start, end = it
        if a['off'] == 0:
            return start, 'exact'
        want = start + a['off']
        lo = min(start, want) - 3 if a['off'] < 0 else start
        hi = end if a['off'] >= 0 else start
        lo = max(lo, 1)
        if text:
            hits = [k for k in range(lo, hi + 1) if self.norm(k) == text]
            if hits:
                return min(hits, key=lambda k: abs(k - want)), 'exact'
            if len(text) > 8:
                best, score = None, 0.0
                for k in range(lo, hi + 1):
                    t = self.norm(k)
                    if not t:
                        continue
                    r = difflib.SequenceMatcher(None, text, t).ratio()
                    if r > score or (r == score and best is not None and abs(k - want) < abs(best - want)):
                        best, score = k, r
                if best is not None and score >= 0.75:
                    return best, 'approx'
        return max(lo, min(want, hi)), 'approx'


_cache = {}   # (commit, path) -> Source
_blobs = {}   # blob id -> Source: most files are the same blob in many commits, and scanning is the slow part
_batch = None


def git_object(spec):
    """(blob id, text) of commit:path through one long-lived "git cat-file --batch" (a process per object is slow)."""
    global _batch
    if _batch is None:
        _batch = subprocess.Popen(['git', '-C', ROOT, 'cat-file', '--batch'], stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    _batch.stdin.write((spec + '\n').encode('utf-8'))
    _batch.stdin.flush()
    head = _batch.stdout.readline().decode('utf-8', 'replace').split()
    if len(head) != 3 or head[1] != 'blob':
        return None, None
    size = int(head[2])
    data = _batch.stdout.read(size)
    _batch.stdout.read(1)
    return head[0], data.decode('utf-8', 'replace')


def close_batch():
    global _batch
    if _batch is not None:
        _batch.stdin.close()
        _batch.wait()
        _batch = None


def source_at(commit, path):
    key = (commit, path)
    if key not in _cache:
        if commit is None:
            p = os.path.join(ROOT, path)
            text = open(p, encoding='utf-8', errors='replace', newline='').read() if os.path.isfile(p) else None
            _cache[key] = Source(text.replace('\r\n', '\n')) if text is not None else None
        else:
            blob, text = git_object('%s:%s' % (commit, path))
            if blob is None:
                _cache[key] = None
            else:
                if blob not in _blobs:
                    _blobs[blob] = Source(text.replace('\r\n', '\n'))
                _cache[key] = _blobs[blob]
    return _cache[key]


def real_path(p):
    """A cited path as a path from the root: bare names mean src/<name> (or src/forge/<name>)."""
    if '/' in p:
        return p
    for d in ('src', 'src/forge', 'src/tls'):
        if os.path.isfile(os.path.join(ROOT, d, p)):
            return d + '/' + p
    return 'src/' + p


# ---- the reports ---------------------------------------------------------------------------------------------------

def entry_key(line, heading):
    m = re.match(r'\s*[-*] (.*?) — ', line)
    if m:
        return m.group(1).strip()
    return '#' + heading


def citations(text):
    """[(key, path, number, (start, end) of the number in text)] for every number of every citation."""
    out = []
    heading = ''
    pos = 0
    for line in text.split('\n'):
        if line.startswith('#'):
            heading = line.lstrip('#').strip()
        key = entry_key(line, heading)
        for m in CITE.finditer(line):
            path = m.group(1)
            nums = [(m.start(2), m.end(2))]
            if m.group(3):
                nums.append((m.start(3), m.end(3)))
            if m.group(4):
                base = m.start(4)
                for mm in re.finditer(r'\d+', m.group(4)):
                    nums.append((base + mm.start(), base + mm.end()))
            for a, b in nums:
                out.append((key, path, int(line[a:b]), (pos + a, pos + b), line, a))
        pos += len(line) + 1
    return out


def history(md):
    """The commits, oldest first, in which each (key, path, number) and each (path, number) of report md appears."""
    log = git('log', '--format=%H', '--reverse', '--', md) or ''
    first_k, first_p = {}, {}
    for c in log.split():
        _blob, t = git_object('%s:%s' % (c, md))
        if t is None:
            continue
        for key, path, num, _span, _line, _col in citations(t.replace('\r\n', '\n')):
            for d, k in ((first_k, (key, path, num)), (first_p, (path, num))):
                d.setdefault(k, [])
                if c not in d[k]:
                    d[k].append(c)
    return first_k, first_p


# ---- choosing between baselines --------------------------------------------------------------------------------------
# A citation is usually right in the commit that introduced it, but not always: a report written during a long session
# can cite the source as it stood half-way through, and the commit has the source as it stood at the end. So every
# commit in which the citation appears, and the current tree, is a candidate baseline, and each candidate's item is
# scored against the entry: the words of the entry (those right around the citation count three times) that appear in
# the item's name, and, less, in its body. The oldest candidate wins unless another one scores clearly higher.

STOP = set('''the and with for from that this not but are was its into than then when where which while also only
each both every other same over under after before more less one two three all any its their there these those
net minecraft client server entity block item world src see test tests checked scripted vanilla java used uses
true false null void static const int char return like does done just still here what about between through
packet data get set new
'''.split())


def words(text):
    out = set()
    for ident in re.findall(r'[A-Za-z_][A-Za-z0-9_]*', text):
        for part in re.findall(r'[A-Z]+(?![a-z])|[A-Z]?[a-z]+|[0-9]+', ident):
            part = part.lower()
            if len(part) >= 3 and part not in STOP and not part.isdigit():
                out.add(part)
                if part.endswith('s') and len(part) > 4:
                    out.add(part[:-1])
    return out


def entry_weights(line, col):
    near = words(line[max(0, col - 160):col + 60])
    w = {x: 1 for x in words(line)}
    for x in near:
        w[x] = 3
    return w, near


def score(src, a, weights, near, path=''):
    # the words of the file's own name say nothing (every function in potion.c is about potions)
    name = words(a['name']) - words(os.path.basename(path).split('.')[0])
    return sum(weights.get(x, 0) for x in name), len(near & src.body(a))


def by_name(src, key, line, col):
    """The current item named after a vanilla method of the entry (addRainParticles -> add_rain_particles), if exactly
    one: the methods in the entry's title, then those in backticks just before the citation."""
    near = line[max(0, col - 160):col]
    names = re.findall(r'\b([a-z][a-z0-9]*(?:[A-Z][a-z0-9]*)+)\b', key)
    names += re.findall(r'`([a-z][a-z0-9]*(?:[A-Z][a-z0-9]*)+)`', near)
    for camel in names:
        snake = re.sub(r'([A-Z])', lambda m: '_' + m.group(1).lower(), camel)
        hits = [it for it in src.items if it[1] in ('func', 'data', 'macro') and
                (it[0] == snake or it[0].endswith('_' + snake))]
        if len(hits) == 1:
            return hits[0]
    return None


def by_phrase(src, line, col, span):
    """For a citation whose item has nothing to do with its entry: the line of the cited file that carries the most
    specific phrase quoted right before the citation ("Biome Blend", `UF_ON(lightmap)`), unless the item the citation
    already lands in carries it."""
    near = line[max(0, col - 200):col]
    # quoted text (an option's label) and C identifiers in backticks; not Java class names, which every file's header
    # comment lists
    phrases = [a for a, b in re.findall(r'"([^"]{4,60})"|`([^`]{4,60})`', near) if a]
    phrases += [b for a, b in re.findall(r'"([^"]{4,60})"|`([^`]{4,60})`', near) if re.match(r'[a-z_][a-z0-9_]*_[a-z0-9_]*$', b)]
    body_from = min((it[2] for it in src.items), default=1)
    best = None
    for ph in phrases:
        key = ph.split(':')[0].strip() if ph[0].isupper() else ph   # "Biome Blend: OFF" -> "Biome Blend"
        if len(key) < 4:
            continue
        defs = [it for it in src.items if it[0] == key and it[1] != 'proto']
        if len(defs) == 1:
            # a function or table of this file named in the entry: its definition
            if span is not None and span[0] <= defs[0][2] <= span[1]:
                return None
            return defs[0][2]
        hits = [i + 1 for i, l in enumerate(src.lines) if key in l and i + 1 >= body_from]
        if not hits:
            continue
        if span is not None and any(span[0] <= h <= span[1] for h in hits):
            return None
        if best is None or len(hits) < len(best):
            best = hits
    if best is None or len(best) > 3:
        return None
    return best[0]


def main():
    check = '--check' in sys.argv
    verbose = '-v' in sys.argv or check
    try:
        side = json.load(open(SIDECAR, encoding='utf-8'))
    except (OSError, ValueError):
        side = {}
    new_side = {}
    total = changed = 0
    unresolved, approx, moved, changes, rebased, weak, named, phrased = [], [], [], [], [], [], [], []
    # citations of all reports' histories, for entries that moved from one report to another
    mds = sorted(f for f in os.listdir(os.path.join(ROOT, PARITY)) if f.endswith('.md') and f not in SKIP)
    hist = {md: history(PARITY + '/' + md) for md in mds}
    any_p = {}
    for md in mds:
        for k, c in hist[md][1].items():
            any_p.setdefault(k, c)
    for md in mds:
        fn = os.path.join(ROOT, PARITY, md)
        raw = open(fn, 'rb').read()
        crlf = b'\r\n' in raw
        text = raw.decode('utf-8').replace('\r\n', '\n')
        first_k, first_p = hist[md]
        edits = []
        for key, path, num, span, line, col in citations(text):
            total += 1
            rp = real_path(path)
            cur = source_at(None, rp)
            where = '%s %s: %s:%d' % (md, key[:70], path, num)
            if cur is None:
                unresolved.append(where + ' (no such file now)')
                continue
            skey = '%s|%s|%s|%d' % (md, key, path, num)
            anchor = side.get(skey)
            src = 'sidecar'
            if anchor is None:
                commits = first_k.get((key, path, num)) or first_p.get((path, num)) or any_p.get((path, num)) or []
                weights, near = entry_weights(line, col)
                cands = []
                for c in commits + [None]:
                    base = source_at(c, rp) if c else cur
                    if base is None or num > len(base.lines):
                        continue
                    a = base.anchor(num)
                    if a is not None:
                        cands.append((score(base, a, weights, near, rp), c, a))
                if not cands:
                    unresolved.append(where + ' (past the end of %s in every baseline)' % rp)
                    continue
                # The oldest baseline, unless it lands inside an item that has nothing to do with the entry (no word
                # of the entry in its name) while a later baseline lands exactly on the definition of an item whose
                # name has a word from right around the citation: then the later one is what was meant.
                first = cands[0]
                pick = first
                if first[2]['off'] != 0 and first[0][0] == 0:
                    for cand in cands[1:]:
                        if cand[2]['off'] == 0 and cand[0][0] >= 3:
                            pick = cand
                            break
                _sc, c, anchor = pick
                src = c[:8] if c else 'worktree'
                if pick is not first:
                    rebased.append(where + ' [%s %s from %s, not %s %s from %s]' %
                                   (anchor['kind'], anchor['name'], src, first[2]['kind'], first[2]['name'],
                                    first[1][:8] if first[1] else 'worktree'))
                if pick[0] == (0, 0):
                    weak.append(where + ' [%s %s%+d from %s]' % (anchor['kind'], anchor['name'], anchor['off'], src))
            if anchor is None:
                unresolved.append(where + ' (no item at that line)')
                continue
            new, how = cur.resolve(anchor)
            if src != 'sidecar' and (new is None or pick[0][0] == 0):
                # the baseline's item has nothing to do with the entry, or is gone: a function named after the
                # vanilla method the entry is about is what was meant
                hit = by_name(cur, key, line, col)
                if hit is not None and (new is None or not (hit[2] <= new <= hit[3])):
                    named.append(where + ' -> %d (%s %s, not %s %s%+d from %s)' %
                                 (hit[2], hit[1], hit[0], anchor['kind'], anchor['name'], anchor['off'], src))
                    new, how = hit[2], 'named'
            if src != 'sidecar' and pick[0][0] == 0 and (new is None or how != 'named'):
                it = cur.find_item(anchor['name'], anchor['kind'], anchor['occ']) if new is not None else None
                hit = by_phrase(cur, line, col, (it[2], it[3]) if it else None)
                if hit is not None and hit != new:
                    phrased.append(where + ' -> %d (%s), not %s %s%+d from %s' %
                                   (hit, cur.norm(hit)[:60], anchor['kind'], anchor['name'], anchor['off'], src))
                    new, how = hit, 'exact'
            if new is None:
                unresolved.append(where + ' (%s %s %s no longer in %s; baseline %s)' %
                                  (anchor['kind'], anchor['name'], '+%d' % anchor['off'] if anchor['off'] else '',
                                   rp, src))
                continue
            if how == 'named':
                how = 'exact'
            if how == 'approx':
                approx.append(where + ' -> %d (%s %s%+d)' % (new, anchor['kind'], anchor['name'], anchor['off']))
            if how == 'moved':
                moved.append(where + ' -> %d (%s gone; matched its line text)' % (new, anchor['name']))
            fresh = cur.anchor(new) or anchor
            new_side['%s|%s|%s|%d' % (md, key, path, new)] = {k: v for k, v in fresh.items() if k[0] != '_'}
            if new != num:
                changed += 1
                changes.append(where + ' -> %d  [%s %s%+d, from %s]' %
                               (new, anchor['kind'], anchor['name'], anchor['off'], src))
                edits.append((span, str(new)))
        if edits and not check:
            for (a, b), s in sorted(edits, reverse=True):
                text = text[:a] + s + text[b:]
            out = text.replace('\n', '\r\n') if crlf else text
            open(fn, 'wb').write(out.encode('utf-8'))
    if not check:
        with open(SIDECAR, 'w', encoding='utf-8', newline='\n') as f:
            json.dump(new_side, f, indent=0, sort_keys=True, ensure_ascii=False)
            f.write('\n')
    if verbose:
        for s in changes:
            print('changed   ' + s)
        for s in approx:
            print('approx    ' + s)
        for s in moved:
            print('moved     ' + s)
        for s in rebased:
            print('rebased   ' + s)
        for s in weak:
            print('weak      ' + s)
        for s in named:
            print('named     ' + s)
        for s in phrased:
            print('phrase    ' + s)
    for s in unresolved:
        print('UNRESOLVED ' + s)
    print('parity_cite: %d citations, %d %s, %d by approximate position, %d by line text, %d from a later '
          'baseline, %d by the vanilla method name, %d by a quoted phrase, %d with no word of the entry in the item, %d unresolved' %
          (total, changed, 'would change' if check else 'changed', len(approx), len(moved), len(rebased), len(named),
           len(phrased), len(weak), len(unresolved)))
    close_batch()
    return 1 if (check and changed) else 0


if __name__ == '__main__':
    sys.exit(main())
