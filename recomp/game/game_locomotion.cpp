// Motion choices in game.ovl. Angles wrap at 65536, coarse angles at 256.
// A player owns a pointer at +4 to a separate live animation record.
#include "rewrite.h"
#include "ps2_math.h"
#include <algorithm>
#include <bit>

namespace pes6::rewrite {
namespace {
enum Register { at=1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, t8=24, t9,
                s0=16, s1, s2, s3, s4, s5, s6, s7, gp=28, sp, fp, ra };

// The scratch values matter at checkpoints too. Keep this part separate from
// decisions about the player. A stopped call already has the guest return PC.
struct Motion {
    Guest &g;
    R5900Context *c;
    const uint32_t player;
    explicit Motion(Guest &guest) : g(guest), c(g.ctx()), player(g.reg(a0)) {}

    int32_t set(int r, int32_t value) {
        SET_GPR_S32(c, r, value);
        return value;
    }
    void wide(int r, uint64_t value) { SET_GPR_U64(c, r, value); }
    int32_t word(int r) const { return int32_t(g.reg(r)); }
    uint32_t bank() const { return g.read<uint32_t>(g.reg(gp)-32420); }
    bool enter(int size, int count, int base=0) {
        const auto frame = g.sp()-size;
        if ((frame & 15) || !Guest::isPlainRam(frame,size)) return false;
        set(sp,frame);
        g.write64(frame+base+16*count,g.reg64(ra));
        for (int i=0; i<count; ++i)
            g.write128(frame+base+16*i,g.reg128(i==8 ? fp : s0+i));
        return true;
    }
    Result leave(int size, int count, uint32_t site, int base=0) {
        const auto frame = g.sp();
        wide(ra,g.read<uint64_t>(frame+base+16*count));
        for (int i=0; i<count; ++i)
            SET_GPR_VEC(c,(i==8 ? fp : s0+i),g.read<__m128i>(frame+base+16*i));
        set(sp,frame+size);
        c->branch_pc=site;
        c->in_delay_slot=false;
        g.ret();
        return Result::Done;
    }
    bool call(uint32_t target, uint32_t site) {
        c->branch_pc=site;
        c->in_delay_slot=false;
        return g.call(target,site);
    }
    bool back(uint32_t site, uint32_t head) {
        c->branch_pc=site;
        c->in_delay_slot=false;
        return !g.backEdge(head);
    }
    bool angle(uint32_t site, uint64_t from, uint64_t to, bool coarse=true) {
        wide(a0,from);
        wide(a1,to);
        if (!call(coarse ? 0x9B30B0 : 0x9B3070,site)) return false;
        if (coarse) set(v0,uint16_t(word(v0)));
        return true;
    }
    uint32_t actor() const { return g.read<uint32_t>(player+4); }
    int clip() const { return g.read<uint16_t>(actor()+0x30); }
    int facing() const { return g.read<uint16_t>(player+0x26); }
    int travel() const { return g.read<uint16_t>(player+0x28); }
    int speed() const { return g.read<int32_t>(player+0x1C); }
    int agility() const { return g.read<uint8_t>(player+0x5C); }
    void wantSpeed(int speed) { g.write<int32_t>(player+0x20,speed); }
    void runHeading(int angle) { g.write<uint16_t>(player+0x34,angle); }
    void turnGoal(int angle) { g.write<uint16_t>(player+0x36,angle); }
    void pending(int value) { g.write<uint8_t>(player+0x41,value); }
    void mirror(bool value) { g.write<uint8_t>(actor()+0x2D,value); }
    bool request(uint32_t site, int id, int frame) {
        set(a0,actor()); set(a1,id); set(a2,frame);
        return call(0x209A00,site);
    }
    bool commit(uint32_t site, int blend) {
        set(a0,actor()); set(a1,blend);
        return call(0x207390,site);
    }
};

#define STEP(expr) do { if (!(expr)) return Result::Resumed; } while (false)

// 0xAFE670. Reorient with respect to the ball while changing course. The
// caller supplies the new aim, the coarse error and a squared distance.
struct BallTurn : Motion {
    using Motion::Motion;
    uint64_t aim;
    int ball, error;

    Result finish(bool handled) {
        set(v0,handled);
        return leave(128,7,0xAFF620);
    }
    Result mark(int state=3) {
        pending(set(v1,state));
        return finish(true);
    }

    // Mirror towards the inside of a turn. Exactly half a turn counts as positive.
    void inside(int relativeTo) {
        set(a2,travel());
        set(a1,travel()-relativeTo);
        set(a0,uint16_t(word(a1)));
        set(v0,actor());
        mirror(set(v1,word(a0)<=0x8000));
    }
    void outside() {
        set(t0,travel());
        set(a3,ball-travel());
        set(v0,actor());
        mirror(set(v1,uint16_t(word(a3))>0x8000));
    }
    // Step is a quarter or a half turn spread over the remaining frames.
    int step(int arc, int frames) {
        c->lo = frames ? int64_t(arc/frames) : -1;
        c->hi = frames ? int64_t(arc%frames) : arc;
        g.write<uint16_t>(player+0x38,c->lo);
        return int32_t(c->lo);
    }
    int remainingFrames() {
        set(a0,4*clip());
        return set(v1,g.read<uint32_t>(bank()+0x2FD8+word(a0))-1);
    }
    bool scaledStep(uint32_t site, int result) {
        set(v1,4*clip());
        set(v0,g.read<int32_t>(bank()+0x2FD8+word(v1)));
        c->f[12]=g.read<float>(actor()+0x28);
        set(a0,g.reg(v0)-2);
        if (!call(0x9F4DC0,site)) return false;
        int ticks=set(v1,g.reg(v0)+1);
        set(v0,16384);
        set(result,step(16384,ticks));
        return true;
    }
    // Bearing from the player to a sample of the ball trajectory.
    bool predictedBearing(uint32_t site) {
        set(v1,g.read<int32_t>(g.reg(gp)-32252));
        set(v0,g.reg(v1)+4*g.read<uint8_t>(0x5926E0));
        c->f[12]=g.read<float>(g.reg(v0)+1148);
        c->f[13]=g.read<float>(g.reg(v0)+2940);
        set(a0,player);
        return call(0x9B3480,site);
    }
    bool quarterTurn(uint32_t site) {
        const auto mirrored=set(a3,g.read<uint8_t>(actor()+0x2D));
        if (mirrored) {
            set(v1,-1);
            SET_GPR_VEC(c,a0,g.reg128(v1)); // movn also changes the upper lanes
        }
        set(v1,mirrored ? -16384 : 16384);
        set(v0,travel()+word(v1));
        set(a0,uint16_t(word(v0))); set(a1,facing()); set(a2,4096);
        if (!call(0x9B3220,site)) return false;
        g.write<uint16_t>(player+0x26,word(v0));
        return true;
    }
    Result shortTurn(bool aligned) {
        set(t0,facing()); set(a3,int(uint16_t(aim))-facing()); set(v0,actor());
        mirror(set(v1,uint16_t(word(a3))<=0x8000));
        if (aligned) runHeading(aim);
        STEP(request(aligned ? 0xAFE8AC : 0xAFF504,700,0));
        int threshold=4352;
        if (aligned) {
            set(a0,agility()); set(a1,speed());
            threshold-=set(v1,12*agility());
        }
        if (set(v0,speed()<threshold)) {
            set(v0,actor()); set(v1,0x40800000);
            g.write<float>(actor()+0x38,4.f);
            STEP(back(aligned ? 0xAFF06C : 0xAFF538, aligned ? 0xAFE8DC : 0xAFF51C));
        }
        if (!aligned) runHeading(aim);
        STEP(commit(aligned ? 0xAFE8E0 : 0xAFF524,4));
        return finish(true);
    }

    // Travel and ball bearing are within 33.75 degrees.
    Result alongBall() {
        set(a0,actor());
        switch (set(v1,clip())) {
        case 285:
            set(v0,285);
            STEP(angle(0xAFE7E0,facing(),aim));
            if (set(at,word(v0)<49)) return finish(false);
            STEP(angle(0xAFEFFC,facing(),g.read<uint16_t>(player+0x42)));
            if (!set(v0,word(v0)<32)) return finish(false);
            STEP(request(0xAFF020,289,4));
            STEP(commit(0xAFF02C,4));
            return finish(true);
        case 420:
            set(v0,420);
            STEP(request(0xAFE7BC,422,10));
            STEP(commit(0xAFE7C8,4));
            return mark(4);
        case 422:
            set(a1,422);
            return mark(4);
        }
        wantSpeed(speed());
        set(a0,agility()); set(a1,speed()); set(v1,12*agility());
        if (set(at,set(v0,6400-word(v1))<speed())) {
            STEP(request(0xAFF040,36,4));
            STEP(commit(0xAFF04C,4));
            runHeading(aim);
            pending(3);
            return finish(true);
        }
        set(v0,700);
        if (set(v1,clip())!=700) {
            STEP(angle(0xAFE844,ball,aim));
            if (set(at,word(v0)<81)) {
                STEP(angle(0xAFE860,ball,aim));
                if (!set(v0,word(v0)<32)) return shortTurn(true);
            }
        }
        set(v0,actor());
        mirror(set(v1,uint16_t(ball-aim)<=0x8000));
        STEP(request(0xAFF0A4,699,2));
        set(a0,agility()); set(a1,speed()); set(v1,12*agility());
        if (set(v0,speed()<4352-word(v1))) {
            set(v0,actor()); set(v1,0x41000000);
            g.write<float>(actor()+0x38,8.f);
            STEP(back(0xAFF124,0xAFF0D4));
        }
        STEP(commit(0xAFF0D8,4));
        set(a0,step(32768,remainingFrames()));
        runHeading(aim);
        return mark();
    }

    // When the ball is behind, preserve the side of an existing turn.
    Result reverse(bool oblique) {
        if (oblique) {
            STEP(angle(0xAFEE2C,travel(),ball));
            bool pivot=set(at,word(v0)<96);
            if (!pivot) {
                STEP(angle(0xAFEF74,facing(),ball));
                pivot=set(v0,word(v0)<64);
                if (pivot) STEP(back(0xAFEF84,0xAFEE44));
            }
            if (pivot) {
                int start=4;
                set(v1,speed());
                if (speed()<=4352) start+=set(v1,4352u-speed())/256;
                set(at,start<11);
                start=std::min(start,10);
                set(v0,start);
                STEP(request(0xAFEE8C,288,start));
                STEP(commit(0xAFEE98,8));
                wantSpeed(set(a0,speed()));
                turnGoal(aim);
                g.write<uint16_t>(player+0x26,ball);
                return mark();
            }
            set(a0,actor());
            STEP(request(0xAFEF94,188,0));
        } else {
            STEP(angle(0xAFEBF0,facing(),ball));
            if (set(at,word(v0)<=64)) {
                runHeading(ball);
                set(v0,clip());
                if (word(v0)==1) {
                    int last=2*g.read<uint8_t>(g.read<uint32_t>(actor()+4)+2);
                    STEP(request(0xAFEEE4,1,set(v0,last)));
                    STEP(commit(0xAFEEF0,6));
                } else {
                    STEP(request(0xAFEF00,2,49));
                    STEP(commit(0xAFEF0C,6));
                }
                c->f[1]=1024.f;
                const int brake=ps2::truncToInt(ps2::mul(1024.f,g.read<float>(bank())));
                c->f[0]=std::bit_cast<float>(brake);
                set(v1,brake);
                set(v0,speed());
                const int next=set(at,brake<speed()) ? set(v0,g.reg(v0)-brake) : 0;
                g.write<int32_t>(player+0x1C,next);
                return mark();
            }
            set(v1,clip());
            switch (clip()) {
            case 3: case 21: case 22: case 23: case 182: case 183: case 190:
            case 194: case 195: case 196: case 197: case 198: case 199:
                set(a1,g.read<uint8_t>(actor()+0x2D));
                set(v1,-1); set(a0,1);
                if (word(a1)) SET_GPR_VEC(c,a0,g.reg128(v1));
                g.write<uint16_t>(player+0x26,facing()+7168*word(a0));
                break;
            default:
                set(v0,182); set(a0,player);
                STEP(call(0xA10250,0xAFED14));
            }
            // Outside two metres start four frames into the clip.
            set(v1,word(s5));
            if (!set(v0,g.reg(v1)<0x40000)) {
                set(v1,12*agility());
                set(v0,4864-word(v1));
                const bool slow=set(at,speed()<word(v0));
                STEP(request(slow ? 0xAFED64 : 0xAFED78,slow ? 187 : 183,4));
            } else {
                set(v0,693); set(v1,clip());
                bool hard=clip()==693;
                if (!hard) {
                    set(v1,12*agility()); set(v0,4864-word(v1));
                    hard=!set(at,speed()<word(v0));
                }
                STEP(request(hard ? 0xAFEF64 : 0xAFEDC4,hard ? 188 : 189,0));
                if (hard) STEP(back(0xAFEF6C,0xAFEDCC));
            }
        }
        STEP(commit(oblique ? 0xAFEFA0 : 0xAFEDD0,6));
        turnGoal(ball); runHeading(travel());
        set(t1,facing()); set(t0,ball-facing()); set(a3,uint16_t(word(t0)));
        set(v1,actor()); mirror(set(a2,word(a3)>0x8000));
        set(a0,player); set(a1,ball); pending(set(v0,3));
        STEP(call(0xB046A0,oblique ? 0xAFEFEC : 0xAFEE1C));
        return finish(true);
    }

    // Facing along the run, but with the ball to the side. The fastest
    // change of course uses 922. A skill roll can keep the slower variants.
    Result sideStep(int drift) {
        set(a1,speed());
        bool fast=!set(at,speed()<=6400);
        if (!fast) {
            set(a0,agility()); set(v1,5376); set(v0,5376-12*agility());
            if (set(at,word(v0)<speed())) {
                int skill=g.read<uint8_t>(player+0x5F)+g.read<uint8_t>(player+0x60);
                set(v1,skill); set(v0,skill/2-agility()); set(a0,word(v0));
                STEP(call(0xBBB780,0xAFE970));
                fast=set(v0,uint8_t(word(v0)))==0;
            }
        }
        int id=922;
        if (!fast) {
            set(a0,player);
            STEP(call(0xA0BAC0,0xAFF294));
            id=g.reg64(v0) && !set(v0,drift<32) ? 295 : 192;
            set(s0,id);
            STEP(back(id==295 ? 0xAFF2B0 : 0xAFF2B8,0xAFF130));
        }
        set(s0,id);
        outside();
        STEP(request(0xAFF164,id,0));
        wantSpeed(set(a0,speed()));
        runHeading(aim); pending(set(v1,3));
        if (id==295) {
            STEP(predictedBearing(0xAFF1B8));
            runHeading(word(v0));
            STEP(commit(0xAFF1C8,6));
            c->f[1]=0.8f;
            c->f[0]=ps2::mul(g.read<float>(actor()+0x28),c->f[1]);
            g.write(actor()+0x28,c->f[0]);
            inside(facing()); turnGoal(aim);
        } else {
            set(v0,id==922 ? 922 : 295);
            STEP(commit(id==922 ? 0xAFF220 : 0xAFF258,4));
            step(16384,remainingFrames());
        }
        return finish(true);
    }

    Result acrossBall() {
        set(v0,clip()); set(a1,1);
        if (clip()==1) {
            runHeading(ball);
            STEP(request(0xAFF2C4,1,40));
            pending(set(v0,3));
            STEP(back(0xAFF2D0,0xAFE9A0));
        }
        set(a0,actor()); set(v1,clip());
        if (clip()==421) {
            STEP(quarterTurn(0xAFEA24));
            inside(ball);
            set(a0,clip());
            STEP(call(0x2082C0,0xAFEA5C));
            c->f[0]=ps2::fromInt(word(v0));
            set(v0,actor());
            g.write(actor()+0x38,c->f[0]);
            STEP(commit(0xAFEA78,4));
            return mark();
        }
        if (clip()==287 || clip()==420 || clip()==276) {
            runHeading(aim);
            STEP(quarterTurn(0xAFEABC));
            STEP(angle(0xAFEACC,travel(),aim));
            if (set(at,word(v0)<=16)) {
                STEP(request(0xAFF2DC,303,0));
                runHeading(ball);
                inside(ball);
                wantSpeed(set(v0,speed()));
            } else {
                STEP(angle(0xAFEAE8,facing(),ball));
                if (!set(v0,word(v0)<48)) return finish(false);
                STEP(request(0xAFF338,295,2));
                STEP(predictedBearing(0xAFF35C));
                runHeading(word(v0)); turnGoal(aim);
                inside(facing());
                STEP(scaledStep(0xAFF3B0,v0));
                STEP(back(0xAFF3C8,0xAFF318));
            }
            STEP(commit(0xAFF31C,4));
            return mark();
        }
        if (!set(at,speed()<=6400)) {
            set(v0,198); set(s0,0);
            if (clip()==198) {
                STEP(angle(0xAFF3D4,travel(),ball));
                bool changeSide=set(at,word(v0)<116);
                set(s0,changeSide);
                STEP(back(changeSide ? 0xAFF3EC : 0xAFF3E4,0xAFEB28));
            } else set(s0,1);
            if (word(s0)) inside(ball);
            STEP(request(0xAFEB60,192,0));
            runHeading(aim);
            wantSpeed(speed());
            STEP(scaledStep(0xAFEB90,v1));
            pending(3);
            return finish(true);
        }
        set(v0,423);
        if (clip()==423 || !clip()) return finish(false);
        STEP(angle(0xAFF3F4,ball,aim));
        if (set(at,word(v0)<=32) && set(at,set(v0,error)<=96)) {
            STEP(angle(0xAFF420,facing(),ball));
            if (!set(v0,word(v0)<32)) return finish(false);
            STEP(request(0xAFF444,303,0));
            set(a3,travel()); set(a2,travel()-ball); set(a0,uint16_t(word(a2)));
            set(v0,actor()); mirror(set(v1,word(a0)<=0x8000));
            runHeading(ball);
            STEP(commit(0xAFF47C,4));
            pending(3);
            wantSpeed(set(v1,speed()));
            return finish(true);
        }
        STEP(angle(0xAFF4A0,ball,facing()));
        if (set(at,word(v0)<=32) && !set(v0,set(v1,error)<48) && set(at,error<=80))
            return shortTurn(false);
        STEP(request(0xAFF548,295,0));
        STEP(predictedBearing(0xAFF56C));
        wide(a0,g.reg64(v0)); set(a1,facing()); set(a2,12288);
        STEP(call(0x9B32D0,0xAFF57C));
        g.write<uint16_t>(player+0x26,word(v0));
        set(a3,travel()); set(a2,travel()-ball);
        set(v0,actor()); mirror(set(v1,uint16_t(word(a2))<=0x8000));
        set(a0,player); set(a1,g.read<uint16_t>(player+0x34));
        STEP(call(0xB046A0,0xAFF5B4));
        turnGoal(aim);
        STEP(commit(0xAFF5C4,6));
        pending(set(v0,3));
        STEP(back(0xAFF5D0,0xAFEBD8));
        return finish(true);
    }

