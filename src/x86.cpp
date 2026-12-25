#include "cairn/x86.hpp"

#include <algorithm>

#include "cairn/loader.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <utility>

namespace cairn {

namespace {

constexpr int kWidthByte = 1;
constexpr int kWidthWord = 2;
constexpr int kWidthDword = 4;

// A single REP instruction must not be able to monopolise the interpreter.
// Larger counts fail safely with StepLimit instead of looping for minutes on a
// low-end phone; the limit is far above typical phase-2 synthetic programs.
constexpr std::uint32_t kMaxRepIterations = 1048576U;

// Phase 12: deterministic RDTSC stride and CPUID identity (Pentium III
// Coppermine style: FPU + TSC + CMOV + FXSR + SSE, no MMX/SSE2 because those
// instruction sets are not emulated yet).
constexpr std::uint64_t kTscStride = 0x1000ULL;
constexpr std::uint32_t kCpuidMaxBasicLeaf = 2U;
constexpr std::uint32_t kCpuidSignature = 0x00000686U;  // family 6, model 8 (Coppermine), stepping 6
constexpr std::uint32_t kCpuidFeatureEdx = 0x03008011U;  // FPU|TSC|CMOV|FXSR|SSE

static_assert(kTebBase == CpuState{}.fsBase, "CpuState::fsBase must match cairn::kTebBase");

std::string hex32(std::uint32_t value) {
    char buffer[16] = {};
    std::snprintf(buffer, sizeof(buffer), "%08X", static_cast<unsigned int>(value));
    return std::string(buffer);
}

std::string hex8(std::uint8_t value) {
    char buffer[8] = {};
    std::snprintf(buffer, sizeof(buffer), "%02X", static_cast<unsigned int>(value));
    return std::string(buffer);
}

constexpr std::uint32_t maskForWidth(int width) noexcept {
    return width == kWidthByte ? 0xFFU : (width == kWidthWord ? 0xFFFFU : 0xFFFFFFFFU);
}

constexpr std::uint32_t signBitForWidth(int width) noexcept {
    return width == kWidthByte ? 0x80U : (width == kWidthWord ? 0x8000U : 0x80000000U);
}

std::int32_t signExtendValue(std::uint32_t value, int width) noexcept {
    if (width == kWidthByte) {
        return static_cast<std::int32_t>(static_cast<std::int8_t>(value & 0xFFU));
    }
    if (width == kWidthWord) {
        return static_cast<std::int32_t>(static_cast<std::int16_t>(value & 0xFFFFU));
    }
    return static_cast<std::int32_t>(value);
}

}  // namespace

std::uint32_t CpuState::reg(std::uint32_t index) const noexcept {
    switch (index & 7U) {
        case 0: return eax;
        case 1: return ecx;
        case 2: return edx;
        case 3: return ebx;
        case 4: return esp;
        case 5: return ebp;
        case 6: return esi;
        default: return edi;
    }
}

std::uint32_t& CpuState::reg(std::uint32_t index) noexcept {
    switch (index & 7U) {
        case 0: return eax;
        case 1: return ecx;
        case 2: return edx;
        case 3: return ebx;
        case 4: return esp;
        case 5: return ebp;
        case 6: return esi;
        default: return edi;
    }
}

std::uint8_t CpuState::reg8(std::uint32_t index) const noexcept {
    index &= 7U;
    if (index < 4U) {
        return static_cast<std::uint8_t>(reg(index) & 0xFFU);
    }
    return static_cast<std::uint8_t>((reg(index - 4U) >> 8) & 0xFFU);
}

void CpuState::setReg8(std::uint32_t index, std::uint8_t value) noexcept {
    index &= 7U;
    if (index < 4U) {
        std::uint32_t& target = reg(index);
        target = (target & 0xFFFFFF00U) | static_cast<std::uint32_t>(value);
    } else {
        std::uint32_t& target = reg(index - 4U);
        target = (target & 0xFFFF00FFU) | (static_cast<std::uint32_t>(value) << 8);
    }
}

std::uint16_t CpuState::reg16(std::uint32_t index) const noexcept {
    return static_cast<std::uint16_t>(reg(index) & 0xFFFFU);
}

void CpuState::setReg16(std::uint32_t index, std::uint16_t value) noexcept {
    std::uint32_t& target = reg(index);
    target = (target & 0xFFFF0000U) | static_cast<std::uint32_t>(value);
}

void CpuState::setFlag(std::uint32_t mask, bool value) noexcept {
    if (value) {
        eflags |= mask;
    } else {
        eflags &= ~mask;
    }
}

bool CpuState::flag(std::uint32_t mask) const noexcept {
    return (eflags & mask) != 0;
}

const char* exitReasonToString(ExitReason reason) noexcept {
    switch (reason) {
        case ExitReason::None: return "none";
        case ExitReason::Halted: return "halted";
        case ExitReason::ReturnedFromEntry: return "returned_from_entry";
        case ExitReason::StepLimit: return "step_limit";
        case ExitReason::UnimplementedOpcode: return "unimplemented_opcode";
        case ExitReason::InvalidInstruction: return "invalid_instruction";
        case ExitReason::MemoryFault: return "memory_fault";
        case ExitReason::StackOverflow: return "stack_overflow";
        case ExitReason::UnimplementedKernelCall: return "unimplemented_kernel_call";
        case ExitReason::Breakpoint: return "breakpoint";
        case ExitReason::LoadError: return "load_error";
        case ExitReason::Stopped: return "stopped";
        default: return "error";
    }
}

X86Interpreter::X86Interpreter(GuestMemory& memory, CpuState& state, CpuLimits limits) noexcept
    : memory_(memory), state_(state), limits_(limits) {}

void X86Interpreter::fail(ExitReason reason, const std::string& message) {
    if (failed_) {
        return;
    }
    failed_ = true;
    failReason_ = reason;
    error_ = message;
}

void X86Interpreter::attachBlockCache(BasicBlockCache* cache) noexcept {
    blockCache_ = cache;
    cursorSlot_ = kNoSlot;
}

void X86Interpreter::setBlockCacheEnabled(bool enabled) noexcept {
    blockCacheEnabled_ = enabled;
    cursorSlot_ = kNoSlot;
    if (blockCache_ != nullptr) {
        blockCache_->setEnabled(enabled);
    }
}

bool X86Interpreter::fetchByteAt(std::uint32_t& pos, std::uint8_t& out) {
    std::byte byte{};
    if (!memory_.read(pos, std::span<std::byte>(&byte, 1))) {
        fail(ExitReason::MemoryFault, "instruction fetch out of bounds at 0x" + hex32(pos));
        return false;
    }
    out = std::to_integer<std::uint8_t>(byte);
    pos += 1U;
    return true;
}

bool X86Interpreter::fetchImmAt(std::uint32_t& pos, int width, std::uint32_t& out) {
    std::uint32_t value = 0;
    for (int i = 0; i < width; ++i) {
        std::uint8_t byte = 0;
        if (!fetchByteAt(pos, byte)) {
            return false;
        }
        value |= static_cast<std::uint32_t>(byte) << (8 * i);
    }
    out = value;
    return true;
}

// Decodes the ModR/M (and optional SIB / displacement) bytes into the compact
// DecodedInsn form. The effective address is NOT computed here (registers
// change at execution time): the static parts (sib byte and final
// displacement) are stored and makeModRm() combines them with the current
// register values.
bool X86Interpreter::decodeModRmFields(std::uint32_t& pos, DecodedInsn& out) {
    std::uint8_t modrm = 0;
    if (!fetchByteAt(pos, modrm)) {
        return false;
    }
    out.modrm = modrm;
    out.flags |= insn_flags::HasModRm;
    const std::uint8_t mod = static_cast<std::uint8_t>(modrm >> 6);
    const std::uint8_t rm = static_cast<std::uint8_t>(modrm & 7U);
    if (mod == 3U) {
        out.flags |= insn_flags::RegOperand;
        return true;
    }
    std::int32_t disp = 0;
    if (rm == 4U) {
        // SIB byte: scale, index, base.
        std::uint8_t sib = 0;
        if (!fetchByteAt(pos, sib)) {
            return false;
        }
        out.sib = sib;
        const std::uint8_t base = static_cast<std::uint8_t>(sib & 7U);
        if (base == 5U && mod == 0U) {
            std::uint32_t absolute = 0;
            if (!fetchImmAt(pos, 4, absolute)) {
                return false;
            }
            disp = static_cast<std::int32_t>(absolute);
        }
    } else if (rm == 5U && mod == 0U) {
        std::uint32_t absolute = 0;
        if (!fetchImmAt(pos, 4, absolute)) {
            return false;
        }
        disp = static_cast<std::int32_t>(absolute);
    }
    if (mod == 1U) {
        std::uint8_t disp8 = 0;
        if (!fetchByteAt(pos, disp8)) {
            return false;
        }
        disp = static_cast<std::int32_t>(static_cast<std::int8_t>(disp8));
    } else if (mod == 2U) {
        std::uint32_t disp32 = 0;
        if (!fetchImmAt(pos, 4, disp32)) {
            return false;
        }
        disp = static_cast<std::int32_t>(disp32);
    }
    out.disp = disp;
    return true;
}

// All guest loads and stores (including instruction fetch and kernel HLE
// accesses) go through GuestMemory::read/write. That bus routes the NV2A
// aperture 0xFD000000..0xFDFFFFFF to the attached Nv2a2D MMIO device before
// the 64 MiB RAM bounds check, so `mov eax, [0xFD600100]` or
// `mov [0xFD600800], eax` work without special-casing opcodes here, while
// every other out-of-RAM address still fails with MemoryFault.
bool X86Interpreter::read8(std::uint32_t address, std::uint8_t& out) {
    std::byte byte{};
    if (!memory_.read(address, std::span<std::byte>(&byte, 1))) {
        fail(ExitReason::MemoryFault, "memory read out of bounds at 0x" + hex32(address) + " (1 byte)");
        return false;
    }
    out = std::to_integer<std::uint8_t>(byte);
    return true;
}

bool X86Interpreter::read16(std::uint32_t address, std::uint16_t& out) {
    std::array<std::byte, 2> bytes{};
    if (!memory_.read(address, std::span<std::byte>(bytes.data(), bytes.size()))) {
        fail(ExitReason::MemoryFault, "memory read out of bounds at 0x" + hex32(address) + " (2 bytes)");
        return false;
    }
    out = static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(std::to_integer<std::uint8_t>(bytes[0])) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(std::to_integer<std::uint8_t>(bytes[1])) << 8));
    return true;
}

bool X86Interpreter::read32(std::uint32_t address, std::uint32_t& out) {
    std::array<std::byte, 4> bytes{};
    if (!memory_.read(address, std::span<std::byte>(bytes.data(), bytes.size()))) {
        fail(ExitReason::MemoryFault, "memory read out of bounds at 0x" + hex32(address) + " (4 bytes)");
        return false;
    }
    out = static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[0])) |
          (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[1])) << 8) |
          (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[2])) << 16) |
          (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[3])) << 24);
    return true;
}

bool X86Interpreter::write8(std::uint32_t address, std::uint8_t value) {
    std::array<std::byte, 1> bytes{static_cast<std::byte>(value)};
    if (!memory_.write(address, std::span<const std::byte>(bytes.data(), bytes.size()))) {
        fail(ExitReason::MemoryFault, "memory write out of bounds at 0x" + hex32(address) + " (1 byte)");
        return false;
    }
    return true;
}

bool X86Interpreter::write16(std::uint32_t address, std::uint16_t value) {
    std::array<std::byte, 2> bytes{};
    bytes[0] = static_cast<std::byte>(value & 0xFFU);
    bytes[1] = static_cast<std::byte>((value >> 8) & 0xFFU);
    if (!memory_.write(address, std::span<const std::byte>(bytes.data(), bytes.size()))) {
        fail(ExitReason::MemoryFault, "memory write out of bounds at 0x" + hex32(address) + " (2 bytes)");
        return false;
    }
    return true;
}

bool X86Interpreter::write32(std::uint32_t address, std::uint32_t value) {
    std::array<std::byte, 4> bytes{};
    bytes[0] = static_cast<std::byte>(value & 0xFFU);
    bytes[1] = static_cast<std::byte>((value >> 8) & 0xFFU);
    bytes[2] = static_cast<std::byte>((value >> 16) & 0xFFU);
    bytes[3] = static_cast<std::byte>((value >> 24) & 0xFFU);
    if (!memory_.write(address, std::span<const std::byte>(bytes.data(), bytes.size()))) {
        fail(ExitReason::MemoryFault, "memory write out of bounds at 0x" + hex32(address) + " (4 bytes)");
        return false;
    }
    return true;
}

bool X86Interpreter::readMemoryValue(std::uint32_t address, int width, std::uint32_t& out) {
    if (width == kWidthByte) {
        std::uint8_t value = 0;
        if (!read8(address, value)) {
            return false;
        }
        out = value;
        return true;
    }
    if (width == kWidthWord) {
        std::uint16_t value = 0;
        if (!read16(address, value)) {
            return false;
        }
        out = value;
        return true;
    }
    std::uint32_t value = 0;
    if (!read32(address, value)) {
        return false;
    }
    out = value;
    return true;
}

bool X86Interpreter::writeMemoryValue(std::uint32_t address, int width, std::uint32_t value) {
    if (width == kWidthByte) {
        return write8(address, static_cast<std::uint8_t>(value & 0xFFU));
    }
    if (width == kWidthWord) {
        return write16(address, static_cast<std::uint16_t>(value & 0xFFFFU));
    }
    return write32(address, value);
}

bool X86Interpreter::readRm(const ModRm& m, int width, std::uint32_t& out) {
    if (m.isMemory) {
        return readMemoryValue(m.address, width, out);
    }
    if (width == kWidthByte) {
        out = state_.reg8(m.rm);
    } else if (width == kWidthWord) {
        out = state_.reg16(m.rm);
    } else {
        out = state_.reg(m.rm);
    }
    return true;
}

bool X86Interpreter::writeRm(const ModRm& m, int width, std::uint32_t value) {
    if (m.isMemory) {
        return writeMemoryValue(m.address, width, value);
    }
    if (width == kWidthByte) {
        state_.setReg8(m.rm, static_cast<std::uint8_t>(value & 0xFFU));
    } else if (width == kWidthWord) {
        state_.setReg16(m.rm, static_cast<std::uint16_t>(value & 0xFFFFU));
    } else {
        state_.reg(m.rm) = value;
    }
    return true;
}

std::uint32_t X86Interpreter::readRegField(const ModRm& m, int width) const {
    if (width == kWidthByte) {
        return state_.reg8(m.reg);
    }
    if (width == kWidthWord) {
        return state_.reg16(m.reg);
    }
    return state_.reg(m.reg);
}

void X86Interpreter::writeRegField(const ModRm& m, int width, std::uint32_t value) {
    if (width == kWidthByte) {
        state_.setReg8(m.reg, static_cast<std::uint8_t>(value & 0xFFU));
    } else if (width == kWidthWord) {
        state_.setReg16(m.reg, static_cast<std::uint16_t>(value & 0xFFFFU));
    } else {
        state_.reg(m.reg) = value;
    }
}

bool X86Interpreter::checkStack(std::uint32_t address, std::uint32_t length, const char* what) {
    // Phase 13: a guest thread may carry its own stack bounds (created threads
    // run on HLE-heap stacks); otherwise the interpreter-wide CpuLimits apply.
    const bool perThread = state_.stackHigh > state_.stackLow;
    if (!perThread && !limits_.hasStackBounds) {
        return true;
    }
    const std::uint32_t low = perThread ? state_.stackLow : limits_.stackLow;
    const std::uint32_t high = perThread ? state_.stackHigh : limits_.stackHigh;
    const std::uint64_t end = static_cast<std::uint64_t>(address) + static_cast<std::uint64_t>(length);
    if (address < low) {
        fail(ExitReason::StackOverflow,
             std::string(what) + ": stack overflow (address 0x" + hex32(address) +
                 " below stack bottom 0x" + hex32(low) + ", ESP 0x" + hex32(state_.esp) + ")");
        return false;
    }
    if (end > static_cast<std::uint64_t>(high)) {
        fail(ExitReason::StackOverflow,
             std::string(what) + ": stack out of bounds (address 0x" + hex32(address) +
                 " above stack top 0x" + hex32(high) + ", ESP 0x" + hex32(state_.esp) + ")");
        return false;
    }
    return true;
}

