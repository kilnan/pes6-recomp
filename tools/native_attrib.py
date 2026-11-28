#!/usr/bin/env python3
"""Per-frame object map from a PES6_ATTRIB file (docs/NATIVE_PORT.md).

usage: native_attrib.py <attrib.txt> [--frames N] [--by caller|model] [--ball-radius R]

Groups the tagged model parts by draw call site (outermost caller + Pes6Model_Draw caller) and prints, per drawn frame
(median over the window): parts, VU1 runs, primitives, pixels, VU1 ms (VU1 + the GS submits it kicked), GS submit ms,
plus the untagged rest ("other": 2D draw lists, textures, everything not built by 0x1435B0).
Instances whose matrix translation is within R render units of the ball position of that vblank are marked "ball?".
"""
import sys, statistics, collections, argparse, math

PROG = ['10', '60', '70', '90', 'D0', 'E0', '130', '140', '150', 'other', 'MSCNT']


def progs(mask):
    return '+'.join(p for i, p in enumerate(PROG) if mask >> i & 1)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('file')
    ap.add_argument('--by', default='caller', choices=['caller', 'model'])
    ap.add_argument('--ball-radius', type=float, default=12.0)
    ap.add_argument('--top', type=int, default=40)
    a = ap.parse_args()

    parts = {}
    res = {}
    other = collections.defaultdict(lambda: [0, 0, 0, 0, 0, 0])
    ball = {}
    for line in open(a.file, errors='replace'):
        f = line.split()
        if not f:
            continue
        if f[0] == 'P' and len(f) >= 17:
            seq = int(f[1])
            parts[seq] = dict(vb=int(f[2]), model=f[3], part=f[4], type=int(f[5]), flags=int(f[6]), ra_draw=f[7],
                              ra_outer=f[8], ra_part=f[9], n20=int(f[10]), n28=int(f[11]), n36=int(f[12]), matrix=f[13],
                              t=(float(f[14]), float(f[15]), float(f[16])))
        elif f[0] == 'R' and len(f) >= 8:
            seq = int(f[1])
            res[seq] = dict(vu=int(f[2]), mscal=int(f[3]), mask=int(f[4], 16), prims=int(f[5]), gs=int(f[6]),
                            area=int(f[7]))
        elif f[0] == 'O' and len(f) >= 8:
            o = other[int(f[1])]
            o[0] += int(f[2]); o[1] += int(f[3]); o[2] |= int(f[4], 16); o[3] += int(f[5]); o[4] += int(f[6]); o[5] += int(f[7])
        elif f[0] == 'B':
            ball[int(f[1])] = tuple(map(float, f[2:5]))

    # drawn frames = distinct vb of the parts
    frames = sorted({p['vb'] for p in parts.values()})
    if not frames:
        print('no tagged parts')
        return
    # per (group key, frame) sums
    per = collections.defaultdict(lambda: collections.defaultdict(lambda: [0, 0, 0, 0, 0, 0, 0]))
    info = {}
    missing = 0
    for seq, p in parts.items():
        r = res.get(seq)
        if r is None:
            missing += 1
            continue
        key = (p['ra_outer'], p['ra_draw']) if a.by == 'caller' else (p['ra_outer'], p['model'])
        b = ball.get(p['vb']) or ball.get(p['vb'] - 1)
        isball = b is not None and math.dist(b, p['t']) < a.ball_radius
        s = per[key][p['vb']]
        s[0] += 1; s[1] += r['mscal']; s[2] += r['prims']; s[3] += r['area']; s[4] += r['vu']; s[5] += r['gs']; s[6] += isball
        inf = info.setdefault(key, dict(models=set(), types=collections.Counter(), mask=0, verts=0, n=0))
        inf['models'].add(p['model']); inf['types'][p['type']] += 1; inf['mask'] |= r['mask']; inf['verts'] += p['n28'] + p['n36']; inf['n'] += 1

    nf = len(frames)
    rows = []
    for key, byf in per.items():
        def med(i):
            return statistics.median([byf.get(fr, [0] * 7)[i] for fr in frames])
        tot = [sum(v[i] for v in byf.values()) / nf for i in range(7)]
        rows.append((tot[4], key, tot, med(2), byf))
    rows.sort(key=lambda r: -r[0])

    # other: per drawn frame, sum the vblanks of that frame (frames are 1-2 vblanks apart)
    ovb = sorted(v for v in other if frames[0] <= v <= frames[-1] + 1)
    o_tot = [sum(other[v][i] for v in ovb) / nf for i in (0, 1, 3, 4, 5)] if ovb else [0] * 5
    o_mask = 0
    for v in ovb:
        o_mask |= other[v][2]
    allvu = sum(r[2][4] for r in rows) + o_tot[0]
    allgs = sum(r[2][5] for r in rows) + o_tot[3]
    allpr = sum(r[2][2] for r in rows) + o_tot[2]
    print(f'{a.file}: {nf} drawn frames (vb {frames[0]}..{frames[-1]}), {len(parts)} parts, {missing} without result')
    print(f'per drawn frame: VU1 {allvu/1e6:.2f} ms, GS submit {allgs/1e6:.2f} ms, {allpr:.0f} primitives')
    print()
    hdr = f"{'outer ra':>8} {'draw ra':>8} {'mdl':>4} {'parts':>6} {'mscal':>6} {'prims':>7} {'kpx':>7} {'VU1 ms':>7} {'%VU':>5} {'GS ms':>6} {'ball?':>5}  types / programs"
    print(hdr)
    for tvu, key, tot, mprims, byf in rows[:a.top]:
        inf = info[key]
        types = ','.join(f'{t}x{c}' for t, c in sorted(inf['types'].items()))
        print(f"{key[0]:>8} {key[1]:>8} {len(inf['models']):>4} {tot[0]:>6.1f} {tot[1]:>6.1f} {tot[2]:>7.0f} {tot[3]/1000:>7.1f} "
              f"{tot[4]/1e6:>7.3f} {100*tot[4]/max(allvu,1):>5.1f} {tot[5]/1e6:>6.3f} {tot[6]:>5.1f}  {types} / {progs(inf['mask'])}")
    print(f"{'other':>17} {'':>4} {'':>6} {o_tot[1]:>6.1f} {o_tot[2]:>7.0f} {o_tot[4]/1000:>7.1f} {o_tot[0]/1e6:>7.3f} "
          f"{100*o_tot[0]/max(allvu,1):>5.1f} {o_tot[3]/1e6:>6.3f}        {progs(o_mask)}")


if __name__ == '__main__':
    main()
