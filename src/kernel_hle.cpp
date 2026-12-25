#include "cairn/kernel_hle.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

#include "cairn/display.hpp"
#include "cairn/input.hpp"

namespace cairn {

namespace {

constexpr std::uint32_t kStatusSuccess = 0x00000000U;
constexpr std::uint32_t kStatusInvalidParameter = 0xC000000DU;
constexpr std::uint32_t kStatusNoMemory = 0xC0000017U;
constexpr std::uint32_t kDefaultPoolAlignment = 16U;
constexpr std::uint32_t kPageSize = 4096U;

std::string hex32(std::uint32_t value) {
    char buffer[16] = {};
    std::snprintf(buffer, sizeof(buffer), "0x%08X", static_cast<unsigned int>(value));
    return std::string(buffer);
}

std::uint64_t alignUp64(std::uint64_t value, std::uint64_t alignment) {
    return (value + alignment - 1ULL) & ~(alignment - 1ULL);
}

std::uint32_t normalizeAlignment(std::uint32_t alignment) {
    if (alignment == 0) {
        return kPageSize;
    }
    if (alignment < 4U) {
        return 4U;
    }
    if ((alignment & (alignment - 1U)) != 0U) {
        std::uint32_t power = 4U;
        while (power < alignment && power < 0x100000U) {
            power <<= 1U;
        }
        return power;
    }
    if (alignment > 0x100000U) {
        return 0x100000U;
    }
    return alignment;
}

}  // namespace

KernelHle::KernelHle(GuestMemory& memory,
                     CpuState& cpu,
                     std::uint32_t heapBase,
                     std::uint32_t heapLimit,
                     std::size_t maxLogLines)
    : memory_(memory),
      cpu_(cpu),
      maxLogLines_(maxLogLines == 0 ? 1 : maxLogLines),
      heapBase_(heapBase),
      heapLimit_(heapLimit),
      heapBump_(heapBase) {}

bool KernelHle::isTrampolineAddress(std::uint32_t address, std::uint32_t& ordinal) noexcept {
    if (address < kTrampolineBase) {
        return false;
    }
    const std::uint32_t offset = address - kTrampolineBase;
    if ((offset % kTrampolineStride) != 0U) {
        return false;
    }
    const std::uint32_t value = offset / kTrampolineStride;
    if (value == 0U || value >= kMaxKernelOrdinal) {
        return false;
    }
    ordinal = value;
    return true;
}

bool KernelHle::isImplementedOrdinal(std::uint32_t ordinal) noexcept {
    switch (ordinal) {
        case kOrdinalDbgPrint:
        case kOrdinalExAllocatePool:
        case kOrdinalExAllocatePoolWithTag:
        case kOrdinalExFreePool:
        case kOrdinalHalReturnToFirmware:
        case kOrdinalKeInitializeEvent:
        case kOrdinalKeQuerySystemTime:
        case kOrdinalKeSetEvent:
        case kOrdinalKeTickCount:
        case kOrdinalKeWaitForSingleObject:
        case kOrdinalMmAllocateContiguousMemory:
        case kOrdinalMmAllocateContiguousMemoryEx:
        case kOrdinalMmFreeContiguousMemory:
        case kOrdinalNtAllocateVirtualMemory:
        case kOrdinalNtFreeVirtualMemory:
        case kOrdinalRtlInitAnsiString:
        case kOrdinalCairnXidRead:
        case kOrdinalCairnFramePresent:
        case kOrdinalCairnFramePattern:
            return true;
        default:
            return false;
    }
}

bool KernelHle::readU8(std::uint32_t address, std::uint8_t& out) {
    std::byte byte{};
    if (!memory_.read(address, std::span<std::byte>(&byte, 1))) {
        return false;
    }
    out = std::to_integer<std::uint8_t>(byte);
    return true;
}

bool KernelHle::readU16(std::uint32_t address, std::uint16_t& out) {
    std::array<std::byte, 2> bytes{};
    if (!memory_.read(address, std::span<std::byte>(bytes.data(), bytes.size()))) {
        return false;
    }
    out = static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(std::to_integer<std::uint8_t>(bytes[0])) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(std::to_integer<std::uint8_t>(bytes[1])) << 8));
    return true;
}

bool KernelHle::readU32(std::uint32_t address, std::uint32_t& out) {
    std::array<std::byte, 4> bytes{};
    if (!memory_.read(address, std::span<std::byte>(bytes.data(), bytes.size()))) {
        return false;
    }
    out = static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[0])) |
          (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[1])) << 8) |
          (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[2])) << 16) |
          (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[3])) << 24);
    return true;
}

bool KernelHle::writeU8(std::uint32_t address, std::uint8_t value) {
    std::array<std::byte, 1> bytes{static_cast<std::byte>(value)};
    return memory_.write(address, std::span<const std::byte>(bytes.data(), bytes.size()));
}

bool KernelHle::writeU16(std::uint32_t address, std::uint16_t value) {
    std::array<std::byte, 2> bytes{};
    bytes[0] = static_cast<std::byte>(value & 0xFFU);
    bytes[1] = static_cast<std::byte>((value >> 8) & 0xFFU);
    return memory_.write(address, std::span<const std::byte>(bytes.data(), bytes.size()));
}

