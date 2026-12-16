// Additional worker stages for PES6_AUDIO_WORKER=service. Called at provider
// boundaries with the same clock as the original DMA and timer interrupts.
// An offset of zero declines before any write. The generator checks the first
// segment budget before entering a stage. Longer operations also check here.
bool stackFits(unsigned size) const
{
    return !(sp & 3) && sp <= kRam - size;
}
bool canPush(unsigned size) const
{
    return !(sp & 3) && sp <= kRam && sp >= size;
}
uint32_t service(unsigned pc, uint32_t &s4, uint32_t &s7, uint32_t &fp)
{
    if (base > kRam - 0x18a00)
        return 0;
    const auto left = c->max_instructions - n;
    switch (pc)
    {
    // One bank transaction. Keep WaitSema and SignalSema, as the producer
    // and worker really do contend. The return through +95BC restores the
    // interrupt mask even when VoiceTrans failed.
    case 0x94cc:
        if (!canPush(40)) return 0;
        sp -= 40;
        SW(c, sp + 28, ra, n);
        SW(c, sp + 24, s0, n);
        at = upper(0x15f14);
        a0 = word(0x15f14);
        n += 7;
        ++stats.transactions;
        ra = base + 0x94e8;
        return 0x140;
    case 0x94e8:
        if (left >= 38) return upload(pc);
        a0 = byte(0xa7a9);
        at = a0 < 6;
        n += 6;
        ++stats.split;
        return at ? 0x9500 : 0x9708;
    case 0x9500:
        if (a0 >= 6 || word(0x9798 + a0 * 4) == base) return 0;
        v1 = base + 0x9798;
        v0 = word(0x9798 + a0 * 4);
        n += 8;
        return v0 - base;
    case 0x9560:
        v1 = 1;
        n += 3;
        return v0 == 1 ? 0x956c : 0x9634;
    case 0x956c:
        a0 = sp + 36;
        ra = base + 0x9574;
        n += 2;
        return 0x48;
    case 0x9574:
        if (!stackFits(40)) return 0;
        at = upper(0xa7ac);
        v0 = word(0xa7b0);
        v1 = base + 0x15fc4;
        a0 = a1 = 0;
        SW(c, sp + 16, v0, n);
        n += 8;
        return 0x9594;
    case 0x9594:
        if (at != upper(0xa7ac) || v1 != base + 0x15fc4 || byte(0xa7ac) >= 8) return 0;
        v1 = word(0x15fc4 + 4 * byte(0xa7ac));
        v0 = word(0xa7d0);
        at = upper(0xa7c4);
        a2 = word(0xa7c4);
        a3 = v0 + v1;
        ra = base + 0x95bc;
        n += 10;
        return 0x1d8;
    case 0x95c8: case 0x95e4:
        v0 = pc == 0x95c8 ? uint32_t(-210) : uint32_t(-201);
        n += 3;
        if (s0 == v0) return pc + 12;
        return pc == 0x95c8 ? 0x95e4 : 0x9600;
    case 0x95d4: case 0x95f0: case 0x9634:
        v0 = 3;
        at = upper(0xa7a9);
        put(0xa7a9, v0);
        ++stats.retries;
        n += 4;
        return 0x9708;
    case 0x9600:
        n += 2;
        return int32_t(s0) < 0 ? 0x9708 : 0x9608;
    case 0x9608:
        a0 = word(0xa7b0);
        v1 = word(0xa7d0);
        at = upper(0xa7a9);
        put(0xa7a9, 2);
        v0 = v1 + a0;
        n += 8;
        return 0x9628;
    case 0x9628:
        at = upper(0xa7d0);
        store(0xa7d0, v0);
        ++stats.submissions;
        n += 3;
        return 0x9708;
    case 0x96cc:
        v1 = 1;
        n += 3;
        return v0 == 1 ? 0x96d8 : 0x9708;
    case 0x96d8:
        at = upper(0xa7a9);
        put(0xa7aa, v1);
        put(0xa7a9, 0);
        n += 5;
        ++stats.completions;
        return 0x9708;
    case 0x95bc:
        if (!stackFits(40)) return 0;
        a0 = LW(c, sp + 36);
        s0 = v0;
        ra = base + 0x95c8;
        n += 3;
        return 0x50;
    case 0x9708:
        at = upper(0x15f14);
        a0 = word(0x15f14);
        ra = base + 0x9718;
        n += 4;
        return 0x138;
    case 0x9718:
        if (!stackFits(40) || LW(c, sp + 28) == base) return 0;
        ra = LW(c, sp + 28);
        s0 = LW(c, sp + 24);
        sp += 40;
        n += 4;
        return ra - base;

    // Physical voice selection and ENVX. Address one of two 24-voice
    // cores, retaining the actual SdGetParam call at the read boundary.
    case 0x2f60:
        if (!canPush(32)) return 0;
        sp -= 32;
        SW(c, sp + 24, ra, n);
        SW(c, sp + 20, s1, n);
        SW(c, sp + 16, s0, n);
        s1 = a0;
        s0 = (s1 >> 15) & 7;
        v0 = s0 * 2;
        n += 8;
        ++stats.allocations;
        return 0x2f80;
    case 0x3634:
        if (!stackFits(32) || LW(c, sp + 24) == base) return 0;
        ra = LW(c, sp + 24);
        s1 = LW(c, sp + 20);
        s0 = LW(c, sp + 16);
        sp += 32;
        n += 5;
        return ra - base;
    case 0x4bd0:
    {
        if (a0 >= 48 || !canPush(24)) return 0;
        const unsigned core = a0 / 24;
        const unsigned cost = core ? 22 : 23;
        sp -= 24;
        SW(c, sp + 20, ra, n);
        SW(c, sp + 16, s0, n);
        if (left < cost)
        {
            // Keep the intermediate return PCs when the DMA or timer
            // deadline falls between core selection and the LIBSD call.
            ++stats.split;
            ra = base + 0x4be4;
            s0 = a0;
            n += 5;
            return 0x1f8;
        }
        s0 = core;
        at = !core;
        v0 = a0 = 0x500 | ((a0 % 24) << 1) | core;
        ra = base + 0x4c04;
        n += cost;
        ++stats.levelReads;
        return 0x1b0;
    }
    case 0x1f8:
        if (ra == base) return 0;
        v0 = int32_t(a0) >= 24;
        n += 3;
        return ra - base;
    case 0x4be4:
        a0 = s0;
        s0 = v0;
        ra = base + 0x4bf0;
        n += 3;
        return 0x204;
    case 0x204:
        at = int32_t(a0) < 24;
        n += 3;
        return at ? 0x210 : 0x218;
    case 0x210:
        n += 2;
        return 0x21c;
    case 0x218:
        a0 -= 24;
        ++n;
        return 0x21c;
    case 0x21c:
        if (ra == base) return 0;
        v0 = a0;
        n += 2;
        return ra - base;
    case 0x4bf0:
        v0 = 0x500 | s0 | (v0 << 1);
        a0 = v0 & 0xffff;
        ra = base + 0x4c04;
        n += 5;
        ++stats.levelReads;
        return 0x1b0;
    case 0x4c04:
        if (!stackFits(24) || LW(c, sp + 20) == base) return 0;
        ra = LW(c, sp + 20);
        s0 = LW(c, sp + 16);
        sp += 24;
        n += 4;
        return ra - base;

    // Sequencer tick. The slot cursor is shared with the KDT1 handlers.
    // Split the idle scan at the same boundaries as the short provider
    // slices. No advance beyond the next DMA deadline, even for empty slots.
    case 0x2d8c:
        if (!canPush(24)) return 0;
        sp -= 24;
        SW(c, sp + 16, ra, n);
        a0 = word(0xaa24) + 1;
        v1 = int32_t(a0) < 65535;
        at = upper(0xaa24);
        store(0xaa24, a0);
        ++stats.ticks;
        n += 10;
        return v1 ? 0x2dbc : 0x2db4;
    case 0x2db4:
        at = upper(0xaa24);
        store(0xaa24, 0);
        n += 2;
        return 0x2dbc;
    case 0x2dbc:
        at = upper(0xaaac);
        store(0xaaac, 0);
        n += 2;
        return 0x2dc4;
    case 0x2dc4:
        if (left >= 39) return sequence(pc);
        if (word(0xaaac) >= 32) return 0;
        ++stats.slots;
        ++stats.split;
        at = upper(0xaaac);
        a1 = word(0xaaac);
        a0 = 0x598;
        v1 = upper(0xaba4);
        n += 4;
        return 0x2dd4;
    case 0x2dd4:
        if (a1 >= 32 || a0 != 0x598 || v1 != upper(0xaba4)) return 0;
        v1 = base + 0xaba4;
        hi = 0;
        lo = a1 * 0x598;
        n += 2;
        return 0x2ddc;
    case 0x2ddc:
        n += 2;
        return 0x2de4;
    case 0x2de4:
        if (v1 != base + 0xaba4 || lo >= 32 * 0x598) return 0;
        a0 = lo;
        a1 = v1 + a0;
        v1 = byte(a1 - base + 0x30);
        n += 6;
        return v1 ? 0x2dfc : 0x2e58;
    case 0x2dfc:
        at = upper(0xa7bc);
        a0 = byte(0xa7bc);
        v1 = 1;
        n += 5;
        return a0 == 1 ? 0x2e10 : 0x2e44;
    case 0x2e10:
        if (left < 13 || a1 - base >= 0x15f00 || (a1 & 3)) return 0;
        a1 = (word(a1 - base) >> 15) & 7;
        a0 = a1 * 48;
        v1 = byte(0x162fb + a0);
        n += 13;
        return v1 ? 0x2e44 : 0x2e58;
    case 0x2e44:
        a0 = word(0xaaac);
        at = upper(0x15f00);
        store(0x15f00, a0);
        ra = base + 0x2e58;
        ++stats.active;
        n += 5;
        return 0x22f4;
    case 0x2e58:
        at = upper(0xaaac);
        v1 = word(0xaaac) + 1;
        store(0xaaac, v1);
        v1 = int32_t(v1) < 32;
        n += 9;
        return v1 ? 0x2dc4 : 0x2e7c;
    case 0x2e7c:
        if (!stackFits(24) || LW(c, sp + 16) == base) return 0;
        ra = LW(c, sp + 16);
        sp += 24;
        n += 4;
        return ra - base;

    // Track scheduling. In a short slice, publish only the next legal
    // checkpoint. The full countdown usually fits in one host operation.
    case 0x22f4:
        if (!canPush(56) || a0 >= 32) return 0;
        sp -= 56;
        SW(c, sp + 52, ra, n);
        SW(c, sp + 48, fp, n);
        SW(c, sp + 44, s7, n);
        SW(c, sp + 40, s6, n);
        s6 = a0;
        v1 = 0x598;
        hi = 0;
        lo = s6 * v1;
        n += 8;
        if (left < 20)
        {
            ++stats.split;
            return 0x2314;
        }
        [[fallthrough]];
    case 0x2314:
        if (!stackFits(56)) return 0;
        SW(c, sp + 36, s5, n);
        SW(c, sp + 32, s4, n);
        SW(c, sp + 28, s3, n);
        SW(c, sp + 24, s2, n);
        SW(c, sp + 20, s1, n);
        SW(c, sp + 16, s0, n);
        v1 = upper(0xaba4);
        a0 = lo;
        n += 8;
        if (c->max_instructions - n < 4) return 0x2334;
        [[fallthrough]];
    case 0x2334:
        if (v1 != upper(0xaba4)) return 0;
        v1 = base + 0xaba4;
        s5 = v1 + a0;
        s7 = s5 + 0x1c;
        fp = s5 + 0x24;
        n += 4;
        return 0x2344;
    case 0x2344:
        at = upper(0xa7a4);
        a0 = word(0xa7a4);
        v1 = 1;
        n += 5;
        return a0 == 1 ? 0x2358 : 0x2388;
    case 0x2358:
        at = upper(0x97b8);
        a0 = word(0x97b4) * 2;
        v1 = word(0x97b8);
        DIV(a0, v1, hi, lo);
        n += 7;
        return v1 ? 0x2378 : 0x2374; // guest exception on zero divisor
    case 0x2378: case 0x2388:
        if (pc == 0x2388 && (s7 > kRam - 4 || (s7 & 3))) return 0;
        v1 = pc == 0x2378 ? lo : LW(c, s7);
        at = upper(0xaaa0);
        store(0xaaa0, v1);
        n += pc == 0x2378 ? 4 : 3;
        return 0x2394;
    case 0x2394:
        at = upper(0xaaa0);
        store(0xaa90, 0);
        v1 = word(0xaaa0);
        n += 5;
        return 0x23a8;
    case 0x23a8:
        at = v1 != 0;
        n += 3;
        return at ? 0x23b4 : 0x2ab8;
    case 0x23b4:
        s4 = s5 + 0x38;
        s3 = s5 + 0x28;
        s2 = s5 + 12;
        s1 = s5 + 0x30;
        s0 = s5 + 0x24;
        n += 5;
        return 0x23c8;
    case 0x23c8:
        if (s2 > kRam - 4 || (s2 & 3)) return 0;
        at = upper(0xaa8c);
        store(0xaa8c, 0);
        v1 = LW(c, s2);
        n += 3;
        return 0x23d4;
    case 0x23d4:
        at = v1 != 0;
        n += 4;
        return at ? 0x23e4 : 0x2a94;
    case 0x23e4:
        if (s4 != s5 + 0x38 || s6 >= 32 || s5 != base + 0xaba4 + s6 * 0x598 || word(0xaa8c) >= 16)
            return 0;
        if (left >= 39) return sequence(pc);
        ++stats.split;
        at = upper(0xaa8c);
        a1 = word(0xaa8c);
        v1 = 1;
        a0 = word(s5 - base + 60 * a1 + 0x84);
        n += 8;
        return 0x2404;
    case 0x2404:
        n += 3;
        return a0 == v1 ? 0x2a68 : 0x2410;
    case 0x2410:
        if (s4 != s5 + 0x38 || s5 - base >= 0x15f00 || (s5 & 3) || word(0xaa8c) >= 16) return 0;
        store(s4 - base, a1);
        at = upper(0xaa8c);
        a0 = word(0xaa8c);
        v1 = s5 + a0 * 60;
        n += 8;
        return 0x2430;
    case 0x2430:
        if (v1 > kRam - 128 || (v1 & 3)) return 0;
        a0 = v1 + 0x7c;
        v1 = LW(c, a0);
        n += 5;
        return int32_t(v1) <= 0 ? 0x2a2c : 0x2444;
    case 0x2444:
        if (a0 > kRam - 4 || (a0 & 3)) return 0;
        SW(c, a0, v1 - 1, n);
        at = upper(0xaa8c);
        a0 = word(0xaa8c);
        v1 = a0 * 60;
        ++stats.counts;
        n += 8;
        return 0x2464;
    case 0x2464:
        if (s5 + v1 > kRam - 128 || ((s5 + v1) & 3)) return 0;
        v1 = LW(c, s5 + v1 + 0x7c);
        n += 5;
        return int32_t(v1) <= 0 ? 0x2a2c : 0x2478;
    case 0x2478:
        n += 2;
        return 0x2a68;
    case 0x2a68:
        if (s2 > kRam - 4 || (s2 & 3)) return 0;
        at = upper(0xaa8c);
        a0 = word(0xaa8c) + 1;
        store(0xaa8c, a0);
        v1 = LW(c, s2);
        n += 8;
        return 0x2a88;
    case 0x2a88:
        v1 = a0 < v1;
        n += 3;
        return v1 ? 0x23e4 : 0x2a94;
    case 0x2a94:
        a0 = word(0xaa90) + 1;
        v1 = a0 < word(0xaaa0);
        at = upper(0xaa90);
        store(0xaa90, a0);
        n += 9;
        return v1 ? 0x23c8 : 0x2ab8;
    case 0x2ab8:
        if (!stackFits(56)) return 0;
        ra = LW(c, sp + 52);
        fp = LW(c, sp + 48);
        s7 = LW(c, sp + 44);
        s6 = LW(c, sp + 40);
        s5 = LW(c, sp + 36);
        s4 = LW(c, sp + 32);
        s3 = LW(c, sp + 28);
        s2 = LW(c, sp + 24);
        n += 8;
        return 0x2ad8;
    case 0x2ad8:
        if (!stackFits(56) || ra == base) return 0;
        s1 = LW(c, sp + 20);
        s0 = LW(c, sp + 16);
        sp += 56;
        n += 4;
        return ra - base;

    // KDT1 channel program, note-on and note-off. Resolve the current
    // track and MIDI channel from the slot, never from a cached pointer.
    case 0xddc: case 0x1bbc: case 0x1c44: case 0x1cec:
        return channel(pc);
    case 0x1cd8:
        if (!stackFits(40) || LW(c, sp + 32) == base) return 0;
        ra = LW(c, sp + 32);
        s1 = LW(c, sp + 28);
        s0 = LW(c, sp + 24);
        sp += 40;
        n += 5;
        return ra - base;
    case 0x1c3c:
        n += 2;
        return v0 ? 0x1cd8 : 0x1c44;
    }
    return step(pc);
}

