// Phase 3b (docs/IOP_AUDIO.md §6, §9.3): the CRI ADX renderer made by us on the EE side, and the clip log.
//
// PES6_AUDIO_CRI=native (off by default) replaces the CRI library's renderer layer ADXRNA_* (0x161310-0x161618,
// each one a thunk to a PS2RNA_* function that talks to CRI_ADXI.IRX over DTX/DTR/SJX) with host code:
//   - ExecServer pulls the decoded 16-bit PCM from each talk's output ring (adxt->sjo[ch], SJRBF objects in EE RAM,
//     filled by the recompiled ADX decoder) into a host buffer of 0x4000 bytes per channel, the size of the IOP ring
//     the EE accounts for in the emulated path (GetNumData = (0x4000 - free) / 2);
//   - the mixer does what IOPRNA and the PSM thread do (CRI_ADXI 0x597BC and 0x524A4, read from the disassembly): each
//     channel goes to 48 kHz on its own (out = (prev + s) >> 1, then s), a slot (one channel of one renderer) takes
//     part in a block of 256 frames only when it holds a whole block and its play switch is on, volume per slot and
//     output (0 = mute, >= 255 = copy, else (s * v) >> 8), sum in 32 bits, clamp to +-32767. Volumes as IOPRNA computes them (CRI_ADXI
//     0x27E4): v = round(vol * A[pan + 15] * B[bal + 15] / 65025) for the left output and A[15 - pan], B[15 - bal] for
//     the right one, vol = the EE's dB table D_0038CC30[-outvol] clamped to 255; tables A, B from CRI_ADXI's data;
//   - the samples are consumed in guest time, when the SPU2 output (pes6_audio.cpp's sink) needs them, so the
//     end of a clip and the commentary chain still follow what has been played (GetNumData);
//   - CRI_ADXI.IRX is not loaded (pes6_iopmods.cpp) and PS2RNA_Init never runs, so no DTX/DTR/SJX and no RPC 0x90000200.
// The output is added to the SPU2 output on the host (clamped) through the two volumes the SPU2 applies to core 1's
// AutoDMA input, ((s * BVOL) >> 15) * MVOL >> 15, measured on the emulated path (0x7FFF and 0x7FFE: the WAV equals
// the AutoDMA stream that way where no effect plays); PES6_AUDIO_CRI_VOL=<bvol>:<mvol> changes them. Not the same as
// feeding core 1's AutoDMA input when the sum clips or a volume changes: docs/IOP_AUDIO.md §9.6 has the hook in ext
// that would make it exact (used here as soon as spu2_output.h defines PS2X_SPU2_HAS_INPUT).
// PES6_AUDIO_CRI_DUMP=<file>: our 48 kHz stream in the AutoDMA layout (256 left, 256 right halfwords), to compare
// with PS2X_SPU2_ADMA_DUMP of the emulated path. PES6_AUDIO_CRI_LEAD=<frames>: frames mixed ahead of the output
// (default 512, the SPU2's AutoDMA lead). PES6_AUDIO_CRI_SYNC=<delay>:<lag> (default 3:0): the DTX exchange of the
// emulated path, imitated at the start of each ExecServer: the EE's settings reach the mixer <delay> exchanges later,
// the EE sees the consumption at once (0) or as of the last exchange (1); tuned on the commentary (§9.3).
//
// PES6_AUDIO_CRI_SYNC=guest keeps the 3:0 mixer, delays music refill credit by one exchange and exposes guest ADXF
// completion on guest ticks. The file probe wraps these hooks. No host clock or clip identifiers are used.
//
// PES6_AUDIO_CLIPS=1 (either path): [pes6:clip] lines with the vblank of every ADXT_StartAfs, ADXT_Stop and change
// of a talk's state (ADX_TALK.stat: 0 stop, 1 decinfo, 2 prep, 3 playing, 4 decend, 5 playend), scanned at each
// ADXRNA_ExecServer.
#include "pes6_audio.h"
#include "pes6_video.h"
#include "pes6_overrides.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"

#if __has_include("ps2x/iop/spu2_output.h")
#include "ps2x/iop/spu2_output.h"
#define PES6_HAVE_SPU2 1
#else
#define PES6_HAVE_SPU2 0
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

namespace pes6
{
    bool audioCriNative(); // also read by pes6_iopmods.cpp (do not load CRI_ADXI.IRX)

    namespace
    {
        // SLES-54203 addresses
        constexpr uint32_t kRnaObj = 0x00390030u;  // PS2RNA objects (16 x 0x64): our handles, never touched by us
        constexpr uint32_t kRnaObjSize = 0x64u;
        constexpr int kMaxRna = 16;
        constexpr uint32_t kTalks = 0x00583330u;   // D_00583330[4]: the game's four ADXT handles
        constexpr uint32_t kDbTable = 0x0038CC30u; // PS2RNA dB*10 -> PSM volume (256 = 0 dB), 1000 entries
        constexpr uint32_t kOutMode = 0x0038DC04u; // ADXRNA output mode (0 = stereo)
        constexpr uint32_t kSjrbfVtbl = 0x00391448u;

