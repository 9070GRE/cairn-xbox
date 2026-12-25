#pragma once

#include <array>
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
inline constexpr std::uint32_t kOrdinalMmClaimGpuInstanceMemory = 168;     // PVOID NTAPI MmClaimGpuInstanceMemory(SIZE_T, SIZE_T*) @8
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

// Phase-11 xboxkrnl exports (cross-checked against the nxdk xboxkrnl.exe.def
// ordinals / @N stdcall byte counts and xboxkrnl.h prototypes, and the
// xboxdevwiki Kernel exports table).
inline constexpr std::uint32_t kOrdinalKeGetCurrentIrql = 103;           // KIRQL NTAPI KeGetCurrentIrql(void) @0
inline constexpr std::uint32_t kOrdinalKeQueryInterruptTime = 125;       // ULONGLONG NTAPI KeQueryInterruptTime(void) @0 (EDX:EAX)
inline constexpr std::uint32_t kOrdinalKeStallExecutionProcessor = 151;  // VOID NTAPI KeStallExecutionProcessor(ULONG MicroSeconds) @4
inline constexpr std::uint32_t kOrdinalKfRaiseIrql = 160;                // KIRQL FASTCALL KfRaiseIrql(KIRQL NewIrql) (ECX arg, 0 stack bytes)
inline constexpr std::uint32_t kOrdinalKfLowerIrql = 161;                // VOID FASTCALL KfLowerIrql(KIRQL NewIrql) (ECX arg, 0 stack bytes)
inline constexpr std::uint32_t kOrdinalMmGetPhysicalAddress = 173;       // ULONG_PTR NTAPI MmGetPhysicalAddress(PVOID BaseAddress) @4
inline constexpr std::uint32_t kOrdinalMmIsAddressValid = 174;           // BOOLEAN NTAPI MmIsAddressValid(PVOID VirtualAddress) @4
inline constexpr std::uint32_t kOrdinalMmQueryAllocationSize = 180;      // SIZE_T NTAPI MmQueryAllocationSize(PVOID BaseAddress) @4
inline constexpr std::uint32_t kOrdinalNtQueryVirtualMemory = 217;       // NTSTATUS NTAPI NtQueryVirtualMemory(PVOID BaseAddress, PMEMORY_BASIC_INFORMATION MemoryInformation) @8
inline constexpr std::uint32_t kOrdinalRtlCompareMemory = 268;           // SIZE_T NTAPI RtlCompareMemory(const VOID* Source1, const VOID* Source2, SIZE_T Length) @12
inline constexpr std::uint32_t kOrdinalRtlEqualString = 279;             // BOOLEAN NTAPI RtlEqualString(PSTRING String1, PSTRING String2, BOOLEAN CaseInSensitive) @12
inline constexpr std::uint32_t kOrdinalRtlInitUnicodeString = 290;       // VOID NTAPI RtlInitUnicodeString(PUNICODE_STRING DestinationString, PCWSTR SourceString) @8
inline constexpr std::uint32_t kOrdinalRtlUnicodeStringToAnsiString = 308;  // NTSTATUS NTAPI RtlUnicodeStringToAnsiString(PSTRING DestinationString, PUNICODE_STRING SourceString, BOOLEAN AllocateDestinationString) @12

