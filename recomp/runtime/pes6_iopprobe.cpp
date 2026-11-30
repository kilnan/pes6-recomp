// Diagnostics for phase 3 (docs/IOP_AUDIO.md): PES6_IOP_PROBE=1 counts what the EE asks of the IOP, per scene.
// Off by default; installed from installProbes (pes6_probes.cpp), so every wrapper sits on top of the SDK binding or
// override already on that address and calls it unchanged. Reads guest state only, never writes it.
//
// Wrapped EE functions (SLES-54203 addresses, names from ext/pes6decomp/config/symbol_addrs.txt):
//   SIF/RPC   sceSifBindRpc 0x1090C8, sceSifCallRpc 0x1092A8, sceSifRegisterRpc 0x109580,
//             sceSifSetDma 0x105720, isceSifSetDma 0x105730, _sceSifLoadModule 0x10E338, sceSdRemote 0x112ED8
//   sound     SoundDriver_Command 0x24FA00 (Konami driver, AUDIO.IRX over RPC 0x770)
//   CRI ADX   ADXT_Create 0x164EB0, ADXT_StartAfs 0x168378, ADXT_Stop 0x165968, ADXT_SetOutVol 0x166770,
//             EE decoders 0x15B028 (stereo) and 0x15AA80 (mono) with host time spent in them
// Scene = level 0 of the scene stack at 0x510FD0 (2 boot, 3 title, 4/5 menus, 9 pre-match, 8 match).
// Output: [iopprobe] lines as things happen (first calls of each kind, PES6_IOP_PROBE_LOG=<n>, default 3) and a
// table per scene at the end (dumpProbes, or atexit with PS2X_EXIT_AT_VB; PS2X_BENCH leaves with _Exit, no table): calls, calls per vblank, bytes, callers.
#include "pes6_overrides.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <tuple>

namespace pes6
{
    namespace
    {
        bool g_on = false;
        unsigned g_logFirst = 3;
        PS2Runtime *g_rt = nullptr;
        uint8_t *g_ram = nullptr;

        uint32_t scene()
        {
            uint32_t s = 0;
            if (g_ram)
                std::memcpy(&s, g_ram + 0x510FD0u, 4);
            return s;
        }
        uint64_t vb() { return g_rt ? g_rt->eeScheduler().currentVSyncTick() : 0u; }

        // vblanks spent per scene, from the scene seen at each wrapped call (calls happen every frame)
        uint32_t g_curScene = ~0u;
        uint64_t g_sceneSince = 0;
        std::map<uint32_t, uint64_t> g_sceneVb;
        void noteScene()
        {
            const uint32_t s = scene();
            const uint64_t v = vb();
            if (s != g_curScene)
            {
                if (g_curScene != ~0u)
                    g_sceneVb[g_curScene] += v - g_sceneSince;
                std::fprintf(stderr, "[iopprobe] vb%llu scene %u\n", (unsigned long long)v, s);
                g_curScene = s;
                g_sceneSince = v;
            }
        }

        struct Stat
        {
            uint64_t calls = 0, bytesOut = 0, bytesIn = 0, nowait = 0;
            uint32_t ra = 0, minA = ~0u, maxA = 0;
            double hostUs = 0.0;
        };
        // key: (scene, kind, a, b)
        using Key = std::tuple<uint32_t, std::string, uint32_t, uint32_t>;
        std::map<Key, Stat> g_stats;
        std::map<std::tuple<std::string, uint32_t, uint32_t>, unsigned> g_logged;
        std::map<uint32_t, uint32_t> g_clientSid; // EE client struct -> sid

        Stat &stat(const char *kind, uint32_t a, uint32_t b) { return g_stats[Key{scene(), kind, a, b}]; }
        bool firstFew(const char *kind, uint32_t a, uint32_t b)
        {
            return ++g_logged[{kind, a, b}] <= g_logFirst;
        }
        std::string hex(uint32_t addr, uint32_t n)
        {
            std::string s;
            addr &= 0x01FFFFFFu;
            char b[4];
            for (uint32_t i = 0; i < n && addr + i < 0x02000000u; ++i)
            {
                std::snprintf(b, sizeof b, "%02x", g_ram[addr + i]);
                s += b;
                if ((i & 3u) == 3u) s += ' ';
            }
            return s;
        }
        uint32_t rd32(uint32_t addr)
        {
            uint32_t v = 0;
            addr &= 0x01FFFFFCu;
            std::memcpy(&v, g_ram + addr, 4);
            return v;
        }
        std::string cstr(uint32_t addr, size_t max = 96)
        {
            addr &= 0x01FFFFFFu;
            return std::string((const char *)g_ram + addr, strnlen((const char *)g_ram + addr, max));
        }

