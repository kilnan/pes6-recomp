#pragma once
// Native rendering layer (docs/NATIVE_PORT.md).
#include "ps2_runtime.h"
#include "runtime/ps2_native_hooks.h"

#include <atomic>
#include <vector>
#include <cstdint>

struct GSPrimitiveBatch;

namespace pes6::native
{
    // what is being drawn right now (EE thread)
    struct DrawContext
    {
        uint32_t raDraw = 0;         // return address of the Pes6Model_Draw (0x142ED0) call
        uint32_t raOuter = 0;        // return address of the outermost draw call (0x142E10/0x142EC0/0x1428B0 or raDraw)
        uint32_t raOuterPending = 0; // set by the outer wrappers before they call 0x142ED0
        uint32_t model = 0;          // a0 of Pes6Model_Draw
        uint32_t matrix = 0;         // a2 of Pes6Model_Draw
        int depth = 0;
    };
    extern DrawContext g_draw;
    extern uint32_t g_partA3; // a3 of the current 0x1435B0 call (per-model texture-matrix table, see 0x143280/0x143290)
    extern std::atomic<uint64_t> g_vblank;

    constexpr uint32_t kTagStart = 0xA0u, kTagEnd = 0xB0u; // high nibble of the tag NOP's num field
    extern uint32_t g_seq;          // EE: last tag sequence number (20 bits used)
    extern bool g_attribActive;     // PES6_ATTRIB given
    void putTag(uint8_t *rdram, uint32_t addr, uint32_t kind, uint32_t seq);
    inline uint32_t tagSeq(uint32_t code) { return ((((code >> 16) & 0x0Fu)) << 16) | (code & 0xFFFFu); }
    inline uint32_t tagKind(uint32_t code) { return (code >> 16) & 0xF0u; }

    void installNative(PS2Runtime &runtime); // pes6_native.cpp, from installOverrides
    void finishNative();

    // native objects (pes6_native_ball.cpp)
    bool installObjects(PS2Runtime &runtime);                         // true if any object is on
    void finishObjects();                                             // print the counters
    bool gpuTransformOn();                                            // some kind is transformed on the GPU (PES6_NATIVE_SKIN+GPU)
    bool modelDrawHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt); // true = handled, skip the original
    // EE, per model part (0x1435B0): wants = this part should be drawn natively (uses g_draw); prepare = build its GIF
    // packet before the original runs (false = not possible, the emulated path stays); finish = after the original
    // built its packet in [begin, end) of the scratchpad (material registers come from there); abort = forget it
    bool objectWants(uint8_t *rdram, uint32_t model, uint32_t part);
    bool objectPrepare(uint32_t seq, uint8_t *rdram, uint32_t model, uint32_t part);
    void objectFinish(uint32_t seq, uint8_t *rdram, uint32_t begin, uint32_t end);
    void objectFinishDirect(uint32_t seq, const uint8_t *material, uint64_t textureId, std::vector<uint8_t> uploads);
    void objectAbort(uint32_t seq);
#if PS2X_NATIVE_HOOKS_VERSION >= 2
    void dispatchTag(uint32_t vifcode, struct Ps2xNativeOut *out); // worker: a tagged VIF1 NOP
#else
    void dispatchTag(uint32_t vifcode, const uint8_t **gif, uint32_t *gifBytes);
#endif
    bool vu1SkipHook(uint32_t pc);                                    // worker: skip this VU1 run
    void primObserver(const GSPrimitiveBatch &batch, uint32_t attribSeq); // worker: a primitive (when gsPrim is hooked)
    extern bool g_nativeVerify;                                       // PES6_NATIVE=...,verify

    // PES6_NATIVE_CENSUS (diagnostic, pes6_native.cpp): what objectWants/objectPrepare decided for the current part (EE).
    // outcome: 0 GPU transform, 1 host path (sub = GPU-transform refusal, 9 = no GPU transform for the kind),
    // 2 refused (sub = reason 20/21/24, 30 = shadow palette or view missing), 3 layout fail, 4 program fail,
    // 5 range fail (sub = why code of runHeader/runKernel), 6 kind off or unknown, 7 no part record, 8 cursor not aligned
    struct CensusNote
    {
        int kind = -1, outcome = 6, sub = 0, skinWhy = -1, why = 0;
    };
    extern bool g_censusOn;
    extern thread_local CensusNote t_census;
    uint32_t censusVerts(uint8_t *rdram, uint32_t part); // strip positions of the part's kernel (unpacks its block)
}
