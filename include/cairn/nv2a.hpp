#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cairn {

class Framebuffer;
class GuestMemory;
class Nv2aPgraph;

// Original Xbox NV2A register aperture: physical 0xFD000000..0xFDFFFFFF
// (16 MiB). CAIRNX models:
//   - the 2D display path (PCRTC_START -> linear framebuffer, phase 5);
//   - the PGRAPH pushbuffer path (decoded into Nv2aPgraph, phase 7);
//   - phase 14: the real pfifo DMA pusher (NV_USER DMA_PUT doorbell, PRAMIN
//     instance memory, RAMHT object handles, method-0 pushbuffer packets,
//     PFIFO/PGRAPH/PCRTC/PMC interrupt state) that nxdk's pbkit drives.
inline constexpr std::uint32_t kNv2aMmioBase = 0xFD000000U;
inline constexpr std::uint32_t kNv2aMmioEnd = 0xFE000000U;  // exclusive
inline constexpr std::uint32_t kNv2aMmioSize = kNv2aMmioEnd - kNv2aMmioBase;

// --- Absolute register addresses used by earlier phases ---------------------
inline constexpr std::uint32_t kNv2aRegPcrtcIntr = 0xFD600100U;    // PCRTC_INTR_0
inline constexpr std::uint32_t kNv2aRegPcrtcIntrEn = 0xFD600140U;  // PCRTC_INTR_EN_0
inline constexpr std::uint32_t kNv2aRegPcrtcStart = 0xFD600800U;   // PCRTC_START
inline constexpr std::uint32_t kNv2aRegPfbCfg0 = 0xFD100200U;      // PFB_CFG0
inline constexpr std::uint32_t kNv2aRegPramdacBase = 0xFD680000U;  // PRAMDAC window
inline constexpr std::uint32_t kNv2aPramdacWindowSize = 0x100U;
inline constexpr std::uint32_t kNv2aRegPfifoDmaPut = 0xFD003240U;  // PFIFO_CACHE1_DMA_PUT
inline constexpr std::uint32_t kNv2aRegPfifoDmaGet = 0xFD003244U;  // PFIFO_CACHE1_DMA_GET

// CAIRNX extension registers (unused NV2A offsets) for an optional 2D
// resolution. Defaults are 640x480; values outside the safe bounds below are
// rejected and the previous value is kept.
inline constexpr std::uint32_t kNv2aRegCairnWidth = 0xFD700000U;
inline constexpr std::uint32_t kNv2aRegCairnHeight = 0xFD700004U;

// Phase-7 NV2A pushbuffer submission (CAIRNX extension registers at unused
// NV2A offsets). Still supported for synthetic demo XBEs; the real pfifo DMA
// path (phase 14) submits through NV_USER DMA_PUT instead.
inline constexpr std::uint32_t kNv2aRegCairnPushBufferAddress = 0xFD700010U;
inline constexpr std::uint32_t kNv2aRegCairnPushBufferLength = 0xFD700014U;
inline constexpr std::uint32_t kNv2aRegCairnPushBufferKick = 0xFD700018U;

