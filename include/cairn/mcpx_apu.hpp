#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace cairn {

class GuestMemory;
class AudioBuffer;

// Phase 21 — MCPX APU / AC'97 (ACI) MMIO register foundation (stage 1),
// extended in phase 22 with the AC'97 PCM Out bus-master DMA engine.
//
// Register layout and reset values are taken from the public Xbox hardware
// documentation and the xemu reference implementation (read for semantics
// only, no code copied):
//   * xboxdevwiki "Memory": APU Registers 0xFE800000-0xFE87FFFF (512 KiB),
//     ACI (AC'97) Registers 0xFEC00000-0xFEC00FFF (4 KiB).
//   * xboxdevwiki "ACI": AC'97 bus-master PCM at MMIO 0x110, SPDIF at 0x170.
//   * xemu hw/xbox/mcpx/apu/apu_regs.h + apu.c: MCPX APU register offsets
//     (ISTS 0x1000, IEN 0x1004, FECTL 0x1100, FENADDR 0x115C, FEDECMETH 0x1300,
//     FEDECPARAM 0x1304, FEMEMADDR 0x1324, FEMEMDATA 0x1334, SECTL 0x2000,
//     XGSCNT 0x200C, VPVADDR 0x202C, VPSGEADDR 0x2030, VPSSLADDR 0x2034,
//     GPSADDR..EPFADDR 0x2040..0x204C, voice lists 0x2054..0x2074), the
//     0x80000 device window with VP (0x20000), GP (0x30000) and EP (0x50000)
//     sub-regions, the 0x20000-byte main register file and the zeroed reset
//     state; GP/EP/FE reset register GPRST/EPRST at 0xFFFC.
//   * xemu hw/xbox/mcpx/aci.c: ACI MMIO = AC'97 mixer (NAM) at 0x000..0x0FF
//     and bus master (NABM) at 0x100..0x17F, on a 0x1000 region.
//   * xemu hw/audio/ac97.c + ac97_int.h: NAM word-only mixer registers
//     (reset register 0x00, master volume 0x02, PCM out volume 0x18, record
//     select 0x1A, powerdown 0x26, extended audio ID 0x28, extended audio
//     control 0x2A, DAC/ADC rates 0x2C..0x34, vendor IDs 0x7C/0x7E), NABM
//     bus-master blocks PI 0x00 / PO 0x10 / MC 0x20 / SO 0x70 with BDBAR +0,
//     CIV +4, LVI +5, SR +6, PICB +8, PIV +10, CR +11, GLOB_CNT +0x2C,
//     GLOB_STA +0x30 and CAS +0x34.
//
// Stage 1 (phase 21): register storage, reset, interrupts/status, voice
// base-address registers, the AC'97 mixer model (Sigmatel STAC9700 IDs as in
// xemu: 0x8384 / 0x7600, extended audio ID 0x0809, 48 kHz rates 0xBB80) and
// the AC'97 bus-master register block with its codec-ready status bit
// (GLOB_STA bit 8, always asserted like xemu). There is NO audio synthesis,
// VP voice processing or GP/EP DSP execution — the VP/GP/EP sub-regions
// accept accesses (reads return 0) so guest drivers do not fault.
//
// Phase 22: AC'97 PCM Out bus-master DMA (PCI bus master block 1, NABM
// 0x110..0x11F). pumpPcmOut() walks the guest's Buffer Descriptor List
// (32 entries x 8 bytes at BDBAR + index * 8), reads real 16-bit interleaved
// stereo PCM from guest RAM, applies the NAM master/PCM Out volume and mute
// bits, resamples the NAM PCM Front DAC rate (0x2C, default 48000 Hz) to
// 48 kHz and writes the result into the caller's AudioBuffer. Entry layout
// verified against xemu hw/audio/ac97.c and the Intel ICH AC'97 PRM:
//   +0 uint32 physAddr   guest address of the buffer (low 2 bits ignored)
//   +4 uint32 controlLen bits 15:0 buffer length in 16-bit samples (a stereo
//                        frame is two samples, so byte length = length * 2 and
//                        frames = length / 2); bit 31 IOC (interrupt on
//                        completion -> SR.BCIS); bit 30 BUP (buffer underrun
//                        policy: 1 = transmit zeros after the last valid
//                        buffer, 0 = hold the last valid sample).
// PCM In / Mic In / SPDIF Out stay register-only. The existing CAIRNX
// AudioBuffer / CairnAudioSubmit / CairnAudioTone HLE hooks are unchanged and
// independent of this device.
class McpxApu final {
public:
    // Windows (xboxdevwiki Memory).
    static constexpr std::uint32_t kApuBase = 0xFE800000U;
    static constexpr std::uint32_t kApuSize = 0x00080000U;
    static constexpr std::uint32_t kAciBase = 0xFEC00000U;
    static constexpr std::uint32_t kAciSize = 0x00001000U;

