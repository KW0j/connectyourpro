#pragma once
#include "UsbProMotion.h"
#include <algorithm>
#include <utility>

// Pad-local axes: right, top normal, towards the player.
struct PadVec { float x,y,z; };
struct PadRotation {
    float w=1,x=0,y=0,z=0;
    PadRotation operator*(PadRotation b) const {
        return {w*b.w-x*b.x-y*b.y-z*b.z, w*b.x+x*b.w+y*b.z-z*b.y,
                w*b.y-x*b.z+y*b.w+z*b.x, w*b.z+x*b.y-y*b.x+z*b.w};
    }
    PadVec rotate(PadVec p) const {
        auto q=(*this)*PadRotation{0,p.x,p.y,p.z}*PadRotation{w,-x,-y,-z};
        return {q.x,q.y,q.z};
    }
    void integrate(float pitch,float yaw,float roll,float dt) {
        float speed=std::hypot(pitch,yaw,roll);
        if (speed<.1f || !std::isfinite(speed)) return;
        float half=speed*dt*std::numbers::pi_v<float>/360;
        float k=std::sin(half)/speed;
        *this=(*this)*PadRotation{std::cos(half),pitch*k,yaw*k,roll*k};
        float norm=std::sqrt(w*w+x*x+y*y+z*z);
        w/=norm; x/=norm; y/=norm; z/=norm;
    }
};

// Maintain both interpretations of the same movement for instant A/B comparison.
struct MotionView {
    PadRotation normal,swapped;
    uint64_t lastUs{};
    void update(DsuMotionSample m,bool swap,uint64_t us) {
        auto elapsed=us-lastUs;
        bool valid=lastUs && elapsed<100000;
        lastUs=us;
        if (!valid) return;
        if (swap) std::swap(m.yaw,m.roll);
        // Only the 3D model needs the opposite sign on the source yaw axis.
        // Keep the DSU sample in the emulator's coordinate system.
        m.yaw = -m.yaw;
        // With the buttons facing the player, steering is about local Y
        // (face normal). Turning the face sideways is about local Z.
        normal.integrate(m.pitch,m.yaw,-m.roll,elapsed*1e-6f);
        swapped.integrate(m.pitch,m.roll,-m.yaw,elapsed*1e-6f);
    }
};
