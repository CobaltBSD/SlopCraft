"""oracle.py - compare what tests/oracle/Oracle.java (vanilla) and oracle_engine.c (the engine) wrote.

  python tests/oracle/oracle.py records A.bin B.bin          records by (cx, cz, stage): chunks and blocks that differ
  python tests/oracle/oracle.py region WORLD DIM OUT.bin     a save's chunks as records (stage 8 populated, 7 not)
  python tests/oracle/oracle.py pop A.bin B.bin [R]          populated chunks (stage 8) whose (2R+1)^2 neighbourhood is
                                                             populated in both (default R 2)
  python tests/oracle/oracle.py data VANILLA_DIR ENGINE_DIR  the data/*.dat files vanilla wrote, gunzipped, byte for
                                                             byte, and per structure start when they differ
  python tests/oracle/oracle.py debug STATES.txt ENGINE.bin  debug world chunks against ALL_VALID_STATES ("i id meta"
                                                             lines) laid out by ChunkGeneratorDebug.getBlockStateFor
Exit status 1 when anything differs. Needs numpy."""
import sys, os, gzip, zlib, struct, collections
import numpy as np

REC = 12 + 131072

def load_records(path):
    raw = np.fromfile(path, dtype=np.uint8)
    out = collections.OrderedDict()
    for i in range(len(raw) // REC):
        r = raw[i * REC:(i + 1) * REC]
        cx, cz, st = (int(v) for v in np.frombuffer(r[:12].tobytes(), dtype='<i4'))
        out[(cx, cz, st)] = np.frombuffer(r[12:].tobytes(), dtype='<u2')
    return out

def name(v):
    return '%d:%d' % (v >> 4, v & 15)

def report(pairs, worst):
    for (x, y), c in pairs.most_common(12): print('    %-8s -> %-8s %d' % (name(x), name(y), c))
    worst.sort(reverse=True)
    if worst: print('    worst', worst[:10])

def cmd_records(a, b):
    a, b = load_records(a), load_records(b)
    per = collections.defaultdict(lambda: [0, 0, 0, collections.Counter(), []])
    for k, va in a.items():
        if k not in b: continue
        d = np.nonzero(va != b[k])[0]
        s = per[k[2]]
        s[0] += 1
        if len(d):
            s[1] += 1; s[2] += len(d); s[4].append((len(d), k[0], k[1]))
            for i in d[:20000]: s[3][(int(va[i]), int(b[k][i]))] += 1
    bad = 0
    for st in sorted(per):
        n, nd, nb, pairs, worst = per[st]
        print('stage %d: %d chunks, %d differ, %d blocks' % (st, n, nd, nb))
        report(pairs, worst)
        bad += nd
    return bad

def cmd_pop(a, b, R=2):
    a, b = load_records(a), load_records(b)
    both = {(k[0], k[1]) for k in a if k[2] == 8} & {(k[0], k[1]) for k in b if k[2] == 8}
    inner = [k for k in both if all((k[0] + dx, k[1] + dz) in both for dx in range(-R, R + 1) for dz in range(-R, R + 1))]
    pairs, worst, tot = collections.Counter(), [], 0
    for k in inner:
        va, vb = a[k + (8,)], b[k + (8,)]
        d = np.nonzero(va != vb)[0]
        if len(d):
            tot += len(d); worst.append((len(d), k))
            for i in d: pairs[(int(va[i]), int(vb[i]))] += 1
    print('populated in both %d, compared %d, differing chunks %d, blocks %d' % (len(both), len(inner), len(worst), tot))
    report(pairs, worst)
    return len(worst)

# ---- NBT and region files
def nbt(buf):
    f = memoryview(buf)
    pos = [0]
    def rd(n):
        v = f[pos[0]:pos[0] + n]; pos[0] += n; return bytes(v)
    def payload(t):
        if t == 1: return struct.unpack('>b', rd(1))[0]
        if t == 2: return struct.unpack('>h', rd(2))[0]
        if t == 3: return struct.unpack('>i', rd(4))[0]
        if t == 4: return struct.unpack('>q', rd(8))[0]
        if t == 5: return struct.unpack('>f', rd(4))[0]
        if t == 6: return struct.unpack('>d', rd(8))[0]
        if t == 7: return rd(struct.unpack('>i', rd(4))[0])
        if t == 8: return rd(struct.unpack('>H', rd(2))[0]).decode('utf-8', 'replace')
        if t == 9:
            et = rd(1)[0]; n = struct.unpack('>i', rd(4))[0]
            return [payload(et) for _ in range(n)]
        if t == 10:
            d = {}
            while True:
                tt = rd(1)[0]
                if tt == 0: return d
                k = rd(struct.unpack('>H', rd(2))[0]).decode('utf-8', 'replace')
                d[k] = payload(tt)
        if t == 11: n = struct.unpack('>i', rd(4))[0]; return list(struct.unpack('>%di' % n, rd(4 * n)))
        if t == 12: n = struct.unpack('>i', rd(4))[0]; return list(struct.unpack('>%dq' % n, rd(8 * n)))
        raise ValueError(t)
    t = rd(1)[0]
    rd(struct.unpack('>H', rd(2))[0])
    return payload(t)

def region_chunks(regdir):
    for fn in sorted(os.listdir(regdir)):
        if not fn.endswith('.mca'): continue
        data = open(os.path.join(regdir, fn), 'rb').read()
        if len(data) < 8192: continue
        for i in range(1024):
            off = struct.unpack('>I', data[i * 4:i * 4 + 4])[0]
            if not off: continue
            sec = off >> 8
            ln = struct.unpack('>I', data[sec * 4096:sec * 4096 + 4])[0]
            comp = data[sec * 4096 + 4]
            raw = data[sec * 4096 + 5:sec * 4096 + 4 + ln]
            yield nbt(zlib.decompress(raw) if comp == 2 else gzip.decompress(raw))['Level']

def nibbles(b):
    a = np.frombuffer(b, dtype=np.uint8)
    out = np.empty(len(a) * 2, dtype=np.uint16)
    out[0::2] = a & 15
    out[1::2] = a >> 4
    return out

def cmd_region(world, dim, out):
    reg = os.path.join(world, 'region') if dim == '0' else os.path.join(world, 'DIM' + dim, 'region')
    n = 0
    with open(out, 'wb') as f:
        for lv in region_chunks(reg):
            d = np.zeros((16, 16, 256), dtype='<u2')                 # [x][z][y], ChunkPrimer's order
            for s in lv.get('Sections', []):
                blk = np.frombuffer(s['Blocks'], dtype=np.uint8).astype(np.uint16)
                if 'Add' in s: blk |= nibbles(s['Add']) << 8
                v = ((blk << 4) | nibbles(s['Data'])).reshape(16, 16, 16)   # [y][z][x]
                d[:, :, s['Y'] * 16:s['Y'] * 16 + 16] = v.transpose(2, 1, 0)
            f.write(np.array([lv['xPos'], lv['zPos'], 8 if lv.get('TerrainPopulated', 0) else 7], dtype='<i4').tobytes())
            f.write(d.reshape(-1).tobytes())
            n += 1
    print('%d chunks' % n)
    return 0

def cmd_data(vdir, edir):
    bad = 0
    for fn in sorted(os.listdir(os.path.join(vdir, 'data'))):
        if not fn.endswith('.dat') or fn in ('villages.dat', 'scoreboard.dat') or fn.startswith('villages_'): continue
        pe = os.path.join(edir, 'data', fn)
        if not os.path.exists(pe):
            print(fn, 'missing from the engine'); bad += 1; continue
        x, y = gzip.open(os.path.join(vdir, 'data', fn)).read(), gzip.open(pe).read()
        if x == y:
            print(fn, len(x), 'bytes, identical'); continue
        bad += 1
        fa, fb = nbt(x)['data']['Features'], nbt(y)['data']['Features']
        diff = [k for k in fa if k in fb and fa[k] != fb[k]]
        print(fn, 'DIFFERENT: starts %d / %d, only vanilla %d, only engine %d, differing %d %s' % (
            len(fa), len(fb), len([k for k in fa if k not in fb]), len([k for k in fb if k not in fa]), len(diff), diff[:6]))
    return bad

def cmd_debug(states, engine):
    # (vanilla's own records cannot be used here: Chunk.getBlockState of a debug world recomputes the state from the
    # coordinates it is given, which the oracle passes chunk-local)
    lst = []
    for line in open(states):
        i, bid, meta = (int(v) for v in line.split())
        lst.append(bid << 4 | meta)
    W = int(len(lst) ** 0.5)
    while W * W < len(lst): W += 1                                  # MathHelper.ceil(MathHelper.sqrt(n))
    H = -(-len(lst) // W)
    def want(x, z):
        if x > 0 and z > 0 and x % 2 and z % 2:
            x //= 2; z //= 2
            if x <= W and z <= H and abs(x * W + z) < len(lst): return lst[abs(x * W + z)]
        return 0
    bad = cells = 0
    for (cx, cz, st), d in load_records(engine).items():
        for x in range(16):
            for z in range(16):
                cells += 1
                got, w = int(d[x << 12 | z << 8 | 70]), want(cx * 16 + x, cz * 16 + z)
                if got != w or int(d[x << 12 | z << 8 | 60]) != 166 << 4:
                    if bad < 10: print('    at', cx * 16 + x, cz * 16 + z, 'vanilla', name(w), 'engine', name(got))
                    bad += 1
    print('%d states, grid %d x %d, %d cells, %d differ' % (len(lst), W, H, cells, bad))
    return bad

def main():
    cmd, args = sys.argv[1], sys.argv[2:]
    r = {'records': lambda: cmd_records(*args), 'pop': lambda: cmd_pop(args[0], args[1], int(args[2]) if len(args) > 2 else 2),
         'region': lambda: cmd_region(*args), 'data': lambda: cmd_data(*args), 'debug': lambda: cmd_debug(*args)}[cmd]()
    sys.exit(1 if r else 0)

if __name__ == '__main__':
    main()
