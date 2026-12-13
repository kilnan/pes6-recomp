// pes6-recomp, Windows build: the fast GS renderer (PES6_GS_RENDERER=fast) on Direct3D 12, a port of the Mac's
// gs_fast_metal.mm (session 45 onwards, docs/GS_FAST_RENDERER.md). Same structure and the same decisions: the frame and
// Z buffers being drawn are GPU textures of raw GS pixel values, textures are decoded once into a linear pool, primitives
// are batched into few passes, local memory stays the truth for everything else and is tracked per 8 KiB page.
//
// What differs from Metal:
//  - Metal's framebuffer fetch (the frame/Z attachments read and written in the fragment shader, ordered per pixel by the
//    tile hardware) becomes two rasterizer ordered views (RasterizerOrderedTexture2D<uint>): the same per-pixel ordered
//    read-modify-write, as in the exact renderer's D3D12 device (gs_d3d12_device.cpp). No render targets.
//  - Every buffer the kernels write is a UAV; dependent GPU work is separated by UAV barriers where Metal had
//    memoryBarrierWithScope or a pass boundary.
//  - Completion handlers become callbacks run when the fence passes (poll()); textures that die while the GPU may still
//    use them are released later (Graveyard).
//
// First step (7 December): the fast renderer itself, at internal resolution x1. Not ported yet: PS2X_GS_SCALE (planes,
// fast_mirror, the GPU-composed pictures), the native GPU path (lean pipeline, PES6_NATIVE_GPU/SKIN), our renderer
// (PES6_RENDERER=own), PES6_INTERP, PES6_FINAL/our target, the menus, texture content keys (PES6_TEX_NATIVE), upload
// dedup (PES6_TEX_DEDUP), the stale-page bookkeeping of PES6_GS_NORASTER. The arithmetic of the GS pixel pipeline is the
// exact renderer's (IEEE-strict FXC, the same exact divisions), so the fast picture can be compared with it.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>

#include "runtime/gs/gs_fast_renderer.h"
#include "runtime/ps2_native_hooks.h"
#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/gs_hw_pages.h"
#include "runtime/gs/gs_hw_renderer.h"
#include "runtime/gs/ps2_gs_psmct16.h"
#include "runtime/gs/ps2_gs_psmct32.h"
#include "gs_hw_device.h"
#include "gs_hw_present.h"
#include "gs_hw_shader_common.h"
void pes6RecFrame(const uint8_t *rgba, uint32_t w, uint32_t h); // win_recorder.cpp (PES6_REC)

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

using namespace GSHw;

bool gsFastRendererWanted()
{
    const char *e = std::getenv("PES6_GS_RENDERER");
    if (!e || !*e)
        e = std::getenv("PS2X_GS_RENDERER");
    return e && std::strcmp(e, "fast") == 0;
}

namespace
{
constexpr uint32_t kFastStateWords = 20u;
constexpr uint32_t kSwTexOff = 16u, kSwTexWH = 17u;
constexpr uint32_t kPoolWords = 24u * 1024u * 1024u; // 96 MiB of decoded texels

// Resources are globals (RES_DECL / RES empty). u0 local memory (or a shadow copy of it), u1 the texel pool, u2/u3 two
// target textures (rasterizer ordered in the pixel shader: frame and Z), t0 swizzle tables, t1 vertices, t2 states,
// t3 CLUTs, t4 primitive records, t5 auxiliary (16-bit layout conversion map). b0: 16 words of constants.
const char *kFastHlslPrelude = R"HLSL(
#define INLINE
#define RES_DECL
#define RES
#define linear gs_linear_
#define fma(a, b, c) gs_fma_(a, b, c)
#define GS_TEXEL_FETCH 1
#define GS_FAST_TARGETS 1
#define FAST_FBTEX (1u << 12)
// fma(a, b, -a*b) as the exact error of a float product (Dekker, exact with the IEEE-strict compile)
float gs_fma_(float a, float b, float c)
{
    float ca = 4097.0 * a, cb = 4097.0 * b;
    float ah = ca - (ca - a), al = a - ah;
    float bh = cb - (cb - b), bl = b - bh;
    float p = a * b;
    float e = ((ah * bh - p) + ah * bl + al * bh) + al * bl;
    return (p + c) + e;
}
// correctly rounded float division (HLSL's is within 2.5 ulp; the CPU backend's is exact)
float gs_fdiv(float a, float b)
{
    float q = a / b;
    double r = (double)a - (double)q * (double)b;
    return (float)((double)q + r * (double)(1.0 / b));
}
RWByteAddressBuffer g_vram : register(u0);
RWByteAddressBuffer g_pool : register(u1);
#ifdef GS_PS
RasterizerOrderedTexture2D<uint> g_t0 : register(u2);
RasterizerOrderedTexture2D<uint> g_t1 : register(u3);
#else
RWTexture2D<uint> g_t0 : register(u2);
RWTexture2D<uint> g_t1 : register(u3);
#endif
ByteAddressBuffer g_swz : register(t0);
ByteAddressBuffer g_st : register(t2);
ByteAddressBuffer g_clut : register(t3);
ByteAddressBuffer g_rec : register(t4);
ByteAddressBuffer g_aux : register(t5);
cbuffer FastK : register(b0)
{
    uint4 g_k0;
    uint4 g_k1;
    uint4 g_k2;
    uint4 g_k3;
};
#define K_PSM g_k0.x
#define K_BASE g_k0.y
#define K_BW g_k0.z
#define K_X0 g_k0.w
#define K_Y0 g_k1.x
#define K_W g_k1.y
#define K_H g_k1.z
#define K_OFF g_k1.w
#define K_TW g_k2.y
#define K_TH g_k2.z
static uint g_linOff = 0u;
static uint g_linW = 1u;
static uint g_linH = 1u;
static uint g_fbOn = 0u;
static uint g_fbRaw = 0u;
uint VRAM_LD32(uint i) { return g_vram.Load(i << 2u); }
uint TEX_LD32(uint i) { return g_vram.Load(i << 2u); }
void VRAM_ST32(uint i, uint v) { g_vram.Store(i << 2u, v); }
void VRAM_ST16(uint a, uint v)
{
    uint w = a & ~3u, sh = (a & 2u) * 8u;
    uint o = g_vram.Load(w), prev;
    g_vram.InterlockedXor(w, (o ^ (v << sh)) & (0xFFFFu << sh), prev);
}
void VRAM_ST8(uint a, uint v)
{
    uint w = a & ~3u, sh = (a & 3u) * 8u;
    uint o = g_vram.Load(w), prev;
    g_vram.InterlockedXor(w, (o ^ (v << sh)) & (0xFFu << sh), prev);
}
void VRAM_NIB(uint i, uint sh, uint v)
{
    uint prev;
    g_vram.InterlockedAnd(i << 2u, ~(15u << sh), prev);
    g_vram.InterlockedOr(i << 2u, v << sh, prev);
}
uint SWZ_LD(uint i) { return g_swz.Load(i << 2u); }
uint ST_LD(uint i) { return g_st.Load(i << 2u); }
uint CLUT_LD(uint i) { return g_clut.Load(i << 2u); }
uint STG_LD8(uint i) { return (g_aux.Load(i & ~3u) >> ((i & 3u) * 8u)) & 0xFFu; }
float REC_LD(uint i) { return asfloat(g_rec.Load(i << 2u)); }
uint gs_texel_fetch(int u, int v)
{
    if (g_fbOn != 0u)
        return g_fbRaw;
    uint x = min(uint(max(u, 0)), g_linW - 1u), y = min(uint(max(v, 0)), g_linH - 1u);
    return g_pool.Load((g_linOff + y * g_linW + x) << 2u);
}
)HLSL";

const char *kFastHlslEntry = R"HLSL(
struct GsVertex
{
    float x, y;
    uint st, rec, flatRgba, flatZ, flatFog, pad;
};
StructuredBuffer<GsVertex> g_verts : register(t1);
struct GsVOut
{
    float4 pos : SV_Position;
    nointerpolation uint st : GS_ST;
    nointerpolation uint rec : GS_REC;
    nointerpolation uint flatRgba : GS_RGBA;
    nointerpolation uint flatZ : GS_Z;
    nointerpolation uint flatFog : GS_FOG;
};
// b0: first vertex, 2 / target width, 2 / target height
GsVOut fast_vs(uint vid : SV_VertexID)
{
    GsVertex i = g_verts[vid + g_k0.x];
    GsVOut o;
    o.pos = float4(i.x * asfloat(g_k0.y) - 1.0, 1.0 - i.y * asfloat(g_k0.z), 0.0, 1.0);
    o.st = i.st; o.rec = i.rec; o.flatRgba = i.flatRgba; o.flatZ = i.flatZ; o.flatFog = i.flatFog;
    return o;
}
#ifdef GS_PS
// ---- the native GPU path (gs_fast_metal.mm kLeanEntry: PES6_NATIVE_GPU / PES6_NATIVE_SKIN): native strips and parts drawn
// with the GPU's rasterizer, perspective-correct interpolation and texture unit (the texture expanded once to RGBA8 by
// lean_expand), then the same GS pixel tests, fog, blending and target formats as fast_fs. Not bit-identical to the GS.
struct LeanVertex
{
    float4 pos;
    float4 col;
    float2 uv;
    float z, fog;
    uint st, pad0, pad1, pad2;
};
StructuredBuffer<LeanVertex> g_lean : register(t6);
Texture2D<float4> g_ltex : register(t7);
SamplerState g_lsmp : register(s0);
struct LeanVOut
{
    float4 pos : SV_Position;
    noperspective float4 col : L_COL;
    float2 uv : L_UV;
    noperspective float z : L_Z;
    noperspective float fog : L_FOG;
    nointerpolation uint st : L_ST;
};
// b0: first vertex
LeanVOut lean_vs(uint vid : SV_VertexID)
{
    LeanVertex i = g_lean[vid + g_k0.x];
    LeanVOut o;
    o.pos = i.pos; o.col = i.col; o.uv = i.uv; o.z = i.z; o.fog = i.fog; o.st = i.st;
    return o;
}
// own: the colour comes textured from own_fs (oc, 0..255), else the GS texture function on tsm
void lean_core(LeanVOut i, float4 tsm, bool own, float4 oc)
{
    uint sti = i.st;
    uint flags = ST_LD(sti + GSW_FLAGS);
    uint r = uint(clamp(i.col.x, 0.0, 255.0)), g = uint(clamp(i.col.y, 0.0, 255.0));
    uint b = uint(clamp(i.col.z, 0.0, 255.0)), a = uint(clamp(i.col.w, 0.0, 255.0));
    if (own)
    {
        r = uint(oc.x); g = uint(oc.y); b = uint(oc.z); a = uint(oc.w);
    }
    uint z = uint(max(i.z, 0.0));
    uint fog = uint(clamp(i.fog, 0.0, 255.0));
    uint2 px = uint2(i.pos.xy);
    // (phase C, PES6_RENDERER=...:scene: drawn into our supersampled copy of the target, b0 word 14 set: words 12/13 =
    // GS pixels per pixel of the copy in x and y, float; not integer with the wide copy of PES6_OWN_TARGET)
    int x = int(i.pos.x), y = int(i.pos.y);
    if (g_k3.z != 0u)
    {
        x = int(floor(i.pos.x * asfloat(g_k3.x)));
        y = int(floor(i.pos.y * asfloat(g_k3.y)));
    }
    // the GS scissor (gs_shade tests it before anything else; the hardware rasterizer only clips to the target)
    uint sx = ST_LD(sti + GSW_SCISSORX), sy = ST_LD(sti + GSW_SCISSORY);
    if (x < int(sx & 0xFFFFu) || x > int(sx >> 16u) || y < int(sy & 0xFFFFu) || y > int(sy >> 16u))
        return;
    uint zIn = g_t1[px];
    {
        // the Z test before texturing and the pixel pipeline (LEAN_EARLY_Z: same output, less work)
        uint test0 = ST_LD(sti + GSW_TEST), zpsm0 = (ST_LD(sti + GSW_ZBUF) >> 9u) & 63u, ztst0 = (test0 >> 17u) & 3u;
        if (ztst0 == 0u)
            return;
        if (ztst0 >= 2u)
        {
            uint zc = z, zs0 = zIn;
            if (zpsm0 == 50u || zpsm0 == 58u) { zc = min(zc, 0xFFFFu); zs0 &= 0xFFFFu; }
            else if (zpsm0 == 49u) { zc = min(zc, 0xFFFFFFu); zs0 &= 0xFFFFFFu; }
            if (ztst0 == 2u ? (zc < zs0) : (zc <= zs0))
                return;
        }
    }
    if (!own && (flags & GSF_TME) != 0u)
    {
        float4 t = tsm * 255.0 + 0.5;
        uint tp = gs_pack(uint(t.x), uint(t.y), uint(t.z), uint(t.w));
        uint c = gs_combine(ST_LD(sti + GSW_TEX0A), r, g, b, a, tp);
        r = c & 255u; g = (c >> 8u) & 255u; b = (c >> 16u) & 255u; a = c >> 24u;
    }
    GsPix p = gs_pixel_prepare(sti, x, y, z, r, g, b, a, fog);
    if (!p.live)
        return;
    r = p.r; g = p.g; b = p.b; a = p.a;
    uint fpsm = p.fpsm, test = p.test, fbmsk = p.fbmsk, al = p.al;
    flags = p.flags;
    uint fIn = g_t0[px];
    uint raw = fIn;
    uint fbrgba = raw;
    if (gs_is_16(fpsm)) fbrgba = gs_5551_to_8888(raw & 0xFFFFu);
    else if (fpsm == 1u) fbrgba = (raw & 0xFFFFFFu) | 0x80000000u;
    if (p.date)
    {
        bool datm = ((test >> 15u) & 1u) != 0u;
        if (fpsm == 0u && (((raw >> 31u) & 1u) != 0u) != datm) return;
        if ((fpsm == 2u || fpsm == 10u) && (((raw >> 15u) & 1u) != 0u) != datm) return;
    }
    uint zs = zIn;
    if (p.zpsm == 50u || p.zpsm == 58u) zs &= 0xFFFFu;
    else if (p.zpsm == 49u) zs &= 0xFFFFFFu;
    if (p.ztst >= 2u)
    {
        if (p.ztst == 2u ? (p.z < zs) : (p.z <= zs)) return;
    }
    if (p.wFb)
    {
        bool abe = (flags & GSF_ABE) != 0u;
        if (abe && !(((flags & GSF_PABE) != 0u) && (a & 0x80u) == 0u))
        {
            uint sa = al & 3u, sb = (al >> 2u) & 3u, sc = (al >> 4u) & 3u, sd = (al >> 6u) & 3u, fix = (al >> 8u) & 255u;
            int dr = int(fbrgba & 255u), dg = int((fbrgba >> 8u) & 255u), db = int((fbrgba >> 16u) & 255u);
            int ca = sc == 0u ? int(a) : (sc == 1u ? int(fbrgba >> 24u) : int(fix));
            int ir = int(r), ig = int(g), ib = int(b);
            r = gs_u8((((gs_blend_pick(sa, ir, dr) - gs_blend_pick(sb, ir, dr)) * ca) >> 7) + gs_blend_pick(sd, ir, dr));
            g = gs_u8((((gs_blend_pick(sa, ig, dg) - gs_blend_pick(sb, ig, dg)) * ca) >> 7) + gs_blend_pick(sd, ig, dg));
            b = gs_u8((((gs_blend_pick(sa, ib, db) - gs_blend_pick(sb, ib, db)) * ca) >> 7) + gs_blend_pick(sd, ib, db));
        }
        if (p.wA && (flags & GSF_FBA) != 0u && fpsm != 1u) a |= 0x80u;
        uint pixel = gs_pack(r & 255u, g & 255u, b & 255u, a & 255u);
        if (fbmsk != 0u) pixel = (pixel & ~fbmsk) | (fbrgba & fbmsk);
        if (p.preserveDA) pixel = (pixel & 0xFFFFFFu) | (fbrgba & 0xFF000000u);
        uint fOut;
        if (gs_is_16(fpsm)) fOut = (fIn & 0xFFFF0000u) | gs_8888_to_5551(pixel);
        else if (fpsm == 1u) fOut = (fIn & 0xFF000000u) | (pixel & 0xFFFFFFu);
        else fOut = pixel;
        g_t0[px] = fOut;
    }
    if (p.zWrite)
    {
        uint zOut;
        if (p.zpsm == 50u || p.zpsm == 58u) zOut = (zIn & 0xFFFF0000u) | (p.z & 0xFFFFu);
        else if (p.zpsm == 49u) zOut = (zIn & 0xFF000000u) | (p.z & 0xFFFFFFu);
        else zOut = p.z;
        g_t1[px] = zOut;
    }
}
void lean_fs(LeanVOut i)
{
    // (sampled first, in uniform control flow: the derivatives of the texture coordinates)
    lean_core(i, g_ltex.Sample(g_lsmp, i.uv), false, float4(0.0, 0.0, 0.0, 0.0));
}
// ---- our renderer (gs_fast_own.inl own_vs/own_fs, PES6_RENDERER=own:players): the lit model parts shaded by us, the
// game's light per pixel from the interpolated normal, float colour, mipmapped anisotropic texture; then the same GS
// pixel pipeline as lean_fs on the GS target. t8: the parts' constants (native_skin's), b0 word 15: this part's index.
struct OwnConsts
{
    float4 k28, k29, k30, k31;
    float4 L0, L1, L2, vf23, vf9, vf8, b4, b5, b6, b8, b9, b10;
    float4 uvm0, uvm1, uvm3;
    float k2w, vf1y;
    uint type, kern, uvOn, is_, ie, shadow;
    uint s0, c0, s1, c1;
    float4 view0, view1, view2, view3;
    float4 k1007;
    float4 col;
};
StructuredBuffer<OwnConsts> g_ocst : register(t8);
struct OwnVOut
{
    float4 pos : SV_Position;
    noperspective float4 col : L_COL;
    float2 uv : L_UV;
    noperspective float z : L_Z;
    noperspective float fog : L_FOG;
    nointerpolation uint st : L_ST;
    float3 n : L_N;
};
OwnVOut own_vs(uint vid : SV_VertexID)
{
    LeanVertex i = g_lean[vid + g_k0.x];
    OwnVOut o;
    o.pos = i.pos; o.col = i.col; o.uv = i.uv; o.z = i.z; o.fog = i.fog; o.st = i.st;
    o.n = float3(asfloat(i.pad0), asfloat(i.pad1), asfloat(i.pad2));
    return o;
}
// the colour of one of our fragments before the GS pixel pipeline (0..255, not rounded): the game's light per pixel, then
// the GS texture function in float
float4 own_colour(float4 icol, float3 n, uint sti, float4 tsm)
{
    OwnConsts c = g_ocst[g_k3.w];
    uint flags = ST_LD(sti + GSW_FLAGS);
    float4 col = icol;
    float nl = length(n);
    if (nl > 1e-6)
    {
        float3 N = n / nl;
        float4 d = c.L0 * N.x + c.L1 * N.y + c.L2 * N.z;
        float4 ap = d + c.vf23, bn = d - c.vf23;
        float3 p3 = max(ap.xyz, float3(0.0, 0.0, 0.0)), n3 = min(bn.xyz, float3(0.0, 0.0, 0.0));
        float3 c5 = c.b4.xyz * p3.x + c.b5.xyz * p3.y + c.b6.xyz * p3.z - c.b8.xyz * n3.x - c.b9.xyz * n3.y - c.b10.xyz * n3.z;
        col.xyz = c.vf9.xyz + c5 * c.vf8.xyz;
        col.w = c.type == 3u ? c.vf9.w + ap.w : c.vf1y;
    }
    col = clamp(col, float4(0.0, 0.0, 0.0, 0.0), float4(128.0, 128.0, 128.0, 255.0));
    float4 o = col;
    if ((flags & GSF_TME) != 0u)
    {
        // the GS texture function in float (gs_combine)
        float4 t = tsm * 255.0;
        uint tex0a = ST_LD(sti + GSW_TEX0A);
        bool tcc = ((tex0a >> 26u) & 1u) != 0u;
        uint tfx = (tex0a >> 27u) & 3u;
        if (tfx == 0u)
            o = float4(t.xyz * col.xyz / 128.0, tcc ? t.w * col.w / 128.0 : col.w);
        else if (tfx == 1u)
            o = float4(t.xyz, tcc ? t.w : col.w);
        else
            o = float4(t.xyz * col.xyz / 128.0 + col.w, tfx == 2u ? (tcc ? t.w + col.w : col.w) : (tcc ? t.w : col.w));
    }
    return o;
}
void own_fs(OwnVOut i)
{
    float4 tsm = g_ltex.Sample(g_lsmp, i.uv);
    float4 o = clamp(own_colour(i.col, i.n, i.st, tsm) + 0.5, float4(0.0, 0.0, 0.0, 0.0), float4(255.0, 255.0, 255.0, 255.0));
    LeanVOut l;
    l.pos = i.pos; l.col = i.col; l.uv = i.uv; l.z = i.z; l.fog = i.fog; l.st = i.st;
    lean_core(l, tsm, true, o);
}
// ---- phase 1b (gs_fast_own.inl kOwnEntry2, PES6_RENDERER=own:players:msaa): the players' run in an MSAA pass of its own
// with hardware depth (the GS Z / zdiv, GEQUAL/GREATER as the GS), then composed into the GS target (own_comp).
// b0: word 0 first vertex, 12 zdiv (float bits), 13 Z mask, 15 the part's constants
struct OwnMsOut
{
    float4 pos : SV_Position;
    noperspective float4 col : L_COL;
    float2 uv : L_UV;
    noperspective float fog : L_FOG;
    noperspective float z : L_Z;
    nointerpolation uint st : L_ST;
    float3 n : L_N;
};
OwnMsOut own_ms_vs(uint vid : SV_VertexID)
{
    LeanVertex i = g_lean[vid + g_k0.x];
    OwnMsOut o;
    o.pos = i.pos;
    // after the divide: z / zdiv, linear in screen space as the GS's (+1: never below the depth written)
    o.pos.z = clamp((i.z + 1.0) / asfloat(g_k3.x), 0.0, 1.0) * i.pos.w;
    o.col = i.col; o.uv = i.uv; o.fog = i.fog; o.st = i.st; o.z = i.z;
    o.n = float3(asfloat(i.pad0), asfloat(i.pad1), asfloat(i.pad2));
    return o;
}
bool own_atest(uint test, uint a)
{
    if ((test & 1u) == 0u) return true;
    uint atst = (test >> 1u) & 7u, aref = (test >> 4u) & 255u;
    if (atst == 0u) return false;
    if (atst == 1u) return true;
    if (atst == 2u) return a < aref;
    if (atst == 3u) return a <= aref;
    if (atst == 4u) return a == aref;
    if (atst == 5u) return a >= aref;
    if (atst == 6u) return a > aref;
    return a != aref;
}
struct OwnMsFrag
{
    float4 c : SV_Target0;
    float d : SV_DepthLessEqual;
};
// depth = the GS's integer Z (floor) / zdiv: surfaces drawn over each other with GEQUAL tie exactly as on the GS
OwnMsFrag own_ms_fs(OwnMsOut i)
{
    float4 tsm = g_ltex.Sample(g_lsmp, i.uv);
    uint sti = i.st;
    uint flags = ST_LD(sti + GSW_FLAGS);
    float4 o = clamp(own_colour(i.col, i.n, sti, tsm), float4(0.0, 0.0, 0.0, 0.0), float4(255.0, 255.0, 255.0, 255.0));
    if ((flags & GSF_FGE) != 0u)
    {
        uint fc = ST_LD(sti + GSW_FOGCOL);
        float fg = clamp(i.fog, 0.0, 255.0);
        o.xyz = o.xyz * (fg / 256.0) + float3(float(fc & 255u), float((fc >> 8u) & 255u), float((fc >> 16u) & 255u)) * (255.0 - fg) / 256.0;
    }
    // the alpha test: a failing fragment is not drawn (the GS's other AFAIL modes are not reproduced here)
    if (!own_atest(ST_LD(sti + GSW_TEST), uint(o.w + 0.5)))
        discard;
    OwnMsFrag r;
    // alpha for the blended draws (GS (Cs - Cd) * As + Cd, As = 128 for 1.0); the opaque pipeline ignores it
    r.c = float4(o.xyz / 255.0, clamp(o.w / 128.0, 0.0, 1.0));
    r.d = clamp(floor(max(i.z, 0.0)) / asfloat(g_k3.x), 0.0, 1.0);
    return r;
}
float4 own_tri_vs(uint vid : SV_VertexID) : SV_Position
{
    float2 q = float2(float((vid << 1u) & 2u), float(vid & 2u));
    return float4(q * 2.0 - 1.0, 0.0, 1.0);
}
// the GS Z of the target into the pass's depth (every sample)
float own_zinit_fs(float4 pos : SV_Position) : SV_Depth
{
    uint v = g_t1[uint2(pos.xy)] & g_k3.y;
    return clamp(float(v) / asfloat(g_k3.x), 0.0, 1.0);
}
// gs_fast_metal.mm's fast_fs: shading first (pool reads, unordered), then the ordered read-modify-write of the frame (u2)
// and Z (u3) values; a sprite reading its own pixel (FAST_FBTEX) reads the frame first
void fast_fs(GsVOut i)
{
    uint2 px = uint2(i.pos.xy);
    uint sti = i.st;
    g_linOff = ST_LD(sti + 16u);
    uint wh = ST_LD(sti + 17u);
    g_linW = max(wh & 0xFFFFu, 1u);
    g_linH = max(wh >> 16u, 1u);
    uint fIn = 0u;
    bool fbtex = (ST_LD(sti + GSW_FLAGS) & FAST_FBTEX) != 0u;
    if (fbtex)
    {
        fIn = g_t0[px];
        g_fbOn = 1u;
        g_fbRaw = fIn;
    }
    int x = int(i.pos.x), y = int(i.pos.y);
    GsShaded o = gs_shade(sti, i.rec, x, y, float(x) + 0.5, float(y) + 0.5, i.flatRgba, i.flatZ, i.flatFog);
    if (o.mode != 1u)
        return;
    if (!fbtex)
        fIn = g_t0[px];
    uint zIn = g_t1[px];
    GsPix p = o.pix;
    uint r = p.r, g = p.g, b = p.b, a = p.a;
    uint fpsm = p.fpsm, test = p.test, flags = p.flags, fbmsk = p.fbmsk, al = p.al;
    uint raw = fIn;
    uint fbrgba = raw;
    if (gs_is_16(fpsm)) fbrgba = gs_5551_to_8888(raw & 0xFFFFu);
    else if (fpsm == 1u) fbrgba = (raw & 0xFFFFFFu) | 0x80000000u;
    if (p.date)
    {
        bool datm = ((test >> 15u) & 1u) != 0u;
        if (fpsm == 0u && (((raw >> 31u) & 1u) != 0u) != datm) return;
        if ((fpsm == 2u || fpsm == 10u) && (((raw >> 15u) & 1u) != 0u) != datm) return;
    }
    uint zs = zIn;
    if (p.zpsm == 50u || p.zpsm == 58u) zs &= 0xFFFFu;
    else if (p.zpsm == 49u) zs &= 0xFFFFFFu;
    if (p.ztst >= 2u)
    {
        if (p.ztst == 2u ? (p.z < zs) : (p.z <= zs)) return;
    }
    if (p.wFb)
    {
        bool abe = (flags & GSF_ABE) != 0u;
        if (abe && !(((flags & GSF_PABE) != 0u) && (a & 0x80u) == 0u))
        {
            uint sa = al & 3u, sb = (al >> 2u) & 3u, sc = (al >> 4u) & 3u, sd = (al >> 6u) & 3u, fix = (al >> 8u) & 255u;
            int dr = int(fbrgba & 255u), dg = int((fbrgba >> 8u) & 255u), db = int((fbrgba >> 16u) & 255u);
            int ca = sc == 0u ? int(a) : (sc == 1u ? int(fbrgba >> 24u) : int(fix));
            int ir = int(r), ig = int(g), ib = int(b);
            r = gs_u8((((gs_blend_pick(sa, ir, dr) - gs_blend_pick(sb, ir, dr)) * ca) >> 7) + gs_blend_pick(sd, ir, dr));
            g = gs_u8((((gs_blend_pick(sa, ig, dg) - gs_blend_pick(sb, ig, dg)) * ca) >> 7) + gs_blend_pick(sd, ig, dg));
            b = gs_u8((((gs_blend_pick(sa, ib, db) - gs_blend_pick(sb, ib, db)) * ca) >> 7) + gs_blend_pick(sd, ib, db));
        }
        if (p.wA && (flags & GSF_FBA) != 0u && fpsm != 1u) a |= 0x80u;
        uint pixel = gs_pack(r & 255u, g & 255u, b & 255u, a & 255u);
        if (fbmsk != 0u) pixel = (pixel & ~fbmsk) | (fbrgba & fbmsk);
        if (p.preserveDA) pixel = (pixel & 0xFFFFFFu) | (fbrgba & 0xFF000000u);
        uint fOut;
        if (gs_is_16(fpsm)) fOut = (fIn & 0xFFFF0000u) | gs_8888_to_5551(pixel);
        else if (fpsm == 1u) fOut = (fIn & 0xFF000000u) | (pixel & 0xFFFFFFu);
        else fOut = pixel;
        g_t0[px] = fOut;
    }
    if (p.zWrite)
    {
        uint zOut;
        if (p.zpsm == 50u || p.zpsm == 58u) zOut = (zIn & 0xFFFF0000u) | (p.z & 0xFFFFu);
        else if (p.zpsm == 49u) zOut = (zIn & 0xFF000000u) | (p.z & 0xFFFFFFu);
        else zOut = p.z;
        g_t1[px] = zOut;
    }
}
#else
// target (u2) <- local memory, raw values, (w, h) pixels
[numthreads(16, 16, 1)] void fast_load(uint3 gid : SV_DispatchThreadID)
{
    if (gid.x >= K_W || gid.y >= K_H) return;
    g_t0[gid.xy] = gs_read(K_PSM, K_BASE, K_BW, gid.x, gid.y, false);
}
// a 16-bit target re-read in another 16-bit layout (u2 old -> u3 new) through a 64 x 64 page table (t5, ushort x | y << 6)
[numthreads(16, 16, 1)] void fast_convert(uint3 gid : SV_DispatchThreadID)
{
    if (gid.x >= K_W || gid.y >= K_H) return;
    uint x = gid.x, y = gid.y;
    uint idx = (y & 63u) * 64u + (x & 63u);
    uint e = (g_aux.Load((idx * 2u) & ~3u) >> ((idx & 1u) * 16u)) & 0xFFFFu;
    uint sx = (x & ~63u) + (e & 63u), sy = (y & ~63u) + (e >> 6u);
    g_t1[gid.xy] = g_t0[uint2(sx, sy)];
}
// target (u2) -> local memory, rectangle (x0, y0, w, h)
[numthreads(16, 16, 1)] void fast_store(uint3 gid : SV_DispatchThreadID)
{
    if (gid.x >= K_W || gid.y >= K_H) return;
    uint x = gid.x + K_X0, y = gid.y + K_Y0;
    gs_write(K_PSM, K_BASE, K_BW, x, y, g_t0[uint2(x, y)]);
}
// texture -> linear pool of raw texels at K_OFF
[numthreads(16, 16, 1)] void fast_decode(uint3 gid : SV_DispatchThreadID)
{
    if (gid.x >= K_W || gid.y >= K_H) return;
    g_pool.Store((K_OFF + gid.y * K_W + gid.x) << 2u, gs_read(K_PSM, K_BASE, K_BW, gid.x, gid.y, true));
}
// a texture that is (part of) a live target (u2): texel (u, v) = target pixel (u + x0, v + y0) inside (tw, th), local
// memory outside it
[numthreads(16, 16, 1)] void fast_decode_rt(uint3 gid : SV_DispatchThreadID)
{
    if (gid.x >= K_W || gid.y >= K_H) return;
    uint x = gid.x, y = gid.y;
    uint v;
    if (x + K_X0 < K_TW && y + K_Y0 < K_TH)
    {
        v = g_t0[uint2(x + K_X0, y + K_Y0)];
        if (K_PSM == 1u) v &= 0xFFFFFFu;
    }
    else
        v = gs_read(K_PSM, K_BASE, K_BW, x, y, true);
    g_pool.Store((K_OFF + y * K_W + x) << 2u, v);
}
// the native GPU path: the texture of state K (b0.w), CLUT and TEXA applied, as RGBA8 (u4) for the texture unit
RWTexture2D<unorm float4> g_lout : register(u4);
[numthreads(16, 16, 1)] void lean_expand(uint3 gid : SV_DispatchThreadID)
{
    if (gid.x >= g_k0.y || gid.y >= g_k0.z) return;
    uint stw = g_k0.w;
    g_linOff = ST_LD(stw + 16u);
    uint wh = ST_LD(stw + 17u);
    g_linW = max(wh & 0xFFFFu, 1u);
    g_linH = max(wh >> 16u, 1u);
    GsTexState ts = gs_tex_state(stw);
    uint c = gs_texel(ts, int(gid.x), int(gid.y));
    g_lout[gid.xy] = float4(float(c & 255u), float((c >> 8u) & 255u), float((c >> 16u) & 255u), float(c >> 24u)) / 255.0;
}
// (PES6_RENDERER=own:players:msaa) the resolved players over the GS pixel (colour x coverage, coverage in alpha: the
// samples' mean), their depth (the samples' max) into the GS Z where they cover at least half of the pixel.
// b0 = {w, h, state, zdiv bits}, {samples}
Texture2DMS<float4> g_msc : register(t9);
Texture2DMS<float> g_msd : register(t10);
[numthreads(8, 8, 1)] void own_comp(uint3 gid : SV_DispatchThreadID)
{
    if (gid.x >= g_k0.x || gid.y >= g_k0.y) return;
    uint2 g = gid.xy;
    uint ns = max(g_k1.x, 1u);
    float4 c = float4(0.0, 0.0, 0.0, 0.0);
    float dep = 0.0;
    for (uint k = 0u; k < ns; ++k)
    {
        c += g_msc.Load(int2(g), int(k));
        dep = max(dep, g_msd.Load(int2(g), int(k)));
    }
    c /= float(ns);
    if (c.w <= 0.0) return;
    uint sti = g_k0.z;
    float zdiv = asfloat(g_k0.w);
    uint frame = ST_LD(sti + GSW_FRAME), zbuf = ST_LD(sti + GSW_ZBUF);
    uint fpsm = (frame >> 15u) & 63u, zpsm = (zbuf >> 9u) & 63u;
    uint fIn = g_t0[g];
    uint fb = fIn;
    if (gs_is_16(fpsm)) fb = gs_5551_to_8888(fIn & 0xFFFFu);
    else if (fpsm == 1u) fb = (fIn & 0xFFFFFFu) | 0x80000000u;
    float3 dst = float3(float(fb & 255u), float((fb >> 8u) & 255u), float((fb >> 16u) & 255u));
    float3 rgb = clamp(dst * (1.0 - c.w) + c.xyz * 255.0 + 0.5, float3(0.0, 0.0, 0.0), float3(255.0, 255.0, 255.0));
    uint pixel = gs_pack(uint(rgb.x), uint(rgb.y), uint(rgb.z), fb >> 24u);
    if (gs_is_16(fpsm)) g_t0[g] = (fIn & 0xFFFF0000u) | gs_8888_to_5551(pixel);
    else if (fpsm == 1u) g_t0[g] = (fIn & 0xFF000000u) | (pixel & 0xFFFFFFu);
    else g_t0[g] = pixel;
    if (c.w >= 0.5 && ((zbuf >> 15u) & 1u) == 0u)
    {
        uint zIn = g_t1[g];
        uint z = uint(clamp(dep, 0.0, 1.0) * zdiv);
        if (zpsm == 50u || zpsm == 58u) g_t1[g] = (zIn & 0xFFFF0000u) | min(z, 0xFFFFu);
        else if (zpsm == 49u) g_t1[g] = (zIn & 0xFF000000u) | min(z, 0xFFFFFFu);
        else g_t1[g] = z;
    }
}
// ---- phase C on Direct3D 12 (PES6_RENDERER=...:scene): Metal reads the MSAA attachment in the fragment shader (the GS
// blend against what is underneath, per sample); D3D12 has no such read, so the scene is drawn into a supersampled copy of
// the GS target and Z (u6/u7, scale g_k0.w) with the same ordered read-modify-write as on the target itself (lean_core:
// every GS test, blend and format exactly), seeded from the target, then resolved into it (colour: the samples' mean;
// Z: their max, the nearest). b0 = {w, h, state, scale} (the GS target's size)
RWTexture2D<uint> g_hc : register(u6);
RWTexture2D<uint> g_hz : register(u7);
RWTexture2D<uint> g_rc : register(u8); // the target as the last resolve left it (colour, Z): what changed since is patched in
RWTexture2D<uint> g_rz : register(u9);
RWByteAddressBuffer g_otOut : register(u10);
// b0 = {target w, h, copy w, h}, {mode: 0 seed everything, 1 only the pixels changed since the last resolve; ...}
[numthreads(8, 8, 1)] void scene_seed(uint3 gid : SV_DispatchThreadID)
{
    if (gid.x >= g_k0.z || gid.y >= g_k0.w) return;
    uint2 src = uint2(gid.x * g_k0.x / g_k0.z, gid.y * g_k0.y / g_k0.w);
    uint c = g_t0[src], z = g_t1[src];
    if (g_k1.x == 1u && c == g_rc[src] && z == g_rz[src]) return;
    g_hc[gid.xy] = c;
    g_hz[gid.xy] = z;
}
// b0 = {target w, h, copy w, h}, {state}: the copy's pixels whose GS pixel is this one, averaged
[numthreads(8, 8, 1)] void scene_resolve(uint3 gid : SV_DispatchThreadID)
{
    if (gid.x >= g_k0.x || gid.y >= g_k0.y) return;
    uint2 g = gid.xy;
    uint W = g_k0.x, H = g_k0.y, HW = g_k0.z, HH = g_k0.w;
    uint sti = g_k1.x;
    uint frame = ST_LD(sti + GSW_FRAME), zbuf = ST_LD(sti + GSW_ZBUF);
    uint fpsm = (frame >> 15u) & 63u, zpsm = (zbuf >> 9u) & 63u;
    uint zmask = (zpsm == 50u || zpsm == 58u) ? 0xFFFFu : (zpsm == 49u ? 0xFFFFFFu : 0xFFFFFFFFu);
    uint x0 = (g.x * HW + W - 1u) / W, x1 = ((g.x + 1u) * HW + W - 1u) / W;
    uint y0 = (g.y * HH + H - 1u) / H, y1 = ((g.y + 1u) * HH + H - 1u) / H;
    x1 = max(x1, x0 + 1u);
    y1 = max(y1, y0 + 1u);
    uint4 sum = uint4(0u, 0u, 0u, 0u);
    uint zmax = 0u, n = 0u;
    uint first = g_hc[uint2(x0, y0)];
    bool same = true;
    for (uint yy = y0; yy < y1; ++yy)
        for (uint xx = x0; xx < x1; ++xx)
        {
            uint2 h = uint2(min(xx, HW - 1u), min(yy, HH - 1u));
            uint raw = g_hc[h];
            same = same && raw == first;
            uint fb = raw;
            if (gs_is_16(fpsm)) fb = gs_5551_to_8888(raw & 0xFFFFu);
            sum += uint4(fb & 255u, (fb >> 8u) & 255u, (fb >> 16u) & 255u, fb >> 24u);
            zmax = max(zmax, g_hz[h] & zmask);
            ++n;
        }
    uint fIn = g_t0[g];
    uint fOut = first; // (untouched or fully covered: exactly the samples' value)
    if (!same)
    {
        uint4 q = (sum + n / 2u) / n;
        uint pixel = gs_pack(q.x, q.y, q.z, q.w);
        if (gs_is_16(fpsm)) fOut = (fIn & 0xFFFF0000u) | gs_8888_to_5551(pixel);
        else if (fpsm == 1u) fOut = (fIn & 0xFF000000u) | (pixel & 0xFFFFFFu);
        else fOut = pixel;
    }
    uint zOut = (g_t1[g] & ~zmask) | zmax;
    g_t0[g] = fOut;
    g_t1[g] = zOut;
    g_rc[g] = fOut;
    g_rz[g] = zOut;
}
// (PES6_OWN_TARGET) the copy as RGBA8 for the window, with what was drawn into the target since the last resolve (the
// HUD) taken from the target instead, in the same pass (the copy itself is patched at the next run's start):
// b0 = {target w, h, copy w, copy h, rows, frame psm}
[numthreads(8, 8, 1)] void ot_rgba(uint3 gid : SV_DispatchThreadID)
{
    if (gid.x >= g_k0.z || gid.y >= g_k1.x) return;
    uint2 src = uint2(gid.x * g_k0.x / g_k0.z, gid.y * g_k0.y / g_k0.w);
    uint c = g_t0[src];
    uint raw = (c == g_rc[src] && g_t1[src] == g_rz[src]) ? g_hc[gid.xy] : c;
    uint fb = raw;
    if (gs_is_16(g_k1.y)) fb = gs_5551_to_8888(raw & 0xFFFFu);
    g_otOut.Store(4u * (gid.y * g_k0.z + gid.x), (fb & 0xFFFFFFu) | 0xFF000000u);
}
// (PES6_RENDERER=own) one mip level of a lean texture from the one above (box filter): b0 = {dst w, dst h, src w, src h}
RWTexture2D<unorm float4> g_lmip : register(u5);
[numthreads(8, 8, 1)] void lean_mip(uint3 gid : SV_DispatchThreadID)
{
    if (gid.x >= g_k0.x || gid.y >= g_k0.y) return;
    uint2 s0 = gid.xy * 2u;
    uint2 s1 = min(s0 + 1u, uint2(g_k0.z - 1u, g_k0.w - 1u));
    float4 v = g_lout[s0] + g_lout[uint2(s1.x, s0.y)] + g_lout[uint2(s0.x, s1.y)] + g_lout[s1];
    g_lmip[gid.xy] = v * 0.25;
}
#endif
)HLSL";

