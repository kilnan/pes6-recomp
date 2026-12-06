// One full-screen pass.
// Headset modes: each half of the screen is one eye; per pixel the lens's barrel correction (Cardboard style: the
// screen point at tan-angle p from the lens centre is seen at p * (1 + k1 r^2 + k2 r^4)), then the content: side by side
// (each eye its half), or a flat virtual screen fixed in the world (ray from each eye to a plane at a distance).
// Screen mode: the picture full screen, aspect fit, no lenses.
#include <metal_stdlib>
using namespace metal;

struct Uniforms {
    float4 rot0, rot1, rot2; // head rotation (columns): head -> world (x right, y up, -z forward)
    float2 screenM;    // physical screen size (m), landscape
    float ipd;         // lens centre distance (m)
    float lensScreen;  // screen to lens (m)
    float k1, k2;
    float tanHalf;     // tan(fov/2) of one eye's content, horizontal
    float eyeAspect;   // width / height of one eye's content (screen mode: of the whole picture)
    float vOffset;     // lens centre above the screen centre (m)
    uint layout;       // 0 side by side, 1 mono (virtual screen)
    float vsWidth;     // virtual screen width (m)
    float vsDist;      // virtual screen distance (m)
    uint mode;         // 0 headset, 1 plain screen
    float viewAspect;  // drawable width / height
    uint hasFrame;
};

struct VOut { float4 pos [[position]]; float2 uv; };

vertex VOut sv_vs(uint vid [[vertex_id]]) {
    const float2 p = float2((vid << 1) & 2, vid & 2);
    VOut o;
    o.pos = float4(p * 2.0 - 1.0, 0.0, 1.0);
    o.uv = float2(p.x, 1.0 - p.y);
    return o;
}

fragment float4 sv_fs(VOut in [[stage_in]], texture2d<float> tex [[texture(0)]], constant Uniforms &u [[buffer(0)]]) {
    constexpr sampler s(filter::linear, address::clamp_to_edge);
    if (u.mode == 1) {
        if (!u.hasFrame) return float4(0.06, 0.06, 0.08, 1);
        float2 uv = in.uv;
        if (u.viewAspect > u.eyeAspect) uv.x = (uv.x - 0.5) * u.viewAspect / u.eyeAspect + 0.5;
        else uv.y = (uv.y - 0.5) * u.eyeAspect / u.viewAspect + 0.5;
        if (any(uv < 0.0) || any(uv > 1.0)) return float4(0, 0, 0, 1);
        return float4(tex.sample(s, uv).rgb, 1);
    }
    const int eye = in.uv.x < 0.5 ? 0 : 1;
    const float2 m = float2((in.uv.x - 0.5) * u.screenM.x, (0.5 - in.uv.y) * u.screenM.y);
    const float2 lens = float2(eye == 0 ? -0.5 * u.ipd : 0.5 * u.ipd, u.vOffset);
    // keep each eye on its own half
    if ((eye == 0 && m.x > 0.0) || (eye == 1 && m.x < 0.0))
        return float4(0, 0, 0, 1);
    const float2 p = (m - lens) / u.lensScreen;
    const float r2 = dot(p, p);
    float2 q = p * (1.0 + u.k1 * r2 + u.k2 * r2 * r2);
    if (!u.hasFrame) {
        // no stream: a grid at the lens's view, to check the viewer alignment
        const float2 g = abs(fract(q * 4.0 + 0.5) - 0.5);
        const float l = min(g.x, g.y) < 0.02 ? 0.35 : 0.04;
        return float4(l, l, l * 1.3, 1);
    }
    float2 uv;
    if (u.layout == 1) {
        // a flat screen vsWidth wide at vsDist in front (at the last recentre), seen from each eye
        const float3x3 R = float3x3(u.rot0.xyz, u.rot1.xyz, u.rot2.xyz);
        const float3 o = R * float3(eye == 0 ? -0.5 * u.ipd : 0.5 * u.ipd, 0.0, 0.0);
        const float3 d = R * normalize(float3(q.x, q.y, -1.0));
        if (d.z > -1e-4) return float4(0, 0, 0, 1);
        const float t = (-u.vsDist - o.z) / d.z;
        const float3 hit = o + t * d;
        uv = float2(hit.x / u.vsWidth + 0.5, 0.5 - hit.y * u.eyeAspect / u.vsWidth);
    } else {
        uv = float2(0.5 + q.x / (2.0 * u.tanHalf), 0.5 - q.y * u.eyeAspect / (2.0 * u.tanHalf));
    }
    if (any(uv < 0.0) || any(uv > 1.0))
        return float4(0, 0, 0, 1);
    if (u.layout == 0)
        uv.x = (uv.x + float(eye)) * 0.5;
    return float4(tex.sample(s, uv).rgb, 1);
}
