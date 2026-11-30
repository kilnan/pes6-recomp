// The game's menus and 2D screens, as C++ types (SLES-54203, PAL; phase 2c preparation, 30/11): layout banks and
// their sprites, text objects and fonts, string tables. Companion of pes6_game_types.h (draw lists, PrimList, the
// short SpriteNode/TextObject views of phase 1); docs/GAME_MENUS.md explains the system, this file holds the bytes.
//
// Same rules as pes6_game_types.h:
//   - every struct mirrors guest memory byte for byte (little endian); offsets are checked with static_assert;
//   - unknown bytes stay as `unk_<offset>` / `pad_<offset>`, nothing is guessed silently;
//   - [F] verified (code read at the address given, disc data, or the live probe PES6_MENU_PROBE), [I] inferred from
//     code shape, [?] open. Pointers are guest addresses (uint32_t).
// Corrections to phase 1 (pes6_game_types.h SpriteNode, kept there as it was): +0x48 is the animation *group*
// pointer, +0x4C is the timer inside the current key and +0x4E the key index; the draw-list key is +0x38 =
// pos.z + layout.z, not pos.z (GAME_MENUS.md §2.4).
#pragma once

#include "pes6_game_types.h"

namespace pes6::game::menu
{
    // =================================================================================================================
    // Layout banks (files of 0_TEXT.AFS: id 0x0001nnnn = entry nnnn) [F 0x1D5350 relocation, 0x1D51F0 build, disc]
    // =================================================================================================================

    // The file: no magic; 4 offsets to directories, relocated in place by 0x1D5350 (an offset becomes base + offset
    // only while it is <= base, so relocating twice is harmless).
    struct BankDirectory
    {
        uint32_t count;            // +0x00
        uint32_t entries;          // +0x04 u32[count]: offsets (then pointers) to the records
    };
    static_assert(sizeof(BankDirectory) == 8);

    struct BankFileHeader
    {
        uint32_t resources;        // +0x00 BankDirectory: entries are C strings, texture names ("common_wind") [F]
        uint32_t layouts;          // +0x04 BankDirectory of LayoutRecord [F]
        uint32_t groups;           // +0x08 BankDirectory of AnimGroup [F]
        uint32_t fonts;            // +0x0C BankDirectory: entries are 3-letter font names ("wkm") [F]
    };
    static_assert(sizeof(BankFileHeader) == 16);

    // One layout = one picture of a sprite: its parts (textured triangle strips), text slots and anchors.
    struct LayoutRecord
    {
        uint8_t  partCount;        // +0x00 [F]
        uint8_t  textCount;        // +0x01 LayoutTextSlot records at +0x10 [F 0x1D61A0/0x1D7290]
        uint8_t  anchorCount;      // +0x02 LayoutAnchor records at +0x14 [F 0x1D7A20/0x1D79A0]
        uint8_t  unk_03;           // [?]
        int16_t  x, y;             // +0x04 / +0x06 pixels, 12.4 fixed [F]
        int16_t  z;                // +0x08 integer; added to the sprite's pos.z for the draw-list key [F 0x1D97E0]
        int16_t  w;                // +0x0A [I]
        uint32_t parts;            // +0x0C u32[partCount] -> LayoutPart [F]
        uint32_t textSlots;        // +0x10 -> LayoutTextSlot[textCount] [F]
        uint32_t anchors;          // +0x14 -> LayoutAnchor[anchorCount] [F]
    };
    static_assert(sizeof(LayoutRecord) == 0x18 && offsetof(LayoutRecord, z) == 8 && offsetof(LayoutRecord, parts) == 0x0C);

    // One textured triangle strip of a layout.
    struct LayoutPart
    {
        uint8_t  unk_00;           // [?]
        uint8_t  cull;             // +0x01 backface test of the strip (0x1E7D10 from 0x1D96D0) [F]
        uint8_t  hasColours;       // +0x02 per-vertex RGBA at +0x18 [F 0x1D88B0]
        uint8_t  resource;         // +0x03 index into the bank's resources (texture) [F 0x1D88B0]
        uint16_t vertexCount;      // +0x04 [F]
        uint8_t  rgba[4];          // +0x06 colour when !hasColours (0x80 = 1.0) [F]
        int16_t  x, y;             // +0x0A / +0x0C 12.4 [F]
        int16_t  z;                // +0x0E integer (vertex depth only, not the list key) [F]
        uint32_t vertices;         // +0x10 s16 {x, y (12.4), z} per vertex, stride 6 [F]
        uint32_t st;               // +0x14 s16 {s, t} per vertex, 4.12 normalised ST (GIF FST = 0) [F]
        uint32_t colours;          // +0x18 u8 RGBA per vertex, relocated only when hasColours [F]
    };
    static_assert(sizeof(LayoutPart) == 0x1C && offsetof(LayoutPart, vertices) == 0x10);

