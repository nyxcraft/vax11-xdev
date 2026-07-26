"""Read a 4.2BSD dump(8) tape image, as produced by `dump' and consumed by
`restore'.  Layout is from the distribution's own <dumprestor.h>: 1024-byte
logical records, each either a s_spcl header or a block of file data.

  s_spcl:  0 c_type  4 c_date  8 c_ddate  12 c_volume  16 c_tapea
          20 c_inumber  24 c_magic  28 c_checksum  32 dinode[128]
         160 c_count  164 c_addr[512]

TS_INODE/TS_ADDR carry c_count entries of c_addr; a non-zero entry means the
next record on tape is that block, a zero one means a hole.  Directories hold
4.2 records: d_ino(4) d_reclen(2) d_namlen(2) name."""
import struct, sys, os, stat

TP_BSIZE = 1024
TS_TAPE, TS_INODE, TS_BITS, TS_ADDR, TS_END, TS_CLRI = 1, 2, 3, 4, 5, 6
NFS_MAGIC, OFS_MAGIC = 60012, 60011

def dinode(b):
    """the 128-byte on-disk inode"""
    mode, nlink, uid, gid = struct.unpack_from("<Hhhh", b, 0)
    # quad di_qsize.  Two longwords, and the byte count is in the FIRST:
    # /bin/cat reads 10240 there with 0 beside it, and 10240 is its length.
    # Taking them the other way round yields 10240 << 32, which is not merely
    # wrong but SILENTLY wrong -- an absurd size truncates nothing, so every
    # file comes out padded with NULs to the next 1024-byte block.  That hides
    # on VAX a.out images, which are page-aligned anyway, and shows up on the
    # first short text file (/bin/true, "exit 0\n", 7 bytes).
    lo, hi = struct.unpack_from("<II", b, 8)
    size = lo | (hi << 32)
    return dict(mode=mode, nlink=nlink, uid=uid, gid=gid, size=size)

def read(path):
    d = open(path, "rb").read()
    n = len(d) // TP_BSIZE
    inodes, p = {}, 0
    while p < n:
        rec = d[p * TP_BSIZE:(p + 1) * TP_BSIZE]; p += 1
        (ctype,) = struct.unpack_from("<i", rec, 0)
        (magic,) = struct.unpack_from("<i", rec, 24)
        if magic not in (NFS_MAGIC, OFS_MAGIC):
            continue                                  # data block, already consumed
        if ctype == TS_END:
            break
        (count,) = struct.unpack_from("<i", rec, 160)
        addr = rec[164:164 + 512]
        if ctype in (TS_CLRI, TS_BITS):
            p += count                                # bitmaps: skip their blocks
            continue
        if ctype not in (TS_INODE, TS_ADDR):
            continue
        (ino,) = struct.unpack_from("<I", rec, 20)
        if ctype == TS_INODE:
            di = dinode(rec[32:160])
            inodes[ino] = [di, bytearray()]
        cur = inodes.get(ino)
        for i in range(count):
            if addr[i]:
                blk = d[p * TP_BSIZE:(p + 1) * TP_BSIZE]; p += 1
            else:
                blk = b"\0" * TP_BSIZE
            if cur is not None:
                cur[1] += blk
    for ino in inodes:                                 # trim to the real size
        di, data = inodes[ino]
        inodes[ino][1] = bytes(data[:di["size"]])
    return inodes

def dirents(data):
    off = 0
    while off + 8 <= len(data):
        ino, reclen, namlen = struct.unpack_from("<IHH", data, off)
        if reclen < 8 or off + reclen > len(data):
            break
        if ino:
            yield ino, data[off + 8:off + 8 + namlen].decode("latin-1")
        off += reclen

def extract(inodes, out):
    root = 2
    if root not in inodes:
        sys.exit("no root inode (2) -- is this a dump of a filesystem?")
    seen, nf, nd = set(), 0, 0
    stack = [(root, "")]
    while stack:
        ino, path = stack.pop()
        if ino in seen:
            continue
        seen.add(ino)
        di, data = inodes[ino]
        for cino, name in dirents(data):
            if name in (".", "..") or cino not in inodes:
                continue
            sub = os.path.join(path, name)
            cdi, cdata = inodes[cino]
            fmt = cdi["mode"] & 0o170000
            full = os.path.join(out, sub)
            if fmt == 0o040000:
                os.makedirs(full, exist_ok=True); nd += 1
                stack.append((cino, sub))
            elif fmt in (0o100000, 0o120000):
                os.makedirs(os.path.dirname(full), exist_ok=True)
                with open(full, "wb") as fh:
                    fh.write(cdata)
                if fmt == 0o100000 and (cdi["mode"] & 0o111):
                    os.chmod(full, 0o755)
                nf += 1
    print("extracted %d files, %d directories into %s" % (nf, nd, out))

if __name__ == "__main__":
    ino = read(sys.argv[1])
    if sys.argv[2] == "list":
        print("%d inodes" % len(ino))
        di, data = ino[2]
        for i, nm in dirents(data):
            print("   %-16s ino %d" % (nm, i))
    else:
        extract(ino, sys.argv[2])