        constexpr int kCap = 0x2000;   // samples per channel in the renderer (0x4000 bytes)
        constexpr int kBlock = 128;    // 24 kHz samples per PSM block
        constexpr int kOutBlock = 256; // frames at 48 kHz per PSM block (512 bytes per slot)

        // IOP tables (CRI_ADXI.IRX data at 0xD310 and 0xD38C): pan and balance, index value + 15
        constexpr int kPanTab[31] = {255, 254, 253, 251, 249, 246, 242, 238, 232, 227, 220, 213, 206, 198, 189, 180,
                                     170, 160, 149, 138, 127, 115, 103, 91, 78, 65, 53, 39, 26, 13, 0};
        constexpr int kBalTab[31] = {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
                                     238, 221, 204, 187, 170, 153, 136, 119, 102, 85, 68, 51, 34, 17, 0};

        // what the EE sets and what the IOP side plays with: in the emulated path the settings travel with the DTX
        // exchange of the next ADXRNA_ExecServer (ps2rna_sndcbf), so the mixer uses the copy taken there
        struct Params
        {
            int nch = 1, sfreq = 24000, outvol = 0, pan[2] = {0, 0}, bal = 0;
            bool play = false, stop = false;
        };
        struct Rna
        {
            bool used = false;
            int maxnch = 0;
            uint32_t sjo[2] = {};
            int bps = 16;
            bool trans = false;
            Params ee, iop, sent[4];
            int16_t buf[2][kCap] = {};
            int rd[2] = {0, 0}, n[2] = {0, 0};
            uint64_t pulled[2] = {0, 0}, consumed[2] = {0, 0}, consumedSeen[2] = {0, 0};
            uint64_t refillCredit[2] = {};
            int32_t up[2] = {0, 0}; // last 24 kHz sample of each channel (the 24 -> 48 kHz step)
            // the level the EE sees (GetNumData): with a report lag, the consumption as of the last exchange
            bool dropping = false; // stopped: the EE counts the renderer as empty until the IOP side has dropped its data
            uint64_t dropUntil[2] = {0, 0}; // ... which is what had been pulled when it stopped
            int level(int ch) const { return dropping ? (int)(pulled[ch] - dropUntil[ch]) : (int)(pulled[ch] - consumedSeen[ch]); }
        };

        bool g_native = false, g_clips = false;
        uint8_t *g_ram = nullptr;
        PS2Runtime *g_rt = nullptr;
        std::mutex g_mx; // EE (ExecServer, the ADXRNA setters) against the SPU2 sink; the same thread today
        Rna g_rna[kMaxRna];
        int g_initCount = 0;

        // output of the mixer: 48 kHz stereo frames not yet handed to the sink
        std::vector<int16_t> g_fifo; // interleaved L/R
        size_t g_fifoRd = 0;
        int g_lead = 512;
        bool g_guestSync = false;
        int g_delay = 3;     // exchanges before a setting reaches the mixer (PES6_AUDIO_CRI_SYNC=<delay>:<lag>)
        int g_reportLag = 0; // 1: the EE sees the consumption as of the last exchange, 0: at once
        uint64_t g_execs = 0;
        int32_t g_bvol = 0x7FFF, g_mvol = 0x7FFE; // SPU2 core 1: AutoDMA input volume, master volume (Q15)
        FILE *g_dump = nullptr;
        uint64_t g_blocks = 0, g_slotBlocks = 0, g_pulledBytes = 0, g_lastVb = 0;
        double g_hostUs = 0.0;
        bool g_spu2 = false;

        PS2Runtime::RecompiledFunction g_origExec = nullptr, g_origStart = nullptr, g_origStop = nullptr;

        uint64_t vb() { return g_rt ? g_rt->eeScheduler().currentVSyncTick() : 0u; }
        uint32_t rd32(uint32_t a)
        {
            uint32_t v = 0;
            std::memcpy(&v, g_ram + (a & 0x01FFFFFCu), 4);
            return v;
        }
        void wr32(uint32_t a, uint32_t v) { std::memcpy(g_ram + (a & 0x01FFFFFCu), &v, 4); }
        void ret(R5900Context *c, uint32_t v)
        {
            SET_GPR_U64(c, 2, v);
            c->pc = GPR_U32(c, 31);
        }