bool X86Interpreter::pushValue(int width, std::uint32_t value) {
    const std::uint32_t bytes = static_cast<std::uint32_t>(width);
    if (state_.esp < bytes) {
        fail(ExitReason::StackOverflow, "push: stack overflow (ESP 0x" + hex32(state_.esp) + " wrapped)");
        return false;
    }
    const std::uint32_t newEsp = state_.esp - bytes;
    if (!checkStack(newEsp, bytes, "push")) {
        return false;
    }
    if (!writeMemoryValue(newEsp, width, value)) {
        return false;
    }
    state_.esp = newEsp;
    return true;
}

bool X86Interpreter::popValue(int width, std::uint32_t& out) {
    const std::uint32_t bytes = static_cast<std::uint32_t>(width);
    if (!checkStack(state_.esp, bytes, "pop")) {
        return false;
    }
    if (!readMemoryValue(state_.esp, width, out)) {
        return false;
    }
    state_.esp += bytes;
    return true;
}

void X86Interpreter::setArithmeticFlags(std::uint32_t result, bool cf, bool of, bool af, int width) {
    const std::uint32_t mask = maskForWidth(width);
    const std::uint32_t sign = signBitForWidth(width);
    result &= mask;
    state_.setFlag(cpu_flags::CF, cf);
    state_.setFlag(cpu_flags::OF, of);
    state_.setFlag(cpu_flags::AF, af);
    state_.setFlag(cpu_flags::ZF, result == 0);
    state_.setFlag(cpu_flags::SF, (result & sign) != 0);
    state_.setFlag(cpu_flags::PF, (std::popcount(result & 0xFFU) % 2U) == 0U);
}

void X86Interpreter::setLogicalFlags(std::uint32_t result, int width) {
    setArithmeticFlags(result, false, false, false, width);
}

std::uint32_t X86Interpreter::applyAlu(AluOp op, std::uint32_t a, std::uint32_t b, int width) {
    const std::uint32_t mask = maskForWidth(width);
    const std::uint32_t sign = signBitForWidth(width);
    a &= mask;
    b &= mask;
    switch (op) {
        case AluOp::Or: {
            const std::uint32_t result = (a | b) & mask;
            setLogicalFlags(result, width);
            return result;
        }
        case AluOp::And: {
            const std::uint32_t result = (a & b) & mask;
            setLogicalFlags(result, width);
            return result;
        }
        case AluOp::Xor: {
            const std::uint32_t result = (a ^ b) & mask;
            setLogicalFlags(result, width);
            return result;
        }
        case AluOp::Add:
        case AluOp::Adc: {
            const std::uint32_t carry = (op == AluOp::Adc && state_.flag(cpu_flags::CF)) ? 1U : 0U;
            const std::uint64_t full = static_cast<std::uint64_t>(a) + static_cast<std::uint64_t>(b) + carry;
            const std::uint32_t result = static_cast<std::uint32_t>(full) & mask;
            const bool cf = full > static_cast<std::uint64_t>(mask);
            const bool of = ((a ^ result) & (b ^ result) & sign) != 0;
            const bool af = ((a & 0xFU) + (b & 0xFU) + carry) > 0xFU;
            setArithmeticFlags(result, cf, of, af, width);
            return result;
        }
        case AluOp::Sub:
        case AluOp::Sbb:
        case AluOp::Cmp: {
            const std::uint32_t borrow = (op == AluOp::Sbb && state_.flag(cpu_flags::CF)) ? 1U : 0U;
            const std::uint64_t sub = static_cast<std::uint64_t>(b) + borrow;
            const bool cf = static_cast<std::uint64_t>(a) < sub;
            const std::uint32_t result =
                static_cast<std::uint32_t>(static_cast<std::uint64_t>(a) - sub) & mask;
            const bool of = (((a ^ b) & (a ^ result)) & sign) != 0;
            const bool af = (a & 0xFU) < ((b & 0xFU) + borrow);
            setArithmeticFlags(result, cf, of, af, width);
            return result;
        }
        default:
            return a & mask;
    }
}

std::uint32_t X86Interpreter::shiftValue(std::uint8_t subop,
                                         std::uint32_t value,
                                         std::uint32_t count,
                                         int width) {
    const std::uint32_t mask = maskForWidth(width);
    const std::uint32_t sign = signBitForWidth(width);
    const std::uint32_t bits = static_cast<std::uint32_t>(width) * 8U;
    value &= mask;
    count &= 0x1FU;
    if (count == 0) {
        return value;
    }
    bool cf = false;
    bool of = false;
    std::uint32_t result = value;
    if (subop <= 3U) {
        // Phase 12: rotates ROL/ROR/RCL/RCR. Only CF and OF are defined;
        // ZF/SF/PF are left untouched. The rotate distance wraps at the
        // operand width (count mod 8/16/32); a zero effective distance
        // leaves the flags unchanged.
        const std::uint32_t effective = count % bits;
        if (effective == 0U) {
            return value;
        }
        bool carry = state_.flag(cpu_flags::CF);
        for (std::uint32_t i = 0; i < effective; ++i) {
            if (subop == 0U) {  // ROL
                carry = (result & sign) != 0;
                result = ((result << 1) | (carry ? 1U : 0U)) & mask;
            } else if (subop == 1U) {  // ROR
                carry = (result & 1U) != 0;
                result = (result >> 1) | (carry ? sign : 0U);
            } else if (subop == 2U) {  // RCL
                const bool newCarry = (result & sign) != 0;
                result = ((result << 1) | (carry ? 1U : 0U)) & mask;
                carry = newCarry;
            } else {  // RCR
                const bool newCarry = (result & 1U) != 0;
                result = (result >> 1) | (carry ? sign : 0U);
                carry = newCarry;
            }
        }
        if (count == 1U) {
            if (subop == 0U || subop == 2U) {
                of = ((result & sign) != 0) != carry;  // MSB(result) XOR CF
            } else {
                of = (((result >> (bits - 2U)) & 3U) == 1U || ((result >> (bits - 2U)) & 3U) == 2U);
            }
        }
        state_.setFlag(cpu_flags::CF, carry);
        if (count == 1U) {
            state_.setFlag(cpu_flags::OF, of);
        }
        return result & mask;
    }
    if (subop == 4U) {  // SHL/SAL
        for (std::uint32_t i = 0; i < count; ++i) {
            cf = (result & sign) != 0;
            result = (result << 1) & mask;
        }
        of = ((result & sign) != 0) != cf;
    } else if (subop == 5U) {  // SHR
        for (std::uint32_t i = 0; i < count; ++i) {
            cf = (result & 1U) != 0;
            result >>= 1;
        }
        of = (value & sign) != 0;
    } else {  // SAR
        const bool negative = (value & sign) != 0;
        for (std::uint32_t i = 0; i < count; ++i) {
            cf = (result & 1U) != 0;
            result >>= 1;
            if (negative) {
                result |= sign;
            }
        }
        of = false;
    }
    state_.setFlag(cpu_flags::CF, cf);
    state_.setFlag(cpu_flags::OF, of);
    state_.setFlag(cpu_flags::ZF, result == 0);
    state_.setFlag(cpu_flags::SF, (result & sign) != 0);
    state_.setFlag(cpu_flags::PF, (std::popcount(result & 0xFFU) % 2U) == 0U);
    return result & mask;
}

bool X86Interpreter::evalCondition(std::uint8_t condition) const {
    const bool cf = state_.flag(cpu_flags::CF);
    const bool pf = state_.flag(cpu_flags::PF);
    const bool zf = state_.flag(cpu_flags::ZF);
    const bool sf = state_.flag(cpu_flags::SF);
    const bool of = state_.flag(cpu_flags::OF);
    switch (condition & 0x0FU) {
        case 0x0: return of;
        case 0x1: return !of;
        case 0x2: return cf;
        case 0x3: return !cf;
        case 0x4: return zf;
        case 0x5: return !zf;
        case 0x6: return cf || zf;
        case 0x7: return !cf && !zf;
        case 0x8: return sf;
        case 0x9: return !sf;
        case 0xA: return pf;
        case 0xB: return !pf;
        case 0xC: return sf != of;
        case 0xD: return sf == of;
        case 0xE: return zf || (sf != of);
        case 0xF: return !zf && (sf == of);
        default: return false;
    }
}

// Phase-9 decoder. Parses prefixes, opcode, ModR/M, SIB and immediates into a
// 16-byte DecodedInsn without touching CpuState::eip. Every failure path uses
// the exact same ExitReason and message as the historical inline decoder.
bool X86Interpreter::decodeInstruction(std::uint32_t startEip, DecodedInsn& out) {
    out = DecodedInsn{};
    std::uint32_t pos = startEip;
    bool opsize16 = false;
    bool rep = false;
    bool repne = false;
    bool fsPrefix = false;
    int prefixCount = 0;
    std::uint8_t opcode = 0;

    while (true) {
        if (!fetchByteAt(pos, opcode)) {
            return false;
        }
        if (opcode == 0x66U) {
            opsize16 = true;
        } else if (opcode == 0xF3U) {
            rep = true;
        } else if (opcode == 0xF2U) {
            rep = true;
            repne = true;
        } else if (opcode == 0x64U) {
            // Phase 12: FS: selects the guest TEB/TLS page (fsBase) for the
            // instruction's ModR/M or moffs memory operand.
            fsPrefix = true;
        } else if (opcode == 0xF0U || opcode == 0x26U || opcode == 0x2EU || opcode == 0x36U ||
                   opcode == 0x3EU || opcode == 0x65U) {
            // Lock and ES/CS/SS/DS/GS override prefixes are accepted and ignored.
        } else if (opcode == 0x67U) {
            fail(ExitReason::UnimplementedOpcode,
                 "address-size prefix 0x67 is not supported at 0x" + hex32(startEip));
            return false;
        } else {
            break;
        }
        ++prefixCount;
        if (prefixCount > 8) {
            fail(ExitReason::InvalidInstruction,
                 "instruction has too many prefixes at 0x" + hex32(startEip));
            return false;
        }
    }

    out.opcode = opcode;
    out.flags = static_cast<std::uint8_t>((opsize16 ? insn_flags::Opsize16 : 0U) |
                                          (rep ? insn_flags::Rep : 0U) |
                                          (repne ? insn_flags::Repne : 0U) |
                                          (fsPrefix ? insn_flags::FsPrefix : 0U));
    const int opWidth = opsize16 ? kWidthWord : kWidthDword;

    auto readImm = [&](int width) -> bool {
        std::uint32_t value = 0;
        if (!fetchImmAt(pos, width, value)) {
            return false;
        }
        out.imm = value;
        return true;
    };
    // Reads a signed relative/imm8 immediate and stores its sign-extended
    // 32-bit bit pattern in out.imm.
    auto readSigned = [&](int width) -> bool {
        std::uint32_t raw = 0;
        if (!fetchImmAt(pos, width, raw)) {
            return false;
        }
        if (width == 1) {
            out.imm = static_cast<std::uint32_t>(
                static_cast<std::int32_t>(static_cast<std::int8_t>(raw & 0xFFU)));
        } else if (width == 2) {
            out.imm = static_cast<std::uint32_t>(
                static_cast<std::int32_t>(static_cast<std::int16_t>(raw & 0xFFFFU)));
        } else {
            out.imm = raw;
        }
        return true;
    };
    auto markModRm = [&]() -> bool {
        return decodeModRmFields(pos, out);
    };
    auto finishDecode = [&]() -> bool {
        const std::uint32_t length = pos - startEip;
        out.length = static_cast<std::uint8_t>(length > 255U ? 255U : length);
        return true;
    };

    if (opcode == 0x0FU) {
        std::uint8_t second = 0;
        if (!fetchByteAt(pos, second)) {
            return false;
        }
        out.opcode2 = second;
        out.flags |= insn_flags::TwoByte;
        if (second >= 0x80U && second <= 0x8FU) {  // Jcc rel16/rel32
            if (!readSigned(opsize16 ? 2 : 4)) {
                return false;
            }
            out.flags |= insn_flags::Terminator;
            return finishDecode();
        }
        if (second >= 0x40U && second <= 0x4FU) {  // CMOVcc r, r/m
            if (!markModRm()) {
                return false;
            }
            return finishDecode();
        }
        if (second >= 0x90U && second <= 0x9FU) {  // SETcc r/m8
            if (!markModRm()) {
                return false;
            }
            return finishDecode();
        }
        switch (second) {
            case 0x1F:  // multi-byte NOP r/m
            case 0xB6:
            case 0xB7:
            case 0xBE:
            case 0xBF:  // MOVZX / MOVSX
            case 0xAF:  // IMUL r, r/m
            case 0xBC:
            case 0xBD:  // BSF / BSR
            case 0xA3:
            case 0xAB:
            case 0xB3:
            case 0xBB:  // BT / BTS / BTR / BTC r/m, r
            case 0xB0:
            case 0xB1:  // CMPXCHG r/m8, r8 / r/m, r
            case 0xA5:
            case 0xAD:  // SHLD / SHRD r/m, r, CL
                if (!markModRm()) {
                    return false;
                }
                break;
            case 0xBA:  // BT/BTS/BTR/BTC r/m, imm8
            case 0xA4:
            case 0xAC:  // SHLD / SHRD r/m, r, imm8
            case 0xC6:  // SHUFPS xmm, xmm/m128, imm8
                if (!markModRm() || !readImm(kWidthByte)) {
                    return false;
                }
                break;
            // Phase 12: CPUID, RDTSC, PUSH/POP FS/GS (no ModR/M).
            case 0x09:  // WBINVD / INVD (cache flush: no-op, writes are coherent)
            case 0x31:  // RDTSC
            case 0xA2:  // CPUID
            case 0xA0:
            case 0xA1:  // PUSH FS / POP FS
            case 0xA8:
            case 0xA9:  // PUSH GS / POP GS
                break;
            // Phase 12: minimal SSE group (ModR/M operand).
            case 0x10:
            case 0x11:  // MOVUPS / MOVSS
            case 0x28:
            case 0x29:  // MOVAPS
            case 0x57:  // XORPS
            case 0x58:  // ADDPS / ADDSS
            case 0x59:  // MULPS / MULSS
            case 0x5C:  // SUBPS / SUBSS
            case 0x5E:  // DIVPS / DIVSS
            case 0x2A:  // CVTSI2SS (F3) / CVTPI2PS
            case 0x2C:  // CVTTSS2SI (F3)
            case 0x2D:  // CVTSS2SI (F3)
            case 0x2E:  // UCOMISS
            case 0x2F:  // COMISS
            case 0x51:  // SQRTPS / SQRTSS
            case 0x52:  // RSQRTPS / RSQRTSS
            case 0x53:  // RCPPS / RCPSS
            case 0x5D:  // MINPS / MINSS
            case 0x5F:  // MAXPS / MAXSS
            case 0x14:  // UNPCKLPS
            case 0x15:  // UNPCKHPS
            case 0xAE:  // LDMXCSR / STMXCSR / LFENCE / MFENCE / SFENCE
                if (!markModRm()) {
                    return false;
                }
                break;
            default:
                fail(ExitReason::UnimplementedOpcode,
                     "unimplemented opcode 0x0F 0x" + hex8(second));
                return false;
        }
        return finishDecode();
    }

    if (opcode >= 0x70U && opcode <= 0x7FU) {  // Jcc rel8
        if (!readSigned(1)) {
            return false;
        }
        out.flags |= insn_flags::Terminator;
        return finishDecode();
    }

    if (opcode >= 0x40U && opcode <= 0x4FU) {  // INC/DEC r16/r32
        return finishDecode();
    }

    if (opcode >= 0x50U && opcode <= 0x5FU) {  // PUSH/POP r16/r32
        return finishDecode();
    }

    if (opcode >= 0x91U && opcode <= 0x97U) {  // XCHG eAX, r16/r32
        return finishDecode();
    }

    if (opcode >= 0xE0U && opcode <= 0xE3U) {  // LOOPNE/LOOPE/LOOP/JECXZ rel8
        if (!readSigned(1)) {
            return false;
        }
        out.flags |= insn_flags::Terminator;
        return finishDecode();
    }

    if (opcode >= 0xD8U && opcode <= 0xDFU) {  // x87 FPU escape opcodes
        if (!markModRm()) {
            return false;
        }
        return finishDecode();
    }

    if (opcode <= 0x3DU && (opcode & 7U) <= 5U) {  // ALU group encodings
        const std::uint8_t form = static_cast<std::uint8_t>(opcode & 7U);
        if (form <= 3U) {
            if (!markModRm()) {
                return false;
            }
        } else if (!readImm(form == 4U ? kWidthByte : opWidth)) {
            return false;
        }
        return finishDecode();
    }

    if (opcode >= 0xB0U && opcode <= 0xB7U) {  // MOV r8, imm8
        if (!readImm(kWidthByte)) {
            return false;
        }
        return finishDecode();
    }

    if (opcode >= 0xB8U && opcode <= 0xBFU) {  // MOV r16/r32, imm
        if (!readImm(opWidth)) {
            return false;
        }
        return finishDecode();
    }

    switch (opcode) {
        case 0x90:  // NOP
        case 0xF8:  // CLC
        case 0xF9:  // STC
        case 0xF5:  // CMC
        case 0xFC:  // CLD
        case 0xFD:  // STD
        case 0x98:  // CBW / CWDE
        case 0x99:  // CWD / CDQ
        case 0x60:  // PUSHAD
        case 0x61:  // POPAD
        case 0xC9:  // LEAVE
        case 0x9E:  // SAHF
        case 0x9F:  // LAHF
        case 0x9C:  // PUSHF / PUSHFD
        case 0x9D:  // POPF / POPFD
        case 0x06:  // PUSH ES
        case 0x0E:  // PUSH CS
        case 0x16:  // PUSH SS
        case 0x1E:  // PUSH DS
        case 0x07:  // POP ES
        case 0x17:  // POP SS
        case 0x1F:  // POP DS
            return finishDecode();
        case 0xC8: {  // ENTER imm16, imm8
            if (!readImm(kWidthWord)) {
                return false;
            }
            std::uint8_t nesting = 0;
            if (!fetchByteAt(pos, nesting)) {
                return false;
            }
            out.sib = nesting;  // ENTER has no ModR/M; reuse sib for nesting level.
            return finishDecode();
        }
        case 0xA0:
        case 0xA1:
        case 0xA2:
        case 0xA3:  // MOV AL/eAX, moffs and MOV moffs, AL/eAX
            if (!readImm(kWidthDword)) {
                return false;
            }
            return finishDecode();
        case 0xF4:  // HLT
        case 0xCC:  // INT3
            out.flags |= insn_flags::Terminator;
            return finishDecode();
        case 0xC3:  // RET
            out.flags |= insn_flags::Terminator;
            return finishDecode();
        case 0xC2:  // RET imm16
            if (!readImm(kWidthWord)) {
                return false;
            }
            out.flags |= insn_flags::Terminator;
            return finishDecode();
        case 0xE8:  // CALL rel32
        case 0xE9:  // JMP rel32
            if (!readImm(kWidthDword)) {
                return false;
            }
            out.flags |= insn_flags::Terminator;
            return finishDecode();
        case 0xEB:  // JMP rel8
            if (!readSigned(1)) {
                return false;
            }
            out.flags |= insn_flags::Terminator;
            return finishDecode();
        case 0x68:  // PUSH imm16/imm32
            if (!readImm(opWidth)) {
                return false;
            }
            return finishDecode();
        case 0x6A:  // PUSH imm8 (sign extended at execution)
            if (!readImm(kWidthByte)) {
                return false;
            }
            return finishDecode();
        case 0x69:  // IMUL r, r/m, imm
            if (!markModRm() || !readImm(opWidth)) {
                return false;
            }
            return finishDecode();
        case 0x6B:  // IMUL r, r/m, imm8 (sign extended)
            if (!markModRm() || !readSigned(1)) {
                return false;
            }
            return finishDecode();
        case 0x80:
        case 0x81:
        case 0x83:  // Group 1: ALU r/m, imm
            if (!markModRm()) {
                return false;
            }
            if (opcode == 0x80U) {
                if (!readImm(kWidthByte)) {
                    return false;
                }
            } else if (opcode == 0x81U) {
                if (!readImm(opWidth)) {
                    return false;
                }
            } else if (!readSigned(1)) {
                return false;
            }
            return finishDecode();
        case 0x84:
        case 0x85:  // TEST r/m, r
            if (!markModRm()) {
                return false;
            }
            return finishDecode();
        case 0xA8:
        case 0xA9:  // TEST AL/eAX, imm
            if (!readImm(opcode == 0xA8U ? kWidthByte : opWidth)) {
                return false;
            }
            return finishDecode();
        case 0x86:
        case 0x87:  // XCHG r/m, r
        case 0x88:
        case 0x89:
        case 0x8A:
        case 0x8B:  // MOV r/m, r and MOV r, r/m
        case 0x8C:
        case 0x8E:  // MOV r/m16, Sreg and MOV Sreg, r/m16
        case 0x8D:  // LEA
        case 0x8F:  // POP r/m16/r32
            if (!markModRm()) {
                return false;
            }
            return finishDecode();
        case 0xA4:
        case 0xA5:
        case 0xA6:
        case 0xA7:
        case 0xAA:
        case 0xAB:
        case 0xAE:
        case 0xAF:  // MOVS/CMPS/STOS/SCAS: always end a block
            out.flags |= insn_flags::Terminator;
            return finishDecode();
        case 0xC0:
        case 0xC1:  // Shift group with imm8
            if (!markModRm() || !readImm(kWidthByte)) {
                return false;
            }
            return finishDecode();
        case 0xD0:
        case 0xD1:
        case 0xD2:
        case 0xD3:  // Shift group by 1 / CL
            if (!markModRm()) {
                return false;
            }
            return finishDecode();
        case 0xC6:
        case 0xC7: {  // MOV r/m, imm
            if (!markModRm()) {
                return false;
            }
            const std::uint8_t reg = static_cast<std::uint8_t>((out.modrm >> 3) & 7U);
            if (reg != 0U) {
                fail(ExitReason::InvalidInstruction,
                     "unsupported opcode 0x" + hex8(opcode) + " /" + std::to_string(reg) +
                         " at 0x" + hex32(startEip));
                return false;
            }
            if (!readImm(opcode == 0xC6U ? kWidthByte : opWidth)) {
                return false;
            }
            return finishDecode();
        }
        case 0xF6:
        case 0xF7: {  // Group 3: only /0 (TEST) carries an immediate
            if (!markModRm()) {
                return false;
            }
            const std::uint8_t reg = static_cast<std::uint8_t>((out.modrm >> 3) & 7U);
            if (reg == 0U && !readImm(opcode == 0xF6U ? kWidthByte : opWidth)) {
                return false;
            }
            return finishDecode();
        }
        case 0xFE:  // INC/DEC r/m8
        case 0xFF: {  // Group 5: INC/DEC/CALL/JMP/PUSH r/m
            if (!markModRm()) {
                return false;
            }
            const std::uint8_t reg = static_cast<std::uint8_t>((out.modrm >> 3) & 7U);
            if (opcode == 0xFFU && (reg == 2U || reg == 4U)) {
                out.flags |= insn_flags::Terminator;  // CALL r/m32 / JMP r/m32
            }
            return finishDecode();
        }
        default:
            fail(ExitReason::UnimplementedOpcode,
                 "unimplemented opcode 0x" + hex8(opcode) + " at 0x" + hex32(startEip));
            return false;
    }
}

