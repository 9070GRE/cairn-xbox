#include "cairn/loader.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <memory>
#include <span>
#include <string>

#include "cairn/xiso.hpp"

namespace cairn {

namespace {

constexpr std::uint32_t kMaxHeaderSize = 1U * 1024U * 1024U;
constexpr std::uint32_t kMaxKernelThunkEntries = 1024U;
constexpr std::uint32_t kHeapAlignment = 0x10000U;  // 64 KiB

std::string hex32(std::uint32_t value) {
    char buffer[16] = {};
    std::snprintf(buffer, sizeof(buffer), "0x%08X", static_cast<unsigned int>(value));
    return std::string(buffer);
}

bool endsWithIgnoreCase(const std::string& value, const char* suffix) {
    const std::size_t suffixLength = std::char_traits<char>::length(suffix);
    if (value.size() < suffixLength) {
        return false;
    }
    const std::size_t start = value.size() - suffixLength;
    for (std::size_t i = 0; i < suffixLength; ++i) {
        unsigned char a = static_cast<unsigned char>(value[start + i]);
        unsigned char b = static_cast<unsigned char>(suffix[i]);
        if (a >= 'A' && a <= 'Z') {
            a = static_cast<unsigned char>(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = static_cast<unsigned char>(b - 'A' + 'a');
        }
        if (a != b) {
            return false;
        }
    }
    return true;
}

bool readGuestU32(const GuestMemory& memory, std::uint32_t address, std::uint32_t& out) {
    std::array<std::byte, 4> bytes{};
    if (!memory.read(address, std::span<std::byte>(bytes.data(), bytes.size()))) {
        return false;
    }
    out = static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[0])) |
          (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[1])) << 8) |
          (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[2])) << 16) |
          (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[3])) << 24);
    return true;
}

bool writeGuestU32(GuestMemory& memory, std::uint32_t address, std::uint32_t value) {
    std::array<std::byte, 4> bytes{};
    bytes[0] = static_cast<std::byte>(value & 0xFFU);
    bytes[1] = static_cast<std::byte>((value >> 8) & 0xFFU);
    bytes[2] = static_cast<std::byte>((value >> 16) & 0xFFU);
    bytes[3] = static_cast<std::byte>((value >> 24) & 0xFFU);
    return memory.write(address, std::span<const std::byte>(bytes.data(), bytes.size()));
}

bool writeZeros(GuestMemory& memory, std::uint32_t address, std::uint32_t length, std::string& error) {
    if (length == 0) {
        return true;
    }
    const std::array<std::byte, 256> zeros{};
    std::uint32_t written = 0;
    while (written < length) {
        const std::uint32_t chunk = std::min<std::uint32_t>(length - written, static_cast<std::uint32_t>(zeros.size()));
        if (!memory.write(address + written, std::span<const std::byte>(zeros.data(), chunk))) {
            error = "guest memory zero-fill out of bounds at " + hex32(address + written);
            return false;
        }
        written += chunk;
    }
    return true;
}

