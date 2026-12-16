// Phase 3a (docs/IOP_AUDIO.md §6, §9.2): IOP modules that nobody uses are not loaded.
//
// PES6_IOP_MODULES=min (off by default): _sceSifLoadModule (0x10E338) answers "loaded" (a module id, start result 0)
// without loading SIO2MAN, MTAPMAN, PADMAN, MCMAN, MCSERV, USBD, USBKEYBD, CDVDSTM, DEV9, AVETCP, DEVGLUE, AVEPPP and
// AVEDHCP: pad, multitap, memory card, CD and network are already served on the EE side (libpad, libmtap, libmc,
// sceCd* bindings, "dev9 not found"). Left loaded: LIBSD, SDRDRV, AUDIO (Konami) and CRI_ADXI.
// PES6_IOP_MODULES=min+usb keeps USBD and USBKEYBD and the real keyboard RPC. Even with no keyboard attached,
// its timing affects stream reads and the commentary chosen by the EE (docs/IOP_AUDIO.md §14.4).
// With PES6_AUDIO_CRI=native (pes6_audio_cri.cpp) CRI_ADXI.IRX is not loaded either, whatever this switch says.
//
// USBKEYBD's place is taken by the answer "no USB keyboard" given on the EE side: the binding to its RPC server
// 0x80000211 succeeds (sceUsbKbInit 0x12E650 loops until it does); sceUsbKbGetInfo (0x12E590) writes what the real
// module answers without a keyboard (captured with PES6_IOP_PROBE: max_connect 1, now_connect 0) and returns 0, without
// RPC and without touching the library's semaphore (it waits on it before its nowait RPC and the RPC's end function
// gives it back). The other two nowait calls (0x12E520, 0x12E4B0: reads) answer 0 with no data and say so in the log;
// with no keyboard the game does not make them. The synchronous ones (0x12E3xx, LED and the like) are not seen.
#include "pes6_overrides.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"
#include "ps2x/iop/iop_aot.h"

