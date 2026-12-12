// The game's controller layer, native (PES6_PAD_NATIVE=1; docs/BOUNDARY_CENSUS.md §11.1, docs/PAD.md).
//
// PES6 reads its controllers through four functions of its own around Sony's libpad:
//   0x155510 Pes6Pad_Init      libmtap/libpad init, opens 2 ports x 4 slots (DMA buffers = the 8 records below),
//                              warning level, clears the records, the slot mask 0x3E9838 and each record's phase
//   0x155140 Pes6Pad_Enumerate per port: multitap -> slots 0xF << 4*port in the mask 0x3E9838, else slot A only
//   0x155680 Pes6Pad_Setup     per-controller handshake, record phase +0x100: 0 InfoMode -> main mode analog+lock (1)
//                              -> request state -> actuators (align +0x104..0x109, direct +0x10A..0x10F) (5)
//                              -> press mode (3/4) -> 6 ready
//   0x1551D0 Pes6Pad_Read(logical, out)  logical controller -> physical (0x3C73A0), scePadGetState, Setup while the
//                              phase is not 6, scePadRead into the record's 32-byte buffer +0x110, then the 20-byte
//                              logical record `out` the rest of the game uses
// Records: 0x50D8C0 + physical*0x140 (physical = port*4 + slot); +0x000 libpad's DMA area (unused here), +0x100 phase,
// +0x104 actuator align, +0x10A actuator values, +0x110 the DualShock 2 buffer (0 status, 1 mode, 2-3 buttons active
// low, 4-7 sticks rx ry lx ly, 8-19 pressures).
//
// Native: a controller that the host reports plugged in is ready at once (phase 6, the actuator bytes the handshake
// leaves), its buffer is filled from the host snapshot (PSPadBackend, which also carries PS2X_PAD_SCRIPT) in the same
// format the runtime's libpad gives a pad in analog mode with pressure enabled; the rest of 0x1551D0 (unplugged
// pads, synthetic pressures, the copy to the logical record) is the game's code, ported 1:1. libpad and its emulated
// handshake are no longer called; libmtap stays bound to the runtime (pes6_mtap.cpp), 0x155140 runs as recompiled.
// Same game code and inputs as the emulated path, but the EE does less work (no handshake, no libpad HLE calls), so
// its timing against the IOP differs: audio phase, and a load can end a frame later (docs/PAD.md §3).
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "Stubs/Pad.h"

#include <cstdlib>
#include <cstring>
#include <iostream>

bool ps2PadMultitapEnabled(int port); // ps2_pad.cpp

namespace pes6
{
    namespace
    {
        constexpr uint32_t kRecords = 0x0050D8C0u;   // 8 x 0x140
        constexpr uint32_t kRecordSize = 0x140u;
        constexpr uint32_t kPhysicalOrder = 0x003C73A0u; // logical controller -> physical record (u32 each)
        constexpr uint32_t kSlotMask = 0x003E9838u;   // gp-0x5B38: bit physical = slot can hold a controller
        constexpr uint32_t kPhaseReady = 6u;

        uint8_t *at(uint8_t *rdram, uint32_t a) { return rdram + (a & 0x01FFFFFFu); }
        uint32_t rd32(uint8_t *rdram, uint32_t a) { uint32_t v; std::memcpy(&v, at(rdram, a), 4); return v; }
        void wr32(uint8_t *rdram, uint32_t a, uint32_t v) { std::memcpy(at(rdram, a), &v, 4); }

        // The DualShock 2 buffer as the runtime's libpad fills it for a pad in analog mode with pressure enabled:
        // status 0, mode 0x73, buttons and sticks from the host (or PS2X_PAD_SCRIPT), pressure 0xFF per pressed button.
        // False when nothing is plugged in at port/slot (slots B-D need the multitap on that port).
        bool readHost(PS2Runtime *runtime, int port, int slot, uint8_t *buf)
        {
            uint8_t raw[6];
            if (slot > 0 && !ps2PadMultitapEnabled(port))
                return false;
            if (!ps2_stubs::readPadNow(runtime, port, slot, raw))
                return false;
            std::memset(buf, 0, 32);
            buf[1] = 0x73;
            std::memcpy(buf + 2, raw, 6);
            const uint16_t buttons = static_cast<uint16_t>(buf[2] | (buf[3] << 8)); // active low
            static const uint8_t kBit[12] = {5, 7, 4, 6, 12, 13, 14, 15, 10, 8, 11, 9}; // R L U D Tri O X Sq L1 L2 R1 R2
            for (int i = 0; i < 12; ++i)
                buf[8 + i] = (buttons & (1u << kBit[i])) == 0u ? 0xFFu : 0u;
            return true;
        }