// Builds the ModRm operand for a pre-decoded instruction, computing the
// effective address from the current register values. Mirrors the historical
// decodeModRm() addressing rules exactly: SIB base=5 mod=0 and r/m=5 mod=0 are
// absolute displacements; disp8 is sign-extended at decode time.
X86Interpreter::ModRm X86Interpreter::makeModRm(const DecodedInsn& insn) const noexcept {
    ModRm m{};
    if ((insn.flags & insn_flags::HasModRm) == 0) {
        return m;
    }
    m.reg = static_cast<std::uint8_t>((insn.modrm >> 3) & 7U);
    m.rm = static_cast<std::uint8_t>(insn.modrm & 7U);
    if ((insn.flags & insn_flags::RegOperand) != 0) {
        m.isMemory = false;
        m.address = 0;
        return m;
    }
    m.isMemory = true;
    const std::uint8_t mod = static_cast<std::uint8_t>(insn.modrm >> 6);
    const std::uint8_t rm = static_cast<std::uint8_t>(insn.modrm & 7U);
    std::uint32_t address = static_cast<std::uint32_t>(insn.disp);
    if (rm == 4U) {
        const std::uint8_t scale = static_cast<std::uint8_t>((insn.sib >> 6) & 3U);
        const std::uint8_t index = static_cast<std::uint8_t>((insn.sib >> 3) & 7U);
        const std::uint8_t base = static_cast<std::uint8_t>(insn.sib & 7U);
        if (!(base == 5U && mod == 0U)) {
            address += state_.reg(base);
        }
        if (index != 4U) {
            address += state_.reg(index) << scale;
        }
    } else if (!(rm == 5U && mod == 0U)) {
        address += state_.reg(rm);
    }
    // Phase 12: FS: adds the TEB linear base to the ModR/M offset (wraps at
    // 32 bits like the real segment base addition). LEA removes it again
    // because LEA ignores segment bases.
    if ((insn.flags & insn_flags::FsPrefix) != 0) {
        address += state_.fsBase;
    }
    m.address = address;
    return m;
}

void X86Interpreter::executeStringOp(std::uint8_t opcode, bool opsize16, bool rep, bool repne) {
    const bool isMovs = (opcode == 0xA4U || opcode == 0xA5U);
    const bool isCmps = (opcode == 0xA6U || opcode == 0xA7U);
    const bool isStos = (opcode == 0xAAU || opcode == 0xABU);
    const bool isScas = (opcode == 0xAEU || opcode == 0xAFU);
    if (!isMovs && !isCmps && !isStos && !isScas) {
        fail(ExitReason::UnimplementedOpcode, "unimplemented opcode 0x" + hex8(opcode));
        return;
    }
    const bool byteOp = (opcode == 0xA4U || opcode == 0xA6U || opcode == 0xAAU || opcode == 0xAEU);
    const int width = byteOp ? kWidthByte : (opsize16 ? kWidthWord : kWidthDword);
    const std::int32_t delta = state_.flag(cpu_flags::DF) ? -width : width;
    const std::uint64_t count = rep ? static_cast<std::uint64_t>(state_.ecx) : 1ULL;
    if (rep && count > kMaxRepIterations) {
        fail(ExitReason::StepLimit,
             "REP string operation count " + std::to_string(count) +
                 " exceeds the per-instruction safety limit");
        return;
    }
    for (std::uint64_t i = 0; i < count; ++i) {
        if (isMovs) {
            std::uint32_t value = 0;
            if (!readMemoryValue(state_.esi, width, value)) {
                return;
            }
            if (!writeMemoryValue(state_.edi, width, value)) {
                return;
            }
            state_.esi += static_cast<std::uint32_t>(delta);
            state_.edi += static_cast<std::uint32_t>(delta);
        } else if (isStos) {
            const std::uint32_t value = state_.eax & maskForWidth(width);
            if (!writeMemoryValue(state_.edi, width, value)) {
                return;
            }
            state_.edi += static_cast<std::uint32_t>(delta);
        } else if (isCmps) {
            std::uint32_t left = 0;
            std::uint32_t right = 0;
            if (!readMemoryValue(state_.esi, width, left) ||
                !readMemoryValue(state_.edi, width, right)) {
                return;
            }
            (void)applyAlu(AluOp::Cmp, left, right, width);
            state_.esi += static_cast<std::uint32_t>(delta);
            state_.edi += static_cast<std::uint32_t>(delta);
        } else {  // SCAS: compare AL/AX/EAX with ES:[EDI]
            const std::uint32_t accumulator = state_.eax & maskForWidth(width);
            std::uint32_t value = 0;
            if (!readMemoryValue(state_.edi, width, value)) {
                return;
            }
            (void)applyAlu(AluOp::Cmp, accumulator, value, width);
            state_.edi += static_cast<std::uint32_t>(delta);
        }
        if (rep) {
            state_.ecx -= 1U;
        }
        if (rep && (isCmps || isScas)) {
            // REPE/REPZ (F3) repeats while ZF=1, REPNE/REPNZ (F2) while ZF=0.
            const bool zf = state_.flag(cpu_flags::ZF);
            if ((repne && zf) || (!repne && !zf)) {
                break;
            }
        }
    }
}

