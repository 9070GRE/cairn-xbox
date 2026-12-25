#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

namespace cairn {

// CAIRNX phase-8 audio constants: fixed 48 kHz, stereo, signed 16-bit PCM.
inline constexpr std::uint32_t kAudioSampleRate = 48000;
inline constexpr std::uint32_t kAudioChannels = 2;
inline constexpr std::uint32_t kAudioBytesPerFrame = 4;  // 2 channels * int16_t

// Thread-safe fixed-format (48 kHz stereo int16) PCM ring buffer shared by
// the guest-side audio HLE hooks (producer) and the Android AudioTrack thread
// (consumer). It is intentionally simple and allocation-free on the hot path:
// writeSamples() drops frames that do not fit (counting an overrun) and
// readSamples() fills any shortfall with silence (counting an underrun), so a
// slow low-end phone never blocks or tears the guest audio path.
class AudioBuffer final {
public:
    static constexpr std::size_t kDefaultCapacityFrames = 48000;       // 1.0 s at 48 kHz
    static constexpr std::size_t kMinCapacityFrames = 256;
    static constexpr std::size_t kMaxCapacityFrames = kAudioSampleRate * 4;  // 4.0 s

    explicit AudioBuffer(std::size_t capacityFrames = kDefaultCapacityFrames);
    ~AudioBuffer() = default;
    AudioBuffer(const AudioBuffer&) = delete;
    AudioBuffer& operator=(const AudioBuffer&) = delete;

    [[nodiscard]] std::size_t capacityFrames() const noexcept { return capacity_; }
    [[nodiscard]] std::size_t availableFrames() const;
    [[nodiscard]] std::size_t freeFrames() const;

    // Appends interleaved stereo frames. When fewer than `frames` slots are
    // free, the first frames that fit are stored, the rest are counted as
    // overrun frames, and the number of frames actually stored is returned.
    std::size_t writeSamples(const int16_t* interleaved, std::size_t frames);

    // Reads up to `frames` interleaved stereo frames. Any shortfall is filled
    // with silence (counted as underrun frames) and the output gain / mute
    // settings are applied to the whole block. Returns the number of *real*
    // buffered frames that were read (0 when only silence was produced).
    std::size_t readSamples(int16_t* out, std::size_t frames);

    // Output gain stage: volume 0.0..1.0, muted forces silence. Read on the
    // consumer side so Android changes take effect immediately.
    void setMuted(bool muted) noexcept { muted_.store(muted, std::memory_order_relaxed); }
    [[nodiscard]] bool muted() const noexcept { return muted_.load(std::memory_order_relaxed); }
    void setVolume(float volume) noexcept;  // clamped to [0, 1]
    [[nodiscard]] float volume() const noexcept { return volume_.load(std::memory_order_relaxed); }

    // In-place gain for interleaved stereo PCM: mute -> zeros, volume 0 -> zeros,
    // volume 1 -> unchanged. Samples are rounded and clamped to int16 range.
    static void applyGain(int16_t* interleaved, std::size_t frames, float volume, bool muted) noexcept;
    void applyGain(int16_t* interleaved, std::size_t frames) const noexcept;

    // Test tone generator: sine (or square) wave at `freqHz`, written to both
    // channels with a safe 0.35 full-scale amplitude. Caller owns the buffer.
    static void generateTone(int16_t* interleaved, std::size_t frames, std::uint32_t freqHz,
                             std::uint32_t sampleRate = kAudioSampleRate, bool square = false,
                             float amplitude = 0.35f) noexcept;

    // Generates `durationMs` of a 48 kHz test tone and writes it into the ring
    // buffer (subject to free space). Returns frames actually written.
    std::size_t generateTestTone(std::uint32_t freqHz, std::uint32_t durationMs,
                                 bool square = false);