    // --- MCPX APU main register offsets (xemu apu_regs.h) -------------------
    static constexpr std::uint32_t kApuMainRegisterBytes = 0x00020000U;  // xemu regs[0x20000]
    static constexpr std::uint32_t kApuVpRegionOffset = 0x00020000U;     // 0x10000 bytes in xemu
    static constexpr std::uint32_t kApuGpRegionOffset = 0x00030000U;     // 0x10000 bytes in xemu
    static constexpr std::uint32_t kApuEpRegionOffset = 0x00050000U;     // 0x10000 bytes in xemu
    static constexpr std::uint32_t kApuRegionBytes = 0x00010000U;

    static constexpr std::uint32_t kApuRegIsts = 0x00001000U;
    static constexpr std::uint32_t kApuRegIen = 0x00001004U;
    static constexpr std::uint32_t kApuRegFectl = 0x00001100U;
    static constexpr std::uint32_t kApuRegFecv = 0x00001110U;
    static constexpr std::uint32_t kApuRegFeav = 0x00001118U;
    static constexpr std::uint32_t kApuRegFenaddr = 0x0000115CU;
    static constexpr std::uint32_t kApuRegFedecmeth = 0x00001300U;
    static constexpr std::uint32_t kApuRegFedecparam = 0x00001304U;
    static constexpr std::uint32_t kApuRegFememaddr = 0x00001324U;
    static constexpr std::uint32_t kApuRegFememdata = 0x00001334U;
    static constexpr std::uint32_t kApuRegFetforce0 = 0x00001500U;
    static constexpr std::uint32_t kApuRegFetforce1 = 0x00001504U;
    static constexpr std::uint32_t kApuRegSectl = 0x00002000U;
    static constexpr std::uint32_t kApuRegXgscnt = 0x0000200CU;
    static constexpr std::uint32_t kApuRegVpvaddr = 0x0000202CU;
    static constexpr std::uint32_t kApuRegVpsgeaddr = 0x00002030U;
    static constexpr std::uint32_t kApuRegVpssladdr = 0x00002034U;
    static constexpr std::uint32_t kApuRegGpsaddr = 0x00002040U;
    static constexpr std::uint32_t kApuRegGpfaddr = 0x00002044U;
    static constexpr std::uint32_t kApuRegEpsaddr = 0x00002048U;
    static constexpr std::uint32_t kApuRegEpfaddr = 0x0000204CU;
    static constexpr std::uint32_t kApuRegTvl2d = 0x00002054U;
    static constexpr std::uint32_t kApuRegCvl2d = 0x00002058U;
    static constexpr std::uint32_t kApuRegNvl2d = 0x0000205CU;
    static constexpr std::uint32_t kApuRegTvl3d = 0x00002060U;
    static constexpr std::uint32_t kApuRegCvl3d = 0x00002064U;
    static constexpr std::uint32_t kApuRegNvl3d = 0x00002068U;
    static constexpr std::uint32_t kApuRegTvlmp = 0x0000206CU;
    static constexpr std::uint32_t kApuRegCvlmp = 0x00002070U;
    static constexpr std::uint32_t kApuRegNvlmp = 0x00002074U;
    static constexpr std::uint32_t kApuRegGpRst = 0x0000FFFCU;  // NV_PAPU_GPRST (also EPRST)
    static constexpr std::uint32_t kApuRegEpRst = 0x0000FFFCU;

