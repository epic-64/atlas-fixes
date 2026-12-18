#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "talk/spatial.h"

// Microphone and speakers (Windows' default devices).
namespace af::talk {

inline constexpr int kMicRate = 16000;    // mono, 16 bit: what the speech recognition takes
inline constexpr int kVoiceRate = 24000;  // mono, 16 bit: what the voices come in

// The microphone is only open between Start and Stop.
class Recorder {
public:
    ~Recorder() { Stop(); }
    void Start();
    std::vector<int16_t> Stop();  // what was recorded, empty if nothing was
    bool Running() const { return running_; }
    bool Failed() const { return failed_; }   // no microphone, or Windows doesn't allow it
    float Level() const { return level_; }    // 0..1, loudness right now

private:
    void Run();
    std::thread thread_;
    std::atomic<bool> running_{false}, failed_{false};
    std::atomic<float> level_{0};
    std::vector<int16_t> samples_;
};

// Turns a quiet recording up. Returns how loud it was at its loudest (of 32767).
int Louder(std::vector<int16_t>& samples);

// Plays a voice while it's still arriving, from wherever its speaker is at that moment.
class Playback {
public:
    // `place` is asked for every 20 ms, on a thread of the playback's own.
    explicit Playback(std::function<Place()> place);
    ~Playback();
    bool Ok() const { return device_ != nullptr; }
    void Add(std::string_view pcm);
    void Finish(const std::function<bool()>& cancelled);  // waits until it has been heard

private:
    void Run();
    void* device_ = nullptr;
    std::function<Place()> place_;
    std::string carry_;  // half a sample from the last piece
    std::mutex mutex_;   // for the next two
    std::vector<int16_t> samples_;
    bool complete_ = false;
    std::atomic<bool> stop_{false}, heard_{false};
    std::thread thread_;
};

}  // namespace af::talk
