#include "cairn/nv2a.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "cairn/display.hpp"
#include "cairn/guest_memory.hpp"
#include "cairn/nv2a_pgraph.hpp"

namespace cairn {

Nv2a2D::Nv2a2D(std::size_t guestRamSize) noexcept : ramSize_(guestRamSize) {}

bool Nv2a2D::isMmioAddress(std::uint32_t address) noexcept {
    return address >= kNv2aMmioBase && address < kNv2aMmioEnd;
}

bool Nv2a2D::isMmioRange(std::uint32_t address, std::size_t length) noexcept {
    const std::uint64_t start = static_cast<std::uint64_t>(address);
    const std::uint64_t end = start + static_cast<std::uint64_t>(length);
    return start >= static_cast<std::uint64_t>(kNv2aMmioBase) &&
           end <= static_cast<std::uint64_t>(kNv2aMmioEnd) && end >= start;
}

std::uint32_t Nv2a2D::readRegister(std::uint32_t alignedAddress) const noexcept {
    switch (alignedAddress) {
        case kNv2aRegPcrtcIntr:
            return pcrtcIntr_;
        case kNv2aRegPcrtcIntrEn:
            return pcrtcIntrEn_;
        case kNv2aRegPcrtcStart:
            return pcrtcStart_;
        case kNv2aRegPfbCfg0:
            return pfbCfg0_;
        case kNv2aRegCairnWidth:
            return width_;
        case kNv2aRegCairnHeight:
            return height_;
        case kNv2aRegPfifoDmaPut:
            return pfifoDmaPut_;
        case kNv2aRegPfifoDmaGet:
            return pfifoDmaGet_;
        case kNv2aRegCairnPushBufferAddress:
            return pushBufferAddress_;
        case kNv2aRegCairnPushBufferLength:
            return pushBufferLength_;
        case kNv2aRegCairnPushBufferKick:
            return 0U;  // write-only kick; staged registers read back instead
        default:
            break;
    }
    if (alignedAddress >= kNv2aRegPramdacBase &&
        alignedAddress - kNv2aRegPramdacBase < kNv2aPramdacWindowSize) {
        return pramdac_[(alignedAddress - kNv2aRegPramdacBase) >> 2];
    }
    for (std::size_t i = 0; i < miscCount_; ++i) {
        if (misc_[i].first == alignedAddress) {
            return misc_[i].second;
        }
    }
    return 0U;
}

void Nv2a2D::writeRegister(std::uint32_t alignedAddress, std::uint32_t value) noexcept {
    switch (alignedAddress) {
        case kNv2aRegPcrtcIntr:
            pcrtcIntr_ = value;
            return;
        case kNv2aRegPcrtcIntrEn:
            pcrtcIntrEn_ = value;
            return;
        case kNv2aRegPfbCfg0:
            pfbCfg0_ = value;
            return;
        case kNv2aRegPcrtcStart: {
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
            return;
        }
        case kNv2aRegCairnWidth:
            if (value >= kNv2aMinFbWidth && value <= kNv2aMaxFbWidth) {
                width_ = value;
                dirty_ = true;
            } else {
                ++rejectedWrites_;
            }
            return;
        case kNv2aRegCairnHeight:
            if (value >= kNv2aMinFbHeight && value <= kNv2aMaxFbHeight) {
                height_ = value;
                dirty_ = true;
            } else {
                ++rejectedWrites_;
            }
            return;
        case kNv2aRegPfifoDmaPut:
            // Stored stub: real PFIFO DMA submission needs RAMHT channel
            // objects and context switching (not modelled). Reads back the
            // last value; actual pushbuffer execution uses the CAIRNX registers.
            pfifoDmaPut_ = value;
            return;
        case kNv2aRegPfifoDmaGet:
            pfifoDmaGet_ = value;  // stored stub, see DMA_PUT above
            return;
        case kNv2aRegCairnPushBufferAddress:
            pushBufferAddress_ = value & ~3U;  // 4-byte aligned guest RAM offset
            return;
        case kNv2aRegCairnPushBufferLength:
            pushBufferLength_ = value;  // length in 32-bit words, validated on kick
            return;
        case kNv2aRegCairnPushBufferKick: {
            // Kick submits the staged {address, length} pushbuffer to Nv2aPgraph.
            // Nothing is decoded here: RuntimeSession::syncFramebuffer() runs
            // queued buffers at render rate (30 fps), never per guest step.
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
    if (alignedAddress >= kNv2aRegPramdacBase &&
        alignedAddress - kNv2aRegPramdacBase < kNv2aPramdacWindowSize) {
        pramdac_[(alignedAddress - kNv2aRegPramdacBase) >> 2] = value;
        return;
    }
    for (std::size_t i = 0; i < miscCount_; ++i) {
        if (misc_[i].first == alignedAddress) {
            misc_[i].second = value;
            return;
        }
    }
    if (miscCount_ < kMaxMiscRegisters) {
        misc_[miscCount_] = {alignedAddress, value};
        ++miscCount_;
    }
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
        writeRegister(aligned, word);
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
    try {
        scratch_.resize(static_cast<std::size_t>(w) * h);
    } catch (...) {
        return false;
    }
    const std::size_t rowBytes = static_cast<std::size_t>(w) * sizeof(std::uint32_t);
    for (std::uint32_t y = 0; y < h; ++y) {
        const std::uint32_t rowAddress =
            static_cast<std::uint32_t>(start + static_cast<std::uint64_t>(y) * rowBytes);
        std::byte* row = reinterpret_cast<std::byte*>(scratch_.data()) +
                         static_cast<std::size_t>(y) * rowBytes;
        if (!memory.read(rowAddress, std::span<std::byte>(row, rowBytes))) {
            return false;
        }
    }
    // XRGB8888 leaves the top byte clear; the display pipeline expects opaque
    // ARGB_8888 pixels, so promote a zero alpha byte to 0xFF.
    for (std::uint32_t& pixel : scratch_) {
        if ((pixel >> 24) == 0U) {
            pixel |= 0xFF000000U;
        }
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
    pfbCfg0_ = 0;
    width_ = kNv2aDefaultFbWidth;
    height_ = kNv2aDefaultFbHeight;
    enabled_ = false;
    dirty_ = false;
    pramdac_.fill(0U);
    miscCount_ = 0;
    mmioReads_ = 0;
    mmioWrites_ = 0;
    rejectedWrites_ = 0;
    framesFlushed_ = 0;
    pfifoDmaPut_ = 0;
    pfifoDmaGet_ = 0;
    pushBufferAddress_ = 0;
    pushBufferLength_ = 0;
    pushBuffersSubmitted_ = 0;
    pushBuffersRejected_ = 0;
    scratch_.clear();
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
    state.pfifoDmaPut = pfifoDmaPut_;
    state.pfifoDmaGet = pfifoDmaGet_;
    state.pushBufferAddress = pushBufferAddress_;
    state.pushBufferLength = pushBufferLength_;
    state.pramdac = pramdac_;
    state.misc.reserve(miscCount_);
    for (std::size_t i = 0; i < miscCount_; ++i) {
        state.misc.emplace_back(misc_[i].first, misc_[i].second);
    }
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
        return false;  // must already be masked/aligned like a written register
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
        // Misc stubs only live inside the NV2A aperture at 4-byte aligned
        // offsets; anything else cannot have come from a real register write.
        if (!isMmioAddress(entry.first) || (entry.first & 3U) != 0U) {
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
    pfifoDmaPut_ = state.pfifoDmaPut;
    pfifoDmaGet_ = state.pfifoDmaGet;
    pushBufferAddress_ = state.pushBufferAddress;
    pushBufferLength_ = state.pushBufferLength;
    pramdac_ = state.pramdac;
    miscCount_ = state.misc.size();
    for (std::size_t i = 0; i < miscCount_; ++i) {
        misc_[i] = state.misc[i];
    }
    return true;
}

}  // namespace cairn
