// Match and actor jobs in the gaps between game_frame, game_actions and game_hud.
// See FRAME_MAP §3. Calls and backward edges may hand a live EE frame back to
// the scheduler. Only a normal exit pops it.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <algorithm>
#include <bit>
#include <cstddef>

namespace pes6::rewrite
{
    namespace
    {
        enum { at = 1, v0, v1, a0, a1, a2, a3, s0 = 16, s1, s2, s3, gp = 28, sp, ra = 31 };

        struct Frame
        {
            Guest &g;
            int saved = 0; // contiguous 128-bit saves from s0, then an eight-byte ra
            uint32_t tail = 0; // optional local storage above ra
            void word(int r, uint32_t value) const { SET_GPR_S32(g.ctx(), r, int32_t(value)); }
            void move(int r, uint64_t value) const { SET_GPR_U64(g.ctx(), r, value); }

            bool enter() const
            {
                const uint32_t size = 16 * (saved + 1) + tail;
                const uint32_t base = g.sp() - size;
                if ((base & 15) || !Guest::isPlainRam(base, size))
                    return false;
                word(sp, base);
                g.write64(base + 16 * saved, g.reg64(ra));
                for (int i = 0; i < saved; ++i)
                    g.write128(base + 16 * i, g.reg128(s0 + i));
                return true;
            }

            Result finish(uint32_t jr) const
            {
                const uint32_t base = g.sp();
                move(ra, g.read<uint64_t>(base + 16 * saved));
                for (int i = 0; i < saved; ++i)
                    SET_GPR_VEC(g.ctx(), (s0 + i), g.read<__m128i>(base + 16 * i));
                word(sp, base + 16 * (saved + 1) + tail);
                g.ctx()->branch_pc = jr;
                g.ctx()->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }

            // Both HUD callback tables use jalr v0.
            bool callback(uint32_t site) const
            {
                const auto target = g.reg(v0);
                g.flush();
                SET_GPR_U32(g.ctx(), ra, site + 8);
                g.ctx()->pc = target;
                return g.rt()->dispatchGuestBranch(g.rdram(), g.ctx(), target, site, site + 8,
                                                    PS2Runtime::GuestBranchKind::IndirectCall, "JALR");
            }
        };

#define PES6_CALL(target, site) do { if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(label) do { if (g.backEdge(label)) return Result::Resumed; } while (0)

        // 1F8860. Run the live stage of the match scene. Loading, disc access,
        // teardown and unrecognised jump targets stay entirely in the original.
        [[maybe_unused]] Result matchScene(Guest &g)
        {
            const uint32_t stage = g.reg(gp) - 23016;
            constexpr uint32_t cases = 0x3D2C10, live = 0x1F8A0C;
            if (!Guest::isPlainRam(stage, 4) || g.read<uint32_t>(stage) != 8 ||
                g.read<uint32_t>(cases + 8 * 4) != live)
                return Result::Declined;
            Frame f{g, 1};
            if (!f.enter()) return Result::Declined;
            f.word(at, 1);
            f.word(v1, cases);
            if (g.read<uint8_t>(0x591DD5))
            {
                f.word(a0, 1);
                f.word(a1, 0);
                f.word(v0, g.read<uint32_t>(stage) + 1);
                g.write(stage, g.reg(v0));
                PES6_CALL(0x9E1D30, 0x1F8A94);
            }
            else
            {
                f.word(v0, 0);
                PES6_CALL(0xC997A0, 0x1F8A1C);
                PES6_CALL(0x271E40, 0x1F8A24); // scene frame, including the match ticks
                PES6_CALL(0xBCBFA0, 0x1F8A2C);
                PES6_CALL(0x9B6810, 0x1F8A34);
                f.word(v0, g.read<int8_t>(0x591DB5));
                if (!g.reg64(v0))
                {
                    PES6_CALL(0x204D90, 0x1F8A4C);
                    f.word(v1, 1);
                    f.word(v0, g.read<uint8_t>(0x591BCE));
                    if (g.reg(v0) == 1) // fast game speed
                        PES6_CALL(0x204D90, 0x1F8A68);
                }
                PES6_CALL(0xC74810, 0x1F8A70);
                PES6_CALL(0xC74A20, 0x1F8A78);
            }
            f.word(a0, g.read<uint32_t>(stage));
            PES6_CALL(0xC99790, 0x1F8D74);
            return f.finish(0x1F8D84);
        }

