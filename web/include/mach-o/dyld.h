// Web build (Emscripten): no executable path; callers fall back to the current directory.
#pragma once
#include <cstdint>
static inline int _NSGetExecutablePath(char *, uint32_t *) { return -1; }