    // A text slot of a layout: a TextObject created by 0x1D6EF0 and drawn as a part (0x1D6B10).
    struct LayoutTextSlot
    {
        uint8_t  unk_00;
        uint8_t  font;             // +0x01 index into the bank's font names (bank +0x18) [F]
        uint8_t  kind;             // +0x02 low 3 bits: alignment [F partial]
        uint8_t  unk_03;
        int16_t  x, y;             // +0x04 / +0x06 [F]
        uint16_t unk_08;
        int16_t  w, h;             // +0x0A / +0x0C box [F]
        uint8_t  outline;          // +0x0E [F 0x1D6EF0]
        uint8_t  colour;           // +0x0F colour index [F 0x1D6EF0]
        uint16_t stringId;         // +0x10 [F]
        uint16_t unk_12;
        int32_t  unk_14;           // [?]
    };
    static_assert(sizeof(LayoutTextSlot) == 0x18 && offsetof(LayoutTextSlot, stringId) == 0x10);

    // A named point of a layout where the menu code hangs child sprites, PrimLists or texts (0x1D7A20, 0x365340).
    struct LayoutAnchor
    {
        uint16_t unk_00;
        uint16_t id;               // +0x02 [F]
        int16_t  x, y;             // +0x04 / +0x06 12.4 [F]
        int16_t  z;                // +0x08 integer; anchor z = pos.z + layout.z + anchor.z (0x1D79A0) [F]
        int16_t  w, h;             // +0x0A / +0x0C 12.4 [F]
    };
    static_assert(sizeof(LayoutAnchor) == 0x0E);

    // Animation: a group is a list of keys, each a whole layout shown for some frames (no interpolation) [F 0x1D9430].
    struct AnimGroup
    {
        uint16_t keyCount;         // +0x00
        uint8_t  endMode;          // +0x02 1: stop on the last key, else wrap [F]
        uint8_t  texRefCount;      // +0x03
        uint32_t keys;             // +0x04 -> AnimKey[keyCount] [F]
        uint32_t texRefs;          // +0x08 -> {s16 resource, s16 ?}[texRefCount] (made resident by 0x1D8750) [F, 2nd [?]]
    };
    static_assert(sizeof(AnimGroup) == 12);
    struct AnimKey
    {
        uint16_t layout;           // index in the bank's layout directory
        uint16_t frames;           // duration in game frames
    };
    static_assert(sizeof(AnimKey) == 4);

    // The bank once loaded (44 bytes, 0x1D51F0); list head/tail at kBankList/kBankList+4.
    struct LayoutBank
    {
        uint32_t prev, next;       // +0x00 / +0x04
        int32_t  id;               // +0x08 file id (0x0001nnnn), | i << 24 for the i-th bank of a package [F]
        uint32_t file;             // +0x0C BankFileHeader [F]
        uint32_t layouts;          // +0x10 BankDirectory of layouts [F]
        uint32_t resources;        // +0x14 BankResource[resources.count] [F 0x1D6050]
        uint32_t fonts;            // +0x18 font indices (0x1DD420) [F]
        int32_t  instances;        // +0x1C [F]
        uint32_t first, last;      // +0x20 / +0x24 sprites of this bank (LayoutSprite +0x08 links) [F]
        uint8_t  inPackage;        // +0x28 [F]
        uint8_t  pad_29[3];
    };
    static_assert(sizeof(LayoutBank) == 44);

    struct BankResource
    {
        int32_t  handle;           // +0x00 0x1E6660(name): the texture registry 0x52B124/0x52B128 [F]
        uint32_t node;             // +0x04 0x1E6E10(handle) -> texture node: +0x08 texture, +0x10 TEX0 (refreshed by
                                   //       0x138C10 at each draw, which also makes it resident) [F code, TEX0 [I]]
    };
    static_assert(sizeof(BankResource) == 8);

