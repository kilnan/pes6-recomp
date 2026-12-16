// Per-player calculations reached from more than one action class.
// Preserve full saved registers and the low-word arithmetic of task inputs.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdlib>

namespace pes6::rewrite
{
    namespace
    {
        enum { at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7,
               s0, s1, s2, s3, s4, s5, s6, s7, t8, t9, gp = 28, sp, fp, ra };
        using game::MatchPlayer;

        struct State
        {
            Guest &g;
            void word(int r, uint32_t n) const { SET_GPR_S32(g.ctx(), r, int32_t(n)); }
            void move(int r, uint64_t n) const { SET_GPR_U64(g.ctx(), r, n); }
            void copy(int r, int from) const { move(r, g.reg64(from)); }
            bool condition(bool yes) const
            {
                auto &flags = g.ctx()->fcr31;
                flags = yes ? flags | 0x800000u : flags & ~0x800000u;
                return yes;
            }
            void product(int32_t x, int32_t y) const
            {
                const int64_t n = int64_t(x) * y;
                g.ctx()->lo = int32_t(n);
                g.ctx()->hi = int32_t(n >> 32);
            }

            // Stack layout, low to high: local bytes, s0..s7, optional fp, ra.
            int saved = 0;
            uint32_t locals = 0;
            uint32_t tail = 0; // local vector buffers above ra
            uint32_t size() const { return locals + 16 * (saved + 1); }
            bool enter() const
            {
                const auto base = g.sp() - size() - tail;
                if ((base & 15) || !Guest::isPlainRam(base, size() + tail)) return false;
                word(sp, base);
                g.write64(base + size() - 16, g.reg64(ra));
                for (int i = 0; i < saved; ++i)
                    g.write128(base + locals + 16 * i, g.reg128(i == 8 ? fp : s0 + i));
                return true;
            }
            Result finish(uint32_t jr) const
            {
                const auto base = g.sp();
                move(ra, g.read<uint64_t>(base + size() - 16));
                for (int i = 0; i < saved; ++i)
                    SET_GPR_VEC(g.ctx(), (i == 8 ? fp : s0 + i), g.read<__m128i>(base + locals + 16 * i));
                word(sp, base + size() + tail);
                return leaf(jr);
            }
            Result leaf(uint32_t jr) const
            {
                g.ctx()->branch_pc = jr;
                g.ctx()->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

#define PES6_CALL(target, site) do { if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(label) do { if (g.backEdge(label)) return Result::Resumed; } while (0)

        // 288670. Normalize the part of a player rating above a threshold to
        // a percentage of the remaining range. Keep the EE divide-by-zero result.
        Result ratingAbove(Guest &g)
        {
            State r{g};
            const bool above = g.reg64(a1) < g.reg64(a0);
            r.word(at, above);
            if (!above)
                r.word(v0, 0);
            else
            {
                const auto excess = g.reg(a0) - g.reg(a1);
                const auto span = 100u - g.reg(a1);
                const auto scaled = 100u * excess;
                r.word(a0, 5u * excess);
                r.word(v1, scaled);
                g.ctx()->lo = span ? int32_t(scaled / span) : -1;
                g.ctx()->hi = int32_t(span ? scaled % span : scaled);
                r.move(v0, g.ctx()->lo);
            }
            return r.leaf(0x2886A8);
        }

        // 2AE670. Convert a duration in animation frames to ticks using the
        // motion bank step. The unit-step path preserves the input high word.
        Result framesToTicks(Guest &g)
        {
            State r{g};
            auto *f = g.ctx()->f;
            r.word(v1, g.read<uint32_t>(g.reg(gp) - 32420));
            f[0] = 1.0f;
            f[2] = g.read<float>(g.reg(v1));
            if (!r.condition(FPU_C_EQ_S(f[0], f[2])))
            {
                const float halfStep = g.fdiv(f[2], 2.0f);
                f[1] = ps2::fromInt(int32_t(g.reg(a0)));
                const auto ticks = ps2::truncToInt(g.fdiv(ps2::add(f[1], halfStep), f[2]));
                f[0] = std::bit_cast<float>(ticks);
                r.word(a0, ticks);
            }
            r.copy(v0, a0);
            return r.leaf(0x2AE6B4);
        }

        // A99360. Apply the per-tick change to squad energy (+D8) and the
        // tick accumulator (+DC). Only the stored reserve is floored at zero.
        Result updateEnergy(Guest &g)
        {
            State r{g, 3};
            if (!r.enter()) return Result::Declined;
            r.copy(s2, a0);
            r.copy(s1, a1);
            r.word(a0, 1);
            PES6_CALL(0x9E1C90, 0xA9937C);
            const auto player = g.reg(s2);
            r.word(a0, g.reg(v0) & 255);
            r.word(v1, 1);
            if (g.reg(a0) != 1) return r.finish(0xA9956C); // open play only
            r.word(v1, g.read<uint32_t>(player + offsetof(MatchPlayer, speed)));
            if (!g.reg(v1)) return r.finish(0xA9956C);
            r.word(v1, g.read<uint8_t>(player + offsetof(MatchPlayer, id)));
            if (!g.reg(v1)) return r.finish(0xA9956C);

            auto *f = g.ctx()->f;
            if (int32_t(g.reg(s1)) < 0)
            {
                // Conditions at 5A24A0/A4 add up to ten percent to the loss.
                // The two fixed-point divides also leave HI/LO at checkpoints.
                PES6_CALL(0x2955F0, 0xA994B4);
                r.word(v0, 0x41E00000);
                f[1] = 28.0f;
                const auto offset = ps2::truncToInt(ps2::sub(f[0], f[1]));
                f[0] = std::bit_cast<float>(offset);
                r.word(s0, offset);
                PES6_CALL(0x2955A0, 0xA994D4);
                const int second = int(g.reg(v0) & 255) - 60;
                r.product(0x66666667, second);
                r.word(a0, second < 0);
                const int32_t penalty = int32_t(g.reg(s0) + second / 10);
                r.word(v1, std::max(penalty, 0));
                if (penalty < 0) PES6_BACK(0xA99510);
                r.word(at, penalty < 11);
                const auto weighted = int32_t(g.reg(s1) * (100u + std::clamp(penalty, 0, 10)));
                r.product(0x51EB851F, weighted);
                r.word(a0, weighted < 0);
                r.word(v1, int32_t(g.ctx()->hi) >> 5);
                r.word(s1, weighted / 100);
                PES6_BACK(0xA993B4);
            }

            constexpr uint32_t energy = 0x592980 + 0xD8;
            const auto team = g.read<uint8_t>(player + offsetof(MatchPlayer, team));
            const auto slot = g.read<uint8_t>(player + offsetof(MatchPlayer, slot));
            const auto sideBase = energy + team * 32u * 0x348;
            const auto reserve = sideBase + slot * 0x348u;
            const auto bank = g.read<uint32_t>(g.reg(gp) - 32420);
            f[1] = ps2::fromInt(int32_t(g.reg(s1)));
            const auto change = ps2::truncToInt(ps2::mul(f[1], g.read<float>(bank)));
            f[0] = std::bit_cast<float>(change);
            const auto balance = g.read<uint32_t>(reserve) + change;
            g.write(reserve, balance);
            r.word(a0, change);
            r.word(a1, reserve);
            r.word(a2, sideBase);
            r.word(a3, team * 105);
            r.word(v1, balance);
            if (int32_t(balance) < 0)
            {
                g.write<uint32_t>(reserve, 0);
                PES6_BACK(0xA99464);
            }
            const auto accumulated = g.read<uint32_t>(reserve + 4) + change;
            g.write(reserve + 4, accumulated);
            r.word(a1, reserve + 4);
            r.word(a2, energy + 4);
            r.word(v1, accumulated);
            return r.finish(0xA9956C);
        }

        // 209830. Refresh the actor's descriptor, blend into its current clip,
        // advance by the motion step, then wrap looping clips or hold the end.
        Result advanceClip(Guest &g)
        {
            State r{g, 1};
            if (!r.enter()) return Result::Declined;
            r.copy(s0, a0);
            const auto actor = g.reg(s0);
            auto *f = g.ctx()->f;
            r.word(a0, g.read<uint16_t>(actor + 0x30));
            PES6_CALL(0x208310, 0x209840);
            r.word(v1, g.read<uint32_t>(actor + 4));
            if (g.reg64(v1) != g.reg64(v0)) g.write(actor + 4, g.reg(v0));
            f[1] = g.read<float>(actor + 0x28);
            f[0] = 0;
            if (r.condition(FPU_C_EQ_S(f[1], f[0]))) return r.finish(0x2099F0);

            const auto blendTicks = g.read<uint8_t>(actor + 0x4C);
            r.word(a1, blendTicks);
            if (blendTicks)
            {
                r.word(v1, 0x3F800000);
                f[2] = g.fdiv(1.0f, ps2::fromInt(blendTicks));
                f[0] = 1.0f;
                f[1] = ps2::add(g.read<float>(actor + 0x48), f[2]);
                g.write(actor + 0x48, f[1]);
                if (r.condition(FPU_C_OLT_S(f[1], f[0])))
                {
                    r.word(v1, g.read<uint8_t>(actor + 0x4D));
                    if (!g.reg(v1)) return r.finish(0x2099F0);
                }
                else
                {
                    r.copy(a0, s0);
                    PES6_CALL(0x207360, 0x2098F4);
                }
            }

            g.write<uint8_t>(actor + 0x51, 0);
            g.write<uint16_t>(actor + 0x34, g.read<uint16_t>(actor + 0x34) + 1);
            const auto next = ps2::add(g.read<float>(actor + 0x38), g.read<float>(actor + 0x28));
            g.write(actor + 0x38, next);
            const auto index = 4u * g.read<uint16_t>(actor + 0x30);
            const auto bankSlot = g.read<uint32_t>(g.reg(gp) - 32420) + index;
            f[2] = ps2::fromInt(g.read<int32_t>(bankSlot + 0x2FD8));
            if (r.condition(FPU_C_OLE_S(f[2], ps2::add(0.001f, next))))
            {
                const bool loop = g.read<uint8_t>(g.read<uint32_t>(actor + 4)) & 1;
                float end = f[2];
                if (loop)
                {
                    end = ps2::sub(next, f[2]);
                    if (r.condition(FPU_C_OLT_S(end, 0.0f))) end = 0;
                }
                g.write(actor + 0x38, end);
                g.write<uint16_t>(actor + 0x34, 0x7FFF);
            }

            // Reset an invalid frame even if the previous update just wrapped.
            r.word(a0, index);
            r.word(v1, bankSlot);
            f[1] = g.read<float>(actor + 0x38);
            f[0] = f[2];
            if (r.condition(FPU_C_OLE_S(f[1], f[0])))
            {
                f[0] = 0;
                if (!r.condition(FPU_C_OLT_S(f[1], f[0]))) return r.finish(0x2099F0);
            }
            g.write<uint16_t>(actor + 0x34, 0);
            g.write<float>(actor + 0x38, 0);
            PES6_BACK(0x2099D4);
            return r.finish(0x2099F0);
        }

        // A14EC0. Publish the cached meeting point, then decide whether the
        // caller can reuse it. Stale rows also publish a step for the new search.
        Result cachedIntercept(Guest &g)
        {
            State r{g, 3};
            if (!r.enter()) return Result::Declined;
            r.copy(s2, a0);
            r.copy(s1, a1);
            const auto player = g.reg(s2);
            const auto id = g.read<uint8_t>(player);
            const auto ball = g.read<uint32_t>(g.reg(gp) - 32252);
            if (!id)
            {
                r.word(v1, ball);
                r.word(a0, 255);
                r.word(v0, 0);
                g.write<uint8_t>(ball + 0x68, 255);
                return r.finish(0xA15248);
            }

            const bool self = g.reg64(s2) == g.reg64(s1);
            const bool owner = id == g.read<uint8_t>(0x591E4C);
            r.word(a0, id);
            r.word(v0, 0x590000);
            if (self && !owner) r.word(at, g.read<uint32_t>(player + 0x114) < 768);
            const bool near = self && (owner || g.reg(at));
            r.word(s0, g.read<uint8_t>(!self ? 0x5926E6 : near ? 0x5926DF : 0x5926E2));
            if (self) PES6_BACK(0xA14EF4);
            PES6_CALL(0xAFBAB0, 0xA14EF4);

            // Eleven cache rows per side, 36 bytes each. +4/+16 are the
            // two XYZ triples, +28/+30 the steps and +32 the capture tick.
            const auto team = g.read<uint8_t>(player + offsetof(MatchPlayer, team));
            const uint32_t teamOffset = 396u * team;
            const uint32_t slot = 36u * (id - (g.reg(v0) & 255u));
            const uint32_t row = 0x591F44 + teamOffset + slot;
            const auto delta = g.read<uint32_t>(0x591DC4) - g.read<uint32_t>(row + 32);
            const int32_t age = int32_t(int32_t(delta) < 0 ? 0u - delta : delta);
            const auto point = row + (self ? 4 : 16);
            r.word(v0, slot);
            r.word(v1, age);
            r.word(a0, ball);
            r.word(a1, point + 8);
            r.word(a2, teamOffset);
            r.word(a3, team * 33);
            r.word(t0, team * 33);
            for (unsigned axis = 0; axis < 12; axis += 4)
            {
                g.ctx()->f[0] = g.read<float>(point + axis);
                g.write(ball + 0x1454 + axis, g.ctx()->f[0]);
            }
            if (self) PES6_BACK(0xA14FE0);

            r.word(at, int32_t(g.reg(s0)) < age);
            bool valid = !g.reg(at);
            if (valid)
            {
                r.word(a0, 255);
                r.word(a1, g.read<uint8_t>(row));
                if (g.reg(a1) == 255)
                {
                    valid = false;
                    PES6_BACK(0xA14FEC);
                }
            }
            const auto stepField = valid && self ? 28u : 30u;
            if (!valid)
            {
                r.word(a1, teamOffset);
                r.word(a2, team * 33);
            }
            r.word(a0, 0x591F44 + teamOffset + stepField);
            r.word(v0, g.read<uint16_t>(row + stepField));
            if (valid && self) PES6_BACK(0xA15178);
            r.word(s0, g.reg(v0) - uint32_t(age));

            if (int32_t(g.reg(s0)) <= 0)
            {
                if (valid || owner)
                {
                    r.word(v1, 1);
                    g.write<uint8_t>(ball + 0x68, 1);
                    r.word(v0, valid);
                    return r.finish(0xA15248);
                }
                r.word(v1, id);
                r.word(v0, g.read<uint8_t>(0x591E4C));
                r.word(a0, 224);
                PES6_CALL(0x2AE670, 0xA151E8);
            }
            else
            {
                // Both paths cap the published step below the 224-frame horizon.
                r.word(a0, 224);
                PES6_CALL(0x2AE670, valid ? 0xA151B0 : 0xA15200);
                r.word(at, int64_t(g.reg64(s0)) < int64_t(g.reg64(v0)));
                if (g.reg(at))
                {
                    r.word(v0, ball);
                    g.write<uint8_t>(ball + 0x68, g.reg(s0));
                    PES6_BACK(valid ? 0xA15190 : 0xA15044);
                    r.word(v0, valid);
                    return r.finish(0xA15248);
                }
                r.word(a0, 224);
                PES6_CALL(0x2AE670, valid ? 0xA151D0 : 0xA15220);
            }
            r.word(v1, g.reg(v0) - 1);
            r.word(v0, ball);
            g.write<uint8_t>(ball + 0x68, g.reg(v1));
            PES6_BACK(valid ? 0xA15190 : 0xA15044);
            r.word(v0, valid);
            return r.finish(0xA15248);
        }

        // The 599 standard clip comparisons route to one of these key layouts.
        // Entries describe address selection only. Keys stay in guest memory.
        enum class Keys { Missing, Indexed, Fixed, Linear, Limited, Triplet, Window, Hold };
        struct ContactRule
        {
            Keys kind = Keys::Missing;
            uint32_t base = 0xCA0380;
            uint32_t restart = 0;
            uint8_t last = 0;
        };
        constexpr auto contactRules()
        {
            std::array<ContactRule, 1482> result{};
            struct Span { uint16_t first, last; };
            constexpr Span indexed[] = {
                {4, 8}, {11, 15}, {26, 26}, {37, 37}, {40, 40}, {46, 48}, {53, 58},
                {64, 64}, {66, 66}, {68, 68}, {71, 72}, {74, 74}, {76, 78}, {84, 84},
                {88, 89}, {93, 93}, {98, 102}, {112, 115}, {133, 135}, {137, 137}, {153, 181},
                {201, 204}, {206, 228}, {230, 241}, {243, 253}, {255, 256}, {258, 263}, {267, 268},
                {271, 273}, {275, 275}, {278, 278}, {280, 280}, {284, 284}, {286, 286}, {291, 291},
                {304, 306}, {344, 356}, {360, 362}, {364, 364}, {366, 366}, {368, 368}, {371, 371},
                {373, 376}, {378, 379}, {384, 385}, {394, 399}, {401, 401}, {403, 403}, {405, 405},
                {409, 409}, {412, 418}, {434, 434}, {437, 437}, {439, 439}, {441, 446}, {448, 459},
                {461, 461}, {463, 465}, {475, 477}, {480, 480}, {482, 483}, {485, 486}, {490, 490},
                {492, 497}, {500, 501}, {515, 517}, {543, 550}, {556, 556}, {561, 561}, {563, 563},
                {566, 567}, {572, 578}, {580, 587}, {590, 590}, {597, 597}, {601, 603}, {606, 612},
                {614, 627}, {629, 629}, {635, 635}, {637, 638}, {640, 640}, {642, 642}, {644, 644},
                {651, 652}, {655, 658}, {668, 668}, {683, 691}, {710, 710}, {712, 712}, {722, 722},
                {725, 734}, {738, 738}, {750, 750}, {753, 753}, {756, 757}, {760, 760}, {762, 763},
                {765, 765}, {767, 769}, {773, 788}, {791, 793}, {797, 808}, {810, 818}, {820, 846},
                {850, 856}, {858, 886}, {890, 890}, {893, 895}, {902, 907}, {918, 918}, {921, 921},
                {927, 929}, {933, 943}, {949, 949}, {953, 956}, {958, 977}, {981, 981}, {998, 999},
            };
            for (auto [first, last] : indexed)
                for (auto id = first; id <= last; ++id) result[id].kind = Keys::Indexed;
            struct FixedKey { uint16_t id; uint32_t base; };
            constexpr FixedKey fixed[] = {
                {10, 0xCA2BB8}, {28, 0xCA1B48}, {29, 0xCA0978}, {30, 0xCA0878}, {31, 0xCA1CD8},
                {32, 0xCA1CE8}, {59, 0xCA16E8}, {60, 0xCA0A50}, {61, 0xCA1CA0}, {62, 0xCA1CA8},
                {63, 0xCA09A0}, {65, 0xCA1C90}, {67, 0xCA09A8}, {69, 0xCA1CB0}, {70, 0xCA1CB8},
                {73, 0xCA0B00}, {75, 0xCA1CC8}, {79, 0xCA0B08}, {81, 0xCA1CD0}, {82, 0xCA1CF0},
                {85, 0xCA0980}, {86, 0xCA0988}, {87, 0xCA0990}, {90, 0xCA0880}, {91, 0xCA08A0},
                {92, 0xCA08A8}, {94, 0xCA0888}, {95, 0xCA0890}, {96, 0xCA0898}, {311, 0xCA3D78},
                {372, 0xCA1A48}, {382, 0xCA0388}, {460, 0xCA5358}, {507, 0xCA1B88}, {551, 0xCA2BC8},
                {552, 0xCA1B50}, {553, 0xCA1C98}, {564, 0xCA1CE0}, {565, 0xCA0998}, {737, 0xCA1978},
                {741, 0xCA1970}, {742, 0xCA0A10}, {743, 0xCA0A18}, {744, 0xCA0A28}, {745, 0xCA0A20},
                {746, 0xCA1B80}, {809, 0xCA0AA8}, {944, 0xCA3D28}, {946, 0xCA42D8}, {947, 0xCA42D0},
                {979, 0xCA0778}, {980, 0xCA0780}, {984, 0xCA3D30}, {986, 0xCA3D38}, {989, 0xCA3D50},
                {991, 0xCA3D48}, {995, 0xCA3D40},
            };
            for (auto [id, base] : fixed) result[id] = {Keys::Fixed, base};
            result[952] = {Keys::Linear, 0xCA3310};
            result[950] = {Keys::Linear, 0xCA1810};
            result[948] = {Keys::Linear, 0xCA1770};
            result[951] = {Keys::Linear, 0xCA0E30};
            result[957] = {Keys::Linear, 0xCA0ED0};
            result[307] = {Keys::Linear, 0xCA04D0};
            result[116] = {Keys::Limited, 0xCA2810, 0, 5};
            result[117] = {Keys::Limited, 0xCA2840, 0, 5};
            result[478] = {Keys::Limited, 0xCA19E0, 0, 7};
            result[641] = {Keys::Limited, 0xCA3840, 0, 26};
            result[639] = {Keys::Limited, 0xCA3B80, 0, 19};
            result[118] = {Keys::Triplet, 0xCA2910, 0x93EB18, 7};
            result[121] = {Keys::Triplet, 0xCA2970, 0x93EB54, 7};
            result[143] = {Keys::Triplet, 0xCA2930, 0x93EB90, 7};
            result[571] = {Keys::Triplet, 0xCA2950, 0x93EBCC, 7};
            result[122] = {Keys::Triplet, 0xCA2990, 0x93EC08, 7};
            result[152] = {Keys::Triplet, 0xCA29D0, 0x93EC44, 7};
            result[144] = {Keys::Triplet, 0xCA29B0, 0x93EC80, 7};
            result[123] = {Keys::Triplet, 0xCA29F0, 0x93ECBC, 7};
            result[141] = {Keys::Triplet, 0xCA2A70, 0x93ECF8, 7};
            result[613] = {Keys::Triplet, 0xCA2A50, 0x93ED34, 7};
            result[142] = {Keys::Triplet, 0xCA2A90, 0x93ED70, 7};
            result[129] = {Keys::Triplet, 0xCA2AB0, 0x93EDAC, 7};
            result[130] = {Keys::Triplet, 0xCA2AD0, 0x93EDE8, 7};
            result[151] = {Keys::Triplet, 0xCA2AF0, 0x93EE24, 7};
            result[150] = {Keys::Triplet, 0xCA13D0, 0x93F0C0, 7};
            result[570] = {Keys::Triplet, 0xCA13B0, 0x93F0FC, 7};
            result[149] = {Keys::Triplet, 0xCA13F0, 0x93F138, 7};
            result[140] = {Keys::Triplet, 0xCA2A30, 0x93F174, 7};
            result[470] = {Keys::Triplet, 0xCA2A10, 0x93F1B0, 7};
            result[125] = {Keys::Triplet, 0xCA1450, 0x93F1EC, 7};
            result[400] = {Keys::Triplet, 0xCA1430, 0x93F228, 7};
            result[146] = {Keys::Triplet, 0xCA1490, 0x93F264, 7};
            result[148] = {Keys::Triplet, 0xCA14F0, 0x93F2A0, 7};
            result[145] = {Keys::Triplet, 0xCA14B0, 0x93F2DC, 7};
            result[147] = {Keys::Triplet, 0xCA14D0, 0x93F318, 7};
            result[139] = {Keys::Triplet, 0xCA2C20, 0x93EEE8, 6};
            result[136] = {Keys::Window, 0xCA2BE0, 0x93EE74, 6};
            result[138] = {Keys::Window, 0xCA2C00, 0x93EEAC, 6};
            result[119] = {Keys::Window, 0xCA2C40, 0x93EF20, 6};
            result[131] = {Keys::Window, 0xCA2C60, 0x93EF58, 6};
            result[124] = {Keys::Window, 0xCA1410, 0x93F350, 6};
            result[120] = {Keys::Window, 0xCA1470, 0x93F388, 6};
            result[740] = {Keys::Hold, 0xCA0A30};
            return result;
        }
        constexpr auto kContacts = contactRules();
        static_assert(std::count_if(kContacts.begin(), kContacts.end(),
                      [](auto rule) { return rule.kind != Keys::Missing; }) == 599);

        // 93CD10. Export the descriptor's five-bit contact class and return
        // the key for the requested frame inside the contact interval.
        Result contactKey(Guest &g)
        {
            State r{g, 3};
            if (!Guest::isPlainRam(g.reg(a2), 2) || !r.enter()) return Result::Declined;
            r.copy(s2, a2);
            r.copy(s1, a0);
            r.copy(s0, a1);
            const auto clip = g.reg(s1) & 0xFFFF;
            r.word(a0, clip);
            PES6_CALL(0x208310, 0x93CD30);
            const auto descriptor = g.reg(v0);
            g.write<uint16_t>(g.reg(s2), (g.read<uint8_t>(descriptor) >> 1) & 31);
            const auto first = g.read<uint16_t>(descriptor + 0x10);
            const auto last = g.read<uint16_t>(descriptor + 0x12);
            r.word(a0, first);
            r.word(v1, last);
            if (!first && !last)
                PES6_BACK(0x93CD70); // no interval, use the absolute index
            else
            {
                r.word(at, first < g.reg64(s0));
                if (!first) PES6_BACK(0x93CD58);
                if (!g.reg(at)) r.word(s0, first);
                // The EE conditional move copies all 128 bits, including the
                // high half which the following word operations preserve.
                if (g.reg64(s0) < last) SET_GPR_VEC(g.ctx(), v1, g.reg128(s0));
                r.word(s0, g.reg(v1) - first);
            }
            r.word(v0, clip);
            r.word(at, clip < kContacts.size());
            if (clip >= kContacts.size())
            {
                r.copy(a0, s1);
                PES6_CALL(0xBC03A0, 0x93F5B0); // current bank's motion mapping
                r.word(v1, 0xFFFF);
                r.word(a0, 0);
                if (g.reg64(v0) != 0xFFFF)
                {
                    r.word(v1, 4 * g.reg(v0));
                    r.word(a0, g.read<uint32_t>(0xCA71E0 + g.reg(v1)));
                }
                r.word(v0, g.reg(a0) ? g.reg(a0) + 6 * g.reg(s0) : 0xCA0380);
                return r.finish(0x93F718);
            }

            const auto rule = kContacts[clip];
            const auto frame = g.reg64(s0);
            r.word(v1, clip);
            switch (rule.kind)
            {
            case Keys::Missing:
                r.word(v1, 4); // last failed comparison
                r.word(v0, rule.base);
                break;
            case Keys::Fixed:
                r.word(v0, rule.base);
                break;
            case Keys::Indexed:
                r.word(a0, 4 * clip);
                r.word(v1, g.read<uint32_t>(0xC9F3C0 + g.reg(a0)));
                r.word(v0, g.reg(v1) + 6 * g.reg(s0));
                break;
            case Keys::Hold:
                r.word(at, frame < 4);
                r.word(v0, rule.base + (frame < 4 ? 0 : frame == 4 ? 6 : 12));
                break;
            case Keys::Linear:
            case Keys::Limited:
            case Keys::Triplet:
            case Keys::Window:
                if (rule.kind == Keys::Limited)
                {
                    if (clip == 641 || clip == 639) r.word(at, frame <= rule.last);
                    if (frame > rule.last) r.word(s0, rule.last);
                }
                else if (rule.kind == Keys::Triplet || rule.kind == Keys::Window)
                {
                    // Three keys at frames 6..8. Windowed clips revert to
                    // the first key after 8. The rest hold the third.
                    const bool window = rule.kind == Keys::Window;
                    const bool early = frame < rule.last;
                    r.word(rule.last == 7 ? at : v0, early);
                    if (window && !early) r.word(at, frame < 9);
                    if (early || (window && frame >= 9))
                    {
                        r.word(s0, 0);
                        PES6_BACK(rule.restart);
                    }
                    else
                    {
                        const auto index = g.reg(s0) - 6;
                        if (!window) r.word(at, index < 3);
                        r.word(s0, std::min(index, 2u));
                    }
                }
                r.word(v1, 6 * g.reg(s0));
                r.word(v0, rule.base + g.reg(v1));
                break;
            }
            return r.finish(0x93F718);
        }

        // 2BD8C0. Update the event trackers in the order observed by the
        // replay and ratings code. Formation and possession share a gate.
        Result trackEvents(Guest &g)
        {
            State r{g, 1};
            if (!r.enter()) return Result::Declined;
            r.word(s0, g.reg(gp) - 22056);
            PES6_CALL(0xC18F20, 0x2BD8CC);
            PES6_CALL(0xC189A0, 0x2BD8D4); // minute events
            PES6_CALL(0xC17EB0, 0x2BD8DC); // squad changes
            PES6_CALL(0xC18EE0, 0x2BD8E4);
            if (g.reg64(v0))
            {
                PES6_CALL(0xC17220, 0x2BD8F4);
                PES6_CALL(0xC18430, 0x2BD8FC);
                PES6_CALL(0xC13CB0, 0x2BD904);
            }
            PES6_CALL(0xC15050, 0x2BD90C);
            PES6_CALL(0xC163B0, 0x2BD914);
            PES6_CALL(0xC5A000, 0x2BD91C);
            r.word(v1, g.read<uint32_t>(g.reg(s0)) & 0x10);
            if (g.reg(v1))
            {
                PES6_CALL(0xC20F30, 0x2BD93C);
                PES6_BACK(0x2BD934);
            }
            return r.finish(0x2BD950);
        }

        // 282F80. Scan the 22 live actors for contact with the ball. The
        // owner, last player and both chasers have special eligibility rules.
        struct Contacts : State
        {
            uint32_t player() const { return g.reg(s2); }
            uint32_t ball() const { return g.read<uint32_t>(g.reg(gp) - 32252); }
            uint32_t id() const { return g.read<uint8_t>(player()); }
            uint32_t side() const { return g.read<uint8_t>(player() + offsetof(MatchPlayer, side)); }

            // Return false only on a scheduler stop. A true return skips or
            // resolves this actor and moves on to the next record.
            bool candidate()
            {
                const auto actor = g.read<uint32_t>(player() + 4);
                word(v1, g.read<uint8_t>(actor + 0x2C));
                if (!g.reg(v1)) return true;
                word(a0, id());
                word(v1, g.read<uint8_t>(0x591E18));
                if (g.reg(a0) == g.reg(v1) && g.reg(v1)) return true;
                if (!g.call(0xA07B40, 0x283308)) return false;
                if (g.reg64(v0))
                {
                    word(v1, actor);
                    if (g.backEdge(0x282FE8)) return false;
                    word(v1, g.read<uint8_t>(g.read<uint32_t>(actor) + 3));
                    if (g.reg(v1)) return true;
                }
                else if (g.backEdge(0x282FF8)) return false;

                // Beyond one metre, other outfield players need an extra test.
                word(a1, 0x591E00 + 2 * side());
                word(a0, id());
                word(v1, g.read<uint8_t>(g.reg(a1) + 0x4F));
                if (id() != g.reg(v1)) word(v1, g.read<uint8_t>(g.reg(a1) + 0x50));
                if (id() != g.reg(v1) && id() != 1 && id() != 12 && id())
                {
                    word(v1, g.read<uint32_t>(player() + 0x114));
                    word(at, g.reg64(v1) < 257);
                    if (!g.reg(at))
                    {
                        copy(a0, s2);
                        if (!g.call(0xA0D0F0, 0x283058)) return false;
                        if (!g.reg64(v0)) return true;
                    }
                }
                const auto owner = g.read<uint8_t>(0x591E4C);
                word(v1, owner);
                if (!owner)
                {
                    word(a0, id());
                    word(v1, g.read<uint8_t>(0x591E57));
                    if (id() == g.reg(v1))
                    {
                        word(v1, g.read<uint8_t>(ball() + 0x65));
                        if (g.reg(v1))
                        {
                            word(a0, g.read<uint8_t>(player() + 0x66));
                            word(v1, 3);
                            if (g.reg(a0) != 3) return !g.backEdge(0x2832F0);
                        }
                    }
                    if (g.backEdge(0x283114)) return false;
                }
                else if (owner == id())
                {
                    word(a0, owner);
                    word(v1, g.read<uint8_t>(ball() + 0x65));
                    if (g.reg(v1)) return !g.backEdge(0x2832F0);
                    if (g.backEdge(0x283114)) return false;
                }
                else
                {
                    uint32_t index = 1;
                    if (owner != 255)
                    {
                        index = owner % 23;
                        g.ctx()->lo = owner / 23;
                        g.ctx()->hi = index;
                    }
                    word(a1, 0x58E5B0);
                    word(a2, index * sizeof(MatchPlayer));
                    word(s0, g.reg(a1) + g.reg(a2));
                    word(a0, g.read<uint16_t>(ball() + 0x84));
                    word(v1, 5);
                    bool selected = false;
                    if (g.reg(a0) == 5 && g.read<uint8_t>(player() + 0x16) != 7)
                    {
                        word(v1, g.read<uint32_t>(g.reg(s0) + 0x114));
                        word(at, g.reg64(v1) < 385);
                        if (!g.reg(at))
                        {
                            copy(a0, s2);
                            if (!g.call(0x997EF0, 0x2830F4)) return false;
                            selected = g.reg64(v0) != 0;
                        }
                    }
                    if (!selected)
                    {
                        word(v1, g.read<uint8_t>(g.reg(s0) + 0x13));
                        word(a0, side());
                        if (side() == g.reg(v1)) return true;
                    }
                }
                return resolve(actor);
            }

            bool contact(uint32_t pc, uint32_t radius = 24)
            {
                copy(a0, s2);
                word(a1, radius);
                return g.call(radius == 24 ? 0x27DA80 : 0x2802C0, pc);
            }

            bool resolve(uint32_t actor)
            {
                const auto clip = g.read<uint16_t>(actor + 0x30);
                if (id() != g.read<uint8_t>(0x591E19) && clip != 894 && clip != 895 &&
                    !g.read<uint8_t>(0x591E4C))
                {
                    word(v1, 0);
                    word(a0, 4);
                    if (!g.call(0x2AE670, 0x283158)) return false;
                    auto *f = g.ctx()->f;
                    word(v1, 0x590000);
                    f[0] = g.read<float>(0x5926D8);
                    f[1] = ps2::fromInt(int32_t(g.reg(v0)));
                    if (condition(FPU_C_OLE_S(f[0], f[1]))) return contact(0x283180);
                }
                const auto kind = g.read<uint8_t>(player() + 0x66);
                word(a0, kind);
                word(v1, kind);
                switch (kind)
                {
                case 255: case 8: case 3: return contact(0x2832E8);
                case 4: return contact(0x28320C, 4096);
                case 5: return contact(0x2832D4, 3136);
                case 1: case 2: case 6: case 7:
                    // Above the speed threshold try the narrow check first.
                    // Modes 1 and 2 allow only one attempt at full speed.
                    word(v0, g.read<uint32_t>(ball() + 0x50));
                    word(at, int32_t(g.reg(v0)) < 24577);
                    if (!g.reg(at))
                    {
                        if (kind < 3) return contact(0x283234);
                        if (!contact(kind == 7 ? 0x283270 : 0x2832AC)) return false;
                        if (g.reg64(v0)) return true;
                    }
                    if (kind == 7) return contact(0x283284, 9216);
                    if (kind == 6) return contact(0x2832C0, 7744);
                    return contact(0x283248, 5184);
                default: word(v1, 4); return true;
                }
            }

            Result scan()
            {
                if (!enter()) return Result::Declined;
                word(v1, g.read<uint8_t>(0x591F14));
                if (!g.reg(v1))
                {
                    word(s1, 0);
                    word(s2, 0x58E5B0 + sizeof(MatchPlayer));
                    for (;;)
                    {
                        if (!candidate()) return Result::Resumed;
                        word(s1, g.reg(s1) + 1);
                        word(v1, g.reg(s1) < 22);
                        word(s2, player() + sizeof(MatchPlayer));
                        if (!g.reg(v1)) break;
                        PES6_BACK(0x282FB0);
                    }
                }
                return finish(0x283384);
            }
        };

        // 282F80. Test eligible actors against the ball and dispatch by contact mode.
        Result scanContacts(Guest &g)
        {
            return Contacts{{g, 3}}.scan();
        }

        // 97C490. Free movement steers the body separately from travel. The
        // coarse error uses 256 units/turn, the heading fields use 65536.
        struct Steering : State
        {
            static constexpr uint32_t facing = 0x26, travel = 0x28, target = 0x34;
            uint32_t p() const { return g.reg(s3); }
            uint32_t actor() const { return g.read<uint32_t>(p() + 4); }
            uint32_t angle(uint32_t offset) const { return g.read<uint16_t>(p() + offset); }
            void store(uint32_t offset, uint32_t value) const { g.write<uint16_t>(p() + offset, value); }

            Result done(unsigned result = 0)
            {
                word(v0, result);
                return finish(0x97CBF8);
            }

            // Clips 183 and 188 both enter 913 when the transition finishes.
            Result transition(bool pivot)
            {
                auto *f = g.ctx()->f;
                if (pivot)
                {
                    f[1] = g.read<float>(actor() + 0x38);
                    f[0] = 20.0f;
                    word(v0, 0x41A00000);
                    if (condition(FPU_C_OLT_S(f[1], f[0])))
                    {
                        word(a1, angle(0x36));
                        word(s0, angle(0x38));
                        word(a0, angle(facing));
                        PES6_CALL(0x9B3070, 0x97C5A4);
                        word(v0, g.reg(v0) & 0xFFFF);
                        word(at, g.reg(s0) < g.reg(v0));
                        if (!g.reg(at))
                        {
                            word(v0, angle(0x36));
                            store(facing, g.reg(v0));
                            PES6_BACK(0x97C5E4);
                        }
                        else
                        {
                            word(a0, g.read<uint8_t>(actor() + 0x2D));
                            word(v1, 1);
                            word(v0, -1);
                            if (g.reg(a0)) SET_GPR_VEC(g.ctx(), v1, g.reg128(v0));
                            product(g.reg(s0), int32_t(g.reg(v1)));
                            word(v1, g.ctx()->lo & 0xFFFF);
                            word(v0, angle(facing) + g.reg(v1));
                            store(facing, g.reg(v0));
                        }
                    }
                    copy(a0, s3);
                    PES6_CALL(0x930240, 0x97C5E4);
                    word(a0, actor());
                    PES6_CALL(0x207D10, 0x97C5EC);
                    if (!g.reg64(v0)) return done(1);
                    g.write<uint32_t>(p() + 0x1C, 0);
                }
                else
                {
                    word(a0, angle(0x36));
                    word(a2, angle(0x38));
                    word(a1, angle(facing));
                    PES6_CALL(0x9B32D0, 0x97C608);
                    store(facing, g.reg(v0));
                    word(a0, angle(target));
                    word(a1, angle(travel));
                    word(a2, 8192);
                    PES6_CALL(0x9B3220, 0x97C61C);
                    copy(a0, s1);
                    store(travel, g.reg(v0));
                    word(a1, 1996);
                    PES6_CALL(0xA13E50, 0x97C62C);
                    copy(a0, v0);
                    word(a1, 2048);
                    PES6_CALL(0xA1FE80, 0x97C638);
                    copy(a1, v0);
                    copy(a0, s3);
                    word(v0, g.read<uint8_t>(p() + 0x5C));
                    word(a2, g.reg(v0) + 32);
                    PES6_CALL(0xAFB7C0, 0x97C64C);
                    word(a0, actor());
                    PES6_CALL(0x207D10, 0x97C654);
                    if (!g.reg64(v0)) return done(1);
                }
                word(a0, actor());
                word(a1, 913);
                word(a2, pivot ? 0 : 18);
                PES6_CALL(0x209A00, pivot ? 0x97C960 : 0x97C978);
                word(v0, g.read<uint32_t>(p() + 0x1C));
                g.write(p() + 0x20, g.reg(v0));
                if (!pivot)
                {
                    word(v0, angle(travel));
                    store(target, g.reg(v0));
                }
                PES6_BACK(pivot ? 0x97C5FC : 0x97C664);
                return done(1);
            }

            Result reverse()
            {
                PES6_CALL(0x207D10, 0x97C8B4);
                if (g.reg64(v0))
                {
                    word(a0, actor());
                    PES6_CALL(0x207BE0, 0x97C8C4);
                }
                word(a0, angle(travel));
                copy(a1, s2);
                PES6_CALL(0x9B30B0, 0x97C8D0);
                word(v0, (g.reg(v0) & 0xFFFF) < 64);
                if (!g.reg(v0))
                {
                    word(v0, g.read<uint32_t>(p() + 0x1C));
                    word(at, int32_t(g.reg(v0)) < 2049);
                    if (!g.reg(at))
                    {
                        word(v1, 10);
                        store(0x18, 10);
                        return done(1);
                    }
                }
                store(target, g.reg(s2));
                word(v0, g.read<uint32_t>(p() + 0x1C));
                word(at, int32_t(g.reg(v0)) < 1153);
                if (!g.reg(at))
                {
                    word(a0, angle(target));
                    word(a1, angle(travel));
                    word(a2, 512);
                    PES6_CALL(0x9B3220, 0x97CBA8);
                    store(travel, g.reg(v0));
                    word(a2, 512);
                    word(a1, angle(facing));
                    word(v0, angle(travel) + 32768);
                    word(a0, g.reg(v0) & 0xFFFF);
                    PES6_CALL(0x9B3220, 0x97CBC8);
                    store(facing, g.reg(v0));
                }
                copy(a0, s3);
                PES6_CALL(0x930240, 0x97CBD4);
                PES6_BACK(0x97C944);
                return done();
            }

            // Large changes of direction brake first. The two slow jogs
            // reach the epilogue directly. Other paths jump back to it.
            Result brake(uint32_t site)
            {
                word(v0, g.read<uint32_t>(g.reg(gp) - 32420));
                if (site != 0x97CA18) word(v1, 0x44800000);
                g.ctx()->f[1] = 1024.0f;
                const auto amount = ps2::truncToInt(ps2::mul(1024.0f, g.read<float>(g.reg(v0))));
                g.ctx()->f[0] = std::bit_cast<float>(amount);
                word(a1, amount);
                copy(a0, s3);
                PES6_CALL(0xB00970, site);
                if (site != 0x97CA18)
                {
                    word(v0, g.read<uint32_t>(p() + 0x1C));
                    word(at, int32_t(g.reg(v0)) < 1024);
                    if (g.reg(at)) store(travel, g.reg(s2));
                }
                if (site > 0x97C944) PES6_BACK(0x97C944);
                return done();
            }

            // The mirror bit chooses the sign of a quarter-turn from the aim.
            Result sideways(bool fixed)
            {
                if (fixed) store(travel, g.reg(s2));
                word(a1, angle(facing));
                word(a2, 1024);
                word(a3, g.read<uint8_t>(actor() + 0x2D));
                word(v1, -1);
                if (g.reg(a3)) SET_GPR_VEC(g.ctx(), a0, g.reg128(v1));
                word(v1, g.reg(a3) ? -16384 : 16384);
                word(v0, (g.reg(s2) & 0xFFFF) + g.reg(v1));
                word(a0, g.reg(v0) & 0xFFFF);
                PES6_CALL(0x9B3220, fixed ? 0x97C720 : 0x97C6AC);
                store(facing, g.reg(v0));
                if (!fixed)
                {
                    word(v0, g.read<uint32_t>(p() + 0x1C));
                    word(at, int32_t(g.reg(v0)) < 1024);
                    if (g.reg(at)) store(travel, g.reg(s2));
                    else
                    {
                        word(a0, angle(travel));
                        copy(a1, s2);
                        PES6_CALL(0x9B30B0, 0x97C9D0);
                        word(v0, g.reg(v0) & 0xFFFF);
                        word(at, g.reg(v0) < 65);
                        if (!g.reg(at)) return brake(0x97CA18);
                        word(a1, angle(travel));
                        copy(a0, s2);
                        word(a2, 1024);
                        PES6_CALL(0x9B3220, 0x97C9F0);
                        store(travel, g.reg(v0));
                        PES6_BACK(0x97C6CC);
                    }
                }
                copy(a0, s3);
                PES6_CALL(0x930240, fixed ? 0x97C72C : 0x97C6CC);
                return done();
            }

            Result longitudinal(bool backwards, bool slow)
            {
                if (slow)
                {
                    word(a1, angle(travel));
                    copy(a0, s2);
                    word(a2, 1024);
                    PES6_CALL(0x9B3220, backwards ? 0x97CABC : 0x97CB58);
                    store(travel, g.reg(v0));
                }
                else
                {
                    word(v0, g.read<uint32_t>(p() + 0x1C));
                    word(at, int32_t(g.reg(v0)) < 1024);
                    if (g.reg(at)) store(travel, g.reg(s2));
                    else
                    {
                        word(a0, angle(target));
                        word(a1, angle(travel));
                        word(a2, 2048);
                        PES6_CALL(0x9B3220, backwards ? 0x97CAA4 : 0x97CB40);
                        store(travel, g.reg(v0));
                        PES6_BACK(backwards ? 0x97C768 : 0x97C820);
                    }
                }

                // +42 captures the travel direction. The slow forward clip
                // samples it after the body transform, the others before.
                if (backwards)
                {
                    word(v1, angle(travel));
                    word(v0, (g.reg(s2) & 0xFFFF) + 32768);
                    store(0x42, g.reg(v1));
                    word(a0, g.reg(v0) & 0xFFFF);
                }
                else if (slow) copy(a0, s2);
                else word(a0, angle(target));
                word(a1, angle(facing));
                word(a2, slow ? 1024 : 2048);
                const auto turn = backwards ? (slow ? 0x97CAE4 : 0x97C784) : (slow ? 0x97CB6C : 0x97C828);
                PES6_CALL(0x9B3220, turn);
                store(facing, g.reg(v0));
                copy(a0, s3);
                if (!backwards && !slow)
                {
                    word(v0, angle(travel));
                    store(0x42, g.reg(v0));
                }
                const auto transform = backwards ? (slow ? 0x97CAF0 : 0x97C790) : (slow ? 0x97CB78 : 0x97C83C);
                PES6_CALL(0x930240, transform);
                if (!backwards && slow)
                {
                    word(v0, angle(travel));
                    store(0x42, g.reg(v0));
                }
                if (slow) PES6_BACK(0x97C944);
                return done();
            }

            Result run()
            {
                if (!enter()) return Result::Declined;
                word(v0, 7);
                copy(s3, a0);
                word(v1, g.read<uint8_t>(p() + 0x16));
                copy(s2, a1);
                word(s1, g.reg(v1) == 7 ? g.read<uint32_t>(p() + 0x90) : 1664u);
                word(a0, angle(travel));
                copy(a1, s2);
                PES6_CALL(0x9B30B0, 0x97C4CC);
                word(a0, actor());
                word(s0, g.reg(v0) & 0xFFFF);
                const auto clip = g.read<uint16_t>(actor() + 0x30);
                word(v1, clip);
                word(v0, clip);

                // Each clip family has its own continuation in case a child
                // yields. Keep both call sites even when the math is shared.
                uint32_t clampSite, brakeSite;
                switch (clip)
                {
                case 188: return transition(true);
                case 183: return transition(false);
                case 913: return reverse();
                case 915:
                    PES6_CALL(0x207BE0, 0x97C908);
                    word(a0, angle(facing));
                    copy(a1, s2);
                    PES6_CALL(0x9B3070, 0x97C914);
                    store(target, g.reg(s2));
                    copy(a0, s2);
                    word(a1, angle(facing));
                    word(a2, 256);
                    PES6_CALL(0x9B3220, 0x97C928);
                    store(facing, g.reg(v0));
                    copy(a0, s3);
                    word(v0, 2048);
                    g.write<uint32_t>(p() + 0x20, 2048);
                    PES6_CALL(0x930240, 0x97C93C);
                    return done();
                case 287: case 294: clampSite = 0x97C66C; brakeSite = 0x97C9B0; break;
                case 281: clampSite = 0x97C6DC; brakeSite = 0x97CA44; break;
                case 283: case 290: clampSite = 0x97C73C; brakeSite = 0x97CA80; break;
                case 277: clampSite = 0x97C7A0; brakeSite = 0x97C7D4; break;
                case 285: case 292: clampSite = 0x97C7F4; brakeSite = 0x97CB1C; break;
                case 279:
                    word(a0, 10);
                    PES6_CALL(0xBBB7F0, 0x97C84C);
                    word(a0, actor());
                    copy(a1, v0);
                    PES6_CALL(0x2096E0, 0x97C858);
                    word(a0, actor());
                    clampSite = 0x97C860; brakeSite = 0x97C894;
                    break;
                default: return done();
                }
                PES6_CALL(0x207BE0, clampSite);
                word(v0, g.reg(s0) & 0xFFFF);
                word(at, g.reg(v0) < 81);
                store(target, g.reg(s2));
                if (!g.reg(at)) return brake(brakeSite);
                if (clip == 287 || clip == 294 || clip == 281) return sideways(clip == 281);
                return longitudinal(clip == 277 || clip == 283 || clip == 290, clip == 277 || clip == 279);
            }
        };

        // 97C490. Steer body and travel independently for free movement clips.
        Result steerLocomotion(Guest &g)
        {
            return Steering{{g, 4}}.run();
        }

        // 997D60. Possession and the first chaser take precedence over pad
        // assignment. Keep the side miss as a checkpoint before cursor lookup.
        Result controlStatus(Guest &g)
        {
            State r{g};
            const auto player = g.reg(a0);
            const auto slot = g.read<uint8_t>(player);
            r.word(a2, slot);
            r.word(v0, 1);
            if (slot == g.read<uint8_t>(0x591E4C)) return r.leaf(0x997E04);
            r.word(a1, g.read<uint8_t>(player + 0x24));
            if (g.reg(a1) == 1)
            {
                r.word(a0, 2u * g.read<uint8_t>(player + offsetof(MatchPlayer, side)));
                r.word(v1, g.read<uint8_t>(0x591E4F + g.reg(a0)));
                if (slot == g.reg(v1)) return r.leaf(0x997E04);
                PES6_BACK(0x997D84);
            }
            if (g.reg(a1) != 2)
            {
                constexpr uint32_t cursors = 0x592800, stride = 40;
                r.word(a1, 0);
                r.word(v1, cursors);
                for (uint32_t i = 0; i < 8; ++i)
                {
                    if (g.read<uint8_t>(g.reg(v1) + 16) == slot)
                    {
                        r.word(a1, stride * i);
                        r.word(a0, g.read<uint8_t>(cursors + g.reg(a1) + 3));
                        r.word(v0, 2);
                        r.word(v1, 1);
                        if (g.reg(a0)) SET_GPR_VEC(g.ctx(), v0, g.reg128(v1));
                        return r.leaf(0x997E04);
                    }
                    r.word(a1, i + 1);
                    r.word(v0, i + 1 < 8);
                    r.word(v1, g.reg(v1) + stride);
                    if (i + 1 < 8) PES6_BACK(0x997D9C);
                }
            }
            r.word(v0, 0);
            return r.leaf(0x997E04);
        }

        // B0FA80. The player flags at +238 cache one obstruction query per
        // tick. +128 and +158 are heading and distance tables indexed by slot.
        struct Obstruction : State
        {
            static constexpr uint32_t checked = 1u << 16, blocked = 1u << 17;
            static constexpr uint32_t slots = 0x58E5B0;
            uint32_t player() const { return g.reg(s4); }
            uint32_t ball() const { return g.read<uint32_t>(g.reg(gp) - 32252); }
            uint32_t slot() const { return g.read<uint8_t>(player()); }
            uint32_t side() const { return g.read<uint8_t>(player() + offsetof(MatchPlayer, side)); }
            uint32_t index(uint32_t address) const { return 4u * g.read<uint8_t>(address); }
            uint32_t other() const { return g.read<uint8_t>(g.reg(s1)); }
            uint32_t heading() const { return g.read<uint16_t>(player() + 0x128 + 2 * other()); }
            uint32_t distance() const { return g.read<uint32_t>(player() + 0x158 + 4 * other()); }

            Result answer(bool yes)
            {
                if (yes)
                {
                    word(a0, g.read<uint32_t>(player() + 0x238));
                    word(v1, g.reg(a0) | blocked);
                    g.write(player() + 0x238, g.reg(v1));
                }
                word(v0, yes);
                return finish(0xB10014);
            }

            void coordinates(uint32_t point)
            {
                auto *f = g.ctx()->f;
                const auto x = ps2::truncToInt(g.read<float>(point + 1148));
                const auto z = ps2::truncToInt(g.read<float>(point + 2940));
                f[1] = std::bit_cast<float>(x);
                f[0] = std::bit_cast<float>(z);
                word(a1, x);
                word(a2, z);
            }

            void lookup(uint32_t id)
            {
                const auto i = id == 255 ? 1u : id % 23;
                if (id != 255)
                {
                    g.ctx()->lo = id / 23;
                    g.ctx()->hi = i;
                }
                word(v1, i * sizeof(MatchPlayer));
                word(v0, slots);
                word(a0, i);
                word(s1, slots + g.reg(v1));
            }

            // Test the assigned player first. Only the two close angular
            // cones use the current player's precomputed pair distances.
            Result run()
            {
                if (!enter()) return Result::Declined;
                copy(s6, a1);
                copy(s4, a0);
                word(a1, g.read<uint32_t>(player() + 0x238));
                word(v1, checked);
                if (g.reg(a1) & checked)
                {
                    word(v0, !!(g.reg(a1) & blocked));
                    return finish(0xB10014);
                }
                g.write(player() + 0x238, g.reg(a1) | checked);
                word(v1, index(0x5926DE));
                word(v0, ball() + g.reg(v1));
                g.ctx()->f[13] = g.read<float>(g.reg(v0) + 2940);
                g.ctx()->f[12] = g.read<float>(g.reg(v0) + 1148);
                PES6_CALL(0x9B3480, 0xB0FAF0);
                word(s3, g.reg(v0) & 0xFFFF);
                word(v1, index(0x5926DE));
                word(v0, ball() + g.reg(v1));
                coordinates(g.reg(v0));
                copy(a0, s4);
                PES6_CALL(0x9B33A0, 0xB0FB28);
                word(a0, slot());
                copy(s0, v0);
                PES6_CALL(0xAFBA70, 0xB0FB34);
                word(v1, g.reg(v0) & 255);
                word(v0, 255);
                if (g.reg(v1) != 255)
                {
                    word(a0, slot());
                    PES6_CALL(0xAFBA70, 0xB0FB4C);
                    word(v1, g.reg(v0) & 255);
                    g.ctx()->lo = g.reg(v1) / 23;
                    g.ctx()->hi = g.reg(v1) % 23;
                    word(a0, g.ctx()->hi);
                }
                else word(a0, 1);
                word(v1, g.reg(a0) * sizeof(MatchPlayer));
                word(v0, slots);
                word(s1, slots + g.reg(v1));
                copy(a0, s1);
                PES6_CALL(0xBDB8B0, 0xB0FB7C);
                if (g.reg64(v0))
                {
                    word(v0, player() + 2 * other());
                    word(a1, heading());
                    copy(a0, s3);
                    PES6_CALL(0x9B30B0, 0xB0FC20);
                    word(v0, g.reg(v0) & 65535);
                    word(at, g.reg(v0) < 25);
                    if (g.reg(at))
                    {
                        word(v0, distance());
                        word(at, g.reg64(v0) < g.reg64(s0));
                        if (g.reg(at)) return answer(true);
                    }
                    PES6_BACK(0xB0FB8C);
                }
                // A low trajectory near the player gets an early clear.
                auto *f = g.ctx()->f;
                word(a1, ball());
                word(v0, 0xC4100000);
                f[1] = -576.0f;
                word(v1, g.reg(a1) + 2044);
                f[0] = g.read<float>(g.reg(v1));
                if (condition(FPU_C_OLT_S(f[0], f[1])))
                {
                    word(v0, g.reg(v1) + index(0x5926E1));
                    f[0] = g.read<float>(g.reg(v0));
                    if (condition(FPU_C_OLT_S(f[0], f[1])))
                    {
                        word(v0, g.reg(a1) + index(0x5926E6));
                        coordinates(g.reg(v0));
                        copy(a0, s4);
                        PES6_CALL(0x9B33A0, 0xB0FBF0);
                        word(at, g.reg64(v0) < 65537);
                        if (g.reg(at)) return answer(false);
                    }
                }
                return teammate();
            }

            Result teammate()
            {
                word(a0, 2 * side());
                word(v1, g.read<uint8_t>(0x591E4F + g.reg(a0)));
                word(v0, slot());
                if (g.reg(v0) == g.reg(v1))
                {
                    word(v0, g.read<uint8_t>(0x591E50 + g.reg(a0)));
                    word(at, g.reg(v0) > 0 && g.reg(v0) < 23);
                    word(v1, g.reg(at));
                    if (!g.reg(at))
                    {
                        word(s1, 0);
                        PES6_BACK(0xB0FD4C);
                    }
                    else
                    {
                        copy(v1, v0);
                        PES6_BACK(0xB0FD18);
                        lookup(g.reg(v1));
                    }
                }
                else
                {
                    word(at, g.reg(v1) > 0 && g.reg(v1) < 23);
                    word(v0, g.reg(at) ? 255 : 0);
                    if (!g.reg(at))
                    {
                        PES6_BACK(0xB0FCE0);
                        word(s1, 0);
                    }
                    else
                    {
                        PES6_BACK(0xB0FCB0);
                        lookup(g.reg(v1));
                    }
                }
                if (g.reg64(s1) && g.reg64(s1) != g.reg64(s4))
                {
                    word(v0, player() + 2 * other());
                    word(a1, heading());
                    copy(a0, s3);
                    PES6_CALL(0x9B30B0, 0xB0FD6C);
                    word(v0, g.reg(v0) & 65535);
                    word(at, g.reg(v0) < 41);
                    if (g.reg(at))
                    {
                        word(v0, distance());
                        word(at, g.reg64(v0) < g.reg64(s0));
                        if (g.reg(at)) return answer(true);
                    }
                }
                return opponent();
            }

            Result opponent()
            {
                word(v1, 2 * (side() ^ 1));
                word(v0, g.read<uint8_t>(0x591E4F + g.reg(v1)));
                word(at, g.reg(v0) > 0 && g.reg(v0) < 23);
                word(a0, g.reg(at));
                if (!g.reg(at)) return answer(false);
                lookup(g.reg(v0));
                word(s2, heading());
                word(s5, distance());
                word(v0, ball() + index(0x5926E0));
                word(v1, player() + 4 * other());
                coordinates(g.reg(v0));
                copy(a0, s1);
                PES6_CALL(0x9B33A0, 0xB0FE94);
                copy(s7, v0);
                copy(a0, s3);
                copy(a1, s2);
                PES6_CALL(0x9B30B0, 0xB0FEA4);
                word(v0, g.reg(v0) & 65535);
                word(at, g.reg(v0) < 32);
                if (!g.reg(at)) return answer(false);
                word(at, int64_t(g.reg64(s7)) < 0x14400);
                if (g.reg(at))
                {
                    word(v0, g.read<uint32_t>(g.reg(s1) + 0x1C));
                    word(at, int32_t(g.reg(v0)) < 1025);
                    if (!g.reg(at))
                    {
                        word(a1, g.read<uint16_t>(g.reg(s1) + 268));
                        word(a0, g.read<uint16_t>(g.reg(s1) + 38));
                        PES6_CALL(0x9B30B0, 0xB0FEE4);
                        word(v0, g.reg(v0) & 65535);
                        word(at, g.reg(v0) < 33);
                        if (g.reg(at)) return answer(true);
                    }
                }
                copy(a0, s3);
                copy(a1, s2);
                PES6_CALL(0x9B30B0, 0xB0FF20);
                word(v0, g.reg(v0) & 65535);
                word(at, g.reg(v0) < 33);
                if (g.reg(at))
                {
                    word(v0, 1);
                    bool compareDistance = g.reg64(s6) == 1;
                    if (!compareDistance)
                    {
                        word(v0, ball());
                        word(a0, g.read<uint16_t>(g.reg(v0) + 88));
                        copy(a1, s3);
                        PES6_CALL(0x9B30B0, 0xB0FF5C);
                        word(v0, g.reg(v0) & 65535);
                        word(at, g.reg(v0) < 96);
                        compareDistance = !g.reg(at);
                        if (compareDistance) PES6_BACK(0xB0FF44);
                    }
                    if (compareDistance)
                    {
                        word(at, int64_t(g.reg64(s0)) < int64_t(g.reg64(s5)));
                        if (g.reg(at)) return answer(false);
                    }
                }
                copy(a0, s3);
                copy(a1, s2);
                PES6_CALL(0x9B30B0, 0xB0FF78);
                word(v0, g.reg(v0) & 65535);
                word(at, g.reg(v0) < 41);
                if (g.reg(at))
                {
                    word(v1, index(0x5926DE));
                    word(v0, ball() + g.reg(v1));
                    coordinates(g.reg(v0));
                    copy(a0, s1);
                    PES6_CALL(0x9B33A0, 0xB0FFBC);
                    word(at, g.reg64(v0) < g.reg64(s0));
                    if (g.reg(at)) return answer(true);
                    word(at, int64_t(g.reg64(s5)) < int64_t(g.reg64(s0)));
                    if (g.reg(at)) return answer(true);
                }
                PES6_BACK(0xB0FF14);
                return answer(false);
            }
        };

        // B0FA80. Cache whether the assigned player or either side's nearest
        // chaser can obstruct the approach to a predicted ball position.
        Result approachBlocked(Guest &g)
        {
            return Obstruction{{g, 8}}.run();
        }

        // C1E010. Keeper action 130. The saved target at +1CE/+1D0 survives
        // changes of mode (+45). Several modes temporarily project it into the
        // ball record (+1454/+145C) used by the shared approach routines.
        struct KeeperPosition : State
        {
            static constexpr uint32_t goalX = 0x1CE, goalZ = 0x1D0;
            uint32_t player() const { return g.reg(s3); }
            uint32_t ball() const { return g.read<uint32_t>(g.reg(gp) - 32252); }
            uint32_t heading() const { return g.read<uint16_t>(player() + 0xA8); }
            int16_t coord(uint32_t offset) const { return g.read<int16_t>(player() + offset); }
            float x() const { return g.read<float>(ball() + 5204); }
            float z() const { return g.read<float>(ball() + 5212); }

            Result done()
            {
                for (int i = 0; i < 4; ++i) g.ctx()->f[20 + i] = g.read<float>(g.sp() + 4 * i);
                return finish(0xC1E6D8);
            }
            void project()
            {
                word(v0, ball());
                word(v1, coord(goalX));
                g.ctx()->f[0] = ps2::fromInt(coord(goalX));
                g.write(ball() + 5204, g.ctx()->f[0]);
                word(v1, coord(goalZ));
                word(v0, ball());
                g.ctx()->f[0] = ps2::fromInt(coord(goalZ));
                g.write(ball() + 5212, g.ctx()->f[0]);
            }
            void truncate(int reg, float n)
            {
                const auto t = ps2::truncToInt(n);
                g.ctx()->f[0] = std::bit_cast<float>(t);
                word(reg, t);
            }
            void save(uint32_t offset, float n)
            {
                truncate(v1, n);
                g.write<uint16_t>(player() + offset, g.reg(v1));
            }
            Result clampTarget()
            {
                auto *f = g.ctx()->f;
                word(a0, coord(0x14));
                word(v1, 0xC6512400);
                f[0] = std::bit_cast<float>(0xC6512400u);
                f[2] = ps2::fromInt(int32_t(g.reg(a0)));
                f[1] = ps2::mul(f[2], f[21]);
                if (condition(FPU_C_OLT_S(f[1], f[0]))) f[21] = ps2::mul(f[0], f[2]);
                save(goalX, f[21]);
                save(goalZ, f[20]);
                return done();
            }

            // s0 = range, s1 = bearing, s2 = opposing chaser. Convert the
            // unsigned squared range to a float using the EE shift for bit 31.
            bool measure(bool saved)
            {
                auto *f = g.ctx()->f;
                word(v0, ball());
                f[21] = x();
                f[20] = z();
                truncate(a1, f[21]);
                truncate(a2, f[20]);
                copy(a0, s3);
                if (!g.call(0x9B33A0, saved ? 0xC1E490 : 0xC1E160)) return false;
                if (int64_t(g.reg64(v0)) < 0)
                {
                    word(v1, (g.reg(v0) >> 1) | (g.reg(v0) & 1));
                    word(v0, g.reg(v0) & 1);
                    f[0] = std::bit_cast<float>(g.reg(v1));
                    f[12] = ps2::fromInt(int32_t(g.reg(v1)));
                    f[12] = ps2::add(f[12], f[12]);
                }
                else
                {
                    f[0] = std::bit_cast<float>(g.reg(v0));
                    f[12] = ps2::fromInt(int32_t(g.reg(v0)));
                }
                if (!g.call(0x1CD9E0, saved ? 0xC1E4C4 : 0xC1E194)) return false;
                if (saved) word(v0, ball());
                truncate(s0, f[0]);
                copy(a0, s3);
                f[12] = saved ? x() : f[21];
                f[13] = saved ? z() : f[20];
                return g.call(0x9B3480, saved ? 0xC1E4E0 : 0xC1E1AC);
            }

            Result updateOpponent(uint32_t site)
            {
                copy(a1, s2);
                copy(a2, s1);
                copy(a3, s0);
                copy(a0, s3);
                PES6_CALL(0xC1FA80, site);
                return clampTarget();
            }

            Result track()
            {
                auto *f = g.ctx()->f;
                if (g.reg64(s4)) word(s4, heading());
                else
                {
                    word(v1, 32767);
                    word(v0, g.read<uint32_t>(0x591F30));
                    if (g.reg(v0) != 32767)
                    {
                        word(v0, ball());
                        word(a0, -640);
                        f[23] = x();
                        f[22] = z();
                        word(a1, 0);
                        PES6_CALL(0x284380, 0xC1E5F8);
                        word(v0, ball());
                        f[12] = x();
                        f[13] = z();
                        copy(a0, s3);
                        PES6_CALL(0x9B3480, 0xC1E60C);
                        word(s4, g.reg(v0) & 65535);
                        word(v0, ball());
                        g.write(ball() + 5204, f[23]);
                        word(v0, ball());
                        g.write(ball() + 5212, f[22]);
                        PES6_BACK(0xC1E29C);
                    }
                    else
                    {
                        word(v1, ball());
                        word(v0, ball() + 4u * g.read<uint8_t>(0x5926E4));
                        f[12] = g.read<float>(g.reg(v0) + 1148);
                        f[13] = g.read<float>(g.reg(v0) + 2940);
                        copy(a0, s3);
                        PES6_CALL(0x9B3480, 0xC1E290);
                        word(s4, g.reg(v0) & 65535);
                    }
                    word(a0, heading());
                    copy(a1, s4);
                    PES6_CALL(0x9B30B0, 0xC1E2A0);
                    word(v0, (g.reg(v0) & 65535) < 72);
                    if (!g.reg(v0)) word(s4, heading());
                }
                copy(a0, s3);
                PES6_CALL(0xAA3540, 0xC1E2BC);
                word(at, int64_t(g.reg64(v0)) < 0x1000001);
                if (!g.reg(at))
                {
                    word(v0, g.read<uint32_t>(player() + 0x114));
                    word(at, g.reg64(v0) < 4097);
                }
                const bool close = g.reg(at);
                copy(a1, s4);
                copy(a0, s3);
                word(a2, close ? 423 : 302);
                PES6_CALL(0xA28A00, close ? 0xC1E634 : 0xC1E2F0);
                if (close)
                {
                    copy(a1, s2);
                    PES6_BACK(0xC1E2FC);
                }
                return updateOpponent(0xC1E304);
            }

            void scaleRange(int dest)
            {
                auto *f = g.ctx()->f;
                f[1] = ps2::fromInt(int32_t(g.reg(s0)));
                truncate(dest, ps2::mul(f[1], g.read<float>(0x591BEC)));
            }

            Result approach()
            {
                word(s4, heading());
                copy(a0, s3);
                copy(a1, s0);
                copy(a3, s1);
                copy(a2, s4);
                PES6_CALL(0xC1F280, 0xC1E320);
                word(v0, g.read<uint32_t>(player() + 88));
                scaleRange(s5);
                word(at, int64_t(g.reg64(v0)) < int64_t(g.reg64(s5)));
                if (g.reg(at) || int64_t(g.reg64(s5)) < 0) copy(s5, v0);
                word(at, int64_t(g.reg64(s0)) < 256);
                if (g.reg(at))
                {
                    word(a0, heading());
                    copy(a1, s1);
                    PES6_CALL(0x9B30B0, 0xC1E374);
                    word(v0, g.reg(v0) & 65535);
                    word(at, g.reg(v0) < 22);
                    if (g.reg(at)) word(s5, 3200);
                }
                copy(a2, s4);
                copy(a3, s5);
                copy(a0, s3);
                copy(a1, s1);
                copy(t0, s0);
                PES6_CALL(0xC20600, 0xC1E3A0);
                return updateOpponent(0xC1E3B4);
            }

            Result savedTarget(bool moving)
            {
                project();
                if (moving)
                {
                    if (!measure(true)) return Result::Resumed;
                    word(a1, g.reg(v0) & 65535);
                    word(v0, 0x590000);
                    word(a2, heading());
                    word(v1, 4);
                    copy(t0, s0);
                    copy(a0, s3);
                    scaleRange(a3);
                    g.write<uint16_t>(player() + 58, 4);
                    PES6_CALL(0xC20600, 0xC1E518);
                }
                else
                {
                    word(v0, ball());
                    word(s0, heading());
                    g.ctx()->f[21] = x();
                    g.ctx()->f[20] = z();
                    copy(a0, s3);
                    PES6_CALL(0xAA3540, 0xC1E400);
                    word(at, int64_t(g.reg64(v0)) < 0x1000001);
                    const bool close = g.reg(at);
                    copy(a1, s0);
                    copy(a0, s3);
                    word(a2, close ? 423 : 302);
                    PES6_CALL(0xA28A00, close ? 0xC1E438 : 0xC1E424);
                }
                return clampTarget();
            }

            Result recover()
            {
                copy(a0, s3);
                word(a1, 0);
                PES6_CALL(0x979270, 0xC1E54C);
                if (g.reg64(v0))
                {
                    word(a1, heading());
                    copy(a0, s3);
                    word(a2, 447);
                    PES6_CALL(0xA28A00, 0xC1E564);
                    return clampTarget();
                }
                copy(a0, s3);
                PES6_CALL(0x98F530, 0xC1E574);
                if (g.reg64(v0))
                {
                    copy(a0, s3);
                    PES6_CALL(0x96D040, 0xC1E644);
                    if (g.reg64(v0))
                    {
                        copy(a0, s3);
                        PES6_CALL(0xC565C0, 0xC1E654);
                        word(at, int64_t(g.reg64(v0)) < 6145);
                        if (!g.reg(at)) word(v0, 6144);
                        copy(a0, s3);
                        copy(a1, v0);
                        word(a2, 0);
                        PES6_CALL(0xC56570, 0xC1E674);
                        save(goalX, x());
                        save(goalZ, z());
                    }
                    PES6_BACK(0xC1E584);
                }
                word(a0, coord(goalX));
                word(v1, coord(goalZ));
                g.ctx()->f[21] = ps2::fromInt(coord(goalX));
                g.ctx()->f[20] = ps2::fromInt(coord(goalZ));
                return clampTarget();
            }

            Result run()
            {
                if (!enter()) return Result::Declined;
                for (int i = 0; i < 4; ++i) g.write(g.sp() + 4 * i, g.ctx()->f[20 + i]);
                copy(s3, a0);
                word(a0, g.read<uint8_t>(player()));
                const bool keeper = g.reg(a0) == 1 || g.reg(a0) == 12;
                if (keeper)
                {
                    word(v1, g.read<uint8_t>(player() + 16));
                    if (g.reg(v1)) PES6_BACK(0xC1E060);
                }
                if (!keeper || g.reg(v1))
                {
                    word(v1, 7);
                    g.write<uint8_t>(player() + 22, 7);
                    g.write<uint16_t>(player() + 24, 0);
                    return done();
                }
                copy(a0, s3);
                PES6_CALL(0xC1EFF0, 0xC1E07C);
                copy(s4, v0);
                if (g.reg64(s4))
                {
                    project();
                    PES6_BACK(0xC1E090);
                }
                copy(a0, s3);
                copy(a1, s4);
                PES6_CALL(0xC1E6E0, 0xC1E094);
                if (g.reg64(v0)) return done();
                copy(a0, s3);
                word(a1, 1);
                PES6_CALL(0x27A600, 0xC1E0DC);
                g.write<uint8_t>(player() + 102, 1);
                const auto side = g.read<uint8_t>(player() + offsetof(MatchPlayer, side));
                const auto opponent = g.read<uint8_t>(0x591E4F + 2 * (side ^ 1));
                if (opponent != 255)
                {
                    g.ctx()->lo = opponent / 23;
                    g.ctx()->hi = opponent % 23;
                }
                word(v1, (opponent == 255 ? 1u : opponent % 23) * sizeof(MatchPlayer));
                word(v0, 0x58E5B0);
                word(s2, g.reg(v0) + g.reg(v1));
                copy(a0, s3);
                word(a1, -100);
                PES6_CALL(0xA99360, 0xC1E13C);
                if (!measure(false)) return Result::Resumed;
                word(s1, g.reg(v0) & 65535);
                const auto mode = g.read<uint8_t>(player() + 0x45);
                word(v1, mode);
                word(v0, mode);
                switch (mode)
                {
                case 145: return recover();
                case 144:
                    word(a2, heading());
                    word(v0, 6);
                    copy(a1, s1);
                    copy(t0, s0);
                    copy(a0, s3);
                    word(a3, 1664);
                    g.write<uint16_t>(player() + 58, 6);
                    PES6_CALL(0xC20600, 0xC1E53C);
                    return clampTarget();
                case 129: case 128: return savedTarget(mode == 129);
                case 3: return approach();
                case 2: return track();
                default:
                    word(v0, 1);
                    g.write<uint8_t>(player() + 0x45, 1);
                    for (auto off : {144, 244, 228}) g.write<uint32_t>(player() + off, 0);
                    [[fallthrough]];
                case 1:
                    copy(a0, s3);
                    copy(a1, s1);
                    copy(a2, s0);
                    PES6_CALL(0xC1F8F0, 0xC1E22C);
                    return updateOpponent(0xC1E240);
                }
            }
        };

        // C1E010. Position the keeper relative to the ball or a saved point,
        // select a movement mode and clamp the target along the goal axis.
        Result positionKeeper(Guest &g)
        {
            return KeeperPosition{{g, 6, 16}}.run();
        }

        // 906220. Height of each side's defensive line. Team and side are
        // different indices. Compare positions in the direction of attack
        // (f20 is the goal sign), store them in world coordinates.
        struct DefensiveLine : State
        {
            static constexpr uint32_t lines = 0xCB530E, anchors = 0xCB5312;
            static constexpr uint32_t forward = 0x591E80, rear = 0x591E90;
            float *f = g.ctx()->f;
            uint32_t ball() const { return g.read<uint32_t>(g.reg(gp) - 32252); }
            uint32_t byte(uint32_t address) const { return g.read<uint8_t>(address); }
            uint32_t team(int reg) const { return byte(g.reg(reg) + offsetof(MatchPlayer, team)); }
            uint32_t side(int reg) const { return byte(g.reg(reg) + offsetof(MatchPlayer, side)); }
            int16_t sign(int reg) const { return g.read<int16_t>(g.reg(reg) + offsetof(MatchPlayer, goalDirection)); }
            int32_t integer(int reg) const { return int32_t(g.reg(reg)); }
            float oriented(float n) const { return ps2::mul(n, f[20]); }
            bool le(float x, float y) { return condition(FPU_C_OLE_S(x, y)); }
            bool lt(float x, float y) { return condition(FPU_C_OLT_S(x, y)); }
            void bits(int dest, uint32_t n) { f[dest] = std::bit_cast<float>(n); }
            void convert(int reg, float n)
            {
                word(reg, FPU_CVT_W_S(n));
                bits(0, g.reg(reg));
            }
            void accumulate(float n) { FPU_SET_ACC(g.ctx(), ps2::add(0.0f, n)); }
            void offset(float n)
            {
                accumulate(f[24]);
                f[24] = ps2::sub(g.ctx()->f_acc, oriented(n));
            }
            void absolute(int reg)
            {
                if (integer(reg) < 0) word(reg, 0u - g.reg(reg));
            }

            // Ignore small movements (at most 1024). An absent set-piece
            // coordinate selects the ball's floating point position.
            bool anchor()
            {
                word(a1, g.read<uint32_t>(0x591F38));
                const bool live = g.reg(a1) == 32767;
                if (live) f[22] = g.read<float>(ball() + 16);
                word(a0, anchors + 2 * side(s2));
                word(v1, g.read<int16_t>(g.reg(a0)));
                if (live) convert(v0, ps2::sub(ps2::fromInt(integer(v1)), f[22]));
                else word(v0, g.reg(v1) - g.reg(a1));
                absolute(v0);
                word(at, integer(v0) < 1025);
                if (g.reg(at))
                {
                    bits(0, g.reg(v1));
                    f[22] = ps2::fromInt(integer(v1));
                    if (!live) return true;
                }
                else
                {
                    if (!live) f[22] = ps2::fromInt(integer(a1));
                    convert(v0, f[22]);
                    g.write<uint16_t>(g.reg(a0), g.reg(v0));
                }
                return !g.backEdge(0x9062B0);
            }

            bool tactic(int reg, uint32_t site)
            {
                const auto row = 360 * team(reg);
                word(v1, byte(0x5A216F + row));
                word(a1, byte(0x5A2183 + row));
                word(v0, g.reg(v1) + 33);
                word(a0, g.reg(v0) & 255);
                return g.call(0x290B80, site);
            }

            bool otherLine()
            {
                word(a0, byte(g.reg(s2)));
                if (!g.call(0xAFBA70, 0x9062B0)) return false;
                word(v1, g.reg(v0) & 255);
                word(v0, 255);
                if (g.reg(v1) == 255) word(a0, 1);
                else
                {
                    word(a0, byte(g.reg(s2)));
                    if (!g.call(0xAFBA70, 0x9062C8)) return false;
                    const auto id = g.reg(v0) & 255;
                    g.ctx()->lo = id / 23;
                    g.ctx()->hi = id % 23;
                    word(a0, id % 23);
                }
                word(s1, 0x58E5B0 + g.reg(a0) * sizeof(MatchPlayer));
                f[20] = ps2::fromInt(sign(s1));
                const auto index = side(s1);
                const auto line = lines + 2 * index;
                convert(v0, g.read<float>(rear + 4 * index));
                g.write<uint16_t>(line, g.reg(v0));
                const auto start = g.read<int16_t>(line);
                f[1] = ps2::fromInt(std::abs(int(start)));
                bits(0, 0x462E6400);
                if (!le(f[1], f[0]))
                {
                    f[1] = start < 0 ? -1.0f : 1.0f;
                    convert(v0, ps2::mul(f[0], f[1]));
                    g.write<uint16_t>(line, g.reg(v0));
                }
                f[1] = g.read<float>(forward + 4 * index);
                convert(s0, ps2::sub(f[1], ps2::fromInt(g.read<int16_t>(line))));
                absolute(s0);
                if (!tactic(s1, 0x906470)) return false;
                word(a0, (g.reg(v0) & 255) * 32);
                f[2] = ps2::fromInt(integer(a0));
                word(v1, 0x46526400);
                bits(1, g.reg(v1));
                f[0] = ps2::fromInt(integer(s0));
                f[1] = ps2::sub(f[1], f[2]);
                if (!le(f[0], f[1]))
                {
                    word(s0, side(s1));
                    if (!tactic(s1, 0x906E70)) return false;
                    bits(0, 0x46526400);
                    f[1] = ps2::fromInt((g.reg(v0) & 255) * 32);
                    f[2] = ps2::sub(f[0], f[1]);
                    word(a1, forward + 4 * g.reg(s0));
                    word(v1, lines + 2 * g.reg(s0));
                    f[1] = g.read<float>(g.reg(a1));
                    accumulate(f[1]);
                    convert(a0, ps2::sub(g.ctx()->f_acc, oriented(f[2])));
                    g.write<uint16_t>(g.reg(v1), g.reg(a0));
                    if (g.backEdge(0x9064B0)) return false;
                }
                word(a0, lines + 2 * side(s1));
                word(v1, g.read<int16_t>(g.reg(a0)));
                f[0] = 0.0f;
                f[1] = oriented(ps2::fromInt(integer(v1)));
                if (le(f[1], f[0])) return true;
                g.write<uint16_t>(g.reg(a0), 0);
                return !g.backEdge(0x9064E8);
            }

            // f21 = signed anchor, f23 = separation limit, f24 = candidate.
            bool separation()
            {
                word(v1, sign(s2));
                bits(1, g.reg(v1));
                f[20] = ps2::fromInt(integer(v1));
                f[21] = oriented(f[22]);
                f[0] = 0;
                if (!lt(f[21], f[0]))
                {
                    convert(v1, f[22]);
                    absolute(v1);
                    word(a1, integer(v1) / 2);
                    word(a0, g.reg(a1) - 2560);
                    f[0] = ps2::fromInt(integer(a0));
                    f[24] = oriented(f[0]);
                    f[23] = 4096.0f;
                    return true;
                }
                convert(a0, f[22]);
                const int32_t magnitude = integer(a0) < 0 ? int32_t(0u - g.reg(a0)) : integer(a0);
                f[0] = ps2::fromInt(-2560 - magnitude / 2);
                f[24] = oriented(f[0]);
                word(v1, side(s2));
                const auto id = byte(0x591EE8 + g.reg(v1));
                if (id != 255)
                {
                    g.ctx()->lo = id / 23;
                    g.ctx()->hi = id % 23;
                }
                word(a3, id == 255 ? 1 : id % 23);
                word(a2, 0x58E5B0 + g.reg(a3) * sizeof(MatchPlayer));
                word(a1, byte(g.reg(a2) + 16));
                word(at, g.reg(a1) < 8);
                bool useBall = false;
                if (!g.reg(at))
                {
                    word(a2, byte(g.reg(a2) + 22));
                    word(a1, 7);
                    if (g.reg(a2) == 7)
                    {
                        word(a1, byte(0x591E4C));
                        word(at, g.reg(a1) > 0 && g.reg(a1) < 23);
                        useBall = g.reg(at);
                        if (!useBall)
                        {
                            word(a2, g.read<uint16_t>(ball() + 0x84));
                            word(a1, 1);
                            useBall = g.reg(a2) == 1;
                            if (useBall && g.backEdge(0x9065DC)) return false;
                        }
                    }
                }
                if (useBall)
                {
                    word(a1, 0x591EE0 + 4 * g.reg(v1));
                    word(v1, ball());
                    f[1] = oriented(g.read<float>(g.reg(a1)));
                    f[0] = oriented(g.read<float>(g.reg(v1) + 16));
                    if (lt(f[1], f[0]))
                    {
                        product(0x55555556, magnitude);
                        word(a1, uint32_t(magnitude) >> 31);
                        word(a0, magnitude / 3);
                        word(v1, 4096 - g.reg(a0));
                        bits(0, g.reg(v1));
                        f[23] = ps2::fromInt(integer(v1));
                        return true;
                    }
                }
                word(a0, magnitude);
                word(a1, magnitude / 4);
                word(v1, 4096 - g.reg(a1));
                bits(0, g.reg(v1));
                f[23] = ps2::fromInt(integer(v1));
                return !g.backEdge(0x9066A4);
            }

            bool phaseLimit()
            {
                word(a0, 255);
                if (!g.call(0x98ED30, 0x906F38)) return false;
                word(v1, g.reg(v0) & 255);
                word(at, g.reg(v1) < 6);
                if (!g.reg(at)) return !g.backEdge(0x906B30);
                word(a0, 0x92E240);
                word(v1, g.read<uint32_t>(g.reg(a0) + 4 * g.reg(v1)));
                uint32_t first, second, call;
                switch (g.reg(v1))
                {
                case 0x9068D0: first = second = 0x46266400; call = 0x90698C; break;
                case 0x90699C: first = second = 0x46106400; call = 0x906A58; break;
                case 0x906A68: first = 0x46106400; second = 0x46086400; call = 0x906B24; break;
                case 0x906B30: return true;
                default: return false; // table validated before entry
                }
                const auto below = [&](float n, uint32_t bound) {
                    convert(v1, n);
                    absolute(v1);
                    f[1] = ps2::fromInt(integer(v1));
                    word(v1, bound);
                    bits(0, bound);
                    return le(f[1], f[0]);
                };
                if (below(f[24], first)) return true;
                word(a0, 4 * side(s2));
                f[13] = g.read<float>(rear + g.reg(a0));
                if (below(f[13], second)) return true;
                word(v1, second | 0x80000000u);
                word(v0, 0x40A00000);
                bits(0, g.reg(v1));
                f[14] = 5.0f;
                f[12] = oriented(f[0]);
                if (!g.call(0x983610, call)) return false;
                f[24] = f[0];
                return true;
            }

            bool openPlay()
            {
                // Bias by the tactics setting and the team attribute. The
                // CPU handoff path uses two thirds of the normal attribute.
                const auto level = byte(0x591EEE + team(s2));
                if (level == 0) offset(3072.0f);
                if (level == 1) offset(1024.0f);
                if (level == 3 || level == 4)
                {
                    accumulate(f[24]);
                    f[24] = ps2::add(g.ctx()->f_acc, oriented(level == 3 ? 512.0f : 1024.0f));
                }
                f[0] = 0;
                f[1] = 2000.0f;
                offset(f[1]);
                if (!tactic(s2, 0x9067EC)) return false;
                word(a0, g.reg(v0) & 255);
                if (byte(g.reg(s2) + 0x24) == 1)
                {
                    word(at, byte(0x591BBC) < 3);
                    if (g.reg(at))
                    {
                        product(0x55555556, g.reg(a0) * 2);
                        word(a0, g.reg(a0) * 2 / 3);
                    }
                }
                word(v0, 40 * (100u - g.reg(a0)));
                f[0] = ps2::fromInt(integer(v0));
                f[2] = 0;
                offset(f[0]);
                f[0] = oriented(f[24]);
                f[1] = ps2::sub(f[21], f[23]);
                if (lt(f[1], f[0]))
                {
                    accumulate(f[22]);
                    f[24] = ps2::sub(g.ctx()->f_acc, oriented(f[23]));
                }
                word(v1, 4 * side(s2));
                word(v0, rear + g.reg(v1));
                f[1] = oriented(f[24]);
                f[13] = g.read<float>(g.reg(v0));
                f[0] = oriented(f[13]);
                if (!le(f[1], f[0]))
                {
                    word(v0, 0x40000000);
                    f[14] = 2.0f;
                    f[12] = f[24];
                    if (!g.call(0x983610, 0x9068C0)) return false;
                    f[24] = f[0];
                }
                if (!phaseLimit()) return false;
                word(t1, side(s2));
                word(a1, 4 * (g.reg(t1) ^ 1));
                word(a0, forward + g.reg(a1));
                f[3] = g.read<float>(g.reg(a0));
                f[2] = g.read<float>(ball() + 16);
                if (lt(oriented(f[2]), oriented(f[3]))) f[3] = f[2];
                f[1] = 4096.0f;
                f[2] = oriented(f[24]);
                f[0] = ps2::sub(oriented(f[3]), f[1]);
                if (lt(f[2], f[0]))
                {
                    accumulate(f[3]);
                    f[24] = ps2::sub(g.ctx()->f_acc, oriented(f[1]));
                }
                return true;
            }

            void restart()
            {
                if (g.reg(v1) == 1) offset(512.0f);
                word(t1, side(s2));
                word(t0, team(s2));
                word(a3, 0x591EEE);
                word(a2, 4);
                word(a0, byte(g.reg(a3) + g.reg(t0)));
                word(v1, (4u - g.reg(a0)) * 512);
                f[2] = g.read<float>(rear + 4 * g.reg(t1));
                f[3] = ps2::fromInt(integer(v1));
                accumulate(f[24]);
                FPU_SET_ACC(g.ctx(), ps2::sub(g.ctx()->f_acc, oriented(f[3])));
                f[1] = ps2::add(g.ctx()->f_acc, ps2::mul(3.0f, f[2]));
                f[24] = g.fdiv(f[1], 4.0f);
            }

            void smooth()
            {
                // Advancing takes one eighth of the difference, retreating
                // one quarter. Clamp again after integer conversion.
                f[0] = 0;
                f[1] = oriented(f[24]);
                if (!le(f[1], f[0])) f[24] = 0;
                word(a1, lines + 2 * g.reg(t1));
                const int old = g.read<int16_t>(g.reg(a1));
                const int weight = lt(oriented(ps2::fromInt(old)), oriented(f[24])) ? 7 : 3;
                f[1] = ps2::add(f[24], ps2::fromInt(weight * old));
                convert(v1, g.fdiv(f[1], float(weight + 1)));
                g.write<uint16_t>(g.reg(a1), g.reg(v1));
                word(a1, lines + 2 * side(s2));
                word(a0, g.read<int16_t>(g.reg(a1)));
                f[1] = ps2::fromInt(std::abs(integer(a0)));
                word(v1, 0x463A6400);
                bits(0, g.reg(v1));
                if (!le(f[1], f[0]))
                {
                    f[1] = integer(a0) < 0 ? -1.0f : 1.0f;
                    convert(v1, ps2::mul(f[0], f[1]));
                    g.write<uint16_t>(g.reg(a1), g.reg(v1));
                }
            }

            Result run()
            {
                // A different overlay may have a different phase jump table.
                for (uint32_t i = 0; i < 6; ++i)
                    switch (g.read<uint32_t>(0x92E240 + i * 4))
                    {
                    case 0x9068D0: case 0x90699C: case 0x906A68: case 0x906B30: break;
                    default: return Result::Declined;
                    }
                if (!enter()) return Result::Declined;
                for (int i = 0; i < 5; ++i) g.write(g.sp() + 4 * i, f[20 + i]);
                word(a0, 1);
                PES6_CALL(0x98EC40, 0x906248);
                copy(s2, v0);
                if (!anchor() || !otherLine() || !separation()) return Result::Resumed;
                f[0] = 768.0f;
                if (lt(f[23], f[0])) f[23] = f[0];
                word(v1, byte(0x591F24));
                word(a1, 1);
                if (g.reg(v1)) restart();
                else if (!openPlay()) return Result::Resumed;
                smooth();
                for (int i = 0; i < 5; ++i) f[20 + i] = g.read<float>(g.sp() + 4 * i);
                return finish(0x906F90);
            }
        };

        // 906220. Adjust the two defensive lines for tactics and team phase,
        // smooth the moving side's target and limit its distance from halfway.
        Result updateDefensiveLine(Guest &g)
        {
            return DefensiveLine{{g, 3, 32}}.run();
        }

        // 290C00. Apply the selected 82-byte formation to eleven players.
        // Marking is relative to the opposing side. FF clears the assignment.
        Result assignFormation(Guest &g)
        {
            State r{g};
            constexpr uint32_t first = 0x58E7F0, second = 0x5900B0, formations = 0x5A2020;
            const auto team = g.reg(a0);
            if (team > 1) return Result::Declined;
            const auto row = formations + 360 * team;
            r.word(a1, g.read<uint8_t>(first + offsetof(MatchPlayer, team)) == team ? first : second);
            r.word(a0, 360 * team);
            r.word(a3, 255);
            r.word(t3, row + 82u * g.read<uint8_t>(row + 1));
            for (unsigned i = 0; i < 11; ++i)
            {
                const auto src = g.reg(t3) + i, player = g.reg(a1);
                r.word(v1, i);
                r.word(t2, g.read<uint8_t>(src + 39));
                r.word(t1, g.read<uint8_t>(src + 50));
                r.word(a2, g.read<uint8_t>(src + 61));
                g.write<uint8_t>(player + 508, g.reg(t2));
                g.write<uint8_t>(player + 509, g.reg(t1));
                r.word(t0, g.read<uint8_t>(src + 72));
                g.write<uint8_t>(player + 472, g.reg(a2));
                if (g.reg(t0) == 255)
                {
                    g.write<uint8_t>(player + 471, 0);
                    PES6_BACK(0x290CA8);
                }
                else
                {
                    r.word(at, g.read<uint8_t>(player) < 12);
                    g.write<uint8_t>(player + 471, g.reg(t0) + (g.reg(at) ? 12 : 1));
                }
                r.word(v1, i + 1);
                r.word(a2, i + 1 < 11);
                r.word(a1, player + sizeof(MatchPlayer));
                if (i + 1 < 11) PES6_BACK(0x290C60);
            }
            // The final four settings are read in order from the active row.
            const auto selected = g.read<uint8_t>(row + 1);
            const auto settings = row + 84 + 82u * selected;
            r.word(t4, row + 84);
            r.word(t6, selected);
            r.word(t5, 5u * selected);
            r.word(t2, row + 85);
            r.word(t0, row + 86);
            r.word(a2, row + 87);
            r.word(a3, row + 357);
            r.word(a0, row + 358);
            r.word(t3, selected);
            r.word(t1, selected);
            r.word(a1, selected);
            for (int i = 0; i < 4; ++i)
            {
                r.word(v1, g.read<uint8_t>(settings + i));
                g.write<uint8_t>(row + 355 + i, g.reg(v1));
            }
            return r.leaf(0x290DC0);
        }

        // 984E90. Refresh manual strategy inputs once per frame. Replay ticks
        // can reapply the two formations without polling the pads.
        struct Strategies : State
        {
            uint32_t byte(uint32_t address) const { return g.read<uint8_t>(address); }

            bool pads()
            {
                word(s0, 0x592800);
                word(s1, 0);
                for (;;)
                {
                    copy(a0, s1);
                    if (!g.call(0x2C7BF0, 0x984FF4)) return false;
                    word(v1, g.reg(v0) & 255);
                    word(v0, 2);
                    if (g.reg(v1) != 2)
                    {
                        word(a0, byte(g.reg(s0) + 347));
                        word(at, g.reg(a0) < 8);
                        if (g.reg(at))
                        {
                            word(a1, g.reg(s1) & 255);
                            if (!g.call(0x9850D0, 0x98501C)) return false;
                        }
                        else if (!cursors()) return false;
                    }
                    word(s1, g.reg(s1) + 1);
                    word(v0, g.reg(s1) < 2);
                    word(s0, g.reg(s0) + 1);
                    if (!g.reg(v0)) return !g.backEdge(0x984EDC);
                    if (g.backEdge(0x984FF4)) return false;
                }
            }

            bool cursors()
            {
                copy(a0, s1);
                if (!g.call(0x2C7D30, 0x985040)) return false;
                if (!g.reg64(v0))
                {
                    word(s2, 0x592800);
                    word(s3, 0);
                    for (;;)
                    {
                        word(a0, byte(g.reg(s2)));
                        word(at, g.reg(a0) < 8);
                        if (g.reg(at))
                        {
                            word(v0, byte(g.reg(s2) + 1));
                            if (g.reg(v0) == g.reg(s1))
                            {
                                word(a1, g.reg(s1) & 255);
                                if (!g.call(0x9850D0, 0x98507C)) return false;
                            }
                        }
                        word(s3, g.reg(s3) + 1);
                        word(v0, g.reg(s3) < 8);
                        word(s2, g.reg(s2) + 40);
                        if (!g.reg(v0)) break;
                        if (g.backEdge(0x985060)) return false;
                    }
                }
                return !g.backEdge(0x985028);
            }

            bool buttons()
            {
                word(a0, byte(g.reg(s1) + 242));
                word(a2, 0);
                word(v1, 1);
                for (uint32_t i = 0; i < 4; ++i)
                {
                    word(a1, g.reg(s2) + 31 + i);
                    g.write<uint8_t>(g.reg(a1), 0);
                    if (g.reg(a0) & (1u << i))
                    {
                        word(v0, byte(g.reg(s0) + 336 + i));
                        g.write<uint8_t>(g.reg(a1), g.reg(v0));
                        if (g.backEdge(0x984F28)) return false;
                    }
                    word(a2, i + 1);
                    word(v0, i < 3);
                    if (i < 3 && g.backEdge(0x984F08)) return false;
                }
                return true;
            }

            bool select(unsigned formation)
            {
                word(v1, formation);
                word(a0, formation + 9);
                for (uint32_t i = 0; i < 4; ++i)
                {
                    if (byte(g.reg(s2) + 31 + i) == g.reg(a0) && byte(g.reg(s0) + 7 + formation * 82))
                        g.write<uint8_t>(g.reg(s0) + 1, formation);
                    word(a1, i + 1);
                    word(v0, i < 3);
                    if (i < 3 && g.backEdge(formation == 2 ? 0x984F48 : 0x984F88)) return false;
                }
                return true;
            }

            Result run()
            {
                if (!enter()) return Result::Declined;
                PES6_CALL(0x2DCA30, 0x984EA4);
                bool poll = !g.reg64(v0);
                if (!poll)
                {
                    PES6_CALL(0x2DCA50, 0x984ECC);
                    poll = g.reg64(v0) != 0;
                    if (poll) PES6_BACK(0x984EB4);
                }
                if (poll)
                {
                    word(v1, byte(0x591DD9));
                    if (g.reg(v1)) return finish(0x9850C4);
                    if (!pads()) return Result::Resumed;
                }
                word(s2, 0xCB52A0);
                word(s1, 0x591E00);
                word(s0, 0x5A2020);
                word(s3, 0);
                for (;;)
                {
                    if (!buttons()) return Result::Resumed;
                    g.write<uint8_t>(g.reg(s0) + 1, 0);
                    // Strategy 10 takes priority over 11 when both are set.
                    if (!select(2) || !select(1)) return Result::Resumed;
                    copy(a0, s3);
                    PES6_CALL(0x290C00, 0x984FB8);
                    word(s3, g.reg(s3) + 1);
                    word(s2, g.reg(s2) + 4);
                    word(v0, g.reg(s3) < 2);
                    word(s1, g.reg(s1) + 1);
                    word(s0, g.reg(s0) + 360);
                    if (!g.reg(v0)) break;
                    PES6_BACK(0x984EF8);
                }
                PES6_CALL(0x99D5E0, 0x984FD8);
                return finish(0x9850C4);
            }
        };

        // 984E90. Poll strategy buttons, choose a formation for each team,
        // apply the corresponding assignments and refresh the match state.
        Result updateStrategies(Guest &g)
        {
            return Strategies{{g, 4}}.run();
        }

        // 99F490. Sample alternate actors on successive ticks. The second pass
        // refreshes every position even if no foot made contact. The two
        // effect emitters and the random draw stay in their original callees.
        struct FootContacts : State
        {
            static constexpr uint32_t previous = 0x59238C;
            float *f = g.ctx()->f;
            uint32_t actor() const { return g.read<uint32_t>(g.reg(s1) + 4); }
            uint32_t byte(uint32_t p) const { return g.read<uint8_t>(p); }
            float sample(uint32_t offset) const { return g.read<float>(g.sp() + offset); }
            float old(uint32_t offset) const { return g.read<float>(g.reg(s3) + offset); }
            void put(uint32_t offset, float n) { g.write(g.sp() + offset, n); }
            void truncate(int reg, int dest, float n)
            {
                const auto t = ps2::truncToInt(n);
                f[dest] = std::bit_cast<float>(t);
                word(reg, t);
            }

            // Stack vectors at +208, +240 and +256 hold the pose position,
            // displacement and contact origin. Preserve both EE multiply forms.
            bool moved()
            {
                word(v0, g.sp() + 216);
                f[3] = sample(208);
                f[2] = ps2::sub(f[3], old(0));
                truncate(v0, 1, f[2]);
                truncate(v1, 0, ps2::sub(sample(216), old(8)));
                const int64_t dx = int32_t(g.reg(v0));
                const uint64_t dz = g.reg(v1);
                const uint64_t d2 = uint64_t(dx * dx) + dz * dz;
                g.ctx()->lo = int32_t(d2);
                g.ctx()->hi = int32_t(d2 >> 32);
                word(v0, d2);
                if (g.reg(s4)) return g.reg(v0) != 0;
                word(at, g.reg64(v0) < 577);
                return !g.reg(at);
            }

            bool inStep()
            {
                word(a1, actor());
                word(s0, 0);
                word(a0, g.read<uint32_t>(g.reg(a1) + 4));
                word(v0, byte(g.reg(a0)) & 1);
                word(s5, 0);
                if (g.reg(v0))
                {
                    word(s5, 1);
                    return !g.backEdge(0x99F6E0);
                }
                word(v1, byte(g.reg(a0) + 13) >> 1);
                word(v0, g.reg(v1) == 2 ? 2 : 1);
                word(a2, g.reg(v1) <= 2);
                if (!g.reg(a2)) return true;
                f[1] = g.read<float>(g.reg(a1) + 56);
                word(v0, byte(g.reg(a0) + 1) * 2);
                f[0] = ps2::fromInt(g.reg(v0));
                if (condition(FPU_C_OLT_S(f[1], f[0]))) return true;
                word(v0, byte(g.reg(a0) + 2) * 2);
                f[0] = ps2::fromInt(g.reg(v0));
                if (!condition(FPU_C_OLE_S(f[1], f[0]))) return true;
                copy(a0, s1);
                if (!g.call(0x270500, 0x99F6AC)) return false;
                g.write128(g.sp() + 176, g.reg128(v0));
                copy(a0, s1);
                if (!g.call(0x2704D0, 0x99F6B8)) return false;
                SET_GPR_VEC(g.ctx(), a0, g.read<__m128i>(g.sp() + 176));
                copy(a1, v0);
                if (!g.call(0x9B30B0, 0x99F6C4)) return false;
                word(v0, g.reg(v0) & 65535);
                word(at, g.reg(v0) < 9);
                if (g.reg(at)) word(s5, 1);
                return true;
            }

            bool step()
            {
                word(a0, actor());
                if (!g.call(0x207920, 0x99F928)) return false;
                word(v1, g.reg(v0) & 65535);
                word(at, g.reg(v1) < 9800);
                word(a0, 0);
                if (g.reg(at)) word(at, g.reg(v1) < 201);
                if (g.reg(v1) >= 9800 || g.reg(v1) < 201)
                {
                    word(a0, 1);
                    if (g.backEdge(0x99F968)) return false;
                }
                else
                {
                    word(v0, g.reg(v1) < 4800);
                    if (g.reg(v0)) return true;
                    word(at, g.reg(v1) < 5201);
                    if (!g.reg(at)) return true;
                }
                word(a0, 100);
                if (!g.call(0x151EA0, 0x99F970)) return false;
                word(v0, g.reg(v0) & 65535);
                word(at, g.reg(v0) < 66);
                if (!g.reg(at)) return !g.backEdge(0x99F830);
                copy(a0, s1);
                word(s0, 1);
                if (!g.call(0x270500, 0x99F98C)) return false;
                word(v0, (g.reg(v0) & 65535) + 32768);
                word(a1, 32);
                word(s5, g.reg(v0) & 65535);
                copy(a0, s5);
                if (!g.call(0xBBB990, 0x99F9A8)) return false;
                f[1] = ps2::fromInt(int32_t(g.reg(v0)));
                word(v1, g.sp() + 260);
                put(260, 0);
                copy(a0, s5);
                word(a1, 32);
                f[0] = ps2::add(sample(208), f[1]);
                put(256, f[0]);
                if (!g.call(0xBBB9C0, 0x99F9D0)) return false;
                f[5] = sample(216);
                put(264, ps2::add(f[5], ps2::fromInt(int32_t(g.reg(v0)))));
                word(v0, g.sp() + 212);
                f[4] = old(0);
                f[2] = old(4);
                f[3] = ps2::sub(f[4], sample(208));
                f[1] = ps2::sub(f[2], sample(212));
                f[0] = ps2::sub(old(8), f[5]);
                put(240, f[3]);
                put(244, f[1]);
                put(248, f[0]);
                return !g.backEdge(0x99F830);
            }

            bool clipContact()
            {
                word(a0, actor());
                word(v0, g.read<uint32_t>(g.reg(a0) + 4));
                word(a1, byte(g.reg(v0) + 2));
                if (!g.reg(a1)) return true;
                word(v1, byte(g.reg(v0) + 13) >> 1);
                const auto kind = g.reg(v1);
                const bool bone = kind == 3 || kind == 4;
                if (!bone && kind != 10 && kind != 5)
                {
                    word(v0, 5);
                    return true;
                }
                copy(v0, a1);
                word(a1, 2 * g.reg(v0));
                if (!g.call(0x207D80, bone ? 0x99F7B4 : 0x99F74C)) return false;
                if (!g.reg64(v0)) return true;
                word(s0, 1);
                if (bone)
                {
                    word(v0, byte(actor() + 45));
                    const bool mirror = g.reg(v0);
                    copy(a0, s1);
                    word(a1, mirror ? 13 : 12);
                    if (!g.call(0x27D0B0, mirror ? 0x99F7D8 : 0x99F7EC)) return false;
                    word(v1, 0x41800000);
                    f[1] = g.read<float>(0x591E6C);
                    f[0] = g.read<float>(0x591E74);
                    put(240, 0);
                    put(244, 16.0f);
                    put(248, 0);
                    put(256, f[1]);
                    put(264, f[0]);
                }
                else
                {
                    f[5] = sample(208);
                    f[4] = sample(216);
                    f[3] = ps2::sub(old(0), f[5]);
                    f[2] = old(4);
                    f[1] = ps2::sub(f[2], sample(212));
                    f[0] = ps2::sub(old(8), f[4]);
                    put(256, f[5]);
                    put(264, f[4]);
                    put(240, f[3]);
                    put(244, f[1]);
                    put(248, f[0]);
                }
                word(v0, g.sp() + 264);
                put(260, 0);
                return true;
            }

            bool emit()
            {
                if (!g.reg(s4))
                {
                    word(a0, g.sp() + 256);
                    word(a1, g.sp() + 240);
                    return g.call(0x186430, 0x99F844);
                }
                word(v0, 0x44000000);
                f[12] = 512.0f;
                if (!g.call(0x1CD9E0, 0x99F860)) return false;
                word(s0, ps2::truncToInt(f[0]));
                f[2] = sample(244);
                f[0] = sample(240);
                f[1] = sample(248);
                FPU_SET_ACC(g.ctx(), ps2::mul(f[2], f[2]));
                FPU_SET_ACC(g.ctx(), ps2::add(g.ctx()->f_acc, ps2::mul(f[0], f[0])));
                f[12] = ps2::add(g.ctx()->f_acc, ps2::mul(f[1], f[1]));
                if (!g.call(0x1CD9E0, 0x99F884)) return false;
                f[2] = ps2::fromInt(ps2::truncToInt(f[0]));
                f[1] = ps2::fromInt(int32_t(g.reg(s0)));
                f[20] = g.fdiv(f[2], f[1]);
                if (!condition(FPU_C_OLT_S(f[20], 1.5f))) f[20] = 1.5f;
                word(v0, 0x3E4CCCCD);
                f[0] = 0.2f;
                if (condition(FPU_C_OLE_S(f[20], f[0]))) f[20] = f[0];
                word(a0, g.sp() + 224);
                word(a1, g.sp() + 240);
                if (!g.call(0x1CD910, 0x99F8EC)) return false;
                f[12] = f[20];
                word(a0, g.sp() + 256);
                word(a1, g.sp() + 224);
                return g.call(0x186470, 0x99F8FC);
            }

            bool visit()
            {
                word(v1, actor());
                word(v0, byte(g.reg(v1) + 44));
                if (!g.reg(v0)) return true;
                word(v1, byte(g.read<uint32_t>(g.reg(v1)) + 3));
                word(v0, 1);
                if (g.reg(v1) == 1) return true;
                copy(a0, s1);
                word(a1, g.sp() + 208);
                if (!g.call(0x270530, 0x99F540)) return false;
                word(v0, g.sp() + 212);
                f[1] = sample(212);
                f[0] = 0;
                if (condition(FPU_C_OLT_S(f[1], f[0]))) return true;
                word(s3, previous + g.reg(s6));
                word(v1, g.read<uint32_t>(0x591DC4) & 1);
                word(v0, g.reg(s2) & 1);
                if (g.reg(v1) != g.reg(v0) || !moved()) return true;
                if (!inStep()) return false;
                if (g.reg(s5))
                {
                    if (!step()) return false;
                }
                else if (g.reg(s4) && !clipContact()) return false;
                return !g.reg(s0) || emit();
            }

            Result done()
            {
                f[20] = sample(0);
                return finish(0x99FAE0);
            }

            Result run()
            {
                if (!enter()) return Result::Declined;
                put(0, f[20]);
                PES6_CALL(0x17E140, 0x99F4BC);
                if (!g.reg64(v0)) return done();
                PES6_CALL(0x9B45F0, 0x99F4CC);
                word(a0, 1);
                PES6_CALL(0x9E1C90, 0x99F4D4);
                word(a0, g.reg(v0) & 255);
                word(v1, 8);
                if (g.reg(a0) == 8) return done();
                PES6_CALL(0x288580, 0x99F4EC);
                word(s4, g.reg(v0) & 255);
                if (g.reg(s4))
                {
                    PES6_CALL(0x99FAF0, 0x99F910);
                    PES6_BACK(0x99F500);
                }
                word(s1, 0x58E5B0);
                word(s2, 0);
                word(s6, 0);
                word(s7, g.sp() + 244);
                word(fp, g.sp() + 248);
                for (;;)
                {
                    if (!visit()) return Result::Resumed;
                    word(s2, g.reg(s2) + 1);
                    word(v0, g.reg(s2) < 23);
                    word(s6, g.reg(s6) + 12);
                    word(s1, g.reg(s1) + sizeof(MatchPlayer));
                    if (!g.reg(v0)) break;
                    PES6_BACK(0x99F518);
                }
                word(a0, 0x592380);
                PES6_CALL(0x2871C0, 0x99FA48);
                word(s4, 0x58E5B0);
                word(s5, 0);
                word(s3, 0);
                word(s2, g.sp() + 196);
                word(s1, g.sp() + 200);
                for (;;)
                {
                    word(v1, g.reg(s3) + 12);
                    word(v0, 0x591E00 + g.reg(v1));
                    word(s0, previous + g.reg(s3));
                    copy(a0, s4);
                    word(a1, g.sp() + 192);
                    PES6_CALL(0x270530, 0x99FA80);
                    f[2] = sample(192);
                    f[1] = sample(196);
                    f[0] = sample(200);
                    g.write(g.reg(s0), f[2]);
                    g.write(g.reg(s0) + 4, f[1]);
                    g.write(g.reg(s0) + 8, f[0]);
                    word(s5, g.reg(s5) + 1);
                    word(v1, g.reg(s5) < 23);
                    word(s3, g.reg(s3) + 12);
                    word(s4, g.reg(s4) + sizeof(MatchPlayer));
                    if (!g.reg(v1)) break;
                    PES6_BACK(0x99FA68);
                }
                return done();
            }
        };

        // 99F490. Detect animated foot contacts and cache the ball and
        // actor positions used by the next tick's displacement tests.
        Result updateFootsteps(Guest &g)
        {
            return FootContacts{{g, 9, 16, 96}}.run();
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addPlayerSampleRewrites()
    {
        auto sample = [](const char *name, const char *group, uint32_t pc, RewriteFn fn, bool leaf, uint32_t returns) {
            Rewrite r{name, group, pc, fn, leaf, leaf ? 0u : 400000u, leaf ? 0u : 50000u,
                      leaf ? 0u : 8192u, returns, {}};
            r.image = pc == 0x906220 ? "training_free" : pc >= 0x930000 ? "game" : nullptr;
            r.wholeRam = !leaf;
            add(r);
        };
        sample("Pes6Match_UpdateEventTrackers", "eventtick", 0x2BD8C0, trackEvents, false, 0);
        sample("Pes6Ball_ScanPlayerContacts", "ballcontacts", 0x282F80, scanContacts, false, 0);
        sample("Pes6Player_SteerLocomotion", "freesteer", 0x97C490, steerLocomotion, false, 1u << v0);
        sample("Pes6Player_GetControlStatus", "control", 0x997D60, controlStatus, false, 1u << v0);
        sample("Pes6Player_TestBallControlObstruction", "obstruction", 0xB0FA80, approachBlocked, false, 1u << v0);
        sample("Pes6Keeper_Position", "keeperpos", 0xC1E010, positionKeeper, false, 0);
        sample("Pes6Ai_UpdateDefensiveLine", "defline", 0x906220, updateDefensiveLine, false, 0);
        sample("Pes6Ai_UpdateStrategies", "formation", 0x984E90, updateStrategies, false, 0);
        sample("Pes6Ai_ApplyFormationAssignments", "formation", 0x290C00, assignFormation, false, 0);
        sample("Pes6Match_UpdateFootstepEffects", "footsteps", 0x99F490, updateFootsteps, false, 0);
        sample("Pes6Player_RatingAboveThreshold", "tickmath", 0x288670, ratingAbove, true, 1u << v0);
        sample("Pes6Anim_FramesToTicks", "tickmath", 0x2AE670, framesToTicks, true, 1u << v0);
        sample("Pes6Player_UpdateSquadEnergy", "energytick", 0xA99360, updateEnergy, false, 0);
        sample("Pes6Anim_AdvanceMotionFrame", "clipstep", 0x209830, advanceClip, false, 0);
        sample("Pes6Anim_GetBallContactKey", "contactkey", 0x93CD10, contactKey, false, 1u << v0);
        sample("Pes6Ball_CachedInterceptValid", "interceptcache", 0xA14EC0, cachedIntercept, false, 1u << v0);
    }
}
