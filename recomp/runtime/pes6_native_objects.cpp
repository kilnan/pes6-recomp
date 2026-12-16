// Native objects (docs/NATIVE_PORT.md).
//
// PES6_NATIVE=<objects>[,verify][,log]   objects: ball, ballshadow, shadows (= every model's shadow), all
//
// A model part is drawn by 0x1435B0 as one VIF1 packet: data block UNPACKs (header, vertex records, strip indices), the
// bone matrices of the part (lists at part +0x1C/+0x20/+0x2C and +0x24/+0x28/+0x30, from the palettes *(0x3E97FC)
// and *(0x3E97FC + 4)), a material block, and MSCALs. The host rebuilds the same VU1 memory image from the game data
// and runs the same arithmetic as the microprograms (float, round toward zero, no fused multiply-add):
//
//   header      0x10  (rigid; palette entries are local->view)    entries: (_, format, first, end) + bone address
//               0x150 (palette active = shadow views; entries are bone, times the view at VU 492 uploaded per view)
//   vertices    format 0 = routine 0x578: positions ITOF4, normals ITOF12 through the entry matrix
//   per part    lit (type 3): program 0x70 (lighting, light block *(0x3E9808)+0x400 + part +0x60/+0x70/+0x48/+0x4C)
//               shadow: routine 0x358 (alpha from the bone's height, VU 1007), colour VU 1006
//   kernel      0xD0 (lit: STQ, RGBAQ, XYZF2)  /  0x130 (shadow: RGBAQ, XYZF2); projection, guard band -> ADC, fog
//
// The game still builds the part's packet; between the two tags of pes6_native.cpp the runtime skips the VU1 runs and
// at the end tag sends the host GIF packet (material A+D registers copied from the packet, then the strip) as PATH2.
// Anything unexpected -> the part stays emulated. verify: the VU1 runs, its primitives are compared vertex by vertex.
#include "pes6_native.h"

#include "ps2_runtime_macros.h"
#include "runtime/gs/gs_types.h"
#include "runtime/ps2_memory.h"
#include "runtime/ps2_native_hooks.h"
#include "runtime/gs/gs_fast_renderer.h"

#include <algorithm>
#include <map>
#include <string>
#include <array>
#include <memory>
#include <cfenv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <string>
#include <unordered_map>
#include <array>
#include <vector>

namespace pes6::native
{
    bool g_nativeVerify = false;
    bool g_censusOn = false;
    thread_local CensusNote t_census;

    namespace
    {
        enum Kind : int
        {
            KBall = 0,
            KBallShadow = 1,
            KShadow = 2,
            KLit = 3,    // players, referees and every other lit model of type 2/3 (not the ball)
            KStatic = 4, // unlit parts (type 6 and others): pitch, stadium, crowd
            KCount
        };
        const char *kKindName[KCount] = {"ball", "ballshadow", "shadow", "players", "stadium"};
        bool g_on[KCount] = {};
        bool g_skin[KCount] = {}; // PES6_NATIVE_SKIN (2.18)
        bool g_skinAny = false, g_skinMorph = false, g_skinClip = false, g_skinDbg = false, g_interp = false;
        // PES6_NATIVE_ZCLIP (default on with the GPU transform; PORT_STATUS.md §7.5 step 1, §7.9): the stadium parts the
        // host path cannot do (a vertex behind the eye, a clip in the first block) on the GPU with the clipper's z planes
        // in the shader; the ball's parts of another type than 3. =0: as before (those parts stay on the VU1)
        bool g_zclip = false;
        uint64_t g_zclipParts = 0, g_zclipBallType[8] = {};
        thread_local int t_skinWhyLast = -1; // buildSkin's last refusal (EE thread)
        uint64_t g_interpMatched = 0, g_interpReordered = 0, g_interpInst = 0;
        constexpr size_t kSkinConstBytesHost = 448;
        std::map<std::string, uint64_t> g_skinDbgMap;
        uint64_t g_skinParts = 0, g_skinWhy[8] = {};
        bool g_log = false;
        FILE *g_swapFile = nullptr; // PES6_NATIVE_SWAP=<file> (verify): pairs VU1 / host triangles for native_trace_swap.py
        uint64_t g_swapFrom = 0;    // PES6_NATIVE_SWAP_FROM=<vblank>
        constexpr uint32_t kBallDrawRa = 0x0017BCECu;
        uint32_t g_ballModel = 0;   // learnt from the ball's own draw (the shadows use the same model)
        uint32_t g_shadowView = 0;  // RAM address of the view matrix last sent to VU 492 (hook on 0x1440E0)
        PS2Runtime::RecompiledFunction s_refTag = nullptr;
        PS2Runtime *g_runtime = nullptr;
        // a DMA source address: main RAM, scratchpad, or VU0 data memory (0x11004000, 4 KiB)
        const uint8_t *dmaSource(uint8_t *rdram, uint32_t addr)
        {
            if (addr >= 0x11004000u && addr < 0x11005000u && g_runtime)
                return g_runtime->memory().getVU0Data() + (addr - 0x11004000u);
            return getMemPtr(rdram, addr);
        }

        struct V4
        {
            float x, y, z, w;
            float &operator[](int i) { return (&x)[i]; }
            float operator[](int i) const { return (&x)[i]; }
        };
        inline V4 ld4(const uint8_t *p)
        {
            V4 v;
            std::memcpy(&v, p, 16);
            return v;
        }
        // subnormal -> +0 (zeros, normals, inf and NaN unchanged), as std::fpclassify(f) == FP_SUBNORMAL but on the bits:
        // (__builtin_fpclassify was ~26% of objectPrepare)
        inline float ftz(float f)
        {
            // in the FP registers (no move to an integer register): |f| < FLT_MIN and f != 0 is exactly "subnormal"
            // (false for zeros, normals, infinities and NaN)
            return (std::fabs(f) < 1.17549435e-38f && f != 0.0f) ? 0.0f : f;
        }
        inline float fmul(float a, float b) { return ftz(a * b); }
        inline float fadd(float a, float b) { return ftz(a + b); }
        // MADD/MADDA/MSUB: the runtime's VU1 (ps2_vu1_fast.h) fuses them (std::fmaf / vfmaq), in the VU rounding mode
        inline float fmadd(float acc, float a, float b) { return ftz(std::fmaf(a, b, acc)); }
        inline float fmsub(float acc, float a, float b) { return ftz(std::fmaf(-a, b, acc)); }

        // ---------------------------------------------------------------- host image of the part's VU buffer
        struct Image
        {
            uint32_t q[1024][4] = {};
            bool written[1024] = {};
            std::vector<uint16_t> touched; // reset only what the last part wrote (the image lives per thread)
            const V4 &f(uint32_t a) const { return *reinterpret_cast<const V4 *>(q[a & 1023]); }
            uint32_t i(uint32_t a, int c) const { return q[a & 1023][c]; }
            void mark(uint32_t a)
            {
                if (!written[a])
                {
                    written[a] = true;
                    touched.push_back((uint16_t)a);
                }
            }
            void reset()
            {
                for (uint16_t a : touched)
                {
                    std::memset(q[a], 0, 16);
                    written[a] = false;
                }
                touched.clear();
            }
        };

        // VIF UNPACK interpreter for a part's data block (addresses relative to TOPS: the game's offsets assume that, and
        // STMOD 1 adds ROW = TOPS on the console). Supports the formats and modes these blocks use; false otherwise.
        bool unpackBlock(const uint8_t *d, uint32_t size, Image &img)
        {
            uint32_t pos = 0, cl = 1, wl = 1, mask = 0;
            while (pos + 4 <= size)
            {
                uint32_t cmd;
                std::memcpy(&cmd, d + pos, 4);
                pos += 4;
                const uint32_t op = (cmd >> 24) & 0x7Fu, num = (cmd >> 16) & 0xFFu, imm = cmd & 0xFFFFu;
                if (op == 0x00 || op == 0x05)
                    continue;
                if (op == 0x01)
                {
                    cl = imm & 0xFFu;
                    wl = (imm >> 8) & 0xFFu;
                    continue;
                }
                if (op == 0x20)
                {
                    if (pos + 4 > size)
                        return false;
                    std::memcpy(&mask, d + pos, 4);
                    pos += 4;
                    continue;
                }
                if ((op & 0x60u) != 0x60u)
                    return false;
                const uint32_t vn = (op >> 2) & 3u, vl = op & 3u, n = num ? num : 256u;
                if (vl == 3u || wl == 0 || cl < wl)
                    return false;
                const bool usn = ((imm >> 14) & 1u) != 0u, msk = ((op >> 4) & 1u) != 0u;
                const uint32_t bits = vl == 0 ? 32u : vl == 1 ? 16u : 8u, comps = vn + 1u;
                const uint32_t bytes = (comps * bits * n + 31u) / 32u * 4u;
                if (pos + bytes > size)
                    return false;
                uint32_t addr = imm & 0x3FFu;
                const uint8_t *src = d + pos;
                for (uint32_t k = 0; k < n; ++k)
                {
                    const uint32_t a = (addr + (k / wl) * cl + (k % wl)) & 1023u;
                    // V1 (S-xx) writes its value to all four lanes; V2/V3 write their own lanes only
                    const uint32_t lanes = comps == 1 ? 4u : comps;
                    for (uint32_t c = 0; c < lanes; ++c)
                    {
                        uint32_t v = 0;
                        const uint32_t e = k * comps + (comps == 1 ? 0u : c);
                        if (bits == 32)
                            std::memcpy(&v, src + e * 4, 4);
                        else if (bits == 16)
                        {
                            uint16_t h;
                            std::memcpy(&h, src + e * 2, 2);
                            v = usn ? h : (uint32_t)(int32_t)(int16_t)h;
                        }
                        else
                        {
                            const uint8_t b = src[e];
                            v = usn ? b : (uint32_t)(int32_t)(int8_t)b;
                        }
                        if (msk)
                        {
                            // STMASK, first row: 0 = data, 3 = protect; ROW/COL fills are not used by these blocks
                            const uint32_t m = (mask >> (2u * c)) & 3u;
                            if (m == 3u)
                                continue;
                            if (m != 0u)
                                return false;
                        }
                        img.q[a][c] = v;
                    }
                    img.mark(a);
                }
                pos += bytes;
            }
            return true;
        }

        // unpackBlock with a cache: a part's data block is static model data, so its unpacked qwords are kept per block
        // address together with a copy of the block's bytes. A hit needs every byte to compare equal (any write to the
        // block since then is a miss and replaces the entry); the image then gets the same qwords, in the same order.
        struct UnpackCacheEnt
        {
            std::vector<uint8_t> raw;
            std::vector<uint16_t> addrs;
            std::vector<std::array<uint32_t, 4>> vals;
            uint64_t gen = 0;                                // unique per (re)unpack: the mesh key for the GPU (2.18)
            std::shared_ptr<std::vector<uint8_t>> image;     // the whole unpacked image (1024 qwords), made on demand
        };
        // the mesh of the part unpacked last on this thread (PES6_NATIVE_SKIN): key and static image
        thread_local uint64_t t_meshGen = 0;
        thread_local std::shared_ptr<std::vector<uint8_t>> t_meshImage;
        bool unpackCached(const uint8_t *d, uint32_t size, Image &img)
        {
            static uint64_t s_gen = 0;
            t_meshGen = 0;
            t_meshImage.reset();
            static const bool on = !(std::getenv("PES6_NATIVE_UNPACK_CACHE") && std::strcmp(std::getenv("PES6_NATIVE_UNPACK_CACHE"), "0") == 0);
            if (!on)
                return unpackBlock(d, size, img);
            thread_local std::unordered_map<const uint8_t *, UnpackCacheEnt> cache;
            auto it = cache.find(d);
            if (it != cache.end() && it->second.raw.size() == size && std::memcmp(it->second.raw.data(), d, size) == 0)
            {
                UnpackCacheEnt &e = it->second;
                for (size_t i = 0; i < e.addrs.size(); ++i)
                {
                    std::memcpy(img.q[e.addrs[i]], e.vals[i].data(), 16);
                    img.mark(e.addrs[i]);
                }
                if (g_skinAny)
                {
                    if (!e.image)
                    {
                        e.image = std::make_shared<std::vector<uint8_t>>(1024u * 16u);
                        std::memcpy(e.image->data(), img.q, 1024u * 16u); // the image is exactly the unpack here
                    }
                    t_meshGen = e.gen;
                    t_meshImage = e.image;
                }
                return true;
            }
            // the image is empty here (reset before every part): what the block writes is exactly the touched qwords
            if (!img.touched.empty())
                return unpackBlock(d, size, img);
            if (!unpackBlock(d, size, img))
                return false;
            if (cache.size() > 8192u)
                cache.clear();
            UnpackCacheEnt &e = cache[d];
            e.gen = ++s_gen;
            e.image.reset();
            if (g_skinAny)
            {
                e.image = std::make_shared<std::vector<uint8_t>>(1024u * 16u);
                std::memcpy(e.image->data(), img.q, 1024u * 16u);
                t_meshGen = e.gen;
                t_meshImage = e.image;
            }
            e.raw.assign(d, d + size);
            e.addrs.assign(img.touched.begin(), img.touched.end());
            e.vals.resize(e.addrs.size());
            for (size_t i = 0; i < e.addrs.size(); ++i)
                std::memcpy(e.vals[i].data(), img.q[e.addrs[i]], 16);
            return true;
        }

