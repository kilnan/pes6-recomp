// Match overlay (game.ovl) functions of the ball carrier's tick 0x957640 (docs/GAME_AI.md §16): a squad-record radius test,
// a scaled-quotient root, a player event setter, a bucket peak, a squad record counter, a heading-distance flag scan, a table
// roll plus distance, a player range test, a signed random offset and a bucket scan. Hex offsets.
//
// What makes these exact, beyond the arithmetic: every guest call is made at its own JAL site (PES6_CALL) with the callee-
// visible registers set as the original leaves them; every backward branch is a checkpoint (PES6_BACK) or, in the atomic
// leaf, is charged with backEdges; the registers the original leaves (temporaries with their upper halves, HI/LO, FCR31 via
// fdiv, ACC) are written with the same setter as the original's last instruction that writes them. Roles are inferred from
// the code; each comment says so.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>
#include <cstdint>

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, t8, t9,
            gp = 28, spr, s8, ra = 31
        };

        inline float bitsToFloat(uint32_t b) { return std::bit_cast<float>(b); }
        inline uint32_t floatToBits(float f) { return std::bit_cast<uint32_t>(f); }

        // mult rd, rs, rt (R5900): LO and HI are the two words of the signed product, rd the low word.
        void multiply32(R5900Context *c, int dest, int32_t lhs, int32_t rhs)
        {
            const int64_t product = int64_t(lhs) * int64_t(rhs);
            c->lo = Ps2SignExt32ToU64(uint32_t(product));
            c->hi = Ps2SignExt32ToU64(uint32_t(uint64_t(product) >> 32));
            SET_GPR_S32(c, dest, int32_t(product));
        }

        // maddu rd, rs, rt: LO/HI += the unsigned product of the two words, rd the low word of the sum.
        void maddu32(R5900Context *c, int dest, uint32_t lhs, uint32_t rhs)
        {
            const uint64_t sum = Ps2HiLoToU64(c->hi, c->lo) + uint64_t(lhs) * uint64_t(rhs);
            c->lo = Ps2SignExt32ToU64(uint32_t(sum));
            c->hi = Ps2SignExt32ToU64(uint32_t(sum >> 32));
            SET_GPR_S32(c, dest, int32_t(sum));
        }

        // div rs, rt (R5900): LO = quotient, HI = remainder; a zero divisor and INT_MIN / -1 as the hardware gives them.
        void divide32(R5900Context *c, int32_t dividend, int32_t divisor)
        {
            if (divisor == 0)
            {
                c->lo = dividend < 0 ? 1ull : ~uint64_t(0);
                c->hi = uint64_t(int64_t(dividend));
                return;
            }
            if (divisor == -1 && dividend == INT32_MIN)
            {
                c->lo = uint64_t(int64_t(INT32_MIN));
                c->hi = 0;
                return;
            }
            c->lo = uint64_t(int64_t(dividend / divisor));
            c->hi = uint64_t(int64_t(dividend % divisor));
        }

        // A guest call at its JAL site: the call can stop here, and the original resumes at site + 8.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
        // A backward branch that can stop: the cycles so far are charged, then a real checkpoint at the loop head.
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // The squad index of the player whose first byte is b: 0xAFBA70 of b gives k; 255 selects index 1, otherwise the
        // same call is made on b again and its result mod 23 is the index. Each call site is written in its own function.

        // ------------------------------------------------------------------------------------------------------------
        // 963270. Role inferred: a squad record radius test. The record (576 bytes, table 0x58E5B0, index from the player's
        // first byte as above) gives h = the halfword at +20, f3 = the float at +224, f0 = the float at +232. The point is
        // u = trunc(K - h * f3), w = trunc(-h * f0), K = the float 0xC6526400. The result is 1 when u*u + w*w (u*u signed,
        // w*w as unsigned words, as the mult and maddu do) is at least 0x721641, else 0.
        Result squadRecordOutsideRadius(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t frame = g.sp() - 32;
            if ((frame & 15) || !Guest::isPlainRam(frame, 32)) return Result::Declined;
            const uint32_t player = g.reg(a0);

            SET_GPR_S32(c, spr, int32_t(frame));
            g.write64(frame + 16, GPR_U64(c, ra));
            g.write128(frame & ~15u, g.reg128(s0)); // the caller's s0
            SET_GPR_U64(c, s0, GPR_U64(c, a0));     // the player, kept across the calls

            // the squad index
            SET_GPR_ZE32(c, a0, g.read<uint8_t>(player));
            PES6_CALL(0xAFBA70, 0x963280);
            const uint64_t firstResult = GPR_U64(c, v0) & 0xFFu;
            SET_GPR_U64(c, v1, firstResult);
            SET_GPR_S32(c, v0, 255);
            uint32_t index = 1;
            if (firstResult == 255)
            {
                SET_GPR_S32(c, a0, 1);
            }
            else
            {
                SET_GPR_ZE32(c, a0, g.read<uint8_t>(player));
                PES6_CALL(0xAFBA70, 0x963298);
                const int32_t squadByte = int32_t(GPR_U64(c, v0) & 0xFFu);
                SET_GPR_U64(c, v1, uint64_t(squadByte));
                SET_GPR_S32(c, v0, 23);
                divide32(c, squadByte, 23);
                index = uint32_t(c->hi);
                SET_GPR_U64(c, a0, c->hi); // mfhi a0: the index
            }

            // the record and its three values
            const uint32_t recordOffset = 576u * index; // (8 * i + i) << 6
            SET_GPR_S32(c, a0, int32_t(recordOffset));
            const uint32_t record = 0x58E5B0u + recordOffset;
            const float kConst = bitsToFloat(0xC6526400u);
            c->f[1] = 0.0f;
            c->f[2] = kConst;
            const int16_t h = g.read<int16_t>(record + 20);
            c->f[3] = bitsToFloat(g.read<uint32_t>(record + 224));
            c->f_acc = ps2::add(c->f[1], c->f[2]);                                // adda.s: ACC = K
            c->f[0] = bitsToFloat(g.read<uint32_t>(record + 232));
            c->f[4] = ps2::fromInt(int32_t(h));                                   // mtc1 + cvt.s.w
            c->f[2] = ps2::sub(c->f_acc, ps2::mul(c->f[4], c->f[3]));             // msub.s: K - h * f3
            c->f_acc = ps2::add(c->f[1], c->f[1]);                                // adda.s: ACC = 0
            const int32_t u = ps2::truncToInt(c->f[2]);
            c->f[0] = ps2::sub(c->f_acc, ps2::mul(c->f[4], c->f[0]));             // msub.s: -h * f0
            const int32_t w = ps2::truncToInt(c->f[0]);
            c->f[1] = bitsToFloat(uint32_t(u));                                   // trunc.w.s leave their words in f1, f0
            c->f[0] = bitsToFloat(uint32_t(w));

            // u*u (mult) + w*w (maddu): the sum's low word is v1, LO/HI hold the sum's halves
            multiply32(c, v0, u, u);
            maddu32(c, v1, uint32_t(w), uint32_t(w));
            const bool withinRadius = int64_t(GPR_S32(c, v1)) < 0x721641;        // slt v0,v1,v0
            SET_GPR_U64(c, v0, withinRadius ? 0u : 1u);                           // xori: 1 when not within

            SET_GPR_U64(c, ra, g.read<uint64_t>(frame + 16));
            SET_GPR_VEC(c, s0, g.read<__m128i>(frame & ~15u));
            SET_GPR_S32(c, spr, int32_t(frame + 32));
            c->branch_pc = 0x963260;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // ------------------------------------------------------------------------------------------------------------
        // 9631C0. Role inferred: a root of a scaled quotient; the sqrt is the guest function 0x1CD9E0, called through the
        // table. K = the float at 0x591BEC; d = trunc(float(a2 << 8) / K); q = (a1 / 2) / d (integer division, C truncation);
        // x = float(a0) * K / float(d) - float(q * q); the result is max(0, trunc(sqrt(x)) - q).
        Result scaledQuotientRoot(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t frame = g.sp() - 32;
            if ((frame & 15) || !Guest::isPlainRam(frame, 32)) return Result::Declined;

            SET_GPR_S32(c, spr, int32_t(frame));
            g.write64(frame + 16, GPR_U64(c, ra));
            g.write128(frame & ~15u, g.reg128(s0));

            c->f[2] = bitsToFloat(g.read<uint32_t>(0x591BECu));                   // K
            const float kConst = c->f[2];
            const int32_t divisor = ps2::truncToInt(g.fdiv(ps2::fromInt(int32_t(GPR_U32(c, a2) << 8)), kConst));
            SET_GPR_S32(c, v1, divisor);                                          // mfc1 v1,f0

            const int32_t half = int32_t(GPR_U32(c, a1)) / 2;                     // sra, or (a1 + 1) >> 1 below zero
            divide32(c, half, divisor);                                           // div v0,v1: LO = q
            const int32_t q = int32_t(c->lo);
            const float ratio = g.fdiv(ps2::mul(ps2::fromInt(int32_t(GPR_U32(c, a0))), kConst),
                                       ps2::fromInt(divisor));
            c->f[1] = ratio;
            SET_GPR_U64(c, s0, c->lo);                                            // mflo s0: q
            multiply32(c, v0, q, q);                                              // v0 = q*q (low word), LO/HI its halves
            c->f[0] = ps2::fromInt(int32_t(GPR_U32(c, v0)));
            c->f[12] = ps2::sub(c->f[1], c->f[0]);                                // the sqrt's argument
            PES6_CALL(0x1CD9E0, 0x963238);

            // the root minus q, clamped at zero
            const int32_t root = ps2::truncToInt(c->f[0]);
            c->f[0] = bitsToFloat(uint32_t(root));
            const int32_t excess = int32_t(uint32_t(root) - uint32_t(q));        // subu v0,v0,s0
            SET_GPR_S32(c, v0, excess);
            if (excess < 0)
                SET_GPR_U64(c, v0, 0);                                            // bltzl taken: daddu v0,zero,zero

            SET_GPR_U64(c, ra, g.read<uint64_t>(frame + 16));
            SET_GPR_VEC(c, s0, g.read<__m128i>(frame & ~15u));
            SET_GPR_S32(c, spr, int32_t(frame + 32));
            c->branch_pc = 0x963260;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // ------------------------------------------------------------------------------------------------------------
        // 961C80. Role inferred: a player event setter. a0 = a player record, a1 = a value, a2 = a kind (masked to a byte),
        // a3 = a byte. Kinds 80, 64 call 0xC04830(a0, a1 = 2 or 1) with a2 = a1; kinds 16, 2, 1 call it with a1 = 0; any other
        // kind stores the value at +0x1E8 of the record, the byte a3 at 0xCB56A9 + slot and 1 at 0xCB539C + slot, where slot is
        // the record's byte +19.
        Result setPlayerPendingEvent(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t frame = g.sp() - 16;
            if ((frame & 15) || !Guest::isPlainRam(frame, 16)) return Result::Declined;

            SET_GPR_S32(c, spr, int32_t(frame));
            const uint64_t kind = GPR_U64(c, a2) & 0xFFu;
            SET_GPR_U64(c, a2, kind);
            g.write64(frame, GPR_U64(c, ra));

            // the route: the kind is compared with 80, 64, 16, 2, 1 in turn; v1 holds the value compared last, t1 = 1 once
            // the compare with 1 is reached
            enum class Route { Kind80, Kind64, Group, Store };
            Route route;
            uint32_t lastCompared;
            bool t1Written = false;
            if (kind == 80) { route = Route::Kind80; lastCompared = 80; }
            else if (kind == 64) { route = Route::Kind64; lastCompared = 64; }
            else if (kind == 16) { route = Route::Group; lastCompared = 16; }
            else if (kind == 2) { route = Route::Group; lastCompared = 2; }
            else if (kind == 1) { route = Route::Group; lastCompared = 2; t1Written = true; }
            else { route = Route::Store; lastCompared = 2; t1Written = true; }
            SET_GPR_S32(c, v1, int32_t(lastCompared));
            if (t1Written)
                SET_GPR_S32(c, t1, 1);

            switch (route)
            {
            case Route::Kind80:
                SET_GPR_U64(c, a2, GPR_U64(c, a1));
                SET_GPR_S32(c, a1, 2);
                PES6_CALL(0xC04830, 0x961CF4);
                break;
            case Route::Kind64:
                SET_GPR_U64(c, a2, GPR_U64(c, a1));
                SET_GPR_S32(c, a1, 1);
                PES6_CALL(0xC04830, 0x961CE0);
                break;
            case Route::Group:
                SET_GPR_U64(c, a2, GPR_U64(c, a1));
                SET_GPR_U64(c, a1, 0);
                PES6_CALL(0xC04830, 0x961CD0);
                break;
            case Route::Store:
            {
                const uint32_t record = g.reg(a0);
                const uint32_t slot = g.read<uint8_t>(record + 19);
                SET_GPR_ZE32(c, t0, slot);
                const uint32_t kindTable = 0xCB56A9u + slot;
                SET_GPR_S32(c, a2, int32_t(kindTable));
                SET_GPR_S32(c, v1, 0xCB539C);
                SET_GPR_U64(c, a1, GPR_U64(c, a1) & 0xFFu);
                g.write<uint8_t>(kindTable, uint8_t(GPR_U64(c, a3)));              // sb a3
                g.write<uint32_t>(record + 488, GPR_U32(c, a1));                  // sw a1,+0x1E8
                SET_GPR_ZE32(c, a0, g.read<uint8_t>(record + 19));                // the same slot
                const uint32_t flagTable = 0xCB539Cu + slot;
                SET_GPR_S32(c, v1, int32_t(flagTable));
                g.write<uint8_t>(flagTable, uint8_t(GPR_U64(c, t1)));             // sb t1
                break;
            }
            }

            SET_GPR_U64(c, ra, g.read<uint64_t>(frame));
            SET_GPR_S32(c, spr, int32_t(frame + 16));
            c->branch_pc = 0x961D34;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // ------------------------------------------------------------------------------------------------------------
        // 952840. Leaf. Role inferred: the peak of three buckets around a 16-bit value. The centre q = (value + 4096) & 0xE000,
        // the buckets are q - 8192, q and q + 8192 (their 16-bit values are the candidates); a candidate's bucket is
        // ((candidate + 4096) & 0xE000) >> 13 and its byte is at 0xCB52A0 + bucket + 212. The bytes are compared in turn
        // with a running maximum; the candidate of the last byte that is not below the maximum is returned.
        Result peakBucketInWindow(Guest &g)
        {
            auto *c = g.ctx();
            const uint64_t value = GPR_U64(c, a1) & 0xFFFFu;
            const uint32_t centre = (uint32_t(value) + 4096u) & 0xE000u;
            const uint32_t lowerWord = centre - 8192u;
            const uint32_t upperWord = centre + 8192u;
            const uint64_t candidates[3] = {
                centre & 0xFFFFu,                  // slot 0: t1
                uint64_t(lowerWord) & 0xFFFFu,     // slot 1: t0
                uint64_t(upperWord) & 0xFFFFu,     // slot 2: a3
            };
            constexpr uint32_t kTable = 0xCB52A0u;

            uint64_t peak = 0;
            uint64_t chosen = 0;
            uint32_t lastByte = 0;
            for (int slot = 0; slot < 3; ++slot)
            {
                const uint64_t candidate = candidates[slot];
                const uint32_t bucket = ((uint32_t(candidate) + 4096u) & 0xE000u) >> 13;
                lastByte = g.read<uint8_t>(kTable + bucket + 212u);
                if (!(uint64_t(lastByte) < peak))
                {
                    peak = lastByte;
                    chosen = candidate;
                }
            }
            g.backEdges(2); // the loop's two taken backward branches (the third exits)

            // the registers the loop leaves: a0 = the last slti (t5 = 3 is not below 3); the others are the last values written
            SET_GPR_U64(c, a0, 0);
            SET_GPR_ZE32(c, a1, lastByte);
            SET_GPR_S32(c, a2, int32_t(kTable));
            SET_GPR_U64(c, a3, candidates[2]);
            SET_GPR_U64(c, t0, candidates[1]);
            SET_GPR_U64(c, t1, candidates[0]);
            SET_GPR_S32(c, t2, 1);
            SET_GPR_S32(c, t3, 2);
            SET_GPR_U64(c, t4, peak);
            SET_GPR_S32(c, t5, 3);
            SET_GPR_U64(c, v0, chosen);
            SET_GPR_U64(c, v1, candidates[2]);
            g.ret();
            return Result::Done;
        }

        // ------------------------------------------------------------------------------------------------------------
        // 990900. Role inferred: counts squad records. The squad index is as in 963270; eleven records follow from
        // 0x58E5B0 + 576 * index. A record whose pointer (word +4) leads to a nonzero byte (+44) and whose kind byte (+0)
        // selects a word of the player's row (word at +344 of 4 * kind bytes from the player) below a1 (unsigned) counts.
        // Returns the count & 0xff.
        Result countSquadRecordsBelow(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t frame = g.sp() - 64;
            if ((frame & 15) || !Guest::isPlainRam(frame, 64)) return Result::Declined;
            const uint32_t player = g.reg(a0);
            const uint64_t limit = GPR_U64(c, a1);

            SET_GPR_S32(c, spr, int32_t(frame));
            g.write64(frame + 48, GPR_U64(c, ra));
            g.write128((frame + 32) & ~15u, g.reg128(s2));
            g.write128((frame + 16) & ~15u, g.reg128(s1));
            SET_GPR_U64(c, s2, GPR_U64(c, a0));
            g.write128(frame & ~15u, g.reg128(s0));
            SET_GPR_U64(c, s1, limit);

            // the squad index (s0 is the count, zero until the first call's delay slot has run)
            SET_GPR_U64(c, s0, 0);
            SET_GPR_ZE32(c, a0, g.read<uint8_t>(player));
            PES6_CALL(0xAFBA70, 0x990920);
            const uint64_t firstResult = GPR_U64(c, v0) & 0xFFu;
            SET_GPR_U64(c, v1, firstResult);
            SET_GPR_S32(c, v0, 255);
            uint32_t index = 1;
            if (firstResult == 255)
            {
                SET_GPR_S32(c, a0, 1);
            }
            else
            {
                SET_GPR_ZE32(c, a0, g.read<uint8_t>(player));
                PES6_CALL(0xAFBA70, 0x990938);
                const int32_t squadByte = int32_t(GPR_U64(c, v0) & 0xFFu);
                SET_GPR_U64(c, v1, uint64_t(squadByte));
                SET_GPR_S32(c, v0, 23);
                divide32(c, squadByte, 23);
                index = uint32_t(c->hi);
                SET_GPR_U64(c, a0, c->hi);
            }

            // the eleven records
            uint32_t record = 0x58E5B0u + 576u * index;
            uint32_t count = 0;
            bool atWritten = false;
            uint64_t atValue = 0;
            for (uint32_t step = 0;; ++step)
            {
                const uint32_t pointer = g.read<uint32_t>(record + 4);
                if (g.read<uint8_t>(pointer + 44) != 0)
                {
                    const uint32_t kindOffset = uint32_t(g.read<uint8_t>(record)) << 2;
                    const int32_t rowWord = g.read<int32_t>(player + kindOffset + 344);
                    atValue = uint64_t(int64_t(rowWord)) < GPR_U64(c, s1) ? 1u : 0u; // sltu at,v0,s1
                    atWritten = true;
                    if (atValue != 0)
                        count += 1;
                }
                record += 576;
                if (step + 1 == 11)
                    break;
            }
            if (atWritten)
                SET_GPR_U64(c, at, atValue);
            SET_GPR_S32(c, a0, 11);
            SET_GPR_S32(c, v1, int32_t(record));
            SET_GPR_U64(c, v0, count & 0xFFu);

            SET_GPR_U64(c, ra, g.read<uint64_t>(frame + 48));
            SET_GPR_VEC(c, s2, g.read<__m128i>((frame + 32) & ~15u));
            SET_GPR_VEC(c, s1, g.read<__m128i>((frame + 16) & ~15u));
            SET_GPR_VEC(c, s0, g.read<__m128i>(frame & ~15u));
            SET_GPR_S32(c, spr, int32_t(frame + 64));
            c->branch_pc = 0x9909C4;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // ------------------------------------------------------------------------------------------------------------
        // 991CA0. Role inferred: scans ten 64-byte records from the table at gp-31080 against the query record at a0. A
        // record matches when its byte +8 equals the query's byte +0 and its word +4 is 4; the heading distance of the pair
        // (0x9B3070 with the record's halfword +38 and the query's halfword +42) sets the flag s2 (if it is clear) at 20481
        // and above, and clears it below 12288. at keeps the last comparison. Returns 0.
        Result scanHeadingDistanceFlag(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t frame = g.sp() - 80;
            if ((frame & 15) || !Guest::isPlainRam(frame, 80)) return Result::Declined;
            const uint64_t queryReg = GPR_U64(c, a0);
            const uint32_t query = uint32_t(queryReg);

            SET_GPR_S32(c, spr, int32_t(frame));
            g.write64(frame + 64, GPR_U64(c, ra));
            g.write128((frame + 48) & ~15u, g.reg128(s3));
            g.write128((frame + 32) & ~15u, g.reg128(s2));
            SET_GPR_U64(c, s3, queryReg);
            g.write128((frame + 16) & ~15u, g.reg128(s1));
            SET_GPR_U64(c, s2, 0);
            g.write128(frame & ~15u, g.reg128(s0));
            SET_GPR_U64(c, s1, 0);
            SET_GPR_U64(c, s0, 0);

            for (;;)
            {
                const uint32_t table = g.read<uint32_t>(GPR_U32(c, gp) - 31080u);
                SET_GPR_S32(c, v1, int32_t(table));
                const uint32_t queryKind = g.read<uint8_t>(query);
                SET_GPR_ZE32(c, v0, queryKind);
                const uint32_t record = table + GPR_U32(c, s0);
                SET_GPR_S32(c, a0, int32_t(record));
                const uint32_t recordKind = g.read<uint8_t>(record + 8);
                SET_GPR_ZE32(c, v1, recordKind);
                if (recordKind == queryKind)
                {
                    const uint32_t word = g.read<uint32_t>(record + 4);
                    SET_GPR_S32(c, v1, int32_t(word));
                    SET_GPR_S32(c, v0, 4);
                    if (word == 4)
                    {
                        SET_GPR_ZE32(c, a1, g.read<uint16_t>(record + 38));
                        SET_GPR_ZE32(c, a0, g.read<uint16_t>(query + 42));
                        PES6_CALL(0x9B3070, 0x991CF4);
                        const uint32_t distance = GPR_U32(c, v0) & 0xFFFFu;
                        SET_GPR_U64(c, v0, distance);
                        const uint64_t far = distance < 20481u ? 1u : 0u;      // slti at,v0,20481
                        SET_GPR_U64(c, at, far);
                        if (far == 0 && GPR_U64(c, s2) == 0)
                            SET_GPR_S32(c, s2, 1);                             // li s2,1
                        const uint64_t near = distance < 12288u ? 1u : 0u;     // slti at,v0,12288
                        SET_GPR_U64(c, at, near);
                        if (near != 0)
                            SET_GPR_U64(c, s2, 0);                             // move s2,zero
                    }
                }
                SET_GPR_S32(c, s1, int32_t(GPR_U32(c, s1) + 1));
                SET_GPR_U64(c, v0, int64_t(GPR_S64(c, s1)) < 10 ? 1u : 0u);   // slti v0,s1,10
                SET_GPR_S32(c, s0, int32_t(GPR_U32(c, s0) + 64));             // the bnez's delay slot
                if (GPR_U64(c, v0) == 0)
                    break;
                PES6_BACK(0x991D30, 0x991CC8);
            }

            SET_GPR_U64(c, v0, 0);
            SET_GPR_U64(c, ra, g.read<uint64_t>(frame + 64));
            SET_GPR_VEC(c, s3, g.read<__m128i>((frame + 48) & ~15u));
            SET_GPR_VEC(c, s2, g.read<__m128i>((frame + 32) & ~15u));
            SET_GPR_VEC(c, s1, g.read<__m128i>((frame + 16) & ~15u));
            SET_GPR_VEC(c, s0, g.read<__m128i>(frame & ~15u));
            SET_GPR_S32(c, spr, int32_t(frame + 80));
            c->branch_pc = 0x991D54;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // ------------------------------------------------------------------------------------------------------------
        // AD9860. Role inferred: a table roll plus a distance. The table row is 0x592980 + 26880 * b18 (b18 = the player's byte
        // +18), the entry is that row + 840 * b17 (b17 = byte +17) + 122, and its byte masked to 7 bits is R0 = 0x288670(.).
        // R1 = 0xBBB7F0(195 - R0). s1 = (R1 + 688) & 0xffff. B = 0xA9C660(player). D = 0x9B30B0(halfword +38 of the player,
        // B). Returns (s1 + (0xBBB7F0((D & 0xffff) >> 1) & 0xffff)) & 0xffff.
        Result composeTableRollDistance(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t frame = g.sp() - 48;
            if ((frame & 15) || !Guest::isPlainRam(frame, 48)) return Result::Declined;
            const uint64_t playerReg = GPR_U64(c, a0);
            const uint32_t player = uint32_t(playerReg);

            SET_GPR_S32(c, spr, int32_t(frame));
            g.write64(frame + 32, GPR_U64(c, ra));
            g.write128((frame + 16) & ~15u, g.reg128(s1));
            g.write128(frame & ~15u, g.reg128(s0));
            SET_GPR_S32(c, a2, 0x592980);
            SET_GPR_S32(c, a1, 30);
            const uint32_t b18 = g.read<uint8_t>(player + 18);
            const uint32_t b17 = g.read<uint8_t>(player + 17);
            SET_GPR_ZE32(c, a3, b18);
            SET_GPR_U64(c, s0, playerReg);
            SET_GPR_ZE32(c, v1, b17);

            const uint32_t row = 0x592980u + 26880u * b18;
            SET_GPR_S32(c, v1, int32_t(row));
            SET_GPR_S32(c, v0, int32_t(row + 840u * b17));
            const uint32_t rollByte = g.read<uint8_t>(GPR_U32(c, v0) + 122u);
            SET_GPR_ZE32(c, v0, rollByte);
            SET_GPR_U64(c, a0, rollByte & 0x7Fu);
            PES6_CALL(0x288670, 0xAD98BC);

            const uint32_t roll = GPR_U32(c, v0);
            SET_GPR_S32(c, v1, 99);
            SET_GPR_S32(c, v0, int32_t(99u - roll));
            SET_GPR_S32(c, a0, int32_t(99u - roll + 96u));
            PES6_CALL(0xBBB7F0, 0xAD98CC);

            SET_GPR_S32(c, v0, int32_t(GPR_U32(c, v0) + 688u));
            SET_GPR_U64(c, a0, GPR_U64(c, s0));
            SET_GPR_U64(c, s1, GPR_U64(c, v0) & 0xFFFFu);
            PES6_CALL(0xA9C660, 0xAD98DC);

            SET_GPR_ZE32(c, a0, g.read<uint16_t>(GPR_U32(c, s0) + 38u));
            SET_GPR_U64(c, a1, GPR_U64(c, v0));
            PES6_CALL(0x9B30B0, 0xAD98E8);

            SET_GPR_U64(c, v0, GPR_U64(c, v0) & 0xFFFFu);
            SET_GPR_S32(c, a0, int32_t(GPR_U32(c, v0) >> 1));
            PES6_CALL(0xBBB7F0, 0xAD98F4);

            SET_GPR_U64(c, v0, GPR_U64(c, v0) & 0xFFFFu);
            const uint32_t sum = GPR_U32(c, s1) + GPR_U32(c, v0);
            SET_GPR_U64(c, ra, g.read<uint64_t>(frame + 32));
            SET_GPR_VEC(c, s0, g.read<__m128i>(frame & ~15u));
            SET_GPR_VEC(c, s1, g.read<__m128i>((frame + 16) & ~15u));
            SET_GPR_U64(c, v0, sum & 0xFFFFu);
            SET_GPR_S32(c, spr, int32_t(frame + 48));
            c->branch_pc = 0xAD9914;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // ------------------------------------------------------------------------------------------------------------
        // 967690. Role inferred: a range test on a record at a0. Only records of kind 2 (byte +22) are tested. The limit is
        // 12288 when the halfword +24 is 82, else 5120. With the word +28 at 769 or more, the record is measured by 0x967760
        // and 0x9B3070 (the halfword +38 against the limit); when that distance is within the limit the result is 1, else the
        // test below runs. The test below: the halfword +24 equal to 88 gives 1, otherwise the flag byte at 0x591E4C gives 0
        // when set and 1 when clear.
        Result testRecordInRange(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t frame = g.sp() - 48;
            if ((frame & 15) || !Guest::isPlainRam(frame, 48)) return Result::Declined;
            const uint64_t recordReg = GPR_U64(c, a0);
            const uint32_t record = uint32_t(recordReg);

            SET_GPR_S32(c, spr, int32_t(frame));
            g.write64(frame + 32, GPR_U64(c, ra));
            g.write128((frame + 16) & ~15u, g.reg128(s1));
            g.write128(frame & ~15u, g.reg128(s0));
            SET_GPR_U64(c, s0, recordReg);
            SET_GPR_ZE32(c, v1, g.read<uint8_t>(record + 22));

            bool done = false;
            if (GPR_U64(c, v1) != 2u)
            {
                SET_GPR_U64(c, v0, 0);
                done = true;
            }
            else
            {
                const uint32_t tag = g.read<uint16_t>(record + 24);
                SET_GPR_ZE32(c, v1, tag);
                SET_GPR_S32(c, v0, 82);
                SET_GPR_S32(c, v0, tag != 82u ? 5120 : 12288);
                SET_GPR_U64(c, s1, GPR_U64(c, v0) & 0xFFFFu);                 // the limit
                const int32_t wordAt28 = g.read<int32_t>(record + 28);
                SET_GPR_S32(c, v0, wordAt28);
                const uint64_t below769 = int64_t(wordAt28) < 769 ? 1u : 0u;   // slti at,v0,769
                SET_GPR_U64(c, at, below769);
                if (below769 == 0)                                             // beqzl taken: the record is measured
                {
                    SET_GPR_U64(c, a0, GPR_U64(c, s0));
                    PES6_CALL(0x967760, 0x967714);
                    SET_GPR_ZE32(c, a0, g.read<uint16_t>(GPR_U32(c, s0) + 38u));
                    SET_GPR_U64(c, a1, GPR_U64(c, v0));
                    PES6_CALL(0x9B3070, 0x967720);
                    SET_GPR_U64(c, v1, GPR_U64(c, v0) & 0xFFFFu);
                    SET_GPR_U64(c, v0, GPR_U64(c, s1) & 0xFFFFu);
                    const uint64_t within = int64_t(GPR_S64(c, v0)) < int64_t(GPR_S64(c, v1)) ? 1u : 0u;
                    SET_GPR_U64(c, at, within);
                    if (within != 0)
                    {
                        SET_GPR_S32(c, v0, 1);
                        done = true;
                    }
                    else
                    {
                        PES6_BACK(0x967734, 0x9676E0);
                    }
                }
                if (!done)
                {
                    // 9676E0: the test below
                    SET_GPR_ZE32(c, v1, g.read<uint16_t>(GPR_U32(c, s0) + 24u));
                    SET_GPR_S32(c, v0, 88);
                    if (GPR_U64(c, v1) == GPR_U64(c, v0))
                    {
                        SET_GPR_S32(c, v0, 1);
                    }
                    else
                    {
                        SET_GPR_S32(c, v0, 0x590000);
                        SET_GPR_ZE32(c, v0, g.read<uint8_t>(GPR_U32(c, v0) + 7756u)); // the flag at 0x591E4C
                        if (GPR_U64(c, v0) != 0)
                            SET_GPR_U64(c, v0, 0);
                        else
                            SET_GPR_S32(c, v0, 1);
                    }
                }
            }

            SET_GPR_U64(c, ra, g.read<uint64_t>(frame + 32));
            SET_GPR_VEC(c, s1, g.read<__m128i>((frame + 16) & ~15u));
            SET_GPR_VEC(c, s0, g.read<__m128i>(frame & ~15u));
            SET_GPR_S32(c, spr, int32_t(frame + 48));
            c->branch_pc = 0x967750;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // ------------------------------------------------------------------------------------------------------------
        // BBB7F0. Role inferred: a signed random offset. With n = a0 and the draws of 0x151D80 (0..32767, masked to 16 bits
        // as s0), s1 = s0 % (n + 1) with C remainder (the sign follows s0 when n + 1 is negative; n = -1 gives 0), then s1
        // is negated when s0 % 100 is 50 or more. The word at gp-19448 keeps the last draw's 0x151FA0 result. Returns s1.
        Result randomSignedBelow(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t frame = g.sp() - 48;
            if ((frame & 15) || !Guest::isPlainRam(frame, 48)) return Result::Declined;

            SET_GPR_S32(c, spr, int32_t(frame));
            g.write64(frame + 32, GPR_U64(c, ra));
            g.write128((frame + 16) & ~15u, g.reg128(s1));
            g.write128(frame & ~15u, g.reg128(s0));
            SET_GPR_U64(c, s1, GPR_U64(c, a0));

            // the first three draws
            SET_GPR_S32(c, a1, int32_t(g.read<uint32_t>(GPR_U32(c, gp) - 19448u)));
            SET_GPR_S32(c, a0, 1);
            PES6_CALL(0x151FC0, 0xBBB808);
            SET_GPR_S32(c, a0, 1);
            SET_GPR_S32(c, a1, 32767);
            PES6_CALL(0x151D80, 0xBBB814);
            const uint64_t draw = GPR_U64(c, v0) & 0xFFFFu;
            SET_GPR_U64(c, s0, draw);
            SET_GPR_S32(c, a0, 1);
            PES6_CALL(0x151FA0, 0xBBB820);
            const uint32_t next = GPR_U32(c, s1) + 1u;                  // n + 1
            SET_GPR_S32(c, v1, int32_t(next));
            g.write<uint32_t>(GPR_U32(c, gp) - 19448u, GPR_U32(c, v0)); // the store is in the beqz's delay slot

            if (next == 0)                                              // n = -1
            {
                SET_GPR_U64(c, s1, 0);
                PES6_BACK(0xBBB890, 0xBBB844);
            }
            else if (int32_t(next) < 0)
            {
                // negu v1 (the divisor) and negu a0,s0 (the dividend, set in the bltzl's delay slot)
                SET_GPR_S32(c, v1, int32_t(0u - next));
                divide32(c, int32_t(0u - uint32_t(draw)), int32_t(0u - next));
                SET_GPR_U64(c, s1, c->hi);
                PES6_BACK(0xBBB8A4, 0xBBB844);
            }
            else
            {
                divide32(c, int32_t(draw), int32_t(next));
                SET_GPR_U64(c, s1, c->hi);
            }

            // 0xBBB844: the stored draw's sign-extended word goes to a1; the second and third draws; the sign from s0 % 100
            SET_GPR_U64(c, a1, Ps2SignExt32ToU64(GPR_U32(c, v0)));
            SET_GPR_S32(c, a0, 1);
            PES6_CALL(0x151FC0, 0xBBB84C);
            SET_GPR_S32(c, a0, 1);
            SET_GPR_S32(c, a1, 32767);
            PES6_CALL(0x151D80, 0xBBB858);
            const uint64_t draw2 = GPR_U64(c, v0) & 0xFFFFu;
            SET_GPR_U64(c, s0, draw2);
            SET_GPR_S32(c, a0, 1);
            PES6_CALL(0x151FA0, 0xBBB864);
            g.write<uint32_t>(GPR_U32(c, gp) - 19448u, GPR_U32(c, v0));
            SET_GPR_S32(c, v0, 100);
            divide32(c, int32_t(draw2), 100);
            SET_GPR_U64(c, v0, c->hi);
            const uint64_t lowRemainder = int64_t(GPR_S64(c, v0)) < 50 ? 1u : 0u;
            SET_GPR_U64(c, v0, lowRemainder);
            if (lowRemainder == 0)
                SET_GPR_S32(c, s1, int32_t(0u - GPR_U32(c, s1)));       // negu s1,s1: the remainder is 50 or more
            SET_GPR_U64(c, v0, GPR_U64(c, s1));

            SET_GPR_U64(c, ra, g.read<uint64_t>(frame + 32));
            SET_GPR_VEC(c, s1, g.read<__m128i>((frame + 16) & ~15u));
            SET_GPR_VEC(c, s0, g.read<__m128i>(frame & ~15u));
            SET_GPR_S32(c, spr, int32_t(frame + 48));
            c->branch_pc = 0xBBB8B8;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // ------------------------------------------------------------------------------------------------------------
        // 952760. Role inferred: a bucket scan. Eight buckets of the table 0xCB52A0 (byte +212 of each: s2). A bucket below 99
        // is measured from the record at a0 by 0x9B3070 (halfword +38, the offset s3 & 0xffff, which grows by 8192 per bucket);
        // its cost is s2 + ((distance & 0xffff) >> 10); the lowest cost (starting at 1000) keeps its bucket index (s5). Returns
        // (s5 << 13) & 0xffff when a bucket was kept, else the halfword +288 of the record.
        Result scanBucketsForBestDistance(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t frame = g.sp() - 128;
            if ((frame & 15) || !Guest::isPlainRam(frame, 128)) return Result::Declined;
            const uint64_t recordReg = GPR_U64(c, a0);
            const uint32_t record = uint32_t(recordReg);

            SET_GPR_S32(c, spr, int32_t(frame));
            g.write64(frame + 112, GPR_U64(c, ra));
            g.write128((frame + 96) & ~15u, g.reg128(s6));
            g.write128((frame + 80) & ~15u, g.reg128(s5));
            g.write128((frame + 64) & ~15u, g.reg128(s4));
            g.write128((frame + 48) & ~15u, g.reg128(s3));
            g.write128((frame + 32) & ~15u, g.reg128(s2));
            g.write128((frame + 16) & ~15u, g.reg128(s1));
            g.write128(frame & ~15u, g.reg128(s0));

            SET_GPR_U64(c, s6, 0);                  // the bucket counter
            SET_GPR_S32(c, s5, -1);                 // the best bucket (none yet)
            SET_GPR_S32(c, s4, 0xCB52A0);           // the table pointer
            SET_GPR_U64(c, s3, 0);                  // the distance offset
            SET_GPR_U64(c, s1, recordReg);
            SET_GPR_S32(c, s0, 1000);               // the best cost so far

            for (;;)
            {
                const uint32_t bucketByte = g.read<uint8_t>(GPR_U32(c, s4) + 212u);
                SET_GPR_ZE32(c, s2, bucketByte);
                SET_GPR_U64(c, v0, bucketByte < 99u ? 1u : 0u);       // slti v0,s2,99
                if (GPR_U64(c, v0) != 0)                                // bnezl taken
                {
                    SET_GPR_ZE32(c, a0, g.read<uint16_t>(GPR_U32(c, s1) + 38u));
                    SET_GPR_U64(c, a1, GPR_U64(c, s3) & 0xFFFFu);
                    PES6_CALL(0x9B3070, 0x9527E0);
                    const uint32_t distance = GPR_U32(c, v0) & 0xFFFFu;
                    const uint32_t cost = bucketByte + (distance >> 10);
                    SET_GPR_S32(c, v0, int32_t(cost));
                    const uint64_t cheaper = int64_t(int32_t(cost)) < int64_t(GPR_S64(c, s0)) ? 1u : 0u;
                    SET_GPR_U64(c, at, cheaper);
                    if (cheaper == 0)
                    {
                        PES6_BACK(0x9527F8, 0x9527B0);
                    }
                    else
                    {
                        SET_GPR_U64(c, s0, GPR_U64(c, v0));
                        SET_GPR_U64(c, s5, GPR_U64(c, s6));
                        PES6_BACK(0x952804, 0x9527B0);
                    }
                }

                // 9527B0: the next bucket
                SET_GPR_S32(c, s6, int32_t(GPR_U32(c, s6) + 1));
                SET_GPR_U64(c, v0, int64_t(GPR_S64(c, s6)) < 8 ? 1u : 0u);
                SET_GPR_S32(c, s4, int32_t(GPR_U32(c, s4) + 1));
                SET_GPR_S32(c, s3, int32_t(GPR_U32(c, s3) + 8192));
                if (GPR_U64(c, v0) == 0)
                    break;
                PES6_BACK(0x9527BC, 0x9527A0);
            }

            if (int64_t(GPR_S64(c, s5)) >= 0)
            {
                SET_GPR_S32(c, v0, int32_t(GPR_U32(c, s5) << 13));
                SET_GPR_U64(c, v0, GPR_U64(c, v0) & 0xFFFFu);
            }
            else
            {
                SET_GPR_ZE32(c, v0, g.read<uint16_t>(GPR_U32(c, s1) + 288u));
            }

            SET_GPR_U64(c, ra, g.read<uint64_t>(frame + 112));
            SET_GPR_VEC(c, s6, g.read<__m128i>((frame + 96) & ~15u));
            SET_GPR_VEC(c, s5, g.read<__m128i>((frame + 80) & ~15u));
            SET_GPR_VEC(c, s4, g.read<__m128i>((frame + 64) & ~15u));
            SET_GPR_VEC(c, s3, g.read<__m128i>((frame + 48) & ~15u));
            SET_GPR_VEC(c, s2, g.read<__m128i>((frame + 32) & ~15u));
            SET_GPR_VEC(c, s1, g.read<__m128i>((frame + 16) & ~15u));
            SET_GPR_VEC(c, s0, g.read<__m128i>(frame & ~15u));
            SET_GPR_S32(c, spr, int32_t(frame + 128));
            c->branch_pc = 0x952830;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addC04Rewrites()
    {
        auto add1 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "cr04", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        add1("Pes6Squad_TestRecordOutsideRadius", 0x963270, squadRecordOutsideRadius, 1u << v0);
        add1("Pes6Math_SqrtOfScaledQuotientMinusQuotient", 0x9631C0, scaledQuotientRoot, 1u << v0);
        add1("Pes6Player_SetPendingEvent", 0x961C80, setPlayerPendingEvent);
        // excluded 14/12: the match with a human player diverges with it alone at vb5000 (bisection, 14/12)
        // add1("Pes6Squad_CountRecordsBelowValue", 0x990900, countSquadRecordsBelow, 1u << v0);
        add1("Pes6Match_ScanHeadingDistanceFlag", 0x991CA0, scanHeadingDistanceFlag, 1u << v0);
        add1("Pes6Player_ComposeTableRollDistance", 0xAD9860, composeTableRollDistance, 1u << v0);
        add1("Pes6Player_TestRecordWithinLimit", 0x967690, testRecordInRange, 1u << v0);
        add1("Pes6Random_SignedBelow", 0xBBB7F0, randomSignedBelow, 1u << v0);
        add1("Pes6Ai_ScanBucketsForBestDistance", 0x952760, scanBucketsForBestDistance, 1u << v0);

        // a leaf with two backward branches: atomic (the gate checks its cycles), the loop's cost charged by backEdges(2)
        Rewrite leaf{.name = "Pes6Match_PeakBucketInWindow", .group = "cr04", .addr = 0x952840, .run = peakBucketInWindow,
                     .atomic = true, .maxCycles = 80, .maxCheckpoints = 2,
                     .stackBytes = 0, .returns = 1u << v0, .writes = {}};
        leaf.image = "game";
        leaf.wholeRam = true;
        add(leaf);
    }
}
