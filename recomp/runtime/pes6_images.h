// Multi-image dispatch for PES6 (see docs/DESIGN_OVERLAYS.md).
#pragma once
#include <cstddef>
#include <cstdint>
#include "ps2_runtime.h"

namespace pes6
{
    struct ImageEntry
    {
        uint32_t addr;
        PS2Runtime::RecompiledFunction fn;
    };

    struct Image
    {
        const char *name;
        uint32_t mwId;      // MWo3 header id (0 = resident ELF)
        uint32_t load;      // first guest address of the image
        uint32_t end;       // load + loaded bytes + BSS
        uint32_t textLo;
        uint32_t textHi;
        const ImageEntry *entries;
        uint32_t entryCount;
        uint32_t functionsBuilt; // functions compiled into this binary
        uint32_t functionsTotal; // functions the recompiler produced for the image
    };

    struct ImageRegistrar
    {
        explicit ImageRegistrar(const Image &image);
    };

    constexpr uint32_t kTableBase = 0x00100000u;
    constexpr uint32_t kTableEnd = 0x00D40000u;
    constexpr uint32_t kOverlayPostLoad = 0x001FCEE0u; // a0 = MWo3 header (load address), a1 = BSS offset
    constexpr uint32_t kSlotRelease = 0x001FC850u;     // a0 = slot index
    constexpr uint32_t kSlotTable = 0x003E7300u;       // 14 guest base addresses

    // Writes the resident image into the table and installs the loader hooks.
    bool install(PS2Runtime &runtime);

    // Activates the image whose MWo3 header sits at `header` in guest RAM (evicts overlapping images).
    // Returns the image, or nullptr for data-only / unknown overlays (overlapping images are still evicted).
    const Image *activateFromHeader(PS2Runtime &runtime, const uint8_t *rdram, uint32_t header);

    // Game-specific replacements (recomp/runtime/pes6_overrides.cpp; the modules are listed in pes6_overrides.h).
    void installOverrides(PS2Runtime &runtime);
    void dumpSdkCalls(std::ostream &os);     // pes6_hle.cpp
    void installProbes(PS2Runtime &runtime); // pes6_probes.cpp: PES6_PROBE=hexaddr,hexaddr,...
    void dumpProbes(std::ostream &os);

    const Image *findByName(const char *name);
    const Image *activeAt(uint32_t address); // which image currently owns this guest address, if any
    void dumpState(std::ostream &os);

    // Target of a generated fall-through into a function that was not compiled into this (subset) build.
    void missingDirect(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t address, const char *image);
}