bool X86Interpreter::executeX87(const DecodedInsn& insn, const ModRm& m, std::uint32_t startEip) {
    X87State& x = state_.x87;
    auto st = [&x](int i) -> double& { return x.regs[(x.top + i) & 7]; };
    auto stEmpty = [&x](int i) -> bool {
        const int physical = (x.top + i) & 7;
        return ((x.tagWord >> (2 * physical)) & 3U) == 3U;
    };
    auto syncTop = [&x]() {
        x.statusWord = static_cast<std::uint16_t>((x.statusWord & ~0x3800U) |
                                                  (static_cast<std::uint16_t>(x.top & 7U) << 11));
    };
    auto x87Fail = [&](ExitReason reason, const std::string& message) -> bool {
        fail(reason, message + " at 0x" + hex32(startEip));
        return false;
    };
    auto requireNonEmpty = [&](int i) -> bool {
        if (stEmpty(i)) {
            return x87Fail(ExitReason::InvalidInstruction,
                           "x87 stack underflow (ST(" + std::to_string(i) + ") is empty)");
        }
        return true;
    };
    auto push = [&](double value) -> bool {
        const int newTop = (x.top + 7) & 7;
        if (((x.tagWord >> (2 * newTop)) & 3U) != 3U) {
            return x87Fail(ExitReason::InvalidInstruction, "x87 stack overflow");
        }
        x.top = static_cast<std::uint8_t>(newTop);
        x.regs[newTop] = value;
        x.tagWord = static_cast<std::uint16_t>(x.tagWord & ~(3U << (2 * newTop)));
        syncTop();
        return true;
    };
    auto pop = [&]() {
        x.tagWord = static_cast<std::uint16_t>(x.tagWord | (3U << (2 * x.top)));
        x.top = static_cast<std::uint8_t>((x.top + 1) & 7);
        syncTop();
    };
    auto setCondition = [&x](bool c3, bool c2, bool c0) {
        x.statusWord = static_cast<std::uint16_t>((x.statusWord & ~0x4700U) |
                                                  (c3 ? 0x4000U : 0U) | (c2 ? 0x0400U : 0U) |
                                                  (c0 ? 0x0100U : 0U));
    };
    auto compare = [&](double a, double b) {
        if (std::isnan(a) || std::isnan(b)) {
            setCondition(true, true, true);
        } else if (a < b) {
            setCondition(false, false, true);
        } else if (a == b) {
            setCondition(true, false, false);
        } else {
            setCondition(false, false, false);
        }
    };
    auto readFloatMem = [&](double& out) -> bool {
        std::uint32_t raw = 0;
        if (!read32(m.address, raw)) {
            return false;
        }
        out = static_cast<double>(std::bit_cast<float>(raw));
        return true;
    };
    auto writeFloatMem = [&](double value) -> bool {
        const float single = static_cast<float>(value);
        return write32(m.address, std::bit_cast<std::uint32_t>(single));
    };
    auto readDoubleMem = [&](double& out) -> bool {
        std::uint32_t low = 0;
        std::uint32_t high = 0;
        if (!read32(m.address, low) || !read32(m.address + 4U, high)) {
            return false;
        }
        const std::uint64_t bits = (static_cast<std::uint64_t>(high) << 32) | low;
        out = std::bit_cast<double>(bits);
        return true;
    };
    auto writeDoubleMem = [&](double value) -> bool {
        const std::uint64_t bits = std::bit_cast<std::uint64_t>(value);
        return write32(m.address, static_cast<std::uint32_t>(bits)) &&
               write32(m.address + 4U, static_cast<std::uint32_t>(bits >> 32));
    };
    auto roundInt32 = [&x](double value) -> std::int32_t {
        constexpr std::int32_t kIndefinite = std::numeric_limits<std::int32_t>::min();
        if (std::isnan(value) || std::isinf(value)) {
            return kIndefinite;
        }
        const int rc = (x.controlWord >> 10) & 3;
        double rounded = value;
        if (rc == 0) {  // round to nearest, ties to even
            const double floorValue = std::floor(value);
            const double fraction = value - floorValue;
            if (fraction < 0.5) {
                rounded = floorValue;
            } else if (fraction > 0.5) {
                rounded = floorValue + 1.0;
            } else {
                rounded = (std::fmod(floorValue, 2.0) == 0.0) ? floorValue : floorValue + 1.0;
            }
        } else if (rc == 1) {
            rounded = std::floor(value);
        } else if (rc == 2) {
            rounded = std::ceil(value);
        } else {
            rounded = std::trunc(value);
        }
        if (rounded >= 2147483648.0 || rounded < -2147483648.0) {
            return kIndefinite;
        }
        return static_cast<std::int32_t>(rounded);
    };

    const std::uint8_t opcode = insn.opcode;
    const std::uint8_t reg = m.reg;
    const std::uint8_t modrm = insn.modrm;

    if (opcode == 0xD8U) {  // single-precision arithmetic and register ALU
        if (!m.isMemory) {
            if (!requireNonEmpty(0) || !requireNonEmpty(m.rm)) {
                return false;
            }
            const double source = st(m.rm);
            switch (reg) {
                case 0: st(0) += source; break;                       // FADD ST0, STi
                case 1: st(0) *= source; break;                       // FMUL ST0, STi
                case 2: compare(st(0), source); break;                // FCOM STi
                case 3: compare(st(0), source); pop(); break;         // FCOMP STi
                case 4: st(0) -= source; break;                       // FSUB ST0, STi
                case 5: st(0) = source - st(0); break;                // FSUBR ST0, STi
                case 6: st(0) /= source; break;                       // FDIV ST0, STi
                case 7: st(0) = source / st(0); break;                // FDIVR ST0, STi
                default: return x87Fail(ExitReason::UnimplementedOpcode, "unimplemented x87 opcode 0xD8");
            }
            return true;
        }
        double source = 0.0;
        if (!readFloatMem(source)) {
            return false;
        }
        if (!requireNonEmpty(0)) {
            return false;
        }
        switch (reg) {
            case 0: st(0) += source; break;                       // FADD ST0, m32
            case 1: st(0) *= source; break;                       // FMUL ST0, m32
            case 2: compare(st(0), source); break;                // FCOM m32
            case 3: compare(st(0), source); pop(); break;         // FCOMP m32
            case 4: st(0) -= source; break;                       // FSUB ST0, m32
            case 5: st(0) = source - st(0); break;                // FSUBR ST0, m32
            case 6: st(0) /= source; break;                       // FDIV ST0, m32
            case 7: st(0) = source / st(0); break;                // FDIVR ST0, m32
            default: return x87Fail(ExitReason::UnimplementedOpcode, "unimplemented x87 opcode 0xD8");
        }
        return true;
    }

    if (opcode == 0xD9U) {
        if (m.isMemory) {
            switch (reg) {
                case 0: {  // FLD m32
                    double value = 0.0;
                    if (!readFloatMem(value)) {
                        return false;
                    }
                    return push(value);
                }
                case 2:  // FST m32
                case 3: {  // FSTP m32
                    if (!requireNonEmpty(0)) {
                        return false;
                    }
                    if (!writeFloatMem(st(0))) {
                        return false;
                    }
                    if (reg == 3U) {
                        pop();
                    }
                    return true;
                }
                case 5: {  // FLDCW m16
                    std::uint16_t cw = 0;
                    if (!read16(m.address, cw)) {
                        return false;
                    }
                    x.controlWord = cw;
                    return true;
                }
                case 7:  // FNSTCW m16
                    return write16(m.address, x.controlWord);
                default:
                    return x87Fail(ExitReason::UnimplementedOpcode,
                                   "unimplemented x87 opcode 0xD9 /" + std::to_string(reg));
            }
        }
        if (reg == 0U) {  // FLD ST(i)
            if (!requireNonEmpty(m.rm)) {
                return false;
            }
            return push(st(m.rm));
        }
        if (reg == 1U) {  // FXCH ST(i)
            if (!requireNonEmpty(0) || !requireNonEmpty(m.rm)) {
                return false;
            }
            std::swap(st(0), st(m.rm));
            return true;
        }
        if (reg == 2U) {  // FNOP (D9 D0)
            return true;
        }
        if (reg == 4U) {  // FCHS / FABS / FTST
            if (!requireNonEmpty(0)) {
                return false;
            }
            if (m.rm == 0U) {
                st(0) = -st(0);
                return true;
            }
            if (m.rm == 1U) {
                st(0) = std::fabs(st(0));
                return true;
            }
            if (m.rm == 4U) {
                compare(st(0), 0.0);
                return true;
            }
            return x87Fail(ExitReason::UnimplementedOpcode, "unimplemented x87 opcode 0xD9 E" + hex8(m.rm));
        }
        if (reg == 5U) {  // FLD1 / FLDZ and named constants (D9 E8..EE)
            double constant = 0.0;
            switch (m.rm) {
                case 0: constant = 1.0; break;
                case 1: constant = std::log2(10.0); break;
                case 2: constant = std::log2(std::exp(1.0)); break;
                case 3: constant = 3.14159265358979323846; break;
                case 4: constant = std::log10(2.0); break;
                case 5: constant = std::log(2.0); break;
                case 6: constant = 0.0; break;
                default:
                    return x87Fail(ExitReason::UnimplementedOpcode, "unimplemented x87 opcode 0xD9 E" + hex8(m.rm));
            }
            return push(constant);
        }
        return x87Fail(ExitReason::UnimplementedOpcode, "unimplemented x87 opcode 0xD9 mod=3");
    }

    if (opcode == 0xDAU) {
        return x87Fail(ExitReason::UnimplementedOpcode, "unimplemented x87 opcode 0xDA");
    }

    if (opcode == 0xDBU) {
        if (!m.isMemory) {
            if (modrm == 0xE3U) {  // FNINIT
                x = X87State{};
                return true;
            }
            if (modrm == 0xE2U) {  // FNCLEX
                x.statusWord = static_cast<std::uint16_t>(x.statusWord & ~0x00FFU);
                syncTop();
                return true;
            }
            return x87Fail(ExitReason::UnimplementedOpcode, "unimplemented x87 opcode 0xDB " + hex8(modrm));
        }
        switch (reg) {
            case 0: {  // FILD m32
                std::uint32_t raw = 0;
                if (!read32(m.address, raw)) {
                    return false;
                }
                return push(static_cast<double>(static_cast<std::int32_t>(raw)));
            }
            case 2:  // FIST m32
            case 3: {  // FISTP m32
                if (!requireNonEmpty(0)) {
                    return false;
                }
                const std::int32_t converted = roundInt32(st(0));
                if (!write32(m.address, static_cast<std::uint32_t>(converted))) {
                    return false;
                }
                if (reg == 3U) {
                    pop();
                }
                return true;
            }
            default:
                return x87Fail(ExitReason::UnimplementedOpcode,
                               "unimplemented x87 opcode 0xDB /" + std::to_string(reg));
        }
    }

    if (opcode == 0xDCU) {  // double-precision arithmetic
        if (m.isMemory) {
            double source = 0.0;
            if (!readDoubleMem(source)) {
                return false;
            }
            if (!requireNonEmpty(0)) {
                return false;
            }
            switch (reg) {
                case 0: st(0) += source; break;
                case 1: st(0) *= source; break;
                case 2: compare(st(0), source); break;
                case 3: compare(st(0), source); pop(); break;
                case 4: st(0) -= source; break;
                case 5: st(0) = source - st(0); break;
                case 6: st(0) /= source; break;
                case 7: st(0) = source / st(0); break;
                default: return x87Fail(ExitReason::UnimplementedOpcode, "unimplemented x87 opcode 0xDC");
            }
            return true;
        }
        if (!requireNonEmpty(0) || !requireNonEmpty(m.rm)) {
            return false;
        }
        {
            double& destination = st(m.rm);
            const double source = st(0);
            switch (reg) {
                case 0: destination += source; break;          // FADD STi, ST0
                case 1: destination *= source; break;          // FMUL STi, ST0
                case 4: destination = source - destination; break;  // FSUBR STi, ST0
                case 5: destination -= source; break;          // FSUB STi, ST0
                case 6: destination = source / destination; break;  // FDIVR STi, ST0
                case 7: destination /= source; break;          // FDIV STi, ST0
                default:
                    return x87Fail(ExitReason::UnimplementedOpcode, "unimplemented x87 opcode 0xDC mod=3");
            }
        }
        return true;
    }

    if (opcode == 0xDDU) {
        if (m.isMemory) {
            switch (reg) {
                case 0: {  // FLD m64
                    double value = 0.0;
                    if (!readDoubleMem(value)) {
                        return false;
                    }
                    return push(value);
                }
                case 2:  // FST m64
                case 3: {  // FSTP m64
                    if (!requireNonEmpty(0)) {
                        return false;
                    }
                    if (!writeDoubleMem(st(0))) {
                        return false;
                    }
                    if (reg == 3U) {
                        pop();
                    }
                    return true;
                }
                case 7:  // FNSTSW m16
                    return write16(m.address, x.statusWord);
                default:
                    return x87Fail(ExitReason::UnimplementedOpcode,
                                   "unimplemented x87 opcode 0xDD /" + std::to_string(reg));
            }
        }
        if (modrm >= 0xD8U && modrm <= 0xDFU) {  // FSTP ST(i)
            if (!requireNonEmpty(0)) {
                return false;
            }
            if (m.rm != 0U) {
                if (!requireNonEmpty(m.rm)) {
                    return false;
                }
                st(m.rm) = st(0);
            }
            pop();
            return true;
        }
        if (modrm >= 0xC0U && modrm <= 0xC7U) {  // FFREE ST(i)
            const int physical = (x.top + m.rm) & 7;
            x.tagWord = static_cast<std::uint16_t>(x.tagWord | (3U << (2 * physical)));
            return true;
        }
        if (modrm >= 0xE0U && modrm <= 0xEFU) {  // FUCOM / FUCOMP ST(i)
            if (!requireNonEmpty(0) || !requireNonEmpty(m.rm)) {
                return false;
            }
            compare(st(0), st(m.rm));
            if (modrm >= 0xE8U) {
                pop();
            }
            return true;
        }
        return x87Fail(ExitReason::UnimplementedOpcode, "unimplemented x87 opcode 0xDD " + hex8(modrm));
    }

    if (opcode == 0xDEU) {
        if (m.isMemory) {
            return x87Fail(ExitReason::UnimplementedOpcode, "unimplemented x87 opcode 0xDE memory form");
        }
        if (modrm == 0xD9U) {  // FCOMPP
            if (!requireNonEmpty(0) || !requireNonEmpty(1)) {
                return false;
            }
            compare(st(0), st(1));
            pop();
            pop();
            return true;
        }
        if (!requireNonEmpty(0) || !requireNonEmpty(m.rm)) {
            return false;
        }
        {
            const double a = st(m.rm);
            const double b = st(0);
            double result = 0.0;
            switch (reg) {
                case 0: result = a + b; break;         // FADDP STi, ST0
                case 1: result = a * b; break;         // FMULP STi, ST0
                case 4: result = b - a; break;         // FSUBRP STi, ST0
                case 5: result = a - b; break;         // FSUBP STi, ST0
                case 6: result = b / a; break;         // FDIVRP STi, ST0
                case 7: result = a / b; break;         // FDIVP STi, ST0
                default:
                    return x87Fail(ExitReason::UnimplementedOpcode, "unimplemented x87 opcode 0xDE mod=3");
            }
            if (m.rm == 0U) {
                pop();
                st(0) = result;
            } else {
                st(m.rm) = result;
                pop();
            }
        }
        return true;
    }

    if (opcode == 0xDFU) {
        if (m.isMemory) {
            if (reg == 0U) {  // FILD m16
                std::uint16_t raw = 0;
                if (!read16(m.address, raw)) {
                    return false;
                }
                return push(static_cast<double>(static_cast<std::int16_t>(raw)));
            }
            if (reg == 5U) {  // FILD m64
                std::uint32_t low = 0;
                std::uint32_t high = 0;
                if (!read32(m.address, low) || !read32(m.address + 4U, high)) {
                    return false;
                }
                const std::int64_t raw = static_cast<std::int64_t>((static_cast<std::uint64_t>(high) << 32) | low);
                return push(static_cast<double>(raw));
            }
            return x87Fail(ExitReason::UnimplementedOpcode,
                           "unimplemented x87 opcode 0xDF /" + std::to_string(reg));
        }
        if (modrm == 0xE0U) {  // FNSTSW AX
            state_.eax = (state_.eax & 0xFFFF0000U) | x.statusWord;
            return true;
        }
        return x87Fail(ExitReason::UnimplementedOpcode, "unimplemented x87 opcode 0xDF " + hex8(modrm));
    }

    return x87Fail(ExitReason::UnimplementedOpcode, "unimplemented x87 opcode 0x" + hex8(opcode));
}