    // =================================================================================================================
    // LayoutSprite: the full view of the 176-byte sprite of a layout bank (ctor 0x1D83E0, via 0x1D7F90 = with a per-frame
    // submit callback 0x1D9420, or 0x1D7F80 = without; draw 0x1D8750 -> geometry 0x1D88B0; submit 0x1D9430).
    // =================================================================================================================
    struct PartInstance
    {
        uint32_t block;            // +0x00 one allocation of n x 32 bytes [F 0x1D81D0]
        uint32_t transformed;      // +0x04 s32 x 4 per vertex [F]
        uint32_t xyz;              // +0x08 u64 GS XYZ per vertex [F]
        uint32_t st;               // +0x0C u64 GS ST per vertex [F]
        uint16_t vertexCount;      // +0x10 [F]
        uint8_t  culled;           // +0x12 strip faces away (0x1D96D0): not drawn [F]
        uint8_t  pad_13;
    };
    static_assert(sizeof(PartInstance) == 0x14);

    struct LayoutSprite
    {
        uint32_t prev, next;       // +0x00 global sprite list 0x3E994C/0x3E9950 (0x1D93C0 adds, 0x1D9380 removes) [F]
        uint32_t bankPrev, bankNext; // +0x08 the bank's instance list (0x1D4E90/0x1D4E50) [F]
        uint32_t attachCount;      // +0x10 attachments (children: update cb +0x14, destroy cb +0x18 of each node) [F]
        uint32_t attachFirst, attachLast; // +0x14 / +0x18 [F]
        uint32_t layout;           // +0x1C LayoutRecord of the current key [F 0x1D7D80]
        uint32_t key;              // +0x20 current AnimKey [F]
        uint32_t partCount;        // +0x24 [F 0x1D81D0]
        uint32_t parts;            // +0x28 PartInstance[partCount] [F]
        uint32_t bank;             // +0x2C LayoutBank [F]
        uint32_t frameCallback;    // +0x30 node of 0x1EB1D0(sprite, 0x1D9420) (0x1D7F90 only) [F]
        uint32_t item;             // +0x34 DrawItem [F]
        float    listKey;          // +0x38 draw-list key = pos.z + layout.z (0x1D97E0) [F code]
        float    zMin, zMax;       // +0x3C / +0x40 clamped vertex z range [F]
        int32_t  group;            // +0x44 animation group index [F 0x1D7E40]
        uint32_t groupPtr;         // +0x48 AnimGroup (0: not submitted) [F]
        int16_t  timer;            // +0x4C frames spent in the current key [F]
        int16_t  keyIndex;         // +0x4E [F]
        int32_t  packetSize;       // +0x50 estimate, the draw item's size [F 0x1D7FA0]
        uint8_t  rgba[4];          // +0x54 255 -> 0x80, else v >> 1 (0x1D78E0) [F]
        float    q;                // +0x58 1.0 [F]
        float    colourMul[4];     // +0x5C clamped >= 0; alpha +0x68 = v / 255 (0x1D76B0) [F]
        uint32_t unk_6C;           // [?]
        Vec4     pos;              // +0x70 x, y pixels from the screen centre, z (0x1D7CE0/0x1D7BE0/0x1D7880) [F]
        Vec4     scale;            // +0x80 1.0 at creation [F]
        float    rotation[3];      // +0x90 x, y, z (0x1EB5C0) [F]
        float    stScroll[2];      // +0x9C added to every ST (0x1EB500) [F]
        uint8_t  visible;          // +0xA4 [F]
        uint8_t  layer;            // +0xA5 0..3 [F]
        uint8_t  dirty;            // +0xA6 bit 0 geometry, bit 1 ST; 0xFF on a key change [F]
        uint8_t  direction;        // +0xA7 0 forward, 1 reverse, else frozen [F 0x1D9430]
        uint8_t  playState;        // +0xA8 2 = playing [F]
        uint8_t  colourMode;       // +0xA9 0: part colour; 1: sprite colour only; 2: part RGB, sprite alpha;
                                   //       3: sprite RGB, part alpha (0x1D88B0) [F]
        uint8_t  unk_AA[6];        // [?]
    };
    static_assert(sizeof(LayoutSprite) == 176 && offsetof(LayoutSprite, listKey) == 0x38 && offsetof(LayoutSprite, keyIndex) == 0x4E &&
                  offsetof(LayoutSprite, rgba) == 0x54 && offsetof(LayoutSprite, pos) == 0x70 && offsetof(LayoutSprite, rotation) == 0x90 &&
                  offsetof(LayoutSprite, visible) == 0xA4 && offsetof(LayoutSprite, colourMode) == 0xA9);

