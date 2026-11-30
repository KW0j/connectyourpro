#pragma once

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <optional>
#include <span>

struct DsuMotionSample {
    float accelX, accelY, accelZ;  // g
    float pitch, yaw, roll;       // degrees per second
};

// Switch 2 Pro USB report 0x09, motion format 30. The pad supplies orientation
// at an 800 Hz clock. Derive local angular velocity between distinct samples.
class UsbProMotion {
    std::array<double, 4> previous_{};
    int lastTick_ = -1;
public:
    std::optional<DsuMotionSample> Decode(std::span<const uint8_t> report) {
        if (report.size() < 46 || report[0] != 0x09 || report[15] != 30) {
            lastTick_ = -1;
            return {};
        }
        auto data = report.subspan(16);
        const int tick = data[0] | ((data[1] & 15) << 8);
        const int elapsed = (tick - lastTick_ + 4096) % 4096;
        if (tick == lastTick_) return {};

        auto word = [&](int i) {
            return uint32_t(data[i]) | (uint32_t(data[i+1]) << 8) |
                   (uint32_t(data[i+2]) << 16) | (uint32_t(data[i+3]) << 24);
        };
        auto acceleration = [&](int i) { return std::bit_cast<int32_t>(word(i)) / 268435456.f; };
        DsuMotionSample motion{-acceleration(16), -acceleration(24), acceleration(20)};

        // The largest component is implicit. Each stored component is a
        // biased 25-bit ratio to it (bits 41, 72 and 103 in the motion block).
        const int largest = (data[4] + 1) & 3;
        auto ratio = [](uint32_t v) { return (v & 0x1ffffffu) * (2.0 / 0x1ffffffu) - 1.0; };
        std::array<double,4> q{};
        q[largest] = 1.0;
        q[(largest+1)&3] = ratio(word(5) >> 1);
        q[(largest+2)&3] = ratio(word(9));
        q[(largest+3)&3] = ratio(word(12) >> 7);
        const auto [w,x,y,z] = q;
        const auto [pw,px,py,pz] = previous_;
        // q * conjugate(previous). Normalization cancels in atan2 and axis/length.
        if (lastTick_ >= 0 && elapsed <= 80) {
            const double dot = w*pw + x*px + y*py + z*pz;
            const double dx = x*pw - w*px - y*pz + z*py;
            const double dy = y*pw - w*py - z*px + x*pz;
            const double dz = z*pw - w*pz - x*py + y*px;
            const double length = std::sqrt(dx*dx + dy*dy + dz*dz);
            if (length > 1e-12) {
                const double angle = 2 * std::atan2(length, std::abs(dot));
                const double rate = std::copysign(angle, dot) * 800 * 180 /
                                    (length * elapsed * std::numbers::pi);
                motion.pitch = static_cast<float>(dz * rate);
                motion.yaw   = static_cast<float>(dx * rate);
                motion.roll  = static_cast<float>(-dy * rate);
            }
        }
        previous_ = q;
        lastTick_ = tick;
        return motion;
    }
};