    Result choose() {
        if (!enter(128,7)) return Result::Declined;
        aim=g.reg64(a1); error=uint16_t(word(a2));
        wide(s5,g.reg64(a3)); wide(s4,g.reg64(a0));
        wide(s3,aim); wide(s2,g.reg64(a2));
        if (set(v0,speed()<2048)) {
            STEP(call(0xA0BAC0,0xAFF5D8));
            if (!g.reg64(v0)) {
                g.write<int32_t>(player+0x1C,0);
                g.write<uint16_t>(player+0x28,aim);
                g.write<uint16_t>(player+0x42,aim);
                pending(0);
            }
            return finish(false);
        }
        set(v0,707);
        if (set(v1,clip())==707) {
            STEP(call(0x937180,0xAFE6F8));
            return mark(2);
        }
        ball=set(s1,g.read<uint16_t>(player+0x10C));
        set(a1,ball); wide(a2,aim);
        STEP(call(0xAFE340,0xAFE6CC));
        const int prior=set(v1,uint8_t(word(v0)));
        if (prior==255) return finish(false);
        if (prior) {
            runHeading(aim);
            return finish(true);
        }
        set(v0,255);
        STEP(angle(0xAFE710,travel(),facing(),false));
        const int drift=set(s0,uint16_t(word(v0)));
        STEP(angle(0xAFE720,ball,travel(),false));
        const int gap=set(s6,uint16_t(word(v0)));
        STEP(angle(0xAFE730,ball,facing(),false));
        STEP(angle(0xAFE73C,facing(),travel()));
        if (!set(v0,word(v0)<40) && set(at,set(v0,error)<64)) return finish(false);
        if (!set(at,set(v0,gap)<24576)) return reverse(!set(at,set(v0,drift)<=8192));
        if (set(at,gap<=6144)) return alongBall();
        if (set(at,drift<=8192) && set(v1,set(v0,error<60)==0)) return sideStep(drift);
        return acrossBall();
    }
};

// Choose between a run, a lateral step and a reversal using the angle between
// ball bearing (+0x10C) and travel (+0x28), then facing (+0x26) and speed.
Result chooseBallTurn(Guest &g)
{
    return BallTurn(g).choose();
}


// A continuing turn owns the tick while it returns one. When the current
// clip releases the player, test the change of aim against the last direction.
struct TurnTick : Motion {
    using Motion::Motion;
    int frame, change;
    uint64_t aim;
    int runDir() const { return g.read<uint16_t>(player+0x34); }
    int turnDir() const { return g.read<uint16_t>(player+0x36); }
    int turnStep() const { return g.read<uint16_t>(player+0x38); }
    int state() const { return g.read<uint8_t>(player+0x41); }
    int parity() const { return g.read<uint8_t>(actor()+0x2D); }
    void remember(int dir) { g.write<uint16_t>(player+0x42,dir); }
    Result done(int handled) {
        set(v0,handled);
        return leave(96,5,0xB0095C);
    }
    bool onPlayer(int target, int site) {
        set(a0,player);
        return call(target,site);
    }
    bool onActor(int target, int site) {
        set(a0,actor());
        return call(target,site);
    }
    bool condition(bool yes) {
        c->fcr31=yes ? c->fcr31|0x800000 : c->fcr31&~0x800000;
        return yes;
    }
    bool before(float end, bool inclusive=false) {
        c->f[0]=end; c->f[1]=g.read<float>(actor()+0x38);
        set(v0,std::bit_cast<int32_t>(end));
        return condition(inclusive ? FPU_C_OLE_S(c->f[1],end) : FPU_C_OLT_S(c->f[1],end));
    }
    bool withinDescriptor(int index,int extra=0) {
        const auto limit=set(v0,2*g.read<uint8_t>(g.read<uint32_t>(actor()+4)+index)+extra);
        c->f[0]=g.read<float>(actor()+0x38);
        c->f[1]=ps2::fromInt(limit);
        return condition(index==1 ? FPU_C_OLT_S(c->f[0],c->f[1]) : FPU_C_OLE_S(c->f[0],c->f[1]));
    }
    int product(int x,int y) {
        const int64_t p=int64_t(x)*y;
        c->lo=int32_t(p);
        c->hi=int32_t(p>>32);
        return int32_t(p);
    }

    // Coarse units of 1/256 turn. At speed the normal threshold is 56,
    // growing by one per 72 units below 4352. Two special cases override it.
    Result reconsider() {
        const int ball=g.read<uint16_t>(player+0x10C);
        const auto distance=int64_t(g.reg64(s2));
        STEP(angle(0xB0040C,aim,ball));
        bool closing=false;
        if (!set(at,word(v0)<=32) && set(at,distance<=1024)) {
            STEP(angle(0xB00434,travel(),g.read<uint16_t>(player+0x10C)));
            closing=set(v0,word(v0)<32);
        }
        bool restricted=false;
        if (!closing && !set(at,distance<=512)) {
            STEP(onPlayer(0xA0B8A0,0xB00458));
            restricted=g.reg64(v0)!=0;
        }
        int threshold=112;
        if (!restricted) {
            set(v1,clip());
            if (clip()==1 || clip()==2) {
                set(v0,clip()); set(a1,80);
                STEP(back(0xB0093C,0xB004D4));
                threshold=80;
            } else {
                set(v0,1); set(a0,speed());
                threshold=56;
                if (set(at,speed()<4352)) {
                    const int missing=int32_t(4352u-speed());
                    product(0x38E38E39,missing); // HI/LO footprint of signed division by 72
                    threshold=uint16_t(56+missing/72);
                }
            }
        }
        set(a1,threshold); set(v0,threshold); set(v1,change);
        if (set(at,change<threshold)) return done(0);
        wide(a1,aim); set(a2,change); wide(a3,g.reg64(s2));
        STEP(onPlayer(0xAFE670,0xB004F8));
        return leave(96,5,0xB0095C);
    }

    // Signed per-frame turn. Clip 184 rotates against the usual mirror sense.
    void rotate(int id) {
        set(a1,parity());
        if (parity()) {
            set(v1,-1);
            SET_GPR_VEC(c,a0,g.reg128(v1));
        }
        int delta=set(v1,uint16_t(product(turnStep(),parity() ? -1 : 1)));
        g.write<uint16_t>(player+0x26,set(v0,facing()+(id==184 ? -delta : delta)));
    }
    Result rotating(int id) {
        pending(2);
        if (id==192) {
            set(v0,2);
            STEP(onActor(0x207D10,0xB000C4));
            if (!g.reg64(v0)) {
                rotate(id);
                STEP(onPlayer(0x930240,0xB00100));
                return done(1);
            }
            STEP(request(0xB007A0,0,0));
            STEP(commit(0xB007AC,4));
            pending(0); remember(set(v1,runDir()));
            return done(0);
        }
        rotate(id);
        const int moveSite=id==922 ? 0xB00140 : id==185 ? 0xB00190 :
                           id==186 ? 0xB001E0 : id==184 ? 0xB00230 : 0xB003CC;
        STEP(onPlayer(0x930240,moveSite));
        if (id==189) {
            set(a0,actor());
            if (before(18.f) && !set(v0,speed()<1280)) return done(1);
            STEP(onActor(0x208610,0xB00918));
            STEP(commit(0xB00924,4));
            remember(aim); pending(0);
            return done(0);
        }
        STEP(onActor(0x207D10,moveSite+8));
        if (!g.reg64(v0)) return done(1);
        if (id==185) {
            STEP(onPlayer(0xAF7010,0xB007F0));
            STEP(back(0xB007F8,0xB001A8));
            return done(1);
        }
        const int follow=id==922 ? 0xB007C8 : id==186 ? 0xB00800 : 0xB0082C;
        STEP(onActor(0x208610,follow));
        STEP(commit(follow+12,id==922 ? 4 : 6));
        if (id==922) remember(set(v1,runDir()));
        else {
            remember(set(v1,facing()));
            g.write<uint16_t>(player+0x28,facing());
            if (id==184) { set(a0,actor()); mirror(set(v1,parity()^1)); }
        }
        pending(0);
        return done(0);
    }

    // Braking clips. 1 uses a fixed decrement, 2 and 422 use the bank's
    // frame step, 421 sheds 15 percent of the remaining speed per tick.
    void brake() {
        c->f[1]=1024.f;
        int loss=set(v1,ps2::truncToInt(ps2::mul(1024.f,g.read<float>(bank()))));
        c->f[0]=std::bit_cast<float>(loss);
        const int next=set(at,loss<speed()) ? int32_t(uint32_t(speed())-loss) : 0;
        g.write<int32_t>(player+0x1C,set(v0,next));
    }
    Result braking(int id) {
        if (id==1) {
            if (withinDescriptor(2,2) && !set(v0,state())) return reconsider();
            runHeading(set(v1,facing())); pending(2);
            g.write<int32_t>(player+0x1C,set(at,speed()<=1024) ? 0 : speed()-1024);
            if (speed()>=1024) return done(1);
            g.write<uint16_t>(player+0x28,runDir()); remember(runDir()); pending(0);
            return done(0);
        }
        if (id==2) {
            set(v1,state());
            if ((!state() && set(at,set(v0,change)<=64)) || withinDescriptor(2)) {
                if (!before(46.f)) { pending(0); return done(0); }
                if (!state()) return reconsider();
                STEP(onActor(0x207D10,0xAFFDAC));
                if (!g.reg64(v0)) return reconsider();
                STEP(onActor(0x208610,0xAFFDBC));
                pending(0); g.write<int32_t>(player+0x1C,0);
                return done(0);
            }
            brake();
            if (set(at,speed()<=1024)) { pending(0); return done(0); }
            pending(set(v1,2));
            return done(1);
        }
        if (id==422) {
            if (!set(v0,state())) return reconsider();
            brake();
            if (speed()) return reconsider();
            pending(0);
            return done(0);
        }
        set(v0,1);
        if (!set(v1,state())) return reconsider();
        const int base=set(a1,uint32_t(speed())*17);
        const int scaled=int32_t(uint32_t(base)*5);
        product(0x51EB851F,scaled); set(a0,uint32_t(scaled)>>31);
        g.write<int32_t>(player+0x1C,scaled/100);
        if (!set(v1,speed()<1024)) { pending(set(v1,2)); return done(1); }
        STEP(request(0xB006BC,0,0)); pending(0);
        return done(0);
    }

    Result tick() {
        if (!enter(96,5)) return Result::Declined;
        aim=g.reg64(a1);
        wide(s4,g.reg64(a0)); wide(s3,aim); wide(s2,g.reg64(a2));
        set(v0,actor());
        frame=set(s0,ps2::truncToInt(g.read<float>(actor()+0x38)));
        c->f[0]=std::bit_cast<float>(frame);
        wide(a0,aim); set(a1,g.read<uint16_t>(player+0x42));
        STEP(call(0x9B30B0,0xAFF66C));
        change=set(s1,uint16_t(word(v0)));
        const int id=set(v1,clip());
        set(a0,actor());
        set(v0,2);
        if (id==1 || id==2 || id==421 || id==422) {
            if (id==2 || id==421) set(a1,421);
            if (id==422) set(a1,422);
            return braking(id);
        }
        switch (id) {
        case 189: case 922: case 185: case 186: case 184: case 192: return rotating(id);
        case 187: remember(set(v1,travel())); return done(0);
        case 707:
            set(v0,1); set(a1,707);
            STEP(onPlayer(0x937180,0xAFFF14));
            set(v1,actor());
            if (before(5.f)) return done(1);
            return reconsider();
        case 276:
            set(v1,276); set(a1,276);
            if (withinDescriptor(2)) return reconsider();
            set(v1,g.read<int32_t>(g.reg(gp)-32252));
            set(v0,g.reg(v1)+4*g.read<uint8_t>(0x5926E0));
            c->f[12]=g.read<float>(g.reg(v0)+1148);
            c->f[13]=g.read<float>(g.reg(v0)+2940);
            STEP(onPlayer(0x9B3480,0xAFFE70));
            return g.continueInOriginal(0xAFFE78);
        case 104: case 706: case 107: case 282: case 274:
            set(a1,id); remember(set(v1,runDir())); pending(0);
            return done(0);
        case 700:
            set(a1,id);
            STEP(onActor(0x207D10,0xAFFB80));
            if (!g.reg64(v0)) {
                remember(set(v0,travel()));
                STEP(onPlayer(0x930240,0xB0067C));
                return done(1);
            }
            STEP(onActor(0x2084C0,0xAFFB90));
            return done(0);
        case 182:
            set(a1,id);
            if (withinDescriptor(1)) return done(0);
            return reconsider();
        case 52: case 111: case 183: case 108:
            set(a0,id); set(a1,700);
            if (id==52) g.write<uint16_t>(player+0x28,facing());
            remember(set(v1,travel()));
            return done(0);
        case 288: case 289: case 295: case 303: case 188: case 699:
            return special(id);
        case 19: case 36: case 200: case 693: case 695: case 697: case 698:
            set(a0,id); set(a1,700);
            return special(id);
        case 302: case 423: case 0: case 18: case 714: case 715: case 716:
        case 717: case 718: case 719: case 720:
            set(a0,19); set(a1,700);
            return done(0);
        default:
            set(a0,19); set(v0,714);
            return reconsider();
        }
    }
    Result special(int id);
};


Result TurnTick::special(int id)
{
    // Turns with a fixed heading goal.
    if (id==200 || id==695 || id==698) {
        if (id!=200) pending(2);
        const int steer=id==200 ? 0xAFF958 : id==695 ? 0xAFFA08 : 0xAFFA98;
        set(a0,runDir()); set(a1,facing()); set(a2,turnStep());
        STEP(call(0x9B32D0,steer));
        g.write<uint16_t>(player+0x26,word(v0));
        STEP(onPlayer(0x930240,steer+12));
        STEP(onActor(0x207D10,steer+20));
        if (id==200) {
            if (g.reg64(v0)) {
                STEP(request(0xB00530,0,0));
                STEP(back(0xB00538,0xAFF97C));
            }
            return done(1);
        }
        if (g.reg64(v0)) {
            pending(0);
            if (id==695) {
                STEP(onActor(0x208610,0xB00594));
                STEP(commit(0xB005A0,6));
                STEP(back(0xB005A8,0xAFFA88));
            } else {
                set(a1,692); set(a2,8000);
                STEP(onActor(0x209540,0xB005D0));
                STEP(commit(0xB005DC,4));
            }
            return done(1);
        }
    } else if (id==697) {
        pending(2);
        STEP(onPlayer(0x930240,0xAFFAF4));
        STEP(onActor(0x207D10,0xAFFAFC));
        if (g.reg64(v0)) {
            pending(0);
            STEP(onActor(0x208610,0xB0061C));
            c->f[12]=g.read<float>(actor()+0x38); set(a1,692);
            STEP(onActor(0x208970,0xB0062C));
            STEP(commit(0xB00638,6));
            return done(1);
        }
        set(v1,actor());
        if (before(8.f,true)) return done(1);
    }
    if (id==695 || id==697 || id==698) {
        set(v0,parity()); set(a2,facing()); set(a1,facing()-uint16_t(aim));
        set(a0,uint16_t(word(a1)));
        if (set(v1,word(a0)<=0x8000)==parity()) {
            const int site=id==695 ? 0xAFFA60 : id==698 ? 0xB005EC : 0xB00648;
            STEP(angle(site,id==695 ? runDir() : turnDir(),aim));
            if (set(at,word(v0)<(id==697 ? 48 : 33))) {
                runHeading(aim); wide(a1,aim);
                STEP(onPlayer(0xB046A0,id==695 ? 0xAFFA80 : site+32));
                if (id==698) STEP(back(0xB00614,0xB005E4));
                if (id==697) STEP(back(0xB00670,0xB00640));
                return done(1);
            }
            if (id==697) STEP(back(0xB00658,0xAFFB54));
            if (id==698) STEP(back(0xB005FC,0xAFFAEC));
        }
        pending(0);
        if (id==695) {
            STEP(commit(0xB005B8,6));
            STEP(back(0xB005C0,0xB00408));
        }
        return reconsider();
    }
    if (id==693) {
        pending(2);
        STEP(onActor(0x207D10,0xAFF9E0));
        if (!g.reg64(v0)) {
            STEP(onPlayer(0x930240,0xAFF9F0));
            return done(1);
        }
        STEP(onActor(0x208610,0xB00574));
        STEP(commit(0xB00580,4));
        pending(0);
        return done(0);
    }
    if (id==36) {
        pending(2);
        STEP(onPlayer(0x937180,0xAFF984));
        if (set(v0,int64_t(g.reg64(s2))<256) || !set(v0,frame<6)) {
            set(v0,2*g.read<uint8_t>(g.read<uint32_t>(actor()+4)+3));
            if (!set(at,word(v0)<frame)) return done(1);
        }
        if (set(v0,frame<30)) {
            STEP(angle(0xB00540,aim,facing()));
            if (!set(at,word(v0)<=64)) return done(1);
            pending(0);
            STEP(commit(0xB00564,4));
        } else pending(0);
        return done(0);
    }
    if (id==19 || id==188) {
        bool early=true;
        if (id==19) {
            pending(2); g.write<uint16_t>(player+0x3C,0);
        } else {
            set(a1,188); remember(runDir());
            if (!state()) return done(0);
            pending(set(v1,state()+1));
            early=before(20.f); set(v0,actor());
        }
        if (early) {
            const int target=id==19 ? runDir() : turnDir();
            set(s0,turnStep());
            STEP(angle(id==19 ? 0xAFF8D8 : 0xAFFC64,facing(),target,false));
            if (set(at,word(s0)<set(v0,uint16_t(word(v0))))) {
                set(a0,parity()); set(v0,-1);
                if (parity()) SET_GPR_VEC(c,v1,g.reg128(v0));
                const int delta=set(v1,uint16_t(product(word(s0),parity() ? -1 : 1)));
                g.write<uint16_t>(player+0x26,set(v0,facing()+delta));
            } else {
                g.write<uint16_t>(player+0x26,set(v0,target));
                STEP(back(id==19 ? 0xB00508 : 0xB0068C,id==19 ? 0xAFF918 : 0xAFFCA4));
            }
        }
        if (id==19) {
            set(a0,turnDir()); set(a1,travel()); set(a2,256);
            STEP(call(0x9B3220,0xAFF920));
            g.write<uint16_t>(player+0x28,word(v0)); remember(set(v0,travel()));
            STEP(onActor(0x207D10,0xAFF934));
            if (!g.reg64(v0)) {
                STEP(onPlayer(0x930240,0xAFF944));
                return done(1);
            }
            STEP(onActor(0x2084C0,0xB00510));
            wantSpeed(set(v1,speed()));
        } else {
            STEP(onPlayer(0x930240,0xAFFCA4));
            set(a0,actor());
            if (before(14.f,true)) return done(1);
            STEP(onActor(0x2084C0,0xB00694));
            remember(set(v1,facing()));
        }
        pending(0);
        return done(0);
    }
    if (id==699) {
        pending(2);
        c->f[4]=ps2::fromInt(g.read<int16_t>(player+0x14));
        c->f[3]=g.read<float>(actor()+0x28);
        c->f[2]=ps2::fromInt(facing());
        FPU_SET_ACC(c,ps2::add(0.f,c->f[2]));
        c->f[1]=ps2::add(c->f_acc,ps2::mul(c->f[4],c->f[3]));
        const bool high=condition(FPU_C_OLE_S(2147483648.f,c->f[1]));
        const int next=ps2::truncToInt(high ? ps2::sub(c->f[1],2147483648.f) : c->f[1]);
        c->f[0]=std::bit_cast<float>(next);
        set(v0,high ? 0x80000000u : 0x4F000000u);
        g.write<uint16_t>(player+0x26,set(v1,uint16_t(next)));
        STEP(onPlayer(0x930240,0xB00014));
        STEP(onActor(0x207D10,0xB0001C));
        if (g.reg64(v0)) {
            STEP(onActor(0x208610,0xB0074C));
            pending(0);
        } else {
            STEP(angle(0xB00030,aim,facing()));
            if (!set(at,word(v0)<=64)) return done(1);
            pending(0);
            STEP(commit(0xB00764,4));
        }
        return done(0);
    }
    if (id==303) {
        set(v0,303); set(a0,runDir()); set(a1,facing()); set(a2,4096);
        STEP(call(0x9B3220,0xB00330));
        g.write<uint16_t>(player+0x26,word(v0));
        pending(set(v0,2));
        STEP(onPlayer(0x930240,0xB00344));
        set(v1,actor());
        if (before(4.f,true)) {
            STEP(angle(0xB008C4,runDir(),aim));
            if (!set(v0,word(v0)<48)) return done(0);
            STEP(back(0xB008D4,0xB00378));
        } else {
            g.write<uint16_t>(player+0x28,runDir()); remember(set(v0,runDir()));
        }
        STEP(onActor(0x207D10,0xB00378));
        if (!g.reg64(v0)) return done(1);
        pending(0);
        STEP(request(0xB008EC,285,6));
        set(v1,actor()); mirror(set(v0,parity()^1));
        STEP(commit(0xB00908,4));
        return done(0);
    }
    // Pivot windows. 295 can break after frame 8 and expires at 12.
    pending(2);
    STEP(onPlayer(0x930240,id==295 ? 0xB00054 : id==288 ? 0xB00254 : 0xB002C4));
    if (id==295) {
        set(a0,actor());
        if (!before(12.f)) {
            STEP(request(0xB00774,0,0));
            STEP(commit(0xB00780,4));
            pending(0);
            return done(0);
        }
        STEP(angle(0xB0007C,turnDir(),aim));
        if (set(v0,word(v0)<56)) return done(1);
        set(a0,actor());
        if (before(8.f)) return done(1);
        STEP(commit(0xB000B0,4)); pending(0);
        return reconsider();
    }
    const bool pivot=id==288;
    if (pivot) set(v1,actor());
    if (pivot ? !before(8.f,true) : !set(at,frame<11)) {
        STEP(angle(pivot ? 0xB0027C : 0xB002DC,pivot ? facing() : runDir(),aim));
        if (!set(v0,word(v0)<(pivot ? 40 : 64))) {
            if (!pivot) { remember(set(v0,facing())); pending(0); }
            STEP(commit(pivot ? 0xB00298 : 0xB00304,4));
            if (pivot) pending(0);
            return reconsider();
        }
    }
    STEP(onActor(0x207D10,pivot ? 0xB002A8 : 0xB00314));
    if (!g.reg64(v0)) return done(1);
    STEP(onActor(0x2084C0,pivot ? 0xB00868 : 0xB00898));
    set(a0,actor()); mirror(parity()^1);
    if (pivot) g.write<uint16_t>(player+0x28,facing());
    remember(set(v1,travel())); pending(0);
    return done(0);
}

// Continue a turn using the frame, mirror and pending state. Reconsider the
// aim once the current clip releases control.
Result continueTurn(Guest &g)
{
    return TurnTick(g).tick();
}


// Running transition. A requested turn (182 or 198) can keep its current
// foot, switch parity, or become the slower 579/199 pair.
struct RunTransition : Motion {
    using Motion::Motion;
    int target, current;
    bool turn() const { return target==182 || target==198; }
    int lock() const { return g.read<uint8_t>(player+0x3F); }
    int parity() const { return g.read<uint8_t>(actor()+0x2D); }
    int64_t limit() const { return int64_t(g.reg64(s2)); }
    Result done() { return leave(112,6,0xAF7F04); }
    bool actorCall(int fn,int site) { set(a0,actor()); return call(fn,site); }
    bool switchFoot(int id,int site) {
        wide(a1,id==target && (site==0xAF7BF8 || site>=0xAF7EAC) ? g.reg64(s3) : uint64_t(id));
        wide(a2,g.reg64(s1));
        return actorCall(0x208750,site);
    }
    bool keepPhase(int id,int site) {
        c->f[12]=g.read<float>(actor()+0x38);
        if (site==0xAF7CF4 || site==0xAF7D2C) wide(a1,g.reg64(s3));
        else set(a1,id);
        return actorCall(0x208970,site);
    }
    void fasterPlayback() {
        set(a0,bank()); set(a1,0x3F99999A); set(v1,actor());
        c->f[1]=1.2f;
        c->f[0]=ps2::mul(1.2f,g.read<float>(bank()));
        g.write(actor()+0x28,c->f[0]);
    }
    // A changed clip starts a short lock. Its duration comes from the
    // game's frames-to-ticks table (index 8).
    void startLock() {
        g.write<uint8_t>(player+0x3F,set(v1,g.read<uint8_t>(0x5926E4)));
    }
    Result checkLock(int branch=0) {
        if (set(v1,g.read<uint8_t>(actor()+0x4C))) {
            startLock();
            if (branch) STEP(back(branch,0xAF79BC));
        }
        return done();
    }
    int percentage(int percent) {
        int scaled=int32_t(uint32_t(speed())*percent);
        const int64_t product=int64_t(0x51EB851F)*scaled;
        c->lo=int32_t(product); c->hi=int32_t(product>>32);
        return scaled/100;
    }
    void slowDown(int percent) {
        set(a0,speed());
        set(v1,(uint32_t(speed())*percent)>>31);
        g.write<int32_t>(player+0x1C,set(v0,percentage(percent)));
    }

