"""cite_check.py ROOT [--all] [--md X] [--suggest] [--json OUT]: audit every file:line citation in docs/parity/*.md.

For each citation: the entry's names (class simple names, camelCase methods, C identifiers, quoted strings) from the
entry key and from the prose right around the citation, against the cited code: the cited line, a window around it
(clipped to the enclosing item), the enclosing item's name and the comment block above it, and the nearest
section-marker comment above. Prints SUSPICIOUS ones (and OK ones with --all), one block per citation; --suggest adds
the best-scoring items (by header comment / name / java_name) in the cited file and, failing that, in all of src/.
Reviewed false positives are listed in cite_fp.txt (md|key|path|num, tab, reason) next to this script.
"""
import os, re, sys, json

ROOT = os.path.abspath(sys.argv[1])
sys.path.insert(0, os.path.join(ROOT, 'tools', 'gen'))
import parity_cite as pc  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
SHOW_ALL = '--all' in sys.argv
SUGGEST = '--suggest' in sys.argv
ONLY_MD = sys.argv[sys.argv.index('--md') + 1] if '--md' in sys.argv else None
JSON_OUT = sys.argv[sys.argv.index('--json') + 1] if '--json' in sys.argv else None

CITE = re.compile(r'(?<![\w/.-])((?:[\w-]+/)*[\w$-]+\.(?:c|h|inc|java|lua)):(\d+)(?:-(\d+))?((?:, \d{2,}(?![\w%.]\d))*)')

GENERIC = set('''net minecraft client server entity entities block blocks item items world gui render renderer tile
command commands packet packets play status login handshake network util math nbt init gen structure feature layer
biome biomes event events common forge forgemod forgeclient minecraftforge fml model models texture textures registry
renderers state properties properties model base abstract impl helper manager handler type types data list map
the and for with from that this not but are was its into than then when where which while also only each both every
other same over under after before more less one two all any their there these those see test tests checked scripted
true false null void static const int char return like does done just still here what about get set new has can
is on in of to by at it as or be an no a do if src java scripted run runs value values default
player players mob mobs living ai task tasks container containers slot slots inventory screen screens
lua mod mods sc api sim ext reviewed line exact simplified missing coverage
'''.split())

cache = {}


def src_of(path):
    rp = path if '/' in path else pc.real_path(path)
    if rp not in cache:
        p = os.path.join(ROOT, rp)
        if not os.path.isfile(p):
            cache[rp] = None
        else:
            text = open(p, encoding='utf-8', errors='replace').read().replace('\r\n', '\n')
            if rp.endswith(('.c', '.h', '.inc')):
                s = pc.Source(text)
            else:
                s = type('S', (), {})()
                s.lines = text.split('\n')
                s.items = java_items(s.lines) if rp.endswith('.java') else lua_items(s.lines)
            cache[rp] = s
    return rp, cache[rp]


def java_items(lines):
    out = []
    for i, l in enumerate(lines):
        if re.match(r'\s*(return|new|else|if|for|while|switch|throw|catch|try)\b', l):
            continue
        m = re.match(r'\s*(?:@\w+\s+)*(?:(?:public|private|protected|static|final|synchronized|native|abstract|default)\s+)*'
                     r'(?:<[^>]+>\s+)?[\w.<>\[\], ?]+\s+(\w+)\s*\([^;]*$', l)
        if m and l.startswith((' ' * 4, '\t')) and not l.startswith(' ' * 12):
            out.append((m.group(1), 'func', i + 1, i + 1))
        m = re.match(r'\s*(?:(?:public|private|protected|static|final|abstract)\s+)*(?:class|interface|enum)\s+(\w+)', l)
        if m:
            out.append((m.group(1), 'type', i + 1, i + 1))
    out.sort(key=lambda t: t[2])
    res = []
    for k, (n, kind, s, _e) in enumerate(out):
        e = out[k + 1][2] - 1 if k + 1 < len(out) else len(lines)
        if kind == 'type':
            e = s
        res.append((n, kind, s, e))
    return res


