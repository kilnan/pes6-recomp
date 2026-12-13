// retrans: re-encodes an MP4's video at a lower bitrate with Media Foundation. usage: retrans <in.mp4> <out.mp4> <kbps>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <codecapi.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static std::wstring wide(const char *s) { std::string t(s); return std::wstring(t.begin(), t.end()); }

int main(int argc, char **argv)
{
    if (argc < 4) return 1;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);
    IMFSourceReader *rd = nullptr;
    if (FAILED(MFCreateSourceReaderFromURL(wide(argv[1]).c_str(), nullptr, &rd))) { std::fprintf(stderr, "open failed\n"); return 2; }
    const DWORD VS = (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM;
    IMFMediaType *nv = nullptr;
    MFCreateMediaType(&nv);
    nv->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    nv->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    HRESULT hr = rd->SetCurrentMediaType(VS, nullptr, nv);
    if (FAILED(hr)) { std::fprintf(stderr, "decoder setup failed 0x%lx\n", (unsigned long)hr); return 2; }
    IMFMediaType *cur = nullptr;
    rd->GetCurrentMediaType(VS, &cur);
    UINT32 W = 0, H = 0, fn = 0, fd = 0;
    MFGetAttributeSize(cur, MF_MT_FRAME_SIZE, &W, &H);
    MFGetAttributeRatio(cur, MF_MT_FRAME_RATE, &fn, &fd);
    IMFSinkWriter *wr = nullptr;
    MFCreateSinkWriterFromURL(wide(argv[2]).c_str(), nullptr, nullptr, &wr);
    IMFMediaType *mo = nullptr;
    MFCreateMediaType(&mo);
    mo->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    mo->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    mo->SetUINT32(MF_MT_AVG_BITRATE, (UINT32)std::atoi(argv[3]) * 1000u);
    mo->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
    mo->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(mo, MF_MT_FRAME_SIZE, W, H);
    MFSetAttributeRatio(mo, MF_MT_FRAME_RATE, fn, fd);
    MFSetAttributeRatio(mo, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    DWORD st = 0;
    hr = wr->AddStream(mo, &st);
    if (SUCCEEDED(hr)) hr = wr->SetInputMediaType(st, cur, nullptr);
    if (SUCCEEDED(hr)) hr = wr->BeginWriting();
    if (FAILED(hr)) { std::fprintf(stderr, "encoder setup failed 0x%lx\n", (unsigned long)hr); return 3; }
    unsigned n = 0;
    for (;;)
    {
        DWORD idx = 0, flags = 0;
        LONGLONG ts = 0;
        IMFSample *s = nullptr;
        if (FAILED(rd->ReadSample(VS, 0, &idx, &flags, &ts, &s))) break;
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) { if (s) s->Release(); break; }
        if (!s) continue;
        wr->WriteSample(st, s);
        s->Release();
        ++n;
    }
    wr->Finalize();
    std::fprintf(stderr, "%u frames %ux%u at %u/%u fps\n", n, W, H, fn, fd);
    return 0;
}
