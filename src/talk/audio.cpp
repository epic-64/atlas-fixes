#include "talk/audio.h"

#include <windows.h>

#include <mmsystem.h>

#include <algorithm>
#include <array>
#include <cmath>

#include "core/log.h"

namespace af::talk {
namespace {

constexpr size_t kMaxSamples = size_t(kMicRate) * 30;  // nobody gives longer orders
constexpr size_t kMicBlock = kMicRate / 20;            // 50 ms

WAVEFORMATEX Format(int channels, int rate) {
    WAVEFORMATEX f{};
    f.wFormatTag = WAVE_FORMAT_PCM;
    f.nChannels = WORD(channels);
    f.nSamplesPerSec = DWORD(rate);
    f.wBitsPerSample = 16;
    f.nBlockAlign = WORD(channels * 2);
    f.nAvgBytesPerSec = DWORD(rate * channels * 2);
    return f;
}

}  // namespace

void Recorder::Start() {
    Stop();
    samples_.clear();
    level_ = 0;
    failed_ = false;
    running_ = true;
    thread_ = std::thread([this] { Run(); });
}

std::vector<int16_t> Recorder::Stop() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
    level_ = 0;
    return std::move(samples_);
}

void Recorder::Run() {
    const WAVEFORMATEX format = Format(1, kMicRate);
    HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HWAVEIN device = nullptr;
    const MMRESULT opened =
        waveInOpen(&device, WAVE_MAPPER, &format, reinterpret_cast<DWORD_PTR>(ready), 0, CALLBACK_EVENT);
    if (opened != MMSYSERR_NOERROR) {
        log::Error("talk: the microphone couldn't be opened ({})", opened);
        failed_ = true;
        CloseHandle(ready);
        return;
    }
    std::array<std::array<int16_t, kMicBlock>, 6> data;
    std::array<WAVEHDR, 6> headers{};
    for (size_t i = 0; i < headers.size(); ++i) {
        headers[i].lpData = reinterpret_cast<char*>(data[i].data());
        headers[i].dwBufferLength = DWORD(kMicBlock * 2);
        waveInPrepareHeader(device, &headers[i], sizeof(WAVEHDR));
        waveInAddBuffer(device, &headers[i], sizeof(WAVEHDR));
    }
    waveInStart(device);

    size_t next = 0;  // the blocks come back in the order they went in
    auto take = [&](bool again) {
        for (size_t n = 0; n < headers.size() && (headers[next].dwFlags & WHDR_DONE); ++n) {
            WAVEHDR& h = headers[next];
            const auto* s = reinterpret_cast<const int16_t*>(h.lpData);
            const size_t count = std::min(size_t(h.dwBytesRecorded / 2), kMaxSamples - std::min(kMaxSamples, samples_.size()));
            double sum = 0;
            for (size_t i = 0; i < count; ++i) sum += double(s[i]) * s[i];
            if (count) level_ = std::min(1.0f, float(std::sqrt(sum / double(count)) / 6000));
            samples_.insert(samples_.end(), s, s + count);
            h.dwFlags &= ~DWORD(WHDR_DONE);
            h.dwBytesRecorded = 0;
            if (again) waveInAddBuffer(device, &h, sizeof(WAVEHDR));
            next = (next + 1) % headers.size();
        }
    };
    while (running_) {
        WaitForSingleObject(ready, 50);
        take(true);
    }
    waveInStop(device);   // hands back the block it was filling
    waveInReset(device);  // and the empty ones
    take(false);
    for (WAVEHDR& h : headers) waveInUnprepareHeader(device, &h, sizeof(WAVEHDR));
    waveInClose(device);
    CloseHandle(ready);
}

struct Playback::Block {
    WAVEHDR header{};
    std::vector<int16_t> samples;
};

Playback::Playback(float gain, float pan) {
    pan = std::clamp(pan, -1.0f, 1.0f);
    gain = std::clamp(gain, 0.0f, 1.0f);
    left_ = gain * std::min(1.0f, 1 - pan);
    right_ = gain * std::min(1.0f, 1 + pan);
    const WAVEFORMATEX format = Format(2, kVoiceRate);
    HWAVEOUT device = nullptr;
    const MMRESULT opened = waveOutOpen(&device, WAVE_MAPPER, &format, 0, 0, CALLBACK_NULL);
    if (opened != MMSYSERR_NOERROR) log::Error("talk: the speakers couldn't be opened ({})", opened);
    else device_ = device;
}

Playback::~Playback() {
    if (!device_) return;
    const HWAVEOUT device = static_cast<HWAVEOUT>(device_);
    waveOutReset(device);
    for (Block& b : blocks_) waveOutUnprepareHeader(device, &b.header, sizeof(WAVEHDR));
    waveOutClose(device);
}

void Playback::Add(std::string_view pcm) {
    if (!device_) return;
    std::string bytes = std::move(carry_);
    bytes += pcm;
    carry_.clear();
    if (bytes.size() % 2) carry_ = bytes.back(), bytes.pop_back();
    const auto* s = reinterpret_cast<const int16_t*>(bytes.data());
    for (size_t i = 0; i < bytes.size() / 2; ++i) {
        pending_.push_back(int16_t(float(s[i]) * left_));
        pending_.push_back(int16_t(float(s[i]) * right_));
    }
    // The first block is longer, so a slow piece of the stream doesn't tear the first word.
    const size_t enough = size_t(kVoiceRate) * 2 / (blocks_.empty() ? 5 : 20);
    if (pending_.size() >= enough) Queue();
}

void Playback::Queue() {
    if (!device_ || pending_.empty()) return;
    const HWAVEOUT device = static_cast<HWAVEOUT>(device_);
    while (blocks_.size() > 1 && (blocks_.front().header.dwFlags & WHDR_DONE)) {
        waveOutUnprepareHeader(device, &blocks_.front().header, sizeof(WAVEHDR));
        blocks_.pop_front();
    }
    Block& b = blocks_.emplace_back();
    b.samples = std::move(pending_);
    pending_.clear();
    b.header.lpData = reinterpret_cast<char*>(b.samples.data());
    b.header.dwBufferLength = DWORD(b.samples.size() * 2);
    waveOutPrepareHeader(device, &b.header, sizeof(WAVEHDR));
    waveOutWrite(device, &b.header, sizeof(WAVEHDR));
}

void Playback::Finish(const std::function<bool()>& cancelled) {
    Queue();
    auto playing = [&] {
        return std::any_of(blocks_.begin(), blocks_.end(), [](const Block& b) { return !(b.header.dwFlags & WHDR_DONE); });
    };
    while (device_ && playing() && !(cancelled && cancelled())) Sleep(20);
}

}  // namespace af::talk
