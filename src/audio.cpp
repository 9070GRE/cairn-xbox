#include "cairn/audio.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace cairn {

namespace {

constexpr double kPi = 3.14159265358979323846;

int16_t clampSample(long value) noexcept {
    if (value > 32767L) {
        return static_cast<int16_t>(32767);
    }
    if (value < -32768L) {
        return static_cast<int16_t>(-32768);
    }
    return static_cast<int16_t>(value);
}

float clampVolume(float volume) noexcept {
    if (!(volume >= 0.0f)) {  // also catches NaN
        return 0.0f;
    }
    if (volume > 1.0f) {
        return 1.0f;
    }
    return volume;
}

}  // namespace

AudioBuffer::AudioBuffer(std::size_t capacityFrames) {
    capacity_ = std::clamp(capacityFrames, kMinCapacityFrames, kMaxCapacityFrames);
    samples_.assign(capacity_ * kAudioChannels, 0);
}

std::size_t AudioBuffer::availableFrames() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return buffered_;
}

std::size_t AudioBuffer::freeFrames() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return capacity_ - buffered_;
}

std::size_t AudioBuffer::writeSamples(const int16_t* interleaved, std::size_t frames) {
    if (interleaved == nullptr || frames == 0) {
        return 0;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const std::size_t free = capacity_ - buffered_;
    const std::size_t toWrite = std::min(frames, free);
    const std::size_t dropped = frames - toWrite;

    // Copy in at most two runs because the ring may wrap.
    std::size_t remaining = toWrite;
    std::size_t srcFrame = 0;
    while (remaining > 0) {
        const std::size_t chunk = std::min(remaining, capacity_ - writeIndex_);
        std::memcpy(samples_.data() + writeIndex_ * kAudioChannels,
                    interleaved + srcFrame * kAudioChannels,
                    chunk * kAudioChannels * sizeof(int16_t));
        writeIndex_ = (writeIndex_ + chunk) % capacity_;
        srcFrame += chunk;
        remaining -= chunk;
    }
    buffered_ += toWrite;
    writtenFrames_.fetch_add(toWrite, std::memory_order_relaxed);
    overrunFrames_.fetch_add(dropped, std::memory_order_relaxed);
    return toWrite;
}

std::size_t AudioBuffer::readSamples(int16_t* out, std::size_t frames) {
    if (out == nullptr || frames == 0) {
        return 0;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const std::size_t got = std::min(frames, buffered_);

    std::size_t remaining = got;
    std::size_t dstFrame = 0;
    while (remaining > 0) {
        const std::size_t chunk = std::min(remaining, capacity_ - readIndex_);
        std::memcpy(out + dstFrame * kAudioChannels,
                    samples_.data() + readIndex_ * kAudioChannels,
                    chunk * kAudioChannels * sizeof(int16_t));
        readIndex_ = (readIndex_ + chunk) % capacity_;
        dstFrame += chunk;
        remaining -= chunk;
    }
    buffered_ -= got;
    if (got < frames) {
        // Underrun: fill the shortfall with silence so the consumer always
        // gets a full, click-free block.
        const std::size_t missing = frames - got;
        std::memset(out + got * kAudioChannels, 0,
                    missing * kAudioChannels * sizeof(int16_t));
        underrunFrames_.fetch_add(missing, std::memory_order_relaxed);
    }
    readFrames_.fetch_add(got, std::memory_order_relaxed);

    applyGain(out, frames, volume_.load(std::memory_order_relaxed),
              muted_.load(std::memory_order_relaxed));
    return got;
}

void AudioBuffer::setVolume(float volume) noexcept {
    volume_.store(clampVolume(volume), std::memory_order_relaxed);
}

void AudioBuffer::applyGain(int16_t* interleaved, std::size_t frames, float volume,
                            bool muted) noexcept {
    if (interleaved == nullptr || frames == 0) {
        return;
    }
    const float gain = clampVolume(volume);
    if (muted || gain <= 0.0f) {
        std::memset(interleaved, 0, frames * kAudioChannels * sizeof(int16_t));
        return;
    }
    if (gain >= 1.0f) {
        return;  // unity gain: leave samples untouched
    }
    const std::size_t count = frames * kAudioChannels;
    for (std::size_t i = 0; i < count; ++i) {
        const long scaled = std::lround(static_cast<double>(interleaved[i]) * gain);
        interleaved[i] = clampSample(scaled);
    }
}

void AudioBuffer::applyGain(int16_t* interleaved, std::size_t frames) const noexcept {
    applyGain(interleaved, frames, volume_.load(std::memory_order_relaxed),
              muted_.load(std::memory_order_relaxed));
}

void AudioBuffer::generateTone(int16_t* interleaved, std::size_t frames, std::uint32_t freqHz,
                               std::uint32_t sampleRate, bool square, float amplitude) noexcept {
    if (interleaved == nullptr || frames == 0) {
        return;
    }
    const std::uint32_t rate = sampleRate == 0 ? kAudioSampleRate : sampleRate;
    const float amp = std::clamp(amplitude, 0.0f, 1.0f);
    const double amplitudeCounts = static_cast<double>(amp) * 32767.0;
    const double step = 2.0 * kPi * static_cast<double>(freqHz) / static_cast<double>(rate);
    for (std::size_t i = 0; i < frames; ++i) {
        const double phase = step * static_cast<double>(i);
        double wave = 0.0;
        if (freqHz > 0 && amp > 0.0f) {
            if (square) {
                wave = std::sin(phase) >= 0.0 ? 1.0 : -1.0;
            } else {
                wave = std::sin(phase);
            }
        }
        const int16_t value = clampSample(std::lround(wave * amplitudeCounts));
        interleaved[i * kAudioChannels] = value;
        interleaved[i * kAudioChannels + 1] = value;
    }
}

std::size_t AudioBuffer::generateTestTone(std::uint32_t freqHz, std::uint32_t durationMs,
                                          bool square) {
    if (durationMs == 0) {
        return 0;
    }
    const std::uint64_t totalFrames =
        static_cast<std::uint64_t>(kAudioSampleRate) * durationMs / 1000ULL;
    if (totalFrames == 0) {
        return 0;
    }
    constexpr std::size_t kChunkFrames = 1024;
    const float amplitude = 0.35f;
    const double amplitudeCounts = static_cast<double>(amplitude) * 32767.0;
    const double step =
        2.0 * kPi * static_cast<double>(freqHz) / static_cast<double>(kAudioSampleRate);
    std::vector<int16_t> chunk(kChunkFrames * kAudioChannels);
    std::size_t written = 0;
    std::uint64_t generated = 0;
    while (generated < totalFrames) {
        const std::size_t count = static_cast<std::size_t>(
            std::min<std::uint64_t>(kChunkFrames, totalFrames - generated));
        for (std::size_t i = 0; i < count; ++i) {
            const double phase = step * static_cast<double>(generated + i);
            double wave = 0.0;
            if (freqHz > 0) {
                wave = square ? (std::sin(phase) >= 0.0 ? 1.0 : -1.0) : std::sin(phase);
            }
            const int16_t value = clampSample(std::lround(wave * amplitudeCounts));
            chunk[i * kAudioChannels] = value;
            chunk[i * kAudioChannels + 1] = value;
        }
        written += writeSamples(chunk.data(), count);
        generated += count;
    }
    return written;
}

void AudioBuffer::reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::fill(samples_.begin(), samples_.end(), static_cast<int16_t>(0));
    readIndex_ = 0;
    writeIndex_ = 0;
    buffered_ = 0;
    overrunFrames_.store(0, std::memory_order_relaxed);
    underrunFrames_.store(0, std::memory_order_relaxed);
    writtenFrames_.store(0, std::memory_order_relaxed);
    readFrames_.store(0, std::memory_order_relaxed);
}

std::vector<int16_t> resampleStereoLinear(const int16_t* interleaved, std::size_t frames,
                                          std::uint32_t sourceRate, std::uint32_t targetRate) {
    if (interleaved == nullptr || frames == 0 || sourceRate == 0 || targetRate == 0) {
        return {};
    }
    const std::size_t samples = frames * kAudioChannels;
    if (sourceRate == targetRate) {
        return std::vector<int16_t>(interleaved, interleaved + samples);
    }
    const std::uint64_t outFrames64 =
        static_cast<std::uint64_t>(frames) * static_cast<std::uint64_t>(targetRate) /
        static_cast<std::uint64_t>(sourceRate);
    if (outFrames64 == 0) {
        return {};
    }
    const std::size_t outFrames = static_cast<std::size_t>(outFrames64);
    std::vector<int16_t> out(outFrames * kAudioChannels, 0);
    const double ratio = static_cast<double>(sourceRate) / static_cast<double>(targetRate);
    for (std::size_t i = 0; i < outFrames; ++i) {
        const double position = static_cast<double>(i) * ratio;
        const std::size_t i0 = static_cast<std::size_t>(position);
        const std::size_t i1 = std::min(i0 + 1, frames - 1);
        const double frac = position - static_cast<double>(i0);
        for (std::uint32_t ch = 0; ch < kAudioChannels; ++ch) {
            const double a = static_cast<double>(interleaved[i0 * kAudioChannels + ch]);
            const double b = static_cast<double>(interleaved[i1 * kAudioChannels + ch]);
            const double value = a + (b - a) * frac;
            out[i * kAudioChannels + ch] = clampSample(std::lround(value));
        }
    }
    return out;
}

// --- Minimal MCPX APU / AC'97 register placeholder -------------------------

ApuState::ApuState() {
    reset();
}

void ApuState::reset() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    control_ = 1U;
    pcmOutVolume_ = 0xFFFFFFFFU;
    sampleRate_ = kAudioSampleRate;
    attached_ = false;
}

