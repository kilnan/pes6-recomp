// Native rendering layer, phase 1 (docs/NATIVE_PORT.md). Built only with -DPES6_NATIVE_LAYER=ON (recomp/CMakeLists.txt);
// needs the runtime hooks of include/runtime/ps2_native_hooks.h (recomp/patches/native-wip.patch).
//
// 1. Attribution (PES6_ATTRIB=<file>): every model part drawn through 0x1435B0 gets a start and an end tag in its own
//    VIF1 packet (a DMA CNT tag with qwc 0 whose first VIFcode is a NOP carrying a sequence number). The runtime calls
//    back for tagged NOPs, VU1 runs and GS primitives on the thread that executes them, so VU1 time, primitives and
//    pixels land on the part that produced them, also with PS2X_VU1_THREAD=1. Lines in the file:
//      P <seq> <vb> <model> <part> <type> <flags> <ra_draw> <ra_outer> <ra_part> <n20> <n28> <n36> <matrix> <tx ty tz>
//      B <vb> <ball x y z, render units>                                                              (EE, per vblank)
//      R <seq> <vu_ns> <mscal> <progmask> <prims> <gs_ns> <area_px>                                   (worker, when run)
//      O <vb> <vu_ns> <mscal> <progmask> <prims> <gs_ns> <area_px>                                     (untagged, per vblank)
//    tools/native_attrib.py turns it into the per-frame object map.
// 2. Native objects (PES6_NATIVE=ball): see pes6_native_ball.cpp.
#include "pes6_native.h"

#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"
#include "runtime/gs/gs_fast_renderer.h"
#include "runtime/gs/gs_types.h"
#include "runtime/ps2_memory.h"
#include "runtime/ps2_native_hooks.h"
#if __has_include("runtime/ps2_savestate.h") // pes6-recomp: save states (private runtime build only, NATIVE_PORT.md 2.21)
#include "runtime/ps2_savestate.h"
#define PES6_HAS_SAVESTATE 1
#endif

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <mutex>
#include <string>

namespace pes6::native
{
    DrawContext g_draw;
    uint32_t g_partA3 = 0;
    std::atomic<uint64_t> g_vblank{0};

    namespace
    {
        // ---------------------------------------------------------------- attribution
        FILE *g_attribFile = nullptr;
        std::mutex g_attribMutex;
        bool g_attribOn = false;      // tags are being inserted (inside the window)
        uint64_t g_attribStart = 0;   // vblank, 0 = armed by scene
        uint64_t g_attribEnd = 0;
        int g_attribScene = 8;
        uint64_t g_attribDelay = 600;
        uint64_t g_attribLen = 250;
    }
    // PES6_ATTRIB_DUMP=<file>: for parts drawn within 12 render units of the ball (first 40), the part record, its
    // data block, the draw matrix, the camera, the material block, and the GS primitives they produced.
    namespace
    {
        FILE *g_dumpFile = nullptr;
        std::mutex g_dumpMutex;
        std::atomic<uint32_t> g_dumpSeqs[64];
        std::atomic<int> g_dumpCount{0};
        thread_local bool t_dumping = false;
        void hexdump(const char *tag, const uint8_t *p, uint32_t n, uint32_t addr)
        {
            std::fprintf(g_dumpFile, "%s %x %u\n", tag, addr, n);
            for (uint32_t i = 0; i < n; i += 16)
            {
                std::fprintf(g_dumpFile, "  %08x:", addr + i);
                for (uint32_t k = 0; k < 16 && i + k < n; k += 4)
                {
                    uint32_t w;
                    std::memcpy(&w, p + i + k, 4);
                    std::fprintf(g_dumpFile, " %08x", w);
                }
                std::fprintf(g_dumpFile, "  |");
                for (uint32_t k = 0; k < 16 && i + k < n; k += 4)
                {
                    float f;
                    std::memcpy(&f, p + i + k, 4);
                    std::fprintf(g_dumpFile, " %g", f);
                }
                std::fprintf(g_dumpFile, "\n");
            }
        }
    }
    uint32_t g_seq = 0; // EE side, shared with the native objects (one sequence for all tags)
    bool g_attribActive = false;
    namespace
    {


        struct Acc
        {
            uint64_t vuNs = 0, gsNs = 0, area = 0;
            uint32_t mscal = 0, mask = 0, prims = 0;
            void clear() { *this = Acc{}; }
            bool empty() const { return mscal == 0 && prims == 0; }
        };
        // worker-side state (only touched by the thread that runs VIF1/VU1/GS)
        thread_local uint32_t t_cur = 0; // 0 = untagged
        thread_local Acc t_acc;
        thread_local uint64_t t_otherVb = ~0ull;
        thread_local Acc t_other;

        uint32_t progBit(uint32_t pc)
        {
            switch (pc)
            {
            case 0x10: return 1u << 0;
            case 0x60: return 1u << 1;
            case 0x70: return 1u << 2;
            case 0x90: return 1u << 3;
            case 0xD0: return 1u << 4;
            case 0xE0: return 1u << 5;
            case 0x130: return 1u << 6;
            case 0x140: return 1u << 7;
            case 0x150: return 1u << 8;
            case 0xFFFFFFFFu: return 1u << 10; // MSCNT
            default: return 1u << 9;
            }
        }

        void flushOther(uint64_t vb)
        {
            if (!t_other.empty() && g_attribFile)
            {
                std::lock_guard<std::mutex> lk(g_attribMutex);
                std::fprintf(g_attribFile, "O %llu %llu %u %x %u %llu %llu\n", (unsigned long long)t_otherVb,
                             (unsigned long long)t_other.vuNs, t_other.mscal, t_other.mask, t_other.prims,
                             (unsigned long long)t_other.gsNs, (unsigned long long)t_other.area);
            }
            t_other.clear();
            t_otherVb = vb;
        }

        Acc &acc()
        {
            if (t_cur != 0u)
                return t_acc;
            const uint64_t vb = g_vblank.load(std::memory_order_relaxed);
            if (vb != t_otherVb)
                flushOther(vb);
            return t_other;
        }

        void closeCurrent()
        {
            if (t_cur != 0u && g_attribFile)
            {
                std::lock_guard<std::mutex> lk(g_attribMutex);
                std::fprintf(g_attribFile, "R %u %llu %u %x %u %llu %llu\n", t_cur, (unsigned long long)t_acc.vuNs, t_acc.mscal,
                             t_acc.mask, t_acc.prims, (unsigned long long)t_acc.gsNs, (unsigned long long)t_acc.area);
            }
            t_cur = 0;
            t_acc.clear();
        }

