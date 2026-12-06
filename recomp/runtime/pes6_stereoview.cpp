// PES6_STEREOVIEW=1 (stereoview/README.md, docs/GAME_CAMERA.md §10): the presented picture (side by side with
// PES6_STEREO=sbs) streamed to the StereoView iPhone app in a phone VR viewer, over USB (usbmuxd); the head pose comes
// back and turns the first-person look (pes6_camera.cpp, headLook). Off by default: nothing is opened or registered.
#include "../../stereoview/mac/sv_sender.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

void gsHwSetFrameSink(void (*fn)(void *cvpixelbuffer, int flags, void *user), void *user, int w, int h); // gs_fast_metal.mm

namespace
{
    sv_ctx *g_sv = nullptr;
    std::mutex g_poseMutex;
    sv_pose g_usedPose{{0, 0, 0, 1}, 0}; // the head pose of the newest camera pose (sent with the next picture)
    // flags bit 0: the picture is side by side (two eye views); else flat (menus, 2D frames, movies, the GS picture,
    // the window loop's picture), sent as SV_LAYOUT_MONO so the phone shows it as a flat screen. Flat after 3 flat
    // pictures in a row (a single GS fallback picture in the match does not cost two keyframes), side by side at once.
    int g_flatRun = 0;
    void onFrame(void *pb, int flags, void *)
    {
        sv_pose p;
        {
            std::lock_guard<std::mutex> lk(g_poseMutex);
            p = g_usedPose;
        }
        g_flatRun = (flags & 1) ? 0 : g_flatRun + 1;
        if (g_flatRun == 0)
            sv_set_layout(g_sv, SV_LAYOUT_SBS);
        else if (g_flatRun >= 3)
            sv_set_layout(g_sv, SV_LAYOUT_MONO);
        sv_send_frame_pixbuf(g_sv, pb, &p);
    }
}

namespace pes6
{
    bool stereoviewOn() { return g_sv != nullptr; }

    void installStereoview()
    {
        const char *e = std::getenv("PES6_STEREOVIEW");
        if (!e || !*e || !std::strcmp(e, "0") || g_sv)
            return;
        sv_config c{};
        c.host = std::getenv("PES6_STEREOVIEW_HOST"); // (tests: 127.0.0.1 with stereoview/mac sv_test recv; default USB only)
        c.layout = SV_LAYOUT_SBS;
        c.fps = 60;
        c.verbose = 1;
        int w = 1920, h = 1080;
        if (const char *s = std::getenv("PES6_STEREOVIEW_SIZE"))
            if (std::sscanf(s, "%dx%d", &w, &h) != 2 || w < 64 || h < 64 || w > 4096 || h > 4096)
                w = 1920, h = 1080;
        g_sv = sv_open(&c);
        gsHwSetFrameSink(onFrame, nullptr, w & ~1, h & ~1);
        const char *st = std::getenv("PES6_STEREO");
        std::fprintf(stderr, "[pes6] PES6_STEREOVIEW: streaming %dx%d to the StereoView app (USB%s%s)%s\n", w, h, c.host ? ", then " : "",
                     c.host ? c.host : "", st && !std::strcmp(st, "sbs") ? "" : "; PES6_STEREO is not sbs: the picture is sent flat");
    }

    // The head's yaw (positive = left) and pitch (positive = up), radians, relative to the viewer's recentred forward;
    // false without a phone pose. Remembers the pose for the next picture (kept per frame for a later timewarp).
    bool stereoviewHeadLook(float *yaw, float *pitch)
    {
        sv_pose p;
        if (!g_sv || !sv_get_head_pose(g_sv, &p))
            return false;
        sv_pose_yaw_pitch(&p, yaw, pitch);
        std::lock_guard<std::mutex> lk(g_poseMutex);
        g_usedPose = p;
        return std::isfinite(*yaw) && std::isfinite(*pitch);
    }
}
