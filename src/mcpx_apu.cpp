#include "cairn/mcpx_apu.hpp"

#include <algorithm>
#include <cmath>
#include <span>

#include "cairn/audio.hpp"
#include "cairn/guest_memory.hpp"

namespace cairn {

namespace {

inline std::uint32_t loadLe(const std::byte* p, std::uint32_t size) noexcept {
    std::uint32_t v = 0;
    for (std::uint32_t i = 0; i < size; ++i) {
        v |= static_cast<std::uint32_t>(p[i]) << (8U * i);
    }
    return v;
}

inline void storeLe(std::byte* p, std::uint32_t size, std::uint32_t v) noexcept {
    for (std::uint32_t i = 0; i < size; ++i) {
        p[i] = static_cast<std::byte>((v >> (8U * i)) & 0xFFU);
    }
}

inline std::uint32_t laneMask(std::uint32_t size) noexcept {
    return size >= 4U ? 0xFFFFFFFFU : ((1U << (8U * size)) - 1U);
}

inline std::uint32_t loadLe32(const std::byte* p) noexcept {
    return static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(p[0])) |
           (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(p[1])) << 8) |
           (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(p[2])) << 16) |
           (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(p[3])) << 24);
}

inline std::int16_t loadLe16Signed(const std::byte* p) noexcept {
    const std::uint16_t raw = static_cast<std::uint16_t>(
        std::to_integer<std::uint8_t>(p[0]) | (std::to_integer<std::uint8_t>(p[1]) << 8));
    return static_cast<std::int16_t>(raw);
}

// AC'97 bus-master DMA may only read main RAM (direct, kernel 0x80000000 alias
// or Shadow RAM 0xF0000000 alias). Never route DMA reads through the MMIO
// apertures, even if a guest BDL points there.
bool dmaReadableRange(const GuestMemory& memory, std::uint32_t address, std::uint32_t length) noexcept {
    const std::uint64_t ramSize = static_cast<std::uint64_t>(memory.size());
    const auto inWindow = [&](std::uint32_t base) -> bool {
        if (address < base) {
            return false;
        }
        const std::uint64_t delta = static_cast<std::uint64_t>(address) - base;
        return delta + length <= ramSize;
    };
    return inWindow(0U) || inWindow(GuestMemory::kKernelRamBase) ||
           inWindow(GuestMemory::kShadowRamBase);
}

}  // namespace

McpxApu::McpxApu()
    : regs_(kApuMainRegisterBytes / 4U, 0U) {
    reset();
}

bool McpxApu::isApuRange(std::uint32_t address, std::size_t length) noexcept {
    if (address < kApuBase) {
        return false;
    }
    const std::uint64_t delta = static_cast<std::uint64_t>(address) - kApuBase;
    return delta + length <= kApuSize;
}

bool McpxApu::isAciRange(std::uint32_t address, std::size_t length) noexcept {
    if (address < kAciBase) {
        return false;
    }
    const std::uint64_t delta = static_cast<std::uint64_t>(address) - kAciBase;
    return delta + length <= kAciSize;
}

bool McpxApu::isMmioRange(std::uint32_t address, std::size_t length) noexcept {
    return isApuRange(address, length) || isAciRange(address, length);
}

void McpxApu::reset() noexcept {
    std::fill(regs_.begin(), regs_.end(), 0U);
    ists_ = 0;
    audioFrames_ = 0;
    resetMixer();
    for (BusMasterRegs& r : bm_) {
        r = BusMasterRegs{};
        resetBusMaster(r);
    }
    globCnt_ = 0;
    globSta_ = 0;
    cas_ = 0;
    resetAciDmaState();
    mmioReads_ = 0;
    mmioWrites_ = 0;
    unimplementedRegionAccesses_ = 0;
}

// --- MCPX APU ---------------------------------------------------------------

std::uint32_t McpxApu::apuReadWord(std::uint32_t offset) const noexcept {
    switch (offset) {
        case kApuRegXgscnt:
            return xgscnt();  // generated sample counter (xemu ep_frame_div * 32)
        case kApuRegIsts:
            return ists_;
        default:
            break;
    }
    if (offset + 4U > kApuMainRegisterBytes) {
        return 0U;
    }
    return regs_[offset >> 2];
}

