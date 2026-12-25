#pragma once

#include <cstdint>
#include <string>

#include "cairn/block_cache.hpp"
#include "cairn/guest_memory.hpp"

namespace cairn {

// Reason why guest execution stopped. Every abnormal reason is reported as
// data instead of throwing or crashing, so the Android app and CLI can show a
// readable console even for malformed or unsupported guest code.
enum class ExitReason {
    None = 0,
    Halted,
    ReturnedFromEntry,
    StepLimit,
    UnimplementedOpcode,
    InvalidInstruction,
    MemoryFault,
    StackOverflow,
    UnimplementedKernelCall,
    Breakpoint,
    LoadError,
    Stopped,  // live RuntimeSession stopped by the host (stop())
};

[[nodiscard]] const char* exitReasonToString(ExitReason reason) noexcept;

// Bit positions used inside CpuState::eflags (x86 EFLAGS layout).
namespace cpu_flags {
inline constexpr std::uint32_t CF = 0x0001U;
inline constexpr std::uint32_t PF = 0x0004U;
inline constexpr std::uint32_t AF = 0x0010U;
inline constexpr std::uint32_t ZF = 0x0040U;
inline constexpr std::uint32_t SF = 0x0080U;
inline constexpr std::uint32_t DF = 0x0400U;
inline constexpr std::uint32_t OF = 0x0800U;
}  // namespace cpu_flags

// Minimal x87 FPU state (phase 11): eight double-precision stack registers
// addressed relative to TOP, the control/status/tag words and the 3-bit TOP
// pointer. This is a small correctness-first subset for homebrew/CRT startup,
// not a full 80-bit extended-precision x87 implementation.
struct X87State {
    static constexpr int kStackSize = 8;
    double regs[kStackSize] = {};        // physical register file, ST(i) = regs[(top + i) & 7]
    std::uint16_t controlWord = 0x037FU; // default x87 control word after FNINIT
    std::uint16_t statusWord = 0;        // condition bits (C0-C3) + TOP (bits 11-13)
    std::uint16_t tagWord = 0xFFFFU;     // 2 bits per physical register, 3 = empty
    std::uint8_t top = 0;                // stack top index (0..7)
};

// Phase 12: minimal SSE register file. Eight 128-bit XMM registers (stored as
// 16 little-endian bytes each) plus MXCSR, reset to the architectural 0x1F80
// default. Only the compatibility subset in x86.cpp touches this state, but
// it is saved/restored by CRNS v3 save states like the GPRs and x87 file.
struct XmmState {
    static constexpr int kRegCount = 8;
    static constexpr int kRegBytes = 16;
    static constexpr std::uint32_t kDefaultMxcsr = 0x1F80U;
    std::uint8_t regs[kRegCount][kRegBytes] = {};
    std::uint32_t mxcsr = kDefaultMxcsr;
};

// 32-bit x86 general registers and flags. Register indices follow the x86
// encoding order (0=EAX, 1=ECX, 2=EDX, 3=EBX, 4=ESP, 5=EBP, 6=ESI, 7=EDI).
struct CpuState { 
    std::uint32_t eax = 0;
    std::uint32_t ecx = 0;
    std::uint32_t edx = 0;
    std::uint32_t ebx = 0;
    std::uint32_t esp = 0;
    std::uint32_t ebp = 0;
    std::uint32_t esi = 0;
    std::uint32_t edi = 0;
    std::uint32_t eip = 0;
    std::uint32_t eflags = 0;
    X87State x87;
    // Phase 12: XMM0..XMM7 + MXCSR.
    XmmState xmm;
    // Phase 12: x86 segment selectors and the FS.base linear address. FS:[...]
    // addressing adds fsBase (the guest TEB page) to the ModR/M offset.
    // The literal matches cairn::kTebBase in loader.hpp (static_assert in
    // x86.cpp keeps the two in sync).
    std::uint16_t cs = 0x001BU;
    std::uint16_t ds = 0x0023U;
    std::uint16_t es = 0x0023U;
    std::uint16_t fs = 0x0038U;
    std::uint16_t gs = 0x0023U;
    std::uint16_t ss = 0x0023U;
    std::uint32_t fsBase = 0x03E20000U;
    // Phase 12: synthetic, deterministic time-stamp counter returned by RDTSC
    // (EDX:EAX) and advanced by a fixed stride per call so cache ON/OFF runs
    // stay bit-identical and save states replay exactly.
    std::uint64_t tsc = 0x0000000010000000ULL;
    // Phase 13: per-thread guest stack bounds (low=limit, high=base). Zero means
    // "use the interpreter's CpuLimits" (main-thread behavior before threads).
    std::uint32_t stackLow = 0;
    std::uint32_t stackHigh = 0;

