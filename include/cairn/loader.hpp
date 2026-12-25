#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "cairn/guest_memory.hpp"
#include "cairn/reader.hpp"
#include "cairn/xbe.hpp"

namespace cairn {

// Guest RAM layout used by phase 2. All addresses are identity mapped inside
// the 64 MiB GuestMemory region; nothing is mapped above it.
//
//   0x00000000 .. heapBase        loaded XBE headers and sections
//   heapBase   .. 0x03E00000      HLE heap (bump/free-block allocator)
//   0x03E00000 .. 0x03E10000      HLE kernel trampolines (one 16-byte slot per ordinal)
//   0x03E10000 .. 0x03E20000      HLE kernel DATA exports (phase 11: XboxHardwareInfo)
//   0x03EFF000                    host return sentinel (RET from the entry point stops cleanly)
//   0x03F00000 .. 0x04000000      guest stack (1 MiB, grows down)
inline constexpr std::uint32_t kGuestRamSize = 64U * 1024U * 1024U;
inline constexpr std::uint32_t kStackSize = 1U * 1024U * 1024U;
inline constexpr std::uint32_t kStackTop = 0x04000000U;
inline constexpr std::uint32_t kStackBottom = kStackTop - kStackSize;  // 0x03F00000
inline constexpr std::uint32_t kInitialEsp = kStackTop - 0x10U;        // 16-byte aligned
inline constexpr std::uint32_t kTrampolineBase = 0x03E00000U;
inline constexpr std::uint32_t kTrampolineStride = 16U;
inline constexpr std::uint32_t kMaxKernelOrdinal = 4096U;
inline constexpr std::uint32_t kHostExitAddress = 0x03EFF000U;
// Phase-11 kernel DATA exports (not callable trampolines): thunk slots for
// these ordinals are patched to readable guest RAM holding the export value.
inline constexpr std::uint32_t kKernelDataBase = 0x03E10000U;
inline constexpr std::uint32_t kKernelDataStride = 16U;
inline constexpr std::uint32_t kOrdinalXboxHardwareInfo = 322U;  // XBOX_HARDWARE_INFO (8 bytes)

[[nodiscard]] constexpr std::uint32_t kernelTrampolineAddress(std::uint32_t ordinal) noexcept {
    return kTrampolineBase + ordinal * kTrampolineStride;
}

[[nodiscard]] constexpr bool isKernelDataExport(std::uint32_t ordinal) noexcept {
    return ordinal == kOrdinalXboxHardwareInfo;
}

[[nodiscard]] constexpr std::uint32_t kernelDataAddress(std::uint32_t ordinal) noexcept {
    return kKernelDataBase + ordinal * kKernelDataStride;
}

struct KernelImport {
    std::uint32_t ordinal = 0;
    std::uint32_t thunkAddress = 0;       // guest VA of the patched XBE kernel thunk slot
    std::uint32_t trampolineAddress = 0;  // virtual HLE trampoline address
};

struct LoadedImage {
    bool fromXiso = false;
    std::uint64_t xbeOffset = 0;
    std::uint64_t xbeSize = 0;
    XbeInfo info;
    std::uint32_t entryPoint = 0;
    std::uint32_t initialEsp = 0;
    std::uint32_t stackBottom = 0;
    std::uint32_t stackTop = 0;
    std::uint32_t heapBase = 0;
    std::uint32_t heapLimit = 0;
    std::uint32_t imageEnd = 0;
    std::vector<KernelImport> kernelImports;
    std::string format;  // "XBE" or "XISO"
};

// Loads an .xbe file (or default.xbe from a .xiso/.iso image) into guest RAM:
// headers and sections are mapped at their virtual addresses with zero-filled
// tails, the kernel thunk table is patched with HLE trampoline addresses, the
// initial stack/ESP and EIP are prepared. Every read and write is bounds
// checked; on failure returns false with a readable error.
[[nodiscard]] bool loadXbeImage(const ByteReader& reader,
                                const std::string& displayName,
                                GuestMemory& memory,
                                LoadedImage& out,
                                std::string& error);

}  // namespace cairn
