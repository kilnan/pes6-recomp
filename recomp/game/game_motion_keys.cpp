// Animation movement keys (0x936BC0). Share the guest frame and integer
// arithmetic helpers with the original h1 translation unit.
#include "game_h1.cpp"

#include <algorithm>
#include <array>

namespace pes6::rewrite
{
    namespace
    {
        using game::MatchPlayer;
        constexpr unsigned kMotion = offsetof(MatchPlayer, info), kSpeed = offsetof(MatchPlayer, speed);
        constexpr unsigned kFacing = offsetof(MatchPlayer, heading), kTravel = offsetof(MatchPlayer, moveDir);
        constexpr unsigned kSpeedScale = 0x20, kTravelCopy = 0x42;
        constexpr unsigned kDescriptor = 0x04, kMirror = 0x2D, kClip = 0x30, kFrame = 0x38;
        constexpr unsigned kWindowEnd = 0x08, kClipLengths = 0x2FD8;

        struct MotionKeys
        {
            Guest &g;
            R5900Context *c;
            Regs r;
            uint32_t player;

            uint32_t motion() const { return g.read<uint32_t>(player + kMotion); }
            uint16_t clip(uint32_t record) const { return g.read<uint16_t>(record + kClip); }
            uint32_t clockTable() const { return g.read<uint32_t>(r.u32(gp) - 32420); }

            bool call(uint32_t target, uint32_t site) const
            {
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(target, site);
            }

            bool back(uint32_t site, uint32_t resumePc) const
            {
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.backEdge(resumePc);
            }

            // The lengths table stores frames, with two frames per packed key.
            // The parity test leaves the signed remainder and the last predicate
            // in the original scratch registers.
            bool betweenKeys(uint16_t clipId, int32_t frameIndex, int scratch)
            {
                const auto length = g.read<uint32_t>(clockTable() + kClipLengths + 4 * clipId);
                const auto lastPair = int32_t(length - 2);
                r.s32(scratch, lastPair);
                r.u64(at, frameIndex < lastPair);
                if (frameIndex >= lastPair) return false;
                const int parity = frameIndex % 2;
                r.s32(a0, parity);
                r.s32(scratch, 1);
                return parity == 1;
            }

            bool sampleAngle(uint32_t key, uint16_t clipId, int32_t frameIndex)
            {
                const auto angleByte = g.read<uint8_t>(key);
                const auto angle = uint16_t(angleByte << 8);
                r.u64(a1, angleByte);
                r.s32(a0, angle);
                r.u64(s1, angle);
                if (!betweenKeys(clipId, frameIndex, v1) || !r(s3)) return true;

                const auto nextAngle = uint16_t(g.read<uint8_t>(key + 2) << 8);
                r.s32(v0, nextAngle);
                r.u64(a0, angle);
                r.u64(a1, nextAngle);
                r.u64(s7, nextAngle);
                if (!call(0x9B3070, 0x936C9C)) return false;

                const auto halfGap = uint16_t(r(v0)) >> 1;
                r.s32(v0, halfGap);
                r.u64(a0, nextAngle);
                r.u64(a1, angle);
                r.u64(a2, halfGap);
                if (!call(0x9B32D0, 0x936CB4)) return false;
                r.u64(s1, uint16_t(r(v0)));
                return true;
            }

            bool steer()
            {
                const auto mode = r(s3);
                if (!mode) return true;
                const bool mirror = g.read<uint8_t>(motion() + kMirror) != 0;
                const auto angle = uint16_t(r(s1));
                const auto travel = g.read<uint16_t>(player + kTravel);
                const auto facing = g.read<uint16_t>(player + kFacing);
                uint16_t nextTravel = travel;

                if (mode == 255)
                {
                    // This mode steers the body toward a heading relative to travel.
                    const int target = mirror ? travel + angle : travel - angle;
                    r.s32(v0, target);
                    r.u64(v1, travel);
                    r.u64(a0, uint16_t(target));
                    r.u64(a1, facing);
                    r.s32(a2, 3072);
                    if (!call(0x9B3220, mirror ? 0x936D30 : 0x936D0C)) return false;
                    g.write<uint16_t>(player + kFacing, uint16_t(r(v0)));
                }
                else if (mode == 128)
                {
                    const auto correction = uint16_t(angle - r.u32(s6));
                    nextTravel = uint16_t(mirror ? travel - correction : travel + correction);
                    r.u64(a0, correction);
                    g.write<uint16_t>(player + kTravel, nextTravel);
                }
                else
                {
                    nextTravel = uint16_t(mirror ? facing - angle : facing + angle);
                    r.u64(a0, facing);
                    g.write<uint16_t>(player + kTravel, nextTravel);
                }
                r.u64(v1, nextTravel);
                g.write<uint16_t>(player + kTravelCopy, nextTravel);
                return true;
            }

