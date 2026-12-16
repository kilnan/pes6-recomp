#!/usr/bin/env python3
"""Turn stock PS2Recomp output for one image into image-qualified unity sources.

usage: postprocess.py <project_root> <image> [--subset FILE] [--chunk N] [--ee-ram] [--ee-ram-pc] [--ee-ram-pc-all] [--ee-gpr-low] [--ee-reg-cache all|PC,...] [--ee-fpu]

Input : work/gen/<image>/raw/{func_*.cpp, register_functions.cpp, ps2_recompiled_functions.h}
Output: work/gen/<image>/src/<image>_functions.h     declarations inside namespace img_<image>
        work/gen/<image>/src/<image>_chunk_NNN.cpp   N function bodies per translation unit
        work/gen/<image>/src/<image>_entries.cpp     {guest address, host function} list + image registration

--subset FILE: one hex function start per line; only those functions are emitted. Functions left out but
referenced by a direct C++ fall-through get a stub that reports the missing address at run time.
"""
import sys, os, re, json, glob, argparse, shutil

ap = argparse.ArgumentParser()
ap.add_argument("root"); ap.add_argument("image"); ap.add_argument("--subset"); ap.add_argument("--chunk", type=int, default=48)
ap.add_argument("--ee-ram", action="store_true", help="use one bounds test for contiguous main RAM")
ap.add_argument("--ee-ram-pc", action="store_true", help="defer overwritten GPR load/store PCs until fallback (includes --ee-ram)")
ap.add_argument("--ee-ram-pc-all", action="store_true", help="extend --ee-ram-pc to simple FPR and VU0 transfers")
ap.add_argument("--ee-gpr-low", action="store_true", help="write only the low 64 bits for scalar GPR setters")
ap.add_argument("--ee-reg-cache", metavar="all|PC,...", help="cache scalar registers in selected hex function starts")
ap.add_argument("--ee-fpu", action="store_true", help="inline signed-zero results of scalar ADD/SUB/MUL")
a = ap.parse_args()
if a.ee_ram_pc_all:
    a.ee_ram_pc = True
if a.ee_ram_pc:
    from ee_cache import defer_ram_pc
    a.ee_ram = True
if a.ee_reg_cache is not None:
    from ee_cache import cache_registers
    try:
        cached = None if a.ee_reg_cache == "all" else {int(pc, 16) for pc in a.ee_reg_cache.split(",")}
    except ValueError:
        ap.error("--ee-reg-cache expects all or comma-separated hex function starts")
root, name = os.path.abspath(a.root), a.image
ns = "img_" + name
g = os.path.join(root, "work/gen", name)
raw, src = os.path.join(g, "raw"), os.path.join(g, "src")
os.makedirs(src, exist_ok=True)
cat = {im["name"]: im for im in json.load(open(os.path.join(root, "work/funcmaps/images.json")))["images"]}
im = cat[name]

subset = None
if a.subset:
    subset = {int(l, 16) for l in open(a.subset).read().split() if l.strip()}

files = {}
for p in glob.glob(os.path.join(raw, "func_*.cpp")):
    m = re.match(r"(func_[0-9a-f]+_0x([0-9a-f]+))\.cpp$", os.path.basename(p))
    if m:
        files[m.group(1)] = (int(m.group(2), 16), p)
# some functions are named differently (entry_...): fall back to parsing the header for every symbol
decls = re.findall(r"^void (\w+)\(uint8_t\* rdram, R5900Context\* ctx, PS2Runtime \*runtime\);", open(os.path.join(raw, "ps2_recompiled_functions.h")).read(), re.M)
by_sym_file = {}
for p in glob.glob(os.path.join(raw, "*.cpp")):
    b = os.path.basename(p)
    if b == "register_functions.cpp":
        continue
    by_sym_file[b[:-4]] = p

entries = []  # (addr, symbol)
for l in open(os.path.join(raw, "register_functions.cpp")):
    m = re.match(r"\s*g_ps2RecompiledFunctionTable\[\d+\] = (\w+); // 0x([0-9a-f]+)", l)
    if m:
        entries.append((int(m.group(2), 16), m.group(1)))
start_of = {}
for addr, sym in entries:
    m = re.match(r"func_[0-9a-f]+_0x([0-9a-f]+)$", sym)
    start_of[sym] = int(m.group(1), 16) if m else start_of.get(sym, addr)

def selected(sym):
    return subset is None or start_of.get(sym) in subset

_h = "#pragma once\n#include <cstdint>\nstruct R5900Context;\nclass PS2Runtime;\nnamespace %s {\n" % ns
_h += "".join("void %s(uint8_t* rdram, R5900Context* ctx, PS2Runtime *runtime);\n" % s for s in decls) + "}\n"
_hp = os.path.join(src, name + "_functions.h")
if not (os.path.exists(_hp) and open(_hp).read() == _h):
    open(_hp, "w").write(_h)

HEAD = ('#include <stdexcept>\n#include "ps2_runtime_macros.h"\n#include "ps2_runtime.h"\n#include "ps2_syscalls.h"\n'
        '#include "ps2_stubs.h"\n#include "%s_functions.h"\n' % name)
