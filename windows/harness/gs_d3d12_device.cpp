// pes6-recomp, Windows build: Direct3D 12 device for the hardware GS renderer (gs_hw_renderer.cpp), the counterpart of
// gs_metal_device.mm. The GS pixel pipeline is the shading-language-neutral gs_hw_shader_common.h behind an HLSL
// prelude; per-pixel ordering of the frame/Z read-modify-write comes from a rasterizer ordered view (ROV), the D3D12
// equivalent of Metal raster order groups (work/win/d3d12test/rovtest.cpp checks it on the GPU).
//
// GS local memory is not copied: the runtime allocates it with VirtualAlloc (ps2_memory.cpp, Windows) so that
// ID3D12Device3::OpenExistingHeapFromAddress can wrap it as a GPU buffer, like newBufferWithBytesNoCopy on the Mac.
//
// It defines GSHw::CreateMetalDevice (the name the GS frontend calls for PS2X_GS_BACKEND=hw|metal), so the runtime
// library's gs_hw_nodevice.cpp is not linked in. Switches: PS2X_GS_D3D12_NOROV=1 (measurement only, wrong output:
// plain UAV instead of ROV), PS2X_GS_METAL_INFLIGHT (batches in flight, as on the Mac), PS2X_GS_D3D12_DEBUG=1 (debug
// layer, if installed), PS2X_GS_D3D12_TIMING=1 (GPU time per batch from timestamp queries, for GpuNanoseconds).
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>

#include "gs_hw_device.h"
#include "gs_hw_shader_common.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace
{
// RES_DECL / RES are empty: resources are HLSL globals. Byte-address buffers take byte offsets; 8- and 16-bit stores
// are an ordered load plus an atomic xor of the element's bits (another pixel may own the rest of the word).
const char *kHlslPrelude = R"HLSL(
#define INLINE
#define RES_DECL
#define RES
// HLSL keywords used as names in the common code
#define linear gs_linear_
#define fma(a, b, c) gs_fma_(a, b, c)
// fma(a, b, -a*b) is the exact error of a float product (gs_two_prod). Dekker's product in float (exact with the
// IEEE-strict compile: no contraction) instead of double arithmetic, which runs at 1/16 rate on this GPU.
// PS2X_GS_D3D12_FMA=double: the double version (same results).
#ifdef GS_FMA_DOUBLE
float gs_fma_(float a, float b, float c) { return (float)((double)a * (double)b + (double)c); }
#else
float gs_fma_(float a, float b, float c)
{
    float ca = 4097.0 * a, cb = 4097.0 * b;
    float ah = ca - (ca - a), al = a - ah;
    float bh = cb - (cb - b), bl = b - bh;
    float p = a * b;
    float e = ((ah * bh - p) + ah * bl + al * bh) + al * bl;
    return (p + c) + e;
}
#endif
// HLSL float division is only within 2.5 ulp; the CPU backend's is correctly rounded. One correction step with the
// residual computed exactly in double (q*b of two floats is exact) gives the correctly rounded quotient.
float gs_fdiv(float a, float b)
{
    float q = a / b;
    double r = (double)a - (double)q * (double)b;
    return (float)((double)q + r * (double)(1.0 / b));
}
#ifdef GS_NOROV
RWByteAddressBuffer g_vram : register(u0);
#else
RasterizerOrderedByteAddressBuffer g_vram : register(u0);
#endif
RWByteAddressBuffer g_tex : register(u1);
ByteAddressBuffer g_swz : register(t0);
ByteAddressBuffer g_st : register(t2);
ByteAddressBuffer g_clut : register(t3);
ByteAddressBuffer g_stg : register(t4);
ByteAddressBuffer g_rec : register(t5);
uint VRAM_LD32(uint i) { return g_vram.Load(i << 2u); }
uint TEX_LD32(uint i) { return g_tex.Load(i << 2u); }
void VRAM_ST32(uint i, uint v) { g_vram.Store(i << 2u, v); }
void VRAM_ST16(uint a, uint v)
{
    uint w = a & ~3u, sh = (a & 2u) * 8u;
    uint o = g_vram.Load(w), prev;
    g_vram.InterlockedXor(w, (o ^ (v << sh)) & (0xFFFFu << sh), prev);
}
void VRAM_ST8(uint a, uint v)
{
    uint w = a & ~3u, sh = (a & 3u) * 8u;
    uint o = g_vram.Load(w), prev;
    g_vram.InterlockedXor(w, (o ^ (v << sh)) & (0xFFu << sh), prev);
}
void VRAM_NIB(uint i, uint sh, uint v)
{
    uint prev;
    g_vram.InterlockedAnd(i << 2u, ~(15u << sh), prev);
    g_vram.InterlockedOr(i << 2u, v << sh, prev);
}
uint SWZ_LD(uint i) { return g_swz.Load(i << 2u); }
uint ST_LD(uint i) { return g_st.Load(i << 2u); }
uint CLUT_LD(uint i) { return g_clut.Load(i << 2u); }
uint STG_LD8(uint i) { return (g_stg.Load(i & ~3u) >> ((i & 3u) * 8u)) & 0xFFu; }
float REC_LD(uint i) { return asfloat(g_rec.Load(i << 2u)); }
)HLSL";