bool KernelHle::writeU32(std::uint32_t address, std::uint32_t value) {
    std::array<std::byte, 4> bytes{};
    bytes[0] = static_cast<std::byte>(value & 0xFFU);
    bytes[1] = static_cast<std::byte>((value >> 8) & 0xFFU);
    bytes[2] = static_cast<std::byte>((value >> 16) & 0xFFU);
    bytes[3] = static_cast<std::byte>((value >> 24) & 0xFFU);
    return memory_.write(address, std::span<const std::byte>(bytes.data(), bytes.size()));
}

bool KernelHle::writeZeros(std::uint32_t address, std::uint32_t length) {
    if (length == 0) {
        return true;
    }
    if (static_cast<std::uint64_t>(address) + length > 0x100000000ULL) {
        return false;
    }
    const std::array<std::byte, 256> zeros{};
    std::uint32_t written = 0;
    while (written < length) {
        const std::uint32_t chunk = std::min<std::uint32_t>(
            length - written, static_cast<std::uint32_t>(zeros.size()));
        if (!memory_.write(address + written, std::span<const std::byte>(zeros.data(), chunk))) {
            return false;
        }
        written += chunk;
    }
    return true;
}

bool KernelHle::readCString(std::uint32_t address, std::size_t maxLength, std::string& out) {
    out.clear();
    if (address == 0) {
        return false;
    }
    for (std::size_t i = 0; i < maxLength; ++i) {
        const std::uint64_t position = static_cast<std::uint64_t>(address) + i;
        if (position > 0xFFFFFFFFULL) {
            return false;
        }
        std::uint8_t byte = 0;
        if (!readU8(static_cast<std::uint32_t>(position), byte)) {
            return false;
        }
        if (byte == 0) {
            return true;
        }
        out.push_back(static_cast<char>(byte));
    }
    return true;
}

bool KernelHle::argAddress(std::uint32_t esp, std::size_t index, std::uint32_t& address) const {
    const std::uint64_t value = static_cast<std::uint64_t>(esp) + 4ULL + static_cast<std::uint64_t>(index) * 4ULL;
    if (value > 0xFFFFFFFFULL) {
        return false;
    }
    address = static_cast<std::uint32_t>(value);
    return true;
}

bool KernelHle::formatDbgPrint(const std::string& format,
                               std::uint32_t esp,
                               std::string& output,
                               std::string& error) {
    constexpr std::size_t kMaxOutput = 512;
    output.clear();
    error.clear();
    std::size_t argIndex = 1;  // Argument 0 is the format string pointer.
    bool truncated = false;

    auto nextArg = [&](std::uint32_t& value) -> bool {
        std::uint32_t address = 0;
        if (!argAddress(esp, argIndex, address)) {
            error = "DbgPrint: argument address overflow";
            return false;
        }
        ++argIndex;
        if (!readU32(address, value)) {
            error = "DbgPrint: argument read out of bounds at " + hex32(address);
            return false;
        }
        return true;
    };
    auto appendText = [&](const std::string& text) {
        if (truncated) {
            return;
        }
        const std::size_t remaining = output.size() < kMaxOutput ? kMaxOutput - output.size() : 0;
        if (text.size() > remaining) {
            output.append(text, 0, remaining);
            truncated = true;
        } else {
            output += text;
        }
    };

    std::size_t i = 0;
    while (i < format.size() && !truncated) {
        const char ch = format[i++];
        if (ch != '%') {
            appendText(std::string(1, ch));
            continue;
        }
        if (i >= format.size()) {
            appendText("%");
            break;
        }
        if (format[i] == '%') {
            ++i;
            appendText("%");
            continue;
        }
        bool leftAlign = false;
        bool zeroPad = false;
        bool hasWidth = false;
        int width = 0;
        while (i < format.size()) {
            const char flag = format[i];
            if (flag == '-') {
                leftAlign = true;
                ++i;
            } else if (flag == '0' && !hasWidth) {
                zeroPad = true;
                hasWidth = true;
                ++i;
            } else if (flag >= '0' && flag <= '9') {
                hasWidth = true;
                width = width * 10 + (flag - '0');
                if (width > 64) {
                    width = 64;
                }
                ++i;
            } else {
                break;
            }
        }
        while (i < format.size() && (format[i] == 'l' || format[i] == 'h')) {
            ++i;
        }
        if (i >= format.size()) {
            break;
        }
        const char spec = format[i++];
        std::string piece;
        std::uint32_t value = 0;
        char buffer[32] = {};
        switch (spec) {
            case 's': {
                if (!nextArg(value)) {
                    return false;
                }
                if (value == 0) {
                    piece = "(null)";
                } else {
                    std::string text;
                    if (!readCString(value, 256, text)) {
                        error = "DbgPrint: %s string read out of bounds at " + hex32(value);
                        return false;
                    }
                    piece = text;
                }
                break;
            }
            case 'c': {
                if (!nextArg(value)) {
                    return false;
                }
                piece.push_back(static_cast<char>(value & 0xFFU));
                break;
            }
            case 'd':
            case 'i': {
                if (!nextArg(value)) {
                    return false;
                }
                std::snprintf(buffer, sizeof(buffer), "%d", static_cast<int>(static_cast<std::int32_t>(value)));
                piece = buffer;
                break;
            }
            case 'u': {
                if (!nextArg(value)) {
                    return false;
                }
                std::snprintf(buffer, sizeof(buffer), "%u", static_cast<unsigned int>(value));
                piece = buffer;
                break;
            }
            case 'x': {
                if (!nextArg(value)) {
                    return false;
                }
                std::snprintf(buffer, sizeof(buffer), "%x", static_cast<unsigned int>(value));
                piece = buffer;
                break;
            }
            case 'X': {
                if (!nextArg(value)) {
                    return false;
                }
                std::snprintf(buffer, sizeof(buffer), "%X", static_cast<unsigned int>(value));
                piece = buffer;
                break;
            }
            case 'p': {
                if (!nextArg(value)) {
                    return false;
                }
                std::snprintf(buffer, sizeof(buffer), "0x%08X", static_cast<unsigned int>(value));
                piece = buffer;
                break;
            }
            default:
                piece = "%";
                piece.push_back(spec);
                break;
        }
        if (hasWidth && piece.size() < static_cast<std::size_t>(width)) {
            const std::size_t padding = static_cast<std::size_t>(width) - piece.size();
            const char padChar = (zeroPad && !leftAlign) ? '0' : ' ';
            std::string padded;
            if (leftAlign) {
                padded = piece;
                padded.append(padding, ' ');
            } else {
                padded.assign(padding, padChar);
                padded += piece;
            }
            piece = std::move(padded);
        }
        appendText(piece);
    }
    return true;
}

