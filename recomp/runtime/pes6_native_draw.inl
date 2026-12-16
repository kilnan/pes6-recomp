// Included inside pes6_native.cpp's EE hooks. PES6_NATIVE_DRAW uses the original
// draw order (two zero-length tags) and keeps only texture-cache operations on
// the guest. The caller's continuation is also the return point of each helper.
enum class DrawMode { Off, Material, Textures, Exact };
DrawMode g_drawMode = DrawMode::Off;
struct DrawStats
{
    uint64_t completed = 0, rejected = 0, resumed = 0, flushes = 0;
    uint64_t resident = 0, binds = 0, detached = 0, uploadQwc = 0, kept = 0;
} g_drawStats;

struct DirectPart
{
    enum Phase { Begin, Bound, Mip1, Mip2, Ready } phase = Begin;
    uint32_t seq, begin, end, material, index = 0, texture = 0, palette = 0;
    uint64_t tex0Flags = 0, tex1 = 0;
    bool shadow, toggle;
    CPart census;
};
using ReturnSite = std::pair<uint32_t, uint32_t>;
std::map<ReturnSite, DirectPart> g_directParts;

void reportDirectParts()
{
    const auto &s = g_drawStats;
    std::fprintf(stderr, "[native:draw] %llu parts, %llu rejected, %llu resumed, %llu pending, %llu flushes, "
                 "%llu resident pairs, %llu binds, %llu detached (%llu QWC), %llu kept on VIF\n",
                 s.completed, s.rejected, s.resumed, (unsigned long long)g_directParts.size(), s.flushes,
                 s.resident, s.binds, s.detached, s.uploadQwc, s.kept);
}