        // ---------------------------------------------------------------- per-part prepared packet
#if PS2X_NATIVE_HOOKS_VERSION >= 2
        using OutVertex = Ps2xNativeVertex; // ps2_native_hooks.h: s t q, r g b a, x16 y16 z16 f16, adc
#else
        struct OutVertex
        {
            float s, t, q;
            int32_t r, g, b, a;
            int32_t x16, y16, z16, f16;
            bool adc;
        };
#endif
        struct Entry
        {
            int kind = 0;
            bool stq = true;      // lit (STQ RGBAQ XYZF2) or shadow (RGBAQ XYZF2)
            uint32_t matQ = 0;    // material qwords (A+D tag + registers)
            bool material = false;
            uint64_t textureId = 0;
            uint32_t uploadBytes = 0;
            int kernel = 0, type = 0;
            std::vector<std::pair<uint32_t, std::vector<uint8_t>>> morphSrc; // (RAM address, bytes used) for the check
            std::vector<OutVertex> verts;
            std::vector<std::pair<uint32_t, uint32_t>> segs; // GIF packets (start, count); empty = one packet
            std::vector<uint32_t> clipKs; // diagnostics: index position of every clipped triangle
            std::vector<uint8_t> gif; // built at the end tag
            bool skin = false;                    // PES6_NATIVE_SKIN: the GPU transforms the part (2.18)
            std::shared_ptr<std::vector<uint8_t>> skinImage; // the mesh's static image (resident on the GPU by meshKey)
            uint64_t skinMesh = 0;
            std::vector<uint8_t> skinConsts;
            std::vector<uint32_t> skinOverlay; // the bone qwords of this part (the image's dynamic ranges)
            uint32_t skinCount = 0;
        };
        std::mutex g_mutex;
        std::unordered_map<uint32_t, Entry> g_entries;
        // buffers handed back by dispatchTag (worker thread) for the next parts (game thread), under g_mutex: no
        // allocation per part for the vertices and the GIF packet
        std::vector<std::vector<OutVertex>> g_vertPool;
        std::vector<std::vector<uint8_t>> g_gifPool;
        template <class T> void recycleLocked(std::vector<std::vector<T>> &pool, std::vector<T> &&v)
        {
            if (v.capacity() != 0 && pool.size() < 64u)
            {
                v.clear();
                pool.push_back(std::move(v));
            }
        }
        template <class T> std::vector<T> takeLocked(std::vector<std::vector<T>> &pool)
        {
            if (pool.empty())
                return {};
            std::vector<T> v = std::move(pool.back());
            pool.pop_back();
            return v;
        }
        std::unordered_map<uint32_t, std::vector<uint8_t>> g_materials;

        struct Counters
        {
            uint64_t wanted = 0, built = 0, layoutFail = 0, programFail = 0, rangeFail = 0, noMaterial = 0, emitted = 0,
                     skippedRuns = 0, unexpectedPc = 0;
            uint64_t vZeroAreaOnly = 0;
            uint64_t vParts = 0, vCountMismatch = 0, vVerts = 0, vXYexact = 0, vColExact = 0, vZexact = 0, vFogExact = 0,
                     vStqClose = 0;
            double vXYmax = 0, vZmax = 0, vColMax = 0, vStqRelMax = 0, vFogMax = 0;
        } g_c[KCount];
        uint64_t g_fmtFail[16] = {};
        uint64_t g_why[32] = {};
        uint64_t g_morphParts = 0, g_morphChanged = 0;
        thread_local std::vector<std::pair<uint32_t, std::vector<uint8_t>>> t_morphSrc;
        bool why(int r)
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            ++g_why[r & 31];
            if (g_censusOn)
                t_census.why = r;
            return false;
        }

        // ---------------------------------------------------------------- the microprograms on the host
        struct Mat
        {
            V4 r[4];
        };
        Mat loadMat(const uint8_t *p)
        {
            Mat m;
            for (int i = 0; i < 4; ++i)
                m.r[i] = ld4(p + 16 * i);
            return m;
        }

        struct Ctx
        {
            uint8_t *rdram;
            uint32_t part;
            const uint8_t *pp;
            Image &img;
            bool shadow;    // 0x150 + kernel 0x130
            int kernel = 0; // lit: 0 = 0xD0, 1 = 0xE0 (back-face cull), 2 = 0x140 (cull + clipper; parts that need the clipper fall back)
            int type = 3;   // part type: 2/3 lit (0x60/0x70), others unlit (colour = vertex colour)
        };

        // vertex record k (VU address) after the header programs: position (X, Y, Z, W), normal, colour, uv
        struct Rec
        {
            float P[4];
            float N[3];
            V4 col;  // lit
            int32_t alpha; // shadow
            int32_t u, v;  // uv (slot 3), after program 0x90 when it runs
            float vcol[4]; // vertex colour (formats 8..14), else 0
            bool done = false;
        };

        thread_local std::vector<uint16_t> g_doneList; // vertex records filled for the current part (EE thread)
        bool runHeader(Ctx &c, std::vector<Rec> &rec, const Mat *view)
        {
            const Image &im = c.img;
            const uint32_t entriesEnd = im.i(0, 2);
            if (!im.written[0] || entriesEnd < 4 || entriesEnd > 1023)
                return why(1);
            for (uint32_t e = 2; e < entriesEnd; e += 2)
            {
                const uint32_t fmt = im.i(e, 1), first = im.i(e, 2), end = im.i(e, 3);
                // formats: 0 = one bone (routine 0x578); with the palette active (0x150) 1/2/3 = 2/3/4 bones blended by
                // the weights in record slot 2 (routines 0x708/0x9C8/0xD80, bones at entry qword 1 .x/.y/.z/.w)
                // y (entry .y, even): 0/2/4/6 = 1/2/3/4 bones (0x578, 0x610/0x708, 0x888/0x9C8, 0xBF8/0xD80); 8/10/12/14 =
                // 1/2/3/1 bones + a vertex colour from the table at TOP + pos.w (0x1060, 0x1118, 0x1218; rigid path only)
                if ((fmt & 1u) || fmt > 14 || (view && fmt > 6) || first >= end || end > 1020 || ((end - first) & 3u))
                {
                    {
                        std::lock_guard<std::mutex> lk(g_mutex);
                        ++g_fmtFail[std::min<uint32_t>(fmt, 15)];
                    }
                    return why(2);
                }
                const bool vcolour = fmt >= 8;
                const uint32_t nb = fmt == 14 ? 1u : ((fmt & 6u) >> 1) + 1u;
                Mat Ms[4];
                Mat bone;
                for (uint32_t bi = 0; bi < nb; ++bi)
                {
                    const uint32_t boneAddr = im.i(e + 1, (int)bi);
                    if (boneAddr > 1020)
                        return why(3);
                    Mat b;
                    for (int r = 0; r < 4; ++r)
                        std::memcpy(&b.r[r], im.q[boneAddr + r], 16);
                    if (bi == 0)
                        bone = b;
                    Ms[bi] = b;
                    if (view)
                    {
                        // 0x2B8..0x320 / 0x748..: row r = view0*b.x + view1*b.y + view2*b.z (+ view3 for row 3)
                        for (int r = 0; r < 4; ++r)
                            for (int k = 0; k < 4; ++k)
                            {
                                float acc = fmadd(fmadd(fmul(view->r[0][k], b.r[r].x), view->r[1][k], b.r[r].y), view->r[2][k], b.r[r].z);
                                if (r == 3)
                                    acc = fmadd(acc, view->r[3][k], 1.0f);
                                Ms[bi].r[r][k] = acc;
                            }
                    }
                }
                // shadow alpha (routine 0x358, before the vertex routine): from the bone's y column and VU 1007
                V4 k1007{};
                if (c.shadow)
                {
                    const uint32_t tbl = *reinterpret_cast<const uint32_t *>(c.rdram + 0x003E97F4u) ? 0x00376480u : 0x00376490u;
                    k1007 = ld4(c.rdram + tbl);
                    if (tbl == 0x00376490u)
                        k1007.y = (float)(uint32_t)(c.rdram[0x004FDFB8u + 3]);
                }
                const V4 v20{fmul(bone.r[0].y, k1007.x), fmul(bone.r[1].y, k1007.x), fmul(bone.r[2].y, k1007.x), 0};
                const float w22 = fadd(fmul(bone.r[3].y, k1007.x), k1007.y);
                for (uint32_t a = first; a < end; a += 4)
                {
                    if (a >= rec.size())
                        return why(4);
                    Rec &o = rec[a]; // indexed by VU address (records start after the header entries)
                    const int32_t *pi = reinterpret_cast<const int32_t *>(im.q[a]);
                    const int32_t *ni = reinterpret_cast<const int32_t *>(im.q[a + 1]);
                    const float px = pi[0] / 16.0f, py = pi[1] / 16.0f, pz = pi[2] / 16.0f;
                    const float nx = ni[0] / 4096.0f, ny = ni[1] / 4096.0f, nz = ni[2] / 4096.0f;
                    float Pb[4][4], Nb[4][3];
                    for (uint32_t bi = 0; bi < nb; ++bi)
                    {
                        const Mat &M = Ms[bi];
                        for (int cc = 0; cc < 4; ++cc)
                            Pb[bi][cc] = fmadd(fmadd(fmadd(fmul(M.r[3][cc], 1.0f), M.r[2][cc], pz), M.r[1][cc], py), M.r[0][cc], px);
                        for (int cc = 0; cc < 3; ++cc)
                            Nb[bi][cc] = fmadd(fmadd(fmul(M.r[0][cc], nx), M.r[1][cc], ny), M.r[2][cc], nz);
                    }
                    if (nb == 1)
                    {
                        std::memcpy(o.P, Pb[0], sizeof(o.P));
                        std::memcpy(o.N, Nb[0], sizeof(o.N));
                    }
                    else
                    {
                        const int32_t *wi = reinterpret_cast<const int32_t *>(im.q[a + 2]);
                        float w[4];
                        for (int k = 0; k < 4; ++k)
                            w[k] = wi[k] / 4096.0f;
                        for (int cc = 0; cc < 4; ++cc)
                        {
                            float acc = fmul(Pb[0][cc], w[0]);
                            for (uint32_t bi = 1; bi < nb; ++bi)
                                acc = fmadd(acc, Pb[bi][cc], w[bi]);
                            o.P[cc] = acc;
                        }
                        for (int cc = 0; cc < 3; ++cc)
                        {
                            float acc = fmul(Nb[0][cc], w[0]);
                            for (uint32_t bi = 1; bi < nb; ++bi)
                                acc = fmadd(acc, Nb[bi][cc], w[bi]);
                            o.N[cc] = acc;
                        }
                    }
                    if (c.shadow)
                    {
                        float w = fadd(fadd(fadd(w22, fmul(v20.x, px)), fmul(v20.y, py)), fmul(v20.z, pz));
                        w = std::min(std::max(w, k1007.z), k1007.w);
                        o.alpha = (int32_t)w;
                    }
                    if (vcolour)
                    {
                        const uint32_t ca = im.q[a][3] & 1023u; // pos.w: offset of the colour (ITOF0)
                        for (int k = 0; k < 4; ++k)
                            o.vcol[k] = (float)(int32_t)im.q[ca][k];
                    }
                    else
                        o.vcol[0] = o.vcol[1] = o.vcol[2] = o.vcol[3] = 0.0f;
                    // unlit parts (no 0x60/0x70): the kernel reads the colour slot as it is
                    o.col = V4{o.vcol[0], o.vcol[1], o.vcol[2], o.vcol[3]};
                    o.u = (int32_t)im.q[a + 3][0];
                    o.v = (int32_t)im.q[a + 3][1];
                    if (!o.done)
                        g_doneList.push_back((uint16_t)a);
                    o.done = true;
                }
            }
            return true;
        }

        // type 3: program 0x70 (0x1630); type 2: program 0x60 (0x1510): same light block, no scaling by q15.x, the
        // (1 - scale) bias on all four lanes and a constant alpha q15.y
        void runLighting(const Ctx &c, std::vector<Rec> &rec, int type)
        {
            uint32_t lb = 0;
            std::memcpy(&lb, c.rdram + 0x003E9808u, 4);
            const uint8_t *lp = getMemPtr(c.rdram, lb + 0x400u);
            V4 blk[16];
            for (int i = 0; i < 13; ++i)
                blk[i] = ld4(lp + i * 16);
            blk[13] = ld4(c.pp + 0x60);
            blk[14] = ld4(c.pp + 0x70);
            std::memcpy(&blk[15].x, c.rdram + 0x003FBB60u, 4);
            std::memcpy(&blk[15].y, c.rdram + 0x004FDFC0u, 4);
            std::memcpy(&blk[15].z, c.pp + 0x48, 4);
            std::memcpy(&blk[15].w, c.pp + 0x4C, 4);
            V4 vf1 = blk[15];
            const V4 vf22 = blk[12];
            V4 L[3] = {blk[0], blk[1], blk[2]};
            V4 vf23, vf9 = blk[14];
            if (type == 3)
            {
                vf1.z = fmul(vf1.z, vf1.x);
                vf1.w = fmul(vf1.w, vf1.x);
                for (V4 &l : L)
                {
                    l.x = fmul(l.x, vf22.x);
                    l.y = fmul(l.y, vf22.y);
                    l.z = fmul(l.z, vf22.z);
                    l.w = fmul(l.w, vf1.z);
                }
                vf23 = V4{1.0f - vf22.x, 1.0f - vf22.y, 1.0f - vf22.z, 0.0f};
                vf9.w = vf1.w;
            }
            else
            {
                for (V4 &l : L)
                    for (int k = 0; k < 4; ++k)
                        l[k] = fmul(l[k], vf22[k]);
                vf23 = V4{ftz(1.0f - vf22.x), ftz(1.0f - vf22.y), ftz(1.0f - vf22.z), ftz(1.0f - vf22.w)};
            }
            vf9.x = fmul(vf9.x, blk[3].x);
            vf9.y = fmul(vf9.y, blk[3].y);
            vf9.z = fmul(vf9.z, blk[3].z);
            const V4 vf8 = blk[13];
            for (uint16_t ra : g_doneList)
            {
                Rec &o = rec[ra];
                float a[4], b[4];
                for (int k = 0; k < 4; ++k)
                {
                    const float d = fmadd(fmadd(fmul(L[0][k], o.N[0]), L[1][k], o.N[1]), L[2][k], o.N[2]);
                    a[k] = fadd(d, vf23[k]);
                    b[k] = ftz(d - vf23[k]);
                }
                const float p3[3] = {std::max(a[0], 0.0f), std::max(a[1], 0.0f), std::max(a[2], 0.0f)};
                const float n3[3] = {std::min(b[0], 0.0f), std::min(b[1], 0.0f), std::min(b[2], 0.0f)};
                for (int k = 0; k < 3; ++k)
                {
                    float c5 = fmadd(fmadd(fmul(blk[4][k], p3[0]), blk[5][k], p3[1]), blk[6][k], p3[2]);
                    c5 = fmsub(c5, blk[8][k], n3[0]);
                    c5 = fmsub(c5, blk[9][k], n3[1]);
                    c5 = fmsub(c5, blk[10][k], n3[2]);
                    o.col[k] = fmadd(fmadd(fmul(vf9[k], 1.0f), o.vcol[k], vf8[k]), c5, vf8[k]);
                }
                o.col.w = type == 3 ? fmadd(vf9.w, 1.0f, a[3]) : vf1.y; // 0x60: vf7.w = 0 + q15.y
            }
        }