const char *kHlslEntry = R"HLSL(
struct GsVertex
{
    float x, y;
    uint st, rec, flatRgba, flatZ, flatFog, pad;
};
StructuredBuffer<GsVertex> g_verts : register(t1);
cbuffer GsDraw : register(b0)
{
    uint g_first;  // first vertex of the draw (SV_VertexID counts from 0 here)
    float g_sx;    // 2 / viewport width
    float g_sy;    // 2 / viewport height
    uint g_pad;
};
struct GsVOut
{
    float4 pos : SV_Position;
    nointerpolation uint st : GS_ST;
    nointerpolation uint rec : GS_REC;
    nointerpolation uint flatRgba : GS_RGBA;
    nointerpolation uint flatZ : GS_Z;
    nointerpolation uint flatFog : GS_FOG;
};
GsVOut gs_vs(uint vid : SV_VertexID)
{
    GsVertex i = g_verts[vid + g_first];
    GsVOut o;
    o.pos = float4(i.x * g_sx - 1.0, 1.0 - i.y * g_sy, 0.0, 1.0);
    o.st = i.st; o.rec = i.rec; o.flatRgba = i.flatRgba; o.flatZ = i.flatZ; o.flatFog = i.flatFog;
    return o;
}
// shading first (texture reads through the unordered alias g_tex), then the ordered read-modify-write through the ROV
void gs_fs(GsVOut i)
{
    int x = int(i.pos.x), y = int(i.pos.y);
    GsShaded o = gs_shade(i.st, i.rec, x, y, float(x) + 0.5, float(y) + 0.5, i.flatRgba, i.flatZ, i.flatFog);
    if (o.mode == 0u)
        return;
    gs_commit(i.st, x, y, o);
}
)HLSL";

template <class T> void release(T *&p)
{
    if (p)
        p->Release();
    p = nullptr;
}

int inFlightFromEnv()
{
    const char *v = std::getenv("PS2X_GS_METAL_INFLIGHT");
    const int n = v ? std::atoi(v) : 3;
    return n < 1 ? 1 : (n > 16 ? 16 : n);
}

bool envOn(const char *name)
{
    const char *v = std::getenv(name);
    return v && v[0] && v[0] != '0';
}

// an upload-heap buffer kept mapped (on this UMA GPU it is ordinary system memory read by the GPU)
struct Mapped
{
    ID3D12Resource *res = nullptr;
    uint8_t *ptr = nullptr;
    size_t size = 0;
};

struct Slot
{
    ID3D12CommandAllocator *alloc = nullptr;
    ID3D12GraphicsCommandList *list = nullptr;
    Mapped vertices, states, clut, staging, records;
    uint64_t fence = 0;
};

struct Snap
{
    ID3D12CommandAllocator *alloc = nullptr;
    ID3D12GraphicsCommandList *list = nullptr;
    ID3D12Resource *buf = nullptr;
    const uint8_t *ptr = nullptr;
    uint64_t fence = 0;
    uint64_t seq = 0;
    bool busy = false;
};