template <typename T> T drawRead(const uint8_t *p)
{
    T v;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

template <typename T> void drawWrite(uint8_t *p, T v)
{
    std::memcpy(p, &v, sizeof(v));
}

// Accept only main RAM and its aliases. No masked scratchpad, VU memory or IO.
uint8_t *drawRam(uint8_t *ram, uint32_t addr, uint32_t bytes)
{
    const uint32_t phys = addr & 0x1FFFFFFFu;
    return phys && bytes <= PS2_RAM_SIZE && phys <= PS2_RAM_SIZE - bytes ? ram + phys : nullptr;
}

// Everything needed to choose a material must be valid before we touch guest state.
// The template is shared with the game's other draw paths and must stay current.
bool planDirectPart(DirectPart &d, uint8_t *ram, R5900Context *ctx, uint32_t part, uint32_t table)
{
    if (d.begin < 0x70000010u || d.begin > 0x70001820u)
        return false;
    const auto *p = drawRam(ram, part, 128);
    if (!p)
        return false;
    const uint32_t gp = GPR_U32(ctx, 28);
    if (gp - 23412u != 0x003E97FCu)
        return false;
    d.shadow = ram[0x4FDFBC] != 0;
    d.material = drawRead<uint32_t>(ram + gp - (d.shadow ? 32556 : 32560));
    d.toggle = false; // header and final material each toggle once
    // Unlike the model and texture tables, both template pointers select
    // the reserved top quarter of SPR (separate from the packet ring).
    if (d.material < 0x70003000u || d.material > 0x70004000u - 432u - 144u)
        return false;
    if (d.shadow)
        return true;

    if (ram[0x4FDFB6])
        d.material += 432;
    const auto *a = drawRam(ram, table, 24);
    const auto *t = drawRam(ram, part + drawRead<uint32_t>(p + 60), 16);
    d.index = drawRead<uint32_t>(p + 52);
    if (!a || !t || d.index >= PS2_RAM_SIZE / 4u)
        return false;
    const uint32_t offset = d.index * 4;
    auto resolve = [&](unsigned field, uint32_t &key) {
        const auto *ids = drawRam(ram, drawRead<uint32_t>(a + field), offset + 4);
        if (!ids)
            return false;
        key = drawRead<uint32_t>(ids + offset);
        if (!key)
        {
            const auto *defaults = drawRam(ram, drawRead<uint32_t>(ram + gp - 23376), offset + 4);
            if (!defaults)
                return false;
            key = drawRead<uint32_t>(defaults + offset);
        }
        return true;
    };
    if (!resolve(16, d.texture) || !resolve(20, d.palette))
        return false;
    const uint32_t uv = drawRead<uint32_t>(a + 12);
    const auto *flags = drawRam(ram, uv, d.index + 1);
    if (uv && !flags)
        return false;
    const bool lit = p[64] == 2 || p[64] == 3;
    d.toggle = lit != (flags && flags[d.index]); // lighting and UV each toggle once
    d.tex0Flags = p[64] == 3 ? (uint64_t(24) << 32) : drawRead<uint64_t>(ram + 0x4FDFA0);
    d.tex1 = drawRead<uint64_t>(t + 8);
    return !(d.tex1 & 0x1Cu) || drawRam(ram, drawRead<uint32_t>(ram + gp - 23412), 320);
}

// 0x147DA0: an ID hit needs no new upload. Look up both components
// before mutating either list. On a miss the existing allocator must see
// the original LRU order. Nodes have two independent link pairs. Only
// the links at +8 and +12 belong to 0x1493F0.
struct ResidentTexture
{
    uint8_t *head, *first, *node, *prev, *next;
    uint32_t address;
    uint64_t bits;

    void promote() const
    {
        if (node == first)
            return;
        const uint32_t before = drawRead<uint32_t>(node + 8);
        const uint32_t after = drawRead<uint32_t>(node + 12);
        drawWrite(prev + 12, after);
        if (next)
            drawWrite(next + 8, before);
        drawWrite(node + 8, 0u);
        drawWrite(node + 12, drawRead<uint32_t>(head));
        drawWrite(first + 8, address);
        drawWrite(head, address);
    }
};

bool lookupResident(uint8_t *ram, uint32_t bank, uint32_t id, ResidentTexture &out)
{
    if (!id)
        return false;
    for (unsigned pool = 0; pool < 2; ++pool)
    {
        auto *head = ram + 0x50AD90 + 68 * pool + 32 * bank + 32;
        uint32_t addr = drawRead<uint32_t>(head);
        auto *first = drawRam(ram, addr, 88);
        uint32_t prev = 0;
        // A corrupt or unexpectedly long list must not trap the host.
        for (unsigned n = 0; addr; ++n)
        {
            auto *node = drawRam(ram, addr, 88);
            if (!node || n >= 512 || drawRead<uint32_t>(node + 8) != prev)
                return false;
            const uint32_t next = drawRead<uint32_t>(node + 12);
            if (drawRead<uint32_t>(node + 28) == id)
            {
                auto *tail = drawRam(ram, next, 88);
                if (next && (!tail || drawRead<uint32_t>(tail + 8) != addr))
                    return false;
                out = {head, first, node, drawRam(ram, prev, 88), tail, addr, drawRead<uint64_t>(node + 80)};
                return out.bits != 0;
            }
            prev = addr;
            addr = next;
        }
    }
    return false;
}

bool bindResident(uint8_t *ram, const DirectPart &d)
{
    ResidentTexture texture{}, palette{};
    if (!lookupResident(ram, 0, d.texture, texture) || !lookupResident(ram, 1, d.palette, palette))
        return false;
    texture.promote();
    palette.promote();
    drawWrite(ram + 0x50AD80, texture.bits | palette.bits);
    ++g_drawStats.resident;
    return true;
}

// 0x146E90 emits a six-QW DIRECT (transfer registers + IMAGE tag) and a REF
// to the texels. Snapshot each source on the EE thread. Reject split images,
// nonstandard tags or ranges as a unit, leaving the original chain in place.
bool detachTexture(uint8_t *ram, const DirectPart &d, std::vector<uint8_t> &gif)
{
    if (d.end <= d.begin || d.end > 0x70004000u || (d.end & 15u))
        return false;
    const uint8_t *p = getMemPtr(ram, d.begin);
    const uint8_t *limit = p + (d.end - d.begin);
    while (limit - p >= 128)
    {
        if (drawRead<uint32_t>(p) != 0x10000006u || drawRead<uint32_t>(p + 8) ||
            drawRead<uint32_t>(p + 12) != 0x50000006u)
            return false;
        const uint64_t image = drawRead<uint64_t>(p + 96);
        const uint32_t n = image & 0x7FFFu;
        const uint32_t src = drawRead<uint32_t>(p + 116);
        const auto *data = drawRam(ram, src, n * 16);
        if (!data || !n || ((image >> 58) & 3u) != 2u || (src & 15u) ||
            drawRead<uint32_t>(p + 112) != (0x30000000u | n) || drawRead<uint32_t>(p + 120) ||
            drawRead<uint32_t>(p + 124) != (0x50000000u | n))
            return false;
        gif.insert(gif.end(), p + 16, p + 112);
        gif.insert(gif.end(), data, data + n * 16);
        p += 128;
    }
    // Final REF is itself a DIRECT containing TEXFLUSH.
    if (limit - p != 16 || std::memcmp(p, ram + 0x376890, 16) != 0 ||
        drawRead<uint32_t>(ram + 0x37686C) != 0x50000002u)
        return false;
    gif.insert(gif.end(), ram + 0x376870, ram + 0x376890);
    return true;
}

// The original 6 KiB threshold and ring allocation still apply. Only on
// overflow, enter the common DMA tail at the cursor check with its ABI frame.
// A checkpoint in the tail then has exactly the stack it needs to resume.
void returnDirectPart(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t cursor)
{
    SET_GPR_U32(ctx, 2, cursor);
    if (cursor < 0x70001800u)
    {
        ctx->pc = GPR_U32(ctx, 31);
        return;
    }
    ++g_drawStats.flushes;
    const uint32_t sp = GPR_U32(ctx, 29) - 160;
    SET_GPR_U32(ctx, 29, sp);
    for (unsigned i = 0; i < 8; ++i)
        WRITE128(sp + 16 * i, GPR_VEC(ctx, 16 + i));
    WRITE128(sp + 128, GPR_VEC(ctx, 30));
    WRITE64(sp + 144, GPR_U64(ctx, 31));
    ctx->pc = 0x1438B0u;
    s_part(rdram, ctx, runtime);
}

// A false return means a guest checkpoint, never a request to repeat a bind.
// The pending record is published before dispatch, also covering an EE transfer.
bool runDirectPart(uint8_t *ram, R5900Context *ctx, PS2Runtime *rt, const ReturnSite &site)
{
    auto it = g_directParts.find(site);
    DirectPart &d = it->second;
    const uint32_t gp = GPR_U32(ctx, 28);
    auto *mat = getMemPtr(ram, d.material);
    auto call = [&](uint32_t pc, uint32_t from, uint32_t a0, DirectPart::Phase next) {
        d.phase = next;
        SET_GPR_U32(ctx, 4, a0);
        SET_GPR_U32(ctx, 31, site.first);
        return rt->dispatchGuestBranch(ram, ctx, pc, from, site.first, PS2Runtime::GuestBranchKind::DirectCall, "JAL");
    };
    if (d.phase == DirectPart::Begin)
    {
        auto *header = ram + gp - 23396;
        drawWrite(header, drawRead<uint32_t>(header) ^ 0x30u);
        if (d.toggle)
            drawWrite(ram + 0x500EC0, drawRead<uint64_t>(ram + 0x500EC0) ^ 0x200u);
        if (d.shadow)
            d.phase = DirectPart::Ready;
        else if (drawRead<uint32_t>(ram + gp - 23392) != d.index &&
                 !(g_drawMode == DrawMode::Textures && bindResident(ram, d)))
        {
            ++g_drawStats.binds;
            SET_GPR_U32(ctx, 5, d.texture);
            SET_GPR_U32(ctx, 6, d.palette);
            if (!call(0x146CF0, 0x14401C, d.begin, DirectPart::Bound))
                return false;
        }
        else
        {
            SET_GPR_U32(ctx, 2, d.begin);
            d.phase = DirectPart::Bound;
        }
    }
    if (d.phase == DirectPart::Bound)
    {
        d.end = GPR_U32(ctx, 2);
        drawWrite(ram + gp - 23392, d.index);
        drawWrite(mat + 32, d.tex0Flags | drawRead<uint64_t>(ram + 0x50AD80));
        if (d.tex1 & 0x1Cu)
        {
            auto *model = drawRam(ram, drawRead<uint32_t>(ram + gp - 23412), 320);
            drawWrite(mat + 48, d.tex1 | drawRead<uint64_t>(model + 312));
            if (!call(0x149C20, 0x144040, d.texture, DirectPart::Mip1))
                return false;
        }
        else
        {
            drawWrite(mat + 48, d.tex1);
            d.phase = DirectPart::Ready;
        }
    }
    if (d.phase == DirectPart::Mip1)
    {
        drawWrite(mat + 64, GPR_U64(ctx, 2));
        if (!call(0x149A80, 0x14404C, d.texture, DirectPart::Mip2))
            return false;
    }
    if (d.phase == DirectPart::Mip2)
        drawWrite(mat + 80, GPR_U64(ctx, 2));

    std::vector<uint8_t> uploads;
    const bool detach = g_drawMode == DrawMode::Textures;
    if (detach && d.end != d.begin)
    {
        if (detachTexture(ram, d, uploads))
        {
            ++g_drawStats.detached;
            g_drawStats.uploadQwc += uploads.size() / 16;
            d.end = d.begin;
        }
        else
        {
            uploads.clear();
            ++g_drawStats.kept;
        }
    }
    const uint64_t id = detach ? (uint64_t(d.palette) << 32) | d.texture : 0;
    objectFinishDirect(d.seq, mat, id, std::move(uploads));
    if (g_censusEvery)
        censusEnd(ram, d.census, d.begin, d.end, true);
    putTag(ram, d.end, kTagEnd, d.seq);
    const uint32_t cursor = d.end + 16;
    g_directParts.erase(it);
    ++g_drawStats.completed;
    returnDirectPart(ram, ctx, rt, cursor);
    return ctx->pc == site.first && GPR_U32(ctx, 29) == site.second;
}