    Result slowRun() {
        const int adjustment=set(t0,12*agility());
        set(a1,6912-adjustment); set(a3,speed()); set(a2,3*agility());
        if (set(at,word(a1)<speed())) {
            STEP(actorCall(0x207920,0xAF79C4));
            wide(a2,g.reg64(v0)); set(a1,24);
            STEP(actorCall(0x209540,0xAF79D4));
            set(v1,actor());
            STEP(back(0xAF79DC,0xAF79A4));
            return checkLock();
        }
        set(a2,target);
        if (turn()) {
            set(a1,target); set(v0,182);
            if (current==182) {
                set(v1,parity()); set(v0,uint8_t(word(s1))); set(a1,actor()+0x2D);
                if (parity()!=word(v0)) {
                    g.write<uint8_t>(actor()+0x2D,word(s1));
                    STEP(commit(0xAF7A08,8));
                    return done();
                }
            }
            if (set(at,limit()<=3072)) {
                STEP(switchFoot(579,0xAF7A28));
                set(v1,actor());
                STEP(back(0xAF7A30,0xAF7988));
            } else {
                STEP(switchFoot(199,0xAF7A3C)); fasterPlayback();
                STEP(back(0xAF7A60,0xAF7984));
            }
        } else if (set(at,speed()<=5376) || set(at,set(a1,4352-adjustment)<limit())) {
            bool jog=set(at,limit()<=3072);
            STEP(keepPhase(jog ? 52 : 51,jog ? 0xAF7948 : 0xAF795C));
            fasterPlayback();
        } else {
            set(a1,408);
            if (current==408) return done();
            STEP(request(0xAF7A6C,50,0));
            slowDown(95);
            STEP(commit(0xAF7AB0,4));
            STEP(back(0xAF7AB8,0xAF7984));
        }
        if (g.read<uint8_t>(actor()+0x4C)) startLock();
        return checkLock();
    }

    Result mediumRun() {
        set(a2,speed());
        if (set(a1,speed()<5632-word(a3))) {
            if (current==182 || !set(v0,word(s5)<112)) set(s1,parity());
            set(v0,target==182 ? 182 : 198);
            if (turn()) {
                set(a1,parity()); set(v0,uint8_t(word(s1))); set(a2,actor()+0x2D);
                if (word(a1)!=word(v0) && current==set(v0,182)) {
                    g.write<uint8_t>(actor()+0x2D,word(s1));
                    STEP(commit(0xAF7B70,8));
                    return done();
                }
                STEP(switchFoot(199,0xAF7B84));
                set(a0,bank());
                STEP(back(0xAF7B8C,0xAF7B08));
            } else STEP(keepPhase(51,0xAF7AFC));
            fasterPlayback();
            g.write<uint16_t>(player+0x42,facing());
        } else if (!set(at,speed()<=6912)) {
            STEP(request(0xAF7B98,408,0));
            slowDown(97); wantSpeed(speed());
            STEP(commit(0xAF7BE4,4)); set(v1,actor());
            STEP(back(0xAF7BEC,0xAF7B30));
        } else if (!set(at,word(s0)<=16)) {
            STEP(switchFoot(target,0xAF7BF8));
            STEP(back(0xAF7C00,0xAF7B2C));
        } else {
            set(a1,408);
            if (current==408) return done();
            STEP(request(0xAF7C0C,50,0));
            STEP(back(0xAF7C14,0xAF7B2C));
        }
        return checkLock(0xAF7B44);
    }