            // When the next key is sampled, the averaging truncates toward zero.
            // The EE multiplies into HI/LO and uses the signed low word.
            bool readSpeed(uint32_t key, int32_t frameIndex)
            {
                const auto speedByte = g.read<uint8_t>(key + 1);
                if (speedByte)
                {
                    const auto scale = g.read<int32_t>(player + kSpeedScale);
                    r.s32(a1, scale);
                    product(c, v1, int64_t(scale) * (speedByte + 1));
                    r.s32(v0, r.i32(v1) / 256);

                    const auto clipId = clip(motion());
                    r.s32(a0, 4 * clipId);
                    if (betweenKeys(clipId, frameIndex, v1))
                    {
                        const auto nextByte = g.read<uint8_t>(key + 3);
                        int32_t nextSpeed = 0;
                        if (nextByte)
                        {
                            product(c, v1, int64_t(scale) * (nextByte + 1));
                            nextSpeed = r.i32(v1) / 256;
                        }
                        const auto sum = r.u32(v0) + uint32_t(nextSpeed);
                        r.s32(a0, nextSpeed);
                        r.s32(v0, int32_t(sum) / 2);
                    }
                }
                else
                {
                    r.u64(v0, 0);
                    if (back(0x937134, 0x936E7C)) return false;
                }

                // The original narrows the sample to signed 24 bits by shifting
                // it through the high word. The low word also survives in v1.
                const auto shifted = int32_t(r.u32(v0) << 8);
                r.s32(v1, shifted);
                if (shifted < 0) r.s32(v0, shifted + 255);
                r.s32(s0, shifted / 256);

                if (r(s5))
                {
                    const auto speed = g.read<int32_t>(player + kSpeed);
                    const auto blend = r.u32(s5);
                    product(c, v0, int64_t(speed) * int32_t(10u - blend));
                    multiplyAddUnsigned(c, v1, r.u32(s0), blend);
                    product(c, 0, int64_t(0x66666667) * r.i32(v1));
                    const auto sign = r.u32(v1) >> 31;
                    const auto quotient = int32_t(c->hi) >> 2;
                    r.s32(v1, sign);
                    r.s32(v0, quotient);
                    r.s32(s0, quotient + sign);
                }
                return true;
            }

