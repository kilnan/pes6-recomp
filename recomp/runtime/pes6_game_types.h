// The game's own data, as C++ types (SLES-54203, PAL; phase 1 "the game understood", 30/11).
// One place for the structures the port reads or will replace: camera and projection (docs/GAME_CAMERA.md), the 2D
// draw lists of menus and HUD (docs/GAME_2D.md) and the match HUD's data (docs/GAME_HUD.md).
//
// Rules:
//   - every struct mirrors guest memory byte for byte (little endian, as the host); offsets are checked with
//     static_assert, so a wrong field breaks the build, not the game;
//   - fields we do not know stay in the struct as `unk_<offset>` / `pad_<offset>`; nothing is guessed silently;
//   - each field says who writes it (W) and who reads it (R) when known, and how sure we are:
//     [F] verified (code read and/or live probe, PES6_GAME_PROBE), [I] inferred from code shape, [?] open;
//   - read guest memory with guestRead<T>(rdram, addr) (memcpy: no alignment or aliasing assumptions).
// Matrices are 4x4 floats, row-major, row vectors (p' = p * M), as sceVu0 uses them.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace pes6::game
{
    template <class T>
    inline T guestRead(const uint8_t *rdram, uint32_t addr)
    {
        T v;
        std::memcpy(&v, rdram + (addr & 0x01FFFFFFu), sizeof(T));
        return v;
    }
    template <class T>
    inline void guestWrite(uint8_t *rdram, uint32_t addr, const T &v)
    {
        std::memcpy(rdram + (addr & 0x01FFFFFFu), &v, sizeof(T));
    }

    struct Vec4 { float x, y, z, w; };
    struct Mat4 { float m[4][4]; };
    static_assert(sizeof(Vec4) == 16 && sizeof(Mat4) == 64);

    // =================================================================================================================
    // Camera and projection (docs/GAME_CAMERA.md)
    // =================================================================================================================

    // The camera module: resident BSS 0x3FB0A0..0x3FB410 (0x370 bytes, cleared by the init 0x129CA0).
    // Setters (each sets the dirty byte): 0x12A0D0 camera matrix, 0x129EB0 focal (and mode 0), 0x129E90 viewport size,
    // 0x129DE0 clip size, 0x129E70 near, 0x129E50 far, 0x129E30 z range, 0x129DD0 axis scale, 0x129E00 +0x30,
    // 0x129FD0/0x129ED0 fog, 0x12A0B0 +0x00. Builder: 0x12A110 (Pes6Camera_UpdateMatrices [D]), run lazily by the
    // getters when dirty: 0x129B60 clip, 0x129BA0 viewScreen, 0x129BE0 inverse, 0x129C20 worldScreen, 0x129C60 view.
    struct CameraModule
    {
        float    unk_000[3];       // +0x000 set by 0x12A0B0 (init 0,0,0; also 0x1CE8C0) [?]
        uint32_t pad_00C;
        float    fogStart;         // +0x010 0x3FB0B0 (0x129FD0; init 100000) [I: fog/depth range]
        float    fogEnd;           // +0x014 0x3FB0B4 (init 200000) [I]
        float    fogA;             // +0x018 0x3FB0B8 = (255-fogMin) + ... -> 0x4FDFEC (VU fog offset) [F: 0x142B80 copies it]
        float    fogB;             // +0x01C 0x3FB0BC = fogMin*start*end/(end-start) -> 0x4FDFDC (VU fog * Q) [F]
        uint8_t  fogMin;           // +0x020 0x3FB0C0 (0x129ED0, init 255) [I]
        uint8_t  pad_021[15];
        Vec4     unk_030;          // +0x030 0x3FB0D0 (0x129E00; init 0.3,0.3,0.3,1; also 0x17BA00, 0x17CC60) [?: not read by 0x12A110]
        Vec4     axisScale;        // +0x040 0x3FB0E0 (0x129DD0, from CameraWork+0x10): viewScreen = diag(1/x,1/y,1/z) x VSM [F code]
        float    focal;            // +0x050 0x3FB0F0 projection distance in pixels (W: 0x129EB0 <- CameraWork+8; 1430 in menus and
                                   //   play, 850.39 in the entrance, 512 before the first build) [F live]
        float    fovX;             // +0x054 0x3FB0F4 mode 1: focal = 320 / tan(fovX/2) [F code; mode 1 unused in play [I]]
        float    fovY;             // +0x058 0x3FB0F8 mode 2: focal = 240 / tan(fovY/2) [F code]
        int32_t  viewportW;        // +0x05C 0x3FB0FC display width (W: 0x129E90 from the display mode 0x140868): VSM x scale = W/512;
                                   //   512 from boot to match [F live]
        int32_t  viewportH;        // +0x060 0x3FB100 display height: VSM y scale = 640*H/(480*512) [F]
        int32_t  clipW;            // +0x064 0x3FB104 (W: 0x129DE0 from 0x2DB294/0x120CC8): clip m00 = 2*focal/clipW; 512 [F live]
        int32_t  clipH;            // +0x068 0x3FB108 clip m11 = 2*focal*640*viewportH/(480*viewportW*clipH) [F]
        float    zNear;            // +0x06C 0x3FB10C (0x129E70 <- CameraWork+0) [F]
        float    zFar;             // +0x070 0x3FB110 (0x129E50 <- CameraWork+4); the clip uses far + 1024 [F]
        float    centerX;          // +0x074 0x3FB114 screen centre offset (added to 2048) [F code]
        float    centerY;          // +0x078 0x3FB118 [F code]
        int32_t  zMin;             // +0x07C 0x3FB11C depth buffer range for the VSM (0x129E30: 1, 0xFFFF) [F code]
        int32_t  zMax;             // +0x080 0x3FB120 [F code]
        uint8_t  unk_084[0x110 - 0x084]; // 0x3FB124..0x3FB1AF [?]
        Mat4     viewScreen;       // +0x110 0x3FB1B0 sceVu0ViewScreenMatrix(focal, W/512, ..., cx 2048+centerX) x axis [F]
        Mat4     viewScreen0;      // +0x150 0x3FB1F0 the same with the centre without 2048 [F]
        Mat4     camera;           // +0x190 0x3FB230 world -> view as given to 0x12A0D0 [F]
        Mat4     view;             // +0x1D0 0x3FB270 camera, rows scaled by viewAxis when viewAxisOn [F]
        Mat4     worldScreen;      // +0x210 0x3FB2B0 view x viewScreen: [x y z 1]*M -> (X/W, Y/W) GS coordinates [F]
        Mat4     worldScreen0;     // +0x250 0x3FB2F0 view x viewScreen0 [F]
        Mat4     clip;             // +0x290 0x3FB330 view -> clip: m00 2f/clipW, m11, m22 (F+N)/(F-N), m23 1, m32 -2FN/(F-N); |x|,|y| <= w [F]
        Mat4     viewport;         // +0x2D0 0x3FB370 NDC -> screen: m00 clipW/2, m11 clipH/2, m22 (zMin-zMax)/2, row 3 = (2048+cx, 2048+cy, (zMin+zMax)/2, 1) [F code]
        Mat4     cameraInverse;    // +0x310 0x3FB3B0 view -> world (sceVu0InversMatrix of camera); row 3 = eye [F]
        Vec4     viewAxis;         // +0x350 0x3FB3F0 [F code]
        uint8_t  unk_360[2];       // +0x360 [?]
        uint8_t  dirty;            // +0x362 0x3FB402 rebuild on next get (Pes6Camera_MatricesDirty [D]) [F]
        uint8_t  viewAxisOn;       // +0x363 0x3FB403 [F code]
        uint8_t  focalMode;        // +0x364 0x3FB404 0 = focal, 1 = from fovX, 2 = from fovY (0x129EB0 sets 0) [F code]
        uint8_t  pad_365[0x370 - 0x365];
    };
    inline constexpr uint32_t kCameraModule = 0x003FB0A0u;
    static_assert(offsetof(CameraModule, fogA) == 0x18);
    static_assert(offsetof(CameraModule, axisScale) == 0x3FB0E0 - 0x3FB0A0);
    static_assert(offsetof(CameraModule, focal) == 0x3FB0F0 - 0x3FB0A0);
    static_assert(offsetof(CameraModule, viewportW) == 0x3FB0FC - 0x3FB0A0);
    static_assert(offsetof(CameraModule, clipW) == 0x3FB104 - 0x3FB0A0);
    static_assert(offsetof(CameraModule, zNear) == 0x3FB10C - 0x3FB0A0);
    static_assert(offsetof(CameraModule, zMax) == 0x3FB120 - 0x3FB0A0);
    static_assert(offsetof(CameraModule, viewScreen) == 0x3FB1B0 - 0x3FB0A0);
    static_assert(offsetof(CameraModule, camera) == 0x3FB230 - 0x3FB0A0);
    static_assert(offsetof(CameraModule, worldScreen) == 0x3FB2B0 - 0x3FB0A0);
    static_assert(offsetof(CameraModule, clip) == 0x3FB330 - 0x3FB0A0);
    static_assert(offsetof(CameraModule, viewport) == 0x3FB370 - 0x3FB0A0);
    static_assert(offsetof(CameraModule, cameraInverse) == 0x3FB3B0 - 0x3FB0A0);
    static_assert(offsetof(CameraModule, viewAxis) == 0x3FB3F0 - 0x3FB0A0);
    static_assert(offsetof(CameraModule, dirty) == 0x3FB402 - 0x3FB0A0);
    static_assert(offsetof(CameraModule, focalMode) == 0x3FB404 - 0x3FB0A0);
    static_assert(sizeof(CameraModule) == 0x370);

    // The game's working camera (Pes6Camera_Work [D]) 0x520570, 0xD0 bytes, and its two copies 0x5203C0/0x520490
    // (index 0x5203B0, pointer to the newest 0x5203B4). Pes6Camera_UpdateFrame 0x1A4150 (from 0x120E90) updates it and
    // copies it; when 0x520560 is set, 0x1A3940 hands the newest copy to the camera module (near, far, focal, axis,
    // matrix). In play the match camera code (0x204D90 -> 0x200080 -> mode 0x592743) writes eye and target.
    struct CameraWork
    {
        float    zNear;            // +0x00 0x520570 (50 in play; 0x1A56D0) [F]
        float    zFar;             // +0x04 0x520574 (16000) [F]
        float    focal;            // +0x08 0x520578 pixels: 1430 in play, ~497 in scripted shots (0x1A5670) [F]
        float    unk_0C;           // +0x0C [?]
        Vec4     axisScale;        // +0x10 0x520580 -> CameraModule::axisScale [F code: 0x1A397C]
        Vec4     eye;              // +0x20 0x520590 render units (0x1A55F0/0x1A5620, 0x1A4210) [F]
        Vec4     target;           // +0x30 0x5205A0 (0x1A5520/0x1A5550, 0x1A4210) [F]
        float    distance;         // +0x40 0x5205B0 [F]
        float    pad_44[3];
        Vec4     forward;          // +0x50 0x5205C0 [F]
        float    pitch, yaw, roll; // +0x60 0x5205D0 radians (0x1A3C90, 0x1A48A0) [F]; pitch also read by 0x1A3940 [I]
        float    pad_6C;
        Mat4     matrix;           // +0x70 0x5205E0 (0x1A3AC0: sceVu0CameraMatrix + roll) -> 0x12A0D0 = CameraModule::camera
                                   //   (GAME_INTERNALS calls it camera->world; sceVu0CameraMatrix makes world->view [I]) [F code]
        uint8_t  unk_B0[0xD0 - 0xB0]; // [?]
    };
    inline constexpr uint32_t kCameraWork = 0x00520570u;
    inline constexpr uint32_t kCameraBuffers = 0x005203C0u;  // 2 x CameraWork
    inline constexpr uint32_t kCameraBufferIndex = 0x005203B0u;
    inline constexpr uint32_t kCameraCurrent = 0x005203B4u;  // u32 pointer to the newest buffer
    inline constexpr uint32_t kCameraEnabled = 0x00520560u;  // u32: 0x1A3940 applies the newest buffer
    static_assert(offsetof(CameraWork, focal) == 0x08);
    static_assert(offsetof(CameraWork, axisScale) == 0x10);
    static_assert(offsetof(CameraWork, eye) == 0x20);
    static_assert(offsetof(CameraWork, target) == 0x30);
    static_assert(offsetof(CameraWork, forward) == 0x50);
    static_assert(offsetof(CameraWork, pitch) == 0x60);
    static_assert(offsetof(CameraWork, matrix) == 0x70);
    static_assert(sizeof(CameraWork) == 0xD0);

    // Per-camera draw constants for the VU1 kernels and the EE culling, 0x4FDFD0..0x4FE078, built by 0x142B80
    // (called per camera by 0x17B010 and 0x142A60) from viewScreen and the camera module; copied into each model's
    // draw context *(gp-0x5B74) +0x90..+0x120 by 0x142ED0/0x1428B0.
    struct DrawProjection
    {
        float    vs00, vs11, vs32, fogB;   // +0x00 0x4FDFD0 projection for the kernels: x = cx + vs00*X/W ... [F]
        float    cx, cy, vs22, fogA;       // +0x10 0x4FDFE0 [F]
        Vec4     screen;                   // +0x20 0x4FDFF0 {2*vs00/viewportW, 2*vs11/viewportH, (F+N)/(F-N), 1}: the "screen" frustum (model test 0x1420F0, full-clip kernel 0x140) [F]
        Vec4     screenT;                  // +0x30 0x4FE000 {0, 0, -2FN/(F-N), 0} [F]
        Vec4     guard;                    // +0x40 0x4FE010 {2*vs00/4080, 2*vs11/4080, ., 1}: guard band of the clipping kernels [F]
        Vec4     guardT;                   // +0x50 0x4FE020 [F]
        Mat4     parts;                    // +0x60 0x4FE030 clip matrix of the part test 0x142090 -> 0x134120 (m00 = screen.x) [F]
        uint64_t tex1;                     // +0xA0 0x4FE070 TEX1: K = -16*log2(focal) & 0xFFF, L from gp-32568 [F code]
    };
    inline constexpr uint32_t kDrawProjection = 0x004FDFD0u;
    static_assert(offsetof(DrawProjection, screen) == 0x4FDFF0 - 0x4FDFD0);
    static_assert(offsetof(DrawProjection, guard) == 0x4FE010 - 0x4FDFD0);
    static_assert(offsetof(DrawProjection, parts) == 0x4FE030 - 0x4FDFD0);
    static_assert(offsetof(DrawProjection, tex1) == 0x4FE070 - 0x4FDFD0);

    // Functions (addresses for overrides and probes).
    namespace fn
    {
        inline constexpr uint32_t kCameraBuild = 0x0012A110u;      // builds every matrix of CameraModule
        inline constexpr uint32_t kCameraSetMatrix = 0x0012A0D0u;
        inline constexpr uint32_t kGetClip = 0x00129B60u;          // -> &CameraModule::clip (rebuild if dirty)
        inline constexpr uint32_t kGetViewScreen = 0x00129BA0u;
        inline constexpr uint32_t kGetInverse = 0x00129BE0u;
        inline constexpr uint32_t kGetWorldScreen = 0x00129C20u;
        inline constexpr uint32_t kGetView = 0x00129C60u;
        inline constexpr uint32_t kCameraApply = 0x001A3940u;      // newest CameraWork -> CameraModule
        inline constexpr uint32_t kCameraFrame = 0x001A4150u;      // per frame (from 0x120E90)
        inline constexpr uint32_t kDrawProjectionBuild = 0x00142B80u;
        inline constexpr uint32_t kModelCull = 0x001420F0u;        // whole model vs DrawProjection::screen (1 = culled)
        inline constexpr uint32_t kPartCull = 0x00142090u;         // part box vs DrawProjection::parts
        // the readers of CameraModule::clip (all |x|,|y| <= w visibility tests, none projects for drawing):
        inline constexpr uint32_t kNodeCull = 0x00143040u;         // skinned nodes' pre-test (players), via 0x1AFDD0 -> 0x1A6B10
        inline constexpr uint32_t kFxSphereCull = 0x001839A0u;     // effect emitters: 8 corners of a cube around a point (1 = culled)
        inline constexpr uint32_t kFxSystem0800 = 0x0019B160u;     // effect type bit 0x800 of 0x51FFC8 (dispatcher 0x185DA0)
        inline constexpr uint32_t kFxSystem1000 = 0x0019A080u;     // effect type bit 0x1000
    }

    // =================================================================================================================
    // 2D draw lists (docs/GAME_2D.md): menus, HUD, captions, fades. GIF through VIF1 DIRECT (PATH2), no VU1.
    // =================================================================================================================

    // Pes6DrawList_Layers [D] 0x52B170: 4 layers of 36 bytes. Render 0x1EC140(layer) (tasks 0x1EC100/0x1EC110/
    // 0x1EC130/0x1EC120 for layers 0/1/2/3): sort by key (0x1EC650), then for each item: item.cursor = packet,
    // item.draw(item.arg), packets of 8192 bytes (0x1F50A0) sent with 0x1F5040; the layer is emptied after.
    struct DrawLayer
    {
        int32_t  count;            // +0x00 items this frame [F]
        uint32_t head;             // +0x04 first DrawItem (guest address) [F]
        uint32_t tail;             // +0x08 last DrawItem [F]
        int32_t  lastCount;        // +0x0C count when the sort array was sized (0x1EC570) [F code]
        int32_t  sortCapacity;     // +0x10 [F code]
        uint32_t sortArray;        // +0x14 u32[sortCapacity] [F code]
        uint32_t sortEnd;          // +0x18 [F code]
        int32_t  totalBytes;       // +0x1C sum of the items' packet sizes [F code]
        int32_t  bytesLeft;        // +0x20 room left in the current packet during the render [F code]
    };
    inline constexpr uint32_t kDrawLayers = 0x0052B170u;
    static_assert(sizeof(DrawLayer) == 36);

    // One draw-list entry (32 bytes, allocated by 0x1EC540; one per 2D object, kept by the object).
    // Added each frame by 0x1EC390(item, layer, size, f12 key) or 0x1EC450(item, key) (layer 0).
    struct DrawItem
    {
        float    key;              // +0x00 sort key [F code; order: see GAME_2D.md]
        uint32_t arg;              // +0x04 the 2D object (draw function's a0) [F]
        uint32_t draw;             // +0x08 draw function: writes GIF data at *cursor [F]
        uint32_t prev;             // +0x0C [F code]
        uint32_t next;             // +0x10 [F]
        uint8_t  layer;            // +0x14 [F code]
        uint8_t  pad_15[3];
        int32_t  size;             // +0x18 packet bytes the draw needs at most [F code]
        uint32_t cursor;           // +0x1C pointer to the packet cursor during the render [F code]
    };
    static_assert(sizeof(DrawItem) == 32);
    static_assert(offsetof(DrawItem, draw) == 8 && offsetof(DrawItem, next) == 16 && offsetof(DrawItem, size) == 24);


    // ---- the 2D object types (constructor -> draw function -> per-frame submit). Coordinates: x = 0 at the screen
    // centre, GS x = 2048 + x (XYOFFSET 1792 -> pixel 256 + x on the 512 buffer); y = 2048 + y * *(f32*)0x3E74B4
    // (0x1EBF50, the shared vertex transform) [F code, scale read live]. Sort key = z [F code].
    inline constexpr uint32_t kDrawPrimList = 0x001ECAA0u;   // PrimList          (submit 0x1EFB90, ctor 0x1EE0D0/0x1EDFC0)
    inline constexpr uint32_t kDrawText = 0x001DEA50u;       // TextObject        (submit 0x1E1BE0, ctor 0x1DF8D0/940/9C0/A30)
    inline constexpr uint32_t kDrawSprite = 0x001D8750u;     // SpriteNode        (submit 0x1D9430, ctor 0x1D83E0 via 0x1D7F90)
    inline constexpr uint32_t kDrawGsState = 0x001E5970u;    // GsStateObject     (submit 0x1E5990, ctor 0x1E6020/0x1E5F60)
    inline constexpr uint32_t kDrawQuadList0 = 0x001DB050u;  // textured quad list, layer 0 (submit 0x1DB970, ctor 0x1DB410)
    inline constexpr uint32_t kDrawNode1 = 0x001F2110u;      // generic node type 1 (submit 0x1F3BB0, ctor 0x1F4140 -> 0x1F3C00)
    inline constexpr uint32_t kDrawNode2 = 0x001F0C50u;      // generic node type 2

    // A list of quads (64 bytes): most of the match HUD (score, clock, radar) and the menus' panels.
    // GIF: PACKED A+D, PRIM by type: 0 flat, 1 textured, 2 gouraud, 3 gouraud textured TRISTRIP, 4 gouraud LINESTRIP;
    // ABE=1, FST=1 (UV, not STQ); per quad TEX0, RGBAQ, 4 x (UV, XYZ) = 160 bytes.
    struct PrimList
    {
        uint32_t first;            // +0x00 first PrimElement [F code]
        uint32_t last;             // +0x04 [F code]
        uint32_t unk_08;           // +0x08 [?]
        uint32_t item;             // +0x0C its DrawItem [F code]
        uint32_t type;             // +0x10 primitive type 0..4 (see above) [F code]
        uint32_t unk_14[3];        // [?]
        Vec4     pos;              // +0x20 origin; pos.z = sort key (0x1ED880) [F code]
        int32_t  packetSize;       // +0x30 [F code]
        uint16_t count;            // +0x34 elements [F code]
        uint16_t unk_36;
        uint8_t  enabled;          // +0x38 [F code]
        uint8_t  layer;            // +0x39 (0x1ED840) [F code]
        uint8_t  dirty;            // +0x3A [F code]
        uint8_t  pad_3B[5];
    };
    static_assert(sizeof(PrimList) == 64 && offsetof(PrimList, pos) == 0x20 && offsetof(PrimList, count) == 0x34);

    // One quad of a PrimList (288 bytes, added by 0x1EDD00).
    struct PrimElement
    {
        uint32_t list;             // +0x00 owner [F code]
        uint32_t prev, next;       // +0x04 / +0x08 [F code]
        uint32_t unk_0C;
        Vec4     offset;           // +0x10 (0x1EF860) [F code]
        Vec4     corner[4];        // +0x20 (0x1EF370(e, {x, y, w, h})) [F code]
        int32_t  gsXyz[4][4];      // +0x60 GS XYZ, rebuilt when dirty [F code]
        uint8_t  rgba[4][4];       // +0xA0 per vertex (alpha 0x1EEDA0) [F code]
        uint8_t  rgbaq[16];        // +0xB0 [F code]
        uint8_t  unk_C0[16];
        uint32_t texture;          // +0xD0 texture record (+0x08 cache key, +0x10 TEX0) (0x1EEAC0) [F code]
        uint32_t unk_D4;
        uint64_t uv[4];            // +0xD8 GS UV registers, texel << 4 (0x1EE630(e, s16 {u, v, w, h})) [F code]
        uint8_t  unk_F8[0x11C - 0xF8];
        uint8_t  visible;          // +0x11C (0x1EF900) [F code]
        uint8_t  flags;            // +0x11D bit 1: skipped by the draw [F code]
        uint8_t  dirty;            // +0x11E [F code]
        uint8_t  pad_11F;
    };
    static_assert(sizeof(PrimElement) == 288 && offsetof(PrimElement, texture) == 208 && offsetof(PrimElement, uv) == 216 &&
                  offsetof(PrimElement, visible) == 284 && offsetof(PrimElement, rgba) == 160);

    // A text string (124 bytes) in a bitmap font; one quad per glyph (glyph records at +0x08 [?]).
    struct TextObject
    {
        uint32_t unk_00[6];
        uint32_t text;             // +0x18 char* (SetText 0x1DF820) [F code]
        float    x, y;             // +0x1C / +0x20 [F code]
        uint32_t unk_24[9];
        uint8_t  rgba[4];          // +0x48 (0x1DF460; alpha 0x1DF420) [F code]
        uint32_t unk_4C[2];
        float    key;              // +0x54 z = sort key (0x1DEF70) [F code]
        uint32_t item;             // +0x58 [F code]
        uint32_t unk_5C;
        uint32_t colour[2];        // +0x60 (default FFFFFFFF / FF000000) [F code]
        uint32_t unk_68[3];
        uint8_t  dirty;            // +0x74 bit 0 text, 1 position, 2 colour [F code]
        uint8_t  unk_75[2];
        uint8_t  layer;            // +0x77 (0x1DEF30) [F code]
        uint8_t  visible;          // +0x78 (0x1DF4F0) [F code]
        uint8_t  pad_79[3];
    };
    static_assert(offsetof(TextObject, text) == 0x18 && offsetof(TextObject, rgba) == 0x48 && offsetof(TextObject, key) == 0x54 &&
                  offsetof(TextObject, visible) == 0x78 && sizeof(TextObject) == 124);

    // A node of a layout bank (176 bytes): animated sprite made of the bank's parts (menus, captions).
    struct SpriteNode
    {
        uint32_t unk_00[7];
        uint32_t layout;           // +0x1C layout (parts) [F code]
        uint32_t unk_20[3];
        uint32_t parent;           // +0x2C [F code]
        uint32_t unk_30;
        uint32_t item;             // +0x34 [F code]
        uint32_t unk_38[4];
        uint32_t anim;             // +0x48 animation (u16 frame count at +0; submit 0x1D9430 skips the node when 0) [F code]
        int16_t  frame;            // +0x4C (0x1D7D80) [F code]
        int16_t  frame2;           // +0x4E [?]
        uint32_t unk_50;
        uint8_t  rgba[4];          // +0x54 (255 -> 0x80) [F code]
        uint32_t unk_58;
        float    colourMul[4];     // +0x5C (alpha +0x68, 0x1D76B0) [F code]
        uint32_t unk_6C;
        Vec4     pos;              // +0x70 (set 0x1D7CE0, get 0x1D7BE0) [F code]
        Vec4     scale;            // +0x80 [F code]
        float    unk_90[5];
        uint8_t  visible;          // +0xA4 (0x1D7D60) [F code]
        uint8_t  layer;            // +0xA5 (0x1D7840) [F code]
        uint8_t  dirty;            // +0xA6 (bit 0: z) [F code]
        uint8_t  unk_A7[9];        // +0xA7 [?]; pos.z (+0x78) is the sort key (Pes6Sprite_SetPositionZ 0x1D7880 [D])
    };
    static_assert(offsetof(SpriteNode, layout) == 0x1C && offsetof(SpriteNode, item) == 0x34 && offsetof(SpriteNode, rgba) == 0x54 &&
                  offsetof(SpriteNode, pos) == 0x70 && offsetof(SpriteNode, visible) == 0xA4 && sizeof(SpriteNode) == 176);

    // GS state change in the list (64 bytes): A+D ALPHA_1, CLAMP_1, TEST_1, TEX1_1, ZBUF_1, SCISSOR_1 by mask.
    struct GsStateObject
    {
        uint32_t unk_00[14];
        float    key;              // +0x38 [F code]
        uint16_t mask;             // +0x3C registers written [F code]
        uint8_t  layer;            // +0x3E (0x1E59F0) [F code]
        uint8_t  pad_3F;
    };
    static_assert(sizeof(GsStateObject) == 64);

    // =================================================================================================================
    // The match HUD's data (docs/GAME_HUD.md): what PES6_HUD (pes6_hud.cpp) reads at each tick.
    // =================================================================================================================
    namespace hud
    {
        // component 24 (score and clock, 0xC70810): the HUD's copies, s16 goals left/right (already swapped by the side
        // 0x591DCC; the s16 after each is not the score: 0-1 reads 0x00010001 as s32), s16 minutes, seconds and period
        // label [F live: 0-0 and 0-1]
        inline constexpr uint32_t kGoalsLeft = 0x00CCBD04u;
        inline constexpr uint32_t kGoalsRight = 0x00CCBD08u;
        inline constexpr uint32_t kMinutes = 0x00CCBD0Cu;
        inline constexpr uint32_t kSeconds = 0x00CCBD10u;
        inline constexpr uint32_t kPeriod = 0x00CCBD14u;
        inline constexpr uint32_t kPeriodUv = 0x00CA8550u;     // s16 {u, v, ?, ?} per period label (8 bytes) [I]
        // component 23 (radar, 0xC916B0): the 22 players from 0x58E5B0 + id*0x240 (+0xE0, +0xE8), the ball, the pads'
        // players; draw order alternating every 16 updates (counter at gp - 19152) [F code and live, docs/GAME_HUD.md §9.3]
        inline constexpr uint32_t kRadarMode = 0x00CCD8B0u;    // u32 0..3: 0/1 (x*sx, z*sz), 2/3 (z*sz, -x*sx)
        inline constexpr uint32_t kRadarFlags = 0x00CCD8ACu;   // bit 0: positions updated (with kRadarFlags2 bit 0)
        inline constexpr uint32_t kRadarFlags2 = 0x00CCD8E0u;
        // extra radar points (0xC90750 makes them, 0xC90910 places them; none in an exhibition match) [F code, live 0]
        inline constexpr uint32_t kRadarCount = 0x00CCD8D4u;   // s32 entries
        inline constexpr uint32_t kRadarEntries = 0x00CCD8D8u; // u32 -> RadarEntry[count]
        inline constexpr uint32_t kRadarElements = 0x00CCD8DCu;// u32 -> u32 PrimElement*[count]
        // per mode m: rectangle {x0, y0, w, h} at 0xCA8990 + 16m (origin = (x0 + w/2, y0 + h)), field half sizes
        // {a, b} at 0xCA89F0 + 8m, scales {c, d} at 0xCA8A10 + 8m: sx = c * (w/2) / a, sz = d * h / b
        inline constexpr uint32_t kRadarRect = 0x00CA8990u;
        inline constexpr uint32_t kRadarHalf = 0x00CA89F0u;
        inline constexpr uint32_t kRadarScale = 0x00CA8A10u;
        // the pads' cursors: 8 x 0x28, +0x10 = controlled player id 1..22 (0xFF: pad not in the match) [F]
        inline constexpr uint32_t kPadCursors = 0x00592800u;
        struct RadarEntry
        {
            float    x, z;          // +0 / +4 the player's (or ball's) position as the radar takes it [F code]
            uint8_t  rgba[4];       // +8 colour (0x1EEE60 sets the element's colour from here); alpha +11 > 0: placed and
                                    //   visible, 0: hidden (0xC909B0) [F code]
        };
        static_assert(sizeof(RadarEntry) == 12);
    }

    namespace fn
    {
        inline constexpr uint32_t kDrawListRender = 0x001EC140u;
        inline constexpr uint32_t kDrawListAdd = 0x001EC390u;      // (item, layer, size, f12 key)
        inline constexpr uint32_t kDrawListAdd0 = 0x001EC450u;     // (item, f12 key), layer 0
        inline constexpr uint32_t kDrawItemSetDraw = 0x001EC4C0u;  // (item, arg, draw)
        inline constexpr uint32_t kDrawItemNew = 0x001EC540u;
        inline constexpr uint32_t kVifPacketSend = 0x001F5040u;
    }
}
