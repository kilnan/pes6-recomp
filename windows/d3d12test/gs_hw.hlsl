
#define INLINE
#define RES_DECL
#define RES
// HLSL keywords used as names in the common code
#define linear gs_linear_
// fma(a, b, -a*b) is the exact error of a float product (gs_two_prod): the double product of two floats is exact
#define fma(a, b, c) gs_fma_(a, b, c)
float gs_fma_(float a, float b, float c) { return (float)((double)a * (double)b + (double)c); }
// HLSL float division is only within 2.5 ulp; the CPU backend's is correctly rounded. One correction step with the
// residual computed exactly in double (q*b of two floats is exact) gives the correctly rounded quotient.
float gs_fdiv(float a, float b)
{
    float q = a / b;
    double r = (double)a - (double)q * (double)b;
    return (float)((double)q + r * (double)(1.0 / b));
}
#ifdef GS_NOROV
RWByteAddressBuffer g_vram : register(u0);
#else
RasterizerOrderedByteAddressBuffer g_vram : register(u0);
#endif
RWByteAddressBuffer g_tex : register(u1);
ByteAddressBuffer g_swz : register(t0);
ByteAddressBuffer g_st : register(t2);
ByteAddressBuffer g_clut : register(t3);
ByteAddressBuffer g_stg : register(t4);
ByteAddressBuffer g_rec : register(t5);
uint VRAM_LD32(uint i) { return g_vram.Load(i << 2u); }
uint TEX_LD32(uint i) { return g_tex.Load(i << 2u); }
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
uint STG_LD8(uint i) { return (g_stg.Load(i & ~3u) >> ((i & 3u) * 8u)) & 0xFFu; }
float REC_LD(uint i) { return asfloat(g_rec.Load(i << 2u)); }
#define GSW_FRAME 0u
#define GSW_FBMSK 1u
#define GSW_ZBUF 2u
#define GSW_SCISSORX 3u
#define GSW_SCISSORY 4u
#define GSW_TEST 5u
#define GSW_ALPHA 6u
#define GSW_FLAGS 7u
#define GSW_FOGCOL 8u
#define GSW_TEX0A 9u
#define GSW_TEX0B 10u
#define GSW_TEXWH 11u
#define GSW_CLAMP0 12u
#define GSW_CLAMP1 13u
#define GSW_TEXA 14u
#define GSW_CLUT 15u
#define GSW_COUNT 16u
#define GSK_TRIANGLE 0u
#define GSK_SPRITE 1u
#define GSK_FLAT 2u
#define GSK_UPLOAD 3u
#define GSF_IIP 8u
#define GSF_TME 16u
#define GSF_FGE 32u
#define GSF_ABE 64u
#define GSF_FST 128u
#define GSF_PABE 256u
#define GSF_FBA 512u
#define GSF_LINEAR 1024u
#define GSF_HITEX 2048u
#define GS_INL INLINE
GS_INL float gs_edge_fn(float ax, float ay, float bx, float by, float px, float py) { bool sw = by < ay || (by == ay && bx < ax); float x0 = sw ? bx : ax; float y0 = sw ? by : ay; float x1 = sw ? ax : bx; float y1 = sw ? ay : by; return (x1 - x0) * (py - y0) - (y1 - y0) * (px - x0); } GS_INL bool gs_edge_in(float ax, float ay, float bx, float by, float cx, float cy, float px, float py) { float ec = gs_edge_fn(ax, ay, bx, by, cx, cy); float e = gs_edge_fn(ax, ay, bx, by, px, py); if (e != 0.0f) return ec < 0.0f ? e < 0.0f : e > 0.0f; return ay == by ? ec > 0.0f : ec < 0.0f; } GS_INL bool gs_tri_covers(float fx0, float fy0, float fx1, float fy1, float fx2, float fy2, float px, float py) { px -= 0.5f; py -= 0.5f; return gs_edge_in(fx1, fy1, fx2, fy2, fx0, fy0, px, py) && gs_edge_in(fx2, fy2, fx0, fy0, fx1, fy1, px, py) && gs_edge_in(fx0, fy0, fx1, fy1, fx2, fy2, px, py); }
INLINE uint GS_SWZ_OFF(RES_DECL uint psm)
{
    if (psm == 0u) return 64u;
    return 0u;
}

