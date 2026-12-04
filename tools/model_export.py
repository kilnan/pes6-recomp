#!/usr/bin/env python3
"""PES6 model (ffff0003) -> OBJ / glTF exporter, offline, from a guest RAM image or a 0_TEXT.AFS model bundle.

Prototype for docs/MOD_PLAYER_MODELS.md (seam (c), step 1). Reads the game's own model format, the same data the
native layer reads at 0x1435B0 (recomp/runtime/pes6_native_objects.cpp: unpackBlock, runHeader, runKernel):

  model    +0x00 0xFFFF0003, +0x08 bind matrices offset (0x80), +0x0C bone count, +0x10 end of bind matrices,
           +0x14 pair count, +0x18 pair table (u16 a, u16 b) [I], +0x1C end, +0x20 part count, +0x24 first part,
           bone parents: u16[bones] at +0x10 (0xFFFF = root) [I]
  part     u32 pw[0] = size (next part = part + pw[0]), pw[2] data block offset, pw[3] qwc, pw[5]/pw[6] morph list,
           pw[7]/pw[8] list 1 (count, offset; u16 bone ids -> palette 0), pw[9]/pw[10] list 2 (pair ids -> palette 1),
           pw[11]/pw[12] VU destination of the lists, pw[13] UV-matrix index, +0x40 type
  data     VIF UNPACKs -> VU image (addresses & 0x3FF); qword 0 .z = end of header entries; entries (_, fmt, first, end)
           + qword of bone VU addresses; records of 4 qwords: pos int/16, normal int/4096, weights int/4096, uv int/4096;
           qword 1 .z/.w = strip index range, lane = VU address | 0x8000 (ADC: no triangle ends there)

usage:
  model_export.py ram <ram.bin[.gz]> --player N [--lod L] [--out DIR] [--frame png] [--overlay out.png]
  model_export.py ram <ram.bin[.gz]> --model 0xADDR [--out DIR]
  model_export.py afs <iso> --entry E [--lod L] [--out DIR]      (0_TEXT.AFS bundle of 5 LOD models)
Writes <name>.obj (bind pose and, with a RAM image, the posed mesh in render units) and <name>.gltf (skinned,
19-joint skeleton, bind pose). Game data: write only under work/ (never commit the output)."""
import argparse, base64, gzip, json, os, struct, sys
import numpy as np

# ------------------------------------------------------------------ input
class Mem:
    """byte source with absolute addresses: a 32 MiB RAM image, or one model blob at a fake base"""
    def __init__(self, b, base=0):
        self.b, self.base = b, base
    def u16(self, a): return struct.unpack_from('<H', self.b, a - self.base)[0]
    def u32(self, a): return struct.unpack_from('<I', self.b, a - self.base)[0]
    def f32s(self, a, n): return struct.unpack_from('<%df' % n, self.b, a - self.base)
    def mat(self, a): return np.array(self.f32s(a, 16), dtype=np.float64).reshape(4, 4)
    def raw(self, a, n): return self.b[a - self.base:a - self.base + n]