        PS2Runtime *g_rt = nullptr;
        int g_vuDumps = 0;
        void dumpVu1(uint32_t seq, const char *what)
        {
            if (!g_rt || g_vuDumps >= 24)
                return;
            ++g_vuDumps;
            std::lock_guard<std::mutex> lk(g_dumpMutex);
            std::fprintf(g_dumpFile, "VU %u %s\n", seq, what);
            hexdump("vu1data", g_rt->memory().getVU1Data(), 16384, 0);
        }

#if PS2X_NATIVE_HOOKS_VERSION >= 2
        void onTaggedNop(uint32_t code, Ps2xNativeOut *out)
#else
        void onTaggedNop(uint32_t code, const uint8_t **gif, uint32_t *gifBytes)
#endif
        {
            const uint32_t num = (code >> 16) & 0xFFu;
            const uint32_t seq = ((num & 0x0Fu) << 16) | (code & 0xFFFFu);
            if ((num & 0xF0u) == kTagStart)
            {
                closeCurrent();
                t_cur = seq;
                t_dumping = false;
                if (g_dumpFile)
                    for (int i = 0; i < g_dumpCount.load(); ++i)
                        if (g_dumpSeqs[i].load() == seq)
                            t_dumping = true;
                if (t_dumping)
                    dumpVu1(seq, "vu1_start");
            }
            else if ((num & 0xF0u) == kTagEnd)
            {
                if (t_dumping && t_cur == seq)
                    dumpVu1(seq, "vu1_end");
                if (t_cur == seq)
                    closeCurrent();
            }
#if PS2X_NATIVE_HOOKS_VERSION >= 2
            dispatchTag(code, out); // native objects listen too
#else
            dispatchTag(code, gif, gifBytes);
#endif
        }

        void onVu1Run(uint32_t pc, uint64_t ns)
        {
            Acc &a = acc();
            a.vuNs += ns;
            ++a.mscal;
            a.mask |= progBit(pc);
        }

        void onGsPrim(const GSPrimitiveBatch &b, uint64_t ns)
        {
            Acc &a = acc();
            ++a.prims;
            a.gsNs += ns;
            const auto &v = b.vertices;
            double area = 0.0;
            if (b.vertexCount == 3)
                area = 0.5 * std::fabs((double)(v[1].x - v[0].x) * (v[2].y - v[0].y) - (double)(v[2].x - v[0].x) * (v[1].y - v[0].y));
            else if (b.vertexCount == 2 && b.state.prim.type == GS_PRIM_SPRITE)
                area = std::fabs((double)(v[1].x - v[0].x) * (v[1].y - v[0].y));
            a.area += (uint64_t)area;
            primObserver(b, t_cur);
            if (t_dumping)
            {
                std::lock_guard<std::mutex> lk(g_dumpMutex);
                const auto &c = b.state.context;
                std::fprintf(g_dumpFile, "G %u prim=%d iip=%d tme=%d fge=%d abe=%d fst=%d ctxt=%d tex0=%x/%u/%u/%u/%u/tcc%u/tfx%u cbp=%x tex1=%llx clamp=%llx alpha=%llx test=%llx zbuf=%x/%u/%d frame=%x/%u/%u ofs=%u,%u\n",
                             t_cur, (int)b.state.prim.type, b.state.prim.iip, b.state.prim.tme, b.state.prim.fge, b.state.prim.abe, b.state.prim.fst,
                             b.state.prim.ctxt, c.tex0.tbp0, c.tex0.tbw, c.tex0.psm, c.tex0.tw, c.tex0.th, c.tex0.tcc, c.tex0.tfx, c.tex0.cbp,
                             (unsigned long long)c.tex1, (unsigned long long)c.clamp, (unsigned long long)c.alpha, (unsigned long long)c.test,
                             c.zbuf.zbp, c.zbuf.psm, (int)c.zbuf.zmask, c.frame.fbp, c.frame.fbw, c.frame.psm, c.xyoffset.ofx, c.xyoffset.ofy);
                for (int i = 0; i < b.vertexCount; ++i)
                    std::fprintf(g_dumpFile, "  v %.4f %.4f z=%.1f rgba=%u,%u,%u,%u q=%g s=%g t=%g uv=%u,%u fog=%u\n", v[i].x, v[i].y, v[i].z, v[i].r, v[i].g,
                                 v[i].b, v[i].a, v[i].q, v[i].s, v[i].t, v[i].u, v[i].v, v[i].fog);
            }
        }

    }
    // writes one qword: DMA CNT tag, qwc 0, VIFcodes {NOP(tag), NOP}
    void putTag(uint8_t *rdram, uint32_t addr, uint32_t kind, uint32_t seq)
    {
            uint8_t *p = getMemPtr(rdram, addr);
            if (!p)
                return;
            const uint64_t dmatag = 0x10000000ull; // CNT, qwc 0
            const uint32_t nop = ((kind | ((seq >> 16) & 0x0Fu)) << 16) | (seq & 0xFFFFu);
            const uint32_t nop2 = 0;
            std::memcpy(p, &dmatag, 8);
            std::memcpy(p + 8, &nop, 4);
            std::memcpy(p + 12, &nop2, 4);
    }