// ---------------------------------------------------------------- GS local memory addressing
INLINE uint gs_bpp_unpacked(uint psm)
{
    if (psm == 2u || psm == 10u || psm == 50u || psm == 58u) return 16u;
    if (psm == 19u) return 8u;
    if (psm == 20u) return 4u;
    return 32u;
}
INLINE uint gs_page_w(uint psm) { return (psm == 19u || psm == 20u) ? 128u : 64u; }
INLINE uint gs_page_h(uint psm)
{
    if (psm == 2u || psm == 10u || psm == 50u || psm == 58u || psm == 19u) return 64u;
    if (psm == 20u) return 128u;
    return 32u;
}
INLINE uint gs_bit_offset(uint psm)
{
    if (psm == 27u || psm == 36u) return 24u;
    if (psm == 44u) return 28u;
    return 0u;
}
// size of the packed access in bytes (PixelStorageTraits::PackedT)
INLINE uint gs_packed_bytes(uint psm)
{
    uint b = gs_bpp_unpacked(psm);
    if (psm == 27u || psm == 36u || psm == 44u) return 1u;
    if (b == 32u) return 4u;
    if (b == 16u) return 2u;
    return 1u;
}
// page width/height as shifts (both are powers of two: unsigned shifts and masks give the same values as / and %)
INLINE uint gs_page_w_shift(uint psm) { return (psm == 19u || psm == 20u) ? 7u : 6u; }
INLINE uint gs_page_h_shift(uint psm)
{
    if (psm == 2u || psm == 10u || psm == 50u || psm == 58u || psm == 19u) return 6u;
    if (psm == 20u) return 7u;
    return 5u;
}
// bit address of pixel (x, y) of a buffer at block `base`, width `bw` (64-pixel units): same as PixelStorageTraits.
INLINE uint gs_bit_addr(RES_DECL uint psm, uint base, uint bw, uint x, uint y)
{
    uint pws = gs_page_w_shift(psm);
    uint phs = gs_page_h_shift(psm);
    uint pw = 1u << pws;
    uint ppp = 1u << (pws + phs);
    uint page = (base >> 5u) + (y >> phs) * ((bw * 64u) >> pws) + (x >> pws);
    uint tbl = GS_SWZ_OFF(RES psm & 63u);
    uint inPage = SWZ_LD(RES tbl + ((y & ((1u << phs) - 1u)) << pws) + (x & (pw - 1u)));
    uint pixel = page * ppp + (base & 31u) * (ppp >> 5u) + inPage;
    return pixel * gs_bpp_unpacked(psm) + gs_bit_offset(psm);
}
INLINE uint gs_read_at(RES_DECL uint psm, uint bits, bool tex)
{
    uint size = gs_packed_bytes(psm);
    uint byteAddr = (bits >> 3u) & (4194304u - size);
    uint shift = bits & 7u;
    uint word = tex ? TEX_LD32(RES byteAddr >> 2u) : VRAM_LD32(RES byteAddr >> 2u);
    uint sub = (byteAddr & 3u) * 8u;
    if (size == 4u)
    {
        if (psm == 1u || psm == 49u) return word & 0xFFFFFFu;
        return word;
    }
    if (size == 2u) return (word >> sub) & 0xFFFFu;
    uint v = (word >> sub) & 0xFFu;
    if (psm == 20u || psm == 36u || psm == 44u) return (v >> shift) & 15u;
    return v;
}
INLINE uint gs_read(RES_DECL uint psm, uint base, uint bw, uint x, uint y, bool tex)
{
    return gs_read_at(RES psm, gs_bit_addr(RES psm, base, bw, x, y), tex);
}
INLINE void gs_write_at(RES_DECL uint psm, uint bits, uint value)
{
    uint size = gs_packed_bytes(psm);
    uint byteAddr = (bits >> 3u) & (4194304u - size);
    uint shift = bits & 7u;
    if (size == 4u)
    {
        if (psm == 1u || psm == 49u)
        {
            uint old = VRAM_LD32(RES byteAddr >> 2u);
            VRAM_ST32(RES byteAddr >> 2u, (old & 0xFF000000u) | (value & 0xFFFFFFu));
        }
        else
            VRAM_ST32(RES byteAddr >> 2u, value);
        return;
    }
    if (size == 2u) { VRAM_ST16(RES byteAddr, value & 0xFFFFu); return; }
    if (psm == 20u || psm == 36u || psm == 44u)
    {
        VRAM_NIB(RES byteAddr >> 2u, (byteAddr & 3u) * 8u + shift, value & 15u);
        return;
    }
    VRAM_ST8(RES byteAddr, value & 0xFFu);
}
INLINE void gs_write(RES_DECL uint psm, uint base, uint bw, uint x, uint y, uint value)
{
    gs_write_at(RES psm, gs_bit_addr(RES psm, base, bw, x, y), value);
}

// ---------------------------------------------------------------- helpers
INLINE int gs_clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
INLINE uint gs_u8(int v) { return uint(gs_clampi(v, 0, 255)); }
INLINE uint gs_pack(uint r, uint g, uint b, uint a) { return r | (g << 8u) | (b << 16u) | (a << 24u); }
INLINE uint gs_5551_to_8888(uint c)
{
    return ((c & 31u) << 3u) | (((c >> 5u) & 31u) << 11u) | (((c >> 10u) & 31u) << 19u) | (((c >> 15u) & 1u) << 31u);
}
INLINE uint gs_8888_to_5551(uint c)
{
    return ((c & 0xFFu) >> 3u) | ((((c >> 8u) & 0xFFu) >> 3u) << 5u) | ((((c >> 16u) & 0xFFu) >> 3u) << 10u) |
           ((c >> 31u) << 15u);
}
INLINE bool gs_is_16(uint psm) { return psm == 2u || psm == 10u || psm == 50u || psm == 58u; }
INLINE bool gs_is_pal4(uint psm) { return psm == 20u || psm == 36u || psm == 44u; }
INLINE bool gs_is_pal8(uint psm) { return psm == 19u || psm == 27u; }

INLINE uint gs_texa(uint texa, uint psm, uint texel)
{
    if (psm == 0u) return texel;
    uint ta0 = texa & 0xFFu, aem = (texa >> 8u) & 1u, ta1 = (texa >> 16u) & 0xFFu;
    bool rgbZero = (texel & 0xFFFFFFu) == 0u;
    uint a = texel >> 24u;
    if (psm == 1u) a = (aem != 0u && rgbZero) ? 0u : ta0;
    else if (psm == 2u || psm == 10u) a = ((a & 0x80u) != 0u) ? ta1 : ((aem != 0u && rgbZero) ? 0u : ta0);
    return (texel & 0xFFFFFFu) | (a << 24u);
}

// One 16-bit CLUT entry. Version layout: 2 words per entry. Baked: word1 = 0xFFFFFFFF, word0 = value. Otherwise
// word0 = cbp(14) | cpsm(6)<<14 | bw(6)<<20 | half<<26 | valid<<27, word1 = sx | sy<<16: the entry is read from local
// memory at draw time, as LoadClut read it (the renderer bakes entries before their source is overwritten).
INLINE uint gs_clut_entry(RES_DECL uint base, uint i)
{
    uint w0 = CLUT_LD(RES base + i * 2u), w1 = CLUT_LD(RES base + i * 2u + 1u);
    if (w1 == 0xFFFFFFFFu) return w0 & 0xFFFFu;
    if (((w0 >> 27u) & 1u) == 0u) return 0u;
    uint cpsm = (w0 >> 14u) & 63u;
    uint raw = gs_read(RES cpsm, w0 & 0x3FFFu, (w0 >> 20u) & 63u, w1 & 0xFFFFu, w1 >> 16u, true);
    return (((w0 >> 26u) & 1u) != 0u) ? (raw >> 16u) : (raw & 0xFFFFu);
}