        // 271BA0. Advance the clock or replay, prepare the pads and run one
        // level-zero match state. States 0..3 run only on the first sub-tick.
        Result matchTick(Guest &g)
        {
            Frame f{g, 1};
            if (!f.enter()) return Result::Declined;
            constexpr uint32_t subTick = 0x591DD9, tick = 0x591DC4;
            f.word(a0, 0);
            f.word(s0, 0);
            PES6_CALL(0x9E1C90, 0x271BB0);
            const auto initial = g.reg(v0) & 255;
            f.word(a0, initial);
            f.word(v1, 1);
            if (initial < 4)
            {
                f.word(v1, g.read<uint8_t>(subTick));
                if (g.reg(v1)) return f.finish(0x271DA0);
            }
            PES6_CALL(0x2DCA30, 0x271C00);
            if (g.reg64(v0))
            {
                PES6_CALL(0x8502B0, 0x271CDC);
                PES6_BACK(0x271C24);
            }
            else
                g.write(tick, g.read<uint32_t>(tick) + 1);

            f.word(v1, 1);
            f.word(v0, g.read<uint8_t>(0x591F12));
            if (g.reg(v0) == 1)
            {
                f.word(v0, g.read<int8_t>(0x591DB5));
                if (!g.reg(v0))
                {
                    PES6_CALL(0x9B45F0, 0x271C48);
                    f.word(v0, g.reg(v0) & 255);
                    if (!g.reg(v0))
                    {
                        PES6_CALL(0xBC8D30, 0x271C5C);
                        if (!g.reg64(v0)) PES6_CALL(0x270C50, 0x271C6C);
                    }
                }
            }

            PES6_CALL(0x9B45F0, 0x271C74);
            f.word(v0, g.reg(v0) & 255);
            if (!g.reg(v0))
            {
                PES6_CALL(0x9A3210, 0x271C88); // advance input history
                f.word(s0, 1);
            }
            PES6_CALL(0x99EDE0, 0x271C94); // quantize virtual sticks
            PES6_CALL(0x9B3F60, 0x271C9C);
            if (!g.reg64(v0))
            {
                PES6_CALL(0xBC8CF0, 0x271CEC);
                if (!g.reg64(v0))
                {
                    f.word(a0, 0);
                    PES6_CALL(0x9E1C90, 0x271CFC); // state may have changed
                    const uint32_t state = g.reg(v0) & 255;
                    f.word(v1, state);
                    f.word(v0, state >= 2 && state <= 4 ? state : 1);
                    switch (state)
                    {
                    case 0: PES6_CALL(0x2719F0, 0x271D48); break;
                    case 1: PES6_CALL(0x271720, 0x271D58); break;
                    case 2: PES6_CALL(0x271480, 0x271D68); break;
                    case 3: PES6_CALL(0x2712A0, 0x271D78); break;
                    case 4: PES6_CALL(0x271080, 0x271D88); break;
                    }
                }
                PES6_BACK(0x271CAC);
            }
            if (g.reg64(s0)) PES6_CALL(0x9A3110, 0x271CB4); // rewind only when advanced
            PES6_CALL(0x9A3020, 0x271CBC);
            f.word(v1, 0x590000);
            f.word(a0, g.read<uint8_t>(subTick) + 1);
            g.write<uint8_t>(subTick, g.reg(a0));
            return f.finish(0x271DA0);
        }

        // 9E1DC0. Open play updates cursors, players and ball before the
        // staggered work (tick modulo four), pending events and referee.
        Result openPlay(Guest &g)
        {
            Frame f{g};
            if (!f.enter()) return Result::Declined;
            f.word(a0, 3);
            PES6_CALL(0x2727C0, 0x9E1DC8);
            PES6_CALL(0x999150, 0x9E1DD0);
            PES6_CALL(0xAD0A20, 0x9E1DD8);
            PES6_CALL(0x286A60, 0x9E1DE0);
            const auto phase = g.read<uint32_t>(0x591DC8);
            f.word(v1, 3);
            f.word(v0, phase == 3 ? 0x590000 : phase == 2 ? 2 : 1);
            f.word(a0, phase);
            switch (phase)
            {
            case 0: PES6_CALL(0x922FB0, 0x9E1E24); break;
            case 1: f.word(a0, 0); PES6_CALL(0xB25D90, 0x9E1E34); break;
            case 2: f.word(a0, 1); PES6_CALL(0xB25D90, 0x9E1E44); break;
            case 3: f.word(a0, 15); PES6_CALL(0x2562B0, 0x9E1E54); break;
            }
            f.word(v1, 5);
            f.word(v0, g.read<uint8_t>(0x591C09));
            if (g.reg(v0) == 5) PES6_CALL(0xB27920, 0x9E1E70);
            PES6_CALL(0x273E70, 0x9E1E78);
            PES6_CALL(0x9B6B90, 0x9E1E80);
            f.word(a0, 4);
            f.word(v1, g.read<uint8_t>(0x5926FF));
            if (g.reg(v1) == 4)
            {
                PES6_CALL(0xBF0580, 0x9E1EA4);
                PES6_BACK(0x9E1E9C);
            }
            return f.finish(0x9E1EB4);
        }