    // Above 6912 use clip 408. Choose the foot from the ball if it is
    // within 416 units now or at either predicted sample, else from phase.
    Result sprint() {
        bool close=set(at,uint32_t(set(v0,g.read<uint32_t>(player+0x110)))<416u*416);
        for (int i=0; !close && i<2; ++i) {
            set(v1,g.read<uint32_t>(g.reg(gp)-32252));
            auto sample=set(v0,g.reg(v1)+4*g.read<uint8_t>(i ? 0x5926F0 : 0x5926E6));
            set(a0,player);
            set(a1,ps2::truncToInt(g.read<float>(sample+1148)));
            set(a2,ps2::truncToInt(g.read<float>(sample+2940)));
            c->f[1]=std::bit_cast<float>(word(a1)); c->f[0]=std::bit_cast<float>(word(a2));
            STEP(call(0x9B33A0,i ? 0xAF7E24 : 0xAF7DDC));
            close=set(at,g.reg64(v0)<=416u*416);
            if (close) STEP(back(i ? 0xAF7E38 : 0xAF7DF0,0xAF7C44));
        }
        if (close) {
            set(a2,facing()); set(a1,facing()-g.read<uint16_t>(player+0x10C));
            set(a0,uint16_t(word(a1))); set(v0,actor());
            mirror(set(v1,word(a0)<=0x8000));
        } else {
            STEP(actorCall(0x207920,0xAF7E40));
            if (set(at,int64_t(g.reg64(v0))<=1000)) STEP(back(0xAF7E4C,0xAF7C6C));
            else if (!set(at,int64_t(g.reg64(v0))<6000)) STEP(back(0xAF7E58,0xAF7C6C));
            else {
                set(v1,actor()); mirror(set(v0,parity()^1));
                STEP(back(0xAF7E6C,0xAF7C6C));
            }
        }
        STEP(request(0xAF7C74,408,0));
        slowDown(97); wantSpeed(speed());
        STEP(commit(0xAF7CC0,4));
        return done();
    }
    Result fastRun() {
        set(a2,speed());
        if (!set(at,speed()<=6912)) return sprint();
        if (set(at,word(s0)<16) && set(at,set(a1,6912-word(a3))<speed())) {
            STEP(keepPhase(target,0xAF7CF4));
            STEP(back(0xAF7CFC,0xAF79BC));
            return done();
        }
        set(a2,target);
        if (current==target || (turn() && word(s0)>=80 && current==198)) {
            if (current==target && target!=182) {
                set(a1,target==198 ? 198 : 182);
                return done();
            }
            set(a1,actor()+0x2D); set(v1,uint8_t(word(s1))); set(a0,parity());
            if (word(a0)!=word(v1)) {
                g.write<uint8_t>(actor()+0x2D,word(s1));
                if (current==target) {
                    STEP(commit(0xAF7DA0,8));
                    STEP(back(0xAF7DA8,0xAF79BC));
                } else {
                    STEP(commit(0xAF7EC4,8));
                    STEP(back(0xAF7ECC,0xAF7EA0));
                }
            }
            return done();
        }
        if (!turn()) STEP(keepPhase(target,0xAF7D2C));
        else if (word(s0)<80) {
            STEP(switchFoot(target,0xAF7EAC)); set(v1,actor());
            STEP(back(0xAF7EB4,0xAF7D38));
        } else {
            STEP(switchFoot(target,0xAF7ED8));
            STEP(back(0xAF7EE0,0xAF7D34));
        }
        return checkLock(0xAF7D4C);
    }
    Result choose() {
        if (!enter(112,6)) return Result::Declined;
        wide(s4,g.reg64(a0)); wide(s3,g.reg64(a1)); wide(s2,g.reg64(a3));
        wide(s1,g.reg64(t0)); wide(s0,g.reg64(a2));
        target=uint16_t(word(s3));
        STEP(call(0xA0C8D0,0xAF7210));
        if (!g.reg64(v0)) {
            set(a0,actor());
            if (set(v0,clip()) && set(v0,lock())) {
                STEP(actorCall(0x207BE0,0xAF723C));
                return done();
            }
        }
        STEP(angle(0xAF7250,facing(),g.reg64(s0)));
        set(s5,uint16_t(word(v0)));
        STEP(angle(0xAF7260,g.reg64(s0),travel()));
        set(s0,uint16_t(word(v0)));
        set(a0,actor()); current=set(a1,clip());
        set(v1,current);
        // Hysteresis depends on the outgoing clip. A lock keeps the fast
        // turn above the threshold even if the request has just dropped.
        switch (current) {
        case 408: case 18: case 24: case 50:
            if (current!=50 || set(at,limit()<5888)) return slowing();
            break;
        case 554: STEP(actorCall(0x207BE0,0xAF73F0)); break;
        case 182: case 198: {
            if (current==182) STEP(actorCall(0x207BE0,0xAF7400));
            else if (set(a2,lock()) || !set(at,word(s0)<=64)) set(s0,88);
            int adj=set(a1,12*agility());
            int boundary=set(a0,5376-adj);
            if (limit()<boundary && ((current==198 && lock()) || limit()>5120-adj))
                set(s2,5392-adj);
            if (set(at,boundary<speed())) set(s2,5392-adj);
            break;
        }
        case 692: {
            set(a1,agility()); int adj=set(a0,12*agility());
            if (set(at,limit()<5376-adj) && set(at,5120-adj<limit())) set(s2,5504-adj);
            break;
        }
        case 199: case 51: {
            if (current==199 && set(at,word(s0)<96)) set(s0,72);
            set(a0,3*agility()); int adj=set(a1,12*agility());
            if (set(at,limit()>5376-adj) && (lock() || limit()<5632-adj ||
                    set(at,set(a0,speed())<5120-adj))) set(s2,5360-adj);
            break;
        }
        case 579: case 52:
            if (limit()>=3072 && limit()<=3200) set(s2,3072);
            if (!set(at,limit()<=3584) && set(at,speed()<3584)) set(s2,3072);
            break;
        }
        current=set(v1,clip()); set(a0,actor());
        if ((current>=194 && current<=199) || current==190 || current==579 || current==182)
            if (!set(at,word(s5)<117)) set(s1,parity());
        if (set(a1,limit()<4352)) return slowRun();
        set(a2,3*agility()); set(a3,12*agility());
        if (set(at,limit()<set(a1,5376-word(a3)))) return mediumRun();
        return fastRun();
    }
    Result slowing();
};


Result RunTransition::slowing()
{
    if (current==50) {
        set(a0,speed());
        if (set(at,limit()<speed())) {
            int p=percentage(90);
            set(v1,int32_t(c->hi)>>5); set(v0,agility());
            set(a0,player); set(a1,p); set(a2,agility()+32);
            STEP(call(0xAFB7C0,0xAF7580));
        }
        STEP(actorCall(0x207D10,0xAF7588));
        if (g.reg64(v0)) {
            g.write<uint8_t>(player+0x3F,set(v0,g.read<uint8_t>(0x5926E4)));
            STEP(request(0xAF7884,51,0));
            set(v1,bank()); set(v0,actor());
            c->f[1]=1.2f;
            c->f[0]=ps2::mul(1.2f,g.read<float>(bank()));
            g.write(actor()+0x28,c->f[0]);
            STEP(commit(0xAF78B0,4)); STEP(back(0xAF78B8,0xAF7598));
        }
        return done();
    }
    const bool carry=current==24;
    if (carry) {
        c->f[1]=g.read<float>(actor()+0x38); c->f[0]=14.f; set(v0,0x41600000);
        bool early=FPU_C_OLE_S(c->f[1],c->f[0]);
        c->fcr31=early ? c->fcr31|0x800000 : c->fcr31&~0x800000;
        bool switchNow=true;
        if (early || set(at,limit()<set(v0,speed()))) {
            STEP(actorCall(0x207D10,0xAF77A4));
            switchNow=g.reg64(v0)!=0;
            STEP(back(switchNow ? 0xAF77B4 : 0xAF77AC,switchNow ? 0xAF7390 : 0xAF73A8));
        }
        if (switchNow) {
            STEP(actorCall(0x207920,0xAF7390));
            STEP(request(0xAF73A0,692,uint16_t(word(v0))));
        }
    }
    if (set(at,limit()<set(carry ? a1 : a0,speed()))) {
        if (carry) {
            int reduced=percentage(96);
            set(a0,(uint32_t(speed())*96)>>31);
            g.write<int32_t>(player+0x1C,set(v1,reduced));
        } else slowDown(97);
    } else {
        wide(a0,g.reg64(s2)); set(v0,6400); set(v1,agility()*12); set(a1,6400-word(v1));
        STEP(call(0xA13E50,carry ? 0xAF77D4 : 0xAF776C));
        if (carry) {
            wide(s0,g.reg64(v0));
            int team=g.read<uint8_t>(player+0x12), slot=g.read<uint8_t>(player+0x11);
            set(a2,105*team); set(v1,0x592980+26880*team);
            set(v0,g.read<uint8_t>(g.reg(v1)+840*slot+0x6F));
            set(a0,word(v0)&127); set(a1,50);
            STEP(call(0x288670,0xAF7828));
            const int skill=word(v0);
            const int64_t product=int64_t(0x66666667)*skill;
            c->lo=int32_t(product); c->hi=int32_t(product>>32);
            set(v1,skill/10); set(v0,agility()+28);
            set(a0,player); wide(a1,g.reg64(s0)); set(a2,word(v0)-word(v1));
            STEP(call(0xAFB7C0,0xAF7860)); STEP(back(0xAF7868,0xAF73E8));
        } else {
            wide(s2,g.reg64(v0)); set(v0,agility());
            set(a0,player); wide(a1,g.reg64(s2)); set(a2,agility()+32);
            STEP(call(0xAFB7C0,0xAF7784)); STEP(back(0xAF778C,0xAF734C));
        }
    }
    if (!carry) {
        STEP(actorCall(0x207D10,0xAF734C));
        if (g.reg64(v0)) {
            STEP(actorCall(0x208610,0xAF7794));
            STEP(back(0xAF779C,0xAF735C));
        }
    }
    return done();
}

// Select a run or mirrored turn by speed, aim and current clip. Keep the
// phase across related clips, and lock a changed step for a short interval.
Result selectTransition(Guest &g)
{
    return RunTransition(g).choose();
}


// Mode 2 keeps the facing, mode 1 uses +2C, the other modes track the ball.
// +41 gives the continuing turn first refusal. +3F locks the idle clip.
struct Locomotion : Motion {
    using Motion::Motion;
    int desired, frame;
    Result done(int ready) {
        set(v0,ready);
        return leave(64,3,0xA9B0F4);
    }
    bool compare(bool flag) {
        c->fcr31=flag ? c->fcr31|0x800000 : c->fcr31&~0x800000;
        return flag;
    }
    Result decelerate(int site) {
        set(v0,bank()); set(a0,player);
        c->f[1]=512.f;
        int loss=set(a1,ps2::truncToInt(ps2::mul(512.f,g.read<float>(bank()))));
        c->f[0]=std::bit_cast<float>(loss);
        STEP(call(0xB00970,site));
        return done(0);
    }
    Result reset(int site) {
        STEP(request(site,0,0));
        return done(1);
    }
    Result advance(int id) {
        const int site=id==36 ? 0xA9A540 : id==709 ? 0xA9A560 : id==708 ? 0xA9A580 : 0xA9A5A0;
        set(a0,player);
        STEP(call(id==708 ? 0x930240 : 0x937180,site));
        set(a0,actor());
        STEP(call(0x207D10,site+8));
        if (!g.reg64(v0)) return done(0);
        if (id==36) {
            set(a0,actor()); set(a1,908); set(a2,0);
            STEP(call(0x209540,0xA9A998)); STEP(back(0xA9A9A0,0xA9A558));
            return done(0);
        }
        if (id==708) g.write<int32_t>(player+0x1C,0);
        return reset(id==707 ? 0xA9A9D8 : id==708 ? 0xA9A9C4 : 0xA9A9AC);
    }
    bool direct(int id,int start,int blend,int site) {
        set(a0,actor()); set(a1,id); set(a2,start); set(a3,blend);
        return call(0x2075B0,site);
    }
    Result choose() {
        set(v1,speed());
        if (speed()<3840) {
            set(v0,speed()/1024); set(s2,word(v0)+1);
            set(a1,desired); set(a0,player);
            STEP(call(0xAF8180,0xA9AB84));
            set(a0,actor()); set(a1,0); set(a2,0); set(a3,uint8_t(word(s2)));
            STEP(call(0x207780,0xA9AB98));
            g.write<uint8_t>(player+0x3F,word(s2));
            return done(0);
        }
        set(v0,0);
        STEP(angle(0xA9A940,facing(),desired));
        if (set(at,word(v0)<22) && set(at,set(v0,speed())<2048)) return done(1);
        STEP(angle(0xA9ABB0,desired,travel()));
        if (!set(at,word(v0)<=96)) {
            // The reversal has its own contact/descriptor search.
            set(a0,facing()); set(a1,desired);
            STEP(call(0x9B30B0,0xA9AC1C));
            return g.continueInOriginal(0xA9AC24);
        }
        if (!set(at,word(v0)<=22)) {
            set(s2,desired); set(a2,travel()-desired);
            mirror(uint16_t(word(a2))<=0x8000);
            set(a0,agility()); set(a1,speed()); set(v1,12*agility()); set(v0,6400-word(v1));
            if (set(at,word(v0)<speed())) {
                STEP(direct(19,4,6,0xA9AFA4));
                set(a3,travel()-desired); set(a2,uint16_t(word(a3)));
                mirror(set(v1,word(a2)<=0x8000));
                runHeading(desired); turnGoal(set(v0,travel()));
                set(a0,player); set(a1,desired);
                STEP(call(0xB046A0,0xA9AFE0));
                wantSpeed(set(v1,speed()));
            } else if (!set(at,speed()<=4096)) {
                STEP(direct(200,4,6,0xA9B000));
                set(a0,desired); set(a1,travel()); set(a2,20480);
                STEP(call(0x9B32D0,0xA9B010));
                runHeading(word(v0)); set(a0,player); set(a1,uint16_t(word(v0)));
                STEP(call(0xB046A0,0xA9B020));
                return g.continueInOriginal(0xA9B028);
            } else {
                set(a0,facing()); set(a1,desired);
                STEP(call(0x9B30B0,0xA9AED0));
                return g.continueInOriginal(0xA9AED8);
            }
            return done(0);
        }
        set(v1,speed());
        if (set(v0,speed()<4352)) {
            STEP(direct(707,10,8,0xA9B088));
            set(v1,speed()); set(v0,actor());
            c->f[1]=ps2::fromInt(speed()/512);
            c->f[0]=ps2::sub(g.read<float>(actor()+0x38),c->f[1]);
            g.write(actor()+0x38,c->f[0]);
            STEP(back(0xA9B0B8,0xA9AC04));
        } else if (!set(at,speed()<=6912)) {
            STEP(request(0xA9B0C4,36,0));
            wantSpeed(set(v0,speed()));
            STEP(commit(0xA9B0D8,4));
            return done(0);
        } else STEP(direct(707,2,8,0xA9ABFC));
        wantSpeed(set(v0,speed())); set(a0,player);
        STEP(call(0x930240,0xA9AC0C));
        return done(0);
    }
    Result tick() {
        if (!enter(64,3)) return Result::Declined;
        wide(s1,g.reg64(a0)); wide(s0,g.reg64(a1));
        if (set(v0,g.read<uint8_t>(player+0x41))) {
            set(a1,travel()); set(a2,256);
            STEP(call(0xAFF630,0xA9A974));
            if (g.reg64(v0)) return done(0);
            STEP(back(0xA9A97C,0xA99F24));
        }
        desired=set(s0,g.read<uint16_t>(player+(g.reg64(s0)==2 ? 0x26 : g.reg64(s0)==1 ? 0x2C : 0x10C)));
        set(a0,actor());
        frame=set(s2,ps2::truncToInt(g.read<float>(actor()+0x38)));
        c->f[0]=std::bit_cast<float>(frame);
        int id=set(v0,clip());
        if (id==19 || id==693) {
            bool shortRun=id==19;
            set(v0,6400); set(v1,12*agility());
            set(a0,player); set(a1,g.read<uint16_t>(player+(shortRun ? 0x36 : 0x34)));
            set(a2,g.read<uint16_t>(player+0x10C)); set(a3,6400-word(v1)); set(t0,shortRun ? 256 : 1024);
            STEP(call(0xAF8870,shortRun ? 0xA99F94 : 0xA9A014));
            set(a0,actor()); set(a1,bank()); id=set(v0,clip());
            int cutoff=set(v1,g.read<uint32_t>(bank()+0x2FD8+4*id)-(shortRun ? 10 : 12));
            if (!set(at,cutoff<frame)) {
                if (!shortRun) return done(0);
                set(a2,agility()); set(a3,speed()); set(a1,12*agility());
                if (set(at,set(v1,6400-word(a1))<speed())) return done(0);
            }
        }
        set(v1,id);
        if (id==0 || id==302 || id==423 || id==447) {
            if (!set(v0,g.read<uint8_t>(player+0x3F))) return done(1);
            set(a0,desired); set(a1,facing()); set(a2,2048);
            STEP(call(0x9B3220,0xA9AB34));
            g.write<uint16_t>(player+0x26,word(v0)); set(v1,0x44000000);
            return decelerate(0xA9AB5C);
        }
        if (id>=897 && id<=900) { set(a1,id); return done(1); }
        set(v0,423); set(a1,897); set(a3,1);
        if (id!=1) set(a1,2);
        if (id!=1 && id!=2) set(a2,id);
        switch (id) {
        case 1: case 2: case 188: case 189: case 276: {
            const int site=id==1 ? 0xA9A89C : id==2 ? 0xA9A7C8 : id==276 ? 0xA9A5C0 : 0xA9A77C;
            STEP(call(0x207D10,site));
            return g.continueInOriginal(site+8);
        }
        case 36: case 707: case 708: case 709: return advance(id);
        case 422: {
            int hold=set(s0,speed()/1024); set(v0,speed()<0 ? speed()+1023 : speed());
            STEP(direct(423,0,uint8_t(hold),0xA9A644));
            g.write<uint8_t>(player+0x3F,hold);
            return done(0);
        }
        case 183: case 200: {
            set(a0,g.read<uint16_t>(player+(id==183 ? 0x36 : 0x34)));
            set(a1,facing()); set(a2,g.read<uint16_t>(player+0x38));
            const int site=id==183 ? 0xA9A6D4 : 0xA9A65C;
            STEP(call(0x9B32D0,site));
            return g.continueInOriginal(site+8);
        }
        case 192:
            if (g.read<uint8_t>(actor()+0x2D)) { set(v1,-1); SET_GPR_VEC(c,a3,g.reg128(v1)); }
            set(v1,word(a3)*16384); set(v0,travel()+word(v1));
            set(a0,uint16_t(word(v0))); set(a1,facing()); set(a2,2048);
            STEP(call(0x9B3220,0xA9A6A4));
            return g.continueInOriginal(0xA9A6AC);
        case 182:
            set(v1,speed());
            if (!set(at,speed()<1536)) return choose();
            g.write<uint8_t>(player+0x3F,set(v0,g.read<uint8_t>(0x5926E0)));
            STEP(request(0xA9A524,423,0)); STEP(commit(0xA9A530,4));
            return done(0);
        }
        set(v0,id); set(a2,182);
        switch (id) {
        case 104:
            c->f[1]=g.read<float>(actor()+0x38); c->f[0]=6.f; set(v0,0x40C00000);
            if (!compare(FPU_C_OLE_S(c->f[1],6.f))) return choose();
            STEP(call(0x207390,0xA9A4D8));
            g.write<uint8_t>(player+0x3F,set(v0,g.read<uint8_t>(0x5926DE)));
            return reset(0xA9A4F4);
        case 191:
            c->f[0]=g.read<float>(actor()+0x38);
            c->f[1]=ps2::fromInt(set(v0,2*g.read<uint8_t>(g.read<uint32_t>(actor()+4)+2)+2));
            if (compare(FPU_C_OLT_S(c->f[0],c->f[1]))) return choose();
            set(a0,player); set(a1,0);
            STEP(call(0x979270,0xA9A4B0));
            return leave(64,3,0xA9B0F4);
        case 193:
            set(a0,player); set(a1,travel()); set(a2,g.read<uint16_t>(player+0x34));
            set(a3,2048); set(t0,2048);
            STEP(call(0xAF8870,0xA9A418));
            return g.continueInOriginal(0xA9A420);
        case 706:
            STEP(call(0x207D10,0xA9A3D8));
            if (g.reg64(v0)) return reset(0xA9A3FC);
            set(a0,player); STEP(call(0x937180,0xA9A3E8));
            return done(0);
        case 283: case 285: case 287:
            set(v1,speed());
            g.write<uint8_t>(player+0x3F,set(v0,speed()/2048));
            STEP(request(0xA9A398,0,0)); STEP(commit(0xA9A3A4,4));
            return decelerate(0xA9A3C8);
        case 24:
            set(a1,agility()); set(a2,speed()); set(v1,12*agility());
            if (!set(at,set(v0,6400-word(v1))<speed())) return choose();
            STEP(call(0x207D10,0xA9A294));
            return g.continueInOriginal(0xA9A29C);
        case 296: case 299: case 978: case 421: case 420: {
            g.write<uint8_t>(player+0x3F,g.read<uint8_t>(0x5926E0));
            bool outfield=set(v0,g.read<uint8_t>(player+0x16)<128);
            STEP(request(outfield ? 0xA9A230 : 0xA9A21C,outfield ? 0 : 423,0));
            STEP(commit(0xA9A23C,4));
            return decelerate(0xA9A260);
        }
        default: return choose();
        }
    }
};

// Resolve the heading source, give pending turns priority, then retain,
// release or change the clip. Several specialised tails resume in the guest.
Result updateLocomotion(Guest &g)
{
    return Locomotion(g).tick();
}


// 0xAFCBF0 receives both players. Compute eligibility and relative approach
// before the guest chooses the specific contact reaction at 0xAFD060.
struct Contact : Motion {
    using Motion::Motion;
    Result ignore() { return leave(288,9,0xAFE32C); }
    bool rating(uint32_t p, uint32_t site) {
        set(a2,105*g.read<uint8_t>(p+0x12));
        const auto squad=set(v1,0x592980+256*word(a2));
        int attribute=set(v0,g.read<uint8_t>(squad+840*g.read<uint8_t>(p+0x11)+0x6C));
        set(a0,attribute&127); set(a1,50);
        return call(0x288670,site);
    }
    void slowReaction() {
        set(v0,bank()); set(v1,0x44000000);
        c->f[0]=ps2::fromInt(g.read<int32_t>(player+0x20));
        c->f[2]=512.f; c->f[1]=ps2::mul(512.f,g.read<float>(bank()));
        if (FPU_C_OLE_S(c->f[0],c->f[1])) {
            c->fcr31|=0x800000;
            wantSpeed(0);
        } else {
            c->fcr31&=~0x800000;
            const int reduced=set(v0,ps2::truncToInt(ps2::sub(c->f[0],c->f[1])));
            c->f[0]=std::bit_cast<float>(reduced);
            wantSpeed(reduced);
        }
    }
    Result assess() {
        if (!enter(288,9)) return Result::Declined;
        const auto other=g.reg(a1);
        wide(s2,g.reg64(a0)); wide(s1,g.reg64(a1)); wide(s0,g.reg64(a3));
        g.write<uint16_t>(g.sp()+270,word(a2));
        const auto side=set(v1,g.read<uint8_t>(player+0x13));
        if (side==set(v0,g.read<uint8_t>(other+0x13))) set(s7,0);
        else {
            STEP(rating(player,0xAFCC88));
            wide(s3,g.reg64(v0));
            STEP(rating(other,0xAFCCDC));
            set(s7,g.reg(s3)-g.reg(v0));
        }
        set(a0,player); STEP(call(0xA09690,0xAFCCE8)); set(s3,uint16_t(word(v0)));
        set(a0,other); STEP(call(0xA09690,0xAFCCF4)); set(s6,uint16_t(word(v0)));
        const auto otherTravel=[&] { return g.read<uint16_t>(other+0x28); };
        STEP(angle(0xAFCD04,word(s3),travel()));
        g.write128(g.sp()+192,g.reg128(v0));
        STEP(angle(0xAFCD18,word(s6),otherTravel()));
        set(v1,uint16_t(word(v0)));
        g.write128(g.sp()+176,g.reg128(v1));

        if (!set(v1,g.read<uint8_t>(player)) || !set(v1,g.read<uint8_t>(other))) return ignore();
        set(a0,2);
        if (set(v1,g.read<uint8_t>(0x591F24))==2) return ignore();
        int action=set(a0,g.read<uint8_t>(player+0x16));
        for (int excluded : {253,53,20}) if (action==set(v1,excluded)) return ignore();
        set(v1,clip());
        if (clip()==set(v0,928) || clip()==set(v0,368)) slowReaction();
        set(a0,player); set(a1,other); STEP(call(0x9B33F0,0xAFCDF0));
        int bearing=set(fp,uint16_t(word(v0)));
        set(v1,speed());
        const int combined=set(v0,g.reg(v1)+g.read<uint32_t>(other+0x1C));
        if (!set(at,combined<=8192)) {
            STEP(angle(0xAFCF08,travel(),otherTravel()));
            if (set(v0,word(v0)<80)) {
                STEP(back(0xAFCF18,0xAFCE14));
                set(s5,0);
            } else {
                STEP(angle(0xAFCF24,travel(),bearing));
                if (!set(at,word(v0)<17)) {
                    STEP(back(0xAFCF34,0xAFCE14));
                    set(s5,0);
                } else {
                    set(s5,1);
                    STEP(back(0xAFCF3C,0xAFCE18));
                }
            }
        } else set(s5,0);

        // A nearer opponent between this player and a ball within two metres.
        STEP(angle(0xAFCE1C,travel(),bearing));
        bool blocked=false;
        if (set(at,set(v1,uint16_t(word(v0)))<25) &&
            set(a0,g.read<uint8_t>(player+0x13))!=set(v1,g.read<uint8_t>(other+0x13))) {
            STEP(angle(0xAFCE48,travel(),otherTravel()));
            if (!set(v1,uint16_t(word(v0))<20)) {
                STEP(angle(0xAFCE64,g.read<uint16_t>(player+0x10C),bearing));
                if (set(at,set(v1,uint16_t(word(v0)))<25)) {
                    set(a0,g.read<int32_t>(player+0x114)); set(v1,g.read<int32_t>(other+0x114));
                    blocked=set(at,g.reg64(v1)<g.reg64(a0)) && set(at,g.reg64(a0)<512);
                }
            }
        }
        set(s4,blocked);
        if (!blocked) STEP(back(0xAFCF44,0xAFCEA0));
        if (!word(s5) && !blocked && !set(at,word(s7)<-14) && !set(at,int64_t(g.reg64(s0))<97)) {
            if (set(at,set(v1,speed())<=6400)) return ignore();
            STEP(rating(player,0xAFCF94));
            set(a0,int16_t(word(v0))); STEP(call(0xBBB780,0xAFCFA0));
            if (g.reg64(v0)) {
                STEP(back(0xAFCFB0,0xAFCED8));
                return ignore();
            }
            STEP(back(0xAFCFA8,0xAFCEE0));
        }
        if (!set(v1,g.read<uint8_t>(player+0x10)) && !set(v1,g.read<uint8_t>(player+0x16)<128))
            return ignore();
        if (!word(s5)) {
            if (blocked) STEP(back(0xAFD01C,0xAFCFC0));
            else if (set(at,int64_t(g.reg64(s0))<97)) STEP(back(0xAFD028,0xAFCFC0));
            else {
                STEP(angle(0xAFD034,word(s3),travel()));
                if (!set(v1,uint16_t(word(v0))<24)) return ignore();
                STEP(back(0xAFD044,0xAFCFC0));
            }
            if (!blocked && !set(at,word(s7)<-14)) {
                STEP(angle(0xAFCFE0,word(s3),word(s6)));
                if (set(at,word(v0)<=64)) {
                    STEP(angle(0xAFCFFC,travel(),otherTravel()));
                    if (set(at,set(v1,uint16_t(word(v0)))<33)) return ignore();
                }
            }
        }
        STEP(angle(0xAFD058,travel(),otherTravel()));
        return g.continueInOriginal(0xAFD060);
    }
};

// Check the two players' approach, speeds, ball ranges and squad rating
// difference. The reaction and clip selection continue in the original.
Result contactApproach(Guest &g)
{
    return Contact(g).assess();
}


// Two class-7 exits share the same match-flow choice. The directed exit
// also treats an inactive player as standing. Each path to 447 in that
// variant joins the angle tests through a separate backward branch.
struct FreeMovement : Motion {
    using Motion::Motion;
    bool selectIdle(bool directed) {
        set(a0,1);
        if (!call(0x9E1C90,directed ? 0x97A6F8 : 0x979290)) return false;
        int flow=set(v1,uint8_t(word(v0)));
        bool ceremony=false;
        int join=0x97B18C;
        if (flow==12) {
            set(v0,12);
            if (!call(0xBF6280,directed ? 0x97A730 : 0x9792C8)) return false;
            const auto phase=g.reg64(v0);
            set(v1,phase==16 ? 16 : phase==2 ? 2 : 1);
            ceremony=phase==16 || phase<=2;
            join=0x97B17C;
        } else if (flow==10) {
            ceremony=set(v0,g.read<uint8_t>(0x5926FE))==set(v1,4) &&
                     set(v0,g.read<uint8_t>(0x5926FD))==set(v1,1);
            join=0x97B184;
        } else if (flow==14) ceremony=set(v0,g.read<uint8_t>(0x591F24))==set(v1,5);
        const int idle=directed ? s2 : s1;
        if (ceremony) set(idle,1161);
        else {
            const bool free=set(v1,g.read<uint8_t>(player+0x16))==set(v0,7);
            const bool standing=free || (directed && !set(v0,g.read<uint8_t>(player)));
            set(idle,standing ? 447 : 0);
            if (standing && directed) return back(join,0x97A828);
        }
        return true;
    }
    bool reduceSpeed(int site) {
        set(v0,bank()); set(a0,player);
        c->f[1]=1024.f;
        int loss=set(a1,ps2::truncToInt(ps2::mul(1024.f,g.read<float>(bank()))));
        c->f[0]=std::bit_cast<float>(loss);
        return call(0xB00970,site);
    }
    void hold(int address) { g.write<uint8_t>(player+0x3F,set(v1,g.read<uint8_t>(address))); }
    Result finished() { return leave(112,6,0x97BAA0); }
    Result directedExit() {
        if (!enter(112,6)) return Result::Declined;
        wide(s4,g.reg64(a0)); wide(s3,g.reg64(a1));
        STEP(selectIdle(true));
        const auto aim=g.reg64(s3);
        STEP(angle(0x97A82C,aim,travel()));
        set(s1,word(v0));
        wide(a0,aim); set(a1,facing()); STEP(call(0x9B30B0,0x97A83C));

        // Specialised running turns keep their descriptor-dependent tail.
        int id=clip();
        if (id==106 && speed()>=2048) return g.continueInOriginal(0x97A844);
        switch (id) {
        case 910: case 911: case 188: case 200: case 276: case 183: case 1:
        case 2: case 93: case 913: case 915: case 106: case 294: case 287:
        case 978: case 421: case 707: case 296: case 299: case 283: case 285:
        case 277: case 281: case 279: case 290: case 292: case 193:
        case 447: case 0: case 423: case 302: case 274: case 899: case 897:
            break;
        default: return g.continueInOriginal(0x97A844);
        }
        set(s0,uint16_t(word(v0))); set(a0,actor()); set(a1,id); set(a3,actor()+0x38);
        c->f[12]=g.read<float>(actor()+0x38);
        int frame=set(a2,ps2::truncToInt(c->f[12]));
        c->f[0]=std::bit_cast<float>(frame);
        set(v1,id);
        if (id==910 || id==911 || id==188) return finished();
        if (id==276) {
            wantSpeed(speed());
            set(t1,travel()); set(t0,travel()-uint16_t(aim)); set(a3,uint16_t(word(t0)));
            mirror(word(a3)<=0x8000);
            c->f[0]=ps2::fromInt(2*g.read<uint8_t>(g.read<uint32_t>(actor()+4)+2));
            g.write(actor()+0x38,c->f[0]);
            set(a2,g.read<uint8_t>(actor()+0x2D)); set(a1,1); set(a0,-1);
            if (word(a2)) SET_GPR_VEC(c,a1,g.reg128(a0));
            set(a0,word(a1)*16384); runHeading(set(v1,travel()+word(a0)));
            return finished();
        }
        if (id==183) {
            STEP(call(0x207920,0x97AEB0));
            set(a0,actor()); wide(a2,g.reg64(v0)); set(a1,188);
            STEP(call(0x209540,0x97AEC0));
            wantSpeed(set(v0,speed())); set(a0,player); wide(a1,aim);
            STEP(call(0xB046A0,0x97AED4));
            turnGoal(aim); runHeading(set(v1,travel()));
            return finished();
        }
        if (id==1) {
            set(v1,speed());
            if (set(at,speed()<=2048)) {
                set(v0,speed()/1024); set(s0,word(v0)+2); set(a3,uint8_t(word(s0)));
                set(a1,word(s2)); set(a2,0);
                STEP(call(0x207780,0x97B334));
                return g.continueInOriginal(0x97B33C);
            }
            runHeading(aim); set(a1,actor()); set(v1,actor()+0x38);
            set(a0,2*g.read<uint8_t>(g.read<uint32_t>(actor()+4)+2));
            c->f[0]=ps2::fromInt(word(a0)); c->f[1]=c->f[12];
            if (FPU_C_OLT_S(c->f[1],c->f[0])) {
                c->fcr31|=0x800000;
                g.write(actor()+0x38,c->f[0]);
            } else c->fcr31&=~0x800000;
            return finished();
        }
        set(v1,1); set(t0,id);
        switch (id) {
        case 200: return finished();
        case 2:
            set(v1,2*g.read<uint8_t>(g.read<uint32_t>(actor()+4)+2));
            c->f[0]=ps2::fromInt(word(v1));
            if (FPU_C_OLT_S(c->f[12],c->f[0])) {
                c->fcr31|=0x800000;
                g.write(actor()+0x38,c->f[0]); STEP(back(0x97B26C,0x97AD2C));
            } else c->fcr31&=~0x800000;
            runHeading(aim); g.write<uint16_t>(player+0x2C,set(v1,113));
            return finished();
        case 93:
            set(a0,1); STEP(call(0x208310,0x97AE3C));
            set(v0,2*g.read<uint8_t>(g.reg(v0)+2));
            STEP(request(0x97AE54,1,word(v0)));
            runHeading(aim);
            return finished();
        case 913:
            set(a1,447); set(a2,0); set(a3,8);
            STEP(call(0x2075B0,0x97AE00));
            hold(0x5926DF);
            return finished();
        case 915:
            if (set(v1,g.read<uint8_t>(0x5926FD))) {
                wide(a0,aim); set(a1,travel());
                STEP(call(0x9B30B0,0x97B290));
                return g.continueInOriginal(0x97B298);
            }
            set(v1,actor()); set(a0,0x42B00000); g.write(actor()+0x38,88.f);
            return finished();
        case 106:
            set(at,set(v0,speed())<2048);
            STEP(request(0x97ADD4,word(s2),0)); STEP(commit(0x97ADE0,6));
            hold(0x5926E0);
            return finished();
        case 294: case 287:
            if (!set(v0,speed()<2048)) {
                STEP(call(0xA07B40,0x97AD74));
                return g.continueInOriginal(0x97AD7C);
            }
            STEP(request(0x97B27C,word(s2),0)); set(v0,travel());
            STEP(back(0x97B284,0x97ADA8));
            runHeading(travel()); STEP(commit(0x97ADB0,6));
            return finished();
        case 447: case 0: case 423: case 302: case 274: case 899: case 897:
            set(t0,696); set(a3,191); set(v1,107);
            if (id==899 || id==897) {
                set(v0,id);
                STEP(request(0x97AAB0,word(s2),0));
            }
            STEP(reduceSpeed(0x97AAD4));
            return finished();
        default:
            STEP(request(0x97AD40,word(s2),0)); STEP(commit(0x97AD4C,6));
            hold(0x5926E1);
            return finished();
        }
    }