// Texture state of one primitive, loaded once per fragment (gs_sample reads up to four texels with it).
struct GsTexState
{
    uint tex0a, tex0b, wh, c0, c1, texa, clutBase;
};
INLINE GsTexState gs_tex_state(RES_DECL uint st)
{
    GsTexState t;
    t.tex0a = ST_LD(RES st + GSW_TEX0A);
    t.tex0b = ST_LD(RES st + GSW_TEX0B);
    t.wh = ST_LD(RES st + GSW_TEXWH);
    t.c0 = ST_LD(RES st + GSW_CLAMP0);
    t.c1 = ST_LD(RES st + GSW_CLAMP1);
    t.texa = ST_LD(RES st + GSW_TEXA);
    t.clutBase = ST_LD(RES st + GSW_CLUT);
    return t;
}

INLINE uint gs_clut(RES_DECL GsTexState ts, uint index, uint psm)
{
    uint tex0b = ts.tex0b;
    uint cpsm = tex0b & 15u, csm = (tex0b >> 4u) & 1u, csa = (tex0b >> 5u) & 31u;
    uint base = ts.clutBase;
    bool sixteen = cpsm == 2u || cpsm == 10u;
    uint clutBase = (csa & (sixteen ? 31u : 15u)) << 4u;
    uint src = gs_is_pal4(psm) ? (index & 15u) : index;
    uint ci = (clutBase + src) & (sixteen ? 511u : 255u);
    if (!sixteen && csm == 0u && gs_is_pal8(psm))
        ci = min((src & 0xF0u) + clutBase, 240u) + (src & 15u);
    uint texa = ts.texa;
    if (cpsm == 0u || cpsm == 1u)
    {
        // The two halves of a 32-bit entry usually come from the same word of local memory (LoadClut writes entry
        // ci with half 0 and ci + 256 with half 1 from the same pixel): then one read gives both, lo | hi << 16 being
        // the word itself (CT24: its low 24 bits, as gs_read returns them). Otherwise the two entries separately.
        uint a0 = CLUT_LD(RES base + ci * 2u), a1 = CLUT_LD(RES base + ci * 2u + 1u);
        uint b0 = CLUT_LD(RES base + (ci + 256u) * 2u), b1 = CLUT_LD(RES base + (ci + 256u) * 2u + 1u);
        uint raw;
        if (a1 != 0xFFFFFFFFu && a1 == b1 && (a0 ^ b0) == (1u << 26u) && ((a0 >> 26u) & 3u) == 2u)
        {
            uint ecpsm = (a0 >> 14u) & 63u;
            uint word = gs_read(RES ecpsm, a0 & 0x3FFFu, (a0 >> 20u) & 63u, a1 & 0xFFFFu, a1 >> 16u, true);
            raw = (word & 0xFFFFu) | ((word >> 16u) << 16u);
        }
        else
            raw = gs_clut_entry(RES base, ci) | (gs_clut_entry(RES base, ci + 256u) << 16u);
        return gs_texa(texa, cpsm, cpsm == 1u ? (raw & 0xFFFFFFu) : raw);
    }
    if (sixteen) return gs_texa(texa, cpsm, gs_5551_to_8888(gs_clut_entry(RES base, ci)));
    return 0xFFFF00FFu;
}

INLINE int gs_wrap(int c, int size, uint mode, uint mn, uint mx)
{
    if (mode == 0u) return int(uint(c) & uint(size - 1));
    if (mode == 1u) return gs_clampi(c, 0, size - 1);
    if (mode == 2u) return min(max(c, int(mn)), int(mx));
    return int((uint(c) & mn) | mx);
}