        // 9B6B90. Expiry has priority over foul, offside and the ball leaving
        // play. Only expiry reaches the positive return without a backward edge.
        Result arbitratePlay(Guest &g)
        {
            Frame f{g, 1};
            if (!f.enter()) return Result::Declined;
            f.word(s0, 1);
            PES6_CALL(0xBC54E0, 0x9B6B9C);
            if (!g.reg64(v0))
            {
                PES6_CALL(0xB985A0, 0x9B6BB4);
                if (!g.reg64(v0))
                {
                    PES6_CALL(0xBC2630, 0x9B6BC4);
                    if (!g.reg64(v0))
                    {
                        PES6_CALL(0x9B2870, 0x9B6BD4);
                        f.word(v0, int64_t(g.reg64(v0)) > 0);
                        if (!g.reg(v0)) f.word(s0, 0);
                    }
                }
                PES6_BACK(0x9B6BAC);
            }
            f.move(v0, g.reg64(s0));
            return f.finish(0x9B6BF8);
        }

        // C8ADB0. A live HUD node owns an optional update callback at +0x10.
        Result hudComponent(Guest &g)
        {
            Frame f{g};
            if (!f.enter()) return Result::Declined;
            PES6_CALL(0x1BB370, 0xC8ADB8);
            if (g.reg64(v0))
            {
                f.word(v0, g.read<uint32_t>(g.reg(v0) + 0x10));
                if (g.reg64(v0) && !f.callback(0xC8ADD4)) return Result::Resumed;
            }
            f.word(v0, 0);
            return f.finish(0xC8ADE4);
        }

        // C90B10. Refresh the radar mode and service five pending requests.
        // Each callback can set bits for handlers further down the table.
        Result radarRequests(Guest &g)
        {
            Frame f{g, 2};
            if (!f.enter()) return Result::Declined;
            constexpr uint32_t flags = 0xCCD8AC, requests = 0xCCD8A0, handlers = 0xCB5110;
            PES6_CALL(0xC8B210, 0xC90B1C);
            const auto prior = g.read<uint8_t>(flags);
            const auto mode = (prior >> 2) & 1;
            if (g.reg64(v0) != uint64_t(mode))
            {
                g.write<uint8_t>(flags, (prior & ~4) | ((g.reg(v0) & 1) << 2));
                g.write(requests, g.read<uint32_t>(requests) | 1u);
            }
            f.word(s0, handlers);
            f.word(s1, 0);
            for (;;)
            {
                const auto bit = g.read<uint32_t>(g.reg(s0)) & 31;
                const uint32_t mask = 1u << bit;
                f.word(a1, 1);
                f.word(a0, mask);
                f.word(v1, g.read<uint32_t>(requests) & mask);
                if (g.reg(v1))
                {
                    f.word(v0, g.read<uint32_t>(g.reg(s0) + 4));
                    if (!f.callback(0xC90B9C)) return Result::Resumed;
                }
                f.word(s1, g.reg(s1) + 1);
                f.word(v1, g.reg64(s1) < 5);
                f.word(s0, g.reg(s0) + 8);
                if (!g.reg(v1)) break;
                PES6_BACK(0xC90B78);
            }
            f.word(v1, 0xCD0000);
            g.write<uint32_t>(requests, 0);
            return f.finish(0xC90BCC);
        }

        // 27AA10. Update match actors when the world is active. Playback and
        // live motion use different triples of parameters for the final update.
        Result updateActors(Guest &g)
        {
            Frame f{g};
            if (!f.enter()) return Result::Declined;
            PES6_CALL(0x17E140, 0x27AA18);
            if (g.reg64(v0))
            {
                PES6_CALL(0x27CF50, 0x27AA28);
                PES6_CALL(0x27AB50, 0x27AA30);
                PES6_CALL(0x270570, 0x27AA38);
                const bool playback = g.reg64(v0) != 0;
                g.write(0x397C28, playback ? 2.0f : 1.6f);
                g.write(0x397C2C, playback ? 3.0f : 2.4f);
                const float last = playback ? 10.0f : 4.0f;
                g.write(0x397C30, last);
                f.word(v1, std::bit_cast<uint32_t>(last));
                f.word(v0, g.read<uint32_t>(g.reg(gp) - 32252));
                f.word(a0, g.read<uint32_t>(g.reg(v0)));
                PES6_CALL(0x1A6B00, 0x27AA9C);
            }
            return f.finish(0x27AAA8);
        }