    // ---------------------------------------------------------------- scene inventory (read only)
    // PES6_SCENE=<file>, PES6_SCENE_SCENE=<scene>+<delay> (default 8+600), PES6_SCENE_VBLANKS=<n> (default 250): what the
    // game draws in 3D per image, from its own state, next to what the native layer prepares (docs/NATIVE_PORT.md 2.17):
    //   F <vb> <w2v hash> <cam x y z> <v2s hash> <lights hash>                         camera and lights, once per vblank
    //   D <vb> <draw> <model> <ra_draw> <ra_outer> <matrix> <matrix hash> <tx ty tz>   one Pes6Model_Draw
    //   P <vb> <draw> <part> <type> <flags> <data> <qwc> <n20> <n28> <n36> <palette> <bone_off> <a3> <native> <model>
    //     <ra_outer> <ra_part>   (draw 0 = drawn outside Pes6Model_Draw, e.g. the players through 0x144470)
    //       data/qwc = the part's vertex data block (static model data), n28/n36 = bone list lengths, native = 1 when
    //       the native layer prepared the part
    namespace
    {
        FILE *g_sceneFile = nullptr;
        int g_sceneScene = 8;
        uint64_t g_sceneDelay = 600, g_sceneLen = 250, g_sceneStart = 0;
        bool g_sceneOn = false;
        uint32_t g_sceneDraw = 0;
        uint64_t g_sceneVb = ~0ull;
        uint64_t fnv(const uint8_t *p, size_t n)
        {
            uint64_t h = 1469598103934665603ull;
            for (size_t i = 0; i < n; ++i)
                h = (h ^ p[i]) * 1099511628211ull;
            return h;
        }
        void sceneVblank(uint8_t *rdram, uint64_t vb)
        {
            if (!g_sceneFile)
                return;
            if (g_sceneStart == 0)
            {
                uint32_t scene = 0;
                std::memcpy(&scene, rdram + 0x00510FD0u, 4);
                if ((int)scene == g_sceneScene)
                    g_sceneStart = vb + g_sceneDelay;
            }
            const bool on = g_sceneStart != 0 && vb >= g_sceneStart && vb < g_sceneStart + g_sceneLen;
            if (on != g_sceneOn)
            {
                g_sceneOn = on;
                std::fprintf(stderr, "[native:scene] %s at vb%llu\n", on ? "on" : "off", (unsigned long long)vb);
                std::fflush(g_sceneFile);
            }
            if (on && vb != g_sceneVb)
            {
                g_sceneVb = vb;
                g_sceneDraw = 0;
                float w2v[16];
                std::memcpy(w2v, rdram + 0x3FB230u, sizeof(w2v));
                std::fprintf(g_sceneFile, "F %llu %016llx %.3f %.3f %.3f %016llx %016llx\n", (unsigned long long)vb,
                             (unsigned long long)fnv(rdram + 0x3FB230u, 0x40), w2v[12], w2v[13], w2v[14],
                             (unsigned long long)fnv(rdram + 0x3FB1B0u, 0x40), (unsigned long long)fnv(rdram + 0x4FDFC0u, 0xC0));
            }
        }
    }


    // ---------------------------------------------------------------- census (diagnostic)
    // PES6_NATIVE_CENSUS=<n>: every n vblanks, per object kind and per decision of the native layer (CensusNote in
    // pes6_native.h), the parts, their strip positions, the geometry QWC of the part record (vertex block, morph, bones)
    // and the QWC of the DMA/VIF1 packet the game actually built for them, by content (vertex, morph, bone, lights,
    // material, uv matrix, DIRECT = texture/CLUT uploads, other VU control, DMA tags), plus the VU1 runs and host ns that still ran for them and for
    // everything outside 0x1435B0 ("other"). Every aligned part gets the attribution tags (32 bytes more in its packet).
    // Lines: [native:census] vb<a>-<b> <kind> <outcome>:<sub> ... (docs/PORT_STATUS.md §7).
    namespace
    {
        int g_censusEvery = 0;
        enum PktCat { PVertex, PMorph, PBone, PLights, PMaterial, PUv, PTex, PControl, PTags, PCount };
        const char *kPktName[PCount] = {"vtx", "morph", "bone", "lights", "mat", "uv", "tex", "ctrl", "tags"};
        const char *kCensusKind[] = {"none", "ball", "ballshadow", "shadow", "players", "stadium"};
        struct CBucket
        {
            uint64_t parts = 0, verts = 0, vq = 0, mq = 0, bq = 0, pkt[PCount] = {}, unparsed = 0, vuRuns = 0, vuNs = 0;
        };
        struct CPart
        {
            uint32_t key = 0, part = 0, verts = 0, vq = 0, mq = 0, bq = 0, dataAddr = 0, p0 = 0;
        };
        std::mutex g_censusMutex;
        std::map<uint32_t, CBucket> g_cb; // key = (kind + 1) << 16 | outcome << 8 | sub; 0xFFFFFFFF = VU1 outside the parts
        std::map<uint32_t, uint32_t> g_cSeqKey;   // tagged part -> key (EE inserts, worker reads at the start tag)
        std::map<uint32_t, CPart> g_cPending;     // suspended parts (PES6_NATIVE_NOPACKET), by seq
        uint64_t g_cWindow = ~0ull;
        thread_local uint32_t t_cKey = 0xFFFFFFFFu;
#if PS2X_NATIVE_HOOKS_VERSION >= 2
        void (*g_cPrevTagged)(uint32_t, Ps2xNativeOut *) = nullptr;
#endif
        void (*g_cPrevVu1Run)(uint32_t, uint64_t) = nullptr;

        void censusPrint(uint64_t w) // caller holds g_censusMutex
        {
            const uint64_t a = w * (uint64_t)g_censusEvery, b = a + (uint64_t)g_censusEvery;
            for (const auto &kv : g_cb)
            {
                const CBucket &c = kv.second;
                char head[64];
                if (kv.first == 0xFFFFFFFFu)
                    std::snprintf(head, sizeof(head), "other -");
                else
                    std::snprintf(head, sizeof(head), "%s %u:%u", kCensusKind[std::min<uint32_t>(kv.first >> 16, 5u)], (kv.first >> 8) & 0xFFu,
                                  kv.first & 0xFFu);
                std::fprintf(stderr, "[native:census] vb%llu-%llu %s parts %llu verts %llu rec_vq %llu rec_mq %llu rec_bq %llu |",
                             (unsigned long long)a, (unsigned long long)b, head, (unsigned long long)c.parts, (unsigned long long)c.verts,
                             (unsigned long long)c.vq, (unsigned long long)c.mq, (unsigned long long)c.bq);
                for (int i = 0; i < PCount; ++i)
                    std::fprintf(stderr, " %s %llu", kPktName[i], (unsigned long long)c.pkt[i]);
                std::fprintf(stderr, " unparsed %llu | vu1 runs %llu ns %llu\n", (unsigned long long)c.unparsed, (unsigned long long)c.vuRuns,
                             (unsigned long long)c.vuNs);
            }
            g_cb.clear();
        }

        void censusWindow(uint64_t vb)
        {
            const uint64_t w = vb / (uint64_t)g_censusEvery;
            std::lock_guard<std::mutex> lk(g_censusMutex);
            if (w == g_cWindow)
                return;
            if (g_cWindow != ~0ull)
                censusPrint(g_cWindow);
            g_cWindow = w;
        }

        CPart censusStart(uint8_t *rdram, uint32_t part)
        {
            CPart cp;
            cp.part = part;
            std::memcpy(&cp.p0, rdram + 0x003E97F8u, 4); // the ring chain pointer: moved by the scratchpad flush at 0x143B64
            if (const uint8_t *pp = getMemPtr(rdram, part))
            {
                uint32_t pw[10];
                std::memcpy(pw, pp, sizeof(pw));
                cp.vq = pw[3];
                cp.dataAddr = part + pw[2];
                cp.bq = 4u * (pw[7] + pw[9]);
                for (uint32_t i = 0; i < pw[5] && i < 256; ++i)
                {
                    uint16_t q;
                    std::memcpy(&q, pp + pw[6] + 6u * i + 4u, 2);
                    cp.mq += q;
                }
                cp.verts = censusVerts(rdram, part);
            }
            return cp;
        }