void McpxApu::apuWriteWord(std::uint32_t offset, std::uint32_t value, GuestMemory* memory) noexcept {
    if (offset + 4U > kApuMainRegisterBytes) {
        return;
    }
    if (offset == kApuRegXgscnt) {
        return;  // read-only counter
    }
    if (offset == kApuRegIsts) {
        // Write-1-to-clear interrupt status, then re-evaluate GINTSTS
        // (xemu mcpx_apu_write NV_PAPU_ISTS + update_irq).
        ists_ &= ~value;
        updateIrq();
        return;
    }
    regs_[offset >> 2] = value;
    switch (offset) {
        case kApuRegIen:
        case kApuRegFectl:
            updateIrq();
            break;
        case kApuRegFememdata: {
            // "Magic write": the value is stored to the guest address held in
            // NV_PAPU_FEMEMADDR (xemu does this immediately for notify
            // completion). This is how a guest driver learns a notify ended.
            if (memory != nullptr) {
                const std::uint32_t target = regs_[kApuRegFememaddr >> 2];
                std::byte bytes[4];
                storeLe(bytes, 4, value);
                (void)memory->write(target, std::span<const std::byte>(bytes, 4));
            }
            break;
        }
        default:
            break;
    }
}

void McpxApu::updateIrq() noexcept {
    const std::uint32_t fectl = regs_[kApuRegFectl >> 2];
    const std::uint32_t ien = regs_[kApuRegIen >> 2];
    if ((fectl & kFectlFemethmodeMask) == kFectlFemethmodeTrapped) {
        ists_ |= kIstsFetint;
    }
    if ((ien & kIstsGint) != 0U && ((ists_ & ~kIstsGint) & ien) != 0U) {
        ists_ |= kIstsGint;
    } else {
        ists_ &= ~kIstsGint;
    }
}

bool McpxApu::frontEndRunning() const noexcept {
    const std::uint32_t fectl = regs_[kApuRegFectl >> 2];
    const std::uint32_t sectl = regs_[kApuRegSectl >> 2];
    return (sectl & kSectlXcntmodeMask) != kSectlXcntmodeOff &&
           (fectl & kFectlFemethmodeMask) != kFectlFemethmodeHalted;
}

void McpxApu::onVblank() noexcept {
    audioFrames_ += kAudioFramesPerVblank;
}

std::uint32_t McpxApu::apuRegister(std::uint32_t offset) const noexcept {
    return apuReadWord(offset & ~3U);
}

void McpxApu::setApuRegister(std::uint32_t offset, std::uint32_t value, GuestMemory* memory) noexcept {
    apuWriteWord(offset & ~3U, value, memory);
}

// --- AC'97 mixer (NAM) --------------------------------------------------------

void McpxApu::resetMixer() noexcept {
    std::fill(std::begin(mixer_), std::end(mixer_), static_cast<std::uint16_t>(0));
    // xemu hw/audio/ac97.c mixer_reset() — Sigmatel STAC9700 values.
    mixer_[kAc97Reset >> 1] = 0x0000U;
    mixer_[kAc97MasterVolume >> 1] = kAc97MasterVolumeResetValue;
    mixer_[kAc97PcmOutVolume >> 1] = kAc97PcmOutVolumeResetValue;
    mixer_[kAc97RecordGain >> 1] = kAc97RecordGainResetValue;
    mixer_[kAc97Powerdown >> 1] = kAc97PowerdownReadyValue;
    mixer_[kAc97ExtendedAudioId >> 1] = kAc97ExtendedAudioIdValue;
    mixer_[kAc97ExtendedAudioCtrl >> 1] = kAc97ExtendedAudioCtrlValue;
    mixer_[kAc97PcmFrontDacRate >> 1] = kAc97Rate48000Value;
    mixer_[kAc97PcmSurroundDacRate >> 1] = kAc97Rate48000Value;
    mixer_[kAc97PcmLfeDacRate >> 1] = kAc97Rate48000Value;
    mixer_[kAc97PcmLrAdcRate >> 1] = kAc97Rate48000Value;
    mixer_[kAc97MicAdcRate >> 1] = kAc97Rate48000Value;
    mixer_[kAc97VendorId1 >> 1] = kAc97VendorId1Value;
    mixer_[kAc97VendorId2 >> 1] = kAc97VendorId2Value;
}

std::uint16_t McpxApu::ac97MixerRegister(std::uint16_t reg) const noexcept {
    if ((reg & 1U) != 0U || reg >= kAciMixerSize) {
        return 0xFFFFU;
    }
    return mixer_[reg >> 1];
}