    [[nodiscard]] std::uint32_t reg(std::uint32_t index) const noexcept;
    [[nodiscard]] std::uint32_t& reg(std::uint32_t index) noexcept;
    [[nodiscard]] std::uint8_t reg8(std::uint32_t index) const noexcept;
    void setReg8(std::uint32_t index, std::uint8_t value) noexcept;
    [[nodiscard]] std::uint16_t reg16(std::uint32_t index) const noexcept;
    void setReg16(std::uint32_t index, std::uint16_t value) noexcept;
    void setFlag(std::uint32_t mask, bool value) noexcept;
    [[nodiscard]] bool flag(std::uint32_t mask) const noexcept;
};

struct CpuLimits {
    std::uint32_t stackLow = 0;
    std::uint32_t stackHigh = 0;
    bool hasStackBounds = false;
};

// Minimal correctness-first 32-bit x86 interpreter. Each call to step()
// executes exactly one instruction and leaves CpuState::eip at the next
// instruction (or at the faulting instruction on error).
//
// Phase 9: when a BasicBlockCache is attached (and enabled), step() serves
// pre-decoded instructions from cached basic blocks instead of re-fetching
// and re-decoding bytes on every step. There is a single decoder and a single
// executor, so cache ON and cache OFF produce bit-identical guest state.
// Blocks end at control-flow instructions and never cross the kernel
// trampoline region; guest RAM writes invalidate overlapping blocks through
// GuestMemory (self-modifying-code safety).
class X86Interpreter final {
public:
    X86Interpreter(GuestMemory& memory, CpuState& state, CpuLimits limits = {}) noexcept;

    // Executes one instruction. Returns ExitReason::None when the instruction
    // completed normally. On error fills error with a readable description.
    [[nodiscard]] ExitReason step(std::string& error);

    // Phase-9 block cache attachment (not owned) and on/off toggle used by the
    // benchmark comparison and the quick-menu x86 block cache switch.
    void attachBlockCache(BasicBlockCache* cache) noexcept;
    void setBlockCacheEnabled(bool enabled) noexcept;
    [[nodiscard]] bool blockCacheEnabled() const noexcept { return blockCacheEnabled_; }
    [[nodiscard]] BasicBlockCache* blockCache() const noexcept { return blockCache_; }

private:
    struct ModRm {
        bool isMemory = false;
        std::uint8_t reg = 0;
        std::uint8_t rm = 0;
        std::uint32_t address = 0;
    };

    enum class AluOp {
        Add = 0,
        Or = 1,
        Adc = 2,
        Sbb = 3,
        And = 4,
        Sub = 5,
        Xor = 6,
        Cmp = 7,
    };

    void fail(ExitReason reason, const std::string& message);

    // Instruction fetch helpers used by the decoder. They work on a local
    // cursor so a decode failure leaves CpuState::eip untouched.
    bool fetchByteAt(std::uint32_t& pos, std::uint8_t& out);
    bool fetchImmAt(std::uint32_t& pos, int width, std::uint32_t& out);
    bool decodeModRmFields(std::uint32_t& pos, DecodedInsn& out);

    // Phase-9 decoder: decodes the instruction at startEip into a DecodedInsn
    // (pre-computing ModR/M, SIB, displacement and immediate fields). On an
    // error it fills failed_/failReason_/error_ exactly like the historical
    // inline decoder and returns false.
    bool decodeInstruction(std::uint32_t startEip, DecodedInsn& out);

