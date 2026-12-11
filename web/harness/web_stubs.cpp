// Web build (Emscripten): the fast GS renderer exists only for Metal (gs_fast_metal.mm) and D3D12
// (windows/harness/gs_fast_d3d12.cpp). Phase 0 of the web port runs the software GS, so it is never wanted.
bool gsFastRendererWanted() { return false; }
