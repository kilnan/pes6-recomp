#!/usr/bin/env python3
"""Translate the GS pixel pipeline shared by the hardware GS backends (gs_hw_shader_common.h + the fill rule of
gs_fill_rule.h, a C subset written for MSL/GLSL) into WGSL for the WebGPU GS device (docs/WEB_PORT.md).

The C subset: structs, functions with scalar/struct parameters, local declarations, if/else, return, ternaries,
casts written as calls (uint(x)). The output keeps names; the prelude (web/page/gs_webgpu.js) provides
VRAM_LD32/TEX_LD32/VRAM_ST32/VRAM_ST16/VRAM_ST8/VRAM_NIB/SWZ_LD/ST_LD/CLUT_LD/STG_LD8/REC_LD, GS_SWZ_OFF and the
GSW_*/GSK_*/GSF_* constants.

usage: gs_wgsl.py <PS2Recomp root> <out.wgsl> [--topleft]"""
import os, re, subprocess, sys

ROOT, OUT = sys.argv[1], sys.argv[2]
TOPLEFT = "--topleft" in sys.argv
common_h = open(os.path.join(ROOT, "ps2xRuntime/src/lib/gs/hw/gs_hw_shader_common.h")).read()
common = common_h.split('R"GSHW(', 1)[1].split(')GSHW"', 1)[0]
fill_h = open(os.path.join(ROOT, "ps2xRuntime/include/runtime/gs/gs_fill_rule.h")).read()
m = re.search(r"#define GS_FILL_RULE_SOURCE\(INL\)(.*?)\n\nnamespace", fill_h, re.S)
fill = m.group(1).replace("\\\n", "\n").replace("INL ", "INLINE ")

src = fill + "\n" + common
cpp_defs = ["-DINLINE=", "-DRES_DECL=", "-DRES="]
if TOPLEFT:
    cpp_defs.append("-DGS_FILL_TOPLEFT=1")
pre = subprocess.run(["clang", "-E", "-P", "-x", "c", "-"] + cpp_defs, input=src, capture_output=True, text=True, check=True).stdout

# ---------------------------------------------------------------- tokens
TOK = re.compile(r"\s*(?:(\d+\.\d*(?:[eE][-+]?\d+)?f?|\d*\.\d+(?:[eE][-+]?\d+)?f?|\d+[eE][-+]?\d+f?|0[xX][0-9a-fA-F]+[uU]?|\d+[uU]?)"
                 r"|([A-Za-z_]\w*)|(<<=|>>=|\+=|-=|\*=|/=|&=|\|=|\^=|<<|>>|<=|>=|==|!=|&&|\|\||\+\+|--|[-+*/%&|^~!<>=?:;,.(){}\[\]]))")


def tokenize(s):
    out, pos = [], 0
    s = s.rstrip()
    while pos < len(s):
        mt = TOK.match(s, pos)
        if not mt or mt.end() == pos:
            raise SyntaxError(f"bad char at {s[pos:pos + 40]!r}")
        out.append(next(g for g in mt.groups() if g is not None))
        pos = mt.end()
    return out


TYPES = {"uint": "u32", "int": "i32", "float": "f32", "bool": "bool", "float2": "vec2<f32>", "void": None}
STRUCTS = set()
RESERVED = {"as", "target", "filter", "sample", "ref", "type", "self", "move", "meta", "mod", "module", "new", "null",
            "of", "pass", "set", "shared", "static", "std", "super", "this", "union", "use", "using", "where", "with",
            "active", "auto", "cast", "match", "precise", "priv", "pub", "smooth", "unorm", "snorm", "patch", "layout"}


def wtype(t):
    if t in TYPES:
        return TYPES[t]
    if t in STRUCTS:
        return t
    raise SyntaxError("unknown type " + t)


def is_type(t):
    return t in TYPES or t in STRUCTS


def ident(t):
    return t + "_" if t in RESERVED else t