        // kernels 0xD0 / 0x130 over the index list (header qword 1: z = start, w = end)
        // VU FTOI: truncation toward zero, saturating
        inline int32_t vuFtoi(float v)
        {
            if (!(v == v))
                return 0;
            if (v >= 2147483520.0f)
                return 0x7FFFFFFF;
            if (v <= -2147483648.0f)
                return (int32_t)0x80000000u;
            return (int32_t)v;
        }
        inline uint32_t clipFlags(const V4 &cv)
        {
            const float w = std::fabs(cv.w);
            return (cv.x > w ? 1u : 0u) | (cv.x < -w ? 2u : 0u) | (cv.y > w ? 4u : 0u) | (cv.y < -w ? 8u : 0u) | (cv.z > w ? 16u : 0u) |
                   (cv.z < -w ? 32u : 0u);
        }

        struct KConst
        {
            V4 k28, k29, k30, k31;
            float k2w;
        };

        // one vertex of the clipper's polygon (0x3160 layout: clip position, colour, uv, view position)
        struct PV
        {
            V4 q[4];
        };

        // 0x35A0: Sutherland-Hodgman over -z, +z, -x, +x, -y, +y in clip space; returns the polygon (no closing copy)
        bool clipPolygon(std::vector<PV> &poly)
        {
            static const struct
            {
                int comp;
                float s;
                uint32_t bit;
            } planes[6] = {{2, -1.0f, 32u}, {2, 1.0f, 16u}, {0, -1.0f, 2u}, {0, 1.0f, 1u}, {1, -1.0f, 8u}, {1, 1.0f, 4u}};
            for (const auto &pl : planes)
            {
                const size_t n = poly.size();
                std::vector<PV> out;
                for (size_t i = 0; i < n; ++i)
                {
                    const PV &A = poly[i], &B = poly[(i + 1) % n];
                    const bool aOut = (clipFlags(A.q[0]) & pl.bit) != 0, bOut = (clipFlags(B.q[0]) & pl.bit) != 0;
                    if (!aOut)
                        out.push_back(A);
                    if (aOut != bOut)
                    {
                        // 0x3858: d = |c - s*w| for both ends, t by Q = 1/(dA + dB); result = (B*dA + A*dB) * Q
                        const float da = std::fabs(ftz(A.q[0][pl.comp] - fmul(A.q[0].w, pl.s)));
                        const float db = std::fabs(ftz(B.q[0][pl.comp] - fmul(B.q[0].w, pl.s)));
                        const float Q = 1.0f / fadd(db, da);
                        PV r;
                        for (int k = 0; k < 4; ++k)
                            for (int l = 0; l < 4; ++l)
                                r.q[k][l] = fmul(fmadd(fmul(B.q[k][l], da), A.q[k][l], db), Q);
                        out.push_back(r);
                    }
                }
                if (out.empty())
                {
                    poly.clear();
                    return true;
                }
                poly.swap(out);
            }
            return true;
        }

        // kernels 0xD0 / 0xE0 / 0x140 / 0x130 over the index list (header qword 1: z = start, w = end). out = every
        // vertex the GS receives, in order; segs = GIF packets (start, count) when 0x140 kicked clipped polygons
        thread_local std::vector<uint32_t> t_clipKs;
        bool runKernel(const Ctx &c, const std::vector<Rec> &rec, std::vector<OutVertex> &out, std::vector<std::pair<uint32_t, uint32_t>> &segs)
        {
            t_clipKs.clear();
            const Image &im = c.img;
            const uint32_t is = im.i(1, 2), ie = im.i(1, 3);
            if (ie <= is || ie > 1024 || !im.written[is])
                return why(5);
            KConst K;
            K.k28 = ld4(c.rdram + 0x004FDFD0u);
            K.k29 = ld4(c.rdram + 0x004FDFE0u);
            // guard band (VU 1022/1023, uploaded per model by 0x144100 from the model block): +0x110/+0x120 normally,
            // +0xF0/+0x100 (the screen itself) when 0x4FDFBD (full clipping) is set
            uint32_t mblk = 0;
            std::memcpy(&mblk, c.rdram + 0x003E97FCu, 4);
            const uint8_t *mb = getMemPtr(c.rdram, mblk);
            if (!mb)
                return why(11);
            const bool clipAll = c.rdram[0x004FDFBDu] != 0;
            K.k30 = ld4(mb + (clipAll ? 0xF0 : 0x110));
            K.k31 = ld4(mb + (clipAll ? 0x100 : 0x120));
            K.k2w = fadd(K.k28.w, 1.0f);
            const V4 kclamp{128.0f, 128.0f, 128.0f, 255.0f};
            uint32_t col1006[3] = {c.rdram[0x004FDFB8u], c.rdram[0x004FDFB9u], c.rdram[0x004FDFBAu]};

            // the screen position and the GS vertex of a projected point (kernel and clipper output share it)
            auto project = [&](const float *P, float &x, float &y, OutVertex &o, float &Q) {
                Q = 1.0f / P[2];
                x = fmadd(K.k29.x, fmul(K.k28.x, P[0]), Q);
                y = fmadd(K.k29.y, fmul(K.k28.y, P[1]), Q);
                const float z = fmadd(K.k29.z, K.k28.z, Q);
                float f = fmadd(K.k29.w, K.k2w, Q);
                f = std::min(std::max(f, 0.0f), 255.0f);
                o.x16 = vuFtoi(x * 16.0f);
                o.y16 = vuFtoi(y * 16.0f);
                o.z16 = vuFtoi(z * 16.0f);
                o.f16 = vuFtoi(f * 16.0f);
            };
            auto crossCull = [](uint32_t k, float x, float y, float px1, float py1, float px2, float py2) {
                // sign of the 2D cross product of the last two screen edges; the edges swap on odd positions
                const float ax = ftz(x - px1), ay = ftz(y - py1), bx = ftz(px1 - px2), by = ftz(py1 - py2);
                float s1, t1, s2, t2;
                if ((k & 1u) == 0u)
                {
                    s1 = ax; t1 = by; s2 = bx; t2 = ay;
                }
                else
                {
                    s1 = bx; t1 = ay; s2 = ax; t2 = by;
                }
                const float acc = fmul(s1, t1);
                return (long double)acc - (long double)s2 * (long double)t2 < 0.0L;
            };

            // per-thread buffers (no allocation per part); mv and out swap their storage when nothing was clipped
            thread_local std::vector<OutVertex> mv;
            thread_local std::vector<V4> clipPos; // per main vertex: vf31 + vf30 * P
            mv.clear();
            clipPos.clear();
            struct ClipReq
            {
                uint32_t k;
                uint32_t a[3];
            };
            thread_local std::vector<ClipReq> reqs;
            reqs.clear();
            uint32_t clipHist = 0;
            float px1 = 0, py1 = 0, px2 = 0, py2 = 0;
            uint32_t k = 0, prevA[2] = {0, 0};
            for (uint32_t q = is; q < ie; ++q)
                for (int lane = 0; lane < 4; ++lane)
                {
                    const uint32_t e = im.i(q, lane);
                    const uint32_t a = e & 0x3FFu;
                    if (a >= rec.size() || !rec[a].done)
                        return why(6);
                    const Rec &v = rec[a];
                    // W <= 0 (behind the eye): left to the VU1 (34 of 190.000 stadium parts differed in verify19 when
                    // allowed; the clipper then works on points behind the eye)
                    if (!(v.P[2] > 0.0f))
                        return why(7);
                    OutVertex o{};
                    float x, y, Q;
                    project(v.P, x, y, o, Q);
                    V4 cv;
                    for (int l = 0; l < 4; ++l)
                        cv[l] = fmadd(K.k31[l], K.k30[l], v.P[l]);
                    const uint32_t flags = clipFlags(cv);
                    clipHist = ((clipHist << 6) | flags) & 0x3FFFFu;
                    if (k < 2 && !(e & 0x8000u))
                        return why(8); // the clip window would look at the previous part
                    const bool cull = c.kernel != 0 && k >= 2 && crossCull(k, x, y, px1, py1, px2, py2);
                    if (c.kernel == 2 && !(e & 0x8000u) && (clipHist != 0u || cull))
                    {
                        // 0x2E40: trivially rejected (all three behind near, or all outside one x/y plane) or culled -> ADC
                        // only; anything else goes to the clipper (0x3160) as well
                        const auto allOut = [&](uint32_t bit) { return (clipHist & (bit | bit << 6 | bit << 12)) == (bit | bit << 6 | bit << 12); };
                        const bool reject = allOut(32u);
                        bool clip = false;
                        if (!reject && (clipHist & 0x20820u) != 0u)
                            clip = true;
                        else if (!reject && !cull && !(allOut(2u) || allOut(1u) || allOut(8u) || allOut(4u)))
                            clip = true;
                        // the four lane handlers (0x2EC8, 0x2F90, 0x3058, 0x3120) pass (k-2, k-1, k) on even positions and
                        // (k-1, k-2, k) on odd ones
                        if (clip)
                            reqs.push_back({k, {(k & 1u) ? prevA[1] : prevA[0], (k & 1u) ? prevA[0] : prevA[1], a}});
                    }
                    o.adc = (e & 0x8000u) != 0u || clipHist != 0u || cull;
                    px2 = px1;
                    py2 = py1;
                    px1 = x;
                    py1 = y;
                    prevA[0] = prevA[1];
                    prevA[1] = a;
                    ++k;
                    if (!c.shadow)
                    {
                        o.s = fmul(v.u / 4096.0f, Q);
                        o.t = fmul(v.v / 4096.0f, Q);
                        o.q = Q;
                        o.r = vuFtoi(std::min(std::max(v.col.x, 0.0f), kclamp.x));
                        o.g = vuFtoi(std::min(std::max(v.col.y, 0.0f), kclamp.y));
                        o.b = vuFtoi(std::min(std::max(v.col.z, 0.0f), kclamp.z));
                        o.a = vuFtoi(std::min(std::max(v.col.w, 0.0f), kclamp.w));
                    }
                    else
                    {
                        o.r = (int32_t)col1006[0];
                        o.g = (int32_t)col1006[1];
                        o.b = (int32_t)col1006[2];
                        o.a = v.alpha;
                    }
                    // a drawn vertex must be one the GS gets in range
                    if (!o.adc && (std::fabs(x) > 30000.0f || std::fabs(y) > 30000.0f || o.z16 < 0))
                        return why(9);
                    mv.push_back(o);
                    clipPos.push_back(cv);
                }
            out.clear();
            segs.clear();
            if (reqs.empty())
            {
                out.swap(mv);
                return true;
            }
            // 0x140 with clipped triangles: the kernel kicks 4 vertices per loop; a clipped triangle's polygon is kicked
            // at once, i.e. before the block of its last vertex, followed by the previous block's last two vertices with
            // ADC (they put the GS vertex queue back for the strip)
            size_t r = 0;
            for (uint32_t blk = 0; blk * 4 < mv.size(); ++blk)
            {
                for (; r < reqs.size() && reqs[r].k / 4 == blk; ++r)
                {
                    // in the first block the two "restore" vertices come from whatever the previous kernel run left in
                    // VU 503..508: left to the VU1 (allowing it gave count differences in verify20/21)
                    if (blk == 0)
                        return why(12);
                    // the triangle: three records (k-2, k-1, k), clip position, colour clamped, uv, view position
                    std::vector<PV> poly(3);
                    for (int t = 0; t < 3; ++t)
                    {
                        const Rec &v = rec[reqs[r].a[t]];
                        PV &pv = poly[t];
                        for (int l = 0; l < 4; ++l)
                            pv.q[0][l] = fmadd(K.k31[l], K.k30[l], v.P[l]);
                        for (int l = 0; l < 4; ++l)
                            pv.q[1][l] = std::min(std::max(v.col[l], 0.0f), kclamp[l]);
                        pv.q[2] = V4{v.u / 4096.0f, v.v / 4096.0f, pv.q[1].z, pv.q[1].w}; // LQ.xy over the colour
                        pv.q[3] = V4{v.P[0], v.P[1], v.P[2], v.P[3]};
                    }
                    // 0x3160: all three outside one plane (any of six) -> nothing
                    const uint32_t f0 = clipFlags(poly[0].q[0]), f1 = clipFlags(poly[1].q[0]), f2 = clipFlags(poly[2].q[0]);
                    if (f0 & f1 & f2)
                        continue;
                    clipPolygon(poly);
                    const uint32_t n = (uint32_t)poly.size();
                    t_clipKs.push_back(reqs[r].k * 16 + n);
                    // a polygon with two equal neighbours (a vertex exactly on a plane) did not match the VU1 in 14 of
                    // 157.000 parts (verify20): left to the VU1
                    for (uint32_t i = 0; i < n; ++i)
                        if (std::memcmp(&poly[i].q[0], &poly[(i + 1) % n].q[0], 16) == 0)
                            return why(13);
                    if (n < 3)
                        continue;
                    // 0x3948: zig-zag order V0, V1, Vn-1, V2, Vn-2, ...
                    std::vector<uint32_t> order;
                    order.push_back(0);
                    for (uint32_t lo = 1, hi = n - 1; order.size() < n;)
                    {
                        order.push_back(lo++);
                        if (order.size() < n)
                            order.push_back(hi--);
                    }
                    const uint32_t start = (uint32_t)out.size();
                    float qx1 = 0, qy1 = 0, qx2 = 0, qy2 = 0;
                    for (uint32_t j = 0; j < n; ++j)
                    {
                        const PV &pv = poly[order[j]];
                        OutVertex o{};
                        float x, y, Q;
                        float P[4] = {pv.q[3].x, pv.q[3].y, pv.q[3].z, pv.q[3].w};
                        if (P[2] == 0.0f)
                            return why(13);
                        project(P, x, y, o, Q);
                        const bool cull = j >= 2 && crossCull(j, x, y, qx1, qy1, qx2, qy2);
                        o.adc = j < 2 || cull;
                        qx2 = qx1;
                        qy2 = qy1;
                        qx1 = x;
                        qy1 = y;
                        o.s = fmul(pv.q[2].x, Q);
                        o.t = fmul(pv.q[2].y, Q);
                        o.q = Q;
                        V4 col = pv.q[1];
                        for (int l = 0; l < 4; ++l)
                            col[l] = std::min(std::max(fadd(col[l], 0.5f), 0.0f), kclamp[l]);
                        o.r = vuFtoi(col.x);
                        o.g = vuFtoi(col.y);
                        o.b = vuFtoi(col.z);
                        o.a = vuFtoi(col.w);
                        if (!o.adc && (std::fabs(x) > 30000.0f || std::fabs(y) > 30000.0f || o.z16 < 0))
                            return why(9);
                        out.push_back(o);
                    }
                    for (int t = 2; t >= 1; --t)
                    {
                        OutVertex o = blk ? mv[blk * 4 - t] : mv[0];
                        o.adc = true;
                        out.push_back(o);
                    }
                    segs.emplace_back(start, (uint32_t)out.size() - start);
                }
                const uint32_t start = (uint32_t)out.size();
                for (uint32_t i = blk * 4; i < blk * 4 + 4 && i < mv.size(); ++i)
                    out.push_back(mv[i]);
                segs.emplace_back(start, (uint32_t)out.size() - start);
            }
            return true;
        }