bool X86Interpreter::executeSse(const DecodedInsn& insn, const ModRm& m, std::uint32_t startEip) {
    const bool opsize16 = (insn.flags & insn_flags::Opsize16) != 0;
    const bool rep = (insn.flags & insn_flags::Rep) != 0;      // 0xF3 (also set for 0xF2)
    const bool repne = (insn.flags & insn_flags::Repne) != 0;  // 0xF2
    const std::uint8_t second = insn.opcode2;
    const std::uint8_t reg = m.reg;

    auto unsupported = [&](const char* why) -> bool {
        fail(ExitReason::UnimplementedOpcode,
             std::string("unsupported SSE form ") + why + " (0x0F 0x" + hex8(second) +
                 ") at 0x" + hex32(startEip));
        return false;
    };
    auto readMem = [&](std::uint32_t address, std::uint8_t* out, std::size_t length) -> bool {
        if (length == 0 || length > 16) {
            return true;
        }
        std::array<std::byte, 16> bytes{};
        if (!memory_.read(address, std::span<std::byte>(bytes.data(), length))) {
            fail(ExitReason::MemoryFault, "SSE memory read out of bounds at 0x" + hex32(address) +
                                              " (" + std::to_string(length) + " bytes)");
            return false;
        }
        std::memcpy(out, bytes.data(), length);
        return true;
    };
    auto writeMem = [&](std::uint32_t address, const std::uint8_t* data, std::size_t length) -> bool {
        std::array<std::byte, 16> bytes{};
        if (length > bytes.size()) {
            return false;
        }
        std::memcpy(bytes.data(), data, length);
        if (!memory_.write(address, std::span<const std::byte>(bytes.data(), length))) {
            fail(ExitReason::MemoryFault, "SSE memory write out of bounds at 0x" + hex32(address) +
                                              " (" + std::to_string(length) + " bytes)");
            return false;
        }
        return true;
    };
    auto loadSource = [&](std::uint8_t* out, std::size_t length) -> bool {
        if (m.isMemory) {
            return readMem(m.address, out, length);
        }
        std::memcpy(out, state_.xmm.regs[m.rm], length);
        return true;
    };
    auto storeRm = [&](const std::uint8_t* data, std::size_t length) -> bool {
        if (m.isMemory) {
            return writeMem(m.address, data, length);
        }
        std::memcpy(state_.xmm.regs[m.rm], data, length);
        return true;
    };
    auto scalarAlu = [&](float a, float b) -> float {
        switch (second) {
            case 0x58: return a + b;
            case 0x59: return a * b;
            case 0x5C: return a - b;
            default: return a / b;
        }
    };

    if (second == 0x10U) {  // MOVUPS load / MOVSS load
        if (repne) {
            return unsupported("MOVSD is part of SSE2");
        }
        if (rep) {
            if (opsize16) {
                return unsupported("F3 66 0F 10");
            }
            std::uint8_t source[4] = {};
            if (!loadSource(source, sizeof(source))) {
                return false;
            }
            if (m.isMemory) {
                // Legacy MOVSS xmm, m32 clears bits 127:32 of the destination.
                std::memset(state_.xmm.regs[reg], 0, XmmState::kRegBytes);
            }
            std::memcpy(state_.xmm.regs[reg], source, sizeof(source));
            return true;
        }
        if (opsize16) {
            return unsupported("MOVUPD is part of SSE2");
        }
        std::uint8_t source[16] = {};
        if (!loadSource(source, sizeof(source))) {
            return false;
        }
        std::memcpy(state_.xmm.regs[reg], source, sizeof(source));
        return true;
    }
    if (second == 0x11U) {  // MOVUPS store / MOVSS store
        if (repne) {
            return unsupported("MOVSD is part of SSE2");
        }
        if (rep) {
            if (opsize16) {
                return unsupported("F3 66 0F 11");
            }
            // Store the low 32 bits; a register destination keeps its upper
            // 96 bits (legacy MOVSS xmm2, xmm1).
            return storeRm(state_.xmm.regs[reg], 4);
        }
        if (opsize16) {
            return unsupported("MOVUPD is part of SSE2");
        }
        return storeRm(state_.xmm.regs[reg], XmmState::kRegBytes);
    }
    if (second == 0x28U || second == 0x29U) {  // MOVAPS load / store
        if (opsize16 || rep || repne) {
            return unsupported("MOVAPD/MOVAPS with a 66/F2/F3 prefix");
        }
        if (second == 0x28U) {
            std::uint8_t source[16] = {};
            if (!loadSource(source, sizeof(source))) {
                return false;
            }
            std::memcpy(state_.xmm.regs[reg], source, sizeof(source));
            return true;
        }
        return storeRm(state_.xmm.regs[reg], XmmState::kRegBytes);
    }
    if (second == 0x57U) {  // XORPS xmm1, xmm2/m128
        if (opsize16 || rep || repne) {
            return unsupported("XORPS with a 66/F2/F3 prefix");
        }
        std::uint8_t source[16] = {};
        if (!loadSource(source, sizeof(source))) {
            return false;
        }
        for (int i = 0; i < XmmState::kRegBytes; ++i) {
            state_.xmm.regs[reg][i] = static_cast<std::uint8_t>(state_.xmm.regs[reg][i] ^ source[i]);
        }
        return true;
    }
    if (second == 0x58U || second == 0x59U || second == 0x5CU || second == 0x5EU) {
        // ADD/MUL/SUB/DIV: F3 selects the scalar SS form (upper 96 bits of
        // the destination are preserved); no prefix selects the packed PS
        // form. 66 (PD) and F2 (SD) are SSE2 and not implemented yet.
        if (opsize16) {
            return unsupported("packed double-precision arithmetic is SSE2");
        }
        if (repne) {
            return unsupported("scalar double-precision arithmetic is SSE2");
        }
        if (rep) {
            std::uint8_t source[4] = {};
            if (!loadSource(source, sizeof(source))) {
                return false;
            }
            float a = 0.0F;
            float b = 0.0F;
            std::memcpy(&a, state_.xmm.regs[reg], 4);
            std::memcpy(&b, source, 4);
            const float result = scalarAlu(a, b);
            std::memcpy(state_.xmm.regs[reg], &result, 4);
            return true;
        }
        std::uint8_t source[16] = {};
        if (!loadSource(source, sizeof(source))) {
            return false;
        }
        for (int lane = 0; lane < 4; ++lane) {
            float a = 0.0F;
            float b = 0.0F;
            std::memcpy(&a, state_.xmm.regs[reg] + lane * 4, 4);
            std::memcpy(&b, source + lane * 4, 4);
            const float result = scalarAlu(a, b);
            std::memcpy(state_.xmm.regs[reg] + lane * 4, &result, 4);
        }
        return true;
    }
    if (second == 0x2AU) {  // CVTSI2SS (F3) — SSE1 MMX source form not supported
        if (!rep) {
            return unsupported("CVTPI2PS needs MMX (SSE2 not implemented)");
        }
        std::uint32_t raw = 0;
        if (!readRm(m, opsize16 ? kWidthWord : kWidthDword, raw)) {
            return false;
        }
        const std::int32_t value = opsize16 ? static_cast<std::int32_t>(static_cast<std::int16_t>(raw))
                                            : static_cast<std::int32_t>(raw);
        const float result = static_cast<float>(value);
        // Legacy CVTSI2SS preserves bits 127:32 of the destination register.
        std::memcpy(state_.xmm.regs[reg], &result, 4);
        return true;
    }
    if (second == 0x2CU || second == 0x2DU) {  // CVTTSS2SI / CVTSS2SI
        if (!rep || opsize16 || repne) {
            return unsupported("CVTTSD2SI/CVTSS2SI with 66/F2");
        }
        float source = 0.0F;
        if (m.isMemory) {
            if (!readMem(m.address, reinterpret_cast<std::uint8_t*>(&source), 4)) return false;
            // readMem copies bytes into the float object via a local buffer
        } else {
            std::memcpy(&source, state_.xmm.regs[m.rm], 4);
        }
        float rounded = (second == 0x2CU) ? std::trunc(source) : std::nearbyint(source);
        std::uint32_t bits = 0;
        if (!(rounded == rounded) || rounded >= 2147483648.0F || rounded < -2147483648.0F) {
            bits = 0x80000000U;
        } else {
            bits = static_cast<std::uint32_t>(static_cast<std::int32_t>(rounded));
        }
        writeRegField(m, kWidthDword, bits);
        return true;
    }
    if (second == 0x2EU || second == 0x2FU) {  // UCOMISS / COMISS
        if (opsize16 || rep || repne) {
            return unsupported("UCOMISD/COMISD is SSE2");
        }
        float a = 0.0F, b = 0.0F;
        std::memcpy(&a, state_.xmm.regs[reg], 4);
        if (m.isMemory) {
            if (!readMem(m.address, reinterpret_cast<std::uint8_t*>(&b), 4)) return false;
        } else {
            std::memcpy(&b, state_.xmm.regs[m.rm], 4);
        }
        std::uint32_t flags = state_.eflags & ~(0x1U | 0x4U | 0x40U | 0x800U);  // CF PF ZF OF
        if (a != a || b != b) {
            flags |= 0x1U | 0x4U | 0x40U;  // unordered: ZF=PF=CF=1
        } else if (a < b) {
            flags |= 0x1U;  // CF
        } else if (a == b) {
            flags |= 0x40U;  // ZF
        }
        state_.eflags = flags;
        return true;
    }
    if (second == 0x51U || second == 0x52U || second == 0x53U) {  // SQRT/RSQRT/RCP (SS with F3)
        if (opsize16 || repne) {
            return unsupported("packed double precision sqrt/rcp is SSE2");
        }
        if (second == 0x52U && !rep) {
            return unsupported("RSQRTPS packed form");
        }
        if (second == 0x53U && !rep) {
            return unsupported("RCPPS packed form");
        }
        const int lanes = rep ? 1 : 4;
        std::uint8_t source[16] = {};
        if (!loadSource(source, static_cast<std::size_t>(lanes) * 4U)) return false;
        for (int lane = 0; lane < lanes; ++lane) {
            float x = 0.0F;
            std::memcpy(&x, source + lane * 4, 4);
            float r = 0.0F;
            if (second == 0x51U) r = std::sqrt(x);
            else if (second == 0x52U) r = 1.0F / std::sqrt(x);
            else r = 1.0F / x;
            std::memcpy(state_.xmm.regs[reg] + lane * 4, &r, 4);
        }
        return true;
    }
    if (second == 0x5DU || second == 0x5FU) {  // MINPS/MAXPS, MINSS/MAXSS (F3)
        if (opsize16 || repne) {
            return unsupported("packed double precision min/max is SSE2");
        }
        const int lanes = rep ? 1 : 4;
        std::uint8_t source[16] = {};
        if (!loadSource(source, static_cast<std::size_t>(lanes) * 4U)) return false;
        for (int lane = 0; lane < lanes; ++lane) {
            float a = 0.0F, b = 0.0F;
            std::memcpy(&a, state_.xmm.regs[reg] + lane * 4, 4);
            std::memcpy(&b, source + lane * 4, 4);
            const float r = (second == 0x5DU) ? std::min(a, b) : std::max(a, b);
            std::memcpy(state_.xmm.regs[reg] + lane * 4, &r, 4);
        }
        return true;
    }
    if (second == 0x14U || second == 0x15U) {  // UNPCKLPS / UNPCKHPS
        if (opsize16 || rep || repne) {
            return unsupported("UNPCKLPD/UNPCKHPD is SSE2");
        }
        std::uint8_t source[16] = {};
        if (!loadSource(source, 16)) return false;
        std::uint8_t result[16] = {};
        if (second == 0x14U) {
            std::memcpy(result, state_.xmm.regs[reg], 4);
            std::memcpy(result + 4, source, 4);
            std::memcpy(result + 8, state_.xmm.regs[reg] + 4, 4);
            std::memcpy(result + 12, source + 4, 4);
        } else {
            std::memcpy(result, state_.xmm.regs[reg] + 8, 4);
            std::memcpy(result + 4, source + 8, 4);
            std::memcpy(result + 8, state_.xmm.regs[reg] + 12, 4);
            std::memcpy(result + 12, source + 12, 4);
        }
        std::memcpy(state_.xmm.regs[reg], result, 16);
        return true;
    }
    if (second == 0xC6U) {  // SHUFPS xmm1, xmm2/m128, imm8
        if (opsize16 || rep || repne) {
            return unsupported("SHUFPD is SSE2");
        }
        std::uint8_t source[16] = {};
        if (!loadSource(source, 16)) return false;
        const std::uint8_t imm = static_cast<std::uint8_t>(insn.imm & 0xFFU);
        float src[8] = {};
        std::memcpy(src, state_.xmm.regs[reg], 16);
        std::memcpy(src + 4, source, 16);
        // Lanes 0,1 select from the destination (src[0..3]); lanes 2,3 from
        // the source operand (src[4..7]).
        float result[4] = {src[imm & 3U], src[(imm >> 2) & 3U],
                           src[4 + ((imm >> 4) & 3U)], src[4 + ((imm >> 6) & 3U)]};
        std::memcpy(state_.xmm.regs[reg], result, 16);
        return true;
    }
    if (second == 0xAEU) {
        if (m.reg == 2U) {  // LDMXCSR m32
            if (!m.isMemory) {
                return unsupported("LDMXCSR with a register operand");
            }
            std::uint32_t value = 0;
            if (!read32(m.address, value)) {
                return false;
            }
            state_.xmm.mxcsr = value & 0xFFFFU;
            return true;
        }
        if (m.reg == 3U) {  // STMXCSR m32
            if (!m.isMemory) {
                return unsupported("STMXCSR with a register operand");
            }
            return write32(m.address, state_.xmm.mxcsr);
        }
        if (!m.isMemory && (insn.modrm == 0xE8U || insn.modrm == 0xF0U || insn.modrm == 0xF8U)) {
            return true;  // LFENCE (E8) / MFENCE (F0) / SFENCE (F8): no-ops in order
        }
        return unsupported("0x0F 0xAE form");
    }
    return unsupported("opcode");
}

