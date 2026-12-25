#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "cairn/audio.hpp"
#include "cairn/guest_memory.hpp"
#include "cairn/loader.hpp"
#include "cairn/vfs.hpp"
#include "cairn/x86.hpp"

namespace cairn {

class Framebuffer;
class InputState;

// Xbox kernel (xboxkrnl.exe) export ordinals used by the HLE.
// Cross-checked against:
//   - https://xboxdevwiki.net/Kernel (kernel exports table)
//   - https://github.com/XboxDev/nxdk/blob/master/lib/xboxkrnl/xboxkrnl.exe.def
//   - https://github.com/XboxDev/nxdk/blob/master/lib/xboxkrnl/xboxkrnl.h
// Every ordinal below was re-verified for phase 6 against the nxdk .def file
// (which also gives the stdcall argument byte count in the @N suffix).
inline constexpr std::uint32_t kOrdinalDbgPrint = 8;                    // ULONG CDECL DbgPrint(PCSTR Format, ...)
inline constexpr std::uint32_t kOrdinalExAllocatePool = 14;             // PVOID NTAPI ExAllocatePool(SIZE_T NumberOfBytes)
inline constexpr std::uint32_t kOrdinalExAllocatePoolWithTag = 15;      // PVOID NTAPI ExAllocatePoolWithTag(SIZE_T, ULONG Tag)
inline constexpr std::uint32_t kOrdinalExFreePool = 17;                 // VOID NTAPI ExFreePool(PVOID P)
inline constexpr std::uint32_t kOrdinalHalReturnToFirmware = 49;        // VOID NTAPI HalReturnToFirmware(ULONG Routine)
inline constexpr std::uint32_t kOrdinalKeDelayExecutionThread = 99;     // NTSTATUS NTAPI KeDelayExecutionThread(KPROCESSOR_MODE, BOOLEAN, PLARGE_INTEGER) @12
inline constexpr std::uint32_t kOrdinalKeInitializeEvent = 108;         // VOID NTAPI KeInitializeEvent(PRKEVENT, EVENT_TYPE, BOOLEAN) @12
inline constexpr std::uint32_t kOrdinalKeQueryPerformanceCounter = 126;   // ULONGLONG NTAPI KeQueryPerformanceCounter(void) @0 (EDX:EAX)
inline constexpr std::uint32_t kOrdinalKeQueryPerformanceFrequency = 127; // ULONGLONG NTAPI KeQueryPerformanceFrequency(void) @0 (EDX:EAX)
inline constexpr std::uint32_t kOrdinalKeQuerySystemTime = 128;         // VOID NTAPI KeQuerySystemTime(PLARGE_INTEGER CurrentTime) @4
inline constexpr std::uint32_t kOrdinalKeResetEvent = 138;              // LONG NTAPI KeResetEvent(PRKEVENT Event) @4
inline constexpr std::uint32_t kOrdinalKeSetEvent = 145;                // LONG NTAPI KeSetEvent(PRKEVENT, KPRIORITY, BOOLEAN) @12
inline constexpr std::uint32_t kOrdinalKeTickCount = 156;               // data export: ULONG KeTickCount (callable stub here)
inline constexpr std::uint32_t kOrdinalKeWaitForSingleObject = 159;     // NTSTATUS NTAPI KeWaitForSingleObject(PVOID, KWAIT_REASON, KPROCESSOR_MODE, BOOLEAN, PLARGE_INTEGER) @20
inline constexpr std::uint32_t kOrdinalMmAllocateContiguousMemory = 165;     // PVOID NTAPI MmAllocateContiguousMemory(SIZE_T)
inline constexpr std::uint32_t kOrdinalMmAllocateContiguousMemoryEx = 166;   // PVOID NTAPI MmAllocateContiguousMemoryEx(SIZE_T, PHYSICAL_ADDRESS, PHYSICAL_ADDRESS, ULONG, ULONG)
inline constexpr std::uint32_t kOrdinalMmFreeContiguousMemory = 171;         // VOID NTAPI MmFreeContiguousMemory(PVOID)
inline constexpr std::uint32_t kOrdinalNtAllocateVirtualMemory = 184;        // NTSTATUS NTAPI NtAllocateVirtualMemory(PVOID*, ULONG_PTR, PSIZE_T, ULONG, ULONG)
inline constexpr std::uint32_t kOrdinalNtClose = 187;                         // NTSTATUS NTAPI NtClose(HANDLE) @4
inline constexpr std::uint32_t kOrdinalNtCreateFile = 190;                    // NTSTATUS NTAPI NtCreateFile(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG) @36 (Xbox: 9 args, no EaBuffer)
inline constexpr std::uint32_t kOrdinalNtFreeVirtualMemory = 199;            // NTSTATUS NTAPI NtFreeVirtualMemory(PVOID*, PSIZE_T, ULONG)
inline constexpr std::uint32_t kOrdinalNtOpenFile = 202;                      // NTSTATUS NTAPI NtOpenFile(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, ULONG, ULONG) @24
inline constexpr std::uint32_t kOrdinalNtQueryInformationFile = 211;          // NTSTATUS NTAPI NtQueryInformationFile(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, FILE_INFORMATION_CLASS) @20
inline constexpr std::uint32_t kOrdinalNtReadFile = 219;                      // NTSTATUS NTAPI NtReadFile(HANDLE, HANDLE, PIO_APC_ROUTINE, PVOID, PIO_STATUS_BLOCK, PVOID, ULONG, PLARGE_INTEGER) @32 (Xbox: 8 args, no Key)
inline constexpr std::uint32_t kOrdinalNtWriteFile = 236;                     // NTSTATUS NTAPI NtWriteFile(HANDLE, HANDLE, PIO_APC_ROUTINE, PVOID, PIO_STATUS_BLOCK, PVOID, ULONG, PLARGE_INTEGER) @32
inline constexpr std::uint32_t kOrdinalRtlInitAnsiString = 289;              // VOID NTAPI RtlInitAnsiString(PANSI_STRING, PCSZ)
inline constexpr std::uint32_t kOrdinalRtlMoveMemory = 298;                  // VOID NTAPI RtlMoveMemory(PVOID Destination, const VOID* Source, ULONG Length) @12 (RtlCopyMemory is a macro alias for this in nxdk, not a separate export)
inline constexpr std::uint32_t kOrdinalRtlZeroMemory = 320;                  // VOID NTAPI RtlZeroMemory(VOID* Destination, SIZE_T Length) @8

// Hardcoded stock-Xbox KeQueryPerformanceFrequency value (733.33 MHz Pentium
// III time base, 0x2BB5C755). Games commonly compare against this literal.
inline constexpr std::uint64_t kXboxPerformanceFrequency = 733333333ULL;

// CAIRNX phase-4 device hooks. These are NOT real xboxkrnl exports: they sit
// in an unused ordinal range (>= 400) and stand in for the XID controller and
// the guest framebuffer path so the live RuntimeSession pipeline (input ->
// guest -> frame output) can be exercised end to end by test XBEs. Real Xbox
// XID is USB-based and the NV2A/D3D pipeline is still unimplemented.
inline constexpr std::uint32_t kOrdinalCairnXidRead = 400;        // ULONG CairnXidRead(void* out32)
inline constexpr std::uint32_t kOrdinalCairnFramePresent = 401;   // ULONG CairnFramePresent(const void* pixels, ULONG w, ULONG h)
inline constexpr std::uint32_t kOrdinalCairnFramePattern = 402;   // ULONG CairnFramePattern(ULONG frameIndex)

// CAIRNX phase-8 audio hooks. Like the 400..402 hooks these are NOT real
// xboxkrnl exports: they sit in an unused ordinal range so test XBEs can drive
// the CAIRNX 48 kHz stereo AudioBuffer without a real MCPX APU / AC'97 codec /
// DirectSound implementation (which is future work).
inline constexpr std::uint32_t kOrdinalCairnAudioSubmit = 403;  // ULONG CairnAudioSubmit(const int16_t* pcm, ULONG frames, ULONG sampleRate)
inline constexpr std::uint32_t kOrdinalCairnAudioTone = 404;    // ULONG CairnAudioTone(ULONG freqHz, ULONG durationMs)

// Minimal single-threaded Xbox kernel HLE. The XBE loader patches kernel thunk
// slots to per-ordinal trampoline addresses; the runtime calls dispatch() when
// guest EIP reaches one of those addresses. Calls are emulated with their real
// x86 calling convention (stdcall callee cleanup, cdecl for variadic DbgPrint).
class KernelHle final {
public:
    // Phase-10 save-state snapshot of the HLE bookkeeping that is not guest
    // RAM: heap bump pointer, free/allocated block lists, event states, guest
    // time/tick counters, kernel call counters and the minimal APU register
    // placeholder. Logs are host diagnostics and are not part of a save state.
    struct HeapState {
        std::uint32_t heapBump = 0;
        std::vector<std::pair<std::uint32_t, std::uint32_t>> freeBlocks;  // address -> size
        std::vector<std::pair<std::uint32_t, std::uint32_t>> allocated;   // address -> size
        std::vector<std::pair<std::uint32_t, bool>> events;                // address -> signaled
        std::uint64_t tickCount = 0;
        std::uint64_t systemTime = 0;
        std::uint64_t kernelCalls = 0;
        std::uint32_t framePresentCount = 0;
        std::uint32_t patternCount = 0;
        std::uint32_t audioSubmitCount = 0;
        std::uint32_t audioToneCount = 0;
        std::uint32_t apuControl = 1;
        std::uint32_t apuPcmOutVolume = 0xFFFFFFFFU;
        std::uint32_t apuSampleRate = kAudioSampleRate;
    };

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