        void putQ(std::vector<uint8_t> &g, uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3)
        {
            const uint32_t w[4] = {w0, w1, w2, w3};
            const size_t o = g.size();
            g.resize(o + 16);
            std::memcpy(g.data() + o, w, 16);
        }
        uint32_t fbits(float f)
        {
            uint32_t u;
            std::memcpy(&u, &f, 4);
            return u;
        }

        // ---------------------------------------------------------------- worker side
        thread_local uint32_t t_skipSeq = 0, t_verifySeq = 0;
        thread_local std::vector<uint8_t> t_out;
        thread_local std::vector<OutVertex> t_outVerts;
        thread_local std::vector<GSVertex> t_vuVerts;
        thread_local std::vector<uint32_t> t_skippedPcs;

        void verifyCompare(const Entry &e)
        {
            std::vector<const OutVertex *> tri;
            for (size_t k = 2; k < e.verts.size(); ++k)
                if (!e.verts[k].adc)
                {
                    tri.push_back(&e.verts[k - 2]);
                    tri.push_back(&e.verts[k - 1]);
                    tri.push_back(&e.verts[k]);
                }
            std::lock_guard<std::mutex> lk(g_mutex);
            Counters &C = g_c[e.kind];
            ++C.vParts;
            if (!e.morphSrc.empty())
            {
                ++g_morphParts;
                for (const auto &m : e.morphSrc)
                    if (const uint8_t *now = getMemPtr(g_runtime->memory().getRDRAM(), m.first); now && std::memcmp(now, m.second.data(), m.second.size()) != 0)
                    {
                        ++g_morphChanged;
                        break;
                    }
            }
            // zero-area triangles draw no pixel: when the counts differ, compare without them on both sides (the
            // clipper can leave a degenerate sliver whose cull sign depends on the last bit)
            std::vector<GSVertex> vuKeep;
            const std::vector<GSVertex> *vu = &t_vuVerts;
            if (tri.size() != t_vuVerts.size())
            {
                std::vector<const OutVertex *> hk;
                for (size_t i = 0; i + 3 <= tri.size(); i += 3)
                {
                    const int64_t ax = tri[i + 1]->x16 - tri[i]->x16, ay = tri[i + 1]->y16 - tri[i]->y16;
                    const int64_t bx = tri[i + 2]->x16 - tri[i]->x16, by = tri[i + 2]->y16 - tri[i]->y16;
                    if (ax * by - ay * bx != 0)
                        hk.insert(hk.end(), {tri[i], tri[i + 1], tri[i + 2]});
                }
                for (size_t i = 0; i + 3 <= t_vuVerts.size(); i += 3)
                {
                    const GSVertex *g = &t_vuVerts[i];
                    const double ax = g[1].x - g[0].x, ay = g[1].y - g[0].y, bx = g[2].x - g[0].x, by = g[2].y - g[0].y;
                    if (ax * by - ay * bx != 0.0)
                        vuKeep.insert(vuKeep.end(), g, g + 3);
                }
                if (hk.size() == vuKeep.size())
                {
                    tri.swap(hk);
                    vu = &vuKeep;
                    ++C.vZeroAreaOnly;
                }
            }
            if (tri.size() != vu->size())
            {
                ++C.vCountMismatch;
                if (g_log && C.vCountMismatch <= 12)
                {
                    size_t i = 0;
                    while (i < tri.size() && i < t_vuVerts.size() && tri[i]->x16 / 16.0 == t_vuVerts[i].x && tri[i]->y16 / 16.0 == t_vuVerts[i].y)
                        ++i;
                    std::fprintf(stderr, "[native:%s] verify: kernel %d type %d: host %zu vertices, VU1 %zu, first difference at %zu", kKindName[e.kind],
                                 e.kernel, e.type, tri.size(), t_vuVerts.size(), i);
                    if (i < tri.size())
                        std::fprintf(stderr, " host (%.4f %.4f)", tri[i]->x16 / 16.0, tri[i]->y16 / 16.0);
                    if (i < t_vuVerts.size())
                        std::fprintf(stderr, " VU1 (%.4f %.4f)", t_vuVerts[i].x, t_vuVerts[i].y);
                    std::fprintf(stderr, "\n");
                    if (C.vCountMismatch <= 2)
                    {
                        std::fprintf(stderr, "  host stream:");
                        for (size_t j = 0; j < e.verts.size(); ++j)
                            std::fprintf(stderr, " %s(%.2f,%.2f)", e.verts[j].adc ? "-" : "+", e.verts[j].x16 / 16.0, e.verts[j].y16 / 16.0);
                        std::fprintf(stderr, "\n  clipped (k, k%%4, n):");
                        for (uint32_t ck : e.clipKs)
                            std::fprintf(stderr, " (%u,%u,%u)", ck / 16, (ck / 16) % 4, ck % 16);
                        std::fprintf(stderr, "\n  segs:");
                        for (const auto &sg : e.segs)
                            std::fprintf(stderr, " %u+%u", sg.first, sg.second);
                        std::fprintf(stderr, "\n  VU1 tris:");
                        for (size_t j = 0; j < t_vuVerts.size(); ++j)
                            std::fprintf(stderr, "%s(%.2f,%.2f)", j % 3 ? " " : " | ", t_vuVerts[j].x, t_vuVerts[j].y);
                        std::fprintf(stderr, "\n");
                    }
                }
                return;
            }
            if (g_swapFile && g_vblank.load(std::memory_order_relaxed) >= g_swapFrom)
            {
                for (size_t t0 = 0; t0 + 3 <= tri.size(); t0 += 3)
                    for (int pass = 0; pass < 2; ++pass)
                        for (size_t k = t0; k < t0 + 3; ++k)
                        {
                            const GSVertex &g = (*vu)[k];
                            const OutVertex &h = *tri[k];
                            struct __attribute__((packed)) R
                            {
                                float x, y;
                                double z;
                                uint8_t r, g, b, a;
                                float q, s, t;
                                uint8_t fog, pad[3];
                            } r{};
                            if (pass == 0)
                                r = R{g.x, g.y, g.z, g.r, g.g, g.b, g.a, g.q, g.s, g.t, g.fog, {0, 0, 0}};
                            else
                                r = R{(float)(uint16_t)h.x16 / 16.0f, (float)(uint16_t)h.y16 / 16.0f, (double)(float)((uint32_t)h.z16 >> 4 & 0xFFFFFFu),
                                      (uint8_t)h.r, (uint8_t)h.g, (uint8_t)h.b, (uint8_t)h.a,
                                      e.stq ? (h.q == 0.0f ? 1.0f : h.q) : g.q, e.stq ? h.s : g.s, e.stq ? h.t : g.t,
                                      (uint8_t)((h.f16 >> 4) & 0xFF), {0, 0, 0}};
                            std::fwrite(&r, sizeof(r), 1, g_swapFile);
                        }
                std::fflush(g_swapFile);
            }
            for (size_t i = 0; i < tri.size(); ++i)
            {
                const OutVertex &h = *tri[i];
                const GSVertex &g = (*vu)[i];
                ++C.vVerts;
                const double dxy = std::max(std::fabs(h.x16 / 16.0 - g.x), std::fabs(h.y16 / 16.0 - g.y));
                C.vXYmax = std::max(C.vXYmax, dxy);
                C.vXYexact += dxy == 0.0;
                const double dz = std::fabs((double)(h.z16 >> 4) - g.z);
                C.vZmax = std::max(C.vZmax, dz);
                C.vZexact += dz == 0.0;
                const int dc = std::max(std::max(std::abs(h.r - g.r), std::abs(h.g - g.g)), std::max(std::abs(h.b - g.b), std::abs(h.a - g.a)));
                C.vColMax = std::max(C.vColMax, (double)dc);
                C.vColExact += dc == 0;
                double rel = 0;
                if (e.stq)
                {
                    const double rs = std::fabs(h.s - g.s) / std::max(1e-12, (double)std::fabs(g.s)),
                                 rt = std::fabs(h.t - g.t) / std::max(1e-12, (double)std::fabs(g.t)),
                                 rq = std::fabs(h.q - g.q) / std::max(1e-12, (double)std::fabs(g.q));
                    rel = std::max(rs, std::max(rt, rq));
                }
                C.vStqRelMax = std::max(C.vStqRelMax, rel);
                C.vStqClose += rel < 1e-5;
                const double df = std::fabs((h.f16 >> 4) - (double)g.fog);
                C.vFogMax = std::max(C.vFogMax, df);
                C.vFogExact += df == 0.0;
            }
        }