        Rna *rnaOf(uint32_t handle)
        {
            if (handle < kRnaObj)
                return nullptr;
            const uint32_t i = (handle - kRnaObj) / kRnaObjSize;
            if (i >= (uint32_t)kMaxRna || (handle - kRnaObj) % kRnaObjSize != 0u || !g_rna[i].used)
                return nullptr;
            return &g_rna[i];
        }

        // ---------------------------------------------------------------- volumes (CRI_ADXI 0x27E4, 0x2998, 0x5274)
        int iopVol(int vol, int a, int b)
        {
            const uint32_t x = (uint32_t)(vol * a);
            const uint32_t y = (uint32_t)((int32_t)x * b);
            const uint32_t z = y * 10u;
            const uint32_t t1 = (uint32_t)(((uint64_t)z * 0x81018203ull) >> 32) >> 15;
            const int32_t q = (int32_t)t1 / 10, r = (int32_t)t1 - q * 10;
            int v = q + (r >= 5 ? 1 : 0);
            return v > 255 ? 255 : (v < 0 ? 0 : v);
        }
        void slotVolumes(const Params &r, int ch, int &vl, int &vr)
        {
            int idx = -r.outvol;
            idx = idx < 0 ? 0 : (idx > 999 ? 999 : idx);
            int vol = (int)rd32(kDbTable + 4u * (uint32_t)idx);
            vol = vol > 255 ? 255 : (vol < 0 ? 0 : vol);
            const int pan = std::clamp(r.pan[ch], -15, 15), bal = std::clamp(r.bal, -15, 15);
            vl = iopVol(vol, kPanTab[pan + 15], kBalTab[bal + 15]);
            vr = iopVol(vol, kPanTab[15 - pan], kBalTab[15 - bal]);
        }
        inline int32_t scale(int32_t s, int v) { return v >= 255 ? s : (v == 0 ? 0 : (s * v) >> 8); }

        // ---------------------------------------------------------------- the PSM block
        // IOPRNA brings each channel to 48 kHz (24 kHz: out = (prev + s) >> 1, then s; CRI_ADXI 0x597BC, one state per
        // channel) into its PSM slot; the PSM thread mixes the slots holding a whole block of 256 frames.
        void mixBlock()
        {
            int32_t acc[2][kOutBlock] = {};
            for (Rna &r : g_rna)
            {
                if (!r.used || !r.iop.play)
                    continue;
                const int nch = std::clamp(r.iop.nch, 1, 2);
                for (int ch = 0; ch < nch; ++ch)
                {
                    if (r.n[ch] < kBlock)
                        continue;
                    int vl, vr;
                    slotVolumes(r.iop, ch, vl, vr);
                    int at = r.rd[ch];
                    int32_t prev = r.up[ch];
                    for (int i = 0; i < kBlock; ++i)
                    {
                        const int32_t s = r.buf[ch][at];
                        at = at + 1 == kCap ? 0 : at + 1;
                        const int32_t m = (prev + s) >> 1;
                        prev = s;
                        acc[0][2 * i] += scale(m, vl);
                        acc[1][2 * i] += scale(m, vr);
                        acc[0][2 * i + 1] += scale(s, vl);
                        acc[1][2 * i + 1] += scale(s, vr);
                    }
                    r.up[ch] = prev;
                    r.rd[ch] = at;
                    r.n[ch] -= kBlock;
                    r.consumed[ch] += kBlock;
                    if (g_reportLag == 0)
                        r.consumedSeen[ch] = r.consumed[ch];
                    ++g_slotBlocks;
                }
            }
            if (g_fifoRd > 0 && g_fifoRd * 2 >= g_fifo.size())
            {
                g_fifo.erase(g_fifo.begin(), g_fifo.begin() + (ptrdiff_t)g_fifoRd);
                g_fifoRd = 0;
            }
            const size_t base = g_fifo.size();
            g_fifo.resize(base + kOutBlock * 2u);
            int16_t *out = g_fifo.data() + base;
            for (int i = 0; i < kOutBlock; ++i)
                for (int o = 0; o < 2; ++o)
                    out[i * 2 + o] = (int16_t)std::clamp(acc[o][i], -32767, 32767);
            if (g_dump)
            {
                int16_t blk[512];
                for (int i = 0; i < 256; ++i)
                {
                    blk[i] = out[i * 2];
                    blk[256 + i] = out[i * 2 + 1];
                }
                std::fwrite(blk, 2, 512, g_dump);
            }
            ++g_blocks;
        }

        size_t fifoFrames() { return (g_fifo.size() / 2u) - g_fifoRd; }