bool ApuState::writeRegister(std::uint32_t offset, std::uint32_t value) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    switch (offset) {
        case kRegControl:
            control_ = value & 0x3U;
            return true;
        case kRegPcmOutVolume:
            pcmOutVolume_ = value;
            return true;
        case kRegSampleRate:
            if (value < kMinSampleRate || value > kMaxSampleRate) {
                return false;
            }
            sampleRate_ = value;
            return true;
        case kRegStatus:
            return false;  // read-only
        default:
            return false;
    }
}

std::uint32_t ApuState::readRegister(std::uint32_t offset) const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    switch (offset) {
        case kRegControl:
            return control_;
        case kRegPcmOutVolume:
            return pcmOutVolume_;
        case kRegSampleRate:
            return sampleRate_;
        case kRegStatus:
            return attached_ ? 1U : 0U;
        default:
            return 0U;
    }
}

void ApuState::setAttached(bool attached) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    attached_ = attached;
}

void ApuState::setSampleRate(std::uint32_t rate) noexcept {
    if (rate < kMinSampleRate || rate > kMaxSampleRate) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    sampleRate_ = rate;
}

void ApuState::setEnabled(bool enabled) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (enabled) {
        control_ |= 0x1U;
    } else {
        control_ &= ~0x1U;
    }
}

void ApuState::setGlobalMute(bool muted) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (muted) {
        control_ |= 0x2U;
    } else {
        control_ &= ~0x2U;
    }
}

bool ApuState::enabled() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return (control_ & 0x1U) != 0U;
}

bool ApuState::globalMute() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return (control_ & 0x2U) != 0U;
}

bool ApuState::attached() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return attached_;
}

std::uint32_t ApuState::sampleRate() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return sampleRate_;
}

std::uint32_t ApuState::pcmOutVolume() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return pcmOutVolume_;
}

}  // namespace cairn
