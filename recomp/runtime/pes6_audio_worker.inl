// Embedded only in the matching AUDIO module by tools/iop_aot.py. The worker
// shares its bank, group and track state with the RPC handler. Return an offset
// in the module, or zero to run the original block with all state untouched.
// Import calls, including semaphore waits, still end an AOT slice.
#include <cstdio>
#include <cstdlib>
namespace pes6_audio {
struct Counters
{
    unsigned banks = 0, submissions = 0, completions = 0, retries = 0;
    unsigned scans = 0, candidates = 0, envx = 0, granted = 0, forced = 0;
    unsigned slots = 0, active = 0, counts = 0, deltas = 0, events = 0, ends = 0;
    unsigned shortSlice = 0;
    unsigned transactions = 0, allocations = 0, levelReads = 0, ticks = 0, split = 0;
    unsigned programs = 0, notes = 0, releases = 0, declined = 0;
    ~Counters()
    {
        std::fprintf(stderr, "[audio:worker] banks %u submitted %u complete %u retries %u | "
            "scans %u candidates %u envx %u granted %u forced %u | "
            "slots %u active %u countdowns %u deltas %u events %u ended %u | short %u\n",
            banks, submissions, completions, retries, scans, candidates, envx, granted, forced,
            slots, active, counts, deltas, events, ends, shortSlice);
        if (ticks || transactions || allocations || declined)
            std::fprintf(stderr, "[audio:stages] transactions %u allocations %u ENVX %u ticks %u split %u "
                "programs %u notes %u releases %u declined %u\n",
                transactions, allocations, levelReads, ticks, split, programs, notes, releases, declined);
    }
};
static bool serviceEnabled()
{
    static const char *opt = std::getenv("PES6_AUDIO_WORKER");
    return opt && std::strcmp(opt, "service") == 0;
}
static bool enabled()
{
    static const char *opt = std::getenv("PES6_AUDIO_WORKER");
    return opt && std::strcmp(opt, "1") == 0;
}

struct Worker
{
    ps2x_iop_aot_ctx *c;
    uint32_t base;
    uint64_t &n;
    uint32_t &at, &v0, &v1, &a0, &a1, &a2, &a3, &t0, &t1, &s0, &s1, &s2, &s3, &s5, &s6, &sp, &ra, &hi, &lo;
    Counters &stats;

    uint32_t upper(uint32_t off) const { return (base + off + 0x8000) & 0xffff0000u; }
    uint32_t word(uint32_t off) const { return LW(c, base + off); }
    uint32_t byte(uint32_t off) const { return LB(c, base + off); }
    void store(uint32_t off, uint32_t x) { SW(c, base + off, x, n); }
    void put(uint32_t off, uint32_t x) { SB(c, base + off, x, n); }
    bool fits(unsigned cost)
    {
        if (cost <= c->max_instructions - n)
            return true;
        ++stats.shortSlice;
        return false;
    }