    // =================================================================================================================
    // Text and fonts (TextObject: ctor 0x1DFAD0 via 0x1DF8D0/0x1DF940/0x1DF9C0/0x1DFA30, draw 0x1DEA50 -> 0x1DEB60,
    // submit 0x1E1BE0). Text is UTF-8; escapes 0x11 + letter (GAME_MENUS.md §3.3).
    // =================================================================================================================
    struct TextFull
    {
        uint32_t fontSlot;         // +0x00 kFontSlots + id * 16 [F 0x1DFAD0]
        uint32_t fontAlias;        // +0x04 alias entry (0x1F4380) [F]
        uint32_t glyphFirst, glyphLast; // +0x08 / +0x0C GlyphNode list [F 0x1E51E0]
        int32_t  fontId;           // +0x10 [F]
        int32_t  fontResolved;     // +0x14 after the alias [F]
        uint32_t text;             // +0x18 heap copy, \x11 substitutions expanded (0x1DF820, 0x1DFF50) [F]
        float    x, y;             // +0x1C / +0x20 from the screen centre (0x1DF750) [F]
        float    boxW, boxH;       // +0x24 / +0x28 FLT_MAX by default (0x1DF510) [F]
        float    charSpacing;      // +0x2C [F 0x1E2080]
        float    lineSpacing;      // +0x30 [F]
        float    scaleX, scaleY;   // +0x34 / +0x38 (0x1DF070) [F]
        uint32_t pages;            // +0x3C atlas pages used [F 0x1E1DC0]
        uint16_t pageCount;        // +0x40 [F]
        uint16_t engine;           // +0x42 0 auto, 1 per character (0x1E21D0), 2 per word (0x1E2F90) [F]
        uint16_t glyphCount;       // +0x44 [F]
        uint16_t visibleGlyphs;    // +0x46 [F]
        uint8_t  rgba[4];          // +0x48 (0x1DF460) [F]
        float    alpha;            // +0x4C multiplier 0..1 (0x1DF3B0) [F]
        int32_t  packetSize;       // +0x50 [F]
        float    key;              // +0x54 z = draw-list key [F]
        uint32_t item;             // +0x58 [F]
        uint32_t update;           // +0x5C per-frame node (0x1DF940/0x1DFA30) [F]
        uint8_t  fill[4];          // +0x60 FFFFFFFF [F]
        uint8_t  outlineColour[4]; // +0x64 FF000000 [F]
        uint32_t revealGlyph;      // +0x68 typewriter: current glyph [F 0x1DF130/0x1E4640]
        uint8_t  revealOn;         // +0x6C
        uint8_t  revealFramesPerChar; // +0x6D
        uint8_t  revealCounter;    // +0x6E
        uint8_t  revealAlpha;      // +0x6F
        uint8_t  revealStep;       // +0x70 255 / n
        uint8_t  revealStarted;    // +0x71
        uint16_t revealShown;      // +0x72
        uint8_t  dirty;            // +0x74 1 relayout, 2 move, 4 colour, 8 pages [F 0x1E1C80]
        uint8_t  align;            // +0x75 low nibble 0 left / 1 centre / 2 right; bit 4 no wrap, shrink to fit [F]
        uint8_t  valign;           // +0x76 0 / 1 / 2 [F 0x1DF330]
        uint8_t  layer;            // +0x77 [F]
        uint8_t  visible;          // +0x78 [F]
        uint8_t  hasGlyphs;        // +0x79 [F]
        uint8_t  outline;          // +0x7A 0..2, 16-colour fonts only [F]
        uint8_t  lineBreakRule;    // +0x7B punctuation table 0x3D29B0 (ctor: 1) [F]
    };
    static_assert(sizeof(TextFull) == 124 && offsetof(TextFull, text) == 0x18 && offsetof(TextFull, rgba) == 0x48 &&
                  offsetof(TextFull, key) == 0x54 && offsetof(TextFull, dirty) == 0x74 && offsetof(TextFull, visible) == 0x78);

