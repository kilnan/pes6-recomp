// Match overlay (game.ovl) rewrites, group "w17" (docs/REWRITE.md §4). Hand-written. Each function says what it does;
// where its role in the game is not clear the name describes the observable behaviour and the comment says "inferred".
// Every register the original leaves is reproduced (scratch registers, FPU registers, FCR31), and the cycles are charged
// as the original does: 8 per call, 32 per taken backward branch (none of these has a backward branch).
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, gp = 28, spr, s8, ra = 31
        };

        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // The prologue's frame: ra at sp+raOffset, the saved s registers below it (16 bytes each), the saved f20.. at sp.
        // Restored explicitly on return only; a scheduler stop leaves the frame live.
        struct Frame
        {
            Guest &g;
            uint32_t size, raOffset;
            int saved, floats;

            bool enter() const
            {
                const uint32_t sp = g.sp() - size;
                if ((sp & 15) || !Guest::isPlainRam(sp, size))
                    return false;
                SET_GPR_S32(g.ctx(), spr, int32_t(sp));
                g.write64(sp + raOffset, g.reg64(ra));
                for (int i = saved - 1; i >= 0; --i)
                    g.write128(sp + raOffset - 16 * (saved - i), g.reg128(i == 8 ? s8 : s0 + i));
                for (int i = floats - 1; i >= 0; --i)
                    g.write(sp + 4 * i, g.fpr(20 + i));
                return true;
            }

            Result restoreAndReturn(uint32_t jrPc) const
            {
                auto *c = g.ctx();
                const uint32_t sp = g.sp();
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp + raOffset));
                for (int i = saved - 1; i >= 0; --i)
                    SET_GPR_VEC(c, (i == 8 ? s8 : s0 + i), g.read<__m128i>(sp + raOffset - 16 * (saved - i)));
                for (int i = floats - 1; i >= 0; --i)
                    c->f[20 + i] = g.read<float>(sp + 4 * i);
                SET_GPR_S32(c, spr, int32_t(sp + size));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

        // A guest call through the function table (the callee's own rewrites apply); a stop returns Resumed.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
