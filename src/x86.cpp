#include "cairn/x86.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>

namespace cairn {

namespace {

constexpr int kWidthByte = 1;
constexpr int kWidthWord = 2;
constexpr int kWidthDword = 4;

// A single REP instruction must not be able to monopolise the interpreter.
// Larger counts fail safely with StepLimit instead of looping for minutes on a
// low-end phone; the limit is far above typical phase-2 synthetic programs.
constexpr std::uint32_t kMaxRepIterations = 1048576U;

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

bool X86Interpreter::fetch8(std::uint8_t& out) {
    std::byte byte{};
    if (!memory_.read(state_.eip, std::span<std::byte>(&byte, 1))) {
        fail(ExitReason::MemoryFault, "instruction fetch out of bounds at 0x" + hex32(state_.eip));
        return false;
    }
    out = std::to_integer<std::uint8_t>(byte);
    state_.eip += 1U;
    return true;
}

bool X86Interpreter::fetch16(std::uint16_t& out) {
    std::uint8_t low = 0;
    std::uint8_t high = 0;
    if (!fetch8(low) || !fetch8(high)) {
        return false;
    }
    out = static_cast<std::uint16_t>(static_cast<std::uint16_t>(low) |
                                     static_cast<std::uint16_t>(static_cast<std::uint16_t>(high) << 8));
    return true;
}

bool X86Interpreter::fetch32(std::uint32_t& out) {
    std::uint16_t low = 0;
    std::uint16_t high = 0;
    if (!fetch16(low) || !fetch16(high)) {
        return false;
    }
    out = static_cast<std::uint32_t>(low) | (static_cast<std::uint32_t>(high) << 16);
    return true;
}

bool X86Interpreter::decodeModRm(ModRm& out) {
    std::uint8_t modrm = 0;
    if (!fetch8(modrm)) {
        return false;
    }
    const std::uint8_t mod = static_cast<std::uint8_t>(modrm >> 6);
    out.reg = static_cast<std::uint8_t>((modrm >> 3) & 7U);
    out.rm = static_cast<std::uint8_t>(modrm & 7U);
    if (mod == 3U) {
        out.isMemory = false;
        out.address = 0;
        return true;
    }
    out.isMemory = true;
    std::uint32_t address = 0;
    if (out.rm == 4U) {
        // SIB byte: scale, index, base.
        std::uint8_t sib = 0;
        if (!fetch8(sib)) {
            return false;
        }
        const std::uint8_t scale = static_cast<std::uint8_t>((sib >> 6) & 3U);
        const std::uint8_t index = static_cast<std::uint8_t>((sib >> 3) & 7U);
        const std::uint8_t base = static_cast<std::uint8_t>(sib & 7U);
        if (base == 5U && mod == 0U) {
            if (!fetch32(address)) {
                return false;
            }
        } else {
            address = state_.reg(base);
        }
        if (index != 4U) {
            address += state_.reg(index) << scale;
        }
    } else if (out.rm == 5U && mod == 0U) {
        if (!fetch32(address)) {
            return false;
        }
    } else {
        address = state_.reg(out.rm);
    }
    if (mod == 1U) {
        std::uint8_t disp8 = 0;
        if (!fetch8(disp8)) {
            return false;
        }
        address += static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(disp8)));
    } else if (mod == 2U) {
        std::uint32_t disp32 = 0;
        if (!fetch32(disp32)) {
            return false;
        }
        address += disp32;
    }
    out.address = address;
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
    if (!limits_.hasStackBounds) {
        return true;
    }
    const std::uint64_t end = static_cast<std::uint64_t>(address) + static_cast<std::uint64_t>(length);
    if (address < limits_.stackLow) {
        fail(ExitReason::StackOverflow,
             std::string(what) + ": stack overflow (address 0x" + hex32(address) +
                 " below stack bottom 0x" + hex32(limits_.stackLow) + ", ESP 0x" + hex32(state_.esp) + ")");
        return false;
    }
    if (end > static_cast<std::uint64_t>(limits_.stackHigh)) {
        fail(ExitReason::StackOverflow,
             std::string(what) + ": stack out of bounds (address 0x" + hex32(address) +
                 " above stack top 0x" + hex32(limits_.stackHigh) + ", ESP 0x" + hex32(state_.esp) + ")");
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
    value &= mask;
    count &= 0x1FU;
    if (count == 0) {
        return value;
    }
    bool cf = false;
    bool of = false;
    std::uint32_t result = value;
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

void X86Interpreter::executeAluOpcode(std::uint8_t opcode, bool opsize16) {
    const AluOp op = static_cast<AluOp>((opcode >> 3) & 7U);
    const std::uint8_t form = static_cast<std::uint8_t>(opcode & 7U);
    if (form <= 3U) {
        ModRm m{};
        if (!decodeModRm(m)) {
            return;
        }
        const int width = (form == 0U || form == 2U) ? kWidthByte
                                                       : (opsize16 ? kWidthWord : kWidthDword);
        std::uint32_t a = 0;
        std::uint32_t b = 0;
        if (form == 0U || form == 1U) {
            if (!readRm(m, width, a)) {
                return;
            }
            b = readRegField(m, width);
        } else {
            a = readRegField(m, width);
            if (!readRm(m, width, b)) {
                return;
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
        return;
    }
    const int width = form == 4U ? kWidthByte : (opsize16 ? kWidthWord : kWidthDword);
    const std::uint32_t a = (width == kWidthByte)
                                ? (state_.eax & 0xFFU)
                                : (width == kWidthWord ? (state_.eax & 0xFFFFU) : state_.eax);
    std::uint32_t b = 0;
    if (width == kWidthByte) {
        std::uint8_t immediate = 0;
        if (!fetch8(immediate)) {
            return;
        }
        b = immediate;
    } else if (width == kWidthWord) {
        std::uint16_t immediate = 0;
        if (!fetch16(immediate)) {
            return;
        }
        b = immediate;
    } else {
        if (!fetch32(b)) {
            return;
        }
    }
    const std::uint32_t result = applyAlu(op, a, b, width);
    if (op == AluOp::Cmp) {
        return;
    }
    if (width == kWidthByte) {
        state_.setReg8(0, static_cast<std::uint8_t>(result));
    } else if (width == kWidthWord) {
        state_.setReg16(0, static_cast<std::uint16_t>(result));
    } else {
        state_.eax = result;
    }
}

ExitReason X86Interpreter::executeTwoByteOpcode(bool opsize16) {
    std::uint8_t second = 0;
    if (!fetch8(second)) {
        return ExitReason::None;
    }
    if (second >= 0x80U && second <= 0x8FU) {  // Jcc rel16/rel32
        std::int32_t relative = 0;
        if (opsize16) {
            std::uint16_t rel16 = 0;
            if (!fetch16(rel16)) {
                return ExitReason::None;
            }
            relative = static_cast<std::int16_t>(rel16);
        } else {
            std::uint32_t rel32 = 0;
            if (!fetch32(rel32)) {
                return ExitReason::None;
            }
            relative = static_cast<std::int32_t>(rel32);
        }
        if (evalCondition(static_cast<std::uint8_t>(second & 0x0FU))) {
            state_.eip += static_cast<std::uint32_t>(relative);
        }
        return ExitReason::None;
    }
    switch (second) {
        case 0x1F: {  // multi-byte NOP r/m
            ModRm m{};
            decodeModRm(m);
            return ExitReason::None;
        }
        case 0xB6:
        case 0xB7:
        case 0xBE:
        case 0xBF: {  // MOVZX / MOVSX
            ModRm m{};
            if (!decodeModRm(m)) {
                return ExitReason::None;
            }
            const bool sourceWord = (second == 0xB7U || second == 0xBFU);
            const bool signExtend = (second == 0xBEU || second == 0xBFU);
            const int sourceWidth = sourceWord ? kWidthWord : kWidthByte;
            std::uint32_t value = 0;
            if (!readRm(m, sourceWidth, value)) {
                return ExitReason::None;
            }
            if (signExtend) {
                value = static_cast<std::uint32_t>(signExtendValue(value, sourceWidth));
            }
            writeRegField(m, opsize16 ? kWidthWord : kWidthDword, value);
            return ExitReason::None;
        }
        case 0xAF: {  // IMUL r, r/m
            ModRm m{};
            if (!decodeModRm(m)) {
                return ExitReason::None;
            }
            const int width = opsize16 ? kWidthWord : kWidthDword;
            std::uint32_t source = 0;
            if (!readRm(m, width, source)) {
                return ExitReason::None;
            }
            const std::int32_t a = signExtendValue(readRegField(m, width), width);
            const std::int32_t b = signExtendValue(source, width);
            const std::int64_t product = static_cast<std::int64_t>(a) * static_cast<std::int64_t>(b);
            const std::uint32_t result = static_cast<std::uint32_t>(product) & maskForWidth(width);
            const bool overflow = product != static_cast<std::int64_t>(signExtendValue(result, width));
            state_.setFlag(cpu_flags::CF, overflow);
            state_.setFlag(cpu_flags::OF, overflow);
            writeRegField(m, width, result);
            return ExitReason::None;
        }
        default:
            fail(ExitReason::UnimplementedOpcode,
                 "unimplemented opcode 0x0F 0x" + hex8(second));
            return ExitReason::None;
    }
}

void X86Interpreter::executeGroup3(std::uint8_t opcode, bool opsize16) {
    ModRm m{};
    if (!decodeModRm(m)) {
        return;
    }
    const int width = (opcode == 0xF6U) ? kWidthByte : (opsize16 ? kWidthWord : kWidthDword);
    std::uint32_t value = 0;
    if (!readRm(m, width, value)) {
        return;
    }
    switch (m.reg) {
        case 0: {  // TEST r/m, imm
            std::uint32_t immediate = 0;
            if (width == kWidthByte) {
                std::uint8_t v = 0;
                if (!fetch8(v)) {
                    return;
                }
                immediate = v;
            } else if (width == kWidthWord) {
                std::uint16_t v = 0;
                if (!fetch16(v)) {
                    return;
                }
                immediate = v;
            } else if (!fetch32(immediate)) {
                return;
            }
            setLogicalFlags(value & immediate, width);
            return;
        }
        case 2: {  // NOT
            writeRm(m, width, (~value) & maskForWidth(width));
            return;
        }
        case 3: {  // NEG
            const std::uint32_t result = applyAlu(AluOp::Sub, 0, value, width);
            writeRm(m, width, result);
            return;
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
            return;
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
            return;
        }
        default:
            fail(ExitReason::UnimplementedOpcode,
                 "unimplemented opcode 0x" + hex8(opcode) + " /" + std::to_string(m.reg));
            return;
    }
}

void X86Interpreter::executeShiftGroup(std::uint8_t opcode, bool opsize16) {
    ModRm m{};
    if (!decodeModRm(m)) {
        return;
    }
    const int width = (opcode == 0xC0U || opcode == 0xD0U || opcode == 0xD2U)
                          ? kWidthByte
                          : (opsize16 ? kWidthWord : kWidthDword);
    std::uint32_t count = 0;
    if (opcode == 0xC0U || opcode == 0xC1U) {
        std::uint8_t immediate = 0;
        if (!fetch8(immediate)) {
            return;
        }
        count = immediate;
    } else if (opcode == 0xD0U || opcode == 0xD1U) {
        count = 1;
    } else {
        count = state_.ecx & 0xFFU;
    }
    if (m.reg != 4U && m.reg != 5U && m.reg != 7U) {
        fail(ExitReason::UnimplementedOpcode,
             "unimplemented shift opcode 0x" + hex8(opcode) + " /" + std::to_string(m.reg));
        return;
    }
    std::uint32_t value = 0;
    if (!readRm(m, width, value)) {
        return;
    }
    const std::uint32_t result = shiftValue(m.reg, value, count, width);
    writeRm(m, width, result);
}

void X86Interpreter::executeStringOp(std::uint8_t opcode, bool opsize16, bool rep) {
    const bool isMovs = (opcode == 0xA4U || opcode == 0xA5U);
    const bool isStos = (opcode == 0xAAU || opcode == 0xABU);
    if (!isMovs && !isStos) {
        fail(ExitReason::UnimplementedOpcode, "unimplemented opcode 0x" + hex8(opcode));
        return;
    }
    const int width = (opcode == 0xA4U || opcode == 0xAAU)
                          ? kWidthByte
                          : (opsize16 ? kWidthWord : kWidthDword);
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
        } else {
            const std::uint32_t value = state_.eax & maskForWidth(width);
            if (!writeMemoryValue(state_.edi, width, value)) {
                return;
            }
            state_.edi += static_cast<std::uint32_t>(delta);
        }
        if (rep) {
            state_.ecx -= 1U;
        }
    }
}

ExitReason X86Interpreter::step(std::string& error) {
    failed_ = false;
    failReason_ = ExitReason::None;
    error_.clear();

    const std::uint32_t startEip = state_.eip;
    bool opsize16 = false;
    bool rep = false;
    int prefixCount = 0;
    std::uint8_t opcode = 0;

    while (true) {
        if (!fetch8(opcode)) {
            break;
        }
        if (opcode == 0x66U) {
            opsize16 = true;
        } else if (opcode == 0xF3U || opcode == 0xF2U) {
            rep = true;
        } else if (opcode == 0xF0U || opcode == 0x26U || opcode == 0x2EU || opcode == 0x36U ||
                   opcode == 0x3EU || opcode == 0x64U || opcode == 0x65U) {
            // Lock and segment-override prefixes are accepted and ignored.
        } else if (opcode == 0x67U) {
            fail(ExitReason::UnimplementedOpcode,
                 "address-size prefix 0x67 is not supported at 0x" + hex32(startEip));
            break;
        } else {
            break;
        }
        ++prefixCount;
        if (prefixCount > 8) {
            fail(ExitReason::InvalidInstruction,
                 "instruction has too many prefixes at 0x" + hex32(startEip));
            break;
        }
    }

    auto finish = [this, startEip, &error]() -> ExitReason {
        if (failed_) {
            state_.eip = startEip;
            error = error_;
            return failReason_;
        }
        return ExitReason::None;
    };

    if (failed_) {
        return finish();
    }

    const int opWidth = opsize16 ? kWidthWord : kWidthDword;

    if (opcode == 0x0FU) {
        const ExitReason reason = executeTwoByteOpcode(opsize16);
        if (failed_) {
            return finish();
        }
        return reason;
    }

    if (opcode >= 0x70U && opcode <= 0x7FU) {  // Jcc rel8
        std::uint8_t rel8 = 0;
        if (!fetch8(rel8)) {
            return finish();
        }
        if (evalCondition(static_cast<std::uint8_t>(opcode & 0x0FU))) {
            state_.eip += static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(rel8)));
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

    if (opcode <= 0x3DU && (opcode & 7U) <= 5U) {  // ALU group encodings
        executeAluOpcode(opcode, opsize16);
        return finish();
    }

    if (opcode >= 0xB0U && opcode <= 0xB7U) {  // MOV r8, imm8
        std::uint8_t immediate = 0;
        if (!fetch8(immediate)) {
            return finish();
        }
        state_.setReg8(static_cast<std::uint32_t>(opcode - 0xB0U), immediate);
        return finish();
    }

    if (opcode >= 0xB8U && opcode <= 0xBFU) {  // MOV r16/r32, imm
        const std::uint32_t index = static_cast<std::uint32_t>(opcode - 0xB8U);
        if (opsize16) {
            std::uint16_t immediate = 0;
            if (!fetch16(immediate)) {
                return finish();
            }
            state_.setReg16(index, immediate);
        } else {
            std::uint32_t immediate = 0;
            if (!fetch32(immediate)) {
                return finish();
            }
            state_.reg(index) = immediate;
        }
        return finish();
    }

    switch (opcode) {
        case 0x90:  // NOP
            return finish();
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
            std::uint16_t extra = 0;
            if (!fetch16(extra)) {
                return finish();
            }
            std::uint32_t address = 0;
            if (popValue(kWidthDword, address)) {
                state_.eip = address;
                state_.esp += static_cast<std::uint32_t>(extra);
            }
            return finish();
        }
        case 0xE8: {  // CALL rel32
            std::uint32_t relative = 0;
            if (!fetch32(relative)) {
                return finish();
            }
            const std::uint32_t next = state_.eip;
            if (pushValue(kWidthDword, next)) {
                state_.eip = next + relative;
            }
            return finish();
        }
        case 0xE9: {  // JMP rel32
            std::uint32_t relative = 0;
            if (!fetch32(relative)) {
                return finish();
            }
            state_.eip += relative;
            return finish();
        }
        case 0xEB: {  // JMP rel8
            std::uint8_t rel8 = 0;
            if (!fetch8(rel8)) {
                return finish();
            }
            state_.eip += static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(rel8)));
            return finish();
        }
        case 0x68: {  // PUSH imm16/imm32
            std::uint32_t value = 0;
            if (opWidth == kWidthWord) {
                std::uint16_t v16 = 0;
                if (!fetch16(v16)) {
                    return finish();
                }
                value = v16;
            } else if (!fetch32(value)) {
                return finish();
            }
            pushValue(opWidth, value);
            return finish();
        }
        case 0x6A: {  // PUSH imm8 (sign extended to operand size)
            std::uint8_t imm8 = 0;
            if (!fetch8(imm8)) {
                return finish();
            }
            const std::uint32_t value =
                static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(imm8))) &
                maskForWidth(opWidth);
            pushValue(opWidth, value);
            return finish();
        }
        case 0x69:
        case 0x6B: {  // IMUL r, r/m, imm
            ModRm m{};
            if (!decodeModRm(m)) {
                return finish();
            }
            const int width = opWidth;
            std::uint32_t source = 0;
            if (!readRm(m, width, source)) {
                return finish();
            }
            std::uint32_t immediate = 0;
            if (opcode == 0x69U) {
                if (width == kWidthWord) {
                    std::uint16_t v16 = 0;
                    if (!fetch16(v16)) {
                        return finish();
                    }
                    immediate = v16;
                } else if (!fetch32(immediate)) {
                    return finish();
                }
            } else {
                std::uint8_t imm8 = 0;
                if (!fetch8(imm8)) {
                    return finish();
                }
                immediate = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(imm8)));
            }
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
            ModRm m{};
            if (!decodeModRm(m)) {
                return finish();
            }
            const AluOp alu = static_cast<AluOp>(m.reg);
            const int width = (opcode == 0x80U) ? kWidthByte : opWidth;
            std::uint32_t immediate = 0;
            if (opcode == 0x80U) {
                std::uint8_t v = 0;
                if (!fetch8(v)) {
                    return finish();
                }
                immediate = v;
            } else if (opcode == 0x81U) {
                if (width == kWidthWord) {
                    std::uint16_t v16 = 0;
                    if (!fetch16(v16)) {
                        return finish();
                    }
                    immediate = v16;
                } else if (!fetch32(immediate)) {
                    return finish();
                }
            } else {
                std::uint8_t v = 0;
                if (!fetch8(v)) {
                    return finish();
                }
                immediate = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(v)));
            }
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
            ModRm m{};
            if (!decodeModRm(m)) {
                return finish();
            }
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
            std::uint32_t immediate = 0;
            if (width == kWidthByte) {
                std::uint8_t v = 0;
                if (!fetch8(v)) {
                    return finish();
                }
                immediate = v;
            } else if (width == kWidthWord) {
                std::uint16_t v16 = 0;
                if (!fetch16(v16)) {
                    return finish();
                }
                immediate = v16;
            } else if (!fetch32(immediate)) {
                return finish();
            }
            const std::uint32_t a =
                (width == kWidthByte) ? (state_.eax & 0xFFU)
                                      : (width == kWidthWord ? (state_.eax & 0xFFFFU) : state_.eax);
            setLogicalFlags(a & immediate, width);
            return finish();
        }
        case 0x88:
        case 0x89:
        case 0x8A:
        case 0x8B: {  // MOV r/m, r and MOV r, r/m
            ModRm m{};
            if (!decodeModRm(m)) {
                return finish();
            }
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
            ModRm m{};
            if (!decodeModRm(m)) {
                return finish();
            }
            if (!m.isMemory) {
                fail(ExitReason::InvalidInstruction, "LEA with a register operand at 0x" + hex32(startEip));
                return finish();
            }
            writeRegField(m, opWidth, m.address & maskForWidth(opWidth));
            return finish();
        }
        case 0x8F: {  // POP r/m16/r32
            ModRm m{};
            if (!decodeModRm(m)) {
                return finish();
            }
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
        case 0xAA:
        case 0xAB: {  // MOVS/STOS
            executeStringOp(opcode, opsize16, rep);
            return finish();
        }
        case 0xC0:
        case 0xC1:
        case 0xD0:
        case 0xD1:
        case 0xD2:
        case 0xD3: {  // Shift group
            executeShiftGroup(opcode, opsize16);
            return finish();
        }
        case 0xC6:
        case 0xC7: {  // MOV r/m, imm
            ModRm m{};
            if (!decodeModRm(m)) {
                return finish();
            }
            if (m.reg != 0U) {
                fail(ExitReason::InvalidInstruction,
                     "unsupported opcode 0x" + hex8(opcode) + " /" + std::to_string(m.reg) +
                         " at 0x" + hex32(startEip));
                return finish();
            }
            const int width = (opcode == 0xC6U) ? kWidthByte : opWidth;
            std::uint32_t immediate = 0;
            if (width == kWidthByte) {
                std::uint8_t v = 0;
                if (!fetch8(v)) {
                    return finish();
                }
                immediate = v;
            } else if (width == kWidthWord) {
                std::uint16_t v16 = 0;
                if (!fetch16(v16)) {
                    return finish();
                }
                immediate = v16;
            } else if (!fetch32(immediate)) {
                return finish();
            }
            writeRm(m, width, immediate);
            return finish();
        }
        case 0xF6:
        case 0xF7: {  // Group 3
            executeGroup3(opcode, opsize16);
            return finish();
        }
        case 0xFE: {  // INC/DEC r/m8
            ModRm m{};
            if (!decodeModRm(m)) {
                return finish();
            }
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
            ModRm m{};
            if (!decodeModRm(m)) {
                return finish();
            }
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

}  // namespace cairn
