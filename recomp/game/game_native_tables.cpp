// Fixed match tables, packet reservations and pose streams. The value
// functions below have no dependency on the EE register file.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <algorithm>
#include <array>
#include <bit>

namespace pes6::rewrite
{
    namespace
    {
        using game::guestRead;
        using game::MatchPlayer;
        using game::PadCursor;

        struct Table
        {
            const uint8_t *ram;
            uint32_t base, stride, count;

            template<class Predicate>
            uint32_t first(Predicate matches) const
            {
                for (uint32_t i = 0; i < count; ++i)
                    if (matches(ram, base + i * stride)) return i;
                return count;
            }
        };

        // A miss advances the record pointer once more than it branches.
        bool chargeScan(Guest &g, Table table, uint32_t index)
        {
            const auto edges = std::min(index, table.count - 1);
            if (edges && !g.canCharge(edges)) return false;
            g.backEdges(edges);
            return true;
        }

        Result finish(Guest &g, uint32_t jr)
        {
            g.ctx()->branch_pc = jr;
            g.ctx()->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // 208210. The comparison is against a sign-extended word, not just
        // the low 32 bits of the supplied id.
        Result resourceIndex(Guest &g)
        {
            auto *c = g.ctx();
            const auto gp = GPR_U32(c, 28);
            if (gp < 32420 || !Guest::isPlainRam(gp - 32420, 4)) return Result::Declined;
            const auto root = g.read<uint32_t>(gp - 32420);
            if (!Guest::isPlainRam(root, 0x4828)) return Result::Declined;
            const Table ids{g.rdram(), g.read<uint32_t>(root + 0x4824), 4, 205};
            if (!Guest::isPlainRam(ids.base, ids.count * ids.stride)) return Result::Declined;
            const auto id = GPR_U64(c, 4);
            const auto index = ids.first([id](const uint8_t *ram, uint32_t p) {
                return uint64_t(int64_t(guestRead<int32_t>(ram, p))) == id;
            });
            if (!chargeScan(g, ids, index)) return Result::Declined;
            SET_GPR_U64(c, 2, index);
            SET_GPR_U64(c, 3, index < ids.count ? id : 0);
            SET_GPR_U64(c, 5, ids.base + ids.stride * index);
            return finish(g, 0x208240);
        }

        struct TypeRecord
        {
            uint32_t state;
            uint8_t pad04[12], type, pad11[47];
        };
        static_assert(offsetof(TypeRecord, type) == 16 && sizeof(TypeRecord) == 64);

        // C26720 and 997EB0. Both search for a byte, but the live cursor
        // registers and the extra state check differ.
        template<bool byType>
        Result listed(Guest &g)
        {
            auto *c = g.ctx();
            const auto p = GPR_U32(c, 4);
            if (!Guest::isPlainRam(p, 1)) return Result::Declined;
            const auto key = g.read<uint8_t>(p);
            const Table table = byType ? Table{g.rdram(), 0xCB52A0, sizeof(TypeRecord), 22}
                                       : Table{g.rdram(), game::kPadCursors, sizeof(PadCursor), 8};
            const auto i = table.first([key](const uint8_t *ram, uint32_t row) {
                if constexpr (byType)
                    return guestRead<uint8_t>(ram, row + 0x6BC + offsetof(TypeRecord, type)) == key &&
                           guestRead<uint32_t>(ram, row + 0x6BC) == 2;
                return guestRead<uint8_t>(ram, row + offsetof(PadCursor, player)) == key;
            });
            if (!chargeScan(g, table, i)) return Result::Declined;
            SET_GPR_U64(c, 2, i != table.count);
            SET_GPR_U64(c, 3, byType ? 2 : key);
            SET_GPR_U64(c, 4, byType ? key : table.base + i * table.stride);
            SET_GPR_U64(c, 5, byType ? table.base + i * table.stride : i);
            if constexpr (byType) SET_GPR_U64(c, 6, i);
            return finish(g, byType ? 0xC26774 : 0x997EE4);
        }

        struct ButtonProfile
        {
            uint8_t prefix[15], action[16], tail[5];
        };
        static_assert(sizeof(ButtonProfile) == 36 && offsetof(ButtonProfile, action) == 15);
        constexpr uint32_t sources = 0x3DA360;
        uint64_t remap(const uint8_t *ram, uint32_t mapping, uint64_t input)
        {
            const auto bit = [](uint32_t shift) { return uint64_t(int64_t(int32_t(1u << (shift & 31)))); };
            uint64_t buttons = input & 0x0FF000FF;
            for (uint32_t i = 0; i < 16; ++i)
                if (input & bit(guestRead<uint32_t>(ram, sources + i * 4)))
                    buttons |= bit(guestRead<uint8_t>(ram, mapping + i));
            return buttons;
        }

        Result remapButtons(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t pad = GPR_U32(c, 4);
            if (pad >= 8 || !g.canCharge(15)) return Result::Declined;
            const uint32_t mapping = 0x591970 + sizeof(ButtonProfile) * pad + offsetof(ButtonProfile, action);
            const auto output = remap(g.rdram(), mapping, GPR_U64(c, 5));
            g.backEdges(15); // two groups of seven inner edges and one outer edge
            SET_GPR_U64(c, 1, 1);
            SET_GPR_U64(c, 2, output);
            SET_GPR_U64(c, 3, 0);
            SET_GPR_U64(c, 4, 1);
            SET_GPR_U64(c, 6, sources);
            SET_GPR_U64(c, 7, mapping);
            SET_GPR_U64(c, 8, mapping + 16);
            SET_GPR_U64(c, 9, sources + 64);
            SET_GPR_U64(c, 10, 8);
            SET_GPR_U64(c, 11, 2);
            return finish(g, 0x2B9320);
        }

        struct Timers { uint8_t age, delay, cooldown; };
        Timers advance(Timers t)
        {
            if (t.age < 255) ++t.age;
            if (t.delay) --t.delay;
            if (t.cooldown) --t.cooldown;
            return t;
        }

        // 96B4A0. Reconstruct the live frame before the team callback.
        Result playerTimers(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t player = GPR_U32(c, 4), top = GPR_U32(c, 29);
            if (player < game::kMatchPlayers || player > game::kMatchPlayers + 22 * sizeof(MatchPlayer) ||
                top < 0x1000010 || top > PS2_RAM_SIZE || (top & 15)) return Result::Declined;
            constexpr uint32_t age = 0x1DA, delay = age + 1, cooldown = 0x203;
            static_assert(cooldown == offsetof(MatchPlayer, beyondLine));
            const Timers old{g.read<uint8_t>(player + age), g.read<uint8_t>(player + delay),
                             g.read<uint8_t>(player + cooldown)};
            const auto next = advance(old);
            const auto sp = top - 16;
            g.write64(sp, GPR_U64(c, 31));
            SET_GPR_S32(c, 29, int32_t(sp));
            SET_GPR_U64(c, 3, old.age);
            if (old.age != next.age)
            {
                SET_GPR_U64(c, 2, next.age);
                g.write(player + age, next.age);
                c->branch_pc = 0x96B4F0;
                c->in_delay_slot = false;
                if (g.backEdge(0x96B4B8)) return Result::Resumed;
            }
            if (old.delay) g.write(player + delay, next.delay);
            if (old.cooldown) g.write(player + cooldown, next.cooldown);
            SET_GPR_U64(c, 2, next.cooldown);
            c->branch_pc = 0x96B4E0;
            c->in_delay_slot = false;
            if (!g.call(0x914CF0, 0x96B4E0)) return Result::Resumed;
            SET_GPR_U64(c, 31, g.read<uint64_t>(sp));
            SET_GPR_S32(c, 29, int32_t(top));
            return finish(g, 0x96B4F8);
        }

        using PackedRotation = std::array<int16_t, 4>;
        using Rotation = std::array<float, 4>;
        static_assert(sizeof(PackedRotation) == 8 && sizeof(Rotation) == 16);
        constexpr uint32_t scaleBits = 0x38000100;
        Rotation unpack(PackedRotation packed)
        {
            Rotation result;
            for (unsigned i = 0; i < 4; ++i)
                result[i] = float(packed[i]) * std::bit_cast<float>(scaleBits);
            return result; // signed shorts times this scale cannot overflow or underflow
        }

        bool overlaps(uint32_t a, uint32_t sizeA, uint32_t b, uint32_t sizeB)
        {
            return a < b + sizeB && b < a + sizeA;
        }

        // 130A50. Only the final scaled values are observable for disjoint
        // streams. Keep the unscaled second key in vf4 and its last lane in f0.
        Result rotationPair(Guest &g)
        {
            auto *c = g.ctx();
            const auto bone = GPR_U32(c, 4);
            constexpr uint32_t cursors = 0x3FB788;
            const auto a = g.read<uint32_t>(cursors), b = g.read<uint32_t>(cursors + 4);
            if ((bone & 15) || !Guest::isPlainRam(bone, 160) ||
                !Guest::isPlainRam(a, 8) || !Guest::isPlainRam(b, 8)) return Result::Declined;
            const auto out = bone + 128;
            for (auto stream : {a, b})
                if (overlaps(stream, 8, out, 32) || overlaps(stream, 8, cursors, 8)) return Result::Declined;
            if (overlaps(out, 32, cursors, 8)) return Result::Declined;
            const auto second = g.read<PackedRotation>(b);
            const auto firstKey = unpack(g.read<PackedRotation>(a)), secondKey = unpack(second);
            g.write(cursors, a + 8);
            g.write(cursors + 4, b + 8);
            g.write(out, firstKey);
            g.write(out + 16, secondKey);
            SET_GPR_S32(c, 3, int32_t(second[3]));
            SET_GPR_U64(c, 5, b + 8);
            SET_GPR_U64(c, 6, scaleBits);
            SET_GPR_U64(c, 7, a + 8);
            SET_GPR_U64(c, 8, b);
            SET_GPR_U64(c, 9, a);
            c->f[0] = float(second[3]);
            const Rotation raw{float(second[0]), float(second[1]), float(second[2]), float(second[3])};
            std::memcpy(&c->vu0_vf[4], &raw, 16);
            std::memcpy(&c->vu0_vf[5], &c->r[6], 16);
            std::memcpy(&c->vu0_vf[6], &secondKey, 16);
            return finish(g, 0x130B3C);
        }

        // 1398B0. Only an immediately available span is a closed operation.
        // Leave wrap, tag retirement and MARK polling to the resumable entry.
        struct Reservation { uint32_t start, remaining, next; };
        Reservation reserve(uint32_t cursor, uint32_t limit, uint32_t requested)
        {
            return {cursor, limit - cursor, cursor + ((requested + 127) & ~127u)};
        }

        Result packetSpace(Guest &g)
        {
            auto *c = g.ctx();
            constexpr uint32_t arena = 0x43C880, tags = arena + 0xC0000, cursor = tags + 0x80C;
            const uint32_t top = GPR_U32(c, 29), size = GPR_U32(c, 4);
            const auto block = reserve(g.read<uint32_t>(cursor), g.read<uint32_t>(cursor + 4), size);
            if (top < 0x10001A0 || top > PS2_RAM_SIZE || (top & 15) || size > 0xC0000 ||
                block.start < arena || block.start > tags || block.remaining > tags - block.start ||
                block.next - block.start > block.remaining) return Result::Declined;

            // Contiguous spill groups. Each saved page base carries v0's
            // original high 64 bits. No saved register needs reloading.
            const auto sp = top - 416;
            std::array<uint8_t, 128> saved;
            std::memcpy(saved.data(), &c->r[16], saved.size());
            g.write(sp, saved);
            g.write128(sp + 128, g.reg128(30));
            SET_GPR_U64(c, 2, 0x500000);
            std::array<std::array<uint8_t, 16>, 17> pages;
            static_assert(sizeof(pages) == 272);
            for (auto &page : pages) std::memcpy(page.data(), &c->r[2], 16);
            g.write(sp + 144, pages);
            g.write(cursor, block.next);
            SET_GPR_U64(c, 1, 0);
            SET_GPR_U64(c, 2, block.start);
            for (int i = 3; i <= 14; ++i) SET_GPR_U64(c, i, 0x500000);
            SET_GPR_U64(c, 4, block.next);
            SET_GPR_U64(c, 15, block.remaining);
            SET_GPR_U64(c, 25, tags + 4);
            SET_GPR_U64(c, 29, top);
            return finish(g, 0x139C64);
        }
    }

    NativeVariant *nativeTables(uint32_t pc)
    {
        static NativeVariant variants[] = {
            {0x208210, "nativescan", resourceIndex}, {0xC26720, "nativescan", listed<true>},
            {0x997EB0, "nativescan", listed<false>}, {0x2B9280, "nativescan", remapButtons},
            {0x96B4A0, "nativefields", playerTimers}, {0x130A50, "nativefields", rotationPair},
            {0x1398B0, "nativefields", packetSpace},
        };
        for (auto &v : variants) if (v.pc == pc) return &v;
        return nullptr;
    }
}