// Phase-12 xboxkrnl exports (cross-checked against the nxdk
// xboxkrnl.exe.def @N stdcall byte counts / @ fastcall marker and the
// xboxkrnl.h prototypes). These cover the runtime calls nxdk-style CRT and
// homebrew startup code hit right after the TEB/SEH prologue.
inline constexpr std::uint32_t kOrdinalKeBugCheck = 95;                     // VOID NTAPI KeBugCheck(ULONG BugCheckCode) @4
inline constexpr std::uint32_t kOrdinalKeInitializeDpc = 107;               // VOID NTAPI KeInitializeDpc(KDPC*, PKDEFERRED_ROUTINE, PVOID) @12
inline constexpr std::uint32_t kOrdinalKeInitializeTimerEx = 113;           // VOID NTAPI KeInitializeTimerEx(PKTIMER, TIMER_TYPE) @8
inline constexpr std::uint32_t kOrdinalKeSetTimer = 149;                    // BOOLEAN NTAPI KeSetTimer(PKTIMER, LARGE_INTEGER, PKDPC) @16
inline constexpr std::uint32_t kOrdinalObReferenceObjectByHandle = 246;     // NTSTATUS NTAPI ObReferenceObjectByHandle(HANDLE, POBJECT_TYPE, PVOID*) @12
inline constexpr std::uint32_t kOrdinalObfDereferenceObject = 250;          // VOID FASTCALL ObfDereferenceObject(PVOID) (ECX arg, 0 stack bytes)
inline constexpr std::uint32_t kOrdinalPsCreateSystemThreadEx = 255;        // NTSTATUS NTAPI PsCreateSystemThreadEx(10 args) @40
inline constexpr std::uint32_t kOrdinalPsTerminateSystemThread = 258;       // VOID NTAPI PsTerminateSystemThread(NTSTATUS) @4
inline constexpr std::uint32_t kOrdinalRtlAnsiStringToUnicodeString = 260;  // NTSTATUS NTAPI RtlAnsiStringToUnicodeString(PUNICODE_STRING, PSTRING, BOOLEAN) @12
inline constexpr std::uint32_t kOrdinalRtlAppendStringToString = 261;       // NTSTATUS NTAPI RtlAppendStringToString(PSTRING Destination, PSTRING Source) @8
inline constexpr std::uint32_t kOrdinalRtlFreeAnsiString = 286;             // VOID NTAPI RtlFreeAnsiString(PSTRING) @4
inline constexpr std::uint32_t kOrdinalRtlSnprintf = 361;