    [[nodiscard]] std::uint64_t overrunFrames() const noexcept {
        return overrunFrames_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint64_t underrunFrames() const noexcept {
        return underrunFrames_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint64_t writtenFrames() const noexcept {
        return writtenFrames_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint64_t readFrames() const noexcept {
        return readFrames_.load(std::memory_order_relaxed);
    }

    // Clears buffered samples and statistics. Volume / mute settings stay.
    void reset();

private:
    mutable std::mutex mutex_;
    std::vector<int16_t> samples_;  // capacity_ * kAudioChannels interleaved samples
    std::size_t capacity_ = 0;      // frames
    std::size_t readIndex_ = 0;     // frame index of the oldest buffered frame
    std::size_t writeIndex_ = 0;    // frame index of the next free slot
    std::size_t buffered_ = 0;      // frames currently buffered
    std::atomic<bool> muted_{false};
    std::atomic<float> volume_{1.0f};
    std::atomic<std::uint64_t> overrunFrames_{0};
    std::atomic<std::uint64_t> underrunFrames_{0};
    std::atomic<std::uint64_t> writtenFrames_{0};
    std::atomic<std::uint64_t> readFrames_{0};
};

// Converts interleaved stereo 16-bit PCM from `sourceRate` to `targetRate`
// (default 48 kHz) with linear interpolation. Used by the CairnAudioSubmit HLE
// hook as the guest PCM submit helper; returns an empty vector for invalid
// arguments. A rate equal to the target returns a plain copy.
[[nodiscard]] std::vector<int16_t> resampleStereoLinear(const int16_t* interleaved,
                                                        std::size_t frames,
                                                        std::uint32_t sourceRate,
                                                        std::uint32_t targetRate = kAudioSampleRate);

// Minimal MCPX APU / AC'97 codec register placeholder (phase 8).
//
// IMPORTANT: this is NOT a real AC'97 codec or MCPX APU DSP emulation. CAIRNX
// only keeps a few mixer/codec registers its audio HLE hooks touch so later
// phases have a base to build the real Xbox APU (AC'97 + DSP + DirectSound)
// on. The register window is nominal and is not wired into guest MMIO yet.
class ApuState final {
public:
    static constexpr std::uint32_t kRegControl = 0x00;       // bit0 enable, bit1 global mute
    static constexpr std::uint32_t kRegPcmOutVolume = 0x04;  // left 16-bit | right << 16
    static constexpr std::uint32_t kRegSampleRate = 0x08;    // PCM output rate in Hz
    static constexpr std::uint32_t kRegStatus = 0x0C;        // read-only: bit0 buffer attached
    static constexpr std::uint32_t kWindowSize = 0x10;
    static constexpr std::uint32_t kMinSampleRate = 8000;
    static constexpr std::uint32_t kMaxSampleRate = 96000;

    ApuState();

    void reset() noexcept;
    // Returns true when the offset is a valid register and the value was
    // accepted (status is read-only). Out-of-window offsets are ignored.
    bool writeRegister(std::uint32_t offset, std::uint32_t value) noexcept;
    [[nodiscard]] std::uint32_t readRegister(std::uint32_t offset) const noexcept;

    void setAttached(bool attached) noexcept;
    void setSampleRate(std::uint32_t rate) noexcept;
    void setEnabled(bool enabled) noexcept;
    void setGlobalMute(bool muted) noexcept;
    [[nodiscard]] bool enabled() const noexcept;
    [[nodiscard]] bool globalMute() const noexcept;
    [[nodiscard]] bool attached() const noexcept;
    [[nodiscard]] std::uint32_t sampleRate() const noexcept;
    [[nodiscard]] std::uint32_t pcmOutVolume() const noexcept;

private:
    mutable std::mutex mutex_;
    std::uint32_t control_ = 1U;                // enabled, not muted
    std::uint32_t pcmOutVolume_ = 0xFFFFFFFFU;  // left/right full scale
    std::uint32_t sampleRate_ = kAudioSampleRate;
    bool attached_ = false;
};

}  // namespace cairn