// gs_fast_metal.mm's native_skin (PES6_NATIVE_SKIN, docs/NATIVE_PORT.md 2.18; ZCLIP: PORT_STATUS.md 7.5), in HLSL: a model
// part transformed on the GPU from its VU image, one thread per index-list position (three with the z clipper). Plain float.
// Registers: b0 the part's parameters, t0 the resident meshes, t1 the parts' constants, t2 the bone overlays, u0 the output.
const char *kSkinHlsl = R"HLSL(
struct LeanVertex
{
    float4 pos;
    float4 col;
    float2 uv;
    float z, fog;
    uint st, pad0, pad1, pad2;
};
struct SkinConsts
{
    float4 k28, k29, k30, k31;
    float4 L0, L1, L2, vf23, vf9, vf8, b4, b5, b6, b8, b9, b10;
    float4 uvm0, uvm1, uvm3;
    float k2w, vf1y;
    uint type, kern, uvOn, is_, ie, shadow;
    uint s0, c0, s1, c1;
    float4 view0, view1, view2, view3;
    float4 k1007;
    float4 col;
};
cbuffer SkinParams : register(b0)
{
    uint p_img, p_cst, p_out, p_n, p_st, p_ov, p_pad1, p_pad2;
    float p_ofx, p_ofy, p_sx, p_sy;
};
StructuredBuffer<uint4> g_mesh : register(t0);
StructuredBuffer<SkinConsts> g_csts : register(t1);
StructuredBuffer<uint4> g_ovs : register(t2);
RWStructuredBuffer<LeanVertex> g_outv : register(u0);
static SkinConsts c;
// the part's view of its image: the resident mesh, with the part's bone qwords over [s0, s0+c0) and [s1, s1+c1)
uint4 IMG(uint a)
{
    if (a - c.s0 < c.c0) return g_ovs[p_ov + (a - c.s0)];
    if (a - c.s1 < c.c1) return g_ovs[p_ov + c.c0 + (a - c.s1)];
    return g_mesh[p_img + a];
}
LeanVertex zeroVertex()
{
    LeanVertex z;
    z.pos = float4(0.0, 0.0, 0.0, 1.0); z.col = float4(0.0, 0.0, 0.0, 0.0); z.uv = float2(0.0, 0.0); z.z = 0.0; z.fog = 0.0;
    z.st = p_st; z.pad0 = 0u; z.pad1 = 0u; z.pad2 = 0u;
    return z;
}
struct SkinVtx
{
    float x, y;
    uint flags;
    bool ok;
    LeanVertex lv;
};
SkinVtx skin_vertex(uint a)
{
    SkinVtx r;
    r.ok = false; r.x = 0.0; r.y = 0.0; r.flags = 0u;
    r.lv = zeroVertex();
    const uint entriesEnd = IMG(0u).z;
    uint fmt = 0u, e = 0u;
    bool found = false;
    for (uint q = 2u; q + 1u < entriesEnd && q < 1022u && !found; q += 2u)
    {
        uint4 iq = IMG(q);
        if (a >= iq.z && a < iq.w)
        {
            fmt = iq.y; e = q; found = true;
        }
    }
    if (!found || a + 3u >= 1024u)
        return r;
    const uint nb = fmt == 14u ? 1u : ((fmt & 6u) >> 1u) + 1u;
    const int4 pi = asint(IMG(a));
    const int4 ni = asint(IMG(a + 1u));
    const float px = float(pi.x) / 16.0, py = float(pi.y) / 16.0, pz = float(pi.z) / 16.0;
    const float nx = float(ni.x) / 4096.0, ny = float(ni.y) / 4096.0, nz = float(ni.z) / 4096.0;
    float4 P = float4(0.0, 0.0, 0.0, 0.0);
    float3 N = float3(0.0, 0.0, 0.0);
    float shadowAlpha = 0.0;
    const int4 wi = asint(IMG(a + 2u));
    const float wts[4] = {float(wi.x) / 4096.0, float(wi.y) / 4096.0, float(wi.z) / 4096.0, float(wi.w) / 4096.0};
    const uint4 be = IMG(e + 1u);
    for (uint bi = 0u; bi < nb; ++bi)
    {
        const uint ba = be[bi] & 1023u;
        float4 m0 = asfloat(IMG(ba)), m1 = asfloat(IMG(ba + 1u));
        float4 m2 = asfloat(IMG(ba + 2u)), m3 = asfloat(IMG(ba + 3u));
        if (c.shadow != 0u)
        {
            if (bi == 0u)
            {
                const float3 v20 = float3(m0.y, m1.y, m2.y) * c.k1007.x;
                const float w22 = m3.y * c.k1007.x + c.k1007.y;
                shadowAlpha = clamp(w22 + v20.x * px + v20.y * py + v20.z * pz, c.k1007.z, c.k1007.w);
            }
            m0 = c.view0 * m0.x + c.view1 * m0.y + c.view2 * m0.z;
            m1 = c.view0 * m1.x + c.view1 * m1.y + c.view2 * m1.z;
            m2 = c.view0 * m2.x + c.view1 * m2.y + c.view2 * m2.z;
            m3 = c.view0 * m3.x + c.view1 * m3.y + c.view2 * m3.z + c.view3;
        }
        const float4 Pb = m3 + m2 * pz + m1 * py + m0 * px;
        const float3 Nb = (m0 * nx + m1 * ny + m2 * nz).xyz;
        const float w = nb == 1u ? 1.0 : wts[bi];
        P += Pb * w;
        N += Nb * w;
    }
    if (c.shadow == 0u && (c.type == 2u || c.type == 3u))
    {
        r.lv.pad0 = asuint(N.x); r.lv.pad1 = asuint(N.y); r.lv.pad2 = asuint(N.z);
    }
    int u = asint(IMG(a + 3u).x), v = asint(IMG(a + 3u).y);
    if (c.uvOn != 0u)
    {
        const float uf = float(u) / 4096.0, vf = float(v) / 4096.0;
        const float nu = c.uvm3.x + c.uvm1.x * vf + c.uvm0.x * uf;
        const float nv = c.uvm3.y + c.uvm1.y * vf + c.uvm0.y * uf;
        u = int(nu * 4096.0);
        v = int(nv * 4096.0);
    }
    float4 col = float4(0.0, 0.0, 0.0, 0.0);
    if (c.shadow != 0u)
        col = float4(c.col.xyz, float(int(shadowAlpha)));
    else if (c.type == 2u || c.type == 3u)
    {
        const float4 d = c.L0 * N.x + c.L1 * N.y + c.L2 * N.z;
        const float4 ap = d + c.vf23, bn = d - c.vf23;
        const float3 p3 = max(ap.xyz, float3(0.0, 0.0, 0.0)), n3 = min(bn.xyz, float3(0.0, 0.0, 0.0));
        const float3 c5 = c.b4.xyz * p3.x + c.b5.xyz * p3.y + c.b6.xyz * p3.z - c.b8.xyz * n3.x - c.b9.xyz * n3.y - c.b10.xyz * n3.z;
        col.xyz = c.vf9.xyz + c5 * c.vf8.xyz;
        col.w = c.type == 3u ? c.vf9.w + ap.w : c.vf1y;
    }
    else if (fmt >= 8u)
        col = float4(asint(IMG(uint(pi.w) & 1023u)));
    if (!(P.z > 0.0))
        return r;
    const float Q = 1.0 / P.z;
    const float x = c.k29.x + (c.k28.x * P.x) * Q;
    const float y = c.k29.y + (c.k28.y * P.y) * Q;
    const float z = c.k29.z + c.k28.z * Q;
    const float f = clamp(c.k29.w + c.k2w * Q, 0.0, 255.0);
    const float4 cv = c.k31 + c.k30 * P;
    const float aw = abs(cv.w);
    r.flags = (cv.x > aw ? 1u : 0u) | (cv.x < -aw ? 2u : 0u) | (cv.y > aw ? 4u : 0u) | (cv.y < -aw ? 8u : 0u) |
              (cv.z > aw ? 16u : 0u) | (cv.z < -aw ? 32u : 0u);
    r.x = x;
    r.y = y;
    const float X = abs(x) < 30000.0 ? float(int(x * 16.0)) / 16.0 : x, Y = abs(y) < 30000.0 ? float(int(y * 16.0)) / 16.0 : y;
    const int Z = int(z * 16.0) >> 4, F = int(f * 16.0) >> 4;
    const float wv = P.z;
    const float lx = (X - p_ofx) * p_sx - 1.0, ly = 1.0 - (Y - p_ofy) * p_sy;
    r.lv.pos = float4(lx * wv, ly * wv, 0.0, wv);
    const float4 cc = c.shadow != 0u ? col : clamp(col, float4(0.0, 0.0, 0.0, 0.0), float4(128.0, 128.0, 128.0, 255.0));
    r.lv.col = float4(float(int(cc.x)), float(int(cc.y)), float(int(cc.z)), float(int(cc.w)));
    r.lv.uv = float2(float(u) / 4096.0, float(v) / 4096.0);
    r.lv.z = float(max(Z, 0));
    r.lv.fog = float(F);
    r.ok = true;
    return r;
}
struct SkinZ
{
    float4 cv, col, P;
    float2 uv;
};
bool skin_zraw(uint a, out SkinZ r)
{
    r.cv = float4(0.0, 0.0, 0.0, 0.0); r.col = r.cv; r.P = r.cv; r.uv = float2(0.0, 0.0);
    const uint entriesEnd = IMG(0u).z;
    uint fmt = 0u, e = 0u;
    bool found = false;
    for (uint q = 2u; q + 1u < entriesEnd && q < 1022u && !found; q += 2u)
    {
        uint4 iq = IMG(q);
        if (a >= iq.z && a < iq.w)
        {
            fmt = iq.y; e = q; found = true;
        }
    }
    if (!found || a + 3u >= 1024u)
        return false;
    const uint nb = fmt == 14u ? 1u : ((fmt & 6u) >> 1u) + 1u;
    const int4 pi = asint(IMG(a));
    const float px = float(pi.x) / 16.0, py = float(pi.y) / 16.0, pz = float(pi.z) / 16.0;
    const int4 wi = asint(IMG(a + 2u));
    const float wts[4] = {float(wi.x) / 4096.0, float(wi.y) / 4096.0, float(wi.z) / 4096.0, float(wi.w) / 4096.0};
    float4 P = float4(0.0, 0.0, 0.0, 0.0);
    const uint4 be = IMG(e + 1u);
    for (uint bi = 0u; bi < nb; ++bi)
    {
        const uint ba = be[bi] & 1023u;
        const float4 m0 = asfloat(IMG(ba)), m1 = asfloat(IMG(ba + 1u));
        const float4 m2 = asfloat(IMG(ba + 2u)), m3 = asfloat(IMG(ba + 3u));
        P += (m3 + m2 * pz + m1 * py + m0 * px) * (nb == 1u ? 1.0 : wts[bi]);
    }
    int u = asint(IMG(a + 3u).x), v = asint(IMG(a + 3u).y);
    if (c.uvOn != 0u)
    {
        const float uf = float(u) / 4096.0, vf = float(v) / 4096.0;
        u = int((c.uvm3.x + c.uvm1.x * vf + c.uvm0.x * uf) * 4096.0);
        v = int((c.uvm3.y + c.uvm1.y * vf + c.uvm0.y * uf) * 4096.0);
    }
    const float4 col = fmt >= 8u ? float4(asint(IMG(uint(pi.w) & 1023u))) : float4(0.0, 0.0, 0.0, 0.0);
    r.P = P;
    r.cv = c.k31 + c.k30 * P;
    r.col = clamp(col, float4(0.0, 0.0, 0.0, 0.0), float4(128.0, 128.0, 128.0, 255.0));
    r.uv = float2(float(u) / 4096.0, float(v) / 4096.0);
    return true;
}
uint skin_zflags(float4 cv)
{
    const float aw = abs(cv.w);
    return (cv.x > aw ? 1u : 0u) | (cv.x < -aw ? 2u : 0u) | (cv.y > aw ? 4u : 0u) | (cv.y < -aw ? 8u : 0u) |
           (cv.z > aw ? 16u : 0u) | (cv.z < -aw ? 32u : 0u);
}
bool skin_zlean(SkinZ v, out LeanVertex lv, out float x, out float y)
{
    lv = zeroVertex();
    x = 0.0; y = 0.0;
    if (!(v.P.z > 0.0))
        return false;
    const float Q = 1.0 / v.P.z;
    x = c.k29.x + (c.k28.x * v.P.x) * Q;
    y = c.k29.y + (c.k28.y * v.P.y) * Q;
    const float z = c.k29.z + c.k28.z * Q;
    const float f = clamp(c.k29.w + c.k2w * Q, 0.0, 255.0);
    const float X = abs(x) < 30000.0 ? float(int(x * 16.0)) / 16.0 : x, Y = abs(y) < 30000.0 ? float(int(y * 16.0)) / 16.0 : y;
    const int Z = int(z * 16.0) >> 4, F = int(f * 16.0) >> 4;
    const float wv = v.P.z;
    const float lx = (X - p_ofx) * p_sx - 1.0, ly = 1.0 - (Y - p_ofy) * p_sy;
    lv.pos = float4(lx * wv, ly * wv, 0.0, wv);
    const float4 cc = clamp(v.col + 0.5, float4(0.0, 0.0, 0.0, 0.0), float4(128.0, 128.0, 128.0, 255.0));
    lv.col = float4(float(int(cc.x)), float(int(cc.y)), float(int(cc.z)), float(int(cc.w)));
    lv.uv = v.uv;
    lv.z = float(max(Z, 0));
    lv.fog = float(F);
    return true;
}
uint idx(uint q0, uint k) { return IMG(q0 + k / 4u)[k & 3u]; }
void skin_zclip(uint k)
{
    const uint pk = k / 3u, j = k - 3u * pk;
    const uint o = p_out + 3u * k;
    const uint q0 = c.is_;
    bool draw = false;
    LeanVertex t0 = zeroVertex(), t1 = zeroVertex(), t2 = zeroVertex();
    const uint e0 = idx(q0, pk);
    if (pk >= 2u && (e0 & 0x8000u) == 0u)
    {
        const uint e1 = idx(q0, pk - 1u), e2 = idx(q0, pk - 2u);
        SkinZ r[3];
        bool ok = skin_zraw(e0 & 1023u, r[0]);
        ok = skin_zraw(e1 & 1023u, r[1]) && ok;
        ok = skin_zraw(e2 & 1023u, r[2]) && ok;
        const uint f0 = ok ? skin_zflags(r[0].cv) : 0u, f1 = ok ? skin_zflags(r[1].cv) : 0u, f2 = ok ? skin_zflags(r[2].cv) : 0u;
        const bool zcase = ok && (((f0 | f1 | f2) & 48u) != 0u || !(r[0].P.z > 0.0) || !(r[1].P.z > 0.0) || !(r[2].P.z > 0.0));
        if (ok && !zcase)
        {
            if (j == 0u)
            {
                SkinVtx v0 = skin_vertex(e0 & 1023u), v1 = skin_vertex(e1 & 1023u), v2 = skin_vertex(e2 & 1023u);
                draw = v0.ok && v1.ok && v2.ok;
                if (draw)
                {
                    const float ax = v0.x - v1.x, ay = v0.y - v1.y, bx = v1.x - v2.x, by = v1.y - v2.y;
                    const float acc = (pk & 1u) == 0u ? ax * by - bx * ay : bx * ay - ax * by;
                    draw = !(acc < 0.0);
                    t0 = v2.lv; t1 = v1.lv; t2 = v0.lv;
                }
            }
        }
        else if (ok && (f0 & f1 & f2 & 32u) == 0u && (f0 & f1 & f2) == 0u)
        {
            bool go = true;
            if (((f0 | f1 | f2) & 32u) == 0u && r[0].P.z > 0.0 && r[1].P.z > 0.0 && r[2].P.z > 0.0)
            {
                const float Q0 = 1.0 / r[0].P.z, Q1 = 1.0 / r[1].P.z, Q2 = 1.0 / r[2].P.z;
                const float x0 = c.k29.x + (c.k28.x * r[0].P.x) * Q0, y0 = c.k29.y + (c.k28.y * r[0].P.y) * Q0;
                const float x1 = c.k29.x + (c.k28.x * r[1].P.x) * Q1, y1 = c.k29.y + (c.k28.y * r[1].P.y) * Q1;
                const float x2 = c.k29.x + (c.k28.x * r[2].P.x) * Q2, y2 = c.k29.y + (c.k28.y * r[2].P.y) * Q2;
                const float ax = x0 - x1, ay = y0 - y1, bx = x1 - x2, by = y1 - y2;
                const float acc = (pk & 1u) == 0u ? ax * by - bx * ay : bx * ay - ax * by;
                go = !(acc < 0.0);
            }
            if (go)
            {
                SkinZ poly[6], tmp[6];
                uint n = 3u;
                if ((pk & 1u) != 0u) { poly[0] = r[1]; poly[1] = r[2]; }
                else { poly[0] = r[2]; poly[1] = r[1]; }
                poly[2] = r[0];
                for (int pl = 0; pl < 2 && n > 0u; ++pl)
                {
                    const float s = pl == 0 ? -1.0 : 1.0;
                    const uint bit = pl == 0 ? 32u : 16u;
                    uint m = 0u;
                    for (uint i = 0u; i < n; ++i)
                    {
                        const SkinZ A = poly[i], B = poly[(i + 1u) % n];
                        const bool aOut = (skin_zflags(A.cv) & bit) != 0u, bOut = (skin_zflags(B.cv) & bit) != 0u;
                        if (!aOut && m < 6u)
                            tmp[m++] = A;
                        if (aOut != bOut && m < 6u)
                        {
                            const float da = abs(A.cv.z - A.cv.w * s), db = abs(B.cv.z - B.cv.w * s);
                            const float Q = 1.0 / (db + da);
                            SkinZ rr;
                            rr.cv = (B.cv * da + A.cv * db) * Q;
                            rr.col = (B.col * da + A.col * db) * Q;
                            rr.uv = (B.uv * da + A.uv * db) * Q;
                            rr.P = (B.P * da + A.P * db) * Q;
                            tmp[m++] = rr;
                        }
                    }
                    n = m;
                    for (uint i2 = 0u; i2 < n; ++i2)
                        poly[i2] = tmp[i2];
                }
                if (n >= 3u && j + 2u < n)
                {
                    uint ord[6] = {0u, 0u, 0u, 0u, 0u, 0u};
                    uint cnt = 1u, lo = 1u, hi = n - 1u;
                    while (cnt < n)
                    {
                        ord[cnt++] = lo++;
                        if (cnt < n)
                            ord[cnt++] = hi--;
                    }
                    float xa, ya, xb, yb, xc, yc;
                    bool okz = skin_zlean(poly[ord[j]], t0, xa, ya);
                    okz = skin_zlean(poly[ord[j + 1u]], t1, xb, yb) && okz;
                    okz = skin_zlean(poly[ord[j + 2u]], t2, xc, yc) && okz;
                    if (okz)
                    {
                        const float ax = xc - xb, ay = yc - yb, bx = xb - xa, by = yb - ya;
                        const float acc = ((j + 2u) & 1u) == 0u ? ax * by - bx * ay : bx * ay - ax * by;
                        draw = !(acc < 0.0);
                    }
                }
            }
        }
    }
    if (draw)
    {
        g_outv[o] = t0; g_outv[o + 1u] = t1; g_outv[o + 2u] = t2;
    }
    else
    {
        LeanVertex z = zeroVertex();
        g_outv[o] = z; g_outv[o + 1u] = z; g_outv[o + 2u] = z;
    }
}
[numthreads(64, 1, 1)] void native_skin(uint3 tid : SV_DispatchThreadID)
{
    const uint k = tid.x;
    if (k >= p_n) return;
    c = g_csts[p_cst];
    if ((c.kern & 0x10u) != 0u)
    {
        skin_zclip(k);
        return;
    }
    const uint q0 = c.is_;
    const uint e0 = idx(q0, k);
    SkinVtx v0 = skin_vertex(e0 & 1023u);
    const uint o = p_out + 3u * k;
    bool draw = k >= 2u && (e0 & 0x8000u) == 0u && v0.ok;
    SkinVtx v1, v2;
    v1 = v0; v2 = v0;
    if (draw)
    {
        const uint e1 = idx(q0, k - 1u), e2 = idx(q0, k - 2u);
        v1 = skin_vertex(e1 & 1023u);
        v2 = skin_vertex(e2 & 1023u);
        draw = v1.ok && v2.ok && (c.kern == 2u || (v0.flags | v1.flags | v2.flags) == 0u);
        if (draw && c.kern != 0u)
        {
            const float ax = v0.x - v1.x, ay = v0.y - v1.y, bx = v1.x - v2.x, by = v1.y - v2.y;
            const float acc = (k & 1u) == 0u ? ax * by - bx * ay : bx * ay - ax * by;
            if (acc < 0.0)
                draw = false;
        }
    }
    if (draw)
    {
        g_outv[o] = v2.lv; g_outv[o + 1u] = v1.lv; g_outv[o + 2u] = v0.lv;
    }
    else
    {
        LeanVertex z = v0.lv;
        z.pos = float4(0.0, 0.0, 0.0, 1.0);
        g_outv[o] = z; g_outv[o + 1u] = z; g_outv[o + 2u] = z;
    }
}
)HLSL";

