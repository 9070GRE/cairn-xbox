#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "cairn/guest_memory.hpp"
#include "cairn/loader.hpp"
#include "cairn/x86.hpp"

namespace cairn {

class Framebuffer;
class InputState;

// Xbox kernel (xboxkrnl.exe) export ordinals used by the phase-2 HLE.
// Cross-checked against:
//   - https://xboxdevwiki.net/Kernel (kernel exports table)
//   - https://github.com/XboxDev/OpenXDK/blob/master/src/xboxkrnl/xboxkrnl.exe.def
//   - https://github.com/XboxDev/nxdk/blob/master/lib/xboxkrnl/xboxkrnl.h
inline constexpr std::uint32_t kOrdinalDbgPrint = 8;                    // ULONG CDECL DbgPrint(PCSTR Format, ...)
inline constexpr std::uint32_t kOrdinalExAllocatePool = 14;             // PVOID NTAPI ExAllocatePool(SIZE_T NumberOfBytes)
inline constexpr std::uint32_t kOrdinalExAllocatePoolWithTag = 15;      // PVOID NTAPI ExAllocatePoolWithTag(SIZE_T, ULONG Tag)
inline constexpr std::uint32_t kOrdinalExFreePool = 17;                 // VOID NTAPI ExFreePool(PVOID P)
inline constexpr std::uint32_t kOrdinalHalReturnToFirmware = 49;        // VOID NTAPI HalReturnToFirmware(ULONG Routine)
inline constexpr std::uint32_t kOrdinalKeInitializeEvent = 108;         // VOID NTAPI KeInitializeEvent(PRKEVENT, EVENT_TYPE, BOOLEAN)
inline constexpr std::uint32_t kOrdinalKeQuerySystemTime = 128;         // VOID NTAPI KeQuerySystemTime(PLARGE_INTEGER CurrentTime)
inline constexpr std::uint32_t kOrdinalKeSetEvent = 145;                // LONG NTAPI KeSetEvent(PRKEVENT, KPRIORITY, BOOLEAN)
inline constexpr std::uint32_t kOrdinalKeTickCount = 156;               // data export: ULONG KeTickCount (callable stub here)
inline constexpr std::uint32_t kOrdinalKeWaitForSingleObject = 159;     // NTSTATUS NTAPI KeWaitForSingleObject(PVOID, KWAIT_REASON, KPROCESSOR_MODE, BOOLEAN, PLARGE_INTEGER)
inline constexpr std::uint32_t kOrdinalMmAllocateContiguousMemory = 165;     // PVOID NTAPI MmAllocateContiguousMemory(SIZE_T)
inline constexpr std::uint32_t kOrdinalMmAllocateContiguousMemoryEx = 166;   // PVOID NTAPI MmAllocateContiguousMemoryEx(SIZE_T, PHYSICAL_ADDRESS, PHYSICAL_ADDRESS, ULONG, ULONG)
inline constexpr std::uint32_t kOrdinalMmFreeContiguousMemory = 171;         // VOID NTAPI MmFreeContiguousMemory(PVOID)
inline constexpr std::uint32_t kOrdinalNtAllocateVirtualMemory = 184;        // NTSTATUS NTAPI NtAllocateVirtualMemory(PVOID*, ULONG_PTR, PSIZE_T, ULONG, ULONG)
inline constexpr std::uint32_t kOrdinalNtFreeVirtualMemory = 199;            // NTSTATUS NTAPI NtFreeVirtualMemory(PVOID*, PSIZE_T, ULONG)
inline constexpr std::uint32_t kOrdinalRtlInitAnsiString = 289;              // VOID NTAPI RtlInitAnsiString(PANSI_STRING, PCSZ)

// CAIRNX phase-4 device hooks. These are NOT real xboxkrnl exports: they sit
// in an unused ordinal range (>= 400) and stand in for the XID controller and
// the guest framebuffer path so the live RuntimeSession pipeline (input ->
// guest -> frame output) can be exercised end to end by test XBEs. Real Xbox
// XID is USB-based and the NV2A/D3D pipeline is still unimplemented.
inline constexpr std::uint32_t kOrdinalCairnXidRead = 400;        // ULONG CairnXidRead(void* out32)
inline constexpr std::uint32_t kOrdinalCairnFramePresent = 401;   // ULONG CairnFramePresent(const void* pixels, ULONG w, ULONG h)
inline constexpr std::uint32_t kOrdinalCairnFramePattern = 402;   // ULONG CairnFramePattern(ULONG frameIndex)

// Minimal single-threaded Xbox kernel HLE. The XBE loader patches kernel thunk
// slots to per-ordinal trampoline addresses; the runtime calls dispatch() when
// guest EIP reaches one of those addresses. Calls are emulated with their real
// x86 calling convention (stdcall callee cleanup, cdecl for variadic DbgPrint).
class KernelHle final {
public:
    struct DispatchResult {
        ExitReason exit = ExitReason::None;  // None = continue guest execution
        std::string error;
    };