        void printCounters(const char *when)
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            if (g_skinAny)
                for (const auto &kv : g_skinDbgMap)
                    std::fprintf(stderr, "[native] skin kind: %s: %llu\n", kv.first.c_str(), (unsigned long long)kv.second);
                if (g_interp)
                    std::fprintf(stderr, "[native] PES6_INTERP: %llu parts matched to their previous state; model draws %llu, %llu of them "
                                 "matched out of draw order\n", (unsigned long long)g_interpMatched, (unsigned long long)g_interpInst,
                                 (unsigned long long)g_interpReordered);
                std::fprintf(stderr, "[native] GPU transform: %llu parts; host path because: shadow/type %llu, kernel 0x140 %llu, morph %llu, "
                                     "format %llu, header %llu, strip start %llu, other %llu, behind the eye %llu\n",
                             (unsigned long long)g_skinParts, (unsigned long long)g_skinWhy[0], (unsigned long long)g_skinWhy[1],
                             (unsigned long long)g_skinWhy[2], (unsigned long long)g_skinWhy[3], (unsigned long long)g_skinWhy[4],
                             (unsigned long long)g_skinWhy[5], (unsigned long long)g_skinWhy[6], (unsigned long long)g_skinWhy[7]);
                if (g_zclip)
                    std::fprintf(stderr, "[native] PES6_NATIVE_ZCLIP: %llu stadium parts clipped on the GPU; ball parts of type 1/2/6: %llu/%llu/%llu\n",
                                 (unsigned long long)g_zclipParts, (unsigned long long)g_zclipBallType[1], (unsigned long long)g_zclipBallType[2],
                                 (unsigned long long)g_zclipBallType[6]);
            {
                std::string f;
                for (int k = 0; k < 16; ++k)
                    if (g_fmtFail[k])
                        f += " fmt" + std::to_string(k) + "=" + std::to_string(g_fmtFail[k]);
                for (int k = 0; k < 32; ++k)
                    if (g_why[k])
                        f += " r" + std::to_string(k) + "=" + std::to_string(g_why[k]);
                if (g_morphParts)
                    std::fprintf(stderr, "[native] morph parts %llu, source changed between build and VU1 run: %llu\n",
                                 (unsigned long long)g_morphParts, (unsigned long long)g_morphChanged);
                if (!f.empty())
                    std::fprintf(stderr, "[native] not handled (formats / reasons in runHeader..runKernel):%s\n", f.c_str());
            }
            for (int k = 0; k < KCount; ++k)
            {
                const Counters &C = g_c[k];
                if (!g_on[k] && !C.wanted)
                    continue;
                std::fprintf(stderr,
                             "[native:%s] %s: parts wanted %llu, built %llu (layout fail %llu, program fail %llu, range fail %llu), "
                             "drawn natively %llu (no material %llu), VU1 runs skipped %llu (unexpected pc %llu)\n",
                             kKindName[k], when, (unsigned long long)C.wanted, (unsigned long long)C.built, (unsigned long long)C.layoutFail,
                             (unsigned long long)C.programFail, (unsigned long long)C.rangeFail, (unsigned long long)C.emitted,
                             (unsigned long long)C.noMaterial, (unsigned long long)C.skippedRuns, (unsigned long long)C.unexpectedPc);
                if (g_nativeVerify && C.vParts)
                {
                    const double n = (double)std::max<uint64_t>(1, C.vVerts);
                    std::fprintf(stderr,
                                 "[native:%s] verify: %llu parts (%llu with a different vertex count, %llu differing only in zero-area triangles), %llu vertices: xy exact %.4f%% (max "
                                 "%.4f px), z exact %.4f%% (max %.0f), rgba exact %.4f%% (max %.0f), stq rel<1e-5 %.4f%% (max %.2e), fog "
                                 "exact %.4f%% (max %.0f)\n",
                                 kKindName[k], (unsigned long long)C.vParts, (unsigned long long)C.vCountMismatch, (unsigned long long)C.vZeroAreaOnly,
                                 (unsigned long long)C.vVerts,
                                 100.0 * C.vXYexact / n, C.vXYmax, 100.0 * C.vZexact / n, C.vZmax, 100.0 * C.vColExact / n, C.vColMax,
                                 100.0 * C.vStqClose / n, C.vStqRelMax, 100.0 * C.vFogExact / n, C.vFogMax);
                }
            }
        }

        // 0x1440E0(cursor, qwc, addr, vif0, vif1): a REF tag; the one with UNPACK V4-32 x4 to VU 492 carries the view
        // matrix of the current shadow pass (0x144470, palette branch)
        void hookRefTag(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            if (GPR_U32(ctx, 8) == 0x6C0401ECu)
                g_shadowView = GPR_U32(ctx, 6);
            s_refTag(rdram, ctx, rt);
        }

        int partKind(uint8_t *rdram, uint32_t model)
        {
            const bool shadowMode = rdram[0x004FDFBCu] != 0;
            if (!shadowMode && g_draw.raDraw == kBallDrawRa && g_draw.depth == 1)
            {
                g_ballModel = model;
                return KBall;
            }
            if (!shadowMode)
                return KLit;
            if (shadowMode)
            {
                uint32_t active = 0;
                std::memcpy(&active, rdram + 0x003E97ECu, 4); // Pes6BonePalette_Active [D]
                if (model == g_ballModel && g_ballModel)
                    return KBallShadow;
                return KShadow;
            }
            return -1;
        }
    }

    // ---------------------------------------------------------------- interface
    bool installObjects(PS2Runtime &runtime)
    {
        const char *e = std::getenv("PES6_NATIVE");
        if (!e || !*e)
            return false;
        const std::string s = std::string(",") + e + ",";
        const bool all = s.find(",all,") != std::string::npos;
        g_on[KBall] = all || s.find(",ball,") != std::string::npos;
        g_on[KBallShadow] = all || s.find(",ballshadow,") != std::string::npos || s.find(",shadows,") != std::string::npos;
        g_on[KShadow] = all || s.find(",shadows,") != std::string::npos;
        g_on[KLit] = all || s.find(",players,") != std::string::npos;
        g_on[KStatic] = all || s.find(",stadium,") != std::string::npos; // pixel-exact; see NATIVE_PORT.md 2.7 (zero-area slivers)
        g_nativeVerify = s.find(",verify,") != std::string::npos;
        {
            // PES6_NATIVE_SKIN=ball|players|stadium|all (comma list): those parts are transformed on the GPU (2.18), with
            // the fast renderer's direct path (PES6_NATIVE_GPU); the rest as before
            const char *sk = std::getenv("PES6_NATIVE_SKIN");
            const char *gpu = std::getenv("PES6_NATIVE_GPU");
            const bool gpuOn = gpu && *gpu && std::strcmp(gpu, "0") != 0 && std::strcmp(gpu, "off") != 0;
            if (sk && *sk && gpuOn && gsFastRendererWanted())
            {
                const std::string k = "," + std::string(sk) + ",";
                const bool skAll = k.find(",all,") != std::string::npos;
                g_skin[KBall] = skAll || k.find(",ball,") != std::string::npos;
                g_skin[KLit] = skAll || k.find(",players,") != std::string::npos;
                g_skin[KStatic] = skAll || k.find(",stadium,") != std::string::npos;
                g_skin[KShadow] = g_skin[KBallShadow] = skAll || k.find(",shadows,") != std::string::npos;
                g_skinMorph = skAll || k.find(",morph,") != std::string::npos;
                g_skinClip = g_skin[KStatic];
                g_skinAny = g_skin[KBall] || g_skin[KLit] || g_skin[KStatic] || g_skin[KShadow];
                // PES6_NATIVE_ZCLIP: on by default with the GPU transform (as PES6_NATIVE_NOPACKET, PORT_STATUS.md §7.9);
                // =0 leaves those parts on the VU1 as before
                const char *z = std::getenv("PES6_NATIVE_ZCLIP");
                g_zclip = (z && *z) ? z[0] == '1' : g_skinAny;
                if (g_zclip)
                {
                    std::fprintf(stderr, "[native] PES6_NATIVE_ZCLIP: stadium parts behind the eye clipped on the GPU, ball parts of any type\n");
                }
                g_skinDbg = std::getenv("PES6_SKIN_DBG") != nullptr;
                if (const char *ip = std::getenv("PES6_INTERP"); ip && std::strcmp(ip, "0") != 0)
                {
                    g_interp = g_skin[KBall] && g_skin[KLit] && g_skin[KStatic] && g_skin[KShadow] && g_skinMorph;
                    std::fprintf(stderr, "[native] PES6_INTERP: %s\n", g_interp ? "previous states sent with the parts" : "off (needs PES6_NATIVE_SKIN=all)");
                }
                std::fprintf(stderr, "[native] GPU transform (PES6_NATIVE_SKIN=%s): ball %d players %d stadium %d\n", sk, g_skin[KBall] ? 1 : 0,
                             g_skin[KLit] ? 1 : 0, g_skin[KStatic] ? 1 : 0);
            }
        }
        g_log = s.find(",log,") != std::string::npos;
        if (!g_on[KBall] && !g_on[KBallShadow] && !g_on[KShadow] && !g_on[KLit] && !g_on[KStatic])
            return false;
        if (const char *sw = std::getenv("PES6_NATIVE_SWAP"); sw && g_nativeVerify)
        {
            g_swapFile = std::fopen(sw, "wb");
            if (const char *fr = std::getenv("PES6_NATIVE_SWAP_FROM"))
                g_swapFrom = std::strtoull(fr, nullptr, 10);
        }
        g_runtime = &runtime;
        s_refTag = runtime.lookupFunction(0x001440E0u);
        runtime.replaceFunction(0x001440E0u, hookRefTag);
        std::cerr << "[native] objects drawn by the host (PES6_NATIVE=" << e << ")" << (g_nativeVerify ? ", verify mode: VU1 still runs" : "")
                  << std::endl;
        std::atexit([] { finishObjects(); });
        return true;
    }

    bool gpuTransformOn() { return g_skinAny; }

    void finishObjects()
    {
        static bool done = false; // (also from std::exit, e.g. PS2X_EXIT_AT_VB: registered with atexit below)
        if (done)
            return;
        done = true;
        printCounters("at exit");
        if (g_swapFile)
            std::fflush(g_swapFile);
    }

    bool modelDrawHook(uint8_t *, R5900Context *, PS2Runtime *) { return false; }

    // the kind decided by objectWants, passed to objectPrepare (same EE call)
    namespace
    {
        int g_pendingKind = -1;
        uint32_t g_pendingModel = 0; // objectWants -> objectPrepare (PES6_INTERP: part identity)
        int g_pendingKernel = 0;
    }


    namespace
    {
        // the per-part constants of native_skin (gs_fast_metal.mm SkinConsts, 336 bytes)
        struct SkinConstsHost
        {
            float k28[4], k29[4], k30[4], k31[4];
            float L0[4], L1[4], L2[4], vf23[4], vf9[4], vf8[4], b4[4], b5[4], b6[4], b8[4], b9[4], b10[4];
            float uvm0[4], uvm1[4], uvm3[4];
            float k2w, vf1y;
            uint32_t type, kernel, uvOn, is, ie, shadow;
            uint32_t s0, c0, s1, c1; // the overlay: qwords [s0, s0 + c0) and [s1, s1 + c1) come from the part, not the mesh
            float view0[4], view1[4], view2[4], view3[4]; // shadows (0x150): the view matrix the bones are multiplied by
            float k1007[4];                               // shadows: alpha scale/offset/min/max (routine 0x358)
            float col[4];                                 // shadows: the constant colour (0x4FDFB8)
        };
        static_assert(sizeof(SkinConstsHost) == 448, "SkinConsts layout");
        void put4(float *d, const V4 &v) { d[0] = v.x; d[1] = v.y; d[2] = v.z; d[3] = v.w; }

        // PES6_NATIVE_SKIN: a lit part (types 2/3, kernels 0xD0/0xE0, 1-4 bones, no vertex colours, no morph) handed to the
        // GPU: its VU image as it is now and the constants the host copies of the microprograms would use. false = the
        // host path. Also keeps the previous and current tick of every part (camera, bones) for interpolation (2.18).
        // PES6_INTERP: trailer after the 448 bytes of SkinConsts: magic, flags (1 = previous state follows), jump (moving of
        // the part's first bone origin in view space, relative to its depth: large = camera cut), the overlay qword ranges
        // to interpolate (0 = all), then the previous SkinConsts and overlay. Parts are told apart by (model, part,
        // occurrence in this vblank): one part address serves every player of a team.
        void appendInterp(const Ctx &c, const uint32_t *pw, bool morph, Entry &e)
        {
            struct State
            {
                uint64_t vb = 0, mesh = 0;
                bool valid = false;
                std::vector<uint8_t> cst;
                std::vector<uint32_t> ov;
                float anchor[3] = {0, 0, 0};
            };
            // A model draw (all the parts of one player, the ball, ...) is matched as a whole to one of the previous
            // vblank's draws of the same model, the one whose first part is nearest (draw order is not stable), then each
            // part takes that draw's state of the same part. Matching parts one by one mixed players up (a body with
            // another player's head: pieces flying apart for a frame). A draw starts when the model changes or a part
            // repeats.
            struct Inst
            {
                float anchor[3] = {0, 0, 0};
                std::unordered_map<uint32_t, State> parts;
            };
            struct Group
            {
                uint64_t vb = 0;
                std::vector<Inst> prev, cur;
                std::vector<uint8_t> used;
            };
            thread_local std::unordered_map<uint64_t, Group> groups; // by (model, shadow pass)
            thread_local uint64_t runModel = 0;
            thread_local uint64_t runVb = ~0ull;
            thread_local int runMatch = -1;
            thread_local std::vector<uint32_t> runParts;
            const uint64_t vb = g_vblank.load(std::memory_order_relaxed);
            const uint64_t model = (uint64_t(g_pendingModel) << 1) | (c.shadow ? 1u : 0u);
            if (groups.size() > 4096u)
                groups.clear();
            Group &g = groups[model];
            if (g.vb != vb)
            {
                if (g.vb && vb > g.vb && vb - g.vb <= 3u)
                    g.prev.swap(g.cur);
                else
                    g.prev.clear();
                g.cur.clear();
                g.used.assign(g.prev.size(), 0u);
                g.vb = vb;
            }
            State cur;
            cur.vb = vb;
            cur.mesh = e.skinMesh;
            cur.valid = true;
            cur.cst.assign(e.skinConsts.begin(), e.skinConsts.begin() + kSkinConstBytesHost);
            cur.ov = e.skinOverlay;
            // anchor: the first bone's origin in view space (shadows: the bone is in world space, times the view)
            {
                const Image &im = c.img;
                const uint32_t ba = im.i(3, 0) & 1023u;
                float m3[4];
                std::memcpy(m3, im.q[std::min<uint32_t>(ba + 3u, 1023u)], 16);
                if (c.shadow)
                {
                    float v[4][4];
                    std::memcpy(v, cur.cst.data() + 352, 64);
                    for (int l = 0; l < 3; ++l)
                        cur.anchor[l] = v[0][l] * m3[0] + v[1][l] * m3[1] + v[2][l] * m3[2] + v[3][l];
                }
                else
                    for (int l = 0; l < 3; ++l)
                        cur.anchor[l] = m3[l];
            }
            auto relDist = [&](const float *a, const float *b) {
                const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
                return std::sqrt(dx * dx + dy * dy + dz * dz) / std::max(std::fabs(a[2]), 1.0f);
            };
            const bool newRun = runVb != vb || runModel != model || std::find(runParts.begin(), runParts.end(), c.part) != runParts.end();
            if (newRun)
            {
                runVb = vb;
                runModel = model;
                runParts.clear();
                g.cur.emplace_back();
                std::memcpy(g.cur.back().anchor, cur.anchor, sizeof(cur.anchor));
                const size_t idx = g.cur.size() - 1;
                // PES6_INTERP_MATCH=order (comparison): the n-th draw of the model, as the first version did
                static const bool byOrder = std::getenv("PES6_INTERP_MATCH") && std::strcmp(std::getenv("PES6_INTERP_MATCH"), "order") == 0;
                runMatch = -1;
                if (byOrder)
                    runMatch = idx < g.prev.size() ? int(idx) : -1;
                else
                {
                    // in world space when the view is known (the camera's own motion does not count), else relative to depth.
                    // Farther than a fast move in one vblank: a different object (an object that just appeared must not
                    // take the previous state of a neighbour, which would also leave that neighbour without one)
                    // Accepted when near (2% of the depth: the anchors moved in view space by the object and the camera), or
                    // within 15% and clearly nearer than any other (a third of the second distance). Seen at vblank 5516: a
                    // player coming into view took a neighbour's state at 8%, which left the neighbour with a wrong one.
                    float bestD = 0.0f, secondD = 1e30f;
                    for (size_t k = 0; k < g.prev.size(); ++k)
                        if (!g.used[k])
                        {
                            const float dd = relDist(cur.anchor, g.prev[k].anchor);
                            if (runMatch < 0 || dd < bestD)
                            {
                                secondD = runMatch < 0 ? secondD : bestD;
                                runMatch = int(k);
                                bestD = dd;
                            }
                            else
                                secondD = std::min(secondD, dd);
                        }
                    // nearest among all previous draws, used or not, for the clear-winner test
                    for (size_t k = 0; k < g.prev.size(); ++k)
                        if (g.used[k] && int(k) != runMatch)
                            secondD = std::min(secondD, relDist(cur.anchor, g.prev[k].anchor));
                    // A single candidate (no second distance): up to 5% (a kicked ball moves ~2.5% of its depth per vblank).
                    // Seen at vblank 5591: a player coming into view took the only previous draw of its model at 15%, which
                    // belonged to the next draw (0.5%): a player flying across the pitch for a frame.
                    const bool ok = bestD <= 0.02f || (secondD < 1e29f ? bestD <= 0.15f && bestD <= 0.35f * secondD : bestD <= 0.05f);
                    if (runMatch >= 0 && !ok)
                        runMatch = -1;
                }
                if (runMatch >= 0)
                    g.used[size_t(runMatch)] = 1u;
                static const uint64_t logVb = std::getenv("PES6_INTERP_MATCHLOG") ? std::strtoull(std::getenv("PES6_INTERP_MATCHLOG"), nullptr, 10) : 0;
                if (logVb && vb >= logVb && vb < logVb + 3)
                {
                    std::string cand;
                    for (size_t k = 0; k < g.prev.size(); ++k)
                    {
                        char b[64];
                        std::snprintf(b, sizeof b, " %zu:%.3f%s", k, relDist(cur.anchor, g.prev[k].anchor), g.used[k] ? "u" : "");
                        cand += b;
                    }
                    std::fprintf(stderr, "[match] vb %llu model %08x%s draw %zu part %08x anchor %.1f %.1f %.1f -> %d; prev:%s\n", (unsigned long long)vb,
                                 g_pendingModel, c.shadow ? " (shadow)" : "", idx, c.part, cur.anchor[0], cur.anchor[1], cur.anchor[2], runMatch,
                                 cand.c_str());
                }
                std::lock_guard<std::mutex> lk(g_mutex);
                ++g_interpInst;
                if (runMatch >= 0 && size_t(runMatch) != idx)
                    ++g_interpReordered;
            }
            runParts.push_back(c.part);
            static const State none;
            const State *pp = &none;
            if (runMatch >= 0)
            {
                auto &parts = g.prev[size_t(runMatch)].parts;
                auto it = parts.find(c.part);
                // same layout; the same mesh unless morphed (a face's image changes every vblank)
                if (it != parts.end() && (morph || it->second.mesh == cur.mesh) && it->second.ov.size() == cur.ov.size() &&
                    it->second.cst.size() == cur.cst.size() && std::memcmp(it->second.cst.data() + 312, cur.cst.data() + 312, 40) == 0)
                    pp = &it->second;
            }
            const State &prev = *pp;
            const bool hasPrev = pp != &none;
            if (hasPrev)
            {
                std::lock_guard<std::mutex> lk(g_mutex);
                ++g_interpMatched;
            }
            float jump = 0.0f;
            if (hasPrev)
            {
                const float dx = cur.anchor[0] - prev.anchor[0], dy = cur.anchor[1] - prev.anchor[1], dz = cur.anchor[2] - prev.anchor[2];
                jump = std::sqrt(dx * dx + dy * dy + dz * dz) / std::max(std::fabs(cur.anchor[2]), 1.0f);
            }
            uint32_t t[8] = {0x50544E49u, hasPrev ? 1u : 0u, 0u, 0u, 0u, 0u, 0u, 0u};
            std::memcpy(&t[2], &jump, 4);
            if (morph)
            {
                // the overlay is the whole image: only the bone lists are interpolated
                t[3] = 2;
                t[4] = pw[11];
                t[5] = 4u * pw[7];
                t[6] = pw[12];
                t[7] = 4u * pw[9];
            }
            const size_t base = e.skinConsts.size();
            e.skinConsts.resize(base + 32u + (hasPrev ? kSkinConstBytesHost + prev.ov.size() * 4u : 0u));
            std::memcpy(e.skinConsts.data() + base, t, 32);
            if (hasPrev)
            {
                std::memcpy(e.skinConsts.data() + base + 32u, prev.cst.data(), kSkinConstBytesHost);
                if (!prev.ov.empty())
                    std::memcpy(e.skinConsts.data() + base + 32u + kSkinConstBytesHost, prev.ov.data(), prev.ov.size() * 4u);
            }
            g.cur.back().parts[c.part] = std::move(cur);
        }

        bool buildSkin(const Ctx &c, const uint32_t *pw, Entry &e, bool zclip = false)
        {
            auto no = [](int w) {
                t_skinWhyLast = w;
                std::lock_guard<std::mutex> lk(g_mutex);
                ++g_skinWhy[w];
                if (g_censusOn)
                    t_census.skinWhy = w;
                return false;
            };
            // unlit parts (types 6 and 1: pitch, stadium, crowd): the colour is the vertex colour (formats 8..14) or 0
            const bool unlit = !c.shadow && c.type != 2 && c.type != 3;
            if (unlit && c.type != 6 && c.type != 1)
                return no(0);
            if (c.kernel == 2 && !g_skinClip)
                return no(1);
            // morphed parts (faces): the vertex records change every image, so the part sends its whole image as the overlay
            const bool morph = pw[5] != 0;
            if (morph && !g_skinMorph)
                return no(2);
            const Image &im = c.img;
            const uint32_t entriesEnd = im.i(0, 2);
            if (!im.written[0] || entriesEnd < 4 || entriesEnd > 1023)
                return no(4);
            for (uint32_t q = 2; q < entriesEnd; q += 2)
            {
                const uint32_t fmt = im.i(q, 1);
                if ((fmt & 1u) || fmt > (unlit ? 14u : 6u))
                    return no(3);
            }
            const uint32_t is = im.i(1, 2), ie = im.i(1, 3);
            if (ie <= is || ie > 1024 || !im.written[is])
                return no(4);
            // the first two positions must start a strip (the host kernel's rule: else the clip window looks back)
            if (!(im.i(is, 0) & 0x8000u) || !(im.i(is, 1) & 0x8000u))
                return no(5);
            if (c.kernel == 2 && !zclip)
            {
                // 0x140 (stadium): on the GPU without the clipper. Metal's own clipping to the viewport replaces the x/y
                // guard-band planes (the band contains the screen); a vertex behind the eye (W <= 0) or out of a z plane
                // needs the clipper, so such a part stays on the host/VU1 path. Only z and w of the view position are
                // computed here (cv = k31 + k30 * P, per component).
                const uint8_t *mbz = nullptr;
                {
                    uint32_t mb0 = 0;
                    std::memcpy(&mb0, c.rdram + 0x003E97FCu, 4);
                    mbz = getMemPtr(c.rdram, mb0);
                }
                if (!mbz)
                    return no(4);
                const bool clipAllZ = c.rdram[0x004FDFBDu] != 0;
                const V4 z30 = ld4(mbz + (clipAllZ ? 0xF0 : 0x110)), z31 = ld4(mbz + (clipAllZ ? 0x100 : 0x120));
                for (uint32_t q = 2; q < entriesEnd; q += 2)
                {
                    const uint32_t fmt = im.i(q, 1), first = im.i(q, 2), end = im.i(q, 3);
                    const uint32_t nb = fmt == 14u ? 1u : ((fmt & 6u) >> 1) + 1u;
                    if (first >= end || end > 1020)
                        return no(4);
                    float rz[4][4], rw[4][4];
                    for (uint32_t bi = 0; bi < nb; ++bi)
                    {
                        const uint32_t ba = im.i(q + 1, (int)bi);
                        if (ba > 1020)
                            return no(4);
                        for (int r = 0; r < 4; ++r)
                        {
                            std::memcpy(&rz[bi][r], reinterpret_cast<const uint8_t *>(im.q[ba + r]) + 8, 4);
                            std::memcpy(&rw[bi][r], reinterpret_cast<const uint8_t *>(im.q[ba + r]) + 12, 4);
                        }
                    }
                    for (uint32_t a = first; a < end; a += 4)
                    {
                        const int32_t *pi = reinterpret_cast<const int32_t *>(im.q[a]);
                        const float px = pi[0] / 16.0f, py = pi[1] / 16.0f, pz = pi[2] / 16.0f;
                        float w = 0.0f, ww = 0.0f;
                        const int32_t *wi = reinterpret_cast<const int32_t *>(im.q[a + 2]);
                        for (uint32_t bi = 0; bi < nb; ++bi)
                        {
                            const float pzb = rz[bi][3] + rz[bi][2] * pz + rz[bi][1] * py + rz[bi][0] * px;
                            const float pwb = rw[bi][3] + rw[bi][2] * pz + rw[bi][1] * py + rw[bi][0] * px;
                            const float wt = nb == 1 ? 1.0f : wi[bi] / 4096.0f;
                            w += pzb * wt;
                            ww += pwb * wt;
                        }
                        // margin: the GPU's float differs from the VU's in the last bits
                        const float cz = z31[2] + z30[2] * w, cw = std::fabs(z31[3] + z30[3] * ww);
                        if (!(w > 1e-3f) || !(std::fabs(cz) < cw * 0.999f))
                            return no(7);
                    }
                }
            }
            SkinConstsHost k{};
            put4(k.k28, ld4(c.rdram + 0x004FDFD0u));
            put4(k.k29, ld4(c.rdram + 0x004FDFE0u));
            uint32_t mblk = 0;
            std::memcpy(&mblk, c.rdram + 0x003E97FCu, 4);
            const uint8_t *mb = getMemPtr(c.rdram, mblk);
            if (!mb)
                return false;
            const bool clipAll = c.rdram[0x004FDFBDu] != 0;
            put4(k.k30, ld4(mb + (clipAll ? 0xF0 : 0x110)));
            put4(k.k31, ld4(mb + (clipAll ? 0x100 : 0x120)));
            k.k2w = fadd(k.k28[3], 1.0f);
            if (c.shadow)
            {
                // 0x150 + 0x130: bones times the view matrix, alpha from the first bone's y column, constant colour
                const uint8_t *vp = getMemPtr(c.rdram, g_shadowView);
                if (!vp)
                    return no(6);
                const Mat view = loadMat(vp);
                put4(k.view0, view.r[0]);
                put4(k.view1, view.r[1]);
                put4(k.view2, view.r[2]);
                put4(k.view3, view.r[3]);
                const uint32_t tbl = *reinterpret_cast<const uint32_t *>(c.rdram + 0x003E97F4u) ? 0x00376480u : 0x00376490u;
                V4 k1007 = ld4(c.rdram + tbl);
                if (tbl == 0x00376490u)
                    k1007.y = (float)(uint32_t)(c.rdram[0x004FDFB8u + 3]);
                put4(k.k1007, k1007);
                k.col[0] = c.rdram[0x004FDFB8u];
                k.col[1] = c.rdram[0x004FDFB9u];
                k.col[2] = c.rdram[0x004FDFBAu];
                k.shadow = 1;
            }
            // lights: the set-up part of runLighting
            uint32_t lb = 0;
            std::memcpy(&lb, c.rdram + 0x003E9808u, 4);
            const uint8_t *lp = getMemPtr(c.rdram, lb + 0x400u);
            if (!lp && !c.shadow)
                return false;
            if (lp)
            {
            V4 blk[16];
            for (int i = 0; i < 13; ++i)
                blk[i] = ld4(lp + i * 16);
            blk[13] = ld4(c.pp + 0x60);
            blk[14] = ld4(c.pp + 0x70);
            std::memcpy(&blk[15].x, c.rdram + 0x003FBB60u, 4);
            std::memcpy(&blk[15].y, c.rdram + 0x004FDFC0u, 4);
            std::memcpy(&blk[15].z, c.pp + 0x48, 4);
            std::memcpy(&blk[15].w, c.pp + 0x4C, 4);
            V4 vf1 = blk[15];
            const V4 vf22 = blk[12];
            V4 L[3] = {blk[0], blk[1], blk[2]};
            V4 vf23, vf9 = blk[14];
            if (c.type == 3)
            {
                vf1.z = fmul(vf1.z, vf1.x);
                vf1.w = fmul(vf1.w, vf1.x);
                for (V4 &l : L)
                {
                    l.x = fmul(l.x, vf22.x);
                    l.y = fmul(l.y, vf22.y);
                    l.z = fmul(l.z, vf22.z);
                    l.w = fmul(l.w, vf1.z);
                }
                vf23 = V4{1.0f - vf22.x, 1.0f - vf22.y, 1.0f - vf22.z, 0.0f};
                vf9.w = vf1.w;
            }
            else
            {
                for (V4 &l : L)
                    for (int q = 0; q < 4; ++q)
                        l[q] = fmul(l[q], vf22[q]);
                vf23 = V4{ftz(1.0f - vf22.x), ftz(1.0f - vf22.y), ftz(1.0f - vf22.z), ftz(1.0f - vf22.w)};
            }
            vf9.x = fmul(vf9.x, blk[3].x);
            vf9.y = fmul(vf9.y, blk[3].y);
            vf9.z = fmul(vf9.z, blk[3].z);
            put4(k.L0, L[0]);
            put4(k.L1, L[1]);
            put4(k.L2, L[2]);
            put4(k.vf23, vf23);
            put4(k.vf9, vf9);
            put4(k.vf8, blk[13]);
            put4(k.b4, blk[4]);
            put4(k.b5, blk[5]);
            put4(k.b6, blk[6]);
            put4(k.b8, blk[8]);
            put4(k.b9, blk[9]);
            put4(k.b10, blk[10]);
            k.vf1y = vf1.y;
            }
            // program 0x90: the texture-coordinate matrix (as objectPrepare)
            const uint8_t *fp = getMemPtr(c.rdram, g_partA3);
            uint32_t tblp = 0, mats = 0;
            if (fp)
            {
                std::memcpy(&tblp, fp + 0xC, 4);
                std::memcpy(&mats, fp + 0x20, 4);
            }
            const uint8_t *tb = tblp ? getMemPtr(c.rdram, tblp + pw[13]) : nullptr;
            if (tb && *tb)
            {
                const uint8_t *mp = getMemPtr(c.rdram, mats + (pw[13] << 6));
                if (!mp)
                    return false;
                put4(k.uvm0, ld4(mp));
                put4(k.uvm1, ld4(mp + 16));
                put4(k.uvm3, ld4(mp + 48));
                k.uvOn = 1;
            }
            if (c.shadow)
                k.uvOn = 0;
            k.type = static_cast<uint32_t>(c.type);
            k.kernel = static_cast<uint32_t>(c.kernel) | (zclip ? 0x10u : 0u); // 0x10: native_skin's skin_zclip, 3 threads per position

            k.is = is;
            k.ie = ie;
            if (!t_meshImage || !t_meshGen)
                return no(6);
            // the bone lists objectPrepare copied into the image: VU part[11] + 4i (n = part[7]) and part[12] + 4i (part[9])
            uint32_t s0 = pw[11], c0 = 4u * pw[7], s1 = pw[12], c1 = 4u * pw[9];
            if (morph)
            {
                s0 = 0;
                c0 = 1024;
                s1 = 0;
                c1 = 0;
            }
            if (s0 + c0 > 1024u || s1 + c1 > 1024u)
                return no(6);
            k.s0 = s0;
            k.c0 = c0;
            k.s1 = s1;
            k.c1 = c1;
            e.skin = true;
            e.skinCount = (ie - is) * 4u * (zclip ? 3u : 1u);

            if (g_skinDbg)
            {
                uint32_t fm = 0;
                for (uint32_t q = 2; q < entriesEnd; q += 2)
                    fm |= 1u << (im.i(q, 1) & 15u);
                char key[96];
                std::snprintf(key, sizeof key, "type %d kern %d fmts 0x%x uv %u morph %d", (int)c.type, (int)c.kernel, fm, k.uvOn, morph ? 1 : 0);
                std::lock_guard<std::mutex> lk(g_mutex);
                ++g_skinDbgMap[key];
            }
            e.skinImage = t_meshImage;
            e.skinMesh = t_meshGen;
            e.skinOverlay.resize(size_t(c0 + c1) * 4u);
            if (c0)
                std::memcpy(e.skinOverlay.data(), im.q[s0], size_t(c0) * 16u);
            if (c1)
                std::memcpy(e.skinOverlay.data() + size_t(c0) * 4u, im.q[s1], size_t(c1) * 16u);
            e.skinConsts.resize(sizeof(k));
            std::memcpy(e.skinConsts.data(), &k, sizeof(k));
            // PES6_INTERP (2.19): the part's state at its previous image travels after the constants (trailer read by
            // the fast renderer's SubmitSkin), so a frame between two images can be drawn with interpolated bones/camera
            if (g_interp)
                appendInterp(c, pw, morph, e);
            return true;
        }
    }

    bool objectWants(uint8_t *rdram, uint32_t model, uint32_t part)
    {
        int kind = partKind(rdram, model);
        g_pendingKind = -1;
        g_pendingModel = model;
        const uint8_t *pp = getMemPtr(rdram, part);
        if (g_censusOn)
            t_census = CensusNote{kind, pp ? 6 : 7};
        if (!pp)
            return false;
        if (kind == KLit && pp[0x40] != 2 && pp[0x40] != 3)
            kind = KStatic;
        if (g_censusOn)
            t_census.kind = kind;
        if (kind < 0 || !g_on[kind])
            return false;
        std::lock_guard<std::mutex> lk(g_mutex);
        ++g_c[kind].wanted;
        if (kind == KBall || kind == KLit || kind == KStatic)
        {
            // type 3 (lit, 0x70), byte +0x41 = 0, kernel 0xD0: no full clipping (0x4FDFBD), no alternative kernel
            // (0x4FDFB0 ? 0x4FDFB1 : part +0x44), no extra pass (0x4FDF10 with part +0x58 > 0)
            const uint8_t alt = rdram[0x004FDFB0u] ? rdram[0x004FDFB1u] : pp[0x44];
            uint32_t extra = 0;
            float p58 = 0;
            std::memcpy(&extra, rdram + 0x004FDF10u, 4);
            std::memcpy(&p58, pp + 0x58, 4);
            const uint8_t type = pp[0x40];
            // kernel as 0x143EA0 picks it: 0x4FDFBD -> 0x140, else alt -> 0xE0, else 0xD0
            g_pendingKernel = rdram[0x004FDFBDu] != 0 ? 2 : alt != 0 ? 1 : 0;
            bool typeOk = kind == KBall ? type == 3 : kind == KLit ? (type == 2 || type == 3) : (type == 6 || type == 1);
            if (!typeOk && g_zclip && kind == KBall && (type == 1 || type == 2 || type == 6))
            {
                // PES6_NATIVE_ZCLIP: the ball model's other parts (lit type 2, unlit 1/6), as the players' and the stadium's
                typeOk = true;
                ++g_zclipBallType[type];
            }
            const int r = !typeOk ? 20 : pp[0x41] != 0 ? 21 : (extra != 0 && p58 > 0.0f) ? 24 : 0;
            if (r)
            {
                ++g_why[r];
                ++g_c[kind].programFail;
                if (g_censusOn)
                    t_census.outcome = 2, t_census.sub = r;
                return false;
            }
        }
        else
        {
            // shadow path of 0x1435B0 (byte 0x4FDFBC): header 0x150 (palette active), material 80 bytes, kernel 0x130
            uint32_t active = 0;
            std::memcpy(&active, rdram + 0x003E97ECu, 4);
            if (!active || !g_shadowView)
            {
                ++g_c[kind].programFail;
                if (g_censusOn)
                    t_census.outcome = 2, t_census.sub = 30;
                return false;
            }
        }
        g_pendingKind = kind;
        return true;
    }

    bool objectPrepare(uint32_t seq, uint8_t *rdram, uint32_t, uint32_t part)
    {
        const int kind = g_pendingKind;
        if (kind < 0)
            return false;
        const uint8_t *pp = getMemPtr(rdram, part);
        uint32_t pw[14];
        std::memcpy(pw, pp, sizeof(pw));
        thread_local Image s_img;
        s_img.reset();
        Ctx c{rdram, part, pp, s_img, kind == KBallShadow || kind == KShadow};
        c.kernel = c.shadow ? 0 : g_pendingKernel;
        c.type = pp[0x40];
        auto fail = [&](uint64_t Counters::*field) {
            std::lock_guard<std::mutex> lk(g_mutex);
            ++(g_c[kind].*field);
            if (g_censusOn)
            {
                t_census.outcome = field == &Counters::layoutFail ? 3 : field == &Counters::programFail ? 4 : 5;
                t_census.sub = t_census.outcome == 5 ? t_census.why : 0;
            }
            return false;
        };
        if (pw[3] == 0 || pw[3] > 4096 || !unpackCached(pp + pw[2], pw[3] * 16u, c.img))
            return fail(&Counters::layoutFail);
        t_morphSrc.clear();
        if (pw[5] != 0)
        {
            // morphed vertices (faces): list of {u16 offset, u16 record, u16 count} at part + part[6]; each entry is a REF of
            // count qwords from *(0x4FDF04) + offset*16, UNPACK V4-32 masked (STMASK 0xC0C0C0C0: x y z, w kept) with
            // STCYCL 4/1 to the record (0x1435B0 loop at 0x143900), written by the VU0 morph before 0x144470 runs
            if (pw[5] > 256)
                return fail(&Counters::layoutFail);
            uint32_t base = 0;
            std::memcpy(&base, rdram + 0x004FDF04u, 4);
            static bool told = false;
            if (g_log && !told)
            {
                told = true;
                std::fprintf(stderr, "[native] morph buffer *(0x4FDF04) = 0x%x\n", base);
            }
            for (uint32_t i = 0; i < pw[5]; ++i)
            {
                uint16_t ent[3];
                std::memcpy(ent, pp + pw[6] + 6 * i, 6);
                const uint32_t srcAddr = base + ((uint32_t)ent[0] << 4);
                const uint8_t *src = dmaSource(rdram, srcAddr);
                if (!src || (srcAddr >= 0x11004000u && srcAddr + 16u * ent[2] > 0x11005000u))
                    return fail(&Counters::layoutFail);
                if (g_nativeVerify) // only the verify mode checks them
                    t_morphSrc.emplace_back(srcAddr, std::vector<uint8_t>(src, src + 16u * ent[2]));
                for (uint32_t k = 0; k < ent[2]; ++k)
                {
                    const uint32_t a = ((uint32_t)ent[1] + 4u * k) & 1023u; // imm = record + 0x8000 (FLG)
                    std::memcpy(c.img.q[a], src + 16 * k, 12);
                    c.img.mark(a);
                }
            }
        }
        // bone matrices: list part +0x20 (count +0x1C) -> palette *(0x3E97FC), VU part[11] + 4i; list +0x28 (count
        // +0x24) -> palette *(0x3E97FC + 4), VU part[12] + 4i; index offset *(0x3E981C)
        uint32_t mblk = 0, off = 0;
        std::memcpy(&mblk, rdram + 0x003E97FCu, 4);
        std::memcpy(&off, rdram + 0x003E981Cu, 4);
        const uint8_t *mb = getMemPtr(rdram, mblk);
        if (!mb)
            return fail(&Counters::layoutFail);
        for (int list = 0; list < 2; ++list)
        {
            const uint32_t n = list ? pw[9] : pw[7], lo = list ? pw[10] : pw[8], dst = list ? pw[12] : pw[11];
            if (n == 0)
                continue;
            uint32_t pal = 0;
            std::memcpy(&pal, mb + 4 * list, 4);
            if (n > 64 || dst + 4 * n > 1024)
                return fail(&Counters::layoutFail);
            for (uint32_t i = 0; i < n; ++i)
            {
                uint16_t idx;
                std::memcpy(&idx, pp + lo + 2 * i, 2);
                const uint8_t *m = getMemPtr(rdram, pal + ((off + idx) << 6));
                if (!m)
                    return fail(&Counters::layoutFail);
                for (int r = 0; r < 4; ++r)
                {
                    std::memcpy(c.img.q[dst + 4 * i + r], m + 16 * r, 16);
                    c.img.mark(dst + 4 * i + r);
                }
            }
        }
        const int prevRound = std::fegetround();
        std::fesetround(FE_TOWARDZERO);
        thread_local std::vector<Rec> rec(1024);
        for (uint16_t a : g_doneList)
            rec[a].done = false;
        g_doneList.clear();
        Mat view{};
        if (c.shadow)
        {
            const uint8_t *vp = getMemPtr(rdram, g_shadowView);
            if (!vp)
            {
                std::fesetround(prevRound);
                return fail(&Counters::programFail);
            }
            view = loadMat(vp);
        }
        t_skinWhyLast = -1;
        if (g_skin[kind] && !g_nativeVerify)
        {
            Entry se;
            if (buildSkin(c, pw, se))
            {
                std::fesetround(prevRound);
                se.kind = kind;
                se.stq = !c.shadow;
                se.matQ = c.shadow ? 4 : 8;
                se.kernel = c.kernel;
                se.type = c.type;
                if (g_censusOn)
                    t_census.outcome = 0;
                std::lock_guard<std::mutex> lk(g_mutex);
                ++g_c[kind].built;
                ++g_skinParts;
                g_entries[seq] = std::move(se);
                return true;
            }
        }
        bool ok = runHeader(c, rec, c.shadow ? &view : nullptr);
        if (ok && !c.shadow)
        {
            if (c.type == 2 || c.type == 3)
                runLighting(c, rec, c.type);
            // program 0x90 (0x1750): texture-coordinate matrix, when 0x143290(a3, part[13]) says so; block 0x143280
            const uint8_t *fp = getMemPtr(rdram, g_partA3);
            uint32_t tblp = 0, mats = 0;
            if (fp)
            {
                std::memcpy(&tblp, fp + 0xC, 4);
                std::memcpy(&mats, fp + 0x20, 4);
            }
            const uint8_t *tb = tblp ? getMemPtr(rdram, tblp + pw[13]) : nullptr;
            if (tb && *tb)
            {
                const uint8_t *mp = getMemPtr(rdram, mats + (pw[13] << 6));
                if (!mp)
                    ok = false;
                else
                {
                    const V4 m0 = ld4(mp), m1 = ld4(mp + 16), m3 = ld4(mp + 48);
                    for (uint16_t a : g_doneList)
                        {
                            Rec &o = rec[a];
                            const float u = o.u / 4096.0f, v = o.v / 4096.0f;
                            const float nu = fmadd(fmadd(m3.x, m1.x, v), m0.x, u);
                            const float nv = fmadd(fmadd(m3.y, m1.y, v), m0.y, u);
                            o.u = (int32_t)(nu * 4096.0f);
                            o.v = (int32_t)(nv * 4096.0f);
                        }
                }
            }
        }
        std::vector<OutVertex> out;
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            out = takeLocked(g_vertPool);
        }
        std::vector<std::pair<uint32_t, uint32_t>> segs;
        if (ok)
            ok = runKernel(c, rec, out, segs);
        std::fesetround(prevRound);
        if (!ok && g_zclip && t_skinWhyLast == 7 && kind == KStatic && !c.shadow && (c.type == 6 || c.type == 1) && c.kernel == 2)
        {
            // PES6_NATIVE_ZCLIP: refused by the GPU path for its z planes, then by the host (W <= 0, a clip in the first
            // block, ...): the GPU with the clipper's z planes (native_skin, skin_zclip)
            Entry se;
            if (buildSkin(c, pw, se, true))
            {
                se.kind = kind;
                se.stq = true;
                se.matQ = 8;
                se.kernel = c.kernel;
                se.type = c.type;
                if (g_censusOn)
                    t_census.outcome = 0;
                std::lock_guard<std::mutex> lk(g_mutex);
                ++g_c[kind].built;
                ++g_skinParts;
                ++g_zclipParts;
                g_entries[seq] = std::move(se);
                return true;
            }
        }
        if (!ok)
            return fail(&Counters::rangeFail);
        {
            // check (PES6_NATIVE_OUTHASH=<file>): one line per prepared part, FNV-1a of what it emits
            static FILE *hf = std::getenv("PES6_NATIVE_OUTHASH") ? std::fopen(std::getenv("PES6_NATIVE_OUTHASH"), "w") : nullptr;
            if (hf)
            {
                uint64_t h = 1469598103934665603ull;
                auto mix = [&](const void *p, size_t n) {
                    const uint8_t *b = static_cast<const uint8_t *>(p);
                    for (size_t i = 0; i < n; ++i)
                        h = (h ^ b[i]) * 1099511628211ull;
                };
                for (const OutVertex &v : out)
                {
                    mix(&v, 44); // s t q r g b a x16 y16 z16 f16 (not the padding)
                    const uint8_t adc = v.adc ? 1 : 0;
                    mix(&adc, 1);
                }
                mix(segs.data(), segs.size() * sizeof(segs[0]));
                mix(&kind, sizeof(kind));
                std::fprintf(hf, "%u %zu %016llx\n", part, out.size(), (unsigned long long)h);
            }
        }
        Entry e;
        e.kind = kind;
        e.stq = !c.shadow;
        e.matQ = c.shadow ? 4 : 8;
        e.verts = std::move(out);
        e.segs = std::move(segs);
        if (g_nativeVerify)
            e.clipKs = t_clipKs;
        e.kernel = c.kernel;
        e.morphSrc = std::move(t_morphSrc);
        e.type = c.type;
        if (g_censusOn)
            t_census.outcome = 1, t_census.sub = t_census.skinWhy >= 0 ? t_census.skinWhy : 9;
        std::lock_guard<std::mutex> lk(g_mutex);
        ++g_c[kind].built;
        g_entries[seq] = std::move(e);
        return true;
    }

    uint32_t censusVerts(uint8_t *rdram, uint32_t part)
    {
        const uint8_t *pp = getMemPtr(rdram, part);
        if (!pp)
            return 0;
        uint32_t pw[4];
        std::memcpy(pw, pp, sizeof(pw));
        thread_local Image s_cimg;
        s_cimg.reset();
        if (pw[3] == 0 || pw[3] > 4096 || !unpackBlock(pp + pw[2], pw[3] * 16u, s_cimg))
            return 0;
        const uint32_t is = s_cimg.i(1, 2), ie = s_cimg.i(1, 3);
        return ie > is && ie <= 1024 ? (ie - is) * 4u : 0u;
    }

    void objectFinish(uint32_t seq, uint8_t *rdram, uint32_t begin, uint32_t end)
    {
        // the material block: a DMA CNT whose second VIFcode is UNPACK V4-32 with 9 (lit) or 5 (shadow) qwords, copied
        // inline by 0x144920; qword 0 = the vertex GIFtag template, then the A+D tag and the registers
        uint32_t want = 0;
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            auto it = g_entries.find(seq);
            if (it == g_entries.end())
                return;
            want = it->second.matQ + 1;
        }
        const uint8_t *found = nullptr;
        uint32_t a = begin;
        const uint32_t limit = (end > begin && end - begin < 0x4000u) ? end : begin + 0x3000u;
        for (int guard = 0; guard < 512 && a + 16 <= limit; ++guard)
        {
            const uint8_t *p = getMemPtr(rdram, a);
            if (!p)
                break;
            uint64_t tag;
            uint32_t vif1;
            std::memcpy(&tag, p, 8);
            std::memcpy(&vif1, p + 12, 4);
            const uint32_t id = (uint32_t)(tag >> 28) & 7u, qwc = (uint32_t)tag & 0xFFFFu;
            if (id == 1u && (vif1 >> 16) == (0x6C00u | want) && qwc >= want)
            {
                found = p + 16;
                break;
            }
            if (id == 1u)
                a += 16u + qwc * 16u;
            else if (id == 3u || id == 4u)
                a += 16u;
            else
                break;
        }
        objectFinishDirect(seq, found, 0, {});
    }

    void objectFinishDirect(uint32_t seq, const uint8_t *found, uint64_t textureId, std::vector<uint8_t> uploads)
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        auto it = g_entries.find(seq);
        if (it == g_entries.end())
            return;
        Entry &e = it->second;
        if (!found)
        {
            ++g_c[e.kind].noMaterial;
            return;
        }
        // GIF packet: material (A+D tag + registers), then the strip
        if (e.gif.capacity() == 0)
            e.gif = takeLocked(g_gifPool);
        e.textureId = textureId;
        e.uploadBytes = static_cast<uint32_t>(uploads.size());
        if (!uploads.empty())
            e.gif = std::move(uploads);
        e.gif.reserve(e.uploadBytes + (e.matQ + 1 + e.verts.size() * 3) * 16);
        e.gif.resize(e.uploadBytes + e.matQ * 16);
        std::memcpy(e.gif.data() + e.uploadBytes, found + 16, e.matQ * 16);
        if (e.segs.empty())
            e.segs.emplace_back(0u, (uint32_t)e.verts.size());
        for (const auto &sg : e.segs)
        {
            const uint32_t n = sg.second;
            if (e.stq)
                putQ(e.gif, 0x8000u | (n & 0x7FFFu), 0x30000000u, 0x00000412u, 0);
            else
                putQ(e.gif, 0x8000u | (n & 0x7FFFu), 0x20000000u, 0x00000041u, 0);
            for (uint32_t i = sg.first; i < sg.first + n; ++i)
            {
                const OutVertex &v = e.verts[i];
                if (e.stq)
                    putQ(e.gif, fbits(v.s), fbits(v.t), fbits(v.q), 0);
                putQ(e.gif, (uint32_t)v.r, (uint32_t)v.g, (uint32_t)v.b, (uint32_t)v.a);
                putQ(e.gif, (uint32_t)v.x16, (uint32_t)v.y16, (uint32_t)v.z16, ((uint32_t)v.f16 & 0xFFFFu) | (v.adc ? 0x8000u : 0u));
            }
        }
        e.material = true;
    }

    void objectAbort(uint32_t seq)
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        g_entries.erase(seq);
    }