template <class T> void release(T *&p)
{
    if (p)
        p->Release();
    p = nullptr;
}

bool envOff(const char *name)
{
    const char *v = std::getenv(name);
    return v && std::strcmp(v, "0") == 0;
}

D3D12_RESOURCE_DESC bufferDesc(size_t bytes, D3D12_RESOURCE_FLAGS flags)
{
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = bytes;
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rd.Flags = flags;
    return rd;
}

struct KParams
{
    uint32_t psm, base, bw, x0, y0, w, h, off, hi, tw, th;
};

uint32_t storagePsm(uint32_t psm)
{
    if (psm == GS_PSM_CT24)
        return GS_PSM_CT32;
    if (psm == GS_PSM_Z24)
        return GS_PSM_Z32;
    return psm;
}

// textures and CPU descriptor slots dropped while queued GPU work may still use them: released once the fence passes
struct Graveyard
{
    std::mutex mx;
    std::vector<std::pair<uint64_t, ID3D12Resource *>> res;
    std::vector<std::pair<uint64_t, uint32_t>> slots;
    std::vector<uint32_t> freeSlots;
    uint32_t nextSlot = 0;
    std::atomic<uint64_t> submitted{0}; // the newest fence value handed to the queue
    void collect(uint64_t done)
    {
        std::lock_guard<std::mutex> lock(mx);
        for (size_t i = 0; i < res.size();)
            if (res[i].first <= done)
            {
                res[i].second->Release();
                res[i] = res.back();
                res.pop_back();
            }
            else
                ++i;
        for (size_t i = 0; i < slots.size();)
            if (slots[i].first <= done)
            {
                freeSlots.push_back(slots[i].second);
                slots[i] = slots.back();
                slots.pop_back();
            }
            else
                ++i;
    }
};

struct GpuTex
{
    ID3D12Resource *res = nullptr;
    uint32_t slot = ~0u;    // its UAV descriptor in the CPU heap
    uint32_t srvSlot = ~0u; // lean textures (RGBA8): their SRV descriptor
    bool readable = false;  // lean textures: expanded, in the pixel-shader-resource state
    std::vector<uint32_t> mipSlots; // (PES6_RENDERER=own) the UAVs of mip levels 1..n-1
    std::shared_ptr<Graveyard> gy;
    ~GpuTex()
    {
        if (!gy)
            return;
        std::lock_guard<std::mutex> lock(gy->mx);
        const uint64_t f = gy->submitted.load();
        if (res)
            gy->res.push_back({f, res});
        if (slot != ~0u)
            gy->slots.push_back({f, slot});
        if (srvSlot != ~0u)
            gy->slots.push_back({f, srvSlot});
        for (uint32_t m : mipSlots)
            if (m != ~0u)
                gy->slots.push_back({f, m});
    }
};
using GpuTexP = std::shared_ptr<GpuTex>;

struct Target
{
    uint32_t bp = 0, bw = 1, psm = 0, w = 0, h = 0;
    GpuTexP tex;
    PageSet pages;
    bool dirty = false;
    uint32_t dx0 = ~0u, dy0 = ~0u, dx1 = 0, dy1 = 0;
    uint64_t version = 0;
};
using TargetP = std::shared_ptr<Target>;

struct TexEntry
{
    uint32_t off = 0, w = 0, h = 0;
    PageSet pages;
    std::shared_ptr<Target> src;
    uint64_t ver = 0;
    uint64_t gen = 0; // unique per decode (the native GPU path keeps expanded RGBA8 copies by it)
    // PES6_TEX_NATIVE: gen is the texels' content (bit 63 set) and the decode into the pool is made only when something
    // reads the pool (ensureDecoded)
    bool decPending = false;
    KParams dk{};
};

struct Op
{
    enum Kind { Load, Store, Decode, DecodeRT, Draw, Snapshot, Convert, Expand, Skin } kind;
    TargetP t, z;
    GpuTexP zTex;
    KParams k{};
    uint32_t vStart = 0, vCount = 0;
    bool shadow = false;
    // native GPU path: lean = a Draw with the lean pipeline (vertices in m_lean, or the skin output with skinOut);
    // Expand: k.off = state, into ltex; Skin: native_skin (k: x0 mesh, y0 constants, off output, h count, w state, tw overlay)
    bool lean = false, skinOut = false;
    bool own = false;     // (PES6_RENDERER=own) a skin Draw with own_fs; ownCst = its constants' index
    bool ownMs = false;   // ... drawn in the MSAA pass (phase 1b); ownSt = its state
    uint32_t ownCst = 0, ownSt = 0;
    GpuTexP ltex;
    uint32_t smp = 0;
    float sk[4] = {0, 0, 0, 0}; // Skin: ofx, ofy, sx, sy
};
struct LeanVertex
{
    float pos[4];
    float col[4];
    float uv[2];
    float z, fog;
    uint32_t st, pad[3];
};
static_assert(sizeof(LeanVertex) == 64, "LeanVertex");

// an upload-heap buffer kept mapped (system memory read by the GPU on this UMA machine)
struct UpBuf
{
    ID3D12Resource *res = nullptr;
    uint8_t *ptr = nullptr;
    size_t size = 0;
};
struct BufPool
{
    std::mutex mutex;
    std::vector<UpBuf> free;
    UpBuf take(ID3D12Device *dev, size_t n)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            size_t best = free.size();
            for (size_t i = 0; i < free.size(); ++i)
                if (free[i].size >= n && (best == free.size() || free[i].size < free[best].size))
                    best = i;
            if (best != free.size())
            {
                UpBuf b = free[best];
                free[best] = free.back();
                free.pop_back();
                return b;
            }
        }
        size_t cap = 65536;
        while (cap < n)
            cap *= 2;
        UpBuf b;
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_UPLOAD};
        D3D12_RESOURCE_DESC rd = bufferDesc(cap, D3D12_RESOURCE_FLAG_NONE);
        if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                __uuidof(ID3D12Resource), reinterpret_cast<void **>(&b.res))))
        {
            std::fprintf(stderr, "[gs:fast] upload buffer of %zu bytes failed\n", cap);
            return b;
        }
        void *p = nullptr;
        const D3D12_RANGE none{0, 0};
        b.res->Map(0, &none, &p);
        b.ptr = static_cast<uint8_t *>(p);
        b.size = cap;
        return b;
    }
    void give(const UpBuf &b)
    {
        if (!b.res)
            return;
        std::lock_guard<std::mutex> lock(mutex);
        if (free.size() < 48u)
            free.push_back(b);
        else
            b.res->Release();
    }
    ~BufPool()
    {
        for (UpBuf &b : free)
            b.res->Release();
    }
};

class D3D12FastRenderer final : public GSFastRenderer
{
public:
    bool init()
    {
        IDXGIFactory4 *factory = nullptr;
        if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory4), reinterpret_cast<void **>(&factory))))
            return false;
        IDXGIAdapter1 *adapter = nullptr;
        for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i)
        {
            DXGI_ADAPTER_DESC1 d;
            adapter->GetDesc1(&d);
            if (!(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
                SUCCEEDED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device3), reinterpret_cast<void **>(&m_dev))))
            {
                WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, m_adapterName, sizeof(m_adapterName), nullptr, nullptr);
                break;
            }
            release(adapter);
        }
        release(adapter);
        release(factory);
        if (!m_dev)
        {
            std::fprintf(stderr, "[gs:fast] no hardware D3D12 device (ID3D12Device3)\n");
            return false;
        }
        D3D12_FEATURE_DATA_D3D12_OPTIONS opt{};
        m_dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &opt, sizeof(opt));
        if (!opt.ROVsSupported || !opt.DoublePrecisionFloatShaderOps)
        {
            std::fprintf(stderr, "[gs:fast] %s lacks rasterizer ordered views or double precision\n", m_adapterName);
            return false;
        }
        const std::vector<uint32_t> swz = GSHwRenderer::BuildSwizzleTables();
        m_swz = m_bufPool->take(m_dev, swz.size() * 4u);
        if (!m_swz.res)
            return false;
        std::memcpy(m_swz.ptr, swz.data(), swz.size() * 4u);
        {
            D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
            D3D12_RESOURCE_DESC rd = bufferDesc(size_t(kPoolWords) * 4u, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            if (FAILED(m_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                      __uuidof(ID3D12Resource), reinterpret_cast<void **>(&m_pool))))
            {
                std::fprintf(stderr, "[gs:fast] texel pool allocation failed\n");
                return false;
            }
        }
        std::string defines = GSHwRenderer::ShaderDefines();
        defines += "INLINE uint GS_SWZ_OFF(RES_DECL uint psm)\n{\n";
        for (uint32_t psm = 0; psm < 64u; ++psm)
            if (swz[psm] != 0u)
                defines += "    if (psm == " + std::to_string(psm) + "u) return " + std::to_string(swz[psm]) + "u;\n";
        defines += "    return 0u;\n}\n";
        {
            // native port phase 4 step 3 (PES6_NATIVE_GPU): the lean pipeline for native strips (=all: emulated triangles too)
            const char *g = std::getenv("PES6_NATIVE_GPU");
            m_leanOn = g && *g && std::strcmp(g, "0") != 0 && std::strcmp(g, "off") != 0;
            m_leanAll = m_leanOn && std::strcmp(g, "all") == 0;
            const char *rr = std::getenv("PES6_RENDERER");
            m_ownOn = m_leanOn && rr && std::strncmp(rr, "own", 3) == 0;
            m_ownMsOn = m_ownOn && std::strstr(rr, "msaa") != nullptr;
            m_sceneOn = m_ownOn && std::strstr(rr, "scene") != nullptr;
            if (const char *ss = std::getenv("PES6_SCENE_SCALE"))
                m_sceneS = std::max(1, std::min(4, std::atoi(ss)));
            {
                const char *ot = std::getenv("PES6_OWN_TARGET"), *wd = std::getenv("PES6_WIDE");
                m_otOn = m_sceneOn && ot && *ot && std::strcmp(ot, "0") != 0;
                m_otWide = m_otOn && wd && *wd && std::strcmp(wd, "0") != 0;
                if (const char *a = std::getenv("PES6_WIDE_ASPECT"))
                {
                    int aw = 0, ah = 0;
                    if (std::sscanf(a, "%d:%d", &aw, &ah) == 2 && aw > 0 && ah > 0)
                        m_otAspect = double(aw) / double(ah);
                    else if (std::atof(a) > 1.0)
                        m_otAspect = std::atof(a);
                }
            }
            if (const char *ms = std::getenv("PES6_OT_MSAA"))
                m_ownSamples = std::atoi(ms) == 2 ? 2u : std::atoi(ms) == 8 ? 8u : 4u;
            if (m_ownOn)
            {
                // the mip kernel reads RGBA8 through a UAV (typed UAV loads of R8G8B8A8_UNORM)
                D3D12_FEATURE_DATA_FORMAT_SUPPORT fs{DXGI_FORMAT_R8G8B8A8_UNORM};
                m_ownMips = SUCCEEDED(m_dev->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &fs, sizeof fs)) &&
                            (fs.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD) != 0;
            }
        }
        if (!buildPipelines(defines))
            return false;

        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(m_dev->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), reinterpret_cast<void **>(&m_queue))) ||
            FAILED(m_dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), reinterpret_cast<void **>(&m_fence))))
            return false;
        m_event = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        D3D12_DESCRIPTOR_HEAP_DESC cpuHeap{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kCpuSlots, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
        D3D12_DESCRIPTOR_HEAP_DESC gpuHeap{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kRingSlots, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
        if (FAILED(m_dev->CreateDescriptorHeap(&cpuHeap, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void **>(&m_cpuHeap))) ||
            FAILED(m_dev->CreateDescriptorHeap(&gpuHeap, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void **>(&m_gpuHeap))))
        {
            std::fprintf(stderr, "[gs:fast] descriptor heaps failed\n");
            return false;
        }
        m_descSize = m_dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        if (m_leanOn)
        {
            // the lean pipeline's 8 samplers: nearest/linear x repeat/clamp in s x repeat/clamp in t (leanSampler)
            // (8..11: our renderer's, anisotropic over the mips, repeat/clamp in s x repeat/clamp in t)
            D3D12_DESCRIPTOR_HEAP_DESC sh{D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, 12, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
            if (FAILED(m_dev->CreateDescriptorHeap(&sh, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void **>(&m_smpHeap))))
            {
                std::fprintf(stderr, "[gs:fast] sampler heap failed: native GPU path off\n");
                m_leanOn = m_leanAll = false;
            }
            else
            {
                m_smpSize = m_dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
                for (uint32_t i = 0; i < 12u; ++i)
                {
                    D3D12_SAMPLER_DESC sd{};
                    sd.Filter = (i & 4u) ? D3D12_FILTER_MIN_MAG_MIP_LINEAR : D3D12_FILTER_MIN_MAG_MIP_POINT;
                    if (i >= 8u)
                    {
                        sd.Filter = D3D12_FILTER_ANISOTROPIC;
                        sd.MaxAnisotropy = 8;
                    }
                    sd.AddressU = (i & 2u) ? D3D12_TEXTURE_ADDRESS_MODE_CLAMP : D3D12_TEXTURE_ADDRESS_MODE_WRAP;
                    sd.AddressV = (i & 1u) ? D3D12_TEXTURE_ADDRESS_MODE_CLAMP : D3D12_TEXTURE_ADDRESS_MODE_WRAP;
                    sd.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
                    sd.MaxLOD = i >= 8u ? D3D12_FLOAT32_MAX : 0.0f;
                    sd.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
                    D3D12_CPU_DESCRIPTOR_HANDLE hd = m_smpHeap->GetCPUDescriptorHandleForHeapStart();
                    hd.ptr += size_t(i) * m_smpSize;
                    m_dev->CreateSampler(&sd, hd);
                }
                std::fprintf(stderr, "[gs:fast] native strips drawn by the GPU directly (PES6_NATIVE_GPU%s, not bit-exact)\n",
                             m_leanAll ? "=all" : "");
            }
        }
        m_stats = std::getenv("PS2X_GS_FASTSTATS") != nullptr;
        std::fprintf(stderr, "[gs:fast] fast GS renderer (Direct3D 12 port) on %s, internal resolution x1\n", m_adapterName);
        return true;
    }

    ~D3D12FastRenderer() override
    {
        {
            std::lock_guard<std::recursive_mutex> lock(m_mutex);
            submit(true);
            waitFence(m_fenceValue);
            poll();
            m_targets.clear();
            m_textures.clear();
            m_scratch.clear();
            m_ops.clear();
            m_leanTex.clear();
            m_leanFree.clear();
            m_leanDummy.reset();
        }
        m_gy->collect(~0ull);
        for (Cmd &c : m_cmds)
        {
            release(c.list);
            release(c.alloc);
        }
        for (auto &sh : m_shadows)
        {
            release(sh->res);
            release(sh->heap);
            if (sh->mem)
                VirtualFree(sh->mem, 0, MEM_RELEASE);
        }
        for (Snap &s : m_snap)
            release(s.buf);
        release(m_convMap.res);
        m_bufPool->give(m_swz);
        for (ID3D12PipelineState *&p : m_kernels)
            release(p);
        release(m_pso);
        release(m_leanPso);
        release(m_kExpand);
        release(m_ownPso);
        release(m_kMip);
        release(m_ownZInitPso);
        release(m_kOwnComp);
        release(m_kSceneSeed);
        release(m_kSceneResolve);
        release(m_kOtRgba);
        release(m_otOut);
        for (auto &r : m_otRb)
            release(r.res);
        for (auto &a : m_ownMsPso)
            for (auto &b : a)
                for (auto &c : b)
                    release(c);
        release(m_rtvHeap);
        release(m_dsvHeap);
        release(m_kSkin);
        release(m_smpHeap);
        m_bufPool->give(m_meshBuf);
        m_leanTex.clear();
        m_leanDummy.reset();
        for (auto &b : m_skinOutBufs)
            release(b.res);
        release(m_rootSig);
        release(m_pool);
        release(m_vramRes);
        release(m_vramHeap);
        release(m_cpuHeap);
        release(m_gpuHeap);
        release(m_fence);
        release(m_queue);
        release(m_dev);
        if (m_event)
            CloseHandle(m_event);
    }

    uint64_t GpuNanoseconds() const override { return 0u; }

    void Initialize(uint8_t *vram, uint32_t vramSize) override
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        submit(true);
        m_vramPtr = vram;
        m_vramSize = vramSize;
        m_cpu->SetDebugHooks(false);
        m_cpu->Initialize(vram, vramSize);
        release(m_vramRes);
        release(m_vramHeap);
        if (vram)
        {
            // as the exact device: local memory comes from VirtualAlloc (ps2_memory.cpp) and is wrapped without a copy
            if (FAILED(m_dev->OpenExistingHeapFromAddress(vram, __uuidof(ID3D12Heap), reinterpret_cast<void **>(&m_vramHeap))))
                std::fprintf(stderr, "[gs:fast] cannot wrap GS local memory at %p (it must come from VirtualAlloc)\n", vram);
            else
            {
                D3D12_RESOURCE_DESC rd = bufferDesc(vramSize, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS | D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER);
                if (FAILED(m_dev->CreatePlacedResource(m_vramHeap, 0, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, __uuidof(ID3D12Resource),
                                                       reinterpret_cast<void **>(&m_vramRes))))
                    std::fprintf(stderr, "[gs:fast] placed buffer over GS local memory failed\n");
            }
        }
        dropAll();
    }

    void Reset() override
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        storeAll();
        submit(true);
        dropAll();
        m_cpu->Reset();
        m_clutDirty = true;
    }

    // ------------------------------------------------------------------------------------------- drawing
    void Submit(const GSPrimitiveBatch &batch) override
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        if (batch.vertexCount == 0u || !m_vramRes)
            return;
        // PES6_NATIVE_GPU=all: sprites as two triangles (texel at the pixel's corner, as the GS: half a pixel back)
        if (m_leanAll && batch.vertexCount == 2u && batch.state.prim.type == GS_PRIM_SPRITE && !(m_fbTexOn && batch.state.prim.tme && readsOwnPixel(batch)))
        {
            GSDrawState s2 = batch.state;
            s2.prim.type = GS_PRIM_TRIANGLE;
            s2.prim.fst = 0;
            if (leanEligible(s2))
            {
                const GSVertex &a = batch.vertices[0], &c = batch.vertices[1];
                const float tw = float(1u << std::min<uint32_t>(s2.context.tex0.tw, 10u));
                const float th = float(1u << std::min<uint32_t>(s2.context.tex0.th, 10u));
                float s0, t0, s1, t1;
                if (batch.state.prim.fst)
                {
                    s0 = float(a.u) / (16.0f * tw); t0 = float(a.v) / (16.0f * th);
                    s1 = float(c.u) / (16.0f * tw); t1 = float(c.v) / (16.0f * th);
                }
                else
                {
                    const float qa = a.q != 0.0f ? a.q : 1.0f, qc = c.q != 0.0f ? c.q : 1.0f;
                    s0 = a.s / qa; t0 = a.t / qa; s1 = c.s / qc; t1 = c.t / qc;
                }
                const float dx = c.x - a.x, dy = c.y - a.y;
                if (dx != 0.0f && dy != 0.0f)
                {
                    const float shift = -0.5f;
                    const float ds = (s1 - s0) / dx * shift, dt = (t1 - t0) / dy * shift;
                    s0 -= ds; s1 -= ds; t0 -= dt; t1 -= dt;
                    GSVertex q[6];
                    auto corner = [&](GSVertex &o, float x, float y, float ss, float tt) {
                        o = c;
                        o.x = x; o.y = y; o.s = ss; o.t = tt; o.q = 1.0f;
                    };
                    corner(q[0], a.x, a.y, s0, t0);
                    corner(q[1], c.x, a.y, s1, t0);
                    corner(q[2], a.x, c.y, s0, t1);
                    corner(q[3], c.x, a.y, s1, t0);
                    corner(q[4], c.x, c.y, s1, t1);
                    corner(q[5], a.x, c.y, s0, t1);
                    ++m_statLeanSprites;
                    drawLean(s2, q, 2u);
                    if (m_lean.size() > 600000u || m_vertices.size() > 600000u)
                        submit(false);
                    return;
                }
            }
        }
        // PES6_NATIVE_GPU=all: the emulated triangles too (docs/NATIVE_PORT.md 2.10)
        if (m_leanAll && batch.vertexCount == 3u &&
            (batch.state.prim.type == GS_PRIM_TRIANGLE || batch.state.prim.type == GS_PRIM_TRISTRIP || batch.state.prim.type == GS_PRIM_TRIFAN) &&
            leanEligible(batch.state))
        {
            drawLean(batch.state, batch.vertices.data(), 1u);
            if (m_lean.size() > 600000u || m_vertices.size() > 600000u)
                submit(false);
            return;
        }
        draw(batch);
        if (m_vertices.size() > 600000u)
            submit(false);
    }

    void SubmitStrip(const GSDrawState &state, const GSVertex *tris, uint32_t count) override
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        if (!m_vramRes)
            return;
        ++m_statStrips;
        if (m_leanOn && leanEligible(state))
        {
            drawLean(state, tris, count);
            if (m_lean.size() > 600000u || m_vertices.size() > 600000u)
                submit(false);
            return;
        }
        GSPrimitiveBatch b{};
        b.vertexCount = 3;
        b.state = state;
        for (uint32_t i = 0; i < count; ++i)
        {
            b.vertices[0] = tris[3 * i];
            b.vertices[1] = tris[3 * i + 1];
            b.vertices[2] = tris[3 * i + 2];
            draw(b);
            if (m_vertices.size() > 600000u)
                submit(false);
        }
    }

    struct Prep
    {
        TargetP ft, zt;
        uint32_t stIndex = 0, kind = 0;
        const TexEntry *te = nullptr;
    };
    // pes6-recomp (2.18): a model part the GPU transforms (native_skin) and draws with the lean pipeline. The rectangle
    // for the target bookkeeping is the scissor inside the frame buffer (the vertices are not known on the CPU).
    void SubmitSkin(const GSDrawState &state, const Ps2xNativeSkin &job) override
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        if (!m_vramRes || !m_leanOn || !m_kSkin || !job.image || job.count == 0u || job.constBytes < kSkinConstBytes)
        {
            ++m_statSkinDropped;
            return;
        }
        // the mesh: resident (a slot of 1024 qwords in m_meshBuf, an upload buffer), uploaded once per key
        uint32_t slot;
        auto mit = m_meshSlot.find(job.meshKey);
        if (mit != m_meshSlot.end())
            slot = mit->second;
        else
        {
            if (!m_meshBuf.res || m_meshSlot.size() >= kMeshSlots)
            {
                // full: start over once the GPU is done with every slot
                submit(true);
                m_meshSlot.clear();
                if (!m_meshBuf.res)
                    m_meshBuf = m_bufPool->take(m_dev, size_t(kMeshSlots) * 16384u);
                if (!m_meshBuf.res)
                    return;
            }
            slot = static_cast<uint32_t>(m_meshSlot.size());
            std::memcpy(m_meshBuf.ptr + size_t(slot) * 16384u, job.image, 16384u);
            m_meshSlot[job.meshKey] = slot;
            ++m_statSkinUploads;
        }
        const GSContext &ctx = state.context;
        const uint32_t fbw = std::max<uint32_t>(ctx.frame.fbw, 1u);
        uint32_t x0 = ctx.scissor.x0, y0 = ctx.scissor.y0;
        uint32_t x1 = std::min<uint32_t>(ctx.scissor.x1, fbw * 64u - 1u), y1 = std::min<uint32_t>(ctx.scissor.y1, 1023u);
        auto it = m_targets.find(std::make_tuple(uint32_t(ctx.frame.fbp << 5), fbw, uint32_t(ctx.frame.psm)));
        if (it != m_targets.end())
            y1 = std::min<uint32_t>(y1, it->second->h - 1u);
        if (x1 < x0 || y1 < y0)
            return;
        GSPrimitiveBatch b{};
        b.vertexCount = 3;
        b.state = state;
        Prep pr;
        prepare(b, x0, y0, x1, y1, pr);
        GpuTexP ltex;
        uint32_t smp = 0;
        leanTexture(state, pr, ltex, smp);
        Op sk{Op::Skin};
        sk.k.x0 = slot * 1024u;
        sk.k.tw = static_cast<uint32_t>(m_skinOv.size() / 4u);
        m_skinOv.insert(m_skinOv.end(), job.overlay, job.overlay + size_t(job.overlayQwords) * 4u);
        sk.k.y0 = static_cast<uint32_t>(m_skinCst.size() / kSkinConstBytes);
        sk.k.off = m_skinOutVerts;
        sk.k.h = job.count;
        sk.k.w = pr.stIndex;
        sk.sk[0] = float(ctx.xyoffset.ofx >> 4);
        sk.sk[1] = float(ctx.xyoffset.ofy >> 4);
        sk.sk[2] = 2.0f / float(pr.ft->w);
        sk.sk[3] = 2.0f / float(pr.ft->h);
        m_skinCst.insert(m_skinCst.end(), job.consts, job.consts + kSkinConstBytes);
        m_ops.push_back(sk);
        Op op{Op::Draw};
        op.lean = true;
        op.skinOut = true;
        op.t = pr.ft;
        op.z = pr.zt;
        op.zTex = pr.zt ? pr.zt->tex : scratchZ(pr.ft->w, pr.ft->h);
        op.vStart = m_skinOutVerts;
        op.vCount = 3u * job.count;
        op.ltex = ltex;
        op.smp = smp;
        op.ownSt = pr.stIndex;
        if (m_ownOn)
        {
            // our renderer (3.1): lit parts (players, ball), not their shadows
            uint32_t type = 0, shadow = 0;
            std::memcpy(&type, job.consts + 312, 4);
            std::memcpy(&shadow, job.consts + 332, 4);
            if ((type == 2u || type == 3u) && shadow == 0u)
            {
                op.own = true;
                op.ownMs = m_ownMsOn && !m_sceneOn;
                op.ownCst = sk.k.y0;
                op.ownSt = pr.stIndex;
                op.smp = 8u | ((static_cast<uint32_t>(ctx.clamp & 3u) & 1u) << 1) | (static_cast<uint32_t>((ctx.clamp >> 2) & 3u) & 1u);
                ++m_statOwn;
            }
        }
        m_ops.push_back(op);
        m_skinOutVerts += 3u * job.count;
        ++m_statSkinParts;
        m_statPrims += job.count;
        if (m_skinOutVerts > 600000u)
            submit(false);
    }
    static constexpr uint32_t kSkinConstBytes = 19u * 16u + 12u * 4u + 6u * 16u; // SkinConsts (448 bytes)
    static constexpr uint32_t kMeshSlots = 1024u;

    // ---- native GPU path (PES6_NATIVE_GPU, docs/NATIVE_PORT.md 2.9; x1 only: no drawn-texture planes) ----
    bool leanEligible(const GSDrawState &st)
    {
        const GSContext &c = st.context;
        const bool wide = m_leanAll;
        bool ok = (st.prim.type == GS_PRIM_TRISTRIP || st.prim.type == GS_PRIM_TRIANGLE) && (!st.prim.fst || wide) &&
                  ((c.test >> 14) & 1u) == 0u &&
                  (c.frame.psm == 0u || c.frame.psm == 1u || (wide && (c.frame.psm == 2u || c.frame.psm == 10u)));
        if (ok && st.prim.tme)
        {
            const uint32_t wms = static_cast<uint32_t>(c.clamp & 3u), wmt = static_cast<uint32_t>((c.clamp >> 2) & 3u);
            ok = wms <= 1u && wmt <= 1u;
        }
        if (!ok)
        {
            ++m_statLeanFallback;
            const uint32_t why = !(st.prim.type == GS_PRIM_TRISTRIP || st.prim.type == GS_PRIM_TRIANGLE) ? 0u
                                 : (st.prim.fst && !wide) ? 1u : ((c.test >> 14) & 1u) ? 2u
                                 : !(c.frame.psm == 0u || c.frame.psm == 1u || (wide && (c.frame.psm == 2u || c.frame.psm == 10u))) ? 3u : 4u;
            ++m_statFbWhy[why];
        }
        return ok;
    }
    // the sampler heap's index: linear * 4 + clamp s * 2 + clamp t
    static uint32_t leanSampler(bool linear, uint32_t wms, uint32_t wmt) { return (linear ? 4u : 0u) | ((wms & 1u) << 1) | (wmt & 1u); }

    void drawLean(const GSDrawState &st, const GSVertex *tris, uint32_t count)
    {
        GSPrimitiveBatch b{};
        b.vertexCount = 3;
        b.state = st;
        thread_local std::vector<uint32_t> keep;
        keep.clear();
        uint32_t ux0 = ~0u, uy0 = ~0u, ux1 = 0u, uy1 = 0u;
        for (uint32_t i = 0; i < count; ++i)
        {
            b.vertices[0] = tris[3 * i];
            b.vertices[1] = tris[3 * i + 1];
            b.vertices[2] = tris[3 * i + 2];
            uint32_t x0, y0, x1, y1;
            if (!primitiveRect(b, x0, y0, x1, y1))
                continue;
            ux0 = std::min(ux0, x0);
            uy0 = std::min(uy0, y0);
            ux1 = std::max(ux1, x1);
            uy1 = std::max(uy1, y1);
            keep.push_back(i);
        }
        if (keep.empty())
            return;
        m_statPrims += keep.size();
        m_statLeanTris += keep.size();
        ++m_statLeanStrips;
        b.vertices[0] = tris[3 * keep[0]];
        b.vertices[1] = tris[3 * keep[0] + 1];
        b.vertices[2] = tris[3 * keep[0] + 2];
        Prep pr;
        prepare(b, ux0, uy0, ux1, uy1, pr);
        const GSContext &ctx = st.context;
        GpuTexP ltex;
        uint32_t smp = 0;
        leanTexture(st, pr, ltex, smp);
        const float sx = 2.0f / float(pr.ft->w), sy = 2.0f / float(pr.ft->h);
        const float ofx = float(ctx.xyoffset.ofx >> 4), ofy = float(ctx.xyoffset.ofy >> 4);
        const uint32_t vStart = static_cast<uint32_t>(m_lean.size());
        for (uint32_t i : keep)
            for (int k = 0; k < 3; ++k)
            {
                const GSVertex &v = tris[3 * i + k];
                LeanVertex lv{};
                const float q = st.prim.fst ? 1.0f : (v.q != 0.0f ? v.q : 1.0f);
                const float wv = 1.0f / q;
                const float nx = (v.x - ofx) * sx - 1.0f, ny = 1.0f - (v.y - ofy) * sy;
                lv.pos[0] = nx * wv;
                lv.pos[1] = ny * wv;
                lv.pos[2] = 0.0f;
                lv.pos[3] = wv;
                lv.col[0] = v.r;
                lv.col[1] = v.g;
                lv.col[2] = v.b;
                lv.col[3] = v.a;
                if (st.prim.fst)
                {
                    lv.uv[0] = float(v.u) / (16.0f * float(1u << std::min<uint32_t>(ctx.tex0.tw, 10u)));
                    lv.uv[1] = float(v.v) / (16.0f * float(1u << std::min<uint32_t>(ctx.tex0.th, 10u)));
                }
                else
                {
                    lv.uv[0] = v.s / q;
                    lv.uv[1] = v.t / q;
                }
                lv.z = static_cast<float>(v.z);
                lv.fog = v.fog;
                lv.st = pr.stIndex;
                m_lean.push_back(lv);
            }
        Op op{Op::Draw};
        op.lean = true;
        op.t = pr.ft;
        op.z = pr.zt;
        op.zTex = pr.zt ? pr.zt->tex : scratchZ(pr.ft->w, pr.ft->h);
        op.vStart = vStart;
        op.vCount = static_cast<uint32_t>(m_lean.size()) - vStart;
        op.ltex = ltex;
        op.smp = smp;
        if (!m_ops.empty())
        {
            // the same targets, texture and sampler as the previous lean draw: one draw call (the state is per vertex)
            Op &bk = m_ops.back();
            if (bk.kind == Op::Draw && bk.lean && !bk.skinOut && bk.t == op.t && bk.zTex == op.zTex && bk.ltex == op.ltex &&
                bk.smp == op.smp && bk.vStart + bk.vCount == vStart)
            {
                bk.vCount += op.vCount;
                return;
            }
        }
        m_ops.push_back(op);
    }

    // the lean pipeline's texture and sampler for a prepared draw (drawLean, SubmitSkin)
    void leanTexture(const GSDrawState &st, const Prep &pr, GpuTexP &ltexOut, uint32_t &smpOut)
    {
        const GSContext &ctx = st.context;
        GpuTexP ltex;
        uint32_t smp = leanSampler(false, 0u, 0u);
        if (st.prim.tme && pr.te)
        {
            const uint32_t *w = &m_states[pr.stIndex];
            const bool pal = isPalettedPsm(ctx.tex0.psm);
            const bool byContent = (pr.te->gen >> 63) != 0u;
            const LeanKey key{pr.te->gen, byContent ? (w[GSW_TEX0A] & ~0xFFFFFu) : w[GSW_TEX0A], w[GSW_TEX0B], w[GSW_TEXA],
                              pal ? clutHash(w[GSW_CLUT]) : 0u, byContent ? w[GSW_CLAMP0] : 0u, byContent ? w[GSW_CLAMP1] : 0u,
                              byContent ? w[GSW_TEXWH] : 0u};
            auto it = m_leanTex.find(key);
            if (it != m_leanTex.end())
            {
                ltex = it->second.tex;
                it->second.used = m_submitsAll;
            }
            else
            {
                ensureDecoded(pr.te);
                ltex = newLeanTexture(pr.te->w, pr.te->h, false);
                if (ltex && ltex->res)
                {
                    Op op{Op::Expand};
                    op.k.off = pr.stIndex;
                    op.k.w = pr.te->w;
                    op.k.h = pr.te->h;
                    op.ltex = ltex;
                    m_ops.push_back(op);
                    m_leanTex[key] = LeanTex{ltex, m_submitsAll, size_t(pr.te->w) * pr.te->h * 4u, pr.te->w, pr.te->h};
                    m_leanBytes += size_t(pr.te->w) * pr.te->h * 4u;
                    ++m_statExpands;
                }
                else
                    ltex.reset();
            }
            const bool linear = st.linearFilter || gsHwForceBilinear();
            smp = leanSampler(linear, static_cast<uint32_t>(ctx.clamp & 3u), static_cast<uint32_t>((ctx.clamp >> 2) & 3u));
        }
        if (!ltex)
        {
            if (!m_leanDummy)
                m_leanDummy = newLeanTexture(1u, 1u, true);
            ltex = m_leanDummy;
        }
        ltexOut = ltex;
        smpOut = smp;
    }
    uint64_t clutHash(uint32_t ver)
    {
        uint64_t h = 1469598103934665603ull;
        if (size_t(ver) + 1024u <= m_clut.size())
            for (uint32_t i = 0; i < 1024u; i += 2u)
                h = (h ^ m_clut[ver + i]) * 1099511628211ull;
        return h;
    }

    void LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut) override
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        const bool sixteen = tex0.cpsm == GS_PSM_CT16 || tex0.cpsm == GS_PSM_CT16S;
        const bool thirtyTwo = tex0.cpsm == GS_PSM_CT32 || tex0.cpsm == GS_PSM_CT24;
        if (!isPalettedPsm(tex0.psm) || tex0.cld == 0u || tex0.cld > 5u)
            return;
        if ((tex0.cld == 4u && m_cbp[0] == tex0.cbp) || (tex0.cld == 5u && m_cbp[1] == tex0.cbp))
            return;
        if (tex0.cld == 2u || tex0.cld == 4u)
            m_cbp[0] = tex0.cbp;
        else if (tex0.cld == 3u || tex0.cld == 5u)
            m_cbp[1] = tex0.cbp;
        if (!sixteen && !thirtyTwo)
        {
            m_cpu->LoadClut(tex0, texclut);
            return;
        }
        PageSet pages;
        addClutPages(pages, tex0, texclut);
        cpuReads(pages);
        m_cpu->LoadClut(tex0, texclut);
        m_clutDirty = true;
    }

    void BeginTransfer(const GSTransferCommand &c) override
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        const auto &b = c.bitbltbuf;
        if (c.direction == 0u || c.direction == 2u)
        {
            m_transferDst = rectPages(b.dbp, b.dbw, b.dpsm, c.trxpos.dsax, c.trxpos.dsay, c.trxpos.dsax + c.trxreg.rrw - 1u,
                                      c.trxpos.dsay + c.trxreg.rrh - 1u);
            if (c.direction == 2u)
            {
                PageSet all;
                all.set();
                cpuReads(all);
            }
            cpuWrites(m_transferDst);
            m_cpu->BeginTransfer(c);
            wrote(m_transferDst);
        }
        else
        {
            PageSet all;
            all.set();
            cpuReads(all);
            m_cpu->BeginTransfer(c);
        }
    }

    void UploadImage(const uint8_t *data, uint32_t sizeBytes) override
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        cpuWrites(m_transferDst);
        m_cpu->UploadImage(data, sizeBytes);
        wrote(m_transferDst);
    }

    void Flush() override
    {
        if (gsHwAsyncPresentationOn())
            return;
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        submit(false);
    }
    void TextureFlush() override {}
    void Sync(GSSyncReason reason) override
    {
        if (reason == GSSyncReason::Presentation && gsHwAsyncPresentationOn())
            return;
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        submit(reason != GSSyncReason::Finish);
    }

    PresentationFrame Present(const GSPresentationRequest &request) override
    {
        if (m_otOn)
        {
            // PES6_OWN_TARGET: the window shows our picture while frames keep coming from our target (menus, movies:
            // the GS picture)
            // (by time: the publishes arrive in the renderer's completion callbacks, not in step with these calls)
            ++m_presents;
            const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
            if (now - m_otLastPubMs.load() > 250 && gsHwScale() > 1u)
            {
                gsHwSetScale(1u);
                if (m_otToggles++ < 20)
                    std::fprintf(stderr, "[own:target] window back to the GS picture\n");
            }
        }
        thread_local std::vector<uint8_t> snapshot;
        // PES6_OT_SKIP_GS=1 (opt-in): while the window shows our picture, the GS picture is not converted on the CPU (it
        // is not drawn then); the displayed pages are still written back / read (that is what hands our picture over),
        // and the last GS picture is returned again
        static const bool skipGs = [] { const char *e = std::getenv("PES6_OT_SKIP_GS"); return e && e[0] == '1'; }();
        const bool skip = skipGs && m_otOn && gsHwScale() > 1u && m_lastPresent.width != 0u;
        if (gsHwAsyncPresentationOn() && m_vramPtr)
        {
            // session 46: queue the write-backs of the displayed buffers and a GPU copy of local memory behind the work
            // so far (only if the game thread is not inside the renderer), then show the newest completed copy
            if (m_mutex.try_lock())
            {
                if (m_vramRes)
                    queueSnapshot(request);
                m_mutex.unlock();
            }
            else
                ++m_statSnapLocked;
            poll();
            if (skip)
            {
                ++m_statPresentSkipped;
                return m_lastPresent;
            }
            const int slot = m_snapLatest.load(std::memory_order_acquire);
            if (slot >= 0)
            {
                ++m_statSnapShown;
                GSPresentationRequest req;
                {
                    std::lock_guard<std::mutex> lock(m_snapMutex);
                    req = m_snapReq[slot];
                    m_snapReading = slot;
                }
                thread_local GSCpuBackend asyncPresenter;
                asyncPresenter.SetDebugHooks(false);
                asyncPresenter.Initialize(const_cast<uint8_t *>(m_snap[slot].ptr), m_vramSize);
                PresentationFrame f = asyncPresenter.PresentInPlace(req);
                {
                    std::lock_guard<std::mutex> lock(m_snapMutex);
                    m_snapReading = -1;
                }
                if (skipGs && m_otOn)
                    m_lastPresent = f;
                return f;
            }
        }
        {
            std::lock_guard<std::recursive_mutex> lock(m_mutex);
            if (!m_vramPtr)
                return {};
            cpuReads(presentationPages(request));
            if (!skip)
                snapshot.assign(m_vramPtr, m_vramPtr + m_vramSize);
        }
        if (skip)
        {
            ++m_statPresentSkipped;
            return m_lastPresent;
        }
        thread_local GSCpuBackend presenter;
        presenter.SetDebugHooks(false);
        presenter.Initialize(snapshot.data(), static_cast<uint32_t>(snapshot.size()));
        PresentationFrame f = presenter.Present(request);
        if (skipGs && m_otOn)
            m_lastPresent = f;
        return f;
    }

    bool ClearFramebuffer(const GSContext &ctx, uint32_t rgba) override
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        PageSet all;
        all.set();
        cpuWrites(all);
        const bool r = m_cpu->ClearFramebuffer(ctx, rgba);
        wrote(all);
        return r;
    }
    uint32_t ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes) override
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        return m_cpu->ConsumeLocalToHostBytes(dst, maxBytes);
    }
    uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        auto *self = const_cast<D3D12FastRenderer *>(this);
        self->storeAll();
        self->submit(true);
        return m_cpu->ReadVram(psm, base, bw, x, y);
    }
    void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        const PageSet p = rectPages(base, bw, psm, x, y, x, y);
        cpuWrites(p);
        m_cpu->WriteVram(psm, base, bw, x, y, value);
        wrote(p);
    }
    void SnapshotVram(std::vector<uint8_t> &out) const override
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        auto *self = const_cast<D3D12FastRenderer *>(this);
        self->storeAll();
        self->submit(true);
        m_cpu->SnapshotVram(out);
    }
    GSTransferSnapshot GetTransferSnapshot() const override
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        return m_cpu->GetTransferSnapshot();
    }
    bool SaveClutState(std::vector<uint8_t> &out) const override
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        return m_cpu->SaveClutState(out);
    }
    void RestoreClutState(const uint8_t *data, size_t size) override
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        m_cpu->RestoreClutState(data, size);
        if (size >= kClutStateBytes)
            std::memcpy(m_cbp, data + 1536u, 8u);
        m_clutDirty = true;
    }
    std::shared_ptr<void> SaveState() const override
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        auto *self = const_cast<D3D12FastRenderer *>(this);
        self->storeAll();
        self->submit(true);
        return m_cpu->SaveState();
    }
    void DropForRestore() override
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        submit(true);
        dropAll();
    }
    bool LoadState(const std::shared_ptr<void> &state) override
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        dropAll();
        if (!m_cpu->LoadState(state))
            return false;
        std::vector<uint8_t> clut;
        if (m_cpu->SaveClutState(clut) && clut.size() >= kClutStateBytes)
            std::memcpy(m_cbp, clut.data() + 1536u, 8u);
        m_clutDirty = true;
        return true;
    }

