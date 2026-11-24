// Multitap for SLES-54203: the game's libmtap (EE side of MTAPMAN.IRX, one SIF RPC server 0x80000900 with function
// numbers) is answered by the runtime's libmtap HLE (Kernel/Stubs/Pad.cpp), like libpad already is. Addresses were
// identified in the resident ELF by the RPC function number each one sends (static analysis, session 41):
//   0x154CB8 sceMtapInit           binds 0x80000900, checks the module version (function 5, wants 0x31x)
//   0x154DD8 sceMtapPortOpen(port)  function 1      (called for ports 0 and 1 at 0x155568/0x155588)
//   0x154E48 sceMtapPortClose(port) function 2
//   0x154F98 sceMtapGetConnection(port) function 3  (0x155140: per port, 1 -> pads 0xF<<(4*port), else 1<<(4*port))
// Without a multitap the game reads port 1 and port 2 slot A only (its 8 pad records at 0x50D8C0, 320 bytes each,
// index port*4+slot; controller order 0,4,1,2,3,5,6,7 from the table at 0x3C73A0).
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "Stubs/Pad.h"

#include <iostream>

namespace pes6
{
    namespace
    {
        template <void (*Fn)(uint8_t *, R5900Context *, PS2Runtime *)>
        void bound(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            ctx->pc = GPR_U32(ctx, 31); // same contract as the SDK thunks in pes6_overrides.cpp
            Fn(rdram, ctx, runtime);
        }
    }

    void installMultitap(PS2Runtime &runtime)
    {
        runtime.replaceFunction(0x00154CB8u, bound<ps2_stubs::sceMtapInit>);
        runtime.replaceFunction(0x00154DD8u, bound<ps2_stubs::sceMtapPortOpen>);
        runtime.replaceFunction(0x00154E48u, bound<ps2_stubs::sceMtapPortClose>);
        runtime.replaceFunction(0x00154F98u, bound<ps2_stubs::sceMtapGetConnection>);
        std::cerr << "[pes6] libmtap (0x154CB8 Init, 0x154DD8 PortOpen, 0x154E48 PortClose, 0x154F98 GetConnection) bound to "
                     "the runtime's multitap (PS2X_MULTITAP)" << std::endl;
    }
}