#if PS2X_NATIVE_HOOKS_VERSION >= 2
    void dispatchTag(uint32_t code, Ps2xNativeOut *out)
#else
    // runtime with the phase-1 hooks (ext before phase 4): the whole GIF packet, no strip entry
    struct Ps2xNativeOutCompat
    {
        const uint8_t **gif;
        uint32_t *gifBytes;
    };
    void dispatchTag(uint32_t code, const uint8_t **gifp, uint32_t *gifBytesp)
#endif
    {
#if PS2X_NATIVE_HOOKS_VERSION < 2
        const uint8_t *gifDummy = nullptr;
        (void)gifDummy;
#endif
        const uint32_t seq = tagSeq(code), kind = tagKind(code);
        if (kind == kTagStart)
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            if (g_entries.count(seq))
            {
                if (g_nativeVerify)
                {
                    t_verifySeq = seq;
                    t_vuVerts.clear();
                }
                else
                    t_skipSeq = seq;
                t_skippedPcs.clear();
            }
            return;
        }
        if (kind != kTagEnd || (t_skipSeq != seq && t_verifySeq != seq))
            return;
        Entry e;
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            auto it = g_entries.find(seq);
            if (it == g_entries.end())
                return;
            e = std::move(it->second);
            g_entries.erase(it);
        }
        if (t_verifySeq == seq)
        {
            t_verifySeq = 0;
            verifyCompare(e);
            return;
        }
        t_skipSeq = 0;
        uint64_t emitted;
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            Counters &C = g_c[e.kind];
            for (uint32_t pc : t_skippedPcs)
                if (e.stq ? (pc != 0x10 && pc != 0x60 && pc != 0x70 && pc != 0x90 && pc != 0xD0 && pc != 0xE0 && pc != 0x140)
                          : (pc != 0x150 && pc != 0x130))
                    ++C.unexpectedPc;
            if (!e.material)
            {
                ++C.noMaterial;
                return;
            }
            emitted = ++C.emitted;
        }
        // phase 4: with the fast renderer, only the material registers go through the GIF; the strip goes to the GS
        // frontend's direct entry (GS::nativeStrip, one backend call). PES6_NATIVE_STRIP=0 = the whole GIF packet.