    // NV_PAPU_ISTS bits (xemu apu_regs.h).
    static constexpr std::uint32_t kIstsGint = 1U << 0;
    static constexpr std::uint32_t kIstsFetint = 1U << 4;
    static constexpr std::uint32_t kIstsFenint = 1U << 5;
    static constexpr std::uint32_t kIstsFevint = 1U << 6;
    // NV_PAPU_FECTL field masks.
    static constexpr std::uint32_t kFectlFemethmodeMask = 0x000000E0U;
    static constexpr std::uint32_t kFectlFemethmodeFreeRunning = 0x00000000U;
    static constexpr std::uint32_t kFectlFemethmodeHalted = 0x00000080U;
    static constexpr std::uint32_t kFectlFemethmodeTrapped = 0x000000E0U;
    // NV_PAPU_SECTL field mask.
    static constexpr std::uint32_t kSectlXcntmodeMask = 0x00000018U;
    static constexpr std::uint32_t kSectlXcntmodeOff = 0x00000000U;
    // NV_PAPU_GPRST bits.
    static constexpr std::uint32_t kGprstMask = 0x0000000FU;

    // One MCPX APU audio frame is 32 samples at 48 kHz (0.6 ms); a 60 Hz
    // vertical blank carries 800 samples = 25 frames.
    static constexpr std::uint32_t kSamplesPerApuFrame = 32U;
    static constexpr std::uint32_t kAudioFramesPerVblank = 25U;

    // --- AC'97 (ACI) layout (xemu hw/xbox/mcpx/aci.c) ------------------------
    static constexpr std::uint32_t kAciMixerBase = 0x000U;       // NAM 0x000..0x0FF
    static constexpr std::uint32_t kAciMixerSize = 0x100U;
    static constexpr std::uint32_t kAciBusMasterBase = 0x100U;   // NABM 0x100..0x17F
    static constexpr std::uint32_t kAciBusMasterSize = 0x80U;

    // AC'97 mixer register indexes (NAM word offsets; xemu hw/audio/ac97.h).
    static constexpr std::uint16_t kAc97Reset = 0x00U;
    static constexpr std::uint16_t kAc97MasterVolume = 0x02U;
    static constexpr std::uint16_t kAc97PcmOutVolume = 0x18U;
    static constexpr std::uint16_t kAc97RecordSelect = 0x1AU;
    static constexpr std::uint16_t kAc97RecordGain = 0x1CU;
    static constexpr std::uint16_t kAc97Powerdown = 0x26U;
    static constexpr std::uint16_t kAc97ExtendedAudioId = 0x28U;
    static constexpr std::uint16_t kAc97ExtendedAudioCtrl = 0x2AU;
    static constexpr std::uint16_t kAc97PcmFrontDacRate = 0x2CU;
    static constexpr std::uint16_t kAc97PcmSurroundDacRate = 0x2EU;
    static constexpr std::uint16_t kAc97PcmLfeDacRate = 0x30U;
    static constexpr std::uint16_t kAc97PcmLrAdcRate = 0x32U;
    static constexpr std::uint16_t kAc97MicAdcRate = 0x34U;
    static constexpr std::uint16_t kAc97VendorId1 = 0x7CU;
    static constexpr std::uint16_t kAc97VendorId2 = 0x7EU;

    // Reset values (xemu ac97.c mixer_reset — Sigmatel STAC9700 model).
    static constexpr std::uint16_t kAc97VendorId1Value = 0x8384U;
    static constexpr std::uint16_t kAc97VendorId2Value = 0x7600U;
    static constexpr std::uint16_t kAc97ExtendedAudioIdValue = 0x0809U;
    static constexpr std::uint16_t kAc97ExtendedAudioCtrlValue = 0x0009U;  // VRA | VRM
    static constexpr std::uint16_t kAc97Rate48000Value = 0xBB80U;          // 48000 Hz
    static constexpr std::uint16_t kAc97PowerdownReadyValue = 0x000FU;     // all sections ready
    static constexpr std::uint16_t kAc97MasterVolumeResetValue = 0x8000U;  // muted
    static constexpr std::uint16_t kAc97PcmOutVolumeResetValue = 0x8808U;
    static constexpr std::uint16_t kAc97RecordGainResetValue = 0x8808U;

