// D3D12 Rasterizer Ordered Views trial (docs/LINUX_VULKAN_TRIAL.md §4): does this GPU order the pixel shader's
// read-modify-write of a buffer the way the GS needs (the Metal raster order groups / Vulkan fragment shader
// interlock counterpart)? N full-screen triangles overlap every pixel; each does v = v*31 + (instance+1) on the
// pixel's element (32-, 16- or 8-bit, packed in 32-bit words; narrow elements: ordered load + atomic xor of the
// element's bits). The result depends on the order; it is compared with the CPU. Without ROV (plain UAV) the same
// shader shows what goes wrong. usage: rovtest [width height quads]
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <d3dcompiler.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#define CHECK(x)                                                                         \
    do                                                                                   \
    {                                                                                    \
        HRESULT hr_ = (x);                                                               \
        if (FAILED(hr_))                                                                 \
        {                                                                                \
            std::printf("FAILED %s: 0x%08lx (line %d)\n", #x, (unsigned long)hr_, __LINE__); \
            std::exit(1);                                                                \
        }                                                                                \
    } while (0)

static const char *kShader = R"(
cbuffer C : register(b0) { uint W; uint bits; };
#ifdef USE_ROV
RasterizerOrderedByteAddressBuffer buf : register(u0);
#else
RWByteAddressBuffer buf : register(u0);
#endif
struct V { float4 pos : SV_Position; nointerpolation uint inst : INST; };
V vs(uint vid : SV_VertexID, uint inst : SV_InstanceID)
{
    V o;
    float2 uv = float2((vid << 1) & 2, vid & 2);
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    o.inst = inst;
    return o;
}
void ps(V i)
{
    uint2 p = uint2(i.pos.xy);
    uint idx = p.y * W + p.x;
    uint val = i.inst + 1;
    if (bits == 32)
    {
        uint o = buf.Load(idx * 4);
        buf.Store(idx * 4, o * 31u + val);
    }
    else
    {
        uint per = 32 / bits;
        uint word = idx / per;
        uint sh = (idx % per) * bits;
        uint mask = (1u << bits) - 1u;
        uint o = (buf.Load(word * 4) >> sh) & mask;
        uint n = (o * 31u + val) & mask;
        uint prev;
        buf.InterlockedXor(word * 4, (o ^ n) << sh, prev);
    }
}
)";

static ID3DBlob *compile(const char *entry, const char *target, bool rov)
{
    D3D_SHADER_MACRO defs[] = {{"USE_ROV", "1"}, {nullptr, nullptr}};
    ID3DBlob *code = nullptr, *err = nullptr;
    HRESULT hr = D3DCompile(kShader, std::strlen(kShader), "rov.hlsl", rov ? defs : defs + 1, nullptr, entry, target,
                            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr))
    {
        std::printf("shader %s (%s): %s\n", entry, rov ? "rov" : "plain", err ? (const char *)err->GetBufferPointer() : "?");
        std::exit(1);
    }
    return code;
}