    Result stop(int ready) {
        set(v0,ready);
        return leave(80,4,0x97A6BC);
    }
    Result idle() {
        if (set(v0,g.read<uint8_t>(player+0x3F))) {
            const int scaled=int32_t(uint32_t(speed())*90);
            int64_t p=int64_t(0x51EB851F)*scaled;
            c->lo=int32_t(p); c->hi=int32_t(p>>32);
            set(a0,uint32_t(scaled)>>31);
            g.write<int32_t>(player+0x1C,set(v1,scaled/100));
            return stop(0);
        }
        set(v1,0x44800000);
        STEP(reduceSpeed(0x979B00));
        if (g.reg64(s2)) {
            const int level=set(v1,g.read<uint8_t>(player+0x201));
            int ticks=level==0 ? 12 : level==1 ? 10 : level==5 ? 6 : level==6 ? 4 : 8;
            g.write<uint8_t>(player+0x62,g.read<uint8_t>(0x5926DC+ticks));
            g.write<uint16_t>(player+0x18,5);
        }
        return stop(speed()==0);
    }
    // Multiplication also leaves HI/LO live across the next guest call.
    int multiply(int x, int y) {
        const auto value=int64_t(x)*y;
        c->lo=int32_t(value);
        c->hi=int32_t(value>>32);
        return int32_t(value);
    }
    void decaySpeed(int percent) {
        const auto scaled=int32_t(uint32_t(speed())*percent);
        multiply(0x51EB851F,scaled); // signed divide by 100
        set(v1,uint32_t(scaled)>>31);
        g.write<int32_t>(player+0x1C,set(v0,scaled/100));
    }
    Result finishAfterMovement(int moveSite) {
        set(a0,player);
        STEP(call(0x930240,moveSite));
        set(a0,actor());
        STEP(call(0x207D10,moveSite+8));
        if (!g.reg64(v0)) return stop(0);
        return g.continueInOriginal(moveSite+16);
    }
    // Four clips keep rotating in the mirrored direction until the end
    // of the step. Their end reactions differ, so use their own return PCs.
    Result rotatingStop(int id) {
        const bool mirrored=set(a1,g.read<uint8_t>(actor()+0x2D))!=0;
        const int step=g.read<uint16_t>(player+0x38);
        if (id==188 || id==192) {
            set(v1,-1); set(a0,1);
            if (mirrored) SET_GPR_VEC(c,a0,g.reg128(v1));
        } else {
            set(a0,-1);
            if (mirrored) SET_GPR_VEC(c,v0,g.reg128(a0));
        }
        const int delta=set(v1,uint16_t(multiply(step,mirrored ? -1 : 1)));
        g.write<uint16_t>(player+0x26,set(v0,facing()+delta));
        return finishAfterMovement(id==188 ? 0x979A34 : id==192 ? 0x979A78 :
                                   id==191 ? 0x97975C : 0x979614);
    }
    Result footPlant() {
        const int goal=g.read<uint16_t>(player+0x34);
        const int step=set(s0,g.read<uint16_t>(player+0x38));
        set(v0,1);
        STEP(angle(0x979668,facing(),goal,false));
        const int error=set(v0,uint16_t(word(v0)));
        if (set(at,step<error)) {
            const bool mirrored=set(a0,g.read<uint8_t>(actor()+0x2D))!=0;
            set(v1,1); set(v0,-1);
            if (mirrored) SET_GPR_VEC(c,v1,g.reg128(v0));
            const int delta=set(v1,uint16_t(multiply(step,mirrored ? -1 : 1)));
            g.write<uint16_t>(player+0x26,set(v0,facing()-delta));
        } else {
            g.write<uint16_t>(player+0x26,set(v0,goal));
            STEP(back(0x979C28,0x9796A8));
        }
        set(a0,actor()); STEP(call(0x207D10,0x9796A8));
        if (g.reg64(v0)) {
            set(a0,actor()); STEP(call(0x208610,0x9796B8));
        } else {
            set(a0,player); STEP(call(0x930240,0x9796C8));
        }
        return stop(0);
    }
    Result coast(int id) {
        const bool phased=id==708;
        if (phased) {
            c->f[1]=g.read<float>(actor()+0x38);
            auto byFrame=[&](float limit) {
                c->f[0]=limit;
                bool within=FPU_C_OLE_S(c->f[1],limit);
                c->fcr31=within ? c->fcr31|0x800000 : c->fcr31&~0x800000;
                return within;
            };
            const bool first=byFrame(6.f);
            const bool middle=!first && byFrame(19.f);
            decaySpeed(first ? 95 : 90);
            set(a0,speed()); set(a1,first ? 2304 : middle ? 1536 : 1024);
            STEP(call(0xA1FE80,first ? 0x97A310 : middle ? 0x9799A0 : 0x9799EC));
            g.write<int32_t>(player+0x1C,word(v0));
            if (first) STEP(back(0x97A318,0x9799F8));
        } else {
            set(a1,915);
            set(a0,uint32_t(speed())*15);
            decaySpeed(90);
        }
        const int endSite=phased ? 0x9799F8 : 0x979818;
        set(a0,actor()); STEP(call(0x207D10,endSite));
        if (!g.reg64(v0)) return stop(0);
        return g.continueInOriginal(endSite+8);
    }
    Result followHeading(int id) {
        const int step=g.read<uint16_t>(player+0x38);
        set(v0,1);
        set(a0,g.read<uint16_t>(player+0x34)); set(a1,facing()); set(a2,step);
        if (id==913) {
            set(a3,4096); STEP(call(0x9B3100,0x979838));
        } else STEP(call(0x9B32D0,0x979638));
        g.write<uint16_t>(player+0x26,word(v0));
        return finishAfterMovement(id==913 ? 0x979844 : 0x979644);
    }
    Result alignTravel() {
        set(a1,704);
        g.write<uint16_t>(player+0x28,set(v1,facing()));
        set(v0,actor());
        c->f[0]=80.f; c->f[1]=g.read<float>(actor()+0x38);
        if (FPU_C_OLT_S(c->f[1],80.f)) c->fcr31|=0x800000;
        else {
            c->fcr31&=~0x800000;
            wantSpeed(set(v0,g.read<uint16_t>(g.read<uint32_t>(actor()+4)+10)));
            STEP(back(0x979C34,0x9796FC));
        }
        return finishAfterMovement(0x9796FC);
    }
    Result stopRun() {
        if (!enter(80,4)) return Result::Declined;
        wide(s3,g.reg64(a0)); wide(s2,g.reg64(a1));
        STEP(selectIdle(false));
        set(s0,g.reg64(s2) ? 8 : 4);
        g.write<uint16_t>(player+0x42,travel());
        set(a0,actor());
        const int id=set(v1,clip());
        set(v0,id);
        switch (id) {
        case 188: case 192: case 191: case 910: return rotatingStop(id);
        case 107: return footPlant();
        case 704: return alignTravel();
        case 708: case 915: return coast(id);
        case 911: case 913: return followHeading(id);
        case 1: case 276: case 182: case 200: case 19: case 193: {
            bool fixed=id==1 || id==276;
            int site=id==1 ? 0x979868 : id==276 ? 0x979898 : id==182 ? 0x979780 :
                     id==200 ? 0x979A9C : 0x9797B4;
            if (id==182 || id==19 || id==193) set(v0,1);
            set(a0,g.read<uint16_t>(player+0x34)); set(a1,facing());
            set(a2,fixed ? 4096 : g.read<uint16_t>(player+0x38));
            STEP(call(fixed ? 0x9B3220 : 0x9B32D0,site));
            g.write<uint16_t>(player+0x26,word(v0));
            set(a0,player); STEP(call(0x930240,site+12));
            set(a0,actor()); STEP(call(0x207D10,site+20));
            if (!g.reg64(v0)) return stop(0);
            return g.continueInOriginal(site+28);
        }
        case 2: case 296: case 294: case 287: case 696: case 706:
        case 707: case 709: case 36: {
            int site=id==2 ? 0x979AC8 : id==696 ? 0x97971C : id==706 ? 0x9798C4 :
                     id==707 ? 0x979910 : id==709 || id==36 ? 0x9798F0 : 0x9795D4;
            if (id==696) { set(v0,1); set(a1,696); }
            if (site==0x9795D4) set(a1,910);
            set(a0,player);
            STEP(call(id==706 || id==707 || id==709 || id==36 ? 0x937180 : 0x930240,site));
            return g.continueInOriginal(site+8);
        }
        case 898: case 899: case 897: case 447: case 0: case 274:
            set(a1,910);
            return idle();
        case 908:
            STEP(request(0x979548,word(s1),0)); STEP(commit(0x979554,word(s0)));
            hold(0x5926E0); return stop(1);
        default:
            set(v0,908);
            STEP(request(0x979570,word(s1),0)); STEP(commit(0x97957C,word(s0)));
            return idle();
        }
    }
};

// Select the idle clip for a directed stop. Preserve the current frame for
// fixed poses and finish jogs with a six-frame commit and a lock at +3F.
Result stopTowardHeading(Guest &g)
{
    return FreeMovement(g).directedExit();
}

// Brake into the flow-dependent idle clip. A timed restart sets substate 5
// and derives its delay (+62) from the player's level at +201.
Result stopFreeRun(Guest &g)
{
    return FreeMovement(g).stopRun();
}


// Start free movement. A1 is the reference direction, A2 the desired
// heading, A3 the angular separation and T0 the mode passed on to AB5840.
struct StartFreeRun : Motion {
    using Motion::Motion;
    uint64_t aim;
    int error;
    int command() const { return g.read<int32_t>(player+0x90); }
    void substate(int value) { g.write<uint16_t>(player+0x18,value); }
    Result done() { return leave(112,6,0x97C47C); }
    Result jog() {
        substate(set(a0,32));
        g.write<uint8_t>(player+0x62,set(v1,g.read<uint8_t>(0x5926EC)));
        return done();
    }
    Result pivot() {
        STEP(request(0x97C234,3,0)); STEP(commit(0x97C240,6));
        set(a0,player); wide(a1,aim); STEP(call(0xB046A0,0x97C24C));
        runHeading(aim);
        bool mirrored=uint16_t(aim-g.reg64(s5))<=0x8000;
        mirror(mirrored);
        set(a0,-1); set(a1,1); set(a2,1); set(a3,mirrored);
        if (mirrored) SET_GPR_VEC(c,a1,g.reg128(a0));
        int delta=g.read<uint16_t>(player+0x38)*word(a1);
        c->lo=delta; c->hi=delta<0 ? -1 : 0;
        set(a0,uint16_t(delta));
        g.write<uint16_t>(player+0x26,set(v1,facing()-word(a0)));
        substate(1);
        return done();
    }
    // A six-frame run start and the common "no turn queued" marker.
    Result startStride(bool running) {
        set(v0,actor()); set(a0,player); wide(a1,aim);
        if (running) {
            set(t1,facing()); set(t0,uint16_t(aim)-facing()); set(a3,uint16_t(word(t0)));
            mirror(set(a2,word(a3)<=0x8000));
            set(v1,0x40C00000); g.write(actor()+0x38,6.f);
        } else {
            set(t0,facing()); set(a3,uint16_t(aim)-facing()); set(a2,uint16_t(word(a3)));
            mirror(set(v1,word(a2)<=0x8000));
        }
        STEP(call(0xB046A0,running ? 0x97C1DC : 0x97BE64));
        if (running) wantSpeed(set(v0,command()));
        else { wantSpeed(set(v1,command())); substate(set(v0,1)); }
        STEP(commit(running ? 0x97C1F0 : 0x97BE80,6));
        if (running) substate(set(a0,1));
        g.write<uint16_t>(player+0x3A,set(v1,255));
        return done();
    }
    Result changeStride() {
        STEP(angle(0x97BFA0,travel(),aim,false));
        if (!set(v1,uint16_t(word(v0))<24576) && set(a0,g.read<uint8_t>(player+0x16))==set(v1,7)) {
            substate(set(v1,10));
            return done();
        }
        set(s1,uint16_t(aim)); set(a2,word(s1)-facing());
        mirror(uint16_t(word(a2))<=0x8000); runHeading(aim);
        set(v1,12*agility()); set(v0,4864-word(v1));
        const bool fast=set(at,word(v0)<command());
        STEP(request(fast ? 0x97C328 : 0x97C314,fast ? 367 : 105,0));
        set(a1,word(s1)-facing()); set(a0,uint16_t(word(a1)));
        mirror(set(v1,word(a0)<=0x8000));
        bool stop=set(at,set(v0,speed())<=1024);
        if (!stop) {
            STEP(angle(0x97C3A0,travel(),aim));
            stop=!set(at,word(v0)<=32);
            if (stop) STEP(back(0x97C3B0,0x97C364));
            else {
                set(v0,actor()); set(v1,0x40C00000); g.write(actor()+0x38,6.f);
                STEP(back(0x97C3C0,0x97C36C));
            }
        }
        if (stop) {
            g.write<uint16_t>(player+0x28,aim);
            g.write<int32_t>(player+0x1C,0);
        }
        set(a0,player); wide(a1,aim); STEP(call(0xB046A0,0x97C370));
        wantSpeed(set(v1,command())); substate(set(v0,1));
        STEP(commit(0x97C38C,6));
        g.write<uint16_t>(player+0x3A,set(v1,255)); STEP(back(0x97C398,0x97C20C));
        return done();
    }
    Result fromStandstill() {
        set(v0,error);
        bool small=set(at,error<=4096);
        if (small || set(at,error<=8192)) {
            set(v1,3*agility()); set(a1,12*agility());
            bool gentle=set(at,speed()<set(v0,6400-word(a1)));
            if (gentle) {
                set(v1,command());
                gentle=!set(at,set(v0,4864-word(a1))<word(v1));
            }
            if (small) {
                if (gentle) {
                    STEP(request(0x97C418,696,0)); substate(set(v0,23));
                    STEP(back(0x97C424,0x97C0F4));
                } else {
                    STEP(request(0x97C430,704,0)); set(a0,actor());
                    STEP(back(0x97C438,0x97C0F8));
                }
            } else if (gentle) {
                STEP(request(0x97C094,191,0));
                set(v1,actor()); mirror(set(a0,uint16_t(aim-g.reg64(s5))<=0x8000));
                substate(set(v0,23));
            } else {
                STEP(request(0x97C3CC,182,0)); set(a2,facing());
                STEP(back(0x97C3D4,0x97C0D0));
            }
        } else {
            set(a2,command()); set(v1,12*agility()); set(v0,4864-word(v1));
            bool fast=set(at,word(v0)<command());
            STEP(request(fast ? 0x97C044 : 0x97C034,fast ? 104 : 105,0));
            wantSpeed(set(v0,command()));
        }
        if (!small) {
            set(a2,facing()); set(a1,uint16_t(aim)-facing()); set(a0,uint16_t(word(a1))); set(v0,actor());
            mirror(set(v1,word(a0)<=0x8000));
        }
        STEP(commit(0x97C0F8,4));
        if (set(v0,g.read<uint16_t>(player+0x18))==word(s1)) substate(set(v0,1));
        set(a0,player); wide(a1,aim); STEP(call(0xB046A0,0x97C118));
        runHeading(aim);
        return done();
    }
    Result start() {
        if (!enter(112,6)) return Result::Declined;
        wide(s0,g.reg64(a0)); wide(s5,g.reg64(a1)); wide(s4,g.reg64(a2));
        wide(s3,g.reg64(a3)); wide(s2,g.reg64(t0));
        aim=g.reg64(s4); error=uint16_t(word(s3));
        STEP(angle(0x97BD98,aim,facing()));
        if (!set(at,set(v1,word(v0))<96)) {
            STEP(angle(0x97C214,aim,travel()));
            if (set(at,set(v1,word(v0))<49)) return pivot();
            STEP(back(0x97C224,0x97BDB0));
        }
        set(a0,actor()); set(a1,clip());
        switch (clip()) {
        case 277: case 281: case 279: return jog();
        case 913: case 1: case 2: case 290: case 296: case 283:
            set(v1,279); set(v0,clip());
            STEP(request(0x97BE30,104,0));
            return startStride(false);
        }
        set(v1,279); set(v0,283);
        STEP(angle(0x97BEAC,g.reg64(s5),aim,false));
        if (!set(v1,uint16_t(word(v0))<24576) && !set(at,set(v1,error)<=24576) &&
            set(at,set(v1,speed())<1024) && set(a0,g.read<uint8_t>(player+0x16))==set(v1,7)) {
            STEP(request(0x97BEFC,2,0)); substate(set(v1,48));
            runHeading(aim); g.write<uint16_t>(player+0x28,aim);
            return done();
        }
        set(a0,actor()); set(a1,clip());
        switch (clip()) {
        case 1: case 2: substate(set(v1,10)); return done();
        case 287: case 294: case 193: case 276: set(v1,clip()); return changeStride();
        case 447: case 0: return jog();
        }
        set(v1,447); set(a2,speed());
        bool slow=set(at,speed()<=1024);
        set(s1,g.read<uint16_t>(player+0x18));
        if (slow) return fromStandstill();
        if (!set(v0,error<7680)) {
            STEP(angle(0x97C13C,travel(),aim));
            if (set(at,word(v0)<25)) {
                runHeading(aim); set(v1,12*agility()); set(v0,4864-word(v1));
                bool fast=set(at,word(v0)<command());
                STEP(request(fast ? 0x97C19C : 0x97C188,fast ? 104 : 105,0));
                return startStride(true);
            }
        }
        substate(set(v0,1)); set(a0,player); wide(a1,aim);
        wide(a2,g.reg64(s5)); wide(a3,g.reg64(s2)); set(t0,command());
        STEP(call(0xAB5840,0x97C458));
        return done();
    }
};

// Choose a standing start, pivot, jog or running change of direction. The
// command speed at +90 and agility at +5C split the 104/105 and 367 clips.
Result startFreeRun(Guest &g)
{
    return StartFreeRun(g).start();
}

// Extended sequences (motion ID >= 1434). The mapped ID selects up to
// three fixed turn windows. Sequence-specific events remain in the guest.
// The order column is implicit: each ID's position is also the point at
// which the guest's comparisons stop changing scratch and saved registers.
struct SequenceRule {
    uint16_t id;
    int16_t window; // index, or one of the dispositions below
};
constexpr int straight=-1, scripted=-2, noMovement=-3;
constexpr SequenceRule sequences[]={
    {33,0}, {32,1}, {242,2}, {241,straight}, {240,3}, {125,4}, {128,5},
    {239,6}, {238,straight}, {114,7}, {52,8}, {50,9}, {51,11}, {49,12},
    {55,13}, {54,15}, {113,16}, {48,17}, {53,19}, {340,straight}, {339,21},
    {338,straight}, {337,22}, {127,straight}, {345,25}, {344,26}, {343,27}, {126,28},
    {129,29}, {70,30}, {132,31}, {110,32}, {208,straight}, {207,33}, {131,34},
    {130,straight}, {71,35}, {109,36}, {69,37}, {108,38}, {68,39}, {465,40},
    {217,41}, {216,42}, {215,43}, {218,straight}, {219,44}, {205,45}, {124,46},
    {123,47}, {115,straight}, {968,48}, {967,49}, {966,straight}, {965,50}, {964,51},
    {963,straight}, {962,straight}, {961,52}, {960,53}, {157,straight}, {156,straight}, {121,straight},
    {118,54}, {160,straight}, {159,55}, {158,56}, {119,straight}, {161,straight}, {162,straight},
    {163,straight}, {120,straight}, {155,straight}, {211,58}, {210,59}, {209,60}, {111,61},
    {969,straight}, {970,straight}, {213,63}, {212,64}, {206,65}, {214,66}, {122,67},
    {59,68}, {58,69}, {57,71}, {56,73}, {63,75}, {62,76}, {61,77},
    {60,78}, {136,straight}, {134,scripted}, {135,scripted}, {133,scripted}, {117,straight}, {116,straight},
    {112,straight}, {154,straight}, {153,straight}, {151,straight}, {150,straight}, {149,straight}, {152,straight},
    {428,straight}, {427,straight}, {426,straight}, {425,straight}, {424,straight}, {423,straight}, {422,straight},
    {421,straight}, {420,straight}, {419,straight}, {231,79}, {230,80}, {233,81}, {232,82},
    {225,straight}, {224,straight}, {235,straight}, {234,straight}, {237,straight}, {236,straight}, {227,straight},
    {226,straight}, {229,straight}, {228,straight}, {223,straight}, {222,straight}, {221,straight}, {220,straight},
    {404,83}, {107,straight}, {106,straight}, {577,straight}, {576,straight}, {575,straight}, {574,straight},
    {573,straight}, {571,straight}, {570,straight}, {663,straight}, {664,straight}, {661,straight}, {662,straight},
    {569,straight}, {568,straight}, {567,straight}, {566,straight}, {565,straight}, {564,straight}, {563,straight},
    {562,straight}, {561,straight}, {560,straight}, {559,straight}, {558,straight}, {557,straight}, {658,straight},
    {657,straight}, {656,straight}, {538,straight}, {537,straight}, {556,straight}, {555,straight}, {554,straight},
    {547,straight}, {546,straight}, {544,straight}, {543,straight}, {542,straight}, {541,straight}, {540,straight},
    {539,straight}, {536,straight}, {518,84}, {517,straight}, {515,straight}, {514,straight}, {529,85},
    {535,86}, {534,87}, {533,88}, {532,89}, {531,90}, {530,91}, {528,92},
    {527,93}, {526,94}, {525,95}, {513,straight}, {512,straight}, {511,straight}, {659,straight},
    {501,straight}, {500,straight}, {499,straight}, {498,straight}, {497,straight}, {496,straight}, {495,straight},
    {660,straight}, {655,straight}, {654,straight}, {653,straight}, {488,straight}, {487,straight}, {493,straight},
    {491,straight}, {489,straight}, {494,straight}, {492,straight}, {490,straight}, {464,straight}, {462,straight},
    {463,straight}, {680,straight}, {679,straight}, {677,straight}, {678,straight}, {676,straight}, {675,straight},
    {602,noMovement}, {698,straight}, {695,straight}, {696,straight}, {697,straight}, {482,96}, {481,straight},
    {474,97}, {473,straight}, {486,98}, {484,99}, {479,100}, {477,101}, {475,102},
    {471,103}, {480,straight}, {485,104}, {483,105}, {478,106}, {476,107}, {472,108},
    {470,109}, {652,straight}, {651,straight}, {650,straight}, {594,110}, {593,111}, {592,straight},
    {601,straight}, {600,straight}, {599,straight}, {598,straight}, {597,straight}, {596,straight}, {595,straight},
    {589,112}, {591,114}, {590,116}, {588,118}, {587,120}, {586,122}, {585,124},
    {582,straight}, {581,straight}, {583,straight}, {580,straight}, {579,straight}, {584,straight}, {510,126},
    {509,127}, {508,straight}, {507,128}, {506,straight}, {505,129}, {504,130}, {503,131},
    {502,straight}, {681,straight}, {668,straight}, {667,straight}, {639,straight}, {637,straight}, {636,straight},
    {632,straight}, {631,scripted}, {630,scripted}, {629,132}, {607,scripted}, {606,scripted}, {605,133},
    {628,scripted}, {627,straight}, {626,scripted}, {625,scripted}, {624,straight}, {623,scripted}, {622,scripted},
    {621,134}, {670,scripted}, {669,135}, {604,scripted}, {603,136}, {666,137}, {665,138},
    {674,scripted}, {673,139}, {672,140}, {671,141}, {4,scripted}, {3,142}, {6,scripted},
    {5,straight}, {8,scripted}, {7,straight}, {97,scripted}, {96,straight}, {99,scripted}, {98,straight},
    {95,scripted}, {94,143}, {85,scripted}, {84,144}, {86,scripted}, {83,straight}, {88,scripted},
    {87,straight}, {649,145}, {646,scripted}, {645,scripted}, {644,straight}, {648,scripted}, {647,straight},
    {643,scripted}, {642,146}, {638,straight}, {641,scripted}, {640,straight}, {635,scripted}, {634,scripted},
    {633,straight}, {620,scripted}, {619,scripted}, {618,147}, {617,scripted}, {616,scripted}, {615,straight},
    {614,scripted}, {613,scripted}, {612,straight}, {688,straight}, {691,scripted}, {690,scripted}, {689,straight},
    {694,scripted}, {693,scripted}, {692,straight}, {685,scripted}, {684,scripted}, {683,straight}, {687,scripted},
    {686,scripted}, {682,straight}, {709,scripted}, {706,straight}, {705,scripted}, {699,148}, {702,straight},
    {701,scripted}, {700,straight}, {704,scripted}, {703,straight}, {708,scripted}, {707,straight}, {713,scripted},
    {712,149}, {711,scripted}, {710,straight}, {717,scripted}, {716,straight}, {715,scripted}, {714,straight},
    {611,150}, {610,152}, {609,153}, {608,154}, {436,155}, {435,157}, {432,159},
    {438,straight}, {437,straight}, {434,straight}, {433,straight}, {431,straight}, {430,straight}, {271,scripted},
    {270,160}, {269,scripted}, {268,161}, {469,straight}, {467,straight}, {460,straight}, {459,straight},
    {458,straight}, {429,straight}, {418,straight}, {405,straight}, {403,straight}, {356,straight}, {354,straight},
    {353,straight}, {352,straight}, {272,straight}, {267,straight}, {251,straight}, {249,straight}, {248,straight},
    {247,straight}, {146,straight}, {137,straight}, {105,straight}, {46,straight}, {45,straight}, {44,straight},
    {43,straight}, {38,straight}, {34,straight}, {26,straight}, {2,straight}, {457,scripted}, {456,162},
    {455,163}, {9,164}, {179,scripted}, {178,scripted}, {177,scripted}, {176,scripted}, {175,165},
    {204,scripted}, {203,scripted}, {202,scripted}, {201,scripted}, {200,straight}, {142,scripted}, {141,scripted},
    {140,166}, {199,scripted}, {198,scripted}, {197,scripted}, {196,scripted}, {195,167}, {189,scripted},
    {188,scripted}, {187,scripted}, {186,scripted}, {185,168}, {184,scripted}, {183,scripted}, {182,scripted},
    {181,scripted}, {180,169}, {174,scripted}, {173,scripted}, {172,scripted}, {171,scripted}, {170,scripted},
    {169,scripted}, {168,171}, {194,scripted}, {193,scripted}, {192,scripted}, {191,scripted}, {190,172},
    {466,straight}, {355,straight}, {349,straight}, {440,173}, {260,174}, {258,175}, {256,scripted},
    {255,176}, {82,177}, {74,178}, {73,179}, {64,180}, {42,scripted}, {37,scripted},
    {36,straight}, {35,straight}, {412,scripted}, {410,scripted}, {416,scripted}, {414,scripted}, {417,scripted},
    {411,straight}, {409,straight}, {415,straight}, {413,straight}, {408,straight}, {28,181}, {139,182},
    {138,183}, {454,scripted}, {266,scripted}, {164,184}, {148,scripted}, {147,185}, {351,186},
    {30,187}, {29,188}, {450,189}, {14,scripted}, {393,190}, {89,191}, {18,192},
    {17,194}, {16,195}, {72,196}, {453,197}, {81,198}, {25,scripted}, {24,scripted},
    {23,scripted}, {22,200}, {21,201}, {265,scripted}, {264,scripted}, {263,scripted}, {262,203},
    {261,204}, {104,scripted}, {103,scripted}, {102,scripted}, {101,205}, {100,206}, {15,207},
    {41,208}, {254,scripted}, {402,straight}, {401,209}, {93,210}, {92,scripted}, {91,211},
    {90,212}, {13,scripted}, {12,scripted}, {11,scripted}, {10,213}, {400,straight}, {166,scripted},
    {165,straight}, {468,214}, {47,215}, {350,216}, {439,217}, {253,scripted}, {252,218},
    {1,scripted}, {0,219}, {67,scripted}, {66,straight}, {65,scripted}, {399,scripted}, {397,scripted},
    {395,scripted}, {398,straight}, {396,straight}, {394,straight}, {385,221}, {384,222}, {387,223},
    {386,224}, {383,scripted}, {380,scripted}, {379,225}, {382,scripted}, {381,226}, {378,straight},
    {365,227}, {364,228}, {367,229}, {366,230}, {363,scripted}, {360,scripted}, {359,231},
    {362,scripted}, {361,232}, {358,straight}, {376,233}, {377,234}, {374,235}, {375,236},
    {373,scripted}, {371,237}, {372,scripted}, {369,238}, {370,scripted}, {368,239}, {390,scripted},
    {389,240}, {80,scripted}, {79,241}, {78,scripted}, {77,242}, {76,243}, {452,straight},
    {250,straight}, {167,straight}, {31,straight}, {27,straight}, {336,straight}, {335,straight}, {334,straight},
    {333,straight}, {332,straight}, {331,straight}, {330,straight}, {329,straight}, {328,straight}, {327,straight},
    {325,244}, {326,straight}, {324,straight}, {323,straight}, {322,straight}, {321,straight}, {320,straight},
    {319,straight}, {318,straight}, {245,245}, {243,247}, {317,248}, {316,250}, {315,251},
    {314,253}, {313,254}, {312,straight}, {311,straight}, {310,straight}, {309,255}, {308,256},
    {246,straight}, {244,257}, {75,259}, {307,260}, {306,straight}, {305,261}, {304,262},
    {303,263}, {342,straight}, {341,straight}, {20,264}, {19,265}, {406,straight}, {857,straight},
    {809,straight}, {859,straight}, {822,straight}, {346,straight}, {348,straight}, {347,straight}, {407,straight},
    {451,straight}, {145,straight}, {144,straight}, {143,straight},
};
struct ComparisonRun { uint16_t first; int reg; };
constexpr ComparisonRun footprint[]={
    {0,v1}, {1,s5}, {2,v1}, {4,s4}, {5,v1}, {8,a3}, {9,a1}, {10,s3}, {11,v1},
    {17,t9}, {18,v1}, {32,a0}, {33,v1}, {39,t8}, {40,t7}, {41,v1}, {43,t6}, {44,v1},
    {48,t5}, {49,a3}, {50,v1}, {61,s6}, {62,v1}, {64,t4}, {65,v1}, {71,t3}, {72,v1},
    {91,t2}, {92,v1}, {93,a1}, {94,v1}, {95,a2}, {97,t0}, {98,a2}, {102,a3}, {103,a2},
    {113,s7}, {114,a2}, {124,fp}, {125,a2}, {204,t1}, {260,a1}, {311,t1}, {441,a2}, {446,t1},
    {459,a1}, {463,t1}, {464,a1}, {467,t0}, {484,a3}, {486,t0}, {489,a3}, {490,t0}, {491,a3},
    {502,fp}, {503,a3}, {505,a0}, {506,s7}, {507,a0}, {521,s6}, {533,s7}, {534,s6}, {546,v1},
    {547,s6}, {559,s4}, {561,0}, {562,s4}, {563,s6}, {564,s4}, {565,t4}, {569,s4}, {570,t4},
    {576,s6}, {577,t4}, {589,a0}, {592,t4}, {602,a0}, {639,v1},
};

struct TurnWindow {
    uint16_t first, last;
    int16_t angle;
    uint32_t site;
    bool again;
};
constexpr int mirrored=32767; // B340A0 takes the window alone
constexpr TurnWindow turns[]={
    {68, 196, 180, 0xB30EA4, false},  // 33
    {56, 168, -180, 0xB30E7C, false},  // 32
    {88, 116, 90, 0xB30E54, false},  // 242
    {24, 56, 75, 0xB30E2C, false},  // 240
    {96, 148, 90, 0xB30E04, false},  // 125
    {108, 148, 56, 0xB30DDC, false},  // 128
    {224, 252, 29, 0xB30DB4, false},  // 239
    {176, 264, -180, 0xB30D8C, false},  // 114
    {300, 356, 133, 0xB30D64, false},  // 52
    {88, 128, 145, 0xB30D18, true},  // 50
    {312, 348, 72, 0xB30D3C, false},  // 50
    {320, 376, -118, 0xB30CF0, false},  // 51
    {360, 428, 238, 0xB30CC8, false},  // 49
    {16, 44, -70, 0xB30C80, true},  // 55
    {264, 356, -152, 0xB30CA4, false},  // 55
    {328, 360, 38, 0xB30C58, false},  // 54
    {216, 292, 138, 0xB30C30, false},  // 113
    {116, 156, -55, 0xB30BE4, true},  // 48
    {260, 364, 145, 0xB30C08, false},  // 48
    {136, 172, -60, 0xB30B98, true},  // 53
    {272, 352, 180, 0xB30BBC, false},  // 53
    {120, 212, 140, 0xB30B70, false},  // 339
    {32, 80, -80, 0xB30B00, true},  // 337
    {188, 240, 105, 0xB30B24, true},  // 337
    {264, 336, -105, 0xB30B48, false},  // 337
    {48, 80, -90, 0xB30AD8, false},  // 345
    {48, 100, -90, 0xB30AB0, false},  // 344
    {52, 112, 40, 0xB30A88, false},  // 343
    {84, 140, -180, 0xB30A60, false},  // 126
    {228, 300, -135, 0xB30A38, false},  // 129
    {172, 212, 45, 0xB30A10, false},  // 70
    {0, 44, 90, 0xB309E8, false},  // 132
    {140, 200, -90, 0xB309C0, false},  // 110
    {156, 196, 43, 0xB30998, false},  // 207
    {184, 236, -73, 0xB30970, false},  // 131
    {108, 164, 39, 0xB30948, false},  // 71
    {84, 156, 135, 0xB30920, false},  // 109
    {52, 108, -90, 0xB308F8, false},  // 69
    {168, 208, 122, 0xB308D0, false},  // 108
    {148, 192, -90, 0xB308A8, false},  // 68
    {140, 200, 135, 0xB30880, false},  // 465
    {88, 192, -83, 0xB30858, false},  // 217
    {80, 144, -60, 0xB30830, false},  // 216
    {48, 212, -235, 0xB30808, false},  // 215
    {136, 200, mirrored, 0xB307E0, false},  // 219
    {156, 212, mirrored, 0xB307BC, false},  // 205
    {176, 224, 150, 0xB30798, false},  // 124
    {52, 116, 90, 0xB30770, false},  // 123
    {204, 316, -145, 0xB30748, false},  // 968
    {232, 348, 215, 0xB30720, false},  // 967
    {360, 400, -40, 0xB306F8, false},  // 965
    {180, 240, 45, 0xB306D0, false},  // 964
    {104, 160, -75, 0xB306A8, false},  // 961
    {360, 400, -40, 0xB30680, false},  // 960
    {36, 124, 190, 0xB30658, false},  // 118
    {76, 156, -97, 0xB30630, false},  // 159
    {200, 336, 92, 0xB305E4, true},  // 158
    {388, 472, 170, 0xB30608, false},  // 158
    {160, 256, -117, 0xB305BC, false},  // 211
    {36, 168, 123, 0xB30594, false},  // 210
    {204, 244, 38, 0xB30570, false},  // 209
    {0, 48, 90, 0xB30524, true},  // 111
    {196, 304, 123, 0xB30548, false},  // 111
    {144, 236, mirrored, 0xB304FC, false},  // 213
    {56, 124, mirrored, 0xB304D8, false},  // 212
    {114, 202, mirrored, 0xB304B4, false},  // 206
    {112, 168, -147, 0xB30494, false},  // 214
    {68, 152, 90, 0xB3046C, false},  // 122
    {240, 276, 41, 0xB30444, false},  // 59
    {0, 76, 164, 0xB303F8, true},  // 58
    {288, 352, -132, 0xB3041C, false},  // 58
    {40, 120, 38, 0xB303AC, true},  // 57
    {208, 256, 55, 0xB303D0, false},  // 57
    {16, 100, 180, 0xB30360, true},  // 56
    {252, 288, 32, 0xB30384, false},  // 56
    {212, 248, 140, 0xB30338, false},  // 63
    {216, 276, 40, 0xB30310, false},  // 62
    {180, 264, 153, 0xB302E8, false},  // 61
    {0, 72, -180, 0xB302C0, false},  // 60
    {280, 336, -166, 0xB301B0, false},  // 231
    {160, 208, 90, 0xB30188, false},  // 230
    {164, 288, -202, 0xB30160, false},  // 233
    {156, 188, 60, 0xB30138, false},  // 232
    {534, 620, 180, 0xB30110, false},  // 404
    {16, 100, -90, 0xB300E8, false},  // 518
    {180, 280, -90, 0xB300C0, false},  // 529
    {120, 276, -150, 0xB30098, false},  // 535
    {120, 276, -150, 0xB30098, false},  // 534
    {120, 276, -150, 0xB30098, false},  // 533
    {120, 276, -150, 0xB30098, false},  // 532
    {120, 276, -150, 0xB30098, false},  // 531
    {120, 276, -150, 0xB30098, false},  // 530
    {120, 276, -150, 0xB30098, false},  // 528
    {120, 276, -150, 0xB30098, false},  // 527
    {120, 276, -150, 0xB30098, false},  // 526
    {120, 276, -150, 0xB30098, false},  // 525
    {30, 70, -90, 0xB30070, false},  // 482
    {420, 460, 18, 0xB30048, false},  // 474
    {120, 160, -90, 0xB30020, false},  // 486
    {120, 160, -90, 0xB30020, false},  // 484
    {120, 160, -90, 0xB30020, false},  // 479
    {120, 160, -90, 0xB30020, false},  // 477
    {120, 160, -90, 0xB30020, false},  // 475
    {120, 160, -90, 0xB30020, false},  // 471
    {86, 120, -45, 0xB2FFF8, false},  // 485
    {86, 120, -45, 0xB2FFF8, false},  // 483
    {86, 120, -45, 0xB2FFF8, false},  // 478
    {86, 120, -45, 0xB2FFF8, false},  // 476
    {86, 120, -45, 0xB2FFF8, false},  // 472
    {86, 120, -45, 0xB2FFF8, false},  // 470
    {140, 184, 25, 0xB2FFD0, false},  // 594
    {830, 912, -25, 0xB2FFA8, false},  // 593
    {134, 216, 90, 0xB2FF5C, true},  // 589
    {728, 840, -180, 0xB2FF80, false},  // 589
    {134, 216, 90, 0xB2FF14, true},  // 591
    {728, 840, -180, 0xB2FF38, false},  // 591
    {134, 216, 90, 0xB2FF14, true},  // 590
    {728, 840, -180, 0xB2FF38, false},  // 590
    {134, 216, 90, 0xB2FF14, true},  // 588
    {728, 840, -180, 0xB2FF38, false},  // 588
    {134, 216, 90, 0xB2FF14, true},  // 587
    {728, 840, -180, 0xB2FF38, false},  // 587
    {134, 216, 90, 0xB2FF14, true},  // 586
    {728, 840, -180, 0xB2FF38, false},  // 586
    {134, 216, 90, 0xB2FF14, true},  // 585
    {728, 840, -180, 0xB2FF38, false},  // 585
    {236, 360, -143, 0xB2FEEC, false},  // 510
    {288, 360, 140, 0xB2FEC4, false},  // 509
    {268, 360, 100, 0xB2FE9C, false},  // 507
    {240, 360, -138, 0xB2FE74, false},  // 505
    {296, 360, 125, 0xB2FE4C, false},  // 504
    {280, 360, 88, 0xB2FE24, false},  // 503
    {328, 384, -90, 0xB2FD40, false},  // 629
    {778, 810, 20, 0xB2FCA4, false},  // 605
    {330, 370, -25, 0xB2FB6C, false},  // 621
    {270, 360, 155, 0xB2FB1C, false},  // 669
    {90, 160, 140, 0xB2FAA8, false},  // 603
    {30, 80, -110, 0xB2FA80, false},  // 666
    {20, 40, -135, 0xB2FA58, false},  // 665
    {416, 530, 180, 0xB2F9E4, false},  // 673
    {112, 232, -180, 0xB2F9BC, false},  // 672
    {88, 156, -180, 0xB2F994, false},  // 671
    {68, 244, 240, 0xB2F950, false},  // 3
    {96, 172, -115, 0xB2F89C, false},  // 94
    {40, 116, -115, 0xB2F858, false},  // 84
    {276, 410, 102, 0xB2F7F8, false},  // 649
    {280, 340, 15, 0xB2F760, false},  // 642
    {360, 380, -180, 0xB2F6AC, false},  // 618
    {196, 240, -185, 0xB2F4FC, false},  // 699
    {480, 536, -30, 0xB2F464, false},  // 712
    {100, 160, -90, 0xB2F3C4, true},  // 611
    {300, 380, -125, 0xB2F3E8, false},  // 611
    {120, 180, -55, 0xB2F39C, false},  // 610
    {300, 360, -125, 0xB2F374, false},  // 609
    {260, 300, -115, 0xB2F34C, false},  // 608
    {52, 124, 115, 0xB2F300, true},  // 436
    {308, 416, -115, 0xB2F324, false},  // 436
    {0, 120, 120, 0xB2F2B4, true},  // 435
    {260, 368, -120, 0xB2F2D8, false},  // 435
    {0, 108, 135, 0xB2F28C, false},  // 432
    {28, 72, mirrored, 0xB2F240, false},  // 270
    {48, 108, 153, 0xB2F1AC, false},  // 268
    {408, 476, 135, 0xB2F138, false},  // 456
    {236, 308, 135, 0xB2F110, false},  // 455
    {116, 172, 180, 0xB2F0E8, false},  // 9
    {584, 660, -200, 0xB2F020, false},  // 175
    {240, 270, 90, 0xB2EDEC, false},  // 140
    {484, 556, -180, 0xB2EC94, false},  // 195
    {672, 816, -220, 0xB2EAD0, false},  // 185
    {360, 432, 127, 0xB2E934, true},  // 180
    {472, 516, 38, 0xB2E958, false},  // 180
    {1108, 1160, -225, 0xB2E748, false},  // 168
    {488, 588, 120, 0xB2E5F8, false},  // 190
    {148, 184, 180, 0xB2E5D0, false},  // 440
    {290, 346, mirrored, 0xB2E5A8, false},  // 260
    {204, 296, mirrored, 0xB2E584, false},  // 258
    {268, 368, 150, 0xB2E514, false},  // 255
    {156, 248, mirrored, 0xB2E4F0, false},  // 82
    {196, 252, mirrored, 0xB2E4CC, false},  // 74
    {344, 412, mirrored, 0xB2E4A8, false},  // 73
    {68, 104, 180, 0xB2E484, false},  // 64
    {92, 124, mirrored, 0xB2E2DC, false},  // 28
    {158, 204, mirrored, 0xB2E2B8, false},  // 139
    {176, 208, mirrored, 0xB2E294, false},  // 138
    {56, 100, mirrored, 0xB2E228, false},  // 164
    {206, 266, -135, 0xB2E1B8, false},  // 147
    {254, 326, mirrored, 0xB2E190, false},  // 351
    {24, 84, mirrored, 0xB2E16C, false},  // 30
    {180, 232, mirrored, 0xB2E148, false},  // 29
    {102, 174, 180, 0xB2E124, false},  // 450
    {196, 256, mirrored, 0xB2E0B4, false},  // 393
    {278, 326, mirrored, 0xB2E090, false},  // 89
    {32, 76, 180, 0xB2E048, true},  // 18
    {340, 368, -30, 0xB2E06C, false},  // 18
    {42, 82, 180, 0xB2E020, false},  // 17
    {36, 72, 180, 0xB2DFF8, false},  // 16
    {156, 216, mirrored, 0xB2DFD0, false},  // 72
    {398, 464, mirrored, 0xB2DFAC, false},  // 453
    {106, 152, 80, 0xB2DF68, true},  // 81
    {184, 232, mirrored, 0xB2DF88, false},  // 81
    {4, 36, -45, 0xB2DEEC, false},  // 22
    {40, 72, 180, 0xB2DEA0, true},  // 21
    {644, 708, -35, 0xB2DEC4, false},  // 21
    {96, 138, 135, 0xB2DD94, false},  // 262
    {614, 656, 135, 0xB2DD6C, false},  // 261
    {52, 104, 135, 0xB2DC18, false},  // 101
    {502, 554, 135, 0xB2DBF0, false},  // 100
    {32, 86, 180, 0xB2DBC8, false},  // 15
    {54, 110, 180, 0xB2DBA0, false},  // 41
    {220, 300, mirrored, 0xB2DB30, false},  // 401
    {164, 222, 180, 0xB2DB0C, false},  // 93
    {356, 448, 135, 0xB2DA98, false},  // 91
    {412, 482, mirrored, 0xB2DA70, false},  // 90
    {640, 688, 120, 0xB2D9F8, false},  // 10
    {338, 402, mirrored, 0xB2D988, false},  // 468
    {178, 282, mirrored, 0xB2D964, false},  // 47
    {70, 90, -30, 0xB2D940, false},  // 350
    {62, 128, mirrored, 0xB2D918, false},  // 439
    {220, 270, -30, 0xB2D8A8, false},  // 252
    {28, 64, 180, 0xB2D810, true},  // 0
    {276, 296, -65, 0xB2D834, false},  // 0
    {2, 54, 12, 0xB2D64C, false},  // 385
    {40, 76, -57, 0xB2D624, false},  // 384
    {20, 72, 120, 0xB2D5FC, false},  // 387
    {20, 72, -135, 0xB2D5D4, false},  // 386
    {32, 68, mirrored, 0xB2D54C, false},  // 379
    {20, 52, mirrored, 0xB2D504, false},  // 381
    {8, 62, -140, 0xB2D4E0, false},  // 365
    {24, 72, 138, 0xB2D4B8, false},  // 364
    {100, 124, -35, 0xB2D494, false},  // 367
    {76, 96, 30, 0xB2D46C, false},  // 366
    {40, 100, mirrored, 0xB2D3C0, false},  // 359
    {68, 96, mirrored, 0xB2D378, false},  // 361
    {0, 60, -145, 0xB2D354, false},  // 376
    {60, 104, 125, 0xB2D32C, false},  // 377
    {24, 48, -40, 0xB2D304, false},  // 374
    {26, 54, 40, 0xB2D2DC, false},  // 375
    {32, 52, mirrored, 0xB2D254, false},  // 371
    {0, 40, mirrored, 0xB2D20C, false},  // 369
    {108, 148, -180, 0xB2D1C4, false},  // 368
    {324, 396, mirrored, 0xB2D140, false},  // 389
    {104, 148, -135, 0xB2D100, false},  // 79
    {112, 170, -135, 0xB2D0BC, false},  // 77
    {572, 620, -135, 0xB2D094, false},  // 76
    {28, 84, 90, 0xB2D06C, false},  // 325
    {0, 28, -71, 0xB2D024, true},  // 245
    {36, 48, mirrored, 0xB2D044, false},  // 245
    {32, 52, mirrored, 0xB2CFFC, false},  // 243
    {68, 88, 90, 0xB2CFB4, true},  // 317
    {340, 364, 85, 0xB2CFD8, false},  // 317
    {380, 408, -190, 0xB2CF8C, false},  // 316
    {64, 84, -90, 0xB2CF40, true},  // 315
    {536, 564, -105, 0xB2CF64, false},  // 315
    {60, 104, 180, 0xB2CF18, false},  // 314
    {44, 90, 75, 0xB2CEF0, false},  // 313
    {728, 740, 36, 0xB2CEC8, false},  // 309
    {708, 728, 120, 0xB2CEA0, false},  // 308
    {0, 28, -41, 0xB2CE58, true},  // 244
    {44, 76, mirrored, 0xB2CE78, false},  // 244
    {20, 36, mirrored, 0xB2CE30, false},  // 75
    {496, 536, 140, 0xB2CE0C, false},  // 307
    {136, 176, 125, 0xB2CDE4, false},  // 305
    {556, 600, 138, 0xB2CDBC, false},  // 304
    {496, 532, -40, 0xB2CD98, false},  // 303
    {176, 216, -30, 0xB2CD70, false},  // 20
    {172, 200, -30, 0xB2CD48, false},  // 19
};

// A window chain must start exactly where the previous chain ended.
// Check this before relying on the sentinel in the hot path.
static_assert([] {
    unsigned next=0;
    for (const auto &rule : sequences) {
        if (rule.window<0) {
            if (rule.window!=straight && rule.window!=scripted && rule.window!=noMovement)
                return false;
            continue;
        }
        if (unsigned(rule.window)!=next) return false;
        do {
            if (next>=std::size(turns)) return false;
        } while (turns[next++].again);
    }
    return next==std::size(turns);
}(), "Each fixed turn window belongs to exactly one sequence");

struct ExtendedSequence : Motion {
    using Motion::Motion;
    Result finish() {
        c->f[20]=g.read<float>(g.sp());
        return leave(192,9,0xB31644,16);
    }
    void applyComparisonFootprint(unsigned index) {
        // Only the last assignment of each run survives at a call boundary.
        for (unsigned i=0; i<std::size(footprint) && footprint[i].first<=index; ++i) {
            unsigned last=i+1<std::size(footprint) ? footprint[i+1].first-1 : index;
            if (footprint[i].reg) set(footprint[i].reg,sequences[std::min(last,index)].id);
        }
    }
    Result apply() {
        if (!enter(192,9,16)) return Result::Declined;
        g.write(g.sp(),g.fpr(20));
        wide(s2,g.reg64(a0));
        set(a1,actor()); set(a0,g.read<uint32_t>(actor()+4)); set(v0,bank());
        c->f[0]=g.read<float>(actor()+0x28); c->f[1]=g.read<float>(bank());
        c->f[20]=g.fdiv(c->f[1],c->f[0]);
        int frame=set(s1,ps2::truncToInt(g.read<float>(actor()+0x38)));
        c->f[2]=std::bit_cast<float>(frame);
        auto descriptor=g.reg(a0);
        const int offset=set(v1,g.read<uint16_t>(descriptor+0x1A));
        // Two halfwords per frame in a flagged descriptor. The shared
        // motion bank instead packs two bytes per pair of frames.
        if (offset && set(v0,g.read<uint8_t>(descriptor+13)&1)) {
            auto key=descriptor+offset+4u*frame;
            set(v1,key); set(v0,g.read<uint16_t>(key)); set(s0,g.read<uint16_t>(key+2));
            g.write<uint16_t>(g.sp()+176,word(v0));
        } else {
            set(a0,clip()); STEP(call(0x208330,0xB30F34));
            auto next=set(a0,g.reg(s1)+1);
            auto key=g.reg(v0)+2*(next/2);
            set(v1,key); set(v0,g.read<uint8_t>(key)); set(s0,g.read<uint8_t>(key+1));
            g.write<uint16_t>(g.sp()+176,word(v0));
            STEP(back(0xB30F60,0xB2ADD8));
        }
        set(v0,actor()); set(a0,clip());
        STEP(call(0xBAC710,0xB2ADDC));
        unsigned index=0;
        while (index<std::size(sequences) && sequences[index].id!=g.reg64(v0)) ++index;
        if (index==std::size(sequences)) {
            applyComparisonFootprint(index-1);
            return finish();
        }
        int first=sequences[index].window;
        if (first==scripted) return g.continueInOriginal(0xB2ADE4);
        applyComparisonFootprint(index);
        if (first==noMovement) return finish();
        if (first>=0) {
            for (auto window=turns+first;; ++window) {
                set(a0,player); set(a1,window->first); set(a2,window->last);
                if (window->angle!=mirrored) set(a3,window->angle);
                STEP(call(window->angle==mirrored ? 0xB340A0 : 0xB34000,window->site));
                int delta=set(v1,uint16_t(word(v0)));
                g.write<uint16_t>(player+0x26,set(v0,facing()+delta));
                if (!window->again) break;
            }
        }
        const auto scale=g.read<uint16_t>(g.read<uint32_t>(actor()+4)+10);
        int desired=set(v0,ps2::truncToInt(g.fdiv(ps2::fromInt(scale),g.fpr(20))));
        c->f[0]=std::bit_cast<float>(desired);
        set(a1,g.read<uint16_t>(g.sp()+176)); wide(a2,g.reg64(s0)); set(a0,player);
        wantSpeed(desired);
        STEP(call(0xB341F0,0xB30F24));
        return finish();
    }
};

// Read the extended bank's frame keys, dispatch fixed turns and apply
// movement at the clip's playback rate. Event scripts resume after mapping.
Result extendedSequence(Guest &g)
{
    return ExtendedSequence(g).apply();
}

// Möller–Trumbore test. The guest vector functions also leave VU registers
// and stack data, so keep the two edges, the offset and both cross products
// at their original aligned addresses.
struct RayTriangle : Motion {
    using Motion::Motion;
    bool test(bool condition) {
        c->fcr31=condition ? c->fcr31|0x800000 : c->fcr31&~0x800000;
        return condition;
    }
    bool vector(int fn,int site,uint32_t out,uint64_t left,uint64_t right) {
        set(a0,out); wide(a1,left); wide(a2,right);
        return call(fn,site);
    }
    bool dot(int site,uint64_t left,uint32_t right) {
        wide(a0,left); set(a1,right);
        return call(0x103C20,site);
    }
    Result finish(bool hit) {
        set(v0,hit);
        c->f[21]=g.read<float>(g.sp()+4); c->f[20]=g.read<float>(g.sp());
        return leave(224,7,0x12B418,16);
    }
    Result intersect() {
        if (!enter(224,7,16)) return Result::Declined;
        g.write(g.sp(),g.fpr(20)); g.write(g.sp()+4,g.fpr(21));
        const auto origin=g.reg64(a0), direction=g.reg64(a1), vertex=g.reg64(a2);
        const auto b=g.reg64(a3), d=g.reg64(t0);
        const auto outU=g.reg64(t1), outV=g.reg64(t2), outT=g.reg64(t3);
        wide(s5,origin); wide(s4,direction); wide(s3,vertex); wide(s6,d);
        wide(s2,outU); wide(s1,outV); wide(s0,outT);
        const auto edge1=g.sp()+208, edge2=g.sp()+192, p=g.sp()+176, q=g.sp()+160, offset=g.sp()+144;
        constexpr int subtract=0x103DC0, cross=0x103C00;
        STEP(vector(subtract,0x12B26C,edge1,b,vertex));
        STEP(vector(subtract,0x12B27C,edge2,d,vertex));
        STEP(vector(cross,0x12B28C,p,direction,edge2));
        STEP(dot(0x12B298,edge1,p));
        c->f[12]=c->f[20]=c->f[0];
        STEP(call(0x11D210,0x12B2A4));
        c->f[1]=0.00001f;
        if (test(FPU_C_OLT_S(c->f[0],c->f[1]))) return finish(false);

        set(v0,0x3F800000); c->f[0]=1.f;
        c->f[21]=g.fdiv(1.f,c->f[20]);
        STEP(vector(subtract,0x12B2EC,offset,origin,vertex));
        STEP(dot(0x12B2F8,offset,p));
        const float u=c->f[20]=ps2::mul(c->f[21],c->f[0]);
        c->f[0]=0.f;
        if (test(FPU_C_OLT_S(u,0.f))) return finish(false);
        set(v0,0x3F800000); c->f[0]=1.f;
        if (!test(FPU_C_OLE_S(u,1.f))) return finish(false);

        STEP(vector(cross,0x12B338,q,offset,edge1));
        STEP(dot(0x12B344,direction,q));
        const float v=c->f[2]=ps2::mul(c->f[21],c->f[0]);
        c->f[0]=0.f;
        if (test(FPU_C_OLT_S(v,0.f))) return finish(false);
        c->f[1]=ps2::add(u,v);
        set(v0,0x3F800000); c->f[0]=1.f;
        if (!test(FPU_C_OLE_S(c->f[1],1.f))) return finish(false);

        // These writes precede the last dot product, even behind the ray.
        if (outU) g.write(uint32_t(outU),u);
        if (outV) g.write(uint32_t(outV),v);
        STEP(dot(0x12B39C,edge2,q));
        const float distance=c->f[1]=ps2::mul(c->f[21],c->f[0]);
        if (outT) g.write(uint32_t(outT),distance);
        c->f[0]=0.f;
        const bool behind=test(FPU_C_OLT_S(distance,0.f));
        STEP(back(behind ? 0x12B3E0 : 0x12B3E8,behind ? 0x12B3BC : 0x12B3B4));
        return finish(!behind);
    }
};

// Intersect a ray and a triangle. Writes optional u, v and t even when
// the final signed distance is negative.
Result intersectRayTriangle(Guest &g)
{
    return RayTriangle(g).intersect();
}

// The non-leaf entries of w21 need the new SP visible to callees. Merely
// writing the saved registers below the caller's SP aliases their frames.
struct Restart : Motion {
    using Motion::Motion;

