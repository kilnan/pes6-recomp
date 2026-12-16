"""Generator regressions. Run with python3 recomp/tools/test_ee_cache.py."""
import unittest

from ee_cache import cache_registers, defer_ram_pc, scalar_stores


class RegisterCache(unittest.TestCase):
    chain = ('SET_GPR_U32(ctx, 1, 0x80000000u);\n'
             'ctx->pc = 0x100u;\n'
             'SET_GPR_ZE32(ctx, 1, ADD32(GPR_U32(ctx, 1), 1));')

    def test_extensions(self):
        result = cache_registers(self.chain)
        self.assertIn('uint64_t ee_g1 = static_cast<int32_t>(0x80000000u);', result)
        self.assertIn('ee_g1 = static_cast<uint32_t>(ADD32(static_cast<uint32_t>(ee_g1), 1));', result)
        self.assertEqual(result.count('SET_GPR_U64(ctx, 1, ee_g1);'), 1)
        self.assertEqual(result.count('ctx->pc = 0x100u;'), 1)

    def test_barriers(self):
        cached = cache_registers(self.chain)
        for stmt in ('label_10:', 'return;', 'goto label_10;', 'runtime->eeCheckpointDue();',
                     'call(rdram, ctx, runtime);', 'ctx->in_delay_slot = true;',
                     'SET_GPR_U32(ctx, 0, READ32(1));', 'SET_GPR_U32(ctx, 1, READ32(2));',
                     'SET_GPR_VEC(ctx, 1, GPR_VEC(ctx, 3));', 'WRITE8(2, GPR_U32(ctx, 1));',
                     'ctx->f[0] = FPU_DIV_S(ctx->f[1], ctx->f[2]);',
                     'SET_GPR_U64(ctx, 1, unknown(ctx));', 'ctx->f[0] = ctx->f_acc;'):
            with self.subTest(stmt):
                self.assertEqual(cache_registers('\n'.join([self.chain, stmt, self.chain])),
                                 '\n'.join([cached, stmt, cached]))

    def test_fpr_zero_is_writable(self):
        body = ('ctx->f[0] = FPU_MUL_S(ctx->f[0], ctx->f[1]);\n'
                'ctx->f[3] = FPU_SUB_S(ctx->f[0], ctx->f[2]);')
        result = cache_registers(body)
        self.assertIn('float ee_f0 = FPU_MUL_S(ctx->f[0], ctx->f[1]);', result)
        self.assertIn('FPU_SUB_S(ee_f0, ctx->f[2])', result)
        self.assertIn('ctx->f[0] = ee_f0;', result)


class ScalarStores(unittest.TestCase):
    def test_widths_and_operand(self):
        for kind, narrow in [('S32', 'int32_t'), ('U32', 'int32_t'), ('ZE32', 'uint32_t'),
                             ('S64', 'int64_t'), ('U64', 'int64_t')]:
            operand = 'READ32(ADD32(GPR_U32(ctx, 31), 8))'
            stmt = f'    SET_GPR_{kind}(ctx, 31, {operand});'
            self.assertEqual(scalar_stores(stmt), f'    pes6::ee::setLow<{narrow}>(ctx, 31, {operand});')

    def test_skipped(self):
        for stmt in ('SET_GPR_U32(ctx, 0, READ32(1));', 'SET_GPR_VEC(ctx, 1, vec);',
                     'SET_GPR_S32(ctx, reg, v);', '// SET_GPR_U64(ctx, 1, x);',
                     'SET_GPR_S64(ctx, 32, v);', 'SET_GPR_S64(other, 3, v);'):
            self.assertEqual(scalar_stores(stmt), stmt)

    def test_cache_writeback(self):
        result = scalar_stores(cache_registers(RegisterCache.chain))
        self.assertIn('pes6::ee::setLow<int64_t>(ctx, 1, ee_g1);', result)
        self.assertNotIn('SET_GPR_', result)


