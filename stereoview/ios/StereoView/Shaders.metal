// One full-screen pass: each half of the screen is one eye; per pixel, the lens's barrel correction (Cardboard style:
// the screen point at tan-angle p from the lens centre is seen at p * (1 + k1 r^2 + k2 r^4)), then the content.
#include <metal_stdlib>
using namespace metal;

struct Uniforms {
    float2 screenM;    // physical screen size (m), landscape
    float ipd;         // lens centre distance (m)
    float lensScreen;  // screen to lens (m)
    float k1, k2;
    float tanHalf;     // tan(fov/2) of one eye's content, horizontal
    float eyeAspect;   // width / height of one eye's content
    float vOffset;     // lens centre above the screen centre (m)
    uint layout;       // 0 side by side, 1 mono (virtual screen)
    float yaw, pitch;  // mono: head pose, pans the virtual screen
    float monoTanHalf; // mono: tan(half size) of the virtual screen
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
        const float ax = atan(q.x) - u.yaw, ay = atan(q.y) + u.pitch; // the screen stays put in the world
        if (abs(ax) > 1.5 || abs(ay) > 1.5) return float4(0, 0, 0, 1);
        uv = float2(0.5 + tan(ax) / (2.0 * u.monoTanHalf), 0.5 - tan(ay) * u.eyeAspect / (2.0 * u.monoTanHalf));
    } else {
        uv = float2(0.5 + q.x / (2.0 * u.tanHalf), 0.5 - q.y * u.eyeAspect / (2.0 * u.tanHalf));
    }
    if (any(uv < 0.0) || any(uv > 1.0))
        return float4(0, 0, 0, 1);
    if (u.layout == 0)
        uv.x = (uv.x + float(eye)) * 0.5;
    return float4(tex.sample(s, uv).rgb, 1);
}