void McpxApu::writeAc97MixerRegister(std::uint16_t reg, std::uint16_t value) noexcept {
    if ((reg & 1U) != 0U || reg >= kAciMixerSize) {
        return;
    }
    switch (reg) {
        case kAc97Reset:
            resetMixer();  // any write to the reset register resets the codec
            return;
        case kAc97Powerdown:
            // Low nibble is the read-only ready status (0x000F); the upper
            // bits (minus reserved bit 15) are writable (xemu nam_writew).
            mixer_[reg >> 1] =
                static_cast<std::uint16_t>((value & ~0x800FU) | (mixer_[reg >> 1] & 0x000FU));
            return;
        case kAc97MasterVolume:
            mixer_[reg >> 1] = static_cast<std::uint16_t>(value & 0xBF3FU);
            return;
        case kAc97PcmOutVolume:
            mixer_[reg >> 1] = static_cast<std::uint16_t>(value & 0x9F1FU);
            return;
        case kAc97RecordGain:
            mixer_[reg >> 1] = static_cast<std::uint16_t>(value & 0x8F0FU);
            return;
        case kAc97RecordSelect:
            mixer_[reg >> 1] = static_cast<std::uint16_t>(value & 0x0707U);
            return;
        case kAc97VendorId1:
        case kAc97VendorId2:
        case kAc97ExtendedAudioId:
            return;  // read-only
        case kAc97ExtendedAudioCtrl:
            if ((value & kAc97EacsVra) == 0U) {
                mixer_[kAc97PcmFrontDacRate >> 1] = kAc97Rate48000Value;
                mixer_[kAc97PcmLrAdcRate >> 1] = kAc97Rate48000Value;
            }
            if ((value & kAc97EacsVrm) == 0U) {
                mixer_[kAc97MicAdcRate >> 1] = kAc97Rate48000Value;
            }
            mixer_[reg >> 1] = value;
            return;
        case kAc97PcmFrontDacRate:
        case kAc97PcmLrAdcRate:
            if ((mixer_[kAc97ExtendedAudioCtrl >> 1] & kAc97EacsVra) != 0U) {
                mixer_[reg >> 1] = value;
            }
            return;
        case kAc97MicAdcRate:
            if ((mixer_[kAc97ExtendedAudioCtrl >> 1] & kAc97EacsVrm) != 0U) {
                mixer_[reg >> 1] = value;
            }
            return;
        case 0x04U:  // Headphone volume
        case 0x06U:  // Master volume mono
        case 0x08U:  // Master tone
        case 0x0AU:  // PC beep
        case 0x0CU:  // Phone
        case 0x0EU:  // Mic
        case 0x10U:  // Line in
        case 0x12U:  // CD
        case 0x14U:  // Video
        case 0x16U:  // Aux
        case 0x1EU:  // Record gain mic
        case 0x20U:  // General purpose
        case 0x22U:  // 3D control
        case 0x6CU:  // Sigmatel analog special
        case 0x6EU:  // Sigmatel DAC2 invert
            return;  // read-only in the xemu AC'97 model
        default:
            mixer_[reg >> 1] = value;
            return;
    }
}

std::uint32_t McpxApu::namRead(std::uint32_t offset, std::uint32_t size) const noexcept {
    cas_ = 0;
    if (size == 2U) {
        if ((offset & 1U) != 0U || offset + 2U > kAciMixerSize) {
            return 0xFFFFU;
        }
        return mixer_[offset >> 1];
    }
    // xemu nam_readb / nam_readl return ~0 (byte reads and 32-bit reads of
    // the mixer are not valid AC'97 accesses).
    return size == 1U ? 0xFFU : 0xFFFFFFFFU;
}

void McpxApu::namWrite(std::uint32_t offset, std::uint32_t size, std::uint32_t value) noexcept {
    cas_ = 0;
    if (size != 2U || (offset & 1U) != 0U || offset + 2U > kAciMixerSize) {
        return;  // only 16-bit word writes reach the codec
    }
    writeAc97MixerRegister(static_cast<std::uint16_t>(offset),
                           static_cast<std::uint16_t>(value & 0xFFFFU));
}

// --- AC'97 bus master (NABM) --------------------------------------------------

void McpxApu::resetBusMaster(BusMasterRegs& r) noexcept {
    r.bdbar = 0;
    r.civ = 0;
    r.lvi = 0;
    r.sr = kAc97SrDch;
    r.picb = 0;
    r.piv = 0;
    r.cr &= kAc97CrDontClearMask;
    r.bdValid = false;
    r.bdAddr = 0;
    r.bdCtlLen = 0;
}