    // AC'97 NABM register offsets relative to kAciBusMasterBase
    // (bus-master block start = index * 0x10: PI 0x00, PO 0x10, MC 0x20, SO 0x70).
    static constexpr std::uint32_t kAc97BmPcmIn = 0x00U;
    static constexpr std::uint32_t kAc97BmPcmOut = 0x10U;
    static constexpr std::uint32_t kAc97BmMicIn = 0x20U;
    static constexpr std::uint32_t kAc97BmSpdifOut = 0x70U;
    static constexpr std::uint32_t kAc97BmBdbar = 0x00U;
    static constexpr std::uint32_t kAc97BmCiv = 0x04U;
    static constexpr std::uint32_t kAc97BmLvi = 0x05U;
    static constexpr std::uint32_t kAc97BmSr = 0x06U;
    static constexpr std::uint32_t kAc97BmPicb = 0x08U;
    static constexpr std::uint32_t kAc97BmPiv = 0x0AU;
    static constexpr std::uint32_t kAc97BmCr = 0x0BU;
    static constexpr std::uint32_t kAc97GlobCnt = 0x2CU;
    static constexpr std::uint32_t kAc97GlobSta = 0x30U;
    static constexpr std::uint32_t kAc97Cas = 0x34U;

    // --- Phase 22: AC'97 PCM Out bus-master DMA constants --------------------
    static constexpr std::uint32_t kAc97PcmOutBlock = 1U;    // bm_[1]: NABM +0x10
    static constexpr std::uint32_t kAc97MaxBdEntries = 32U;  // CIV/LVI/PIV ring
    static constexpr std::uint32_t kAc97BdIoc = 1U << 31;    // interrupt on completion
    static constexpr std::uint32_t kAc97BdBup = 1U << 30;    // buffer underrun policy
    static constexpr std::uint32_t kAc97BdLengthMask = 0xFFFFU;
    static constexpr std::uint32_t kAc97GsPoint = 1U << 6;   // GLOB_STA PCM Out interrupt
    // 60 Hz virtual blank = 25 APU frames x 32 samples = 800 48 kHz frames.
    static constexpr std::size_t kPcmOutFramesPerVblank =
        static_cast<std::size_t>(kSamplesPerApuFrame) * kAudioFramesPerVblank;

    // Phase 22 PCM Out DMA counters (host-side diagnostics for tests/probes).
    struct PcmOutDmaStats {
        std::uint64_t descriptorsFetched = 0;   // BDL entries loaded
        std::uint64_t buffersCompleted = 0;     // descriptors finished
        std::uint64_t sourceFramesRead = 0;     // stereo frames pulled from guest RAM
        std::uint64_t bytesRead = 0;            // guest PCM bytes read
        std::uint64_t framesEmitted = 0;        // 48 kHz output frames produced
        std::uint64_t underrunFrames = 0;       // output frames filled by BUP policy
        std::uint64_t underrunEvents = 0;       // CIV == LVI halt events (DMA underrun)
        std::uint64_t badDescriptorReads = 0;   // BDL fetch outside RAM / read failure
        std::uint64_t badBufferReads = 0;       // PCM buffer read failure
    };

