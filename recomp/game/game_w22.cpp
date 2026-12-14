// Match overlay rewrites, wave 22 (group "w22"). Hex offsets are the original's addresses.
// Every function is restructured by hand: the register, stack and cycle contract of the original is kept
// (docs/REWRITE.md §1), the control flow is written as loops and named locals. Registers the original
// writes are written back at each exit with the same 32-bit sign-extended values the original produces.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <cstdint>

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, t8, t9, gp = 28, spr, s8, ra = 31
        };

        // The stack frame of a function that saves ra: the original's `addiu sp` and `sd ra` (and the
        // callee-saved registers when there are any). enter() declines when the frame is not plain RAM.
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

        // A guest call of the original at `site` (JAL): false = the callee or the scheduler stopped.
        bool callFrom(Guest &g, uint32_t target, uint32_t site)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
            return g.call(target, site);
        }

        // A 32-bit result as addu, addiu and lw leave it in the low 64 bits of the register.
        void setS32(R5900Context *c, int reg, uint32_t value)
        {
            SET_GPR_S32(c, reg, int32_t(value));
        }

        // A taken backward branch of the original: the cycles are charged by the checkpoint and the
        // scheduler may stop there (true: the original resumes at `head`).
        bool backBranch(Guest &g, uint32_t site, uint32_t head)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
            return g.backEdge(head);
        }

        // Returns `result` with the team index left in a2, as the original's early exits do.
        Result leave(Guest &g, uint32_t result, uint32_t team)
        {
            setS32(g.ctx(), v0, result);
            setS32(g.ctx(), a2, team);
            g.ret();
            return Result::Done;
        }

        // The list has no pairs. The original clears at and t3, and its backward branch to the
        // tail returns 1 (v0 is 0 in the branch's delay slot, 1 after the stop).
        Result noPairs(Guest &g, uint32_t team)
        {
            auto *c = g.ctx();
            setS32(c, a2, team);
            setS32(c, t3, 0);
            setS32(c, at, 0);
            setS32(c, v0, 0);
            if (backBranch(g, 0xC32784, 0xC32748))
                return Result::Resumed;
            setS32(c, v0, 1);
            g.ret();
            return Result::Done;
        }

        // 0xC32710, Pes6Match_CheckSubstitutionList (role inferred from the accesses). The argument is a
        // team's substitution list: team index at +0, a flag word at +12, a pair count at +22 and two
        // pair bytes per index i at +26+i and +33+i. The team's substitution count is the byte at
        // 0x591EF6+team, its first record index the byte at 0x591EF8+team, and its records are 8 bytes
        // each, 0x8B bytes per team from 0x591A90, with the pair bytes at record +0x52 and +0x53.
        // Returns 1 when every pair from index `count` on matches a record in [start, start+count).
        Result checkSubstitutionList(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t list = GPR_U32(c, a0);
            const uint32_t team = g.read<uint8_t>(list);
            const uint32_t pairCount = g.read<uint8_t>(list + 22);
            const uint32_t count = g.read<uint8_t>(0x591EF6u + team);

            if (g.read<uint32_t>(list + 12) == 0)
            {
                // unflagged lists: a pair list must not be empty, and a team without substitutions is fine
                if (pairCount != 0)
                    return leave(g, 1, team);
                return leave(g, count == 0 ? 1 : 0, team);
            }
            if (pairCount == 0)
                return noPairs(g, team);
            if (count == 0)
                return leave(g, 0, team);

            // Pairs exist and the team has substitutions: from index `count` upward every pair must match.
            const uint32_t startIndex = g.read<uint8_t>(0x591EF8u + team);
            const uint32_t endIndex = startIndex + count;
            const uint32_t records = 0x591A90u + team * 139u;
            const uint32_t firstRecord = records + startIndex * 8u;

            // The original multiplies the team index by 0x8B with mult, which sets LO and HI as well.
            const int64_t product = int64_t(team) * 139;
            c->lo = uint64_t(int64_t(int32_t(product)));
            c->hi = uint64_t(int64_t(int32_t(product >> 32)));

            // Working state. Each one is the register the original leaves holding that value when it
            // stops or returns, so the exits below can publish them exactly.
            uint32_t pairIndex = count; // v0
            uint32_t recordA2 = records; // a2 (the record base, then reused for a pair byte)
            uint32_t scan = 0;          // v1
            uint32_t pairPtr = 0;       // a3
            uint32_t pairByte = 0;      // t0
            uint32_t matched = 0;       // t6
            uint32_t recordJ = 0;       // t7
            uint32_t recordPtr = 0;     // t4

            // Writes the loop's registers for a return with v0 = result or a stop with v0 = pairIndex.
            auto publish = [&](uint32_t result) {
                setS32(c, at, 1);
                setS32(c, v0, result);
                setS32(c, v1, scan);
                setS32(c, a1, 1);
                setS32(c, a2, recordA2);
                setS32(c, a3, pairPtr);
                setS32(c, t0, pairByte);
                setS32(c, t1, firstRecord);
                setS32(c, t2, endIndex);
                setS32(c, t3, pairCount);
                setS32(c, t4, recordPtr);
                setS32(c, t5, startIndex);
                setS32(c, t6, matched);
                setS32(c, t7, recordJ);
            };

            for (;;)
            {
                // the pair at index pairIndex: its two bytes in the list
                const uint32_t pairBase = list + pairIndex;
                pairPtr = pairBase + 0x1A;
                pairByte = g.read<uint8_t>(pairBase + 0x21);
                matched = 0;
                recordJ = startIndex;
                recordPtr = firstRecord;

                // look for a record of the team that carries both bytes of the pair
                for (;;)
                {
                    scan = g.read<uint8_t>(recordPtr + 0x53);
                    if (scan == pairByte)
                    {
                        recordA2 = g.read<uint8_t>(pairPtr);
                        scan = g.read<uint8_t>(recordPtr + 0x52);
                        if (recordA2 == scan)
                        {
                            matched = 1;
                            break;
                        }
                    }
                    recordJ += 1;
                    scan = recordJ < endIndex;
                    recordPtr += 8;
                    if (!scan)
                        break;
                    // 0xC32818: next record
                    if (backBranch(g, 0xC32818, 0xC327E8))
                    {
                        publish(pairIndex);
                        return Result::Resumed;
                    }
                }

                // a pair without a record: the list is inconsistent
                if (!matched)
                {
                    publish(0);
                    g.ret();
                    return Result::Done;
                }

                // next pair
                pairIndex += 1;
                scan = pairIndex < pairCount;
                if (scan)
                {
                    // 0xC32830: next pair
                    if (backBranch(g, 0xC32830, 0xC327C4))
                    {
                        publish(pairIndex);
                        return Result::Resumed;
                    }
                    continue;
                }
                // 0xC32838: every pair matched
                if (backBranch(g, 0xC32838, 0xC32748))
                {
                    publish(pairIndex);
                    return Result::Resumed;
                }
                publish(1);
                g.ret();
                return Result::Done;
            }
        }

        // Divides `value` (a byte, 0..255) by 23 as the original's div does (LO = quotient, HI = remainder),
        // then gives the slot the original takes from it: 255 means "no entry" and selects slot 1 without
        // a divide; otherwise the remainder (mfhi).
        uint32_t slotOf(R5900Context *c, uint32_t value)
        {
            if (value == 255)
                return 1;
            c->lo = uint64_t(int64_t(int32_t(value / 23)));
            c->hi = uint64_t(int64_t(int32_t(value % 23)));
            return uint32_t(c->hi);
        }

        // 0x991D80, Pes6Match_PollOpponentPressure (role inferred). The argument is a side's state block
        // (side index at +0x13). If the opposite side is active (flag at gp-0x7968 + side), two candidate
        // slots of the opponent (bytes at +0x1B4 and +0x1B5 of the block, index 11*side, mod 23) select an
        // entry of the table at 0x58E5B0 (576 bytes per slot); a distance-like word at +0x158 + 4*id of
        // that entry is compared with 0x10001 and 0x40000. Returns 1 when the opponent is not pressing,
        // 0 when it is close, and above 0x40000 it calls 0x990590 and returns whether its byte result is < 2.
        Result pollOpponentPressure(Guest &g)
        {
            auto *c = g.ctx();
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter())
                return Result::Declined;

            const uint32_t block = GPR_U32(c, a0);
            const uint32_t side = g.read<uint8_t>(block + 0x13); // v1
            const uint32_t activeBase = g.read<uint32_t>(GPR_U32(c, gp) - 31080u);
            if (g.read<uint8_t>(activeBase + side) == 0)
            {
                // the other side is not active: result 0
                setS32(c, v1, side);
                setS32(c, v0, 0);
                return frame.restoreAndReturn(0x991E9C);
            }

            const uint32_t other = side ^ 1;             // a1
            const uint32_t slotOffset = 11 * other;      // a2
            const uint32_t table = 0x58E5B0u;            // 0x590000 - 6736
            auto entryFor = [&](uint32_t slot) { return table + 576 * slot; };

            // first candidate slot, byte +0x1B4
            const uint32_t slot1 = slotOf(c, g.read<uint8_t>(block + slotOffset + 436));
            uint32_t entry = entryFor(slot1);            // v1
            uint32_t slot = slot1;                       // a1
            if (g.read<uint8_t>(entry + 16) == 0)
            {
                // the first candidate has no flag: second candidate, byte +0x1B5
                slot = slotOf(c, g.read<uint8_t>(block + slotOffset + 437));
                entry = entryFor(slot);
                const uint32_t id = g.read<uint8_t>(entry);
                const uint32_t distance = g.read<uint32_t>(block + 4 * id + 0x158);
                if (distance >= 0x10001u)
                {
                    // far enough: result 1 (at = 0)
                    setS32(c, at, 0);
                    setS32(c, v1, entry);
                    setS32(c, a1, slot);
                    setS32(c, a2, slotOffset);
                    setS32(c, v0, 1);
                    return frame.restoreAndReturn(0x991E9C);
                }
            }

            // the entry's id and its distance word
            const uint32_t id = g.read<uint8_t>(entry);
            const uint32_t distance = g.read<uint32_t>(block + 4 * id + 0x158);
            if (distance < 0x40000u)
            {
                // close: result 0 (at = 1)
                setS32(c, at, 1);
                setS32(c, v1, entry);
                setS32(c, a1, slot);
                setS32(c, a2, slotOffset);
                setS32(c, v0, 0);
                return frame.restoreAndReturn(0x991E9C);
            }

            // far: the call to 0x990590 with (block, slot data, 10240, the word at +0x124, 1)
            setS32(c, at, 0);
            setS32(c, v0, distance);
            setS32(c, v1, entry);
            setS32(c, a1, g.read<uint16_t>(block + 0x120));
            setS32(c, a2, 10240);
            setS32(c, a3, g.read<uint32_t>(block + 0x124));
            setS32(c, t0, 1);
            if (!callFrom(g, 0x990590u, 0x991E8Cu))
                return Result::Resumed;
            // the callee's byte result: true when it is below 2
            setS32(c, v0, (GPR_U32(c, v0) & 0xFF) < 2 ? 1 : 0);
            return frame.restoreAndReturn(0x991E9C);
        }
    }

    void addW22Rewrites()
    {
        auto rewrite = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "w22", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        // excluded 14/12: the CPU-vs-CPU match diverges with it alone at vb42750 (substitution)
        // rewrite("Pes6Match_CheckSubstitutionList", 0xC32710, checkSubstitutionList, 1u << v0);
        rewrite("Pes6Match_PollOpponentPressure", 0x991D80, pollOpponentPressure, 1u << v0);
    }
}