# ---------------------------------------------------------------- expressions (token lists -> WGSL text)
def split_top(toks, sep):
    parts, depth, cur = [], 0, []
    for t in toks:
        if t in ("(", "["):
            depth += 1
        elif t in (")", "]"):
            depth -= 1
        if t == sep and depth == 0:
            parts.append(cur); cur = []
        else:
            cur.append(t)
    parts.append(cur)
    return parts


def par(e):
    """parenthesize an argument with < or > in it (WGSL would read `a < b, c > d` as a template list)"""
    return f"({e})" if re.search(r"[<>]", e.replace("<<", "").replace(">>", "")) and not (e.startswith("(") and e.endswith(")")) else e


def expr(toks):
    """Translate one expression (no top-level commas)."""
    # ternary at top level: cond ? a : b (right associative)
    depth, q = 0, -1
    for i, t in enumerate(toks):
        if t in ("(", "["):
            depth += 1
        elif t in (")", "]"):
            depth -= 1
        elif t == "?" and depth == 0:
            q = i
            break
    if q >= 0:
        depth, nest, c = 0, 0, -1
        for i in range(q + 1, len(toks)):
            t = toks[i]
            if t in ("(", "["):
                depth += 1
            elif t in (")", "]"):
                depth -= 1
            elif depth == 0 and t == "?":
                nest += 1
            elif depth == 0 and t == ":":
                if nest == 0:
                    c = i
                    break
                nest -= 1
        cond, a, b = toks[:q], toks[q + 1:c], toks[c + 1:]
        return f"select({par(expr(b))}, {par(expr(a))}, {par(expr(cond))})"
    out = []
    i = 0
    while i < len(toks):
        t = toks[i]
        if t == "(":
            # find matching paren, translate inside (may be a call's argument list)
            depth, j = 0, i
            while True:
                if toks[j] == "(":
                    depth += 1
                elif toks[j] == ")":
                    depth -= 1
                    if depth == 0:
                        break
                j += 1
            inner = toks[i + 1:j]
            args = [par(expr(a)) for a in split_top(inner, ",")] if inner else []
            out.append("(" + ", ".join(args) + ")")
            i = j + 1
            continue
        if re.match(r"^[\d.]", t):
            if t.endswith("f") and not t.lower().startswith("0x"):
                t = t[:-1]
            if t.endswith("U"):
                t = t[:-1] + "u"
            out.append(t)
        elif t in TYPES and i + 1 < len(toks) and toks[i + 1] == "(":
            out.append(TYPES[t])
        elif re.match(r"^[A-Za-z_]", t):
            out.append(ident(t))
        else:
            out.append(t)
        i += 1
    s = ""
    for k, t in enumerate(out):
        if k and (re.match(r"^\w", t) and re.search(r"\w$", s)):
            s += " "
        elif k and t not in ("(", ")", ".", ",") and not s.endswith(("(", ".")) and not (t.startswith("(") and re.search(r"[\w>]$", s)):
            s += " "
        s += t
    s = re.sub(r"\s*\.\s*", ".", s)
    s = re.sub(r"(\d)\.(\w)", lambda mm: mm.group(0), s)
    return s


# ---------------------------------------------------------------- statements
class P:
    def __init__(self, toks):
        self.t, self.i = toks, 0

    def peek(self, k=0):
        return self.t[self.i + k] if self.i + k < len(self.t) else None

    def take(self, want=None):
        t = self.t[self.i]
        if want is not None and t != want:
            raise SyntaxError(f"expected {want} got {t} near {' '.join(self.t[self.i - 5:self.i + 5])}")
        self.i += 1
        return t

    def until(self, stop):
        """tokens up to (not including) top-level `stop`"""
        out, depth = [], 0
        while True:
            t = self.peek()
            if depth == 0 and t == stop:
                break
            if t in ("(", "["):
                depth += 1
            elif t in (")", "]"):
                depth -= 1
            out.append(self.take())
        return out


def block(p, ind, assigned):
    p.take("{")
    lines = []
    while p.peek() != "}":
        lines += stmt(p, ind, assigned)
    p.take("}")
    return lines