        // 9CD440. Dispatch keeper actions by class and age the cooldown
        // after the handler has run, including for an unrecognised class.
        Result keeperAction(Guest &g)
        {
            Frame f{g, 1};
            if (!f.enter()) return Result::Declined;
            f.move(s0, g.reg64(a0));
            const uint32_t action = g.read<uint8_t>(g.reg(s0) + offsetof(game::MatchPlayer, actionClass));
            f.word(v1, action);
            f.word(a1, action);
            switch (action)
            {
            case 129: PES6_CALL(0x9C6BC0, 0x9CD56C); break;
            case 163: PES6_CALL(0xC1B370, 0x9CD57C); break;
            case 130: PES6_CALL(0xC1E010, 0x9CD58C); break; // hold position
            case 157: PES6_CALL(0xC1B9B0, 0x9CD59C); break; // ready
            case 131: PES6_CALL(0x9CCAE0, 0x9CD5AC); break;
            case 132: PES6_CALL(0x9CB6B0, 0x9CD5BC); break;
            case 158: PES6_CALL(0x9CC0B0, 0x9CD5CC); break;
            case 135: PES6_CALL(0x9D34E0, 0x9CD5DC); break;
            case 136: PES6_CALL(0x9C9E40, 0x9CD5EC); break;
            case 137: PES6_CALL(0x9CE220, 0x9CD5FC); break;
            case 140: case 144: case 173: PES6_CALL(0x9D6500, 0x9CD60C); break;
            case 138: PES6_CALL(0x9D2EE0, 0x9CD61C); break;
            case 143: PES6_CALL(0x9D5F20, 0x9CD62C); break;
            case 145: PES6_CALL(0xC53770, 0x9CD63C); break;
            case 146: PES6_CALL(0x9C80D0, 0x9CD64C); break;
            case 148: PES6_CALL(0x9C8970, 0x9CD65C); break;
            case 149: PES6_CALL(0x9C57A0, 0x9CD66C); break;
            case 150: PES6_CALL(0x9CAD90, 0x9CD67C); break;
            case 151: PES6_CALL(0x9C6A80, 0x9CD68C); break;
            case 147: PES6_CALL(0x9D5560, 0x9CD69C); break;
            case 153: PES6_CALL(0xC1B320, 0x9CD6AC); break;
            default: f.word(a1, 129); break; // last comparison
            }
            const auto cooldown = g.reg(s0) + 0x4E;
            const auto left = g.read<uint8_t>(cooldown);
            f.word(v1, left ? left - 1 : 0);
            if (left)
            {
                g.write<uint8_t>(cooldown, left - 1);
                PES6_BACK(0x9CD6C0);
            }
            return f.finish(0x9CD6D4);
        }

        // 270530. Copy a player's position quadword, or resolve the recorded
        // position by slot during replay. LQ and SQ align both addresses down.
        Result playerPosition(Guest &g)
        {
            Frame f{g};
            const auto from = (g.reg(a0) + 0xE0) & ~15u, to = g.reg(a1) & ~15u;
            if (!Guest::isPlainRam(from, 16) || !Guest::isPlainRam(to, 16) || !f.enter())
                return Result::Declined;
            f.word(v1, g.read<uint8_t>(g.reg(gp) - 22244));
            if (g.reg(v1))
            {
                f.word(a0, g.read<uint8_t>(g.reg(a0)));
                PES6_CALL(0x9B3FE0, 0x270554);
                PES6_BACK(0x27054C);
            }
            else
            {
                SET_GPR_VEC(g.ctx(), v1, g.read<__m128i>(from));
                g.write128(to, g.reg128(v1));
            }
            return f.finish(0x270564);
        }

