// Windows build: functions defined only in the macOS files of the runtime (gs_fast_metal.mm, the Metal presenter
// and AVFoundation movies; ps2_neural.mm, Core ML upscaling; the flight recorder). Each answers "not there":
// the software GS renderer presents through raylib, movies are skipped (PES6_SKIP_INTRO), no stereo, no upscaler.
#include <cstdint>

// gsFastRendererWanted: gs_fast_d3d12.cpp
bool gsHwFrameSink(void (**fn)(void *, int, void *), void **user, int *w, int *h)
{
    if (fn) *fn = nullptr;
    if (user) *user = nullptr;
    if (w) *w = 0;
    if (h) *h = 0;
    return false;
}
void gsHwFrameSinkPixels(const uint8_t *, uint32_t, uint32_t) {}
bool gsHwLastFrame2D() { return false; }
uint32_t gsHwMenuOptions() { return 0u; }
void gsHwMenuTexName(uint16_t, const char *) {}
bool gsHwMoviePlay(const char *, double, double) { return false; }
bool gsHwMoviePlaying() { return false; }
uint64_t gsHwMovieShown() { return 0u; }
void gsHwMovieStop() {}
void gsHwMovieSync(double &lateAvgMs, double &lateMaxMs, uint64_t &lateOver40, uint64_t &early)
{
    lateAvgMs = lateMaxMs = 0.0;
    lateOver40 = early = 0u;
}
void gsHwSetStereo(float, float, float, float, float) {}
void gsHwSetWideSource(float) {}
int gsHwStereoMode() { return 0; }

const char *ps2NeuralName(int) { return ""; }
bool ps2NeuralReady(int) { return false; }
bool ps2NeuralStart(int) { return false; }
uint64_t ps2NeuralTakeDropped(int) { return 0u; }

extern "C" void ps2xFlightRecRequest() {}
