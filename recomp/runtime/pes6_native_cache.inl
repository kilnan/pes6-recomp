// Texture binding for PES6_NATIVE_DRAW=exact. The two pools share a layout,
// but image and palette IDs have independent most-recently-used lists.
// Keep the guest lists authoritative across allocations, restores and yields.
namespace textureCache
{
constexpr uint32_t pools = 0x50AD90, tex0 = 0x50AD80;
constexpr uint32_t lookup = 0x1493F0, startPool = 0x14940C, visitNode = 0x149430, endPool = 0x1494A8;
PS2Runtime::RecompiledFunction originalLookup, originalUpload;
struct Counts
{
    uint64_t searches[2]{}, hits[2]{}, promotions = 0, resumed = 0, delegated = 0;
    uint64_t descriptors = 0, pairs = 0, binds = 0, resident = 0, flushes = 0;
    uint64_t uploads = 0, splits = 0;
} counts;

// Only ordinary, aligned RAM nodes can be promoted without the memory bus.
// A damaged link or a nonstandard resume goes back to the original at the
// current node, before any mutation. Never restart a partially charged walk.
uint8_t *nodeAt(uint8_t *ram, uint32_t addr)
{
    return addr && !(addr & 3u) && addr <= PS2_RAM_SIZE - 32u ? ram + addr : nullptr;
}

bool promote(uint8_t *ram, uint32_t slot, uint32_t first, uint32_t addr, uint8_t *node, R5900Context *ctx)
{
    const uint32_t prev = drawRead<uint32_t>(node + 8);
    const uint32_t next = drawRead<uint32_t>(node + 12);
    ResidentTexture item{ram + slot, nodeAt(ram, first), node, nodeAt(ram, prev), nodeAt(ram, next), addr, 0};
    if (!item.prev || !item.first || drawRead<uint32_t>(item.head) != first ||
        drawRead<uint32_t>(item.prev + 12) != addr ||
        (next && (!item.next || drawRead<uint32_t>(item.next + 8) != addr)))
        return false;
    item.promote();
    SET_GPR_S32(ctx, 4, prev);
    SET_GPR_S32(ctx, 3, first);
    ctx->branch_pc = 0x149484;
    ++counts.promotions;
    return true;
}

// 0x1493F0. The game pays a checkpoint for a non-null successor, the
// back edge of an empty pool, and the transition to the second pool.
// The cursor and last ID live in v0/v1 at a suspension, never on a host stack.
void find(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    auto delegate = [&] {
        ++counts.delegated;
        originalLookup(rdram, ctx, runtime);
    };
    const bool entry = ctx->pc == lookup;
    const uint32_t bank = entry ? GPR_U32(ctx, 4) : GPR_U32(ctx, 8) >> 5;
    uint32_t pool = entry ? 0 : GPR_U32(ctx, 9);
    if (bank > 1 || pool > 1)
        return delegate();
    if (entry)
    {
        ++counts.searches[bank];
        SET_GPR_U64(ctx, 1, 1);
        SET_GPR_U64(ctx, 7, pools);
        SET_GPR_U64(ctx, 8, bank * 32);
        SET_GPR_U64(ctx, 9, 0);
        ctx->in_delay_slot = false;
    }
    else
    {
        if (GPR_U32(ctx, 7) != pools || GPR_U32(ctx, 8) != bank * 32 ||
            (ctx->pc == visitNode && (!GPR_U32(ctx, 2) || GPR_U32(ctx, 6) != pools + pool * 68 + bank * 32 + 24)) ||
            (ctx->pc == endPool && GPR_U64(ctx, 2)))
            return delegate();
        ++counts.resumed;
    }

    for (;;)
    {
        const uint32_t slot = pools + pool * 68 + bank * 32 + 32;
        if (ctx->pc != endPool)
        {
            if (ctx->pc != visitNode)
            {
                const uint32_t first = drawRead<uint32_t>(rdram + slot);
                SET_GPR_S32(ctx, 4, first);
                SET_GPR_U64(ctx, 6, slot - 8);
                SET_GPR_S32(ctx, 2, first);
                ctx->branch_pc = first ? 0x149424 : 0x1494C8;
                ctx->pc = first ? visitNode : endPool;
                if (!first && runtime->eeCheckpointDue())
                    return;
            }
            const uint32_t first = GPR_U32(ctx, 4);
            uint32_t addr = GPR_U32(ctx, 2);
            for (unsigned steps = 0; addr; ++steps)
            {
                auto *node = nodeAt(rdram, addr);
                if (!node || steps >= 512)
                    return delegate();
                const int32_t id = drawRead<int32_t>(node + 28);
                // LW sign-extends. A zero ID and an ID with bit 31 set are legal.
                if (int64_t(id) == GPR_S64(ctx, 5))
                {
                    if (addr == first)
                        SET_GPR_S32(ctx, 3, id);
                    else if (!promote(rdram, slot, first, addr, node, ctx))
                        return delegate();
                    ++counts.hits[bank];
                    ctx->pc = GPR_U32(ctx, 31);
                    return;
                }
                addr = drawRead<uint32_t>(node + 12);
                SET_GPR_S32(ctx, 3, id);
                SET_GPR_S32(ctx, 2, addr);
                if (addr && runtime->eeCheckpointDue())
                    return;
            }
        }
        ++pool;
        SET_GPR_U64(ctx, 9, pool);
        if (pool == 2)
            break;
        SET_GPR_U64(ctx, 2, 1);
        ctx->pc = startPool;
        if (runtime->eeCheckpointDue())
            return;
    }
    SET_GPR_U64(ctx, 2, 0);
    ctx->branch_pc = 0x1494C0;
    ctx->pc = GPR_U32(ctx, 31);
}

// The four single-ID getters all share a 16-byte frame. Leave their
// original return entries installed for interrupted calls.
template <uint32_t bank, uint32_t offset>
void descriptor(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    ++counts.descriptors;
    const uint32_t from = ctx->pc + 12, sp = GPR_U32(ctx, 29) - 16;
    SET_GPR_S32(ctx, 29, sp);
    SET_GPR_U64(ctx, 5, GPR_U64(ctx, 4));
    WRITE64(sp, GPR_U64(ctx, 31));
    SET_GPR_U64(ctx, 4, bank);
    if (!drawCall(rdram, ctx, runtime, from, lookup))
        return;
    if (GPR_U64(ctx, 2))
        SET_GPR_U64(ctx, 2, READ64(GPR_U32(ctx, 2) + offset));
    SET_GPR_U64(ctx, 31, READ64(sp));
    SET_GPR_S32(ctx, 29, sp + 16);
    ctx->branch_pc = from + 24;
    ctx->pc = GPR_U32(ctx, 31);
}

// 0x147DA0. A partial hit still changes the image LRU. The palette
// is only searched if the image has a nonzero TEX0 contribution.
void pair(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    ++counts.pairs;
    const uint32_t sp = GPR_U32(ctx, 29) - 48;
    SET_GPR_S32(ctx, 29, sp);
    WRITE64(sp + 32, GPR_U64(ctx, 31));
    WRITE128((sp + 16) & ~15u, GPR_VEC(ctx, 17));
    SET_GPR_U64(ctx, 17, GPR_U64(ctx, 5));
    WRITE128(sp & ~15u, GPR_VEC(ctx, 16));
    if (!drawCall(rdram, ctx, runtime, 0x147DB0, 0x147D70))
        return;
    SET_GPR_U64(ctx, 16, GPR_U64(ctx, 2));
    if (GPR_U64(ctx, 16))
    {
        SET_GPR_U64(ctx, 4, GPR_U64(ctx, 17));
        if (!drawCall(rdram, ctx, runtime, 0x147DCC, 0x147D40, 0x147DBC))
            return;
        if (GPR_U64(ctx, 2))
            SET_GPR_U64(ctx, 2, GPR_U64(ctx, 2) | GPR_U64(ctx, 16));
    }
    SET_GPR_U64(ctx, 31, READ64(sp + 32));
    SET_GPR_VEC(ctx, 17, READ128((sp + 16) & ~15u));
    SET_GPR_VEC(ctx, 16, READ128(sp & ~15u));
    SET_GPR_S32(ctx, 29, sp + 48);
    ctx->branch_pc = 0x147DF0;
    ctx->pc = GPR_U32(ctx, 31);
}

// A miss needs the original resource resolver and the two allocators.
// Each allocator writes its own half of TEX0 and returns the VIF cursor.
// An existing resource can be resident in just one of the two banks.
bool loadMissing(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t sp)
{
    const uint64_t image = GPR_U64(ctx, 18), palette = GPR_U64(ctx, 17);
    auto resolve = [&](uint64_t id, uint32_t from) {
        if (!id)
        {
            SET_GPR_U64(ctx, 2, 0);
            ctx->branch_pc = from - 8;
            return true;
        }
        SET_GPR_U64(ctx, 4, id);
        return drawCall(rdram, ctx, runtime, from, 0x1454C0);
    };
    if (!resolve(image, 0x146D74))
        return false;
    SET_GPR_U64(ctx, 21, GPR_U64(ctx, 2));
    SET_GPR_U64(ctx, 20, GPR_U64(ctx, 2));
    ctx->branch_pc = 0x146D80;
    if (image != palette)
    {
        if (!resolve(palette, 0x146D90))
            return false;
        SET_GPR_U64(ctx, 20, GPR_U64(ctx, 2));
    }

    if (!GPR_U64(ctx, 21))
    {
        if (!GPR_U64(ctx, 20))
            return true;
        ctx->pc = 0x146DA4;
        if (runtime->eeCheckpointDue())
            return false;
    }
    SET_GPR_U64(ctx, 16, GPR_U64(ctx, 19));
    if (GPR_U64(ctx, 21))
    {
        SET_GPR_U64(ctx, 4, GPR_U64(ctx, 19));
        SET_GPR_U64(ctx, 5, GPR_U64(ctx, 21));
        SET_GPR_S32(ctx, 6, sp + 120);
        if (!drawCall(rdram, ctx, runtime, 0x146DB4, 0x149530))
            return false;
        SET_GPR_U64(ctx, 16, GPR_U64(ctx, 2));
    }
    else
    {
        SET_GPR_U64(ctx, 4, image);
        if (!drawCall(rdram, ctx, runtime, 0x146E48, 0x147D70))
            return false;
        WRITE64(sp + 120, GPR_U64(ctx, 2));
        ctx->branch_pc = 0x146E50;
        ctx->pc = 0x146DC0;
        if (runtime->eeCheckpointDue())
            return false;
    }

    if (GPR_U64(ctx, 20))
    {
        SET_GPR_U64(ctx, 4, GPR_U64(ctx, 16));
        SET_GPR_U64(ctx, 5, GPR_U64(ctx, 20));
        SET_GPR_S32(ctx, 6, sp + 112);
        if (!drawCall(rdram, ctx, runtime, 0x146DD0, 0x145D70))
            return false;
        SET_GPR_U64(ctx, 16, GPR_U64(ctx, 2));
    }
    else
    {
        SET_GPR_U64(ctx, 4, palette);
        if (!drawCall(rdram, ctx, runtime, 0x146E58, 0x147D40, 0x146DC0))
            return false;
        WRITE64(sp + 112, GPR_U64(ctx, 2));
        ctx->branch_pc = 0x146E60;
        ctx->pc = 0x146DDC;
        if (runtime->eeCheckpointDue())
            return false;
    }

    const uint64_t imageBits = READ64(sp + 120);
    const uint64_t bits = imageBits | READ64(sp + 112);
    SET_GPR_U64(ctx, 3, imageBits);
    WRITE64(sp + 120, bits);
    if (GPR_U64(ctx, 16) != GPR_U64(ctx, 19))
    {
        // Append the TEXFLUSH reference only when a transfer was emitted.
        ++counts.flushes;
        const uint32_t out = GPR_U32(ctx, 16);
        SET_GPR_S32(ctx, 19, out + 16);
        for (unsigned i = 0; i < 4; ++i)
        {
            const uint32_t word = READ32(0x376890 + i * 4);
            std::memcpy(&ctx->f[3 - i], &word, sizeof(word));
        }
        for (unsigned i = 0; i < 4; ++i)
        {
            uint32_t word;
            std::memcpy(&word, &ctx->f[3 - i], sizeof(word));
            WRITE32(out + i * 4, word);
        }
    }
    // Both branches join at 0x146E24, even if neither cursor advanced.
    SET_GPR_U64(ctx, 4, READ64(sp + 120));
    SET_GPR_U64(ctx, 3, 0x510000);
    WRITE64(tex0, GPR_U64(ctx, 4));
    return true;
}

// 0x146CF0. Keep the original frame for interruptions in any of the
// helpers. The no-ID case leaves the default TEX0 and advances no cursor.
void bind(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    ++counts.binds;
    const uint32_t sp = GPR_U32(ctx, 29) - 128;
    SET_GPR_S32(ctx, 29, sp);
    WRITE64(sp + 96, GPR_U64(ctx, 31));
    for (unsigned i = 0; i < 6; ++i)
        WRITE128((sp + 16 * i) & ~15u, GPR_VEC(ctx, 16 + i));
    SET_GPR_U64(ctx, 19, GPR_U64(ctx, 4));
    SET_GPR_U64(ctx, 18, GPR_U64(ctx, 5));
    SET_GPR_U64(ctx, 17, GPR_U64(ctx, 6));
    SET_GPR_U64(ctx, 2, 0x510000);
    SET_GPR_U64(ctx, 3, 0x664020000ull);
    WRITE64(sp + 120, 0);
    WRITE64(tex0, GPR_U64(ctx, 3));
    if (GPR_U64(ctx, 18) || GPR_U64(ctx, 17))
    {
        SET_GPR_U64(ctx, 4, GPR_U64(ctx, 18));
        SET_GPR_U64(ctx, 5, GPR_U64(ctx, 17));
        if (!drawCall(rdram, ctx, runtime, 0x146D50, 0x147DA0))
            return;
        SET_GPR_U64(ctx, 3, 0x510000);
        WRITE64(tex0, GPR_U64(ctx, 2));
        if (GPR_U64(ctx, 2))
            ++counts.resident;
        else if (!loadMissing(rdram, ctx, runtime, sp))
            return;
    }
    SET_GPR_U64(ctx, 2, GPR_U64(ctx, 19));
    SET_GPR_U64(ctx, 31, READ64(sp + 96));
    for (unsigned i = 0; i < 6; ++i)
        SET_GPR_VEC(ctx, 16 + i, READ128((sp + 16 * i) & ~15u));
    SET_GPR_S32(ctx, 29, sp + 128);
    ctx->branch_pc = 0x146E84;
    ctx->pc = GPR_U32(ctx, 31);
}

// 0x146E90. The allocators use a shared six-qword transfer header followed
// by IMAGE and REF tags. Keep the game's 0x4000 split for a transfer that
// won't fit a 15-bit IMAGE count. 0x146F88 remains a generated continuation.
void upload(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    constexpr uint32_t header = 0x376800;
    const uint32_t out = GPR_U32(ctx, 4), sp = GPR_U32(ctx, 29);
    // The original interleaves some loads and stores. Only batch a disjoint copy.
    const uint32_t physical = out & 0x1FFFFFFFu;
    if (physical > header - 96 && physical < header + 96)
    {
        ++counts.delegated;
        return originalUpload(rdram, ctx, runtime);
    }
    ++counts.uploads;
    for (unsigned i = 0; i < 96; i += 8)
    {
        const uint64_t word = READ64(header + i);
        WRITE64(out + i, word);
    }
    const uint64_t height = READ64(sp + 8), width = READ64(sp);
    WRITE64(out + 32, (GPR_U64(ctx, 5) << 32) | (GPR_U64(ctx, 7) << 48) | (GPR_U64(ctx, 6) << 56));
    WRITE64(out + 48, (GPR_U64(ctx, 10) << 32) | (GPR_U64(ctx, 11) << 48));
    WRITE64(out + 64, width | (height << 32));
    SET_GPR_U64(ctx, 2, 0x4000);
    SET_GPR_S32(ctx, 3, out + 96);
    SET_GPR_U64(ctx, 5, 0x5000000100000000ull);
    SET_GPR_U64(ctx, 6, 0x10000001);
    SET_GPR_U64(ctx, 7, 0x50000000);
    SET_GPR_U64(ctx, 12, 0x30000000);
    SET_GPR_U64(ctx, 13, 0x0800000000000000ull);
    SET_GPR_U64(ctx, 15, 0x8000);
    ctx->in_delay_slot = false;
    for (;;)
    {
        const uint32_t cursor = GPR_U32(ctx, 3);
        const uint32_t qwc = GPR_S64(ctx, 9) < 0x8000 ? GPR_U32(ctx, 9) : 0x4000;
        SET_GPR_S32(ctx, 14, qwc);
        SET_GPR_S32(ctx, 11, qwc | 0x30000000u);
        SET_GPR_U64(ctx, 9, GPR_U64(ctx, 9) - GPR_U64(ctx, 14));
        SET_GPR_U64(ctx, 10, GPR_U64(ctx, 11) | (GPR_U64(ctx, 8) << 32));
        SET_GPR_U64(ctx, 4, (GPR_U64(ctx, 14) | 0x50000000ull) << 32);
        WRITE64(cursor, GPR_U64(ctx, 13) | GPR_U64(ctx, 14));
        WRITE64(cursor + 8, 0);
        WRITE64(cursor + 16, GPR_U64(ctx, 10));
        WRITE64(cursor + 24, GPR_U64(ctx, 4));
        if (GPR_S64(ctx, 9) <= 0)
        {
            SET_GPR_S32(ctx, 2, cursor + 32);
            ctx->branch_pc = 0x147008;
            ctx->pc = GPR_U32(ctx, 31);
            return;
        }
        ++counts.splits;
        WRITE64(cursor + 32, GPR_U64(ctx, 6));
        WRITE64(cursor + 40, GPR_U64(ctx, 5));
        SET_GPR_S32(ctx, 4, qwc << 4);
        SET_GPR_U64(ctx, 8, GPR_U64(ctx, 8) + GPR_U64(ctx, 4));
        SET_GPR_S32(ctx, 3, cursor + 48);
        ctx->branch_pc = 0x147000;
        ctx->pc = 0x146F88;
        if (runtime->eeCheckpointDue())
            return;
    }
}

void install(PS2Runtime &runtime)
{
    originalLookup = runtime.lookupFunction(lookup);
    originalUpload = runtime.lookupFunction(0x146E90);
    if (!originalLookup || !originalUpload || runtime.lookupFunction(startPool) != originalLookup ||
        runtime.lookupFunction(visitNode) != originalLookup || runtime.lookupFunction(endPool) != originalLookup)
    {
        std::fprintf(stderr, "[native:lru] unexpected lookup entries, keeping game cache\n");
        return;
    }
    for (uint32_t pc : {lookup, startPool, visitNode, endPool})
        runtime.replaceFunction(pc, find);
    runtime.replaceFunction(0x147CE0, descriptor<0, 96>);
    runtime.replaceFunction(0x147D10, descriptor<0, 88>);
    runtime.replaceFunction(0x147D40, descriptor<1, 80>);
    runtime.replaceFunction(0x147D70, descriptor<0, 80>);
    runtime.replaceFunction(0x147DA0, pair);
    runtime.replaceFunction(0x146CF0, bind);
    runtime.replaceFunction(0x146E90, upload);
    std::atexit([] {
        const auto &c = counts;
        std::fprintf(stderr, "[native:lru] images %llu/%llu palettes %llu/%llu promotions %llu resumed %llu delegated %llu "
                             "descriptors %llu pairs %llu binds %llu resident %llu flushes %llu uploads %llu splits %llu\n",
                     c.hits[0], c.searches[0], c.hits[1], c.searches[1], c.promotions, c.resumed, c.delegated,
                     c.descriptors, c.pairs, c.binds, c.resident, c.flushes, c.uploads, c.splits);
    });
}
} // namespace textureCache