    Result step() {
        if (!enter(32,1)) return Result::Declined;
        const auto done=[&] { return leave(32,1,0xBA27E8); };
        wide(s0,g.reg64(a0));
        const int phase=set(a0,g.read<uint16_t>(player+0x18));
        switch (phase) {
        case 16: case 10: case 9: case 5: case 1: break;
        default: set(v1,1); return done();
        }
        const int mode=set(a0,g.read<uint8_t>(0x591F24));
        if (mode==2 || mode==6 || mode==3) {
            set(a0,g.read<uint8_t>(player));
            set(v1,g.read<uint8_t>(0x591E4D));
            return done();
        }
        set(v1,mode ? 3 : 0x590000);
        if (!set(v0,speed()<4864)) {
            wide(a0,g.reg64(s0)); set(a1,768);
            STEP(call(0xA0C770,0xBA2774));
            if (g.reg64(v0)) {
                g.write<uint8_t>(player+0x16,set(v1,71));
                g.write<uint16_t>(player+0x18,0);
                return done();
            }
        }
        wide(a0,g.reg64(s0)); set(a1,256);
        STEP(call(0xA0C770,0xBA2798));
        if (!g.reg64(v0)) return done();
        g.write<int32_t>(player+0x1C,0);
        STEP(request(0xBA27B4,447,0));
        STEP(commit(0xBA27C0,6));
        g.write<uint8_t>(player+0x4E,8);
        g.write<uint8_t>(player+0x16,set(a0,253));
        g.write<uint16_t>(player+0x18,set(v1,19));
        return done();
    }

