#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace cairn {

class Nv2a2D;
class BasicBlockCache;
class McpxApu;

// Bounds-checked 64 MiB guest RAM. When an Nv2a2D device is attached, accesses
// inside the NV2A MMIO aperture (0xFD000000..0xFDFFFFFF) are routed to the
// device instead of RAM. Phase 13: the Xbox "Shadow RAM" alias at
// 0xF0000000..0xF3FFFFFF (NV2A AGP/linear GPU view of main memory, used by
// pbkit's pb_agp_access()) mirrors guest RAM 0x00000000..0x03FFFFFF.
// Every other address outside the RAM array is reported as a memory fault.
class GuestMemory final {
public:
    static constexpr std::size_t kDefaultRamSize = 64U * 1024U * 1024U;
    // Retail Xbox memory map: Shadow RAM (linear/AGP alias of main memory).
    static constexpr std::uint32_t kShadowRamBase = 0xF0000000U;
    static constexpr std::uint32_t kShadowRamSize = 64U * 1024U * 1024U;
    // Kernel-mode linear RAM alias (Xbox maps physical RAM at 0x80000000 too;
    // pbkit writes its pushbuffer jump trigger through 0x80000000).
    static constexpr std::uint32_t kKernelRamBase = 0x80000000U;
    static constexpr std::uint32_t kKernelRamSize = 64U * 1024U * 1024U;

    explicit GuestMemory(std::size_t size = kDefaultRamSize);

    [[nodiscard]] std::size_t size() const noexcept;
    [[nodiscard]] bool read(std::uint32_t address, std::span<std::byte> destination) const noexcept;
    [[nodiscard]] bool write(std::uint32_t address, std::span<const std::byte> source) noexcept;

    // --- Phase-15 bulk-access fast paths ------------------------------------
    // Direct host pointers into plain main RAM (addresses below size()); never
    // valid for the NV2A MMIO aperture or (because those are above 64 MiB and
    // therefore outside ram_) for the Shadow RAM / kernel-RAM alias windows.
    // Returns nullptr when the whole [address, address + length) range is not
    // plain main RAM. Used by the software rasteriser's per-pixel guest
    // surface writes and the framebuffer scan-out copy, which used to call
    // read()/write() (bounds + alias + MMIO checks, per-call block-cache
    // invalidation) once per pixel.
    [[nodiscard]] std::byte* ramWritePointer(std::uint32_t address, std::size_t length) noexcept;
    [[nodiscard]] const std::byte* ramReadPointer(std::uint32_t address, std::size_t length) const noexcept;
    // Tells the attached x86 block cache that [address, address + length) of
    // main RAM was modified through a ramWritePointer() fast path.
    void notifyRamWrite(std::uint32_t address, std::size_t length) noexcept;

    // NV2A MMIO hook (not owned; must outlive this GuestMemory or be detached).
    void attachNv2a(Nv2a2D* device) noexcept { nv2a_ = device; }
    [[nodiscard]] Nv2a2D* nv2a() const noexcept { return nv2a_; }

    // Phase 21 MCPX APU / AC'97 (ACI) MMIO hook (not owned; must outlive this
    // GuestMemory or be detached). Handles the APU window
    // 0xFE800000..0xFE87FFFF and the ACI window 0xFEC00000..0xFEC00FFF.
    void attachApu(McpxApu* device) noexcept { apu_ = device; }
    [[nodiscard]] McpxApu* apu() const noexcept { return apu_; }

    // Phase-17 GPU offload readback watch: while armed, read() sets *flag when
    // the guest (x86 / HLE) reads any byte of [start, end) of main RAM. The
    // Android GPU drawlist path uses it to detect guest framebuffer readback
    // and fall back to the CPU rasteriser. Inactive (nullptr) by default, so
    // there is no cost on the normal path.
    void watchReads(std::uint32_t start, std::uint32_t end, std::atomic<bool>* flag) noexcept {
        if (flag == nullptr || end <= start) {
            readWatchFlag_ = nullptr;
            return;
        }
        readWatchStart_ = start;
        readWatchEnd_ = end;
        readWatchFlag_ = flag;
    }
    void clearReadWatch() noexcept {
        readWatchFlag_ = nullptr;
        readWatchStart_ = 0;
        readWatchEnd_ = 0;
    }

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
    void notifyReadWatch(std::uint32_t offset, std::size_t length) const noexcept;

    std::vector<std::byte> ram_;
    Nv2a2D* nv2a_ = nullptr;
    McpxApu* apu_ = nullptr;
    BasicBlockCache* blockCache_ = nullptr;
    std::atomic<bool>* readWatchFlag_ = nullptr;
    std::uint32_t readWatchStart_ = 0;
    std::uint32_t readWatchEnd_ = 0;
};

}  // namespace cairn
