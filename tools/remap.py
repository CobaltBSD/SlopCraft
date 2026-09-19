"""Static class-file remapper: obfuscated 1.12.2 client jar -> MCP names.

Uses tools/mcp/joined.srg (notch -> srg) and fields.csv/methods.csv (srg -> mcp).
Never loads or executes classes; only rewrites constant pools and member names.
New constant-pool entries are appended so existing bytecode indices stay valid.
"""
import csv, re, struct, sys, zipfile, os

HERE = os.path.dirname(os.path.abspath(__file__))
MCP = os.path.join(HERE, 'mcp')


def load_mappings():
    classes, fields, methods = {}, {}, {}
    names = {}
    for fn in ('fields.csv', 'methods.csv'):
        with open(os.path.join(MCP, fn), newline='') as f:
            for row in csv.DictReader(f):
                names[row['searge']] = row['name']
    with open(os.path.join(MCP, 'joined.srg')) as f:
        for line in f:
            p = line.split()
            if not p:
                continue
            if p[0] == 'CL:':
                classes[p[1]] = p[2]
            elif p[0] == 'FD:':
                o, n = p[1].rsplit('/', 1)
                s = p[2].rsplit('/', 1)[1]
                fields[(o, n)] = names.get(s, s)
            elif p[0] == 'MD:':
                o, n = p[1].rsplit('/', 1)
                s = p[3].rsplit('/', 1)[1]
                methods[(o, n, p[2])] = names.get(s, s)
    return classes, fields, methods


class ClassFile:
    def __init__(self, data):
        self.data = data
        r = 8
        n = struct.unpack_from('>H', data, r)[0]; r += 2
        self.cp = [None]
        i = 1
        while i < n:
            tag = data[r]
            if tag == 1:
                ln = struct.unpack_from('>H', data, r + 1)[0]
                self.cp.append((1, data[r + 3:r + 3 + ln].decode('utf-8', 'surrogateescape'))); r += 3 + ln
            elif tag in (3, 4):
                self.cp.append((tag, data[r + 1:r + 5])); r += 5
            elif tag in (5, 6):
                self.cp.append((tag, data[r + 1:r + 9])); self.cp.append(None); r += 9; i += 1
            elif tag in (7, 8, 16, 19, 20):
                self.cp.append((tag, struct.unpack_from('>H', data, r + 1)[0])); r += 3
            elif tag in (9, 10, 11, 12, 17, 18):
                self.cp.append((tag,) + struct.unpack_from('>HH', data, r + 1)); r += 5
            elif tag == 15:
                self.cp.append((15, data[r + 1], struct.unpack_from('>H', data, r + 2)[0])); r += 4
            else:
                raise ValueError('bad cp tag %d' % tag)
            i += 1
        self.rest = r
        self.access, self.this_idx, self.super_idx = struct.unpack_from('>HHH', data, r)

    def utf(self, i):
        return self.cp[i][1]

    def class_name(self, i):
        return self.utf(self.cp[i][1]) if i else None


def parse_header(data):
    cf = ClassFile(data)
    r = cf.rest + 6
    ni = struct.unpack_from('>H', data, r)[0]; r += 2
    ifaces = [cf.class_name(struct.unpack_from('>H', data, r + 2 * k)[0]) for k in range(ni)]
    r += 2 * ni
    members = []
    for kind in ('f', 'm'):
        cnt = struct.unpack_from('>H', data, r)[0]; r += 2
        for _ in range(cnt):
            acc, ni_, di, ac = struct.unpack_from('>HHHH', data, r); r += 8
            members.append((kind, cf.utf(ni_), cf.utf(di)))
            for _ in range(ac):
                ln = struct.unpack_from('>I', data, r + 2)[0]; r += 6 + ln
    return cf.class_name(cf.this_idx), cf.class_name(cf.super_idx), ifaces, members


