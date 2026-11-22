#!/usr/bin/env python3
"""Run the stock PS2Recomp recompiler once per image (resident ELF + each code overlay).
usage: recompile_images.py <project_root> [image ...]
Reads work/funcmaps/{images.json,<image>.csv}; writes work/gen/<image>/{image.elf,config.toml,run.log,raw/*.cpp}."""
import sys, os, json, subprocess, re, shutil
sys.path.insert(0, os.path.dirname(__file__))
from mk_image_elf import wrap
root = os.path.abspath(sys.argv[1])
want = set(sys.argv[2:])
cat = json.load(open(os.path.join(root, "work/funcmaps/images.json")))
exe = os.path.join(root, "work/ps2recomp-build/ps2xRecomp/ps2_recomp")
summary = []
for im in cat["images"]:
    if not im["code"] or (want and im["name"] not in want):
        continue
    n = im["name"]
    g = os.path.join(root, "work/gen", n)
    raw = os.path.join(g, "raw")
    shutil.rmtree(raw, ignore_errors=True)
    os.makedirs(raw)
    if n == "main":
        elf = os.path.join(root, "elf/SLES_542.03")
    else:
        src = os.path.join(root, "work/overlays", "%02d_%s.ovl" % (im["mw_id"], n))
        elf = os.path.join(g, "image.elf")
        open(elf, "wb").write(wrap(open(src, "rb").read()))
    cfg = os.path.join(g, "config.toml")
    open(cfg, "w").write('[general]\ninput = "%s"\nghidra_output = "%s"\noutput = "%s"\nsingle_file_output = false\n'
                         'low_memory_mode = true\noutput_worker_threads = 2\nstubs = []\nskip = []\n' %
                         (elf, os.path.join(root, "work/funcmaps", n + ".csv"), raw))
    r = subprocess.run(["nice", "-n", "10", exe, cfg], capture_output=True, text=True)
    log = r.stdout + r.stderr
    open(os.path.join(g, "run.log"), "w").write(log)
    def num(p):
        m = re.search(p, log)
        return int(m.group(1)) if m else -1
    row = dict(image=n, rc=r.returncode, functions=num(r"Generated functions: (\d+)"), entrypoints=num(r"Additional entrypoints: (\d+)"),
               unhandled=num(r"Unhandled instructions: (\d+)"), indirect_fallback_funcs=num(r"Indirect fallback promotions: (\d+)"),
               decode_failures=num(r"decode failures: (\d+)"),
               cpp_mb=round(sum(os.path.getsize(os.path.join(raw, f)) for f in os.listdir(raw)) / 1e6, 1))
    summary.append(row)
    print(row, flush=True)
json.dump(summary, open(os.path.join(root, "work/gen/recompile_summary.json"), "w"), indent=1)
