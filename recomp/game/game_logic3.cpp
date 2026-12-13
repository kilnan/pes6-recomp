// Match overlay. Movement, animated ball contacts and CPU restart passing options.
// Offsets are hexadecimal. Each call and taken back edge can yield with the live
// guest frame. The labels also identify where the original resumes after a stop.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, t8, t9, gp = 28, spr, s8, ra = 31
        };

        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // Contiguous saves: f20 upward at sp, s0 upward immediately below the saved ra.
        // Restore explicitly only on return. A scheduler stop leaves the frame live.
        struct Frame
        {
            Guest &g;
            uint32_t size, raOffset;
            int saved, floats;

            bool enter() const
            {
                const uint32_t sp = g.sp() - size;
                if ((sp & 15) || !Guest::isPlainRam(sp, size))
                    return false;
                SET_GPR_S32(g.ctx(), spr, int32_t(sp));
                g.write64(sp + raOffset, g.reg64(ra));
                for (int i = saved - 1; i >= 0; --i)
                    g.write128(sp + raOffset - 16 * (saved - i), g.reg128(i == 8 ? s8 : s0 + i));
                for (int i = floats - 1; i >= 0; --i)
                    g.write(sp + 4 * i, g.fpr(20 + i));
                return true;
            }

            Result restoreAndReturn(uint32_t jrPc) const
            {
                auto *c = g.ctx();
                const uint32_t sp = g.sp();
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp + raOffset));
                for (int i = saved - 1; i >= 0; --i)
                    SET_GPR_VEC(c, (i == 8 ? s8 : s0 + i), g.read<__m128i>(sp + raOffset - 16 * (saved - i)));
                for (int i = floats - 1; i >= 0; --i)
                    c->f[20 + i] = g.read<float>(sp + 4 * i);
                SET_GPR_S32(c, spr, int32_t(sp + size));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

        // The caller has already executed the delay slot.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)


        // Products feed both speed scaling and squared distances. Keep both halves
        // even when a motion only uses the rounded high word.
        void product(R5900Context *c, int dest, uint64_t value)
        {
            c->lo = uint64_t(int64_t(int32_t(value)));
            c->hi = uint64_t(int64_t(int32_t(value >> 32)));
            if (dest) SET_GPR_S32(c, dest, int32_t(value));
        }

        void multiply(R5900Context *c, int dest, int lhs, int rhs)
        {
            product(c, dest, int64_t(GPR_S32(c, lhs)) * GPR_S32(c, rhs));
        }

        void divide(R5900Context *c, int32_t value, int32_t divisor)
        {
            if (divisor == 0)
            {
                c->lo = value < 0 ? 1 : ~uint64_t(0);
                c->hi = int64_t(value);
                return;
            }
            c->lo = int64_t(int32_t(int64_t(value) / divisor));
            c->hi = int64_t(value) % divisor;
        }

        using Player = game::MatchPlayer;
        constexpr uint32_t desiredSpeed = 0x20, turnStep = 0x38, subAction = 0x18;
        constexpr uint32_t desiredTravel = 0x2C, brakingTurn = 0x2E, speedAdjustment = 0x5C, movementMode = 0x66;
        constexpr uint32_t ballRange = 0x114, playerBearings = 0x128, playerDistances = 0x158;
        constexpr uint32_t restartWeight = 0x202, restartMode = 0x20C;
        constexpr uint32_t motionId = 0x30, motionFrame = 0x38, motionRate = 0x28;
        constexpr uint32_t fnApproachMotionSpeed = 0xAFB490;
        constexpr uint32_t fnRescaleAbility = 0x288670;
        constexpr uint32_t fnMinSigned = 0xA13E50;
        constexpr uint32_t fnMaxSigned = 0xA1FE80;
        constexpr uint32_t fnHeadingDistance = 0x9B3070;
        constexpr uint32_t fnCoarseHeadingDistance = 0x9B30B0;
        constexpr uint32_t fnTurnAtTickRate = 0x9B3220;
        constexpr uint32_t fnAngleTo = 0x9B3480;
        constexpr uint32_t fnTurnToward = 0x9B32D0;
        constexpr uint32_t fnBearing = 0x9B34C0;
        constexpr uint32_t fnSampleMotion = 0x936BC0;
        constexpr uint32_t fnLookupMotion = 0x208330;
        constexpr uint32_t fnChance = 0xBBB780;
        constexpr uint32_t fnRandomBelow = 0xBBB8C0;
        constexpr uint32_t fnSineOffset = 0xBBB990;
        constexpr uint32_t fnCosineOffset = 0xBBB9C0;
        constexpr uint32_t fnSquareRoot = 0x1CD9E0;
        constexpr uint32_t fnOpponentKeeper = 0xAFBA70;
        constexpr uint32_t fnOwnKeeper = 0xAFBAB0;
        constexpr uint32_t fnOnPitch = 0xBDB8B0;
        constexpr uint32_t fnLerpPercent = 0x9835C0;
        constexpr uint32_t fnContactAdjustment = 0x9C0220;
        constexpr uint32_t fnTransformContactPoint = 0x27CF60;
        constexpr uint32_t fnBoneWorldPosition = 0x27D0B0;
        constexpr uint32_t fnDeepInOwnHalf = 0x98F620;

        // The clip sets the speed scale (+0A) and a half-rate frame marker (+08).
        // s3 starts as twice this marker and is reused for speed in extended clips.
        // f20 is the tick interval divided by the animation rate.
        Result applyMotionMovement(Guest &g)
        {
            const Frame frame{g, 0x80, 0x70, 6, 1};
            if (!frame.enter()) return Result::Declined;
            auto *c = g.ctx();
            auto &f = c->f;
            Regs r{c};
            bool taken;
            constexpr int player = s2, keyFrame = s4, interpolateKeys = s0, sampleMode = s1, angleOffset = s5;
            auto playerAddr = [&] { return r.u32(player); };
            r.u64(player, r(a0));
            uint32_t motion;
            r.s32(v1, g.read<uint32_t>(r.u32(a0) + offsetof(Player, info)));
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32420));
            f[0] = g.read<float>(r.u32(v1) + motionRate);
            r.s32(a0, g.read<uint16_t>(r.u32(v1) + motionId));
            f[1] = g.read<float>(r.u32(v0));
            f[20] = g.fdiv(f[1], f[0]);
            PES6_CALL(fnLookupMotion, 0x930288);
            r.s32(t5, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(interpolateKeys, 1);
            r.u64(angleOffset, 0);
            r.u64(sampleMode, 0);
            f[1] = g.read<float>(r.u32(t5) + motionFrame);
            r.s32(t4, g.read<uint32_t>(r.u32(t5) + 4));
            r.s32(a0, g.read<uint16_t>(r.u32(t5) + motionId));
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[1]));
            r.s32(v1, g.read<uint16_t>(r.u32(t4) + 8));
            r.u64(at, r.s(a0) < 1434);
            r.s32(keyFrame, std::bit_cast<uint32_t>(f[0]));
            taken = r(at) == 0;
            r.s32(s3, r.u32(v1) << 1);
            if (taken) goto extendedMotion;
            r.s32(v1, 447);
            taken = r(a0) == r(v1);
            r.s32(a1, g.read<uint16_t>(r.u32(t4) + 0xA));
            if (taken) goto finishMotion;

            // The comparisons reuse different scratch registers. A hit leaves its ID
            // in that register, a miss leaves the last ID of the group for later rules.
            motion = r.u32(a0);
            switch (motion)
            {
                case 543: case 544: case 545: case 546: case 547:
                    r.s32(v1, motion); goto checkActionFrame;
                case 738:
                    r.s32(v1, motion); goto motion_5C7C;
                case 387: case 390: case 507: case 742: case 743: case 744: case 745:
                    r.s32(v1, motion); goto motion_5C74;
                case 54: case 56:
                    r.s32(v1, motion); goto motion_5C60;
                case 57:
                    r.s32(v1, motion); goto motion_5C4C;
                case 458: case 644: case 905:
                    r.s32(v1, motion); goto motion_5C14;
                case 280: case 412: case 415: case 416: case 902: case 903: case 904: case 906:
                case 907: case 921:
                    r.s32(v1, motion); goto motion_5C0C;
                case 399: case 449: case 515: case 563: case 774: case 776: case 778:
                    r.s32(v1, motion); goto motion_5BF0;
                case 773: case 777: case 779:
                    r.s32(v1, motion); goto motion_5BBC;
                case 775:
                    r.s32(v1, motion); goto motion_5BAC;
                default: r.s32(v1, 775); break;
            }
            r.s32(a3, 180);
            if (motion == 180) goto motion_5B98;
            switch (motion)
            {
                case 179: case 181: case 577: case 578:
                    r.s32(v1, motion); goto motion_5B98;
                case 653: case 654: case 670: case 671: case 672: case 673: case 674: case 675:
                case 676: case 677: case 678: case 679: case 680: case 681:
                    r.s32(v1, motion); goto motion_5B90;
                default: r.s32(v1, 653); break;
            }
            r.s32(t3, 512);
            if (motion == 512) goto motion_5B88;
            switch (motion)
            {
                case 508: case 509: case 645: case 646:
                    r.s32(v1, motion); goto motion_5B88;
                case 728:
                    r.s32(v1, motion); goto motion_5B70;
                case 729: case 730:
                    r.s32(v1, motion); goto motion_5B50;
                case 731: case 732:
                    r.s32(v1, motion); goto motion_5B3C;
                case 725: case 726: case 727: case 733: case 734:
                    r.s32(v1, motion); goto motion_5B28;
                case 132: case 154: case 155: case 156: case 163:
                    r.s32(v1, motion); goto motion_5AD0;
                case 264: case 265:
                    r.s32(v1, motion); goto motion_5AC8;
                case 6: case 541: case 542:
                    r.s32(v1, motion); goto motion_5AB4;
                default: r.s32(v1, 542); break;
            }
            r.s32(a2, 8);
            if (motion == 8) goto motion_5A4C;
            r.s32(v1, 7);
            if (motion == 7) goto motion_5A4C;
            r.s32(t2, 5);
            if (motion == 5) goto motion_59FC;
            r.s32(v1, 4);
            if (motion == 4) goto motion_59AC;
            switch (motion)
            {
                case 112: case 113: case 114: case 115:
                    r.s32(t0, motion); goto motion_59A4;
                case 756:
                    r.s32(t0, motion); goto motion_5954;
                case 116: case 117: case 271: case 272: case 273:
                    r.s32(t0, motion); goto motion_5940;
                case 425:
                    r.s32(t0, motion); goto motion_58F8;
                case 428:
                    r.s32(t0, motion); goto motion_58AC;
                case 426:
                    r.s32(t0, motion); goto motion_588C;
                case 605:
                    r.s32(t0, motion); goto motion_5868;
                case 429:
                    r.s32(t0, motion); goto motion_57FC;
                case 427:
                    r.s32(t0, motion); goto motion_5794;
                case 479:
                    r.s32(t0, motion); goto motion_5774;
                case 430:
                    r.s32(t0, motion); goto motion_5764;
                case 410:
                    r.s32(t0, motion); goto motion_5744;
                case 753:
                    r.s32(t0, motion); goto motion_572C;
                case 751: case 763: case 765:
                    r.s32(t0, motion); goto motion_5720;
                case 769:
                    r.s32(t0, motion); goto motion_56AC;
                case 448: case 556: case 750:
                    r.s32(t0, motion); goto motion_5698;
                case 768:
                    r.s32(t0, motion); goto motion_5644;
                case 366: case 762:
                    r.s32(t0, motion); goto motion_5630;
                case 760:
                    r.s32(t0, motion); goto motion_5628;
                case 368:
                    r.s32(t0, motion); goto motion_5614;
                case 927: case 928:
                    r.s32(t0, motion); goto motion_5600;
                case 278: case 409:
                    r.s32(t0, motion); goto motion_55A0;
                default: r.s32(t0, 409); break;
            }
            r.s32(t1, 256);
            if (motion == 256) goto motion_55A0;
            switch (motion)
            {
                case 237: case 253: case 255:
                    r.s32(t0, motion); goto motion_55A0;
                case 263: case 275: case 651: case 652: case 668:
                    r.s32(t0, motion); goto motion_558C;
                case 306: case 629: case 630: case 631: case 632: case 638:
                    r.s32(t0, motion); goto motion_5584;
                case 628:
                    r.s32(t0, motion); goto motion_5574;
                case 740: case 746: case 747: case 748: case 910:
                    r.s32(t0, motion); goto motion_556C;
                case 436: case 439: case 440: case 633: case 635: case 636: case 637: case 770:
                case 827: case 888:
                    r.s32(t0, motion); goto motion_554C;
                case 593:
                    r.s32(t0, motion); goto motion_5504;
                case 591:
                    r.s32(t0, motion); goto motion_54E4;
                case 388:
                    r.s32(t0, motion); goto motion_54D0;
                case 293:
                    r.s32(t0, motion); goto motion_54B8;
                case 298: case 365:
                    r.s32(t0, motion); goto motion_5470;
                case 386: case 682: case 922:
                    r.s32(t0, motion); goto applyKeys;
                case 381:
                    r.s32(t0, motion); goto motion_5428;
                case 588:
                    r.s32(t0, motion); goto motion_5404;
                case 44: case 80: case 498: case 559: case 560: case 721: case 923:
                    r.s32(t0, motion); goto motion_53B0;
                case 557:
                    r.s32(t0, motion); goto motion_53AC;
                case 459:
                    r.s32(t0, motion); goto motion_538C;
                case 595:
                    r.s32(t0, motion); goto motion_534C;
                case 596:
                    r.s32(t0, motion); goto motion_5338;
                case 925:
                    r.s32(t0, motion); goto motion_5320;
                case 916:
                    r.s32(t0, motion); goto motion_530C;
                case 917:
                    r.s32(t0, motion); goto motion_52F8;
                case 920:
                    r.s32(t0, motion); goto motion_52E4;
                case 358:
                    r.s32(t0, motion); goto motion_52DC;
                case 382: case 383:
                    r.s32(t0, motion); goto motion_52C8;
                case 460:
                    r.s32(t0, motion); goto motion_52B4;
                case 380: case 391: case 393:
                    r.s32(t0, motion); goto motion_52A0;
                case 389:
                    r.s32(t0, motion); goto motion_528C;
                case 919:
                    r.s32(t0, motion); goto motion_5278;
                case 609:
                    r.s32(t0, motion); goto motion_5210;
                case 608: case 942: case 943:
                    r.s32(t0, motion); goto motion_51FC;
                case 413: case 603: case 655: case 658: case 822: case 893: case 939:
                    r.s32(t0, motion); goto motion_51DC;
                case 434: case 940:
                    r.s32(t0, motion); goto motion_51C8;
                case 647:
                    r.s32(t0, motion); goto motion_5184;
                case 649:
                    r.s32(t0, motion); goto motion_5128;
                default: r.s32(t0, 649); break;
            }
            switch (motion)
            {
                case 648:
                    r.s32(a3, motion); goto motion_50DC;
                case 661:
                    r.s32(a3, motion); goto motion_5058;
                case 660:
                    r.s32(a3, motion); goto motion_500C;
                case 665: case 669:
                    r.s32(a3, motion); goto motion_4FB0;
                case 385:
                    r.s32(a3, motion); goto motion_4F60;
                case 384:
                    r.s32(a3, motion); goto motion_4F58;
                case 329: case 330: case 335: case 336: case 337: case 338: case 343:
                    r.s32(a3, motion); goto motion_4F44;
                case 334:
                    r.s32(a3, motion); goto motion_4F3C;
                case 432:
                    r.s32(a3, motion); goto motion_4F34;
                case 352:
                    r.s32(a3, motion); goto motion_4F2C;
                case 351:
                    r.s32(a3, motion); goto motion_4EE4;
                case 78: case 370: case 377: case 441: case 590:
                    r.s32(a3, motion); goto motion_4ED0;
                case 291:
                    r.s32(a3, motion); goto motion_4EBC;
                case 345: case 346: case 347: case 348: case 349: case 350: case 500: case 501:
                case 601: case 944: case 945:
                    r.s32(a3, motion); goto motion_4EA8;
                case 948: case 949: case 950: case 951: case 952: case 953: case 954: case 956:
                case 957:
                    r.s32(a3, motion); goto motion_4E54;
                case 955:
                    r.s32(a3, motion); goto motion_4E28;
                case 958: case 959: case 960: case 961: case 962:
                    r.s32(a3, motion); goto motion_4DCC;
                case 946: case 947:
                    r.s32(a3, motion); goto motion_4DB8;
                case 984:
                    r.s32(a3, motion); goto motion_4DB0;
                case 284: case 979:
                    r.s32(a3, motion); goto motion_4D9C;
                case 353: case 602: case 941: case 980:
                    r.s32(a3, motion); goto motion_4D44;
                case 617:
                    r.s32(a3, motion); goto motion_4D0C;
                case 610:
                    r.s32(a3, motion); goto motion_4CF8;
                case 376:
                    r.s32(a3, motion); goto motion_4CE4;
                case 437: case 611: case 612:
                    r.s32(a3, motion); goto motion_4CD0;
                case 983:
                    r.s32(a3, motion); goto motion_4C88;
                case 982:
                    r.s32(a3, motion); goto motion_4C44;
                case 269:
                    r.s32(a3, motion); goto motion_4C30;
                case 266: case 270: case 462: case 506:
                    r.s32(a3, motion); goto motion_4C1C;
                case 607: case 640:
                    r.s32(a3, motion); goto motion_4BD4;
                case 606: case 639:
                    r.s32(a3, motion); goto motion_4BCC;
                case 167:
                    r.s32(a3, motion); goto motion_4BB4;
                case 767:
                    r.s32(a3, motion); goto motion_4BA0;
                case 72: case 169: case 170: case 171: case 172: case 173: case 174: case 175:
                case 176: case 177: case 178: case 561: case 572: case 573: case 574: case 575:
                case 576:
                    r.s32(a3, motion); goto motion_4B8C;
                case 465:
                    r.s32(a3, motion); goto motion_4B88;
                default: r.s32(a3, 465); break;
            }
            switch (motion)
            {
                case 119: case 130: case 144: case 151: case 152:
                    r.s32(v1, motion); goto motion_4B74;
                case 158: case 159: case 160: case 161: case 162: case 164: case 165: case 166:
                case 168: case 243: case 364:
                    r.s32(v1, motion); goto motion_4B5C;
                default: r.s32(v1, 158); break;
            }
            r.s32(t0, 157);
            if (motion == 157) goto motion_4B5C;
            r.s32(v1, 127);
            if (motion == 127) goto motion_4B54;
            r.s32(a3, 128);
            if (motion == 128) goto motion_4B54;
            switch (motion)
            {
                case 126:
                    r.s32(v1, motion); goto motion_4B54;
                case 145: case 147:
                    r.s32(v1, motion); goto motion_4B4C;
                case 120: case 122: case 123:
                    r.s32(v1, motion); goto motion_4B38;
                case 124: case 125: case 142: case 149: case 150: case 400: case 570:
                    r.s32(v1, motion); goto motion_4B24;
                case 136: case 138: case 139: case 362: case 450:
                    r.s32(v1, motion); goto motion_4B1C;
                case 121: case 140: case 141: case 143: case 470: case 571: case 613:
                    r.s32(v1, motion); goto motion_4B08;
                case 133: case 134: case 135:
                    r.s32(v1, motion); goto motion_4AF4;
                case 192:
                    r.s32(v1, motion); goto motion_4ABC;
                case 200:
                    r.s32(v1, motion); goto motion_4AB0;
                case 897: case 898: case 899: case 900:
                    r.s32(v1, motion); goto motion_4AA8;
                case 686: case 688:
                    r.s32(v1, motion); goto motion_4A68;
                case 305: case 517:
                    r.s32(v1, motion); goto motion_4A0C;
                case 360: case 396: case 442: case 443: case 444: case 445: case 446: case 516:
                case 683: case 684: case 685: case 687:
                    r.s32(v1, motion); goto motion_49F8;
                case 9:
                    r.s32(v1, motion); goto motion_49A8;
                case 36: case 408:
                    r.s32(v1, motion); goto motion_49A0;
                case 10: case 12: case 13: case 14: case 15: case 201: case 202: case 418:
                case 551: case 580: case 712: case 757:
                    r.s32(v1, motion); goto motion_498C;
                case 209: case 210: case 238: case 239: case 244: case 246: case 251: case 587:
                    r.s32(v1, motion); goto motion_4978;
                case 240: case 241: case 247: case 403:
                    r.s32(v1, motion); goto motion_4964;
                case 258: case 395: case 397: case 405:
                    r.s32(v1, motion); goto motion_4950;
                case 249:
                    r.s32(v1, motion); goto motion_4940;
                case 248: case 581: case 582: case 583: case 691:
                    r.s32(v1, motion); goto motion_492C;
                case 934:
                    r.s32(v1, motion); goto motion_4908;
                case 234: case 235: case 261: case 262: case 304:
                    r.s32(v1, motion); goto motion_4900;
                case 227:
                    r.s32(v1, motion); goto motion_48E8;
                case 213: case 215: case 220: case 222: case 597: case 929: case 935:
                    r.s32(v1, motion); goto motion_48D4;
                case 584: case 585:
                    r.s32(v1, motion); goto motion_48B8;
                case 37: case 203: case 204: case 206: case 207: case 208: case 211: case 212:
                case 214: case 216: case 217: case 219: case 223: case 224: case 225: case 226:
                case 228: case 230: case 231: case 232: case 236: case 245: case 250: case 252:
                case 548: case 549: case 550: case 586:
                    r.s32(v1, motion); goto motion_48A4;
                case 260: case 722:
                    r.s32(v1, motion); goto motion_4890;
                case 205: case 218: case 221: case 233: case 259:
                    r.s32(v1, motion); goto motion_487C;
                case 28: case 552:
                    r.s32(v1, motion); goto motion_4868;
                case 58:
                    r.s32(v1, motion); goto motion_4858;
                case 62: case 66:
                    r.s32(v1, motion); goto motion_4844;
                case 64: case 68: case 71: case 137:
                    r.s32(v1, motion); goto motion_4830;
                case 31: case 32: case 75: case 564:
                    r.s32(v1, motion); goto motion_481C;
                default: r.s32(v1, 32); break;
            }
            switch (motion)
            {
                case 81: case 82:
                    r.s32(t6, motion); goto motion_481C;
                case 61: case 65: case 85: case 86: case 87: case 98: case 565:
                    r.s32(t6, motion); goto motion_4758;
                case 94:
                    r.s32(t6, motion); goto motion_4698;
                case 69: case 91: case 92: case 95:
                    r.s32(t6, motion); goto motion_4608;
                case 59:
                    r.s32(t6, motion); goto motion_45C0;
                case 96:
                    r.s32(t6, motion); goto motion_4528;
                case 93:
                    r.s32(t6, motion); goto motion_4514;
                case 90:
                    r.s32(t6, motion); goto motion_44D0;
                case 63: case 67:
                    r.s32(t6, motion); goto motion_4338;
                case 73: case 79:
                    r.s32(t6, motion); goto motion_4270;
                case 53: case 89: case 461:
                    r.s32(t6, motion); goto motion_41AC;
                case 55: case 84: case 88: case 566:
                    r.s32(t6, motion); goto motion_4198;
                case 70:
                    r.s32(t6, motion); goto motion_40D4;
                case 74: case 76: case 77: case 267:
                    r.s32(t6, motion); goto motion_40C0;
                case 737: case 741:
                    r.s32(t6, motion); goto motion_40B8;
                case 60:
                    r.s32(t6, motion); goto motion_4084;
                case 29:
                    r.s32(t6, motion); goto motion_3F5C;
                case 30:
                    r.s32(t6, motion); goto motion_3E64;
                case 553:
                    r.s32(t6, motion); goto motion_3D6C;
                case 568: case 724:
                    r.s32(t6, motion); goto motion_3D64;
                case 657:
                    r.s32(t6, motion); goto motion_3CCC;
                case 99: case 938:
                    r.s32(t6, motion); goto motion_3CB8;
                case 398: case 689: case 690:
                    r.s32(t6, motion); goto motion_3C9C;
                case 706: case 707: case 708:
                    r.s32(t6, motion); goto applyKeys;
                case 356: case 493: case 494: case 495: case 496: case 497:
                    r.s32(t6, motion); goto motion_3C88;
                case 492:
                    r.s32(t6, motion); goto motion_3C78;
                case 783: case 784:
                    r.s32(t6, motion); goto motion_3C64;
                case 483: case 490:
                    r.s32(t6, motion); goto motion_3C50;
                case 374: case 375: case 394: case 463: case 464:
                    r.s32(t6, motion); goto motion_3C3C;
                case 268: case 361: case 475: case 476: case 482: case 485: case 486: case 780:
                case 782: case 785: case 786: case 787:
                    r.s32(t6, motion); goto motion_3C04;
                case 781:
                    r.s32(t6, motion); goto motion_3BEC;
                case 788:
                    r.s32(t6, motion); goto motion_3BD8;
                case 819:
                    r.s32(t6, motion); goto motion_3BA4;
                case 820: case 821: case 871: case 872: case 873: case 875:
                    r.s32(t6, motion); goto motion_3B90;
                case 456: case 793:
                    r.s32(t6, motion); goto motion_3B7C;
                case 823: case 824: case 825: case 826: case 828: case 829: case 830: case 831:
                case 832: case 833: case 834:
                    r.s32(t6, motion); goto motion_3B68;
                case 854: case 856:
                    r.s32(t6, motion); goto motion_3B20;
                case 846: case 851: case 852: case 853: case 855: case 858: case 859: case 860:
                case 861: case 862:
                    r.s32(t6, motion); goto motion_3B0C;
                case 850:
                    r.s32(t6, motion); goto motion_3AFC;
                case 615: case 616:
                    r.s32(t6, motion); goto motion_3A64;
                case 354:
                    r.s32(t6, motion); goto motion_3A10;
                case 48:
                    r.s32(t6, motion); goto motion_39BC;
                case 614:
                    r.s32(t6, motion); goto motion_3968;
                case 866: case 876:
                    r.s32(t6, motion); goto motion_3954;
                case 452: case 453: case 815:
                    r.s32(t6, motion); goto motion_38BC;
                case 791: case 792:
                    r.s32(t6, motion); goto motion_382C;
                case 451: case 804: case 807:
                    r.s32(t6, motion); goto motion_379C;
                case 803:
                    r.s32(t6, motion); goto motion_36EC;
                case 808: case 810:
                    r.s32(t6, motion); goto motion_365C;
                case 809:
                    r.s32(t6, motion); goto motion_35B0;
                case 378: case 805:
                    r.s32(t6, motion); goto motion_3520;
                case 473: case 474:
                    r.s32(t6, motion); goto motion_34F4;
                case 471:
                    r.s32(t6, motion); goto motion_3440;
                case 802: case 812: case 813: case 814:
                    r.s32(t6, motion); goto motion_337C;
                case 836: case 842:
                    r.s32(t6, motion); goto motion_3368;
                case 837:
                    r.s32(t6, motion); goto motion_3344;
                case 47: case 355:
                    r.s32(t6, motion); goto motion_3330;
                case 372: case 839: case 843: case 845:
                    r.s32(t6, motion); goto motion_331C;
                case 457:
                    r.s32(t6, motion); goto motion_3308;
                default: r.s32(t6, 457); break;
            }
            switch (motion)
            {
                case 877: case 886: case 890: case 918:
                    r.s32(t3, motion); goto motion_32F4;
                case 885:
                    r.s32(t3, motion); goto motion_32E0;
                case 286: case 844: case 868:
                    r.s32(t3, motion); goto motion_328C;
                case 371: case 882:
                    r.s32(t3, motion); goto motion_3234;
                case 817:
                    r.s32(t3, motion); goto motion_3224;
                case 816: case 818:
                    r.s32(t3, motion); goto motion_31F4;
                case 841:
                    r.s32(t3, motion); goto motion_31A0;
                case 835:
                    r.s32(t3, motion); goto motion_318C;
                case 933:
                    r.s32(t3, motion); goto motion_3178;
                case 153: case 417: case 797: case 798: case 878:
                    r.s32(t3, motion); goto motion_3124;
                case 800:
                    r.s32(t3, motion); goto motion_3110;
                default: r.s32(t3, 800); break;
            }
            if (motion == 0) goto motion_30FC;
            switch (motion)
            {
                case 454: case 480: case 799: case 801: case 840: case 880:
                    r.s32(t3, motion); goto motion_30FC;
                case 883: case 884:
                    r.s32(t3, motion); goto motion_30E8;
                case 865:
                    r.s32(t3, motion); goto motion_30C8;
                case 864:
                    r.s32(t3, motion); goto motion_30B8;
                case 838:
                    r.s32(t3, motion); goto motion_30B0;
                case 879:
                    r.s32(t3, motion); goto motion_3054;
                case 373: case 869: case 881:
                    r.s32(t3, motion); goto motion_3040;
                case 455: case 867:
                    r.s32(t3, motion); goto motion_3010;
                case 895:
                    r.s32(t3, motion); goto motion_2FFC;
                case 696:
                    r.s32(t3, motion); goto motion_2FF4;
                case 191:
                    r.s32(t3, motion); goto motion_2FF0;
                case 693:
                    r.s32(t3, motion); goto motion_2FB8;
                case 695:
                    r.s32(t3, motion); goto motion_2FA4;
                default: r.s32(t3, 695); break;
            }
            switch (motion)
            {
                case 697:
                    r.s32(v1, motion); goto motion_2F70;
                case 698:
                    r.s32(v1, motion); goto motion_2F5C;
                case 978:
                    r.s32(v1, motion); goto motion_2F54;
                case 420:
                    r.s32(v1, motion); goto motion_2F14;
                case 421:
                    r.s32(v1, motion); goto motion_2EF0;
                case 295: case 303: case 569:
                    r.s32(v1, motion); goto applyKeys;
                case 709:
                    r.s32(v1, motion); goto motion_2ED8;
                case 18:
                    r.s32(v1, motion); goto motion_2EC4;
                case 909:
                    r.s32(v1, motion); goto motion_2EBC;
                case 915:
                    r.s32(v1, motion); goto alignTravel;
                case 714: case 715: case 716: case 717: case 720:
                    r.s32(v1, motion); goto motion_2E8C;
                case 419:
                    r.s32(v1, motion); goto motion_2E68;
                case 1000:
                    r.s32(v1, motion); goto compareTravel;
                case 193:
                    r.s32(v1, motion); goto motion_2E00;
                case 19:
                    r.s32(v1, motion); goto motion_2DEC;
                case 911: case 913: case 914:
                    r.s32(v1, motion); goto motion_2DE4;
                case 290: case 292: case 294:
                    r.s32(v1, motion); goto motion_2DD0;
                case 281:
                    r.s32(v1, motion); goto motion_2DBC;
                case 277: case 279:
                    r.s32(v1, motion); goto motion_2DA4;
                case 700:
                    r.s32(v1, motion); goto motion_2D94;
                case 282:
                    r.s32(v1, motion); goto motion_2D5C;
                case 699:
                    r.s32(v1, motion); goto motion_2D38;
                case 2:
                    r.s32(v1, motion); goto motion_2CE8;
                case 188:
                    r.s32(v1, motion); goto motion_2CD8;
                case 104: case 367:
                    r.s32(v1, motion); goto motion_2CAC;
                case 183:
                    r.s32(v1, motion); goto motion_2CA0;
                default: r.s32(v1, 183); break;
            }
            if (motion == 1) goto motion_2C54;
            switch (motion)
            {
                case 103:
                    r.s32(v1, motion); goto motion_2C04;
                case 108: case 110:
                    r.s32(v1, motion); goto motion_2BFC;
                case 182:
                    r.s32(v1, motion); goto motion_2BE8;
                case 107:
                    r.s32(v1, motion); goto motion_2BAC;
                case 106: case 109:
                    r.s32(v1, motion); goto motion_2B5C;
                case 283:
                    r.s32(v1, motion); goto motion_2ACC;
                case 296:
                    r.s32(v1, motion); goto motion_2A28;
                case 299:
                    r.s32(v1, motion); goto motion_29B8;
                case 285:
                    r.s32(v1, motion); goto motion_2948;
                case 287:
                    r.s32(v1, motion); goto motion_28D8;
                case 555: case 562:
                    r.s32(v1, motion); goto motion_28C8;
                case 704:
                    r.s32(v1, motion); goto motion_28C0;
                case 422:
                    r.s32(v1, motion); goto motion_288C;
                case 908:
                    r.s32(v1, motion); goto motion_2880;
                case 554:
                    r.s32(v1, motion); goto motion_2870;
                case 618: case 619: case 622: case 623: case 626: case 963: case 975:
                    r.s32(v1, motion); goto motion_2854;
                case 276:
                    r.s32(v1, motion); goto motion_2814;
                case 39: case 40: case 41: case 42:
                    r.s32(v1, motion); goto motion_2808;
                case 1032: case 1044: case 1158: case 1159: case 1197: case 1198:
                    r.s32(v1, motion); goto motion_27B8;
                case 710:
                    r.s32(v1, motion); goto applyKeys;
                case 402:
                    r.s32(v1, motion); goto motion_27A4;
                case 3:
                    r.s32(v1, motion); goto motion_2778;
                case 187:
                    r.s32(v1, motion); goto motion_2750;
                case 189:
                    r.s32(v1, motion); goto limitByCondition;
                case 288:
                    r.s32(v1, motion); goto startStride;
                case 184: case 186: case 289:
                    r.s32(v1, motion); goto easeToClip;
                case 185:
                    r.s32(v1, motion); goto clampStride;
                case 307: case 641: case 981: case 999:
                    r.s32(v1, motion); goto useClipSpeed;
                case 642: case 998:
                    r.s32(v1, motion); goto slowStride;
                default: r.s32(v1, 998); break;
            }
            goto unlistedMotion;

        slowStride:
            // Reduce speed to nine tenths when the movement flag is set.
            r.s32(v1, g.read<uint8_t>(playerAddr() + 0x3F));
            if (r(v1) == 0) goto motion_26A4;
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            r.s32(a0, r.u32(a1) << 3);
            r.s32(a0, r.u32(a0) + r.u32(a1));
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 2);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));
            goto finishMotion;

        motion_26A4:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        useClipSpeed:
            // Use the clip's speed scale directly.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        clampStride:
            // Bound the requested speed between 5120 and 6912.
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(a1, 6912);
            PES6_CALL(fnMinSigned, 0x9326B8);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(a1, 5120);
            PES6_CALL(fnMaxSigned, 0x9326C8);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            goto applyKeys;

        easeToClip:
            // Approach the clip's speed over 16 steps.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x9326DC);
            r.u64(a3, r(angleOffset) & 0xFFFF);
            goto sampleKeys;

        startStride:
            // Switch the sampling rule at frame 14.
            r.u64(a0, r(player));
            r.s32(a1, 4096);
            r.s32(a2, 24);
            PES6_CALL(fnApproachMotionSpeed, 0x9326F4);
            r.u64(v0, r.s(keyFrame) < 14);
            if (r(v0) != 0) goto motion_270C;
            r.u64(interpolateKeys, 0);

        motion_270C:
            r.s32(sampleMode, 5);
            goto applyKeys;

        limitByCondition:
            // Reduce the speed ceiling by 12 per point of player +5C.
            r.s32(a1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, 6400);
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(v1, r.u32(a1) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a1));
            r.s32(v1, r.u32(v1) << 2);
            r.s32(a1, r.u32(v0) - r.u32(v1));
            r.u64(at, r.s(a1) < r.s(a0));
            if (r(at) == 0) goto floorStride;
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x932740);
            goto applyKeys;

        motion_2750:
            // Clip 187.
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(a1, 5632);
            PES6_CALL(fnMinSigned, 0x932754);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(a1, 2560);
            PES6_CALL(fnMaxSigned, 0x932764);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_2778:
            // Clip 3.
            r.s32(a1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v1, 6400);
            r.u64(a0, r(player));
            r.s32(v0, r.u32(a1) << 1);
            r.s32(a2, r.u32(a1) + 0xC);
            r.s32(v0, r.u32(v0) + r.u32(a1));
            r.s32(v0, r.u32(v0) << 2);
            r.s32(a1, r.u32(v1) - r.u32(v0));
            PES6_CALL(fnApproachMotionSpeed, 0x932794);
            goto applyKeys;

        motion_27A4:
            // Clip 402.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x9327A8);
            goto applyKeys;

        motion_27B8:
            // Clips 1032, 1044, 1158, 1159, 1197, 1198.
            if (r.s(a1) < 0) goto motion_27CC;
            f[0] = std::bit_cast<float>(r.u32(a1));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            goto motion_27E8;

        motion_27CC:
            r.s32(v1, r.u32(a1) >> 1);
            r.u64(v0, r(a1) & 1);
            r.u64(v1, r(v1) | r(v0));
            f[0] = std::bit_cast<float>(r.u32(v1));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            f[0] = ps2::add(f[0], f[0]);

        motion_27E8:
            f[0] = g.fdiv(f[0], f[20]);
            r.u64(interpolateKeys, 0);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(v0, std::bit_cast<uint32_t>(f[0]));
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            goto applyKeys;

        motion_2808:
            // Clips 39, 40, 41, 42.
            r.u64(interpolateKeys, 0);
            r.s32(sampleMode, 5);
            goto applyKeys;

        motion_2814:
            // Clip 276.
            r.s32(a1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, 6400);
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(v1, r.u32(a1) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a1));
            r.s32(v1, r.u32(v1) << 2);
            r.s32(a1, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnMinSigned, 0x93282C);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(a1, 2048);
            PES6_CALL(fnMaxSigned, 0x93283C);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.u64(interpolateKeys, 0);
            r.s32(sampleMode, 5);
            goto applyKeys;

        motion_2854:
            // Clips 618, 619, 622, 623, 626, 963, 975.
            r.s32(v1, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v1, r.u32(v1) << 1);
            r.u64(at, r.s(v1) < r.s(keyFrame));
            if (r(at) == 0) goto coastStride;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_2870:
            // Clip 554.
            r.s32(v0, g.read<uint32_t>(playerAddr() + 0x54));
            r.u64(interpolateKeys, 0);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            goto applyKeys;

        motion_2880:
            // Clip 908.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_288C:
            // Clip 422.
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(a1, 4096);
            PES6_CALL(fnMinSigned, 0x932890);
            r.u64(a0, r(v0));
            r.s32(a1, 2048);
            PES6_CALL(fnMaxSigned, 0x93289C);
            r.u64(a1, r(v0));
            r.u64(a0, r(player));
            r.s32(v0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(a2, r.u32(v0) + 0xC);
            PES6_CALL(fnApproachMotionSpeed, 0x9328B0);
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_28C0:
            // Clip 704.
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_28C8:
            // Clips 555, 562.
            r.s32(v0, g.read<uint32_t>(playerAddr() + 0x54));
            r.u64(interpolateKeys, 0);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            goto applyKeys;

        motion_28D8:
            // Clip 287.
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(a1, 3072);
            PES6_CALL(fnMaxSigned, 0x9328DC);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.u64(a0, r(player));
            r.s32(a1, 256);
            PES6_CALL(0x9F42B0, 0x9328EC);
            r.s32(a0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            f[0] = std::bit_cast<float>(r.u32(v0));
            r.s32(v1, g.read<uint32_t>(r.u32(gp) - 32420));
            f[2] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            r.s32(v0, 0x170000);
            r.u64(v0, r(v0) | 0x7000);
            f[1] = g.read<float>(r.u32(a0) + 0x28);
            f[0] = g.read<float>(r.u32(v1));
            f[1] = ps2::mul(f[1], f[2]);
            f[0] = g.fdiv(f[1], f[0]);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(v1, std::bit_cast<uint32_t>(f[0]));
            divide(c, int32_t(r.u32(v0)), int32_t(r.u32(v1)));
            r.u64(a1, c->lo);
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            PES6_CALL(fnMinSigned, 0x932930);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.u64(interpolateKeys, 0);
            r.s32(sampleMode, 5);
            goto applyKeys;

        motion_2948:
            // Clip 285.
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(a1, 3584);
            PES6_CALL(fnMaxSigned, 0x93294C);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.u64(a0, r(player));
            r.s32(a1, 256);
            PES6_CALL(0x9F42B0, 0x93295C);
            r.s32(a0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            f[0] = std::bit_cast<float>(r.u32(v0));
            r.s32(v1, g.read<uint32_t>(r.u32(gp) - 32420));
            f[2] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            r.s32(v0, 0x170000);
            r.u64(v0, r(v0) | 0x7000);
            f[1] = g.read<float>(r.u32(a0) + 0x28);
            f[0] = g.read<float>(r.u32(v1));
            f[1] = ps2::mul(f[1], f[2]);
            f[0] = g.fdiv(f[1], f[0]);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(v1, std::bit_cast<uint32_t>(f[0]));
            divide(c, int32_t(r.u32(v0)), int32_t(r.u32(v1)));
            r.u64(a1, c->lo);
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            PES6_CALL(fnMinSigned, 0x9329A0);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.u64(interpolateKeys, 0);
            r.s32(sampleMode, 5);
            goto applyKeys;

        motion_29B8:
            // Clip 299.
            r.u64(a1, r(t1));
            r.u64(a0, r(player));
            PES6_CALL(0x9F42B0, 0x9329BC);
            r.s32(v1, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            f[0] = std::bit_cast<float>(r.u32(v0));
            r.s32(a1, g.read<uint32_t>(r.u32(gp) - 32420));
            f[2] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            r.s32(a0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, 6400);
            f[1] = g.read<float>(r.u32(v1) + 0x28);
            f[0] = g.read<float>(r.u32(a1));
            f[1] = ps2::mul(f[1], f[2]);
            r.s32(v1, r.u32(a0) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v1, r.u32(v1) << 2);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(v0) << 8);
            f[0] = g.fdiv(f[1], f[0]);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(v1, std::bit_cast<uint32_t>(f[0]));
            divide(c, int32_t(r.u32(v0)), int32_t(r.u32(v1)));
            r.u64(a1, c->lo);
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            PES6_CALL(fnMinSigned, 0x932A14);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_2A28:
            // Clip 296.
            r.s32(a1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, 6912);
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(v1, r.u32(a1) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a1));
            r.s32(v1, r.u32(v1) << 2);
            r.s32(a1, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnMinSigned, 0x932A40);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(a1, 3584);
            PES6_CALL(fnMaxSigned, 0x932A50);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.u64(a0, r(player));
            r.s32(a1, 256);
            PES6_CALL(0x9F42B0, 0x932A60);
            r.s32(v1, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            f[0] = std::bit_cast<float>(r.u32(v0));
            r.s32(a1, g.read<uint32_t>(r.u32(gp) - 32420));
            f[2] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            r.s32(a0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, 6400);
            f[1] = g.read<float>(r.u32(v1) + 0x28);
            f[0] = g.read<float>(r.u32(a1));
            f[1] = ps2::mul(f[1], f[2]);
            r.s32(v1, r.u32(a0) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v1, r.u32(v1) << 2);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(v0) << 8);
            f[0] = g.fdiv(f[1], f[0]);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(v1, std::bit_cast<uint32_t>(f[0]));
            divide(c, int32_t(r.u32(v0)), int32_t(r.u32(v1)));
            r.u64(a1, c->lo);
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            PES6_CALL(fnMinSigned, 0x932AB8);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_2ACC:
            // Clip 283.
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(a1, 3072);
            PES6_CALL(fnMaxSigned, 0x932AD0);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.u64(a0, r(player));
            r.s32(a1, 256);
            PES6_CALL(0x9F42B0, 0x932AE0);
            r.s32(v1, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            f[0] = std::bit_cast<float>(r.u32(v0));
            r.s32(a1, g.read<uint32_t>(r.u32(gp) - 32420));
            f[2] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            r.s32(a0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, 6400);
            f[1] = g.read<float>(r.u32(v1) + 0x28);
            f[0] = g.read<float>(r.u32(a1));
            f[1] = ps2::mul(f[1], f[2]);
            r.s32(v1, r.u32(a0) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v1, r.u32(v1) << 2);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(v1) << 1);
            f[0] = g.fdiv(f[1], f[0]);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, r.u32(v0) << 2);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, r.u32(v0) << 4);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(v1, std::bit_cast<uint32_t>(f[0]));
            divide(c, int32_t(r.u32(v0)), int32_t(r.u32(v1)));
            r.u64(a1, c->lo);
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            PES6_CALL(fnMinSigned, 0x932B48);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_2B5C:
            // Clips 106, 109.
            r.s32(a1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, 6400);
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(v1, r.u32(a1) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a1));
            r.s32(v1, r.u32(v1) << 2);
            r.s32(a1, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnMinSigned, 0x932B74);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.s32(a1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, 4352);
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(v1, r.u32(a1) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a1));
            r.s32(v1, r.u32(v1) << 2);
            r.s32(a1, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnMaxSigned, 0x932B98);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.s32(sampleMode, 5);
            goto applyKeys;

        motion_2BAC:
            // Clip 107.
            r.s32(a1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, 5120);
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(v1, r.u32(a1) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a1));
            r.s32(v1, r.u32(v1) << 2);
            r.s32(a1, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnMinSigned, 0x932BC4);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(a1, 3584);
            PES6_CALL(fnMaxSigned, 0x932BD4);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_2BE8:
            // Clip 182.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x932BEC);
            goto applyKeys;

        motion_2BFC:
            // Clips 108, 110.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_2C04:
            // Clip 103.
            r.s32(a1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, 6400);
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(v1, r.u32(a1) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a1));
            r.s32(v1, r.u32(v1) << 2);
            r.s32(a1, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnMinSigned, 0x932C1C);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.s32(a1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, 4352);
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(v1, r.u32(a1) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a1));
            r.s32(v1, r.u32(v1) << 2);
            r.s32(a1, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnMaxSigned, 0x932C40);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_2C54:
            // Clip 1.
            r.s32(a1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, 4864);
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(v1, r.u32(a1) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a1));
            r.s32(v1, r.u32(v1) << 2);
            r.s32(a1, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnMinSigned, 0x932C6C);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.s32(a1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, 3328);
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(v1, r.u32(a1) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a1));
            r.s32(v1, r.u32(v1) << 2);
            r.s32(a1, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnMaxSigned, 0x932C90);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            goto applyKeys;

        motion_2CA0:
            // Clip 183.
            r.u64(sampleMode, r(t2));
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_2CAC:
            // Clips 104, 367.
            r.s32(a1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, 6400);
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(v1, r.u32(a1) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a1));
            r.s32(v1, r.u32(v1) << 2);
            r.s32(a1, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnMinSigned, 0x932CC4);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_2CD8:
            // Clip 188.
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x932CD8);
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_2CE8:
            // Clip 2.
            r.s32(a1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, 5376);
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(v1, r.u32(a1) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a1));
            r.s32(v1, r.u32(v1) << 2);
            r.s32(a1, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnMinSigned, 0x932D00);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.s32(a1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, 4352);
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(v1, r.u32(a1) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a1));
            r.s32(v1, r.u32(v1) << 2);
            r.s32(a1, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnMaxSigned, 0x932D24);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_2D38:
            // Clip 699.
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(a1, 6400);
            PES6_CALL(fnMinSigned, 0x932D3C);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(a1, 4864);
            PES6_CALL(fnMaxSigned, 0x932D4C);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            goto applyKeys;

        motion_2D5C:
            // Clip 282.
            r.s32(a1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, 4352);
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(v1, r.u32(a1) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a1));
            r.s32(v1, r.u32(v1) << 2);
            r.s32(a1, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnMinSigned, 0x932D74);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.u64(v0, r.s(keyFrame) < 6);
            if (r(v0) != 0) goto applyKeys;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_2D94:
            // Clip 700.
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x932D94);
            goto applyKeys;

        motion_2DA4:
            // Clips 277, 279.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            r.u64(a0, r(player));
            r.s32(a1, 256);
            PES6_CALL(0x9F42B0, 0x932DAC);
            goto applyKeys;

        motion_2DBC:
            // Clip 281.
            r.u64(v0, 0 | 0xC000);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            r.u64(interpolateKeys, r(a3));
            r.u64(angleOffset, r(v0) & 0xFFFF);
            goto applyKeys;

        motion_2DD0:
            // Clips 290, 292, 294.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x932DD4);
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_2DE4:
            // Clips 911, 913, 914.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_2DEC:
            // Clip 19.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x932DF0);
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_2E00:
            // Clip 193.
            r.s32(a1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, 6912);
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(v1, r.u32(a1) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a1));
            r.s32(v1, r.u32(v1) << 2);
            r.s32(a1, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnMinSigned, 0x932E18);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(a1, 2048);
            PES6_CALL(fnMaxSigned, 0x932E28);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.s32(sampleMode, 3);
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        compareTravel:
            // Brake when travel differs from facing by at least an eighth turn.
            r.s32(a1, g.read<uint16_t>(playerAddr() + offsetof(Player, moveDir)));
            r.s32(a0, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            PES6_CALL(fnCoarseHeadingDistance, 0x932E44);
            r.u64(v1, r(v0) & 0xFFFF);
            r.u64(at, r.s(v1) < 32);
            if (r(at) == 0) goto brakeStride;
            r.s32(sampleMode, 5);
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_2E68:
            // Clip 419.
            r.s32(v0, g.read<uint8_t>(playerAddr() + offsetof(Player, actionClass)));
            if (r(v0) != r(t0)) goto motion_5DB0;
            r.s32(v1, g.read<uint16_t>(playerAddr() + subAction));
            r.s32(v0, 146);
            if (r(v1) != r(v0)) goto motion_5DB0;

        motion_2E84:
            r.s32(sampleMode, 5);
            goto applyKeys;

        motion_2E8C:
            // Clips 714, 715, 716, 717, 720.
            r.u64(a0, r(player));
            r.s32(a2, 32);
            r.u64(interpolateKeys, 0);
            PES6_CALL(fnApproachMotionSpeed, 0x932E94);
            goto applyKeys;

        alignTravel:
            // Match travel to body heading after approaching clip speed.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x932EA8);
            r.s32(v0, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            g.write<uint16_t>(playerAddr() + offsetof(Player, moveDir), r.u32(v0));
            goto applyKeys;

        motion_2EBC:
            // Clip 909.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_2EC4:
            // Clip 18.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x932EC8);
            goto applyKeys;

        motion_2ED8:
            // Clip 709.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            r.u64(sampleMode, r(interpolateKeys));
            PES6_CALL(fnApproachMotionSpeed, 0x932EE0);
            goto applyKeys;

        motion_2EF0:
            // Clip 421.
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(a1, 5888);
            PES6_CALL(fnMinSigned, 0x932EF4);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.s32(interpolateKeys, 128);
            r.u64(v0, 0 | 0xC000);
            r.s32(sampleMode, 3);
            r.u64(angleOffset, r(v0) & 0xFFFF);
            goto applyKeys;

        motion_2F14:
            // Clip 420.
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(a1, 4608);
            PES6_CALL(fnMinSigned, 0x932F18);
            r.u64(a0, r(v0));
            r.s32(a1, 2048);
            PES6_CALL(fnMaxSigned, 0x932F24);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(a1, 2304);
            PES6_CALL(fnMinSigned, 0x932F34);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.s32(sampleMode, 4);
            r.u64(v0, 0 | 0xC000);
            r.s32(interpolateKeys, 128);
            r.u64(angleOffset, r(v0) & 0xFFFF);
            goto applyKeys;

        motion_2F54:
            // Clip 978.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_2F5C:
            // Clip 698.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x932F60);
            goto applyKeys;

        motion_2F70:
            // Clip 697.
            r.s32(a1, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            r.s32(a2, g.read<uint16_t>(playerAddr() + turnStep));
            r.s32(a0, g.read<uint16_t>(playerAddr() + 0x34));
            PES6_CALL(fnTurnToward, 0x932F78);
            g.write<uint16_t>(playerAddr() + offsetof(Player, heading), r.u32(v0));
            r.u64(a0, r(player));
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0xA));
            r.s32(a2, 32);
            PES6_CALL(fnApproachMotionSpeed, 0x932F94);
            goto applyKeys;

        motion_2FA4:
            // Clip 695.
            r.u64(a2, r(v1));
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x932FA8);
            r.s32(sampleMode, 5);
            goto applyKeys;

        motion_2FB8:
            // Clip 693.
            r.s32(a0, g.read<uint16_t>(playerAddr() + 0x34));
            r.s32(a1, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            r.s32(a2, g.read<uint16_t>(playerAddr() + turnStep));
            r.s32(a3, g.read<uint8_t>(r.u32(t5) + 0x2D));
            PES6_CALL(0x9B3190, 0x932FC4);
            g.write<uint16_t>(playerAddr() + offsetof(Player, heading), r.u32(v0));
            r.u64(a0, r(player));
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0xA));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x932FE0);
            r.s32(sampleMode, 5);
            goto applyKeys;

        motion_2FF0:
            // Clip 191.
            r.u64(interpolateKeys, 0);

        motion_2FF4:
            // Clip 696.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_2FFC:
            // Clip 895.
            r.u64(at, r.s(keyFrame) < r.s(s3));
            if (r(at) == 0) goto motion_5DC4;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_3010:
            // Clips 455, 867.
            r.s32(v0, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v0, r.u32(v0) << 1);
            r.u64(at, r.s(keyFrame) < r.s(v0));
            if (r(at) == 0) goto motion_3028;
            r.u64(interpolateKeys, 0);

        motion_3028:
            r.s32(a1, g.read<uint32_t>(playerAddr() + 0x54));
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x933030);
            goto applyKeys;

        motion_3040:
            // Clips 373, 869, 881.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x933044);
            goto applyKeys;

        motion_3054:
            // Clip 879.
            r.s32(v0, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v0, r.u32(v0) << 1);
            r.u64(at, r.s(keyFrame) < r.s(v0));
            if (r(at) == 0) goto motion_30A8;
            r.s32(a0, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v0, 0x51EB0000);
            r.u64(v0, r(v0) | 0x851F);
            r.s32(v1, r.u32(a0) << 5);
            r.s32(a0, r.u32(v1) + r.u32(a0));
            r.s32(v1, r.u32(a0) << 2);
            r.s32(v1, r.u32(v1) - r.u32(a0));
            multiply(c, 0, v0, v1);
            r.s32(v1, r.u32(v1) >> 31);
            r.u64(v0, c->hi);
            r.u64(interpolateKeys, 0);
            r.s32(v0, int32_t(r.u32(v0)) >> 5);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v0));
            goto applyKeys;

        motion_30A8:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_30B0:
            // Clip 838.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_30B8:
            // Clip 864.
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x9330B8);
            goto applyKeys;

        motion_30C8:
            // Clip 865.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x9330CC);
            r.u64(at, r.s(keyFrame) < 14);
            if (r(at) == 0) goto applyKeys;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_30E8:
            // Clips 883, 884.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x9330EC);
            goto applyKeys;

        motion_30FC:
            // Clips 0, 454, 480, 799, 801, 840, 880.
            r.u64(a0, r(player));
            r.s32(a1, 1024);
            PES6_CALL(0xB00970, 0x933100);
            goto finishMotion;

        motion_3110:
            // Clip 800.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x933114);
            goto applyKeys;

        motion_3124:
            // Clips 153, 417, 797, 798, 878.
            r.s32(v0, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v0, r.u32(v0) << 1);
            r.u64(at, r.s(v0) < r.s(keyFrame));
            if (r(at) != 0) goto motion_5DCC;
            r.s32(a0, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v0, 0x51EB0000);
            r.u64(v0, r(v0) | 0x851F);
            r.s32(v1, r.u32(a0) << 5);
            r.s32(a0, r.u32(v1) + r.u32(a0));
            r.s32(v1, r.u32(a0) << 2);
            r.s32(v1, r.u32(v1) - r.u32(a0));
            multiply(c, 0, v0, v1);
            r.s32(v1, r.u32(v1) >> 31);
            r.u64(v0, c->hi);
            r.u64(interpolateKeys, 0);
            r.s32(v0, int32_t(r.u32(v0)) >> 5);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v0));
            goto applyKeys;

        motion_3178:
            // Clip 933.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_5DE0;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_318C:
            // Clip 835.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x933190);
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_31A0:
            // Clip 841.
            r.s32(v1, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v1, r.u32(v1) << 1);
            r.u64(at, r.s(keyFrame) < r.s(v1));
            if (r(at) == 0) goto motion_5DF0;
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x51EB0000);
            r.u64(v1, r(v1) | 0x851F);
            r.s32(a0, r.u32(a1) << 3);
            r.s32(a1, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a1) << 3);
            r.s32(a0, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a0) << 1);
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 5);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));
            goto finishMotion;

        motion_31F4:
            // Clips 816, 818.
            r.s32(a0, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            r.s32(a0, r.u32(a0) << 3);
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 2);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));
            goto finishMotion;

        motion_3224:
            // Clip 817.
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x933224);
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_3234:
            // Clips 371, 882.
            r.s32(v1, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v1, r.u32(v1) << 1);
            r.u64(at, r.s(v1) < r.s(keyFrame));
            if (r(at) != 0) goto applyKeys;
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x51EB0000);
            r.u64(v1, r(v1) | 0x851F);
            r.s32(a0, r.u32(a1) << 5);
            r.s32(a1, r.u32(a0) + r.u32(a1));
            r.s32(a0, r.u32(a1) << 2);
            r.s32(a0, r.u32(a0) - r.u32(a1));
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 5);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));
            r.s32(v1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v1));
            goto finishMotion;

        motion_328C:
            // Clips 286, 844, 868.
            r.s32(v1, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v1, r.u32(v1) << 1);
            r.u64(at, r.s(keyFrame) < r.s(v1));
            if (r(at) == 0) goto motion_5E04;
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x51EB0000);
            r.u64(v1, r(v1) | 0x851F);
            r.s32(a0, r.u32(a1) << 3);
            r.s32(a1, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a1) << 3);
            r.s32(a0, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a0) << 1);
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 5);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));
            goto finishMotion;

        motion_32E0:
            // Clip 885.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x9332E4);
            goto applyKeys;

        motion_32F4:
            // Clips 877, 886, 890, 918.
            r.u64(a0, r(player));
            r.s32(a2, 8);
            PES6_CALL(fnApproachMotionSpeed, 0x9332F8);
            goto applyKeys;

        motion_3308:
            // Clip 457.
            r.u64(a0, r(player));
            r.u64(a1, r(t3));
            PES6_CALL(0xB00970, 0x93330C);
            goto finishMotion;

        motion_331C:
            // Clips 372, 839, 843, 845.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_5E18;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_3330:
            // Clips 47, 355.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_5E2C;
            goto finishMotion;

        motion_3344:
            // Clip 837.
            r.u64(at, r.s(keyFrame) < 12);
            if (r(at) == 0) goto motion_3354;
            r.u64(interpolateKeys, 0);

        motion_3354:
            r.u64(a0, r(player));
            r.s32(a2, 8);
            PES6_CALL(fnApproachMotionSpeed, 0x933358);
            goto applyKeys;

        motion_3368:
            // Clips 836, 842.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x93336C);
            goto applyKeys;

        motion_337C:
            // Clips 802, 812, 813, 814.
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32252));
            r.s32(a0, g.read<uint32_t>(r.u32(v0) + 0x50));
            r.s32(a1, g.read<uint32_t>(playerAddr() + 0x54));
            PES6_CALL(fnMinSigned, 0x933384);
            r.s32(a1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.u64(a0, r(v0));
            r.s32(v1, 4352);
            r.s32(v0, r.u32(a1) << 1);
            r.s32(v0, r.u32(v0) + r.u32(a1));
            r.s32(v0, r.u32(v0) << 2);
            r.s32(a1, r.u32(v1) - r.u32(v0));
            PES6_CALL(fnMaxSigned, 0x9333A4);
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.u64(s3, r(v0));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x9333F8);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.u64(a1, r(s3));
            r.u64(a0, r(player));
            r.s32(v1, int32_t(r.u32(v1)) >> 2);
            r.s32(v1, r.u32(v1) + r.u32(a2));
            r.s32(v0, r.u32(v0) + 0x1E);
            r.s32(a2, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnApproachMotionSpeed, 0x933430);
            goto applyKeys;

        motion_3440:
            // Clip 471.
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(s3, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(a1, 50);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x93348C);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(a1, c->hi);
            r.s32(v1, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, g.read<uint32_t>(playerAddr() + 0x58));
            r.s32(a0, r.u32(s3) + 0x1E);
            r.s32(a1, int32_t(r.u32(a1)) >> 2);
            r.s32(a1, r.u32(a1) + r.u32(a2));
            r.s32(a2, r.u32(a0) - r.u32(a1));
            r.s32(v1, g.read<uint32_t>(r.u32(v1) + 4));
            r.s32(v1, g.read<uint16_t>(r.u32(v1) + 0xA));
            multiply(c, a0, v0, v1);
            r.s32(v0, r.u32(s3) << 4);
            r.s32(v1, 8142);
            r.s32(v0, r.u32(v1) - r.u32(v0));
            divide(c, int32_t(r.u32(a0)), int32_t(r.u32(v0)));
            r.u64(a1, c->lo);
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x9334E4);
            goto applyKeys;

        motion_34F4:
            // Clips 473, 474.
            r.s32(v0, g.read<uint32_t>(playerAddr() + 0x58));
            r.u64(v1, r(a1) & 0xFFFF);
            multiply(c, a0, v0, v1);
            r.s32(v1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, 8142);
            r.s32(v1, r.u32(v1) << 4);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            divide(c, int32_t(r.u32(a0)), int32_t(r.u32(v0)));
            r.u64(v0, c->lo);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            goto applyKeys;

        motion_3520:
            // Clips 378, 805.
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x933568);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(a1, g.read<uint32_t>(playerAddr() + 0x54));
            r.u64(a0, r(player));
            r.s32(v1, int32_t(r.u32(v1)) >> 2);
            r.s32(v1, r.u32(v1) + r.u32(a2));
            r.s32(v0, r.u32(v0) + 0x1E);
            r.s32(a2, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnApproachMotionSpeed, 0x9335A0);
            goto applyKeys;

        motion_35B0:
            // Clip 809.
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x9335F8);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a1, r.u32(v0) >> 31);
            r.u64(a0, c->hi);
            r.s32(v0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v1, g.read<uint32_t>(playerAddr() + 0x54));
            r.s32(a0, int32_t(r.u32(a0)) >> 2);
            r.s32(a0, r.u32(a0) + r.u32(a1));
            r.s32(v0, r.u32(v0) + 0x1E);
            r.s32(a2, r.u32(v0) - r.u32(a0));
            r.s32(v0, r.u32(v1) << 1);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, r.u32(v0) << 2);
            taken = r.s(v0) >= 0;
            r.s32(a1, int32_t(r.u32(v0)) >> 4);
            if (taken) goto motion_364C;
            r.s32(v0, r.u32(v0) + 0xF);
            r.s32(a1, int32_t(r.u32(v0)) >> 4);

        motion_364C:
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x93364C);
            r.s32(sampleMode, 5);
            goto applyKeys;

        motion_365C:
            // Clips 808, 810.
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x9336A4);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(a1, g.read<uint32_t>(playerAddr() + 0x54));
            r.u64(a0, r(player));
            r.s32(v1, int32_t(r.u32(v1)) >> 2);
            r.s32(v1, r.u32(v1) + r.u32(a2));
            r.s32(v0, r.u32(v0) + 0x1E);
            r.s32(a2, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnApproachMotionSpeed, 0x9336DC);
            r.s32(sampleMode, 5);
            goto applyKeys;

        motion_36EC:
            // Clip 803.
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x933734);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a1, r.u32(v0) >> 31);
            r.u64(a0, c->hi);
            r.s32(v0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v1, g.read<uint32_t>(playerAddr() + 0x54));
            r.s32(a0, int32_t(r.u32(a0)) >> 2);
            r.s32(a0, r.u32(a0) + r.u32(a1));
            r.s32(v0, r.u32(v0) + 0x1E);
            r.s32(a2, r.u32(v0) - r.u32(a0));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, r.u32(v0) << 1);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            taken = r.s(v0) >= 0;
            r.s32(a1, int32_t(r.u32(v0)) >> 4);
            if (taken) goto motion_378C;
            r.s32(v0, r.u32(v0) + 0xF);
            r.s32(a1, int32_t(r.u32(v0)) >> 4);

        motion_378C:
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x93378C);
            r.s32(sampleMode, 5);
            goto applyKeys;

        motion_379C:
            // Clips 451, 804, 807.
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x9337E4);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(a1, g.read<uint32_t>(playerAddr() + 0x54));
            r.u64(a0, r(player));
            r.s32(v1, int32_t(r.u32(v1)) >> 2);
            r.s32(v1, r.u32(v1) + r.u32(a2));
            r.s32(v0, r.u32(v0) + 0x1E);
            r.s32(a2, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnApproachMotionSpeed, 0x93381C);
            r.s32(sampleMode, 5);
            goto applyKeys;

        motion_382C:
            // Clips 791, 792.
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x933874);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(a1, g.read<uint32_t>(playerAddr() + 0x54));
            r.u64(a0, r(player));
            r.s32(v1, int32_t(r.u32(v1)) >> 2);
            r.s32(v1, r.u32(v1) + r.u32(a2));
            r.s32(v0, r.u32(v0) + 0x1E);
            r.s32(a2, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnApproachMotionSpeed, 0x9338AC);
            goto applyKeys;

        motion_38BC:
            // Clips 452, 453, 815.
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x933904);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(a1, c->hi);
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(a1, int32_t(r.u32(a1)) >> 2);
            r.s32(a1, r.u32(a1) + r.u32(a2));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(v1, r.u32(v1) + 0x1E);
            r.s32(a2, r.u32(v1) - r.u32(a1));
            r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0xA));
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x933944);
            goto applyKeys;

        motion_3954:
            // Clips 866, 876.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_5E58;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_3968:
            // Clip 614.
            r.s32(v1, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v1, r.u32(v1) << 1);
            r.u64(at, r.s(keyFrame) < r.s(v1));
            if (r(at) == 0) goto motion_5E6C;
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x51EB0000);
            r.u64(v1, r(v1) | 0x851F);
            r.s32(a0, r.u32(a1) << 3);
            r.s32(a1, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a1) << 3);
            r.s32(a0, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a0) << 1);
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 5);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));
            goto finishMotion;

        motion_39BC:
            // Clip 48.
            r.s32(v1, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v1, r.u32(v1) << 1);
            r.u64(at, r.s(keyFrame) < r.s(v1));
            if (r(at) == 0) goto motion_5E80;
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x51EB0000);
            r.u64(v1, r(v1) | 0x851F);
            r.s32(a0, r.u32(a1) << 3);
            r.s32(a1, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a1) << 3);
            r.s32(a0, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a0) << 1);
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 5);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));
            goto finishMotion;

        motion_3A10:
            // Clip 354.
            r.s32(v1, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v1, r.u32(v1) << 1);
            r.u64(at, r.s(keyFrame) < r.s(v1));
            if (r(at) == 0) goto motion_5E94;
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x51EB0000);
            r.u64(v1, r(v1) | 0x851F);
            r.s32(a0, r.u32(a1) << 3);
            r.s32(a1, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a1) << 3);
            r.s32(a0, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a0) << 1);
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 5);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));
            goto finishMotion;

        motion_3A64:
            // Clips 615, 616.
            r.s32(v1, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v1, r.u32(v1) << 1);
            r.u64(at, r.s(keyFrame) < r.s(v1));
            if (r(at) == 0) goto motion_3AB8;
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x51EB0000);
            r.u64(v1, r(v1) | 0x851F);
            r.s32(a0, r.u32(a1) << 3);
            r.s32(a1, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a1) << 3);
            r.s32(a0, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a0) << 1);
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 5);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));
            goto motion_3AF4;

        motion_3AB8:
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x51EB0000);
            r.u64(v1, r(v1) | 0x851F);
            r.s32(a0, r.u32(a1) << 4);
            r.s32(a1, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a1) << 2);
            r.s32(a0, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a0) << 1);
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 5);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));

        motion_3AF4:
            goto finishMotion;

        motion_3AFC:
            // Clip 850.
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x933AFC);
            goto applyKeys;

        motion_3B0C:
            // Clips 846, 851, 852, 853, 855, 858, 859, 860, 861, 862.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x933B10);
            goto applyKeys;

        motion_3B20:
            // Clips 854, 856.
            r.s32(a1, g.read<uint8_t>(r.u32(t5) + 0x2D));
            r.s32(a0, 1);
            r.s32(v0, g.read<uint16_t>(playerAddr() + turnStep));
            r.s32(v1, -1);
            if (r(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
            multiply(c, v1, v0, a0);
            r.s32(a2, 16);
            r.s32(v0, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            r.u64(v1, r(v1) & 0xFFFF);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            g.write<uint16_t>(playerAddr() + offsetof(Player, heading), r.u32(v0));
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0xA));
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x933B58);
            goto applyKeys;

        motion_3B68:
            // Clips 823, 824, 825, 826, 828, 829, 830, 831, 832, 833, 834.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x933B6C);
            goto applyKeys;

        motion_3B7C:
            // Clips 456, 793.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_3B90;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_3B90:
            // Clips 820, 821, 871, 872, 873, 875.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x933B94);
            goto applyKeys;

        motion_3BA4:
            // Clip 819.
            r.s32(v1, r.u32(a1) << 1);
            r.s32(v0, 0x66660000);
            r.s32(v1, r.u32(v1) + r.u32(a1));
            r.u64(v0, r(v0) | 0x6667);
            r.s32(v1, r.u32(v1) << 2);
            multiply(c, 0, v0, v1);
            r.s32(v1, r.u32(v1) >> 31);
            r.u64(v0, c->hi);
            r.s32(v0, int32_t(r.u32(v0)) >> 2);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            goto applyKeys;

        motion_3BD8:
            // Clip 788.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_5EA8;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_3BEC:
            // Clip 781.
            r.u64(a0, r(player));
            r.s32(a1, 5376);
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x933BF4);
            goto applyKeys;

        motion_3C04:
            // Clips 268, 361, 475, 476, 482, 485, 486, 780, 782, 785, 786, 787.
            r.s32(v0, g.read<uint32_t>(playerAddr() + 0x54));
            r.u64(v1, r(a1) & 0xFFFF);
            multiply(c, a0, v0, v1);
            r.s32(v0, 0xAD510000);
            r.u64(v0, r(v0) | 0x7F33);
            multiply(c, 0, v0, a0);
            r.s32(v1, r.u32(a0) >> 31);
            r.u64(v0, c->hi);
            r.s32(v0, r.u32(v0) + r.u32(a0));
            r.s32(v0, int32_t(r.u32(v0)) >> 12);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            goto applyKeys;

        motion_3C3C:
            // Clips 374, 375, 394, 463, 464.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_5EBC;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_3C50:
            // Clips 483, 490.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_5EF4;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_3C64:
            // Clips 783, 784.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_5F2C;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_3C78:
            // Clip 492.
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x933C78);
            r.s32(sampleMode, 5);
            goto applyKeys;

        motion_3C88:
            // Clips 356, 493, 494, 495, 496, 497.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_5F64;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_3C9C:
            // Clips 398, 689, 690.
            r.s32(v1, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v1, r.u32(v1) << 1);
            r.u64(at, r.s(v1) < r.s(keyFrame));
            if (r(at) != 0) goto motion_5FA8;
            goto finishMotion;

        motion_3CB8:
            // Clips 99, 938.
            r.u64(at, r.s(keyFrame) < 17);
            if (r(at) == 0) goto motion_5FBC;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_3CCC:
            // Clip 657.
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x933D14);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(a1, c->hi);
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(a1, int32_t(r.u32(a1)) >> 2);
            r.s32(a1, r.u32(a1) + r.u32(a2));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(v1, r.u32(v1) + 0x1E);
            r.s32(a2, r.u32(v1) - r.u32(a1));
            r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0xA));
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x933D54);
            goto applyKeys;

        motion_3D64:
            // Clips 568, 724.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_3D6C:
            // Clip 553.
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 40);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x73));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x933DB4);
            r.s32(a3, g.read<uint32_t>(playerAddr() + 0x58));
            r.s32(v1, 99);
            r.s32(v0, r.u32(v1) - r.u32(v0));
            r.s32(a0, 0x590000);
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(t0, r.u32(v0) << 2);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a3) - 0x40);
            r.s32(s3, r.u32(v0) - r.u32(t0));
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a3, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(a2, r.u32(a3) << 3);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(a2, r.u32(a2) - r.u32(a3));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(a2, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(a0, r.u32(a0) + r.u32(a2));
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v0, r.u32(v0) + r.u32(a0));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x933E1C);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.u64(a1, r(s3));
            r.u64(a0, r(player));
            r.s32(v1, int32_t(r.u32(v1)) >> 2);
            r.s32(v1, r.u32(v1) + r.u32(a2));
            r.s32(v0, r.u32(v0) + 0x1E);
            r.s32(a2, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnApproachMotionSpeed, 0x933E54);
            goto applyKeys;

        motion_3E64:
            // Clip 30.
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 40);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x73));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x933EAC);
            r.s32(a3, g.read<uint32_t>(playerAddr() + 0x58));
            r.s32(v1, 99);
            r.s32(v0, r.u32(v1) - r.u32(v0));
            r.s32(a0, 0x590000);
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(t0, r.u32(v0) << 2);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a3) - 0x40);
            r.s32(sampleMode, r.u32(v0) - r.u32(t0));
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a3, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(a2, r.u32(a3) << 3);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(a2, r.u32(a2) - r.u32(a3));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(a2, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(a0, r.u32(a0) + r.u32(a2));
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v0, r.u32(v0) + r.u32(a0));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x933F14);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.u64(a1, r(sampleMode));
            r.u64(a0, r(player));
            r.s32(v1, int32_t(r.u32(v1)) >> 2);
            r.s32(v1, r.u32(v1) + r.u32(a2));
            r.s32(v0, r.u32(v0) + 0x1E);
            r.s32(a2, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnApproachMotionSpeed, 0x933F4C);
            r.s32(sampleMode, 5);
            goto applyKeys;

        motion_3F5C:
            // Clip 29.
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 40);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x73));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x933FA4);
            r.s32(v1, g.read<uint32_t>(playerAddr() + 0x58));
            r.s32(a0, 99);
            r.s32(a0, r.u32(a0) - r.u32(v0));
            r.s32(v0, 0x51EB0000);
            r.s32(a0, r.u32(a0) << 2);
            r.u64(v0, r(v0) | 0x851F);
            r.s32(v1, r.u32(v1) - 0x40);
            r.s32(a0, r.u32(v1) - r.u32(a0));
            r.s32(v1, r.u32(a0) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v1, r.u32(v1) << 5);
            r.s32(v1, r.u32(v1) - r.u32(a0));
            multiply(c, 0, v0, v1);
            r.s32(a3, r.u32(v1) >> 31);
            r.u64(v0, c->hi);
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, int32_t(r.u32(v0)) >> 5);
            r.s32(sampleMode, r.u32(v0) + r.u32(a3));
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x93403C);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.u64(a1, r(sampleMode));
            r.u64(a0, r(player));
            r.s32(v1, int32_t(r.u32(v1)) >> 2);
            r.s32(v1, r.u32(v1) + r.u32(a2));
            r.s32(v0, r.u32(v0) + 0x1E);
            r.s32(a2, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnApproachMotionSpeed, 0x934074);
            r.s32(sampleMode, 5);
            goto applyKeys;

        motion_4084:
            // Clip 60.
            r.s32(v0, g.read<uint32_t>(playerAddr() + 0x54));
            multiply(c, a0, v0, a1);
            r.s32(v0, 0xAD510000);
            r.u64(v0, r(v0) | 0x7F33);
            multiply(c, 0, v0, a0);
            r.s32(v1, r.u32(a0) >> 31);
            r.u64(v0, c->hi);
            r.s32(v0, r.u32(v0) + r.u32(a0));
            r.s32(v0, int32_t(r.u32(v0)) >> 12);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            goto applyKeys;

        motion_40B8:
            // Clips 737, 741.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_40C0:
            // Clips 74, 76, 77, 267.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_6054;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_40D4:
            // Clip 70.
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x93411C);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(a1, c->hi);
            r.s32(v1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, 0x51EB0000);
            r.s32(a0, g.read<uint32_t>(playerAddr() + 0x54));
            r.u64(v0, r(v0) | 0x851F);
            r.s32(a1, int32_t(r.u32(a1)) >> 2);
            r.s32(a1, r.u32(a1) + r.u32(a2));
            r.s32(v1, r.u32(v1) + 0x1E);
            r.s32(a2, r.u32(v1) - r.u32(a1));
            r.s32(v1, r.u32(a0) << 2);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v1, r.u32(v1) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v1, r.u32(v1) << 1);
            multiply(c, 0, v0, v1);
            r.s32(v1, r.u32(v1) >> 31);
            r.u64(v0, c->hi);
            r.u64(a0, r(player));
            r.s32(v0, int32_t(r.u32(v0)) >> 3);
            r.s32(a1, r.u32(v0) + r.u32(v1));
            PES6_CALL(fnApproachMotionSpeed, 0x934188);
            r.s32(sampleMode, 5);
            goto applyKeys;

        motion_4198:
            // Clips 55, 84, 88, 566.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_608C;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_41AC:
            // Clips 53, 89, 461.
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x9341F4);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(a1, c->hi);
            r.s32(v1, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(a0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, g.read<uint32_t>(playerAddr() + 0x54));
            r.s32(a1, int32_t(r.u32(a1)) >> 2);
            r.s32(a1, r.u32(a1) + r.u32(a2));
            r.s32(v1, g.read<uint32_t>(r.u32(v1) + 4));
            r.s32(a0, r.u32(a0) + 0x1E);
            r.s32(a2, r.u32(a0) - r.u32(a1));
            r.s32(v1, g.read<uint16_t>(r.u32(v1) + 0xA));
            multiply(c, a1, v0, v1);
            r.s32(v0, 0xAD510000);
            r.u64(v0, r(v0) | 0x7F33);
            multiply(c, 0, v0, a1);
            r.s32(v1, r.u32(a1) >> 31);
            r.u64(v0, c->hi);
            r.u64(a0, r(player));
            r.s32(v0, r.u32(v0) + r.u32(a1));
            r.s32(v0, int32_t(r.u32(v0)) >> 12);
            r.s32(a1, r.u32(v0) + r.u32(v1));
            PES6_CALL(fnApproachMotionSpeed, 0x934260);
            goto applyKeys;

        motion_4270:
            // Clips 73 and 79 can steer toward the projected ball after the clip marker.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) == 0) goto motion_611C;
            r.s32(v0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, id)));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x1E4C));
            if (r(v1) != r(v0)) goto motion_613C;
            r.s32(v1, 0x590000);
            r.s32(v0, 0x590000);
            r.s32(a0, g.read<uint8_t>(r.u32(v1) + 0x26E6));
            taken = r.s(a0) < 0;
            f[1] = g.read<float>(r.u32(v0) + 0x26D8);
            if (taken) goto motion_42B0;
            f[0] = std::bit_cast<float>(r.u32(a0));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            goto motion_42CC;

        motion_42B0:
            r.s32(v1, r.u32(a0) >> 1);
            r.u64(v0, r(a0) & 1);
            r.u64(v1, r(v1) | r(v0));
            f[0] = std::bit_cast<float>(r.u32(v1));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            f[0] = ps2::add(f[0], f[0]);

        motion_42CC:
            r.compare(FPU_C_OLT_S(f[1], f[0]));
            if ((c->fcr31 & 0x800000)) goto motion_613C;
            r.u64(v0, r(a0) & 0xFF);
            r.s32(v0, r.u32(s3) + r.u32(v0));
            r.u64(at, r.s(v0) < r.s(keyFrame));
            if (r(at) == 0) goto motion_613C;
            r.s32(v0, 0x590000);
            r.s32(v1, g.read<uint32_t>(r.u32(gp) - 32252));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x26EC));
            r.s32(v0, r.u32(v0) << 2);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            f[12] = g.read<float>(r.u32(v0) + 0x47C);
            f[13] = g.read<float>(r.u32(v0) + 0xB7C);
            r.u64(a0, r(player));
            PES6_CALL(fnAngleTo, 0x934308);
            r.s32(a0, g.read<uint16_t>(playerAddr() + desiredTravel));
            r.u64(interpolateKeys, r(v0) & 0xFFFF);
            r.u64(a1, r(interpolateKeys));
            PES6_CALL(fnCoarseHeadingDistance, 0x934318);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(at, r.s(v0) < 41);
            if (r(at) != 0) goto motion_6124;
            r.s32(interpolateKeys, 1);
            goto motion_613C;

        motion_4338:
            // Clips 63 and 67 use the braking angle to choose the speed adjustment.
            r.s32(v0, g.read<uint16_t>(playerAddr() + brakingTurn));
            r.u64(v0, r.s(v0) < 32);
            if (r(v0) != 0) goto motion_43D8;
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x934390);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(a1, g.read<uint32_t>(playerAddr() + 0x54));
            r.u64(a0, r(player));
            r.s32(v1, int32_t(r.u32(v1)) >> 2);
            r.s32(v1, r.u32(v1) + r.u32(a2));
            r.s32(v0, r.u32(v0) + 0x1E);
            r.s32(a2, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnApproachMotionSpeed, 0x9343C8);
            goto applyKeys;

        motion_43D8:
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 40);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x73));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x934420);
            r.s32(a3, g.read<uint32_t>(playerAddr() + 0x58));
            r.s32(v1, 99);
            r.s32(v0, r.u32(v1) - r.u32(v0));
            r.s32(a0, 0x590000);
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(t0, r.u32(v0) << 2);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a3) - 0x40);
            r.s32(s3, r.u32(v0) - r.u32(t0));
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a3, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(a2, r.u32(a3) << 3);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(a2, r.u32(a2) - r.u32(a3));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(a2, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(a0, r.u32(a0) + r.u32(a2));
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v0, r.u32(v0) + r.u32(a0));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x934488);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.u64(a1, r(s3));
            r.u64(a0, r(player));
            r.s32(v1, int32_t(r.u32(v1)) >> 2);
            r.s32(v1, r.u32(v1) + r.u32(a2));
            r.s32(v0, r.u32(v0) + 0x1E);
            r.s32(a2, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnApproachMotionSpeed, 0x9344C0);
            goto applyKeys;

        motion_44D0:
            // Clip 90.
            r.s32(a0, g.read<uint32_t>(playerAddr() + 0x54));
            r.s32(v0, 0x51EB0000);
            r.u64(v0, r(v0) | 0x851F);
            r.s32(v1, r.u32(a0) << 3);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v1, r.u32(v1) << 1);
            multiply(c, 0, v0, v1);
            r.s32(v1, r.u32(v1) >> 31);
            r.u64(v0, c->hi);
            r.u64(a0, r(player));
            r.s32(a2, 16);
            r.s32(v0, int32_t(r.u32(v0)) >> 3);
            r.s32(a1, r.u32(v0) + r.u32(v1));
            PES6_CALL(fnApproachMotionSpeed, 0x934504);
            goto applyKeys;

        motion_4514:
            // Clip 93.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x934518);
            goto applyKeys;

        motion_4528:
            // Clip 96.
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x934570);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(a1, g.read<uint32_t>(playerAddr() + 0x54));
            r.u64(a0, r(player));
            r.s32(v1, int32_t(r.u32(v1)) >> 2);
            r.s32(v1, r.u32(v1) + r.u32(a2));
            r.s32(v0, r.u32(v0) + 0x1E);
            r.s32(a2, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnApproachMotionSpeed, 0x9345A8);
            r.s32(v0, g.read<uint16_t>(playerAddr() + desiredTravel));
            r.u64(interpolateKeys, 0);
            g.write<uint16_t>(playerAddr() + offsetof(Player, moveDir), r.u32(v0));
            goto applyKeys;

        motion_45C0:
            // Clip 59.
            r.s32(a0, g.read<uint32_t>(playerAddr() + 0x54));
            r.s32(v0, 0x51EB0000);
            r.u64(v0, r(v0) | 0x851F);
            r.s32(v1, r.u32(a0) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v1, r.u32(v1) << 3);
            r.s32(v1, r.u32(v1) - r.u32(a0));
            multiply(c, 0, v0, v1);
            r.s32(v1, r.u32(v1) >> 31);
            r.u64(v0, c->hi);
            r.u64(a0, r(player));
            r.s32(a2, 16);
            r.s32(v0, int32_t(r.u32(v0)) >> 3);
            r.s32(a1, r.u32(v0) + r.u32(v1));
            PES6_CALL(fnApproachMotionSpeed, 0x9345F8);
            goto applyKeys;

        motion_4608:
            // Clips 69, 91, 92, 95.
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x934650);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(a1, g.read<uint32_t>(playerAddr() + 0x54));
            r.u64(a0, r(player));
            r.s32(v1, int32_t(r.u32(v1)) >> 2);
            r.s32(v1, r.u32(v1) + r.u32(a2));
            r.s32(v0, r.u32(v0) + 0x1E);
            r.s32(a2, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnApproachMotionSpeed, 0x934688);
            goto applyKeys;

        motion_4698:
            // Clip 94.
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x9346E0);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(a1, c->hi);
            r.s32(v1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, 0x51EB0000);
            r.s32(a0, g.read<uint32_t>(playerAddr() + 0x54));
            r.u64(v0, r(v0) | 0x851F);
            r.s32(a1, int32_t(r.u32(a1)) >> 2);
            r.s32(a1, r.u32(a1) + r.u32(a2));
            r.s32(v1, r.u32(v1) + 0x1E);
            r.s32(a2, r.u32(v1) - r.u32(a1));
            r.s32(v1, r.u32(a0) << 3);
            r.s32(a0, r.u32(v1) + r.u32(a0));
            r.s32(v1, r.u32(a0) << 2);
            r.s32(v1, r.u32(v1) - r.u32(a0));
            multiply(c, 0, v0, v1);
            r.s32(v1, r.u32(v1) >> 31);
            r.u64(v0, c->hi);
            r.u64(a0, r(player));
            r.s32(v0, int32_t(r.u32(v0)) >> 3);
            r.s32(a1, r.u32(v0) + r.u32(v1));
            PES6_CALL(fnApproachMotionSpeed, 0x934748);
            goto applyKeys;

        motion_4758:
            // Clips 61, 65, 85, 86, 87, 98, 565.
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x9347A0);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(a1, c->hi);
            r.s32(v1, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(a0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, g.read<uint32_t>(playerAddr() + 0x54));
            r.s32(a1, int32_t(r.u32(a1)) >> 2);
            r.s32(a1, r.u32(a1) + r.u32(a2));
            r.s32(v1, g.read<uint32_t>(r.u32(v1) + 4));
            r.s32(a0, r.u32(a0) + 0x1E);
            r.s32(a2, r.u32(a0) - r.u32(a1));
            r.s32(v1, g.read<uint16_t>(r.u32(v1) + 0xA));
            multiply(c, a1, v0, v1);
            r.s32(v0, 0xAD510000);
            r.u64(v0, r(v0) | 0x7F33);
            multiply(c, 0, v0, a1);
            r.s32(v1, r.u32(a1) >> 31);
            r.u64(v0, c->hi);
            r.u64(a0, r(player));
            r.s32(v0, r.u32(v0) + r.u32(a1));
            r.s32(v0, int32_t(r.u32(v0)) >> 12);
            r.s32(a1, r.u32(v0) + r.u32(v1));
            PES6_CALL(fnApproachMotionSpeed, 0x93480C);
            goto applyKeys;

        motion_481C:
            // Clips 31, 32, 75, 81, 82, 564.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_617C;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_4830:
            // Clips 64, 68, 71, 137.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_6214;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_4844:
            // Clips 62, 66.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_62D8;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_4858:
            // Clip 58.
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x934858);
            goto applyKeys;

        motion_4868:
            // Clips 28, 552.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_63A8;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_487C:
            // Clips 205, 218, 221, 233, 259.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x934880);
            goto applyKeys;

        motion_4890:
            // Clips 260, 722.
            r.u64(a0, r(player));
            r.s32(a2, 8);
            PES6_CALL(fnApproachMotionSpeed, 0x934894);
            goto applyKeys;

        motion_48A4:
            // Clips 37, 203, 204, 206, 207, 208, 211, 212, 214, 216, 217, 219, 223, 224, 225, 226, 228, 230, 231, 232, 236, 245, 250, 252, 548, 549, 550, 586.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_6438;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_48B8:
            // Clips 584, 585.
            r.s32(v0, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v0, r.u32(v0) << 1);
            r.u64(at, r.s(v0) < r.s(keyFrame));
            if (r(at) != 0) goto motion_644C;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_48D4:
            // Clips 213, 215, 220, 222, 597, 929, 935.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x9348D8);
            goto applyKeys;

        motion_48E8:
            // Clip 227.
            r.u64(v0, r.s(keyFrame) < 14);
            if (r(v0) != 0) goto motion_6460;
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            r.s32(sampleMode, 2);
            goto applyKeys;

        motion_4900:
            // Clips 234, 235, 261, 262, 304.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_4908:
            // Clip 934.
            PES6_CALL(0xA08020, 0x934908);
            if (r(v0) == 0) goto motion_6474;
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_6474;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_492C:
            // Clips 248, 581, 582, 583, 691.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_648C;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_4940:
            // Clip 249.
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x934940);
            goto applyKeys;

        motion_4950:
            // Clips 258, 395, 397, 405.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x934954);
            r.s32(sampleMode, 5);
            goto applyKeys;

        motion_4964:
            // Clips 240, 241, 247, 403.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_6498;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_4978:
            // Clips 209, 210, 238, 239, 244, 246, 251, 587.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_64AC;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_498C:
            // Clips 10, 12, 13, 14, 15, 201, 202, 418, 551, 580, 712, 757.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_64C0;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_49A0:
            // Clips 36, 408.
            r.s32(sampleMode, 7);
            goto applyKeys;

        motion_49A8:
            // Clip 9.
            r.s32(v1, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v1, r.u32(v1) << 1);
            r.u64(at, r.s(v1) < r.s(keyFrame));
            if (r(at) != 0) goto applyKeys;
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x51EB0000);
            r.u64(v1, r(v1) | 0x851F);
            r.s32(a0, r.u32(a1) << 5);
            r.s32(a1, r.u32(a0) + r.u32(a1));
            r.s32(a0, r.u32(a1) << 2);
            r.s32(a0, r.u32(a0) - r.u32(a1));
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 5);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));
            goto finishMotion;

        motion_49F8:
            // Clips 360, 396, 442, 443, 444, 445, 446, 516, 683, 684, 685, 687.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_64D4;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_4A0C:
            // Clips 305, 517.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) == 0) goto finishMotion;
            r.s32(v1, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v1, r.u32(v1) << 1);
            r.u64(at, r.s(v1) < r.s(keyFrame));
            if (r(at) != 0) goto motion_64E8;
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x51EB0000);
            r.u64(v1, r(v1) | 0x851F);
            r.s32(a0, r.u32(a1) << 1);
            r.s32(a0, r.u32(a0) + r.u32(a1));
            r.s32(a0, r.u32(a0) << 5);
            r.s32(a0, r.u32(a0) + r.u32(a1));
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 5);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));
            goto finishMotion;

        motion_4A68:
            // Clips 686, 688.
            r.s32(v1, g.read<uint32_t>(r.u32(gp) - 32420));
            r.s32(v0, 0x44800000);
            f[2] = std::bit_cast<float>(r.u32(v0));
            r.u64(a0, r(player));
            r.s32(v0, 0x40000000);
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[1] = g.read<float>(r.u32(v1));
            f[1] = ps2::mul(f[2], f[1]);
            f[0] = g.fdiv(f[1], f[0]);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(a1, std::bit_cast<uint32_t>(f[0]));
            PES6_CALL(0xB00970, 0x934A98);
            goto finishMotion;

        motion_4AA8:
            // Clips 897, 898, 899, 900.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_4AB0:
            // Clip 200.
            r.u64(interpolateKeys, 0);
            r.s32(sampleMode, 3);
            goto applyKeys;

        motion_4ABC:
            // Clip 192.
            r.s32(a1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, 6400);
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(v1, r.u32(a1) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a1));
            r.s32(v1, r.u32(v1) << 2);
            r.s32(a1, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnMinSigned, 0x934AD4);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(a1, 3072);
            PES6_CALL(fnMaxSigned, 0x934AE4);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            goto applyKeys;

        motion_4AF4:
            // Clips 133, 134, 135.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x934AF8);
            goto applyKeys;

        motion_4B08:
            // Clips 121, 140, 141, 143, 470, 571, 613.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x934B0C);
            goto applyKeys;

        motion_4B1C:
            // Clips 136, 138, 139, 362, 450.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_4B24:
            // Clips 124, 125, 142, 149, 150, 400, 570.
            r.u64(a0, r(player));
            r.s32(a2, 8);
            PES6_CALL(fnApproachMotionSpeed, 0x934B28);
            goto applyKeys;

        motion_4B38:
            // Clips 120, 122, 123.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x934B3C);
            goto applyKeys;

        motion_4B4C:
            // Clips 145, 147.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_4B54:
            // Clips 126, 127, 128.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_4B5C:
            // Clips 157, 158, 159, 160, 161, 162, 164, 165, 166, 168, 243, 364.
            r.s32(v0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.u64(a0, r(player));
            r.s32(a2, r.u32(v0) + 0x20);
            PES6_CALL(fnApproachMotionSpeed, 0x934B64);
            goto applyKeys;

        motion_4B74:
            // Clips 119, 130, 144, 151, 152.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x934B78);
            goto applyKeys;

        motion_4B88:
            // Clip 465.
            r.u64(sampleMode, r(v1));

        motion_4B8C:
            // Clips 72, 169, 170, 171, 172, 173, 174, 175, 176, 177, 178, 561, 572, 573, 574, 575, 576.
            r.u64(a0, r(player));
            r.s32(a2, 8);
            PES6_CALL(fnApproachMotionSpeed, 0x934B90);
            goto applyKeys;

        motion_4BA0:
            // Clip 767.
            r.u64(a0, r(player));
            r.u64(interpolateKeys, 0);
            PES6_CALL(fnApproachMotionSpeed, 0x934BA4);
            goto applyKeys;

        motion_4BB4:
            // Clip 167.
            r.s32(v0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.u64(at, r.s(v0) < r.s(a1));
            if (r(at) == 0) goto motion_64FC;
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_4BCC:
            // Clips 606, 639.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_4BD4:
            // Clips 607, 640.
            r.s32(v1, g.read<uint8_t>(playerAddr() + 0x3F));
            if (r(v1) == 0) goto motion_4C14;
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            r.s32(a0, r.u32(a1) << 3);
            r.s32(a0, r.u32(a0) + r.u32(a1));
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 2);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));
            goto finishMotion;

        motion_4C14:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_4C1C:
            // Clips 266, 270, 462, 506.
            r.u64(a0, r(player));
            r.s32(a2, 8);
            PES6_CALL(fnApproachMotionSpeed, 0x934C20);
            goto applyKeys;

        motion_4C30:
            // Clip 269.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x934C34);
            goto applyKeys;

        motion_4C44:
            // Clip 982.
            r.s32(a1, g.read<uint8_t>(r.u32(t5) + 0x2D));
            r.u64(a0, r(interpolateKeys));
            r.s32(v0, g.read<uint16_t>(playerAddr() + turnStep));
            r.s32(v1, -1);
            if (r(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
            multiply(c, v1, v0, a0);
            r.s32(v0, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            r.u64(v1, r(v1) & 0xFFFF);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint16_t>(playerAddr() + offsetof(Player, heading), r.u32(v0));
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0xA));
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x934C78);
            goto applyKeys;

        motion_4C88:
            // Clip 983.
            r.s32(a1, g.read<uint8_t>(r.u32(t5) + 0x2D));
            r.u64(a0, r(interpolateKeys));
            r.s32(v0, g.read<uint16_t>(playerAddr() + turnStep));
            r.s32(v1, -1);
            if (r(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
            multiply(c, v1, v0, a0);
            r.s32(a2, 16);
            r.s32(v0, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            r.u64(v1, r(v1) & 0xFFFF);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint16_t>(playerAddr() + offsetof(Player, heading), r.u32(v0));
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0xA));
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x934CC0);
            goto applyKeys;

        motion_4CD0:
            // Clips 437, 611, 612.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x934CD4);
            goto applyKeys;

        motion_4CE4:
            // Clip 376.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x934CE8);
            goto applyKeys;

        motion_4CF8:
            // Clip 610.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x934CFC);
            goto applyKeys;

        motion_4D0C:
            // Clip 617.
            r.u64(a0, r(player));
            PES6_CALL(0x9B9C40, 0x934D0C);
            r.u64(at, r.s(keyFrame) < r.s(v0));
            if (r(at) == 0) goto motion_4D24;
            r.u64(interpolateKeys, 0);

        motion_4D24:
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.u64(a0, r(player));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0xA));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x934D34);
            goto applyKeys;

        motion_4D44:
            // Clips 353, 602, 941, 980.
            r.u64(a0, r(player));
            PES6_CALL(0x9B9C40, 0x934D44);
            r.u64(at, r.s(keyFrame) < r.s(v0));
            if (r(at) == 0) goto motion_6514;
            r.s32(a0, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v0, 0x51EB0000);
            r.u64(v0, r(v0) | 0x851F);
            r.u64(interpolateKeys, 0);
            r.s32(v1, r.u32(a0) << 3);
            r.s32(a0, r.u32(v1) - r.u32(a0));
            r.s32(v1, r.u32(a0) << 3);
            r.s32(v1, r.u32(v1) - r.u32(a0));
            r.s32(v1, r.u32(v1) << 1);
            multiply(c, 0, v0, v1);
            r.s32(v1, r.u32(v1) >> 31);
            r.u64(v0, c->hi);
            r.s32(v0, int32_t(r.u32(v0)) >> 5);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v0));
            goto applyKeys;

        motion_4D9C:
            // Clips 284, 979.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x934DA0);
            goto applyKeys;

        motion_4DB0:
            // Clip 984.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_4DB8:
            // Clips 946, 947.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x934DBC);
            goto applyKeys;

        motion_4DCC:
            // Clips 958, 959, 960, 961, 962.
            r.s32(v1, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v1, r.u32(v1) << 1);
            r.u64(at, r.s(keyFrame) < r.s(v1));
            if (r(at) == 0) goto motion_4E20;
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x51EB0000);
            r.u64(v1, r(v1) | 0x851F);
            r.s32(a0, r.u32(a1) << 3);
            r.s32(a1, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a1) << 3);
            r.s32(a0, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a0) << 1);
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 5);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));
            goto finishMotion;

        motion_4E20:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_4E28:
            // Clip 955.
            r.s32(v0, 0x44800000);
            f[1] = std::bit_cast<float>(r.u32(v0));
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32420));
            f[0] = g.read<float>(r.u32(v0));
            f[0] = ps2::mul(f[1], f[0]);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(a1, std::bit_cast<uint32_t>(f[0]));
            r.u64(a0, r(player));
            PES6_CALL(0xB00970, 0x934E44);
            goto finishMotion;

        motion_4E54:
            // Clips 948, 949, 950, 951, 952, 953, 954, 956, 957.
            r.s32(v1, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v1, r.u32(v1) << 1);
            r.u64(at, r.s(keyFrame) < r.s(v1));
            if (r(at) == 0) goto motion_6534;
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x51EB0000);
            r.u64(v1, r(v1) | 0x851F);
            r.s32(a0, r.u32(a1) << 3);
            r.s32(a1, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a1) << 3);
            r.s32(a0, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a0) << 1);
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 5);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));
            goto finishMotion;

        motion_4EA8:
            // Clips 345, 346, 347, 348, 349, 350, 500, 501, 601, 944, 945.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x934EAC);
            goto applyKeys;

        motion_4EBC:
            // Clip 291.
            r.u64(at, r.s(keyFrame) < 24);
            if (r(at) == 0) goto motion_6560;
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), 0u);
            goto finishMotion;

        motion_4ED0:
            // Clips 78, 370, 377, 441, 590.
            r.u64(a0, r(player));
            r.s32(a2, 8);
            PES6_CALL(fnApproachMotionSpeed, 0x934ED4);
            goto applyKeys;

        motion_4EE4:
            // Clip 351.
            r.u64(v0, r.s(keyFrame) < 30);
            if (r(v0) != 0) goto motion_4F18;
            r.s32(a2, g.read<uint8_t>(r.u32(t5) + 0x2D));
            r.u64(a1, r(interpolateKeys));
            r.s32(a0, -1);
            r.s32(v1, 398);
            r.s32(v0, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            if (r(a2)) SET_GPR_VEC(c, a1, g.reg128(a0));
            multiply(c, v1, a1, v1);
            r.u64(v1, r(v1) & 0xFFFF);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            g.write<uint16_t>(playerAddr() + offsetof(Player, heading), r.u32(v0));

        motion_4F18:
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(v0, g.read<uint16_t>(r.u32(v0) + 0xA));
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            goto applyKeys;

        motion_4F2C:
            // Clip 352.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_4F34:
            // Clip 432.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_4F3C:
            // Clip 334.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_4F44:
            // Clips 329, 330, 335, 336, 337, 338, 343.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x934F48);
            goto applyKeys;

        motion_4F58:
            // Clip 384.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_4F60:
            // Clip 385.
            r.u64(a0, r(player));
            r.s32(a1, 45);
            PES6_CALL(0xA9DFF0, 0x934F64);
            g.write<uint16_t>(playerAddr() + turnStep, r.u32(v0));
            r.u64(a0, r(interpolateKeys));
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v1, -1);
            r.s32(v0, g.read<uint16_t>(playerAddr() + turnStep));
            r.s32(a1, g.read<uint8_t>(r.u32(a1) + 0x2D));
            if (r(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
            multiply(c, v1, v0, a0);
            r.s32(v0, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            r.u64(v1, r(v1) & 0xFFFF);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint16_t>(playerAddr() + offsetof(Player, heading), r.u32(v0));
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(v0, g.read<uint16_t>(r.u32(v0) + 0xA));
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            goto applyKeys;

        motion_4FB0:
            // Clips 665, 669.
            r.s32(v1, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v1, r.u32(v1) << 1);
            r.u64(at, r.s(v1) < r.s(keyFrame));
            if (r(at) != 0) goto motion_6570;
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x51EB0000);
            r.u64(v1, r(v1) | 0x851F);
            r.s32(a0, r.u32(a1) << 1);
            r.s32(a0, r.u32(a0) + r.u32(a1));
            r.s32(a0, r.u32(a0) << 3);
            r.s32(a0, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a0) << 2);
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 5);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));
            r.s32(v1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v1));
            goto finishMotion;

        motion_500C:
            // Clip 660.
            r.u64(at, r.s(keyFrame) < 19);
            if (r(at) == 0) goto motion_6584;
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x51EB0000);
            r.u64(v1, r(v1) | 0x851F);
            r.s32(a0, r.u32(a1) << 4);
            r.s32(a1, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a1) << 2);
            r.s32(a0, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a0) << 1);
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 5);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));
            goto finishMotion;

        motion_5058:
            // Clip 661.
            r.u64(a0, r(player));
            r.s32(a1, 90);
            PES6_CALL(0xA9DFF0, 0x93505C);
            g.write<uint16_t>(playerAddr() + turnStep, r.u32(v0));
            r.u64(a1, r(interpolateKeys));
            r.s32(a2, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(a0, -1);
            r.s32(v1, g.read<uint16_t>(playerAddr() + turnStep));
            r.s32(a2, g.read<uint8_t>(r.u32(a2) + 0x2D));
            if (r(a2)) SET_GPR_VEC(c, a1, g.reg128(a0));
            multiply(c, a0, v1, a1);
            r.u64(at, r.s(keyFrame) < 13);
            r.s32(v1, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            r.u64(a0, r(a0) & 0xFFFF);
            r.s32(v1, r.u32(v1) - r.u32(a0));
            taken = r(at) == 0;
            g.write<uint16_t>(playerAddr() + offsetof(Player, heading), r.u32(v1));
            if (taken) goto motion_6594;
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x51EB0000);
            r.u64(v1, r(v1) | 0x851F);
            r.s32(a0, r.u32(a1) << 4);
            r.s32(a1, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a1) << 2);
            r.s32(a0, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a0) << 1);
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 5);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));
            goto finishMotion;

        motion_50DC:
            // Clip 648.
            r.s32(a1, g.read<uint8_t>(r.u32(t5) + 0x2D));
            r.u64(a0, r(interpolateKeys));
            r.s32(v0, g.read<uint16_t>(playerAddr() + turnStep));
            r.s32(v1, -1);
            if (r(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
            multiply(c, v1, v0, a0);
            r.s32(a2, 16);
            r.s32(sampleMode, 3);
            r.s32(v0, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            r.u64(v1, r(v1) & 0xFFFF);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            g.write<uint16_t>(playerAddr() + offsetof(Player, heading), r.u32(v0));
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0xA));
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x935118);
            goto applyKeys;

        motion_5128:
            // Clip 649.
            r.u64(a1, r(a3));
            r.u64(a0, r(player));
            PES6_CALL(0xA9DFF0, 0x93512C);
            g.write<uint16_t>(playerAddr() + turnStep, r.u32(v0));
            r.u64(a0, r(interpolateKeys));
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v1, -1);
            r.s32(v0, g.read<uint16_t>(playerAddr() + turnStep));
            r.s32(a1, g.read<uint8_t>(r.u32(a1) + 0x2D));
            if (r(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
            multiply(c, v1, v0, a0);
            r.s32(a2, 16);
            r.s32(v0, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            r.u64(v1, r(v1) & 0xFFFF);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            g.write<uint16_t>(playerAddr() + offsetof(Player, heading), r.u32(v0));
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0xA));
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x935174);
            goto applyKeys;

        motion_5184:
            // Clip 647.
            r.s32(a1, g.read<uint8_t>(r.u32(t5) + 0x2D));
            r.u64(a0, r(interpolateKeys));
            r.s32(v0, g.read<uint16_t>(playerAddr() + turnStep));
            r.s32(v1, -1);
            if (r(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
            multiply(c, v1, v0, a0);
            r.s32(v0, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            r.u64(v1, r(v1) & 0xFFFF);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            g.write<uint16_t>(playerAddr() + offsetof(Player, heading), r.u32(v0));
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0xA));
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x9351B8);
            goto applyKeys;

        motion_51C8:
            // Clips 434, 940.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x9351CC);
            goto applyKeys;

        motion_51DC:
            // Clips 413, 603, 655, 658, 822, 893, 939.
            r.s32(v0, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v0, r.u32(v0) << 1);
            r.u64(at, r.s(keyFrame) < r.s(v0));
            if (r(at) == 0) goto motion_51F4;
            r.u64(interpolateKeys, 0);

        motion_51F4:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_51FC:
            // Clips 608, 942, 943.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x935200);
            goto applyKeys;

        motion_5210:
            // Clip 609.
            r.u64(at, r.s(keyFrame) < 53);
            if (r(at) == 0) goto motion_5244;
            r.s32(a1, g.read<uint8_t>(r.u32(t5) + 0x2D));
            r.u64(a0, r(interpolateKeys));
            r.s32(v0, g.read<uint16_t>(playerAddr() + turnStep));
            r.s32(v1, -1);
            if (r(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
            multiply(c, v1, v0, a0);
            r.s32(v0, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            r.u64(v1, r(v1) & 0xFFFF);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            g.write<uint16_t>(playerAddr() + offsetof(Player, heading), r.u32(v0));

        motion_5244:
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(v0, g.read<uint16_t>(r.u32(v0) + 0xA));
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 2));
            r.s32(v0, r.u32(v0) << 1);
            r.u64(at, r.s(keyFrame) < r.s(v0));
            if (r(at) == 0) goto applyKeys;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_5278:
            // Clip 919.
            r.u64(a0, r(player));
            r.s32(a2, 10);
            PES6_CALL(fnApproachMotionSpeed, 0x93527C);
            goto applyKeys;

        motion_528C:
            // Clip 389.
            r.u64(a0, r(player));
            r.s32(a2, 10);
            PES6_CALL(fnApproachMotionSpeed, 0x935290);
            goto applyKeys;

        motion_52A0:
            // Clips 380, 391, 393.
            r.u64(a0, r(player));
            r.s32(a2, 4);
            PES6_CALL(fnApproachMotionSpeed, 0x9352A4);
            goto applyKeys;

        motion_52B4:
            // Clip 460.
            r.u64(v0, r.s(keyFrame) < 50);
            if (r(v0) != 0) goto applyKeys;
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_52C8:
            // Clips 382, 383.
            r.u64(a0, r(player));
            r.s32(a2, 8);
            PES6_CALL(fnApproachMotionSpeed, 0x9352CC);
            goto applyKeys;

        motion_52DC:
            // Clip 358.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_52E4:
            // Clip 920.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x9352E8);
            goto applyKeys;

        motion_52F8:
            // Clip 917.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x9352FC);
            goto applyKeys;

        motion_530C:
            // Clip 916.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x935310);
            goto applyKeys;

        motion_5320:
            // Clip 925.
            r.u64(a0, r(player));
            r.s32(a2, 96);
            r.s32(sampleMode, 2);
            PES6_CALL(fnApproachMotionSpeed, 0x935328);
            goto applyKeys;

        motion_5338:
            // Clip 596.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x93533C);
            goto applyKeys;

        motion_534C:
            // Clip 595.
            r.s32(v0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(v1, r.u32(a1) - 0x600);
            r.u64(v0, r.s(v0) < r.s(v1));
            if (r(v0) != 0) goto motion_65B4;

        motion_5360:
            r.s32(v1, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, 0x42200000);
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[1] = g.read<float>(r.u32(v1) + 0x38);
            r.compare(FPU_C_OLT_S(f[1], f[0]));
            if ((c->fcr31 & 0x800000)) goto applyKeys;
            r.s32(v0, g.read<uint32_t>(r.u32(v1) + 4));
            r.s32(v0, g.read<uint16_t>(r.u32(v0) + 0xA));
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            goto applyKeys;

        motion_538C:
            // Clip 459.
            f[0] = std::bit_cast<float>(r.u32(s3));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            if (!(c->fcr31 & 0x800000)) goto motion_65BC;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_53AC:
            // Clip 557.
            r.s32(sampleMode, 2);

        motion_53B0:
            // Clips 44, 80, 498, 559, 560, 721, 923.
            r.s32(a1, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.u64(a0, r(player));
            PES6_CALL(0xA9B270, 0x9353B4);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            r.s32(v1, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, 0x66660000);
            r.u64(v0, r(v0) | 0x6667);
            r.s32(v1, g.read<uint32_t>(r.u32(v1) + 4));
            r.s32(a0, g.read<uint16_t>(r.u32(v1) + 0xA));
            r.s32(v1, r.u32(a0) << 3);
            r.s32(v1, r.u32(v1) - r.u32(a0));
            multiply(c, 0, v0, v1);
            r.s32(v1, r.u32(v1) >> 31);
            r.u64(v0, c->hi);
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(v0, int32_t(r.u32(v0)) >> 2);
            r.s32(a1, r.u32(v0) + r.u32(v1));
            PES6_CALL(fnMaxSigned, 0x9353F4);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            goto applyKeys;

        motion_5404:
            // Clip 588.
            r.s32(v0, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v0, r.u32(v0) << 1);
            r.u64(v0, r.s(keyFrame) < r.s(v0));
            if (r(v0) != 0) goto applyKeys;
            r.s32(v0, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            r.u64(interpolateKeys, 0);
            g.write<uint16_t>(playerAddr() + offsetof(Player, moveDir), r.u32(v0));
            goto applyKeys;

        motion_5428:
            // Clip 381.
            r.s32(a1, g.read<uint8_t>(r.u32(t5) + 0x2D));
            r.u64(a0, r(interpolateKeys));
            r.s32(v0, g.read<uint16_t>(playerAddr() + turnStep));
            r.s32(v1, -1);
            if (r(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
            multiply(c, v1, v0, a0);
            r.s32(a2, 16);
            r.s32(v0, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            r.u64(v1, r(v1) & 0xFFFF);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint16_t>(playerAddr() + offsetof(Player, heading), r.u32(v0));
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0xA));
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x935460);
            goto applyKeys;

        motion_5470:
            // Clips 298, 365.
            r.s32(a1, g.read<uint8_t>(r.u32(t5) + 0x2D));
            r.s32(a0, 1);
            r.s32(v0, g.read<uint16_t>(playerAddr() + turnStep));
            r.s32(v1, -1);
            if (r(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
            multiply(c, v1, v0, a0);
            r.s32(a2, 16);
            r.s32(v0, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            r.u64(v1, r(v1) & 0xFFFF);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint16_t>(playerAddr() + offsetof(Player, heading), r.u32(v0));
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0xA));
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x9354A8);
            goto applyKeys;

        motion_54B8:
            // Clip 293.
            r.u64(a2, r(v1));
            r.s32(a1, r.u32(a1) - 0x400);
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x9354C0);
            goto applyKeys;

        motion_54D0:
            // Clip 388.
            r.u64(a2, r(v1));
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x9354D4);
            goto applyKeys;

        motion_54E4:
            // Clip 591.
            r.u64(v0, r.s(keyFrame) < 16);
            if (r(v0) != 0) goto applyKeys;
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            r.u64(interpolateKeys, 0);
            r.s32(v0, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            g.write<uint16_t>(playerAddr() + offsetof(Player, moveDir), r.u32(v0));
            goto applyKeys;

        motion_5504:
            // Clip 593.
            r.s32(a1, g.read<uint8_t>(r.u32(t5) + 0x2D));
            r.u64(a0, r(interpolateKeys));
            r.s32(v0, g.read<uint16_t>(playerAddr() + turnStep));
            r.s32(v1, -1);
            if (r(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
            multiply(c, v1, v0, a0);
            r.s32(a2, 16);
            r.s32(v0, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            r.u64(v1, r(v1) & 0xFFFF);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint16_t>(playerAddr() + offsetof(Player, heading), r.u32(v0));
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0xA));
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x93553C);
            goto applyKeys;

        motion_554C:
            // Clips 436, 439, 440, 633, 635, 636, 637, 770, 827, 888.
            f[0] = std::bit_cast<float>(r.u32(s3));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            if (!(c->fcr31 & 0x800000)) goto motion_65C4;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_556C:
            // Clips 740, 746, 747, 748, 910.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_5574:
            // Clip 628.
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x935574);
            goto applyKeys;

        motion_5584:
            // Clips 306, 629, 630, 631, 632, 638.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_558C:
            // Clips 263, 275, 651, 652, 668.
            r.u64(a0, r(player));
            r.s32(a2, 8);
            PES6_CALL(fnApproachMotionSpeed, 0x935590);
            goto applyKeys;

        motion_55A0:
            // Clips 237, 253, 255, 256, 278, 409.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) == 0) goto motion_65F4;
            r.s32(v0, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v0, r.u32(v0) << 1);
            r.u64(at, r.s(v0) < r.s(keyFrame));
            if (r(at) != 0) goto motion_65FC;
            r.s32(a0, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v0, 0x51EB0000);
            r.u64(v0, r(v0) | 0x851F);
            r.u64(interpolateKeys, 0);
            r.s32(v1, r.u32(a0) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v1, r.u32(v1) << 5);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            multiply(c, 0, v0, v1);
            r.s32(v1, r.u32(v1) >> 31);
            r.u64(v0, c->hi);
            r.s32(v0, int32_t(r.u32(v0)) >> 5);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v0));
            goto applyKeys;

        motion_5600:
            // Clips 927, 928.
            r.u64(a0, r(player));
            r.s32(a2, 8);
            PES6_CALL(fnApproachMotionSpeed, 0x935604);
            r.s32(sampleMode, 3);
            goto applyKeys;

        motion_5614:
            // Clip 368.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto applyKeys;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_5628:
            // Clip 760.
            r.s32(sampleMode, 3);
            goto applyKeys;

        motion_5630:
            // Clips 366, 762.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_6610;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_5644:
            // Clip 768.
            r.s32(a0, g.read<uint8_t>(playerAddr() + offsetof(Player, actionClass)));
            r.s32(v1, 26);
            if (r(a0) != r(v1)) goto motion_6618;
            r.s32(a0, g.read<uint16_t>(playerAddr() + subAction));
            r.s32(v1, 2);
            if (r(a0) != r(v1)) goto motion_6618;
            f[0] = std::bit_cast<float>(r.u32(s3));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            if (!(c->fcr31 & 0x800000)) goto motion_5684;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_5684:
            r.u64(a0, r(player));
            r.s32(a2, 4);
            PES6_CALL(fnApproachMotionSpeed, 0x935688);
            goto applyKeys;

        motion_5698:
            // Clips 448, 556, 750.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_662C;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_56AC:
            // Clip 769.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) == 0) goto finishMotion;
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, actionClass)));
            r.s32(v0, 26);
            if (r(v1) != r(v0)) goto motion_6640;
            r.s32(v1, g.read<uint16_t>(playerAddr() + subAction));
            r.s32(v0, 2);
            if (r(v1) != r(v0)) goto motion_6640;
            r.s32(v0, g.read<uint8_t>(playerAddr() + 0x5D));
            if (r.s(v0) < 0) goto motion_56F0;
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            goto motion_570C;

        motion_56F0:
            r.s32(v1, r.u32(v0) >> 1);
            r.u64(v0, r(v0) & 1);
            r.u64(v1, r(v1) | r(v0));
            f[0] = std::bit_cast<float>(r.u32(v1));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            f[0] = ps2::add(f[0], f[0]);

        motion_570C:
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            if (!(c->fcr31 & 0x800000)) goto motion_6640;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_5720:
            // Clips 751, 763, 765.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            r.s32(sampleMode, 4);
            goto applyKeys;

        motion_572C:
            // Clip 753.
            r.s32(v1, g.read<uint8_t>(playerAddr() + 0x5D));
            r.u64(at, r.s(keyFrame) < r.s(v1));
            if (r(at) == 0) goto motion_6654;
            goto finishMotion;

        motion_5744:
            // Clip 410.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x935748);
            r.u64(a0, r(player));
            r.s32(a1, 256);
            PES6_CALL(0x9F42B0, 0x935754);
            goto applyKeys;

        motion_5764:
            // Clip 430.
            r.u64(at, r.s(keyFrame) < 36);
            if (r(at) == 0) goto motion_5774;
            r.u64(interpolateKeys, 0);

        motion_5774:
            // Clip 479.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x935778);
            r.u64(a0, r(player));
            r.s32(a1, 256);
            PES6_CALL(0x9F42B0, 0x935784);
            goto applyKeys;

        motion_5794:
            // Clip 427.
            r.u64(a0, r(player));
            r.s32(a1, 90);
            PES6_CALL(0xA9DFF0, 0x935798);
            g.write<uint16_t>(playerAddr() + turnStep, r.u32(v0));
            r.u64(a0, r(interpolateKeys));
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v1, -1);
            r.s32(v0, g.read<uint16_t>(playerAddr() + turnStep));
            r.s32(a1, g.read<uint8_t>(r.u32(a1) + 0x2D));
            if (r(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
            multiply(c, v1, v0, a0);
            r.s32(a2, 16);
            r.s32(v0, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            r.u64(v1, r(v1) & 0xFFFF);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            g.write<uint16_t>(playerAddr() + offsetof(Player, heading), r.u32(v0));
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0xA));
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x9357E0);
            r.u64(a0, r(player));
            r.s32(a1, 256);
            PES6_CALL(0x9F42B0, 0x9357EC);
            goto applyKeys;

        motion_57FC:
            // Clip 429.
            r.u64(at, r.s(keyFrame) < 29);
            if (r(at) == 0) goto motion_583C;
            r.s32(v0, 585);
            r.u64(a0, r(interpolateKeys));
            g.write<uint16_t>(playerAddr() + turnStep, r.u32(v0));
            r.s32(v1, -1);
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, g.read<uint16_t>(playerAddr() + turnStep));
            r.s32(a1, g.read<uint8_t>(r.u32(a1) + 0x2D));
            if (r(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
            multiply(c, v1, v0, a0);
            r.s32(v0, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            r.u64(v1, r(v1) & 0xFFFF);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            g.write<uint16_t>(playerAddr() + offsetof(Player, heading), r.u32(v0));

        motion_583C:
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.u64(a0, r(player));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0xA));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x93584C);
            r.u64(a0, r(player));
            r.s32(a1, 256);
            PES6_CALL(0x9F42B0, 0x935858);
            goto applyKeys;

        motion_5868:
            // Clip 605.
            r.u64(a0, r(player));
            r.s32(a2, 32);
            PES6_CALL(fnApproachMotionSpeed, 0x93586C);
            r.u64(a0, r(player));
            r.s32(a1, 256);
            r.s32(sampleMode, 3);
            PES6_CALL(0x9F42B0, 0x93587C);
            goto applyKeys;

        motion_588C:
            // Clip 426.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x935890);
            r.u64(a0, r(player));
            r.s32(a1, 256);
            PES6_CALL(0x9F42B0, 0x93589C);
            r.u64(sampleMode, r(interpolateKeys));
            goto applyKeys;

        motion_58AC:
            // Clip 428.
            r.s32(a1, g.read<uint8_t>(r.u32(t5) + 0x2D));
            r.u64(a0, r(interpolateKeys));
            r.s32(v0, g.read<uint16_t>(playerAddr() + turnStep));
            r.s32(v1, -1);
            if (r(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
            multiply(c, v1, v0, a0);
            r.s32(a1, 256);
            r.s32(v0, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            r.u64(v1, r(v1) & 0xFFFF);
            r.u64(a0, r(player));
            r.s32(v0, r.u32(v0) - r.u32(v1));
            g.write<uint16_t>(playerAddr() + offsetof(Player, heading), r.u32(v0));
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(v0, g.read<uint16_t>(r.u32(v0) + 0xA));
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            PES6_CALL(0x9F42B0, 0x9358E8);
            goto applyKeys;

        motion_58F8:
            // Clip 425.
            r.u64(at, r.s(keyFrame) < 34);
            if (r(at) == 0) goto motion_6664;
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x51EB0000);
            r.u64(v1, r(v1) | 0x851F);
            r.s32(a0, r.u32(a1) << 1);
            r.s32(a0, r.u32(a0) + r.u32(a1));
            r.s32(a0, r.u32(a0) << 5);
            r.s32(a0, r.u32(a0) + r.u32(a1));
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 5);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));
            goto finishMotion;

        motion_5940:
            // Clips 116, 117, 271, 272, 273.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x935944);
            goto applyKeys;

        motion_5954:
            // Clip 756.
            r.s32(v1, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v1, r.u32(v1) << 1);
            r.u64(at, r.s(keyFrame) < r.s(v1));
            if (r(at) == 0) goto motion_59A4;
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x51EB0000);
            r.u64(v1, r(v1) | 0x851F);
            r.s32(a0, r.u32(a1) << 5);
            r.s32(a1, r.u32(a0) + r.u32(a1));
            r.s32(a0, r.u32(a1) << 2);
            r.s32(a0, r.u32(a0) - r.u32(a1));
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 5);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));
            goto finishMotion;

        motion_59A4:
            // Clips 112, 113, 114, 115.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_59AC:
            // Clip 4.
            r.u64(at, r.s(keyFrame) < 23);
            if (r(at) == 0) goto motion_667C;
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x51EB0000);
            r.u64(v1, r(v1) | 0x851F);
            r.s32(a0, r.u32(a1) << 1);
            r.s32(a0, r.u32(a0) + r.u32(a1));
            r.s32(a0, r.u32(a0) << 5);
            r.s32(a0, r.u32(a0) + r.u32(a1));
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 5);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));
            r.s32(v1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v1));
            goto finishMotion;

        motion_59FC:
            // Clip 5.
            r.u64(at, r.s(keyFrame) < 23);
            if (r(at) == 0) goto motion_6690;
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x51EB0000);
            r.u64(v1, r(v1) | 0x851F);
            r.s32(a0, r.u32(a1) << 1);
            r.s32(a0, r.u32(a0) + r.u32(a1));
            r.s32(a0, r.u32(a0) << 5);
            r.s32(a0, r.u32(a0) + r.u32(a1));
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 5);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));
            r.s32(v1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v1));
            goto finishMotion;

        motion_5A4C:
            // Clips 7, 8.
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, actionClass)));
            r.s32(v0, 26);
            if (r(v1) != r(v0)) goto motion_66A4;
            r.s32(v1, g.read<uint16_t>(playerAddr() + subAction));
            r.s32(v0, 2);
            if (r(v1) != r(v0)) goto motion_66A4;
            r.s32(v0, g.read<uint8_t>(playerAddr() + 0x5D));
            if (r.s(v0) < 0) goto motion_5A84;
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            goto motion_5AA0;

        motion_5A84:
            r.s32(v1, r.u32(v0) >> 1);
            r.u64(v0, r(v0) & 1);
            r.u64(v1, r(v1) | r(v0));
            f[0] = std::bit_cast<float>(r.u32(v1));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            f[0] = ps2::add(f[0], f[0]);

        motion_5AA0:
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            if (!(c->fcr31 & 0x800000)) goto motion_66A4;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_5AB4:
            // Clips 6, 541, 542.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x935AB8);
            goto applyKeys;

        motion_5AC8:
            // Clips 264, 265.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_5AD0:
            // Clips 132, 154, 155, 156, 163.
            r.s32(v1, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v1, r.u32(v1) << 1);
            r.u64(at, r.s(v1) < r.s(keyFrame));
            if (r(at) != 0) goto motion_66B8;
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x51EB0000);
            r.u64(v1, r(v1) | 0x851F);
            r.s32(a0, r.u32(a1) << 5);
            r.s32(a1, r.u32(a0) + r.u32(a1));
            r.s32(a0, r.u32(a1) << 2);
            r.s32(a0, r.u32(a0) - r.u32(a1));
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 5);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));
            r.s32(v1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v1));
            goto finishMotion;

        motion_5B28:
            // Clips 725, 726, 727, 733, 734.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_66CC;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_5B3C:
            // Clips 731, 732.
            r.u64(at, r.s(keyFrame) < r.s(s3));
            if (r(at) == 0) goto motion_66E0;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_5B50:
            // Clips 729, 730.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            taken = r(at) == 0;
            r.u64(interpolateKeys, 0);
            if (taken) goto applyKeys;
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x935B60);
            r.s32(sampleMode, 1);
            goto applyKeys;

        motion_5B70:
            // Clip 728.
            r.s32(v0, g.read<uint8_t>(playerAddr() + 0x5D));
            r.u64(at, r.s(v0) < r.s(keyFrame));
            if (r(at) != 0) goto motion_66E8;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_5B88:
            // Clips 508, 509, 512, 645, 646.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_5B90:
            // Clips 653, 654, 670, 671, 672, 673, 674, 675, 676, 677, 678, 679, 680, 681.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_5B98:
            // Clips 179, 180, 181, 577, 578.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x935B9C);
            goto applyKeys;

        motion_5BAC:
            // Clip 775.
            r.u64(at, r.s(keyFrame) < 41);
            if (r(at) == 0) goto motion_5BBC;
            r.u64(interpolateKeys, 0);

        motion_5BBC:
            // Clips 773, 777, 779.
            r.s32(v0, 0x590000);
            r.s32(v1, 1);
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x1BB7));
            if (r(v0) != r(v1)) goto motion_5BD8;
            r.s32(sampleMode, 2);
            goto motion_5BDC;

        motion_5BD8:
            r.s32(sampleMode, 4);

        motion_5BDC:
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x935BE0);
            goto applyKeys;

        motion_5BF0:
            // Clips 399, 449, 515, 563, 774, 776, 778.
            r.s32(v0, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v0, r.u32(v0) << 1);
            r.u64(at, r.s(v0) < r.s(keyFrame));
            if (r(at) != 0) goto motion_66FC;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_5C0C:
            // Clips 280, 412, 415, 416, 902, 903, 904, 906, 907, 921.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_5C14:
            // Clips 458, 644, 905.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) == 0) goto finishMotion;
            r.s32(v0, g.read<uint8_t>(r.u32(t4) + 2));
            r.s32(v0, r.u32(v0) << 1);
            r.u64(at, r.s(v0) < r.s(keyFrame));
            if (r(at) != 0) goto motion_5C38;
            r.u64(interpolateKeys, 0);

        motion_5C38:
            r.u64(a0, r(player));
            r.s32(a2, 32);
            PES6_CALL(fnApproachMotionSpeed, 0x935C3C);
            goto applyKeys;

        motion_5C4C:
            // Clip 57.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_6710;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_5C60:
            // Clips 54, 56.
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_6808;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        motion_5C74:
            // Clips 387, 390, 507, 742, 743, 744, 745.
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            goto applyKeys;

        motion_5C7C:
            // Clip 738.
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x935C80);
            goto applyKeys;

        checkActionFrame:
            // For action 26/2 compare the unrounded frame to the player's threshold.
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, actionClass)));
            r.s32(v0, 26);
            if (r(v1) != r(v0)) goto motion_6814;
            r.s32(v1, g.read<uint16_t>(playerAddr() + subAction));
            r.s32(v0, 2);
            if (r(v1) != r(v0)) goto motion_6814;
            r.s32(v0, g.read<uint8_t>(playerAddr() + 0x5D));
            if (r.s(v0) < 0) goto motion_5CC8;
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            goto motion_5CE4;

        motion_5CC8:
            r.s32(v1, r.u32(v0) >> 1);
            r.u64(v0, r(v0) & 1);
            r.u64(v1, r(v1) | r(v0));
            f[0] = std::bit_cast<float>(r.u32(v1));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            f[0] = ps2::add(f[0], f[0]);

        motion_5CE4:
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            if (!(c->fcr31 & 0x800000)) goto motion_6814;
            r.u64(interpolateKeys, 0);
            goto applyKeys;

        unlistedMotion:
            // No movement rule for this clip.
            goto finishMotion;

        applyKeys:
            // Pass the speed scale already stored on the player to the common key sampler.
            r.u64(a3, r(angleOffset) & 0xFFFF);

        sampleKeys:
            r.u64(a0, r(player));
            r.u64(a1, r(interpolateKeys));
            r.u64(t0, r(sampleMode));
            r.s32(a2, 1);
            PES6_CALL(fnSampleMotion, 0x935D10);
            goto finishMotion;

        floorStride:
            // Enforce the lower bound with the same condition adjustment.
            r.s32(v0, 4352);
            r.s32(a1, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnMaxSigned, 0x935D24);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            PES6_BACK(0x935D2C, 0x935D00);
            goto applyKeys;

        coastStride:
            // Keep 99 percent of the signed speed.
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x51EB0000);
            r.u64(v1, r(v1) | 0x851F);
            r.s32(a0, r.u32(a1) << 5);
            r.s32(a1, r.u32(a0) + r.u32(a1));
            r.s32(a0, r.u32(a1) << 2);
            r.s32(a0, r.u32(a0) - r.u32(a1));
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 5);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));
            goto finishMotion;

        brakeStride:
            // Keep 90 percent of the signed speed.
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x51EB0000);
            r.u64(v1, r(v1) | 0x851F);
            r.s32(a0, r.u32(a1) << 4);
            r.s32(a1, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a1) << 2);
            r.s32(a0, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a0) << 1);
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 5);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(playerAddr() + offsetof(Player, speed), r.u32(v1));
            goto finishMotion;

        motion_5DB0:
            r.u64(a0, r(player));
            r.s32(a2, 32);
            PES6_CALL(fnApproachMotionSpeed, 0x935DB4);
            PES6_BACK(0x935DBC, 0x932E84);
            goto motion_2E84;

        motion_5DC4:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            PES6_BACK(0x935DC4, 0x935D00);
            goto applyKeys;

        motion_5DCC:
            r.u64(a0, r(player));
            r.s32(a2, 8);
            PES6_CALL(fnApproachMotionSpeed, 0x935DD0);
            PES6_BACK(0x935DD8, 0x935D00);
            goto applyKeys;

        motion_5DE0:
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x935DE0);
            PES6_BACK(0x935DE8, 0x935D00);
            goto applyKeys;

        motion_5DF0:
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x935DF4);
            PES6_BACK(0x935DFC, 0x935D00);
            goto applyKeys;

        motion_5E04:
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x935E08);
            PES6_BACK(0x935E10, 0x935D00);
            goto applyKeys;

        motion_5E18:
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x935E1C);
            PES6_BACK(0x935E24, 0x935D00);
            goto applyKeys;

        motion_5E2C:
            r.s32(v0, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            r.u64(a0, r(player));
            r.s32(a2, 8);
            g.write<uint16_t>(playerAddr() + offsetof(Player, moveDir), r.u32(v0));
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0xA));
            r.u64(interpolateKeys, 0);
            PES6_CALL(fnApproachMotionSpeed, 0x935E48);
            PES6_BACK(0x935E50, 0x935D00);
            goto applyKeys;

        motion_5E58:
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x935E5C);
            PES6_BACK(0x935E64, 0x935D00);
            goto applyKeys;

        motion_5E6C:
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x935E70);
            PES6_BACK(0x935E78, 0x935D00);
            goto applyKeys;

        motion_5E80:
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x935E84);
            PES6_BACK(0x935E8C, 0x935D00);
            goto applyKeys;

        motion_5E94:
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x935E98);
            PES6_BACK(0x935EA0, 0x935D00);
            goto applyKeys;

        motion_5EA8:
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x935EAC);
            PES6_BACK(0x935EB4, 0x935D00);
            goto applyKeys;

        motion_5EBC:
            r.s32(v0, g.read<uint32_t>(playerAddr() + 0x54));
            r.u64(v1, r(a1) & 0xFFFF);
            multiply(c, a0, v0, v1);
            r.s32(v0, 0xAD510000);
            r.u64(v0, r(v0) | 0x7F33);
            multiply(c, 0, v0, a0);
            r.s32(v1, r.u32(a0) >> 31);
            r.u64(v0, c->hi);
            r.s32(v0, r.u32(v0) + r.u32(a0));
            r.s32(v0, int32_t(r.u32(v0)) >> 12);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            PES6_BACK(0x935EEC, 0x935D00);
            goto applyKeys;

        motion_5EF4:
            r.s32(v0, g.read<uint32_t>(playerAddr() + 0x54));
            r.u64(v1, r(a1) & 0xFFFF);
            multiply(c, a0, v0, v1);
            r.s32(v0, 0xAD510000);
            r.u64(v0, r(v0) | 0x7F33);
            multiply(c, 0, v0, a0);
            r.s32(v1, r.u32(a0) >> 31);
            r.u64(v0, c->hi);
            r.s32(v0, r.u32(v0) + r.u32(a0));
            r.s32(v0, int32_t(r.u32(v0)) >> 12);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            PES6_BACK(0x935F24, 0x935D00);
            goto applyKeys;

        motion_5F2C:
            r.s32(v0, g.read<uint32_t>(playerAddr() + 0x54));
            r.u64(v1, r(a1) & 0xFFFF);
            multiply(c, a0, v0, v1);
            r.s32(v0, 0xAD510000);
            r.u64(v0, r(v0) | 0x7F33);
            multiply(c, 0, v0, a0);
            r.s32(v1, r.u32(a0) >> 31);
            r.u64(v0, c->hi);
            r.s32(v0, r.u32(v0) + r.u32(a0));
            r.s32(v0, int32_t(r.u32(v0)) >> 12);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            PES6_BACK(0x935F5C, 0x935D00);
            goto applyKeys;

        motion_5F64:
            r.s32(v0, g.read<uint32_t>(playerAddr() + 0x54));
            r.u64(v1, r(a1) & 0xFFFF);
            multiply(c, a1, v0, v1);
            r.s32(v0, 0xAD510000);
            r.u64(v0, r(v0) | 0x7F33);
            multiply(c, 0, v0, a1);
            r.s32(v1, r.u32(a1) >> 31);
            r.u64(v0, c->hi);
            r.u64(a0, r(player));
            r.s32(a2, 16);
            r.s32(v0, r.u32(v0) + r.u32(a1));
            r.s32(v0, int32_t(r.u32(v0)) >> 12);
            r.s32(a1, r.u32(v0) + r.u32(v1));
            PES6_CALL(fnApproachMotionSpeed, 0x935F98);
            PES6_BACK(0x935FA0, 0x935D00);
            goto applyKeys;

        motion_5FA8:
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x935FAC);
            PES6_BACK(0x935FB4, 0x935D00);
            goto applyKeys;

        motion_5FBC:
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x936004);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(a1, c->hi);
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(a1, int32_t(r.u32(a1)) >> 2);
            r.s32(a1, r.u32(a1) + r.u32(a2));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(v1, r.u32(v1) + 0x1E);
            r.s32(a2, r.u32(v1) - r.u32(a1));
            r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0xA));
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x936044);
            PES6_BACK(0x93604C, 0x935D00);
            goto applyKeys;

        motion_6054:
            r.s32(v0, g.read<uint32_t>(playerAddr() + 0x54));
            r.u64(v1, r(a1) & 0xFFFF);
            multiply(c, a0, v0, v1);
            r.s32(v0, 0xAD510000);
            r.u64(v0, r(v0) | 0x7F33);
            multiply(c, 0, v0, a0);
            r.s32(v1, r.u32(a0) >> 31);
            r.u64(v0, c->hi);
            r.s32(v0, r.u32(v0) + r.u32(a0));
            r.s32(v0, int32_t(r.u32(v0)) >> 12);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            PES6_BACK(0x936084, 0x935D00);
            goto applyKeys;

        motion_608C:
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x9360D4);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(a1, g.read<uint32_t>(playerAddr() + 0x54));
            r.u64(a0, r(player));
            r.s32(v1, int32_t(r.u32(v1)) >> 2);
            r.s32(v1, r.u32(v1) + r.u32(a2));
            r.s32(v0, r.u32(v0) + 0x1E);
            r.s32(a2, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnApproachMotionSpeed, 0x93610C);
            PES6_BACK(0x936114, 0x935D00);
            goto applyKeys;

        motion_611C:
            r.u64(interpolateKeys, 0);
            PES6_BACK(0x93611C, 0x935D00);
            goto applyKeys;

        motion_6124:
            // Here s0 holds the bearing to the ball. Turn travel before disabling interpolation.
            r.s32(a1, g.read<uint16_t>(playerAddr() + offsetof(Player, moveDir)));
            r.u64(a0, r(interpolateKeys));
            r.s32(a2, 3072);
            PES6_CALL(fnTurnAtTickRate, 0x93612C);
            g.write<uint16_t>(playerAddr() + offsetof(Player, moveDir), r.u32(v0));
            r.u64(interpolateKeys, 0);

        motion_613C:
            // Scale the player's +54 speed by the clip coefficient.
            r.s32(v1, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, g.read<uint32_t>(playerAddr() + 0x54));
            r.s32(v1, g.read<uint32_t>(r.u32(v1) + 4));
            r.s32(v1, g.read<uint16_t>(r.u32(v1) + 0xA));
            multiply(c, a0, v0, v1);
            r.s32(v0, 0xAD510000);
            r.u64(v0, r(v0) | 0x7F33);
            multiply(c, 0, v0, a0);
            r.s32(v1, r.u32(a0) >> 31);
            r.u64(v0, c->hi);
            r.s32(v0, r.u32(v0) + r.u32(a0));
            r.s32(v0, int32_t(r.u32(v0)) >> 12);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            PES6_BACK(0x936174, 0x935D00);
            goto applyKeys;

        motion_617C:
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x9361C4);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(a1, c->hi);
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v1, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(a1, int32_t(r.u32(a1)) >> 2);
            r.s32(a1, r.u32(a1) + r.u32(a2));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(v1, r.u32(v1) + 0x1E);
            r.s32(a2, r.u32(v1) - r.u32(a1));
            r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0xA));
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x936204);
            PES6_BACK(0x93620C, 0x935D00);
            goto applyKeys;

        motion_6214:
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x93625C);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(a1, c->hi);
            r.s32(v1, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(a0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, g.read<uint32_t>(playerAddr() + 0x54));
            r.s32(a1, int32_t(r.u32(a1)) >> 2);
            r.s32(a1, r.u32(a1) + r.u32(a2));
            r.s32(v1, g.read<uint32_t>(r.u32(v1) + 4));
            r.s32(a0, r.u32(a0) + 0x1E);
            r.s32(a2, r.u32(a0) - r.u32(a1));
            r.s32(v1, g.read<uint16_t>(r.u32(v1) + 0xA));
            multiply(c, a1, v0, v1);
            r.s32(v0, 0xAD510000);
            r.u64(v0, r(v0) | 0x7F33);
            multiply(c, 0, v0, a1);
            r.s32(v1, r.u32(a1) >> 31);
            r.u64(v0, c->hi);
            r.u64(a0, r(player));
            r.s32(v0, r.u32(v0) + r.u32(a1));
            r.s32(v0, int32_t(r.u32(v0)) >> 12);
            r.s32(a1, r.u32(v0) + r.u32(v1));
            PES6_CALL(fnApproachMotionSpeed, 0x9362C8);
            PES6_BACK(0x9362D0, 0x935D00);
            goto applyKeys;

        motion_62D8:
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x936320);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(a1, c->hi);
            r.s32(v1, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(a0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(v0, g.read<uint32_t>(playerAddr() + 0x54));
            r.s32(a1, int32_t(r.u32(a1)) >> 2);
            r.s32(a1, r.u32(a1) + r.u32(a2));
            r.s32(v1, g.read<uint32_t>(r.u32(v1) + 4));
            r.s32(a0, r.u32(a0) + 0x1E);
            r.s32(a2, r.u32(a0) - r.u32(a1));
            r.s32(v1, g.read<uint16_t>(r.u32(v1) + 0xA));
            multiply(c, a1, v0, v1);
            r.s32(v0, 0xAD510000);
            r.u64(v0, r(v0) | 0x7F33);
            multiply(c, 0, v0, a1);
            r.s32(v1, r.u32(a1) >> 31);
            r.u64(v0, c->hi);
            r.u64(a0, r(player));
            r.s32(v0, r.u32(v0) + r.u32(a1));
            r.s32(v0, int32_t(r.u32(v0)) >> 12);
            r.s32(a1, r.u32(v0) + r.u32(v1));
            PES6_CALL(fnApproachMotionSpeed, 0x93638C);
            r.s32(a1, g.read<uint32_t>(playerAddr() + 0x54));
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            PES6_CALL(fnMinSigned, 0x936398);
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            PES6_BACK(0x9363A0, 0x935D00);
            goto applyKeys;

        motion_63A8:
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x9363F0);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.s32(a1, g.read<uint32_t>(playerAddr() + 0x54));
            r.u64(a0, r(player));
            r.s32(v1, int32_t(r.u32(v1)) >> 2);
            r.s32(v1, r.u32(v1) + r.u32(a2));
            r.s32(v0, r.u32(v0) + 0x1E);
            r.s32(a2, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnApproachMotionSpeed, 0x936428);
            PES6_BACK(0x936430, 0x935D00);
            goto applyKeys;

        motion_6438:
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x93643C);
            PES6_BACK(0x936444, 0x935D00);
            goto applyKeys;

        motion_644C:
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x936450);
            PES6_BACK(0x936458, 0x935D00);
            goto applyKeys;

        motion_6460:
            r.u64(a0, r(player));
            r.u64(a1, r(t3));
            PES6_CALL(0xB00970, 0x936464);
            goto finishMotion;

        motion_6474:
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(sampleMode, 5);
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(v0, g.read<uint16_t>(r.u32(v0) + 0xA));
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            PES6_BACK(0x936484, 0x935D00);
            goto applyKeys;

        motion_648C:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            r.s32(sampleMode, 5);
            PES6_BACK(0x936490, 0x935D00);
            goto applyKeys;

        motion_6498:
            r.u64(a0, r(player));
            r.s32(a2, 8);
            PES6_CALL(fnApproachMotionSpeed, 0x93649C);
            PES6_BACK(0x9364A4, 0x935D00);
            goto applyKeys;

        motion_64AC:
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x9364B0);
            PES6_BACK(0x9364B8, 0x935D00);
            goto applyKeys;

        motion_64C0:
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x9364C4);
            PES6_BACK(0x9364CC, 0x935D00);
            goto applyKeys;

        motion_64D4:
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x9364D8);
            PES6_BACK(0x9364E0, 0x935D00);
            goto applyKeys;

        motion_64E8:
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x9364EC);
            PES6_BACK(0x9364F4, 0x935D00);
            goto applyKeys;

        motion_64FC:
            r.s32(v0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.u64(a0, r(player));
            r.s32(a2, r.u32(v0) + 0x20);
            PES6_CALL(fnApproachMotionSpeed, 0x936504);
            PES6_BACK(0x93650C, 0x935D00);
            goto applyKeys;

        motion_6514:
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.u64(a0, r(player));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0xA));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x936524);
            PES6_BACK(0x93652C, 0x935D00);
            goto applyKeys;

        motion_6534:
            r.s32(v0, 0x44800000);
            f[1] = std::bit_cast<float>(r.u32(v0));
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32420));
            f[0] = g.read<float>(r.u32(v0));
            f[0] = ps2::mul(f[1], f[0]);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(a1, std::bit_cast<uint32_t>(f[0]));
            r.u64(a0, r(player));
            PES6_CALL(0xB00970, 0x936550);
            goto finishMotion;

        motion_6560:
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x936560);
            PES6_BACK(0x936568, 0x935D00);
            goto applyKeys;

        motion_6570:
            r.u64(a0, r(player));
            r.s32(a2, 8);
            PES6_CALL(fnApproachMotionSpeed, 0x936574);
            PES6_BACK(0x93657C, 0x935D00);
            goto applyKeys;

        motion_6584:
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x936584);
            PES6_BACK(0x93658C, 0x935D00);
            goto applyKeys;

        motion_6594:
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.u64(a0, r(player));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0xA));
            r.s32(a2, 8);
            PES6_CALL(fnApproachMotionSpeed, 0x9365A4);
            PES6_BACK(0x9365AC, 0x935D00);
            goto applyKeys;

        motion_65B4:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v1));
            PES6_BACK(0x9365B4, 0x935360);
            goto motion_5360;

        motion_65BC:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            PES6_BACK(0x9365BC, 0x935D00);
            goto applyKeys;

        motion_65C4:
            r.u64(a0, r(player));
            r.s32(a2, 4);
            PES6_CALL(fnApproachMotionSpeed, 0x9365C8);
            r.s32(v0, 0x590000);
            r.s32(v1, 1);
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x1BB7));
            if (r(v0) != r(v1)) goto motion_65EC;
            r.s32(sampleMode, 2);
            PES6_BACK(0x9365E4, 0x935D00);
            goto applyKeys;

        motion_65EC:
            r.s32(sampleMode, 4);
            PES6_BACK(0x9365EC, 0x935D00);
            goto applyKeys;

        motion_65F4:
            r.u64(interpolateKeys, 0);
            PES6_BACK(0x9365F4, 0x935D00);
            goto applyKeys;

        motion_65FC:
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x936600);
            PES6_BACK(0x936608, 0x935D00);
            goto applyKeys;

        motion_6610:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            PES6_BACK(0x936610, 0x935D00);
            goto applyKeys;

        motion_6618:
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0)
            {
                PES6_BACK(0x93661C, 0x935684);
                goto motion_5684;
            }
            goto finishMotion;

        motion_662C:
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x936630);
            PES6_BACK(0x936638, 0x935D00);
            goto applyKeys;

        motion_6640:
            r.u64(a0, r(player));
            r.s32(a2, 4);
            PES6_CALL(fnApproachMotionSpeed, 0x936644);
            PES6_BACK(0x93664C, 0x935D00);
            goto applyKeys;

        motion_6654:
            r.u64(a0, r(player));
            PES6_CALL(fnApproachMotionSpeed, 0x936654);
            PES6_BACK(0x93665C, 0x935D00);
            goto applyKeys;

        motion_6664:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            r.u64(a0, r(player));
            r.s32(a1, 256);
            PES6_CALL(0x9F42B0, 0x93666C);
            PES6_BACK(0x936674, 0x935D00);
            goto applyKeys;

        motion_667C:
            r.u64(a0, r(player));
            r.s32(a2, 24);
            PES6_CALL(fnApproachMotionSpeed, 0x936680);
            r.s32(sampleMode, 3);
            PES6_BACK(0x936688, 0x935D00);
            goto applyKeys;

        motion_6690:
            r.u64(a0, r(player));
            r.s32(a2, 24);
            PES6_CALL(fnApproachMotionSpeed, 0x936694);
            r.s32(sampleMode, 3);
            PES6_BACK(0x93669C, 0x935D00);
            goto applyKeys;

        motion_66A4:
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x9366A8);
            PES6_BACK(0x9366B0, 0x935D00);
            goto applyKeys;

        motion_66B8:
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x9366BC);
            PES6_BACK(0x9366C4, 0x935D00);
            goto applyKeys;

        motion_66CC:
            r.u64(a0, r(player));
            r.s32(a2, 6);
            PES6_CALL(fnApproachMotionSpeed, 0x9366D0);
            PES6_BACK(0x9366D8, 0x935D00);
            goto applyKeys;

        motion_66E0:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(a1));
            PES6_BACK(0x9366E0, 0x935D00);
            goto applyKeys;

        motion_66E8:
            r.u64(a0, r(player));
            r.s32(a2, 6);
            PES6_CALL(fnApproachMotionSpeed, 0x9366EC);
            PES6_BACK(0x9366F4, 0x935D00);
            goto applyKeys;

        motion_66FC:
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x936700);
            PES6_BACK(0x936708, 0x935D00);
            goto applyKeys;

        motion_6710:
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 40);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x73));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x936758);
            r.s32(a3, g.read<uint32_t>(playerAddr() + 0x58));
            r.s32(v1, 99);
            r.s32(v0, r.u32(v1) - r.u32(v0));
            r.s32(a0, 0x590000);
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(t0, r.u32(v0) << 2);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a3) - 0x40);
            r.s32(s3, r.u32(v0) - r.u32(t0));
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a3, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(a2, r.u32(a3) << 3);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(a2, r.u32(a2) - r.u32(a3));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(a2, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(a0, r.u32(a0) + r.u32(a2));
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v0, r.u32(v0) + r.u32(a0));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x6F));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x9367C0);
            r.s32(v1, 0x66660000);
            r.u64(v1, r(v1) | 0x6667);
            multiply(c, 0, v1, v0);
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v0, g.read<uint8_t>(playerAddr() + speedAdjustment));
            r.u64(a1, r(s3));
            r.u64(a0, r(player));
            r.s32(v1, int32_t(r.u32(v1)) >> 2);
            r.s32(v1, r.u32(v1) + r.u32(a2));
            r.s32(v0, r.u32(v0) + 0x1E);
            r.s32(a2, r.u32(v0) - r.u32(v1));
            PES6_CALL(fnApproachMotionSpeed, 0x9367F8);
            PES6_BACK(0x936800, 0x935D00);
            goto applyKeys;

        motion_6808:
            r.s32(v0, g.read<uint32_t>(playerAddr() + 0x54));
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));
            PES6_BACK(0x93680C, 0x935D00);
            goto applyKeys;

        motion_6814:
            r.u64(at, r.s(s3) < r.s(keyFrame));
            if (r(at) != 0) goto motion_6828;
            r.u64(interpolateKeys, 0);
            PES6_BACK(0x936820, 0x935D00);
            goto applyKeys;

        motion_6828:
            r.u64(a0, r(player));
            r.s32(a2, 8);
            PES6_CALL(fnApproachMotionSpeed, 0x93682C);
            PES6_BACK(0x936834, 0x935D00);
            goto applyKeys;

        extendedMotion:
            // Convert clip speed to tick units and select the extended rule through CA9680.
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32420));
            f[1] = g.read<float>(r.u32(t5) + motionRate);
            r.s32(v1, g.read<uint16_t>(r.u32(t4) + 0xA));
            f[2] = g.read<float>(r.u32(v0));
            f[0] = std::bit_cast<float>(r.u32(v1));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            f[1] = g.fdiv(f[2], f[1]);
            f[0] = g.fdiv(f[0], f[1]);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(s3, std::bit_cast<uint32_t>(f[0]));
            PES6_CALL(0xBC03A0, 0x93686C);
            r.u64(at, r(v0) < 96);
            if (r(at) == 0) goto finishMotion;
            r.s32(a0, 0xCB0000);
            r.s32(v1, r.u32(v0) << 2);
            r.s32(a0, r.u32(a0) - 0x6980);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v1, g.read<uint32_t>(r.u32(v1)));
            switch (r.u32(v1))
            {
                case 0x935D00: goto applyKeys;
                case 0x93689C: goto motion_689C;
                case 0x9368A4: goto motion_68A4;
                case 0x9368AC: goto motion_68AC;
                case 0x9368B0: goto motion_68B0;
                case 0x9368B8: goto checkClipWindow;
                case 0x9368F0: goto motion_68F0;
                case 0x936914: goto motion_6914;
                case 0x93691C: goto motion_691C;
                case 0x936970: goto motion_6970;
                case 0x936978: goto motion_6978;
                case 0x9369CC: goto motion_69CC;
                case 0x9369D4: goto motion_69D4;
                case 0x9369EC: goto motion_69EC;
                case 0x9369F4: goto motion_69F4;
                case 0x936A0C: goto motion_6A0C;
                case 0x936A14: goto motion_6A14;
                case 0x936A4C: goto mirroredTurn;
                case 0x936AFC: goto motion_6AFC;
                case 0x936B04: goto motion_6B04;
                case 0x936B0C: goto motion_6B0C;
                default:
                    // A patched table can transfer control outside the known motion/contact cases.
                    c->pc = r.u32(v1);
                    if (!g.rt()->dispatchGuestBranch(g.rdram(), c, c->pc, 0x936894, 0,
                                                      PS2Runtime::GuestBranchKind::IndirectJump, "JR"))
                        return Result::Resumed;
            }

        motion_689C:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(s3));
            PES6_BACK(0x93689C, 0x935D00);
            goto applyKeys;

        motion_68A4:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(s3));
            PES6_BACK(0x9368A4, 0x935D00);
            goto applyKeys;

        motion_68AC:
            r.u64(interpolateKeys, 0);

        motion_68B0:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(s3));
            PES6_BACK(0x9368B0, 0x935D00);
            goto applyKeys;

        checkClipWindow:
            // Compare the frame with the doubled start and end keys.
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v1, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(v0, g.read<uint8_t>(r.u32(v1) + 1));
            r.s32(v0, r.u32(v0) << 1);
            r.u64(v0, r.s(keyFrame) < r.s(v0));
            if (r(v0) != 0) goto motion_6B14;
            r.s32(v0, g.read<uint8_t>(r.u32(v1) + 2));
            r.s32(v0, r.u32(v0) << 1);
            r.u64(at, r.s(v0) < r.s(keyFrame));
            if (r(at) != 0) goto motion_6B14;
            r.u64(interpolateKeys, 0);
            PES6_BACK(0x9368E8, 0x935D00);
            goto applyKeys;

        motion_68F0:
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(v0, g.read<uint16_t>(r.u32(v0) + 8));
            r.s32(v0, r.u32(v0) << 1);
            r.u64(at, r.s(v0) < r.s(keyFrame));
            if (r(at) != 0) goto motion_6B1C;
            r.u64(interpolateKeys, 0);
            PES6_BACK(0x93690C, 0x935D00);
            goto applyKeys;

        motion_6914:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(s3));
            PES6_BACK(0x936914, 0x935D00);
            goto applyKeys;

        motion_691C:
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v1, g.read<uint32_t>(r.u32(v0) + 4));
            f[1] = g.read<float>(r.u32(v0) + 0x38);
            r.s32(v0, g.read<uint8_t>(r.u32(v1) + 1));
            r.s32(v0, r.u32(v0) << 1);
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            r.compare(FPU_C_OLT_S(f[1], f[0]));
            if ((c->fcr31 & 0x800000)) goto motion_6B34;
            r.s32(v0, g.read<uint16_t>(r.u32(v1) + 8));
            r.s32(v0, r.u32(v0) << 1);
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            if (!(c->fcr31 & 0x800000)) goto motion_6B34;
            r.u64(interpolateKeys, 0);
            PES6_BACK(0x936968, 0x935D00);
            goto applyKeys;

        motion_6970:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(s3));
            PES6_BACK(0x936970, 0x935D00);
            goto applyKeys;

        motion_6978:
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v1, g.read<uint32_t>(r.u32(v0) + 4));
            f[1] = g.read<float>(r.u32(v0) + 0x38);
            r.s32(v0, g.read<uint8_t>(r.u32(v1) + 1));
            r.s32(v0, r.u32(v0) << 1);
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            r.compare(FPU_C_OLT_S(f[1], f[0]));
            if ((c->fcr31 & 0x800000)) goto motion_6B3C;
            r.s32(v0, g.read<uint16_t>(r.u32(v1) + 8));
            r.s32(v0, r.u32(v0) << 1);
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            if (!(c->fcr31 & 0x800000)) goto motion_6B3C;
            r.u64(interpolateKeys, 0);
            PES6_BACK(0x9369C4, 0x935D00);
            goto applyKeys;

        motion_69CC:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(s3));
            PES6_BACK(0x9369CC, 0x935D00);
            goto applyKeys;

        motion_69D4:
            r.u64(a1, r(s3));
            r.u64(a0, r(player));
            r.s32(a2, 6);
            PES6_CALL(fnApproachMotionSpeed, 0x9369DC);
            PES6_BACK(0x9369E4, 0x935D00);
            goto applyKeys;

        motion_69EC:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(s3));
            PES6_BACK(0x9369EC, 0x935D00);
            goto applyKeys;

        motion_69F4:
            r.u64(a1, r(s3));
            r.u64(a0, r(player));
            r.s32(a2, 8);
            PES6_CALL(fnApproachMotionSpeed, 0x9369FC);
            PES6_BACK(0x936A04, 0x935D00);
            goto applyKeys;

        motion_6A0C:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(s3));
            PES6_BACK(0x936A0C, 0x935D00);
            goto applyKeys;

        motion_6A14:
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v1, g.read<uint32_t>(r.u32(v0) + 4));
            r.s32(v0, g.read<uint8_t>(r.u32(v1) + 1));
            r.s32(v0, r.u32(v0) << 1);
            r.u64(v0, r.s(keyFrame) < r.s(v0));
            if (r(v0) != 0) goto motion_6B44;
            r.s32(v0, g.read<uint16_t>(r.u32(v1) + 8));
            r.s32(v0, r.u32(v0) << 1);
            r.u64(at, r.s(v0) < r.s(keyFrame));
            if (r(at) != 0) goto motion_6B44;
            r.u64(interpolateKeys, 0);
            PES6_BACK(0x936A44, 0x935D00);
            goto applyKeys;

        mirroredTurn:
            // Reverse the heading increment for the mirrored clip.
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.u64(a0, r(interpolateKeys));
            r.s32(v0, g.read<uint16_t>(playerAddr() + turnStep));
            r.s32(v1, -1);
            r.s32(a1, g.read<uint8_t>(r.u32(a1) + 0x2D));
            if (r(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
            multiply(c, v1, v0, a0);
            r.u64(at, r.s(keyFrame) < 36);
            r.s32(v0, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            r.u64(v1, r(v1) & 0xFFFF);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            taken = r(at) == 0;
            g.write<uint16_t>(playerAddr() + offsetof(Player, heading), r.u32(v0));
            if (taken) goto decayTurn;

        motion_6A80:
            r.u64(at, r.s(keyFrame) < 41);
            if (r(at) != 0) goto motion_6AD8;
            r.u64(at, r.s(keyFrame) < 72);
            if (r(at) == 0) goto motion_6AD8;
            r.s32(a0, g.read<uint32_t>(playerAddr() + desiredSpeed));
            r.s32(v0, 0x51EB0000);
            r.u64(v0, r(v0) | 0x851F);
            r.s32(v1, r.u32(a0) << 4);
            r.s32(a0, r.u32(v1) - r.u32(a0));
            r.s32(v1, r.u32(a0) << 2);
            r.s32(v1, r.u32(v1) - r.u32(a0));
            r.s32(v1, r.u32(v1) << 1);
            multiply(c, 0, v0, v1);
            r.s32(v1, r.u32(v1) >> 31);
            r.u64(v0, c->hi);
            r.u64(interpolateKeys, 0);
            r.s32(v0, int32_t(r.u32(v0)) >> 5);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(v0));

        motion_6AD8:
            r.u64(at, r.s(keyFrame) < 40);
            if (r(at) == 0)
            {
                PES6_BACK(0x936ADC, 0x935D00);
                goto applyKeys;
            }
            r.u64(a1, r(s3));
            r.u64(a0, r(player));
            r.s32(a2, 16);
            PES6_CALL(fnApproachMotionSpeed, 0x936AEC);
            PES6_BACK(0x936AF4, 0x935D00);
            goto applyKeys;

        motion_6AFC:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(s3));
            PES6_BACK(0x936AFC, 0x935D00);
            goto applyKeys;

        motion_6B04:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(s3));
            PES6_BACK(0x936B04, 0x935D00);
            goto applyKeys;

        motion_6B0C:
            goto finishMotion;

        motion_6B14:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(s3));
            PES6_BACK(0x936B14, 0x935D00);
            goto applyKeys;

        motion_6B1C:
            r.u64(a1, r(s3));
            r.u64(a0, r(player));
            r.s32(a2, 8);
            PES6_CALL(fnApproachMotionSpeed, 0x936B24);
            PES6_BACK(0x936B2C, 0x935D00);
            goto applyKeys;

        motion_6B34:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(s3));
            PES6_BACK(0x936B34, 0x935D00);
            goto applyKeys;

        motion_6B3C:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(s3));
            PES6_BACK(0x936B3C, 0x935D00);
            goto applyKeys;

        motion_6B44:
            g.write<uint32_t>(playerAddr() + desiredSpeed, r.u32(s3));
            PES6_BACK(0x936B44, 0x935D00);
            goto applyKeys;

        decayTurn:
            // Reduce the turn step to nine tenths before rejoining the frame tests.
            r.s32(a0, g.read<uint16_t>(playerAddr() + turnStep));
            r.s32(v0, 0x51EB0000);
            r.u64(v0, r(v0) | 0x851F);
            r.s32(v1, r.u32(a0) << 4);
            r.s32(a0, r.u32(v1) - r.u32(a0));
            r.s32(v1, r.u32(a0) << 2);
            r.s32(v1, r.u32(v1) - r.u32(a0));
            r.s32(v1, r.u32(v1) << 1);
            multiply(c, 0, v0, v1);
            r.s32(v1, r.u32(v1) >> 31);
            r.u64(v0, c->hi);
            r.s32(v0, int32_t(r.u32(v0)) >> 5);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint16_t>(playerAddr() + turnStep, r.u32(v0));
            PES6_BACK(0x936B84, 0x936A80);
            goto motion_6A80;

        finishMotion:
            // Clip 447 and unlisted motions bypass the key sampler.
            return frame.restoreAndReturn(0x936BAC);
        }

        // 24 pairs at CAA5C0 give the bone ID and base radius. During the scan
        // s3 indexes the pair, s7 walks XYZ triples at sp+180, f31/30/29 track
        // the ball and f28/27/26 retain the best point. s6 records its index.
        Result resolvePlayerContact(Guest &g)
        {
            const Frame frame{g, 0x2C0, 0xC0, 9, 12};
            if (!frame.enter()) return Result::Declined;
            auto *c = g.ctx();
            auto &f = c->f;
            Regs r{c};
            bool taken;
            constexpr int player = s2;
            // Keep the search state in the guest frame across pose and distance calls.
            constexpr uint32_t radiusAdjustment = 0xD0, descriptor = 0xE0;
            constexpr uint32_t bestVerticalSq = 0xFC, verticalSq = 0x100, bestHorizontalSq = 0x11C;
            constexpr uint32_t nearestDistance = 0x120, horizontalSq = 0x130, pointReach = 0x140;
            constexpr uint32_t sampleIndex = 0x160, useCurrentBall = 0x174, responseMode = 0x178, pointMode = 0x17C;
            auto ballAddr = [&] { return g.read<uint32_t>(r.u32(gp) - 32252); };
            auto playerAddr = [&] { return r.u32(player); };
            r.u64(s8, r(t0));
            r.u64(player, r(a0));
            r.u64(s1, r(a2));
            g.write<uint32_t>(g.sp() + pointMode, r.u32(a1));
            r.u64(s0, r(a3));
            g.write<uint32_t>(g.sp() + responseMode, r.u32(t1));
            // Reject distant players, the owner and protected last touches.
            r.s32(v0, g.read<uint32_t>(r.u32(a0) + ballRange));
            r.u64(at, r(v0) < 641);
            taken = r(at) == 0;
            g.write<uint32_t>(g.sp() + useCurrentBall, r.u32(t2));
            if (taken) goto rejectContact;
            r.s32(v0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, id)));
            r.s32(a0, g.read<uint8_t>(r.u32(v0) + 0x1E18));
            if (r(v1) != r(a0)) goto contact_12D0;
            if (r(a0) != 0) goto rejectContact;

        contact_12D0:
            r.s32(v0, 1);
            if (r(a0) == r(v0)) goto rejectContact;
            r.s32(v0, 12);
            if (r(a0) == r(v0)) goto rejectContact;
            r.s32(v0, 0x590000);
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x1E19));
            if (r(v1) != r(v0)) goto prepareContact;
            r.s32(a0, ballAddr());
            r.s32(v0, 13);
            r.s32(v1, g.read<uint16_t>(r.u32(a0) + 0x84));
            if (r(v1) == r(v0)) goto prepareContact;
            r.s32(v0, g.read<uint8_t>(r.u32(a0) + 0x65));
            if (r(v0) != 0) goto rejectContact;
            r.s32(v0, g.read<uint8_t>(r.u32(a0) + 0x67));
            if (r(v0) == 0) goto prepareContact;

        rejectContact:
            r.u64(v0, 0);
            goto finishContact;

        prepareContact:
            // Refresh the actor and save the full signed radius adjustment across bone queries.
            r.u64(a0, r(player));
            PES6_CALL(0x27ADA0, 0x9C1348);
            r.s32(a1, g.read<uint32_t>(g.sp() + pointMode));
            r.u64(a0, r(player));
            PES6_CALL(fnContactAdjustment, 0x9C1354);
            f[0] = g.read<float>(playerAddr() + offsetof(Player, posX));
            g.write128((g.sp() + radiusAdjustment) & ~15u, g.reg128(v0));
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(v0, std::bit_cast<uint32_t>(f[0]));
            if (r.s(v0) <= 0) goto contact_1380;
            goto contact_1384;

        contact_1380:
            r.s32(v0, 0u - r.u32(v0));

        contact_1384:
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[1] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            r.s32(v0, 0x464E0000);
            r.u64(v0, r(v0) | 0x6400);
            f[0] = std::bit_cast<float>(r.u32(v0));
            r.compare(FPU_C_OLT_S(f[1], f[0]));
            if ((c->fcr31 & 0x800000)) goto resetContact;
            f[0] = g.read<float>(playerAddr() + offsetof(Player, posZ));
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(v1, std::bit_cast<uint32_t>(f[0]));
            if (r.s(v1) <= 0) goto contact_13CC;
            r.u64(v0, r(v1));
            goto contact_13D0;

        contact_13CC:
            r.s32(v0, 0u - r.u32(v1));

        contact_13D0:
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[1] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            r.s32(v0, 0x44950000);
            r.u64(v0, r(v0) | 0x6000);
            f[0] = std::bit_cast<float>(r.u32(v0));
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            if (!(c->fcr31 & 0x800000)) goto resetContact;
            if (r.s(v1) <= 0) goto contact_1408;
            goto contact_140C;

        contact_1408:
            r.s32(v1, 0u - r.u32(v1));

        contact_140C:
            f[0] = std::bit_cast<float>(r.u32(v1));
            r.s32(v0, 0x43D50000);
            r.u64(v0, r(v0) | 0x8000);
            f[1] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            f[0] = std::bit_cast<float>(r.u32(v0));
            r.compare(FPU_C_OLT_S(f[1], f[0]));
            if ((c->fcr31 & 0x800000)) goto resetContact;
            r.s32(v0, 1);
            g.write<uint32_t>(g.sp() + 0x150, r.u32(v0));
            goto contact_1440;

        resetContact:
            // Start without a winning point. INT_MAX means no contact.
            g.write<uint32_t>(g.sp() + 0x150, 0u);

        contact_1440:
            r.s32(v0, 0x7FFF0000);
            g.write<uint32_t>(g.sp() + sampleIndex, 0u);
            r.u64(v0, r(v0) | 0xFFFF);
            g.write<uint32_t>(g.sp() + nearestDistance, r.u32(v0));
            r.u64(s5, r(v0));

        chooseBallSample:
            // Select the ball sample for this pass through the pose.
            r.s32(v0, g.read<uint32_t>(g.sp() + sampleIndex));
            r.s32(v1, 1);
            if (r(v0) == r(v1)) goto contact_1540;
            if (r(v0) == 0) goto interpolateBall;
            r.s32(v0, g.read<uint32_t>(g.sp() + useCurrentBall));
            goto contact_1628;

        interpolateBall:
            // Sample halfway to the indexed trajectory point or between consecutive ball positions.
            r.s32(v0, g.read<uint32_t>(g.sp() + useCurrentBall));
            if (r(v0) != 0) goto contact_14E8;
            r.s32(v0, 0x590000);
            r.s32(a0, ballAddr());
            r.s32(v1, g.read<uint8_t>(r.u32(v0) + 0x26DC));
            f[6] = g.read<float>(r.u32(a0) + 0x10);
            r.s32(v0, 0x40000000);
            f[4] = std::bit_cast<float>(r.u32(v0));
            f[3] = g.read<float>(r.u32(a0) + 0x14);
            r.s32(v0, r.u32(v1) << 2);
            r.s32(v0, r.u32(a0) + r.u32(v0));
            f[5] = g.read<float>(r.u32(v0) + 0x47C);
            f[2] = g.read<float>(r.u32(v0) + 0x7FC);
            f[1] = g.read<float>(r.u32(a0) + 0x18);
            f[0] = g.read<float>(r.u32(v0) + 0xB7C);
            f[5] = ps2::add(f[6], f[5]);
            f[2] = ps2::add(f[3], f[2]);
            f[0] = ps2::add(f[1], f[0]);
            f[31] = g.fdiv(f[5], f[4]);
            f[30] = g.fdiv(f[2], f[4]);
            f[29] = g.fdiv(f[0], f[4]);
            goto beginBones;

        contact_14E8:
            r.s32(v1, ballAddr());
            r.s32(v0, 0x40000000);
            f[4] = std::bit_cast<float>(r.u32(v0));
            f[6] = g.read<float>(r.u32(v1) + 0x10);
            f[5] = g.read<float>(r.u32(v1) + 0x20);
            f[3] = g.read<float>(r.u32(v1) + 0x14);
            f[2] = g.read<float>(r.u32(v1) + 0x24);
            f[1] = g.read<float>(r.u32(v1) + 0x18);
            f[0] = g.read<float>(r.u32(v1) + 0x28);
            f[5] = ps2::add(f[6], f[5]);
            f[2] = ps2::add(f[3], f[2]);
            f[0] = ps2::add(f[1], f[0]);
            f[31] = g.fdiv(f[5], f[4]);
            f[30] = g.fdiv(f[2], f[4]);
            f[29] = g.fdiv(f[0], f[4]);
            goto beginBones;

        contact_1540:
            // On the second pass give twice the weight to one endpoint.
            r.s32(v0, g.read<uint32_t>(g.sp() + useCurrentBall));
            if (r(v0) != 0) goto contact_15B8;
            r.s32(v1, ballAddr());
            r.s32(v0, 0x40000000);
            f[7] = std::bit_cast<float>(r.u32(v0));
            f[5] = std::bit_cast<float>(0u);
            r.s32(v0, 0x40400000);
            f[4] = std::bit_cast<float>(r.u32(v0));
            f[6] = g.read<float>(r.u32(v1) + 0x10);
            f[8] = g.read<float>(r.u32(v1) + 0x47C);
            f[2] = g.read<float>(r.u32(v1) + 0x14);
            f[3] = g.read<float>(r.u32(v1) + 0x7FC);
            f[0] = g.read<float>(r.u32(v1) + 0x18);
            f[1] = g.read<float>(r.u32(v1) + 0xB7C);
            FPU_SET_ACC(c, ps2::add(f[5], f[6]));
            f[6] = ps2::add(c->f_acc, ps2::mul(f[7], f[8]));
            FPU_SET_ACC(c, ps2::add(f[5], f[2]));
            f[2] = ps2::add(c->f_acc, ps2::mul(f[7], f[3]));
            FPU_SET_ACC(c, ps2::add(f[5], f[0]));
            f[0] = ps2::add(c->f_acc, ps2::mul(f[7], f[1]));
            f[31] = g.fdiv(f[6], f[4]);
            f[30] = g.fdiv(f[2], f[4]);
            f[29] = g.fdiv(f[0], f[4]);
            goto beginBones;

        contact_15B8:
            r.s32(v1, ballAddr());
            r.s32(v0, 0x40000000);
            f[7] = std::bit_cast<float>(r.u32(v0));
            f[5] = std::bit_cast<float>(0u);
            r.s32(v0, 0x40400000);
            f[4] = std::bit_cast<float>(r.u32(v0));
            f[6] = g.read<float>(r.u32(v1) + 0x20);
            f[8] = g.read<float>(r.u32(v1) + 0x10);
            f[2] = g.read<float>(r.u32(v1) + 0x24);
            f[3] = g.read<float>(r.u32(v1) + 0x14);
            f[0] = g.read<float>(r.u32(v1) + 0x28);
            f[1] = g.read<float>(r.u32(v1) + 0x18);
            FPU_SET_ACC(c, ps2::add(f[5], f[6]));
            f[6] = ps2::add(c->f_acc, ps2::mul(f[7], f[8]));
            FPU_SET_ACC(c, ps2::add(f[5], f[2]));
            f[2] = ps2::add(c->f_acc, ps2::mul(f[7], f[3]));
            FPU_SET_ACC(c, ps2::add(f[5], f[0]));
            f[0] = ps2::add(c->f_acc, ps2::mul(f[7], f[1]));
            f[31] = g.fdiv(f[6], f[4]);
            f[30] = g.fdiv(f[2], f[4]);
            f[29] = g.fdiv(f[0], f[4]);
            goto beginBones;

        contact_1628:
            if (r(v0) != 0) goto contact_1644;
            r.s32(v0, ballAddr());
            f[30] = g.read<float>(r.u32(v0) + 0x7FC);
            f[29] = g.read<float>(r.u32(v0) + 0xB7C);
            f[31] = g.read<float>(r.u32(v0) + 0x47C);
            goto beginBones;

        contact_1644:
            r.s32(v0, ballAddr());
            f[31] = g.read<float>(r.u32(v0) + 0x10);
            f[30] = g.read<float>(r.u32(v0) + 0x14);
            f[29] = g.read<float>(r.u32(v0) + 0x18);

        beginBones:
            r.s32(v0, 0xCB0000);
            r.u64(s3, 0);
            r.s32(v0, r.u32(v0) - 0x5A40);
            r.s32(s7, r.u32(spr) + 0x180);
            g.write<uint32_t>(g.sp() + descriptor, r.u32(v0));

        testBone:
            // Mode 18 only considers points 4 and 9.
            r.s32(v0, g.read<uint32_t>(g.sp() + pointMode));
            r.s32(v1, 18);
            if (r(v0) == r(v1)) goto contact_1680;
            r.s32(v0, 22);
            goto choosePoint;

        contact_1680:
            r.s32(v0, 4);
            if (r(s3) == r(v0)) goto contact_1698;
            r.s32(v0, 9);
            if (r(s3) != r(v0)) goto nextBone;

        contact_1698:
            r.s32(v0, 22);

        choosePoint:
            // Some points lie midway between two earlier bone samples.
            if (r(s3) == r(v0)) goto midpoint;
            r.s32(v0, 17);
            if (r(s3) == r(v0)) goto midpoint;
            r.s32(v0, 20);
            if (r(s3) == r(v0)) goto midpoint;
            r.s32(v0, 15);
            if (r(s3) == r(v0)) goto midpoint;
            r.s32(v0, 10);
            if (r(s3) == r(v0)) goto midpoint;
            r.s32(v0, 8);
            if (r(s3) == r(v0)) goto midpoint;
            r.s32(v0, 5);
            if (r(s3) == r(v0)) goto midpoint;
            r.s32(v0, 3);
            if (r(s3) == r(v0)) goto midpoint;
            r.s32(v0, g.read<uint32_t>(g.sp() + sampleIndex));
            if (r(v0) != 0) goto reusePoint;
            r.s32(v0, 21);
            if (r(s3) == r(v0)) goto offsetPointPair;
            r.s32(v0, 16);
            if (r(s3) == r(v0)) goto offsetPointPair;
            r.s32(v0, 12);
            if (r(s3) == r(v0)) goto offsetPoint12;
            r.s32(v0, g.read<uint32_t>(g.sp() + descriptor));
            goto boneOrigin;

        offsetPoint12:
            // Transform the first local offset for point 12.
            r.s32(v0, 0xCA0000);
            r.s32(v1, 0xCA0000);
            f[1] = g.read<float>(r.u32(v0) - 23436);
            r.u64(a0, r(player));
            f[2] = g.read<float>(r.u32(v1) - 23440);
            r.s32(a2, r.u32(spr) + 0x2B0);
            r.s32(v0, g.read<uint32_t>(g.sp() + descriptor));
            r.s32(v1, 0xCA0000);
            f[0] = g.read<float>(r.u32(v1) - 23432);
            g.write(g.sp() + 0x2B0, f[2]);
            r.s32(a1, g.read<uint8_t>(r.u32(v0)));
            r.s32(v0, r.u32(spr) + 0x2B4);
            g.write(r.u32(v0), f[1]);
            r.s32(v0, r.u32(spr) + 0x2B8);
            g.write(r.u32(v0), f[0]);
            PES6_CALL(fnTransformContactPoint, 0x9C1768);
            r.s32(v0, g.read<uint32_t>(g.sp() + useCurrentBall));
            goto contact_17D4;

        offsetPointPair:
            // Transform the alternate local offset for points 16 and 21.
            r.s32(v0, 0xCA0000);
            r.s32(v1, 0xCA0000);
            f[1] = g.read<float>(r.u32(v0) - 23420);
            r.u64(a0, r(player));
            f[2] = g.read<float>(r.u32(v1) - 23424);
            r.s32(a2, r.u32(spr) + 0x2A0);
            r.s32(v0, g.read<uint32_t>(g.sp() + descriptor));
            r.s32(v1, 0xCA0000);
            f[0] = g.read<float>(r.u32(v1) - 23416);
            g.write(g.sp() + 0x2A0, f[2]);
            r.s32(a1, g.read<uint8_t>(r.u32(v0)));
            r.s32(v0, r.u32(spr) + 0x2A4);
            g.write(r.u32(v0), f[1]);
            r.s32(v0, r.u32(spr) + 0x2A8);
            g.write(r.u32(v0), f[0]);
            PES6_CALL(fnTransformContactPoint, 0x9C17B0);
            goto contact_17D0;

        boneOrigin:
            // Use the bone origin when the point has no offset.
            r.s32(a1, g.read<uint8_t>(r.u32(v0)));
            r.u64(a0, r(player));
            PES6_CALL(fnBoneWorldPosition, 0x9C17C8);

        contact_17D0:
            r.s32(v0, g.read<uint32_t>(g.sp() + useCurrentBall));

        contact_17D4:
            if (r(v0) == 0) goto projectPoint;

        cachePoint:
            // Save the world point for reuse on later passes.
            r.s32(v0, 0x590000);
            r.s32(v1, 0x590000);
            f[2] = g.read<float>(r.u32(v0) + 0x1E6C);
            f[1] = g.read<float>(r.u32(v1) + 0x1E70);
            r.s32(v0, 0x590000);
            f[0] = g.read<float>(r.u32(v0) + 0x1E74);
            g.write(r.u32(s7), f[2]);
            g.write(r.u32(s7) + 4, f[1]);
            g.write(r.u32(s7) + 8, f[0]);

        contact_1800:
            r.s32(v0, 11);
            if (r(s3) == r(v0)) goto contact_18C0;
            r.s32(v0, 19);
            if (r(s3) == r(v0)) goto contact_18C0;
            r.s32(v0, 14);
            if (r(s3) == r(v0)) goto contact_18C0;
            r.s32(v0, 7);
            if (r(s3) == r(v0)) goto contact_18C0;
            r.s32(v0, 2);
            if (r(s3) == r(v0)) goto contact_18C0;
            r.s32(v0, 21);
            if (r(s3) == r(v0)) goto contact_18A4;
            r.s32(v0, 16);
            if (r(s3) == r(v0)) goto contact_18A4;
            r.s32(v0, 18);
            if (r(s3) == r(v0)) goto contact_18A4;
            r.s32(v0, 13);
            if (r(s3) == r(v0)) goto contact_18A4;
            r.s32(v0, 9);
            if (r(s3) == r(v0)) goto contact_18A4;
            r.s32(v0, 6);
            if (r(s3) == r(v0)) goto contact_18A4;
            r.s32(v0, 4);
            if (r(s3) == r(v0)) goto contact_18A4;
            r.s32(v0, 1);
            if (r(s3) == r(v0)) goto contact_18A4;
            r.s32(v0, g.read<uint32_t>(g.sp() + descriptor));
            goto contact_18DC;

        contact_18A4:
            r.s32(v0, 0x590000);
            r.s32(v1, 0x590000);
            f[25] = g.read<float>(r.u32(v0) + 0x1E6C);
            r.s32(v0, 0x590000);
            f[21] = g.read<float>(r.u32(v0) + 0x1E74);
            f[23] = g.read<float>(r.u32(v1) + 0x1E70);
            goto pointRadius;

        contact_18C0:
            r.s32(v0, 0x590000);
            r.s32(v1, 0x590000);
            f[24] = g.read<float>(r.u32(v0) + 0x1E6C);
            f[22] = g.read<float>(r.u32(v1) + 0x1E70);
            r.s32(v0, 0x590000);
            f[20] = g.read<float>(r.u32(v0) + 0x1E74);

        pointRadius:
            // Apply the signed adjustment to the radius in the bone descriptor.
            r.s32(v0, g.read<uint32_t>(g.sp() + descriptor));

        contact_18DC:
            r.s32(v1, 733);
            r.s32(a0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(a1, g.read<uint8_t>(r.u32(v0) + 1));
            SET_GPR_VEC(c, v0, g.read<__m128i>((g.sp() + radiusAdjustment) & ~15u));
            r.s32(v0, r.u32(v0) + r.u32(a1));
            g.write<uint32_t>(g.sp() + pointReach, r.u32(v0));
            r.s32(v0, g.read<uint16_t>(r.u32(a0) + 0x30));
            if (r(v0) == r(v1)) goto widenReach;
            r.s32(v0, g.read<uint32_t>(g.sp() + sampleIndex));
            goto contact_1928;

        widenReach:
            // Clip 733 adds eight units for points 12 and 13.
            r.s32(v0, r.u32(s3) - 0xC);
            r.u64(at, r(v0) < 2);
            if (r(at) == 0) goto contact_1924;
            r.s32(v0, g.read<uint32_t>(g.sp() + pointReach));
            r.s32(v0, r.u32(v0) + 8);
            g.write<uint32_t>(g.sp() + pointReach, r.u32(v0));

        contact_1924:
            r.s32(v0, g.read<uint32_t>(g.sp() + sampleIndex));

        contact_1928:
            if (r(v0) != 0) goto contact_1964;
            r.s32(v0, ballAddr());
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 0x50));
            r.u64(at, r.s(v0) < 20480);
            if (r(at) == 0) goto contact_1964;
            r.s32(v0, 0x590000);
            r.s32(v1, 0x41000000);
            f[1] = g.read<float>(r.u32(v0) + 0x26D8);
            f[0] = std::bit_cast<float>(r.u32(v1));
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            if (!(c->fcr31 & 0x800000)) goto nextBone;

        contact_1964:
            r.s32(v0, g.read<uint32_t>(g.sp() + 0x150));
            if (r(v0) != 0) goto contact_2920;

        horizontalGap:
            // Truncate X and Z separately before summing squares.
            r.s32(v1, 0x590000);
            r.s32(v0, 0x590000);
            f[1] = g.read<float>(r.u32(v1) + 0x1E6C);
            f[0] = g.read<float>(r.u32(v0) + 0x1E74);
            f[1] = ps2::sub(f[1], f[31]);
            f[0] = ps2::sub(f[0], f[29]);
            f[1] = std::bit_cast<float>(ps2::truncToInt(f[1]));
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(v0, std::bit_cast<uint32_t>(f[1]));
            r.s32(a0, std::bit_cast<uint32_t>(f[0]));
            multiply(c, v0, v0, v0);
            r.s32(v0, g.read<uint32_t>(g.sp() + pointMode));
            r.s32(v1, r.u32(v0) - 0x12);
            product(c, v0, Ps2HiLoToU64(c->hi, c->lo) + uint64_t(r.u32(a0)) * r.u32(a0));
            r.u64(at, r(v1) < 6);
            taken = r(at) == 0;
            g.write<uint32_t>(g.sp() + horizontalSq, r.u32(v0));
            if (taken) goto checkPointHeight;
            r.s32(v0, r.u32(v1) << 2);
            r.s32(v1, 0xCB0000);
            r.s32(v1, r.u32(v1) - 0x59A0);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint32_t>(r.u32(v0)));
            switch (r.u32(v0))
            {
                case 0x9C19D0: goto contact_19D0;
                case 0x9C1A18: goto contact_1A18;
                case 0x9C1A60: goto contact_1A60;
                case 0x9C1AC0: goto contact_1AC0;
                case 0x9C1AFC: goto contact_1AFC;
                case 0x9C1B2C: goto contact_1B2C;
                default:
                    // A patched table can transfer control outside the known motion/contact cases.
                    c->pc = r.u32(v0);
                    if (!g.rt()->dispatchGuestBranch(g.rdram(), c, c->pc, 0x9C19C8, 0,
                                                      PS2Runtime::GuestBranchKind::IndirectJump, "JR"))
                        return Result::Resumed;
            }

        contact_19D0:
            r.s32(v0, 17);
            if (r(s3) == r(v0)) goto contact_1A08;
            r.s32(v0, 16);
            if (r(s3) == r(v0)) goto contact_1A08;
            r.s32(v0, 22);
            if (r(s3) == r(v0)) goto contact_1A08;
            r.s32(v0, 21);
            if (r(s3) == r(v0)) goto contact_1A08;
            r.s32(v0, 0x7FFF0000);
            goto contact_1BE4;

        contact_1A08:
            r.s32(v0, 0x7FFF0000);
            r.u64(v0, r(v0) | 0xFFFF);
            g.write<uint32_t>(g.sp() + horizontalSq, r.u32(v0));
            goto checkPointHeight;

        contact_1A18:
            r.s32(v0, 22);
            if (r(s3) == r(v0)) goto contact_1A50;
            r.s32(v0, 17);
            if (r(s3) == r(v0)) goto contact_1A50;
            r.s32(v0, 16);
            if (r(s3) == r(v0)) goto contact_1A50;
            r.s32(v0, 21);
            if (r(s3) == r(v0)) goto contact_1A50;
            goto checkPointHeight;

        contact_1A50:
            r.s32(v0, 0x7FFF0000);
            r.u64(v0, r(v0) | 0xFFFF);
            g.write<uint32_t>(g.sp() + horizontalSq, r.u32(v0));
            goto checkPointHeight;

        contact_1A60:
            r.s32(v0, 22);
            if (r(s3) == r(v0)) goto contact_1AB0;
            r.s32(v0, 17);
            if (r(s3) == r(v0)) goto contact_1AB0;
            r.s32(v0, 16);
            if (r(s3) == r(v0)) goto contact_1AB0;
            r.s32(v0, 21);
            if (r(s3) == r(v0)) goto contact_1AB0;
            r.s32(v0, 7);
            if (r(s3) == r(v0)) goto contact_1AB0;
            r.s32(v0, 2);
            if (r(s3) == r(v0)) goto contact_1AB0;
            goto checkPointHeight;

        contact_1AB0:
            r.s32(v0, 0x7FFF0000);
            r.u64(v0, r(v0) | 0xFFFF);
            g.write<uint32_t>(g.sp() + horizontalSq, r.u32(v0));
            goto checkPointHeight;

        contact_1AC0:
            r.s32(v0, 16);
            if (r(s3) == r(v0)) goto contact_1AEC;
            r.s32(v0, 21);
            if (r(s3) == r(v0)) goto contact_1AEC;
            r.s32(v0, 12);
            if (r(s3) == r(v0)) goto contact_1AEC;
            goto checkPointHeight;

        contact_1AEC:
            r.s32(v0, 0x7FFF0000);
            r.u64(v0, r(v0) | 0xFFFF);
            g.write<uint32_t>(g.sp() + horizontalSq, r.u32(v0));
            goto checkPointHeight;

        contact_1AFC:
            r.s32(v0, 4);
            if (r(s3) == r(v0)) goto contact_1B1C;
            r.s32(v0, 9);
            if (r(s3) == r(v0)) goto contact_1B1C;
            goto checkPointHeight;

        contact_1B1C:
            r.s32(v0, 0x7FFF0000);
            r.u64(v0, r(v0) | 0xFFFF);
            g.write<uint32_t>(g.sp() + horizontalSq, r.u32(v0));
            goto checkPointHeight;

        contact_1B2C:
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x2D));
            if (r(v0) != 0) goto contact_1B90;
            r.s32(v0, 8);
            if (r(s3) == r(v0)) goto contact_1B80;
            r.s32(v0, 7);
            if (r(s3) == r(v0)) goto contact_1B80;
            r.s32(v0, 6);
            if (r(s3) == r(v0)) goto contact_1B80;
            r.s32(v0, 10);
            if (r(s3) == r(v0)) goto contact_1B80;
            r.s32(v0, 9);
            if (r(s3) == r(v0)) goto contact_1B80;
            goto checkPointHeight;

        contact_1B80:
            r.s32(v0, 0x7FFF0000);
            r.u64(v0, r(v0) | 0xFFFF);
            g.write<uint32_t>(g.sp() + horizontalSq, r.u32(v0));
            goto checkPointHeight;

        contact_1B90:
            r.s32(v0, 3);
            if (r(s3) == r(v0)) goto contact_1BD4;
            r.s32(v0, 2);
            if (r(s3) == r(v0)) goto contact_1BD4;
            r.s32(v0, 1);
            if (r(s3) == r(v0)) goto contact_1BD4;
            r.s32(v0, 5);
            if (r(s3) == r(v0)) goto contact_1BD4;
            r.s32(v0, 4);
            if (r(s3) == r(v0)) goto contact_1BD4;
            goto checkPointHeight;

        contact_1BD4:
            r.s32(v0, 0x7FFF0000);
            r.u64(v0, r(v0) | 0xFFFF);
            g.write<uint32_t>(g.sp() + horizontalSq, r.u32(v0));

        checkPointHeight:
            // Include squared height error unless this mode excluded the point.
            r.s32(v0, 0x7FFF0000);

        contact_1BE4:
            r.u64(v1, r(v0) | 0xFFFF);
            r.s32(v0, g.read<uint32_t>(g.sp() + horizontalSq));
            if (r(v0) == r(v1)) goto nextBone;
            r.s32(v0, 0x590000);
            f[0] = g.read<float>(r.u32(v0) + 0x1E70);
            f[0] = ps2::sub(f[30], f[0]);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(v0, std::bit_cast<uint32_t>(f[0]));
            if (r.s(v0) <= 0) goto contact_1C1C;
            goto contact_1C20;

        contact_1C1C:
            r.s32(v0, 0u - r.u32(v0));

        contact_1C20:
            f[0] = std::bit_cast<float>(r.u32(v0));
            r.s32(v1, g.read<uint32_t>(g.sp() + horizontalSq));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            f[0] = ps2::mul(f[0], f[0]);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(v0, std::bit_cast<uint32_t>(f[0]));
            g.write<uint32_t>(g.sp() + verticalSq, r.u32(v0));
            r.s32(v0, r.u32(v1) + r.u32(v0));
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[12] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            PES6_CALL(fnSquareRoot, 0x9C1C48);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(v0, g.read<uint32_t>(g.sp() + nearestDistance));
            r.s32(a0, std::bit_cast<uint32_t>(f[0]));
            r.u64(at, r.s(a0) < r.s(v0));
            if (r(at) == 0) goto nearerContact;
            g.write<uint32_t>(g.sp() + nearestDistance, r.u32(a0));

        nearerContact:
            // Only replace a hit with a strictly closer one inside this radius.
            r.s32(v0, g.read<uint32_t>(g.sp() + pointReach));
            r.u64(at, r.s(a0) < r.s(v0));
            if (r(at) == 0) goto nextBone;
            r.u64(at, r.s(a0) < r.s(s5));
            if (r(at) == 0) goto nextBone;
            r.s32(v0, g.read<uint32_t>(g.sp() + responseMode));
            r.s32(v1, 255);
            if (r(v0) == r(v1)) goto contact_2940;
            r.s32(v0, g.read<uint32_t>(g.sp() + horizontalSq));
            r.u64(s5, r(a0));
            r.s32(s4, g.read<uint32_t>(g.sp() + pointReach));
            r.u64(s6, r(s3));
            g.write<uint32_t>(g.sp() + bestHorizontalSq, r.u32(v0));
            r.s32(v0, g.read<uint32_t>(g.sp() + verticalSq));
            g.write<uint32_t>(g.sp() + bestVerticalSq, r.u32(v0));
            r.s32(v0, 0x590000);
            f[28] = g.read<float>(r.u32(v0) + 0x1E6C);
            r.s32(v0, 0x590000);
            f[27] = g.read<float>(r.u32(v0) + 0x1E70);
            r.s32(v0, 0x590000);
            f[26] = g.read<float>(r.u32(v0) + 0x1E74);

        nextBone:
            // Advance one descriptor and one cached XYZ triple.
            r.s32(v0, g.read<uint32_t>(g.sp() + descriptor));
            r.s32(s3, r.u32(s3) + 1);
            r.s32(v0, r.u32(v0) + 2);
            g.write<uint32_t>(g.sp() + descriptor, r.u32(v0));
            r.u64(v0, r.s(s3) < 24);
            taken = r(v0) != 0;
            r.s32(s7, r.u32(s7) + 0xC);
            if (taken)
            {
                PES6_BACK(0x9C1CE4, 0x9C1668);
                goto testBone;
            }
            r.s32(v0, 0x7FFF0000);
            r.u64(v0, r(v0) | 0xFFFF);
            if (r(s5) == r(v0)) goto noContact;
            r.s32(v0, 0x7FFF0000);

        contact_1D00:
            r.u64(v0, r(v0) | 0xFFFF);
            if (r(s5) == r(v0)) goto contact_29B0;
            r.s32(v0, ballAddr());
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 0x50));
            r.u64(at, r.s(v0) < 8193);
            if (r(at) != 0) goto contactBearing;
            r.u64(at, r.s(s5) < 33);
            if (r(at) == 0) goto contactBearing;
            r.s32(s0, r.u32(s0) + 0x400);

        contactBearing:
            // Find the bearing from the winning point towards the sampled ball.
            f[12] = f[28];
            f[13] = f[26];
            f[14] = f[31];
            f[15] = f[29];
            PES6_CALL(fnBearing, 0x9C1D3C);
            r.u64(s3, r(v0) & 0xFFFF);
            r.s32(v1, 254);
            r.s32(v0, g.read<uint32_t>(g.sp() + responseMode));
            if (r(v0) == r(v1)) goto alternateContact;
            r.s32(v0, 0xCB0000);
            r.s32(v1, r.u32(s6) << 1);
            r.s32(v0, r.u32(v0) - 0x5A40);
            r.s32(a0, ballAddr());
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(a1, g.read<uint8_t>(r.u32(v0)));
            r.s32(v1, 13);
            r.s32(v0, 0x590000);
            g.write<uint8_t>(r.u32(a0) + 0x1484, r.u32(a1));
            g.write<uint8_t>(r.u32(v0) + 0x22D7, r.u32(a1));
            r.s32(a1, ballAddr());
            r.s32(v0, g.read<uint16_t>(r.u32(a1) + 0x84));
            if (r(v0) == r(v1)) goto actionContact;
            r.s32(v0, 0x46600000);
            r.s32(a0, g.read<uint32_t>(r.u32(a1) + 0x50));
            f[1] = std::bit_cast<float>(r.u32(v0));
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32420));
            f[2] = std::bit_cast<float>(r.u32(a0));
            f[2] = ps2::fromInt(std::bit_cast<int32_t>(f[2]));
            f[0] = g.read<float>(r.u32(v0));
            f[0] = g.fdiv(f[1], f[0]);
            r.compare(FPU_C_OLE_S(f[2], f[0]));
            if (!(c->fcr31 & 0x800000)) goto contact_1E1C;
            r.s32(v0, 0x590000);
            r.s32(v1, 0x590000);
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x26DF));
            taken = r.s(v0) < 0;
            f[1] = g.read<float>(r.u32(v1) + 0x26D8);
            if (taken) goto contact_1DE8;
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            goto contact_1E04;

        contact_1DE8:
            r.s32(v1, r.u32(v0) >> 1);
            r.u64(v0, r(v0) & 1);
            r.u64(v1, r(v1) | r(v0));
            f[0] = std::bit_cast<float>(r.u32(v1));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            f[0] = ps2::add(f[0], f[0]);

        contact_1E04:
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            if (!(c->fcr31 & 0x800000)) goto actionContact;
            r.u64(at, r.s(a0) < 8193);
            if (r(at) != 0) goto actionContact;

        contact_1E1C:
            r.s32(v0, 16);
            if (r(s6) == r(v0)) goto actionContact;
            r.s32(v0, 21);
            if (r(s6) == r(v0)) goto actionContact;
            f[0] = g.read<float>(r.u32(a1) + 0x30);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(v0, std::bit_cast<uint32_t>(f[0]));
            if (r.s(v0) <= 0) goto contact_1E54;
            r.u64(at, r.s(v0) < r.s(a0));
            goto contact_1E5C;

        contact_1E54:
            r.s32(v0, 0u - r.u32(v0));
            r.u64(at, r.s(v0) < r.s(a0));

        contact_1E5C:
            if (r(at) == 0) goto actionContact;
            r.s32(a0, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            r.s32(a1, g.read<uint16_t>(r.u32(a1) + 0x58));
            PES6_CALL(fnCoarseHeadingDistance, 0x9C1E68);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(v0, r.s(v0) < 32);
            if (r(v0) != 0) goto contact_1F38;
            r.s32(v0, ballAddr());
            r.s32(a0, g.read<uint16_t>(r.u32(v0) + 0x58));
            r.u64(a1, r(s3));
            PES6_CALL(fnCoarseHeadingDistance, 0x9C1E88);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(at, r.s(v0) < 33);
            if (r(at) == 0) goto contact_1F38;
            r.s32(v0, ballAddr());
            f[12] = f[28];
            f[14] = g.read<float>(r.u32(v0) + 0x20);
            f[15] = g.read<float>(r.u32(v0) + 0x28);
            f[13] = f[26];
            PES6_CALL(fnBearing, 0x9C1EB0);
            r.u64(a0, r(s3));
            r.u64(a1, r(v0));
            PES6_CALL(fnCoarseHeadingDistance, 0x9C1EBC);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(at, r.s(v0) < 64);
            if (r(at) == 0) goto contact_2B54;
            r.u64(a0, r(s3));
            r.u64(a1, r(s1));
            PES6_CALL(fnCoarseHeadingDistance, 0x9C1ED8);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(v0, r.s(v0) < 96);
            if (r(v0) != 0) goto contact_1F38;
            r.s32(v0, 0x590000);
            r.s32(v1, 0x590000);
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x26DE));
            taken = r.s(v0) < 0;
            f[1] = g.read<float>(r.u32(v1) + 0x26D8);
            if (taken) goto contact_1F10;
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            goto contact_1F2C;

        contact_1F10:
            r.s32(v1, r.u32(v0) >> 1);
            r.u64(v0, r(v0) & 1);
            r.u64(v1, r(v1) | r(v0));
            f[0] = std::bit_cast<float>(r.u32(v1));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            f[0] = ps2::add(f[0], f[0]);

        contact_1F2C:
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            if ((c->fcr31 & 0x800000)) goto contact_2B54;

        contact_1F38:
            r.u64(a0, r(s1));
            r.u64(a1, r(s3));
            PES6_CALL(fnCoarseHeadingDistance, 0x9C1F3C);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(v0, r.s(v0) < 112);
            if (r(v0) != 0) goto actionContact;
            r.s32(v0, ballAddr());
            r.s32(a0, g.read<uint16_t>(r.u32(v0) + 0x58));
            r.u64(a1, r(s3));
            PES6_CALL(fnCoarseHeadingDistance, 0x9C1F5C);
            r.u64(s7, r(v0) & 0xFFFF);
            r.s32(v0, ballAddr());
            r.s32(a0, g.read<uint16_t>(r.u32(v0) + 0x58));
            r.u64(a1, r(s1));
            PES6_CALL(fnCoarseHeadingDistance, 0x9C1F70);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(at, r.s(s7) < r.s(v0));
            if (r(at) == 0) goto contact_1F90;
            r.u64(s3, r(s1) & 0xFFFF);
            goto actionContact;

        contact_1F90:
            r.u64(s1, r(s3) & 0xFFFF);

        actionContact:
            // Use the larger of the contact radius and the measured separation.
            r.u64(at, r.s(s5) < r.s(s4));
            if (r(at) != 0) goto contact_2B7C;
            r.u64(s4, r(s5));
            goto contact_2B7C;

        contact_1FA8:
            // Check whether this point requires moving the ball away from the player.
            r.u64(a2, r(s5));
            r.u64(a0, r(player));
            r.u64(a1, r(s6));
            f[12] = f[27];
            PES6_CALL(0x9C0D40, 0x9C1FB4);
            if (r(v0) != 0) goto repositionBall;
            r.s32(v1, 0x590000);
            r.s32(v0, ballAddr());
            r.s32(a0, g.read<uint8_t>(r.u32(v1) + 0x26DC));
            r.s32(v1, 0xC3000000);
            f[0] = std::bit_cast<float>(r.u32(v1));
            r.s32(v1, r.u32(a0) << 2);
            r.s32(v1, r.u32(v1) + r.u32(v0));
            f[1] = g.read<float>(r.u32(v1) + 0x7FC);
            r.compare(FPU_C_OLT_S(f[1], f[0]));
            if (!(c->fcr31 & 0x800000)) goto contact_2084;
            r.s32(v1, 0x42200000);
            f[0] = std::bit_cast<float>(r.u32(v1));
            f[0] = ps2::sub(f[1], f[0]);
            r.compare(FPU_C_OLT_S(f[27], f[0]));
            if (!(c->fcr31 & 0x800000)) goto contact_2084;
            f[0] = ps2::sub(f[0], f[27]);
            r.s32(v1, 0x40800000);
            r.u64(a0, r(s8));
            f[1] = FPU_NEG_S(f[0]);
            f[0] = std::bit_cast<float>(r.u32(v1));
            f[0] = g.fdiv(f[1], f[0]);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(s8, std::bit_cast<uint32_t>(f[0]));
            r.s32(a0, r.u32(s8) - r.u32(a0));
            if (r.s(a0) <= 0) goto contact_2048;
            r.s32(v1, r.u32(a0) << 1);
            goto contact_2050;

        contact_2048:
            r.s32(a0, 0u - r.u32(a0));
            r.s32(v1, r.u32(a0) << 1);

        contact_2050:
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v1, r.u32(v1) << 4);
            r.s32(v1, r.u32(v1) - r.u32(a0));
            r.s32(a0, r.u32(v1) << 2);
            taken = r.s(a0) >= 0;
            r.s32(v1, int32_t(r.u32(a0)) >> 1);
            if (taken) goto contact_2070;
            r.s32(v1, r.u32(a0) + 1);
            r.s32(v1, int32_t(r.u32(v1)) >> 1);

        contact_2070:
            r.s32(s0, r.u32(s0) - r.u32(v1));
            r.u64(at, r.s(s0) < 128);
            if (r(at) == 0) goto contact_2084;
            r.s32(s0, 128);

        contact_2084:
            r.s32(a0, g.read<uint16_t>(r.u32(v0) + 0x84));
            r.s32(v1, 11);
            if (r(a0) == r(v1)) goto contact_20A8;
            r.s32(v1, 14);
            if (r(a0) == r(v1)) goto contact_20A8;
            r.s32(v1, 13);
            goto contact_20B4;

        contact_20A8:
            r.u64(s1, r(s3) & 0xFFFF);
            goto contact_20E4;

        contact_20B4:
            if (r(a0) == r(v1)) goto contact_20E0;
            r.s32(v1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.u64(at, r.s(v1) < 2048);
            if (r(at) == 0) goto contact_20E4;
            r.s32(v1, 0x590000);
            r.s32(a0, g.read<uint8_t>(playerAddr() + offsetof(Player, id)));
            r.s32(v1, g.read<uint8_t>(r.u32(v1) + 0x1E19));
            if (r(a0) != r(v1)) goto contact_20E4;

        contact_20E0:
            r.u64(s1, r(s3) & 0xFFFF);

        contact_20E4:
            f[1] = g.read<float>(r.u32(v0) + 0x30);
            f[0] = std::bit_cast<float>(0u);
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            if (!(c->fcr31 & 0x800000)) goto contact_3020;

        contact_20FC:
            r.s32(v0, 16);
            if (r(s6) == r(v0)) goto contact_3184;
            r.s32(v0, 21);
            if (r(s6) == r(v0)) goto contact_3184;
            r.s32(v0, ballAddr());
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 0x50));
            r.u64(at, r.s(v0) < 4096);
            if (r(at) == 0) goto contact_32D4;

        contact_2128:
            r.u64(s1, r(s3) & 0xFFFF);
            goto contact_2278;

        contact_2130:
            r.s32(v1, ballAddr());
            r.s32(v0, 0xC5BC0000);
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[1] = g.read<float>(r.u32(v1) + 0x30);
            r.compare(FPU_C_OLT_S(f[1], f[0]));
            if (!(c->fcr31 & 0x800000)) goto contact_21A0;
            r.s32(v0, g.read<uint32_t>(r.u32(v1) + 0x50));
            r.u64(at, r.s(v0) < 4096);
            if (r(at) == 0) goto contact_21A0;
            r.s32(v0, 0x433C0000);
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[1] = FPU_NEG_S(f[1]);
            f[0] = g.fdiv(f[1], f[0]);
            r.s32(v0, 0x55550000);
            r.u64(v0, r(v0) | 0x5556);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(s1, std::bit_cast<uint32_t>(f[0]));
            multiply(c, 0, v0, s1);
            r.s32(v1, r.u32(s1) >> 31);
            r.u64(v0, c->hi);
            r.s32(a0, r.u32(v0) + r.u32(v1));
            PES6_CALL(fnRandomBelow, 0x9C2194);
            r.s32(s8, r.u32(s1) + r.u32(v0));

        contact_21A0:
            r.s32(v0, ballAddr());
            r.u64(a1, r(s3));
            r.s32(v0, g.read<uint16_t>(r.u32(v0) + 0x58));
            r.s32(v0, r.u32(v0) + 0x7FFF);
            r.s32(v0, r.u32(v0) + 1);
            r.u64(a0, r(v0) & 0xFFFF);
            PES6_CALL(fnCoarseHeadingDistance, 0x9C21B4);
            r.u64(s1, r(v0) & 0xFFFF);
            r.u64(at, r.s(s1) < 53);
            if (r(at) != 0) goto varyDeflection;
            r.u64(s1, 52);

        varyDeflection:
            // Vary the deflection relative to the incoming ball heading.
            r.s32(a0, 6);
            PES6_CALL(fnRandomBelow, 0x9C21D0);
            r.s32(v1, r.u32(v0) + 0xF);
            r.u64(v0, r(s1) & 0xFFFF);
            multiply(c, v1, v0, v1);
            r.s32(v0, 0x66660000);
            r.u64(v0, r(v0) | 0x6667);
            multiply(c, 0, v0, v1);
            r.s32(a2, r.u32(v1) >> 31);
            r.u64(a1, c->hi);
            r.s32(a0, ballAddr());
            r.s32(v0, 0x10000);
            r.u64(v1, r(s3) & 0xFFFF);
            r.u64(v0, r(v0) | 0x8000);
            r.u64(at, 0 | 0x8001);
            r.s32(a1, int32_t(r.u32(a1)) >> 2);
            r.s32(a1, r.u32(a1) + r.u32(a2));
            r.s32(a0, g.read<uint16_t>(r.u32(a0) + 0x58));
            r.s32(v1, r.u32(v1) - r.u32(a0));
            r.s32(v0, r.u32(v1) + r.u32(v0));
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(at, r.s(v0) < r.s(at));
            taken = r(at) != 0;
            r.u64(a1, r(a1) & 0xFFFF);
            if (taken) goto contact_2240;
            r.s32(v0, r.u32(a0) + 0x1000);
            r.u64(s3, r(v0) & 0xFFFF);
            goto contact_2248;

        contact_2240:
            r.s32(v0, r.u32(a0) - 0x1000);
            r.u64(s3, r(v0) & 0xFFFF);

        contact_2248:
            r.s32(v1, r.u32(a0) + 0x7FFF);
            r.u64(v0, r(a1) & 0xFFFF);
            r.s32(v1, r.u32(v1) + 1);
            r.s32(v0, r.u32(v0) << 8);
            r.u64(a1, r(v1) & 0xFFFF);
            r.u64(a2, r(v0) & 0xFFFF);
            r.u64(a0, r(s3));
            PES6_CALL(fnTurnToward, 0x9C2260);
            r.u64(s1, r(v0) & 0xFFFF);
            goto contact_2278;

        contact_2270:
            goto finishContact;

        contact_2278:
            r.s32(v0, ballAddr());
            r.s32(v1, g.read<uint32_t>(r.u32(v0) + 0x50));
            r.u64(at, r.s(v1) < 4096);
            if (r(at) == 0) goto compareDeflection;
            r.s32(v1, 0x590000);
            r.s32(a0, g.read<uint8_t>(playerAddr() + offsetof(Player, id)));
            r.s32(v1, g.read<uint8_t>(r.u32(v1) + 0x1E4C));
            if (r(a0) != r(v1)) goto contact_3464;
            r.s32(a3, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a2, 0x590000);
            r.s32(v1, 0xB30F0000);
            r.s32(a1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a2, r.u32(a2) + 0x2980);
            r.u64(v1, r(v1) | 0x6353);
            r.s32(a0, r.u32(a3) << 4);
            r.s32(a3, r.u32(a0) - r.u32(a3));
            r.s32(a0, r.u32(a1) << 4);
            r.s32(a1, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a3) << 3);
            r.s32(a3, r.u32(a0) - r.u32(a3));
            r.s32(a0, r.u32(a1) << 3);
            r.s32(a0, r.u32(a0) - r.u32(a1));
            r.s32(a1, r.u32(a3) << 8);
            r.s32(a0, r.u32(a0) << 3);
            r.s32(a1, r.u32(a2) + r.u32(a1));
            r.s32(a0, r.u32(a0) + r.u32(a1));
            r.s32(a0, g.read<uint8_t>(r.u32(a0) + 0x8C));
            r.u64(a0, r(a0) << 56);
            r.u64(a0, r(a0) >> 58);
            r.s32(a0, r.u32(a0) + 0x94);
            r.s32(a0, 0u - r.u32(a0));
            r.s32(a1, r.u32(a0) << 6);
            multiply(c, 0, v1, a1);
            r.s32(a0, r.u32(a1) >> 31);
            r.u64(v1, c->hi);
            f[0] = g.read<float>(r.u32(v0) + 0x7FC);
            r.s32(v0, r.u32(v1) + r.u32(a1));
            r.s32(v0, int32_t(r.u32(v0)) >> 7);
            r.s32(v0, r.u32(v0) + r.u32(a0));
            f[1] = std::bit_cast<float>(r.u32(v0));
            f[1] = ps2::fromInt(std::bit_cast<int32_t>(f[1]));
            r.compare(FPU_C_OLT_S(f[0], f[1]));
            if ((c->fcr31 & 0x800000)) goto contact_3464;

        compareDeflection:
            // Reduce the impulse for a fast ball crossing the player's travel direction.
            r.s32(a1, g.read<uint16_t>(playerAddr() + offsetof(Player, moveDir)));
            r.u64(a0, r(s1));
            PES6_CALL(fnCoarseHeadingDistance, 0x9C233C);
            r.u64(s4, r(v0) & 0xFFFF);
            r.s32(v0, ballAddr());
            r.s32(v1, g.read<uint32_t>(r.u32(v0) + 0x50));
            r.u64(at, r.s(v1) < 4097);
            if (r(at) != 0) goto contact_237C;
            r.u64(a0, r(s4) & 0xFFFF);
            r.u64(v1, r.s(a0) < 32);
            if (r(v1) != 0) goto contact_237C;
            r.s32(v1, r.u32(a0) + 0x40);
            r.s32(a0, r.u32(s0) << 6);
            divide(c, int32_t(r.u32(a0)), int32_t(r.u32(v1)));
            r.u64(s0, c->lo);

        contact_237C:
            r.s32(v1, 0x590000);
            r.s32(a0, g.read<uint8_t>(playerAddr() + offsetof(Player, id)));
            r.s32(v1, g.read<uint8_t>(r.u32(v1) + 0x1E19));
            if (r(a0) != r(v1)) goto contact_23D8;
            r.s32(v1, 0x590000);
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(r.u32(v1) + 0x26F4));
            taken = r.s(v1) < 0;
            f[1] = g.read<float>(r.u32(a0) + 0x26D8);
            if (taken) goto contact_23B0;
            f[0] = std::bit_cast<float>(r.u32(v1));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            goto contact_23CC;

        contact_23B0:
            r.s32(a0, r.u32(v1) >> 1);
            r.u64(v1, r(v1) & 1);
            r.u64(a0, r(a0) | r(v1));
            f[0] = std::bit_cast<float>(r.u32(a0));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            f[0] = ps2::add(f[0], f[0]);

        contact_23CC:
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            if ((c->fcr31 & 0x800000)) goto contact_243C;

        contact_23D8:
            r.s32(v1, 0x590000);
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(r.u32(v1) + 0x26E4));
            taken = r.s(v1) < 0;
            f[1] = g.read<float>(r.u32(a0) + 0x26D8);
            if (taken) goto contact_23F8;
            f[0] = std::bit_cast<float>(r.u32(v1));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            goto contact_2414;

        contact_23F8:
            r.s32(a0, r.u32(v1) >> 1);
            r.u64(v1, r(v1) & 1);
            r.u64(a0, r(a0) | r(v1));
            f[0] = std::bit_cast<float>(r.u32(a0));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            f[0] = ps2::add(f[0], f[0]);

        contact_2414:
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            if ((c->fcr31 & 0x800000)) goto contact_243C;
            r.s32(a0, g.read<uint16_t>(r.u32(v0) + 0x58));
            r.u64(a1, r(s1));
            PES6_CALL(fnCoarseHeadingDistance, 0x9C2424);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(v0, r.s(v0) < 64);
            if (r(v0) != 0) goto contact_25A4;

        contact_243C:
            r.s32(v1, ballAddr());
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, g.read<uint32_t>(r.u32(v1) + 0x50));
            r.u64(at, r.s(v1) < r.s(v0));
            if (r(at) == 0) goto contact_25A4;
            r.u64(a1, r(s3));
            r.u64(a0, r(s1));
            PES6_CALL(fnCoarseHeadingDistance, 0x9C2458);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(at, r.s(v0) < 33);
            if (r(at) == 0) goto contact_25A4;
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.u64(at, r.s(v0) < 2561);
            if (r(at) != 0) goto contact_25A4;
            r.u64(v0, r(s4) & 0xFFFF);
            r.u64(at, r.s(v0) < 41);
            if (r(at) == 0) goto contact_25A4;
            r.s32(v0, ballAddr());
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 0x50));
            r.u64(at, r.s(v0) < 10240);
            if (r(at) == 0) goto contact_24D0;
            r.s32(a0, 48);
            PES6_CALL(fnRandomBelow, 0x9C24A4);
            r.s32(v1, r.u32(v0) + 0xC0);
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            multiply(c, v0, v0, v1);
            taken = r.s(v0) >= 0;
            r.s32(s0, int32_t(r.u32(v0)) >> 8);
            if (taken) goto contact_24F8;
            r.s32(v0, r.u32(v0) + 0xFF);
            r.s32(s0, int32_t(r.u32(v0)) >> 8);
            r.u64(a0, r(s0));
            goto contact_24FC;

        contact_24D0:
            r.s32(a0, 48);
            PES6_CALL(fnRandomBelow, 0x9C24D0);
            r.s32(v1, r.u32(v0) + 0x30);
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            multiply(c, v1, v0, v1);
            taken = r.s(v1) >= 0;
            r.s32(v0, int32_t(r.u32(v1)) >> 8);
            if (taken) goto contact_24F4;
            r.s32(v0, r.u32(v1) + 0xFF);
            r.s32(v0, int32_t(r.u32(v0)) >> 8);

        contact_24F4:
            r.s32(s0, r.u32(s0) + r.u32(v0));

        contact_24F8:
            r.u64(a0, r(s0));

        contact_24FC:
            r.s32(a1, 2560);
            PES6_CALL(fnMaxSigned, 0x9C24FC);
            r.s32(a1, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v1, 0x51EB0000);
            r.u64(v1, r(v1) | 0x851F);
            r.s32(a0, r.u32(a1) << 3);
            r.s32(a0, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a0) << 3);
            r.s32(a0, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a0) << 1);
            multiply(c, 0, v1, a0);
            r.s32(a1, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.u64(a0, r(v0));
            r.s32(v0, int32_t(r.u32(v1)) >> 5);
            r.s32(v0, r.u32(v0) + r.u32(a1));
            r.s32(a1, r.u32(v0) + 0x100);
            PES6_CALL(fnMaxSigned, 0x9C2540);
            r.u64(s0, r(v0));
            taken = r.s(s0) >= 0;
            r.s32(s3, int32_t(r.u32(s0)) >> 7);
            if (taken) goto offsetBall;
            r.s32(v0, r.u32(s0) + 0x7F);
            r.s32(s3, int32_t(r.u32(v0)) >> 7);

        offsetBall:
            // Project the displacement along the chosen direction.
            r.u64(a0, r(s1));
            r.u64(a1, r(s3));
            PES6_CALL(fnSineOffset, 0x9C2560);
            f[0] = std::bit_cast<float>(r.u32(v0));
            r.s32(v1, ballAddr());
            r.u64(a1, r(s3));
            r.u64(a0, r(s1));
            f[1] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            f[0] = g.read<float>(r.u32(v1) + 0x10);
            f[0] = ps2::add(f[0], f[1]);
            g.write(r.u32(v1) + 0x10, f[0]);
            PES6_CALL(fnCosineOffset, 0x9C2584);
            f[0] = std::bit_cast<float>(r.u32(v0));
            r.s32(v0, ballAddr());
            f[1] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            f[0] = g.read<float>(r.u32(v0) + 0x18);
            f[0] = ps2::add(f[0], f[1]);
            g.write(r.u32(v0) + 0x18, f[0]);

        contact_25A4:
            r.s32(v0, 0x590000);
            r.s32(v1, ballAddr());
            r.s32(a0, g.read<uint8_t>(r.u32(v0) + 0x26DD));
            g.write<uint8_t>(r.u32(v1) + 0x65, r.u32(a0));
            r.s32(v0, 0x590000);
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x1E19));
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, id)));
            if (r(v1) != r(v0)) goto contact_25DC;
            r.s32(v1, ballAddr());
            r.s32(v0, 11);
            r.s32(v1, g.read<uint16_t>(r.u32(v1) + 0x84));
            if (r(v1) == r(v0)) goto contact_266C;

        contact_25DC:
            r.s32(v0, g.read<uint32_t>(g.sp() + responseMode));
            r.s32(v1, 1);
            if (r(v0) != r(v1)) goto contact_34C0;
            r.s32(v1, 0x590000);
            r.s32(v0, 0x590000);
            r.s32(a0, g.read<uint8_t>(r.u32(v1) + 0x26DF));
            taken = r.s(a0) < 0;
            f[1] = g.read<float>(r.u32(v0) + 0x26D8);
            if (taken) goto contact_260C;
            f[0] = std::bit_cast<float>(r.u32(a0));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            goto contact_2628;

        contact_260C:
            r.s32(v1, r.u32(a0) >> 1);
            r.u64(v0, r(a0) & 1);
            r.u64(v1, r(v1) | r(v0));
            f[0] = std::bit_cast<float>(r.u32(v1));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            f[0] = ps2::add(f[0], f[0]);

        contact_2628:
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            if ((c->fcr31 & 0x800000)) goto contact_266C;
            if (r.s(a0) < 0) goto contact_2648;
            f[0] = std::bit_cast<float>(r.u32(a0));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            goto contact_2664;

        contact_2648:
            r.s32(v1, r.u32(a0) >> 1);
            r.u64(v0, r(a0) & 1);
            r.u64(v1, r(v1) | r(v0));
            f[0] = std::bit_cast<float>(r.u32(v1));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            f[0] = ps2::add(f[0], f[0]);

        contact_2664:
            r.s32(v0, 0x590000);
            g.write(r.u32(v0) + 0x26D8, f[0]);

        contact_266C:
            r.s32(a0, g.read<uint32_t>(playerAddr() + offsetof(Player, info)));
            r.s32(v0, 222);
            r.s32(v1, g.read<uint16_t>(r.u32(a0) + 0x30));
            if (r(v1) == r(v0)) goto contact_26B8;
            r.s32(v0, 220);
            if (r(v1) == r(v0)) goto contact_26B8;
            r.s32(v0, 216);
            if (r(v1) == r(v0)) goto contact_26B8;
            r.s32(v0, 212);
            if (r(v1) == r(v0)) goto contact_26B8;
            r.s32(v0, 208);
            if (r(v1) == r(v0)) goto contact_26B8;
            r.u64(v0, 0);
            goto contact_26F0;

        contact_26B8:
            r.s32(v0, g.read<uint8_t>(r.u32(a0) + 0x2D));
            if (r(v0) != 0) goto contact_26D8;
            r.s32(v0, 9);
            if (r(s6) == r(v0)) goto contact_26EC;
            r.u64(v0, 0);
            goto contact_26F0;

        contact_26D8:
            r.s32(v0, 4);
            if (r(s6) == r(v0)) goto contact_26EC;
            r.u64(v0, 0);
            goto contact_26F0;

        contact_26EC:
            r.s32(v0, 5120);

        contact_26F0:
            r.s32(s0, r.u32(s0) + r.u32(v0));
            r.s32(v0, ballAddr());
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 0x50));
            r.u64(at, r.s(v0) < 1024);
            if (r(at) == 0) goto contact_2714;
            r.s32(v0, g.read<uint32_t>(playerAddr() + offsetof(Player, speed)));
            r.s32(v0, r.u32(v0) + 0x400);
            r.s32(s0, r.u32(s0) + r.u32(v0));

        contact_2714:
            r.s32(v0, 0x590000);
            r.u64(a1, r(s1));
            r.s32(t0, g.read<uint8_t>(r.u32(v0) + 0x22D7));
            r.u64(a2, r(s8));
            r.u64(a3, r(s0));
            r.u64(a0, r(player));
            PES6_CALL(0x9BECB0, 0x9C2728);
            r.s32(v0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, id)));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x1E19));
            if (r(v1) != r(v0)) goto contact_277C;
            r.s32(v1, ballAddr());
            r.s32(v0, g.read<uint32_t>(r.u32(v1) + 0x50));
            r.u64(at, r.s(v0) < 10241);
            if (r(at) == 0) goto contact_277C;
            f[1] = g.read<float>(r.u32(v1) + 0x30);
            r.s32(v0, 0x45BC0000);
            f[0] = std::bit_cast<float>(r.u32(v0));
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            if ((c->fcr31 & 0x800000)) goto contact_277C;
            g.write<uint8_t>(r.u32(v1) + 0x65, 0u);
            goto adjustHeight;

        contact_277C:
            r.s32(v0, ballAddr());
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 0x50));
            r.u64(at, r.s(v0) < 3072);
            if (r(at) == 0) goto adjustHeight;
            r.s32(v1, 0x590000);
            r.s32(v0, 0x590000);
            r.s32(a0, g.read<uint8_t>(r.u32(v1) + 0x26E4));
            taken = r.s(a0) < 0;
            f[1] = g.read<float>(r.u32(v0) + 0x26D8);
            if (taken) goto contact_27B0;
            f[0] = std::bit_cast<float>(r.u32(a0));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            goto contact_27CC;

        contact_27B0:
            r.s32(v1, r.u32(a0) >> 1);
            r.u64(v0, r(a0) & 1);
            r.u64(v1, r(v1) | r(v0));
            f[0] = std::bit_cast<float>(r.u32(v1));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            f[0] = ps2::add(f[0], f[0]);

        contact_27CC:
            r.compare(FPU_C_OLT_S(f[1], f[0]));
            if ((c->fcr31 & 0x800000)) goto adjustHeight;
            if (r.s(a0) < 0) goto contact_27EC;
            f[0] = std::bit_cast<float>(r.u32(a0));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            goto contact_2808;

        contact_27EC:
            r.s32(v1, r.u32(a0) >> 1);
            r.u64(v0, r(a0) & 1);
            r.u64(v1, r(v1) | r(v0));
            f[0] = std::bit_cast<float>(r.u32(v1));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            f[0] = ps2::add(f[0], f[0]);

        contact_2808:
            r.s32(v0, 0x590000);
            g.write(r.u32(v0) + 0x26D8, f[0]);

        adjustHeight:
            // Move a low ball by its vertical velocity and enforce the height limit.
            r.s32(a0, ballAddr());
            r.s32(v0, 0xC2000000);
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[2] = g.read<float>(r.u32(a0) + 0x14);
            r.compare(FPU_C_OLE_S(f[2], f[0]));
            taken = !(c->fcr31 & 0x800000);
            r.s32(v1, r.u32(a0) + 0x14);
            if (taken) goto contact_34CC;

        contact_282C:
            r.s32(v1, ballAddr());
            r.s32(v0, 0xC1E00000);
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[1] = g.read<float>(r.u32(v1) + 0x14);
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            taken = !(c->fcr31 & 0x800000);
            r.s32(v0, r.u32(v1) + 0x14);
            if (taken) goto contact_34EC;

        placeBall:
            // Set the placed state and record the touching team.
            r.s32(v1, ballAddr());
            r.s32(a0, 4);
            r.s32(v0, 8);
            g.write<uint8_t>(r.u32(v1) + 0x62, r.u32(a0));
            r.s32(v1, g.read<uint8_t>(playerAddr() + movementMode));
            if (r(v1) != r(v0)) goto contact_34F4;
            r.s32(a0, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));

        contact_2868:
            r.s32(v1, 0x590000);
            r.s32(v1, r.u32(v1) + 0x1E67);
            r.s32(v0, 1);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint8_t>(r.u32(v1), r.u32(v0));
            goto finishContact;

        midpoint:
            // Average both XYZ triples into the shared contact point.
            f[0] = ps2::add(f[23], f[22]);
            r.s32(a1, 0x40000000);
            r.s32(v1, 0x590000);
            r.s32(a0, 0x590000);
            r.s32(v0, 0x590000);
            f[2] = std::bit_cast<float>(r.u32(a1));
            f[1] = ps2::add(f[25], f[24]);
            f[0] = g.fdiv(f[0], f[2]);
            g.write(r.u32(v1) + 0x1E70, f[0]);
            f[0] = ps2::add(f[21], f[20]);
            f[1] = g.fdiv(f[1], f[2]);
            f[0] = g.fdiv(f[0], f[2]);
            g.write(r.u32(a0) + 0x1E6C, f[1]);
            g.write(r.u32(v0) + 0x1E74, f[0]);
            PES6_BACK(0x9C28BC, 0x9C18D8);
            goto pointRadius;

        projectPoint:
            // Add this tick's player travel to the animated point.
            r.s32(v0, 0x590000);
            r.s32(v1, 0x590000);
            f[1] = g.read<float>(r.u32(v0) + 0x1E6C);
            r.s32(a0, 0x590000);
            f[2] = g.read<float>(playerAddr() + offsetof(Player, velX));
            f[0] = g.read<float>(r.u32(v1) + 0x1E74);
            r.s32(v0, 0x590000);
            f[1] = ps2::add(f[1], f[2]);
            g.write(r.u32(a0) + 0x1E6C, f[1]);
            f[1] = g.read<float>(playerAddr() + 0xF8);
            f[0] = ps2::add(f[0], f[1]);
            g.write(r.u32(v0) + 0x1E74, f[0]);
            PES6_BACK(0x9C28F0, 0x9C17DC);
            goto cachePoint;

        reusePoint:
            // Restore the cached XYZ triple without querying the pose again.
            f[2] = g.read<float>(r.u32(s7));
            r.s32(a0, 0x590000);
            f[1] = g.read<float>(r.u32(s7) + 4);
            r.s32(v1, 0x590000);
            f[0] = g.read<float>(r.u32(s7) + 8);
            r.s32(v0, 0x590000);
            g.write(r.u32(a0) + 0x1E6C, f[2]);
            g.write(r.u32(v1) + 0x1E70, f[1]);
            g.write(r.u32(v0) + 0x1E74, f[0]);
            PES6_BACK(0x9C2918, 0x9C1800);
            goto contact_1800;

        contact_2920:
            f[12] = f[31];
            f[13] = f[30];
            f[14] = f[29];
            PES6_CALL(0xC6A960, 0x9C2928);
            if (r(v0) != 0)
            {
                PES6_BACK(0x9C2930, 0x9C1CD0);
                goto nextBone;
            }
            PES6_BACK(0x9C2938, 0x9C1970);
            goto horizontalGap;

        contact_2940:
            // Response 255 reports the first hit immediately, including the bone and bearing.
            r.s32(v1, 0x590000);
            r.s32(v0, 0x590000);
            f[12] = g.read<float>(r.u32(v1) + 0x1E6C);
            f[13] = g.read<float>(r.u32(v0) + 0x1E74);
            f[14] = f[31];
            f[15] = f[29];
            PES6_CALL(fnBearing, 0x9C2954);
            r.s32(v1, 0x590000);
            r.s32(a0, r.u32(s3) << 1);
            g.write<uint16_t>(r.u32(v1) + 0x226E, r.u32(v0));
            r.s32(v0, 0xCB0000);
            r.s32(v1, 0x590000);
            r.s32(v0, r.u32(v0) - 0x5A40);
            r.s32(v0, r.u32(v0) + r.u32(a0));
            r.s32(a1, g.read<uint8_t>(r.u32(v0)));
            r.s32(a0, ballAddr());
            r.s32(v0, 1);
            g.write<uint8_t>(r.u32(a0) + 0x1484, r.u32(a1));
            g.write<uint8_t>(r.u32(v1) + 0x22D7, r.u32(a1));
            goto finishContact;

        noContact:
            // Retry with the next ball sample, reusing the pose for up to three passes.
            r.s32(v0, g.read<uint32_t>(g.sp() + sampleIndex));
            r.s32(v0, r.u32(v0) + 1);
            g.write<uint32_t>(g.sp() + sampleIndex, r.u32(v0));
            r.u64(v0, r.s(v0) < 3);
            if (r(v0) != 0)
            {
                PES6_BACK(0x9C29A0, 0x9C1454);
                goto chooseBallSample;
            }
            r.s32(v0, 0x7FFF0000);
            PES6_BACK(0x9C29A8, 0x9C1D00);
            goto contact_1D00;

        contact_29B0:
            r.u64(v0, 0);
            goto finishContact;

        alternateContact:
            // Response 254 compares vertical and horizontal separation before redirecting the ball.
            f[14] = f[31];
            f[15] = f[29];
            f[12] = f[28];
            f[13] = f[26];
            PES6_CALL(fnBearing, 0x9C29C4);
            r.u64(s0, r(v0) & 0xFFFF);
            r.s32(v1, g.read<uint32_t>(g.sp() + bestHorizontalSq));
            r.s32(v0, g.read<uint32_t>(g.sp() + bestVerticalSq));
            r.u64(at, r.s(v0) < r.s(v1));
            if (r(at) == 0) goto contact_2A78;
            r.s32(v0, 0x46800000);
            r.s32(v1, ballAddr());
            f[1] = std::bit_cast<float>(r.u32(v0));
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32420));
            f[2] = g.read<float>(r.u32(v1) + 0x50);
            f[0] = g.read<float>(r.u32(v0));
            f[2] = ps2::fromInt(std::bit_cast<int32_t>(f[2]));
            f[0] = g.fdiv(f[1], f[0]);
            r.compare(FPU_C_OLE_S(f[2], f[0]));
            if ((c->fcr31 & 0x800000)) goto contact_2A78;
            r.s32(a1, g.read<uint16_t>(r.u32(v1) + 0x58));
            r.s32(a0, g.read<uint16_t>(playerAddr() + offsetof(Player, moveDir)));
            PES6_CALL(fnCoarseHeadingDistance, 0x9C2A1C);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(v0, r.s(v0) < 32);
            if (r(v0) != 0) goto contact_2A78;
            r.s32(v0, ballAddr());
            r.s32(a0, g.read<uint16_t>(r.u32(v0) + 0x58));
            r.u64(a1, r(s0));
            PES6_CALL(fnCoarseHeadingDistance, 0x9C2A3C);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(at, r.s(v0) < 33);
            if (r(at) == 0) goto contact_2A78;
            r.s32(v0, ballAddr());
            r.u64(a0, r(s1));
            r.s32(a2, 2048);
            r.s32(v0, g.read<uint16_t>(r.u32(v0) + 0x58));
            r.s32(v0, r.u32(v0) + 0x7FFF);
            r.s32(v0, r.u32(v0) + 1);
            r.u64(a1, r(v0) & 0xFFFF);
            PES6_CALL(fnTurnToward, 0x9C2A6C);
            r.u64(s0, r(v0) & 0xFFFF);

        contact_2A78:
            r.s32(v0, r.u32(s5) + 4);
            r.u64(at, r.s(v0) < r.s(s4));
            if (r(at) != 0) goto contact_2A90;
            r.u64(s4, r(s5));
            goto contact_2A94;

        contact_2A90:
            r.s32(s4, r.u32(s4) - 4);

        contact_2A94:
            // Offset from the winning point and synchronize the first trajectory sample.
            r.u64(a0, r(s0));
            r.u64(a1, r(s4));
            PES6_CALL(fnSineOffset, 0x9C2A98);
            f[0] = std::bit_cast<float>(r.u32(v0));
            r.s32(v1, ballAddr());
            r.u64(a1, r(s4));
            r.u64(a0, r(s0));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            r.s32(v0, 0x590000);
            f[0] = ps2::add(f[28], f[0]);
            g.write(r.u32(v1) + 0x10, f[0]);
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x26DC));
            r.s32(v1, ballAddr());
            r.s32(v0, r.u32(v0) << 2);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            f[0] = g.read<float>(r.u32(v0) + 0x7FC);
            g.write(r.u32(v1) + 0x14, f[0]);
            PES6_CALL(fnCosineOffset, 0x9C2AD4);
            f[0] = std::bit_cast<float>(r.u32(v0));
            r.s32(a1, ballAddr());
            r.s32(v1, r.u32(s6) << 1);
            r.s32(a3, 4);
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            r.s32(v0, 0xCB0000);
            r.s32(v0, r.u32(v0) - 0x5A40);
            r.s32(a0, 0x590000);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(a2, g.read<uint8_t>(r.u32(v0)));
            r.s32(v1, 0x590000);
            f[0] = ps2::add(f[26], f[0]);
            r.s32(v0, 1);
            g.write(r.u32(a1) + 0x18, f[0]);
            r.s32(a1, ballAddr());
            f[0] = g.read<float>(r.u32(a1) + 0x10);
            g.write(r.u32(a1) + 0x47C, f[0]);
            r.s32(a1, ballAddr());
            f[0] = g.read<float>(r.u32(a1) + 0x14);
            g.write(r.u32(a1) + 0x7FC, f[0]);
            r.s32(a1, ballAddr());
            f[0] = g.read<float>(r.u32(a1) + 0x18);
            g.write(r.u32(a1) + 0xB7C, f[0]);
            r.s32(a1, ballAddr());
            g.write<uint8_t>(r.u32(a1) + 0x62, r.u32(a3));
            r.s32(a1, ballAddr());
            g.write<uint8_t>(r.u32(a1) + 0x1484, r.u32(a2));
            g.write<uint8_t>(r.u32(a0) + 0x22D7, r.u32(a2));
            g.write<uint16_t>(r.u32(v1) + 0x226E, r.u32(s0));
            goto finishContact;

        contact_2B54:
            r.s32(v0, ballAddr());
            r.u64(a0, r(s1));
            r.s32(a2, 2048);
            r.s32(v0, g.read<uint16_t>(r.u32(v0) + 0x58));
            r.s32(v0, r.u32(v0) + 0x7FFF);
            r.s32(v0, r.u32(v0) + 1);
            r.u64(a1, r(v0) & 0xFFFF);
            PES6_CALL(fnTurnToward, 0x9C2B6C);
            r.u64(s3, r(v0) & 0xFFFF);
            PES6_BACK(0x9C2B74, 0x9C1F94);
            goto actionContact;

        contact_2B7C:
            r.u64(a0, r(s3));
            r.u64(a1, r(s4));
            PES6_CALL(fnSineOffset, 0x9C2B80);
            f[0] = std::bit_cast<float>(r.u32(v0));
            r.s32(v1, ballAddr());
            r.u64(a0, r(s3));
            r.u64(a1, r(s4));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            r.s32(v0, 0x590000);
            f[0] = ps2::add(f[28], f[0]);
            g.write(r.u32(v1) + 0x10, f[0]);
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x26DC));
            r.s32(v1, ballAddr());
            r.s32(v0, r.u32(v0) << 2);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            f[0] = g.read<float>(r.u32(v0) + 0x7FC);
            g.write(r.u32(v1) + 0x14, f[0]);
            PES6_CALL(fnCosineOffset, 0x9C2BBC);
            f[0] = std::bit_cast<float>(r.u32(v0));
            r.s32(v1, ballAddr());
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            r.s32(v0, 1);
            f[0] = ps2::add(f[26], f[0]);
            g.write(r.u32(v1) + 0x18, f[0]);
            r.s32(v1, g.read<uint32_t>(g.sp() + responseMode));
            if (r(v1) == r(v0))
            {
                PES6_BACK(0x9C2BE0, 0x9C2130);
                goto contact_2130;
            }
            if (r(v1) == 0)
            {
                PES6_BACK(0x9C2BE8, 0x9C1FA8);
                goto contact_1FA8;
            }
            PES6_BACK(0x9C2BF0, 0x9C2270);
            goto contact_2270;

        repositionBall:
            // Measure the direction from the predicted ball position back to the player.
            r.s32(s3, ballAddr());
            f[15] = g.read<float>(playerAddr() + offsetof(Player, posZ));
            f[12] = g.read<float>(r.u32(s3) + 0x47C);
            f[13] = g.read<float>(r.u32(s3) + 0xB7C);
            f[14] = g.read<float>(playerAddr() + offsetof(Player, posX));
            PES6_CALL(fnBearing, 0x9C2C08);
            r.s32(a2, g.read<uint16_t>(r.u32(s3) + 0x58));
            r.u64(a3, r(v0) & 0xFFFF);
            r.s32(a1, 0x10000);
            r.u64(v1, 0 | 0x8001);
            r.s32(s0, 1);
            r.s32(v0, -1);
            r.s32(a0, 2048);
            r.s32(a2, r.u32(a3) - r.u32(a2));
            r.s32(a1, r.u32(a2) + r.u32(a1));
            r.u64(a1, r(a1) & 0xFFFF);
            r.u64(s5, r.s(a1) < r.s(v1));
            if (r(s5)) SET_GPR_VEC(c, s0, g.reg128(v0));
            PES6_CALL(fnRandomBelow, 0x9C2C3C);
            r.s32(v0, r.u32(v0) + 0x800);
            multiply(c, a1, s0, v0);
            r.s32(a0, g.read<uint16_t>(r.u32(s3) + 0x58));
            f[0] = g.read<float>(r.u32(s3) + 0x47C);
            r.s32(v0, r.u32(s4) << 1);
            r.s32(v1, r.u32(v0) + r.u32(s4));
            r.s32(a0, r.u32(a0) + r.u32(a1));
            r.s32(v0, int32_t(r.u32(v1)) >> 2);
            g.write(r.u32(s3) + 0x10, f[0]);
            taken = r.s(v1) >= 0;
            r.u64(s3, r(a0) & 0xFFFF);
            if (taken) goto contact_2C78;
            r.s32(v0, r.u32(v1) + 3);
            r.s32(v0, int32_t(r.u32(v0)) >> 2);

        contact_2C78:
            f[0] = std::bit_cast<float>(r.u32(v0));
            r.s32(v1, ballAddr());
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            r.s32(v0, 0xC1E00000);
            f[0] = ps2::sub(f[27], f[0]);
            g.write(r.u32(v1) + 0x14, f[0]);
            r.s32(v1, ballAddr());
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[1] = g.read<float>(r.u32(v1) + 0x14);
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            taken = !(c->fcr31 & 0x800000);
            r.s32(v0, r.u32(v1) + 0x14);
            if (taken) goto contact_2F2C;

        contact_2CA8:
            r.s32(v0, ballAddr());
            f[0] = g.read<float>(r.u32(v0) + 0xB7C);
            g.write(r.u32(v0) + 0x18, f[0]);
            r.s32(v0, ballAddr());
            r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0x58));
            r.u64(a0, r(s3));
            PES6_CALL(fnCoarseHeadingDistance, 0x9C2CBC);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(at, r.s(v0) < 65);
            if (r(at) == 0) goto contact_2F34;
            r.s32(s0, 1);
            r.s32(v0, -1);
            if (r(s5)) SET_GPR_VEC(c, s0, g.reg128(v0));
            r.s32(a0, 8192);
            PES6_CALL(fnRandomBelow, 0x9C2CE0);
            r.s32(v0, r.u32(v0) + 0x800);
            multiply(c, v1, s0, v0);
            r.u64(v0, r(s3) & 0xFFFF);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.u64(s1, r(v0) & 0xFFFF);

        contact_2CFC:
            r.s32(a0, 31);
            PES6_CALL(fnRandomBelow, 0x9C2CFC);
            r.s32(s0, r.u32(v0) + 0x32);
            r.s32(v0, ballAddr());
            r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0x58));
            r.u64(a0, r(s1));
            PES6_CALL(fnCoarseHeadingDistance, 0x9C2D10);
            r.u64(v1, r(v0) & 0xFFFF);
            r.s32(v0, 192);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            multiply(c, v1, s0, v0);
            r.s32(v0, 0x2AAA0000);
            r.u64(v0, r(v0) | 0xAAAB);
            multiply(c, 0, v0, v1);
            r.s32(v1, r.u32(v1) >> 31);
            r.u64(v0, c->hi);
            r.s32(s0, ballAddr());
            r.s32(v0, int32_t(r.u32(v0)) >> 5);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(a0, g.read<uint32_t>(r.u32(s0) + 0x50));
            r.s32(s3, r.u32(a0) - r.u32(v0));
            if (r.s(s3) < 0) goto contact_2F5C;

        contact_2D5C:
            f[2] = g.read<float>(r.u32(s0) + 0x30);
            r.s32(v0, 0xC53C0000);
            f[0] = std::bit_cast<float>(r.u32(v0));
            r.compare(FPU_C_OLT_S(f[2], f[0]));
            if ((c->fcr31 & 0x800000)) goto contact_2F64;
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[2]));
            r.s32(v1, std::bit_cast<uint32_t>(f[0]));
            if (r.s(v1) <= 0) goto contact_2D94;
            r.s32(v0, r.u32(a0) + 1);
            goto contact_2D9C;

        contact_2D94:
            r.s32(v1, 0u - r.u32(v1));
            r.s32(v0, r.u32(a0) + 1);

        contact_2D9C:
            divide(c, int32_t(r.u32(v1)), int32_t(r.u32(v0)));
            r.u64(v1, c->lo);
            r.s32(v0, 0x3F800000);
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[1] = std::bit_cast<float>(r.u32(v1));
            f[1] = ps2::fromInt(std::bit_cast<int32_t>(f[1]));
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            if ((c->fcr31 & 0x800000)) goto contact_2DF0;
            r.s32(v0, 0x433C0000);
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[0] = g.fdiv(f[2], f[0]);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(a0, std::bit_cast<uint32_t>(f[0]));
            PES6_CALL(fnRandomBelow, 0x9C2DE0);
            r.s32(s8, 0u - r.u32(v0));
            goto contact_2E2C;

        contact_2DF0:
            r.s32(v0, 0x433C0000);
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[0] = g.fdiv(f[2], f[0]);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(a0, std::bit_cast<uint32_t>(f[0]));
            PES6_CALL(fnRandomBelow, 0x9C2E0C);
            if (r.s(v0) <= 0) goto contact_2E24;
            r.u64(s8, r(v0));
            goto contact_2E2C;

        contact_2E24:
            r.s32(v0, 0u - r.u32(v0));
            r.u64(s8, r(v0));

        contact_2E2C:
            r.s32(v0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, id)));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x1E19));
            if (r(v1) != r(v0)) goto contact_2E5C;
            r.s32(a0, 4);
            PES6_CALL(fnRandomBelow, 0x9C2E40);
            r.u64(a0, r(s8));
            r.s32(a1, r.u32(v0) + 0x10);
            PES6_CALL(fnMaxSigned, 0x9C2E4C);
            r.u64(a2, r(v0));
            goto commitContact;

        contact_2E5C:
            r.s32(a0, 4);
            PES6_CALL(fnRandomBelow, 0x9C2E5C);
            r.u64(a0, r(s8));
            r.s32(a1, r.u32(v0) + 8);
            PES6_CALL(fnMaxSigned, 0x9C2E68);
            r.u64(a2, r(v0));

        commitContact:
            // Apply the touch, then set the ball state and both repeat-contact timers.
            r.u64(a1, r(s1));
            r.s32(v0, 0x590000);
            r.u64(a0, r(player));
            r.s32(t0, g.read<uint8_t>(r.u32(v0) + 0x22D7));
            r.u64(a3, 0);
            PES6_CALL(0x9BECB0, 0x9C2E84);
            r.s32(v0, ballAddr());
            r.s32(a1, g.read<uint32_t>(r.u32(v0) + 0x50));
            r.u64(a0, r(player));
            PES6_CALL(0x994AC0, 0x9C2E94);
            r.s32(v0, 0x590000);
            r.s32(a2, ballAddr());
            r.s32(t0, g.read<uint8_t>(r.u32(v0) + 0x26DE));
            r.s32(v1, 0x590000);
            r.s32(a1, 4);
            r.s32(a0, 11);
            r.s32(t0, 0u - r.u32(t0));
            r.s32(v0, 0x590000);
            f[0] = std::bit_cast<float>(r.u32(t0));
            r.s32(a3, g.read<uint8_t>(r.u32(v0) + 0x26DD));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            r.s32(v0, 0x590000);
            g.write(r.u32(v1) + 0x26D8, f[0]);
            g.write<uint8_t>(r.u32(a2) + 0x65, r.u32(a3));
            r.s32(v1, g.read<uint8_t>(r.u32(v0) + 0x26DD));
            r.s32(v0, ballAddr());
            g.write<uint8_t>(r.u32(v0) + 0x67, r.u32(v1));
            r.s32(v0, ballAddr());
            g.write<uint8_t>(r.u32(v0) + 0x62, r.u32(a1));
            PES6_CALL(0x27D650, 0x9C2EE4);
            PES6_CALL(0xB79380, 0x9C2EEC);
            if (r(v0) == 0) goto contact_2F0C;
            r.s32(v0, 0xCC0000);
            r.s32(v0, g.read<uint8_t>(r.u32(v0) - 13214));
            if (r(v0) == 0) goto contact_2F24;

        contact_2F0C:
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(v0, 0x590000);
            r.s32(v0, r.u32(v0) + 0x1E67);
            r.s32(a0, 1);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint8_t>(r.u32(v0), r.u32(a0));

        contact_2F24:
            r.s32(v0, 1);
            goto finishContact;

        contact_2F2C:
            g.write(r.u32(v0), f[0]);
            PES6_BACK(0x9C2F2C, 0x9C2CA8);
            goto contact_2CA8;

        contact_2F34:
            r.s32(a0, 4096);
            PES6_CALL(0xBBB7F0, 0x9C2F34);
            r.s32(v0, r.u32(v0) + 0x2000);
            r.u64(a2, r(v0) & 0xFFFF);
            r.s32(v0, ballAddr());
            r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0x58));
            r.u64(a0, r(s1));
            PES6_CALL(fnTurnToward, 0x9C2F4C);
            r.u64(s1, r(v0) & 0xFFFF);
            PES6_BACK(0x9C2F54, 0x9C2CFC);
            goto contact_2CFC;

        contact_2F5C:
            r.u64(s3, 0);
            PES6_BACK(0x9C2F5C, 0x9C2D5C);
            goto contact_2D5C;

        contact_2F64:
            r.s32(v0, ballAddr());
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 0x50));
            taken = r.s(v0) >= 0;
            r.s32(a0, int32_t(r.u32(v0)) >> 11);
            if (taken) goto contact_2F7C;
            r.s32(v0, r.u32(v0) + 0x7FF);
            r.s32(a0, int32_t(r.u32(v0)) >> 11);

        contact_2F7C:
            PES6_CALL(fnRandomBelow, 0x9C2F7C);
            r.s32(a0, g.read<uint32_t>(r.u32(s0) + 0x50));
            taken = r.s(a0) >= 0;
            r.s32(v1, int32_t(r.u32(a0)) >> 11);
            if (taken) goto contact_2F98;
            r.s32(v1, r.u32(a0) + 0x7FF);
            r.s32(v1, int32_t(r.u32(v1)) >> 11);

        contact_2F98:
            r.s32(v1, r.u32(v1) + r.u32(v0));
            r.s32(a0, 3);
            r.s32(v1, r.u32(v1) + 8);
            r.s32(v0, 0x433C0000);
            f[0] = std::bit_cast<float>(r.u32(v1));
            f[1] = std::bit_cast<float>(r.u32(v0));
            f[2] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            f[0] = g.read<float>(r.u32(s0) + 0x30);
            f[0] = g.fdiv(f[0], f[1]);
            f[20] = ps2::sub(f[2], f[0]);
            PES6_CALL(fnRandomBelow, 0x9C2FC8);
            r.s32(v0, r.u32(v0) + 3);
            divide(c, int32_t(r.u32(s3)), int32_t(r.u32(v0)));
            r.u64(a0, c->lo);
            r.s32(v0, 0xAE4C0000);
            r.u64(v0, r(v0) | 0x415D);
            multiply(c, 0, v0, a0);
            r.s32(v1, r.u32(a0) >> 31);
            r.u64(v0, c->hi);
            r.s32(v0, r.u32(v0) + r.u32(a0));
            r.s32(v0, int32_t(r.u32(v0)) >> 7);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            f[0] = ps2::add(f[20], f[0]);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(s8, std::bit_cast<uint32_t>(f[0]));
            PES6_BACK(0x9C3018, 0x9C2E2C);
            goto contact_2E2C;

        contact_3020:
            r.s32(a0, g.read<uint16_t>(r.u32(v0) + 0x58));
            r.u64(a1, r(s1));
            PES6_CALL(fnCoarseHeadingDistance, 0x9C3024);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(at, r.s(v0) < 49);
            if (r(at) == 0)
            {
                PES6_BACK(0x9C3034, 0x9C20FC);
                goto contact_20FC;
            }
            r.s32(v0, ballAddr());
            r.s32(a0, g.read<uint16_t>(r.u32(v0) + 0x58));
            r.u64(a1, r(s3));
            PES6_CALL(fnCoarseHeadingDistance, 0x9C3044);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(at, r.s(v0) < 57);
            if (r(at) == 0)
            {
                PES6_BACK(0x9C3054, 0x9C20FC);
                goto contact_20FC;
            }
            r.s32(a0, ballAddr());
            r.s32(v0, g.read<uint32_t>(r.u32(a0) + 0x50));
            r.u64(at, r.s(v0) < 4096);
            if (r(at) == 0) goto contact_30B8;
            r.s32(v0, 0x590000);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, id)));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x1E19));
            if (r(v1) != r(v0)) goto contact_30B8;
            f[1] = g.read<float>(r.u32(a0) + 0x30);
            r.s32(v0, 0x44BC0000);
            f[0] = std::bit_cast<float>(r.u32(v0));
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            if ((c->fcr31 & 0x800000)) goto contact_30B8;
            r.s32(a0, 4096);
            PES6_CALL(0xBBB7F0, 0x9C30A0);
            r.u64(v1, r(s3) & 0xFFFF);
            r.s32(v0, r.u32(v1) + r.u32(v0));
            r.u64(s1, r(v0) & 0xFFFF);
            PES6_BACK(0x9C30B0, 0x9C2278);
            goto contact_2278;

        contact_30B8:
            r.s32(v0, g.read<uint16_t>(r.u32(a0) + 0x58));
            r.u64(a1, r(s3));
            r.s32(v0, r.u32(v0) + 0x7FFF);
            r.s32(v0, r.u32(v0) + 1);
            r.u64(a0, r(v0) & 0xFFFF);
            PES6_CALL(fnCoarseHeadingDistance, 0x9C30C8);
            r.u64(s1, r(v0) & 0xFFFF);
            r.u64(at, r.s(s1) < 53);
            if (r(at) != 0) goto contact_30E4;
            r.u64(s1, 52);

        contact_30E4:
            r.s32(a0, 6);
            PES6_CALL(fnRandomBelow, 0x9C30E4);
            r.s32(v1, r.u32(v0) + 0xF);
            r.u64(v0, r(s1) & 0xFFFF);
            multiply(c, v1, v0, v1);
            r.s32(v0, 0x66660000);
            r.u64(v0, r(v0) | 0x6667);
            multiply(c, 0, v0, v1);
            r.s32(a2, r.u32(v1) >> 31);
            r.u64(a1, c->hi);
            r.s32(a0, ballAddr());
            r.s32(v0, 0x10000);
            r.u64(v1, r(s3) & 0xFFFF);
            r.u64(v0, r(v0) | 0x8000);
            r.u64(at, 0 | 0x8001);
            r.s32(a1, int32_t(r.u32(a1)) >> 2);
            r.s32(a1, r.u32(a1) + r.u32(a2));
            r.s32(a0, g.read<uint16_t>(r.u32(a0) + 0x58));
            r.s32(v1, r.u32(v1) - r.u32(a0));
            r.s32(v0, r.u32(v1) + r.u32(v0));
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(at, r.s(v0) < r.s(at));
            taken = r(at) != 0;
            r.u64(a1, r(a1) & 0xFFFF);
            if (taken) goto contact_3154;
            r.s32(v0, r.u32(a0) + 0x1000);
            r.u64(s3, r(v0) & 0xFFFF);
            goto contact_315C;

        contact_3154:
            r.s32(v0, r.u32(a0) - 0x1000);
            r.u64(s3, r(v0) & 0xFFFF);

        contact_315C:
            r.s32(v1, r.u32(a0) + 0x7FFF);
            r.u64(v0, r(a1) & 0xFFFF);
            r.s32(v1, r.u32(v1) + 1);
            r.s32(v0, r.u32(v0) << 8);
            r.u64(a1, r(v1) & 0xFFFF);
            r.u64(a2, r(v0) & 0xFFFF);
            r.u64(a0, r(s3));
            PES6_CALL(fnTurnToward, 0x9C3174);
            r.u64(s1, r(v0) & 0xFFFF);
            PES6_BACK(0x9C317C, 0x9C2278);
            goto contact_2278;

        contact_3184:
            r.u64(a0, r(s1));
            r.u64(a1, r(s3));
            PES6_CALL(fnHeadingDistance, 0x9C3188);
            r.u64(s5, r(v0) & 0xFFFF);
            r.u64(a0, r(s1));
            r.s32(v0, r.u32(s5) >> 1);
            r.u64(a1, r(s3));
            r.u64(a2, r(v0) & 0xFFFF);
            PES6_CALL(fnTurnToward, 0x9C31A0);
            r.u64(s7, r(v0) & 0xFFFF);
            r.s32(a0, 0x590000);
            r.s32(v0, ballAddr());
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a1, 20);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(s4, g.read<uint32_t>(r.u32(v0) + 0x50));
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x83));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x9C31FC);
            r.s32(v0, r.u32(v0) << 5);
            r.s32(v0, r.u32(v0) + 0x4800);
            r.u64(at, r.s(v0) < r.s(s4));
            if (r(at) == 0) goto contact_32CC;
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, actionClass)));
            r.s32(v0, 137);
            if (r(v1) != r(v0)) goto contact_32CC;
            r.u64(s4, 24576);

        contact_322C:
            r.u64(v0, r(s5) & 0xFFFF);
            r.u64(at, r.s(v0) < 22529);
            if (r(at) != 0) goto contact_3264;
            r.s32(a0, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            r.u64(a1, r(s7));
            PES6_CALL(fnCoarseHeadingDistance, 0x9C3240);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(at, r.s(v0) < 65);
            if (r(at) != 0) goto contact_3264;
            r.s32(v0, ballAddr());
            r.s32(a0, g.read<uint16_t>(r.u32(v0) + 0x58));
            goto contact_327C;

        contact_3264:
            r.u64(a0, r(s1));
            r.u64(a2, r(s4));
            r.u64(a1, r(s3));
            PES6_CALL(fnTurnToward, 0x9C326C);
            r.u64(s1, r(v0) & 0xFFFF);
            PES6_BACK(0x9C3274, 0x9C2278);
            goto contact_2278;

        contact_327C:
            r.u64(v1, r(s3) & 0xFFFF);
            r.s32(v0, 0x10000);
            r.s32(v1, r.u32(v1) - r.u32(a0));
            r.u64(v0, r(v0) | 0x8000);
            r.s32(v0, r.u32(v1) + r.u32(v0));
            r.u64(at, 0 | 0x8001);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(at, r.s(v0) < r.s(at));
            if (r(at) != 0) goto contact_32B0;
            r.s32(v0, r.u32(a0) + 0x1000);
            r.u64(a0, r(v0) & 0xFFFF);
            goto contact_32B8;

        contact_32B0:
            r.s32(v0, r.u32(a0) - 0x1000);
            r.u64(a0, r(v0) & 0xFFFF);

        contact_32B8:
            r.u64(a2, r(s4));
            r.u64(a1, r(s3));
            PES6_CALL(fnTurnToward, 0x9C32BC);
            r.u64(s1, r(v0) & 0xFFFF);
            PES6_BACK(0x9C32C4, 0x9C2278);
            goto contact_2278;

        contact_32CC:
            r.u64(s4, 19456);
            PES6_BACK(0x9C32CC, 0x9C322C);
            goto contact_322C;

        contact_32D4:
            r.u64(a0, r(s1));
            r.u64(a1, r(s3));
            PES6_CALL(fnCoarseHeadingDistance, 0x9C32D8);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(at, r.s(v0) < 112);
            if (r(at) == 0)
            {
                PES6_BACK(0x9C32E8, 0x9C2128);
                goto contact_2128;
            }
            r.s32(v0, ballAddr());
            r.s32(a0, g.read<uint16_t>(r.u32(v0) + 0x58));
            r.u64(a1, r(s3));
            PES6_CALL(fnCoarseHeadingDistance, 0x9C32F8);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(at, r.s(v0) < 57);
            if (r(at) == 0) goto contact_33D8;
            r.u64(s4, 6144);

        contact_3314:
            r.u64(a0, r(s1));
            r.u64(a1, r(s3));
            PES6_CALL(fnHeadingDistance, 0x9C3318);
            r.u64(s5, r(v0) & 0xFFFF);
            r.u64(a0, r(s1));
            r.s32(v0, r.u32(s5) >> 1);
            r.u64(a1, r(s3));
            r.u64(a2, r(v0) & 0xFFFF);
            PES6_CALL(fnTurnToward, 0x9C3330);
            r.u64(a1, r(v0) & 0xFFFF);
            r.u64(v0, r(s5) & 0xFFFF);
            r.u64(at, r.s(v0) < 20481);
            if (r(at) != 0) goto contact_3370;
            r.s32(a0, g.read<uint16_t>(playerAddr() + offsetof(Player, heading)));
            PES6_CALL(fnCoarseHeadingDistance, 0x9C334C);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(at, r.s(v0) < 65);
            if (r(at) != 0) goto contact_3370;
            r.s32(v0, ballAddr());
            r.s32(a0, g.read<uint16_t>(r.u32(v0) + 0x58));
            goto contact_3388;

        contact_3370:
            r.u64(a0, r(s1));
            r.u64(a2, r(s4));
            r.u64(a1, r(s3));
            PES6_CALL(fnTurnToward, 0x9C3378);
            r.u64(s1, r(v0) & 0xFFFF);
            PES6_BACK(0x9C3380, 0x9C2278);
            goto contact_2278;

        contact_3388:
            r.u64(v1, r(s3) & 0xFFFF);
            r.s32(v0, 0x10000);
            r.s32(v1, r.u32(v1) - r.u32(a0));
            r.u64(v0, r(v0) | 0x8000);
            r.s32(v0, r.u32(v1) + r.u32(v0));
            r.u64(at, 0 | 0x8001);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(at, r.s(v0) < r.s(at));
            if (r(at) != 0) goto contact_33BC;
            r.s32(v0, r.u32(a0) + 0x1000);
            r.u64(a0, r(v0) & 0xFFFF);
            goto contact_33C4;

        contact_33BC:
            r.s32(v0, r.u32(a0) - 0x1000);
            r.u64(a0, r(v0) & 0xFFFF);

        contact_33C4:
            r.u64(a2, r(s4));
            r.u64(a1, r(s3));
            PES6_CALL(fnTurnToward, 0x9C33C8);
            r.u64(s1, r(v0) & 0xFFFF);
            PES6_BACK(0x9C33D0, 0x9C2278);
            goto contact_2278;

        contact_33D8:
            r.s32(v0, ballAddr());
            r.s32(a0, 0x590000);
            r.s32(a2, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, slot)));
            r.s32(a1, 20);
            r.s32(s4, g.read<uint32_t>(r.u32(v0) + 0x50));
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x83));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x9C3428);
            r.s32(v0, r.u32(v0) << 5);
            r.s32(v0, r.u32(v0) + 0x4800);
            r.u64(at, r.s(v0) < r.s(s4));
            if (r(at) == 0) goto contact_345C;
            r.s32(v1, g.read<uint8_t>(playerAddr() + offsetof(Player, actionClass)));
            r.s32(v0, 137);
            if (r(v1) != r(v0)) goto contact_345C;
            r.u64(s4, 24576);
            PES6_BACK(0x9C3454, 0x9C3314);
            goto contact_3314;

        contact_345C:
            r.u64(s4, 19456);
            PES6_BACK(0x9C345C, 0x9C3314);
            goto contact_3314;

        contact_3464:
            // For nearly aligned headings add the projected travel to the impulse.
            r.u64(a0, r(s1));
            r.u64(a1, r(s3));
            PES6_CALL(fnCoarseHeadingDistance, 0x9C3468);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(at, r.s(v0) < 33);
            if (r(at) == 0)
            {
                PES6_BACK(0x9C3478, 0x9C2338);
                goto compareDeflection;
            }
            r.s32(v0, ballAddr());
            f[1] = g.read<float>(r.u32(v0) + 0xB7C);
            f[0] = g.read<float>(r.u32(v0) + 0x18);
            f[3] = g.read<float>(r.u32(v0) + 0x47C);
            f[2] = g.read<float>(r.u32(v0) + 0x10);
            f[0] = ps2::sub(f[1], f[0]);
            f[2] = ps2::sub(f[3], f[2]);
            FPU_SET_ACC(c, ps2::mul(f[0], f[0]));
            f[12] = ps2::add(c->f_acc, ps2::mul(f[2], f[2]));
            PES6_CALL(fnSquareRoot, 0x9C34A0);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(v0, std::bit_cast<uint32_t>(f[0]));
            r.s32(v0, r.u32(v0) << 5);
            r.s32(s0, r.u32(s0) + r.u32(v0));
            PES6_BACK(0x9C34B8, 0x9C2338);
            goto compareDeflection;

        contact_34C0:
            r.s32(v0, 0x590000);
            g.write<uint32_t>(r.u32(v0) + 0x26D8, 0u);
            PES6_BACK(0x9C34C4, 0x9C266C);
            goto contact_266C;

        contact_34CC:
            r.s32(v0, 0x590000);
            f[1] = g.read<float>(r.u32(a0) + 0x30);
            f[0] = g.read<float>(r.u32(v0) + 0x1BEC);
            f[0] = g.fdiv(f[1], f[0]);
            f[0] = ps2::add(f[2], f[0]);
            g.write(r.u32(v1), f[0]);
            PES6_BACK(0x9C34E4, 0x9C282C);
            goto contact_282C;

        contact_34EC:
            g.write(r.u32(v0), f[0]);
            PES6_BACK(0x9C34EC, 0x9C2848);
            goto placeBall;

        contact_34F4:
            r.s32(a0, 11);
            PES6_CALL(0x27D650, 0x9C34F4);
            r.s32(a0, g.read<uint8_t>(playerAddr() + offsetof(Player, team)));
            PES6_BACK(0x9C34FC, 0x9C2868);
            goto contact_2868;

        finishContact:
            return frame.restoreAndReturn(0x9C355C);
        }

        // CPU distribution. Cache ten outfield opponents, score the eleven
        // players on the taker's team, then filter marginal options by angle.
        // The taker's +128 and +158 arrays hold u16 bearings and u32 squared
        // distances by ID. +202 is the candidate's score and +20C a mode byte.
        Result scoreRestartReceivers(Guest &g)
        {
            const Frame frame{g, 0x1A0, 0xA0, 9, 1};
            if (!frame.enter()) return Result::Declined;
            auto *c = g.ctx();
            auto &f = c->f;
            Regs r{c};
            bool taken;
            constexpr int taker = s4;
            auto takerAddr = [&] { return r.u32(taker); };
            r.s32(v0, 0xCB56AB);
            r.u64(taker, r(a0));
            // Remember the taker by side and keep the reference direction at sp+130.
            g.write<uint32_t>(g.sp() + 0x110, 0u);
            r.s32(v1, g.read<uint8_t>(r.u32(a0) + offsetof(Player, side)));
            r.s32(a1, g.read<uint8_t>(r.u32(a0)));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint8_t>(r.u32(v0), r.u32(a1));
            PES6_CALL(0x967760, 0x944A9C);
            g.write<uint16_t>(g.sp() + 0x130, r.u32(v0));
            r.u64(a0, r(taker));
            PES6_CALL(0x98F750, 0x944AA8);
            if (r(v0) != 0) goto findOpponents;
            r.s32(a2, g.read<uint8_t>(takerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(takerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 30);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x74));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x944B00);
            r.s32(v0, r.u32(v0) << 1);
            r.u64(a0, r(v0) << 48);
            r.u64(a0, r.s(a0) >> 48);
            PES6_CALL(fnChance, 0x944B10);
            r.u64(v0, r(v0) & 0xFF);
            if (r(v0) != 0) goto restart_4B40;
            r.s32(v0, 0x590000);
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x1BBC));
            r.u64(at, r.s(v0) < 3);
            if (r(at) == 0) goto restart_4B40;
            r.s32(v0, 2);
            g.write<uint32_t>(g.sp() + 0x110, r.u32(v0));

        restart_4B40:
            r.u64(a0, r(taker));
            PES6_CALL(0x98F4A0, 0x944B40);
            if (r(v0) == 0) goto findOpponents;
            f[0] = g.read<float>(takerAddr() + offsetof(Player, posX));
            f[1] = FPU_ABS_S(f[0]);
            r.s32(v0, 0x46100000);
            r.u64(v0, r(v0) | 0x6400);
            f[0] = std::bit_cast<float>(r.u32(v0));
            r.compare(FPU_C_OLT_S(f[1], f[0]));
            if (!(c->fcr31 & 0x800000)) goto findOpponents;
            r.s32(a2, g.read<uint8_t>(takerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(takerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 30);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x74));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x944BBC);
            r.u64(a0, r(v0) << 48);
            r.u64(a0, r.s(a0) >> 48);
            PES6_CALL(fnChance, 0x944BC8);
            r.u64(v0, r(v0) & 0xFF);
            if (r(v0) != 0) goto findOpponents;
            r.s32(v0, 2);
            g.write<uint32_t>(g.sp() + 0x110, r.u32(v0));

        findOpponents:
            // Start at the opposing keeper's next record.
            r.s32(a0, g.read<uint8_t>(takerAddr() + offsetof(Player, id)));
            PES6_CALL(fnOpponentKeeper, 0x944BE4);
            r.u64(v1, r(v0) & 0xFF);
            r.s32(v0, 255);
            r.s32(v1, r.u32(v1) + 1);
            if (r(v1) == r(v0))
            {
                r.s32(a0, 1);
                goto restart_4C10;
            }
            r.s32(a0, g.read<uint8_t>(takerAddr() + offsetof(Player, id)));
            PES6_CALL(fnOpponentKeeper, 0x944C00);
            r.u64(v0, r(v0) & 0xFF);
            r.s32(a0, r.u32(v0) + 1);

        restart_4C10:
            r.s32(v1, r.u32(a0) << 3);
            r.s32(v0, 0x590000);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v0, r.u32(v0) - 0x1A50);
            r.s32(v1, r.u32(v1) << 6);
            r.u64(s2, 0);
            r.s32(s3, r.u32(v0) + r.u32(v1));
            r.s32(s1, r.u32(spr) + 0x170);
            r.s32(s0, r.u32(spr) + 0x150);

        scanOpponents:
            // Cache range and bearing only for active opponents.
            r.u64(a0, r(s3));
            PES6_CALL(fnOnPitch, 0x944C34);
            if (r(v0) != 0)
            {
                r.s32(v0, g.read<uint8_t>(r.u32(s3) + offsetof(Player, id)));
                goto cacheOpponent;
            }

        nextOpponent:
            r.s32(s2, r.u32(s2) + 1);
            r.u64(v0, r.s(s2) < 10);
            r.s32(s1, r.u32(s1) + 4);
            r.s32(s0, r.u32(s0) + 2);
            taken = r(v0) != 0;
            r.s32(s3, r.u32(s3) + 0x240);
            if (taken)
            {
                PES6_BACK(0x944C58, 0x944C34);
                goto scanOpponents;
            }
            r.s32(a0, g.read<uint8_t>(takerAddr() + offsetof(Player, id)));
            PES6_CALL(fnOwnKeeper, 0x944C60);
            r.u64(v1, r(v0) & 0xFF);
            r.s32(v0, 255);
            if (r(v1) == r(v0))
            {
                r.s32(a0, 1);
                goto findReceivers;
            }
            r.s32(a0, g.read<uint8_t>(takerAddr() + offsetof(Player, id)));
            PES6_CALL(fnOwnKeeper, 0x944C78);
            r.u64(v1, r(v0) & 0xFF);
            r.s32(v0, 23);
            divide(c, int32_t(r.u32(v1)), int32_t(r.u32(v0)));
            r.u64(a0, c->hi);

        findReceivers:
            // Convert the taker's goal direction to a signed pitch multiplier.
            r.s32(v1, r.u32(a0) << 3);
            r.s32(v0, 0x590000);
            r.s32(a0, r.u32(v1) + r.u32(a0));
            r.s32(v0, r.u32(v0) - 0x1A50);
            r.s32(v1, g.read<int16_t>(takerAddr() + offsetof(Player, goalDirection)));
            r.s32(a0, r.u32(a0) << 6);
            r.s32(s3, r.u32(v0) + r.u32(a0));
            g.write<uint32_t>(g.sp() + 0x120, 0u);
            r.s32(v0, 0xCB0000);
            r.s32(v0, g.read<uint32_t>(r.u32(v0) - 26508));
            f[0] = std::bit_cast<float>(r.u32(v1));
            f[20] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            g.write<uint32_t>(g.sp() + 0x100, r.u32(v0));

        scoreReceiver:
            // Ignore inactive records and keep the taker out of his own passing options.
            r.u64(a0, r(s3));
            PES6_CALL(fnOnPitch, 0x944CC8);
            if (r(v0) == 0) goto inactiveReceiver;
            if (r(taker) == r(s3))
            {
                r.s32(v0, 1);
                goto excludeTaker;
            }
            r.s32(v1, g.read<uint8_t>(r.u32(s3) + offsetof(Player, actionClass)));
            r.s32(v0, 130);
            if (r(v1) != r(v0))
            {
                r.u64(a0, r(s3));
                goto restart_4F44;
            }

        restart_4CF0:
            r.s32(v1, g.read<uint8_t>(takerAddr() + offsetof(Player, side)));
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 31080));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0)));
            if (r(v0) != 0) goto checkLine;
            r.s32(v0, 0xCB0000);
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x5397));
            if (r(v0) == 0) goto checkWidth;

        checkLine:
            // Compare the receiver with the opposing line in attacking coordinates.
            r.s32(v1, g.read<uint8_t>(r.u32(s3) + offsetof(Player, side)));
            r.s32(v0, 0x590000);
            f[0] = g.read<float>(r.u32(s3) + offsetof(Player, posX));
            r.s32(v0, r.u32(v0) + 0x1E00);
            r.u64(v1, r(v1) ^ 1);
            r.s32(v1, r.u32(v1) << 2);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            f[1] = g.read<float>(r.u32(v0) + 0x90);
            f[0] = ps2::mul(f[0], f[20]);
            f[1] = ps2::mul(f[1], f[20]);
            r.compare(FPU_C_OLE_S(f[0], f[1]));
            if ((c->fcr31 & 0x800000)) goto checkWidth;
            r.s32(v0, 1);
            g.write<uint8_t>(r.u32(s3) + restartWeight, r.u32(v0));
            goto nextReceiver;

        checkWidth:
            f[0] = g.read<float>(r.u32(s3) + offsetof(Player, posZ));
            f[1] = FPU_ABS_S(f[0]);
            r.s32(v0, 0x46080000);
            r.u64(v0, r(v0) | 0x6400);
            f[0] = std::bit_cast<float>(r.u32(v0));
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            if ((c->fcr31 & 0x800000))
            {
                r.s32(v0, g.read<uint8_t>(r.u32(s3) + offsetof(Player, id)));
                goto receiverRange;
            }
            r.s32(v0, 1);
            g.write<uint8_t>(r.u32(s3) + restartWeight, r.u32(v0));

        nextReceiver:
            r.s32(v0, g.read<uint32_t>(g.sp() + 0x120));

        advanceReceiver:
            r.s32(v0, r.u32(v0) + 1);
            g.write<uint32_t>(g.sp() + 0x120, r.u32(v0));
            r.u64(v0, r.s(v0) < 11);
            taken = r(v0) != 0;
            r.s32(s3, r.u32(s3) + 0x240);
            if (taken)
            {
                PES6_BACK(0x944D94, 0x944CC8);
                goto scoreReceiver;
            }
            r.s32(a0, g.read<uint8_t>(takerAddr() + offsetof(Player, id)));
            PES6_CALL(fnOwnKeeper, 0x944D9C);
            r.u64(v1, r(v0) & 0xFF);
            r.s32(v0, 255);
            if (r(v1) == r(v0))
            {
                r.s32(a0, 1);
                goto beginFilter;
            }
            r.s32(a0, g.read<uint8_t>(takerAddr() + offsetof(Player, id)));
            PES6_CALL(fnOwnKeeper, 0x944DB4);
            r.u64(v1, r(v0) & 0xFF);
            r.s32(v0, 23);
            divide(c, int32_t(r.u32(v1)), int32_t(r.u32(v0)));
            r.u64(a0, c->hi);

        beginFilter:
            r.s32(v1, r.u32(a0) << 3);
            r.s32(v0, 0x590000);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v0, r.u32(v0) - 0x1A50);
            r.s32(v1, r.u32(v1) << 6);
            r.u64(s1, 0);
            r.s32(s2, r.u32(v0) + r.u32(v1));

        filterReceiver:
            // Recheck score-one options against both reference bearings.
            r.u64(a0, r(s2));
            PES6_CALL(fnOnPitch, 0x944DE8);
            if (r(v0) == 0) goto nextFilteredReceiver;
            if (r(taker) == r(s2)) goto nextFilteredReceiver;
            r.s32(a0, g.read<uint8_t>(r.u32(s2) + restartWeight));
            r.s32(v1, 1);
            if (r(a0) != r(v1)) goto nextFilteredReceiver;
            r.s32(v0, g.read<uint8_t>(r.u32(s2) + offsetof(Player, id)));
            r.u64(a0, r(taker));
            r.s32(a2, r.u32(spr) + 0x19F);
            r.s32(v0, r.u32(v0) << 1);
            r.s32(v0, r.u32(taker) + r.u32(v0));
            r.s32(s0, g.read<uint16_t>(r.u32(v0) + playerBearings));
            r.u64(a1, r(s0));
            PES6_CALL(0x9513C0, 0x944E28);
            r.s32(a0, g.read<uint16_t>(g.sp() + 0x130));
            r.u64(s3, r(v0) & 0xFFFF);
            r.u64(a1, r(s0));
            PES6_CALL(fnHeadingDistance, 0x944E38);
            r.u64(v1, r(v0) & 0xFFFF);
            r.u64(v1, r.s(v1) < 12288);
            if (r(v1) != 0) goto nextFilteredReceiver;
            r.u64(a0, r(s3));
            r.u64(a1, r(s0));
            PES6_CALL(fnHeadingDistance, 0x944E54);
            r.u64(v1, r(v0) & 0xFFFF);
            r.u64(at, r.s(v1) < 12289);
            if (r(at) != 0) goto nextFilteredReceiver;
            g.write<uint8_t>(r.u32(s2) + restartWeight, 0u);

        nextFilteredReceiver:
            r.s32(s1, r.u32(s1) + 1);
            r.u64(v1, r.s(s1) < 11);
            taken = r(v1) != 0;
            r.s32(s2, r.u32(s2) + 0x240);
            if (taken)
            {
                PES6_BACK(0x944E78, 0x944DE8);
                goto filterReceiver;
            }
            goto finishRestart;

        cacheOpponent:
            // Convert the unsigned squared distance before taking its square root.
            r.s32(v0, r.u32(v0) << 2);
            r.s32(v0, r.u32(taker) + r.u32(v0));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + playerDistances));
            if (r.s(v0) < 0)
            {
                r.s32(v1, r.u32(v0) >> 1);
                goto restart_4EA8;
            }
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[12] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            goto restart_4EC0;

        restart_4EA8:
            r.u64(v0, r(v0) & 1);
            r.u64(v1, r(v1) | r(v0));
            f[0] = std::bit_cast<float>(r.u32(v1));
            f[12] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            f[12] = ps2::add(f[12], f[12]);

        restart_4EC0:
            PES6_CALL(fnSquareRoot, 0x944EC0);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(v0, 0x41200000);
            r.s32(v1, std::bit_cast<uint32_t>(f[0]));
            f[1] = g.read<float>(takerAddr() + offsetof(Player, posX));
            f[5] = std::bit_cast<float>(0u);
            g.write<uint32_t>(r.u32(s1), r.u32(v1));
            f[7] = g.read<float>(takerAddr() + offsetof(Player, velX));
            f[3] = g.read<float>(takerAddr() + offsetof(Player, posZ));
            f[4] = g.read<float>(takerAddr() + 0xF8);
            f[0] = g.read<float>(r.u32(s3) + offsetof(Player, posX));
            FPU_SET_ACC(c, ps2::add(f[5], f[1]));
            f[6] = std::bit_cast<float>(r.u32(v0));
            f[2] = g.read<float>(r.u32(s3) + offsetof(Player, velX));
            f[12] = ps2::add(c->f_acc, ps2::mul(f[6], f[7]));
            FPU_SET_ACC(c, ps2::add(f[5], f[3]));
            f[13] = ps2::add(c->f_acc, ps2::mul(f[6], f[4]));
            FPU_SET_ACC(c, ps2::add(f[5], f[0]));
            f[0] = g.read<float>(r.u32(s3) + offsetof(Player, posZ));
            f[14] = ps2::add(c->f_acc, ps2::mul(f[6], f[2]));
            f[1] = g.read<float>(r.u32(s3) + 0xF8);
            FPU_SET_ACC(c, ps2::add(f[5], f[0]));
            f[15] = ps2::add(c->f_acc, ps2::mul(f[6], f[1]));
            PES6_CALL(fnBearing, 0x944F1C);
            g.write<uint16_t>(r.u32(s0), r.u32(v0));
            PES6_BACK(0x944F24, 0x944C48);
            goto nextOpponent;

        inactiveReceiver:
            r.s32(v0, 1);
            g.write<uint8_t>(r.u32(s3) + restartWeight, r.u32(v0));
            PES6_BACK(0x944F34, 0x944D84);
            goto nextReceiver;

        excludeTaker:
            g.write<uint8_t>(r.u32(s3) + restartWeight, r.u32(v0));
            PES6_BACK(0x944F3C, 0x944D84);
            goto nextReceiver;

        restart_4F44:
            PES6_CALL(0xA1B4A0, 0x944F44);
            r.u64(v0, r(v0) & 0xFF);
            if (r(v0) == 0)
            {
                PES6_BACK(0x944F50, 0x944CF0);
                goto restart_4CF0;
            }
            r.s32(v0, 1);
            g.write<uint8_t>(r.u32(s3) + restartWeight, r.u32(v0));
            PES6_BACK(0x944F5C, 0x944D84);
            goto nextReceiver;

        receiverRange:
            // Fetch this teammate's bearing and distance from the taker's arrays.
            r.s32(v1, r.u32(v0) << 1);
            r.s32(v0, r.u32(v0) << 2);
            r.s32(a0, r.u32(taker) + r.u32(v1));
            r.s32(v1, r.u32(taker) + r.u32(v0));
            r.s32(v0, g.read<uint16_t>(r.u32(a0) + playerBearings));
            g.write<uint16_t>(g.sp() + 0x140, r.u32(v0));
            r.s32(v0, g.read<uint32_t>(r.u32(v1) + playerDistances));
            if (r.s(v0) < 0)
            {
                r.s32(v1, r.u32(v0) >> 1);
                goto restart_4F94;
            }
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[12] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            goto restart_4FAC;

        restart_4F94:
            r.u64(v0, r(v0) & 1);
            r.u64(v1, r(v1) | r(v0));
            f[0] = std::bit_cast<float>(r.u32(v1));
            f[12] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            f[12] = ps2::add(f[12], f[12]);

        restart_4FAC:
            PES6_CALL(fnSquareRoot, 0x944FAC);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(v1, 0xCB0000);
            r.s32(s0, g.read<uint32_t>(g.sp() + 0x100));
            r.s32(a0, 1);
            r.s32(v1, r.u32(v1) - 0x67A8);
            r.s32(s5, std::bit_cast<uint32_t>(f[0]));

        rangeBand:
            // Interpolate between adjacent distance thresholds.
            r.s32(v0, g.read<uint32_t>(r.u32(v1)));
            r.u64(at, r.s(s5) < r.s(v0));
            if (r(at) == 0)
            {
                r.s32(a0, r.u32(a0) + 1);
                goto restart_5044;
            }
            r.s32(v0, 0xCB0000);
            r.s32(v1, r.u32(a0) << 3);
            r.s32(v0, r.u32(v0) - 0x67B0);
            r.s32(a1, r.u32(v0) + r.u32(v1));
            r.s32(v1, g.read<uint32_t>(r.u32(a1) - 8));
            f[2] = g.read<float>(r.u32(a1) - 4);
            r.s32(v0, g.read<uint32_t>(r.u32(a1)));
            f[1] = g.read<float>(r.u32(a1) + 4);
            r.s32(a0, r.u32(s5) - r.u32(v1));
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a0) << 2);
            r.s32(a0, r.u32(v1) + r.u32(a0));
            r.s32(v1, r.u32(a0) << 2);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v1, r.u32(v1) << 2);
            divide(c, int32_t(r.u32(v1)), int32_t(r.u32(v0)));
            f[12] = ps2::fromInt(std::bit_cast<int32_t>(f[2]));
            f[13] = ps2::fromInt(std::bit_cast<int32_t>(f[1]));
            r.u64(v0, c->lo);
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[14] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            PES6_CALL(fnLerpPercent, 0x94502C);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(s0, std::bit_cast<uint32_t>(f[0]));
            goto restart_5050;

        restart_5044:
            r.u64(v0, r.s(a0) < 5);
            taken = r(v0) != 0;
            r.s32(v1, r.u32(v1) + 8);
            if (taken)
            {
                PES6_BACK(0x945048, 0x944FCC);
                goto rangeBand;
            }

        restart_5050:
            r.s32(a2, g.read<uint8_t>(takerAddr() + offsetof(Player, team)));
            r.s32(a0, 0x590000);
            r.s32(v1, g.read<uint8_t>(takerAddr() + offsetof(Player, slot)));
            r.s32(a0, r.u32(a0) + 0x2980);
            r.s32(a1, 30);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x74));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(fnRescaleAbility, 0x945098);
            r.s32(a0, 99);
            r.s32(v1, 0x66660000);
            r.s32(a0, r.u32(a0) - r.u32(v0));
            r.u64(v0, r(v1) | 0x6667);
            multiply(c, 0, v0, a0);
            r.s32(v1, r.u32(a0) >> 31);
            r.u64(v0, c->hi);
            r.s32(v0, int32_t(r.u32(v0)) >> 1);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.u64(at, r.s(v0) < 10);
            if (r(at) == 0) goto restart_50D8;
            r.s32(v0, 10);

        restart_50D8:
            multiply(c, v1, s0, v0);
            r.s32(v0, 0x66660000);
            r.u64(v0, r(v0) | 0x6667);
            multiply(c, 0, v0, v1);
            r.s32(v1, r.u32(v1) >> 31);
            r.u64(v0, c->hi);
            r.s32(a0, g.read<uint16_t>(g.sp() + 0x140));
            r.s32(a1, g.read<uint16_t>(takerAddr() + 0x2A));
            r.s32(v0, int32_t(r.u32(v0)) >> 2);
            r.s32(s2, r.u32(v0) + r.u32(v1));
            PES6_CALL(fnHeadingDistance, 0x945100);
            r.u64(s1, r(v0) & 0xFFFF);
            r.u64(a0, r(taker));
            PES6_CALL(0x98F6C0, 0x94510C);
            if (r(v0) != 0) goto restart_5148;
            r.u64(s0, r(s1) & 0xFFFF);
            r.u64(at, r.s(s0) < 17409);
            if (r(at) == 0) goto restart_5148;
            r.u64(a0, r(taker));
            PES6_CALL(0x98F7E0, 0x94512C);
            if (r(v0) == 0) goto restart_5150;
            r.u64(at, r.s(s0) < 10241);
            if (r(at) != 0) goto restart_5150;

        restart_5148:
            r.u64(s0, 1);
            goto restart_5154;

        restart_5150:
            r.u64(s0, 0);

        restart_5154:
            r.u64(a0, r(taker));
            PES6_CALL(fnDeepInOwnHalf, 0x945154);
            if (r(v0) == 0) goto restart_5168;
            r.u64(s0, 2);

        restart_5168:
            r.u64(v0, r(s1) & 0xFFFF);
            r.u64(at, r.s(v0) < 20481);
            if (r(at) != 0) goto restart_5194;
            taken = r.s(s5) >= 0;
            r.s32(v0, int32_t(r.u32(s5)) >> 12);
            if (taken) goto restart_5188;
            r.s32(v0, r.u32(s5) + 0xFFF);
            r.s32(v0, int32_t(r.u32(v0)) >> 12);

        restart_5188:
            r.u64(v0, r(v0) & 0xFFFF);
            r.s32(v0, r.u32(s0) + r.u32(v0));
            r.u64(s0, r(v0) & 0xFFFF);

        restart_5194:
            r.u64(at, r.s(s5) < 4096);
            if (r(at) == 0) goto restart_525C;
            r.s32(v0, 4096);
            r.s32(v1, r.u32(v0) - r.u32(s5));
            taken = r.s(v1) >= 0;
            r.s32(v0, int32_t(r.u32(v1)) >> 10);
            if (taken) goto restart_51B8;
            r.s32(v0, r.u32(v1) + 0x3FF);
            r.s32(v0, int32_t(r.u32(v0)) >> 10);

        restart_51B8:
            r.u64(v0, r(v0) & 0xFFFF);
            r.s32(v0, r.u32(s0) + r.u32(v0));
            r.u64(s0, r(v0) & 0xFFFF);
            goto restart_525C;

        restart_51C8:
            r.s32(v0, 0x1F0000);
            r.u64(v0, r(v0) | 0x4000);
            r.u64(v0, r.s(v1) < r.s(v0));
            if (r(v0) != 0) goto restart_5274;
            r.s32(at, 0x5100000);
            r.u64(at, r(at) | 1);
            r.u64(at, r.s(v1) < r.s(at));
            if (r(at) != 0) goto restart_5220;
            r.s32(v0, 1);
            goto restart_5278;

        restart_51F8:
            multiply(c, v1, s5, s5);
            r.s32(v0, 0x190000);
            r.u64(v0, r.s(v1) < r.s(v0));
            if (r(v0) != 0) goto restart_5280;
            r.s32(at, 0x5100000);
            r.u64(at, r(at) | 1);
            r.u64(at, r.s(v1) < r.s(at));
            if (r(at) == 0) goto restart_5280;

        restart_5220:
            r.s32(v0, g.read<uint8_t>(r.u32(s3) + offsetof(Player, formationRole)));
            if (r(v0) == 0) goto classifyPass;
            f[0] = g.read<float>(r.u32(s3) + offsetof(Player, posX));
            f[1] = FPU_ABS_S(f[0]);
            r.s32(v0, 0x463C0000);
            r.u64(v0, r(v0) | 0x6400);
            f[0] = std::bit_cast<float>(r.u32(v0));
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            if ((c->fcr31 & 0x800000)) goto classifyPass;
            r.s32(v0, 1);
            g.write<uint8_t>(r.u32(s3) + restartWeight, r.u32(v0));
            PES6_BACK(0x945254, 0x944D84);
            goto nextReceiver;

        restart_525C:
            r.u64(a0, r(taker));
            PES6_CALL(0x98F750, 0x94525C);
            if (r(v0) == 0)
            {
                PES6_BACK(0x945264, 0x9451F8);
                goto restart_51F8;
            }
            multiply(c, v1, s5, s5);
            PES6_BACK(0x94526C, 0x9451C8);
            goto restart_51C8;

        restart_5274:
            r.s32(v0, 1);

        restart_5278:
            g.write<uint8_t>(r.u32(s3) + restartWeight, r.u32(v0));
            PES6_BACK(0x945278, 0x944D84);
            goto nextReceiver;

        restart_5280:
            r.s32(v0, 1);
            g.write<uint8_t>(r.u32(s3) + restartWeight, r.u32(v0));
            PES6_BACK(0x945284, 0x944D84);
            goto nextReceiver;

        classifyPass:
            // Choose the mode and clearance margin from the pass angle.
            r.s32(a1, g.read<uint16_t>(g.sp() + 0x140));
            r.s32(a0, g.read<uint16_t>(g.sp() + 0x130));
            PES6_CALL(fnHeadingDistance, 0x945290);
            r.u64(v1, r(v0) & 0xFFFF);
            r.u64(v0, r.s(v1) < 6144);
            if (r(v0) != 0)
            {
                r.s32(v0, 1);
                goto restart_533C;
            }
            r.u64(v0, r.s(v1) < 12288);
            if (r(v0) != 0)
            {
                r.s32(v0, 1);
                goto restart_5348;
            }
            r.u64(at, r.s(v1) < 20480);
            if (r(at) == 0)
            {
                r.s32(a0, g.read<uint16_t>(g.sp() + 0x140));
                goto restart_5354;
            }
            r.s32(v0, 4);
            r.u64(s1, 1024);
            g.write<uint8_t>(r.u32(s3) + restartMode, r.u32(v0));

        adjustMargin:
            // Widen the margin for options behind or close to the taker.
            r.u64(a0, r(taker));
            PES6_CALL(0x98F7E0, 0x9452CC);
            if (r(v0) == 0) goto startScore;
            f[1] = g.read<float>(r.u32(s3) + offsetof(Player, posX));
            f[0] = g.read<float>(takerAddr() + offsetof(Player, posX));
            f[2] = ps2::mul(f[1], f[20]);
            f[1] = ps2::mul(f[0], f[20]);
            r.compare(FPU_C_OLE_S(f[1], f[2]));
            if (!(c->fcr31 & 0x800000))
            {
                r.s32(v0, r.u32(s1) + 0x800);
                goto restart_537C;
            }
            r.s32(v0, 0x44A00000);
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[0] = ps2::sub(f[2], f[0]);
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            if (!(c->fcr31 & 0x800000))
            {
                r.s32(v0, r.u32(s1) + 0x400);
                goto restart_5384;
            }
            r.s32(v0, 0x45200000);
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[0] = ps2::sub(f[2], f[0]);
            r.compare(FPU_C_OLE_S(f[1], f[0]));
            if ((c->fcr31 & 0x800000)) goto startScore;
            r.s32(v0, r.u32(s1) + 0x200);
            r.u64(s1, r(v0) & 0xFFFF);
            goto startScore;

        restart_533C:
            r.u64(s1, 0);
            g.write<uint8_t>(r.u32(s3) + restartMode, r.u32(v0));
            PES6_BACK(0x945340, 0x9452CC);
            goto adjustMargin;

        restart_5348:
            r.u64(s1, 512);
            g.write<uint8_t>(r.u32(s3) + restartMode, r.u32(v0));
            PES6_BACK(0x94534C, 0x9452CC);
            goto adjustMargin;

        restart_5354:
            r.s32(a1, 75);
            g.write<uint8_t>(r.u32(s3) + restartMode, 0u);
            r.u64(s1, 2048);
            PES6_CALL(0x952A90, 0x94535C);
            r.u64(v0, r(v0) & 0xFF);
            if (r(v0) != 0)
            {
                PES6_BACK(0x945368, 0x9452CC);
                goto adjustMargin;
            }
            r.s32(v0, 1);
            g.write<uint8_t>(r.u32(s3) + restartWeight, r.u32(v0));
            PES6_BACK(0x945374, 0x944D84);
            goto nextReceiver;

        restart_537C:
            r.u64(s1, r(v0) & 0xFFFF);
            goto startScore;

        restart_5384:
            r.u64(s1, r(v0) & 0xFFFF);

        startScore:
            // Start at 99 and discount the receiver for each opponent blocking the lane.
            r.s32(v0, 99);
            g.write<uint8_t>(r.u32(s3) + restartWeight, r.u32(v0));
            r.s32(a0, g.read<uint8_t>(takerAddr() + offsetof(Player, id)));
            PES6_CALL(fnOpponentKeeper, 0x945390);
            r.u64(v1, r(v0) & 0xFF);
            r.s32(v0, 255);
            r.s32(v1, r.u32(v1) + 1);
            if (r(v1) == r(v0))
            {
                r.s32(a0, 1);
                goto prepareLane;
            }
            r.s32(a0, g.read<uint8_t>(takerAddr() + offsetof(Player, id)));
            PES6_CALL(fnOpponentKeeper, 0x9453AC);
            r.u64(v0, r(v0) & 0xFF);
            r.s32(a0, r.u32(v0) + 1);

        prepareLane:
            // Save the bearing and several distance cutoffs in the guest frame.
            r.s32(v1, r.u32(a0) << 3);
            r.u64(v0, r(s1) & 0xFFFF);
            r.s32(a0, r.u32(v1) + r.u32(a0));
            r.u64(s7, 0);
            r.s32(v1, r.u32(s2) + r.u32(v0));
            r.s32(a0, r.u32(a0) << 6);
            r.s32(v0, 0x590000);
            r.s32(s2, r.u32(spr) + 0x150);
            r.s32(v0, r.u32(v0) - 0x1A50);
            r.s32(s1, r.u32(spr) + 0x170);
            r.s32(s6, r.u32(v0) + r.u32(a0));
            r.s32(v0, g.read<uint16_t>(g.sp() + 0x140));
            r.u64(v0, r(v0));
            g.write128((g.sp() + 0xD0) & ~15u, g.reg128(v0));
            r.s32(v0, r.u32(v1) << 1);
            r.s32(a1, r.u32(v0) + r.u32(v1));
            r.s32(v0, 0x66660000);
            r.s32(a0, r.u32(a1) << 2);
            r.u64(v0, r(v0) | 0x6667);
            r.s32(a0, r.u32(a0) + r.u32(v1));
            multiply(c, 0, v0, a0);
            r.s32(a2, r.u32(a0) >> 31);
            r.u64(a0, c->hi);
            r.s32(a1, r.u32(a1) << 1);
            r.s32(a0, int32_t(r.u32(a0)) >> 2);
            r.s32(a0, r.u32(a0) + r.u32(a2));
            g.write128((g.sp() + 0xC0) & ~15u, g.reg128(a0));
            multiply(c, 0, v0, a1);
            r.s32(a3, r.u32(a1) >> 31);
            r.u64(a2, c->hi);
            r.u64(a0, r(s0) & 0xFFFF);
            r.s32(a1, r.u32(a0) << 10);
            r.s32(a0, r.u32(v1) << 2);
            r.s32(v1, r.u32(v1) + r.u32(a1));
            g.write128((g.sp() + 0xB0) & ~15u, g.reg128(v1));
            r.s32(v1, int32_t(r.u32(a2)) >> 2);
            r.s32(v1, r.u32(v1) + r.u32(a3));
            g.write<uint32_t>(g.sp() + 0xF0, r.u32(v1));
            multiply(c, 0, v0, a0);
            r.s32(v1, r.u32(a0) >> 31);
            r.u64(v0, c->hi);
            r.s32(v0, int32_t(r.u32(v0)) >> 2);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint32_t>(g.sp() + 0xE0, r.u32(v0));

        testMarker:
            r.u64(a0, r(s6));
            PES6_CALL(fnOnPitch, 0x945478);
            if (r(v0) != 0)
            {
                r.s32(v0, g.read<uint8_t>(r.u32(s3) + restartWeight));
                goto markerAngle;
            }

        nextMarker:
            r.s32(s7, r.u32(s7) + 1);
            r.u64(v0, r.s(s7) < 10);
            r.s32(s2, r.u32(s2) + 2);
            r.s32(s1, r.u32(s1) + 4);
            taken = r(v0) != 0;
            r.s32(s6, r.u32(s6) + 0x240);
            if (taken)
            {
                PES6_BACK(0x945498, 0x945478);
                goto testMarker;
            }
            r.s32(v0, g.read<uint32_t>(g.sp() + 0x120));
            PES6_BACK(0x9454A0, 0x944D88);
            goto advanceReceiver;

        markerAngle:
            // Compare sides of the passing line before weighting the angular gap.
            if (r.s(v0) <= 0)
            {
                PES6_BACK(0x9454A8, 0x944D84);
                goto nextReceiver;
            }
            r.s32(s8, g.read<uint16_t>(r.u32(s2)));
            r.s32(a0, g.read<uint16_t>(g.sp() + 0x140));
            r.s32(s0, g.read<uint32_t>(r.u32(s1)));
            r.u64(a1, r(s8));
            PES6_CALL(fnHeadingDistance, 0x9454BC);
            SET_GPR_VEC(c, v1, g.read<__m128i>((g.sp() + 0xD0) & ~15u));
            r.u64(a0, r(s8) & 0xFFFF);
            r.s32(a2, 0x10000);
            r.u64(a1, 0 | 0x8001);
            r.s32(a3, g.read<uint16_t>(takerAddr() + 0x120));
            r.s32(v1, r.u32(a0) - r.u32(v1));
            r.s32(v1, r.u32(v1) + r.u32(a2));
            r.u64(v1, r(v1) & 0xFFFF);
            r.u64(a0, r.s(v1) < r.s(a1));
            SET_GPR_VEC(c, v1, g.read<__m128i>((g.sp() + 0xD0) & ~15u));
            r.s32(v1, r.u32(a3) - r.u32(v1));
            r.s32(v1, r.u32(v1) + r.u32(a2));
            r.u64(v1, r(v1) & 0xFFFF);
            r.u64(v1, r.s(v1) < r.s(a1));
            taken = r(v1) == r(a0);
            r.u64(v0, r(v0) & 0xFFFF);
            if (taken) goto nearLane;
            r.u64(v1, r(v0) & 0xFFFF);
            r.s32(v0, r.u32(v1) << 2);
            r.s32(v1, r.u32(v0) + r.u32(v1));
            taken = r.s(v1) >= 0;
            r.s32(v0, int32_t(r.u32(v1)) >> 2);
            if (taken) goto restart_5520;
            r.s32(v0, r.u32(v1) + 3);
            r.s32(v0, int32_t(r.u32(v0)) >> 2);

        restart_5520:
            r.u64(v0, r(v0) & 0xFFFF);

        nearLane:
            // Check opponents within 192 units beyond the receiver.
            r.s32(v1, g.read<uint32_t>(g.sp() + 0x110));
            r.s32(a0, 2);
            if (r(v1) == r(a0)) goto closeMarker;
            r.s32(v1, r.u32(s5) + 0xC0);
            r.u64(at, r.s(s0) < r.s(v1));
            if (r(at) == 0) goto closeMarker;
            r.u64(at, r.s(s0) < 2049);
            taken = r(at) != 0;
            r.u64(a1, 2048);
            if (taken) goto restart_57E8;
            r.u64(at, r.s(s0) < 4097);
            if (r(at) == 0) goto restart_57E0;
            r.s32(a0, r.u32(s0) - 0x800);
            taken = r.s(a0) >= 0;
            r.s32(v1, int32_t(r.u32(a0)) >> 1);
            if (taken) goto restart_5574;
            r.s32(v1, r.u32(a0) + 1);
            r.s32(v1, int32_t(r.u32(v1)) >> 1);

        restart_5574:
            r.u64(v1, r(v1) & 0xFFFF);
            r.s32(v1, r.u32(a1) - r.u32(v1));
            r.u64(a1, r(v1) & 0xFFFF);
            goto restart_57E8;

        closeMarker:
            // Use the mode-specific limits for close markers.
            r.s32(a0, g.read<uint8_t>(r.u32(s3) + restartMode));
            r.s32(v1, 4);
            if (r(a0) == r(v1)) goto restart_55E0;
            if (r(a0) == 0) goto restart_55A8;
            goto restart_5608;

        restart_55A8:
            r.u64(v1, r.s(s0) < 1024);
            if (r(v1) != 0) goto restart_5828;

        restart_55B8:
            r.u64(at, r.s(s0) < 512);
            if (r(at) == 0) goto restart_5608;
            r.u64(v1, r(v0) & 0xFFFF);
            r.u64(at, r.s(v1) < 18432);
            if (r(at) == 0) goto restart_5608;
            r.s32(v0, 1);
            g.write<uint8_t>(r.u32(s3) + restartWeight, r.u32(v0));
            PES6_BACK(0x9455D8, 0x945488);
            goto nextMarker;

        restart_55E0:
            r.u64(at, r.s(s0) < 768);
            if (r(at) == 0) goto restart_5608;
            r.u64(v1, r(v0) & 0xFFFF);
            r.u64(at, r.s(v1) < 12288);
            if (r(at) == 0) goto restart_5608;
            r.s32(v0, 1);
            g.write<uint8_t>(r.u32(s3) + restartWeight, r.u32(v0));
            PES6_BACK(0x945600, 0x945488);
            goto nextMarker;

        restart_5608:
            r.u64(at, r.s(s0) < 1024);
            if (r(at) == 0) goto restart_5690;
            r.s32(a1, g.read<uint32_t>(g.sp() + 0xF0));
            r.u64(v1, r(a1));
            r.u64(at, r.s(v1) < 2048);
            if (r(at) == 0) goto restart_5630;
            r.s32(a1, 2048);

        restart_5630:
            r.u64(v0, r(v0) & 0xFFFF);
            r.s32(a0, r.u32(v0) - r.u32(a1));
            SET_GPR_VEC(c, v0, g.read<__m128i>((g.sp() + 0xC0) & ~15u));
            r.s32(v1, r.u32(a0) << 2);
            r.s32(a0, r.u32(v1) + r.u32(a0));
            r.s32(v1, r.u32(a0) << 2);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v1, r.u32(v1) << 2);
            r.s32(v0, r.u32(v0) - r.u32(a1));
            divide(c, int32_t(r.u32(v1)), int32_t(r.u32(v0)));
            r.u64(v1, c->lo);
            if (r.s(v1) < 0) goto restart_5848;

        restart_5668:
            r.u64(at, r.s(v1) < 100);
            if (r(at) != 0) goto restart_5678;
            r.s32(v1, 99);

        restart_5678:
            r.s32(v0, g.read<uint8_t>(r.u32(s3) + restartWeight));
            r.u64(at, r.s(v1) < r.s(v0));
            if (r(at) == 0) goto restart_5768;
            g.write<uint8_t>(r.u32(s3) + restartWeight, r.u32(v1));
            goto restart_5768;

        restart_5690:
            r.s32(a1, g.read<uint32_t>(g.sp() + 0xE0));
            r.u64(v1, r(a1));
            r.u64(at, r.s(v1) < 2048);
            if (r(at) == 0) goto restart_56A8;
            r.s32(a1, 2048);

        restart_56A8:
            r.u64(v0, r(v0) & 0xFFFF);
            r.s32(a0, r.u32(v0) - r.u32(a1));
            SET_GPR_VEC(c, v0, g.read<__m128i>((g.sp() + 0xB0) & ~15u));
            r.s32(v1, r.u32(a0) << 2);
            r.s32(a0, r.u32(v1) + r.u32(a0));
            r.s32(v1, r.u32(a0) << 2);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v1, r.u32(v1) << 2);
            r.s32(v0, r.u32(v0) - r.u32(a1));
            divide(c, int32_t(r.u32(v1)), int32_t(r.u32(v0)));
            r.u64(v0, c->lo);
            if (r.s(v0) < 0) goto restart_5850;

        restart_56E0:
            r.u64(at, r.s(s5) < r.s(s0));
            if (r(at) == 0) goto restart_5738;
            r.s32(v1, r.u32(s0) - r.u32(s5));
            r.u64(at, r.s(v1) < 385);
            if (r(at) != 0) goto restart_5738;
            r.s32(a1, r.u32(v1) - 0x180);
            r.s32(a0, r.u32(a1) << 2);
            r.s32(v1, 0x4EC40000);
            r.s32(a1, r.u32(a0) + r.u32(a1));
            r.u64(v1, r(v1) | 0xEC4F);
            r.s32(a0, r.u32(a1) << 2);
            r.s32(a0, r.u32(a1) + r.u32(a0));
            r.s32(a0, r.u32(a0) << 2);
            multiply(c, 0, v1, a0);
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, int32_t(r.u32(v1)) >> 9);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v0, r.u32(v0) + r.u32(v1));

        restart_5738:
            if (r.s(v0) < 0) goto restart_5858;

        restart_5740:
            r.u64(at, r.s(v0) < 100);
            if (r(at) != 0) goto restart_5750;
            r.s32(v0, 99);

        restart_5750:
            r.s32(v1, g.read<uint8_t>(r.u32(s3) + restartWeight));
            r.u64(at, r.s(v0) < r.s(v1));
            if (r(at) == 0) goto restart_5768;
            g.write<uint8_t>(r.u32(s3) + restartWeight, r.u32(v0));

        restart_5768:
            r.u64(at, r.s(s5) < 2048);
            if (r(at) == 0) goto minimumScore;
            r.s32(v0, g.read<uint8_t>(takerAddr() + offsetof(Player, side)));
            r.s32(at, 0x240000);
            r.u64(v1, r(v0) ^ 1);
            r.s32(v0, r.u32(v1) << 2);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, r.u32(v0) << 1);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, r.u32(s3) + r.u32(v0));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x1B4));
            r.s32(v0, r.u32(v0) << 2);
            r.s32(v0, r.u32(s3) + r.u32(v0));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + playerDistances));
            r.u64(at, r(v0) < r(at));
            if (r(at) == 0) goto minimumScore;
            r.s32(v0, g.read<uint8_t>(r.u32(s3) + restartWeight));
            r.u64(at, r.s(v0) < 51);
            if (r(at) != 0) goto minimumScore;
            r.s32(v0, 50);
            g.write<uint8_t>(r.u32(s3) + restartWeight, r.u32(v0));

        minimumScore:
            // Keep a marginal receiver available for the final bearing checks.
            r.s32(v0, g.read<uint8_t>(r.u32(s3) + restartWeight));
            if (r.s(v0) > 0)
            {
                PES6_BACK(0x9457CC, 0x945488);
                goto nextMarker;
            }
            r.s32(v0, 1);
            g.write<uint8_t>(r.u32(s3) + restartWeight, r.u32(v0));
            PES6_BACK(0x9457D8, 0x945488);
            goto nextMarker;

        restart_57E0:
            r.u64(a1, 1024);

        restart_57E8:
            r.u64(v1, r(a1) & 0xFFFF);
            r.u64(a0, r(v0) & 0xFFFF);
            r.u64(v1, r.s(a0) < r.s(v1));
            if (r(v1) != 0) goto blockedPass;
            r.u64(at, r.s(s0) < 256);
            if (r(at) == 0)
            {
                PES6_BACK(0x945800, 0x945588);
                goto closeMarker;
            }
            r.u64(at, r.s(a0) < 16384);
            if (r(at) == 0)
            {
                PES6_BACK(0x94580C, 0x945588);
                goto closeMarker;
            }
            g.write<uint8_t>(r.u32(s3) + restartWeight, 0u);
            PES6_BACK(0x945814, 0x945488);
            goto nextMarker;

        blockedPass:
            g.write<uint8_t>(r.u32(s3) + restartWeight, 0u);
            PES6_BACK(0x945820, 0x945488);
            goto nextMarker;

        restart_5828:
            r.u64(v1, r(v0) & 0xFFFF);
            r.u64(at, r.s(v1) < 12288);
            if (r(at) == 0)
            {
                PES6_BACK(0x945830, 0x9455B8);
                goto restart_55B8;
            }
            r.s32(v0, 1);
            g.write<uint8_t>(r.u32(s3) + restartWeight, r.u32(v0));
            PES6_BACK(0x94583C, 0x945488);
            goto nextMarker;

        restart_5848:
            r.u64(v1, 0);
            PES6_BACK(0x945848, 0x945668);
            goto restart_5668;

        restart_5850:
            r.u64(v0, 0);
            PES6_BACK(0x945850, 0x9456E0);
            goto restart_56E0;

        restart_5858:
            r.u64(v0, 0);
            PES6_BACK(0x945858, 0x945740);
            goto restart_5740;

        finishRestart:
            return frame.restoreAndReturn(0x94588C);
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addLogic3Rewrites()
    {
        auto logic = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "logic3", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        logic("Pes6Player_ApplyMotionMovement", 0x930240, applyMotionMovement);
        logic("Pes6Ball_ResolvePlayerContact", 0x9C1230, resolvePlayerContact, 1u << v0);
        logic("Pes6Ai_ScoreRestartReceivers", 0x944A50, scoreRestartReceivers);
    }
}
