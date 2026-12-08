
```diff
diff --git a/recomp/runtime/pes6_iopmods.cpp b/recomp/runtime/pes6_iopmods.cpp
index e4525a2..548a548 100644
--- a/recomp/runtime/pes6_iopmods.cpp
+++ b/recomp/runtime/pes6_iopmods.cpp
@@ -18,6 +18,8 @@
 #include "ps2x/iop/iop_aot.h"
 
+#ifndef _WIN32
 #include <dlfcn.h>
 #include <mach-o/dyld.h>
+#endif
 #include <cstdio>
 #include <cstdlib>
@@ -124,4 +126,8 @@ namespace pes6
         if (!e || !*e || std::strcmp(e, "0") == 0)
             return;
+#ifdef _WIN32 // Windows build: no iop_aot module loader yet
+        std::fprintf(stderr, "[iop-aot] PES6_IOP_AUDIO_AOT not supported in the Windows build: IOP interpreted\n");
+        return;
+#else
         std::string path = e;
         if (path == "1")
@@ -170,4 +176,5 @@ namespace pes6
         g_aotOn = true;
         std::atexit(dumpIopAot); // PS2X_EXIT_AT_VB leaves with exit()
+#endif
     }
 
diff --git a/recomp/runtime/pes6_camera.cpp b/recomp/runtime/pes6_camera.cpp
index 7559471..2da4a4c 100644
--- a/recomp/runtime/pes6_camera.cpp
+++ b/recomp/runtime/pes6_camera.cpp
@@ -19,5 +19,7 @@
 #include <cstdlib>
 #include <cstring>
+#ifdef __APPLE__
 #include <CoreGraphics/CoreGraphics.h>
+#endif
 #include <iostream>
 #include <string>
@@ -59,8 +61,10 @@ namespace
                 if (std::strcmp(a, "auto") == 0)
                 {
+#ifdef __APPLE__ // elsewhere "auto" stays 16:9
                     const CGDirectDisplayID d = CGMainDisplayID();
                     const size_t w = CGDisplayPixelsWide(d), h = CGDisplayPixelsHigh(d);
                     if (w && h)
                         v = double(w) / double(h);
+#endif
                 }
                 else if (std::sscanf(a, "%lf:%lf", &x, &y) == 2 && x > 0.0 && y > 0.0)
diff --git a/ext/PS2Recomp/ps2xRuntime/src/lib/gs/hw/gs_hw_renderer.cpp b/ext/PS2Recomp/ps2xRuntime/src/lib/gs/hw/gs_hw_renderer.cpp
index c1f6824..13dd3b8 100644
--- a/ext/PS2Recomp/ps2xRuntime/src/lib/gs/hw/gs_hw_renderer.cpp
+++ b/ext/PS2Recomp/ps2xRuntime/src/lib/gs/hw/gs_hw_renderer.cpp
@@ -243,5 +243,9 @@ void GSHwRenderer::Initialize(uint8_t *vram, uint32_t vramSize)
     if (vram && std::getenv("PS2X_GS_VERIFY") && !m_shadow && !m_isShadow)
     {
+#ifdef _WIN32 // never freed; Windows has no aligned_alloc
+        m_shadowVram = static_cast<uint8_t *>(_aligned_malloc(vramSize, 65536));
+#else
         m_shadowVram = static_cast<uint8_t *>(std::aligned_alloc(65536, vramSize));
+#endif
         std::memcpy(m_shadowVram, vram, vramSize);
         if (std::strcmp(std::getenv("PS2X_GS_VERIFY"), "gpu") == 0)
```