    KernelHle(GuestMemory& memory,
              CpuState& cpu,
              std::uint32_t heapBase,
              std::uint32_t heapLimit,
              std::size_t maxLogLines = 256);

    [[nodiscard]] static bool isTrampolineAddress(std::uint32_t address, std::uint32_t& ordinal) noexcept;
    [[nodiscard]] static bool isImplementedOrdinal(std::uint32_t ordinal) noexcept;

    [[nodiscard]] DispatchResult dispatch(std::uint32_t ordinal);

    [[nodiscard]] const std::vector<std::string>& logs() const noexcept { return logs_; }
    [[nodiscard]] std::uint32_t droppedLogs() const noexcept { return droppedLogs_; }
    [[nodiscard]] std::uint64_t kernelCalls() const noexcept { return kernelCalls_; }
    [[nodiscard]] std::uint64_t tickCount() const noexcept { return tickCount_; }
    [[nodiscard]] std::size_t activeAllocations() const noexcept { return allocated_.size(); }

    // Phase-4 live attachments. attachInput wires XID reads to the shared
    // InputState; attachFramebuffer wires guest frame output to a Framebuffer.
    void attachInput(InputState* input) noexcept { input_ = input; }
    void attachFramebuffer(Framebuffer* framebuffer) noexcept { framebuffer_ = framebuffer; }
    [[nodiscard]] bool hasInput() const noexcept { return input_ != nullptr; }
    [[nodiscard]] bool hasFramebuffer() const noexcept { return framebuffer_ != nullptr; }
    [[nodiscard]] std::uint32_t framePresentCount() const noexcept { return framePresentCount_; }

private:
    bool readU8(std::uint32_t address, std::uint8_t& out);
    bool readU16(std::uint32_t address, std::uint16_t& out);
    bool readU32(std::uint32_t address, std::uint32_t& out);
    bool writeU8(std::uint32_t address, std::uint8_t value);
    bool writeU16(std::uint32_t address, std::uint16_t value);
    bool writeU32(std::uint32_t address, std::uint32_t value);
    bool writeZeros(std::uint32_t address, std::uint32_t length);
    bool readCString(std::uint32_t address, std::size_t maxLength, std::string& out);
    bool formatDbgPrint(const std::string& format,
                        std::uint32_t esp,
                        std::string& output,
                        std::string& error);
    bool argAddress(std::uint32_t esp, std::size_t index, std::uint32_t& address) const;

    std::uint32_t allocateHeap(std::uint32_t bytes,
                               std::uint32_t alignment,
                               std::uint32_t lowest,
                               std::uint32_t highest);
    bool allocateHeapFixed(std::uint32_t address, std::uint32_t bytes);
    bool freeHeap(std::uint32_t address);
    void zeroHeapBlock(std::uint32_t address, std::uint32_t bytes);

    void addLog(const std::string& line);
    void addDbgPrintOutput(const std::string& output);

    DispatchResult failDispatch(ExitReason exit, const std::string& error);
    void finishStdCall(std::uint32_t esp, std::uint32_t returnAddress,
                       std::uint32_t popBytes, std::uint32_t returnValue);

    GuestMemory& memory_;
    CpuState& cpu_;

    std::vector<std::string> logs_;
    std::size_t maxLogLines_ = 256;
    std::uint32_t droppedLogs_ = 0;
    std::uint64_t kernelCalls_ = 0;
    std::uint64_t tickCount_ = 0;
    std::uint64_t systemTime_ = 0x01DC000000000000ULL;  // monotonic 100 ns counter (FILETIME-like base)

    std::uint32_t heapBase_ = 0;
    std::uint32_t heapLimit_ = 0;
    std::uint32_t heapBump_ = 0;
    std::map<std::uint32_t, std::uint32_t> freeBlocks_;  // address -> size
    std::map<std::uint32_t, std::uint32_t> allocated_;   // address -> size
    std::map<std::uint32_t, bool> events_;               // stub KEVENT signaled state
    InputState* input_ = nullptr;
    Framebuffer* framebuffer_ = nullptr;
    std::uint32_t framePresentCount_ = 0;
    std::uint32_t patternCount_ = 0;
};

}  // namespace cairn