def lua_items(lines):
    out = []
    for i, l in enumerate(lines):
        m = re.match(r'\s*(?:local\s+)?function\s+([\w.:]+)\s*\(|\s*(?:local\s+)?([\w.\[\]"]+)\s*=\s*function\b', l)
        if m:
            out.append(((m.group(1) or m.group(2)).split('.')[-1].split(':')[-1], 'func', i + 1, i + 1))
    res = []
    for k, (n, kind, s, _e) in enumerate(out):
        e = out[k + 1][2] - 1 if k + 1 < len(out) else len(lines)
        res.append((n, kind, s, e))
    return res


def enclosing(s, n):
    best = None
    for it in s.items:
        name, kind, a, b = it
        if a <= n <= b and name and kind != 'proto':
            if best is None or (b - a) < (best[3] - best[2]):
                best = it
    return best


def header_comment(lines, start, maxn=25):
    """The comment block right above line start (1-based)."""
    out = []
    k = start - 2
    in_block = False
    while k >= 0 and len(out) < maxn:
        l = lines[k].strip()
        if l.endswith('*/') or in_block or l.startswith(('//', '*', '/*', '--', '#', '@')):
            out.append(l)
            if l.startswith('/*'):
                in_block = False
            elif l.endswith('*/') and '/*' not in l:
                in_block = True
            k -= 1
            continue
        break
    return ' '.join(reversed(out))


MARK = re.compile(r'\s*(?:/\*|//)\s*(?:-{3,}|={3,}|\*{3,})')


def section_marker(lines, n, limit=800):
    for k in range(n - 1, max(0, n - limit), -1):
        if MARK.match(lines[k - 1]):
            return lines[k - 1].strip()
    return ''


def camel_split(ident):
    return [p.lower() for p in re.findall(r'[A-Z]+(?![a-z])|[A-Z]?[a-z]+|[0-9]+', ident)]


def snake(camel):
    return '_'.join(camel_split(camel))


IDENT = re.compile(r'[A-Za-z_][A-Za-z0-9_]*')


def context_names(text):
    """(strong identifiers, distinctive words) of a piece of entry text."""
    strong = set()
    wordset = set()
    for q in re.findall(r'"([^"]{3,60})"', text):
        strong.add(q.lower())
    for ident in IDENT.findall(text):
        if ident in ('net', 'minecraft', 'src', 'java'):
            continue
        low = ident.lower()
        is_camel = bool(re.search(r'[a-z][A-Z]', ident)) or bool(re.match(r'[A-Z][a-z]+[A-Z]', ident))
        is_snake = '_' in ident.strip('_')
        if (is_camel or is_snake) and len(ident) >= 6:
            strong.add(low)
            if is_camel:
                strong.add(snake(ident))
        for w in camel_split(ident) if not is_snake else low.split('_'):
            if len(w) >= 3 and w not in GENERIC:
                wordset.add(w)
    return strong, wordset


def subjects(text):
    """Class simple names, (Class, method) pairs, methods and C identifiers named in text."""
    classes, pairs, methods, cids = [], [], [], []
    for m in re.finditer(r'\b(?:[a-z][a-z0-9]*\.)+([A-Z][A-Za-z0-9]*)((?:\.[A-Z][A-Za-z0-9]*)*)(?:\.([a-z][A-Za-z0-9]*))?', text):
        classes.append(m.group(1))
        if m.group(2):
            classes.append(m.group(2).split('.')[-1])
        if m.group(3):
            pairs.append(((m.group(2).split('.')[-1] if m.group(2) else m.group(1)), m.group(3)))
            methods.append(m.group(3))
    for m in re.finditer(r'\b([A-Z][A-Za-z0-9]*[a-z][A-Za-z0-9]*)\.([a-z][A-Za-z0-9]*)\b', text):
        pairs.append((m.group(1), m.group(2)))
        classes.append(m.group(1))
        methods.append(m.group(2))
    for m in re.finditer(r'`([a-z][a-z0-9]*(?:[A-Z][a-z0-9]*)+)`', text):
        methods.append(m.group(1))
    for m in re.finditer(r'\b([a-z][a-z0-9]*(?:[A-Z][a-z0-9]*)+)\b', text):
        if len(m.group(1)) >= 6:
            methods.append(m.group(1))
    for m in re.finditer(r'\b([A-Za-z][A-Za-z0-9]*_[A-Za-z0-9_]+)\b', text):
        cids.append(m.group(1))
    for m in re.finditer(r'\b([A-Z][a-z]+(?:[A-Z][a-z0-9]+)+)\b', text):
        classes.append(m.group(1))

    def uniq(x):
        seen, out = set(), []
        for v in x:
            if v not in seen:
                seen.add(v)
                out.append(v)
        return out
    return uniq(classes), uniq(pairs), uniq(methods), uniq(cids)


