#include "cairn/nv2a.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <vector>

#include "cairn/display.hpp"
#include "cairn/guest_memory.hpp"
#include "cairn/nv2a_pgraph.hpp"

namespace cairn {

namespace {

constexpr std::uint32_t kDefaultPfbCfg0 = 0x00000003U;  // PART_3 = 3 (two memory partitions)
// NVPLL: mdiv=1, ndiv=0x1C (28), pdiv=1 -> 16.667 MHz * 28 / 2 / 1 = ~233 MHz GPU.
constexpr std::uint32_t kDefaultNvpllCoeff = 0x00011C01U;

inline bool readGuest32(const GuestMemory* memory, std::uint32_t address, std::uint32_t& out) noexcept {
    if (memory == nullptr) {
        return false;
    }
    std::array<std::byte, 4> raw{};
    if (!memory->read(address, std::span<std::byte>(raw.data(), raw.size()))) {
        return false;
    }
    out = static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(raw[0])) |
          (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(raw[1])) << 8) |
          (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(raw[2])) << 16) |
          (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(raw[3])) << 24);
    return true;
}

}  // namespace

Nv2a2D::Nv2a2D(std::size_t guestRamSize) noexcept
    : ramSize_(guestRamSize), pramin_(kNv2aPraminSize, 0) {}

bool Nv2a2D::isMmioAddress(std::uint32_t address) noexcept {
    return address >= kNv2aMmioBase && address < kNv2aMmioEnd;
}

bool Nv2a2D::isMmioRange(std::uint32_t address, std::size_t length) noexcept {
    const std::uint64_t start = static_cast<std::uint64_t>(address);
    const std::uint64_t end = start + static_cast<std::uint64_t>(length);
    return start >= static_cast<std::uint64_t>(kNv2aMmioBase) &&
           end <= static_cast<std::uint64_t>(kNv2aMmioEnd) && end >= start;
}

std::uint32_t Nv2a2D::praminRead32(std::uint32_t offset) const noexcept {
    if (offset + 4U > pramin_.size()) {
        return 0U;
    }
    return static_cast<std::uint32_t>(pramin_[offset]) |
           (static_cast<std::uint32_t>(pramin_[offset + 1U]) << 8) |
           (static_cast<std::uint32_t>(pramin_[offset + 2U]) << 16) |
           (static_cast<std::uint32_t>(pramin_[offset + 3U]) << 24);
}