        // the SPU2 asks for `frames` more: hand them over, added to `stereo` through core 1's volumes (host mix),
        // copied into it (AutoDMA input hook, exact), or dropped (no SPU2)
        enum class Out { Add, Copy, Drop };
        void consume(int16_t *stereo, size_t frames, Out how)
        {
            std::lock_guard lock(g_mx);
            if (fifoFrames() < frames + (size_t)g_lead)
            {
                const auto t0 = std::chrono::steady_clock::now();
                while (fifoFrames() < frames + (size_t)g_lead)
                    mixBlock();
                g_hostUs += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
            }
            const int16_t *src = g_fifo.data() + g_fifoRd * 2u;
            if (how == Out::Add)
                for (size_t i = 0; i < frames * 2u; ++i)
                {
                    const int32_t v = stereo[i] + ((((int32_t)src[i] * g_bvol) >> 15) * g_mvol >> 15);
                    stereo[i] = (int16_t)std::clamp(v, -32768, 32767);
                }
            else if (how == Out::Copy)
                std::memcpy(stereo, src, frames * 4u);
            g_fifoRd += frames;
        }
        void sinkMix(int16_t *stereo, size_t frames) { consume(stereo, frames, Out::Add); }
#ifdef PS2X_SPU2_HAS_INPUT
        void admaInput(int16_t *stereo, size_t frames, void *) { consume(stereo, frames, Out::Copy); }
#endif

        // ---------------------------------------------------------------- pulling from the talks' SJRBF rings
        // SJRBF (PES6 version): vtbl 0, used 4, uuid 8, data 0xC, free 0x10, freePos 0x14, dataPos 0x18, buf 0x1C,
        // size 0x20, extra 0x24, freeTaken 0x28, freeReturned 0x2C, dataTaken 0x30, dataReturned 0x34 (sj_rbf 0x177318
        // GetChunk, 0x177508 PutChunk). Take from the data line, give back to the free line, as PS2RNA does.
        int sjData(uint32_t sj) { return (int)rd32(sj + 0xCu); }
        void sjTake(uint32_t sj, int16_t *dst, int bytes)
        {
            while (bytes > 0)
            {
                const int data = (int)rd32(sj + 0xCu), pos = (int)rd32(sj + 0x18u), size = (int)rd32(sj + 0x20u),
                          extra = (int)rd32(sj + 0x24u);
                const uint32_t buf = rd32(sj + 0x1Cu);
                const int len = std::min({data, size - pos + extra, bytes});
                if (len <= 0 || size <= 0)
                    break;
                std::memcpy(dst, g_ram + ((buf + (uint32_t)pos) & 0x01FFFFFFu), (size_t)len);
                dst += len / 2;
                bytes -= len;
                wr32(sj + 0x18u, (uint32_t)((pos + len) % size));
                wr32(sj + 0xCu, (uint32_t)(data - len));
                wr32(sj + 0x30u, rd32(sj + 0x30u) + (uint32_t)len); // dataTaken
                wr32(sj + 0x10u, rd32(sj + 0x10u) + (uint32_t)len); // put back on the free line
                wr32(sj + 0x2Cu, rd32(sj + 0x2Cu) + (uint32_t)len); // freeReturned
                g_pulledBytes += (uint64_t)len;
            }
        }
        void pull(Rna &r)
        {
            if (!r.trans)
                return;
            const int nch = std::clamp(r.ee.nch, 1, 2);
            int n = kCap;
            for (int ch = 0; ch < nch; ++ch)
            {
                if (r.sjo[ch] == 0u || rd32(r.sjo[ch]) != kSjrbfVtbl)
                    return;
                // On this ELF the first stereo RNA (slot 2, talk 1) feeds
                // music. Its refill uses the previous DTX receipt. The crowd
                // and speech keep their current credit. Do not delay the
                // actual mixer or the levels returned by GetNumData.
                if (g_guestSync && &r == &g_rna[2] && nch == 2 && !r.dropping)
                    n = std::min(n, kCap - int(r.pulled[ch] - r.refillCredit[ch]));
                n = std::min({n, kCap - r.level(ch), kCap - r.n[ch], sjData(r.sjo[ch]) / 2});
            }
            if (n <= 0)
                return;
            for (int ch = 0; ch < nch; ++ch)
            {
                int16_t tmp[kCap];
                sjTake(r.sjo[ch], tmp, n * 2);
                int at = (r.rd[ch] + r.n[ch]) % kCap;
                for (int i = 0; i < n; ++i)
                {
                    r.buf[ch][at] = tmp[i];
                    at = at + 1 == kCap ? 0 : at + 1;
                }
                r.n[ch] += n;
                r.pulled[ch] += (uint64_t)n;
            }
        }