    // Phase-8 audio attachment: CairnAudioSubmit / CairnAudioTone write into
    // this 48 kHz stereo AudioBuffer (owned by the caller).
    void attachAudio(AudioBuffer* audio) noexcept {
        audio_ = audio;
        apu_.setAttached(audio != nullptr);
    }
    [[nodiscard]] bool hasAudio() const noexcept { return audio_ != nullptr; }
    [[nodiscard]] std::uint32_t audioSubmitCount() const noexcept { return audioSubmitCount_; }
    [[nodiscard]] std::uint32_t audioToneCount() const noexcept { return audioToneCount_; }
    [[nodiscard]] const ApuState& apuState() const noexcept { return apu_; }

    // Phase-6 virtual file system (D:\ .xiso read-only, T:\/U:\ memory).
    // attachVfs also records the mount state in the log ([VFS] lines).
    void attachVfs(VirtualFileSystem* vfs);
    [[nodiscard]] VirtualFileSystem* vfs() const noexcept { return vfs_; }
    [[nodiscard]] bool hasVfs() const noexcept { return vfs_ != nullptr; }
    [[nodiscard]] std::uint64_t performanceCounter() const noexcept { return lastPerformanceCounter_; }
    [[nodiscard]] std::uint64_t systemTime() const noexcept { return systemTime_; }
    [[nodiscard]] bool eventState(std::uint32_t eventAddress) const noexcept;