// --- Phase-14 register offsets (relative to 0xFD000000) ---------------------
inline constexpr std::uint32_t kNv2aOffPmcIntr0 = 0x000100U;
inline constexpr std::uint32_t kNv2aOffPmcIntrEn0 = 0x000140U;
inline constexpr std::uint32_t kNv2aOffPmcEnable = 0x000200U;
inline constexpr std::uint32_t kNv2aOffPbusPciNv1 = 0x001804U;
inline constexpr std::uint32_t kNv2aOffPbusPciNv19 = 0x00184CU;
inline constexpr std::uint32_t kNv2aOffPfbCfg0 = 0x100200U;
inline constexpr std::uint32_t kNv2aOffPfbWcCache = 0x100410U;
inline constexpr std::uint32_t kNv2aOffPfifoRunoutStatus = 0x002400U;
inline constexpr std::uint32_t kNv2aOffPfifoCaches = 0x002500U;
inline constexpr std::uint32_t kNv2aOffPfifoMode = 0x002504U;
inline constexpr std::uint32_t kNv2aOffPfifoRamht = 0x002210U;
inline constexpr std::uint32_t kNv2aOffPfifoC1Push0 = 0x003200U;
inline constexpr std::uint32_t kNv2aOffPfifoC1Push1 = 0x003204U;
inline constexpr std::uint32_t kNv2aOffPfifoC1Put = 0x003210U;
inline constexpr std::uint32_t kNv2aOffPfifoC1Status = 0x003214U;
inline constexpr std::uint32_t kNv2aOffPfifoC1DmaPush = 0x003220U;
inline constexpr std::uint32_t kNv2aOffPfifoC1DmaInstance = 0x00322CU;
inline constexpr std::uint32_t kNv2aOffPfifoC1DmaCtl = 0x003230U;
inline constexpr std::uint32_t kNv2aOffPfifoC1DmaPut = 0x003240U;
inline constexpr std::uint32_t kNv2aOffPfifoC1DmaGet = 0x003244U;
inline constexpr std::uint32_t kNv2aOffPfifoC1DmaSubroutine = 0x00324CU;
inline constexpr std::uint32_t kNv2aOffPfifoC1Pull0 = 0x003250U;
inline constexpr std::uint32_t kNv2aOffPfifoC1Get = 0x003270U;
inline constexpr std::uint32_t kNv2aOffPgraphIntr = 0x400100U;
inline constexpr std::uint32_t kNv2aOffPgraphIntrEn = 0x400140U;
inline constexpr std::uint32_t kNv2aOffPgraphNsource = 0x400108U;
inline constexpr std::uint32_t kNv2aOffPgraphStatus = 0x400700U;
inline constexpr std::uint32_t kNv2aOffPgraphTrappedAddr = 0x400704U;
inline constexpr std::uint32_t kNv2aOffPgraphTrappedDataLow = 0x400708U;
inline constexpr std::uint32_t kNv2aOffPgraphFifo = 0x400720U;
inline constexpr std::uint32_t kNv2aOffPgraphParameterA = 0x401A88U;
inline constexpr std::uint32_t kNv2aOffPgraphParameterB = 0x40186CU;
inline constexpr std::uint32_t kNv2aOffPcrtcIntr = 0x600100U;
inline constexpr std::uint32_t kNv2aOffPcrtcIntrEn = 0x600140U;
inline constexpr std::uint32_t kNv2aOffPcrtcStart = 0x600800U;
inline constexpr std::uint32_t kNv2aOffPramdacNvpllCoeff = 0x680500U;
inline constexpr std::uint32_t kNv2aOffPramin = 0x700000U;
inline constexpr std::uint32_t kNv2aPraminSize = 0x100000U;  // 1 MiB instance memory
inline constexpr std::uint32_t kNv2aOffUser = 0x800000U;     // NV_USER (0x800000..0xFFFFFF)
inline constexpr std::uint32_t kNv2aUserSize = 0x800000U;
inline constexpr std::uint32_t kNv2aUserChannels = 32U;

// NV_USER channel doorbell registers (offset inside a channel's 64 KiB slot).
inline constexpr std::uint32_t kNv2aUserDmaPut = 0x0040U;
inline constexpr std::uint32_t kNv2aUserDmaGet = 0x0044U;
inline constexpr std::uint32_t kNv2aUserRef = 0x0048U;

// Bit values (cross-checked against xemu hw/xbox/nv2a/nv2a_regs.h and
// pbkit outer.h).
inline constexpr std::uint32_t kNv2aPmcIntrEn0Inta = 0x00000001U;
inline constexpr std::uint32_t kNv2aPmcIntrPgraph = 0x00001000U;
inline constexpr std::uint32_t kNv2aPmcIntrPcrtc = 0x01000000U;
inline constexpr std::uint32_t kNv2aPmcIntrPfifo = 0x00000100U;
inline constexpr std::uint32_t kNv2aPmcIntrPtimer = 0x00100000U;
inline constexpr std::uint32_t kNv2aPcrtcIntrVblank = 0x00000001U;
inline constexpr std::uint32_t kNv2aPgraphIntrNotify = 0x00000001U;
inline constexpr std::uint32_t kNv2aPgraphIntrContextSwitch = 0x00001000U;
inline constexpr std::uint32_t kNv2aPgraphIntrError = 0x00100000U;
inline constexpr std::uint32_t kNv2aPgraphNsourceNotification = 0x00000001U;
inline constexpr std::uint32_t kNv2aPgraphFifoAccess = 0x00000001U;
inline constexpr std::uint32_t kNv2aPfifoC1StatusLowMark = 0x00000010U;
inline constexpr std::uint32_t kNv2aPfifoC1DmaPushAccess = 0x00000001U;
inline constexpr std::uint32_t kNv2aPfifoC1DmaPushStateBusy = 0x00000010U;
inline constexpr std::uint32_t kNv2aPfifoC1DmaPushStatus = 0x00001000U;
inline constexpr std::uint32_t kNv2aPfifoC1DmaCtlValid = 0x80000000U;
inline constexpr std::uint32_t kNv2aPfbWcCacheFlush = 0x00010000U;
inline constexpr std::uint32_t kNv2aPfbCfg0Part3 = 0x00000003U;
inline constexpr std::uint32_t kNv2aPbusPciNv1BusMaster = 0x00000004U;
inline constexpr std::uint32_t kNv2aPraminDmaBaseMask = 0x03FFFFFCU;
inline constexpr std::uint32_t kNv2aDmaReadLimit = 0x04000000U;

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