    // One glyph of a text (176 bytes, 0x1E51E0): one quad.
    struct GlyphNode
    {
        uint32_t next;             // +0x00 [F]
        uint32_t cell;             // +0x04 AtlasCell [F]
        uint32_t unk_08[2];
        Vec4     local[4];         // +0x10 corners (0x1E5010) [F]
        int32_t  screen[4][4];     // +0x50 corners after 0x1EBF50: GS X, Y (12.4, with the 2048 offset, no half-pixel
                                   //       bias yet), GS Z, list key (s32) [F live 30/11; was Vec4 in the first draft]
        uint8_t  rgba[4];          // +0x90 [F]
        uint32_t unk_94;
        uint8_t  rgbaq[8];         // +0x98 halved channels, Q = 1.0 [F]
        uint32_t code;             // +0xA0 UTF-8 bytes packed big-endian (é = 0xC3A9) [F]
        uint16_t flags;            // +0xA4 bit 0: fixed white (0x3E74A8) [F 0x1F4CD0]
        uint8_t  inside;           // +0xA6 inside the cull area [F]
        uint8_t  unk_A7[9];
    };
    static_assert(sizeof(GlyphNode) == 176 && offsetof(GlyphNode, screen) == 0x50 && offsetof(GlyphNode, code) == 0xA0);

    // Font table: 32 descriptors at kFontDescriptors (12 bytes) [F 0x1DDAE0, disc]; slots at kFontSlots (16 bytes).
    struct FontDescriptor
    {
        uint32_t fileId;           // 0x0001nnnn = 0_TEXT.AFS entry (0x10219..0x10237, 0x10034/0x10035) [F]
        uint32_t fallbacks;        // -> s32 list ended by -1 [F]
        uint32_t name;             // -> "wkm" ... (C string; 23 = wkm 0x10035, 25 = wkb 0x10034) [F ELF + live 30/11]
    };
    static_assert(sizeof(FontDescriptor) == 12);
    struct FontSlot
    {
        uint32_t data;             // +0x00 FontHeader (0 while not loaded) [F]
        int32_t  descriptor;       // +0x04 [F]
        uint32_t loaderValue;      // +0x08 [?]
        uint32_t locked;           // +0x0C [F]
    };
    static_assert(sizeof(FontSlot) == 16);
    struct FontAlias               // 8 at kFontAliases (0x1F43F0)
    {
        int32_t  target, source;   // +0x00 / +0x04
        float    scaleX, scaleY;   // +0x08 / +0x0C
        char     name[4];          // +0x10
        int32_t  type;             // +0x14
    };
    static_assert(sizeof(FontAlias) == 24);

    // The font file (after the Konami wrapper) [F 0x1DCFE0/0x1E06D0, disc].
    struct FontHeader
    {
        uint16_t glyphCount;       // +0x00
        uint8_t  cellW, cellH;     // +0x02 / +0x03
        uint32_t buckets;          // +0x04 54 x {u16 n, u32 offset} (binary search per bucket) [F]
        uint32_t clut;             // +0x08 16 colours: 0..7 white alpha 0..0x7F, 8..15 black alpha 0x80 (outline) [F]
        uint16_t colours;          // +0x0C 16 or 256 (font 0x34: 1 [?]) [F]
        uint16_t pad_0E;
    };
    static_assert(sizeof(FontHeader) == 16);
    struct FontGlyph
    {
        uint32_t code;             // +0x00 UTF-8 bytes, big-endian [F]
        uint16_t dataSize;         // +0x04 [I]
        uint8_t  advance;          // +0x06 [F]
        uint8_t  height;           // +0x07 [I] = cell height
        uint8_t  bytesW, rows;     // +0x08 / +0x09 bitmap (4 bpp: bytes per row) [F]
        uint8_t  padW, padH;       // +0x0A / +0x0B [F]
        uint32_t bitmap;           // +0x0C offset; compressed (0x1E14C0 -> 0x150190) [?]
    };
    static_assert(sizeof(FontGlyph) == 16);

    // Atlas: glyphs are decoded at run time into pages of 128x128 (16 colours) or 128x64 (256 colours), one cache per
    // font and outline mode (kGlyphCaches, 48 bytes each) [F 0x1E0160..0x1E14C0].
    struct AtlasCell
    {
        uint32_t unk_00;
        uint32_t page;             // +0x04 page + 0x10 [F]
        uint32_t glyph;            // +0x08 FontGlyph [F]
        uint32_t unk_0C;
        uint64_t uv[4];            // +0x10 GS UV of the four corners [F]
        uint32_t code;             // +0x30 [F]
        uint32_t unk_34;
        uint32_t advance;          // +0x38 [F]
        uint32_t unk_3C;
    };
    static_assert(sizeof(AtlasCell) == 64 && offsetof(AtlasCell, code) == 0x30);

