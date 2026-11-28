#!/usr/bin/env python3
"""Coverage report of the read-only scene inventory (PES6_SCENE, docs/NATIVE_PORT.md 2.17).

usage: scene_report.py <scene.txt> [<attrib.txt>]

scene.txt (pes6_native.cpp): F/D/P lines per vblank (camera + lights, Pes6Model_Draw calls, model parts).
attrib.txt (optional, PES6_ATTRIB over the same window): GS primitives per tagged part and untagged ones, so the report
can say which share of what the GS draws is covered by the inventory and by the native layer.
"""
import sys, collections, statistics

CAT = {0x1826c8: 'campo/stadio/folla', 0x17bcec: 'palla', 0x17b4f0: 'ombre', 0x17bb70: 'giocatori',
       0x142860: 'giocatori (teste/volti)', 0x144470: 'giocatori'}


def cat_of(ra_outer, ra_draw):
    if ra_draw == 0x142e88:
        return 'ombre'
    return CAT.get(ra_outer, 'altro 3D (%x)' % ra_outer)


def main():
    scene, attrib = sys.argv[1], (sys.argv[2] if len(sys.argv) > 2 else None)
    frames = {}
    draws = {}
    parts = []  # (vb, draw, part, type, flags, data, qwc, n20, n28, n36, pal, off, a3, native)
    for line in open(scene):
        f = line.split()
        if not f:
            continue
        if f[0] == 'F':
            frames[int(f[1])] = (f[2], f[6], f[7])
        elif f[0] == 'D':
            draws[(int(f[1]), int(f[2]))] = (int(f[3], 16), int(f[4], 16), int(f[5], 16), int(f[6], 16))
        elif f[0] == 'P':
            parts.append((int(f[1]), int(f[2]), int(f[3], 16), int(f[4]), int(f[5]), int(f[6], 16), int(f[7]), int(f[8]), int(f[9]),
                          int(f[10]), int(f[11], 16), int(f[12]), int(f[13], 16), int(f[14]), int(f[15], 16), int(f[16], 16), int(f[17], 16)))
    vbs = sorted(frames)
    drawn = sorted({p[0] for p in parts})
    print(f'finestra: {len(vbs)} vblank, {len(drawn)} con parti 3D')
    per = collections.defaultdict(lambda: collections.Counter())
    for (vb, d), (model, rad, rao, mat) in draws.items():
        per[vb]['draw'] += 1
    for p in parts:
        per[p[0]]['part'] += 1
        per[p[0]]['native'] += p[13]
    med = lambda k: statistics.median(per[v][k] for v in drawn)
    print(f'per immagine (mediana): Pes6Model_Draw {med("draw"):.0f}, parti {med("part"):.0f}, preparate dal layer nativo {med("native"):.0f}')

    # categories
    catc = collections.defaultdict(lambda: collections.Counter())
    models = collections.defaultdict(set)
    def pcat(p):
        if p[1] == 0:
            return cat_of(p[15], 0), p[14]
        model, rad, rao, mat = draws.get((p[0], p[1]), (0, 0, 0, 0))
        return cat_of(rao, rad), model
    for p in parts:
        c, model = pcat(p)
        catc[c]['part'] += 1
        catc[c]['native'] += p[13]
        catc[c]['bones'] += p[8] + p[9]
        models[c].add(model)
    n = max(len(drawn), 1)
    print('\nper categoria (parti per immagine, % preparate dal layer nativo, ossa medie per parte, modelli distinti):')
    for c, k in sorted(catc.items(), key=lambda x: -x[1]['part']):
        print(f'  {c:28s} {k["part"] / n:7.1f}  {100 * k["native"] / max(k["part"], 1):5.1f}%  {k["bones"] / max(k["part"], 1):5.1f}  {len(models[c])}')
    nonnat = collections.Counter()
    for p in parts:
        if not p[13]:
            nonnat[(p[3], p[4])] += 1
    print('  parti non preparate per (tipo, flag):', ', '.join(f'{t}/{fl}: {v / n:.1f}' for (t, fl), v in nonnat.most_common(8)))

    # residency
    blocks = {}
    for p in parts:
        blocks[p[5]] = p[6] * 16
    pals = {p[10] for p in parts}
    bones = [p[8] + p[9] for p in parts]
    print(f'\nresidenza: {len(blocks)} blocchi dati distinti, {sum(blocks.values()) / 1024:.0f} KB in totale; '
          f'blocchi per immagine (mediana) {statistics.median(len({p[5] for p in parts if p[0] == v}) for v in drawn):.0f}; '
          f'palette distinte {len(pals)}; ossa per parte max {max(bones) if bones else 0}, mediana {statistics.median(bones) if bones else 0}')
    cams = {frames[v][0] for v in vbs}
    lights = {frames[v][2] for v in vbs}
    print(f'camera: {len(cams)} matrici w2v distinte su {len(vbs)} vblank; luci: {len(lights)} blocchi distinti')

    if not attrib:
        return
    # GS primitives: tagged parts (R lines by seq) and untagged (O lines)
    seqpart = {}
    rprims = collections.Counter()
    other = collections.Counter()
    for line in open(attrib):
        f = line.split()
        if not f:
            continue
        if f[0] == 'P':
            seqpart[int(f[1])] = (int(f[2]), int(f[4], 16))
        elif f[0] == 'R':
            rprims[int(f[1])] += int(f[5])
        elif f[0] == 'O' and int(f[1]) in frames:  # untagged work of the window's vblanks (vb 0 = before it)
            other[int(f[1])] += int(f[5])
    natset = collections.defaultdict(list)
    for p in parts:
        natset[(p[0], p[2])].append(p[13])
    tagged = sum(v for s_, v in rprims.items() if s_ in seqpart and seqpart[s_][0] in frames)
    untag = sum(other.values())
    nat_prims = 0
    cat_prims = collections.Counter()
    pdraw = {}
    pobj = {}
    for p in parts:
        pobj.setdefault((p[0], p[2]), p)
    for seq, pr in rprims.items():
        if seq not in seqpart or seqpart[seq][0] not in frames:
            continue
        vb, part = seqpart[seq]
        pp = pobj.get((vb, part))
        cat_prims[pcat(pp)[0] if pp else 'senza inventario'] += pr
    for seq in rprims:
        if seq in seqpart and seqpart[seq][0] not in frames:
            pass
        if any(natset.get((vb, part), [])):
            nat_prims += pr
    total = tagged + untag
    print(f'\nprimitive GS nella finestra: {total}; dentro le parti dell\'inventario {100 * tagged / max(total, 1):.1f}%, '
          f'fuori (2D, upload, setup) {100 * untag / max(total, 1):.1f}%')
    print('  per categoria:', ', '.join(f'{c} {100 * v / max(total, 1):.1f}%' for c, v in cat_prims.most_common()))
    print(f'  nota: le parti preparate dal layer nativo saltano il VU1, quindi le loro primitive non risultano nelle righe R '
          f'(contate qui: {nat_prims}); vedi la colonna "native" per la copertura in parti')


if __name__ == '__main__':
    main()
