// Can D3D12 wrap GS local memory allocated by the runtime (_aligned_malloc 4 MiB, 64 KiB aligned) without a copy,
// like Metal's newBufferWithBytesNoCopy? ID3D12Device3::OpenExistingHeapFromAddress + placed buffer; a copy-queue
// write checks the CPU sees GPU writes. Also prints the architecture (UMA) and double-precision support.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <cstdio>
#include <cstring>
#include <malloc.h>
#include <cstdint>
int main()
{
    IDXGIFactory4 *f = nullptr; CreateDXGIFactory1(__uuidof(IDXGIFactory4), (void **)&f);
    IDXGIAdapter1 *a = nullptr; f->EnumAdapters1(0, &a);
    ID3D12Device3 *dev = nullptr;
    if (FAILED(D3D12CreateDevice(a, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device3), (void **)&dev))) { std::printf("no Device3\n"); return 1; }
    D3D12_FEATURE_DATA_ARCHITECTURE ar{}; dev->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE, &ar, sizeof(ar));
    D3D12_FEATURE_DATA_D3D12_OPTIONS o{}; dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &o, sizeof(o));
    D3D12_FEATURE_DATA_EXISTING_HEAPS eh{}; dev->CheckFeatureSupport(D3D12_FEATURE_EXISTING_HEAPS, &eh, sizeof(eh));
    std::printf("UMA %d CacheCoherentUMA %d TileBasedRenderer %d doubles %d existingHeaps %d\n", ar.UMA, ar.CacheCoherentUMA,
                ar.TileBasedRenderer, o.DoublePrecisionFloatShaderOps, eh.Supported);
    const size_t size = 4u << 20;
    for (int kind = 0; kind < 2; ++kind)
    {
        uint8_t *mem = kind ? (uint8_t *)VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE)
                            : (uint8_t *)_aligned_malloc(size, 65536);
        std::memset(mem, 0x11, size);
        ID3D12Heap *heap = nullptr;
        HRESULT hr = dev->OpenExistingHeapFromAddress(mem, __uuidof(ID3D12Heap), (void **)&heap);
        std::printf("%s %p: OpenExistingHeapFromAddress 0x%08lx\n", kind ? "VirtualAlloc" : "_aligned_malloc", mem, (unsigned long)hr);
        if (FAILED(hr)) continue;
        D3D12_HEAP_DESC hd = heap->GetDesc();
        std::printf("  heap size %llu type %d cpu %d pool %d flags 0x%x\n", (unsigned long long)hd.SizeInBytes, hd.Properties.Type,
                    hd.Properties.CPUPageProperty, hd.Properties.MemoryPoolPreference, hd.Flags);
        D3D12_RESOURCE_DESC rd{}; rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; rd.Width = size; rd.Height = 1; rd.DepthOrArraySize = 1;
        rd.MipLevels = 1; rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS | D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER;
        ID3D12Resource *buf = nullptr;
        hr = dev->CreatePlacedResource(heap, 0, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, __uuidof(ID3D12Resource), (void **)&buf);
        std::printf("  placed buffer 0x%08lx\n", (unsigned long)hr);
        if (FAILED(hr)) continue;
        // GPU write: ClearUnorderedAccessViewUint needs descriptors; use a copy from an upload buffer instead
        D3D12_HEAP_PROPERTIES up{D3D12_HEAP_TYPE_UPLOAD};
        D3D12_RESOURCE_DESC ud = rd; ud.Width = 65536; ud.Flags = D3D12_RESOURCE_FLAG_NONE;
        ID3D12Resource *ub = nullptr;
        dev->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &ud, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, __uuidof(ID3D12Resource), (void **)&ub);
        void *p; ub->Map(0, nullptr, &p); std::memset(p, 0xAB, 65536); ub->Unmap(0, nullptr);
        ID3D12CommandQueue *q; D3D12_COMMAND_QUEUE_DESC qd{D3D12_COMMAND_LIST_TYPE_DIRECT};
        dev->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), (void **)&q);
        ID3D12CommandAllocator *ca; dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void **)&ca);
        ID3D12GraphicsCommandList *cl; dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, ca, nullptr, __uuidof(ID3D12GraphicsCommandList), (void **)&cl);
        cl->CopyBufferRegion(buf, 1 << 20, ub, 0, 65536);
        cl->Close();
        q->ExecuteCommandLists(1, (ID3D12CommandList **)&cl);
        ID3D12Fence *fe; dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void **)&fe);
        q->Signal(fe, 1); HANDLE ev = CreateEventA(nullptr, FALSE, FALSE, nullptr); fe->SetEventOnCompletion(1, ev); WaitForSingleObject(ev, INFINITE);
        std::printf("  cpu sees: before %02x at %02x after %02x (expect 11 ab 11)\n", mem[(1 << 20) - 1], mem[1 << 20], mem[(1 << 20) + 65536]);
    }
    return 0;
}
