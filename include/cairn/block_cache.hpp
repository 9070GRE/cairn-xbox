#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

namespace cairn {

// Bit flags stored in DecodedInsn::flags.
namespace insn_flags {
inline constexpr std::uint8_t Opsize16 = 0x01;    // 0x66 prefix seen (16-bit operand size)
inline constexpr std::uint8_t Rep = 0x02;         // 0xF2 / 0xF3 prefix seen
inline constexpr std::uint8_t TwoByte = 0x04;     // 0x0F escape (opcode2 is valid)
inline constexpr std::uint8_t HasModRm = 0x08;    // instruction carries a ModR/M byte
inline constexpr std::uint8_t RegOperand = 0x10;  // ModR/M mod == 3 (register operand)
inline constexpr std::uint8_t Terminator = 0x20;  // ends a basic block (branch/call/ret/hlt/int3/loop/string op)
inline constexpr std::uint8_t Repne = 0x40;       // 0xF2 prefix seen (REPNE/REPNZ for CMPS/SCAS; REP also set)
inline constexpr std::uint8_t FsPrefix = 0x80;    // 0x64 FS: segment-override prefix seen (phase 12 TEB/TLS access)
}  // namespace insn_flags

// Phase-9 pre-decoded x86 instruction. Produced once by the interpreter's
// decoder when a basic block is first seen and then reused on every cached
// step so the hot loop never re-fetches/re-parses the instruction bytes.
// Kept at 16 bytes so a whole block fits in a cache-friendly slot.
struct DecodedInsn {
    std::uint32_t imm = 0;    // immediate operand (raw zero-extended bits; branch displacements sign-extended)
    std::int32_t disp = 0;    // effective-address displacement (absolute address for mod=0 r/m=5)
    std::uint8_t opcode = 0;
    std::uint8_t opcode2 = 0;  // second opcode byte for 0x0F two-byte instructions
    std::uint8_t length = 0;   // total instruction length in bytes
    std::uint8_t flags = 0;    // insn_flags::*
    std::uint8_t modrm = 0;
    std::uint8_t sib = 0;
    std::uint16_t reserved = 0;
};
static_assert(sizeof(DecodedInsn) == 16, "DecodedInsn must stay compact for low-end phones");

// Statistics snapshot of the block cache.
struct BasicBlockStats {
    std::uint64_t hits = 0;
    std::uint64_t misses = 0;
    std::uint64_t invalidations = 0;
    std::uint64_t replacements = 0;
    std::uint32_t cachedBlocks = 0;
};

// Phase-9 x86 basic-block decode cache shared by the interpreter (reader /
// filler) and GuestMemory (self-modifying-code invalidation).
//
// Design for low-end phones (6 GB RAM class):
//  * Fixed slot table, direct-mapped by a multiplicative hash of EIP. A slot
//    holds one basic block of up to kMaxBlockInstructions pre-decoded
//    instructions (24 x 16 B + 16 B header = 400 B).
//  * Total footprint: 4096 slots x 400 B = 1,638,400 B plus a 128 KiB
//    per-page "may contain cached code" byte map = ~1.69 MiB (< 2 MiB).
//  * On a guest RAM write, GuestMemory calls invalidateRange(): the page map
//    is checked first (one byte lookup for stack/data writes), and only when
//    the touched page may hold cached code are the overlapping blocks
//    invalidated. Blocks that overlap a written byte are dropped immediately
//    so self-modifying code always executes its new bytes.
//  * reset()/invalidateAll() drop every block and bump the epoch, so any
//    interpreter continuation cursor into an old slot becomes invalid.
class BasicBlockCache final {
public:
    static constexpr std::uint32_t kSlotCount = 4096;
    static constexpr std::uint8_t kMaxBlockInstructions = 24;
    static constexpr std::uint32_t kPageShift = 9;
    static constexpr std::uint32_t kPageSize = 1U << kPageShift;
    static constexpr std::uint32_t kMaxRamBytes = 64U * 1024U * 1024U;
    static constexpr std::uint32_t kPageCount = kMaxRamBytes >> kPageShift;

    struct BlockHeader {
        std::uint32_t startEip = 0;
        std::uint32_t endEip = 0;   // exclusive end of the last instruction
        std::uint32_t epoch = 0;    // bumped whenever the slot is filled or invalidated
        std::uint16_t count = 0;    // number of decoded instructions (1..kMaxBlockInstructions)
        std::uint8_t valid = 0;
        std::uint8_t pad = 0;
    };

    struct Slot {
        BlockHeader header;
        DecodedInsn insns[kMaxBlockInstructions];
    };

    BasicBlockCache();

    // Direct-mapped multiplicative hash of the block start address.
    [[nodiscard]] static std::uint32_t slotIndexFor(std::uint32_t eip) noexcept;

    [[nodiscard]] Slot& slot(std::uint32_t index) noexcept { return slots_[index]; }
    [[nodiscard]] const Slot& slot(std::uint32_t index) const noexcept { return slots_[index]; }

    // Publishes a freshly decoded block in a slot (replacing any previous
    // occupant) and marks the pages it spans as possibly holding code.
    void commitBlock(std::uint32_t slotIndex,
                     std::uint32_t startEip,
                     std::uint32_t endEip,
                     std::uint16_t count) noexcept;

    // Invalidates every cached block that overlaps [address, address + length).
    // Called from GuestMemory::write() for every guest RAM write (SMC safety).
    void invalidateRange(std::uint32_t address, std::uint32_t length) noexcept;

    // Drops every cached block (counts each as an invalidation).
    void invalidateAll() noexcept;

    // Full reset: invalidates all blocks, clears the page map and every
    // statistic (used when a session starts/restarts).
    void reset() noexcept;

    void setEnabled(bool enabled) noexcept { enabled_ = enabled; }
    [[nodiscard]] bool enabled() const noexcept { return enabled_; }

    void recordHit() noexcept { ++hits_; }
    void recordMiss() noexcept { ++misses_; }

    [[nodiscard]] std::uint64_t hits() const noexcept { return hits_; }
    [[nodiscard]] std::uint64_t misses() const noexcept { return misses_; }
    [[nodiscard]] std::uint64_t invalidations() const noexcept { return invalidations_; }
    [[nodiscard]] std::uint64_t replacements() const noexcept { return replacements_; }
    [[nodiscard]] std::uint32_t cachedBlocks() const noexcept { return cachedBlocks_; }
    [[nodiscard]] BasicBlockStats stats() const noexcept;

    // cached instructions / (cached instructions + decoded instructions), 0..1.
    [[nodiscard]] double hitRate() const noexcept {
        const std::uint64_t total = hits_ + misses_;
        return total == 0 ? 0.0 : static_cast<double>(hits_) / static_cast<double>(total);
    }

    // Approximate heap footprint in bytes (slot table + page map).
    [[nodiscard]] static constexpr std::size_t memoryFootprintBytes() noexcept {
        return sizeof(Slot) * kSlotCount + static_cast<std::size_t>(kPageCount) * sizeof(std::uint8_t);
    }

private:
    std::unique_ptr<Slot[]> slots_;
    std::unique_ptr<std::uint8_t[]> pageCode_;  // 1 = page may contain a cached block
    std::uint64_t hits_ = 0;
    std::uint64_t misses_ = 0;
    std::uint64_t invalidations_ = 0;
    std::uint64_t replacements_ = 0;
    std::uint32_t cachedBlocks_ = 0;
    std::uint32_t epochCounter_ = 0;
    bool enabled_ = true;
};

}  // namespace cairn