# ------------------------------------------------------------------ VIF UNPACK (port of unpackBlock)
def unpack_block(d):
    q = np.zeros((1024, 4), dtype=np.uint32)
    written = np.zeros(1024, dtype=bool)
    pos, cl, wl, mask = 0, 1, 1, 0
    while pos + 4 <= len(d):
        cmd = struct.unpack_from('<I', d, pos)[0]; pos += 4
        op, num, imm = (cmd >> 24) & 0x7F, (cmd >> 16) & 0xFF, cmd & 0xFFFF
        if op in (0x00, 0x05):
            continue
        if op == 0x01:
            cl, wl = imm & 0xFF, (imm >> 8) & 0xFF; continue
        if op == 0x20:
            mask = struct.unpack_from('<I', d, pos)[0]; pos += 4; continue
        if (op & 0x60) != 0x60:
            raise ValueError('VIF op %02x' % op)
        vn, vl, n = (op >> 2) & 3, op & 3, num or 256
        usn, msk = (imm >> 14) & 1, (op >> 4) & 1
        bits = (32, 16, 8)[vl]; comps = vn + 1
        nbytes = (comps * bits * n + 31) // 32 * 4
        src = d[pos:pos + nbytes]
        addr = imm & 0x3FF
        for k in range(n):
            a = (addr + (k // wl) * cl + (k % wl)) & 1023
            lanes = 4 if comps == 1 else comps
            for c in range(lanes):
                e = k * comps + (0 if comps == 1 else c)
                if bits == 32: v = struct.unpack_from('<I', src, e * 4)[0]
                elif bits == 16:
                    h = struct.unpack_from('<H', src, e * 2)[0]
                    v = h if usn else (h - 0x10000 if h & 0x8000 else h) & 0xFFFFFFFF
                else:
                    h = src[e]; v = h if usn else (h - 0x100 if h & 0x80 else h) & 0xFFFFFFFF
                if msk and ((mask >> (2 * c)) & 3) == 3:
                    continue
                q[a, c] = v
            written[a] = True
        pos += nbytes
    return q, written

def s32(x): return x - (1 << 32) if x & 0x80000000 else x

# ------------------------------------------------------------------ model
class Model:
    def __init__(self, m, addr):
        self.m, self.addr = m, addr
        w = [m.u32(addr + 4 * k) for k in range(16)]
        assert w[0] == 0xFFFF0003, 'not a model: %08x' % w[0]
        self.nb = w[3]
        self.bind = [m.mat(addr + w[2] + 64 * i) for i in range(self.nb)]
        self.parent = [m.u16(addr + w[4] + 2 * i) for i in range(self.nb)]
        self.parent = [-1 if p == 0xFFFF else p for p in self.parent]
        self.pairs = [(m.u16(addr + w[6] + 4 * i), m.u16(addr + w[6] + 4 * i + 2)) for i in range(w[5])]
        self.nparts, self.size = w[8], w[11]
        self.parts = []
        p = addr + w[9]
        for _ in range(self.nparts):
            self.parts.append(p)
            sz = m.u32(p)
            if sz == 0 or sz > 0x40000: break
            p += sz

    def part_mesh(self, p):
        """one part -> dict(verts=[(pos3 local, n3, uv2, [(slot, w)])], tris=[(a,b,c)], type, morph)"""
        m = self.m
        pw = [m.u32(p + 4 * k) for k in range(14)]
        q, wr = unpack_block(m.raw(p + pw[2], pw[3] * 16))
        # VU address of each matrix slot -> ('b', bone) | ('p', pair)
        slot = {}
        for lst, (n, lo, dst) in enumerate(((pw[7], pw[8], pw[11]), (pw[9], pw[10], pw[12]))):
            for i in range(n):
                slot[(dst + 4 * i) & 1023] = ('bp'[lst], m.u16(p + lo + 2 * i))
        ent_end = q[0, 2]
        recs = {}
        for e in range(2, ent_end, 2):
            fmt, first, end = q[e, 1], q[e, 2], q[e, 3]
            nbn = 1 if fmt == 14 else ((fmt & 6) >> 1) + 1
            mats = [slot.get(int(q[e + 1, i]), ('?', int(q[e + 1, i]))) for i in range(nbn)]
            for a in range(first, end, 4):
                P = [s32(int(q[a, i])) / 16.0 for i in range(3)]
                N = [s32(int(q[a + 1, i])) / 4096.0 for i in range(3)]
                W = [s32(int(q[a + 2, i])) / 4096.0 for i in range(4)] if nbn > 1 else [1.0, 0, 0, 0]
                UV = [s32(int(q[a + 3, i])) / 4096.0 for i in range(2)]
                recs[a] = (P, N, UV, [(mats[i], W[i]) for i in range(nbn)], fmt)
        tris, k, prev = [], 0, []
        for qq in range(q[1, 2], q[1, 3]):
            for lane in range(4):
                e = int(q[qq, lane]); a = e & 0x3FF
                prev.append(a)
                if len(prev) >= 3 and not (e & 0x8000):
                    a0, a1, a2 = prev[-3:]
                    tris.append((a1, a0, a2) if (k & 1) else (a0, a1, a2))
                k += 1
        return dict(recs=recs, tris=tris, type=m.raw(p + 0x40, 1)[0], morph=pw[5], uvmat=pw[13])

    def matrices_bind(self):
        """bind 'palette': bone b -> B_b; pair (a, b) -> B_a (a vertex on a pair is stored in a's frame) [I]"""
        return {('b', i): self.bind[i] for i in range(self.nb)} | {('p', i): self.bind[a] for i, (a, b) in enumerate(self.pairs)}

    def matrices_posed(self, pal):
        """pal: posed bone matrices (part instance +0x1C). Pair (a, b): B_a . B_b^-1 . M_b [I]"""
        d = {('b', i): pal[i] for i in range(self.nb)}
        for i, (a, b) in enumerate(self.pairs):
            d[('p', i)] = self.bind[a] @ np.linalg.inv(self.bind[b]) @ pal[b]
        return d

def skin(mesh, mats):
    out = {}
    for a, (P, N, UV, ws, fmt) in mesh['recs'].items():
        p = np.zeros(3); n = np.zeros(3)
        for key, w in ws:
            M = mats.get(key)
            if M is None: continue
            p += w * (np.array([*P, 1.0]) @ M)[:3]
            n += w * (np.array(N) @ M[:3, :3])
        out[a] = (p, n)
    return out

def joint_of(model, key):
    return key[1] if key[0] == 'b' else model.pairs[key[1]][1]

# ------------------------------------------------------------------ writers
def write_obj(path, meshes, posed):
    with open(path, 'w') as f:
        f.write('# PES6 model export (tools/model_export.py); game data: do not distribute\n')
        base = 1
        for pi, (mesh, xf) in enumerate(zip(meshes, posed)):
            idx = {}
            f.write('o part%03d_type%d%s\n' % (pi, mesh['type'], '_morph' if mesh['morph'] else ''))
            for a in sorted(mesh['recs']):
                p, n = xf[a]; uv = mesh['recs'][a][2]
                idx[a] = base + len(idx)
                f.write('v %.5f %.5f %.5f\nvn %.5f %.5f %.5f\nvt %.5f %.5f\n' % (*p, *n, uv[0], 1 - uv[1]))
            for t in mesh['tris']:
                if all(x in idx for x in t):
                    f.write('f %s\n' % ' '.join('%d/%d/%d' % (idx[x], idx[x], idx[x]) for x in t))
            base += len(idx)

def write_gltf(path, model, meshes):
    """skinned glTF 2.0, bind pose; joints = the model's bones (pairs folded onto their second bone)"""
    bufs, views, accs, prims = bytearray(), [], [], []
    def add(arr, comp, typ, target=None, minmax=False):
        nonlocal bufs
        while len(bufs) % 4: bufs += b'\0'
        b = arr.tobytes(); off = len(bufs); bufs += b
        v = dict(buffer=0, byteOffset=off, byteLength=len(b));
        if target: v['target'] = target
        views.append(v)
        a = dict(bufferView=len(views) - 1, componentType=comp, count=len(arr), type=typ)
        if minmax: a['min'] = arr.min(0).tolist(); a['max'] = arr.max(0).tolist()
        accs.append(a); return len(accs) - 1
    bindm = model.matrices_bind()
    for mesh in meshes:
        keys = sorted(mesh['recs']); idx = {a: i for i, a in enumerate(keys)}
        xf = skin(mesh, bindm)
        P = np.array([xf[a][0] for a in keys], np.float32)
        N = np.array([xf[a][1] for a in keys], np.float32)
        N /= np.maximum(np.linalg.norm(N, axis=1, keepdims=True), 1e-9)
        UV = np.array([mesh['recs'][a][2] for a in keys], np.float32)
        J = np.zeros((len(keys), 4), np.uint16); W = np.zeros((len(keys), 4), np.float32)
        for i, a in enumerate(keys):
            for k, (key, w) in enumerate(mesh['recs'][a][3][:4]):
                if key[0] in 'bp': J[i, k] = joint_of(model, key); W[i, k] = w
            s = W[i].sum(); W[i] = W[i] / s if s > 0 else [1, 0, 0, 0]
        T = np.array([[idx[x] for x in t] for t in mesh['tris'] if all(x in idx for x in t)], np.uint32).reshape(-1)
        if not len(T): continue
        prims.append(dict(attributes=dict(POSITION=add(P, 5126, 'VEC3', 34962, True), NORMAL=add(N, 5126, 'VEC3', 34962),
                                          TEXCOORD_0=add(UV, 5126, 'VEC2', 34962), JOINTS_0=add(J, 5123, 'VEC4', 34962),
                                          WEIGHTS_0=add(W, 5126, 'VEC4', 34962)), indices=add(T, 5125, 'SCALAR', 34963)))
    # skeleton: node i = bone i, local = B_i . B_parent^-1 (row-vector convention -> transpose for glTF column-major)
    nodes = []
    for i in range(model.nb):
        par = model.parent[i]
        L = model.bind[i] @ np.linalg.inv(model.bind[par]) if par >= 0 else model.bind[i]
        nodes.append(dict(name='bone%02d' % i, matrix=L.T.reshape(-1).tolist(),
                          children=[c for c in range(model.nb) if model.parent[c] == i]))
    ibm = np.array([np.linalg.inv(model.bind[i]).T for i in range(model.nb)], np.float32)
    ibm_acc = add(ibm.reshape(-1, 16), 5126, 'MAT4')
    roots = [i for i in range(model.nb) if model.parent[i] < 0]
    mesh_node = len(nodes)
    nodes.append(dict(name='mesh', mesh=0, skin=0))
    g = dict(asset=dict(version='2.0', generator='pes6-recomp tools/model_export.py'),
             scene=0, scenes=[dict(nodes=roots + [mesh_node])], nodes=nodes,
             meshes=[dict(primitives=prims)], skins=[dict(joints=list(range(model.nb)), inverseBindMatrices=ibm_acc)],
             accessors=accs, bufferViews=views,
             buffers=[dict(byteLength=len(bufs), uri='data:application/octet-stream;base64,' + base64.b64encode(bytes(bufs)).decode())])
    json.dump(g, open(path, 'w'))

# ------------------------------------------------------------------ overlay check (posed mesh on the captured frame)
def overlay(png_in, png_out, ram, world_tris):
    from PIL import Image, ImageDraw
    im = Image.open(png_in).convert('RGB'); d = ImageDraw.Draw(im, 'RGBA')
    M = ram.mat(0x3FB2B0); W, H = im.size
    def scr(p):
        q = np.array([p[0], p[1], p[2], 1.0]) @ M
        return ((q[0] / q[3] - 1792) * W / 512, (q[1] / q[3] - 1792) * H / 512)
    for t in world_tris:
        pts = [scr(p) for p in t]
        d.line(pts + [pts[0]], fill=(0, 255, 0, 110), width=1)
    im.save(png_out)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('src', choices=['ram', 'afs']); ap.add_argument('path')
    ap.add_argument('--player', type=int); ap.add_argument('--model', type=lambda s: int(s, 0))
    ap.add_argument('--lod', type=int, default=0); ap.add_argument('--entry', type=int)
    ap.add_argument('--out', default='.'); ap.add_argument('--frame'); ap.add_argument('--overlay')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    pal, root, ram = None, None, None
    if a.src == 'ram':
        b = (gzip.open if a.path.endswith('.gz') else open)(a.path, 'rb').read()
        ram = Mem(b, 0)
        if a.player is not None:
            pl = 0x58E5B0 + (a.player % 23) * 0x240
            obj = ram.u32(ram.u32(ram.u32(pl + 4)) + 0x10)
            maddr, inst = ram.u32(obj + 0x160 + 8 * a.lod), ram.u32(obj + 0x164 + 8 * a.lod)
            root = ram.mat(obj + 0x50)
            pa = ram.u32(inst + 0x1C)
            model = Model(ram, maddr)
            pal = [ram.mat(pa + 64 * i) for i in range(model.nb)]
            name = 'player%02d_lod%d' % (a.player, a.lod)
        else:
            model = Model(ram, a.model); name = 'model_%08x' % a.model
    else:
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        from afs import AFS; import konami
        _, blob = konami.unpack(AFS(a.path, '0_TEXT.AFS').read(a.entry))
        n = struct.unpack_from('<I', blob, 0)[0]
        off = struct.unpack_from('<%dI' % n, blob, 8)[a.lod]
        model = Model(Mem(blob, 0), off); name = 'afs%04d_lod%d' % (a.entry, a.lod)
    meshes = [model.part_mesh(p) for p in model.parts]
    nv = sum(len(m['recs']) for m in meshes); nt = sum(len(m['tris']) for m in meshes)
    fmts = {}
    for m in meshes:
        for r in m['recs'].values(): fmts[r[4]] = fmts.get(r[4], 0) + 1
    print('%s: model %x bones %d pairs %d parts %d verts %d tris %d formats %s morph parts %d types %s' % (
        name, model.addr, model.nb, len(model.pairs), len(meshes), nv, nt, dict(sorted(fmts.items())),
        sum(1 for m in meshes if m['morph']), sorted({m['type'] for m in meshes})))
    bindm = model.matrices_bind()
    write_obj(os.path.join(a.out, name + '_bind.obj'), meshes, [skin(m, bindm) for m in meshes])
    write_gltf(os.path.join(a.out, name + '.gltf'), model, meshes)
    if pal is not None:
        posedm = model.matrices_posed(pal)
        posed = [skin(m, posedm) for m in meshes]
        world = [{k: ((np.array([*p, 1.0]) @ root)[:3], n) for k, (p, n) in x.items()} for x in posed]
        write_obj(os.path.join(a.out, name + '_posed.obj'), meshes, world)
        if a.frame and a.overlay:
            tris = [[w[i][0] for i in t] for m, w in zip(meshes, world) for t in m['tris'] if all(i in w for i in t)]
            overlay(a.frame, a.overlay, ram, tris)
            print('overlay ->', a.overlay)

if __name__ == '__main__':
    main()