emit = sorted((start_of.get(s, 0), s) for s in decls if selected(s) and s in by_sym_file)
if a.ee_ram:
    HEAD += '#include "pes6_ee_ram.h"\n'

if a.ee_gpr_low:
    from ee_cache import scalar_stores
    HEAD += '#include "pes6_ee_gpr.h"\n'

if a.ee_reg_cache is not None and cached is not None:
    missing = cached - {addr for addr, _ in emit}
    if missing:
        ap.error("unknown or omitted function(s): " + ", ".join(map(hex, sorted(missing))))
if a.ee_fpu:
    HEAD += '#include "pes6_ee_fpu.h"\n'
    float_op = re.compile(r"\bFPU_(ADD|SUB|MUL)_S\(")

# Match the generic macros only. FAST_READ/WRITE for known addresses stay unchanged.
memory_op = re.compile(r"\b(READ|WRITE)(8|16|32|64|128)\(")
def fast_ram(m):
    bits = m.group(2)
    typ = "__m128i" if bits == "128" else f"uint{bits}_t"
    return f"pes6::ee::{m.group(1).lower()}<{typ}>(rdram, ctx, runtime, "

referenced = set()
# Chunks are keyed by guest address (16 KB buckets) and only rewritten when their content changes, so adding a
# function to the subset recompiles one translation unit instead of all of them.
buckets = {}
for addr, s in emit:
    buckets.setdefault(addr >> 14, []).append(s)
keep = set()
def write_if_changed(path, text):
    keep.add(os.path.basename(path))
    if os.path.exists(path) and open(path).read() == text:
        return
    open(path, "w").write(text)
for b, syms_ in sorted(buckets.items()):
    parts = [HEAD + "namespace %s {\n" % ns]
    for s in syms_:
        body = open(by_sym_file[s]).read()
        body = "\n".join(l for l in body.split("\n") if not l.startswith("#include"))
        body = re.sub(r"#ifdef PS2_FUNCTION_LOG_TRACKER\s*\n#endif\n", "", body)
        referenced.update(re.findall(r"\b(\w+)\(rdram, ctx, runtime\);", body))
        # A tail jump (`j func`) comes out of the stock recompiler as a direct C++ call, which bypasses
        # PS2Runtime::replaceFunction: SDK handlers, overlay hooks and probes never see calls that arrive this
        # way (PES6's own sceSifAllocIopHeap ran instead of the runtime's, so its sound driver got a 0-byte
        # IOP buffer). Route tail jumps to a function start through the dispatch table instead.
        body = re.sub(r"(ctx->pc = 0x([0-9A-Fa-f]+)u;\n\s*)(\w+)\(rdram, ctx, runtime\); return;",
                      lambda m: (m.group(1) + "runtime->lookupFunction(0x%su)(rdram, ctx, runtime); return;" % m.group(2))
                      if start_of.get(m.group(3)) == int(m.group(2), 16) else m.group(0), body)
        if a.ee_reg_cache is not None and (cached is None or start_of.get(s) in cached):
            body = cache_registers(body)
        if a.ee_ram_pc:
            body = defer_ram_pc(body, include_fp=a.ee_ram_pc_all)
        if a.ee_gpr_low:
            body = scalar_stores(body)
        if a.ee_fpu:
            body = float_op.sub(lambda m: f"pes6::ee::{m[1].lower()}(", body)
        if a.ee_ram:
            body = memory_op.sub(fast_ram, body)
        parts.append(body + "\n")
    parts.append("}\n")
    write_if_changed(os.path.join(src, "%s_chunk_%05x.cpp" % (name, b)), "".join(parts))
nchunks = len(buckets)

emitted = {s for _, s in emit}
stubs = sorted(s for s in referenced if s in set(decls) and s not in emitted)
with open(os.path.join(src, name + "_entries.cpp"), "w") as o:
    o.write('#include "ps2_runtime.h"\n#include "pes6_images.h"\n#include "%s_functions.h"\n' % name)
    o.write("namespace %s {\n" % ns)
    for s in stubs:
        o.write("void %s(uint8_t* rdram, R5900Context* ctx, PS2Runtime *runtime) { pes6::missingDirect(rdram, ctx, runtime, 0x%xu, \"%s\"); }\n" % (s, start_of.get(s, 0), name))
    o.write("static const pes6::ImageEntry k_entries[] = {\n")
    n = 0
    for addr, sym in entries:
        if sym in emitted:
            o.write("    {0x%xu, %s},\n" % (addr, sym)); n += 1
    if n == 0:
        o.write("    {0u, nullptr},\n")
    o.write("};\n}\n")
    load, end = im["load"], im["bss"][1]
    o.write("static const pes6::ImageRegistrar k_reg_%s({\"%s\", %du, 0x%xu, 0x%xu, 0x%xu, 0x%xu, %s::k_entries, %du, %du, %du});\n" %
            (name, name, im["mw_id"], load, end, im["text"][0], im["text"][1], ns, n, len(emit), len(decls)))
keep.update({name + "_functions.h", name + "_entries.cpp"})
for f in os.listdir(src):
    if f not in keep:
        os.remove(os.path.join(src, f))
print("%s: %d/%d functions in %d chunks, %d table entries, %d fall-through stubs" % (name, len(emit), len(decls), nchunks, n, len(stubs)))