// Phase-13 xboxkrnl exports (cross-checked against the nxdk xboxkrnl.exe.def
// @N stdcall byte counts and the xboxkrnl.h prototypes).
inline constexpr std::uint32_t kOrdinalNtCreateMutant = 192;               // NTSTATUS NTAPI NtCreateMutant(PHANDLE, POBJECT_ATTRIBUTES, BOOLEAN) @12
inline constexpr std::uint32_t kOrdinalNtReleaseMutant = 221;              // NTSTATUS NTAPI NtReleaseMutant(HANDLE, PLONG) @8
inline constexpr std::uint32_t kOrdinalNtCreateEvent = 189;                // NTSTATUS NTAPI NtCreateEvent(PHANDLE, POBJECT_ATTRIBUTES, EVENT_TYPE, BOOLEAN) @16
inline constexpr std::uint32_t kOrdinalNtSetEvent = 225;                   // NTSTATUS NTAPI NtSetEvent(HANDLE, PLONG) @8
inline constexpr std::uint32_t kOrdinalNtClearEvent = 186;                 // NTSTATUS NTAPI NtClearEvent(HANDLE) @4
inline constexpr std::uint32_t kOrdinalNtPulseEvent = 205;                 // NTSTATUS NTAPI NtPulseEvent(HANDLE, PLONG) @8
inline constexpr std::uint32_t kOrdinalNtYieldExecution = 238;             // NTSTATUS NTAPI NtYieldExecution(void) @0
inline constexpr std::uint32_t kOrdinalNtWaitForSingleObject = 233;        // NTSTATUS NTAPI NtWaitForSingleObject(HANDLE, BOOLEAN, PLARGE_INTEGER) @12
inline constexpr std::uint32_t kOrdinalNtWaitForSingleObjectEx = 234;      // NTSTATUS NTAPI NtWaitForSingleObjectEx(HANDLE, BOOLEAN, PLARGE_INTEGER) @16
inline constexpr std::uint32_t kOrdinalNtWaitForMultipleObjectsEx = 235;   // NTSTATUS NTAPI NtWaitForMultipleObjectsEx(ULONG, PHANDLE, WAIT_TYPE, BOOLEAN, PLARGE_INTEGER) @20
inline constexpr std::uint32_t kOrdinalRtlInitializeCriticalSection = 291;  // VOID NTAPI RtlInitializeCriticalSection(PRTL_CRITICAL_SECTION) @4
inline constexpr std::uint32_t kOrdinalRtlEnterCriticalSection = 277;       // VOID NTAPI RtlEnterCriticalSection(PRTL_CRITICAL_SECTION) @4
inline constexpr std::uint32_t kOrdinalRtlLeaveCriticalSection = 294;       // VOID NTAPI RtlLeaveCriticalSection(PRTL_CRITICAL_SECTION) @4
inline constexpr std::uint32_t kOrdinalRtlTryEnterCriticalSection = 306;    // BOOLEAN NTAPI RtlTryEnterCriticalSection(PRTL_CRITICAL_SECTION) @4
inline constexpr std::uint32_t kOrdinalRtlNtStatusToDosError = 301;        // ULONG NTAPI RtlNtStatusToDosError(NTSTATUS) @4
inline constexpr std::uint32_t kOrdinalRtlRaiseException = 302;            // VOID NTAPI RtlRaiseException(PEXCEPTION_RECORD) @4
inline constexpr std::uint32_t kOrdinalKeGetCurrentThread = 104;           // PRKTHREAD FASTCALL KeGetCurrentThread(void) (no stack args)
inline constexpr std::uint32_t kOrdinalKeSetBasePriorityThread = 143;      // LONG NTAPI KeSetBasePriorityThread(PRKTHREAD, LONG) @8
inline constexpr std::uint32_t kOrdinalInterlockedExchange = 54;           // LONG FASTCALL InterlockedExchange(PLONG, LONG) (ECX=ptr, EDX=value, 0 stack bytes)
inline constexpr std::uint32_t kOrdinalExQueryNonVolatileSetting = 24;     // NTSTATUS NTAPI ExQueryNonVolatileSetting(ULONG, PULONG, PVOID, ULONG, PULONG) @20
inline constexpr std::uint32_t kOrdinalHalReadWritePCISpace = 46;          // VOID NTAPI HalReadWritePCISpace(ULONG, ULONG, ULONG, PVOID, ULONG, BOOLEAN) @24
inline constexpr std::uint32_t kOrdinalHalRegisterShutdownNotification = 47;  // VOID NTAPI HalRegisterShutdownNotification(PHAL_SHUTDOWN_REGISTRATION, BOOLEAN) @8
inline constexpr std::uint32_t kOrdinalHalGetInterruptVector = 44;        // VOID NTAPI HalGetInterruptVector(ULONG, PKIRQL, PUCHAR, PUCHAR) @8 (nxdk: 2 args)
inline constexpr std::uint32_t kOrdinalIoCreateSymbolicLink = 67;         // NTSTATUS NTAPI IoCreateSymbolicLink(PANSI_STRING, PANSI_STRING) @8
inline constexpr std::uint32_t kOrdinalIoDeleteSymbolicLink = 69;         // NTSTATUS NTAPI IoDeleteSymbolicLink(PANSI_STRING) @4
inline constexpr std::uint32_t kOrdinalKeInsertQueueDpc = 119;            // BOOLEAN NTAPI KeInsertQueueDpc(PKDPC, PVOID, PVOID) @12
inline constexpr std::uint32_t kOrdinalKeConnectInterrupt = 98;           // BOOLEAN NTAPI KeConnectInterrupt(PKINTERRUPT) @4
inline constexpr std::uint32_t kOrdinalKeInitializeInterrupt = 109;       // VOID NTAPI KeInitializeInterrupt(PKINTERRUPT, ...) @28
inline constexpr std::uint32_t kOrdinalAvGetSavedDataAddress = 1;         // PVOID NTAPI AvGetSavedDataAddress(void) @0
inline constexpr std::uint32_t kOrdinalAvSetSavedDataAddress = 4;         // VOID NTAPI AvSetSavedDataAddress(PVOID) @4
inline constexpr std::uint32_t kOrdinalAvSendTVEncoderOption = 2;         // VOID NTAPI AvSendTVEncoderOption(PVOID, ULONG, ULONG, ULONG*) @16
inline constexpr std::uint32_t kOrdinalAvSetDisplayMode = 3;              // ULONG NTAPI AvSetDisplayMode(PVOID, ULONG, ULONG, ULONG, ULONG, ULONG) @24
inline constexpr std::uint32_t kOrdinalMmPersistContiguousMemory = 178;   // VOID NTAPI MmPersistContiguousMemory(PVOID, ULONG, BOOLEAN) @12
inline constexpr std::uint32_t kOrdinalNtCreateSemaphore = 193;           // NTSTATUS NTAPI NtCreateSemaphore(PHANDLE, POBJECT_ATTRIBUTES, LONG, LONG) @16
inline constexpr std::uint32_t kOrdinalNtReleaseSemaphore = 222;          // NTSTATUS NTAPI NtReleaseSemaphore(HANDLE, ULONG, PLONG) @12
inline constexpr std::uint32_t kOrdinalNtOpenDirectoryObject = 201;       // NTSTATUS NTAPI NtOpenDirectoryObject(PHANDLE, POBJECT_ATTRIBUTES) @8
inline constexpr std::uint32_t kOrdinalNtOpenSymbolicLinkObject = 203;    // NTSTATUS NTAPI NtOpenSymbolicLinkObject(PHANDLE, POBJECT_ATTRIBUTES) @8
inline constexpr std::uint32_t kOrdinalNtQueryDirectoryObject = 208;      // NTSTATUS NTAPI NtQueryDirectoryObject(HANDLE, PVOID, ULONG, BOOLEAN, BOOLEAN, PULONG, PULONG) @24 (7 args)
inline constexpr std::uint32_t kOrdinalNtQueryFullAttributesFile = 210;   // NTSTATUS NTAPI NtQueryFullAttributesFile(POBJECT_ATTRIBUTES, PFILE_NETWORK_OPEN_INFORMATION) @8
inline constexpr std::uint32_t kOrdinalNtQueryVolumeInformationFile = 218; // NTSTATUS NTAPI NtQueryVolumeInformationFile(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, FS_INFORMATION_CLASS) @20
inline constexpr std::uint32_t kOrdinalNtSetInformationFile = 226;        // NTSTATUS NTAPI NtSetInformationFile(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, FILE_INFORMATION_CLASS) @20
inline constexpr std::uint32_t kOrdinalXcSHAInit = 335;                    // VOID NTAPI XcSHAInit(PUCHAR) @4
inline constexpr std::uint32_t kOrdinalXcSHAUpdate = 336;                  // VOID NTAPI XcSHAUpdate(PUCHAR, PUCHAR, ULONG) @12
inline constexpr std::uint32_t kOrdinalXcSHAFinal = 337;                   // VOID NTAPI XcSHAFinal(PUCHAR, PUCHAR) @8                   // INT CDECL RtlSnprintf(CHAR*, SIZE_T, CONST CHAR*, ...)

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

