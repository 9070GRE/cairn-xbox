#include "cairn/block_cache.hpp"

#include <algorithm>

namespace cairn {

BasicBlockCache::BasicBlockCache()
    : slots_(std::make_unique<Slot[]>(kSlotCount)),
      pageCode_(std::make_unique<std::uint8_t[]>(kPageCount)) {
    std::fill_n(pageCode_.get(), static_cast<std::size_t>(kPageCount), std::uint8_t{0});
}

std::uint32_t BasicBlockCache::slotIndexFor(std::uint32_t eip) noexcept {
    // Multiplicative hash over the block start address; shifting by 1 keeps
    // adjacent instruction addresses (common loop bodies) spread across slots.
    constexpr std::uint32_t kHashShift = 32U - 12U;  // log2(kSlotCount) == 12
    return ((eip >> 1U) * 2654435761U) >> kHashShift;
}

void BasicBlockCache::commitBlock(std::uint32_t slotIndex,
                                  std::uint32_t startEip,
                                  std::uint32_t endEip,
                                  std::uint16_t count) noexcept {
    Slot& s = slots_[slotIndex];
    if (s.header.valid) {
        if (s.header.startEip != startEip) {
            ++replacements_;  // collision evicted a different block
        }
    } else {
        ++cachedBlocks_;
    }
    s.header.startEip = startEip;
    s.header.endEip = endEip;
    s.header.count = count;
    s.header.valid = 1;
    s.header.epoch = ++epochCounter_;

    // Mark every page the block spans as possibly containing cached code so
    // GuestMemory writes into those pages take the slow invalidation scan.
    const std::uint32_t firstPage = startEip >> kPageShift;
    const std::uint32_t lastPage = (endEip - 1U) >> kPageShift;
    for (std::uint32_t page = firstPage; page <= lastPage && page < kPageCount; ++page) {
        pageCode_[page] = 1;
    }
}

void BasicBlockCache::invalidateRange(std::uint32_t address, std::uint32_t length) noexcept {
    if (cachedBlocks_ == 0 || length == 0 || address >= kMaxRamBytes) {
        return;
    }
    const std::uint64_t end64 = static_cast<std::uint64_t>(address) + static_cast<std::uint64_t>(length);
    const std::uint32_t end = static_cast<std::uint32_t>(
        std::min<std::uint64_t>(end64, static_cast<std::uint64_t>(kMaxRamBytes)));
    const std::uint32_t firstPage = address >> kPageShift;
    const std::uint32_t lastPage = (end - 1U) >> kPageShift;

    // Fast path for ordinary stack/data writes: no cached block was ever
    // placed on these pages, so nothing can be stale.
    bool touchesCodePage = false;
    for (std::uint32_t page = firstPage; page <= lastPage && page < kPageCount; ++page) {
        if (pageCode_[page] != 0) {
            touchesCodePage = true;
            break;
        }
    }
    if (!touchesCodePage) {
        return;
    }

    // Slow path (self-modifying code / code-page stores): drop every block
    // whose byte range overlaps the write.
    for (std::uint32_t i = 0; i < kSlotCount; ++i) {
        Slot& s = slots_[i];
        if (!s.header.valid) {
            continue;
        }
        if (s.header.startEip < end && address < s.header.endEip) {
            s.header.valid = 0;
            s.header.epoch = ++epochCounter_;
            --cachedBlocks_;
            ++invalidations_;
        }
    }
}

void BasicBlockCache::invalidateAll() noexcept {
    for (std::uint32_t i = 0; i < kSlotCount; ++i) {
        Slot& s = slots_[i];
        if (!s.header.valid) {
            continue;
        }
        s.header.valid = 0;
        s.header.epoch = ++epochCounter_;
        --cachedBlocks_;
        ++invalidations_;
    }
}

void BasicBlockCache::reset() noexcept {
    invalidateAll();
    hits_ = 0;
    misses_ = 0;
    invalidations_ = 0;
    replacements_ = 0;
    cachedBlocks_ = 0;
    ++epochCounter_;
    std::fill_n(pageCode_.get(), static_cast<std::size_t>(kPageCount), std::uint8_t{0});
}

BasicBlockStats BasicBlockCache::stats() const noexcept {
    BasicBlockStats out;
    out.hits = hits_;
    out.misses = misses_;
    out.invalidations = invalidations_;
    out.replacements = replacements_;
    out.cachedBlocks = cachedBlocks_;
    return out;
}

}  // namespace cairn
