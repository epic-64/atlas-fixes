#pragma once

// The math of ship_sway.cpp, apart from the game so it can be checked on its own. Vectors and
// rotations are Unreal's: Z up, rotators in degrees as pitch, yaw, roll.

#include <algorithm>
#include <cmath>

namespace af::sway {

struct Vec {
    float x = 0, y = 0, z = 0;
};
inline Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec operator-(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec operator*(Vec a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float Dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec Cross(Vec a, Vec b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float Length(Vec a) { return std::sqrt(Dot(a, a)); }

struct Rot {
    float pitch = 0, yaw = 0, roll = 0;
};

constexpr float kDegrees = 57.2957795f;

// Turns `v` by the rotation vector `w` (its direction the axis, its length the angle in radians).
inline Vec Turn(Vec v, Vec w) {
    float angle = Length(w);
    if (angle < 1e-6f) return v;
    Vec k = w * (1 / angle);
    float c = std::cos(angle), s = std::sin(angle);
    return v * c + Cross(k, v) * s + k * (Dot(k, v) * (1 - c));
}

// A rotator's axes, and back (FRotationMatrix and FMatrix::Rotator).
struct Axes {
    Vec x, y, z;
};
inline Axes ToAxes(Rot r) {
    float sp = std::sin(r.pitch / kDegrees), cp = std::cos(r.pitch / kDegrees);
    float sy = std::sin(r.yaw / kDegrees), cy = std::cos(r.yaw / kDegrees);
    float sr = std::sin(r.roll / kDegrees), cr = std::cos(r.roll / kDegrees);
    return {{cp * cy, cp * sy, sp},
            {sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, -sr * cp},
            {-(cr * sp * cy + sr * sy), cy * sr - cr * sp * sy, cr * cp}};
}
inline Rot ToRot(const Axes& a) {
    Rot r;
    r.pitch = std::atan2(a.x.z, std::sqrt(a.x.x * a.x.x + a.x.y * a.x.y)) * kDegrees;
    r.yaw = std::atan2(a.x.y, a.x.x) * kDegrees;
    Vec side = {-std::sin(r.yaw / kDegrees), std::cos(r.yaw / kDegrees), 0};
    r.roll = std::atan2(Dot(a.z, side), Dot(a.y, side)) * kDegrees;
    return r;
}

// How far a ship leans, as the rotation vector that takes straight up to the ship's own up.
// Its heading isn't in it. Never more than `most` radians.
inline Vec Lean(Vec up, float most) {
    float level = std::sqrt(up.x * up.x + up.y * up.y);
    if (level < 1e-6f) return {};
    float angle = std::min(std::atan2(level, up.z), most);
    return {-up.y / level * angle, up.x / level * angle, 0};
}

// The share of the lean a camera looking along `forward` takes on: `look` of where it looks, and
// `horizon` of the roll about the line of sight.
inline Vec Share(Vec lean, Vec forward, float look, float horizon) {
    return lean * look + forward * (Dot(lean, forward) * (horizon - look));
}

inline Rot Turn(Rot r, Vec w) {
    Axes a = ToAxes(r);
    return ToRot({Turn(a.x, w), Turn(a.y, w), Turn(a.z, w)});
}

}  // namespace af::sway
