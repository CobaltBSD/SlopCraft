#!/usr/bin/env python3
"""un7z.py - list or extract a .7z archive, with nothing but the Python standard library.

This exists for one reason: tools/deps/fetch.sh's "mesa" step downloads prebuilt Mesa binaries for Windows, and
the project that publishes them (mesa-dist-win) publishes them as .7z and nothing else. Git Bash has no 7-Zip;
Windows' own bsdtar reports "LZMA codec is unsupported"; GNU tar cannot read the container at all. Rather than
make the build depend on yet another third-party binary just to unpack one, the archive is read here.

It is not a general 7-Zip: it implements exactly the coders those archives use, and it refuses anything else by
name rather than producing wrong bytes.

    Copy (00)          straight through
    LZMA (030101)      python's lzma, FORMAT_RAW with the properties byte unpacked into lc/lp/pb + dict_size
    LZMA2 (21)         the same, with the LZMA2 dictionary-size byte
    Delta (03)         python's lzma FILTER_DELTA
    BCJ/x86 (04, 03030103)   python's lzma FILTER_X86
    BCJ2 (0303011B)    decoded below, because python's lzma does not have it

BCJ2 is the reason there is any real code here. It is 7-Zip's x86 branch converter for the high compression
levels: the encoder pulls the four-byte operand out of every CALL/JMP/Jcc it decides to convert, converts it
from relative to absolute, and writes it to one of two side streams, leaving a bit in a third (range-coded)
stream saying whether each branch opcode was converted. So it has four inputs and one output, which is why it
cannot be expressed as an lzma filter chain. The decoder below is the inverse, and the shape of it - scan for
the next E8/E9/0F8x, decode one bit, maybe splice four bytes back in - is the same loop 7-Zip's Bcj2Dec has.

Every extracted file is checked against the CRC32 the archive carries for it, so a mistake in any of the above
is a loud failure and not a corrupt DLL.

    un7z.py l ARCHIVE                          list it
    un7z.py x ARCHIVE DESTDIR [PREFIX ...]     extract, optionally only paths under those prefixes

Extracting a few files out of a big archive is not cheap however few they are: 7-Zip compresses a "folder" of
files as one solid stream, so everything before the last file wanted has to be decoded to reach it. What the
prefixes do save is the tail, which for the Mesa archive is about a third of it.
"""

import os
import re
import struct
import sys
import zlib
import lzma

MAGIC = b'7z\xbc\xaf\x27\x1c'


# --- the header ------------------------------------------------------------------------------------------
# 7-Zip's header is a byte stream of tagged, variable-length records, and is itself usually LZMA-compressed
# (kEncodedHeader); read_header below decodes that one folder first and then re-reads. The property ids are
# 7-Zip's own names, kept here so this can be read beside its DOC/7zFormat.txt.

kEnd, kHeader, kArchiveProps, kAddStreams, kMainStreams, kFilesInfo = 0, 1, 2, 3, 4, 5
kPackInfo, kUnpackInfo, kSubStreams, kSize, kCRC, kFolder = 6, 7, 8, 9, 10, 11
kCodersUnpackSize, kNumUnpackStream, kEmptyStream, kEmptyFile = 12, 13, 14, 15
kName, kWinAttrs, kEncodedHeader = 17, 21, 23


class R:
    """A cursor over the header bytes."""

    def __init__(self, b):
        self.b = b
        self.i = 0

    def u8(self):
        v = self.b[self.i]
        self.i += 1
        return v

    def u32(self):
        v = struct.unpack_from('<I', self.b, self.i)[0]
        self.i += 4
        return v

    def take(self, n):
        v = self.b[self.i:self.i + n]
        self.i += n
        return v

    def num(self):
        """7-Zip's REAL_UINT64: a first byte whose high bits say how many more bytes follow."""
        first = self.u8()
        mask = 0x80
        value = 0
        for i in range(8):
            if not (first & mask):
                return value | ((first & (mask - 1)) << (8 * i))
            value |= self.u8() << (8 * i)
            mask >>= 1
        return value

    def bits(self, n):
        out = []
        b = 0
        mask = 0
        for _ in range(n):
            if mask == 0:
                b = self.u8()
                mask = 0x80
            out.append(1 if (b & mask) else 0)
            mask >>= 1
        return out

    def bool_vector(self, n):
        return [1] * n if self.u8() else self.bits(n)