class DeferredPC(unittest.TestCase):
    load = 'SET_GPR_S32(ctx, 2, (int32_t)READ32(ADD32(GPR_U32(ctx, 4), 16)));'
    store = 'WRITE128((ADD32(GPR_U32(ctx, 29), 0) & ~0xFu), GPR_VEC(ctx, 16));'

    def test_float_and_vector_transfer(self):
        addr = 'ADD32(GPR_U32(ctx, 31), 4294967292)'
        quad = f'({addr} & ~0xFu)'
        for reg in (0, 1, 31):
            statements = (
                ('{ uint32_t bits = READ32(' + addr + '@); float f; '
                 'std::memcpy(&f, &bits, sizeof(f)); ctx->f[' + str(reg) + '] = f; }'),
                ('{ float f = ctx->f[' + str(reg) + ']; uint32_t bits; '
                 'std::memcpy(&bits, &f, sizeof(bits)); WRITE32(' + addr + ', bits@); }'),
                f'ctx->vu0_vf[{reg}] = _mm_castsi128_ps(READ128({quad}@));',
                f'WRITE128({quad}, _mm_castps_si128(ctx->vu0_vf[{reg}])@);',
            )
            for stmt in statements:
                body = '    ctx->pc = 0x104u;\n    ' + stmt.replace('@', '') + '\n    ctx->pc = 0x108u;'
                with self.subTest(stmt=stmt):
                    self.assertEqual(defer_ram_pc(body), body)
                    expected = '    ' + stmt.replace('@', ', 0x104u') + '\n    ctx->pc = 0x108u;'
                    self.assertEqual(defer_ram_pc(body, include_fp=True), expected)

    def test_transfer_side_effects(self):
        addr = 'ADD32(GPR_U32(ctx, 5), 16)'
        load = ('{ uint32_t bits = READ32(' + addr + '); float f; '
                'std::memcpy(&f, &bits, sizeof(f)); ctx->f[0] = f; }')
        vec = f'ctx->vu0_vf[7] = _mm_castsi128_ps(READ128(({addr} & ~0xFu)));'
        for stmt in (load.replace('float f;', 'trace(ctx); float f;'), load.replace('[0]', '[32]'),
                     vec.replace(addr, 'next(ctx)'), vec.replace('[7]', '[i++]'),
                     vec.replace('~0xFu', 'mask'), vec + ' trace(ctx);', load + '\nlabel_108:'):
            body = f'ctx->pc = 0x104u;\n{stmt}\nctx->pc = 0x108u;'
            with self.subTest(stmt=stmt):
                self.assertEqual(defer_ram_pc(body, include_fp=True), body)

    def test_adjacent(self):
        body = ('    ctx->pc = 0x100u;\n    ' + self.load +
                '\n    // 0x104: save\n    ctx->pc = 0x104u;\n    ' + self.store +
                '\n    ctx->pc = 0x108u;\n    return;')
        self.assertEqual(defer_ram_pc(body),
                         '    SET_GPR_S32(ctx, 2, (int32_t)READ32(ADD32(GPR_U32(ctx, 4), 16), 0x100u));\n'
                         '    // 0x104: save\n'
                         '    WRITE128((ADD32(GPR_U32(ctx, 29), 0) & ~0xFu), GPR_VEC(ctx, 16), 0x104u);\n'
                         '    ctx->pc = 0x108u;\n    return;')

    def test_mixed_chain(self):
        addr = 'ADD32(GPR_U32(ctx, 5), 16)'
        vec = f'ctx->vu0_vf[7] = _mm_castsi128_ps(READ128(({addr} & ~0xFu)));'
        body = (f'ctx->pc = 0x100u;\n{self.load}\nctx->pc = 0x104u;\n{vec}\n'
                f'ctx->pc = 0x108u;\n{self.store}\nctx->pc = 0x10cu;')
        reduced = defer_ram_pc(body, include_fp=True)
        self.assertIn(', 0x100u));', reduced)
        self.assertIn(', 0x104u));', reduced)
        self.assertIn(', 0x108u);', reduced)
        self.assertEqual(reduced.count('ctx->pc = '), 1)
        self.assertTrue(reduced.endswith('ctx->pc = 0x10cu;'))

    def test_barriers(self):
        for barrier in ('label_104:', 'goto label_104;', 'ctx->in_delay_slot = false;', 'return;',
                        'if (runtime->eeCheckpointDue()) return;', 'func(rdram, ctx, runtime);',
                        'ctx->pc = ctx->branch_pc;', 'ctx->branch_pc = ctx->pc;', '#endif', '}'):
            body = f'ctx->pc = 0x100u;\n{self.load}\n{barrier}\nctx->pc = 0x104u;'
            self.assertEqual(defer_ram_pc(body), body)

    def test_unknown(self):
        for stmt in (self.load.replace('ctx, 2', 'ctx, 0'), self.store.replace('0)', 'ctx->pc)'),
                     self.load.replace('16)', 'call(ctx))'), self.store + ' trace(ctx);',
                     'ctx->in_delay_slot = true;\n' + self.load, 'if (skip) ' + self.store):
            body = f'ctx->pc = 0x100u;\n{stmt}\nctx->pc = 0x104u;'
            self.assertEqual(defer_ram_pc(body), body)
        body = f'ctx->pc = 0x0u;\n{self.load}\nctx->pc = 0x104u;'
        self.assertEqual(defer_ram_pc(body), body)

    def test_composition(self):
        body = f'ctx->pc = 0x100u;\n{self.load}\nctx->pc = 0x104u;'
        result = scalar_stores(defer_ram_pc(cache_registers(body)))
        self.assertIn('setLow<int32_t>(ctx, 2, (int32_t)READ32(ADD32(GPR_U32(ctx, 4), 16), 0x100u));', result)
        self.assertEqual(defer_ram_pc(body.rsplit('\n', 1)[0]), body.rsplit('\n', 1)[0])


if __name__ == '__main__':
    unittest.main()