        // C85480. Each of eight HUD records drives two element IDs (102+i,
        // 94+i). The lower group keeps its previous colour during replays.
        Result updateIndicators(Guest &g)
        {
            Frame f{g, 4, 16};
            if (!f.enter()) return Result::Declined;
            f.word(s3, 0);
            f.word(s1, 0xCCC200);
            const auto colour = [&](uint32_t index) {
                f.word(v0, 0xCA8810);
                f.word(v1, g.read<uint32_t>(index) * 4);
                f.move(a0, g.reg64(s2));
                f.word(a1, g.reg(v0) + g.reg(v1));
            };
            const auto visible = [&](uint32_t offset) {
                const auto p = g.reg(s1);
                f.word(v0, g.read<uint32_t>(p + 296) != 0 && g.read<uint32_t>(p + offset) != 0);
                f.move(a0, g.reg64(s2));
                f.move(a1, g.reg64(v0));
            };
            for (;;)
            {
                const auto record = g.reg(s1);
                f.word(s2, 102 + g.reg(s3));
                f.word(a1, record + 16);
                f.move(a0, g.reg64(s2));
                f.word(s0, record + 160);
                PES6_CALL(0xC89690, 0xC854B0);
                f.move(a0, g.reg64(s2));
                f.word(a1, g.reg(s0) + 56);
                PES6_CALL(0xC89590, 0xC854BC);
                colour(record + 240);
                PES6_CALL(0xC89490, 0xC854D8);
                f.word(a1, g.read<uint32_t>(record + 232));
                f.word(v0, g.read<uint32_t>(record + 236));
                if (g.reg(a1) != g.reg(v0))
                {
                    f.move(a0, g.reg64(s2));
                    PES6_CALL(0xC89780, 0xC854F0);
                    f.word(v0, g.read<uint32_t>(record + 232));
                    g.write(record + 236, g.reg(v0));
                }
                f.move(a0, g.reg64(s2));
                f.word(a1, g.reg(s0) + 8);
                PES6_CALL(0xC89550, 0xC85504);
                visible(268);
                PES6_CALL(0xC897C0, 0xC85524);

                g.ctx()->f[1] = g.read<float>(record + 96);
                g.ctx()->f[0] = g.read<float>(record + 100);
                f.word(s2, 94 + g.reg(s3));
                f.move(a0, g.reg64(s2));
                f.word(a1, g.sp() + 80);
                g.write(g.sp() + 80, g.ctx()->f[1]);
                g.write(g.sp() + 84, g.ctx()->f[0]);
                g.write64(g.sp() + 88, 0);
                f.word(s0, record + 36);
                PES6_CALL(0xC89690, 0xC85550);
                PES6_CALL(0x2DCA30, 0xC85558);
                if (!g.reg64(v0))
                {
                    colour(record + 60);
                    PES6_CALL(0xC89490, 0xC8557C);
                }
                f.word(a1, g.read<uint8_t>(record + 32));
                f.move(a0, g.reg64(s2));
                PES6_CALL(0xC89450, 0xC8558C);
                f.move(a0, g.reg64(s2));
                f.word(a1, g.reg(s0) + 8);
                PES6_CALL(0xC89510, 0xC85598);
                visible(112);
                PES6_CALL(0xC897C0, 0xC855B8);
                f.word(s3, g.reg(s3) + 1);
                f.word(v1, g.reg(s3) < 8);
                f.word(s1, record + 320);
                if (!g.reg(v1)) break;
                PES6_BACK(0xC854A4);
            }
            return f.finish(0xC855E4);
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addMatchStepRewrites()
    {
        auto step = [](const char *name, const char *group, uint32_t pc, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{name, group, pc, fn, false, 400000, 50000, 8192, returns, {}};
            r.image = pc >= 0x930000 ? "game" : nullptr;
            r.wholeRam = true;
            add(r);
        };
        // e01: no full returns on the human pad, 6 on the CPU pad.
        // step("Pes6Match_RunLiveScene", "matchstep", 0x1F8860, matchScene);
        step("Pes6Match_Tick", "matchstep", 0x271BA0, matchTick);
        step("Pes6Match_UpdateOpenPlay", "liveplay", 0x9E1DC0, openPlay);
        step("Pes6Referee_Arbitrate", "liveplay", 0x9B6B90, arbitratePlay, 1u << v0);
        step("Pes6Hud_UpdateComponent", "hudstep", 0xC8ADB0, hudComponent, 1u << v0);
        step("Pes6Hud_ServiceRadarRequests", "hudstep", 0xC90B10, radarRequests);
        step("Pes6Anim_UpdateMatchActorsTask", "actorstep", 0x27AA10, updateActors);
        step("Pes6Player_GetMatchPosition", "matchpos", 0x270530, playerPosition);
        step("Pes6Hud_UpdateIndicators", "indicators", 0xC85480, updateIndicators);
        step("Pes6Keeper_DispatchAction", "keeperclass", 0x9CD440, keeperAction);
    }
}
