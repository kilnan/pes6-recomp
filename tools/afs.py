#!/usr/bin/env python3
"""AFS lister/extractor that works directly on a file or on a member inside the ISO.

usage:
  afs.py list   <afs-or-iso> [--member NAME] [--csv out.csv]
  afs.py extract <afs-or-iso> [--member NAME] -o DIR [--idx 1,2,5-9]

When --member is given, <afs-or-iso> is an ISO9660 image and NAME is a root file
(e.g. 0_TEXT.AFS); the tool finds its LBA from the root directory and reads in place
(no need to extract 400 MB archives).
"""
import sys, struct, os, argparse, zlib, collections


def iso_find(f, name):
    f.seek(16 * 2048)
    pvd = f.read(2048)
    assert pvd[1:6] == b"CD001"
    root = pvd[156:190]
    lba, size = struct.unpack_from("<I", root, 2)[0], struct.unpack_from("<I", root, 10)[0]
    f.seek(lba * 2048)
    d = f.read(size)
    i = 0
    while i < len(d):
        n = d[i]
        if n == 0:
            i = (i // 2048 + 1) * 2048
            continue
        l, s = struct.unpack_from("<I", d, i + 2)[0], struct.unpack_from("<I", d, i + 10)[0]
        nm = d[i + 33:i + 33 + d[i + 32]].decode("latin1").split(";")[0]
        if nm.upper() == name.upper():
            return l * 2048, s
        i += n
    raise SystemExit("member not found: " + name)


class AFS:
    def __init__(self, path, member=None):
        self.f = open(path, "rb")
        self.base, self.size = 0, os.path.getsize(path)
        if member:
            self.base, self.size = iso_find(self.f, member)
        self.f.seek(self.base)
        h = self.f.read(8)
        assert h[:4] == b"AFS\0", h
        self.n = struct.unpack_from("<I", h, 4)[0]
        t = self.f.read(8 * self.n + 8)
        self.ent = [struct.unpack_from("<II", t, 8 * i) for i in range(self.n)]
        self.name_off, self.name_size = struct.unpack_from("<II", t, 8 * self.n)
        if self.name_off == 0:
            # some AFS variants put the name-table pointer right before the first file
            first = self.ent[0][0]
            self.f.seek(self.base + first - 8)
            self.name_off, self.name_size = struct.unpack("<II", self.f.read(8))
        self.names = None
        if self.name_off and self.name_size >= 0x30 * self.n and self.name_off < self.size:
            self.f.seek(self.base + self.name_off)
            nt = self.f.read(0x30 * self.n)
            self.names = []
            for i in range(self.n):
                r = nt[0x30 * i:0x30 * i + 0x30]
                nm = r[:32].split(b"\0")[0].decode("latin1")
                y, mo, d, hh, mm, ss = struct.unpack_from("<6H", r, 32)
                self.names.append((nm, "%04d-%02d-%02d %02d:%02d:%02d" % (y, mo, d, hh, mm, ss)))
            # sanity: a real name table has plausible dates / printable names
            ok = sum(1 for nm, dt in self.names if nm.isprintable() and 1990 <= int(dt[:4]) <= 2010)
            if ok < self.n * 0.8:
                self.names = None

    def read(self, i, n=None):
        off, size = self.ent[i]
        self.f.seek(self.base + off)
        return self.f.read(size if n is None else min(n, size))


def classify(b, size):
    """identify by magic; b = first bytes"""
    if size == 0:
        return "empty"
    m4 = b[:4]
    if m4 == b"MWo3":
        return "MWo3-overlay"
    if m4 == b"\x7fELF":
        return "ELF"
    if b[:2] == b"\x80\x00" and len(b) > 0x14 and b[4] in (3, 4, 2, 0x10, 0x11):
        return "ADX"
    if m4 == b"AFS\0":
        return "AFS"
    if m4 == b"AFS2":
        return "AWB"
    if b[:3] == b"\x00\x01\x01" and b[3:8] == b"WESYS":
        return "WESYS-zlib"
    if b[:3] == b"\x00\x01\x00" and b[3:8] == b"WESYS":
        return "WESYS-raw"
    if b[3:8] == b"WESYS":
        return "WESYS-%02x%02x%02x" % (b[0], b[1], b[2])
    if m4 == b"\x00\x00\x01\xba":
        return "MPEG-PS"
    if m4 == b"TIM2":
        return "TIM2"
    if m4 in (b"IECS", b"SCEI"):
        return "SCE-" + m4.decode()
    if b[:8] == b"\x00\x06\x01\x00\x00\x00\x00\x00" or m4 == b"\x00\x06\x01\x00":
        return "KONAMI-0600"
    if b[:2] in (b"\x78\x9c", b"\x78\xda", b"\x78\x01"):
        return "zlib"
    if m4 == b"Vagp" or m4 == b"VAGp":
        return "VAG"
    if all(c in b"\r\n\t" or 32 <= c < 127 for c in b[:32]) and len(b) >= 16:
        return "text"
    return "bin:%s" % b[:4].hex()


def parse_idx(s, n):
    if not s:
        return range(n)
    out = []
    for p in s.split(","):
        if "-" in p:
            a, b = p.split("-")
            out += range(int(a), int(b) + 1)
        else:
            out.append(int(p))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("cmd", choices=["list", "extract", "summary"])
    ap.add_argument("path")
    ap.add_argument("--member")
    ap.add_argument("--csv")
    ap.add_argument("-o", "--out")
    ap.add_argument("--idx")
    a = ap.parse_args()
    afs = AFS(a.path, a.member)
    if a.cmd in ("list", "summary"):
        rows = []
        for i, (off, size) in enumerate(afs.ent):
            head = afs.read(i, 64)
            kind = classify(head, size)
            nm = afs.names[i] if afs.names else ("", "")
            rows.append((i, off, size, kind, nm[0], nm[1], head[:16].hex()))
        if a.csv:
            with open(a.csv, "w") as o:
                o.write("idx,offset,size,kind,name,date,head16\n")
                for r in rows:
                    o.write("%d,0x%x,%d,%s,%s,%s,%s\n" % r)
        if a.cmd == "list" and not a.csv:
            for r in rows:
                print("%5d 0x%09x %9d %-14s %-24s %s %s" % r)
        c = collections.Counter()
        sz = collections.Counter()
        for r in rows:
            c[r[3]] += 1
            sz[r[3]] += r[2]
        print("# %d entries, names=%s, total %d bytes" % (afs.n, bool(afs.names), sum(sz.values())))
        for k, v in sz.most_common():
            print("#   %-16s n=%5d  bytes=%d" % (k, c[k], v))
    else:
        os.makedirs(a.out, exist_ok=True)
        for i in parse_idx(a.idx, afs.n):
            nm = afs.names[i][0] if afs.names and afs.names[i][0] else "unnamed"
            with open(os.path.join(a.out, "%04d_%s" % (i, nm.replace("/", "_"))), "wb") as o:
                o.write(afs.read(i))


if __name__ == "__main__":
    main()