    // Phase-9 executor: runs a pre-decoded instruction with the same
    // semantics and error reporting as the historical decode-and-execute step().
    ExitReason executeDecoded(const DecodedInsn& insn, std::uint32_t startEip, std::string& error);

    // Uncached path (decode + execute one instruction at CpuState::eip).
    ExitReason stepUncached(std::string& error);

    // Builds the ModRm operand (reg/rm fields + effective address from the
    // current register values) out of a pre-decoded instruction.
    [[nodiscard]] ModRm makeModRm(const DecodedInsn& insn) const noexcept;

    ExitReason executeAndUpdateCursor(const DecodedInsn& insn, std::uint32_t startEip, std::string& error);

    bool read8(std::uint32_t address, std::uint8_t& out);
    bool read16(std::uint32_t address, std::uint16_t& out);
    bool read32(std::uint32_t address, std::uint32_t& out);
    bool write8(std::uint32_t address, std::uint8_t value);
    bool write16(std::uint32_t address, std::uint16_t value);
    bool write32(std::uint32_t address, std::uint32_t value);

    bool readMemoryValue(std::uint32_t address, int width, std::uint32_t& out);
    bool writeMemoryValue(std::uint32_t address, int width, std::uint32_t value);

    bool readRm(const ModRm& m, int width, std::uint32_t& out);
    bool writeRm(const ModRm& m, int width, std::uint32_t value);
    [[nodiscard]] std::uint32_t readRegField(const ModRm& m, int width) const;
    void writeRegField(const ModRm& m, int width, std::uint32_t value);

    bool pushValue(int width, std::uint32_t value);
    bool popValue(int width, std::uint32_t& out);
    bool checkStack(std::uint32_t address, std::uint32_t length, const char* what);

    std::uint32_t applyAlu(AluOp op, std::uint32_t a, std::uint32_t b, int width);
    void setArithmeticFlags(std::uint32_t result, bool cf, bool of, bool af, int width);
    void setLogicalFlags(std::uint32_t result, int width);
    std::uint32_t shiftValue(std::uint8_t subop, std::uint32_t value, std::uint32_t count, int width);
    [[nodiscard]] bool evalCondition(std::uint8_t condition) const;

    void executeStringOp(std::uint8_t opcode, bool opsize16, bool rep, bool repne);

    // Phase-11 minimal x87 FPU executor for opcodes 0xD8..0xDF (single and
    // double memory forms, register stack forms, FNINIT, FSTSW AX,
    // FILD/FISTP, FCOM/FCOMP). Fills failed_/error_ and returns false on an
    // unsupported form, stack overflow/underflow or memory fault.
    bool executeX87(const DecodedInsn& insn, const ModRm& m, std::uint32_t startEip);

    // Phase-12 minimal SSE executor for the legacy 0x0F opcodes used by
    // nxdk/LLVM CRT startup: MOVUPS/MOVAPS/MOVSS loads and stores, XORPS,
    // ADDSS/SUBSS/MULSS/DIVSS (plus the packed PS forms), LDMXCSR/STMXCSR
    // and LFENCE/MFENCE/SFENCE no-ops. Calls fail() on memory faults and
    // unsupported 66/F2 encodings.
    bool executeSse(const DecodedInsn& insn, const ModRm& m, std::uint32_t startEip);

    GuestMemory& memory_;
    CpuState& state_;
    CpuLimits limits_;

    bool failed_ = false;
    ExitReason failReason_ = ExitReason::None;
    std::string error_;

    // Phase-9 basic-block cache state. cursorSlot_ is the slot whose block is
    // being executed instruction by instruction (kNoSlot when the next step
    // must look up a block at the current EIP).
    BasicBlockCache* blockCache_ = nullptr;
    bool blockCacheEnabled_ = true;
    static constexpr std::uint32_t kNoSlot = 0xFFFFFFFFU;
    std::uint32_t cursorSlot_ = kNoSlot;
    std::uint32_t cursorEpoch_ = 0;
    std::uint32_t cursorNextEip_ = 0;
    std::uint8_t cursorIndex_ = 0;
};

}  // namespace cairn