        enum Slot
        {
            kBind, kCall, kReg, kDma, kIDma, kLoad, kSdRemote, kSnd, kAdxCreate, kAdxStart, kAdxStop, kAdxVol,
            kDecSte, kDecMono, kSlots
        };
        PS2Runtime::RecompiledFunction g_orig[kSlots] = {};

        void wBind(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            noteScene();
            const uint32_t client = GPR_U32(c, 4), sid = GPR_U32(c, 5);
            g_clientSid[client] = sid;
            Stat &s = stat("bind", sid, 0);
            ++s.calls; s.ra = GPR_U32(c, 31);
            if (firstFew("bind", sid, 0))
                std::fprintf(stderr, "[iopprobe] vb%llu sceSifBindRpc client=0x%x sid=0x%x ra=0x%x\n", (unsigned long long)vb(), client, sid, s.ra);
            g_orig[kBind](r, c, rt);
        }

        void wCall(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            noteScene();
            const uint32_t client = GPR_U32(c, 4), fno = GPR_U32(c, 5), mode = GPR_U32(c, 6);
            const uint32_t send = GPR_U32(c, 7), ssize = GPR_U32(c, 8), recv = GPR_U32(c, 9), rsize = GPR_U32(c, 10);
            const auto it = g_clientSid.find(client);
            const uint32_t sid = it != g_clientSid.end() ? it->second : 0u;
            Stat &s = stat("call", sid, fno);
            ++s.calls; s.bytesOut += ssize; s.bytesIn += rsize; s.nowait += (mode & 1u) ? 1u : 0u; s.ra = GPR_U32(c, 31);
            if (send) { s.minA = std::min(s.minA, rd32(send)); s.maxA = std::max(s.maxA, rd32(send)); }
            if (firstFew("call", sid, fno))
                std::fprintf(stderr, "[iopprobe] vb%llu scene %u sceSifCallRpc sid=0x%x fno=0x%x mode=%u send=0x%x/%u recv=0x%x/%u ra=0x%x [%s]\n",
                             (unsigned long long)vb(), scene(), sid, fno, mode, send, ssize, recv, rsize, s.ra,
                             send ? hex(send, std::min<uint32_t>(ssize, 64u)).c_str() : "");
            // the reply of the USB keyboard module, what PES6_IOP_MODULES=min answers in its place (pes6_iopmods.cpp): the
            // runtime does not come back here after a nowait call, so it is read at the next call (the previous reply)
            if (sid == 0x80000211u && recv && firstFew("reply", sid, fno))
                std::fprintf(stderr, "[iopprobe] vb%llu previous reply sid=0x%x fno=0x%x [%s]\n", (unsigned long long)vb(), sid, fno,
                             hex(recv, std::min<uint32_t>(rsize, 64u)).c_str());
            g_orig[kCall](r, c, rt);
        }

        void wReg(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            noteScene();
            std::fprintf(stderr, "[iopprobe] vb%llu sceSifRegisterRpc (EE server) sd=0x%x sid=0x%x func=0x%x buf=0x%x ra=0x%x\n",
                         (unsigned long long)vb(), GPR_U32(c, 4), GPR_U32(c, 5), GPR_U32(c, 6), GPR_U32(c, 7), GPR_U32(c, 31));
            g_orig[kReg](r, c, rt);
        }

        void dma(const char *kind, Slot slot, uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            noteScene();
            const uint32_t desc = GPR_U32(c, 4), n = GPR_U32(c, 5), ra = GPR_U32(c, 31);
            Stat &s = stat(kind, ra, 0);
            ++s.calls; s.ra = ra;
            for (uint32_t i = 0; i < n && i < 32u; ++i)
            {
                const uint32_t src = rd32(desc + i * 16u), dst = rd32(desc + i * 16u + 4u), size = rd32(desc + i * 16u + 8u);
                s.bytesOut += size;
                s.minA = std::min(s.minA, dst);
                s.maxA = std::max(s.maxA, dst + size);
                if (firstFew(kind, ra, 0))
                    std::fprintf(stderr, "[iopprobe] vb%llu scene %u %s ee=0x%x -> iop=0x%x size=%u mode=0x%x ra=0x%x\n", (unsigned long long)vb(),
                                 scene(), kind, src, dst, size, rd32(desc + i * 16u + 12u), ra);
                // PES6_IOP_PROBE_DUMP=<dir>: the sound banks sent to AUDIO.IRX (SoundUpload, sceSifSetDma from 0x255BF8),
                // one file per transfer, with the vblank and the IOP address in the name (docs/IOP_AUDIO.md §10)
                static const char *dumpDir = std::getenv("PES6_IOP_PROBE_DUMP");
                if (dumpDir && *dumpDir && ra == 0x00255BF8u && size > 0u && size < 0x01000000u)
                {
                    static unsigned n = 0;
                    char path[1024];
                    std::snprintf(path, sizeof path, "%s/bank_%04u_vb%llu_iop%06x.bin", dumpDir, n++, (unsigned long long)vb(), dst);
                    if (FILE *f = std::fopen(path, "wb"))
                    {
                        std::fwrite(g_ram + (src & 0x01FFFFFFu), 1, std::min<uint32_t>(size, 0x02000000u - (src & 0x01FFFFFFu)), f);
                        std::fclose(f);
                    }
                }
            }
            g_orig[slot](r, c, rt);
        }
        void wDma(uint8_t *r, R5900Context *c, PS2Runtime *rt) { dma("setdma", kDma, r, c, rt); }
        void wIDma(uint8_t *r, R5900Context *c, PS2Runtime *rt) { dma("isetdma", kIDma, r, c, rt); }