INLINE uint gs_texel_convert(RES_DECL GsTexState ts, uint psm, uint raw)
{
    uint texa = ts.texa;
    if (psm == 0u || psm == 48u || psm == 1u || psm == 49u) return gs_texa(texa, psm, raw);
    if (gs_is_16(psm)) return gs_texa(texa, psm, gs_5551_to_8888(raw));
    if (gs_is_pal4(psm) || gs_is_pal8(psm)) return gs_clut(RES ts, raw & 0xFFu, psm);
    return 0xFFFF00FFu;
}
INLINE uint gs_texel(RES_DECL GsTexState ts, int u, int v)
{
    uint tex0a = ts.tex0a;
    uint wh = ts.wh;
    uint c0 = ts.c0, c1 = ts.c1;
    int texW = int(wh & 0xFFFFu), texH = int(wh >> 16u);
    u = gs_wrap(u, texW, c0 & 3u, (c0 >> 4u) & 1023u, (c0 >> 14u) & 1023u);
    v = gs_wrap(v, texH, (c0 >> 2u) & 3u, c1 & 1023u, (c1 >> 10u) & 1023u);
    uint tbp = tex0a & 0x3FFFu, tbw = (tex0a >> 14u) & 63u, psm = (tex0a >> 20u) & 63u;
#ifdef GS_TEXEL_FETCH
    // fast renderer (gs_fast_metal.mm): the texture was decoded into a linear texture of raw texels
    uint raw = gs_texel_fetch(RES u, v);
#else
    uint raw = gs_read(RES psm, tbp, tbw, uint(u), uint(v), true);
#endif
    return gs_texel_convert(RES ts, psm, raw);
}
#ifdef GS_HIRES
// floor(a / n) for n > 0
INLINE int gs_floordiv(int a, int n) { return a >= 0 ? a / n : -((n - 1 - a) / n); }
// wrap a fine texel coordinate: clamps at fine resolution, repeats per native texel (the sub-texel is kept)
INLINE int gs_wrap_hi(int c, int size, uint mode, uint mn, uint mx)
{
    int n = int(GS_SCALE);
    if (mode == 1u) return gs_clampi(c, 0, size * n - 1);
    if (mode == 2u) return min(max(c, int(mn) * n), int(mx) * n + n - 1);
    int t = gs_floordiv(c, n);
    return gs_wrap(t, size, mode, mn, mx) * n + (c - t * n);
}
// one texel of the GS_SCALE-times larger texture: native texel (u, v) of plane (sub-u + sub-v * GS_SCALE)
INLINE uint gs_texel_hi(RES_DECL GsTexState ts, int fu, int fv)
{
    uint tex0a = ts.tex0a;
    uint wh = ts.wh;
    uint c0 = ts.c0, c1 = ts.c1;
    int texW = int(wh & 0xFFFFu), texH = int(wh >> 16u);
    fu = gs_wrap_hi(fu, texW, c0 & 3u, (c0 >> 4u) & 1023u, (c0 >> 14u) & 1023u);
    fv = gs_wrap_hi(fv, texH, (c0 >> 2u) & 3u, c1 & 1023u, (c1 >> 10u) & 1023u);
#ifdef GS_TEXEL_FETCH
    // fast renderer: the drawn texture was decoded from the planes into a GS_SCALE-times larger linear texture
    return gs_texel_convert(RES ts, (tex0a >> 20u) & 63u, gs_texel_fetch(RES fu, fv));
#endif
    int n = int(GS_SCALE);
    int u = gs_floordiv(fu, n), v = gs_floordiv(fv, n);
    uint plane = uint(fv - v * n) * GS_SCALE + uint(fu - u * n);
    uint tbp = tex0a & 0x3FFFu, tbw = (tex0a >> 14u) & 63u, psm = (tex0a >> 20u) & 63u;
    uint bits = gs_bit_addr(RES psm, tbp, tbw, uint(u), uint(v));
    uint size = gs_packed_bytes(psm);
    uint byteAddr = (bits >> 3u) & (4194304u - size);
    uint word = TEX_LD32P(RES plane, byteAddr >> 2u);
    uint raw;
    if (size == 4u) raw = (psm == 1u || psm == 49u) ? (word & 0xFFFFFFu) : word;
    else if (size == 2u) raw = (word >> ((byteAddr & 3u) * 8u)) & 0xFFFFu;
    else
    {
        raw = (word >> ((byteAddr & 3u) * 8u)) & 0xFFu;
        if (psm == 20u || psm == 36u || psm == 44u) raw = (raw >> (bits & 7u)) & 15u;
    }
    return gs_texel_convert(RES ts, psm, raw);
}
#endif

INLINE uint gs_lerp_ch(uint c00, uint c10, uint c01, uint c11, float fx, float fy)
{
    float top = float(c00) + (float(c10) - float(c00)) * fx;
    float bot = float(c01) + (float(c11) - float(c01)) * fx;
    float v = top + (bot - top) * fy;
    return gs_u8(int(floor(v + 0.5)));
}

// texUf/texVf are texel coordinates (SampleTexture after the divide by Q).
INLINE uint gs_sample(RES_DECL uint st, float texUf, float texVf, bool linear)
{
    GsTexState ts = gs_tex_state(RES st);
#ifdef GS_HIRES
    if ((ST_LD(RES st + GSW_FLAGS) & GSF_HITEX) != 0u)
    {
        // a drawn texture: sample the planes as a GS_SCALE-times larger texture (texel centres at (k + 0.5) / GS_SCALE)
        float n = float(GS_SCALE);
        if (!linear) return gs_texel_hi(RES ts, int(floor(texUf * n)), int(floor(texVf * n)));
        float hu = texUf * n - 0.5, hv = texVf * n - 0.5;
        int h0 = int(floor(hu)), k0 = int(floor(hv));
        float hx = hu - float(h0), hy = hv - float(k0);
        if (hx == 0.0 && hy == 0.0) return gs_texel_hi(RES ts, h0, k0);
        uint d00 = gs_texel_hi(RES ts, h0, k0), d10 = gs_texel_hi(RES ts, h0 + 1, k0);
        uint d01 = gs_texel_hi(RES ts, h0, k0 + 1), d11 = gs_texel_hi(RES ts, h0 + 1, k0 + 1);
        return gs_pack(gs_lerp_ch(d00 & 255u, d10 & 255u, d01 & 255u, d11 & 255u, hx, hy),
                       gs_lerp_ch((d00 >> 8u) & 255u, (d10 >> 8u) & 255u, (d01 >> 8u) & 255u, (d11 >> 8u) & 255u, hx, hy),
                       gs_lerp_ch((d00 >> 16u) & 255u, (d10 >> 16u) & 255u, (d01 >> 16u) & 255u, (d11 >> 16u) & 255u, hx, hy),
                       gs_lerp_ch(d00 >> 24u, d10 >> 24u, d01 >> 24u, d11 >> 24u, hx, hy));
    }
#endif
    if (!linear) return gs_texel(RES ts, int(texUf), int(texVf));
    float su = texUf - 0.5, sv = texVf - 0.5;
    int u0 = int(floor(su)), v0 = int(floor(sv));
    float fx = su - float(u0), fy = sv - float(v0);
    if (fx == 0.0 && fy == 0.0) return gs_texel(RES ts, u0, v0);
    uint c00 = gs_texel(RES ts, u0, v0), c10 = gs_texel(RES ts, u0 + 1, v0);
    uint c01 = gs_texel(RES ts, u0, v0 + 1), c11 = gs_texel(RES ts, u0 + 1, v0 + 1);
    uint r = gs_lerp_ch(c00 & 255u, c10 & 255u, c01 & 255u, c11 & 255u, fx, fy);
    uint g = gs_lerp_ch((c00 >> 8u) & 255u, (c10 >> 8u) & 255u, (c01 >> 8u) & 255u, (c11 >> 8u) & 255u, fx, fy);
    uint b = gs_lerp_ch((c00 >> 16u) & 255u, (c10 >> 16u) & 255u, (c01 >> 16u) & 255u, (c11 >> 16u) & 255u, fx, fy);
    uint a = gs_lerp_ch(c00 >> 24u, c10 >> 24u, c01 >> 24u, c11 >> 24u, fx, fy);
    return gs_pack(r, g, b, a);
}