class D3D12Device final : public GSHw::Device
{
public:
    ~D3D12Device() override
    {
        if (m_queue)
            WaitIdle();
        for (Slot &s : m_slots)
        {
            release(s.list);
            release(s.alloc);
            for (Mapped *m : {&s.vertices, &s.states, &s.clut, &s.staging, &s.records})
                release(m->res);
        }
        for (Snap &s : m_snap)
        {
            release(s.list);
            release(s.alloc);
            release(s.buf);
        }
        release(m_tsHeap);
        release(m_tsRead);
        release(m_pso);
        release(m_rootSig);
        release(m_swz.res);
        release(m_vramBuf);
        release(m_vramHeap);
        release(m_fence);
        release(m_queue);
        release(m_dev);
        if (m_event)
            CloseHandle(m_event);
    }

    bool Initialize(uint8_t *vram, uint32_t vramSize, const uint32_t *swizzle, uint32_t swizzleWords,
                    const std::string &defines) override
    {
        if (envOn("PS2X_GS_D3D12_DEBUG"))
        {
            ID3D12Debug *dbg = nullptr;
            if (SUCCEEDED(D3D12GetDebugInterface(__uuidof(ID3D12Debug), reinterpret_cast<void **>(&dbg))))
            {
                dbg->EnableDebugLayer();
                dbg->Release();
                std::fprintf(stderr, "[gs:d3d12] debug layer on\n");
            }
            else
                std::fprintf(stderr, "[gs:d3d12] debug layer not installed\n");
        }
        IDXGIFactory4 *factory = nullptr;
        if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory4), reinterpret_cast<void **>(&factory))))
        {
            std::fprintf(stderr, "[gs:d3d12] no DXGI factory\n");
            return false;
        }
        IDXGIAdapter1 *adapter = nullptr;
        char adapterName[128] = "?";
        for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i)
        {
            DXGI_ADAPTER_DESC1 d;
            adapter->GetDesc1(&d);
            if (!(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
                SUCCEEDED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device3), reinterpret_cast<void **>(&m_dev))))
            {
                WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, adapterName, sizeof(adapterName), nullptr, nullptr);
                break;
            }
            release(adapter);
        }
        release(adapter);
        release(factory);
        if (!m_dev)
        {
            std::fprintf(stderr, "[gs:d3d12] no hardware D3D12 device (ID3D12Device3)\n");
            return false;
        }
        D3D12_FEATURE_DATA_D3D12_OPTIONS opt{};
        m_dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &opt, sizeof(opt));
        m_noRov = envOn("PS2X_GS_D3D12_NOROV");
        if (!opt.ROVsSupported && !m_noRov)
        {
            std::fprintf(stderr, "[gs:d3d12] rasterizer ordered views not supported on %s\n", adapterName);
            return false;
        }
        if (!opt.DoublePrecisionFloatShaderOps)
        {
            std::fprintf(stderr, "[gs:d3d12] no double-precision shader operations on %s (needed for the exact Z)\n", adapterName);
            return false;
        }
        // GS local memory as a GPU buffer without a copy
        if (FAILED(m_dev->OpenExistingHeapFromAddress(vram, __uuidof(ID3D12Heap), reinterpret_cast<void **>(&m_vramHeap))))
        {
            std::fprintf(stderr, "[gs:d3d12] cannot wrap GS local memory at %p (it must come from VirtualAlloc)\n", vram);
            return false;
        }
        D3D12_RESOURCE_DESC rd = bufferDesc(vramSize, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS | D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER);
        if (FAILED(m_dev->CreatePlacedResource(m_vramHeap, 0, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, __uuidof(ID3D12Resource),
                                               reinterpret_cast<void **>(&m_vramBuf))))
        {
            std::fprintf(stderr, "[gs:d3d12] placed buffer over GS local memory failed\n");
            return false;
        }
        m_vramSize = vramSize;
        if (!ensure(m_swz, swizzleWords * 4u))
            return false;
        std::memcpy(m_swz.ptr, swizzle, swizzleWords * 4u);

        if (!buildPipeline(defines))
            return false;

        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(m_dev->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), reinterpret_cast<void **>(&m_queue))) ||
            FAILED(m_dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), reinterpret_cast<void **>(&m_fence))))
        {
            std::fprintf(stderr, "[gs:d3d12] queue/fence creation failed\n");
            return false;
        }
        m_event = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        m_slots.resize(static_cast<size_t>(inFlightFromEnv()));
        for (Slot &s : m_slots)
            if (!makeList(s.alloc, s.list))
                return false;
        m_timing = envOn("PS2X_GS_D3D12_TIMING");
        if (m_timing)
        {
            m_queue->GetTimestampFrequency(&m_tsFreq);
            D3D12_QUERY_HEAP_DESC qh{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2u * static_cast<UINT>(m_slots.size()), 0};
            D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_READBACK};
            D3D12_RESOURCE_DESC trd = bufferDesc(16u * m_slots.size(), D3D12_RESOURCE_FLAG_NONE);
            if (FAILED(m_dev->CreateQueryHeap(&qh, __uuidof(ID3D12QueryHeap), reinterpret_cast<void **>(&m_tsHeap))) ||
                FAILED(m_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &trd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                      __uuidof(ID3D12Resource), reinterpret_cast<void **>(&m_tsRead))))
                m_timing = false;
            else
            {
                void *p = nullptr;
                m_tsRead->Map(0, nullptr, &p);
                m_tsPtr = static_cast<const uint64_t *>(p);
            }
        }
        std::snprintf(m_name, sizeof(m_name), "Direct3D 12 (%s)%s", adapterName, m_noRov ? " [no ROV: output is wrong]" : "");
        return true;
    }

    void Submit(const GSHw::Batch &b) override
    {
        const size_t index = static_cast<size_t>(m_next);
        m_next = (m_next + 1) % static_cast<int>(m_slots.size());
        Slot &s = m_slots[index];
        waitFence(s.fence);
        if (m_timing && s.fence)
        {
            const uint64_t *t = m_tsPtr + index * 2u;
            if (t[1] > t[0])
                m_gpuNs.fetch_add(static_cast<uint64_t>(double(t[1] - t[0]) * 1e9 / double(m_tsFreq)), std::memory_order_relaxed);
        }
        const size_t vbytes = size_t(b.vertexCount) * sizeof(GSHw::Vertex);
        if (!ensure(s.vertices, vbytes) || !ensure(s.states, b.stateWords * 4u) || !ensure(s.clut, b.clutWords * 4u) ||
            !ensure(s.staging, (b.stagingBytes + 3u) & ~3u) || !ensure(s.records, b.recordFloats * 4u))
            return;
        std::memcpy(s.vertices.ptr, b.vertices, vbytes);
        if (b.stateWords)
            std::memcpy(s.states.ptr, b.states, b.stateWords * 4u);
        if (b.clutWords)
            std::memcpy(s.clut.ptr, b.clut, b.clutWords * 4u);
        if (b.stagingBytes)
            std::memcpy(s.staging.ptr, b.staging, b.stagingBytes);
        if (b.recordFloats)
            std::memcpy(s.records.ptr, b.records, b.recordFloats * 4u);

        s.alloc->Reset();
        ID3D12GraphicsCommandList *cl = s.list;
        cl->Reset(s.alloc, m_pso);
        if (m_timing)
            cl->EndQuery(m_tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, static_cast<UINT>(index * 2u));
        transition(cl, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        cl->SetGraphicsRootSignature(m_rootSig);
        cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        const D3D12_VIEWPORT vp{0.0f, 0.0f, 2048.0f, 2048.0f, 0.0f, 1.0f};
        const D3D12_RECT sc{0, 0, 2048, 2048};
        cl->RSSetViewports(1, &vp);
        cl->RSSetScissorRects(1, &sc);
        const float sx = 2.0f / 2048.0f, sy = 2.0f / 2048.0f;
        uint32_t k[4] = {0u, 0u, 0u, 0u};
        std::memcpy(&k[1], &sx, 4);
        std::memcpy(&k[2], &sy, 4);
        cl->SetGraphicsRoot32BitConstants(0, 4, k, 0);
        const D3D12_GPU_VIRTUAL_ADDRESS vram = m_vramBuf->GetGPUVirtualAddress();
        cl->SetGraphicsRootUnorderedAccessView(1, vram);
        cl->SetGraphicsRootUnorderedAccessView(2, vram);
        cl->SetGraphicsRootShaderResourceView(3, m_swz.res->GetGPUVirtualAddress());
        cl->SetGraphicsRootShaderResourceView(4, s.vertices.res->GetGPUVirtualAddress());
        cl->SetGraphicsRootShaderResourceView(5, s.states.res->GetGPUVirtualAddress());
        cl->SetGraphicsRootShaderResourceView(6, s.clut.res->GetGPUVirtualAddress());
        cl->SetGraphicsRootShaderResourceView(7, s.staging.res->GetGPUVirtualAddress());
        cl->SetGraphicsRootShaderResourceView(8, s.records.res->GetGPUVirtualAddress());
        // segments: a UAV barrier between them (all fragment work of one done and visible before the next starts)
        D3D12_RESOURCE_BARRIER uav{};
        uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        uav.UAV.pResource = m_vramBuf;
        uint32_t start = 0;
        bool first = true;
        for (uint32_t i = 0; i < b.segmentCount; ++i)
        {
            const uint32_t end = std::min(b.segmentEnds[i], b.vertexCount);
            if (end > start)
            {
                if (!first)
                    cl->ResourceBarrier(1, &uav);
                first = false;
                cl->SetGraphicsRoot32BitConstant(0, start, 0);
                cl->DrawInstanced(end - start, 1, 0, 0);
            }
            start = std::max(start, end);
        }
        transition(cl, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
        if (m_timing)
        {
            cl->EndQuery(m_tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, static_cast<UINT>(index * 2u + 1u));
            cl->ResolveQueryData(m_tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, static_cast<UINT>(index * 2u), 2, m_tsRead, index * 16u);
        }
        if (FAILED(cl->Close()))
        {
            std::fprintf(stderr, "[gs:d3d12] command list close failed\n");
            return;
        }
        s.fence = execute(cl);
        m_lastSubmitted = s.fence;
    }

    void WaitIdle() override { waitFence(m_lastSubmitted); }

    // Session 37 presentation: copy local memory into a readback buffer behind everything submitted so far
    int QueueSnapshot(uint32_t, uint32_t) override
    {
        if (!m_queue)
            return -1;
        pollSnapshots();
        const int latest = m_snapLatest.load(std::memory_order_acquire);
        int slot = -1;
        for (int i = 0; i < kSnapSlots && slot < 0; ++i)
        {
            const int k = (m_snapNext + i) % kSnapSlots;
            if (k != latest && !m_snap[k].busy)
                slot = k;
        }
        if (slot < 0)
            return -1;
        Snap &s = m_snap[slot];
        if (!s.buf)
        {
            D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_READBACK};
            D3D12_RESOURCE_DESC rd = bufferDesc(m_vramSize, D3D12_RESOURCE_FLAG_NONE);
            if (FAILED(m_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                      __uuidof(ID3D12Resource), reinterpret_cast<void **>(&s.buf))) ||
                !makeList(s.alloc, s.list))
            {
                release(s.buf);
                return -1;
            }
            void *p = nullptr;
            s.buf->Map(0, nullptr, &p);
            s.ptr = static_cast<const uint8_t *>(p);
        }
        m_snapNext = (slot + 1) % kSnapSlots;
        s.alloc->Reset();
        s.list->Reset(s.alloc, nullptr);
        s.list->CopyBufferRegion(s.buf, 0, m_vramBuf, 0, m_vramSize); // COMMON promotes to COPY_SOURCE
        s.list->Close();
        s.busy = true;
        s.seq = ++m_snapSeq;
        s.fence = execute(s.list);
        return slot;
    }

    int LatestSnapshot(const uint8_t **data, const uint8_t **hiData) override
    {
        pollSnapshots();
        const int slot = m_snapLatest.load(std::memory_order_acquire);
        if (slot < 0 || !m_snap[slot].ptr)
            return -1;
        if (data)
            *data = m_snap[slot].ptr;
        if (hiData)
            *hiData = nullptr;
        return slot;
    }

    const char *Name() const override { return m_name; }
    uint64_t GpuNanoseconds() const override { return m_gpuNs.load(std::memory_order_relaxed); }