uint32_t channel(unsigned pc)
{
    const unsigned slot = word(0x15f00);
    if (slot >= 32) return 0;
    const unsigned offset = slot * 0x598, seq = 0xaba4 + offset;
    const unsigned track = word(seq + 0x38);
    if (track >= 16) return 0;
    const unsigned channel = word(seq + 0x58 + 60 * track);
    if (channel >= 16) return 0;
    const unsigned instrument = seq + 0x418 + 20 * channel;
    bool check = pc == 0x1bbc && word(0xaa28) == 1;
    const unsigned cost = pc == 0xddc ? 27 : pc == 0x1cec ? 34 :
                          pc == 0x1bbc ? (check ? 32 : 47) : 37;
    if (!fits(cost) || (pc == 0xddc && ra == base) ||
        (pc == 0x1bbc && !canPush(40)) || (pc == 0x1c44 && !stackFits(40)))
        return 0;
    hi = 0;
    lo = offset;
    if (pc == 0xddc)
    {
        at = upper(0x15f00);
        t0 = offset;
        v1 = base + instrument;
        a1 = 20 * channel;
        a2 = channel;
        a3 = track;
        store(instrument, a0);
        ++stats.programs;
        n += cost;
        return ra - base;
    }
    if (pc == 0x1cec)
    {
        at = upper(0x15f00);
        t0 = offset;
        a2 = a0;
        a3 = track;
        v0 = base + instrument;
        v1 = channel * 20;
        a0 = word(seq);
        a1 = word(instrument);
        ++stats.releases;
        n += cost;
        return 0x3648;
    }
    if (pc == 0x1bbc)
    {
        sp -= 40;
        SW(c, sp + 32, ra, n);
        SW(c, sp + 28, s1, n);
        SW(c, sp + 24, s0, n);
        s0 = a1;
        s1 = a0;
        at = upper(0xaa28);
        if (check)
        {
            at = upper(0x15f00);
            a2 = slot;
            a1 = channel;
            v0 = base + seq + 0x58 + 60 * track;
            v1 = 60 * track;
            ra = base + 0x1c3c;
            n += cost;
            return 0x17b0;
        }
    }
    at = upper(0x15f00);
    t1 = base + seq;
    t0 = track;
    SW(c, sp + 16, t1 + 0x574, n);
    SW(c, sp + 20, t1 + 0x584, n);
    v0 = base + instrument;
    v1 = 20 * channel;
    a0 = word(seq);
    a1 = word(instrument);
    a2 = s1;
    a3 = s0;
    ra = base + 0x1cd8;
    n += cost;
    ++stats.notes;
    return 0x3910;
}
