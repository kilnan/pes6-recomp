// Web build: WebGPU device for the hardware GS renderer (gs_hw_renderer.cpp, unchanged), docs/WEB_PORT.md phase 2.
//
// The Metal and D3D12 devices draw each primitive's raster quad and order the read-modify-write of a pixel with raster
// order groups / ROVs. WebGPU has neither, so this device rasterizes in a compute shader instead: the quads of a segment
// are binned into 8x8-pixel tiles here (in submission order), and one workgroup per tile runs one invocation per pixel,
// which walks its tile's quads in order and calls the same per-pixel code (gs_fragment, translated to WGSL by
// web/tools/gs_wgsl.py). One invocation owns one pixel position for the whole segment, so the order per pixel is
// exactly the submission order, as with raster order groups.
//
// WebGPU objects live on the browser's main thread (web/page/gs_webgpu.js). This device runs on the GS thread: it
// builds each submission in one malloc'd block and posts it to the main thread (MAIN_THREAD_ASYNC_EM_ASM, FIFO), which
// uploads, dispatches and frees it. WaitIdle posts a readback and sleeps until the page has copied the GPU's local
// memory back into the runtime's (the CPU then owns it; the next Submit uploads it again).
#include "gs_hw_device.h"

#include <emscripten.h>
#include <emscripten/threading.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace
{
constexpr uint32_t kTile = 8u;
constexpr uint32_t kTilesX = 2048u / kTile; // frame coordinates are 0..2047
constexpr uint32_t kTileCount = kTilesX * kTilesX;

// Submission block layout (u32 words, offsets in bytes from the block): see gs_webgpu.js gsSubmit.
enum : uint32_t
{
    H_ITEMS = 0, H_ITEM_COUNT, H_STATES, H_STATE_WORDS, H_REC, H_REC_FLOATS, H_CLUT, H_CLUT_WORDS, H_STG, H_STG_BYTES,
    H_TILES, H_TILE_COUNT, H_LISTS, H_LIST_WORDS, H_SEGS, H_SEG_COUNT, H_UPLOAD_VRAM, H_WORDS
};

struct InitBlock
{
    std::atomic<uint32_t> state{0}; // 0 pending, 1 ready, 2 failed
    uint32_t vram = 0, vramSize = 0, swz = 0, swzWords = 0, defines = 0;
};

struct WaitBlock
{
    std::atomic<uint32_t> done{0};
};

// Presentation snapshots (Device::QueueSnapshot): the page copies the GPU's local memory into `data` behind the work
// submitted so far and then sets state = 2 and seq.
constexpr int kSnapSlots = 3;
struct SnapBlock
{
    std::atomic<uint32_t> state{0}; // 0 free, 1 queued, 2 done
    uint32_t data = 0;
    uint32_t slot = 0;
    std::atomic<uint32_t> seq{0};
};

class WebGpuDevice final : public GSHw::Device
{
public:
    bool Initialize(uint8_t *vram, uint32_t vramSize, const uint32_t *swizzle, uint32_t swizzleWords,
                    const std::string &shaderDefines) override
    {
        m_defines = shaderDefines;
        m_init.vram = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(vram));
        m_init.vramSize = vramSize;
        m_vramSize = vramSize;
        m_init.swz = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(swizzle));
        m_init.swzWords = swizzleWords;
        m_init.defines = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(m_defines.c_str()));
        m_init.state.store(0);
        MAIN_THREAD_ASYNC_EM_ASM({ Module['gsInit']($0); }, &m_init);
        while (m_init.state.load() == 0)
            emscripten_futex_wait(&m_init.state, 0, 100.0);
        const bool ok = m_init.state.load() == 1;
        std::fprintf(stderr, "[gs:webgpu] device %s\n", ok ? "ready" : "FAILED (see the page console)");
        m_tileStamp.assign(kTileCount, 0u);
        m_tileFill.assign(kTileCount, 0u);
        m_tileSlot.assign(kTileCount, 0u);
        return ok;
    }

    void Submit(const GSHw::Batch &b) override
    {
        const uint32_t quadCount = b.vertexCount / 6u;
        if (quadCount == 0u)
            return;
        // items: x0 | y0 << 16, x1 | y1 << 16 (pixel ranges [x0, x1) x [y0, y1)), st, rec, flatRgba, flatZ, flatFog, 0
        m_items.resize(size_t(quadCount) * 8u);
        for (uint32_t q = 0; q < quadCount; ++q)
        {
            const GSHw::Vertex &c0 = b.vertices[q * 6u];
            const GSHw::Vertex &c3 = b.vertices[q * 6u + 4u];
            const float fx0 = std::fmin(c0.x, c3.x), fx1 = std::fmax(c0.x, c3.x);
            const float fy0 = std::fmin(c0.y, c3.y), fy1 = std::fmax(c0.y, c3.y);
            // pixel centres (p + 0.5) inside [f0, f1)
            auto lo = [](float f) { return uint32_t(std::clamp(int(std::ceil(f - 0.5f)), 0, 2048)); };
            uint32_t *it = &m_items[size_t(q) * 8u];
            it[0] = lo(fx0) | (lo(fy0) << 16);
            it[1] = lo(fx1) | (lo(fy1) << 16);
            it[2] = c0.state;
            it[3] = c0.rec;
            it[4] = c0.flatRgba;
            it[5] = c0.flatZ;
            it[6] = c0.flatFog;
            it[7] = 0u;
        }
        // tiles per segment: tile word 0 = tx | ty << 16, 1 = first list entry, 2 = count
        m_tiles.clear();
        m_lists.clear();
        m_segs.clear();
        uint32_t startQuad = 0;
        const uint32_t segs = b.segmentCount ? b.segmentCount : 1u;
        for (uint32_t s = 0; s < segs; ++s)
        {
            const uint32_t endQuad = (b.segmentCount ? b.segmentEnds[s] : b.vertexCount) / 6u;
            if (endQuad > startQuad)
                binSegment(startQuad, endQuad);
            startQuad = endQuad;
        }
        if (m_segs.empty())
            return;

        auto align = [](size_t v) { return (v + 15u) & ~size_t(15u); };
        size_t off = align(H_WORDS * 4u);
        const size_t oItems = off; off = align(off + m_items.size() * 4u);
        const size_t oStates = off; off = align(off + size_t(b.stateWords) * 4u);
        const size_t oRec = off; off = align(off + size_t(b.recordFloats) * 4u);
        const size_t oClut = off; off = align(off + size_t(b.clutWords) * 4u);
        const size_t oStg = off; off = align(off + b.stagingBytes);
        const size_t oTiles = off; off = align(off + m_tiles.size() * 4u);
        const size_t oLists = off; off = align(off + m_lists.size() * 4u);
        const size_t oSegs = off; off = align(off + m_segs.size() * 4u);
        uint8_t *blk = static_cast<uint8_t *>(std::malloc(off));
        if (!blk)
            return;
        uint32_t *h = reinterpret_cast<uint32_t *>(blk);
        auto put = [&](size_t o, const void *src, size_t bytes)
        {
            if (bytes)
                std::memcpy(blk + o, src, bytes);
        };
        put(oItems, m_items.data(), m_items.size() * 4u);
        put(oStates, b.states, size_t(b.stateWords) * 4u);
        put(oRec, b.records, size_t(b.recordFloats) * 4u);
        put(oClut, b.clut, size_t(b.clutWords) * 4u);
        put(oStg, b.staging, b.stagingBytes);
        put(oTiles, m_tiles.data(), m_tiles.size() * 4u);
        put(oLists, m_lists.data(), m_lists.size() * 4u);
        put(oSegs, m_segs.data(), m_segs.size() * 4u);
        const uint32_t base = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(blk));
        h[H_ITEMS] = base + oItems; h[H_ITEM_COUNT] = quadCount;
        h[H_STATES] = base + oStates; h[H_STATE_WORDS] = b.stateWords;
        h[H_REC] = base + oRec; h[H_REC_FLOATS] = b.recordFloats;
        h[H_CLUT] = base + oClut; h[H_CLUT_WORDS] = b.clutWords;
        h[H_STG] = base + oStg; h[H_STG_BYTES] = b.stagingBytes;
        h[H_TILES] = base + oTiles; h[H_TILE_COUNT] = static_cast<uint32_t>(m_tiles.size() / 3u);
        h[H_LISTS] = base + oLists; h[H_LIST_WORDS] = static_cast<uint32_t>(m_lists.size());
        h[H_SEGS] = base + oSegs; h[H_SEG_COUNT] = static_cast<uint32_t>(m_segs.size() / 2u);
        h[H_UPLOAD_VRAM] = m_cpuOwnsVram ? 1u : 0u;
        m_cpuOwnsVram = false;
        ++m_submits;
        MAIN_THREAD_ASYNC_EM_ASM({ Module['gsSubmit']($0); }, blk);
    }

    void WaitIdle() override
    {
        if (m_cpuOwnsVram)
            return; // nothing submitted since the last readback
        m_wait.done.store(0);
        MAIN_THREAD_ASYNC_EM_ASM({ Module['gsWait']($0); }, &m_wait);
        while (m_wait.done.load() == 0)
            emscripten_futex_wait(&m_wait.done, 0, 100.0);
        m_cpuOwnsVram = true;
        ++m_waits;
    }

    const char *Name() const override { return "webgpu"; }

    int QueueSnapshot(uint32_t, uint32_t) override
    {
        if (m_vramSize == 0u)
            return -1;
        for (int i = 0; i < kSnapSlots; ++i)
        {
            SnapBlock &s = m_snap[i];
            // only free slots: a completed copy not yet taken by LatestSnapshot must not be queued again (the Metal
            // device marks a copy newest when it completes). When copies take more than one vblank (on the web, unless
            // a WaitIdle drained the queue) every completed slot was reused before it was shown, and the picture stayed
            // on the last one shown: the frozen menus (docs/WEB_PORT.md). LatestSnapshot frees older completed slots.
            if (i == m_newest || s.state.load() != 0u)
                continue;
            if (!s.data)
            {
                s.data = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(std::malloc(m_vramSize)));
                s.slot = static_cast<uint32_t>(i);
                if (!s.data)
                    return -1;
            }
            s.state.store(1u);
            MAIN_THREAD_ASYNC_EM_ASM({ Module['gsSnapshot']($0); }, &s);
            return i;
        }
        return -1;
    }

    int LatestSnapshot(const uint8_t **data, const uint8_t **hiData) override
    {
        if (hiData)
            *hiData = nullptr;
        int best = -1;
        uint32_t bestSeq = 0;
        for (int i = 0; i < kSnapSlots; ++i)
            if (m_snap[i].state.load() == 2u && (best < 0 || m_snap[i].seq.load() > bestSeq))
            {
                best = i;
                bestSeq = m_snap[i].seq.load();
            }
        if (best < 0)
            return -1;
        // older completed slots become free again
        for (int i = 0; i < kSnapSlots; ++i)
            if (i != best && m_snap[i].state.load() == 2u)
                m_snap[i].state.store(0u);
        m_newest = best;
        *data = reinterpret_cast<const uint8_t *>(uintptr_t(m_snap[best].data));
        return best;
    }