void KernelHle::addLog(const std::string& line) {
    if (logs_.size() >= maxLogLines_) {
        ++droppedLogs_;
        return;
    }
    logs_.push_back(line);
}

void KernelHle::addDbgPrintOutput(const std::string& output) {
    std::size_t start = 0;
    while (start < output.size()) {
        std::size_t end = output.find('\n', start);
        if (end == std::string::npos) {
            end = output.size();
        }
        std::string line = output.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (!line.empty()) {
            addLog(line);
        }
        start = end + 1;
        if (end == output.size()) {
            break;
        }
    }
}

void KernelHle::finishStdCall(std::uint32_t esp,
                              std::uint32_t returnAddress,
                              std::uint32_t popBytes,
                              std::uint32_t returnValue) {
    cpu_.eax = returnValue;
    cpu_.eip = returnAddress;
    cpu_.esp = esp + 4U + popBytes;
}

void KernelHle::zeroHeapBlock(std::uint32_t address, std::uint32_t bytes) {
    if (bytes > 0) {
        writeZeros(address, bytes);
    }
}

std::uint32_t KernelHle::allocateHeap(std::uint32_t bytes,
                                      std::uint32_t alignment,
                                      std::uint32_t lowest,
                                      std::uint32_t highest) {
    if (bytes == 0 || heapBase_ >= heapLimit_) {
        return 0;
    }
    const std::uint32_t align = normalizeAlignment(alignment);
    const std::uint64_t size64 = (static_cast<std::uint64_t>(bytes) + 3ULL) & ~3ULL;
    if (size64 > static_cast<std::uint64_t>(heapLimit_ - heapBase_)) {
        return 0;
    }
    const std::uint32_t size = static_cast<std::uint32_t>(size64);
    const std::uint64_t lo64 = std::max<std::uint64_t>(heapBase_, lowest);
    const std::uint64_t hi64 = std::min<std::uint64_t>(heapLimit_, highest);
    if (lo64 >= hi64) {
        return 0;
    }
    const std::uint32_t lo = static_cast<std::uint32_t>(lo64);
    const std::uint32_t hi = static_cast<std::uint32_t>(hi64);

    for (auto it = freeBlocks_.begin(); it != freeBlocks_.end(); ++it) {
        const std::uint64_t blockStart = it->first;
        const std::uint64_t blockEnd = blockStart + it->second;
        const std::uint64_t start = alignUp64(std::max<std::uint64_t>(blockStart, lo), align);
        if (start >= blockStart && start >= lo && start + size <= blockEnd && start + size <= hi) {
            const std::uint32_t addr = static_cast<std::uint32_t>(start);
            const std::uint64_t before = start - blockStart;
            const std::uint64_t after = blockEnd - (start + size);
            freeBlocks_.erase(it);
            if (before > 0) {
                freeBlocks_[static_cast<std::uint32_t>(blockStart)] = static_cast<std::uint32_t>(before);
            }
            if (after > 0) {
                freeBlocks_[static_cast<std::uint32_t>(start + size)] = static_cast<std::uint32_t>(after);
            }
            allocated_[addr] = size;
            zeroHeapBlock(addr, size);
            return addr;
        }
    }

    const std::uint64_t start = alignUp64(std::max<std::uint64_t>(heapBump_, lo), align);
    if (start + size > hi || start + size > heapLimit_ || start + size > 0xFFFFFFFFULL) {
        return 0;
    }
    const std::uint32_t addr = static_cast<std::uint32_t>(start);
    if (start > heapBump_) {
        freeBlocks_[heapBump_] = static_cast<std::uint32_t>(start - heapBump_);
    }
    heapBump_ = static_cast<std::uint32_t>(start + size);
    allocated_[addr] = size;
    zeroHeapBlock(addr, size);
    return addr;
}

