// Headless harness: runs the recompiled resident ELF from its entry point with the PS2Recomp runtime,
// no window, no audio device. Logs overlay activations and stops at the first missing piece.
// usage: pes6_headless <SLES_542.03> <disc.iso> [seconds] [cd_root_dir]
// cd_root_dir = directory with the small disc files extracted (IOP/*.IRX ...); cdrom0: paths resolve there.
#include "pes6_audio.h"
#include "pes6_images.h"
#include "pes6_state.h"
#ifdef PES6_NATIVE_LAYER
#include "pes6_native.h"
#endif
#include "ps2_runtime.h"

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

#include "ps2_runtime_macros.h"
#include <cstring>
#include <fstream>
#include <vector>

// Overlay self-test (no game boot): put two overlays that share a slot into guest RAM one after the other,
// activate each through the same routine the loader hook uses, and execute one leaf function of each
// through the dispatch table. usage: pes6_headless --selftest <SLES_542.03> <dir with extracted *.ovl>
namespace pes6::rewrite
{
    int unitReplay(const char *elf, const char *dir, const char *list); // recomp/game/unit_test.cpp
}

static int overlaySelfTest(const char *elf, const std::string &dir)
{
    PS2Runtime runtime;
    if (!runtime.initialize("pes6-selftest") || !runtime.loadELF(elf) || !pes6::install(runtime))
        return 1;
    uint8_t *rdram = runtime.memory().getRDRAM();
    int failures = 0;
    auto check = [&](bool ok, const char *what)
    {
        std::cerr << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
        failures += ok ? 0 : 1;
    };
    auto place = [&](const char *file) -> uint32_t
    {
        std::ifstream f(dir + "/" + file, std::ios::binary);
        std::vector<char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (b.size() < 0x80)
            return 0;
        uint32_t load = 0, text = 0, data = 0, bss = 0;
        std::memcpy(&load, &b[8], 4); std::memcpy(&text, &b[12], 4); std::memcpy(&data, &b[16], 4); std::memcpy(&bss, &b[20], 4);
        std::memcpy(rdram + load, b.data(), b.size());
        std::memset(rdram + load + 0x40 + text + data, 0, bss); // what 0x1FCEE0 does after the hook
        return load;
    };
    auto call = [&](uint32_t addr, R5900Context &ctx)
    {
        R5900Context *c = &ctx;
        c->pc = addr;
        SET_GPR_U32(c, 31, 0u);
        SET_GPR_U32(c, 29, 0x01F00000u);
        runtime.lookupFunction(addr)(rdram, &ctx, &runtime);
    };

    std::cerr << "[selftest] 1. bootset.ovl" << std::endl;
    uint32_t load = place("12_bootset.ovl");
    const pes6::Image *a = load ? pes6::activateFromHeader(runtime, rdram, load) : nullptr;
    check(a && std::strcmp(a->name, "bootset") == 0, "bootset activated from its MWo3 header");
    check(pes6::activeAt(0x008F6080u) == a, "address 0x8F6080 is owned by bootset");
    const PS2Runtime::RecompiledFunction bootsetFirst = runtime.hasFunction(0x008F6080u) ? runtime.lookupFunction(0x008F6080u) : nullptr;
    check(runtime.hasFunction(0x008F9410u), "bootset leaf 0x8F9410 is in the dispatch table");
    if (runtime.hasFunction(0x008F9410u))
    {
        R5900Context ctx{};
        rdram[0x008FB0D0u] = 0;
        call(0x008F9410u, ctx); // li a0,1 ; lui v1,0x90 ; jr ra ; sb a0,-0x4F30(v1)
        check(rdram[0x008FB0D0u] == 1 && ctx.pc == 0u, "bootset 0x8F9410 executed: wrote 1 to 0x8FB0D0 and returned");
    }

    std::cerr << "[selftest] 2. mc_conv.ovl into the same slot" << std::endl;
    load = place("16_mc_conv.ovl");
    const pes6::Image *b = load ? pes6::activateFromHeader(runtime, rdram, load) : nullptr;
    check(b && std::strcmp(b->name, "mc_conv") == 0, "mc_conv activated");
    check(pes6::activeAt(0x008F6080u) == b, "address 0x8F6080 is now owned by mc_conv (bootset evicted)");
    check(runtime.hasFunction(0x008F6080u) && runtime.lookupFunction(0x008F6080u) != bootsetFirst,
          "table entry 0x8F6080 changed from bootset's function to mc_conv's");
    if (runtime.hasFunction(0x008F6080u))
    {
        R5900Context ctx{};
        rdram[0x008FEA80u] = 5;
        call(0x008F6080u, ctx); // lui v0,0x90 ; lbu v0,-0x1580(v0) ; jr ra ; sltu v0,zero,v0
        R5900Context *c1 = &ctx;
        const bool one = GPR_U32(c1, 2) == 1u;
        rdram[0x008FEA80u] = 0;
        R5900Context ctx2{};
        call(0x008F6080u, ctx2);
        R5900Context *c2 = &ctx2;
        check(one && GPR_U32(c2, 2) == 0u, "mc_conv 0x8F6080 executed: returned (byte at 0x8FEA80 != 0) for 5 and for 0");
    }
    check(runtime.hasFunction(0x001FCEE0u), "resident loader routine 0x1FCEE0 still present (hooked)");
    pes6::dumpState(std::cerr);
    std::cerr << "[selftest] " << (failures ? "FAILED" : "PASSED") << " (" << failures << " failure(s))" << std::endl;
    return failures ? 1 : 0;
}

