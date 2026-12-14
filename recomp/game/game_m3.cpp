// Match overlay, medium-sized logic (group "m3"). Written by hand from the recompiled code; every rewrite leaves the
// emulated machine as the original does (results, scratch registers with their upper halves, hi/lo, stack bytes).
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
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, t8, t9, gp = 28, spr, s8, ra = 31
        };

        // The registers as the game's code sees them; only the low 64 bits are written (as the recompiled code
        // does), so the upper halves stay what the last quadword load or the caller left.
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            void vec(int r, __m128i v) { SET_GPR_VEC(c, r, v); }
        };

        // Prologue/epilogue of a function that saves s0..s7 (and s8 when saved == 9) with SQ below the saved ra.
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

        // A call / backward branch of the original: the delay slot has already been executed by the caller.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // mult rd, rs, rt: the 64-bit product goes to hi/lo (both sign-extended halves) and its low word to rd.
        void product(R5900Context *c, int dest, uint64_t value)
        {
            c->lo = uint64_t(int64_t(int32_t(value)));
            c->hi = uint64_t(int64_t(int32_t(value >> 32)));
            if (dest) SET_GPR_S32(c, dest, int32_t(value));
        }

        void multiply(R5900Context *c, int dest, int lhs, int rhs)
        {
            product(c, dest, int64_t(GPR_S32(c, lhs)) * GPR_S32(c, rhs));
        }

        // divu: quotient to lo, remainder to hi (both sign-extended words); a zero divisor gives -1 / dividend
        void divideUnsigned(R5900Context *c, uint32_t value, uint32_t divisor)
        {
            if (divisor == 0)
            {
                c->lo = ~uint64_t(0);
                c->hi = uint64_t(int64_t(int32_t(value)));
                return;
            }
            c->lo = uint64_t(int64_t(int32_t(value / divisor)));
            c->hi = uint64_t(int64_t(int32_t(value % divisor)));
        }

        // Match globals used by the substitution code.
        constexpr uint32_t kClockTicksLeft = 0x591E0C;   // Pes6MatchClock_Remaining
        constexpr uint32_t kClockExtraTicks = 0x591E10;  // Pes6MatchClock_Extra (s16)
        constexpr uint32_t kTicksPerSecond = 0x591BE4;   // u8
        constexpr uint32_t kSubsBudget = 0x591EF6;       // u8[team]: pending-substitution count
        constexpr uint32_t kSubsUsed = 0x591EF8;         // u8[team]: substitutions made
        constexpr uint32_t kHalfOver = 0x591F13;         // u8: the half's time has run out
        constexpr uint32_t kLineups = 0x591A90;          // 139 bytes per team; 8-byte entries, id at +0x53
        constexpr uint32_t kTeamPlayers = 0x592980;      // 26880 bytes per team, 840 per player record

        // C2FE10 Pes6Match_UpdateSubstitutionTracker(tracker, mode) -> 1 when a substitution decision was armed.
        // tracker: +00 team, +04 last clock seen, +08 last stoppage seen, +0C armed time, +10 delay (ticks),
        // +15 average fitness-like score (sum of (rec+0x89 & 7) over eligible players / their count), +8C u8[11] squad ids.
        Result updateSubstitutionTracker(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 208, 144, 9, 0};
            if (!frame.enter()) return Result::Declined;
            const uint32_t sp = g.sp();
            constexpr int tracker = s5, team = s0, listed = s3, slot = s4, id = s2, record = s1, teamRecs = s6, usedPtr = s7,
                          lineup = s8;
            auto leave = [&] { return frame.restoreAndReturn(0xC301AC); };
            auto leaveWith = [&](uint64_t result) { r.u64(v0, result); return leave(); };

            r.u64(tracker, r(a0));
            r.u64(listed, 0);
            r.u64(team, g.read<uint8_t>(r.u32(a0)));
            g.write<uint32_t>(sp + 204, r.u32(a1)); // mode, kept for the later calls
            PES6_CALL(0xC32210, 0xC2FE48);          // is this team's tracker active
            if (!r(v0)) return leaveWith(0);

            PES6_CALL(0x9A0270, 0xC2FE60);          // current match time
            r.u64(v0, r(v0) & 0xFF);
            g.write128(sp + 176, c->r[v0]);

            // Time gate: either the running clock moved since the last visit, or the stoppage time did by 3 seconds.
            r.s32(v0, 0x590000);
            r.s32(v0, g.read<uint32_t>(kClockTicksLeft));
            if (r(v0))
            {
                r.vec(v0, g.read<__m128i>(sp + 176));
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, g.read<uint32_t>(r.u32(tracker) + 4));
                r.s32(v0, r.u32(v1) - r.u32(v0));
                if (!r(v0)) return leaveWith(0);
                g.write<uint32_t>(r.u32(tracker) + 4, r.u32(v1));
            }
            else
            {
                r.s32(v0, 0x590000);
                r.s32(a1, int32_t(int16_t(g.read<uint16_t>(kClockExtraTicks))));
                if (r.s(a1) <= 0) return leaveWith(0);
                r.s32(v0, 0x590000);
                r.s32(a0, g.read<uint32_t>(r.u32(tracker) + 8));
                r.u64(v1, g.read<uint8_t>(kTicksPerSecond));
                r.s32(a0, r.u32(a0) - r.u32(a1));
                r.s32(v0, r.u32(v1) << 1);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, r(a0) < r(v0));
                if (r(v0)) return leaveWith(0);
                g.write<uint32_t>(r.u32(tracker) + 8, r.u32(a1));
            }

            // Is a substitution pending (budget left or armed time set)?
            r.s32(v0, kSubsBudget);
            r.s32(v0, r.u32(v0) + r.u32(team));
            r.u64(v0, g.read<uint8_t>(r.u32(v0)));
            bool pending = r.s(v0) > 0;
            if (!pending)
            {
                r.s32(v0, g.read<uint32_t>(r.u32(tracker) + 12));
                pending = r(v0) != 0;
            }

            if (pending)
            {
                // Walk the squad: find a player whose substitution entry is not yet listed.
                r.s32(v0, r.u32(team) << 4);
                r.s32(v1, 0x590000);
                r.s32(a1, r.u32(v0) - r.u32(team));
                r.s32(v1, r.u32(v1) + 10624);
                r.s32(a0, r.u32(a1) << 3);
                r.s32(v0, 0x590000);
                r.s32(a0, r.u32(a0) - r.u32(a1));
                r.s32(v0, r.u32(v0) + 7680);
                r.s32(a0, r.u32(a0) << 8);
                r.s32(v0, r.u32(v0) + r.u32(team));
                r.s32(teamRecs, r.u32(v1) + r.u32(a0));
                r.s32(usedPtr, r.u32(v0) + 248);
                r.s32(v1, 139);
                r.s32(v0, r.u32(v0) + 246);
                multiply(c, v1, team, v1);
                g.write128(sp + 160, c->r[v0]); // &kSubsBudget[team]
                r.s32(v0, 0x590000);
                r.u64(slot, 0);
                r.s32(v0, r.u32(v0) + 6800);
                r.s32(lineup, r.u32(v0) + r.u32(v1));
                for (;;)
                {
                    r.s32(id, r.u32(tracker) + r.u32(slot));
                    r.u64(a0, r(tracker));
                    r.u64(team, g.read<uint8_t>(r.u32(id) + 140)); // the player's squad id (s0 is reused)
                    r.u64(a1, r(team));
                    PES6_CALL(0xC32010, 0xC30008); // can this player be replaced
                    if (r(v0))
                    {
                        r.s32(v0, r.u32(team) << 4);
                        r.s32(v1, r.u32(v0) - r.u32(team));
                        r.s32(v0, r.u32(v1) << 3);
                        r.s32(v0, r.u32(v0) - r.u32(v1));
                        r.s32(v0, r.u32(v0) << 3);
                        r.s32(record, r.u32(teamRecs) + r.u32(v0));
                        r.u64(v0, g.read<uint8_t>(r.u32(record) + 248));
                        bool blocked = r(v0) != 0;
                        if (!blocked)
                        {
                            r.u64(v0, g.read<uint8_t>(r.u32(record) + 249));
                            blocked = r(v0) != 0;
                        }
                        if (blocked)
                        {
                            r.u64(v0, 0);
                            PES6_BACK(0xC30128, 0xC30068);
                        }
                        else
                        {
                            r.u64(team, g.read<uint8_t>(r.u32(record) + 258));
                            PES6_CALL(0x9A0270, 0xC30048);
                            r.u64(v0, r(v0) & 0xFF);
                            r.s32(v0, r.u32(v0) - 5);
                            r.u64(at, r.s(v0) < r.s(team));
                            if (!r(at))
                            {
                                r.s32(a0, r.u32(record) + 240);
                                r.s32(a1, 1);
                                PES6_CALL(0x277220, 0xC30134); // flag the player record
                                PES6_BACK(0xC3013C, 0xC30068);
                            }
                            else
                                r.u64(v0, 0);
                        }
                    }

                    // v0 == 2: look the id up in this team's list of substitutions already made.
                    r.s32(v1, 2);
                    if (r(v0) == r(v1))
                    {
                        r.vec(v0, g.read<__m128i>(sp + 160));
                        r.u64(a2, g.read<uint8_t>(r.u32(usedPtr)));
                        r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                        r.s32(a0, r.u32(v0) + r.u32(a2));
                        r.u64(at, r.s(a2) < r.s(a0));
                        r.s32(listed, 1);
                        if (r(at))
                        {
                            r.u64(v1, g.read<uint8_t>(r.u32(id) + 140));
                            r.s32(v0, r.u32(a2) << 3);
                            r.s32(a1, r.u32(lineup) + r.u32(v0));
                            for (;;)
                            {
                                r.u64(v0, g.read<uint8_t>(r.u32(a1) + 83));
                                if (r(v1) == r(v0))
                                {
                                    r.u64(listed, 0);
                                    break;
                                }
                                r.s32(a2, r.u32(a2) + 1);
                                r.u64(v0, r.s(a2) < r.s(a0));
                                r.s32(a1, r.u32(a1) + 8);
                                if (!r(v0)) break;
                                PES6_BACK(0xC300C8, 0xC300A8);
                            }
                        }
                    }

                    if (r(listed)) break;
                    r.s32(slot, r.u32(slot) + 1);
                    r.u64(v0, r.s(slot) < 11);
                    if (!r(v0)) break;
                    PES6_BACK(0xC300E0, 0xC2FFFC);
                }

                if (!r(listed))
                {
                    // Nobody to replace: if the half is not over and the delay has not elapsed, stay quiet.
                    r.s32(v0, 0x590000);
                    r.u64(v0, g.read<uint8_t>(kHalfOver));
                    if (!r(v0))
                    {
                        r.vec(v0, g.read<__m128i>(sp + 176));
                        r.s32(v1, g.read<uint32_t>(r.u32(tracker) + 12));
                        r.u64(a0, r(v0) & 0xFF);
                        r.s32(v0, g.read<uint32_t>(r.u32(tracker) + 16));
                        r.s32(v0, r.u32(v1) + r.u32(v0));
                        r.u64(at, r(a0) < r(v0));
                        if (r(at)) return leaveWith(0);
                    }
                }

                // Reset the tracker's decision state.
                r.u64(a0, r(tracker));
                PES6_CALL(0xC2F020, 0xC30148);
                r.s32(v1, 5);
                PES6_BACK(0xC30150, 0xC2FF00);
            }
            else
                r.s32(v1, 5);

            // Re-arm: delay of 5 ticks, then average a score over the eligible squad members.
            g.write<uint32_t>(r.u32(tracker) + 16, r.u32(v1));
            r.s32(a0, kTeamPlayers);
            r.u64(a2, g.read<uint8_t>(r.u32(tracker)));
            r.u64(v0, 0);
            r.u64(v1, 0);
            r.s32(a1, r.u32(a2) << 4);
            g.write<uint8_t>(r.u32(tracker) + 21, 0);
            r.s32(a2, r.u32(a1) - r.u32(a2));
            r.s32(a1, r.u32(a2) << 3);
            r.s32(a1, r.u32(a1) - r.u32(a2));
            r.s32(a1, r.u32(a1) << 8);
            r.s32(a2, r.u32(a0) + r.u32(a1));
            for (;;)
            {
                r.s32(a0, r.u32(tracker) + r.u32(v1));
                r.u64(a1, g.read<uint8_t>(r.u32(a0) + 140));
                r.s32(a0, r.u32(a1) << 4);
                r.s32(a1, r.u32(a0) - r.u32(a1));
                r.s32(a0, r.u32(a1) << 3);
                r.s32(a0, r.u32(a0) - r.u32(a1));
                r.s32(a0, r.u32(a0) << 3);
                r.s32(a1, r.u32(a2) + r.u32(a0));
                r.u64(a0, g.read<uint8_t>(r.u32(a1) + 212));
                if (r(a0))
                {
                    r.u64(a1, g.read<uint8_t>(r.u32(a1) + 137));
                    r.s32(v0, r.u32(v0) + 1);
                    r.u64(a0, g.read<uint8_t>(r.u32(tracker) + 21));
                    r.u64(a1, r(a1) & 7);
                    r.s32(a0, r.u32(a0) + r.u32(a1));
                    g.write<uint8_t>(r.u32(tracker) + 21, r.u32(a0));
                    PES6_BACK(0xC30168, 0xC2FF60);
                }
                r.s32(v1, r.u32(v1) + 1);
                r.u64(a0, r.s(v1) < 11);
                if (!r(a0)) break;
                PES6_BACK(0xC2FF68, 0xC2FF34);
            }
            if (r.s(v0) > 0)
            {
                r.u64(v1, g.read<uint8_t>(r.u32(tracker) + 21));
                divideUnsigned(c, r.u32(v1), r.u32(v0));
                r.u64(v0, c->lo);
                g.write<uint8_t>(r.u32(tracker) + 21, r.u32(v0));
            }
            r.s32(a1, g.read<uint32_t>(sp + 204));
            r.u64(a0, r(tracker));
            PES6_CALL(0xC2FC70, 0xC2FF8C); // choose / validate the substitution
            if (!r(v0)) return leaveWith(0);
            PES6_CALL(0x9A0270, 0xC30170);
            r.u64(v0, r(v0) & 0xFF);
            g.write<uint32_t>(r.u32(tracker) + 12, r.u32(v0)); // armed at this time
            return leaveWith(1);
        }

        // ---- pitch zone grid ---------------------------------------------------------------------------------------
        // The pitch is x in [-13465, 13465], y in [-8729, 8729], cut into 8 columns of 3366.25 and 6 rows of 2909.67.
        float bitsToFloat(uint32_t bits) { return std::bit_cast<float>(bits); }
        constexpr uint32_t kHalfLength = 0x46526400; // 13465.0
        constexpr uint32_t kLength = 0x46D26400;     // 26930.0
        constexpr uint32_t kHalfWidth = 0x46086400;  // 8729.0
        constexpr uint32_t kWidth = 0x46886400;      // 17458.0
        constexpr uint32_t kCellLength = 0x45526400; // 3366.25
        constexpr uint32_t kCellWidth = 0x4535DAAB;  // 2909.67
        constexpr uint32_t kSoftening = 0x3D4CCCCD;  // 0.05

        // C10E10 Pes6Ai_SplatPositionOnZoneGrid(float *grid /*a0: float[8][6]*/, float x /*f12*/, float y /*f13*/)
        // Adds an inverse-distance weight (normalised to sum 1) of the 3x3 zones around the position's zone to the grid;
        // the zone index is clamped to the edge, so edge zones receive the weights of the neighbours that fall off it.
        Result splatPositionOnZoneGrid(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            float *f = c->f;
            if (!r(a0))
            {
                c->branch_pc = 0xC111F0;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
            const uint32_t sp = g.sp() - 80;
            if ((sp & 15) || !Guest::isPlainRam(sp, 80)) return Result::Declined;
            SET_GPR_S32(c, spr, int32_t(sp));
            const uint32_t weights = sp;       // float[3][3]: zone weights, column-major per kernel column
            const uint32_t rowDist2 = sp + 64; // float[3]: squared y distance to the centre of each kernel row
            const uint32_t rowIndex = sp + 48; // int[3]: clamped zone rows
            auto gridOf = [&] { return r.u32(a0); };

            // Clear the 36-byte weight block.
            r.s32(a1, sp);
            r.s32(v1, 36);
            for (;;)
            {
                g.write<uint8_t>(r.u32(a1), 0);
                r.s32(v1, r.u32(v1) - 1);
                r.s32(a1, r.u32(a1) + 1);
                if (!r(v1)) break;
                PES6_BACK(0xC10E38, 0xC10E24);
            }

            // Zone of the position: column = trunc(8 * (x + 13465) / 26930) in [0, 7], row = trunc(6 * (y + 8729) /
            // 17458) in [0, 5].
            const float x = f[12], y = f[13];
            r.s32(a1, 0x46520000);
            r.s32(v1, 0x46D20000);
            r.u64(a2, r(a1) | 0x6400);
            r.u64(a1, r(v1) | 0x6400);
            r.s32(v1, 0x41000000);
            float t = g.fdiv(ps2::add(bitsToFloat(kHalfLength), x), bitsToFloat(kLength));
            int32_t column = ps2::truncToInt(ps2::mul(bitsToFloat(0x41000000), t));
            r.s32(a1, uint32_t(column));
            if (r.s(a1) <= 0) r.u64(a1, 0);
            r.u64(at, r.s(a1) < 7);
            if (!r(at)) r.s32(a1, 7);
            r.s32(a2, 0x46080000);
            r.s32(v1, 0x46880000);
            r.u64(a3, r(a2) | 0x6400);
            r.u64(a2, r(v1) | 0x6400);
            r.s32(v1, 0x40C00000);
            t = g.fdiv(ps2::add(bitsToFloat(kHalfWidth), y), bitsToFloat(kWidth));
            int32_t row = ps2::truncToInt(ps2::mul(bitsToFloat(0x40C00000), t));
            r.s32(v1, uint32_t(row));
            if (r.s(v1) <= 0) r.u64(v1, 0);
            r.u64(at, r.s(v1) < 5);
            if (!r(at)) r.s32(v1, 5);
            r.s32(a3, r.u32(a1) - 1);

            // Offset of the position from the centre of the zone left-below the kernel's first cell.
            const int32_t firstColumn = int32_t(r.u32(a3)), firstRow = int32_t(r.u32(v1)) - 1;
            r.s32(a2, 0x45520000);
            r.u64(a2, r(a2) | 0x6400);
            const float cellLength = bitsToFloat(kCellLength);
            r.s32(t1, uint32_t(firstRow));
            r.s32(a2, 0x46520000);
            r.u64(t2, r(a2) | 0x6400);
            r.s32(a2, 0x45350000);
            r.u64(t0, r(a2) | 0xDAAB);
            r.s32(a2, 0x46080000);
            const float cellWidth = bitsToFloat(kCellWidth);
            const float halfLength = bitsToFloat(kHalfLength), halfWidth = bitsToFloat(kHalfWidth);
            const float leftEdge = ps2::sub(ps2::mul(cellLength, ps2::fromInt(firstColumn)), halfLength);
            r.u64(a3, r(a2) | 0x6400);
            r.s32(a2, sp);
            const float bottomEdge = ps2::sub(ps2::mul(cellWidth, ps2::fromInt(firstRow)), halfWidth);
            const float dx0 = ps2::sub(x, leftEdge); // f4
            const float dy0 = ps2::sub(y, bottomEdge); // f7
            f[0] = bottomEdge;
            f[1] = halfLength;
            f[2] = cellLength;
            f[3] = leftEdge;
            f[4] = dx0;
            f[7] = dy0;
            f[8] = halfWidth;
            f[9] = cellWidth;

            // Squared distance from the position to the centre of each of the three kernel rows.
            const float half = bitsToFloat(0x3F000000);
            f[3] = 0.0f;
            r.s32(a2, 0x3F000000);
            f[0] = half;
            r.s32(a3, 1);
            r.s32(t0, sp + 64);
            r.s32(a2, 2);
            r.u64(t4, 0);
            r.u64(t2, 0);
            const auto rowDistance2 = [&](float k) {
                float d = ps2::add(half, k);
                d = ps2::mul(cellWidth, d);
                d = ps2::sub(d, halfWidth);
                d = ps2::sub(d, dy0);
                return ps2::mul(d, d);
            };
            g.write<float>(rowDist2, rowDistance2(0.0f));
            r.s32(a3, 0x3F800000);
            r.s32(a2, 0x3D4C0000);
            r.u64(a2, r(a2) | 0xCCCD);
            g.write<float>(rowDist2 + 4, rowDistance2(1.0f));
            const float lastRow = rowDistance2(2.0f);
            g.write<float>(rowDist2 + 8, lastRow);
            f[5] = lastRow;
            f[6] = bitsToFloat(kSoftening);
            f[7] = bitsToFloat(0x3F800000);

            // Weight of each of the 3x3 zones: 1 / (0.05 + distance from the position to the zone's centre).
            for (;;)
            {
                f[5] = ps2::fromInt(int32_t(r.u32(t4)));
                r.s32(a2, (r.u32(t2) << 2) + sp);
                r.u64(t3, 0);
                r.u64(t1, r(t0));
                r.s32(a3, r.u32(a2));
                f[5] = ps2::add(f[0], f[5]);
                f[5] = ps2::mul(f[2], f[5]);
                f[5] = ps2::sub(f[5], f[1]);
                f[5] = ps2::sub(f[5], f[4]);
                f[8] = ps2::mul(f[5], f[5]); // squared x distance to this kernel column's centre
                for (;;)
                {
                    f[5] = g.read<float>(r.u32(t1));
                    f[5] = ps2::add(f[8], f[5]);
                    f[5] = ps2_fsqrt(f[5]);
                    r.s32(t3, r.u32(t3) + 1);
                    r.u64(a2, r.s(t3) < 3);
                    r.s32(t1, r.u32(t1) + 4);
                    f[5] = ps2::add(f[6], f[5]);
                    f[5] = g.fdiv(f[7], f[5]);
                    f[3] = ps2::add(f[3], f[5]); // running total
                    g.write<float>(r.u32(a3), f[5]);
                    r.s32(a3, r.u32(a3) + 4);
                    if (!r(a2)) break;
                    PES6_BACK(0xC11068, 0xC11040);
                }
                r.s32(t4, r.u32(t4) + 1);
                r.u64(a2, r.s(t4) < 3);
                r.s32(t2, r.u32(t2) + 3);
                if (!r(a2)) break;
                PES6_BACK(0xC11078, 0xC1100C);
            }

            // Normalise so the nine weights sum to one.
            f[0] = 0.0f;
            c->fcr31 = (f[0] == f[3]) ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u);
            if (!(c->fcr31 & 0x800000u)) f[3] = g.fdiv(f[7], f[3]);
            r.u64(a3, 0);
            r.s32(t0, sp);
            for (;;)
            {
                f[0] = g.read<float>(r.u32(t0));
                r.s32(a3, r.u32(a3) + 3);
                r.u64(a2, r.s(a3) < 9);
                f[0] = ps2::mul(f[0], f[3]);
                g.write<float>(r.u32(t0), f[0]);
                f[0] = g.read<float>(r.u32(t0) + 4);
                f[0] = ps2::mul(f[0], f[3]);
                g.write<float>(r.u32(t0) + 4, f[0]);
                f[0] = g.read<float>(r.u32(t0) + 8);
                f[0] = ps2::mul(f[0], f[3]);
                g.write<float>(r.u32(t0) + 8, f[0]);
                r.s32(t0, r.u32(t0) + 12);
                if (!r(a2)) break;
                PES6_BACK(0xC110D4, 0xC110A8);
            }

            // Clamped rows of the kernel (zone row - 1 .. + 1, edge replicated).
            r.s32(a2, sp);
            r.s32(a1, r.u32(a1) - 1);
            r.s32(a3, r.u32(v1) - 1);
            r.u64(t1, 0);
            r.s32(t0, rowIndex);
            r.s32(a2, 5);
            for (;;)
            {
                r.s32(v1, r.u32(a3) + r.u32(t1));
                if (r.s(v1) <= 0) r.u64(v1, 0);
                r.u64(at, r.s(v1) < 5);
                if (!r(at)) r.vec(v1, c->r[a2]);
                g.write<uint32_t>(r.u32(t0), r.u32(v1));
                r.s32(t1, r.u32(t1) + 1);
                r.u64(v1, r.s(t1) < 3);
                r.s32(t0, r.u32(t0) + 4);
                if (!r(v1)) break;
                PES6_BACK(0xC11138, 0xC11108);
            }

            // Add the weights into the grid: grid[6 * column + row], columns clamped to [0, 7].
            r.s32(t6, g.read<uint32_t>(rowIndex));
            r.u64(a3, 0);
            r.s32(t4, g.read<uint32_t>(rowIndex + 4));
            r.u64(a2, 0);
            r.s32(t2, g.read<uint32_t>(rowIndex + 8));
            r.s32(v1, 7);
            for (;;)
            {
                r.s32(t3, r.u32(a1) + r.u32(a3));
                if (r.s(t3) <= 0) r.u64(t3, 0);
                r.u64(at, r.s(t3) < 7);
                if (!r(at)) r.vec(t3, c->r[v1]);
                r.s32(t1, r.u32(a2) << 2);
                r.s32(t0, r.u32(t3) << 1);
                r.s32(t0, r.u32(t0) + r.u32(t3));
                r.s32(t1, r.u32(t1) + sp);
                r.s32(t8, r.u32(t1));
                r.s32(t7, r.u32(t0) << 1); // 6 * column
                r.s32(t1, r.u32(t7) + r.u32(t6));
                r.s32(t0, r.u32(t7) + r.u32(t4));
                r.s32(t1, r.u32(t1) << 2);
                r.s32(t0, r.u32(t0) << 2);
                r.s32(t5, gridOf() + r.u32(t1));
                r.s32(t3, gridOf() + r.u32(t0));
                f[3] = g.read<float>(r.u32(t5));
                r.s32(t0, r.u32(t7) + r.u32(t2));
                f[0] = g.read<float>(r.u32(t8));
                r.s32(t0, r.u32(t0) << 2);
                f[2] = g.read<float>(r.u32(t8) + 4);
                r.s32(t1, gridOf() + r.u32(t0));
                r.s32(a3, r.u32(a3) + 1);
                r.s32(a2, r.u32(a2) + 3);
                f[1] = g.read<float>(r.u32(t8) + 8);
                r.u64(t0, r.s(a3) < 3);
                f[0] = ps2::add(f[3], f[0]);
                g.write<float>(r.u32(t5), f[0]);
                f[0] = g.read<float>(r.u32(t3));
                f[0] = ps2::add(f[0], f[2]);
                g.write<float>(r.u32(t3), f[0]);
                f[0] = g.read<float>(r.u32(t1));
                f[0] = ps2::add(f[0], f[1]);
                g.write<float>(r.u32(t1), f[0]);
                if (!r(t0)) break;
                PES6_BACK(0xC111E8, 0xC11154);
            }

            r.s32(spr, sp + 80);
            c->branch_pc = 0xC111F0;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // ---- heading sectors -----------------------------------------------------------------------------------------
        // A heading is a u16 angle (0x10000 = full turn); the pitch is cut into 8 sectors of 0x2000 centred on the
        // multiples of 0x2000. kSectorCost[sector] is how unattractive a heading in that sector is (the lower the
        // better; 50 and 81 are the "clear" and "blocked" thresholds the heading searches use).
        constexpr uint32_t kSectorCost = 0xCB5374;
        constexpr uint32_t kSectorCostBase = 0xCB52A0; // the same table seen from 0xD4 below, indexed by a byte id
        constexpr uint32_t kSectorFallbackLists = 0xC9A370; // u32[8]: per-sector list (255 terminated) of fallback ids
        constexpr uint32_t kFallbackHeadings = 0xCB9950;    // u16[id]: heading of a fallback id

        // 9513C0 Pes6Ai_PickFreeHeading(a0, wanted a1, out *blocked a2) -> a heading with a low sector cost, or 0xFFFF.
        // Starts from the wanted heading rounded to its sector, asks 0x967760/0x9B3070/0x9B32D0 for neighbouring
        // candidates and keeps the first of the cheapest; sets *a2 = 1 when even that one is blocked (cost >= 81).
        Result pickFreeHeading(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 144, 96, 6, 0};
            if (!frame.enter()) return Result::Declined;
            constexpr int heading = s1, rounded = s4, spread = s3, best = s5, blocked = s0, side = s2;
            const auto u16of = [&](int reg) { return r(reg) & 0xFFFF; };

            // The idiom the compiler emits for kSectorCost[sector(h)]: leaves the intermediate registers as it does.
            const auto sectorLookup = [&](uint32_t h, int x, int y, int addr, int dst) {
                r.s32(x, (h & 0xFFFF) + 4096);
                r.u64(y, r(x) & 0xE000);
                r.s32(x, r.u32(y) >> 13);
                r.u64(y, r(x) & 0xFFFF);
                r.s32(x, kSectorCost);
                r.s32(addr, r.u32(x) + r.u32(y));
                r.u64(dst, g.read<uint8_t>(r.u32(addr)));
            };

            r.u64(v1, 0xFFFF);
            r.u64(best, r(v1) & 0xFFFF);
            r.u64(heading, r(a1));
            r.u64(v0, u16of(heading));
            g.write<uint8_t>(r.u32(a2), 0);
            r.u64(blocked, r(a2));
            if (r(v0) == r(v1)) r.u64(heading, 0); // no heading given: straight ahead

            // Round the wanted heading to its sector, then the answer of 0x967760 to its sector.
            r.u64(v0, u16of(heading));
            r.s32(v0, r.u32(v0) + 4096);
            r.u64(v0, r(v0) & 0xE000);
            r.u64(heading, r(v0) & 0xFFFF);
            PES6_CALL(0x967760, 0x95140C);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(a1, r(heading));
            r.s32(v0, r.u32(v0) + 4096);
            r.u64(v0, r(v0) & 0xE000);
            r.u64(rounded, r(v0) & 0xFFFF);
            r.u64(a0, r(rounded));
            PES6_CALL(0x9B3070, 0x951428); // angular distance between the two
            r.u64(spread, u16of(v0));
            r.u64(at, r.s(spread) < 6144);
            if (r(at)) r.u64(best, u16of(heading)); // within 0x1800: the wanted sector will do

            r.u64(v1, u16of(best));
            r.u64(v0, 0xFFFF);
            if (r(v1) == r(v0))
            {
                // Nothing chosen yet: try the point 0x2000 from the second sector towards the wanted heading.
                r.u64(a0, r(heading));
                r.u64(a1, r(rounded));
                r.s32(a2, 8192);
                PES6_CALL(0x9B32D0, 0x951878);
                r.u64(side, u16of(v0));
                r.u64(a0, r(heading));
                r.u64(a1, r(side));
                PES6_CALL(0x9B3070, 0x951888);
                r.u64(v0, u16of(v0));
                r.u64(at, r.s(v0) < 8193);
                bool takeSide = false;
                if (r(at))
                {
                    sectorLookup(r.u32(side), v0, v1, v0, v0);
                    r.u64(at, r.s(v0) < 50);
                    takeSide = r(at) != 0;
                }
                if (takeSide)
                {
                    r.u64(best, u16of(side));
                    PES6_BACK(0x9518DC, 0x951454);
                }
                else
                {
                    sectorLookup(r.u32(heading), v0, v1, v0, v0);
                    r.u64(at, r.s(v0) < 50);
                    if (!r(at))
                        PES6_BACK(0x951918, 0x951454);
                    else
                    {
                        r.u64(best, u16of(heading));
                        PES6_BACK(0x951920, 0x951454);
                    }
                }
            }

            // Still nothing and the two sectors are close: take the cheaper of the wanted and the rounded sector.
            r.u64(v1, u16of(best));
            r.u64(v0, 0xFFFF);
            if (r(v1) == r(v0))
            {
                r.u64(at, r.s(spread) < 10240);
                if (r(at))
                {
                    sectorLookup(r.u32(heading), v0, v1, v1, a0);
                    sectorLookup(r.u32(rounded), v0, v1, v0, v0);
                    r.u64(at, r.s(a0) < r.s(v0));
                    r.u64(best, r(at) ? u16of(heading) : u16of(rounded));
                }
            }

            // Wider apart: ask 0x9B32D0 for a heading 0x2000 off the wanted one and keep the cheapest of the three.
            r.u64(v1, u16of(best));
            r.u64(v0, 0xFFFF);
            if (r(v1) == r(v0))
            {
                r.u64(at, r.s(spread) < 18432);
                if (r(at))
                {
                    r.u64(a1, r(rounded));
                    r.u64(a0, r(heading));
                    r.s32(a2, 8192);
                    PES6_CALL(0x9B32D0, 0x951504);
                    r.u64(v1, u16of(v0));       // candidate 1
                    r.u64(a1, u16of(heading));
                    r.s32(a0, r.u32(a1) - r.u32(v1));
                    r.s32(v0, 0x10000);
                    r.s32(v0, r.u32(a0) + r.u32(v0));
                    r.u64(at, 0x8001);
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < r.s(at));
                    // candidate 2: the wanted heading turned 0x2000 to the other side of candidate 1
                    r.s32(v0, r(at) ? r.u32(a1) - 8192 : r.u32(a1) + 8192);
                    r.u64(v0, r(v0) & 0xFFFF);
                    sectorLookup(r.u32(a1), a0, a1, a1, a3);
                    r.s32(a0, r.u32(v1) + 4096);
                    r.u64(a1, r(a0) & 0xE000);
                    r.s32(a0, r.u32(a1) >> 13);
                    r.u64(a2, r(a0) & 0xFFFF);
                    r.u64(a1, r(a3) & 0xFF);
                    r.s32(a0, kSectorCost);
                    r.s32(a0, r.u32(a0) + r.u32(a2));
                    r.u64(a2, g.read<uint8_t>(r.u32(a0)));
                    r.u64(at, r.s(a2) < r.s(a1));
                    if (r(at))
                    {
                        // candidate 1 beats the wanted heading: the better of candidates 1 and 2 (1 on a tie)
                        sectorLookup(r.u32(v0), a0, a1, a0, a0);
                        r.u64(at, r.s(a0) < r.s(a2));
                        r.u64(best, r(at) ? u16of(v0) : u16of(v1));
                    }
                    else
                    {
                        // the better of the wanted heading and candidate 2 (the wanted one on a tie)
                        r.u64(v1, u16of(v0));
                        sectorLookup(r.u32(v1), v1, a0, v1, v1);
                        r.u64(at, r.s(v1) < r.s(a1));
                        r.u64(best, r(at) ? u16of(v0) : u16of(heading));
                    }
                }
            }

            // Still nothing: the fallback list of the wanted heading's sector (ids ending with 255), first id cheap enough.
            r.u64(v1, u16of(best));
            r.u64(v0, 0xFFFF);
            if (r(v1) == r(v0))
            {
                // The eight list pointers are copied below sp (the original moves them through f0..f5).
                for (uint32_t i = 0; i < 8; ++i)
                    g.write<uint32_t>(r.u32(spr) + 112 + 4 * i, g.read<uint32_t>(kSectorFallbackLists + 4 * i));
                // The float registers the copy went through (lwc1 / swc1 pairs).
                const auto loadFloat = [&](int n, uint32_t addr) {
                    const uint32_t bits = g.read<uint32_t>(addr);
                    std::memcpy(&c->f[n], &bits, 4);
                };
                loadFloat(0, 0xC9A38C);
                loadFloat(1, 0xC9A388);
                loadFloat(2, 0xC9A384);
                loadFloat(3, 0xC9A380);
                loadFloat(4, 0xC9A37C);
                loadFloat(5, 0xC9A378);
                r.s32(v0, 0xCA0000);
                r.s32(v1, 0xCA0000);
                r.u64(v0, u16of(heading));
                r.s32(v1, r.u32(v0) + 4096);
                r.u64(v0, r(v1) & 0xFFFF);
                r.s32(v0, r.u32(v0) >> 13); // the sector
                r.s32(v1, 0xCB0000);
                r.s32(v0, r.u32(v0) << 2);
                r.u64(a3, 0);
                r.s32(v0, r.u32(v0) + r.u32(spr));
                r.s32(a0, 255);
                r.s32(a2, g.read<uint32_t>(r.u32(v0) + 112));
                r.s32(v1, r.u32(v1) + 0x52A0);
                for (;;)
                {
                    r.u64(v0, r.s(a3) < 5);
                    if (!r(v0))
                    {
                        r.u64(v0, 0xFFFF);
                        break;
                    }
                    r.s32(v0, r.u32(a2) + r.u32(a3));
                    r.u64(a1, g.read<uint8_t>(r.u32(v0)));
                    if (r(a1) == r(a0))
                    {
                        r.u64(v0, 0xFFFF);
                        r.u64(v0, r(v0) & 0xFFFF);
                        PES6_BACK(0x951928, 0x951720);
                        break;
                    }
                    r.s32(v0, r.u32(v1) + r.u32(a1));
                    r.u64(v0, g.read<uint8_t>(r.u32(v0) + 212));
                    r.u64(at, r.s(v0) < 51);
                    if (r(at))
                    {
                        r.s32(v0, 0xCB0000);
                        r.s32(v1, r.u32(a1) << 1);
                        r.s32(v0, r.u32(v0) - 0x66B0);
                        r.s32(v0, r.u32(v0) + r.u32(v1));
                        r.u64(v0, g.read<uint16_t>(r.u32(v0)));
                        PES6_BACK(0x951940, 0x951720);
                        break;
                    }
                    r.s32(a3, r.u32(a3) + 1);
                    PES6_BACK(0x951714, 0x9516DC);
                }
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(best, u16of(v0));
            }

            // Last resort: the cheapest of the eight sector headings (first of the cheapest).
            r.u64(v1, u16of(best));
            r.u64(v0, 0xFFFF);
            if (r(v1) == r(v0))
            {
                r.s32(a0, 0xCB0000);
                r.u64(a3, 99);
                r.u64(a2, 0);
                r.u64(a1, 0);
                r.s32(a0, r.u32(a0) + 0x52A0);
                for (;;)
                {
                    r.u64(v0, u16of(a1));
                    r.s32(v0, r.u32(v0) + 4096);
                    r.u64(v1, r(v0) & 0xE000);
                    r.s32(v0, r.u32(v1) >> 13);
                    r.u64(v1, r(v0) & 0xFFFF);
                    r.s32(v1, r.u32(a0) + r.u32(v1));
                    r.u64(v0, r(a3) & 0xFF);
                    r.u64(v1, g.read<uint8_t>(r.u32(v1) + 212));
                    r.u64(at, r.s(v1) < r.s(v0));
                    if (r(at))
                    {
                        r.u64(v0, u16of(a1));
                        r.s32(v0, r.u32(v0) + 4096);
                        r.u64(v1, r(v0) & 0xE000);
                        r.s32(v0, r.u32(v1) >> 13);
                        r.u64(v0, r(v0) & 0xFFFF);
                        r.u64(best, u16of(a1));
                        r.s32(v0, r.u32(a0) + r.u32(v0));
                        r.u64(a3, g.read<uint8_t>(r.u32(v0) + 212));
                    }
                    r.s32(a2, r.u32(a2) + 1);
                    r.u64(v0, r.s(a2) < 8);
                    r.s32(a1, r.u32(a1) + 8192);
                    if (!r(v0)) break;
                    PES6_BACK(0x9517B8, 0x951748);
                }
            }

            // Prefer the wanted sector when it is cheaper; flag the answer when it is blocked.
            sectorLookup(r.u32(heading), v0, v1, v1, a0);
            sectorLookup(r.u32(best), v0, v1, v0, v0);
            r.u64(at, r.s(a0) < r.s(v0));
            if (r(at)) r.u64(best, u16of(heading));
            sectorLookup(r.u32(best), v0, v1, v0, v0);
            r.u64(at, r.s(v0) < 81);
            if (!r(at))
            {
                r.s32(v0, 1);
                g.write<uint8_t>(r.u32(blocked), r.u32(v0));
                PES6_BACK(0x951948, 0x95186C);
            }
            r.u64(v0, r(best));
            return frame.restoreAndReturn(0x95196C);
        }
    }

    void addM3Rewrites()
    {
        auto logic = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "m3", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        logic("Pes6Match_UpdateSubstitutionTracker", 0xC2FE10, updateSubstitutionTracker, 1u << v0);
        logic("Pes6Ai_SplatPositionOnZoneGrid", 0xC10E10, splatPositionOnZoneGrid);
        logic("Pes6Ai_PickFreeHeading", 0x9513C0, pickFreeHeading, 1u << v0);
    }
}