        // the DTX exchange of the emulated path, at the start of each ADXRNA_ExecServer: settings go to the mixer
        // (after g_delay exchanges), the consumption comes back to the EE
        void exchange(Rna &r)
        {
            for (int i = 3; i > 0; --i)
                r.sent[i] = r.sent[i - 1];
            r.sent[0] = r.ee;
            r.ee.stop = false;
            const Params &p = r.sent[std::clamp(g_delay, 1, 4) - 1];
            if (p.stop && !r.iop.stop)
                for (int ch = 0; ch < 2; ++ch) // the IOP drops what it held when the EE stopped
                {
                    const int old = (int)std::min<uint64_t>((uint64_t)r.n[ch], r.dropUntil[ch] > r.consumed[ch] ? r.dropUntil[ch] - r.consumed[ch] : 0u);
                    r.consumed[ch] += (uint64_t)old;
                    r.n[ch] -= old;
                    r.rd[ch] = (r.rd[ch] + old) % kCap;
                    r.up[ch] = 0;
                    r.dropping = false;
                }
            r.iop = p;
            for (int ch = 0; ch < 2; ++ch)
                r.consumedSeen[ch] = r.consumed[ch];
        }

        // PS2RNA_Init and its initial DTX handshake are absent in native mode.
        // Model the cold pass once. An ADXF request takes one pass per 512
        // sectors, then a completion pass. This is a lower bound for polling
        // the guest service. Actual CD contention can still finish later.
        constexpr uint32_t kAdxfPool = 0x378198, kAdxfSize = 0x44, kAdxfHandles = 16;
        uint64_t g_adxfDue[kAdxfHandles] = {};
        bool g_cold = true;
        PS2Runtime::RecompiledFunction g_origRead, g_origStat, g_origClose;

        uint64_t *adxfDeadline(uint32_t handle)
        {
            const uint32_t off = handle - kAdxfPool;
            return off < kAdxfHandles * kAdxfSize && off % kAdxfSize == 0 ? &g_adxfDue[off / kAdxfSize] : nullptr;
        }
        void adxfRead(uint8_t *ram, R5900Context *c, PS2Runtime *rt)
        {
            const uint32_t h = GPR_U32(c, 4), ra = GPR_U32(c, 31), sp = GPR_U32(c, 29);
            auto *due = adxfDeadline(h);
            const int32_t count = GPR_S32(c, 5);
            const bool cold = g_cold;
            bool armed = false;
            if (due && count > 0 && ram[h + 1] != 2)
            {
                const uint32_t pos = rd32(h + 0x14), end = rd32(h + 0x0C);
                if (pos < end)
                {
                    // Arm on entry. The EE can be preempted inside ReadNw.
                    const uint64_t sectors = std::min(uint32_t(count), end - pos);
                    *due = vb() + 1 + (sectors + 511) / 512 + cold;
                    g_cold = false;
                    armed = true;
                }
            }
            g_origRead(ram, c, rt);
            if (armed && c->pc == ra && GPR_U32(c, 29) == sp && GPR_S32(c, 2) <= 0)
            {
                *due = 0;
                g_cold = cold;
            }
        }
        void adxfStat(uint8_t *ram, R5900Context *c, PS2Runtime *rt)
        {
            const uint32_t h = GPR_U32(c, 4), ra = GPR_U32(c, 31), sp = GPR_U32(c, 29);
            g_origStat(ram, c, rt);
            if (c->pc != ra || GPR_U32(c, 29) != sp)
                return;
            auto *due = adxfDeadline(h);
            if (!due || !*due)
                return;
            const int32_t status = GPR_S32(c, 2);
            if (status == 3 && vb() < *due)
                SET_GPR_U64(c, 2, 2);
            else if (status != 2)
                *due = 0;
        }
        void adxfClose(uint8_t *ram, R5900Context *c, PS2Runtime *rt)
        {
            if (auto *due = adxfDeadline(GPR_U32(c, 4)))
                *due = 0;
            g_origClose(ram, c, rt);
        }

        // ---------------------------------------------------------------- the clip log
        int talkIndex(uint32_t adxt)
        {
            for (int i = 0; i < 4; ++i)
                if (rd32(kTalks + 4u * (uint32_t)i) == adxt)
                    return i;
            return -1;
        }
        void scanTalks()
        {
            static int last[4] = {-1, -1, -1, -1};
            for (int i = 0; i < 4; ++i)
            {
                const uint32_t t = rd32(kTalks + 4u * (uint32_t)i);
                const int st = t ? (int)(int8_t)g_ram[(t + 1u) & 0x01FFFFFFu] : -1;
                if (st != last[i])
                {
                    std::fprintf(stderr, "[pes6:clip] vb%llu talk%d stat %d\n", (unsigned long long)vb(), i, st);
                    last[i] = st;
                }
            }
        }
        void wClipStart(uint8_t *ram, R5900Context *c, PS2Runtime *rt)
        {
            std::fprintf(stderr, "[pes6:clip] vb%llu talk%d start afs=%u entry=%u\n", (unsigned long long)vb(), talkIndex(GPR_U32(c, 4)),
                         GPR_U32(c, 5), GPR_U32(c, 6));
            g_origStart(ram, c, rt);
        }
        void wClipStop(uint8_t *ram, R5900Context *c, PS2Runtime *rt)
        {
            std::fprintf(stderr, "[pes6:clip] vb%llu talk%d stop\n", (unsigned long long)vb(), talkIndex(GPR_U32(c, 4)));
            g_origStop(ram, c, rt);
        }
        void wExecEmu(uint8_t *ram, R5900Context *c, PS2Runtime *rt) // emulated path with the clip log
        {
            scanTalks();
            g_origExec(ram, c, rt);
        }