        // 0x1551D0 (a0 = logical controller, a1 = the 20-byte logical record)
        void padRead(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t logical = GPR_U32(ctx, 4), out = GPR_U32(ctx, 5);
            const uint32_t phys = rd32(rdram, kPhysicalOrder + 4u * logical);
            const uint32_t rec = kRecords + phys * kRecordSize;
            uint8_t *b = at(rdram, rec + 0x110u);
            b[0] = 0xFFu;
            uint8_t host[32];
            const bool slotUsable = (rdram[kSlotMask] & (1u << (phys & 31u))) != 0u; // 0x155140's mask
            if (!slotUsable || !readHost(runtime, static_cast<int>(phys >> 2), static_cast<int>(phys & 3u), host))
                wr32(rdram, rec + 0x100u, 0u); // nothing there: phase 0, status 0xFF, the old buffer
            else
            {
                if (rd32(rdram, rec + 0x100u) != kPhaseReady)
                {
                    // what 0x155680's handshake leaves: actuator align 0,1,FF,FF,FF,FF and actuator values cleared
                    static const uint8_t kAlign[6] = {0x00, 0x01, 0xFF, 0xFF, 0xFF, 0xFF};
                    std::memcpy(at(rdram, rec + 0x104u), kAlign, 6);
                    std::memset(at(rdram, rec + 0x10Au), 0, 6);
                    wr32(rdram, rec + 0x100u, kPhaseReady);
                }
                std::memcpy(b, host, 32);
            }
            // 0x155250..: the game's own code from here
            if ((b[1] >> 4) != 7u)
                b[4] = b[5] = b[6] = b[7] = 0x80u; // not an analog pad: sticks centred
            if (b[1] != 0x79u)
            {
                // no pressure data: 0xFF / 0 from the digital buttons (R L U D, then Tri O X Sq as bits 12-15)
                const uint16_t pressed = static_cast<uint16_t>(~(b[2] | (b[3] << 8)));
                static const uint8_t kBit[8] = {5, 7, 4, 6, 12, 13, 14, 15};
                for (int i = 0; i < 8; ++i)
                    b[8 + i] = (pressed >> kBit[i]) & 1u ? 0xFFu : 0u;
            }
            uint8_t *o = at(rdram, out);
            o[18] = b[0];
            o[0] = b[2];
            o[1] = b[3];
            std::memcpy(o + 2, b + 4, 4);   // sticks
            std::memcpy(o + 6, b + 8, 12);  // pressures
            ctx->pc = GPR_U32(ctx, 31);
        }

        // 0x155510: the multitap's controller ports opened (libmtap is the runtime's, pes6_mtap.cpp), then the records,
        // the slot mask and the phases cleared; nothing of libpad to open.
        void padInit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint64_t a0 = GPR_U64(ctx, 4);
            for (uint32_t port = 0; port < 2; ++port)
            {
                SET_GPR_U32(ctx, 4, port);
                ps2_stubs::sceMtapPortOpen(rdram, ctx, runtime);
            }
            SET_GPR_U64(ctx, 4, a0);
            std::memset(at(rdram, kRecords), 0, 8u * kRecordSize);
            std::memset(at(rdram, kSlotMask), 0, 2);
            ctx->pc = GPR_U32(ctx, 31);
        }

        // 0x155680: never reached (only 0x1551D0 calls it); kept as a no-op so a stray call cannot run libpad.
        void padSetup(uint8_t *, R5900Context *ctx, PS2Runtime *) { ctx->pc = GPR_U32(ctx, 31); }
    }

    void installPadNative(PS2Runtime &runtime)
    {
        const char *e = std::getenv("PES6_PAD_NATIVE");
        if (!e || !*e || std::strcmp(e, "0") == 0)
            return;
        runtime.replaceFunction(0x00155510u, padInit);
        runtime.replaceFunction(0x001551D0u, padRead);
        runtime.replaceFunction(0x00155680u, padSetup);
        std::cerr << "[pes6] PES6_PAD_NATIVE: the game's pad layer (0x155510 init, 0x1551D0 read, 0x155680 setup) "
                     "reads the host directly, libpad not used" << std::endl;
    }
}