    // One phase per tick, between WaitSema and SignalSema. The original
    // VoiceTrans/Status imports observe the same instruction boundaries.
    uint32_t upload(uint32_t pc)
    {
        const uint32_t bank = byte(0xa7ac);
        constexpr uint32_t phase = 0xa7a9, done = 0xa7aa;
        if (bank >= 8 || !fits(38))
            return 0;
        switch (pc)
        {
        case 0x94e8:
        {
            const unsigned state = byte(phase);
            if (state >= 6)
                return 0;
            a0 = state;
            at = 1;
            v1 = base + 0x9798;
            v0 = word(0x9798 + state * 4);
            n += 14;
            if (state == 0)
                return 0x9708;
            if (state >= 3)
            {
                v0 = state == 5 ? 1 : state + 1;
                at = upper(phase);
                put(phase, v0);
                n += state == 5 ? 3 : 4;
                return 0x9708;
            }
            if (state == 1)
            {
                const unsigned type = byte(0xa7ab);
                at = upper(0xa7ab);
                v1 = type;
                n += 5;
                if (type <= 1)
                {
                    if (type == 0)
                    {
                        a1 = word(0xa7c8);
                        a0 = bank * 4;
                        v1 = base + 0x15fa4 + a0;
                        v0 = 1;
                        store(v1 - base, a1);
                        n += 16;
                    }
                    else
                    {
                        a1 = 1;
                        a0 = word(0xa7c0);
                        v1 = bank * 4;
                        v0 = base + 0x15f84 + v1;
                        store(v0 - base, a0);
                        n += 18;
                    }
                    ++stats.banks;
                    put(done, 1);
                    put(phase, 0);
                    at = upper(phase);
                    return 0x9708;
                }
                n += 6;
                v0 = 2;
                if (type != 2)
                {
                    a1 = 1;
                    n += 2;
                    return 0x9708;
                }
            }
            a0 = a1 = 0;
            ra = base + (state == 1 ? 0x9560 : 0x96cc);
            n += 3;
            return 0x1e0; // VoiceTransStatus
        }
        case 0x9560:
            v1 = 1;
            n += 3;
            if (v0 != 1)
            {
                n += 4;
                break;
            }
            a0 = sp + 0x24;
            ra = base + 0x9574;
            n += 2;
            return 0x48; // suspend interrupts
        case 0x9574:
            if (sp > kRam - 40 || (sp & 3))
                return 0;
            SW(c, sp + 16, word(0xa7b0), n);
            v0 = word(0xa7d0);
            v1 = word(0x15fc4 + 4 * bank);
            a0 = a1 = 0;
            at = upper(0xa7c4);
            a2 = word(0xa7c4);
            a3 = v0 + v1;
            ra = base + 0x95bc;
            n += 18;
            return 0x1d8; // VoiceTrans
        case 0x95c8:
            if (int32_t(s0) == -210 || int32_t(s0) == -201)
            {
                n += int32_t(s0) == -210 ? 7 : 10;
                break;
            }
            n += 8;
            v0 = uint32_t(-201);
            if (int32_t(s0) >= 0)
            {
                a0 = word(0xa7b0);
                v1 = word(0xa7d0);
                v0 = v1 + a0;
                store(0xa7d0, v0);
                put(phase, 2);
                at = upper(0xa7d0);
                ++stats.submissions;
                n += 11;
            }
            return 0x9708;
        case 0x96cc:
            v1 = 1;
            n += 3;
            if (v0 == 1)
            {
                put(done, 1);
                put(phase, 0);
                at = upper(phase);
                n += 5;
                ++stats.completions;
            }
            return 0x9708;
        default: return 0;
        }
        ++stats.retries;
        v0 = 3;
        at = upper(phase);
        put(phase, 3);
        return 0x9708;
    }

