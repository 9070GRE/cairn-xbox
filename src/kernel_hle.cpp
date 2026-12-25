#include "cairn/kernel_hle.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>
#include <vector>

#include "cairn/display.hpp"
#include "cairn/input.hpp"
#include "cairn/nv2a.hpp"

namespace cairn {

namespace {

constexpr std::uint32_t kStatusSuccess = 0x00000000U;
constexpr std::uint32_t kStatusInfoLengthMismatch = 0xC0000004U;
constexpr std::uint32_t kStatusAccessViolation = 0xC0000005U;
constexpr std::uint32_t kStatusInvalidHandle = 0xC0000008U;
constexpr std::uint32_t kStatusInvalidParameter = 0xC000000DU;
constexpr std::uint32_t kStatusEndOfFile = 0xC0000011U;
constexpr std::uint32_t kStatusNoMemory = 0xC0000017U;
constexpr std::uint32_t kStatusAccessDenied = 0xC0000022U;
constexpr std::uint32_t kStatusBufferTooSmall = 0xC0000023U;
constexpr std::uint32_t kStatusObjectNameInvalid = 0xC0000033U;
constexpr std::uint32_t kStatusObjectNameNotFound = 0xC0000034U;
constexpr std::uint32_t kStatusObjectNameCollision = 0xC0000035U;
constexpr std::uint32_t kStatusObjectPathNotFound = 0xC000003AU;
constexpr std::uint32_t kStatusSharingViolation = 0xC0000043U;
constexpr std::uint32_t kStatusDiskFull = 0xC000007FU;
constexpr std::uint32_t kStatusFileIsADirectory = 0xC00000BAU;
constexpr std::uint32_t kStatusNotSupported = 0xC00000BBU;
constexpr std::uint32_t kStatusNotADirectory = 0xC0000103U;
constexpr std::uint32_t kStatusBufferOverflow = 0x80000005U;
constexpr std::uint32_t kStatusTimeout = 0x00000102U;
constexpr std::uint32_t kStatusNotImplemented = 0xC0000002U;
constexpr std::uint32_t kStatusUnsuccessful = 0xC0000001U;
constexpr std::uint32_t kDefaultPoolAlignment = 16U;
constexpr std::uint32_t kPageSize = 4096U;

// CreateDisposition values (ntdll FILE_* constants, nxdk xboxkrnl.h).
constexpr std::uint32_t kFileSupersede = 0U;
constexpr std::uint32_t kFileOpen = 1U;
constexpr std::uint32_t kFileCreate = 2U;
constexpr std::uint32_t kFileOpenIf = 3U;
constexpr std::uint32_t kFileOverwrite = 4U;
constexpr std::uint32_t kFileOverwriteIf = 5U;

// IoStatusBlock Information values.
constexpr std::uint32_t kFileOpened = 1U;
constexpr std::uint32_t kFileCreated = 2U;
constexpr std::uint32_t kFileOverwritten = 3U;

// CreateOptions (FILE_* flags from nxdk xboxkrnl.h).
constexpr std::uint32_t kFileDirectoryFile = 0x00000001U;

// DesiredAccess bits.
constexpr std::uint32_t kAccessGenericAll = 0x10000000U;
constexpr std::uint32_t kAccessGenericWrite = 0x40000000U;
constexpr std::uint32_t kAccessWriteBits = 0x00000002U | 0x00000004U | 0x00000010U | 0x00000100U |
                                           0x00010000U | 0x00040000U | 0x00080000U | kAccessGenericWrite |
                                           kAccessGenericAll;

// FILE_INFORMATION_CLASS values (nxdk xboxkrnl.h).
constexpr std::uint32_t kFileBasicInformation = 4U;
constexpr std::uint32_t kFileStandardInformation = 5U;
constexpr std::uint32_t kFileInternalInformation = 6U;
constexpr std::uint32_t kFileEaInformation = 7U;
constexpr std::uint32_t kFileAccessInformation = 8U;
constexpr std::uint32_t kFileNameInformation = 9U;
constexpr std::uint32_t kFilePositionInformation = 14U;
constexpr std::uint32_t kFileModeInformation = 16U;
constexpr std::uint32_t kFileAlignmentInformation = 17U;
constexpr std::uint32_t kFileEndOfFileInformation = 20U;
constexpr std::uint32_t kFileNetworkOpenInformation = 33U;

std::uint32_t ntStatusFromVfs(VfsStatus status) {
    switch (status) {
        case VfsStatus::Ok: return kStatusSuccess;
        case VfsStatus::NotFound: return kStatusObjectNameNotFound;
        case VfsStatus::AlreadyExists: return kStatusObjectNameCollision;
        case VfsStatus::AccessDenied: return kStatusAccessDenied;
        case VfsStatus::InvalidPath: return kStatusObjectNameInvalid;
        case VfsStatus::IsDirectory: return kStatusFileIsADirectory;
        case VfsStatus::NotDirectory: return kStatusNotADirectory;
        case VfsStatus::TooLarge: return kStatusDiskFull;
        case VfsStatus::NoMemory: return kStatusNoMemory;
        case VfsStatus::TooManyHandles: return kStatusNoMemory;
        case VfsStatus::InvalidHandle: return kStatusInvalidHandle;
        case VfsStatus::NotSupported: return kStatusNotSupported;
        case VfsStatus::IoError: return kStatusUnsuccessful;
        default: return kStatusUnsuccessful;
    }
}

std::string hex32(std::uint32_t value);

const char* ntStatusName(std::uint32_t status) {
    switch (status) {
        case kStatusSuccess: return "STATUS_SUCCESS";
        case kStatusTimeout: return "STATUS_TIMEOUT";
        case kStatusUnsuccessful: return "STATUS_UNSUCCESSFUL";
        case kStatusNotImplemented: return "STATUS_NOT_IMPLEMENTED";
        case kStatusInfoLengthMismatch: return "STATUS_INFO_LENGTH_MISMATCH";
        case kStatusAccessViolation: return "STATUS_ACCESS_VIOLATION";
        case kStatusInvalidHandle: return "STATUS_INVALID_HANDLE";
        case kStatusInvalidParameter: return "STATUS_INVALID_PARAMETER";
        case kStatusEndOfFile: return "STATUS_END_OF_FILE";
        case kStatusNoMemory: return "STATUS_NO_MEMORY";
        case kStatusAccessDenied: return "STATUS_ACCESS_DENIED";
        case kStatusBufferTooSmall: return "STATUS_BUFFER_TOO_SMALL";
        case kStatusObjectNameInvalid: return "STATUS_OBJECT_NAME_INVALID";
        case kStatusObjectNameNotFound: return "STATUS_OBJECT_NAME_NOT_FOUND";
        case kStatusObjectNameCollision: return "STATUS_OBJECT_NAME_COLLISION";
        case kStatusObjectPathNotFound: return "STATUS_OBJECT_PATH_NOT_FOUND";
        case kStatusSharingViolation: return "STATUS_SHARING_VIOLATION";
        case kStatusDiskFull: return "STATUS_DISK_FULL";
        case kStatusFileIsADirectory: return "STATUS_FILE_IS_A_DIRECTORY";
        case kStatusNotSupported: return "STATUS_NOT_SUPPORTED";
        case kStatusNotADirectory: return "STATUS_NOT_A_DIRECTORY";
        case kStatusBufferOverflow: return "STATUS_BUFFER_OVERFLOW";
        default: return "NTSTATUS";
    }
}

std::string ntStatusText(std::uint32_t status) {
    const char* name = ntStatusName(status);
    if (std::strcmp(name, "NTSTATUS") == 0) {
        return hex32(status);
    }
    return name;
}

void storeU32LE(std::vector<std::byte>& out, std::size_t offset, std::uint32_t value) {
    if (offset + 4 > out.size()) {
        return;
    }
    out[offset] = static_cast<std::byte>(value & 0xFFU);
    out[offset + 1] = static_cast<std::byte>((value >> 8) & 0xFFU);
    out[offset + 2] = static_cast<std::byte>((value >> 16) & 0xFFU);
    out[offset + 3] = static_cast<std::byte>((value >> 24) & 0xFFU);
}

void storeU64LE(std::vector<std::byte>& out, std::size_t offset, std::uint64_t value) {
    storeU32LE(out, offset, static_cast<std::uint32_t>(value & 0xFFFFFFFFULL));
    storeU32LE(out, offset + 4, static_cast<std::uint32_t>(value >> 32));
}

std::string printableAscii(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (const char raw : text) {
        const unsigned char c = static_cast<unsigned char>(raw);
        out.push_back((c >= 0x20 && c < 0x7F) ? raw : '?');
    }
    return out;
}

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
      heapBump_(heapBase),
      perfEpoch_(std::chrono::steady_clock::now()) {}

void KernelHle::attachVfs(VirtualFileSystem* vfs) {
    vfs_ = vfs;
    if (vfs_ == nullptr) {
        return;
    }
    if (vfs_->discMounted()) {
        addLog("[VFS] mount D:\\ (.xiso read-only, " + std::to_string(vfs_->discFileCount()) + " files)");
        addLog("[VFS] mount T:\\ and U:\\ (in-memory, 16 MiB per-file limit)");
    } else if (!vfs_->discError().empty()) {
        addLog("[VFS] mount D:\\ failed: " + vfs_->discError());
        addLog("[VFS] mount T:\\ and U:\\ (in-memory, 16 MiB per-file limit)");
    }
    // A plain .xbe boot keeps T:\/U:\ available silently until a file call occurs.
}

bool KernelHle::eventState(std::uint32_t eventAddress) const noexcept {
    auto it = events_.find(eventAddress);
    return it != events_.end() && it->second;
}

std::uint64_t KernelHle::performanceCounterNow() {
    // Host steady_clock scaled to the stock Xbox 733.33 MHz time base. The
    // counter is kept strictly increasing so guest code that expects a
    // monotonic QPC (std::chrono::steady_clock) never sees a repeated or
    // backwards value, even for two calls inside the same host tick.
    const auto elapsed = std::chrono::steady_clock::now() - perfEpoch_;
    const auto nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
    std::uint64_t counter = 0;
    if (nanos > 0) {
        const std::uint64_t n = static_cast<std::uint64_t>(nanos);
        const std::uint64_t whole = n / 1000000000ULL;
        const std::uint64_t rem = n % 1000000000ULL;
        counter = whole * kXboxPerformanceFrequency +
                  (rem * kXboxPerformanceFrequency) / 1000000000ULL;
    }
    if (counter <= lastPerformanceCounter_) {
        counter = lastPerformanceCounter_ + 1ULL;
    }
    lastPerformanceCounter_ = counter;
    return counter;
}

void KernelHle::finishStdCall64(std::uint32_t esp,
                                std::uint32_t returnAddress,
                                std::uint32_t popBytes,
                                std::uint64_t returnValue) {
    cpu_.eax = static_cast<std::uint32_t>(returnValue & 0xFFFFFFFFULL);
    cpu_.edx = static_cast<std::uint32_t>(returnValue >> 32);
    cpu_.eip = returnAddress;
    cpu_.esp = esp + 4U + popBytes;
}

bool KernelHle::writeIoStatusBlock(std::uint32_t ioStatusBlock,
                                   std::uint32_t status,
                                   std::uint32_t information) {
    if (ioStatusBlock == 0) {
        return true;  // optional pointer: nothing to write
    }
    return writeU32(ioStatusBlock, status) && writeU32(ioStatusBlock + 4U, information);
}

bool KernelHle::readGuestI64(std::uint32_t address, std::int64_t& out) {
    std::uint32_t low = 0;
    std::uint32_t high = 0;
    if (!readU32(address, low) || !readU32(address + 4U, high)) {
        return false;
    }
    out = static_cast<std::int64_t>((static_cast<std::uint64_t>(high) << 32) | low);
    return true;
}

bool KernelHle::moveGuestMemory(std::uint32_t destination,
                                std::uint32_t source,
                                std::uint32_t length) {
    if (length == 0) {
        return true;
    }
    const std::uint64_t destEnd = static_cast<std::uint64_t>(destination) + length;
    const std::uint64_t srcEnd = static_cast<std::uint64_t>(source) + length;
    if (destEnd > memory_.size() || srcEnd > memory_.size()) {
        return false;
    }
    constexpr std::uint32_t kChunk = 4096U;
    std::array<std::byte, kChunk> buffer{};
    const bool backwards = destination > source && destination < source + length;
    if (!backwards) {
        std::uint32_t copied = 0;
        while (copied < length) {
            const std::uint32_t chunk = std::min<std::uint32_t>(length - copied, kChunk);
            if (!memory_.read(source + copied, std::span<std::byte>(buffer.data(), chunk)) ||
                !memory_.write(destination + copied, std::span<const std::byte>(buffer.data(), chunk))) {
                return false;
            }
            copied += chunk;
        }
        return true;
    }
    std::uint32_t remaining = length;
    while (remaining > 0) {
        const std::uint32_t chunk = std::min<std::uint32_t>(remaining, kChunk);
        const std::uint32_t offset = remaining - chunk;
        if (!memory_.read(source + offset, std::span<std::byte>(buffer.data(), chunk)) ||
            !memory_.write(destination + offset, std::span<const std::byte>(buffer.data(), chunk))) {
            return false;
        }
        remaining = offset;
    }
    return true;
}

// --- Phase 13: SHA-1 for the XcSHAInit/XcSHAUpdate/XcSHAFinal kernel exports ---
// nxdk's rand_s() hashes the 256-byte EEPROM block with these three exports.
// The guest owns a 116-byte opaque context (xboxkrnl.h: "a pointer to a
// 116-byte buffer ... storage for the internal state"). We store our own
// layout inside that buffer:
//   [0..19]   H0..H4, little-endian 32-bit words
//   [20..27]  total message bytes, little-endian 64-bit
//   [28..91]  64-byte partial block buffer
//   [92..115] reserved (zero)
// The layout is private to the HLE pair above, so the guest only ever passes
// the pointer back to us; it never inspects it.
constexpr std::uint32_t kShaContextSize = 116U;

inline std::uint32_t rotl32(std::uint32_t value, unsigned count) noexcept {
    return (value << count) | (value >> (32U - count));
}

void sha1Block(std::uint32_t h[5], const std::uint8_t block[64]) {
    std::uint32_t w[80];
    for (int i = 0; i < 16; ++i) {
        w[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24) |
               (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
               (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
               static_cast<std::uint32_t>(block[i * 4 + 3]);
    }
    for (int i = 16; i < 80; ++i) {
        w[i] = rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }
    std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; ++i) {
        std::uint32_t f = 0;
        std::uint32_t k = 0;
        if (i < 20) {
            f = (b & c) | (~b & d);
            k = 0x5A827999U;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1U;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDCU;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6U;
        }
        const std::uint32_t temp = rotl32(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = rotl32(b, 30);
        b = a;
        a = temp;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
}

void sha1Process(GuestMemory& memory, std::uint32_t address, std::uint8_t digest[20]) {
    std::array<std::uint8_t, kShaContextSize> raw{};
    if (!memory.read(address, std::span<std::byte>(reinterpret_cast<std::byte*>(raw.data()), raw.size()))) {
        for (int i = 0; i < 20; ++i) {
            digest[i] = 0;
        }
        return;
    }
    std::uint32_t h[5];
    for (int i = 0; i < 5; ++i) {
        h[i] = static_cast<std::uint32_t>(raw[i * 4]) |
               (static_cast<std::uint32_t>(raw[i * 4 + 1]) << 8) |
               (static_cast<std::uint32_t>(raw[i * 4 + 2]) << 16) |
               (static_cast<std::uint32_t>(raw[i * 4 + 3]) << 24);
    }
    std::uint64_t originalTotal = 0;
    for (int i = 0; i < 8; ++i) {
        originalTotal |= static_cast<std::uint64_t>(raw[20 + i]) << (8 * i);
    }
    // SHA-1 padding: 0x80, zeros to 56 mod 64, then the 64-bit big-endian bit length.
    std::uint32_t used = static_cast<std::uint32_t>(originalTotal & 63ULL);
    raw[28 + used] = 0x80;
    ++used;
    if (used > 56U) {
        while (used < 64U) {
            raw[28 + used] = 0;
            ++used;
        }
        sha1Block(h, raw.data() + 28);
        used = 0;
    }
    while (used < 56U) {
        raw[28 + used] = 0;
        ++used;
    }
    const std::uint64_t bitLength = originalTotal * 8ULL;
    for (int i = 0; i < 8; ++i) {
        raw[28 + 56 + i] = static_cast<std::uint8_t>((bitLength >> (56 - 8 * i)) & 0xFFU);
    }
    sha1Block(h, raw.data() + 28);
    for (int i = 0; i < 5; ++i) {
        digest[i * 4] = static_cast<std::uint8_t>((h[i] >> 24) & 0xFFU);
        digest[i * 4 + 1] = static_cast<std::uint8_t>((h[i] >> 16) & 0xFFU);
        digest[i * 4 + 2] = static_cast<std::uint8_t>((h[i] >> 8) & 0xFFU);
        digest[i * 4 + 3] = static_cast<std::uint8_t>(h[i] & 0xFFU);
    }
}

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
        case kOrdinalKeDelayExecutionThread:
        case kOrdinalKeInitializeEvent:
        case kOrdinalKeQueryPerformanceCounter:
        case kOrdinalKeQueryPerformanceFrequency:
        case kOrdinalKeQuerySystemTime:
        case kOrdinalKeResetEvent:
        case kOrdinalKeSetEvent:
        case kOrdinalKeTickCount:
        case kOrdinalKeWaitForSingleObject:
        case kOrdinalMmAllocateContiguousMemory:
        case kOrdinalMmClaimGpuInstanceMemory:
        case kOrdinalMmAllocateContiguousMemoryEx:
        case kOrdinalMmFreeContiguousMemory:
        case kOrdinalNtAllocateVirtualMemory:
        case kOrdinalNtClose:
        case kOrdinalNtCreateFile:
        case kOrdinalNtFreeVirtualMemory:
        case kOrdinalNtOpenFile:
        case kOrdinalNtQueryInformationFile:
        case kOrdinalNtReadFile:
        case kOrdinalNtWriteFile:
        case kOrdinalRtlInitAnsiString:
        case kOrdinalRtlMoveMemory:
        case kOrdinalRtlZeroMemory:
        case kOrdinalKeGetCurrentIrql:
        case kOrdinalKeQueryInterruptTime:
        case kOrdinalKeStallExecutionProcessor:
        case kOrdinalKfRaiseIrql:
        case kOrdinalKfLowerIrql:
        case kOrdinalMmGetPhysicalAddress:
        case kOrdinalMmIsAddressValid:
        case kOrdinalMmQueryAllocationSize:
        case kOrdinalNtQueryVirtualMemory:
        case kOrdinalRtlCompareMemory:
        case kOrdinalRtlEqualString:
        case kOrdinalRtlInitUnicodeString:
        case kOrdinalRtlUnicodeStringToAnsiString:
        case kOrdinalKeBugCheck:
        case kOrdinalKeInitializeDpc:
        case kOrdinalKeInitializeTimerEx:
        case kOrdinalKeSetTimer:
        case kOrdinalObReferenceObjectByHandle:
        case kOrdinalObfDereferenceObject:
        case kOrdinalPsCreateSystemThreadEx:
        case kOrdinalPsTerminateSystemThread:
        case kOrdinalRtlAnsiStringToUnicodeString:
        case kOrdinalRtlAppendStringToString:
        case kOrdinalRtlFreeAnsiString:
        case kOrdinalRtlSnprintf:
        case kOrdinalNtCreateMutant:
        case kOrdinalNtReleaseMutant:
        case kOrdinalNtCreateEvent:
        case kOrdinalNtSetEvent:
        case kOrdinalNtClearEvent:
        case kOrdinalNtPulseEvent:
        case kOrdinalNtYieldExecution:
        case kOrdinalNtWaitForSingleObject:
        case kOrdinalNtWaitForSingleObjectEx:
        case kOrdinalNtWaitForMultipleObjectsEx:
        case kOrdinalRtlInitializeCriticalSection:
        case kOrdinalRtlEnterCriticalSection:
        case kOrdinalRtlLeaveCriticalSection:
        case kOrdinalRtlTryEnterCriticalSection:
        case kOrdinalRtlNtStatusToDosError:
        case kOrdinalRtlRaiseException:
        case kOrdinalKeGetCurrentThread:
        case kOrdinalKeSetBasePriorityThread:
        case kOrdinalInterlockedExchange:
        case kOrdinalExQueryNonVolatileSetting:
        case kOrdinalHalGetInterruptVector:
        case kOrdinalHalReadWritePCISpace:
        case kOrdinalHalRegisterShutdownNotification:
        case kOrdinalIoCreateSymbolicLink:
        case kOrdinalIoDeleteSymbolicLink:
        case kOrdinalKeInsertQueueDpc:
        case kOrdinalKeConnectInterrupt:
        case kOrdinalKeInitializeInterrupt:
        case kOrdinalAvGetSavedDataAddress:
        case kOrdinalAvSetSavedDataAddress:
        case kOrdinalAvSendTVEncoderOption:
        case kOrdinalAvSetDisplayMode:
        case kOrdinalMmPersistContiguousMemory:
        case kOrdinalNtCreateSemaphore:
        case kOrdinalNtReleaseSemaphore:
        case kOrdinalNtOpenDirectoryObject:
        case kOrdinalNtOpenSymbolicLinkObject:
        case kOrdinalNtQueryDirectoryObject:
        case kOrdinalNtQueryFullAttributesFile:
        case kOrdinalNtQueryVolumeInformationFile:
        case kOrdinalNtSetInformationFile:
        case kOrdinalXcSHAInit:
        case kOrdinalXcSHAUpdate:
        case kOrdinalXcSHAFinal:
        case kOrdinalXboxHardwareInfo:  // data export (patched by the loader)
        case kOrdinalCairnXidRead:
        case kOrdinalCairnFramePresent:
        case kOrdinalCairnFramePattern:
        case kOrdinalCairnAudioSubmit:
        case kOrdinalCairnAudioTone:
        case kOrdinalCairnInterruptReturn:
        case kOrdinalCairnDpcReturn:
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

// Shared printf-style formatter for variadic kernel exports (DbgPrint and
// RtlSnprintf). firstArgIndex is the stack argument index where the variadic
// arguments start (for DbgPrint arg 0 is the format; for RtlSnprintf arg 0 is
// the destination, arg 1 the size and arg 2 the format, so 3).
bool KernelHle::formatPrintf(const std::string& format,
                             std::uint32_t esp,
                             std::size_t firstArgIndex,
                             std::size_t maxOutput,
                             const char* apiName,
                             std::string& output,
                             std::string& error) {
    output.clear();
    error.clear();
    std::size_t argIndex = firstArgIndex;
    bool truncated = false;

    auto nextArg = [&](std::uint32_t& value) -> bool {
        std::uint32_t address = 0;
        if (!argAddress(esp, argIndex, address)) {
            error = std::string(apiName) + ": argument address overflow";
            return false;
        }
        ++argIndex;
        if (!readU32(address, value)) {
            error = std::string(apiName) + ": argument read out of bounds at " + hex32(address);
            return false;
        }
        return true;
    };
    auto appendText = [&](const std::string& text) {
        if (truncated) {
            return;
        }
        const std::size_t remaining = output.size() < maxOutput ? maxOutput - output.size() : 0;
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
                        error = std::string(apiName) + ": %s string read out of bounds at " + hex32(value);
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
    if (maxLogLines_ == 0U) {
        ++droppedLogs_;
        return;
    }
    // Phase-15: ring semantics — once the cap is reached the OLDEST line is
    // evicted so the session always keeps the newest diagnostics (long runs
    // no longer lose their tail to early IRQ noise and the log never grows
    // past maxLogLines_).
    while (logs_.size() >= maxLogLines_) {
        logs_.erase(logs_.begin());
        ++logFirstSequence_;
        ++droppedLogs_;
    }
    logs_.push_back(line);
}

bool KernelHle::throttleRepeatLog(RepeatLogKind kind) {
    const auto index = static_cast<std::size_t>(kind);
    if (index >= static_cast<std::size_t>(RepeatLogKind::KindCount)) {
        return true;
    }
    ++repeatLogTotals_[index];
    if (repeatLogTotals_[index] <= kRepeatLogFirstVerbatim) {
        return true;  // first few occurrences keep their detailed line
    }
    ++repeatLogPending_[index];
    ++repeatLogPendingTotal_;
    if (repeatLogPendingTotal_ >= kRepeatLogSummaryInterval) {
        std::string summary = "[HLE] GPU IRQ/DPC summary: isr=" +
                              std::to_string(repeatLogPending_[static_cast<std::size_t>(RepeatLogKind::GpuIsr)]) +
                              " dpc=" +
                              std::to_string(repeatLogPending_[static_cast<std::size_t>(RepeatLogKind::GpuDpc)]) +
                              " queued=" +
                              std::to_string(repeatLogPending_[static_cast<std::size_t>(RepeatLogKind::DpcQueued)]) +
                              " pulse=" +
                              std::to_string(repeatLogPending_[static_cast<std::size_t>(RepeatLogKind::EventPulse)]) +
                              " waits=" +
                              std::to_string(repeatLogPending_[static_cast<std::size_t>(RepeatLogKind::EventWaitIdle)]);
        repeatLogPending_.fill(0U);
        repeatLogPendingTotal_ = 0;
        ++repeatSummaries_;
        addLog(summary);
    }
    return false;
}

void KernelHle::flushRepeatLogSummary() {
    if (repeatLogPendingTotal_ == 0U) {
        return;
    }
    std::string summary = "[HLE] GPU IRQ/DPC summary: isr=" +
                          std::to_string(repeatLogPending_[static_cast<std::size_t>(RepeatLogKind::GpuIsr)]) +
                          " dpc=" + std::to_string(repeatLogPending_[static_cast<std::size_t>(RepeatLogKind::GpuDpc)]) +
                          " queued=" +
                          std::to_string(repeatLogPending_[static_cast<std::size_t>(RepeatLogKind::DpcQueued)]) +
                          " pulse=" +
                          std::to_string(repeatLogPending_[static_cast<std::size_t>(RepeatLogKind::EventPulse)]) +
                          " waits=" +
                          std::to_string(repeatLogPending_[static_cast<std::size_t>(RepeatLogKind::EventWaitIdle)]);
    repeatLogPending_.fill(0U);
    repeatLogPendingTotal_ = 0;
    ++repeatSummaries_;
    addLog(summary);
}

std::uint64_t KernelHle::suppressedRepeatLogs() const noexcept {
    std::uint64_t total = 0;
    for (const std::uint64_t count : repeatLogTotals_) {
        if (count > kRepeatLogFirstVerbatim) {
            total += count - kRepeatLogFirstVerbatim;
        }
    }
    return total;
}

// --- Phase-21 hot-path HLE log throttling -----------------------------------

namespace {

const char* hotLogLabel(KernelHle::HotLogKind kind) noexcept {
    switch (kind) {
        case KernelHle::HotLogKind::XidRead: return "[XID] CairnXidRead";
        case KernelHle::HotLogKind::AudioSubmit: return "[AUDIO] CairnAudioSubmit";
        case KernelHle::HotLogKind::AudioTone: return "[AUDIO] CairnAudioTone";
        case KernelHle::HotLogKind::PerfCounter: return "[HLE] KeQueryPerformanceCounter";
        case KernelHle::HotLogKind::InterruptTime: return "[HLE] KeQueryInterruptTime";
        case KernelHle::HotLogKind::StallExecution: return "[HLE] KeStallExecutionProcessor";
        case KernelHle::HotLogKind::DelayThread: return "[HLE] KeDelayExecutionThread";
        case KernelHle::HotLogKind::WaitSingleEx: return "[HLE] NtWaitForSingleObjectEx";
        case KernelHle::HotLogKind::WaitMultipleEx: return "[HLE] NtWaitForMultipleObjectsEx";
        default: return "[HLE] hot log";
    }
}

}  // namespace

std::uint32_t KernelHle::hotLogSummaryInterval(HotLogKind kind) noexcept {
    switch (kind) {
        case HotLogKind::XidRead:
            // The Input Demo polls XID every ~100 guest steps (~19k calls per
            // host second); one summary per 4096 folded calls keeps 10,000
            // polls at 3 verbatim + 2 summary lines.
            return 4096U;
        case HotLogKind::AudioSubmit:
        case HotLogKind::AudioTone:
            return 60U;  // a 60 Hz audio feeder folds one line per second
        default:
            return 256U;
    }
}

bool KernelHle::throttleHotLog(HotLogKind kind) {
    const auto index = static_cast<std::size_t>(kind);
    if (index >= static_cast<std::size_t>(HotLogKind::KindCount)) {
        return true;
    }
    ++hotLogTotals_[index];
    if (hotLogTotals_[index] <= kHotLogFirstVerbatim) {
        return true;  // first few calls keep their detailed line
    }
    ++hotLogPending_[index];
    if (hotLogPending_[index] >= hotLogSummaryInterval(kind)) {
        addLog(std::string(hotLogLabel(kind)) + " summary: " +
               std::to_string(hotLogPending_[index]) + " calls folded");
        hotLogPending_[index] = 0;
        ++hotLogSummaries_;
    }
    return false;
}

void KernelHle::flushHotLogSummaries() {
    for (std::size_t i = 0; i < static_cast<std::size_t>(HotLogKind::KindCount); ++i) {
        if (hotLogPending_[i] == 0U) {
            continue;
        }
        const auto kind = static_cast<HotLogKind>(i);
        addLog(std::string(hotLogLabel(kind)) + " summary: " +
               std::to_string(hotLogPending_[i]) + " calls folded");
        hotLogPending_[i] = 0;
        ++hotLogSummaries_;
    }
}

std::uint64_t KernelHle::suppressedHotLogs() const noexcept {
    std::uint64_t total = 0;
    for (const std::uint64_t count : hotLogTotals_) {
        if (count > kHotLogFirstVerbatim) {
            total += count - kHotLogFirstVerbatim;
        }
    }
    return total;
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

std::uint32_t KernelHle::createFileCore(bool openOnly,
                                        std::uint32_t fileHandlePtr,
                                        std::uint32_t desiredAccess,
                                        std::uint32_t objectAttributes,
                                        std::uint32_t ioStatusBlock,
                                        std::uint32_t shareAccess,
                                        std::uint32_t createDisposition,
                                        std::uint32_t createOptions,
                                        DispatchResult& result) {
    const char* api = openOnly ? "NtOpenFile" : "NtCreateFile";
    (void)shareAccess;

    auto fail = [&](std::uint32_t status, const std::string& path, const std::string& detail) {
        addLog(std::string("[FILE] ") + api + "(\"" + printableAscii(path) + "\") -> " +
               ntStatusText(status) + " (" + detail + ")");
        if (fileHandlePtr != 0 && !writeU32(fileHandlePtr, 0)) {
            result.exit = ExitReason::MemoryFault;
            result.error = std::string(api) + ": FileHandle pointer out of bounds at " + hex32(fileHandlePtr);
            return kStatusAccessViolation;
        }
        if (!writeIoStatusBlock(ioStatusBlock, status, 0)) {
            result.exit = ExitReason::MemoryFault;
            result.error = std::string(api) + ": IoStatusBlock out of bounds at " + hex32(ioStatusBlock);
            return kStatusAccessViolation;
        }
        return status;
    };

    if (vfs_ == nullptr) {
        return fail(kStatusNotSupported, "", "no VFS attached");
    }
    if (objectAttributes == 0) {
        return fail(kStatusInvalidParameter, "", "ObjectAttributes is NULL");
    }
    std::uint32_t rootDirectory = 0;
    std::uint32_t objectNamePtr = 0;
    std::uint32_t attributes = 0;
    if (!readU32(objectAttributes, rootDirectory) || !readU32(objectAttributes + 4U, objectNamePtr) ||
        !readU32(objectAttributes + 8U, attributes)) {
        result.exit = ExitReason::MemoryFault;
        result.error = std::string(api) + ": ObjectAttributes out of bounds at " + hex32(objectAttributes);
        return kStatusAccessViolation;
    }
    (void)rootDirectory;  // relative opens use a fully qualified drive path here
    (void)attributes;
    if (objectNamePtr == 0) {
        return fail(kStatusInvalidParameter, "", "ObjectName is NULL");
    }
    std::uint16_t nameLength = 0;
    std::uint16_t maximumLength = 0;
    std::uint32_t nameBuffer = 0;
    if (!readU16(objectNamePtr, nameLength) || !readU16(objectNamePtr + 2U, maximumLength) ||
        !readU32(objectNamePtr + 4U, nameBuffer)) {
        result.exit = ExitReason::MemoryFault;
        result.error = std::string(api) + ": ANSI_STRING out of bounds at " + hex32(objectNamePtr);
        return kStatusAccessViolation;
    }
    (void)maximumLength;
    if (nameLength == 0 || nameLength > 520 || nameBuffer == 0) {
        return fail(kStatusObjectNameInvalid, "", "empty or oversized ObjectName");
    }
    std::vector<std::byte> nameBytes(nameLength);
    if (!memory_.read(nameBuffer, std::span<std::byte>(nameBytes.data(), nameBytes.size()))) {
        result.exit = ExitReason::MemoryFault;
        result.error = std::string(api) + ": ObjectName buffer out of bounds at " + hex32(nameBuffer);
        return kStatusAccessViolation;
    }
    std::string rawPath;
    rawPath.reserve(nameLength);
    for (const std::byte byte : nameBytes) {
        const char c = static_cast<char>(std::to_integer<std::uint8_t>(byte));
        if (c == '\0') {
            break;
        }
        rawPath.push_back(c);
    }

    const std::uint32_t disposition = openOnly ? kFileOpen : createDisposition;
    if (disposition > kFileOverwriteIf) {
        return fail(kStatusInvalidParameter, rawPath, "invalid CreateDisposition " + std::to_string(createDisposition));
    }
    if ((createOptions & kFileDirectoryFile) != 0) {
        return fail(kStatusNotSupported, rawPath, "directory handles are not implemented yet");
    }

    VfsOpenOptions options;
    options.read = true;
    switch (disposition) {
        case kFileSupersede:
            options.create = true;
            options.truncate = true;
            options.write = true;
            break;
        case kFileOpen:
            break;
        case kFileCreate:
            options.create = true;
            options.createNew = true;
            options.write = true;
            break;
        case kFileOpenIf:
            options.create = true;
            options.write = true;
            break;
        case kFileOverwrite:
            options.truncate = true;
            options.write = true;
            break;
        case kFileOverwriteIf:
            options.create = true;
            options.truncate = true;
            options.write = true;
            break;
        default:
            return fail(kStatusInvalidParameter, rawPath,
                        "invalid CreateDisposition " + std::to_string(createDisposition));
    }
    if ((desiredAccess & kAccessWriteBits) != 0) {
        options.write = true;
    }

    const VfsPath normalized = normalizeXboxPath(rawPath);
    if (!normalized.valid) {
        return fail(kStatusObjectNameInvalid, rawPath, "invalid path");
    }
    const VfsOpenResult opened = vfs_->open(rawPath, options);
    if (opened.status != VfsStatus::Ok) {
        return fail(ntStatusFromVfs(opened.status), rawPath,
                    std::string("vfs ") + vfsStatusToString(opened.status));
    }
    if (fileHandlePtr == 0) {
        (void)vfs_->close(opened.handle);
        return fail(kStatusInvalidParameter, rawPath, "FileHandle is NULL");
    }
    if (!writeU32(fileHandlePtr, opened.handle)) {
        (void)vfs_->close(opened.handle);
        result.exit = ExitReason::MemoryFault;
        result.error = std::string(api) + ": FileHandle pointer out of bounds at " + hex32(fileHandlePtr);
        return kStatusAccessViolation;
    }
    const std::uint32_t information =
        opened.created ? kFileCreated : (opened.truncated ? kFileOverwritten : kFileOpened);
    if (!writeIoStatusBlock(ioStatusBlock, kStatusSuccess, information)) {
        result.exit = ExitReason::MemoryFault;
        result.error = std::string(api) + ": IoStatusBlock out of bounds at " + hex32(ioStatusBlock);
        return kStatusAccessViolation;
    }
    addLog(std::string("[FILE] ") + api + "(\"" + printableAscii(rawPath) + "\", access=" +
           hex32(desiredAccess) + (openOnly ? std::string() : ", disp=" + std::to_string(createDisposition)) +
           ", opts=" + hex32(createOptions) + ") -> handle " + hex32(opened.handle) + " " +
           ntStatusText(kStatusSuccess) + " (" +
           (information == kFileCreated ? "FILE_CREATED" : (information == kFileOverwritten ? "FILE_OVERWRITTEN" : "FILE_OPENED")) +
           ")");
    return kStatusSuccess;
}

std::uint32_t KernelHle::queryInformationFileCore(std::uint32_t handle,
                                                  std::uint32_t ioStatusBlock,
                                                  std::uint32_t fileInformation,
                                                  std::uint32_t length,
                                                  std::uint32_t informationClass,
                                                  DispatchResult& result) {
    auto finish = [&](std::uint32_t status,
                      const std::vector<std::byte>& data,
                      const char* className) -> std::uint32_t {
        std::uint32_t written = 0;
        if ((status == kStatusSuccess || status == kStatusBufferOverflow) && !data.empty()) {
            if (fileInformation == 0 ||
                !memory_.write(fileInformation, std::span<const std::byte>(data.data(), data.size()))) {
                result.exit = ExitReason::MemoryFault;
                result.error = "NtQueryInformationFile: FileInformation out of bounds at " + hex32(fileInformation);
                return kStatusAccessViolation;
            }
            written = static_cast<std::uint32_t>(data.size());
        }
        if (!writeIoStatusBlock(ioStatusBlock, status, written)) {
            result.exit = ExitReason::MemoryFault;
            result.error = "NtQueryInformationFile: IoStatusBlock out of bounds at " + hex32(ioStatusBlock);
            return kStatusAccessViolation;
        }
        addLog("[FILE] NtQueryInformationFile(" + hex32(handle) + ", class=" +
               std::to_string(informationClass) + " " + className + ", length=" + std::to_string(length) +
               ") -> " + ntStatusText(status) + " info=" + std::to_string(written));
        return status;
    };

    if (vfs_ == nullptr) {
        return finish(kStatusNotSupported, {}, "NoVfs");
    }
    VfsFileInfo info;
    if (!vfs_->isOpen(handle) || !vfs_->infoOfHandle(handle, info)) {
        return finish(kStatusInvalidHandle, {}, "InvalidHandle");
    }
    std::uint64_t size = 0;
    std::uint64_t position = 0;
    (void)vfs_->sizeOf(handle, size);
    (void)vfs_->positionOf(handle, position);
    const std::uint32_t fileAttributes = info.readOnly ? 0x21U : 0x20U;  // READONLY|ARCHIVE or ARCHIVE
    const std::uint64_t allocationSize = (size + kPageSize - 1ULL) & ~static_cast<std::uint64_t>(kPageSize - 1ULL);

    std::vector<std::byte> data;
    const char* className = "Unknown";
    std::uint32_t overflowStatus = kStatusSuccess;
    switch (informationClass) {
        case kFileBasicInformation: {
            className = "FileBasicInformation";
            data.assign(40, std::byte{0});
            for (std::size_t i = 0; i < 4; ++i) {
                storeU64LE(data, i * 8U, systemTime_);
            }
            storeU32LE(data, 32, fileAttributes);
            break;
        }
        case kFileStandardInformation: {
            className = "FileStandardInformation";
            data.assign(24, std::byte{0});
            storeU64LE(data, 0, allocationSize);
            storeU64LE(data, 8, size);
            storeU32LE(data, 16, 1U);  // NumberOfLinks
            // DeletePending (20) and Directory (21) stay zero.
            break;
        }
        case kFileInternalInformation: {
            className = "FileInternalInformation";
            data.assign(8, std::byte{0});
            storeU64LE(data, 0, static_cast<std::uint64_t>(handle));
            break;
        }
        case kFileEaInformation: {
            className = "FileEaInformation";
            data.assign(4, std::byte{0});
            break;
        }
        case kFileAccessInformation: {
            className = "FileAccessInformation";
            data.assign(4, std::byte{0});
            storeU32LE(data, 0, 0x001F01FFU);  // FILE_ALL_ACCESS
            break;
        }
        case kFileNameInformation: {
            className = "FileNameInformation";
            if (length < 4) {
                return finish(kStatusInfoLengthMismatch, {}, className);
            }
            const std::string fullName = "\\??\\" + info.displayPath;
            const std::size_t room = static_cast<std::size_t>(length) - 4U;
            const std::size_t copyLength = std::min(room, fullName.size());
            data.assign(4 + copyLength, std::byte{0});
            storeU32LE(data, 0, static_cast<std::uint32_t>(fullName.size()));
            if (copyLength > 0) {
                std::memcpy(data.data() + 4, fullName.data(), copyLength);
            }
            if (copyLength < fullName.size()) {
                overflowStatus = kStatusBufferOverflow;
            }
            return finish(overflowStatus, data, className);
        }
        case kFilePositionInformation: {
            className = "FilePositionInformation";
            data.assign(8, std::byte{0});
            storeU64LE(data, 0, position);
            break;
        }
        case kFileModeInformation: {
            className = "FileModeInformation";
            data.assign(4, std::byte{0});
            break;
        }
        case kFileAlignmentInformation: {
            className = "FileAlignmentInformation";
            data.assign(4, std::byte{0});
            break;
        }
        case kFileEndOfFileInformation: {
            className = "FileEndOfFileInformation";
            data.assign(8, std::byte{0});
            storeU64LE(data, 0, size);
            break;
        }
        case kFileNetworkOpenInformation: {
            className = "FileNetworkOpenInformation";
            data.assign(56, std::byte{0});
            for (std::size_t i = 0; i < 4; ++i) {
                storeU64LE(data, i * 8U, systemTime_);
            }
            storeU64LE(data, 32, allocationSize);
            storeU64LE(data, 40, size);
            storeU32LE(data, 48, fileAttributes);
            break;
        }
        default:
            return finish(kStatusNotSupported, {}, "UnsupportedClass");
    }

    if (data.size() > static_cast<std::size_t>(length)) {
        return finish(kStatusInfoLengthMismatch, {}, className);
    }
    return finish(overflowStatus, data, className);
}

// --- Phase 13: cooperative guest thread helpers ---

void KernelHle::ensureThreadTable() {
    if (threadsInitialized_) {
        return;
    }
    threadsInitialized_ = true;
    ThreadState main;
    main.handle = 0;
    main.threadId = kTebThreadId;
    main.kthread = kTebBase + kTebThreadObjectOffset;
    main.tlsArray = kTebBase + kTebTlsArrayOffset;
    main.teb = kTebBase;
    main.stackTop = kStackTop;
    main.stackBottom = kStackBottom;
    main.cpu = cpu_;
    if (main.cpu.stackHigh <= main.cpu.stackLow) {
        main.cpu.stackLow = kStackBottom;
        main.cpu.stackHigh = kStackTop;
    }
    threads_.push_back(main);
    currentThread_ = 0;
    nextThreadId_ = kTebThreadId + 4U;

    // The XBE loader already populated the main KPCR/TEB and KTHREAD; when
    // KernelHle is driven directly without it (unit tests), lay the same
    // fields down once so KeGetCurrentThread()/FS:[4] stay coherent.
    std::uint32_t threadObjectField = 0;
    if (!readU32(kTebBase + kFsOffsetThreadObject, threadObjectField) ||
        threadObjectField != main.kthread) {
        (void)writeU32(kTebBase + kFsOffsetTlsArray, main.tlsArray);
        (void)writeU32(kTebBase + kFsOffsetCurrentIrql, 0U);
        (void)writeU32(kTebBase + kFsOffsetThreadObject, main.kthread);
        (void)writeU32(kTebBase + kTebTlsArrayOffset, kTebBase + kTebTlsBlockOffset);
        (void)writeU32(kTebBase + kTebTlsBlockOffset - 4U, kTebBase + kTebTlsBlockOffset);
        (void)writeU32(main.kthread + kThreadOffsetStackBase, main.stackTop);
        (void)writeU32(main.kthread + kThreadOffsetStackLimit, main.stackBottom);
        (void)writeU32(main.kthread + kThreadOffsetKernelStack, main.stackTop);
        (void)writeU32(main.kthread + kThreadOffsetTlsData, kTebBase + kTebTlsBlockOffset - 4U);
        (void)writeU32(main.kthread + kThreadOffsetUniqueThread, main.threadId);
    }
}

std::size_t KernelHle::findThreadIndexByHandle(std::uint32_t handle) const noexcept {
    if (handle == 0U) {
        return static_cast<std::size_t>(-1);
    }
    if (handle == 0xFFFFFFFEU) {  // GetCurrentThread() pseudo handle
        return currentThread_;
    }
    for (std::size_t i = 0; i < threads_.size(); ++i) {
        if (threads_[i].handle == handle) {
            return i;
        }
    }
    return static_cast<std::size_t>(-1);
}

std::size_t KernelHle::findThreadIndexByKthread(std::uint32_t kthread) const noexcept {
    for (std::size_t i = 0; i < threads_.size(); ++i) {
        if (threads_[i].kthread == kthread) {
            return i;
        }
    }
    return static_cast<std::size_t>(-1);
}

void KernelHle::saveCurrentThread() noexcept {
    if (currentThread_ < threads_.size()) {
        threads_[currentThread_].cpu = cpu_;
    }
}

void KernelHle::loadThread(std::size_t index) noexcept {
    if (index < threads_.size()) {
        currentThread_ = index;
        cpu_ = threads_[index].cpu;
        cpu_.fsBase = threads_[index].teb;
    }
}

bool KernelHle::switchToRunnableThread(std::size_t skipIndex) noexcept {
    const std::size_t count = threads_.size();
    if (count == 0) {
        return false;
    }
    for (std::size_t offset = 1; offset < count; ++offset) {
        const std::size_t idx = (currentThread_ + offset) % count;
        if (idx == skipIndex) {
            continue;
        }
        if (!threads_[idx].terminated && !threads_[idx].blocked) {
            saveCurrentThread();
            loadThread(idx);
            return true;
        }
    }
    return false;
}

bool KernelHle::anyRunnableThread() const noexcept {
    for (const ThreadState& thread : threads_) {
        if (!thread.terminated && !thread.blocked) {
            return true;
        }
    }
    return false;
}

bool KernelHle::switchToThreadWaitingOn(std::uint32_t handle) noexcept {
    for (std::size_t i = 0; i < threads_.size(); ++i) {
        if (i != currentThread_ && threads_[i].handle == handle && threads_[i].blocked) {
            return false;
        }
    }
    const std::size_t idx = findThreadIndexByHandle(handle);
    if (idx == static_cast<std::size_t>(-1) || idx == currentThread_) {
        return false;
    }
    return true;
}

bool KernelHle::handleThreadReturnAtSentinel() {
    ensureThreadTable();
    terminateCurrentThread(cpu_.eax);
    if (switchToRunnableThread(static_cast<std::size_t>(-1))) {
        return true;
    }
    // No other runnable thread: if every remaining thread is blocked, the
    // program has effectively halted (deadlock); report as not runnable.
    return false;
}

std::uint32_t KernelHle::currentKthread() const noexcept {
    if (currentThread_ < threads_.size()) {
        return threads_[currentThread_].kthread;
    }
    return kTebBase + kTebThreadObjectOffset;
}

void KernelHle::terminateCurrentThread(std::uint32_t exitStatus) {
    if (threads_.empty() || currentThread_ >= threads_.size()) {
        return;
    }
    ThreadState& me = threads_[currentThread_];
    me.terminated = true;
    me.blocked = false;
    me.waitHandle = 0;
    me.exitStatus = exitStatus;
    me.cpu = cpu_;
    (void)writeU8(me.kthread + kThreadOffsetHasTerminated, 1U);
    (void)writeU32(me.kthread + kThreadOffsetUniqueThread, me.threadId);
    (void)writeU32(me.kthread + 0x118U, exitStatus);  // ETHREAD.ExitStatus (0x108 + 0x10)
    // Threads waiting on this thread's handle are released with STATUS_SUCCESS
    // (their saved EAX was already set when the wait call was dispatched).
    for (ThreadState& thread : threads_) {
        if (!thread.terminated && thread.blocked && thread.waitHandle == me.handle) {
            thread.blocked = false;
            thread.waitHandle = 0;
        }
    }
    addLog("[HLE] guest thread terminated (tid=" + std::to_string(me.threadId) + ", status=" +
           hex32(exitStatus) + ")");
}

KernelHle::DispatchResult KernelHle::dispatch(std::uint32_t ordinal) {
    DispatchResult result;
    ++kernelCalls_;
    ++tickCount_;
    ensureThreadTable();

    if (ordinal == kOrdinalCairnInterruptReturn || ordinal == kOrdinalCairnDpcReturn) {
        // Phase-14: a guest interrupt service routine or DPC returned to the
        // host trampoline. Restore the interrupted CPU context, then run the
        // next queued DPC or re-deliver a still-pending level interrupt.
        if (irqFrames_.empty()) {
            return result;  // stray return: nothing saved
        }
        if (!irqFrames_.back().isDpc) {
            cpu_ = irqFrames_.back().saved;
            irqFrames_.pop_back();
            if (!deliverNextDpc()) {
                (void)deliverPendingInterrupt();
            }
        } else {
            cpu_ = irqFrames_.back().saved;
            irqFrames_.pop_back();
            if (!deliverNextDpc()) {
                (void)deliverPendingInterrupt();
            }
        }
        return result;
    }
    if (ordinal == kOrdinalCairnThreadExit) {
        // A created guest thread returned from its startup routine: mark it
        // terminated and resume the next runnable thread (usually the waiter).
        const std::uint32_t status = cpu_.eax;
        terminateCurrentThread(status);
        if (switchToRunnableThread(static_cast<std::size_t>(-1))) {
            return result;
        }
        result.exit = ExitReason::Halted;
        result.error.clear();
        return result;
    }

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
        if (!formatPrintf(format, esp, 1, 512, "DbgPrint", output, formatError)) {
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
            // Phase-9: freed code pages may be reused for new code, so drop
            // every cached decoded block immediately.
            memory_.invalidateCodeCacheAll();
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
        case kOrdinalMmClaimGpuInstanceMemory: {
            std::uint32_t bytes = 0;
            std::uint32_t paddingPtr = 0;
            if (!readArg(0, bytes) || !readArg(1, paddingPtr)) {
                return result;
            }
            // Xbox GPU instance memory lives in the PRAMIN area starting at
            // offset 0x10000; the returned pointer is the kernel-VA alias of
            // physical 0x03FF0000 (0x80000000 | 0x03FF0000).
            if (paddingPtr != 0) {
                (void)writeU32(paddingPtr, 0x00010000U);
            }
            addLog("[HLE] MmClaimGpuInstanceMemory(" + hex32(bytes) + ") -> 0x83FF0000 (PRAMIN base 0x10000)");
            finishStdCall(esp, returnAddress, 8, 0x83FF0000U);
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
            // Xbox MmAllocateContiguousMemoryEx returns a kernel virtual address
            // (0x80000000 | physical); pbkit relies on this for pointer compares.
            // The allocation table keys stay physical and the 0x80000000 alias is
            // mapped to RAM by GuestMemory.
            const std::uint32_t virtualAddress = (address != 0) ? (0x80000000U | address) : 0U;
            addLog("[HLE] MmAllocateContiguousMemoryEx(" + std::to_string(bytes) + ", align=" +
                   hex32(alignment) + ") -> " + (virtualAddress != 0 ? hex32(virtualAddress) : std::string("NULL")));
            finishStdCall(esp, returnAddress, 20, virtualAddress);
            return result;
        }
        case kOrdinalMmFreeContiguousMemory: {
            std::uint32_t pointer = 0;
            if (!readArg(0, pointer)) {
                return result;
            }
            const std::uint32_t physical =
                (pointer >= 0x80000000U && pointer - 0x80000000U < memory_.size())
                    ? (pointer - 0x80000000U)
                    : pointer;
            const bool freed = freeHeap(physical);
            memory_.invalidateCodeCacheAll();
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
            memory_.invalidateCodeCacheAll();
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
        case kOrdinalKeDelayExecutionThread: {
            // Cooperative, non-blocking delay stub: guest time advances by the
            // requested interval (clamped to 10 s) so time-based loops make
            // progress without stalling the single-threaded interpreter.
            std::uint32_t waitMode = 0;
            std::uint32_t alertable = 0;
            std::uint32_t intervalPtr = 0;
            if (!readArg(0, waitMode) || !readArg(1, alertable) || !readArg(2, intervalPtr)) {
                return result;
            }
            std::int64_t interval = 0;
            bool hasInterval = false;
            if (intervalPtr != 0) {
                if (!readGuestI64(intervalPtr, interval)) {
                    result.exit = ExitReason::MemoryFault;
                    result.error = "KeDelayExecutionThread: Interval out of bounds at " + hex32(intervalPtr);
                    return result;
                }
                hasInterval = true;
            }
            std::uint64_t delta100ns = 0;
            if (hasInterval && interval != 0) {
                if (interval < 0) {
                    delta100ns = static_cast<std::uint64_t>(-(interval + 1)) + 1ULL;
                } else if (static_cast<std::uint64_t>(interval) > systemTime_) {
                    delta100ns = static_cast<std::uint64_t>(interval) - systemTime_;
                }
                constexpr std::uint64_t kMaxDelay100ns = 10ULL * 1000ULL * 1000ULL * 10ULL;  // 10 seconds
                delta100ns = std::min(delta100ns, kMaxDelay100ns);
            }
            if (delta100ns > 0) {
                systemTime_ += delta100ns;
                tickCount_ += delta100ns / 10000ULL;
                lastPerformanceCounter_ += (delta100ns * kXboxPerformanceFrequency) / 10000000ULL;
            }
            if (throttleHotLog(HotLogKind::DelayThread)) {
                addLog("[HLE] KeDelayExecutionThread(mode=" + std::to_string(waitMode) +
                       ", alertable=" + std::to_string(alertable) + ", interval=" +
                       (hasInterval ? std::to_string(interval) : std::string("NULL")) +
                       ") -> STATUS_SUCCESS (non-blocking stub, advanced " +
                       std::to_string(delta100ns / 10000ULL) + " ms)");
            }
            finishStdCall(esp, returnAddress, 12, kStatusSuccess);
            // Phase 13: cooperatively yield to another runnable guest thread
            // (Sleep() in nxdk goes through KeDelayExecutionThread).
            if (switchToRunnableThread(static_cast<std::size_t>(-1))) {
                return result;
            }
            return result;
        }
        case kOrdinalKeQueryPerformanceCounter: {
            const std::uint64_t counter = performanceCounterNow();
            if (throttleHotLog(HotLogKind::PerfCounter)) {
                addLog("[HLE] KeQueryPerformanceCounter() -> " + std::to_string(counter));
            }
            finishStdCall64(esp, returnAddress, 0, counter);
            return result;
        }
        case kOrdinalKeQueryPerformanceFrequency: {
            addLog("[HLE] KeQueryPerformanceFrequency() -> " + std::to_string(kXboxPerformanceFrequency));
            finishStdCall64(esp, returnAddress, 0, kXboxPerformanceFrequency);
            return result;
        }
        case kOrdinalKeResetEvent: {
            std::uint32_t event = 0;
            if (!readArg(0, event)) {
                return result;
            }
            auto it = events_.find(event);
            const bool previous = (it != events_.end()) ? it->second : false;
            events_[event] = false;
            addLog("[HLE] KeResetEvent(" + hex32(event) + ") -> " + (previous ? "1" : "0"));
            finishStdCall(esp, returnAddress, 4, previous ? 1U : 0U);
            return result;
        }
        case kOrdinalNtCreateFile: {
            std::uint32_t fileHandlePtr = 0;
            std::uint32_t desiredAccess = 0;
            std::uint32_t objectAttributes = 0;
            std::uint32_t ioStatusBlock = 0;
            std::uint32_t allocationSize = 0;
            std::uint32_t fileAttributes = 0;
            std::uint32_t shareAccess = 0;
            std::uint32_t createDisposition = 0;
            std::uint32_t createOptions = 0;
            if (!readArg(0, fileHandlePtr) || !readArg(1, desiredAccess) ||
                !readArg(2, objectAttributes) || !readArg(3, ioStatusBlock) ||
                !readArg(4, allocationSize) || !readArg(5, fileAttributes) ||
                !readArg(6, shareAccess) || !readArg(7, createDisposition) ||
                !readArg(8, createOptions)) {
                return result;
            }
            (void)allocationSize;
            (void)fileAttributes;
            const std::uint32_t status = createFileCore(
                false, fileHandlePtr, desiredAccess, objectAttributes, ioStatusBlock, shareAccess,
                createDisposition, createOptions, result);
            if (result.exit != ExitReason::None) {
                return result;
            }
            finishStdCall(esp, returnAddress, 36, status);
            return result;
        }
        case kOrdinalNtOpenFile: {
            std::uint32_t fileHandlePtr = 0;
            std::uint32_t desiredAccess = 0;
            std::uint32_t objectAttributes = 0;
            std::uint32_t ioStatusBlock = 0;
            std::uint32_t shareAccess = 0;
            std::uint32_t openOptions = 0;
            if (!readArg(0, fileHandlePtr) || !readArg(1, desiredAccess) ||
                !readArg(2, objectAttributes) || !readArg(3, ioStatusBlock) ||
                !readArg(4, shareAccess) || !readArg(5, openOptions)) {
                return result;
            }
            const std::uint32_t status = createFileCore(
                true, fileHandlePtr, desiredAccess, objectAttributes, ioStatusBlock, shareAccess,
                kFileOpen, openOptions, result);
            if (result.exit != ExitReason::None) {
                return result;
            }
            finishStdCall(esp, returnAddress, 24, status);
            return result;
        }
        case kOrdinalNtReadFile: {
            std::uint32_t handle = 0;
            std::uint32_t event = 0;
            std::uint32_t apcRoutine = 0;
            std::uint32_t apcContext = 0;
            std::uint32_t ioStatusBlock = 0;
            std::uint32_t buffer = 0;
            std::uint32_t length = 0;
            std::uint32_t byteOffsetPtr = 0;
            if (!readArg(0, handle) || !readArg(1, event) || !readArg(2, apcRoutine) ||
                !readArg(3, apcContext) || !readArg(4, ioStatusBlock) || !readArg(5, buffer) ||
                !readArg(6, length) || !readArg(7, byteOffsetPtr)) {
                return result;
            }
            (void)event;
            (void)apcRoutine;
            (void)apcContext;
            auto complete = [&](std::uint32_t status, std::uint32_t information) {
                if (!writeIoStatusBlock(ioStatusBlock, status, information)) {
                    result.exit = ExitReason::MemoryFault;
                    result.error = "NtReadFile: IoStatusBlock out of bounds at " + hex32(ioStatusBlock);
                    return kStatusAccessViolation;
                }
                return status;
            };
            if (vfs_ == nullptr || !vfs_->isOpen(handle)) {
                const std::uint32_t status = complete(kStatusInvalidHandle, 0);
                addLog("[FILE] NtReadFile(" + hex32(handle) + ") -> " + ntStatusText(status));
                finishStdCall(esp, returnAddress, 32, status);
                return result;
            }
            std::uint64_t offset = 0;
            if (byteOffsetPtr != 0) {
                std::int64_t signedOffset = 0;
                if (!readGuestI64(byteOffsetPtr, signedOffset)) {
                    result.exit = ExitReason::MemoryFault;
                    result.error = "NtReadFile: ByteOffset out of bounds at " + hex32(byteOffsetPtr);
                    return result;
                }
                if (signedOffset < 0) {
                    const std::uint32_t status = complete(kStatusInvalidParameter, 0);
                    addLog("[FILE] NtReadFile(" + hex32(handle) + ") -> " + ntStatusText(status) +
                           " (negative ByteOffset)");
                    finishStdCall(esp, returnAddress, 32, status);
                    return result;
                }
                offset = static_cast<std::uint64_t>(signedOffset);
            } else {
                (void)vfs_->positionOf(handle, offset);
            }
            std::uint64_t fileSize = 0;
            (void)vfs_->sizeOf(handle, fileSize);
            const std::uint64_t remaining = offset < fileSize ? fileSize - offset : 0;
            const std::size_t wanted =
                static_cast<std::size_t>(std::min<std::uint64_t>(length, remaining));
            std::vector<std::byte> data(wanted);
            std::size_t got = 0;
            if (wanted > 0) {
                const VfsIoResult io =
                    vfs_->read(handle, offset, std::span<std::byte>(data.data(), data.size()));
                if (io.status != VfsStatus::Ok) {
                    const std::uint32_t status = complete(ntStatusFromVfs(io.status), 0);
                    addLog("[FILE] NtReadFile(" + hex32(handle) + ", length=" + std::to_string(length) +
                           ") -> " + ntStatusText(status));
                    finishStdCall(esp, returnAddress, 32, status);
                    return result;
                }
                got = io.bytes;
                if (got > 0 &&
                    (buffer == 0 ||
                     !memory_.write(buffer, std::span<const std::byte>(data.data(), got)))) {
                    vfs_->seek(handle, offset);
                    const std::uint32_t status = complete(kStatusAccessViolation, 0);
                    addLog("[FILE] NtReadFile(" + hex32(handle) + ", buffer=" + hex32(buffer) +
                           ") -> " + ntStatusText(status) + " (buffer out of bounds)");
                    finishStdCall(esp, returnAddress, 32, status);
                    return result;
                }
            }
            std::uint32_t status = kStatusSuccess;
            if (got == 0 && length > 0) {
                status = complete(kStatusEndOfFile, 0);
            } else {
                status = complete(kStatusSuccess, static_cast<std::uint32_t>(got));
            }
            addLog("[FILE] NtReadFile(" + hex32(handle) + ", buffer=" + hex32(buffer) +
                   ", length=" + std::to_string(length) + ", offset=" + std::to_string(offset) +
                   ") -> " + std::to_string(got) + " bytes " + ntStatusText(status));
            finishStdCall(esp, returnAddress, 32, status);
            return result;
        }
        case kOrdinalNtWriteFile: {
            std::uint32_t handle = 0;
            std::uint32_t event = 0;
            std::uint32_t apcRoutine = 0;
            std::uint32_t apcContext = 0;
            std::uint32_t ioStatusBlock = 0;
            std::uint32_t buffer = 0;
            std::uint32_t length = 0;
            std::uint32_t byteOffsetPtr = 0;
            if (!readArg(0, handle) || !readArg(1, event) || !readArg(2, apcRoutine) ||
                !readArg(3, apcContext) || !readArg(4, ioStatusBlock) || !readArg(5, buffer) ||
                !readArg(6, length) || !readArg(7, byteOffsetPtr)) {
                return result;
            }
            (void)event;
            (void)apcRoutine;
            (void)apcContext;
            auto complete = [&](std::uint32_t status, std::uint32_t information) {
                if (!writeIoStatusBlock(ioStatusBlock, status, information)) {
                    result.exit = ExitReason::MemoryFault;
                    result.error = "NtWriteFile: IoStatusBlock out of bounds at " + hex32(ioStatusBlock);
                    return kStatusAccessViolation;
                }
                return status;
            };
            auto finishWrite = [&](std::uint32_t status, std::uint32_t written) {
                addLog("[FILE] NtWriteFile(" + hex32(handle) + ", buffer=" + hex32(buffer) +
                       ", length=" + std::to_string(length) + ") -> " + std::to_string(written) +
                       " bytes " + ntStatusText(status));
                finishStdCall(esp, returnAddress, 32, status);
                return result;
            };
            if (handle == 1U || handle == 2U) {
                // Phase 13: nxdk's console stdout (1) / stderr (2). printf-based
                // homebrew writes here; surface the text as HLE output lines.
                if (length == 0) {
                    const std::uint32_t status = complete(kStatusSuccess, 0);
                    return finishWrite(status, 0);
                }
                std::string text;
                text.reserve(length);
                for (std::uint32_t i = 0; i < length; ++i) {
                    std::uint8_t ch = 0;
                    if (!readU8(buffer + i, ch)) {
                        const std::uint32_t status = complete(kStatusAccessViolation, 0);
                        return finishWrite(status, 0);
                    }
                    if (ch != 0) {
                        text.push_back(static_cast<char>(ch));
                    }
                }
                addDbgPrintOutput(text);
                const std::uint32_t status = complete(kStatusSuccess, length);
                return finishWrite(status, length);
            }
            if (vfs_ == nullptr || !vfs_->isOpen(handle)) {
                const std::uint32_t status = complete(kStatusInvalidHandle, 0);
                return finishWrite(status, 0);
            }
            if (!vfs_->isWritable(handle)) {
                const std::uint32_t status = complete(kStatusAccessDenied, 0);
                return finishWrite(status, 0);
            }
            std::uint64_t offset = 0;
            if (byteOffsetPtr != 0) {
                std::int64_t signedOffset = 0;
                if (!readGuestI64(byteOffsetPtr, signedOffset)) {
                    result.exit = ExitReason::MemoryFault;
                    result.error = "NtWriteFile: ByteOffset out of bounds at " + hex32(byteOffsetPtr);
                    return result;
                }
                if (signedOffset < 0) {
                    const std::uint32_t status = complete(kStatusInvalidParameter, 0);
                    return finishWrite(status, 0);
                }
                offset = static_cast<std::uint64_t>(signedOffset);
            } else {
                (void)vfs_->positionOf(handle, offset);
            }
            if (length == 0) {
                const std::uint32_t status = complete(kStatusSuccess, 0);
                return finishWrite(status, 0);
            }
            if (offset > kVfsMaxMemoryFileSize ||
                static_cast<std::uint64_t>(length) > kVfsMaxMemoryFileSize - offset) {
                const std::uint32_t status = complete(kStatusDiskFull, 0);
                return finishWrite(status, 0);
            }
            std::vector<std::byte> data(length);
            if (buffer == 0 ||
                !memory_.read(buffer, std::span<std::byte>(data.data(), data.size()))) {
                const std::uint32_t status = complete(kStatusAccessViolation, 0);
                return finishWrite(status, 0);
            }
            const VfsIoResult io =
                vfs_->write(handle, offset, std::span<const std::byte>(data.data(), data.size()));
            if (io.status != VfsStatus::Ok) {
                const std::uint32_t status = complete(ntStatusFromVfs(io.status), 0);
                return finishWrite(status, 0);
            }
            const std::uint32_t status = complete(kStatusSuccess, static_cast<std::uint32_t>(io.bytes));
            return finishWrite(status, static_cast<std::uint32_t>(io.bytes));
        }
        case kOrdinalNtQueryInformationFile: {
            std::uint32_t handle = 0;
            std::uint32_t ioStatusBlock = 0;
            std::uint32_t fileInformation = 0;
            std::uint32_t length = 0;
            std::uint32_t informationClass = 0;
            if (!readArg(0, handle) || !readArg(1, ioStatusBlock) || !readArg(2, fileInformation) ||
                !readArg(3, length) || !readArg(4, informationClass)) {
                return result;
            }
            const std::uint32_t status = queryInformationFileCore(
                handle, ioStatusBlock, fileInformation, length, informationClass, result);
            if (result.exit != ExitReason::None) {
                return result;
            }
            finishStdCall(esp, returnAddress, 20, status);
            return result;
        }
        case kOrdinalNtClose: {
            std::uint32_t handle = 0;
            if (!readArg(0, handle)) {
                return result;
            }
            std::uint32_t status = kStatusInvalidHandle;
            if (vfs_ != nullptr && vfs_->close(handle) == VfsStatus::Ok) {
                status = kStatusSuccess;
            } else if (freeHeap(handle)) {
                // Phase 13: kernel object handles (mutant/semaphore/event stubs)
                // are small heap-allocated objects, so NtClose releases them.
                status = kStatusSuccess;
            }
            addLog("[FILE] NtClose(" + hex32(handle) + ") -> " + ntStatusText(status));
            finishStdCall(esp, returnAddress, 4, status);
            return result;
        }
        case kOrdinalRtlMoveMemory: {
            std::uint32_t destination = 0;
            std::uint32_t source = 0;
            std::uint32_t length = 0;
            if (!readArg(0, destination) || !readArg(1, source) || !readArg(2, length)) {
                return result;
            }
            if (!moveGuestMemory(destination, source, length)) {
                result.exit = ExitReason::MemoryFault;
                result.error = "RtlMoveMemory: guest range out of bounds (dst=" + hex32(destination) +
                               ", src=" + hex32(source) + ", len=" + std::to_string(length) + ")";
                return result;
            }
            addLog("[HLE] RtlMoveMemory(" + hex32(destination) + ", " + hex32(source) + ", " +
                   std::to_string(length) + ")");
            finishStdCall(esp, returnAddress, 12, 0);
            return result;
        }
        case kOrdinalRtlZeroMemory: {
            std::uint32_t destination = 0;
            std::uint32_t length = 0;
            if (!readArg(0, destination) || !readArg(1, length)) {
                return result;
            }
            if (!writeZeros(destination, length)) {
                result.exit = ExitReason::MemoryFault;
                result.error = "RtlZeroMemory: guest range out of bounds at " + hex32(destination);
                return result;
            }
            addLog("[HLE] RtlZeroMemory(" + hex32(destination) + ", " + std::to_string(length) + ")");
            finishStdCall(esp, returnAddress, 8, 0);
            return result;
        }
        case kOrdinalKeGetCurrentIrql: {
            addLog("[HLE] KeGetCurrentIrql() -> " + std::to_string(currentIrql_));
            finishStdCall(esp, returnAddress, 0, currentIrql_);
            return result;
        }
        case kOrdinalKeQueryInterruptTime: {
            // Interrupt time is a 64-bit 100 ns counter returned in EDX:EAX.
            // Advance 1 ms per query (same cooperative pattern as KeQuerySystemTime)
            // so time-based guest loops make progress.
            systemTime_ += 10000ULL;
            const std::uint64_t value = systemTime_;
            if (throttleHotLog(HotLogKind::InterruptTime)) {
                addLog("[HLE] KeQueryInterruptTime() -> " + std::to_string(value));
            }
            finishStdCall64(esp, returnAddress, 0, value);
            return result;
        }
        case kOrdinalKeStallExecutionProcessor: {
            std::uint32_t microseconds = 0;
            if (!readArg(0, microseconds)) {
                return result;
            }
            constexpr std::uint64_t kMaxStallUs = 10ULL * 1000ULL * 1000ULL;  // 10 s safety clamp
            const std::uint64_t capped = std::min<std::uint64_t>(microseconds, kMaxStallUs);
            systemTime_ += capped * 10ULL;  // 1 us = 10 x 100 ns
            tickCount_ += capped / 1000ULL;
            lastPerformanceCounter_ += (capped * kXboxPerformanceFrequency) / 1000000ULL;
            if (throttleHotLog(HotLogKind::StallExecution)) {
                addLog("[HLE] KeStallExecutionProcessor(" + std::to_string(microseconds) +
                       " us) -> advanced guest time (non-blocking stub)");
            }
            finishStdCall(esp, returnAddress, 4, 0);
            return result;
        }
        case kOrdinalKfRaiseIrql: {
            // FASTCALL: NewIrql is in ECX (no stack argument, pop 0 bytes).
            const std::uint32_t requested = cpu_.ecx & 0xFFU;
            const std::uint32_t previous = currentIrql_;
            currentIrql_ = std::min<std::uint32_t>(requested, 31U);
            addLog("[HLE] KfRaiseIrql(" + std::to_string(requested) + ") -> " +
                   std::to_string(previous));
            finishStdCall(esp, returnAddress, 0, previous);
            return result;
        }
        case kOrdinalKfLowerIrql: {
            // FASTCALL: NewIrql is in ECX (no stack argument, pop 0 bytes).
            const std::uint32_t requested = cpu_.ecx & 0xFFU;
            currentIrql_ = std::min<std::uint32_t>(requested, 31U);
            addLog("[HLE] KfLowerIrql(" + std::to_string(requested) + ")");
            finishStdCall(esp, returnAddress, 0, 0);
            return result;
        }
        case kOrdinalMmGetPhysicalAddress: {
            std::uint32_t address = 0;
            if (!readArg(0, address)) {
                return result;
            }
            // Xbox kernel virtual addresses live at 0x80000000+ and map
            // linearly to physical RAM; CAIRNX guest addresses are identity
            // mapped physical offsets, so both forms are accepted.
            const std::uint32_t physical =
                (address >= 0x80000000U) ? (address - 0x80000000U) : address;
            addLog("[HLE] MmGetPhysicalAddress(" + hex32(address) + ") -> " + hex32(physical));
            finishStdCall(esp, returnAddress, 4, physical);
            return result;
        }
        case kOrdinalMmIsAddressValid: {
            std::uint32_t address = 0;
            if (!readArg(0, address)) {
                return result;
            }
            const bool valid =
                address < memory_.size() ||
                (address >= 0x80000000U &&
                 static_cast<std::uint64_t>(address - 0x80000000U) < memory_.size());
            addLog(std::string("[HLE] MmIsAddressValid(") + hex32(address) + ") -> " +
                   (valid ? "1" : "0"));
            finishStdCall(esp, returnAddress, 4, valid ? 1U : 0U);
            return result;
        }
        case kOrdinalMmQueryAllocationSize: {
            std::uint32_t address = 0;
            if (!readArg(0, address)) {
                return result;
            }
            if (address >= 0x80000000U && address - 0x80000000U < memory_.size()) {
                address -= 0x80000000U;
            }
            std::uint32_t size = 0;
            auto it = allocated_.upper_bound(address);
            if (it != allocated_.begin()) {
                --it;
                const std::uint64_t end = static_cast<std::uint64_t>(it->first) + it->second;
                if (address >= it->first && static_cast<std::uint64_t>(address) < end) {
                    size = it->second;
                }
            }
            addLog("[HLE] MmQueryAllocationSize(" + hex32(address) + ") -> " + std::to_string(size));
            finishStdCall(esp, returnAddress, 4, size);
            return result;
        }
        case kOrdinalNtQueryVirtualMemory: {
            std::uint32_t baseAddress = 0;
            std::uint32_t memoryInformation = 0;
            if (!readArg(0, baseAddress) || !readArg(1, memoryInformation)) {
                return result;
            }
            const bool inRam =
                baseAddress != 0 &&
                (baseAddress < memory_.size() ||
                 (baseAddress >= 0x80000000U &&
                  static_cast<std::uint64_t>(baseAddress - 0x80000000U) < memory_.size()));
            if (!inRam || memoryInformation == 0) {
                addLog("[HLE] NtQueryVirtualMemory(" + hex32(baseAddress) + ") -> STATUS_INVALID_PARAMETER");
                finishStdCall(esp, returnAddress, 8, kStatusInvalidParameter);
                return result;
            }
            const std::uint32_t offset =
                (baseAddress >= 0x80000000U) ? (baseAddress - 0x80000000U) : baseAddress;
            const std::uint32_t pageBase = offset & ~(kPageSize - 1U);
            std::uint32_t allocationBase = pageBase;
            std::uint32_t regionSize = std::min<std::uint32_t>(
                kPageSize, static_cast<std::uint32_t>(memory_.size()) - pageBase);
            auto it = allocated_.upper_bound(offset);
            if (it != allocated_.begin()) {
                --it;
                const std::uint64_t end = static_cast<std::uint64_t>(it->first) + it->second;
                if (offset >= it->first && static_cast<std::uint64_t>(offset) < end) {
                    allocationBase = it->first;
                    regionSize = it->second;
                }
            }
            // MEMORY_BASIC_INFORMATION (Xbox): 7 DWORDs, 28 bytes.
            const std::uint32_t fields[7] = {
                pageBase,        // BaseAddress
                allocationBase,  // AllocationBase
                0x04U,           // AllocationProtect: PAGE_READWRITE
                regionSize,      // RegionSize
                0x1000U,         // State: MEM_COMMIT
                0x04U,           // Protect: PAGE_READWRITE
                0x20000U,        // Type: MEM_PRIVATE
            };
            for (std::uint32_t i = 0; i < 7U; ++i) {
                if (!writeU32(memoryInformation + i * 4U, fields[i])) {
                    result.exit = ExitReason::MemoryFault;
                    result.error = "NtQueryVirtualMemory: output buffer out of bounds at " +
                                   hex32(memoryInformation);
                    return result;
                }
            }
            addLog("[HLE] NtQueryVirtualMemory(" + hex32(baseAddress) + ") -> base=" +
                   hex32(pageBase) + " size=" + std::to_string(regionSize));
            finishStdCall(esp, returnAddress, 8, kStatusSuccess);
            return result;
        }
        case kOrdinalRtlCompareMemory: {
            std::uint32_t source1 = 0;
            std::uint32_t source2 = 0;
            std::uint32_t length = 0;
            if (!readArg(0, source1) || !readArg(1, source2) || !readArg(2, length)) {
                return result;
            }
            constexpr std::uint32_t kMaxCompareLength = 16U * 1024U * 1024U;
            if (length > kMaxCompareLength ||
                static_cast<std::uint64_t>(source1) + length > memory_.size() ||
                static_cast<std::uint64_t>(source2) + length > memory_.size()) {
                result.exit = ExitReason::MemoryFault;
                result.error = "RtlCompareMemory: guest range out of bounds (a=" + hex32(source1) +
                               ", b=" + hex32(source2) + ", len=" + std::to_string(length) + ")";
                return result;
            }
            std::uint32_t matched = 0;
            while (matched < length) {
                std::uint8_t a = 0;
                std::uint8_t b = 0;
                if (!readU8(source1 + matched, a) || !readU8(source2 + matched, b)) {
                    result.exit = ExitReason::MemoryFault;
                    result.error = "RtlCompareMemory: guest read out of bounds";
                    return result;
                }
                if (a != b) {
                    break;
                }
                ++matched;
            }
            addLog("[HLE] RtlCompareMemory(" + hex32(source1) + ", " + hex32(source2) + ", " +
                   std::to_string(length) + ") -> " + std::to_string(matched));
            finishStdCall(esp, returnAddress, 12, matched);
            return result;
        }
        case kOrdinalRtlEqualString: {
            std::uint32_t string1 = 0;
            std::uint32_t string2 = 0;
            std::uint32_t caseInsensitive = 0;
            if (!readArg(0, string1) || !readArg(1, string2) || !readArg(2, caseInsensitive)) {
                return result;
            }
            std::uint16_t length1 = 0;
            std::uint16_t length2 = 0;
            std::uint32_t buffer1 = 0;
            std::uint32_t buffer2 = 0;
            if (!readU16(string1, length1) || !readU32(string1 + 4U, buffer1) ||
                !readU16(string2, length2) || !readU32(string2 + 4U, buffer2)) {
                result.exit = ExitReason::MemoryFault;
                result.error = "RtlEqualString: string descriptor out of bounds at " + hex32(string1) +
                               " / " + hex32(string2);
                return result;
            }
            bool equal = (length1 == length2) &&
                         (length1 != 0U ? (buffer1 != 0U && buffer2 != 0U) : true);
            if (equal) {
                auto lowerAscii = [](std::uint8_t c) -> std::uint8_t {
                    return (c >= 'A' && c <= 'Z') ? static_cast<std::uint8_t>(c + ('a' - 'A')) : c;
                };
                for (std::uint32_t i = 0; i < length1; ++i) {
                    std::uint8_t a = 0;
                    std::uint8_t b = 0;
                    if (!readU8(buffer1 + i, a) || !readU8(buffer2 + i, b)) {
                        result.exit = ExitReason::MemoryFault;
                        result.error = "RtlEqualString: string buffer out of bounds";
                        return result;
                    }
                    if (caseInsensitive != 0) {
                        a = lowerAscii(a);
                        b = lowerAscii(b);
                    }
                    if (a != b) {
                        equal = false;
                        break;
                    }
                }
            }
            addLog("[HLE] RtlEqualString(" + hex32(string1) + ", " + hex32(string2) +
                   ", ci=" + std::to_string(caseInsensitive) + ") -> " + (equal ? "1" : "0"));
            finishStdCall(esp, returnAddress, 12, equal ? 1U : 0U);
            return result;
        }
        case kOrdinalRtlInitUnicodeString: {
            std::uint32_t destination = 0;
            std::uint32_t source = 0;
            if (!readArg(0, destination) || !readArg(1, source)) {
                return result;
            }
            std::uint16_t length = 0;
            if (source != 0) {
                while (length < 0xFFFEU) {
                    const std::uint64_t position = static_cast<std::uint64_t>(source) + length;
                    if (position + 2U > 0xFFFFFFFFULL) {
                        result.exit = ExitReason::MemoryFault;
                        result.error = "RtlInitUnicodeString: source address overflow";
                        return result;
                    }
                    std::uint16_t unit = 0;
                    if (!readU16(static_cast<std::uint32_t>(position), unit)) {
                        result.exit = ExitReason::MemoryFault;
                        result.error = "RtlInitUnicodeString: source string out of bounds at " +
                                       hex32(source);
                        return result;
                    }
                    if (unit == 0) {
                        break;
                    }
                    length = static_cast<std::uint16_t>(length + 2U);
                }
            }
            const std::uint16_t maximum = (source == 0) ? 0U : static_cast<std::uint16_t>(length + 2U);
            if (!writeU16(destination, length) || !writeU16(destination + 2U, maximum) ||
                !writeU32(destination + 4U, source)) {
                result.exit = ExitReason::MemoryFault;
                result.error = "RtlInitUnicodeString: destination out of bounds at " + hex32(destination);
                return result;
            }
            addLog("[HLE] RtlInitUnicodeString(" + hex32(destination) + ", " + hex32(source) +
                   ") bytes=" + std::to_string(length));
            finishStdCall(esp, returnAddress, 8, 0);
            return result;
        }
        case kOrdinalRtlUnicodeStringToAnsiString: {
            std::uint32_t destination = 0;
            std::uint32_t source = 0;
            std::uint32_t allocateDestination = 0;
            if (!readArg(0, destination) || !readArg(1, source) ||
                !readArg(2, allocateDestination)) {
                return result;
            }
            std::uint16_t sourceLength = 0;
            std::uint16_t sourceMaximum = 0;
            std::uint32_t sourceBuffer = 0;
            if (!readU16(source, sourceLength) || !readU16(source + 2U, sourceMaximum) ||
                !readU32(source + 4U, sourceBuffer)) {
                result.exit = ExitReason::MemoryFault;
                result.error = "RtlUnicodeStringToAnsiString: source descriptor out of bounds";
                return result;
            }
            (void)sourceMaximum;
            if ((sourceLength & 1U) != 0U) {
                result.exit = ExitReason::MemoryFault;
                result.error = "RtlUnicodeStringToAnsiString: odd Unicode byte length";
                return result;
            }
            const std::uint32_t charCount = static_cast<std::uint32_t>(sourceLength / 2U);
            std::string ansi;
            ansi.reserve(charCount);
            for (std::uint32_t i = 0; i < charCount; ++i) {
                std::uint16_t unit = 0;
                if (!readU16(sourceBuffer + i * 2U, unit)) {
                    result.exit = ExitReason::MemoryFault;
                    result.error = "RtlUnicodeStringToAnsiString: source buffer out of bounds at " +
                                   hex32(sourceBuffer);
                    return result;
                }
                ansi.push_back(unit <= 0x7FU ? static_cast<char>(unit) : '?');
            }
            std::uint32_t destinationBuffer = 0;
            std::uint16_t destinationMaximum = 0;
            bool allocated = false;
            if (allocateDestination != 0) {
                destinationBuffer = allocateHeap(charCount + 1U, kDefaultPoolAlignment, heapBase_, heapLimit_);
                if (destinationBuffer == 0) {
                    addLog("[HLE] RtlUnicodeStringToAnsiString -> STATUS_NO_MEMORY");
                    finishStdCall(esp, returnAddress, 12, kStatusNoMemory);
                    return result;
                }
                destinationMaximum = static_cast<std::uint16_t>(charCount + 1U);
                allocated = true;
            } else {
                if (!readU16(destination + 2U, destinationMaximum) ||
                    !readU32(destination + 4U, destinationBuffer)) {
                    result.exit = ExitReason::MemoryFault;
                    result.error = "RtlUnicodeStringToAnsiString: destination descriptor out of bounds";
                    return result;
                }
                if (destinationBuffer == 0 || destinationMaximum < charCount + 1U) {
                    addLog("[HLE] RtlUnicodeStringToAnsiString -> STATUS_BUFFER_TOO_SMALL");
                    finishStdCall(esp, returnAddress, 12, kStatusBufferTooSmall);
                    return result;
                }
            }
            for (std::uint32_t i = 0; i < charCount; ++i) {
                if (!writeU8(destinationBuffer + i, static_cast<std::uint8_t>(ansi[i]))) {
                    result.exit = ExitReason::MemoryFault;
                    result.error = "RtlUnicodeStringToAnsiString: destination buffer out of bounds";
                    return result;
                }
            }
            if (!writeU8(destinationBuffer + charCount, 0) ||
                !writeU16(destination, static_cast<std::uint16_t>(charCount)) ||
                !writeU16(destination + 2U, destinationMaximum) ||
                !writeU32(destination + 4U, destinationBuffer)) {
                result.exit = ExitReason::MemoryFault;
                result.error = "RtlUnicodeStringToAnsiString: destination descriptor out of bounds";
                return result;
            }
            addLog("[HLE] RtlUnicodeStringToAnsiString -> \"" + ansi + "\" (" +
                   (allocated ? "allocated" : "caller buffer") + ")");
            finishStdCall(esp, returnAddress, 12, kStatusSuccess);
            return result;
        }
        // --- Phase 12: xboxkrnl runtime exports (nxdk cross-checked) ---
        case kOrdinalKeBugCheck: {
            std::uint32_t code = 0;
            if (!readArg(0, code)) {
                return result;
            }
            addLog("[HLE] KeBugCheck(" + hex32(code) + ") -> halted (bugcheck)");
            result.exit = ExitReason::Halted;
            result.error = "KeBugCheck(" + hex32(code) + ")";
            return result;
        }
        case kOrdinalKeInitializeDpc: {
            std::uint32_t dpc = 0;
            std::uint32_t routine = 0;
            std::uint32_t context = 0;
            if (!readArg(0, dpc) || !readArg(1, routine) || !readArg(2, context)) {
                return result;
            }
            // KDPC is 28 bytes in xboxkrnl.h: header (4) + LIST_ENTRY (8) +
            // DeferredRoutine (12) + DeferredContext (16) + SystemArgument1/2.
            if (!writeZeros(dpc, 28) || !writeU32(dpc + 12U, routine) ||
                !writeU32(dpc + 16U, context)) {
                result.exit = ExitReason::MemoryFault;
                result.error = "KeInitializeDpc: DPC object out of bounds at " + hex32(dpc);
                return result;
            }
            dpcs_[dpc] = GuestDpcState{routine, context};
            addLog("[HLE] KeInitializeDpc(" + hex32(dpc) + ", routine=" + hex32(routine) +
                   ", ctx=" + hex32(context) + ")");
            finishStdCall(esp, returnAddress, 12, 0);
            return result;
        }
        case kOrdinalKeInitializeTimerEx: {
            std::uint32_t timer = 0;
            std::uint32_t type = 0;
            if (!readArg(0, timer) || !readArg(1, type)) {
                return result;
            }
            // KTIMER is 40 bytes (DISPATCHER_HEADER 16 + DueTime 8 +
            // LIST_ENTRY 8 + Dpc 4 + Period 4).
            if (!writeZeros(timer, 40) || !writeU8(timer, static_cast<std::uint8_t>(type & 0xFFU))) {
                result.exit = ExitReason::MemoryFault;
                result.error = "KeInitializeTimerEx: timer object out of bounds at " + hex32(timer);
                return result;
            }
            addLog("[HLE] KeInitializeTimerEx(" + hex32(timer) + ", type=" +
                   std::to_string(type) + ")");
            finishStdCall(esp, returnAddress, 8, 0);
            return result;
        }
        case kOrdinalKeSetTimer: {
            std::uint32_t timer = 0;
            std::uint32_t dueLow = 0;
            std::uint32_t dueHigh = 0;
            std::uint32_t dpc = 0;
            if (!readArg(0, timer) || !readArg(1, dueLow) || !readArg(2, dueHigh) ||
                !readArg(3, dpc)) {
                return result;
            }
            addLog("[HLE] KeSetTimer(" + hex32(timer) + ", due=" + hex32(dueHigh) + ":" +
                   hex32(dueLow) + ", dpc=" + hex32(dpc) +
                   ") -> 0 (not scheduled; no timer DPC dispatch)");
            finishStdCall(esp, returnAddress, 16, 0);
            return result;
        }
        case kOrdinalObReferenceObjectByHandle: {
            std::uint32_t handle = 0;
            std::uint32_t objectType = 0;
            std::uint32_t returnedObject = 0;
            if (!readArg(0, handle) || !readArg(1, objectType) || !readArg(2, returnedObject)) {
                return result;
            }
            (void)objectType;
            // Phase 13: thread handles resolve to their guest KTHREAD/ETHREAD
            // object (nxdk GetExitCodeThread / GetThreadId dereference it).
            const std::size_t threadIndex = findThreadIndexByHandle(handle);
            if (threadIndex != static_cast<std::size_t>(-1)) {
                if (returnedObject == 0) {
                    // Optional-ish out pointer given as NULL: report an access
                    // violation instead of faulting the whole emulator.
                    addLog("[HLE] ObReferenceObjectByHandle(" + hex32(handle) +
                           ") -> STATUS_ACCESS_VIOLATION (NULL out pointer)");
                    finishStdCall(esp, returnAddress, 12, kStatusAccessViolation);
                    return result;
                }
                if (!writeU32(returnedObject, threads_[threadIndex].kthread)) {
                    result.exit = ExitReason::MemoryFault;
                    result.error = "ObReferenceObjectByHandle: output pointer out of bounds";
                    return result;
                }
                addLog("[HLE] ObReferenceObjectByHandle(" + hex32(handle) + ") -> thread " +
                       hex32(threads_[threadIndex].kthread));
                finishStdCall(esp, returnAddress, 12, kStatusSuccess);
                return result;
            }
            addLog("[HLE] ObReferenceObjectByHandle(" + hex32(handle) +
                   ") -> STATUS_NOT_SUPPORTED (no object manager)");
            finishStdCall(esp, returnAddress, 12, kStatusNotSupported);
            return result;
        }
        case kOrdinalObfDereferenceObject: {
            // FASTCALL: the object pointer is in ECX, no stack argument bytes.
            const std::uint32_t object = cpu_.ecx;
            addLog("[HLE] ObfDereferenceObject(" + hex32(object) + ") -> no-op (stub)");
            finishStdCall(esp, returnAddress, 0, 0);
            return result;
        }
        case kOrdinalPsCreateSystemThreadEx: {
            std::uint32_t threadHandlePtr = 0;
            std::uint32_t extensionSize = 0;
            std::uint32_t stackSize = 0;
            std::uint32_t tlsSize = 0;
            std::uint32_t threadIdPtr = 0;
            std::uint32_t startRoutine = 0;
            std::uint32_t startContext = 0;
            std::uint32_t createSuspended = 0;
            std::uint32_t debuggerThread = 0;
            std::uint32_t systemRoutine = 0;
            if (!readArg(0, threadHandlePtr) || !readArg(1, extensionSize) ||
                !readArg(2, stackSize) || !readArg(3, tlsSize) || !readArg(4, threadIdPtr) ||
                !readArg(5, startRoutine) || !readArg(6, startContext) ||
                !readArg(7, createSuspended) || !readArg(8, debuggerThread) ||
                !readArg(9, systemRoutine)) {
                return result;
            }
            (void)extensionSize;
            (void)createSuspended;
            (void)debuggerThread;
            if (threadHandlePtr == 0 || startRoutine == 0) {
                addLog("[HLE] PsCreateSystemThreadEx(invalid args) -> STATUS_INVALID_PARAMETER");
                finishStdCall(esp, returnAddress, 40, kStatusInvalidParameter);
                return result;
            }
            // Phase 13: cooperative guest thread. Allocate the guest stack,
            // KTHREAD/ETHREAD object, TlsData block, TLS pointer array, its own
            // KPCR/TEB page and a stub handle object on the HLE heap.
            std::uint32_t effectiveStack = stackSize != 0 ? stackSize : 0x10000U;
            effectiveStack = std::max<std::uint32_t>(effectiveStack, 0x2000U);
            effectiveStack = std::min<std::uint32_t>(effectiveStack, 0x100000U);
            effectiveStack = (effectiveStack + 0xFFFU) & ~0xFFFU;
            const std::uint32_t stackBottom =
                allocateHeap(effectiveStack, 16U, heapBase_, heapLimit_);
            const std::uint32_t kthread =
                allocateHeap(kThreadObjectSize, 16U, heapBase_, heapLimit_);
            const std::uint32_t tlsAlloc =
                allocateHeap(tlsSize + 0x30U, 16U, heapBase_, heapLimit_);
            const std::uint32_t tlsArray = allocateHeap(0x10U, 16U, heapBase_, heapLimit_);
            const std::uint32_t teb = allocateHeap(kTebSize, kTebSize, heapBase_, heapLimit_);
            const std::uint32_t handle =
                allocateHeap(8U, kDefaultPoolAlignment, heapBase_, heapLimit_);
            if (stackBottom == 0 || kthread == 0 || tlsAlloc == 0 || tlsArray == 0 ||
                teb == 0 || handle == 0) {
                addLog("[HLE] PsCreateSystemThreadEx: out of HLE heap");
                finishStdCall(esp, returnAddress, 40, kStatusNoMemory);
                return result;
            }
            const std::uint32_t stackTop = (stackBottom + effectiveStack) & ~0xFU;
            const std::uint32_t tlsData = tlsAlloc + 12U;   // 12 mod 16 (xbox ABI)
            const std::uint32_t tlsBlock = tlsAlloc + 16U;  // 16-byte aligned data
            const std::uint32_t threadId = nextThreadId_;
            nextThreadId_ += 4U;
            (void)writeU32(tlsData, tlsBlock);  // TlsData[0] = self (nxdk layout)
            (void)writeU32(tlsArray, tlsBlock);
            (void)writeU32(teb + 0x00U, 0xFFFFFFFFU);
            (void)writeU32(teb + kFsOffsetTlsArray, tlsArray);
            (void)writeU32(teb + 0x18U, teb);
            (void)writeU32(teb + 0x1CU, teb);
            (void)writeU32(teb + 0x20U, kTebProcessId);
            (void)writeU32(teb + kFsOffsetCurrentIrql, 0U);
            (void)writeU32(teb + kFsOffsetThreadObject, kthread);
            (void)writeU32(teb + 0x2CU, tlsBlock);
            (void)writeU32(kthread + kThreadOffsetStackBase, stackTop);
            (void)writeU32(kthread + kThreadOffsetStackLimit, stackBottom);
            (void)writeU32(kthread + kThreadOffsetKernelStack, stackTop);
            (void)writeU32(kthread + kThreadOffsetTlsData, tlsData);
            (void)writeU32(kthread + kThreadOffsetUniqueThread, threadId);
            std::uint32_t initialEsp = (stackTop - 0x10U) & ~0xFU;
            if (!writeU32(initialEsp, kernelTrampolineAddress(kOrdinalCairnThreadExit))) {
                result.exit = ExitReason::MemoryFault;
                result.error = "PsCreateSystemThreadEx: thread stack write failed";
                return result;
            }
            std::uint32_t entryPoint = startRoutine;
            if (systemRoutine != 0) {
                (void)writeU32(initialEsp + 4U, startRoutine);
                (void)writeU32(initialEsp + 8U, startContext);
                entryPoint = systemRoutine;
            } else {
                (void)writeU32(initialEsp + 4U, startContext);
            }
            ThreadState thread;
            thread.handle = handle;
            thread.threadId = threadId;
            thread.kthread = kthread;
            thread.tlsArray = tlsArray;
            thread.teb = teb;
            thread.stackTop = stackTop;
            thread.stackBottom = stackBottom;
            thread.cpu = CpuState{};
            thread.cpu.eip = entryPoint;
            thread.cpu.esp = initialEsp;
            thread.cpu.eflags = 0x00000202U;
            thread.cpu.fsBase = teb;
            thread.cpu.fs = 0x0038U;
            thread.cpu.stackLow = stackBottom;
            thread.cpu.stackHigh = stackTop;
            threads_.push_back(thread);
            if (!writeU32(threadHandlePtr, handle) ||
                (threadIdPtr != 0 && !writeU32(threadIdPtr, threadId))) {
                result.exit = ExitReason::MemoryFault;
                result.error = "PsCreateSystemThreadEx: output pointer out of bounds at " +
                               hex32(threadHandlePtr);
                return result;
            }
            addLog("[HLE] PsCreateSystemThreadEx(start=" + hex32(startRoutine) + ", ctx=" +
                   hex32(startContext) + ", sys=" + hex32(systemRoutine) + ") -> handle=" +
                   hex32(handle) + " tid=" + std::to_string(threadId) +
                   " stack=" + hex32(stackBottom) + ".." + hex32(stackTop));
            finishStdCall(esp, returnAddress, 40, kStatusSuccess);
            return result;
        }
        case kOrdinalPsTerminateSystemThread: {
            std::uint32_t status = 0;
            if (!readArg(0, status)) {
                return result;
            }
            addLog("[HLE] PsTerminateSystemThread(status=" + hex32(status) +
                   ") -> thread terminated");
            terminateCurrentThread(status);
            if (switchToRunnableThread(static_cast<std::size_t>(-1))) {
                return result;
            }
            result.exit = ExitReason::Halted;
            result.error.clear();
            return result;
        }
        case kOrdinalRtlAnsiStringToUnicodeString: {
            std::uint32_t destination = 0;
            std::uint32_t source = 0;
            std::uint32_t allocateDestination = 0;
            if (!readArg(0, destination) || !readArg(1, source) ||
                !readArg(2, allocateDestination)) {
                return result;
            }
            std::uint16_t sourceLength = 0;
            std::uint16_t sourceMaximum = 0;
            std::uint32_t sourceBuffer = 0;
            if (!readU16(source, sourceLength) || !readU16(source + 2U, sourceMaximum) ||
                !readU32(source + 4U, sourceBuffer)) {
                result.exit = ExitReason::MemoryFault;
                result.error = "RtlAnsiStringToUnicodeString: source descriptor out of bounds";
                return result;
            }
            (void)sourceMaximum;
            const std::uint32_t charCount = sourceLength;
            if (charCount > 32767U) {
                finishStdCall(esp, returnAddress, 12, kStatusInvalidParameter);
                return result;
            }
            std::string ansi;
            ansi.reserve(charCount);
            for (std::uint32_t i = 0; i < charCount; ++i) {
                std::uint8_t ch = 0;
                if (!readU8(sourceBuffer + i, ch)) {
                    result.exit = ExitReason::MemoryFault;
                    result.error = "RtlAnsiStringToUnicodeString: source buffer out of bounds at " +
                                   hex32(sourceBuffer);
                    return result;
                }
                ansi.push_back(static_cast<char>(ch));
            }
            const std::uint32_t neededBytes = charCount * 2U + 2U;
            std::uint32_t destinationBuffer = 0;
            std::uint16_t destinationMaximum = 0;
            bool allocated = false;
            if (allocateDestination != 0) {
                destinationBuffer = allocateHeap(neededBytes, kDefaultPoolAlignment, heapBase_, heapLimit_);
                if (destinationBuffer == 0) {
                    addLog("[HLE] RtlAnsiStringToUnicodeString -> STATUS_NO_MEMORY");
                    finishStdCall(esp, returnAddress, 12, kStatusNoMemory);
                    return result;
                }
                destinationMaximum = static_cast<std::uint16_t>(neededBytes);
                allocated = true;
            } else {
                if (!readU16(destination + 2U, destinationMaximum) ||
                    !readU32(destination + 4U, destinationBuffer)) {
                    result.exit = ExitReason::MemoryFault;
                    result.error = "RtlAnsiStringToUnicodeString: destination descriptor out of bounds";
                    return result;
                }
                if (destinationBuffer == 0 || destinationMaximum < neededBytes) {
                    addLog("[HLE] RtlAnsiStringToUnicodeString -> STATUS_BUFFER_TOO_SMALL");
                    finishStdCall(esp, returnAddress, 12, kStatusBufferTooSmall);
                    return result;
                }
            }
            for (std::uint32_t i = 0; i < charCount; ++i) {
                if (!writeU16(destinationBuffer + i * 2U,
                              static_cast<std::uint16_t>(static_cast<std::uint8_t>(ansi[i])))) {
                    result.exit = ExitReason::MemoryFault;
                    result.error = "RtlAnsiStringToUnicodeString: destination buffer out of bounds";
                    return result;
                }
            }
            if (!writeU16(destinationBuffer + charCount * 2U, 0) ||
                !writeU16(destination, static_cast<std::uint16_t>(charCount * 2U)) ||
                !writeU16(destination + 2U, destinationMaximum) ||
                !writeU32(destination + 4U, destinationBuffer)) {
                result.exit = ExitReason::MemoryFault;
                result.error = "RtlAnsiStringToUnicodeString: destination descriptor out of bounds";
                return result;
            }
            addLog("[HLE] RtlAnsiStringToUnicodeString -> \"" + ansi + "\" (" +
                   (allocated ? "allocated" : "caller buffer") + ")");
            finishStdCall(esp, returnAddress, 12, kStatusSuccess);
            return result;
        }
        case kOrdinalRtlAppendStringToString: {
            std::uint32_t destination = 0;
            std::uint32_t source = 0;
            if (!readArg(0, destination) || !readArg(1, source)) {
                return result;
            }
            std::uint16_t destLength = 0;
            std::uint16_t destMaximum = 0;
            std::uint32_t destBuffer = 0;
            std::uint16_t srcLength = 0;
            std::uint32_t srcBuffer = 0;
            if (!readU16(destination, destLength) || !readU16(destination + 2U, destMaximum) ||
                !readU32(destination + 4U, destBuffer) || !readU16(source, srcLength) ||
                !readU32(source + 4U, srcBuffer)) {
                result.exit = ExitReason::MemoryFault;
                result.error = "RtlAppendStringToString: string descriptor out of bounds";
                return result;
            }
            const std::uint32_t combined = static_cast<std::uint32_t>(destLength) + srcLength;
            if (destBuffer == 0 || combined + 1U > destMaximum) {
                addLog("[HLE] RtlAppendStringToString -> STATUS_BUFFER_TOO_SMALL");
                finishStdCall(esp, returnAddress, 8, kStatusBufferTooSmall);
                return result;
            }
            for (std::uint32_t i = 0; i < srcLength; ++i) {
                std::uint8_t ch = 0;
                if (!readU8(srcBuffer + i, ch) ||
                    !writeU8(destBuffer + destLength + i, ch)) {
                    result.exit = ExitReason::MemoryFault;
                    result.error = "RtlAppendStringToString: string buffer out of bounds";
                    return result;
                }
            }
            if (!writeU8(destBuffer + combined, 0) ||
                !writeU16(destination, static_cast<std::uint16_t>(combined))) {
                result.exit = ExitReason::MemoryFault;
                result.error = "RtlAppendStringToString: destination out of bounds";
                return result;
            }
            addLog("[HLE] RtlAppendStringToString -> length=" + std::to_string(combined));
            finishStdCall(esp, returnAddress, 8, kStatusSuccess);
            return result;
        }
        case kOrdinalRtlFreeAnsiString: {
            std::uint32_t ansiString = 0;
            if (!readArg(0, ansiString)) {
                return result;
            }
            std::uint32_t buffer = 0;
            if (!readU32(ansiString + 4U, buffer)) {
                result.exit = ExitReason::MemoryFault;
                result.error = "RtlFreeAnsiString: descriptor out of bounds at " + hex32(ansiString);
                return result;
            }
            bool freed = false;
            if (buffer != 0) {
                freed = freeHeap(buffer);
                if (freed) {
                    memory_.invalidateCodeCacheAll();
                }
            }
            if (!writeZeros(ansiString, 8)) {
                result.exit = ExitReason::MemoryFault;
                result.error = "RtlFreeAnsiString: descriptor out of bounds at " + hex32(ansiString);
                return result;
            }
            addLog(std::string("[HLE] RtlFreeAnsiString(") + hex32(buffer) + ") -> " +
                   (buffer == 0 ? "empty" : (freed ? "freed" : "ignored unknown pointer")));
            finishStdCall(esp, returnAddress, 4, 0);
            return result;
        }
        case kOrdinalRtlSnprintf: {
            std::uint32_t destination = 0;
            std::uint32_t size = 0;
            std::uint32_t formatAddress = 0;
            if (!readArg(0, destination) || !readArg(1, size) || !readArg(2, formatAddress)) {
                return result;
            }
            std::string format;
            if (formatAddress == 0 || !readCString(formatAddress, 1024, format)) {
                result.exit = ExitReason::MemoryFault;
                result.error = "RtlSnprintf: format string read out of bounds at " + hex32(formatAddress);
                return result;
            }
            const std::size_t maxOutput =
                (size > 1U) ? std::min<std::size_t>(static_cast<std::size_t>(size - 1U), 1024U) : 0U;
            std::string output;
            std::string formatError;
            if (!formatPrintf(format, esp, 3, maxOutput, "RtlSnprintf", output, formatError)) {
                result.exit = ExitReason::MemoryFault;
                result.error = formatError;
                return result;
            }
            if (destination != 0 && size > 0) {
                for (std::size_t i = 0; i < output.size(); ++i) {
                    if (!writeU8(destination + static_cast<std::uint32_t>(i),
                                 static_cast<std::uint8_t>(output[i]))) {
                        result.exit = ExitReason::MemoryFault;
                        result.error = "RtlSnprintf: destination buffer out of bounds at " + hex32(destination);
                        return result;
                    }
                }
                if (!writeU8(destination + static_cast<std::uint32_t>(output.size()), 0)) {
                    result.exit = ExitReason::MemoryFault;
                    result.error = "RtlSnprintf: destination buffer out of bounds at " + hex32(destination);
                    return result;
                }
            }
            addLog("[HLE] RtlSnprintf(\"" + format + "\") -> \"" + output + "\"");
            // CDECL: the caller removes the arguments, only the return address
            // is popped by the HLE.
            finishStdCall(esp, returnAddress, 0, static_cast<std::uint32_t>(output.size()));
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
            // Phase 21: the Input Demo polls CairnXidRead in a tight loop
            // (~978k lines on the Galaxy A15). Only the first 3 calls build
            // the detailed line; later calls are folded with integer counters
            // only (no std::string / snprintf allocation per call).
            if (throttleHotLog(HotLogKind::XidRead)) {
                addLog("[XID] CairnXidRead(" + hex32(out) + ") -> " +
                       (input_ != nullptr ? gamepadSummary(state) : std::string("no input attached")));
            }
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
        case kOrdinalCairnAudioSubmit: {
            // Phase-8 CAIRNX audio hook (NOT a real xboxkrnl export): copies
            // interleaved signed 16-bit stereo PCM from guest RAM and submits
            // it to the attached 48 kHz AudioBuffer (linear resample if the
            // guest rate differs).
            std::uint32_t pcmAddress = 0;
            std::uint32_t frames = 0;
            std::uint32_t sampleRate = 0;
            if (!readArg(0, pcmAddress) || !readArg(1, frames) || !readArg(2, sampleRate)) {
                return result;
            }
            if (audio_ == nullptr) {
                addLog("[AUDIO] CairnAudioSubmit: no audio buffer attached");
                finishStdCall(esp, returnAddress, 12, 0);
                return result;
            }
            if (sampleRate == 0) {
                sampleRate = kAudioSampleRate;
            }
            constexpr std::uint32_t kMaxSubmitFrames = kAudioSampleRate * 10U;  // 10 s safety cap
            if (pcmAddress == 0 || frames == 0 || frames > kMaxSubmitFrames ||
                sampleRate < ApuState::kMinSampleRate || sampleRate > ApuState::kMaxSampleRate) {
                addLog("[AUDIO] CairnAudioSubmit: invalid request frames=" + std::to_string(frames) +
                       " rate=" + std::to_string(sampleRate));
                finishStdCall(esp, returnAddress, 12, 0);
                return result;
            }
            const std::uint64_t bytes =
                static_cast<std::uint64_t>(frames) * static_cast<std::uint64_t>(kAudioBytesPerFrame);
            const std::uint64_t end = static_cast<std::uint64_t>(pcmAddress) + bytes;
            if (bytes > memory_.size() || end > memory_.size()) {
                addLog("[AUDIO] CairnAudioSubmit: guest buffer out of bounds at " +
                       hex32(pcmAddress));
                finishStdCall(esp, returnAddress, 12, 0);
                return result;
            }
            std::vector<int16_t> pcm(static_cast<std::size_t>(frames) * kAudioChannels);
            if (!memory_.read(pcmAddress,
                              std::span<std::byte>(reinterpret_cast<std::byte*>(pcm.data()),
                                                   static_cast<std::size_t>(bytes)))) {
                addLog("[AUDIO] CairnAudioSubmit: guest buffer unreadable at " +
                       hex32(pcmAddress));
                finishStdCall(esp, returnAddress, 12, 0);
                return result;
            }
            apu_.setEnabled(true);
            apu_.setSampleRate(sampleRate);
            std::size_t written = 0;
            if (sampleRate == kAudioSampleRate) {
                written = audio_->writeSamples(pcm.data(), static_cast<std::size_t>(frames));
            } else {
                const std::vector<int16_t> resampled =
                    resampleStereoLinear(pcm.data(), static_cast<std::size_t>(frames), sampleRate,
                                         kAudioSampleRate);
                written = audio_->writeSamples(resampled.data(), resampled.size() / kAudioChannels);
            }
            ++audioSubmitCount_;
            if (throttleHotLog(HotLogKind::AudioSubmit)) {
                addLog("[AUDIO] CairnAudioSubmit(frames=" + std::to_string(frames) + ", rate=" +
                       std::to_string(sampleRate) + ") -> " + std::to_string(written) +
                       " frames @48kHz");
            }
            finishStdCall(esp, returnAddress, 12, static_cast<std::uint32_t>(written));
            return result;
        }
        case kOrdinalCairnAudioTone: {
            // Phase-8 CAIRNX audio hook (NOT a real xboxkrnl export): generates
            // a sine test tone from frequency and duration and queues it into
            // the attached AudioBuffer.
            std::uint32_t freqHz = 0;
            std::uint32_t durationMs = 0;
            if (!readArg(0, freqHz) || !readArg(1, durationMs)) {
                return result;
            }
            if (audio_ == nullptr) {
                addLog("[AUDIO] CairnAudioTone: no audio buffer attached");
                finishStdCall(esp, returnAddress, 8, 0);
                return result;
            }
            constexpr std::uint32_t kMaxToneDurationMs = 5000U;
            const std::uint32_t freq = std::clamp<std::uint32_t>(freqHz, 20U, 20000U);
            const std::uint32_t duration = std::min<std::uint32_t>(durationMs, kMaxToneDurationMs);
            if (duration == 0) {
                addLog("[AUDIO] CairnAudioTone: zero duration");
                finishStdCall(esp, returnAddress, 8, 0);
                return result;
            }
            apu_.setEnabled(true);
            apu_.setSampleRate(kAudioSampleRate);
            const std::size_t written = audio_->generateTestTone(freq, duration);
            ++audioToneCount_;
            if (throttleHotLog(HotLogKind::AudioTone)) {
                addLog("[AUDIO] CairnAudioTone(freq=" + std::to_string(freq) + " Hz, ms=" +
                       std::to_string(duration) + ") -> " + std::to_string(written) + " frames");
            }
            finishStdCall(esp, returnAddress, 8, static_cast<std::uint32_t>(written));
            return result;
        }
        case kOrdinalNtCreateMutant: {
            std::uint32_t handlePtr = 0;
            std::uint32_t objectAttributes = 0;
            std::uint32_t initialOwner = 0;
            if (!readArg(0, handlePtr) || !readArg(1, objectAttributes) || !readArg(2, initialOwner)) {
                return result;
            }
            if (handlePtr == 0) {
                finishStdCall(esp, returnAddress, 12, kStatusAccessViolation);
                return result;
            }
            const std::uint32_t handle = allocateHeap(8U, kDefaultPoolAlignment, heapBase_, heapLimit_);
            if (handle == 0 || !writeU32(handlePtr, handle)) {
                finishStdCall(esp, returnAddress, 12, handle == 0 ? kStatusNoMemory : kStatusAccessViolation);
                return result;
            }
            addLog("[HLE] NtCreateMutant(owner=" + std::to_string(initialOwner) + ") -> handle " + hex32(handle));
            finishStdCall(esp, returnAddress, 12, kStatusSuccess);
            return result;
        }
        case kOrdinalXcSHAInit: {
            std::uint32_t context = 0;
            if (!readArg(0, context)) {
                return result;
            }
            std::array<std::uint8_t, kShaContextSize> raw{};
            const std::uint32_t initial[5] = {0x67452301U, 0xEFCDAB89U, 0x98BADCFEU, 0x10325476U, 0xC3D2E1F0U};
            for (int i = 0; i < 5; ++i) {
                raw[i * 4] = static_cast<std::uint8_t>(initial[i] & 0xFFU);
                raw[i * 4 + 1] = static_cast<std::uint8_t>((initial[i] >> 8) & 0xFFU);
                raw[i * 4 + 2] = static_cast<std::uint8_t>((initial[i] >> 16) & 0xFFU);
                raw[i * 4 + 3] = static_cast<std::uint8_t>((initial[i] >> 24) & 0xFFU);
            }
            if (!memory_.write(context, std::span<const std::byte>(reinterpret_cast<const std::byte*>(raw.data()), raw.size()))) {
                result.exit = ExitReason::MemoryFault;
                result.error = "XcSHAInit: context out of bounds at " + hex32(context);
                return result;
            }
            finishStdCall(esp, returnAddress, 4, 0);
            return result;
        }
        case kOrdinalXcSHAUpdate: {
            std::uint32_t context = 0, input = 0, length = 0;
            if (!readArg(0, context) || !readArg(1, input) || !readArg(2, length)) {
                return result;
            }
            std::array<std::uint8_t, kShaContextSize> raw{};
            if (!memory_.read(context, std::span<std::byte>(reinterpret_cast<std::byte*>(raw.data()), raw.size()))) {
                result.exit = ExitReason::MemoryFault;
                result.error = "XcSHAUpdate: context out of bounds at " + hex32(context);
                return result;
            }
            std::uint32_t h[5];
            for (int i = 0; i < 5; ++i) {
                h[i] = static_cast<std::uint32_t>(raw[i * 4]) |
                       (static_cast<std::uint32_t>(raw[i * 4 + 1]) << 8) |
                       (static_cast<std::uint32_t>(raw[i * 4 + 2]) << 16) |
                       (static_cast<std::uint32_t>(raw[i * 4 + 3]) << 24);
            }
            std::uint64_t total = 0;
            for (int i = 0; i < 8; ++i) {
                total |= static_cast<std::uint64_t>(raw[20 + i]) << (8 * i);
            }
            std::uint32_t used = static_cast<std::uint32_t>(total % 64ULL);
            for (std::uint32_t i = 0; i < length; ++i) {
                std::uint8_t byte = 0;
                if (!memory_.read(input + i, std::span<std::byte>(reinterpret_cast<std::byte*>(&byte), 1))) {
                    result.exit = ExitReason::MemoryFault;
                    result.error = "XcSHAUpdate: input out of bounds at " + hex32(input + i);
                    return result;
                }
                raw[28 + used] = byte;
                ++used;
                ++total;
                if (used == 64U) {
                    sha1Block(h, raw.data() + 28);
                    used = 0;
                }
            }
            for (int i = 0; i < 5; ++i) {
                raw[i * 4] = static_cast<std::uint8_t>(h[i] & 0xFFU);
                raw[i * 4 + 1] = static_cast<std::uint8_t>((h[i] >> 8) & 0xFFU);
                raw[i * 4 + 2] = static_cast<std::uint8_t>((h[i] >> 16) & 0xFFU);
                raw[i * 4 + 3] = static_cast<std::uint8_t>((h[i] >> 24) & 0xFFU);
            }
            for (int i = 0; i < 8; ++i) {
                raw[20 + i] = static_cast<std::uint8_t>((total >> (8 * i)) & 0xFFU);
            }
            if (!memory_.write(context, std::span<const std::byte>(reinterpret_cast<const std::byte*>(raw.data()), raw.size()))) {
                result.exit = ExitReason::MemoryFault;
                result.error = "XcSHAUpdate: context write out of bounds";
                return result;
            }
            addLog("[HLE] XcSHAUpdate(len=" + std::to_string(length) + ")");
            finishStdCall(esp, returnAddress, 12, 0);
            return result;
        }
        case kOrdinalXcSHAFinal: {
            std::uint32_t context = 0, digestPtr = 0;
            if (!readArg(0, context) || !readArg(1, digestPtr)) {
                return result;
            }
            std::uint8_t digest[20] = {};
            sha1Process(memory_, context, digest);
            if (!memory_.write(digestPtr, std::span<const std::byte>(reinterpret_cast<const std::byte*>(digest), sizeof(digest)))) {
                result.exit = ExitReason::MemoryFault;
                result.error = "XcSHAFinal: digest out of bounds at " + hex32(digestPtr);
                return result;
            }
            addLog("[HLE] XcSHAFinal -> " + hex32(static_cast<std::uint32_t>(digest[0]) | (digest[1] << 8) | (digest[2] << 16) | (static_cast<std::uint32_t>(digest[3]) << 24)));
            finishStdCall(esp, returnAddress, 8, 0);
            return result;
        }
        case kOrdinalExQueryNonVolatileSetting: {
            std::uint32_t index = 0, typePtr = 0, valuePtr = 0, valueLength = 0, resultLengthPtr = 0;
            if (!readArg(0, index) || !readArg(1, typePtr) || !readArg(2, valuePtr) ||
                !readArg(3, valueLength) || !readArg(4, resultLengthPtr)) {
                return result;
            }
            if (index != 0xFFFFU) {
                addLog("[HLE] ExQueryNonVolatileSetting(" + hex32(index) + ") -> STATUS_OBJECT_NAME_NOT_FOUND");
                finishStdCall(esp, returnAddress, 20, kStatusObjectNameNotFound);
                return result;
            }
            // 0xFFFF asks for the raw 256-byte EEPROM block. nxdk's rand_s()
            // hashes it as entropy, so return a deterministic all-zero block.
            const std::uint32_t written = std::min<std::uint32_t>(valueLength, 256U);
            if (!writeZeros(valuePtr, written) ||
                (typePtr != 0 && !writeU32(typePtr, 3U)) ||  // REG_BINARY
                !writeU32(resultLengthPtr, written)) {
                result.exit = ExitReason::MemoryFault;
                result.error = "ExQueryNonVolatileSetting: output out of bounds";
                return result;
            }
            addLog("[HLE] ExQueryNonVolatileSetting(0xFFFF) -> " + std::to_string(written) + " bytes (stub EEPROM)");
            finishStdCall(esp, returnAddress, 20, kStatusSuccess);
            return result;
        }
        case kOrdinalKeGetCurrentThread: {
            const std::uint32_t kthread = currentKthread();
            addLog("[HLE] KeGetCurrentThread() -> " + hex32(kthread));
            finishStdCall(esp, returnAddress, 0, kthread);
            return result;
        }
        case kOrdinalInterlockedExchange: {
            // FASTCALL: ECX = PLONG Target, EDX = LONG Value, no stack args.
            const std::uint32_t target = cpu_.ecx;
            const std::uint32_t value = cpu_.edx;
            std::uint32_t previous = 0;
            if (target == 0 || !readU32(target, previous) || !writeU32(target, value)) {
                result.exit = ExitReason::MemoryFault;
                result.error = "InterlockedExchange: target out of bounds at " + hex32(target);
                return result;
            }
            finishStdCall(esp, returnAddress, 0, previous);
            return result;
        }
        case kOrdinalRtlInitializeCriticalSection: {
            std::uint32_t section = 0;
            if (!readArg(0, section)) {
                return result;
            }
            // Xbox RTL_CRITICAL_SECTION is 24 bytes (DISPATCHER_HEADER + counts).
            // Single-CPU cooperative threads never preempt inside the section,
            // so zero-initializing it is a faithful non-contended lock.
            if (section != 0) {
                (void)writeZeros(section, 24U);
            }
            addLog("[HLE] RtlInitializeCriticalSection(" + hex32(section) + ")");
            finishStdCall(esp, returnAddress, 4, 0);
            return result;
        }
        case kOrdinalRtlEnterCriticalSection: {
            std::uint32_t section = 0;
            if (!readArg(0, section)) {
                return result;
            }
            finishStdCall(esp, returnAddress, 4, 0);
            return result;
        }
        case kOrdinalRtlLeaveCriticalSection: {
            std::uint32_t section = 0;
            if (!readArg(0, section)) {
                return result;
            }
            finishStdCall(esp, returnAddress, 4, 0);
            return result;
        }
        case kOrdinalRtlTryEnterCriticalSection: {
            std::uint32_t section = 0;
            if (!readArg(0, section)) {
                return result;
            }
            finishStdCall(esp, returnAddress, 4, 1);
            return result;
        }
        case kOrdinalRtlNtStatusToDosError: {
            std::uint32_t status = 0;
            if (!readArg(0, status)) {
                return result;
            }
            std::uint32_t dosError = 317U;  // ERROR_MR_MID_NOT_FOUND
            switch (status) {
                case kStatusSuccess: dosError = 0U; break;
                case kStatusObjectNameNotFound: dosError = 2U; break;
                case kStatusAccessViolation:
                case kStatusAccessDenied: dosError = 5U; break;
                case kStatusInvalidHandle: dosError = 6U; break;
                case kStatusNoMemory: dosError = 8U; break;
                case kStatusInvalidParameter: dosError = 87U; break;
                case kStatusObjectNameCollision: dosError = 183U; break;
                case kStatusNotSupported: dosError = 50U; break;
                default: break;
            }
            finishStdCall(esp, returnAddress, 4, dosError);
            return result;
        }
        case kOrdinalRtlRaiseException: {
            std::uint32_t record = 0;
            if (!readArg(0, record)) {
                return result;
            }
            addLog("[HLE] RtlRaiseException(" + hex32(record) +
                   ") -> SEH dispatch not implemented");
            result.exit = ExitReason::UnimplementedKernelCall;
            result.error = "RtlRaiseException: SEH exception dispatch is not implemented";
            return result;
        }
        case kOrdinalNtCreateEvent: {
            std::uint32_t handlePtr = 0, objectAttributes = 0, eventType = 0, initialState = 0;
            if (!readArg(0, handlePtr) || !readArg(1, objectAttributes) ||
                !readArg(2, eventType) || !readArg(3, initialState)) {
                return result;
            }
            (void)objectAttributes;
            const std::uint32_t handle = allocateHeap(16U, kDefaultPoolAlignment, heapBase_, heapLimit_);
            if (handle == 0 || handlePtr == 0 || !writeU32(handlePtr, handle)) {
                finishStdCall(esp, returnAddress, 16,
                              handle == 0 ? kStatusNoMemory : kStatusAccessViolation);
                return result;
            }
            (void)writeU8(handle, static_cast<std::uint8_t>(eventType & 0xFFU));
            (void)writeU32(handle + 4U, initialState != 0 ? 1U : 0U);
            events_[handle] = (initialState != 0);
            addLog("[HLE] NtCreateEvent(type=" + std::to_string(eventType) + ", state=" +
                   std::to_string(initialState) + ") -> handle " + hex32(handle));
            finishStdCall(esp, returnAddress, 16, kStatusSuccess);
            return result;
        }
        case kOrdinalNtSetEvent: {
            std::uint32_t handle = 0, prevStatePtr = 0;
            if (!readArg(0, handle) || !readArg(1, prevStatePtr)) {
                return result;
            }
            const bool previous = eventState(handle);
            events_[handle] = true;
            if (prevStatePtr != 0) {
                (void)writeU32(prevStatePtr, previous ? 1U : 0U);
            }
            wakeThreadsWaitingOn(handle);
            addLog("[HLE] NtSetEvent(" + hex32(handle) + ") -> " + (previous ? "1" : "0"));
            finishStdCall(esp, returnAddress, 8, kStatusSuccess);
            return result;
        }
        case kOrdinalNtClearEvent: {
            std::uint32_t handle = 0;
            if (!readArg(0, handle)) {
                return result;
            }
            events_[handle] = false;
            addLog("[HLE] NtClearEvent(" + hex32(handle) + ")");
            finishStdCall(esp, returnAddress, 4, kStatusSuccess);
            return result;
        }
        case kOrdinalNtPulseEvent: {
            std::uint32_t handle = 0, prevStatePtr = 0;
            if (!readArg(0, handle) || !readArg(1, prevStatePtr)) {
                return result;
            }
            const bool previous = eventState(handle);
            events_[handle] = false;
            if (prevStatePtr != 0) {
                (void)writeU32(prevStatePtr, previous ? 1U : 0U);
            }
            wakeThreadsWaitingOn(handle);
            if (throttleRepeatLog(RepeatLogKind::EventPulse)) {
                addLog("[HLE] NtPulseEvent(" + hex32(handle) + ") -> " + (previous ? "1" : "0"));
            }
            finishStdCall(esp, returnAddress, 8, kStatusSuccess);
            return result;
        }
        case kOrdinalNtReleaseMutant: {
            std::uint32_t handle = 0, prevCountPtr = 0;
            if (!readArg(0, handle) || !readArg(1, prevCountPtr)) {
                return result;
            }
            if (prevCountPtr != 0) {
                (void)writeU32(prevCountPtr, 0U);
            }
            addLog("[HLE] NtReleaseMutant(" + hex32(handle) + ")");
            finishStdCall(esp, returnAddress, 8, kStatusSuccess);
            return result;
        }
        case kOrdinalNtCreateSemaphore: {
            std::uint32_t handlePtr = 0, objectAttributes = 0, initialCount = 0, limit = 0;
            if (!readArg(0, handlePtr) || !readArg(1, objectAttributes) ||
                !readArg(2, initialCount) || !readArg(3, limit)) {
                return result;
            }
            (void)objectAttributes;
            const std::uint32_t handle = allocateHeap(16U, kDefaultPoolAlignment, heapBase_, heapLimit_);
            if (handle == 0 || handlePtr == 0 || !writeU32(handlePtr, handle)) {
                finishStdCall(esp, returnAddress, 16,
                              handle == 0 ? kStatusNoMemory : kStatusAccessViolation);
                return result;
            }
            (void)writeU32(handle, initialCount);
            (void)writeU32(handle + 4U, limit);
            addLog("[HLE] NtCreateSemaphore(count=" + std::to_string(initialCount) + ", limit=" +
                   std::to_string(limit) + ") -> handle " + hex32(handle));
            finishStdCall(esp, returnAddress, 16, kStatusSuccess);
            return result;
        }
        case kOrdinalNtReleaseSemaphore: {
            std::uint32_t handle = 0, releaseCount = 0, prevCountPtr = 0;
            if (!readArg(0, handle) || !readArg(1, releaseCount) || !readArg(2, prevCountPtr)) {
                return result;
            }
            if (prevCountPtr != 0) {
                (void)writeU32(prevCountPtr, 0U);
            }
            finishStdCall(esp, returnAddress, 12, kStatusSuccess);
            return result;
        }
        case kOrdinalNtWaitForSingleObject: {
            std::uint32_t handle = 0, alertable = 0, timeoutPtr = 0;
            if (!readArg(0, handle) || !readArg(1, alertable) || !readArg(2, timeoutPtr)) {
                return result;
            }
            (void)alertable;
            (void)timeoutPtr;
            const std::size_t target = findThreadIndexByHandle(handle);
            if (target == static_cast<std::size_t>(-1)) {
                // Phase 14: a real event object (NtCreateEvent) blocks the
                // calling thread until it is pulsed/set (pbkit's VBlank event).
                if (events_.find(handle) != events_.end() && !events_[handle]) {
                    finishStdCall(esp, returnAddress, 12, kStatusSuccess);
                    if (currentThread_ < threads_.size()) {
                        threads_[currentThread_].blocked = true;
                        threads_[currentThread_].waitHandle = handle;
                        threads_[currentThread_].cpu = cpu_;
                    }
                    if (switchToRunnableThread(currentThread_)) {
                        return result;
                    }
                    // No runnable thread: the runtime advances device time and
                    // delivers the GPU interrupt that eventually pulses us.
                    result.idle = true;
                    if (throttleRepeatLog(RepeatLogKind::EventWaitIdle)) {
                        addLog("[HLE] NtWaitForSingleObject(" + hex32(handle) + ") -> blocked on event (idle)");
                    }
                    return result;
                }
                // Files and unknown stub handles are already signaled.
                addLog("[HLE] NtWaitForSingleObject(" + hex32(handle) + ") -> success (non-thread)");
                finishStdCall(esp, returnAddress, 12, kStatusSuccess);
                return result;
            }
            if (target == currentThread_ || threads_[target].terminated) {
                addLog("[HLE] NtWaitForSingleObject(" + hex32(handle) + ") -> success (immediate)");
                finishStdCall(esp, returnAddress, 12, kStatusSuccess);
                if (target == currentThread_ && switchToRunnableThread(static_cast<std::size_t>(-1))) {
                    return result;
                }
                return result;
            }
            // Block the current thread until the target terminates, then run
            // the target thread immediately (cooperative hand-off).
            addLog("[HLE] NtWaitForSingleObject(" + hex32(handle) + ") -> block thread " +
                   std::to_string(threads_[currentThread_].threadId) + ", switch to " +
                   std::to_string(threads_[target].threadId));
            finishStdCall(esp, returnAddress, 12, kStatusSuccess);
            threads_[currentThread_].cpu = cpu_;
            threads_[currentThread_].blocked = true;
            threads_[currentThread_].waitHandle = handle;
            if (!threads_[target].blocked) {
                currentThread_ = target;
                cpu_ = threads_[target].cpu;
                return result;
            }
            if (switchToRunnableThread(target)) {
                return result;
            }
            result.exit = ExitReason::Halted;
            result.error = "all guest threads are blocked";
            return result;
        }
        case kOrdinalNtYieldExecution: {
            // Yield to the next runnable thread when one exists.
            finishStdCall(esp, returnAddress, 0, 0);
            (void)switchToRunnableThread(static_cast<std::size_t>(-1));
            return result;
        }
        case kOrdinalKeSetBasePriorityThread: {
            std::uint32_t thread = 0, priority = 0;
            if (!readArg(0, thread) || !readArg(1, priority)) {
                return result;
            }
            finishStdCall(esp, returnAddress, 8, 0);
            return result;
        }
        case kOrdinalNtWaitForSingleObjectEx: {
            std::uint32_t handle = 0, alertable = 0, timeoutPtr = 0, extra = 0;
            if (!readArg(0, handle) || !readArg(1, alertable) || !readArg(2, timeoutPtr) ||
                !readArg(3, extra)) {
                return result;
            }
            (void)alertable;
            (void)timeoutPtr;
            (void)extra;
            if (throttleHotLog(HotLogKind::WaitSingleEx)) {
                addLog("[HLE] NtWaitForSingleObjectEx(" + hex32(handle) + ") -> success (stub)");
            }
            finishStdCall(esp, returnAddress, 16, kStatusSuccess);
            return result;
        }
        case kOrdinalNtWaitForMultipleObjectsEx: {
            std::uint32_t count = 0, handles = 0, waitType = 0, alertable = 0, timeoutPtr = 0;
            if (!readArg(0, count) || !readArg(1, handles) || !readArg(2, waitType) ||
                !readArg(3, alertable) || !readArg(4, timeoutPtr)) {
                return result;
            }
            if (throttleHotLog(HotLogKind::WaitMultipleEx)) {
                addLog("[HLE] NtWaitForMultipleObjectsEx(count=" + std::to_string(count) +
                       ") -> success (stub)");
            }
            finishStdCall(esp, returnAddress, 20, kStatusSuccess);
            return result;
        }
        case kOrdinalNtOpenSymbolicLinkObject: {
            std::uint32_t handlePtr = 0, objectAttributes = 0;
            if (!readArg(0, handlePtr) || !readArg(1, objectAttributes)) {
                return result;
            }
            // Xbox OBJECT_ATTRIBUTES: +0 RootDirectory, +4 ObjectName (PANSI_STRING), +8 Attributes.
            std::uint32_t nameDescriptor = 0;
            if (objectAttributes == 0 || !readU32(objectAttributes + 4U, nameDescriptor) ||
                nameDescriptor == 0) {
                finishStdCall(esp, returnAddress, 8, kStatusInvalidParameter);
                return result;
            }
            std::uint16_t nameLength = 0;
            std::uint32_t nameBuffer = 0;
            if (!readU16(nameDescriptor, nameLength) || !readU32(nameDescriptor + 4U, nameBuffer)) {
                result.exit = ExitReason::MemoryFault;
                result.error = "NtOpenSymbolicLinkObject: name descriptor out of bounds";
                return result;
            }
            std::string name;
            for (std::uint32_t i = 0; i < nameLength && i < 64U; ++i) {
                std::uint8_t ch = 0;
                if (!readU8(nameBuffer + i, ch)) {
                    break;
                }
                name.push_back(static_cast<char>(ch));
            }
            // "\??\X:" drive symbolic links. Report the drives CAIRNX exposes:
            // T:/U: (memory VFS), D: only when a .xiso is mounted, and the
            // standard Xbox C:/E:/X:/Y:/Z: letters so libc path probing works.
            bool exists = false;
            const char drive = name.size() >= 4U ? name[4] : '\0';
            if (name.rfind("\\??\\", 0) == 0 && name.size() >= 5U) {
                switch (drive) {
                    case 'D': exists = (vfs_ != nullptr && vfs_->discMounted()); break;
                    case 'T':
                    case 'U':
                    case 'C':
                    case 'E':
                    case 'X':
                    case 'Y':
                    case 'Z': exists = true; break;
                    default: break;
                }
            }
            if (!exists) {
                addLog("[HLE] NtOpenSymbolicLinkObject(" + name + ") -> STATUS_OBJECT_NAME_NOT_FOUND");
                finishStdCall(esp, returnAddress, 8, kStatusObjectNameNotFound);
                return result;
            }
            const std::uint32_t handle = allocateHeap(8U, kDefaultPoolAlignment, heapBase_, heapLimit_);
            if (handle == 0 || handlePtr == 0 || !writeU32(handlePtr, handle)) {
                finishStdCall(esp, returnAddress, 8,
                              handle == 0 ? kStatusNoMemory : kStatusAccessViolation);
                return result;
            }
            addLog("[HLE] NtOpenSymbolicLinkObject(" + name + ") -> handle " + hex32(handle));
            finishStdCall(esp, returnAddress, 8, kStatusSuccess);
            return result;
        }
        case kOrdinalIoCreateSymbolicLink: {
            std::uint32_t link = 0, target = 0;
            if (!readArg(0, link) || !readArg(1, target)) {
                return result;
            }
            addLog("[HLE] IoCreateSymbolicLink -> STATUS_SUCCESS (stub)");
            finishStdCall(esp, returnAddress, 8, kStatusSuccess);
            return result;
        }
        case kOrdinalIoDeleteSymbolicLink: {
            std::uint32_t link = 0;
            if (!readArg(0, link)) {
                return result;
            }
            finishStdCall(esp, returnAddress, 4, kStatusSuccess);
            return result;
        }
        case kOrdinalNtOpenDirectoryObject: {
            std::uint32_t handlePtr = 0, objectAttributes = 0;
            if (!readArg(0, handlePtr) || !readArg(1, objectAttributes)) {
                return result;
            }
            const std::uint32_t handle = allocateHeap(8U, kDefaultPoolAlignment, heapBase_, heapLimit_);
            if (handle == 0 || handlePtr == 0 || !writeU32(handlePtr, handle)) {
                finishStdCall(esp, returnAddress, 8,
                              handle == 0 ? kStatusNoMemory : kStatusAccessViolation);
                return result;
            }
            addLog("[HLE] NtOpenDirectoryObject -> handle " + hex32(handle));
            finishStdCall(esp, returnAddress, 8, kStatusSuccess);
            return result;
        }
        case kOrdinalNtQueryDirectoryObject: {
            // 7 args (24 bytes on Xbox; see xboxkrnl.h): empty directory listing.
            addLog("[HLE] NtQueryDirectoryObject -> STATUS_NO_MORE_ENTRIES");
            finishStdCall(esp, returnAddress, 24, 0x8000001AU);
            return result;
        }
        case kOrdinalKeInitializeInterrupt: {
            std::uint32_t interrupt = 0, isr = 0, context = 0, vector = 0, irql = 0;
            if (!readArg(0, interrupt) || !readArg(1, isr) || !readArg(2, context) ||
                !readArg(3, vector) || !readArg(4, irql)) {
                return result;
            }
            GuestInterruptState state;
            state.isr = isr;
            state.context = context;
            state.vector = vector;
            state.irql = irql & 0xFFU;
            state.connected = false;
            interrupts_[interrupt] = state;
            // Write the KINTERRUPT object fields smart enough for guest code
            // that inspects ServiceRoutine / Vector / Irql.
            (void)writeU32(interrupt + 0x0CU, isr);
            addLog("[HLE] KeInitializeInterrupt(" + hex32(interrupt) + ", isr=" + hex32(isr) +
                   ", vector=" + std::to_string(vector) + ", irql=" + std::to_string(irql) + ")");
            finishStdCall(esp, returnAddress, 28, 0);
            return result;
        }
        case kOrdinalKeConnectInterrupt: {
            std::uint32_t interrupt = 0;
            if (!readArg(0, interrupt)) {
                return result;
            }
            auto it = interrupts_.find(interrupt);
            if (it == interrupts_.end()) {
                // KeConnectInterrupt is called after KeInitializeInterrupt; if
                // the object was never initialized, still report success so
                // drivers do not bail out (pbkit returns -4 when FALSE).
                interrupts_[interrupt] = GuestInterruptState{};
            }
            interrupts_[interrupt].connected = true;
            addLog("[HLE] KeConnectInterrupt(" + hex32(interrupt) + ") -> TRUE");
            finishStdCall(esp, returnAddress, 4, 1);
            return result;
        }
        case kOrdinalKeInsertQueueDpc: {
            std::uint32_t dpc = 0, arg1 = 0, arg2 = 0;
            if (!readArg(0, dpc) || !readArg(1, arg1) || !readArg(2, arg2)) {
                return result;
            }
            dpcQueue_.push_back(QueuedDpc{dpc, arg1, arg2});
            if (throttleRepeatLog(RepeatLogKind::DpcQueued)) {
                addLog("[HLE] KeInsertQueueDpc(" + hex32(dpc) + ") -> TRUE");
            }
            finishStdCall(esp, returnAddress, 12, 1);
            return result;
        }
        case kOrdinalHalReadWritePCISpace: {
            std::uint32_t bus = 0, slot = 0, reg = 0, buffer = 0, length = 0, writeFlag = 0;
            if (!readArg(0, bus) || !readArg(1, slot) || !readArg(2, reg) || !readArg(3, buffer) ||
                !readArg(4, length) || !readArg(5, writeFlag)) {
                return result;
            }
            (void)bus; (void)slot;
            if (writeFlag == 0 && buffer != 0 && length == 4U) {
                // pbkit reads PCI config 0x6C for the CPU clock multiplier:
                // value 0x0801 gives 5.5 * 8 * 16.667 / 1 = 733.33 MHz.
                const std::uint32_t value = (reg == 0x6CU) ? 0x00000801U : 0U;
                (void)writeU32(buffer, value);
            }
            addLog("[HLE] HalReadWritePCISpace(bus=" + std::to_string(bus) + ", slot=" +
                   hex32(slot) + ", reg=" + hex32(reg) + ", len=" + std::to_string(length) +
                   (writeFlag ? ", write" : ", read") + ")");
            finishStdCall(esp, returnAddress, 24, 0);
            return result;
        }
        case kOrdinalHalRegisterShutdownNotification: {
            std::uint32_t registration = 0, priority = 0;
            if (!readArg(0, registration) || !readArg(1, priority)) {
                return result;
            }
            (void)registration;
            (void)priority;
            addLog("[HLE] HalRegisterShutdownNotification(" + hex32(registration) + ") -> success (stub)");
            finishStdCall(esp, returnAddress, 8, 0);
            return result;
        }
        case kOrdinalHalGetInterruptVector: {
            std::uint32_t busInterrupt = 0, irqlOut = 0;
            if (!readArg(0, busInterrupt) || !readArg(1, irqlOut)) {
                return result;
            }
            // nxdk prototype: VOID HalGetInterruptVector(ULONG BusInterruptLevel, PKIRQL Irql)
            if (irqlOut != 0) {
                (void)writeU8(irqlOut, static_cast<std::uint8_t>(busInterrupt & 0xFFU));
            }
            finishStdCall(esp, returnAddress, 8, 0);
            return result;
        }
        case kOrdinalAvGetSavedDataAddress: {
            finishStdCall(esp, returnAddress, 0, 0);
            return result;
        }
        case kOrdinalAvSetSavedDataAddress: {
            std::uint32_t address = 0;
            if (!readArg(0, address)) {
                return result;
            }
            finishStdCall(esp, returnAddress, 4, 0);
            return result;
        }
        case kOrdinalAvSetDisplayMode: {
            std::uint32_t videoBase = 0, step = 0, mode = 0, format = 0, pitch = 0, fbAddress = 0;
            if (!readArg(0, videoBase) || !readArg(1, step) || !readArg(2, mode) ||
                !readArg(3, format) || !readArg(4, pitch) || !readArg(5, fbAddress)) {
                return result;
            }
            (void)videoBase;
            // Phase 13: accept the first step and report completion (Step=0) so
            // nxdk's XVideoInit() terminates its do/while loop. The mode is
            // recorded so the runtime/harness can read the guest framebuffer.
            if (step == 0U) {
                displayMode_ = mode;
                displayFormat_ = format;
                displayPitch_ = pitch;
                displayFbAddress_ = fbAddress;
                displayModeConfigured_ = true;
                // Program the NV2A CRTC scanout register through the emulated
                // bus so RuntimeSession::syncFramebuffer() presents the guest
                // framebuffer (nxdk debugPrint output) on the host screen.
                (void)writeU32(kNv2aRegPcrtcStart, fbAddress & 0x7FFFFFFFU);
            }
            addLog("[HLE] AvSetDisplayMode(step=" + std::to_string(step) + ", mode=" + hex32(mode) +
                   ", format=" + hex32(format) + ", pitch=" + std::to_string(pitch) + ", fb=" +
                   hex32(fbAddress) + ") -> 0");
            finishStdCall(esp, returnAddress, 24, 0);
            return result;
        }
        case kOrdinalAvSendTVEncoderOption: {
            std::uint32_t base = 0, option = 0, value = 0, resultPtr = 0;
            if (!readArg(0, base) || !readArg(1, option) || !readArg(2, value) ||
                !readArg(3, resultPtr)) {
                return result;
            }
            (void)base;
            if (option == 6U && resultPtr != 0) {
                // VIDEO_ENC_GET_SETTINGS: report AV_PACK_STANDARD (1),
                // VIDEO_REGION_NTSCM (0x100) and VIDEO_60Hz (0x00400000), so
                // nxdk's XVideoListModes picks the 640x480 60 Hz NTSC mode.
                (void)writeU32(resultPtr, 0x00400101U);
            }
            addLog("[HLE] AvSendTVEncoderOption(option=" + std::to_string(option) + ", value=" +
                   std::to_string(value) + ") -> 0");
            finishStdCall(esp, returnAddress, 16, 0);
            return result;
        }
        case kOrdinalMmPersistContiguousMemory: {
            std::uint32_t address = 0, length = 0, persist = 0;
            if (!readArg(0, address) || !readArg(1, length) || !readArg(2, persist)) {
                return result;
            }
            finishStdCall(esp, returnAddress, 12, 0);
            return result;
        }
        case kOrdinalNtQueryFullAttributesFile: {
            addLog("[HLE] NtQueryFullAttributesFile -> STATUS_OBJECT_NAME_NOT_FOUND (stub)");
            finishStdCall(esp, returnAddress, 8, kStatusObjectNameNotFound);
            return result;
        }
        case kOrdinalNtQueryVolumeInformationFile: {
            std::uint32_t handle = 0, ioStatusBlock = 0, info = 0, length = 0, infoClass = 0;
            if (!readArg(0, handle) || !readArg(1, ioStatusBlock) || !readArg(2, info) ||
                !readArg(3, length) || !readArg(4, infoClass)) {
                return result;
            }
            addLog("[HLE] NtQueryVolumeInformationFile(handle=" + hex32(handle) + ") -> stub");
            if (ioStatusBlock != 0) {
                (void)writeIoStatusBlock(ioStatusBlock, kStatusSuccess, 0);
            }
            finishStdCall(esp, returnAddress, 20, kStatusSuccess);
            return result;
        }
        case kOrdinalNtSetInformationFile: {
            addLog("[HLE] NtSetInformationFile -> STATUS_NOT_SUPPORTED");
            finishStdCall(esp, returnAddress, 20, kStatusNotSupported);
            return result;
        }
        default:
            addLog("[HLE] unimplemented ordinal " + std::to_string(ordinal));
            result.exit = ExitReason::UnimplementedKernelCall;
            result.error = "unimplemented kernel ordinal " + std::to_string(ordinal);
            return result;
    }
}

// --- Phase 10: save-state snapshot of the HLE heap / event / counter state ---

KernelHle::HeapState KernelHle::saveHeapState() const {
    HeapState state;
    state.heapBump = heapBump_;
    state.freeBlocks.reserve(freeBlocks_.size());
    for (const auto& entry : freeBlocks_) {
        state.freeBlocks.emplace_back(entry.first, entry.second);
    }
    state.allocated.reserve(allocated_.size());
    for (const auto& entry : allocated_) {
        state.allocated.emplace_back(entry.first, entry.second);
    }
    state.events.reserve(events_.size());
    for (const auto& entry : events_) {
        state.events.emplace_back(entry.first, entry.second);
    }
    state.tickCount = tickCount_;
    state.systemTime = systemTime_;
    state.kernelCalls = kernelCalls_;
    state.framePresentCount = framePresentCount_;
    state.patternCount = patternCount_;
    state.audioSubmitCount = audioSubmitCount_;
    state.audioToneCount = audioToneCount_;
    state.apuControl = apu_.readRegister(ApuState::kRegControl);
    state.apuPcmOutVolume = apu_.readRegister(ApuState::kRegPcmOutVolume);
    state.apuSampleRate = apu_.readRegister(ApuState::kRegSampleRate);
    state.currentIrql = currentIrql_;
    return state;
}

void KernelHle::wakeThreadsWaitingOn(std::uint32_t handle) {
    for (ThreadState& thread : threads_) {
        if (!thread.terminated && thread.blocked && thread.waitHandle == handle) {
            thread.blocked = false;
            thread.waitHandle = 0;
        }
    }
}

bool KernelHle::hasPendingInterrupt() const noexcept {
    if (!irqFrames_.empty()) {
        return false;
    }
    const Nv2a2D* nv2a = memory_.nv2a();
    if (nv2a == nullptr || !nv2a->irqAsserted()) {
        return false;
    }
    for (const auto& entry : interrupts_) {
        if (entry.second.connected && entry.second.isr != 0U) {
            return true;
        }
    }
    return false;
}

bool KernelHle::deliverPendingInterrupt() noexcept {
    if (!irqFrames_.empty()) {
        return false;
    }
    Nv2a2D* nv2a = memory_.nv2a();
    if (nv2a == nullptr || !nv2a->irqAsserted()) {
        return false;
    }
    std::uint32_t interruptObject = 0;
    GuestInterruptState state{};
    bool found = false;
    for (const auto& entry : interrupts_) {
        if (entry.second.connected && entry.second.isr != 0U) {
            interruptObject = entry.first;
            state = entry.second;
            found = true;
            break;
        }
    }
    if (!found) {
        return false;
    }
    const std::uint32_t newEsp = cpu_.esp - 12U;
    if (!writeU32(newEsp, kernelTrampolineAddress(kOrdinalCairnInterruptReturn)) ||
        !writeU32(newEsp + 4U, interruptObject) || !writeU32(newEsp + 8U, state.context)) {
        return false;
    }
    InterruptCallFrame frame;
    frame.saved = cpu_;
    frame.isDpc = false;
    irqFrames_.push_back(frame);
    cpu_.esp = newEsp;
    cpu_.eip = state.isr;
    ++interruptsDelivered_;
    if (throttleRepeatLog(RepeatLogKind::GpuIsr)) {
        addLog("[HLE] GPU IRQ -> ISR " + hex32(state.isr) + " (vector " + std::to_string(state.vector) + ")");
    }
    return true;
}

bool KernelHle::deliverNextDpc() noexcept {
    if (dpcQueue_.empty() || !irqFrames_.empty()) {
        return false;
    }
    const QueuedDpc queued = dpcQueue_.front();
    dpcQueue_.erase(dpcQueue_.begin());
    const auto it = dpcs_.find(queued.dpc);
    if (it == dpcs_.end() || it->second.routine == 0U) {
        return false;
    }
    const std::uint32_t newEsp = cpu_.esp - 20U;
    if (!writeU32(newEsp, kernelTrampolineAddress(kOrdinalCairnDpcReturn)) ||
        !writeU32(newEsp + 4U, queued.dpc) || !writeU32(newEsp + 8U, it->second.context) ||
        !writeU32(newEsp + 12U, queued.arg1) || !writeU32(newEsp + 16U, queued.arg2)) {
        return false;
    }
    InterruptCallFrame frame;
    frame.saved = cpu_;
    frame.isDpc = true;
    irqFrames_.push_back(frame);
    cpu_.esp = newEsp;
    cpu_.eip = it->second.routine;
    ++dpcsDelivered_;
    if (throttleRepeatLog(RepeatLogKind::GpuDpc)) {
        addLog("[HLE] GPU IRQ -> DPC " + hex32(it->second.routine));
    }
    return true;
}

bool KernelHle::isValidHeapState(const HeapState& state) const noexcept {
    if (state.freeBlocks.size() > 65536U || state.allocated.size() > 65536U ||
        state.events.size() > 65536U) {
        return false;
    }
    const std::uint64_t low = heapBase_;
    const std::uint64_t high = heapLimit_;
    if (state.heapBump < low || state.heapBump > high) {
        return false;
    }
    auto validBlock = [low, high](const std::pair<std::uint32_t, std::uint32_t>& block) {
        const std::uint64_t start = block.first;
        const std::uint64_t end = start + block.second;
        return block.second != 0U && start >= low && end <= high && end >= start;
    };
    for (const auto& block : state.freeBlocks) {
        if (!validBlock(block)) {
            return false;
        }
    }
    for (const auto& block : state.allocated) {
        if (!validBlock(block)) {
            return false;
        }
    }
    if (state.apuSampleRate < ApuState::kMinSampleRate ||
        state.apuSampleRate > ApuState::kMaxSampleRate) {
        return false;
    }
    if (state.currentIrql > 31U) {
        return false;
    }
    return true;
}

bool KernelHle::restoreHeapState(const HeapState& state) noexcept {
    if (!isValidHeapState(state)) {
        return false;
    }
    heapBump_ = state.heapBump;
    freeBlocks_.clear();
    for (const auto& block : state.freeBlocks) {
        freeBlocks_.emplace(block.first, block.second);
    }
    allocated_.clear();
    for (const auto& block : state.allocated) {
        allocated_.emplace(block.first, block.second);
    }
    events_.clear();
    for (const auto& entry : state.events) {
        events_.emplace(entry.first, entry.second);
    }
    tickCount_ = state.tickCount;
    systemTime_ = state.systemTime;
    kernelCalls_ = state.kernelCalls;
    framePresentCount_ = state.framePresentCount;
    patternCount_ = state.patternCount;
    audioSubmitCount_ = state.audioSubmitCount;
    audioToneCount_ = state.audioToneCount;
    (void)apu_.writeRegister(ApuState::kRegControl, state.apuControl);
    (void)apu_.writeRegister(ApuState::kRegPcmOutVolume, state.apuPcmOutVolume);
    (void)apu_.writeRegister(ApuState::kRegSampleRate, state.apuSampleRate);
    currentIrql_ = state.currentIrql;
    return true;
}

}  // namespace cairn