std::uint32_t McpxApu::nabmRead8(std::uint32_t offset) const noexcept {
    if (offset == kAc97Cas) {
        const std::uint32_t value = cas_;
        cas_ = 1;
        return value;
    }
    if (offset >= kAciBusMasterSize) {
        return 0xFFU;
    }
    const BusMasterRegs& r = bm_[(offset >> 4) & 7U];
    switch (offset & 0x0FU) {
        case kAc97BmCiv:
            return r.civ;
        case kAc97BmLvi:
            return r.lvi;
        case kAc97BmPiv:
            return r.piv;
        case kAc97BmCr:
            return r.cr;
        case kAc97BmSr:
            return static_cast<std::uint32_t>(r.sr & 0xFFU);
        default:
            return 0xFFU;
    }
}

std::uint32_t McpxApu::nabmRead(std::uint32_t offset, std::uint32_t size) const noexcept {
    auto read16 = [this](std::uint32_t off) -> std::uint32_t {
        if (off < kAciBusMasterSize) {
            const BusMasterRegs& r = bm_[(off >> 4) & 7U];
            if ((off & 0x0FU) == kAc97BmSr) {
                return r.sr;
            }
            if ((off & 0x0FU) == kAc97BmPicb) {
                return r.picb;
            }
        }
        const std::uint32_t lo = nabmRead8(off);
        const std::uint32_t hi = nabmRead8(off + 1U);
        return (lo & 0xFFU) | ((hi & 0xFFU) << 8);
    };

    if (size == 1U) {
        return nabmRead8(offset);
    }
    if (size == 2U) {
        return read16(offset);
    }
    // 32-bit reads (xemu nabm_readl).
    switch (offset) {
        case kAc97GlobCnt:
            return globCnt_;
        case kAc97GlobSta:
            return globSta_ | kAc97GsCodecReady;  // codec ready (GS_S0CR) hardwired
        default:
            break;
    }
    if (offset < kAciBusMasterSize) {
        const BusMasterRegs& r = bm_[(offset >> 4) & 7U];
        switch (offset & 0x0FU) {
            case kAc97BmBdbar:
                return r.bdbar;
            case kAc97BmCiv:
                return static_cast<std::uint32_t>(r.civ) | (static_cast<std::uint32_t>(r.lvi) << 8) |
                       (static_cast<std::uint32_t>(r.sr) << 16);
            case kAc97BmPicb:
                return static_cast<std::uint32_t>(r.picb) | (static_cast<std::uint32_t>(r.piv) << 16) |
                       (static_cast<std::uint32_t>(r.cr) << 24);
            default:
                break;
        }
    }
    return read16(offset) | (read16(offset + 2U) << 16);
}

