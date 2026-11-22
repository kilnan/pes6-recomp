// Multi-image dispatch for PES6 (see docs/DESIGN_OVERLAYS.md).
#include "pes6_images.h"
#include "ps2_runtime_macros.h"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <vector>

// The dense table the PS2Recomp runtime dispatches through. The stock recompiler emits one per ELF;
// we own a single one that spans the resident image and every overlay slot.
extern const uint32_t g_ps2RecompiledFunctionTableBase = pes6::kTableBase;
extern const uint32_t g_ps2RecompiledFunctionTableEnd = pes6::kTableEnd;
extern const uint32_t g_ps2RecompiledFunctionTableSlotCount = (pes6::kTableEnd - pes6::kTableBase) >> 2;
PS2Runtime::RecompiledFunction g_ps2RecompiledFunctionTable[(pes6::kTableEnd - pes6::kTableBase) >> 2] = {};

namespace pes6
{
    namespace
    {
        std::vector<Image> &registry()
        {
            static std::vector<Image> images;
            return images;
        }
        std::vector<const Image *> g_active; // overlays currently owning table entries
        struct Range { uint32_t lo, hi; const char *what; };
        std::vector<Range> g_dataActive;     // data-only overlays (for reporting)
        PS2Runtime::RecompiledFunction g_origPostLoad = nullptr;
        PS2Runtime::RecompiledFunction g_origSlotRelease = nullptr;
        uint32_t g_activations = 0;

        inline uint32_t slotOf(uint32_t addr) { return (addr - kTableBase) >> 2; }

        void writeEntries(const Image &im)
        {
            for (uint32_t i = 0; i < im.entryCount; ++i)
            {
                const ImageEntry &e = im.entries[i];
                if (e.fn && e.addr >= kTableBase && e.addr < kTableEnd)
                    g_ps2RecompiledFunctionTable[slotOf(e.addr)] = e.fn;
            }
        }

        void clearRange(uint32_t lo, uint32_t hi)
        {
            lo = std::max(lo, kTableBase) & ~3u;
            hi = std::min(hi, kTableEnd);
            if (lo < hi)
                std::memset(&g_ps2RecompiledFunctionTable[slotOf(lo)], 0, (size_t)((hi - lo) >> 2) * sizeof(void *));
        }

        void evictOverlapping(uint32_t lo, uint32_t hi)
        {
            for (auto it = g_active.begin(); it != g_active.end();)
            {
                const Image *im = *it;
                if (im->load < hi && lo < im->end)
                {
                    std::cerr << "[pes6] evict " << im->name << " [0x" << std::hex << im->load << ",0x" << im->end << ")" << std::dec << std::endl;
                    clearRange(im->textLo, im->textHi);
                    it = g_active.erase(it);
                }
                else
                    ++it;
            }
        }

        void hookPostLoad(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t header = GPR_U32(ctx, 4);
            activateFromHeader(*runtime, rdram, header);
            g_origPostLoad(rdram, ctx, runtime); // BSS clear + static initialisers, as the game does it
        }

        void hookSlotRelease(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t slot = GPR_U32(ctx, 4);
            if (slot > 0 && slot < 13)
            {
                uint32_t base = 0, next = 0;
                std::memcpy(&base, rdram + kSlotTable + 4 * slot, 4);
                // the game clears [base, base+size); size comes from its own slot table. Evict by base match.
                for (auto it = g_active.begin(); it != g_active.end();)
                {
                    if ((*it)->load == base)
                    {
                        std::cerr << "[pes6] slot " << slot << " released: evict " << (*it)->name << std::endl;
                        clearRange((*it)->textLo, (*it)->textHi);
                        it = g_active.erase(it);
                    }
                    else
                        ++it;
                }
                (void)next;
            }
            g_origSlotRelease(rdram, ctx, runtime);
        }
    }

    ImageRegistrar::ImageRegistrar(const Image &image) { registry().push_back(image); }

    const Image *findByName(const char *name)
    {
        for (const Image &im : registry())
            if (std::strcmp(im.name, name) == 0)
                return &im;
        return nullptr;
    }

    const Image *activeAt(uint32_t address)
    {
        for (const Image *im : g_active)
            if (address >= im->load && address < im->end)
                return im;
        const Image *res = findByName("main");
        if (res && address >= res->load && address < res->end)
            return res;
        return nullptr;
    }

    bool install(PS2Runtime &runtime)
    {
        const Image *res = findByName("main");
        if (!res)
        {
            std::cerr << "[pes6] resident image is not linked in" << std::endl;
            return false;
        }
        writeEntries(*res);
        g_origPostLoad = g_ps2RecompiledFunctionTable[slotOf(kOverlayPostLoad)];
        g_origSlotRelease = g_ps2RecompiledFunctionTable[slotOf(kSlotRelease)];
        if (!g_origPostLoad)
        {
            std::cerr << "[pes6] loader routine 0x1FCEE0 is not in this build" << std::endl;
            return false;
        }
        runtime.replaceFunction(kOverlayPostLoad, hookPostLoad);
        if (g_origSlotRelease)
            runtime.replaceFunction(kSlotRelease, hookSlotRelease);
        std::cerr << "[pes6] " << registry().size() << " image(s) linked:";
        for (const Image &im : registry())
            std::cerr << " " << im.name << "(" << im.functionsBuilt << "/" << im.functionsTotal << ")";
        std::cerr << std::endl;
        return true;
    }

    const Image *activateFromHeader(PS2Runtime &runtime, const uint8_t *rdram, uint32_t header)
    {
        (void)runtime;
        uint32_t h[6];
        std::memcpy(h, rdram + (header & 0x01FFFFFFu), sizeof(h));
        char name[33] = {};
        std::memcpy(name, rdram + (header & 0x01FFFFFFu) + 0x20, 32);
        if (h[0] != 0x336F574Du) // "MWo3"
        {
            std::cerr << "[pes6] post-load at 0x" << std::hex << header << " without MWo3 header (0x" << h[0] << ")" << std::dec << std::endl;
            return nullptr;
        }
        const uint32_t id = h[1], load = h[2], text = h[3], data = h[4], bss = h[5];
        const uint32_t end = load + 0x40u + text + data + bss;
        ++g_activations;
        std::cerr << "[pes6] overlay loaded: " << name << " id=" << id << " at 0x" << std::hex << load << "..0x" << end
                  << std::dec << " text=" << text << " data=" << data << " bss=" << bss << std::endl;
        evictOverlapping(load, end);
        for (const Image &im : registry())
        {
            if (im.mwId == id && im.load == load)
            {
                writeEntries(im);
                g_active.push_back(&im);
                std::cerr << "[pes6] activated " << im.name << ": " << im.entryCount << " table entries, "
                          << im.functionsBuilt << "/" << im.functionsTotal << " functions built" << std::endl;
                return &im;
            }
        }
        if (text > 0xC0u)
            std::cerr << "[pes6] WARNING: code overlay " << name << " is not linked into this build" << std::endl;
        return nullptr;
    }

    void dumpState(std::ostream &os)
    {
        os << "[pes6] activations=" << g_activations << " active:";
        for (const Image *im : g_active)
            os << " " << im->name;
        os << std::endl;
    }

    void missingDirect(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t address, const char *image)
    {
        std::cerr << "[pes6] fall-through into function 0x" << std::hex << address << std::dec << " of image " << image
                  << " which is not compiled into this build" << std::endl;
        runtime->reportMissingFunction(rdram, ctx, address, ctx->pc, PS2Runtime::GuestBranchKind::DirectJump, "fallthrough");
        runtime->requestStop();
    }
}