// NV2A 2D display engine + phase-14 PFIFO/PGRAPH MMIO device. It sits on the
// guest memory bus: any access inside 0xFD000000..0xFDFFFFFF is routed here
// by GuestMemory (and therefore by X86Interpreter and KernelHle) instead of
// hitting the 64 MiB RAM bounds check.
class Nv2a2D final {
public:
    explicit Nv2a2D(std::size_t guestRamSize = 64U * 1024U * 1024U) noexcept;

    // Address routing helpers for the 16 MiB NV2A aperture.
    [[nodiscard]] static bool isMmioAddress(std::uint32_t address) noexcept;
    [[nodiscard]] static bool isMmioRange(std::uint32_t address, std::size_t length) noexcept;

    // MMIO bus access (absolute guest physical address). The optional
    // GuestMemory pointer lets the phase-14 DMA pusher read pushbuffer words
    // and write PRAMIN-adjacent state; without it (const reads / old callers)
    // the device still answers register reads.
    bool mmioRead(std::uint32_t address, std::span<std::byte> destination) const noexcept;
    bool mmioWrite(std::uint32_t address, std::span<const std::byte> source) noexcept;
    bool mmioWrite(std::uint32_t address,
                   std::span<const std::byte> source,
                   const GuestMemory* memory) noexcept;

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
    [[nodiscard]] std::uint32_t pfifoDmaPut() const noexcept;
    [[nodiscard]] std::uint32_t pfifoDmaGet() const noexcept;
    [[nodiscard]] std::uint32_t pushBufferAddress() const noexcept { return pushBufferAddress_; }
    [[nodiscard]] std::uint32_t pushBufferLength() const noexcept { return pushBufferLength_; }
    [[nodiscard]] std::uint64_t pushBuffersSubmitted() const noexcept { return pushBuffersSubmitted_; }
    [[nodiscard]] std::uint64_t pushBuffersRejected() const noexcept { return pushBuffersRejected_; }

    // --- Phase-14 PFIFO / PRAMIN / interrupt state -------------------------
    // PRAMIN instance memory (1 MiB at MMIO offset 0x700000), exposed for the
    // PGRAPH device and tests.
    [[nodiscard]] std::uint32_t praminRead32(std::uint32_t offset) const noexcept;
    void praminWrite32(std::uint32_t offset, std::uint32_t value) noexcept;
    // Outer-register write by offset from 0xFD000000 (pbkit's VIDEOREG(x) =
    // *(0xFD000000 + x) convention). Used by the PGRAPH FIRE_INTERRUPT
    // PB_SETOUTER subprogram path.
    void outerWrite32(std::uint32_t offset, std::uint32_t value) noexcept;
    [[nodiscard]] std::uint32_t outerRead32(std::uint32_t offset) const noexcept;

    // pfifo DMA pusher counters and status.
    [[nodiscard]] std::uint64_t dmaPushBufferWords() const noexcept { return dmaWordsProcessed_; }
    [[nodiscard]] std::uint64_t dmaPushBufferKicks() const noexcept { return dmaKicks_; }
    [[nodiscard]] std::uint64_t dmaErrors() const noexcept { return dmaErrors_; }
    [[nodiscard]] std::uint32_t ramhtLookups() const noexcept { return ramhtLookups_; }
    [[nodiscard]] bool dmaStalled() const noexcept { return dmaStalled_; }

