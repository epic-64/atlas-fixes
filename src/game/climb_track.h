#pragma once

// The captain's climb, recorded for the crew to repeat (climb.cpp), apart from the game so it can
// be checked on its own: where they were, which way they faced, and which climbing animation began
// when. Time in it stands still while the captain just hangs there, so nobody repeats the waiting.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

#include "game/sway_math.h"

namespace af::climb {

using sway::Rot;
using sway::Vec;

struct Sample {
    float t = 0;
    Vec at;
    Rot turn;
    bool wall = false;  // on the wall, else on foot or in the air
};

struct Move {  // an animation
    float t = 0;
    void* montage = nullptr;
    float rate = 1;
};

inline float Between(float a, float b, float f) {  // angles, the short way round
    return a + std::remainder(b - a, 360.0f) * f;
}

struct Track {
    std::vector<Sample> samples;
    std::vector<Move> moves;
    std::vector<float> stops;  // where one can stop and wait: between two moves
    bool complete = false;

    float clock = 0, busyUntil = 0, quiet = 0;
    bool resting = false;

    static constexpr float kQuiet = 0.35f;  // s without moving: at rest

    // From where the captain stood `ago` seconds before the climb was noticed.
    void Begin(Sample from, float ago) {
        from.t = 0;
        samples.push_back(from);
        stops.push_back(0);
        clock = ago;
    }

    // The captain begins a move, which takes `lasts` seconds.
    void Play(void* montage, float rate, float lasts) {
        resting = false, quiet = 0;
        // The first one takes them off the ground: no stopping between the ground and it.
        if (!moves.empty() && clock > stops.back() + 0.05f) stops.push_back(clock);
        moves.push_back({clock, montage, rate});
        busyUntil = clock + lasts;
    }

    void Add(float dt, Vec at, Rot turn, bool wall) {
        const Sample last = samples.back();
        const bool moved = sway::Length(at - last.at) > 0.5f || wall != last.wall;
        if (resting && !moved) return;
        resting = false;
        clock += dt;
        quiet = moved ? 0 : quiet + dt;
        if (moved || clock - last.t > 0.1f) samples.push_back({clock, at, turn, wall});
        if (wall && quiet >= kQuiet && clock >= busyUntil) {
            resting = true;
            if (samples.back().t < clock) samples.push_back({clock, at, turn, wall});
            if (clock > stops.back() + 0.05f) stops.push_back(clock);
        }
    }

    float End() const { return samples.back().t; }

    Sample At(float t) const {
        auto next = std::lower_bound(samples.begin(), samples.end(), t, [](const Sample& s, float v) { return s.t < v; });
        if (next == samples.begin()) return samples.front();
        if (next == samples.end()) return samples.back();
        const Sample &b = *next, &a = *(next - 1);
        const float f = b.t > a.t ? (t - a.t) / (b.t - a.t) : 1.0f;
        Sample s;
        s.t = t;
        s.at = a.at + (b.at - a.at) * f;
        s.turn = {Between(a.turn.pitch, b.turn.pitch, f), Between(a.turn.yaw, b.turn.yaw, f), Between(a.turn.roll, b.turn.roll, f)};
        s.wall = f < 0.5f ? a.wall : b.wall;
        return s;
    }

    // Whether one may wait at `t`.
    bool IsStop(float t) const {
        auto s = std::lower_bound(stops.begin(), stops.end(), t - 0.001f);
        return s != stops.end() && *s <= t + 0.001f;
    }
    // The next place to wait after `t` (the end, once there is one); negative if there's none yet.
    float NextStop(float t) const {
        auto s = std::upper_bound(stops.begin(), stops.end(), t + 0.001f);
        if (s != stops.end()) return *s;
        return complete ? End() : -1;
    }
};

constexpr float kApart = 150;  // cm between one climber and where the next one is going

// Moves a climber along: from `t`, for `dt` seconds. They climb from stop to stop, and only set out
// when whoever is ahead is far enough from where they're going (`ahead` null: nobody is).
inline float Advance(const Track& track, float t, float dt, const Vec* ahead) {
    for (int i = 0; i < 100 && dt > 0; ++i) {
        if (track.complete && t >= track.End()) return track.End();
        const float next = track.NextStop(t);
        if (next < 0) return t;
        if (track.IsStop(t) && ahead && sway::Length(*ahead - track.At(next).at) < kApart) return t;
        const float step = std::min(dt, next - t);
        t += step;
        dt -= step;
        if (next - t < 0.0005f) t = next;
    }
    return t;
}

}  // namespace af::climb
