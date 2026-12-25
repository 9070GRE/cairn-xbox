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
class Nv2aPgraph;

// Original Xbox NV2A register aperture: physical 0xFD000000..0xFDFFFFFF
// (16 MiB). Phase 5 modelled the minimal 2D display path; phase 7 adds the
// CAIRNX pushbuffer submission registers that feed Nv2aPgraph (PFIFO method
// decoder + basic NV097 3D state + software rasteriser in nv2a_pgraph.hpp).
// The real PFIFO channel/RAMHT/context object machinery is still not modelled.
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

// Phase-7 NV2A pushbuffer submission (CAIRNX extension registers at unused
// NV2A offsets):
//   0xFD700010 PUSH_BUFFER_ADDRESS — guest RAM offset of a 4-byte aligned
//                                    PFIFO method-0 pushbuffer (low 2 bits masked)
//   0xFD700014 PUSH_BUFFER_LENGTH  — length in 32-bit words (1..16384)
//   0xFD700018 PUSH_BUFFER_KICK    — write non-zero to submit the staged
//                                    address/length pair to Nv2aPgraph. The
//                                    buffer is decoded and rendered at render
//                                    time by RuntimeSession::syncFramebuffer().
// Real NV2A PFIFO DMA_PUT/DMA_GET (0xFD003240/0xFD003244) are stored stubs
// that read back what was written: executing them would require RAMHT channel
// objects and context switching, which CAIRNX does not implement yet.
inline constexpr std::uint32_t kNv2aRegPfifoDmaPut = 0xFD003240U;
inline constexpr std::uint32_t kNv2aRegPfifoDmaGet = 0xFD003244U;
inline constexpr std::uint32_t kNv2aRegCairnPushBufferAddress = 0xFD700010U;
inline constexpr std::uint32_t kNv2aRegCairnPushBufferLength = 0xFD700014U;
inline constexpr std::uint32_t kNv2aRegCairnPushBufferKick = 0xFD700018U; 

inline constexpr std::uint32_t kNv2aDefaultFbWidth = 640U;
inline constexpr std::uint32_t kNv2aDefaultFbHeight = 480U;
inline constexpr std::uint32_t kNv2aMinFbWidth = 16U;
inline constexpr std::uint32_t kNv2aMinFbHeight = 16U;
inline constexpr std::uint32_t kNv2aMaxFbWidth = 640U;
inline constexpr std::uint32_t kNv2aMaxFbHeight = 480U;

// PCRTC_START keeps only the low 26 bits of the 64 MiB guest RAM offset and
// is aligned down to a 4-byte pixel boundary.
inline constexpr std::uint32_t kNv2aStartMask = 0x03FFFFFCU;

// Phase-10 save-state snapshot of the 2D register model (all registers a
// guest can observe through MMIO: PCRTC_START/INTR, PFB_CFG0, resolution,
// PFIFO DMA stubs, staged pushbuffer registers, PRAMDAC window and misc stubs).
struct Nv2a2DState {
    std::uint32_t pcrtcIntr = 0;
    std::uint32_t pcrtcIntrEn = 0;
    std::uint32_t pcrtcStart = 0;
    std::uint32_t pfbCfg0 = 0;
    std::uint32_t width = kNv2aDefaultFbWidth;
    std::uint32_t height = kNv2aDefaultFbHeight;
    bool enabled = false;
    bool dirty = false;
    std::uint32_t pfifoDmaPut = 0;
    std::uint32_t pfifoDmaGet = 0;
    std::uint32_t pushBufferAddress = 0;
    std::uint32_t pushBufferLength = 0;
    std::array<std::uint32_t, 64> pramdac{};
    std::vector<std::pair<std::uint32_t, std::uint32_t>> misc;
};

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

    // Phase-7 PGRAPH hookup: when attached, a PUSH_BUFFER_KICK write submits
    // the staged {address, length} pushbuffer to the PGRAPH for render-time
    // execution. The device is not owned and must outlive this Nv2a2D.
    void attachPgraph(Nv2aPgraph* pgraph) noexcept { pgraph_ = pgraph; }
    [[nodiscard]] Nv2aPgraph* pgraph() const noexcept { return pgraph_; }
    [[nodiscard]] std::uint32_t pfifoDmaPut() const noexcept { return pfifoDmaPut_; }
    [[nodiscard]] std::uint32_t pfifoDmaGet() const noexcept { return pfifoDmaGet_; }
    [[nodiscard]] std::uint32_t pushBufferAddress() const noexcept { return pushBufferAddress_; }
    [[nodiscard]] std::uint32_t pushBufferLength() const noexcept { return pushBufferLength_; }
    [[nodiscard]] std::uint64_t pushBuffersSubmitted() const noexcept { return pushBuffersSubmitted_; }
    [[nodiscard]] std::uint64_t pushBuffersRejected() const noexcept { return pushBuffersRejected_; }

    // Restores power-on defaults (unused NV2A offsets read as zero).
    void reset() noexcept;

    // Phase-10 save-state support. saveState() copies every guest-visible
    // register; isValidState()/restoreState() validate before mutating (safe
    // framebuffer offset, resolution bounds, misc register count).
    [[nodiscard]] Nv2a2DState saveState() const;
    [[nodiscard]] static bool isValidState(const Nv2a2DState& state, std::size_t guestRamSize) noexcept;
    [[nodiscard]] bool restoreState(const Nv2a2DState& state) noexcept;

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
    Nv2aPgraph* pgraph_ = nullptr;
    std::uint32_t pfifoDmaPut_ = 0;
    std::uint32_t pfifoDmaGet_ = 0;
    std::uint32_t pushBufferAddress_ = 0;
    std::uint32_t pushBufferLength_ = 0;
    std::uint64_t pushBuffersSubmitted_ = 0;
    std::uint64_t pushBuffersRejected_ = 0;
    std::vector<std::uint32_t> scratch_;
};

}  // namespace cairn