void Nv2a2D::praminWrite32(std::uint32_t offset, std::uint32_t value) noexcept {
    if (offset + 4U > pramin_.size()) {
        return;
    }
    pramin_[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    pramin_[offset + 1U] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
    pramin_[offset + 2U] = static_cast<std::uint8_t>((value >> 16) & 0xFFU);
    pramin_[offset + 3U] = static_cast<std::uint8_t>((value >> 24) & 0xFFU);
    if (pgraph_ != nullptr) {
        // pbkit's PB_SETOUTER subprogram updates the DMA context object base
        // address (instance + 0x08) to retarget the color/zeta surface.
        if (colorDmaInstance_ != 0U && offset == colorDmaInstance_ + 0x08U) {
            pgraph_->setColorDmaBase(value);
        }
        if (zetaDmaInstance_ != 0U && offset == zetaDmaInstance_ + 0x08U) {
            pgraph_->setZetaDmaBase(value);
        }
    }
}

std::uint32_t Nv2a2D::pfifoDmaPut() const noexcept {
    std::size_t channel = 0;
    const auto push1 = misc_.find(kNv2aOffPfifoC1Push1);
    if (push1 != misc_.end()) {
        channel = static_cast<std::size_t>(push1->second & 0x1FU);
    }
    if (channel < kNv2aUserChannels) {
        return channels_[channel].dmaPut;
    }
    return 0U;
}

std::uint32_t Nv2a2D::pfifoDmaGet() const noexcept {
    std::size_t channel = 0;
    const auto push1 = misc_.find(kNv2aOffPfifoC1Push1);
    if (push1 != misc_.end()) {
        channel = static_cast<std::size_t>(push1->second & 0x1FU);
    }
    if (channel < kNv2aUserChannels) {
        return channels_[channel].dmaGet;
    }
    return 0U;
}

std::uint32_t Nv2a2D::pmcIntr0() const noexcept {
    std::uint32_t value = 0U;
    if (pgraph_ != nullptr && pgraph_->pmcInterruptPending()) {
        value |= kNv2aPmcIntrPgraph;
    }
    if ((pcrtcIntr_ & pcrtcIntrEn_ & kNv2aPcrtcIntrVblank) != 0U) {
        value |= kNv2aPmcIntrPcrtc;
    }
    return value;
}

bool Nv2a2D::irqAsserted() const noexcept {
    if ((pmcIntrEn0_ & kNv2aPmcIntrEn0Inta) == 0U) {
        return false;
    }
    return pmcIntr0() != 0U;
}

void Nv2a2D::triggerVblank() noexcept {
    pcrtcIntr_ |= kNv2aPcrtcIntrVblank;
}

std::uint32_t Nv2a2D::outerRead32(std::uint32_t offset) const noexcept {
    return readRegister(kNv2aMmioBase + (offset & 0x00FFFFFFU));
}

void Nv2a2D::outerWrite32(std::uint32_t offset, std::uint32_t value) noexcept {
    writeRegister(kNv2aMmioBase + (offset & 0x00FFFFFFU), value);
}

std::uint32_t Nv2a2D::readRegister(std::uint32_t alignedAddress) const noexcept {
    const std::uint32_t off = alignedAddress - kNv2aMmioBase;
    if (trace_) {
        std::fprintf(stderr, "[NV2A] R %06X\n", off);
    }

    // CAIRNX extension registers share the low PRAMIN offsets (pbkit never
    // touches PRAMIN below 0x10000) and take priority for compatibility with
    // the phase-5/7 synthetic demo XBEs.
    switch (off) {
        case kNv2aRegCairnWidth - kNv2aMmioBase:
            return width_;
        case kNv2aRegCairnHeight - kNv2aMmioBase:
            return height_;
        case kNv2aRegCairnPushBufferAddress - kNv2aMmioBase:
            return pushBufferAddress_;
        case kNv2aRegCairnPushBufferLength - kNv2aMmioBase:
            return pushBufferLength_;
        case kNv2aRegCairnPushBufferKick - kNv2aMmioBase:
            return 0U;  // write-only kick; staged registers read back instead
        default:
            break;
    }
    // PRAMIN instance memory.
    if (off >= kNv2aOffPramin && off < kNv2aOffPramin + kNv2aPraminSize) {
        return praminRead32(off - kNv2aOffPramin);
    }
    // NV_USER per-channel DMA doorbell registers.
    if (off >= kNv2aOffUser && off < kNv2aOffUser + kNv2aUserSize) {
        const std::uint32_t channel = (off - kNv2aOffUser) >> 16;
        const std::uint32_t reg = off & 0xFFFFU;
        if (channel < kNv2aUserChannels) {
            if (reg == kNv2aUserDmaPut) {
                return channels_[channel].dmaPut;
            }
            if (reg == kNv2aUserDmaGet) {
                return channels_[channel].dmaGet;
            }
            if (reg == kNv2aUserRef) {
                return channels_[channel].ref;
            }
        }
        return 0U;
    }

    // PGRAPH window (0x400000..0x5FFFFF): the PGRAPH device owns interrupt,
    // trap, FIFO and parameter registers; everything else is register storage.
    if (pgraph_ != nullptr && off >= 0x400000U && off < 0x600000U) {
        std::uint32_t value = 0;
        if (pgraph_->mmioRead(off, value)) {
            return value;
        }
    }

    switch (off) {
        case kNv2aOffPmcIntr0:
            return pmcIntr0();
        case kNv2aOffPmcIntrEn0:
            return pmcIntrEn0_;
        case kNv2aOffPmcEnable:
            return pmcEnable_;
        case kNv2aOffPcrtcIntr:
            return pcrtcIntr_;
        case kNv2aOffPcrtcIntrEn:
            return pcrtcIntrEn_;
        case kNv2aOffPcrtcStart:
            return pcrtcStart_;
        case kNv2aOffPfbCfg0:
            return pfbCfg0_;
        case kNv2aOffPfbWcCache: {
            const auto it = misc_.find(off);
            return (it != misc_.end()) ? (it->second & ~kNv2aPfbWcCacheFlush) : 0U;
        }
        case kNv2aOffPfifoRunoutStatus:
        case kNv2aOffPfifoC1Status:
            return kNv2aPfifoC1StatusLowMark;  // low mark empty: FIFO always drained synchronously
        case kNv2aOffPfifoC1DmaPush: {
            const auto it = misc_.find(off);
            const std::uint32_t stored = (it != misc_.end()) ? it->second : 0U;
            return (stored & ~(kNv2aPfifoC1DmaPushStateBusy | kNv2aPfifoC1DmaPushStatus)) |
                   (dmaPushEnabled_ ? kNv2aPfifoC1DmaPushAccess : 0U);
        }
        case kNv2aOffPfifoC1DmaCtl: {
            const auto it = misc_.find(off);
            return ((it != misc_.end()) ? it->second : 0U) | kNv2aPfifoC1DmaCtlValid;
        }
        case kNv2aRegPfifoDmaPut:
        case kNv2aOffPfifoC1DmaPut:
            return pfifoDmaPut();
        case kNv2aRegPfifoDmaGet:
        case kNv2aOffPfifoC1DmaGet:
            return pfifoDmaGet();
        case kNv2aOffPramdacNvpllCoeff: {
            const auto it = misc_.find(off);
            return (it != misc_.end()) ? it->second : kDefaultNvpllCoeff;
        }
        default:
            break;
    }
    if (alignedAddress >= kNv2aRegPramdacBase &&
        alignedAddress - kNv2aRegPramdacBase < kNv2aPramdacWindowSize) {
        return pramdac_[(alignedAddress - kNv2aRegPramdacBase) >> 2];
    }
    const auto it = misc_.find(off);
    return (it != misc_.end()) ? it->second : 0U;
}

void Nv2a2D::writeRegister(std::uint32_t alignedAddress, std::uint32_t value) noexcept {
    writeRegisterWithMemory(alignedAddress, value, nullptr);
}

void Nv2a2D::writeRegisterWithMemory(std::uint32_t alignedAddress,
                                     std::uint32_t value,
                                     const GuestMemory* memory) noexcept {
    const std::uint32_t off = alignedAddress - kNv2aMmioBase;
    if (trace_) {
        std::fprintf(stderr, "[NV2A] W %06X = %08X\n", off, value);
    }

    switch (off) {
        case kNv2aRegCairnWidth - kNv2aMmioBase:
            if (value >= kNv2aMinFbWidth && value <= kNv2aMaxFbWidth) {
                width_ = value;
                dirty_ = true;
            } else {
                ++rejectedWrites_;
            }
            return;
        case kNv2aRegCairnHeight - kNv2aMmioBase:
            if (value >= kNv2aMinFbHeight && value <= kNv2aMaxFbHeight) {
                height_ = value;
                dirty_ = true;
            } else {
                ++rejectedWrites_;
            }
            return;
        case kNv2aRegCairnPushBufferAddress - kNv2aMmioBase:
            pushBufferAddress_ = value & ~3U;
            return;
        case kNv2aRegCairnPushBufferLength - kNv2aMmioBase:
            pushBufferLength_ = value;
            return;
        case kNv2aRegCairnPushBufferKick - kNv2aMmioBase: {
            if (value == 0U || pgraph_ == nullptr ||
                !pgraph_->submitPushBuffer(pushBufferAddress_, pushBufferLength_)) {
                ++pushBuffersRejected_;
                return;
            }
            ++pushBuffersSubmitted_;
            return;
        }
        default:
            break;
    }
    if (off >= kNv2aOffPramin && off < kNv2aOffPramin + kNv2aPraminSize) {
        praminWrite32(off - kNv2aOffPramin, value);
        return;
    }
    if (off >= kNv2aOffUser && off < kNv2aOffUser + kNv2aUserSize) {
        const std::uint32_t channel = (off - kNv2aOffUser) >> 16;
        const std::uint32_t reg = off & 0xFFFFU;
        if (channel >= kNv2aUserChannels) {
            return;
        }
        if (reg == kNv2aUserDmaPut) {
            channels_[channel].dmaPut = value;
            ++dmaKicks_;
            runPusher(channel, memory);
        } else if (reg == kNv2aUserDmaGet) {
            channels_[channel].dmaGet = value;
        } else if (reg == kNv2aUserRef) {
            channels_[channel].ref = value;
        }
        return;
    }

    if (pgraph_ != nullptr && off >= 0x400000U && off < 0x600000U) {
        if (pgraph_->mmioWrite(off, value)) {
            // A PGRAPH FIFO-access / interrupt clear may unblock the pusher.
            if (memory != nullptr) {
                runPusher(pfifoCurrentChannel(), memory);
            }
            return;
        }
    }

    switch (off) {
        case kNv2aOffPmcIntrEn0:
            pmcIntrEn0_ = value;
            return;
        case kNv2aOffPmcEnable:
            pmcEnable_ = value;
            return;
        case kNv2aOffPcrtcIntr: {
            // The VBLANK bit is write-1-to-clear (pbkit resets it); other
            // interrupt bits keep the legacy stored-register behaviour.
            if ((value & kNv2aPcrtcIntrVblank) != 0U) {
                pcrtcIntr_ &= ~kNv2aPcrtcIntrVblank;
            }
            const std::uint32_t other = value & ~kNv2aPcrtcIntrVblank;
            pcrtcIntr_ = (pcrtcIntr_ & kNv2aPcrtcIntrVblank) | other;
            return;
        }
        case kNv2aOffPcrtcIntrEn:
            pcrtcIntrEn_ = value;
            return;
        case kNv2aOffPcrtcStart: {
            // Keep only the guest-RAM offset bits, align to a pixel, and
            // reject any range that would run past the end of 64 MiB RAM.
            const std::uint32_t masked = value & kNv2aStartMask;
            const std::uint64_t end = static_cast<std::uint64_t>(masked) +
                                      static_cast<std::uint64_t>(width_) * height_ * 4ULL;
            if (end > static_cast<std::uint64_t>(ramSize_)) {
                ++rejectedWrites_;
                return;
            }
            pcrtcStart_ = masked;
            enabled_ = true;
            dirty_ = true;
            // Phase 20: a PCRTC_START write is the scanout flip. nxdk pbkit and
            // D3D swap surfaces by rewriting this register once per completed
            // frame (nxdk triangle.xbe cycles three surfaces). Flush any queued
            // CAIRNX pushbuffer first so the commands submitted before the flip
            // belong to the frame being completed, then let the completed-frame
            // gate promote the frame to the render thread.
            if (pgraph_ != nullptr) {
                if (memory != nullptr) {
                    (void)pgraph_->executePending(*memory);
                }
                pgraph_->notifyFrameBoundary();
            }
            return;
        }
        case kNv2aOffPfbCfg0:
            pfbCfg0_ = value;
            return;
        case kNv2aOffPfbWcCache:
            misc_[off] = value;
            return;  // write-combining cache flush completes immediately
        case kNv2aOffPmcIntr0:
            return;  // status register: not writable
        case kNv2aOffPfifoC1DmaPush:
            misc_[off] = value & ~kNv2aPfifoC1DmaPushStateBusy;
            dmaPushEnabled_ = (value & kNv2aPfifoC1DmaPushAccess) != 0U;
            if ((value & kNv2aPfifoC1DmaPushStatus) == 0U) {
                dmaStalled_ = false;
            }
            if (memory != nullptr) {
                runPusher(pfifoCurrentChannel(), memory);
            }
            return;
        case kNv2aOffPfifoC1DmaCtl:
        case kNv2aOffPfifoC1Push0:
        case kNv2aOffPfifoC1Push1:
        case kNv2aOffPfifoC1Put:
        case kNv2aOffPfifoC1Get:
        case kNv2aOffPfifoC1Pull0:
        case kNv2aOffPfifoMode:
        case kNv2aOffPfifoCaches:
        case kNv2aOffPfifoRamht:
        case kNv2aOffPfifoC1DmaInstance:
        case kNv2aOffPfifoC1DmaSubroutine:
            misc_[off] = value;
            if (memory != nullptr) {
                runPusher(pfifoCurrentChannel(), memory);
            }
            return;
        case kNv2aRegPfifoDmaPut:
        case kNv2aOffPfifoC1DmaPut: {
            const std::uint32_t channel = pfifoCurrentChannel();
            if (channel < kNv2aUserChannels) {
                channels_[channel].dmaPut = value;
                ++dmaKicks_;
                runPusher(channel, memory);
            }
            return;
        }
        case kNv2aRegPfifoDmaGet:
        case kNv2aOffPfifoC1DmaGet: {
            const std::uint32_t channel = pfifoCurrentChannel();
            if (channel < kNv2aUserChannels) {
                channels_[channel].dmaGet = value;
            }
            return;
        }
        default:
            break;
    }
    if (alignedAddress >= kNv2aRegPramdacBase &&
        alignedAddress - kNv2aRegPramdacBase < kNv2aPramdacWindowSize) {
        pramdac_[(alignedAddress - kNv2aRegPramdacBase) >> 2] = value;
        return;
    }
    misc_[off] = value;
}

std::uint32_t Nv2a2D::pfifoCurrentChannel() const noexcept {
    const auto it = misc_.find(kNv2aOffPfifoC1Push1);
    return (it != misc_.end()) ? (it->second & 0x1FU) : 0U;
}

bool Nv2a2D::ramhtLookup(std::uint32_t handle,
                         std::uint32_t& instance,
                         std::uint32_t& engine,
                         std::uint32_t& channel) noexcept {
    ++ramhtLookups_;
    const auto it = misc_.find(kNv2aOffPfifoRamht);
    const std::uint32_t ramht = (it != misc_.end()) ? it->second : 0U;
    // Base address field (bits 4..8) selects PRAMIN offset (<<8).
    const std::uint32_t base = (ramht & 0x1F0U) << 8;
    const std::uint32_t entries = 512U;
    for (std::uint32_t i = 0; i < entries; ++i) {
        const std::uint32_t entry = base + i * 8U;
        if (entry + 8U > kNv2aPraminSize) {
            break;
        }
        const std::uint32_t entryHandle = praminRead32(entry);
        const std::uint32_t context = praminRead32(entry + 4U);
        if (entryHandle == handle && (context & 0x80000000U) != 0U) {
            instance = (context & 0xFFFFU) << 4;
            engine = (context >> 16) & 3U;
            channel = (context >> 24) & 0x1FU;
            return true;
        }
    }
    return false;
}

void Nv2a2D::dmaPushWord(std::uint32_t method, std::uint32_t parameter, const GuestMemory* memory) noexcept {
    const std::uint32_t subchannel = dmaSubchannel_;
    if (method == 0x0000U) {
        // SET_OBJECT / SET_MAIN_OBJECT: bind a RAMHT handle to the subchannel.
        std::uint32_t instance = 0, engine = 0, channel = 0;
        if (ramhtLookup(parameter, instance, engine, channel)) {
            if (subchannel < subchannelInstance_.size()) {
                subchannelInstance_[subchannel] = instance;
            }
            if (pgraph_ != nullptr && subchannel == 0U) {
                pgraph_->setContextInstance(instance, engine);
            }
        }
        return;
    }
    if (method >= 0x180U && method < 0x200U) {
        // SET_OBJECTn / SET_CONTEXT_DMA_*: bind a DMA object handle to a
        // context slot. COLOR (0x194) and ZETA (0x198) bases are needed by
        // the software rasteriser to locate the guest render target.
        std::uint32_t instance = 0, engine = 0, channel = 0;
        if (!ramhtLookup(parameter, instance, engine, channel)) {
            return;
        }
        if (subchannel == 0U && pgraph_ != nullptr) {
            if (method == 0x194U) {
                colorDmaInstance_ = instance;
                pgraph_->setColorDmaContext(instance, praminRead32(instance + 0x08U));
            } else if (method == 0x198U) {
                zetaDmaInstance_ = instance;
                pgraph_->setZetaDmaContext(instance, praminRead32(instance + 0x08U));
            }
        }
        return;
    }
    if (subchannel == 0U && pgraph_ != nullptr && memory != nullptr) {
        pgraph_->processMethod(method, parameter, *memory);
    }
}

void Nv2a2D::runPusher(std::uint32_t channel, const GuestMemory* memory) noexcept {
    if (memory == nullptr || pusherActive_) {
        return;
    }
    if (channel >= kNv2aUserChannels) {
        return;
    }
    const auto push0 = misc_.find(kNv2aOffPfifoC1Push0);
    if (push0 == misc_.end() || (push0->second & 1U) == 0U) {
        return;
    }
    if (!dmaPushEnabled_) {
        return;
    }
    const auto modeIt = misc_.find(kNv2aOffPfifoMode);
    const std::uint32_t mode = (modeIt != misc_.end()) ? modeIt->second : 0U;
    if ((mode & (1U << channel)) == 0U) {
        return;
    }
    if (pgraph_ != nullptr && pgraph_->dmaBlocked()) {
        return;
    }

    ChannelState& control = channels_[channel];
    if (control.dmaGet == control.dmaPut) {
        return;
    }

    pusherActive_ = true;
    const auto instIt = misc_.find(kNv2aOffPfifoC1DmaInstance);
    const std::uint32_t instance = (instIt != misc_.end()) ? (instIt->second & 0xFFFFU) : 0U;
    const std::uint32_t dmaFlags = praminRead32((instance << 4) + 0x00U);
    const std::uint32_t dmaLimit = praminRead32((instance << 4) + 0x04U);
    const std::uint32_t dmaBase = praminRead32((instance << 4) + 0x08U) & 0x03FFFFFCU;
    (void)dmaFlags;
    std::uint32_t guard = 0;
    while (control.dmaGet != control.dmaPut) {
        if (++guard > (1U << 20)) {
            ++dmaErrors_;
            break;
        }
        if (control.dmaGet >= kNv2aDmaReadLimit || (dmaLimit != 0U && control.dmaGet > dmaLimit)) {
            ++dmaErrors_;
            break;
        }
        std::uint32_t word = 0;
        const std::uint32_t guestAddress = dmaBase + control.dmaGet;
        if (!readGuest32(memory, guestAddress, word)) {
            ++dmaErrors_;
            break;
        }
        control.dmaGet += 4U;
        ++dmaWordsProcessed_;

        if (dmaMethodCount_ > 0U) {
            const std::uint32_t method = dmaMethod_;
            if (!dmaNonIncreasing_) {
                dmaMethod_ += 4U;
            }
            --dmaMethodCount_;
            dmaPushWord(method, word, memory);
            if (pgraph_ != nullptr && pgraph_->dmaBlocked()) {
                dmaStalled_ = true;
                break;
            }
        } else {
            const std::uint32_t form = word & 0xE0000003U;
            if ((word & 0xE0000003U) == 0x20000000U) {
                // old jump
                control.dmaGet = word & 0x1FFFFFFFU;
            } else if ((word & 3U) == 1U) {
                // jump
                control.dmaGet = word & 0xFFFFFFFCU;
            } else if ((word & 3U) == 2U) {
                // call
                if (dmaSubActive_) {
                    ++dmaErrors_;
                    break;
                }
                dmaSubReturn_ = control.dmaGet;
                dmaSubActive_ = true;
                control.dmaGet = word & 0xFFFFFFFCU;
            } else if (word == 0x00020000U) {
                // return
                if (!dmaSubActive_) {
                    ++dmaErrors_;
                    break;
                }
                control.dmaGet = dmaSubReturn_;
                dmaSubActive_ = false;
            } else if (form == 0U) {
                // increasing methods: count field is the number of data words
                dmaMethod_ = word & 0x1FFCU;
                dmaSubchannel_ = (word >> 13) & 7U;
                dmaMethodCount_ = (word >> 18) & 0x7FFU;
                dmaNonIncreasing_ = false;
            } else if (form == 0x40000000U) {
                dmaMethod_ = word & 0x1FFCU;
                dmaSubchannel_ = (word >> 13) & 7U;
                dmaMethodCount_ = (word >> 18) & 0x7FFU;
                dmaNonIncreasing_ = true;
            } else {
                ++dmaErrors_;
                break;
            }
        }
    }
    pusherActive_ = false;
}

bool Nv2a2D::mmioRead(std::uint32_t address, std::span<std::byte> destination) const noexcept {
    if (destination.empty()) {
        return isMmioAddress(address);
    }
    if (!isMmioRange(address, destination.size())) {
        return false;
    }
    ++mmioReads_;
    for (std::size_t i = 0; i < destination.size(); ++i) {
        const std::uint32_t byteAddress = address + static_cast<std::uint32_t>(i);
        const std::uint32_t word = readRegister(byteAddress & ~3U);
        const std::uint32_t shift = (byteAddress & 3U) * 8U;
        destination[i] = static_cast<std::byte>((word >> shift) & 0xFFU);
    }
    return true;
}

bool Nv2a2D::mmioWrite(std::uint32_t address, std::span<const std::byte> source) noexcept {
    return mmioWrite(address, source, nullptr);
}

bool Nv2a2D::mmioWrite(std::uint32_t address,
                       std::span<const std::byte> source,
                       const GuestMemory* memory) noexcept {
    if (source.empty()) {
        return isMmioAddress(address);
    }
    if (!isMmioRange(address, source.size())) {
        return false;
    }
    ++mmioWrites_;
    std::size_t i = 0;
    while (i < source.size()) {
        const std::uint32_t byteAddress = address + static_cast<std::uint32_t>(i);
        const std::uint32_t aligned = byteAddress & ~3U;
        const std::uint32_t byteOffset = byteAddress & 3U;
        const std::size_t chunk = std::min<std::size_t>(source.size() - i, 4U - byteOffset);
        std::uint32_t word = readRegister(aligned);
        for (std::size_t k = 0; k < chunk; ++k) {
            const std::uint32_t shift = (byteOffset + static_cast<std::uint32_t>(k)) * 8U;
            const std::uint32_t byteValue = std::to_integer<std::uint8_t>(source[i + k]);
            word = (word & ~(0xFFU << shift)) | (byteValue << shift);
        }
        // Whole-word writes go straight to the register (byte writes merge
        // into the current read-back value first).
        writeRegisterWithMemory(aligned, word, memory);
        i += chunk;
    }
    return true;
}

bool Nv2a2D::flushToFramebuffer(const GuestMemory& memory, Framebuffer& framebuffer) {
    if (!enabled_) {
        return false;
    }
    const std::uint32_t w = width_;
    const std::uint32_t h = height_;
    if (w == 0U || h == 0U) {
        return false;
    }
    const std::uint64_t bytes = static_cast<std::uint64_t>(w) * h * 4ULL;
    const std::uint64_t start = static_cast<std::uint64_t>(pcrtcStart_);
    if (start + bytes > static_cast<std::uint64_t>(ramSize_) ||
        start + bytes > static_cast<std::uint64_t>(memory.size())) {
        return false;
    }
    const std::size_t rowBytes = static_cast<std::size_t>(w) * sizeof(std::uint32_t);
    const std::size_t pixelCount = static_cast<std::size_t>(w) * h;
    // XRGB8888 leaves the top byte clear; the display pipeline expects opaque
    // ARGB_8888 pixels, so promote a zero alpha byte to 0xFF.
    auto promote = [](std::uint32_t pixel) noexcept -> std::uint32_t {
        return ((pixel >> 24) == 0U) ? (pixel | 0xFF000000U) : pixel;
    };
    // Phase-15/16: when the scan-out framebuffer is plain main RAM (the normal
    // case) read it directly instead of one bounds/alias/MMIO-checked
    // GuestMemory::read() per row. Phase 16 fuses the alpha promotion into the
    // copy and, when the scan-out size equals the display framebuffer size
    // (640x480), writes straight into the display framebuffer instead of
    // copying into scratch_ and then through presentGuestBuffer()'s loop.
    const std::byte* source = memory.ramReadPointer(static_cast<std::uint32_t>(start),
                                                    static_cast<std::size_t>(bytes));
    const bool alignedSource = source != nullptr &&
                               ((reinterpret_cast<std::uintptr_t>(source) & 3U) == 0U);
    if (w == static_cast<std::uint32_t>(framebuffer.width()) &&
        h == static_cast<std::uint32_t>(framebuffer.height())) {
        std::uint32_t* const dstBase = framebuffer.data();
        const std::size_t dstStride = framebuffer.stridePixels();
        if (alignedSource) {
            const auto* srcBase = reinterpret_cast<const std::uint32_t*>(source);
            for (std::uint32_t y = 0; y < h; ++y) {
                const std::uint32_t* srcRow = srcBase + static_cast<std::size_t>(y) * w;
                std::uint32_t* dstRow = dstBase + static_cast<std::size_t>(y) * dstStride;
                for (std::uint32_t x = 0; x < w; ++x) {
                    dstRow[x] = promote(srcRow[x]);
                }
            }
        } else {
            try {
                scratch_.resize(pixelCount);
            } catch (...) {
                return false;
            }
            if (source != nullptr) {
                std::memcpy(scratch_.data(), source, static_cast<std::size_t>(bytes));
            } else {
                for (std::uint32_t y = 0; y < h; ++y) {
                    const std::uint32_t rowAddress =
                        static_cast<std::uint32_t>(start + static_cast<std::uint64_t>(y) * rowBytes);
                    std::byte* row = reinterpret_cast<std::byte*>(scratch_.data()) +
                                     static_cast<std::size_t>(y) * rowBytes;
                    if (!memory.read(rowAddress, std::span<std::byte>(row, rowBytes))) {
                        return false;
                    }
                }
            }
            for (std::uint32_t y = 0; y < h; ++y) {
                const std::uint32_t* srcRow = scratch_.data() + static_cast<std::size_t>(y) * w;
                std::uint32_t* dstRow = dstBase + static_cast<std::size_t>(y) * dstStride;
                for (std::uint32_t x = 0; x < w; ++x) {
                    dstRow[x] = promote(srcRow[x]);
                }
            }
        }
        framebuffer.setGuestActive(true);
        if (framebuffer.frameInterpolation()) {
            framebuffer.blendWithPrevious();
        }
        dirty_ = false;
        ++framesFlushed_;
        return true;
    }
    try {
        scratch_.resize(pixelCount);
    } catch (...) {
        return false;
    }
    if (source != nullptr) {
        std::memcpy(scratch_.data(), source, static_cast<std::size_t>(bytes));
    } else {
        for (std::uint32_t y = 0; y < h; ++y) {
            const std::uint32_t rowAddress =
                static_cast<std::uint32_t>(start + static_cast<std::uint64_t>(y) * rowBytes);
            std::byte* row = reinterpret_cast<std::byte*>(scratch_.data()) +
                             static_cast<std::size_t>(y) * rowBytes;
            if (!memory.read(rowAddress, std::span<std::byte>(row, rowBytes))) {
                return false;
            }
        }
    }
    for (std::size_t i = 0; i < pixelCount; ++i) {
        scratch_[i] = promote(scratch_[i]);
    }
    framebuffer.presentGuestBuffer(scratch_.data(), w, h);
    dirty_ = false;
    ++framesFlushed_;
    return true;
}

void Nv2a2D::reset() noexcept {
    pcrtcIntr_ = 0;
    pcrtcIntrEn_ = 0;
    pcrtcStart_ = 0;
    pfbCfg0_ = kDefaultPfbCfg0;
    width_ = kNv2aDefaultFbWidth;
    height_ = kNv2aDefaultFbHeight;
    enabled_ = false;
    dirty_ = false;
    pramdac_.fill(0U);
    misc_.clear();
    miscCount_ = 0;
    mmioReads_ = 0;
    mmioWrites_ = 0;
    rejectedWrites_ = 0;
    framesFlushed_ = 0;
    pushBufferAddress_ = 0;
    pushBufferLength_ = 0;
    pushBuffersSubmitted_ = 0;
    pushBuffersRejected_ = 0;
    scratch_.clear();

    std::fill(pramin_.begin(), pramin_.end(), static_cast<std::uint8_t>(0));
    for (ChannelState& channel : channels_) {
        channel = ChannelState{};
    }
    pmcIntrEn0_ = 0;
    pmcEnable_ = 0xFFFFFFFFU;
    dmaPushEnabled_ = false;
    dmaStalled_ = false;
    pusherActive_ = false;
    dmaMethod_ = 0;
    dmaMethodCount_ = 0;
    dmaSubchannel_ = 0;
    dmaNonIncreasing_ = false;
    dmaSubReturn_ = 0;
    dmaSubActive_ = false;
    dmaWordsProcessed_ = 0;
    dmaKicks_ = 0;
    dmaErrors_ = 0;
    ramhtLookups_ = 0;
    subchannelInstance_.fill(0U);
    colorDmaInstance_ = 0;
    zetaDmaInstance_ = 0;
}

Nv2a2DState Nv2a2D::saveState() const {
    Nv2a2DState state;
    state.pcrtcIntr = pcrtcIntr_;
    state.pcrtcIntrEn = pcrtcIntrEn_;
    state.pcrtcStart = pcrtcStart_;
    state.pfbCfg0 = pfbCfg0_;
    state.width = width_;
    state.height = height_;
    state.enabled = enabled_;
    state.dirty = dirty_;
    state.pfifoDmaPut = pfifoDmaPut();
    state.pfifoDmaGet = pfifoDmaGet();
    state.pushBufferAddress = pushBufferAddress_;
    state.pushBufferLength = pushBufferLength_;
    state.pramdac = pramdac_;
    state.misc.reserve(misc_.size());
    for (const auto& entry : misc_) {
        state.misc.emplace_back(entry.first, entry.second);
    }
    std::sort(state.misc.begin(), state.misc.end());
    return state;
}

bool Nv2a2D::isValidState(const Nv2a2DState& state, std::size_t guestRamSize) noexcept {
    if (state.width < kNv2aMinFbWidth || state.width > kNv2aMaxFbWidth) {
        return false;
    }
    if (state.height < kNv2aMinFbHeight || state.height > kNv2aMaxFbHeight) {
        return false;
    }
    if ((state.pcrtcStart & ~kNv2aStartMask) != 0U) {
        return false;
    }
    if (state.enabled) {
        const std::uint64_t end = static_cast<std::uint64_t>(state.pcrtcStart) +
                                  static_cast<std::uint64_t>(state.width) * state.height * 4ULL;
        if (end > static_cast<std::uint64_t>(guestRamSize)) {
            return false;
        }
    }
    if (state.misc.size() > kMaxMiscRegisters) {
        return false;
    }
    for (const auto& entry : state.misc) {
        if (!isMmioAddress(kNv2aMmioBase + entry.first) || (entry.first & 3U) != 0U) {
            return false;
        }
    }
    if ((state.pushBufferAddress & 3U) != 0U) {
        return false;
    }
    return true;
}

bool Nv2a2D::restoreState(const Nv2a2DState& state) noexcept {
    if (!isValidState(state, ramSize_)) {
        return false;
    }
    pcrtcIntr_ = state.pcrtcIntr;
    pcrtcIntrEn_ = state.pcrtcIntrEn;
    pcrtcStart_ = state.pcrtcStart;
    pfbCfg0_ = state.pfbCfg0;
    width_ = state.width;
    height_ = state.height;
    enabled_ = state.enabled;
    dirty_ = state.dirty;
    pushBufferAddress_ = state.pushBufferAddress;
    pushBufferLength_ = state.pushBufferLength;
    pramdac_ = state.pramdac;
    misc_.clear();
    for (const auto& entry : state.misc) {
        misc_[entry.first] = entry.second;
    }
    miscCount_ = state.misc.size();
    if (state.pfifoDmaPut != 0U || state.pfifoDmaGet != 0U) {
        const std::uint32_t channel = pfifoCurrentChannel();
        if (channel < kNv2aUserChannels) {
            channels_[channel].dmaPut = state.pfifoDmaPut;
            channels_[channel].dmaGet = state.pfifoDmaGet;
        }
    }
    return true;
}

}  // namespace cairn
