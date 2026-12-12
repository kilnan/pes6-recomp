// Game-specific function overrides for SLES-54203 (addresses are for this exact ELF only): the order in which the
// modules install them. Each module is described in pes6_overrides.h.
#include "pes6_images.h"
#include "pes6_overrides.h"

namespace pes6::rewrite
{
    void installRewrites(PS2Runtime &runtime); // recomp/game/rewrite.cpp (phase 4, docs/REWRITE.md)
}

namespace pes6
{
    void installOverrides(PS2Runtime &runtime)
    {
        rewrite::installRewrites(runtime); // recomp/game: PES6_REWRITE / _VERIFY, first so every other wrapper sits on top
        installPlatformHle(runtime);   // pes6_hle.cpp: kernel scan, dev9, movie loop
        installFrameInterval(runtime); // pes6_pacing.cpp: 0x14AAA0
        installSpinSkip(runtime);      // pes6_pacing.cpp: 0x14AAA0 (PES6_SPIN_SKIP), on top of the frame interval
        installWideCulling(runtime);   // pes6_camera.cpp: 0x142B80, 0x143040, 0x1420F0, 0x142090
        installWideSource(runtime);    // pes6_camera.cpp: 0x12A110 (PES6_WIDE: projection widened at the source)
        installMatchCamera(runtime);   // pes6_camera.cpp: 0x1A3940, 0x200080 (PES6_CAM=superwide)
        installGameProbe(runtime);     // pes6_gameprobe.cpp: wraps 0x12A110, clip readers, 0x1EC140, 2D submitters
        installHud(runtime);           // pes6_hud.cpp: 0x1ECAA0, the other 2D draw functions, 0x1F5040 (PES6_HUD)
        installMenus(runtime);         // pes6_menus.cpp: the 2D draw functions, 0x1F5040 (PES6_MENUS)
        installMovies(runtime);        // pes6_movies.cpp: 0x135C40 (PES6_MOVIES=mac)
        installSceneEvents(runtime);   // pes6_scene.cpp: 0x17A3C0
        installSdkBindings(runtime);   // pes6_hle.cpp: SDK bindings, sceCdSearchFile, libmtap
    }
}
