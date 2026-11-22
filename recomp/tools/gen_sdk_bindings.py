#!/usr/bin/env python3
"""Generate work/gen/sdk_bindings.inc: {guest address, runtime HLE handler} for Sony SDK functions.

Names come from a LOCAL pes6decomp checkout (config/symbol_addrs.txt; used as input data only, nothing is
copied into this repository) intersected with the handlers the PS2Recomp runtime actually implements
(PS2_SYSCALL_LIST / PS2_STUB_LIST in ps2_call_list.h). A policy file decides which bindings are active.
usage: gen_sdk_bindings.py <project_root>"""
import sys, os, re
root = os.path.abspath(sys.argv[1])
syms = {}
p = os.path.join(root, "ext/pes6decomp/config/symbol_addrs.txt")
if os.path.exists(p):
    for l in open(p):
        m = re.match(r"(\w+) = 0x([0-9A-Fa-f]+); // type:func", l)
        if m:
            syms[m.group(1)] = int(m.group(2), 16)
# our own identifications (committed, with evidence); they are bound unless the policy says "off"
extra = set()
for l in open(os.path.join(root, "recomp/harness/sdk_extra_bindings.txt")):
    l = l.split("#")[0].split()
    if len(l) >= 2:
        syms[l[0]] = int(l[1], 16); extra.add(l[0])
cl = open(os.path.join(root, "ext/PS2Recomp/ps2xRuntime/include/ps2_call_list.h")).read()
i_sys, i_stub, i_test = cl.index("PS2_SYSCALL_LIST"), cl.index("PS2_STUB_LIST"), cl.index("PS2_TEST_HOOK_LIST")
sysc = set(re.findall(r"X\((\w+)\)", cl[i_sys:i_stub]))
stub = set(re.findall(r"X\((\w+)\)", cl[i_stub:i_test]))
policy = {}
pp = os.path.join(root, "recomp/harness/sdk_bindings.policy")
for l in open(pp):
    l = l.split("#")[0].strip()
    if l:
        k, v = l.split()
        policy[k] = v
out = []
rep = []
for name, addr in sorted(syms.items(), key=lambda x: x[1]):
    n = name[1:] if name.startswith("_") and name[1:] in (sysc | stub) else name
    if n in sysc or n in stub:
        mode = policy.get(name, "hle" if name in extra else policy.get("*", "off"))
        rep.append("%-28s 0x%08x %-8s %s" % (name, addr, "syscall" if n in sysc else "stub", mode))
        if mode == "hle":
            out.append('    {0x%08Xu, %s::%s, "%s"},' % (addr, "ps2_syscalls" if n in sysc else "ps2_stubs", n, name))
os.makedirs(os.path.join(root, "work/gen"), exist_ok=True)
open(os.path.join(root, "work/gen/sdk_bindings.inc"), "w").write("\n".join(out) + "\n")
open(os.path.join(root, "work/gen/sdk_bindings_report.txt"), "w").write("\n".join(rep) + "\n")
print("%d named SDK functions known, %d have a runtime handler, %d bound" % (len(syms), len(rep), len(out)))