        uint32_t censusKey()
        {
            const CensusNote &n = t_census;
            return (uint32_t)(n.kind + 1) << 16 | (uint32_t)(n.outcome & 0xFF) << 8 | (uint32_t)(n.sub & 0xFF);
        }

        // the part's packet is [begin, end) of the scratchpad; when 0x1435B0 flushed the scratchpad into the ring (end back
        // at 0x70000000), its end is found from the ring pointer the flush moved: *(old 0x3E97F8) = ring start s1,
        // *0x3E97F8 = ((s1 + size) | 0x20000000) + 4
        void censusEnd(uint8_t *rdram, const CPart &cp, uint32_t begin, uint32_t end, bool directPart = false)
        {
            uint64_t pkt[PCount] = {};
            bool ok = true;
            uint32_t limit = end;
            if (!(directPart && end == begin) && !(end > begin && end - begin < 0x4000u))
            {
                uint32_t now = 0, s1 = 0;
                std::memcpy(&now, rdram + 0x003E97F8u, 4);
                const uint8_t *p0 = now != cp.p0 ? getMemPtr(rdram, cp.p0) : nullptr;
                if (p0)
                    std::memcpy(&s1, p0, 4);
                const uint32_t size = ((now - 4u) & 0x01FFFFFFu) - (s1 & 0x01FFFFFFu);
                limit = p0 && size < 0x4000u ? 0x70000000u + size : 0u;
                ok = limit > begin;
            }
            const uint32_t dataPhys = cp.dataAddr & 0x01FFFFFFu;
            for (uint32_t a = begin, guard = 0; ok && a < limit; ++guard)
            {
                const uint8_t *p = getMemPtr(rdram, a);
                if (!p || guard > 1024)
                {
                    ok = false;
                    break;
                }
                uint64_t tag;
                uint32_t vif0, vif1;
                std::memcpy(&tag, p, 8);
                std::memcpy(&vif0, p + 8, 4);
                std::memcpy(&vif1, p + 12, 4);
                const uint32_t id = (uint32_t)(tag >> 28) & 7u, qwc = (uint32_t)tag & 0xFFFFu, addr = (uint32_t)(tag >> 32);
                const uint32_t cmd = (vif1 >> 24) & 0x7Fu, num = (vif1 >> 16) & 0xFFu;
                const bool v4 = (cmd & 0x6Fu) == 0x6Cu; // UNPACK V4-32 (masked or not)
                const bool direct = ((vif1 >> 25) & 0x3Fu) == 0x28u || ((vif0 >> 25) & 0x3Fu) == 0x28u; // DIRECT/DIRECTHL
                pkt[PTags] += 1;
                if (direct && (id == 1u || id == 3u || id == 4u))
                {
                    pkt[PTex] += qwc;
                    a += id == 1u ? 16u + 16u * qwc : 16u;
                }
                else if (id == 1u)
                {
                    const int cat = !v4 ? PControl : (num == 9 || num == 5) && qwc >= num ? PMaterial : num == 4 && qwc == 4 ? PUv
                                    : num == 3 ? PLights : PControl;
                    pkt[cat] += qwc;
                    a += 16u + 16u * qwc;
                }
                else if (id == 3u || id == 4u)
                {
                    const int cat = (addr & 0x01FFFFFFu) == dataPhys && qwc ? PVertex : cmd == 0x7Cu ? PMorph : v4 && num == 4 && qwc == 4 ? PBone
                                    : v4 && num == 13 ? PLights : (addr & 0x01FFFFFFu) == dataPhys ? PVertex : PControl;
                    pkt[cat] += qwc;
                    a += 16u;
                }
                else
                    ok = false;
                if (ok && a > limit)
                    ok = false;
            }
            std::lock_guard<std::mutex> lk(g_censusMutex);
            CBucket &c = g_cb[cp.key];
            ++c.parts;
            c.verts += cp.verts;
            c.vq += cp.vq;
            c.mq += cp.mq;
            c.bq += cp.bq;
            if (ok)
                for (int i = 0; i < PCount; ++i)
                    c.pkt[i] += pkt[i];
            else
                ++c.unparsed;
        }

#if PS2X_NATIVE_HOOKS_VERSION >= 2
        void censusTagged(uint32_t code, Ps2xNativeOut *out)
        {
            const uint32_t seq = tagSeq(code);
            {
                std::lock_guard<std::mutex> lk(g_censusMutex);
                auto it = g_cSeqKey.find(seq);
                if (tagKind(code) == kTagStart)
                    t_cKey = it != g_cSeqKey.end() ? it->second : 0xFFFFFFFFu;
                else if (tagKind(code) == kTagEnd)
                {
                    t_cKey = 0xFFFFFFFFu;
                    if (it != g_cSeqKey.end())
                        g_cSeqKey.erase(it);
                }
            }
            if (g_cPrevTagged)
                g_cPrevTagged(code, out);
        }
#endif

        void censusVu1Run(uint32_t pc, uint64_t ns)
        {
            {
                std::lock_guard<std::mutex> lk(g_censusMutex);
                CBucket &c = g_cb[t_cKey];
                ++c.vuRuns;
                c.vuNs += ns;
            }
            if (g_cPrevVu1Run)
                g_cPrevVu1Run(pc, ns);
        }
    }

    // ---------------------------------------------------------------- guest hooks
    namespace
    {
        PS2Runtime::RecompiledFunction s_modelDraw, s_drawSkinned, s_drawWrap, s_draw28B0, s_draw3410, s_part;

        void updateWindow(uint8_t *rdram, uint64_t vb)
        {
            if (!g_attribFile)
                return;
            if (g_attribStart == 0)
            {
                uint32_t scene = 0;
                std::memcpy(&scene, rdram + 0x00510FD0u, 4);
                if ((int)scene == g_attribScene)
                {
                    g_attribStart = vb + g_attribDelay;
                    g_attribEnd = g_attribStart + g_attribLen;
                    std::fprintf(stderr, "[native:attrib] scene %d at vb%llu: window vb%llu..%llu\n", g_attribScene,
                                 (unsigned long long)vb, (unsigned long long)g_attribStart, (unsigned long long)g_attribEnd);
                }
            }
            const bool on = g_attribStart != 0 && vb >= g_attribStart && vb < g_attribEnd;
            if (on != g_attribOn)
            {
                g_attribOn = on;
                std::fprintf(stderr, "[native:attrib] %s at vb%llu (seq %u)\n", on ? "on" : "off", (unsigned long long)vb, g_seq);
                if (!on)
                {
                    std::lock_guard<std::mutex> lk(g_attribMutex);
                    std::fflush(g_attribFile);
                }
            }
        }