void McpxApu::nabmWrite(std::uint32_t offset, std::uint32_t size, std::uint32_t value,
                        GuestMemory* memory) noexcept {
    auto writeSr = [this](BusMasterRegs& r, std::uint16_t val) {
        r.sr = static_cast<std::uint16_t>((r.sr | (val & ~(kAc97SrRoMask | kAc97SrWclearMask))) &
                                          ~(val & kAc97SrWclearMask));
        // DCH reflects the controller state: set while RPBM is clear.
        if ((r.cr & kAc97CrRpbm) == 0U) {
            r.sr |= kAc97SrDch;
        }
        refreshPcmOutInterrupt();
    };
    auto write8 = [this, &writeSr, memory](std::uint32_t off, std::uint32_t val) {
        if (off >= kAciBusMasterSize) {
            return;
        }
        const std::uint32_t block = (off >> 4) & 7U;
        BusMasterRegs& r = bm_[block];
        switch (off & 0x0FU) {
            case kAc97BmLvi:
                if ((r.cr & kAc97CrRpbm) != 0U && (r.sr & kAc97SrDch) != 0U) {
                    r.sr &= static_cast<std::uint16_t>(~(kAc97SrDch | kAc97SrCelv));
                    r.civ = r.piv;
                    r.piv = static_cast<std::uint8_t>((r.piv + 1U) % 32U);
                    if (block == kAc97PcmOutBlock) {
                        resetPcmOutStream();  // fresh resume after an underrun halt
                        if (memory != nullptr) {
                            (void)fetchPcmOutBd(r, *memory);
                        } else {
                            r.bdValid = false;
                        }
                    }
                }
                r.lvi = static_cast<std::uint8_t>(val % 32U);
                refreshPcmOutInterrupt();
                return;
            case kAc97BmCr:
                if ((val & kAc97CrRr) != 0U) {
                    resetBusMaster(r);
                    if (block == kAc97PcmOutBlock) {
                        resetPcmOutStream();
                        refreshPcmOutInterrupt();
                    }
                } else {
                    r.cr = static_cast<std::uint8_t>(val & kAc97CrValidMask);
                    if ((r.cr & kAc97CrRpbm) == 0U) {
                        r.sr |= kAc97SrDch;
                    } else {
                        r.civ = r.piv;
                        r.piv = static_cast<std::uint8_t>((r.piv + 1U) % 32U);
                        if (block == kAc97PcmOutBlock) {
                            resetPcmOutStream();
                            if (memory != nullptr) {
                                (void)fetchPcmOutBd(r, *memory);
                            } else {
                                r.bdValid = false;
                            }
                        }
                        r.sr &= static_cast<std::uint16_t>(~kAc97SrDch);
                    }
                    if (block == kAc97PcmOutBlock) {
                        refreshPcmOutInterrupt();
                    }
                }
                return;
            case kAc97BmSr:
                writeSr(r, static_cast<std::uint16_t>(val & 0xFFU));
                return;
            default:
                return;
        }
    };
    auto write16 = [this, &write8](std::uint32_t off, std::uint32_t val) {
        if (off < kAciBusMasterSize && (off & 0x0FU) == kAc97BmSr) {
            BusMasterRegs& r = bm_[(off >> 4) & 7U];
            r.sr = static_cast<std::uint16_t>((r.sr | (val & ~(kAc97SrRoMask | kAc97SrWclearMask))) &
                                              ~(val & kAc97SrWclearMask));
            if ((r.cr & kAc97CrRpbm) == 0U) {
                r.sr |= kAc97SrDch;
            }
            refreshPcmOutInterrupt();
            return;
        }
        write8(off, val & 0xFFU);
        write8(off + 1U, (val >> 8) & 0xFFU);
    };

    if (size == 1U) {
        write8(offset, value);
        return;
    }
    if (size == 2U) {
        write16(offset, value);
        return;
    }
    switch (offset) {
        case kAc97GlobCnt:
            if ((value & (kAc97GcWarmReset | kAc97GcColdReset)) == 0U) {
                globCnt_ = value & kAc97GcValidMask;
            }
            return;
        case kAc97GlobSta:
            globSta_ &= ~(value & kAc97GsWclearMask);
            globSta_ |= (value & ~(kAc97GsWclearMask | kAc97GsRoMask)) & kAc97GsValidMask;
            return;
        default:
            break;
    }
    if (offset < kAciBusMasterSize && (offset & 0x0FU) == kAc97BmBdbar) {
        bm_[(offset >> 4) & 7U].bdbar = value & ~3U;
        return;
    }
    write16(offset, value & 0xFFFFU);
    write16(offset + 2U, (value >> 16) & 0xFFFFU);
}

std::uint32_t McpxApu::aciRead(std::uint32_t offset, std::uint32_t size) const noexcept {
    if (offset < kAciMixerSize) {
        return namRead(offset, size);
    }
    if (offset < kAciMixerSize + kAciBusMasterSize) {
        return nabmRead(offset - kAciBusMasterBase, size);
    }
    return 0U;
}

void McpxApu::aciWrite(std::uint32_t offset, std::uint32_t size, std::uint32_t value,
                       GuestMemory* memory) noexcept {
    if (offset < kAciMixerSize) {
        namWrite(offset, size, value);
        return;
    }
    if (offset < kAciMixerSize + kAciBusMasterSize) {
        nabmWrite(offset - kAciBusMasterBase, size, value, memory);
    }
}

// --- Phase 22: AC'97 PCM Out bus-master DMA engine ---------------------------

void McpxApu::resetPcmOutStream() noexcept {
    resampleInit_ = false;
    curL_ = curR_ = 0;
    prevL_ = prevR_ = 0;
    phaseNum_ = 0;
    bupZeros_ = true;  // zero-pad until a completed last descriptor says otherwise
    hasLastSample_ = false;
    lastSampleL_ = lastSampleR_ = 0;
}

void McpxApu::resetAciDmaState() noexcept {
    resetPcmOutStream();
    pcmStats_ = PcmOutDmaStats{};
    outScratch_.clear();
}

std::uint32_t McpxApu::pcmOutSampleRate() const noexcept {
    return static_cast<std::uint32_t>(mixer_[kAc97PcmFrontDacRate >> 1]);
}

