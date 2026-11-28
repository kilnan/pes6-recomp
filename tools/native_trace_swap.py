#!/usr/bin/env python3
"""Same frames, ball emulated vs ball native (docs/NATIVE_PORT.md, metric 2).

usage: native_trace_swap.py <trace.gz recorded with PES6_NATIVE=ball,verify> <sidecar PES6_NATIVE_SWAP> <out trace.gz>

The trace was recorded with the VU1 drawing the ball; the sidecar holds, per ball triangle, the 3 vertices the VU1
produced and the 3 the host packet produces (as the GS frontend builds them). Every OpPrim of the trace whose
vertices equal a VU1 triangle of the sidecar gets the host vertices; everything else is copied byte for byte. Replaying
both traces (gs_replay --frames) gives the same frames with only the ball changed.
"""
import sys, gzip, struct, collections

REC = struct.Struct('<ffd4BfffB3x')  # sidecar record: x y z r g b a q s t fog
# GSVertex (gs_types.h): float x, y; double z; u8 r, g, b, a; float q, s, t; u16 u, v; u8 fog; (40 bytes)
VOFF = dict(x=0, y=4, z=8, r=16, q=20, s=24, t=28, fog=36)


def key_of(x, y, z, r, g, b, a, q, s, t, fog):
    return struct.pack('<ffd4BfffB', x, y, z, r, g, b, a, q, s, t, fog)


def vert_key(vb):
    x, y, z = struct.unpack_from('<ffd', vb, 0)
    r, g, b, a = vb[16:20]
    q, s, t = struct.unpack_from('<fff', vb, 20)
    return key_of(x, y, z, r, g, b, a, q, s, t, vb[36])


def apply(vb, rec):
    x, y, z, r, g, b, a, q, s, t, fog = rec
    out = bytearray(vb)
    struct.pack_into('<ffd', out, 0, x, y, z)
    out[16:20] = bytes((r, g, b, a))
    struct.pack_into('<fff', out, 20, q, s, t)
    out[36] = fog
    return bytes(out)


def main():
    src, side, dst = sys.argv[1:4]
    data = open(side, 'rb').read()
    n = len(data) // (REC.size * 6)
    swap = collections.defaultdict(collections.deque)
    for i in range(n):
        o = i * REC.size * 6
        vu = [REC.unpack_from(data, o + k * REC.size) for k in range(3)]
        host = [REC.unpack_from(data, o + (3 + k) * REC.size) for k in range(3)]
        swap[b''.join(key_of(*v) for v in vu)].append(host)
    fi = gzip.open(src, 'rb')
    fo = gzip.open(dst, 'wb', compresslevel=1)
    hdr = fi.read(72)  # GSRecord::Header: magic[8], 12 u32 (version .. hz), reserved[4]
    magic = hdr[:8]
    assert magic == b'PS2XGSR1', magic
    (version, vram, sV, sDS, sT0, sTC, sTr, sPr, sCtx, start, vbl, hz) = struct.unpack_from('<12I', hdr, 8)
    fo.write(hdr)
    rd = fi.read
    swapped = prims = 0
    while True:
        op = rd(1)
        if not op:
            break
        fo.write(op)
        o = op[0]
        if o == 0:
            break
        if o in (1, 6, 16):
            sz = rd(4); fo.write(sz); fo.write(rd(struct.unpack('<I', sz)[0]))
        elif o == 2:
            fo.write(rd(sDS))
        elif o == 3:
            c = rd(1); fo.write(c)
            nv = c[0]
            vs = [rd(sV) for _ in range(nv)]
            prims += 1
            if nv == 3:
                k = b''.join(vert_key(v) for v in vs)
                q = swap.get(k)
                if q:
                    host = q.popleft()
                    vs = [apply(vs[i], host[i]) for i in range(3)]
                    swapped += 1
            for v in vs:
                fo.write(v)
        elif o == 4:
            fo.write(rd(sT0 + sTC))
        elif o == 5:
            fo.write(rd(sTr))
        elif o in (7, 8, 15):
            pass
        elif o == 9:
            fo.write(rd(1))
        elif o == 10:
            fo.write(rd(sPr + 16))
        elif o == 11:
            fo.write(rd(sCtx + 4))
        elif o == 12:
            fo.write(rd(8))
        elif o == 13:
            fo.write(rd(24))
        elif o == 14:
            fo.write(rd(8))
        elif o in (17, 18):
            fo.write(rd(16))
        elif o == 19:  # OpStrip: native strip, copied as it is (not swapped)
            c = rd(4); fo.write(c)
            fo.write(rd(sV * 3 * struct.unpack('<I', c)[0]))
        else:
            sys.exit(f'unknown op {o}')
    fo.close()
    print(f'{prims} primitives, {swapped} native-object triangles swapped to the host vertices ({n} in the sidecar)')


if __name__ == '__main__':
    main()
