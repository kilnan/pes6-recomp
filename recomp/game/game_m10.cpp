// Match overlay, batch m10: turn starts, carrier requests and the slide-tackle candidate.
// Scratch registers are kept as the original leaves them (low 64 bits; the upper halves are only ever touched by the
// sq/lq pairs of the prologue and epilogue, which Frame reproduces).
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

        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };

        // Contiguous saves: f20 upward at sp, s0 upward immediately below the saved ra.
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

        // The caller has already executed the delay slot.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // Shared by the turn-start and slide-tackle code: the ball object pointer lives at gp-0x7DFC.
        constexpr int32_t kBallPtrGpOffset = -32252;
        constexpr uint32_t kActorBase = 0x58E5B0, kActorStride = 0x240;

        // 9B30B0 (angle difference) result as the callers consume it: the 16-bit turn from `from` to `to`, and
        // whether it is within a half turn (the 0x8001 window).
        constexpr uint32_t halfTurnWindow = 0x8001;

        // AB5840. Order an actor to start turning towards a new heading.
        //   a0 = actor control block (+4 animation handle, +26 current heading, +28 wanted heading, +34 last
        //        request, +42 pending request, +65 mode byte, +10C ball bearing)
        //   a1 = requested heading, a2 = reference bearing
        // First asks AB5120 whether the request is accepted at once (then it is done). Otherwise picks the turn
        // animation: a large angle (>= 23 from the reference) is classified against the actor's current heading and
        // its ball bearing to choose between the left / right / default turn clips (208750 with 0xC2, 0xC4 or 0x2B,
        // flag = turn direction), then commits the new heading and restarts the animation (207390 slot 6).
        Result startTurnToHeading(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 112, 96, 6, 0};
            if (!frame.enter()) return Result::Declined;
            const auto control = [&] { return r.u32(s1); };
            r.u64(s2, r(a2));
            r.u64(s1, r(a0));
            r.u64(s0, r(a1));
            PES6_CALL(0xAB5120, 0xAB5868);
            if (r(v0))
            {
                // Accepted by the fast path.
                r.s32(v0, 1);
                return frame.restoreAndReturn(0xAB5A0C);
            }
            r.u64(a0, r(s0));
            r.u64(a1, r(s2));
            PES6_CALL(0x9B30B0, 0xAB5880);
            r.u64(s4, r(v0) & 0xFFFF); // angular distance from the reference bearing
            r.u64(a0, r(s0) & 0xFFFF);
            r.u64(v0, g.read<uint16_t>(control() + 0x28));
            r.s32(a2, 0x10000);
            r.u64(v1, halfTurnWindow);
            r.u64(at, r.s(s4) < 23);
            r.s32(v0, r.u32(a0) - r.u32(v0));
            r.s32(v0, r.u32(v0) + r.u32(a2));
            r.u64(v0, r(v0) & 0xFFFF);
            // s5: the requested heading lies within a half turn of the wanted heading
            r.u64(s5, r.s(v0) < r.s(v1));

            // Common tail: restart the animation (207390 slot 6), remember the request and the mode byte.
            auto finish = [&](uint32_t resumeSite207390) -> Result {
                r.s32(a0, g.read<uint32_t>(control() + 4));
                r.s32(a1, 6);
                PES6_CALL(0x207390, resumeSite207390);
                g.write<uint16_t>(control() + 0x34, uint16_t(r(s0)));
                r.u64(a0, g.read<uint16_t>(control() + 0x28));
                r.s32(v0, 1);
                g.write<uint16_t>(control() + 0x42, uint16_t(r(a0)));
                r.u64(v1, g.read<uint8_t>(0x5926E2));
                g.write<uint8_t>(control() + 0x65, uint8_t(r(v1)));
                return frame.restoreAndReturn(0xAB5A0C);
            };

            if (r(at))
            {
                // Small angle: plain turn clip (0x2B) with the direction flag.
                r.s32(a0, g.read<uint32_t>(control() + 4));
                r.u64(a2, r(s5));
                r.s32(a1, 0x2B);
                PES6_CALL(0x208750, 0xAB59B8);
                r.u64(v0, g.read<uint16_t>(control() + 0x28));
                g.write<uint16_t>(control() + 0x26, uint16_t(r(v0)));
                return finish(0xAB59CC);
            }

            r.u64(s3, r(s2) & 0xFFFF);
            r.u64(a1, r(s2));
            r.s32(v0, r.u32(a0) - r.u32(s3));
            r.u64(a0, g.read<uint16_t>(control() + 0x26));
            r.s32(v0, r.u32(v0) + r.u32(a2));
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(s2, r.s(v0) < r.s(v1)); // delay slot of the call below: the reference lies within a half turn
            PES6_CALL(0x9B30B0, 0xAB58CC);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(at, r.s(s4) < r.s(v0));
            bool sameSide = false;
            if (r(at))
            {
                // The current heading is closer to the reference than the requested one: compare the directions.
                r.u64(a0, g.read<uint16_t>(control() + 0x26));
                r.s32(v1, 0x10000);
                r.s32(v0, 0x8001);
                r.u64(a1, r(s2) & 0xFF);
                r.s32(a0, r.u32(a0) - r.u32(s3));
                r.s32(v1, r.u32(a0) + r.u32(v1));
                r.u64(v1, r(v1) & 0xFFFF);
                r.u64(v0, r.s(v1) < r.s(v0));
                sameSide = r(a1) == r(v0);
            }
            if (sameSide)
            {
                // Opposite turn clip 0xC2 with the inverted direction.
                r.s32(a0, g.read<uint32_t>(control() + 4));
                r.u64(v0, r(s5) & 0xFF);
                r.u64(v0, r(v0) ^ 1);
                r.s32(a1, 0xC2);
                r.u64(a2, r(v0) & 0xFF);
                PES6_CALL(0x208750, 0xAB591C);
                r.u64(v0, g.read<uint16_t>(control() + 0x28));
            }
            else
            {
                r.u64(a1, g.read<uint16_t>(control() + 0x26));
                r.s32(v1, 0x10000);
                r.u64(a0, g.read<uint16_t>(control() + 0x10C));
                r.s32(v0, 0x8001);
                r.u64(a2, r(s5) & 0xFF);
                r.s32(a0, r.u32(a1) - r.u32(a0));
                r.s32(v1, r.u32(a0) + r.u32(v1));
                r.u64(v1, r(v1) & 0xFFFF);
                r.u64(v0, r.s(v1) < r.s(v0));
                if (r(a2) != r(v0))
                {
                    // ball bearing on the other side: default clip 0x2B
                    r.s32(a0, g.read<uint32_t>(control() + 4));
                    r.u64(a2, r(s5));
                    r.s32(a1, 0x2B);
                    PES6_CALL(0x208750, 0xAB5974);
                }
                else
                {
                    r.s32(a0, g.read<uint32_t>(control() + 4));
                    r.u64(a2, r(s5));
                    r.s32(a1, 0xC4);
                    PES6_CALL(0x208750, 0xAB5960);
                }
                r.u64(v0, g.read<uint16_t>(control() + 0x28));
            }
            g.write<uint16_t>(control() + 0x26, uint16_t(r(v0)));
            return finish(0xAB5988);
        }

        // C05170. Walk the ten carrier-request slots (64 bytes each at CB56DC, in two passes: first the slots with
        // the "priority" byte set, then the others) and let the request handler of every live slot that belongs to
        // the asking player (a0 = player, +0 is its id) answer. A handler answers 0/other = nothing, 1 = done (clear
        // the slot), 2 = keep waiting (the player has a pending request), 3 = granted, 4 = granted and clear.
        // Result: 1 when granted, else whether the player still has a request pending (queued, or +B4 set).
        Result dispatchCarrierRequests(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 112, 96, 6, 0};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t queue = 0xCB52A0, slotOffset = 0x43C, slotSize = 0x40, handlerTable = 0xC9F0F0;
            enum Slot : uint32_t { owner = 8, priority = 9, request = 12 };
            const auto clearSlot = [&](uint32_t site) -> bool {
                // memset(slot, 0, 64) through the table; a1/a2 as the delay slots leave them
                r.u64(a1, 0);
                r.s32(a2, 64);
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(0x1C48E8, site);
            };
            r.u64(s5, r(a0));
            r.u64(s3, 0); // the player has a request queued
            r.u64(s2, 0); // pass
            r.u64(s4, 0);
            for (;;)
            {
                r.s32(s0, queue); // lui + addiu
                r.u64(s4, 0);
                for (;;)
                {
                    r.s32(a0, g.read<uint32_t>(r.u32(s0) + slotOffset)); // handler index, 0 = free
                    r.s32(s1, r.u32(s0) + slotOffset);
                    if (r(a0))
                    {
                        bool take;
                        r.u64(v0, g.read<uint8_t>(r.u32(s1) + priority));
                        take = r(s2) == 0 ? r(v0) != 0 : r(v0) == 0;
                        if (take)
                        {
                            r.s32(v0, g.read<uint32_t>(r.u32(s1) + request));
                            if (!r(v0))
                            {
                                // empty slot: wipe it
                                r.u64(a0, r(s1));
                                if (!clearSlot(0xC05320)) return Result::Resumed;
                                PES6_BACK(0xC05328, 0xC0529C);
                            }
                            else
                            {
                                r.u64(v1, g.read<uint8_t>(r.u32(s5)));
                                r.u64(v0, g.read<uint8_t>(r.u32(s1) + owner));
                                if (r(v1) == r(v0))
                                {
                                    r.s32(v0, 0xCA0000);
                                    r.s32(v1, r.u32(a0) << 2);
                                    r.s32(v0, r.u32(v0) + uint32_t(-3856));
                                    r.u64(a0, r(s5));
                                    r.s32(v0, r.u32(v0) + r.u32(v1));
                                    r.s32(v0, g.read<uint32_t>(r.u32(v0)));
                                    r.u64(a1, r(s1));
                                    if (!g.call(r.u32(v0), 0xC05214))
                                        return Result::Resumed;
                                    const auto answer = r.u32(v0);
                                    r.s32(v1, 4);
                                    if (answer == 4)
                                    {
                                        r.u64(a0, r(s1));
                                        if (!clearSlot(0xC0528C)) return Result::Resumed;
                                        r.s32(v0, 1);
                                        return frame.restoreAndReturn(0xC0534C);
                                    }
                                    r.s32(v1, 3);
                                    if (answer == 3)
                                    {
                                        r.s32(v0, 1);
                                        return frame.restoreAndReturn(0xC0534C);
                                    }
                                    r.s32(v1, 2);
                                    if (answer == 2)
                                        r.s32(s3, 1);
                                    else
                                    {
                                        r.s32(v1, 1);
                                        if (answer == 1)
                                        {
                                            r.u64(a0, r(s1));
                                            if (!clearSlot(0xC05268)) return Result::Resumed;
                                            PES6_BACK(0xC05270, 0xC0529C);
                                        }
                                    }
                                }
                            }
                        }
                    }
                    // next slot (the delay slot advances the slot pointer whether or not the loop continues)
                    r.s32(s4, r.u32(s4) + 1);
                    r.u64(v0, r.s(s4) < 10);
                    r.s32(s0, r.u32(s0) + slotSize);
                    if (!r(v0)) break;
                    PES6_BACK(0xC052A4, 0xC051A8);
                }
                r.s32(s2, r.u32(s2) + 1);
                r.u64(v0, r.s(s2) < 2);
                if (!r(v0)) break;
                PES6_BACK(0xC052B4, 0xC0519C);
            }

            if (!r(s3))
            {
                // Nothing queued: is the player the owner (+8) of any slot, or does it have a request of its own (+B4)?
                r.u64(v1, g.read<uint8_t>(r.u32(s5)));
                r.s32(a0, 0xCB0000);
                r.u64(a1, 0);
                r.s32(a0, r.u32(a0) + 0x52A0);
                for (;;)
                {
                    r.u64(v0, g.read<uint8_t>(r.u32(a0) + 0x444));
                    if (r(v0) == r(v1))
                    {
                        r.s32(v0, 1);
                        break;
                    }
                    r.s32(a1, r.u32(a1) + 1);
                    r.u64(v0, r.s(a1) < 10);
                    r.s32(a0, r.u32(a0) + slotSize);
                    if (!r(v0))
                    {
                        r.u64(v0, 0);
                        break;
                    }
                    PES6_BACK(0xC052EC, 0xC052D4);
                }
                if (r(v0)) r.s32(s3, 1);
                r.s32(v0, g.read<uint32_t>(r.u32(s5) + 0xB4));
                if (r(v0)) r.s32(s3, 1);
            }
            r.u64(v0, r(s3));
            return frame.restoreAndReturn(0xC0534C);
        }

        // AE5920. Build the slide-tackle candidate record for an opponent (a0 = actor id, 255 = the second actor
        // slot; a1 = approach byte; a2 = output record):
        //   +0 actor id, +1 approach, +2 flag (the ball is far from the opponent), +4 role/heading table entry,
        //   +6 predicted-ball index, +8 time to reach (AB4270), +C/+10/+14 projected ball X/Y/Z,
        //   +18 bearing opponent -> ball, +1A its angular difference from the opponent facing, +1E facing.
        // Result 1 = usable candidate, 0 = refused (slide tackles disabled, or the opponent is too far off).
        Result buildSlideTackleTarget(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t bearingTo = 0x9B3480, angleDifference = 0x9B30B0;
            const auto out = [&] { return r.u32(s1); };
            const auto ball = [&] { return g.read<uint32_t>(r.u32(gp) + uint32_t(kBallPtrGpOffset)); };
            // div by 23 as the original leaves HI/LO: the dividend is 0..255
            const auto modulo23 = [&](uint32_t value) {
                c->lo = uint64_t(int64_t(int32_t(value / 23)));
                c->hi = uint64_t(int64_t(int32_t(value % 23)));
            };
            r.u64(s2, r(a1));
            r.u64(v0, g.read<uint8_t>(0x591F14)); // slide tackles locked out
            r.u64(s1, r(a2));
            if (r(v0))
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xAE5B3C);
            }
            r.u64(v1, r(a0) & 0xFF);
            r.s32(v0, 255);
            if (r(v1) == r(v0))
                r.s32(a0, 1);
            else
            {
                r.s32(v0, 23);
                modulo23(r.u32(v1));
                r.u64(a0, c->hi);
            }
            // v1 = slot * 0x240, s0 = actor
            r.s32(v1, r.u32(a0) << 3);
            r.s32(v0, 0x590000);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v0, r.u32(v0) + uint32_t(-6736));
            r.s32(v1, r.u32(v1) << 6);
            r.s32(s0, r.u32(v0) + r.u32(v1));
            r.u64(v0, g.read<uint8_t>(r.u32(s0)));
            r.u64(a0, r(s0));
            g.write<uint8_t>(out(), uint8_t(r(v0)));
            g.write<uint8_t>(out() + 1, uint8_t(r(s2)));
            PES6_CALL(0xAB4270, 0xAE5988); // time to reach, in f0
            g.write<float>(out() + 8, c->f[0]);
            c->f[12] = g.read<float>(out() + 8);
            r.s32(a0, 16);
            PES6_CALL(0x9F4DC0, 0xAE5998);
            g.write<uint16_t>(out() + 6, uint16_t(r(v0)));
            r.u64(a0, r(s0));
            PES6_CALL(0x997E60, 0xAE59A4);
            if (r(v0))
            {
                // the actor is in a special state: let it settle, then take the facing it ends up with
                r.u64(a0, r(s0));
                PES6_CALL(0x99EAE0, 0xAE5B08);
                r.u64(a0, r(s0));
                PES6_CALL(0x99DFF0, 0xAE5B10);
                g.write<uint16_t>(out() + 0x1E, uint16_t(r(v0)));
                PES6_BACK(0xAE5B18, 0xAE59BC);
            }
            else
            {
                r.u64(v0, g.read<uint16_t>(r.u32(s0) + 0x26));
                g.write<uint16_t>(out() + 0x1E, uint16_t(r(v0)));
            }

            // Projected ball position at the predicted index (ball trajectory arrays at +47C, +7FC, +B7C).
            const auto sample = [&](uint32_t arrayOffset, uint32_t dest) {
                r.u64(a1, g.read<uint16_t>(out() + 6));
                r.s32(a0, ball());
                r.s32(a1, r.u32(a1) << 2);
                r.s32(a0, r.u32(a1) + r.u32(a0));
                c->f[0] = g.read<float>(r.u32(a0) + arrayOffset);
                g.write<float>(out() + dest, c->f[0]);
            };
            r.u64(a1, g.read<uint16_t>(out() + 6));
            r.u64(v1, r(s2) & 0xFF);
            r.s32(a0, ball());
            r.s32(v0, 255);
            r.s32(a1, r.u32(a1) << 2);
            r.s32(a0, r.u32(a1) + r.u32(a0));
            c->f[0] = g.read<float>(r.u32(a0) + 0x47C);
            g.write<float>(out() + 0xC, c->f[0]);
            sample(0x7FC, 0x10);
            r.u64(a1, g.read<uint16_t>(out() + 6));
            r.s32(a0, ball());
            r.s32(a1, r.u32(a1) << 2);
            r.s32(a0, r.u32(a1) + r.u32(a0));
            c->f[0] = g.read<float>(r.u32(a0) + 0xB7C);
            g.write<float>(out() + 0x14, c->f[0]);
            if (r(v1) == r(v0))
            {
                // approach 255: no role entry
                g.write<uint16_t>(out() + 4, 0);
                PES6_BACK(0xAE5B20, 0xAE5A50);
            }
            else
            {
                // (the original repeats the 255 test with a likely branch that can no longer be taken)
                r.s32(v0, 23);
                modulo23(r.u32(v1));
                r.u64(a0, c->hi);
                r.s32(v1, r.u32(a0) << 3);
                r.s32(v0, 0x590000);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v0, r.u32(v0) + uint32_t(-6736));
                r.s32(v1, r.u32(v1) << 6);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                r.s32(v0, r.u32(v0) << 1);
                r.s32(v0, r.u32(v0) + r.u32(s0));
                r.u64(v0, g.read<uint16_t>(r.u32(v0) + 0x128));
                g.write<uint16_t>(out() + 4, uint16_t(r(v0)));
            }

            // Bearing opponent -> ball and how far off the opponent's facing it is.
            c->f[12] = g.read<float>(out() + 0xC);
            c->f[13] = g.read<float>(out() + 0x14);
            r.u64(a0, r(s0));
            PES6_CALL(bearingTo, 0xAE5A58);
            g.write<uint16_t>(out() + 0x18, uint16_t(r(v0)));
            r.u64(a1, g.read<uint16_t>(out() + 0x18));
            r.u64(a0, g.read<uint16_t>(r.u32(s0) + 0x26));
            PES6_CALL(angleDifference, 0xAE5A68);
            g.write<uint16_t>(out() + 0x1A, uint16_t(r(v0)));
            g.write<uint8_t>(out() + 2, 0);
            r.u64(v0, g.read<uint8_t>(0x591E4C));
            bool usable = true;
            if (r(v0))
            {
                r.u64(v1, g.read<uint8_t>(r.u32(s0)));
                r.u64(v0, r(v0) & 0xFF);
                if (r(v1) != r(v0))
                {
                    r.u64(v0, g.read<uint16_t>(out() + 0x1A));
                    r.u64(at, r.s(v0) < 81);
                    if (!r(at))
                    {
                        // Far off and not the ball carrier's side: re-aim at the ball the opponent is heading for.
                        r.u64(v1, 1);
                        r.s32(v0, 0x590000);
                        g.write<uint8_t>(out() + 2, uint8_t(r(v1)));
                        r.u64(v1, g.read<uint8_t>(r.u32(v0) + 0x26DC));
                        r.s32(v0, ball());
                        r.s32(v1, r.u32(v1) << 2);
                        r.s32(v0, r.u32(v1) + r.u32(v0));
                        c->f[12] = g.read<float>(r.u32(v0) + 0x47C);
                        c->f[13] = g.read<float>(r.u32(v0) + 0xB7C);
                        r.u64(a0, r(s0));
                        PES6_CALL(bearingTo, 0xAE5ACC);
                        g.write<uint16_t>(out() + 0x18, uint16_t(r(v0)));
                        r.u64(a1, g.read<uint16_t>(out() + 0x18));
                        r.u64(a0, g.read<uint16_t>(r.u32(s0) + 0x26));
                        PES6_CALL(angleDifference, 0xAE5ADC);
                        g.write<uint16_t>(out() + 0x1A, uint16_t(r(v0)));
                        r.u64(v0, g.read<uint16_t>(out() + 0x1A));
                        r.u64(at, r.s(v0) < 81);
                        usable = r(at) != 0;
                        if (!usable)
                            r.u64(v0, 0); // delay slot of the jump to the epilogue
                    }
                }
            }
            if (usable)
                r.s32(v0, 1);
            return frame.restoreAndReturn(0xAE5B3C);
        }

        // B0B280. Decide whether the player (a0) should break into a run for the loose ball and, if so, start it
        // (B09470). Conditions, in order, each failing with 0:
        //   - the possession timer (5926F0, as a float) beyond the limit at 5926D8 requires that the player is the
        //     owner of the ball (591E19);
        //   - a ball at someone's feet (591E4C) must be this player's;
        //   - the ball is within 112 angle units of the ball's own heading from the player (9B3480 / 9B30B0);
        //   - while no pad direction is held (591E7C == 0) and the ball is airborne (591F38 != 32767) the player's
        //     +1C must exceed 4352 - 12 * (+5C);
        //   - the ball, projected 576 units ahead (BBB990 / BBB9C0 give the offsets), is inside the pitch
        //     (AA3210 >= 0x19001) and the trajectory sample is low enough (< 3008);
        //   - the heading (+2A) is within 80 and the ball is not rushing away along the facing (+14 * X below the 0xC6106400 limit).
        Result tryStartBallRun(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            Frame frame{g, 64, 48, 2, 1};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t angleDifference = 0x9B30B0, bearingTo = 0x9B3480, framesToTicks = 0x2AE670; // frames -> ticks, not a random number (GAME_AI.md, correction 6/12)
            const auto fail = [&] {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xB0B4C4);
            };
            const auto ball = [&] { return g.read<uint32_t>(r.u32(gp) + uint32_t(kBallPtrGpOffset)); };
            const auto fcmpLess = [&](float lhs, float rhs) {
                const bool less = FPU_C_OLT_S(lhs, rhs);
                c->fcr31 = less ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return less;
            };
            r.s32(v0, 0x590000);
            r.s32(v1, 0x590000);
            r.u64(v0, g.read<uint8_t>(0x5926F0));
            f[1] = g.read<float>(0x5926D8);
            r.u64(s1, r(a0));
            // (the original has a branch for a negative byte; a byte read is never negative)
            f[0] = FPU_CVT_S_W(int32_t(r.u32(v0)));
            if (fcmpLess(f[1], f[0]))
            {
                r.s32(v0, 0x590000);
                r.u64(v1, g.read<uint8_t>(r.u32(s1)));
                r.u64(v0, g.read<uint8_t>(0x591E19));
                if (r(v1) != r(v0)) return fail();
            }
            r.s32(v0, 0x590000);
            r.u64(v0, g.read<uint8_t>(0x591E4C));
            if (r(v0))
            {
                r.u64(v1, g.read<uint8_t>(r.u32(s1)));
                r.u64(v0, r(v0) & 0xFF);
                if (r(v1) != r(v0)) return fail();
            }

            // Ball projected a random few steps ahead: bearing of the player to it.
            r.s32(v0, 0x590000);
            r.s32(v1, 10);
            r.u64(v0, g.read<uint8_t>(0x5926E0));
            r.s32(a0, r.u32(v1) - r.u32(v0));
            PES6_CALL(framesToTicks, 0xB0B330);
            r.s32(v1, r.u32(v0) << 2);
            r.s32(v0, ball());
            r.s32(v0, r.u32(v1) + r.u32(v0));
            f[12] = g.read<float>(r.u32(v0) + 0x47C);
            f[13] = g.read<float>(r.u32(v0) + 0xB7C);
            r.u64(a0, r(s1));
            PES6_CALL(bearingTo, 0xB0B34C);
            r.u64(s0, r(v0) & 0xFFFF);

            r.s32(v0, 0x590000);
            r.s32(v0, g.read<uint32_t>(0x591E7C));
            if (!r(v0))
            {
                r.s32(v0, 0x590000);
                r.s32(v1, 0x7FFF);
                r.s32(v0, g.read<uint32_t>(0x591F38));
                if (r(v0) != r(v1))
                {
                    r.u64(a0, g.read<uint8_t>(r.u32(s1) + 0x5C));
                    r.s32(v0, 0x1100);
                    r.s32(a1, g.read<uint32_t>(r.u32(s1) + 0x1C));
                    r.s32(v1, r.u32(a0) << 1);
                    r.s32(v1, r.u32(v1) + r.u32(a0));
                    r.s32(v1, r.u32(v1) << 2);
                    r.s32(v0, r.u32(v0) - r.u32(v1));
                    r.u64(at, r.s(v0) < r.s(a1));
                    if (!r(at)) return fail();
                }
            }
            r.s32(v0, ball());
            r.u64(a1, g.read<uint16_t>(r.u32(v0) + 0x58));
            r.u64(a0, r(s0));
            PES6_CALL(angleDifference, 0xB0B3B4);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(v0, r.s(v0) < 112);
            if (!r(v0)) return fail();
            r.u64(a0, r(s0)); // delay slot of the likely branch, taken here
            r.s32(a1, 576);
            PES6_CALL(0xBBB990, 0xB0B3D4);
            f[1] = std::bit_cast<float>(r.u32(v0));
            r.u64(a0, r(s0));
            f[0] = g.read<float>(r.u32(s1) + 0xE0);
            r.s32(a1, 576);
            f[1] = FPU_CVT_S_W(std::bit_cast<int32_t>(f[1]));
            f[20] = FPU_ADD_S(f[0], f[1]); // delay slot of the call below
            PES6_CALL(0xBBB9C0, 0xB0B3F0);
            f[1] = std::bit_cast<float>(r.u32(v0));
            r.u64(a0, r(s1));
            f[0] = g.read<float>(r.u32(s1) + 0xE8);
            f[1] = FPU_CVT_S_W(std::bit_cast<int32_t>(f[1]));
            f[13] = FPU_ADD_S(f[0], f[1]);
            f[12] = FPU_MOV_S(f[20]);
            PES6_CALL(0xAA3210, 0xB0B40C);
            r.s32(at, 0x10000);
            r.u64(at, r(at) | 0x9001);
            r.u64(at, r.s(v0) < r.s(at));
            if (r(at)) return fail();

            r.s32(v0, 0x590000);
            r.u64(a0, g.read<uint8_t>(r.u32(v0) + 0x26E4));
            PES6_CALL(framesToTicks, 0xB0B434);
            r.s32(v1, r.u32(v0) << 2);
            r.s32(v0, ball());
            r.s32(v0, r.u32(v1) + r.u32(v0));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 0x10BC));
            r.u64(at, r.s(v0) < 3008);
            if (r(at))
            {
                r.u64(a1, g.read<uint16_t>(r.u32(s1) + 0x2A));
                r.u64(a0, r(s0));
                PES6_CALL(angleDifference, 0xB0B45C);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 80);
                if (!r(at)) return fail();
                r.s32(v1, int32_t(int16_t(g.read<uint16_t>(r.u32(s1) + 0x14))));
                r.s32(v0, 0xC6100000);
                r.u64(v0, r(v0) | 0x6400);
                f[1] = g.read<float>(r.u32(s1) + 0xE0);
                f[0] = std::bit_cast<float>(r.u32(v0));
                f[2] = std::bit_cast<float>(r.u32(v1));
                f[2] = FPU_CVT_S_W(std::bit_cast<int32_t>(f[2]));
                f[1] = FPU_MUL_S(f[2], f[1]);
                if (fcmpLess(f[1], f[0])) return fail();
            }
            r.u64(a0, r(s1));
            PES6_CALL(0xB09470, 0xB0B4AC);
            return frame.restoreAndReturn(0xB0B4C4);
        }

        // 9850D0. Strategy buttons of a controller (a0 = pad index, a1 = team id). The team's input mode (2C7BF0)
        // decides what the four strategy buttons do:
        //   mode 0: the first pressed button (99F3A0 mask, in the order 0x100000, 0x200000, 0x800000, 0x400000)
        //           toggles its bit (1, 2, 4, 8) in the team's strategy flags at 591EF2[team]: set -> clear it,
        //           clear -> activate it (984C50);
        //   mode 1: the "latch" button (bit 8 of the pad word at CB62B8, 24 bytes per pad) is latched in CB5F00[pad];
        //           released again, the latch is consumed: the first bit of the strategy flags is toggled as above
        //           and both latches (CB5F00 and CB5EE0) are cleared;
        //   mode 2 and others: nothing.
        // Always returns 0 (v0), through the shared tail at 9851EC that every path reaches by a backward jump.
        Result updateStrategyInput(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t strategyFlags = 0x591EF2, latchPressed = 0xCB5F00, latchPending = 0xCB5EE0, padWords = 0xCB62B8;
            constexpr uint32_t scanButton = 0x99F3A0, activateStrategy = 0x984C50;
            r.u64(s2, r(a1));
            r.u64(s0, r(a0));
            r.u64(a0, r(s2) & 0xFF);
            PES6_CALL(0x2C7BF0, 0x9850EC);
            r.u64(v1, r(v0) & 0xFF);
            const uint32_t mode = r.u32(v1);

            // address of the team's flag byte (v1) and its value (v0 & bit) as the code computes them
            const auto flagAddress = [&] {
                r.s32(v0, 0x590000);
                r.u64(v1, r(s2) & 0xFF);
                r.s32(v0, r.u32(v0) + 0x1EF2);
                r.s32(v1, r.u32(v0) + r.u32(v1));
            };

            if (mode == 0)
            {
                r.u64(a0, r(s0)); // delay slot of the likely branch
                struct Button
                {
                    uint32_t mask, bit, scanSite, activateSite, backSite, clearBackSite;
                };
                // clearBackSite = 0: the first button falls through into the tail, the others jump back to it
                static constexpr Button buttons[] = {
                    {0x100000, 1, 0x9851B0, 0x985230, 0x985238, 0},
                    {0x200000, 2, 0x985240, 0x985280, 0x985288, 0x985278},
                    {0x800000, 4, 0x985290, 0x9852D0, 0x9852D8, 0x9852C8},
                    {0x400000, 8, 0x9852E0, 0x985320, 0x985328, 0x985318},
                };
                for (const Button &b : buttons)
                {
                    r.s32(a1, b.mask);
                    PES6_CALL(scanButton, b.scanSite);
                    if (!r(v0))
                    {
                        // not pressed: try the next one (its a0 comes from the likely branch's delay slot)
                        if (&b != &buttons[3]) r.u64(a0, r(s0));
                        continue;
                    }
                    flagAddress();
                    r.u64(v0, g.read<uint8_t>(r.u32(v1)));
                    r.u64(v0, r(v0) & b.bit);
                    if (!r(v0))
                    {
                        // strategy off: switch it on
                        r.u64(a0, r(s2));
                        r.s32(a1, b.bit);
                        PES6_CALL(activateStrategy, b.activateSite);
                        PES6_BACK(b.backSite, 0x9851EC);
                    }
                    else
                    {
                        // strategy on: switch it off
                        r.u64(v0, g.read<uint8_t>(r.u32(v1)));
                        r.u64(v0, r(v0) & (~b.bit & 0xFF));
                        g.write<uint8_t>(r.u32(v1), uint8_t(r(v0)));
                        if (b.clearBackSite) PES6_BACK(b.clearBackSite, 0x9851EC);
                    }
                    r.u64(v0, 0);
                    return frame.restoreAndReturn(0x98533C);
                }
                // no button pressed: the last scan's branch jumps back to the tail
                PES6_BACK(0x9852E8, 0x9851EC);
                r.u64(v0, 0);
                return frame.restoreAndReturn(0x98533C);
            }

            r.s32(a1, 1);
            if (mode == 1)
            {
                r.u64(a2, r(s0) & 0xFF); // delay slot of the likely branch, taken
                r.s32(v1, 0xCB0000);
                r.s32(a0, r.u32(a2) << 1);
                r.s32(v1, r.u32(v1) + (padWords & 0xFFFF));
                r.s32(a0, r.u32(a0) + r.u32(a2));
                r.s32(v0, 256);
                r.s32(a0, r.u32(a0) << 3);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v1, g.read<uint32_t>(r.u32(v1)));
                r.u64(v1, r(v1) & 0x100);
                if (r(v1) == r(v0))
                {
                    // button held: remember it
                    r.s32(v0, 0xCB0000);
                    r.s32(v1, r.u32(a2) << 2);
                    r.s32(v0, r.u32(v0) + (latchPressed & 0xFFFF));
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    g.write<uint32_t>(r.u32(v0), r.u32(a1));
                    PES6_BACK(0x985208, 0x9851EC);
                    r.u64(v0, 0);
                    return frame.restoreAndReturn(0x98533C);
                }
                r.s32(v0, 0xCB0000);
                r.s32(s1, r.u32(a2) << 2);
                r.s32(v0, r.u32(v0) + (latchPressed & 0xFFFF));
                r.s32(s0, r.u32(v0) + r.u32(s1));
                r.s32(v0, g.read<uint32_t>(r.u32(s0)));
                bool consume = r(v0) != 0;
                if (consume)
                {
                    r.s32(v0, 0xCB0000);
                    r.s32(v0, r.u32(v0) + (latchPending & 0xFFFF));
                    r.s32(v0, r.u32(v0) + r.u32(s1));
                    r.s32(v0, g.read<uint32_t>(r.u32(v0)));
                    consume = r(v0) == 0;
                }
                if (consume)
                {
                    flagAddress();
                    r.u64(v0, g.read<uint8_t>(r.u32(v1)));
                    r.u64(v0, r(v0) & 1);
                    if (!r(v0))
                    {
                        r.u64(a0, r(s2));
                        PES6_CALL(activateStrategy, 0x985210);
                    }
                    else
                    {
                        r.u64(v0, g.read<uint8_t>(r.u32(v1)));
                        r.u64(v0, r(v0) & 0xFE);
                        g.write<uint8_t>(r.u32(v1), uint8_t(r(v0)));
                    }
                }
                // consume the latches
                r.s32(v0, 0xCB0000);
                g.write<uint32_t>(r.u32(s0), 0);
                r.s32(v0, r.u32(v0) + (latchPending & 0xFFFF));
                r.s32(v0, r.u32(v0) + r.u32(s1));
                g.write<uint32_t>(r.u32(v0), 0);
                PES6_BACK(0x985228, 0x9851EC);
                r.u64(v0, 0);
                return frame.restoreAndReturn(0x98533C);
            }

            // mode 2 and unknown modes: nothing to do
            r.u64(v0, 0);
            return frame.restoreAndReturn(0x98533C);
        }

        // 991F40. Look through the five request records of the current play (table pointer at gp-0x7968, records
        // of 64 bytes: +4 kind, +8 actor id, +1C timestamp, +44 state, +6C deadline) for one that concerns the asking
        // player's team and whose kind is 6, 10 or 15 and whose timestamp is close to the clock (591DC4, window
        // 591BE4 * 2); a request of the other team with another kind ends the search with 255. s0 becomes the
        // priority found: 1, or 2 when the record's state is 1 and its deadline is at least 0x1000001.
        //   a0 = player, a1 = byte that receives 1 when the ball owner's side has to wait (9924B0 == 2).
        // Result: 255 = no usable request, else the priority (s0), 0 when the owner's side must wait.
        Result resolveBallRequest(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter()) return Result::Declined;
            enum Request : uint32_t { kind = 4, actor = 8, stamp = 0x1C, state = 0x44, deadline = 0x6C };
            // div by 23 (the slot of an actor id), HI/LO as the original leaves them; the dividend is 0..254
            const auto divide23 = [&](uint32_t value) {
                c->lo = uint64_t(int64_t(int32_t(value / 23)));
                c->hi = uint64_t(int64_t(int32_t(value % 23)));
            };
            const auto finish = [&](uint32_t value) {
                r.s32(v0, value);
                return frame.restoreAndReturn(0x992218);
            };
            r.s32(t1, g.read<uint32_t>(r.u32(gp) + uint32_t(-31080)));
            r.u64(v0, g.read<uint8_t>(r.u32(t1) + 8));
            r.u64(s1, r(a1));
            if (!r(v0)) return finish(255);

            r.s32(v0, 0x590000);
            r.u64(s0, 0);
            r.s32(t0, g.read<uint32_t>(r.u32(v0) + 0x1DC4)); // the clock
            r.u64(t3, 0);
            r.u64(t2, r(t1));
            r.s32(v1, 1);
            r.s32(a1, 23);
            r.s32(t7, 6);
            r.s32(s2, 15);
            r.s32(t6, 10);
            r.s32(t5, 2);
            r.s32(a2, 255);
            r.s32(v0, 0x590000);
            r.u64(v0, g.read<uint8_t>(r.u32(v0) + 0x1BE4));
            r.s32(a3, r.u32(v0) << 1); // timestamp window
            r.s32(v0, 0x590000);
            r.s32(v0, r.u32(v0) + uint32_t(-6736)); // actor table

            // --- scan the five records (t3 = index, t2 = record)
            for (;;)
            {
                bool next = true;
                r.u64(t4, g.read<uint8_t>(r.u32(t2) + actor));
                if (r(t4) != 0 && r(t4) != r(a2))
                {
                    r.u64(t9, g.read<uint8_t>(r.u32(a0) + 0x13)); // the asking player's team
                    divide23(r.u32(t4));
                    r.u64(t8, c->hi);
                    r.s32(t4, r.u32(t8) << 3);
                    r.s32(t4, r.u32(t4) + r.u32(t8));
                    r.s32(t4, r.u32(t4) << 6);
                    r.s32(t4, r.u32(v0) + r.u32(t4));
                    r.u64(t4, g.read<uint8_t>(r.u32(t4) + 0x13)); // team of the request's actor
                    const bool sameTeam = r(t9) == r(t4);
                    r.s32(t4, g.read<uint32_t>(r.u32(t2) + kind));
                    if (!sameTeam)
                    {
                        // The other team's request of kind 15 / 6 is skipped, any other kind ends the search.
                        if (r(t4) != r(s2) && r(t4) != r(t7))
                            return finish(255);
                    }
                    else if (r(t4) == r(t6) || r(t4) == r(s2) || r(t4) == r(t7))
                    {
                        r.s32(t4, g.read<uint32_t>(r.u32(t2) + stamp));
                        r.s32(t4, r.u32(t4) - r.u32(t0));
                        if (r.s(t4) <= 0) r.s32(t4, 0 - r.u32(t4)); // |stamp - clock|
                        r.u64(at, r.s(t4) < r.s(a3));
                        if (r(at))
                        {
                            r.s32(t4, g.read<uint32_t>(r.u32(t2) + state));
                            r.u64(s0, r(v1)); // priority 1 (delay slot of the next test)
                            if (r(t4) == r(v1))
                            {
                                r.s32(t4, g.read<uint32_t>(r.u32(t2) + deadline));
                                r.s32(at, 0x1000000);
                                r.u64(at, r(at) | 1);
                                r.u64(at, r(t4) < r(at));
                                if (!r(at))
                                    r.u64(s0, r(t5)); // priority 2
                            }
                        }
                        if (r(s0)) next = false;
                    }
                }
                if (!next) break;
                r.s32(t3, r.u32(t3) + 1);
                r.u64(t4, r.s(t3) < 5);
                r.s32(t2, r.u32(t2) + 0x40);
                if (!r(t4)) break;
                PES6_BACK(0x992084, 0x991FA8);
            }
            if (!r(s0)) return finish(255);

            // --- a request was found (s0 = its priority)
            r.s32(v0, g.read<uint32_t>(r.u32(t1) + 4));
            r.s32(a0, 1);
            if (r(v0) == r(a0))
            {
                r.u64(v0, g.read<uint8_t>(r.u32(t1) + 0x30));
                r.u64(v1, r(v0) & 0xF);
                if (r(v1) != r(a0))
                {
                    r.s32(v0, 2);
                    return finish(r(v1) == r(v0) ? r.u32(s0) & 0xFF : 255);
                }
            }

            // --- the ball owner's side (591E4C): when the nearest opponent is no closer than the owner, the owner
            // may take the ball (9909D0 / 990590); then the priority is the answer.
            r.s32(v0, 0x590000);
            r.u64(v0, g.read<uint8_t>(0x591E4C));
            if (r(v0))
            {
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 255);
                if (r(v1) == r(v0)) r.s32(a0, 1);
                else
                {
                    r.s32(v0, 23);
                    divide23(r.u32(v1));
                    r.u64(a0, c->hi);
                }
                r.s32(v1, r.u32(a0) << 3);
                r.s32(v0, 0x590000);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(a2, 0xCB0000);
                r.s32(a0, r.u32(v1) << 6);
                r.s32(v0, r.u32(v0) + uint32_t(-6736));
                r.s32(s2, r.u32(v0) + r.u32(a0)); // the owner
                r.s32(v1, 0x10000);
                r.u64(a1, g.read<uint8_t>(r.u32(s2) + 0x13));
                r.s32(a2, r.u32(a2) + 0x56BC);
                r.s32(a0, g.read<uint32_t>(r.u32(s2) + 0x110)); // owner's ball distance
                r.s32(v0, 255);
                r.u64(a3, r(a1) ^ 1); // the other team
                r.s32(a1, r.u32(a0) + r.u32(v1)); // owner's distance plus 0x10000
                r.s32(v1, r.u32(a3) << 2);
                r.s32(v1, r.u32(v1) + r.u32(a3));
                r.s32(v1, r.u32(v1) << 1);
                r.s32(v1, r.u32(v1) + r.u32(a3));
                r.s32(v1, r.u32(a2) + r.u32(v1));
                r.u64(v1, g.read<uint8_t>(r.u32(v1))); // the other team's nearest player id (11 bytes per team)
                if (r(v1) == r(v0)) r.s32(a0, 1);
                else
                {
                    r.s32(v0, 23);
                    divide23(r.u32(v1));
                    r.u64(a0, c->hi);
                }
                r.s32(v1, r.u32(a0) << 3);
                r.s32(v0, 0x590000);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v0, r.u32(v0) + uint32_t(-6464));
                r.s32(v1, r.u32(v1) << 6);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.s32(v0, g.read<uint32_t>(r.u32(v0))); // that player's ball distance
                r.u64(at, r(v0) < r(a1));
                if (!r(at))
                {
                    // The opponent is not clearly closer: ask whether the owner is free (9909D0, mask 0x100000).
                    r.u64(a0, r(s2));
                    r.s32(a1, 0x100000);
                    PES6_CALL(0x9909D0, 0x9921BC);
                    r.u64(v0, r(v0) & 0xFF);
                    if (r(v0))
                    {
                        r.u64(v0, 0);
                        PES6_BACK(0x9921D0, 0x99218C);
                    }
                    else
                    {
                        // else the 990590 test (owner, facing, 0x3000, 0x240000, 1)
                        r.u64(a1, g.read<uint16_t>(r.u32(s2) + 0x26));
                        r.u64(a0, r(s2));
                        r.s32(a2, 12288);
                        r.s32(a3, 0x240000);
                        r.s32(t0, 1);
                        PES6_CALL(0x990590, 0x9921E4);
                        r.u64(v0, r(v0) & 0xFF);
                        if (r(v0))
                        {
                            PES6_BACK(0x9921F0, 0x9921D0);
                            r.u64(v0, 0);
                            PES6_BACK(0x9921D0, 0x99218C);
                        }
                        else
                        {
                            r.u64(v0, 1);
                            PES6_BACK(0x9921F8, 0x99218C);
                        }
                    }
                }
                else
                    r.u64(v0, 0);
                // 99218C: a non-zero answer returns the priority
                if (r(v0))
                    return finish(r.u32(s0) & 0xFF);
            }

            // --- ask 9924B0 whether the owner's side must hold (result 2): then flag it and answer 0
            PES6_CALL(0x9924B0, 0x99219C);
            r.u64(v1, r(v0) & 0xFF);
            r.s32(v0, 2);
            if (r(v1) == r(v0))
            {
                r.s32(v0, 1);
                g.write<uint8_t>(r.u32(s1), uint8_t(r(v0)));
                PES6_BACK(0x992200, 0x9921B4);
            }
            return finish(0);
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addM10Rewrites()
    {
        auto overlay = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "m10", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        overlay("Pes6Actor_StartTurnToHeading", 0xAB5840, startTurnToHeading, 1u << v0);
        // excluded 14/12: the match with a human player diverges with it at vb4.550 (REWRITE.md §47)
        // overlay("Pes6Ai_DispatchCarrierRequests", 0xC05170, dispatchCarrierRequests, 1u << v0);
        overlay("Pes6Player_BuildSlideTackleTarget", 0xAE5920, buildSlideTackleTarget, 1u << v0);
        overlay("Pes6Ai_ResolveBallRequest", 0x991F40, resolveBallRequest, 1u << v0);
        overlay("Pes6Ai_UpdateStrategyInput", 0x9850D0, updateStrategyInput, 1u << v0);
        overlay("Pes6Ai_TryStartBallRun", 0xB0B280, tryStartBallRun, 1u << v0);
    }
}
