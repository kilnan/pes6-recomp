// rawenc: encodes a PES6_REC raw file (win_recorder.cpp) to an H.264 MP4 at a constant frame rate with Media Foundation.
// usage: rawenc <in.raw> <out.mp4> [fps=50] [kbps=8000]
// Each output frame shows the newest recorded picture at or before its time.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <codecapi.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

int main(int argc, char **argv)
{
    if (argc < 3) { std::fprintf(stderr, "usage: rawenc <in.raw> <out.mp4> [fps] [kbps]\n"); return 1; }
    const UINT fps = argc > 3 ? (UINT)std::atoi(argv[3]) : 50u;
    const UINT kbps = argc > 4 ? (UINT)std::atoi(argv[4]) : 8000u;
    FILE *f = std::fopen(argv[1], "rb");
    if (!f) { std::fprintf(stderr, "cannot open %s\n", argv[1]); return 2; }
    uint32_t hdr[4];
    if (std::fread(hdr, sizeof(hdr), 1, f) != 1) { std::fprintf(stderr, "empty file\n"); return 2; }
    const uint32_t W = hdr[2] & ~1u, H = hdr[3] & ~1u, SW = hdr[2], SH = hdr[3];
    std::vector<uint8_t> rgb((size_t)SW * SH * 3u), nv((size_t)W * H * 3u / 2u);
    auto readBody = [&]() { return std::fread(rgb.data(), 1, rgb.size(), f) == rgb.size(); };
    auto toNv12 = [&]() {
        uint8_t *Y = nv.data(), *UV = nv.data() + (size_t)W * H;
        for (uint32_t y = 0; y < H; ++y)
        {
            const uint8_t *p = rgb.data() + (size_t)y * SW * 3u;
            for (uint32_t x = 0; x < W; ++x, p += 3)
                Y[(size_t)y * W + x] = (uint8_t)((47 * p[0] + 157 * p[1] + 16 * p[2] + 128) / 256 + 16);
        }
        for (uint32_t y = 0; y < H; y += 2)
            for (uint32_t x = 0; x < W; x += 2)
            {
                int R = 0, G = 0, B = 0;
                for (int k = 0; k < 4; ++k)
                {
                    const uint8_t *p = rgb.data() + ((size_t)(y + (k >> 1)) * SW + x + (k & 1)) * 3u;
                    R += p[0]; G += p[1]; B += p[2];
                }
                R /= 4; G /= 4; B /= 4;
                const int u = (-26 * R - 87 * G + 112 * B + 128) / 256 + 128;
                const int v = (112 * R - 102 * G - 10 * B + 128) / 256 + 128;
                UV[(size_t)(y / 2) * W + x] = (uint8_t)(u < 0 ? 0 : u > 255 ? 255 : u);
                UV[(size_t)(y / 2) * W + x + 1] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
            }
    };

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);
    const std::string o(argv[2]);
    const std::wstring wout(o.begin(), o.end());
    IMFSinkWriter *wr = nullptr;
    IMFMediaType *mo = nullptr, *mi = nullptr;
    DWORD stream = 0;
    HRESULT hr = MFCreateSinkWriterFromURL(wout.c_str(), nullptr, nullptr, &wr);
    if (SUCCEEDED(hr))
    {
        MFCreateMediaType(&mo);
        mo->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        mo->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        mo->SetUINT32(MF_MT_AVG_BITRATE, kbps * 1000u);
        mo->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
        mo->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(mo, MF_MT_FRAME_SIZE, W, H);
        MFSetAttributeRatio(mo, MF_MT_FRAME_RATE, fps, 1);
        MFSetAttributeRatio(mo, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        hr = wr->AddStream(mo, &stream);
    }
    if (SUCCEEDED(hr))
    {
        MFCreateMediaType(&mi);
        mi->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        mi->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        mi->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        mi->SetUINT32(MF_MT_DEFAULT_STRIDE, W);
        MFSetAttributeSize(mi, MF_MT_FRAME_SIZE, W, H);
        MFSetAttributeRatio(mi, MF_MT_FRAME_RATE, fps, 1);
        MFSetAttributeRatio(mi, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        hr = wr->SetInputMediaType(stream, mi, nullptr);
    }
    if (SUCCEEDED(hr))
        hr = wr->BeginWriting();
    if (FAILED(hr)) { std::fprintf(stderr, "encoder setup failed 0x%lx\n", (unsigned long)hr); return 3; }

    // current picture + the next one's header
    if (!readBody()) return 2;
    toNv12();
    uint64_t nextUs = ~0ull;
    bool more = std::fread(hdr, sizeof(hdr), 1, f) == 1;
    if (more) nextUs = (uint64_t)hdr[0] | ((uint64_t)hdr[1] << 32);
    const LONGLONG dur = 10000000LL / fps;
    uint64_t pics = 1, outFrames = 0;
    for (uint64_t i = 0;; ++i)
    {
        const uint64_t tUs = i * 1000000ull / fps;
        bool changed = false;
        while (more && nextUs <= tUs)
        {
            if (!readBody()) { more = false; break; }
            changed = true;
            ++pics;
            more = std::fread(hdr, sizeof(hdr), 1, f) == 1;
            if (more) nextUs = (uint64_t)hdr[0] | ((uint64_t)hdr[1] << 32);
        }
        if (!more && !changed && i > 0 && tUs > nextUs + 100000ull)
            break;
        if (!more && nextUs == ~0ull && !changed && i > 0)
            break;
        if (changed) toNv12();
        IMFMediaBuffer *buf = nullptr;
        MFCreateMemoryBuffer((DWORD)nv.size(), &buf);
        BYTE *d = nullptr;
        buf->Lock(&d, nullptr, nullptr);
        std::memcpy(d, nv.data(), nv.size());
        buf->Unlock();
        buf->SetCurrentLength((DWORD)nv.size());
        IMFSample *s = nullptr;
        MFCreateSample(&s);
        s->AddBuffer(buf);
        s->SetSampleTime((LONGLONG)i * dur);
        s->SetSampleDuration(dur);
        hr = wr->WriteSample(stream, s);
        s->Release();
        buf->Release();
        if (FAILED(hr)) { std::fprintf(stderr, "write failed 0x%lx\n", (unsigned long)hr); break; }
        ++outFrames;
        if (!more) break; // last picture written once more at most
    }
    wr->Finalize();
    wr->Release();
    std::fclose(f);
    std::fprintf(stderr, "encoded %ux%u: %llu pictures -> %llu frames at %u fps (%.1f s)\n", W, H,
                 (unsigned long long)pics, (unsigned long long)outFrames, fps, (double)outFrames / fps);
    MFShutdown();
    return 0;
}
