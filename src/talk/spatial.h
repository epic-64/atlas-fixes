#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

// Makes a mono voice come from somewhere: it reaches the far ear a little later, quieter and
// duller, sounds duller from behind, and quieter from afar. Works on headphones and speakers.
namespace af::talk {

// Where a voice comes from, as the player looks now.
struct Place {
    float side = 0;      // -1 left, 1 right
    float front = 1;     // 1 ahead, -1 behind
    float distance = 0;  // m
};

class Spatial {
public:
    explicit Spatial(int rate) : rate_(float(rate)) {}

    // Adds `count` stereo samples to `out`; glides from the last place to this one.
    void Mix(const int16_t* mono, size_t count, const Place& place, int16_t* out) {
        // Right next to the player there's hardly a direction.
        const float near01 = std::clamp(place.distance / 1.5f, 0.0f, 1.0f);
        const float side = std::clamp(place.side, -1.0f, 1.0f) * near01;
        // Quieter from afar, but always loud enough to be understood.
        const float gain = std::max(0.3f, 1 / (1 + std::max(0.0f, place.distance - 2) / 15));
        const float behind = std::clamp(-place.front, 0.0f, 1.0f) * near01;
        std::array<Ear, 2> to;
        for (int e = 0; e < 2; ++e) {
            const float away = std::max(0.0f, e == 0 ? side : -side);  // how far this ear is turned away
            const float angle = std::asin(away);
            to[e].delay = 0.000255f * (angle + away) * rate_;  // Woodworth: up to 0.66 ms round the head
            to[e].gain = gain * (1 - 0.6f * away) * (1 - 0.15f * behind);
            const float cutoff = 11000 * std::pow(0.16f, away) * std::pow(0.4f, behind);
            to[e].open = 1 - std::exp(-6.2831853f * cutoff / rate_);
        }
        if (!started_) ears_ = to, started_ = true;
        for (size_t i = 0; i < count; ++i) {
            past_[at_] = mono[i];
            const float t = float(i + 1) / float(count);
            for (int e = 0; e < 2; ++e) {
                const float delay = ears_[e].delay + (to[e].delay - ears_[e].delay) * t;
                const int whole = int(delay);
                const float part = delay - float(whole);
                const float x = Past(whole) * (1 - part) + Past(whole + 1) * part;
                dull_[e] += (ears_[e].open + (to[e].open - ears_[e].open) * t) * (x - dull_[e]);
                const float loud = ears_[e].gain + (to[e].gain - ears_[e].gain) * t;
                out[i * 2 + e] = int16_t(std::clamp(dull_[e] * loud, -32768.0f, 32767.0f));
            }
            at_ = (at_ + 1) % past_.size();
        }
        ears_ = to;
    }

private:
    struct Ear {
        float delay = 0, gain = 1, open = 1;
    };
    float Past(int back) const { return past_[(at_ + past_.size() - size_t(back)) % past_.size()]; }

    float rate_;
    bool started_ = false;
    std::array<Ear, 2> ears_{};
    std::array<float, 2> dull_{};
    std::array<float, 64> past_{};
    size_t at_ = 0;
};

}  // namespace af::talk