    // PCRTC vblank: sets PCRTC_INTR VBLANK pending (and thereby the PMC
    // PCRTC pending bit while VBlank interrupts are enabled).
    void triggerVblank() noexcept;
    [[nodiscard]] std::uint32_t pmcIntr0() const noexcept;
    [[nodiscard]] bool irqAsserted() const noexcept;
    [[nodiscard]] std::uint32_t pmcIntrEn0() const noexcept { return pmcIntrEn0_; }

    // Restores power-on defaults (unused NV2A offsets read as zero).
    void reset() noexcept;

    // Phase-10 save-state support. saveState() copies every guest-visible
    // register; isValidState()/restoreState() validate before mutating (safe
    // framebuffer offset, resolution bounds, misc register count).
    [[nodiscard]] Nv2a2DState saveState() const;
    [[nodiscard]] static bool isValidState(const Nv2a2DState& state, std::size_t guestRamSize) noexcept;
    [[nodiscard]] bool restoreState(const Nv2a2DState& state) noexcept;

    // Optional diagnostic trace (host stderr), off by default.
    void setTraceEnabled(bool enabled) noexcept { trace_ = enabled; }
    [[nodiscard]] bool traceEnabled() const noexcept { return trace_; }

private:
    struct ChannelState {
        std::uint32_t dmaPut = 0;
        std::uint32_t dmaGet = 0;
        std::uint32_t ref = 0;
    };

    [[nodiscard]] std::uint32_t readRegister(std::uint32_t alignedAddress) const noexcept;
    void writeRegister(std::uint32_t alignedAddress, std::uint32_t value) noexcept;
    void writeRegisterWithMemory(std::uint32_t alignedAddress,
                                 std::uint32_t value,
                                 const GuestMemory* memory) noexcept;
    [[nodiscard]] std::uint32_t pfifoCurrentChannel() const noexcept;

    // Runs the pfifo DMA pusher for `channel` until DEMAND stops (empty queue,
    // error, or PGRAPH waiting_for_nop / FIFO access disabled).
    void runPusher(std::uint32_t channel, const GuestMemory* memory) noexcept;
    bool ramhtLookup(std::uint32_t handle, std::uint32_t& instance, std::uint32_t& engine,
                     std::uint32_t& channel) noexcept;
    void dmaPushWord(std::uint32_t method, std::uint32_t parameter,
                     const GuestMemory* memory) noexcept;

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
    std::unordered_map<std::uint32_t, std::uint32_t> misc_;
    mutable std::size_t miscCount_ = 0;
    mutable std::uint64_t mmioReads_ = 0;
    mutable std::uint64_t mmioWrites_ = 0;
    std::uint32_t rejectedWrites_ = 0;
    std::uint64_t framesFlushed_ = 0;
    Nv2aPgraph* pgraph_ = nullptr;
    std::uint32_t pushBufferAddress_ = 0;
    std::uint32_t pushBufferLength_ = 0;
    std::uint64_t pushBuffersSubmitted_ = 0;
    std::uint64_t pushBuffersRejected_ = 0;
    std::vector<std::uint32_t> scratch_;

    // Phase 14 device state (not part of the phase-10 save snapshot).
    std::vector<std::uint8_t> pramin_;
    std::array<ChannelState, kNv2aUserChannels> channels_{};
    std::uint32_t pmcIntrEn0_ = 0;
    std::uint32_t pmcEnable_ = 0xFFFFFFFFU;
    bool dmaPushEnabled_ = false;
    bool dmaStalled_ = false;
    bool pusherActive_ = false;
    std::uint32_t dmaMethod_ = 0;
    std::uint32_t dmaMethodCount_ = 0;
    std::uint32_t dmaSubchannel_ = 0;
    bool dmaNonIncreasing_ = false;
    std::uint32_t dmaSubReturn_ = 0;
    bool dmaSubActive_ = false;
    std::uint64_t dmaWordsProcessed_ = 0;
    std::uint64_t dmaKicks_ = 0;
    std::uint64_t dmaErrors_ = 0;
    std::uint32_t ramhtLookups_ = 0;
    std::array<std::uint32_t, 8> subchannelInstance_{};
    std::uint32_t colorDmaInstance_ = 0;  // PRAMIN offset of the active color DMA context object
    std::uint32_t zetaDmaInstance_ = 0;
    bool trace_ = false;
};

}  // namespace cairn
