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
//   0x03E20000 .. 0x03E21000      guest TEB / TLS page (phase 12, FS.base = kTebBase)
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

// Guest KPCR/TEB page reached through the FS: segment override.
// Phase 13 corrected the phase-12 Windows NT_TIB layout to the real Xbox
// FS_STRUCTURE that nxdk/LLVM-generated code actually reads (verified against
// the nxdk sample `hello` binary: compiler `thread_local` code does
// `mov eax, fs:[4]` and indexes it as the TLS pointer array, and nxdk's
// WinapiThreadStartup reads KTHREAD.TlsData):
//   FS:[0x00] = 0xFFFFFFFF            SEH chain head (end of chain)
//   FS:[0x04] = kTebBase + 0x280      TlsDataTop: TLS pointer array (per module)
//   FS:[0x08] = stackBottom           legacy NT_TIB.StackLimit (kept)
//   FS:[0x18] = kTebBase              legacy NT_TIB.Self (kept)
//   FS:[0x1C] = kTebBase              KPCR self pointer
//   FS:[0x20] = kTebProcessId         process id (kept)
//   FS:[0x24] = 0                     CurrentIrql (xbox FS_STRUCTURE)
//   FS:[0x28] = kTebBase + 0x300      ThreadObject (main KTHREAD, xbox FS_STRUCTURE)
//   FS:[0x2C] = kTebBase + 0x100      legacy TLS block pointer mirror (kept)
// The page also holds:
//   kTebBase + 0x0F0..0x0FF           main thread TlsData header (TlsData-4)
//   kTebBase + 0x100..0x27F           main thread TLS block (template + zero fill)
//   kTebBase + 0x280..0x28F           TLS pointer array ([0] = TLS block)
//   kTebBase + 0x300..0x47F           main thread KTHREAD (HasTerminated 0x77)
inline constexpr std::uint32_t kTebBase = 0x03E20000U;
inline constexpr std::uint32_t kTebSize = 4096U;
inline constexpr std::uint32_t kTebTlsBlockOffset = 0x100U;
inline constexpr std::uint32_t kTebTlsBlockSize = 0x100U;
inline constexpr std::uint32_t kTebTlsArrayOffset = 0x280U;
inline constexpr std::uint32_t kTebThreadObjectOffset = 0x300U;
inline constexpr std::uint32_t kTebProcessId = 0x00000100U;
inline constexpr std::uint32_t kTebThreadId = 0x00000104U;
// Xbox FS_STRUCTURE / KTHREAD offsets used by nxdk (xboxkrnl.h).
inline constexpr std::uint32_t kFsOffsetTlsArray = 0x04U;
inline constexpr std::uint32_t kFsOffsetCurrentIrql = 0x24U;
inline constexpr std::uint32_t kFsOffsetThreadObject = 0x28U;
inline constexpr std::uint32_t kThreadOffsetStackBase = 0x1CU;
inline constexpr std::uint32_t kThreadOffsetStackLimit = 0x20U;
inline constexpr std::uint32_t kThreadOffsetKernelStack = 0x24U;
inline constexpr std::uint32_t kThreadOffsetTlsData = 0x28U;
inline constexpr std::uint32_t kThreadOffsetHasTerminated = 0x77U;
inline constexpr std::uint32_t kThreadOffsetUniqueThread = 0x124U;
inline constexpr std::uint32_t kThreadObjectSize = 0x180U;
// Guest TEB page used by created threads (allocated on the HLE heap).

[[nodiscard]] constexpr std::uint32_t kernelTrampolineAddress(std::uint32_t ordinal) noexcept {
    return kTrampolineBase + ordinal * kTrampolineStride;
}

// Phase 13: additional xboxkrnl DATA exports that nxdk and homebrew reference
// through their kernel thunk slot (each slot resolves to readable guest RAM
// holding the export value). Verified against nxdk xboxkrnl.exe.def DATA lines.
inline constexpr std::uint32_t kOrdinalExEventObjectType = 16U;
inline constexpr std::uint32_t kOrdinalExMutantObjectType = 22U;
inline constexpr std::uint32_t kOrdinalExSemaphoreObjectType = 30U;
inline constexpr std::uint32_t kOrdinalExTimerObjectType = 31U;
inline constexpr std::uint32_t kOrdinalIoCompletionObjectType = 64U;
inline constexpr std::uint32_t kOrdinalIoDeviceObjectType = 70U;
inline constexpr std::uint32_t kOrdinalIoFileObjectType = 71U;
inline constexpr std::uint32_t kOrdinalKdDebuggerEnabled = 88U;
inline constexpr std::uint32_t kOrdinalKdDebuggerNotPresent = 89U;
inline constexpr std::uint32_t kOrdinalMmGlobalData = 102U;
inline constexpr std::uint32_t kOrdinalKeInterruptTime = 120U;
inline constexpr std::uint32_t kOrdinalKeSystemTime = 154U;
inline constexpr std::uint32_t kOrdinalKeTickCountData = 156U;
inline constexpr std::uint32_t kOrdinalKeTimeIncrement = 157U;
inline constexpr std::uint32_t kOrdinalKiBugCheckData = 162U;
inline constexpr std::uint32_t kOrdinalLaunchDataPage = 164U;
inline constexpr std::uint32_t kOrdinalObDirectoryObjectType = 240U;
inline constexpr std::uint32_t kOrdinalObSymbolicLinkObjectType = 249U;
inline constexpr std::uint32_t kOrdinalPsThreadObjectType = 259U;
inline constexpr std::uint32_t kOrdinalXboxKrnlVersion = 324U;
inline constexpr std::uint32_t kOrdinalXeImageFileName = 326U;
// Guest address inside the kernel-data region where XeImageFileName's string
// buffer lives (after the 4096*16-byte per-ordinal table).
inline constexpr std::uint32_t kXeImageFileNameStringAddress = kKernelDataBase + 0x8000U;

[[nodiscard]] constexpr bool isKernelDataExport(std::uint32_t ordinal) noexcept {
    switch (ordinal) {
        case kOrdinalExEventObjectType:
        case kOrdinalExMutantObjectType:
        case kOrdinalExSemaphoreObjectType:
        case kOrdinalExTimerObjectType:
        case kOrdinalIoCompletionObjectType:
        case kOrdinalIoDeviceObjectType:
        case kOrdinalIoFileObjectType:
        case kOrdinalKdDebuggerEnabled:
        case kOrdinalKdDebuggerNotPresent:
        case kOrdinalMmGlobalData:
        case kOrdinalKeInterruptTime:
        case kOrdinalKeSystemTime:
        case kOrdinalKeTickCountData:
        case kOrdinalKeTimeIncrement:
        case kOrdinalKiBugCheckData:
        case kOrdinalLaunchDataPage:
        case kOrdinalObDirectoryObjectType:
        case kOrdinalObSymbolicLinkObjectType:
        case kOrdinalPsThreadObjectType:
        case kOrdinalXboxHardwareInfo:
        case kOrdinalXboxKrnlVersion:
        case kOrdinalXeImageFileName:
            return true;
        default:
            return false;
    }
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