// Phase 12: prepares the 4 KiB guest TEB/TLS page reached through FS:[...].
// Every write is bounds checked; a failure leaves a readable error.
bool writeInitialTeb(GuestMemory& memory,
                     std::uint32_t stackTop,
                     std::uint32_t stackBottom,
                     std::string& error) {
    if (!writeZeros(memory, kTebBase, kTebSize, error)) {
        return false;
    }
    const std::uint32_t tlsArray = kTebBase + kTebTlsArrayOffset;
    const std::uint32_t tlsBlock = kTebBase + kTebTlsBlockOffset;
    const std::uint32_t threadObject = kTebBase + kTebThreadObjectOffset;
    const std::uint32_t fields[][2] = {
        {0x00U, 0xFFFFFFFFU},                 // ExceptionList: end of SEH chain
        {kFsOffsetTlsArray, tlsArray},        // Xbox FS_STRUCTURE: TLS pointer array
        {0x08U, stackBottom},                 // legacy NT_TIB.StackLimit
        {0x14U, 0U},                          // ArbitraryUserPointer
        {0x18U, kTebBase},                    // legacy NT_TIB.Self
        {0x1CU, kTebBase},                    // KPCR self pointer
        {0x20U, kTebProcessId},               // process id
        {kFsOffsetCurrentIrql, 0U},           // CurrentIrql
        {kFsOffsetThreadObject, threadObject},// ThreadObject (main KTHREAD)
        {0x2CU, tlsBlock},                    // legacy TLS pointer mirror
        {0x30U, 0U},                          // PEB pointer (not modelled)
        {0x34U, 0U},                          // LastErrorValue
    };
    for (const auto& field : fields) {
        if (!writeGuestU32(memory, kTebBase + field[0], field[1])) {
            error = "failed to initialize TEB field at " + hex32(kTebBase + field[0]);
            return false;
        }
    }
    // Main thread TLS array -> TLS block. TlsData header sits at TLS block - 4
    // and holds a self-pointer to the block (nxdk WinapiThreadStartup layout;
    // TlsData is always 12 mod 16 so the block start is 16-byte aligned).
    if (!writeGuestU32(memory, tlsArray, tlsBlock) ||
        !writeGuestU32(memory, tlsBlock - 4U, tlsBlock)) {
        error = "failed to initialize main thread TLS array";
        return false;
    }
    // Main thread KTHREAD (only the fields nxdk reads are populated).
    const std::uint32_t threadFields[][2] = {
        {kThreadOffsetStackBase, stackTop},
        {kThreadOffsetStackLimit, stackBottom},
        {kThreadOffsetKernelStack, stackTop},
        {kThreadOffsetTlsData, tlsBlock - 4U},
        {kThreadOffsetUniqueThread, kTebThreadId},
    };
    for (const auto& field : threadFields) {
        if (!writeGuestU32(memory, threadObject + field[0], field[1])) {
            error = "failed to initialize main KTHREAD field at " +
                    hex32(threadObject + field[0]);
            return false;
        }
    }
    return true;
}

// Phase 11/13: writes the initial value of a kernel DATA export at its
// kernelDataAddress() slot. The guest loads the pointer from its kernel thunk
// slot and dereferences it as the export's value.
bool writeKernelDataExport(GuestMemory& memory,
                           std::uint32_t ordinal,
                           const std::string& displayName,
                           std::string& error) {
    const std::uint32_t address = kernelDataAddress(ordinal);
    auto fail = [&](const std::string& what) {
        error = "failed to write kernel data export " + std::to_string(ordinal) + " (" + what + ")";
        return false;
    };
    if (ordinal == kOrdinalXboxHardwareInfo) {
        if (!writeGuestU32(memory, address, 0U)) {  // Flags: 0 = retail, no devkit flags
            return fail("XboxHardwareInfo flags");
        }
        std::array<std::byte, 4> revision{};
        revision[0] = static_cast<std::byte>(0xA1);  // GpuRevision (NV2A A1)
        revision[1] = static_cast<std::byte>(0xB1);  // McpRevision (MCPX B1)
        revision[2] = std::byte{0};
        revision[3] = std::byte{0};
        if (!memory.write(address + 4U, std::span<const std::byte>(revision.data(), revision.size()))) {
            return fail("XboxHardwareInfo revisions");
        }
        return true;
    }
    if (ordinal == kOrdinalXeImageFileName) {
        // ANSI_STRING XeImageFileName = { Length, MaximumLength, Buffer }.
        std::string path = displayName.empty() ? std::string("default.xbe") : displayName;
        std::string full = "D:\\" + path;
        if (full.size() > 250U) {
            full.resize(250U);
        }
        const std::uint32_t length = static_cast<std::uint32_t>(full.size());
        if (!writeGuestU32(memory, address, (length & 0xFFFFU) | ((length + 1U) << 16)) ||
            !writeGuestU32(memory, address + 4U, kXeImageFileNameStringAddress)) {
            return fail("XeImageFileName descriptor");
        }
        std::array<std::byte, 256> buffer{};
        for (std::size_t i = 0; i < full.size(); ++i) {
            buffer[i] = static_cast<std::byte>(full[i]);
        }
        if (!memory.write(kXeImageFileNameStringAddress,
                          std::span<const std::byte>(buffer.data(), buffer.size()))) {
            return fail("XeImageFileName string");
        }
        return true;
    }
    if (ordinal == kOrdinalXboxKrnlVersion) {
        // Retail 5838 layout: Major=1, Minor=0, Build=5838 (0x16CE) split into
        // the upper 16 bits. Matches the stock kernel version nxdk expects.
        if (!writeGuestU32(memory, address, 0x16CE0100U)) {
            return fail("XboxKrnlVersion");
        }
        return true;
    }
    if (ordinal == kOrdinalKdDebuggerNotPresent) {
        return writeGuestU32(memory, address, 1U) ? true : fail("KdDebuggerNotPresent");
    }
    if (ordinal == kOrdinalKdDebuggerEnabled) {
        return writeGuestU32(memory, address, 0U) ? true : fail("KdDebuggerEnabled");
    }
    if (ordinal == kOrdinalKeSystemTime || ordinal == kOrdinalKeInterruptTime) {
        // Deterministic 64-bit 100 ns time values (base 0x01DC000000000000).
        if (!writeGuestU32(memory, address, 0x00000000U) || !writeGuestU32(memory, address + 4U, 0x01DC0000U)) {
            return fail("KeSystemTime/KeInterruptTime");
        }
        return true;
    }
    if (ordinal == kOrdinalKeTickCountData || ordinal == kOrdinalKeTimeIncrement ||
        ordinal == kOrdinalLaunchDataPage) {
        return writeGuestU32(memory, address, 0U) ? true : fail("u32 data export");
    }
    if (ordinal == kOrdinalKiBugCheckData) {
        return writeZeros(memory, address, 0x100U, error) ? true : fail("KiBugCheckData");
    }
    if (ordinal == kOrdinalMmGlobalData) {
        return writeZeros(memory, address, 0x40U, error) ? true : fail("MmGlobalData");
    }
    // OBJECT_TYPE data exports (ExEventObjectType, PsThreadObjectType, ...):
    // a small zeroed object type descriptor whose address the guest passes to
    // ObReferenceObjectByHandle.
    if (!writeZeros(memory, address, 16U, error)) {
        return fail("object type");
    }
    return true;
}