private:
    void binSegment(uint32_t q0, uint32_t q1)
    {
        ++m_stampGen;
        m_touched.clear();
        // pass 1: count quads per tile
        for (uint32_t q = q0; q < q1; ++q)
        {
            uint32_t tx0, ty0, tx1, ty1;
            if (!tileRange(q, tx0, ty0, tx1, ty1))
                continue;
            for (uint32_t ty = ty0; ty <= ty1; ++ty)
                for (uint32_t tx = tx0; tx <= tx1; ++tx)
                {
                    const uint32_t t = ty * kTilesX + tx;
                    if (m_tileStamp[t] != m_stampGen)
                    {
                        m_tileStamp[t] = m_stampGen;
                        m_tileFill[t] = 0u;
                        m_touched.push_back(t);
                    }
                    ++m_tileFill[t];
                }
        }
        if (m_touched.empty())
            return;
        // tile records and list slots (tiles in first-touch order; any order works, each tile is independent)
        const uint32_t tileBase = static_cast<uint32_t>(m_tiles.size() / 3u);
        uint32_t listPos = static_cast<uint32_t>(m_lists.size());
        for (uint32_t t : m_touched)
        {
            m_tiles.push_back((t % kTilesX) | ((t / kTilesX) << 16));
            m_tiles.push_back(listPos);
            m_tiles.push_back(m_tileFill[t]);
            m_tileSlot[t] = listPos;
            listPos += m_tileFill[t];
        }
        m_lists.resize(listPos);
        // pass 2: fill, in quad order
        for (uint32_t q = q0; q < q1; ++q)
        {
            uint32_t tx0, ty0, tx1, ty1;
            if (!tileRange(q, tx0, ty0, tx1, ty1))
                continue;
            for (uint32_t ty = ty0; ty <= ty1; ++ty)
                for (uint32_t tx = tx0; tx <= tx1; ++tx)
                    m_lists[m_tileSlot[ty * kTilesX + tx]++] = q;
        }
        m_segs.push_back(tileBase);
        m_segs.push_back(static_cast<uint32_t>(m_touched.size()));
    }

    bool tileRange(uint32_t q, uint32_t &tx0, uint32_t &ty0, uint32_t &tx1, uint32_t &ty1) const
    {
        const uint32_t *it = &m_items[size_t(q) * 8u];
        const uint32_t x0 = it[0] & 0xFFFFu, y0 = it[0] >> 16, x1 = it[1] & 0xFFFFu, y1 = it[1] >> 16;
        if (x1 <= x0 || y1 <= y0)
            return false;
        tx0 = x0 / kTile; ty0 = y0 / kTile;
        tx1 = std::min((x1 - 1u) / kTile, kTilesX - 1u);
        ty1 = std::min((y1 - 1u) / kTile, kTilesX - 1u);
        return true;
    }

    std::string m_defines;
    InitBlock m_init;
    WaitBlock m_wait;
    SnapBlock m_snap[kSnapSlots];
    int m_newest = -1;
    uint32_t m_vramSize = 0;
    bool m_cpuOwnsVram = true; // the first Submit uploads local memory
    std::vector<uint32_t> m_items, m_tiles, m_lists, m_segs;
    std::vector<uint32_t> m_tileStamp, m_tileFill, m_tileSlot, m_touched;
    uint32_t m_stampGen = 0;
    uint64_t m_submits = 0, m_waits = 0;
};
} // namespace

// The frontend asks for "the Metal device" for PS2X_GS_BACKEND=hw|metal (as on Windows); both names are defined here,
// so the runtime archive's gs_hw_nodevice.cpp is not linked.
GSHw::Device *GSHw::CreateMetalDevice()
{
    return new WebGpuDevice();
}

GSHw::Device *GSHw::CreateMetalDeviceReference()
{
    return nullptr;
}