int main(int argc, char **argv)
{
    const UINT W = argc > 3 ? std::atoi(argv[1]) : 1024, H = argc > 3 ? std::atoi(argv[2]) : 1024;
    const UINT N = argc > 3 ? std::atoi(argv[3]) : 256;

    IDXGIFactory4 *factory = nullptr;
    CHECK(CreateDXGIFactory1(__uuidof(IDXGIFactory4), (void **)&factory));
    IDXGIAdapter1 *adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i)
    {
        DXGI_ADAPTER_DESC1 d;
        adapter->GetDesc1(&d);
        if (!(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
        {
            std::printf("adapter: %ls (vendor 0x%04x device 0x%04x, %llu MB dedicated)\n", d.Description, d.VendorId, d.DeviceId,
                        (unsigned long long)(d.DedicatedVideoMemory >> 20));
            break;
        }
        adapter->Release();
        adapter = nullptr;
    }
    ID3D12Device *dev = nullptr;
    CHECK(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), (void **)&dev));

    static const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    D3D12_FEATURE_DATA_FEATURE_LEVELS fl{};
    fl.NumFeatureLevels = 4;
    fl.pFeatureLevelsRequested = levels;
    dev->CheckFeatureSupport(D3D12_FEATURE_FEATURE_LEVELS, &fl, sizeof(fl));
    D3D12_FEATURE_DATA_D3D12_OPTIONS o{};
    dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &o, sizeof(o));
    D3D12_FEATURE_DATA_SHADER_MODEL sm{D3D_SHADER_MODEL_6_0};
    for (int m : {0x67, 0x66, 0x65, 0x64, 0x63, 0x62, 0x61, 0x60})
    {
        sm.HighestShaderModel = D3D_SHADER_MODEL(m);
        if (SUCCEEDED(dev->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm))))
            break;
    }
    std::printf("max feature level 0x%x, shader model 0x%x\n", fl.MaxSupportedFeatureLevel, sm.HighestShaderModel);
    std::printf("ROVsSupported %d, TypedUAVLoadAdditionalFormats %d, ResourceBindingTier %d, ConservativeRasterizationTier %d, "
                "StandardSwizzle64KB %d\n",
                o.ROVsSupported, o.TypedUAVLoadAdditionalFormats, o.ResourceBindingTier, o.ConservativeRasterizationTier,
                o.StandardSwizzle64KBSupported);
    if (!o.ROVsSupported)
    {
        std::printf("no ROVs: stop\n");
        return 2;
    }

    // root signature: b0 = 2 constants, u0 = root UAV (raw buffer)
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants.Num32BitValues = 2;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC rsd{2, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ID3DBlob *rsb = nullptr, *rse = nullptr;
    CHECK(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &rsb, &rse));
    ID3D12RootSignature *rs = nullptr;
    CHECK(dev->CreateRootSignature(0, rsb->GetBufferPointer(), rsb->GetBufferSize(), __uuidof(ID3D12RootSignature), (void **)&rs));

    ID3DBlob *vs = compile("vs", "vs_5_1", true);
    ID3D12PipelineState *pso[2] = {};
    for (int rov = 0; rov < 2; ++rov)
    {
        ID3DBlob *ps = compile("ps", "ps_5_1", rov != 0);
        D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
        d.pRootSignature = rs;
        d.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
        d.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
        d.BlendState.RenderTarget[0].RenderTargetWriteMask = 0;
        d.SampleMask = 0xFFFFFFFFu;
        d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        d.RasterizerState.DepthClipEnable = TRUE;
        d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        d.NumRenderTargets = 0;
        d.SampleDesc.Count = 1;
        CHECK(dev->CreateGraphicsPipelineState(&d, __uuidof(ID3D12PipelineState), (void **)&pso[rov]));
    }

    const UINT64 bytes = UINT64(W) * H * 4;
    D3D12_HEAP_PROPERTIES def{D3D12_HEAP_TYPE_DEFAULT}, rb{D3D12_HEAP_TYPE_READBACK};
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = bytes;
    bd.Height = 1;
    bd.DepthOrArraySize = 1;
    bd.MipLevels = 1;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    ID3D12Resource *buf = nullptr, *read = nullptr;
    CHECK(dev->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                       __uuidof(ID3D12Resource), (void **)&buf));
    bd.Flags = D3D12_RESOURCE_FLAG_NONE;
    CHECK(dev->CreateCommittedResource(&rb, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                       __uuidof(ID3D12Resource), (void **)&read));
    // zero source for clearing: an upload buffer of zeros
    D3D12_HEAP_PROPERTIES up{D3D12_HEAP_TYPE_UPLOAD};
    ID3D12Resource *zero = nullptr;
    CHECK(dev->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                       __uuidof(ID3D12Resource), (void **)&zero));
    void *zp = nullptr;
    zero->Map(0, nullptr, &zp);
    std::memset(zp, 0, bytes);
    zero->Unmap(0, nullptr);

    D3D12_COMMAND_QUEUE_DESC qd{D3D12_COMMAND_LIST_TYPE_DIRECT};
    ID3D12CommandQueue *q = nullptr;
    CHECK(dev->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), (void **)&q));
    ID3D12CommandAllocator *ca = nullptr;
    CHECK(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void **)&ca));
    ID3D12GraphicsCommandList *cl = nullptr;
    CHECK(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, ca, nullptr, __uuidof(ID3D12GraphicsCommandList), (void **)&cl));
    cl->Close();
    ID3D12Fence *fence = nullptr;
    CHECK(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void **)&fence));
    UINT64 fv = 0;
    HANDLE ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    auto wait = [&] {
        q->Signal(fence, ++fv);
        fence->SetEventOnCompletion(fv, ev);
        WaitForSingleObject(ev, INFINITE);
    };
    auto barrier = [&](ID3D12Resource *r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
        D3D12_RESOURCE_BARRIER br{};
        br.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        br.Transition.pResource = r;
        br.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        br.Transition.StateBefore = a;
        br.Transition.StateAfter = b;
        cl->ResourceBarrier(1, &br);
    };

    for (UINT bits : {32u, 16u, 8u})
    {
        // CPU reference: every pixel sees instances 0..N-1 in order
        const uint32_t mask = bits == 32 ? 0xFFFFFFFFu : ((1u << bits) - 1u);
        uint32_t expect = 0;
        for (UINT i = 0; i < N; ++i)
            expect = (expect * 31u + (i + 1u)) & mask;
        for (int rov = 1; rov >= 0; --rov)
        {
            CHECK(ca->Reset());
            CHECK(cl->Reset(ca, pso[rov]));
            cl->CopyResource(buf, zero);
            barrier(buf, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            cl->SetGraphicsRootSignature(rs);
            const UINT consts[2] = {W, bits};
            cl->SetGraphicsRoot32BitConstants(0, 2, consts, 0);
            cl->SetGraphicsRootUnorderedAccessView(1, buf->GetGPUVirtualAddress());
            D3D12_VIEWPORT vp{0, 0, float(W), float(H), 0, 1};
            D3D12_RECT sc{0, 0, LONG(W), LONG(H)};
            cl->RSSetViewports(1, &vp);
            cl->RSSetScissorRects(1, &sc);
            cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            cl->DrawInstanced(3, N, 0, 0);
            barrier(buf, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
            cl->CopyResource(read, buf);
            barrier(buf, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
            CHECK(cl->Close());
            ID3D12CommandList *lists[] = {cl};
            const auto t0 = std::chrono::steady_clock::now();
            q->ExecuteCommandLists(1, lists);
            wait();
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            uint32_t *p = nullptr;
            D3D12_RANGE r{0, SIZE_T(bytes)};
            read->Map(0, &r, (void **)&p);
            const UINT64 elems = UINT64(W) * H;
            UINT64 bad = 0;
            for (UINT64 e = 0; e < elems; ++e)
            {
                uint32_t v;
                if (bits == 32)
                    v = p[e];
                else
                {
                    const UINT per = 32 / bits;
                    v = (p[e / per] >> ((e % per) * bits)) & mask;
                }
                bad += v != expect;
            }
            read->Unmap(0, nullptr);
            std::printf("%2u-bit %-5s: %llu of %llu pixels wrong (%.3f%%), %.1f ms for %u quads (%.0f M fragments)\n", bits,
                        rov ? "ROV" : "plain", (unsigned long long)bad, (unsigned long long)elems, 100.0 * double(bad) / double(elems), ms,
                        N, double(elems) * N / 1e6);
        }
    }
    return 0;
}