bool KernelHle::allocateHeapFixed(std::uint32_t address, std::uint32_t bytes) {
    if (bytes == 0 || heapBase_ >= heapLimit_ || (address & (kPageSize - 1U)) != 0U) {
        return false;
    }
    const std::uint64_t start = address;
    const std::uint64_t end = start + bytes;
    if (start < heapBase_ || end > heapLimit_) {
        return false;
    }
    for (const auto& entry : allocated_) {
        const std::uint64_t occupiedStart = entry.first;
        const std::uint64_t occupiedEnd = occupiedStart + entry.second;
        if (start < occupiedEnd && occupiedStart < end) {
            return false;
        }
    }
    for (auto it = freeBlocks_.begin(); it != freeBlocks_.end();) {
        const std::uint64_t freeStart = it->first;
        const std::uint64_t freeEnd = freeStart + it->second;
        if (freeEnd <= start || freeStart >= end) {
            ++it;
            continue;
        }
        const std::uint64_t before = (freeStart < start) ? (start - freeStart) : 0;
        const std::uint64_t after = (freeEnd > end) ? (freeEnd - end) : 0;
        it = freeBlocks_.erase(it);
        if (before > 0) {
            freeBlocks_[static_cast<std::uint32_t>(freeStart)] = static_cast<std::uint32_t>(before);
        }
        if (after > 0) {
            freeBlocks_[static_cast<std::uint32_t>(end)] = static_cast<std::uint32_t>(after);
        }
    }
    if (start > heapBump_) {
        freeBlocks_[heapBump_] = static_cast<std::uint32_t>(start - heapBump_);
    }
    if (end > heapBump_) {
        heapBump_ = static_cast<std::uint32_t>(end);
    }
    allocated_[address] = bytes;
    zeroHeapBlock(address, bytes);
    return true;
}

bool KernelHle::freeHeap(std::uint32_t address) {
    auto it = allocated_.find(address);
    if (it == allocated_.end()) {
        return false;
    }
    std::uint64_t blockStart = address;
    std::uint64_t blockEnd = static_cast<std::uint64_t>(address) + it->second;
    allocated_.erase(it);

    for (;;) {
        bool merged = false;
        auto next = freeBlocks_.lower_bound(static_cast<std::uint32_t>(blockStart));
        if (next != freeBlocks_.begin()) {
            auto prev = std::prev(next);
            const std::uint64_t prevEnd = static_cast<std::uint64_t>(prev->first) + prev->second;
            if (prevEnd == blockStart) {
                blockStart = prev->first;
                freeBlocks_.erase(prev);
                merged = true;
            }
        }
        next = freeBlocks_.lower_bound(static_cast<std::uint32_t>(blockStart));
        if (next != freeBlocks_.end() && static_cast<std::uint64_t>(next->first) == blockEnd) {
            blockEnd = static_cast<std::uint64_t>(next->first) + next->second;
            freeBlocks_.erase(next);
            merged = true;
        }
        if (!merged) {
            break;
        }
    }
    if (blockEnd == heapBump_) {
        heapBump_ = static_cast<std::uint32_t>(blockStart);
    } else {
        freeBlocks_[static_cast<std::uint32_t>(blockStart)] = static_cast<std::uint32_t>(blockEnd - blockStart);
    }
    return true;
}