ALL_SRC = None


def all_sources():
    global ALL_SRC
    if ALL_SRC is None:
        ALL_SRC = []
        for d in ('src', 'src/forge', 'src/tls'):
            p = os.path.join(ROOT, d)
            if not os.path.isdir(p):
                continue
            for f in sorted(os.listdir(p)):
                if f.endswith(('.c', '.h', '.inc')):
                    ALL_SRC.append(src_of(d + '/' + f))
    return ALL_SRC


def item_desc(s, it):
    name, kind, a, b = it
    hdr = header_comment(s.lines, a, 12)
    # a section marker right above (within 3 lines of the item or its comment)
    sm = ''
    for k in range(a - 1, max(0, a - 4 - hdr.count('*/') * 3 - 6), -1):
        if MARK.match(s.lines[k - 1]):
            sm = s.lines[k - 1].strip()
            break
    return hdr, sm


DESC = {}


def descs(s, rp):
    if rp not in DESC:
        out = []
        for it in s.items:
            name, kind, a, b = it
            if kind == 'proto' or not name:
                continue
            hdr, sm = item_desc(s, it)
            out.append((it, hdr, sm, ' '.join(s.lines[a - 1:min(b, a + 3)])))
        DESC[rp] = out
    return DESC[rp]


def suggest(s, rp, text, cls, pairs, methods, cids, limit=4):
    out = []
    cls = [c for c in cls if len(c) >= 4 or c == 'Gui']
    sns = [snake(m) for m in methods]
    cidset = set(cids)
    for it, hdr, sm, firstlines in descs(s, rp):
        name, kind, a, b = it
        head = (hdr + ' ' + sm)
        sc = 0
        why = []
        if not any(c in head or c in firstlines for c in cls) and not any(m in head for m in methods) \
                and not any(x in name for x in sns) and name not in cidset:
            continue
        for c, m in pairs:
            if re.search(r'\b%s\.%s\b' % (re.escape(c), re.escape(m)), head):
                sc += 12; why.append('%s.%s' % (c, m)); break
        for c in cls:
            if 'java_name' in firstlines and re.search(r'java_name\s*=\s*"%s"' % re.escape(c), firstlines):
                sc += 10; why.append('java_name ' + c); break
        for c in cls:
            if re.search(r'(?<![\w.])%s(?![\w])' % re.escape(c), head[:200]):
                sc += 6; why.append('hdr ' + c); break
        for m in methods:
            sn = snake(m)
            if name == sn or name.endswith('_' + sn) or name.startswith(sn + '_'):
                sc += 6; why.append('name ' + sn); break
        for m in methods:
            if re.search(r'\b%s\b' % re.escape(m), head[:300]):
                sc += 3; why.append('hdr .' + m); break
        for ci in cids:
            if ci == name:
                sc += 9; why.append('cid ' + ci); break
        if sc >= 6:
            out.append((sc, rp, a, kind, name, ','.join(why), (hdr or sm)[:120]))
    out.sort(key=lambda t: (-t[0], t[2]))
    return out[:limit]


def file_words(path):
    b = os.path.basename(path).split('.')[0]
    return set(re.split(r'[_\W]+', b.lower()))