// TFX combine (combineTexture). Returns packed rgba.
INLINE uint gs_combine(uint tex0a, uint vr, uint vg, uint vb, uint va, uint t)
{
    uint tr = t & 255u, tg = (t >> 8u) & 255u, tb = (t >> 16u) & 255u, ta = t >> 24u;
    bool tcc = ((tex0a >> 26u) & 1u) != 0u;
    uint tfx = (tex0a >> 27u) & 3u;
    if (tfx == 0u)
        return gs_pack(gs_u8(int((tr * vr) >> 7u)), gs_u8(int((tg * vg) >> 7u)), gs_u8(int((tb * vb) >> 7u)),
                       tcc ? gs_u8(int((ta * va) >> 7u)) : va);
    if (tfx == 1u) return gs_pack(tr, tg, tb, tcc ? ta : va);
    uint r = gs_u8(int(((tr * vr) >> 7u) + va)), g = gs_u8(int(((tg * vg) >> 7u) + va)), b = gs_u8(int(((tb * vb) >> 7u) + va));
    if (tfx == 2u) return gs_pack(r, g, b, tcc ? gs_u8(int(ta + va)) : va);
    return gs_pack(r, g, b, tcc ? ta : va);
}

INLINE bool gs_atest(uint test, uint a)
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

INLINE int gs_blend_pick(uint sel, int cs, int cd) { return sel == 0u ? cs : (sel == 1u ? cd : 0); }

// ---------------------------------------------------------------- the pixel (WritePixel)
// The pixel in two parts: gs_pixel_prepare touches no frame/Z memory (state, fog, alpha test, addresses);
// gs_pixel_commit is the read-modify-write of local memory that has to happen in primitive order per pixel.
struct GsPix
{
    bool live;
    uint r, g, b, a, z;
    uint flags, test, fbmsk, al, fpsm, zpsm, fBits, zBits, ztst;
    bool frmw, wFb, wA, preserveDA, date, zWrite;
};
INLINE GsPix gs_pixel_prepare(RES_DECL uint st, int x, int y, uint z, uint r, uint g, uint b, uint a, uint fog)
{
    GsPix p;
    p.live = false;
    p.r = 0u; p.g = 0u; p.b = 0u; p.a = 0u; p.z = 0u; p.flags = 0u; p.test = 0u; p.fbmsk = 0u; p.al = 0u; p.fpsm = 0u;
    p.zpsm = 0u; p.fBits = 0u; p.zBits = 0u; p.ztst = 0u;
    p.frmw = false; p.wFb = false; p.wA = false; p.preserveDA = false; p.date = false; p.zWrite = false;
#ifdef GS_EXP_NOWRITE
    if ((r ^ g ^ b ^ a ^ z) != 0x5A5A5A5Au || x >= 0) return p;
#endif
    uint flags = ST_LD(RES st + GSW_FLAGS);
    uint frame = ST_LD(RES st + GSW_FRAME);
    uint fbp = (frame & 511u) << 5u, fbw = max((frame >> 9u) & 63u, 1u), fpsm = (frame >> 15u) & 63u;
    uint zbuf = ST_LD(RES st + GSW_ZBUF);
    uint zbp = (zbuf & 511u) << 5u, zpsm = (zbuf >> 9u) & 63u, zmask = (zbuf >> 15u) & 1u;
    uint test = ST_LD(RES st + GSW_TEST);
    uint fbmsk = ST_LD(RES st + GSW_FBMSK);
    if ((flags & GSF_FGE) != 0u)
    {
        uint fc = ST_LD(RES st + GSW_FOGCOL), inv = 255u - fog;
        r = ((fog * r) >> 8u) + ((inv * (fc & 255u)) >> 8u);
        g = ((fog * g) >> 8u) + ((inv * ((fc >> 8u) & 255u)) >> 8u);
        b = ((fog * b) >> 8u) + ((inv * ((fc >> 16u) & 255u)) >> 8u);
    }
    // alpha test -> write mask
    bool wRgb = true, wA = true, wZ = true;
    if (!gs_atest(test, a))
    {
        uint afail = (test >> 12u) & 3u;
        if (afail == 0u) return p;
        if (afail == 1u) { wZ = false; }
        else if (afail == 2u) { wRgb = false; wA = false; }
        else { wZ = false; if (fpsm == 0u) wA = false; }
    }
    if (zpsm == 50u || zpsm == 58u) z = min(z, 0xFFFFu);
    else if (zpsm == 49u) z = min(z, 0xFFFFFFu);
    uint ztst = (test >> 17u) & 3u;
    if (ztst == 0u) return p; // the CPU returns here after reading the frame: reads have no effect
    bool abe = (flags & GSF_ABE) != 0u;
    bool wFb = wRgb || wA;
    bool preserveDA = wRgb && !wA && fpsm == 0u;
    bool date = ((test >> 14u) & 1u) != 0u;
    bool dateRead = date && (fpsm == 0u || fpsm == 2u || fpsm == 10u);
    bool frmw = dateRead || (wFb && (fbmsk != 0u || abe || preserveDA));
    bool zWrite = wZ && zmask == 0u;
    p.live = true;
    p.r = r; p.g = g; p.b = b; p.a = a; p.z = z;
    p.flags = flags; p.test = test; p.fbmsk = fbmsk; p.al = ST_LD(RES st + GSW_ALPHA); p.fpsm = fpsm; p.zpsm = zpsm; p.ztst = ztst;
    p.frmw = frmw; p.wFb = wFb; p.wA = wA; p.preserveDA = preserveDA; p.date = date; p.zWrite = zWrite;
#ifndef GS_FAST_TARGETS
    p.fBits = (frmw || wFb) ? gs_bit_addr(RES fpsm, fbp, fbw, uint(x), uint(y)) : 0u;
    p.zBits = (ztst >= 2u || zWrite) ? gs_bit_addr(RES zpsm, zbp, fbw, uint(x), uint(y)) : 0u;
#endif
    return p;
}
INLINE void gs_pixel_commit(RES_DECL GsPix p)
{
    if (!p.live) return;
    uint r = p.r, g = p.g, b = p.b, a = p.a;
    uint fpsm = p.fpsm, test = p.test, flags = p.flags, fbmsk = p.fbmsk, al = p.al;
    // frame and Z loads are independent: both can be in flight together
    uint raw = p.frmw ? gs_read_at(RES fpsm, p.fBits, false) : 0u;
    uint zs = p.ztst >= 2u ? gs_read_at(RES p.zpsm, p.zBits, false) : 0u;
    uint fbrgba = raw;
    if (p.frmw)
    {
        if (gs_is_16(fpsm)) fbrgba = gs_5551_to_8888(raw);
        else if (fpsm == 1u) fbrgba |= 0x80000000u;
    }
    if (p.date)
    {
        bool datm = ((test >> 15u) & 1u) != 0u;
        if (fpsm == 0u && (((raw >> 31u) & 1u) != 0u) != datm) return;
        if ((fpsm == 2u || fpsm == 10u) && (((raw >> 15u) & 1u) != 0u) != datm) return;
    }
    if (p.ztst >= 2u)
    {
        if (p.ztst == 2u ? (p.z < zs) : (p.z <= zs)) return;
    }
    if (p.wFb)
    {
        bool abe = (flags & GSF_ABE) != 0u;
        if (abe && !(((flags & GSF_PABE) != 0u) && (a & 0x80u) == 0u))
        {
            uint as = al & 3u, bs = (al >> 2u) & 3u, cs = (al >> 4u) & 3u, ds = (al >> 6u) & 3u, fix = (al >> 8u) & 255u;
            int dr = int(fbrgba & 255u), dg = int((fbrgba >> 8u) & 255u), db = int((fbrgba >> 16u) & 255u);
            int ca = cs == 0u ? int(a) : (cs == 1u ? int(fbrgba >> 24u) : int(fix));
            int ir = int(r), ig = int(g), ib = int(b);
            r = gs_u8((((gs_blend_pick(as, ir, dr) - gs_blend_pick(bs, ir, dr)) * ca) >> 7) + gs_blend_pick(ds, ir, dr));
            g = gs_u8((((gs_blend_pick(as, ig, dg) - gs_blend_pick(bs, ig, dg)) * ca) >> 7) + gs_blend_pick(ds, ig, dg));
            b = gs_u8((((gs_blend_pick(as, ib, db) - gs_blend_pick(bs, ib, db)) * ca) >> 7) + gs_blend_pick(ds, ib, db));
        }
        if (p.wA && (flags & GSF_FBA) != 0u && fpsm != 1u) a |= 0x80u;
        uint pixel = gs_pack(r & 255u, g & 255u, b & 255u, a & 255u);
        if (fbmsk != 0u) pixel = (pixel & ~fbmsk) | (fbrgba & fbmsk);
        if (p.preserveDA) pixel = (pixel & 0xFFFFFFu) | (fbrgba & 0xFF000000u);
        if (gs_is_16(fpsm)) pixel = gs_8888_to_5551(pixel);
        gs_write_at(RES fpsm, p.fBits, pixel);
    }
    if (p.zWrite)
        gs_write_at(RES p.zpsm, p.zBits, p.z);
}
INLINE void gs_write_pixel(RES_DECL uint st, int x, int y, uint z, uint r, uint g, uint b, uint a, uint fog)
{
    gs_pixel_commit(RES gs_pixel_prepare(RES st, x, y, z, r, g, b, a, fog));
}

