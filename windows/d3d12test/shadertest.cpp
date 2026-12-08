// Compiles the D3D12 GS shaders and initializes the device outside the game (defines as GSHwRenderer::ShaderDefines).
#include "../harness/gs_d3d12_device.cpp"
#include "runtime/gs/gs_fill_rule.h"
int main()
{
    std::string s;
    auto def = [&](const char *n, uint32_t v) { s += std::string("#define ") + n + " " + std::to_string(v) + "u\n"; };
    using namespace GSHw;
    def("GSW_FRAME", GSW_FRAME); def("GSW_FBMSK", GSW_FBMSK); def("GSW_ZBUF", GSW_ZBUF); def("GSW_SCISSORX", GSW_SCISSORX);
    def("GSW_SCISSORY", GSW_SCISSORY); def("GSW_TEST", GSW_TEST); def("GSW_ALPHA", GSW_ALPHA); def("GSW_FLAGS", GSW_FLAGS);
    def("GSW_FOGCOL", GSW_FOGCOL); def("GSW_TEX0A", GSW_TEX0A); def("GSW_TEX0B", GSW_TEX0B); def("GSW_TEXWH", GSW_TEXWH);
    def("GSW_CLAMP0", GSW_CLAMP0); def("GSW_CLAMP1", GSW_CLAMP1); def("GSW_TEXA", GSW_TEXA); def("GSW_CLUT", GSW_CLUT);
    def("GSW_COUNT", GSW_COUNT); def("GSK_TRIANGLE", GSK_TRIANGLE); def("GSK_SPRITE", GSK_SPRITE); def("GSK_FLAT", GSK_FLAT);
    def("GSK_UPLOAD", GSK_UPLOAD); def("GSF_IIP", GSF_IIP); def("GSF_TME", GSF_TME); def("GSF_FGE", GSF_FGE); def("GSF_ABE", GSF_ABE);
    def("GSF_FST", GSF_FST); def("GSF_PABE", GSF_PABE); def("GSF_FBA", GSF_FBA); def("GSF_LINEAR", GSF_LINEAR); def("GSF_HITEX", GSF_HITEX);
    if (std::getenv("TOPLEFT")) s += "#define GS_FILL_TOPLEFT 1\n";
    s += kGsFillRuleShader;
    s += "INLINE uint GS_SWZ_OFF(RES_DECL uint psm)\n{\n    if (psm == 0u) return 64u;\n    return 0u;\n}\n";
    const uint32_t size = 4u << 20;
    uint8_t *vram = (uint8_t *)VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    std::vector<uint32_t> swz(1 << 16, 0);
    D3D12Device d;
    const bool ok = d.Initialize(vram, size, swz.data(), (uint32_t)swz.size(), s);
    std::printf("Initialize: %d %s\n", ok, d.Name());
    return ok ? 0 : 1;
}