            // A sequence can accept its sampled speed immediately, impose a
            // tighter step, or accept it while still inside the clip's window.
            bool applySpeed()
            {
                constexpr std::array directBanks{22, 24, 6, 8, 18, 27, 26, 25, 7, 21};
                constexpr std::array windowClips{201, 12, 10, 212, 210, 137, 71, 68, 64, 76, 74, 267, 77, 28};
                const auto record = motion();
                r.s32(v0, record);
                r.u64(a0, clip(record));
                r.s32(s1, 1024);
                if (!call(0xBC03A0, 0x936ED8)) return false;

                const auto bank = r(v0);
                const bool direct = std::ranges::find(directBanks, bank) != directBanks.end();
                r.s32(v1, direct ? bank : directBanks.back());
                if (direct)
                {
                    g.write<uint32_t>(player + kSpeed, r.u32(s0));
                    return true;
                }

                const auto current = motion();
                const auto clipId = clip(current);
                r.s32(v1, current);
                r.u64(a0, clipId);
                switch (clipId)
                {
                case 915: case 706:
                    r.s32(a1, clipId);
                    break;
                case 928: case 927: case 193: case 420:
                    r.s32(a1, clipId);
                    r.s32(s1, 512);
                    break;
                default:
                {
                    const bool fixedWindow = std::ranges::find(windowClips, clipId) != windowClips.end();
                    r.s32(a1, fixedWindow ? clipId : windowClips.back());
                    if (!fixedWindow && !call(0xA08020, 0x937090)) return false;
                    if (fixedWindow || r(v0))
                    {
                        const auto windowRecord = fixedWindow ? current : motion();
                        const auto descriptor = g.read<uint32_t>(windowRecord + kDescriptor);
                        const int end = 2 * g.read<uint16_t>(descriptor + kWindowEnd);
                        r.s32(a0, fixedWindow ? descriptor : windowRecord);
                        r.s32(v1, end);
                        c->f[0] = g.read<float>(windowRecord + kFrame);
                        c->f[1] = float(end);
                        if (r.compare(c->f[0] <= c->f[1]))
                        {
                            g.write<uint32_t>(player + kSpeed, r.u32(s0));
                            return true;
                        }
                    }
                    break;
                }
                }

                const auto speed = g.read<int32_t>(player + kSpeed);
                const auto step = ps2::truncToInt(ps2::mul(float(r.i32(s1)), g.read<float>(clockTable())));
                const auto increased = int32_t(uint32_t(speed) + uint32_t(step));
                const auto target = r.i32(s0);
                c->f[1] = float(r.i32(s1));
                c->f[0] = fromBits(uint32_t(step));
                r.s32(a1, speed);
                r.s32(a2, step);
                r.s32(a0, increased);
                r.u64(v1, increased < target);
                if (increased < target)
                {
                    g.write<int32_t>(player + kSpeed, increased);
                    return !back(0x937144, 0x93712C);
                }

                const auto upperLimit = int32_t(uint32_t(target) + uint32_t(step));
                r.s32(v1, upperLimit);
                r.u64(at, upperLimit < speed);
                auto result = target;
                if (upperLimit < speed)
                {
                    result = int32_t(uint32_t(speed) - uint32_t(step));
                    r.s32(v1, result);
                }
                g.write<int32_t>(player + kSpeed, result);
                return true;
            }

            bool update()
            {
                r.u64(s4, r(a0));
                r.u64(s3, r(a1));
                r.u64(s8, r(a2));
                r.u64(s6, r(a3));
                r.u64(s5, r(t0));
                const auto firstRecord = motion();
                r.s32(v0, firstRecord);
                r.u64(a0, clip(firstRecord));
                if (!call(0x208330, 0x936C04)) return false;

                const auto record = motion();
                const auto frameIndex = ps2::truncToInt(g.read<float>(record + kFrame));
                const auto key = r.u32(v0) + uint32_t(frameIndex / 2 * 2);
                c->f[0] = fromBits(uint32_t(frameIndex));
                r.s32(s2, frameIndex);
                r.s32(s0, key);
                if (!sampleAngle(key, clip(record), frameIndex) || !steer()) return false;
                return !r(s8) || (readSpeed(key, frameIndex) && applySpeed());
            }
        };

        // Sample the clip's angle and speed keys and apply the requested movement mode.
        Result sampleMovementKeys(Guest &g)
        {
            const auto player = g.reg(a0);
            if (!Guest::isPlainRam(player, 0x48)) return Result::Declined;
            Frame frame{g, 160, 144, 9, 0};
            if (!frame.enter()) return Result::Declined;
            if (!MotionKeys{g, g.ctx(), Regs{g.ctx()}, player}.update()) return Result::Resumed;
            return frame.restoreAndReturn(0x937174);
        }
    }

    void addMotionKeyRewrites()
    {
        Rewrite rewrite{"Pes6Player_SampleMotionMovement", "motionkeys", 0x936BC0, sampleMovementKeys,
                        false, 400000, 50000, 4096, 0, {}};
        rewrite.image = "game";
        rewrite.wholeRam = true;
        add(rewrite);
    }
}
