#pragma once

// The shape of a mast's rigging nets (rigging.cpp), apart from the game so it can be checked on
// its own.
//
// The nets are part of the mast's skeletal mesh, SK_Small_Mast_RIG, and have no collision. Each is
// a straight web of rope from the rail up to the crow's nest, and hangs between two bones: the
// game puts l_net / r_net at the ship's sides, and mast1 holds the top. The numbers here are the
// mesh's own, read from its vertices: in its reference pose, mast along z, sides along y.

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "game/sway_math.h"

namespace af::rigging {

using sway::Vec;

struct alignas(16) Transform {  // FTransform
    float q[4] = {0, 0, 0, 1};
    Vec t;
    float pad0 = 0;
    Vec s{1, 1, 1};
    float pad1 = 0;
};
static_assert(sizeof(Transform) == 48);

inline Vec Rotate(const float (&q)[4], Vec v) {
    Vec u{q[0], q[1], q[2]}, t = sway::Cross(u, v) * 2;
    return v + t * q[3] + sway::Cross(u, t);
}
inline Vec Apply(const Transform& x, Vec v) { return Rotate(x.q, {v.x * x.s.x, v.y * x.s.y, v.z * x.s.z}) + x.t; }
inline Vec Unapply(const Transform& x, Vec v) {
    const float back[4] = {-x.q[0], -x.q[1], -x.q[2], x.q[3]};
    Vec r = Rotate(back, v - x.t);
    return {r.x / x.s.x, r.y / x.s.y, r.z / x.s.z};
}
inline Vec Normal(Vec v) {
    float l = sway::Length(v);
    return l > 1e-5f ? v * (1 / l) : Vec{};
}
inline Vec Lerp(Vec a, Vec b, float t) { return a + (b - a) * t; }

constexpr int kBones = 43, kMast = 1, kNet[2] = {35, 39};  // the mesh's bones; nets: -y side, +y side

// Heights in the mesh.
constexpr float kFoot = 230;       // the blocks at the rail
constexpr float kLowest = 430;     // where a climber's middle is at the bottom
constexpr float kHighest = 1480;   // and at the top, head just below the crow's nest
constexpr float kNestFloor = 1677, kNestEdge = 136;  // the crow's nest: top of its floor, half its width
constexpr float kNestX = 72;       // its middle, along the ship
constexpr float kDeck = 160;       // the mast's foot

struct Net {
    Transform world;      // the mesh component's ComponentToWorld
    Transform mast, net;  // the two bones, in the component
    int side = 0;         // 0: -y, 1: +y

    float Sign() const { return side ? 1.0f : -1.0f; }

    struct Knot {
        float z, value;
    };
    template <int N>
    static float Between(const Knot (&k)[N], float z) {
        int i = 1;
        while (i < N - 1 && z > k[i].z) ++i;
        return k[i - 1].value + (k[i].value - k[i - 1].value) * (z - k[i - 1].z) / (k[i].z - k[i - 1].z);
    }
    // How much of the net at height z follows the net bone (the rest follows the mast), and how
    // far from the middle of the ship it is: it curves in a little.
    static float Weight(float z) {
        constexpr Knot k[] = {{300, 1}, {422, 0.94f}, {617, 0.72f}, {1453, 0.12f}, {1551, 0.07f}, {1700, 0}};
        return std::clamp(Between(k, z), 0.0f, 1.0f);
    }
    static float Aside(float z) {
        constexpr Knot k[] = {{230, 693}, {422, 582}, {521, 524}, {617, 471}, {1453, 110}, {1551, 88}};
        return Between(k, z);
    }

    // A point of the net: height z, and u from -1 to 1 across it.
    Vec At(float z, float u = 0) const { return Apply(world, InMesh(z, u)); }
    Vec InMesh(float z, float u = 0) const {
        const float f = (z - 422) / (1551 - 422);
        const Vec p{6.5f + 41.5f * f + u * (102 - 60 * f), Sign() * Aside(z), z};
        const Vec m = p - Vec{99.03f, 0, 173.99f};
        const Vec n = p - Vec{-8.85f, Sign() * 698.2f, 215.66f};
        const Vec onMast = Apply(mast, {m.x, -m.z, m.y});
        const Vec onNet = Apply(net, side ? Vec{-n.x, n.z, n.y} : Vec{n.x, -n.z, n.y});
        return Lerp(onMast, onNet, Weight(z));
    }

    // At height z: along the net upward, across it, and away from the mast. Unit vectors.
    struct Frame {
        Vec up, across, out;
    };
    Frame FrameAt(float z) const {
        Frame f;
        f.up = Normal(At(z + 60) - At(z - 60));
        const Vec wide = At(z, 1) - At(z, -1);
        f.across = Normal(wide - f.up * sway::Dot(wide, f.up));
        f.out = sway::Cross(f.up, f.across);
        const Vec away = Apply(world, {kNestX, Sign() * 1000, z}) - Apply(world, {kNestX, 0, z});
        if (sway::Dot(f.out, away) < 0) f.out = f.out * -1;
        return f;
    }

    // World units per unit of z, along the net.
    float Stretch(float z) const { return sway::Length(At(z + 60) - At(z - 60)) / 120; }

    // False if the bones aren't where a net could be (not set up yet, or a different mesh).
    bool Plausible() const {
        const float length = sway::Length(At(kHighest) - At(kLowest));
        return std::isfinite(length) && length > 200 && length < 3000 && Stretch(900) > 0.1f;
    }

    // How near a body is to the part of the net that can be reached from the deck, and where on it.
    float Distance(Vec body, float& z, float& u) const {
        float best = 1e9f;
        for (float h = kFoot; h <= 900; h += 30) {
            const Vec a = At(h, -0.7f), ab = At(h, 0.7f) - a;
            const float t = std::clamp(sway::Dot(body - a, ab) / std::max(sway::Dot(ab, ab), 1.0f), 0.0f, 1.0f);
            const float d = sway::Length(body - (a + ab * t));
            if (d < best) best = d, z = h, u = -0.7f + 1.4f * t;
        }
        return best;
    }

    // Whether looking from `eye` along `look` (unit) meets the net, no more than `most` away.
    bool Seen(Vec eye, Vec look, float most) const {
        const float middle = (kFoot + kHighest) / 2;
        const Frame f = FrameAt(middle);
        const float against = sway::Dot(look, f.out);
        if (std::fabs(against) < 0.05f) return false;
        const float along = sway::Dot(At(middle) - eye, f.out) / against;
        if (along < 0 || along > most) return false;
        const Vec hit = eye + look * along;
        const float z = middle + sway::Dot(hit - At(middle), f.up) / std::max(Stretch(middle), 0.01f);
        if (z < kFoot - 60 || z > kHighest + 80) return false;
        const Vec a = At(z, -1), b = At(z, 1);
        const float x = sway::Dot(hit - a, Normal(b - a));
        return x > -40 && x < sway::Length(b - a) + 40;
    }
};

inline float Ease(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

// Round the edge of the crow's nest, in the mesh: `t` 0 at `low` (on the net), 1 at `high` (on its
// floor). `edgeY` is far enough out to clear it.
inline Vec RoundTheEdge(Vec low, Vec high, float edgeY, float t) {
    const Vec corner{(low.x + high.x) / 2, edgeY, high.z};
    return t < 0.6f ? Lerp(low, corner, Ease(t / 0.6f)) : Lerp(corner, high, Ease((t - 0.6f) / 0.4f));
}

}  // namespace af::rigging