#if PS2X_NATIVE_HOOKS_VERSION >= 2
        static const bool strip = gsFastRendererWanted() && !(std::getenv("PES6_NATIVE_STRIP") && std::strcmp(std::getenv("PES6_NATIVE_STRIP"), "0") == 0);
        {
            // the previous part's buffers (the caller is done with them) go back to the pools
            std::lock_guard<std::mutex> lk(g_mutex);
            recycleLocked(g_gifPool, std::move(t_out));
            recycleLocked(g_vertPool, std::move(t_outVerts));
        }
        t_out = std::move(e.gif);
        out->gif = t_out.data();
        thread_local std::shared_ptr<std::vector<uint8_t>> t_skinImage;
        thread_local std::vector<uint8_t> t_skinConsts;
        thread_local std::vector<uint32_t> t_skinOverlay;
        thread_local Ps2xNativeSkin t_skin;
        if (strip && e.skin)
        {
            t_skinImage = std::move(e.skinImage);
            t_skinConsts = std::move(e.skinConsts);
            t_skinOverlay = std::move(e.skinOverlay);
            t_skin.image = t_skinImage->data();
            t_skin.consts = t_skinConsts.data();
            t_skin.constBytes = static_cast<uint32_t>(t_skinConsts.size());
            t_skin.count = e.skinCount;
            t_skin.meshKey = e.skinMesh;
#if PS2X_NATIVE_HOOKS_VERSION >= 4
            t_skin.textureId = e.textureId;
#endif
            t_skin.overlay = t_skinOverlay.data();
            t_skin.overlayQwords = static_cast<uint32_t>(t_skinOverlay.size() / 4u);
            out->gifBytes = e.uploadBytes + e.matQ * 16u;
            out->skin = &t_skin;
        }
        else if (strip)
        {
            t_outVerts = std::move(e.verts);
            out->gifBytes = e.uploadBytes + e.matQ * 16u;
            out->verts = reinterpret_cast<const Ps2xNativeVertex *>(t_outVerts.data());
            out->nverts = (uint32_t)t_outVerts.size();
            out->stq = e.stq;
        }
        else
            out->gifBytes = (uint32_t)t_out.size();
#else
        t_out = std::move(e.gif);
        *gifp = t_out.data();
        *gifBytesp = (uint32_t)t_out.size();
#endif
        if (g_log && (emitted % 4000u) == 0u)
            printCounters("progress");
    }

    bool vu1SkipHook(uint32_t pc)
    {
        if (t_skipSeq == 0)
            return false;
        t_skippedPcs.push_back(pc);
        return true;
    }

    void primObserver(const GSPrimitiveBatch &b, uint32_t)
    {
        if (t_verifySeq == 0)
            return;
        for (int i = 0; i < b.vertexCount; ++i)
            t_vuVerts.push_back(b.vertices[i]);
        static thread_local uint64_t n = 0;
        if (g_log && ++n % 40000u == 0u)
            printCounters("progress");
    }
}
