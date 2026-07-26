"""Read a SIMH .tap image: 4-byte LE length, data (padded to even), the same
length again; 0 = tape mark, 0xffffffff = end of medium."""
import struct, sys, os

def records(path):
    d = open(path, "rb").read()
    p, fileno, recs = 0, 0, []
    while p + 4 <= len(d):
        (n,) = struct.unpack_from("<I", d, p); p += 4
        if n == 0xFFFFFFFF:
            break
        if n == 0:                      # tape mark: end of a file
            yield fileno, recs; recs = []; fileno += 1
            continue
        body = d[p:p+n]; p += n + (n & 1)
        p += 4                          # trailing length
        recs.append(body)
    if recs:
        yield fileno, recs

if __name__ == "__main__":
    path, cmd = sys.argv[1], sys.argv[2]
    for fileno, recs in records(path):
        blob = b"".join(recs)
        if cmd == "list":
            head = blob[:8]
            kind = ("tar" if blob[257:262] == b"ustar" or (len(blob) > 512 and blob[148:150] not in (b"", b"\0\0")) else
                    "compress" if head[:2] == b"\x1f\x9d" else
                    "gzip" if head[:2] == b"\x1f\x8b" else "?")
            print("file %2d: %2d records, %9d bytes, first8=%s  %s"
                  % (fileno, len(recs), len(blob), head.hex(), kind))
        elif cmd == "dump":
            out = "%s/f%02d.bin" % (sys.argv[3], fileno)
            os.makedirs(sys.argv[3], exist_ok=True)
            open(out, "wb").write(blob)
            print("wrote %s (%d bytes)" % (out, len(blob)))