        void wLoad(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            noteScene();
            const uint32_t path = GPR_U32(c, 4), alen = GPR_U32(c, 5), args = GPR_U32(c, 6);
            std::string a;
            for (uint32_t i = 0; args && i < alen && i < 200u; ++i)
            {
                const char ch = (char)g_ram[(args + i) & 0x01FFFFFFu];
                a += ch ? ch : ' ';
            }
            std::fprintf(stderr, "[iopprobe] vb%llu scene %u _sceSifLoadModule %s args=\"%s\" ra=0x%x\n", (unsigned long long)vb(), scene(),
                         cstr(path).c_str(), a.c_str(), GPR_U32(c, 31));
            ++stat("loadmodule", 0, 0).calls;
            g_orig[kLoad](r, c, rt);
        }

        void wSdRemote(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            noteScene();
            Stat &s = stat("sdremote", GPR_U32(c, 5), 0);
            ++s.calls; s.ra = GPR_U32(c, 31);
            if (firstFew("sdremote", GPR_U32(c, 5), 0))
                std::fprintf(stderr, "[iopprobe] vb%llu scene %u sceSdRemote a0=0x%x cmd=0x%x a2=0x%x a3=0x%x t0=0x%x ra=0x%x\n", (unsigned long long)vb(),
                             scene(), GPR_U32(c, 4), GPR_U32(c, 5), GPR_U32(c, 6), GPR_U32(c, 7), GPR_U32(c, 8), s.ra);
            g_orig[kSdRemote](r, c, rt);
        }

        void wSnd(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            noteScene();
            const uint32_t cmd = GPR_U32(c, 4);
            Stat &s = stat("sndcmd", cmd, 0);
            ++s.calls; s.ra = GPR_U32(c, 31);
            s.minA = std::min(s.minA, GPR_U32(c, 5)); s.maxA = std::max(s.maxA, GPR_U32(c, 5));
            static const bool allSnd = std::getenv("PES6_IOP_PROBE_SND") != nullptr; // every command, not the first few
            if (allSnd || firstFew("sndcmd", cmd, 0))
                std::fprintf(stderr, "[iopprobe] vb%llu scene %u SoundDriver_Command 0x%08x %d %d %d ra=0x%x\n", (unsigned long long)vb(), scene(), cmd,
                             (int)GPR_U32(c, 5), (int)GPR_U32(c, 6), (int)GPR_U32(c, 7), s.ra);
            g_orig[kSnd](r, c, rt);
        }

        void wAdxCreate(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            noteScene();
            ++stat("ADXT_Create", GPR_U32(c, 4), 0).calls;
            std::fprintf(stderr, "[iopprobe] vb%llu scene %u ADXT_Create maxnch=%u work=0x%x size=%u ra=0x%x\n", (unsigned long long)vb(), scene(),
                         GPR_U32(c, 4), GPR_U32(c, 5), GPR_U32(c, 6), GPR_U32(c, 31));
            g_orig[kAdxCreate](r, c, rt);
        }
        void wAdxStart(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            noteScene();
            const uint32_t archive = GPR_U32(c, 5), entry = GPR_U32(c, 6);
            Stat &s = stat("ADXT_StartAfs", archive, 0);
            ++s.calls; s.minA = std::min(s.minA, entry); s.maxA = std::max(s.maxA, entry); s.ra = GPR_U32(c, 31);
            if (firstFew("ADXT_StartAfs", archive, scene()))
                std::fprintf(stderr, "[iopprobe] vb%llu scene %u ADXT_StartAfs adxt=0x%x afs=%u entry=%u ra=0x%x\n", (unsigned long long)vb(), scene(),
                             GPR_U32(c, 4), archive, entry, s.ra);
            g_orig[kAdxStart](r, c, rt);
        }
        void wAdxStop(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            noteScene();
            ++stat("ADXT_Stop", 0, 0).calls;
            g_orig[kAdxStop](r, c, rt);
        }
        void wAdxVol(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            noteScene();
            Stat &s = stat("ADXT_SetOutVol", 0, 0);
            ++s.calls;
            const uint32_t v = GPR_U32(c, 5) + 0x10000u; // volume is signed (dB*10, <= 0): biased for min/max
            s.minA = std::min(s.minA, v); s.maxA = std::max(s.maxA, v);
            g_orig[kAdxVol](r, c, rt);
        }
        void dec(const char *kind, Slot slot, uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            noteScene();
            Stat &s = stat(kind, 0, 0);
            ++s.calls; s.ra = GPR_U32(c, 31);
            const uint32_t ra = GPR_U32(c, 31), sp = GPR_U32(c, 29);
            const auto t0 = std::chrono::steady_clock::now();
            g_orig[slot](r, c, rt);
            if (c->pc == ra && GPR_U32(c, 29) == sp) // came back in one piece: its time is the decoder's
                s.hostUs += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
        }
        void wDecSte(uint8_t *r, R5900Context *c, PS2Runtime *rt) { dec("adx_decode_stereo", kDecSte, r, c, rt); }
        void wDecMono(uint8_t *r, R5900Context *c, PS2Runtime *rt) { dec("adx_decode_mono", kDecMono, r, c, rt); }