// ---------------------------------------------------------------- float-float arithmetic (for double-precision Z)
INLINE float2 gs_two_sum(float a, float b)
{
    float s = a + b;
    float bb = s - a;
    return float2(s, (a - (s - bb)) + (b - bb));
}
INLINE float2 gs_two_prod(float a, float b)
{
    float p = a * b;
    return float2(p, fma(a, b, -p));
}
// acc + (hi + lo) * w
INLINE float2 gs_ff_mul_add(float2 acc, float hi, float lo, float w)
{
    float2 p = gs_two_prod(hi, w);
    float2 q = gs_two_prod(lo, w);
    float2 s = gs_two_sum(acc.x, p.x);
    float e = s.y + acc.y + p.y + q.x + q.y;
    return gs_two_sum(s.x, e);
}

// ---------------------------------------------------------------- fragment entry (one per pixel of the raster quad)
// The quad only selects candidate pixels; coverage and attributes follow the CPU backend's DrawTriangle/DrawSprite
// arithmetic from the primitive record (REC_LD), so both renderers agree pixel for pixel.
// Split in two so that a backend can run the first part without any access to frame/Z memory: gs_shade (coverage,
// attributes, texture) and gs_commit (the ordered read-modify-write of local memory). See the Metal entry point.
struct GsShaded
{
    uint mode; // 0 nothing, 1 pixel (gs_pixel_commit), 2 upload (one gs_write)
    GsPix pix;
    uint psm, base, bw, value; // upload
};
INLINE GsShaded gs_shaded_none()
{
    GsShaded o;
    o.mode = 0u; o.psm = 0u; o.base = 0u; o.bw = 0u; o.value = 0u;
    o.pix.live = false;
    o.pix.r = 0u; o.pix.g = 0u; o.pix.b = 0u; o.pix.a = 0u; o.pix.z = 0u; o.pix.flags = 0u; o.pix.test = 0u; o.pix.fbmsk = 0u;
    o.pix.al = 0u; o.pix.fpsm = 0u; o.pix.zpsm = 0u; o.pix.fBits = 0u; o.pix.zBits = 0u; o.pix.ztst = 0u;
    o.pix.frmw = false; o.pix.wFb = false; o.pix.wA = false; o.pix.preserveDA = false; o.pix.date = false; o.pix.zWrite = false;
    return o;
}
// (x, y): the pixel; (spx, spy): where it is sampled (x + 0.5, y + 0.5 natively; a sub-pixel position in GS_HIRES).
INLINE GsShaded gs_shade(RES_DECL uint st, uint rec, int x, int y, float spx, float spy, uint flatRgba, uint flatZ, uint flatFog)
{
    GsShaded o = gs_shaded_none();
    uint flags = ST_LD(RES st + GSW_FLAGS);
    uint kind = flags & 7u;
    uint sx = ST_LD(RES st + GSW_SCISSORX), sy = ST_LD(RES st + GSW_SCISSORY);
    if (x < int(sx & 0xFFFFu) || x > int(sx >> 16u) || y < int(sy & 0xFFFFu) || y > int(sy >> 16u)) return o;
    if (kind == GSK_UPLOAD)
    {
        // word 0 = dbp|dbw<<14|dpsm<<20, 1 = dsax|dsay<<16, 2 = rrw|rrh<<16, 9 = staging offset, 10 = first pixel, 11 = count
        uint d = ST_LD(RES st + 0u), pos = ST_LD(RES st + 1u), rr = ST_LD(RES st + 2u);
        uint stg = ST_LD(RES st + 9u), first = ST_LD(RES st + 10u), count = ST_LD(RES st + 11u);
        uint rrw = rr & 0xFFFFu;
        int lx = x - int(pos & 0xFFFFu), ly = y - int(pos >> 16u);
        if (lx < 0 || ly < 0 || lx >= int(rrw)) return o;
        uint idx = uint(ly) * rrw + uint(lx);
        if (idx < first || idx >= first + count) return o;
        uint dpsm = (d >> 20u) & 63u;
        uint rel = idx - first, v = 0u;
        uint bpp = gs_bpp_unpacked(dpsm);
        if (dpsm == 1u || dpsm == 49u)
            v = STG_LD8(RES stg + rel * 3u) | (STG_LD8(RES stg + rel * 3u + 1u) << 8u) | (STG_LD8(RES stg + rel * 3u + 2u) << 16u);
        else if (gs_is_pal4(dpsm))
            v = (STG_LD8(RES stg + (rel >> 1u)) >> ((rel & 1u) * 4u)) & 15u;
        else if (dpsm == 27u || dpsm == 19u)
            v = STG_LD8(RES stg + rel);
        else if (bpp == 16u)
            v = STG_LD8(RES stg + rel * 2u) | (STG_LD8(RES stg + rel * 2u + 1u) << 8u);
        else
            v = STG_LD8(RES stg + rel * 4u) | (STG_LD8(RES stg + rel * 4u + 1u) << 8u) | (STG_LD8(RES stg + rel * 4u + 2u) << 16u) |
                (STG_LD8(RES stg + rel * 4u + 3u) << 24u);
        o.mode = 2u; o.psm = dpsm; o.base = d & 0x3FFFu; o.bw = max((d >> 14u) & 63u, 1u); o.value = v;
        return o;
    }
    uint r = flatRgba & 255u, g = (flatRgba >> 8u) & 255u, b = (flatRgba >> 16u) & 255u, a = flatRgba >> 24u;
    uint z = flatZ, fog = flatFog;
    bool tme = (flags & GSF_TME) != 0u && kind != GSK_FLAT;
    bool fst = (flags & GSF_FST) != 0u, linear = (flags & GSF_LINEAR) != 0u;
    uint wh = ST_LD(RES st + GSW_TEXWH);
    float texW = float(wh & 0xFFFFu), texH = float(wh >> 16u);
    float tu = 0.0, tv = 0.0;
    if (kind == GSK_TRIANGLE)
    {
        float fx0 = REC_LD(RES rec + 0u), fy0 = REC_LD(RES rec + 1u);
        float fx1 = REC_LD(RES rec + 16u), fy1 = REC_LD(RES rec + 17u);
        float fx2 = REC_LD(RES rec + 32u), fy2 = REC_LD(RES rec + 33u);
        float winding = REC_LD(RES rec + 13u), invAbsDenom = REC_LD(RES rec + 14u);
        float px = spx, py = spy;
        float w0 = (((fy1 - fy2) * (px - fx2) + (fx2 - fx1) * (py - fy2)) * winding) * invAbsDenom;
        float w1 = (((fy2 - fy0) * (px - fx2) + (fx0 - fx2) * (py - fy2)) * winding) * invAbsDenom;
        float w2 = 1.0 - w0 - w1;
#ifdef GS_FILL_TOPLEFT
        if (!gs_tri_covers(fx0, fy0, fx1, fy1, fx2, fy2, px, py)) return o; // session 42: fill rule (gs_fill_rule.h)
#else
        if (w0 < -1.0e-4 || w1 < -1.0e-4 || w2 < -1.0e-4) return o;
#endif
#ifdef GS_EXP_COVER
        return o;
#endif
        // Z as the CPU computes it in double: z_i = hi_i + lo_i, products and sums kept as float pairs
        float2 zs = gs_ff_mul_add(float2(0.0, 0.0), REC_LD(RES rec + 2u), REC_LD(RES rec + 15u), w0);
        zs = gs_ff_mul_add(zs, REC_LD(RES rec + 18u), REC_LD(RES rec + 31u), w1);
        zs = gs_ff_mul_add(zs, REC_LD(RES rec + 34u), REC_LD(RES rec + 47u), w2);
        float zfl = floor(zs.x);
        float zfrac = floor((zs.x - zfl) + zs.y + 0.5);
        z = (zfl + zfrac <= 0.0) ? 0u : (uint(zfl) + uint(int(zfrac)));
        if ((flags & GSF_IIP) != 0u)
        {
            r = gs_u8(int(REC_LD(RES rec + 4u) * w0 + REC_LD(RES rec + 20u) * w1 + REC_LD(RES rec + 36u) * w2));
            g = gs_u8(int(REC_LD(RES rec + 5u) * w0 + REC_LD(RES rec + 21u) * w1 + REC_LD(RES rec + 37u) * w2));
            b = gs_u8(int(REC_LD(RES rec + 6u) * w0 + REC_LD(RES rec + 22u) * w1 + REC_LD(RES rec + 38u) * w2));
            a = gs_u8(int(REC_LD(RES rec + 7u) * w0 + REC_LD(RES rec + 23u) * w1 + REC_LD(RES rec + 39u) * w2));
        }
        fog = gs_u8(int(REC_LD(RES rec + 3u) * w0 + REC_LD(RES rec + 19u) * w1 + REC_LD(RES rec + 35u) * w2));
        if (tme)
        {
            if (fst)
            {
                float fu = REC_LD(RES rec + 11u) * w0 + REC_LD(RES rec + 27u) * w1 + REC_LD(RES rec + 43u) * w2;
                float fv = REC_LD(RES rec + 12u) * w0 + REC_LD(RES rec + 28u) * w1 + REC_LD(RES rec + 44u) * w2;
                uint iu = uint(int(fu)) & 0xFFFFu, iv = uint(int(fv)) & 0xFFFFu;
                tu = float(iu) / 16.0; tv = float(iv) / 16.0;
            }
            else
            {
                float is = REC_LD(RES rec + 8u) * w0 + REC_LD(RES rec + 24u) * w1 + REC_LD(RES rec + 40u) * w2;
                float it = REC_LD(RES rec + 9u) * w0 + REC_LD(RES rec + 25u) * w1 + REC_LD(RES rec + 41u) * w2;
                float iq = REC_LD(RES rec + 10u) * w0 + REC_LD(RES rec + 26u) * w1 + REC_LD(RES rec + 42u) * w2;
                float invQ = gs_fdiv(1.0, (abs(iq) > 1.0e-8 ? iq : 1.0));
                tu = is * invQ * texW; tv = it * invQ * texH;
            }
        }
    }
    else if (kind == GSK_SPRITE && tme)
    {
        float x0 = REC_LD(RES rec + 0u), y0 = REC_LD(RES rec + 1u), spanX = REC_LD(RES rec + 2u), spanY = REC_LD(RES rec + 3u);
        float u0f = REC_LD(RES rec + 4u), v0f = REC_LD(RES rec + 5u), u1f = REC_LD(RES rec + 6u), v1f = REC_LD(RES rec + 7u);
        float ty = gs_fdiv(spy - y0, spanY); // = (y - y0 + 0.5) natively: every term is exact
        float texVf = v0f + (v1f - v0f) * ty;
        float tx = gs_fdiv(spx - x0, spanX);
        float texUf = u0f + (u1f - u0f) * tx;
        if (fst)
        {
            uint fu = uint(gs_clampi(int((texUf * 16.0) + 0.5), 0, 65535));
            uint fv = uint(gs_clampi(int((texVf * 16.0) + 0.5), 0, 65535));
            tu = float(fu) / 16.0; tv = float(fv) / 16.0;
        }
        else
        {
            // SampleTexture(s = texUf / texW, t = texVf / texH, q = 1)
            tu = gs_fdiv(texUf, texW) * 1.0 * texW; tv = gs_fdiv(texVf, texH) * 1.0 * texH;
        }
    }
    if (tme)
    {
#ifdef GS_EXP_NOTEX
        uint t = 0x80808080u ^ uint(tu) ^ (uint(tv) << 8u);
#else
        uint t = gs_sample(RES st, tu, tv, linear);
#endif
        uint c = gs_combine(ST_LD(RES st + GSW_TEX0A), r, g, b, a, t);
        r = c & 255u; g = (c >> 8u) & 255u; b = (c >> 16u) & 255u; a = c >> 24u;
    }
    o.pix = gs_pixel_prepare(RES st, x, y, z, r, g, b, a, fog);
    if (o.pix.live) o.mode = 1u;
    return o;
}
INLINE void gs_commit(RES_DECL uint st, int x, int y, GsShaded o)
{
    if (o.mode == 1u)
        gs_pixel_commit(RES o.pix);
    else if (o.mode == 2u)
        gs_write(RES o.psm, o.base, o.bw, uint(x), uint(y), o.value);
}
INLINE void gs_fragment(RES_DECL uint st, uint rec, int x, int y, uint flatRgba, uint flatZ, uint flatFog)
{
    gs_commit(RES st, x, y, gs_shade(RES st, rec, x, y, float(x) + 0.5, float(y) + 0.5, flatRgba, flatZ, flatFog));
}

