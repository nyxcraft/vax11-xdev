#!/usr/bin/env python3
"""Minimal read-only 4.2BSD FFS reader -- enough to pull files out of an Ultrix
root image on a kernel with no UFS driver.  Little-endian, 32-bit, FFS v1."""
import struct, sys, os, stat

class FFS:
    def __init__(self, path):
        self.f = open(path, 'rb')
        self.f.seek(8192); sb = self.f.read(1536)
        L = lambda o: struct.unpack_from('<i', sb, o)[0]
        self.iblkno, self.cgoffset, self.cgmask = L(16), L(24), L(28)
        self.ncg, self.bsize, self.fsize, self.frag = L(44), L(48), L(52), L(56)
        self.inopb, self.ipg, self.fpg = L(120), L(184), L(188)
        assert L(0x55c) == 0x11954, "not a 4.2 FFS superblock"
        self.nindir = self.bsize // 4

    def _frag(self, n, count=1):
        self.f.seek(n * self.fsize); return self.f.read(count * self.fsize)

    def inode(self, ino):
        c = ino // self.ipg
        cgstart = self.fpg * c + self.cgoffset * (c & ~self.cgmask)
        base = cgstart + self.iblkno + ((ino % self.ipg) // self.inopb) * self.frag
        blk = self._frag(base, self.frag)
        d = blk[(ino % self.inopb) * 128:][:128]
        mode, nlink = struct.unpack_from('<Hh', d, 0)
        # di_qsize is a quad; for ordinary files the size is the second long
        hi, lo = struct.unpack_from('<II', d, 8)
        size = lo if lo else hi
        db = struct.unpack_from('<12i', d, 40)
        ib = struct.unpack_from('<3i', d, 88)
        return dict(mode=mode, nlink=nlink, size=size, db=db, ib=ib, raw=d)

    def _indirect(self, blkno, level, want, out, size):
        if blkno == 0 or len(out) >= size: return
        ptrs = struct.unpack('<%di' % self.nindir, self._frag(blkno, self.frag))
        for p in ptrs:
            if len(out) >= size: return
            if level == 1:
                out += self._frag(p, self.frag) if p else b'\0' * self.bsize
            else:
                self._indirect(p, level - 1, want, out, size)

    def read(self, ino):
        i = self.inode(ino); size = i['size']; out = bytearray()
        for b in i['db']:
            if len(out) >= size: break
            out += self._frag(b, self.frag) if b else b'\0' * self.bsize
        for lvl, b in enumerate(i['ib'], start=1):
            if len(out) >= size: break
            self._indirect(b, lvl, size, out, size)
        return bytes(out[:size])

    def readdir(self, ino):
        data = self.read(ino); off = 0; ents = []
        while off + 8 <= len(data):
            d_ino, reclen, namlen = struct.unpack_from('<IHH', data, off)
            if reclen == 0 or off + reclen > len(data): break
            if d_ino:
                ents.append((data[off+8:off+8+namlen].decode('latin1'), d_ino))
            off += reclen
        return ents

    def lookup(self, path):
        ino = 2
        for part in [p for p in path.split('/') if p]:
            hit = dict(self.readdir(ino)).get(part)
            if hit is None: return None
            ino = hit
        return ino

if __name__ == '__main__':
    img, op = sys.argv[1], sys.argv[2]
    fs = FFS(img)
    if op == 'ls':
        ino = fs.lookup(sys.argv[3])
        if ino is None: sys.exit(f"no such path: {sys.argv[3]}")
        for n, i in sorted(fs.readdir(ino)):
            m = fs.inode(i)['mode']
            print(f"{m:06o} {fs.inode(i)['size']:>9} {n}")
    elif op == 'extract':
        src, dst = sys.argv[3], sys.argv[4]
        ino = fs.lookup(src)
        os.makedirs(dst, exist_ok=True); n = 0
        for name, i in fs.readdir(ino):
            if name in ('.', '..'): continue
            inf = fs.inode(i)
            if not stat.S_ISREG(inf['mode']): continue
            open(os.path.join(dst, name), 'wb').write(fs.read(i)); n += 1
        print(f"extracted {n} files from {src} to {dst}")
