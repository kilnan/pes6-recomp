"""Conservative scalar forwarding for PS2Recomp's straight-line C++ output."""
import re

# Whitelist the complete statements and operand vocabulary. In particular a
# memory macro, a label, a vector read or even an unknown line ends the scope.
_REGISTER = r'(?:[12]?[0-9]|3[01])'
_GPR = re.compile(rf'GPR_([US](?:32|64))\(ctx, ({_REGISTER})\)')
_FPR = re.compile(rf'ctx->f\[({_REGISTER})\]')
_SET = re.compile(rf'SET_GPR_([US]32|ZE32|[US]64)\(ctx, ({_REGISTER}), (.+)\);')
_FLOAT = re.compile(rf'ctx->f\[({_REGISTER})\] = (.+);')
_PC = re.compile(r'ctx->pc = 0x[0-9A-Fa-f]+u;')
_SCALAR = re.compile(
    r'(?:\b(?:ADD32|SUB32|SLL32|SRL32|SRA32|u?int(?:8|16|32|64)_t|'
    r'FPU_(?:ADD|SUB|MUL|MOV|ABS|NEG)_S|(?:0x[\da-fA-F]+|\d+)[uUlL]*)\b|'
    r'<<|>>|==|!=|<=|>=|[ (),+*~&|^<>?:-])+')
_TYPES = {'U32': 'uint32_t', 'S32': 'int32_t', 'U64': 'uint64_t', 'S64': 'int64_t'}


def _assignment(stmt):
    if match := _SET.fullmatch(stmt):
        kind, index, rhs = match.groups()
        if index == '0':  # the stock setter skips evaluation altogether
            return None
        dest = 'g' + index
    elif match := _FLOAT.fullmatch(stmt):
        index, rhs = match.groups()
        kind, dest = 'float', 'f' + index
    else:
        return None
    masked = _FPR.sub('0', _GPR.sub('0', rhs))
    if not _SCALAR.fullmatch(masked) or '++' in rhs or '--' in rhs:
        return None
    return dest, kind, rhs


def _emit(block):
    """Read from ctx until the first definition, then use the latest local."""
    if len(block) < 2:
        return [line for line, _ in block]
    dirty = {}
    out = []
    reused = False

    def gpr(match):
        nonlocal reused
        kind, index = match.groups()
        key = 'g' + index
        if key not in dirty:
            return match[0]
        reused = True
        return f'static_cast<{_TYPES[kind]}>(ee_{key})'

    def fpr(match):
        nonlocal reused
        key = 'f' + match[1]
        if key not in dirty:
            return match[0]
        reused = True
        return 'ee_' + key

    for line, assignment in block:
        if not assignment:
            out.append(line)
            continue
        dest, kind, rhs = assignment
        rhs = _FPR.sub(fpr, _GPR.sub(gpr, rhs))
        if kind in ('S32', 'U32'):
            # Both stock setters sign-extend. Only ZE32 zero-extends.
            rhs = f'static_cast<int32_t>({rhs})'
        elif kind == 'ZE32':
            rhs = f'static_cast<uint32_t>({rhs})'
        prefix = ''
        if dest in dirty:
            reused = True
        else:
            prefix = 'float ' if kind == 'float' else 'uint64_t '
        dirty[dest] = None
        out.append(f'{prefix}ee_{dest} = {rhs};')

    if not reused:
        return [line for line, _ in block]
    for key in dirty:
        if key.startswith('g'):
            # Use the runtime's low-lane insertion, preserving all upper bits.
            out.append(f'SET_GPR_U64(ctx, {key[1:]}, ee_{key});')
        else:
            out.append(f'ctx->f[{key[1:]}] = ee_{key};')
    return ['{'] + ['    ' + line for line in out] + ['}']


def cache_registers(body):
    result, block = [], []
    indent = ''

    def flush():
        if block:
            result.extend(indent + line for line in _emit(block))
            block.clear()

    for line in body.split('\n'):
        stmt = line.lstrip()
        pad = line[:len(line) - len(stmt)]
        if pad != indent:
            flush()
            indent = pad
        if block and (stmt.startswith('// 0x') or _PC.fullmatch(stmt)):
            block.append((stmt, None))
        elif op := _assignment(stmt):
            block.append((stmt, op))
        else:
            flush()
            result.append(line)
    flush()
    return '\n'.join(result)