    // AC'97 status/control bits (xemu ac97.c).
    static constexpr std::uint16_t kAc97SrDch = 1U << 0;      // DMA controller halted (ro)
    static constexpr std::uint16_t kAc97SrCelv = 1U << 1;     // current equals last valid (ro)
    static constexpr std::uint16_t kAc97SrLvbci = 1U << 2;    // last valid buffer interrupt (rwc)
    static constexpr std::uint16_t kAc97SrBcis = 1U << 3;     // buffer completion interrupt (rwc)
    static constexpr std::uint16_t kAc97SrFifoe = 1U << 4;    // FIFO error (rwc)
    static constexpr std::uint16_t kAc97SrRoMask = kAc97SrDch | kAc97SrCelv;
    static constexpr std::uint16_t kAc97SrWclearMask = kAc97SrFifoe | kAc97SrBcis | kAc97SrLvbci;
    static constexpr std::uint8_t kAc97CrRpbm = 1U << 0;      // run / pause bus master
    static constexpr std::uint8_t kAc97CrRr = 1U << 1;        // reset registers
    static constexpr std::uint8_t kAc97CrLvbie = 1U << 2;     // last valid buffer interrupt enable
    static constexpr std::uint8_t kAc97CrFeie = 1U << 3;      // FIFO error interrupt enable
    static constexpr std::uint8_t kAc97CrIoce = 1U << 4;      // interrupt on completion enable
    static constexpr std::uint8_t kAc97CrValidMask = 0x1FU;
    static constexpr std::uint8_t kAc97CrDontClearMask = 0x1CU;  // IOCE | FEIE | LVBIE
    static constexpr std::uint32_t kAc97GcWarmReset = 1U << 2;   // GC_WR
    static constexpr std::uint32_t kAc97GcColdReset = 1U << 1;   // GC_CR
    static constexpr std::uint32_t kAc97GcValidMask = 0x3FU;
    static constexpr std::uint32_t kAc97GsCodecReady = 1U << 8;  // GS_S0CR (ro, always set)
    static constexpr std::uint32_t kAc97GsRoMask = (1U << 14) | (1U << 13) | (1U << 12) | (1U << 9) |
                                                   (1U << 8) | (1U << 7) | (1U << 6) | (1U << 5) |
                                                   (1U << 4) | (1U << 3) | (1U << 2) | (1U << 1);
    static constexpr std::uint32_t kAc97GsWclearMask = (1U << 15) | (1U << 11) | (1U << 10) | 1U;
    static constexpr std::uint32_t kAc97GsValidMask = (1U << 18) - 1U;
    static constexpr std::uint16_t kAc97EacsVra = 1U << 0;  // variable rate audio (DAC/ADC)
    static constexpr std::uint16_t kAc97EacsVrm = 1U << 3;  // variable rate mic

    McpxApu();
    ~McpxApu() = default;
    McpxApu(const McpxApu&) = delete;
    McpxApu& operator=(const McpxApu&) = delete;

    // Full hardware reset: main APU register file zeroed (xemu regs[0x20000]),
    // interrupts cleared, audio frame counter zeroed, AC'97 mixer reset to the
    // STAC9700 defaults and all bus-master blocks halted (SR_DCH set).
    void reset() noexcept;

    [[nodiscard]] static bool isApuRange(std::uint32_t address, std::size_t length) noexcept;
    [[nodiscard]] static bool isAciRange(std::uint32_t address, std::size_t length) noexcept;
    [[nodiscard]] static bool isMmioRange(std::uint32_t address, std::size_t length) noexcept;

    // MMIO access from GuestMemory (1/2/4-byte accesses or any aligned span).
    // Returns false only when the range is outside both windows.
    [[nodiscard]] bool mmioRead(std::uint32_t address, std::span<std::byte> destination) const noexcept;
    bool mmioWrite(std::uint32_t address, std::span<const std::byte> source,
                   GuestMemory* memory = nullptr) noexcept;

    // Direct main-register access for tests / runtime (word offset in the
    // 0x20000-byte main register file; NV_PAPU_XGSCNT and NV_PAPU_ISTS are
    // computed).
    [[nodiscard]] std::uint32_t apuRegister(std::uint32_t offset) const noexcept;
    void setApuRegister(std::uint32_t offset, std::uint32_t value,
                        GuestMemory* memory = nullptr) noexcept;

    // AC'97 mixer (NAM) register access (index = word register 0x00..0x7E).
    [[nodiscard]] std::uint16_t ac97MixerRegister(std::uint16_t reg) const noexcept;
    void writeAc97MixerRegister(std::uint16_t reg, std::uint16_t value) noexcept;
    // AC'97 global status as read by the guest (always includes GS_S0CR).
    [[nodiscard]] std::uint32_t ac97GlobalStatus() const noexcept {
        return globSta_ | kAc97GsCodecReady;
    }
    [[nodiscard]] bool ac97CodecReady() const noexcept { return true; }  // GS_S0CR hardwired

