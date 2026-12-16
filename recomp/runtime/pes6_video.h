#pragma once

// EeScheduler.cpp. SetGsCrt selects the base rate independently of the
// temporary loading override. The same rate drives the camera and mixer.
bool ps2xVideo60Hz();

namespace pes6
{
    inline unsigned videoHz() { return ps2xVideo60Hz() ? 60u : 50u; }
}