ExitReason X86Interpreter::executeDecoded(const DecodedInsn& insn,
                                          std::uint32_t startEip,
                                          std::string& error) {
    const bool opsize16 = (insn.flags & insn_flags::Opsize16) != 0;
    const bool rep = (insn.flags & insn_flags::Rep) != 0;
    const bool repne = (insn.flags & insn_flags::Repne) != 0;
    const std::uint8_t opcode = insn.opcode;
    const int opWidth = opsize16 ? kWidthWord : kWidthDword;

    // Like the historical fetch-based step(), EIP already points at the next
    // instruction while the current one executes; finish() restores it to
    // startEip on a fault.
    state_.eip = startEip + insn.length;

    auto finish = [this, startEip, &error]() -> ExitReason {
        if (failed_) {
            state_.eip = startEip;
            error = error_;
            return failReason_;
        }
        return ExitReason::None;
    };

    const bool fsPrefix = (insn.flags & insn_flags::FsPrefix) != 0;
    auto segmentValue = [this](std::uint8_t segment) -> std::uint32_t {
        switch (segment & 7U) {
            case 0: return state_.es;
            case 1: return state_.cs;
            case 2: return state_.ss;
            case 3: return state_.ds;
            case 4: return state_.fs;
            case 5: return state_.gs;
            default: return 0U;
        }
    };
    auto setSegmentValue = [this](std::uint8_t segment, std::uint16_t value) {
        switch (segment & 7U) {
            case 0: state_.es = value; break;
            case 1: state_.cs = value; break;
            case 2: state_.ss = value; break;
            case 3: state_.ds = value; break;
            case 4: state_.fs = value; break;  // fsBase stays on the guest TEB
            case 5: state_.gs = value; break;
            default: break;
        }
    };

    if ((insn.flags & insn_flags::TwoByte) != 0) {  // 0x0F opcode2
        const std::uint8_t second = insn.opcode2;
        if (second >= 0x80U && second <= 0x8FU) {  // Jcc rel16/rel32
            if (evalCondition(static_cast<std::uint8_t>(second & 0x0FU))) {
                state_.eip += insn.imm;
            }
            return finish();
        }
        if (second >= 0x40U && second <= 0x4FU) {  // CMOVcc r, r/m
            const ModRm m = makeModRm(insn);
            std::uint32_t value = 0;
            if (!readRm(m, opWidth, value)) {
                return finish();
            }
            if (evalCondition(static_cast<std::uint8_t>(second & 0x0FU))) {
                writeRegField(m, opWidth, value);
            }
            return finish();
        }
        if (second >= 0x90U && second <= 0x9FU) {  // SETcc r/m8
            const ModRm m = makeModRm(insn);
            writeRm(m, kWidthByte, evalCondition(static_cast<std::uint8_t>(second & 0x0FU)) ? 1U : 0U);
            return finish();
        }
        // Bit test/reset/set/complement helper used by the BT group cases.
        // opKind: 0 = BT (read only), 1 = BTS, 2 = BTR, 3 = BTC.
        auto bitOp = [&](const ModRm& m, std::uint32_t bitIndex, std::uint8_t opKind) -> bool {
            const int width = opWidth;
            const std::uint32_t bits = static_cast<std::uint32_t>(width) * 8U;
            const std::uint32_t wordOffset = bitIndex / bits;
            const std::uint32_t bit = bitIndex % bits;
            const std::uint32_t mask = 1U << bit;
            if (m.isMemory) {
                const std::uint32_t address =
                    m.address + wordOffset * static_cast<std::uint32_t>(width);
                std::uint32_t value = 0;
                if (!readMemoryValue(address, width, value)) {
                    return false;
                }
                state_.setFlag(cpu_flags::CF, (value & mask) != 0U);
                if (opKind == 1U) {
                    return writeMemoryValue(address, width, value | mask);
                }
                if (opKind == 2U) {
                    return writeMemoryValue(address, width, value & ~mask);
                }
                if (opKind == 3U) {
                    return writeMemoryValue(address, width, value ^ mask);
                }
                return true;
            }
            std::uint32_t value = 0;
            if (!readRm(m, width, value)) {
                return false;
            }
            value &= maskForWidth(width);
            state_.setFlag(cpu_flags::CF, (value & mask) != 0U);
            if (opKind == 1U) {
                writeRm(m, width, value | mask);
            } else if (opKind == 2U) {
                writeRm(m, width, value & ~mask);
            } else if (opKind == 3U) {
                writeRm(m, width, value ^ mask);
            }
            return true;
        };
        switch (second) {
            case 0x09:  // WBINVD / INVD: host memory is already coherent
                return finish();
            case 0x31: {  // Phase 12: RDTSC (deterministic synthetic counter)
                const std::uint64_t value = state_.tsc;
                state_.eax = static_cast<std::uint32_t>(value);
                state_.edx = static_cast<std::uint32_t>(value >> 32);
                state_.tsc += kTscStride;
                return finish();
            }
            case 0xA2: {  // Phase 12: CPUID — Pentium III Coppermine identity
                const std::uint32_t leaf = state_.eax;
                if (leaf == 0U) {
                    state_.eax = kCpuidMaxBasicLeaf;
                    state_.ebx = 0x756E6547U;  // "Genu"
                    state_.edx = 0x49656E69U;  // "ineI"
                    state_.ecx = 0x6C65746EU;  // "ntel"
                } else if (leaf == 1U) {
                    state_.eax = kCpuidSignature;
                    state_.ebx = 0U;
                    state_.ecx = 0U;
                    state_.edx = kCpuidFeatureEdx;
                } else if (leaf == 0x80000000U) {
                    state_.eax = 0x80000000U;  // no extended feature leaves yet
                    state_.ebx = 0U;
                    state_.ecx = 0U;
                    state_.edx = 0U;
                } else {
                    state_.eax = 0U;
                    state_.ebx = 0U;
                    state_.ecx = 0U;
                    state_.edx = 0U;
                }
                return finish();
            }
            case 0xA0:  // PUSH FS
                pushValue(opWidth, state_.fs & maskForWidth(opWidth));
                return finish();
            case 0xA1: {  // POP FS
                std::uint32_t value = 0;
                if (popValue(opWidth, value)) {
                    state_.fs = static_cast<std::uint16_t>(value & 0xFFFFU);
                }
                return finish();
            }
            case 0xA8:  // PUSH GS
                pushValue(opWidth, state_.gs & maskForWidth(opWidth));
                return finish();
            case 0xA9: {  // POP GS
                std::uint32_t value = 0;
                if (popValue(opWidth, value)) {
                    state_.gs = static_cast<std::uint16_t>(value & 0xFFFFU);
                }
                return finish();
            }
            case 0x10:
            case 0x11:
            case 0x28:
            case 0x29:
            case 0x57:
            case 0x58:
            case 0x59:
            case 0x5C:
            case 0x5E:
            case 0x2A:
            case 0x2C:
            case 0x2D:
            case 0x2E:
            case 0x2F:
            case 0x51:
            case 0x52:
            case 0x53:
            case 0x5D:
            case 0x5F:
            case 0x14:
            case 0x15:
            case 0xC6:
            case 0xAE: {  // Phase 12/14 SSE
                const ModRm m = makeModRm(insn);
                (void)executeSse(insn, m, startEip);
                return finish();
            }
            case 0x1F:  // multi-byte NOP r/m
                return finish();
            case 0xB6:
            case 0xB7:
            case 0xBE:
            case 0xBF: {  // MOVZX / MOVSX
                const ModRm m = makeModRm(insn);
                const bool sourceWord = (second == 0xB7U || second == 0xBFU);
                const bool signExtend = (second == 0xBEU || second == 0xBFU);
                const int sourceWidth = sourceWord ? kWidthWord : kWidthByte;
                std::uint32_t value = 0;
                if (!readRm(m, sourceWidth, value)) {
                    return finish();
                }
                if (signExtend) {
                    value = static_cast<std::uint32_t>(signExtendValue(value, sourceWidth));
                }
                writeRegField(m, opsize16 ? kWidthWord : kWidthDword, value);
                return finish();
            }
            case 0xAF: {  // IMUL r, r/m
                const ModRm m = makeModRm(insn);
                const int width = opWidth;
                std::uint32_t source = 0;
                if (!readRm(m, width, source)) {
                    return finish();
                }
                const std::int32_t a = signExtendValue(readRegField(m, width), width);
                const std::int32_t b = signExtendValue(source, width);
                const std::int64_t product = static_cast<std::int64_t>(a) * static_cast<std::int64_t>(b);
                const std::uint32_t result = static_cast<std::uint32_t>(product) & maskForWidth(width);
                const bool overflow = product != static_cast<std::int64_t>(signExtendValue(result, width));
                state_.setFlag(cpu_flags::CF, overflow);
                state_.setFlag(cpu_flags::OF, overflow);
                writeRegField(m, width, result);
                return finish();
            }
            case 0xBC:
            case 0xBD: {  // BSF / BSR r, r/m
                const ModRm m = makeModRm(insn);
                std::uint32_t source = 0;
                if (!readRm(m, opWidth, source)) {
                    return finish();
                }
                source &= maskForWidth(opWidth);
                if (source == 0U) {
                    state_.setFlag(cpu_flags::ZF, true);
                    return finish();
                }
                state_.setFlag(cpu_flags::ZF, false);
                const std::uint32_t index =
                    (second == 0xBCU)
                        ? static_cast<std::uint32_t>(std::countr_zero(source))
                        : (31U - static_cast<std::uint32_t>(std::countl_zero(source)));
                writeRegField(m, opWidth, index);
                return finish();
            }
            case 0xA3:
            case 0xAB:
            case 0xB3:
            case 0xBB: {  // BT / BTS / BTR / BTC r/m, r
                const ModRm m = makeModRm(insn);
                const std::uint32_t bitIndex = readRegField(m, opWidth);
                const std::uint8_t kind = (second == 0xABU) ? 1U : (second == 0xB3U) ? 2U : (second == 0xBBU) ? 3U : 0U;
                (void)bitOp(m, bitIndex, kind);
                return finish();
            }
            case 0xB0:
            case 0xB1: {  // Phase 13: CMPXCHG r/m, r (atomic compare-exchange)
                const ModRm m = makeModRm(insn);
                const int width = (second == 0xB0U) ? kWidthByte : opWidth;
                std::uint32_t dest = 0;
                if (!readRm(m, width, dest)) {
                    return finish();
                }
                dest &= maskForWidth(width);
                const std::uint32_t source = readRegField(m, width) & maskForWidth(width);
                const std::uint32_t accum = (width == kWidthByte)
                                                ? (state_.eax & 0xFFU)
                                                : (width == kWidthWord ? (state_.eax & 0xFFFFU) : state_.eax);
                (void)applyAlu(AluOp::Cmp, accum, dest, width);
                if (accum == dest) {
                    writeRm(m, width, source);
                } else if (width == kWidthByte) {
                    state_.setReg8(0, static_cast<std::uint8_t>(dest));
                } else if (width == kWidthWord) {
                    state_.setReg16(0, static_cast<std::uint16_t>(dest));
                } else {
                    state_.eax = dest;
                }
                return finish();
            }
            case 0xBA: {  // BT/BTS/BTR/BTC r/m, imm8
                const ModRm m = makeModRm(insn);
                if (m.reg < 4U) {
                    fail(ExitReason::InvalidInstruction,
                         "unsupported opcode 0x0F 0xBA /" + std::to_string(m.reg) + " at 0x" + hex32(startEip));
                    return finish();
                }
                (void)bitOp(m, insn.imm & 0xFFU, static_cast<std::uint8_t>(m.reg - 4U));
                return finish();
            }
            case 0xA4:
            case 0xA5:
            case 0xAC:
            case 0xAD: {  // SHLD / SHRD r/m, r, imm8/CL
                const ModRm m = makeModRm(insn);
                const bool shiftLeft = (second == 0xA4U || second == 0xA5U);
                const bool useCl = (second == 0xA5U || second == 0xADU);
                const int width = opWidth;
                const std::uint32_t bits = static_cast<std::uint32_t>(width) * 8U;
                std::uint32_t count = useCl ? (state_.ecx & 0xFFU) : (insn.imm & 0xFFU);
                count &= 0x1FU;
                std::uint32_t dest = 0;
                if (!readRm(m, width, dest)) {
                    return finish();
                }
                std::uint32_t source = readRegField(m, width);
                dest &= maskForWidth(width);
                source &= maskForWidth(width);
                if (count == 0U) {
                    return finish();
                }
                if (count > bits) {
                    count %= bits;
                }
                std::uint32_t result = 0;
                bool cf = false;
                if (shiftLeft) {
                    result = (dest << count) | (source >> (bits - count));
                    cf = ((dest >> (bits - count)) & 1U) != 0U;
                } else {
                    result = (dest >> count) | (source << (bits - count));
                    cf = ((dest >> (count - 1U)) & 1U) != 0U;
                }
                result &= maskForWidth(width);
                state_.setFlag(cpu_flags::CF, cf);
                if (count == 1U) {
                    state_.setFlag(cpu_flags::OF, ((dest ^ result) & signBitForWidth(width)) != 0U);
                }
                state_.setFlag(cpu_flags::ZF, result == 0U);
                state_.setFlag(cpu_flags::SF, (result & signBitForWidth(width)) != 0U);
                state_.setFlag(cpu_flags::PF, (std::popcount(result & 0xFFU) % 2U) == 0U);
                writeRm(m, width, result);
                return finish();
            }
            default:
                fail(ExitReason::UnimplementedOpcode, "unimplemented opcode 0x0F 0x" + hex8(second));
                return finish();
        }
    }

    if (opcode >= 0x70U && opcode <= 0x7FU) {  // Jcc rel8
        if (evalCondition(static_cast<std::uint8_t>(opcode & 0x0FU))) {
            state_.eip += insn.imm;
        }
        return finish();
    }

    if (opcode >= 0x40U && opcode <= 0x4FU) {  // INC/DEC r16/r32
        const std::uint32_t index = static_cast<std::uint32_t>(opcode - 0x40U);
        const std::uint32_t old = (opWidth == kWidthWord) ? state_.reg16(index) : state_.reg(index);
        const bool oldCf = state_.flag(cpu_flags::CF);
        const std::uint32_t result =
            applyAlu(opcode < 0x48U ? AluOp::Add : AluOp::Sub, old, 1U, opWidth);
        state_.setFlag(cpu_flags::CF, oldCf);
        if (opWidth == kWidthWord) {
            state_.setReg16(index, static_cast<std::uint16_t>(result));
        } else {
            state_.reg(index) = result;
        }
        return finish();
    }

    if (opcode >= 0x50U && opcode <= 0x5FU) {  // PUSH/POP r16/r32
        const std::uint32_t index = static_cast<std::uint32_t>(opcode & 7U);
        if (opcode <= 0x57U) {
            const std::uint32_t value = (opWidth == kWidthWord) ? state_.reg16(index) : state_.reg(index);
            pushValue(opWidth, value);
        } else {
            std::uint32_t value = 0;
            if (popValue(opWidth, value)) {
                if (opWidth == kWidthWord) {
                    state_.setReg16(index, static_cast<std::uint16_t>(value));
                } else {
                    state_.reg(index) = value;
                }
            }
        }
        return finish();
    }

    if (opcode >= 0x91U && opcode <= 0x97U) {  // XCHG eAX, r16/r32
        const std::uint32_t index = static_cast<std::uint32_t>(opcode - 0x90U);
        if (opWidth == kWidthWord) {
            const std::uint16_t temp = state_.reg16(0);
            state_.setReg16(0, state_.reg16(index));
            state_.setReg16(index, temp);
        } else {
            const std::uint32_t temp = state_.eax;
            state_.eax = state_.reg(index);
            state_.reg(index) = temp;
        }
        return finish();
    }

    if (opcode >= 0xE0U && opcode <= 0xE3U) {  // LOOPNE / LOOPE / LOOP / JECXZ rel8
        bool take = false;
        if (opcode == 0xE3U) {
            take = (state_.ecx == 0U);
        } else {
            state_.ecx -= 1U;
            const bool zf = state_.flag(cpu_flags::ZF);
            if (opcode == 0xE2U) {
                take = (state_.ecx != 0U);
            } else if (opcode == 0xE1U) {
                take = (state_.ecx != 0U) && zf;
            } else {
                take = (state_.ecx != 0U) && !zf;
            }
        }
        if (take) {
            state_.eip += insn.imm;
        }
        return finish();
    }

    if (opcode <= 0x3DU && (opcode & 7U) <= 5U) {  // ALU group encodings
        const AluOp op = static_cast<AluOp>((opcode >> 3) & 7U);
        const std::uint8_t form = static_cast<std::uint8_t>(opcode & 7U);
        if (form <= 3U) {
            const ModRm m = makeModRm(insn);
            const int width = (form == 0U || form == 2U) ? kWidthByte : opWidth;
            std::uint32_t a = 0;
            std::uint32_t b = 0;
            if (form == 0U || form == 1U) {
                if (!readRm(m, width, a)) {
                    return finish();
                }
                b = readRegField(m, width);
            } else {
                a = readRegField(m, width);
                if (!readRm(m, width, b)) {
                    return finish();
                }
            }
            const std::uint32_t result = applyAlu(op, a, b, width);
            if (op != AluOp::Cmp) {
                if (form == 0U || form == 1U) {
                    writeRm(m, width, result);
                } else {
                    writeRegField(m, width, result);
                }
            }
            return finish();
        }
        const int width = form == 4U ? kWidthByte : opWidth;
        const std::uint32_t a = (width == kWidthByte)
                                    ? (state_.eax & 0xFFU)
                                    : (width == kWidthWord ? (state_.eax & 0xFFFFU) : state_.eax);
        const std::uint32_t b = insn.imm;
        const std::uint32_t result = applyAlu(op, a, b, width);
        if (op == AluOp::Cmp) {
            return finish();
        }
        if (width == kWidthByte) {
            state_.setReg8(0, static_cast<std::uint8_t>(result));
        } else if (width == kWidthWord) {
            state_.setReg16(0, static_cast<std::uint16_t>(result));
        } else {
            state_.eax = result;
        }
        return finish();
    }

    if (opcode >= 0xB0U && opcode <= 0xB7U) {  // MOV r8, imm8
        state_.setReg8(static_cast<std::uint32_t>(opcode - 0xB0U), static_cast<std::uint8_t>(insn.imm));
        return finish();
    }

    if (opcode >= 0xB8U && opcode <= 0xBFU) {  // MOV r16/r32, imm
        const std::uint32_t index = static_cast<std::uint32_t>(opcode - 0xB8U);
        if (opsize16) {
            state_.setReg16(index, static_cast<std::uint16_t>(insn.imm));
        } else {
            state_.reg(index) = insn.imm;
        }
        return finish();
    }

    switch (opcode) {
        case 0x90:  // NOP
            return finish();
        case 0x9E: {  // SAHF: AH -> SF/ZF/AF/PF/CF
            const std::uint8_t ah = state_.reg8(4);
            state_.setFlag(cpu_flags::CF, (ah & 0x01U) != 0U);
            state_.setFlag(cpu_flags::PF, (ah & 0x04U) != 0U);
            state_.setFlag(cpu_flags::AF, (ah & 0x10U) != 0U);
            state_.setFlag(cpu_flags::ZF, (ah & 0x40U) != 0U);
            state_.setFlag(cpu_flags::SF, (ah & 0x80U) != 0U);
            return finish();
        }
        case 0x9F:  // LAHF: SF/ZF/AF/PF/CF -> AH (bit 1 always set)
            state_.setReg8(4, static_cast<std::uint8_t>((state_.eflags & 0xD5U) | 0x02U));
            return finish();
        case 0x9C:  // PUSHF / PUSHFD
            pushValue(opWidth, state_.eflags & maskForWidth(opWidth));
            return finish();
        case 0x9D: {  // POPF / POPFD (privileged bits are masked out)
            std::uint32_t value = 0;
            if (popValue(opWidth, value)) {
                if (opWidth == kWidthWord) {
                    state_.eflags = ((value & 0xFFFFU) & 0x7FD5U) | 0x00000002U;
                } else {
                    state_.eflags = (value & 0x00257FD5U) | 0x00000002U;
                }
            }
            return finish();
        }
        case 0x06:  // PUSH ES
        case 0x0E:  // PUSH CS
        case 0x16:  // PUSH SS
        case 0x1E: {  // PUSH DS
            const std::uint8_t segment =
                (opcode == 0x06U) ? 0U : (opcode == 0x0EU) ? 1U : (opcode == 0x16U) ? 2U : 3U;
            pushValue(opWidth, segmentValue(segment) & maskForWidth(opWidth));
            return finish();
        }
        case 0x07:  // POP ES
        case 0x17:  // POP SS
        case 0x1F: {  // POP DS
            std::uint32_t value = 0;
            if (popValue(opWidth, value)) {
                const std::uint8_t segment = (opcode == 0x07U) ? 0U : (opcode == 0x17U) ? 2U : 3U;
                setSegmentValue(segment, static_cast<std::uint16_t>(value & 0xFFFFU));
            }
            return finish();
        }
        case 0x8C: {  // MOV r/m16/32, Sreg
            const ModRm m = makeModRm(insn);
            if (m.reg > 5U) {
                fail(ExitReason::InvalidInstruction,
                     "unsupported opcode 0x8C /" + std::to_string(m.reg) + " at 0x" + hex32(startEip));
                return finish();
            }
            writeRm(m, opWidth, segmentValue(m.reg) & maskForWidth(opWidth));
            return finish();
        }
        case 0x8E: {  // MOV Sreg, r/m16
            const ModRm m = makeModRm(insn);
            if (m.reg > 5U) {
                fail(ExitReason::InvalidInstruction,
                     "unsupported opcode 0x8E /" + std::to_string(m.reg) + " at 0x" + hex32(startEip));
                return finish();
            }
            std::uint32_t value = 0;
            if (readRm(m, kWidthWord, value)) {
                setSegmentValue(m.reg, static_cast<std::uint16_t>(value & 0xFFFFU));
            }
            return finish();
        }
        case 0xC8: {  // ENTER imm16, imm8
            const std::uint32_t allocSize = insn.imm & 0xFFFFU;
            const std::uint32_t nesting = insn.sib & 0x1FU;
            if (!pushValue(opWidth, state_.reg(5) & maskForWidth(opWidth))) {
                return finish();
            }
            const std::uint32_t frameTemp = state_.esp;
            if (nesting == 0U) {
                if (opWidth == kWidthWord) {
                    state_.setReg16(5, static_cast<std::uint16_t>(frameTemp));
                } else {
                    state_.ebp = frameTemp;
                }
            } else {
                std::uint32_t savedEbp = state_.ebp & maskForWidth(opWidth);
                for (std::uint32_t i = 1; i < nesting; ++i) {
                    if (savedEbp < static_cast<std::uint32_t>(opWidth)) {
                        fail(ExitReason::StackOverflow, "enter: frame chain underflow at 0x" + hex32(startEip));
                        return finish();
                    }
                    savedEbp -= static_cast<std::uint32_t>(opWidth);
                    std::uint32_t value = 0;
                    if (!readMemoryValue(savedEbp, opWidth, value)) {
                        return finish();
                    }
                    if (!pushValue(opWidth, value)) {
                        return finish();
                    }
                }
                if (!pushValue(opWidth, frameTemp & maskForWidth(opWidth))) {
                    return finish();
                }
                if (opWidth == kWidthWord) {
                    state_.setReg16(5, static_cast<std::uint16_t>(frameTemp));
                } else {
                    state_.ebp = frameTemp;
                }
            }
            if (allocSize != 0U) {
                if (state_.esp < allocSize) {
                    fail(ExitReason::StackOverflow, "enter: stack allocation underflow at 0x" + hex32(startEip));
                    return finish();
                }
                const std::uint32_t newEsp = state_.esp - allocSize;
                if (!checkStack(newEsp, allocSize, "enter")) {
                    return finish();
                }
                state_.esp = newEsp;
            }
            return finish();
        }
        case 0xA0: {  // MOV AL, moffs8
            const std::uint32_t address = insn.imm + (fsPrefix ? state_.fsBase : 0U);
            std::uint8_t value = 0;
            if (read8(address, value)) {
                state_.setReg8(0, value);
            }
            return finish();
        }
        case 0xA1: {  // MOV eAX/AX, moffs
            const std::uint32_t address = insn.imm + (fsPrefix ? state_.fsBase : 0U);
            std::uint32_t value = 0;
            if (readMemoryValue(address, opWidth, value)) {
                if (opWidth == kWidthWord) {
                    state_.setReg16(0, static_cast<std::uint16_t>(value));
                } else {
                    state_.eax = value;
                }
            }
            return finish();
        }
        case 0xA2: {  // MOV moffs8, AL
            const std::uint32_t address = insn.imm + (fsPrefix ? state_.fsBase : 0U);
            write8(address, state_.reg8(0));
            return finish();
        }
        case 0xA3: {  // MOV moffs, eAX/AX
            const std::uint32_t address = insn.imm + (fsPrefix ? state_.fsBase : 0U);
            const std::uint32_t value = (opWidth == kWidthWord) ? state_.reg16(0) : state_.eax;
            writeMemoryValue(address, opWidth, value);
            return finish();
        }
        case 0xF4:  // HLT
            return ExitReason::Halted;
        case 0xCC: {  // INT3
            state_.eip = startEip;
            error = "INT3 breakpoint at 0x" + hex32(startEip);
            return ExitReason::Breakpoint;
        }
        case 0xFC:  // CLD
            state_.setFlag(cpu_flags::DF, false);
            return finish();
        case 0xFD:  // STD
            state_.setFlag(cpu_flags::DF, true);
            return finish();
        case 0xF8:  // CLC
            state_.setFlag(cpu_flags::CF, false);
            return finish();
        case 0xF9:  // STC
            state_.setFlag(cpu_flags::CF, true);
            return finish();
        case 0xF5:  // CMC
            state_.setFlag(cpu_flags::CF, !state_.flag(cpu_flags::CF));
            return finish();
        case 0x98: {  // CBW / CWDE
            if (opsize16) {
                state_.setReg16(0, static_cast<std::uint16_t>(
                                       static_cast<std::int16_t>(static_cast<std::int8_t>(state_.eax & 0xFFU))));
            } else {
                state_.eax = static_cast<std::uint32_t>(
                    static_cast<std::int32_t>(static_cast<std::int16_t>(state_.eax & 0xFFFFU)));
            }
            return finish();
        }
        case 0x99: {  // CWD / CDQ
            if (opsize16) {
                state_.setReg16(2, ((state_.eax & 0x8000U) != 0U) ? 0xFFFFU : 0x0000U);
            } else {
                state_.edx = ((state_.eax & 0x80000000U) != 0U) ? 0xFFFFFFFFU : 0x00000000U;
            }
            return finish();
        }
        case 0x60: {  // PUSHAD
            const std::uint32_t originalEsp = state_.esp;
            const std::uint32_t values[8] = {state_.eax, state_.ecx, state_.edx, state_.ebx,
                                             originalEsp, state_.ebp, state_.esi, state_.edi};
            for (int i = 0; i < 8; ++i) {
                if (!pushValue(kWidthDword, values[i])) {
                    break;
                }
            }
            return finish();
        }
        case 0x61: {  // POPAD
            std::uint32_t values[8] = {};
            bool ok = true;
            for (int i = 0; i < 8; ++i) {
                if (!popValue(kWidthDword, values[i])) {
                    ok = false;
                    break;
                }
            }
            if (ok) {
                state_.edi = values[0];
                state_.esi = values[1];
                state_.ebp = values[2];
                // values[3] is the saved ESP and is intentionally discarded.
                state_.ebx = values[4];
                state_.edx = values[5];
                state_.ecx = values[6];
                state_.eax = values[7];
            }
            return finish();
        }
        case 0xC9: {  // LEAVE
            state_.esp = state_.ebp;
            std::uint32_t value = 0;
            if (popValue(kWidthDword, value)) {
                state_.ebp = value;
            }
            return finish();
        }
        case 0xC3: {  // RET
            std::uint32_t address = 0;
            if (popValue(kWidthDword, address)) {
                state_.eip = address;
            }
            return finish();
        }
        case 0xC2: {  // RET imm16
            const std::uint32_t extra = insn.imm & 0xFFFFU;
            std::uint32_t address = 0;
            if (popValue(kWidthDword, address)) {
                state_.eip = address;
                state_.esp += extra;
            }
            return finish();
        }
        case 0xE8: {  // CALL rel32
            const std::uint32_t relative = insn.imm;
            const std::uint32_t next = state_.eip;
            if (pushValue(kWidthDword, next)) {
                state_.eip = next + relative;
            }
            return finish();
        }
        case 0xE9:  // JMP rel32
            state_.eip += insn.imm;
            return finish();
        case 0xEB:  // JMP rel8
            state_.eip += insn.imm;
            return finish();
        case 0x68: {  // PUSH imm16/imm32
            const std::uint32_t value = (opWidth == kWidthWord) ? (insn.imm & 0xFFFFU) : insn.imm;
            pushValue(opWidth, value);
            return finish();
        }
        case 0x6A: {  // PUSH imm8 (sign extended to operand size)
            const std::uint32_t value =
                static_cast<std::uint32_t>(static_cast<std::int32_t>(
                    static_cast<std::int8_t>(insn.imm & 0xFFU))) &
                maskForWidth(opWidth);
            pushValue(opWidth, value);
            return finish();
        }
        case 0x69:
        case 0x6B: {  // IMUL r, r/m, imm
            const ModRm m = makeModRm(insn);
            const int width = opWidth;
            std::uint32_t source = 0;
            if (!readRm(m, width, source)) {
                return finish();
            }
            const std::uint32_t immediate = insn.imm;
            const std::int32_t a = signExtendValue(source, width);
            const std::int32_t b = signExtendValue(immediate, width);
            const std::int64_t product = static_cast<std::int64_t>(a) * static_cast<std::int64_t>(b);
            const std::uint32_t result = static_cast<std::uint32_t>(product) & maskForWidth(width);
            const bool overflow = product != static_cast<std::int64_t>(signExtendValue(result, width));
            state_.setFlag(cpu_flags::CF, overflow);
            state_.setFlag(cpu_flags::OF, overflow);
            writeRegField(m, width, result);
            return finish();
        }
        case 0x80:
        case 0x81:
        case 0x83: {  // Group 1: ALU r/m, imm
            const ModRm m = makeModRm(insn);
            const AluOp alu = static_cast<AluOp>(m.reg);
            const int width = (opcode == 0x80U) ? kWidthByte : opWidth;
            const std::uint32_t immediate = insn.imm;
            std::uint32_t a = 0;
            if (!readRm(m, width, a)) {
                return finish();
            }
            const std::uint32_t result = applyAlu(alu, a, immediate, width);
            if (alu != AluOp::Cmp) {
                writeRm(m, width, result);
            }
            return finish();
        }
        case 0x84:
        case 0x85: {  // TEST r/m, r
            const ModRm m = makeModRm(insn);
            const int width = (opcode == 0x84U) ? kWidthByte : opWidth;
            std::uint32_t a = 0;
            if (!readRm(m, width, a)) {
                return finish();
            }
            const std::uint32_t b = readRegField(m, width);
            setLogicalFlags(a & b, width);
            return finish();
        }
        case 0xA8:
        case 0xA9: {  // TEST AL/eAX, imm
            const int width = (opcode == 0xA8U) ? kWidthByte : opWidth;
            const std::uint32_t a =
                (width == kWidthByte) ? (state_.eax & 0xFFU)
                                      : (width == kWidthWord ? (state_.eax & 0xFFFFU) : state_.eax);
            setLogicalFlags(a & insn.imm, width);
            return finish();
        }
        case 0x86:
        case 0x87: {  // XCHG r/m, r
            const ModRm m = makeModRm(insn);
            const int width = (opcode == 0x86U) ? kWidthByte : opWidth;
            std::uint32_t a = 0;
            if (!readRm(m, width, a)) {
                return finish();
            }
            const std::uint32_t b = readRegField(m, width);
            writeRm(m, width, b);
            writeRegField(m, width, a);
            return finish();
        }
        case 0x88:
        case 0x89:
        case 0x8A:
        case 0x8B: {  // MOV r/m, r and MOV r, r/m
            const ModRm m = makeModRm(insn);
            const int width = (opcode == 0x88U || opcode == 0x8AU) ? kWidthByte : opWidth;
            if (opcode == 0x88U || opcode == 0x89U) {
                const std::uint32_t value = readRegField(m, width);
                writeRm(m, width, value);
            } else {
                std::uint32_t value = 0;
                if (!readRm(m, width, value)) {
                    return finish();
                }
                writeRegField(m, width, value);
            }
            return finish();
        }
        case 0x8D: {  // LEA
            const ModRm m = makeModRm(insn);
            if (!m.isMemory) {
                fail(ExitReason::InvalidInstruction, "LEA with a register operand at 0x" + hex32(startEip));
                return finish();
            }
            // LEA computes the effective offset only; a segment override (FS:)
            // does not contribute its base address.
            const std::uint32_t offsetAddress = m.address - (fsPrefix ? state_.fsBase : 0U);
            writeRegField(m, opWidth, offsetAddress & maskForWidth(opWidth));
            return finish();
        }
        case 0x8F: {  // POP r/m16/r32
            const ModRm m = makeModRm(insn);
            if (m.reg != 0U) {
                fail(ExitReason::InvalidInstruction,
                     "unsupported opcode 0x8F /" + std::to_string(m.reg) + " at 0x" + hex32(startEip));
                return finish();
            }
            std::uint32_t value = 0;
            if (popValue(opWidth, value)) {
                writeRm(m, opWidth, value);
            }
            return finish();
        }
        case 0xA4:
        case 0xA5:
        case 0xA6:
        case 0xA7:
        case 0xAA:
        case 0xAB:
        case 0xAE:
        case 0xAF: {  // MOVS/CMPS/STOS/SCAS
            executeStringOp(opcode, opsize16, rep, repne);
            return finish();
        }
        case 0xD8:
        case 0xD9:
        case 0xDA:
        case 0xDB:
        case 0xDC:
        case 0xDD:
        case 0xDE:
        case 0xDF: {  // x87 FPU
            const ModRm m = makeModRm(insn);
            (void)executeX87(insn, m, startEip);
            return finish();
        }
        case 0xC0:
        case 0xC1:
        case 0xD0:
        case 0xD1:
        case 0xD2:
        case 0xD3: {  // Shift group
            const ModRm m = makeModRm(insn);
            const int width = (opcode == 0xC0U || opcode == 0xD0U || opcode == 0xD2U)
                                  ? kWidthByte
                                  : opWidth;
            std::uint32_t count = 0;
            if (opcode == 0xC0U || opcode == 0xC1U) {
                count = insn.imm & 0xFFU;
            } else if (opcode == 0xD0U || opcode == 0xD1U) {
                count = 1;
            } else {
                count = state_.ecx & 0xFFU;
            }
            if (m.reg == 6U) {
                fail(ExitReason::UnimplementedOpcode,
                     "unimplemented shift opcode 0x" + hex8(opcode) + " /" + std::to_string(m.reg));
                return finish();
            }
            std::uint32_t value = 0;
            if (!readRm(m, width, value)) {
                return finish();
            }
            const std::uint32_t result = shiftValue(m.reg, value, count, width);
            writeRm(m, width, result);
            return finish();
        }
        case 0xC6:
        case 0xC7: {  // MOV r/m, imm
            const ModRm m = makeModRm(insn);
            if (m.reg != 0U) {
                fail(ExitReason::InvalidInstruction,
                     "unsupported opcode 0x" + hex8(opcode) + " /" + std::to_string(m.reg) +
                         " at 0x" + hex32(startEip));
                return finish();
            }
            const int width = (opcode == 0xC6U) ? kWidthByte : opWidth;
            writeRm(m, width, insn.imm);
            return finish();
        }
        case 0xF6:
        case 0xF7: {  // Group 3
            const ModRm m = makeModRm(insn);
            const int width = (opcode == 0xF6U) ? kWidthByte : opWidth;
            std::uint32_t value = 0;
            if (!readRm(m, width, value)) {
                return finish();
            }
            switch (m.reg) {
                case 0:  // TEST r/m, imm
                    setLogicalFlags(value & insn.imm, width);
                    return finish();
                case 2:  // NOT
                    writeRm(m, width, (~value) & maskForWidth(width));
                    return finish();
                case 3: {  // NEG
                    const std::uint32_t result = applyAlu(AluOp::Sub, 0, value, width);
                    writeRm(m, width, result);
                    return finish();
                }
                case 4: {  // MUL (unsigned)
                    if (width == kWidthByte) {
                        const std::uint16_t product =
                            static_cast<std::uint16_t>(static_cast<std::uint8_t>(state_.eax & 0xFFU)) *
                            static_cast<std::uint16_t>(value & 0xFFU);
                        state_.eax = (state_.eax & 0xFFFF0000U) | static_cast<std::uint32_t>(product);
                        const bool overflow = (product >> 8) != 0;
                        state_.setFlag(cpu_flags::CF, overflow);
                        state_.setFlag(cpu_flags::OF, overflow);
                    } else if (width == kWidthWord) {
                        const std::uint32_t product =
                            static_cast<std::uint32_t>(state_.eax & 0xFFFFU) *
                            static_cast<std::uint32_t>(value & 0xFFFFU);
                        state_.eax = (state_.eax & 0xFFFF0000U) | (product & 0xFFFFU);
                        state_.edx = (state_.edx & 0xFFFF0000U) | ((product >> 16) & 0xFFFFU);
                        const bool overflow = (product >> 16) != 0;
                        state_.setFlag(cpu_flags::CF, overflow);
                        state_.setFlag(cpu_flags::OF, overflow);
                    } else {
                        const std::uint64_t product =
                            static_cast<std::uint64_t>(state_.eax) * static_cast<std::uint64_t>(value);
                        state_.eax = static_cast<std::uint32_t>(product);
                        state_.edx = static_cast<std::uint32_t>(product >> 32);
                        const bool overflow = state_.edx != 0;
                        state_.setFlag(cpu_flags::CF, overflow);
                        state_.setFlag(cpu_flags::OF, overflow);
                    }
                    return finish();
                }
                case 5: {  // IMUL r/m (one operand)
                    if (width == kWidthByte) {
                        const std::int16_t product =
                            static_cast<std::int16_t>(static_cast<std::int8_t>(state_.eax & 0xFFU)) *
                            static_cast<std::int16_t>(static_cast<std::int8_t>(value & 0xFFU));
                        state_.eax = (state_.eax & 0xFFFF0000U) |
                                     static_cast<std::uint32_t>(static_cast<std::uint16_t>(product));
                        const bool overflow = static_cast<std::int32_t>(product) !=
                                              signExtendValue(static_cast<std::uint32_t>(product) & 0xFFU, kWidthByte);
                        state_.setFlag(cpu_flags::CF, overflow);
                        state_.setFlag(cpu_flags::OF, overflow);
                    } else if (width == kWidthWord) {
                        const std::int32_t product =
                            static_cast<std::int32_t>(static_cast<std::int16_t>(state_.eax & 0xFFFFU)) *
                            static_cast<std::int32_t>(static_cast<std::int16_t>(value & 0xFFFFU));
                        state_.eax = (state_.eax & 0xFFFF0000U) |
                                     static_cast<std::uint32_t>(static_cast<std::uint16_t>(product & 0xFFFF));
                        state_.edx = (state_.edx & 0xFFFF0000U) |
                                     static_cast<std::uint32_t>(
                                         static_cast<std::uint16_t>((static_cast<std::uint32_t>(product) >> 16) & 0xFFFFU));
                        const bool overflow = product !=
                                              signExtendValue(static_cast<std::uint32_t>(product) & 0xFFFFU, kWidthWord);
                        state_.setFlag(cpu_flags::CF, overflow);
                        state_.setFlag(cpu_flags::OF, overflow);
                    } else {
                        const std::int64_t product =
                            static_cast<std::int64_t>(static_cast<std::int32_t>(state_.eax)) *
                            static_cast<std::int64_t>(static_cast<std::int32_t>(value));
                        state_.eax = static_cast<std::uint32_t>(product);
                        state_.edx = static_cast<std::uint32_t>(static_cast<std::uint64_t>(product) >> 32);
                        const bool overflow = product != static_cast<std::int64_t>(static_cast<std::int32_t>(product));
                        state_.setFlag(cpu_flags::CF, overflow);
                        state_.setFlag(cpu_flags::OF, overflow);
                    }
                    return finish();
                }
                case 6: {  // DIV r/m (unsigned)
                    if (value == 0U) {
                        fail(ExitReason::InvalidInstruction, "divide error: division by zero at 0x" + hex32(startEip));
                        return finish();
                    }
                    if (width == kWidthByte) {
                        const std::uint32_t dividend = state_.eax & 0xFFFFU;
                        const std::uint32_t divisor = value & 0xFFU;
                        const std::uint32_t quotient = dividend / divisor;
                        const std::uint32_t remainder = dividend % divisor;
                        if (quotient > 0xFFU) {
                            fail(ExitReason::InvalidInstruction, "divide error: quotient overflow at 0x" + hex32(startEip));
                            return finish();
                        }
                        state_.eax = (state_.eax & 0xFFFF0000U) | (quotient & 0xFFU) | ((remainder & 0xFFU) << 8);
                    } else if (width == kWidthWord) {
                        const std::uint32_t dividend =
                            (static_cast<std::uint32_t>(state_.edx & 0xFFFFU) << 16) | (state_.eax & 0xFFFFU);
                        const std::uint32_t divisor = value & 0xFFFFU;
                        const std::uint32_t quotient = dividend / divisor;
                        const std::uint32_t remainder = dividend % divisor;
                        if (quotient > 0xFFFFU) {
                            fail(ExitReason::InvalidInstruction, "divide error: quotient overflow at 0x" + hex32(startEip));
                            return finish();
                        }
                        state_.setReg16(0, static_cast<std::uint16_t>(quotient));
                        state_.setReg16(2, static_cast<std::uint16_t>(remainder));
                    } else {
                        const std::uint64_t dividend =
                            (static_cast<std::uint64_t>(state_.edx) << 32) | state_.eax;
                        const std::uint64_t divisor = value;
                        const std::uint64_t quotient = dividend / divisor;
                        const std::uint64_t remainder = dividend % divisor;
                        if (quotient > 0xFFFFFFFFULL) {
                            fail(ExitReason::InvalidInstruction, "divide error: quotient overflow at 0x" + hex32(startEip));
                            return finish();
                        }
                        state_.eax = static_cast<std::uint32_t>(quotient);
                        state_.edx = static_cast<std::uint32_t>(remainder);
                    }
                    return finish();
                }
                case 7: {  // IDIV r/m (signed)
                    if (value == 0U) {
                        fail(ExitReason::InvalidInstruction, "divide error: division by zero at 0x" + hex32(startEip));
                        return finish();
                    }
                    if (width == kWidthByte) {
                        const std::int32_t dividend = signExtendValue(state_.eax & 0xFFFFU, kWidthWord);
                        const std::int32_t divisor = signExtendValue(value & 0xFFU, kWidthByte);
                        const std::int32_t quotient = dividend / divisor;
                        const std::int32_t remainder = dividend % divisor;
                        if (quotient < -128 || quotient > 127) {
                            fail(ExitReason::InvalidInstruction, "divide error: quotient overflow at 0x" + hex32(startEip));
                            return finish();
                        }
                        state_.eax = (state_.eax & 0xFFFF0000U) |
                                     (static_cast<std::uint32_t>(quotient) & 0xFFU) |
                                     ((static_cast<std::uint32_t>(remainder) & 0xFFU) << 8);
                    } else if (width == kWidthWord) {
                        const std::uint32_t dividendRaw =
                            (static_cast<std::uint32_t>(state_.edx & 0xFFFFU) << 16) | (state_.eax & 0xFFFFU);
                        const std::int32_t dividend = signExtendValue(dividendRaw, kWidthDword);
                        const std::int32_t divisor = signExtendValue(value & 0xFFFFU, kWidthWord);
                        const std::int32_t quotient = dividend / divisor;
                        const std::int32_t remainder = dividend % divisor;
                        if (quotient < -32768 || quotient > 32767) {
                            fail(ExitReason::InvalidInstruction, "divide error: quotient overflow at 0x" + hex32(startEip));
                            return finish();
                        }
                        state_.setReg16(0, static_cast<std::uint16_t>(quotient));
                        state_.setReg16(2, static_cast<std::uint16_t>(remainder));
                    } else {
                        const std::uint64_t dividendBits =
                            (static_cast<std::uint64_t>(state_.edx) << 32) | state_.eax;
                        const std::int64_t dividend = static_cast<std::int64_t>(dividendBits);
                        const std::int64_t divisor = static_cast<std::int32_t>(value);
                        if (dividend == std::numeric_limits<std::int64_t>::min() && divisor == -1) {
                            fail(ExitReason::InvalidInstruction, "divide error: quotient overflow at 0x" + hex32(startEip));
                            return finish();
                        }
                        const std::int64_t quotient = dividend / divisor;
                        const std::int64_t remainder = dividend % divisor;
                        if (quotient < std::numeric_limits<std::int32_t>::min() ||
                            quotient > std::numeric_limits<std::int32_t>::max()) {
                            fail(ExitReason::InvalidInstruction, "divide error: quotient overflow at 0x" + hex32(startEip));
                            return finish();
                        }
                        state_.eax = static_cast<std::uint32_t>(static_cast<std::int32_t>(quotient));
                        state_.edx = static_cast<std::uint32_t>(static_cast<std::int32_t>(remainder));
                    }
                    return finish();
                }
                default:
                    fail(ExitReason::UnimplementedOpcode,
                         "unimplemented opcode 0x" + hex8(opcode) + " /" + std::to_string(m.reg));
                    return finish();
            }
        }
        case 0xFE: {  // INC/DEC r/m8
            const ModRm m = makeModRm(insn);
            if (m.reg != 0U && m.reg != 1U) {
                fail(ExitReason::InvalidInstruction,
                     "unsupported opcode 0xFE /" + std::to_string(m.reg) + " at 0x" + hex32(startEip));
                return finish();
            }
            std::uint32_t value = 0;
            if (!readRm(m, kWidthByte, value)) {
                return finish();
            }
            const bool oldCf = state_.flag(cpu_flags::CF);
            const std::uint32_t result =
                applyAlu(m.reg == 0U ? AluOp::Add : AluOp::Sub, value, 1U, kWidthByte);
            state_.setFlag(cpu_flags::CF, oldCf);
            writeRm(m, kWidthByte, result);
            return finish();
        }
        case 0xFF: {  // Group 5: INC/DEC/CALL/JMP/PUSH r/m
            const ModRm m = makeModRm(insn);
            switch (m.reg) {
                case 0:
                case 1: {  // INC/DEC r/m
                    const int width = opWidth;
                    std::uint32_t value = 0;
                    if (!readRm(m, width, value)) {
                        return finish();
                    }
                    const bool oldCf = state_.flag(cpu_flags::CF);
                    const std::uint32_t result =
                        applyAlu(m.reg == 0U ? AluOp::Add : AluOp::Sub, value, 1U, width);
                    state_.setFlag(cpu_flags::CF, oldCf);
                    writeRm(m, width, result);
                    return finish();
                }
                case 2: {  // CALL r/m32
                    std::uint32_t target = 0;
                    if (!readRm(m, kWidthDword, target)) {
                        return finish();
                    }
                    if (pushValue(kWidthDword, state_.eip)) {
                        state_.eip = target;
                    }
                    return finish();
                }
                case 4: {  // JMP r/m32
                    std::uint32_t target = 0;
                    if (!readRm(m, kWidthDword, target)) {
                        return finish();
                    }
                    state_.eip = target;
                    return finish();
                }
                case 6: {  // PUSH r/m
                    std::uint32_t value = 0;
                    if (!readRm(m, opWidth, value)) {
                        return finish();
                    }
                    pushValue(opWidth, value);
                    return finish();
                }
                default:
                    fail(ExitReason::UnimplementedOpcode,
                         "unimplemented opcode 0xFF /" + std::to_string(m.reg) + " at 0x" + hex32(startEip));
                    return finish();
            }
        }
        default:
            fail(ExitReason::UnimplementedOpcode,
                 "unimplemented opcode 0x" + hex8(opcode) + " at 0x" + hex32(startEip));
            return finish();
    }
}

