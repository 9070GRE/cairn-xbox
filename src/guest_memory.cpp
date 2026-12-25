#include "cairn/guest_memory.hpp"

#include <algorithm>
#include <stdexcept>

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

bool GuestMemory::read(std::uint32_t address, std::span<std::byte> destination) const noexcept {
    if (nv2a_ != nullptr && Nv2a2D::isMmioRange(address, destination.size())) {
        return nv2a_->mmioRead(address, destination);
    }
    if (!contains(address, destination.size())) {
        return false;
    }
    std::copy_n(ram_.begin() + address, destination.size(), destination.begin());
    return true;
}

bool GuestMemory::write(std::uint32_t address, std::span<const std::byte> source) noexcept {
    if (nv2a_ != nullptr && Nv2a2D::isMmioRange(address, source.size())) {
        return nv2a_->mmioWrite(address, source);
    }
    if (!contains(address, source.size())) {
        return false;
    }
    std::copy(source.begin(), source.end(), ram_.begin() + address);
    return true;
}

}  // namespace cairn