// CAIRNX phase-13 internal ordinal: the return sentinel placed on a created
// guest thread's initial stack. When EIP reaches kernelTrampolineAddress(398),
// dispatch() marks the current thread terminated and switches to the next
// runnable thread. Not a real xboxkrnl export (unused ordinal range >= 398).
inline constexpr std::uint32_t kOrdinalCairnThreadExit = 398;

// Phase-14 internal ordinals: return trampolines for guest interrupt service
// routines (ISR) and deferred procedure calls (DPC) invoked by the GPU IRQ
// delivery path. Not real xboxkrnl exports (unused ordinal range).
inline constexpr std::uint32_t kOrdinalCairnInterruptReturn = 399;
inline constexpr std::uint32_t kOrdinalCairnDpcReturn = 405;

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
        std::uint32_t currentIrql = 0;  // phase 11: current IRQL (KeGetCurrentIrql / KfRaiseIrql)
    };

    struct DispatchResult {
        ExitReason exit = ExitReason::None;  // None = continue guest execution
        std::string error;
        // Phase-14: the current thread blocked on an unsignaled event and no
        // other thread can run. The runtime should advance device time (vblank)
        // and deliver the pending GPU interrupt, never step the guest as-is.
        bool idle = false;
    };

    KernelHle(GuestMemory& memory,
              CpuState& cpu,
              std::uint32_t heapBase,
              std::uint32_t heapLimit,
              std::size_t maxLogLines = 256);

    [[nodiscard]] static bool isTrampolineAddress(std::uint32_t address, std::uint32_t& ordinal) noexcept;
    [[nodiscard]] static bool isImplementedOrdinal(std::uint32_t ordinal) noexcept;

    [[nodiscard]] DispatchResult dispatch(std::uint32_t ordinal);

    // Phase-15: logs_ is a fixed-capacity ring that keeps the NEWEST lines
    // (the oldest line is evicted once maxLogLines_ is reached).
    [[nodiscard]] const std::vector<std::string>& logs() const noexcept { return logs_; }
    [[nodiscard]] std::uint32_t droppedLogs() const noexcept { return droppedLogs_; }
    // Sequence numbers assigned to every log line ever appended (never reused).
    // firstLogSequence() + logs().size() == nextLogSequence().
    [[nodiscard]] std::uint64_t firstLogSequence() const noexcept { return logFirstSequence_; }
    [[nodiscard]] std::uint64_t nextLogSequence() const noexcept {
        return logFirstSequence_ + static_cast<std::uint64_t>(logs_.size());
    }
    [[nodiscard]] std::uint64_t kernelCalls() const noexcept { return kernelCalls_; }

    // --- Phase-15 repeated-log throttling ----------------------------------
    // High-frequency kernel events (GPU IRQ ISR/DPC entry, queued DPCs, event
    // pulses, idle event waits) are logged verbatim only for the first
    // kRepeatLogFirstVerbatim occurrences of each kind; every further
    // occurrence is folded into a counter and one summary line
    //   [HLE] GPU IRQ/DPC summary: isr=N dpc=N queued=N pulse=N waits=N
    // is emitted per kRepeatLogSummaryInterval suppressed events. The line is
    // also emitted early by flushRepeatLogSummary().
    enum class RepeatLogKind : std::uint8_t {
        GpuIsr = 0,
        GpuDpc,
        DpcQueued,
        EventPulse,
        EventWaitIdle,
        KindCount
    };
    static constexpr std::uint32_t kRepeatLogFirstVerbatim = 3;
    static constexpr std::uint32_t kRepeatLogSummaryInterval = 100;
    // Returns true when the caller should append the detailed line verbatim;
    // returns false when the event was counted instead (the summary line is
    // appended from here once kRepeatLogSummaryInterval events accumulated).
    bool throttleRepeatLog(RepeatLogKind kind);
    // Appends any pending summary line now (e.g. session stop).
    void flushRepeatLogSummary();
    [[nodiscard]] std::uint64_t repeatLogCount(RepeatLogKind kind) const noexcept {
        const auto index = static_cast<std::size_t>(kind);
        return index < static_cast<std::size_t>(RepeatLogKind::KindCount) ? repeatLogTotals_[index] : 0U;
    }
    [[nodiscard]] std::uint64_t repeatSummaryLines() const noexcept { return repeatSummaries_; }
    [[nodiscard]] std::uint64_t suppressedRepeatLogs() const noexcept;

    // --- Phase-21 hot-path HLE log throttling ------------------------------
    // Called from tight guest loops (XID polling, audio buffer submission, a
    // frame/timing wait loop). Each kind logs verbatim only for the first
    // kHotLogFirstVerbatim calls; later calls do NO string formatting — they
    // only bump integer counters and emit one summary line every
    // hotLogSummaryInterval(kind) folded calls. The caller must check the
    // return value BEFORE building the detailed line.
    enum class HotLogKind : std::uint8_t {
        XidRead = 0,      // [XID] CairnXidRead(...)  (every 4096 folded calls)
        AudioSubmit,      // [AUDIO] CairnAudioSubmit(...)
        AudioTone,        // [AUDIO] CairnAudioTone(...)
        PerfCounter,      // [HLE] KeQueryPerformanceCounter()
        InterruptTime,    // [HLE] KeQueryInterruptTime()
        StallExecution,   // [HLE] KeStallExecutionProcessor(...)
        DelayThread,      // [HLE] KeDelayExecutionThread(...)
        WaitSingleEx,     // [HLE] NtWaitForSingleObjectEx(...)
        WaitMultipleEx,   // [HLE] NtWaitForMultipleObjectsEx(...)
        KindCount
    };
    static constexpr std::uint32_t kHotLogFirstVerbatim = 3;
    // Returns true when the caller should append the detailed line verbatim;
    // returns false when the call was folded into the integer counter (a
    // summary line is appended from here once the interval is reached).
    bool throttleHotLog(HotLogKind kind);
    // Appends every pending folded-call summary now (session stop / flush).
    void flushHotLogSummaries();
    [[nodiscard]] static std::uint32_t hotLogSummaryInterval(HotLogKind kind) noexcept;
    [[nodiscard]] std::uint64_t hotLogCount(HotLogKind kind) const noexcept {
        const auto index = static_cast<std::size_t>(kind);
        return index < static_cast<std::size_t>(HotLogKind::KindCount) ? hotLogTotals_[index] : 0U;
    }
    [[nodiscard]] std::uint64_t hotLogSummaryLines() const noexcept { return hotLogSummaries_; }
    [[nodiscard]] std::uint64_t suppressedHotLogs() const noexcept;
    // Phase 13: called by the runtime when the current thread's EIP reaches
    // the host exit sentinel (the boot/entry thread returned from its entry
    // point). Terminates the current guest thread and switches to the next
    // runnable guest thread; returns false when no guest thread can run and
    // the session should end with ReturnedFromEntry.
    [[nodiscard]] bool handleThreadReturnAtSentinel();

    // --- Phase-14 GPU interrupt delivery (ISR + DPC) ----------------------
    // True when a connected guest interrupt routine should run now: the NV2A
    // IRQ line is asserted and no ISR/DPC guest call is currently active.
    [[nodiscard]] bool hasPendingInterrupt() const noexcept;
    // Builds the guest call frame for the registered ISR (saves the current
    // CPU context on an internal stack; the return trampoline restores it and
    // runs any queued DPCs). Returns false when nothing is deliverable.
    [[nodiscard]] bool deliverPendingInterrupt() noexcept;
    [[nodiscard]] bool inInterruptCall() const noexcept { return !irqFrames_.empty(); }
    [[nodiscard]] std::uint64_t interruptsDelivered() const noexcept { return interruptsDelivered_; }
    [[nodiscard]] std::uint64_t dpcsDelivered() const noexcept { return dpcsDelivered_; }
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
    // Phase 13: NV2A video mode requested through AvSetDisplayMode (0 when
    // the guest never configured a framebuffer). displayFbAddress() is the
    // guest RAM offset of the linear framebuffer nxdk's debugPrint draws into.
    [[nodiscard]] bool displayModeConfigured() const noexcept { return displayModeConfigured_; }
    [[nodiscard]] std::uint32_t displayFbAddress() const noexcept { return displayFbAddress_; }
    [[nodiscard]] std::uint32_t displayPitch() const noexcept { return displayPitch_; }
    [[nodiscard]] std::uint32_t displayFormat() const noexcept { return displayFormat_; }
    [[nodiscard]] std::uint32_t displayModeWord() const noexcept { return displayMode_; }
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
    bool formatPrintf(const std::string& format,
                      std::uint32_t esp,
                      std::size_t firstArgIndex,
                      std::size_t maxOutput,
                      const char* apiName,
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
    std::uint64_t logFirstSequence_ = 0;  // phase 15: sequence number of logs_[0]
    std::array<std::uint64_t, static_cast<std::size_t>(RepeatLogKind::KindCount)> repeatLogTotals_{};
    std::array<std::uint64_t, static_cast<std::size_t>(RepeatLogKind::KindCount)> repeatLogPending_{};
    std::uint64_t repeatLogPendingTotal_ = 0;
    std::uint64_t repeatSummaries_ = 0;
    std::array<std::uint64_t, static_cast<std::size_t>(HotLogKind::KindCount)> hotLogTotals_{};
    std::array<std::uint64_t, static_cast<std::size_t>(HotLogKind::KindCount)> hotLogPending_{};
    std::uint64_t hotLogSummaries_ = 0;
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
    std::uint32_t currentIrql_ = 0;  // phase 11: IRQL level (0 = PASSIVE_LEVEL)
    bool displayModeConfigured_ = false;
    std::uint32_t displayMode_ = 0;
    std::uint32_t displayFormat_ = 0;
    std::uint32_t displayPitch_ = 0;
    std::uint32_t displayFbAddress_ = 0;

    // --- Phase 13: minimal cooperative guest threads ---
    // nxdk's CRT starts main() on a thread created through
    // PsCreateSystemThreadEx, then the entry thread waits on its handle.
    // Each guest thread owns a saved CpuState plus guest KTHREAD/TEB/TLS/stack
    // memory on the HLE heap. Threads run cooperatively: a kernel wait, sleep
    // or yield may switch to another runnable thread inside dispatch().
    struct ThreadState {
        std::uint32_t handle = 0;       // guest handle (heap-stub object address)
        std::uint32_t threadId = 0;     // value written to ThreadId out param
        std::uint32_t kthread = 0;      // guest KTHREAD/ETHREAD object
        std::uint32_t tlsArray = 0;     // guest TLS pointer array
        std::uint32_t teb = 0;          // guest FS base (KPCR/TEB page)
        std::uint32_t stackTop = 0;
        std::uint32_t stackBottom = 0;
        CpuState cpu{};
        bool blocked = false;           // waiting on another thread's handle
        std::uint32_t waitHandle = 0;   // thread handle the blocked thread waits on
        bool terminated = false;
        std::uint32_t exitStatus = 0;
    };

    void ensureThreadTable();
    [[nodiscard]] std::size_t findThreadIndexByHandle(std::uint32_t handle) const noexcept;
    [[nodiscard]] std::size_t findThreadIndexByKthread(std::uint32_t kthread) const noexcept;
    void saveCurrentThread() noexcept;
    void loadThread(std::size_t index) noexcept;
    // Switches to the next runnable thread after the current one. Returns
    // false when no other thread can run (the caller keeps running).
    bool switchToRunnableThread(std::size_t skipIndex) noexcept;
    void terminateCurrentThread(std::uint32_t exitStatus);
    void wakeThreadsWaitingOn(std::uint32_t handle);
    bool deliverNextDpc() noexcept;
    [[nodiscard]] bool anyRunnableThread() const noexcept;
    [[nodiscard]] bool switchToThreadWaitingOn(std::uint32_t handle) noexcept;
    [[nodiscard]] std::uint32_t currentKthread() const noexcept;

    std::vector<ThreadState> threads_;
    std::size_t currentThread_ = 0;
    bool threadsInitialized_ = false;
    std::uint32_t nextThreadId_ = kTebThreadId + 4U;

    // --- Phase-14 interrupt / DPC bookkeeping ------------------------------
    struct GuestInterruptState {
        std::uint32_t isr = 0;
        std::uint32_t context = 0;
        std::uint32_t vector = 0;
        std::uint32_t irql = 0;
        bool connected = false;
    };
    struct GuestDpcState {
        std::uint32_t routine = 0;
        std::uint32_t context = 0;
    };
    struct QueuedDpc {
        std::uint32_t dpc = 0;
        std::uint32_t arg1 = 0;
        std::uint32_t arg2 = 0;
    };
    struct InterruptCallFrame {
        CpuState saved{};
        bool isDpc = false;
    };
    std::map<std::uint32_t, GuestInterruptState> interrupts_;
    std::map<std::uint32_t, GuestDpcState> dpcs_;
    std::vector<QueuedDpc> dpcQueue_;
    std::vector<InterruptCallFrame> irqFrames_;
    std::uint64_t interruptsDelivered_ = 0;
    std::uint64_t dpcsDelivered_ = 0;
};

}  // namespace cairn
