#!/usr/bin/env python3
"""Function maps for the resident ELF and every code overlay, plus cross-image validation.

usage: funcmaps.py <SLES_542.03> <overlay_dir> <out_dir> [--inventory <pes6decomp checkout>]

Outputs in <out_dir>:
  <image>.csv          name,start,end,size   (the CSV format PS2Recomp reads as `ghidra_output`)
  images.json          image catalogue (load address, text/data/bss ranges, slot)
  validation.json/.md  coverage and cross-image call/pointer validation

Sources of function starts, in this order (provenance kept per start):
  inv   = pes6decomp progress/report.json + config/overlays/*/functions.csv (addresses only; used as
          LOCAL INPUT DATA, never copied into this repo -- its licence is unclear)
  jal   = target of a `jal` located in the same image
  ret   = first non-zero word after `jr ra` + delay slot
  xjal  = target of a `jal`/`j` from ANOTHER image, accepted only if it also looks like a function head
          (previous non-zero code is a `jr ra`+delay / unconditional `j`+delay, or it is the text start)
"""
import sys, os, struct, json, csv, glob, collections, argparse

MAIN_BASE, MAIN_OFF, MAIN_FSZ = 0x100000, 0x800, 0x2e9780
# 0x371180..0x372AE0 inside the "text" is SDK data: library ident strings, tables and the kernel-mode
# code blobs (linked for 0x8007xxxx) that libkernl copies into kernel RAM. Not EE user code.
MAIN_TEXT = (0x100000, 0x371180)
SLOT_TABLE, OVL_TABLE, N_SLOTS, N_OVL = 0x3e7300, 0x3a88a0, 14, 38
NETWORK = {"netlib", "lobby", "connect", "https", "ime"}


def load_images(elf, ovdir):
    d = open(elf, "rb").read()[MAIN_OFF:MAIN_OFF + MAIN_FSZ]
    rd = lambda a, n: struct.unpack_from("<%dI" % n, d, a - MAIN_BASE)
    slots = rd(SLOT_TABLE, N_SLOTS)
    tab = [rd(OVL_TABLE + 8 * i, 2) for i in range(N_OVL)]
    imgs = [dict(name="main", index=0, slot=0, load=MAIN_BASE, bytes=d, text=MAIN_TEXT,
                 data=(MAIN_TEXT[1], MAIN_BASE + MAIN_FSZ), bss=(MAIN_BASE + MAIN_FSZ, 0x61f800), mw_id=0, code=True)]
    by_id = {}
    for p in sorted(glob.glob(os.path.join(ovdir, "*.ovl"))):
        b = open(p, "rb").read()
        _, oid, addr, tsz, dsz, bsz, si, sie = struct.unpack_from("<4sIIIIIII", b, 0)
        by_id[oid] = (b[0x20:0x40].split(b"\0")[0].decode()[:-4], b, addr, tsz, dsz, bsz, si, sie)
    # overlay index (the number the game passes to the overlay manager) -> file; join through AFS order
    # is done in tools/module_table.py; here we join on load address + name via the MW id list.
    afs_names = {}  # afs index -> mw id, from modules.tsv
    for l in open(os.path.join(ovdir, "modules.tsv")).read().split("\n")[1:]:
        if l:
            f = l.split("\t")
            afs_names[int(f[2])] = int(f[0])
    seen = set()
    for idx, (fid, slot) in enumerate(tab):
        if idx == 0 or fid >> 16 != 4:
            continue
        oid = afs_names[fid & 0xffff]
        if oid in seen:
            continue  # ime.ovl is listed twice (idx 35 and 36)
        seen.add(oid)
        name, b, addr, tsz, dsz, bsz, si, sie = by_id[oid]
        assert addr == slots[slot]
        code = tsz > 0xc0
        loaded = 0x40 + tsz + dsz  # header(0x40) + text(incl. 0x40 pad) + data == file bytes actually used
        imgs.append(dict(name=name, index=idx, slot=slot, load=addr, bytes=b, mw_id=oid, afs=fid & 0xffff,
                         # The file maps 1:1 at addr; the 0x40-byte MWo3 header field tsz counts from addr + 0x40,
                         # so text ends (and data starts) at addr + 0x40 + tsz. Ending it at addr + tsz cut the last
                         # 0x40 bytes of code off every overlay (bootset: the epilogue at 0x8F9A44 was never built).
                         text=(addr + 0x80, addr + 0x40 + tsz) if code else (addr + 0x80, addr + 0x80),
                         data=(addr + 0x40 + tsz, addr + loaded), bss=(addr + loaded, addr + loaded + bsz),
                         static_init=(si, sie), code=code))
    return imgs, slots