bool copyRange(const ByteReader& reader,
               std::uint64_t fileOffset,
               GuestMemory& memory,
               std::uint32_t address,
               std::uint32_t length,
               std::string& error) {
    if (length == 0) {
        return true;
    }
    constexpr std::uint32_t kChunkSize = 4096U;
    std::array<std::byte, kChunkSize> buffer{};
    std::uint32_t copied = 0;
    while (copied < length) {
        const std::uint32_t chunk = std::min<std::uint32_t>(length - copied, kChunkSize);
        if (fileOffset > reader.size() || reader.size() - fileOffset < chunk ||
            !reader.readExact(fileOffset, std::span<std::byte>(buffer.data(), chunk))) {
            error = "failed to read XBE data at file offset 0x" + hex32(static_cast<std::uint32_t>(fileOffset));
            return false;
        }
        if (!memory.write(address + copied, std::span<const std::byte>(buffer.data(), chunk))) {
            error = "guest memory write out of bounds at " + hex32(address + copied);
            return false;
        }
        fileOffset += chunk;
        copied += chunk;
    }
    return true;
}

}  // namespace

bool loadXbeImage(const ByteReader& reader,
                  const std::string& displayName,
                  GuestMemory& memory,
                  LoadedImage& out,
                  std::string& error) {
    out = LoadedImage{};
    error.clear();

    if (memory.size() < kGuestRamSize) {
        error = "guest RAM is smaller than the required 64 MiB";
        return false;
    }

    std::uint32_t magic = 0;
    const bool hasXbeMagic = reader.size() >= 4 && reader.readU32LE(0, magic) && magic == kXbeMagic;
    const bool isXbeName = endsWithIgnoreCase(displayName, ".xbe");

    std::unique_ptr<SliceReader> xbeSlice;
    const ByteReader* xbe = &reader;

    if (!hasXbeMagic && !isXbeName) {
        // Not an XBE by magic or name: try an XDVDFS disc image and use its
        // default.xbe. A .xbe name is left to parseXbe for a direct error.
        XisoInfo xiso;
        std::string xisoError;
        if (!parseXiso(reader, xiso, xisoError)) {
            error = "unsupported game file: " + xisoError;
            return false;
        }
        if (!xiso.hasDefaultXbe) {
            error = "disc image does not contain default.xbe";
            return false;
        }
        if (!xiso.defaultXbeParsed) {
            error = xiso.defaultXbeError.empty() ? std::string("default.xbe could not be parsed")
                                                 : xiso.defaultXbeError;
            return false;
        }
        out.fromXiso = true;
        out.xbeOffset = xiso.defaultXbeOffset;
        out.xbeSize = xiso.defaultXbeSize;
        out.format = "XISO";
        xbeSlice = std::make_unique<SliceReader>(reader, xiso.defaultXbeOffset, xiso.defaultXbeSize);
        xbe = xbeSlice.get();
    } else {
        out.fromXiso = false;
        out.xbeOffset = 0;
        out.xbeSize = reader.size();
        out.format = "XBE";
    }

    XbeInfo info;
    std::string parseError;
    if (!parseXbe(*xbe, info, parseError)) {
        error = "XBE parse failed: " + parseError;
        return false;
    }

    const std::uint32_t base = info.baseAddress;
    if (info.sizeOfHeaders < 0x178U || info.sizeOfHeaders > kMaxHeaderSize) {
        error = "invalid XBE header size: " + std::to_string(info.sizeOfHeaders) + " bytes";
        return false;
    }
    if (info.sizeOfHeaders > xbe->size()) {
        error = "XBE headers extend past the end of the file";
        return false;
    }
    const std::uint64_t headerEnd = static_cast<std::uint64_t>(base) + info.sizeOfHeaders;
    if (headerEnd > kTrampolineBase) {
        error = "XBE headers overlap the reserved runtime region (end " +
                hex32(static_cast<std::uint32_t>(headerEnd)) + ")";
        return false;
    }

    std::uint64_t maxEnd = headerEnd;
    for (std::size_t i = 0; i < info.sections.size(); ++i) {
        const XbeSection& section = info.sections[i];
        const std::uint64_t virtualEnd =
            static_cast<std::uint64_t>(section.virtualAddress) + section.virtualSize;
        if (virtualEnd > kTrampolineBase) {
            error = "section " + std::to_string(i) +
                    " overlaps the reserved runtime region (virtual end " +
                    hex32(static_cast<std::uint32_t>(std::min<std::uint64_t>(virtualEnd, 0xFFFFFFFFULL))) + ")";
            return false;
        }
        if (section.rawSize > 0) {
            const std::uint64_t rawEnd =
                static_cast<std::uint64_t>(section.rawAddress) + section.rawSize;
            if (section.rawAddress >= xbe->size() || rawEnd > xbe->size()) {
                error = "section " + std::to_string(i) + " raw data extends past the end of the file";
                return false;
            }
        }
        if (virtualEnd > maxEnd) {
            maxEnd = virtualEnd;
        }
    }

    // Map headers at the image base address.
    if (!copyRange(*xbe, 0, memory, base, info.sizeOfHeaders, error)) {
        return false;
    }

    // Map every section raw data into its virtual range and zero-fill the
    // remaining virtual tail so later loads of smaller data stay deterministic.
    for (std::size_t i = 0; i < info.sections.size(); ++i) {
        const XbeSection& section = info.sections[i];
        const std::uint32_t copySize = std::min(section.rawSize, section.virtualSize);
        if (copySize > 0) {
            if (!copyRange(*xbe, section.rawAddress, memory, section.virtualAddress, copySize, error)) {
                return false;
            }
        }
        const std::uint32_t tailSize = section.virtualSize - copySize;
        if (!writeZeros(memory, section.virtualAddress + copySize, tailSize, error)) {
            return false;
        }
    }

    // Entry point must land inside an executable section that was mapped.
    bool entryIsExecutable = false;
    for (const XbeSection& section : info.sections) {
        if ((section.flags & kXbeSectionFlagExecutable) == 0) {
            continue;
        }
        const std::uint64_t start = section.virtualAddress;
        const std::uint64_t end = start + section.virtualSize;
        if (static_cast<std::uint64_t>(info.entryPoint) >= start &&
            static_cast<std::uint64_t>(info.entryPoint) < end) {
            entryIsExecutable = true;
            break;
        }
    }
    if (!entryIsExecutable) {
        error = "entry point " + hex32(info.entryPoint) + " is not inside an executable section";
        return false;
    }

    // Patch the kernel thunk table: each nonzero entry is 0x80000000 | ordinal
    // and is replaced with a unique HLE trampoline address.
    if (info.kernelThunkAddress != 0) {
        const std::uint32_t thunkTable = info.kernelThunkAddress;
        if (thunkTable >= kTrampolineBase) {
            error = "kernel thunk table address " + hex32(thunkTable) + " is outside guest image memory";
            return false;
        }
        bool terminated = false;
        for (std::uint32_t i = 0; i < kMaxKernelThunkEntries; ++i) {
            const std::uint64_t slot64 = static_cast<std::uint64_t>(thunkTable) + static_cast<std::uint64_t>(i) * 4U;
            if (slot64 + 4U > kTrampolineBase) {
                error = "kernel thunk table runs into the reserved runtime region";
                return false;
            }
            const std::uint32_t slot = static_cast<std::uint32_t>(slot64);
            std::uint32_t entry = 0;
            if (!readGuestU32(memory, slot, entry)) {
                error = "kernel thunk table entry at " + hex32(slot) + " is outside guest memory";
                return false;
            }
            if (entry == 0) {
                terminated = true;
                break;
            }
            if ((entry & 0x80000000U) == 0) {
                error = "invalid kernel thunk entry " + hex32(entry) + " at " + hex32(slot);
                return false;
            }
            const std::uint32_t ordinal = entry & 0x7FFFFFFFU;
            if (ordinal == 0 || ordinal >= kMaxKernelOrdinal) {
                error = "kernel ordinal out of range: " + std::to_string(ordinal) + " at " + hex32(slot);
                return false;
            }
            if (isKernelDataExport(ordinal)) {
                // Phase 11: data exports resolve to a readable guest RAM
                // slot holding the export value (the guest reads/dereferences
                // the thunk slot as a pointer, it never executes there).
                if (!writeKernelDataExport(memory, ordinal, displayName, error)) {
                    return false;
                }
                const std::uint32_t dataAddress = kernelDataAddress(ordinal);
                if (!writeGuestU32(memory, slot, dataAddress)) {
                    error = "failed to patch kernel data thunk slot at " + hex32(slot);
                    return false;
                }
                out.kernelImports.push_back(KernelImport{ordinal, slot, dataAddress});
                continue;
            }
            const std::uint32_t trampoline = kernelTrampolineAddress(ordinal);
            if (!writeGuestU32(memory, slot, trampoline)) {
                error = "failed to patch kernel thunk slot at " + hex32(slot);
                return false;
            }
            // Marker bytes for the trampoline slot (INT 0x2E; RET). The
            // interpreter dispatches by address before fetching these bytes.
            const std::array<std::byte, 2> marker{std::byte{0xCD}, std::byte{0x2E}};
            if (!memory.write(trampoline, std::span<const std::byte>(marker.data(), marker.size()))) {
                error = "failed to write HLE trampoline at " + hex32(trampoline);
                return false;
            }
            out.kernelImports.push_back(KernelImport{ordinal, slot, trampoline});
        }
        if (!terminated) {
            error = "kernel thunk table is not zero-terminated within " +
                    std::to_string(kMaxKernelThunkEntries) + " entries";
            return false;
        }
    }

    // Reserve the 1 MiB stack and place the host return sentinel at the initial
    // 16-byte-aligned ESP so a RET from the entry point stops cleanly.
    out.stackBottom = kStackBottom;
    out.stackTop = kStackTop;
    out.initialEsp = kInitialEsp;
    if (!writeGuestU32(memory, out.initialEsp, kHostExitAddress)) {
        error = "failed to prepare the initial stack frame";
        return false;
    }

    // Phase 12: initialize the guest TEB/TLS page (FS.base = kTebBase).
    if (!writeInitialTeb(memory, out.stackTop, out.stackBottom, error)) {
        return false;
    }

    // Place the HLE heap between the loaded image and the trampoline region.
    const std::uint64_t alignedHeap = (maxEnd + kHeapAlignment - 1ULL) & ~static_cast<std::uint64_t>(kHeapAlignment - 1ULL);
    if (alignedHeap >= kTrampolineBase) {
        error = "XBE image leaves no room for the HLE heap";
        return false;
    }
    const std::uint32_t heapBase =
        alignedHeap < static_cast<std::uint64_t>(kHeapAlignment) ? kHeapAlignment
                                                                 : static_cast<std::uint32_t>(alignedHeap);
    out.heapBase = heapBase;
    out.heapLimit = kTrampolineBase;
    out.imageEnd = static_cast<std::uint32_t>(maxEnd);
    out.entryPoint = info.entryPoint;
    out.info = std::move(info);
    return true;
}

}  // namespace cairn
