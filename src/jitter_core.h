#pragma once
// Pose jitter: the math the SteamVR driver applies to the HMD pose,
// kept free of OpenVR and Windows so tests/jitter_driver_test.cpp can check it directly.
//
// Jitter is a small rotation J in head axes (x right, y up, z back, as OpenVR). The driver
// post-multiplies the head rotation by J (qDriverFromHeadRotation * J), so the head origin stays
// put and vrserver's prediction, which acts on the driver pose to the left, keeps J unchanged.
// J for a pattern offset (px, py) in source pixels: pitch py*pixelRad about +x, yaw px*pixelRad
// about +y. One slot holds one J; slots step once per display period (see Schedule).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace d2j {

struct Quat { double w = 1, x = 0, y = 0, z = 0; };

inline Quat mul(const Quat &a, const Quat &b)
{
    return {a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
            a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w};
}

inline Quat fromRotationVector(double rx, double ry, double rz)
{
    const double a = std::sqrt(rx * rx + ry * ry + rz * rz);
    if (a < 1e-15) return {1, rx * .5, ry * .5, rz * .5};
    const double s = std::sin(a * .5) / a;
    return {std::cos(a * .5), rx * s, ry * s, rz * s};
}

inline Quat conj(const Quat &q) { return {q.w, -q.x, -q.y, -q.z}; }

// A 3x3 rotation (row-major) as a quaternion.
inline Quat fromMatrix(const double m[3][3])
{
    const double t = m[0][0] + m[1][1] + m[2][2];
    Quat q;
    if (t > 0) {
        const double s = std::sqrt(t + 1) * 2;
        q = {s * .25, (m[2][1] - m[1][2]) / s, (m[0][2] - m[2][0]) / s, (m[1][0] - m[0][1]) / s};
    } else if (m[0][0] > m[1][1] && m[0][0] > m[2][2]) {
        const double s = std::sqrt(1 + m[0][0] - m[1][1] - m[2][2]) * 2;
        q = {(m[2][1] - m[1][2]) / s, s * .25, (m[0][1] + m[1][0]) / s, (m[0][2] + m[2][0]) / s};
    } else if (m[1][1] > m[2][2]) {
        const double s = std::sqrt(1 + m[1][1] - m[0][0] - m[2][2]) * 2;
        q = {(m[0][2] - m[2][0]) / s, (m[0][1] + m[1][0]) / s, s * .25, (m[1][2] + m[2][1]) / s};
    } else {
        const double s = std::sqrt(1 + m[2][2] - m[0][0] - m[1][1]) * 2;
        q = {(m[1][0] - m[0][1]) / s, (m[0][2] + m[2][0]) / s, (m[1][2] + m[2][1]) / s, s * .25};
    }
    return q;
}

inline void rotationVector(Quat q, double out[3])
{
    if (q.w < 0) q = {-q.w, -q.x, -q.y, -q.z};
    const double n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z);
    const double k = n < 1e-12 ? 2.0 : 2 * std::atan2(n, q.w) / n;
    out[0] = q.x * k;
    out[1] = q.y * k;
    out[2] = q.z * k;
}

inline double halton(int index, int base)
{
    double f = 1, r = 0;
    while (index > 0) {
        f /= base;
        r += f * (index % base);
        index /= base;
    }
    return r;
}

// kHalton57 (phase B): slots follow the display, and VRChat renders every 2nd, 3rd or 4th of them
// (72, 48 or 36 fps on the 144 Hz headset, measured in both phase A sessions; at the 80 Hz install
// target every 1st, 2nd or 3rd: 80, 40 or 26.7 fps). Every second index
// of Halton(2,3) covers only half a pixel in x, and every third only a third in y. A Halton
// sequence stays one when its indices are taken in steps coprime to both bases, so bases 5 and 7
// keep their coverage at steps of 1, 2, 3, 4 and 6.
enum Pattern : int { kHalton16 = 0, kSquare4 = 1, kHalton57 = 2 };
constexpr int kHalton57Cycle = 6125;   // 5^3 * 7^2 slots, 42 s at 144 Hz, 77 s at 80 Hz

// The pattern offset of a slot, in source pixels, each in [-0.5, 0.5].
inline void patternOffset(int pattern, int64_t slot, double &px, double &py)
{
    const uint64_t s = uint64_t(slot < 0 ? -slot : slot);
    if (pattern == kHalton57) {
        const int i = int(s % kHalton57Cycle) + 1;
        px = halton(i, 5) - .5;
        py = halton(i, 7) - .5;
        return;
    }
    if (pattern == kSquare4) {
        static const double c[4][2] = {{-.5, -.5}, {.5, -.5}, {.5, .5}, {-.5, .5}};
        px = c[s % 4][0];
        py = c[s % 4][1];
        return;
    }
    const int i = int(s % 16) + 1;   // Halton(2,3) from index 1, as DLSS integrations usually do
    px = halton(i, 2) - .5;
    py = halton(i, 3) - .5;
}

inline Quat jitterRotation(int pattern, int64_t slot, double pixelRad, double *pxOut = nullptr, double *pyOut = nullptr)
{
    double px, py;
    patternOffset(pattern, slot, px, py);
    if (pxOut) *pxOut = px;
    if (pyOut) *pyOut = py;
    return fromRotationVector(py * pixelRad, px * pixelRad, 0);
}

// Slots in QueryPerformanceCounter seconds. Slot k covers [epoch + (k - base) period, + period).
// The driver anchors a boundary boundaryPermille of a display period after the bridge's tick stamp,
// so VRChat's pose read and the compositor's within a tick see one J.
struct Schedule {
    bool locked = false;
    double epoch = 0, period = 1.0 / 90;
    int64_t base = 0;
};

inline int64_t slotAt(const Schedule &s, double t) { return s.base + int64_t(std::floor((t - s.epoch) / s.period)); }

// Moves the schedule to a new boundary b and period, keeping slot numbers continuous: the slot
// starting at b takes the number the old schedule gives the middle of [b, b + period). Slot
// numbers never step back at `now` (the first anchor continues the free-running numbering too):
// if the new numbering is behind, it moves ahead, so the current slot ends at the next new
// boundary. Returns how far (in periods, -0.5..0.5) the old boundaries were from b.
inline double anchor(Schedule &s, double b, double period, double now)
{
    if (!(period > 1e-3 && period < 0.1)) return 0;
    s.locked = true;
    const double k = (b - s.epoch) / s.period;
    const double err = k - std::round(k);
    const int64_t before = slotAt(s, now);
    s.base = slotAt(s, b + period * .5);
    s.epoch = b;
    s.period = period;
    const int64_t after = slotAt(s, now);
    if (after < before) s.base += before - after;
    return err;
}

// Moves the boundaries a fraction (gain, at most limit slots) of the way toward the
// boundary b, keeping slot numbers. The driver calls it at every measured compositor tick, so the
// schedule follows the display without the quarter-slot jumps a re-anchor makes. Returns how far
// (in slots, -0.5..0.5) the boundaries were from b.
inline double steer(Schedule &s, double b, double gain, double limit)
{
    const double u = (b - s.epoch) / s.period;
    const double err = u - std::round(u);
    s.epoch += std::clamp(err * gain, -limit, limit) * s.period;
    return err;
}

} // namespace d2j
