// Diagnostics: PES6_PROBE=addr,addr,... counts (and logs the first calls of) arbitrary guest functions;
// PES6_PROBE_MAX, PES6_PROBE_EVERY, PES6_PROBE_ABI refine it. Installed after the other overrides (main.cpp), so a
// probe wraps whatever override is already on that address.
#include "pes6_overrides.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <utility>

namespace pes6
{
    namespace
    {
        // PES6_PROBE=addr,addr,...  counts (and logs the first calls of) arbitrary guest functions.
        constexpr size_t kMaxProbe = 48;
        struct Probe { uint32_t addr; PS2Runtime::RecompiledFunction orig; uint64_t calls; };
        Probe g_probes[kMaxProbe] = {};
        size_t g_probeCount = 0;
        uint64_t g_probeMax = 6;

        template <size_t I>
        void probeThunk(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            Probe &p = g_probes[I];
            if (++p.calls <= g_probeMax)
                std::cerr << "[pes6:probe] vb" << runtime->eeScheduler().currentVSyncTick() << " t" << runtime->eeScheduler().currentThreadId() << " 0x" << std::hex << p.addr << " #" << std::dec << p.calls << std::hex << " a0=0x" << GPR_U32(ctx, 4)
                          << " a1=0x" << GPR_U32(ctx, 5) << " a2=0x" << GPR_U32(ctx, 6) << " a3=0x" << GPR_U32(ctx, 7) << " ra=0x"
                          << GPR_U32(ctx, 31) << " sp=0x" << GPR_U32(ctx, 29) << " s0=0x" << GPR_U32(ctx, 16) << " s1=0x" << GPR_U32(ctx, 17) << " s2=0x" << GPR_U32(ctx, 18)
                          << " s5=0x" << GPR_U32(ctx, 21) << std::dec << std::endl;
            // PES6_PROBE_EVERY=<n>: every n-th call, also print f12/f13 and the first 8 floats behind a0..a3 and t0.
            static const uint64_t probeEvery = std::getenv("PES6_PROBE_EVERY") ? std::strtoull(std::getenv("PES6_PROBE_EVERY"), nullptr, 10) : 0u;
            if (probeEvery != 0u && (p.calls % probeEvery) == 0u)
            {
                std::fprintf(stderr, "[pes6:probe+] vb%llu 0x%x #%llu f12=%g f13=%g t0=0x%x\n",
                             static_cast<unsigned long long>(runtime->eeScheduler().currentVSyncTick()), p.addr,
                             static_cast<unsigned long long>(p.calls), ctx->f[12], ctx->f[13], GPR_U32(ctx, 8));
                const int regs[5] = {4, 5, 6, 7, 8};
                for (int r : regs)
                {
                    const uint32_t a = GPR_U32(ctx, r) & 0x01FFFFFFu;
                    if (a == 0u || a + 0x80u > 0x02000000u)
                        continue;
                    float f[32];
                    std::memcpy(f, rdram + a, sizeof(f));
                    std::fprintf(stderr, "[pes6:probe+]   $%d=0x%x:", r, a);
                    for (int k = 0; k < 32; ++k)
                        std::fprintf(stderr, "%s%g", (k % 4) ? " " : " | ", f[k]);
                    std::fprintf(stderr, "\n");
                }
            }
            // PES6_PROBE_ABI=1: check that the probed function preserves the callee-saved registers. Only judged
            // when it comes back in one piece (pc == the return address it was called with, sp unchanged).
            static const bool abi = std::getenv("PES6_PROBE_ABI") != nullptr;
            if (!abi)
            {
                p.orig(rdram, ctx, runtime);
                return;
            }
            uint32_t saved[9];
            for (int r = 0; r < 8; ++r) saved[r] = GPR_U32(ctx, 16 + r);
            saved[8] = GPR_U32(ctx, 30);
            const uint32_t spIn = GPR_U32(ctx, 29), raIn = GPR_U32(ctx, 31);
            const uint32_t a0In = GPR_U32(ctx, 4);
            p.orig(rdram, ctx, runtime);
            if (ctx->pc == raIn && GPR_U32(ctx, 29) == spIn)
            {
                static uint32_t lastRet = 0xDEADBEEFu, lastA0 = 0xDEADBEEFu;
                static int retShown = 0;
                if ((GPR_U32(ctx, 2) != lastRet || a0In != lastA0) && retShown < 40)
                {
                    ++retShown;
                    lastRet = GPR_U32(ctx, 2); lastA0 = a0In;
                    std::cerr << "[pes6:ret] 0x" << std::hex << p.addr << "(a0=0x" << a0In << ") -> v0=0x" << lastRet << " (call #" << std::dec << p.calls << ")" << std::endl;
                }
                static int violations = 0;
                for (int r = 0; r < 9 && violations < 6; ++r)
                {
                    const int reg = r < 8 ? 16 + r : 30;
                    if (GPR_U32(ctx, reg) != saved[r])
                    {
                        ++violations;
                        std::cerr << "[pes6:abi] function 0x" << std::hex << p.addr << " returned to 0x" << raIn << " with $" << std::dec << reg
                                  << std::hex << " changed 0x" << saved[r] << " -> 0x" << GPR_U32(ctx, reg) << " (call #" << std::dec << p.calls << ")" << std::endl;
                    }
                }
            }
        }
        template <size_t... I>
        constexpr std::array<PS2Runtime::RecompiledFunction, sizeof...(I)> makeProbes(std::index_sequence<I...>)
        {
            return {{&probeThunk<I>...}};
        }
        const auto k_probeThunks = makeProbes(std::make_index_sequence<kMaxProbe>{});
    }

