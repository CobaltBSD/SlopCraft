#!/usr/bin/env python3
"""memtrack.py - read the memtrack.txt a -DSC_MEMTRACK build writes (util.h) and show where memory stays.

    python tools/memtrack.py EXE memtrack.txt [[FIRST] LAST] [--top N] [--depth N]

EXE is the executable that wrote the file (its debug information names the frames; llvm-symbolizer from the
bundled toolchain or the PATH). With no report label (or one), the biggest stacks by live bytes of the last report
(or of that one) are listed; --by-file sums them by the source file of their first frame instead.
With FIRST and LAST (report labels, e.g. "c1" and "c10" of a cycle script), the stacks whose live blocks grew
between the two are listed, the largest growth first: in a script that repeats one cycle, a stack that grows by
the same amount every cycle is a leak.

Stacks are folded by their first frames outside the allocation helpers (util.c's xmalloc and friends), so that two
calls of the same helper from the same place count as one site.
"""
import os
import subprocess
import sys

notes = {}   # report label -> its "# ..." lines (the process's committed memory by kind, its heaps)
HELPERS = ("memtrack_", "xmalloc", "xcalloc", "xrealloc", "xstrdup", "buf_reserve", "buf_push", "mt_add")


def read_reports(path):
    reports, cur, order = {}, None, []
    global notes
    with open(path, "r", encoding="ascii", errors="replace") as f:
        for line in f:
            p = line.split()
            if not p:
                continue
            if p[0] == "report":
                label = p[1] if len(p) > 3 else ""
                cur = {}
                reports[label] = cur
                order.append(label)
            elif p[0] == "end":
                cur = None
            elif p[0] == "#":
                if cur is not None:
                    notes.setdefault(order[-1], []).append(line.strip())
            elif cur is not None:
                live, nbytes = int(p[0]), int(p[1])
                frames = tuple(int(x, 16) for x in p[5:])
                cur[frames] = (live, nbytes)
    return reports, order


def symbolizer():
    tools = os.path.dirname(os.path.abspath(__file__))   # tools/, where the bundled toolchain is unpacked
    if os.path.isdir(tools):
        for d in sorted(os.listdir(tools)):
            cand = os.path.join(tools, d, "bin", "llvm-symbolizer.exe")
            if d.startswith("llvm-mingw") and os.path.exists(cand):
                return cand
    return "llvm-symbolizer"


def image_base(exe):
    try:
        out = subprocess.run([symbolizer().replace("llvm-symbolizer", "llvm-objdump"), "-p", exe],
                             capture_output=True, text=True).stdout
        for line in out.splitlines():
            if line.strip().startswith("ImageBase"):
                return int(line.split()[1], 16)
    except OSError:
        pass
    return 0x140000000


def symbolize(exe, addrs):
    base = image_base(exe)
    addrs = sorted(set(addrs))
    names = {}
    if not addrs:
        return names
    inp = "\n".join("0x%x" % (base + a - 1) for a in addrs) + "\n"   # -1: the call, not the return address
    out = subprocess.run([symbolizer(), "--obj=" + exe, "--functions=short"], input=inp, capture_output=True,
                         text=True).stdout
    blocks = [b for b in out.split("\n\n") if b.strip()]
    for a, b in zip(addrs, blocks):
        lines = b.strip().splitlines()
        fn = lines[0] if lines else "?"
        loc = os.path.basename(lines[1]) if len(lines) > 1 else "?"
        names[a] = "%s (%s)" % (fn, loc)
    return names


def site_key(frames, names, depth):
    out = []
    for a in frames:
        n = names.get(a, "?")
        if not out and n.startswith(HELPERS):
            continue
        if n.startswith("?") and not out:
            continue
        out.append(n)
        if len(out) >= depth:
            break
    return " <- ".join(out) if out else "?"


def main():
    args = [a for a in sys.argv[1:]]
    top, depth = 40, 4
    by_file = "--by-file" in args
    if by_file:
        args.remove("--by-file")
        depth = 1
    if "--top" in args:
        i = args.index("--top"); top = int(args[i + 1]); del args[i:i + 2]
    if "--depth" in args:
        i = args.index("--depth"); depth = int(args[i + 1]); del args[i:i + 2]
    if len(args) < 2:
        print(__doc__)
        return 2
    exe, path = args[0], args[1]
    reports, order = read_reports(path)
    if not order:
        print("no reports in", path)
        return 1
    first = args[2] if len(args) > 3 else None
    last = args[3] if len(args) > 3 else args[2] if len(args) > 2 else order[-1]
    allf = set()
    for lab in ([first] if first else []) + [last]:
        for fr in reports[lab]:
            allf.update(fr)
    names = symbolize(exe, allf)
    def fold(rep):
        acc = {}
        for fr, (live, nbytes) in rep.items():
            k = site_key(fr, names, depth)
            if by_file:
                k = k[k.rfind("(") + 1:].split(":")[0] if "(" in k else k
            a = acc.setdefault(k, [0, 0])
            a[0] += live
            a[1] += nbytes
        return acc
    b = fold(reports[last])
    if first:
        a = fold(reports[first])
        rows = []
        for k in set(a) | set(b):
            la, ba = a.get(k, (0, 0))
            lb, bb = b.get(k, (0, 0))
            if lb != la or bb != ba:
                rows.append((bb - ba, lb - la, lb, bb, k))
        rows.sort(key=lambda r: -r[0])
        print("growth %s -> %s (bytes, blocks; live blocks and bytes at %s)" % (first, last, last))
        for r in rows[:top]:
            print("%+11d %+7d  %8d %11d  %s" % r)
        print("total %+d bytes" % sum(r[0] for r in rows))
    else:
        rows = sorted(((v[1], v[0], k) for k, v in b.items()), reverse=True)
        print("live at %s (bytes, blocks)" % last)
        for r in rows[:top]:
            print("%11d %8d  %s" % r)
        print("total %d bytes in %d blocks" % (sum(r[0] for r in rows), sum(r[1] for r in rows)))
        for n in notes.get(last, []):
            print(n)
    return 0


if __name__ == "__main__":
    sys.exit(main())