        void scenePart(uint8_t *rdram, uint32_t model, uint32_t part, uint32_t raPart, bool native)
        {
            const uint8_t *pp = getMemPtr(rdram, part);
            uint32_t pw[12] = {};
            if (pp)
                std::memcpy(pw, pp, sizeof(pw));
            uint32_t pal = 0, off = 0;
            std::memcpy(&pal, rdram + 0x003E97FCu, 4);
            std::memcpy(&off, rdram + 0x003E981Cu, 4);
            // outside Pes6Model_Draw (depth 0: the players' 0x144470 path) the part has no draw: draw 0, its own caller
            const uint32_t drawIdx = g_draw.depth ? g_sceneDraw : 0u;
            const uint32_t raOuter = g_draw.depth ? g_draw.raOuter : g_draw.raOuterPending;
            std::fprintf(g_sceneFile, "P %llu %u %x %u %u %x %u %u %u %u %x %u %x %d %x %x %x\n", (unsigned long long)g_sceneVb, drawIdx, part,
                         pp ? pp[0x40] : 0u, pp ? pp[0x41] : 0u, part + pw[2], pw[3], pw[5], pw[7], pw[9], pal, off, g_partA3, native ? 1 : 0,
                         model, raOuter, raPart);
        }

        // Pes6Model_Draw(model, a1, matrix, a3, a4, a5) 0x142ED0
        void hookModelDraw(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            const uint64_t vb = rt->eeScheduler().currentVSyncTick();
            const uint64_t prevVb = g_vblank.exchange(vb, std::memory_order_relaxed);
            updateWindow(rdram, vb);
            if (g_attribOn && vb != prevVb)
            {
                // the ball in render units (docs/MEMORY_MAP.md §3: render = (-x, y, z) / 5) and the camera world->view
                uint32_t ball = 0;
                std::memcpy(&ball, rdram + 0x003E7574u, 4);
                float bp[3] = {0, 0, 0};
                if (ball >= 0x00100000u && ball < 0x01FF0000u)
                    std::memcpy(bp, rdram + ball + 0x10u, sizeof(bp));
                std::lock_guard<std::mutex> lk(g_attribMutex);
                std::fprintf(g_attribFile, "B %llu %.2f %.2f %.2f\n", (unsigned long long)vb, -bp[0] / 5.f, bp[1] / 5.f, bp[2] / 5.f);
            }
            const DrawContext saved = g_draw;
            g_draw.raDraw = GPR_U32(ctx, 31);
            g_draw.model = GPR_U32(ctx, 4);
            g_draw.matrix = GPR_U32(ctx, 6);
            g_draw.depth = saved.depth + 1;
            if (saved.depth == 0)
                g_draw.raOuter = saved.raOuterPending ? saved.raOuterPending : g_draw.raDraw;
            sceneVblank(rdram, vb);
            if (g_sceneOn)
            {
                ++g_sceneDraw;
                float m[16] = {};
                const uint8_t *mp = g_draw.matrix ? getMemPtr(rdram, g_draw.matrix) : nullptr;
                if (mp)
                    std::memcpy(m, mp, sizeof(m));
                std::fprintf(g_sceneFile, "D %llu %u %x %x %x %x %016llx %.3f %.3f %.3f\n", (unsigned long long)vb, g_sceneDraw, g_draw.model,
                             g_draw.raDraw, g_draw.raOuter, g_draw.matrix, (unsigned long long)(mp ? fnv(mp, 0x40) : 0ull), m[12], m[13], m[14]);
            }
            if (modelDrawHook(rdram, ctx, rt))
            {
                g_draw = saved;
                return;
            }
            s_modelDraw(rdram, ctx, rt);
            g_draw = saved;
        }

        template <PS2Runtime::RecompiledFunction *Orig>
        void hookOuter(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            const uint32_t prev = g_draw.raOuterPending;
            if (g_draw.depth == 0 && prev == 0)
                g_draw.raOuterPending = GPR_U32(ctx, 31);
            (*Orig)(rdram, ctx, rt);
            g_draw.raOuterPending = prev;
        }

        // PES6_NATIVE_NOPACKET: on by default when the native layer transforms on the GPU (PES6_NATIVE_SKIN with
        // PES6_NATIVE_GPU, the user's configuration); =0 keeps the full packets, =1 forces it on. First called after
        // installObjects (installNative), so the GPU-transform state is known.
        bool noPacketOn()
        {
            static const bool on = [] {
                const char *v = std::getenv("PES6_NATIVE_NOPACKET");
                if (v && *v)
                    return v[0] == '1';
                return gpuTransformOn();
            }();
            return on;
        }
        uint64_t g_noPacketParts = 0, g_noPacketQwc = 0;
        void noPacketReport()
        {
            std::fprintf(stderr, "[native] PES6_NATIVE_NOPACKET: %llu completed parts, %llu geometry payload QWC removed\n",
                         (unsigned long long)g_noPacketParts, (unsigned long long)g_noPacketQwc);
        }

        class NoPacketGeometry
        {
        public:
            explicit NoPacketGeometry(uint8_t *record) : record_(record)
            {
                for (unsigned i = 0; i < 4; ++i)
                {
                    std::memcpy(&saved_[i], record_ + offsets_[i], 4);
                    std::memset(record_ + offsets_[i], 0, 4);
                }
            }

            ~NoPacketGeometry()
            {
                for (unsigned i = 0; i < 4; ++i)
                    std::memcpy(record_ + offsets_[i], &saved_[i], 4);
            }

            NoPacketGeometry(const NoPacketGeometry &) = delete;
            NoPacketGeometry &operator=(const NoPacketGeometry &) = delete;

        private:
            static constexpr uint32_t offsets_[] = {12u, 20u, 28u, 36u}; // vertex QWC, morph count, bone counts
            uint8_t *record_;
            uint32_t saved_[4];
        };

        // The three callers of 0x1435B0. The return PC and guest stack pointer identify a suspended part.
        constexpr uint32_t kPartReturns[] = {0x14351Cu, 0x14473Cu, 0x14476Cu};
        struct PendingPart
        {
            uint32_t seq, begin, removedQwc;
        };
        std::map<std::pair<uint32_t, uint32_t>, PendingPart> g_pendingParts;
        PS2Runtime::RecompiledFunction s_partReturns[3];

#include "pes6_native_draw.inl"
#include "pes6_native_exact.inl"
#include "pes6_native_cache.inl"

