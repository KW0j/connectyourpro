#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <sstream>
#include "UsbProMotion.h"

struct StickPoint {
    float x{}, y{};
    float radius() const { return std::hypot(x,y); }
};
using Sticks = std::array<StickPoint,2>;
using Rates = std::array<float,3>;

struct InputTuning {
    int zone[2]{10,10};
    Sticks center{};
    Rates bias{};
    bool swapAxes{};
    int sensitivity{100};

    StickPoint filter(StickPoint raw, int i, float gain) const {
        const float x = raw.x-center[i].x, y = raw.y-center[i].y;
        const float d = std::hypot(x,y), z = zone[i]*.01f;
        if (d <= z) return {};
        const float k = std::clamp((d-z)*gain/(1-z),0.f,1.f)/d;
        return {x*k,y*k};
    }

    void adjust(DsuMotionSample& m) const {
        const float k = sensitivity*.01f;
        m.pitch = (m.pitch-bias[0])*k;
        // Correct this source axis before remapping it to yaw or roll.
        m.yaw = (bias[1]-m.yaw)*k;
        m.roll = (m.roll-bias[2])*k;
        if (swapAxes) std::swap(m.yaw,m.roll);
    }

    void write(std::ostream& out) const {
        for (int i=0; i<2; ++i) out << zone[i] << ' ' << center[i].x << ' ' << center[i].y << ' ';
        for (float b : bias) out << b << ' ';
        out << swapAxes << ' ' << sensitivity;
    }
    void read(std::istream& in) {
        InputTuning t;
        for (int i=0; i<2; ++i)
            if (!(in >> t.zone[i] >> t.center[i].x >> t.center[i].y) ||
                t.zone[i]<0 || t.zone[i]>35 || !(t.center[i].radius()<=.251f)) return;
        for (float& b : t.bias) if (!(in >> b) || !(std::abs(b)<=5)) return;
        if (in >> t.swapAxes >> t.sensitivity && t.sensitivity>=25 && t.sensitivity<=200) *this=t;
    }
};

// Check consecutive input reports, never count a frozen UI frame as another sample.
template<size_t N> struct RestCheck {
    using Values = std::array<float,N>;
    Values low{}, high{}, sum{};
    uint64_t start{}, last{};
    unsigned count{};
    bool sample(Values v, uint64_t now, float tolerance) {
        if (now-last>200) count=0;
        for (size_t i=0; i<N; ++i) {
            low[i]=(std::min)(low[i],v[i]);
            high[i]=(std::max)(high[i],v[i]);
            if (high[i]-low[i]>tolerance) count=0;
        }
        if (!count) { start=now; low=high=v; sum={}; }
        last=now;
        if (count==4096) {
            for (float& total : sum) total*=.5f;
            count/=2;
        }
        ++count;
        for (size_t i=0; i<N; ++i) sum[i]+=v[i];
        return count>=30 && now-start>=2000;
    }
    float mean(size_t i) const { return sum[i]/count; }
};

inline unsigned RearButtons(const uint8_t* b, size_t n, bool usb) {
    if (n<8) return 0;
    return usb ? ((b[5]>>2)&3) : (b[7]&3); // GL = 2, GR = 1
}

struct StickMonitor {
    Sticks raw{}, output{};
    RestCheck<4> rest;
    bool stable{};
    void update(Sticks values, const InputTuning& t, float gain, uint64_t now) {
        raw=values;
        for (int i=0; i<2; ++i) output[i]=t.filter(raw[i],i,gain);
        stable=rest.sample({raw[0].x,raw[0].y,raw[1].x,raw[1].y},now,.025f);
    }
    bool ready(uint64_t now) const {
        return stable && now-rest.last<200 && raw[0].radius()<=.25f && raw[1].radius()<=.25f;
    }
    int drift(uint64_t now) const {
        if (!ready(now)) return 0;
        int flags=0;
        for (int i=0; i<2; ++i) if (output[i].radius()>.015f) flags|=1<<i;
        return flags;
    }
    void recenter(InputTuning& t) const {
        for (int i=0; i<2; ++i) t.center[i]={rest.mean(2*i),rest.mean(2*i+1)};
    }
};

struct GyroMonitor {
    RestCheck<3> rest;
    bool stable{};
    void update(const DsuMotionSample& m, uint64_t now) {
        stable=rest.sample({m.pitch,m.yaw,m.roll},now,3.f);
        if (std::hypot(m.pitch,m.yaw,m.roll)>5.f) { stable=false; rest.count=0; }
    }
    bool ready(uint64_t now) const { return stable && now-rest.last<200; }
    Rates bias() const { return {rest.mean(0),rest.mean(1),rest.mean(2)}; }
};