KernelHle::DispatchResult KernelHle::dispatch(std::uint32_t ordinal) {
    DispatchResult result;
    ++kernelCalls_;
    ++tickCount_;

    const std::uint32_t esp = cpu_.esp;
    std::uint32_t returnAddress = 0;
    if (!readU32(esp, returnAddress)) {
        result.exit = ExitReason::MemoryFault;
        result.error = "kernel ordinal " + std::to_string(ordinal) +
                       ": return address read out of bounds at " + hex32(esp);
        return result;
    }

    auto readArg = [&](std::size_t index, std::uint32_t& value) -> bool {
        std::uint32_t address = 0;
        if (!argAddress(esp, index, address) || !readU32(address, value)) {
            result.exit = ExitReason::MemoryFault;
            result.error = "kernel ordinal " + std::to_string(ordinal) + ": argument " +
                           std::to_string(index) + " read out of bounds";
            return false;
        }
        return true;
    };

    if (ordinal == kOrdinalDbgPrint) {
        std::uint32_t formatAddress = 0;
        if (!readArg(0, formatAddress)) {
            return result;
        }
        std::string format;
        if (formatAddress == 0 || !readCString(formatAddress, 1024, format)) {
            result.exit = ExitReason::MemoryFault;
            result.error = "DbgPrint: format string read out of bounds at " + hex32(formatAddress);
            return result;
        }
        std::string output;
        std::string formatError;
        if (!formatDbgPrint(format, esp, output, formatError)) {
            result.exit = ExitReason::MemoryFault;
            result.error = formatError;
            return result;
        }
        addDbgPrintOutput(output);
        // DbgPrint is variadic and uses cdecl: only the return address is popped.
        finishStdCall(esp, returnAddress, 0, static_cast<std::uint32_t>(output.size()));
        return result;
    }

    switch (ordinal) {
        case kOrdinalExAllocatePool: {
            std::uint32_t bytes = 0;
            if (!readArg(0, bytes)) {
                return result;
            }
            const std::uint32_t address = allocateHeap(bytes, kDefaultPoolAlignment, heapBase_, heapLimit_);
            addLog("[HLE] ExAllocatePool(" + std::to_string(bytes) + ") -> " +
                   (address != 0 ? hex32(address) : std::string("NULL")));
            finishStdCall(esp, returnAddress, 4, address);
            return result;
        }
        case kOrdinalExAllocatePoolWithTag: {
            std::uint32_t bytes = 0;
            std::uint32_t tag = 0;
            if (!readArg(0, bytes) || !readArg(1, tag)) {
                return result;
            }
            const std::uint32_t address = allocateHeap(bytes, kDefaultPoolAlignment, heapBase_, heapLimit_);
            addLog("[HLE] ExAllocatePoolWithTag(" + std::to_string(bytes) + ", " + hex32(tag) + ") -> " +
                   (address != 0 ? hex32(address) : std::string("NULL")));
            finishStdCall(esp, returnAddress, 8, address);
            return result;
        }
        case kOrdinalExFreePool: {
            std::uint32_t pointer = 0;
            if (!readArg(0, pointer)) {
                return result;
            }
            const bool freed = freeHeap(pointer);
            addLog(std::string("[HLE] ExFreePool(") + hex32(pointer) + ") -> " +
                   (freed ? "freed" : "ignored unknown pointer"));
            finishStdCall(esp, returnAddress, 4, 0);
            return result;
        }
        case kOrdinalHalReturnToFirmware: {
            std::uint32_t routine = 0;
            if (!readArg(0, routine)) {
                return result;
            }
            addLog("[HLE] HalReturnToFirmware(routine=" + std::to_string(routine) + ")");
            result.exit = ExitReason::Halted;
            result.error.clear();
            return result;
        }
        case kOrdinalKeInitializeEvent: {
            std::uint32_t event = 0;
            std::uint32_t type = 0;
            std::uint32_t state = 0;
            if (!readArg(0, event) || !readArg(1, type) || !readArg(2, state)) {
                return result;
            }
            if (!writeZeros(event, 16)) {
                result.exit = ExitReason::MemoryFault;
                result.error = "KeInitializeEvent: event object out of bounds at " + hex32(event);
                return result;
            }
            events_[event] = (state != 0);
            addLog("[HLE] KeInitializeEvent(" + hex32(event) + ", type=" + std::to_string(type) +
                   ", state=" + std::to_string(state) + ")");
            finishStdCall(esp, returnAddress, 12, 0);
            return result;
        }
        case kOrdinalKeQuerySystemTime: {
            std::uint32_t pointer = 0;
            if (!readArg(0, pointer)) {
                return result;
            }
            systemTime_ += 10000ULL;  // Advance 1 ms (100 ns units) per query.
            const std::uint32_t low = static_cast<std::uint32_t>(systemTime_ & 0xFFFFFFFFULL);
            const std::uint32_t high = static_cast<std::uint32_t>(systemTime_ >> 32);
            if (!writeU32(pointer, low) || !writeU32(pointer + 4U, high)) {
                result.exit = ExitReason::MemoryFault;
                result.error = "KeQuerySystemTime: time pointer out of bounds at " + hex32(pointer);
                return result;
            }
            addLog("[HLE] KeQuerySystemTime(" + hex32(pointer) + ")");
            finishStdCall(esp, returnAddress, 4, 0);
            return result;
        }
        case kOrdinalKeSetEvent: {
            std::uint32_t event = 0;
            std::uint32_t increment = 0;
            std::uint32_t wait = 0;
            if (!readArg(0, event) || !readArg(1, increment) || !readArg(2, wait)) {
                return result;
            }
            auto it = events_.find(event);
            const bool previous = (it != events_.end()) ? it->second : false;
            events_[event] = true;
            addLog("[HLE] KeSetEvent(" + hex32(event) + ", " + std::to_string(increment) + ", " +
                   std::to_string(wait) + ") -> " + (previous ? "1" : "0"));
            finishStdCall(esp, returnAddress, 12, previous ? 1U : 0U);
            return result;
        }
        case kOrdinalKeTickCount: {
            // KeTickCount is a data export (ordinal 156) in xboxkrnl; when an XBE
            // thunk table references it, expose a monotonic callable stub.
            addLog("[HLE] KeTickCount() -> " + std::to_string(tickCount_));
            finishStdCall(esp, returnAddress, 0, static_cast<std::uint32_t>(tickCount_));
            return result;
        }
        case kOrdinalKeWaitForSingleObject: {
            std::uint32_t object = 0;
            std::uint32_t waitReason = 0;
            std::uint32_t waitMode = 0;
            std::uint32_t alertable = 0;
            std::uint32_t timeout = 0;
            if (!readArg(0, object) || !readArg(1, waitReason) || !readArg(2, waitMode) ||
                !readArg(3, alertable) || !readArg(4, timeout)) {
                return result;
            }
            addLog("[HLE] KeWaitForSingleObject(" + hex32(object) + ") -> STATUS_SUCCESS (stub)");
            finishStdCall(esp, returnAddress, 20, kStatusSuccess);
            return result;
        }
        case kOrdinalMmAllocateContiguousMemory: {
            std::uint32_t bytes = 0;
            if (!readArg(0, bytes)) {
                return result;
            }
            const std::uint32_t address = allocateHeap(bytes, kPageSize, heapBase_, heapLimit_);
            addLog("[HLE] MmAllocateContiguousMemory(" + std::to_string(bytes) + ") -> " +
                   (address != 0 ? hex32(address) : std::string("NULL")));
            finishStdCall(esp, returnAddress, 4, address);
            return result;
        }
        case kOrdinalMmAllocateContiguousMemoryEx: {
            std::uint32_t bytes = 0;
            std::uint32_t lowest = 0;
            std::uint32_t highest = 0;
            std::uint32_t alignment = 0;
            std::uint32_t protection = 0;
            if (!readArg(0, bytes) || !readArg(1, lowest) || !readArg(2, highest) ||
                !readArg(3, alignment) || !readArg(4, protection)) {
                return result;
            }
            const std::uint32_t align = (alignment == 0) ? kPageSize : alignment;
            const std::uint32_t high = (highest == 0) ? heapLimit_ : highest;
            const std::uint32_t address = allocateHeap(bytes, align, lowest, high);
            addLog("[HLE] MmAllocateContiguousMemoryEx(" + std::to_string(bytes) + ", align=" +
                   hex32(alignment) + ") -> " + (address != 0 ? hex32(address) : std::string("NULL")));
            finishStdCall(esp, returnAddress, 20, address);
            return result;
        }
        case kOrdinalMmFreeContiguousMemory: {
            std::uint32_t pointer = 0;
            if (!readArg(0, pointer)) {
                return result;
            }
            const bool freed = freeHeap(pointer);
            addLog(std::string("[HLE] MmFreeContiguousMemory(") + hex32(pointer) + ") -> " +
                   (freed ? "freed" : "ignored unknown pointer"));
            finishStdCall(esp, returnAddress, 4, 0);
            return result;
        }
        case kOrdinalNtAllocateVirtualMemory: {
            std::uint32_t basePtr = 0;
            std::uint32_t zeroBits = 0;
            std::uint32_t sizePtr = 0;
            std::uint32_t allocationType = 0;
            std::uint32_t protect = 0;
            if (!readArg(0, basePtr) || !readArg(1, zeroBits) || !readArg(2, sizePtr) ||
                !readArg(3, allocationType) || !readArg(4, protect)) {
                return result;
            }
            (void)zeroBits;
            (void)allocationType;
            (void)protect;
            std::uint32_t requestedBase = 0;
            std::uint32_t requestedSize = 0;
            if (basePtr == 0 || sizePtr == 0 || !readU32(basePtr, requestedBase) ||
                !readU32(sizePtr, requestedSize)) {
                addLog("[HLE] NtAllocateVirtualMemory(base=" + hex32(basePtr) + ") -> invalid parameter");
                finishStdCall(esp, returnAddress, 20, kStatusInvalidParameter);
                return result;
            }
            if (requestedSize == 0) {
                addLog("[HLE] NtAllocateVirtualMemory(size=0) -> invalid parameter");
                finishStdCall(esp, returnAddress, 20, kStatusInvalidParameter);
                return result;
            }
            const std::int32_t signedSize = static_cast<std::int32_t>(requestedSize);
            const std::uint64_t magnitude =
                signedSize < 0 ? static_cast<std::uint64_t>(-static_cast<std::int64_t>(signedSize))
                               : static_cast<std::uint64_t>(requestedSize);
            const std::uint64_t rounded = (magnitude + kPageSize - 1ULL) & ~static_cast<std::uint64_t>(kPageSize - 1ULL);
            if (rounded == 0 || rounded > kGuestRamSize) {
                addLog("[HLE] NtAllocateVirtualMemory(size=" + std::to_string(requestedSize) + ") -> no memory");
                finishStdCall(esp, returnAddress, 20, kStatusNoMemory);
                return result;
            }
            const std::uint32_t size = static_cast<std::uint32_t>(rounded);
            std::uint32_t address = 0;
            if (requestedBase != 0) {
                const std::uint32_t alignedBase = requestedBase & ~(kPageSize - 1U);
                if (allocateHeapFixed(alignedBase, size)) {
                    address = alignedBase;
                }
            } else {
                address = allocateHeap(size, kPageSize, heapBase_, heapLimit_);
            }
            if (address == 0) {
                addLog("[HLE] NtAllocateVirtualMemory(size=" + std::to_string(size) + ") -> no memory");
                finishStdCall(esp, returnAddress, 20, kStatusNoMemory);
                return result;
            }
            if (!writeU32(basePtr, address) || !writeU32(sizePtr, size)) {
                result.exit = ExitReason::MemoryFault;
                result.error = "NtAllocateVirtualMemory: output pointer out of bounds";
                return result;
            }
            addLog("[HLE] NtAllocateVirtualMemory(" + std::to_string(size) + ") -> " + hex32(address));
            finishStdCall(esp, returnAddress, 20, kStatusSuccess);
            return result;
        }
        case kOrdinalNtFreeVirtualMemory: {
            std::uint32_t basePtr = 0;
            std::uint32_t sizePtr = 0;
            std::uint32_t freeType = 0;
            if (!readArg(0, basePtr) || !readArg(1, sizePtr) || !readArg(2, freeType)) {
                return result;
            }
            (void)freeType;
            std::uint32_t baseValue = 0;
            if (basePtr == 0 || !readU32(basePtr, baseValue) || baseValue == 0) {
                finishStdCall(esp, returnAddress, 12, kStatusInvalidParameter);
                return result;
            }
            const bool freed = freeHeap(baseValue);
            if (!writeU32(basePtr, 0) || (sizePtr != 0 && !writeU32(sizePtr, 0))) {
                result.exit = ExitReason::MemoryFault;
                result.error = "NtFreeVirtualMemory: output pointer out of bounds";
                return result;
            }
            const std::uint32_t status = freed ? kStatusSuccess : kStatusInvalidParameter;
            addLog("[HLE] NtFreeVirtualMemory(" + hex32(baseValue) + ") -> " +
                   (freed ? "freed" : "invalid") );
            finishStdCall(esp, returnAddress, 12, status);
            return result;
        }
        case kOrdinalRtlInitAnsiString: {
            std::uint32_t destination = 0;
            std::uint32_t source = 0;
            if (!readArg(0, destination) || !readArg(1, source)) {
                return result;
            }
            std::uint16_t length = 0;
            if (source != 0) {
                for (; length < 0xFFFEU; ++length) {
                    const std::uint64_t position = static_cast<std::uint64_t>(source) + length;
                    if (position > 0xFFFFFFFFULL) {
                        result.exit = ExitReason::MemoryFault;
                        result.error = "RtlInitAnsiString: source string address overflow";
                        return result;
                    }
                    std::uint8_t byte = 0;
                    if (!readU8(static_cast<std::uint32_t>(position), byte)) {
                        result.exit = ExitReason::MemoryFault;
                        result.error = "RtlInitAnsiString: source string out of bounds at " + hex32(source);
                        return result;
                    }
                    if (byte == 0) {
                        break;
                    }
                }
            }
            const std::uint16_t maximum = (source == 0) ? 0U : static_cast<std::uint16_t>(length + 1U);
            if (!writeU16(destination, length) || !writeU16(destination + 2U, maximum) ||
                !writeU32(destination + 4U, source)) {
                result.exit = ExitReason::MemoryFault;
                result.error = "RtlInitAnsiString: destination out of bounds at " + hex32(destination);
                return result;
            }
            addLog("[HLE] RtlInitAnsiString(" + hex32(destination) + ", " + hex32(source) +
                   ") len=" + std::to_string(length));
            finishStdCall(esp, returnAddress, 8, 0);
            return result;
        }
        case kOrdinalCairnXidRead: {
            // Stub XID controller read: writes the current shared gamepad
            // state as 8 little-endian u32 words (buttons, lt, rt, lx, ly,
            // rx, ry, connected) so guest code can consume live input.
            std::uint32_t out = 0;
            if (!readArg(0, out)) {
                return result;
            }
            XboxGamepadState state;
            if (input_ != nullptr) {
                state = input_->getState();
            }
            state.normalize();
            const std::uint32_t words[8] = {
                state.buttons,
                static_cast<std::uint32_t>(state.lt),
                static_cast<std::uint32_t>(state.rt),
                static_cast<std::uint32_t>(state.lx),
                static_cast<std::uint32_t>(state.ly),
                static_cast<std::uint32_t>(state.rx),
                static_cast<std::uint32_t>(state.ry),
                input_ != nullptr ? 1u : 0u,
            };
            for (std::uint32_t i = 0; i < 8; ++i) {
                if (!writeU32(out + i * 4U, words[i])) {
                    result.exit = ExitReason::MemoryFault;
                    result.error = "CairnXidRead: output buffer out of bounds at " + hex32(out);
                    return result;
                }
            }
            addLog("[XID] CairnXidRead(" + hex32(out) + ") -> " +
                   (input_ != nullptr ? gamepadSummary(state) : std::string("no input attached")));
            finishStdCall(esp, returnAddress, 4, input_ != nullptr ? 1u : 0u);
            return result;
        }
        case kOrdinalCairnFramePresent: {
            // Guest framebuffer present: reads w*h ARGB pixels from guest RAM
            // and hands them to the attached Framebuffer (nearest-scaled).
            std::uint32_t pixels = 0;
            std::uint32_t width = 0;
            std::uint32_t height = 0;
            if (!readArg(0, pixels) || !readArg(1, width) || !readArg(2, height)) {
                return result;
            }
            if (framebuffer_ == nullptr) {
                addLog("[FB] CairnFramePresent: no framebuffer attached");
                finishStdCall(esp, returnAddress, 12, 0);
                return result;
            }
            if (pixels == 0 || width == 0 || height == 0 || width > 1920 || height > 1080) {
                addLog("[FB] CairnFramePresent: invalid buffer " + std::to_string(width) + "x" +
                       std::to_string(height));
                finishStdCall(esp, returnAddress, 12, 0);
                return result;
            }
            const std::uint64_t bytes =
                static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) * 4ULL;
            const std::uint64_t end = static_cast<std::uint64_t>(pixels) + bytes;
            if (bytes > memory_.size() || end > memory_.size()) {
                addLog("[FB] CairnFramePresent: guest buffer out of bounds at " + hex32(pixels));
                finishStdCall(esp, returnAddress, 12, 0);
                return result;
            }
            std::vector<std::uint32_t> buffer(static_cast<std::size_t>(width) * height);
            if (!memory_.read(pixels, std::span<std::byte>(
                                            reinterpret_cast<std::byte*>(buffer.data()),
                                            static_cast<std::size_t>(bytes)))) {
                addLog("[FB] CairnFramePresent: guest buffer unreadable at " + hex32(pixels));
                finishStdCall(esp, returnAddress, 12, 0);
                return result;
            }
            framebuffer_->presentGuestBuffer(buffer.data(), width, height);
            ++framePresentCount_;
            if (framePresentCount_ <= 2U || (framePresentCount_ % 60U) == 0U) {
                addLog("[FB] CairnFramePresent(" + std::to_string(width) + "x" +
                       std::to_string(height) + ") #" + std::to_string(framePresentCount_));
            }
            finishStdCall(esp, returnAddress, 12, 1);
            return result;
        }
        case kOrdinalCairnFramePattern: {
            // Guest-requested test pattern: a 320x240 8-bar colour card with a
            // moving marker so the guest framebuffer path can be seen moving
            // without needing NV2A/D3D. frameIndex animates the marker.
            std::uint32_t frameIndex = 0;
            if (!readArg(0, frameIndex)) {
                return result;
            }
            if (framebuffer_ == nullptr) {
                addLog("[FB] CairnFramePattern: no framebuffer attached");
                finishStdCall(esp, returnAddress, 4, 0);
                return result;
            }
            constexpr std::uint32_t kPatternWidth = 320;
            constexpr std::uint32_t kPatternHeight = 240;
            constexpr std::array<std::uint32_t, 8> kBars = {
                0xFFu << 24 | 0xFFu << 16 | 0xFFu << 8 | 0xFFu,  // white
                0xFFu << 24 | 0xFFu << 16 | 0xFFu << 8 | 0x00u,  // yellow
                0xFFu << 24 | 0x00u << 16 | 0xFFu << 8 | 0xFFu,  // cyan
                0xFFu << 24 | 0x00u << 16 | 0xFFu << 8 | 0x00u,  // green
                0xFFu << 24 | 0xFFu << 16 | 0x00u << 8 | 0xFFu,  // magenta
                0xFFu << 24 | 0xFFu << 16 | 0x00u << 8 | 0x00u,  // red
                0xFFu << 24 | 0x00u << 16 | 0x00u << 8 | 0xFFu,  // blue
                0xFFu << 24 | 0x00u << 16 | 0x00u << 8 | 0x00u,  // black
            };
            std::vector<std::uint32_t> pattern(
                static_cast<std::size_t>(kPatternWidth) * kPatternHeight, 0xFF000000u);
            for (std::uint32_t y = 0; y < kPatternHeight; ++y) {
                const std::uint32_t shade = 160U + (y * 95U) / (kPatternHeight - 1U);
                for (std::uint32_t x = 0; x < kPatternWidth; ++x) {
                    const std::uint32_t bar = (x * 8U) / kPatternWidth;
                    const std::uint32_t color = kBars[bar];
                    const std::uint32_t r = (((color >> 16) & 0xFFu) * shade) / 255U;
                    const std::uint32_t g = (((color >> 8) & 0xFFu) * shade) / 255U;
                    const std::uint32_t b = ((color & 0xFFu) * shade) / 255U;
                    pattern[static_cast<std::size_t>(y) * kPatternWidth + x] =
                        0xFF000000u | (r << 16) | (g << 8) | b;
                }
            }
            const std::uint32_t markerX = (frameIndex * 8U) % (kPatternWidth - 24U);
            for (std::uint32_t y = 0; y < 24U; ++y) {
                for (std::uint32_t x = 0; x < 24U; ++x) {
                    pattern[static_cast<std::size_t>(8U + y) * kPatternWidth + markerX + x] =
                        0xFFFFFFFFu;
                }
            }
            framebuffer_->presentGuestBuffer(pattern.data(), kPatternWidth, kPatternHeight);
            ++framePresentCount_;
            ++patternCount_;
            if (patternCount_ == 1U || (patternCount_ % 60U) == 0U) {
                addLog("[FB] CairnFramePattern(frame=" + std::to_string(frameIndex) + ") #" +
                       std::to_string(patternCount_));
            }
            finishStdCall(esp, returnAddress, 4, 1);
            return result;
        }
        default:
            addLog("[HLE] unimplemented ordinal " + std::to_string(ordinal));
            result.exit = ExitReason::UnimplementedKernelCall;
            result.error = "unimplemented kernel ordinal " + std::to_string(ordinal);
            return result;
    }
}

}  // namespace cairn