        struct ExactTemplate
        {
            uint32_t address;
            uint64_t id;
        };
        std::map<uint32_t, ExactTemplate> g_exactTemplates;

        void finishPart(uint8_t *rdram, R5900Context *ctx, uint32_t seq, uint32_t begin, bool native)
        {
            const uint32_t end = GPR_U32(ctx, 2);
            if (native)
            {
                if (g_drawMode == DrawMode::Exact && g_exactTemplates.count(seq))
                {
                    const auto entry = g_exactTemplates.extract(seq);
                    const auto &t = entry.mapped();
                    objectFinishDirect(seq, getMemPtr(rdram, t.address), t.id, {});
                    ++g_drawStats.completed;
                }
                else
                    objectFinish(seq, rdram, begin, end);
            }
            putTag(rdram, end, kTagEnd, seq);
            SET_GPR_U32(ctx, 2, end + 16u);
        }

        void countNoPacket(uint32_t qwc)
        {
            g_noPacketParts += qwc != 0;
            g_noPacketQwc += qwc;
        }

        template <unsigned Caller>
        void resumePartCaller(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            if (g_drawMode != DrawMode::Off)
            {
                const ReturnSite site{kPartReturns[Caller], GPR_U32(ctx, 29)};
                if (g_directParts.count(site))
                {
                    ++g_drawStats.resumed;
                    if (!runDirectPart(rdram, ctx, rt, site))
                        return;
                }
            }
            auto pending = g_pendingParts.find({kPartReturns[Caller], GPR_U32(ctx, 29)});
            if (pending != g_pendingParts.end())
            {
                if (g_drawMode == DrawMode::Exact)
                    ++g_drawStats.resumed;
                const PendingPart part = pending->second;
                g_pendingParts.erase(pending);
                if (g_censusEvery)
                {
                    std::unique_lock<std::mutex> lk(g_censusMutex);
                    auto cp = g_cPending.find(part.seq);
                    if (cp != g_cPending.end())
                    {
                        const CPart c = cp->second;
                        g_cPending.erase(cp);
                        lk.unlock();
                        censusEnd(rdram, c, part.begin, GPR_U32(ctx, 2));
                    }
                }
                finishPart(rdram, ctx, part.seq, part.begin, true);
                countNoPacket(part.removedQwc);
            }
            s_partReturns[Caller](rdram, ctx, rt);
        }

