// Web build (Emscripten): the libdispatch calls the runtime uses, run serially on the calling thread.
// The runtime includes <dispatch/dispatch.h> unconditionally in gs_hw_renderer.cpp; web/include is on the include
// path only in the web build. Serial on purpose: creating pthreads per call is expensive in WebAssembly.
#pragma once
#include <cstddef>

typedef void *dispatch_queue_t;
#ifndef QOS_CLASS_USER_INTERACTIVE
#define QOS_CLASS_USER_INTERACTIVE 0x21
#endif
#ifndef QOS_CLASS_UTILITY
#define QOS_CLASS_UTILITY 0x11
#endif
static inline dispatch_queue_t dispatch_get_global_queue(long, unsigned long) { return nullptr; }

static inline void dispatch_apply_f(size_t iterations, dispatch_queue_t, void *context, void (*work)(void *, size_t))
{
    for (size_t i = 0; i < iterations; ++i)
        work(context, i);
}