        // ---------------------------------------------------------------- ADXRNA_* (native)
        void rnaInit(uint8_t *, R5900Context *c, PS2Runtime *)
        {
            std::lock_guard lock(g_mx);
            if (g_initCount++ == 0)
                for (Rna &r : g_rna)
                    r = Rna();
            ret(c, 0);
        }
        void rnaFinish(uint8_t *, R5900Context *c, PS2Runtime *)
        {
            std::lock_guard lock(g_mx);
            if (g_initCount > 0 && --g_initCount == 0)
                for (Rna &r : g_rna)
                    r.used = false;
            ret(c, 0);
        }
        void rnaCreate(uint8_t *, R5900Context *c, PS2Runtime *)
        {
            std::lock_guard lock(g_mx);
            const uint32_t sjArr = GPR_U32(c, 4);
            const int maxnch = (int)GPR_S32(c, 5);
            uint32_t handle = 0;
            for (int i = 0; i < kMaxRna; ++i)
                if (!g_rna[i].used)
                {
                    Rna &r = g_rna[i];
                    r = Rna();
                    r.used = true;
                    r.maxnch = maxnch;
                    r.ee.nch = r.iop.nch = std::clamp(maxnch, 1, 2);
                    for (int ch = 0; ch < 2 && ch < maxnch; ++ch)
                        r.sjo[ch] = rd32(sjArr + 4u * (uint32_t)ch);
                    handle = kRnaObj + (uint32_t)i * kRnaObjSize;
                    std::fprintf(stderr, "[pes6:cri] vb%llu create %d maxnch=%d sjo=0x%x/0x%x vtbl=0x%x\n", (unsigned long long)vb(), i,
                                 maxnch, r.sjo[0], r.sjo[1], r.sjo[0] ? rd32(r.sjo[0]) : 0u);
                    break;
                }
            ret(c, handle);
        }
        void rnaDestroy(uint8_t *, R5900Context *c, PS2Runtime *)
        {
            std::lock_guard lock(g_mx);
            if (Rna *r = rnaOf(GPR_U32(c, 4)))
                r->used = false;
            ret(c, 0);
        }
        void rnaStop(uint8_t *, R5900Context *c, PS2Runtime *)
        {
            std::lock_guard lock(g_mx);
            if (Rna *r = rnaOf(GPR_U32(c, 4)))
            {
                r->trans = false;
                r->ee.play = false;
            }
            ret(c, 0);
        }
        void rnaTransSw(uint8_t *, R5900Context *c, PS2Runtime *)
        {
            std::lock_guard lock(g_mx);
            if (Rna *r = rnaOf(GPR_U32(c, 4)))
                r->trans = GPR_S32(c, 5) == 1;
            ret(c, 0);
        }
        void rnaPlaySw(uint8_t *, R5900Context *c, PS2Runtime *)
        {
            std::lock_guard lock(g_mx);
            if (Rna *r = rnaOf(GPR_U32(c, 4)))
                r->ee.play = GPR_S32(c, 5) == 1;
            ret(c, 0);
        }
        void rnaStopFlag(uint8_t *, R5900Context *c, PS2Runtime *) // PS2RNA_SetStopFlag, called by adxt_Stop directly
        {
            std::lock_guard lock(g_mx);
            if (Rna *r = rnaOf(GPR_U32(c, 4)); r && GPR_S32(c, 5) != 0)
            {
                r->ee.stop = true;     // the IOP drops what it holds, at the exchange
                r->dropping = true;    // and the EE's accounting of it is reset at once (exec_one)
                r->dropUntil[0] = r->pulled[0];
                r->dropUntil[1] = r->pulled[1];
            }
            ret(c, 0);
        }
        void rnaNumData(uint8_t *, R5900Context *c, PS2Runtime *)
        {
            std::lock_guard lock(g_mx);
            Rna *r = rnaOf(GPR_U32(c, 4));
            ret(c, r ? (uint32_t)r->level(0) : 0u);
        }
        void rnaNumRoom(uint8_t *, R5900Context *c, PS2Runtime *)
        {
            std::lock_guard lock(g_mx);
            Rna *r = rnaOf(GPR_U32(c, 4));
            ret(c, r ? (uint32_t)(kCap - r->level(0)) : 0u);
        }
        void rnaExec(uint8_t *, R5900Context *c, PS2Runtime *)
        {
            if (g_clips)
                scanTalks();
            {
                std::lock_guard lock(g_mx);
                ++g_execs;
                for (Rna &r : g_rna)
                    if (r.used)
                    {
                        exchange(r);
                        pull(r);
                        if (g_guestSync)
                            for (int ch = 0; ch < 2; ++ch)
                                r.refillCredit[ch] = r.consumed[ch];
                    }
            }
            if (!g_spu2) // no SPU2 output to pace us: consume 48 kHz at the game's video rate
            {
                const uint64_t now = vb();
                if (g_lastVb == 0)
                    g_lastVb = now;
                if (now > g_lastVb)
                {
                    consume(nullptr, (size_t)(now - g_lastVb) * (48000u / videoHz()), Out::Drop);
                    g_lastVb = now;
                }
            }
            ret(c, 0);
        }
        void rnaNumChan(uint8_t *, R5900Context *c, PS2Runtime *)
        {
            std::lock_guard lock(g_mx);
            if (Rna *r = rnaOf(GPR_U32(c, 4)))
                r->ee.nch = (int)GPR_S32(c, 5);
            ret(c, 0);
        }
        void rnaSfreq(uint8_t *, R5900Context *c, PS2Runtime *)
        {
            std::lock_guard lock(g_mx);
            if (Rna *r = rnaOf(GPR_U32(c, 4)))
            {
                r->ee.sfreq = (int)GPR_S32(c, 5);
                static bool warned = false;
                if (r->ee.sfreq != 24000 && !warned)
                {
                    warned = true;
                    std::fprintf(stderr, "[pes6:cri] sampling rate %d: the mixer plays everything at 24 kHz\n", r->ee.sfreq);
                }
            }
            ret(c, 0);
        }
        void rnaOutVol(uint8_t *, R5900Context *c, PS2Runtime *)
        {
            std::lock_guard lock(g_mx);
            if (Rna *r = rnaOf(GPR_U32(c, 4)))
                r->ee.outvol = std::clamp((int)GPR_S32(c, 5), -999, 0);
            ret(c, 0);
        }
        void rnaOutPan(uint8_t *, R5900Context *c, PS2Runtime *)
        {
            std::lock_guard lock(g_mx);
            const int ch = (int)GPR_S32(c, 5);
            if (Rna *r = rnaOf(GPR_U32(c, 4)); r && ch >= 0 && ch < 2)
                r->ee.pan[ch] = std::clamp((int)GPR_S32(c, 6), -15, 15);
            ret(c, 0);
        }
        void rnaBalance(uint8_t *, R5900Context *c, PS2Runtime *)
        {
            std::lock_guard lock(g_mx);
            if (Rna *r = rnaOf(GPR_U32(c, 4)))
            {
                r->ee.bal = (int)GPR_S32(c, 5);
                if (r->ee.bal < -15 || r->ee.bal > 15)
                    std::fprintf(stderr, "[pes6:cri] balance %d not handled (clamped)\n", r->ee.bal);
            }
            ret(c, 0);
        }
        void rnaBps(uint8_t *, R5900Context *c, PS2Runtime *)
        {
            std::lock_guard lock(g_mx);
            if (Rna *r = rnaOf(GPR_U32(c, 4)))
                r->bps = (int)GPR_S32(c, 5);
            ret(c, 0);
        }