private:
    static D3D12_RESOURCE_DESC bufferDesc(size_t bytes, D3D12_RESOURCE_FLAGS flags)
    {
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = bytes;
        rd.Height = 1;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        rd.Flags = flags;
        return rd;
    }

    bool ensure(Mapped &m, size_t bytes)
    {
        if (bytes < 16)
            bytes = 16;
        if (m.res && m.size >= bytes)
            return true;
        size_t size = 1u << 16;
        while (size < bytes)
            size <<= 1;
        release(m.res);
        m.ptr = nullptr;
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_UPLOAD};
        D3D12_RESOURCE_DESC rd = bufferDesc(size, D3D12_RESOURCE_FLAG_NONE);
        if (FAILED(m_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                  __uuidof(ID3D12Resource), reinterpret_cast<void **>(&m.res))))
        {
            std::fprintf(stderr, "[gs:d3d12] upload buffer of %zu bytes failed\n", size);
            return false;
        }
        void *p = nullptr;
        const D3D12_RANGE none{0, 0};
        m.res->Map(0, &none, &p);
        m.ptr = static_cast<uint8_t *>(p);
        m.size = size;
        return true;
    }

    bool makeList(ID3D12CommandAllocator *&alloc, ID3D12GraphicsCommandList *&list)
    {
        if (FAILED(m_dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator),
                                                 reinterpret_cast<void **>(&alloc))) ||
            FAILED(m_dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, nullptr, __uuidof(ID3D12GraphicsCommandList),
                                            reinterpret_cast<void **>(&list))))
        {
            std::fprintf(stderr, "[gs:d3d12] command list creation failed\n");
            return false;
        }
        list->Close();
        return true;
    }

    void transition(ID3D12GraphicsCommandList *cl, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
    {
        D3D12_RESOURCE_BARRIER t{};
        t.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        t.Transition.pResource = m_vramBuf;
        t.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        t.Transition.StateBefore = from;
        t.Transition.StateAfter = to;
        cl->ResourceBarrier(1, &t);
    }

    // submission from the game thread (Submit) and the presenting thread (QueueSnapshot): fence values in queue order
    uint64_t execute(ID3D12GraphicsCommandList *cl)
    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        ID3D12CommandList *lists[] = {cl};
        m_queue->ExecuteCommandLists(1, lists);
        const uint64_t v = ++m_fenceValue;
        m_queue->Signal(m_fence, v);
        return v;
    }

    void waitFence(uint64_t v)
    {
        if (v == 0 || m_fence->GetCompletedValue() >= v)
            return;
        std::lock_guard<std::mutex> lock(m_waitMutex);
        if (m_fence->GetCompletedValue() >= v)
            return;
        m_fence->SetEventOnCompletion(v, m_event);
        WaitForSingleObject(m_event, INFINITE);
    }

    void pollSnapshots()
    {
        const uint64_t done = m_fence->GetCompletedValue();
        for (int k = 0; k < kSnapSlots; ++k)
        {
            Snap &s = m_snap[k];
            if (s.busy && done >= s.fence)
            {
                s.busy = false;
                if (s.seq > m_snapDoneSeq)
                {
                    m_snapDoneSeq = s.seq;
                    m_snapLatest.store(k, std::memory_order_release);
                }
            }
        }
    }

    // FXC needs about a minute for the pixel shader: the bytecode is kept in %LOCALAPPDATA%\pes6-recomp (or
    // PS2X_GS_D3D12_CACHE=<dir>; =0 off), named by a hash of the source, entry point, target and flags
    static bool compileCached(const std::string &src, const char *entry, const char *target, UINT flags, std::vector<char> &out)
    {
        uint64_t h = 1469598103934665603ull;
        auto mix = [&](const void *p, size_t n)
        {
            for (size_t i = 0; i < n; ++i)
                h = (h ^ static_cast<const uint8_t *>(p)[i]) * 1099511628211ull;
        };
        mix(src.data(), src.size());
        mix(entry, std::strlen(entry));
        mix(target, std::strlen(target));
        mix(&flags, sizeof(flags));
        std::string dir;
        if (const char *c = std::getenv("PS2X_GS_D3D12_CACHE"))
            dir = std::strcmp(c, "0") == 0 ? "" : c;
        else if (const char *la = std::getenv("LOCALAPPDATA"))
        {
            dir = std::string(la) + "\\pes6-recomp";
            CreateDirectoryA(dir.c_str(), nullptr);
        }
        char name[64];
        std::snprintf(name, sizeof(name), "\\gs_d3d12_%016llx.cso", static_cast<unsigned long long>(h));
        const std::string path = dir.empty() ? std::string() : dir + name;
        if (!path.empty())
            if (FILE *f = std::fopen(path.c_str(), "rb"))
            {
                std::fseek(f, 0, SEEK_END);
                const long n = std::ftell(f);
                std::fseek(f, 0, SEEK_SET);
                out.resize(n > 0 ? static_cast<size_t>(n) : 0u);
                const bool ok = n > 0 && std::fread(out.data(), 1, out.size(), f) == out.size();
                std::fclose(f);
                if (ok)
                    return true;
            }
        const auto t0 = std::chrono::steady_clock::now();
        ID3DBlob *code = nullptr, *err = nullptr;
        const HRESULT hr = D3DCompile(src.data(), src.size(), "gs_hw.hlsl", nullptr, nullptr, entry, target, flags, 0, &code, &err);
        if (FAILED(hr))
        {
            std::fprintf(stderr, "[gs:d3d12] shader %s compile failed:\n%s\n", entry,
                         err ? static_cast<const char *>(err->GetBufferPointer()) : "?");
            release(err);
            return false;
        }
        release(err);
        const char *p = static_cast<const char *>(code->GetBufferPointer());
        out.assign(p, p + code->GetBufferSize());
        release(code);
        std::fprintf(stderr, "[gs:d3d12] shader %s compiled in %.1f s (kept for the next start)\n", entry,
                     std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
        if (!path.empty())
        {
            const std::string tmp = path + ".tmp";
            if (FILE *f = std::fopen(tmp.c_str(), "wb"))
            {
                const bool ok = std::fwrite(out.data(), 1, out.size(), f) == out.size();
                std::fclose(f);
                if (!ok || !MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
                    DeleteFileA(tmp.c_str());
            }
        }
        return true;
    }

    // the common shader with its float divisions routed through gs_fdiv (textual: the shared file stays as it is; a
    // division that is no longer found is reported, so an upstream change is noticed)
    static std::string exactDivisions()
    {
        static const char *const kDiv[][2] = {
            {"(spy - y0) / spanY", "gs_fdiv(spy - y0, spanY)"},
            {"(spx - x0) / spanX", "gs_fdiv(spx - x0, spanX)"},
            {"1.0 / (abs(iq) > 1.0e-8 ? iq : 1.0)", "gs_fdiv(1.0, (abs(iq) > 1.0e-8 ? iq : 1.0))"},
            {"(texUf / texW)", "gs_fdiv(texUf, texW)"},
            {"(texVf / texH)", "gs_fdiv(texVf, texH)"},
        };
        std::string s = kGSHwShaderCommon;
        for (const auto &d : kDiv)
        {
            const size_t at = s.find(d[0]);
            if (at == std::string::npos)
            {
                std::fprintf(stderr, "[gs:d3d12] shader: division \"%s\" not found (gs_hw_shader_common.h changed?)\n", d[0]);
                continue;
            }
            s.replace(at, std::strlen(d[0]), d[1]);
        }
        return s;
    }

    bool buildPipeline(const std::string &defines)
    {
        const char *fmaEnv = std::getenv("PS2X_GS_D3D12_FMA");
        const bool fmaDouble = fmaEnv && std::strcmp(fmaEnv, "double") == 0;
        std::string src = std::string(m_noRov ? "#define GS_NOROV 1\n" : "") + (fmaDouble ? "#define GS_FMA_DOUBLE 1\n" : "") + kHlslPrelude + defines + exactDivisions() + kHlslEntry;
        if (const char *dump = std::getenv("PS2X_GS_D3D12_DUMP"))
            if (FILE *f = std::fopen(dump, "wb"))
            {
                std::fwrite(src.data(), 1, src.size(), f);
                std::fclose(f);
            }
        // IEEE strictness: no contraction or reassociation, so the arithmetic follows the CPU backend's (-ffp-contract=off).
        // PS2X_GS_D3D12_OPT=0..3 (default 3): FXC optimization level
        static const UINT kOpt[4] = {D3DCOMPILE_OPTIMIZATION_LEVEL0, D3DCOMPILE_OPTIMIZATION_LEVEL1, D3DCOMPILE_OPTIMIZATION_LEVEL2,
                                     D3DCOMPILE_OPTIMIZATION_LEVEL3};
        const char *optEnv = std::getenv("PS2X_GS_D3D12_OPT");
        const int opt = optEnv ? std::clamp(std::atoi(optEnv), 0, 3) : 3;
        const UINT flags = D3DCOMPILE_IEEE_STRICTNESS | kOpt[opt];
        std::vector<char> vs, ps;
        if (!compileCached(src, "gs_vs", "vs_5_1", flags, vs) || !compileCached(src, "gs_fs", "ps_5_1", flags, ps))
            return false;
        ID3DBlob *err = nullptr;
        HRESULT hr = S_OK;

        // root signature: b0 constants; u0 frame/Z (ROV), u1 texture alias; t0 swizzle, t1 vertices, t2..t5 batch data
        D3D12_ROOT_PARAMETER p[9]{};
        p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        p[0].Constants.Num32BitValues = 4;
        p[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
        for (int i = 1; i <= 2; ++i)
        {
            p[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
            p[i].Descriptor.ShaderRegister = static_cast<UINT>(i - 1);
            p[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        }
        for (int i = 3; i <= 8; ++i)
        {
            p[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
            p[i].Descriptor.ShaderRegister = static_cast<UINT>(i - 3);
            p[i].ShaderVisibility = i == 4 ? D3D12_SHADER_VISIBILITY_VERTEX : D3D12_SHADER_VISIBILITY_PIXEL;
        }
        D3D12_ROOT_SIGNATURE_DESC rsd{9, p, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        ID3DBlob *rsb = nullptr;
        if (FAILED(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &rsb, &err)) ||
            FAILED(m_dev->CreateRootSignature(0, rsb->GetBufferPointer(), rsb->GetBufferSize(), __uuidof(ID3D12RootSignature),
                                              reinterpret_cast<void **>(&m_rootSig))))
        {
            std::fprintf(stderr, "[gs:d3d12] root signature failed: %s\n", err ? static_cast<const char *>(err->GetBufferPointer()) : "?");
            release(err);
            release(rsb);
            return false;
        }
        release(rsb);

        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = m_rootSig;
        pd.VS = {vs.data(), vs.size()};
        pd.PS = {ps.data(), ps.size()};
        pd.BlendState.RenderTarget[0].RenderTargetWriteMask = 0;
        pd.SampleMask = 0xFFFFFFFFu;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pd.RasterizerState.DepthClipEnable = TRUE;
        pd.DepthStencilState.DepthEnable = FALSE;
        pd.DepthStencilState.StencilEnable = FALSE;
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.NumRenderTargets = 0;
        pd.SampleDesc.Count = 1;
        hr = m_dev->CreateGraphicsPipelineState(&pd, __uuidof(ID3D12PipelineState), reinterpret_cast<void **>(&m_pso));
        if (FAILED(hr))
        {
            std::fprintf(stderr, "[gs:d3d12] pipeline state failed: 0x%08lx\n", static_cast<unsigned long>(hr));
            return false;
        }
        return true;
    }

    ID3D12Device3 *m_dev = nullptr;
    ID3D12Heap *m_vramHeap = nullptr;
    ID3D12Resource *m_vramBuf = nullptr;
    Mapped m_swz;
    ID3D12RootSignature *m_rootSig = nullptr;
    ID3D12PipelineState *m_pso = nullptr;
    ID3D12CommandQueue *m_queue = nullptr;
    ID3D12Fence *m_fence = nullptr;
    HANDLE m_event = nullptr;
    std::mutex m_queueMutex, m_waitMutex;
    uint64_t m_fenceValue = 0;
    uint64_t m_lastSubmitted = 0;
    std::vector<Slot> m_slots;
    int m_next = 0;
    uint32_t m_vramSize = 0;
    bool m_noRov = false;
    bool m_timing = false;
    ID3D12QueryHeap *m_tsHeap = nullptr;
    ID3D12Resource *m_tsRead = nullptr;
    const uint64_t *m_tsPtr = nullptr;
    uint64_t m_tsFreq = 1;
    std::atomic<uint64_t> m_gpuNs{0};
    static constexpr int kSnapSlots = 3;
    Snap m_snap[kSnapSlots];
    std::atomic<int> m_snapLatest{-1};
    uint64_t m_snapSeq = 0, m_snapDoneSeq = 0;
    int m_snapNext = 0;
    char m_name[192] = "Direct3D 12";
};
} // namespace

GSHw::Device *GSHw::CreateMetalDevice()
{
    return new D3D12Device();
}

// PS2X_GS_VERIFY=gpu (session-35 reference shader) is Metal only: the renderer falls back to the CPU shadow
GSHw::Device *GSHw::CreateMetalDeviceReference()
{
    return nullptr;
}
