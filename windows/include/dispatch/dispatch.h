// Windows build: the two libdispatch calls the runtime uses (dispatch_apply_f on a global queue), on std::thread.
// The runtime includes <dispatch/dispatch.h> unconditionally in gs_hw_renderer.cpp; work/win/include is on the
// include path only in the Windows build.
#pragma once
#include <cstddef>
#include <thread>
#include <vector>
#include <atomic>

typedef void *dispatch_queue_t;
#ifndef QOS_CLASS_USER_INTERACTIVE
#define QOS_CLASS_USER_INTERACTIVE 0x21
#endif
static inline dispatch_queue_t dispatch_get_global_queue(long, unsigned long) { return nullptr; }

// runs work(context, i) for i in [0, iterations), in parallel, returns when all are done
static inline void dispatch_apply_f(size_t iterations, dispatch_queue_t, void *context, void (*work)(void *, size_t))
{
    if (iterations == 0)
        return;
    unsigned hw = std::thread::hardware_concurrency();
    size_t workers = hw ? hw : 4;
    if (workers > iterations)
        workers = iterations;
    std::atomic<size_t> next{0};
    auto loop = [&]() {
        for (size_t i; (i = next.fetch_add(1)) < iterations;)
            work(context, i);
    };
    std::vector<std::thread> pool;
    for (size_t t = 1; t < workers; ++t)
        pool.emplace_back(loop);
    loop();
    for (auto &th : pool)
        th.join();
}