// A taken backward branch of the original (32 cycles): a checkpoint where the original can stop.
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // Return from a leaf at its jr ra (the cycles so far are charged by ret()).
        Result returnFrom(Guest &g, uint32_t jrPc)
        {
            auto *c = g.ctx();
            c->branch_pc = jrPc;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // div: LO = quotient, HI = remainder, both sign-extended 32-bit results (as logic4's helper).
        void divide32(R5900Context *c, int32_t value, int32_t divisor)
        {
            c->lo = int64_t(int32_t(int64_t(value) / divisor));
            c->hi = int64_t(value) % divisor;
        }

        // ---------------------------------------------------------------------------------------------------------------
        // C76950. Zone attribute lookup (role inferred). Two entity slots at 0xCCBDE8 and 0xCCBDE4 hold -1 when empty.
        // When both are filled, the record at 0xCCBDEC gives two bytes, a2 = byte +0x11 and a3 = byte +0x12 (both 0 when
        // a slot is empty). For a3 < 2 and a2 < 32 the result is a byte of a table at 0x592A55 (row stride 26880 per a3,
        // 840 per a2), otherwise 0. The leaf leaves the scratch registers of that computation as the original does.
        Result zoneAttributeLookup(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t slotA = g.read<uint32_t>(0xCCBDE8);
            const uint32_t slotB = g.read<uint32_t>(0xCCBDE4);
            const bool bothFilled = slotA != 0xFFFFFFFFu && slotB != 0xFFFFFFFFu;

            uint32_t a2Byte = 0, a3Byte = 0;
            if (bothFilled)
            {
                const uint32_t record = g.read<uint32_t>(0xCCBDEC);
                if (!Guest::isPlainRam(record, 0x20)) return Result::Declined;
                a2Byte = g.read<uint8_t>(record + 0x11);
                a3Byte = g.read<uint8_t>(record + 0x12);
            }

            const bool inTable = a3Byte < 2 && a2Byte < 32;
            const uint32_t tableBase = 0x592A55u + 26880u * a3Byte; // the row for a3 (v1 keeps it)
            const uint32_t cell = tableBase + 840u * a2Byte;
            if (inTable && !Guest::isPlainRam(cell, 1)) return Result::Declined;
            const uint32_t result = inTable ? g.read<uint8_t>(cell) : 0u;

            // the scratch registers as the original leaves them
            r.s32(a0, inTable ? 0x592A55u : slotA);
            r.s32(a1, inTable ? 105u * a3Byte : (bothFilled ? 1u : 0u));
            r.s32(v1, inTable ? tableBase : 0xFFFFFFFFu);
            r.u64(v0, result);
            r.u64(a2, a2Byte);
            r.u64(a3, a3Byte);
            r.u64(at, inTable ? 1u : 0u);

            c->branch_pc = 0xC76A2Cu;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // ---------------------------------------------------------------------------------------------------------------
        // 9B21E0. Out-of-band latch on a field of the match object (role inferred). The object pointer is at gp-0x7DFC,
        // its float at +0x10 is truncated, taken in absolute value and compared with 13475.0f. Inside the band the byte
        // at +0x1480 is cleared. Outside it, the first time (byte clear) it sets the byte and the global 0x5924B4, calls
        // 9B20D0 with three floats written at sp+48..56, and copies them to +0x1474/+0x1478/+0x147C. The global is cleared
        // on every call.
        Result outOfBandLatch(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 32, 2, 0};
            if (!frame.enter()) return Result::Declined;
            const uint32_t sp = g.sp();

            r.s32(a1, g.read<uint32_t>(r.u32(gp) - 0x7DFC));
            const uint32_t obj = r.u32(a1);
            r.s32(v1, 0x590000u);
            g.write<uint32_t>(0x5924B4u, 0);

            // |trunc(x)| as an integer, then as a float
            c->f[0] = g.read<float>(obj + 0x10);
            int32_t magnitude = FPU_CVT_W_S(c->f[0]);
            r.s32(v1, uint32_t(magnitude));
            if (r.s(v1) <= 0) r.s32(v1, 0u - r.u32(v1));
            c->f[1] = float(int32_t(r.u32(v1)));
            r.s32(v1, 0x46526400u);
            c->f[0] = std::bit_cast<float>(r.u32(v1));
            const bool inBand = r.compare(c->f[1] < c->f[0]);
            if (inBand)
            {
                g.write<uint8_t>(obj + 0x1480, 0);
                return frame.restoreAndReturn(0x9B22C0);
            }

            r.u64(v1, g.read<uint8_t>(obj + 0x1480));
            r.s32(a0, obj + 0x1480);
            if (r.u32(v1) != 0) return frame.restoreAndReturn(0x9B22C0); // already latched

            // first out-of-band call of this match: latch, set the global, call 9B20D0 for three floats
            r.s32(v1, 1);
            r.s32(v0, 0x590000u);
            g.write<uint8_t>(obj + 0x1480, 1);
            r.s32(s1, sp + 56);
            r.s32(s0, sp + 52);
            g.write<uint32_t>(0x5924B4u, 1);
            r.s32(a0, sp + 48);
            g.write<uint32_t>(r.u32(s1), 0);
            g.write<uint32_t>(r.u32(s0), 0);
            g.write<uint32_t>(sp + 48, 0);
            PES6_CALL(0x9B20D0u, 0x9B2278u);

            // copy the three outputs into the object (the object pointer is read again, as the original does)
            r.s32(v1, g.read<uint32_t>(r.u32(gp) - 0x7DFC));
            c->f[0] = g.read<float>(sp + 48);
            g.write<float>(r.u32(v1) + 0x1474, c->f[0]);
            c->f[0] = g.read<float>(r.u32(s0));
            g.write<float>(r.u32(v1) + 0x1478, c->f[0]);
            c->f[0] = g.read<float>(r.u32(s1));
            g.write<float>(r.u32(v1) + 0x147C, c->f[0]);
            return frame.restoreAndReturn(0x9B22C0);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // 992DF0. Attacking-zone classifier (role inferred from the sound cue that calls it, 0x2FF8A0). Inputs: a0 = side
        // flag (low byte), f12 = x, f13 = z. The match state pointer is at gp-0x7968; its byte +8 (mode) selects a row
        // of 576 bytes in the table at 0x58E5C3 (row = mode % 23, or 1 when mode is 255). The table byte must equal a0's
        // low byte, else the result is 0. With a0 != 0 the x is mirrored. Result by x bands: x <= 3840: 0; x <= 7680: 3;
        // x beyond 7680 (up to 9248): 1; beyond 9248: 2 when |z| < 5160, else 1. The leaf leaves LO/HI of its div and
        // the FPU registers as the original does (f1 = mirrored x, f0 = the last band constant, f2 = |z| when used).
        Result classifyAttackingZone(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t state = g.read<uint32_t>(r.u32(gp) - 31080);
            if (!Guest::isPlainRam(state + 8, 1)) return Result::Declined;
            const uint8_t mode = g.read<uint8_t>(state + 8);
            if (mode == 0) // beqzl taken: v1 = 0 and its delay slot sets v0 = 0
            {
                r.s32(v0, state);
                r.u64(v1, 0);
                r.u64(v0, 0);
                return returnFrom(g, 0x992EDCu);
            }
            const uint32_t row = mode == 255 ? 1u : uint32_t(mode % 23);
            const uint32_t cell = 0x58E5C3u + 576u * row;
            if (!Guest::isPlainRam(cell, 1)) return Result::Declined;

            r.s32(v0, state);
            r.u64(v1, mode);
            r.u64(v0, 255);
            if (mode == 255)
            {
                r.u64(v1, 1);
            }
            else
            {
                r.u64(v0, 23);
                divide32(c, int32_t(mode), 23); // div: LO = mode / 23, HI = mode % 23
                r.u64(v1, c->hi);               // mfhi
            }
            r.s32(v0, r.u32(v1) << 3);                       // sll v0,v1,3
            r.u64(a0, r(a0) & 0xFFu);                        // andi a0,a0,0xff
            r.s32(v1, r.u32(v0) + r.u32(v1));                // addu v1,v0,v1: 9 * row
            r.s32(v0, 0x590000u);                            // lui v0,0x59
            r.s32(v1, r.u32(v1) << 6);                       // sll v1,v1,6: 576 * row
            r.s32(v0, r.u32(v0) - 6717u);                    // addiu v0,v0,-6717
            r.s32(v0, r.u32(v0) + r.u32(v1));                // addu v0,v0,v1
            r.u64(v0, g.read<uint8_t>(r.u32(v0)));           // lbu v0,0(v0)
            if (r(a0) != r(v0))
            {
                r.u64(v0, 0); // bnel taken: its delay slot
                return returnFrom(g, 0x992EDCu);
            }

            // the side: f0 = 1.0, or -1.0 when a0 != 0 (lui in the delay slot of bnezl); f1 = x * f0
            r.s32(v0, r(a0) != 0 ? 0xBF800000u : 0x3F800000u);
            c->f[0] = std::bit_cast<float>(r.u32(v0));
            c->f[1] = ps2::mul(c->f[12], c->f[0]);
            const float x = c->f[1];

            // |x| <= 9248 (0x46106400): the bands of x
            r.s32(v0, 0x46106400u);
            c->f[0] = std::bit_cast<float>(r.u32(v0));
            if (!r.compare(x <= c->f[0]))
            {
                // beyond it: the z band decides between 2 and 1
                c->f[2] = std::bit_cast<float>(std::bit_cast<uint32_t>(c->f[13]) & 0x7FFFFFFFu); // abs.s
                r.s32(v0, 0x45A14000u);
                c->f[0] = std::bit_cast<float>(r.u32(v0));
                if (r.compare(c->f[2] < c->f[0]))
                {
                    r.s32(v0, 2);
                    return returnFrom(g, 0x992EDCu);
                }
            }
            r.s32(v0, 0x45F00000u); // 7680
            c->f[0] = std::bit_cast<float>(r.u32(v0));
            if (!r.compare(x <= c->f[0]))
            {
                r.s32(v0, 1); // bc1fl taken: its delay slot
                return returnFrom(g, 0x992EDCu);
            }
            r.s32(v0, 0x45700000u); // 3840
            c->f[0] = std::bit_cast<float>(r.u32(v0));
            if (r.compare(x <= c->f[0]))
            {
                r.u64(v0, 0); // bc1tl taken: its delay slot
                return returnFrom(g, 0x992EDCu);
            }
            r.s32(v0, 3);
            return returnFrom(g, 0x992EDCu);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // 9A9B30. Tetrahedron gate (role inferred). Four points P = a0, Q = a1, R = a2, S = a3 (x, y, z floats each).
        // u = Q - P, v = R - P, w = S - P; C = u x v; D = C . w. The result is D when D*D > K*|C|^2 (K = 0x44FAE147),
        // else 0. The leaf uses a 64-byte frame (sp-64) for the vectors, as the original does, and leaves the FPU
        // accumulator (f_acc) and f0..f14 as the original does; v0 holds K.
        Result tetrahedronGate(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t pts[4] = {r.u32(a0), r.u32(a1), r.u32(a2), r.u32(a3)};
            for (uint32_t p : pts)
                if (!Guest::isPlainRam(p, 12)) return Result::Declined;
            const uint32_t frame = g.sp() - 64;
            if ((frame & 3) || !Guest::isPlainRam(frame, 64)) return Result::Declined;

            const float px = g.read<float>(pts[0]), py = g.read<float>(pts[0] + 4), pz = g.read<float>(pts[0] + 8);
            const float qx = g.read<float>(pts[1]), qy = g.read<float>(pts[1] + 4), qz = g.read<float>(pts[1] + 8);
            const float rx = g.read<float>(pts[2]), ry = g.read<float>(pts[2] + 4), rz = g.read<float>(pts[2] + 8);
            const float sx = g.read<float>(pts[3]), sy = g.read<float>(pts[3] + 4), sz = g.read<float>(pts[3] + 8);

            // the edge vectors: u (f13, f11, f10), v (f9, f8, f5), w (f3, f2, f4)
            const float ux = FPU_SUB_S(qx, px), uy = FPU_SUB_S(qy, py), uz = FPU_SUB_S(qz, pz);
            const float vx = FPU_SUB_S(rx, px), vy = FPU_SUB_S(ry, py), vz = FPU_SUB_S(rz, pz);
            const float wx = FPU_SUB_S(sx, px), wy = FPU_SUB_S(sy, py), wz = FPU_SUB_S(sz, pz);
            r.s32(v0, 0x44FAE147u);
            c->f[1] = std::bit_cast<float>(r.u32(v0));

            // cross product C, each component as the accumulator chain computes it (mula / msub)
            c->f_acc = FPU_MUL_S(uy, vz);                  // mula.s f11,f5
            const float cx = FPU_SUB_S(c->f_acc, FPU_MUL_S(uz, vy)); // msub.s f7,f10,f8
            c->f_acc = FPU_MUL_S(uz, vx);                  // mula.s f10,f9
            const float cy = FPU_SUB_S(c->f_acc, FPU_MUL_S(ux, vz)); // msub.s f6,f13,f5
            g.write<float>(frame + 24, vz);                // swc1 f5,24(sp): v.z before it is overwritten
            c->f_acc = FPU_MUL_S(ux, vy);                  // mula.s f13,f8
            const float cz = FPU_SUB_S(c->f_acc, FPU_MUL_S(uy, vx)); // msub.s f5,f11,f9

            // triple product D = C . w, through the accumulator (mula, madda, madd)
            c->f_acc = FPU_MUL_S(cy, wy);                  // mula.s f6,f2
            c->f_acc = FPU_ADD_S(c->f_acc, FPU_MUL_S(cx, wx)); // madda.s f7,f3
            const float d = FPU_ADD_S(c->f_acc, FPU_MUL_S(cz, wz)); // madd.s f3,f5,f4

            // |C|^2 through the accumulator (mula, madda, madd)
            c->f_acc = FPU_MUL_S(cy, cy);                  // mula.s f6,f6
            c->f_acc = FPU_ADD_S(c->f_acc, FPU_MUL_S(cx, cx)); // madda.s f7,f7
            const float cc = FPU_ADD_S(c->f_acc, FPU_MUL_S(cz, cz)); // madd.s f2,f5,f5
            c->f[2] = FPU_MUL_S(c->f[1], cc);              // mul.s f2,f1,f2: K * |C|^2
            c->f[1] = FPU_MUL_S(d, d);                     // mul.s f1,f3,f3: D^2
            c->f[3] = d;
            c->f[0] = 0.0f;                                // mtc1 zero,f0

            // the vectors and C as the original leaves them in the frame
            g.write<float>(frame + 32, ux);
            g.write<float>(frame + 36, uy);
            g.write<float>(frame + 40, uz);
            g.write<float>(frame + 16, vx);
            g.write<float>(frame + 20, vy);
            g.write<float>(frame + 0, cx);
            g.write<float>(frame + 48, cx);
            g.write<float>(frame + 4, cy);
            g.write<float>(frame + 52, cy);
            g.write<float>(frame + 8, cz);
            g.write<float>(frame + 56, cz);

            if (!r.compare(c->f[1] <= c->f[2])) c->f[0] = d; // bc1f: D^2 > K|C|^2 gives D
            c->f[4] = wz;
            c->f[5] = cz;
            c->f[6] = cy;
            c->f[7] = cx;
            c->f[8] = vy;
            c->f[9] = vx;
            c->f[10] = uz;
            c->f[11] = uy;
            c->f[13] = ux;
            c->branch_pc = 0x9A9C18u;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // ---------------------------------------------------------------------------------------------------------------
        // A250A0. Eligibility gate for an object a0 (role inferred). Returns 1 only when: a global flag byte (0x591E4C) is
        // clear, the float at 0x5926D8 is <= the byte at 0x5926FC, and two checks through 9B30B0 pass (a half of the object
        // at +88 with a half at +40; then a half at +40 with the half at +268; both must be < 33 and < 96 respectively, and
        // the word at +28 must be >= 4353, and the word at the match object's +80 must be >= 8193). Otherwise 0.
        // The second call's a1 is the half saved in s0 (object +268).
        Result eligibilityGate(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter()) return Result::Declined;

            r.s32(v0, 0x590000u);
            const uint32_t latched = g.read<uint8_t>(0x591E4Cu);  // lbu v0,7756(v0)
            r.u64(v0, latched);
            r.u64(s1, r(a0));                                     // move s1,a0 (delay slot, always)
            if (latched != 0)
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xA25188u);
            }

            // the float bound and the byte (zero-extended, so the bltz after it is never taken)
            c->f[1] = g.read<float>(0x5926D8u);                   // lwc1 f1,9944(v0)
            r.s32(v0, 0x590000u);
            const uint8_t count = g.read<uint8_t>(0x5926FCu);     // lbu v0,9980(v0)
            r.u64(v0, count);
            r.u64(s0, g.read<uint16_t>(r.u32(s1) + 268));         // lhu s0,268(s1) (delay slot of bltz)
            c->f[0] = float(int32_t(count));                      // mtc1 + cvt.s.w
            if (!r.compare(c->f[1] <= c->f[0]))
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xA25188u);
            }

            // first check: 9B30B0(half +88 of the match object, half +40 of the object)
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32252));       // lw v0,-32252(gp): the match object
            r.u64(a0, g.read<uint16_t>(r.u32(v0) + 88));          // lhu a0,88(v0)
            r.u64(a1, g.read<uint16_t>(r.u32(s1) + 40));          // lhu a1,40(s1) (delay slot of jal)
            PES6_CALL(0x9B30B0u, 0xA25120u);
            r.u64(v0, r(v0) & 0xFFFFu);                           // andi v0,v0,0xffff
            r.u64(at, r.s(v0) < 33);                              // slti at,v0,33
            if (r(at) == 0)
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xA25188u);
            }
            r.s32(v0, g.read<uint32_t>(r.u32(s1) + 28));          // lw v0,28(s1)
            r.u64(at, r.s(v0) < 4353);                            // slti at,v0,4353
            if (r(at) != 0)
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xA25188u);
            }

            // second check: 9B30B0(half +40 of the object, s0 = half +268)
            r.u64(a0, g.read<uint16_t>(r.u32(s1) + 40));          // lhu a0,40(s1)
            r.u64(a1, r(s0));                                     // move a1,s0 (delay slot of jal)
            PES6_CALL(0x9B30B0u, 0xA2514Cu);
            r.u64(v0, r(v0) & 0xFFFFu);                           // andi v0,v0,0xffff
            r.u64(v0, r.s(v0) < 96 ? 1u : 0u);                    // slti v0,v0,96
            if (r(v0) != 0)
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xA25188u);
            }

            // the match object's word at +80 must reach 8193
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32252));       // lw v0,-32252(gp)
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 80));          // lw v0,80(v0)
            r.u64(at, r.s(v0) < 8193);                            // slti at,v0,8193
            if (r(at) != 0)
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xA25188u);
            }
            r.s32(v0, 1);                                         // li v0,1
            return frame.restoreAndReturn(0xA25188u);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // 96D0A0. Code-table entry of an object (role inferred). a0 = object, a1 = 16-bit code, a2 = byte value. Both
        // flag bytes +256/+257 are cleared. A code of 0xFFFE or 0xFFFF clears the object's word at +176 and the table
        // byte at 0xCB5394 + the object's byte +19. Other codes: the word at +176 is the table word of 0xCAA2E0 picked by
        // the code's bits 13..15 (after a +4096 bias), with bit 0x800 set when a2 != 0; the byte +477 == 12 selects a
        // write of the code into the halfword table at 0xCB5386 + 2 * (+19) and the byte value into 0xCB5394 + (+19),
        // plus the word +492. The code itself may be replaced by the halfword +268 when the global flag at 0x591E4C is
        // clear and the byte +22 is 1. The writes are through the object pointer and tables, so the whole RAM is checked.
        Result writeCodeEntry(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t obj = r.u32(a0);
            if (!Guest::isPlainRam(obj, 512) || !Guest::isPlainRam(0xCB5380u, 0x300) || !Guest::isPlainRam(0xCAA2E0u, 32))
                return Result::Declined;

            // both paths clear the two flag bytes first (sb zero,257 / sb zero,256)
            g.write<uint8_t>(obj + 257, 0);
            g.write<uint8_t>(obj + 256, 0);
            const uint32_t code = uint32_t(r(a1) & 0xFFFFu);
            const bool clearCode = code >= 65534u; // sltiu at,(code - 65534),2 (at = the test)
            r.u64(at, clearCode ? 1u : 0u);

            if (clearCode)
            {
                g.write<uint32_t>(obj + 176, 0);                        // sw zero,176(a0)
                r.s32(v0, 12);                                          // li v0,12
                r.u64(v1, g.read<uint8_t>(obj + 477));                  // lbu v1,477(a0)
                if (r(v1) == r(v0)) g.write<uint32_t>(obj + 492, 0);    // beql taken: its delay slot
                r.u64(a0, g.read<uint8_t>(obj + 19));                   // lbu a0,19(a0)
                r.s32(v1, 0xCB0000u + 21396u);                          // lui v1 + addiu: 0xCB5394
                r.u64(v0, 0);                                           // move v0,zero
                r.s32(v1, r.u32(v1) + r.u32(a0));                       // addu v1,v1,a0
                g.write<uint8_t>(r.u32(v1), 0);                         // sb zero,0(v1)
                return returnFrom(g, 0x96D18Cu);
            }

            // the global flag: when clear and the byte +22 is 1, the code comes from the halfword +268
            r.s32(v0, 0x590000u);
            const uint8_t flag = g.read<uint8_t>(0x591E4Cu);            // lbu v0,7756(v0)
            r.u64(v0, flag);
            if (flag == 0)
            {
                r.u64(v1, g.read<uint8_t>(obj + 22));                   // lbu v1,22(a0)
                r.s32(v0, 1);                                           // li v0,1
                if (r(v1) == r(v0)) r.u64(a1, g.read<uint16_t>(obj + 268)); // lhu a1,268(a0)
            }

            // 96D0E0: the table word for the code's bits 13..15 (biased by 4096)
            r.u64(v1, r(a1) & 0xFFFFu);                                 // andi v1,a1,0xffff
            r.s32(v1, r.u32(v1) + 4096u);                               // addiu v1,v1,4096
            r.u64(v1, r(v1) & 0xE000u);                                 // andi v1,v1,0xe000
            r.u64(t0, r(v1) & 0xFFFFu);                                 // andi t0,v1,0xffff
            r.s32(v1, uint32_t(int32_t(r.u32(t0)) >> 13));              // sra v1,t0,13
            r.s32(v1, r.u32(v1) << 2);                                  // sll v1,v1,2
            r.s32(v0, 0xCB0000u - 23840u);                              // lui v0 + addiu: 0xCAA2E0
            r.s32(v0, r.u32(v0) + r.u32(v1));                           // addu v0,v0,v1
            r.s32(v0, g.read<uint32_t>(r.u32(v0)));                     // lw v0,0(v0) (delay slot, always)
            if (r(a2) != 0) r.u64(v0, r(v0) | 0x800u);                  // ori v0,v0,0x800 (not taken beqz a2)
            g.write<uint32_t>(obj + 176, r.u32(v0));                    // sw v0,176(a0)

            r.s32(v1, 12);                                              // li v1,12
            r.u64(a1, g.read<uint8_t>(obj + 477));                      // lbu a1,477(a0)
            if (r(a1) != r(v1))
                return returnFrom(g, 0x96D18Cu);

            // 96D15C: the halfword table and the byte table (a back branch to 96D124 ends it, as the original does)
            r.u64(a3, g.read<uint8_t>(obj + 19));                       // lbu a3,19(a0) (delay slot of beql)
            r.s32(a1, 0xCB0000u + 21382u);                              // lui a1 + addiu: 0xCB5386
            r.s32(v1, 0xCB0000u + 21396u);                              // lui v1 + addiu: 0xCB5394
            r.s32(a3, r.u32(a3) << 1);                                  // sll a3,a3,1
            r.s32(a1, r.u32(a1) + r.u32(a3));                           // addu a1,a1,a3
            g.write<uint16_t>(r.u32(a1), uint16_t(r(t0)));              // sh t0,0(a1)
            g.write<uint32_t>(obj + 492, r.u32(v0));                    // sw v0,492(a0)
            r.u64(a0, g.read<uint8_t>(obj + 19));                       // lbu a0,19(a0)
            r.s32(v1, r.u32(v1) + r.u32(a0));                           // addu v1,v1,a0
            g.write<uint8_t>(r.u32(v1), uint8_t(r(a2)));                // sb a2,0(v1) (delay slot of 96D184)
            PES6_BACK(0x96D184u, 0x96D124u);
            return returnFrom(g, 0x96D18Cu);                            // 96D124: b 96D18C
        }

        // ---------------------------------------------------------------------------------------------------------------
        // AB4370. Indexed row update (role inferred). a0 points at a byte k. If k is in 1..22 the match object's floats at
        // +5212 and +5204 are passed through 0xAFBA70 (twice when the first result is not 255; the second with a0 = k, and
        // the row index is then that result mod 23, or 1 for 255) and select a row of 576 bytes at 0x58E5B0; 0xA14EC0 is
        // called with the object and the row. Its result decides the writes: nonzero stores the two floats back, zero
        // calls 0xAABD50 first and then stores them (a backward branch to the store at AB441C). The return value is the
        // object's byte +104, or 0x7FFFFFFF when k is out of range. The frame keeps s0 and f20/f21 as the original does.
        Result indexedRowUpdate(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t arg = r.u32(a0);
            if (!Guest::isPlainRam(arg, 1)) return Result::Declined;
            Frame frame{g, 48, 32, 1, 2};
            if (!frame.enter()) return Result::Declined;

            r.u64(s0, r(a0));                                           // move s0,a0
            const uint8_t k = g.read<uint8_t>(arg);
            r.u64(a0, k);                                               // lbu a0,0(a0)
            const bool inRange = k > 0 && k < 23;                       // slt / slti: at = inRange
            r.u64(at, inRange ? 1u : 0u);
            r.u64(v0, inRange ? 1u : 0u);
            if (!inRange)
            {
                r.s32(v0, 0x7FFFFFFFu);                                 // lui + ori (delay slot of the b)
                return frame.restoreAndReturn(0xAB4454u);
            }

            // first pass: the floats of the match object go to 0xAFBA70 (a0 = k)
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32252));             // lw v0,-32252(gp)
            c->f[20] = g.read<float>(r.u32(v0) + 5212);                 // lwc1 f20,5212(v0)
            c->f[21] = g.read<float>(r.u32(v0) + 5204);                 // lwc1 f21,5204(v0) (delay slot of jal)
            PES6_CALL(0xAFBA70u, 0xAB43C0u);
            r.u64(v1, r(v0) & 0xFFu);                                   // andi v1,v0,0xff
            r.s32(v0, 255);                                             // li v0,255
            if (r(v1) == r(v0))
            {
                r.u64(a0, 1);                                           // beql taken: its delay slot
            }
            else
            {
                // second pass: 0xAFBA70 with a0 = the byte at s0 (delay slot), then the row index
                r.u64(a0, g.read<uint8_t>(r.u32(s0)));
                PES6_CALL(0xAFBA70u, 0xAB43D8u);
                r.u64(v1, r(v0) & 0xFFu);                               // andi v1,v0,0xff
                r.s32(v0, 23);                                          // li v0,23
                divide32(c, int32_t(r.u32(v1)), 23);                    // div zero,v1,v0
                r.u64(a0, c->hi);                                       // mfhi a0
            }

            // the row: 0x58E5B0 + 576 * index (a1), passed with the object to 0xA14EC0
            r.s32(v1, r.u32(a0) << 3);                                  // sll v1,a0,3
            r.s32(v0, 0x590000u);                                       // lui v0,0x59
            r.s32(v1, r.u32(v1) + r.u32(a0));                           // addu v1,v1,a0
            r.s32(v0, r.u32(v0) - 6736u);                               // addiu v0,v0,-6736
            r.s32(v1, r.u32(v1) << 6);                                  // sll v1,v1,6
            r.u64(a0, r(s0));                                           // move a0,s0
            r.s32(a1, r.u32(v0) + r.u32(v1));                           // addu a1,v0,v1 (delay slot of jal)
            PES6_CALL(0xA14EC0u, 0xAB4408u);

            if (r(v0) == 0)                                             // beqzl taken: its delay slot
            {
                r.u64(a0, r(s0));                                       // move a0,s0
                PES6_CALL(0xAABD50u, 0xAB4434u);
                r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32252));         // lw v0,-32252(gp) (delay of the back branch)
                PES6_BACK(0xAB443Cu, 0xAB441Cu);
            }

            // the object's two floats are stored back (from f21 / f20 as they are now), then its byte +104 is returned
            const uint32_t match = g.read<uint32_t>(r.u32(gp) - 32252);
            r.s32(v0, match);
            g.write<float>(match + 5204, c->f[21]);                     // swc1 f21,5204(v0)
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32252));
            g.write<float>(r.u32(v0) + 5212, c->f[20]);                 // swc1 f20,5212(v0)
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32252));
            r.u64(v0, g.read<uint8_t>(r.u32(v0) + 104));                // lbu v0,104(v0) (delay of b)
            return frame.restoreAndReturn(0xAB4454u);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // BF65B0. Row action gate (role inferred). Returns 1 when the match is in phase 5 (byte 0x591F24), a word at
        // 0x591E14 is not below half of the byte at 0x591BE4, the byte at 0x591F10 is 0 and the byte at 0x592372 is not
        // 0. Then: if the byte at 0x591C09 is 5, 0xB29C50 is called and a nonzero result loops back to the row lookup.
        // The row lookup takes the byte at 0x591E57 (255 -> 1, else mod 23), selects the 576-byte row at 0x58E5B0, calls
        // 0x2DCA30 with that index, and returns 1 when it is nonzero or the row's byte +22 is not 71. Otherwise 0.
        Result rowActionGate(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;

            r.s32(v0, 0x590000u);
            r.u64(a0, 5);                                               // li a0,5
            r.u64(v0, g.read<uint8_t>(0x591F24u));                      // lbu v0,7972(v0)
            if (r(v0) != r(a0))
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xBF66B8u);
            }

            // the counter against half a byte, a flag, a byte that must be set
            r.s32(v0, 0x590000u);
            r.s32(v1, 0x590000u);
            r.u64(v0, g.read<uint8_t>(0x591BE4u));                      // lbu v0,7140(v0)
            r.s32(v1, g.read<uint32_t>(0x591E14u));                     // lw v1,7700(v1)
            r.s32(v0, r.u32(v0) >> 1);                                  // srl v0,v0,1
            r.u64(v0, r(v1) < r(v0) ? 1u : 0u);                         // sltu v0,v1,v0
            if (r(v0) != 0 || g.read<uint8_t>(0x591F10u) != 0 || g.read<uint8_t>(0x592372u) == 0)
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xBF66B8u);
            }

            // the byte 0x591C09 equal to 5 calls 0xB29C50 first; a nonzero result goes to the row lookup (a back branch)
            r.u64(v0, g.read<uint8_t>(0x591C09u));                      // lbu v0,7177(v0)
            if (r(v0) == r(a0))
            {
                PES6_CALL(0xB29C50u, 0xBF6698u);
                if (r(v0) == 0)
                {
                    r.u64(v0, 0);
                    return frame.restoreAndReturn(0xBF66B8u);
                }
                PES6_BACK(0xBF66A8u, 0xBF6620u);
            }

            // the row lookup (its head is where the back branch above lands)
            r.s32(v0, 0x590000u);
            r.s32(v1, 255);                                             // li v1,255
            r.u64(a0, g.read<uint8_t>(0x591E57u));                      // lbu a0,7767(v0)
            if (r(a0) == r(v1))
            {
                r.u64(a0, 1);                                           // beql taken: its delay slot
            }
            else
            {
                r.s32(v0, 23);                                          // li v0,23
                divide32(c, int32_t(r.u32(a0)), 23);                    // div zero,a0,v0
                r.u64(a0, c->hi);                                       // mfhi a0
            }
            r.s32(v1, r.u32(a0) << 3);                                  // sll v1,a0,3
            r.s32(v0, 0x590000u);                                       // lui v0,0x59
            r.s32(v1, r.u32(v1) + r.u32(a0));                           // addu v1,v1,a0
            r.s32(v0, r.u32(v0) - 6736u);                               // addiu v0,v0,-6736
            r.s32(v1, r.u32(v1) << 6);                                  // sll v1,v1,6
            r.s32(s0, r.u32(v0) + r.u32(v1));                           // addu s0,v0,v1 (delay slot of jal)
            PES6_CALL(0x2DCA30u, 0xBF6654u);

            if (r(v0) != 0)
            {
                r.s32(v0, 1);                                           // bnez taken: li v0,1 in its delay slot
            }
            else
            {
                r.u64(v1, g.read<uint8_t>(r.u32(s0) + 22));             // lbu v1,22(s0)
                r.s32(v0, 71);                                          // li v0,71
                if (r(v1) == r(v0)) r.u64(v0, 0);                       // beq taken: move v0,zero
                else r.s32(v0, 1);                                      // li v0,1
            }
            // the result is v0 != 0
            if (r(v0) != 0) r.s32(v0, 1);
            else r.u64(v0, 0);
            return frame.restoreAndReturn(0xBF66B8u);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // B9ECE0. Range check of a player entry (role inferred). Two lookups (0xBF6270, then 0xB2A420 with its result)
        // give a record X; the entry is the word at X+4. Its byte +18 must be 4 and its byte +12 must not be 1 for the
        // full check; then the float at (*X)+232 against 8473.x (bit pattern 0x46046400) and the state byte at 0xCBCD8C
        // give the bound: 1536 when the float is large and the state is 0..2, else 1024 (512 when the entry fails the
        // first test). A zero bound flag asks 0xB3AE50 instead, and the word at +56 is compared with the bound (unsigned,
        // then 0xB89C70 is called and the back branch ends with 0). Both results are returned as 0 or 1.
        Result rangeCheckEntry(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;

            r.u64(s0, r(a0));                                           // move s0,a0 (delay slot of the call)
            PES6_CALL(0xBF6270u, 0xB9ECECu);
            r.u64(a0, r(v0));                                           // move a0,v0 (delay slot of the call)
            PES6_CALL(0xB2A420u, 0xB9ECF4u);

            const uint32_t record = r.u32(v0);
            r.s32(a1, g.read<uint32_t>(record + 4));                    // lw a1,4(v0)
            r.s32(v1, 4);                                               // li v1,4
            r.s32(a3, 1);                                               // li a3,1
            r.u64(a0, g.read<uint8_t>(r.u32(a1) + 18));                 // lbu a0,18(a1)
            r.s32(a2, 1024);                                            // li a2,1024 (delay slot of the bne)
            bool partial = r(a0) != r(v1);                              // bne a0,v1: not the full check
            if (!partial)
            {
                r.u64(v1, g.read<uint8_t>(r.u32(a1) + 12));             // lbu v1,12(a1)
                partial = r(v1) == r(a3);                               // beq v1,a3
            }
            if (partial)
            {
                r.s32(a2, 512);                                         // b9edb4: li a2,512
                r.u64(a3, 0);                                           // delay slot of the b
            }
            else
            {
                // the float at (*X)+232 against 0x46046400 (a magnitude test), and the state byte
                r.s32(v0, g.read<uint32_t>(record));                    // lw v0,0(v0)
                c->f[0] = g.read<float>(r.u32(v0) + 232);               // lwc1 f0,232(v0)
                c->f[1] = std::bit_cast<float>(std::bit_cast<uint32_t>(c->f[0]) & 0x7FFFFFFFu); // abs.s f1,f0
                r.s32(v0, 0x46046400u);                                 // lui + ori
                c->f[0] = std::bit_cast<float>(r.u32(v0));              // mtc1 v0,f0
                if (r.compare(c->f[1] <= c->f[0]))
                {
                    r.u64(v0, 0);                                       // b9ed7c: move v0,zero
                }
                else
                {
                    r.s32(v0, 0xCC0000u);                               // lui v0,0xcc
                    r.s32(v1, 2);                                       // li v1,2
                    const uint8_t state = g.read<uint8_t>(0xCBCD8Cu);   // lbu v0,-12916(v0)
                    r.u64(v0, state);
                    r.u64(v0, state <= 2 ? 1u : 0u);                    // states 0, 1 or 2 give 1 (li v0,1)
                }
                if (r(v0) != 0)
                {
                    r.s32(a2, 1536);                                    // li a2,1536
                    r.u64(a3, 0);                                       // move a3,zero
                }
            }

            // b9ed90: a3 != 0 asks 0xB3AE50 (a0 = s0); otherwise the word at +56 of the entry against the bound
            if (r(a3) != 0)
            {
                r.u64(a0, r(s0));                                       // bnezl taken: move a0,s0
                PES6_CALL(0xB3AE50u, 0xB9EDD0u);
                r.u64(v0, r(v0) != 0 ? 1u : 0u);                        // sltu v0,zero,v0
                return frame.restoreAndReturn(0xB9EDE4u);
            }
            r.s32(v0, g.read<uint32_t>(r.u32(s0) + 4));                 // lw v0,4(s0)
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 56));                // lw v0,56(v0)
            r.u64(v0, r(v0) < r(a2) ? 1u : 0u);                         // sltu v0,v0,a2
            if (r(v0) != 0)                                             // bnezl taken: move a0,s0
            {
                r.u64(a0, r(s0));
                PES6_CALL(0xB89C70u, 0xB9EDC0u);
                PES6_BACK(0xB9EDC8u, 0xB9EDACu);                        // b b9edac: its delay slot sets v0 = 0
            }
            r.u64(v0, 0);                                               // b9edac: b b9eddc; move v0,zero
            return frame.restoreAndReturn(0xB9EDE4u);
        }

        // mult: the 32 x 32 signed product, LO and HI sign-extended (as logic4's product); dest = rd of the three-operand form
        void multiplyWords(R5900Context *c, int dest, int32_t lhs, int32_t rhs)
        {
            const uint64_t value = uint64_t(int64_t(lhs) * int64_t(rhs));
            c->lo = uint64_t(int64_t(int32_t(value)));
            c->hi = uint64_t(int64_t(int32_t(value >> 32)));
            if (dest) SET_GPR_S32(c, dest, int32_t(value));
        }

        // ---------------------------------------------------------------------------------------------------------------
        // C8C0A0. Byte broadcast to the tables (role inferred). a0 = a byte b. The word at 0xCCD514 and the words of the
        // table at 0xCCD510 (two rows of five words at +20 and one word at +12 per row) are passed with b to 0x1EEDA0;
        // 0x1F0A40 gets the word at 0xCCD514 and b first. Last, q = (b * s5) / 255 (signed, by the multiply-shift
        // sequence with 0x80808081) and the word at 0xCCD528 go to 0x1EEDA0 with q & 0xFF. HI/LO are those of the
        // second multiply.
        Result broadcastByteToTables(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 112, 96, 6, 0};
            if (!frame.enter()) return Result::Declined;

            r.u64(s5, r(a0));                                           // move s5,a0
            r.s32(v0, 0xCD0000u);                                       // lui v0,0xcd
            r.s32(a0, g.read<uint32_t>(r.u32(v0) - 10988));             // lw a0,-10988(v0)
            r.u64(a1, r(s5) & 0xFFu);                                   // andi a1,s5,0xff (delay slot)
            PES6_CALL(0x1F0A40u, 0xC8C0CCu);

            r.s32(s2, 0xCD0000u - 10992u);                              // lui s2 + addiu
            r.u64(s4, 0);                                               // move s4,zero
            for (;;)
            {
                // one row: s1 = the row's head, s0 walks its five words
                r.u64(s1, r(s2));
                r.u64(s3, 0);
                r.u64(s0, r(s2));
                bool again = true;
                while (again)
                {
                    r.s32(a0, g.read<uint32_t>(r.u32(s0) + 20));        // lw a0,20(s0)
                    r.u64(a1, r(s5) & 0xFFu);                           // andi a1,s5,0xff (delay slot)
                    PES6_CALL(0x1EEDA0u, 0xC8C0F4u);
                    r.s32(s3, r.u32(s3) + 1);                           // addiu s3,s3,1
                    r.u64(v0, r.s(s3) < 5 ? 1u : 0u);                  // slti v0,s3,5
                    r.s32(s0, r.u32(s0) + 4);                           // addiu s0,s0,4 (delay slot, always)
                    again = r(v0) != 0;
                    if (again) PES6_BACK(0xC8C104u, 0xC8C0F0u);
                }

                // the row's last word (s1 + 12)
                r.s32(a0, g.read<uint32_t>(r.u32(s1) + 12));            // lw a0,12(s1)
                r.u64(a1, r(s5) & 0xFFu);                               // andi a1,s5,0xff (delay slot)
                PES6_CALL(0x1EEDA0u, 0xC8C110u);
                r.s32(s4, r.u32(s4) + 1);                               // addiu s4,s4,1
                r.s32(s2, r.u32(s2) + 20);                              // addiu s2,s2,20
                r.u64(v0, r.s(s4) < 2 ? 1u : 0u);                      // slti v0,s4,2
                r.s32(s1, r.u32(s1) + 4);                               // addiu s1,s1,4 (delay slot, always)
                if (r(v0) == 0) break;
                PES6_BACK(0xC8C124u, 0xC8C0E4u);
            }

            // q = (b * s5) / 255 by the multiply-shift sequence
            r.s32(v0, 0xCB0000u);                                       // lui v0,0xcb
            r.s32(v1, 0x80800000u);                                     // lui v1,0x8080 (sign-extended)
            r.u64(a1, g.read<uint8_t>(r.u32(v0) + 20403));              // lbu a1,20403(v0)
            r.u64(v1, r(v1) | 0x8081u);                                 // ori v1,v1,0x8081
            multiplyWords(c, a1, int32_t(r.u32(s5)), int32_t(r.u32(a1))); // mult a1,s5,a1: a1 = LO
            r.s32(v0, 0xCD0000u);                                       // lui v0,0xcd
            r.s32(a0, g.read<uint32_t>(r.u32(v0) - 10984));             // lw a0,-10984(v0)
            multiplyWords(c, 0, int32_t(r.u32(v1)), int32_t(r.u32(a1))); // mult v1,a1: HI/LO
            r.u64(v0, c->hi);                                           // mfhi v0
            r.s32(v1, r.u32(a1) >> 31);                                 // srl v1,a1,31
            r.s32(v0, r.u32(v0) + r.u32(a1));                           // addu v0,v0,a1
            r.s32(v0, uint32_t(int32_t(r.u32(v0)) >> 7));               // sra v0,v0,7
            r.s32(v0, r.u32(v0) + r.u32(v1));                           // addu v0,v0,v1
            r.u64(a1, r(v0) & 0xFFu);                                   // andi a1,v0,0xff (delay slot)
            PES6_CALL(0x1EEDA0u, 0xC8C160u);
            return frame.restoreAndReturn(0xC8C184u);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // A1B390. Gate on a byte (role inferred). a0 points at a byte k. Result 1 when k differs from the flag byte at
        // 0x591E4C and the flag is set; else 1 when the byte 0x591E18 is set; else the tests of 0x5926FD (== 1), 0xCBCC62
        // (== 0), 0x5926FE (== 5) and, when those hold, 0xBC2B50 on the row of the byte 0xCBD269 (mod 23, 255 -> 1) decides
        // (0 when it returns nonzero, else 1). When 0x5926FD is not 1, 0x9E1C90 returns: 1 when its low byte is 5.
        // The back branches (0xA1B3C4, 0xA1B45C, 0xA1B47C, 0xA1B484) are checkpoints, as in the original.
        Result gateOnByte(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;
            const uint32_t ptr = r.u32(a0);

            r.u64(v1, g.read<uint8_t>(ptr));                            // lbu v1,0(a0)
            r.s32(v0, 0x590000u);                                       // lui v0,0x59
            const uint8_t flag = g.read<uint8_t>(0x591E4Cu);            // lbu v0,7756(v0)
            r.u64(v0, flag);
            if (r(v1) != r(v0) && flag != 0)                            // beq (not taken), beqz (not taken)
            {
                r.s32(v0, 1);                                           // a1b3b4: b a1b48c; li v0,1
                return frame.restoreAndReturn(0xA1B490u);
            }

            // a1b3bc: the byte 0x591E18 set: 1 through the back branch at 0xA1B3C4
            r.s32(v0, 0x590000u);
            const uint8_t b18 = g.read<uint8_t>(0x591E18u);             // lbu v0,7704(v0)
            r.u64(v0, b18);
            if (b18 != 0)
            {
                c->branch_pc = 0xA1B3C4u;
                c->in_delay_slot = false;
                if (g.backEdge(0xA1B3B4u)) return Result::Resumed;
                r.s32(v0, 1);
                return frame.restoreAndReturn(0xA1B490u);
            }

            // a1b3cc: the byte 0x5926FD decides between the row test and 0x9E1C90
            r.s32(v0, 0x590000u);
            r.u64(a0, 1);                                               // li a0,1
            const uint8_t b9981 = g.read<uint8_t>(0x5926FDu);           // lbu v0,9981(v0)
            r.u64(v0, b9981);
            if (r(v0) != r(a0))
            {
                // a1b46c: 0x9E1C90, then its low byte == 5 gives 1
                c->branch_pc = 0xA1B46Cu;
                c->in_delay_slot = false;
                if (!g.call(0x9E1C90u, 0xA1B46Cu)) return Result::Resumed;
                r.u64(v1, r(v0) & 0xFFu);                               // andi v1,v0,0xff
                r.s32(v0, 5);                                           // li v0,5
                if (r(v1) != r(v0))
                {
                    // bnel taken: li v0,1, then the back branch 0xA1B47C -> 0xA1B45C, where beqz falls through to 0
                    r.s32(v0, 1);
                    c->branch_pc = 0xA1B47Cu;
                    c->in_delay_slot = false;
                    if (g.backEdge(0xA1B45Cu)) return Result::Resumed;
                    r.u64(v0, 0);                                       // a1b460: b a1b48c; move v0,zero
                    return frame.restoreAndReturn(0xA1B490u);
                }
                // a1b484: b a1b45c (back) with v0 = 0, then beqz taken to 0xA1B3B4 (back)
                r.u64(v0, 0);
                c->branch_pc = 0xA1B484u;
                c->in_delay_slot = false;
                if (g.backEdge(0xA1B45Cu)) return Result::Resumed;
                c->branch_pc = 0xA1B45Cu;
                c->in_delay_slot = false;
                if (g.backEdge(0xA1B3B4u)) return Result::Resumed;
                r.s32(v0, 1);
                return frame.restoreAndReturn(0xA1B490u);
            }

            // a1b3e0: the byte 0xCBCC62 must be 0, the byte 0x5926FE must be 5 (else the zero result)
            r.s32(v0, 0xCC0000u);
            const uint8_t x = g.read<uint8_t>(0xCBCC62u);               // lbu v0,-13214(v0)
            r.u64(v0, x);
            bool zeroResult = x != 0;
            if (!zeroResult)
            {
                r.s32(v0, 0x590000u);
                r.s32(v1, 5);                                           // li v1,5
                r.u64(v0, g.read<uint8_t>(0x5926FEu));                  // lbu v0,9982(v0)
                zeroResult = r(v0) != r(v1);
            }
            if (!zeroResult)
            {
                // the row of the byte 0xCBD269: 255 keeps index 1, else the byte mod 23
                r.s32(v0, 0xCC0000u);
                r.s32(v1, 255);                                         // li v1,255
                r.u64(a1, g.read<uint8_t>(0xCBD269u));                  // lbu a1,-11671(v0)
                if (r(a1) != r(v1))
                {
                    r.s32(v0, 23);                                      // li v0,23
                    divide32(c, int32_t(r.u32(a1)), 23);                // div zero,a1,v0
                    r.u64(a0, c->hi);                                   // mfhi a0
                }
                r.s32(v1, r.u32(a0) << 3);                              // sll v1,a0,3
                r.s32(v0, 0x590000u);                                   // lui v0,0x59
                r.s32(v1, r.u32(v1) + r.u32(a0));                       // addu v1,v1,a0
                r.s32(v0, r.u32(v0) - 6736u);                           // addiu v0,v0,-6736
                r.s32(v1, r.u32(v1) << 6);                              // sll v1,v1,6
                r.u64(a1, 2);                                           // li a1,2
                r.u64(a2, 0);                                           // move a2,zero
                r.s32(a0, r.u32(v0) + r.u32(v1));                       // addu a0,v0,v1 (delay slot of jal)
                PES6_CALL(0xBC2B50u, 0xA1B440u);
                zeroResult = r(v0) == 0;
                if (!zeroResult)
                {
                    r.u64(v0, 0);                                       // b a1b45c; li v0,1; beqz falls to a1b460
                    return frame.restoreAndReturn(0xA1B490u);
                }
            }

            // a1b458: move v0,zero; the beqz at 0xA1B45C is taken back to 0xA1B3B4, which gives 1
            r.u64(v0, 0);
            c->branch_pc = 0xA1B45Cu;
            c->in_delay_slot = false;
            if (g.backEdge(0xA1B3B4u)) return Result::Resumed;
            r.s32(v0, 1);
            return frame.restoreAndReturn(0xA1B490u);
        }

