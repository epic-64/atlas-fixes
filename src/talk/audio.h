#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <list>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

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

// Plays a voice while it's still arriving.
class Playback {
public:
    // gain 0..1; pan -1 (left) to 1 (right)
    Playback(float gain, float pan);
    ~Playback();
    bool Ok() const { return device_ != nullptr; }
    void Add(std::string_view pcm);
    void Finish(const std::function<bool()>& cancelled);  // waits until it has been heard

private:
    struct Block;
    void Queue();
    void* device_ = nullptr;
    float left_, right_;
    std::string carry_;             // half a sample from the last piece
    std::vector<int16_t> pending_;  // stereo, not yet handed to the device
    std::list<Block> blocks_;
};

}  // namespace af::talk
