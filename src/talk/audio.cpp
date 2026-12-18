#include "talk/audio.h"

#include <windows.h>

#include <mmsystem.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>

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
    const ULONGLONG started = GetTickCount64();
    ULONGLONG first = 0;
    UINT id = 0;
    WAVEINCAPSW caps{};
    if (waveInGetID(device, &id) != MMSYSERR_NOERROR || waveInGetDevCapsW(id, &caps, sizeof(caps)) != MMSYSERR_NOERROR) caps.szPname[0] = 0;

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
            if (count && !first) first = GetTickCount64();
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
    // Bad hearing is mostly a bad recording: too quiet, the wrong microphone, or late to open.
    int peak = 0;
    for (const int16_t s : samples_) peak = std::max(peak, std::abs(int(s)));
    char name[128]{};
    WideCharToMultiByte(CP_UTF8, 0, caps.szPname, -1, name, sizeof(name) - 1, nullptr, nullptr);
    log::Info("talk: {:.1f} s recorded from \"{}\", first sound after {} ms, loudest {:.0f}% of full", double(samples_.size()) / kMicRate, name,
              first ? first - started : 0, peak / 327.68);
}

int Louder(std::vector<int16_t>& samples) {
    int peak = 0;
    for (const int16_t s : samples) peak = std::max(peak, std::abs(int(s)));
    if (peak > 0 && peak < 16000) {
        const float gain = std::min(12.0f, 23000.0f / float(peak));
        for (int16_t& s : samples) s = int16_t(float(s) * gain);
    }
    return peak;
}

Playback::Playback(std::function<Place()> place) : place_(std::move(place)) {
    const WAVEFORMATEX format = Format(2, kVoiceRate);
    HWAVEOUT device = nullptr;
    const MMRESULT opened = waveOutOpen(&device, WAVE_MAPPER, &format, 0, 0, CALLBACK_NULL);
    if (opened != MMSYSERR_NOERROR) {
        log::Error("talk: the speakers couldn't be opened ({})", opened);
        return;
    }
    device_ = device;
    thread_ = std::thread([this] { Run(); });
}

Playback::~Playback() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
}

void Playback::Add(std::string_view pcm) {
    if (!device_) return;
    std::string bytes = std::move(carry_);
    bytes += pcm;
    carry_.clear();
    if (bytes.size() % 2) carry_ = bytes.back(), bytes.pop_back();
    const size_t count = bytes.size() / 2;
    std::lock_guard lock(mutex_);
    const size_t had = samples_.size();
    samples_.resize(had + count);
    if (count) std::memcpy(samples_.data() + had, bytes.data(), count * 2);
}

// Hands the device short blocks, few at a time, so a turn of the head is heard at once.
void Playback::Run() {
    constexpr size_t kBlock = kVoiceRate / 50;  // 20 ms
    constexpr size_t kAhead = kVoiceRate / 5;   // before the first word, and after the stream ran dry
    const HWAVEOUT device = static_cast<HWAVEOUT>(device_);
    std::array<std::array<int16_t, kBlock * 2>, 6> data{};
    std::array<WAVEHDR, 6> headers{};
    for (size_t i = 0; i < headers.size(); ++i) {
        headers[i].lpData = reinterpret_cast<char*>(data[i].data());
        headers[i].dwBufferLength = DWORD(kBlock * 4);
        waveOutPrepareHeader(device, &headers[i], sizeof(WAVEHDR));
        headers[i].dwFlags |= WHDR_DONE;
    }
    Spatial spatial(kVoiceRate);
    size_t next = 0, at = 0;
    bool flowing = false;
    while (!stop_) {
        const bool idle = std::all_of(headers.begin(), headers.end(), [](const WAVEHDR& h) { return (h.dwFlags & WHDR_DONE) != 0; });
        if (idle) flowing = false;
        while (headers[next].dwFlags & WHDR_DONE) {
            std::array<int16_t, kBlock> mono{};
            {
                std::lock_guard lock(mutex_);
                const size_t left = samples_.size() - at;
                if (!left && complete_) {
                    if (idle) heard_ = true;
                    break;
                }
                if (!complete_ && left < (flowing ? kBlock : kAhead)) break;
                const size_t count = std::min(left, kBlock);
                std::copy_n(samples_.begin() + ptrdiff_t(at), count, mono.begin());
                at += count;
            }
            flowing = true;
            spatial.Mix(mono.data(), kBlock, place_(), data[next].data());
            headers[next].dwFlags &= ~DWORD(WHDR_DONE);
            waveOutWrite(device, &headers[next], sizeof(WAVEHDR));
            next = (next + 1) % headers.size();
        }
        Sleep(5);
    }
    waveOutReset(device);
    for (WAVEHDR& h : headers) waveOutUnprepareHeader(device, &h, sizeof(WAVEHDR));
    waveOutClose(device);
}

void Playback::Finish(const std::function<bool()>& cancelled) {
    {
        std::lock_guard lock(mutex_);
        complete_ = true;
    }
    while (device_ && !heard_ && !(cancelled && cancelled())) Sleep(10);
}

}  // namespace af::talk