        // 0x1435B0(model, part, cursor, a3) -> new cursor: one model part into the scratchpad packet
        void hookPart(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            const uint32_t model = GPR_U32(ctx, 4), part = GPR_U32(ctx, 5), cursor = GPR_U32(ctx, 6), ra = GPR_U32(ctx, 31);
            const uint32_t sp = GPR_U32(ctx, 29);
            g_partA3 = GPR_U32(ctx, 7);
            if (g_sceneFile)
                sceneVblank(rdram, rt->eeScheduler().currentVSyncTick());
            const bool attrib = g_attribOn && (cursor & 15u) == 0u;
            CPart cpart;
            if (g_censusEvery)
            {
                censusWindow(rt->eeScheduler().currentVSyncTick());
                cpart = censusStart(rdram, part);
                t_census = CensusNote{};
                t_census.outcome = 8; // misaligned cursor: no decision
            }
            bool native = (cursor & 15u) == 0u && objectWants(rdram, model, part);
            if (!attrib && !native && !(g_censusEvery && (cursor & 15u) == 0u))
            {
                if (g_sceneOn)
                    scenePart(rdram, model, part, ra, false);
                s_part(rdram, ctx, rt);
                if (g_censusEvery && ctx->pc == ra && GPR_U32(ctx, 29) == sp)
                {
                    cpart.key = censusKey();
                    censusEnd(rdram, cpart, cursor, GPR_U32(ctx, 2));
                }
                return;
            }
            uint32_t seq = (++g_seq) & 0xFFFFFu;
            if (seq == 0)
                seq = (++g_seq) & 0xFFFFFu;
            const uint8_t *pp = getMemPtr(rdram, part);
            uint32_t pw[12] = {};
            if (pp)
                std::memcpy(pw, pp, sizeof(pw));
            const uint8_t type = pp ? pp[0x40] : 0, flags = pp ? pp[0x41] : 0;
            float t[3] = {0, 0, 0};
            if (const uint8_t *mp = g_draw.matrix ? getMemPtr(rdram, g_draw.matrix) : nullptr)
                std::memcpy(t, mp + 0x30, sizeof(t));
            if (attrib)
            {
                std::lock_guard<std::mutex> lk(g_attribMutex);
                std::fprintf(g_attribFile, "P %u %llu %x %x %u %u %x %x %x %u %u %u %x %.2f %.2f %.2f\n", seq,
                             (unsigned long long)g_vblank.load(std::memory_order_relaxed), model, part, type, flags, g_draw.raDraw,
                             g_draw.depth ? g_draw.raOuter : g_draw.raOuterPending, ra, pw[5], pw[7], pw[9], g_draw.matrix, t[0], t[1], t[2]);
            }
            if (attrib && g_dumpFile && g_dumpCount.load() < 40)
            {
                uint32_t ball = 0;
                std::memcpy(&ball, rdram + 0x003E7574u, 4);
                float bp[3] = {0, 0, 0};
                if (ball >= 0x00100000u && ball < 0x01FF0000u)
                    std::memcpy(bp, rdram + ball + 0x10u, sizeof(bp));
                const float d = std::sqrt((t[0] + bp[0] / 5.f) * (t[0] + bp[0] / 5.f) + (t[1] - bp[1] / 5.f) * (t[1] - bp[1] / 5.f) +
                                          (t[2] - bp[2] / 5.f) * (t[2] - bp[2] / 5.f));
                static const uint32_t onlyRa = std::getenv("PES6_ATTRIB_DUMP_RA") ? (uint32_t)std::strtoul(std::getenv("PES6_ATTRIB_DUMP_RA"), nullptr, 16) : 0u;
                static const bool anyDist = std::getenv("PES6_ATTRIB_DUMP_ANY") != nullptr;
                if ((d < 12.f || anyDist) && pp && (onlyRa == 0u || onlyRa == g_draw.raDraw))
                {
                    std::lock_guard<std::mutex> lk(g_dumpMutex);
                    g_dumpSeqs[g_dumpCount.load()].store(seq);
                    ++g_dumpCount;
                    std::fprintf(g_dumpFile, "PART seq=%u vb=%llu model=%x part=%x raDraw=%x raOuter=%x matrix=%x ball=%g,%g,%g\n", seq,
                                 (unsigned long long)g_vblank.load(), model, part, g_draw.raDraw, g_draw.raOuter, g_draw.matrix, -bp[0] / 5.f, bp[1] / 5.f, bp[2] / 5.f);
                    hexdump("partrec", pp, 0x80, part);
                    if (const uint8_t *mp = getMemPtr(rdram, g_draw.matrix))
                        hexdump("matrix", mp, 0x40, g_draw.matrix);
                    if (const uint8_t *mp = getMemPtr(rdram, model))
                        hexdump("model", mp, 0x60, model);
                    hexdump("cam_w2v", rdram + 0x3FB230, 0x40, 0x3FB230);
                    hexdump("cam_v2s", rdram + 0x3FB1B0, 0x40, 0x3FB1B0);
                    hexdump("cam_w2s", rdram + 0x3FB2B0, 0x40, 0x3FB2B0);
                    hexdump("lights", rdram + 0x4FDFC0, 0xC0, 0x4FDFC0);
                    uint32_t lb = 0;
                    std::memcpy(&lb, rdram + 0x3E97FCu, 4);
                    if (const uint8_t *lp = getMemPtr(rdram, lb))
                        hexdump("modelblk", lp, 0x140, lb);
                    const uint32_t dataOff = pw[2], qwc = pw[3];
                    if (qwc < 4096)
                        hexdump("data", pp + dataOff, qwc * 16, part + dataOff);
                    uint32_t lists[3][2] = {{pw[6], pw[5]}, {pw[8], pw[7]}, {pw[10], pw[9]}};
                    for (auto &l : lists)
                        if (l[1] && l[1] < 512)
                            hexdump("list", pp + l[0], l[1] * 8, part + l[0]);
                    std::fflush(g_dumpFile);
                }
            }
            putTag(rdram, cursor, kTagStart, seq);
            if (native)
                native = objectPrepare(seq, rdram, model, part);
            if (g_censusEvery)
            {
                cpart.key = censusKey();
                std::lock_guard<std::mutex> lk(g_censusMutex);
                g_cSeqKey[seq] = cpart.key;
            }
            if (g_sceneOn)
                scenePart(rdram, model, part, ra, native);
            SET_GPR_U32(ctx, 6, cursor + 16u);
            const uint32_t begin = cursor + 16u;
            const bool knownCaller = ra == kPartReturns[0] || ra == kPartReturns[1] || ra == kPartReturns[2];
            uint8_t *record = native && noPacketOn() && !g_nativeVerify && knownCaller ? getMemPtr(rdram, part) : nullptr;
            if (record && g_drawMode != DrawMode::Off)
            {
                DirectPart d{};
                d.seq = seq;
                d.begin = d.end = begin;
                d.census = cpart;
                const ReturnSite site{ra, sp};
                if (!planDirectPart(d, rdram, ctx, part, g_partA3))
                    ++g_drawStats.rejected;
                else if (g_drawMode == DrawMode::Exact)
                    g_exactTemplates.emplace(seq, ExactTemplate{d.material, (uint64_t(d.palette) << 32) | d.texture});
                else if (g_directParts.emplace(site, d).second)
                {
                    runDirectPart(rdram, ctx, rt, site);
                    return;
                }
                else
                    ++g_drawStats.rejected;
            }
            uint32_t removedQwc = 0;
            if (record)
            {
                removedQwc = pw[3] + 4u * (pw[7] + pw[9]);
                for (uint32_t i = 0; i < pw[5]; ++i)
                {
                    uint16_t morphQwc;
                    std::memcpy(&morphQwc, record + pw[6] + 6u * i + 4u, sizeof(morphQwc));
                    removedQwc += morphQwc;
                }
                auto suspend = [&] {
                    if (ctx->pc == 0x1440E0u && GPR_U32(ctx, 31) == 0x143638u)
                    {
                        // The first checkpoint can leave the vertex QWC in a1 before the REF helper runs.
                        // The record is restored, so restore that argument as well and use the full geometry.
                        SET_GPR_S32(ctx, 5, static_cast<int32_t>(pw[3]));
                        removedQwc = 0;
                    }
                    // Later checkpoints leave a shortened packet. Keep its native entry until the guest
                    // returns to the caller, where we can finish the material and write the end tag.
                    g_pendingParts.insert_or_assign({ra, sp}, PendingPart{seq, begin, removedQwc});
                    if (g_censusEvery)
                    {
                        std::lock_guard<std::mutex> lk(g_censusMutex);
                        g_cPending[seq] = cpart;
                    }
                };
                try
                {
                    // 0x1435B0 emits a zero-QWC vertex REF and skips the morph and bone REFs.
                    // Restore the record before the dispatcher resumes the guest, including on unwind.
                    NoPacketGeometry masked(record);
                    if (g_drawMode == DrawMode::Exact && g_exactTemplates.count(seq))
                        exactPart(rdram, ctx, rt);
                    else
                        s_part(rdram, ctx, rt);
                }
                catch (const EeDispatcherTransfer &)
                {
                    suspend();
                    throw;
                }
                if (ctx->pc != ra || GPR_U32(ctx, 29) != sp)
                {
                    suspend();
                    return;
                }
            }
            else
            {
                s_part(rdram, ctx, rt);
                if (ctx->pc != ra || GPR_U32(ctx, 29) != sp)
                {
                    if (native)
                        objectAbort(seq);
                    return; // unwound (should not happen): no end tag
                }
            }
            if (g_censusEvery)
                censusEnd(rdram, cpart, begin, GPR_U32(ctx, 2));
            finishPart(rdram, ctx, seq, begin, native);
            countNoPacket(removedQwc);
        }
    }

