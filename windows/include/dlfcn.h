// Windows build: minimal dlopen/dlsym/dlerror/dlclose on LoadLibrary/GetProcAddress (PS2X_VU1_AOT module loader
// in ps2_vu1_fast.cpp). work/win/include is on the include path only in the Windows build.
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdio>

#define RTLD_LAZY 1
#define RTLD_NOW 2
#define RTLD_LOCAL 0
#define RTLD_GLOBAL 0x100

static inline char *pes6_dl_last_error()
{
    static thread_local char buf[64];
    return buf;
}
static inline void *dlopen(const char *path, int)
{
    HMODULE h = LoadLibraryA(path);
    if (!h)
        std::snprintf(pes6_dl_last_error(), 64, "LoadLibrary failed, error %lu", GetLastError());
    return reinterpret_cast<void *>(h);
}
static inline void *dlsym(void *h, const char *name)
{
    return reinterpret_cast<void *>(GetProcAddress(reinterpret_cast<HMODULE>(h), name));
}
static inline int dlclose(void *h) { return FreeLibrary(reinterpret_cast<HMODULE>(h)) ? 0 : -1; }
static inline const char *dlerror() { return pes6_dl_last_error(); }