# Leave r0 alone. The stock setter does not even evaluate its value expression.
# Only replace stand-alone setters with a known, nonzero destination. The
# operand stays in place, including nested memory macros and vector extracts.
_LOW_WRITE = re.compile(r'^(?P<pad>[ \t]*)SET_GPR_(U32|S32|ZE32|U64|S64)\(ctx, ([1-9]|[12][0-9]|3[01]), ', re.M)
_NARROW = {'U32': 'int32_t', 'S32': 'int32_t', 'ZE32': 'uint32_t', 'U64': 'int64_t', 'S64': 'int64_t'}


def scalar_stores(body):
    return _LOW_WRITE.sub(lambda m: f'{m[1]}pes6::ee::setLow<{_NARROW[m[2]]}>(ctx, {m[3]}, ', body)


# A simple load/store cannot observe the current PC on the direct RAM path.
# Require the next statement to overwrite it, without a label, delay-slot
# setup, branch or checkpoint in between. A sequence of matches is also
# safe: every slow access publishes its own PC, and the final store remains.
_BEFORE_PC = re.compile(
    r'^(?P<pad>[ \t]*)ctx->pc = (?P<pc>0x[0-9a-fA-F]{1,8}u);\n'
    r'(?P=pad)(?P<stmt>[^\n]+)\n'
    r'(?=(?:(?P=pad)// 0x[^\n\\]*\n)?(?P=pad)ctx->pc = 0x[0-9a-fA-F]+u;$)', re.M)
_ADDR = rf'ADD32\(GPR_U32\(ctx, {_REGISTER}\), [0-9]+\)'
_QUAD_ADDR = rf'\({_ADDR} & ~0xFu\)'
_RAM_ADDR = rf'(?:{_ADDR}|{_QUAD_ADDR})'
_WIDTH = r'(?:8|16|32|64|128)'

# Match the entire instruction, capturing just the memory call. Keep the
# original bit copies and casts around FPR/VU0 transfers, including f0/vf0.
# An unknown statement, even inside the braces, may observe the current PC.
_GPR_TRANSFERS = (
    re.compile(rf'SET_GPR_(?:[US]32|ZE32|[US]64|VEC)\(ctx, (?:[1-9]|[12][0-9]|3[01]), '
               rf'(?:\(u?int{_WIDTH}_t\))?(READ{_WIDTH}\({_RAM_ADDR}\))\);'),
    re.compile(rf'(WRITE{_WIDTH}\({_RAM_ADDR}, (?:\(u?int{_WIDTH}_t\))?GPR_(?:U32|U64|VEC)\(ctx, {_REGISTER}\)\));'),
)
_ALL_TRANSFERS = _GPR_TRANSFERS + (
    re.compile(rf'\{{ uint32_t bits = (READ32\({_ADDR}\)); float f; '
               rf'std::memcpy\(&f, &bits, sizeof\(f\)\); ctx->f\[{_REGISTER}\] = f; \}}'),
    re.compile(rf'\{{ float f = ctx->f\[{_REGISTER}\]; uint32_t bits; '
               rf'std::memcpy\(&bits, &f, sizeof\(bits\)\); (WRITE32\({_ADDR}, bits\)); \}}'),
    re.compile(rf'ctx->vu0_vf\[{_REGISTER}\] = _mm_castsi128_ps\((READ128\({_QUAD_ADDR}\))\);'),
    re.compile(rf'(WRITE128\({_QUAD_ADDR}, _mm_castps_si128\(ctx->vu0_vf\[{_REGISTER}\]\)\));'),
)


def defer_ram_pc(body, *, include_fp=False):
    """Add the fault PC to recognized RAM operands before lowering READ/WRITE."""
    transfers = _ALL_TRANSFERS if include_fp else _GPR_TRANSFERS

    def fold(m):
        stmt = m['stmt']
        if int(m['pc'][:-1], 16) == 0:
            return m[0]  # 0 means the PC is already stored
        for pattern in transfers:
            if access := pattern.fullmatch(stmt):
                pos = access.end(1) - 1  # immediately before READ/WRITE's closing ')'
                return f"{m['pad']}{stmt[:pos]}, {m['pc']}{stmt[pos:]}\n"
        return m[0]

    return _BEFORE_PC.sub(fold, body)