    bool insideAxis(uint32_t address,uint32_t limitBits) {
        const auto coordinate=ps2::truncToInt(g.read<float>(address));
        const auto magnitude=coordinate<=0 ? int32_t(0u-uint32_t(coordinate)) : coordinate;
        c->f[1]=ps2::fromInt(magnitude);
        c->f[0]=std::bit_cast<float>(limitBits);
        set(v0,limitBits);
        const bool inside=FPU_C_OLE_S(c->f[1],c->f[0]);
        c->fcr31=inside ? c->fcr31|0x800000 : c->fcr31&~0x800000;
        return inside;
    }
    Result limits() {
        if (!enter(32,1)) return Result::Declined;
        const auto answer=[&](bool reached) {
            set(v0,reached);
            return leave(32,1,0xA503D4);
        };
        const auto ball=[&] { return g.read<uint32_t>(g.reg(gp)-32252); };
        const auto target=set(v0,ball());
        const int x=set(a1,ps2::truncToInt(g.read<float>(target+0x1454)));
        const int z=set(a2,ps2::truncToInt(g.read<float>(target+0x145C)));
        c->f[1]=std::bit_cast<float>(x); c->f[0]=std::bit_cast<float>(z);
        wide(s0,g.reg64(a0));
        STEP(call(0x9B33A0,0xA502E8));
        wide(a0,g.reg64(s0)); wide(s0,g.reg64(v0));
        STEP(call(0xAA3540,0xA502F4));
        const auto margin=set(v1,g.reg(s0)+0x40000u);
        if (int64_t(g.reg64(v0))<margin) return answer(true);
        const auto live=set(v1,ball());
        if (!insideAxis(live+0x1454,0x46526400) || !insideAxis(live+0x145C,0x46086400))
            return answer(true);
        if (!set(at,g.read<int32_t>(live+0x50)<6144)) return answer(true);
        return answer(!set(at,int64_t(g.reg64(s0))<0x24000));
    }