struct GsVertex
{
    float x, y;
    uint st, rec, flatRgba, flatZ, flatFog, pad;
};
StructuredBuffer<GsVertex> g_verts : register(t1);
cbuffer GsDraw : register(b0)
{
    uint g_first;  // first vertex of the draw (SV_VertexID counts from 0 here)
    float g_sx;    // 2 / viewport width
    float g_sy;    // 2 / viewport height
    uint g_pad;
};
struct GsVOut
{
    float4 pos : SV_Position;
    nointerpolation uint st : GS_ST;
    nointerpolation uint rec : GS_REC;
    nointerpolation uint flatRgba : GS_RGBA;
    nointerpolation uint flatZ : GS_Z;
    nointerpolation uint flatFog : GS_FOG;
};
GsVOut gs_vs(uint vid : SV_VertexID)
{
    GsVertex i = g_verts[vid + g_first];
    GsVOut o;
    o.pos = float4(i.x * g_sx - 1.0, 1.0 - i.y * g_sy, 0.0, 1.0);
    o.st = i.st; o.rec = i.rec; o.flatRgba = i.flatRgba; o.flatZ = i.flatZ; o.flatFog = i.flatFog;
    return o;
}
// shading first (texture reads through the unordered alias g_tex), then the ordered read-modify-write through the ROV
void gs_fs(GsVOut i)
{
    int x = int(i.pos.x), y = int(i.pos.y);
    GsShaded o = gs_shade(i.st, i.rec, x, y, float(x) + 0.5, float(y) + 0.5, i.flatRgba, i.flatZ, i.flatFog);
    if (o.mode == 0u)
        return;
    gs_commit(i.st, x, y, o);
}