void McpxApu::pcmOutGain(float& left, float& right, bool& muted) const noexcept {
    const std::uint16_t master = mixer_[kAc97MasterVolume >> 1];
    const std::uint16_t pcm = mixer_[kAc97PcmOutVolume >> 1];
    muted = ((master & 0x8000U) != 0U) || ((pcm & 0x8000U) != 0U);
    // xemu update_combined_volume_out(): each volume register is an
    // attenuation field, max code = 0 dB, smaller code = more attenuation
    // (masks: master 6-bit 0x3F, PCM Out 5-bit 0x1F).
    const float masterL = (63.0f - static_cast<float>(std::min<std::uint32_t>((master >> 8) & 0x3FU, 0x3FU))) / 63.0f;
    const float masterR = (63.0f - static_cast<float>(std::min<std::uint32_t>(master & 0x3FU, 0x3FU))) / 63.0f;
    const float pcmL = (31.0f - static_cast<float>(std::min<std::uint32_t>((pcm >> 8) & 0x1FU, 0x1FU))) / 31.0f;
    const float pcmR = (31.0f - static_cast<float>(std::min<std::uint32_t>(pcm & 0x1FU, 0x1FU))) / 31.0f;
    left = masterL * pcmL;
    right = masterR * pcmR;
}

void McpxApu::refreshPcmOutInterrupt() noexcept {
    const BusMasterRegs& r = bm_[kAc97PcmOutBlock];
    const bool active = ((r.sr & kAc97SrBcis) != 0U && (r.cr & kAc97CrIoce) != 0U) ||
                        ((r.sr & kAc97SrLvbci) != 0U && (r.cr & kAc97CrLvbie) != 0U);
    if (active) {
        globSta_ |= kAc97GsPoint;
    } else {
        globSta_ &= ~kAc97GsPoint;
    }
}

void McpxApu::updatePcmOutSr(BusMasterRegs& r, std::uint16_t newSr) noexcept {
    r.sr = newSr;
    refreshPcmOutInterrupt();
}

bool McpxApu::fetchPcmOutBd(BusMasterRegs& r, GuestMemory& memory) noexcept {
    const std::uint32_t entryAddress =
        r.bdbar + static_cast<std::uint32_t>(r.civ % kAc97MaxBdEntries) * 8U;
    std::byte raw[8] = {};
    if (!dmaReadableRange(memory, entryAddress, 8U) ||
        !memory.read(entryAddress, std::span<std::byte>(raw, 8))) {
        r.bdValid = false;
        r.bdAddr = 0;
        r.bdCtlLen = 0;
        r.picb = 0;
        ++pcmStats_.badDescriptorReads;
        return false;
    }
    r.bdAddr = loadLe32(raw) & ~3U;
    r.bdCtlLen = loadLe32(raw + 4);
    r.picb = static_cast<std::uint16_t>(r.bdCtlLen & kAc97BdLengthMask);
    r.bdValid = true;
    ++pcmStats_.descriptorsFetched;
    return true;
}

void McpxApu::emitBupSample(std::int16_t& left, std::int16_t& right) noexcept {
    ++pcmStats_.underrunFrames;
    if (bupZeros_ || !hasLastSample_) {
        left = 0;
        right = 0;
    } else {
        left = lastSampleL_;
        right = lastSampleR_;
    }
}

void McpxApu::completePcmOutBuffer(BusMasterRegs& r, GuestMemory& memory) noexcept {
    std::uint16_t newSr = static_cast<std::uint16_t>(r.sr & ~kAc97SrCelv);
    if ((r.bdCtlLen & kAc97BdIoc) != 0U) {
        newSr |= kAc97SrBcis;
    }
    ++pcmStats_.buffersCompleted;
    if (r.civ == r.lvi) {
        // Last valid buffer finished: stop the engine and remember the
        // descriptor's underrun policy for the silence that follows.
        newSr |= static_cast<std::uint16_t>(kAc97SrLvbci | kAc97SrDch | kAc97SrCelv);
        bupZeros_ = (r.bdCtlLen & kAc97BdBup) != 0U;
        ++pcmStats_.underrunEvents;
    } else {
        r.civ = r.piv;
        r.piv = static_cast<std::uint8_t>((r.piv + 1U) % 32U);
        (void)fetchPcmOutBd(r, memory);
    }
    updatePcmOutSr(r, newSr);
}