    // 2F60 chooses a physical voice. Leave the ENVX read in the existing
    // LIBSD import so that the mixer runs up to the exact read sample.
    uint32_t allocate(uint32_t pc)
    {
        const bool start = pc == 0x2f80;
        const unsigned group = s0, cls = (s1 >> 25) & 15;
        if (group >= 8 || cls < 2 || cls > 9 || !fits(117))
            return 0;
        const unsigned g = 0x162f8 + 48 * group;
        const unsigned first = byte(g + 1), last = byte(g + 2);
        if (last >= 48 || first > last || byte(g) > last)
            return 0;
        const bool special = group == 1 || group == 5 || group == 6;
        if (start && v0 != group * 2)
            return 0;
        if (!start && (word(0xaab8) != group || (pc == 0x2fe8 && a1 != group * 48)))
            return 0;
        if (pc == 0x3244)
        {
            // The first pass has no free voice here. Stop at a new candidate
            // so even a short IOP slice may switch threads between probes.
            at = upper(0xaab0);
            a0 = word(0xaab0) + 1;
            store(0xaab0, a0);
            a1 = group * 48;
            v1 = last;
            v0 = int32_t(a0) < int32_t(last - first + 1);
            n += 21;
            return v0 ? 0x2fe8 : 0x3298;
        }
        if (pc == 0x3298)
        {
            const bool direct = cls < 6;
            // Keep the entire second pass atomic only if it fits. Voices in
            // shared groups may be stolen only from a class-6 sound.
            if (!special && !direct && !fits(74 + 39 * (last - first + 1)))
                return 0;
            ra = base + (direct ? 0x3520 : 0x32a0);
            n += (direct ? 28 : 16) + (group == 1 ? 3 : group == 5 ? 6 : 9);
            unsigned voice = byte(g);
            if (!special && direct)
            {
                at = 1;
                a0 = s1;
                v1 = cls;
                v0 = ~0u;
                n += 2;
                return 0x3634;
            }
            if (!direct)
            {
                store(0xaab0, 0);
                if (special)
                {
                    n += 3 + 19 + 13;
                    if (++voice > last)
                    {
                        voice = first;
                        n += 3;
                    }
                }
                else
                {
                    t1 = base + 0x171f8;
                    n += 28;
                    for (unsigned i = 0;;)
                    {
                        n += 22;
                        if (++voice > last)
                        {
                            voice = first;
                            n += 3;
                        }
                        a3 = voice;
                        if (((word(0x171f8 + voice * 124 + 0x30) >> 25) & 15) == 6)
                            break;
                        t0 = ++i;
                        store(0xaab0, i);
                        n += 14;
                        if (i > last - first)
                        {
                            put(g, voice);
                            at = upper(0xaab0);
                            v0 = ~0u;
                            a1 = base + g;
                            v1 = a1 + 1;
                            a0 = a1 + 2;
                            a2 = 0;
                            a3 = last;
                            n += 2;
                            return 0x3634;
                        }
                    }
                }
            }
            else
            {
                n += 28;
                if (word(0xaab4) == voice)
                {
                    ++voice;
                    n += 2;
                }
                if (voice > last)
                {
                    voice = first;
                    n += 6;
                }
            }
            if (!direct || voice != byte(g) || word(0xaab4) == voice)
                put(g, voice);
            ++stats.forced;
            v0 = voice;
            a0 = voice * 124;
            v1 = base + 0x171fd + a0;
            at = upper(0xaab8);
            a1 = 1;
            a2 = group;
            put(v1 - base, 1);
            n += 19;
            return 0x3634;
        }
        if (start)
        {
            store(0xaab8, group);
            store(0xaab4, byte(g));
            store(0xaab0, 0);
            n += 26;
            ++stats.scans;
        }
        else if (pc == 0x3134 || pc == 0x31f0)
        {
            n += 3;
            v0 &= 65535;
            if (v0 != 0)
                return 0x3244;
            n += 18;
            return grant(group, byte(g));
        }
        else if (pc != 0x2fe8)
            return 0;
        ++stats.candidates;
        unsigned voice = byte(g) + 1;
        if (voice > last)
        {
            voice = first;
            n += 10;
        }
        put(g, voice);
        n += 13;
        const unsigned record = 0x171f8 + 124 * voice;
        const bool direct = cls < 6;
        ra = base + (direct ? 0x304c : 0x3190);
        // Classification helpers 2E8C, 2EC0 and the special group tests.
        n += direct ? 16 + (group == 1 ? 3 : group == 5 ? 6 : 9) : 15 + 16;
        n += 20;
        if (direct && special)
        {
            if (!byte(record + 4))
            {
                n += 5;
                return grant(group, voice);
            }
            v0 = voice;
            v1 = byte(record + 4);
            a0 = voice * 124;
        }
        else
        {
            v0 = byte(record + 4);
            v1 = voice * 124;
            a0 = voice;
        }
        at = upper(0xaab8);
        a1 = group;
        if (v0 && !(direct && special))
            return 0x3244;
        if (direct && special)
            return 0x3244;
        ++stats.envx;
        n += 2;
        ra = base + (direct ? 0x3134 : 0x31f0);
        return 0x4bd0;
    }

    uint32_t grant(unsigned group, unsigned voice)
    {
        ++stats.granted;
        v0 = voice;
        v1 = base + 0x171fd + voice * 124;
        at = upper(0xaab8);
        a0 = voice * 124;
        a1 = group;
        put(v1 - base, 0);
        return 0x3634;
    }

