// The actor loop 0x27AB50 -> 0x27ADB0 -> 0x1314F0 advances animation clips, selects an
// interval (0x130370), decodes keys and interpolates a local pose (0x1316F0, game_anim.cpp).
// Audio runs separately. Phase 4 of the CRI file server scans 40 ADXSTM records at 0x383D20
// (24 ADXT, 16 ADXF). Each 0x60-byte record tracks a sector range in a CVFS file and one
// outstanding SJ chunk {EE address, byte count}. SJ line 0 supplies space, line 1 receives
// data. The CVFS entry points are direct JALs. Device dispatch happens inside CVFS.
#include "ps2_runtime_macros.h"
#include "rewrite.h"

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            v0 = 2, v1, a0, a1, a2, a3, t0, s0 = 16, s1, s2, s3, s4, spr = 29, ra = 31
        };

        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            void vec(int dst, int src) { SET_GPR_VEC(c, dst, GPR_VEC(c, src)); }
        };

        // These CRI frames save only the low halves (sd/ld). In particular, movz can
        // change the upper half of s0 and that change survives the return.
        struct Frame
        {
            Guest &g;
            uint32_t size, first;
            int saved;

            bool enter() const
            {
                const uint32_t sp = g.sp() - size;
                if ((sp & 7) || !Guest::isPlainRam(sp, size))
                    return false;
                SET_GPR_S32(g.ctx(), spr, int32_t(sp));
                for (int i = 0; i < saved; ++i)
                    g.write64(sp + first + 8 * i, g.reg64(s0 + i));
                g.write64(sp + first + 8 * saved, g.reg64(ra));
                return true;
            }

            Result leafReturn(uint32_t jrPc) const
            {
                auto *c = g.ctx();
                const uint32_t sp = g.sp();
                for (int i = 0; i < saved; ++i)
                    SET_GPR_U64(c, s0 + i, g.read<uint64_t>(sp + first + 8 * i));
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp + first + 8 * saved));
                SET_GPR_S32(c, spr, int32_t(sp + size));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

        enum Field : uint32_t
        {
            used = 0, state = 1, inFlight = 2, mode = 3, sj = 4, cvfs = 8,
            firstSector = 0x0C, fileBytes = 0x10, sectors = 0x14, getBytes = 0x18,
            fillThreshold = 0x1C, accepted = 0x20, reserved = 0x24, reservedBytes = 0x28,
            maxRead = 0x2C, boundary = 0x30, publishedBytes = 0x34, callback = 0x38,
            callbackArg = 0x3C, capacity = 0x40, paused = 0x44, openRequest = 0x45,
            closeRequest = 0x46, startRequest = 0x47, stopRequest = 0x48, opened = 0x49,
            retries = 0x4C, filename = 0x50, directory = 0x54, cursor = 0x58, sectorLimit = 0x5C
        };
        enum : uint32_t { stopped = 1, reading = 2, finished = 3, failed = 4 };
        constexpr uint32_t pool = 0x383D20, stride = 0x60, streamCount = 40;
        constexpr uint32_t sjGet = 24, sjUnget = 28, sjPut = 32, sjSize = 36;
        constexpr uint32_t cvfsStatus = 0x16B2A0, cvfsSeek = 0x16B0B0, cvfsRead = 0x16B118;
        constexpr uint32_t lock = 0x162CF8, unlock = 0x162D10, unlimited = 0xFFFFF;

        // A non-nop delay slot has already run. Nop slots leave branch_pc unchanged.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)

        // Both a failed completion and a rejected read with status 3 come here.
        void retry(Guest &g, Regs R, uint32_t stream)
        {
            const int32_t limit = g.read<int32_t>(0x383D18);
            R.s32(v1, g.read<uint32_t>(stream + retries));
            if (limit >= 0 && limit < R.s(v1))
            {
                R.s32(v0, failed);
                g.write<uint8_t>(stream + state, failed);
            }
            else if (R.s(v1) > 0x7FFFFFFE)
                R.u64(v0, 1);
            else
            {
                R.s32(v0, R.u32(v1) + 1);
                g.write(stream + retries, R.u32(v0));
            }
        }

        // 0x163890. s3 holds the stream and s4 keeps the SJ sampled at the status call.
        Result executeRead(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            Frame frame{g, 80, 32, 5};
            const uint32_t stream = R.u32(a0);
            if (!Guest::isPlainRam(stream, stride) || !frame.enter())
                return Result::Declined;
            const auto word = [&](Field f) { return g.read<uint32_t>(stream + f); };
            const auto flag = [&](Field f) { return g.read<int8_t>(stream + f); };
            const auto done = [&] { return frame.leafReturn(0x163CAC); };
            const auto clearChunk = [&] {
                g.write(stream + reserved, 0u);
                g.write(stream + reservedBytes, 0u);
            };
            const auto method = [&](uint32_t slot) {
                R.s32(v1, g.read<uint32_t>(R.u32(s4)));
                R.s32(v0, g.read<uint32_t>(R.u32(v1) + slot));
                R.u64(a0, R(s4));
                R.u64(a1, slot == sjPut ? 1 : 0);
            };

            R.u64(s3, R(a0));
            R.s32(a0, word(cvfs));
            R.s32(s4, word(sj));
            PES6_CALL(cvfsStatus, 0x1638B4);
            R.u64(s0, R(v0));
            PES6_CALL(lock, 0x1638BC);
            R.s32(v1, flag(inFlight));
            R.s32(v0, 1);
            if (R(v1) == 1)
            {
                R.s32(v0, 3);
                if (R(s0) == 1)
                {
                    g.write<uint8_t>(stream + inFlight, 0);
                    R.s32(s2, stream + reserved);
                    PES6_CALL(unlock, 0x1638E0);

                    // Split off the accepted prefix at sp and return the tail at sp+16.
                    R.s32(s0, word(accepted) << 11);
                    R.s32(s1, g.sp() + 16);
                    R.u64(a2, R(spr));
                    R.u64(a3, R(s1));
                    R.u64(a1, R(s0));
                    R.u64(a0, R(s2));
                    PES6_CALL(0x178860, 0x163900);
                    method(sjPut);
                    R.u64(a2, R(spr));
                    PES6_CALL(R.u32(v0), 0x163918);
                    method(sjUnget);
                    R.u64(a2, R(s1));
                    PES6_CALL(R.u32(v0), 0x163930);

                    R.s32(a0, word(accepted));
                    R.s32(a1, word(boundary));
                    R.s32(v0, word(publishedBytes) + R.u32(s0));
                    R.s32(v1, word(cursor) + R.u32(a0));
                    g.write(stream + publishedBytes, R.u32(v0));
                    g.write(stream + reserved, 0u);
                    g.write(stream + cursor, R.u32(v1));
                    g.write(stream + reservedBytes, 0u);
                    R.s32(s0, word(sectors));
                    if (R(v1) == R(a1))
                    {
                        R.s32(v0, word(callback));
                        if (R(v0))
                        {
                            R.s32(a0, word(callbackArg));
                            PES6_CALL(R.u32(v0), 0x163974);
                        }
                    }
                    // A boundary callback can rewind the cursor. The file end was
                    // sampled before the call, the cumulative sector limit after it.
                    R.s32(v0, word(cursor));
                    bool atEnd = R.s(v0) >= R.s(s0);
                    if (!atEnd)
                    {
                        R.s32(v1, word(sectorLimit));
                        atEnd = R(v1) < unlimited && (word(publishedBytes) >> 11) >= R(v1);
                    }
                    R.s32(v0, atEnd ? finished : 1);
                    if (atEnd)
                        g.write<uint8_t>(stream + state, finished);
                    g.write(stream + retries, 0u);
                }
                else if (R(s0) == 3)
                {
                    g.write<uint8_t>(stream + inFlight, 0);
                    R.s32(s0, stream + reserved);
                    PES6_CALL(unlock, 0x1639D4);
                    method(sjUnget);
                    R.u64(a2, R(s0));
                    PES6_CALL(R.u32(v0), 0x1639EC);
                    clearChunk();
                    retry(g, R, stream);
                }
                else
                {
                    c->branch_pc = 0x1638D4;
                    if (!g.call(unlock, 0x163A48))
                        return Result::Resumed;
                }
            }

            R.s32(v1, flag(state));
            R.s32(v0, failed);
            R.u64(s0, g.read<uint64_t>(g.sp() + 32)); // ld in the branch delay slot
            if (R(v1) == failed)
                return done();
            R.s32(v0, flag(inFlight));
            if (R(v0))
                return done();

            clearChunk();
            g.write<uint8_t>(stream + inFlight, 1);
            R.s32(v0, 1);
            R.s32(s1, 1);
            PES6_CALL(unlock, 0x163A7C);
            R.s32(v0, flag(paused));
            if (R(v0) != R(s1))
                R.s32(v0, flag(stopRequest));
            if (R(v0) == R(s1))
            {
                g.write<uint8_t>(stream + inFlight, 0);
                return done();
            }
            R.s32(v0, finished);
            if (!word(sectors))
            {
                g.write<uint8_t>(stream + inFlight, 0);
                g.write<uint8_t>(stream + state, finished);
                g.write(stream + accepted, 0u);
                return done();
            }
            if (R(s4))
                R.s32(v0, g.read<uint32_t>(R.u32(s4)));
            if (!R(s4) || !R(v0))
            {
                g.write<uint8_t>(stream + inFlight, 0);
                PES6_CALL(0x163878, 0x163ACC);
                return done();
            }

            // Query line 0 before taking space. This call uses v0 for the table too.
            R.s32(v0, g.read<uint32_t>(R.u32(v0) + sjSize));
            R.u64(a0, R(s4));
            R.u64(a1, 0);
            PES6_CALL(R.u32(v0), 0x163AE4);
            R.s32(v1, word(capacity) - R.u32(v0));
            R.s32(a0, word(fillThreshold));
            R.u64(v1, R.s(v1) < R.s(a0));
            if (!R(v1))
            {
                g.write<uint8_t>(stream + inFlight, 0);
                return done();
            }
            method(sjGet);
            R.s32(a3, g.sp() + 16);
            R.s32(a2, word(getBytes));
            PES6_CALL(R.u32(v0), 0x163B20);

            // Truncate signed byte counts toward zero. movn/movz copy all 128 bits,
            // including on ties when selecting the smallest sector count.
            R.s32(a1, word(boundary));
            R.s32(v1, g.read<uint32_t>(g.sp() + 20));
            R.u64(a2, 0);
            R.s32(a3, word(cursor));
            R.s32(a0, R.u32(v1) + 2047);
            if (R.s(v1) < 0)
                R.vec(v1, a0);
            R.s32(s0, int32_t(R.u32(v1)) >> 11);
            R.s32(a1, R.u32(a1) - R.u32(a3));
            R.s32(v0, word(sectors) - R.u32(a3));
            if (R.s(s0) >= R.s(a1))
                R.vec(s0, a1);
            R.s32(a1, word(firstSector) + R.u32(a3));
            R.u64(v1, R.s(s0) < R.s(v0));
            R.s32(t0, word(maxRead));
            if (!R(v1))
                R.vec(s0, v0);
            R.s32(a0, word(cvfs));
            R.u64(v0, R.s(s0) < R.s(t0));
            if (!R(v0))
                R.vec(s0, t0);
            PES6_CALL(cvfsSeek, 0x163B78);

            R.s32(v1, 0x380000);
            R.s32(a0, g.read<uint32_t>(0x384C50));
            if (R(a0) == R(s1))
            {
                g.write(0x385110, R.u32(a0));
                R.s32(v1, flag(mode));
                g.write<uint8_t>(0x385114, R(v1) == R(a0) ? 0 : R.u32(a0));
            }
            R.s32(a1, word(sectorLimit));
            R.s32(v0, unlimited);
            if (R(a1) != R(v0))
            {
                R.s32(v0, word(publishedBytes));
                R.s32(a0, R.u32(v0) + 2047);
                if (R.s(v0) < 0)
                    R.vec(v0, a0);
                R.s32(v0, R.u32(a1) - (int32_t(R.u32(v0)) >> 11));
                R.u64(v1, R.s(s0) < R.s(v0));
                if (!R(v1))
                    R.vec(s0, v0);
            }
            R.s32(a0, word(cvfs));
            R.u64(a1, R(s0));
            R.s32(a2, g.read<uint32_t>(g.sp() + 16));
            PES6_CALL(cvfsRead, 0x163BF0);
            R.s32(a0, g.read<uint32_t>(g.sp() + 20));
            R.s32(v1, g.read<uint32_t>(g.sp() + 16));
            g.write(stream + reservedBytes, R.u32(a0));
            g.write(stream + reserved, R.u32(v1));
            g.write(stream + accepted, R.u32(v0));
            if (int32_t(R.u32(v0)) > 0)
                return done();

            // A busy device can refuse the chunk without reporting a read error.
            method(sjUnget);
            R.s32(s0, stream + reserved);
            R.u64(a2, R(s0));
            PES6_CALL(R.u32(v0), 0x163C24);
            clearChunk();
            g.write<uint8_t>(stream + inFlight, 0);
            R.s32(a0, word(cvfs));
            PES6_CALL(cvfsStatus, 0x163C38);
            R.s32(v1, 3);
            if (R(v0) == R(v1))
                retry(g, R, stream);
            return done();
        }

        // 0x163CB8. An outstanding read bypasses the request queue but still needs polling.
        Result controlStream(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            Frame frame{g, 32, 0, 3};
            const uint32_t stream = R.u32(a0);
            if (!Guest::isPlainRam(stream, stride) || !frame.enter())
                return Result::Declined;
            const auto word = [&](Field f) { return g.read<uint32_t>(stream + f); };
            const auto flag = [&](Field f) { return g.read<int8_t>(stream + f); };
            R.u64(s0, R(a0));
            R.s32(v0, flag(inFlight));
            if (!R(v0))
            {
                R.s32(v1, flag(stopRequest));
                R.s32(v0, 1);
                if (R(v1) == 1)
                {
                    c->branch_pc = 0x163CF0;
                    g.write<uint8_t>(stream + stopRequest, 0);
                    if (!flag(startRequest))
                        g.write<uint8_t>(stream + state, stopped);
                }
                else
                    c->branch_pc = 0x163CE4;

                R.s32(v1, flag(closeRequest));
                if (R(v1) == 1)
                {
                    R.s32(a0, word(cvfs));
                    if (R(a0))
                    {
                        g.write(stream + cvfs, 0u);
                        PES6_CALL(0x16AFD0, 0x163D18);
                    }
                    else
                        c->branch_pc = 0x163D10;
                    g.write<uint8_t>(stream + closeRequest, 0);
                    g.write<uint8_t>(stream + opened, 0);
                }

                if (!g.call(lock, 0x163D28))
                    return Result::Resumed;
                R.s32(v1, flag(openRequest));
                R.s32(v0, 1);
                if (R(v1) == 1)
                {
                    g.write<uint8_t>(stream + opened, 1);
                    PES6_CALL(unlock, 0x163D40);
                    R.s32(v0, word(cvfs));
                    // An existing handle skips the entire open, including clearing +45.
                    if (!R(v0))
                    {
                        R.s32(a0, word(filename));
                        R.u64(a2, 0);
                        R.s32(a1, word(directory));
                        PES6_CALL(0x16AC80, 0x163D5C);
                        g.write(stream + cvfs, R.u32(v0));
                        if (!R(v0))
                        {
                            R.s32(a1, word(filename));
                            R.s32(a0, 0x3C8808); // open error format
                            PES6_CALL(0x15B4D0, 0x163D74);
                            R.s32(v0, failed);
                            g.write<uint8_t>(stream + state, failed);
                            g.write<uint8_t>(stream + openRequest, 0);
                            g.write<uint8_t>(stream + opened, 0);
                            return frame.leafReturn(0x163E90);
                        }

                        // Seek to end for the backing sector count. Only the path-only
                        // open asks CVFS separately for an unrounded length in bytes.
                        R.u64(a0, R(v0));
                        R.u64(a1, 0);
                        R.s32(a2, 2);
                        PES6_CALL(cvfsSeek, 0x163D98);
                        R.s32(a0, word(cvfs));
                        PES6_CALL(0x16B048, 0x163DA0);
                        R.u64(s1, R(v0));
                        R.s32(v0, word(directory));
                        R.s32(s2, R.u32(s1) << 11);
                        if (!R(v0))
                        {
                            R.s32(a0, word(filename));
                            PES6_CALL(0x16B308, 0x163DB8);
                            R.u64(s2, R(v0));
                        }
                        R.s32(a0, word(cvfs));
                        R.u64(a1, 0);
                        R.u64(a2, 0);
                        PES6_CALL(cvfsSeek, 0x163DCC);

                        if (word(fileBytes) == 0x7FFFF800)
                        {
                            g.write(stream + fileBytes, R.u32(s2));
                            g.write(stream + sectors, R.u32(s1));
                        }
                        R.s32(v1, word(firstSector));
                        if (R.s(s1) < R.s(v1))
                        {
                            g.write(stream + firstSector, R.u32(s1));
                            R.u64(v1, R(s1));
                        }
                        R.s32(v0, word(sectors) + R.u32(v1));
                        R.u64(v0, R.s(s1) < R.s(v0));
                        R.u64(a0, R(s0));
                        if (R(v0))
                        {
                            R.s32(v0, R.u32(s1) - R.u32(v1));
                            R.s32(v1, R.u32(v0) << 11);
                            g.write(stream + sectors, R.u32(v0));
                            g.write(stream + fileBytes, R.u32(v1));
                        }
                        R.u64(a1, 0);
                        PES6_CALL(0x1634B0, 0x163E2C);
                        g.write<uint8_t>(stream + openRequest, 0);
                    }
                }
                else if (!g.call(unlock, 0x163E40))
                    return Result::Resumed;

                if (flag(startRequest) == 1)
                    g.write<uint8_t>(stream + startRequest, 0);
            }

            R.s32(v1, flag(state));
            R.s32(v0, reading);
            if (R(v1) == reading)
            {
                R.s32(v1, flag(opened));
                R.s32(v0, 1);
                if (R(v1) == 1)
                {
                    R.u64(a0, R(s0));
                    PES6_CALL(0x163890, 0x163E78);
                }
            }
            return frame.leafReturn(0x163E90);
        }

        // 0x163EC0. The guard remains set across a scheduler stop. The original
        // resumes at the next record with the pointer already advanced.
        Result scanStreams(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            Frame frame{g, 48, 0, 4};
            if (!frame.enter())
                return Result::Declined;
            R.s32(s3, 0x380000);
            R.s32(a0, R.u32(s3) + 0x3D14);
            PES6_CALL(0x162D28, 0x163EDC);
            const bool acquired = R(v0) != 0;
            R.s32(v0, 0x380000);
            if (acquired)
            {
                R.s32(s2, 1);
                R.s32(s0, pool);
                R.s32(s1, streamCount - 1);
                for (;;)
                {
                    R.s32(v0, g.read<int8_t>(R.u32(s0) + used));
                    if (R(v0) == R(s2))
                    {
                        R.u64(a0, R(s0));
                        PES6_CALL(0x163CB8, 0x163F04);
                    }
                    R.s32(s1, R.u32(s1) - 1);
                    R.s32(s0, R.u32(s0) + stride);
                    if (R.s(s1) < 0)
                        break;
                    c->branch_pc = 0x163F10;
                    c->in_delay_slot = false;
                    if (g.backEdge(0x163EF8))
                        return Result::Resumed;
                }
                R.s32(v0, R.u32(s3) + 0x3D14);
                g.write(R.u32(v0), 0u);
            }
            return frame.leafReturn(0x163F34);
        }
#undef PES6_CALL
    }

    void addAdxstmRewrites()
    {
        // Resumable guest calls, including SJ methods and application callbacks.
        // Use whole-RAM windowed verification for their indirect writes.
        auto stream = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t stack) {
            Rewrite r{name, "adxstm", addr, fn, false, 400000, 50000, stack, 0, {}};
            r.wholeRam = true;
            // the check stops both legs at the CVFS calls (disc I/O through the host's sceCdRead cannot run twice:
            // REWRITE.md §21, §40): open, close, seek, read, status, size
            r.stopAt = {0x16AC80, 0x16AFD0, 0x16B0B0, 0x16B118, 0x16B2A0, 0x16B180};
            add(r);
        };
        stream("adxstm_ExecRead", 0x163890, executeRead, 4096);
        stream("adxstmf_stat_exec", 0x163CB8, controlStream, 4128);
        stream("adxstm_ExecServer", 0x163EC0, scanStreams, 4176);
    }
}