#ifdef PES6_WEB_PAGE
void pes6WebAttach(PS2Runtime &runtime);
#define main pes6_main
#endif
int main(int argc, char **argv)
{
    if (argc >= 4 && std::string(argv[1]) == "--selftest")
    {
        setenv("PS2X_HEADLESS", "1", 1);
        const int rc = overlaySelfTest(argv[2], argv[3]);
        std::cerr.flush();
        std::_Exit(rc);
    }
    if (argc >= 4 && std::string(argv[1]) == "--unit") // docs/REWRITE.md §29: the rewrites' unit tests, offline
    {
        const int rc = pes6::rewrite::unitReplay(argv[2], argv[3], argc > 4 ? argv[4] : nullptr);
        std::cerr.flush();
        std::_Exit(rc);
    }
    if (argc < 3)
    {
        std::cerr << "usage: " << argv[0] << " <SLES_542.03> <disc.iso> [seconds]" << std::endl;
        return 2;
    }
    // PES6_WINDOWED=1 (recomp/play.sh): the runtime's raylib window with real pad/keyboard input instead of the
    // headless loop; it runs until the window is closed.
    const bool windowed = std::getenv("PES6_WINDOWED") != nullptr;
    if (!windowed)
    {
        setenv("PS2X_HEADLESS", "1", 1);
        setenv("PS2X_HEADLESS_SECONDS", argc > 3 ? argv[3] : "20", 1);
    }

    PS2Runtime runtime;
    if (!runtime.initialize(windowed ? "Pro Evolution Soccer 6 (recomp)" : "pes6-headless"))
        return 1;
    runtime.setMissingFunctionPolicy(PS2Runtime::MissingFunctionPolicy::Stop);
    if (!runtime.loadELF(argv[1]))
        return 1;

    PS2Runtime::IoPaths paths = PS2Runtime::getIoPaths();
    paths.cdImage = std::filesystem::absolute(argv[2]);
    if (argc > 4)
        paths.cdRoot = std::filesystem::absolute(argv[4]);
    // PS2X_MC_ROOT=<dir>: memory card 1 folder (card 2 = sibling "mc1"). loadELF() has already set mcRoot to
    // <ELF dir>/mc0, so the runtime's own PS2X_MC_ROOT fallback in getMcRootPath() never ran: set it here.
    if (const char *mc = std::getenv("PS2X_MC_ROOT"); mc != nullptr && *mc != '\0')
        paths.mcRoot = std::filesystem::absolute(mc);
    PS2Runtime::setIoPaths(paths);
    std::cerr << "[pes6] memory card: " << PS2Runtime::getIoPaths().mcRoot.string() << std::endl;

    if (!pes6::install(runtime))
        return 1;
    pes6::installOverrides(runtime);
    pes6::installProbes(runtime);
#ifdef PES6_NATIVE_LAYER
    pes6::native::installNative(runtime); // docs/NATIVE_PORT.md: PES6_ATTRIB, PES6_NATIVE
#endif
    pes6::installAudio(); // SPU2 output: speakers in the window build, PS2X_WAV_OUT=<file>, PS2X_AUDIO=0 = off
    pes6::installState(runtime); // match state reader: PES6_STATE_DUMP=<file>, PES6_STATE_RAMDUMP=... (docs/MEMORY_MAP.md)
#ifdef PES6_WEB_PAGE
    pes6WebAttach(runtime); // web/harness/web_main.cpp: picture and pad for the browser page (docs/WEB_PORT.md)
#endif

    runtime.run();
    pes6::shutdownAudio();
    pes6::shutdownState();
#ifdef PES6_NATIVE_LAYER
    pes6::native::finishNative();
#endif
    pes6::dumpState(std::cerr);
    pes6::dumpSdkCalls(std::cerr);
    pes6::dumpProbes(std::cerr);
    std::cout.flush();
    std::cerr.flush();
    std::_Exit(0);
}
