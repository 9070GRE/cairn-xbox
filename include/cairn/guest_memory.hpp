#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace cairn {

class Nv2a2D;
class BasicBlockCache;

// Bounds-checked 64 MiB guest RAM. When an Nv2a2D device is attached, accesses
// inside the NV2A MMIO aperture (0xFD000000..0xFDFFFFFF) are routed to the
// device instead of RAM; every other address outside the RAM array (including
// the rest of the 0xFD000000..0xFFFFFFFF range and 0x04000000..0xFCFFFFFF)
// still fails the RAM bounds check and is reported as a memory fault by the
// CPU.
class GuestMemory final {
public:
    static constexpr std::size_t kDefaultRamSize = 64U * 1024U * 1024U;

    explicit GuestMemory(std::size_t size = kDefaultRamSize);

    [[nodiscard]] std::size_t size() const noexcept;
    [[nodiscard]] bool read(std::uint32_t address, std::span<std::byte> destination) const noexcept;
    [[nodiscard]] bool write(std::uint32_t address, std::span<const std::byte> source) noexcept;

    // NV2A MMIO hook (not owned; must outlive this GuestMemory or be detached).
    void attachNv2a(Nv2a2D* device) noexcept { nv2a_ = device; }
    [[nodiscard]] Nv2a2D* nv2a() const noexcept { return nv2a_; }

    // Phase-9 x86 block cache hook (not owned; must outlive this GuestMemory
    // or be detached). Every RAM write notifies the cache so cached blocks
    // overlapping the written bytes are invalidated immediately (SMC safety).
    void attachBlockCache(BasicBlockCache* cache) noexcept { blockCache_ = cache; }
    [[nodiscard]] BasicBlockCache* blockCache() const noexcept { return blockCache_; }

    // Drops every cached code block (called when guest code memory is freed
    // via MmFree*/NtFreeVirtualMemory and on session reset).
    void invalidateCodeCacheAll() noexcept;

private:
    [[nodiscard]] bool contains(std::uint32_t address, std::size_t length) const noexcept;

    std::vector<std::byte> ram_;
    Nv2a2D* nv2a_ = nullptr;
    BasicBlockCache* blockCache_ = nullptr;
};

}  // namespace cairn