def read_folder(r):
    """One folder: the coders, how their streams are wired together, and which inputs come from the file."""
    ncoders = r.num()
    coders = []
    nin = nout = 0
    for _ in range(ncoders):
        flags = r.u8()
        cid = r.take(flags & 0x0f)
        i = o = 1
        if flags & 0x10:                       # a complex coder says how many streams it has
            i = r.num()
            o = r.num()
        props = r.take(r.num()) if flags & 0x20 else b''
        coders.append({'id': cid, 'nin': i, 'nout': o, 'props': props, 'in0': nin, 'out0': nout})
        nin += i
        nout += o
    binds = [(r.num(), r.num()) for _ in range(nout - 1)]   # (in stream, out stream) pairs, coder to coder
    npacked = nin - (nout - 1)
    if npacked == 1:
        bound = set(b[0] for b in binds)
        packed = [i for i in range(nin) if i not in bound]
    else:
        packed = [r.num() for _ in range(npacked)]
    return {'coders': coders, 'binds': binds, 'packed': packed, 'nin': nin, 'nout': nout}


def folder_output(f):
    """The folder's own output: the one out-stream no other coder consumes. Returns (size, index)."""
    bound = set(b[1] for b in f['binds'])
    for j in range(f['nout']):
        if j not in bound:
            return f['sizes'][j], j
    raise ValueError('folder has no final output stream')


def read_streams(r):
    packpos = 0
    packsizes = []
    folders = []
    nums = None
    subsizes = None
    crcs = None
    while True:
        pid = r.u8()
        if pid == kEnd:
            break
        if pid == kPackInfo:
            packpos = r.num()
            n = r.num()
            while True:
                t = r.u8()
                if t == kEnd:
                    break
                if t == kSize:
                    packsizes = [r.num() for _ in range(n)]
                elif t == kCRC:
                    for x in r.bool_vector(n):
                        if x:
                            r.u32()
                else:
                    raise ValueError('un7z: unexpected id %d in PackInfo' % t)
        elif pid == kUnpackInfo:
            if r.u8() != kFolder:
                raise ValueError('un7z: expected kFolder')
            nf = r.num()
            if r.u8():
                raise ValueError('un7z: external folder definitions are not supported')
            folders = [read_folder(r) for _ in range(nf)]
            if r.u8() != kCodersUnpackSize:
                raise ValueError('un7z: expected kCodersUnpackSize')
            for f in folders:
                f['sizes'] = [r.num() for _ in range(f['nout'])]
            while True:
                t = r.u8()
                if t == kEnd:
                    break
                if t == kCRC:
                    for i, x in enumerate(r.bool_vector(len(folders))):
                        folders[i]['crc'] = r.u32() if x else None
                else:
                    raise ValueError('un7z: unexpected id %d in UnPackInfo' % t)
        elif pid == kSubStreams:
            nums = [1] * len(folders)
            while True:
                t = r.u8()
                if t == kEnd:
                    break
                if t == kNumUnpackStream:
                    nums = [r.num() for _ in folders]
                elif t == kSize:
                    # Every substream but the last of each folder is written; the last is the remainder.
                    subsizes = []
                    for i, f in enumerate(folders):
                        if nums[i] == 0:
                            continue
                        total = 0
                        for _ in range(nums[i] - 1):
                            v = r.num()
                            subsizes.append(v)
                            total += v
                        subsizes.append(folder_output(f)[0] - total)
                elif t == kCRC:
                    # A folder holding exactly one substream already has its CRC in UnPackInfo.
                    unknown = sum(nums[i] for i, f in enumerate(folders)
                                  if not (nums[i] == 1 and f.get('crc') is not None))
                    got = [r.u32() if x else None for x in r.bool_vector(unknown)]
                    crcs = []
                    k = 0
                    for i, f in enumerate(folders):
                        if nums[i] == 1 and f.get('crc') is not None:
                            crcs.append(f['crc'])
                        else:
                            for _ in range(nums[i]):
                                crcs.append(got[k])
                                k += 1
                else:
                    raise ValueError('un7z: unexpected id %d in SubStreamsInfo' % t)
        else:
            raise ValueError('un7z: unexpected id %d in StreamsInfo' % pid)
    if nums is None:
        nums = [1] * len(folders)
    if subsizes is None:
        subsizes = [folder_output(f)[0] for i, f in enumerate(folders) for _ in range(nums[i])]
    if crcs is None:
        crcs = [f.get('crc') for i, f in enumerate(folders) for _ in range(nums[i])]
    return {'packpos': packpos, 'packsizes': packsizes, 'folders': folders,
            'nums': nums, 'subsizes': subsizes, 'crcs': crcs}


