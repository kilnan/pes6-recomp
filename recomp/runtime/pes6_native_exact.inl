// Included in pes6_native.cpp. The compact draw list changes the guest's
// scratchpad, ring and dispatch clock. In exact mode, emit their observable
// side effects while sourcing the native material from the template itself.
// All helper return PCs and backwards edges are real guest continuations.
// On interruption the existing dispatcher can finish in the generated code.
bool drawCall(uint8_t *ram, R5900Context *ctx, PS2Runtime *rt, uint32_t from, uint32_t to,
              uint32_t lastBranch = 0)
{
    // A JAL with a NOP delay slot leaves the preceding branch PC intact.
    ctx->branch_pc = lastBranch ? lastBranch : from;
    ctx->in_delay_slot = false;
    SET_GPR_U32(ctx, 31, from + 8);
    ctx->pc = to;
    return rt->dispatchGuestBranch(ram, ctx, to, from, from + 8, PS2Runtime::GuestBranchKind::DirectCall, "JAL");
}

PS2Runtime::RecompiledFunction s_material;
uint64_t g_exactMaterials = 0, g_exactTails = 0;

// 0x143EA0. Keep the two LRU operations, including the read on an
// unchanged index. They participate in the IOP clock via EE dispatch.
void exactMaterial(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t part = GPR_U32(ctx, 4), table = GPR_U32(ctx, 6);
    DirectPart d{};
    d.begin = GPR_U32(ctx, 5);
    if (GPR_U32(ctx, 31) != 0x143AB4 || !planDirectPart(d, rdram, ctx, part, table) || d.shadow)
    {
        s_material(rdram, ctx, runtime);
        return;
    }
    ++g_exactMaterials;
    const uint32_t gp = GPR_U32(ctx, 28), sp = GPR_U32(ctx, 29) - 128;
    SET_GPR_S32(ctx, 29, int32_t(sp));
    WRITE64(sp + 112, GPR_U64(ctx, 31));
    for (unsigned i = 0; i < 7; ++i)
        WRITE128(sp + 16 * i, GPR_VEC(ctx, 16 + i));

    const uint32_t alt = rdram[0x4FDFB0] ? rdram[0x4FDFB1] : READ8(part + 68);
    const uint32_t kernel = rdram[0x4FDFBD] ? 0x28 : (alt ? 0x1C : 0x1A);
    const uint32_t last = READ32(gp - 23392);
    SET_GPR_U64(ctx, 20, GPR_U64(ctx, 5));
    SET_GPR_U64(ctx, 22, d.tex0Flags);
    SET_GPR_U64(ctx, 21, 0x14000000u | kernel);
    SET_GPR_S32(ctx, 19, int32_t(d.material));
    SET_GPR_S32(ctx, 18, int32_t(d.texture));
    SET_GPR_U64(ctx, 17, d.tex1);
    SET_GPR_S32(ctx, 16, int32_t(d.index));
    SET_GPR_S32(ctx, 2, int32_t(last));
    SET_GPR_S32(ctx, 3, int32_t(READ32(table + 16) + d.index * 4));
    SET_GPR_S32(ctx, 4, int32_t(d.index * 4));
    SET_GPR_U64(ctx, 5, alt);
    SET_GPR_S32(ctx, 6, int32_t(d.palette));
    if (last != d.index)
    {
        SET_GPR_U64(ctx, 4, GPR_U64(ctx, 20));
        SET_GPR_U64(ctx, 5, GPR_U64(ctx, 18));
        if (!drawCall(rdram, ctx, runtime, 0x14401C, 0x146CF0))
            return;
        WRITE32(gp - 23392, d.index);
        SET_GPR_U64(ctx, 20, GPR_U64(ctx, 2));
        ctx->pc = 0x143FB8;
        if (runtime->eeCheckpointDue())
            return;
    }
    if (!drawCall(rdram, ctx, runtime, 0x143FB8, 0x146CE0))
        return;
    SET_GPR_U64(ctx, 3, d.tex0Flags | GPR_U64(ctx, 2));
    WRITE64(d.material + 32, GPR_U64(ctx, 3));
    if (d.tex1 & 0x1C)
    {
        SET_GPR_U64(ctx, 2, d.tex1 | READ64(READ32(gp - 23412) + 312));
        WRITE64(d.material + 48, GPR_U64(ctx, 2));
        SET_GPR_U64(ctx, 4, GPR_U64(ctx, 18));
        if (!drawCall(rdram, ctx, runtime, 0x144040, 0x149C20))
            return;
        WRITE64(d.material + 64, GPR_U64(ctx, 2));
        SET_GPR_U64(ctx, 4, GPR_U64(ctx, 18));
        if (!drawCall(rdram, ctx, runtime, 0x14404C, 0x149A80))
            return;
        WRITE64(d.material + 80, GPR_U64(ctx, 2));
        ctx->pc = 0x143FD4;
        if (runtime->eeCheckpointDue())
            return;
    }
    else
        WRITE64(d.material + 48, d.tex1);

    const uint32_t base = READ32(0x500EC0);
    SET_GPR_U64(ctx, 2, 0x04000000u);
    SET_GPR_U64(ctx, 3, 0x6C090000u);
    SET_GPR_U64(ctx, 4, GPR_U64(ctx, 20));
    SET_GPR_U64(ctx, 5, 144);
    SET_GPR_U64(ctx, 6, GPR_U64(ctx, 19));
    SET_GPR_U64(ctx, 7, 0);
    SET_GPR_S32(ctx, 8, int32_t(base | 0x6C090000u));
    SET_GPR_S32(ctx, 9, int32_t(base | 0x04000000u));
    SET_GPR_U64(ctx, 10, GPR_U64(ctx, 21));
    if (!drawCall(rdram, ctx, runtime, 0x143FFC, 0x144920))
        return;
    SET_GPR_U64(ctx, 3, 0x500000);
    SET_GPR_U64(ctx, 4, READ64(0x500EC0) ^ 0x200u);
    WRITE64(0x500EC0, GPR_U64(ctx, 4));
    SET_GPR_U64(ctx, 31, READ64(sp + 112));
    for (unsigned i = 0; i < 7; ++i)
        SET_GPR_VEC(ctx, 16 + i, READ128(sp + 16 * i));
    SET_GPR_S32(ctx, 29, int32_t(sp + 128));
    ctx->pc = GPR_U32(ctx, 31);
}