private:
    // ------------------------------------------------------------------------------------------- D3D12 plumbing
    struct Cmd
    {
        ID3D12CommandAllocator *alloc = nullptr;
        ID3D12GraphicsCommandList *list = nullptr;
        uint64_t fence = 0;
    };
    struct Shadow
    {
        void *mem = nullptr;
        ID3D12Heap *heap = nullptr;
        ID3D12Resource *res = nullptr;
        std::atomic<bool> busy{false};
    };
    struct Snap
    {
        ID3D12Resource *buf = nullptr;
        const uint8_t *ptr = nullptr;
    };
    struct Done
    {
        uint64_t fence;
        std::function<void()> fn;
    };
    struct Inflight
    {
        uint64_t fence;
        PageSet all, write;
    };

    static constexpr UINT kCpuSlots = 16384u, kRingSlots = 262144u;
    enum Kernel { KLoad, KConvert, KStore, KDecode, KDecodeRT, KCount };

    static bool compileCached(const std::string &src, const char *entry, const char *target, UINT flags, std::vector<char> &out)
    {
        uint64_t h = 1469598103934665603ull;
        auto mix = [&](const void *p, size_t n)
        {
            for (size_t i = 0; i < n; ++i)
                h = (h ^ static_cast<const uint8_t *>(p)[i]) * 1099511628211ull;
        };
        mix(src.data(), src.size());
        mix(entry, std::strlen(entry));
        mix(target, std::strlen(target));
        mix(&flags, sizeof(flags));
        std::string dir;
        if (const char *c = std::getenv("PS2X_GS_D3D12_CACHE"))
            dir = std::strcmp(c, "0") == 0 ? "" : c;
        else if (const char *la = std::getenv("LOCALAPPDATA"))
        {
            dir = std::string(la) + "\\pes6-recomp";
            CreateDirectoryA(dir.c_str(), nullptr);
        }
        char name[64];
        std::snprintf(name, sizeof(name), "\\gs_fast_%016llx.cso", static_cast<unsigned long long>(h));
        const std::string path = dir.empty() ? std::string() : dir + name;
        if (!path.empty())
            if (FILE *f = std::fopen(path.c_str(), "rb"))
            {
                std::fseek(f, 0, SEEK_END);
                const long n = std::ftell(f);
                std::fseek(f, 0, SEEK_SET);
                out.resize(n > 0 ? static_cast<size_t>(n) : 0u);
                const bool ok = n > 0 && std::fread(out.data(), 1, out.size(), f) == out.size();
                std::fclose(f);
                if (ok)
                    return true;
            }
        const auto t0 = std::chrono::steady_clock::now();
        ID3DBlob *code = nullptr, *err = nullptr;
        if (FAILED(D3DCompile(src.data(), src.size(), "gs_fast.hlsl", nullptr, nullptr, entry, target, flags, 0, &code, &err)))
        {
            std::fprintf(stderr, "[gs:fast] shader %s compile failed:\n%s\n", entry, err ? static_cast<const char *>(err->GetBufferPointer()) : "?");
            release(err);
            return false;
        }
        release(err);
        const char *p = static_cast<const char *>(code->GetBufferPointer());
        out.assign(p, p + code->GetBufferSize());
        release(code);
        std::fprintf(stderr, "[gs:fast] shader %s compiled in %.1f s (kept for the next start)\n", entry,
                     std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
        if (!path.empty())
        {
            const std::string tmp = path + ".tmp";
            if (FILE *f = std::fopen(tmp.c_str(), "wb"))
            {
                const bool ok = std::fwrite(out.data(), 1, out.size(), f) == out.size();
                std::fclose(f);
                if (!ok || !MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
                    DeleteFileA(tmp.c_str());
            }
        }
        return true;
    }

    // the common shader's float divisions through gs_fdiv, as the exact device (gs_d3d12_device.cpp)
    static std::string exactDivisions()
    {
        static const char *const kDiv[][2] = {
            {"(spy - y0) / spanY", "gs_fdiv(spy - y0, spanY)"},
            {"(spx - x0) / spanX", "gs_fdiv(spx - x0, spanX)"},
            {"1.0 / (abs(iq) > 1.0e-8 ? iq : 1.0)", "gs_fdiv(1.0, (abs(iq) > 1.0e-8 ? iq : 1.0))"},
            {"(texUf / texW)", "gs_fdiv(texUf, texW)"},
            {"(texVf / texH)", "gs_fdiv(texVf, texH)"},
        };
        std::string s = kGSHwShaderCommon;
        for (const auto &d : kDiv)
        {
            const size_t at = s.find(d[0]);
            if (at == std::string::npos)
            {
                std::fprintf(stderr, "[gs:fast] shader: division \"%s\" not found (gs_hw_shader_common.h changed?)\n", d[0]);
                continue;
            }
            s.replace(at, std::strlen(d[0]), d[1]);
        }
        return s;
    }

    bool buildPipelines(const std::string &defines)
    {
        const std::string body = defines + exactDivisions() + kFastHlslEntry;
        const std::string srcCs = std::string(kFastHlslPrelude) + body;
        const std::string srcPs = std::string("#define GS_PS 1\n") + kFastHlslPrelude + body;
        if (const char *dump = std::getenv("PS2X_GS_D3D12_DUMP"))
            if (FILE *f = std::fopen(dump, "wb"))
            {
                std::fwrite(srcPs.data(), 1, srcPs.size(), f);
                std::fclose(f);
            }
        const UINT flags = D3DCOMPILE_IEEE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
        std::vector<char> vs, ps;
        if (!compileCached(srcPs, "fast_vs", "vs_5_1", flags, vs) || !compileCached(srcPs, "fast_fs", "ps_5_1", flags, ps))
            return false;

        D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 2, 2, 0, 0};
        D3D12_DESCRIPTOR_RANGE rSrv{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 7, 0, 0};
        D3D12_DESCRIPTOR_RANGE rSmp{D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 1, 0, 0, 0};
        D3D12_DESCRIPTOR_RANGE rOut{D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 4, 0, 0};
        D3D12_DESCRIPTOR_RANGE rMip{D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 5, 0, 0};
        D3D12_DESCRIPTOR_RANGE rMs{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 9, 0, 0};
        D3D12_DESCRIPTOR_RANGE rHi{D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 4, 6, 0, 0};
        D3D12_ROOT_PARAMETER p[19]{};
        p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        p[0].Constants.Num32BitValues = 16;
        for (int i = 1; i <= 2; ++i)
        {
            p[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
            p[i].Descriptor.ShaderRegister = static_cast<UINT>(i - 1);
        }
        for (int i = 3; i <= 8; ++i)
        {
            p[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
            p[i].Descriptor.ShaderRegister = static_cast<UINT>(i - 3);
        }
        p[9].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p[9].DescriptorTable.NumDescriptorRanges = 1;
        p[9].DescriptorTable.pDescriptorRanges = &range;
        p[10].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        p[10].Descriptor.ShaderRegister = 6;
        const D3D12_DESCRIPTOR_RANGE *tables[3] = {&rSrv, &rSmp, &rOut};
        for (int i = 0; i < 3; ++i)
        {
            p[11 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            p[11 + i].DescriptorTable.NumDescriptorRanges = 1;
            p[11 + i].DescriptorTable.pDescriptorRanges = tables[i];
        }
        p[14].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        p[14].Descriptor.ShaderRegister = 8;
        p[15].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p[15].DescriptorTable.NumDescriptorRanges = 1;
        p[15].DescriptorTable.pDescriptorRanges = &rMip;
        p[16].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p[16].DescriptorTable.NumDescriptorRanges = 1;
        p[16].DescriptorTable.pDescriptorRanges = &rMs;
        p[17].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p[17].DescriptorTable.NumDescriptorRanges = 1;
        p[17].DescriptorTable.pDescriptorRanges = &rHi;
        p[18].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        p[18].Descriptor.ShaderRegister = 10;
        D3D12_ROOT_SIGNATURE_DESC rsd{19, p, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        ID3DBlob *rsb = nullptr, *err = nullptr;
        if (FAILED(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &rsb, &err)) ||
            FAILED(m_dev->CreateRootSignature(0, rsb->GetBufferPointer(), rsb->GetBufferSize(), __uuidof(ID3D12RootSignature),
                                              reinterpret_cast<void **>(&m_rootSig))))
        {
            std::fprintf(stderr, "[gs:fast] root signature failed: %s\n", err ? static_cast<const char *>(err->GetBufferPointer()) : "?");
            release(err);
            release(rsb);
            return false;
        }
        release(rsb);

        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = m_rootSig;
        pd.VS = {vs.data(), vs.size()};
        pd.PS = {ps.data(), ps.size()};
        pd.BlendState.RenderTarget[0].RenderTargetWriteMask = 0;
        pd.SampleMask = 0xFFFFFFFFu;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pd.RasterizerState.DepthClipEnable = TRUE;
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.SampleDesc.Count = 1;
        if (FAILED(m_dev->CreateGraphicsPipelineState(&pd, __uuidof(ID3D12PipelineState), reinterpret_cast<void **>(&m_pso))))
        {
            std::fprintf(stderr, "[gs:fast] graphics pipeline failed\n");
            return false;
        }
        static const char *const names[KCount] = {"fast_load", "fast_convert", "fast_store", "fast_decode", "fast_decode_rt"};
        for (int k = 0; k < KCount; ++k)
        {
            std::vector<char> cs;
            if (!compileCached(srcCs, names[k], "cs_5_1", flags, cs))
                return false;
            D3D12_COMPUTE_PIPELINE_STATE_DESC cd{};
            cd.pRootSignature = m_rootSig;
            cd.CS = {cs.data(), cs.size()};
            if (FAILED(m_dev->CreateComputePipelineState(&cd, __uuidof(ID3D12PipelineState), reinterpret_cast<void **>(&m_kernels[k]))))
            {
                std::fprintf(stderr, "[gs:fast] kernel %s failed\n", names[k]);
                return false;
            }
        }
        if (m_leanOn)
        {
            // the native GPU path: lean_vs/lean_fs, lean_expand, native_skin
            std::vector<char> lvs, lps, xcs, scs;
            bool ok = compileCached(srcPs, "lean_vs", "vs_5_1", flags, lvs) && compileCached(srcPs, "lean_fs", "ps_5_1", flags, lps) &&
                      compileCached(srcCs, "lean_expand", "cs_5_1", flags, xcs) &&
                      compileCached(kSkinHlsl, "native_skin", "cs_5_1", D3DCOMPILE_OPTIMIZATION_LEVEL3, scs);
            if (ok)
            {
                D3D12_GRAPHICS_PIPELINE_STATE_DESC lp = pd;
                lp.VS = {lvs.data(), lvs.size()};
                lp.PS = {lps.data(), lps.size()};
                ok = SUCCEEDED(m_dev->CreateGraphicsPipelineState(&lp, __uuidof(ID3D12PipelineState), reinterpret_cast<void **>(&m_leanPso)));
                D3D12_COMPUTE_PIPELINE_STATE_DESC cd{};
                cd.pRootSignature = m_rootSig;
                cd.CS = {xcs.data(), xcs.size()};
                ok = ok && SUCCEEDED(m_dev->CreateComputePipelineState(&cd, __uuidof(ID3D12PipelineState), reinterpret_cast<void **>(&m_kExpand)));
                cd.CS = {scs.data(), scs.size()};
                ok = ok && SUCCEEDED(m_dev->CreateComputePipelineState(&cd, __uuidof(ID3D12PipelineState), reinterpret_cast<void **>(&m_kSkin)));
            }
            if (!ok)
            {
                std::fprintf(stderr, "[gs:fast] native GPU pipeline failed: native strips emulated\n");
                m_leanOn = m_leanAll = false;
            }
        }
        if (m_leanOn && m_ownOn)
        {
            // our renderer (PES6_RENDERER=own:players): own_vs/own_fs, lean_mip
            std::vector<char> ovs, ops, mcs;
            bool ok = compileCached(srcPs, "own_vs", "vs_5_1", flags, ovs) && compileCached(srcPs, "own_fs", "ps_5_1", flags, ops);
            if (ok)
            {
                D3D12_GRAPHICS_PIPELINE_STATE_DESC op = pd;
                op.VS = {ovs.data(), ovs.size()};
                op.PS = {ops.data(), ops.size()};
                ok = SUCCEEDED(m_dev->CreateGraphicsPipelineState(&op, __uuidof(ID3D12PipelineState), reinterpret_cast<void **>(&m_ownPso)));
            }
            if (ok && m_ownMips)
            {
                D3D12_COMPUTE_PIPELINE_STATE_DESC cd{};
                cd.pRootSignature = m_rootSig;
                m_ownMips = compileCached(srcCs, "lean_mip", "cs_5_1", flags, mcs);
                cd.CS = {mcs.data(), mcs.size()};
                m_ownMips = m_ownMips && SUCCEEDED(m_dev->CreateComputePipelineState(&cd, __uuidof(ID3D12PipelineState), reinterpret_cast<void **>(&m_kMip)));
            }
            if (!ok)
                m_ownOn = false;
            if (ok && m_ownMsOn)
            {
                // phase 1b: own_ms_vs/own_ms_fs into the MSAA pass (PSOs per blend and Z test, made when first used), own_zinit_fs, own_comp
                std::vector<char> tvs, zps, ccs;
                m_ownMsOn = compileCached(srcPs, "own_ms_vs", "vs_5_1", flags, m_ownMsVs) && compileCached(srcPs, "own_ms_fs", "ps_5_1", flags, m_ownMsPs) &&
                            compileCached(srcPs, "own_tri_vs", "vs_5_1", flags, tvs) && compileCached(srcPs, "own_zinit_fs", "ps_5_1", flags, zps) &&
                            compileCached(srcCs, "own_comp", "cs_5_1", flags, ccs);
                if (m_ownMsOn)
                {
                    D3D12_GRAPHICS_PIPELINE_STATE_DESC zp = pd;
                    zp.VS = {tvs.data(), tvs.size()};
                    zp.PS = {zps.data(), zps.size()};
                    zp.NumRenderTargets = 1;
                    zp.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
                    zp.DSVFormat = DXGI_FORMAT_D32_FLOAT;
                    zp.SampleDesc.Count = m_ownSamples;
                    zp.DepthStencilState.DepthEnable = TRUE;
                    zp.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
                    zp.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
                    m_ownMsBase = zp;
                    m_ownMsOn = SUCCEEDED(m_dev->CreateGraphicsPipelineState(&zp, __uuidof(ID3D12PipelineState), reinterpret_cast<void **>(&m_ownZInitPso)));
                    D3D12_COMPUTE_PIPELINE_STATE_DESC cd{};
                    cd.pRootSignature = m_rootSig;
                    cd.CS = {ccs.data(), ccs.size()};
                    m_ownMsOn = m_ownMsOn && SUCCEEDED(m_dev->CreateComputePipelineState(&cd, __uuidof(ID3D12PipelineState), reinterpret_cast<void **>(&m_kOwnComp)));
                    D3D12_DESCRIPTOR_HEAP_DESC rh{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
                    D3D12_DESCRIPTOR_HEAP_DESC dh{D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
                    m_ownMsOn = m_ownMsOn && SUCCEEDED(m_dev->CreateDescriptorHeap(&rh, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void **>(&m_rtvHeap))) &&
                                SUCCEEDED(m_dev->CreateDescriptorHeap(&dh, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void **>(&m_dsvHeap)));
                }
            }
            if (ok && m_sceneOn)
            {
                std::vector<char> scs, rcs;
                D3D12_COMPUTE_PIPELINE_STATE_DESC cd{};
                cd.pRootSignature = m_rootSig;
                m_sceneOn = compileCached(srcCs, "scene_seed", "cs_5_1", flags, scs) && compileCached(srcCs, "scene_resolve", "cs_5_1", flags, rcs);
                cd.CS = {scs.data(), scs.size()};
                m_sceneOn = m_sceneOn && SUCCEEDED(m_dev->CreateComputePipelineState(&cd, __uuidof(ID3D12PipelineState), reinterpret_cast<void **>(&m_kSceneSeed)));
                cd.CS = {rcs.data(), rcs.size()};
                m_sceneOn = m_sceneOn && SUCCEEDED(m_dev->CreateComputePipelineState(&cd, __uuidof(ID3D12PipelineState), reinterpret_cast<void **>(&m_kSceneResolve)));
                if (m_sceneOn && m_otOn)
                {
                    std::vector<char> ocs;
                    cd.CS = {nullptr, 0};
                    m_otOn = compileCached(srcCs, "ot_rgba", "cs_5_1", flags, ocs);
                    cd.CS = {ocs.data(), ocs.size()};
                    m_otOn = m_otOn && SUCCEEDED(m_dev->CreateComputePipelineState(&cd, __uuidof(ID3D12PipelineState), reinterpret_cast<void **>(&m_kOtRgba)));
                    std::fprintf(stderr, "[own:target] our scene target for the window (PES6_OWN_TARGET%s): %s\n", m_otWide ? " + PES6_WIDE" : "",
                                 m_otOn ? "on" : "failed");
                }
                std::fprintf(stderr, "[gs:fast] the 3D scene in our supersampled pass (PES6_RENDERER=...:scene, %ux%u samples): %s\n", m_sceneS, m_sceneS,
                             m_sceneOn ? "on" : "failed");
            }
            std::fprintf(stderr, "[gs:fast] our renderer for the players (PES6_RENDERER=own): %s, mipmaps %s, MSAA %s\n", m_ownOn ? "on" : "failed",
                         m_ownOn && m_ownMips ? "on" : "off", m_ownOn && m_ownMsOn ? std::to_string(m_ownSamples).c_str() : "off");
        }
        return true;
    }

    uint32_t allocSlot()
    {
        std::lock_guard<std::mutex> lock(m_gy->mx);
        if (!m_gy->freeSlots.empty())
        {
            const uint32_t s = m_gy->freeSlots.back();
            m_gy->freeSlots.pop_back();
            return s;
        }
        return m_gy->nextSlot < kCpuSlots ? m_gy->nextSlot++ : ~0u;
    }
    // a lean texture: RGBA8 written by lean_expand (UAV) and sampled by lean_fs (SRV); the dummy one is never written
    GpuTexP newLeanTexture(uint32_t w, uint32_t h, bool dummy)
    {
        if (!dummy)
        {
            // a dropped one of the same size the GPU is done with (creating resources costs a kernel call each)
            const uint64_t done = m_fence->GetCompletedValue();
            auto range = m_leanFree.equal_range(std::make_pair(w, h));
            for (auto it = range.first; it != range.second; ++it)
                if (it->second.second <= done)
                {
                    GpuTexP t = it->second.first;
                    m_leanFree.erase(it);
                    ++m_statLeanReused;
                    return t;
                }
        }
        auto t = std::make_shared<GpuTex>();
        t->gy = m_gy;
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = std::max<uint32_t>(w, 1u);
        rd.Height = std::max<uint32_t>(h, 1u);
        rd.DepthOrArraySize = 1;
        uint32_t levels = 1;
        if (m_ownOn && m_ownMips && !dummy)
            while ((std::max<uint32_t>(w, h) >> levels) != 0u)
                ++levels;
        rd.MipLevels = static_cast<UINT16>(levels);
        rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        rd.SampleDesc.Count = 1;
        rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        const D3D12_RESOURCE_STATES st0 = dummy ? D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        if (FAILED(m_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, st0, nullptr, __uuidof(ID3D12Resource),
                                                  reinterpret_cast<void **>(&t->res))))
        {
            std::fprintf(stderr, "[gs:fast] lean texture %ux%u failed\n", w, h);
            t->res = nullptr;
            return t;
        }
        t->readable = dummy;
        t->slot = allocSlot();
        t->srvSlot = allocSlot();
        if (t->slot == ~0u || t->srvSlot == ~0u)
        {
            std::fprintf(stderr, "[gs:fast] out of texture descriptors\n");
            return t;
        }
        D3D12_CPU_DESCRIPTOR_HANDLE hd = m_cpuHeap->GetCPUDescriptorHandleForHeapStart();
        hd.ptr += size_t(t->slot) * m_descSize;
        D3D12_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        ud.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        m_dev->CreateUnorderedAccessView(t->res, nullptr, &ud, hd);
        hd = m_cpuHeap->GetCPUDescriptorHandleForHeapStart();
        hd.ptr += size_t(t->srvSlot) * m_descSize;
        D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sd.Texture2D.MipLevels = levels;
        m_dev->CreateShaderResourceView(t->res, &sd, hd);
        for (uint32_t l = 1; l < levels; ++l)
        {
            const uint32_t ms = allocSlot();
            t->mipSlots.push_back(ms);
            if (ms == ~0u)
                break;
            D3D12_CPU_DESCRIPTOR_HANDLE mh = m_cpuHeap->GetCPUDescriptorHandleForHeapStart();
            mh.ptr += size_t(ms) * m_descSize;
            ud.Texture2D.MipSlice = l;
            m_dev->CreateUnorderedAccessView(t->res, nullptr, &ud, mh);
        }
        return t;
    }
    // one descriptor of the CPU heap as a table in the shader-visible ring
    D3D12_GPU_DESCRIPTOR_HANDLE table1(uint32_t slot)
    {
        if (m_ringPos + 1u > kRingSlots)
        {
            waitFence(m_fenceValue);
            poll();
            m_ringPos = 0;
        }
        const UINT at = m_ringPos++;
        D3D12_CPU_DESCRIPTOR_HANDLE src = m_cpuHeap->GetCPUDescriptorHandleForHeapStart();
        src.ptr += size_t(slot != ~0u ? slot : 0u) * m_descSize;
        D3D12_CPU_DESCRIPTOR_HANDLE dst = m_gpuHeap->GetCPUDescriptorHandleForHeapStart();
        dst.ptr += size_t(at) * m_descSize;
        m_dev->CopyDescriptorsSimple(1, dst, src, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        D3D12_GPU_DESCRIPTOR_HANDLE g = m_gpuHeap->GetGPUDescriptorHandleForHeapStart();
        g.ptr += uint64_t(at) * m_descSize;
        return g;
    }
    // the skin output of one submit: a default-heap buffer (UAV for native_skin, then read by lean_vs), kept per fence
    struct SkinOut
    {
        ID3D12Resource *res = nullptr;
        size_t size = 0;
        uint64_t fence = 0;
    };
    SkinOut *skinOutBuffer(size_t n)
    {
        const uint64_t done = m_fence->GetCompletedValue();
        SkinOut *pick = nullptr;
        for (SkinOut &b : m_skinOutBufs)
            if (b.fence <= done && (!pick || (b.size >= n && (pick->size < n || b.size < pick->size))))
                pick = &b;
        if (!pick)
        {
            m_skinOutBufs.emplace_back();
            pick = &m_skinOutBufs.back();
        }
        if (pick->size < n)
        {
            release(pick->res);
            size_t cap = 1u << 20;
            while (cap < n)
                cap *= 2;
            D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
            D3D12_RESOURCE_DESC rd = bufferDesc(cap, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            if (FAILED(m_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                      __uuidof(ID3D12Resource), reinterpret_cast<void **>(&pick->res))))
            {
                pick->res = nullptr;
                pick->size = 0;
                return nullptr;
            }
            pick->size = cap;
        }
        return pick;
    }

    GpuTexP newTexture(uint32_t w, uint32_t h)
    {
        auto t = std::make_shared<GpuTex>();
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = w;
        rd.Height = h;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.Format = DXGI_FORMAT_R32_UINT;
        rd.SampleDesc.Count = 1;
        rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        if (FAILED(m_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                                  __uuidof(ID3D12Resource), reinterpret_cast<void **>(&t->res))))
        {
            std::fprintf(stderr, "[gs:fast] target texture %ux%u failed\n", w, h);
            t->res = nullptr;
        }
        {
            std::lock_guard<std::mutex> lock(m_gy->mx);
            if (!m_gy->freeSlots.empty())
            {
                t->slot = m_gy->freeSlots.back();
                m_gy->freeSlots.pop_back();
            }
            else if (m_gy->nextSlot < kCpuSlots)
                t->slot = m_gy->nextSlot++;
        }
        if (t->slot == ~0u)
            std::fprintf(stderr, "[gs:fast] out of texture descriptors\n");
        else if (t->res)
        {
            D3D12_UNORDERED_ACCESS_VIEW_DESC ud{};
            ud.Format = DXGI_FORMAT_R32_UINT;
            ud.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            D3D12_CPU_DESCRIPTOR_HANDLE hd = m_cpuHeap->GetCPUDescriptorHandleForHeapStart();
            hd.ptr += size_t(t->slot) * m_descSize;
            m_dev->CreateUnorderedAccessView(t->res, nullptr, &ud, hd);
        }
        t->gy = m_gy;
        return t;
    }

    // two texture UAVs (u2, u3) as a table in the shader-visible ring
    D3D12_GPU_DESCRIPTOR_HANDLE table(const GpuTex *a, const GpuTex *b)
    {
        if (m_ringPos + 2u > kRingSlots)
        {
            // wrapped: everything submitted before may still read the ring's start
            waitFence(m_fenceValue);
            poll();
            m_ringPos = 0;
        }
        const UINT at = m_ringPos;
        m_ringPos += 2u;
        D3D12_CPU_DESCRIPTOR_HANDLE src = m_cpuHeap->GetCPUDescriptorHandleForHeapStart();
        D3D12_CPU_DESCRIPTOR_HANDLE dst = m_gpuHeap->GetCPUDescriptorHandleForHeapStart();
        dst.ptr += size_t(at) * m_descSize;
        for (const GpuTex *t : {a, b})
        {
            D3D12_CPU_DESCRIPTOR_HANDLE s = src;
            s.ptr += size_t(t && t->slot != ~0u ? t->slot : 0u) * m_descSize;
            m_dev->CopyDescriptorsSimple(1, dst, s, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
            dst.ptr += m_descSize;
        }
        D3D12_GPU_DESCRIPTOR_HANDLE g = m_gpuHeap->GetGPUDescriptorHandleForHeapStart();
        g.ptr += uint64_t(at) * m_descSize;
        return g;
    }

    Cmd &acquireCmd()
    {
        const uint64_t done = m_fence->GetCompletedValue();
        for (Cmd &c : m_cmds)
            if (c.fence <= done)
                return c;
        if (m_cmds.size() < 8u)
        {
            m_cmds.emplace_back();
            Cmd &c = m_cmds.back();
            if (FAILED(m_dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator),
                                                     reinterpret_cast<void **>(&c.alloc))) ||
                FAILED(m_dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, c.alloc, nullptr, __uuidof(ID3D12GraphicsCommandList),
                                                reinterpret_cast<void **>(&c.list))))
                std::fprintf(stderr, "[gs:fast] command list creation failed\n");
            else
                c.list->Close();
            return c;
        }
        Cmd *oldest = &m_cmds[0];
        for (Cmd &c : m_cmds)
            if (c.fence < oldest->fence)
                oldest = &c;
        waitFence(oldest->fence);
        return *oldest;
    }

    void waitFence(uint64_t v)
    {
        if (v == 0 || m_fence->GetCompletedValue() >= v)
            return;
        std::lock_guard<std::mutex> lock(m_waitMutex);
        if (m_fence->GetCompletedValue() >= v)
            return;
        m_fence->SetEventOnCompletion(v, m_event);
        WaitForSingleObject(m_event, INFINITE);
    }

    // completion handlers of the fences that passed (any thread)
    void poll()
    {
        if (!m_fence)
            return;
        const uint64_t done = m_fence->GetCompletedValue();
        std::vector<std::function<void()>> run;
        {
            std::lock_guard<std::mutex> lock(m_doneMutex);
            while (!m_done.empty() && m_done.front().fence <= done)
            {
                run.push_back(std::move(m_done.front().fn));
                m_done.pop_front();
            }
        }
        for (auto &f : run)
            f();
        m_gy->collect(done);
    }

    bool fenceDone(uint64_t v) const { return m_fence->GetCompletedValue() >= v; }

    // ------------------------------------------------------------------------------------------- presentation
    // asynchronous presentation: write back the displayed buffers and copy local memory into a free snapshot slot behind
    // the queued work; the completion makes it the newest one. Renderer locked.
    void queueSnapshot(const GSPresentationRequest &request)
    {
        poll();
        int slot = -1;
        {
            std::lock_guard<std::mutex> lock(m_snapMutex);
            const int latest = m_snapLatest.load(std::memory_order_relaxed);
            for (int i = 0; i < kSnapSlots && slot < 0; ++i)
            {
                const int k = (m_snapNext + i) % kSnapSlots;
                if (k != latest && k != m_snapReading && !m_snapBusy[k])
                    slot = k;
            }
            if (slot >= 0)
                m_snapBusy[slot] = true;
        }
        if (slot < 0)
        {
            ++m_statSnapBusy;
            return;
        }
        m_snapNext = (slot + 1) % kSnapSlots;
        Snap &s = m_snap[slot];
        if (!s.buf)
        {
            D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_READBACK};
            D3D12_RESOURCE_DESC rd = bufferDesc(m_vramSize, D3D12_RESOURCE_FLAG_NONE);
            if (FAILED(m_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                      __uuidof(ID3D12Resource), reinterpret_cast<void **>(&s.buf))))
            {
                std::lock_guard<std::mutex> lock(m_snapMutex);
                m_snapBusy[slot] = false;
                s.buf = nullptr;
                return;
            }
            void *p = nullptr;
            s.buf->Map(0, nullptr, &p);
            s.ptr = static_cast<const uint8_t *>(p);
        }
        const PageSet pages = presentationPages(request);
        for (auto &kv : m_targets)
            if (kv.second->dirty && (kv.second->pages & pages).any())
                recordStore(kv.second);
        {
            std::lock_guard<std::mutex> lock(m_snapMutex);
            m_snapReq[slot] = request;
        }
        Op op{Op::Snapshot};
        op.k.off = static_cast<uint32_t>(slot);
        m_ops.push_back(op);
        m_pendingVramOps = true;
        notePages(pages, false);
        ++m_statSnapQueued;
        submit(false);
    }

    static PageSet presentationPages(const GSPresentationRequest &r)
    {
        PageSet p;
        auto circuit = [&](uint64_t dispfb, uint64_t display) {
            const uint32_t fbp = static_cast<uint32_t>(dispfb & 0x1FFu) << 5, fbw = static_cast<uint32_t>((dispfb >> 9) & 0x3Fu);
            const uint32_t psm = static_cast<uint32_t>((dispfb >> 15) & 0x1Fu);
            const uint32_t dbx = static_cast<uint32_t>((dispfb >> 32) & 0x7FFu), dby = static_cast<uint32_t>((dispfb >> 43) & 0x7FFu);
            const uint32_t dh = static_cast<uint32_t>((display >> 44) & 0x7FFu) + 1u;
            addRectPages(p, fbp, std::max<uint32_t>(fbw, 1u), psm, 0u, 0u, std::max<uint32_t>(fbw, 1u) * 64u - 1u + dbx,
                         std::min<uint32_t>(dby + dh, 2047u));
        };
        circuit(r.dispfb1, r.display1);
        circuit(r.dispfb2, r.display2);
        if (r.hasPreferredSource)
            addRectPages(p, r.preferredSource.fbp << 5, std::max<uint32_t>(r.preferredSource.fbw, 1u), r.preferredSource.psm, 0u, 0u,
                         std::max<uint32_t>(r.preferredSource.fbw, 1u) * 64u - 1u, 1023u);
        return p;
    }

    // ------------------------------------------------------------------------------------------- coherence
    void cpuReads(const PageSet &p)
    {
        for (auto &kv : m_targets)
            if (kv.second->dirty && (kv.second->pages & p).any())
                recordStore(kv.second);
        waitPages(p, true);
    }
    void cpuWrites(const PageSet &p)
    {
        for (auto &kv : m_targets)
            if (kv.second->dirty && (kv.second->pages & p).any())
                recordStore(kv.second);
        waitPages(p, false);
    }
    void notePages(const PageSet &p, bool write)
    {
        m_recAll |= p;
        if (write)
            m_recWrite |= p;
    }
    bool shadowable(const PageSet &p)
    {
        if (!m_vramPtr || ((m_recWrite & p).any()))
            return false;
        for (const Inflight &f : m_inflight)
            if ((f.write & p).any() && !fenceDone(f.fence))
                return false;
        return true;
    }
    // session 47: decodes read a copy of their pages made at record time (one copy per command list), so a later upload
    // over those pages need not wait for the decode
    void copyToShadow(const PageSet &p)
    {
        if (m_curShadow && (m_curShadowPages & p).any())
        {
            bool changed = false;
            const uint8_t *cur = static_cast<const uint8_t *>(m_curShadow->mem);
            const PageSet both = m_curShadowPages & p;
            both.forEach([&](uint32_t pg) {
                const size_t off = size_t(pg) * 8192u;
                if (!changed && off + 8192u <= m_vramSize && std::memcmp(cur + off, m_vramPtr + off, 8192u) != 0)
                    changed = true;
            });
            if (changed)
                submit(false);
        }
        if (!m_curShadow)
        {
            for (auto &sh : m_shadows)
                if (!sh->busy.load(std::memory_order_acquire))
                {
                    m_curShadow = sh.get();
                    break;
                }
            if (!m_curShadow)
            {
                auto sh = std::make_unique<Shadow>();
                sh->mem = VirtualAlloc(nullptr, m_vramSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
                D3D12_RESOURCE_DESC rd = bufferDesc(m_vramSize, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS | D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER);
                if (!sh->mem ||
                    FAILED(m_dev->OpenExistingHeapFromAddress(sh->mem, __uuidof(ID3D12Heap), reinterpret_cast<void **>(&sh->heap))) ||
                    FAILED(m_dev->CreatePlacedResource(sh->heap, 0, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, __uuidof(ID3D12Resource),
                                                       reinterpret_cast<void **>(&sh->res))))
                {
                    std::fprintf(stderr, "[gs:fast] shadow copy buffer failed: decodes read local memory\n");
                    release(sh->res);
                    release(sh->heap);
                    if (sh->mem)
                        VirtualFree(sh->mem, 0, MEM_RELEASE);
                    m_shadowDecode = false;
                    return;
                }
                m_shadows.push_back(std::move(sh));
                m_curShadow = m_shadows.back().get();
            }
            m_curShadow->busy.store(true, std::memory_order_release);
            m_curShadowPages.reset();
        }
        uint8_t *dst = static_cast<uint8_t *>(m_curShadow->mem);
        PageSet fresh = p;
        for (int i = 0; i < 8; ++i)
            fresh.w[i] &= ~m_curShadowPages.w[i];
        m_curShadowPages |= p;
        fresh.forEach([&](uint32_t pg) {
            const size_t off = size_t(pg) * 8192u;
            if (off + 8192u <= m_vramSize)
                std::memcpy(dst + off, m_vramPtr + off, 8192u);
        });
    }
    void waitPages(const PageSet &p, bool writesOnly)
    {
        if (((writesOnly ? m_recWrite : m_recAll) & p).any())
            submit(false);
        while (!m_inflight.empty() && fenceDone(m_inflight.front().fence))
            m_inflight.pop_front();
        for (size_t i = m_inflight.size(); i-- > 0;)
        {
            const Inflight &f = m_inflight[i];
            if (((writesOnly ? f.write : f.all) & p).any())
            {
                waitFence(f.fence);
                m_inflight.erase(m_inflight.begin(), m_inflight.begin() + static_cast<long>(i) + 1);
                ++m_statPageWaits;
                poll();
                return;
            }
        }
    }
    void wrote(const PageSet &p)
    {
        for (auto it = m_targets.begin(); it != m_targets.end();)
        {
            if ((it->second->pages & p).any())
                it = m_targets.erase(it);
            else
                ++it;
        }
        invalidateTextures(p);
    }
    void invalidateTextures(const PageSet &p)
    {
        for (auto it = m_textures.begin(); it != m_textures.end();)
        {
            if ((it->second.pages & p).any())
                it = m_textures.erase(it);
            else
                ++it;
        }
    }
    void storeAll()
    {
        for (auto &kv : m_targets)
            if (kv.second->dirty)
                recordStore(kv.second);
    }
    void recordStore(const TargetP &t)
    {
        if (!t->dirty)
            return;
        Op op{Op::Store};
        op.t = t;
        const uint32_t x0 = std::min(t->dx0, t->w - 1u), y0 = std::min(t->dy0, t->h - 1u);
        const uint32_t x1 = std::min(t->dx1, t->w - 1u), y1 = std::min(t->dy1, t->h - 1u);
        op.k = {storagePsm(t->psm), t->bp, t->bw, x0, y0, x1 - x0 + 1u, y1 - y0 + 1u, 0u, 0u};
        m_ops.push_back(op);
        t->dirty = false;
        t->dx0 = t->dy0 = ~0u;
        t->dx1 = t->dy1 = 0u;
        m_pendingVramOps = m_pendingVramWrites = true;
        notePages(t->pages, true);
        invalidateTextures(t->pages);
        ++m_statStores;
    }
    void dropAll()
    {
        m_targets.clear();
        m_textures.clear();
        m_poolUsed = 0;
    }

    TargetP target(uint32_t bp, uint32_t bw, uint32_t psm, uint32_t w, uint32_t h)
    {
        const auto key = std::make_tuple(bp, bw, psm);
        auto it = m_targets.find(key);
        if (it != m_targets.end())
        {
            TargetP t = it->second;
            if (t->w >= w && t->h >= h)
                return t;
            recordStore(t);
            w = std::max(w, t->w);
            h = std::max(h, t->h);
            m_targets.erase(it);
        }
        // the same buffer in another 16-bit layout: converted on the GPU instead of a store and a load back
        TargetP conv;
        if (m_convertOn && is16(psm))
            for (auto &kv : m_targets)
            {
                const TargetP &o = kv.second;
                if (o->bp == bp && (bp & 31u) == 0u && o->bw == bw && is16(o->psm) && o->psm != psm && w <= o->w && h <= o->h &&
                    (o->w & 63u) == 0u && (o->h & 63u) == 0u)
                {
                    conv = o;
                    w = o->w;
                    h = o->h;
                    break;
                }
            }
        auto t = std::make_shared<Target>();
        t->bp = bp;
        t->bw = bw;
        t->psm = psm;
        t->w = w;
        t->h = h;
        addRectPages(t->pages, bp, bw, psm, 0u, 0u, w - 1u, h - 1u);
        for (auto o = m_targets.begin(); o != m_targets.end();)
        {
            if (o->second == conv)
            {
                o = m_targets.erase(o);
                continue;
            }
            if ((o->second->pages & t->pages).any())
            {
                recordStore(o->second);
                o = m_targets.erase(o);
            }
            else
                ++o;
        }
        t->tex = newTexture(w, h);
        if (conv)
        {
            Op op{Op::Convert};
            op.t = t;
            op.z = conv;
            op.k = {convertMap(conv->psm, psm), bp, bw, 0u, 0u, w, h, 0u, 0u};
            m_ops.push_back(op);
            if (conv->dirty)
            {
                t->dirty = true;
                t->dx0 = t->dy0 = 0u;
                t->dx1 = w - 1u;
                t->dy1 = h - 1u;
            }
            m_targets[key] = t;
            ++m_statConverts;
            return t;
        }
        Op op{Op::Load};
        op.t = t;
        op.k = {storagePsm(psm), bp, bw, 0u, 0u, w, h, 0u, 0u};
        m_ops.push_back(op);
        m_pendingVramOps = true;
        notePages(t->pages, false);
        m_targets[key] = t;
        ++m_statLoads;
        return t;
    }
    GpuTexP scratchZ(uint32_t w, uint32_t h)
    {
        auto it = m_scratch.find({w, h});
        if (it != m_scratch.end())
            return it->second;
        GpuTexP t = newTexture(w, h);
        m_scratch[{w, h}] = t;
        return t;
    }

    static uint32_t pixelAddr(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
    {
        if (psm == GS_PSM_CT32 || psm == GS_PSM_CT24)
            return GSPSMCT32::addrPSMCT32(bp, bw, x, y) & 0x3FFFFFu;
        if (psm == GS_PSM_CT16)
            return GSPSMCT16::addrPSMCT16(bp, bw, x, y) & 0x3FFFFFu;
        return GSPSMCT16::addrPSMCT16S(bp, bw, x, y) & 0x3FFFFFu;
    }
    bool rttMapping(const GSTex0Reg &t0, uint32_t w, uint32_t h, const Target &t, uint32_t &dx, uint32_t &dy)
    {
        const uint32_t tpsm = t0.psm, tbw = std::max<uint32_t>(t0.tbw, 1u);
        const bool c32 = (tpsm == GS_PSM_CT32 || tpsm == GS_PSM_CT24) && storagePsm(t.psm) == GS_PSM_CT32 &&
                         (t.psm == GS_PSM_CT32 || t.psm == GS_PSM_CT24);
        const bool c16 = (tpsm == GS_PSM_CT16 || tpsm == GS_PSM_CT16S) && tpsm == t.psm;
        if ((!c32 && !c16) || tbw != t.bw)
            return false;
        const auto key = std::make_tuple(t0.tbp0, tbw, tpsm, w, h, t.bp, t.bw, t.psm, t.w, t.h);
        auto it = m_rttMap.find(key);
        if (it == m_rttMap.end())
        {
            const uint32_t bwPx = c32 ? 8u : 16u, bh = 8u;
            const uint32_t a0 = pixelAddr(tpsm, t0.tbp0, tbw, 0u, 0u);
            bool ok = false;
            uint32_t fx = 0, fy = 0;
            for (uint32_t y = 0; y < t.h && !ok; y += bh)
                for (uint32_t x = 0; x < t.w && !ok; x += bwPx)
                    if (pixelAddr(t.psm, t.bp, t.bw, x, y) == a0)
                    {
                        ok = true;
                        fx = x;
                        fy = y;
                    }
            if (ok)
                for (uint32_t v = 0; v < h && fy + v < t.h && ok; v += bh)
                    for (uint32_t u = 0; u < w && fx + u < t.w && ok; u += bwPx)
                        ok = pixelAddr(tpsm, t0.tbp0, tbw, u, v) == pixelAddr(t.psm, t.bp, t.bw, fx + u, fy + v);
            it = m_rttMap.emplace(key, std::make_tuple(ok, fx, fy)).first;
        }
        dx = std::get<1>(it->second);
        dy = std::get<2>(it->second);
        return std::get<0>(it->second);
    }

    // decoded texture for TEX0 (raw texels in the pool)
    const TexEntry *texture(const GSTex0Reg &t0)
    {
        const uint32_t w = 1u << std::min<uint32_t>(t0.tw, 10u), h = 1u << std::min<uint32_t>(t0.th, 10u);
        PageSet pages;
        addTexturePages(pages, t0);
        TargetP src;
        uint32_t sdx = 0, sdy = 0;
        if (m_directRtt)
        {
            TargetP only;
            int count = 0;
            for (auto &kv : m_targets)
                if (kv.second->dirty && (kv.second->pages & pages).any())
                {
                    only = kv.second;
                    ++count;
                }
            if (count == 1 && rttMapping(t0, w, h, *only, sdx, sdy))
                src = only;
        }
        if (!src)
            for (auto &kv : m_targets)
                if (kv.second->dirty && (kv.second->pages & pages).any())
                    recordStore(kv.second);
        const auto key = std::make_tuple(t0.tbp0, uint32_t(t0.tbw), uint32_t(t0.psm) | (src ? 0x200u : 0u), w, h);
        auto it = m_textures.find(key);
        uint32_t reuseOff = ~0u;
        if (it != m_textures.end())
        {
            if (!src || (it->second.src == src && it->second.ver == src->version))
                return &it->second;
            if (m_reuseRt && it->second.src == src && it->second.w == w && it->second.h == h)
                reuseOff = it->second.off;
            m_textures.erase(it);
        }
        if (reuseOff == ~0u && m_poolUsed + w * h > kPoolWords)
        {
            submit(true);
            m_textures.clear();
            m_poolUsed = 0;
        }
        TexEntry e;
        e.off = reuseOff != ~0u ? reuseOff : m_poolUsed;
        e.w = w;
        e.h = h;
        e.pages = pages;
        e.gen = ++m_texGen;
        if (reuseOff == ~0u)
            m_poolUsed += (w * h + 63u) & ~63u;
        Op op{src ? Op::DecodeRT : Op::Decode};
        op.k = {uint32_t(t0.psm), t0.tbp0, std::max<uint32_t>(t0.tbw, 1u), 0u, 0u, w, h, e.off, 0u};
        if (src)
        {
            op.t = src;
            op.k.x0 = sdx;
            op.k.y0 = sdy;
            op.k.tw = src->w;
            op.k.th = src->h;
            e.src = src;
            e.ver = src->version;
            ++m_statDirect;
        }
        if (!src && texNativeOn() && m_vramPtr && shadowable(pages))
        {
            // PES6_TEX_NATIVE: local memory holds these texels now and nothing on the GPU will change them while the entry
            // lives (any write to its pages drops it): the texture is known by its content, and decoded when needed
            const uint64_t ch = texContentHash(t0, w, h);
            if (ch != 0u)
            {
                e.gen = ch | (1ull << 63);
                e.decPending = true;
                e.dk = op.k;
                ++m_statNativeTex;
                return &(m_textures[key] = e);
            }
        }
        if (!src && m_shadowDecode && shadowable(pages))
        {
            copyToShadow(pages);
            op.shadow = m_shadowDecode && m_curShadow != nullptr;
        }
        m_ops.push_back(op);
        if (!op.shadow)
        {
            m_pendingVramOps = true;
            notePages(pages, false);
        }
        ++m_statDecodes;
        return &(m_textures[key] = e);
    }

    // (PES6_TEX_NATIVE) the pool decode of an entry known by its content, the first time something reads the pool
    void ensureDecoded(const TexEntry *cte)
    {
        if (!cte || !cte->decPending)
            return;
        TexEntry &e = const_cast<TexEntry &>(*cte);
        e.decPending = false;
        Op op{Op::Decode};
        op.k = e.dk;
        if (m_shadowDecode && shadowable(e.pages))
        {
            copyToShadow(e.pages);
            op.shadow = m_curShadow != nullptr;
        }
        m_ops.push_back(op);
        if (!op.shadow)
        {
            m_pendingVramOps = true;
            notePages(e.pages, false);
        }
        ++m_statDecodes;
    }
    static bool texNativeOn()
    {
        // default on the Mac since 1/12 (docs/GS_OFF.md 9); PES6_TEX_NATIVE=0 = keyed by place as before
        static const bool on = [] { const char *e = std::getenv("PES6_TEX_NATIVE"); return !(e && *e && std::strcmp(e, "0") == 0); }();
        return on;
    }
    uint64_t m_statNativeTex = 0;
    // gs_fast_metal.mm texContentHash, unchanged: the texture's blocks read in texel order, with the format and size
    uint64_t texContentHash(const GSTex0Reg &t0, uint32_t w, uint32_t h) const
    {
        static constexpr uint8_t bC32[4][8] = {{0, 1, 4, 5, 16, 17, 20, 21}, {2, 3, 6, 7, 18, 19, 22, 23}, {8, 9, 12, 13, 24, 25, 28, 29}, {10, 11, 14, 15, 26, 27, 30, 31}};
        static constexpr uint8_t bC16[8][4] = {{0, 2, 8, 10}, {1, 3, 9, 11}, {4, 6, 12, 14}, {5, 7, 13, 15}, {16, 18, 24, 26}, {17, 19, 25, 27}, {20, 22, 28, 30}, {21, 23, 29, 31}};
        static constexpr uint8_t bC16S[8][4] = {{0, 2, 16, 18}, {1, 3, 17, 19}, {8, 10, 24, 26}, {9, 11, 25, 27}, {4, 6, 20, 22}, {5, 7, 21, 23}, {12, 14, 28, 30}, {13, 15, 29, 31}};
        const uint32_t psm = t0.psm;
        uint32_t bw, bh, pw, ph;
        const uint8_t *tab;
        uint32_t tabCols;
        switch (psm)
        {
        case GS_PSM_CT32: case GS_PSM_CT24: case GS_PSM_T8H: case GS_PSM_T4HL: case GS_PSM_T4HH:
            bw = 8; bh = 8; pw = 64; ph = 32; tab = &bC32[0][0]; tabCols = 8; break;
        case GS_PSM_CT16:
            bw = 16; bh = 8; pw = 64; ph = 64; tab = &bC16[0][0]; tabCols = 4; break;
        case GS_PSM_CT16S:
            bw = 16; bh = 8; pw = 64; ph = 64; tab = &bC16S[0][0]; tabCols = 4; break;
        case GS_PSM_T8:
            bw = 16; bh = 16; pw = 128; ph = 64; tab = &bC32[0][0]; tabCols = 8; break;
        case GS_PSM_T4:
            bw = 32; bh = 16; pw = 128; ph = 128; tab = &bC16[0][0]; tabCols = 4; break;
        default:
            return 0u;
        }
        const uint32_t tbw = std::max<uint32_t>(t0.tbw, 1u);
        const uint32_t pagesPerRow = std::max<uint32_t>((tbw * 64u) / pw, 1u);
        const uint32_t base = t0.tbp0;
        constexpr uint64_t P1 = 0x9E3779B185EBCA87ull, P2 = 0xC2B2AE3D27D4EB4Full;
        auto rnd = [](uint64_t a, uint64_t x) { a += x * P2; a = (a << 31) | (a >> 33); return a * P1; };
        uint64_t a = P1 ^ psm, b = P2 ^ (uint64_t(w) << 16 | h), c = 0x165667B19E3779F9ull, d = 0x27D4EB2F165667C5ull;
        for (uint32_t y = 0; y < h; y += bh)
            for (uint32_t x = 0; x < w; x += bw)
            {
                const uint32_t page = base / 32u + (y / ph) * pagesPerRow + x / pw;
                const uint32_t blk = page * 32u + (base % 32u) + tab[((y % ph) / bh) * tabCols + (x % pw) / bw];
                const size_t off = (size_t(blk) * 256u) & (size_t(m_vramSize) - 1u);
                uint64_t v[32];
                std::memcpy(v, m_vramPtr + off, 256);
                for (int i = 0; i < 32; i += 4)
                {
                    a = rnd(a, v[i]);
                    b = rnd(b, v[i + 1]);
                    c = rnd(c, v[i + 2]);
                    d = rnd(d, v[i + 3]);
                }
            }
        uint64_t hsh = ((a << 1) | (a >> 63)) + ((b << 7) | (b >> 57)) + ((c << 12) | (c >> 52)) + ((d << 18) | (d >> 46));
        hsh ^= hsh >> 33;
        hsh *= P2;
        hsh ^= hsh >> 29;
        return hsh & ~(1ull << 63);
    }

    uint32_t clutVersion()
    {
        if (!m_clutDirty && m_clutVersion != ~0u)
            return m_clutVersion;
        std::vector<uint8_t> raw;
        m_cpu->SaveClutState(raw);
        m_clutVersion = static_cast<uint32_t>(m_clut.size());
        m_clut.resize(m_clut.size() + 1024u);
        uint32_t *v = &m_clut[m_clutVersion];
        for (uint32_t i = 0; i < 512u; ++i)
        {
            uint16_t e = 0;
            if (raw.size() >= 1024u)
                std::memcpy(&e, raw.data() + i * 2u, 2u);
            v[i * 2u] = e;
            v[i * 2u + 1u] = 0xFFFFFFFFu;
        }
        m_clutDirty = false;
        return m_clutVersion;
    }

    void prepare(const GSPrimitiveBatch &batch, uint32_t rx0, uint32_t ry0, uint32_t rx1, uint32_t ry1, Prep &pr)
    {
        const GSDrawState &st = batch.state;
        const GSContext &ctx = st.context;
        const bool textured = st.prim.tme && st.prim.type != GS_PRIM_LINE && st.prim.type != GS_PRIM_LINESTRIP &&
                              st.prim.type != GS_PRIM_POINT;
        const bool paletted = textured && isPalettedPsm(ctx.tex0.psm);
        const uint32_t fbw = std::max<uint32_t>(ctx.frame.fbw, 1u);
        const uint32_t ztst = static_cast<uint32_t>((ctx.test >> 17) & 3u);
        const bool useZ = ztst >= 2u || !ctx.zbuf.zmask;
        uint32_t w[kFastStateWords] = {};
        const bool fbTex = textured && m_fbTexOn && readsOwnPixel(batch);
        if (fbTex)
            ++m_statFbTex;
        const TexEntry *te = nullptr;
        if (textured && !fbTex)
        {
            te = texture(ctx.tex0);
            ensureDecoded(te);
            w[kSwTexOff] = te->off;
            w[kSwTexWH] = te->w | (te->h << 16);
        }
        const uint32_t tw = fbw * 64u;
        const uint32_t th = std::min<uint32_t>((ry1 + 32u) & ~31u, 2048u);
        TargetP ft = target(ctx.frame.fbp << 5, fbw, ctx.frame.psm, tw, th);
        TargetP zt;
        if (useZ)
        {
            zt = target(ctx.zbuf.zbp << 5, fbw, ctx.zbuf.psm, ft->w, ft->h);
            if (zt->w != ft->w || zt->h != ft->h)
                ft = target(ctx.frame.fbp << 5, fbw, ctx.frame.psm, zt->w, zt->h);
            if (!m_targets.count(std::make_tuple(zt->bp, zt->bw, zt->psm)))
                zt = target(ctx.zbuf.zbp << 5, fbw, ctx.zbuf.psm, ft->w, ft->h);
        }
        if (!m_targets.count(std::make_tuple(ft->bp, ft->bw, ft->psm)))
            ft = target(ctx.frame.fbp << 5, fbw, ctx.frame.psm, tw, th);
        auto markDirty = [&](Target &t) {
            if (!t.dirty)
            {
                for (auto o = m_targets.begin(); o != m_targets.end();)
                {
                    if (o->second.get() != &t && (o->second->pages & t.pages).any())
                    {
                        recordStore(o->second);
                        o = m_targets.erase(o);
                    }
                    else
                        ++o;
                }
            }
            t.dirty = true;
            ++t.version;
            t.dx0 = std::min(t.dx0, rx0);
            t.dy0 = std::min(t.dy0, ry0);
            t.dx1 = std::max(t.dx1, rx1);
            t.dy1 = std::max(t.dy1, ry1);
        };
        markDirty(*ft);
        if (zt && !ctx.zbuf.zmask)
            markDirty(*zt);

        w[GSW_FRAME] = (ctx.frame.fbp & 511u) | ((ctx.frame.fbw & 63u) << 9) | ((ctx.frame.psm & 63u) << 15);
        w[GSW_FBMSK] = ctx.frame.fbmsk;
        w[GSW_ZBUF] = (ctx.zbuf.zbp & 511u) | ((ctx.zbuf.psm & 63u) << 9) | ((ctx.zbuf.zmask ? 1u : 0u) << 15);
        w[GSW_SCISSORX] = ctx.scissor.x0 | (static_cast<uint32_t>(ctx.scissor.x1) << 16);
        w[GSW_SCISSORY] = ctx.scissor.y0 | (static_cast<uint32_t>(ctx.scissor.y1) << 16);
        w[GSW_TEST] = static_cast<uint32_t>(ctx.test & 0x7FFFFu);
        w[GSW_ALPHA] = static_cast<uint32_t>(ctx.alpha & 0xFFu) | (static_cast<uint32_t>((ctx.alpha >> 32) & 0xFFu) << 8);
        uint32_t kind = GSK_TRIANGLE;
        if (st.prim.type == GS_PRIM_SPRITE)
            kind = GSK_SPRITE;
        else if (st.prim.type == GS_PRIM_LINE || st.prim.type == GS_PRIM_LINESTRIP || st.prim.type == GS_PRIM_POINT)
            kind = GSK_FLAT;
        uint32_t flags = kind;
        if (st.prim.iip) flags |= GSF_IIP;
        if (textured) flags |= GSF_TME;
        if (st.prim.fge) flags |= GSF_FGE;
        if (st.prim.abe) flags |= GSF_ABE;
        if (st.prim.fst) flags |= GSF_FST;
        if (st.pabe) flags |= GSF_PABE;
        if (ctx.fba & 1u) flags |= GSF_FBA;
        if (st.linearFilter) flags |= GSF_LINEAR;
        if (textured && kind == GSK_TRIANGLE && gsHwForceBilinear())
            flags |= GSF_LINEAR;
        if (fbTex)
            flags |= 1u << 12; // FAST_FBTEX
        w[GSW_FLAGS] = flags;
        w[GSW_FOGCOL] = st.fogR | (st.fogG << 8) | (st.fogB << 16) | (static_cast<uint32_t>(st.hostTag) << 24);
        if (textured)
        {
            const GSTex0Reg &t = ctx.tex0;
            w[GSW_TEX0A] = (t.tbp0 & 0x3FFFu) | ((t.tbw & 63u) << 14) | ((t.psm & 63u) << 20) | ((t.tcc & 1u) << 26) | ((t.tfx & 3u) << 27);
            w[GSW_TEX0B] = (t.cpsm & 15u) | ((t.csm & 1u) << 4) | ((t.csa & 31u) << 5);
            w[GSW_TEXWH] = st.textureWidth | (static_cast<uint32_t>(st.textureHeight) << 16);
            const uint64_t c = ctx.clamp;
            w[GSW_CLAMP0] = static_cast<uint32_t>(c & 0xFu) | (static_cast<uint32_t>((c >> 4) & 0x3FFu) << 4) |
                            (static_cast<uint32_t>((c >> 14) & 0x3FFu) << 14);
            w[GSW_CLAMP1] = static_cast<uint32_t>((c >> 24) & 0x3FFu) | (static_cast<uint32_t>((c >> 34) & 0x3FFu) << 10);
            w[GSW_TEXA] = st.texa.ta0 | ((st.texa.aem ? 1u : 0u) << 8) | (static_cast<uint32_t>(st.texa.ta1) << 16);
            if (paletted)
                w[GSW_CLUT] = clutVersion();
        }
        uint32_t stIndex;
        if (m_lastState != ~0u && std::memcmp(&m_states[m_lastState], w, sizeof(w)) == 0)
            stIndex = m_lastState;
        else
        {
            stIndex = m_lastState = static_cast<uint32_t>(m_states.size());
            m_states.insert(m_states.end(), w, w + kFastStateWords);
        }
        pr.ft = ft;
        pr.zt = zt;
        pr.stIndex = stIndex;
        pr.kind = kind;
        pr.te = te;
        if (te && texNativeOn())
        {
            // (the entry must still be the live one, not one dropped by a store of the targets made above)
            const GSTex0Reg &t0 = ctx.tex0;
            const uint32_t tw0 = 1u << std::min<uint32_t>(t0.tw, 10u), th0 = 1u << std::min<uint32_t>(t0.th, 10u);
            bool live = false;
            for (auto &kv : m_textures)
                if (&kv.second == te)
                {
                    live = true;
                    break;
                }
            (void)tw0;
            (void)th0;
            if (!live)
            {
                pr.te = texture(ctx.tex0);
                ensureDecoded(pr.te);
            }
        }
    }

    void draw(const GSPrimitiveBatch &batch)
    {
        uint32_t rx0, ry0, rx1, ry1;
        if (!primitiveRect(batch, rx0, ry0, rx1, ry1))
            return;
        ++m_statPrims;
        Prep pr;
        prepare(batch, rx0, ry0, rx1, ry1, pr);
        TargetP ft = pr.ft, zt = pr.zt;
        const uint32_t vBefore = static_cast<uint32_t>(m_vertices.size());
        emitGeometry(batch, pr.kind, pr.stIndex);
        const uint32_t added = static_cast<uint32_t>(m_vertices.size()) - vBefore;
        if (added == 0u)
            return;
        GpuTexP zTex = zt ? zt->tex : scratchZ(ft->w, ft->h);
        if (!m_ops.empty() && m_ops.back().kind == Op::Draw && m_ops.back().t == ft && m_ops.back().zTex == zTex &&
            m_ops.back().vStart + m_ops.back().vCount == vBefore)
            m_ops.back().vCount += added;
        else
        {
            Op op{Op::Draw};
            op.t = ft;
            op.z = zt;
            op.zTex = zTex;
            op.vStart = vBefore;
            op.vCount = added;
            m_ops.push_back(op);
        }
    }

    // the exact renderer's raster quads and primitive records (gs_fast_metal.mm emitGeometry, unchanged)
    void emitGeometry(const GSPrimitiveBatch &batch, uint32_t kind, uint32_t stIndex)
    {
        const GSDrawState &st = batch.state;
        const GSContext &ctx = st.context;
        const bool textured = (m_states[stIndex + GSW_FLAGS] & GSF_TME) != 0u;
        auto rgba = [](const GSVertex &v) { return v.r | (v.g << 8) | (v.b << 16) | (static_cast<uint32_t>(v.a) << 24); };
        auto quad = [&](float x0, float y0, float x1, float y1, uint32_t rec, uint32_t flatRgba, uint32_t flatZ, uint32_t flatFog) {
            Vertex c[4]{};
            const float xs[4] = {x0, x1, x0, x1}, ys[4] = {y0, y0, y1, y1};
            for (int i = 0; i < 4; ++i)
            {
                c[i].x = xs[i];
                c[i].y = ys[i];
                c[i].state = stIndex;
                c[i].rec = rec;
                c[i].flatRgba = flatRgba;
                c[i].flatZ = flatZ;
                c[i].flatFog = flatFog;
            }
            m_vertices.push_back(c[0]); m_vertices.push_back(c[1]); m_vertices.push_back(c[2]);
            m_vertices.push_back(c[1]); m_vertices.push_back(c[3]); m_vertices.push_back(c[2]);
        };
        if (kind == GSK_TRIANGLE)
        {
            const int ofx = ctx.xyoffset.ofx >> 4, ofy = ctx.xyoffset.ofy >> 4;
            const GSVertex *v = batch.vertices.data();
            float fx[3], fy[3];
            for (int i = 0; i < 3; ++i)
            {
                fx[i] = v[i].x - static_cast<float>(ofx);
                fy[i] = v[i].y - static_cast<float>(ofy);
            }
            int minX = static_cast<int>(std::floor(std::min({fx[0], fx[1], fx[2]})));
            int maxX = static_cast<int>(std::ceil(std::max({fx[0], fx[1], fx[2]})));
            int minY = static_cast<int>(std::floor(std::min({fy[0], fy[1], fy[2]})));
            int maxY = static_cast<int>(std::ceil(std::max({fy[0], fy[1], fy[2]})));
            minX = std::clamp<int>(minX, ctx.scissor.x0, ctx.scissor.x1);
            maxX = std::clamp<int>(maxX, ctx.scissor.x0, ctx.scissor.x1);
            minY = std::clamp<int>(minY, ctx.scissor.y0, ctx.scissor.y1);
            maxY = std::clamp<int>(maxY, ctx.scissor.y0, ctx.scissor.y1);
            const float denom = (fy[1] - fy[2]) * (fx[0] - fx[2]) + (fx[2] - fx[1]) * (fy[0] - fy[2]);
            if (std::fabs(denom) < 0.001f)
                return;
            const uint32_t rec = static_cast<uint32_t>(m_records.size());
            m_records.resize(m_records.size() + REC_TRI_FLOATS, 0.0f);
            float *r = &m_records[rec];
            for (int i = 0; i < 3; ++i)
            {
                float *o = r + i * 16;
                o[0] = fx[i]; o[1] = fy[i];
                o[2] = static_cast<float>(v[i].z);
                o[15] = static_cast<float>(v[i].z - static_cast<double>(o[2]));
                o[3] = v[i].fog;
                o[4] = v[i].r; o[5] = v[i].g; o[6] = v[i].b; o[7] = v[i].a;
                o[8] = v[i].s; o[9] = v[i].t; o[10] = v[i].q;
                o[11] = v[i].u; o[12] = v[i].v;
            }
            r[13] = denom < 0.0f ? -1.0f : 1.0f;
            r[14] = 1.0f / std::fabs(denom);
            if (m_rasterTriangles)
            {
                // the triangle grown by one pixel on every side instead of its bounding box (the shader decides coverage)
                const float sgn = denom < 0.0f ? -1.0f : 1.0f;
                float nx[3], ny[3], c[3];
                bool ok = true;
                for (int i = 0; i < 3 && ok; ++i)
                {
                    const int j = (i + 1) % 3;
                    float ex = fx[j] - fx[i], ey = fy[j] - fy[i];
                    const float len = std::sqrt(ex * ex + ey * ey);
                    if (len < 1.0e-6f)
                        ok = false;
                    else
                    {
                        nx[i] = ey / len * sgn;
                        ny[i] = -ex / len * sgn;
                        const int k = (i + 2) % 3;
                        if (nx[i] * (fx[k] - fx[i]) + ny[i] * (fy[k] - fy[i]) > 0.0f)
                        {
                            nx[i] = -nx[i];
                            ny[i] = -ny[i];
                        }
                        c[i] = nx[i] * fx[i] + ny[i] * fy[i] + 1.0f;
                    }
                }
                float gx[3], gy[3];
                for (int i = 0; i < 3 && ok; ++i)
                {
                    const int e0 = (i + 2) % 3, e1 = i;
                    const float det = nx[e0] * ny[e1] - ny[e0] * nx[e1];
                    if (std::fabs(det) < 1.0e-3f)
                    {
                        ok = false;
                        break;
                    }
                    gx[i] = (c[e0] * ny[e1] - ny[e0] * c[e1]) / det;
                    gy[i] = (nx[e0] * c[e1] - c[e0] * nx[e1]) / det;
                    if (std::fabs(gx[i] - fx[i]) > 8.0f || std::fabs(gy[i] - fy[i]) > 8.0f)
                        ok = false;
                }
                if (ok)
                {
                    for (int i = 0; i < 3; ++i)
                    {
                        Vertex vtx{};
                        vtx.x = gx[i];
                        vtx.y = gy[i];
                        vtx.state = stIndex;
                        vtx.rec = rec;
                        vtx.flatRgba = rgba(v[2]);
                        m_vertices.push_back(vtx);
                    }
                    ++m_statTris;
                    return;
                }
            }
            quad(static_cast<float>(minX), static_cast<float>(minY), static_cast<float>(maxX + 1), static_cast<float>(maxY + 1), rec,
                 rgba(v[2]), 0u, 0u);
            return;
        }
        if (kind == GSK_SPRITE)
        {
            const GSVertex &v0 = batch.vertices[0], &v1 = batch.vertices[1];
            int x0 = static_cast<int>(v0.x) - (ctx.xyoffset.ofx >> 4), y0 = static_cast<int>(v0.y) - (ctx.xyoffset.ofy >> 4);
            int x1 = static_cast<int>(v1.x) - (ctx.xyoffset.ofx >> 4), y1 = static_cast<int>(v1.y) - (ctx.xyoffset.ofy >> 4);
            if (x0 > x1) std::swap(x0, x1);
            if (y0 > y1) std::swap(y0, y1);
            const int spanX = std::max(1, x1 - x0), spanY = std::max(1, y1 - y0);
            float u0f = 0, v0f = 0, u1f = 0, v1f = 0;
            if (textured)
            {
                if (st.prim.fst)
                {
                    u0f = static_cast<float>(v0.u >> 4); v0f = static_cast<float>(v0.v >> 4);
                    u1f = static_cast<float>(v1.u >> 4); v1f = static_cast<float>(v1.v >> 4);
                }
                else
                {
                    const float q0 = std::fabs(v0.q) > 1.0e-8f ? v0.q : 1.0f, q1 = std::fabs(v1.q) > 1.0e-8f ? v1.q : 1.0f;
                    u0f = (v0.s / q0) * static_cast<float>(st.textureWidth); v0f = (v0.t / q0) * static_cast<float>(st.textureHeight);
                    u1f = (v1.s / q1) * static_cast<float>(st.textureWidth); v1f = (v1.t / q1) * static_cast<float>(st.textureHeight);
                }
            }
            const uint32_t rec = static_cast<uint32_t>(m_records.size());
            const float r[REC_SPRITE_FLOATS] = {static_cast<float>(x0), static_cast<float>(y0), static_cast<float>(spanX),
                                                static_cast<float>(spanY), u0f, v0f, u1f, v1f};
            m_records.insert(m_records.end(), r, r + REC_SPRITE_FLOATS);
            quad(static_cast<float>(x0), static_cast<float>(y0), static_cast<float>(x0 + spanX), static_cast<float>(y0 + spanY), rec,
                 rgba(v1), static_cast<uint32_t>(v1.z), v1.fog);
            return;
        }
        const GSVertex &a = batch.vertices[0];
        if (st.prim.type == GS_PRIM_POINT)
        {
            const int px = static_cast<int>(a.x) - (ctx.xyoffset.ofx >> 4), py = static_cast<int>(a.y) - (ctx.xyoffset.ofy >> 4);
            quad(static_cast<float>(px), static_cast<float>(py), px + 1.0f, py + 1.0f, 0u, rgba(a), static_cast<uint32_t>(a.z), a.fog);
            return;
        }
        const GSVertex &b = batch.vertices[1];
        int x0 = static_cast<int>(a.x) - (ctx.xyoffset.ofx >> 4), y0 = static_cast<int>(a.y) - (ctx.xyoffset.ofy >> 4);
        const int x1 = static_cast<int>(b.x) - (ctx.xyoffset.ofx >> 4), y1 = static_cast<int>(b.y) - (ctx.xyoffset.ofy >> 4);
        const int dx = std::abs(x1 - x0), dy = -std::abs(y1 - y0), sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
        int err = dx + dy;
        const int total = std::max(1, std::max(std::abs(x1 - x0), std::abs(y1 - y0)));
        for (int step = 0; step < 8192; ++step)
        {
            const float t = static_cast<float>(step) / static_cast<float>(total);
            uint32_t c;
            if (st.prim.iip)
            {
                auto ch = [&](uint8_t p, uint8_t q) { return static_cast<uint32_t>(std::clamp(static_cast<int>(p + (q - p) * t), 0, 255)); };
                c = ch(a.r, b.r) | (ch(a.g, b.g) << 8) | (ch(a.b, b.b) << 16) | (ch(a.a, b.a) << 24);
            }
            else
                c = rgba(b);
            const uint32_t z = static_cast<uint32_t>(a.z + (b.z - a.z) * t);
            const uint32_t fog = static_cast<uint32_t>(std::clamp(static_cast<int>(a.fog + (b.fog - a.fog) * t), 0, 255));
            quad(static_cast<float>(x0), static_cast<float>(y0), x0 + 1.0f, y0 + 1.0f, 0u, c, z, fog);
            if (x0 == x1 && y0 == y1)
                break;
            const int e2 = 2 * err;
            if (e2 >= dy) { err += dy; x0 += sx; }
            if (e2 <= dx) { err += dx; y0 += sy; }
        }
    }

    // ------------------------------------------------------------------------------------------- GPU submission
    void submit(bool wait)
    {
        if (!m_ops.empty() && m_vramRes)
        {
            poll();
            auto buf = [&](const void *p, size_t n) -> UpBuf {
                UpBuf b = m_bufPool->take(m_dev, n ? n : 16);
                if (p && n && b.ptr)
                    std::memcpy(b.ptr, p, n);
                return b;
            };
            const UpBuf vb = buf(m_vertices.data(), m_vertices.size() * sizeof(Vertex));
            const UpBuf sb = buf(m_states.data(), m_states.size() * 4u);
            const UpBuf cb = buf(m_clut.data(), m_clut.size() * 4u);
            const UpBuf rb = buf(m_records.data(), m_records.size() * 4u);
            // native GPU path: lean vertices, the parts' bone overlays and constants, the skin output
            const UpBuf lvb = buf(m_lean.data(), m_lean.size() * sizeof(LeanVertex));
            const UpBuf skOv = buf(m_skinOv.data(), m_skinOv.size() * 4u);
            const UpBuf skCst = buf(m_skinCst.data(), m_skinCst.size());
            SkinOut *skOut = m_skinOutVerts ? skinOutBuffer(size_t(m_skinOutVerts) * sizeof(LeanVertex)) : nullptr;
            D3D12_RESOURCE_STATES skState = D3D12_RESOURCE_STATE_COMMON;
            Cmd &cmd = acquireCmd();
            cmd.alloc->Reset();
            ID3D12GraphicsCommandList *cl = cmd.list;
            cl->Reset(cmd.alloc, nullptr);
            Shadow *shadow = m_curShadow;
            m_curShadow = nullptr;

            auto transition = [&](ID3D12Resource *r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
                D3D12_RESOURCE_BARRIER t{};
                t.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                t.Transition.pResource = r;
                t.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                t.Transition.StateBefore = a;
                t.Transition.StateAfter = b;
                cl->ResourceBarrier(1, &t);
            };
            auto uavBarrier = [&] {
                D3D12_RESOURCE_BARRIER u{};
                u.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
                u.UAV.pResource = nullptr;
                cl->ResourceBarrier(1, &u);
            };
            transition(m_vramRes, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            transition(m_pool, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            if (shadow)
                transition(shadow->res, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            if (m_smpHeap)
            {
                ID3D12DescriptorHeap *heaps[2] = {m_gpuHeap, m_smpHeap};
                cl->SetDescriptorHeaps(2, heaps);
            }
            else
                cl->SetDescriptorHeaps(1, &m_gpuHeap);
            cl->SetGraphicsRootSignature(m_rootSig);
            cl->SetComputeRootSignature(m_rootSig);
            const D3D12_GPU_VIRTUAL_ADDRESS vram = m_vramRes->GetGPUVirtualAddress(), pool = m_pool->GetGPUVirtualAddress();
            for (int g = 0; g < 2; ++g)
            {
                auto srv = [&](UINT i, D3D12_GPU_VIRTUAL_ADDRESS a) {
                    if (g) cl->SetGraphicsRootShaderResourceView(i, a); else cl->SetComputeRootShaderResourceView(i, a);
                };
                auto uav = [&](UINT i, D3D12_GPU_VIRTUAL_ADDRESS a) {
                    if (g) cl->SetGraphicsRootUnorderedAccessView(i, a); else cl->SetComputeRootUnorderedAccessView(i, a);
                };
                uav(1, vram);
                uav(2, pool);
                srv(3, m_swz.res->GetGPUVirtualAddress());
                srv(4, vb.res->GetGPUVirtualAddress());
                srv(5, sb.res->GetGPUVirtualAddress());
                srv(6, cb.res->GetGPUVirtualAddress());
                srv(7, rb.res->GetGPUVirtualAddress());
                srv(8, m_swz.res->GetGPUVirtualAddress());
                srv(10, lvb.res->GetGPUVirtualAddress());
            }
            cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            auto skinTo = [&](D3D12_RESOURCE_STATES want) {
                if (skOut && skOut->res && skState != want)
                {
                    transition(skOut->res, skState, want);
                    skState = want;
                }
            };

            bool inPass = false, computing = false;
            TargetP passT;
            GpuTexP passZ;
            ID3D12PipelineState *curPso = nullptr;
            std::vector<int> snapSlots;
            auto setPso = [&](ID3D12PipelineState *p) {
                if (curPso != p)
                {
                    cl->SetPipelineState(p);
                    curPso = p;
                }
            };
            auto endPass = [&] {
                if (inPass)
                    uavBarrier(); // the pass's target writes visible to what follows
                inPass = false;
                passT.reset();
                passZ.reset();
            };
            std::vector<std::pair<int, std::pair<uint32_t, uint32_t>>> otPubs;
            auto encodeCompute = [&](const Op &op) {
                computing = true;
                if (op.kind == Op::DecodeRT && m_otOn && m_hiSynced && m_hiT && op.t == m_hiT && m_kOtRgba)
                {
                    // PES6_OWN_TARGET: the frame target is read (its copy to the display): what was drawn into it since the
                    // last run is patched into our copy (the HUD, at the GS's resolution), which then goes to the window
                    const uint32_t W = m_hiT->w, H = m_hiT->h, HW = m_hiW, HH = m_hiH;
                    const uint32_t PH = std::min<uint32_t>(HH, uint32_t(double(std::max<uint32_t>(m_otVisH, 1u)) * double(HH) / double(H) + 0.5)); // (the visible rows)
                    const size_t n = size_t(HW) * PH * 4u;
                    static const bool noRb = [] { const char *e = std::getenv("PES6_OT_NORB"); return e && e[0] == '1'; }();
                    const int slot = noRb ? -1 : otReadback(n);
                    if (slot >= 0)
                    {
                        if (!m_otOut || m_otOutSize < n)
                        {
                            release(m_otOut);
                            D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
                            D3D12_RESOURCE_DESC rd{};
                            rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
                            rd.Width = n;
                            rd.Height = 1;
                            rd.DepthOrArraySize = 1;
                            rd.MipLevels = 1;
                            rd.SampleDesc.Count = 1;
                            rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
                            rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
                            if (FAILED(m_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                                                      __uuidof(ID3D12Resource), reinterpret_cast<void **>(&m_otOut))))
                                m_otOut = nullptr;
                            m_otOutSize = m_otOut ? n : 0u;
                        }
                        if (m_otOut)
                        {
                            setPso(m_kOtRgba);
                            const uint32_t kr[6] = {W, H, HW, HH, PH, m_hiT->psm};
                            cl->SetComputeRoot32BitConstants(0, 6, kr, 0);
                            cl->SetComputeRootDescriptorTable(9, table(m_hiT->tex.get(), m_hiZTex.get()));
                            cl->SetComputeRootDescriptorTable(17, table4(m_hiC.get(), m_hiZ.get(), m_refC.get(), m_refZ.get()));
                            cl->SetComputeRootUnorderedAccessView(18, m_otOut->GetGPUVirtualAddress());
                            cl->Dispatch((HW + 7u) / 8u, (PH + 7u) / 8u, 1);
                            transition(m_otOut, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
                            cl->CopyBufferRegion(m_otRb[slot].res, 0, m_otOut, 0, n);
                            transition(m_otOut, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                            otPubs.push_back({slot, {HW, PH}});
                            ++m_statOtPub;
                        }
                        else
                        {
                            std::lock_guard<std::mutex> lk(m_otMutex);
                            m_otRb[slot].busy = false;
                        }
                    }
                }
                if (op.kind == Op::Expand)
                {
                    // native GPU path: texture of state k.off -> RGBA8 (after its Decode, which comes first)
                    if (op.ltex->readable) // (a reused texture: back to the writable state)
                        transition(op.ltex->res, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    setPso(m_kExpand);
                    const uint32_t prm[4] = {0u, op.k.w, op.k.h, op.k.off};
                    cl->SetComputeRoot32BitConstants(0, 4, prm, 0);
                    cl->SetComputeRootDescriptorTable(13, table1(op.ltex->slot));
                    cl->Dispatch((op.k.w + 15u) / 16u, (op.k.h + 15u) / 16u, 1);
                    if (!op.ltex->mipSlots.empty() && m_kMip)
                    {
                        // (PES6_RENDERER=own) the mip levels, each from the one above
                        setPso(m_kMip);
                        uint32_t sw = op.k.w, sh = op.k.h;
                        for (size_t l = 0; l < op.ltex->mipSlots.size() && op.ltex->mipSlots[l] != ~0u; ++l)
                        {
                            uavBarrier();
                            const uint32_t dw = std::max<uint32_t>(sw >> 1, 1u), dh = std::max<uint32_t>(sh >> 1, 1u);
                            const uint32_t mp[4] = {dw, dh, sw, sh};
                            cl->SetComputeRoot32BitConstants(0, 4, mp, 0);
                            cl->SetComputeRootDescriptorTable(13, table1(l == 0 ? op.ltex->slot : op.ltex->mipSlots[l - 1]));
                            cl->SetComputeRootDescriptorTable(15, table1(op.ltex->mipSlots[l]));
                            cl->Dispatch((dw + 7u) / 8u, (dh + 7u) / 8u, 1);
                            sw = dw;
                            sh = dh;
                        }
                        ++m_statMips;
                    }
                    transition(op.ltex->res, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                    op.ltex->readable = true;
                    return;
                }
                if (op.kind == Op::Skin)
                {
                    if (!skOut || !skOut->res || !m_meshBuf.res)
                        return;
                    skinTo(D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    setPso(m_kSkin);
                    struct
                    {
                        uint32_t img, cst, out, n, st, ov, pad1, pad2;
                        float ofx, ofy, sx, sy;
                    } sp{op.k.x0, op.k.y0, op.k.off, op.k.h, op.k.w, op.k.tw, 0u, 0u, op.sk[0], op.sk[1], op.sk[2], op.sk[3]};
                    cl->SetComputeRoot32BitConstants(0, 12, &sp, 0);
                    cl->SetComputeRootShaderResourceView(3, m_meshBuf.res->GetGPUVirtualAddress());
                    cl->SetComputeRootShaderResourceView(4, skCst.res->GetGPUVirtualAddress());
                    cl->SetComputeRootShaderResourceView(5, (m_skinOv.empty() ? m_meshBuf.res : skOv.res)->GetGPUVirtualAddress());
                    cl->SetComputeRootUnorderedAccessView(1, skOut->res->GetGPUVirtualAddress());
                    cl->Dispatch((op.k.h + 63u) / 64u, 1, 1);
                    // (no barrier: parts write their own ranges of the output; the transition before the draws orders them)
                    cl->SetComputeRootShaderResourceView(3, m_swz.res->GetGPUVirtualAddress());
                    cl->SetComputeRootShaderResourceView(4, vb.res->GetGPUVirtualAddress());
                    cl->SetComputeRootShaderResourceView(5, sb.res->GetGPUVirtualAddress());
                    cl->SetComputeRootUnorderedAccessView(1, vram);
                    return;
                }
                if (op.kind == Op::Convert)
                {
                    setPso(m_kernels[KConvert]);
                    cl->SetComputeRootDescriptorTable(9, table(op.z->tex.get(), op.t->tex.get()));
                    cl->SetComputeRootShaderResourceView(8, m_convMap.res->GetGPUVirtualAddress() + uint64_t(op.k.psm) * 4096u * 2u);
                }
                else
                {
                    const int k = op.kind == Op::Load ? KLoad : op.kind == Op::Store ? KStore : op.kind == Op::Decode ? KDecode : KDecodeRT;
                    setPso(m_kernels[k]);
                    cl->SetComputeRootUnorderedAccessView(1, op.shadow && shadow ? shadow->res->GetGPUVirtualAddress() : vram);
                    if (op.kind != Op::Decode)
                        cl->SetComputeRootDescriptorTable(9, table(op.t->tex.get(), op.t->tex.get()));
                }
                cl->SetComputeRoot32BitConstants(0, 11, &op.k, 0);
                cl->Dispatch((op.k.w + 15u) / 16u, (op.k.h + 15u) / 16u, 1);
                uavBarrier(); // every kernel may touch memory the next one reads
                if (op.shadow && shadow)
                    cl->SetComputeRootUnorderedAccessView(1, vram);
                if (op.kind == Op::Convert)
                    cl->SetComputeRootShaderResourceView(8, m_swz.res->GetGPUVirtualAddress());
            };
            std::vector<char> done(m_ops.size(), 0);
            for (size_t oi = 0; oi < m_ops.size(); ++oi)
            {
                if (done[oi])
                    continue;
                const Op &op = m_ops[oi];
                uint32_t scW = 0, scH = 0;
                uint32_t visH = 0;
                if (op.kind == Op::Draw && m_sceneOn && op.skinOut && op.z)
                {
                    const uint32_t sy = m_states[op.ownSt + GSW_SCISSORY];
                    visH = std::min<uint32_t>(op.t->h, (sy >> 16) + 1u);
                    sceneSize(op.t->w, op.t->h, visH, scW, scH);
                }
                if (op.kind == Op::Draw && m_sceneOn && op.skinOut && op.z && skOut && skOut->res && skCst.res &&
                    sceneTargets(scW, scH, op.t->w, op.t->h))
                {
                    // phase C: from a model part on, the lean draws into this target (parts, native strips, the GPU path's
                    // triangles and sprites) in our supersampled copy of it; the producers in between go first
                    endPass();
                    std::vector<size_t> run;
                    for (size_t j = oi; j < m_ops.size(); ++j)
                    {
                        if (done[j])
                            continue;
                        const Op &o = m_ops[j];
                        if (o.kind == Op::Draw && o.lean && o.t == op.t && o.zTex == op.zTex)
                            run.push_back(j);
                        else if (o.kind == Op::Skin || o.kind == Op::Expand || o.kind == Op::Decode)
                        {
                            encodeCompute(o);
                            done[j] = 1;
                        }
                        else
                            break;
                    }
                    const uint32_t W = op.t->w, H = op.t->h, HW = scW, HH = scH;
                    const uint32_t sti = op.ownSt;
                    // seed: everything, or (our target, the same target as the last run) only what changed since
                    const bool patch = m_otOn && m_hiSynced && m_hiT == op.t;
                    setPso(m_kSceneSeed);
                    computing = true;
                    const uint32_t kp[5] = {W, H, HW, HH, patch ? 1u : 0u};
                    cl->SetComputeRoot32BitConstants(0, 5, kp, 0);
                    cl->SetComputeRootDescriptorTable(9, table(op.t->tex.get(), op.zTex.get()));
                    cl->SetComputeRootDescriptorTable(17, table4(m_hiC.get(), m_hiZ.get(), m_refC.get(), m_refZ.get()));
                    cl->Dispatch((HW + 7u) / 8u, (HH + 7u) / 8u, 1);
                    uavBarrier();
                    ++(patch ? m_statOtPatch : m_statOtSeed);
                    computing = false;
                    // the draws, as in the target's own pass but at the copy's size
                    skinTo(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                    const D3D12_VIEWPORT vp{0.0f, 0.0f, float(HW), float(HH), 0.0f, 1.0f};
                    const D3D12_RECT sc{0, 0, LONG(HW), LONG(HH)};
                    cl->RSSetViewports(1, &vp);
                    cl->RSSetScissorRects(1, &sc);
                    cl->SetGraphicsRootDescriptorTable(9, table(m_hiC.get(), m_hiZ.get()));
                    {
                        const float fx = float(W) / float(HW), fy = float(H) / float(HH);
                        uint32_t kf[3] = {0u, 0u, 1u};
                        std::memcpy(&kf[0], &fx, 4);
                        std::memcpy(&kf[1], &fy, 4);
                        cl->SetGraphicsRoot32BitConstants(0, 3, kf, 12);
                    }
                    for (size_t k : run)
                    {
                        const Op &o = m_ops[k];
                        setPso(o.own ? m_ownPso : m_leanPso);
                        if (o.own)
                        {
                            cl->SetGraphicsRootShaderResourceView(14, skCst.res->GetGPUVirtualAddress());
                            cl->SetGraphicsRoot32BitConstant(0, o.ownCst, 15);
                        }
                        cl->SetGraphicsRootShaderResourceView(10, (o.skinOut ? skOut->res : lvb.res)->GetGPUVirtualAddress());
                        cl->SetGraphicsRootDescriptorTable(11, table1(o.ltex && o.ltex->readable ? o.ltex->srvSlot : m_leanDummy->srvSlot));
                        D3D12_GPU_DESCRIPTOR_HANDLE sg = m_smpHeap->GetGPUDescriptorHandleForHeapStart();
                        sg.ptr += uint64_t(o.smp) * m_smpSize;
                        cl->SetGraphicsRootDescriptorTable(12, sg);
                        cl->SetGraphicsRoot32BitConstant(0, o.vStart, 0);
                        cl->DrawInstanced(o.vCount, 1, 0, 0);
                        ++m_statSceneDraws;
                    }
                    cl->SetGraphicsRoot32BitConstant(0, 0u, 14);
                    uavBarrier();
                    // resolve
                    setPso(m_kSceneResolve);
                    computing = true;
                    const uint32_t rp[5] = {W, H, HW, HH, sti};
                    cl->SetComputeRoot32BitConstants(0, 5, rp, 0);
                    cl->SetComputeRootDescriptorTable(9, table(op.t->tex.get(), op.zTex.get()));
                    cl->SetComputeRootDescriptorTable(17, table4(m_hiC.get(), m_hiZ.get(), m_refC.get(), m_refZ.get()));
                    cl->Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1);
                    uavBarrier();
                    m_hiT = op.t;
                    m_hiZTex = op.zTex;
                    m_otVisH = visH;
                    m_hiSynced = true;
                    for (size_t k : run)
                        done[k] = 1;
                    m_statPasses += 3;
                    ++m_statSceneRuns;
                    continue;
                }
                if (op.kind == Op::Draw && op.ownMs && op.z && skOut && skOut->res && skCst.res && m_ownMsOn && ownMsTargets(op.t->w, op.t->h))
                {
                    // phase 1b (3.1): the run of our draws into this target in an MSAA pass of its own; the producers in
                    // between (skin, texture decode/expand) go first
                    endPass();
                    std::vector<size_t> run;
                    for (size_t j = oi; j < m_ops.size(); ++j)
                    {
                        if (done[j])
                            continue;
                        const Op &o = m_ops[j];
                        if (o.kind == Op::Draw && o.ownMs && o.t == op.t && o.zTex == op.zTex)
                            run.push_back(j);
                        else if (o.kind == Op::Skin || o.kind == Op::Expand || o.kind == Op::Decode)
                        {
                            encodeCompute(o);
                            done[j] = 1;
                        }
                        else
                            break;
                    }
                    computing = false;
                    const uint32_t W = op.t->w, H = op.t->h;
                    const uint32_t zpsm = (m_states[op.ownSt + GSW_ZBUF] >> 9u) & 63u;
                    const float zdiv = (zpsm == 50u || zpsm == 58u) ? 65536.0f : zpsm == 49u ? 16777216.0f : 4294967296.0f;
                    const uint32_t zmask = (zpsm == 50u || zpsm == 58u) ? 0xFFFFu : zpsm == 49u ? 0xFFFFFFu : 0xFFFFFFFFu;
                    uint32_t zk[2];
                    std::memcpy(&zk[0], &zdiv, 4);
                    zk[1] = zmask;
                    skinTo(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
                    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = m_dsvHeap->GetCPUDescriptorHandleForHeapStart();
                    cl->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
                    const float zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                    cl->ClearRenderTargetView(rtv, zero, 0, nullptr);
                    const D3D12_VIEWPORT vp{0.0f, 0.0f, float(W), float(H), 0.0f, 1.0f};
                    const D3D12_RECT sc{0, 0, LONG(W), LONG(H)};
                    cl->RSSetViewports(1, &vp);
                    cl->RSSetScissorRects(1, &sc);
                    setPso(m_ownZInitPso);
                    cl->SetGraphicsRootDescriptorTable(9, table(op.t->tex.get(), op.zTex.get()));
                    cl->SetGraphicsRoot32BitConstants(0, 2, zk, 12);
                    cl->DrawInstanced(3, 1, 0, 0);
                    cl->SetGraphicsRootShaderResourceView(10, skOut->res->GetGPUVirtualAddress());
                    cl->SetGraphicsRootShaderResourceView(14, skCst.res->GetGPUVirtualAddress());
                    for (size_t k : run)
                    {
                        const Op &o = m_ops[k];
                        // per draw, as the GS state says: Z test and write, blend (the usual (Cs - Cd) * As + Cd only)
                        const uint32_t *w = &m_states[o.ownSt];
                        const uint32_t ztst = (w[GSW_TEST] >> 17u) & 3u, zmsk = (w[GSW_ZBUF] >> 15u) & 1u;
                        const bool blend = (w[GSW_FLAGS] & GSF_ABE) != 0u && (w[GSW_ALPHA] & 0xFFu) == 0x44u;
                        ID3D12PipelineState *ps = ownMsPso(blend ? 1 : 0, ztst, zmsk ? 0 : 1);
                        if (!ps)
                            continue;
                        setPso(ps);
                        cl->SetGraphicsRootDescriptorTable(11, table1(o.ltex && o.ltex->readable ? o.ltex->srvSlot : m_leanDummy->srvSlot));
                        D3D12_GPU_DESCRIPTOR_HANDLE sg = m_smpHeap->GetGPUDescriptorHandleForHeapStart();
                        sg.ptr += uint64_t(o.smp) * m_smpSize;
                        cl->SetGraphicsRootDescriptorTable(12, sg);
                        cl->SetGraphicsRoot32BitConstant(0, o.ownCst, 15);
                        cl->SetGraphicsRoot32BitConstant(0, o.vStart, 0);
                        cl->DrawInstanced(o.vCount, 1, 0, 0);
                    }
                    cl->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
                    transition(m_msC->res, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                    transition(m_msD->res, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                    setPso(m_kOwnComp);
                    computing = true;
                    const uint32_t cp[5] = {W, H, op.ownSt, zk[0], m_ownSamples};
                    cl->SetComputeRoot32BitConstants(0, 5, cp, 0);
                    cl->SetComputeRootDescriptorTable(9, table(op.t->tex.get(), op.zTex.get()));
                    cl->SetComputeRootDescriptorTable(16, table(m_msC.get(), m_msD.get()));
                    cl->Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1);
                    uavBarrier();
                    transition(m_msC->res, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
                    transition(m_msD->res, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);
                    for (size_t k : run)
                        done[k] = 1;
                    m_statPasses += 2;
                    ++m_statOwnRuns;
                    continue;
                }
                if (op.kind == Op::Draw)
                {
                    if (!inPass || passT != op.t || passZ != op.zTex)
                    {
                        endPass();
                        // session 46: the decodes of a run of draws into the same targets are encoded before its pass
                        if (m_hoist)
                            for (size_t j = oi + 1; j < m_ops.size(); ++j)
                            {
                                const Op &o = m_ops[j];
                                if (o.kind == Op::Decode || o.kind == Op::Expand || o.kind == Op::Skin ||
                                    (o.kind == Op::DecodeRT && m_hoistRt && o.t != op.t && o.t->tex != op.zTex))
                                {
                                    encodeCompute(o);
                                    done[j] = 1;
                                    ++m_statHoisted;
                                }
                                else if (o.kind != Op::Draw || o.t != op.t || o.zTex != op.zTex)
                                    break;
                            }
                        computing = false;
                        setPso(m_pso);
                        const float w = float(op.t->w), h = float(op.t->h);
                        const D3D12_VIEWPORT vp{0.0f, 0.0f, w, h, 0.0f, 1.0f};
                        const D3D12_RECT sc{0, 0, LONG(op.t->w), LONG(op.t->h)};
                        cl->RSSetViewports(1, &vp);
                        cl->RSSetScissorRects(1, &sc);
                        const float sx = 2.0f / w, sy = 2.0f / h;
                        uint32_t k[3] = {0u, 0u, 0u};
                        std::memcpy(&k[1], &sx, 4);
                        std::memcpy(&k[2], &sy, 4);
                        cl->SetGraphicsRoot32BitConstants(0, 3, k, 0);
                        cl->SetGraphicsRoot32BitConstant(0, 0u, 14);
                        cl->SetGraphicsRootDescriptorTable(9, table(op.t->tex.get(), op.zTex.get()));
                        inPass = true;
                        passT = op.t;
                        passZ = op.zTex;
                        ++m_statPasses;
                    }
                    else if (computing)
                    {
                        // a kernel ran inside the run (not hoisted): back to the pass's state
                        computing = false;
                        setPso(m_pso);
                    }
                    if (op.lean)
                    {
                        if (op.skinOut)
                        {
                            if (!skOut || !skOut->res)
                                continue;
                            skinTo(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                        }
                        setPso(op.own ? m_ownPso : m_leanPso);
                        if (op.own)
                        {
                            cl->SetGraphicsRootShaderResourceView(14, skCst.res->GetGPUVirtualAddress());
                            cl->SetGraphicsRoot32BitConstant(0, op.ownCst, 15);
                        }
                        cl->SetGraphicsRootShaderResourceView(10, (op.skinOut ? skOut->res : lvb.res)->GetGPUVirtualAddress());
                        cl->SetGraphicsRootDescriptorTable(11, table1(op.ltex && op.ltex->readable ? op.ltex->srvSlot : m_leanDummy->srvSlot));
                        D3D12_GPU_DESCRIPTOR_HANDLE sg = m_smpHeap->GetGPUDescriptorHandleForHeapStart();
                        sg.ptr += uint64_t(op.smp) * m_smpSize;
                        cl->SetGraphicsRootDescriptorTable(12, sg);
                    }
                    else
                        setPso(m_pso);
                    cl->SetGraphicsRoot32BitConstant(0, op.vStart, 0);
                    cl->DrawInstanced(op.vCount, 1, 0, 0);
                    continue;
                }
                endPass();
                if (op.kind == Op::Snapshot)
                {
                    const int slot = static_cast<int>(op.k.off);
                    transition(m_vramRes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
                    cl->CopyBufferRegion(m_snap[slot].buf, 0, m_vramRes, 0, m_vramSize);
                    transition(m_vramRes, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    snapSlots.push_back(slot);
                    continue;
                }
                encodeCompute(op);
            }
            endPass();
            skinTo(D3D12_RESOURCE_STATE_COMMON);
            transition(m_vramRes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
            transition(m_pool, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
            if (shadow)
                transition(shadow->res, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
            if (FAILED(cl->Close()))
                std::fprintf(stderr, "[gs:fast] command list close failed\n");
            ID3D12CommandList *lists[] = {cl};
            m_queue->ExecuteCommandLists(1, lists);
            const uint64_t fv = ++m_fenceValue;
            m_queue->Signal(m_fence, fv);
            cmd.fence = fv;
            if (skOut)
                skOut->fence = fv;
            m_gy->submitted.store(fv);
            {
                std::shared_ptr<BufPool> bp = m_bufPool;
                std::lock_guard<std::mutex> lock(m_doneMutex);
                m_done.push_back({fv, [bp, vb, sb, cb, rb, shadow, lvb, skOv, skCst] {
                                      bp->give(lvb);
                                      bp->give(skOv);
                                      bp->give(skCst);
                                      bp->give(vb);
                                      bp->give(sb);
                                      bp->give(cb);
                                      bp->give(rb);
                                      if (shadow)
                                          shadow->busy.store(false, std::memory_order_release);
                                  }});
                for (const auto &pb : otPubs)
                    m_done.push_back({fv, [this, pb] {
                                          // PES6_OWN_TARGET: our picture to the window (the hi-res picture slot, gsHwScale > 1)
                                          // (the readback slot itself is handed over, no copy: it stays out of use while the
                                          // window shows it, gsHwHiResLazyOn; else a copy)
                                          std::vector<uint8_t> px;
                                          const uint8_t *view = nullptr;
                                          static const bool lazy = gsHwHiResLazyOn();
                                          {
                                              std::lock_guard<std::mutex> lk(m_otMutex);
                                              OtRb &r = m_otRb[pb.first];
                                              const size_t n = size_t(pb.second.first) * pb.second.second * 4u;
                                              if (r.ptr && r.size >= n)
                                              {
                                                  if (lazy)
                                                      view = r.ptr;
                                                  else
                                                      px.assign(r.ptr, r.ptr + n);
                                              }
                                              if (!view)
                                                  r.busy = false;
                                          }
                                          if (view || !px.empty())
                                          {
                                              const uint32_t pw = pb.second.first, ph = pb.second.second;
                                              pes6RecFrame(view ? view : px.data(), pw, ph); // PES6_REC (opt-in)
                                              if (view)
                                              {
                                                  gsHwPublishHiResView(view, pw, ph);
                                                  std::lock_guard<std::mutex> lk(m_otMutex);
                                                  if (m_otShown >= 0 && m_otShown != pb.first)
                                                      m_otRb[m_otShown].busy = false; // (no longer shown)
                                                  m_otShown = pb.first;
                                              }
                                              else
                                                  gsHwPublishHiResFrame(px, pw, ph);
                                              if (gsHwScale() <= 1u)
                                              {
                                                  gsHwSetScale(2u);
                                                  if (m_otToggles++ < 20)
                                                      std::fprintf(stderr, "[own:target] window shows our picture (%ux%u)\n", pw, ph);
                                              }
                                              m_otLastPubMs.store(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                                      std::chrono::steady_clock::now().time_since_epoch()).count());
                                          }
                                      }});
                for (int slot : snapSlots)
                    m_done.push_back({fv, [this, slot] {
                                          std::lock_guard<std::mutex> lk(m_snapMutex);
                                          m_snapLatest.store(slot, std::memory_order_release);
                                          m_snapBusy[slot] = false;
                                      }});
            }
            m_inflight.push_back({fv, m_recAll, m_recWrite});
            m_recAll.reset();
            m_recWrite.reset();
            m_ops.clear();
            m_vertices.clear();
            m_states.clear();
            m_records.clear();
            m_clut.clear();
            m_lean.clear();
            m_skinOv.clear();
            m_skinCst.clear();
            m_skinOutVerts = 0;
            m_lastState = ~0u;
            m_clutVersion = ~0u;
            ++m_statSubmits;
            ++m_submitsAll;
            // lean textures: kept across submits, the old ones dropped when the cache is over its size
            if (m_leanBytes > kLeanCacheBytes || (m_submitsAll & 63u) == 0u)
                for (auto it = m_leanTex.begin(); it != m_leanTex.end();)
                {
                    const bool old = m_submitsAll - it->second.used > (m_leanBytes > kLeanCacheBytes ? 4u : 256u);
                    if (old)
                    {
                        m_leanBytes -= it->second.bytes;
                        if (m_leanFree.size() < 4096u)
                            m_leanFree.emplace(std::make_pair(it->second.w, it->second.h), std::make_pair(it->second.tex, fv));
                        it = m_leanTex.erase(it);
                    }
                    else
                        ++it;
                }
        }
        if (wait && m_fenceValue)
        {
            waitFence(m_fenceValue);
            poll();
            m_pendingVramOps = m_pendingVramWrites = false;
            m_inflight.clear();
        }
        if (m_stats)
            stats();
    }

    void stats()
    {
        static auto last = std::chrono::steady_clock::now();
        const auto now = std::chrono::steady_clock::now();
        const double dt = std::chrono::duration<double>(now - last).count();
        if (dt < 2.0)
            return;
        last = now;
        std::fprintf(stderr, "[gs:fast] %.1fs prims=%llu tris=%llu submits=%llu passes=%llu loads=%llu stores=%llu decodes=%llu (direct %llu, hoisted %llu) "
                             "converts=%llu fbtex=%llu pagewaits=%llu snaps=%llu/%llu busy=%llu locked=%llu targets=%zu pool=%.1fMB\n",
                     dt, (unsigned long long)m_statPrims, (unsigned long long)m_statTris, (unsigned long long)m_statSubmits,
                     (unsigned long long)m_statPasses, (unsigned long long)m_statLoads, (unsigned long long)m_statStores,
                     (unsigned long long)m_statDecodes, (unsigned long long)m_statDirect, (unsigned long long)m_statHoisted,
                     (unsigned long long)m_statConverts, (unsigned long long)m_statFbTex, (unsigned long long)m_statPageWaits,
                     (unsigned long long)m_statSnapQueued, (unsigned long long)m_statSnapShown.load(), (unsigned long long)m_statSnapBusy,
                     (unsigned long long)m_statSnapLocked.load(), m_targets.size(), m_poolUsed * 4.0 / 1048576.0);
        if (m_leanOn)
        {
            std::fprintf(stderr, "[gs:fast] lean: strips=%llu tris=%llu sprites=%llu fallback=%llu skin parts=%llu dropped=%llu mesh uploads=%llu expands=%llu (reused %llu) cache=%zu/%.1fMB free=%zu\n",
                         (unsigned long long)m_statLeanStrips, (unsigned long long)m_statLeanTris, (unsigned long long)m_statLeanSprites,
                         (unsigned long long)m_statLeanFallback, (unsigned long long)m_statSkinParts, (unsigned long long)m_statSkinDropped,
                         (unsigned long long)m_statSkinUploads, (unsigned long long)m_statExpands, (unsigned long long)m_statLeanReused, m_leanTex.size(), m_leanBytes / 1048576.0, m_leanFree.size());
            m_statLeanStrips = m_statLeanTris = m_statLeanSprites = m_statLeanFallback = m_statSkinParts = m_statSkinDropped = 0;
            m_statSkinUploads = m_statExpands = m_statLeanReused = 0;
            if (m_ownOn)
                std::fprintf(stderr, "[gs:fast] own: parts=%llu mipmapped=%llu msaa runs=%llu\n", (unsigned long long)m_statOwn,
                             (unsigned long long)m_statMips, (unsigned long long)m_statOwnRuns);
            m_statOwn = m_statMips = m_statOwnRuns = 0;
            if (m_sceneOn)
                std::fprintf(stderr, "[gs:fast] scene: runs=%llu draws=%llu seeds=%llu patches=%llu published=%llu gs-skipped=%llu\n", (unsigned long long)m_statSceneRuns,
                             (unsigned long long)m_statSceneDraws, (unsigned long long)m_statOtSeed, (unsigned long long)m_statOtPatch,
                             (unsigned long long)m_statOtPub, (unsigned long long)m_statPresentSkipped);
            m_statSceneRuns = m_statSceneDraws = m_statOtSeed = m_statOtPatch = m_statOtPub = m_statPresentSkipped = 0;
            std::fprintf(stderr, "[gs:fast] lean fallback: prim=%llu fst=%llu date=%llu fbpsm=%llu clamp=%llu nativetex=%llu\n",
                         (unsigned long long)m_statFbWhy[0], (unsigned long long)m_statFbWhy[1], (unsigned long long)m_statFbWhy[2],
                         (unsigned long long)m_statFbWhy[3], (unsigned long long)m_statFbWhy[4], (unsigned long long)m_statNativeTex);
            for (auto &v : m_statFbWhy)
                v = 0;
            m_statNativeTex = 0;
        }
        m_statPrims = m_statTris = m_statSubmits = m_statPasses = m_statLoads = m_statStores = m_statDecodes = m_statDirect = 0;
        m_statHoisted = m_statConverts = m_statFbTex = m_statPageWaits = m_statSnapQueued = m_statSnapBusy = 0;
        m_statSnapShown = 0;
        m_statSnapLocked = 0;
    }

    // a sprite whose every pixel reads exactly its own texel of the frame it draws into (gs_fast_metal.mm readsOwnPixel)
    static bool readsOwnPixel(const GSPrimitiveBatch &b)
    {
        const GSDrawState &st = b.state;
        const GSContext &c = st.context;
        if (st.prim.type != GS_PRIM_SPRITE || !st.prim.fst || st.linearFilter || b.vertexCount != 2u)
            return false;
        if (c.tex0.tbp0 != (c.frame.fbp << 5) || c.tex0.psm != c.frame.psm || std::max<uint32_t>(c.tex0.tbw, 1u) != std::max<uint32_t>(c.frame.fbw, 1u))
            return false;
        const GSVertex &a = b.vertices[0], &e = b.vertices[1];
        const float ofx = float(c.xyoffset.ofx >> 4), ofy = float(c.xyoffset.ofy >> 4);
        const float x0 = std::min(a.x, e.x) - ofx, x1 = std::max(a.x, e.x) - ofx;
        const float y0 = std::min(a.y, e.y) - ofy, y1 = std::max(a.y, e.y) - ofy;
        const float u0 = float(a.x <= e.x ? a.u : e.u) / 16.0f, u1 = float(a.x <= e.x ? e.u : a.u) / 16.0f;
        const float v0 = float(a.y <= e.y ? a.v : e.v) / 16.0f, v1 = float(a.y <= e.y ? e.v : a.v) / 16.0f;
        if (u0 != x0 || u1 != x1 || v0 != y0 || v1 != y1 || x1 <= x0 || y1 <= y0)
            return false;
        const float tw = float(1u << std::min<uint32_t>(c.tex0.tw, 10u)), th = float(1u << std::min<uint32_t>(c.tex0.th, 10u));
        if (x0 < 0.0f || y0 < 0.0f || x1 > tw || y1 > th)
            return false;
        const uint32_t wms = uint32_t(c.clamp & 3u), wmt = uint32_t((c.clamp >> 2) & 3u);
        const uint32_t minu = uint32_t((c.clamp >> 4) & 0x3FFu), maxu = uint32_t((c.clamp >> 14) & 0x3FFu);
        const uint32_t minv = uint32_t((c.clamp >> 24) & 0x3FFu), maxv = uint32_t((c.clamp >> 34) & 0x3FFu);
        if (wms == 3u || wmt == 3u)
            return false;
        if (wms == 2u && (x0 < float(minu) || std::ceil(x1) - 1.0f > float(maxu)))
            return false;
        if (wmt == 2u && (y0 < float(minv) || std::ceil(y1) - 1.0f > float(maxv)))
            return false;
        return true;
    }

    static bool is16(uint32_t psm)
    {
        return psm == GS_PSM_CT16 || psm == GS_PSM_CT16S || psm == GS_PSM_Z16 || psm == GS_PSM_Z16S;
    }
    static uint32_t addr16(uint32_t psm, uint32_t x, uint32_t y)
    {
        switch (psm)
        {
        case GS_PSM_CT16: return GSPSMCT16::addrPSMCT16(0u, 1u, x, y);
        case GS_PSM_CT16S: return GSPSMCT16::addrPSMCT16S(0u, 1u, x, y);
        case GS_PSM_Z16: return GSPSMCT16::addrPSMZ16(0u, 1u, x, y);
        default: return GSPSMCT16::addrPSMZ16S(0u, 1u, x, y);
        }
    }
    static uint32_t idx16(uint32_t psm)
    {
        return psm == GS_PSM_CT16 ? 0u : psm == GS_PSM_CT16S ? 1u : psm == GS_PSM_Z16 ? 2u : 3u;
    }
    // page table for reading a `from` target as `to` (gs_fast_metal.mm convertMap)
    uint32_t convertMap(uint32_t from, uint32_t to)
    {
        static const uint32_t psms[4] = {GS_PSM_CT16, GS_PSM_CT16S, GS_PSM_Z16, GS_PSM_Z16S};
        if (!m_convMap.res)
        {
            std::vector<uint16_t> all(16u * 4096u, 0u);
            for (uint32_t f = 0; f < 4u; ++f)
            {
                std::unordered_map<uint32_t, uint16_t> where;
                for (uint32_t y = 0; y < 64u; ++y)
                    for (uint32_t x = 0; x < 64u; ++x)
                        where[addr16(psms[f], x, y)] = static_cast<uint16_t>(x | (y << 6));
                for (uint32_t tt = 0; tt < 4u; ++tt)
                    for (uint32_t y = 0; y < 64u; ++y)
                        for (uint32_t x = 0; x < 64u; ++x)
                        {
                            auto it = where.find(addr16(psms[tt], x, y));
                            all[(f * 4u + tt) * 4096u + y * 64u + x] = it != where.end() ? it->second : static_cast<uint16_t>(x | (y << 6));
                        }
            }
            BufPool once;
            m_convMap = once.take(m_dev, all.size() * 2u);
            if (m_convMap.ptr)
                std::memcpy(m_convMap.ptr, all.data(), all.size() * 2u);
        }
        return idx16(from) * 4u + idx16(to);
    }

    // ------------------------------------------------------------------------------------------- state
    ID3D12Device3 *m_dev = nullptr;
    char m_adapterName[128] = "?";
    ID3D12CommandQueue *m_queue = nullptr;
    ID3D12Fence *m_fence = nullptr;
    HANDLE m_event = nullptr;
    std::mutex m_waitMutex;
    uint64_t m_fenceValue = 0;
    std::vector<Cmd> m_cmds;
    ID3D12RootSignature *m_rootSig = nullptr;
    ID3D12PipelineState *m_pso = nullptr;
    ID3D12PipelineState *m_kernels[KCount] = {};
    ID3D12DescriptorHeap *m_cpuHeap = nullptr, *m_gpuHeap = nullptr;
    UINT m_descSize = 0, m_ringPos = 0;
    std::shared_ptr<Graveyard> m_gy = std::make_shared<Graveyard>();
    std::shared_ptr<BufPool> m_bufPool = std::make_shared<BufPool>();
    std::mutex m_doneMutex;
    std::deque<Done> m_done;

    ID3D12Heap *m_vramHeap = nullptr;
    ID3D12Resource *m_vramRes = nullptr, *m_pool = nullptr;
    UpBuf m_swz, m_convMap;
    uint8_t *m_vramPtr = nullptr;
    uint32_t m_vramSize = 0;
    mutable std::recursive_mutex m_mutex;
    std::unique_ptr<GSCpuBackend> m_cpu = std::make_unique<GSCpuBackend>();

    std::map<std::tuple<uint32_t, uint32_t, uint32_t>, TargetP> m_targets;
    std::map<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t, uint32_t>, TexEntry> m_textures;
    std::map<std::pair<uint32_t, uint32_t>, GpuTexP> m_scratch;
    std::map<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t>,
             std::tuple<bool, uint32_t, uint32_t>> m_rttMap;
    uint32_t m_poolUsed = 0;
    PageSet m_transferDst;
    std::vector<Op> m_ops;
    std::vector<Vertex> m_vertices;
    std::vector<uint32_t> m_states;
    std::vector<float> m_records;
    std::vector<uint32_t> m_clut;
    uint32_t m_lastState = ~0u, m_clutVersion = ~0u;
    bool m_clutDirty = true;
    bool m_pendingVramOps = false, m_pendingVramWrites = false;
    uint32_t m_cbp[2] = {0u, 0u};
    std::deque<Inflight> m_inflight;
    PageSet m_recAll, m_recWrite;
    std::vector<std::unique_ptr<Shadow>> m_shadows;
    Shadow *m_curShadow = nullptr;
    PageSet m_curShadowPages;

    // switches, as on the Mac (same names, same defaults)
    bool m_directRtt = !(std::getenv("PS2X_GS_FAST_RTT") && std::strcmp(std::getenv("PS2X_GS_FAST_RTT"), "store") == 0);
    bool m_hoist = !envOff("PS2X_GS_FAST_HOIST");
    bool m_hoistRt = !envOff("PS2X_GS_FAST_HOIST_RT");
    bool m_shadowDecode = !envOff("PS2X_GS_FAST_SHADOW");
    bool m_rasterTriangles = !(std::getenv("PS2X_GS_FAST_RASTER") && std::strcmp(std::getenv("PS2X_GS_FAST_RASTER"), "box") == 0);
    bool m_fbTexOn = !envOff("PS2X_GS_FAST_FBTEX");
    bool m_reuseRt = !envOff("PS2X_GS_FAST_RT_REUSE");
    bool m_convertOn = !envOff("PS2X_GS_FAST_CONVERT");
    bool m_stats = false;

    // the native GPU path (PES6_NATIVE_GPU / PES6_NATIVE_SKIN)
    bool m_leanOn = false, m_leanAll = false;
    ID3D12PipelineState *m_leanPso = nullptr, *m_kExpand = nullptr, *m_kSkin = nullptr;
    // our renderer (PES6_RENDERER=own:players, NATIVE_PORT.md 3.1 phase 1a): own_fs for the lit parts, mipmapped lean textures
    bool m_ownOn = false, m_ownMips = false;
    ID3D12PipelineState *m_ownPso = nullptr, *m_kMip = nullptr;
    uint64_t m_statOwn = 0, m_statMips = 0, m_statOwnRuns = 0;
    // phase 1b (PES6_RENDERER=own:players:msaa): the MSAA pass's colour (RGBA8) and depth (D32), the PSOs per blend, Z test, Z write
    bool m_ownMsOn = false;
    uint32_t m_ownSamples = 4;
    std::vector<char> m_ownMsVs, m_ownMsPs;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC m_ownMsBase{};
    ID3D12PipelineState *m_ownZInitPso = nullptr, *m_kOwnComp = nullptr, *m_ownMsPso[2][4][2] = {};
    ID3D12DescriptorHeap *m_rtvHeap = nullptr, *m_dsvHeap = nullptr;
    GpuTexP m_msC, m_msD; // (slot = their SRV)
    // phase C (PES6_RENDERER=...:scene): the supersampled copy of the target (colour, Z: R32_UINT, UAVs), scale m_sceneS
    bool m_sceneOn = false;
    uint32_t m_sceneS = 2;
    ID3D12PipelineState *m_kSceneSeed = nullptr, *m_kSceneResolve = nullptr;
    GpuTexP m_hiC, m_hiZ;
    uint32_t m_hiW = 0, m_hiH = 0;
    uint64_t m_statSceneRuns = 0, m_statSceneDraws = 0;
    GpuTexP m_hiZTex;       // (its Z)
    TargetP m_hiT;          // the target the copy mirrors (PES6_OWN_TARGET: kept for the frame, patched between runs)
    bool m_hiSynced = false; // the reference copies hold the target as the copy's last resolve left it
    GpuTexP m_refC, m_refZ;
    uint32_t m_refW = 0, m_refH = 0;
    // PES6_OWN_TARGET (step 3, minimal): the copy is our picture, wide with PES6_WIDE (the game draws the wide view into its
    // own columns, PES6_WIDE_SOURCE, recomp/runtime/pes6_camera.cpp), shown in the window through the hi-res picture slot
    bool m_otOn = false, m_otWide = false;
    double m_otAspect = 16.0 / 9.0;
    ID3D12PipelineState *m_kOtRgba = nullptr;
    ID3D12Resource *m_otOut = nullptr;
    PresentationFrame m_lastPresent{}; // (PES6_OT_SKIP_GS: the last GS picture converted)
    uint64_t m_statPresentSkipped = 0;
    int m_otShown = -1; // (the readback slot the window shows, PS2X_GS_HI_LAZY)
    size_t m_otOutSize = 0;
    struct OtRb
    {
        ID3D12Resource *res = nullptr;
        uint8_t *ptr = nullptr;
        size_t size = 0;
        bool busy = false;
    };
    OtRb m_otRb[3];
    std::mutex m_otMutex;
    std::atomic<uint64_t> m_presents{0}, m_otLastPub{0};
    std::atomic<int64_t> m_otLastPubMs{0};
    std::atomic<int> m_otToggles{0};
    uint64_t m_statOtPub = 0, m_statOtPatch = 0, m_statOtSeed = 0;
    GpuTexP newUintTex(uint32_t w, uint32_t h)
    {
        auto t = std::make_shared<GpuTex>();
        t->gy = m_gy;
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = w;
        rd.Height = h;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.Format = DXGI_FORMAT_R32_UINT;
        rd.SampleDesc.Count = 1;
        rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        if (FAILED(m_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                                  __uuidof(ID3D12Resource), reinterpret_cast<void **>(&t->res))))
        {
            t->res = nullptr;
            return nullptr;
        }
        t->slot = allocSlot();
        if (t->slot == ~0u)
            return nullptr;
        D3D12_CPU_DESCRIPTOR_HANDLE hd = m_cpuHeap->GetCPUDescriptorHandleForHeapStart();
        hd.ptr += size_t(t->slot) * m_descSize;
        D3D12_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = DXGI_FORMAT_R32_UINT;
        ud.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        m_dev->CreateUnorderedAccessView(t->res, nullptr, &ud, hd);
        return t;
    }
    // the copy (w x h) and the reference copies of a tw x th target
    bool sceneTargets(uint32_t w, uint32_t h, uint32_t tw, uint32_t th)
    {
        if (!(m_hiC && m_hiZ && m_hiW == w && m_hiH == h))
        {
            m_hiC.reset();
            m_hiZ.reset();
            m_hiW = m_hiH = 0;
            m_hiSynced = false;
            m_hiC = newUintTex(w, h);
            m_hiZ = newUintTex(w, h);
            if (!m_hiC || !m_hiZ)
            {
                std::fprintf(stderr, "[gs:fast] supersampled scene targets %ux%u failed: scene pass off\n", w, h);
                m_hiC.reset();
                m_hiZ.reset();
                m_sceneOn = false;
                return false;
            }
            m_hiW = w;
            m_hiH = h;
        }
        if (!(m_refC && m_refZ && m_refW == tw && m_refH == th))
        {
            m_refC = newUintTex(tw, th);
            m_refZ = newUintTex(tw, th);
            m_hiSynced = false;
            if (!m_refC || !m_refZ)
            {
                m_sceneOn = false;
                return false;
            }
            m_refW = tw;
            m_refH = th;
        }
        return true;
    }
    // our copy's size for a w x h target
    // our copy's size for a w x h target whose visible rows are visH (the scene's scissor): wide (PES6_WIDE), the
    // visible part at the wide aspect (the game drew the wide view into its columns); else the target times the scale
    void sceneSize(uint32_t w, uint32_t h, uint32_t visH, uint32_t &hw, uint32_t &hh) const
    {
        hh = h * m_sceneS;
        uint32_t vh = visH * m_sceneS;
        if (m_otOn && visH * m_sceneS > m_otMaxH)
        {
            // (PES6_OT_MAXH: our picture's height; the copy's factor need not be an integer)
            vh = m_otMaxH;
            hh = uint32_t(double(h) * double(m_otMaxH) / double(std::max<uint32_t>(visH, 1u)) + 0.5);
        }
        hw = m_otWide ? uint32_t(double(vh) * m_otAspect + 0.5) : uint32_t(double(w) * double(hh) / double(h) + 0.5);
        hw = std::max(hw, w);
        hh = std::max(hh, h);
    }
    uint32_t m_otVisH = 0; // (the visible rows of the frame the copy mirrors)
    uint32_t m_otMaxH = [] {
        const char *e = std::getenv("PES6_OT_MAXH");
        const int v = e ? std::atoi(e) : 0;
        return v >= 64 ? uint32_t(v) : 1080u;
    }();
    D3D12_GPU_DESCRIPTOR_HANDLE table4(const GpuTex *a, const GpuTex *b, const GpuTex *c, const GpuTex *d)
    {
        if (m_ringPos + 4u > kRingSlots)
        {
            waitFence(m_fenceValue);
            poll();
            m_ringPos = 0;
        }
        const UINT at = m_ringPos;
        m_ringPos += 4u;
        D3D12_CPU_DESCRIPTOR_HANDLE src = m_cpuHeap->GetCPUDescriptorHandleForHeapStart();
        D3D12_CPU_DESCRIPTOR_HANDLE dst = m_gpuHeap->GetCPUDescriptorHandleForHeapStart();
        dst.ptr += size_t(at) * m_descSize;
        for (const GpuTex *t : {a, b, c, d})
        {
            D3D12_CPU_DESCRIPTOR_HANDLE sh = src;
            sh.ptr += size_t(t && t->slot != ~0u ? t->slot : 0u) * m_descSize;
            m_dev->CopyDescriptorsSimple(1, dst, sh, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
            dst.ptr += m_descSize;
        }
        D3D12_GPU_DESCRIPTOR_HANDLE g = m_gpuHeap->GetGPUDescriptorHandleForHeapStart();
        g.ptr += uint64_t(at) * m_descSize;
        return g;
    }
    // a free readback slot of at least n bytes (the window's copy of our picture), or -1
    int otReadback(size_t n)
    {
        std::lock_guard<std::mutex> lk(m_otMutex);
        for (int i = 0; i < 3; ++i)
        {
            OtRb &r = m_otRb[i];
            if (r.busy)
                continue;
            if (!r.res || r.size < n)
            {
                if (r.res)
                    r.res->Release();
                r = OtRb{};
                D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_READBACK};
                D3D12_RESOURCE_DESC rd{};
                rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
                rd.Width = n;
                rd.Height = 1;
                rd.DepthOrArraySize = 1;
                rd.MipLevels = 1;
                rd.SampleDesc.Count = 1;
                rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
                if (FAILED(m_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                          __uuidof(ID3D12Resource), reinterpret_cast<void **>(&r.res))))
                {
                    r.res = nullptr;
                    return -1;
                }
                void *mp = nullptr;
                D3D12_RANGE rr{0, n};
                r.res->Map(0, &rr, &mp);
                r.ptr = static_cast<uint8_t *>(mp);
                r.size = n;
            }
            r.busy = true;
            return i;
        }
        return -1;
    }
    uint32_t m_msW = 0, m_msH = 0;
    ID3D12PipelineState *ownMsPso(int blend, uint32_t ztst, int zw)
    {
        ID3D12PipelineState *&p = m_ownMsPso[blend][ztst & 3u][zw];
        if (p)
            return p;
        D3D12_GRAPHICS_PIPELINE_STATE_DESC d = m_ownMsBase;
        d.VS = {m_ownMsVs.data(), m_ownMsVs.size()};
        d.PS = {m_ownMsPs.data(), m_ownMsPs.size()};
        static const D3D12_COMPARISON_FUNC cf[4] = {D3D12_COMPARISON_FUNC_NEVER, D3D12_COMPARISON_FUNC_ALWAYS, D3D12_COMPARISON_FUNC_GREATER_EQUAL,
                                                    D3D12_COMPARISON_FUNC_GREATER};
        d.DepthStencilState.DepthFunc = cf[ztst & 3u];
        d.DepthStencilState.DepthWriteMask = zw ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
        D3D12_RENDER_TARGET_BLEND_DESC &b = d.BlendState.RenderTarget[0];
        b.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        if (blend)
        {
            // the GS blend (Cs - Cd) * As + Cd, coverage/opacity accumulated in alpha
            b.BlendEnable = TRUE;
            b.SrcBlend = D3D12_BLEND_SRC_ALPHA;
            b.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
            b.BlendOp = D3D12_BLEND_OP_ADD;
            b.SrcBlendAlpha = D3D12_BLEND_ONE;
            b.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
            b.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        }
        if (FAILED(m_dev->CreateGraphicsPipelineState(&d, __uuidof(ID3D12PipelineState), reinterpret_cast<void **>(&p))))
            p = nullptr;
        return p;
    }
    // the MSAA pass's colour and depth at the target's size (steady states: render target, depth write)
    bool ownMsTargets(uint32_t w, uint32_t h)
    {
        if (m_msC && m_msD && m_msW == w && m_msH == h)
            return true;
        m_msC.reset();
        m_msD.reset();
        m_msW = m_msH = 0;
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
        auto make = [&](bool depth) -> GpuTexP {
            auto t = std::make_shared<GpuTex>();
            t->gy = m_gy;
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            rd.Width = w;
            rd.Height = h;
            rd.DepthOrArraySize = 1;
            rd.MipLevels = 1;
            rd.Format = depth ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_R8G8B8A8_UNORM;
            rd.SampleDesc.Count = m_ownSamples;
            rd.Flags = depth ? D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL : D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
            D3D12_CLEAR_VALUE cv{};
            cv.Format = depth ? DXGI_FORMAT_D32_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
            if (FAILED(m_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
                                                      depth ? D3D12_RESOURCE_STATE_DEPTH_WRITE : D3D12_RESOURCE_STATE_RENDER_TARGET, &cv,
                                                      __uuidof(ID3D12Resource), reinterpret_cast<void **>(&t->res))))
            {
                t->res = nullptr;
                return nullptr;
            }
            t->slot = allocSlot();
            if (t->slot == ~0u)
                return nullptr;
            D3D12_CPU_DESCRIPTOR_HANDLE hd = m_cpuHeap->GetCPUDescriptorHandleForHeapStart();
            hd.ptr += size_t(t->slot) * m_descSize;
            D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
            sd.Format = depth ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
            sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMS;
            sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            m_dev->CreateShaderResourceView(t->res, &sd, hd);
            if (depth)
            {
                D3D12_DEPTH_STENCIL_VIEW_DESC dv{};
                dv.Format = DXGI_FORMAT_D32_FLOAT;
                dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DMS;
                m_dev->CreateDepthStencilView(t->res, &dv, m_dsvHeap->GetCPUDescriptorHandleForHeapStart());
            }
            else
            {
                D3D12_RENDER_TARGET_VIEW_DESC rv{};
                rv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DMS;
                m_dev->CreateRenderTargetView(t->res, &rv, m_rtvHeap->GetCPUDescriptorHandleForHeapStart());
            }
            return t;
        };
        m_msC = make(false);
        m_msD = make(true);
        if (!m_msC || !m_msD)
        {
            std::fprintf(stderr, "[gs:fast] MSAA targets %ux%u failed: our MSAA pass off\n", w, h);
            m_msC.reset();
            m_msD.reset();
            m_ownMsOn = false;
            return false;
        }
        m_msW = w;
        m_msH = h;
        return true;
    }
    ID3D12DescriptorHeap *m_smpHeap = nullptr;
    UINT m_smpSize = 0;
    std::vector<LeanVertex> m_lean;
    std::vector<uint32_t> m_skinOv;
    std::vector<uint8_t> m_skinCst;
    uint32_t m_skinOutVerts = 0;
    std::deque<SkinOut> m_skinOutBufs;
    UpBuf m_meshBuf;
    std::unordered_map<uint64_t, uint32_t> m_meshSlot;
    uint64_t m_texGen = 0;
    uint64_t m_submitsAll = 0; // never reset (lean texture ages)
    struct LeanKey
    {
        uint64_t gen;
        uint32_t tex0a, tex0b, texa;
        uint64_t clut;
        uint32_t clamp0 = 0, clamp1 = 0, wh = 0; // (content keys: gs_texel's region modes read them too)
        bool operator<(const LeanKey &o) const
        {
            return std::tie(gen, tex0a, tex0b, texa, clut, clamp0, clamp1, wh) < std::tie(o.gen, o.tex0a, o.tex0b, o.texa, o.clut, o.clamp0, o.clamp1, o.wh);
        }
    };
    struct LeanTex
    {
        GpuTexP tex;
        uint64_t used = 0;
        size_t bytes = 0;
        uint32_t w = 0, h = 0;
    };
    std::multimap<std::pair<uint32_t, uint32_t>, std::pair<GpuTexP, uint64_t>> m_leanFree; // dropped lean textures, by size
    uint64_t m_statLeanReused = 0;
    std::map<LeanKey, LeanTex> m_leanTex;
    size_t m_leanBytes = 0;
    static constexpr size_t kLeanCacheBytes = 256u << 20;
    GpuTexP m_leanDummy;
    uint64_t m_statFbWhy[5] = {};
    uint64_t m_statLeanSprites = 0, m_statLeanTris = 0, m_statLeanStrips = 0, m_statLeanFallback = 0, m_statStrips = 0;
    uint64_t m_statSkinParts = 0, m_statSkinDropped = 0, m_statSkinUploads = 0, m_statExpands = 0;

    // asynchronous presentation (session 46): GPU copies of local memory into readback buffers
    static constexpr int kSnapSlots = 3;
    Snap m_snap[kSnapSlots];
    GSPresentationRequest m_snapReq[kSnapSlots] = {};
    std::atomic<int> m_snapLatest{-1};
    std::mutex m_snapMutex;
    bool m_snapBusy[kSnapSlots] = {};
    int m_snapReading = -1; // the slot the presenting thread is reading now
    int m_snapNext = 0;

    std::atomic<uint64_t> m_statSnapShown{0}, m_statSnapLocked{0};
    uint64_t m_statSnapQueued = 0, m_statSnapBusy = 0, m_statPageWaits = 0;
    uint64_t m_statTris = 0, m_statPrims = 0, m_statSubmits = 0, m_statPasses = 0, m_statLoads = 0, m_statStores = 0, m_statDecodes = 0;
    uint64_t m_statDirect = 0, m_statHoisted = 0, m_statConverts = 0, m_statFbTex = 0;
};
} // namespace

std::unique_ptr<GSFastRenderer> GSFastRenderer::Create()
{
    auto r = std::make_unique<D3D12FastRenderer>();
    if (!r->init())
        return nullptr;
    return r;
}
