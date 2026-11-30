// Included by game_hud.cpp inside its anonymous namespace (Regs, PES6_CALL, PES6_BACK and the register names come from
// there): 0xC82300, the marker over the controlled players (docs/REWRITE.md §8).
//
// 0xC82300 draws, for each of the 8 pads, the marker described by the record 0xCCCC30 + 44*i (filled just before by
// 0xC82DB0) into the marker state 0xCCC200 + 320*i (st):
//   - off (record +4 == 255, or nothing to show: st+300 == 0, record +12 bit 0 clear, or in a replay-like mode
//     0x591C09 == 7 / 0xBDA3E0() with bit 1 clear): st+296 = 0, nothing else;
//   - the element (record +28 -> st+60) and its blink (record +12 bits 2-3: a countdown st+304 from the table 0xCB4D60,
//     element 11 while it runs, st+306 its flag);
//   - the position: the controlled player's node on the screen (record +16/+20, centred coordinates) clamped to the
//     screen (0x1E5410() = screen height, *(s16 *)0x3F7794 = width): off the top/bottom/right/left edge (s4 = 2/1/4/3)
//     the marker becomes an arrow on that edge (st+308 vertical, st+309 horizontal, 16 px inside), with its distance
//     (stack +208/+212) giving its size (st+32 = 0.51 * (500 - max(dx, dy)), at least 44; -1 when on the screen);
//   - the frame (st+44, 16 bytes) from the rectangle 0xCB4DB0 (no blink) or 0xCB4D70 + 8*edge, copied when the edge
//     changed (st+36);
//   - drawn (0x2DCA30() != 0): kind 2/3 (st+40) by record +8 == *0xCCCC1C, the arrow's angle (atan2 of the offset,
//     0x1CD9D0) and length (sqrt, 0x1CD9E0) when on an edge, else linked into the two lists 0xCCCDB0/B4 and
//     0xCCCDA0/A4; the position st+16, then 0xC85CA0/0xC85E10/0xC85D60; not drawn: 0xC85950 + 0xC855F0;
//   then, when drawn, 0xC85220, 0xC84B60, 0xC84740 and the elements 102+i / 94+i shown by st+268 / st+112; else
//   0xC85480.
Result markerDraw(Guest &g)
{
    constexpr uint32_t kFrame = 224u;
    const uint32_t sp = g.sp() - kFrame;
    if (!Guest::isPlainRam(sp, kFrame))
        return Result::Declined;
    R5900Context *c = g.ctx();
    Regs R{c};
    auto rd32 = [&](uint32_t a) { return g.read<uint32_t>(a); };
    auto rd16 = [&](uint32_t a) { return uint32_t(int32_t(g.read<int16_t>(a))); };
    auto rd8 = [&](uint32_t a) { return uint64_t(g.read<uint8_t>(a)); };
    auto rdf = [&](uint32_t a) { return g.read<float>(a); };
    auto wr32 = [&](uint32_t a, uint32_t v) { g.write<uint32_t>(a, v); };
    auto wr16 = [&](uint32_t a, uint64_t v) { g.write<uint16_t>(a, uint16_t(v)); };
    auto wr8 = [&](uint32_t a, uint64_t v) { g.write<uint8_t>(a, uint8_t(v)); };
    auto wrf = [&](uint32_t a, float v) { g.write<float>(a, v); };
    auto mtc1 = [&](int f, uint32_t bits) { std::memcpy(&c->f[f], &bits, 4); };
    // c.lt.s / c.le.s: the condition bit of FCR31
    auto cond = [&](bool b) {
        c->fcr31 = b ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u);
        return b;
    };
    // a call whose delay slot is a nop: the recompiled code leaves branch_pc alone
