#pragma once

#include <cstdint>
#include <string>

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
class X86Interpreter final {
public:
    X86Interpreter(GuestMemory& memory, CpuState& state, CpuLimits limits = {}) noexcept;

    // Executes one instruction. Returns ExitReason::None when the instruction
    // completed normally. On error fills error with a readable description.
    [[nodiscard]] ExitReason step(std::string& error);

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

    bool fetch8(std::uint8_t& out);
    bool fetch16(std::uint16_t& out);
    bool fetch32(std::uint32_t& out);
    bool decodeModRm(ModRm& out);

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

    void executeAluOpcode(std::uint8_t opcode, bool opsize16);
    ExitReason executeTwoByteOpcode(bool opsize16);
    void executeGroup3(std::uint8_t opcode, bool opsize16);
    void executeShiftGroup(std::uint8_t opcode, bool opsize16);
    void executeStringOp(std::uint8_t opcode, bool opsize16, bool rep);

    GuestMemory& memory_;
    CpuState& state_;
    CpuLimits limits_;

    bool failed_ = false;
    ExitReason failReason_ = ExitReason::None;
    std::string error_;
};

}  // namespace cairn