void McpxApu::pullPcmOutFrame(GuestMemory& memory, BusMasterRegs& r, std::int16_t& left,
                              std::int16_t& right) noexcept {
    // Bounded descriptor walk: skips empty descriptors without recursing.
    for (int guard = 0; guard < static_cast<int>(kAc97MaxBdEntries) + 2; ++guard) {
        if ((r.cr & kAc97CrRpbm) == 0U) {
            left = 0;
            right = 0;
            return;
        }
        if ((r.sr & kAc97SrDch) != 0U) {
            emitBupSample(left, right);
            return;
        }
        if (!r.bdValid) {
            if (!fetchPcmOutBd(r, memory)) {
                r.sr |= kAc97SrDch;
                emitBupSample(left, right);
                return;
            }
        }
        if (r.picb == 0U) {
            if (r.civ == r.lvi) {
                r.sr |= kAc97SrDch;
                ++pcmStats_.underrunEvents;
                emitBupSample(left, right);
                return;
            }
            r.sr &= static_cast<std::uint16_t>(~kAc97SrCelv);
            r.civ = r.piv;
            r.piv = static_cast<std::uint8_t>((r.piv + 1U) % 32U);
            if (!fetchPcmOutBd(r, memory)) {
                r.sr |= kAc97SrDch;
                emitBupSample(left, right);
                return;
            }
            continue;
        }
        const std::uint32_t bytesToRead = r.picb >= 2U ? 4U : 2U;
        std::byte raw[4] = {};
        if (!dmaReadableRange(memory, r.bdAddr, bytesToRead) ||
            !memory.read(r.bdAddr, std::span<std::byte>(raw, bytesToRead))) {
            ++pcmStats_.badBufferReads;
            r.picb = 0;
            r.sr |= kAc97SrDch;
            emitBupSample(left, right);
            return;
        }
        left = loadLe16Signed(raw);
        right = bytesToRead == 4U ? loadLe16Signed(raw + 2) : left;
        r.bdAddr += bytesToRead;
        r.picb = static_cast<std::uint16_t>(r.picb - (bytesToRead == 4U ? 2U : 1U));
        lastSampleL_ = left;
        lastSampleR_ = right;
        hasLastSample_ = true;
        ++pcmStats_.sourceFramesRead;
        pcmStats_.bytesRead += bytesToRead;
        if (r.picb == 0U) {
            completePcmOutBuffer(r, memory);
        }
        return;
    }
    // Descriptor ring without any playable data: halt and pad with silence.
    r.sr |= kAc97SrDch;
    emitBupSample(left, right);
}

std::size_t McpxApu::pumpPcmOut(GuestMemory& memory, AudioBuffer* audio, std::size_t maxFrames) noexcept {
    if (maxFrames == 0U) {
        return 0U;
    }
    BusMasterRegs& r = bm_[kAc97PcmOutBlock];
    if ((r.cr & kAc97CrRpbm) == 0U) {
        return 0U;  // bus master not running
    }
    std::size_t budget = maxFrames;
    if (audio != nullptr) {
        // Headroom: when the host consumer is not draining, stop advancing
        // the DMA engine instead of overrunning the ring or spinning.
        const std::size_t free = audio->freeFrames();
        if (free < budget) {
            budget = free;
        }
        if (budget == 0U) {
            return 0U;
        }
    }
    std::uint32_t rate = pcmOutSampleRate();
    if (rate == 0U) {
        rate = kAudioSampleRate;  // invalid 0 Hz programming falls back to 48 kHz
    }
    rate = std::clamp<std::uint32_t>(rate, 8000U, 96000U);

    float gainL = 1.0f;
    float gainR = 1.0f;
    bool muted = false;
    pcmOutGain(gainL, gainR, muted);
    if (muted) {
        gainL = 0.0f;
        gainR = 0.0f;
    }

    outScratch_.resize(budget * kAudioChannels);
    if (!resampleInit_) {
        // Two-frame lookahead: `prev` is the source frame emitted at phase 0,
        // `cur` the next frame (interpolated against prev for fractional rates).
        pullPcmOutFrame(memory, r, prevL_, prevR_);
        pullPcmOutFrame(memory, r, curL_, curR_);
        phaseNum_ = 0;
        resampleInit_ = true;
    }
    for (std::size_t i = 0; i < budget; ++i) {
        // Linear interpolation between the previous and current source frame
        // (phaseNum_ / 48000 position inside the source frame).
        const double frac = static_cast<double>(phaseNum_) / static_cast<double>(kAudioSampleRate);
        double l = static_cast<double>(prevL_) + (static_cast<double>(curL_) - static_cast<double>(prevL_)) * frac;
        double rr = static_cast<double>(prevR_) + (static_cast<double>(curR_) - static_cast<double>(prevR_)) * frac;
        if (gainL != 1.0f) {
            l *= static_cast<double>(gainL);
        }
        if (gainR != 1.0f) {
            rr *= static_cast<double>(gainR);
        }
        l = std::clamp(l, -32768.0, 32767.0);
        rr = std::clamp(rr, -32768.0, 32767.0);
        outScratch_[i * kAudioChannels] = static_cast<std::int16_t>(std::lround(l));
        outScratch_[i * kAudioChannels + 1] = static_cast<std::int16_t>(std::lround(rr));
        phaseNum_ += rate;
        while (phaseNum_ >= kAudioSampleRate) {
            phaseNum_ -= kAudioSampleRate;
            prevL_ = curL_;
            prevR_ = curR_;
            pullPcmOutFrame(memory, r, curL_, curR_);
        }
    }
    pcmStats_.framesEmitted += budget;
    if (audio != nullptr) {
        return audio->writeSamples(outScratch_.data(), budget);
    }
    return budget;
}