        struct Hook { uint32_t addr; PS2Runtime::RecompiledFunction fn; };
        const Hook k_native[] = {
            {0x00161310u, rnaInit},    {0x00161328u, rnaFinish},  {0x00161348u, rnaCreate},  {0x00161360u, rnaDestroy},
            {0x001613B0u, rnaStop},    {0x001613C8u, rnaTransSw}, {0x001613E0u, rnaPlaySw},  {0x00161410u, rnaNumData},
            {0x00161428u, rnaNumRoom}, {0x00161478u, rnaExec},    {0x001614A8u, rnaNumChan}, {0x001614C0u, rnaSfreq},
            {0x001614D8u, rnaOutVol},  {0x001614F0u, rnaOutPan},  {0x00161508u, rnaBalance}, {0x00161520u, rnaBps},
            {0x001759F0u, rnaStopFlag},
        };

        void report()
        {
            static bool done = false;
            if (done || !g_native)
                return;
            done = true;
            const uint32_t mode = g_ram ? rd32(kOutMode) : 0u;
            std::fprintf(stderr,
                         "[pes6:cri] end vb%llu: %llu blocks mixed (%.1f s), %llu slot blocks, %llu bytes pulled, host %.0f us "
                         "(%.2f us per block), output mode %u, %llu exchanges\n",
                         (unsigned long long)vb(), (unsigned long long)g_blocks, (double)g_blocks * kOutBlock / 48000.0,
                         (unsigned long long)g_slotBlocks, (unsigned long long)g_pulledBytes, g_hostUs,
                         g_blocks ? g_hostUs / (double)g_blocks : 0.0, mode, (unsigned long long)g_execs);
            if (g_dump)
                std::fflush(g_dump);
        }
    }