    // Synthetic audio frame clock: the runtime calls this once per 60 Hz
    // virtual blank, advancing NV_PAPU_XGSCNT by 25 frames = 800 samples
    // (48000 Hz / 60).
    void onVblank() noexcept;
    [[nodiscard]] std::uint64_t audioFrameCounter() const noexcept { return audioFrames_; }
    [[nodiscard]] std::uint32_t xgscnt() const noexcept {
        return static_cast<std::uint32_t>(audioFrames_ * kSamplesPerApuFrame);
    }

    // True when the front-end is trapped (FECTL FEMETHMODE = TRAPPED) or an
    // enabled interrupt is pending: (ISTS & IEN) != 0, with GINTSTS tracked.
    [[nodiscard]] bool irqAsserted() const noexcept { return (ists_ & kIstsGint) != 0U; }
    [[nodiscard]] bool frontEndRunning() const noexcept;

    // --- Phase 22: AC'97 PCM Out DMA engine ---------------------------------
    // Advances the PCM Out bus-master DMA by up to `maxFrames` 48 kHz stereo
    // output frames. When `audio` is non-null the budget is clamped to the
    // ring's free headroom (freeFrames()) so a stalled AudioTrack consumer
    // applies clean back-pressure instead of overrunning the ring, and the
    // produced frames are written with AudioBuffer::writeSamples(); the return
    // value is the number of frames stored. When `audio` is null the engine
    // still advances deterministically (frames are produced into a reused
    // scratch buffer and discarded) and `maxFrames` frames are returned.
    // Returns 0 when PCM Out is not running (CR.RPBM clear) or the ring is
    // full. Safe to call at the virtual blank cadence or from the host audio
    // consumer thread (RuntimeSession::pumpAc97Audio).
    std::size_t pumpPcmOut(GuestMemory& memory, AudioBuffer* audio, std::size_t maxFrames) noexcept;
    // NAM 0x2C PCM Front DAC rate as programmed (0 is treated as 48000 Hz and
    // out-of-range values are clamped to 8000..96000 by the pump).
    [[nodiscard]] std::uint32_t pcmOutSampleRate() const noexcept;
    // Combined NAM output gain 0.0..1.0 per channel from Master Volume 0x02
    // (6-bit fields, 0x3F = max attenuation) x PCM Out Volume 0x18 (5-bit
    // fields, 0x1F = max attenuation), with the mute bits (bit 15 of either
    // register) folded into `muted` (xemu update_combined_volume_out).
    void pcmOutGain(float& left, float& right, bool& muted) const noexcept;
    // True while the AC'97 GLOB_STA PCM Out interrupt (GS_POINT, bit 6) is
    // asserted: (SR.BCIS && CR.IOCE) || (SR.LVBCI && CR.LVBIE).
    [[nodiscard]] bool ac97PcmOutIrq() const noexcept { return (globSta_ & kAc97GsPoint) != 0U; }
    [[nodiscard]] const PcmOutDmaStats& pcmOutStats() const noexcept { return pcmStats_; }
    // Live PCM Out ring state (mirrors the NABM registers; also readable via MMIO).
    [[nodiscard]] std::uint8_t pcmOutCiv() const noexcept { return bm_[kAc97PcmOutBlock].civ; }
    [[nodiscard]] std::uint8_t pcmOutLvi() const noexcept { return bm_[kAc97PcmOutBlock].lvi; }
    [[nodiscard]] std::uint8_t pcmOutPiv() const noexcept { return bm_[kAc97PcmOutBlock].piv; }
    [[nodiscard]] std::uint16_t pcmOutPicb() const noexcept { return bm_[kAc97PcmOutBlock].picb; }
    [[nodiscard]] std::uint16_t pcmOutSr() const noexcept { return bm_[kAc97PcmOutBlock].sr; }
    [[nodiscard]] std::uint8_t pcmOutCr() const noexcept { return bm_[kAc97PcmOutBlock].cr; }