def main():
    fps = {}
    fpf = os.path.join(HERE, 'cite_fp.txt')
    if os.path.isfile(fpf):
        for l in open(fpf, encoding='utf-8'):
            l = l.rstrip('\n')
            if l and not l.startswith('#'):
                k, _t, why = l.partition('\t')
                fps[k] = why
    total = sus = fpn = 0
    records = []
    mds = sorted(f for f in os.listdir(os.path.join(ROOT, 'docs/parity')) if f.endswith('.md'))
    for md in mds:
        if ONLY_MD and md != ONLY_MD:
            continue
        heading = ''
        for lno, line in enumerate(open(os.path.join(ROOT, 'docs/parity', md), encoding='utf-8').read().split('\n'), 1):
            if line.startswith('#'):
                heading = line.lstrip('#').strip()
            key = pc.entry_key(line, heading)
            ms = list(CITE.finditer(line))
            for idx, m in enumerate(ms):
                path = m.group(1)
                nums = [int(m.group(2))]
                rng = int(m.group(3)) if m.group(3) else None
                if m.group(4):
                    nums += [int(x) for x in re.findall(r'\d+', m.group(4))]
                prev_end = ms[idx - 1].end() if idx else 0
                next_start = ms[idx + 1].start() if idx + 1 < len(ms) else len(line)
                before = line[max(prev_end, m.start() - 220):m.start()]
                after = line[m.end():min(next_start, m.end() + 160)]
                primary = idx == 0 and line[:m.start()].rstrip().endswith('—')
                rp, s = src_of(path)
                for num in nums:
                    total += 1
                    tag = '%s|%s|%s|%d' % (md, key, path, num)
                    verdict, why, info = judge(md, key, line, before, after, primary, rp, s, num, rng)
                    if verdict != 'OK' and tag in fps:
                        verdict = 'FP'
                        fpn += 1
                        info.append('fp: ' + fps[tag])
                    if verdict == 'SUS':
                        sus += 1
                    rec = {'md': md, 'lno': lno, 'key': key, 'path': path, 'num': num, 'rng': rng,
                           'verdict': verdict, 'why': why, 'primary': primary, 'info': info}
                    if verdict == 'SUS' or SHOW_ALL:
                        print('%s %s:%d %s:%d%s  [%s]' % (verdict, md, lno, path, num,
                                                          '-%d' % rng if rng else '', why))
                        print('   key: %s' % key[:150])
                        if not primary:
                            print('   ctx: ...%s <CITE> %s' % (before[-170:], after[:100]))
                        else:
                            print('   ctx: %s' % after[:160])
                        for x in info:
                            print('   ' + x)
                        if SUGGEST and verdict == 'SUS' and s is not None:
                            text = key if primary else (before[-200:] + ' ' + after[:60])
                            cls, pairs, methods, cids = subjects(text)
                            if not primary:
                                k2 = subjects(key)
                                cls += [c for c in k2[0] if c not in cls]
                                pairs += [p for p in k2[1] if p not in pairs]
                            sg = suggest(s, rp, text, cls, pairs, methods, cids) if rp.endswith(('.c', '.h', '.inc')) else []
                            if not sg or sg[0][0] < 9:
                                for rp2, s2 in all_sources():
                                    if rp2 != rp and s2 is not None:
                                        sg += suggest(s2, rp2, text, cls, pairs, methods, cids, 3)
                                sg.sort(key=lambda t: -t[0])
                                sg = sg[:5]
                            rec['sugg'] = sg
                            for x in sg:
                                print('   >> %2d %s:%d %s %s [%s] %s' % x)
                    records.append(rec)
    print('cite_check: %d citations, %d suspicious, %d reviewed false positives' % (total, sus, fpn))
    if JSON_OUT:
        json.dump(records, open(JSON_OUT, 'w', encoding='utf-8'), indent=0)


