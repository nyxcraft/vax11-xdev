"""Read an ImageDisk (.IMD) floppy image into logical sector order.

Why not the .RAW beside it: a raw image is in the order the sectors physically
pass under the head, and DEC's RX50 does not write them in logical order.  On
these Ultrix-32M disks a file's tar header lands in one physical sector and its
data three sectors later, so a raw concatenation yields a tar that parses two
members and stops.  IMD records each sector's own ID alongside its data, so the
logical order is read out of the image rather than guessed at.

Format (per Dave Dunfield's spec): an ASCII header ended by 0x1A, then per
track -- mode, cylinder, head, sector count, size code, the sector NUMBERING MAP
(the IDs, in the order the sectors appear), optional cylinder/head maps flagged
in the head byte, then one record per sector: a type byte, then either a full
sector of data or a single byte to be repeated.
"""
import struct, sys, os

SIZES = [128, 256, 512, 1024, 2048, 4096, 8192]

def read(path):
    d = open(path, "rb").read()
    p = d.index(b"\x1a") + 1
    tracks = []
    while p < len(d):
        mode, cyl, head, nsec, szcode = d[p:p+5]; p += 5
        size = SIZES[szcode]
        smap = list(d[p:p+nsec]); p += nsec
        if head & 0x80:
            p += nsec                       # cylinder map, unused here
        if head & 0x40:
            p += nsec                       # head map, unused here
        sectors = {}
        for sid in smap:
            t = d[p]; p += 1
            if t == 0:
                sectors[sid] = None         # unavailable: no data was read
            elif t in (1, 3, 5, 7):
                sectors[sid] = d[p:p+size]; p += size
            elif t in (2, 4, 6, 8):
                sectors[sid] = bytes([d[p]]) * size; p += 1
            else:
                raise ValueError("unknown sector type %d at %d" % (t, p))
        tracks.append((cyl, head & 0x3f, size, sectors))
    return tracks

def image(tracks, fill=b""):
    """Concatenate tracks in (cylinder, head) order, sectors by ascending ID."""
    out = bytearray()
    for cyl, head, size, sectors in sorted(tracks, key=lambda t: (t[0], t[1])):
        for sid in sorted(sectors):
            s = sectors[sid]
            out += s if s is not None else (fill or b"\0" * size)
    return bytes(out)

if __name__ == "__main__":
    tracks = read(sys.argv[1])
    if len(sys.argv) > 2:
        open(sys.argv[2], "wb").write(image(tracks))
        print("wrote %s" % sys.argv[2])
    else:
        bad = sum(1 for _, _, _, s in tracks for v in s.values() if v is None)
        print("%s: %d tracks, %d sectors/track, %d bytes, %d unreadable"
              % (os.path.basename(sys.argv[1]), len(tracks),
                 len(tracks[0][3]), len(image(tracks)), bad))