ExitReason X86Interpreter::executeAndUpdateCursor(const DecodedInsn& insn,
                                                  std::uint32_t startEip,
                                                  std::string& error) {
    const ExitReason reason = executeDecoded(insn, startEip, error);
    if (reason != ExitReason::None || failed_) {
        // Stop reading from the cached block after any fault/stop; the next
        // step() performs a fresh lookup at the new EIP.
        cursorSlot_ = kNoSlot;
    }
    return reason;
}

ExitReason X86Interpreter::stepUncached(std::string& error) {
    const std::uint32_t startEip = state_.eip;
    DecodedInsn insn{};
    if (!decodeInstruction(startEip, insn)) {
        // Decoding never modified CpuState::eip, so it still points at the
        // faulting instruction exactly like the historical finish() did.
        error = error_;
        return failReason_;
    }
    if (blockCache_ != nullptr) {
        blockCache_->recordMiss();
    }
    return executeDecoded(insn, startEip, error);
}

ExitReason X86Interpreter::step(std::string& error) {
    failed_ = false;
    failReason_ = ExitReason::None;
    error_.clear();

    if (blockCache_ == nullptr || !blockCacheEnabled_ || !blockCache_->enabled()) {
        cursorSlot_ = kNoSlot;
        return stepUncached(error);
    }

    const std::uint32_t startEip = state_.eip;

    // 1) Continue inside the block that served the previous step (the common
    //    case: sequential instructions of a straight-line block or loop body).
    if (cursorSlot_ != kNoSlot) {
        BasicBlockCache::Slot& s = blockCache_->slot(cursorSlot_);
        if (s.header.valid && s.header.epoch == cursorEpoch_ &&
            state_.eip == cursorNextEip_ && cursorIndex_ < s.header.count) {
            const DecodedInsn insn = s.insns[cursorIndex_];
            const std::uint8_t nextIndex = static_cast<std::uint8_t>(cursorIndex_ + 1U);
            cursorNextEip_ = startEip + insn.length;
            cursorIndex_ = nextIndex;
            if ((insn.flags & insn_flags::Terminator) != 0 || nextIndex >= s.header.count) {
                cursorSlot_ = kNoSlot;
            }
            blockCache_->recordHit();
            return executeAndUpdateCursor(insn, startEip, error);
        }
        cursorSlot_ = kNoSlot;
    }

    // 2) Look up a block that starts exactly at EIP.
    const std::uint32_t slotIndex = BasicBlockCache::slotIndexFor(startEip);
    BasicBlockCache::Slot& s = blockCache_->slot(slotIndex);
    if (s.header.valid && s.header.startEip == startEip) {
        const DecodedInsn insn = s.insns[0];
        cursorEpoch_ = s.header.epoch;
        cursorNextEip_ = startEip + insn.length;
        cursorIndex_ = 1;
        cursorSlot_ = ((insn.flags & insn_flags::Terminator) != 0 || s.header.count <= 1U)
                          ? kNoSlot
                          : slotIndex;
        blockCache_->recordHit();
        return executeAndUpdateCursor(insn, startEip, error);
    }

    // 3) Miss: pre-decode a new basic block starting at EIP and cache it.
    //    Decoding stops before anything that cannot be decoded (so faulty
    //    instructions are always reported by the uncached path), before any
    //    control-flow terminator, and before the kernel trampoline region.
    std::uint16_t count = 0;
    std::uint32_t addr = startEip;
    std::uint32_t endEip = startEip;
    DecodedInsn* built = s.insns;
    while (count < BasicBlockCache::kMaxBlockInstructions) {
        if (addr >= kTrampolineBase) {
            break;
        }
        if (!decodeInstruction(addr, built[count])) {
            break;
        }
        endEip = addr + built[count].length;
        ++count;
        if ((built[count - 1U].flags & insn_flags::Terminator) != 0) {
            break;
        }
        addr = endEip;
    }
    if (count == 0) {
        // The instruction at EIP itself failed to decode: failed_/error_ hold
        // the decoder's report, and CpuState::eip is still the faulting EIP.
        if (blockCache_ != nullptr) {
            blockCache_->recordMiss();
        }
        error = error_;
        return failReason_;
    }
    if (failed_) {
        // A later instruction in the block could not be decoded: discard the
        // speculative error and keep the valid prefix of the block.
        failed_ = false;
        failReason_ = ExitReason::None;
        error_.clear();
    }
    blockCache_->commitBlock(slotIndex, startEip, endEip, count);
    blockCache_->recordMiss();
    const DecodedInsn insn = s.insns[0];
    cursorEpoch_ = s.header.epoch;
    cursorNextEip_ = startEip + insn.length;
    cursorIndex_ = 1;
    cursorSlot_ = ((insn.flags & insn_flags::Terminator) != 0 || count <= 1U) ? kNoSlot : slotIndex;
    return executeAndUpdateCursor(insn, startEip, error);
}

}  // namespace cairn