class Remapper:
    def __init__(self, jar):
        self.classes, self.fields, self.methods = load_mappings()
        self.hier = {}
        for n in jar.namelist():
            if n.endswith('.class'):
                name, sup, ifs, mem = parse_header(jar.read(n))
                self.hier[name] = (sup, ifs, mem)

    def cls(self, n):
        if n.startswith('['):
            return self.desc(n)
        if n in self.classes:
            return self.classes[n]
        if '$' in n:  # inner class not listed explicitly
            outer, inner = n.split('$', 1)
            if outer in self.classes:
                return self.classes[outer] + '$' + inner
        return n

    def desc(self, d):
        return re.sub(r'L([^;<>]+)([;<])', lambda m: 'L' + self.cls(m.group(1)) + m.group(2), d)

    def _supers(self, owner):
        seen, stack = set(), [owner]
        while stack:
            c = stack.pop()
            if c in seen or c is None:
                continue
            seen.add(c)
            yield c
            h = self.hier.get(c)
            if h:
                stack.append(h[0]); stack.extend(h[1])

    def field(self, owner, name):
        for c in self._supers(owner):
            if (c, name) in self.fields:
                return self.fields[(c, name)]
        return name

    def method(self, owner, name, desc):
        if name.startswith('<'):
            return name
        for c in self._supers(owner):
            if (c, name, desc) in self.methods:
                return self.methods[(c, name, desc)]
        return name

    def remap_class(self, data):
        cf = ClassFile(data)
        cp = list(cf.cp)
        utf_new = {}

        def U(s):
            if s not in utf_new:
                cp.append((1, s)); utf_new[s] = len(cp) - 1
            return utf_new[s]

        nat_new = {}

        def NAT(n, d):
            k = (n, d)
            if k not in nat_new:
                cp.append((12, U(n), U(d))); nat_new[k] = len(cp) - 1
            return nat_new[k]

        orig = cf.cp
        for i, e in enumerate(orig):
            if not e:
                continue
            t = e[0]
            if t == 7:
                cp[i] = (7, U(self.cls(cf.utf(e[1]))))
            elif t in (9, 10, 11):
                owner = cf.class_name(e[1])
                _, ni, di = orig[e[2]]
                n, d = cf.utf(ni), cf.utf(di)
                if t == 9:
                    nn, nd = self.field(owner, n), self.desc(d)
                else:
                    nn, nd = self.method(owner, n, d), self.desc(d)
                cp[i] = (t, e[1], NAT(nn, nd))
            elif t == 16:
                cp[i] = (16, U(self.desc(cf.utf(e[1]))))
            elif t == 18:
                _, ni, di = orig[e[2]]
                cp[i] = (18, e[1], NAT(cf.utf(ni), self.desc(cf.utf(di))))

        this = cf.class_name(cf.this_idx)
        d = cf.data
        out = bytearray()
        r = cf.rest
        body = bytearray(d[r:r + 6])
        r += 6
        ni = struct.unpack_from('>H', d, r)[0]
        body += d[r:r + 2 + 2 * ni]; r += 2 + 2 * ni

        def attrs(r, count):
            b = bytearray()
            for _ in range(count):
                name_i, ln = struct.unpack_from('>HI', d, r)
                an = cf.utf(name_i)
                payload = d[r + 6:r + 6 + ln]
                if an == 'Signature':
                    si = struct.unpack_from('>H', payload)[0]
                    payload = struct.pack('>H', U(self.desc(cf.utf(si))))
                elif an in ('LocalVariableTable', 'LocalVariableTypeTable'):
                    payload = b''
                    r += 6 + ln
                    continue
                elif an == 'Code':
                    ml, mx, cl = struct.unpack_from('>HHI', payload)
                    p = 8 + cl
                    el = struct.unpack_from('>H', payload, p)[0]
                    p += 2 + 8 * el
                    ac = struct.unpack_from('>H', payload, p)[0]
                    sub_start = r + 6 + p + 2
                    sub = attrs_inner(sub_start, ac)
                    payload = payload[:p] + struct.pack('>H', sub[1]) + sub[0]
                b += struct.pack('>HI', name_i, len(payload)) + payload
                r += 6 + ln
            return b, r

        def attrs_inner(r, count):
            b = bytearray(); kept = 0
            for _ in range(count):
                name_i, ln = struct.unpack_from('>HI', d, r)
                an = cf.utf(name_i)
                if an not in ('LocalVariableTable', 'LocalVariableTypeTable'):
                    b += d[r:r + 6 + ln]; kept += 1
                r += 6 + ln
            return b, kept

        for kind in ('f', 'm'):
            cnt = struct.unpack_from('>H', d, r)[0]
            body += d[r:r + 2]; r += 2
            for _ in range(cnt):
                acc, nidx, didx, ac = struct.unpack_from('>HHHH', d, r); r += 8
                n, ds = cf.utf(nidx), cf.utf(didx)
                if kind == 'f':
                    nn = self.field(this, n)
                else:
                    nn = self.method(this, n, ds)
                body += struct.pack('>HHHH', acc, U(nn), U(self.desc(ds)), ac)
                a, r = attrs(r, ac)
                body += a
        ac = struct.unpack_from('>H', d, r)[0]
        body += d[r:r + 2]; r += 2
        a, r = attrs(r, ac)
        body += a

        if len(cp) > 65535:
            raise ValueError('constant pool overflow in ' + this)
        out += d[:8] + struct.pack('>H', len(cp))
        i = 1
        while i < len(cp):
            e = cp[i]
            t = e[0]
            if t == 1:
                bs = e[1].encode('utf-8', 'surrogateescape')
                out += struct.pack('>BH', 1, len(bs)) + bs
            elif t in (3, 4):
                out += bytes([t]) + e[1]
            elif t in (5, 6):
                out += bytes([t]) + e[1]; i += 1
            elif t in (7, 8, 16, 19, 20):
                out += struct.pack('>BH', t, e[1])
            elif t in (9, 10, 11, 12, 17, 18):
                out += struct.pack('>BHH', t, e[1], e[2])
            elif t == 15:
                out += struct.pack('>BBH', 15, e[1], e[2])
            i += 1
        out += body
        return self.cls(this), bytes(out)


def main(src, dst):
    jar = zipfile.ZipFile(src)
    rm = Remapper(jar)
    n = 0
    with zipfile.ZipFile(dst, 'w', zipfile.ZIP_DEFLATED) as out:
        for name in jar.namelist():
            if not name.endswith('.class'):
                continue
            newname, data = rm.remap_class(jar.read(name))
            out.writestr(newname + '.class', data)
            n += 1
    print('remapped', n, 'classes')


if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2])
