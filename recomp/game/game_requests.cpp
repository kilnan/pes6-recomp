// The ball carrier's request queue: the dispatcher 0xC05170 and the handlers of request kinds 5, 2 and 3 (game.ovl).
//
// The carrier's plans do not always press the buttons themselves: many choices are posted as a request into one of ten
// 64-byte slots at 0xCB56DC (0xCB52A0 + 0x43C; the posters are 0xC04AD0, 0xC04830, 0xC04990, 0xC04E00). The carrier's
// tick (0x957640) then calls 0xC05170 first; a non-zero answer ("he is busy with a request") ends his tick. A slot:
//   +0x00 word   kind: index into the handler table 0xC9F0F0 (0 = the slot is free)
//   +0x04 s16    x of the poster when the request was posted (truncated, 1/256 m)
//   +0x06 s16    z of the poster at that moment
//   +0x08 byte   id of the player the request belongs to
//   +0x09 byte   counter written by the poster (non-zero slots are served first)
//   +0x0C word   time window; 0 = the request has run out
//   +0x24 word   variant: index into the kind's own sub-handler table
// A handler answers 0 = nothing to say, 1 = finished (clear the slot, go on), 2 = keep waiting (the player is busy),
// 3 = granted (the dispatcher answers 1 at once), 4 = granted and clear the slot (answers 1 at once).
//
//   0xC05170 Pes6Ai_DispatchCarrierRequests   two passes over the ten slots (first those with the counter byte set, then
//                                             the others); every live slot of this player runs its kind's handler; an
//                                             expired slot is cleared; with nothing queued the answer still says "busy"
//                                             when any slot names him or he has a button word staged
//   0xC05470 Pes6Ai_RequestKind5_DropWhenArrived   handler of kind 5: asks its variant's sub-handler (it gets the squared
//                                             distance he has run since the request was posted); a "keep waiting" is
//                                             turned into "finished" when he is wide in the attacking third and facing
//                                             roughly where he aims, when he is within 16 m of the opposing keeper, or
//                                             when he has run further than his ability allows
//   0xC08A80 Pes6Ai_RequestKind2_DropWhenOpponentHasBall  handler of kind 2: the variant's sub-handler answers, then
//                                             "finished" when the man on the ball belongs to the other side
//   0xC07A70 Pes6Ai_RequestKind3_DispatchByVariant  handler of kind 3: a plain tail jump through the variant table 0xC9F170
//
// Conventions: headings are u16 with 0x10000 = a full turn (value * 360 / 65536 degrees), distances are in 1/256 of a
// metre (value / 256 m; squared distances in the same unit squared). The rewrites are resumable: every call goes
// through the table with its own original call site (PES6_CALL), and every backward branch of the original, taken
// (also the unconditional `b` of the expired-slot path back to the slot counter), is a PES6_BACK with the original
// resume label. All registers (with their 128-bit halves, kept by the 64-bit setters), HI/LO, the FPU registers and
// FCR31 are left as the original leaves them.
//
// 0xC07A70 is a bare `jr` through a table of function entries: it checks that the target read from guest RAM is one of the
// five known entries of 0xC9F170 (else declined before anything changes), leaves the registers as the original has them at
// its `jr` (c07a94) and hands the jump itself to the original from that label, because the callee must keep the caller's
// ra (a tail jump), which a call from C++ cannot do.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <cstring>

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, t8, t9, gp = 28, spr, s8, ra = 31
        };

        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            // c.le.s and friends: the FPU condition bit of FCR31
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // The frame of a handler: ra at raOffset, then `saved` registers s0.. (128 bit each) below it.
        struct Frame
        {
            Guest &g;
            uint32_t size, raOffset;
            int saved;

            bool enter() const
            {
                const uint32_t sp = g.sp() - size;
                if ((sp & 15) || !Guest::isPlainRam(sp, size))
                    return false;
                SET_GPR_S32(g.ctx(), spr, int32_t(sp));
                g.write64(sp + raOffset, g.reg64(ra));
                for (int i = saved - 1; i >= 0; --i)
                    g.write128(sp + raOffset - 16 * (saved - i), g.reg128(s0 + i));
                return true;
            }

            Result restoreAndReturn(uint32_t jrPc) const
            {
                auto *c = g.ctx();
                const uint32_t sp = g.sp();
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp + raOffset));
                for (int i = saved - 1; i >= 0; --i)
                    SET_GPR_VEC(c, s0 + i, g.read<__m128i>(sp + raOffset - 16 * (saved - i)));
                SET_GPR_S32(c, spr, int32_t(sp + size));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

        // What a step tells the function to do next.
        enum class Flow
        {
            Next,           // go on with the next step / the next slot (the slot counter still to be advanced)
            NextCounted,    // the next slot, its counter already advanced (the original jumps past the increment)
            Leave,          // the answer is in v0: restore the frame and return
            Stopped,        // the scheduler stopped us at a call or a backward branch: the original resumes from there
        };

        // The caller has already executed the delay slot.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Flow::Stopped; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Flow::Stopped; } while (0)

        // div / mult as the recompiled code leaves HI and LO
        void divide(R5900Context *c, int32_t dividend, int32_t divisor)
        {
            if (divisor != 0)
            {
                if (divisor == -1 && dividend == INT32_MIN)
                {
                    c->lo = uint64_t(int64_t(INT32_MIN));
                    c->hi = 0;
                }
                else
                {
                    c->lo = uint64_t(int64_t(dividend / divisor));
                    c->hi = uint64_t(int64_t(dividend % divisor));
                }
            }
            else
            {
                c->lo = (dividend < 0) ? 1ull : 0xFFFFFFFFFFFFFFFFull;
                c->hi = uint64_t(int64_t(dividend));
            }
        }

        // ---- the request slot --------------------------------------------------------------------------------------
        constexpr uint32_t kSlotKind = 0x00;      // word: handler index (0 = free)
        constexpr uint32_t kSlotX = 0x04;         // s16: where the poster stood when he posted
        constexpr uint32_t kSlotZ = 0x06;         // s16
        constexpr uint32_t kSlotOwner = 0x08;     // byte: id of the player it belongs to
        constexpr uint32_t kSlotCounter = 0x09;   // byte: written by the poster; non-zero slots are served first
        constexpr uint32_t kSlotWindow = 0x0C;    // word: time window, 0 = run out
        constexpr uint32_t kSlotVariant = 0x24;   // word: index into the kind's sub-handler table

        constexpr uint32_t kSlotTableBase = 0xCB52A0;  // the slots are at +0x43C, 64 bytes each
        constexpr uint32_t kSlotsOffset = 0x43C;
        constexpr uint32_t kSlotStride = 64;
        constexpr int kSlotCount = 10;
        constexpr uint32_t kHandlerTable = 0xC9F0F0;   // word[kind]
        constexpr uint32_t kKind5SubTable = 0xC9F1D0;  // word[variant % 10]
        constexpr uint32_t kKind2SubTable = 0xC9F140;  // word[variant % 11]
        constexpr uint32_t kKind3SubTable = 0xC9F170;  // word[variant % 5]: function entries, tail-jumped to
        constexpr uint32_t kKind3Targets[5] = {0xC08520, 0xC083B0, 0xC08370, 0xC080A0, 0xC07AA0};

        // answers of a handler
        constexpr uint64_t kAnswerFinished = 1, kAnswerWaiting = 2, kAnswerGranted = 3, kAnswerGrantedAndClear = 4;

        // ---- the player record ---------------------------------------------------------------------------------------
        constexpr uint32_t kId = 0x00;            // u8 player id
        constexpr uint32_t kSlotInSquad = 0x11;   // u8 squad slot
        constexpr uint32_t kTeam = 0x12;          // u8 row of the squad table
        constexpr uint32_t kSide = 0x13;          // u8 side
        constexpr uint32_t kBodyHeading = 0x26;   // u16 where the body faces
        constexpr uint32_t kAimHeading = 0x2A;    // u16 the aim of the ball
        constexpr uint32_t kPosX = 0xE0;          // float, along the pitch
        constexpr uint32_t kStagedButtons = 0xB4; // u32 the button word for the coming tick (non-zero = a press staged)
        constexpr uint32_t kDistanceSq = 0x158;   // + 4 * id: u32 squared distance to that player

        // ---- globals -----------------------------------------------------------------------------------------------
        constexpr uint32_t kSquadTable = 0x592980;  // + 26880 * team + 840 * slot: squad record, ability byte +0x81
        constexpr uint32_t kBallHolderId = 0x591E4C; // id of the player on the ball, 0 = nobody, 255 = no fixed record
        constexpr uint32_t kPlayerTable = 0x58E5B0;  // 576 bytes per record, indexed id % 23 (255: record 1)
        constexpr uint32_t kHolderGate = 0xCB5397;   // byte: non-zero keeps a kind 5 request waiting
        constexpr uint32_t kAbilityByte = 0x81;

        constexpr uint32_t kWideLimitBits = 0x462C6400; // float 11033: 43.1 m from the centre line
        constexpr uint32_t kFacingWindow = 10241;       // heading difference < 56.25 degrees
        constexpr uint32_t kKeeperDistanceSq = 0x1000000; // (16 m)^2
        constexpr uint32_t kAbilityScale = 40;          // second argument of 0x288670 (Pes6Attribute_Rescale)
        constexpr uint32_t kBaseRunRange = 2048;        // 8 m, plus 64 per rescaled ability point (0.25 m)

        constexpr uint32_t kMemset = 0x1C48E8;

        // =================================================================================================================
        // 0xC05170 Pes6Ai_DispatchCarrierRequests(player)
        struct Dispatcher
        {
            Guest &g;
            R5900Context *c;
            Regs r;

            explicit Dispatcher(Guest &guest) : g(guest), c(guest.ctx()), r{guest.ctx()} {}

            uint8_t slotByte(uint32_t off) const { return g.read<uint8_t>(r.u32(s1) + off); }

            // memset(slot, 0, 64) with the registers as the delay slots leave them; a0 is already the slot where the
            // original sets it before its branch
            void clearSlotArgs()
            {
                r.u64(a0, r(s1));
                r.u64(a1, 0);
                r.s32(a2, kSlotStride);
            }

            // One slot of the pass (c051a8 .. c0529c). Next = on to the next slot.
            Flow visitSlot()
            {
                r.s32(a0, g.read<uint32_t>(r.u32(s0) + kSlotsOffset + kSlotKind)); // lw a0, 1084(s0)
                r.s32(s1, r.u32(s0) + kSlotsOffset);
                if (r(a0) == 0)
                    return Flow::Next; // a free slot

                // First pass: the slots whose counter byte is set; second pass: the others.
                const bool firstPass = r(s2) == 0;
                r.u64(v0, slotByte(kSlotCounter));
                if (firstPass)
                {
                    if (r(v0) == 0)
                    {
                        r.s32(s4, r.u32(s4) + 1);
                        return Flow::NextCounted;
                    }
                }
                else if (r(v0) != 0)
                    return Flow::Next;

                // A request whose time window has run out is cleared (the slot is not looked at further).
                r.s32(v0, g.read<uint32_t>(r.u32(s1) + kSlotWindow));
                if (r(v0) == 0)
                {
                    r.u64(a0, r(s1));
                    r.u64(a1, 0);
                    r.s32(a2, kSlotStride);
                    PES6_CALL(kMemset, 0xC05320); // memset(slot, 0, 64)
                    PES6_BACK(0xC05328, 0xC0529C); // `b` back to the slot counter
                    return Flow::Next;
                }

                // Only the player the request belongs to answers it.
                r.u64(v1, g.read<uint8_t>(r.u32(s5) + kId));
                r.u64(v0, slotByte(kSlotOwner));
                if (r(v1) != r(v0))
                    return Flow::Next;

                // The kind's handler: handler(player, slot).
                r.s32(v0, 0xCA0000);
                r.s32(v1, r.u32(a0) << 2);
                r.s32(v0, r.u32(v0) + uint32_t(-3856));
                r.u64(a0, r(s5));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.s32(v0, g.read<uint32_t>(r.u32(v0)));
                r.u64(a1, r(s1));
                PES6_CALL(r.u32(v0), 0xC05214); // jalr: the handler of the kind, 0xC9F0F0[kind]

                r.s32(v1, kAnswerGrantedAndClear);
                if (r(v0) == r(v1))
                {
                    r.u64(a0, r(s1)); // granted: clear the slot and report "busy"
                    r.u64(a1, 0);
                    r.s32(a2, kSlotStride);
                    PES6_CALL(kMemset, 0xC0528C);
                    r.s32(v0, 1);
                    return Flow::Leave;
                }
                r.s32(v1, kAnswerGranted);
                if (r(v0) == r(v1))
                {
                    r.s32(v0, 1); // granted: report "busy"
                    return Flow::Leave;
                }
                r.s32(v1, kAnswerWaiting);
                if (r(v0) == r(v1))
                {
                    r.s32(s3, 1); // keep waiting: the player is busy, the scan goes on
                    return Flow::Next;
                }
                r.s32(v1, kAnswerFinished);
                if (r(v0) == r(v1))
                {
                    clearSlotArgs(); // finished: clear the slot and go on
                    r.u64(a0, r(s1));
                    PES6_CALL(kMemset, 0xC05268);
                    return Flow::Next;
                }
                return Flow::Next; // 0 or anything else: nothing to do
            }

            Flow run()
            {
                r.u64(s5, r(a0)); // the player
                r.u64(s3, 0);     // "busy" flag
                r.u64(s2, 0);     // pass number
                for (;;)          // c0519c
                {
                    r.s32(s0, 0xCB0000);
                    r.u64(s4, 0);
                    r.s32(s0, r.u32(s0) + (kSlotTableBase & 0xFFFF));
                    for (;;) // c051a8
                    {
                        const Flow f = visitSlot();
                        if (f == Flow::Leave || f == Flow::Stopped)
                            return f;
                        if (f == Flow::Next)
                            r.s32(s4, r.u32(s4) + 1); // c0529c
                        r.u64(v0, r.s(s4) < kSlotCount);
                        r.s32(s0, r.u32(s0) + kSlotStride);
                        if (r(v0) != 0)
                        {
                            PES6_BACK(0xC052A4, 0xC051A8);
                            continue;
                        }
                        break;
                    }
                    r.s32(s2, r.u32(s2) + 1);
                    r.u64(v0, r.s(s2) < 2);
                    if (r(v0) != 0)
                    {
                        PES6_BACK(0xC052B4, 0xC0519C);
                        continue;
                    }
                    break;
                }

                // A request answered "waiting": busy.
                if (r(s3) != 0)
                {
                    r.u64(v0, r(s3));
                    return Flow::Leave;
                }

                // Otherwise: is any slot (live or not) addressed to him?
                r.u64(v1, g.read<uint8_t>(r.u32(s5) + kId));
                r.s32(a0, 0xCB0000);
                r.u64(a1, 0);
                r.s32(a0, r.u32(a0) + (kSlotTableBase & 0xFFFF));
                for (;;) // c052d4
                {
                    r.u64(v0, g.read<uint8_t>(r.u32(a0) + kSlotsOffset + kSlotOwner));
                    if (r(v0) == r(v1))
                    {
                        r.s32(v0, 1);
                        break;
                    }
                    r.s32(a1, r.u32(a1) + 1);
                    r.u64(v0, r.s(a1) < kSlotCount);
                    r.s32(a0, r.u32(a0) + kSlotStride);
                    if (r(v0) != 0)
                    {
                        PES6_BACK(0xC052EC, 0xC052D4);
                        continue;
                    }
                    r.u64(v0, 0);
                    break;
                }
                if (r(v0) != 0)
                    r.s32(s3, 1);
                // ... or has he a button word staged for the coming tick?
                r.s32(v0, g.read<uint32_t>(r.u32(s5) + kStagedButtons));
                if (r(v0) != 0)
                    r.s32(s3, 1);
                r.u64(v0, r(s3));
                return Flow::Leave;
            }
        };

        Result dispatchCarrierRequests(Guest &g)
        {
            Frame frame{g, 112, 96, 6};
            if (!frame.enter()) return Result::Declined;
            Dispatcher d(g);
            if (d.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0xC0534C);
        }

        // =================================================================================================================
        // 0xC05470 Pes6Ai_RequestKind5_DropWhenArrived(player, slot)
        struct RequestKind5
        {
            Guest &g;
            R5900Context *c;
            Regs r;

            explicit RequestKind5(Guest &guest) : g(guest), c(guest.ctx()), r{guest.ctx()} {}

            uint32_t player() const { return r.u32(s3); }
            uint32_t slot() const { return r.u32(s0); }
            void toFpu(int n, uint32_t bits) { std::memcpy(&c->f[n], &bits, sizeof(bits)); }

            // a2 = 105 * team, v1 = the team's rows of the squad table, v0 = the ability byte of his squad record,
            // a0 = ability & 0x7F, a1 = 40: the arguments of 0x288670 (Pes6Attribute_Rescale) as the original leaves them
            void prepareAbilityRescale()
            {
                const uint32_t team = g.read<uint8_t>(player() + kTeam), slotInSquad = g.read<uint8_t>(player() + kSlotInSquad);
                r.u64(a2, team);
                r.u64(v1, slotInSquad);
                r.s32(a0, kSquadTable);
                r.s32(a1, kAbilityScale);
                r.s32(a2, team * 105);
                r.s32(v1, kSquadTable + team * 26880);
                r.s32(v0, slotInSquad * 840);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0) + kAbilityByte));
                r.u64(a0, r(v0) & 0x7F);
            }

            Flow run()
            {
                r.u64(s3, r(a0)); // the player
                const uint32_t postedX = uint32_t(int32_t(int16_t(g.read<uint16_t>(r.u32(a1) + kSlotX))));
                r.s32(v0, postedX);
                r.u64(s0, r(a1)); // the request
                r.s32(a2, uint32_t(int32_t(int16_t(g.read<uint16_t>(r.u32(a1) + kSlotZ)))));
                r.u64(a1, r(v0));
                PES6_CALL(0x9B33A0, 0xC05498); // Pes6Player_PlanarDistanceSqToPoint(p, x, z): squared distance run since posting

                // The variant's sub-handler judges the request; it gets the squared distance.
                r.s32(v1, g.read<uint32_t>(slot() + kSlotVariant));
                r.u64(s2, r(v0)); // distance run, squared
                r.s32(v0, 10);
                r.u64(a0, r(s3));
                r.u64(a1, r(s2));
                r.u64(a2, r(s0));
                divide(c, int32_t(r.u32(v1)), 10);
                r.u64(v1, c->hi);
                r.s32(v0, 0xCA0000);
                r.s32(v0, r.u32(v0) + uint32_t(-3632));
                r.s32(v1, r.u32(v1) << 2);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.s32(v0, g.read<uint32_t>(r.u32(v0)));
                PES6_CALL(r.u32(v0), 0xC054D4); // jalr: sub-handler 0xC9F1D0[variant % 10](p, dist2, request)
                r.u64(s1, r(v0));
                r.s32(v0, uint32_t(kAnswerWaiting));
                if (r(s1) != r(v0))
                    return answer();

                // Still waiting. Wide in the attacking third (beyond 43 m from the centre) and facing within 56 degrees
                // of where he aims: the request is finished.
                c->f[0] = g.read<float>(player() + kPosX);
                c->f[1] = FPU_ABS_S(c->f[0]);
                r.s32(v0, kWideLimitBits);
                toFpu(0, kWideLimitBits);
                if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                {
                    r.u64(a1, g.read<uint16_t>(player() + kAimHeading));
                    r.u64(a0, g.read<uint16_t>(player() + kBodyHeading));
                    PES6_CALL(0x9B3070, 0xC05514); // Pes6Heading_Distance(body, aim)
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < kFacingWindow);
                    if (r(at) != 0)
                    {
                        r.s32(v0, 1);
                        return Flow::Leave;
                    }
                }

                // Within 16 m of the opposing keeper (id 12 for ids below 12, else 1): finished.
                r.u64(a0, g.read<uint8_t>(player() + kId));
                PES6_CALL(0xAFBA70, 0xC05534); // keeper id of the other side
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v1, r.u32(v1) << 2);
                r.s32(v0, kKeeperDistanceSq);
                r.s32(v1, r.u32(v1) + player());
                r.s32(v1, g.read<uint32_t>(r.u32(v1) + kDistanceSq));
                r.u64(v0, r(v1) < r(v0));
                if (r(v0) != 0)
                {
                    r.s32(v0, 1);
                    return Flow::Leave;
                }

                // The gate byte keeps the request waiting.
                r.s32(v0, 0xCB0000);
                r.u64(v0, g.read<uint8_t>(r.u32(v0) + (kHolderGate & 0xFFFF)));
                if (r(v0) != 0)
                    return answer();

                // Ran further than his ability allows (8 m + 0.25 m per rescaled ability point, squared): finished.
                prepareAbilityRescale();
                PES6_CALL(0x288670, 0xC055B4); // Pes6Attribute_Rescale(ability & 0x7F, 40)
                r.u64(a2, g.read<uint8_t>(player() + kTeam));
                r.s32(v0, r.u32(v0) << 6);
                r.s32(s0, r.u32(v0) + kBaseRunRange);
                prepareAbilityRescale();
                PES6_CALL(0x288670, 0xC0560C); // the same rescale again
                r.s32(v0, r.u32(v0) << 6);
                r.s32(v0, r.u32(v0) + kBaseRunRange);
                const int64_t product = int64_t(int32_t(r.u32(s0))) * int64_t(int32_t(r.u32(v0)));
                c->lo = uint64_t(int64_t(int32_t(product)));
                c->hi = uint64_t(int64_t(int32_t(product >> 32)));
                r.s32(v0, uint32_t(product));
                r.u64(at, r.s(v0) < r.s(s2));
                if (r(at) == 0)
                    return answer();
                r.s32(v0, 1);
                return Flow::Leave;
            }

            // the sub-handler's own answer stands
            Flow answer()
            {
                r.u64(v0, r(s1));
                return Flow::Leave;
            }
        };

        Result requestKind5(Guest &g)
        {
            Frame frame{g, 80, 64, 4};
            if (!frame.enter()) return Result::Declined;
            RequestKind5 h(g);
            if (h.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0xC0564C);
        }

        // =================================================================================================================
        // 0xC08A80 Pes6Ai_RequestKind2_DropWhenOpponentHasBall(player, slot)
        struct RequestKind2
        {
            Guest &g;
            R5900Context *c;
            Regs r;

            explicit RequestKind2(Guest &guest) : g(guest), c(guest.ctx()), r{guest.ctx()} {}

            Flow run()
            {
                r.s32(v0, 11);
                r.s32(v1, g.read<uint32_t>(r.u32(a1) + kSlotVariant));
                r.u64(s0, r(a0)); // the player
                divide(c, int32_t(r.u32(v1)), 11);
                r.u64(v1, c->hi);
                r.s32(v0, 0xCA0000);
                r.s32(v0, r.u32(v0) + uint32_t(-3776));
                r.s32(v1, r.u32(v1) << 2);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.s32(v0, g.read<uint32_t>(r.u32(v0)));
                PES6_CALL(r.u32(v0), 0xC08AB4); // jalr: sub-handler 0xC9F140[variant % 11](p, request); its answer stays in v0

                // Nobody on the ball: the sub-handler's answer stands.
                r.s32(v1, 0x590000);
                r.u64(v1, g.read<uint8_t>(r.u32(v1) + (kBallHolderId & 0xFFFF)));
                if (r(v1) == 0)
                    return Flow::Leave;
                r.u64(a0, r(v1) & 0xFF);
                r.s32(v1, 255);
                r.u64(a2, g.read<uint8_t>(r.u32(s0) + kSide)); // his own side
                if (r(a0) == r(v1))
                    r.s32(a1, 1); // id 255 has no fixed record: record 1
                else
                {
                    r.s32(v1, 23);
                    divide(c, int32_t(r.u32(a0)), 23);
                    r.u64(a1, c->hi); // record = id % 23
                }
                r.s32(a0, r.u32(a1) << 3);
                r.s32(v1, 0x590000);
                r.s32(a0, r.u32(a0) + r.u32(a1));
                r.s32(v1, r.u32(v1) + uint32_t(kPlayerTable + kSide - 0x590000));
                r.s32(a0, r.u32(a0) << 6);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.u64(v1, g.read<uint8_t>(r.u32(v1)));
                if (r(a2) == r(v1))
                    return Flow::Leave; // the ball is on his side: the sub-handler's answer stands
                r.s32(v0, 1); // the other side has the ball: finished
                return Flow::Leave;
            }
        };

        Result requestKind2(Guest &g)
        {
            Frame frame{g, 32, 16, 1};
            if (!frame.enter()) return Result::Declined;
            RequestKind2 h(g);
            if (h.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0xC08B24);
        }

        // =================================================================================================================
        // 0xC07A70 Pes6Ai_RequestKind3_DispatchByVariant(player, slot): tail jump to 0xC9F170[variant % 5]
        Result requestKind3(Guest &g)
        {
            Regs r{g.ctx()};
            auto *c = g.ctx();
            const uint32_t slotAddr = r.u32(a1);
            if (!Guest::isPlainRam(slotAddr + kSlotVariant, 4))
                return Result::Declined;
            const int32_t variant = int32_t(g.read<uint32_t>(slotAddr + kSlotVariant));
            const uint32_t entry = kKind3SubTable + uint32_t(variant % 5) * 4;
            if (!Guest::isPlainRam(entry, 4))
                return Result::Declined;
            const uint32_t target = g.read<uint32_t>(entry);
            bool known = false;
            for (uint32_t t : kKind3Targets)
                known = known || t == target;
            if (!known)
                return Result::Declined;

            r.s32(v1, uint32_t(variant));
            r.s32(v0, 5);
            divide(c, variant, 5);
            r.u64(v1, c->hi);
            r.s32(v0, 0xCA0000);
            r.s32(v0, r.u32(v0) + uint32_t(-3728));
            r.s32(v1, r.u32(v1) << 2);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, target);
            return g.continueInOriginal(0xC07A94); // the jr itself
        }
    }

    void addRequestRewrites()
    {
        auto request = [](const char *name, uint32_t addr, RewriteFn fn) {
            Rewrite r{.name = name, .group = "rqx", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = 1u << v0, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        request("Pes6Ai_DispatchCarrierRequests", 0xC05170, dispatchCarrierRequests);
        request("Pes6Ai_RequestKind5_DropWhenArrived", 0xC05470, requestKind5);
        request("Pes6Ai_RequestKind2_DropWhenOpponentHasBall", 0xC08A80, requestKind2);
        request("Pes6Ai_RequestKind3_DispatchByVariant", 0xC07A70, requestKind3);
    }
}
