#include "cairn/guest_memory.hpp"

#include <algorithm>
#include <stdexcept>

#include "cairn/block_cache.hpp"
#include "cairn/mcpx_apu.hpp"
#include "cairn/nv2a.hpp"

namespace cairn {

GuestMemory::GuestMemory(std::size_t size) : ram_(size) {
    if (size == 0 || size > UINT32_MAX) {
        throw std::invalid_argument("guest RAM size must fit the 32-bit guest address space");
    }
}

std::size_t GuestMemory::size() const noexcept {
    return ram_.size();
}

bool GuestMemory::contains(std::uint32_t address, std::size_t length) const noexcept {
    const auto start = static_cast<std::size_t>(address);
    return start <= ram_.size() && length <= ram_.size() - start;
}

namespace {

// Maps the retail-Xbox Shadow RAM alias 0xF0000000.. onto main RAM. Returns
// true and writes the RAM offset when address lies inside the alias window.
inline bool aliasWindowOffset(std::uint32_t address, std::size_t length, std::uint32_t base,
                             std::uint32_t windowSize, std::size_t ramSize,
                             std::uint32_t& offset) noexcept {
    if (address < base) {
        return false;
    }
    const std::uint64_t delta = static_cast<std::uint64_t>(address) - base;
    if (delta + length > ramSize || delta + length > windowSize) {
        return false;
    }
    offset = static_cast<std::uint32_t>(delta);
    return true;
}

inline bool shadowRamOffset(std::uint32_t address, std::size_t length, std::size_t ramSize,
                            std::uint32_t& offset) noexcept {
    return aliasWindowOffset(address, length, GuestMemory::kShadowRamBase,
                             GuestMemory::kShadowRamSize, ramSize, offset) ||
           aliasWindowOffset(address, length, GuestMemory::kKernelRamBase,
                             GuestMemory::kKernelRamSize, ramSize, offset);
}

}  // namespace

void GuestMemory::notifyReadWatch(std::uint32_t offset, std::size_t length) const noexcept {
    if (readWatchFlag_ == nullptr || length == 0U) {
        return;
    }
    if (offset < readWatchEnd_ && offset + length > readWatchStart_) {
        if (!readWatchFlag_->load(std::memory_order_relaxed)) {
            readWatchFlag_->store(true, std::memory_order_relaxed);
        }
    }
}

bool GuestMemory::read(std::uint32_t address, std::span<std::byte> destination) const noexcept {
    if (nv2a_ != nullptr && Nv2a2D::isMmioRange(address, destination.size())) {
        return nv2a_->mmioRead(address, destination);
    }
    if (apu_ != nullptr && McpxApu::isMmioRange(address, destination.size())) {
        return apu_->mmioRead(address, destination);
    }
    std::uint32_t offset = 0;
    if (shadowRamOffset(address, destination.size(), ram_.size(), offset)) {
        notifyReadWatch(offset, destination.size());
        std::copy_n(ram_.begin() + offset, destination.size(), destination.begin());
        return true;
    }
    if (!contains(address, destination.size())) {
        return false;
    }
    notifyReadWatch(address, destination.size());
    std::copy_n(ram_.begin() + address, destination.size(), destination.begin());
    return true;
}

bool GuestMemory::write(std::uint32_t address, std::span<const std::byte> source) noexcept {
    if (nv2a_ != nullptr && Nv2a2D::isMmioRange(address, source.size())) {
        return nv2a_->mmioWrite(address, source, this);
    }
    if (apu_ != nullptr && McpxApu::isMmioRange(address, source.size())) {
        return apu_->mmioWrite(address, source, this);
    }
    std::uint32_t offset = 0;
    const bool viaShadow = shadowRamOffset(address, source.size(), ram_.size(), offset);
    if (!viaShadow && !contains(address, source.size())) {
        return false;
    }
    const std::uint32_t ramAddress = viaShadow ? offset : address;
    std::copy(source.begin(), source.end(), ram_.begin() + ramAddress);
    if (blockCache_ != nullptr) {
        // Phase-9 SMC safety: any store that overlaps a cached decoded block
        // drops that block before the next guest step can reuse it.
        blockCache_->invalidateRange(ramAddress, static_cast<std::uint32_t>(source.size()));
    }
    return true;
}

void GuestMemory::invalidateCodeCacheAll() noexcept {
    if (blockCache_ != nullptr) {
        blockCache_->invalidateAll();
    }
}

std::byte* GuestMemory::ramWritePointer(std::uint32_t address, std::size_t length) noexcept {
    if (length == 0U || !contains(address, length)) {
        return nullptr;
    }
    if (nv2a_ != nullptr && Nv2a2D::isMmioRange(address, length)) {
        return nullptr;
    }
    if (apu_ != nullptr && McpxApu::isMmioRange(address, length)) {
        return nullptr;
    }
    return ram_.data() + address;
}

const std::byte* GuestMemory::ramReadPointer(std::uint32_t address, std::size_t length) const noexcept {
    if (length == 0U || !contains(address, length)) {
        return nullptr;
    }
    if (nv2a_ != nullptr && Nv2a2D::isMmioRange(address, length)) {
        return nullptr;
    }
    if (apu_ != nullptr && McpxApu::isMmioRange(address, length)) {
        return nullptr;
    }
    return ram_.data() + address;
}

void GuestMemory::notifyRamWrite(std::uint32_t address, std::size_t length) noexcept {
    if (blockCache_ != nullptr && length > 0U) {
        blockCache_->invalidateRange(address, static_cast<std::uint32_t>(length));
    }
}

}  // namespace cairn
