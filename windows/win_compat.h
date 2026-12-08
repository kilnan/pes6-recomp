// Windows build: force-included (-include) into every C++ file of the runtime and the harness.
// Small POSIX shims so the Mac/Linux sources compile unchanged where a one-line stand-in is enough.
#pragma once
#if defined(_WIN32) && defined(__cplusplus)
#include <cstdlib>
#include <cstring>
#ifndef PES6_WIN_COMPAT_SETENV
#define PES6_WIN_COMPAT_SETENV
// setenv/unsetenv: the CRT environment (what getenv reads)
static inline int setenv(const char *name, const char *value, int overwrite)
{
    if (!overwrite && std::getenv(name) != nullptr)
        return 0;
    return _putenv_s(name, value ? value : "");
}
static inline int unsetenv(const char *name) { return _putenv_s(name, ""); }
#endif
// POSIX mkdir(path, mode): the CRT's has no mode
#include <direct.h>
static inline int mkdir(const char *path, int) { return _mkdir(path); }
#endif