        void report()
        {
            static bool done = false; // from dumpProbes or atexit (PS2X_EXIT_AT_VB leaves with std::exit), once
            if (done)
                return;
            done = true;
            if (g_curScene != ~0u)
            {
                g_sceneVb[g_curScene] += vb() - g_sceneSince;
                g_sceneSince = vb();
            }
            std::fprintf(stderr, "[iopprobe] === per scene (vblanks attributed from the scene seen at each call) ===\n");
            for (const auto &[s, n] : g_sceneVb)
                std::fprintf(stderr, "[iopprobe] scene %u: %llu vblanks\n", s, (unsigned long long)n);
            std::fprintf(stderr, "[iopprobe] scene kind a b: calls per_vb bytes_out bytes_in nowait min max ra host_us\n");
            for (const auto &[k, st] : g_stats)
            {
                const auto &[s, kind, a, b] = k;
                const uint64_t n = g_sceneVb.count(s) ? g_sceneVb[s] : 0u;
                std::fprintf(stderr, "[iopprobe] %u %s 0x%x 0x%x: %llu %.3f %llu %llu %llu 0x%x 0x%x 0x%x %.0f\n", s, kind.c_str(), a, b,
                             (unsigned long long)st.calls, n ? double(st.calls) / double(n) : 0.0, (unsigned long long)st.bytesOut,
                             (unsigned long long)st.bytesIn, (unsigned long long)st.nowait, st.minA == ~0u ? 0u : st.minA, st.maxA, st.ra, st.hostUs);
            }
        }

        struct Hook { uint32_t addr; Slot slot; PS2Runtime::RecompiledFunction fn; };
        const Hook k_hooks[] = {
            {0x001090C8u, kBind, wBind}, {0x001092A8u, kCall, wCall}, {0x00109580u, kReg, wReg},
            {0x00105720u, kDma, wDma}, {0x00105730u, kIDma, wIDma}, {0x0010E338u, kLoad, wLoad},
            {0x00112ED8u, kSdRemote, wSdRemote}, {0x0024FA00u, kSnd, wSnd},
            {0x00164EB0u, kAdxCreate, wAdxCreate}, {0x00168378u, kAdxStart, wAdxStart}, {0x00165968u, kAdxStop, wAdxStop},
            {0x00166770u, kAdxVol, wAdxVol}, {0x0015B028u, kDecSte, wDecSte}, {0x0015AA80u, kDecMono, wDecMono},
        };
    }

    void installIopProbe(PS2Runtime &runtime)
    {
        const char *env = std::getenv("PES6_IOP_PROBE");
        if (env == nullptr || *env == '\0' || *env == '0')
            return;
        if (const char *n = std::getenv("PES6_IOP_PROBE_LOG"))
            g_logFirst = (unsigned)std::strtoul(n, nullptr, 10);
        g_rt = &runtime;
        g_ram = runtime.memory().getRDRAM();
        for (const Hook &h : k_hooks)
        {
            if (!runtime.hasFunction(h.addr))
            {
                std::fprintf(stderr, "[iopprobe] 0x%x has no function, not wrapped\n", h.addr);
                continue;
            }
            g_orig[h.slot] = runtime.lookupFunction(h.addr);
            runtime.replaceFunction(h.addr, h.fn);
        }
        g_on = true;
        std::atexit(report);
        std::fprintf(stderr, "[iopprobe] on: %zu EE functions wrapped (docs/IOP_AUDIO.md)\n", sizeof(k_hooks) / sizeof(k_hooks[0]));
    }

    void dumpIopProbe() // from dumpProbes at the end of main (which leaves with _Exit, so atexit alone is not enough)
    {
        if (g_on)
            report();
    }
}