    // Phase-10 save-state support: snapshot, validation and restore of the
    // heap/event/counter/APU bookkeeping. isValidHeapState() checks every
    // block range and register value before anything is mutated.
    [[nodiscard]] HeapState saveHeapState() const;
    [[nodiscard]] bool isValidHeapState(const HeapState& state) const noexcept;
    [[nodiscard]] bool restoreHeapState(const HeapState& state) noexcept;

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
    void finishStdCall64(std::uint32_t esp, std::uint32_t returnAddress,
                         std::uint32_t popBytes, std::uint64_t returnValue);

    // Phase-6 kernel file I/O helpers.
    std::uint32_t createFileCore(bool openOnly,
                                 std::uint32_t fileHandlePtr,
                                 std::uint32_t desiredAccess,
                                 std::uint32_t objectAttributes,
                                 std::uint32_t ioStatusBlock,
                                 std::uint32_t shareAccess,
                                 std::uint32_t createDisposition,
                                 std::uint32_t createOptions,
                                 DispatchResult& result);
    std::uint32_t queryInformationFileCore(std::uint32_t handle,
                                           std::uint32_t ioStatusBlock,
                                           std::uint32_t fileInformation,
                                           std::uint32_t length,
                                           std::uint32_t informationClass,
                                           DispatchResult& result);
    bool writeIoStatusBlock(std::uint32_t ioStatusBlock, std::uint32_t status, std::uint32_t information);
    bool moveGuestMemory(std::uint32_t destination, std::uint32_t source, std::uint32_t length);
    bool readGuestI64(std::uint32_t address, std::int64_t& out);
    std::uint64_t performanceCounterNow();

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
    AudioBuffer* audio_ = nullptr;
    std::uint32_t audioSubmitCount_ = 0;
    std::uint32_t audioToneCount_ = 0;
    ApuState apu_;
    VirtualFileSystem* vfs_ = nullptr;
    std::chrono::steady_clock::time_point perfEpoch_;
    std::uint64_t lastPerformanceCounter_ = 0;
};

}  // namespace cairn