// 0x1435B0 under NoPacketGeometry: the geometry counts are all zero.
// Keep register upper halves from the header loads (subsequent SQs see them).
void exactPart(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t sp = GPR_U32(ctx, 29) - 160, gp = GPR_U32(ctx, 28);
    const uint32_t part = GPR_U32(ctx, 5), begin = GPR_U32(ctx, 6);
    const uint32_t parity = READ32(gp - 23396), header = 0x376760 + parity;
    SET_GPR_S32(ctx, 29, int32_t(sp));
    WRITE64(sp + 144, GPR_U64(ctx, 31));
    WRITE128(sp + 128, GPR_VEC(ctx, 30));
    for (unsigned i = 0; i < 8; ++i)
        WRITE128(sp + 16 * i, GPR_VEC(ctx, 16 + i));
    SET_GPR_U64(ctx, 30, GPR_U64(ctx, 7));
    SET_GPR_U64(ctx, 20, GPR_U64(ctx, 5));
    SET_GPR_VEC(ctx, 9, READ128(header));
    SET_GPR_VEC(ctx, 3, READ128(header + 16));
    SET_GPR_VEC(ctx, 2, READ128(header + 32));
    WRITE128(begin, GPR_VEC(ctx, 9));
    WRITE128(begin + 16, GPR_VEC(ctx, 3));
    WRITE128(begin + 32, GPR_VEC(ctx, 2));
    WRITE32(gp - 23396, parity ^ 0x30u);
    const uint32_t offset = READ32(part + 8);
    SET_GPR_S32(ctx, 2, int32_t(offset));
    SET_GPR_U64(ctx, 3, 0);
    SET_GPR_U64(ctx, 4, begin + 48);
    SET_GPR_U64(ctx, 5, 0);
    SET_GPR_S32(ctx, 6, int32_t(part + offset));
    SET_GPR_U64(ctx, 7, 0);
    SET_GPR_U64(ctx, 8, 0);
    if (!drawCall(rdram, ctx, runtime, 0x143630, 0x1440E0))
        return;

    const uint32_t row = GPR_U32(ctx, 2), type = READ8(part + 64);
    const uint32_t base = READ32(0x500EC0);
    SET_GPR_U64(ctx, 19, row);
    SET_GPR_S32(ctx, 16, int32_t(part + READ32(part + 40)));
    SET_GPR_U64(ctx, 18, 0);
    SET_GPR_U64(ctx, 21, 0);
    SET_GPR_S32(ctx, 22, int32_t(READ32(READ32(gp - 23412) + 4)));
    SET_GPR_U64(ctx, 23, READ32(part + 48));
    WRITE64(row, 0x10000002u);
    WRITE32(row + 8, base | 0x04000000u);
    WRITE32(row + 12, base | 0x6C010000u);
    SET_GPR_U64(ctx, 2, type);
    if (type == 1)
        SET_GPR_VEC(ctx, 2, READ128(part + 96));
    WRITE128(row + 16, type == 1 ? GPR_VEC(ctx, 2) : GPR_VEC(ctx, 0));
    SET_GPR_U64(ctx, 3, 1);
    SET_GPR_U64(ctx, 4, 0x6C010000u);
    SET_GPR_S32(ctx, 5, int32_t(base | 0x04000000u));
    SET_GPR_S32(ctx, 6, int32_t(base));
    if (!drawCall(rdram, ctx, runtime, 0x1436D8, 0x141C50))
        return;
    WRITE32(row + 32, GPR_U64(ctx, 2) ? 0x1400002Au : 0x14000002u);
    WRITE32(row + 36, 0);
    WRITE64(row + 40, 0);
    SET_GPR_U64(ctx, 16, row + 48);
    SET_GPR_U64(ctx, 4, READ64(0x500EC0) ^ 0x200u);
    WRITE64(0x500EC0, GPR_U64(ctx, 4));
    if (rdram[0x4FDFBC])
    {
        const uint32_t shadowBase = GPR_U32(ctx, 4);
        SET_GPR_U64(ctx, 2, 0x14000000u);
        SET_GPR_U64(ctx, 3, 0x6C050000u);
        SET_GPR_U64(ctx, 4, row + 48);
        SET_GPR_U64(ctx, 5, 80);
        SET_GPR_S32(ctx, 6, int32_t(READ32(gp - 32556)));
        SET_GPR_U64(ctx, 7, 0);
        SET_GPR_S32(ctx, 8, int32_t(shadowBase | 0x6C050000u));
        SET_GPR_S32(ctx, 9, int32_t(shadowBase | 0x04000000u));
        SET_GPR_U64(ctx, 10, 0x14000026u);
        if (!drawCall(rdram, ctx, runtime, 0x143B44, 0x144920))
            return;
        ctx->pc = 0x143B4C;
    }
    else
    {
        if (type >= 2 && type <= 4)
        {
            // Light constants, two vectors and the depth parameters.
            SET_GPR_U64(ctx, 17, type == 3 ? 14 : 12);
            SET_GPR_U64(ctx, 2, 0x01000000u);
            SET_GPR_U64(ctx, 3, 0x6C0D0000u);
            SET_GPR_U64(ctx, 4, row + 48);
            SET_GPR_U64(ctx, 5, 13);
            SET_GPR_S32(ctx, 6, int32_t(READ32(gp - 23400) + 1024));
            SET_GPR_U64(ctx, 7, 0x01000101u);
            SET_GPR_S32(ctx, 8, int32_t(READ32(0x500EC0) | 0x6C0D0000u));
            if (!drawCall(rdram, ctx, runtime, 0x1437A8, 0x1440E0))
                return;
            const uint32_t light = GPR_U32(ctx, 2);
            SET_GPR_U64(ctx, 16, light);
            WRITE64(light, 0x10000004u);
            WRITE32(light + 8, 0x01000101u);
            SET_GPR_S32(ctx, 6, int32_t(READ64(0x500EC0) + 13));
            SET_GPR_U64(ctx, 3, GPR_U64(ctx, 6) | 0x6C030000u);
            WRITE32(light + 12, GPR_U32(ctx, 3));
            SET_GPR_U64(ctx, 4, light + 16);
            SET_GPR_S32(ctx, 5, int32_t(part + 96));
            if (!drawCall(rdram, ctx, runtime, 0x1437F0, 0x1440B0))
                return;
            SET_GPR_U64(ctx, 4, light + 32);
            SET_GPR_S32(ctx, 5, int32_t(part + 112));
            if (!drawCall(rdram, ctx, runtime, 0x1437FC, 0x1440B0) ||
                !drawCall(rdram, ctx, runtime, 0x143804, 0x132990))
                return;
            uint32_t depth;
            std::memcpy(&depth, &ctx->f[0], sizeof(depth));
            WRITE32(light + 48, depth);
            WRITE32(light + 52, READ32(0x4FDFC0));
            WRITE32(light + 56, READ32(part + 72));
            depth = READ32(part + 76);
            std::memcpy(&ctx->f[0], &depth, sizeof(depth));
            WRITE32(light + 60, depth);
            SET_GPR_S32(ctx, 2, int32_t(READ32(0x500EC0) | 0x04000000u));
            SET_GPR_U64(ctx, 3, GPR_U64(ctx, 17) | 0x14000000u);
            SET_GPR_U64(ctx, 4, 0x04000000u);
            WRITE32(light + 64, GPR_U32(ctx, 2));
            WRITE32(light + 68, GPR_U32(ctx, 3));
            WRITE64(light + 72, 0);
            if (!drawCall(rdram, ctx, runtime, 0x14384C, 0x144090))
                return;
            SET_GPR_U64(ctx, 16, light + 80);
        }
        else
        {
            SET_GPR_U64(ctx, 3, type);
            SET_GPR_U64(ctx, 2, type == 6 ? 6 : 1);
        }
        SET_GPR_U64(ctx, 4, GPR_U64(ctx, 30));
        SET_GPR_S32(ctx, 5, int32_t(READ32(part + 52)));
        if (!drawCall(rdram, ctx, runtime, 0x14385C, 0x143290))
            return;
        if (GPR_U64(ctx, 2) || READ8(part + 65))
        {
            ++g_exactTails;
            ctx->pc = 0x143864; // animated UVs and special passes
        }
        else
        {
            SET_GPR_U64(ctx, 4, GPR_U64(ctx, 20));
            SET_GPR_U64(ctx, 5, GPR_U64(ctx, 16));
            SET_GPR_U64(ctx, 6, GPR_U64(ctx, 30));
            if (!drawCall(rdram, ctx, runtime, 0x143AAC, 0x143EA0))
                return;
            ctx->pc = 0x143AB4;
        }
    }
    s_part(rdram, ctx, runtime); // optional passes, common DMA flush and return
}