def words(img):
    b = img["bytes"]
    return struct.unpack("<%dI" % (len(b) // 4), b[:len(b) & ~3])


def is_head(w, i, i0):
    """does word index i look like the first instruction of a function?"""
    if i == i0:
        return True
    j = i - 1
    while j > i0 and w[j] == 0:
        j -= 1
    # j = last non-zero word before i; a function end is [jr ra | j target] + delay slot
    for k in (j, j - 1):
        if k >= i0 and k + 2 <= i and (w[k] == 0x03e00008 or w[k] >> 26 == 2):  # i must lie past the delay slot
            # the delay slot must be k+1 and everything between k+1 and i must be padding
            if all(w[m] == 0 for m in range(k + 2, i)):
                return True
    return False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("elf"); ap.add_argument("ovdir"); ap.add_argument("out")
    ap.add_argument("--inventory")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    imgs, slots = load_images(a.elf, a.ovdir)
    code_imgs = [im for im in imgs if im["code"]]
    W = {im["name"]: words(im) for im in imgs}

    # ---- inventory (local input data only) ----
    inv = collections.defaultdict(set)
    if a.inventory:
        r = json.load(open(os.path.join(a.inventory, "progress", "report.json")))
        for u in r["units"]:
            top = u["name"].split("/")[0]
            if top in ("overlays", "auxiliary"):
                continue
            for f in u.get("functions", []):
                inv["main"].add(int(f["metadata"]["virtual_address"]))
        for p in glob.glob(os.path.join(a.inventory, "config", "overlays", "*", "functions.csv")):
            nm = os.path.basename(os.path.dirname(p))
            for row in csv.DictReader(open(p)):
                inv[nm].add(int(row["address"], 16))

    # every value that looks like a stored code address, in any image
    ptr_refs = set()
    for im in imgs:
        w = W[im["name"]]
        ptr_refs.update(x for x in w if 0x100000 <= x < 0xd40000 and x & 3 == 0)
        for i in range(len(w) - 1):
            x, y = w[i], w[i + 1]
            if x >> 26 == 0x0f and y >> 26 in (0x09, 0x0d) and ((y >> 21) & 31) == ((x >> 16) & 31):
                lo16 = y & 0xffff
                ptr_refs.add((((x & 0xffff) << 16) + (lo16 - 0x10000 if (lo16 & 0x8000 and y >> 26 == 9) else lo16)) & 0xffffffff)

    starts = {}  # image -> {addr: provenance set}
    jals = {}    # image -> list of (site, target, is_call)
    for im in code_imgs:
        w, base = W[im["name"]], im["load"]
        lo, hi = im["text"]
        i0, i1 = (lo - base) // 4, (hi - base) // 4
        st = collections.defaultdict(set)
        st[lo].add("textstart") if im["name"] != "main" else st[0x100008].add("entry")
        js = []
        for i in range(i0, i1):
            x = w[i]
            if x == 0x03e00008:
                j = i + 2
                while j < i1 and w[j] == 0:
                    j += 1
                if j < i1:
                    st[base + 4 * j].add("ret")
            op = x >> 26
            if op in (2, 3):
                t = (x & 0x3ffffff) << 2
                js.append((base + 4 * i, t, op == 3))
                if op == 3 and lo <= t < hi:
                    st[t].add("jal")
        ninv = 0
        for s in inv.get(im["name"], ()):
            if lo <= s < hi:
                st[s].add("inv"); ninv += 1
        if ninv > 0.5 * len(st):
            # A real inventory exists for this image: drop starts whose ONLY evidence is "follows a jr ra".
            # GCC library code has several `jr ra` per function, and some functions begin in the delay slot
            # of a preceding one-instruction function; both make that heuristic split real functions.
            # Exception: keep it when something holds its address (a data word or a lui+addiu/ori constant in
            # any image): callbacks, thread entries and handlers are never reached by `jal`.
            for s in [s for s, p in st.items() if p == {"ret"}]:
                if s in ptr_refs:
                    st[s] = {"ret", "ptr"}
                else:
                    del st[s]
        starts[im["name"]] = st
        jals[im["name"]] = js

    def images_at(addr):
        return [im for im in code_imgs if im["text"][0] <= addr < im["text"][1]]

    # ---- cross-image targets: accept as start when it looks like a head ----
    for im in code_imgs:
        for site, t, call in jals[im["name"]]:
            cands = images_at(t)
            for tim in cands:
                if tim is im or t in starts[tim["name"]]:
                    continue
                w = W[tim["name"]]
                if call and len(cands) == 1 and w[(t - tim["load"]) // 4] != 0:
                    starts[tim["name"]][t].add("xjal")  # unique candidate: a jal target is an entry by definition
                elif is_head(w, (t - tim["load"]) // 4, (tim["text"][0] - tim["load"]) // 4):
                    starts[tim["name"]][t].add("xjal")

    # ---- starts that are the continuation of the previous function ----
    # A start whose only evidence is "follows a jr ra" (kept because something holds its address, or because the
    # image has no inventory) is not a function when a conditional branch of the code before it, back to the previous
    # start, lands at or after it: GCC/newlib code with a `jr ra` in the middle (logf 0x119770 returns early at 0x1199B8
    # and branches on to 0x1199C0). Split there, the recompiled function ends with `pc = 0x1199C0; return` and every
    # call returns through the scheduler (docs/REWRITE.md §10). Applied until nothing changes.
    def branch_target(x, site):
        op = x >> 26
        rt = (x >> 16) & 31
        rs = (x >> 21) & 31
        cond = op in (4, 5, 6, 7, 20, 21, 22, 23) or (op == 1 and rt in (0, 1, 2, 3, 16, 17, 18, 19)) or \
            (op in (17, 18) and rs == 8)
        if not cond:
            return None
        off = x & 0xffff
        off = off - 0x10000 if off & 0x8000 else off
        return site + 4 + 4 * off
    merged = {}
    for im in code_imgs:
        st = starts[im["name"]]
        w, base = W[im["name"]], im["load"]
        lo, hi = im["text"]
        keep = ("inv", "jal", "xjal", "textstart", "entry")
        n = 0
        changed = True
        while changed:
            changed = False
            s_sorted = sorted(st)
            for k in range(1, len(s_sorted)):
                cur = s_sorted[k]
                if st[cur] & set(keep):
                    continue
                prev, nxt = s_sorted[k - 1], (s_sorted[k + 1] if k + 1 < len(s_sorted) else hi)
                hit = False
                for site in range(prev, cur, 4):
                    t = branch_target(w[(site - base) // 4], site)
                    if t is not None and cur <= t < nxt:
                        hit = True
                        break
                if hit:
                    del st[cur]
                    n += 1
                    changed = True
                    break
        merged[im["name"]] = n

    # ---- validation of every jal / j ----
    val = {}
    for im in code_imgs:
        st = starts[im["name"]]
        lo, hi = im["text"]
        c = collections.Counter()
        bad = []
        amb = collections.Counter()
        for site, t, call in jals[im["name"]]:
            if not call and lo <= t < hi:
                c["j_intra_image"] += 1          # ordinary long branch or tail call inside the image
                if t in st: c["j_intra_to_start(tailcall)"] += 1
                continue
            kind = "jal" if call else "j"
            if lo <= t < hi:
                c["%s_own" % kind] += 1
                if t not in st:
                    c["own_not_start"] += 1; bad.append((site, t, "own, not a start"))
                continue
            cands = images_at(t)
            if not cands:
                c["%s_outside_any_text" % kind] += 1; bad.append((site, t, "outside all text"))
                continue
            ok = [x for x in cands if t in starts[x["name"]]]
            tgt = "main" if cands[0]["name"] == "main" else "overlay"
            c["%s_to_%s" % (kind, tgt)] += 1
            if not ok:
                c["cross_no_start"] += 1; bad.append((site, t, "in text of %s, not a start" % ",".join(x["name"] for x in cands)))
            elif len(ok) > 1:
                c["cross_ambiguous(>1 image has a start there)"] += 1
                amb[",".join(sorted(x["name"] for x in ok))] += 1
        val[im["name"]] = dict(counts=dict(c), bad=[("0x%08x" % s, "0x%08x" % t, why) for s, t, why in bad[:40]],
                               bad_total=len(bad), ambiguous_sets=dict(amb.most_common(8)))

    # ---- function pointers in data, and lui/addiu-materialised code addresses ----
    all_starts = collections.defaultdict(list)
    for im in code_imgs:
        for s in starts[im["name"]]:
            all_starts[s].append(im["name"])
    ptr = {}
    for im in imgs:
        w, base = W[im["name"]], im["load"]
        d0, d1 = (im["data"][0] - base) // 4, min(len(w), (im["data"][1] - base) // 4)
        c = collections.Counter()
        for i in range(d0, d1):
            x = w[i]
            if x in all_starts and x & 3 == 0:
                tgt = all_starts[x]
                if tgt == ["main"]: c["data_ptr_to_main"] += 1
                elif im["name"] in tgt: c["data_ptr_to_own_overlay"] += 1
                else: c["data_ptr_to_other_overlay"] += 1
        if im["code"]:
            t0, t1 = (im["text"][0] - base) // 4, (im["text"][1] - base) // 4
            for i in range(t0, t1 - 1):
                x, y = w[i], w[i + 1]
                if x >> 26 == 0x0f and y >> 26 in (0x09, 0x0d) and ((y >> 21) & 31) == ((x >> 16) & 31):
                    hi16, lo16 = x & 0xffff, y & 0xffff
                    v = ((hi16 << 16) + (lo16 - 0x10000 if (lo16 & 0x8000 and y >> 26 == 9) else lo16)) & 0xffffffff
                    if v in all_starts:
                        tgt = all_starts[v]
                        if tgt == ["main"]: c["code_const_to_main"] += 1
                        elif im["name"] in tgt: c["code_const_to_own_overlay"] += 1
                        else: c["code_const_to_other_overlay"] += 1
        ptr[im["name"]] = dict(c)

    # ---- write maps ----
    cov = {}
    for im in code_imgs:
        st = starts[im["name"]]
        w, base = W[im["name"]], im["load"]
        lo, hi = im["text"]
        s = sorted(st)
        prov = collections.Counter()
        covered = 0
        with open(os.path.join(a.out, im["name"] + ".csv"), "w") as o:
            o.write("name,start,end,size\n")
            for x, y in zip(s, s[1:] + [hi]):
                e = (y - base) // 4
                while e > (x - base) // 4 and w[e - 1] == 0:
                    e -= 1
                end = base + 4 * e
                if end <= x:
                    continue
                o.write("func_%08x,0x%08x,0x%08x,%d\n" % (x, x, end, end - x))
                covered += end - x
                p = st[x]
                prov["inv" if "inv" in p else "jal" if "jal" in p else "xjal" if "xjal" in p else "ptr" if "ptr" in p else "ret" if "ret" in p else "entry"] += 1
        nz = sum(4 for i in range((lo - base) // 4, (hi - base) // 4) if w[i])
        iv = {x for x in inv.get(im["name"], ()) if lo <= x < hi}
        cov[im["name"]] = dict(text_bytes=hi - lo, nonzero_bytes=nz, covered_bytes=covered, functions=len(s),
                               provenance=dict(prov), inventory_starts=len(iv), inventory_missing_from_heuristics=
                               len([x for x in iv if not (st[x] - {"inv"})]),
                               heuristic_only=len([x for x in s if "inv" not in st[x]]) if iv else None)
    cat = [dict(name=im["name"], index=im["index"], slot=im["slot"], load=im["load"], text=im["text"], data=im["data"],
                bss=im["bss"], code=im["code"], mw_id=im["mw_id"], afs=im.get("afs"), static_init=im.get("static_init"),
                network=im["name"] in NETWORK, file_bytes=len(im["bytes"])) for im in imgs]
    json.dump(dict(slots=list(slots), images=cat), open(os.path.join(a.out, "images.json"), "w"), indent=1)
    json.dump(dict(coverage=cov, calls=val, pointers=ptr, merged_continuations=merged), open(os.path.join(a.out, "validation.json"), "w"), indent=1)
    with open(os.path.join(a.out, "validation.md"), "w") as o:
        o.write("| image | slot | text bytes | functions | from inventory | heuristic only | covered | jal own | jal->main | jal->overlay | bad targets | ambiguous | data ptrs own/other/main |\n|---|---|---|---|---|---|---|---|---|---|---|---|---|\n")
        for im in code_imgs:
            n = im["name"]; c = cov[n]; v = val[n]["counts"]; p = ptr[n]
            o.write("| %s | %d | %d | %d | %s | %s | %.1f%% | %d | %d | %d | %d | %d | %d/%d/%d |\n" % (
                n, im["slot"], c["text_bytes"], c["functions"], c["inventory_starts"] or "-",
                c["heuristic_only"] if c["heuristic_only"] is not None else "all", 100.0 * c["covered_bytes"] / max(1, c["text_bytes"]),
                v.get("jal_own", 0), v.get("jal_to_main", 0), v.get("jal_to_overlay", 0), val[n]["bad_total"],
                v.get("cross_ambiguous(>1 image has a start there)", 0),
                p.get("data_ptr_to_own_overlay", 0), p.get("data_ptr_to_other_overlay", 0), p.get("data_ptr_to_main", 0)))
        dp = [x for x in imgs if not x["code"]]
        o.write("\nData-only images with pointers into code: " + ", ".join("%s %s" % (x["name"], ptr[x["name"]]) for x in dp if ptr[x["name"]]) + "\n")
    print(open(os.path.join(a.out, "validation.md")).read())


if __name__ == "__main__":
    main()
