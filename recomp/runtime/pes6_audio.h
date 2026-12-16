// Host audio output for the emulated SPU2 (recomp/runtime/pes6_audio.cpp).
#pragma once

#include <cstddef>
#include <cstdint>

namespace pes6
{
    // Connects the SPU2 output (48 kHz stereo, paced by guest time) to:
    //  - the speakers, in the window build (raylib audio stream, with a small elastic buffer), and/or
    //  - a WAV file, with PS2X_WAV_OUT=<path> (exact guest-time samples, no adjustment; the header is kept valid
    //    while running, so a killed run still leaves a playable file).
    // PS2X_AUDIO_LATENCY_MS (20..1000, default 100 PAL / 180 NTSC) sets the speaker buffer, PS2X_AUDIO_VOLUME (0..1) the volume.
    // PS2X_AUDIO=0 turns the SPU2 off entirely (silent, as before). Call after PS2Runtime::initialize().
    unsigned audioLatencyMs(); // the movie clock uses the same lead as the speaker ring
    void installAudio();
    void shutdownAudio(); // stops the stream and finalises the WAV file
    // PES6_LOAD_TURBO: while on, the SPU2 output does not reach the speakers (guest time runs fast); the WAV keeps it
    void setAudioMuted(bool muted);
    // PES6_AUDIO_CRI=native (pes6_audio_cri.cpp): a function that adds its samples to each SPU2 block (game thread)
    using AudioMixer = void (*)(int16_t *stereo, size_t frames);
    void setAudioMixer(AudioMixer mixer);
}