#undef PES6_BACK
#undef PES6_CALL
    }

    void addW17Rewrites()
    {
        // maxCycles: an upper bound of one call; stackBytes: how far below sp it writes (callee frames included when
        // it calls); wholeRam: it writes through pointers or calls, so the check compares the whole RAM
        auto w17 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns, uint32_t maxCycles, uint32_t stackBytes,
                      uint32_t maxCheckpoints, bool wholeRam) {
            Rewrite r{.name = name, .group = "w17", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = maxCycles, .maxCheckpoints = maxCheckpoints,
                      .stackBytes = stackBytes, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = wholeRam;
            add(r);
        };
        w17("Pes6Match_ZoneAttributeLookup", 0xC76950, zoneAttributeLookup, 1u << v0, 64, 0, 4, false);
        // excluded 14/12: the match with a human player diverges with it alone (bisection, 14/12)
        // w17("Pes6Match_OutOfBandLatch", 0x9B21E0, outOfBandLatch, 0, 400000, 4096, 50000, true);
        w17("Pes6Match_ClassifyAttackingZone", 0x992DF0, classifyAttackingZone, 1u << v0, 96, 0, 4, false);
        w17("Pes6Geom_TetrahedronGate", 0x9A9B30, tetrahedronGate, 0, 128, 64, 4, false);
        // excluded 14/12: the match with a human player diverges with it alone (bisection to vb5200, 14/12)
        // w17("Pes6Match_EligibilityGate", 0xA250A0, eligibilityGate, 1u << v0, 400000, 4096, 50000, true);
        w17("Pes6Player_WriteCodeEntry", 0x96D0A0, writeCodeEntry, 0, 160, 0, 4, true);
        w17("Pes6Match_IndexedRowUpdate", 0xAB4370, indexedRowUpdate, 1u << v0, 400000, 4096, 50000, true);
        w17("Pes6Match_RowActionGate", 0xBF65B0, rowActionGate, 1u << v0, 400000, 4096, 50000, true);
        w17("Pes6Player_RangeCheckEntry", 0xB9ECE0, rangeCheckEntry, 1u << v0, 400000, 4096, 50000, true);
        // excluded 14/12: writes a RAM byte the original does not (windowed check)
        // w17("Pes6Match_ByteFanOutTables", 0xC8C0A0, broadcastByteToTables, 1u << v0, 400000, 4096, 50000, true);
        w17("Pes6Match_GateOnByte", 0xA1B390, gateOnByte, 1u << v0, 400000, 4096, 50000, true);
    }
}
