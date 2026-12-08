// Windows build diagnostic: PES6_WIN_THROWSTATS=<seconds> prints the EE dispatcher's exception transfers
// (EeScheduler.cpp g_eeTransferThrows, the PS2X_BENCH counters, which are reported only on macOS) every n seconds.
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

extern uint64_t g_eeTransferThrows[8];
extern const char *const g_eeTransferThrowSites[8];

namespace
{
    struct ThrowStats
    {
        ThrowStats()
        {
            const char *e = std::getenv("PES6_WIN_THROWSTATS");
            if (!e || std::atoi(e) <= 0)
                return;
            const int secs = std::atoi(e);
            std::thread([secs] {
                uint64_t last = 0;
                for (;;)
                {
                    std::this_thread::sleep_for(std::chrono::seconds(secs));
                    uint64_t total = 0;
                    for (int i = 0; i < 8; ++i)
                        total += g_eeTransferThrows[i];
                    std::fprintf(stderr, "[win] EE transfers (throw): %llu in %d s (%.0f/s); exitCurrent %llu transferIfRequested %llu "
                                         "invokeCurrent %llu invokeCurrentSequence %llu blockCurrent %llu\n",
                                 (unsigned long long)(total - last), secs, double(total - last) / secs,
                                 (unsigned long long)g_eeTransferThrows[0], (unsigned long long)g_eeTransferThrows[1],
                                 (unsigned long long)g_eeTransferThrows[2], (unsigned long long)g_eeTransferThrows[3],
                                 (unsigned long long)g_eeTransferThrows[4]);
                    last = total;
                }
            }).detach();
        }
    } g_throwStats;
}

// PES6_WIN_PROFILE=<file>: a minimal sampling profiler. Every ~1 ms every other thread of the process is suspended and
// its RIP recorded; every 15 s the histogram (count, address relative to the image base, thread id) goes to <file>
// (overwritten). Symbolize with llvm-symbolizer --obj=pes6_headless.exe --adjust-vma=<ImageBase>.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>
#include <timeapi.h>
#include <map>
#include <mutex>
#include <vector>
#include <algorithm>
namespace
{
    struct Profiler
    {
        Profiler()
        {
            const char *f = std::getenv("PES6_WIN_PROFILE");
            if (!f || !*f)
                return;
            std::string *out = new std::string(f);
            std::thread([out] {
                timeBeginPeriod(1);
                const DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
                const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
                std::map<std::pair<uint64_t, DWORD>, uint64_t> hist;
                auto last = std::chrono::steady_clock::now();
                uint64_t samples = 0;
                for (;;)
                {
                    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
                    THREADENTRY32 te{};
                    te.dwSize = sizeof(te);
                    if (snap != INVALID_HANDLE_VALUE && Thread32First(snap, &te))
                        do
                        {
                            if (te.th32OwnerProcessID != pid || te.th32ThreadID == self)
                                continue;
                            HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, te.th32ThreadID);
                            if (!th)
                                continue;
                            if (SuspendThread(th) != DWORD(-1))
                            {
                                CONTEXT c{};
                                c.ContextFlags = CONTEXT_CONTROL;
                                if (GetThreadContext(th, &c))
                                {
                                    ++hist[{c.Rip - base, te.th32ThreadID}];
                                    ++samples;
                                }
                                ResumeThread(th);
                            }
                            CloseHandle(th);
                        } while (Thread32Next(snap, &te));
                    if (snap != INVALID_HANDLE_VALUE)
                        CloseHandle(snap);
                    Sleep(1);
                    if (std::chrono::steady_clock::now() - last > std::chrono::seconds(15))
                    {
                        last = std::chrono::steady_clock::now();
                        std::vector<std::pair<uint64_t, std::pair<uint64_t, DWORD>>> v;
                        for (auto &kv : hist)
                            v.push_back({kv.second, kv.first});
                        std::sort(v.begin(), v.end(), [](auto &a, auto &b) { return a.first > b.first; });
                        if (FILE *fp = std::fopen(out->c_str(), "w"))
                        {
                            std::fprintf(fp, "# samples %llu base %llx\n", (unsigned long long)samples, (unsigned long long)base);
                            for (size_t i = 0; i < v.size() && i < 4000; ++i)
                            {
                                // module of the address (and offset into it) for addresses outside the exe
                                char mod[MAX_PATH] = "exe";
                                uint64_t off = v[i].second.first;
                                HMODULE hm = nullptr;
                                const uintptr_t abs = uintptr_t(base + v[i].second.first);
                                if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                                       reinterpret_cast<LPCSTR>(abs), &hm) && hm &&
                                    hm != GetModuleHandleW(nullptr))
                                {
                                    char full[MAX_PATH];
                                    GetModuleFileNameA(hm, full, MAX_PATH);
                                    const char *slash = std::strrchr(full, '\\');
                                    std::snprintf(mod, sizeof(mod), "%s", slash ? slash + 1 : full);
                                    off = abs - uintptr_t(hm);
                                }
                                std::fprintf(fp, "%llu 0x%llx %lu %s 0x%llx\n", (unsigned long long)v[i].first,
                                             (unsigned long long)v[i].second.first, (unsigned long)v[i].second.second, mod,
                                             (unsigned long long)off);
                            }
                            std::fclose(fp);
                        }
                    }
                }
            }).detach();
        }
    } g_profiler;
}

// Windows timer resolution: Sleep and timed waits round up to the 15.6 ms system tick unless a process asks for 1 ms.
// On by default (as games do); PES6_WIN_TIMER=0 leaves the system default.
namespace
{
    struct TimerResolution
    {
        TimerResolution()
        {
            const char *e = std::getenv("PES6_WIN_TIMER");
            if (e && std::strcmp(e, "0") == 0)
                return;
            timeBeginPeriod(1);
        }
    } g_timerResolution;
}