# --- the coders ------------------------------------------------------------------------------------------

COPY = bytes.fromhex('00')
DELTA = bytes.fromhex('03')
LZMA1 = bytes.fromhex('030101')
BCJ_X86 = (bytes.fromhex('04'), bytes.fromhex('03030103'))
BCJ2 = bytes.fromhex('0303011b')
LZMA2 = bytes.fromhex('21')


def lzma_decode(cid, props, data, outsize):
    if cid == COPY:
        return data[:outsize]
    if cid == LZMA1:
        d = props[0]
        lc = d % 9
        d //= 9
        filt = [{'id': lzma.FILTER_LZMA1, 'dict_size': struct.unpack('<I', props[1:5])[0],
                 'lc': lc, 'lp': d % 5, 'pb': d // 5}]
    elif cid == LZMA2:
        p = props[0]
        filt = [{'id': lzma.FILTER_LZMA2,
                 'dict_size': (2 | (p & 1)) << (p // 2 + 11) if p < 40 else 0xFFFFFFFF}]
    elif cid == DELTA:
        filt = [{'id': lzma.FILTER_DELTA, 'dist': props[0] + 1}]
    elif cid in BCJ_X86:
        filt = [{'id': lzma.FILTER_X86}]
    else:
        raise ValueError('un7z: coder %s is not implemented' % cid.hex())
    return lzma.LZMADecompressor(format=lzma.FORMAT_RAW, filters=filt).decompress(data, outsize)


# --- BCJ2 ------------------------------------------------------------------------------------------------

# The bytes that can start a converted branch: E8 (call), E9 (jmp), and 0F 80..8F (the two-byte Jcc).
_BRANCH = re.compile(rb'[\xe8\xe9]|\x0f[\x80-\x8f]')


class RangeDecoder:
    """The LZMA range decoder, which BCJ2's one converted/not-converted bit per branch is coded with."""

    TOP = 1 << 24

    def __init__(self, data):
        self.b = data
        self.code = int.from_bytes(data[1:5], 'big')    # the first byte is always zero and is ignored
        self.i = 5
        self.range = 0xFFFFFFFF

    def bit(self, probs, idx):
        p = probs[idx]
        bound = (self.range >> 11) * p
        if self.code < bound:
            self.range = bound
            probs[idx] = p + ((2048 - p) >> 5)
            bit = 0
        else:
            self.range -= bound
            self.code -= bound
            probs[idx] = p - (p >> 5)
            bit = 1
        if self.range < self.TOP:
            self.range = (self.range << 8) & 0xFFFFFFFF
            self.code = ((self.code << 8) | self.b[self.i]) & 0xFFFFFFFF
            self.i += 1
        return bit


def bcj2_decode(main, call, jump, rc_data, outsize):
    """Splice the branch targets in main's side streams back into it.

    One probability per context - 256 for E8 selected by the byte before it, one for E9, one for Jcc - exactly
    as the encoder had them, so the two range coders stay in step. The addresses in the side streams are
    absolute and big-endian; each goes back as a little-endian displacement from the end of the instruction.
    """
    out = bytearray()
    probs = [1024] * (256 + 2)
    rc = RangeDecoder(rc_data)
    mi = ci = ji = 0
    last = 0            # the byte before the one being looked at, in the OUTPUT
    pending = None      # set when a spliced-in address ended in 0F and main's next byte completes a Jcc
    while len(out) < outsize:
        if pending is not None:
            b, prev = pending
            pending = None
            out.append(b)
            mi += 1
            last = b
        else:
            m = _BRANCH.search(main, mi)
            if m is None:
                out += main[mi:mi + (outsize - len(out))]
                break
            end = m.end()                       # one past the E8/E9/Jcc byte
            if end - mi > outsize - len(out):
                out += main[mi:mi + (outsize - len(out))]
                break
            chunk = main[mi:end]
            out += chunk
            prev = chunk[-2] if len(chunk) >= 2 else last
            b = chunk[-1]
            last = b
            mi = end
        if len(out) >= outsize:
            break
        idx = prev if b == 0xE8 else (256 if b == 0xE9 else 257)
        if rc.bit(probs, idx):
            if b == 0xE8:
                src = int.from_bytes(call[ci:ci + 4], 'big')
                ci += 4
            else:
                src = int.from_bytes(jump[ji:ji + 4], 'big')
                ji += 4
            dest = (src - (len(out) + 4)) & 0xFFFFFFFF
            out += dest.to_bytes(4, 'little')
            last = (dest >> 24) & 0xFF
            if last == 0x0F and mi < len(main) and 0x80 <= main[mi] <= 0x8F:
                pending = (main[mi], 0x0F)
    return bytes(out[:outsize])


# --- decoding a folder -----------------------------------------------------------------------------------

def decode_folder(fp, packpos, packsizes, packindex, folder, limit=None):
    """The folder's unpacked bytes, or the first `limit` of them.

    A limit is not just a truncation: it is pushed down into every coder, so decoding the first 300 MB of a
    500 MB folder does about 60% of the work and holds about 60% of the memory. It is sound because no coder
    here can produce a byte of output from a byte of input it has not read yet - so `limit` bytes of any
    input are always enough for `limit` bytes of output.
    """
    streams = {}
    base = packpos + sum(packsizes[:packindex])
    for k, inidx in enumerate(folder['packed']):
        off = base + sum(packsizes[packindex:packindex + k])
        fp.seek(32 + off)
        streams[inidx] = fp.read(packsizes[packindex + k])
    bound = dict(folder['binds'])               # in-stream index -> out-stream index feeding it
    cache = {}

    def coder_of(j):
        for c in folder['coders']:
            if c['out0'] <= j < c['out0'] + c['nout']:
                return c
        raise ValueError('un7z: no coder produces out stream %d' % j)

    def out_stream(j, want):
        hit = cache.get(j)
        if hit is not None and len(hit) >= want:
            return hit
        c = coder_of(j)
        cid = bytes(c['id'])
        size = min(folder['sizes'][j], want)
        ins = []
        for k in range(c['nin']):
            gi = c['in0'] + k
            if gi in bound:
                # The side streams of BCJ2 are small and are always needed whole; only its main input,
                # which is the one carrying the code, is worth limiting.
                sub = size if (cid != BCJ2 or k == 0) else folder['sizes'][bound[gi]]
                ins.append(out_stream(bound[gi], sub))
            else:
                ins.append(streams[gi])
        if cid == BCJ2:
            data = bcj2_decode(ins[0], ins[1], ins[2], ins[3], size)
        else:
            data = lzma_decode(cid, c['props'], ins[0], size)
        if len(data) < size:
            raise ValueError('un7z: coder %s gave %d bytes, expected %d' % (cid.hex(), len(data), size))
        cache[j] = data
        return data

    total, j = folder_output(folder)
    return out_stream(j, total if limit is None else min(total, limit))


# --- the archive -----------------------------------------------------------------------------------------

def read_archive(path):
    fp = open(path, 'rb')
    sig = fp.read(32)
    if sig[:6] != MAGIC:
        raise ValueError('un7z: %s is not a 7z archive' % path)
    nho, nhs, _ = struct.unpack('<QQI', sig[12:32])
    fp.seek(32 + nho)
    r = R(fp.read(nhs))
    pid = r.u8()
    if pid == kEncodedHeader:
        si = read_streams(r)
        r = R(decode_folder(fp, si['packpos'], si['packsizes'], 0, si['folders'][0]))
        pid = r.u8()
    if pid != kHeader:
        raise ValueError('un7z: unexpected header id %d' % pid)

    si = None
    t = r.u8()
    if t in (kArchiveProps, kAddStreams):
        raise ValueError('un7z: archive properties / additional streams are not supported')
    if t == kMainStreams:
        si = read_streams(r)
        t = r.u8()
        while t == kEnd:
            t = r.u8()
    names = []
    empty_stream = []
    empty_file = []
    if t == kFilesInfo:
        nfiles = r.num()
        while True:
            pt = r.u8()
            if pt == kEnd:
                break
            size = r.num()
            end = r.i + size
            if pt == kName:
                if r.u8():
                    raise ValueError('un7z: external file names are not supported')
                names = r.b[r.i:end].decode('utf-16-le').split('\x00')[:-1]
            elif pt == kEmptyStream:
                empty_stream = r.bits(nfiles)
            elif pt == kEmptyFile:
                empty_file = r.bits(sum(empty_stream))
            r.i = end
    if not empty_stream:
        empty_stream = [0] * len(names)

    entries = []
    sub = 0
    ei = 0
    for i, name in enumerate(names):
        if empty_stream[i]:
            # An empty stream is a directory unless kEmptyFile says it is a zero-byte file.
            is_file = bool(empty_file[ei]) if ei < len(empty_file) else False
            ei += 1
            entries.append({'name': name, 'dir': not is_file, 'size': 0, 'sub': None, 'crc': None})
        else:
            entries.append({'name': name, 'dir': False, 'size': si['subsizes'][sub], 'sub': sub,
                            'crc': si['crcs'][sub] if sub < len(si['crcs']) else None})
            sub += 1

    # substream -> (folder, offset within that folder's output), and each folder's first packed stream
    loc = []
    packindex = []
    pi = 0
    for fi, f in enumerate(si['folders'] if si else []):
        packindex.append(pi)
        pi += len(f['packed'])
        off = 0
        for _ in range(si['nums'][fi]):
            loc.append((fi, off))
            off += si['subsizes'][len(loc) - 1]
    return fp, si, entries, loc, packindex


def main(argv):
    if len(argv) < 3 or argv[1] not in ('l', 'x'):
        sys.stderr.write(__doc__)
        return 2
    fp, si, entries, loc, packindex = read_archive(argv[2])

    if argv[1] == 'l':
        for e in entries:
            print('%s %12d  %s' % ('d' if e['dir'] else '-', e['size'], e['name']))
        return 0

    dest = argv[3]
    prefixes = [p.replace('\\', '/').rstrip('/') for p in argv[4:]]

    def wanted(name):
        if not prefixes:
            return True
        n = name.replace('\\', '/')
        return any(n == p or n.startswith(p + '/') for p in prefixes)

    todo = {}
    for e in entries:
        if e['dir'] or not wanted(e['name']):
            continue
        fi, off = loc[e['sub']]
        todo.setdefault(fi, []).append((off, e))
    if not todo:
        sys.stderr.write('un7z: nothing in %s matches\n' % argv[2])
        return 1

    n = 0
    for fi in sorted(todo):
        limit = max(off + e['size'] for off, e in todo[fi])
        data = decode_folder(fp, si['packpos'], si['packsizes'], packindex[fi], si['folders'][fi], limit)
        for off, e in todo[fi]:
            blob = data[off:off + e['size']]
            if e['crc'] is not None and (zlib.crc32(blob) & 0xFFFFFFFF) != e['crc']:
                sys.stderr.write('un7z: CRC mismatch unpacking %s - refusing to write it\n' % e['name'])
                return 1
            out = os.path.join(dest, e['name'].replace('\\', '/'))
            d = os.path.dirname(out)
            if d:
                os.makedirs(d, exist_ok=True)
            with open(out, 'wb') as g:
                g.write(blob)
            n += 1
        del data
    print('un7z: %d files, CRC ok' % n)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