#include <dlfcn.h> // Windows: work/win/include/dlfcn.h (LoadLibrary)
#ifndef _WIN32
#include <mach-o/dyld.h>
#endif
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace pes6
{
    bool audioCriNative(); // pes6_audio_cri.cpp

    namespace
    {
        constexpr uint32_t kUsbKbSid = 0x80000211u;
        uint8_t *g_ram = nullptr;
        PS2Runtime *g_rt = nullptr;
        bool g_min = false, g_keepUsb = false;
        PS2Runtime::RecompiledFunction g_origLoad = nullptr, g_origBind = nullptr;
        unsigned g_skipped = 0, g_kbCalls = 0;

        uint64_t vb() { return g_rt ? g_rt->eeScheduler().currentVSyncTick() : 0u; }

        const char *const k_unused[] = {"SIO2MAN", "MTAPMAN", "PADMAN", "MCMAN", "MCSERV", "USBD", "USBKEYBD", "CDVDSTM",
                                        "DEV9", "AVETCP", "DEVGLUE", "AVEPPP", "AVEDHCP"};

        bool skip(const std::string &path)
        {
            // "cdrom0:\IOP\NAME.IRX;1"
            const size_t s = path.find_last_of("\\/:");
            std::string name = path.substr(s == std::string::npos ? 0 : s + 1);
            name = name.substr(0, name.find('.'));
            if (name == "CRI_ADXI")
                return audioCriNative();
            if (!g_min)
                return false;
            if (g_keepUsb && (name == "USBD" || name == "USBKEYBD"))
                return false;
            for (const char *u : k_unused)
                if (name == u)
                    return true;
            return false;
        }

        void wLoad(uint8_t *ram, R5900Context *c, PS2Runtime *rt)
        {
            const uint32_t path = GPR_U32(c, 4), result = GPR_U32(c, 7);
            const std::string p((const char *)g_ram + (path & 0x01FFFFFFu), strnlen((const char *)g_ram + (path & 0x01FFFFFFu), 128));
            if (!skip(p))
            {
                g_origLoad(ram, c, rt);
                return;
            }
            ++g_skipped;
            if (result != 0u)
                std::memset(g_ram + (result & 0x01FFFFFCu), 0, 4); // the module's start result: RESIDENT_END (0)
            std::fprintf(stderr, "[pes6:iop] vb%llu %s not loaded\n", (unsigned long long)vb(), p.c_str());
            SET_GPR_U64(c, 2, 0x100u + g_skipped); // a module id (>= 0)
            c->pc = GPR_U32(c, 31);
        }

        // sceSifBindRpc: the keyboard server is "there" (client->server != 0, offset 0x24 of sceSifClientData)
        void wBind(uint8_t *ram, R5900Context *c, PS2Runtime *rt)
        {
            const uint32_t client = GPR_U32(c, 4), sid = GPR_U32(c, 5), ra = GPR_U32(c, 31);
            g_origBind(ram, c, rt);
            if (sid == kUsbKbSid && client != 0u)
            {
                std::memcpy(g_ram + ((client + 0x24u) & 0x01FFFFFCu), &client, 4);
                SET_GPR_U64(c, 2, 0);
                c->pc = ra;
            }
        }

        // the reply of USBKEYBD with no keyboard (32 bytes), fno 1 (sceUsbKbGetInfo): max_connect, now_connect,
        // status[] (docs/IOP_AUDIO.md §9.1)
        uint8_t g_infoReply[32] = {};

        void kbGetInfo(uint8_t *, R5900Context *c, PS2Runtime *) // 0x12E590 (info)
        {
            const uint32_t info = GPR_U32(c, 4);
            if (info != 0u)
                std::memcpy(g_ram + (info & 0x01FFFFFFu), g_infoReply, sizeof g_infoReply);
            ++g_kbCalls;
            SET_GPR_U64(c, 2, 0);
            c->pc = GPR_U32(c, 31);
        }
        void kbOther(uint8_t *, R5900Context *c, PS2Runtime *) // read/other requests: nothing connected, nothing read
        {
            ++g_kbCalls;
            std::fprintf(stderr, "[pes6:iop] vb%llu USB keyboard call at ra=0x%x answered with nothing\n", (unsigned long long)vb(),
                         GPR_U32(c, 31));
            SET_GPR_U64(c, 2, 0);
            c->pc = GPR_U32(c, 31);
        }
    }

    // Phase 3, step 4 (docs/IOP_AUDIO.md §11): AUDIO.IRX and LIBSD.IRX recompiled ahead of time. PES6_IOP_AUDIO_AOT=1
    // (or the path of the dylib) loads the module provider made by tools/iop_aot.sh from the game's IRX (derived from
    // the disc: it stays in work/iopaot/, or in the app's Frameworks) and registers its modules with the IOP emulator,
    // which runs their code natively where it would have interpreted it (same instructions, same timing).
    // "1" looks for iop_aot.dylib next to the program, in ../Frameworks (the app) and in ../iopaot (work/harness-build).
    static bool g_aotOn = false;
    void dumpIopAot();
    static void installIopAot()
    {
        const char *e = std::getenv("PES6_IOP_AUDIO_AOT");
        if (!e || !*e || std::strcmp(e, "0") == 0)
            return;
        std::string path = e;
#ifdef _WIN32 // Windows build: =1 is iop_aot.dll, found next to the exe by LoadLibrary
        if (path == "1")
            path = "iop_aot.dll";
#else
        if (path == "1")
        {
            char exe[4096];
            uint32_t size = sizeof(exe);
            std::string dir = ".";
            if (_NSGetExecutablePath(exe, &size) == 0)
            {
                dir = exe;
                dir = dir.substr(0, dir.find_last_of('/'));
            }
            path.clear();
            for (const char *rel : {"/iop_aot.dylib", "/../Frameworks/iop_aot.dylib", "/../iopaot/iop_aot.dylib"})
            {
                const std::string p = dir + rel;
                if (FILE *f = std::fopen(p.c_str(), "rb"))
                {
                    std::fclose(f);
                    path = p;
                    break;
                }
            }
            if (path.empty())
            {
                std::fprintf(stderr, "[iop-aot] PES6_IOP_AUDIO_AOT=1 but no iop_aot.dylib found (tools/iop_aot.sh): IOP interpreted\n");
                return;
            }
        }
#endif
        void *h = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        using ListFn = const ps2x_iop_aot_module *const *(*)(uint32_t *);
        ListFn list = h ? reinterpret_cast<ListFn>(dlsym(h, "ps2x_iop_aot_modules")) : nullptr;
        if (!list)
        {
            std::fprintf(stderr, "[iop-aot] %s: %s: IOP interpreted\n", path.c_str(), h ? "no module list" : dlerror());
            return;
        }
        uint32_t count = 0;
        const ps2x_iop_aot_module *const *mods = list(&count);
        for (uint32_t i = 0; i < count; ++i)
        {
            ps2x_iop_aot_register(mods[i]);
            std::fprintf(stderr, "[iop-aot] %s: module %s (%u bytes) registered\n", path.c_str(), mods[i]->name,
                         mods[i]->image_size);
        }
        g_aotOn = true;
        std::atexit(dumpIopAot); // PS2X_EXIT_AT_VB leaves with exit()
    }

    void dumpIopAot() // from dumpProbes (the harness leaves with _Exit) and at exit()
    {
        if (!g_aotOn)
            return;
        g_aotOn = false; // once
        ps2x_iop_aot_stats st{};
        ps2x_iop_aot_get_stats(&st);
        std::fprintf(stderr, "[iop-aot] recompiled %llu IOP instructions in %llu calls (%llu misses), the rest of the IOP "
                             "%llu, stores outside RAM %llu, modules attached %u\n",
                     (unsigned long long)st.instructions, (unsigned long long)st.calls, (unsigned long long)st.misses,
                     (unsigned long long)st.interpreted, (unsigned long long)st.slow_stores, st.attached);
    }

    void installIopModules(PS2Runtime &runtime)
    {
        installIopAot();
        const char *e = std::getenv("PES6_IOP_MODULES");
        g_keepUsb = e && std::strcmp(e, "min+usb") == 0;
        g_min = g_keepUsb || (e && std::strcmp(e, "min") == 0);
        if (!g_min && !audioCriNative())
            return;
        g_rt = &runtime;
        g_ram = runtime.memory().getRDRAM();
        g_origLoad = runtime.lookupFunction(0x0010E338u); // _sceSifLoadModule
        runtime.replaceFunction(0x0010E338u, wLoad);
        if (g_min && !g_keepUsb)
        {
            g_origBind = runtime.lookupFunction(0x001090C8u); // sceSifBindRpc
            runtime.replaceFunction(0x001090C8u, wBind);
            // captured reply (PES6_IOP_PROBE, USBKEYBD without a keyboard): see g_infoReply's comment
            const uint32_t maxConnect = 1u;
            std::memcpy(g_infoReply, &maxConnect, 4);
            runtime.replaceFunction(0x0012E590u, kbGetInfo);
            runtime.replaceFunction(0x0012E520u, kbOther);
            runtime.replaceFunction(0x0012E4B0u, kbOther);
        }
        const char *mode = g_keepUsb ? "minimal with USB keyboard RPC" : (g_min ? "unused ones not loaded, no USB keyboard" : "all");
        std::fprintf(stderr, "[pes6:iop] modules: %s%s\n", mode,
                     audioCriNative() ? ", CRI_ADXI not loaded (PES6_AUDIO_CRI=native)" : "");
    }
}