    bool query(int fn,int site) {
        wide(a0,g.reg64(s1));
        return call(fn,site);
    }
    Result updateFlags() {
        if (!enter(48,2)) return Result::Declined;
        const auto answer=[&](bool active) {
            set(v0,active);
            return leave(48,2,0xC32324);
        };
        set(s1,g.read<uint8_t>(player)); wide(s0,g.reg64(a0));
        set(v0,5);
        if (set(v1,g.read<uint8_t>(0x591C09))==5) return answer(false);
        const auto flags=[&] { return g.read<uint8_t>(player+3); };
        STEP(query(0x2C7D30,0xC32240));
        if (g.reg64(v0)) {
            set(a2,flags()); set(a1,4); set(v1,8);
            g.write<uint8_t>(player+3,flags()|4);
            g.write<uint8_t>(player+3,set(v0,flags()|8));
        } else {
            STEP(query(0x2C7D00,0xC32298));
            if (!g.reg64(v0)) {
                STEP(query(0x2C7CD0,0xC322A8));
                if (!g.reg64(v0)) return answer(false);
            }
            // Query again when writing each bit. Each query is a separate
            // checkpoint, and the second one sees the first update.
            STEP(query(0x2C7D00,0xC322C0));
            set(a1,flags()); set(v1,(word(v0)&1)<<2);
            g.write<uint8_t>(player+3,set(v0,(flags()&~4)|word(v1)));
            STEP(query(0x2C7CD0,0xC322E4));
            set(a0,flags()); set(v1,(word(v0)&1)<<3);
            g.write<uint8_t>(player+3,set(v0,(flags()&~8)|word(v1)));
            STEP(back(0xC32304,0xC32280));
        }
        wide(a0,g.reg64(s0)); STEP(call(0xC32710,0xC32280));
        if (g.reg64(v0)) return answer(true);
        wide(a0,g.reg64(s0)); STEP(call(0xC32430,0xC3230C));
        return answer(false);
    }
};

// Advance the restart player or settle into idle 447 with substate 19.
Result restartStep(Guest &g)
{
    return Restart(g).step();
}
// Compare the intervention point with the pitch bounds and the paired player's range.
Result checkLimits(Guest &g)
{
    return Restart(g).limits();
}
// Refresh bits 2 and 3 of the substitution record before the eligibility check.
Result refreshFlags(Guest &g)
{
    return Restart(g).updateFlags();
}

#undef STEP
} // namespace

void addLocomotionRewrites()
{
    auto install=[](const char *name,const char *group,uint32_t address,RewriteFn fn) {
        Rewrite r{name,group,address,fn,false,400000,50000,4096,12,{}};
        r.image="game";
        r.wholeRam=true;
        add(r);
    };
    install("Pes6Player_ChooseBallTurn", "ballturn", 0xAFE670, chooseBallTurn);
    install("Pes6Player_ContinueTurnMotion", "turntick", 0xAFF630, continueTurn);
    install("Pes6Player_SelectRunningTransition", "runstep", 0xAF71E0, selectTransition);
    install("Pes6Player_UpdateLocomotionMotion", "locotick", 0xA99F00, updateLocomotion);
    install("Pes6Player_CheckContactApproach", "contactstep", 0xAFCBF0, contactApproach);
    install("Pes6Player_StopTowardHeading", "stopaim", 0x97A6D0, stopTowardHeading);
    install("Pes6Player_StopFreeRun", "stoprun", 0x979270, stopFreeRun);
    install("Pes6Player_StartFreeRun", "startstride", 0x97BD60, startFreeRun);
    install("Pes6Player_ApplyExtendedSequenceMotion", "extseq", 0xB2AD40, extendedSequence);

    install("Pes6Player_RestartStateStep", "w21", 0xBA26B0, restartStep);
    install("Pes6Match_CheckPlayerLimits", "w21", 0xA502C0, checkLimits);
    install("Pes6Match_UpdateSubstitutionFlags", "w21", 0xC32210, refreshFlags);

    Rewrite ray{"Pes6Math_IntersectRayTriangle", "raytri", 0x12B220, intersectRayTriangle,
                false,400000,50000,4096,1u<<v0,{}};
    // The vector temporaries are on the stack. The only other outputs
    // are three optional float pointers in t1..t3.
    ray.regionsFor=[](const uint8_t *,const R5900Context *ctx,std::vector<Region> &out) {
        for (int reg : {t1,t2,t3})
            if (const auto addr=GPR_U32(ctx,reg)) out.push_back({addr,4});
    };
    add(ray);
}
} // namespace pes6::rewrite
