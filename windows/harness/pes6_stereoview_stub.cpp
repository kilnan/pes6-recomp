// Windows build: StereoView (iPhone viewer over usbmuxd, VideoToolbox) is not built; these stand in for
// recomp/runtime/pes6_stereoview.cpp. PES6_STEREOVIEW is ignored.
#include <cstdio>
#include <cstdlib>

namespace pes6
{
    bool stereoviewOn() { return false; }
    void installStereoview()
    {
        if (const char *e = std::getenv("PES6_STEREOVIEW"); e && *e && *e != '0')
            std::fprintf(stderr, "[stereoview] not available in the Windows build: ignored\n");
    }
    bool stereoviewHeadLook(float *, float *) { return false; }
}