def judge(md, key, line, before, after, primary, rp, s, num, rng):
    if s is None:
        return 'SUS', 'no such file', []
    if num < 1 or num > len(s.lines):
        return 'SUS', 'past end', []
    L = s.lines
    cited = L[num - 1].strip()
    it = enclosing(s, num)
    info = ['line: %s' % cited[:150]]
    if it:
        name, kind, a, b = it
        hdr = header_comment(L, a)
        info.append('item: %s %s %d-%d  def: %s' % (kind, name, a, b, L[a - 1].strip()[:110]))
        if hdr:
            info.append('hdr:  %s' % hdr[:230])
        lo, hi = max(a - 1, num - 12), min(b, num + 12)
        win_lo, win_hi = max(1, a - 1), b
    else:
        name, kind, a, b = '', '', num, num
        hdr = header_comment(L, num)
        nxt = next((x for x in s.items if x[2] > num), None)
        info.append('item: (none) next: %s' % (nxt[0] + ' %d' % nxt[2] if nxt else '-'))
        lo, hi = max(1, num - 6), min(len(L), num + 14)
        win_lo, win_hi = lo, hi
        if nxt and nxt[2] <= num + 14:
            hdr += ' ' + nxt[0]
    sect = section_marker(L, a)
    if sect:
        info.append('sect: %s' % sect[:150])
    window = ' '.join(L[lo - 1:hi])
    whole = ' '.join(L[win_lo - 1:min(win_hi, win_lo + 400)])
    target_near = (name + ' ' + hdr + ' ' + sect + ' ' + window).lower()
    target_item = (name + ' ' + hdr + ' ' + sect + ' ' + whole).lower()
    if rng:
        target_item += ' ' + ' '.join(L[num - 1:min(rng, num + 400)]).lower()
        target_near += ' ' + ' '.join(L[num - 1:min(rng, num + 60)]).lower()

    struct = None
    if cited == '':
        struct = 'blank line'
    elif re.fullmatch(r'[}\s;)]*', cited) or cited in ('end', 'end)', 'end,', '},', 'else'):
        struct = 'closing brace'
    elif not it and not cited.startswith(('/*', '//', '#', '*', '--')):
        struct = 'outside any item'

    ksn, kw = context_names(key)
    if primary:
        cs, cw = set(ksn), set(kw)
        # C identifiers and quoted names in the prose right after a primary citation name its code too
        a_s, _a_w = context_names(after[:140])
        cs |= {x for x in a_s if '_' in x and x.upper() != x.lower() or x.isupper()}
        cs |= {x.lower() for x in re.findall(r'`([A-Za-z_][A-Za-z0-9_]*_[A-Za-z0-9_]*)`', after[:200])}
        cs2, cw2 = context_names(after[:120])
    else:
        cs, cw = context_names(before[-170:] + ' ' + after[:80])
        cs2, cw2 = ksn, kw
    # a class simple name quoted as a java_name
    for c in re.findall(r'\.([A-Z][A-Za-z0-9]*)`', key):
        cs.add('"%s"' % c.lower())
    fw = file_words(rp)

    def hits(strong, ws, target):
        h = [x for x in strong if x in target]
        w = [x for x in ws if x not in fw and re.search(r'(?<![a-z])' + re.escape(x), target)]
        return h, w

    h1, w1 = hits(cs, cw, target_near)
    h2, w2 = hits(cs, cw, target_item)
    h3, w3 = hits(cs2, cw2, target_near)
    nwords = len([x for x in cw if x not in fw])
    why = []
    if struct:
        why.append(struct)
    if h1:
        verdict = 'OK'
        why.append('near:' + ','.join(sorted(h1)[:3]))
    elif h2:
        verdict = 'OK'
        why.append('item:' + ','.join(sorted(h2)[:3]))
    elif nwords and len(w1) >= 1 and len(w1) * 2 >= nwords:
        verdict = 'OK'
        why.append('words:' + ','.join(sorted(w1)[:4]))
    elif h3 and not primary:
        verdict = 'OK'
        why.append('keyname:' + ','.join(sorted(h3)[:3]))
    else:
        verdict = 'SUS'
        why.append('nomatch w=%s/%d sw=%s' % (','.join(sorted(w2)[:4]), nwords, ','.join(sorted(cs)[:4])))
    if struct and verdict == 'OK' and struct != 'outside any item':
        verdict = 'SUS'
    return verdict, ' '.join(why), info


main()