    bool audioCriNative()
    {
        static const bool on = []
        {
            const char *e = std::getenv("PES6_AUDIO_CRI");
            return e != nullptr && std::strcmp(e, "native") == 0;
        }();
        return on;
    }

    void installAudioCri(PS2Runtime &runtime)
    {
        g_native = audioCriNative();
        const char *clips = std::getenv("PES6_AUDIO_CLIPS");
        g_clips = clips != nullptr && *clips != '\0' && *clips != '0';
        if (!g_native && !g_clips)
            return;
        g_rt = &runtime;
        g_ram = runtime.memory().getRDRAM();
        if (g_clips)
        {
            g_origStart = runtime.lookupFunction(0x00168378u); // ADXT_StartAfs
            runtime.replaceFunction(0x00168378u, wClipStart);
            g_origStop = runtime.lookupFunction(0x00165968u); // ADXT_Stop
            runtime.replaceFunction(0x00165968u, wClipStop);
        }
        if (!g_native)
        {
            g_origExec = runtime.lookupFunction(0x00161478u); // ADXRNA_ExecServer
            runtime.replaceFunction(0x00161478u, wExecEmu);
            std::fprintf(stderr, "[pes6:clip] on (emulated CRI renderer)\n");
            return;
        }
        for (const Hook &h : k_native)
            runtime.replaceFunction(h.addr, h.fn);
        if (const char *l = std::getenv("PES6_AUDIO_CRI_LEAD"))
            g_lead = std::clamp(std::atoi(l), 0, 1 << 15);
        const char *y = std::getenv("PES6_AUDIO_CRI_SYNC");
        g_guestSync = y && std::strcmp(y, "guest") == 0;
        if (g_guestSync)
        {
            g_origRead = runtime.lookupFunction(0x0015D668u);
            g_origStat = runtime.lookupFunction(0x0015DE78u);
            g_origClose = runtime.lookupFunction(0x0015D0B8u);
            runtime.replaceFunction(0x0015D668u, adxfRead);
            runtime.replaceFunction(0x0015DE78u, adxfStat);
            runtime.replaceFunction(0x0015D0B8u, adxfClose);
            std::fprintf(stderr, "[pes6:cri] guest ADXF deadlines and music refill credit enabled\n");
        }
        else if (y)
        {
            char *end = nullptr;
            g_delay = std::clamp((int)std::strtol(y, &end, 10), 1, 4);
            if (end && *end == ':')
                g_reportLag = std::clamp(std::atoi(end + 1), 0, 1);
        }
        if (const char *g = std::getenv("PES6_AUDIO_CRI_VOL"))
        {
            char *end = nullptr;
            g_bvol = std::clamp((int)std::strtol(g, &end, 0), 0, 0x7FFF);
            if (end && *end == ':')
                g_mvol = std::clamp((int)std::strtol(end + 1, nullptr, 0), 0, 0x7FFF);
        }
        if (const char *d = std::getenv("PES6_AUDIO_CRI_DUMP"); d && *d)
            g_dump = std::fopen(d, "wb");
#if PES6_HAVE_SPU2
        g_spu2 = ps2x_spu2_enabled() != 0;
#endif
        const char *path = "vblanks (no SPU2)";
#ifdef PS2X_SPU2_HAS_INPUT
        if (g_spu2) // the runtime takes core 1's AutoDMA input from us: volumes, routing and reverb as on the emulated path
        {
            ps2x_spu2_set_input(1, admaInput, nullptr);
            path = "the SPU2's AutoDMA input of core 1";
        }
#else
        if (g_spu2)
        {
            setAudioMixer(sinkMix);
            path = "the SPU2 output (host mix)";
        }
#endif
        std::atexit(report);
        std::fprintf(stderr, "[pes6:cri] native renderer on: %zu ADXRNA/PS2RNA functions replaced, paced by %s, lead %d frames, "
                     "sync %d:%d, volumes 0x%x:0x%x%s\n", sizeof(k_native) / sizeof(k_native[0]), path,
                     g_lead, g_delay, g_reportLag, g_bvol, g_mvol, g_dump ? ", dump on" : "");
    }

    void dumpAudioCri() { report(); }
}