    [[nodiscard]] std::uint64_t mmioReads() const noexcept { return mmioReads_; }
    [[nodiscard]] std::uint64_t mmioWrites() const noexcept { return mmioWrites_; }
    [[nodiscard]] std::uint64_t unimplementedRegionAccesses() const noexcept {
        return unimplementedRegionAccesses_;
    }

private:
    struct BusMasterRegs {
        std::uint32_t bdbar = 0;
        std::uint8_t civ = 0;
        std::uint8_t lvi = 0;
        std::uint16_t sr = 0;
        std::uint16_t picb = 0;
        std::uint8_t piv = 0;
        std::uint8_t cr = 0;
        // Phase 22: fetched Buffer Descriptor (currently playing entry).
        bool bdValid = false;
        std::uint32_t bdAddr = 0;    // next guest byte address inside the buffer
        std::uint32_t bdCtlLen = 0;  // raw control/length word (IOC/BUP/length)
    };
    static constexpr std::size_t kBusMasterBlockCount = 8;

    void resetMixer() noexcept;
    void resetBusMaster(BusMasterRegs& r) noexcept;
    void updateIrq() noexcept;

    std::uint32_t apuReadWord(std::uint32_t offset) const noexcept;
    void apuWriteWord(std::uint32_t offset, std::uint32_t value, GuestMemory* memory) noexcept;

    [[nodiscard]] std::uint32_t aciRead(std::uint32_t offset, std::uint32_t size) const noexcept;
    void aciWrite(std::uint32_t offset, std::uint32_t size, std::uint32_t value,
                  GuestMemory* memory) noexcept;
    [[nodiscard]] std::uint32_t namRead(std::uint32_t offset, std::uint32_t size) const noexcept;
    void namWrite(std::uint32_t offset, std::uint32_t size, std::uint32_t value) noexcept;
    [[nodiscard]] std::uint32_t nabmRead(std::uint32_t offset, std::uint32_t size) const noexcept;
    void nabmWrite(std::uint32_t offset, std::uint32_t size, std::uint32_t value,
                   GuestMemory* memory) noexcept;
    [[nodiscard]] std::uint32_t nabmRead8(std::uint32_t offset) const noexcept;

    // Phase 22 PCM Out DMA helpers.
    bool fetchPcmOutBd(BusMasterRegs& r, GuestMemory& memory) noexcept;
    void pullPcmOutFrame(GuestMemory& memory, BusMasterRegs& r, std::int16_t& left,
                         std::int16_t& right) noexcept;
    void completePcmOutBuffer(BusMasterRegs& r, GuestMemory& memory) noexcept;
    void updatePcmOutSr(BusMasterRegs& r, std::uint16_t newSr) noexcept;
    void refreshPcmOutInterrupt() noexcept;
    void emitBupSample(std::int16_t& left, std::int16_t& right) noexcept;
    void resetPcmOutStream() noexcept;
    void resetAciDmaState() noexcept;

    // MCPX APU main register file: xemu keeps 0x20000 u32 entries indexed by
    // byte offset; only the 4-byte aligned words of the 0x20000-byte main
    // window are real registers here.
    std::vector<std::uint32_t> regs_;
    std::uint32_t ists_ = 0;
    std::uint64_t audioFrames_ = 0;

    // AC'97 mixer (NAM) 128 word registers (byte offsets 0x00..0xFE).
    std::uint16_t mixer_[128] = {};
    // AC'97 bus master (NABM).
    BusMasterRegs bm_[kBusMasterBlockCount];
    std::uint32_t globCnt_ = 0;
    std::uint32_t globSta_ = 0;
    mutable std::uint32_t cas_ = 0;

    // Phase 22: PCM Out resampler / underrun / statistics state.
    bool resampleInit_ = false;               // cur frame prefetched
    std::int16_t curL_ = 0, curR_ = 0;        // current source frame
    std::int16_t prevL_ = 0, prevR_ = 0;      // previous source frame
    std::uint32_t phaseNum_ = 0;              // 0..47999 of a source frame step
    bool bupZeros_ = true;                    // underrun policy: zeros vs last sample
    bool hasLastSample_ = false;
    std::int16_t lastSampleL_ = 0, lastSampleR_ = 0;
    PcmOutDmaStats pcmStats_{};
    std::vector<std::int16_t> outScratch_;    // reused 48 kHz interleaved output

    mutable std::uint64_t mmioReads_ = 0;
    std::uint64_t mmioWrites_ = 0;
    mutable std::uint64_t unimplementedRegionAccesses_ = 0;
};

}  // namespace cairn
