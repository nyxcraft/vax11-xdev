"""Extract the multi-volume tar from Ultrix-32M RX50 floppy images.

The images are faithful (IMD sector IDs run 1..10 in order); the scrambling is
Ultrix's RX50 driver, which lays logical blocks down 2:1 interleaved with a
2-sector track-to-track skew.  Per track the logical order is

    start = (2*track + base) mod 10
    start, start+2, start+4, start+6, start+8   (mod 10)
    start+1, start+3, start+5, start+7, start+9 (mod 10)

`base' is searched per disk because a volume does not always begin on the same
sector.  Verified by reconstructing ./usr/include/syscall.h, whose #define lines
put themselves in order and so check the mapping independently of any guess.
"""
import re, os, sys, glob

SEC, SPT = 512, 10

def hdr(b):
    if len(b) < SEC: return None
    name = b[:100].split(b"\0")[0]
    if not name or not re.match(rb"^[\x20-\x7e]+$", name): return None
    try:
        want = int(b[148:156].split(b"\0")[0].strip() or b"-1", 8)
        size = int(b[124:136].split(b"\0")[0].strip() or b"0", 8)
        mode = int(b[100:108].split(b"\0")[0].strip() or b"0", 8)
        mtime = int(b[136:148].split(b"\0")[0].strip() or b"0", 8)
    except ValueError: return None
    if sum(b[:148]) + 32*8 + sum(b[156:512]) != want: return None
    return name.decode(), size, mode, mtime

def deinterleave(raw, base, skew=2):
    out = bytearray()
    for t in range(len(raw)//(SEC*SPT)):
        st = (skew*t + base) % SPT
        for p in [(st+2*i) % SPT for i in range(5)] + [(st+1+2*i) % SPT for i in range(5)]:
            o = (t*SPT+p)*SEC; out += raw[o:o+SEC]
    return bytes(out)

def members(img, start):
    off = start
    while off + SEC <= len(img):
        h = hdr(img[off:off+SEC])
        if not h: return
        name, size, mode, mtime = h
        yield name, size, mode, mtime, img[off+SEC:off+SEC+size]
        off += SEC + ((size+SEC-1)//SEC)*SEC

def best(raw):
    top = (0, 0, 0)
    for base in range(SPT):
        img = deinterleave(raw, base)
        for st in range(0, 60*SEC, SEC):
            if not hdr(img[st:st+SEC]): continue
            n = sum(1 for _ in members(img, st))
            if n > top[0]: top = (n, base, st)
    return top

if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit("usage: rx50tar.py <dir-of-RAW-images> <output-tree>")
    out = sys.argv[2]
    nf = 0
    for f in sorted(glob.glob(sys.argv[1] + "/*.RAW"),
                    key=lambda p: int(re.search(r"(\d+)", os.path.basename(p)).group(1))):
        raw = open(f, "rb").read()
        n, base, st = best(raw)
        if not n: continue
        img = deinterleave(raw, base)
        for name, size, mode, mtime, data in members(img, st):
            if len(data) < size: continue          # truncated at the volume end
            p = os.path.join(out, name.lstrip("./"))
            if name.endswith("/"): os.makedirs(p, exist_ok=True); continue
            os.makedirs(os.path.dirname(p) or ".", exist_ok=True)
            with open(p, "wb") as fh: fh.write(data)
            if mode & 0o111: os.chmod(p, 0o755)
            nf += 1
        print("  %-9s %3d members (base=%d)" % (os.path.basename(f), n, base), file=sys.stderr)
    print("extracted %d files into %s" % (nf, out), file=sys.stderr)