    void installIopProbe(PS2Runtime &runtime); // pes6_iopprobe.cpp: PES6_IOP_PROBE (EE->IOP requests per scene, docs/IOP_AUDIO.md)
    void dumpIopProbe();                       // ... its table per scene
    void installFileProbe(PS2Runtime &runtime); // pes6_fileprobe.cpp: PES6_FILE_PROBE (ADXF file reads, docs/FILE_SERVICE_PLAN.md)
    void dumpFileProbe();                       // ... its summary
    void installFileService(PS2Runtime &runtime); // pes6_fileservice.cpp: PES6_FILE_SERVICE=shadow (native reads, compared)
    void dumpFileService();                       // ... its summary
    void dumpIopAot();                         // pes6_iopmods.cpp: PES6_IOP_AUDIO_AOT counters
    void installIopModules(PS2Runtime &runtime); // pes6_iopmods.cpp: PES6_IOP_MODULES=min (phase 3a)
    void installAudioCri(PS2Runtime &runtime);   // pes6_audio_cri.cpp: PES6_AUDIO_CRI=native, PES6_AUDIO_CLIPS (phase 3b)
    void dumpAudioCri();

    void installProbes(PS2Runtime &runtime)
    {
        // phase 3 first, so that the IOP probe (outermost) still sees every call
        installIopModules(runtime);
        installAudioCri(runtime);
        installIopProbe(runtime);
        installFileProbe(runtime);
        installFileService(runtime); // after the file probe: outermost, so the probe still sees every call
        const char *env = std::getenv("PES6_PROBE");
        if (!env)
            return;
        if (const char *m = std::getenv("PES6_PROBE_MAX"))
            g_probeMax = std::strtoull(m, nullptr, 10);
        std::string list(env);
        size_t pos = 0;
        while (pos < list.size() && g_probeCount < kMaxProbe)
        {
            size_t end = list.find(',', pos);
            if (end == std::string::npos) end = list.size();
            const uint32_t addr = (uint32_t)std::strtoul(list.substr(pos, end - pos).c_str(), nullptr, 16);
            pos = end + 1;
            if (!runtime.hasFunction(addr))
            {
                std::cerr << "[pes6:probe] 0x" << std::hex << addr << std::dec << " has no function" << std::endl;
                continue;
            }
            g_probes[g_probeCount] = {addr, runtime.lookupFunction(addr), 0};
            runtime.replaceFunction(addr, k_probeThunks[g_probeCount]);
            ++g_probeCount;
        }
    }

    void dumpProbes(std::ostream &os)
    {
        dumpIopProbe();
        dumpFileProbe();
        dumpFileService();
        dumpIopAot();
        dumpAudioCri();
        for (size_t i = 0; i < g_probeCount; ++i)
            os << "[pes6:probe] 0x" << std::hex << g_probes[i].addr << std::dec << " calls=" << g_probes[i].calls << std::endl;
    }
}
