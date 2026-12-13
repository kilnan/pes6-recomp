// winrec: records the client area of a process's main window to an H.264 MP4 with Media Foundation (no ffmpeg).
// usage: winrec <exe name> <seconds> <fps> <out.mp4> [wait seconds for window]
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <mmsystem.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>
#include <chrono>
#include <thread>

static DWORD findPid(const char *exe)
{
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32 pe{sizeof(pe)};
    DWORD pid = 0;
    if (Process32First(s, &pe))
        do
            if (_stricmp(pe.szExeFile, exe) == 0)
                pid = pe.th32ProcessID;
        while (!pid && Process32Next(s, &pe));
    CloseHandle(s);
    return pid;
}
struct Find { DWORD pid; HWND hwnd; LONG area; };
static BOOL CALLBACK enumProc(HWND h, LPARAM lp)
{
    auto *f = reinterpret_cast<Find *>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != f->pid || !IsWindowVisible(h))
        return TRUE;
    RECT r;
    GetClientRect(h, &r);
    const LONG a = (r.right - r.left) * (r.bottom - r.top);
    if (a > f->area) { f->area = a; f->hwnd = h; }
    return TRUE;
}

int main(int argc, char **argv)
{
    if (argc < 5) { std::fprintf(stderr, "usage: winrec <exe> <secs> <fps> <out.mp4> [wait]\n"); return 1; }
    const char *exe = argv[1];
    const double secs = std::atof(argv[2]);
    const UINT fps = (UINT)std::atoi(argv[3]);
    const int waitS = argc > 5 ? std::atoi(argv[5]) : 120;
    SetProcessDPIAware();
    timeBeginPeriod(1);

    HWND hwnd = nullptr;
    for (int i = 0; i < waitS * 10 && !hwnd; ++i)
    {
        if (DWORD pid = findPid(exe))
        {
            Find f{pid, nullptr, 0};
            EnumWindows(enumProc, (LPARAM)&f);
            if (f.area > 10000) hwnd = f.hwnd;
        }
        if (!hwnd) Sleep(100);
    }
    if (!hwnd) { std::fprintf(stderr, "window not found\n"); return 2; }
    // optional: WINREC_SIZE=WxH resizes the window's client area first
    if (const char *sz = std::getenv("WINREC_SIZE"))
    {
        int w = 0, h = 0;
        if (std::sscanf(sz, "%dx%d", &w, &h) == 2)
        {
            RECT r{0, 0, w, h};
            AdjustWindowRectEx(&r, (DWORD)GetWindowLongPtr(hwnd, GWL_STYLE), FALSE, (DWORD)GetWindowLongPtr(hwnd, GWL_EXSTYLE));
            ShowWindow(hwnd, SW_RESTORE);
            SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, r.right - r.left, r.bottom - r.top, SWP_SHOWWINDOW);
            Sleep(1500);
        }
    }
    static const bool usePrint = std::getenv("WINREC_PRINT") != nullptr;
    const char *dumpDir = std::getenv("WINREC_DUMP");
    RECT cr;
    GetClientRect(hwnd, &cr);
    UINT W = (UINT)(cr.right - cr.left) & ~1u, H = (UINT)(cr.bottom - cr.top) & ~1u;
    std::fprintf(stderr, "recording %ux%u at %u fps for %.0f s\n", W, H, fps, secs);

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);
    std::wstring out(argv[4], argv[4] + std::strlen(argv[4]));
    IMFSinkWriter *wr = nullptr;
    IMFAttributes *attr = nullptr;
    MFCreateAttributes(&attr, 2);
    attr->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    attr->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
    if (FAILED(MFCreateSinkWriterFromURL(out.c_str(), nullptr, attr, &wr))) { std::fprintf(stderr, "sink writer failed\n"); return 3; }
    IMFMediaType *mo = nullptr, *mi = nullptr;
    MFCreateMediaType(&mo);
    mo->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    mo->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    mo->SetUINT32(MF_MT_AVG_BITRATE, 12000000);
    mo->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(mo, MF_MT_FRAME_SIZE, W, H);
    MFSetAttributeRatio(mo, MF_MT_FRAME_RATE, fps, 1);
    MFSetAttributeRatio(mo, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    DWORD stream = 0;
    if (FAILED(wr->AddStream(mo, &stream))) { std::fprintf(stderr, "AddStream failed\n"); return 3; }
    MFCreateMediaType(&mi);
    mi->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    mi->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    mi->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    mi->SetUINT32(MF_MT_DEFAULT_STRIDE, W * 4); // top-down
    MFSetAttributeSize(mi, MF_MT_FRAME_SIZE, W, H);
    MFSetAttributeRatio(mi, MF_MT_FRAME_RATE, fps, 1);
    MFSetAttributeRatio(mi, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    HRESULT hr = wr->SetInputMediaType(stream, mi, nullptr);
    if (FAILED(hr)) { std::fprintf(stderr, "SetInputMediaType failed 0x%lx\n", hr); return 3; }
    wr->BeginWriting();

    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = (LONG)W;
    bi.bmiHeader.biHeight = -(LONG)H;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void *bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    SelectObject(mem, bmp);

    const LONGLONG dur = 10000000LL / fps;
    const UINT frames = (UINT)(secs * fps);
    const auto t0 = std::chrono::steady_clock::now();
    UINT late = 0;
    double capMs = 0.0, wrMs = 0.0;
    for (UINT i = 0; i < frames; ++i)
    {
        const auto due = t0 + std::chrono::microseconds((long long)i * 1000000 / fps);
        if (std::chrono::steady_clock::now() > due + std::chrono::milliseconds(20)) ++late;
        std::this_thread::sleep_until(due);
        POINT p{0, 0};
        ClientToScreen(hwnd, &p);
        const auto c0 = std::chrono::steady_clock::now();
        if (usePrint)
            PrintWindow(hwnd, mem, PW_CLIENTONLY | 2 /*PW_RENDERFULLCONTENT*/);
        else
            BitBlt(mem, 0, 0, (int)W, (int)H, screen, p.x, p.y, SRCCOPY);
        GdiFlush();
        capMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - c0).count();
        if (dumpDir && (i % (fps * 5)) == 0)
        {
            char path[512];
            std::snprintf(path, sizeof(path), "%s/f%05u.bmp", dumpDir, i);
            if (FILE *f = std::fopen(path, "wb"))
            {
                BITMAPFILEHEADER fh{};
                BITMAPINFOHEADER ih = bi.bmiHeader;
                fh.bfType = 0x4D42;
                fh.bfOffBits = sizeof(fh) + sizeof(ih);
                fh.bfSize = fh.bfOffBits + W * H * 4;
                std::fwrite(&fh, sizeof(fh), 1, f);
                std::fwrite(&ih, sizeof(ih), 1, f);
                std::fwrite(bits, 1, (size_t)W * H * 4, f);
                std::fclose(f);
            }
        }
        IMFMediaBuffer *buf = nullptr;
        MFCreateMemoryBuffer(W * H * 4, &buf);
        BYTE *d = nullptr;
        buf->Lock(&d, nullptr, nullptr);
        std::memcpy(d, bits, (size_t)W * H * 4);
        buf->Unlock();
        buf->SetCurrentLength(W * H * 4);
        IMFSample *s = nullptr;
        MFCreateSample(&s);
        s->AddBuffer(buf);
        s->SetSampleTime((LONGLONG)i * dur);
        s->SetSampleDuration(dur);
        const auto w0 = std::chrono::steady_clock::now();
        const HRESULT whr = wr->WriteSample(stream, s);
        wrMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - w0).count();
        if (FAILED(whr)) { std::fprintf(stderr, "WriteSample failed at %u\n", i); break; }
        s->Release();
        buf->Release();
    }
    wr->Finalize();
    wr->Release();
    std::fprintf(stderr, "done: %u frames, %u late, capture %.2f ms/frame, write %.2f ms/frame\n", frames, late, capMs / frames, wrMs / frames);
    MFShutdown();
    return 0;
}