#define MK_CALL0(target, site)                                                                                         \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!g.call((target), (site)))                                                                                 \
            return Result::Resumed;                                                                                    \
    } while (0)
    constexpr uint32_t kScreenH = 0x001E5410u; // returns the screen height in f0
    constexpr uint32_t kMinus16 = 0xC1800000u, kFive100 = 0x43FA0000u;

    // ---- frame: ra, s0-s5, f20
    R.s32(spr, sp);
    R.s32(v0, 16);
    g.write64(sp + 112, g.reg64(ra));
    R.s32(v1, sp + 192);
    g.write128(sp + 96, g.reg128(s5));
    g.write128(sp + 80, g.reg128(s4));
    g.write128(sp + 64, g.reg128(s3));
    g.write128(sp + 48, g.reg128(s2));
    g.write128(sp + 32, g.reg128(s1));
    g.write128(sp + 16, g.reg128(s0));
    c->branch_pc = 0x00C82328u;
    wrf(sp + 0, c->f[20]);
    // three local vectors cleared a byte at a time (16 bytes at +192, 8 at +216, 8 at +208): a checkpoint per byte
    struct Clear
    {
        uint32_t off, n, branch, head;
    };
    const Clear clears[3] = {{192, 16, 0x00C82328u, 0x00C82330u}, {216, 8, 0x00C82350u, 0x00C82358u}, {208, 8, 0x00C82378u, 0x00C82380u}};
    for (int k = 0; k < 3; ++k)
    {
        const Clear &cl = clears[k];
        if (k)
        {
            R.s32(v1, sp + cl.off);
            c->branch_pc = cl.branch;
            R.s32(v0, cl.n);
        }
        for (;;)
        {
            wr8(R.u32(v1), 0);
            R.s32(v0, R.u32(v0) - 1u);
            R.s32(v1, R.u32(v1) + 1u);
            if (R(v0) == 0u)
                break;
            if (g.backEdge(cl.head)) // (nop delay slot: branch_pc stays the beqz's)
                return Result::Resumed;
        }
    }

    // ---- s3: markers shown everywhere (not in the mode 0x591C09 == 7, and 0xBDA3E0() != 0)
    R.s32(v0, 0x00590000u);
    R.s32(v1, 7);
    R.u64(v0, rd8(0x00591C09u));
    if (R(v0) == R(v1))
    {
        c->branch_pc = 0x00C823A8u;
        R.s32(s3, 1);
    }
    else
    {
        MK_CALL0(0x00BDA3E0u, 0x00C823B0u);
        if (R(v0) == 0u)
        {
            c->branch_pc = 0x00C823B8u;
            R.u64(s3, 0);
        }
        else
            R.s32(s3, 1);
    }
    // ---- the four lists cleared (8 bytes each, through the game's memset 0x1C48E8)
    const uint32_t lists[5] = {0x00CCCDB0u, 0x00CCCDA8u, 0x00CCCDA0u, 0x00CCCD98u, 0x00CCCD90u};
    const uint32_t listSites[5] = {0x00C823D0u, 0x00C823E4u, 0x00C823F8u, 0x00C8240Cu, 0x00C82420u};
    for (int k = 0; k < 5; ++k)
    {
        R.s32(a0, 0x00CD0000u);
        R.u64(a1, 0);
        R.s32(a0, lists[k]);
        R.s32(a2, 8);
        PES6_CALL(0x001C48E8u, listSites[k]);
    }

    // ---- the 8 pads
    R.s32(s1, 0x00CD0000u);
    R.s32(s0, 0x00CD0000u);
    R.u64(s5, 0);
    R.s32(s1, 0x00CCC200u);
    R.s32(s0, 0x00CCCC30u);
    for (;;)
    {
        const uint32_t rec = R.u32(s0), st = R.u32(s1);
        // (the pad's work, until the loop's tail at 0xC82CE0)
        auto pad = [&]() -> Result {
            R.s32(v1, rd32(rec + 4));
            R.s32(v0, 255);
            wr8(st + 309, 0);
            R.s32(s2, 1);
            c->branch_pc = 0x00C8244Cu;
            wr8(st + 308, 0);
            if (R(v1) == R(v0)) // the pad is off
            {
                c->branch_pc = 0x00C82454u;
                wr32(st + 296, 0);
                return Result::Done;
            }
            R.s32(v0, rd32(st + 300));
            c->branch_pc = 0x00C82464u;
            wr32(st + 296, R.u32(v0));
            if (R(v0) == 0u)
                return Result::Done;
            R.u64(v1, rd8(rec + 12));
            R.u64(v0, R(v1) & 1u);
            if (R(v0) == 0u)
                return Result::Done;
            if (R(s3) == R(s2))
            {
                R.u64(v0, (R(v1) << 62) >> 63);
                if (R(v0) == 0u)
                {
                    c->branch_pc = 0x00C82494u;
                    wr32(st + 296, 0);
                    return Result::Done;
                }
                R.s32(v0, rd32(st + 300));
                wr32(st + 296, R.u32(v0));
            }
            // the element
            R.s32(v1, rd32(rec + 28));
            R.s32(v0, rd32(st + 60));
            if (R(v1) != R(v0))
                wr32(st + 60, R.u32(v1));
            // the blink
            R.u64(v0, rd8(rec + 12));
            R.u64(v0, R(v0) << 60);
            R.u64(v1, R(v0) >> 62);
            if (R(v1) != 0u)
            {
                R.s32(v0, rd16(st + 304));
                if (R(v0) == 0u)
                {
                    R.u64(v0, R(v1) < 4u ? 1u : 0u);
                    if (R(v0) == 0u)
                        R.s32(v1, 3);
                    R.s32(v0, 0x00CB0000u);
                    R.s32(v0, 0x00CB4D60u);
                    R.s32(v0, R.u32(v0) + R.u32(v1));
                    R.u64(a0, rd8(R.u32(v0)));
                    R.s32(v1, 11);
                    wr16(st + 304, R(a0));
                    R.s32(v0, 1);
                    wr32(st + 60, R.u32(v1));
                    c->branch_pc = 0x00C82510u;
                    wr16(st + 306, R(v0));
                }
            }
            else
            {
                R.s32(v1, rd16(st + 306));
                R.s32(v0, 1);
                if (R(v1) == R(v0))
                {
                    wr16(st + 304, 0);
                    wr16(st + 306, 0);
                }
            }
            R.s32(v0, rd16(st + 304));
            if (R.s64(v0) > 0)
            {
                R.s32(v0, R.u32(v0) - 1u);
                wr16(st + 304, R(v0));
            }
            R.u64(a0, R(s5));
            PES6_CALL(0x00C83110u, 0x00C82548u);

            // ---- the position, clamped to the screen
            c->f[0] = rdf(rec + 16);
            R.u64(s4, 0);
            c->f[20] = rdf(rec + 20);
            wrf(sp + 192, c->f[0]);
            wrf(sp + 216, c->f[0]);
            wrf(sp + 196, c->f[20]);
            wrf(sp + 220, c->f[20]);
            PES6_CALL(kScreenH, 0x00C82568u);
            R.s32(v0, kTwoBits);
            mtc1(2, kTwoBits);
            c->f[0] = g.fdiv(c->f[0], c->f[2]);
            c->f[1] = rdf(sp + 196);
            if (!cond(c->f[1] < c->f[0])) // below the bottom edge (y >= h/2)
            {
                MK_CALL0(kScreenH, 0x00C82598u);
                R.s32(v0, kTwoBits);
                mtc1(2, kTwoBits);
                c->f[0] = g.fdiv(c->f[0], c->f[2]);
                c->f[1] = rdf(sp + 196);
                c->f[0] = sub(c->f[1], c->f[0]);
                wrf(sp + 212, c->f[0]); // how far out
                PES6_CALL(kScreenH, 0x00C825BCu);
                R.s32(v0, kTwoBits);
                R.s32(s4, 2);
                mtc1(1, kTwoBits);
                R.u64(s2, 0);
                c->f[0] = g.fdiv(c->f[0], c->f[1]);
                R.s32(v0, 1);
                wr8(st + 308, R(v0));
                c->branch_pc = 0x00C825E0u;
                wrf(sp + 196, c->f[0]); // on the edge
            }
            else
            {
                MK_CALL0(kScreenH, 0x00C825E8u);
                R.s32(v0, kTwoBits);
                c->f[2] = neg(c->f[0]);
                mtc1(1, kTwoBits);
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                c->f[0] = rdf(sp + 196);
                if (cond(c->f[0] <= c->f[1])) // above the top edge
                {
                    MK_CALL0(kScreenH, 0x00C8261Cu);
                    R.s32(v0, kTwoBits);
                    c->f[2] = neg(c->f[0]);
                    mtc1(1, kTwoBits);
                    c->f[1] = g.fdiv(c->f[2], c->f[1]);
                    c->f[0] = rdf(sp + 196);
                    c->f[0] = sub(c->f[1], c->f[0]);
                    wrf(sp + 212, c->f[0]);
                    PES6_CALL(kScreenH, 0x00C82644u);
                    c->f[1] = neg(c->f[0]);
                    R.s32(v0, kTwoBits);
                    mtc1(0, kTwoBits);
                    R.s32(s4, 1);
                    c->f[0] = g.fdiv(c->f[1], c->f[0]);
                    wr8(st + 308, R(s4));
                    R.u64(s2, 0);
                    wrf(sp + 196, c->f[0]);
                }
            }
            // horizontally: the width *(s16 *)0x3F7794
            R.s32(v0, 0x003F0000u);
            R.s32(v1, rd16(0x003F7794u));
            c->f[3] = rdf(sp + 192);
            mtc1(0, R.u32(v1));
            R.s32(v0, kTwoBits);
            c->f[0] = fromInt(int32_t(R.u32(v1)));
            mtc1(2, kTwoBits);
            c->f[1] = g.fdiv(c->f[0], c->f[2]);
            // an arrow on a side edge: kept 16 px inside the top/bottom when also out vertically
            auto sideEdge = [&](uint32_t edge, float dist, uint32_t brBeqz, uint32_t site1, uint32_t site2, bool viaB) -> Result {
                R.s32(v1, 1);
                R.s32(s4, edge);
                c->f[0] = dist;
                wr8(st + 309, R(v1));
                R.u64(v0, rd8(st + 308));
                wrf(sp + 192, c->f[1]);
                c->branch_pc = brBeqz;
                wrf(sp + 208, c->f[0]);
                if (R(v0) == 0u)
                    return Result::Done;
                R.u64(s2, R(v1));
                wr8(st + 308, 0);
                wrf(sp + 196, c->f[20]);
                PES6_CALL(kScreenH, site1);
                R.s32(v1, kTwoBits);
                R.s32(v0, kMinus16);
                mtc1(2, kTwoBits);
                c->f[2] = g.fdiv(c->f[0], c->f[2]);
                mtc1(0, kMinus16);
                c->f[0] = sub(c->f[2], c->f[0]);
                c->f[1] = rdf(sp + 196);
                if (cond(c->f[1] < c->f[0]))
                    return Result::Done;
                MK_CALL0(kScreenH, site2);
                R.s32(v1, kTwoBits);
                R.s32(v0, kMinus16);
                mtc1(1, kTwoBits);
                c->f[1] = g.fdiv(c->f[0], c->f[1]);
                mtc1(0, kMinus16);
                c->f[0] = sub(c->f[1], c->f[0]);
                if (viaB)
                    c->branch_pc = 0x00C82730u;
                wrf(sp + 196, c->f[0]);
                return Result::Done;
            };
            if (!cond(c->f[3] < c->f[1])) // right edge
            {
                if (sideEdge(4, sub(c->f[3], c->f[1]), 0x00C826C0u, 0x00C826D0u, 0x00C82708u, true) == Result::Resumed)
                    return Result::Resumed;
            }
            else
            {
                R.u64(v0, uint64_t(int64_t(R(v1) << 48) >> 48));
                R.s32(v0, 0u - R.u32(v0));
                mtc1(0, R.u32(v0));
                c->f[0] = fromInt(int32_t(R.u32(v0)));
                c->f[1] = g.fdiv(c->f[0], c->f[2]);
                if (cond(c->f[3] <= c->f[1])) // left edge
                    if (sideEdge(3, sub(c->f[1], c->f[3]), 0x00C82780u, 0x00C82790u, 0x00C827C8u, false) == Result::Resumed)
                        return Result::Resumed;
            }

            // ---- the arrow's size from its distance: 0.51 * (500 - max(dx, dy)), at least 44; -1 = no arrow
            bool arrow = rd8(st + 309) != 0u;
            R.u64(v0, rd8(st + 309));
            if (!arrow)
            {
                R.u64(v0, rd8(st + 308));
                arrow = R(v0) != 0u;
            }
            if (arrow)
            {
                c->f[0] = rdf(sp + 212);
                c->f[2] = rdf(sp + 208);
                if (cond(c->f[2] <= c->f[0]))
                {
                    c->branch_pc = 0x00C8281Cu;
                    c->f[2] = c->f[0];
                }
                R.s32(v0, kFive100);
                mtc1(0, kFive100);
                if (!cond(c->f[2] <= c->f[0]))
                    c->f[2] = c->f[0];
                R.s32(v0, 0x3F020000u);
                R.u64(v1, R(v0) | 0x8F5Cu);
                R.s32(v0, kFive100);
                mtc1(0, kFive100);
                c->f[0] = sub(c->f[0], c->f[2]);
                mtc1(1, R.u32(v1));
                c->f[0] = mul(c->f[1], c->f[0]);
                mtc1(0, uint32_t(truncToInt(c->f[0])));
                {
                    uint32_t bits;
                    std::memcpy(&bits, &c->f[0], 4);
                    R.s32(v0, bits);
                }
                R.u64(v0, uint64_t(int64_t(R(v0) << 56) >> 56));
                R.u64(v0, R(v0) & 0xFFu);
                R.u64(at, R.s64(v0) < 44 ? 1u : 0u);
                if (R(at) != 0u)
                    R.u64(v0, 44);
                c->branch_pc = 0x00C82890u;
                wr8(st + 32, R(v0));
            }
            else
            {
                R.s32(v0, 0xFFFFFFFFu);
                wr8(st + 32, R(v0));
            }
            R.s32(v0, 1);
            if (R(s3) == R(v0))
            {
                bool hide = true;
                R.u64(v0, rd8(st + 309));
                if (R(v0) == 0u)
                {
                    R.u64(v0, rd8(st + 308));
                    hide = R(v0) != 0u;
                }
                if (hide)
                    wr32(st + 296, 0);
            }

            // ---- the frame rectangle (st+44), copied when shown and the edge changed
            auto rect = [&](uint32_t table, bool byEdge, uint32_t off, uint32_t site) -> bool {
                R.s32(v0, 0x00CB0000u);
                if (byEdge)
                {
                    R.s32(v1, R.u32(s4) << 3);
                    R.s32(v0, table);
                    R.s32(v0, R.u32(v0) + R.u32(v1));
                    R.s32(a0, st + 44u);
                }
                else
                {
                    R.s32(a0, st + 44u);
                    R.s32(v0, table);
                }
                const uint32_t t = R.u32(v0);
                R.s32(t0, rd16(t + 0));
                R.s32(a1, sp + off);
                R.s32(a3, rd16(t + 2));
                R.s32(a2, 16);
                R.s32(v1, rd16(t + 4));
                wr16(sp + off + 0, R(t0));
                wr16(sp + off + 8, R(t0));
                R.s32(v0, rd16(t + 6));
                R.s32(v1, R.u32(t0) + R.u32(v1));
                wr16(sp + off + 2, R(a3));
                wr16(sp + off + 6, R(a3));
                R.s32(v0, R.u32(a3) + R.u32(v0));
                wr16(sp + off + 4, R(v1));
                wr16(sp + off + 12, R(v1));
                wr16(sp + off + 10, R(v0));
                wr16(sp + off + 14, R(v0));
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(0x001C4730u, site); // the game's memcpy
            };
            MK_CALL0(0x002DCA30u, 0x00C828D0u);
            if (R(v0) != 0u)
            {
                wr32(st + 36, R.u32(s4));
                PES6_CALL(0x002DCA30u, 0x00C828E0u);
                if (R(v0) != 0u)
                {
                    if (!rect(0x00CB4DB0u, false, 176, 0x00C82938u))
                        return Result::Resumed;
                }
                else if (!rect(0x00CB4D70u, true, 160, 0x00C82998u))
                    return Result::Resumed;
            }
            else
            {
                R.s32(v0, rd32(st + 36));
                if (R(s4) != R(v0))
                {
                    wr32(st + 36, R.u32(s4));
                    PES6_CALL(0x002DCA30u, 0x00C829B4u);
                    if (R(v0) != 0u)
                    {
                        if (!rect(0x00CB4DB0u, false, 144, 0x00C82A0Cu))
                            return Result::Resumed;
                    }
                    else if (!rect(0x00CB4D70u, true, 128, 0x00C82A70u))
                        return Result::Resumed;
                }
            }
            R.s32(v1, rd32(rec + 24));
            R.s32(v0, rd32(st + 240));
            if (R(v1) != R(v0))
                wr32(st + 240, R.u32(v1));
            if (R(s2) != 0u) // 16 px higher (above the player), unless clamped to the top or bottom edge
            {
                c->f[1] = rdf(sp + 196);
                R.s32(v0, kMinus16);
                mtc1(0, kMinus16);
                c->f[0] = add(c->f[1], c->f[0]);
                wrf(sp + 196, c->f[0]);
            }

            // ---- drawn or not
            MK_CALL0(0x002DCA30u, 0x00C82AB0u);
            if (R(v0) == 0u)
            {
                R.s32(a0, st + 16u);
                R.s32(a1, sp + 192u);
                R.s32(a2, 16);
                PES6_CALL(0x001C4730u, 0x00C82CB8u);
                R.s32(v0, rd32(st + 156));
                R.u64(a0, R(s5));
                R.u64(v0, R(v0) | 1u);
                wr32(st + 156, R.u32(v0));
                PES6_CALL(0x00C85950u, 0x00C82CCCu);
                R.u64(a0, R(s5));
                PES6_CALL(0x00C855F0u, 0x00C82CD4u);
                return Result::Done;
            }
            R.s32(v0, 0x00CD0000u);
            wr32(st + 108, R.u32(s5));
            R.s32(v0, rd32(0x00CCCC04u));
            c->branch_pc = 0x00C82ACCu;
            wr32(st + 276, R.u32(s5));
            if (R(v0) == 0u)
            {
                R.s32(v0, 0x00CD0000u);
                R.s32(v1, rd32(rec + 8));
                R.s32(v0, rd32(0x00CCCC1Cu));
                if (R(v0) == R(v1))
                {
                    R.s32(v0, 2);
                    c->branch_pc = 0x00C82AECu;
                }
                else
                    R.s32(v0, 3);
                wr32(st + 40, R.u32(v0));
            }
            bool edge = rd8(st + 309) != 0u;
            R.u64(v0, rd8(st + 309));
            if (!edge)
            {
                R.u64(v0, rd8(st + 308));
                edge = R(v0) != 0u;
            }
            if (edge)
            {
                // the arrow: length sqrt(dx^2 + dy^2) and angle atan2(dy, dx) - pi/2 in (-pi, pi]
                c->f[1] = rdf(sp + 220);
                c->f[2] = rdf(st + 84);
                c->f[0] = rdf(sp + 216);
                c->f[1] = sub(c->f[1], c->f[2]);
                c->f_acc = mul(c->f[1], c->f[1]);
                wrf(sp + 220, c->f[1]);
                c->f[12] = add(c->f_acc, mul(c->f[0], c->f[0]));
                PES6_CALL(0x001CD9E0u, 0x00C82B30u); // sqrtf
                c->f[12] = rdf(sp + 220);
                c->f[13] = rdf(sp + 216);
                wrf(st + 124, c->f[0]);
                PES6_CALL(0x001CD9D0u, 0x00C82B40u); // atan2f
                R.s32(v1, 0x3FC90000u);
                R.s32(v0, 0xC0490000u);
                R.u64(v1, R(v1) | 0x0FDBu);
                R.u64(v0, R(v0) | 0x0FDBu);
                mtc1(1, R.u32(v1));
                c->f[1] = sub(c->f[0], c->f[1]);
                mtc1(0, R.u32(v0));
                if (cond(c->f[1] < c->f[0]))
                {
                    R.s32(v0, 0x40C90000u);
                    R.u64(v0, R(v0) | 0x0FDBu);
                    mtc1(0, R.u32(v0));
                    c->f[1] = add(c->f[1], c->f[0]);
                }
                wr32(st + 128, 0);
                wr32(st + 132, 0);
                R.u64(a0, R(s1));
                wrf(st + 136, c->f[1]);
                PES6_CALL(0x00C85CA0u, 0x00C82B9Cu);
                R.s32(a0, st + 36u);
                PES6_CALL(0x00C85E10u, 0x00C82BA4u);
            }
            else
            {
                // on the screen: linked at the end of the lists 0xCCCDB0/B4 (st) and 0xCCCDA0/A4 (st+36)
                wr32(st + 128, 0);
                R.s32(v0, 0x00CD0000u);
                wr32(st + 132, 0);
                wr32(st + 136, 0);
                wr32(st + 312, 0);
                R.s32(v0, rd32(0x00CCCDB0u));
                c->branch_pc = 0x00C82BD0u;
                wr32(st + 316, 0);
                if (R(v0) == 0u)
                {
                    R.s32(v1, 0x00CD0000u);
                    R.s32(v0, 0x00CD0000u);
                    wr32(0x00CCCDB0u, R.u32(s1));
                    c->branch_pc = 0x00C82BE4u;
                    wr32(0x00CCCDB4u, R.u32(s1));
                }
                else
                {
                    R.s32(v0, 0x00CD0000u);
                    R.s32(a0, rd32(0x00CCCDB4u));
                    R.s32(v1, 0x00CD0000u);
                    wr32(R.u32(a0) + 316, R.u32(s1));
                    R.s32(v0, 0x00CD0000u);
                    R.s32(v1, rd32(0x00CCCDB4u));
                    wr32(st + 312, R.u32(v1));
                    wr32(0x00CCCDB4u, R.u32(s1));
                }
                R.s32(v0, 0x00CD0000u);
                R.s32(v0, rd32(0x00CCCDA0u));
                wr32(st + 148, 0);
                c->branch_pc = 0x00C82C1Cu;
                wr32(st + 152, 0);
                if (R(v0) == 0u)
                {
                    R.s32(v1, st + 36u);
                    R.s32(v0, 0x00CD0000u);
                    wr32(0x00CCCDA0u, R.u32(v1));
                    R.s32(v0, 0x00CD0000u);
                    c->branch_pc = 0x00C82C34u;
                    wr32(0x00CCCDA4u, R.u32(v1));
                }
                else
                {
                    R.s32(v0, 0x00CD0000u);
                    R.s32(a0, rd32(0x00CCCDA4u));
                    R.s32(a1, st + 36u);
                    R.s32(v1, 0x00CD0000u);
                    wr32(R.u32(a0) + 116, R.u32(a1));
                    R.s32(v0, 0x00CD0000u);
                    R.s32(v1, rd32(0x00CCCDA4u));
                    wr32(0x00CCCDA4u, R.u32(a1));
                    wr32(st + 148, R.u32(v1));
                }
            }
            R.s32(a0, st + 16u);
            R.s32(a1, sp + 192u);
            R.s32(a2, 16);
            PES6_CALL(0x001C4730u, 0x00C82C70u); // the position into st+16
            R.s32(v1, rd32(st + 156));
            c->f[1] = rdf(sp + 216);
            c->f[0] = rdf(sp + 220);
            R.s32(v0, st + 36u);
            R.s32(a0, st + 160u);
            R.u64(v1, R(v1) | 1u);
            wr32(st + 156, R.u32(v1));
            wrf(st + 96, c->f[1]);
            wrf(st + 100, c->f[0]);
            wr32(st + 284, R.u32(v0));
            PES6_CALL(0x00C85D60u, 0x00C82C9Cu);
            return Result::Done;
        };
        if (pad() == Result::Resumed)
            return Result::Resumed;
        R.s32(s5, R.u32(s5) + 1u);
        R.u64(v0, R.s64(s5) < 8 ? 1u : 0u);
        R.s32(s1, st + 320u);
        R.s32(s0, rec + 44u);
        if (R(v0) == 0u)
            break;
        PES6_BACK(0x00C82CECu, 0x00C8243Cu);
    }

    // ---- after the 8 pads
    MK_CALL0(0x002DCA30u, 0x00C82CF4u);
    if (R(v0) != 0u)
    {
        MK_CALL0(0x00C85220u, 0x00C82D04u);
        MK_CALL0(0x00C84B60u, 0x00C82D0Cu);
        MK_CALL0(0x00C84740u, 0x00C82D14u);
        R.s32(s0, 0x00CD0000u);
        R.u64(s1, 0);
        R.s32(s0, 0x00CCC200u);
        for (;;)
        {
            const uint32_t st = R.u32(s0);
            R.s32(v0, rd32(st + 296));
            R.u64(v0, 0u < R(v0) ? 1u : 0u);
            R.s32(a0, R.u32(s1) + 102u);
            if (R(v0) != 0u)
            {
                R.s32(v0, rd32(st + 268));
                R.u64(v0, 0u < R(v0) ? 1u : 0u);
            }
            R.u64(a1, R(v0) & 0xFFu);
            PES6_CALL(0x00C897C0u, 0x00C82D40u);
            R.s32(v0, rd32(st + 296));
            R.u64(v0, 0u < R(v0) ? 1u : 0u);
            R.s32(a0, R.u32(s1) + 94u);
            if (R(v0) != 0u)
            {
                R.s32(v0, rd32(st + 112));
                R.u64(v0, 0u < R(v0) ? 1u : 0u);
            }
            R.u64(a1, R(v0) & 0xFFu);
            PES6_CALL(0x00C897C0u, 0x00C82D60u);
            R.s32(s1, R.u32(s1) + 1u);
            R.u64(v1, R.s64(s1) < 8 ? 1u : 0u);
            R.s32(s0, st + 320u);
            if (R(v1) == 0u)
                break;
            PES6_BACK(0x00C82D70u, 0x00C82D28u);
        }
        c->branch_pc = 0x00C82D78u;
    }
    else
        MK_CALL0(0x00C85480u, 0x00C82D80u);
    R.u64(ra, g.read<uint64_t>(sp + 112));
    c->f[20] = rdf(sp + 0);
    SET_GPR_VEC(c, s5, g.read<__m128i>(sp + 96));
    SET_GPR_VEC(c, s4, g.read<__m128i>(sp + 80));
    SET_GPR_VEC(c, s3, g.read<__m128i>(sp + 64));
    SET_GPR_VEC(c, s2, g.read<__m128i>(sp + 48));
    SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 32));
    SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 16));
    R.s32(spr, sp + kFrame);
    c->branch_pc = 0x00C82DA8u; // (its jr ra)
    c->in_delay_slot = false;
    g.ret();
    return Result::Done;
#undef MK_CALL0
}

void addMarkerRewrites()
{
    Rewrite marker{"Pes6Hud_MarkerDraw", "hud", 0x00C82300u, &markerDraw, false, 7000, 2000, 4096, 0, {}};
    marker.image = "game";
    marker.wholeRam = true;
    add(marker);
}
