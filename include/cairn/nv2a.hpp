#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace cairn {

class Framebuffer;
class GuestMemory;

// Original Xbox NV2A register aperture: physical 0xFD000000..0xFDFFFFFF
// (16 MiB). Only the minimal 2D display path is modelled here; the 3D
// PGRAPH shader pipeline is still future work.
inline constexpr std::uint32_t kNv2aMmioBase = 0xFD000000U;
inline constexpr std::uint32_t kNv2aMmioEnd = 0xFE000000U;  // exclusive
inline constexpr std::uint32_t kNv2aMmioSize = kNv2aMmioEnd - kNv2aMmioBase;

// Minimal 2D register subset.
inline constexpr std::uint32_t kNv2aRegPcrtcIntr = 0xFD600100U;    // PCRTC_INTR (stored)
inline constexpr std::uint32_t kNv2aRegPcrtcIntrEn = 0xFD600140U;  // PCRTC_INTR_EN (stored)
inline constexpr std::uint32_t kNv2aRegPcrtcStart = 0xFD600800U;   // PCRTC_START: linear XRGB8888/ARGB8888 framebuffer offset in guest RAM
inline constexpr std::uint32_t kNv2aRegPfbCfg0 = 0xFD100200U;      // PFB_CFG0 (stored)
inline constexpr std::uint32_t kNv2aRegPramdacBase = 0xFD680000U;  // PRAMDAC stub window (0xFD680000..0xFD6800FF)
inline constexpr std::uint32_t kNv2aPramdacWindowSize = 0x100U;

// CAIRNX extension registers (unused NV2A offsets) for an optional 2D
// resolution. Defaults are 640x480; values outside the safe bounds below are
// rejected and the previous value is kept.
inline constexpr std::uint32_t kNv2aRegCairnWidth = 0xFD700000U;
inline constexpr std::uint32_t kNv2aRegCairnHeight = 0xFD700004U;

inline constexpr std::uint32_t kNv2aDefaultFbWidth = 640U;
inline constexpr std::uint32_t kNv2aDefaultFbHeight = 480U;
inline constexpr std::uint32_t kNv2aMinFbWidth = 16U;
inline constexpr std::uint32_t kNv2aMinFbHeight = 16U;
inline constexpr std::uint32_t kNv2aMaxFbWidth = 640U;
inline constexpr std::uint32_t kNv2aMaxFbHeight = 480U;

// PCRTC_START keeps only the low 26 bits of the 64 MiB guest RAM offset and
// is aligned down to a 4-byte pixel boundary.
inline constexpr std::uint32_t kNv2aStartMask = 0x03FFFFFCU;

// Minimal NV2A 2D display engine. It sits on the guest memory bus: any access
// inside 0xFD000000..0xFDFFFFFF is routed here by GuestMemory (and therefore by
// X86Interpreter and KernelHle) instead of hitting the 64 MiB RAM bounds
// check. Guest writes to PCRTC_START select a linear 32-bit XRGB8888/ARGB8888
// framebuffer inside guest RAM; flushToFramebuffer() copies it into a host
// Framebuffer and is meant to be called at render time (30 fps), not once per
// guest step, so the low-end phone CPU stays free.
class Nv2a2D final {
public:
    explicit Nv2a2D(std::size_t guestRamSize = 64U * 1024U * 1024U) noexcept;

    // Address routing helpers for the 16 MiB NV2A aperture.
    [[nodiscard]] static bool isMmioAddress(std::uint32_t address) noexcept;
    [[nodiscard]] static bool isMmioRange(std::uint32_t address, std::size_t length) noexcept;

    // MMIO bus access (absolute guest physical address). Supports 1/2/4-byte
    // accesses (and arbitrary in-aperture lengths by byte decomposition).
    // Returns false for addresses outside the aperture or spanning past its
    // end, which callers report as a memory fault.
    bool mmioRead(std::uint32_t address, std::span<std::byte> destination) const noexcept;
    bool mmioWrite(std::uint32_t address, std::span<const std::byte> source) noexcept;

    [[nodiscard]] std::uint32_t pcrtcStart() const noexcept { return pcrtcStart_; }
    [[nodiscard]] std::uint32_t pcrtcIntr() const noexcept { return pcrtcIntr_; }
    [[nodiscard]] std::uint32_t pcrtcIntrEn() const noexcept { return pcrtcIntrEn_; }
    [[nodiscard]] std::uint32_t pfbCfg0() const noexcept { return pfbCfg0_; }
    [[nodiscard]] std::uint32_t width() const noexcept { return width_; }
    [[nodiscard]] std::uint32_t height() const noexcept { return height_; }
    [[nodiscard]] std::uint32_t frameBytes() const noexcept {
        return width_ * height_ * 4U;
    }

    // True once a valid PCRTC_START has been written (the 2D output is on).
    [[nodiscard]] bool enabled() const noexcept { return enabled_; }
    // True when the register configuration changed since the last flush.
    [[nodiscard]] bool dirty() const noexcept { return dirty_; }

    // Copies the guest framebuffer (width x height 32-bit pixels starting at
    // PCRTC_START) from guest RAM into the Framebuffer through
    // presentGuestBuffer() (guest output becomes active). XRGB8888 pixels with
    // a zero top byte are promoted to opaque ARGB8888 (alpha 0xFF). Returns
    // false (and leaves the Framebuffer untouched) when PCRTC_START is not
    // enabled or the selected range does not fit in guest RAM.
    bool flushToFramebuffer(const GuestMemory& memory, Framebuffer& framebuffer);

    [[nodiscard]] std::uint64_t mmioReads() const noexcept { return mmioReads_; }
    [[nodiscard]] std::uint64_t mmioWrites() const noexcept { return mmioWrites_; }
    [[nodiscard]] std::uint32_t rejectedWrites() const noexcept { return rejectedWrites_; }
    [[nodiscard]] std::uint64_t framesFlushed() const noexcept { return framesFlushed_; }

    // Restores power-on defaults (unused NV2A offsets read as zero).
    void reset() noexcept;

private:
    [[nodiscard]] std::uint32_t readRegister(std::uint32_t alignedAddress) const noexcept;
    void writeRegister(std::uint32_t alignedAddress, std::uint32_t value) noexcept;

    static constexpr std::size_t kMaxMiscRegisters = 128;

    std::size_t ramSize_;
    std::uint32_t pcrtcIntr_ = 0;
    std::uint32_t pcrtcIntrEn_ = 0;
    std::uint32_t pcrtcStart_ = 0;
    std::uint32_t pfbCfg0_ = 0;
    std::uint32_t width_ = kNv2aDefaultFbWidth;
    std::uint32_t height_ = kNv2aDefaultFbHeight;
    bool enabled_ = false;
    bool dirty_ = false;
    std::array<std::uint32_t, 64> pramdac_{};
    std::array<std::pair<std::uint32_t, std::uint32_t>, kMaxMiscRegisters> misc_{};
    std::size_t miscCount_ = 0;
    mutable std::uint64_t mmioReads_ = 0;
    mutable std::uint64_t mmioWrites_ = 0;
    std::uint32_t rejectedWrites_ = 0;
    std::uint64_t framesFlushed_ = 0;
    std::vector<std::uint32_t> scratch_;
};

}  // namespace cairn