    // String tables (E_TEXT.AFS [I], loaded by 0x1F04F0/0x1F0590, registered by 0x1F0670 in the list at 0x52B220).
    // A table: u32 count, u16 tableId, then StringEntry[count]; string id = tableId << 16 | id (0x1F00C0 -> record,
    // 0x1F0080 -> char*).
    struct StringEntry
    {
        uint16_t id;               // +0x00 [F]
        uint16_t alternate;        // +0x02 shorter text, used by layout texts when the first is too wide [F 0x1D6EF0]
        uint16_t bytes;            // +0x04 [I] with the NUL
        uint16_t chars;            // +0x06 [I]
        uint32_t text;             // +0x08 [F]
    };
    static_assert(sizeof(StringEntry) == 12);

    // ---- addresses -------------------------------------------------------------------------------------------------
    inline constexpr uint32_t kBankList = 0x003E9944u;       // LayoutBank* head, tail at +4 [F]
    inline constexpr uint32_t kBankPackageList = 0x003E993Cu; // packages of banks [F]
    inline constexpr uint32_t kSpriteList = 0x003E994Cu;     // LayoutSprite* head, tail at +4 [F]
    inline constexpr uint32_t kVertexPack = 0x003E996Cu;     // fn ptr: 0x1EB380 (mode 1, the one in use) / 0x1EB420 [F]
    inline constexpr uint32_t kYScale = 0x003E74B4u;         // f32 height / 448 (1.1429 on PAL) [F]
    inline constexpr uint32_t kZClamp = 0x0052B100u;         // s32 min, max; f32 a, b: Z = a + b / z [F code, writer ?]
    inline constexpr uint32_t kFontDescriptors = 0x003D1120u; // FontDescriptor[32] [F]
    inline constexpr uint32_t kFontSlots = 0x0052AE18u;      // FontSlot[32] [F]
    inline constexpr uint32_t kFontAliases = 0x0052B260u;    // FontAlias[8] [F]
    inline constexpr uint32_t kGlyphCaches = 0x003E9960u;    // per font and outline mode [F]
    inline constexpr uint32_t kStringTables = 0x0052B220u;   // registered string tables [F]

    namespace fn
    {
        inline constexpr uint32_t kSpriteNew = 0x001D7F90u;     // with per-frame submit
        inline constexpr uint32_t kSpriteNewNoSubmit = 0x001D7F80u;
        inline constexpr uint32_t kSpriteCtor = 0x001D83E0u;
        inline constexpr uint32_t kSpriteDraw = 0x001D8750u;    // GS state, textures resident, GIF tag, 0x1D88B0
        inline constexpr uint32_t kSpriteGeometry = 0x001D88B0u;
        inline constexpr uint32_t kSpriteSubmit = 0x001D9430u;  // animation step, transform (0x1EB5C0), list add
        inline constexpr uint32_t kSpriteListKey = 0x001D97E0u;
        inline constexpr uint32_t kSpriteSetKey = 0x001D7D80u;  // key index -> layout, timer reset
        inline constexpr uint32_t kSpriteAnchor = 0x001D7A20u;  // anchor position of a layout
        inline constexpr uint32_t kSpriteTransform = 0x001EB5C0u; // fast path 0x1EB9B0
        inline constexpr uint32_t kBankLoad = 0x001D5EE0u;      // (id, ctx); 0x1D5F80(id); callback 0x1D6150
        inline constexpr uint32_t kBankPackageLoad = 0x001D5D80u; // and 0x1D5E20; callback 0x1D6130 -> 0x1D5050
        inline constexpr uint32_t kBankRelocate = 0x001D5350u;
        inline constexpr uint32_t kBankBuild = 0x001D51F0u;
        inline constexpr uint32_t kTextCtor = 0x001DFAD0u;
        inline constexpr uint32_t kTextDraw = 0x001DEA50u;      // per page TEX0, then 0x1DEB60 glyph quads
        inline constexpr uint32_t kTextSubmit = 0x001E1BE0u;
        inline constexpr uint32_t kFontLoad = 0x001DD680u;
        inline constexpr uint32_t kStringRecord = 0x001F00C0u;
        inline constexpr uint32_t kStringText = 0x001F0080u;
    }
}