def body_of(p, ind, assigned):
    if p.peek() == "{":
        return block(p, ind, assigned)
    return stmt(p, ind, assigned)


def stmt(p, ind, assigned):
    pad = "    " * ind
    t = p.peek()
    if t == "{":
        return [pad + "{"] + block(p, ind + 1, assigned) + [pad + "}"]
    if t == "if":
        p.take(); p.take("(")
        cond = p.until(")")
        p.take(")")
        lines = [f"{pad}if ({expr(cond)}) {{"] + body_of(p, ind + 1, assigned)
        while p.peek() == "else":
            p.take()
            if p.peek() == "if":
                p.take(); p.take("(")
                cond = p.until(")")
                p.take(")")
                lines += [f"{pad}}} else if ({expr(cond)}) {{"] + body_of(p, ind + 1, assigned)
            else:
                lines += [f"{pad}}} else {{"] + body_of(p, ind + 1, assigned)
                break
        return lines + [pad + "}"]
    if t == "return":
        p.take()
        e = p.until(";")
        p.take(";")
        return [pad + ("return;" if not e else f"return {expr(e)};")]
    if is_type(t) and re.match(r"^[A-Za-z_]", p.peek(1) or "") and p.peek(2) in ("=", ";", ","):
        ty = wtype(p.take())
        decl = p.until(";")
        p.take(";")
        out = []
        for part in split_top(decl, ","):
            name = ident(part[0])
            if len(part) > 1:
                out.append(f"{pad}var {name}: {ty} = {expr(part[2:])};")
            else:
                out.append(f"{pad}var {name}: {ty};")
        return out
    e = p.until(";")
    p.take(";")
    # assignment target (for parameter copies)
    for k, tk in enumerate(e):
        if tk in ("=", "+=", "-=", "*=", "/=", "&=", "|=", "^=", "<<=", ">>="):
            if k >= 1:
                assigned.add(e[0])
            lhs, rhs = e[:k], e[k + 1:]
            return [f"{pad}{expr(lhs)} {tk} {expr(rhs)};"]
        if tk in ("(", "?"):
            break
    if len(e) == 2 and e[1] in ("++", "--"):
        assigned.add(e[0])
        return [f"{pad}{ident(e[0])}{e[1]};"]
    return [f"{pad}{expr(e)};"]


def translate(text):
    p = P(tokenize(text))
    out = []
    while p.peek() is not None:
        if p.peek() == "struct":
            p.take()
            name = p.take()
            STRUCTS.add(name)
            p.take("{")
            fields = []
            while p.peek() != "}":
                ty = wtype(p.take())
                names = p.until(";")
                p.take(";")
                for part in split_top(names, ","):
                    fields.append(f"    {ident(part[0])}: {ty},")
            p.take("}")
            p.take(";")
            out.append(f"struct {name} {{\n" + "\n".join(fields) + "\n}")
            continue
        ret = p.take()
        name = p.take()
        p.take("(")
        params = []
        while p.peek() != ")":
            ty = p.take()
            pn = p.take()
            params.append((wtype(ty), pn))
            if p.peek() == ",":
                p.take()
        p.take(")")
        assigned = set()
        body = block(p, 1, assigned)
        plist, copies = [], []
        for ty, pn in params:
            if pn in assigned:
                plist.append(f"{ident(pn)}_in: {ty}")
                copies.append(f"    var {ident(pn)}: {ty} = {ident(pn)}_in;")
            else:
                plist.append(f"{ident(pn)}: {ty}")
        rt = wtype(ret)
        sig = f"fn {name}({', '.join(plist)})" + (f" -> {rt}" if rt else "")
        out.append(sig + " {\n" + "\n".join(copies + body) + "\n}")
    return "\n\n".join(out) + "\n"


header = ("// Generated by web/tools/gs_wgsl.py from gs_hw_shader_common.h and gs_fill_rule.h"
          + (" (GS_FILL_TOPLEFT)" if TOPLEFT else "") + ". Do not edit.\n\n")
open(OUT, "w").write(header + translate(pre))
print(f"{OUT}: {len(STRUCTS)} structs")