    void installNative(PS2Runtime &runtime)
    {
#ifdef PES6_HAS_SAVESTATE
        {
            // the tag sequence goes into the guest's VIF stream (RAM), so it goes back with the machine; the draw
            // context of the model hooks is empty at the save point but kept anyway
            struct NativeState
            {
                uint32_t seq;
                DrawContext draw;
                uint32_t partA3;
            };
            ps2RegisterSaveStateExtra(
                "pes6_native", 1u, []() -> std::shared_ptr<void> { return std::make_shared<NativeState>(NativeState{g_seq, g_draw, g_partA3}); },
                [](const std::shared_ptr<void> &p) -> bool
                {
                    const auto &st = *static_cast<const NativeState *>(p.get());
                    g_seq = st.seq;
                    g_draw = st.draw;
                    g_partA3 = st.partA3;
                    return true;
                });
        }
#endif
        if (const char *f = std::getenv("PES6_ATTRIB"))
        {
            g_attribFile = std::fopen(f, "w");
            if (const char *s = std::getenv("PES6_ATTRIB_SCENE")) // <scene>+<delay>
            {
                g_attribScene = std::atoi(s);
                if (const char *plus = std::strchr(s, '+'))
                    g_attribDelay = std::strtoull(plus + 1, nullptr, 10);
            }
            if (const char *n = std::getenv("PES6_ATTRIB_VBLANKS"))
                g_attribLen = std::strtoull(n, nullptr, 10);
            g_ps2xNativeHooks.vif1TaggedNop = &onTaggedNop;
            g_attribActive = true;
            g_rt = &runtime;
            if (const char *df = std::getenv("PES6_ATTRIB_DUMP"))
                g_dumpFile = std::fopen(df, "w");
            g_ps2xNativeHooks.vu1Run = &onVu1Run;
            g_ps2xNativeHooks.gsPrim = &onGsPrim;
            std::cerr << "[native] attribution to " << f << " (scene " << g_attribScene << " + " << g_attribDelay << ", "
                      << g_attribLen << " vblanks)" << std::endl;
        }
        if (const char *f = std::getenv("PES6_SCENE"))
        {
            g_sceneFile = std::fopen(f, "w");
            if (const char *s = std::getenv("PES6_SCENE_SCENE"))
            {
                g_sceneScene = std::atoi(s);
                if (const char *plus = std::strchr(s, '+'))
                    g_sceneDelay = std::strtoull(plus + 1, nullptr, 10);
            }
            if (const char *n = std::getenv("PES6_SCENE_VBLANKS"))
                g_sceneLen = std::strtoull(n, nullptr, 10);
            std::cerr << "[native] scene inventory to " << f << std::endl;
        }
        const bool objects = installObjects(runtime);
        if (const char *c = std::getenv("PES6_NATIVE_CENSUS"); c && std::atoi(c) > 0 && objects)
        {
            g_censusEvery = std::atoi(c);
            g_censusOn = true;
            std::atexit([] {
                std::lock_guard<std::mutex> lk(g_censusMutex);
                if (g_cWindow != ~0ull)
                    censusPrint(g_cWindow);
            });
            std::fprintf(stderr, "[native] PES6_NATIVE_CENSUS: every %d vblanks\n", g_censusEvery);
        }
        if (!g_attribFile && !objects)
            return;
        if (objects)
        {
            if (!g_ps2xNativeHooks.vif1TaggedNop)
                g_ps2xNativeHooks.vif1TaggedNop = &dispatchTag;
            g_ps2xNativeHooks.vu1Skip = &vu1SkipHook;
            if (g_nativeVerify && !g_ps2xNativeHooks.gsPrim)
                g_ps2xNativeHooks.gsPrim = [](const GSPrimitiveBatch &b, uint64_t) { primObserver(b, 0); };
        }
        if (g_censusEvery)
        {
#if PS2X_NATIVE_HOOKS_VERSION >= 2
            g_cPrevTagged = g_ps2xNativeHooks.vif1TaggedNop;
            g_ps2xNativeHooks.vif1TaggedNop = &censusTagged;
#endif
            g_cPrevVu1Run = g_ps2xNativeHooks.vu1Run;
            g_ps2xNativeHooks.vu1Run = &censusVu1Run;
        }
        s_modelDraw = runtime.lookupFunction(0x00142ED0u);
        s_drawSkinned = runtime.lookupFunction(0x00142E10u);
        s_drawWrap = runtime.lookupFunction(0x00142EC0u);
        s_draw28B0 = runtime.lookupFunction(0x001428B0u);
        s_draw3410 = runtime.lookupFunction(0x00143410u);
        s_part = runtime.lookupFunction(0x001435B0u);
        runtime.replaceFunction(0x00142ED0u, hookModelDraw);
        runtime.replaceFunction(0x00142E10u, hookOuter<&s_drawSkinned>);
        runtime.replaceFunction(0x00142EC0u, hookOuter<&s_drawWrap>);
        runtime.replaceFunction(0x001428B0u, hookOuter<&s_draw28B0>);
        runtime.replaceFunction(0x00143410u, hookOuter<&s_draw3410>);
        runtime.replaceFunction(0x001435B0u, hookPart);
        if (noPacketOn())
        {
            std::atexit(noPacketReport);
            if (!g_nativeVerify)
            {
                const char *v = std::getenv("PES6_NATIVE_DRAW");
                if (!v && objects && gpuTransformOn() && pes6NativeGraphicsDefaults())
                    v = "exact";
                if (v)
                {
                    if (std::strcmp(v, "1") == 0)
                        g_drawMode = DrawMode::Material;
                    else if (std::strcmp(v, "textures") == 0)
                        g_drawMode = DrawMode::Textures;
                    else if (std::strcmp(v, "exact") == 0)
                    {
                        g_drawMode = DrawMode::Exact;
                        s_material = runtime.lookupFunction(0x143EA0);
                        runtime.replaceFunction(0x143EA0, exactMaterial);
                        if (const char *lru = std::getenv("PES6_TEX_LRU"); lru && std::strcmp(lru, "1") == 0)
                            textureCache::install(runtime);
                        std::atexit([] {
                            std::fprintf(stderr, "[native:exact] %llu materials, %llu special tails, %zu templates pending\n",
                                         g_exactMaterials, g_exactTails, g_exactTemplates.size());
                        });
                    }
                    if (g_drawMode != DrawMode::Off)
                        std::atexit(reportDirectParts);
                }
                for (unsigned i = 0; i < 3; ++i)
                    s_partReturns[i] = runtime.lookupFunction(kPartReturns[i]);
                runtime.replaceFunction(kPartReturns[0], resumePartCaller<0>);
                runtime.replaceFunction(kPartReturns[1], resumePartCaller<1>);
                runtime.replaceFunction(kPartReturns[2], resumePartCaller<2>);
            }
        }
        std::cerr << "[native] hooks on 0x142ED0/0x142E10/0x142EC0/0x1428B0/0x143410/0x1435B0" << std::endl;
    }

    void finishNative()
    {
        if (g_dumpFile)
            std::fflush(g_dumpFile);
        finishObjects();
        if (g_attribFile)
        {
            std::lock_guard<std::mutex> lk(g_attribMutex);
            std::fflush(g_attribFile);
        }
    }
}