// --- GuestMemory bus interface -----------------------------------------------

bool McpxApu::mmioRead(std::uint32_t address, std::span<std::byte> destination) const noexcept {
    if (destination.empty()) {
        return isMmioRange(address, 1);
    }
    if (!isMmioRange(address, destination.size())) {
        return false;
    }
    ++mmioReads_;
    const bool apu = isApuRange(address, destination.size());
    std::size_t done = 0;
    while (done < destination.size()) {
        const std::uint32_t a = address + static_cast<std::uint32_t>(done);
        const std::size_t remaining = destination.size() - done;
        std::uint32_t size = 1;
        if ((a & 3U) == 0U && remaining >= 4U) {
            size = 4;
        } else if ((a & 1U) == 0U && remaining >= 2U) {
            size = 2;
        }
        std::uint32_t value = 0;
        if (apu) {
            const std::uint32_t off = a - kApuBase;
            if (off < kApuMainRegisterBytes) {
                const std::uint32_t word = apuReadWord(off & ~3U);
                value = (word >> ((off & 3U) * 8U)) & laneMask(size);
            } else {
                // VP (0x20000) / GP (0x30000) / EP (0x50000) sub-regions and
                // the gaps: stage 1 accepts the access and reads zero.
                ++unimplementedRegionAccesses_;
                value = 0;
            }
        } else {
            const std::uint32_t off = a - kAciBase;
            if (off < kAciMixerSize) {
                // Mixer accesses keep their true width only when the whole
                // access fits the NAM window.
                const std::uint32_t effective =
                    (off + size <= kAciMixerSize) ? size : std::min<std::uint32_t>(size, kAciMixerSize - off);
                value = namRead(off, effective);
            } else {
                value = aciRead(off, size);
            }
        }
        storeLe(destination.data() + done, size, value);
        done += size;
    }
    return true;
}

bool McpxApu::mmioWrite(std::uint32_t address, std::span<const std::byte> source,
                        GuestMemory* memory) noexcept {
    if (!isMmioRange(address, source.size())) {
        return false;
    }
    ++mmioWrites_;
    const bool apu = isApuRange(address, source.size());
    std::size_t done = 0;
    while (done < source.size()) {
        const std::uint32_t a = address + static_cast<std::uint32_t>(done);
        const std::size_t remaining = source.size() - done;
        std::uint32_t size = 1;
        if ((a & 3U) == 0U && remaining >= 4U) {
            size = 4;
        } else if ((a & 1U) == 0U && remaining >= 2U) {
            size = 2;
        }
        const std::uint32_t value = loadLe(source.data() + done, size);
        if (apu) {
            const std::uint32_t off = a - kApuBase;
            if (off < kApuMainRegisterBytes) {
                const std::uint32_t aligned = off & ~3U;
                const std::uint32_t shift = (off & 3U) * 8U;
                if (aligned == kApuRegIsts) {
                    // W1C: only the written 1 bits are cleared.
                    apuWriteWord(aligned, (value << shift) & (laneMask(size) << shift), memory);
                } else if (size == 4U && (off & 3U) == 0U) {
                    apuWriteWord(aligned, value, memory);
                } else {
                    const std::uint32_t current = apuReadWord(aligned);
                    const std::uint32_t mask = laneMask(size) << shift;
                    const std::uint32_t merged = (current & ~mask) | ((value << shift) & mask);
                    apuWriteWord(aligned, merged, memory);
                }
            } else {
                ++unimplementedRegionAccesses_;
            }
        } else {
            const std::uint32_t off = a - kAciBase;
            if (off < kAciMixerSize) {
                const std::uint32_t effective =
                    (off + size <= kAciMixerSize) ? size : std::min<std::uint32_t>(size, kAciMixerSize - off);
                namWrite(off, effective, value);
            } else {
                aciWrite(off, size, value, memory);
            }
        }
        done += size;
    }
    return true;
}

}  // namespace cairn