    // One KDT1 slot, including pause-exempt groups, or a suspended track
    // inside it. All counters and scratch bytes remain visible to the driver.
    uint32_t sequence(uint32_t pc)
    {
        if (pc == 0x2dc4)
        {
            const unsigned slot = word(0xaaac);
            if (slot >= 32 || !fits(39))
                return 0;
            ++stats.slots;
            const unsigned seq = 0xaba4 + slot * 0x598;
            at = upper(0xaaac);
            a0 = lo = slot * 0x598;
            hi = 0;
            a1 = base + seq;
            v1 = byte(seq + 0x30);
            n += 14;
            if (!v1)
                return 0x2e58;
            a0 = byte(0xa7bc);
            at = upper(0xa7bc);
            v1 = 1;
            n += 5;
            if (a0 == 1)
            {
                a1 = (word(seq) >> 15) & 7;
                a0 = a1 * 48;
                v1 = byte(0x162fb + a0);
                n += 13;
                if (!v1)
                    return 0x2e58;
            }
            ++stats.active;
            at = upper(0x15f00);
            a0 = slot;
            store(0x15f00, slot);
            ra = base + 0x2e58;
            n += 5;
            return 0x22f4;
        }
        const unsigned track = word(0xaa8c);
        if (s6 >= 32 || s5 != base + 0xaba4 + s6 * 0x598 || track >= 16)
            return 0;
        const uint32_t t = s5 - base + track * 0x3c;
        if (pc == 0x23e4)
        {
            if (!fits(39))
                return 0;
            a1 = track;
            at = upper(0xaa8c);
            a0 = word(t + 0x84);
            v1 = 1;
            n += 11;
            if (a0 == 1)
                return 0x2a68;
            store(s5 - base + 0x38, track);
            a0 = base + t + 0x7c;
            v1 = word(t + 0x7c);
            n += 13;
            if (int32_t(v1) <= 0)
                return 0x2a2c;
            ++stats.counts;
            store(t + 0x7c, --v1);
            a0 = track;
            n += 13;
            if (!v1)
                return 0x2a2c;
            n += 2;
            return 0x2a68;
        }
        if (pc == 0x2a68)
        {
            if (!fits(11))
                return 0;
            at = upper(0xaa8c);
            a0 = track + 1;
            store(0xaa8c, a0);
            v1 = a0 < word(s5 - base + 12);
            n += 11;
            return v1 ? 0x23e4 : 0x2a94;
        }
        if (pc == 0x2a2c)
        {
            if (!fits(15))
                return 0;
            at = upper(0xaa8c);
            a0 = base + t;
            v1 = word(t + 0x7c);
            n += 11;
            if (v1)
                return 0x2a68;
            v1 = word(t + 0x84);
            n += 4;
            return v1 ? 0x2a68 : 0x2480;
        }
        if (pc == 0x2480)
        {
            if (a0 != base + t || !fits(6))
                return 0;
            v1 = word(t + 0x6c);
            v0 = 1;
            n += 4;
            if (v1 == 1)
                return 0x2490;
            at = upper(0xaa9c);
            store(0xaa9c, 1);
            n += 2;
            return 0x25a8;
        }
        if (pc == 0x29d8)
        {
            // High argument bit keeps subsequent events at the same tick.
            if (!fits(21))
                return 0;
            at = upper(0xaa9c);
            n += 11;
            if (!(byte(0xaa95) & 128))
            {
                store(0xaa9c, 0);
                n += 2;
            }
            v1 = word(0xaa9c);
            if (v1)
                return 0x25a8;
            a0 = track;
            a1 = 1;
            v1 = base + t;
            store(t + 0x6c, 1);
            n += 8;
            return 0x2a2c;
        }
        if (pc == 0x2630)
        {
            if (!fits(11))
                return 0;
            at = upper(0xaa8c);
            a0 = track;
            a1 = byte(0xaa94) & 127;
            v1 = base + t;
            put(t + 0x90, a1);
            n += 11;
            return 0x29d8;
        }
        if (pc == 0x26e0 || pc == 0x2718)
        {
            if (!fits(10))
                return 0;
            at = upper(0xaa8c);
            v1 = track;
            v0 = base + t;
            a0 = byte(t + 0x90);
            ra = base + pc + 40;
            n += 10;
            return 0x1cec; // release last note
        }
        if (pc == 0x2708 || pc == 0x2740)
        {
            if (!fits(4))
                return 0;
            at = upper(0xaa95);
            v1 = pc == 0x2708 ? 127 : 128;
            put(0xaa95, v1);
            n += 4;
            return 0x29d8;
        }
        // Peek the whole delta before changing a cursor. End, overflow,
        // truncated data or a short slice goes to the original decoder.
        const uint32_t data = word(s5 - base + 4) + word(t + 0x68);
        const uint32_t cursor = word(t + 0x74), size = word(t + 0x64);
        if (data >= kRam || size > kRam - data || cursor >= size)
            return 0;
        if (pc == 0x2490)
        {
            uint32_t delta = 0, bytes = 0;
            uint8_t x;
            do
            {
                if (bytes >= 4 || cursor + bytes >= size)
                    return 0;
                x = c->ram[data + cursor + bytes++];
                delta = (delta << 7) | (x & 127);
            } while (x & 128);
            const bool scaled = word(0xa7a4) != 1;
            if (scaled && !word(0x97b4))
                return 0;
            const unsigned cost = 2 + bytes * (4 + 30 + 15) + (bytes - 1) * 4 + 5 + (scaled ? 19 : 9) + 9;
            if (!fits(cost))
                return 0;
            ++stats.deltas;
            store(t + 0x74, cursor + bytes);
            store(0xaa88, delta);
            put(0xaa94, x);
            store(t + 0x6c, 0);
            v0 = x;
            v1 = base + t;
            a0 = track;
            a1 = x;
            a2 = delta;
            a3 = track * 0x3c;
            lo = s6 * 0x598;
            hi = 0;
            if (scaled)
            {
                const uint32_t product = word(0x97b8) * (60u * delta);
                hi = product % word(0x97b4);
                lo = a1 = product / word(0x97b4);
            }
            store(t + 0x7c, scaled ? lo : delta);
            ra = base + 0x24a8;
            at = upper(0xaa8c);
            n += cost;
            return 0x2a2c;
        }
        if (pc == 0x25a8)
        {
            if (!fits(77))
                return 0;
            ++stats.events;
            const uint32_t op = c->ram[data + cursor];
            store(t + 0x74, cursor + 1);
            put(0xaa94, op);
            lo = a2 = s6 * 0x598;
            hi = 0;
            a3 = track * 0x3c;
            a0 = word(s5 - base + 4);
            a1 = base + t + 0x74;
            at = upper(0xaa94);
            ra = base + 0x25b8;
            v0 = op & 128;
            v1 = op;
            n += 42;
            if (!(op & 128))
                return 0x25d8; // note
            v1 &= 127;
            static constexpr uint8_t codes[] = {127,70,78,73,72,77,76,71,75,74};
            static constexpr uint16_t targets[] = {0x2918,0x28d4,0x28b8,0x2888,0x284c,0x27f4,0x27a0,0x2750,0x2718,0x26e0};
            n += 1;
            for (unsigned i = 0; i < 10; ++i)
            {
                v0 = codes[i];
                n += 3;
                if (v1 == v0)
                {
                    stats.ends += op == 255;
                    return targets[i];
                }
            }
            n += 2;
            return 0x2984;
        }
        // A one-byte parameter follows all remaining opcodes. Keep the
        // original sound/bank routines at each note and controller boundary.
        if (!fits(58) || ((pc == 0x27a0 || pc == 0x27f4) && word(0x15f00) != s6) ||
            (pc == 0x2918 && (s3 != s5 + 0x28 || s2 != s5 + 12 || s1 != s5 + 0x30)))
            return 0;
        const uint32_t arg = c->ram[data + cursor];
        store(t + 0x74, cursor + 1);
        at = upper(0xaa95);
        ra = base + pc + 16;
        v0 = arg;
        v1 = data;
        a0 = word(s5 - base + 4);
        a1 = base + t + 0x74;
        lo = a2 = s6 * 0x598;
        a3 = track * 0x3c;
        hi = 0;
        n += 34;
        put(0xaa95, pc == 0x2918 ? 127 : arg);
        switch (pc)
        {
        case 0x25d8:
            v0 = byte(0xaa94);
            a0 = v0 & 127;
            a1 = arg & 127;
            n += 12;
            ra = base + (a1 ? 0x2618 : 0x2630);
            return a1 ? 0x1bbc : 0x1cec;
        case 0x2750: // C7
            v1 = 2 * arg + 10;
            at = v1 < 256;
            n += 12;
            if (!at)
            {
                at = upper(0xaa98);
                v1 = 255;
                n += 4;
            }
            store(0xaa98, v1);
            break;
        case 0x27a0: case 0x27f4: // step count
            at = upper(0x15f00);
            a2 = arg & 127;
            a1 = s6;
            a0 = lo;
            v1 = s5;
            n += 17;
            if (pc == 0x27f4)
            {
                a0 = a2 + 128;
                ++n;
            }
            store(s5 - base + 0x1c, pc == 0x27f4 ? a0 : a2);
            break;
        case 0x284c:
            v0 = (arg & 127) - 64;
            a0 = v0 << 7;
            ra = base + 0x2880;
            n += 9;
            return 0x1218; // pitch
        case 0x2888:
            v1 = arg;
            a0 = arg & 127;
            ra = base + 0x28b0;
            n += 6;
            return 0xddc; // program
        case 0x28b8:
            n += 3;
            break;
        case 0x28d4:
            v1 = base + t;
            a0 = track;
            a1 = arg & 15;
            store(t + 0x58, a1);
            n += 13;
            break;
        case 0x2918:
            store(t + 0x84, 1);
            a1 = 1;
            a0 = word(s5 - base + 0x28) + 1;
            store(s5 - base + 0x28, a0);
            v1 = a0 < word(s5 - base + 12);
            n += 21;
            if (!v1)
            {
                put(s5 - base + 0x30, 0);
                n += 2;
            }
            break;
        case 0x2984:
            v1 = byte(0xaa94);
            a0 = track;
            a1 = v1 & 127;
            a2 = arg & 127;
            ra = base + 0x29c0;
            n += 11;
            return 0x1d74; // remaining controllers, including loops
        }
        return 0x29d8;
    }
#include "pes6_audio_service.inl"

    uint32_t step(unsigned pc)
    {
        if (base > kRam - 0x18a00)
            return 0;
        if (pc >= 0x94e8)
            return upload(pc);
        if (pc >= 0x2f80)
            return allocate(pc);
        return sequence(pc);
    }
};
} // namespace pes6_audio
