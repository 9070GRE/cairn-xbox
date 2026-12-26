#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <span>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "cairn/audio.hpp"
#include "cairn/block_cache.hpp"
#include "cairn/display.hpp"
#include "cairn/guest_memory.hpp"
#include "cairn/input.hpp"
#include "cairn/inspect.hpp"
#include "cairn/kernel_hle.hpp"
#include "cairn/loader.hpp"
#include "cairn/nv2a.hpp"
#include "cairn/nv2a_pgraph.hpp"
#include "cairn/perf.hpp"
#include "cairn/reader.hpp"
#include "cairn/runtime.hpp"
#include "cairn/savestate.hpp"
#include "cairn/session_log.hpp"
#include "cairn/vfs.hpp"
#include "cairn/xbe.hpp"
#include "cairn/xiso.hpp"
#include "cairn/x86.hpp"

#if !defined(_WIN32)
#include <fcntl.h>
#include <cstdlib>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

using namespace cairn;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const char* expression, const char* file, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "FAIL %s:%d: %s\n", file, line, expression);
    }
}

#define CHECK(expr) check(static_cast<bool>(expr), #expr, __FILE__, __LINE__)

std::span<const std::byte> spanOf(const std::vector<std::byte>& data) {
    return std::span<const std::byte>(data.data(), data.size());
}

void writeU16(std::vector<std::byte>& data, std::size_t offset, std::uint16_t value) {
    if (offset + 2 > data.size()) {
        return;
    }
    data[offset] = static_cast<std::byte>(value & 0xFF);
    data[offset + 1] = static_cast<std::byte>((value >> 8) & 0xFF);
}

void writeU32(std::vector<std::byte>& data, std::size_t offset, std::uint32_t value) {
    if (offset + 4 > data.size()) {
        return;
    }
    data[offset] = static_cast<std::byte>(value & 0xFF);
    data[offset + 1] = static_cast<std::byte>((value >> 8) & 0xFF);
    data[offset + 2] = static_cast<std::byte>((value >> 16) & 0xFF);
    data[offset + 3] = static_cast<std::byte>((value >> 24) & 0xFF);
}

struct XbeOptions {
    bool debug = false;
    bool corruptMagic = false;
    std::uint32_t titleId = 0x4E4D5832U;
    std::u16string title = u"Test Game";
    std::uint32_t entryPoint = 0x00011200U;
    std::uint32_t kernelThunk = 0x00012000U;
    std::uint32_t baseAddress = 0x00010000U;
    std::uint32_t sectionCount = 2;
    bool overrideCertificate = false;
    std::uint32_t certificateAddress = 0;
};

std::vector<std::byte> buildXbe(const XbeOptions& options = {}) {
    std::vector<std::byte> data(0x4000, std::byte{0});
    writeU32(data, 0x000, options.corruptMagic ? 0x12345678U : kXbeMagic);
    writeU32(data, 0x104, options.baseAddress);
    writeU32(data, 0x108, 0x1000);  // size of headers
    writeU32(data, 0x10C, 0x4000);  // size of image
    writeU32(data, 0x110, 0x178);   // size of image header
    writeU32(data, 0x114, 0x60000000);
    const std::uint32_t certVa = options.overrideCertificate
                                     ? options.certificateAddress
                                     : options.baseAddress + 0x200U;
    writeU32(data, 0x118, certVa);
    writeU32(data, 0x11C, options.sectionCount);
    writeU32(data, 0x120, options.baseAddress + 0x400U);
    writeU32(data, 0x124, 0);  // init flags
    const std::uint32_t entryRaw =
        options.entryPoint ^ (options.debug ? kXbeEntryKeyDebug : kXbeEntryKeyRetail);
    const std::uint32_t thunkRaw =
        options.kernelThunk ^ (options.debug ? kXbeKernelThunkKeyDebug : kXbeKernelThunkKeyRetail);
    writeU32(data, 0x128, entryRaw);
    writeU32(data, 0x158, thunkRaw);

    // Certificate at file offset 0x200 (VA = base + 0x200).
    writeU32(data, 0x200, 0x1D0);
    writeU32(data, 0x204, 0x60000000);
    writeU32(data, 0x208, options.titleId);
    for (std::size_t i = 0; i < 40; ++i) {
        const std::uint16_t unit = i < options.title.size() ? static_cast<std::uint16_t>(options.title[i]) : 0;
        writeU16(data, 0x20C + i * 2, unit);
    }

    // Section name strings.
    const char textName[] = ".text";
    const char dataName[] = ".data";
    std::memcpy(data.data() + 0x3E0, textName, sizeof(textName));
    std::memcpy(data.data() + 0x3F0, dataName, sizeof(dataName));

    auto writeSection = [&data](std::size_t index,
                                std::uint32_t flags,
                                std::uint32_t vaddr,
                                std::uint32_t vsize,
                                std::uint32_t rawAddr,
                                std::uint32_t rawSize,
                                std::uint32_t nameVa) {
        const std::size_t off = 0x400 + index * 0x38;
        writeU32(data, off + 0x00, flags);
        writeU32(data, off + 0x04, vaddr);
        writeU32(data, off + 0x08, vsize);
        writeU32(data, off + 0x0C, rawAddr);
        writeU32(data, off + 0x10, rawSize);
        writeU32(data, off + 0x14, nameVa);
    };
    writeSection(0, 0x00000007U, 0x00011000U, 0x2000U, 0x1000U, 0x2000U, options.baseAddress + 0x3E0U);
    writeSection(1, 0x00000003U, 0x00013000U, 0x1000U, 0x3000U, 0x1000U, options.baseAddress + 0x3F0U);
    return data;
}

class CodeBuilder {
public:
    std::vector<std::byte> bytes;
    [[nodiscard]] std::size_t pos() const { return bytes.size(); }
    void emit8(std::uint8_t value) { bytes.push_back(static_cast<std::byte>(value)); }
    void emit16(std::uint16_t value) {
        emit8(static_cast<std::uint8_t>(value & 0xFFU));
        emit8(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
    }
    void emit32(std::uint32_t value) {
        emit16(static_cast<std::uint16_t>(value & 0xFFFFU));
        emit16(static_cast<std::uint16_t>((value >> 16) & 0xFFFFU));
    }
    void emitBytes(std::initializer_list<int> list) {
        for (int value : list) {
            emit8(static_cast<std::uint8_t>(value));
        }
    }
    void patch8(std::size_t offset, std::int8_t value) {
        bytes[offset] = static_cast<std::byte>(static_cast<std::uint8_t>(value));
    }
    void patch32(std::size_t offset, std::uint32_t value) { writeU32(bytes, offset, value); }
};

constexpr std::uint32_t kHelloStringVa = 0x13000U;
constexpr std::uint32_t kFmtStringVa = 0x13040U;
constexpr std::uint32_t kFmt2StringVa = 0x13080U;
constexpr std::uint32_t kStr2Va = 0x130C0U;

std::vector<std::byte> buildRunnableXbe(
    const std::vector<std::byte>& code,
    const std::vector<std::uint32_t>& ordinals,
    const std::vector<std::pair<std::uint32_t, std::string>>& strings,
    const XbeOptions& options = {}) {
    std::vector<std::byte> data = buildXbe(options);
    const std::size_t codeOffset = 0x1200;  // VA 0x11200
    const std::size_t tableOffset = 0x2000;  // VA 0x12000
    const std::size_t codeCapacity = tableOffset - codeOffset;
    const std::size_t copySize = std::min(code.size(), codeCapacity);
    if (copySize > 0) {
        std::memcpy(data.data() + codeOffset, code.data(), copySize);
    }
    for (std::size_t i = 0; i < ordinals.size(); ++i) {
        writeU32(data, tableOffset + i * 4, 0x80000000U | ordinals[i]);
    }
    writeU32(data, tableOffset + ordinals.size() * 4, 0U);
    for (const auto& entry : strings) {
        const std::uint32_t va = entry.first;
        const std::string& text = entry.second;
        if (va < 0x13000U || va >= 0x14000U) {
            continue;
        }
        const std::size_t offset = 0x3000 + (va - 0x13000U);
        if (offset + text.size() + 1 > data.size()) {
            continue;
        }
        std::memcpy(data.data() + offset, text.data(), text.size());
        data[offset + text.size()] = std::byte{0};
    }
    return data;
}

std::vector<std::byte> buildHelloProgram() {
    CodeBuilder b;
    // DbgPrint("Hello from CAIRNX!\n");
    b.emit8(0x68);
    b.emit32(kHelloStringVa);
    b.emitBytes({0xFF, 0x15});
    b.emit32(0x12000);
    b.emitBytes({0x83, 0xC4, 0x04});  // add esp, 4 (cdecl cleanup)
    // ptr = MmAllocateContiguousMemory(256)
    b.emit8(0x68);
    b.emit32(256);
    b.emitBytes({0xFF, 0x15});
    b.emit32(0x12004);
    b.emitBytes({0x89, 0xC6});  // mov esi, eax
    // [esi] = 0xDEADBEEF; eax = [esi]; cmp eax, 0xDEADBEEF; jne fail
    b.emitBytes({0xC7, 0x06});
    b.emit32(0xDEADBEEFU);
    b.emitBytes({0x8B, 0x06});
    b.emit8(0x3D);
    b.emit32(0xDEADBEEFU);
    b.emit8(0x75);
    const std::size_t jne1 = b.pos();
    b.emit8(0);
    // byte [esi+4] = 0x5A; movzx ecx, byte [esi+4]; cmp ecx, 0x5A; jne fail
    b.emitBytes({0xC6, 0x46, 0x04, 0x5A});
    b.emitBytes({0x0F, 0xB6, 0x4E, 0x04});
    b.emitBytes({0x83, 0xF9, 0x5A});
    b.emit8(0x75);
    const std::size_t jne2 = b.pos();
    b.emit8(0);
    // sum 1..10
    b.emitBytes({0x31, 0xC0});  // xor eax, eax
    b.emit8(0xB9);
    b.emit32(10);  // mov ecx, 10
    const std::size_t loopStart = b.pos();
    b.emitBytes({0x01, 0xC8});  // add eax, ecx
    b.emit8(0x49);  // dec ecx
    b.emit8(0x75);
    const std::size_t jnzOffset = b.pos();
    b.emit8(0);
    const auto relLoop = static_cast<std::int8_t>(
        static_cast<std::ptrdiff_t>(loopStart) - static_cast<std::ptrdiff_t>(jnzOffset + 1));
    b.patch8(jnzOffset, relLoop);
    b.emitBytes({0x89, 0xC3});  // mov ebx, eax
    // DbgPrint("alloc ok, sum=%d (0x%X) 100%%\n", ebx, ebx)
    b.emit8(0x53);
    b.emit8(0x53);
    b.emit8(0x68);
    b.emit32(kFmtStringVa);
    b.emitBytes({0xFF, 0x15});
    b.emit32(0x12000);
    b.emitBytes({0x83, 0xC4, 0x0C});  // add esp, 12
    // DbgPrint(fmt2, "cairn", -5, 4000000000, 0x1A2B, 0xCDEF)
    b.emit8(0x68);
    b.emit32(0x0000CDEFU);
    b.emit8(0x68);
    b.emit32(0x00001A2BU);
    b.emit8(0x68);
    b.emit32(4000000000U);
    b.emit8(0x68);
    b.emit32(0xFFFFFFFBU);
    b.emit8(0x68);
    b.emit32(kStr2Va);
    b.emit8(0x68);
    b.emit32(kFmt2StringVa);
    b.emitBytes({0xFF, 0x15});
    b.emit32(0x12000);
    b.emitBytes({0x83, 0xC4, 0x18});  // add esp, 24
    // MmFreeContiguousMemory(esi) - stdcall, the HLE pops the argument.
    b.emit8(0x56);
    b.emitBytes({0xFF, 0x15});
    b.emit32(0x12008);
    // eax = ebx; HalReturnToFirmware(0)
    b.emitBytes({0x89, 0xD8});
    b.emitBytes({0x6A, 0x00});
    b.emitBytes({0xFF, 0x15});
    b.emit32(0x1200C);
    b.emit8(0xF4);
    // fail:
    const std::size_t failLabel = b.pos();
    b.patch8(jne1, static_cast<std::int8_t>(static_cast<std::ptrdiff_t>(failLabel) - static_cast<std::ptrdiff_t>(jne1 + 1)));
    b.patch8(jne2, static_cast<std::int8_t>(static_cast<std::ptrdiff_t>(failLabel) - static_cast<std::ptrdiff_t>(jne2 + 1)));
    b.emit8(0xB8);
    b.emit32(0x0BAD0F00U);
    b.emitBytes({0x6A, 0x00});
    b.emitBytes({0xFF, 0x15});
    b.emit32(0x1200C);
    b.emit8(0xF4);
    return b.bytes;
}

std::uint8_t guestRead8(const GuestMemory& memory, std::uint32_t address) {
    std::byte byte{};
    if (!memory.read(address, std::span<std::byte>(&byte, 1))) {
        return 0;
    }
    return std::to_integer<std::uint8_t>(byte);
}

std::uint16_t guestRead16(const GuestMemory& memory, std::uint32_t address) {
    std::array<std::byte, 2> bytes{};
    if (!memory.read(address, std::span<std::byte>(bytes.data(), bytes.size()))) {
        return 0;
    }
    return static_cast<std::uint16_t>(std::to_integer<std::uint8_t>(bytes[0])) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(std::to_integer<std::uint8_t>(bytes[1])) << 8);
}

bool putGuest32(GuestMemory& memory, std::uint32_t address, std::uint32_t value) {
    std::array<std::byte, 4> bytes{};
    bytes[0] = static_cast<std::byte>(value & 0xFFU);
    bytes[1] = static_cast<std::byte>((value >> 8) & 0xFFU);
    bytes[2] = static_cast<std::byte>((value >> 16) & 0xFFU);
    bytes[3] = static_cast<std::byte>((value >> 24) & 0xFFU);
    return memory.write(address, std::span<const std::byte>(bytes.data(), bytes.size()));
}

std::uint32_t guestRead32(const GuestMemory& memory, std::uint32_t address) {
    std::array<std::byte, 4> bytes{};
    if (!memory.read(address, std::span<std::byte>(bytes.data(), bytes.size()))) {
        return 0;
    }
    return static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[0])) |
           (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[1])) << 8) |
           (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[2])) << 16) |
           (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[3])) << 24);
}

std::string guestReadString(const GuestMemory& memory, std::uint32_t address, std::size_t length) {
    std::string out;
    for (std::size_t i = 0; i < length; ++i) {
        out.push_back(static_cast<char>(guestRead8(memory, address + static_cast<std::uint32_t>(i))));
    }
    return out;
}

std::vector<std::byte> bytesOfString(const std::string& text) {
    std::vector<std::byte> out;
    out.reserve(text.size());
    for (const char ch : text) {
        out.push_back(static_cast<std::byte>(static_cast<unsigned char>(ch)));
    }
    return out;
}

bool logEquals(const RunResult& result, const std::string& expected) {
    for (const std::string& line : result.logs) {
        if (line == expected) {
            return true;
        }
    }
    return false;
}

bool logContains(const RunResult& result, const std::string& needle) {
    for (const std::string& line : result.logs) {
        if (line.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

CpuState makeDirectState() {
    CpuState state;
    state.eip = 0x1000U;
    state.esp = kInitialEsp;
    state.eflags = 0x00000202U;
    return state;
}

bool loadDirectCode(GuestMemory& memory, const std::vector<std::byte>& code) {
    return memory.write(0x1000U, std::span<const std::byte>(code.data(), code.size()));
}

bool runDirect(GuestMemory& memory, CpuState& state, std::string& error) {
    X86Interpreter cpu(memory, state, CpuLimits{kStackBottom, kStackTop, true});
    for (int i = 0; i < 2000; ++i) {
        if (state.eip == kHostExitAddress) {
            return true;
        }
        std::string stepError;
        const ExitReason reason = cpu.step(stepError);
        if (reason == ExitReason::Halted) {
            return true;
        }
        if (reason != ExitReason::None) {
            error = stepError;
            return false;
        }
    }
    error = "direct run exceeded safety loop";
    return false;
}

struct XisoOptions {
    std::uint64_t partitionBase = 0;
    std::string defaultEntryName = "default.xbe";
    bool includeDocsDir = true;
    bool includeReadme = true;
    bool makeCycle = false;
    std::uint32_t rootSizeOverride = 0;
    std::uint32_t rootSectorOverride = 0;
    std::uint32_t defaultXbeSizeOverride = 0;
};

std::vector<std::byte> buildXisoPartition(const XisoOptions& options,
                                          const std::vector<std::byte>& xbeBytes) {
    constexpr std::uint32_t kPartitionSize = 0x30000;
    constexpr std::uint32_t kDescriptorOffset = 0x10000;
    constexpr std::uint32_t kRootSector = 0x28;  // 0x14000
    constexpr std::uint32_t kRootSize = 0x400;
    constexpr std::uint32_t kXbeSector = 0x50;   // 0x28000

    std::vector<std::byte> partition(kPartitionSize, std::byte{0});
    const char magic[] = "MICROSOFT*XBOX*MEDIA";
    std::memcpy(partition.data() + kDescriptorOffset, magic, 20);
    std::memcpy(partition.data() + kDescriptorOffset + 0x7EC, magic, 20);
    const std::uint32_t rootSector =
        options.rootSectorOverride != 0 ? options.rootSectorOverride : kRootSector;
    const std::uint32_t rootSize =
        options.rootSizeOverride != 0 ? options.rootSizeOverride : kRootSize;
    writeU32(partition, kDescriptorOffset + 0x14, rootSector);
    writeU32(partition, kDescriptorOffset + 0x18, rootSize);

    const std::uint32_t tableOffset = kRootSector * 2048;
    auto writeEntry = [&partition, tableOffset](std::uint32_t offset,
                                                std::uint16_t left,
                                                std::uint16_t right,
                                                std::uint32_t sector,
                                                std::uint32_t size,
                                                std::uint8_t attr,
                                                const std::string& name) {
        writeU16(partition, tableOffset + offset + 0, left);
        writeU16(partition, tableOffset + offset + 2, right);
        writeU32(partition, tableOffset + offset + 4, sector);
        writeU32(partition, tableOffset + offset + 8, size);
        partition[tableOffset + offset + 12] = static_cast<std::byte>(attr);
        partition[tableOffset + offset + 13] = static_cast<std::byte>(name.size());
        std::memcpy(partition.data() + tableOffset + offset + 14, name.data(), name.size());
    };
    const std::uint16_t leftLink = options.includeDocsDir ? 0x40 : 0;  // 0x100 / 4
    const std::uint16_t rightLink = options.includeReadme ? 0x80 : 0;  // 0x200 / 4
    const std::uint32_t xbeSize = options.defaultXbeSizeOverride != 0
                                      ? options.defaultXbeSizeOverride
                                      : static_cast<std::uint32_t>(xbeBytes.size());
    writeEntry(0x000, leftLink, rightLink, kXbeSector, xbeSize, 0x20, options.defaultEntryName);
    writeEntry(0x100, options.makeCycle ? 0x40 : 0, 0, 0x30, 0x400, 0x10, "docs");
    writeEntry(0x200, 0, 0, 0x2C, 0x80, 0x20, "readme.txt");

    if (!xbeBytes.empty()) {
        const std::size_t xbeOffset = static_cast<std::size_t>(kXbeSector) * 2048;
        const std::size_t copySize = std::min(xbeBytes.size(), partition.size() - xbeOffset);
        std::memcpy(partition.data() + xbeOffset, xbeBytes.data(), copySize);
    }
    return partition;
}

std::vector<std::byte> buildXisoImage(const XisoOptions& options,
                                      const std::vector<std::byte>& xbeBytes) {
    std::vector<std::byte> partition = buildXisoPartition(options, xbeBytes);
    if (options.partitionBase == 0) {
        return partition;
    }
    const std::size_t total =
        static_cast<std::size_t>(options.partitionBase) + partition.size();
    std::vector<std::byte> image(total, std::byte{0});
    std::memcpy(image.data() + static_cast<std::size_t>(options.partitionBase),
                partition.data(), partition.size());
    return image;
}

bool containsString(const std::vector<std::string>& values, const std::string& needle) {
    return std::find(values.begin(), values.end(), needle) != values.end();
}

bool hasSubstring(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

void testReaderBasics() {
    const std::vector<std::byte> bytes = {
        std::byte{0x01}, std::byte{0x02}, std::byte{0x03},
        std::byte{0x04}, std::byte{0x05}, std::byte{0x06}};
    const MemoryReader reader(spanOf(bytes));
    CHECK(reader.size() == 6);
    std::uint16_t u16 = 0;
    std::uint32_t u32 = 0;
    std::uint8_t u8 = 0;
    CHECK(reader.readU16LE(0, u16) && u16 == 0x0201);
    CHECK(reader.readU32LE(2, u32) && u32 == 0x06050403U);
    CHECK(reader.readU8(5, u8) && u8 == 0x06);
    CHECK(!reader.readU32LE(4, u32));
    CHECK(!reader.readU32LE(0xFFFFFFFFULL, u32));
    std::array<std::byte, 4> out{};
    CHECK(reader.readAt(4, std::span<std::byte>(out.data(), out.size())) == 2);
    CHECK(!reader.readExact(4, std::span<std::byte>(out.data(), out.size())));

    const SliceReader slice(reader, 2, 3);
    CHECK(slice.size() == 3);
    CHECK(slice.readU8(0, u8) && u8 == 0x03);
    CHECK(!slice.readU32LE(0, u32));
    const SliceReader clamped(reader, 4, 100);
    CHECK(clamped.size() == 2);
    const SliceReader pastEnd(reader, 100, 10);
    CHECK(pastEnd.size() == 0);
}

void testXbeRetail() {
    const std::vector<std::byte> data = buildXbe();
    const MemoryReader reader(spanOf(data));
    XbeInfo info;
    std::string error;
    CHECK(parseXbe(reader, info, error));
    CHECK(error.empty());
    CHECK(info.titleName == "Test Game");
    CHECK(info.hasTitleId);
    CHECK(info.titleId == 0x4E4D5832U);
    CHECK(formatTitleId(info.titleId) == "4E4D5832");
    CHECK(info.baseAddress == 0x00010000U);
    CHECK(info.numberOfSections == 2);
    CHECK(info.sections.size() == 2);
    CHECK(info.sections[0].name == ".text");
    CHECK(info.sections[0].flags == 7U);
    CHECK(info.sections[0].virtualAddress == 0x00011000U);
    CHECK(info.sections[0].virtualSize == 0x2000U);
    CHECK(info.sections[0].rawAddress == 0x1000U);
    CHECK(info.sections[0].rawSize == 0x2000U);
    CHECK(info.sections[1].name == ".data");
    CHECK(info.sections[1].flags == 3U);
    CHECK(!info.isDebugBuild);
    CHECK(info.entryPoint == 0x00011200U);
    CHECK(info.entryPointRetail == 0x00011200U);
    CHECK(info.entryPointRaw != info.entryPoint);
    CHECK(info.kernelThunkAddress == 0x00012000U);
    CHECK(info.kernelThunkRaw != info.kernelThunkAddress);
}

void testXbeDebug() {
    XbeOptions options;
    options.debug = true;
    const std::vector<std::byte> data = buildXbe(options);
    const MemoryReader reader(spanOf(data));
    XbeInfo info;
    std::string error;
    CHECK(parseXbe(reader, info, error));
    CHECK(info.isDebugBuild);
    CHECK(info.entryPoint == 0x00011200U);
    CHECK(info.entryPointDebug == 0x00011200U);
    CHECK(info.kernelThunkAddress == 0x00012000U);
    CHECK((info.kernelThunkRaw & 0x80000000U) != 0);
}

void testXbeUnicodeTitle() {
    XbeOptions options;
    options.title = u"Caf\u00E9 ";
    options.title.push_back(static_cast<char16_t>(0xD83C));
    options.title.push_back(static_cast<char16_t>(0xDFAE));
    const std::vector<std::byte> data = buildXbe(options);
    const MemoryReader reader(spanOf(data));
    XbeInfo info;
    std::string error;
    CHECK(parseXbe(reader, info, error));
    CHECK(info.titleName == "Caf\xC3\xA9 \xF0\x9F\x8E\xAE");
}

void testXbeErrors() {
    XbeInfo info;
    std::string error;

    const std::vector<std::byte> empty;
    const MemoryReader emptyReader(spanOf(empty));
    CHECK(!parseXbe(emptyReader, info, error));
    CHECK(hasSubstring(error, "too small"));

    {
        XbeOptions options;
        options.corruptMagic = true;
        const std::vector<std::byte> data = buildXbe(options);
        const MemoryReader reader(spanOf(data));
        CHECK(!parseXbe(reader, info, error));
        CHECK(hasSubstring(error, "magic"));
    }
    {
        std::vector<std::byte> data = buildXbe();
        data.resize(0x100);
        const MemoryReader reader(spanOf(data));
        CHECK(!parseXbe(reader, info, error));
        CHECK(hasSubstring(error, "too small"));
    }
    {
        std::vector<std::byte> data = buildXbe();
        writeU32(data, 0x11C, 100000U);
        const MemoryReader reader(spanOf(data));
        CHECK(!parseXbe(reader, info, error));
        CHECK(hasSubstring(error, "section count"));
    }
    {
        XbeOptions options;
        options.overrideCertificate = true;
        options.certificateAddress = 0x00200000U;
        const std::vector<std::byte> data = buildXbe(options);
        const MemoryReader reader(spanOf(data));
        CHECK(!parseXbe(reader, info, error));
        CHECK(hasSubstring(error, "certificate"));
    }
    {
        XbeOptions options;
        options.overrideCertificate = true;
        options.certificateAddress = 0x00000010U;
        const std::vector<std::byte> data = buildXbe(options);
        const MemoryReader reader(spanOf(data));
        CHECK(!parseXbe(reader, info, error));
        CHECK(hasSubstring(error, "below"));
    }
    {
        XbeOptions options;
        options.overrideCertificate = true;
        options.certificateAddress = 0x00010000U + 0x3FF0U;
        const std::vector<std::byte> data = buildXbe(options);
        const MemoryReader reader(spanOf(data));
        CHECK(!parseXbe(reader, info, error));
        CHECK(hasSubstring(error, "certificate"));
    }
}

void testXisoBasic() {
    const std::vector<std::byte> xbe = buildXbe();
    const XisoOptions options;
    const std::vector<std::byte> image = buildXisoImage(options, xbe);
    const MemoryReader reader(spanOf(image));
    XisoInfo info;
    std::string error;
    CHECK(parseXiso(reader, info, error));
    CHECK(error.empty());
    CHECK(info.partitionOffset == 0);
    CHECK(info.magicOffset == 0x10000ULL);
    CHECK(info.rootSector == 0x28U);
    CHECK(info.rootSize == 0x400U);
    CHECK(info.fileCount == 2U);
    CHECK(info.directoryCount == 1U);
    CHECK(containsString(info.fileNames, "default.xbe"));
    CHECK(containsString(info.fileNames, "readme.txt"));
    CHECK(info.hasDefaultXbe);
    CHECK(info.defaultXbeSector == 0x50U);
    CHECK(info.defaultXbeOffset == 0x28000ULL);
    CHECK(info.defaultXbeSize == xbe.size());
    CHECK(info.defaultXbeParsed);
    CHECK(info.defaultXbeError.empty());
    CHECK(info.defaultXbe.titleName == "Test Game");
    CHECK(info.defaultXbe.titleId == 0x4E4D5832U);
    CHECK(info.defaultXbe.sections.size() == 2);
    CHECK(info.defaultXbe.entryPoint == 0x00011200U);

    const InspectionResult result = inspectGameFile(reader, "game.iso");
    CHECK(result.ok);
    CHECK(result.format == GameFormat::Xiso);
    CHECK(result.hasXiso);
    CHECK(result.hasXbe);
    CHECK(result.error.empty());
    CHECK(result.xbe.titleName == "Test Game");
    CHECK(std::string(formatToString(result.format)) == "XISO");
}

void testXisoPartitionBases() {
    const std::vector<std::byte> xbe = buildXbe();
    {
        XisoOptions options;
        options.partitionBase = 0xFB20ULL;
        const std::vector<std::byte> image = buildXisoImage(options, xbe);
        const MemoryReader reader(spanOf(image));
        XisoInfo info;
        std::string error;
        CHECK(parseXiso(reader, info, error));
        CHECK(info.partitionOffset == 0xFB20ULL);
        CHECK(info.magicOffset == 0x1FB20ULL);
        CHECK(info.defaultXbeParsed);
        CHECK(info.defaultXbeOffset == 0xFB20ULL + 0x28000ULL);
    }
    {
        XisoOptions options;
        options.partitionBase = 0x20600ULL;
        const std::vector<std::byte> image = buildXisoImage(options, xbe);
        const MemoryReader reader(spanOf(image));
        XisoInfo info;
        std::string error;
        CHECK(parseXiso(reader, info, error));
        CHECK(info.partitionOffset == 0x20600ULL);
        CHECK(info.magicOffset == 0x30600ULL);
        CHECK(info.defaultXbeParsed);
    }
#if !defined(_WIN32)
    {
        // Sparse file test for the full-disc XGD1 partition base 0x18300000
        // (magic at 0x18310000) and for FdReader itself.
        const XisoOptions options;
        const std::vector<std::byte> partition = buildXisoPartition(options, xbe);
        const std::uint64_t base = 0x18300000ULL;
        char path[] = "/tmp/cairn_xiso_test_XXXXXX";
        const int fd = ::mkstemp(path);
        CHECK(fd >= 0);
        if (fd >= 0) {
            bool wrote = ::ftruncate(fd, static_cast<off_t>(base + partition.size())) == 0;
            ssize_t written = -1;
            if (wrote) {
                written = ::pwrite(fd, partition.data(), partition.size(), static_cast<off_t>(base));
            }
            ::close(fd);
            CHECK(wrote);
            CHECK(written == static_cast<ssize_t>(partition.size()));
            const int readFd = ::open(path, O_RDONLY);
            CHECK(readFd >= 0);
            if (readFd >= 0) {
                const FdReader fdReader(readFd, 0);
                ::close(readFd);
                CHECK(fdReader.isOpen());
                CHECK(fdReader.size() == base + partition.size());
                XisoInfo info;
                std::string error;
                CHECK(parseXiso(fdReader, info, error));
                CHECK(info.partitionOffset == base);
                CHECK(info.magicOffset == base + 0x10000ULL);
                CHECK(info.defaultXbeParsed);
                CHECK(info.defaultXbeOffset == base + 0x28000ULL);
                CHECK(info.defaultXbe.titleName == "Test Game");
            }
            ::unlink(path);
        }
    }
#endif
}

void testXisoCaseInsensitive() {
    const std::vector<std::byte> xbe = buildXbe();
    XisoOptions options;
    options.defaultEntryName = "DEFAULT.XBE";
    const std::vector<std::byte> image = buildXisoImage(options, xbe);
    const MemoryReader reader(spanOf(image));
    XisoInfo info;
    std::string error;
    CHECK(parseXiso(reader, info, error));
    CHECK(info.hasDefaultXbe);
    CHECK(info.defaultXbeParsed);
    CHECK(info.defaultXbe.titleName == "Test Game");
}

void testXisoMalformed() {
    XisoInfo info;
    std::string error;
    {
        const std::vector<std::byte> zeros(0x20000, std::byte{0});
        const MemoryReader reader(spanOf(zeros));
        CHECK(!parseXiso(reader, info, error));
        CHECK(hasSubstring(error, "signature"));
        const InspectionResult result = inspectGameFile(reader, "notxbox.iso");
        CHECK(!result.ok);
        CHECK(result.format == GameFormat::Iso);
        CHECK(std::string(formatToString(result.format)) == "ISO");
    }
    {
        const std::vector<std::byte> tiny(0x100, std::byte{0});
        const MemoryReader reader(spanOf(tiny));
        CHECK(!parseXiso(reader, info, error));
        CHECK(hasSubstring(error, "too small"));
    }
    {
        XisoOptions options;
        options.rootSizeOverride = 0x4000000U;  // 64 MiB
        const std::vector<std::byte> image = buildXisoImage(options, buildXbe());
        const MemoryReader reader(spanOf(image));
        CHECK(!parseXiso(reader, info, error));
        CHECK(hasSubstring(error, "root directory size"));
    }
    {
        XisoOptions options;
        options.rootSizeOverride = 0x20000U;  // table runs past the image end
        const std::vector<std::byte> image = buildXisoImage(options, buildXbe());
        const MemoryReader reader(spanOf(image));
        CHECK(!parseXiso(reader, info, error));
        CHECK(hasSubstring(error, "root directory table"));
    }
    {
        XisoOptions options;
        options.rootSectorOverride = 0x400U;
        const std::vector<std::byte> image = buildXisoImage(options, buildXbe());
        const MemoryReader reader(spanOf(image));
        CHECK(!parseXiso(reader, info, error));
        CHECK(hasSubstring(error, "root directory sector"));
    }
    {
        XisoOptions options;
        options.defaultXbeSizeOverride = 0x20000U;
        const std::vector<std::byte> image = buildXisoImage(options, buildXbe());
        const MemoryReader reader(spanOf(image));
        CHECK(parseXiso(reader, info, error));
        CHECK(info.hasDefaultXbe);
        CHECK(!info.defaultXbeParsed);
        CHECK(hasSubstring(info.defaultXbeError, "extends past"));
        const InspectionResult result = inspectGameFile(reader, "broken.iso");
        CHECK(result.ok);
        CHECK(result.format == GameFormat::Xiso);
        CHECK(!result.hasXbe);
        CHECK(hasSubstring(result.error, "extends past"));
    }
    {
        XbeOptions xbeOptions;
        xbeOptions.corruptMagic = true;
        XisoOptions options;
        const std::vector<std::byte> image = buildXisoImage(options, buildXbe(xbeOptions));
        const MemoryReader reader(spanOf(image));
        CHECK(parseXiso(reader, info, error));
        CHECK(info.hasDefaultXbe);
        CHECK(!info.defaultXbeParsed);
        CHECK(hasSubstring(info.defaultXbeError, "default.xbe"));
        CHECK(hasSubstring(info.defaultXbeError, "magic"));
    }
    {
        XisoOptions options;
        options.makeCycle = true;
        const std::vector<std::byte> image = buildXisoImage(options, buildXbe());
        const MemoryReader reader(spanOf(image));
        CHECK(parseXiso(reader, info, error));
        CHECK(info.fileCount == 2U);
        CHECK(info.directoryCount == 1U);
        CHECK(info.skippedEntries >= 1U);
        CHECK(info.defaultXbeParsed);
    }
    {
        XisoOptions options;
        options.includeDocsDir = false;
        options.includeReadme = false;
        const std::vector<std::byte> image = buildXisoImage(options, buildXbe());
        const MemoryReader reader(spanOf(image));
        CHECK(parseXiso(reader, info, error));
        CHECK(info.fileCount == 1U);
        CHECK(info.directoryCount == 0U);
        CHECK(info.fileNames.size() == 1U);
    }
}

void testInspectAndJson() {
    const std::vector<std::byte> xbe = buildXbe();
    {
        const MemoryReader reader(spanOf(xbe));
        const InspectionResult result = inspectGameFile(reader, "weird\"name\\game.xbe");
        CHECK(result.ok);
        CHECK(result.format == GameFormat::Xbe);
        CHECK(result.hasXbe);
        CHECK(result.xbe.titleName == "Test Game");
        const std::string json = toJson(result);
        CHECK(hasSubstring(json, "\"ok\":true"));
        CHECK(hasSubstring(json, "\"format\":\"XBE\""));
        CHECK(hasSubstring(json, "\"title\":\"Test Game\""));
        CHECK(hasSubstring(json, "\"titleId\":\"4E4D5832\""));
        CHECK(hasSubstring(json, "\"sections\":2"));
        CHECK(hasSubstring(json, "\"displayName\":\"weird\\\"name\\\\game.xbe\""));
        const std::string text = toText(result);
        CHECK(hasSubstring(text, "Title ID: 4E4D5832"));
        CHECK(hasSubstring(text, "Entry point: 0x00011200"));
    }
    {
        XbeOptions options;
        options.corruptMagic = true;
        const std::vector<std::byte> broken = buildXbe(options);
        const MemoryReader reader(spanOf(broken));
        const InspectionResult result = inspectGameFile(reader, "broken.xbe");
        CHECK(!result.ok);
        CHECK(result.format == GameFormat::Error);
        CHECK(std::string(formatToString(result.format)) == "ERR");
        CHECK(!result.error.empty());
        const std::string json = toJson(result);
        CHECK(hasSubstring(json, "\"ok\":false"));
        CHECK(hasSubstring(json, "\"format\":\"ERR\""));
    }
    {
        // Extension sniffing when no known extension is provided.
        const MemoryReader xbeReader(spanOf(xbe));
        const InspectionResult sniffedXbe = inspectGameFile(xbeReader, "unknown.bin");
        CHECK(sniffedXbe.ok);
        CHECK(sniffedXbe.format == GameFormat::Xbe);

        const std::vector<std::byte> xiso = buildXisoImage({}, xbe);
        const MemoryReader xisoReader(spanOf(xiso));
        const InspectionResult sniffedXiso = inspectGameFile(xisoReader, "unknown.bin");
        CHECK(sniffedXiso.ok);
        CHECK(sniffedXiso.format == GameFormat::Xiso);
        CHECK(sniffedXiso.hasXbe);

        const std::vector<std::byte> randomBytes(0x2000, std::byte{0x5A});
        const MemoryReader randomReader(spanOf(randomBytes));
        const InspectionResult unsupported = inspectGameFile(randomReader, "unknown.bin");
        CHECK(!unsupported.ok);
        CHECK(unsupported.format == GameFormat::Unknown);
        CHECK(std::string(formatToString(unsupported.format)) == "ERR");
    }
}

void testGuestMemory() {
    GuestMemory memory(4096);
    CHECK(memory.size() == 4096);
    const std::array<std::byte, 4> source = {
        std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
    CHECK(memory.write(100, std::span<const std::byte>(source.data(), source.size())));
    std::array<std::byte, 4> dest{};
    CHECK(memory.read(100, std::span<std::byte>(dest.data(), dest.size())));
    CHECK(dest[0] == std::byte{1});
    CHECK(!memory.read(4094, std::span<std::byte>(dest.data(), dest.size())));
}

void testLoaderAndHelloRun() {
    const std::vector<std::byte> code = buildHelloProgram();
    const std::vector<std::byte> xbeBytes = buildRunnableXbe(
        code, {8, 165, 171, 49},
        {{kHelloStringVa, "Hello from CAIRNX!\n"},
         {kFmtStringVa, "alloc ok, sum=%d (0x%X) 100%%\n"},
         {kFmt2StringVa, "vals: %s|%d|%u|%x|%X|%%\n"},
         {kStr2Va, "cairn"}});
    {
        const MemoryReader reader(spanOf(xbeBytes));
        GuestMemory memory;
        LoadedImage image;
        std::string error;
        CHECK(loadXbeImage(reader, "hello.xbe", memory, image, error));
        CHECK(error.empty());
        CHECK(image.format == "XBE");
        CHECK(!image.fromXiso);
        CHECK(image.info.titleName == "Test Game");
        CHECK(image.entryPoint == 0x11200U);
        CHECK(image.initialEsp == kInitialEsp);
        CHECK((image.initialEsp % 16U) == 0U);
        CHECK(image.stackTop - image.stackBottom == 1024U * 1024U);
        CHECK(image.heapBase >= 0x14000U);
        CHECK(image.heapLimit == kTrampolineBase);
        CHECK(image.kernelImports.size() == 4U);
        CHECK(image.kernelImports[0].ordinal == 8U);
        CHECK(image.kernelImports[1].ordinal == 165U);
        CHECK(image.kernelImports[2].ordinal == 171U);
        CHECK(image.kernelImports[3].ordinal == 49U);
        for (const KernelImport& entry : image.kernelImports) {
            CHECK(entry.trampolineAddress == kernelTrampolineAddress(entry.ordinal));
            CHECK(guestRead32(memory, entry.thunkAddress) == entry.trampolineAddress);
        }
        CHECK(guestRead32(memory, image.initialEsp) == kHostExitAddress);
        CHECK(guestReadString(memory, kHelloStringVa, 19) == "Hello from CAIRNX!\n");
        std::array<std::byte, 1> entryByte{};
        CHECK(memory.read(0x11200U, std::span<std::byte>(entryByte.data(), entryByte.size())));
        CHECK(entryByte[0] == std::byte{0x68});
        CHECK(guestRead32(memory, 0x12000U) == kernelTrampolineAddress(8));
    }
    {
        const MemoryReader reader(spanOf(xbeBytes));
        const RunResult result = runFromReader(reader, "hello.xbe", 100000);
        CHECK(result.ok);
        CHECK(result.loaded);
        CHECK(result.halted);
        CHECK(result.format == "XBE");
        CHECK(result.title == "Test Game");
        CHECK(result.titleId == "4E4D5832");
        CHECK(result.exitReason == "halted");
        CHECK(result.error.empty());
        CHECK(result.eax == 55U);
        CHECK(result.steps > 0);
        CHECK(result.kernelImports == 4U);
        CHECK(result.kernelCalls >= 5U);
        CHECK(logEquals(result, "Hello from CAIRNX!"));
        CHECK(logEquals(result, "alloc ok, sum=55 (0x37) 100%"));
        CHECK(logEquals(result, "vals: cairn|-5|4000000000|1a2b|CDEF|%"));
        CHECK(logContains(result, "[HLE] MmAllocateContiguousMemory(256) -> 0x"));
        CHECK(logContains(result, "[HLE] HalReturnToFirmware(routine=0)"));
        const std::string json = toJson(result);
        CHECK(hasSubstring(json, "\"halted\":true"));
        CHECK(hasSubstring(json, "\"exitReason\":\"halted\""));
        CHECK(hasSubstring(json, "\"eax\":55"));
        CHECK(hasSubstring(json, "\"logs\":["));
        const std::string text = toText(result);
        CHECK(hasSubstring(text, "Exit reason: halted"));
        CHECK(hasSubstring(text, "Hello from CAIRNX!"));
    }
    {
        const std::vector<std::byte> image = buildXisoImage(XisoOptions{}, xbeBytes);
        const MemoryReader reader(spanOf(image));
        const RunResult result = runFromReader(reader, "game.iso", 100000);
        CHECK(result.ok);
        CHECK(result.loaded);
        CHECK(result.halted);
        CHECK(result.format == "XISO");
        CHECK(result.exitReason == "halted");
        CHECK(result.eax == 55U);
        CHECK(result.kernelImports == 4U);
        CHECK(logEquals(result, "Hello from CAIRNX!"));
        CHECK(logEquals(result, "vals: cairn|-5|4000000000|1a2b|CDEF|%"));
    }
}

void testRunSafety() {
    {
        CodeBuilder b;
        b.emitBytes({0xD6, 0xF4});
        const std::vector<std::byte> bytes = buildRunnableXbe(b.bytes, {}, {});
        const MemoryReader reader(spanOf(bytes));
        const RunResult result = runFromReader(reader, "badop.xbe", 1000);
        CHECK(result.loaded);
        CHECK(!result.halted);
        CHECK(result.exitReason == "unimplemented_opcode");
        CHECK(hasSubstring(result.error, "unimplemented opcode 0xD6"));
        CHECK(result.eip == 0x11200U);
        CHECK(result.steps == 1U);
    }
    {
        CodeBuilder b;
        b.emitBytes({0xEB, 0xFE});
        const std::vector<std::byte> bytes = buildRunnableXbe(b.bytes, {}, {});
        const MemoryReader reader(spanOf(bytes));
        const RunResult result = runFromReader(reader, "loop.xbe", 500);
        CHECK(result.loaded);
        CHECK(!result.halted);
        CHECK(result.exitReason == "step_limit");
        CHECK(result.steps == 500U);
        CHECK(result.eip == 0x11200U);
        CHECK(hasSubstring(result.error, "step limit"));
    }
    {
        CodeBuilder b;
        b.emitBytes({0xFF, 0x15});
        b.emit32(0x12000);
        b.emit8(0xF4);
        const std::vector<std::byte> bytes = buildRunnableXbe(b.bytes, {300}, {});
        const MemoryReader reader(spanOf(bytes));
        const RunResult result = runFromReader(reader, "unimpl.xbe", 1000);
        CHECK(result.loaded);
        CHECK(!result.halted);
        CHECK(result.exitReason == "unimplemented_kernel_call");
        CHECK(result.kernelImports == 1U);
        CHECK(result.eip == kernelTrampolineAddress(300));
        CHECK(logEquals(result, "[HLE] unimplemented ordinal 300"));
        CHECK(hasSubstring(result.error, "300"));
    }
    {
        CodeBuilder b;
        b.emitBytes({0x8B, 0x05});
        b.emit32(0x7FFFFFF0U);
        b.emit8(0xF4);
        const std::vector<std::byte> bytes = buildRunnableXbe(b.bytes, {}, {});
        const MemoryReader reader(spanOf(bytes));
        const RunResult result = runFromReader(reader, "oob.xbe", 1000);
        CHECK(result.loaded);
        CHECK(result.exitReason == "memory_fault");
        CHECK(hasSubstring(result.error, "out of bounds"));
        CHECK(result.eip == 0x11200U);
    }
    {
        CodeBuilder b;
        b.emit8(0xB8);
        b.emit32(kStackBottom);
        b.emitBytes({0x89, 0xC4});
        b.emit8(0x50);
        b.emit8(0xF4);
        const std::vector<std::byte> bytes = buildRunnableXbe(b.bytes, {}, {});
        const MemoryReader reader(spanOf(bytes));
        const RunResult result = runFromReader(reader, "stack.xbe", 1000);
        CHECK(result.loaded);
        CHECK(result.exitReason == "stack_overflow");
        CHECK(hasSubstring(result.error, "stack overflow"));
        CHECK(result.eip == 0x11207U);
    }
    {
        CodeBuilder b;
        b.emitBytes({0x90, 0xC3});
        const std::vector<std::byte> bytes = buildRunnableXbe(b.bytes, {}, {});
        const MemoryReader reader(spanOf(bytes));
        const RunResult result = runFromReader(reader, "ret.xbe", 1000);
        CHECK(result.halted);
        CHECK(result.exitReason == "returned_from_entry");
        CHECK(result.eip == kHostExitAddress);
        CHECK(result.steps == 2U);
    }
    {
        CodeBuilder b;
        b.emit8(0xF4);
        const std::vector<std::byte> bytes = buildRunnableXbe(b.bytes, {}, {});
        const MemoryReader reader(spanOf(bytes));
        const RunResult result = runFromReader(reader, "hlt.xbe", 1000);
        CHECK(result.halted);
        CHECK(result.exitReason == "halted");
        CHECK(result.eip == 0x11201U);
        CHECK(result.steps == 1U);
    }
    {
        std::vector<std::byte> bytes = buildRunnableXbe(buildHelloProgram(), {8}, {});
        bytes.resize(0x100);
        const MemoryReader reader(spanOf(bytes));
        const RunResult result = runFromReader(reader, "tiny.xbe", 1000);
        CHECK(!result.ok);
        CHECK(!result.loaded);
        CHECK(result.exitReason == "load_error");
        CHECK(!result.error.empty());
    }
}

void testCpuInstructions() {
    // ALU operations, flags, and INC/DEC preserving CF.
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        CodeBuilder b;
        b.emit8(0xB8); b.emit32(10);
        b.emit8(0xBB); b.emit32(3);
        b.emitBytes({0x01, 0xD8});  // add eax, ebx -> 13
        b.emitBytes({0x29, 0xD8});  // sub eax, ebx -> 10
        b.emitBytes({0x83, 0xF8, 0x0A});  // cmp eax, 10 -> ZF=1, CF=0
        b.emit8(0x40);  // inc eax -> 11, CF preserved 0
        b.emit8(0x48);  // dec eax -> 10
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(state.eax == 10U);
        CHECK(state.ebx == 3U);
        CHECK(!state.flag(cpu_flags::CF));
        CHECK(!state.flag(cpu_flags::ZF));
        CHECK(!state.flag(cpu_flags::SF));
        CHECK(!state.flag(cpu_flags::OF));
        CHECK(state.flag(cpu_flags::PF));  // 10 = 0b1010, even parity
    }
    // Shifts, sign extension, CDQ, MOVZX/MOVSX, and LEA with SIB/scale/disp8.
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        CodeBuilder b;
        b.emit8(0xB8); b.emit32(0xFFFFFFF0U);  // mov eax, -16
        b.emitBytes({0xC1, 0xF8, 0x02});       // sar eax, 2 -> 0xFFFFFFFC
        b.emit8(0x99);                          // cdq -> edx = 0xFFFFFFFF
        b.emitBytes({0x89, 0xD6});              // mov esi, edx
        b.emit8(0xB9); b.emit32(3);            // mov ecx, 3
        b.emitBytes({0xD3, 0xE0});              // shl eax, cl -> 0xFFFFFFE0, CF=1
        b.emitBytes({0x0F, 0xB6, 0xD8});        // movzx ebx, al -> 0xE0
        b.emitBytes({0x0F, 0xBE, 0xC8});        // movsx ecx, al -> 0xFFFFFFE0
        b.emitBytes({0x8D, 0x54, 0x8B, 0x08});  // lea edx, [ebx + ecx*4 + 8]
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(state.eax == 0xFFFFFFE0U);
        CHECK(state.esi == 0xFFFFFFFFU);
        CHECK(state.ebx == 0x000000E0U);
        CHECK(state.ecx == 0xFFFFFFE0U);
        CHECK(state.edx == 0x00000068U);
        CHECK(state.flag(cpu_flags::CF));
        CHECK(state.flag(cpu_flags::SF));
    }
    // IMUL forms.
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        CodeBuilder b;
        b.emit8(0xB8); b.emit32(7);
        b.emit8(0xB9); b.emit32(0xFFFFFFFEU);  // -2
        b.emitBytes({0x0F, 0xAF, 0xC1});       // imul eax, ecx -> -14
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(state.eax == 0xFFFFFFF2U);
        CHECK(!state.flag(cpu_flags::CF));
        CHECK(!state.flag(cpu_flags::OF));
    }
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        CodeBuilder b;
        b.emit8(0xB8); b.emit32(0x40000000U);
        b.emitBytes({0x69, 0xC0}); b.emit32(4);  // imul eax, eax, 4 -> overflow
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(state.eax == 0U);
        CHECK(state.flag(cpu_flags::CF));
        CHECK(state.flag(cpu_flags::OF));
    }
    // PUSHAD / POPAD round-trip including the original ESP slot.
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        CodeBuilder b;
        b.emit8(0xB8); b.emit32(0x11111111U);
        b.emit8(0xB9); b.emit32(0x33333333U);
        b.emit8(0xBA); b.emit32(0x44444444U);
        b.emit8(0xBB); b.emit32(0x22222222U);
        b.emit8(0xBE); b.emit32(0x55555555U);
        b.emit8(0xBF); b.emit32(0x66666666U);
        b.emit8(0xBD); b.emit32(0x77777777U);
        b.emit8(0x60);  // pushad
        b.emitBytes({0x31, 0xC0});  // xor eax, eax
        b.emitBytes({0x31, 0xC9});  // xor ecx, ecx
        b.emitBytes({0x31, 0xD2});  // xor edx, edx
        b.emitBytes({0x31, 0xDB});  // xor ebx, ebx
        b.emitBytes({0x31, 0xF6});  // xor esi, esi
        b.emitBytes({0x31, 0xFF});  // xor edi, edi
        b.emit8(0x61);  // popad
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(state.eax == 0x11111111U);
        CHECK(state.ecx == 0x33333333U);
        CHECK(state.edx == 0x44444444U);
        CHECK(state.ebx == 0x22222222U);
        CHECK(state.esi == 0x55555555U);
        CHECK(state.edi == 0x66666666U);
        CHECK(state.ebp == 0x77777777U);
        CHECK(state.esp == kInitialEsp);
    }
    // CALL rel32 / RET.
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        CodeBuilder b;
        b.emit8(0xE8);
        const std::size_t relOffset = b.pos();
        b.emit32(0);
        b.emit8(0xF4);  // 0x1005 hlt
        while (b.pos() < 0x10) {
            b.emit8(0x90);
        }
        const std::size_t target = b.pos();  // 0x1010
        b.patch32(relOffset, static_cast<std::uint32_t>(target - 5U));
        b.emit8(0xB8); b.emit32(0x12345678U);
        b.emit8(0xC3);  // ret
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(state.eax == 0x12345678U);
        CHECK(state.esp == kInitialEsp);
        CHECK(state.eip == 0x1006U);
    }
    // Indirect CALL r/m32 and JMP r/m32.
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        CodeBuilder b;
        b.emit8(0xB8); b.emit32(0x1010U);
        b.emitBytes({0xFF, 0xD0});  // call eax
        b.emit8(0xF4);
        while (b.pos() < 0x10) {
            b.emit8(0x90);
        }
        b.emit8(0xBB); b.emit32(0x55U);
        b.emit8(0xC3);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(state.ebx == 0x55U);
        CHECK(state.esp == kInitialEsp);
    }
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        CodeBuilder b;
        b.emit8(0xB8); b.emit32(0x1010U);
        b.emitBytes({0xFF, 0xE0});  // jmp eax
        b.emit8(0xF4);
        while (b.pos() < 0x10) {
            b.emit8(0x90);
        }
        b.emit8(0xB9); b.emit32(0x77U);
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(state.ecx == 0x77U);
    }
    // LEAVE.
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        const std::array<std::byte, 4> sentinel = {
            std::byte{0xBE}, std::byte{0xBA}, std::byte{0xFE}, std::byte{0xCA}};
        CHECK(memory.write(kInitialEsp, std::span<const std::byte>(sentinel.data(), sentinel.size())));
        CodeBuilder b;
        b.emitBytes({0x89, 0xE5});              // mov ebp, esp
        b.emitBytes({0x83, 0xEC, 0x10});        // sub esp, 16
        b.emitBytes({0xC7, 0x45, 0xFC}); b.emit32(0xCAFEBABEU);  // mov [ebp-4], imm
        b.emit8(0xC9);                           // leave
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(state.ebp == 0xCAFEBABEU);
        CHECK(state.esp == kInitialEsp + 4U);
        CHECK(guestRead32(memory, kInitialEsp - 4U) == 0xCAFEBABEU);
    }
    // REP MOVSB with CLD.
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        const std::string source = "ABCD";
        const std::vector<std::byte> srcBytes = bytesOfString(source);
        CHECK(memory.write(0x2000U, std::span<const std::byte>(srcBytes.data(), srcBytes.size())));
        CodeBuilder b;
        b.emit8(0xFC);  // cld
        b.emit8(0xBE); b.emit32(0x2000U);
        b.emit8(0xBF); b.emit32(0x3000U);
        b.emit8(0xB9); b.emit32(4);
        b.emitBytes({0xF3, 0xA4});  // rep movsb
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(guestReadString(memory, 0x3000U, 4) == "ABCD");
        CHECK(state.esi == 0x2004U);
        CHECK(state.edi == 0x3004U);
        CHECK(state.ecx == 0U);
    }
    // REP STOSD.
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        CodeBuilder b;
        b.emit8(0xFC);
        b.emit8(0xBF); b.emit32(0x3100U);
        b.emit8(0xB8); b.emit32(0x11223344U);
        b.emit8(0xB9); b.emit32(3);
        b.emitBytes({0xF3, 0xAB});  // rep stosd
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(guestRead32(memory, 0x3100U) == 0x11223344U);
        CHECK(guestRead32(memory, 0x3104U) == 0x11223344U);
        CHECK(guestRead32(memory, 0x3108U) == 0x11223344U);
        CHECK(state.edi == 0x310CU);
        CHECK(state.ecx == 0U);
    }
    // STD + REP MOVSB backwards, then CLD.
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        const std::string source = "ABCD";
        const std::vector<std::byte> srcBytes = bytesOfString(source);
        CHECK(memory.write(0x2000U, std::span<const std::byte>(srcBytes.data(), srcBytes.size())));
        CodeBuilder b;
        b.emit8(0xFD);  // std
        b.emit8(0xBE); b.emit32(0x2003U);
        b.emit8(0xBF); b.emit32(0x3203U);
        b.emit8(0xB9); b.emit32(4);
        b.emitBytes({0xF3, 0xA4});  // rep movsb (down)
        b.emit8(0xFC);  // cld
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(guestReadString(memory, 0x3200U, 4) == "ABCD");
        CHECK(state.esi == 0x1FFFU);
        CHECK(state.edi == 0x31FFU);
        CHECK(!state.flag(cpu_flags::DF));
    }
}

void testCpuConditionalJumps() {
    GuestMemory memory;
    CpuState state = makeDirectState();
    CodeBuilder b;
    b.emitBytes({0x31, 0xD2});  // xor edx, edx (success marker)
    b.emitBytes({0x31, 0xF6});  // xor esi, esi (not-taken counter)
    auto emitJccSkipBad = [&b](std::uint8_t cc, std::uint32_t badValue) {
        b.emit8(static_cast<std::uint8_t>(0x70U + cc));
        b.emit8(0x05);  // skip next 5-byte mov edx, imm32
        b.emit8(0xBA);
        b.emit32(badValue);
    };
    b.emit8(0xB8); b.emit32(5);
    b.emitBytes({0x83, 0xF8, 0x05});  // cmp eax, 5 -> ZF=1
    emitJccSkipBad(0x4, 0xBAD00001U);  // JE
    b.emit8(0xBB); b.emit32(1);
    b.emitBytes({0x83, 0xFB, 0x02});  // cmp ebx, 2 -> ZF=0 CF=1
    emitJccSkipBad(0x5, 0xBAD00002U);  // JNE
    b.emit8(0xBB); b.emit32(0xFFFFFFFFU);
    b.emitBytes({0x83, 0xFB, 0x00});  // cmp ebx, 0 -> SF=1 OF=0
    emitJccSkipBad(0xC, 0xBAD00003U);  // JL
    emitJccSkipBad(0xE, 0xBAD00004U);  // JLE
    b.emit8(0xBB); b.emit32(2);
    b.emitBytes({0x83, 0xFB, 0x01});  // 2 > 1
    emitJccSkipBad(0xF, 0xBAD00005U);  // JG
    emitJccSkipBad(0xD, 0xBAD00006U);  // JGE
    b.emit8(0xBB); b.emit32(1);
    b.emitBytes({0x83, 0xFB, 0x02});  // 1 < 2 unsigned
    emitJccSkipBad(0x2, 0xBAD00007U);  // JB
    b.emit8(0xBB); b.emit32(2);
    b.emitBytes({0x83, 0xFB, 0x02});
    emitJccSkipBad(0x6, 0xBAD00008U);  // JBE
    b.emit8(0xBB); b.emit32(3);
    b.emitBytes({0x83, 0xFB, 0x02});
    emitJccSkipBad(0x7, 0xBAD00009U);  // JA
    emitJccSkipBad(0x3, 0xBAD0000AU);  // JAE
    b.emit8(0xBB); b.emit32(0xFFFFFFFFU);
    b.emitBytes({0x83, 0xFB, 0x00});
    emitJccSkipBad(0x8, 0xBAD0000BU);  // JS
    b.emit8(0xBB); b.emit32(1);
    b.emitBytes({0x83, 0xFB, 0x00});
    emitJccSkipBad(0x9, 0xBAD0000CU);  // JNS
    // JE rel32 taken
    b.emit8(0xB8); b.emit32(5);
    b.emitBytes({0x83, 0xF8, 0x05});
    b.emitBytes({0x0F, 0x84});
    b.emit32(5);  // skip next mov edx, imm32
    b.emit8(0xBA);
    b.emit32(0xBAD0000DU);
    // JNE not taken when ZF=1: inc esi executes -> esi=1
    b.emit8(0xB8); b.emit32(5);
    b.emitBytes({0x83, 0xF8, 0x05});
    b.emitBytes({0x75, 0x01, 0x46});  // jne +1 ; inc esi
    // JE not taken when ZF=0: inc esi executes -> esi=2
    b.emit8(0xBB); b.emit32(1);
    b.emitBytes({0x83, 0xFB, 0x02});
    b.emitBytes({0x74, 0x01, 0x46});  // je +1 ; inc esi
    b.emit8(0xF4);
    CHECK(loadDirectCode(memory, b.bytes));
    std::string error;
    CHECK(runDirect(memory, state, error));
    CHECK(error.empty());
    CHECK(state.edx == 0U);
    CHECK(state.esi == 2U);
}

void testKernelHleStubs() {
    GuestMemory memory;
    CpuState cpu;
    KernelHle hle(memory, cpu, 0x20000U, kTrampolineBase, 64);
    constexpr std::uint32_t kFrameBase = 0x03FFFFE0U;
    auto setArgs = [&cpu, &memory](std::initializer_list<std::uint32_t> args) {
        cpu.esp = kFrameBase;
        cpu.eip = 0x03E00000U + 8U * kTrampolineStride;
        putGuest32(memory, cpu.esp, 0x00001000U);  // return address
        std::size_t index = 0;
        for (std::uint32_t value : args) {
            putGuest32(memory, cpu.esp + 4U + static_cast<std::uint32_t>(index) * 4U, value);
            ++index;
        }
    };

    // ExAllocatePool / ExFreePool.
    setArgs({64});
    auto result = hle.dispatch(kOrdinalExAllocatePool);
    CHECK(result.exit == ExitReason::None);
    const std::uint32_t poolAddr = cpu.eax;
    CHECK(poolAddr >= 0x20000U);
    CHECK(poolAddr < kTrampolineBase);
    CHECK(cpu.eip == 0x00001000U);
    CHECK(cpu.esp == kFrameBase + 8U);
    CHECK(hle.activeAllocations() == 1U);
    CHECK(guestRead32(memory, poolAddr) == 0U);
    setArgs({poolAddr});
    result = hle.dispatch(kOrdinalExFreePool);
    CHECK(result.exit == ExitReason::None);
    CHECK(hle.activeAllocations() == 0U);

    // ExAllocatePoolWithTag + MmAllocateContiguousMemoryEx + frees.
    setArgs({32, 0x31474154U});
    result = hle.dispatch(kOrdinalExAllocatePoolWithTag);
    CHECK(result.exit == ExitReason::None);
    const std::uint32_t taggedAddr = cpu.eax;
    CHECK(taggedAddr >= 0x20000U);
    setArgs({4096, 0x20000U, 0x30000U, 0x1000U, 0U});
    result = hle.dispatch(kOrdinalMmAllocateContiguousMemoryEx);
    CHECK(result.exit == ExitReason::None);
    const std::uint32_t contigAddr = cpu.eax;
    // Phase 14: MmAllocateContiguousMemoryEx returns the Xbox kernel virtual
    // alias (0x80000000 | physical) that pbkit compares against DMA_GET.
    CHECK(contigAddr >= 0x80020000U);
    const std::uint32_t contigPhys = contigAddr - 0x80000000U;
    CHECK(contigPhys >= 0x20000U);
    CHECK(contigPhys + 4096U <= 0x30000U);
    CHECK((contigAddr % 0x1000U) == 0U);
    CHECK(cpu.esp == kFrameBase + 24U);
    setArgs({contigAddr});
    result = hle.dispatch(kOrdinalMmFreeContiguousMemory);
    CHECK(result.exit == ExitReason::None);
    setArgs({taggedAddr});
    result = hle.dispatch(kOrdinalExFreePool);
    CHECK(result.exit == ExitReason::None);
    CHECK(hle.activeAllocations() == 0U);

    // NtAllocateVirtualMemory / NtFreeVirtualMemory.
    CHECK(putGuest32(memory, 0x1100U, 0U));
    CHECK(putGuest32(memory, 0x1104U, 0x1234U));
    setArgs({0x1100U, 0U, 0x1104U, 0x1000U, 4U});
    result = hle.dispatch(kOrdinalNtAllocateVirtualMemory);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    const std::uint32_t virtualBase = guestRead32(memory, 0x1100U);
    CHECK(virtualBase >= 0x20000U);
    CHECK((virtualBase % 0x1000U) == 0U);
    CHECK(guestRead32(memory, 0x1104U) == 0x2000U);
    setArgs({0x1100U, 0x1104U, 0x8000U});
    result = hle.dispatch(kOrdinalNtFreeVirtualMemory);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    CHECK(guestRead32(memory, 0x1100U) == 0U);
    CHECK(hle.activeAllocations() == 0U);

    // RtlInitAnsiString.
    const std::vector<std::byte> hiBytes = bytesOfString("Hi");
    CHECK(memory.write(0x1300U, std::span<const std::byte>(hiBytes.data(), hiBytes.size())));
    CHECK(putGuest32(memory, 0x1302U, 0U));
    setArgs({0x1310U, 0x1300U});
    result = hle.dispatch(kOrdinalRtlInitAnsiString);
    CHECK(result.exit == ExitReason::None);
    CHECK(guestRead16(memory, 0x1310U) == 2U);
    CHECK(guestRead16(memory, 0x1312U) == 3U);
    CHECK(guestRead32(memory, 0x1314U) == 0x1300U);
    CHECK(cpu.esp == kFrameBase + 12U);

    // Event stubs.
    setArgs({0x1400U, 0U, 1U});
    result = hle.dispatch(kOrdinalKeInitializeEvent);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.esp == kFrameBase + 16U);
    setArgs({0x1400U, 0U, 0U});
    result = hle.dispatch(kOrdinalKeSetEvent);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 1U);  // previously signaled
    setArgs({0x1400U, 0U, 0U, 0U, 0U});
    result = hle.dispatch(kOrdinalKeWaitForSingleObject);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    CHECK(cpu.esp == kFrameBase + 24U);

    // KeQuerySystemTime monotonic.
    setArgs({0x1500U});
    result = hle.dispatch(kOrdinalKeQuerySystemTime);
    CHECK(result.exit == ExitReason::None);
    const std::uint64_t time1 = static_cast<std::uint64_t>(guestRead32(memory, 0x1500U)) |
                               (static_cast<std::uint64_t>(guestRead32(memory, 0x1504U)) << 32);
    setArgs({0x1500U});
    result = hle.dispatch(kOrdinalKeQuerySystemTime);
    CHECK(result.exit == ExitReason::None);
    const std::uint64_t time2 = static_cast<std::uint64_t>(guestRead32(memory, 0x1500U)) |
                               (static_cast<std::uint64_t>(guestRead32(memory, 0x1504U)) << 32);
    CHECK(time1 > 0U);
    CHECK(time2 > time1);

    // KeTickCount monotonic stub.
    setArgs({});
    result = hle.dispatch(kOrdinalKeTickCount);
    CHECK(result.exit == ExitReason::None);
    const std::uint32_t tick1 = cpu.eax;
    setArgs({});
    result = hle.dispatch(kOrdinalKeTickCount);
    CHECK(result.exit == ExitReason::None);
    const std::uint32_t tick2 = cpu.eax;
    CHECK(tick1 > 0U);
    CHECK(tick2 > tick1);

    // Unimplemented ordinal reports safely and logs the exact line.
    setArgs({});
    result = hle.dispatch(300U);
    CHECK(result.exit == ExitReason::UnimplementedKernelCall);
    CHECK(hasSubstring(result.error, "300"));
    bool found = false;
    for (const std::string& line : hle.logs()) {
        if (line == "[HLE] unimplemented ordinal 300") {
            found = true;
        }
    }
    CHECK(found);

    // Log line cap drops excess lines without growing unbounded.
    GuestMemory smallMemory;
    CpuState smallCpu;
    KernelHle capped(smallMemory, smallCpu, 0x20000U, kTrampolineBase, 1);
    for (int i = 0; i < 3; ++i) {
        smallCpu.esp = kFrameBase;
        smallCpu.eip = 0x03E00000U + 8U * kTrampolineStride;
        putGuest32(smallMemory, smallCpu.esp, 0x1000U);
        putGuest32(smallMemory, smallCpu.esp + 4U, 0U);
        putGuest32(smallMemory, smallCpu.esp + 8U, 0U);
        putGuest32(smallMemory, smallCpu.esp + 12U, 0U);
        putGuest32(smallMemory, smallCpu.esp + 16U, 0U);
        putGuest32(smallMemory, smallCpu.esp + 20U, 0U);
        const KernelHle::DispatchResult r = capped.dispatch(kOrdinalKeWaitForSingleObject);
        CHECK(r.exit == ExitReason::None);
    }
    CHECK(capped.logs().size() == 1U);
    CHECK(capped.droppedLogs() == 2U);
}

void testInputState() {
    // Defaults are neutral.
    XboxGamepadState neutral;
    CHECK(neutral.empty());
    CHECK(neutral.buttons == 0U);
    CHECK(neutral.lt == 0 && neutral.rt == 0);
    CHECK(neutral.lx == 0 && neutral.ly == 0 && neutral.rx == 0 && neutral.ry == 0);
    CHECK(!neutral.hasButton(kPadA));
    CHECK(gamepadSummary(neutral) == "none");

    InputState input;
    CHECK(input.getState() == neutral);
    CHECK(input.summary() == "none");

    // Round-trip a mixed state with buttons, triggers, and sticks.
    XboxGamepadState pressed;
    pressed.buttons = kPadA | kPadY | kPadUp | kPadStart | kPadBlack | kPadLeftStick;
    pressed.lt = 120;
    pressed.rt = 250;
    pressed.lx = 12000;
    pressed.ly = -8000;
    pressed.rx = -32768;
    pressed.ry = 32767;
    input.setState(pressed);
    const XboxGamepadState stored = input.getState();
    CHECK(stored == pressed);
    CHECK(stored.hasButton(kPadA));
    CHECK(stored.hasButton(kPadY));
    CHECK(!stored.hasButton(kPadB));
    CHECK(stored.lt == 120);
    CHECK(stored.ry == 32767);
    CHECK(gamepadSummary(stored) == input.summary());
    const std::string summary = input.summary();
    CHECK(summary.find("UP") != std::string::npos);
    CHECK(summary.find("A") != std::string::npos);
    CHECK(summary.find("Y") != std::string::npos);
    CHECK(summary.find("START") != std::string::npos);
    CHECK(summary.find("BLACK") != std::string::npos);
    CHECK(summary.find("LSTICK") != std::string::npos);
    CHECK(summary.find("LT=120") != std::string::npos);
    CHECK(summary.find("RT=250") != std::string::npos);
    CHECK(summary.find("L=(12000,-8000)") != std::string::npos);
    CHECK(summary.find("R=(-32768,32767)") != std::string::npos);

    // Out-of-range values are clamped and unknown button bits are stripped.
    XboxGamepadState wild;
    wild.buttons = 0xFFFFFFFFu;
    wild.lt = 300;
    wild.rt = -25;
    wild.lx = 40000;
    wild.ly = -40000;
    wild.rx = 999999;
    wild.ry = -999999;
    input.setState(wild);
    const XboxGamepadState clamped = input.getState();
    CHECK(clamped.buttons == kXboxButtonAll);
    CHECK(clamped.lt == 255);
    CHECK(clamped.rt == 0);
    CHECK(clamped.lx == 32767);
    CHECK(clamped.ly == -32768);
    CHECK(clamped.rx == 32767);
    CHECK(clamped.ry == -32768);
    CHECK((clamped.buttons & ~kXboxButtonAll) == 0U);

    XboxGamepadState lower;
    lower.buttons = 0xFFFFFFFFu;
    lower.lt = -1;
    lower.rt = 999;
    lower.lx = -40000;
    input.setState(lower);
    const XboxGamepadState clampedLow = input.getState();
    CHECK(clampedLow.lt == 0);
    CHECK(clampedLow.rt == 255);
    CHECK(clampedLow.lx == -32768);

    // Reset clears everything back to neutral.
    input.reset();
    CHECK(input.getState() == neutral);
    CHECK(input.summary() == "none");

    // Summary lists only active fields and normalizes its input first.
    XboxGamepadState small;
    small.buttons = kPadB;
    small.rt = 999;
    CHECK(gamepadSummary(small) == "B RT=255");
    XboxGamepadState diag;
    diag.buttons = kPadLeft | kPadDown;
    CHECK(gamepadSummary(diag) == "DOWN LEFT");
    XboxGamepadState stickOnly;
    stickOnly.ly = 500;
    CHECK(gamepadSummary(stickOnly) == "L=(0,500)");
    CHECK(gamepadSummary(stickOnly) != "none");

    // Operator helpers.
    XboxGamepadState a;
    XboxGamepadState b;
    CHECK(a == b);
    CHECK(!(a != b));
    b.buttons = kPadX;
    CHECK(a != b);
    CHECK(!(a == b));

    // normalize() is idempotent.
    XboxGamepadState normalized = clamped;
    normalized.normalize();
    CHECK(normalized == clamped);

    // Concurrent set/get must always produce a complete normalized snapshot.
    InputState shared;
    std::thread writer([&shared]() {
        XboxGamepadState state;
        state.buttons = kPadA | kPadB;
        state.lt = 200;
        state.lx = -1000;
        for (int i = 0; i < 2000; ++i) {
            shared.setState(state);
        }
    });
    bool snapshotsValid = true;
    for (int i = 0; i < 2000; ++i) {
        const XboxGamepadState snapshot = shared.getState();
        if ((snapshot.buttons != 0U && snapshot.buttons != (kPadA | kPadB)) ||
            (snapshot.lt != 0 && snapshot.lt != 200) || snapshot.lx > 0 ||
            snapshot.lx < -1000) {
            snapshotsValid = false;
        }
    }
    writer.join();
    CHECK(snapshotsValid);
    const XboxGamepadState finalState = shared.getState();
    CHECK(finalState.buttons == (kPadA | kPadB));
    CHECK(finalState.lt == 200);
    CHECK(finalState.lx == -1000);
}

void testFramebuffer() {
    Framebuffer fb;
    CHECK(fb.width() == 640);
    CHECK(fb.height() == 480);
    CHECK(fb.stridePixels() == 640U);
    CHECK(fb.pitchBytes() == 640U * 4U);
    CHECK(fb.pixelCount() == 640U * 480U);
    CHECK(fb.data() != nullptr);

    // Clear fills every pixel and getPixel is bounds checked.
    fb.clear(0xFF112233u);
    CHECK(fb.getPixel(0, 0) == 0xFF112233u);
    CHECK(fb.getPixel(639, 479) == 0xFF112233u);
    CHECK(fb.getPixel(320, 240) == 0xFF112233u);
    CHECK(fb.getPixel(-1, 0) == 0u);
    CHECK(fb.getPixel(0, -1) == 0u);
    CHECK(fb.getPixel(640, 0) == 0u);
    CHECK(fb.getPixel(0, 480) == 0u);
    fb.setPixel(-5, 10, 0xFFFFFFFFu);
    fb.setPixel(640, 10, 0xFFFFFFFFu);
    fb.setPixel(10, -1, 0xFFFFFFFFu);
    fb.setPixel(10, 480, 0xFFFFFFFFu);
    CHECK(fb.getPixel(0, 0) == 0xFF112233u);
    fb.setPixel(5, 6, 0xFF445566u);
    CHECK(fb.getPixel(5, 6) == 0xFF445566u);

    // fillRect inside, clipped, out of bounds, and non-positive size.
    fb.clear(0xFF000000u);
    fb.fillRect(10, 20, 4, 3, 0xFFFF0000u);
    CHECK(fb.getPixel(10, 20) == 0xFFFF0000u);
    CHECK(fb.getPixel(13, 22) == 0xFFFF0000u);
    CHECK(fb.getPixel(14, 22) == 0xFF000000u);
    CHECK(fb.getPixel(13, 23) == 0xFF000000u);
    CHECK(fb.getPixel(9, 20) == 0xFF000000u);
    fb.fillRect(-5, -5, 8, 8, 0xFF00FF00u);
    CHECK(fb.getPixel(0, 0) == 0xFF00FF00u);
    CHECK(fb.getPixel(2, 2) == 0xFF00FF00u);
    CHECK(fb.getPixel(3, 3) == 0xFF000000u);
    fb.fillRect(638, 478, 100, 100, 0xFF0000FFu);
    CHECK(fb.getPixel(639, 479) == 0xFF0000FFu);
    CHECK(fb.getPixel(637, 479) == 0xFF000000u);
    fb.fillRect(100, 100, 0, 10, 0xFFFFFFFFu);
    fb.fillRect(100, 100, 10, -3, 0xFFFFFFFFu);
    fb.fillRect(1000, 1000, 10, 10, 0xFFFFFFFFu);
    CHECK(fb.getPixel(100, 100) == 0xFF000000u);

    // drawRect only paints the border.
    fb.clear(0xFF000000u);
    fb.drawRect(20, 30, 5, 4, 0xFFABCDEFu);
    CHECK(fb.getPixel(20, 30) == 0xFFABCDEFu);
    CHECK(fb.getPixel(24, 30) == 0xFFABCDEFu);
    CHECK(fb.getPixel(20, 33) == 0xFFABCDEFu);
    CHECK(fb.getPixel(24, 33) == 0xFFABCDEFu);
    CHECK(fb.getPixel(22, 31) == 0xFF000000u);
    fb.drawRect(20, 30, 0, 4, 0xFFFFFFFFu);
    fb.drawRect(20, 30, 5, -1, 0xFFFFFFFFu);
    CHECK(fb.getPixel(22, 31) == 0xFF000000u);

    // drawLine: horizontal, vertical, diagonal, clipping, and fully outside.
    fb.clear(0xFF000000u);
    fb.drawLine(0, 5, 9, 5, 0xFF111111u);
    for (int x = 0; x <= 9; ++x) {
        CHECK(fb.getPixel(x, 5) == 0xFF111111u);
    }
    CHECK(fb.getPixel(10, 5) == 0xFF000000u);
    fb.clear(0xFF000000u);
    fb.drawLine(7, 10, 7, 14, 0xFF222222u);
    for (int y = 10; y <= 14; ++y) {
        CHECK(fb.getPixel(7, y) == 0xFF222222u);
    }
    fb.clear(0xFF000000u);
    fb.drawLine(0, 0, 4, 4, 0xFF333333u);
    for (int i = 0; i <= 4; ++i) {
        CHECK(fb.getPixel(i, i) == 0xFF333333u);
    }
    fb.clear(0xFF000000u);
    fb.drawLine(-1000, -1000, -500, -500, 0xFF444444u);
    CHECK(fb.getPixel(0, 0) == 0xFF000000u);
    fb.drawLine(-5, 0, 4, 0, 0xFF555555u);
    CHECK(fb.getPixel(0, 0) == 0xFF555555u);
    CHECK(fb.getPixel(4, 0) == 0xFF555555u);
    CHECK(fb.getPixel(5, 0) == 0xFF000000u);
    fb.clear(0xFF000000u);
    fb.drawLine(1000000, 1000000, 2000000, 1000000, 0xFF666666u);
    CHECK(fb.getPixel(0, 0) == 0xFF000000u);

    // drawCircle: filled, outline, clipping, and degenerate radius.
    fb.clear(0xFF000000u);
    fb.drawCircle(50, 50, 10, 0xFF777777u, true);
    CHECK(fb.getPixel(50, 50) == 0xFF777777u);
    CHECK(fb.getPixel(60, 50) == 0xFF777777u);
    CHECK(fb.getPixel(61, 50) == 0xFF000000u);
    CHECK(fb.getPixel(50, 60) == 0xFF777777u);
    CHECK(fb.getPixel(50, 61) == 0xFF000000u);
    fb.clear(0xFF000000u);
    fb.drawCircle(50, 50, 10, 0xFF888888u, false);
    CHECK(fb.getPixel(50, 50) == 0xFF000000u);
    CHECK(fb.getPixel(60, 50) == 0xFF888888u);
    CHECK(fb.getPixel(57, 43) == 0xFF888888u);
    CHECK(fb.getPixel(50, 39) == 0xFF000000u);
    fb.clear(0xFF000000u);
    fb.drawCircle(0, 0, 20, 0xFF999999u, true);
    CHECK(fb.getPixel(0, 0) == 0xFF999999u);
    CHECK(fb.getPixel(20, 0) == 0xFF999999u);
    fb.drawCircle(2, 2, 0, 0xFFAAAAAAu, true);
    CHECK(fb.getPixel(2, 2) == 0xFFAAAAAAu);
    fb.drawCircle(3, 3, -1, 0xFFBBBBBBu, true);
    CHECK(fb.getPixel(2, 2) == 0xFFAAAAAAu);
    CHECK(fb.getPixel(3, 3) == 0xFF999999u);
    fb.drawCircle(320, 240, 2000, 0xFFCCCCCCu, true);
    CHECK(fb.getPixel(320, 240) == 0xFFCCCCCCu);
    CHECK(fb.getPixel(0, 0) == 0xFFCCCCCCu);

    // drawText stays inside the buffer.
    fb.clear(0xFF000000u);
    fb.drawText(10, 10, "A", 0xFFFFFFFFu, 2);
    CHECK(fb.getPixel(0, 0) == 0xFF000000u);
    int lit = 0;
    for (int y = 10; y < 10 + 14; ++y) {
        for (int x = 10; x < 10 + 10; ++x) {
            if (fb.getPixel(x, y) == 0xFFFFFFFFu) {
                ++lit;
            }
        }
    }
    CHECK(lit > 20);
    fb.clear(0xFF000000u);
    fb.drawText(-100, -100, "CAIRNX", 0xFFFFFFFFu, 1);
    CHECK(fb.getPixel(0, 0) == 0xFF000000u);
    fb.drawText(630, 470, "LONG STRING CLIPPED", 0xFFFFFFFFu, 3);
    CHECK(fb.getPixel(639, 479) == 0xFF000000u || fb.getPixel(639, 479) == 0xFFFFFFFFu);
    fb.drawText(10, 10, "line1\nline2", 0xFF123456u, 1);
    CHECK(fb.getPixel(10, 10) != 0xFF000000u || fb.getPixel(11, 10) != 0xFF000000u);

    // copyScaledTo: nearest-neighbour scaling with no allocation.
    {
        Framebuffer smallFb(2, 2);
        smallFb.setPixel(0, 0, 0xFFFF0000u);
        smallFb.setPixel(1, 0, 0xFF00FF00u);
        smallFb.setPixel(0, 1, 0xFF0000FFu);
        smallFb.setPixel(1, 1, 0xFFFFFFFFu);
        std::array<std::uint32_t, 64> dst{};
        smallFb.copyScaledTo(dst.data(), 8, 8);
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 8; ++x) {
                const std::uint32_t expected = (x < 4) ? ((y < 4) ? 0xFFFF0000u : 0xFF0000FFu)
                                                       : ((y < 4) ? 0xFF00FF00u : 0xFFFFFFFFu);
                CHECK(dst[static_cast<std::size_t>(y) * 8 + x] == expected);
            }
        }
        smallFb.copyScaledTo(nullptr, 4, 4);
        smallFb.copyScaledTo(dst.data(), 0, 4);
        smallFb.copyScaledTo(dst.data(), 4, -1);
        CHECK(dst[0] == 0xFFFF0000u);
    }
    {
        Framebuffer src(4, 4);
        src.clear(0xFF010101u);
        src.setPixel(0, 0, 0xFFAAAAAAu);
        src.setPixel(3, 0, 0xFFBBBBBBu);
        src.setPixel(0, 3, 0xFFCCCCCCu);
        src.setPixel(3, 3, 0xFFDDDDDDu);
        std::array<std::uint32_t, 16> dst{};
        src.copyScaledTo(dst.data(), 2, 2);
        CHECK(dst[0] == 0xFFAAAAAAu);
        CHECK(dst[1] == 0xFF010101u);
        CHECK(dst[2] == 0xFF010101u);
        CHECK(dst[3] == 0xFF010101u);
        src.copyScaledTo(dst.data(), 4, 4);
        CHECK(dst[0] == 0xFFAAAAAAu);
        CHECK(dst[3] == 0xFFBBBBBBu);
        CHECK(dst[12] == 0xFFCCCCCCu);
        CHECK(dst[15] == 0xFFDDDDDDu);
    }
}

void testStatusFrame() {
    Framebuffer fb;
    StatusFrameInfo info;
    info.running = true;
    info.steps = 12345;
    info.eip = 0x00011200u;
    info.eax = 0x00000037u;
    info.kernelCalls = 7;
    info.title = "Test Game";
    info.frameIndex = 42;
    XboxGamepadState idle;

    renderStatusFrame(fb, info, idle);
    CHECK(fb.getPixel(639, 479) == 0xFF0B0F1Au);
    CHECK(fb.getPixel(0, 0) == 0xFF111A2Cu);
    CHECK(fb.getPixel(320, 43) == 0xFF7060FFu);
    int nonBackground = 0;
    bool allOpaque = true;
    for (std::size_t i = 0; i < fb.pixelCount(); ++i) {
        const std::uint32_t pixel = fb.data()[i];
        if (pixel != 0xFF0B0F1Au) {
            ++nonBackground;
        }
        if ((pixel >> 24) != 0xFFu) {
            allOpaque = false;
        }
    }
    CHECK(nonBackground > 20000);
    CHECK(allOpaque);

    // Deterministic for identical inputs.
    std::vector<std::uint32_t> first(fb.data(), fb.data() + fb.pixelCount());
    renderStatusFrame(fb, info, idle);
    CHECK(std::equal(first.begin(), first.end(), fb.data()));

    // A different frame index changes the header frame counter.
    StatusFrameInfo otherFrame = info;
    otherFrame.frameIndex = 43;
    renderStatusFrame(fb, otherFrame, idle);
    CHECK(!std::equal(first.begin(), first.end(), fb.data()));

    // State label area changes between running and stopped.
    StatusFrameInfo stopped = info;
    stopped.running = false;
    stopped.exitReason = "halted";
    renderStatusFrame(fb, stopped, idle);
    int stateRegionDiff = 0;
    for (int y = 68; y < 86; ++y) {
        for (int x = 128; x < 340; ++x) {
            const std::size_t index = static_cast<std::size_t>(y) * 640 + x;
            if (fb.data()[index] != first[index]) {
                ++stateRegionDiff;
            }
        }
    }
    CHECK(stateRegionDiff > 30);

    // Pressed face button A is drawn in full green; idle is dimmed.
    renderStatusFrame(fb, info, idle);
    const std::uint32_t idleA = fb.getPixel(512, 392);
    CHECK(idleA != 0xFF3DDC97u);
    XboxGamepadState pressed;
    pressed.buttons = kPadA;
    renderStatusFrame(fb, info, pressed);
    CHECK(fb.getPixel(512, 392) == 0xFF3DDC97u);
    CHECK(fb.getPixel(512, 392) != idleA);

    // D-Pad up cell highlights green when pressed.
    renderStatusFrame(fb, info, idle);
    const std::uint32_t idleUp = fb.getPixel(100, 290);
    CHECK(idleUp == 0xFF26324Au);
    XboxGamepadState dpad;
    dpad.buttons = kPadUp;
    renderStatusFrame(fb, info, dpad);
    CHECK(fb.getPixel(100, 290) == 0xFF3DDC97u);
    CHECK(fb.getPixel(100, 290) != idleUp);

    // Trigger bars fill with the accent color proportional to LT/RT.
    renderStatusFrame(fb, info, idle);
    CHECK(fb.getPixel(100, 226) == 0xFF0E1522u);
    XboxGamepadState trigger;
    trigger.lt = 255;
    trigger.rt = 128;
    renderStatusFrame(fb, info, trigger);
    CHECK(fb.getPixel(100, 226) == 0xFF7060FFu);
    CHECK(fb.getPixel(68 + 148, 226) == 0xFF7060FFu);
    CHECK(fb.getPixel(374, 226) == 0xFF7060FFu);
    CHECK(fb.getPixel(372 + 72, 226) == 0xFF7060FFu);
    CHECK(fb.getPixel(372 + 75, 226) == 0xFF0E1522u);

    // Left-stick thumb follows lx/ly inside the stick circle.
    renderStatusFrame(fb, info, idle);
    CHECK(fb.getPixel(270, 336) == 0xFF0E1522u);
    XboxGamepadState stick;
    stick.lx = 32767;
    stick.ly = 0;
    renderStatusFrame(fb, info, stick);
    CHECK(fb.getPixel(270, 336) == 0xFF3DDC97u);
    XboxGamepadState stickUp;
    stickUp.ly = 32767;
    renderStatusFrame(fb, info, stickUp);
    CHECK(fb.getPixel(240, 336 - 30) == 0xFF3DDC97u);

    // Black/White/Start/Back chips highlight when active.
    renderStatusFrame(fb, info, idle);
    const std::uint32_t idleChip = fb.getPixel(306, 280);
    XboxGamepadState startBack;
    startBack.buttons = kPadStart | kPadBack | kPadWhite | kPadBlack;
    renderStatusFrame(fb, info, startBack);
    CHECK(fb.getPixel(306, 280) != idleChip);

    // Scalar info and RuntimeResult overloads draw the same frame.
    RunResult result;
    result.steps = info.steps;
    result.eip = info.eip;
    result.eax = info.eax;
    result.kernelCalls = info.kernelCalls;
    result.title = info.title;
    result.exitReason = info.exitReason;
    Framebuffer fromResult;
    renderStatusFrame(fromResult, result, idle, info.frameIndex, info.running);
    Framebuffer fromInfo;
    renderStatusFrame(fromInfo, info, idle);
    CHECK(std::equal(fromResult.data(), fromResult.data() + fromResult.pixelCount(),
                     fromInfo.data()));

    // Empty title and very long title both render safely.
    StatusFrameInfo longTitle = info;
    longTitle.title = std::string(200, 'A');
    longTitle.exitReason = "returned_from_entry";
    longTitle.running = false;
    renderStatusFrame(fb, longTitle, idle);
    CHECK(fb.getPixel(639, 479) == 0xFF0B0F1Au);
    StatusFrameInfo emptyTitle = info;
    emptyTitle.title.clear();
    emptyTitle.running = false;
    emptyTitle.exitReason.clear();
    renderStatusFrame(fb, emptyTitle, idle);
    CHECK(fb.getPixel(639, 479) == 0xFF0B0F1Au);

    // Out-of-range gamepad values are normalized before drawing.
    XboxGamepadState wild;
    wild.lt = 9999;
    wild.lx = -999999;
    wild.buttons = 0xFFFFFFFFu;
    renderStatusFrame(fb, info, wild);
    CHECK(fb.getPixel(100, 226) == 0xFF7060FFu);
}

void testRunProgress() {
    const std::vector<std::byte> code = buildHelloProgram();
    const std::vector<std::byte> xbeBytes = buildRunnableXbe(
        code, {8, 165, 171, 49},
        {{kHelloStringVa, "Hello from CAIRNX!\n"},
         {kFmtStringVa, "alloc ok, sum=%d (0x%X) 100%%\n"},
         {kFmt2StringVa, "vals: %s|%d|%u|%x|%X|%%\n"},
         {kStr2Va, "cairn"}});
    {
        const MemoryReader reader(spanOf(xbeBytes));
        RunProgress progress;
        CHECK(!progress.running.load());
        CHECK(progress.steps.load() == 0U);
        const RunResult result = runFromReader(reader, "hello.xbe", 100000, &progress);
        CHECK(result.halted);
        CHECK(!progress.running.load());
        CHECK(progress.steps.load() == result.steps);
        CHECK(progress.eip.load() == result.eip);
        CHECK(progress.eax.load() == result.eax);
        CHECK(progress.eax.load() == 55U);
    }
    {
        // A failed load clears the running flag again.
        const std::vector<std::byte> bad(64, std::byte{0});
        const MemoryReader reader(spanOf(bad));
        RunProgress progress;
        progress.running.store(true);
        progress.steps.store(99);
        const RunResult result = runFromReader(reader, "bad.xbe", 1000, &progress);
        CHECK(!result.ok);
        CHECK(!progress.running.load());
        CHECK(progress.steps.load() == 0U);
    }
}

void testVideoSettings() {
    VideoSettings defaults;
    CHECK(defaults.scale == ResolutionScale::Native);
    CHECK(defaults.renderer == RendererBackend::Gles3);
    CHECK(defaults.frameSkip == FrameSkipMode::Off);
    CHECK(!defaults.frameInterp);
    CHECK(defaults.filter == FilterMode::Nearest);
    CHECK(!defaults.widescreen);

    // 4:3 internal sizes per preset (widescreen must not change them).
    VideoSettings v;
    v.scale = ResolutionScale::Half;
    CHECK(v.internalSize() == (VideoSize{320, 240}));
    CHECK(v.targetSize() == (VideoSize{320, 240}));
    v.widescreen = true;
    CHECK(v.internalSize() == (VideoSize{320, 240}));
    CHECK(v.targetSize() == (VideoSize{426, 240}));
    v.scale = ResolutionScale::Native;
    CHECK(v.internalSize() == (VideoSize{640, 480}));
    CHECK(v.targetSize() == (VideoSize{854, 480}));
    v.scale = ResolutionScale::Hd;
    CHECK(v.internalSize() == (VideoSize{960, 720}));
    CHECK(v.targetSize() == (VideoSize{1280, 720}));
    v.scale = ResolutionScale::FullHd;
    CHECK(v.internalSize() == (VideoSize{1440, 1080}));
    CHECK(v.targetSize() == (VideoSize{1920, 1080}));
    v.widescreen = false;
    CHECK(v.targetSize() == (VideoSize{1440, 1080}));
    CHECK(v.internalSize() == v.targetSize());

    // Memory caps: internal buffer stays 4:3 <= 1440x1080, output <= 1920x1080.
    for (int s = 0; s <= 3; ++s) {
        VideoSettings settings;
        settings.scale = static_cast<ResolutionScale>(s);
        for (int wide = 0; wide <= 1; ++wide) {
            settings.widescreen = (wide != 0);
            const VideoSize in = settings.internalSize();
            const VideoSize out = settings.targetSize();
            CHECK(in.valid());
            CHECK(out.valid());
            CHECK(in.width <= kMaxInternalWidth);
            CHECK(in.height <= kMaxInternalHeight);
            CHECK(out.width <= kMaxOutputWidth);
            CHECK(out.height <= kMaxOutputHeight);
            CHECK(in.height == out.height);
            CHECK(settings.internalBytes() ==
                  static_cast<std::uint64_t>(in.width) * in.height * 4ULL);
            CHECK(settings.targetBytes() ==
                  static_cast<std::uint64_t>(out.width) * out.height * 4ULL);
            CHECK(settings.targetBytes() <= 1920ULL * 1080ULL * 4ULL);
        }
    }
    {
        VideoSettings fullHd;
        fullHd.scale = ResolutionScale::FullHd;
        CHECK(fullHd.internalBytes() == 6220800ULL);   // 1440 * 1080 * 4
        fullHd.widescreen = true;
        CHECK(fullHd.targetBytes() == 8294400ULL);     // 1920 * 1080 * 4
    }

    // Summary text carries the preset, renderer, skip, interp, filter, aspect.
    {
        const std::string base = defaults.summary();
        CHECK(base.find("1x 480p") != std::string::npos);
        CHECK(base.find("GLES3") != std::string::npos);
        CHECK(base.find("SKIP OFF") != std::string::npos);
        CHECK(base.find("INTERP OFF") != std::string::npos);
        CHECK(base.find("NEAREST") != std::string::npos);
        CHECK(base.find("4:3") != std::string::npos);
        VideoSettings fancy;
        fancy.scale = ResolutionScale::FullHd;
        fancy.renderer = RendererBackend::Vulkan;
        fancy.frameSkip = FrameSkipMode::Auto;
        fancy.frameInterp = true;
        fancy.filter = FilterMode::Sharpen;
        fancy.widescreen = true;
        const std::string text = fancy.summary();
        CHECK(text.find("2.25x 1080p") != std::string::npos);
        CHECK(text.find("VULKAN") != std::string::npos);
        CHECK(text.find("SKIP AUTO") != std::string::npos);
        CHECK(text.find("INTERP ON") != std::string::npos);
        CHECK(text.find("SHARPEN") != std::string::npos);
        CHECK(text.find("16:9") != std::string::npos);
    }

    // normalize() clamps out-of-range enum values back to defaults.
    {
        VideoSettings wild;
        wild.scale = static_cast<ResolutionScale>(99);
        wild.renderer = static_cast<RendererBackend>(-4);
        wild.frameSkip = static_cast<FrameSkipMode>(77);
        wild.filter = static_cast<FilterMode>(42);
        wild.frameInterp = true;
        wild.widescreen = true;
        wild.normalize();
        CHECK(wild.scale == ResolutionScale::Native);
        CHECK(wild.renderer == RendererBackend::Gles3);
        CHECK(wild.frameSkip == FrameSkipMode::Off);
        CHECK(wild.filter == FilterMode::Nearest);
        CHECK(wild.frameInterp);
        CHECK(wild.widescreen);
        VideoSettings valid;
        valid.scale = ResolutionScale::FullHd;
        valid.renderer = RendererBackend::Gles2Fallback;
        valid.frameSkip = FrameSkipMode::Two;
        valid.filter = FilterMode::Bilinear;
        valid.normalize();
        CHECK(valid.scale == ResolutionScale::FullHd);
        CHECK(valid.renderer == RendererBackend::Gles2Fallback);
        CHECK(valid.frameSkip == FrameSkipMode::Two);
        CHECK(valid.filter == FilterMode::Bilinear);
    }

    // JNI integer mapping: valid values round-trip, invalid ones fall back.
    {
        const VideoSettings parsed = videoSettingsFromInts(3, 1, 2, true, 2, true);
        CHECK(parsed.scale == ResolutionScale::FullHd);
        CHECK(parsed.renderer == RendererBackend::Vulkan);
        CHECK(parsed.frameSkip == FrameSkipMode::One);
        CHECK(parsed.frameInterp);
        CHECK(parsed.filter == FilterMode::Sharpen);
        CHECK(parsed.widescreen);
        CHECK(parsed.targetSize() == (VideoSize{1920, 1080}));
        const VideoSettings fallback = videoSettingsFromInts(-1, 9, 8, false, 7, false);
        CHECK(fallback == defaults);
        CHECK(videoSettingsFromInts(0, 2, 3, false, 1, false).filter == FilterMode::Bilinear);
        CHECK(videoSettingsFromInts(0, 2, 3, false, 1, false).renderer ==
              RendererBackend::Gles2Fallback);
    }

    // Token helpers.
    CHECK(std::string(resolutionScaleToken(ResolutionScale::Half)) == "0.5x 240p");
    CHECK(std::string(resolutionScaleToken(ResolutionScale::Native)) == "1x 480p");
    CHECK(std::string(resolutionScaleToken(ResolutionScale::Hd)) == "1.5x 720p");
    CHECK(std::string(resolutionScaleToken(ResolutionScale::FullHd)) == "2.25x 1080p");
    CHECK(std::string(rendererToken(RendererBackend::Gles3)) == "GLES3");
    CHECK(std::string(rendererToken(RendererBackend::Vulkan)) == "VULKAN");
    CHECK(std::string(rendererToken(RendererBackend::Gles2Fallback)) == "GLES2");
    CHECK(std::string(frameSkipToken(FrameSkipMode::Off)) == "OFF");
    CHECK(std::string(frameSkipToken(FrameSkipMode::Auto)) == "AUTO");
    CHECK(std::string(frameSkipToken(FrameSkipMode::One)) == "1");
    CHECK(std::string(frameSkipToken(FrameSkipMode::Two)) == "2");
    CHECK(std::string(filterToken(FilterMode::Nearest)) == "NEAREST");
    CHECK(std::string(filterToken(FilterMode::Bilinear)) == "BILINEAR");
    CHECK(std::string(filterToken(FilterMode::Sharpen)) == "SHARPEN");
}

void testFramebufferGuestAndFilters() {
    // Guest activation flag and presentGuestBuffer scaling.
    {
        Framebuffer fb;
        CHECK(!fb.guestActive());
        fb.presentGuestBuffer(nullptr, 4, 4);
        CHECK(!fb.guestActive());
        const std::uint32_t one[4] = {0xFF112233u, 0, 0, 0};
        fb.presentGuestBuffer(one, 0, 1);
        fb.presentGuestBuffer(one, 1, 0);
        CHECK(!fb.guestActive());

        const std::uint32_t quad[4] = {0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFFFFu};
        fb.presentGuestBuffer(quad, 2, 2);
        CHECK(fb.guestActive());
        CHECK(fb.getPixel(0, 0) == 0xFFFF0000u);
        CHECK(fb.getPixel(639, 0) == 0xFF00FF00u);
        CHECK(fb.getPixel(0, 479) == 0xFF0000FFu);
        CHECK(fb.getPixel(639, 479) == 0xFFFFFFFFu);
        CHECK(fb.getPixel(319, 239) == 0xFFFF0000u);
        CHECK(fb.getPixel(320, 240) == 0xFFFFFFFFu);

        // A 1x1 guest frame fills the whole framebuffer.
        const std::uint32_t single = 0xFFABCDEFu;
        fb.presentGuestBuffer(&single, 1, 1);
        CHECK(fb.getPixel(0, 0) == 0xFFABCDEFu);
        CHECK(fb.getPixel(639, 479) == 0xFFABCDEFu);
        fb.setGuestActive(false);
        CHECK(!fb.guestActive());
    }

    // 50:50 frame interpolation: off by default, bit-exact integer blending.
    {
        Framebuffer fb(4, 4);
        fb.clear(0xFF102030u);
        fb.blendWithPrevious();  // disabled -> no-op
        CHECK(fb.getPixel(0, 0) == 0xFF102030u);
        fb.setFrameInterpolation(true);
        CHECK(fb.frameInterpolation());
        fb.blendWithPrevious();  // first frame is stored as previous, unchanged
        CHECK(fb.getPixel(0, 0) == 0xFF102030u);
        fb.clear(0xFF305070u);
        fb.blendWithPrevious();  // (0x10+0x30)/2=0x20, (0x20+0x50)/2=0x38, (0x30+0x70)/2=0x50
        CHECK(fb.getPixel(0, 0) == 0xFF203850u);
        CHECK(fb.getPixel(3, 3) == 0xFF203850u);
        // Next blend with previous=0x305070 and current=0x203850 (blended output).
        fb.blendWithPrevious();
        CHECK(fb.getPixel(0, 0) == 0xFF284460u);  // (30+20)/2=28, (50+38)/2=44, (70+50)/2=60
        // Turning interpolation off resets the previous frame.
        fb.setFrameInterpolation(false);
        CHECK(!fb.frameInterpolation());
        fb.clear(0xFFFFFFFFu);
        fb.blendWithPrevious();
        CHECK(fb.getPixel(0, 0) == 0xFFFFFFFFu);
        fb.setFrameInterpolation(true);
        fb.blendWithPrevious();  // fresh previous -> unchanged
        CHECK(fb.getPixel(0, 0) == 0xFFFFFFFFu);
        fb.clear(0xFF000000u);
        fb.blendWithPrevious();
        CHECK(fb.getPixel(0, 0) == 0xFF7F7F7Fu);

        // presentGuestBuffer blends automatically when interpolation is on.
        Framebuffer guest(2, 2);
        guest.setFrameInterpolation(true);
        const std::uint32_t red = 0xFFFF0000u;
        const std::uint32_t blue = 0xFF0000FFu;
        guest.presentGuestBuffer(&red, 1, 1);
        CHECK(guest.getPixel(0, 0) == 0xFFFF0000u);
        guest.presentGuestBuffer(&blue, 1, 1);
        CHECK(guest.getPixel(0, 0) == 0xFF7F007Fu);
        CHECK(guest.getPixel(0, 0) == guest.getPixel(1, 1));
    }

    // Filtered blit: Nearest matches copyScaledTo.
    {
        Framebuffer src(2, 2);
        src.setPixel(0, 0, 0xFFFF0000u);
        src.setPixel(1, 0, 0xFF00FF00u);
        src.setPixel(0, 1, 0xFF0000FFu);
        src.setPixel(1, 1, 0xFFFFFFFFu);
        std::array<std::uint32_t, 64> nearest{};
        std::array<std::uint32_t, 64> filtered{};
        src.copyScaledTo(nearest.data(), 8, 8);
        src.copyScaledToFiltered(filtered.data(), 8, 8, FilterMode::Nearest);
        CHECK(std::equal(nearest.begin(), nearest.end(), filtered.begin()));

        // Invalid arguments never write.
        std::array<std::uint32_t, 4> sentinel{0xDEADBEEFu, 0xDEADBEEFu, 0xDEADBEEFu, 0xDEADBEEFu};
        src.copyScaledToFiltered(nullptr, 2, 2, FilterMode::Bilinear);
        src.copyScaledToFiltered(sentinel.data(), 0, 2, FilterMode::Bilinear);
        src.copyScaledToFiltered(sentinel.data(), 2, -3, FilterMode::Sharpen);
        CHECK(sentinel[0] == 0xDEADBEEFu);
    }

    // Bilinear: fixed-point centre sampling, edge clamping and constant fill.
    {
        Framebuffer src(2, 2);
        src.setPixel(0, 0, 0xFF000000u);
        src.setPixel(1, 0, 0xFFFFFFFFu);
        src.setPixel(0, 1, 0xFF000000u);
        src.setPixel(1, 1, 0xFFFFFFFFu);
        std::array<std::uint32_t, 16> dst{};
        src.copyScaledToFiltered(dst.data(), 4, 4, FilterMode::Bilinear);
        for (int y = 0; y < 4; ++y) {
            CHECK(dst[static_cast<std::size_t>(y) * 4 + 0] == 0xFF000000u);
            CHECK(dst[static_cast<std::size_t>(y) * 4 + 1] == 0xFF404040u);
            CHECK(dst[static_cast<std::size_t>(y) * 4 + 2] == 0xFFBFBFBFu);
            CHECK(dst[static_cast<std::size_t>(y) * 4 + 3] == 0xFFFFFFFFu);
        }
        // 1x1 source: every output pixel equals the single colour.
        Framebuffer single(1, 1);
        single.setPixel(0, 0, 0xFF336699u);
        std::array<std::uint32_t, 12> out{};
        single.copyScaledToFiltered(out.data(), 4, 3, FilterMode::Bilinear);
        for (std::uint32_t value : out) {
            CHECK(value == 0xFF336699u);
        }
        // Downscale keeps every channel in range and alpha opaque.
        Framebuffer big(64, 64);
        big.clear(0xFF808080u);
        big.fillRect(0, 0, 32, 64, 0xFFFFFFFFu);
        std::array<std::uint32_t, 64> small{};
        big.copyScaledToFiltered(small.data(), 8, 8, FilterMode::Bilinear);
        for (std::uint32_t value : small) {
            CHECK((value >> 24) == 0xFFu);
        }
    }

    // Sharpen: uniform input is unchanged; edges overshoot then clamp.
    {
        Framebuffer uniform(4, 4);
        uniform.clear(0xFF808080u);
        std::array<std::uint32_t, 16> dst{};
        uniform.copyScaledToFiltered(dst.data(), 4, 4, FilterMode::Sharpen);
        for (std::uint32_t value : dst) {
            CHECK(value == 0xFF808080u);
        }

        Framebuffer line(3, 1);
        line.setPixel(0, 0, 0xFF646464u);  // 100
        line.setPixel(1, 0, 0xFF646464u);  // 100
        line.setPixel(2, 0, 0xFFC8C8C8u);  // 200
        std::array<std::uint32_t, 3> sharp{};
        line.copyScaledToFiltered(sharp.data(), 3, 1, FilterMode::Sharpen);
        CHECK(sharp[0] == 0xFF646464u);
        CHECK(sharp[1] == 0xFF000000u);  // 5*100 - 100 - 200 - 100 - 100 < 0 -> 0
        CHECK(sharp[2] == 0xFFFFFFFFu);  // 5*200 - 100 - 200 - 200 - 200 > 255 -> 255

        // A 1x1 source stays valid through the sharpen pass.
        Framebuffer single(1, 1);
        single.setPixel(0, 0, 0xFF123456u);
        std::array<std::uint32_t, 4> tiny{};
        single.copyScaledToFiltered(tiny.data(), 2, 2, FilterMode::Sharpen);
        for (std::uint32_t value : tiny) {
            CHECK(value == 0xFF123456u);
        }
        // Repeated calls with the same size reuse the preallocated scratch.
        Framebuffer first;
        first.clear(0xFF202020u);
        std::vector<std::uint32_t> a(640 * 480);
        std::vector<std::uint32_t> b(640 * 480);
        first.copyScaledToFiltered(a.data(), 640, 480, FilterMode::Sharpen);
        first.copyScaledToFiltered(b.data(), 640, 480, FilterMode::Sharpen);
        CHECK(a == b);
    }
}

std::vector<std::byte> buildXidReadProgram(std::uint32_t expectedButtons, std::uint32_t expectedLt,
                                           std::uint32_t expectedRt, std::uint32_t expectedLx,
                                           std::uint32_t expectedLy, std::uint32_t expectedConnected,
                                           bool checkValues) {
    CodeBuilder b;
    const std::uint32_t outVa = 0x13100U;
    std::vector<std::size_t> jneOffsets;
    auto emitJne = [&b, &jneOffsets]() {
        b.emit8(0x75);
        jneOffsets.push_back(b.pos());
        b.emit8(0);
    };
    auto expectEax = [&b, &emitJne](std::uint32_t value) {
        b.emit8(0x3D);
        b.emit32(value);
        emitJne();
    };
    auto expectMem = [&b, &emitJne](std::uint32_t address, std::uint32_t value) {
        b.emitBytes({0x8B, 0x05});
        b.emit32(address);
        b.emit8(0x3D);
        b.emit32(value);
        emitJne();
    };

    // push outVa; call CairnXidRead
    b.emit8(0x68);
    b.emit32(outVa);
    b.emitBytes({0xFF, 0x15});
    b.emit32(0x12000);
    expectEax(expectedConnected);
    if (checkValues) {
        expectMem(outVa + 0U, expectedButtons);
        expectMem(outVa + 4U, expectedLt);
        expectMem(outVa + 8U, expectedRt);
        expectMem(outVa + 12U, expectedLx);
        expectMem(outVa + 16U, expectedLy);
    }
    // success: eax = 0x55; HalReturnToFirmware(0); hlt
    b.emit8(0xB8);
    b.emit32(0x55U);
    b.emitBytes({0x6A, 0x00, 0xFF, 0x15});
    b.emit32(0x1200C);
    b.emit8(0xF4);
    // fail:
    const std::size_t failLabel = b.pos();
    for (const std::size_t offset : jneOffsets) {
        b.patch8(offset, static_cast<std::int8_t>(
                             static_cast<std::ptrdiff_t>(failLabel) -
                             static_cast<std::ptrdiff_t>(offset + 1)));
    }
    b.emit8(0xB8);
    b.emit32(0x0BADF00DU);
    b.emitBytes({0x6A, 0x00, 0xFF, 0x15});
    b.emit32(0x1200C);
    b.emit8(0xF4);
    return b.bytes;
}

std::vector<std::byte> buildFramePresentProgram() {
    CodeBuilder b;
    // CairnFramePattern(3) -> slot 0x12008 (ordinal 402)
    b.emit8(0x68);
    b.emit32(3U);
    b.emitBytes({0xFF, 0x15});
    b.emit32(0x12008);
    // Write a 2x2 guest pixel buffer at VA 0x13200.
    const std::uint32_t pixelVa = 0x13200U;
    const std::uint32_t colors[4] = {0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFFFFu};
    for (std::uint32_t i = 0; i < 4; ++i) {
        b.emitBytes({0xC7, 0x05});
        b.emit32(pixelVa + i * 4U);
        b.emit32(colors[i]);
    }
    // push h=2; push w=2; push pixelVa; call CairnFramePresent (slot 0x12004)
    b.emit8(0x6A);
    b.emit8(2);
    b.emit8(0x6A);
    b.emit8(2);
    b.emit8(0x68);
    b.emit32(pixelVa);
    b.emitBytes({0xFF, 0x15});
    b.emit32(0x12004);
    // Invalid present call should fail cleanly and return 0 in eax.
    b.emit8(0x6A);
    b.emit8(1);
    b.emit8(0x6A);
    b.emit8(1);
    b.emit8(0x6A);
    b.emit8(0);
    b.emitBytes({0xFF, 0x15});
    b.emit32(0x12004);
    b.emitBytes({0x89, 0xC3});  // mov ebx, eax (expect 0)
    b.emit8(0xF4);
    return b.bytes;
}

void testRuntimeSession() {
    // A bad image fails to start without running.
    {
        const std::vector<std::byte> bad(64, std::byte{0});
        const MemoryReader reader(spanOf(bad));
        RuntimeSession session;
        std::string error;
        CHECK(!session.start(reader, "bad.xbe", &error));
        CHECK(!error.empty());
        CHECK(!session.isRunning());
        CHECK(session.result().exitReason == "load_error");
        CHECK(!session.result().ok);
        CHECK(!session.step(10));
        session.stop();
        CHECK(session.drainNewLogs().empty());
    }

    // The hello XBE advances across small step() calls and halts cleanly.
    {
        const std::vector<std::byte> code = buildHelloProgram();
        const std::vector<std::byte> xbeBytes = buildRunnableXbe(
            code, {8, 165, 171, 49},
            {{kHelloStringVa, "Hello from CAIRNX!\n"},
             {kFmtStringVa, "alloc ok, sum=%d (0x%X) 100%%\n"},
             {kFmt2StringVa, "vals: %s|%d|%u|%x|%X|%%\n"},
             {kStr2Va, "cairn"}});
        const MemoryReader reader(spanOf(xbeBytes));
        RuntimeSession session;
        std::string error = "stale";
        CHECK(session.start(reader, "hello.xbe", &error));
        CHECK(error == "stale");  // success leaves the caller's error untouched
        CHECK(session.isRunning());
        CHECK(session.result().loaded);
        CHECK(session.result().format == "XBE");
        CHECK(session.result().title == "Test Game");
        CHECK(session.progress().running.load());
        CHECK(session.progress().steps.load() == 0U);
        CHECK(session.progress().eip.load() == session.result().entryPoint);

        std::vector<std::string> collected;
        int batches = 0;
        bool running = true;
        while (running && batches < 200000) {
            running = session.step(3);
            ++batches;
            const std::vector<std::string> fresh = session.drainNewLogs();
            collected.insert(collected.end(), fresh.begin(), fresh.end());
            if (running && batches == 5) {
                CHECK(session.isRunning());
                CHECK(session.progress().steps.load() > 0U);
                CHECK(session.progress().steps.load() == session.result().steps);
            }
        }
        CHECK(batches < 200000);
        CHECK(!running);
        CHECK(!session.step(3));
        CHECK(!session.isRunning());
        CHECK(!session.progress().running.load());
        CHECK(session.result().halted);
        CHECK(session.result().exitReason == "halted");
        CHECK(session.result().eax == 55U);
        CHECK(session.result().steps == session.progress().steps.load());
        CHECK(session.result().entryPoint == 0x00011200U);
        CHECK(session.result().initialEsp != 0U);
        for (const std::string& line : session.drainNewLogs()) {
            collected.push_back(line);
        }
        CHECK(session.drainNewLogs().empty());
        bool sawHello = false;
        bool sawXid = false;
        for (const std::string& line : collected) {
            if (line.find("Hello from CAIRNX!") != std::string::npos) {
                sawHello = true;
            }
            if (line.find("[XID]") != std::string::npos) {
                sawXid = true;
            }
        }
        CHECK(sawHello);
        CHECK(!sawXid);
        CHECK(session.result().logs.size() == collected.size());

        // startImage resets step/log state and can run the same image again.
        CHECK(session.startImage(reader, "hello-again.xbe", &error));
        CHECK(session.isRunning());
        CHECK(session.result().steps == 0U);
        CHECK(session.result().displayName == "hello-again.xbe");
        CHECK(session.drainNewLogs().empty());
        CHECK(session.logs().empty());
        int rerunBatches = 0;
        while (session.step(1000000) && rerunBatches < 100) {
            ++rerunBatches;
        }
        CHECK(rerunBatches < 100);
        CHECK(!session.isRunning());
        CHECK(session.result().halted);
        CHECK(!session.drainNewLogs().empty());
    }

    // stop() between steps finalizes with ExitReason::Stopped.
    {
        const std::vector<std::byte> xbeBytes = buildRunnableXbe(buildHelloProgram(), {8, 165, 171, 49},
                                                                 {{kHelloStringVa, "Hello from CAIRNX!\n"}});
        const MemoryReader reader(spanOf(xbeBytes));
        RuntimeSession session;
        CHECK(session.start(reader, "hello.xbe"));
        CHECK(session.step(4));
        CHECK(session.isRunning());
        session.stop();
        CHECK(!session.isRunning());
        CHECK(!session.progress().running.load());
        CHECK(session.result().exitReason == "stopped");
        CHECK(!session.result().halted);
        CHECK(!session.step(4));
        session.stop();  // idempotent
        CHECK(session.result().exitReason == "stopped");
    }

    // stop() from another thread interrupts a running step loop.
    {
        CodeBuilder loop;
        loop.emitBytes({0xEB, 0xFE});  // jmp $ (infinite loop)
        const std::vector<std::byte> xbeBytes = buildRunnableXbe(loop.bytes, {}, {});
        const MemoryReader reader(spanOf(xbeBytes));
        RuntimeSession session;
        CHECK(session.start(reader, "loop.xbe"));
        std::atomic<bool> workerDone{false};
        std::thread worker([&session, &workerDone]() {
            while (session.step(5000)) {
            }
            workerDone.store(true);
        });
        for (int i = 0; i < 200 && !workerDone.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        session.stop();
        worker.join();
        CHECK(workerDone.load());
        CHECK(!session.isRunning());
        CHECK(session.result().exitReason == "stopped");
        CHECK(session.result().steps > 0U);
    }
}

void testSessionXidInput() {
    // Guest reads live XboxGamepadState through the XID HLE hook.
    {
        InputState input;
        XboxGamepadState state;
        state.buttons = kPadA | kPadStart;
        state.lt = 200;
        state.rt = 17;
        state.lx = -12345;
        state.ly = 23456;
        state.rx = 100;
        state.ry = -100;
        input.setState(state);

        const std::vector<std::byte> code = buildXidReadProgram(
            state.buttons, 200, 17, static_cast<std::uint32_t>(-12345), 23456, 1, true);
        const std::vector<std::byte> xbeBytes = buildRunnableXbe(code, {400, 401, 402, 49}, {});
        const MemoryReader reader(spanOf(xbeBytes));
        RuntimeSession session;
        session.attachInput(&input);
        CHECK(session.start(reader, "xid.xbe"));
        while (session.step(2000)) {
        }
        CHECK(session.result().halted);
        CHECK(session.result().exitReason == "halted");
        CHECK(session.result().eax == 0x55U);
        bool sawXidLog = false;
        bool sawSummary = false;
        for (const std::string& line : session.logs()) {
            if (line.find("[XID] CairnXidRead") != std::string::npos) {
                sawXidLog = true;
            }
            if (line.find("LT=200") != std::string::npos &&
                line.find("L=(-12345,23456)") != std::string::npos) {
                sawSummary = true;
            }
        }
        CHECK(sawXidLog);
        CHECK(sawSummary);

        // Input changes between step() calls are seen by the guest.
        state.buttons = kPadB;
        state.lt = 0;
        state.rt = 0;
        state.lx = 0;
        state.ly = 0;
        input.setState(state);
        const std::vector<std::byte> code2 = buildXidReadProgram(
            kPadB, 0, 0, 0, 0, 1, true);
        const std::vector<std::byte> xbe2 = buildRunnableXbe(code2, {400, 401, 402, 49}, {});
        const MemoryReader reader2(spanOf(xbe2));
        CHECK(session.start(reader2, "xid2.xbe"));
        while (session.step(2000)) {
        }
        CHECK(session.result().eax == 0x55U);
    }

    // Without an attached InputState the hook reports connected=0, zeroed state.
    {
        const std::vector<std::byte> code = buildXidReadProgram(0, 0, 0, 0, 0, 0, true);
        const std::vector<std::byte> xbeBytes = buildRunnableXbe(code, {400, 401, 402, 49}, {});
        const MemoryReader reader(spanOf(xbeBytes));
        RuntimeSession session;
        CHECK(session.start(reader, "xid-none.xbe"));
        while (session.step(2000)) {
        }
        CHECK(session.result().halted);
        CHECK(session.result().eax == 0x55U);
        bool sawNoInput = false;
        for (const std::string& line : session.logs()) {
            if (line.find("no input attached") != std::string::npos) {
                sawNoInput = true;
            }
        }
        CHECK(sawNoInput);
    }

    // Attaching InputState after start() also reaches the session.
    {
        InputState input;
        XboxGamepadState state;
        state.buttons = kPadX;
        input.setState(state);
        const std::vector<std::byte> code = buildXidReadProgram(kPadX, 0, 0, 0, 0, 1, true);
        const std::vector<std::byte> xbeBytes = buildRunnableXbe(code, {400, 401, 402, 49}, {});
        const MemoryReader reader(spanOf(xbeBytes));
        RuntimeSession session;
        CHECK(session.start(reader, "xid-late.xbe"));
        session.attachInput(&input);
        while (session.step(2000)) {
        }
        CHECK(session.result().eax == 0x55U);
    }
}

void testSessionGuestFramebuffer() {
    // Guest calls CairnFramePattern and CairnFramePresent; the attached
    // Framebuffer receives nearest-scaled guest pixels and marks guest active.
    {
        const std::vector<std::byte> code = buildFramePresentProgram();
        const std::vector<std::byte> xbeBytes = buildRunnableXbe(code, {400, 401, 402, 49}, {});
        const MemoryReader reader(spanOf(xbeBytes));
        Framebuffer fb(2, 2);
        RuntimeSession session;
        session.attachFramebuffer(&fb);
        CHECK(!fb.guestActive());
        CHECK(session.start(reader, "frames.xbe"));
        while (session.step(4000)) {
        }
        CHECK(session.result().halted);
        CHECK(session.result().exitReason == "halted");
        CHECK(session.result().eax == 0U);  // invalid present returned 0 in ebx? see below
        CHECK(fb.guestActive());
        CHECK(fb.getPixel(0, 0) == 0xFFFF0000u);
        CHECK(fb.getPixel(1, 0) == 0xFF00FF00u);
        CHECK(fb.getPixel(0, 1) == 0xFF0000FFu);
        CHECK(fb.getPixel(1, 1) == 0xFFFFFFFFu);
        bool sawPattern = false;
        bool sawPresent = false;
        bool sawInvalid = false;
        for (const std::string& line : session.logs()) {
            if (line.find("[FB] CairnFramePattern(frame=3)") != std::string::npos) {
                sawPattern = true;
            }
            if (line.find("[FB] CairnFramePresent(2x2)") != std::string::npos) {
                sawPresent = true;
            }
            if (line.find("invalid buffer") != std::string::npos) {
                sawInvalid = true;
            }
        }
        CHECK(sawPattern);
        CHECK(sawPresent);
        CHECK(sawInvalid);
    }

    // FramePattern alone: 320x240 8-bar test card scaled into 640x480.
    {
        CodeBuilder b;
        // push 0; call CairnFramePattern (slot 0x12008); HalReturnToFirmware(0)
        b.emitBytes({0x6A, 0x00, 0xFF, 0x15});
        b.emit32(0x12008);
        b.emitBytes({0x6A, 0x00, 0xFF, 0x15});
        b.emit32(0x1200C);
        b.emit8(0xF4);
        const std::vector<std::byte> xbeBytes = buildRunnableXbe(b.bytes, {400, 401, 402, 49}, {});
        const MemoryReader reader(spanOf(xbeBytes));
        Framebuffer fb;
        fb.clear(0xFF000000u);
        RuntimeSession session;
        session.attachFramebuffer(&fb);
        CHECK(session.start(reader, "pattern.xbe"));
        while (session.step(4000)) {
        }
        CHECK(session.result().halted);
        CHECK(fb.guestActive());
        CHECK(fb.getPixel(0, 0) == 0xFFA0A0A0u);     // white bar, top shade 160
        CHECK(fb.getPixel(100, 0) == 0xFFA0A000u);   // yellow bar at x=50 pattern
        CHECK(fb.getPixel(0, 479) == 0xFFFFFFFFu);   // white bar, bottom shade 255
        CHECK(fb.getPixel(639, 479) == 0xFF000000u); // black bar
        // The 24x24 marker square sits at x = (frameIndex*8)%296, y = 8 in pattern coords.
        CHECK(fb.getPixel(16, 32) == 0xFFFFFFFFu);   // pattern (8,16) -> fb (16,32)
        // Blitting the guest frame uses the same scaled/filtered path.
        std::array<std::uint32_t, 16> dst{};
        fb.copyScaledToFiltered(dst.data(), 4, 4, FilterMode::Nearest);
        CHECK(dst[0] == 0xFFA0A0A0u);
        CHECK(dst[1] == 0xFF00A0A0u);  // cyan bar at fb x=160
    }

    // Without an attached framebuffer the hooks return 0 and log the failure.
    {
        CodeBuilder b;
        b.emitBytes({0x6A, 0x00, 0xFF, 0x15});
        b.emit32(0x12008);
        b.emitBytes({0x6A, 0x00, 0xFF, 0x15});
        b.emit32(0x1200C);
        b.emit8(0xF4);
        const std::vector<std::byte> xbeBytes = buildRunnableXbe(b.bytes, {400, 401, 402, 49}, {});
        const MemoryReader reader(spanOf(xbeBytes));
        RuntimeSession session;
        CHECK(session.start(reader, "pattern-none.xbe"));
        while (session.step(4000)) {
        }
        CHECK(session.result().halted);
        bool sawNoFb = false;
        for (const std::string& line : session.logs()) {
            if (line.find("no framebuffer attached") != std::string::npos) {
                sawNoFb = true;
            }
        }
        CHECK(sawNoFb);
    }
}

void testNv2a2D() {
    // Register read/write through the GuestMemory MMIO hook.
    {
        GuestMemory memory(kGuestRamSize);
        Nv2a2D nv2a(static_cast<std::size_t>(kGuestRamSize));
        CHECK(!memory.nv2a());
        CHECK(nv2a.width() == 640U);
        CHECK(nv2a.height() == 480U);
        CHECK(!nv2a.enabled());
        CHECK(!nv2a.dirty());
        CHECK(nv2a.pcrtcStart() == 0U);

        memory.attachNv2a(&nv2a);
        CHECK(memory.nv2a() == &nv2a);

        CHECK(Nv2a2D::isMmioAddress(kNv2aMmioBase));
        CHECK(Nv2a2D::isMmioAddress(kNv2aMmioEnd - 1U));
        CHECK(!Nv2a2D::isMmioAddress(kNv2aMmioEnd));
        CHECK(!Nv2a2D::isMmioAddress(kNv2aMmioBase - 1U));
        CHECK(Nv2a2D::isMmioRange(kNv2aRegPcrtcStart, 4U));
        CHECK(!Nv2a2D::isMmioRange(kNv2aMmioEnd - 2U, 4U));
        CHECK(!Nv2a2D::isMmioRange(kNv2aMmioEnd, 4U));
        CHECK(!Nv2a2D::isMmioRange(0xFCFFFFFCU, 8U));

        CHECK(putGuest32(memory, kNv2aRegPcrtcIntr, 0x00000004U));
        CHECK(putGuest32(memory, kNv2aRegPcrtcIntrEn, 0x00FF00FFU));
        CHECK(putGuest32(memory, kNv2aRegPfbCfg0, 0x0000BEEFU));
        CHECK(putGuest32(memory, kNv2aRegPramdacBase + 0x40U, 0x12345678U));
        CHECK(putGuest32(memory, 0xFD6F0000U, 0xA5A5A5A5U));  // misc stub register
        CHECK(guestRead32(memory, kNv2aRegPcrtcIntr) == 0x00000004U);
        CHECK(guestRead32(memory, kNv2aRegPcrtcIntrEn) == 0x00FF00FFU);
        CHECK(guestRead32(memory, kNv2aRegPfbCfg0) == 0x0000BEEFU);
        CHECK(guestRead32(memory, kNv2aRegPramdacBase + 0x40U) == 0x12345678U);
        CHECK(guestRead32(memory, 0xFD6F0000U) == 0xA5A5A5A5U);
        CHECK(guestRead32(memory, 0xFD770000U) == 0U);  // unwritten register reads 0
        CHECK(guestRead32(memory, kNv2aRegCairnWidth) == 640U);
        CHECK(guestRead32(memory, kNv2aRegCairnHeight) == 480U);
        CHECK(nv2a.pcrtcIntr() == 4U);
        CHECK(nv2a.pcrtcIntrEn() == 0x00FF00FFU);
        CHECK(nv2a.pfbCfg0() == 0xBEEFU);
        CHECK(nv2a.mmioWrites() == 5U);
        CHECK(nv2a.mmioReads() == 8U);

        // 16-bit partial write merges into the containing register.
        std::array<std::byte, 2> half{};
        half[0] = std::byte{0xCD};
        half[1] = std::byte{0xAB};
        CHECK(memory.write(kNv2aRegPfbCfg0, std::span<const std::byte>(half.data(), half.size())));
        CHECK(guestRead32(memory, kNv2aRegPfbCfg0) == 0x0000ABCDU);
        // 8-bit read of a byte inside a register.
        std::byte low{};
        CHECK(memory.read(kNv2aRegPcrtcIntrEn, std::span<std::byte>(&low, 1)));
        CHECK(std::to_integer<std::uint8_t>(low) == 0xFFU);
        CHECK(nv2a.mmioWrites() == 6U);
        CHECK(nv2a.mmioReads() == 10U);

        // Memory outside RAM and outside the NV2A aperture still fails.
        CHECK(!memory.read(0xFCFFFFFCU, std::span<std::byte>(half.data(), 1)));
        CHECK(!memory.read(0xFE000000U, std::span<std::byte>(half.data(), 1)));
        CHECK(!memory.read(0x04000000U, std::span<std::byte>(half.data(), 1)));
        CHECK(!putGuest32(memory, 0x04000000U, 1U));
        CHECK(!putGuest32(memory, 0xFCFFFFFFU, 1U));
        std::byte byte{};
        CHECK(memory.read(0x1000U, std::span<std::byte>(&byte, 1)));
        CHECK(memory.write(0x2000U, std::span<std::byte>(&byte, 1)));
    }

    // PCRTC_START selects a 640x480 XRGB8888 framebuffer in guest RAM and
    // flushToFramebuffer() copies it with alpha-0xFF correction.
    {
        GuestMemory memory(kGuestRamSize);
        Nv2a2D nv2a(static_cast<std::size_t>(kGuestRamSize));
        memory.attachNv2a(&nv2a);
        Framebuffer fb(640, 480);
        fb.clear(0xFF000000u);
        CHECK(!fb.guestActive());
        CHECK(!nv2a.flushToFramebuffer(memory, fb));  // PCRTC_START not written yet
        CHECK(!fb.guestActive());
        CHECK(nv2a.framesFlushed() == 0U);

        constexpr std::uint32_t kFbOffset = 0x00800000U;
        CHECK(putGuest32(memory, kFbOffset + 0U, 0x00112233U));   // alpha 0 -> 0xFF
        CHECK(putGuest32(memory, kFbOffset + 4U, 0xFF445566U));   // explicit alpha kept
        CHECK(putGuest32(memory, kFbOffset + 8U, 0x00000000U));   // black, alpha -> 0xFF
        CHECK(putGuest32(memory, kFbOffset + (640U * 479U + 639U) * 4U, 0x00ABCDEFU));

        CHECK(putGuest32(memory, kNv2aRegPcrtcStart, kFbOffset));
        CHECK(nv2a.enabled());
        CHECK(nv2a.dirty());
        CHECK(nv2a.pcrtcStart() == kFbOffset);
        CHECK(guestRead32(memory, kNv2aRegPcrtcStart) == kFbOffset);
        CHECK(nv2a.frameBytes() == 640U * 480U * 4U);
        CHECK(nv2a.flushToFramebuffer(memory, fb));
        CHECK(!nv2a.dirty());
        CHECK(nv2a.framesFlushed() == 1U);
        CHECK(fb.guestActive());
        CHECK(fb.getPixel(0, 0) == 0xFF112233U);
        CHECK(fb.getPixel(1, 0) == 0xFF445566U);
        CHECK(fb.getPixel(2, 0) == 0xFF000000U);
        CHECK(fb.getPixel(639, 479) == 0xFFABCDEFU);
        CHECK(fb.getPixel(10, 10) == 0xFF000000U);  // untouched RAM reads 0 -> opaque black
        CHECK(nv2a.rejectedWrites() == 0U);

        // Flushing again picks up later guest RAM edits at the same offset.
        CHECK(putGuest32(memory, kFbOffset + 4U, 0x00010203U));
        CHECK(nv2a.flushToFramebuffer(memory, fb));
        CHECK(fb.getPixel(1, 0) == 0xFF010203U);
        CHECK(nv2a.framesFlushed() == 2U);
    }

    // Upper address bits are masked off, and offsets whose range runs past
    // 64 MiB RAM are rejected without disturbing the previous register state.
    {
        GuestMemory memory(kGuestRamSize);
        Nv2a2D nv2a(static_cast<std::size_t>(kGuestRamSize));
        memory.attachNv2a(&nv2a);
        Framebuffer fb(640, 480);
        CHECK(putGuest32(memory, kNv2aRegPcrtcStart, 0x12800000U));
        CHECK(nv2a.enabled());
        CHECK(nv2a.pcrtcStart() == 0x02800000U);  // masked to 64 MiB, 4-byte aligned
        CHECK(guestRead32(memory, kNv2aRegPcrtcStart) == 0x02800000U);
        CHECK(putGuest32(memory, 0x02800000U, 0x00FEDCBAU));
        CHECK(nv2a.flushToFramebuffer(memory, fb));
        CHECK(fb.getPixel(0, 0) == 0xFFFEDCBAU);

        // Unaligned value: low two bits are masked off as well.
        CHECK(putGuest32(memory, kNv2aRegPcrtcStart, 0x00800003U));
        CHECK(nv2a.pcrtcStart() == 0x00800000U);

        nv2a.reset();
        CHECK(!nv2a.enabled());
        CHECK(nv2a.pcrtcStart() == 0U);
        CHECK(nv2a.rejectedWrites() == 0U);
        CHECK(nv2a.width() == 640U);
        CHECK(nv2a.height() == 480U);

        // 0x03FFFF00 + 1,228,800 bytes runs past 64 MiB -> rejected.
        CHECK(putGuest32(memory, kNv2aRegPcrtcStart, 0x03FFFF00U));
        CHECK(!nv2a.enabled());
        CHECK(nv2a.rejectedWrites() == 1U);
        CHECK(nv2a.pcrtcStart() == 0U);
        CHECK(!nv2a.dirty());
        // 0xFFFFFFFF masks to 0x03FFFFFC -> still out of range.
        CHECK(putGuest32(memory, kNv2aRegPcrtcStart, 0xFFFFFFFFU));
        CHECK(!nv2a.enabled());
        CHECK(nv2a.rejectedWrites() == 2U);
        CHECK(!nv2a.flushToFramebuffer(memory, fb));

        // A valid write afterwards is accepted, and a later invalid write
        // keeps the last valid offset active.
        CHECK(putGuest32(memory, kNv2aRegPcrtcStart, 0x00800000U));
        CHECK(nv2a.enabled());
        CHECK(nv2a.rejectedWrites() == 2U);
        CHECK(putGuest32(memory, kNv2aRegPcrtcStart, 0x03FFFF00U));
        CHECK(nv2a.pcrtcStart() == 0x00800000U);
        CHECK(nv2a.rejectedWrites() == 3U);
        CHECK(nv2a.flushToFramebuffer(memory, fb));
    }

    // Optional CAIRNX width/height registers (16..640 x 16..480) with safe
    // bounds checks and nearest scaling into the 640x480 host framebuffer.
    {
        GuestMemory memory(kGuestRamSize);
        Nv2a2D nv2a(static_cast<std::size_t>(kGuestRamSize));
        memory.attachNv2a(&nv2a);
        CHECK(putGuest32(memory, kNv2aRegCairnWidth, 320U));
        CHECK(putGuest32(memory, kNv2aRegCairnHeight, 240U));
        CHECK(nv2a.width() == 320U);
        CHECK(nv2a.height() == 240U);
        CHECK(putGuest32(memory, kNv2aRegCairnWidth, 1000U));  // above 640 -> rejected
        CHECK(putGuest32(memory, kNv2aRegCairnWidth, 8U));     // below 16 -> rejected
        CHECK(putGuest32(memory, kNv2aRegCairnHeight, 0U));
        CHECK(nv2a.width() == 320U);
        CHECK(nv2a.height() == 240U);
        CHECK(nv2a.rejectedWrites() == 3U);
        CHECK(guestRead32(memory, kNv2aRegCairnWidth) == 320U);
        CHECK(guestRead32(memory, kNv2aRegCairnHeight) == 240U);

        constexpr std::uint32_t kFbOffset = 0x00800000U;
        CHECK(putGuest32(memory, kFbOffset + 0U, 0x00FF0000U));                        // (0,0) red
        CHECK(putGuest32(memory, kFbOffset + (320U * 239U + 319U) * 4U, 0x000000FFU));  // (319,239) blue
        CHECK(putGuest32(memory, kNv2aRegPcrtcStart, kFbOffset));
        Framebuffer fb(640, 480);
        CHECK(nv2a.flushToFramebuffer(memory, fb));
        CHECK(fb.guestActive());
        CHECK(fb.getPixel(0, 0) == 0xFFFF0000U);
        CHECK(fb.getPixel(1, 0) == 0xFFFF0000U);
        CHECK(fb.getPixel(639, 479) == 0xFF0000FFU);
        CHECK(fb.getPixel(638, 478) == 0xFF0000FFU);
        CHECK(fb.getPixel(320, 240) == 0xFF000000U);
    }

    // The x86 interpreter reaches NV2A registers through the same MMIO hook,
    // and addresses outside RAM and the aperture still report memory faults.
    {
        GuestMemory memory(kGuestRamSize);
        Nv2a2D nv2a(static_cast<std::size_t>(kGuestRamSize));
        memory.attachNv2a(&nv2a);
        CpuState state = makeDirectState();
        CodeBuilder b;
        b.emit8(0xBE);
        b.emit32(kNv2aRegPcrtcIntrEn);                      // mov esi, 0xFD600140
        b.emitBytes({0xC7, 0x06});
        b.emit32(0x11223344U);                              // mov dword [esi], 0x11223344
        b.emitBytes({0x8B, 0x06});                          // mov eax, [esi]
        b.emit8(0xF4);                                      // hlt
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(state.eax == 0x11223344U);
        CHECK(nv2a.pcrtcIntrEn() == 0x11223344U);

        CpuState faultState = makeDirectState();
        CodeBuilder fault;
        fault.emitBytes({0x8B, 0x05});
        fault.emit32(0xFCFFFFFFU);                          // mov eax, [0xFCFFFFFF]
        fault.emit8(0xF4);
        CHECK(loadDirectCode(memory, fault.bytes));
        std::string faultError;
        CHECK(!runDirect(memory, faultState, faultError));
        CHECK(faultError.find("out of bounds") != std::string::npos);

        CpuState ramFaultState = makeDirectState();
        CodeBuilder ramFault;
        ramFault.emitBytes({0x8B, 0x05});
        ramFault.emit32(0x04000000U);                       // just above 64 MiB RAM
        ramFault.emit8(0xF4);
        CHECK(loadDirectCode(memory, ramFault.bytes));
        std::string ramFaultError;
        CHECK(!runDirect(memory, ramFaultState, ramFaultError));
        CHECK(ramFaultError.find("out of bounds") != std::string::npos);

        // The last dword of the aperture is valid MMIO and reads back 0.
        CpuState edgeState = makeDirectState();
        CodeBuilder edge;
        edge.emitBytes({0x8B, 0x05});
        edge.emit32(0xFDFFFFFCU);                           // mov eax, [0xFDFFFFFC]
        edge.emitBytes({0x89, 0x05});
        edge.emit32(0x00005000U);                           // mov [0x5000], eax
        edge.emit8(0xF4);
        CHECK(loadDirectCode(memory, edge.bytes));
        std::string edgeError;
        CHECK(runDirect(memory, edgeState, edgeError));
        CHECK(guestRead32(memory, 0x5000U) == 0U);
    }
}

void testSessionNv2a2D() {
    // Guest x86 code writes pixels and PCRTC_START; the frame is only pulled
    // into the attached Framebuffer when the render loop calls syncFramebuffer().
    {
        CodeBuilder b;
        b.emitBytes({0xC7, 0x05});
        b.emit32(0x00800000U);
        b.emit32(0x00123456U);
        b.emitBytes({0xC7, 0x05});
        b.emit32(0x00800004U);
        b.emit32(0xFF654321U);
        b.emitBytes({0xC7, 0x05});
        b.emit32(kNv2aRegPcrtcIntrEn);
        b.emit32(0x00000005U);
        b.emitBytes({0xC7, 0x05});
        b.emit32(kNv2aRegPcrtcStart);
        b.emit32(0x00800000U);
        b.emitBytes({0x8B, 0x05});
        b.emit32(kNv2aRegPcrtcStart);  // mov eax, [PCRTC_START]
        b.emitBytes({0x6A, 0x00, 0xFF, 0x15});
        b.emit32(0x12000U);  // HalReturnToFirmware(0)
        b.emit8(0xF4);
        const std::vector<std::byte> xbeBytes = buildRunnableXbe(b.bytes, {49}, {});
        const MemoryReader reader(spanOf(xbeBytes));

        Framebuffer fb(640, 480);
        fb.clear(0xFF000000u);
        RuntimeSession session;
        session.attachFramebuffer(&fb);
        CHECK(!session.nv2a().enabled());
        CHECK(session.start(reader, "nv2a-demo.xbe"));
        CHECK(!session.nv2a().enabled());
        while (session.step(2000)) {
        }
        CHECK(session.result().halted);
        CHECK(session.result().exitReason == "halted");
        CHECK(session.result().eax == 0x00800000U);  // PCRTC_START readback in EAX
        CHECK(session.nv2a().enabled());
        CHECK(session.nv2a().pcrtcStart() == 0x00800000U);
        CHECK(session.nv2a().pcrtcIntrEn() == 5U);
        CHECK(session.nv2a().mmioWrites() == 2U);  // PCRTC_INTR_EN + PCRTC_START
        CHECK(session.nv2a().mmioReads() == 1U);

        // step() never touches the host framebuffer: only syncFramebuffer() does.
        CHECK(!fb.guestActive());
        CHECK(session.syncFramebuffer());
        CHECK(fb.guestActive());
        CHECK(fb.getPixel(0, 0) == 0xFF123456U);
        CHECK(fb.getPixel(1, 0) == 0xFF654321U);
        CHECK(fb.getPixel(2, 0) == 0xFF000000U);
        CHECK(session.nv2a().framesFlushed() == 1U);
        CHECK(!session.nv2a().dirty());
        // A second sync keeps the frame alive (idempotent at render rate).
        CHECK(session.syncFramebuffer());
        CHECK(session.nv2a().framesFlushed() == 2U);
        CHECK(fb.getPixel(0, 0) == 0xFF123456U);
    }

    // syncFramebuffer() before start / without framebuffer / without PCRTC_START.
    {
        RuntimeSession session;
        CHECK(!session.syncFramebuffer());  // not loaded, no framebuffer
        const std::vector<std::byte> xbeBytes =
            buildRunnableXbe(buildHelloProgram(), {8, 165, 171, 49},
                             {{kHelloStringVa, "Hello from CAIRNX!\n"}});
        const MemoryReader reader(spanOf(xbeBytes));
        Framebuffer fb(8, 8);
        session.attachFramebuffer(&fb);
        CHECK(!session.syncFramebuffer());  // before start
        CHECK(session.start(reader, "hello.xbe"));
        while (session.step(2000)) {
        }
        CHECK(session.result().halted);
        CHECK(!session.nv2a().enabled());
        CHECK(!session.syncFramebuffer());  // guest never wrote PCRTC_START
        CHECK(!fb.guestActive());
    }

    // A guest access outside RAM and the NV2A aperture still exits with memory_fault.
    {
        CodeBuilder b;
        b.emitBytes({0x8B, 0x05});
        b.emit32(0xFCFFFFFFU);  // mov eax, [0xFCFFFFFF]
        b.emit8(0xF4);
        const std::vector<std::byte> xbeBytes = buildRunnableXbe(b.bytes, {}, {});
        const MemoryReader reader(spanOf(xbeBytes));
        RuntimeSession session;
        CHECK(session.start(reader, "fault.xbe"));
        while (session.step(2000)) {
        }
        CHECK(!session.result().halted);
        CHECK(session.result().exitReason == "memory_fault");
        CHECK(!session.isRunning());
    }
}

// --- Phase 7: NV2A PGRAPH pushbuffer / NV097 state / software rasteriser ---

std::uint32_t f32Bits(float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

void appendIncPacket(std::vector<std::uint32_t>& out,
                     std::uint32_t method,
                     std::initializer_list<std::uint32_t> values) {
    const std::uint32_t count = static_cast<std::uint32_t>(values.size());
    out.push_back(((count - 1U) << 18) | (method & kPfifoMethodMask));
    for (const std::uint32_t value : values) {
        out.push_back(value);
    }
}

void appendMethod(std::vector<std::uint32_t>& out, std::uint32_t method, std::uint32_t value) {
    out.push_back(method & kPfifoMethodMask);
    out.push_back(value);
}

void appendPgraphVertex(std::vector<std::uint32_t>& out,
                        float x,
                        float y,
                        float z,
                        float r,
                        float g,
                        float b,
                        float u = 0.0F,
                        float v = 0.0F,
                        bool withUv = false,
                        float w = 1.0F) {
    // NV2A inline vertices finish when position's last component is written.
    appendIncPacket(out, kNv097SetVertexData4F_M + kNv2aVertexAttrDiffuse * 0x10U,
                    {f32Bits(r), f32Bits(g), f32Bits(b), f32Bits(1.0F)});
    if (withUv) {
        appendIncPacket(out, kNv097SetVertexData4F_M + kNv2aVertexAttrTexture0 * 0x10U,
                        {f32Bits(u), f32Bits(v), f32Bits(0.0F), f32Bits(1.0F)});
    }
    appendIncPacket(out, kNv097SetVertexData4F_M,
                    {f32Bits(x), f32Bits(y), f32Bits(z), f32Bits(w)});
}

void writePgraphWords(GuestMemory& memory,
                      std::uint32_t address,
                      const std::vector<std::uint32_t>& words) {
    for (std::size_t i = 0; i < words.size(); ++i) {
        putGuest32(memory, address + static_cast<std::uint32_t>(i * 4U), words[i]);
    }
}

std::uint32_t pgraphInterpColor(double l0,
                                double l1,
                                double l2,
                                const std::array<float, 3>& c0,
                                const std::array<float, 3>& c1,
                                const std::array<float, 3>& c2) {
    auto channel = [&](std::size_t index) -> std::uint32_t {
        double value = l0 * static_cast<double>(c0[index]) +
                       l1 * static_cast<double>(c1[index]) +
                       l2 * static_cast<double>(c2[index]);
        if (value < 0.0) {
            value = 0.0;
        }
        if (value > 1.0) {
            value = 1.0;
        }
        return static_cast<std::uint32_t>(value * 255.0 + 0.5);
    };
    return 0xFF000000U | (channel(0) << 16) | (channel(1) << 8) | channel(2);
}

void pgraphBarycentric(double ax,
                       double ay,
                       double bx,
                       double by,
                       double cx,
                       double cy,
                       double px,
                       double py,
                       double& l0,
                       double& l1,
                       double& l2) {
    const double area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
    const double w0 = (cx - bx) * (py - by) - (cy - by) * (px - bx);
    const double w1 = (ax - cx) * (py - cy) - (ay - cy) * (px - cx);
    const double w2 = (bx - ax) * (py - ay) - (by - ay) * (px - ax);
    l0 = w0 / area;
    l1 = w1 / area;
    l2 = w2 / area;
}

void testPgraphPushBufferDecoder() {
    PfifoCommand cmd;
    // Increasing methods: count field 3 -> 4 data words, subchannel 4, method 0x1D90.
    const std::uint32_t incHeader = (3U << 18) | (4U << 13) | kNv097SetColorClearValue;
    CHECK(Nv2aPgraph::decodeCommandHeader(incHeader, cmd));
    CHECK(!cmd.nonIncreasing);
    CHECK(cmd.count == 4U);
    CHECK(cmd.wordsConsumed == 5U);
    CHECK(cmd.method == kNv097SetColorClearValue);
    CHECK(cmd.subchannel == 4U);
    CHECK(cmd.header == incHeader);

    // Count field 0 (increasing) = 1 data word; max field 0x7FF -> 2048 words.
    CHECK(Nv2aPgraph::decodeCommandHeader(kNv097ClearSurface, cmd));
    CHECK(cmd.count == 1U);
    CHECK(cmd.wordsConsumed == 2U);
    CHECK(Nv2aPgraph::decodeCommandHeader((0x7FFU << 18) | kNv097NoOperation, cmd));
    CHECK(cmd.count == 0x800U);
    CHECK(cmd.wordsConsumed == 0x801U);

    // Non-increasing methods: flag 0x40000000, count field = data words.
    const std::uint32_t nonIncHeader =
        kPfifoNonIncreasingFlag | (7U << 18) | (2U << 13) | kNv097SetVertexData4F_M;
    CHECK(Nv2aPgraph::decodeCommandHeader(nonIncHeader, cmd));
    CHECK(cmd.nonIncreasing);
    CHECK(cmd.count == 7U);
    CHECK(cmd.wordsConsumed == 8U);
    CHECK(cmd.method == kNv097SetVertexData4F_M);
    CHECK(cmd.subchannel == 2U);

    // Subchannel range 0..7 and method mask 0x1FFC.
    CHECK(Nv2aPgraph::decodeCommandHeader((7U << 13) | 0x1FFCU, cmd));
    CHECK(cmd.subchannel == 7U);
    CHECK(cmd.method == 0x1FFCU);
    // SET_OBJECT (method 0) is a valid method-0 header (context object; ignored).
    CHECK(Nv2aPgraph::decodeCommandHeader(0U, cmd));
    CHECK(cmd.method == 0U);
    CHECK(cmd.count == 1U);

    // Malformed lengths and non-method-0 forms are safely rejected:
    CHECK(!Nv2aPgraph::decodeCommandHeader(kPfifoNonIncreasingFlag | kNv097SetVertexData4F_M, cmd));
    CHECK(!Nv2aPgraph::decodeCommandHeader(0x00010001U, cmd));  // jump
    CHECK(!Nv2aPgraph::decodeCommandHeader(0x00020002U, cmd));  // call
    CHECK(!Nv2aPgraph::decodeCommandHeader(0x00020000U, cmd));  // return
    CHECK(!Nv2aPgraph::decodeCommandHeader(0x20000000U, cmd));  // old jump
    CHECK(!Nv2aPgraph::decodeCommandHeader(0x80000000U, cmd));  // reserved
    CHECK(!Nv2aPgraph::decodeCommandHeader(0xC0000000U, cmd));  // reserved

    // executePushBufferRange: truncated data / oversized count / bad ranges are
    // rejected and counted as malformed instead of reading past the buffer.
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph pgraph(static_cast<std::size_t>(kGuestRamSize));
        // Header claims 4 data words but only 2 follow inside wordCount=3.
        const std::uint32_t base = 0x00080000U;
        CHECK(putGuest32(memory, base + 0U, (3U << 18) | kNv097SetColorClearValue));
        CHECK(putGuest32(memory, base + 4U, 1U));
        CHECK(putGuest32(memory, base + 8U, 2U));
        CHECK(!pgraph.executePushBufferRange(memory, base, 3U));
        CHECK(pgraph.stats().malformedCommands == 1U);
        // Header claims 0x7FF+1 = 2048 words, buffer only has 8 words.
        CHECK(putGuest32(memory, base + 0U, (0x7FFU << 18) | kNv097NoOperation));
        CHECK(!pgraph.executePushBufferRange(memory, base, 8U));
        CHECK(pgraph.stats().malformedCommands == 2U);
        // Jump header inside the buffer is rejected.
        CHECK(putGuest32(memory, base + 0U, 0x00010001U));
        CHECK(!pgraph.executePushBufferRange(memory, base, 2U));
        CHECK(pgraph.stats().malformedCommands == 3U);
        // Misaligned address / zero length / too many words / out of RAM.
        CHECK(!pgraph.executePushBufferRange(memory, base + 2U, 4U));
        CHECK(!pgraph.executePushBufferRange(memory, base, 0U));
        CHECK(!pgraph.executePushBufferRange(memory, base, kNv2aPushBufferMaxWords + 1U));
        CHECK(!pgraph.executePushBufferRange(memory, 0x03FFFF00U, 256U));
        CHECK(pgraph.stats().malformedCommands == 7U);
        // A valid non-increasing packet: 2 no-op words, both executed.
        CHECK(putGuest32(memory, base + 0U, kPfifoNonIncreasingFlag | (2U << 18) | kNv097NoOperation));
        CHECK(putGuest32(memory, base + 4U, 0U));
        CHECK(putGuest32(memory, base + 8U, 0U));
        CHECK(pgraph.executePushBufferRange(memory, base, 3U));
        CHECK(pgraph.stats().commandsExecuted == 2U);
        CHECK(pgraph.stats().malformedCommands == 7U);
        // Non-increasing SET_VERTEX_DATA4F_M writes consecutive method offsets
        // stay on the same method: 4 no-op-like parameter words each hit it.
    }
}

void testPgraphClearSurface() {
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph pgraph(static_cast<std::size_t>(kGuestRamSize));
        CHECK(pgraph.width() == 640U);
        CHECK(pgraph.height() == 480U);
        CHECK(pgraph.surfaceFormat() == 0x00000128U);  // A8R8G8B8 + Z24S8 + PITCH
        CHECK(pgraph.zetaFormat() == PgraphZetaFormat::Z24S8);
        CHECK(!pgraph.hasFrame());
        CHECK(!pgraph.dirty());
        CHECK(!pgraph.depthTestEnabled());
        CHECK(pgraph.depthFunc() == PgraphDepthFunc::Lequal);
        CHECK(pgraph.depthMask());
        CHECK(pgraph.colorMask() == kNv097ColorMaskAll);
        CHECK(pgraph.primitive() == PgraphPrimitive::End);
        CHECK(!pgraph.textureEnabled());
        CHECK(pgraph.clipX0() == 0U && pgraph.clipX1() == 640U);
        CHECK(pgraph.clipY0() == 0U && pgraph.clipY1() == 480U);
        Framebuffer fb(640, 480);
        CHECK(!pgraph.presentToFramebuffer(fb));  // no frame yet
        CHECK(!fb.guestActive());

        // Small clear rectangle: colour + depth.
        pgraph.processMethod(kNv097SetColorClearValue, 0x00123456U, memory);
        pgraph.processMethod(kNv097SetZStencilClearValue, 0xFFFFFF00U, memory);
        pgraph.processMethod(kNv097SetClearRectHorizontal, 10U | (19U << 16), memory);
        pgraph.processMethod(kNv097SetClearRectVertical, 20U | (29U << 16), memory);
        CHECK(pgraph.colorClearValue() == 0x00123456U);
        CHECK(pgraph.zstencilClearValue() == 0xFFFFFF00U);
        CHECK(pgraph.clearRectHorizontal() == (10U | (19U << 16)));
        CHECK(pgraph.clearRectVertical() == (20U | (29U << 16)));
        pgraph.clear(kNv097ClearSurfaceR | kNv097ClearSurfaceG | kNv097ClearSurfaceB |
                     kNv097ClearSurfaceA | kNv097ClearSurfaceZ);
        CHECK(pgraph.hasFrame());
        CHECK(pgraph.dirty());
        CHECK(pgraph.stats().clearCalls == 1U);
        CHECK(pgraph.colorPixel(10, 20) == 0xFF123456U);  // alpha 0 promoted to 0xFF
        CHECK(pgraph.colorPixel(19, 29) == 0xFF123456U);
        CHECK(pgraph.colorPixel(9, 20) == 0xFF000000U);   // outside clear rect untouched
        CHECK(pgraph.colorPixel(20, 20) == 0xFF000000U);
        CHECK(pgraph.colorPixel(10, 30) == 0xFF000000U);
        CHECK(pgraph.depthPixel(10, 20) == 1.0F);
        CHECK(pgraph.depthPixel(19, 29) == 1.0F);
        // Uninitialised depth outside the clear rect is 1.0 (cleared surface).
        CHECK(pgraph.depthPixel(0, 0) == 1.0F);

        // Depth-only clear with a mid-range depth (24-bit fixed).
        pgraph.processMethod(kNv097SetZStencilClearValue, 0x80000000U, memory);
        pgraph.clear(kNv097ClearSurfaceZ);
        CHECK(pgraph.stats().clearCalls == 2U);
        CHECK(std::fabs(pgraph.depthPixel(12, 22) - (0x800000U / 16777215.0F)) < 1e-6F);
        CHECK(pgraph.colorPixel(10, 20) == 0xFF123456U);  // colour untouched by Z-only clear

        // Per-channel colour clear: only R enabled.
        pgraph.processMethod(kNv097SetColorClearValue, 0x00AABBCCU, memory);
        pgraph.clear(kNv097ClearSurfaceR);
        CHECK(pgraph.colorPixel(10, 20) == 0xFFAA3456U);
        CHECK(std::fabs(pgraph.depthPixel(10, 20) - (0x800000U / 16777215.0F)) < 1e-6F);
        pgraph.clear(kNv097ClearSurfaceG | kNv097ClearSurfaceB | kNv097ClearSurfaceA);
        CHECK(pgraph.colorPixel(10, 20) == 0xFFAABBCCU);

        // Clear rect is clamped to the 640x480 surface (4095 -> 639/479).
        pgraph.processMethod(kNv097SetColorClearValue, 0x00FFFFFFU, memory);
        pgraph.processMethod(kNv097SetClearRectHorizontal, 630U | (4095U << 16), memory);
        pgraph.processMethod(kNv097SetClearRectVertical, 470U | (4095U << 16), memory);
        pgraph.clear(kNv097ClearSurfaceR | kNv097ClearSurfaceG | kNv097ClearSurfaceB);
        CHECK(pgraph.colorPixel(639, 479) == 0xFFFFFFFFU);
        CHECK(pgraph.colorPixel(630, 470) == 0xFFFFFFFFU);
        CHECK(pgraph.colorPixel(629, 470) == 0xFF000000U);

        // Inverted clear rect clears nothing (no crash), still counts as a clear.
        const std::uint32_t before = pgraph.colorPixel(635, 475);
        pgraph.processMethod(kNv097SetClearRectHorizontal, 50U | (40U << 16), memory);
        pgraph.processMethod(kNv097SetClearRectVertical, 50U | (40U << 16), memory);
        const std::uint64_t clearsBefore = pgraph.stats().clearCalls;
        pgraph.clear(kNv097ClearSurfaceR | kNv097ClearSurfaceG | kNv097ClearSurfaceB);
        CHECK(pgraph.stats().clearCalls == clearsBefore + 1U);
        CHECK(pgraph.colorPixel(635, 475) == before);

        // Z16 and Z32 float depth formats.
        pgraph.processMethod(kNv097SetSurfaceFormat,
                             kNv097SurfaceFormatColorA8R8G8B8 | (kNv097SurfaceFormatZetaZ16 << 4), memory);
        CHECK(pgraph.zetaFormat() == PgraphZetaFormat::Z16);
        pgraph.processMethod(kNv097SetClearRectHorizontal, 0U | (639U << 16), memory);
        pgraph.processMethod(kNv097SetClearRectVertical, 0U | (479U << 16), memory);
        pgraph.processMethod(kNv097SetZStencilClearValue, 0x00008000U, memory);
        pgraph.clear(kNv097ClearSurfaceZ);
        CHECK(std::fabs(pgraph.depthPixel(100, 100) - (32768.0F / 65535.0F)) < 1e-5F);

        pgraph.processMethod(kNv097SetSurfaceFormat,
                             kNv097SurfaceFormatColorA8R8G8B8 | (kNv097SurfaceFormatZetaZ24S8 << 4), memory);
        pgraph.processMethod(kNv097SetControl0, kNv097Control0ZFormat, memory);
        CHECK(pgraph.control0() == kNv097Control0ZFormat);
        CHECK(pgraph.zetaFormat() == PgraphZetaFormat::Z32Float);
        pgraph.processMethod(kNv097SetZStencilClearValue, f32Bits(0.25F), memory);
        pgraph.clear(kNv097ClearSurfaceZ);
        CHECK(pgraph.depthPixel(100, 100) == 0.25F);

        // Unimplemented methods and registers are accepted and ignored/recorded.
        pgraph.processMethod(kNv097SetShadeMode, 0x1D00U, memory);
        CHECK(pgraph.shadeMode() == 0x1D00U);
        pgraph.processMethod(kNv097SetDepthFunc, 0x123U, memory);  // invalid -> ignored
        CHECK(pgraph.depthFunc() == PgraphDepthFunc::Lequal);
        pgraph.processMethod(kNv097SetDepthFunc, 0x0201U, memory);
        CHECK(pgraph.depthFunc() == PgraphDepthFunc::Less);
        pgraph.processMethod(kNv097SetDepthFunc, 0x0207U, memory);
        CHECK(pgraph.depthFunc() == PgraphDepthFunc::Always);
        pgraph.processMethod(kNv097SetDepthFunc, 0x0203U, memory);
        pgraph.processMethod(kNv097SetDepthTestEnable, 1U, memory);
        CHECK(pgraph.depthTestEnabled());
        pgraph.processMethod(kNv097SetDepthMask, 0U, memory);
        CHECK(!pgraph.depthMask());
        pgraph.processMethod(0x0E00U, 0xDEADBEEFU, memory);  // unknown method ignored
        pgraph.processMethod(kNv097SetObject, 0U, memory);
        pgraph.processMethod(kNv097WaitForIdle, 0U, memory);
        pgraph.processMethod(kNv097SetSurfacePitch, 0xDEADBEEFU, memory);
        pgraph.processMethod(kNv097SetSurfaceColorOffset, 0xF1234567U, memory);
        pgraph.processMethod(kNv097SetSurfaceZetaOffset, 0x01234567U, memory);
        CHECK(pgraph.surfacePitch() == 0xDEADBEEFU);
        CHECK(pgraph.surfaceColorOffset() == 0x01234567U);
        CHECK(pgraph.surfaceZetaOffset() == 0x01234567U);

        // reset() restores power-on defaults.
        pgraph.reset();
        CHECK(!pgraph.hasFrame());
        CHECK(!pgraph.dirty());
        CHECK(pgraph.surfaceFormat() == 0x00000128U);
        CHECK(pgraph.colorClearValue() == 0U);
        CHECK(pgraph.control0() == 0U);
        CHECK(pgraph.stats().clearCalls == 0U);
        CHECK(pgraph.clipX1() == 640U && pgraph.clipY1() == 480U);
    }
}

void testPgraphRasterizerTrianglesAndQuads() {
    const std::array<float, 3> red{1.0F, 0.0F, 0.0F};
    const std::array<float, 3> green{0.0F, 1.0F, 0.0F};
    const std::array<float, 3> blue{0.0F, 0.0F, 1.0F};
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph pgraph(static_cast<std::size_t>(kGuestRamSize));
        pgraph.processMethod(kNv097SetColorClearValue, 0x00000000U, memory);
        pgraph.clear(kNv097ClearSurfaceR | kNv097ClearSurfaceG | kNv097ClearSurfaceB);
        // Direct triangle: A(20,100) red, B(100,20) green, C(180,100) blue.
        const PgraphVertex a{20.0F, 100.0F, 0.5F, 1.0F, 1.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex b{100.0F, 20.0F, 0.5F, 1.0F, 0.0F, 1.0F, 0.0F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex c{180.0F, 100.0F, 0.5F, 1.0F, 0.0F, 0.0F, 1.0F, 1.0F, 0.0F, 0.0F};
        pgraph.drawTriangle(a, b, c);
        CHECK(pgraph.stats().triangles == 1U);

        double l0 = 0.0;
        double l1 = 0.0;
        double l2 = 0.0;
        // Interior near the red vertex.
        pgraphBarycentric(20, 100, 100, 20, 180, 100, 25.5, 98.5, l0, l1, l2);
        CHECK(pgraph.colorPixel(25, 98) == pgraphInterpColor(l0, l1, l2, red, green, blue));
        // Interior centre.
        pgraphBarycentric(20, 100, 100, 20, 180, 100, 100.5, 70.5, l0, l1, l2);
        CHECK(pgraph.colorPixel(100, 70) == pgraphInterpColor(l0, l1, l2, red, green, blue));
        // Interior near the blue vertex.
        pgraphBarycentric(20, 100, 100, 20, 180, 100, 174.5, 98.5, l0, l1, l2);
        CHECK(pgraph.colorPixel(174, 98) == pgraphInterpColor(l0, l1, l2, red, green, blue));
        // Interior near the green apex.
        pgraphBarycentric(20, 100, 100, 20, 180, 100, 100.5, 25.5, l0, l1, l2);
        CHECK(pgraph.colorPixel(100, 25) == pgraphInterpColor(l0, l1, l2, red, green, blue));
        // Outside the triangle stays cleared (opaque black).
        CHECK(pgraph.colorPixel(10, 10) == 0xFF000000U);
        CHECK(pgraph.colorPixel(170, 30) == 0xFF000000U);
        CHECK(pgraph.colorPixel(5, 98) == 0xFF000000U);

        // Degenerate triangle draws nothing.
        const PgraphVertex d{50.0F, 50.0F, 0.5F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F, 0.0F};
        pgraph.drawTriangle(d, d, d);
        CHECK(pgraph.colorPixel(50, 50) == 0xFF000000U);

        // Perspective-correct interpolation (w != 1): weights scale by 1/w.
        pgraph.clear(kNv097ClearSurfaceR | kNv097ClearSurfaceG | kNv097ClearSurfaceB);
        const PgraphVertex pa{100.0F, 100.0F, 0.5F, 1.0F, 1.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex pb{300.0F, 100.0F, 0.5F, 2.0F, 0.0F, 0.0F, 1.0F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex pc{200.0F, 300.0F, 0.5F, 1.0F, 0.0F, 1.0F, 0.0F, 1.0F, 0.0F, 0.0F};
        pgraph.drawTriangle(pa, pb, pc);
        pgraphBarycentric(100, 100, 300, 100, 200, 300, 200.5, 160.5, l0, l1, l2);
        const double sum = l0 / 1.0 + l1 / 2.0 + l2 / 1.0;
        const std::uint32_t expectedPerspective = pgraphInterpColor(
            (l0 / 1.0) / sum, (l1 / 2.0) / sum, (l2 / 1.0) / sum, red, blue, green);
        const std::uint32_t linearColor = pgraphInterpColor(l0, l1, l2, red, blue, green);
        CHECK(pgraph.colorPixel(200, 160) == expectedPerspective);
        CHECK(expectedPerspective != linearColor);  // w really changed the weights

        // Clip rectangle: only x 0..127 and y 0..63 are drawable.
        pgraph.clear(kNv097ClearSurfaceR | kNv097ClearSurfaceG | kNv097ClearSurfaceB);
        pgraph.processMethod(kNv097SetSurfaceClipHorizontal, 0U | (128U << 16), memory);
        pgraph.processMethod(kNv097SetSurfaceClipVertical, 0U | (64U << 16), memory);
        CHECK(pgraph.surfaceClipHorizontal() == (128U << 16));
        CHECK(pgraph.clipX1() == 128U && pgraph.clipY1() == 64U);
        const PgraphVertex q0{0.0F, 0.0F, 0.5F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex q1{639.0F, 0.0F, 0.5F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex q2{0.0F, 479.0F, 0.5F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F, 0.0F};
        pgraph.drawTriangle(q0, q1, q2);
        CHECK(pgraph.colorPixel(10, 10) == 0xFFFFFFFFU);
        CHECK(pgraph.colorPixel(127, 63) == 0xFFFFFFFFU);
        CHECK(pgraph.colorPixel(128, 10) == 0xFF000000U);  // clipped
        CHECK(pgraph.colorPixel(10, 64) == 0xFF000000U);   // clipped
        // Clip offset: x 10..19, y 10..19.
        pgraph.processMethod(kNv097SetSurfaceClipHorizontal, 10U | (10U << 16), memory);
        pgraph.processMethod(kNv097SetSurfaceClipVertical, 10U | (10U << 16), memory);
        pgraph.clear(kNv097ClearSurfaceR | kNv097ClearSurfaceG | kNv097ClearSurfaceB);
        pgraph.drawTriangle(q0, q1, q2);
        CHECK(pgraph.colorPixel(10, 10) == 0xFFFFFFFFU);
        CHECK(pgraph.colorPixel(9, 10) == 0xFF000000U);
        CHECK(pgraph.colorPixel(20, 10) == 0xFF000000U);
        CHECK(pgraph.colorPixel(10, 20) == 0xFF000000U);
    }

    // Primitive assembly through real NV097 pushbuffer packets (QUADS + TRIANGLES +
    // TRIANGLE_STRIP + LINES + POINTS).
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph pgraph(static_cast<std::size_t>(kGuestRamSize));
        std::vector<std::uint32_t> words;
        appendMethod(words, kNv097SetColorClearValue, 0x00000000U);
        appendMethod(words, kNv097SetClearRectHorizontal, 0U | (639U << 16));
        appendMethod(words, kNv097SetClearRectVertical, 0U | (479U << 16));
        appendMethod(words, kNv097ClearSurface, 0xF0U);
        appendMethod(words, kNv097SetDepthTestEnable, 0U);

        // QUADS: 40..120 x 40..120 flat CAIRNX green (two triangles).
        const float gr = 0x22 / 255.0F;
        const float gg = 0xC5 / 255.0F;
        const float gb = 0x5E / 255.0F;
        appendMethod(words, kNv097SetBeginEnd, 8U);
        appendPgraphVertex(words, 40.0F, 40.0F, 0.5F, gr, gg, gb);
        appendPgraphVertex(words, 120.0F, 40.0F, 0.5F, gr, gg, gb);
        appendPgraphVertex(words, 120.0F, 120.0F, 0.5F, gr, gg, gb);
        appendPgraphVertex(words, 40.0F, 120.0F, 0.5F, gr, gg, gb);
        appendMethod(words, kNv097SetBeginEnd, 0U);

        // TRIANGLES: 200..280 x 40..120 flat red.
        appendMethod(words, kNv097SetBeginEnd, 5U);
        appendPgraphVertex(words, 200.0F, 40.0F, 0.5F, 1.0F, 0.0F, 0.0F);
        appendPgraphVertex(words, 240.0F, 120.0F, 0.5F, 1.0F, 0.0F, 0.0F);
        appendPgraphVertex(words, 280.0F, 40.0F, 0.5F, 1.0F, 0.0F, 0.0F);
        appendMethod(words, kNv097SetBeginEnd, 0U);

        // TRIANGLE_STRIP: 4 vertices -> 2 triangles covering 320..400 x 40..120 blue.
        appendMethod(words, kNv097SetBeginEnd, 6U);
        appendPgraphVertex(words, 320.0F, 40.0F, 0.5F, 0.0F, 0.0F, 1.0F);
        appendPgraphVertex(words, 320.0F, 120.0F, 0.5F, 0.0F, 0.0F, 1.0F);
        appendPgraphVertex(words, 400.0F, 40.0F, 0.5F, 0.0F, 0.0F, 1.0F);
        appendPgraphVertex(words, 400.0F, 120.0F, 0.5F, 0.0F, 0.0F, 1.0F);
        appendMethod(words, kNv097SetBeginEnd, 0U);

        // LINES: horizontal yellow line y=200 from x=40..200.
        appendMethod(words, kNv097SetBeginEnd, 2U);
        appendPgraphVertex(words, 40.0F, 200.0F, 0.5F, 1.0F, 1.0F, 0.0F);
        appendPgraphVertex(words, 200.0F, 200.0F, 0.5F, 1.0F, 1.0F, 0.0F);
        appendMethod(words, kNv097SetBeginEnd, 0U);

        // POINTS: single magenta point at (300, 200).
        appendMethod(words, kNv097SetBeginEnd, 1U);
        appendPgraphVertex(words, 300.0F, 200.0F, 0.5F, 1.0F, 0.0F, 1.0F);
        appendMethod(words, kNv097SetBeginEnd, 0U);

        // TEXTURE SWIZZLE-less: a non-increasing packet is decoded too.
        words.push_back(kPfifoNonIncreasingFlag | (1U << 18) | kNv097NoOperation);
        words.push_back(0U);

        const std::uint32_t base = 0x000A0000U;
        writePgraphWords(memory, base, words);
        CHECK(pgraph.executePushBufferRange(memory, base, static_cast<std::uint32_t>(words.size())));
        CHECK(pgraph.stats().malformedCommands == 0U);
        CHECK(pgraph.stats().triangles == 5U);  // 2 quads + 1 tri + 2 strip
        CHECK(pgraph.stats().lines == 1U);
        CHECK(pgraph.stats().points == 1U);
        CHECK(pgraph.colorPixel(80, 80) == 0xFF22C55EU);
        CHECK(pgraph.colorPixel(41, 41) == 0xFF22C55EU);
        CHECK(pgraph.colorPixel(119, 119) == 0xFF22C55EU);
        CHECK(pgraph.colorPixel(30, 80) == 0xFF000000U);
        CHECK(pgraph.colorPixel(240, 60) == 0xFFFF0000U);
        CHECK(pgraph.colorPixel(240, 100) == 0xFFFF0000U);
        CHECK(pgraph.colorPixel(360, 80) == 0xFF0000FFU);
        CHECK(pgraph.colorPixel(100, 200) == 0xFFFFFF00U);
        CHECK(pgraph.colorPixel(300, 200) == 0xFFFF00FFU);
        CHECK(pgraph.colorPixel(300, 201) == 0xFF000000U);
        // Vertices outside a BEGIN/END block are ignored (stats unchanged).
        const std::uint64_t trianglesBefore = pgraph.stats().triangles;
        for (std::uint32_t part = 0; part < 4U; ++part) {
            pgraph.processMethod(kNv097SetVertexData4F_M + part * 4U,
                                 part == 0U ? f32Bits(500.0F)
                                            : (part == 1U ? f32Bits(300.0F) : f32Bits(1.0F)),
                                 memory);
        }
        CHECK(pgraph.stats().triangles == trianglesBefore);
        // Surface clip defaults: clip registers were not written before the draw.
        CHECK(pgraph.clipX1() == 640U && pgraph.clipY1() == 480U);
    }

    // Vertex data from SET_VERTEX_DATA2F_M / SET_TEXCOORD0_2F and non-increasing
    // handling (4F data shorter than position is still assembled when pos w lands).
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph pgraph(static_cast<std::size_t>(kGuestRamSize));
        std::vector<std::uint32_t> words;
        appendMethod(words, kNv097SetColorClearValue, 0x00000000U);
        appendMethod(words, kNv097ClearSurface, 0xF0U);
        appendMethod(words, kNv097SetDepthTestEnable, 0U);
        appendMethod(words, kNv097SetBeginEnd, 5U);
        const std::array<std::array<float, 2>, 3> positions = {{{100.0F, 100.0F}, {140.0F, 100.0F}, {100.0F, 140.0F}}};
        for (const auto& p : positions) {
            appendIncPacket(words, kNv097SetTexCoord0_2F, {f32Bits(0.25F), f32Bits(0.75F)});
            appendIncPacket(words, kNv097SetVertexData4F_M + kNv2aVertexAttrDiffuse * 0x10U,
                            {f32Bits(0.0F), f32Bits(1.0F), f32Bits(1.0F), f32Bits(1.0F)});
            appendIncPacket(words, kNv097SetVertexData4F_M,
                            {f32Bits(p[0]), f32Bits(p[1]), f32Bits(0.5F), f32Bits(1.0F)});
        }
        appendMethod(words, kNv097SetBeginEnd, 0U);
        const std::uint32_t base = 0x000B0000U;
        writePgraphWords(memory, base, words);
        CHECK(pgraph.executePushBufferRange(memory, base, static_cast<std::uint32_t>(words.size())));
        CHECK(pgraph.stats().triangles == 1U);
        CHECK(pgraph.colorPixel(110, 110) == 0xFF00FFFFU);
        CHECK(pgraph.colorPixel(90, 90) == 0xFF000000U);
    }
}

void testPgraphZBuffer() {
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph pgraph(static_cast<std::size_t>(kGuestRamSize));
        // Surface: A8R8G8B8 + Z24S8 (default surface format).
        CHECK(pgraph.zetaFormat() == PgraphZetaFormat::Z24S8);
        pgraph.processMethod(kNv097SetColorClearValue, 0x00000000U, memory);
        pgraph.processMethod(kNv097SetZStencilClearValue, 0xFFFFFF00U, memory);
        pgraph.processMethod(kNv097SetClearRectHorizontal, 0U | (639U << 16), memory);
        pgraph.processMethod(kNv097SetClearRectVertical, 0U | (479U << 16), memory);
        pgraph.clear(kNv097ClearSurfaceR | kNv097ClearSurfaceG | kNv097ClearSurfaceB | kNv097ClearSurfaceZ);
        pgraph.processMethod(kNv097SetDepthTestEnable, 1U, memory);
        pgraph.processMethod(kNv097SetDepthFunc, 0x0203U, memory);  // LEQUAL
        pgraph.processMethod(kNv097SetDepthMask, 1U, memory);

        // Far (back) triangle: big red triangle at z = 0.9.
        const PgraphVertex backA{20.0F, 40.0F, 0.9F, 1.0F, 1.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex backB{380.0F, 40.0F, 0.9F, 1.0F, 1.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex backC{200.0F, 360.0F, 0.9F, 1.0F, 1.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F};
        pgraph.drawTriangle(backA, backB, backC);
        CHECK(pgraph.colorPixel(200, 200) == 0xFFFF0000U);
        CHECK(pgraph.colorPixel(60, 60) == 0xFFFF0000U);
        CHECK(std::fabs(pgraph.depthPixel(200, 200) - 0.9F) < 1e-5F);

        // Near (front) triangle drawn second at z = 0.2: green, covers the middle.
        const PgraphVertex frontA{120.0F, 100.0F, 0.2F, 1.0F, 0.0F, 1.0F, 0.0F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex frontB{280.0F, 100.0F, 0.2F, 1.0F, 0.0F, 1.0F, 0.0F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex frontC{200.0F, 260.0F, 0.2F, 1.0F, 0.0F, 1.0F, 0.0F, 1.0F, 0.0F, 0.0F};
        pgraph.drawTriangle(frontA, frontB, frontC);
        CHECK(pgraph.colorPixel(200, 160) == 0xFF00FF00U);  // front wins inside overlap
        CHECK(std::fabs(pgraph.depthPixel(200, 160) - 0.2F) < 1e-5F);
        CHECK(pgraph.colorPixel(60, 60) == 0xFFFF0000U);    // back only
        CHECK(std::fabs(pgraph.depthPixel(60, 60) - 0.9F) < 1e-5F);
        CHECK(pgraph.colorPixel(200, 320) == 0xFFFF0000U);  // back below the front triangle

        // A third triangle at z = 0.5 drawn last: loses to the front (0.2) in the
        // overlap but beats the far one (0.9) where only the back was drawn.
        const PgraphVertex midA{60.0F, 80.0F, 0.5F, 1.0F, 0.0F, 0.0F, 1.0F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex midB{320.0F, 80.0F, 0.5F, 1.0F, 0.0F, 0.0F, 1.0F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex midC{200.0F, 240.0F, 0.5F, 1.0F, 0.0F, 0.0F, 1.0F, 1.0F, 0.0F, 0.0F};
        pgraph.drawTriangle(midA, midB, midC);
        CHECK(pgraph.colorPixel(200, 160) == 0xFF00FF00U);  // z 0.5 > 0.2 rejected
        CHECK(std::fabs(pgraph.depthPixel(200, 160) - 0.2F) < 1e-5F);
        CHECK(pgraph.colorPixel(120, 120) == 0xFF0000FFU);  // z 0.5 < 0.9 wins over back
        CHECK(std::fabs(pgraph.depthPixel(120, 120) - 0.5F) < 1e-5F);

        // Depth functions: Less rejects equal depth, Lequal accepts, Always accepts.
        pgraph.processMethod(kNv097SetDepthFunc, 0x0201U, memory);  // LESS
        const PgraphVertex equalA{120.0F, 100.0F, 0.2F, 1.0F, 1.0F, 1.0F, 0.0F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex equalB{280.0F, 100.0F, 0.2F, 1.0F, 1.0F, 1.0F, 0.0F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex equalC{200.0F, 260.0F, 0.2F, 1.0F, 1.0F, 1.0F, 0.0F, 1.0F, 0.0F, 0.0F};
        pgraph.drawTriangle(equalA, equalB, equalC);
        CHECK(pgraph.colorPixel(200, 160) == 0xFF00FF00U);  // LESS: equal depth rejected
        pgraph.processMethod(kNv097SetDepthFunc, 0x0203U, memory);  // LEQUAL
        pgraph.drawTriangle(equalA, equalB, equalC);
        CHECK(pgraph.colorPixel(200, 160) == 0xFFFFFF00U);  // LEQUAL: equal depth accepted
        pgraph.processMethod(kNv097SetDepthFunc, 0x0200U, memory);  // NEVER
        pgraph.drawTriangle(frontA, frontB, frontC);
        CHECK(pgraph.colorPixel(200, 160) == 0xFFFFFF00U);  // NEVER: always rejected
        pgraph.processMethod(kNv097SetDepthFunc, 0x0207U, memory);  // ALWAYS
        pgraph.drawTriangle(frontA, frontB, frontC);
        CHECK(pgraph.colorPixel(200, 160) == 0xFF00FF00U);  // ALWAYS: accepted
        pgraph.processMethod(kNv097SetDepthFunc, 0x0204U, memory);  // GREATER
        pgraph.drawTriangle(equalA, equalB, equalC);        // equal -> rejected
        CHECK(pgraph.colorPixel(200, 160) == 0xFF00FF00U);
        pgraph.processMethod(kNv097SetDepthFunc, 0x0203U, memory);

        // Depth mask off: colour passes the test but depth is not updated.
        pgraph.processMethod(kNv097SetDepthMask, 0U, memory);
        const PgraphVertex nearA{120.0F, 100.0F, 0.05F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex nearB{280.0F, 100.0F, 0.05F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex nearC{200.0F, 260.0F, 0.05F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F, 0.0F};
        pgraph.drawTriangle(nearA, nearB, nearC);
        CHECK(pgraph.colorPixel(200, 160) == 0xFFFFFFFFU);
        CHECK(std::fabs(pgraph.depthPixel(200, 160) - 0.2F) < 1e-5F);  // depth unchanged
        pgraph.processMethod(kNv097SetDepthMask, 1U, memory);

        // Depth test disabled: a far triangle overdraws without updating depth.
        pgraph.processMethod(kNv097SetDepthTestEnable, 0U, memory);
        pgraph.drawTriangle(backA, backB, backC);
        CHECK(pgraph.colorPixel(200, 160) == 0xFFFF0000U);
        CHECK(std::fabs(pgraph.depthPixel(200, 160) - 0.2F) < 1e-5F);
    }

    // Z16 quantisation and Z32 float depth.
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph pgraph(static_cast<std::size_t>(kGuestRamSize));
        pgraph.processMethod(kNv097SetSurfaceFormat,
                             kNv097SurfaceFormatColorA8R8G8B8 | (kNv097SurfaceFormatZetaZ16 << 4), memory);
        pgraph.processMethod(kNv097SetZStencilClearValue, 0x0000FFFFU, memory);
        pgraph.clear(kNv097ClearSurfaceR | kNv097ClearSurfaceG | kNv097ClearSurfaceB | kNv097ClearSurfaceZ);
        pgraph.processMethod(kNv097SetDepthTestEnable, 1U, memory);
        pgraph.processMethod(kNv097SetDepthFunc, 0x0201U, memory);  // LESS
        const PgraphVertex a{100.0F, 100.0F, 0.3F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex b{200.0F, 100.0F, 0.3F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex c{150.0F, 200.0F, 0.3F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F, 0.0F};
        pgraph.drawTriangle(a, b, c);
        const float expected16 = std::floor(0.3F * 65535.0F + 0.5F) / 65535.0F;
        CHECK(std::fabs(pgraph.depthPixel(150, 130) - expected16) < 1e-7F);
        // A slightly nearer 16-bit step wins; the same step again loses (LESS).
        pgraph.drawTriangle(a, b, c);
        CHECK(pgraph.colorPixel(150, 130) == 0xFFFFFFFFU);

        pgraph.processMethod(kNv097SetSurfaceFormat,
                             kNv097SurfaceFormatColorA8R8G8B8 | (kNv097SurfaceFormatZetaZ24S8 << 4), memory);
        pgraph.processMethod(kNv097SetControl0, kNv097Control0ZFormat, memory);
        pgraph.processMethod(kNv097SetZStencilClearValue, f32Bits(1.0F), memory);
        pgraph.clear(kNv097ClearSurfaceZ);
        const PgraphVertex fa{100.0F, 100.0F, 0.3333333F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex fb{200.0F, 100.0F, 0.3333333F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex fc{150.0F, 200.0F, 0.3333333F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F, 0.0F};
        pgraph.drawTriangle(fa, fb, fc);
        CHECK(pgraph.depthPixel(150, 130) == 0.3333333F);  // 32-bit float: no quantisation
    }
}

void testPgraphTextureAndSwizzle() {
    // Morton / Z-order index: 2x2 and 4x4 (classic Z curve) + bijection checks.
    CHECK(Nv2aPgraph::mortonIndex2D(0, 0, 2, 2) == 0U);
    CHECK(Nv2aPgraph::mortonIndex2D(1, 0, 2, 2) == 1U);
    CHECK(Nv2aPgraph::mortonIndex2D(0, 1, 2, 2) == 2U);
    CHECK(Nv2aPgraph::mortonIndex2D(1, 1, 2, 2) == 3U);
    {
        const std::array<std::uint32_t, 16> expected4x4 = {
            0, 1, 4, 5,       // y = 0
            2, 3, 6, 7,       // y = 1
            8, 9, 12, 13,     // y = 2
            10, 11, 14, 15,   // y = 3
        };
        std::array<bool, 16> seen{};
        for (std::uint32_t y = 0; y < 4; ++y) {
            for (std::uint32_t x = 0; x < 4; ++x) {
                const std::uint32_t index = Nv2aPgraph::mortonIndex2D(x, y, 4, 4);
                CHECK(index == expected4x4[y * 4 + x]);
                CHECK(index < 16U);
                CHECK(!seen[index]);
                seen[index] = true;
            }
        }
        // 8x2 non-square: all 16 indices are a bijection over 0..15.
        std::array<bool, 16> seenWide{};
        for (std::uint32_t y = 0; y < 2; ++y) {
            for (std::uint32_t x = 0; x < 8; ++x) {
                const std::uint32_t index = Nv2aPgraph::mortonIndex2D(x, y, 8, 2);
                CHECK(index < 16U);
                CHECK(!seenWide[index]);
                seenWide[index] = true;
            }
        }
        CHECK(Nv2aPgraph::mortonIndex2D(7, 1, 8, 2) == 15U);
    }

    // Linear ARGB8888 2x2 texture, NEAREST + BILINEAR sampling, texture multiply.
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph pgraph(static_cast<std::size_t>(kGuestRamSize));
        const std::uint32_t texBase = 0x00100000U;
        CHECK(putGuest32(memory, texBase + 0U, 0xFFFF0000U));  // (0,0) red
        CHECK(putGuest32(memory, texBase + 4U, 0xFF00FF00U));  // (1,0) green
        CHECK(putGuest32(memory, texBase + 8U, 0xFF0000FFU));  // (0,1) blue
        CHECK(putGuest32(memory, texBase + 12U, 0xFFFFFFFFU)); // (1,1) white

        pgraph.processMethod(kNv097SetTextureOffset, texBase, memory);
        pgraph.processMethod(kNv097SetTextureFormat, kNv097TextureColorLuImageA8R8G8B8 << 8, memory);
        pgraph.processMethod(kNv097SetTextureControl0, kNv097TextureControl0Enable, memory);
        pgraph.processMethod(kNv097SetTextureControl1, 0U, memory);
        pgraph.processMethod(kNv097SetTextureAddress, 1U, memory);
        pgraph.processMethod(kNv097SetTextureFilter, 0U, memory);  // NEAREST
        pgraph.processMethod(kNv097SetTextureImageRect, (2U << 16) | 2U, memory);
        CHECK(pgraph.textureEnabled());
        CHECK(pgraph.textureOffset() == texBase);
        CHECK(pgraph.textureFormat() == (kNv097TextureColorLuImageA8R8G8B8 << 8));
        CHECK(pgraph.textureWidth() == 2U && pgraph.textureHeight() == 2U);
        CHECK(!pgraph.textureBilinear());

        // Quad covering 0..200 x 0..200 with white vertices and uv 0..1.
        const PgraphVertex a{0.0F, 0.0F, 0.5F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex b{200.0F, 0.0F, 0.5F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F};
        const PgraphVertex c{200.0F, 200.0F, 0.5F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F};
        const PgraphVertex d{0.0F, 200.0F, 0.5F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F, 1.0F};
        pgraph.drawTriangle(a, b, c, &memory);
        pgraph.drawTriangle(a, c, d, &memory);
        CHECK(pgraph.colorPixel(50, 50) == 0xFFFF0000U);   // texel (0,0)
        CHECK(pgraph.colorPixel(150, 50) == 0xFF00FF00U);  // texel (1,0)
        CHECK(pgraph.colorPixel(50, 150) == 0xFF0000FFU);  // texel (0,1)
        CHECK(pgraph.colorPixel(150, 150) == 0xFFFFFFFFU); // texel (1,1)

        // Bilinear: at the texel corner (u=v=0.5) all four blend to mid grey.
        pgraph.processMethod(kNv097SetTextureFilter, (0x1U << 24) | (0x1U << 16), memory);
        CHECK(pgraph.textureBilinear());
        pgraph.clear(kNv097ClearSurfaceR | kNv097ClearSurfaceG | kNv097ClearSurfaceB);
        // Small quad whose centre pixel (100,100) has u=v=0.5.
        const PgraphVertex ba{60.0F, 60.0F, 0.5F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex bb{140.0F, 60.0F, 0.5F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F};
        const PgraphVertex bc{140.0F, 140.0F, 0.5F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F};
        const PgraphVertex bd{60.0F, 140.0F, 0.5F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F, 1.0F};
        pgraph.drawTriangle(ba, bb, bc, &memory);
        pgraph.drawTriangle(ba, bc, bd, &memory);
        const std::uint32_t blended = pgraph.colorPixel(100, 100);
        CHECK(((blended >> 16) & 0xFFU) >= 126U && ((blended >> 16) & 0xFFU) <= 130U);
        CHECK(((blended >> 8) & 0xFFU) >= 126U && ((blended >> 8) & 0xFFU) <= 130U);
        CHECK((blended & 0xFFU) >= 126U && (blended & 0xFFU) <= 130U);

        // Texture multiply: grey vertex colour 0.5 halves a white texel.
        pgraph.processMethod(kNv097SetTextureFilter, 0U, memory);  // back to NEAREST
        pgraph.clear(kNv097ClearSurfaceR | kNv097ClearSurfaceG | kNv097ClearSurfaceB);
        const PgraphVertex ma{40.0F, 40.0F, 0.5F, 1.0F, 0.5F, 1.0F, 0.5F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex mb{120.0F, 40.0F, 0.5F, 1.0F, 0.5F, 1.0F, 0.5F, 1.0F, 1.0F, 0.0F};
        const PgraphVertex mc{120.0F, 120.0F, 0.5F, 1.0F, 0.5F, 1.0F, 0.5F, 1.0F, 1.0F, 1.0F};
        pgraph.drawTriangle(ma, mb, mc, &memory);
        // Top-right half of this quad samples the white texel (1,1).
        CHECK(pgraph.colorPixel(110, 100) == 0xFF80FF80U);

        // Texture disabled: vertex colour wins even with uv set.
        pgraph.processMethod(kNv097SetTextureControl0, 0U, memory);
        CHECK(!pgraph.textureEnabled());
        pgraph.clear(kNv097ClearSurfaceR | kNv097ClearSurfaceG | kNv097ClearSurfaceB);
        pgraph.drawTriangle(a, b, c, &memory);
        CHECK(pgraph.colorPixel(150, 150) == 0xFFFFFFFFU);

        // Out-of-range texture offset / unsupported format fall back to vertex colour.
        pgraph.processMethod(kNv097SetTextureControl0, kNv097TextureControl0Enable, memory);
        pgraph.processMethod(kNv097SetTextureOffset, 0x03FFFFC0U, memory);
        pgraph.processMethod(kNv097SetTextureImageRect, (8U << 16) | 8U, memory);  // 256 B past 64 MiB
        pgraph.drawTriangle(ma, mb, mc, &memory);
        CHECK(pgraph.colorPixel(70, 60) == 0xFF80FF80U);  // vertex colour (r=0.5, g=1, b=0.5)
    }

    // Z-order swizzled 4x4 ARGB8888 texture (SZ_A8R8G8B8): the renderer must
    // unswizzle through mortonIndex2D to fetch the right texel.
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph pgraph(static_cast<std::size_t>(kGuestRamSize));
        const std::uint32_t texBase = 0x00200000U;
        for (std::uint32_t y = 0; y < 4; ++y) {
            for (std::uint32_t x = 0; x < 4; ++x) {
                const std::uint32_t color = 0xFF000000U | (x << 4) | y;
                const std::uint32_t index = Nv2aPgraph::mortonIndex2D(x, y, 4, 4);
                CHECK(putGuest32(memory, texBase + index * 4U, color));
            }
        }
        pgraph.processMethod(kNv097SetTextureOffset, texBase, memory);
        pgraph.processMethod(kNv097SetTextureFormat,
                             (kNv097TextureColorSzA8R8G8B8 << 8) | (2U << 4), memory);
        pgraph.processMethod(kNv097SetTextureControl0, kNv097TextureControl0Enable, memory);
        pgraph.processMethod(kNv097SetTextureFilter, 0U, memory);
        pgraph.processMethod(kNv097SetTextureImageRect, (4U << 16) | 4U, memory);
        // Quad 0..160 x 0..160 (40 px per texel), white vertices, uv 0..1.
        const PgraphVertex q0{0.0F, 0.0F, 0.5F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex q1{160.0F, 0.0F, 0.5F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F};
        const PgraphVertex q2{160.0F, 160.0F, 0.5F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F};
        const PgraphVertex q3{0.0F, 160.0F, 0.5F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F, 1.0F};
        pgraph.drawTriangle(q0, q1, q2, &memory);
        pgraph.drawTriangle(q0, q2, q3, &memory);
        CHECK(pgraph.colorPixel(20, 20) == (0xFF000000U | (0U << 4) | 0U));
        CHECK(pgraph.colorPixel(100, 60) == (0xFF000000U | (2U << 4) | 1U));   // texel (2,1)
        CHECK(pgraph.colorPixel(20, 140) == (0xFF000000U | (0U << 4) | 3U));   // texel (0,3)
        CHECK(pgraph.colorPixel(140, 20) == (0xFF000000U | (3U << 4) | 0U));   // texel (3,0)
        CHECK(pgraph.colorPixel(140, 140) == (0xFF000000U | (3U << 4) | 3U));  // texel (3,3)
        // Non-power-of-two swizzled texture is rejected (falls back to vertex colour).
        pgraph.processMethod(kNv097SetTextureImageRect, (3U << 16) | 2U, memory);
        pgraph.clear(kNv097ClearSurfaceR | kNv097ClearSurfaceG | kNv097ClearSurfaceB);
        const PgraphVertex r0{0.0F, 0.0F, 0.5F, 1.0F, 1.0F, 0.5F, 0.25F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex r1{40.0F, 0.0F, 0.5F, 1.0F, 1.0F, 0.5F, 0.25F, 1.0F, 1.0F, 0.0F};
        const PgraphVertex r2{40.0F, 40.0F, 0.5F, 1.0F, 1.0F, 0.5F, 0.25F, 1.0F, 1.0F, 1.0F};
        pgraph.drawTriangle(r0, r1, r2, &memory);
        CHECK(pgraph.colorPixel(25, 20) == 0xFFFF8040U);  // vertex colour (r=1, g=0.502, b=0.251)
    }

    // Linear RGB565 (LU_IMAGE_R5G6B5) texture expansion.
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph pgraph(static_cast<std::size_t>(kGuestRamSize));
        const std::uint32_t texBase = 0x00300000U;
        const std::array<std::uint16_t, 4> texels = {0xF800U, 0x07E0U, 0x001FU, 0xFFFFU};
        for (std::size_t i = 0; i < texels.size(); ++i) {
            std::array<std::byte, 2> raw{};
            raw[0] = static_cast<std::byte>(texels[i] & 0xFFU);
            raw[1] = static_cast<std::byte>((texels[i] >> 8) & 0xFFU);
            CHECK(memory.write(texBase + static_cast<std::uint32_t>(i * 2U),
                               std::span<const std::byte>(raw.data(), raw.size())));
        }
        pgraph.processMethod(kNv097SetTextureOffset, texBase, memory);
        pgraph.processMethod(kNv097SetTextureFormat, kNv097TextureColorLuImageR5G6B5 << 8, memory);
        pgraph.processMethod(kNv097SetTextureControl0, kNv097TextureControl0Enable, memory);
        pgraph.processMethod(kNv097SetTextureFilter, 0U, memory);
        pgraph.processMethod(kNv097SetTextureImageRect, (2U << 16) | 2U, memory);
        const PgraphVertex a{0.0F, 0.0F, 0.5F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F, 0.0F};
        const PgraphVertex b{200.0F, 0.0F, 0.5F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F};
        const PgraphVertex c{200.0F, 200.0F, 0.5F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F};
        const PgraphVertex d{0.0F, 200.0F, 0.5F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F, 1.0F};
        pgraph.drawTriangle(a, b, c, &memory);
        pgraph.drawTriangle(a, c, d, &memory);
        CHECK(pgraph.colorPixel(50, 50) == 0xFFFF0000U);
        CHECK(pgraph.colorPixel(150, 50) == 0xFF00FF00U);
        CHECK(pgraph.colorPixel(50, 150) == 0xFF0000FFU);
        CHECK(pgraph.colorPixel(150, 150) == 0xFFFFFFFFU);
    }
}

void testSessionNv2aPgraphPushBuffer() {
    // Guest x86 code stages a real pushbuffer in guest RAM and kicks the CAIRNX
    // NV2A registers (0xFD700010/14/18). The pushbuffer runs only at render
    // time when syncFramebuffer() is called.
    std::vector<std::uint32_t> words;
    appendMethod(words, kNv097SetSurfaceFormat,
                 kNv097SurfaceFormatColorA8R8G8B8 | (kNv097SurfaceFormatZetaZ24S8 << 4) |
                     (0x1U << 8) | (10U << 16) | (9U << 24));
    appendMethod(words, kNv097SetSurfaceClipHorizontal, 0U | (640U << 16));
    appendMethod(words, kNv097SetSurfaceClipVertical, 0U | (480U << 16));
    appendMethod(words, kNv097SetColorClearValue, 0x00204060U);
    appendMethod(words, kNv097SetZStencilClearValue, 0xFFFFFF00U);
    appendMethod(words, kNv097SetClearRectHorizontal, 0U | (639U << 16));
    appendMethod(words, kNv097SetClearRectVertical, 0U | (479U << 16));
    appendMethod(words, kNv097ClearSurface, 0xF1U);
    appendMethod(words, kNv097SetDepthTestEnable, 1U);
    appendMethod(words, kNv097SetDepthFunc, 0x0203U);
    appendMethod(words, kNv097SetDepthMask, 1U);

    // Far red triangle z=0.8 (100..500 x 100..340), near green z=0.2 (200..360 x 120..300).
    appendMethod(words, kNv097SetBeginEnd, 5U);
    appendPgraphVertex(words, 100.0F, 340.0F, 0.8F, 1.0F, 0.0F, 0.0F);
    appendPgraphVertex(words, 300.0F, 100.0F, 0.8F, 1.0F, 0.0F, 0.0F);
    appendPgraphVertex(words, 500.0F, 340.0F, 0.8F, 1.0F, 0.0F, 0.0F);
    appendMethod(words, kNv097SetBeginEnd, 0U);
    appendMethod(words, kNv097SetBeginEnd, 5U);
    appendPgraphVertex(words, 200.0F, 300.0F, 0.2F, 0.0F, 1.0F, 0.0F);
    appendPgraphVertex(words, 280.0F, 120.0F, 0.2F, 0.0F, 1.0F, 0.0F);
    appendPgraphVertex(words, 360.0F, 300.0F, 0.2F, 0.0F, 1.0F, 0.0F);
    appendMethod(words, kNv097SetBeginEnd, 0U);

    // QUADS flat blue 40..120 x 380..440.
    appendMethod(words, kNv097SetBeginEnd, 8U);
    appendPgraphVertex(words, 40.0F, 380.0F, 0.5F, 0.0F, 0.0F, 1.0F);
    appendPgraphVertex(words, 120.0F, 380.0F, 0.5F, 0.0F, 0.0F, 1.0F);
    appendPgraphVertex(words, 120.0F, 440.0F, 0.5F, 0.0F, 0.0F, 1.0F);
    appendPgraphVertex(words, 40.0F, 440.0F, 0.5F, 0.0F, 0.0F, 1.0F);
    appendMethod(words, kNv097SetBeginEnd, 0U);
    appendMethod(words, kNv097WaitForIdle, 0U);

    constexpr std::uint32_t kPushBufferAddress = 0x00880000U;
    CodeBuilder b;
    // Write the pushbuffer words into guest RAM (mov dword [addr], imm32).
    for (std::size_t i = 0; i < words.size(); ++i) {
        b.emitBytes({0xC7, 0x05});
        b.emit32(kPushBufferAddress + static_cast<std::uint32_t>(i * 4U));
        b.emit32(words[i]);
    }
    // Stage + kick through the NV2A MMIO aperture.
    b.emitBytes({0xC7, 0x05});
    b.emit32(kNv2aRegCairnPushBufferAddress);
    b.emit32(kPushBufferAddress);
    b.emitBytes({0xC7, 0x05});
    b.emit32(kNv2aRegCairnPushBufferLength);
    b.emit32(static_cast<std::uint32_t>(words.size()));
    b.emitBytes({0xC7, 0x05});
    b.emit32(kNv2aRegCairnPushBufferKick);
    b.emit32(1U);
    // HalReturnToFirmware(0) through kernel thunk slot 0 (ordinal 49).
    b.emitBytes({0x6A, 0x00, 0xFF, 0x15});
    b.emit32(0x12000U);
    b.emit8(0xF4);
    const std::vector<std::byte> xbeBytes = buildRunnableXbe(b.bytes, {49}, {});
    const MemoryReader reader(spanOf(xbeBytes));

    // --- live RuntimeSession ---
    {
        Framebuffer fb(640, 480);
        fb.clear(0xFF000000U);
        RuntimeSession session;
        session.attachFramebuffer(&fb);
        CHECK(!session.nv2a().enabled());  // phase-5 2D output never enabled
        CHECK(session.start(reader, "pgraph-demo.xbe"));
        CHECK(session.pgraph().pendingPushBuffers() == 0U);
        while (session.step(2000)) {
        }
        CHECK(session.result().halted);
        CHECK(session.result().exitReason == "halted");
        CHECK(session.nv2a().pushBuffersSubmitted() == 1U);
        CHECK(session.nv2a().pushBuffersRejected() == 0U);
        CHECK(session.nv2a().pushBufferAddress() == kPushBufferAddress);
        CHECK(session.nv2a().pushBufferLength() == static_cast<std::uint32_t>(words.size()));
        CHECK(session.pgraph().pendingPushBuffers() == 1U);
        CHECK(!session.pgraph().hasFrame());   // nothing decoded during step()
        CHECK(!fb.guestActive());              // step() never presents

        CHECK(session.syncFramebuffer());      // render-time decode + rasterise
        CHECK(fb.guestActive());
        CHECK(session.pgraph().pendingPushBuffers() == 0U);
        CHECK(session.pgraph().hasFrame());
        CHECK(!session.pgraph().dirty());
        const PgraphStats& stats = session.pgraph().stats();
        CHECK(stats.pushBuffersSubmitted == 1U);
        CHECK(stats.pushBuffersExecuted == 1U);
        CHECK(stats.commandsExecuted > 0U);
        CHECK(stats.commandsExecuted < words.size());  // one increment per data word
        CHECK(stats.malformedCommands == 0U);
        CHECK(stats.clearCalls == 1U);
        CHECK(stats.triangles == 4U);  // 2 triangles + QUADS(2)
        CHECK(stats.framesPresented == 1U);
        CHECK(fb.getPixel(5, 5) == 0xFF204060U);       // clear colour (alpha promoted)
        CHECK(fb.getPixel(630, 460) == 0xFF204060U);   // background
        CHECK(fb.getPixel(180, 300) == 0xFFFF0000U);   // far triangle only
        CHECK(fb.getPixel(280, 250) == 0xFF00FF00U);   // Z-test: near triangle wins
        CHECK(fb.getPixel(80, 410) == 0xFF0000FFU);    // QUADS quad
        CHECK(fb.getPixel(279, 250) == 0xFF00FF00U);
        // Depth values from the Z24S8 buffer.
        CHECK(std::fabs(session.pgraph().depthPixel(280, 250) - 0.2F) < 1e-5F);
        CHECK(std::fabs(session.pgraph().depthPixel(180, 300) - 0.8F) < 1e-5F);
        CHECK(std::fabs(session.pgraph().depthPixel(80, 410) - 0.5F) < 1e-5F);

        // Second sync keeps presenting the same 3D frame at render rate.
        CHECK(session.syncFramebuffer());
        CHECK(stats.framesPresented == 2U);
        CHECK(fb.getPixel(280, 250) == 0xFF00FF00U);

        // A second start() resets PGRAPH state and pending submissions.
        CHECK(session.start(reader, "pgraph-demo.xbe"));
        CHECK(!session.pgraph().hasFrame());
        CHECK(session.pgraph().pendingPushBuffers() == 0U);
        CHECK(session.nv2a().pushBuffersSubmitted() == 0U);
        CHECK(session.pgraph().stats().clearCalls == 0U);
    }

    // --- batch runFromReader: MMIO submission accepted (no framebuffer), halted ---
    {
        const RunResult result = runFromReader(reader, "pgraph-demo.xbe");
        CHECK(result.halted);
        CHECK(result.exitReason == "halted");
    }
}

void testNv2aPgraphMmioAndSubmission() {
    GuestMemory memory(kGuestRamSize);
    Nv2a2D nv2a(static_cast<std::size_t>(kGuestRamSize));
    Nv2aPgraph pgraph(static_cast<std::size_t>(kGuestRamSize));
    memory.attachNv2a(&nv2a);
    CHECK(nv2a.pgraph() == nullptr);
    CHECK(guestRead32(memory, kNv2aRegPfifoDmaPut) == 0U);

    // PFIFO DMA_PUT / DMA_GET are stored stubs that read back what was written.
    CHECK(putGuest32(memory, kNv2aRegPfifoDmaPut, 0x12345678U));
    CHECK(putGuest32(memory, kNv2aRegPfifoDmaGet, 0x87654320U));
    CHECK(guestRead32(memory, kNv2aRegPfifoDmaPut) == 0x12345678U);
    CHECK(guestRead32(memory, kNv2aRegPfifoDmaGet) == 0x87654320U);
    CHECK(nv2a.pfifoDmaPut() == 0x12345678U);
    CHECK(nv2a.pfifoDmaGet() == 0x87654320U);

    // Without an attached PGRAPH every kick is rejected.
    CHECK(putGuest32(memory, kNv2aRegCairnPushBufferAddress, 0x00900000U));
    CHECK(putGuest32(memory, kNv2aRegCairnPushBufferLength, 4U));
    CHECK(putGuest32(memory, kNv2aRegCairnPushBufferKick, 1U));
    CHECK(nv2a.pushBuffersRejected() == 1U);
    CHECK(nv2a.pushBuffersSubmitted() == 0U);
    CHECK(nv2a.pgraph() == nullptr);

    nv2a.attachPgraph(&pgraph);
    CHECK(nv2a.pgraph() == &pgraph);
    // 0x00900003 stages as 0x00900000 (low 2 bits masked).
    CHECK(putGuest32(memory, kNv2aRegCairnPushBufferAddress, 0x00900003U));
    CHECK(nv2a.pushBufferAddress() == 0x00900000U);
    CHECK(guestRead32(memory, kNv2aRegCairnPushBufferAddress) == 0x00900000U);
    CHECK(putGuest32(memory, kNv2aRegCairnPushBufferLength, 4U));
    CHECK(guestRead32(memory, kNv2aRegCairnPushBufferLength) == 4U);
    CHECK(nv2a.pushBufferLength() == 4U);
    CHECK(pgraph.pendingPushBuffers() == 0U);

    // Kick 0 is ignored/rejected; kick 1 submits the staged pair.
    CHECK(putGuest32(memory, kNv2aRegCairnPushBufferKick, 0U));
    CHECK(nv2a.pushBuffersRejected() == 2U);
    CHECK(putGuest32(memory, kNv2aRegCairnPushBufferKick, 1U));
    CHECK(nv2a.pushBuffersSubmitted() == 1U);
    CHECK(nv2a.pushBuffersRejected() == 2U);
    CHECK(pgraph.pendingPushBuffers() == 1U);
    CHECK(pgraph.stats().pushBuffersSubmitted == 1U);
    CHECK(guestRead32(memory, kNv2aRegCairnPushBufferKick) == 0U);  // write-only kick

    // Invalid staged values are rejected without queueing.
    CHECK(putGuest32(memory, kNv2aRegCairnPushBufferLength, 0U));
    CHECK(putGuest32(memory, kNv2aRegCairnPushBufferKick, 1U));
    CHECK(nv2a.pushBuffersRejected() == 3U);
    CHECK(putGuest32(memory, kNv2aRegCairnPushBufferLength, kNv2aPushBufferMaxWords + 1U));
    CHECK(putGuest32(memory, kNv2aRegCairnPushBufferKick, 1U));
    CHECK(nv2a.pushBuffersRejected() == 4U);
    CHECK(putGuest32(memory, kNv2aRegCairnPushBufferAddress, 0x03FFFFC0U));
    CHECK(putGuest32(memory, kNv2aRegCairnPushBufferLength, 32U));  // past 64 MiB
    CHECK(putGuest32(memory, kNv2aRegCairnPushBufferKick, 1U));
    CHECK(nv2a.pushBuffersRejected() == 5U);
    CHECK(pgraph.pendingPushBuffers() == 1U);

    // Queue holds at most kNv2aMaxPendingPushBuffers buffers.
    CHECK(putGuest32(memory, kNv2aRegCairnPushBufferAddress, 0x00900000U));
    CHECK(putGuest32(memory, kNv2aRegCairnPushBufferLength, 4U));
    for (std::size_t i = 1; i < kNv2aMaxPendingPushBuffers; ++i) {
        CHECK(putGuest32(memory, kNv2aRegCairnPushBufferKick, 1U));
    }
    CHECK(pgraph.pendingPushBuffers() == kNv2aMaxPendingPushBuffers);
    CHECK(putGuest32(memory, kNv2aRegCairnPushBufferKick, 1U));  // full
    CHECK(nv2a.pushBuffersRejected() == 6U);
    CHECK(pgraph.pendingPushBuffers() == kNv2aMaxPendingPushBuffers);

    // Executing the queued buffers: guest RAM at 0x00900000 holds a PFIFO jump
    // header (0x00010001), which is malformed for the method-0 decoder, so
    // every queued buffer fails safely and is counted; the queue is drained.
    CHECK(putGuest32(memory, 0x00900000U, 0x00010001U));
    (void)pgraph.executePending(memory);  // returns false: no buffer executed
    CHECK(pgraph.pendingPushBuffers() == 0U);
    CHECK(pgraph.stats().malformedCommands == kNv2aMaxPendingPushBuffers);
    CHECK(pgraph.stats().pushBuffersExecuted == 0U);
    CHECK(!pgraph.executePending(memory));  // nothing queued

    // reset() restores the staged registers and counters.
    nv2a.reset();
    CHECK(nv2a.pushBufferAddress() == 0U);
    CHECK(nv2a.pushBufferLength() == 0U);
    CHECK(nv2a.pushBuffersSubmitted() == 0U);
    CHECK(nv2a.pushBuffersRejected() == 0U);
    CHECK(nv2a.pfifoDmaPut() == 0U);
    CHECK(nv2a.pfifoDmaGet() == 0U);
    CHECK(nv2a.pgraph() == &pgraph);  // attachment survives reset()
}

void testStatusFrameVideoSummary() {
    Framebuffer fb;
    StatusFrameInfo info;
    info.running = true;
    info.steps = 12345;
    info.eip = 0x00011200u;
    info.eax = 0x00000037u;
    info.kernelCalls = 7;
    info.title = "Test Game";
    info.frameIndex = 42;
    XboxGamepadState idle;

    // Default settings still draw the footer summary line (non-background).
    renderStatusFrame(fb, info, idle);
    int footerLit = 0;
    for (int y = 456; y < 464; ++y) {
        for (int x = 24; x < 600; ++x) {
            if (fb.getPixel(x, y) != 0xFF0B0F1Au) {
                ++footerLit;
            }
        }
    }
    CHECK(footerLit > 50);
    const std::vector<std::uint32_t> base(fb.data(), fb.data() + fb.pixelCount());

    // Changing VideoSettings changes the header/footer summary.
    VideoSettings fancy;
    fancy.scale = ResolutionScale::FullHd;
    fancy.renderer = RendererBackend::Vulkan;
    fancy.frameSkip = FrameSkipMode::One;
    fancy.frameInterp = true;
    fancy.filter = FilterMode::Sharpen;
    fancy.widescreen = true;
    info.video = fancy;
    renderStatusFrame(fb, info, idle);
    CHECK(!std::equal(base.begin(), base.end(), fb.data()));
    bool opaque = true;
    for (std::size_t i = 0; i < fb.pixelCount(); ++i) {
        if ((fb.data()[i] >> 24) != 0xFFu) {
            opaque = false;
        }
    }
    CHECK(opaque);
    CHECK(fb.getPixel(639, 479) == 0xFF0B0F1Au);
    // Header resolution badge is drawn in accent green (0xFF3DDC97).
    bool sawGreenHeader = false;
    for (int y = 16; y < 30; ++y) {
        for (int x = 316; x < 448; ++x) {
            if (fb.getPixel(x, y) == 0xFF3DDC97u) {
                sawGreenHeader = true;
            }
        }
    }
    CHECK(sawGreenHeader);
    const std::vector<std::uint32_t> fancyFrame(fb.data(), fb.data() + fb.pixelCount());

    // Overload with explicit VideoSettings matches putting it in StatusFrameInfo.
    StatusFrameInfo plain = info;
    plain.video = VideoSettings{};
    Framebuffer overloaded;
    renderStatusFrame(overloaded, plain, idle, fancy);
    CHECK(std::equal(fancyFrame.begin(), fancyFrame.end(), overloaded.data()));

    // RunResult overload with VideoSettings draws the same summary.
    RunResult result;
    result.steps = plain.steps;
    result.eip = plain.eip;
    result.eax = plain.eax;
    result.kernelCalls = plain.kernelCalls;
    result.title = plain.title;
    result.exitReason = plain.exitReason;
    Framebuffer fromResult;
    renderStatusFrame(fromResult, result, idle, plain.frameIndex, plain.running, fancy);
    CHECK(std::equal(fancyFrame.begin(), fancyFrame.end(), fromResult.data()));

    // Every preset renders safely with widescreen on and off.
    for (int s = 0; s <= 3; ++s) {
        for (int wide = 0; wide <= 1; ++wide) {
            StatusFrameInfo loop = info;
            loop.video = videoSettingsFromInts(s, s % 3, s % 4, (s & 1) != 0, s % 3, wide != 0);
            renderStatusFrame(fb, loop, idle);
            CHECK(fb.getPixel(639, 479) == 0xFF0B0F1Au);
        }
    }
}

}  // namespace

// --- Phase-6 VFS / file I/O / timer helpers and tests ----------------------

struct XisoTreeSpec {
    std::string path;  // '/' separated relative path, e.g. "data/hello.txt"
    std::vector<std::byte> data;
};

std::string lowerString(std::string value) {
    for (char& c : value) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return value;
}

std::vector<std::byte> buildTreeXisoImage(const std::vector<XisoTreeSpec>& specs) {
    constexpr std::uint32_t kFirstTableSector = 40;
    std::vector<std::string> dirs;
    dirs.push_back("");  // root
    auto addDirPath = [&dirs](const std::string& path) {
        std::size_t pos = 0;
        while (true) {
            const std::size_t slash = path.find('/', pos);
            const std::string prefix = slash == std::string::npos ? path : path.substr(0, slash);
            if (!prefix.empty() && std::find(dirs.begin(), dirs.end(), prefix) == dirs.end()) {
                dirs.push_back(prefix);
            }
            if (slash == std::string::npos) {
                break;
            }
            pos = slash + 1;
        }
    };
    for (const XisoTreeSpec& spec : specs) {
        const std::size_t slash = spec.path.find_last_of('/');
        if (slash != std::string::npos) {
            addDirPath(spec.path.substr(0, slash));
        }
    }

    std::vector<std::uint32_t> fileSector(specs.size(), 0);
    std::uint32_t nextSector = kFirstTableSector + static_cast<std::uint32_t>(dirs.size());
    for (std::size_t i = 0; i < specs.size(); ++i) {
        fileSector[i] = nextSector;
        const std::uint32_t size = static_cast<std::uint32_t>(specs[i].data.size());
        nextSector += std::max<std::uint32_t>(1U, (size + kXisoSectorSize - 1U) / kXisoSectorSize);
    }
    std::vector<std::byte> image(static_cast<std::size_t>(nextSector) * kXisoSectorSize, std::byte{0});

    const char magic[] = "MICROSOFT*XBOX*MEDIA";
    std::memcpy(image.data() + kXisoDescriptorOffset, magic, 20);
    std::memcpy(image.data() + kXisoDescriptorOffset + 0x7EC, magic, 20);
    writeU32(image, kXisoDescriptorOffset + 0x14, kFirstTableSector);  // root table sector
    writeU32(image, kXisoDescriptorOffset + 0x18, kXisoSectorSize);    // root table size

    struct TreeEntry {
        std::string name;
        bool isDir = false;
        std::uint32_t sector = 0;
        std::uint32_t size = 0;
    };
    for (std::size_t d = 0; d < dirs.size(); ++d) {
        std::vector<TreeEntry> entries;
        for (std::size_t i = 0; i < specs.size(); ++i) {
            const std::string& p = specs[i].path;
            const std::size_t slash = p.find_last_of('/');
            const std::string parent = slash == std::string::npos ? "" : p.substr(0, slash);
            const std::string name = slash == std::string::npos ? p : p.substr(slash + 1);
            if (parent == dirs[d]) {
                entries.push_back(TreeEntry{name, false, fileSector[i],
                                            static_cast<std::uint32_t>(specs[i].data.size())});
            }
        }
        for (std::size_t o = 1; o < dirs.size(); ++o) {
            const std::size_t slash = dirs[o].find_last_of('/');
            const std::string parent = slash == std::string::npos ? "" : dirs[o].substr(0, slash);
            const std::string name = slash == std::string::npos ? dirs[o] : dirs[o].substr(slash + 1);
            if (parent == dirs[d]) {
                entries.push_back(TreeEntry{name, true, kFirstTableSector + static_cast<std::uint32_t>(o),
                                            kXisoSectorSize});
            }
        }
        std::sort(entries.begin(), entries.end(), [](const TreeEntry& a, const TreeEntry& b) {
            return lowerString(a.name) < lowerString(b.name);
        });
        const std::size_t tableOffset = static_cast<std::size_t>(kFirstTableSector + d) * kXisoSectorSize;
        std::size_t tableUsed = 0;
        // Balanced binary-search-tree directory writer (node offsets are relative
        // to the table start; links are stored in 4-byte units).
        struct Writer {
            std::vector<std::byte>& image;
            std::size_t tableOffset;
            std::size_t& tableUsed;
            const std::vector<TreeEntry>& entries;
            std::uint32_t write(std::size_t lo, std::size_t hi) {
                if (lo >= hi) {
                    return 0;
                }
                const std::size_t mid = lo + (hi - lo) / 2;
                const std::uint32_t offset = static_cast<std::uint32_t>(tableUsed);
                tableUsed += 14 + entries[mid].name.size();
                tableUsed = (tableUsed + 3U) & ~static_cast<std::size_t>(3U);
                const std::uint32_t leftOffset = write(lo, mid);
                const std::uint32_t rightOffset = write(mid + 1, hi);
                writeU16(image, tableOffset + offset + 0, static_cast<std::uint16_t>(leftOffset / 4));
                writeU16(image, tableOffset + offset + 2, static_cast<std::uint16_t>(rightOffset / 4));
                writeU32(image, tableOffset + offset + 4, entries[mid].sector);
                writeU32(image, tableOffset + offset + 8, entries[mid].size);
                image[tableOffset + offset + 12] = static_cast<std::byte>(entries[mid].isDir ? 0x10 : 0x20);
                image[tableOffset + offset + 13] = static_cast<std::byte>(entries[mid].name.size());
                std::memcpy(image.data() + tableOffset + offset + 14, entries[mid].name.data(),
                            entries[mid].name.size());
                return offset;
            }
        } writer{image, tableOffset, tableUsed, entries};
        writer.write(0, entries.size());
    }
    for (std::size_t i = 0; i < specs.size(); ++i) {
        if (!specs[i].data.empty()) {
            std::memcpy(image.data() + static_cast<std::size_t>(fileSector[i]) * kXisoSectorSize,
                        specs[i].data.data(), specs[i].data.size());
        }
    }
    return image;
}

class Rel32Asm {
public:
    enum Reg : std::uint8_t { EAX = 0, ECX = 1, EDX = 2, EBX = 3, ESI = 6, EDI = 7 };
    std::vector<std::byte> bytes;
    std::map<std::string, std::size_t> labels;

    std::size_t pos() const { return bytes.size(); }
    void label(const std::string& name) { labels[name] = bytes.size(); }
    void emit8(std::uint32_t v) { bytes.push_back(static_cast<std::byte>(v & 0xFFU)); }
    void emit16(std::uint32_t v) {
        emit8(v);
        emit8(v >> 8);
    }
    void emit32(std::uint32_t v) {
        emit16(v);
        emit16(v >> 16);
    }
    void emit(std::initializer_list<int> list) {
        for (const int v : list) {
            emit8(static_cast<std::uint32_t>(v));
        }
    }
    void movRegImm(std::uint8_t opcode, std::uint32_t value) {
        emit8(opcode);
        emit32(value);
    }
    void movMem32(std::uint32_t addr, std::uint32_t value) {
        emit({0xC7, 0x05});
        emit32(addr);
        emit32(value);
    }
    void movMem16(std::uint32_t addr, std::uint16_t value) {
        emit({0x66, 0xC7, 0x05});
        emit32(addr);
        emit16(value);
    }
    void movMem8(std::uint32_t addr, std::uint8_t value) {
        emit({0xC6, 0x05});
        emit32(addr);
        emit8(value);
    }
    void movRegMem(std::uint8_t reg, std::uint32_t addr) {
        emit8(0x8B);
        emit8(0x05U | ((reg & 7U) << 3));
        emit32(addr);
    }
    void movMemReg(std::uint8_t reg, std::uint32_t addr) {
        emit8(0x89);
        emit8(0x05U | ((reg & 7U) << 3));
        emit32(addr);
    }
    void pushImm(std::uint32_t value) {
        emit8(0x68);
        emit32(value);
    }
    void pushReg(std::uint8_t opcode) { emit8(opcode); }  // 0x50..0x57
    void pushMem(std::uint32_t addr) {
        emit({0xFF, 0x35});
        emit32(addr);
    }
    void callThunk(std::uint32_t slot) {
        emit({0xFF, 0x15});
        emit32(slot);
    }
    void addEsp(std::uint32_t count) {
        if (count == 0) {
            return;
        }
        emit({0x81, 0xC4});
        emit32(count);
    }
    void cmpEaxImm32(std::uint32_t value) {
        emit8(0x3D);
        emit32(value);
    }
    void cmpEaxImm8(std::uint8_t value) {
        emit({0x83, 0xF8});
        emit8(value);
    }
    void cmpMem32Imm32(std::uint32_t addr, std::uint32_t value) {
        emit({0x81, 0x3D});
        emit32(addr);
        emit32(value);
    }
    void testEax() { emit({0x85, 0xC0}); }
    void jcc32(std::uint8_t condition, const std::string& target) {
        emit8(0x0F);
        emit8(0x80U | condition);
        fixups_.push_back({bytes.size(), target});
        emit32(0);
    }
    void jne(const std::string& target) { jcc32(0x5, target); }
    void jz(const std::string& target) { jcc32(0x4, target); }
    void jbe(const std::string& target) { jcc32(0x6, target); }
    void link() {
        for (const Fixup& fixup : fixups_) {
            const auto target = static_cast<std::int32_t>(labels[fixup.label]);
            const auto rel = static_cast<std::int32_t>(target - static_cast<std::int32_t>(fixup.pos + 4));
            writeU32(bytes, fixup.pos, static_cast<std::uint32_t>(rel));
        }
    }

private:
    struct Fixup {
        std::size_t pos;
        std::string label;
    };
    std::vector<Fixup> fixups_;
};

// Guest data layout for the phase-6 VFS demo program (.data section 0x13000).
constexpr std::uint32_t kVfsStrBanner = 0x132C0U;
constexpr std::uint32_t kVfsStrPathD = 0x13040U;
constexpr std::uint32_t kVfsStrPathU = 0x13080U;
constexpr std::uint32_t kVfsStrPayload = 0x130C0U;
constexpr std::uint32_t kVfsStrFmtRead = 0x13100U;
constexpr std::uint32_t kVfsStrFmtSize = 0x13140U;
constexpr std::uint32_t kVfsStrFmtQpf = 0x13180U;
constexpr std::uint32_t kVfsStrFmtSlice = 0x131C0U;
constexpr std::uint32_t kVfsStrFmtReadback = 0x13200U;
constexpr std::uint32_t kVfsStrFmtFail = 0x13240U;
constexpr std::uint32_t kVfsStrFmtOk = 0x13280U;
constexpr std::uint32_t kVfsStrFmtEvent = 0x13300U;
constexpr std::uint32_t kVfsStrFmtCopy = 0x13340U;

constexpr std::uint32_t kVfsAnsiD = 0x13400U;
constexpr std::uint32_t kVfsAnsiU = 0x13410U;
constexpr std::uint32_t kVfsOaD = 0x13420U;
constexpr std::uint32_t kVfsOaU = 0x13430U;
constexpr std::uint32_t kVfsIosb = 0x13440U;
constexpr std::uint32_t kVfsHandle = 0x13450U;
constexpr std::uint32_t kVfsStdInfo = 0x13460U;
constexpr std::uint32_t kVfsReadBuf = 0x13480U;
constexpr std::uint32_t kVfsReadbackBuf = 0x134C0U;
constexpr std::uint32_t kVfsInterval = 0x13500U;
constexpr std::uint32_t kVfsEvent = 0x13510U;
constexpr std::uint32_t kVfsSysTime = 0x13520U;
constexpr std::uint32_t kVfsSliceOffset = 0x13530U;

std::vector<std::byte> buildVfsDemoProgram(std::uint32_t helloSize, std::uint32_t payloadSize) {
    // Kernel thunk slot order (addresses 0x12000 + index*4).
    enum Slot {
        S_DbgPrint = 0,
        S_HalReturn,
        S_NtCreateFile,
        S_NtReadFile,
        S_NtWriteFile,
        S_NtQueryInformationFile,
        S_NtClose,
        S_KeQueryPerformanceCounter,
        S_KeQueryPerformanceFrequency,
        S_KeQuerySystemTime,
        S_KeInitializeEvent,
        S_KeSetEvent,
        S_KeResetEvent,
        S_KeDelayExecutionThread,
        S_RtlMoveMemory,
        S_RtlZeroMemory,
    };
    const auto slot = [](int index) { return 0x12000U + static_cast<std::uint32_t>(index) * 4U; };
    Rel32Asm a;
    auto call = [&](int index) { a.callThunk(slot(index)); };
    // HLE calls return in EAX only (flags are untouched), so guest code must
    // test EAX explicitly before branching on the NTSTATUS.
    auto expectOk = [&a]() {
        a.testEax();
        a.jne("fail");
    };
    auto callDbg = [&](std::uint32_t fmt, std::initializer_list<std::uint32_t> args) {
        std::vector<std::uint32_t> list(args);
        for (auto it = list.rbegin(); it != list.rend(); ++it) {
            a.pushImm(*it);
        }
        a.pushImm(fmt);
        call(S_DbgPrint);
        a.addEsp(4U + 4U * static_cast<std::uint32_t>(list.size()));
    };
    auto setupObject = [&](std::uint32_t ansiVa, std::uint32_t oaVa, std::uint32_t pathVa, std::uint32_t length) {
        a.movMem16(ansiVa + 0U, static_cast<std::uint16_t>(length));
        a.movMem16(ansiVa + 2U, static_cast<std::uint16_t>(length + 1U));
        a.movMem32(ansiVa + 4U, pathVa);
        a.movMem32(oaVa + 0U, 0U);
        a.movMem32(oaVa + 4U, ansiVa);
        a.movMem32(oaVa + 8U, 0x40U);  // OBJ_CASE_INSENSITIVE
    };
    auto ntCreateFile = [&](std::uint32_t oaVa, std::uint32_t access, std::uint32_t disposition) {
        a.pushImm(0x60U);       // FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT
        a.pushImm(disposition);
        a.pushImm(1U);          // ShareAccess = FILE_SHARE_READ
        a.pushImm(0x80U);       // FileAttributes = FILE_ATTRIBUTE_NORMAL
        a.pushImm(0U);          // AllocationSize = NULL
        a.pushImm(kVfsIosb);
        a.pushImm(oaVa);
        a.pushImm(access);
        a.pushImm(kVfsHandle);
        call(S_NtCreateFile);
        expectOk();
    };

    callDbg(kVfsStrBanner, {});

    // ---- D:\data\hello.txt: open, query size, read, slice, close ----
    setupObject(kVfsAnsiD, kVfsOaD, kVfsStrPathD, 18U);
    ntCreateFile(kVfsOaD, 0x80000000U, 1U);  // GENERIC_READ, FILE_OPEN
    a.pushImm(5U);  // FileStandardInformation
    a.pushImm(24U);
    a.pushImm(kVfsStdInfo);
    a.pushImm(kVfsIosb);
    a.pushMem(kVfsHandle);
    call(S_NtQueryInformationFile);
    expectOk();
    a.cmpMem32Imm32(kVfsStdInfo + 8U, helloSize);
    a.jne("fail");
    a.pushMem(kVfsStdInfo + 8U);
    a.pushImm(kVfsStrFmtSize);
    call(S_DbgPrint);
    a.addEsp(12U);

    a.pushImm(0U);
    a.pushImm(64U);
    a.pushImm(kVfsReadBuf);
    a.pushImm(kVfsIosb);
    a.pushImm(0U);
    a.pushImm(0U);
    a.pushImm(0U);
    a.pushMem(kVfsHandle);
    call(S_NtReadFile);
    expectOk();
    a.cmpMem32Imm32(kVfsIosb + 4U, helloSize);
    a.jne("fail");
    callDbg(kVfsStrFmtRead, {kVfsReadBuf});

    // Explicit ByteOffset read: 5 bytes from offset 7.
    a.movMem32(kVfsSliceOffset, 7U);
    a.movMem32(kVfsSliceOffset + 4U, 0U);
    a.pushImm(kVfsSliceOffset);
    a.pushImm(5U);
    a.pushImm(kVfsReadBuf);
    a.pushImm(kVfsIosb);
    a.pushImm(0U);
    a.pushImm(0U);
    a.pushImm(0U);
    a.pushMem(kVfsHandle);
    call(S_NtReadFile);
    expectOk();
    a.cmpMem32Imm32(kVfsIosb + 4U, 5U);
    a.jne("fail");
    a.movMem8(kVfsReadBuf + 5U, 0U);
    callDbg(kVfsStrFmtSlice, {kVfsReadBuf});

    a.pushMem(kVfsHandle);
    call(S_NtClose);
    expectOk();

    // ---- U:\save.bin: create, write, reopen, read back ----
    setupObject(kVfsAnsiU, kVfsOaU, kVfsStrPathU, 11U);
    ntCreateFile(kVfsOaU, 0xC0000000U, 5U);  // GENERIC_READ|WRITE, FILE_OVERWRITE_IF
    a.pushImm(0U);
    a.pushImm(payloadSize);
    a.pushImm(kVfsStrPayload);
    a.pushImm(kVfsIosb);
    a.pushImm(0U);
    a.pushImm(0U);
    a.pushImm(0U);
    a.pushMem(kVfsHandle);
    call(S_NtWriteFile);
    expectOk();
    a.cmpMem32Imm32(kVfsIosb + 4U, payloadSize);
    a.jne("fail");
    a.pushMem(kVfsHandle);
    call(S_NtClose);
    expectOk();

    ntCreateFile(kVfsOaU, 0x80000000U, 1U);  // reopen read-only
    a.pushImm(0U);
    a.pushImm(32U);
    a.pushImm(kVfsReadbackBuf);
    a.pushImm(kVfsIosb);
    a.pushImm(0U);
    a.pushImm(0U);
    a.pushImm(0U);
    a.pushMem(kVfsHandle);
    call(S_NtReadFile);
    expectOk();
    a.cmpMem32Imm32(kVfsIosb + 4U, payloadSize);
    a.jne("fail");
    a.movMem8(kVfsReadbackBuf + payloadSize, 0U);
    callDbg(kVfsStrFmtReadback, {kVfsReadbackBuf});
    // RtlMoveMemory copy of the read-back bytes.
    a.pushImm(payloadSize);
    a.pushImm(kVfsReadbackBuf);
    a.pushImm(kVfsReadbackBuf + 32U);
    call(S_RtlMoveMemory);
    a.movMem8(kVfsReadbackBuf + 32U + payloadSize, 0U);
    callDbg(kVfsStrFmtCopy, {kVfsReadbackBuf + 32U});
    a.pushMem(kVfsHandle);
    call(S_NtClose);
    expectOk();

    // ---- timers, events, delay ----
    call(S_KeQueryPerformanceFrequency);
    a.cmpEaxImm32(733333333U);
    a.jne("fail");
    a.emit({0x85, 0xD2});  // test edx, edx
    a.jne("fail");
    a.pushReg(0x50);  // push eax
    a.pushImm(kVfsStrFmtQpf);
    call(S_DbgPrint);
    a.addEsp(8U);

    call(S_KeQueryPerformanceCounter);
    a.emit({0x89, 0xC3});  // mov ebx, eax
    call(S_KeQueryPerformanceCounter);
    a.emit({0x39, 0xD8});  // cmp eax, ebx
    a.jbe("fail");

    a.pushImm(kVfsSysTime);
    call(S_KeQuerySystemTime);
    a.movRegMem(Rel32Asm::EAX, kVfsSysTime);
    a.emit({0x0B, 0x05});
    a.emit32(kVfsSysTime + 4U);  // or eax, [kVfsSysTime + 4]
    a.jz("fail");

    a.movMem32(kVfsEvent, 0U);
    a.pushImm(0U);
    a.pushImm(0U);
    a.pushImm(kVfsEvent);
    call(S_KeInitializeEvent);
    a.pushImm(0U);
    a.pushImm(0U);
    a.pushImm(kVfsEvent);
    call(S_KeSetEvent);
    a.cmpEaxImm8(0U);  // previous state was non-signaled
    a.jne("fail");
    a.pushImm(kVfsEvent);
    call(S_KeResetEvent);
    a.cmpEaxImm8(1U);  // was signaled
    a.jne("fail");
    a.pushImm(kVfsEvent);
    call(S_KeResetEvent);
    a.cmpEaxImm8(0U);
    a.jne("fail");
    callDbg(kVfsStrFmtEvent, {});

    a.movMem32(kVfsInterval, 0xFFFFD8F0U);  // -10000 (1 ms relative)
    a.movMem32(kVfsInterval + 4U, 0xFFFFFFFFU);
    a.pushImm(kVfsInterval);
    a.pushImm(0U);
    a.pushImm(0U);
    call(S_KeDelayExecutionThread);
    a.cmpEaxImm8(0U);
    a.jne("fail");

    a.pushImm(16U);
    a.pushImm(kVfsReadbackBuf);
    call(S_RtlZeroMemory);
    a.cmpMem32Imm32(kVfsReadbackBuf, 0U);
    a.jne("fail");

    callDbg(kVfsStrFmtOk, {});
    a.pushImm(0U);
    call(S_HalReturn);
    a.emit8(0xF4);

    a.label("fail");
    a.pushReg(0x50);  // push eax (failing NTSTATUS / value)
    a.pushImm(kVfsStrFmtFail);
    call(S_DbgPrint);
    a.addEsp(8U);
    a.pushImm(0U);
    call(S_HalReturn);
    a.emit8(0xF4);
    a.link();
    return a.bytes;
}

bool hasLogLine(const std::vector<std::string>& lines, const std::string& needle) {
    for (const std::string& line : lines) {
        if (line.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::string guestBytesToString(const std::vector<std::byte>& data, std::size_t offset, std::size_t length) {
    std::string out;
    for (std::size_t i = 0; i < length && offset + i < data.size(); ++i) {
        out.push_back(static_cast<char>(std::to_integer<unsigned char>(data[offset + i])));
    }
    return out;
}

void testVfsPathNormalization() {
    {
        const VfsPath p = normalizeXboxPath("D:\\foo\\bar.txt");
        CHECK(p.valid);
        CHECK(p.drive == 'D');
        CHECK(p.relative == "foo/bar.txt");
        CHECK(p.display == "foo\\bar.txt");
    }
    {
        const VfsPath p = normalizeXboxPath("\\??\\d:\\Foo\\Bar.TXT");
        CHECK(p.valid);
        CHECK(p.drive == 'D');
        CHECK(p.relative == "foo/bar.txt");
        CHECK(p.display == "Foo\\Bar.TXT");
    }
    {
        const VfsPath p = normalizeXboxPath("d:/foo//bar.txt");
        CHECK(p.valid);
        CHECK(p.drive == 'D');
        CHECK(p.relative == "foo/bar.txt");
    }
    {
        const VfsPath p = normalizeXboxPath("\\Device\\CdRom0\\data\\hello.txt");
        CHECK(p.valid);
        CHECK(p.drive == 'D');
        CHECK(p.relative == "data/hello.txt");
    }
    {
        const VfsPath p = normalizeXboxPath("\\Device\\CdRom0");
        CHECK(p.valid);
        CHECK(p.drive == 'D');
        CHECK(p.relative.empty());
    }
    {
        const VfsPath p = normalizeXboxPath("\\??\\T:\\TDATA\\save.bin");
        CHECK(p.valid);
        CHECK(p.drive == 'T');
        CHECK(p.relative == "tdata/save.bin");
    }
    {
        const VfsPath p = normalizeXboxPath("u:/");
        CHECK(p.valid);
        CHECK(p.drive == 'U');
        CHECK(p.relative.empty());
    }
    {
        const VfsPath p = normalizeXboxPath("D:\\a\\.\\b\\c");
        CHECK(!p.valid);  // '.' segment rejected
    }
    const char* invalidPaths[] = {
        "",
        "D:\\..\\etc\\passwd",
        "D:\\data\\..\\..\\x",
        "D:remaining",
        "Z:\\x",
        "C:\\windows",
        "D:\\bad|name",
        "D:\\wild*card",
        "T:\\what?",
        "foo",
        "/",
    };
    for (const char* raw : invalidPaths) {
        const VfsPath p = normalizeXboxPath(raw);
        CHECK(!p.valid);
    }
    std::string tooLong = "D:\\";
    while (tooLong.size() < 300) {
        tooLong += "a";
    }
    CHECK(!normalizeXboxPath(tooLong).valid);
}

void testVfsXisoTreeAndMount() {
    std::vector<std::byte> hello = bytesOfString("HELLO FROM XISO VFS!\n");
    hello.push_back(std::byte{0});
    const std::vector<std::byte> deep = {std::byte{0x00}, std::byte{0x01}, std::byte{0x02}, std::byte{0xAB}};
    const std::vector<XisoTreeSpec> specs = {
        {"default.xbe", buildXbe()},
        {"data/hello.txt", hello},
        {"data/sub/deep.bin", deep},
        {"readme.txt", bytesOfString("root readme")},
    };
    const std::vector<std::byte> image = buildTreeXisoImage(specs);
    const MemoryReader reader(spanOf(image));

    XisoTree tree;
    std::string error;
    CHECK(parseXisoTree(reader, tree, error));
    CHECK(error.empty());
    CHECK(tree.info.hasDefaultXbe);
    CHECK(tree.info.defaultXbeParsed);
    CHECK(tree.files.size() == 4U);
    CHECK(tree.directoryCount == 2U);
    bool sawHello = false;
    bool sawDeep = false;
    bool sawRoot = false;
    for (const XisoFileEntry& entry : tree.files) {
        if (entry.path == "data/hello.txt") {
            sawHello = true;
            CHECK(entry.size == hello.size());
            CHECK(entry.offset + entry.size <= image.size());
        } else if (entry.path == "data/sub/deep.bin") {
            sawDeep = true;
            CHECK(entry.size == 4U);
            CHECK(entry.offset + entry.size <= image.size());
        } else if (entry.path == "readme.txt") {
            sawRoot = true;
        }
    }
    CHECK(sawHello);
    CHECK(sawDeep);
    CHECK(sawRoot);

    // The original summary parser still sees the flat root-level counts.
    XisoInfo info;
    CHECK(parseXiso(reader, info, error));
    CHECK(info.hasDefaultXbe);
    CHECK(info.defaultXbeParsed);

    VirtualFileSystem vfs;
    CHECK(!vfs.discMounted());
    CHECK(vfs.mountDiscImage(reader, &error));
    CHECK(vfs.discMounted());
    CHECK(vfs.discError().empty());
    CHECK(vfs.discFileCount() == 4U);

    VfsFileInfo fileInfo = vfs.stat("\\??\\D:\\data\\hello.txt");
    CHECK(fileInfo.exists);
    CHECK(!fileInfo.isDirectory);
    CHECK(fileInfo.readOnly);
    CHECK(fileInfo.size == hello.size());
    CHECK(fileInfo.displayPath == "D:\\data\\hello.txt");
    fileInfo = vfs.stat("d:/DATA/SUB");
    CHECK(fileInfo.exists);
    CHECK(fileInfo.isDirectory);
    fileInfo = vfs.stat("D:\\nope.txt");
    CHECK(!fileInfo.exists);

    VfsOpenResult opened = vfs.open("\\Device\\CdRom0\\data\\sub\\deep.bin");
    CHECK(opened.status == VfsStatus::Ok);
    CHECK(opened.handle == kVfsFirstHandle);
    CHECK(!opened.created);
    std::array<std::byte, 8> buffer{};
    VfsIoResult io = vfs.read(opened.handle, 0, std::span<std::byte>(buffer.data(), buffer.size()));
    CHECK(io.status == VfsStatus::Ok);
    CHECK(io.bytes == 4U);
    CHECK(std::to_integer<int>(buffer[0]) == 0x00);
    CHECK(std::to_integer<int>(buffer[1]) == 0x01);
    CHECK(std::to_integer<int>(buffer[3]) == 0xAB);
    std::uint64_t position = 0;
    CHECK(vfs.positionOf(opened.handle, position));
    CHECK(position == 4U);
    io = vfs.read(opened.handle, 2, std::span<std::byte>(buffer.data(), buffer.size()));
    CHECK(io.bytes == 2U);
    CHECK(std::to_integer<int>(buffer[1]) == 0xAB);
    io = vfs.read(opened.handle, 100, std::span<std::byte>(buffer.data(), buffer.size()));
    CHECK(io.status == VfsStatus::Ok);
    CHECK(io.bytes == 0U);
    CHECK(vfs.close(opened.handle) == VfsStatus::Ok);
    CHECK(vfs.close(opened.handle) == VfsStatus::InvalidHandle);
    CHECK(vfs.openHandleCount() == 0U);

    // D:\ is read-only and reports directories / missing files / escapes.
    VfsOpenOptions writeOptions;
    writeOptions.write = true;
    writeOptions.create = true;
    CHECK(vfs.open("D:\\data\\hello.txt", writeOptions).status == VfsStatus::AccessDenied);
    CHECK(vfs.open("D:\\data\\missing.txt", {}).status == VfsStatus::NotFound);
    CHECK(vfs.open("D:\\data", {}).status == VfsStatus::IsDirectory);
    CHECK(vfs.open("D:\\", {}).status == VfsStatus::IsDirectory);
    CHECK(vfs.open("D:\\..\\escape", {}).status == VfsStatus::InvalidPath);

    // Mounting a non-XISO buffer fails and leaves the VFS unmounted.
    VirtualFileSystem bad;
    const std::vector<std::byte> junk(0x20000, std::byte{0});
    const MemoryReader badReader(spanOf(junk));
    CHECK(!bad.mountDiscImage(badReader, &error));
    CHECK(!error.empty());
    CHECK(!bad.discMounted());
    CHECK(!bad.discError().empty());
    CHECK(bad.discFileCount() == 0U);

    // Unmounting clears the D:\ index.
    vfs.unmountDiscImage();
    CHECK(!vfs.discMounted());
    CHECK(vfs.discFileCount() == 0U);
    CHECK(vfs.open("D:\\data\\hello.txt", {}).status == VfsStatus::NotFound);
}

void testVfsTitleUserMemory() {
    VirtualFileSystem vfs;
    const std::vector<std::byte> data = bytesOfString("CAIRNX-SAVE-0001");

    VfsOpenOptions createOptions;
    createOptions.read = true;
    createOptions.write = true;
    createOptions.create = true;
    VfsOpenResult opened = vfs.open("\\??\\U:\\TDATA\\4d530004\\save.bin", createOptions);
    CHECK(opened.status == VfsStatus::Ok);
    CHECK(opened.created);
    CHECK(opened.handle == kVfsFirstHandle);
    CHECK(!opened.truncated);

    VfsIoResult io = vfs.write(opened.handle, 0, spanOf(data));
    CHECK(io.status == VfsStatus::Ok);
    CHECK(io.bytes == data.size());
    std::uint64_t size = 0;
    CHECK(vfs.sizeOf(opened.handle, size));
    CHECK(size == data.size());
    CHECK(vfs.isWritable(opened.handle));

    // Truncate down to 8 bytes, then write at offset 8 (the handle position).
    CHECK(vfs.truncate(opened.handle, 8) == VfsStatus::Ok);
    CHECK(vfs.sizeOf(opened.handle, size));
    CHECK(size == 8U);
    std::uint64_t position = 0;
    CHECK(vfs.positionOf(opened.handle, position));
    CHECK(position == data.size());
    io = vfs.write(opened.handle, 8, spanOf(data));
    CHECK(io.status == VfsStatus::Ok);
    CHECK(vfs.sizeOf(opened.handle, size));
    CHECK(size == 8U + data.size());

    // A write past the current end zero-fills the gap.
    std::uint64_t gapSize = size + 8U;
    const std::vector<std::byte> tail = bytesOfString("END!");
    io = vfs.write(opened.handle, gapSize, spanOf(tail));
    CHECK(io.status == VfsStatus::Ok);
    CHECK(vfs.sizeOf(opened.handle, size));
    CHECK(size == gapSize + tail.size());
    CHECK(vfs.close(opened.handle) == VfsStatus::Ok);

    // Reopen case-insensitively read-only and verify the bytes.
    opened = vfs.open("u:/tdata/4D530004/SAVE.BIN", {});
    CHECK(opened.status == VfsStatus::Ok);
    CHECK(!opened.created);
    CHECK(!vfs.isWritable(opened.handle));
    std::vector<std::byte> readback(128);
    io = vfs.read(opened.handle, 0, std::span<std::byte>(readback.data(), readback.size()));
    CHECK(io.status == VfsStatus::Ok);
    CHECK(io.bytes == size);
    CHECK(guestBytesToString(readback, 0, 8) == "CAIRNX-S");
    CHECK(guestBytesToString(readback, 8, data.size()) == "CAIRNX-SAVE-0001");
    for (std::size_t i = 8 + data.size(); i < static_cast<std::size_t>(gapSize); ++i) {
        CHECK(std::to_integer<int>(readback[i]) == 0);
    }
    CHECK(guestBytesToString(readback, static_cast<std::size_t>(gapSize), 4) == "END!");

    // A read-only handle cannot write or truncate.
    CHECK(vfs.write(opened.handle, 0, spanOf(data)).status == VfsStatus::AccessDenied);
    CHECK(vfs.truncate(opened.handle, 0) == VfsStatus::AccessDenied);
    CHECK(vfs.close(opened.handle) == VfsStatus::Ok);

    // Host-side inspection helpers.
    std::vector<std::byte> stored;
    CHECK(vfs.readMemoryFile('U', "tdata/4d530004/save.bin", stored));
    CHECK(stored.size() == size);
    CHECK(vfs.memoryFileCount('U') == 1U);
    CHECK(vfs.memoryFileCount('T') == 0U);

    // T:\ is a separate namespace from U:\ and supports the same operations.
    CHECK(!vfs.stat("T:\\TDATA\\4d530004\\save.bin").exists);
    VfsOpenResult title = vfs.open("T:\\TDATA\\cache\\blob.bin", createOptions);
    CHECK(title.status == VfsStatus::Ok);
    CHECK(title.created);
    CHECK(vfs.write(title.handle, 0, spanOf(data)).bytes == data.size());
    CHECK(vfs.close(title.handle) == VfsStatus::Ok);
    CHECK(vfs.memoryFileCount('T') == 1U);

    // Create-disposition semantics.
    VfsOpenOptions createNew;
    createNew.write = true;
    createNew.create = true;
    createNew.createNew = true;
    CHECK(vfs.open("U:\\TDATA\\4d530004\\save.bin", createNew).status == VfsStatus::AlreadyExists);
    VfsOpenOptions truncateOptions;
    truncateOptions.write = true;
    truncateOptions.truncate = true;
    VfsOpenResult truncated = vfs.open("U:\\TDATA\\4d530004\\save.bin", truncateOptions);
    CHECK(truncated.status == VfsStatus::Ok);
    CHECK(truncated.truncated);
    CHECK(vfs.sizeOf(truncated.handle, size));
    CHECK(size == 0U);
    CHECK(vfs.close(truncated.handle) == VfsStatus::Ok);
    CHECK(vfs.open("U:\\missing.bin", {}).status == VfsStatus::NotFound);
    VfsOpenOptions readOnlyCreate;
    readOnlyCreate.create = true;
    CHECK(vfs.open("U:\\readonly-create.bin", readOnlyCreate).status == VfsStatus::AccessDenied);

    // 16 MiB per-file limit on T:\ and U:\.
    VfsOpenOptions bigOptions;
    bigOptions.write = true;
    bigOptions.create = true;
    VfsOpenResult big = vfs.open("U:\\big.bin", bigOptions);
    CHECK(big.status == VfsStatus::Ok);
    std::vector<std::byte> chunk(1024U * 1024U, std::byte{0x5A});
    CHECK(vfs.write(big.handle, 0, spanOf(chunk)).bytes == chunk.size());
    CHECK(vfs.write(big.handle, 15U * 1024U * 1024U, spanOf(chunk)).bytes == chunk.size());
    CHECK(vfs.sizeOf(big.handle, size));
    CHECK(size == 16U * 1024U * 1024U);
    io = vfs.write(big.handle, 16U * 1024U * 1024U, spanOf(chunk));
    CHECK(io.status == VfsStatus::TooLarge);
    CHECK(vfs.write(big.handle, 16U * 1024U * 1024U - 512U, spanOf(chunk)).status == VfsStatus::TooLarge);
    CHECK(vfs.truncate(big.handle, 17U * 1024U * 1024U) == VfsStatus::TooLarge);
    CHECK(vfs.close(big.handle) == VfsStatus::Ok);

    // Remove, directories, and path escapes.
    CHECK(vfs.remove("T:\\TDATA\\cache\\blob.bin") == VfsStatus::Ok);
    CHECK(vfs.remove("T:\\TDATA\\cache\\blob.bin") == VfsStatus::NotFound);
    CHECK(vfs.remove("U:\\big.bin") == VfsStatus::Ok);
    CHECK(vfs.createDirectory("T:\\logs") == VfsStatus::Ok);
    CHECK(vfs.stat("T:\\logs").exists);
    CHECK(vfs.stat("T:\\logs").isDirectory);
    CHECK(vfs.createDirectory("T:\\logs") == VfsStatus::AlreadyExists);
    CHECK(vfs.createDirectory("D:\\x") != VfsStatus::Ok);
    CHECK(vfs.stat("U:\\tdata").isDirectory);
    CHECK(vfs.open("U:\\..\\escape.bin", createOptions).status == VfsStatus::InvalidPath);
    CHECK(vfs.open("U:\\a\\..\\b.bin", createOptions).status == VfsStatus::InvalidPath);
    CHECK(vfs.open("U:\\", createOptions).status == VfsStatus::IsDirectory);

    // Save hook receives every write payload.
    struct CountingHook final : VfsSaveHook {
        int calls = 0;
        std::vector<std::byte> last;
        void onFileSaved(char drive, const std::string& path, std::span<const std::byte> data) override {
            (void)drive;
            (void)path;
            ++calls;
            last.assign(data.begin(), data.end());
        }
    } hook;
    vfs.setSaveHook(&hook);
    VfsOpenResult hooked = vfs.open("U:\\hook.bin", createOptions);
    CHECK(hooked.status == VfsStatus::Ok);
    CHECK(vfs.write(hooked.handle, 0, spanOf(data)).bytes == data.size());
    CHECK(hook.calls >= 1);
    CHECK(hook.last.size() == data.size());
    CHECK(vfs.close(hooked.handle) == VfsStatus::Ok);
    vfs.setSaveHook(nullptr);

    // Handle exhaustion is bounded.
    VfsOpenResult last{};
    for (std::size_t i = 0; i < kVfsMaxOpenHandles; ++i) {
        last = vfs.open("U:\\hook.bin", {});
        if (last.status != VfsStatus::Ok) {
            break;
        }
    }
    CHECK(vfs.open("U:\\hook.bin", {}).status == VfsStatus::TooManyHandles);
    for (std::uint32_t handle = kVfsFirstHandle; handle < kVfsFirstHandle + kVfsMaxOpenHandles + 4U; ++handle) {
        if (vfs.isOpen(handle)) {
            CHECK(vfs.close(handle) == VfsStatus::Ok);
        }
    }
    CHECK(vfs.openHandleCount() == 0U);
}

void testKernelTimersAndMemory() {
    GuestMemory memory;
    CpuState cpu;
    KernelHle hle(memory, cpu, 0x40000U, kTrampolineBase, 256);
    constexpr std::uint32_t kFrameBase = 0x03FFFFE0U;
    auto setArgs = [&cpu, &memory](std::initializer_list<std::uint32_t> args) {
        cpu.esp = kFrameBase;
        cpu.eip = 0x03E00000U + 8U * kTrampolineStride;
        putGuest32(memory, cpu.esp, 0x00001000U);
        std::size_t index = 0;
        for (const std::uint32_t value : args) {
            putGuest32(memory, cpu.esp + 4U + static_cast<std::uint32_t>(index) * 4U, value);
            ++index;
        }
    };
    auto read64 = [&memory](std::uint32_t address) {
        return static_cast<std::uint64_t>(guestRead32(memory, address)) |
               (static_cast<std::uint64_t>(guestRead32(memory, address + 4U)) << 32);
    };

    // KeQueryPerformanceFrequency returns 733333333 in EDX:EAX (xor edx).
    setArgs({});
    auto result = hle.dispatch(kOrdinalKeQueryPerformanceFrequency);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 733333333U);
    CHECK(cpu.edx == 0U);
    CHECK(cpu.esp == kFrameBase + 4U);
    CHECK(cpu.eip == 0x1000U);

    // KeQueryPerformanceCounter is a 64-bit, strictly increasing counter.
    setArgs({});
    result = hle.dispatch(kOrdinalKeQueryPerformanceCounter);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.esp == kFrameBase + 4U);
    const std::uint64_t counter1 = (static_cast<std::uint64_t>(cpu.edx) << 32) | cpu.eax;
    CHECK(counter1 > 0U);
    setArgs({});
    result = hle.dispatch(kOrdinalKeQueryPerformanceCounter);
    CHECK(result.exit == ExitReason::None);
    const std::uint64_t counter2 = (static_cast<std::uint64_t>(cpu.edx) << 32) | cpu.eax;
    CHECK(counter2 > counter1);
    std::uint64_t previous = counter2;
    for (int i = 0; i < 64; ++i) {
        setArgs({});
        result = hle.dispatch(kOrdinalKeQueryPerformanceCounter);
        CHECK(result.exit == ExitReason::None);
        const std::uint64_t now = (static_cast<std::uint64_t>(cpu.edx) << 32) | cpu.eax;
        CHECK(now > previous);
        previous = now;
    }
    CHECK(hle.performanceCounter() == previous);

    // KeQuerySystemTime writes a non-zero FILETIME-style 64-bit value that advances.
    setArgs({0x1500U});
    result = hle.dispatch(kOrdinalKeQuerySystemTime);
    CHECK(result.exit == ExitReason::None);
    const std::uint64_t time1 = read64(0x1500U);
    CHECK(time1 > 0U);

    // KeDelayExecutionThread is a non-blocking stub that advances guest time.
    CHECK(putGuest32(memory, 0x1510U, 0xFFFFD8F0U));  // -10000 -> 1 ms relative
    CHECK(putGuest32(memory, 0x1514U, 0xFFFFFFFFU));
    setArgs({0U, 0U, 0x1510U});
    result = hle.dispatch(kOrdinalKeDelayExecutionThread);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    CHECK(cpu.esp == kFrameBase + 16U);
    CHECK(hle.systemTime() >= time1 + 10000U);
    setArgs({0x1500U});
    result = hle.dispatch(kOrdinalKeQuerySystemTime);
    CHECK(result.exit == ExitReason::None);
    CHECK(read64(0x1500U) > time1);
    // NULL interval is accepted as a yield.
    setArgs({0U, 0U, 0U});
    result = hle.dispatch(kOrdinalKeDelayExecutionThread);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);

    // Event initialize / set / reset.
    CHECK(putGuest32(memory, 0x1400U, 0xDEADBEEFU));
    setArgs({0x1400U, 0U, 0U});
    result = hle.dispatch(kOrdinalKeInitializeEvent);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.esp == kFrameBase + 16U);
    CHECK(guestRead32(memory, 0x1400U) == 0U);
    CHECK(!hle.eventState(0x1400U));
    setArgs({0x1400U, 0U, 0U});
    result = hle.dispatch(kOrdinalKeSetEvent);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);  // previously non-signaled
    CHECK(hle.eventState(0x1400U));
    setArgs({0x1400U, 0U, 0U});
    result = hle.dispatch(kOrdinalKeSetEvent);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 1U);  // already signaled
    setArgs({0x1400U});
    result = hle.dispatch(kOrdinalKeResetEvent);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 1U);  // was signaled
    CHECK(cpu.esp == kFrameBase + 8U);
    CHECK(!hle.eventState(0x1400U));
    setArgs({0x1400U});
    result = hle.dispatch(kOrdinalKeResetEvent);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);

    // RtlZeroMemory.
    CHECK(putGuest32(memory, 0x1600U, 0xDEADBEEFU));
    CHECK(putGuest32(memory, 0x1604U, 0xDEADBEEFU));
    setArgs({0x1600U, 8U});
    result = hle.dispatch(kOrdinalRtlZeroMemory);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.esp == kFrameBase + 12U);
    CHECK(guestRead32(memory, 0x1600U) == 0U);
    CHECK(guestRead32(memory, 0x1604U) == 0U);

    // RtlMoveMemory: disjoint copy, then overlapping copies in both directions.
    const std::vector<std::byte> text = bytesOfString("ABCDEFGHIJ");
    CHECK(memory.write(0x1600U, std::span<const std::byte>(text.data(), text.size())));
    setArgs({0x1620U, 0x1600U, 10U});
    result = hle.dispatch(kOrdinalRtlMoveMemory);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.esp == kFrameBase + 16U);
    CHECK(guestReadString(memory, 0x1620U, 10) == "ABCDEFGHIJ");
    setArgs({0x1602U, 0x1600U, 8U});  // memmove(dst > src): backwards copy
    result = hle.dispatch(kOrdinalRtlMoveMemory);
    CHECK(result.exit == ExitReason::None);
    CHECK(guestReadString(memory, 0x1600U, 10) == "ABABCDEFGH");
    setArgs({0x1600U, 0x1602U, 8U});  // memmove(dst < src): forwards copy
    result = hle.dispatch(kOrdinalRtlMoveMemory);
    CHECK(result.exit == ExitReason::None);
    CHECK(guestReadString(memory, 0x1600U, 10) == "ABCDEFGHGH");
    setArgs({0x1600U, 0x1600U, 10U});  // self copy
    result = hle.dispatch(kOrdinalRtlMoveMemory);
    CHECK(result.exit == ExitReason::None);
    CHECK(guestReadString(memory, 0x1600U, 10) == "ABCDEFGHGH");

    // Out-of-bounds guest ranges fail cleanly with MemoryFault.
    setArgs({0xFFFFFFF0U, 0x1600U, 64U});
    result = hle.dispatch(kOrdinalRtlMoveMemory);
    CHECK(result.exit == ExitReason::MemoryFault);
    CHECK(hasSubstring(result.error, "RtlMoveMemory"));
    setArgs({0xFFFFFFF0U, 64U});
    result = hle.dispatch(kOrdinalRtlZeroMemory);
    CHECK(result.exit == ExitReason::MemoryFault);
    CHECK(hasSubstring(result.error, "RtlZeroMemory"));
    // Interval pointer out of bounds.
    cpu.esp = kFrameBase;
    putGuest32(memory, kFrameBase, 0x1000U);
    putGuest32(memory, kFrameBase + 4U, 0U);
    putGuest32(memory, kFrameBase + 8U, 0U);
    putGuest32(memory, kFrameBase + 12U, 0xFFFFFFF0U);
    result = hle.dispatch(kOrdinalKeDelayExecutionThread);
    CHECK(result.exit == ExitReason::MemoryFault);
    CHECK(hasSubstring(result.error, "KeDelayExecutionThread"));

    // Logs carry the expected [HLE] lines.
    const std::vector<std::string>& logs = hle.logs();
    CHECK(hasLogLine(logs, "[HLE] KeQueryPerformanceFrequency() -> 733333333"));
    CHECK(hasLogLine(logs, "[HLE] KeQueryPerformanceCounter()"));
    CHECK(hasLogLine(logs, "[HLE] KeResetEvent("));
    CHECK(hasLogLine(logs, "[HLE] KeDelayExecutionThread("));
    CHECK(hasLogLine(logs, "[HLE] RtlMoveMemory("));
    CHECK(hasLogLine(logs, "[HLE] RtlZeroMemory("));
    for (std::uint32_t ordinal : {kOrdinalKeDelayExecutionThread, kOrdinalKeQueryPerformanceCounter,
                                  kOrdinalKeQueryPerformanceFrequency, kOrdinalKeResetEvent,
                                  kOrdinalNtClose, kOrdinalNtCreateFile, kOrdinalNtOpenFile,
                                  kOrdinalNtQueryInformationFile, kOrdinalNtReadFile, kOrdinalNtWriteFile,
                                  kOrdinalRtlMoveMemory, kOrdinalRtlZeroMemory}) {
        CHECK(KernelHle::isImplementedOrdinal(ordinal));
    }
}

void testKernelFileIoUnit() {
    std::vector<std::byte> hello = bytesOfString("HELLO UNIT TEST!");
    hello.push_back(std::byte{0});
    const std::vector<XisoTreeSpec> specs = {
        {"default.xbe", buildXbe()},
        {"data/hello.txt", hello},
        {"data/empty.txt", {}},
        {"data/sub/deep.bin", {std::byte{0x00}, std::byte{0x01}, std::byte{0x02}, std::byte{0x03}}},
    };
    const std::vector<std::byte> image = buildTreeXisoImage(specs);
    const MemoryReader reader(spanOf(image));
    VirtualFileSystem vfs;
    std::string error;
    CHECK(vfs.mountDiscImage(reader, &error));

    GuestMemory memory;
    CpuState cpu;
    KernelHle hle(memory, cpu, 0x40000U, kTrampolineBase, 512);
    hle.attachVfs(&vfs);
    CHECK(hle.hasVfs());
    CHECK(hasLogLine(hle.logs(), "[VFS] mount D:\\ (.xiso read-only, 4 files)"));
    CHECK(hasLogLine(hle.logs(), "[VFS] mount T:\\ and U:\\ (in-memory, 16 MiB per-file limit)"));

    constexpr std::uint32_t kFrame = 0x03FFF000U;  // room for the 9-argument NtCreateFile frame
    auto setArgs = [&cpu, &memory](std::initializer_list<std::uint32_t> args) {
        cpu.esp = kFrame;
        cpu.eip = 0x03E00000U + 8U * kTrampolineStride;
        putGuest32(memory, cpu.esp, 0x00001000U);
        std::size_t index = 0;
        for (const std::uint32_t value : args) {
            putGuest32(memory, cpu.esp + 4U + static_cast<std::uint32_t>(index) * 4U, value);
            ++index;
        }
    };
    auto call = [&](std::uint32_t ordinal, std::initializer_list<std::uint32_t> args) -> std::uint32_t {
        setArgs(args);
        const KernelHle::DispatchResult r = hle.dispatch(ordinal);
        CHECK(r.exit == ExitReason::None);
        CHECK(cpu.eip == 0x00001000U);
        return cpu.eax;
    };
    auto putString = [&memory](std::uint32_t address, const std::string& text) {
        const std::vector<std::byte> bytes = bytesOfString(text);
        CHECK(memory.write(address, std::span<const std::byte>(bytes.data(), bytes.size())));
        const std::byte zero{};
        CHECK(memory.write(address + static_cast<std::uint32_t>(bytes.size()), std::span<const std::byte>(&zero, 1)));
    };

    constexpr std::uint32_t kAnsi = 0x1100U;
    constexpr std::uint32_t kOa = 0x1120U;
    constexpr std::uint32_t kIosb = 0x1140U;
    constexpr std::uint32_t kHandlePtr = 0x1150U;
    constexpr std::uint32_t kStdInfo = 0x1160U;
    constexpr std::uint32_t kBuf = 0x1200U;
    constexpr std::uint32_t kI64 = 0x1300U;
    constexpr std::uint32_t kNameBuf = 0x1400U;
    constexpr std::uint32_t kFileNameBuf = 0x1700U;
    auto putObject = [&](const std::string& path) {
        putString(kNameBuf, path);
        const auto length = static_cast<std::uint32_t>(path.size());
        CHECK(putGuest32(memory, kAnsi, length | ((length + 1U) << 16)));
        CHECK(putGuest32(memory, kAnsi + 4U, kNameBuf));
        CHECK(putGuest32(memory, kOa, 0U));
        CHECK(putGuest32(memory, kOa + 4U, kAnsi));
        CHECK(putGuest32(memory, kOa + 8U, 0x40U));
    };

    // --- D:\ open with \??\ prefix and mixed case, query, read, close ---
    putObject("\\??\\D:\\Data\\HELLO.TXT");
    std::uint32_t status = call(kOrdinalNtCreateFile,
                                {kHandlePtr, 0x80000000U, kOa, kIosb, 0U, 0x80U, 1U, 1U, 0x60U});
    CHECK(status == 0U);
    const std::uint32_t handleD = guestRead32(memory, kHandlePtr);
    CHECK(handleD == kVfsFirstHandle);
    CHECK(guestRead32(memory, kIosb) == 0U);
    CHECK(guestRead32(memory, kIosb + 4U) == 1U);  // FILE_OPENED

    status = call(kOrdinalNtQueryInformationFile, {handleD, kIosb, kStdInfo, 24U, 5U});
    CHECK(status == 0U);
    CHECK(guestRead32(memory, kIosb) == 0U);
    CHECK(guestRead32(memory, kIosb + 4U) == 24U);
    CHECK(guestRead32(memory, kStdInfo + 0U) == 4096U);  // AllocationSize low
    CHECK(guestRead32(memory, kStdInfo + 4U) == 0U);
    CHECK(guestRead32(memory, kStdInfo + 8U) == hello.size());  // EndOfFile low
    CHECK(guestRead32(memory, kStdInfo + 12U) == 0U);
    CHECK(guestRead32(memory, kStdInfo + 16U) == 1U);  // NumberOfLinks
    CHECK(guestRead32(memory, kStdInfo + 20U) == 0U);  // DeletePending/Directory + padding

    // Buffer too small -> STATUS_INFO_LENGTH_MISMATCH.
    status = call(kOrdinalNtQueryInformationFile, {handleD, kIosb, kStdInfo, 16U, 5U});
    CHECK(status == 0xC0000004U);
    CHECK(guestRead32(memory, kIosb) == 0xC0000004U);
    CHECK(guestRead32(memory, kIosb + 4U) == 0U);

    // NtReadFile with NULL ByteOffset starts at position 0.
    status = call(kOrdinalNtReadFile, {handleD, 0U, 0U, 0U, kIosb, kBuf, 64U, 0U});
    CHECK(status == 0U);
    CHECK(guestRead32(memory, kIosb + 4U) == hello.size());
    CHECK(guestReadString(memory, kBuf, 5) == "HELLO");

    // Next sequential read is at EOF -> STATUS_END_OF_FILE, Information 0.
    status = call(kOrdinalNtReadFile, {handleD, 0U, 0U, 0U, kIosb, kBuf, 64U, 0U});
    CHECK(status == 0xC0000011U);
    CHECK(guestRead32(memory, kIosb) == 0xC0000011U);
    CHECK(guestRead32(memory, kIosb + 4U) == 0U);

    // Explicit ByteOffset read (offset 6, 5 bytes).
    CHECK(putGuest32(memory, kI64, 6U));
    CHECK(putGuest32(memory, kI64 + 4U, 0U));
    status = call(kOrdinalNtReadFile, {handleD, 0U, 0U, 0U, kIosb, kBuf, 5U, kI64});
    CHECK(status == 0U);
    CHECK(guestRead32(memory, kIosb + 4U) == 5U);
    CHECK(guestReadString(memory, kBuf, 5) == "UNIT ");

    // FilePositionInformation reflects the last read (offset 6 + 5).
    status = call(kOrdinalNtQueryInformationFile, {handleD, kIosb, kStdInfo, 8U, 14U});
    CHECK(status == 0U);
    CHECK(guestRead32(memory, kIosb + 4U) == 8U);
    CHECK(guestRead32(memory, kStdInfo) == 11U);
    CHECK(guestRead32(memory, kStdInfo + 4U) == 0U);

    // FileEndOfFileInformation and FileNetworkOpenInformation.
    status = call(kOrdinalNtQueryInformationFile, {handleD, kIosb, kStdInfo, 8U, 20U});
    CHECK(status == 0U);
    CHECK(guestRead32(memory, kStdInfo) == hello.size());
    status = call(kOrdinalNtQueryInformationFile, {handleD, kIosb, kStdInfo, 56U, 33U});
    CHECK(status == 0U);
    CHECK(guestRead32(memory, kIosb + 4U) == 56U);
    CHECK(guestRead32(memory, kStdInfo + 40U) == hello.size());
    CHECK((guestRead32(memory, kStdInfo + 48U) & 0x1U) != 0U);  // FILE_ATTRIBUTE_READONLY

    // FileBasicInformation / FileAccessInformation / FileInternalInformation / FileEaInformation.
    status = call(kOrdinalNtQueryInformationFile, {handleD, kIosb, kStdInfo, 40U, 4U});
    CHECK(status == 0U);
    CHECK(guestRead32(memory, kIosb + 4U) == 40U);
    CHECK(guestRead32(memory, kStdInfo + 4U) != 0U);  // CreationTime high
    CHECK((guestRead32(memory, kStdInfo + 32U) & 0x1U) != 0U);
    status = call(kOrdinalNtQueryInformationFile, {handleD, kIosb, kStdInfo, 4U, 8U});
    CHECK(status == 0U);
    CHECK(guestRead32(memory, kStdInfo) == 0x001F01FFU);
    status = call(kOrdinalNtQueryInformationFile, {handleD, kIosb, kStdInfo, 8U, 6U});
    CHECK(status == 0U);
    CHECK(guestRead32(memory, kStdInfo) == handleD);
    status = call(kOrdinalNtQueryInformationFile, {handleD, kIosb, kStdInfo, 4U, 7U});
    CHECK(status == 0U);
    CHECK(guestRead32(memory, kStdInfo) == 0U);
    status = call(kOrdinalNtQueryInformationFile, {handleD, kIosb, kStdInfo, 4U, 16U});
    CHECK(status == 0U);
    status = call(kOrdinalNtQueryInformationFile, {handleD, kIosb, kStdInfo, 4U, 17U});
    CHECK(status == 0U);

    // FileNameInformation: \??\D:\data\hello.txt (normalized case from the image).
    status = call(kOrdinalNtQueryInformationFile, {handleD, kIosb, kFileNameBuf, 128U, 9U});
    CHECK(status == 0U);
    const std::string expectedName = "\\??\\D:\\data\\hello.txt";
    CHECK(guestRead32(memory, kFileNameBuf) == expectedName.size());
    CHECK(guestReadString(memory, kFileNameBuf + 4U, expectedName.size()) == expectedName);
    CHECK(guestRead32(memory, kIosb + 4U) == 4U + expectedName.size());
    // Name too large for the buffer -> STATUS_BUFFER_OVERFLOW with truncated copy.
    status = call(kOrdinalNtQueryInformationFile, {handleD, kIosb, kFileNameBuf, 10U, 9U});
    CHECK(status == 0x80000005U);
    CHECK(guestRead32(memory, kIosb + 4U) == 10U);

    // Unsupported class.
    status = call(kOrdinalNtQueryInformationFile, {handleD, kIosb, kStdInfo, 64U, 1U});
    CHECK(status == 0xC00000BBU);

    // Writing through a read-only D:\ handle is denied.
    status = call(kOrdinalNtWriteFile, {handleD, 0U, 0U, 0U, kIosb, kBuf, 4U, 0U});
    CHECK(status == 0xC0000022U);
    CHECK(guestRead32(memory, kIosb) == 0xC0000022U);

    CHECK(call(kOrdinalNtClose, {handleD}) == 0U);
    CHECK(call(kOrdinalNtClose, {handleD}) == 0xC0000008U);

    // --- D:\ error paths ---
    putObject("D:\\data\\new.txt");
    status = call(kOrdinalNtCreateFile, {kHandlePtr, 0xC0000000U, kOa, kIosb, 0U, 0x80U, 1U, 2U, 0x60U});
    CHECK(status == 0xC0000022U);  // FILE_CREATE is denied on read-only drive D
    CHECK(guestRead32(memory, kHandlePtr) == 0U);
    CHECK(guestRead32(memory, kIosb) == 0xC0000022U);
    putObject("D:\\data\\missing.txt");
    status = call(kOrdinalNtCreateFile, {kHandlePtr, 0x80000000U, kOa, kIosb, 0U, 0x80U, 1U, 1U, 0x60U});
    CHECK(status == 0xC0000034U);
    putObject("D:\\data\\missing.txt");
    status = call(kOrdinalNtOpenFile, {kHandlePtr, 0x80000000U, kOa, kIosb, 1U, 0x60U});
    CHECK(status == 0xC0000034U);
    putObject("D:\\..\\escape.txt");
    status = call(kOrdinalNtOpenFile, {kHandlePtr, 0x80000000U, kOa, kIosb, 1U, 0x60U});
    CHECK(status == 0xC0000033U);  // OBJECT_NAME_INVALID
    putObject("D:\\data");
    status = call(kOrdinalNtOpenFile, {kHandlePtr, 0x80000000U, kOa, kIosb, 1U, 0x60U});
    CHECK(status == 0xC00000BAU);  // FILE_IS_A_DIRECTORY
    putObject("D:\\data");
    status = call(kOrdinalNtCreateFile, {kHandlePtr, 0x80000000U, kOa, kIosb, 0U, 0x80U, 1U, 1U, 0x21U});
    CHECK(status == 0xC00000BBU);  // FILE_DIRECTORY_FILE unsupported
    // Empty file reads as EOF immediately.
    putObject("D:\\data\\empty.txt");
    status = call(kOrdinalNtOpenFile, {kHandlePtr, 0x80000000U, kOa, kIosb, 1U, 0x60U});
    CHECK(status == 0U);
    const std::uint32_t emptyHandle = guestRead32(memory, kHandlePtr);
    status = call(kOrdinalNtReadFile, {emptyHandle, 0U, 0U, 0U, kIosb, kBuf, 16U, 0U});
    CHECK(status == 0xC0000011U);
    CHECK(guestRead32(memory, kIosb + 4U) == 0U);
    CHECK(call(kOrdinalNtClose, {emptyHandle}) == 0U);
    // Nested file through the device alias \Device\CdRom0.
    putObject("\\Device\\CdRom0\\data\\sub\\deep.bin");
    status = call(kOrdinalNtOpenFile, {kHandlePtr, 0x80000000U, kOa, kIosb, 1U, 0x60U});
    CHECK(status == 0U);
    const std::uint32_t deepHandle = guestRead32(memory, kHandlePtr);
    CHECK(guestRead32(memory, kIosb + 4U) == 1U);
    status = call(kOrdinalNtReadFile, {deepHandle, 0U, 0U, 0U, kIosb, kBuf, 8U, 0U});
    CHECK(status == 0U);
    CHECK(guestRead32(memory, kIosb + 4U) == 4U);
    CHECK(guestRead32(memory, kBuf) == 0x03020100U);
    CHECK(call(kOrdinalNtClose, {deepHandle}) == 0U);

    // --- U:\ create / write / query / reopen / read / permission checks ---
    putObject("U:\\TDATA\\4d530004\\save.bin");
    status = call(kOrdinalNtCreateFile, {kHandlePtr, 0xC0000000U, kOa, kIosb, 0U, 0x80U, 0U, 5U, 0x60U});
    CHECK(status == 0U);
    const std::uint32_t saveHandle = guestRead32(memory, kHandlePtr);
    CHECK(guestRead32(memory, kIosb + 4U) == 2U);  // FILE_CREATED
    const std::string payload = "CAIRNX-SAVE-0001";
    putString(kBuf, payload);
    status = call(kOrdinalNtWriteFile,
                  {saveHandle, 0U, 0U, 0U, kIosb, kBuf, static_cast<std::uint32_t>(payload.size()), 0U});
    CHECK(status == 0U);
    CHECK(guestRead32(memory, kIosb + 4U) == payload.size());
    status = call(kOrdinalNtQueryInformationFile, {saveHandle, kIosb, kStdInfo, 24U, 5U});
    CHECK(status == 0U);
    CHECK(guestRead32(memory, kStdInfo + 8U) == payload.size());
    CHECK(guestRead32(memory, kStdInfo + 0U) == 4096U);
    // FileBasicInformation on a writable T:/U: file has no READONLY bit.
    status = call(kOrdinalNtQueryInformationFile, {saveHandle, kIosb, kStdInfo, 40U, 4U});
    CHECK(status == 0U);
    CHECK(guestRead32(memory, kStdInfo + 32U) == 0x20U);
    // Overwrite at explicit offset 7 with a short slice.
    CHECK(putGuest32(memory, kI64, 7U));
    CHECK(putGuest32(memory, kI64 + 4U, 0U));
    status = call(kOrdinalNtWriteFile, {saveHandle, 0U, 0U, 0U, kIosb, kBuf, 4U, kI64});
    CHECK(status == 0U);
    CHECK(guestRead32(memory, kIosb + 4U) == 4U);
    // FilePositionInformation reflects the write end (7 + 4 = 11).
    status = call(kOrdinalNtQueryInformationFile, {saveHandle, kIosb, kStdInfo, 8U, 14U});
    CHECK(status == 0U);
    CHECK(guestRead32(memory, kStdInfo) == 11U);
    CHECK(call(kOrdinalNtClose, {saveHandle}) == 0U);

    putObject("u:/tdata/4D530004/SAVE.BIN");
    status = call(kOrdinalNtOpenFile, {kHandlePtr, 0x80000000U, kOa, kIosb, 1U, 0x60U});
    CHECK(status == 0U);
    const std::uint32_t reopenHandle = guestRead32(memory, kHandlePtr);
    status = call(kOrdinalNtReadFile, {reopenHandle, 0U, 0U, 0U, kIosb, kBuf, 64U, 0U});
    CHECK(status == 0U);
    CHECK(guestRead32(memory, kIosb + 4U) == payload.size());
    // Bytes 7..10 were overwritten with "CAIR" (payload[0..3]).
    CHECK(guestReadString(memory, kBuf, payload.size()) == "CAIRNX-CAIR-0001");
    status = call(kOrdinalNtWriteFile, {reopenHandle, 0U, 0U, 0U, kIosb, kBuf, 4U, 0U});
    CHECK(status == 0xC0000022U);  // read-only handle
    CHECK(call(kOrdinalNtClose, {reopenHandle}) == 0U);

    std::vector<std::byte> stored;
    CHECK(vfs.readMemoryFile('U', "tdata/4d530004/save.bin", stored));
    CHECK(stored.size() == payload.size());
    CHECK(vfs.memoryFileCount('U') == 1U);
    CHECK(vfs.memoryFileCount('T') == 0U);

    // Missing U: file, existing file with FILE_CREATE, invalid handles, bad buffers.
    putObject("U:\\missing.bin");
    status = call(kOrdinalNtCreateFile, {kHandlePtr, 0x80000000U, kOa, kIosb, 0U, 0x80U, 0U, 1U, 0x60U});
    CHECK(status == 0xC0000034U);
    putObject("U:\\TDATA\\4d530004\\save.bin");
    status = call(kOrdinalNtCreateFile, {kHandlePtr, 0xC0000000U, kOa, kIosb, 0U, 0x80U, 0U, 2U, 0x60U});
    CHECK(status == 0xC0000035U);  // OBJECT_NAME_COLLISION
    status = call(kOrdinalNtReadFile, {0x777U, 0U, 0U, 0U, kIosb, kBuf, 4U, 0U});
    CHECK(status == 0xC0000008U);
    status = call(kOrdinalNtWriteFile, {0x777U, 0U, 0U, 0U, kIosb, kBuf, 4U, 0U});
    CHECK(status == 0xC0000008U);
    status = call(kOrdinalNtQueryInformationFile, {0x777U, kIosb, kStdInfo, 24U, 5U});
    CHECK(status == 0xC0000008U);
    // Invalid ObjectAttributes / NULL FileHandle.
    status = call(kOrdinalNtCreateFile, {kHandlePtr, 0x80000000U, 0U, kIosb, 0U, 0x80U, 0U, 1U, 0x60U});
    CHECK(status == 0xC000000DU);
    putObject("D:\\data\\hello.txt");
    status = call(kOrdinalNtCreateFile, {0U, 0x80000000U, kOa, kIosb, 0U, 0x80U, 0U, 1U, 0x60U});
    CHECK(status == 0xC000000DU);
    // Invalid disposition value.
    status = call(kOrdinalNtCreateFile, {kHandlePtr, 0x80000000U, kOa, kIosb, 0U, 0x80U, 0U, 9U, 0x60U});
    CHECK(status == 0xC000000DU);

    // Bad guest buffers return STATUS_ACCESS_VIOLATION instead of crashing.
    putObject("U:\\write.bin");
    status = call(kOrdinalNtCreateFile, {kHandlePtr, 0xC0000000U, kOa, kIosb, 0U, 0x80U, 0U, 2U, 0x60U});
    CHECK(status == 0U);
    const std::uint32_t writeHandle = guestRead32(memory, kHandlePtr);
    putString(kBuf, "ABCD");
    status = call(kOrdinalNtWriteFile, {writeHandle, 0U, 0U, 0U, kIosb, kBuf, 4U, 0U});
    CHECK(status == 0U);
    status = call(kOrdinalNtWriteFile, {writeHandle, 0U, 0U, 0U, kIosb, 0xFFFFFFF0U, 64U, 0U});
    CHECK(status == 0xC0000005U);
    CHECK(guestRead32(memory, kIosb) == 0xC0000005U);
    CHECK(call(kOrdinalNtClose, {writeHandle}) == 0U);
    putObject("U:\\write.bin");
    status = call(kOrdinalNtOpenFile, {kHandlePtr, 0x80000000U, kOa, kIosb, 1U, 0x60U});
    CHECK(status == 0U);
    const std::uint32_t readHandle = guestRead32(memory, kHandlePtr);
    putString(kBuf, "XXXX");
    status = call(kOrdinalNtReadFile, {readHandle, 0U, 0U, 0U, kIosb, 0xFFFFFFF0U, 4U, 0U});
    CHECK(status == 0xC0000005U);
    // Position is restored after a failed read buffer, so a retry reads from 0.
    status = call(kOrdinalNtReadFile, {readHandle, 0U, 0U, 0U, kIosb, kBuf, 4U, 0U});
    CHECK(status == 0U);
    CHECK(guestRead32(memory, kIosb + 4U) == 4U);
    CHECK(guestReadString(memory, kBuf, 4) == "ABCD");
    CHECK(call(kOrdinalNtClose, {readHandle}) == 0U);

    // 16 MiB cap surfaces as STATUS_DISK_FULL.
    putObject("U:\\huge.bin");
    status = call(kOrdinalNtCreateFile, {kHandlePtr, 0xC0000000U, kOa, kIosb, 0U, 0x80U, 0U, 5U, 0x60U});
    CHECK(status == 0U);
    const std::uint32_t hugeHandle = guestRead32(memory, kHandlePtr);
    putString(kBuf, "0123456789ABCDEF");
    CHECK(putGuest32(memory, kI64, 16U * 1024U * 1024U));
    CHECK(putGuest32(memory, kI64 + 4U, 0U));
    status = call(kOrdinalNtWriteFile, {hugeHandle, 0U, 0U, 0U, kIosb, kBuf, 16U, kI64});
    CHECK(status == 0xC000007FU);
    CHECK(call(kOrdinalNtClose, {hugeHandle}) == 0U);

    // Log lines: [FILE] prefix for every implemented file call.
    const std::vector<std::string>& logs = hle.logs();
    CHECK(hasLogLine(logs, "[FILE] NtCreateFile(\"\\??\\D:\\Data\\HELLO.TXT\""));
    CHECK(hasLogLine(logs, "[FILE] NtOpenFile("));
    CHECK(hasLogLine(logs, "[FILE] NtReadFile("));
    CHECK(hasLogLine(logs, "[FILE] NtWriteFile("));
    CHECK(hasLogLine(logs, "[FILE] NtQueryInformationFile("));
    CHECK(hasLogLine(logs, "[FILE] NtClose("));
}

void testVfsGuestProgramAndSession() {
    const std::string hello = "HELLO FROM XISO VFS!\n";
    std::vector<std::byte> helloBytes = bytesOfString(hello);
    helloBytes.push_back(std::byte{0});
    const std::string payload = "CAIRNX-SAVE-0001";
    const std::vector<std::uint32_t> ordinals = {8, 49, 190, 219, 236, 211, 187, 126, 127, 128, 108, 145, 138, 99, 298, 320};
    const std::vector<std::pair<std::uint32_t, std::string>> strings = {
        {kVfsStrBanner, "CAIRNX VFS demo guest\n"},
        {kVfsStrPathD, "D:\\data\\hello.txt"},
        {kVfsStrPathU, "U:\\save.bin"},
        {kVfsStrPayload, payload},
        {kVfsStrFmtRead, "read: %s\n"},
        {kVfsStrFmtSize, "size=%d\n"},
        {kVfsStrFmtQpf, "qpf=%u\n"},
        {kVfsStrFmtSlice, "slice: %s\n"},
        {kVfsStrFmtReadback, "readback: %s\n"},
        {kVfsStrFmtFail, "VFS demo FAIL eax=0x%X\n"},
        {kVfsStrFmtOk, "VFS demo OK\n"},
        {kVfsStrFmtEvent, "event ok\n"},
        {kVfsStrFmtCopy, "copy: %s\n"},
    };
    const std::vector<std::byte> code =
        buildVfsDemoProgram(static_cast<std::uint32_t>(helloBytes.size()),
                            static_cast<std::uint32_t>(payload.size()));
    CHECK(code.size() < 0xE00U);
    const std::vector<std::byte> xbe = buildRunnableXbe(code, ordinals, strings);
    const std::vector<XisoTreeSpec> specs = {
        {"default.xbe", xbe},
        {"data/hello.txt", helloBytes},
        {"readme.txt", bytesOfString("root readme")},
    };

    // --- batch runFromReader on the synthetic .xiso ---
    const std::vector<std::byte> image = buildTreeXisoImage(specs);
    const MemoryReader reader(spanOf(image));
    const RunResult result = runFromReader(reader, "CAIRNX-VFS-Demo.xiso", 2000000ULL);
    CHECK(result.ok);
    CHECK(result.loaded);
    CHECK(result.halted);
    CHECK(result.format == "XISO");
    CHECK(result.exitReason == "halted");
    CHECK(result.error.empty());
    CHECK(result.vfsMounted);
    CHECK(result.vfsFileCount == 3U);
    CHECK(logContains(result, "[VFS] mount D:\\ (.xiso read-only, 3 files)"));
    CHECK(logContains(result, "[VFS] mount T:\\ and U:\\ (in-memory, 16 MiB per-file limit)"));
    CHECK(logContains(result, "CAIRNX VFS demo guest"));
    CHECK(logContains(result, "size=22"));
    CHECK(logContains(result, "read: HELLO FROM XISO VFS!"));
    CHECK(logContains(result, "slice: ROM X"));
    CHECK(logContains(result, "qpf=733333333"));
    CHECK(logContains(result, "event ok"));
    CHECK(logContains(result, "readback: CAIRNX-SAVE-0001"));
    CHECK(logContains(result, "copy: CAIRNX-SAVE-0001"));
    CHECK(logContains(result, "VFS demo OK"));
    CHECK(!logContains(result, "VFS demo FAIL"));
    CHECK(logContains(result, "[FILE] NtCreateFile(\"D:\\data\\hello.txt\""));
    CHECK(logContains(result, "[FILE] NtOpenFile(") == false);  // demo uses NtCreateFile only
    CHECK(logContains(result, "[FILE] NtReadFile("));
    CHECK(logContains(result, "[FILE] NtWriteFile("));
    CHECK(logContains(result, "[FILE] NtQueryInformationFile("));
    CHECK(logContains(result, "[FILE] NtClose("));
    const std::string json = toJson(result);
    CHECK(hasSubstring(json, "\"vfsMounted\":true"));
    CHECK(hasSubstring(json, "\"vfsFileCount\":3"));
    CHECK(hasSubstring(toText(result), "VFS: D:\\ mounted (3 files)"));

    // --- live RuntimeSession: the same guest program on a live session ---
    {
        RuntimeSession session;
        CHECK(session.start(reader, "CAIRNX-VFS-Demo.xiso"));
        CHECK(session.result().vfsMounted);
        CHECK(session.result().vfsFileCount == 3U);
        CHECK(session.vfs().discMounted());
        CHECK(session.vfs().discFileCount() == 3U);
        int batches = 0;
        while (session.step(5000) && batches < 100000) {
            ++batches;
        }
        CHECK(batches < 100000);
        CHECK(!session.isRunning());
        CHECK(session.result().halted);
        std::vector<std::string> logs = session.drainNewLogs();
        CHECK(hasLogLine(logs, "[VFS] mount D:\\ (.xiso read-only, 3 files)"));
        CHECK(hasLogLine(logs, "VFS demo OK"));
        CHECK(hasLogLine(logs, "readback: CAIRNX-SAVE-0001"));
        CHECK(hasLogLine(logs, "[FILE] NtWriteFile("));
        CHECK(session.drainNewLogs().empty());
        std::vector<std::byte> saved;
        CHECK(session.vfs().readMemoryFile('U', "save.bin", saved));
        CHECK(saved.size() == payload.size());
        std::string savedText;
        for (const std::byte b : saved) {
            savedText.push_back(static_cast<char>(std::to_integer<unsigned char>(b)));
        }
        CHECK(savedText == payload);
        CHECK(session.vfs().stat("D:\\data\\hello.txt").size == helloBytes.size());
        CHECK(session.vfs().memoryFileCount('T') == 0U);
        // A second start resets the VFS (U:\ save from the previous run is gone).
        CHECK(session.start(reader, "again.xiso"));
        CHECK(session.vfs().memoryFileCount('U') == 0U);
        CHECK(session.vfs().discMounted());
        CHECK(session.vfs().discFileCount() == 3U);
    }

    // --- startOwned keeps a reader that would otherwise be temporary ---
    {
        std::vector<std::byte> heapImage = buildTreeXisoImage(specs);
        RuntimeSession session;
        auto owned = std::make_unique<MemoryReader>(spanOf(heapImage));
        CHECK(session.startOwned(std::move(owned), "owned.xiso"));
        CHECK(session.result().vfsMounted);
        CHECK(session.vfs().discFileCount() == 3U);
        int batches = 0;
        while (session.step(5000) && batches < 100000) {
            ++batches;
        }
        CHECK(batches < 100000);
        CHECK(session.result().halted);
        CHECK(hasLogLine(session.logs(), "VFS demo OK"));
        std::vector<std::byte> saved;
        CHECK(session.vfs().readMemoryFile('U', "save.bin", saved));
        CHECK(saved.size() == payload.size());
        CHECK(session.vfs().stat("D:\\data\\hello.txt").exists);
        // startOwned with a null reader fails cleanly.
        RuntimeSession other;
        std::string error;
        CHECK(!other.startOwned(nullptr, "null.xiso", &error));
        CHECK(!error.empty());
    }

    // --- plain .xbe: D:\ stays unmounted, no [VFS] mount lines ---
    {
        const std::vector<std::byte> xbeOnly = buildRunnableXbe(
            buildHelloProgram(), {8, 165, 171, 49},
            {{kHelloStringVa, "Hello from CAIRNX!\n"},
             {kFmtStringVa, "alloc ok, sum=%d (0x%X) 100%%\n"},
             {kFmt2StringVa, "vals: %s|%d|%u|%x|%X|%%\n"},
             {kStr2Va, "cairn"}});
        const MemoryReader xbeReader(spanOf(xbeOnly));
        const RunResult plain = runFromReader(xbeReader, "hello.xbe");
        CHECK(plain.halted);
        CHECK(!plain.vfsMounted);
        CHECK(plain.vfsFileCount == 0U);
        CHECK(!logContains(plain, "[VFS]"));
    }

    // --- file calls without an attached VFS return STATUS_NOT_SUPPORTED ---
    {
        GuestMemory memory;
        CpuState cpu;
        KernelHle hle(memory, cpu, 0x40000U, kTrampolineBase, 64);
        constexpr std::uint32_t kFrame = 0x03FFFF00U;
        cpu.esp = kFrame;
        putGuest32(memory, kFrame, 0x1000U);
        putGuest32(memory, kFrame + 4U, 0x1100U);
        for (std::uint32_t i = 1; i < 9; ++i) {
            putGuest32(memory, kFrame + 4U + i * 4U, 0U);
        }
        const KernelHle::DispatchResult r = hle.dispatch(kOrdinalNtCreateFile);
        CHECK(r.exit == ExitReason::None);
        CHECK(cpu.eax == 0xC00000BBU);
    }
}

std::vector<std::byte> buildAudioGuestProgram() {
    CodeBuilder b;
    constexpr std::uint32_t kPcmAddr = 0x00900000U;
    // Write 8 stereo frames of constant PCM (L = 4000, R = -4000):
    // dword 0xF0600FA0 = L 0x0FA0 (4000) | R 0xF060 (-4000) << 16.
    for (int i = 0; i < 8; ++i) {
        b.emitBytes({0xC7, 0x05});
        b.emit32(kPcmAddr + static_cast<std::uint32_t>(i) * 4U);
        b.emit32(0xF0600FA0U);
    }
    // CairnAudioSubmit(kPcmAddr, 8, 48000) through kernel thunk slot 0 (0x12000).
    b.emit8(0x68);
    b.emit32(48000U);
    b.emit8(0x68);
    b.emit32(8U);
    b.emit8(0x68);
    b.emit32(kPcmAddr);
    b.emitBytes({0xFF, 0x15});
    b.emit32(0x12000U);
    // stdcall hooks pop their own arguments (finishStdCall), no add esp here.
    // CairnAudioTone(880, 50) through kernel thunk slot 1 (0x12004).
    b.emit8(0x68);
    b.emit32(50U);
    b.emit8(0x68);
    b.emit32(880U);
    b.emitBytes({0xFF, 0x15});
    b.emit32(0x12004U);
    // CairnFramePattern(0) through kernel thunk slot 2 (0x12008).
    b.emitBytes({0x6A, 0x00, 0xFF, 0x15});
    b.emit32(0x12008U);
    // HalReturnToFirmware(0) through kernel thunk slot 3 (0x1200C).
    b.emitBytes({0x6A, 0x00, 0xFF, 0x15});
    b.emit32(0x1200CU);
    b.emit8(0xF4);  // hlt (unreachable)
    return b.bytes;
}

void testAudioBuffer() {
    // --- defaults and capacity clamping ---
    {
        AudioBuffer audio;
        CHECK(audio.capacityFrames() == AudioBuffer::kDefaultCapacityFrames);
        CHECK(audio.availableFrames() == 0U);
        CHECK(audio.freeFrames() == audio.capacityFrames());
        CHECK(audio.volume() == 1.0f);
        CHECK(!audio.muted());
        CHECK(audio.writtenFrames() == 0U);
        CHECK(audio.readFrames() == 0U);
        CHECK(audio.overrunFrames() == 0U);
        CHECK(audio.underrunFrames() == 0U);
        AudioBuffer tiny(4);
        CHECK(tiny.capacityFrames() == AudioBuffer::kMinCapacityFrames);
        AudioBuffer huge(100000000);
        CHECK(huge.capacityFrames() == AudioBuffer::kMaxCapacityFrames);
    }

    // --- basic write/read, underrun silence fill ---
    {
        AudioBuffer audio(512);
        std::vector<int16_t> input(100 * 2);
        for (int i = 0; i < 100; ++i) {
            input[i * 2] = static_cast<int16_t>(i * 100 + 1);
            input[i * 2 + 1] = static_cast<int16_t>(-(i * 100 + 1));
        }
        CHECK(audio.writeSamples(input.data(), 100) == 100U);
        CHECK(audio.availableFrames() == 100U);
        CHECK(audio.freeFrames() == 412U);
        CHECK(audio.writtenFrames() == 100U);
        CHECK(audio.overrunFrames() == 0U);

        std::vector<int16_t> out(160 * 2, 12345);
        CHECK(audio.readSamples(out.data(), 60) == 60U);
        bool firstOk = true;
        for (int i = 0; i < 60; ++i) {
            if (out[i * 2] != input[i * 2] || out[i * 2 + 1] != input[i * 2 + 1]) {
                firstOk = false;
            }
        }
        CHECK(firstOk);
        CHECK(audio.availableFrames() == 40U);

        // Asking for 100 frames with only 40 left fills 60 frames with silence.
        std::fill(out.begin(), out.end(), static_cast<int16_t>(777));
        CHECK(audio.readSamples(out.data(), 100) == 40U);
        bool tailOk = true;
        for (int i = 0; i < 40; ++i) {
            if (out[i * 2] != input[(60 + i) * 2] ||
                out[i * 2 + 1] != input[(60 + i) * 2 + 1]) {
                tailOk = false;
            }
        }
        CHECK(tailOk);
        bool silenceOk = true;
        for (std::size_t i = 40 * 2; i < 100 * 2; ++i) {
            if (out[i] != 0) {
                silenceOk = false;
            }
        }
        CHECK(silenceOk);
        CHECK(out[100 * 2] == 777);  // beyond the requested range stays untouched
        CHECK(audio.underrunFrames() == 60U);
        CHECK(audio.readFrames() == 100U);
        CHECK(audio.availableFrames() == 0U);
        CHECK(audio.writeSamples(nullptr, 10) == 0U);
        CHECK(audio.readSamples(nullptr, 10) == 0U);
        CHECK(audio.writeSamples(input.data(), 0) == 0U);
        CHECK(audio.readSamples(out.data(), 0) == 0U);
    }

    // --- ring wraparound ---
    {
        AudioBuffer audio(256);
        auto fill = [](std::vector<int16_t>& buffer, std::uint32_t startFrame, std::size_t frames) {
            buffer.resize(frames * 2);
            for (std::size_t i = 0; i < frames; ++i) {
                const std::uint32_t seq = (startFrame + static_cast<std::uint32_t>(i)) % 30000U;
                buffer[i * 2] = static_cast<int16_t>(seq);
                buffer[i * 2 + 1] = static_cast<int16_t>(seq + 1U);
            }
        };
        std::vector<int16_t> chunk;
        fill(chunk, 0, 200);
        CHECK(audio.writeSamples(chunk.data(), 200) == 200U);
        std::vector<int16_t> scratch(150 * 2);
        CHECK(audio.readSamples(scratch.data(), 150) == 150U);
        CHECK(audio.availableFrames() == 50U);
        fill(chunk, 200, 180);
        CHECK(audio.writeSamples(chunk.data(), 180) == 180U);
        CHECK(audio.availableFrames() == 230U);
        std::vector<int16_t> out(230 * 2);
        CHECK(audio.readSamples(out.data(), 230) == 230U);
        bool wrapOk = true;
        for (int i = 0; i < 230; ++i) {
            const std::uint32_t seq = static_cast<std::uint32_t>((150 + i) % 30000);
            if (out[i * 2] != static_cast<int16_t>(seq) ||
                out[i * 2 + 1] != static_cast<int16_t>(seq + 1U)) {
                wrapOk = false;
            }
        }
        CHECK(wrapOk);
        CHECK(audio.availableFrames() == 0U);
    }

    // --- overrun accounting ---
    {
        AudioBuffer audio(256);
        std::vector<int16_t> input(300 * 2, 1234);
        CHECK(audio.writeSamples(input.data(), 300) == 256U);
        CHECK(audio.overrunFrames() == 44U);
        CHECK(audio.writtenFrames() == 256U);
        CHECK(audio.availableFrames() == 256U);
        CHECK(audio.freeFrames() == 0U);
        CHECK(audio.writeSamples(input.data(), 10) == 0U);
        CHECK(audio.overrunFrames() == 54U);
        std::vector<int16_t> out(100 * 2);
        CHECK(audio.readSamples(out.data(), 100) == 100U);
        CHECK(audio.writeSamples(input.data(), 100) == 100U);
        CHECK(audio.availableFrames() == 256U);
    }

    // --- gain / mute ---
    {
        AudioBuffer audio(256);
        std::vector<int16_t> in(10 * 2);
        for (int i = 0; i < 10; ++i) {
            in[i * 2] = 1000;
            in[i * 2 + 1] = -1000;
        }
        audio.setVolume(0.5f);
        CHECK(audio.volume() == 0.5f);
        CHECK(audio.writeSamples(in.data(), 10) == 10U);
        std::vector<int16_t> out(10 * 2, 0);
        CHECK(audio.readSamples(out.data(), 10) == 10U);
        CHECK(out[0] == 500 && out[1] == -500);
        CHECK(out[18] == 500 && out[19] == -500);

        audio.setMuted(true);
        CHECK(audio.muted());
        CHECK(audio.writeSamples(in.data(), 10) == 10U);
        std::fill(out.begin(), out.end(), static_cast<int16_t>(99));
        CHECK(audio.readSamples(out.data(), 10) == 10U);  // real frames, muted output
        bool mutedOk = true;
        for (std::int16_t sample : out) {
            if (sample != 0) {
                mutedOk = false;
            }
        }
        CHECK(mutedOk);
        audio.setMuted(false);

        audio.setVolume(2.5f);
        CHECK(audio.volume() == 1.0f);
        audio.setVolume(-1.0f);
        CHECK(audio.volume() == 0.0f);
        audio.setVolume(std::numeric_limits<float>::quiet_NaN());
        CHECK(audio.volume() == 0.0f);
        audio.setVolume(1.0f);

        std::int16_t block[4] = {1000, -1000, 32767, -32768};
        AudioBuffer::applyGain(block, 2, 0.5f, false);
        CHECK(block[0] == 500);
        CHECK(block[1] == -500);
        CHECK(block[2] == 16384);  // 16383.5 rounded half away from zero
        CHECK(block[3] == -16384);
        AudioBuffer::applyGain(block, 2, 0.5f, true);
        CHECK(block[0] == 0 && block[1] == 0 && block[2] == 0 && block[3] == 0);
        std::int16_t block2[4] = {1000, -1000, 32767, -32768};
        AudioBuffer::applyGain(block2, 2, 1.0f, false);
        CHECK(block2[0] == 1000 && block2[3] == -32768);
        AudioBuffer::applyGain(block2, 2, 0.0f, false);
        CHECK(block2[2] == 0);
    }

    // --- tone generators ---
    {
        std::vector<int16_t> tone(48000 * 2, 0);
        AudioBuffer::generateTone(tone.data(), 48000, 440, 48000, false, 0.5f);
        int peak = 0;
        int nonzero = 0;
        int crossings = 0;
        bool stereo = true;
        for (int i = 0; i < 48000; ++i) {
            const int l = tone[i * 2];
            if (l != tone[i * 2 + 1]) {
                stereo = false;
            }
            if (l != 0) {
                ++nonzero;
            }
            peak = std::max(peak, std::abs(l));
            if (i > 0 && tone[(i - 1) * 2] <= 0 && l > 0) {
                ++crossings;
            }
        }
        CHECK(stereo);
        CHECK(nonzero > 47000);
        CHECK(peak >= 16380 && peak <= 16385);
        CHECK(crossings >= 439 && crossings <= 441);

        std::vector<int16_t> square(4800 * 2, 0);
        AudioBuffer::generateTone(square.data(), 4800, 1000, 48000, true, 0.25f);
        bool squareOk = true;
        int squareCrossings = 0;
        for (int i = 0; i < 4800; ++i) {
            const int l = square[i * 2];
            if (l != 8192 && l != -8192 && l != 0) {  // 0.25 * 32767 = 8191.75 -> 8192
                squareOk = false;
            }
            if (i > 0 && square[(i - 1) * 2] <= 0 && l > 0) {
                ++squareCrossings;
            }
        }
        CHECK(squareOk);
        CHECK(squareCrossings >= 97 && squareCrossings <= 100);

        std::vector<int16_t> zero(64 * 2, 7);
        AudioBuffer::generateTone(zero.data(), 64, 0, 48000, false, 0.5f);
        bool zeroOk = true;
        for (std::int16_t sample : zero) {
            if (sample != 0) {
                zeroOk = false;
            }
        }
        CHECK(zeroOk);
    }

    // --- generateTestTone into the ring ---
    {
        AudioBuffer audio(48000);
        CHECK(audio.generateTestTone(440, 0) == 0U);
        CHECK(audio.availableFrames() == 0U);
        CHECK(audio.generateTestTone(440, 1) == 48U);
        CHECK(audio.availableFrames() == 48U);
        audio.reset();
        const std::size_t written = audio.generateTestTone(440, 200);
        CHECK(written == 9600U);
        CHECK(audio.availableFrames() == 9600U);
        std::vector<int16_t> out(9600 * 2, 0);
        CHECK(audio.readSamples(out.data(), 9600) == 9600U);
        int nonzero = 0;
        int peak = 0;
        int crossings = 0;
        bool stereo = true;
        for (int i = 0; i < 9600; ++i) {
            const int l = out[i * 2];
            if (l != out[i * 2 + 1]) {
                stereo = false;
            }
            if (l != 0) {
                ++nonzero;
            }
            peak = std::max(peak, std::abs(l));
            if (i > 0 && out[(i - 1) * 2] <= 0 && l > 0) {
                ++crossings;
            }
        }
        CHECK(stereo);
        CHECK(nonzero > 9000);
        CHECK(peak >= 11460 && peak <= 11475);  // 0.35 * 32767 = 11468.45
        CHECK(crossings >= 87 && crossings <= 89);  // 440 Hz * 0.2 s = 88 cycles

        AudioBuffer small(1000);
        CHECK(small.generateTestTone(440, 1000) == 1000U);  // wants 48000 frames
        CHECK(small.overrunFrames() == 47000U);
    }

    // --- reset keeps gain settings ---
    {
        AudioBuffer audio(512);
        std::vector<int16_t> in(10 * 2, 100);
        audio.setVolume(0.25f);
        audio.setMuted(true);
        audio.writeSamples(in.data(), 10);
        std::vector<int16_t> out(2 * 2);
        audio.readSamples(out.data(), 2);
        audio.reset();
        CHECK(audio.availableFrames() == 0U);
        CHECK(audio.writtenFrames() == 0U);
        CHECK(audio.readFrames() == 0U);
        CHECK(audio.underrunFrames() == 0U);
        CHECK(audio.overrunFrames() == 0U);
        CHECK(audio.volume() == 0.25f);
        CHECK(audio.muted());
    }

    // --- linear resampler helper ---
    {
        std::vector<int16_t> input(100 * 2);
        for (int i = 0; i < 100; ++i) {
            input[i * 2] = static_cast<int16_t>(i * 200);
            input[i * 2 + 1] = static_cast<int16_t>(-i * 200);
        }
        const std::vector<int16_t> same = resampleStereoLinear(input.data(), 100, 48000, 48000);
        CHECK(same.size() == input.size());
        CHECK(same == input);
        const std::vector<int16_t> up = resampleStereoLinear(input.data(), 100, 24000, 48000);
        CHECK(up.size() == 200U * 2U);
        CHECK(up[0] == 0 && up[1] == 0);
        CHECK(up[2] == 100 && up[3] == -100);  // midpoint between frames 0 and 1
        CHECK(up[4] == 200 && up[5] == -200);  // frame 1
        CHECK(up[6] == 300 && up[7] == -300);  // midpoint between frames 1 and 2
        CHECK(up[199 * 2] == 19800 && up[199 * 2 + 1] == -19800);
        const std::vector<int16_t> down = resampleStereoLinear(input.data(), 100, 48000, 24000);
        CHECK(down.size() == 50U * 2U);
        CHECK(down[0] == 0);
        CHECK(down[2] == 400);  // source position 2.0
        CHECK(resampleStereoLinear(nullptr, 10, 48000).empty());
        CHECK(resampleStereoLinear(input.data(), 0, 48000).empty());
        CHECK(resampleStereoLinear(input.data(), 10, 0).empty());
        CHECK(resampleStereoLinear(input.data(), 1, 48000, 8000).empty());
    }

    // --- ApuState minimal register placeholder ---
    {
        ApuState apu;
        CHECK(apu.enabled());
        CHECK(!apu.globalMute());
        CHECK(!apu.attached());
        CHECK(apu.sampleRate() == 48000U);
        CHECK(apu.pcmOutVolume() == 0xFFFFFFFFU);
        CHECK(apu.readRegister(ApuState::kRegControl) == 1U);
        CHECK(apu.readRegister(ApuState::kRegStatus) == 0U);
        apu.setAttached(true);
        CHECK(apu.attached());
        CHECK(apu.readRegister(ApuState::kRegStatus) == 1U);
        CHECK(apu.writeRegister(ApuState::kRegControl, 0xFFFF3U));  // masked to 2 bits
        CHECK(apu.readRegister(ApuState::kRegControl) == 3U);
        CHECK(apu.enabled());
        CHECK(apu.globalMute());
        apu.setGlobalMute(false);
        CHECK(!apu.globalMute());
        apu.setEnabled(false);
        CHECK(!apu.enabled());
        CHECK(apu.writeRegister(ApuState::kRegPcmOutVolume, 0x12345678U));
        CHECK(apu.pcmOutVolume() == 0x12345678U);
        CHECK(apu.writeRegister(ApuState::kRegSampleRate, 44100U));
        CHECK(apu.sampleRate() == 44100U);
        CHECK(!apu.writeRegister(ApuState::kRegSampleRate, 1000U));
        CHECK(apu.sampleRate() == 44100U);
        CHECK(!apu.writeRegister(ApuState::kRegSampleRate, 200000U));
        CHECK(!apu.writeRegister(ApuState::kRegStatus, 1U));
        CHECK(!apu.writeRegister(0x40U, 1U));
        CHECK(apu.readRegister(0x40U) == 0U);
        CHECK(apu.readRegister(ApuState::kRegControl) == 0U);  // both bits cleared
        apu.setSampleRate(100U);
        CHECK(apu.sampleRate() == 44100U);
        apu.setSampleRate(96000U);
        CHECK(apu.sampleRate() == 96000U);
        apu.reset();
        CHECK(apu.enabled() && !apu.globalMute() && !apu.attached());
        CHECK(apu.sampleRate() == 48000U);
        CHECK(apu.pcmOutVolume() == 0xFFFFFFFFU);
        CHECK(apu.readRegister(ApuState::kRegControl) == 1U);
    }

    // --- thread safety: one producer, one consumer, FIFO integrity ---
    {
        AudioBuffer audio(48000);
        constexpr int kChunks = 100;
        constexpr int kChunkFrames = 480;
        std::atomic<bool> producerDone{false};
        std::thread producer([&audio, &producerDone]() {
            std::vector<int16_t> input(kChunkFrames * 2);
            for (int c = 0; c < kChunks; ++c) {
                for (int i = 0; i < kChunkFrames; ++i) {
                    const int frame = c * kChunkFrames + i;
                    const auto value = static_cast<int16_t>(frame % 30000);
                    input[i * 2] = value;
                    input[i * 2 + 1] = value;
                }
                audio.writeSamples(input.data(), kChunkFrames);
            }
            producerDone.store(true);
        });
        std::vector<int16_t> chunk(kChunkFrames * 2);
        std::uint64_t readTotal = 0;
        bool sawFirst = false;
        int expectedNext = 0;
        bool orderOk = true;
        int guard = 0;
        while ((!producerDone.load() || audio.availableFrames() > 0U) && guard < 100000) {
            const std::size_t got = audio.readSamples(chunk.data(), kChunkFrames);
            if (got > 0) {
                for (std::size_t i = 0; i < got; ++i) {
                    const int left = chunk[i * 2];
                    const int right = chunk[i * 2 + 1];
                    if (left != right) {
                        orderOk = false;
                    }
                    if (!sawFirst) {
                        sawFirst = true;
                        expectedNext = (left + 1) % 30000;
                    } else {
                        if (left != expectedNext) {
                            orderOk = false;
                        }
                        expectedNext = (expectedNext + 1) % 30000;
                    }
                }
                readTotal += got;
            } else {
                std::this_thread::sleep_for(std::chrono::microseconds(50));
            }
            ++guard;
        }
        producer.join();
        CHECK(guard < 100000);
        CHECK(producerDone.load());
        CHECK(sawFirst);
        CHECK(orderOk);
        CHECK(readTotal ==
              static_cast<std::uint64_t>(kChunks) * kChunkFrames - audio.overrunFrames());
        CHECK(audio.writtenFrames() + audio.overrunFrames() ==
              static_cast<std::uint64_t>(kChunks) * kChunkFrames);
        CHECK(audio.readFrames() == readTotal);
        CHECK(audio.availableFrames() == 0U);
    }

    // --- thread safety: concurrent writers and a reader keep counters consistent ---
    {
        AudioBuffer audio(4096);
        constexpr int kWriteChunks = 200;
        constexpr int kChunkFrames = 256;
        std::atomic<bool> done1{false};
        std::atomic<bool> done2{false};
        auto writer = [&audio, kChunkFrames](std::atomic<bool>& done) {
            std::vector<int16_t> input(kChunkFrames * 2, 1000);
            for (int c = 0; c < kWriteChunks; ++c) {
                audio.writeSamples(input.data(), kChunkFrames);
            }
            done.store(true);
        };
        std::thread t1(writer, std::ref(done1));
        std::thread t2(writer, std::ref(done2));
        std::vector<int16_t> chunk(512 * 2);
        std::uint64_t drained = 0;
        int guard = 0;
        while ((!done1.load() || !done2.load() || audio.availableFrames() > 0U) && guard < 100000) {
            drained += audio.readSamples(chunk.data(), 512);
            ++guard;
        }
        t1.join();
        t2.join();
        const std::uint64_t attempted =
            static_cast<std::uint64_t>(2) * kWriteChunks * kChunkFrames;
        CHECK(guard < 100000);
        CHECK(audio.writtenFrames() + audio.overrunFrames() == attempted);
        CHECK(audio.readFrames() == drained);
        CHECK(drained <= audio.writtenFrames());
        CHECK(audio.availableFrames() == 0U);
    }
}

void testSessionAudioHooks() {
    // --- direct HLE dispatch without an attached AudioBuffer ---
    {
        GuestMemory memory;
        CpuState cpu;
        KernelHle hle(memory, cpu, 0x40000U, kTrampolineBase, 64);
        constexpr std::uint32_t kFrame = 0x03FFFF00U;
        cpu.esp = kFrame;
        putGuest32(memory, kFrame, 0x1000U);
        putGuest32(memory, kFrame + 4, 440U);
        putGuest32(memory, kFrame + 8, 100U);
        const KernelHle::DispatchResult tone = hle.dispatch(kOrdinalCairnAudioTone);
        CHECK(tone.exit == ExitReason::None);
        CHECK(cpu.eax == 0U);
        CHECK(cpu.esp == kFrame + 4U + 8U);
        CHECK(!hle.hasAudio());
        CHECK(!hle.apuState().attached());
        bool sawToneMiss = false;
        for (const std::string& line : hle.logs()) {
            if (line.find("CairnAudioTone: no audio buffer attached") != std::string::npos) {
                sawToneMiss = true;
            }
        }
        CHECK(sawToneMiss);

        cpu.esp = kFrame;
        putGuest32(memory, kFrame, 0x1000U);
        putGuest32(memory, kFrame + 4, 0x00080000U);
        putGuest32(memory, kFrame + 8, 10U);
        putGuest32(memory, kFrame + 12, 48000U);
        const KernelHle::DispatchResult submit = hle.dispatch(kOrdinalCairnAudioSubmit);
        CHECK(submit.exit == ExitReason::None);
        CHECK(cpu.eax == 0U);
        CHECK(cpu.esp == kFrame + 4U + 12U);
        bool sawSubmitMiss = false;
        for (const std::string& line : hle.logs()) {
            if (line.find("CairnAudioSubmit: no audio buffer attached") != std::string::npos) {
                sawSubmitMiss = true;
            }
        }
        CHECK(sawSubmitMiss);
        CHECK(KernelHle::isImplementedOrdinal(kOrdinalCairnAudioTone));
        CHECK(KernelHle::isImplementedOrdinal(kOrdinalCairnAudioSubmit));
    }

    // --- direct HLE dispatch with an attached AudioBuffer ---
    {
        GuestMemory memory;
        CpuState cpu;
        KernelHle hle(memory, cpu, 0x40000U, kTrampolineBase, 64);
        AudioBuffer audio(48000);
        hle.attachAudio(&audio);
        CHECK(hle.hasAudio());
        CHECK(hle.apuState().attached());
        CHECK(hle.apuState().readRegister(ApuState::kRegStatus) == 1U);
        constexpr std::uint32_t kFrame = 0x03FFFF00U;
        auto prepare = [&](std::initializer_list<std::uint32_t> args) {
            cpu.esp = kFrame;
            putGuest32(memory, kFrame, 0x1000U);
            std::uint32_t index = 0;
            for (std::uint32_t value : args) {
                putGuest32(memory, kFrame + 4U + index * 4U, value);
                ++index;
            }
        };

        // CairnAudioTone(440, 100) -> 4800 frames of a 440 Hz sine.
        prepare({440U, 100U});
        KernelHle::DispatchResult r = hle.dispatch(kOrdinalCairnAudioTone);
        CHECK(r.exit == ExitReason::None);
        CHECK(cpu.eax == 4800U);
        CHECK(cpu.esp == kFrame + 4U + 8U);
        CHECK(audio.availableFrames() == 4800U);
        CHECK(audio.writtenFrames() == 4800U);
        CHECK(hle.audioToneCount() == 1U);
        CHECK(hle.apuState().sampleRate() == 48000U);
        CHECK(hle.apuState().enabled());
        std::vector<int16_t> pcm(4800 * 2, 0);
        CHECK(audio.readSamples(pcm.data(), 4800) == 4800U);
        int nonzero = 0;
        int peak = 0;
        bool stereoEqual = true;
        for (int i = 0; i < 4800; ++i) {
            if (pcm[i * 2] != pcm[i * 2 + 1]) {
                stereoEqual = false;
            }
            if (pcm[i * 2] != 0) {
                ++nonzero;
            }
            peak = std::max(peak, std::abs(static_cast<int>(pcm[i * 2])));
        }
        CHECK(stereoEqual);
        CHECK(nonzero > 4000);
        CHECK(peak >= 11460 && peak <= 11475);
        bool sawToneLog = false;
        for (const std::string& line : hle.logs()) {
            if (line.find("[AUDIO] CairnAudioTone(freq=440 Hz, ms=100) -> 4800 frames") !=
                std::string::npos) {
                sawToneLog = true;
            }
        }
        CHECK(sawToneLog);

        // Frequency clamps to 20 Hz and duration to the 5000 ms safety cap
        // (240000 frames requested, ring holds 48000 -> 192000 overrun).
        prepare({5U, 99999U});
        r = hle.dispatch(kOrdinalCairnAudioTone);
        CHECK(r.exit == ExitReason::None);
        CHECK(cpu.eax == 48000U);
        CHECK(audio.overrunFrames() == 192000U);
        CHECK(hle.audioToneCount() == 2U);
        bool sawClampLog = false;
        for (const std::string& line : hle.logs()) {
            if (line.find("CairnAudioTone(freq=20 Hz, ms=5000) -> 48000 frames") !=
                std::string::npos) {
                sawClampLog = true;
            }
        }
        CHECK(sawClampLog);
        audio.reset();
        CHECK(audio.availableFrames() == 0U);
        CHECK(audio.overrunFrames() == 0U);

        // Zero duration is a no-op.
        prepare({440U, 0U});
        r = hle.dispatch(kOrdinalCairnAudioTone);
        CHECK(r.exit == ExitReason::None);
        CHECK(cpu.eax == 0U);
        CHECK(hle.audioToneCount() == 2U);

        // CairnAudioSubmit(guest PCM, 100 frames, 48000 Hz).
        std::vector<int16_t> guest(100 * 2);
        for (int i = 0; i < 100; ++i) {
            guest[i * 2] = static_cast<int16_t>(i * 200);
            guest[i * 2 + 1] = static_cast<int16_t>(-i * 200);
        }
        CHECK(memory.write(0x00080000U, std::span<const std::byte>(
                                            reinterpret_cast<const std::byte*>(guest.data()),
                                            guest.size() * sizeof(int16_t))));
        prepare({0x00080000U, 100U, 48000U});
        r = hle.dispatch(kOrdinalCairnAudioSubmit);
        CHECK(r.exit == ExitReason::None);
        CHECK(cpu.eax == 100U);
        CHECK(cpu.esp == kFrame + 4U + 12U);
        CHECK(audio.availableFrames() == 100U);
        CHECK(hle.audioSubmitCount() == 1U);
        std::vector<int16_t> got(100 * 2, 0);
        CHECK(audio.readSamples(got.data(), 100) == 100U);
        bool pcmMatch = true;
        for (int i = 0; i < 100; ++i) {
            if (got[i * 2] != i * 200 || got[i * 2 + 1] != -i * 200) {
                pcmMatch = false;
            }
        }
        CHECK(pcmMatch);
        bool sawSubmitLog = false;
        for (const std::string& line : hle.logs()) {
            if (line.find("[AUDIO] CairnAudioSubmit(frames=100, rate=48000) -> 100 frames @48kHz") !=
                std::string::npos) {
                sawSubmitLog = true;
            }
        }
        CHECK(sawSubmitLog);

        // sampleRate 0 defaults to 48 kHz.
        prepare({0x00080000U, 100U, 0U});
        r = hle.dispatch(kOrdinalCairnAudioSubmit);
        CHECK(r.exit == ExitReason::None);
        CHECK(cpu.eax == 100U);
        CHECK(hle.audioSubmitCount() == 2U);
        audio.reset();

        // 24 kHz input is linearly resampled to 48 kHz (100 -> 200 frames).
        prepare({0x00080000U, 100U, 24000U});
        r = hle.dispatch(kOrdinalCairnAudioSubmit);
        CHECK(r.exit == ExitReason::None);
        CHECK(cpu.eax == 200U);
        CHECK(audio.availableFrames() == 200U);
        CHECK(hle.apuState().sampleRate() == 24000U);
        CHECK(hle.audioSubmitCount() == 3U);
        std::vector<int16_t> resampled(200 * 2, 0);
        CHECK(audio.readSamples(resampled.data(), 200) == 200U);
        CHECK(resampled[0] == 0 && resampled[1] == 0);
        CHECK(resampled[2] == 100 && resampled[3] == -100);
        CHECK(resampled[4] == 200 && resampled[5] == -200);
        CHECK(resampled[199 * 2] == 19800 && resampled[199 * 2 + 1] == -19800);
        audio.reset();

        // Invalid requests are rejected without touching the ring buffer.
        prepare({0x00080000U, 100U, 1000U});  // rate below 8000 Hz
        r = hle.dispatch(kOrdinalCairnAudioSubmit);
        CHECK(r.exit == ExitReason::None);
        CHECK(cpu.eax == 0U);
        CHECK(audio.availableFrames() == 0U);

        prepare({0x00080000U, 0U, 48000U});  // zero frames
        r = hle.dispatch(kOrdinalCairnAudioSubmit);
        CHECK(r.exit == ExitReason::None);
        CHECK(cpu.eax == 0U);

        prepare({0U, 100U, 48000U});  // null guest pointer
        r = hle.dispatch(kOrdinalCairnAudioSubmit);
        CHECK(r.exit == ExitReason::None);
        CHECK(cpu.eax == 0U);

        prepare({0x03FFFF00U, 100U, 48000U});  // 400 bytes crosses the 64 MiB end
        r = hle.dispatch(kOrdinalCairnAudioSubmit);
        CHECK(r.exit == ExitReason::None);
        CHECK(cpu.eax == 0U);
        CHECK(audio.availableFrames() == 0U);

        prepare({0x00080000U, 480001U, 48000U});  // above the 10 s safety cap
        r = hle.dispatch(kOrdinalCairnAudioSubmit);
        CHECK(r.exit == ExitReason::None);
        CHECK(cpu.eax == 0U);
        bool sawInvalid = false;
        bool sawOutOfBounds = false;
        for (const std::string& line : hle.logs()) {
            if (line.find("CairnAudioSubmit: invalid request") != std::string::npos) {
                sawInvalid = true;
            }
            if (line.find("CairnAudioSubmit: guest buffer out of bounds") != std::string::npos) {
                sawOutOfBounds = true;
            }
        }
        CHECK(sawInvalid);
        CHECK(sawOutOfBounds);
        CHECK(hle.audioSubmitCount() == 3U);  // only the three valid calls counted
        CHECK(audio.availableFrames() == 0U);
    }

    // --- guest x86 RuntimeSession: CairnAudioSubmit + CairnAudioTone ---
    {
        const std::vector<std::byte> code = buildAudioGuestProgram();
        const std::vector<std::byte> xbeBytes = buildRunnableXbe(code, {403, 404, 402, 49}, {});
        const MemoryReader reader(spanOf(xbeBytes));
        AudioBuffer audio(48000);
        Framebuffer fb;
        RuntimeSession session;
        session.attachAudio(&audio);
        session.attachFramebuffer(&fb);
        CHECK(session.start(reader, "audio-demo.xbe"));
        int batches = 0;
        while (session.step(4000) && batches < 100000) {
            ++batches;
        }
        CHECK(batches < 100000);
        CHECK(session.result().halted);
        CHECK(session.result().exitReason == "halted");
        CHECK(fb.guestActive());  // CairnFramePattern colour bars presented too
        CHECK(audio.availableFrames() == 8U + 2400U);
        std::vector<int16_t> out((8U + 2400U) * 2, 0);
        CHECK(audio.readSamples(out.data(), 8U + 2400U) == 8U + 2400U);

        // First 8 frames are the guest-submitted PCM, sample-exact.
        bool submittedOk = true;
        for (int i = 0; i < 8; ++i) {
            if (out[i * 2] != 4000 || out[i * 2 + 1] != -4000) {
                submittedOk = false;
            }
        }
        CHECK(submittedOk);

        // Next 2400 frames (50 ms) are the 880 Hz tone: non-silent, stereo,
        // ~44 cycles.
        int toneNonZero = 0;
        int tonePeak = 0;
        int crossings = 0;
        bool toneEqual = true;
        for (int i = 0; i < 2400; ++i) {
            const int l = out[(8 + i) * 2];
            const int rr = out[(8 + i) * 2 + 1];
            if (l != rr) {
                toneEqual = false;
            }
            if (l != 0) {
                ++toneNonZero;
            }
            tonePeak = std::max(tonePeak, std::abs(l));
            if (i > 0 && out[(8 + i - 1) * 2] <= 0 && l > 0) {
                ++crossings;
            }
        }
        CHECK(toneNonZero > 2000);
        CHECK(tonePeak > 11000 && tonePeak <= 11500);
        CHECK(toneEqual);
        CHECK(crossings >= 43 && crossings <= 45);
        CHECK(audio.underrunFrames() == 0U);
        CHECK(audio.overrunFrames() == 0U);

        bool sawSubmitLog = false;
        bool sawToneLog = false;
        bool sawPatternLog = false;
        for (const std::string& line : session.logs()) {
            if (line.find("[AUDIO] CairnAudioSubmit(frames=8, rate=48000) -> 8 frames @48kHz") !=
                std::string::npos) {
                sawSubmitLog = true;
            }
            if (line.find("[AUDIO] CairnAudioTone(freq=880 Hz, ms=50) -> 2400 frames") !=
                std::string::npos) {
                sawToneLog = true;
            }
            if (line.find("[FB] CairnFramePattern(frame=0)") != std::string::npos) {
                sawPatternLog = true;
            }
        }
        CHECK(sawSubmitLog);
        CHECK(sawToneLog);
        CHECK(sawPatternLog);

        // attachAudio after start() also reaches the live HLE; a session with
        // no buffer logs the miss and still halts cleanly.
        const MemoryReader lateReader(spanOf(xbeBytes));
        AudioBuffer lateAudio(48000);
        RuntimeSession late;
        CHECK(late.start(lateReader, "audio-late.xbe"));
        late.attachAudio(&lateAudio);
        int lateBatches = 0;
        while (late.step(4000) && lateBatches < 100000) {
            ++lateBatches;
        }
        CHECK(lateBatches < 100000);
        CHECK(late.result().halted);
        CHECK(lateAudio.availableFrames() == 8U + 2400U);

        const MemoryReader noneReader(spanOf(xbeBytes));
        RuntimeSession none;
        CHECK(none.start(noneReader, "audio-none.xbe"));
        int noneBatches = 0;
        while (none.step(4000) && noneBatches < 100000) {
            ++noneBatches;
        }
        CHECK(noneBatches < 100000);
        CHECK(none.result().halted);
        bool sawNoneLog = false;
        for (const std::string& line : none.logs()) {
            if (line.find("no audio buffer attached") != std::string::npos) {
                sawNoneLog = true;
            }
        }
        CHECK(sawNoneLog);
    }
}

// --- Phase 9: x86 basic-block decode cache, PerfStats, SMC safety -----------

std::uint64_t fnv1a64(const void* data, std::size_t length, std::uint64_t seed = 1469598103934665603ULL) {
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    std::uint64_t hash = seed;
    for (std::size_t i = 0; i < length; ++i) {
        hash ^= static_cast<std::uint64_t>(bytes[i]);
        hash *= 1099511628211ULL;
    }
    return hash;
}

// Phase 12: hash the architectural CPU state so cache ON/OFF equivalence also
// covers the new SSE/TEB state bit for bit. includeGeneralRegisters is false
// for live-session snapshots that call wall-clock exports (KeQueryPerformance-
// Counter returns host time in EAX, which guest code may keep in any GPR).
std::uint64_t cpuStateHash(const CpuState& cpu, bool includeGeneralRegisters = true) {
    std::uint64_t h = 1469598103934665603ULL;
    auto mix = [&h](const void* data, std::size_t length) {
        h = fnv1a64(data, length, h);
    };
    if (includeGeneralRegisters) {
        mix(&cpu.eax, 4);
        mix(&cpu.ecx, 4);
        mix(&cpu.edx, 4);
        mix(&cpu.ebx, 4);
        mix(&cpu.esp, 4);
        mix(&cpu.ebp, 4);
        mix(&cpu.esi, 4);
        mix(&cpu.edi, 4);
        mix(&cpu.eip, 4);
    }
    mix(&cpu.eflags, 4);
    mix(cpu.x87.regs, sizeof(cpu.x87.regs));
    mix(&cpu.x87.controlWord, 2);
    mix(&cpu.x87.statusWord, 2);
    mix(&cpu.x87.tagWord, 2);
    mix(&cpu.x87.top, 1);
    mix(cpu.xmm.regs, sizeof(cpu.xmm.regs));
    mix(&cpu.xmm.mxcsr, 4);
    mix(&cpu.cs, 2);
    mix(&cpu.ds, 2);
    mix(&cpu.es, 2);
    mix(&cpu.fs, 2);
    mix(&cpu.gs, 2);
    mix(&cpu.ss, 2);
    mix(&cpu.fsBase, 4);
    mix(&cpu.tsc, 8);
    return h;
}

struct GuestSnapshot {
    std::string exitReason;
    bool halted = false;
    std::uint64_t steps = 0;
    std::uint32_t eip = 0;
    std::uint32_t eax = 0;
    std::uint32_t finalEsp = 0;
    std::uint32_t kernelCalls = 0;
    std::uint64_t cpuHash = 0;
    std::vector<std::string> logs;
    bool fbActive = false;
    std::uint64_t fbHash = 0;
    std::size_t audioFrames = 0;
    std::uint64_t audioHash = 0;
    PerfStats perf;
};

GuestSnapshot runGuestSnapshot(const std::vector<std::byte>& bytes,
                               bool cacheEnabled,
                               const std::string& name) {
    GuestSnapshot snap;
    const MemoryReader reader(spanOf(bytes));
    Framebuffer fb(640, 480);
    fb.clear(0xFF000000u);
    AudioBuffer audio(48000);
    RuntimeSession session;
    session.attachFramebuffer(&fb);
    session.attachAudio(&audio);
    session.setBlockCacheEnabled(cacheEnabled);
    if (!session.start(reader, name)) {
        snap.exitReason = "start_failed";
        return snap;
    }
    int batches = 0;
    while (session.step(2000) && batches < 200000) {
        ++batches;
    }
    (void)session.syncFramebuffer();
    snap.perf = session.perfStats();
    snap.exitReason = session.result().exitReason;
    snap.halted = session.result().halted;
    snap.steps = session.result().steps;
    snap.eip = session.result().eip;
    snap.eax = session.result().eax;
    snap.finalEsp = session.result().finalEsp;
    snap.kernelCalls = session.result().kernelCalls;
    snap.cpuHash = cpuStateHash(session.cpu(), false);
    snap.logs = session.logs();
    snap.fbActive = fb.guestActive();
    std::vector<std::uint32_t> pixels(640U * 480U, 0);
    fb.copyScaledTo(pixels.data(), 640, 480);
    snap.fbHash = fnv1a64(pixels.data(), pixels.size() * sizeof(std::uint32_t));
    const std::size_t frames = audio.availableFrames();
    snap.audioFrames = frames;
    if (frames > 0) {
        const std::size_t toRead = std::min<std::size_t>(frames, 48000U);
        std::vector<int16_t> pcm(toRead * 2U, 0);
        const std::size_t got = audio.readSamples(pcm.data(), toRead);
        snap.audioHash = fnv1a64(pcm.data(), got * 2U * sizeof(int16_t));
    }
    return snap;
}

bool snapshotLogContains(const GuestSnapshot& snap, const std::string& needle) {
    for (const std::string& line : snap.logs) {
        if (line.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

// Cache ON vs cache OFF must produce bit-identical guest results, logs,
// framebuffer pixels and audio samples (the core phase-9 guarantee).
void checkSnapshotEquivalence(const GuestSnapshot& on,
                              const GuestSnapshot& off,
                              const char* label) {
    auto normalizeLogs = [](const std::vector<std::string>& logs) {
        std::vector<std::string> out = logs;
        const std::string clockPrefix = "[HLE] KeQueryPerformanceCounter() -> ";
        for (std::string& line : out) {
            if (line.rfind(clockPrefix, 0) == 0) {
                line = clockPrefix + "<wall-clock>";
            }
        }
        return out;
    };
    const std::vector<std::string> onLogs = normalizeLogs(on.logs);
    const std::vector<std::string> offLogs = normalizeLogs(off.logs);
    if (on.exitReason != off.exitReason || on.steps != off.steps || on.eax != off.eax ||
        on.eip != off.eip || on.finalEsp != off.finalEsp || on.kernelCalls != off.kernelCalls ||
        on.cpuHash != off.cpuHash || onLogs != offLogs || on.fbActive != off.fbActive ||
        on.fbHash != off.fbHash || on.audioFrames != off.audioFrames ||
        on.audioHash != off.audioHash) {
        std::fprintf(stderr, "phase-9 equivalence mismatch: %s (on=%s/%llu eaX=%08X eip=%08X fb=%016llX audio=%016llX | off=%s/%llu eax=%08X eip=%08X fb=%016llX audio=%016llX)\n",
                     label, on.exitReason.c_str(), static_cast<unsigned long long>(on.steps),
                     on.eax, on.eip, static_cast<unsigned long long>(on.fbHash),
                     static_cast<unsigned long long>(on.audioHash), off.exitReason.c_str(),
                     static_cast<unsigned long long>(off.steps), off.eax, off.eip,
                     static_cast<unsigned long long>(off.fbHash),
                     static_cast<unsigned long long>(off.audioHash));
    }
    CHECK(on.exitReason == off.exitReason);
    CHECK(on.halted == off.halted);
    CHECK(on.steps == off.steps);
    CHECK(on.eip == off.eip);
    CHECK(on.eax == off.eax);
    CHECK(on.finalEsp == off.finalEsp);
    CHECK(on.kernelCalls == off.kernelCalls);
    CHECK(on.cpuHash == off.cpuHash);
    CHECK(onLogs == offLogs);
    CHECK(on.fbActive == off.fbActive);
    CHECK(on.fbHash == off.fbHash);
    CHECK(on.audioFrames == off.audioFrames);
    CHECK(on.audioHash == off.audioHash);
}

std::vector<std::byte> buildBenchGuestProgram(std::uint32_t iterations) {
    // Mirrors tools/make_bench_demo_xbe.py: 9-instruction integer checksum loop.
    CodeBuilder b;
    b.emitBytes({0xB8});
    b.emit32(0x12345678U);  // mov eax, 0x12345678
    b.emitBytes({0xB9});
    b.emit32(iterations);  // mov ecx, iterations
    b.emitBytes({0xBB});
    b.emit32(0x9E3779B1U);  // mov ebx, 0x9E3779B1
    const std::size_t loopStart = b.pos();
    b.emitBytes({0x01, 0xC8});  // add eax, ecx
    b.emitBytes({0x69, 0xD0});
    b.emit32(0x045D9F3BU);  // imul edx, eax, 0x045D9F3B
    b.emitBytes({0x31, 0xD0});  // xor eax, edx
    b.emitBytes({0x01, 0xD8});  // add eax, ebx
    b.emitBytes({0xC1, 0xE0, 0x03});  // shl eax, 3
    b.emitBytes({0xC1, 0xEA, 0x05});  // shr edx, 5
    b.emitBytes({0x31, 0xD0});  // xor eax, edx
    b.emitBytes({0x83, 0xE9, 0x01});  // sub ecx, 1
    const std::size_t jnzOffset = b.pos();
    b.emitBytes({0x75, 0x00});  // jnz loopStart
    b.patch8(jnzOffset + 1, static_cast<std::int8_t>(
                                static_cast<std::ptrdiff_t>(loopStart) -
                                static_cast<std::ptrdiff_t>(jnzOffset + 2)));
    // DbgPrint("%08X\n", eax)
    b.emit8(0x50);  // push eax
    b.emit8(0x68);
    b.emit32(0x13100U);  // push fmt
    b.emitBytes({0xFF, 0x15});
    b.emit32(0x12000U);
    b.emitBytes({0x83, 0xC4, 0x08});  // add esp, 8 (cdecl cleanup)
    b.emitBytes({0x6A, 0x00, 0xFF, 0x15});
    b.emit32(0x12004U);  // HalReturnToFirmware(0)
    b.emit8(0xF4);
    return b.bytes;
}

std::vector<std::byte> buildStressGuestProgram() {
    // Exercises a broad sample of the x86 instruction families so the cached
    // (pre-decoded) executor and the uncached decoder path are compared on the
    // same program: ALU groups, ModR/M + SIB + disp8/disp32/absolute, 16-bit
    // 0x66 forms, shifts by imm/1/CL, MUL/IMUL/NEG/NOT, TEST, MOVZX/MOVSX,
    // REP STOSD/MOVSD, PUSHAD/POPAD, PUSH imm8/imm32, POP r/m, LEA, CMP/Jcc,
    // CALL rel32/RET.
    CodeBuilder b;
    // 16-bit operand-size forms.
    b.emitBytes({0xB8});
    b.emit32(0x12345678U);  // mov eax, 0x12345678
    b.emitBytes({0xB9});
    b.emit32(0x00001111U);  // mov ecx, 0x1111
    b.emitBytes({0x66, 0x01, 0xC8});  // add ax, cx
    b.emitBytes({0x66, 0x40});        // inc ax
    b.emitBytes({0x66, 0x83, 0xE8, 0x02});  // sub ax, 2
    b.emitBytes({0x66, 0x50});        // push ax
    b.emitBytes({0x66, 0x5B});        // pop bx
    b.emitBytes({0x0F, 0xB7, 0xD0});  // movzx edx, ax
    b.emitBytes({0x01, 0xD0});        // add eax, edx
    b.emitBytes({0x66, 0x6B, 0xC1, 0x03});  // imul ax, cx, 3
    b.emitBytes({0x0F, 0xBF, 0xC8});  // movsx ecx, ax
    b.emitBytes({0x01, 0xC8});        // add eax, ecx
    // Fill 16 dwords at 0x13200 with STOSD, then REP MOVSD to 0x13300.
    b.emitBytes({0xB9});
    b.emit32(16U);  // mov ecx, 16
    b.emitBytes({0xBF});
    b.emit32(0x13200U);  // mov edi, 0x13200
    b.emitBytes({0xB8});
    b.emit32(0x01020304U);  // mov eax, 0x01020304
    const std::size_t fillLoop = b.pos();
    b.emit8(0xAB);  // stosd
    b.emitBytes({0x05});
    b.emit32(0x01010101U);  // add eax, 0x01010101
    b.emit8(0x49);  // dec ecx
    const std::size_t fillJnz = b.pos();
    b.emitBytes({0x75, 0x00});
    b.patch8(fillJnz + 1, static_cast<std::int8_t>(
                              static_cast<std::ptrdiff_t>(fillLoop) -
                              static_cast<std::ptrdiff_t>(fillJnz + 2)));
    b.emitBytes({0xBE});
    b.emit32(0x13200U);  // mov esi, 0x13200
    b.emitBytes({0xBF});
    b.emit32(0x13300U);  // mov edi, 0x13300
    b.emitBytes({0xB9});
    b.emit32(8U);  // mov ecx, 8
    b.emitBytes({0xF3, 0xA5});  // rep movsd
    // Checksum with a mix of memory/register forms.
    b.emitBytes({0x31, 0xC0});  // xor eax, eax
    b.emitBytes({0xBB});
    b.emit32(0x13200U);  // mov ebx, 0x13200
    b.emitBytes({0x8B, 0x13});  // mov edx, [ebx]
    b.emitBytes({0x01, 0xD0});  // add eax, edx
    b.emitBytes({0x89, 0xD1});  // mov ecx, edx
    b.emitBytes({0x83, 0xE1, 0x07});  // and ecx, 7
    b.emitBytes({0x8B, 0x44, 0x8B, 0x08});  // mov eax, [ebx + ecx*4 + 8]  (SIB + disp8)
    b.emitBytes({0x01, 0xD0});  // add eax, edx
    b.emitBytes({0x66, 0xC7, 0x05});
    b.emit32(0x13400U);
    b.emitBytes({0xEF, 0xBE});  // mov word [0x13400], 0xBEEF
    b.emitBytes({0x0F, 0xB7, 0x0D});
    b.emit32(0x13400U);  // movzx ecx, word [0x13400]
    b.emitBytes({0x01, 0xC8});  // add eax, ecx
    b.emitBytes({0xC6, 0x05});
    b.emit32(0x13404U);
    b.emit8(0x80);  // mov byte [0x13404], 0x80
    b.emitBytes({0x0F, 0xBE, 0x15});
    b.emit32(0x13404U);  // movsx edx, byte [0x13404]
    b.emitBytes({0x01, 0xD0});  // add eax, edx
    b.emitBytes({0x80, 0x05});
    b.emit32(0x13410U);
    b.emit8(0x40);  // add byte [0x13410], 0x40
    b.emitBytes({0x81, 0x15});
    b.emit32(0x13414U);
    b.emit32(0x12345678U);  // adc dword [0x13414], 0x12345678
    b.emitBytes({0x83, 0x15});
    b.emit32(0x13414U);
    b.emit8(0x01);  // adc dword [0x13414], 1
    b.emitBytes({0x8B, 0x15});
    b.emit32(0x13414U);  // mov edx, [0x13414]
    b.emitBytes({0x01, 0xD0});  // add eax, edx
    b.emitBytes({0xF8});  // clc
    b.emitBytes({0x83, 0xD0, 0x00});  // adc eax, 0
    b.emitBytes({0xF9});  // stc
    b.emitBytes({0x83, 0xD8, 0x00});  // sbb eax, 0
    b.emitBytes({0xF5});  // cmc
    b.emitBytes({0xF7, 0xD8});  // neg eax
    b.emitBytes({0xF7, 0xD2});  // not edx
    b.emitBytes({0x01, 0xD0});  // add eax, edx
    b.emitBytes({0x6B, 0xC0, 0x07});  // imul eax, eax, 7
    b.emitBytes({0xC1, 0xE0, 0x05});  // shl eax, 5
    b.emitBytes({0xC1, 0xEA, 0x03});  // shr edx, 3
    b.emitBytes({0xC1, 0xFA, 0x01});  // sar edx, 1
    b.emitBytes({0x01, 0xD0});  // add eax, edx
    b.emitBytes({0xB1, 0x03});  // mov cl, 3
    b.emitBytes({0xD3, 0xE0});  // shl eax, cl
    b.emitBytes({0xB9});
    b.emit32(13U);  // mov ecx, 13
    b.emitBytes({0xF7, 0xE1});  // mul ecx
    b.emitBytes({0x01, 0xD0});  // add eax, edx
    b.emitBytes({0x60});  // pushad
    b.emitBytes({0x61});  // popad
    b.emitBytes({0x50});  // push eax
    b.emitBytes({0xC7, 0x04, 0x24});
    b.emit32(0x55U);  // mov dword [esp], 0x55
    b.emit8(0x5B);  // pop ebx
    b.emitBytes({0x01, 0xD8});  // add eax, ebx
    b.emitBytes({0x6A, 0x7B});  // push 0x7B
    b.emitBytes({0x8F, 0x05});
    b.emit32(0x1340CU);  // pop dword [0x1340C]
    b.emitBytes({0x03, 0x05});
    b.emit32(0x1340CU);  // add eax, [0x1340C]
    b.emitBytes({0x89, 0x05});
    b.emit32(0x13408U);  // mov [0x13408], eax
    b.emitBytes({0x85, 0xC0});  // test eax, eax
    const std::size_t jzSkip = b.pos();
    b.emitBytes({0x74, 0x00});  // jz skip
    b.emitBytes({0x83, 0xC0, 0x01});  // add eax, 1
    const std::size_t skipLand = b.pos();
    b.patch8(jzSkip + 1, static_cast<std::int8_t>(
                             static_cast<std::ptrdiff_t>(skipLand) -
                             static_cast<std::ptrdiff_t>(jzSkip + 2)));
    b.emitBytes({0x8D, 0x54, 0x98, 0x08});  // lea edx, [eax + ebx*4 + 8]
    b.emitBytes({0x01, 0xD0});  // add eax, edx
    b.emitBytes({0x09, 0xD8});  // or eax, ebx
    b.emitBytes({0x21, 0xD8});  // and eax, ebx
    b.emitBytes({0x83, 0xF8, 0x00});  // cmp eax, 0
    const std::size_t jneSkip = b.pos();
    b.emitBytes({0x75, 0x00});  // jne skip2
    b.emitBytes({0x83, 0xC0, 0x01});  // add eax, 1
    const std::size_t skip2Land = b.pos();
    b.patch8(jneSkip + 1, static_cast<std::int8_t>(
                              static_cast<std::ptrdiff_t>(skip2Land) -
                              static_cast<std::ptrdiff_t>(jneSkip + 2)));
    // call sub; ret
    const std::size_t callSub = b.pos();
    b.emit8(0xE8);
    b.emit32(0);
    // DbgPrint("%08X\n", eax) then HalReturnToFirmware(0)
    b.emit8(0x50);
    b.emit8(0x68);
    b.emit32(0x13100U);
    b.emitBytes({0xFF, 0x15});
    b.emit32(0x12000U);
    b.emitBytes({0x83, 0xC4, 0x08});
    b.emitBytes({0x6A, 0x00, 0xFF, 0x15});
    b.emit32(0x12004U);
    b.emit8(0xF4);
    // sub: inc eax; add eax, ecx; ret
    const std::size_t subLabel = b.pos();
    b.patch32(callSub + 1, static_cast<std::uint32_t>(
                               static_cast<std::int32_t>(subLabel) -
                               static_cast<std::int32_t>(callSub + 5)));
    b.emit8(0x40);  // inc eax
    b.emitBytes({0x01, 0xC8});  // add eax, ecx
    b.emit8(0xC3);  // ret
    return b.bytes;
}

std::vector<std::byte> buildSmcGuestProgram() {
    // Self-modifying code: a cached block at 0x11200+0x100 (0x11300) is
    // patched (a) by a guest store and (b) via the HLE RtlMoveMemory, and a
    // block patches the very next instruction inside itself. The block cache
    // must invalidate the overlapping blocks so the new bytes execute.
    CodeBuilder b;
    constexpr std::uint32_t kBaseVa = 0x11200U;
    constexpr std::uint32_t kSubVa = 0x11300U;
    const auto emitCall = [&b](std::uint32_t target) {
        const std::size_t at = b.pos();
        b.emit8(0xE8);
        b.emit32(static_cast<std::uint32_t>(static_cast<std::int32_t>(target - kBaseVa) -
                                            static_cast<std::int32_t>(at + 5)));
    };

    emitCall(kSubVa);  // ebx = 0x11111111 (caches the block at 0x11300)
    // mov dword [0x11301], 0x22222222 (patches the imm32 inside that block)
    b.emitBytes({0xC7, 0x05});
    b.emit32(0x11301U);
    b.emit32(0x22222222U);
    emitCall(kSubVa);  // must re-decode and load 0x22222222

    // RtlMoveMemory(dst=0x11301, src=0x13100, len=4) through thunk slot 2.
    b.emit8(0x68);
    b.emit32(4U);
    b.emit8(0x68);
    b.emit32(0x13100U);
    b.emit8(0x68);
    b.emit32(0x11301U);
    b.emitBytes({0xFF, 0x15});
    b.emit32(0x12008U);
    emitCall(kSubVa);  // must now load 0x33333333

    // Self-modifying the next instruction in the same decoded block:
    //   mov ecx, 1
    //   mov byte [this+7], 0x49   (dec ecx)
    //   inc ecx  (0x41)  <- becomes dec ecx (0x49) -> ecx = 0xFFFFFFFF
    b.emitBytes({0xB9});
    b.emit32(1U);
    const std::size_t storePos = b.pos();
    b.emitBytes({0xC6, 0x05});
    b.emit32(kBaseVa + static_cast<std::uint32_t>(storePos + 7));
    b.emit8(0x49);
    b.emit8(0x41);  // inc ecx (target of the store above)

    // DbgPrint("SMC ebx=%08X ecx=%08X\n", ebx, ecx)
    b.emit8(0x51);  // push ecx
    b.emit8(0x53);  // push ebx
    b.emit8(0x68);
    b.emit32(0x13120U);
    b.emitBytes({0xFF, 0x15});
    b.emit32(0x12000U);
    b.emitBytes({0x83, 0xC4, 0x0C});
    b.emitBytes({0x6A, 0x00, 0xFF, 0x15});
    b.emit32(0x12004U);
    b.emit8(0xF4);

    // Pad to offset 0x100 -> VA 0x11300: sub = mov ebx, 0x11111111; ret
    while (b.pos() < static_cast<std::size_t>(kSubVa - kBaseVa)) {
        b.emit8(0x90);
    }
    b.emitBytes({0xBB});
    b.emit32(0x11111111U);
    b.emit8(0xC3);
    return b.bytes;
}

std::vector<std::byte> buildNv2a2DGuestProgram() {
    CodeBuilder b;
    b.emitBytes({0xC7, 0x05});
    b.emit32(0x00800000U);
    b.emit32(0x00123456U);
    b.emitBytes({0xC7, 0x05});
    b.emit32(0x00800004U);
    b.emit32(0xFF654321U);
    b.emitBytes({0xC7, 0x05});
    b.emit32(kNv2aRegPcrtcIntrEn);
    b.emit32(0x00000005U);
    b.emitBytes({0xC7, 0x05});
    b.emit32(kNv2aRegPcrtcStart);
    b.emit32(0x00800000U);
    b.emitBytes({0x8B, 0x05});
    b.emit32(kNv2aRegPcrtcStart);
    b.emitBytes({0x6A, 0x00, 0xFF, 0x15});
    b.emit32(0x12000U);
    b.emit8(0xF4);
    return b.bytes;
}

std::vector<std::byte> buildPgraph3DGuestProgram() {
    std::vector<std::uint32_t> words;
    appendMethod(words, kNv097SetSurfaceFormat,
                 kNv097SurfaceFormatColorA8R8G8B8 | (kNv097SurfaceFormatZetaZ24S8 << 4) |
                     (0x1U << 8) | (10U << 16) | (9U << 24));
    appendMethod(words, kNv097SetSurfaceClipHorizontal, 0U | (640U << 16));
    appendMethod(words, kNv097SetSurfaceClipVertical, 0U | (480U << 16));
    appendMethod(words, kNv097SetColorClearValue, 0x00204060U);
    appendMethod(words, kNv097SetZStencilClearValue, 0xFFFFFF00U);
    appendMethod(words, kNv097SetClearRectHorizontal, 0U | (639U << 16));
    appendMethod(words, kNv097SetClearRectVertical, 0U | (479U << 16));
    appendMethod(words, kNv097ClearSurface, 0xF1U);
    appendMethod(words, kNv097SetDepthTestEnable, 1U);
    appendMethod(words, kNv097SetDepthFunc, 0x0203U);
    appendMethod(words, kNv097SetDepthMask, 1U);
    appendMethod(words, kNv097SetBeginEnd, 5U);
    appendPgraphVertex(words, 100.0F, 340.0F, 0.8F, 1.0F, 0.0F, 0.0F);
    appendPgraphVertex(words, 300.0F, 100.0F, 0.8F, 1.0F, 0.0F, 0.0F);
    appendPgraphVertex(words, 500.0F, 340.0F, 0.8F, 1.0F, 0.0F, 0.0F);
    appendMethod(words, kNv097SetBeginEnd, 0U);
    appendMethod(words, kNv097SetBeginEnd, 5U);
    appendPgraphVertex(words, 200.0F, 300.0F, 0.2F, 0.0F, 1.0F, 0.0F);
    appendPgraphVertex(words, 280.0F, 120.0F, 0.2F, 0.0F, 1.0F, 0.0F);
    appendPgraphVertex(words, 360.0F, 300.0F, 0.2F, 0.0F, 1.0F, 0.0F);
    appendMethod(words, kNv097SetBeginEnd, 0U);
    appendMethod(words, kNv097WaitForIdle, 0U);
    constexpr std::uint32_t kPushBufferAddress = 0x00880000U;
    CodeBuilder b;
    for (std::size_t i = 0; i < words.size(); ++i) {
        b.emitBytes({0xC7, 0x05});
        b.emit32(kPushBufferAddress + static_cast<std::uint32_t>(i * 4U));
        b.emit32(words[i]);
    }
    b.emitBytes({0xC7, 0x05});
    b.emit32(kNv2aRegCairnPushBufferAddress);
    b.emit32(kPushBufferAddress);
    b.emitBytes({0xC7, 0x05});
    b.emit32(kNv2aRegCairnPushBufferLength);
    b.emit32(static_cast<std::uint32_t>(words.size()));
    b.emitBytes({0xC7, 0x05});
    b.emit32(kNv2aRegCairnPushBufferKick);
    b.emit32(1U);
    b.emitBytes({0x6A, 0x00, 0xFF, 0x15});
    b.emit32(0x12000U);
    b.emit8(0xF4);
    return b.bytes;
}

void testBlockCacheUnit() {
    BasicBlockCache cache;
    CHECK(BasicBlockCache::kSlotCount == 4096U);
    CHECK(BasicBlockCache::kMaxBlockInstructions == 24U);
    CHECK(BasicBlockCache::memoryFootprintBytes() <= 2U * 1024U * 1024U);
    CHECK(sizeof(DecodedInsn) == 16U);
    CHECK(cache.cachedBlocks() == 0U);
    CHECK(cache.hitRate() == 0.0);
    CHECK(cache.enabled());

    // Deterministic hash in range; adjacent addresses spread out.
    const std::uint32_t idxA = BasicBlockCache::slotIndexFor(0x11200U);
    const std::uint32_t idxB = BasicBlockCache::slotIndexFor(0x11210U);
    CHECK(idxA == BasicBlockCache::slotIndexFor(0x11200U));
    CHECK(idxA < BasicBlockCache::kSlotCount);
    CHECK(idxB < BasicBlockCache::kSlotCount);
    CHECK(idxA != idxB);

    // Hit-rate accounting.
    cache.recordHit();
    cache.recordHit();
    cache.recordHit();
    cache.recordMiss();
    CHECK(cache.hits() == 3U);
    CHECK(cache.misses() == 1U);
    CHECK(cache.hitRate() > 0.749 && cache.hitRate() < 0.751);
    const BasicBlockStats s0 = cache.stats();
    CHECK(s0.hits == 3U && s0.misses == 1U && s0.invalidations == 0U && s0.cachedBlocks == 0U);

    // Commit / lookup fields / page marking.
    cache.commitBlock(idxA, 0x11200U, 0x11210U, 4U);
    CHECK(cache.cachedBlocks() == 1U);
    CHECK(cache.slot(idxA).header.valid == 1U);
    CHECK(cache.slot(idxA).header.startEip == 0x11200U);
    CHECK(cache.slot(idxA).header.endEip == 0x11210U);
    CHECK(cache.slot(idxA).header.count == 4U);
    const std::uint32_t firstEpoch = cache.slot(idxA).header.epoch;
    CHECK(firstEpoch != 0U);

    // Non-overlapping write leaves the block intact.
    cache.invalidateRange(0x11300U, 4U);
    CHECK(cache.cachedBlocks() == 1U);
    CHECK(cache.invalidations() == 0U);
    // Fast-path page check: the same page but outside [startEip, endEip).
    cache.invalidateRange(0x11210U, 1U);  // exactly at endEip -> no overlap
    CHECK(cache.cachedBlocks() == 1U);
    cache.invalidateRange(0x111FFU, 1U);  // just before startEip -> no overlap
    CHECK(cache.cachedBlocks() == 1U);

    // Overlapping write (last byte of the block) invalidates immediately.
    cache.invalidateRange(0x1120FU, 1U);
    CHECK(cache.cachedBlocks() == 0U);
    CHECK(cache.invalidations() == 1U);
    CHECK(cache.slot(idxA).header.valid == 0U);
    CHECK(cache.slot(idxA).header.epoch != firstEpoch);

    // Re-commit, then replace the same slot with a different block: counted
    // as a replacement and the slot count stays at one block.
    cache.commitBlock(idxA, 0x11200U, 0x11210U, 4U);
    CHECK(cache.cachedBlocks() == 1U);
    cache.commitBlock(idxA, 0x22200U, 0x22208U, 2U);
    CHECK(cache.cachedBlocks() == 1U);
    CHECK(cache.replacements() == 1U);
    CHECK(cache.slot(idxA).header.startEip == 0x22200U);

    // Re-committing the identical block does not count as a replacement.
    cache.commitBlock(idxA, 0x22200U, 0x22208U, 2U);
    CHECK(cache.replacements() == 1U);
    CHECK(cache.cachedBlocks() == 1U);

    // invalidateAll drops everything; reset clears stats and the page map.
    cache.invalidateAll();
    CHECK(cache.cachedBlocks() == 0U);
    CHECK(cache.invalidations() == 2U);
    cache.reset();
    CHECK(cache.hits() == 0U);
    CHECK(cache.misses() == 0U);
    CHECK(cache.invalidations() == 0U);
    CHECK(cache.replacements() == 0U);
    CHECK(cache.cachedBlocks() == 0U);
    CHECK(cache.hitRate() == 0.0);

    // Enable toggle is independent of the counters.
    cache.setEnabled(false);
    CHECK(!cache.enabled());
    cache.setEnabled(true);
    CHECK(cache.enabled());

    // Fill every slot through the public API: the 4096-block cap holds.
    for (std::uint32_t i = 0; i < BasicBlockCache::kSlotCount; ++i) {
        cache.commitBlock(i, 0x00010000U + i * 0x40U, 0x00010000U + i * 0x40U + 8U, 2U);
    }
    CHECK(cache.cachedBlocks() == BasicBlockCache::kSlotCount);
    CHECK(cache.cachedBlocks() == 4096U);
    // One more commit replaces a slot instead of growing the cache.
    cache.commitBlock(0U, 0x00800000U, 0x00800008U, 2U);
    CHECK(cache.cachedBlocks() == BasicBlockCache::kSlotCount);
    CHECK(cache.replacements() == 1U);
    // A single write only invalidates the blocks overlapping that address
    // (slot 1 still holds the block at 0x00010040..0x00010048).
    cache.invalidateRange(0x00010040U, 1U);
    CHECK(cache.cachedBlocks() == BasicBlockCache::kSlotCount - 1U);
    CHECK(cache.slot(1U).header.valid == 0U);
    CHECK(cache.slot(2U).header.valid == 1U);
    cache.reset();
    CHECK(cache.cachedBlocks() == 0U);
}

void testBlockCacheBlockBuilding() {
    // 60 NOPs + HLT: the cache caps a block at kMaxBlockInstructions (24), so
    // the run creates exactly 3 blocks (24 + 24 + 12 NOPs + HLT).
    CodeBuilder b;
    for (int i = 0; i < 60; ++i) {
        b.emit8(0x90);
    }
    b.emit8(0xF4);  // HLT
    const std::vector<std::byte> xbeBytes = buildRunnableXbe(b.bytes, {}, {});
    const MemoryReader reader(spanOf(xbeBytes));

    BasicBlockCache cache;  // observe the blocks the interpreter leaves behind
    GuestMemory memory;
    LoadedImage image;
    std::string error;
    CHECK(loadXbeImage(reader, "nops.xbe", memory, image, error));
    CpuState cpu;
    cpu.eip = image.entryPoint;
    cpu.esp = image.initialEsp;
    cpu.eflags = 0x00000202U;
    CpuLimits limits{image.stackBottom, image.stackTop, true};
    memory.attachBlockCache(&cache);
    X86Interpreter interpreter(memory, cpu, limits);
    interpreter.attachBlockCache(&cache);
    int steps = 0;
    while (steps < 1000) {
        std::string stepError;
        const ExitReason reason = interpreter.step(stepError);
        ++steps;
        if (reason == ExitReason::Halted) {
            break;
        }
        CHECK(reason == ExitReason::None);
    }
    CHECK(steps == 61);
    CHECK(cache.cachedBlocks() == 3U);
    CHECK(cache.misses() == 3U);
    CHECK(cache.hits() == 58U);
    CHECK(cache.invalidations() == 0U);
    const BasicBlockCache::BlockHeader& h0 = cache.slot(BasicBlockCache::slotIndexFor(0x11200U)).header;
    CHECK(h0.valid == 1U);
    CHECK(h0.startEip == 0x11200U);
    CHECK(h0.count == BasicBlockCache::kMaxBlockInstructions);
    CHECK(h0.endEip == 0x11200U + BasicBlockCache::kMaxBlockInstructions);
    const BasicBlockCache::BlockHeader& h1 = cache.slot(BasicBlockCache::slotIndexFor(0x11218U)).header;
    CHECK(h1.valid == 1U);
    CHECK(h1.count == 24U);
    const BasicBlockCache::BlockHeader& h2 = cache.slot(BasicBlockCache::slotIndexFor(0x11230U)).header;
    CHECK(h2.valid == 1U);
    CHECK(h2.count == 13U);  // 12 NOP + HLT (terminator ends the block)
    CHECK(h2.endEip == 0x11200U + 61U);
    // No cached block may start inside the kernel trampoline region.
    for (std::uint32_t i = 0; i < BasicBlockCache::kSlotCount; ++i) {
        if (cache.slot(i).header.valid != 0U) {
            CHECK(cache.slot(i).header.startEip < kTrampolineBase);
            CHECK(cache.slot(i).header.endEip <= kTrampolineBase);
        }
    }

    // Toggling the cache off mid-run switches back to per-step decoding and
    // produces the same final state.
    const MemoryReader reader2(spanOf(xbeBytes));
    RuntimeSession on;
    CHECK(on.start(reader2, "nops.xbe"));
    int guard = 0;
    while (on.step(10) && guard < 1000) {
        ++guard;
    }
    CHECK(on.result().halted);
    const RunResult onResult = on.result();
    CHECK(on.perfStats().cachedBlocks == 3U);

    // Cache disabled from the start: no blocks, no hits, misses == instructions.
    RuntimeSession off;
    off.setBlockCacheEnabled(false);
    CHECK(!off.blockCacheEnabled());
    CHECK(off.start(reader2, "nops.xbe"));
    guard = 0;
    while (off.step(10) && guard < 1000) {
        ++guard;
    }
    CHECK(off.result().halted);
    CHECK(off.result().steps == onResult.steps);
    CHECK(off.result().eip == onResult.eip);
    CHECK(off.result().eax == onResult.eax);
    CHECK(off.result().exitReason == onResult.exitReason);
    const PerfStats offPerf = off.perfStats();
    CHECK(offPerf.cachedBlocks == 0U);
    CHECK(offPerf.cacheHits == 0U);
    CHECK(offPerf.cacheMisses == offPerf.stepsExecuted);  // every step decoded on the fly
    CHECK(offPerf.blockCacheHitRate == 0.0);
    CHECK(!offPerf.blockCacheEnabled);
    CHECK(offPerf.hitRatePermille() == 0);

    // Toggle on again and continue: caching resumes.
    off.setBlockCacheEnabled(true);
    CHECK(off.blockCacheEnabled());
    CHECK(!off.step(4) || off.isRunning() == false);  // already halted → step returns false
}

void testBlockCacheEquivalence() {
    // Hello (DbgPrint, alloc/free, loop sum) — cache ON vs OFF bit-identical.
    {
        const std::vector<std::byte> xbeBytes = buildRunnableXbe(
            buildHelloProgram(), {8, 165, 171, 49},
            {{kHelloStringVa, "Hello from CAIRNX!\n"},
             {kFmtStringVa, "alloc ok, sum=%d (0x%X) 100%%\n"},
             {kFmt2StringVa, "vals: %s|%d|%u|%x|%X|%%\n"},
             {kStr2Va, "cairn"}});
        const GuestSnapshot on = runGuestSnapshot(xbeBytes, true, "hello.xbe");
        const GuestSnapshot off = runGuestSnapshot(xbeBytes, false, "hello.xbe");
        checkSnapshotEquivalence(on, off, "Hello");
        CHECK(on.halted);
        CHECK(on.perf.cacheHits > 0U);
        CHECK(on.perf.blockCacheHitRate > 0.2);
        CHECK(on.perf.blockCacheHitRate <= 1.0);
        CHECK(on.perf.hitRatePermille() >= 0 && on.perf.hitRatePermille() <= 1000);
        CHECK(on.perf.cachedBlocks > 0U);
        CHECK(off.perf.cacheHits == 0U);
        CHECK(off.perf.cacheMisses > 0U);
        // The free path (MmFreeContiguousMemory 171) drops every cached block.
        CHECK(on.perf.cacheInvalidations >= 1U);
        // Batch runFromReader (cache ON by default) matches the session run.
        const MemoryReader reader(spanOf(xbeBytes));
        const RunResult batch = runFromReader(reader, "hello.xbe");
        CHECK(batch.halted);
        CHECK(batch.steps == on.steps);
        CHECK(batch.eax == on.eax);
        CHECK(batch.eip == on.eip);
    }

    // Broad instruction-family stress program.
    {
        const std::vector<std::byte> xbeBytes = buildRunnableXbe(
            buildStressGuestProgram(), {8, 49}, {{0x13100U, "stress=%08X\n"}});
        const GuestSnapshot on = runGuestSnapshot(xbeBytes, true, "stress.xbe");
        const GuestSnapshot off = runGuestSnapshot(xbeBytes, false, "stress.xbe");
        checkSnapshotEquivalence(on, off, "Stress");
        CHECK(on.halted);
        CHECK(on.perf.cacheHits > 0U);
        CHECK(snapshotLogContains(on, "stress="));
        CHECK(!on.logs.empty() && !on.logs[0].empty());
    }

    // Self-modifying code: guest store, HLE RtlMoveMemory and same-block SMC.
    {
        std::string patchBytes("\x33\x33\x33\x33", 4);
        const std::vector<std::byte> xbeBytes = buildRunnableXbe(
            buildSmcGuestProgram(), {8, 49, 298},
            {{0x13100U, patchBytes}, {0x13120U, "SMC ebx=%08X ecx=%08X\n"}});
        const GuestSnapshot on = runGuestSnapshot(xbeBytes, true, "smc.xbe");
        const GuestSnapshot off = runGuestSnapshot(xbeBytes, false, "smc.xbe");
        checkSnapshotEquivalence(on, off, "SMC");
        CHECK(on.halted);
        CHECK(snapshotLogContains(on, "SMC ebx=33333333 ecx=00000000"));
        CHECK(on.perf.cacheInvalidations >= 3U);  // sub block (x2) + self block
        CHECK(on.perf.cacheHits > 0U);
    }

    // ColorBar / frame-pattern demo (CairnFramePattern via HLE hook).
    {
        const std::vector<std::byte> xbeBytes =
            buildRunnableXbe(buildFramePresentProgram(), {400, 401, 402}, {});
        const GuestSnapshot on = runGuestSnapshot(xbeBytes, true, "framebar.xbe");
        const GuestSnapshot off = runGuestSnapshot(xbeBytes, false, "framebar.xbe");
        checkSnapshotEquivalence(on, off, "ColorBar");
        CHECK(on.fbActive);
        CHECK(on.fbHash != 0U);
    }

    // NV2A 2D framebuffer (PCRTC_START) demo.
    {
        const std::vector<std::byte> xbeBytes =
            buildRunnableXbe(buildNv2a2DGuestProgram(), {49}, {});
        const GuestSnapshot on = runGuestSnapshot(xbeBytes, true, "nv2a2d.xbe");
        const GuestSnapshot off = runGuestSnapshot(xbeBytes, false, "nv2a2d.xbe");
        checkSnapshotEquivalence(on, off, "NV2A2D");
        CHECK(on.fbActive);
        CHECK(on.fbHash != 0U);
    }

    // NV2A PGRAPH 3D pushbuffer demo (clear + Z-tested triangles).
    {
        const std::vector<std::byte> xbeBytes =
            buildRunnableXbe(buildPgraph3DGuestProgram(), {49}, {});
        const GuestSnapshot on = runGuestSnapshot(xbeBytes, true, "pgraph3d.xbe");
        const GuestSnapshot off = runGuestSnapshot(xbeBytes, false, "pgraph3d.xbe");
        checkSnapshotEquivalence(on, off, "PGRAPH3D");
        CHECK(on.fbActive);
        CHECK(on.fbHash != 0U);
    }

    // VFS demo (D:\ .xiso read + U:\ save write/reopen/read + timer/RTL calls).
    {
        const std::string hello = "HELLO FROM XISO VFS!\n";
        std::vector<std::byte> helloBytes = bytesOfString(hello);
        helloBytes.push_back(std::byte{0});
        const std::string payload = "CAIRNX-SAVE-0001";
        const std::vector<std::uint32_t> ordinals = {8, 49, 190, 219, 236, 211, 187, 126, 127,
                                                     128, 108, 145, 138, 99, 298, 320};
        const std::vector<std::pair<std::uint32_t, std::string>> strings = {
            {kVfsStrBanner, "CAIRNX VFS demo guest\n"},
            {kVfsStrPathD, "D:\\data\\hello.txt"},
            {kVfsStrPathU, "U:\\save.bin"},
            {kVfsStrPayload, payload},
            {kVfsStrFmtRead, "read: %s\n"},
            {kVfsStrFmtSize, "size=%d\n"},
            {kVfsStrFmtQpf, "qpf=%u\n"},
            {kVfsStrFmtSlice, "slice: %s\n"},
            {kVfsStrFmtReadback, "readback: %s\n"},
            {kVfsStrFmtFail, "VFS demo FAIL eax=0x%X\n"},
            {kVfsStrFmtOk, "VFS demo OK\n"},
            {kVfsStrFmtEvent, "event ok\n"},
            {kVfsStrFmtCopy, "copy: %s\n"},
        };
        const std::vector<std::byte> code = buildVfsDemoProgram(
            static_cast<std::uint32_t>(helloBytes.size()),
            static_cast<std::uint32_t>(payload.size()));
        const std::vector<std::byte> xbe = buildRunnableXbe(code, ordinals, strings);
        const std::vector<XisoTreeSpec> specs = {
            {"default.xbe", xbe},
            {"data/hello.txt", helloBytes},
            {"readme.txt", bytesOfString("root readme")},
        };
        const std::vector<std::byte> image = buildTreeXisoImage(specs);
        const GuestSnapshot on = runGuestSnapshot(image, true, "CAIRNX-VFS-Demo.xiso");
        const GuestSnapshot off = runGuestSnapshot(image, false, "CAIRNX-VFS-Demo.xiso");
        checkSnapshotEquivalence(on, off, "VFS");
        CHECK(on.halted && off.halted);
        CHECK(snapshotLogContains(on, "VFS demo OK"));
    }

    // Audio demo (CairnAudioSubmit + CairnAudioTone + CairnFramePattern): the
    // 48 kHz sample stream and colour-bar frame must be bit-identical.
    {
        const std::vector<std::byte> xbeBytes =
            buildRunnableXbe(buildAudioGuestProgram(), {403, 404, 402, 49}, {});
        const GuestSnapshot on = runGuestSnapshot(xbeBytes, true, "audio-demo.xbe");
        const GuestSnapshot off = runGuestSnapshot(xbeBytes, false, "audio-demo.xbe");
        checkSnapshotEquivalence(on, off, "Audio");
        CHECK(on.halted);
        CHECK(on.audioFrames == 8U + 2400U);
        CHECK(on.audioHash != 0U);
        CHECK(on.fbActive);
    }

    // Bench-Demo workload: the checksum printed by the guest must match the
    // Python reference (0x1089BD5C for 300,000 iterations) bit for bit.
    {
        const std::vector<std::byte> xbeBytes =
            buildRunnableXbe(buildBenchGuestProgram(300000U), {8, 49}, {{0x13100U, "%08X\n"}});
        const GuestSnapshot on = runGuestSnapshot(xbeBytes, true, "bench.xbe");
        const GuestSnapshot off = runGuestSnapshot(xbeBytes, false, "bench.xbe");
        checkSnapshotEquivalence(on, off, "Bench");
        CHECK(on.halted);
        CHECK(snapshotLogContains(on, "1089BD5C"));
        CHECK(on.perf.cacheHits > 2500000U);
        CHECK(on.perf.blockCacheHitRate > 0.99);
        CHECK(on.perf.hitRatePermille() >= 990);
        CHECK(on.perf.stepsExecuted == on.steps);
        CHECK(on.perf.elapsedNs > 0U);
        CHECK(on.perf.stepsPerSecond > 0.0);
        CHECK(on.perf.kips() > 0.0);
        CHECK(on.perf.mips() > 0.0);
        CHECK(on.perf.cacheMisses > 0U && on.perf.cacheMisses < 100U);
        CHECK(on.perf.cacheInvalidations == 0U);
    }
}

void testPerfStats() {
    // Session toggle, counters, render time and audio underrun propagation.
    const std::vector<std::byte> benchBytes =
        buildRunnableXbe(buildBenchGuestProgram(2000U), {8, 49}, {{0x13100U, "%08X\n"}});
    const std::vector<std::byte> nv2aBytes =
        buildRunnableXbe(buildNv2a2DGuestProgram(), {49}, {});
    const MemoryReader benchReader(spanOf(benchBytes));
    const MemoryReader nv2aReader(spanOf(nv2aBytes));

    // --- ON: cache statistics and throughput ---
    {
        RuntimeSession session;
        CHECK(session.blockCacheEnabled());  // ON by default
        CHECK(session.start(benchReader, "bench.xbe"));
        CHECK(session.blockCacheEnabled());
        int batches = 0;
        while (session.step(500) && batches < 100000) {
            ++batches;
        }
        CHECK(session.result().halted);
        const PerfStats perf = session.perfStats();
        CHECK(perf.stepsExecuted == session.result().steps);
        CHECK(perf.elapsedNs > 0U);
        CHECK(perf.stepsPerSecond > 0.0);
        CHECK(perf.mips() > 0.0 && perf.mips() < 100000.0);
        CHECK(perf.blockCacheEnabled);
        CHECK(perf.cacheHits > 10000U);
        CHECK(perf.cacheMisses > 0U && perf.cacheMisses < 50U);
        CHECK(perf.blockCacheHitRate > 0.95);
        CHECK(perf.hitRatePermille() >= 950 && perf.hitRatePermille() <= 1000);
        CHECK(perf.cachedBlocks > 0U && perf.cachedBlocks <= BasicBlockCache::kSlotCount);
        CHECK(perf.cacheInvalidations == 0U);
        CHECK(session.blockCache().hits() == perf.cacheHits);
        CHECK(session.blockCache().cachedBlocks() == perf.cachedBlocks);
        CHECK(perf.audioUnderruns == 0U);
        CHECK(perf.audioOverruns == 0U);
        CHECK(perf.lastRenderUs == 0U);  // no framebuffer attached yet
    }

    // --- OFF: identical guest result, zero hits, every step a miss ---
    {
        RuntimeSession session;
        session.setBlockCacheEnabled(false);
        CHECK(!session.blockCacheEnabled());
        CHECK(session.start(benchReader, "bench.xbe"));
        CHECK(!session.blockCacheEnabled());
        int batches = 0;
        while (session.step(500) && batches < 100000) {
            ++batches;
        }
        CHECK(session.result().halted);
        const PerfStats perf = session.perfStats();
        CHECK(!perf.blockCacheEnabled);
        CHECK(perf.cacheHits == 0U);
        CHECK(perf.cacheMisses + session.result().kernelCalls == perf.stepsExecuted);
        CHECK(perf.blockCacheHitRate == 0.0);
        CHECK(perf.hitRatePermille() == 0);
        CHECK(perf.cachedBlocks == 0U);
        CHECK(perf.stepsExecuted == session.result().steps);
        CHECK(perf.cacheMisses + session.result().kernelCalls == perf.stepsExecuted);
        CHECK(perf.elapsedNs > 0U);
        CHECK(perf.stepsPerSecond > 0.0);
    }

    // --- toggling while running: OFF -> ON resumes caching without changing results ---
    {
        RuntimeSession on;
        CHECK(on.start(benchReader, "bench.xbe"));
        while (on.step(500)) {
        }
        const RunResult onResult = on.result();

        RuntimeSession mixed;
        CHECK(mixed.start(benchReader, "bench.xbe"));
        CHECK(mixed.step(1000));       // cache ON for a while
        mixed.setBlockCacheEnabled(false);
        CHECK(!mixed.blockCacheEnabled());
        CHECK(mixed.step(1000));       // pure decode
        const std::uint64_t hitsWhileOff = mixed.perfStats().cacheHits;
        CHECK(hitsWhileOff > 0U);
        mixed.setBlockCacheEnabled(true);
        CHECK(mixed.blockCacheEnabled());
        int guard = 0;
        while (mixed.step(500) && guard < 100000) {
            ++guard;
        }
        CHECK(mixed.result().halted);
        CHECK(mixed.result().steps == onResult.steps);
        CHECK(mixed.result().eax == onResult.eax);
        CHECK(mixed.result().eip == onResult.eip);
        CHECK(mixed.result().exitReason == onResult.exitReason);
        CHECK(mixed.logs() == on.logs());
        const PerfStats mixedPerf = mixed.perfStats();
        CHECK(mixedPerf.cacheHits > hitsWhileOff);  // resumed serving from cache
        CHECK(mixedPerf.blockCacheEnabled);
    }

    // --- lastRenderUs: syncFramebuffer() time is recorded ---
    {
        RuntimeSession session;
        Framebuffer fb(640, 480);
        fb.clear(0xFF000000u);
        session.attachFramebuffer(&fb);
        CHECK(session.start(nv2aReader, "nv2a2d.xbe"));
        while (session.step(2000)) {
        }
        CHECK(session.result().halted);
        CHECK(session.perfStats().lastRenderUs == 0U);
        CHECK(session.syncFramebuffer());
        CHECK(fb.guestActive());
        const PerfStats perf = session.perfStats();
        CHECK(perf.lastRenderUs > 0U);  // 640x480 guest copy takes at least 1 us
        CHECK(perf.lastRenderUs < 10000000U);
    }

    // --- audioUnderruns: silence-filled frames from the attached AudioBuffer ---
    {
        RuntimeSession session;
        AudioBuffer audio(48000);
        session.attachAudio(&audio);
        CHECK(session.start(nv2aReader, "nv2a2d.xbe"));
        std::vector<int16_t> pcm(256 * 2, 0);
        CHECK(audio.readSamples(pcm.data(), 256U) == 0U);  // empty -> 256 underrun frames
        CHECK(audio.underrunFrames() == 256U);
        while (session.step(2000)) {
        }
        const PerfStats perf = session.perfStats();
        CHECK(perf.audioUnderruns == 256U);
        CHECK(perf.audioOverruns == 0U);
        CHECK(perf.stepsExecuted == session.result().steps);
    }
}

std::vector<std::byte> buildStateLoopProgram() {
    // Guest program for the phase-10 save-state tests. It sets a marker and a
    // pixel, enables the NV2A 2D framebuffer through PCRTC_START, allocates
    // 64 bytes of HLE heap (through kernel thunk slot 0 = ordinal 165) and
    // writes a value there, loads constant registers, then spins in an
    // infinite counter loop (so the test can stop it mid-run at any point).
    CodeBuilder b;
    b.emitBytes({0xC7, 0x05});
    b.emit32(0x00900004U);
    b.emit32(0xCAFEBABEU);  // mov dword [0x00900004], 0xCAFEBABE
    b.emitBytes({0xC7, 0x05});
    b.emit32(0x00100000U);
    b.emit32(0x00FF00FFU);  // mov dword [0x00100000], 0x00FF00FF (framebuffer pixel 0,0)
    b.emitBytes({0xC7, 0x05});
    b.emit32(0xFD600800U);
    b.emit32(0x00100000U);  // mov dword [PCRTC_START], 0x00100000
    b.emitBytes({0x6A, 0x40, 0xFF, 0x15});
    b.emit32(0x12000U);     // push 64; call [0x12000] (MmAllocateContiguousMemory)
    b.emitBytes({0x89, 0xC6});
    b.emitBytes({0xC7, 0x06});
    b.emit32(0x13572468U);  // mov esi, eax; mov dword [esi], 0x13572468
    b.emit8(0xBB);
    b.emit32(0x11223344U);  // mov ebx, 0x11223344
    b.emit8(0xBF);
    b.emit32(0x55667788U);  // mov edi, 0x55667788
    b.emitBytes({0x31, 0xC9});
    b.emit8(0xBA);
    b.emit32(1U);           // xor ecx, ecx; mov edx, 1
    const std::size_t loopStart = b.pos();
    b.emitBytes({0x8B, 0x05});
    b.emit32(0x00900000U);  // mov eax, [0x00900000]
    b.emit8(0x40);          // inc eax
    b.emitBytes({0x89, 0x05});
    b.emit32(0x00900000U);  // mov [0x00900000], eax
    b.emitBytes({0x83, 0xC0, 0x03});  // add eax, 3
    b.emit8(0x41);          // inc ecx
    b.emit8(0xEB);
    const std::size_t relPos = b.pos();
    b.emit8(0);
    const auto rel = static_cast<std::int8_t>(
        static_cast<std::ptrdiff_t>(loopStart) - static_cast<std::ptrdiff_t>(relPos + 1));
    b.patch8(relPos, rel);
    return b.bytes;
}

std::uint32_t readLe32(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
    if (offset + 4 > bytes.size()) {
        return 0;
    }
    return static_cast<std::uint32_t>(bytes[offset]) |
           (static_cast<std::uint32_t>(bytes[offset + 1]) << 8) |
           (static_cast<std::uint32_t>(bytes[offset + 2]) << 16) |
           (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
}

void writeLe32(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value) {
    if (offset + 4 > bytes.size()) {
        return;
    }
    bytes[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    bytes[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
    bytes[offset + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFFU);
    bytes[offset + 3] = static_cast<std::uint8_t>((value >> 24) & 0xFFU);
}

std::uint32_t recomputeSaveStateCrc(std::vector<std::uint8_t>& bytes) {
    if (bytes.size() < kSaveStateHeaderSize) {
        return 0;
    }
    const std::span<const std::uint8_t> payload(bytes.data() + kSaveStateHeaderSize,
                                                bytes.size() - kSaveStateHeaderSize);
    const std::uint32_t crc = saveStateCrc32(payload);
    writeLe32(bytes, 16, crc);
    return crc;
}

bool cpuEquals(const CpuState& a, const CpuState& b) {
    return a.eax == b.eax && a.ecx == b.ecx && a.edx == b.edx && a.ebx == b.ebx &&
           a.esp == b.esp && a.ebp == b.ebp && a.esi == b.esi && a.edi == b.edi &&
           a.eip == b.eip && a.eflags == b.eflags;
}

void testHostSaveStore() {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path base = fs::temp_directory_path() /
                          ("cairn_hostsave_" +
                           std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(base, ec);

    HostSaveStore store;
    CHECK(!store.configured());
    CHECK(store.driveDirectory('U').empty());
    CHECK(HostSaveStore::isValidTitleId("4E465336"));
    CHECK(HostSaveStore::isValidTitleId("VFS_DEMO-1"));
    CHECK(!HostSaveStore::isValidTitleId(""));
    CHECK(!HostSaveStore::isValidTitleId("../bad"));
    CHECK(!HostSaveStore::isValidTitleId("a/b"));
    CHECK(!HostSaveStore::isValidTitleId("a b"));
    CHECK(!HostSaveStore::isValidTitleId(std::string(33, 'A')));
    CHECK(HostSaveStore::isSafeRelativePath("tdata/4d530004/save.bin"));
    CHECK(!HostSaveStore::isSafeRelativePath("../escape.bin"));
    CHECK(!HostSaveStore::isSafeRelativePath("a/../../b.bin"));
    CHECK(!HostSaveStore::isSafeRelativePath("/abs.bin"));
    CHECK(!HostSaveStore::isSafeRelativePath("a\\b.bin"));
    CHECK(!HostSaveStore::isSafeRelativePath("UPPER.bin"));
    CHECK(!HostSaveStore::isSafeRelativePath("a//b.bin"));
    CHECK(!HostSaveStore::isSafeRelativePath(""));

    // Invalid roots / Title IDs are rejected and leave the store unconfigured.
    CHECK(!store.setSaveRoot(base.string(), "../bad"));
    CHECK(!store.setSaveRoot(base.string(), "VFS6/../x"));
    CHECK(!store.setSaveRoot(base.string(), ""));
    CHECK(!store.setSaveRoot(base.string(), "a b"));
    CHECK(!store.setSaveRoot((base / ".." / "escape").string(), "4E465336"));
    CHECK(!store.setSaveRoot("", "4E465336"));
    CHECK(!store.configured());
    CHECK(!store.lastError().empty());

    CHECK(store.setSaveRoot(base.string(), "4e465336"));
    CHECK(store.configured());
    CHECK(store.titleId() == "4E465336");
    CHECK(store.driveDirectory('T') == (base / "4E465336" / "T").generic_string());
    CHECK(store.driveDirectory('U') == (base / "4E465336" / "U").generic_string());
    CHECK(store.driveDirectory('D').empty());
    CHECK(fs::is_directory(base / "4E465336" / "T"));
    CHECK(fs::is_directory(base / "4E465336" / "U"));

    // Atomic write + read round trip (nested path, uppercase drive accepted).
    const std::vector<std::byte> payload = bytesOfString("CAIRNX-SAVE-0001");
    std::string err;
    CHECK(store.writeHostFile('U', "tdata/4d530004/save.bin", spanOf(payload), &err));
    CHECK(err.empty());
    CHECK(fs::exists(base / "4E465336" / "U" / "tdata" / "4d530004" / "save.bin"));
    CHECK(!fs::exists(base / "4E465336" / "U" / "tdata" / "4d530004" / "save.bin.tmp"));
    std::vector<std::byte> readBack;
    CHECK(store.readHostFile('u', "tdata/4d530004/save.bin", readBack, &err));
    CHECK(readBack == payload);
    CHECK(store.listHostFiles('U').size() == 1U);
    CHECK(store.listHostFiles('U')[0] == "tdata/4d530004/save.bin");
    CHECK(store.listHostFiles('T').empty());
    const std::uint64_t writtenAfterFirst = store.filesWritten();
    CHECK(writtenAfterFirst == 1U);
    CHECK(store.bytesWritten() == payload.size());

    // Path escapes and Xbox-invalid names never touch the filesystem.
    const std::uint32_t rejectedBefore = store.rejectedWrites();
    CHECK(!store.writeHostFile('U', "../escape.bin", spanOf(payload), &err));
    CHECK(!store.writeHostFile('U', "tdata/../../escape.bin", spanOf(payload), &err));
    CHECK(!store.writeHostFile('U', "/abs.bin", spanOf(payload), &err));
    CHECK(!store.writeHostFile('U', "a\\..\\b.bin", spanOf(payload), &err));
    CHECK(!store.writeHostFile('U', "UPPER.bin", spanOf(payload), &err));
    CHECK(!store.writeHostFile('U', "a//b.bin", spanOf(payload), &err));
    CHECK(!store.writeHostFile('U', "", spanOf(payload), &err));
    CHECK(!store.writeHostFile('U', "bad|name.bin", spanOf(payload), &err));
    CHECK(!store.writeHostFile('D', "x.bin", spanOf(payload), &err));
    CHECK(store.rejectedWrites() >= rejectedBefore + 8U);
    CHECK(!fs::exists(base / "4E465336" / "escape.bin"));
    CHECK(!fs::exists(base / "escape.bin"));
    CHECK(!fs::exists(base / "4E465336" / "U" / "escape.bin"));
    CHECK(store.filesWritten() == writtenAfterFirst);

    // 16 MiB per-file cap: exactly 16 MiB is accepted, 16 MiB + 1 is rejected.
    std::vector<std::byte> maxFile(kVfsMaxMemoryFileSize, std::byte{0x5A});
    CHECK(store.writeHostFile('U', "big/exact.bin", spanOf(maxFile), &err));
    std::vector<std::byte> tooBig(kVfsMaxMemoryFileSize + 1U, std::byte{0x11});
    CHECK(!store.writeHostFile('U', "big/too_big.bin", spanOf(tooBig), &err));
    CHECK(err.find("16 MiB") != std::string::npos);
    CHECK(!fs::exists(base / "4E465336" / "U" / "big" / "too_big.bin"));
    CHECK(store.readHostFile('U', "big/exact.bin", readBack, &err));
    CHECK(readBack.size() == kVfsMaxMemoryFileSize);
    CHECK(store.removeHostFile('U', "big/exact.bin", &err));
    // An empty payload (truncate notification) writes a zero-byte file.
    CHECK(store.writeHostFile('T', "title/log.txt", std::span<const std::byte>(), &err));
    CHECK(fs::exists(base / "4E465336" / "T" / "title" / "log.txt"));
    CHECK(fs::file_size(base / "4E465336" / "T" / "title" / "log.txt") == 0U);
    CHECK(store.removeHostFile('T', "title/log.txt", &err));
    CHECK(!store.removeHostFile('T', "title/log.txt", &err));  // already gone
    // Remove the first nested save so only two host files remain below.
    CHECK(store.removeHostFile('U', "tdata/4d530004/save.bin", &err));
    CHECK(!store.removeHostFile('U', "tdata/4d530004/save.bin", &err));
    CHECK(!fs::exists(base / "4E465336" / "U" / "tdata" / "4d530004" / "save.bin"));

    // importMemoryFile validates the same way as the store.
    const std::vector<std::byte> body = bytesOfString("HOST-SAVE!");
    VirtualFileSystem fresh;
    CHECK(fresh.importMemoryFile('U', "save.bin", spanOf(body), &err));
    CHECK(!fresh.importMemoryFile('U', "../escape.bin", spanOf(body), &err));
    CHECK(!fresh.importMemoryFile('U', "bad\\name.bin", spanOf(body), &err));
    CHECK(!fresh.importMemoryFile('D', "x.bin", spanOf(body), &err));
    CHECK(!fresh.importMemoryFile('U', "huge.bin", spanOf(tooBig), &err));

    // Host files -> loadInto() -> VFS (replaces same-path entries).
    CHECK(store.writeHostFile('U', "save.bin", spanOf(body), &err));
    CHECK(store.writeHostFile('T', "tdata/cache/blob.bin", spanOf(payload), &err));
    VirtualFileSystem imported;
    err.clear();
    const std::size_t loadedCount = store.loadInto(imported, &err);
    CHECK(err.empty());
    CHECK(loadedCount == 2U);
    CHECK(imported.memoryFileCount('U') == 1U);
    CHECK(imported.memoryFileCount('T') == 1U);
    std::vector<std::byte> stored;
    CHECK(imported.readMemoryFile('U', "save.bin", stored));
    CHECK(stored == body);
    CHECK(imported.readMemoryFile('T', "tdata/cache/blob.bin", stored));
    CHECK(stored == payload);
    CHECK(store.filesLoaded() == 2U);
    CHECK(imported.stat("U:\\save.bin").size == body.size());

    // VfsSaveHook: VFS writes/truncates/removes are mirrored atomically.
    VirtualFileSystem hooked;
    hooked.setSaveHook(&store);
    VfsOpenOptions createOptions;
    createOptions.read = true;
    createOptions.write = true;
    createOptions.create = true;
    VfsOpenResult opened = hooked.open("U:\\live.bin", createOptions);
    CHECK(opened.status == VfsStatus::Ok);
    const std::uint64_t removedBefore = store.filesRemoved();
    const std::uint64_t flushesBefore = store.flushes();
    CHECK(hooked.write(opened.handle, 0, spanOf(body)).bytes == body.size());
    CHECK(store.readHostFile('U', "live.bin", readBack, &err));
    CHECK(readBack == body);
    CHECK(hooked.truncate(opened.handle, 0) == VfsStatus::Ok);
    CHECK(store.readHostFile('U', "live.bin", readBack, &err));
    CHECK(readBack.empty());
    CHECK(hooked.close(opened.handle) == VfsStatus::Ok);
    CHECK(hooked.remove("U:\\live.bin") == VfsStatus::Ok);
    CHECK(!fs::exists(base / "4E465336" / "U" / "live.bin"));
    CHECK(store.filesRemoved() == removedBefore + 1U);
    hooked.flushSaves();
    CHECK(store.flushes() == flushesBefore + 1U);
    hooked.setSaveHook(nullptr);

    // Guest integration: CAIRNX-VFS-Demo guest program writes U:\save.bin and
    // the HostSaveStore mirrors it to <root>/<TitleID>/U/save.bin.
    const std::string demoPayload = "CAIRNX-SAVE-0001";
    std::vector<std::byte> helloBytes = bytesOfString("HELLO FROM XISO VFS!\n");
    helloBytes.push_back(std::byte{0});
    const std::vector<std::uint32_t> ordinals = {8, 49, 190, 219, 236, 211, 187, 126, 127, 128, 108, 145, 138, 99, 298, 320};
    const std::vector<std::pair<std::uint32_t, std::string>> strings = {
        {kVfsStrBanner, "CAIRNX VFS demo guest\n"},
        {kVfsStrPathD, "D:\\data\\hello.txt"},
        {kVfsStrPathU, "U:\\save.bin"},
        {kVfsStrPayload, demoPayload},
        {kVfsStrFmtRead, "read: %s\n"},
        {kVfsStrFmtSize, "size=%d\n"},
        {kVfsStrFmtQpf, "qpf=%u\n"},
        {kVfsStrFmtSlice, "slice: %s\n"},
        {kVfsStrFmtReadback, "readback: %s\n"},
        {kVfsStrFmtFail, "VFS demo FAIL eax=0x%X\n"},
        {kVfsStrFmtOk, "VFS demo OK\n"},
        {kVfsStrFmtEvent, "event ok\n"},
        {kVfsStrFmtCopy, "copy: %s\n"},
    };
    const std::vector<std::byte> code = buildVfsDemoProgram(
        static_cast<std::uint32_t>(helloBytes.size()),
        static_cast<std::uint32_t>(demoPayload.size()));
    const std::vector<std::byte> xbe = buildRunnableXbe(code, ordinals, strings);
    const std::vector<XisoTreeSpec> specs = {
        {"default.xbe", xbe},
        {"data/hello.txt", helloBytes},
    };
    const std::vector<std::byte> image = buildTreeXisoImage(specs);
    const MemoryReader reader(spanOf(image));
    HostSaveStore guestStore;
    CHECK(guestStore.setSaveRoot(base.string(), "4E4D5832"));
    {
        RuntimeSession session;
        CHECK(session.start(reader, "CAIRNX-VFS-Demo.xiso"));
        CHECK(session.result().titleId == "4E4D5832");
        session.vfs().setSaveHook(&guestStore);
        int batches = 0;
        while (session.step(5000) && batches < 100000) {
            ++batches;
        }
        CHECK(session.result().halted);
        CHECK(guestStore.flushes() >= 1U);  // finalize() flushed on halt
        std::vector<std::byte> hostSave;
        CHECK(guestStore.readHostFile('U', "save.bin", hostSave, &err));
        std::string hostText;
        for (const std::byte b : hostSave) {
            hostText.push_back(static_cast<char>(std::to_integer<unsigned char>(b)));
        }
        CHECK(hostText == demoPayload);
        CHECK(fs::exists(base / "4E4D5832" / "U" / "save.bin"));
        CHECK(fs::exists(base / "4E4D5832" / "T"));
    }
    // A second session gets the persisted save back through loadInto().
    {
        RuntimeSession session;
        CHECK(session.start(reader, "CAIRNX-VFS-Demo.xiso"));
        std::string loadError;
        CHECK(guestStore.loadInto(session.vfs(), &loadError) == 1U);
        CHECK(session.vfs().stat("U:\\save.bin").exists);
        CHECK(session.vfs().stat("U:\\save.bin").size == demoPayload.size());
        std::vector<std::byte> storedBytes;
        CHECK(session.vfs().readMemoryFile('U', "save.bin", storedBytes));
        CHECK(storedBytes == bytesOfString(demoPayload));
    }

    guestStore.reset();
    CHECK(!guestStore.configured());
    store.reset();
    CHECK(!store.configured());
    fs::remove_all(base, ec);
}

void testSaveStateRecovery() {
    const std::vector<std::byte> code = buildStateLoopProgram();
    const std::vector<std::byte> xbe = buildRunnableXbe(code, {165}, {});
    const MemoryReader reader(spanOf(xbe));

    RuntimeSession session;
    Framebuffer framebuffer;
    session.attachFramebuffer(&framebuffer);
    CHECK(session.start(reader, "state-loop.xbe"));
    CHECK(session.isLoaded());
    CHECK(session.isRunning());

    // Run until the guest loop counter passes 20.
    int batches = 0;
    while (session.step(50) && guestRead32(session.memory(), 0x00900000U) < 20U && batches < 10000) {
        ++batches;
    }
    CHECK(batches < 10000);
    CHECK(session.isRunning());
    const std::uint32_t counterBefore = guestRead32(session.memory(), 0x00900000U);
    CHECK(counterBefore >= 20U);
    CHECK(guestRead32(session.memory(), 0x00900004U) == 0xCAFEBABEU);
    CHECK(guestRead32(session.memory(), 0x00100000U) == 0x00FF00FFU);
    CHECK(session.nv2a().enabled());
    CHECK(session.nv2a().pcrtcStart() == 0x00100000U);
    CHECK(session.nv2a().width() == kNv2aDefaultFbWidth);
    CHECK(session.nv2a().height() == kNv2aDefaultFbHeight);
    CHECK(session.kernel().activeAllocations() == 1U);
    CHECK(session.cpu().ebx == 0x11223344U);
    CHECK(session.cpu().edi == 0x55667788U);
    CHECK(session.cpu().edx == 1U);
    const std::uint32_t heapPointer = session.cpu().esi;
    CHECK(heapPointer >= session.kernel().saveHeapState().allocated.front().first);
    CHECK(guestRead32(session.memory(), heapPointer) == 0x13572468U);
    const CpuState cpuBefore = session.cpu();
    const KernelHle::HeapState heapBefore = session.kernel().saveHeapState();
    const Nv2a2DState nv2aBefore = session.nv2a().saveState();
    const std::uint64_t stepsBefore = session.executedSteps();

    // Save the state and check the CRNS v1 container.
    std::vector<std::uint8_t> bytes;
    std::string error;
    CHECK(saveState(session, bytes, &error));
    CHECK(error.empty());
    CHECK(bytes.size() > kSaveStateHeaderSize);
    CHECK(std::memcmp(bytes.data(), kSaveStateMagic, 4) == 0);
    CHECK(readLe32(bytes, 4) == kSaveStateVersion);
    CHECK(readLe32(bytes, 8) == kSaveStateFlagSparseRle);
    CHECK(readLe32(bytes, 12) == static_cast<std::uint32_t>(bytes.size() - kSaveStateHeaderSize));
    CHECK(readLe32(bytes, 20) == static_cast<std::uint32_t>(bytes.size()));
    CHECK(readLe32(bytes, 24) == 0U);
    CHECK(readLe32(bytes, 28) == 0U);
    const std::span<const std::uint8_t> payloadSpan(bytes.data() + kSaveStateHeaderSize,
                                                    bytes.size() - kSaveStateHeaderSize);
    CHECK(readLe32(bytes, 16) == saveStateCrc32(payloadSpan));
    // Sparse + RLE: far smaller than the 64 MiB guest RAM image.
    CHECK(bytes.size() < 512U * 1024U);

    // Keep running: several registers, RAM and the guest time advance.
    batches = 0;
    while (session.step(50) && guestRead32(session.memory(), 0x00900000U) < 100U && batches < 10000) {
        ++batches;
    }
    CHECK(guestRead32(session.memory(), 0x00900000U) >= 100U);
    CHECK(!cpuEquals(session.cpu(), cpuBefore));
    CHECK(session.executedSteps() > stepsBefore);

    // Restore: every register, the guest RAM, NV2A PCRTC_START and the HLE
    // heap come back exactly.
    CHECK(loadState(session, bytes, &error));
    CHECK(error.empty());
    CHECK(cpuEquals(session.cpu(), cpuBefore));
    CHECK(session.cpu().esi == heapPointer);
    CHECK(session.cpu().eip == cpuBefore.eip);
    CHECK(session.cpu().esp == cpuBefore.esp);
    CHECK(session.cpu().eflags == cpuBefore.eflags);
    CHECK(guestRead32(session.memory(), 0x00900000U) == counterBefore);
    CHECK(guestRead32(session.memory(), 0x00900004U) == 0xCAFEBABEU);
    CHECK(guestRead32(session.memory(), 0x00100000U) == 0x00FF00FFU);
    CHECK(guestRead32(session.memory(), heapPointer) == 0x13572468U);
    CHECK(session.executedSteps() == stepsBefore);
    CHECK(session.isRunning());
    const Nv2a2DState nv2aAfter = session.nv2a().saveState();
    CHECK(nv2aAfter.pcrtcStart == nv2aBefore.pcrtcStart);
    CHECK(nv2aAfter.enabled == nv2aBefore.enabled);
    CHECK(nv2aAfter.width == nv2aBefore.width);
    CHECK(nv2aAfter.height == nv2aBefore.height);
    CHECK(nv2aAfter.pcrtcIntr == nv2aBefore.pcrtcIntr);
    CHECK(nv2aAfter.pfbCfg0 == nv2aBefore.pfbCfg0);
    CHECK(nv2aAfter.misc.size() == nv2aBefore.misc.size());
    CHECK(session.nv2a().pcrtcStart() == 0x00100000U);
    const KernelHle::HeapState heapAfter = session.kernel().saveHeapState();
    CHECK(heapAfter.heapBump == heapBefore.heapBump);
    CHECK(heapAfter.allocated == heapBefore.allocated);
    CHECK(heapAfter.freeBlocks == heapBefore.freeBlocks);
    CHECK(heapAfter.events == heapBefore.events);
    CHECK(heapAfter.tickCount == heapBefore.tickCount);
    CHECK(heapAfter.systemTime == heapBefore.systemTime);
    CHECK(heapAfter.kernelCalls == heapBefore.kernelCalls);
    CHECK(heapAfter.apuControl == heapBefore.apuControl);
    CHECK(heapAfter.apuSampleRate == heapBefore.apuSampleRate);

    // Deterministic replay: save after load is byte-identical, and 300 steps
    // from the restored point produce the same state as loading again.
    std::vector<std::uint8_t> afterLoad;
    CHECK(saveState(session, afterLoad, &error));
    CHECK(afterLoad == bytes);
    for (int i = 0; i < 6; ++i) {
        (void)session.step(50);
    }
    std::vector<std::uint8_t> continuedA;
    CHECK(saveState(session, continuedA, &error));
    CHECK(continuedA != bytes);
    CHECK(loadState(session, bytes, &error));
    for (int i = 0; i < 6; ++i) {
        (void)session.step(50);
    }
    std::vector<std::uint8_t> continuedB;
    CHECK(saveState(session, continuedB, &error));
    CHECK(continuedA == continuedB);

    // Member wrappers behave the same as the free functions.
    std::vector<std::uint8_t> memberBytes;
    CHECK(session.saveState(memberBytes, &error));
    CHECK(memberBytes == continuedB);
    CHECK(session.loadState(memberBytes, &error));
    CHECK(session.isRunning());

    // The restored NV2A 2D state still drives the framebuffer output path
    // (done last because flushing clears the register dirty flag).
    CHECK(session.syncFramebuffer());
    CHECK(framebuffer.guestActive());
    CHECK(framebuffer.getPixel(0, 0) == 0xFFFF00FFU);  // alpha 0xFF promoted
}

void testSaveStateRejection() {
    const std::vector<std::byte> code = buildStateLoopProgram();
    const std::vector<std::byte> xbeA = buildRunnableXbe(code, {165}, {});
    XbeOptions optionsB;
    optionsB.titleId = 0xCAFEBABEU;
    optionsB.title = u"Other Game";
    const std::vector<std::byte> xbeB = buildRunnableXbe(code, {165}, {}, optionsB);
    const MemoryReader readerA(spanOf(xbeA));
    const MemoryReader readerB(spanOf(xbeB));

    RuntimeSession sessionA;
    CHECK(sessionA.start(readerA, "a.xbe"));
    CHECK(sessionA.result().titleId == "4E4D5832");
    for (int i = 0; i < 4; ++i) {
        (void)sessionA.step(50);
    }
    std::vector<std::uint8_t> goodA;
    std::string error;
    CHECK(saveState(sessionA, goodA, &error));
    const CpuState cpuA = sessionA.cpu();
    const std::uint32_t counterA = guestRead32(sessionA.memory(), 0x00900000U);
    const std::uint64_t stepsA = sessionA.executedSteps();

    auto expectRejected = [&](const std::vector<std::uint8_t>& blob,
                              const char* needle) {
        std::string rejectError;
        CHECK(!loadState(sessionA, blob, &rejectError));
        CHECK(!rejectError.empty());
        CHECK(rejectError.find(needle) != std::string::npos);
        // The live session must be untouched after a rejected load.
        CHECK(cpuEquals(sessionA.cpu(), cpuA));
        CHECK(guestRead32(sessionA.memory(), 0x00900000U) == counterA);
        CHECK(sessionA.executedSteps() == stepsA);
        CHECK(sessionA.isRunning());
        CHECK(guestRead32(sessionA.memory(), 0x00100000U) == 0x00FF00FFU);
    };

    // Corrupted payload byte -> CRC mismatch.
    {
        std::vector<std::uint8_t> bad = goodA;
        bad.back() ^= 0xFFU;
        expectRejected(bad, "CRC");
    }
    {
        std::vector<std::uint8_t> bad = goodA;
        bad[kSaveStateHeaderSize + 5U] ^= 0x01U;
        expectRejected(bad, "CRC");
    }
    // Wrong magic.
    {
        std::vector<std::uint8_t> bad = goodA;
        bad[0] = 'X';
        expectRejected(bad, "magic");
    }
    // Unsupported version (even with a valid CRC).
    {
        std::vector<std::uint8_t> bad = goodA;
        writeLe32(bad, 4, kSaveStateVersion + 1U);
        (void)recomputeSaveStateCrc(bad);
        expectRejected(bad, "version");
    }
    // Unknown flag bits.
    {
        std::vector<std::uint8_t> bad = goodA;
        writeLe32(bad, 8, 0x80000001U);
        expectRejected(bad, "flags");
    }
    // Truncated / too small / trailing garbage.
    {
        std::vector<std::uint8_t> bad = goodA;
        bad.resize(bad.size() - 10U);
        expectRejected(bad, "size");
    }
    {
        std::vector<std::uint8_t> bad(goodA.begin(), goodA.begin() + 16);
        expectRejected(bad, "too small");
    }
    {
        std::vector<std::uint8_t> bad = goodA;
        bad.push_back(0x00);
        expectRejected(bad, "size");
    }
    // Wrong Title ID with a valid CRC (snapshot from another game).
    {
        RuntimeSession sessionB;
        CHECK(sessionB.start(readerB, "b.xbe"));
        CHECK(sessionB.result().titleId == "CAFEBABE");
        for (int i = 0; i < 4; ++i) {
            (void)sessionB.step(50);
        }
        std::vector<std::uint8_t> goodB;
        CHECK(saveState(sessionB, goodB, &error));
        std::string rejectError;
        CHECK(!loadState(sessionA, goodB, &rejectError));
        CHECK(rejectError.find("Title ID") != std::string::npos);
        CHECK(cpuEquals(sessionA.cpu(), cpuA));
        CHECK(guestRead32(sessionA.memory(), 0x00900000U) == counterA);
        CHECK(sessionA.executedSteps() == stepsA);
        std::string reverseError;
        CHECK(!loadState(sessionB, goodA, &reverseError));
        CHECK(reverseError.find("Title ID") != std::string::npos);
    }
    // Invalid NV2A register value with a valid CRC (misaligned PCRTC_START).
    {
        std::vector<std::uint8_t> bad = goodA;
        // Payload layout: titleId text (4+8) + steps (8) + cpu (40) +
        // x87 state (8 doubles + 4 u32 = 80, CRNS v2) + phase-12 registers
        // (6 segment u32 + FS.base u32 + TSC u64 + 8x16 XMM + MXCSR u32 = 168,
        // CRNS v3) + pcrtcIntr (4) + pcrtcIntrEn (4) + pcrtcStart (4).
        const std::size_t pcrtcStartOffset =
            kSaveStateHeaderSize + 4U + 8U + 8U + 40U + 80U + 168U + 8U;
        CHECK(readLe32(bad, pcrtcStartOffset) == 0x00100000U);
        writeLe32(bad, pcrtcStartOffset, 0x00100001U);  // misaligned -> invalid
        (void)recomputeSaveStateCrc(bad);
        expectRejected(bad, "NV2A");
    }
    // Unloaded sessions reject save and load.
    {
        RuntimeSession empty;
        std::vector<std::uint8_t> out;
        std::string emptyError;
        CHECK(!saveState(empty, out, &emptyError));
        CHECK(!emptyError.empty());
        CHECK(out.empty());
        emptyError.clear();
        CHECK(!loadState(empty, goodA, &emptyError));
        CHECK(!emptyError.empty());
        CHECK(!empty.saveState(out, &emptyError));
        CHECK(!empty.loadState(goodA, &emptyError));
    }
}

// --- Phase 11: x86/x87 instruction expansion and nxdk-compatible kernel HLE ---

void testPhase11X86Instructions() {
    // REPE CMPSB stops at the first differing byte (ecx not exhausted).
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        const std::vector<std::byte> left = bytesOfString("ABCDX");
        const std::vector<std::byte> right = bytesOfString("ABCZZ");
        CHECK(memory.write(0x2000U, std::span<const std::byte>(left.data(), left.size())));
        CHECK(memory.write(0x2100U, std::span<const std::byte>(right.data(), right.size())));
        CodeBuilder b;
        b.emit8(0xFC);  // cld
        b.emit8(0xBE); b.emit32(0x2000U);
        b.emit8(0xBF); b.emit32(0x2100U);
        b.emit8(0xB9); b.emit32(5U);
        b.emitBytes({0xF3, 0xA6});  // repe cmpsb
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(state.ecx == 1U);
        CHECK(state.esi == 0x2004U);
        CHECK(state.edi == 0x2104U);
        CHECK(!state.flag(cpu_flags::ZF));
        CHECK(state.flag(cpu_flags::CF));  // 'D' < 'Z'
    }
    // REPNE CMPSB stops as soon as two bytes are equal.
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        const std::vector<std::byte> left = bytesOfString("ABCD");
        const std::vector<std::byte> right = bytesOfString("AXCD");
        CHECK(memory.write(0x2000U, std::span<const std::byte>(left.data(), left.size())));
        CHECK(memory.write(0x2100U, std::span<const std::byte>(right.data(), right.size())));
        CodeBuilder b;
        b.emit8(0xFC);
        b.emit8(0xBE); b.emit32(0x2000U);
        b.emit8(0xBF); b.emit32(0x2100U);
        b.emit8(0xB9); b.emit32(4U);
        b.emitBytes({0xF2, 0xA6});  // repne cmpsb
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(state.ecx == 3U);
        CHECK(state.flag(cpu_flags::ZF));
        CHECK(state.esi == 0x2001U);
        CHECK(state.edi == 0x2101U);
    }
    // REPE SCASD and REPE SCASB.
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        CHECK(putGuest32(memory, 0x2200U, 5U));
        CHECK(putGuest32(memory, 0x2204U, 7U));
        CHECK(putGuest32(memory, 0x2208U, 7U));
        const std::vector<std::byte> text = bytesOfString("AAAB");
        CHECK(memory.write(0x2300U, std::span<const std::byte>(text.data(), text.size())));
        CodeBuilder b;
        b.emit8(0xFC);
        b.emit8(0xB8); b.emit32(7U);  // mov eax, 7
        b.emit8(0xBF); b.emit32(0x2200U);
        b.emit8(0xB9); b.emit32(3U);
        b.emitBytes({0xF3, 0xAF});  // repe scasd
        b.emitBytes({0x31, 0xC0});  // xor eax, eax
        b.emit8(0xB0); b.emit8(0x41);  // mov al, 'A'
        b.emit8(0xBF); b.emit32(0x2300U);
        b.emit8(0xB9); b.emit32(4U);
        b.emitBytes({0xF3, 0xAE});  // repe scasb
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(state.ecx == 0U);
        CHECK(state.edi == 0x2304U);
        CHECK(!state.flag(cpu_flags::ZF));
    }
    // IDIV / DIV (32-bit and 8-bit).
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        CodeBuilder b;
        b.emit8(0xB8); b.emit32(0xFFFFFF9CU);  // mov eax, -100
        b.emit8(0x99);                         // cdq
        b.emit8(0xB9); b.emit32(7U);
        b.emitBytes({0xF7, 0xF9});             // idiv ecx -> eax=-14 edx=-2
        b.emitBytes({0x89, 0x05}); b.emit32(0x2500U);
        b.emitBytes({0x89, 0x15}); b.emit32(0x2504U);
        b.emitBytes({0x31, 0xD2});             // xor edx, edx
        b.emit8(0xB8); b.emit32(100U);
        b.emit8(0xB9); b.emit32(7U);
        b.emitBytes({0xF7, 0xF1});             // div ecx -> eax=14 edx=2
        b.emitBytes({0x89, 0x05}); b.emit32(0x2508U);
        b.emitBytes({0x89, 0x15}); b.emit32(0x250CU);
        b.emit8(0xB8); b.emit32(0xFF9CU);      // eax = 0xFF9C (AX = -100)
        b.emit8(0xBB); b.emit32(7U);
        b.emitBytes({0xF6, 0xFB});             // idiv bl -> AL=0xF2 AH=0xFE
        b.emitBytes({0x89, 0x05}); b.emit32(0x2510U);
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(guestRead32(memory, 0x2500U) == 0xFFFFFFF2U);
        CHECK(guestRead32(memory, 0x2504U) == 0xFFFFFFFEU);
        CHECK(guestRead32(memory, 0x2508U) == 14U);
        CHECK(guestRead32(memory, 0x250CU) == 2U);
        CHECK((guestRead32(memory, 0x2510U) & 0xFFFFU) == 0xFEF2U);
    }
    // Divide error (zero divisor) and quotient overflow fail safely.
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        CodeBuilder b;
        b.emitBytes({0x31, 0xD2});  // xor edx, edx
        b.emit8(0xB8); b.emit32(10U);
        b.emitBytes({0x31, 0xC9});  // xor ecx, ecx
        b.emitBytes({0xF7, 0xF1});  // div ecx
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(!runDirect(memory, state, error));
        CHECK(error.find("divide error") != std::string::npos);
    }
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        CodeBuilder b;
        b.emit8(0xBA); b.emit32(1U);            // mov edx, 1
        b.emit8(0xB8); b.emit32(0xFFFFFFFFU);  // mov eax, -1
        b.emit8(0xB9); b.emit32(1U);
        b.emitBytes({0xF7, 0xF1});             // div ecx -> overflow
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(!runDirect(memory, state, error));
        CHECK(error.find("divide error") != std::string::npos);
    }
    // SETcc, CMOVcc, BSF/BSR, BT/BTS/BTR/BTC (register, immediate and memory forms).
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        CHECK(putGuest32(memory, 0x2600U, 0U));
        CodeBuilder b;
        b.emitBytes({0x31, 0xC0});  // xor eax, eax
        b.emitBytes({0x83, 0xF8, 0x01});  // cmp eax, 1 -> CF=1
        b.emitBytes({0x0F, 0x92, 0xC3});  // setb bl
        b.emitBytes({0x0F, 0x93, 0xC1});  // setae cl
        b.emitBytes({0x0F, 0xB6, 0xDB});  // movzx ebx, bl -> 1
        b.emitBytes({0x0F, 0xB6, 0xC9});  // movzx ecx, cl -> 0
        b.emit8(0xBA); b.emit32(5U);
        b.emit8(0xBE); b.emit32(10U);
        b.emitBytes({0x83, 0xFA, 0x0A});  // cmp edx, 10 -> CF=1
        b.emitBytes({0x0F, 0x42, 0xCA});  // cmovb ecx, edx -> 5
        b.emitBytes({0x0F, 0x47, 0xCE});  // cmova ecx, esi -> not taken
        b.emitBytes({0x89, 0x1D}); b.emit32(0x2500U);
        b.emitBytes({0x89, 0x0D}); b.emit32(0x2504U);
        // BSF/BSR on 0x00F000F0 -> 4 and 23
        b.emit8(0xB8); b.emit32(0x00F000F0U);
        b.emitBytes({0x0F, 0xBC, 0xC8});  // bsf ecx, eax
        b.emitBytes({0x0F, 0xBD, 0xD0});  // bsr edx, eax
        b.emitBytes({0x89, 0x0D}); b.emit32(0x2508U);
        b.emitBytes({0x89, 0x15}); b.emit32(0x250CU);
        // BT group on eax=0 with bit 3
        b.emitBytes({0x31, 0xC0});
        b.emit8(0xB9); b.emit32(3U);
        b.emitBytes({0x0F, 0xAB, 0xC8});  // bts eax, ecx -> 8, CF=0
        b.emitBytes({0x0F, 0x92, 0xC3});  // setc bl
        b.emitBytes({0x0F, 0xB6, 0xDB});
        b.emitBytes({0x89, 0x05}); b.emit32(0x2510U);
        b.emitBytes({0x89, 0x1D}); b.emit32(0x2514U);
        b.emitBytes({0x0F, 0xBA, 0xE0, 0x03});  // bt eax, 3 -> CF=1
        b.emitBytes({0x0F, 0x92, 0xC3});
        b.emitBytes({0x0F, 0xB6, 0xDB});
        b.emitBytes({0x89, 0x1D}); b.emit32(0x2518U);
        b.emitBytes({0x0F, 0xB3, 0xC8});  // btr eax, ecx -> 0
        b.emitBytes({0x0F, 0xBB, 0xC8});  // btc eax, ecx -> 8
        b.emitBytes({0x89, 0x05}); b.emit32(0x251CU);
        // BSF zero source sets ZF and leaves the destination unchanged
        b.emitBytes({0x31, 0xC0});
        b.emit8(0xB9); b.emit32(0x1234U);
        b.emitBytes({0x0F, 0xBC, 0xC8});  // bsf ecx, eax
        b.emitBytes({0x89, 0x0D}); b.emit32(0x2520U);
        b.emitBytes({0x0F, 0x94, 0xC3});  // setz bl
        b.emitBytes({0x0F, 0xB6, 0xDB});
        b.emitBytes({0x89, 0x1D}); b.emit32(0x2524U);
        // Memory BT: bit index 33 -> dword [0x2604], bit 1
        b.emit8(0xB9); b.emit32(33U);
        b.emitBytes({0x0F, 0xAB, 0x0D}); b.emit32(0x2600U);  // bts dword [0x2600], ecx
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(guestRead32(memory, 0x2500U) == 1U);
        CHECK(guestRead32(memory, 0x2504U) == 5U);
        CHECK(guestRead32(memory, 0x2508U) == 4U);
        CHECK(guestRead32(memory, 0x250CU) == 23U);
        CHECK(guestRead32(memory, 0x2510U) == 8U);
        CHECK(guestRead32(memory, 0x2514U) == 0U);
        CHECK(guestRead32(memory, 0x2518U) == 1U);
        CHECK(guestRead32(memory, 0x251CU) == 8U);
        CHECK(guestRead32(memory, 0x2520U) == 0x1234U);
        CHECK(guestRead32(memory, 0x2524U) == 1U);
        CHECK(guestRead32(memory, 0x2600U) == 0U);
        CHECK(guestRead32(memory, 0x2604U) == 2U);
    }
    // SHLD/SHRD, LOOP/LOOPE/JECXZ, XCHG (reg and memory) and LEA scale combos.
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        CHECK(putGuest32(memory, 0x2600U, 0xAABBCCDDU));
        CodeBuilder b;
        b.emit8(0xB8); b.emit32(0x12345678U);
        b.emit8(0xB9); b.emit32(0x9ABCDEF7U);
        b.emitBytes({0x0F, 0xA4, 0xC8, 0x04});  // shld eax, ecx, 4
        b.emitBytes({0x0F, 0x92, 0xC3});        // setc bl
        b.emitBytes({0x0F, 0xB6, 0xDB});
        b.emitBytes({0x89, 0x05}); b.emit32(0x2500U);
        b.emitBytes({0x89, 0x1D}); b.emit32(0x2504U);
        b.emit8(0xBA); b.emit32(0x9ABCDEF7U);
        b.emit8(0xB9); b.emit32(4U);
        b.emitBytes({0x0F, 0xAD, 0xD0});  // shrd eax, edx, cl
        b.emitBytes({0x0F, 0x92, 0xC3});  // setc bl
        b.emitBytes({0x0F, 0xB6, 0xDB});
        b.emitBytes({0x89, 0x05}); b.emit32(0x2508U);
        b.emitBytes({0x89, 0x1D}); b.emit32(0x250CU);
        // LOOP -> eax=5, ecx=0
        b.emitBytes({0x31, 0xC0});
        b.emit8(0xB9); b.emit32(5U);
        const std::size_t loopStart = b.pos();
        b.emit8(0x40);  // inc eax
        b.emit8(0xE2);
        const std::size_t loopRel = b.pos();
        b.emit8(0);
        b.patch8(loopRel, static_cast<std::int8_t>(static_cast<std::ptrdiff_t>(loopStart) -
                                                  static_cast<std::ptrdiff_t>(loopRel + 1)));
        b.emitBytes({0x89, 0x05}); b.emit32(0x2510U);
        // LOOPE: eax=1 then cmp 1,2 clears ZF and exits with ecx=2
        b.emitBytes({0x31, 0xC0});
        b.emit8(0xB9); b.emit32(3U);
        const std::size_t loopeStart = b.pos();
        b.emit8(0x40);  // inc eax
        b.emitBytes({0x83, 0xF8, 0x02});  // cmp eax, 2
        b.emit8(0xE1);
        const std::size_t loopeRel = b.pos();
        b.emit8(0);
        b.patch8(loopeRel, static_cast<std::int8_t>(static_cast<std::ptrdiff_t>(loopeStart) -
                                                   static_cast<std::ptrdiff_t>(loopeRel + 1)));
        b.emitBytes({0x89, 0x05}); b.emit32(0x2514U);
        b.emitBytes({0x89, 0x0D}); b.emit32(0x2518U);
        // JECXZ taken when ecx == 0
        b.emitBytes({0x31, 0xC9});
        b.emit8(0xE3);
        const std::size_t jecxzRel = b.pos();
        b.emit8(0);
        b.emit8(0xBB); b.emit32(0x0BADU);  // skipped
        b.patch8(jecxzRel, 5);
        b.emit8(0xBB); b.emit32(0x600DU);
        b.emitBytes({0x89, 0x1D}); b.emit32(0x251CU);
        // XCHG eax, ebx (0x93) and XCHG [mem], eax (0x87 /r)
        b.emit8(0xB8); b.emit32(0x11111111U);
        b.emit8(0xBB); b.emit32(0x22222222U);
        b.emit8(0x93);
        b.emitBytes({0x89, 0x05}); b.emit32(0x2520U);
        b.emitBytes({0x89, 0x1D}); b.emit32(0x2524U);
        b.emit8(0xB8); b.emit32(0x12345678U);
        b.emitBytes({0x87, 0x05}); b.emit32(0x2600U);
        b.emitBytes({0x89, 0x05}); b.emit32(0x2528U);
        b.emitBytes({0x8B, 0x0D}); b.emit32(0x2600U);
        b.emitBytes({0x89, 0x0D}); b.emit32(0x252CU);
        // LEA scale 1/2/4/8 with disp8/disp32
        b.emit8(0xBB); b.emit32(0x1000U);
        b.emit8(0xB9); b.emit32(3U);
        b.emit8(0xBA); b.emit32(0x20U);
        b.emitBytes({0x8D, 0x44, 0x8B, 0x10});         // lea eax, [ebx+ecx*4+0x10]
        b.emitBytes({0x89, 0x05}); b.emit32(0x2530U);
        b.emitBytes({0x8D, 0x74, 0xCB, 0xFC});         // lea esi, [ebx+ecx*8-4]
        b.emitBytes({0x89, 0x35}); b.emit32(0x2534U);
        b.emitBytes({0x8D, 0xBC, 0x92}); b.emit32(0x100U);  // lea edi, [edx+edx*4+0x100]
        b.emitBytes({0x89, 0x3D}); b.emit32(0x2538U);
        b.emitBytes({0x8D, 0x14, 0x1B});               // lea edx, [ebx+ebx*1]
        b.emitBytes({0x89, 0x15}); b.emit32(0x253CU);
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(guestRead32(memory, 0x2500U) == 0x23456789U);
        CHECK(guestRead32(memory, 0x2504U) == 1U);
        CHECK(guestRead32(memory, 0x2508U) == 0x72345678U);
        CHECK(guestRead32(memory, 0x250CU) == 1U);
        CHECK(guestRead32(memory, 0x2510U) == 5U);
        CHECK(guestRead32(memory, 0x2514U) == 1U);
        CHECK(guestRead32(memory, 0x2518U) == 2U);
        CHECK(guestRead32(memory, 0x251CU) == 0x600DU);
        CHECK(guestRead32(memory, 0x2520U) == 0x22222222U);
        CHECK(guestRead32(memory, 0x2524U) == 0x11111111U);
        CHECK(guestRead32(memory, 0x2528U) == 0xAABBCCDDU);
        CHECK(guestRead32(memory, 0x252CU) == 0x12345678U);
        CHECK(guestRead32(memory, 0x2530U) == 0x101CU);
        CHECK(guestRead32(memory, 0x2534U) == 0x1014U);
        CHECK(guestRead32(memory, 0x2538U) == 0x1A0U);
        CHECK(guestRead32(memory, 0x253CU) == 0x2000U);
    }
}

void testPhase11X87() {
    GuestMemory memory;
    CpuState state = makeDirectState();
    auto putF32 = [&memory](std::uint32_t address, float value) {
        return putGuest32(memory, address, std::bit_cast<std::uint32_t>(value));
    };
    auto putF64 = [&memory](std::uint32_t address, double value) {
        const std::uint64_t bits = std::bit_cast<std::uint64_t>(value);
        return putGuest32(memory, address, static_cast<std::uint32_t>(bits)) &&
               putGuest32(memory, address + 4U, static_cast<std::uint32_t>(bits >> 32));
    };
    CHECK(putF32(0x3000U, 2.0F));
    CHECK(putF32(0x3004U, 3.0F));
    CHECK(putF32(0x3008U, 1.5F));
    CHECK(putF32(0x300CU, 2.0F));
    CHECK(putF32(0x3010U, 3.5F));
    CHECK(putGuest32(memory, 0x3014U, 0xFFFFFFF9U));  // -7
    CHECK(putF32(0x3018U, 2.5F));
    CHECK(putF32(0x301CU, 3.5F));
    CHECK(putF64(0x3020U, 0.5));
    CHECK(putF64(0x3028U, 0.25));
    CHECK(putF32(0x3030U, 1.0F));
    CHECK(putF32(0x3038U, 2.0F));
    CHECK(putF32(0x3040U, std::numeric_limits<float>::quiet_NaN()));
    {
        const std::array<std::byte, 2> cwDown{std::byte{0x7F}, std::byte{0x07}};  // 0x077F: round down
        CHECK(memory.write(0x3142U, std::span<const std::byte>(cwDown.data(), cwDown.size())));
    }

    CodeBuilder b;
    b.emitBytes({0xDB, 0xE3});  // fninit
    // (((2.0 + 3.0) - 1.5) * 2.0) / 3.5 = 2.0
    b.emitBytes({0xD9, 0x05}); b.emit32(0x3000U);  // fld m32 2.0
    b.emitBytes({0xD8, 0x05}); b.emit32(0x3004U);  // fadd 3.0
    b.emitBytes({0xD8, 0x25}); b.emit32(0x3008U);  // fsub 1.5
    b.emitBytes({0xD8, 0x0D}); b.emit32(0x300CU);  // fmul 2.0
    b.emitBytes({0xD8, 0x35}); b.emit32(0x3010U);  // fdiv 3.5
    b.emitBytes({0xD9, 0x1D}); b.emit32(0x3100U);  // fstp m32 -> 2.0f
    b.emitBytes({0xD9, 0x05}); b.emit32(0x3100U);  // fld m32 2.0
    b.emitBytes({0xD8, 0x05}); b.emit32(0x3100U);  // fadd 2.0 -> 4.0
    b.emitBytes({0xD9, 0x1D}); b.emit32(0x3104U);  // fstp m32 -> 4.0f
    b.emitBytes({0xD9, 0xE8});                     // fld1
    b.emitBytes({0xD9, 0xEE});                     // fldz
    b.emitBytes({0xDE, 0xC1});                     // faddp st(1), st(0) -> 1.0
    b.emitBytes({0xD9, 0x1D}); b.emit32(0x3108U);  // fstp m32 -> 1.0f
    b.emitBytes({0xDB, 0x05}); b.emit32(0x3014U);  // fild m32 -7
    b.emitBytes({0xDB, 0x1D}); b.emit32(0x310CU);  // fistp m32 -> -7
    b.emitBytes({0xD9, 0x05}); b.emit32(0x3018U);  // fld 2.5
    b.emitBytes({0xDB, 0x1D}); b.emit32(0x3110U);  // fistp (nearest even) -> 2
    b.emitBytes({0xD9, 0x05}); b.emit32(0x301CU);  // fld 3.5
    b.emitBytes({0xDB, 0x1D}); b.emit32(0x3114U);  // fistp (nearest even) -> 4
    b.emitBytes({0xDD, 0x05}); b.emit32(0x3020U);  // fld m64 0.5
    b.emitBytes({0xDC, 0x05}); b.emit32(0x3028U);  // fadd m64 0.25 -> 0.75
    b.emitBytes({0xDD, 0x1D}); b.emit32(0x3118U);  // fstp m64 -> 0.75
    // FNSTCW / FLDCW round control word, then round-down mode (0x077F).
    b.emitBytes({0xD9, 0x3D}); b.emit32(0x3140U);  // fnstcw [0x3140]
    b.emitBytes({0xD9, 0x2D}); b.emit32(0x3142U);  // fldcw [0x3142] = 0x077F
    b.emitBytes({0xD9, 0x05}); b.emit32(0x301CU);  // fld 3.5
    b.emitBytes({0xDB, 0x1D}); b.emit32(0x3144U);  // fistp -> 3 (round down)
    // FCOM 1.0 vs 2.0 -> less (C0=0x0100)
    b.emitBytes({0xD9, 0x05}); b.emit32(0x3030U);
    b.emitBytes({0xD8, 0x15}); b.emit32(0x3038U);  // fcom m32 2.0
    b.emitBytes({0xDF, 0xE0});                     // fstsw ax
    b.emitBytes({0x25, 0x00, 0x45, 0x00, 0x00});   // and eax, 0x4500 (C3|C2|C0)
    b.emitBytes({0x89, 0x05}); b.emit32(0x3120U);
    // Register FCOM ST(1): 2.0 vs 2.0 -> equal (C3=0x4000)
    b.emitBytes({0xD9, 0x05}); b.emit32(0x3038U);
    b.emitBytes({0xD9, 0x05}); b.emit32(0x3038U);
    b.emitBytes({0xD8, 0xD1});                     // fcom st(1)
    b.emitBytes({0xDF, 0xE0});
    b.emitBytes({0x25, 0x00, 0x45, 0x00, 0x00});
    b.emitBytes({0x89, 0x05}); b.emit32(0x3124U);
    b.emitBytes({0xD8, 0xD9});                     // fcomp st(1)
    b.emitBytes({0xDF, 0xE0});
    b.emitBytes({0x25, 0x00, 0x45, 0x00, 0x00});
    b.emitBytes({0x89, 0x05}); b.emit32(0x3128U);
    b.emitBytes({0xDD, 0xD8});                     // fstp st(0) clean up leftover
    // NaN unordered compare -> C3|C2|C0 = 0x4700
    b.emitBytes({0xD9, 0x05}); b.emit32(0x3040U);
    b.emitBytes({0xD9, 0x05}); b.emit32(0x3030U);
    b.emitBytes({0xD8, 0xD1});                     // fcom st(1)
    b.emitBytes({0xDF, 0xE0});
    b.emitBytes({0x25, 0x00, 0x45, 0x00, 0x00});
    b.emitBytes({0x89, 0x05}); b.emit32(0x312CU);
    b.emitBytes({0xDD, 0xD8});
    b.emitBytes({0xDD, 0xD8});
    // FNINIT again -> status word 0 (empty top=0)
    b.emitBytes({0xDB, 0xE3});
    b.emitBytes({0xDF, 0xE0});
    b.emitBytes({0x89, 0x05}); b.emit32(0x3130U);
    b.emit8(0xF4);
    CHECK(loadDirectCode(memory, b.bytes));
    std::string error;
    CHECK(runDirect(memory, state, error));
    CHECK(error.empty());
    CHECK(guestRead32(memory, 0x3100U) == 0x40000000U);
    CHECK(guestRead32(memory, 0x3104U) == 0x40800000U);
    CHECK(guestRead32(memory, 0x3108U) == 0x3F800000U);
    CHECK(guestRead32(memory, 0x310CU) == 0xFFFFFFF9U);
    CHECK(guestRead32(memory, 0x3110U) == 2U);
    CHECK(guestRead32(memory, 0x3114U) == 4U);
    CHECK(guestRead32(memory, 0x3118U) == 0U);
    CHECK(guestRead32(memory, 0x311CU) == 0x3FE80000U);  // 0.75 double high
    CHECK(guestRead16(memory, 0x3140U) == 0x037FU);
    CHECK(guestRead32(memory, 0x3144U) == 3U);
    CHECK(guestRead32(memory, 0x3120U) == 0x0100U);
    CHECK(guestRead32(memory, 0x3124U) == 0x4000U);
    CHECK(guestRead32(memory, 0x3128U) == 0x4000U);
    CHECK(guestRead32(memory, 0x312CU) == 0x4500U);
    CHECK(guestRead32(memory, 0x3130U) == 0U);
    CHECK(state.x87.controlWord == 0x037FU);
    CHECK(state.x87.top == 0U);
    CHECK(state.x87.tagWord == 0xFFFFU);

    // x87 stack overflow fails safely (9th FLD1 on a full stack).
    {
        GuestMemory overflowMemory;
        CpuState overflowState = makeDirectState();
        CodeBuilder c;
        for (int i = 0; i < 9; ++i) {
            c.emitBytes({0xD9, 0xE8});  // fld1
        }
        c.emit8(0xF4);
        CHECK(loadDirectCode(overflowMemory, c.bytes));
        std::string overflowError;
        CHECK(!runDirect(overflowMemory, overflowState, overflowError));
        CHECK(overflowError.find("x87 stack overflow") != std::string::npos);
    }
    // x87 stack underflow fails safely (FSTP on an empty stack).
    {
        GuestMemory underflowMemory;
        CpuState underflowState = makeDirectState();
        CodeBuilder c;
        c.emitBytes({0xDB, 0xE3});                    // fninit
        c.emitBytes({0xD9, 0x1D}); c.emit32(0x3100U);  // fstp m32 (empty)
        c.emit8(0xF4);
        CHECK(loadDirectCode(underflowMemory, c.bytes));
        std::string underflowError;
        CHECK(!runDirect(underflowMemory, underflowState, underflowError));
        CHECK(underflowError.find("x87 stack underflow") != std::string::npos);
    }
    // Unsupported x87 opcode (0xDA) reports UnimplementedOpcode.
    {
        GuestMemory daMemory;
        CpuState daState = makeDirectState();
        CodeBuilder c;
        c.emitBytes({0xDA, 0xC0});
        c.emit8(0xF4);
        CHECK(loadDirectCode(daMemory, c.bytes));
        std::string daError;
        CHECK(!runDirect(daMemory, daState, daError));
        CHECK(daError.find("0xDA") != std::string::npos);
    }
}

void testPhase11KernelOrdinals() {
    GuestMemory memory;
    CpuState cpu;
    KernelHle hle(memory, cpu, 0x20000U, kTrampolineBase, 256);
    constexpr std::uint32_t kFrameBase = 0x03FFFF00U;
    auto setArgs = [&cpu, &memory](std::initializer_list<std::uint32_t> args) {
        cpu.esp = kFrameBase;
        putGuest32(memory, cpu.esp, 0x00001000U);  // return address
        std::size_t index = 0;
        for (std::uint32_t value : args) {
            putGuest32(memory, cpu.esp + 4U + static_cast<std::uint32_t>(index) * 4U, value);
            ++index;
        }
    };
    auto putU16 = [&memory](std::uint32_t address, std::uint16_t value) {
        std::array<std::byte, 2> bytes{static_cast<std::byte>(value & 0xFFU),
                                       static_cast<std::byte>((value >> 8) & 0xFFU)};
        return memory.write(address, std::span<const std::byte>(bytes.data(), bytes.size()));
    };
    auto putText = [&memory](std::uint32_t address, const std::string& text, bool nul) {
        std::vector<std::byte> bytes = bytesOfString(text);
        if (nul) {
            bytes.push_back(std::byte{0});
        }
        return memory.write(address, std::span<const std::byte>(bytes.data(), bytes.size()));
    };
    auto putAnsiString = [&memory, &putU16](std::uint32_t address, std::uint32_t buffer,
                                             std::uint16_t length, std::uint16_t maximum) {
        return putU16(address, length) && putU16(address + 2U, maximum) &&
               putGuest32(memory, address + 4U, buffer);
    };

    // All new ordinals report as implemented (including the data export 322).
    for (std::uint32_t ordinal :
         {kOrdinalKeGetCurrentIrql, kOrdinalKeQueryInterruptTime, kOrdinalKeStallExecutionProcessor,
          kOrdinalKfRaiseIrql, kOrdinalKfLowerIrql, kOrdinalMmGetPhysicalAddress,
          kOrdinalMmIsAddressValid, kOrdinalMmQueryAllocationSize, kOrdinalNtQueryVirtualMemory,
          kOrdinalRtlCompareMemory, kOrdinalRtlEqualString, kOrdinalRtlInitUnicodeString,
          kOrdinalRtlUnicodeStringToAnsiString, kOrdinalXboxHardwareInfo}) {
        CHECK(KernelHle::isImplementedOrdinal(ordinal));
    }

    // KeGetCurrentIrql / KfRaiseIrql / KfLowerIrql (fastcall: ECX argument, no stack pop).
    setArgs({});
    auto result = hle.dispatch(kOrdinalKeGetCurrentIrql);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    CHECK(cpu.esp == kFrameBase + 4U);
    setArgs({});
    cpu.ecx = 2U;
    result = hle.dispatch(kOrdinalKfRaiseIrql);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    CHECK(cpu.esp == kFrameBase + 4U);  // fastcall pops only the return address
    setArgs({});
    result = hle.dispatch(kOrdinalKeGetCurrentIrql);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 2U);
    const KernelHle::HeapState raised = hle.saveHeapState();
    CHECK(raised.currentIrql == 2U);
    setArgs({});
    cpu.ecx = 0xFFU;  // clamped to 31
    result = hle.dispatch(kOrdinalKfRaiseIrql);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 2U);
    CHECK(hle.saveHeapState().currentIrql == 31U);
    setArgs({});
    cpu.ecx = 0U;
    result = hle.dispatch(kOrdinalKfLowerIrql);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.esp == kFrameBase + 4U);
    setArgs({});
    result = hle.dispatch(kOrdinalKeGetCurrentIrql);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    // Restoring the saved heap state brings the IRQL back to 2.
    {
        GuestMemory otherMemory;
        CpuState otherCpu;
        KernelHle other(otherMemory, otherCpu, 0x20000U, kTrampolineBase, 64);
        CHECK(other.restoreHeapState(raised));
        otherCpu.esp = kFrameBase;
        putGuest32(otherMemory, kFrameBase, 0x1000U);
        const KernelHle::DispatchResult irqlResult = other.dispatch(kOrdinalKeGetCurrentIrql);
        CHECK(irqlResult.exit == ExitReason::None);
        CHECK(otherCpu.eax == 2U);
    }

    // Memory helpers: MmAllocateContiguousMemory, MmGetPhysicalAddress,
    // MmQueryAllocationSize, MmIsAddressValid.
    setArgs({256U});
    result = hle.dispatch(kOrdinalMmAllocateContiguousMemory);
    CHECK(result.exit == ExitReason::None);
    const std::uint32_t heap = cpu.eax;
    CHECK(heap >= 0x20000U);
    setArgs({0x80012340U});
    result = hle.dispatch(kOrdinalMmGetPhysicalAddress);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0x00012340U);
    setArgs({heap});
    result = hle.dispatch(kOrdinalMmGetPhysicalAddress);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == heap);
    setArgs({heap + 16U});
    result = hle.dispatch(kOrdinalMmQueryAllocationSize);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 256U);
    setArgs({0x12345678U});
    result = hle.dispatch(kOrdinalMmQueryAllocationSize);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    setArgs({heap});
    result = hle.dispatch(kOrdinalMmIsAddressValid);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 1U);
    setArgs({0x80020000U});
    result = hle.dispatch(kOrdinalMmIsAddressValid);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 1U);
    setArgs({0xFFFFFFF0U});
    result = hle.dispatch(kOrdinalMmIsAddressValid);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);

    // NtQueryVirtualMemory: MEMORY_BASIC_INFORMATION (7 DWORDs) for the allocation.
    setArgs({heap, 0x3800U});
    result = hle.dispatch(kOrdinalNtQueryVirtualMemory);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    CHECK(cpu.esp == kFrameBase + 12U);
    CHECK(guestRead32(memory, 0x3800U) == (heap & ~0xFFFU));
    CHECK(guestRead32(memory, 0x3804U) == heap);
    CHECK(guestRead32(memory, 0x3808U) == 0x04U);
    CHECK(guestRead32(memory, 0x380CU) == 256U);
    CHECK(guestRead32(memory, 0x3810U) == 0x1000U);
    CHECK(guestRead32(memory, 0x3814U) == 0x04U);
    CHECK(guestRead32(memory, 0x3818U) == 0x20000U);
    setArgs({0xFFFFFF00U, 0x3800U});
    result = hle.dispatch(kOrdinalNtQueryVirtualMemory);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0xC000000DU);  // STATUS_INVALID_PARAMETER

    // KeQueryInterruptTime (64-bit EDX:EAX) / KeStallExecutionProcessor.
    setArgs({});
    result = hle.dispatch(kOrdinalKeQueryInterruptTime);
    CHECK(result.exit == ExitReason::None);
    const std::uint64_t interrupt1 =
        static_cast<std::uint64_t>(cpu.eax) | (static_cast<std::uint64_t>(cpu.edx) << 32);
    CHECK(interrupt1 > 0U);
    CHECK(cpu.esp == kFrameBase + 4U);
    setArgs({1000U});
    result = hle.dispatch(kOrdinalKeStallExecutionProcessor);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.esp == kFrameBase + 8U);
    setArgs({});
    result = hle.dispatch(kOrdinalKeQueryInterruptTime);
    CHECK(result.exit == ExitReason::None);
    const std::uint64_t interrupt2 =
        static_cast<std::uint64_t>(cpu.eax) | (static_cast<std::uint64_t>(cpu.edx) << 32);
    CHECK(interrupt2 >= interrupt1 + 10000ULL);

    // RtlCompareMemory: leading equal bytes count + out-of-bounds fault.
    CHECK(putText(0x3000U, "ABCDEF", true));
    CHECK(putText(0x3100U, "ABCXEF", true));
    setArgs({0x3000U, 0x3100U, 6U});
    result = hle.dispatch(kOrdinalRtlCompareMemory);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 3U);
    setArgs({0x3000U, 0x3100U, 0U});
    result = hle.dispatch(kOrdinalRtlCompareMemory);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    setArgs({0x03FFFFF0U, 0x3100U, 0x100U});
    result = hle.dispatch(kOrdinalRtlCompareMemory);
    CHECK(result.exit == ExitReason::MemoryFault);

    // RtlEqualString: case-sensitive vs case-insensitive and length mismatch.
    CHECK(putText(0x3200U, "Test", true));
    CHECK(putText(0x3210U, "test", true));
    CHECK(putText(0x3220U, "Tes", true));
    CHECK(putAnsiString(0x3400U, 0x3200U, 4U, 5U));
    CHECK(putAnsiString(0x3410U, 0x3210U, 4U, 5U));
    CHECK(putAnsiString(0x3420U, 0x3220U, 3U, 4U));
    setArgs({0x3400U, 0x3410U, 0U});
    result = hle.dispatch(kOrdinalRtlEqualString);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    setArgs({0x3400U, 0x3410U, 1U});
    result = hle.dispatch(kOrdinalRtlEqualString);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 1U);
    setArgs({0x3400U, 0x3420U, 1U});
    result = hle.dispatch(kOrdinalRtlEqualString);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    CHECK(cpu.esp == kFrameBase + 16U);

    // RtlInitUnicodeString: UTF-16 "Hi" -> length 4, max 6, buffer kept.
    CHECK(putText(0x3300U, "Hi", false));
    CHECK(putU16(0x3300U, 'H'));
    CHECK(putU16(0x3302U, 'i'));
    CHECK(putU16(0x3304U, 0U));
    setArgs({0x3500U, 0x3300U});
    result = hle.dispatch(kOrdinalRtlInitUnicodeString);
    CHECK(result.exit == ExitReason::None);
    CHECK(guestRead16(memory, 0x3500U) == 4U);
    CHECK(guestRead16(memory, 0x3502U) == 6U);
    CHECK(guestRead32(memory, 0x3504U) == 0x3300U);
    CHECK(cpu.esp == kFrameBase + 12U);
    setArgs({0x3510U, 0U});
    result = hle.dispatch(kOrdinalRtlInitUnicodeString);
    CHECK(result.exit == ExitReason::None);
    CHECK(guestRead16(memory, 0x3510U) == 0U);
    CHECK(guestRead16(memory, 0x3512U) == 0U);
    CHECK(guestRead32(memory, 0x3514U) == 0U);

    // RtlUnicodeStringToAnsiString: allocate and caller-buffer paths.
    // UTF-16 "Hello" at 0x3600, descriptor at 0x3520.
    CHECK(putU16(0x3600U, 'H'));
    CHECK(putU16(0x3602U, 'e'));
    CHECK(putU16(0x3604U, 'l'));
    CHECK(putU16(0x3606U, 'l'));
    CHECK(putU16(0x3608U, 'o'));
    CHECK(putU16(0x360AU, 0U));
    CHECK(putAnsiString(0x3520U, 0x3600U, 10U, 12U));
    const std::size_t allocsBefore = hle.activeAllocations();
    setArgs({0x3530U, 0x3520U, 1U});
    result = hle.dispatch(kOrdinalRtlUnicodeStringToAnsiString);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    CHECK(hle.activeAllocations() == allocsBefore + 1U);
    CHECK(guestRead16(memory, 0x3530U) == 5U);
    CHECK(guestRead16(memory, 0x3532U) == 6U);
    const std::uint32_t ansiBuffer = guestRead32(memory, 0x3534U);
    CHECK(ansiBuffer >= 0x20000U);
    CHECK(guestReadString(memory, ansiBuffer, 5) == "Hello");
    CHECK(guestRead8(memory, ansiBuffer + 5U) == 0U);
    // Caller-buffer path: buffer at 0x3700 with capacity 8, length 5+1 fits.
    CHECK(putAnsiString(0x3540U, 0x3700U, 0U, 8U));
    setArgs({0x3540U, 0x3520U, 0U});
    result = hle.dispatch(kOrdinalRtlUnicodeStringToAnsiString);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    CHECK(guestRead16(memory, 0x3540U) == 5U);
    CHECK(guestRead32(memory, 0x3544U) == 0x3700U);
    CHECK(guestReadString(memory, 0x3700U, 5) == "Hello");
    // Too-small caller buffer -> STATUS_BUFFER_TOO_SMALL (0xC0000023).
    CHECK(putAnsiString(0x3550U, 0x3710U, 0U, 3U));
    setArgs({0x3550U, 0x3520U, 0U});
    result = hle.dispatch(kOrdinalRtlUnicodeStringToAnsiString);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0xC0000023U);

    // XboxHardwareInfo (ordinal 322) is a DATA export: the loader patches its
    // thunk slot to a readable guest RAM struct, not to a trampoline.
    {
        XbeOptions options;
        options.titleId = 0x43525444U;
        const std::vector<std::byte> xbe =
            buildRunnableXbe({std::byte{0xF4}}, {322U, 49U}, {}, options);
        const MemoryReader reader(spanOf(xbe));
        GuestMemory loadedMemory;
        LoadedImage image;
        std::string error;
        CHECK(loadXbeImage(reader, "crt-data.xbe", loadedMemory, image, error));
        CHECK(error.empty());
        CHECK(image.kernelImports.size() == 2U);
        CHECK(image.kernelImports[0].ordinal == 322U);
        const std::uint32_t dataAddress = kernelDataAddress(322U);
        CHECK(dataAddress >= kKernelDataBase);
        CHECK(dataAddress < kStackBottom);
        CHECK(image.kernelImports[0].trampolineAddress == dataAddress);
        CHECK(guestRead32(loadedMemory, image.kernelImports[0].thunkAddress) == dataAddress);
        CHECK(guestRead32(loadedMemory, dataAddress) == 0U);  // Flags: retail
        CHECK(guestRead8(loadedMemory, dataAddress + 4U) == 0xA1U);  // GpuRevision
        CHECK(guestRead8(loadedMemory, dataAddress + 5U) == 0xB1U);  // McpRevision
        CHECK(guestRead8(loadedMemory, dataAddress + 6U) == 0U);
        CHECK(guestRead8(loadedMemory, dataAddress + 7U) == 0U);
        CHECK(image.kernelImports[1].trampolineAddress == kernelTrampolineAddress(49U));
        CHECK(isKernelDataExport(322U));
        CHECK(!isKernelDataExport(49U));
    }
}

std::vector<std::byte> loadCrtDemoFixture() {
#ifdef CAIRN_TEST_FIXTURE_DIR
    const std::filesystem::path fixtureDir = CAIRN_TEST_FIXTURE_DIR;
#else
    const std::filesystem::path fixtureDir = std::filesystem::path(__FILE__).parent_path() / "fixtures";
#endif
    const std::filesystem::path path = fixtureDir / "CAIRNX-CRT-Demo.xbe";
    std::ifstream input(path, std::ios::binary);
    std::vector<std::byte> bytes;
    if (!input) {
        return bytes;
    }
    input.seekg(0, std::ios::end);
    const std::streamoff size = input.tellg();
    if (size <= 0 || size > 1024 * 1024) {
        return bytes;
    }
    input.seekg(0, std::ios::beg);
    bytes.resize(static_cast<std::size_t>(size));
    input.read(reinterpret_cast<char*>(bytes.data()), size);
    if (!input) {
        bytes.clear();
    }
    return bytes;
}

void testPhase11CrtDemo() {
    const std::vector<std::byte> xbe = loadCrtDemoFixture();
    CHECK(xbe.size() == 16384U);
    if (xbe.empty()) {
        return;
    }
    const GuestSnapshot on = runGuestSnapshot(xbe, true, "CAIRNX-CRT-Demo.xbe");
    const GuestSnapshot off = runGuestSnapshot(xbe, false, "CAIRNX-CRT-Demo.xbe");
    checkSnapshotEquivalence(on, off, "CRT-Demo");
    CHECK(on.halted);
    CHECK(on.exitReason == "halted");
    CHECK(on.steps > 250U && on.steps < 600U);
    CHECK(on.kernelCalls >= 21U);
    CHECK(on.perf.cacheHits > 0U);
    CHECK(on.perf.cachedBlocks > 0U);
    CHECK(off.perf.cacheHits == 0U);
    CHECK(off.perf.cacheMisses > 0U);
    CHECK(off.perf.cacheMisses <= off.steps);
    const std::string expected =
        "CRT demo: phys=0x00020000 alloc=256 valid=1/0 irql=0/1/0 cmp=16 eq=1/0 "
        "hw=A1 dot=0x41280000 fcom=0000/0100 fpu=3F800000 qh=3FC00000 dotint=10 "
        "intout=6 intt=10000/30000 mbi=256 chk=0x188802F8";
    CHECK(snapshotLogContains(on, expected));
    CHECK(snapshotLogContains(on, "HalReturnToFirmware(routine=0)"));
    CHECK(snapshotLogContains(on, "KfRaiseIrql(1) -> 0"));
    CHECK(snapshotLogContains(on, "RtlUnicodeStringToAnsiString -> \"cairn\" (allocated)"));

    // CRNS v2 save state: x87 FPU state and HLE IRQL round-trip exactly.
    const MemoryReader reader(spanOf(xbe));
    RuntimeSession session;
    CHECK(session.start(reader, "CAIRNX-CRT-Demo.xbe"));
    int guard = 0;
    while (session.step(100) && guard < 1000) {
        ++guard;
    }
    CHECK(session.result().halted);
    CHECK(session.cpu().x87.top == 0U);
    CHECK(session.cpu().x87.controlWord == 0x037FU);
    CHECK(session.cpu().x87.statusWord == 0x0100U);  // last FCOMP: less (C0)
    // The register file still holds the x87 dot product 10.5 (dotOut).
    bool foundDouble = false;
    for (double value : session.cpu().x87.regs) {
        if (value == 10.5) {
            foundDouble = true;
        }
    }
    CHECK(foundDouble);
    const X87State savedX87 = session.cpu().x87;
    std::vector<std::uint8_t> stateBytes;
    std::string stateError;
    CHECK(saveState(session, stateBytes, &stateError));
    CHECK(stateError.empty());
    session.cpu().x87.top = 5U;
    session.cpu().x87.controlWord = 0x0000U;
    session.cpu().x87.statusWord = 0x1234U;
    for (double& value : session.cpu().x87.regs) {
        value = 42.0;
    }
    CHECK(loadState(session, stateBytes, &stateError));
    CHECK(stateError.empty());
    CHECK(session.cpu().x87.top == savedX87.top);
    CHECK(session.cpu().x87.controlWord == savedX87.controlWord);
    CHECK(session.cpu().x87.statusWord == savedX87.statusWord);
    CHECK(session.cpu().x87.tagWord == savedX87.tagWord);
    for (int i = 0; i < X87State::kStackSize; ++i) {
        CHECK(session.cpu().x87.regs[i] == savedX87.regs[i]);
    }
}

// --- Phase 12: FS/TEB/TLS, CPUID, RDTSC, SSE and xboxkrnl runtime ordinals ---

void emitMovImm32(CodeBuilder& b, std::uint8_t reg, std::uint32_t value) {
    b.emit8(static_cast<std::uint8_t>(0xB8U + reg));
    b.emit32(value);
}

void emitStoreAbs(CodeBuilder& b, std::uint8_t reg, std::uint32_t address) {
    b.emit8(0x89);
    b.emit8(static_cast<std::uint8_t>((reg << 3) | 0x05U));
    b.emit32(address);
}

void emitLoadAbs(CodeBuilder& b, std::uint8_t reg, std::uint32_t address) {
    b.emit8(0x8B);
    b.emit8(static_cast<std::uint8_t>((reg << 3) | 0x05U));
    b.emit32(address);
}

void testPhase12X86Instructions() {
    // --- 1) FS: TEB/SEH/TLS addressing --------------------------------
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        CHECK(putGuest32(memory, kTebBase + 0x00U, 0x11223344U));
        CHECK(putGuest32(memory, kTebBase + 0x18U, kTebBase));
        CHECK(putGuest32(memory, kTebBase + 0x28U, kTebBase + 0x100U));
        CodeBuilder b;
        b.emitBytes({0x64, 0xA1}); b.emit32(0x00);          // mov eax, fs:[0] (moffs)
        b.emitBytes({0xA3}); b.emit32(0x3000U);             // mov [0x3000], eax (no FS)
        b.emitBytes({0x64, 0x8B, 0x0D}); b.emit32(0x18);    // mov ecx, fs:[0x18]
        b.emitBytes({0x64, 0x8B, 0x15}); b.emit32(0x28);    // mov edx, fs:[0x28]
        b.emitBytes({0xC7, 0x02}); b.emit32(0xCAFEBABEU);   // mov dword [edx], 0xCAFEBABE
        b.emitBytes({0x64, 0x89, 0x0D}); b.emit32(0x80);    // mov fs:[0x80], ecx
        emitMovImm32(b, 1, 0x18U);
        b.emitBytes({0x64, 0x8B, 0x01});                    // mov eax, fs:[ecx]
        emitStoreAbs(b, 0, 0x3004U);
        b.emitBytes({0x64, 0x8D, 0x0D}); b.emit32(0x1234);  // lea ecx, fs:[0x1234]
        emitStoreAbs(b, 1, 0x3008U);
        b.emitBytes({0xC7, 0x05}); b.emit32(0x300CU); b.emit32(0xFFFF0000U);
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(guestRead32(memory, 0x3000U) == 0x11223344U);
        CHECK(guestRead32(memory, 0x3004U) == kTebBase);
        CHECK(guestRead32(memory, 0x3008U) == 0x1234U);       // LEA ignores FS.base
        CHECK(guestRead32(memory, kTebBase + 0x100U) == 0xCAFEBABEU);
        CHECK(guestRead32(memory, kTebBase + 0x80U) == kTebBase);
        CHECK(guestRead32(memory, 0x300CU) == 0xFFFF0000U);
        CHECK(state.fsBase == kTebBase);
    }

    // --- 2) CPUID, RDTSC, SAHF/LAHF, PUSHF/POPF ----------------------
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        CodeBuilder b;
        b.emitBytes({0x31, 0xC0});                          // xor eax, eax
        b.emitBytes({0x0F, 0xA2});                          // cpuid leaf 0
        emitStoreAbs(b, 0, 0x3000U);
        emitStoreAbs(b, 3, 0x3004U);
        emitStoreAbs(b, 1, 0x3008U);
        emitStoreAbs(b, 2, 0x300CU);
        emitMovImm32(b, 0, 1U);
        b.emitBytes({0x0F, 0xA2});                          // cpuid leaf 1
        emitStoreAbs(b, 0, 0x3010U);
        emitStoreAbs(b, 2, 0x3014U);
        emitStoreAbs(b, 1, 0x3018U);
        emitStoreAbs(b, 3, 0x301CU);
        b.emitBytes({0x0F, 0x31});                          // rdtsc #1
        emitStoreAbs(b, 0, 0x3020U);
        emitStoreAbs(b, 2, 0x3024U);
        b.emitBytes({0x0F, 0x31});                          // rdtsc #2
        emitStoreAbs(b, 0, 0x3028U);
        emitStoreAbs(b, 2, 0x302CU);
        emitMovImm32(b, 0, 0x0000D500U);                    // AH = 0xD5
        b.emitBytes({0x9E});                                // sahf
        b.emitBytes({0x9F});                                // lahf
        emitStoreAbs(b, 0, 0x3034U);
        b.emitBytes({0x9C, 0x58});                          // pushfd; pop eax
        emitStoreAbs(b, 0, 0x3030U);
        b.emitBytes({0xF9, 0x9C, 0xF8, 0x9D});              // stc; pushfd; clc; popfd
        b.emitBytes({0x0F, 0x92, 0xC0});                    // setc al
        b.emitBytes({0x0F, 0xB6, 0xC0});                    // movzx eax, al
        emitStoreAbs(b, 0, 0x3038U);
        emitMovImm32(b, 0, 0x80000000U);
        b.emitBytes({0x0F, 0xA2});                          // cpuid extended max leaf
        emitStoreAbs(b, 0, 0x303CU);
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(guestRead32(memory, 0x3000U) == 2U);
        CHECK(guestRead32(memory, 0x3004U) == 0x756E6547U);  // Genu
        CHECK(guestRead32(memory, 0x3008U) == 0x6C65746EU);  // ntel
        CHECK(guestRead32(memory, 0x300CU) == 0x49656E69U);  // ineI
        CHECK(guestRead32(memory, 0x3010U) == 0x00000686U);
        CHECK(guestRead32(memory, 0x3014U) == 0x03008011U);
        CHECK(guestRead32(memory, 0x3018U) == 0U);
        CHECK(guestRead32(memory, 0x301CU) == 0U);
        CHECK(guestRead32(memory, 0x3020U) == 0x10000000U);
        CHECK(guestRead32(memory, 0x3024U) == 0U);
        CHECK(guestRead32(memory, 0x3028U) == 0x10001000U);
        CHECK(guestRead32(memory, 0x302CU) == 0U);
        CHECK(guestRead32(memory, 0x3030U) == 0x000002D7U);  // IF + SAHF bits
        CHECK(guestRead32(memory, 0x3034U) == 0x0000D700U);  // AH = (flags&0xD5)|2
        CHECK(guestRead32(memory, 0x3038U) == 1U);           // POPFD restored CF
        CHECK(guestRead32(memory, 0x303CU) == 0x80000000U);
        CHECK(state.eflags == 0x000002D7U);
        CHECK(state.tsc == 0x10000000ULL + 2ULL * 0x1000ULL);
    }

    // --- 3) PUSHAD/POPAD, ENTER/LEAVE, ROL/ROR/RCL/RCR, segments ------
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        CodeBuilder b;
        emitMovImm32(b, 0, 0x11111111U);
        emitMovImm32(b, 1, 0x33333333U);
        emitMovImm32(b, 2, 0x44444444U);
        emitMovImm32(b, 3, 0x22222222U);
        emitMovImm32(b, 6, 0x55555555U);
        emitMovImm32(b, 7, 0x66666666U);
        emitMovImm32(b, 5, 0x77777777U);
        b.emit8(0x60);                                      // pushad
        b.emitBytes({0x31, 0xC0, 0x31, 0xC9, 0x31, 0xD2, 0x31, 0xDB, 0x31, 0xF6, 0x31, 0xFF, 0x31, 0xED});
        b.emit8(0x61);                                      // popad
        emitStoreAbs(b, 0, 0x3000U);
        emitStoreAbs(b, 1, 0x3004U);
        emitStoreAbs(b, 2, 0x3008U);
        emitStoreAbs(b, 3, 0x300CU);
        emitStoreAbs(b, 6, 0x3010U);
        emitStoreAbs(b, 7, 0x3014U);
        emitStoreAbs(b, 5, 0x3018U);
        b.emitBytes({0x89, 0x25}); b.emit32(0x301CU);       // mov [0x301C], esp
        // ENTER 16, 0 / LEAVE
        emitMovImm32(b, 5, 0xAAAA5555U);
        b.emitBytes({0xC8, 0x10, 0x00, 0x00});              // enter 16, 0
        b.emitBytes({0x89, 0xE3});                          // mov ebx, esp
        b.emitBytes({0x89, 0xEA});                          // mov edx, ebp
        b.emitBytes({0x8B, 0x4D, 0x00});                    // mov ecx, [ebp+0]
        emitStoreAbs(b, 3, 0x3020U);
        emitStoreAbs(b, 2, 0x3024U);
        emitStoreAbs(b, 1, 0x3028U);
        b.emit8(0xC9);                                      // leave
        b.emitBytes({0x89, 0x25}); b.emit32(0x302CU);
        emitStoreAbs(b, 5, 0x3030U);
        // ENTER 8, 1 / LEAVE
        emitMovImm32(b, 5, 0x13572468U);
        b.emitBytes({0xC8, 0x08, 0x00, 0x01});              // enter 8, 1
        b.emitBytes({0x89, 0x25}); b.emit32(0x3034U);
        b.emitBytes({0x89, 0x2D}); b.emit32(0x3038U);
        b.emit8(0xC9);                                      // leave
        b.emitBytes({0x89, 0x25}); b.emit32(0x303CU);
        b.emitBytes({0x89, 0x2D}); b.emit32(0x3040U);
        // ROL
        emitMovImm32(b, 0, 0x80000001U);
        b.emitBytes({0xC1, 0xC0, 0x01});                    // rol eax, 1
        emitStoreAbs(b, 0, 0x3044U);
        b.emitBytes({0x0F, 0x92, 0xC3, 0x0F, 0xB6, 0xDB});  // setc bl; movzx ebx, bl
        emitStoreAbs(b, 3, 0x3048U);
        b.emitBytes({0x0F, 0x90, 0xC3, 0x0F, 0xB6, 0xDB});  // seto bl
        emitStoreAbs(b, 3, 0x304CU);
        // ROR
        emitMovImm32(b, 0, 0x00000001U);
        b.emitBytes({0xC1, 0xC8, 0x01});                    // ror eax, 1
        emitStoreAbs(b, 0, 0x3050U);
        b.emitBytes({0x0F, 0x92, 0xC3, 0x0F, 0xB6, 0xDB});
        emitStoreAbs(b, 3, 0x3054U);
        b.emitBytes({0x0F, 0x90, 0xC3, 0x0F, 0xB6, 0xDB});
        emitStoreAbs(b, 3, 0x3058U);
        // RCL with CF=1
        b.emit8(0xF9);
        emitMovImm32(b, 0, 0x80000000U);
        b.emitBytes({0xC1, 0xD0, 0x01});                    // rcl eax, 1
        emitStoreAbs(b, 0, 0x305CU);
        b.emitBytes({0x0F, 0x92, 0xC3, 0x0F, 0xB6, 0xDB});
        emitStoreAbs(b, 3, 0x3060U);
        b.emitBytes({0x0F, 0x90, 0xC3, 0x0F, 0xB6, 0xDB});
        emitStoreAbs(b, 3, 0x3064U);
        // RCR with CF=1
        b.emit8(0xF9);
        emitMovImm32(b, 0, 0x00000001U);
        b.emitBytes({0xC1, 0xD8, 0x01});                    // rcr eax, 1
        emitStoreAbs(b, 0, 0x3068U);
        b.emitBytes({0x0F, 0x92, 0xC3, 0x0F, 0xB6, 0xDB});
        emitStoreAbs(b, 3, 0x306CU);
        b.emitBytes({0x0F, 0x90, 0xC3, 0x0F, 0xB6, 0xDB});
        emitStoreAbs(b, 3, 0x3070U);
        // Rotate by 0 leaves value and CF unchanged.
        b.emit8(0xF9);                                      // stc
        emitMovImm32(b, 0, 0x12345678U);
        b.emitBytes({0xC1, 0xC8, 0x00});                    // ror eax, 0
        emitStoreAbs(b, 0, 0x3074U);
        b.emitBytes({0x0F, 0x92, 0xC3, 0x0F, 0xB6, 0xDB});
        emitStoreAbs(b, 3, 0x3078U);
        // Segment register moves/push/pop (safe stubs, FS.base unchanged).
        emitMovImm32(b, 0, 0x12340038U);
        b.emitBytes({0x8E, 0xE0});                          // mov fs, ax
        b.emitBytes({0x8C, 0xE0});                          // mov eax, fs
        emitStoreAbs(b, 0, 0x307CU);
        b.emitBytes({0x0F, 0xA0, 0x58});                    // push fs; pop eax
        emitStoreAbs(b, 0, 0x3080U);
        b.emitBytes({0x1E, 0x58});                          // push ds; pop eax
        emitStoreAbs(b, 0, 0x3084U);
        b.emitBytes({0x66, 0xB8, 0x2B, 0x00});              // mov ax, 0x2B
        b.emitBytes({0x8E, 0xD8});                          // mov ds, ax
        b.emitBytes({0x8C, 0xD8});                          // mov eax, ds
        emitStoreAbs(b, 0, 0x3088U);
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(guestRead32(memory, 0x3000U) == 0x11111111U);
        CHECK(guestRead32(memory, 0x3004U) == 0x33333333U);
        CHECK(guestRead32(memory, 0x3008U) == 0x44444444U);
        CHECK(guestRead32(memory, 0x300CU) == 0x22222222U);
        CHECK(guestRead32(memory, 0x3010U) == 0x55555555U);
        CHECK(guestRead32(memory, 0x3014U) == 0x66666666U);
        CHECK(guestRead32(memory, 0x3018U) == 0x77777777U);
        CHECK(guestRead32(memory, 0x301CU) == kInitialEsp);
        CHECK(guestRead32(memory, 0x3020U) == kInitialEsp - 20U);
        CHECK(guestRead32(memory, 0x3024U) == kInitialEsp - 4U);
        CHECK(guestRead32(memory, 0x3028U) == 0xAAAA5555U);
        CHECK(guestRead32(memory, 0x302CU) == kInitialEsp);
        CHECK(guestRead32(memory, 0x3030U) == 0xAAAA5555U);
        CHECK(guestRead32(memory, 0x3034U) == kInitialEsp - 16U);
        CHECK(guestRead32(memory, 0x3038U) == kInitialEsp - 4U);
        CHECK(guestRead32(memory, 0x303CU) == kInitialEsp);
        CHECK(guestRead32(memory, 0x3040U) == 0x13572468U);
        CHECK(guestRead32(memory, 0x3044U) == 0x00000003U);
        CHECK(guestRead32(memory, 0x3048U) == 1U);
        CHECK(guestRead32(memory, 0x304CU) == 1U);
        CHECK(guestRead32(memory, 0x3050U) == 0x80000000U);
        CHECK(guestRead32(memory, 0x3054U) == 1U);
        CHECK(guestRead32(memory, 0x3058U) == 1U);
        CHECK(guestRead32(memory, 0x305CU) == 0x00000001U);
        CHECK(guestRead32(memory, 0x3060U) == 1U);
        CHECK(guestRead32(memory, 0x3064U) == 1U);
        CHECK(guestRead32(memory, 0x3068U) == 0x80000000U);
        CHECK(guestRead32(memory, 0x306CU) == 1U);
        CHECK(guestRead32(memory, 0x3070U) == 1U);
        CHECK(guestRead32(memory, 0x3074U) == 0x12345678U);
        CHECK(guestRead32(memory, 0x3078U) == 1U);
        CHECK(guestRead32(memory, 0x307CU) == 0x38U);
        CHECK(guestRead32(memory, 0x3080U) == 0x38U);
        CHECK(guestRead32(memory, 0x3084U) == 0x23U);
        CHECK(guestRead32(memory, 0x3088U) == 0x2BU);
        CHECK(state.fs == 0x38U);
        CHECK(state.ds == 0x2BU);
        CHECK(state.fsBase == kTebBase);
        CHECK(state.esp == kInitialEsp);
    }

    // --- 4) SSE: XORPS/MOVSS/ADDSS/SUBSS/MULSS/DIVSS/MOVUPS/MOVAPS/LDMXCSR/STMXCSR
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        CHECK(putGuest32(memory, 0x4000U, 0x3FC00000U));  // 1.5f
        CHECK(putGuest32(memory, 0x4004U, 0x40200000U));  // 2.5f
        CHECK(putGuest32(memory, 0x4008U, 0x3FA00000U));  // 1.25f
        CHECK(putGuest32(memory, 0x4010U, 0x11111111U));
        CHECK(putGuest32(memory, 0x4014U, 0x22222222U));
        CHECK(putGuest32(memory, 0x4018U, 0x33333333U));
        CHECK(putGuest32(memory, 0x401CU, 0x44444444U));
        CHECK(putGuest32(memory, 0x4020U, 0x00001F80U));
        CodeBuilder b;
        b.emitBytes({0x0F, 0x57, 0xC0});              // xorps xmm0, xmm0
        b.emitBytes({0xF3, 0x0F, 0x10, 0x0D}); b.emit32(0x4000U);  // movss xmm1, [1.5]
        b.emitBytes({0xF3, 0x0F, 0x10, 0x15}); b.emit32(0x4004U);  // movss xmm2, [2.5]
        b.emitBytes({0xF3, 0x0F, 0x58, 0xCA});        // addss xmm1, xmm2 -> 4.0
        b.emitBytes({0xF3, 0x0F, 0x10, 0x1D}); b.emit32(0x4008U);  // movss xmm3, [1.25]
        b.emitBytes({0xF3, 0x0F, 0x59, 0xCB});        // mulss xmm1, xmm3 -> 5.0
        b.emitBytes({0xF3, 0x0F, 0x5C, 0xD9});        // subss xmm3, xmm1 -> -3.75
        b.emitBytes({0xF3, 0x0F, 0x5E, 0xD3});        // divss xmm2, xmm3 -> -0.6666667
        b.emitBytes({0xF3, 0x0F, 0x11, 0x0D}); b.emit32(0x4100U);  // movss [0x4100], xmm1
        b.emitBytes({0xF3, 0x0F, 0x11, 0x1D}); b.emit32(0x4104U);  // movss [0x4104], xmm3
        b.emitBytes({0xF3, 0x0F, 0x11, 0x15}); b.emit32(0x4108U);  // movss [0x4108], xmm2
        b.emitBytes({0x0F, 0x10, 0x25}); b.emit32(0x4010U);        // movups xmm4, [vec]
        b.emitBytes({0x0F, 0x11, 0x25}); b.emit32(0x4110U);        // movups [0x4110], xmm4
        b.emitBytes({0x0F, 0x28, 0x2D}); b.emit32(0x4010U);        // movaps xmm5, [vec]
        b.emitBytes({0x0F, 0x11, 0x2D}); b.emit32(0x4120U);        // movups [0x4120], xmm5
        b.emitBytes({0x0F, 0x57, 0xE4});              // xorps xmm4, xmm4
        b.emitBytes({0x0F, 0x11, 0x25}); b.emit32(0x4130U);        // movups [0x4130], xmm4 (zero)
        b.emitBytes({0x0F, 0xAE, 0x15}); b.emit32(0x4020U);        // ldmxcsr [0x1F80]
        b.emitBytes({0x0F, 0xAE, 0x1D}); b.emit32(0x4160U);        // stmxcsr [0x4160]
        b.emitBytes({0x0F, 0x11, 0x05}); b.emit32(0x4140U);        // movups [0x4140], xmm0
        // MOVSS reg-reg keeps the upper 96 bits of the destination.
        b.emitBytes({0x0F, 0x10, 0x35}); b.emit32(0x4010U);        // movups xmm6, [vec]
        b.emitBytes({0xF3, 0x0F, 0x10, 0xF1});        // movss xmm6, xmm1
        b.emitBytes({0x0F, 0x11, 0x35}); b.emit32(0x4150U);        // movups [0x4150], xmm6
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(guestRead32(memory, 0x4100U) == 0x40A00000U);  // 5.0
        CHECK(guestRead32(memory, 0x4104U) == 0xC0700000U);  // -3.75
        CHECK(guestRead32(memory, 0x4108U) == 0xBF2AAAABU);  // 2.5 / -3.75
        for (std::uint32_t offset = 0; offset < 16U; offset += 4U) {
            const std::uint32_t expectedVec = 0x11111111U * (offset / 4U + 1U);
            CHECK(guestRead32(memory, 0x4110U + offset) == expectedVec);
            CHECK(guestRead32(memory, 0x4120U + offset) == expectedVec);
            CHECK(guestRead32(memory, 0x4130U + offset) == 0U);
            CHECK(guestRead32(memory, 0x4140U + offset) == 0U);
        }
        CHECK(guestRead32(memory, 0x4160U) == 0x00001F80U);
        CHECK(state.xmm.mxcsr == 0x00001F80U);
        CHECK(state.xmm.regs[1][0] == 0x00U && state.xmm.regs[1][1] == 0x00U &&
              state.xmm.regs[1][2] == 0xA0U && state.xmm.regs[1][3] == 0x40U);
        CHECK(guestRead32(memory, 0x4150U) == 0x40A00000U);
        CHECK(guestRead32(memory, 0x4154U) == 0x22222222U);
        CHECK(guestRead32(memory, 0x4158U) == 0x33333333U);
        CHECK(guestRead32(memory, 0x415CU) == 0x44444444U);
    }

    // SSE2 encodings we do not emulate fail cleanly (no crash).
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        CodeBuilder b;
        b.emitBytes({0xF2, 0x0F, 0x10, 0xC0, 0xF4});  // movsd xmm0, xmm0 (SSE2)
        CHECK(loadDirectCode(memory, b.bytes));
        X86Interpreter cpu(memory, state, CpuLimits{kStackBottom, kStackTop, true});
        std::string error;
        const ExitReason reason = cpu.step(error);
        CHECK(reason == ExitReason::UnimplementedOpcode);
        CHECK(error.find("SSE") != std::string::npos);
    }
}

void testPhase12CacheEquivalence() {
    // A composite program touching FS:, CPUID, RDTSC, PUSHAD, rotates, ENTER,
    // SSE and segment stubs. Cache ON and OFF must yield a bit-identical CPU
    // state (including XMM/MXCSR/TSC/segments) and identical guest memory.
    auto buildProgram = []() {
        CodeBuilder b;
        b.emitBytes({0x64, 0xA1}); b.emit32(0x00);
        emitStoreAbs(b, 0, 0x3000U);
        b.emitBytes({0x64, 0x8B, 0x0D}); b.emit32(0x18);
        b.emitBytes({0x64, 0x89, 0x0D}); b.emit32(0x80);
        emitStoreAbs(b, 1, 0x3004U);
        b.emitBytes({0x31, 0xC0, 0x0F, 0xA2});
        emitStoreAbs(b, 3, 0x3008U);
        emitStoreAbs(b, 2, 0x300CU);
        b.emitBytes({0x0F, 0x31});
        emitStoreAbs(b, 0, 0x3010U);
        b.emitBytes({0x0F, 0x31});
        emitStoreAbs(b, 0, 0x3014U);
        emitMovImm32(b, 0, 0x12345678U);
        emitMovImm32(b, 3, 0xA1B2C3D4U);
        b.emit8(0x60);
        b.emitBytes({0x31, 0xC0, 0x31, 0xDB});
        b.emit8(0x61);
        emitStoreAbs(b, 0, 0x3018U);
        emitStoreAbs(b, 3, 0x301CU);
        emitMovImm32(b, 0, 0x80000001U);
        b.emitBytes({0xC1, 0xC0, 0x01});
        emitStoreAbs(b, 0, 0x3020U);
        b.emitBytes({0xF9});
        emitMovImm32(b, 0, 0x80000000U);
        b.emitBytes({0xC1, 0xD0, 0x01});
        emitStoreAbs(b, 0, 0x3024U);
        emitMovImm32(b, 5, 0xAAAA5555U);
        b.emitBytes({0xC8, 0x10, 0x00, 0x00});
        b.emitBytes({0x89, 0xE3});
        emitStoreAbs(b, 3, 0x3028U);
        b.emit8(0xC9);
        // SSE
        b.emitBytes({0x0F, 0x57, 0xC0});
        b.emitBytes({0xF3, 0x0F, 0x10, 0x0D}); b.emit32(0x4000U);
        b.emitBytes({0xF3, 0x0F, 0x10, 0x15}); b.emit32(0x4004U);
        b.emitBytes({0xF3, 0x0F, 0x58, 0xCA});
        b.emitBytes({0xF3, 0x0F, 0x10, 0x1D}); b.emit32(0x4008U);
        b.emitBytes({0xF3, 0x0F, 0x59, 0xCB});
        b.emitBytes({0xF3, 0x0F, 0x11, 0x0D}); b.emit32(0x4100U);
        b.emitBytes({0x0F, 0x10, 0x25}); b.emit32(0x4010U);
        b.emitBytes({0x0F, 0x11, 0x25}); b.emit32(0x4110U);
        b.emitBytes({0x0F, 0x28, 0x2D}); b.emit32(0x4010U);
        b.emitBytes({0x0F, 0x11, 0x2D}); b.emit32(0x4120U);
        b.emitBytes({0x0F, 0xAE, 0x15}); b.emit32(0x4020U);
        b.emitBytes({0x0F, 0xAE, 0x1D}); b.emit32(0x4160U);
        emitMovImm32(b, 0, 0x38U);
        b.emitBytes({0x8E, 0xE0});
        b.emitBytes({0x0F, 0xA0, 0x58});
        emitStoreAbs(b, 0, 0x302CU);
        b.emit8(0xF4);
        return b.bytes;
    };
    const std::vector<std::byte> program = buildProgram();
    struct RunOut {
        CpuState state;
        std::uint64_t hits = 0;
        std::uint64_t misses = 0;
        std::uint32_t cachedBlocks = 0;
        bool ok = false;
    };
    auto runOnce = [&](bool cacheEnabled) {
        RunOut out;
        GuestMemory memory;
        CpuState state = makeDirectState();
        putGuest32(memory, kTebBase, 0x11223344U);
        putGuest32(memory, kTebBase + 0x18U, kTebBase);
        putGuest32(memory, 0x4000U, 0x3FC00000U);
        putGuest32(memory, 0x4004U, 0x40200000U);
        putGuest32(memory, 0x4008U, 0x3FA00000U);
        putGuest32(memory, 0x4010U, 0x11111111U);
        putGuest32(memory, 0x4014U, 0x22222222U);
        putGuest32(memory, 0x4018U, 0x33333333U);
        putGuest32(memory, 0x401CU, 0x44444444U);
        putGuest32(memory, 0x4020U, 0x00001F80U);
        loadDirectCode(memory, program);
        BasicBlockCache cache;
        X86Interpreter cpu(memory, state, CpuLimits{kStackBottom, kStackTop, true});
        cpu.attachBlockCache(&cache);
        cpu.setBlockCacheEnabled(cacheEnabled);
        std::string error;
        bool halted = false;
        for (int i = 0; i < 5000; ++i) {
            const ExitReason reason = cpu.step(error);
            if (reason == ExitReason::Halted) {
                halted = true;
                break;
            }
            if (reason != ExitReason::None) {
                break;
            }
        }
        out.state = state;
        out.hits = cache.hits();
        out.misses = cache.misses();
        out.cachedBlocks = cache.cachedBlocks();
        out.ok = halted && error.empty();
        // Capture the deterministic scratch/TEB bytes via the hash of a few
        // fixed cells: copy them into the chunk compared below.
        out.state.xmm.mxcsr = state.xmm.mxcsr;
        return std::tuple<RunOut, std::vector<std::uint32_t>>{out, {
            guestRead32(memory, 0x3000U), guestRead32(memory, 0x3004U),
            guestRead32(memory, 0x3008U), guestRead32(memory, 0x300CU),
            guestRead32(memory, 0x3010U), guestRead32(memory, 0x3014U),
            guestRead32(memory, 0x3018U), guestRead32(memory, 0x301CU),
            guestRead32(memory, 0x3020U), guestRead32(memory, 0x3024U),
            guestRead32(memory, 0x3028U), guestRead32(memory, 0x302CU),
            guestRead32(memory, 0x4100U), guestRead32(memory, 0x4110U),
            guestRead32(memory, 0x4114U), guestRead32(memory, 0x4118U),
            guestRead32(memory, 0x411CU), guestRead32(memory, 0x4120U),
            guestRead32(memory, 0x4160U), guestRead32(memory, kTebBase + 0x80U),
        }};
    };
    const auto [on, onCells] = runOnce(true);
    const auto [off, offCells] = runOnce(false);
    CHECK(on.ok);
    CHECK(off.ok);
    CHECK(on.hits > 0U);
    CHECK(on.cachedBlocks > 0U);
    CHECK(off.hits == 0U);
    CHECK(off.misses > 0U);
    CHECK(cpuStateHash(on.state) == cpuStateHash(off.state));
    CHECK(onCells == offCells);
    CHECK(onCells[0] == 0x11223344U);
    CHECK(onCells[1] == kTebBase);
    CHECK(onCells[2] == 0x756E6547U);
    CHECK(onCells[3] == 0x49656E69U);
    CHECK(onCells[4] == 0x10000000U);
    CHECK(onCells[5] == 0x10001000U);
    CHECK(onCells[6] == 0x12345678U);
    CHECK(onCells[7] == 0xA1B2C3D4U);
    CHECK(onCells[8] == 0x00000003U);
    CHECK(onCells[9] == 0x00000001U);
    CHECK(onCells[10] == kInitialEsp - 20U);
    CHECK(onCells[11] == 0x38U);
    CHECK(onCells[12] == 0x40A00000U);
    CHECK(onCells[13] == 0x11111111U && onCells[14] == 0x22222222U &&
          onCells[15] == 0x33333333U && onCells[16] == 0x44444444U);
    CHECK(onCells[17] == 0x11111111U);
    CHECK(onCells[18] == 0x00001F80U);
    CHECK(onCells[19] == kTebBase);
}

void testPhase12KernelOrdinals() {
    GuestMemory memory;
    CpuState cpu;
    KernelHle hle(memory, cpu, 0x20000U, kTrampolineBase, 256);
    constexpr std::uint32_t kFrameBase = 0x03FFFF00U;
    auto setArgs = [&cpu, &memory](std::initializer_list<std::uint32_t> args) {
        cpu.esp = kFrameBase;
        putGuest32(memory, cpu.esp, 0x00001000U);  // return address
        std::size_t index = 0;
        for (std::uint32_t value : args) {
            putGuest32(memory, cpu.esp + 4U + static_cast<std::uint32_t>(index) * 4U, value);
            ++index;
        }
    };
    auto putU16 = [&memory](std::uint32_t address, std::uint16_t value) {
        std::array<std::byte, 2> bytes{static_cast<std::byte>(value & 0xFFU),
                                       static_cast<std::byte>((value >> 8) & 0xFFU)};
        return memory.write(address, std::span<const std::byte>(bytes.data(), bytes.size()));
    };
    auto putText = [&memory](std::uint32_t address, const std::string& text, bool nul) {
        std::vector<std::byte> bytes = bytesOfString(text);
        if (nul) {
            bytes.push_back(std::byte{0});
        }
        return memory.write(address, std::span<const std::byte>(bytes.data(), bytes.size()));
    };
    auto putAnsiString = [&memory, &putU16](std::uint32_t address, std::uint32_t buffer,
                                             std::uint16_t length, std::uint16_t maximum) {
        return putU16(address, length) && putU16(address + 2U, maximum) &&
               putGuest32(memory, address + 4U, buffer);
    };
    auto putUnicodeString = [&memory, &putU16](std::uint32_t address, std::uint32_t buffer,
                                               std::uint16_t byteLength, std::uint16_t maximum) {
        return putU16(address, byteLength) && putU16(address + 2U, maximum) &&
               putGuest32(memory, address + 4U, buffer);
    };

    for (std::uint32_t ordinal :
         {kOrdinalKeBugCheck, kOrdinalKeInitializeDpc, kOrdinalKeInitializeTimerEx,
          kOrdinalKeSetTimer, kOrdinalObReferenceObjectByHandle, kOrdinalObfDereferenceObject,
          kOrdinalPsCreateSystemThreadEx, kOrdinalPsTerminateSystemThread,
          kOrdinalRtlAnsiStringToUnicodeString, kOrdinalRtlAppendStringToString,
          kOrdinalRtlFreeAnsiString, kOrdinalRtlSnprintf}) {
        CHECK(KernelHle::isImplementedOrdinal(ordinal));
    }
    CHECK(kOrdinalKeBugCheck == 95U && kOrdinalKeInitializeDpc == 107U &&
          kOrdinalKeInitializeTimerEx == 113U && kOrdinalKeSetTimer == 149U &&
          kOrdinalObReferenceObjectByHandle == 246U && kOrdinalObfDereferenceObject == 250U &&
          kOrdinalPsCreateSystemThreadEx == 255U && kOrdinalPsTerminateSystemThread == 258U &&
          kOrdinalRtlAnsiStringToUnicodeString == 260U && kOrdinalRtlAppendStringToString == 261U &&
          kOrdinalRtlFreeAnsiString == 286U && kOrdinalRtlSnprintf == 361U);

    // KeInitializeDpc: zeroes 28-byte KDPC, stores routine/context.
    putGuest32(memory, 0x3600U, 0xFFFFFFFFU);
    setArgs({0x3600U, 0x00401234U, 0xCAFEBABEU});
    auto result = hle.dispatch(kOrdinalKeInitializeDpc);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.esp == kFrameBase + 16U);
    CHECK(guestRead32(memory, 0x3600U) == 0U);
    CHECK(guestRead32(memory, 0x360CU) == 0x00401234U);
    CHECK(guestRead32(memory, 0x3610U) == 0xCAFEBABEU);
    CHECK(guestRead32(memory, 0x361CU) == 0U);
    setArgs({0xFFFFFFF0U, 0U, 0U});
    result = hle.dispatch(kOrdinalKeInitializeDpc);
    CHECK(result.exit == ExitReason::MemoryFault);

    // KeInitializeTimerEx: zeroes 40-byte KTIMER and records the timer type.
    putGuest32(memory, 0x3640U, 0xFFFFFFFFU);
    setArgs({0x3640U, 1U});
    result = hle.dispatch(kOrdinalKeInitializeTimerEx);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.esp == kFrameBase + 12U);
    CHECK(guestRead32(memory, 0x3640U) == 1U);
    CHECK(guestRead32(memory, 0x3644U) == 0U);
    CHECK(guestRead32(memory, 0x3664U) == 0U);
    CHECK(guestRead8(memory, 0x3668U) == 0U);

    // KeSetTimer: BOOLEAN FALSE, 4 stdcall args (LARGE_INTEGER is 2 dwords).
    setArgs({0x3640U, 500U, 0U, 0x3600U});
    result = hle.dispatch(kOrdinalKeSetTimer);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    CHECK(cpu.esp == kFrameBase + 20U);

    // Phase 13: PsCreateSystemThreadEx creates a real cooperative guest
    // thread (heap stack/KTHREAD/TLS array/TEB + stub handle). Use a fresh
    // HLE so the shared instance above stays single-threaded.
    {
        GuestMemory tmemory;
        CpuState tcpu;
        KernelHle thle(tmemory, tcpu, 0x20000U, kTrampolineBase, 256);
        auto setThreadArgs = [&tcpu, &tmemory](std::initializer_list<std::uint32_t> args) {
            tcpu.esp = kFrameBase;
            putGuest32(tmemory, tcpu.esp, 0x00001000U);
            std::size_t index = 0;
            for (std::uint32_t value : args) {
                putGuest32(tmemory, tcpu.esp + 4U + static_cast<std::uint32_t>(index) * 4U, value);
                ++index;
            }
        };
        // 10 stdcall args: handle out, ext size, stack size, tls size, tid out,
        // start routine, context, suspended, debugger, system routine.
        setThreadArgs({0x3700U, 0U, 0x4000U, 0U, 0x3704U, 0x00401234U, 0x1234U, 1U, 0U, 0U});
        auto tres = thle.dispatch(kOrdinalPsCreateSystemThreadEx);
        CHECK(tres.exit == ExitReason::None);
        CHECK(tcpu.eax == 0U);
        CHECK(tcpu.esp == kFrameBase + 44U);
        const std::uint32_t firstHandle = guestRead32(tmemory, 0x3700U);
        CHECK(firstHandle >= 0x20000U && firstHandle < kTrampolineBase);
        CHECK(guestRead32(tmemory, 0x3704U) == kTebThreadId + 4U);
        // The created thread owns its own TLS pointer array -> TLS block chain.
        CHECK(guestRead32(tmemory, firstHandle) == 0U);  // stub handle object
        // ThreadId pointer may be NULL; a second thread gets a distinct handle.
        putGuest32(tmemory, 0x3710U, 0U);
        setThreadArgs({0x3710U, 0U, 0U, 0U, 0U, 0x00405678U, 0U, 0U, 0U, 0U});
        tres = thle.dispatch(kOrdinalPsCreateSystemThreadEx);
        CHECK(tres.exit == ExitReason::None);
        CHECK(tcpu.eax == 0U);
        const std::uint32_t secondHandle = guestRead32(tmemory, 0x3710U);
        CHECK(secondHandle != 0U && secondHandle != firstHandle);
        // NULL ThreadHandle out -> STATUS_INVALID_PARAMETER.
        setThreadArgs({0U, 0U, 0U, 0U, 0U, 0x00401234U, 0U, 0U, 0U, 0U});
        tres = thle.dispatch(kOrdinalPsCreateSystemThreadEx);
        CHECK(tres.exit == ExitReason::None);
        CHECK(tcpu.eax == 0xC000000DU);
        CHECK(tcpu.esp == kFrameBase + 44U);
        // NULL StartRoutine -> STATUS_INVALID_PARAMETER.
        setThreadArgs({0x3720U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U});
        tres = thle.dispatch(kOrdinalPsCreateSystemThreadEx);
        CHECK(tres.exit == ExitReason::None);
        CHECK(tcpu.eax == 0xC000000DU);
        // KeGetCurrentThread -> main KTHREAD in this fresh HLE's TEB page.
        setThreadArgs({});
        tres = thle.dispatch(kOrdinalKeGetCurrentThread);
        CHECK(tres.exit == ExitReason::None);
        CHECK(tcpu.eax == kTebBase + kTebThreadObjectOffset);
        // ObReferenceObjectByHandle resolves the created thread handle.
        setThreadArgs({firstHandle, 0U, 0x3730U});
        tres = thle.dispatch(kOrdinalObReferenceObjectByHandle);
        CHECK(tres.exit == ExitReason::None);
        CHECK(tcpu.eax == 0U);
        CHECK(guestRead32(tmemory, 0x3730U) != 0U);
        CHECK(guestRead32(tmemory, 0x3730U) < kTrampolineBase);
        // NULL out pointer with a thread handle -> STATUS_ACCESS_VIOLATION.
        setThreadArgs({firstHandle, 0U, 0U});
        tres = thle.dispatch(kOrdinalObReferenceObjectByHandle);
        CHECK(tres.exit == ExitReason::None);
        CHECK(tcpu.eax == 0xC0000005U);
    }

    // ObfDereferenceObject: fastcall ECX argument, 0 stack bytes.
    setArgs({});
    cpu.ecx = 0xFFFFF001U;
    result = hle.dispatch(kOrdinalObfDereferenceObject);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    CHECK(cpu.esp == kFrameBase + 4U);
    CHECK(containsString(hle.logs(), "[HLE] ObfDereferenceObject(0xFFFFF001) -> no-op (stub)"));

    // ObReferenceObjectByHandle: explicit STATUS_NOT_SUPPORTED.
    setArgs({0xFFFFF001U, 0U, 0x3708U});
    result = hle.dispatch(kOrdinalObReferenceObjectByHandle);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0xC00000BBU);
    CHECK(cpu.esp == kFrameBase + 16U);

    // RtlAnsiStringToUnicodeString: caller buffer, alloc, too small.
    CHECK(putText(0x3800U, "Hello", true));
    CHECK(putAnsiString(0x3810U, 0x3800U, 5U, 6U));
    CHECK(putUnicodeString(0x3820U, 0x3900U, 0U, 12U));
    setArgs({0x3820U, 0x3810U, 0U});
    result = hle.dispatch(kOrdinalRtlAnsiStringToUnicodeString);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    CHECK(cpu.esp == kFrameBase + 16U);
    CHECK(guestRead16(memory, 0x3820U) == 10U);
    CHECK(guestRead16(memory, 0x3822U) == 12U);
    CHECK(guestRead32(memory, 0x3824U) == 0x3900U);
    CHECK(guestRead16(memory, 0x3900U) == 'H');
    CHECK(guestRead16(memory, 0x3908U) == 'o');
    CHECK(guestRead16(memory, 0x390AU) == 0U);
    const std::size_t allocsBefore = hle.activeAllocations();
    setArgs({0x3830U, 0x3810U, 1U});
    result = hle.dispatch(kOrdinalRtlAnsiStringToUnicodeString);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    CHECK(hle.activeAllocations() == allocsBefore + 1U);
    CHECK(guestRead16(memory, 0x3830U) == 10U);
    const std::uint32_t wideBuffer = guestRead32(memory, 0x3834U);
    CHECK(wideBuffer >= 0x20000U);
    CHECK(guestRead16(memory, wideBuffer) == 'H');
    CHECK(guestRead16(memory, wideBuffer + 8U) == 'o');
    CHECK(guestRead16(memory, wideBuffer + 10U) == 0U);
    CHECK(putUnicodeString(0x3840U, 0x3910U, 0U, 4U));
    setArgs({0x3840U, 0x3810U, 0U});
    result = hle.dispatch(kOrdinalRtlAnsiStringToUnicodeString);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0xC0000023U);

    // RtlAppendStringToString: "CAI" + "RNX" -> "CAIRNX", buffer-too-small.
    CHECK(putText(0x3A00U, "CAI", true));
    CHECK(putText(0x3A40U, "RNX", true));
    CHECK(putAnsiString(0x3A20U, 0x3A00U, 3U, 8U));
    CHECK(putAnsiString(0x3A60U, 0x3A40U, 3U, 4U));
    setArgs({0x3A20U, 0x3A60U});
    result = hle.dispatch(kOrdinalRtlAppendStringToString);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    CHECK(cpu.esp == kFrameBase + 12U);
    CHECK(guestRead16(memory, 0x3A20U) == 6U);
    CHECK(guestReadString(memory, 0x3A00U, 6) == "CAIRNX");
    CHECK(guestRead8(memory, 0x3A06U) == 0U);
    CHECK(putAnsiString(0x3A60U, 0x3A40U, 3U, 4U));
    CHECK(putAnsiString(0x3A70U, 0x3A10U, 3U, 5U));  // max 5 < 6+1
    setArgs({0x3A70U, 0x3A60U});
    result = hle.dispatch(kOrdinalRtlAppendStringToString);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0xC0000023U);

    // RtlFreeAnsiString: frees a pool buffer and clears the descriptor.
    setArgs({8U});
    result = hle.dispatch(kOrdinalExAllocatePool);
    CHECK(result.exit == ExitReason::None);
    const std::uint32_t poolBuffer = cpu.eax;
    CHECK(poolBuffer >= 0x20000U);
    const std::size_t allocsBeforeFree = hle.activeAllocations();
    CHECK(putAnsiString(0x3B00U, poolBuffer, 1U, 2U));
    setArgs({0x3B00U});
    result = hle.dispatch(kOrdinalRtlFreeAnsiString);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    CHECK(cpu.esp == kFrameBase + 8U);
    CHECK(hle.activeAllocations() == allocsBeforeFree - 1U);
    CHECK(guestRead16(memory, 0x3B00U) == 0U);
    CHECK(guestRead32(memory, 0x3B04U) == 0U);
    // Empty descriptor is a safe no-op.
    CHECK(putAnsiString(0x3B10U, 0U, 0U, 0U));
    setArgs({0x3B10U});
    result = hle.dispatch(kOrdinalRtlFreeAnsiString);
    CHECK(result.exit == ExitReason::None);

    // RtlSnprintf: CDECL variadic formatter with truncation.
    CHECK(putText(0x3C00U, "n=%d hex=%04X", true));
    setArgs({0x3D00U, 16U, 0x3C00U, 42U, 0xABU});
    result = hle.dispatch(kOrdinalRtlSnprintf);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 13U);
    CHECK(cpu.esp == kFrameBase + 4U);  // cdecl: caller cleans the arguments
    CHECK(guestReadString(memory, 0x3D00U, 13) == "n=42 hex=00AB");
    CHECK(guestRead8(memory, 0x3D0DU) == 0U);
    setArgs({0x3D20U, 6U, 0x3C00U, 42U, 0xABU});
    result = hle.dispatch(kOrdinalRtlSnprintf);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 5U);
    CHECK(guestReadString(memory, 0x3D20U, 5) == "n=42 ");
    CHECK(guestRead8(memory, 0x3D25U) == 0U);

    // KeBugCheck stops the run with a readable bugcheck code.
    setArgs({0x0000DEADU});
    result = hle.dispatch(kOrdinalKeBugCheck);
    CHECK(result.exit == ExitReason::Halted);
    CHECK(result.error.find("KeBugCheck(0x0000DEAD)") != std::string::npos);

    // PsTerminateSystemThread ends the single-threaded HLE cleanly.
    setArgs({0U});
    result = hle.dispatch(kOrdinalPsTerminateSystemThread);
    CHECK(result.exit == ExitReason::Halted);
    CHECK(result.error.empty());
}

void testPhase12LoaderTeb() {
    XbeOptions options;
    const std::vector<std::byte> xbe = buildRunnableXbe({std::byte{0xF4}}, {}, {}, options);
    const MemoryReader reader(spanOf(xbe));
    GuestMemory memory;
    LoadedImage image;
    std::string error;
    CHECK(loadXbeImage(reader, "teb.xbe", memory, image, error));
    CHECK(error.empty());
    // Phase 13 corrected Xbox FS_STRUCTURE layout (verified against nxdk):
    CHECK(guestRead32(memory, kTebBase + 0x00U) == 0xFFFFFFFFU);
    CHECK(guestRead32(memory, kTebBase + kFsOffsetTlsArray) == kTebBase + kTebTlsArrayOffset);
    CHECK(guestRead32(memory, kTebBase + 0x08U) == kStackBottom);
    CHECK(guestRead32(memory, kTebBase + 0x18U) == kTebBase);
    CHECK(guestRead32(memory, kTebBase + 0x1CU) == kTebBase);
    CHECK(guestRead32(memory, kTebBase + 0x20U) == kTebProcessId);
    CHECK(guestRead32(memory, kTebBase + kFsOffsetCurrentIrql) == 0U);
    CHECK(guestRead32(memory, kTebBase + kFsOffsetThreadObject) == kTebBase + kTebThreadObjectOffset);
    CHECK(guestRead32(memory, kTebBase + 0x2CU) == kTebBase + kTebTlsBlockOffset);
    // TLS pointer array -> TLS block, plus the nxdk self-reference header.
    CHECK(guestRead32(memory, kTebBase + kTebTlsArrayOffset) == kTebBase + kTebTlsBlockOffset);
    CHECK(guestRead32(memory, kTebBase + kTebTlsBlockOffset - 4U) == kTebBase + kTebTlsBlockOffset);
    CHECK(guestRead32(memory, kTebBase + kTebTlsBlockOffset) == 0U);
    // Main thread KTHREAD fields read by nxdk's WinapiThreadStartup.
    const std::uint32_t kthread = kTebBase + kTebThreadObjectOffset;
    CHECK(guestRead32(memory, kthread + kThreadOffsetStackBase) == kStackTop);
    CHECK(guestRead32(memory, kthread + kThreadOffsetStackLimit) == kStackBottom);
    CHECK(guestRead32(memory, kthread + kThreadOffsetKernelStack) == kStackTop);
    CHECK(guestRead32(memory, kthread + kThreadOffsetTlsData) == kTebBase + kTebTlsBlockOffset - 4U);
    CHECK(guestRead32(memory, kthread + kThreadOffsetUniqueThread) == kTebThreadId);
    CHECK(kTebBase + kTebSize <= kHostExitAddress);
}

void testPhase12SehTebDemo() {
#ifdef CAIRN_TEST_FIXTURE_DIR
    const std::filesystem::path fixtureDir = CAIRN_TEST_FIXTURE_DIR;
#else
    const std::filesystem::path fixtureDir = std::filesystem::path(__FILE__).parent_path() / "fixtures";
#endif
    const std::filesystem::path path = fixtureDir / "CAIRNX-SEH-TEB-Demo.xbe";
    std::ifstream input(path, std::ios::binary);
    std::vector<std::byte> xbe;
    if (input) {
        input.seekg(0, std::ios::end);
        const std::streamoff size = input.tellg();
        if (size > 0 && size <= 1024 * 1024) {
            input.seekg(0, std::ios::beg);
            xbe.resize(static_cast<std::size_t>(size));
            input.read(reinterpret_cast<char*>(xbe.data()), size);
        }
    }
    CHECK(xbe.size() == 16384U);
    if (xbe.empty()) {
        return;
    }
    const std::string expected =
        "SEH/TEB demo: seh=FFFFFFFF->0BADF00D self=03E20000 tls=03E20100 tlsx=0000005A "
        "cpuid=756E6547/49656E69/6C65746E sig=00000686 feat=03008011 "
        "tsc=10000000/10001000 pushad=12345678/A1B2C3D4 sse=40A00000 xor=00000000 "
        "mxcsr=00001F80 th=0/000241C0/108 unt=12/67/88 app=52494143/584E free=0 set=0 "
        "ob=C0000005 snap=CAIRNX 5A";
    const GuestSnapshot on = runGuestSnapshot(xbe, true, "CAIRNX-SEH-TEB-Demo.xbe");
    const GuestSnapshot off = runGuestSnapshot(xbe, false, "CAIRNX-SEH-TEB-Demo.xbe");
    checkSnapshotEquivalence(on, off, "SEH-TEB-Demo");
    CHECK(on.halted);
    CHECK(on.exitReason == "halted");
    CHECK(on.steps > 100U && on.steps < 400U);
    CHECK(on.kernelCalls >= 13U);
    CHECK(on.perf.cacheHits > 0U);
    CHECK(on.perf.cachedBlocks > 0U);
    CHECK(off.perf.cacheHits == 0U);
    CHECK(snapshotLogContains(on, expected));
    CHECK(snapshotLogContains(on, "HalReturnToFirmware(routine=0)"));
    CHECK(snapshotLogContains(on, "[HLE] RtlAnsiStringToUnicodeString -> \"CAIRNX\" (caller buffer)"));
    CHECK(snapshotLogContains(on, "[HLE] RtlAppendStringToString -> length=6"));
    CHECK(snapshotLogContains(on, "[HLE] RtlFreeAnsiString(0x000241D0) -> freed"));
    CHECK(snapshotLogContains(on, "[HLE] RtlSnprintf(\"CAIRNX %02X\") -> \"CAIRNX 5A\""));
    CHECK(snapshotLogContains(on, "[HLE] PsCreateSystemThreadEx(start=0x00401234, ctx=0x00001234, sys=0x00000000) -> handle=0x000241C0 tid=264"));
    CHECK(snapshotLogContains(on, "[HLE] ObfDereferenceObject(0x000241C0) -> no-op (stub)"));
    CHECK(snapshotLogContains(on, "[HLE] ObReferenceObjectByHandle(0x000241C0) -> STATUS_ACCESS_VIOLATION (NULL out pointer)"));

    // CRNS v3: SSE/XMM/MXCSR, segment selectors, FS.base and TSC round-trip.
    const MemoryReader reader(spanOf(xbe));
    RuntimeSession session;
    CHECK(session.start(reader, "CAIRNX-SEH-TEB-Demo.xbe"));
    int guard = 0;
    while (session.step(100) && guard < 1000) {
        ++guard;
    }
    CHECK(session.result().halted);
    CHECK(session.cpu().fsBase == kTebBase);
    CHECK(session.cpu().tsc == 0x10000000ULL + 2ULL * 0x1000ULL);
    CHECK(session.cpu().xmm.mxcsr == 0x00001F80U);
    CHECK(session.cpu().xmm.regs[1][0] == 0x00U && session.cpu().xmm.regs[1][1] == 0x00U &&
          session.cpu().xmm.regs[1][2] == 0xA0U && session.cpu().xmm.regs[1][3] == 0x40U);
    CHECK(session.cpu().xmm.regs[0][0] == 0U && session.cpu().xmm.regs[0][15] == 0U);
    CHECK(guestRead32(session.memory(), kTebBase + 0x100U) == 0x5AU);
    const CpuState savedCpu = session.cpu();
    std::vector<std::uint8_t> stateBytes;
    std::string stateError;
    CHECK(saveState(session, stateBytes, &stateError));
    CHECK(stateError.empty());
    CHECK(stateBytes.size() > kSaveStateHeaderSize);
    CHECK(readLe32(stateBytes, 4) == 3U);
    // Mangle the live CPU state, then restore.
    session.cpu().xmm = XmmState{};
    std::memset(session.cpu().xmm.regs[1], 0xEE, 16);
    session.cpu().xmm.mxcsr = 0U;
    session.cpu().tsc = 0U;
    session.cpu().fsBase = 0U;
    session.cpu().cs = 0U;
    session.cpu().ds = 0U;
    CHECK(loadState(session, stateBytes, &stateError));
    CHECK(stateError.empty());
    CHECK(cpuStateHash(session.cpu()) == cpuStateHash(savedCpu));
    for (int i = 0; i < XmmState::kRegCount; ++i) {
        for (int j = 0; j < XmmState::kRegBytes; ++j) {
            CHECK(session.cpu().xmm.regs[i][j] == savedCpu.xmm.regs[i][j]);
        }
    }
    CHECK(session.cpu().xmm.mxcsr == savedCpu.xmm.mxcsr);
    CHECK(session.cpu().fsBase == kTebBase);
    CHECK(session.cpu().tsc == savedCpu.tsc);
    // Rejected: invalid TEB base with a valid CRC.
    {
        std::vector<std::uint8_t> bad = stateBytes;
        const std::size_t fsBaseOffset = kSaveStateHeaderSize + 4U + 8U + 8U + 40U + 80U + 6U * 4U;
        CHECK(readLe32(bad, fsBaseOffset) == kTebBase);
        writeLe32(bad, fsBaseOffset, kTebBase + 0x1000U);
        (void)recomputeSaveStateCrc(bad);
        std::string rejectError;
        CHECK(!loadState(session, bad, &rejectError));
        CHECK(rejectError.find("TEB base") != std::string::npos);
    }
    // Rejected: invalid MXCSR (above 16 bits) with a valid CRC.
    {
        std::vector<std::uint8_t> bad = stateBytes;
        const std::size_t mxcsrOffset = kSaveStateHeaderSize + 4U + 8U + 8U + 40U + 80U +
                                        6U * 4U + 4U + 8U + 8U * 16U;
        CHECK(readLe32(bad, mxcsrOffset) == 0x00001F80U);
        writeLe32(bad, mxcsrOffset, 0x00010000U);
        (void)recomputeSaveStateCrc(bad);
        std::string rejectError;
        CHECK(!loadState(session, bad, &rejectError));
        CHECK(rejectError.find("MXCSR") != std::string::npos);
    }
}

// --- Phase 13: CMPXCHG, SHA-1, XcSHA, kernel data exports, Xbox TEB layout,
// cooperative guest threads, console stdout and the clang-compiled C demo ---

void testPhase13X86Instructions() {
    // CMPXCHG r/m32, r32 — equal: dest = src, ZF = 1, accumulator unchanged.
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        CodeBuilder b;
        emitMovImm32(b, 0, 0x10U);       // eax = 0x10
        emitMovImm32(b, 2, 0x10U);       // edx = 0x10 (destination)
        emitMovImm32(b, 1, 0x99U);       // ecx = 0x99 (source)
        b.emitBytes({0x0F, 0xB1, 0xCA}); // cmpxchg edx, ecx
        emitStoreAbs(b, 0, 0x3000U);     // eax
        emitStoreAbs(b, 2, 0x3004U);     // edx
        b.emit8(0x9F);                   // lahf
        emitStoreAbs(b, 0, 0x3008U);     // flags
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(guestRead32(memory, 0x3000U) == 0x10U);
        CHECK(guestRead32(memory, 0x3004U) == 0x99U);
        CHECK((guestRead32(memory, 0x3008U) & 0x4000U) != 0U);  // LAHF ZF in AH
    }
    // CMPXCHG r/m32, r32 — not equal: dest unchanged, accumulator = dest, ZF=0.
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        CHECK(putGuest32(memory, 0x3100U, 0x20U));
        CodeBuilder b;
        emitMovImm32(b, 0, 0x10U);       // eax = 0x10
        emitMovImm32(b, 1, 0x77U);       // ecx = 0x77
        b.emitBytes({0x0F, 0xB1, 0x0D}); // cmpxchg dword [0x3100], ecx
        b.emit32(0x3100U);
        emitStoreAbs(b, 0, 0x3000U);
        b.emit8(0x9F);
        emitStoreAbs(b, 0, 0x3008U);
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(guestRead32(memory, 0x3000U) == 0x20U);
        CHECK(guestRead32(memory, 0x3100U) == 0x20U);
        CHECK((guestRead32(memory, 0x3008U) & 0x4000U) == 0U);  // LAHF ZF in AH
    }
    // CMPXCHG r/m8, r8 (0F B0) — byte equal and unequal.
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        CHECK(putGuest32(memory, 0x3110U, 0x5AU));
        CodeBuilder b;
        emitMovImm32(b, 0, 0x5AU);       // al = 0x5A
        emitMovImm32(b, 1, 0x11U);       // cl = 0x11
        b.emitBytes({0x0F, 0xB0, 0x0D}); // cmpxchg byte [0x3110], cl
        b.emit32(0x3110U);
        b.emit8(0x9F);
        emitStoreAbs(b, 0, 0x3008U);
        b.emit8(0xF4);
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(guestRead32(memory, 0x3110U) == 0x11U);
        CHECK((guestRead32(memory, 0x3008U) & 0x4000U) != 0U);  // LAHF ZF in AH
    }
    // CMPXCHG loop with the block cache ON vs OFF must stay bit-identical.
    {
        auto buildProgram = []() {
            CodeBuilder b;
            emitMovImm32(b, 1, 0U);       // ecx = i = 0 (modrm reg field use)
            // Loop body: eax = ecx; edx = ecx ^ 0x55; cmpxchg edx, ecx; ...
            const std::uint32_t kLoop = 0x1000U + static_cast<std::uint32_t>(b.pos());
            b.emitBytes({0x89, 0xC8});    // mov eax, ecx
            b.emitBytes({0x89, 0xCA});    // mov edx, ecx
            b.emitBytes({0x83, 0xF2, 0x55});  // xor edx, 0x55
            b.emitBytes({0x89, 0xCB});    // mov ebx, ecx
            b.emitBytes({0x83, 0xF3, 0x55});  // xor ebx, 0x55
            b.emitBytes({0x0F, 0xB1, 0xDA});  // cmpxchg edx, ebx  (equal -> edx=ebx)
            b.emitBytes({0x01, 0xD0});    // add eax, edx
            b.emitBytes({0x41});          // inc ecx
            b.emitBytes({0x83, 0xF9, 0x10});  // cmp ecx, 16
            const std::uint32_t rel = kLoop - (0x1000U + static_cast<std::uint32_t>(b.pos()) + 2U);
            b.emitBytes({0x75, static_cast<std::uint8_t>(static_cast<std::int8_t>(rel))});
            emitStoreAbs(b, 0, 0x3000U);
            b.emit8(0xF4);
            return b.bytes;
        };
        const std::vector<std::byte> program = buildProgram();
        struct RunOut { std::uint32_t eax; std::uint32_t flags; std::uint64_t hits; bool ok; };
        auto runOnce = [&](bool cacheEnabled) {
            GuestMemory memory;
            CpuState state = makeDirectState();
            CHECK(loadDirectCode(memory, program));
            BasicBlockCache cache;
            X86Interpreter cpu(memory, state, CpuLimits{kStackBottom, kStackTop, true});
            cpu.attachBlockCache(&cache);
            cpu.setBlockCacheEnabled(cacheEnabled);
            std::string error;
            bool halted = false;
            for (int i = 0; i < 5000; ++i) {
                const ExitReason reason = cpu.step(error);
                if (reason == ExitReason::Halted) { halted = true; break; }
                if (reason != ExitReason::None) { break; }
            }
            return RunOut{state.eax, state.eflags, cache.hits(), halted && error.empty()};
        };
        const RunOut on = runOnce(true);
        const RunOut off = runOnce(false);
        CHECK(on.ok && off.ok);
        CHECK(on.hits > 0U);
        CHECK(off.hits == 0U);
        CHECK(on.eax == off.eax);
        CHECK(on.flags == off.flags);
    }
}

void testPhase13KernelAndFeatures() {
    // --- Shadow RAM alias (0xF0000000.. mirrors main RAM) -----------------
    {
        GuestMemory memory;
        CHECK(memory.write(0x3000U, std::span<const std::byte>()));
        std::array<std::byte, 4> value{};
        putGuest32(memory, 0x3000U, 0x12345678U);
        CHECK(memory.read(GuestMemory::kShadowRamBase + 0x3000U, std::span<std::byte>(value.data(), 4)));
        const std::uint32_t shadow = static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(value[0])) |
                                     (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(value[1])) << 8) |
                                     (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(value[2])) << 16) |
                                     (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(value[3])) << 24);
        CHECK(shadow == 0x12345678U);
        const std::array<std::byte, 4> bytes = {std::byte{0xAA}, std::byte{0xBB}, std::byte{0xCC}, std::byte{0xDD}};
        CHECK(memory.write(GuestMemory::kShadowRamBase + 0x3004U,
                           std::span<const std::byte>(bytes.data(), bytes.size())));
        CHECK(guestRead32(memory, 0x3004U) == 0xDDCCBBAAU);
        // Unmapped above the 64 MiB alias window is rejected.
        CHECK(!memory.write(GuestMemory::kShadowRamBase + kGuestRamSize, std::span<const std::byte>(bytes.data(), 1)));
    }

    GuestMemory memory;
    CpuState cpu;
    KernelHle hle(memory, cpu, 0x20000U, kTrampolineBase, 256);
    constexpr std::uint32_t kFrameBase = 0x03FFFF00U;
    auto setArgs = [&cpu, &memory](std::initializer_list<std::uint32_t> args) {
        cpu.esp = kFrameBase;
        putGuest32(memory, cpu.esp, 0x00001000U);
        std::size_t index = 0;
        for (std::uint32_t value : args) {
            putGuest32(memory, cpu.esp + 4U + static_cast<std::uint32_t>(index) * 4U, value);
            ++index;
        }
    };
    auto containsLog = [&hle](const std::string& needle) {
        for (const std::string& line : hle.logs()) {
            if (line.find(needle) != std::string::npos) return true;
        }
        return false;
    };

    // --- XcSHAInit / XcSHAUpdate / XcSHAFinal: SHA-1("abc") ----------------
    constexpr std::uint32_t kShaCtx = 0x3000U;
    constexpr std::uint32_t kShaIn = 0x3100U;
    constexpr std::uint32_t kShaOut = 0x3120U;
    auto readDigestText = [&memory]() {
        static const char kHex[] = "0123456789ABCDEF";
        std::string text;
        for (std::uint32_t i = 0; i < 20; ++i) {
            const std::uint8_t byte = guestRead8(memory, kShaOut + i);
            text.push_back(kHex[byte >> 4]);
            text.push_back(kHex[byte & 0x0F]);
        }
        return text;
    };
    memory.write(kShaIn, std::span<const std::byte>(bytesOfString("abc").data(), 3));
    setArgs({kShaCtx});
    auto result = hle.dispatch(kOrdinalXcSHAInit);
    CHECK(result.exit == ExitReason::None);
    setArgs({kShaCtx, kShaIn, 3U});
    result = hle.dispatch(kOrdinalXcSHAUpdate);
    CHECK(result.exit == ExitReason::None);
    setArgs({kShaCtx, kShaOut});
    result = hle.dispatch(kOrdinalXcSHAFinal);
    CHECK(result.exit == ExitReason::None);
    CHECK(readDigestText() == "A9993E364706816ABA3E25717850C26C9CD0D89D");
    // Split update ("a" + "bc") yields the same digest.
    setArgs({kShaCtx});
    (void)hle.dispatch(kOrdinalXcSHAInit);
    setArgs({kShaCtx, kShaIn, 1U});
    (void)hle.dispatch(kOrdinalXcSHAUpdate);
    setArgs({kShaCtx, kShaIn + 1U, 2U});
    (void)hle.dispatch(kOrdinalXcSHAUpdate);
    setArgs({kShaCtx, kShaOut});
    (void)hle.dispatch(kOrdinalXcSHAFinal);
    CHECK(readDigestText() == "A9993E364706816ABA3E25717850C26C9CD0D89D");

    // --- ExQueryNonVolatileSetting: 256-byte EEPROM block -----------------
    setArgs({0xFFFFU, 0x3200U, 0x3300U, 256U, 0x3204U});
    result = hle.dispatch(kOrdinalExQueryNonVolatileSetting);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    CHECK(cpu.esp == kFrameBase + 24U);
    CHECK(guestRead32(memory, 0x3200U) == 3U);    // REG_BINARY
    CHECK(guestRead32(memory, 0x3204U) == 256U);
    CHECK(guestRead32(memory, 0x3300U) == 0U);    // deterministic zero block
    setArgs({0x0007U, 0x3200U, 0x3300U, 256U, 0x3204U});
    result = hle.dispatch(kOrdinalExQueryNonVolatileSetting);
    CHECK(cpu.eax == 0xC0000034U);                // STATUS_OBJECT_NAME_NOT_FOUND

    // --- NtOpenSymbolicLinkObject: \??\T: exists, \??\Q: does not ---------
    CHECK(putGuest32(memory, 0x3400U, 0U));       // RootDirectory
    CHECK(putGuest32(memory, 0x3404U, 0x3420U));  // ObjectName -> ANSI_STRING
    CHECK(putGuest32(memory, 0x3408U, 0x40U));    // OBJ_CASE_INSENSITIVE
    CHECK(putGuest32(memory, 0x3424U, 0x3440U));  // ANSI_STRING.Buffer
    memory.write(0x3440U, std::span<const std::byte>(bytesOfString("\\??\\T:").data(), 6));
    memory.write(0x3420U, std::span<const std::byte>({std::byte{6}, std::byte{0}, std::byte{7}, std::byte{0}}));
    const std::size_t allocBefore = hle.activeAllocations();
    setArgs({0x3460U, 0x3400U});
    result = hle.dispatch(kOrdinalNtOpenSymbolicLinkObject);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    const std::uint32_t symHandle = guestRead32(memory, 0x3460U);
    CHECK(symHandle >= 0x20000U && symHandle < kTrampolineBase);
    CHECK(hle.activeAllocations() == allocBefore + 1U);
    setArgs({symHandle});
    result = hle.dispatch(kOrdinalNtClose);
    CHECK(cpu.eax == 0U);
    CHECK(hle.activeAllocations() == allocBefore);
    memory.write(0x3440U, std::span<const std::byte>(bytesOfString("\\??\\Q:").data(), 6));
    setArgs({0x3460U, 0x3400U});
    result = hle.dispatch(kOrdinalNtOpenSymbolicLinkObject);
    CHECK(cpu.eax == 0xC0000034U);                // STATUS_OBJECT_NAME_NOT_FOUND
    // "D:" exists only when a disc image is mounted (none in this unit test).
    memory.write(0x3440U, std::span<const std::byte>(bytesOfString("\\??\\D:").data(), 6));
    setArgs({0x3460U, 0x3400U});
    result = hle.dispatch(kOrdinalNtOpenSymbolicLinkObject);
    CHECK(cpu.eax == 0xC0000034U);

    // --- AvSendTVEncoderOption / AvSetDisplayMode -------------------------
    setArgs({0xFD000000U, 6U, 0U, 0x3500U});
    result = hle.dispatch(kOrdinalAvSendTVEncoderOption);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    CHECK(guestRead32(memory, 0x3500U) == 0x00400101U);  // AV_PACK_STANDARD|NTSCM|60Hz
    CHECK(!hle.displayModeConfigured());
    setArgs({0xFD000000U, 0U, 0x04010101U, 0x12U, 2560U, 0x00052000U});
    result = hle.dispatch(kOrdinalAvSetDisplayMode);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);                         // Step 0 = mode complete
    CHECK(hle.displayModeConfigured());
    CHECK(hle.displayFbAddress() == 0x00052000U);
    CHECK(hle.displayPitch() == 2560U);
    CHECK(hle.displayFormat() == 0x12U);
    CHECK(hle.displayModeWord() == 0x04010101U);

    // --- KeGetCurrentThread / InterlockedExchange / critical sections -----
    setArgs({});
    result = hle.dispatch(kOrdinalKeGetCurrentThread);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == kTebBase + kTebThreadObjectOffset);
    putGuest32(memory, 0x3600U, 0x1234U);
    cpu.ecx = 0x3600U;
    cpu.edx = 0x5678U;
    setArgs({});
    result = hle.dispatch(kOrdinalInterlockedExchange);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0x1234U);
    CHECK(guestRead32(memory, 0x3600U) == 0x5678U);
    CHECK(cpu.esp == kFrameBase + 4U);            // fastcall: 0 stack bytes
    CHECK(putGuest32(memory, 0x3610U, 0xFFFFFFFFU));
    setArgs({0x3610U});
    result = hle.dispatch(kOrdinalRtlInitializeCriticalSection);
    CHECK(result.exit == ExitReason::None);
    CHECK(guestRead32(memory, 0x3610U) == 0U);
    CHECK(guestRead32(memory, 0x3610U + 20U) == 0U);
    setArgs({0x3610U});
    result = hle.dispatch(kOrdinalRtlTryEnterCriticalSection);
    CHECK(cpu.eax == 1U);
    setArgs({0xC0000034U});
    result = hle.dispatch(kOrdinalRtlNtStatusToDosError);
    CHECK(cpu.eax == 2U);
    setArgs({0x00000000U});
    result = hle.dispatch(kOrdinalRtlNtStatusToDosError);
    CHECK(cpu.eax == 0U);

    // --- Console stdout (NtWriteFile handle 1) ----------------------------
    const std::string consoleText = "Hi console\n";
    memory.write(0x3700U, std::span<const std::byte>(
        reinterpret_cast<const std::byte*>(consoleText.data()), consoleText.size()));
    setArgs({1U, 0U, 0U, 0U, 0x3740U, 0x3700U, static_cast<std::uint32_t>(consoleText.size()), 0U});
    result = hle.dispatch(kOrdinalNtWriteFile);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    CHECK(guestRead32(memory, 0x3740U + 4U) == consoleText.size());
    CHECK(containsLog("Hi console"));

    // --- Ordinals added in phase 13 are reported as implemented -----------
    for (std::uint32_t ordinal : {kOrdinalNtCreateMutant, kOrdinalNtReleaseMutant,
                                  kOrdinalXcSHAInit, kOrdinalXcSHAUpdate, kOrdinalXcSHAFinal,
                                  kOrdinalExQueryNonVolatileSetting, kOrdinalNtOpenSymbolicLinkObject,
                                  kOrdinalAvSetDisplayMode, kOrdinalAvSendTVEncoderOption,
                                  kOrdinalKeGetCurrentThread, kOrdinalInterlockedExchange,
                                  kOrdinalRtlInitializeCriticalSection, kOrdinalRtlEnterCriticalSection,
                                  kOrdinalRtlLeaveCriticalSection, kOrdinalRtlTryEnterCriticalSection,
                                  kOrdinalRtlNtStatusToDosError, kOrdinalNtWaitForSingleObject,
                                  kOrdinalNtYieldExecution, kOrdinalNtCreateEvent, kOrdinalNtSetEvent,
                                  kOrdinalNtClearEvent, kOrdinalNtPulseEvent}) {
        CHECK(KernelHle::isImplementedOrdinal(ordinal));
    }
    CHECK(kOrdinalNtCreateMutant == 192U && kOrdinalXcSHAInit == 335U &&
          kOrdinalXcSHAUpdate == 336U && kOrdinalXcSHAFinal == 337U &&
          kOrdinalExQueryNonVolatileSetting == 24U && kOrdinalNtOpenSymbolicLinkObject == 203U &&
          kOrdinalAvSetDisplayMode == 3U && kOrdinalAvSendTVEncoderOption == 2U &&
          kOrdinalKeGetCurrentThread == 104U && kOrdinalInterlockedExchange == 54U &&
          kOrdinalNtWaitForSingleObject == 233U && kOrdinalNtWriteFile == 236U);
}

void testPhase13CompiledCDemo() {
#ifdef CAIRN_TEST_FIXTURE_DIR
    const std::filesystem::path fixtureDir = CAIRN_TEST_FIXTURE_DIR;
#else
    const std::filesystem::path fixtureDir = std::filesystem::path(__FILE__).parent_path() / "fixtures";
#endif
    const std::filesystem::path path = fixtureDir / "CAIRNX-C-Homebrew-Demo.xbe";
    std::ifstream input(path, std::ios::binary);
    std::vector<std::byte> xbe;
    if (input) {
        input.seekg(0, std::ios::end);
        const std::streamoff size = input.tellg();
        if (size > 0 && size <= 1024 * 1024) {
            input.seekg(0, std::ios::beg);
            xbe.resize(static_cast<std::size_t>(size));
            input.read(reinterpret_cast<char*>(xbe.data()), size);
        }
    }
    CHECK(xbe.size() == 6656U);
    if (xbe.empty()) {
        return;
    }
    const std::string name = "CAIRNX-C-Homebrew-Demo.xbe";
    const GuestSnapshot on = runGuestSnapshot(xbe, true, name);
    const GuestSnapshot off = runGuestSnapshot(xbe, false, name);
    checkSnapshotEquivalence(on, off, "C-Homebrew-Demo");
    CHECK(on.halted);
    CHECK(on.exitReason == "halted");
    CHECK(on.steps == 286U);
    CHECK(on.perf.cacheHits > 0U);
    CHECK(on.perf.cachedBlocks > 0U);
    CHECK(off.perf.cacheHits == 0U);
    CHECK(snapshotLogContains(on, "C demo: compiler=clang mainSum=2842719179 flags=0 gpu=A1 mcp=B1 imageLen=29"));
    CHECK(snapshotLogContains(on, "C demo: image=D:\\CAIRNX-C-Homebrew-Demo.xbe"));
    CHECK(snapshotLogContains(on, "C demo: createThread status=0 handle=000241C0 tid=264"));
    CHECK(snapshotLogContains(on, "C demo worker: kthread=00024000 sum=3063019092"));
    CHECK(snapshotLogContains(on, "C demo: wait status=0 workerMagic=574F524B workerSum=3063019092"));
    CHECK(snapshotLogContains(on, "C demo: done OK"));
    CHECK(snapshotLogContains(on, "[HLE] HalReturnToFirmware(routine=0)"));
}


// ---------------------------------------------------------------------------
// Phase 14: real nxdk/pbkit triangle — VP interpreter, NV097 array draws,
// PFIFO DMA pusher, FIRE_INTERRUPT trap and new kernel ordinals.
// ---------------------------------------------------------------------------

void testPhase14VertexProgramAndDrawArrays() {
    // Compiled nxdk triangle vertex shader (8 instructions, 4 dwords each):
    //   R0 = v0.y*c97 + v0.x*c96 + v0.z*c98 + v0 + c99 ; R1.x = 1/R0.w
    //   o0.yzw = R0 * R1.xxxx ; o3 = v3 ; o0.w = 1
    static constexpr std::array<std::array<std::uint32_t, 4>, 8> kProgram = {{
        {0x00000000U, 0x004C2055U, 0x0836186CU, 0x2F0007F8U},
        {0x00000000U, 0x008C0000U, 0x0836186CU, 0x1F0007F8U},
        {0x00000000U, 0x008C40AAU, 0x0836186CU, 0x1F0007F8U},
        {0x00000000U, 0x006C601BU, 0x0436106CU, 0x3F0007F8U},
        {0x00000000U, 0x0400001BU, 0x08361300U, 0x101807F8U},
        {0x00000000U, 0x0040001BU, 0x0400286CU, 0x2070E800U},
        {0x00000000U, 0x0020061BU, 0x0836106CU, 0x2070F818U},
        {0x00000000U, 0x0020001BU, 0x0436106CU, 0x20701801U},
    }};
    auto fbits = [](float v) { return std::bit_cast<std::uint32_t>(v); };

    GuestMemory memory(kGuestRamSize);
    Nv2aPgraph pgraph(static_cast<std::size_t>(kGuestRamSize));

    // Program upload: execution mode PROGRAM, cursor 0, 4 dwords per instruction.
    pgraph.processMethod(kNv097SetTransformExecutionMode, kNv097TransformExecModeProgram, memory);
    pgraph.processMethod(kNv097SetTransformProgramCxtWriteEn, 0U, memory);
    pgraph.processMethod(kNv097SetTransformProgramStart, 0U, memory);
    pgraph.processMethod(kNv097SetTransformProgramLoad, 0U, memory);
    for (const auto& insn : kProgram) {
        for (std::uint32_t w = 0; w < 4U; ++w) {
            pgraph.processMethod(kNv097SetTransformProgram + w * 4U, insn[w], memory);
        }
    }
    CHECK(pgraph.transformProgramLength() == 8U);
    CHECK(pgraph.transformExecutionMode() == kNv097TransformExecModeProgram);

    // Viewport matrix at C96..C99 (16 consecutive method words).
    const float matrix[4][4] = {{320.0F, 0.0F, 0.0F, 0.0F},
                                {0.0F, -240.0F, 0.0F, 0.0F},
                                {0.0F, 0.0F, 65536.0F, 0.0F},
                                {320.0F, 240.0F, 0.0F, 1.0F}};
    pgraph.processMethod(kNv097SetTransformConstantLoad, 96U, memory);
    for (std::uint32_t i = 0; i < 4U; ++i) {
        for (std::uint32_t c = 0; c < 4U; ++c) {
            pgraph.processMethod(kNv097SetTransformConstant + (i * 4U + c) * 4U,
                                 fbits(matrix[i][c]), memory);
        }
    }
    CHECK(pgraph.transformConstants()[96][0] == fbits(320.0F));
    CHECK(pgraph.transformConstants()[97][1] == fbits(-240.0F));
    CHECK(pgraph.transformConstants()[98][2] == fbits(65536.0F));
    CHECK(pgraph.transformConstants()[99][0] == fbits(320.0F));
    CHECK(pgraph.transformConstants()[99][3] == fbits(1.0F));

    // Nine ColoredVertex entries {pos[3], color[3]} packed in 24 bytes.
    struct ColoredVertex {
        float pos[3];
        float color[3];
    };
    static constexpr ColoredVertex kVerts[9] = {
        {{-1.0F, -1.0F, 1.0F}, {0.1F, 0.1F, 0.6F}}, {{-1.0F, 1.0F, 1.0F}, {0.0F, 0.0F, 0.0F}},
        {{1.0F, 1.0F, 1.0F}, {0.0F, 0.0F, 0.0F}},   {{-1.0F, -1.0F, 1.0F}, {0.1F, 0.1F, 0.6F}},
        {{1.0F, 1.0F, 1.0F}, {0.0F, 0.0F, 0.0F}},   {{1.0F, -1.0F, 1.0F}, {0.1F, 0.1F, 0.6F}},
        {{-1.0F, -1.0F, 1.0F}, {1.0F, 0.0F, 0.0F}}, {{0.0F, 1.0F, 1.0F}, {0.0F, 1.0F, 0.0F}},
        {{1.0F, -1.0F, 1.0F}, {0.0F, 0.0F, 1.0F}},
    };
    const std::uint32_t kVertexBase = 0x000D7000U;
    for (std::size_t i = 0; i < 9U; ++i) {
        std::array<std::uint32_t, 6> words{};
        for (int k = 0; k < 3; ++k) words[k] = fbits(kVerts[i].pos[k]);
        for (int k = 0; k < 3; ++k) words[3 + k] = fbits(kVerts[i].color[k]);
        for (std::size_t k = 0; k < words.size(); ++k) {
            CHECK(putGuest32(memory, kVertexBase + static_cast<std::uint32_t>(i * 24U + k * 4U),
                             words[k]));
        }
    }
    // Attribute 0 = position (F, 3, stride 24), attribute 3 = diffuse (F, 3, 24).
    const std::uint32_t kFormatF3Stride24 = kNv097VertexArrayFormatTypeF |
                                            (3U << kNv097VertexArrayFormatSizeShift) |
                                            (24U << kNv097VertexArrayFormatStrideShift);
    pgraph.processMethod(kNv097SetVertexDataArrayFormat + 0U * 4U, kFormatF3Stride24, memory);
    pgraph.processMethod(kNv097SetVertexDataArrayOffset + 0U * 4U, kVertexBase, memory);
    pgraph.processMethod(kNv097SetVertexDataArrayFormat + 3U * 4U, kFormatF3Stride24, memory);
    pgraph.processMethod(kNv097SetVertexDataArrayOffset + 3U * 4U, kVertexBase + 12U, memory);

    // Direct fetch + VP execution matches the reference nv2a_vsh_cpu output.
    float in[16][4];
    float out[13][4];
    CHECK(pgraph.fetchVertexArray(6U, memory, in));
    CHECK(in[0][0] == -1.0F && in[0][1] == -1.0F && in[0][2] == 1.0F && in[0][3] == 1.0F);
    CHECK(in[3][0] == 1.0F && in[3][1] == 0.0F && in[3][2] == 0.0F && in[3][3] == 1.0F);
    CHECK(pgraph.runTransformProgram(in, out));
    CHECK(std::fabs(out[0][0] - 0.0F) < 1e-3F);
    CHECK(std::fabs(out[0][1] - 480.0F) < 1e-2F);
    CHECK(std::fabs(out[0][2] - 65536.0F) < 1e-1F);
    CHECK(out[0][3] == 1.0F);
    CHECK(out[3][0] == 1.0F && out[3][1] == 0.0F && out[3][2] == 0.0F && out[3][3] == 1.0F);
    CHECK(pgraph.fetchVertexArray(7U, memory, in));
    CHECK(pgraph.runTransformProgram(in, out));
    CHECK(std::fabs(out[0][0] - 320.0F) < 1e-2F);
    CHECK(std::fabs(out[0][1] - 0.0F) < 1e-3F);
    CHECK(out[3][1] == 1.0F);
    CHECK(pgraph.fetchVertexArray(2U, memory, in));
    CHECK(pgraph.runTransformProgram(in, out));
    CHECK(std::fabs(out[0][0] - 640.0F) < 1e-2F);
    CHECK(std::fabs(out[0][1] - 0.0F) < 1e-3F);

    // Guest render target via the DMA color context base (base | 3 low flags).
    pgraph.processMethod(kNv097SetSurfaceFormat, 0x00000128U, memory);
    pgraph.processMethod(kNv097SetSurfacePitch, 0x00000A00U | (0x00000A00U << 16), memory);
    pgraph.setColorDmaContext(0x000110D0U, 0x00204003U);
    CHECK(pgraph.colorDmaBase() == 0x00204000U);
    CHECK(pgraph.guestColorSurfaceOffset() == 0x00204000U);
    pgraph.processMethod(kNv097SetColorClearValue, 0x00000000U, memory);
    pgraph.processMethod(kNv097SetZStencilClearValue, 0xFFFFFF00U, memory);
    pgraph.processMethod(kNv097SetClearRectHorizontal, 0U | (639U << 16), memory);
    pgraph.processMethod(kNv097SetClearRectVertical, 0U | (479U << 16), memory);
    pgraph.processMethod(kNv097ClearSurface, kNv097ClearSurfaceR | kNv097ClearSurfaceG |
                                                 kNv097ClearSurfaceB | kNv097ClearSurfaceZ, memory);
    CHECK(pgraph.guestSurfaceActive());
    CHECK(pgraph.stats().guestClears == 1U);
    CHECK(guestRead32(memory, 0x00204000U) == 0xFF000000U);
    CHECK(guestRead32(memory, 0x00204000U + 479U * 2560U + 639U * 4U) == 0xFF000000U);

    // Sample state: depth test LEQUAL + depth write, back-face culling (CW front).
    pgraph.processMethod(kNv097SetDepthTestEnable, 1U, memory);
    pgraph.processMethod(kNv097SetDepthFunc, 0x0203U, memory);
    pgraph.processMethod(kNv097SetDepthMask, 1U, memory);
    pgraph.processMethod(kNv097SetCullFaceEnable, 1U, memory);
    pgraph.processMethod(kNv097SetCullFace, 0x0405U, memory);   // GL_BACK
    pgraph.processMethod(kNv097SetFrontFace, 0x0900U, memory);  // GL_CW
    const std::uint64_t vshBefore = pgraph.stats().vshExecutions;
    const std::uint64_t fetchBefore = pgraph.stats().vertexFetches;
    pgraph.processMethod(kNv097SetBeginEnd, 5U, memory);        // TRIANGLES
    pgraph.processMethod(kNv097DrawArrays, (8U << 24) | 0U, memory);  // count-1=8, start=0
    pgraph.processMethod(kNv097SetBeginEnd, 0U, memory);
    CHECK(pgraph.stats().drawArraysCalls == 1U);
    CHECK(pgraph.stats().vshExecutions - vshBefore == 9U);
    CHECK(pgraph.stats().vertexFetches - fetchBefore == 9U);
    CHECK(pgraph.stats().triangles == 3U);
    CHECK(pgraph.stats().guestPixelsWritten > 100000U);

    auto guestPixel = [&memory](std::uint32_t x, std::uint32_t y) {
        return guestRead32(memory, 0x00204000U + y * 2560U + x * 4U);
    };
    // Foreground triangle corners: red bottom-left, green top, blue bottom-right.
    const std::uint32_t bl = guestPixel(20U, 470U);
    CHECK((bl >> 24) == 0xFFU);
    CHECK(((bl >> 16) & 0xFFU) >= 235U && ((bl >> 8) & 0xFFU) <= 16U && (bl & 0xFFU) <= 16U);
    const std::uint32_t top = guestPixel(320U, 20U);
    CHECK(((top >> 8) & 0xFFU) >= 225U && ((top >> 16) & 0xFFU) <= 20U && (top & 0xFFU) <= 20U);
    const std::uint32_t br = guestPixel(620U, 470U);
    CHECK((br & 0xFFU) >= 225U && ((br >> 16) & 0xFFU) <= 20U && ((br >> 8) & 0xFFU) <= 20U);
    // Background triangle gradient: dark blue near (60,300).
    const std::uint32_t bg = guestPixel(60U, 300U);
    CHECK(((bg >> 16) & 0xFFU) <= 40U && ((bg >> 8) & 0xFFU) <= 40U && (bg & 0xFFU) >= 60U);
    // Centre is a mix of all three vertex colours.
    const std::uint32_t mid = guestPixel(320U, 380U);
    CHECK(((mid >> 16) & 0xFFU) >= 60U && ((mid >> 8) & 0xFFU) >= 30U && (mid & 0xFFU) >= 60U);

    // Back-face cull: reversing the front face turns the same triangles away.
    pgraph.setColorDmaContext(0x000110D0U, 0x00206003U);
    pgraph.processMethod(kNv097SetFrontFace, 0x0901U, memory);  // GL_CCW -> now back-facing
    const std::uint64_t before = pgraph.stats().triangles;
    pgraph.processMethod(kNv097SetBeginEnd, 5U, memory);
    pgraph.processMethod(kNv097DrawArrays, (8U << 24) | 0U, memory);
    pgraph.processMethod(kNv097SetBeginEnd, 0U, memory);
    CHECK(pgraph.stats().triangles == before);

    // A transform program without a FINAL instruction reports failure.
    Nv2aPgraph emptyPgraph(static_cast<std::size_t>(kGuestRamSize));
    CHECK(!emptyPgraph.runTransformProgram(in, out));
    CHECK(out[0][0] == 0.0F && out[0][3] == 1.0F);
}

void testPhase14PfifoPusherAndFireInterrupt() {
    GuestMemory memory(kGuestRamSize);
    Nv2a2D nv2a(static_cast<std::size_t>(kGuestRamSize));
    Nv2aPgraph pgraph(static_cast<std::size_t>(kGuestRamSize));
    memory.attachNv2a(&nv2a);
    nv2a.attachPgraph(&pgraph);
    nv2a.reset();
    pgraph.reset();

    // RAMHT at PRAMIN 0x10000: handle 0x14 -> PGRAPH context instance 0x1100.
    nv2a.praminWrite32(0x10000U, 0x00000014U);
    nv2a.praminWrite32(0x10004U, 0x80000000U | (1U << 16) | 0x0110U);
    CHECK(putGuest32(memory, 0xFD000000U + kNv2aOffPfifoRamht, 0x100U));
    // Channel 0 DMA context at PRAMIN 0x2000: full 64 MiB linear buffer.
    nv2a.praminWrite32(0x2000U, 0x00030000U);
    nv2a.praminWrite32(0x2004U, 0x03FFAFFFU);
    nv2a.praminWrite32(0x2008U, 0x00000000U);
    CHECK(putGuest32(memory, 0xFD000000U + kNv2aOffPfifoC1DmaInstance, 0x200U));
    CHECK(putGuest32(memory, 0xFD000000U + kNv2aOffPfifoC1Push0, 1U));
    CHECK(putGuest32(memory, 0xFD000000U + kNv2aOffPfifoC1DmaPush, 1U));
    CHECK(putGuest32(memory, 0xFD000000U + kNv2aOffPfifoMode, 1U));
    CHECK(putGuest32(memory, 0xFD400720U, 1U));  // PGRAPH FIFO access enable

    // Pushbuffer: SET_ZSTENCIL_CLEAR_VALUE 0x11111111, FIRE_INTERRUPT 0xBAA,
    // SET_ZSTENCIL_CLEAR_VALUE 0x22222222.
    CHECK(putGuest32(memory, 0x00U, (1U << 18) | kNv097SetZStencilClearValue));
    CHECK(putGuest32(memory, 0x04U, 0x11111111U));
    CHECK(putGuest32(memory, 0x08U, (1U << 18) | kNv097NoOperation));
    CHECK(putGuest32(memory, 0x0CU, 0x00000BAAU));
    CHECK(putGuest32(memory, 0x10U, (1U << 18) | kNv097SetZStencilClearValue));
    CHECK(putGuest32(memory, 0x14U, 0x22222222U));

    // Writing USER channel-0 DMA_PUT runs the pusher until FIRE_INTERRUPT traps.
    CHECK(putGuest32(memory, 0xFD000000U + kNv2aOffUser + kNv2aUserDmaPut, 0x18U));
    CHECK(nv2a.pfifoDmaGet() == 0x10U);  // stopped right after the trapping parameter
    CHECK(pgraph.parameterA() == 0x11111111U);
    CHECK(pgraph.stats().fireInterrupts == 1U);
    CHECK(pgraph.waitingForNop());
    CHECK(pgraph.dmaBlocked());
    CHECK(nv2a.dmaStalled());
    CHECK(pgraph.trappedAddress() == 0x0100U);
    CHECK(pgraph.trappedDataLow() == 0x00000BAAU);
    CHECK((pgraph.pgraphIntr() & kNv2aPgraphIntrError) != 0U);
    CHECK(nv2a.pmcIntr0() == 0U);  // not enabled yet
    // PGRAPH register window reads/writes via the emulated MMIO bus.
    CHECK(guestRead32(memory, 0xFD400704U) == 0x0100U);   // TRAPPED_ADDR
    CHECK(guestRead32(memory, 0xFD400708U) == 0x00000BAAU);  // TRAPPED_DATA_LOW
    CHECK(guestRead32(memory, 0xFD400720U) == 1U);        // FIFO access bit
    CHECK(putGuest32(memory, 0xFD400140U, 0xFFFFFFFFU));  // INTR_EN
    CHECK((nv2a.pmcIntr0() & 0x00001000U) != 0U);         // NV_PMC_INTR_0_PGRAPH
    CHECK(pgraph.pmcInterruptPending());
    // FIFO access disable also blocks the DMA pusher.
    CHECK(putGuest32(memory, 0xFD400720U, 0U));
    CHECK(pgraph.dmaBlocked());
    CHECK(putGuest32(memory, 0xFD400720U, 1U));
    // DPC clears the PGRAPH interrupt (ERROR bit) -> pusher resumes.
    CHECK(putGuest32(memory, 0xFD400100U, kNv2aPgraphIntrError));
    CHECK(!pgraph.waitingForNop());
    CHECK(!pgraph.dmaBlocked());
    CHECK(pgraph.pgraphIntr() == 0U);
    CHECK(nv2a.pmcIntr0() == 0U);
    CHECK(pgraph.parameterA() == 0x22222222U);
    CHECK(nv2a.pfifoDmaGet() == 0x18U);
    CHECK(nv2a.dmaPushBufferWords() == 6U);
    CHECK(nv2a.dmaErrors() == 0U);

    // NOP parameter 0 is not a trap: FIRE_INTERRUPT 0 does nothing.
    CHECK(putGuest32(memory, 0x18U, (1U << 18) | kNv097NoOperation));
    CHECK(putGuest32(memory, 0x1CU, 0U));
    CHECK(putGuest32(memory, 0xFD000000U + kNv2aOffUser + kNv2aUserDmaPut, 0x20U));
    CHECK(!pgraph.waitingForNop());
    CHECK(pgraph.stats().fireInterrupts == 1U);
    CHECK(nv2a.pfifoDmaGet() == 0x20U);
}

void testPhase14SseConversions() {
    // CVTSI2SS xmm3, edx must read EDX (the r/m field), not EBX (the reg field):
    // the nxdk triangle matrix computes width/2.0f this way.
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        state.edx = 640U;
        state.ecx = 0x00014008U;
        state.ebx = 0x000000D8U;
        CodeBuilder b;
        b.emitBytes({0xF3, 0x0F, 0x2A, 0xDA});              // cvtsi2ss xmm3, edx
        b.emitBytes({0xF3, 0x0F, 0x11, 0x1D}); b.emit32(0x3000U);  // movss [0x3000], xmm3
        b.emitBytes({0xC7, 0x05}); b.emit32(0x4000U); b.emit32(0xFFFFFFF9U);  // mov dword [0x4000], -7
        b.emitBytes({0xF3, 0x0F, 0x2A, 0x0D}); b.emit32(0x4000U);  // cvtsi2ss xmm1, [0x4000]
        b.emitBytes({0xF3, 0x0F, 0x11, 0x0D}); b.emit32(0x3004U);  // movss [0x3004], xmm1
        b.emitBytes({0xC7, 0x05}); b.emit32(0x4004U); b.emit32(0x4079999AU);  // 3.9f
        b.emitBytes({0xF3, 0x0F, 0x10, 0x05}); b.emit32(0x4004U);  // movss xmm0, [3.9f]
        b.emitBytes({0xF3, 0x0F, 0x2C, 0xC0});              // cvttss2si eax, xmm0 -> 3
        emitStoreAbs(b, 0, 0x3008U);
        b.emitBytes({0xF3, 0x0F, 0x2D, 0xC8});              // cvtss2si ecx, xmm0 -> 4
        emitStoreAbs(b, 1, 0x300CU);
        b.emitBytes({0xF4});
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(guestRead32(memory, 0x3000U) == 0x44200000U);  // 640.0f (read from EDX)
        CHECK(guestRead32(memory, 0x3004U) == 0xC0E00000U);  // -7.0f
        CHECK(guestRead32(memory, 0x3008U) == 3U);
        CHECK(guestRead32(memory, 0x300CU) == 4U);
    }
    // UCOMISS flags, MINSS/MAXSS, SQRTSS, RCPSS, SHUFPS, UNPCKLPS.
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        putGuest32(memory, 0x4000U, 0x40400000U);  // 3.0f
        putGuest32(memory, 0x4004U, 0x40000000U);  // 2.0f
        putGuest32(memory, 0x4008U, 0x40800000U);  // 4.0f
        CodeBuilder b;
        b.emitBytes({0x0F, 0x10, 0x05}); b.emit32(0x4000U);        // movups xmm0, [3, ...]
        b.emitBytes({0x0F, 0x10, 0x0D}); b.emit32(0x4004U);        // movups xmm1, [2, ...]
        b.emitBytes({0xF3, 0x0F, 0x5D, 0xC1});              // minss xmm0, xmm1 -> 2.0
        b.emitBytes({0xF3, 0x0F, 0x11, 0x05}); b.emit32(0x3000U);
        b.emitBytes({0xF3, 0x0F, 0x10, 0x05}); b.emit32(0x4008U);  // movss xmm0, [4.0]
        b.emitBytes({0xF3, 0x0F, 0x51, 0xC0});              // sqrtss xmm0, xmm0 -> 2.0
        b.emitBytes({0xF3, 0x0F, 0x11, 0x05}); b.emit32(0x3004U);
        b.emitBytes({0xF3, 0x0F, 0x53, 0xC8});              // rcpss xmm1, xmm0 -> 0.5
        b.emitBytes({0xF3, 0x0F, 0x11, 0x0D}); b.emit32(0x3008U);
        b.emitBytes({0xF3, 0x0F, 0x5F, 0xC8});              // maxss xmm1, xmm0 -> 2.0
        b.emitBytes({0xF3, 0x0F, 0x11, 0x0D}); b.emit32(0x300CU);
        b.emitBytes({0x0F, 0x2E, 0xC1});                    // ucomiss xmm0, xmm1 (2.0 vs 2.0)
        b.emitBytes({0xF4});
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        CHECK(guestRead32(memory, 0x3000U) == 0x40000000U);  // 2.0f
        CHECK(guestRead32(memory, 0x3004U) == 0x40000000U);  // 2.0f
        CHECK(guestRead32(memory, 0x3008U) == 0x3F000000U);  // 0.5f
        CHECK(guestRead32(memory, 0x300CU) == 0x40000000U);  // 2.0f
        CHECK((state.eflags & 0x40U) != 0U);                // ZF set (equal)
        CHECK((state.eflags & 0x01U) == 0U);                // CF clear
    }
    // SHUFPS imm8 lane selection and UNPCKLPS.
    {
        GuestMemory memory;
        CpuState state = makeDirectState();
        putGuest32(memory, 0x4000U, std::bit_cast<std::uint32_t>(1.0F));
        putGuest32(memory, 0x4004U, std::bit_cast<std::uint32_t>(2.0F));
        putGuest32(memory, 0x4008U, std::bit_cast<std::uint32_t>(3.0F));
        putGuest32(memory, 0x400CU, std::bit_cast<std::uint32_t>(4.0F));
        putGuest32(memory, 0x4010U, std::bit_cast<std::uint32_t>(5.0F));
        putGuest32(memory, 0x4014U, std::bit_cast<std::uint32_t>(6.0F));
        putGuest32(memory, 0x4018U, std::bit_cast<std::uint32_t>(7.0F));
        putGuest32(memory, 0x401CU, std::bit_cast<std::uint32_t>(8.0F));
        CodeBuilder b;
        b.emitBytes({0x0F, 0x10, 0x05}); b.emit32(0x4000U);        // movups xmm0, [1,2,3,4]
        b.emitBytes({0x0F, 0x10, 0x0D}); b.emit32(0x4010U);        // movups xmm1, [5,6,7,8]
        b.emitBytes({0x0F, 0xC6, 0xC1, 0xE4});              // shufps xmm0, xmm1, 0xE4
        b.emitBytes({0x0F, 0x11, 0x05}); b.emit32(0x3000U);        // movups [0x3000], xmm0
        b.emitBytes({0xF4});
        CHECK(loadDirectCode(memory, b.bytes));
        std::string error;
        CHECK(runDirect(memory, state, error));
        CHECK(error.empty());
        // imm 0xE4 = 11 10 01 00: lanes 0,1 <- xmm0[0],xmm0[1]; 2,3 <- xmm1[2],xmm1[3].
        CHECK(guestRead32(memory, 0x3000U) == std::bit_cast<std::uint32_t>(1.0F));
        CHECK(guestRead32(memory, 0x3004U) == std::bit_cast<std::uint32_t>(2.0F));
        CHECK(guestRead32(memory, 0x3008U) == std::bit_cast<std::uint32_t>(7.0F));
        CHECK(guestRead32(memory, 0x300CU) == std::bit_cast<std::uint32_t>(8.0F));
    }
}

void testPhase14KernelGpuOrdinals() {
    GuestMemory memory;
    CpuState cpu;
    KernelHle hle(memory, cpu, 0x20000U, kTrampolineBase, 256);
    constexpr std::uint32_t kFrameBase = 0x03FFFF00U;
    auto setArgs = [&cpu, &memory](std::initializer_list<std::uint32_t> args) {
        cpu.esp = kFrameBase;
        putGuest32(memory, cpu.esp, 0x00001000U);
        std::size_t index = 0;
        for (std::uint32_t value : args) {
            putGuest32(memory, cpu.esp + 4U + static_cast<std::uint32_t>(index) * 4U, value);
            ++index;
        }
    };
    // MmClaimGpuInstanceMemory: returns 0x83FF0000 and PRAMIN base 0x10000.
    setArgs({0xFFFFFFFFU, 0x3800U});
    KernelHle::DispatchResult result = hle.dispatch(kOrdinalMmClaimGpuInstanceMemory);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0x83FF0000U);
    CHECK(guestRead32(memory, 0x3800U) == 0x00010000U);
    // HalReadWritePCISpace: CPU clock config 0x6C -> 0x0801 (733 MHz), writes ignored.
    setArgs({0U, 0x60U, 0x6CU, 0x3804U, 4U, 0U});
    result = hle.dispatch(kOrdinalHalReadWritePCISpace);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    CHECK(guestRead32(memory, 0x3804U) == 0x00000801U);
    setArgs({0U, 0x60U, 0x6CU, 0x3804U, 4U, 1U});
    result = hle.dispatch(kOrdinalHalReadWritePCISpace);
    CHECK(result.exit == ExitReason::None);
    CHECK(guestRead32(memory, 0x3804U) == 0x00000801U);
    // HalRegisterShutdownNotification: success stub.
    setArgs({0x3808U, 1U});
    result = hle.dispatch(kOrdinalHalRegisterShutdownNotification);
    CHECK(result.exit == ExitReason::None);
    CHECK(cpu.eax == 0U);
    bool sawShutdown = false;
    for (const auto& line : hle.logs()) {
        if (line.find("HalRegisterShutdownNotification") != std::string::npos) sawShutdown = true;
    }
    CHECK(sawShutdown);
    // MmAllocateContiguousMemoryEx now returns the 0x80000000 kernel VA alias.
    setArgs({4096U, 0x80000U, 0x300000U, 0x1000U, 0U});
    result = hle.dispatch(kOrdinalMmAllocateContiguousMemoryEx);
    CHECK(result.exit == ExitReason::None);
    const std::uint32_t va = cpu.eax;
    CHECK((va & 0x80000000U) != 0U);
    const std::uint32_t phys = va - 0x80000000U;
    CHECK(phys >= 0x80000U && phys + 4096U <= 0x300000U);
    CHECK((phys % 0x1000U) == 0U);
    // Query/free accept the VA alias.
    setArgs({va});
    result = hle.dispatch(kOrdinalMmQueryAllocationSize);
    CHECK(cpu.eax == 4096U);
    setArgs({va});
    result = hle.dispatch(kOrdinalMmFreeContiguousMemory);
    CHECK(result.exit == ExitReason::None);
    CHECK(hle.activeAllocations() == 0U);
}


// ---------------------------------------------------------------------------
// Phase 15: repeated-log throttling, log ring buffer and session log cap.
// ---------------------------------------------------------------------------
void testPhase15LogThrottleAndRing() {
    constexpr std::uint32_t kFrameBase = 0x03FFFF00U;

    // Ring semantics: the newest lines are kept, the oldest are evicted.
    {
        GuestMemory memory;
        CpuState cpu;
        KernelHle hle(memory, cpu, 0x20000U, kTrampolineBase, 4);
        for (std::uint32_t i = 0; i < 6U; ++i) {
            cpu.esp = kFrameBase;
            putGuest32(memory, cpu.esp, 0x1000U);              // return address
            putGuest32(memory, cpu.esp + 4U, 0x2000U + i);     // Object
            putGuest32(memory, cpu.esp + 8U, 0U);
            putGuest32(memory, cpu.esp + 12U, 0U);
            putGuest32(memory, cpu.esp + 16U, 0U);
            putGuest32(memory, cpu.esp + 20U, 0U);
            const KernelHle::DispatchResult r = hle.dispatch(kOrdinalKeWaitForSingleObject);
            CHECK(r.exit == ExitReason::None);
        }
        CHECK(hle.logs().size() == 4U);
        CHECK(hle.droppedLogs() == 2U);
        CHECK(hle.firstLogSequence() == 2U);
        CHECK(hle.nextLogSequence() == 6U);
        CHECK(hle.firstLogSequence() + hle.logs().size() == hle.nextLogSequence());
        CHECK(hle.logs()[0].find("0x00002002") != std::string::npos);
        CHECK(hle.logs()[3].find("0x00002005") != std::string::npos);
        CHECK(hle.logs()[0].find("0x00002001") == std::string::npos);
    }

    // DPC queue flood: first 3 verbatim, then one summary per 100 folded events.
    {
        GuestMemory memory;
        CpuState cpu;
        KernelHle hle(memory, cpu, 0x20000U, kTrampolineBase, 64);
        for (int i = 0; i < 250; ++i) {
            cpu.esp = kFrameBase;
            putGuest32(memory, cpu.esp, 0x1000U);
            putGuest32(memory, cpu.esp + 4U, 0x3000U);  // dpc
            putGuest32(memory, cpu.esp + 8U, 0U);
            putGuest32(memory, cpu.esp + 12U, 0U);
            const KernelHle::DispatchResult r = hle.dispatch(kOrdinalKeInsertQueueDpc);
            CHECK(r.exit == ExitReason::None);
        }
        CHECK(hle.repeatLogCount(KernelHle::RepeatLogKind::DpcQueued) == 250U);
        CHECK(hle.suppressedRepeatLogs() == 247U);
        CHECK(hle.repeatSummaryLines() == 2U);
        auto occurrences = [&hle](const std::string& needle) {
            std::size_t n = 0;
            for (const std::string& line : hle.logs()) {
                if (line.find(needle) != std::string::npos) {
                    ++n;
                }
            }
            return n;
        };
        CHECK(occurrences("[HLE] KeInsertQueueDpc(0x00003000) -> TRUE") == 3U);
        const std::string summary100 =
            "[HLE] GPU IRQ/DPC summary: isr=0 dpc=0 queued=100 pulse=0 waits=0";
        CHECK(occurrences(summary100) == 2U);
        // Flush emits the remaining 47-event summary exactly once.
        hle.flushRepeatLogSummary();
        CHECK(hle.repeatSummaryLines() == 3U);
        CHECK(occurrences("[HLE] GPU IRQ/DPC summary: isr=0 dpc=0 queued=47 pulse=0 waits=0") == 1U);
        const std::size_t linesAfterFlush = hle.logs().size();
        hle.flushRepeatLogSummary();
        CHECK(hle.logs().size() == linesAfterFlush);
    }

    // Mixed categories share one 100-event summary window.
    {
        GuestMemory memory;
        CpuState cpu;
        KernelHle hle(memory, cpu, 0x20000U, kTrampolineBase, 256);
        using K = KernelHle::RepeatLogKind;
        for (int i = 0; i < 3; ++i) {
            CHECK(hle.throttleRepeatLog(K::GpuIsr));
        }
        for (int i = 0; i < 50; ++i) {
            CHECK(!hle.throttleRepeatLog(K::GpuIsr));  // pending isr = 50
        }
        for (int i = 0; i < 30; ++i) {
            const bool verbatim = hle.throttleRepeatLog(K::GpuDpc);
            CHECK(verbatim == (i < 3));  // 3 verbatim + 27 pending
        }
        for (int i = 0; i < 4; ++i) {
            const bool verbatim = hle.throttleRepeatLog(K::EventPulse);
            CHECK(verbatim == (i < 3));  // 3 verbatim + 1 pending
        }
        for (int i = 0; i < 22; ++i) {
            const bool verbatim = hle.throttleRepeatLog(K::EventWaitIdle);
            CHECK(verbatim == (i < 3));  // 3 verbatim + 19 pending
        }
        for (int i = 0; i < 3; ++i) {
            CHECK(hle.throttleRepeatLog(K::DpcQueued));
        }
        CHECK(hle.repeatSummaryLines() == 0U);
        // pending = 50 + 27 + 1 + 19 = 97; three more ISRs cross 100.
        CHECK(!hle.throttleRepeatLog(K::GpuIsr));  // 98
        CHECK(!hle.throttleRepeatLog(K::GpuIsr));  // 99
        CHECK(!hle.throttleRepeatLog(K::GpuIsr));  // 100 -> summary
        CHECK(hle.repeatSummaryLines() == 1U);
        CHECK(hle.logs().back() ==
              "[HLE] GPU IRQ/DPC summary: isr=53 dpc=27 queued=0 pulse=1 waits=19");
        CHECK(!hle.throttleRepeatLog(K::GpuIsr));  // pending isr = 1
        hle.flushRepeatLogSummary();
        CHECK(hle.repeatSummaryLines() == 2U);
        CHECK(hle.logs().size() == 2U);  // direct throttle calls only emit summaries
        CHECK(hle.logs().back() ==
              "[HLE] GPU IRQ/DPC summary: isr=1 dpc=0 queued=0 pulse=0 waits=0");
        CHECK(hle.repeatLogCount(K::GpuIsr) == 57U);  // 3 + 50 + 3 + 1
        CHECK(hle.suppressedRepeatLogs() == (57U - 3U) + (30U - 3U) + (4U - 3U) + (22U - 3U));
    }

    // NtPulseEvent through the real dispatch path: first 3 verbatim, then folded.
    {
        GuestMemory memory;
        CpuState cpu;
        KernelHle hle(memory, cpu, 0x20000U, kTrampolineBase, 128);
        cpu.esp = kFrameBase;
        putGuest32(memory, cpu.esp, 0x1000U);
        putGuest32(memory, cpu.esp + 4U, 0x00050010U);  // PHANDLE
        putGuest32(memory, cpu.esp + 8U, 0U);
        putGuest32(memory, cpu.esp + 12U, 0U);
        putGuest32(memory, cpu.esp + 16U, 0U);
        const KernelHle::DispatchResult cr = hle.dispatch(kOrdinalNtCreateEvent);
        CHECK(cr.exit == ExitReason::None);
        const std::uint32_t eventHandle = guestRead32(memory, 0x00050010U);
        CHECK(eventHandle != 0U);
        for (int i = 0; i < 5; ++i) {
            cpu.esp = kFrameBase;
            putGuest32(memory, cpu.esp, 0x1000U);
            putGuest32(memory, cpu.esp + 4U, eventHandle);
            putGuest32(memory, cpu.esp + 8U, 0U);
            const KernelHle::DispatchResult pr = hle.dispatch(kOrdinalNtPulseEvent);
            CHECK(pr.exit == ExitReason::None);
        }
        CHECK(hle.repeatLogCount(KernelHle::RepeatLogKind::EventPulse) == 5U);
        std::size_t pulseLines = 0;
        std::size_t pulseVerbatim = 0;
        for (const std::string& line : hle.logs()) {
            if (line.find("NtPulseEvent(") != std::string::npos) {
                ++pulseLines;
                if (line.find(" -> ") != std::string::npos) {
                    ++pulseVerbatim;
                }
            }
        }
        CHECK(pulseLines == 3U);
        CHECK(pulseVerbatim == 3U);
    }
}

void testPhase15SessionLogBuffer() {
    SessionLogBuffer log;
    CHECK(log.empty());
    CHECK(log.lineCount() == 0U);
    CHECK(!log.headerPresent());
    for (int i = 0; i < 450; ++i) {
        log.append("L" + std::to_string(i) + "\n");
    }
    CHECK(log.lineCount() == SessionLogBuffer::kMaxLines);
    CHECK(log.headerPresent());
    CHECK(log.trimmedLines() == 51U);
    const std::string text = log.text();
    CHECK(text.rfind("[SESSION] showing latest 399 log lines (51 older lines trimmed)\n", 0) == 0);
    CHECK(text.find("\nL50\n") == std::string::npos);
    CHECK(text.find("\nL51\n") != std::string::npos);
    CHECK(text.find("\nL449\n") != std::string::npos);
    std::size_t newlines = 0;
    for (const char c : text) {
        if (c == '\n') {
            ++newlines;
        }
    }
    CHECK(newlines == SessionLogBuffer::kMaxLines);
    // One more line trims one more old line and updates the header.
    log.append("L450\n");
    CHECK(log.lineCount() == SessionLogBuffer::kMaxLines);
    CHECK(log.trimmedLines() == 52U);
    CHECK(log.text().find("(52 older lines trimmed)") != std::string::npos);
    CHECK(log.text().find("\nL51\n") == std::string::npos);
    CHECK(log.text().find("\nL52\n") != std::string::npos);
    CHECK(log.text().find("\nL450\n") != std::string::npos);
    // Assignment / += / clear.
    SessionLogBuffer small;
    small += std::string("A\n");
    small += "B\n";
    small += 'C';
    CHECK(small.lineCount() == 2U);
    CHECK(small.text() == "A\nB\nC");
    small = std::string("X\nY\n");
    CHECK(small.text() == "X\nY\n");
    CHECK(small.lineCount() == 2U);
    CHECK(small.trimmedLines() == 0U);
    const std::string asString = small;
    CHECK(asString == "X\nY\n");
    small.clear();
    CHECK(small.empty());
    CHECK(small.lineCount() == 0U);
    CHECK(!small.headerPresent());
}

// ---------------------------------------------------------------------------
// Phase 15: NV097 register combiner state + evaluation basics.
// ---------------------------------------------------------------------------
void testPhase15RegisterCombiners() {
    GuestMemory memory(kGuestRamSize);
    Nv2aPgraph pgraph(static_cast<std::size_t>(kGuestRamSize));

    // --- Input / output word helpers (NV_register_combiners bit layout) -----
    auto inp = [](std::uint32_t reg, bool alphaChan, std::uint32_t mapping = 0U) {
        return reg | (alphaChan ? 0x10U : 0x00U) | mapping;
    };
    auto icw = [](std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t d) {
        return (a << 24) | (b << 16) | (c << 8) | d;
    };
    auto ocw = [](std::uint32_t cdDst, std::uint32_t abDst, std::uint32_t sumDst, std::uint32_t flags) {
        return cdDst | (abDst << 4) | (sumDst << 8) | (flags << 12);
    };
    constexpr std::uint32_t kZero = 0x00U;
    constexpr std::uint32_t kC0 = 0x01U;
    constexpr std::uint32_t kC1 = 0x02U;
    constexpr std::uint32_t kFog = 0x03U;
    constexpr std::uint32_t kV0 = 0x04U;
    constexpr std::uint32_t kT0 = 0x08U;
    constexpr std::uint32_t kR0 = 0x0CU;
    constexpr std::uint32_t kV1R0Sum = 0x0EU;
    constexpr std::uint32_t kEfProd = 0x0FU;
    constexpr std::uint32_t kMapIdentity = 0x00U;
    constexpr std::uint32_t kMapInvert = 0x20U;
    constexpr std::uint32_t kMapHalfBiasNegate = 0xA0U;
    constexpr std::uint32_t kOpBias = 0x08U;        // OCW OP: x - 0.5
    constexpr std::uint32_t kOpShiftLeft1 = 0x10U;  // OCW OP: x * 2
    constexpr std::uint32_t kAbDot = 0x02U;         // AB dot product (RGB)
    constexpr std::uint32_t kBlueToAlphaAb = 0x80U; // AB blue -> destination alpha
    auto near = [](float a, float b) { return std::fabs(a - b) < 1e-4F; };
    auto floatToByteRef = [](float v) {
        if (!(v == v)) v = 0.0F;
        if (v < 0.0F) v = 0.0F;
        if (v > 1.0F) v = 1.0F;
        return static_cast<std::uint32_t>(v * 255.0F + 0.5F);
    };
    auto eval = [&pgraph](const float diffuse[4], bool hasTexel, const float texel[4], float out[4]) {
        out[0] = out[1] = out[2] = out[3] = -99.0F;
        const bool ok = pgraph.runRegisterCombiner(diffuse, hasTexel, texel, out);
        CHECK(ok);
    };

    // --- 1) NV097 method decoding + getters --------------------------------
    CHECK(!pgraph.registerCombinerEnabled());
    {
        float out[4];
        const float d[4] = {1.0F, 1.0F, 1.0F, 1.0F};
        CHECK(!pgraph.runRegisterCombiner(d, false, nullptr, out));
    }
    pgraph.processMethod(kNv097SetCombinerControl, 0x00001101U, memory);
    pgraph.processMethod(kNv097SetCombinerColorIcw, 0x04010000U, memory);
    pgraph.processMethod(kNv097SetCombinerColorIcw + 3U * 4U, 0x04010000U, memory);
    pgraph.processMethod(kNv097SetCombinerAlphaIcw + 2U * 4U, 0x14110000U, memory);
    pgraph.processMethod(kNv097SetCombinerColorOcw + 1U * 4U, 0x000000C0U, memory);
    pgraph.processMethod(kNv097SetCombinerAlphaOcw + 7U * 4U, 0x000000C0U, memory);
    pgraph.processMethod(kNv097SetCombinerFactor0, 0xFF4080FFU, memory);
    pgraph.processMethod(kNv097SetCombinerFactor1 + 4U * 4U, 0xFF102030U, memory);
    pgraph.processMethod(kNv097SetCombinerSpecularFogCw0, 0x00000004U, memory);
    pgraph.processMethod(kNv097SetCombinerSpecularFogCw1, 0x00001400U, memory);
    pgraph.processMethod(kNv097SetShaderStageProgram, 0x00000001U, memory);
    pgraph.processMethod(kNv097SetShaderOtherStageInput, 0x00210000U, memory);
    pgraph.processMethod(kNv097SetSpecularFogFactor, 0xFF00FF00U, memory);
    pgraph.processMethod(kNv097SetSpecularFogFactor + 4U, 0x80FF0000U, memory);
    CHECK(pgraph.registerCombinerEnabled());
    CHECK(pgraph.combinerControl() == 0x00001101U);
    CHECK(pgraph.combinerColorIcw(0) == 0x04010000U);
    CHECK(pgraph.combinerColorIcw(1) == 0U);
    CHECK(pgraph.combinerColorIcw(3) == 0x04010000U);
    CHECK(pgraph.combinerColorIcw(8) == 0U);
    CHECK(pgraph.combinerAlphaIcw(2) == 0x14110000U);
    CHECK(pgraph.combinerColorOcw(1) == 0x000000C0U);
    CHECK(pgraph.combinerAlphaOcw(7) == 0x000000C0U);
    CHECK(pgraph.combinerFactor0(0) == 0xFF4080FFU);
    CHECK(pgraph.combinerFactor0(1) == 0U);
    CHECK(pgraph.combinerFactor1(4) == 0xFF102030U);
    CHECK(pgraph.finalCombinerColor() == 0x00000004U);
    CHECK(pgraph.finalCombinerAlpha() == 0x00001400U);
    CHECK(pgraph.shaderStageProgram() == 0x00000001U);
    CHECK(pgraph.shaderOtherStageInput() == 0x00210000U);
    CHECK(pgraph.specularFogFactor(0) == 0xFF00FF00U);
    CHECK(pgraph.specularFogFactor(1) == 0x80FF0000U);
    // This is exactly the combiner state the real nxdk pbkit triangle sample
    // programs at render time: one zeroed discard stage + final combiner
    // passing V0 straight through.
    CHECK(pgraph.registerCombinerIsDiffusePassthrough());
    pgraph.reset();
    CHECK(!pgraph.registerCombinerEnabled());
    CHECK(pgraph.combinerControl() == 0U);
    CHECK(pgraph.finalCombinerColor() == 0U);
    CHECK(pgraph.combinerColorIcw(0) == 0U);
    CHECK(!pgraph.registerCombinerIsDiffusePassthrough());

    // --- 2) Final combiner only: A=ONE, B=C0, C=D=0; G=C1.a ---------------
    pgraph.reset();
    pgraph.processMethod(kNv097SetSpecularFogFactor, 0xFF336699U, memory);       // final C0
    pgraph.processMethod(kNv097SetSpecularFogFactor + 4U, 0x11223344U, memory);  // final C1
    pgraph.processMethod(kNv097SetCombinerSpecularFogCw0,
                         icw(inp(kZero, false, kMapInvert), inp(kC0, false), inp(kZero, false),
                             inp(kZero, false)),
                         memory);
    pgraph.processMethod(kNv097SetCombinerSpecularFogCw1, icw(0, 0, inp(kC1, true), 0), memory);
    {
        const float diff[4] = {0.25F, 0.5F, 0.75F, 0.5F};
        float out[4];
        eval(diff, false, nullptr, out);
        CHECK(near(out[0], 0x33 / 255.0F));
        CHECK(near(out[1], 0x66 / 255.0F));
        CHECK(near(out[2], 0x99 / 255.0F));
        CHECK(near(out[3], 0x11 / 255.0F));
        CHECK(!pgraph.registerCombinerIsDiffusePassthrough());
    }

    // --- 3) General stage: sum = V0*C0 + 1*C0, alpha = V0.a*C0.a ----------
    pgraph.reset();
    pgraph.processMethod(kNv097SetCombinerControl, 1U, memory);  // 1 stage, shared factors
    pgraph.processMethod(kNv097SetCombinerFactor0, 0x80402010U, memory);
    pgraph.processMethod(kNv097SetCombinerColorIcw,
                         icw(inp(kV0, false, kMapIdentity), inp(kC0, false, kMapIdentity),
                             inp(kZero, false, kMapInvert), inp(kC0, false, kMapIdentity)),
                         memory);
    pgraph.processMethod(kNv097SetCombinerColorOcw, ocw(0, 0, kR0, 0), memory);
    pgraph.processMethod(kNv097SetCombinerAlphaIcw,
                         icw(inp(kV0, true), inp(kC0, true), inp(kZero, true), inp(kZero, true)),
                         memory);
    pgraph.processMethod(kNv097SetCombinerAlphaOcw, ocw(0, 0, kR0, 0), memory);
    pgraph.processMethod(kNv097SetCombinerSpecularFogCw0, icw(0, 0, 0, inp(kR0, false)), memory);
    pgraph.processMethod(kNv097SetCombinerSpecularFogCw1, icw(0, 0, inp(kR0, true), 0), memory);
    {
        const float diff[4] = {0.5F, 0.25F, 1.0F, 0.5F};
        float out[4];
        eval(diff, false, nullptr, out);
        const float c0r = 0x40 / 255.0F;
        const float c0g = 0x20 / 255.0F;
        const float c0b = 0x10 / 255.0F;
        const float c0a = 0x80 / 255.0F;
        CHECK(near(out[0], 0.5F * c0r + c0r));
        CHECK(near(out[1], 0.25F * c0g + c0g));
        CHECK(near(out[2], 1.0F * c0b + c0b));
        CHECK(near(out[3], 0.5F * c0a));
    }

    // --- 4) Output mapping BIAS (x - 0.5) + clamp to [-1, 1] --------------
    pgraph.reset();
    pgraph.processMethod(kNv097SetCombinerControl, 1U, memory);
    pgraph.processMethod(kNv097SetCombinerColorIcw,
                         icw(inp(kZero, false, kMapInvert), inp(kZero, false, kMapInvert),
                             inp(kZero, false), inp(kZero, false)),
                         memory);  // ab = 1*1 = 1, cd = 0
    pgraph.processMethod(kNv097SetCombinerColorOcw, ocw(0, 0, kR0, kOpBias), memory);
    pgraph.processMethod(kNv097SetCombinerSpecularFogCw0, icw(0, 0, 0, inp(kR0, false)), memory);
    pgraph.processMethod(kNv097SetCombinerSpecularFogCw1,
                         icw(0, 0, inp(kZero, false, kMapInvert), 0), memory);
    {
        const float diff[4] = {0.0F, 0.0F, 0.0F, 1.0F};
        float out[4];
        eval(diff, false, nullptr, out);
        CHECK(near(out[0], 0.5F));
        CHECK(near(out[1], 0.5F));
        CHECK(near(out[2], 0.5F));
        CHECK(near(out[3], 1.0F));
    }
    // Same stage with SHIFTLEFT_1 (1 * 2 -> +1, then clamp to 1.0).
    pgraph.processMethod(kNv097SetCombinerColorOcw, ocw(0, 0, kR0, kOpShiftLeft1), memory);
    {
        const float diff[4] = {0.0F, 0.0F, 0.0F, 1.0F};
        float out[4];
        eval(diff, false, nullptr, out);
        CHECK(near(out[0], 1.0F));
        CHECK(near(out[1], 1.0F));
        CHECK(near(out[2], 1.0F));
    }

    // --- 5) AB dot product (replicated to RGB) + BLUE_TO_ALPHA --------------
    pgraph.reset();
    pgraph.processMethod(kNv097SetCombinerControl, 1U, memory);
    pgraph.processMethod(kNv097SetCombinerFactor0, 0xFF808080U, memory);
    pgraph.processMethod(kNv097SetCombinerColorIcw,
                         icw(inp(kV0, false), inp(kC0, false), inp(kZero, false), inp(kZero, false)),
                         memory);
    pgraph.processMethod(kNv097SetCombinerColorOcw,
                         ocw(0, kR0, 0, kAbDot | kBlueToAlphaAb), memory);  // AB_DST = R0
    pgraph.processMethod(kNv097SetCombinerSpecularFogCw0, icw(0, 0, 0, inp(kR0, false)), memory);
    pgraph.processMethod(kNv097SetCombinerSpecularFogCw1, icw(0, 0, inp(kR0, true), 0), memory);
    {
        const float diff[4] = {0.5F, 0.5F, 0.5F, 1.0F};
        float out[4];
        eval(diff, false, nullptr, out);
        const float dot = 3.0F * 0.5F * (0x80 / 255.0F);
        CHECK(near(out[0], dot));
        CHECK(near(out[1], dot));
        CHECK(near(out[2], dot));
        CHECK(near(out[3], dot));  // AB_BLUE_TO_ALPHA writes R0.a = ab.b
    }

    // --- 6) Texture 0 input (t0) and PS_TEXTUREMODES_NONE default ----------
    pgraph.reset();
    pgraph.processMethod(kNv097SetCombinerControl, 1U, memory);
    pgraph.processMethod(kNv097SetShaderStageProgram, 1U, memory);  // stage0 = PROJECT2D
    pgraph.processMethod(kNv097SetCombinerColorIcw,
                         icw(inp(kV0, false), inp(kT0, false), inp(kZero, false), inp(kZero, false)),
                         memory);
    pgraph.processMethod(kNv097SetCombinerColorOcw, ocw(0, 0, kR0, 0), memory);
    pgraph.processMethod(kNv097SetCombinerAlphaIcw,
                         icw(inp(kT0, true), inp(kZero, true, kMapInvert), inp(kZero, true),
                             inp(kZero, true)),
                         memory);
    pgraph.processMethod(kNv097SetCombinerAlphaOcw, ocw(0, 0, kR0, 0), memory);
    pgraph.processMethod(kNv097SetCombinerSpecularFogCw0, icw(0, 0, 0, inp(kR0, false)), memory);
    pgraph.processMethod(kNv097SetCombinerSpecularFogCw1, icw(0, 0, inp(kR0, true), 0), memory);
    {
        const float diff[4] = {1.0F, 1.0F, 1.0F, 1.0F};
        const float texel[4] = {0.5F, 0.25F, 0.75F, 1.0F};
        float out[4];
        eval(diff, true, texel, out);
        CHECK(near(out[0], 0.5F));
        CHECK(near(out[1], 0.25F));
        CHECK(near(out[2], 0.75F));
        CHECK(near(out[3], 1.0F));
        // shaderStageProgram == NONE: t0 is (0,0,0,1) even when a texture is bound.
        pgraph.processMethod(kNv097SetShaderStageProgram, 0U, memory);
        eval(diff, true, texel, out);
        CHECK(near(out[0], 0.0F));
        CHECK(near(out[1], 0.0F));
        CHECK(near(out[2], 0.0F));
        CHECK(near(out[3], 1.0F));
        // No sampler result -> t0 stays (0,0,0,1) as well.
        pgraph.processMethod(kNv097SetShaderStageProgram, 1U, memory);
        eval(diff, false, texel, out);
        CHECK(near(out[0], 0.0F));
        CHECK(near(out[3], 1.0F));
    }

    // --- 7) V1R0_SUM complement + clamp-sum flag ---------------------------
    pgraph.reset();
    pgraph.processMethod(kNv097SetCombinerControl, 1U, memory);
    // R0 = 0.5 * 0.5 = 0.25 via HALFBIAS_NEGATE mappings on ZERO (0.5).
    pgraph.processMethod(kNv097SetCombinerColorIcw,
                         icw(inp(kZero, false, kMapHalfBiasNegate),
                             inp(kZero, false, kMapHalfBiasNegate), inp(kZero, false),
                             inp(kZero, false)),
                         memory);
    pgraph.processMethod(kNv097SetCombinerColorOcw, ocw(0, 0, kR0, 0), memory);
    pgraph.processMethod(kNv097SetCombinerSpecularFogCw0, icw(0, 0, 0, inp(kV1R0Sum, false)), memory);
    pgraph.processMethod(kNv097SetCombinerSpecularFogCw1,
                         icw(0, 0, inp(kZero, false, kMapInvert), 0xC0U), memory);  // clamp + complement V1
    {
        const float diff[4] = {0.0F, 0.0F, 0.0F, 1.0F};
        float out[4];
        eval(diff, false, nullptr, out);
        // (1 - V1=0) + R0 = 1 + 0.25 -> clamped to 1.0
        CHECK(near(out[0], 1.0F));
        CHECK(near(out[1], 1.0F));
        CHECK(near(out[2], 1.0F));
        CHECK(near(out[3], 1.0F));
    }
    pgraph.processMethod(kNv097SetCombinerSpecularFogCw1, icw(0, 0, inp(kZero, false, kMapInvert), 0x40U),
                         memory);  // complement V1 without clamp
    {
        const float diff[4] = {0.0F, 0.0F, 0.0F, 1.0F};
        float out[4];
        eval(diff, false, nullptr, out);
        CHECK(near(out[0], 1.25F));
        CHECK(near(out[3], 1.0F));
    }

    // --- 8) EF_PROD final input --------------------------------------------
    pgraph.reset();
    pgraph.processMethod(kNv097SetSpecularFogFactor, 0xFF804020U, memory);       // final C0
    pgraph.processMethod(kNv097SetSpecularFogFactor + 4U, 0xFF102030U, memory);  // final C1
    pgraph.processMethod(kNv097SetCombinerSpecularFogCw0, icw(0, 0, 0, inp(kEfProd, false)), memory);
    pgraph.processMethod(kNv097SetCombinerSpecularFogCw1,
                         icw(inp(kV0, false), inp(kC0, false), inp(kZero, false, kMapInvert), 0),
                         memory);
    {
        const float diff[4] = {0.5F, 0.25F, 1.0F, 1.0F};
        float out[4];
        eval(diff, false, nullptr, out);
        CHECK(near(out[0], 0.5F * (0x80 / 255.0F)));
        CHECK(near(out[1], 0.25F * (0x40 / 255.0F)));
        CHECK(near(out[2], 1.0F * (0x20 / 255.0F)));
        CHECK(near(out[3], 1.0F));
    }

    // --- 9) No final combiner word: R0 accumulator convention ---------------
    pgraph.reset();
    pgraph.processMethod(kNv097SetCombinerControl, 1U, memory);
    pgraph.processMethod(kNv097SetCombinerFactor0, 0xFF808080U, memory);
    pgraph.processMethod(kNv097SetCombinerColorIcw,
                         icw(inp(kV0, false), inp(kC0, false), inp(kZero, false), inp(kZero, false)),
                         memory);
    pgraph.processMethod(kNv097SetCombinerColorOcw, ocw(0, 0, kR0, 0), memory);
    CHECK(pgraph.registerCombinerEnabled());
    CHECK(!pgraph.registerCombinerIsDiffusePassthrough());
    {
        const float diff[4] = {0.5F, 0.5F, 0.5F, 1.0F};
        float out[4];
        eval(diff, false, nullptr, out);
        CHECK(near(out[0], 0.5F * (0x80 / 255.0F)));
        CHECK(near(out[1], 0.5F * (0x80 / 255.0F)));
    }

    // --- 10) Rasteriser integration: combiner path draws the shaded pixel ---
    pgraph.reset();
    pgraph.processMethod(kNv097SetCombinerControl, 1U, memory);
    pgraph.processMethod(kNv097SetCombinerFactor0, 0xFF80C0FFU, memory);
    pgraph.processMethod(kNv097SetCombinerColorIcw,
                         icw(inp(kV0, false), inp(kC0, false), inp(kZero, false), inp(kZero, false)),
                         memory);
    pgraph.processMethod(kNv097SetCombinerColorOcw, ocw(0, 0, kR0, 0), memory);
    pgraph.processMethod(kNv097SetCombinerSpecularFogCw0, icw(0, 0, 0, inp(kR0, false)), memory);
    pgraph.processMethod(kNv097SetCombinerSpecularFogCw1,
                         icw(0, 0, inp(kZero, false, kMapInvert), 0), memory);
    CHECK(pgraph.registerCombinerEnabled());
    {
        PgraphVertex a;
        PgraphVertex b;
        PgraphVertex c;
        a.x = 10.0F; a.y = 10.0F; a.z = 0.5F; a.r = 0.5F; a.g = 0.5F; a.b = 0.5F; a.a = 1.0F;
        b.x = 110.0F; b.y = 10.0F; b.z = 0.5F; b.r = 0.5F; b.g = 0.5F; b.b = 0.5F; b.a = 1.0F;
        c.x = 10.0F; c.y = 110.0F; c.z = 0.5F; c.r = 0.5F; c.g = 0.5F; c.b = 0.5F; c.a = 1.0F;
        pgraph.drawTriangle(a, b, c, nullptr);
        CHECK(pgraph.stats().shadedPixels > 1000U);
        const std::uint32_t pixel = pgraph.colorPixel(20U, 20U);
        const std::uint32_t expR = floatToByteRef(0.5F * (0x80 / 255.0F));
        const std::uint32_t expG = floatToByteRef(0.5F * (0xC0 / 255.0F));
        const std::uint32_t expB = floatToByteRef(0.5F * (0xFF / 255.0F));
        CHECK(pixel == (0xFF000000U | (expR << 16) | (expG << 8) | expB));
    }
    // The same triangle through the diffuse-passthrough state (pbkit default)
    // renders the plain diffuse colour without the generic combiner loop.
    pgraph.reset();
    pgraph.processMethod(kNv097SetCombinerControl, 1U, memory);
    pgraph.processMethod(kNv097SetCombinerColorIcw, 0x10101010U, memory);
    pgraph.processMethod(kNv097SetCombinerSpecularFogCw0, 0x00000004U, memory);
    pgraph.processMethod(kNv097SetCombinerSpecularFogCw1, 0x00001400U, memory);
    CHECK(pgraph.registerCombinerEnabled());
    CHECK(pgraph.registerCombinerIsDiffusePassthrough());
    {
        PgraphVertex a;
        PgraphVertex b;
        PgraphVertex c;
        a.x = 10.0F; a.y = 10.0F; a.z = 0.5F; a.r = 0.5F; a.g = 0.25F; a.b = 0.75F; a.a = 1.0F;
        b.x = 110.0F; b.y = 10.0F; b.z = 0.5F; b.r = 0.5F; b.g = 0.25F; b.b = 0.75F; b.a = 1.0F;
        c.x = 10.0F; c.y = 110.0F; c.z = 0.5F; c.r = 0.5F; c.g = 0.25F; c.b = 0.75F; c.a = 1.0F;
        const std::uint64_t before = pgraph.stats().shadedPixels;
        pgraph.drawTriangle(a, b, c, nullptr);
        CHECK(pgraph.stats().shadedPixels > before);
        const std::uint32_t pixel = pgraph.colorPixel(20U, 20U);
        CHECK(pixel == (0xFF000000U | (floatToByteRef(0.5F) << 16) |
                        (floatToByteRef(0.25F) << 8) | floatToByteRef(0.75F)));
    }
    // A general stage writing V0 disables the passthrough classification.
    pgraph.processMethod(kNv097SetCombinerColorOcw, ocw(0, kV0, 0, 0), memory);  // stage0 AB_DST = V0
    CHECK(!pgraph.registerCombinerIsDiffusePassthrough());
}

// ---------------------------------------------------------------------------
// Phase 16: true Early-Z, cached combiner classification, aligned guest
// stores and the streamlined present/filter fast paths.
// ---------------------------------------------------------------------------
void testPhase16EarlyZAndPresenter() {
    GuestMemory memory(kGuestRamSize);
    Nv2aPgraph pgraph(static_cast<std::size_t>(kGuestRamSize));

    auto ftb = [](float v) {
        if (!(v == v)) v = 0.0F;
        if (v < 0.0F) v = 0.0F;
        if (v > 1.0F) v = 1.0F;
        return static_cast<std::uint32_t>(v * 255.0F + 0.5F);
    };
    auto setPassthroughCombiner = [&pgraph, &memory]() {
        pgraph.processMethod(kNv097SetCombinerControl, 1U, memory);
        pgraph.processMethod(kNv097SetCombinerColorIcw, 0x10101010U, memory);
        pgraph.processMethod(kNv097SetCombinerSpecularFogCw0, 0x00000004U, memory);
        pgraph.processMethod(kNv097SetCombinerSpecularFogCw1, 0x00001400U, memory);
    };
    auto makeTri = [](int ox, int oy, float z, float r, float g, float b) {
        PgraphVertex a;
        PgraphVertex bb;
        PgraphVertex c;
        a.x = ox + 10.0F; a.y = oy + 10.0F;
        bb.x = ox + 110.0F; bb.y = oy + 10.0F;
        c.x = ox + 10.0F; c.y = oy + 110.0F;
        a.z = bb.z = c.z = z;
        a.r = bb.r = c.r = r;
        a.g = bb.g = c.g = g;
        a.b = bb.b = c.b = b;
        a.a = bb.a = c.a = 1.0F;
        return std::array<PgraphVertex, 3>{a, bb, c};
    };
    auto guestRead = [&memory](std::uint32_t address) {
        std::array<std::byte, 4> raw{};
        CHECK(memory.read(address, std::span<std::byte>(raw.data(), raw.size())));
        return static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(raw[0])) |
               (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(raw[1])) << 8) |
               (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(raw[2])) << 16) |
               (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(raw[3])) << 24);
    };

    // --- 1) Cached combiner classification -----------------------------
    const std::uint64_t rebuilds0 = pgraph.combinerCacheRebuilds();
    CHECK(!pgraph.registerCombinerEnabled());
    CHECK(!pgraph.registerCombinerIsDiffusePassthrough());
    CHECK(pgraph.combinerCacheRebuilds() == rebuilds0 + 1U);  // one shared rebuild
    setPassthroughCombiner();
    CHECK(pgraph.registerCombinerEnabled());
    CHECK(pgraph.registerCombinerIsDiffusePassthrough());
    const std::uint64_t rebuilds1 = pgraph.combinerCacheRebuilds();
    CHECK(rebuilds1 == rebuilds0 + 2U);
    for (int i = 0; i < 64; ++i) {
        CHECK(pgraph.registerCombinerEnabled());
        CHECK(pgraph.registerCombinerIsDiffusePassthrough());
    }
    CHECK(pgraph.combinerCacheRebuilds() == rebuilds1);  // no per-triangle re-scan
    // A general stage writing V0 invalidates the cached passthrough result.
    pgraph.processMethod(kNv097SetCombinerColorOcw, 0x00000040U, memory);  // AB_DST = V0
    CHECK(!pgraph.registerCombinerIsDiffusePassthrough());
    CHECK(pgraph.combinerCacheRebuilds() == rebuilds1 + 1U);
    pgraph.processMethod(kNv097SetCombinerColorOcw, 0x00000000U, memory);  // discard
    CHECK(pgraph.registerCombinerIsDiffusePassthrough());
    // With 0 stages the V0-writing stage is not executed -> passthrough again.
    pgraph.processMethod(kNv097SetCombinerColorOcw, 0x00000040U, memory);
    CHECK(!pgraph.registerCombinerIsDiffusePassthrough());
    pgraph.processMethod(kNv097SetCombinerControl, 0U, memory);
    CHECK(pgraph.registerCombinerEnabled());
    CHECK(pgraph.registerCombinerIsDiffusePassthrough());
    pgraph.reset();
    CHECK(!pgraph.registerCombinerEnabled());
    CHECK(!pgraph.registerCombinerIsDiffusePassthrough());

    // --- 2) True Early-Z with the diffuse-passthrough combiner ---------
    pgraph.reset();
    setPassthroughCombiner();
    pgraph.processMethod(kNv097SetDepthTestEnable, 1U, memory);
    pgraph.processMethod(kNv097SetDepthFunc, 0x0203U, memory);  // LEQUAL
    pgraph.processMethod(kNv097SetDepthMask, 1U, memory);
    {
        const auto nearTri = makeTri(0, 0, 0.25F, 1.0F, 0.0F, 0.0F);
        const auto farTri = makeTri(0, 0, 0.75F, 0.0F, 1.0F, 0.0F);
        const auto blueTri = makeTri(0, 0, 0.10F, 0.0F, 0.0F, 1.0F);
        pgraph.drawTriangle(nearTri[0], nearTri[1], nearTri[2], nullptr);
        const std::uint64_t shadedAfterNear = pgraph.stats().shadedPixels;
        CHECK(shadedAfterNear > 4000U);
        CHECK(pgraph.colorPixel(20U, 20U) == (0xFF000000U | (ftb(1.0F) << 16)));
        CHECK(std::fabs(pgraph.depthPixel(20U, 20U) - 0.25F) < 1e-5F);
        // Far triangle fails LEQUAL: no colour, depth or shading work.
        pgraph.drawTriangle(farTri[0], farTri[1], farTri[2], nullptr);
        CHECK(pgraph.stats().shadedPixels == shadedAfterNear);
        CHECK(pgraph.colorPixel(20U, 20U) == (0xFF000000U | (ftb(1.0F) << 16)));
        CHECK(std::fabs(pgraph.depthPixel(20U, 20U) - 0.25F) < 1e-5F);
        // GREATER: the far triangle passes and overwrites colour + depth.
        pgraph.processMethod(kNv097SetDepthFunc, 0x0204U, memory);  // GREATER
        pgraph.drawTriangle(farTri[0], farTri[1], farTri[2], nullptr);
        const std::uint64_t shadedAfterFar = pgraph.stats().shadedPixels;
        CHECK(shadedAfterFar > shadedAfterNear);
        CHECK(pgraph.colorPixel(20U, 20U) == (0xFF000000U | (ftb(1.0F) << 8)));
        CHECK(std::fabs(pgraph.depthPixel(20U, 20U) - 0.75F) < 1e-5F);
        // Nearer triangles fail GREATER: nothing changes.
        pgraph.drawTriangle(nearTri[0], nearTri[1], nearTri[2], nullptr);
        pgraph.drawTriangle(blueTri[0], blueTri[1], blueTri[2], nullptr);
        CHECK(pgraph.stats().shadedPixels == shadedAfterFar);
        CHECK(pgraph.colorPixel(20U, 20U) == (0xFF000000U | (ftb(1.0F) << 8)));
        CHECK(std::fabs(pgraph.depthPixel(20U, 20U) - 0.75F) < 1e-5F);
        // depthMask OFF + ALWAYS: colour updates, depth stays 0.75.
        pgraph.processMethod(kNv097SetDepthFunc, 0x0207U, memory);  // ALWAYS
        pgraph.processMethod(kNv097SetDepthMask, 0U, memory);
        pgraph.drawTriangle(blueTri[0], blueTri[1], blueTri[2], nullptr);
        CHECK(pgraph.stats().shadedPixels > shadedAfterFar);
        CHECK(pgraph.colorPixel(20U, 20U) == (0xFF000000U | ftb(1.0F)));
        CHECK(std::fabs(pgraph.depthPixel(20U, 20U) - 0.75F) < 1e-5F);
    }
    // Depth test disabled: depth is never read or written even with depthMask ON.
    pgraph.reset();
    setPassthroughCombiner();
    pgraph.processMethod(kNv097SetDepthMask, 1U, memory);
    {
        const auto tri = makeTri(0, 0, 0.10F, 0.0F, 0.0F, 1.0F);
        pgraph.drawTriangle(tri[0], tri[1], tri[2], nullptr);
        CHECK(pgraph.colorPixel(20U, 20U) == (0xFF000000U | ftb(1.0F)));
        CHECK(pgraph.depthPixel(20U, 20U) == 1.0F);
    }

    // --- 3) Early-Z also guards the generic register-combiner path -----
    pgraph.reset();
    {
        auto inp = [](std::uint32_t reg, bool alphaChan, std::uint32_t mapping = 0U) {
            return reg | (alphaChan ? 0x10U : 0x00U) | mapping;
        };
        auto icw = [](std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t d) {
            return (a << 24) | (b << 16) | (c << 8) | d;
        };
        auto ocw = [](std::uint32_t cdDst, std::uint32_t abDst, std::uint32_t sumDst, std::uint32_t flags) {
            return cdDst | (abDst << 4) | (sumDst << 8) | (flags << 12);
        };
        pgraph.processMethod(kNv097SetCombinerControl, 1U, memory);
        pgraph.processMethod(kNv097SetCombinerFactor0, 0xFF80C0FFU, memory);
        pgraph.processMethod(kNv097SetCombinerColorIcw,
                             icw(inp(0x04U, false), inp(0x01U, false), inp(0x00U, false),
                                 inp(0x00U, false)),
                             memory);
        pgraph.processMethod(kNv097SetCombinerColorOcw, ocw(0, 0, 0x0CU, 0), memory);  // R0
        pgraph.processMethod(kNv097SetCombinerSpecularFogCw0, icw(0, 0, 0, inp(0x0CU, false)),
                             memory);
        pgraph.processMethod(kNv097SetCombinerSpecularFogCw1,
                             icw(0, 0, inp(0x00U, false, 0x20U), 0), memory);
        CHECK(pgraph.registerCombinerEnabled());
        CHECK(!pgraph.registerCombinerIsDiffusePassthrough());
        pgraph.processMethod(kNv097SetDepthTestEnable, 1U, memory);
        pgraph.processMethod(kNv097SetDepthFunc, 0x0203U, memory);  // LEQUAL
        pgraph.processMethod(kNv097SetDepthMask, 1U, memory);
        const auto nearTri = makeTri(0, 0, 0.3F, 0.5F, 0.5F, 0.5F);
        const auto farTri = makeTri(0, 0, 0.8F, 0.9F, 0.1F, 0.1F);
        pgraph.drawTriangle(nearTri[0], nearTri[1], nearTri[2], nullptr);
        const std::uint64_t shadedNear = pgraph.stats().shadedPixels;
        CHECK(shadedNear > 4000U);
        const std::uint32_t exp = 0xFF000000U |
            (ftb(0.5F * (0x80 / 255.0F)) << 16) |
            (ftb(0.5F * (0xC0 / 255.0F)) << 8) |
            ftb(0.5F * (0xFF / 255.0F));
        CHECK(pgraph.colorPixel(20U, 20U) == exp);
        pgraph.drawTriangle(farTri[0], farTri[1], farTri[2], nullptr);
        CHECK(pgraph.stats().shadedPixels == shadedNear);  // rejected before combiner
        CHECK(pgraph.colorPixel(20U, 20U) == exp);
    }

    // --- 4) Guest colour-surface stores: aligned rows and unaligned rows --
    pgraph.reset();
    pgraph.processMethod(kNv097SetSurfaceFormat, 0x00000128U, memory);  // A8R8G8B8|Z24S8|PITCH
    pgraph.processMethod(kNv097SetSurfacePitch, 2560U | (2560U << 16), memory);
    pgraph.setColorDmaContext(0x000110D0U, 0x00204003U);
    setPassthroughCombiner();
    {
        const auto tri = makeTri(0, 0, 0.5F, 1.0F, 0.5F, 0.25F);
        pgraph.drawTriangle(tri[0], tri[1], tri[2], nullptr);
        CHECK(pgraph.guestSurfaceActive());
        const std::uint32_t expected =
            0xFF000000U | (ftb(1.0F) << 16) | (ftb(0.5F) << 8) | ftb(0.25F);
        CHECK(guestRead(0x00204000U + 20U * 2560U + 20U * 4U) == expected);
        CHECK(guestRead(0x00204000U + 60U * 2560U + 30U * 4U) == expected);
    }
    // Unaligned pitch (2562 bytes): odd rows are 2 mod 4 -> memcpy fallback.
    pgraph.processMethod(kNv097SetSurfacePitch, 2562U | (2562U << 16), memory);
    {
        const auto tri = makeTri(0, 0, 0.5F, 0.0F, 1.0F, 0.0F);
        pgraph.drawTriangle(tri[0], tri[1], tri[2], nullptr);
        const std::uint32_t expected = 0xFF000000U | (ftb(1.0F) << 8);
        CHECK(guestRead(0x00204000U + 61U * 2562U + 20U * 4U) == expected);
        CHECK(guestRead(0x00204000U + 60U * 2562U + 20U * 4U) == expected);
    }
    pgraph.reset();

    // --- 5) Present / filter fast paths match the reference formulas -----
    {
        Framebuffer fb(640, 480);
        for (int y = 0; y < 480; ++y) {
            for (int x = 0; x < 640; ++x) {
                fb.setPixel(x, y, 0xFF000000U |
                                    (static_cast<std::uint32_t>(x * 31 + y * 17) & 0x00FFFFFFU));
            }
        }
        // presentGuestBuffer 1:1 copy (fast path) keeps every pixel.
        std::vector<std::uint32_t> src(640U * 480U);
        for (int i = 0; i < 640 * 480; ++i) {
            src[static_cast<std::size_t>(i)] =
                0xFF000000U | (static_cast<std::uint32_t>(i * 2654435761U) & 0x00FFFFFFU);
        }
        Framebuffer fbGuest(640, 480);
        fbGuest.presentGuestBuffer(src.data(), 640, 480);
        CHECK(fbGuest.guestActive());
        bool same = true;
        for (int i = 0; i < 640 * 480; ++i) {
            if (fbGuest.data()[i] != src[static_cast<std::size_t>(i)]) {
                same = false;
                break;
            }
        }
        CHECK(same);
        // Scaled presentGuestBuffer (320x240 -> 640x480) matches the reference.
        std::vector<std::uint32_t> small(320U * 240U);
        for (int i = 0; i < 320 * 240; ++i) {
            small[static_cast<std::size_t>(i)] =
                0xFF000000U | static_cast<std::uint32_t>(i & 0xFFFFFF);
        }
        Framebuffer fbSmall(640, 480);
        fbSmall.presentGuestBuffer(small.data(), 320, 240);
        bool scaledOk = true;
        for (int y = 0; y < 480 && scaledOk; ++y) {
            const std::uint32_t sy =
                static_cast<std::uint32_t>((static_cast<std::uint64_t>(y) * 240U) / 480U);
            for (int x = 0; x < 640; ++x) {
                const std::uint32_t sx =
                    static_cast<std::uint32_t>((static_cast<std::uint64_t>(x) * 320U) / 640U);
                if (fbSmall.getPixel(x, y) != small[static_cast<std::size_t>(sy) * 320U + sx]) {
                    scaledOk = false;
                    break;
                }
            }
        }
        CHECK(scaledOk);
        // copyScaledTo 1:1 (fast path) and scaled (precomputed column table).
        std::vector<std::uint32_t> out(640U * 480U);
        fb.copyScaledTo(out.data(), 640, 480);
        same = true;
        for (int i = 0; i < 640 * 480; ++i) {
            if (out[static_cast<std::size_t>(i)] != fb.getPixel(i % 640, i / 640)) {
                same = false;
                break;
            }
        }
        CHECK(same);
        std::vector<std::uint32_t> wide(854U * 480U);
        fb.copyScaledTo(wide.data(), 854, 480);
        bool wideOk = true;
        for (int y = 0; y < 480 && wideOk; ++y) {
            for (int x = 0; x < 854; ++x) {
                const int sx = static_cast<int>((static_cast<long long>(x) * 640) / 854);
                if (wide[static_cast<std::size_t>(y) * 854U + static_cast<std::size_t>(x)] !=
                    fb.getPixel(sx, y)) {
                    wideOk = false;
                    break;
                }
            }
        }
        CHECK(wideOk);
        // Bilinear (precomputed column table) matches the reference formula.
        auto lerpRef = [](std::uint32_t a, std::uint32_t b, int weight) {
            const std::uint32_t w = static_cast<std::uint32_t>(std::clamp(weight, 0, 256));
            const std::uint32_t inv = 256U - w;
            const std::uint32_t lowA = a & 0x00FF00FFU;
            const std::uint32_t highA = (a >> 8) & 0x00FF00FFU;
            const std::uint32_t lowB = b & 0x00FF00FFU;
            const std::uint32_t highB = (b >> 8) & 0x00FF00FFU;
            const std::uint32_t low =
                ((lowA * inv + lowB * w + 0x00800080U) >> 8) & 0x00FF00FFU;
            const std::uint32_t high =
                ((highA * inv + highB * w + 0x00800080U) >> 8) & 0x00FF00FFU;
            return low | (high << 8);
        };
        std::vector<std::uint32_t> bil(854U * 480U);
        fb.copyScaledToFiltered(bil.data(), 854, 480, FilterMode::Bilinear);
        bool bilOk = true;
        for (int y = 0; y < 480 && bilOk; ++y) {
            long long srcYf = (static_cast<long long>(2 * y + 1) * 480 * 128) / 480 - 128;
            if (srcYf < 0) srcYf = 0;
            const long long maxYf = static_cast<long long>(480 - 1) * 256;
            if (srcYf > maxYf) srcYf = maxYf;
            const int y0 = static_cast<int>(srcYf >> 8);
            const int fy = static_cast<int>(srcYf & 0xFF);
            const int y1 = std::min(y0 + 1, 480 - 1);
            for (int x = 0; x < 854; ++x) {
                long long srcXf = (static_cast<long long>(2 * x + 1) * 640 * 128) / 854 - 128;
                if (srcXf < 0) srcXf = 0;
                const long long maxXf = static_cast<long long>(640 - 1) * 256;
                if (srcXf > maxXf) srcXf = maxXf;
                const int x0 = static_cast<int>(srcXf >> 8);
                const int fx = static_cast<int>(srcXf & 0xFF);
                const int x1 = std::min(x0 + 1, 640 - 1);
                const std::uint32_t top = lerpRef(fb.getPixel(x0, y0), fb.getPixel(x1, y0), fx);
                const std::uint32_t bottom = lerpRef(fb.getPixel(x0, y1), fb.getPixel(x1, y1), fx);
                if (bil[static_cast<std::size_t>(y) * 854U + static_cast<std::size_t>(x)] !=
                    lerpRef(top, bottom, fy)) {
                    bilOk = false;
                    break;
                }
            }
        }
        CHECK(bilOk);
        // Sharpen still runs after the bilinear base pass (opaque output).
        std::vector<std::uint32_t> sharp(854U * 480U);
        fb.copyScaledToFiltered(sharp.data(), 854, 480, FilterMode::Sharpen);
        bool sharpOpaque = true;
        bool sharpDiffers = false;
        for (std::size_t i = 0; i < sharp.size(); ++i) {
            if ((sharp[i] >> 24) != 0xFFU) sharpOpaque = false;
            if (sharp[i] != bil[i]) sharpDiffers = true;
        }
        CHECK(sharpOpaque);
        CHECK(sharpDiffers);
    }

    // --- 6) flushToFramebuffer direct path (alpha promotion in place) ----
    {
        GuestMemory fmem(kGuestRamSize);
        Nv2a2D nv2a(static_cast<std::size_t>(kGuestRamSize));
        fmem.attachNv2a(&nv2a);
        Framebuffer fbuf(640, 480);
        constexpr std::uint32_t kOff = 0x00800000U;
        CHECK(putGuest32(fmem, kOff + 0U, 0x00123456U));
        CHECK(putGuest32(fmem, kOff + 4U, 0x80ABCDEFU));
        CHECK(putGuest32(fmem, kOff + (640U * 479U + 639U) * 4U, 0x00010203U));
        CHECK(putGuest32(fmem, kNv2aRegPcrtcStart, kOff));
        CHECK(nv2a.flushToFramebuffer(fmem, fbuf));
        CHECK(fbuf.guestActive());
        CHECK(fbuf.getPixel(0, 0) == 0xFF123456U);
        CHECK(fbuf.getPixel(1, 0) == 0x80ABCDEFU);
        CHECK(fbuf.getPixel(639, 479) == 0xFF010203U);
        // Frame interpolation blends 50:50 with the previous frame in place.
        // (The first blended flush only records the previous frame.)
        fbuf.setFrameInterpolation(true);
        CHECK(putGuest32(fmem, kOff + 0U, 0x00224466U));
        CHECK(nv2a.flushToFramebuffer(fmem, fbuf));
        CHECK(fbuf.getPixel(0, 0) == 0xFF224466U);
        CHECK(putGuest32(fmem, kOff + 0U, 0x00336699U));
        CHECK(nv2a.flushToFramebuffer(fmem, fbuf));
        const std::uint32_t a = 0xFF224466U;
        const std::uint32_t b = 0xFF336699U;
        CHECK(fbuf.getPixel(0, 0) == ((((a ^ b) & 0xFEFEFEFEU) >> 1) + (a & b)));
        fbuf.setFrameInterpolation(false);
    }
}

// ---------------------------------------------------------------------------
// Phase 17: GLES 3.0 GPU 3D draw-call offload — drawlist recording, serialisation,
// texture snapshots, overflow/unsupported fallback and guest readback watch.
// ---------------------------------------------------------------------------

void testPhase17GpuDrawlistOffload() {
    auto setTriColor = [](PgraphVertex& v, float r, float g, float b) {
        v.r = r;
        v.g = g;
        v.b = b;
        v.a = 1.0F;
    };
    auto makeTriangle = [&setTriColor](float ox, float oy, float z, float r, float g, float b) {
        PgraphVertex a;
        PgraphVertex bb;
        PgraphVertex c;
        a.x = ox + 10.0F;
        a.y = oy + 10.0F;
        bb.x = ox + 110.0F;
        bb.y = oy + 10.0F;
        c.x = ox + 10.0F;
        c.y = oy + 110.0F;
        a.z = bb.z = c.z = z;
        setTriColor(a, r, g, b);
        setTriColor(bb, r, g, b);
        setTriColor(c, r, g, b);
        return std::array<PgraphVertex, 3>{a, bb, c};
    };
    auto configureClear = [](Nv2aPgraph& pg, GuestMemory& memory, std::uint32_t color,
                             std::uint32_t zvalue) {
        pg.processMethod(kNv097SetColorClearValue, color, memory);
        pg.processMethod(kNv097SetZStencilClearValue, zvalue, memory);
        pg.processMethod(kNv097SetClearRectHorizontal, 0U | (639U << 16), memory);
        pg.processMethod(kNv097SetClearRectVertical, 0U | (479U << 16), memory);
    };
    auto surfaceDiff = [](const Nv2aPgraph& a, const Nv2aPgraph& b) {
        std::uint32_t diff = 0;
        for (std::uint32_t y = 0; y < kNv2aPgraphHeight; ++y) {
            for (std::uint32_t x = 0; x < kNv2aPgraphWidth; ++x) {
                if (a.colorPixel(x, y) != b.colorPixel(x, y)) {
                    ++diff;
                }
            }
        }
        return diff;
    };
    auto depthDiff = [](const Nv2aPgraph& a, const Nv2aPgraph& b) {
        std::uint32_t diff = 0;
        for (std::uint32_t y = 0; y < kNv2aPgraphHeight; ++y) {
            for (std::uint32_t x = 0; x < kNv2aPgraphWidth; ++x) {
                if (a.depthPixel(x, y) != b.depthPixel(x, y)) {
                    ++diff;
                }
            }
        }
        return diff;
    };

    // --- 1) Capture disabled (default): no recording, zero output change ---
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
        CHECK(!pg.gpuDrawCapture());
        CHECK(!pg.gpuDrawOffload());
        configureClear(pg, memory, 0x00102030U, 0xFFFFFF00U);
        pg.processMethod(kNv097ClearSurface, 0x000000F1U, memory);
        const auto tri = makeTriangle(0.0F, 0.0F, 0.5F, 1.0F, 0.0F, 0.0F);
        pg.drawTriangle(tri[0], tri[1], tri[2]);
        CHECK(pg.gpuDrawList().empty());
        CHECK(pg.gpuDrawTextures().empty());
        CHECK(!pg.gpuFrameCaptured());
        CHECK(pg.colorPixel(0U, 0U) == 0xFF102030U);
        CHECK(pg.colorPixel(20U, 20U) == 0xFFFF0000U);
        CHECK(pg.stats().clearCalls == 1U);
        CHECK(pg.stats().triangles == 1U);
    }

    // --- 2) Capture-only: drawlist state matches the CPU rasteriser exactly ---
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph ref(static_cast<std::size_t>(kGuestRamSize));
        Nv2aPgraph cap(static_cast<std::size_t>(kGuestRamSize));
        cap.setGpuDrawCapture(true);
        CHECK(cap.gpuDrawCapture());
        CHECK(!cap.gpuDrawOffload());
        for (Nv2aPgraph* pg : {&ref, &cap}) {
            configureClear(*pg, memory, 0x00112233U, 0xFFFFFF00U);
            pg->processMethod(kNv097SetSurfaceFormat,
                              0x00000128U, memory);  // A8R8G8B8 | Z24S8 | PITCH
            pg->processMethod(kNv097SetSurfacePitch, 0x00000A00U | (0x00000A00U << 16), memory);
            pg->processMethod(kNv097ClearSurface, 0x000000F1U, memory);
            pg->processMethod(kNv097SetDepthTestEnable, 1U, memory);
            pg->processMethod(kNv097SetDepthFunc, 0x0203U, memory);  // LEQUAL
            pg->processMethod(kNv097SetDepthMask, 1U, memory);
            pg->processMethod(kNv097SetColorMask, kNv097ColorMaskAll, memory);
        }
        const auto nearTri = makeTriangle(0.0F, 0.0F, 0.25F, 1.0F, 0.0F, 0.0F);
        const auto farTri = makeTriangle(0.0F, 0.0F, 0.75F, 0.0F, 1.0F, 0.0F);
        for (Nv2aPgraph* pg : {&ref, &cap}) {
            pg->drawTriangle(nearTri[0], nearTri[1], nearTri[2]);
            pg->drawTriangle(farTri[0], farTri[1], farTri[2]);  // rejected by LEQUAL
        }
        // Capture-only output is bit-identical to capture-off output.
        CHECK(surfaceDiff(ref, cap) == 0U);
        CHECK(depthDiff(ref, cap) == 0U);
        CHECK(ref.stats().triangles == cap.stats().triangles);
        CHECK(ref.stats().shadedPixels == cap.stats().shadedPixels);
        CHECK(ref.stats().clearCalls == cap.stats().clearCalls);
        CHECK(cap.gpuDrawList().size() == 3U);  // 1 clear + 2 triangles
        CHECK(!cap.gpuDrawListFailed());
        CHECK(!cap.gpuDrawListOverflowed());
        CHECK(cap.gpuFrameCaptured());

        const PgraphDrawCommand& clear = cap.gpuDrawList()[0];
        CHECK(clear.type == PgraphDrawCommand::Type::Clear);
        CHECK(clear.x0 == 0U && clear.y0 == 0U && clear.x1 == 639U && clear.y1 == 479U);
        CHECK(clear.color == 0xFF112233U);
        CHECK(clear.clearFlags == 3U);  // colour + depth
        CHECK(clear.channelMask == 0x0FU);  // R | G | B | A
        CHECK(std::fabs(clear.depth - 1.0F) < 1e-6F);

        const PgraphDrawCommand& tri = cap.gpuDrawList()[1];
        CHECK(tri.type == PgraphDrawCommand::Type::Triangle);
        CHECK(tri.v[0].x == nearTri[0].x && tri.v[0].y == nearTri[0].y && tri.v[0].z == 0.25F);
        CHECK(tri.v[1].x == nearTri[1].x && tri.v[1].y == nearTri[1].y);
        CHECK(tri.v[2].x == nearTri[2].x && tri.v[2].y == nearTri[2].y);
        CHECK(tri.v[0].r == 1.0F && tri.v[0].g == 0.0F && tri.v[0].b == 0.0F && tri.v[0].a == 1.0F);
        CHECK(tri.clipX0 == 0U && tri.clipY0 == 0U && tri.clipX1 == 640U && tri.clipY1 == 480U);
        CHECK(tri.depthTest == 1U);
        CHECK(tri.depthFunc == 3U);  // GL_LEQUAL (0x203 - 0x200)
        CHECK(tri.depthMask == 1U);
        CHECK(tri.colorMask == 7U);  // R | G | B
        CHECK(tri.textureIndex == 0xFFFFU);
        CHECK(tri.textureBilinear == 0U);
        // The rejected far triangle was still recorded with its own vertex data;
        // the GPU depth test rejects it exactly like the CPU rasteriser.
        CHECK(cap.gpuDrawList()[2].v[0].z == 0.75F);

        // State changes are captured per triangle: GREATER, no depth write,
        // red-only colour mask and a clipped surface rectangle.
        cap.processMethod(kNv097SetDepthFunc, 0x0204U, memory);  // GREATER
        cap.processMethod(kNv097SetDepthMask, 0U, memory);
        cap.processMethod(kNv097SetColorMask, kNv097ColorMaskRed, memory);
        cap.processMethod(kNv097SetSurfaceClipHorizontal, 4U | (100U << 16), memory);
        cap.processMethod(kNv097SetSurfaceClipVertical, 6U | (80U << 16), memory);
        const auto blueTri = makeTriangle(0.0F, 0.0F, 0.10F, 0.0F, 0.0F, 1.0F);
        cap.drawTriangle(blueTri[0], blueTri[1], blueTri[2]);
        CHECK(cap.gpuDrawList().size() == 4U);
        const PgraphDrawCommand& last = cap.gpuDrawList()[3];
        CHECK(last.depthFunc == 4U);  // GL_GREATER
        CHECK(last.depthMask == 0U);
        CHECK(last.colorMask == 1U);  // red only
        CHECK(last.clipX0 == 4U && last.clipY0 == 6U && last.clipX1 == 104U && last.clipY1 == 86U);
        CHECK(cap.colorPixel(20U, 20U) == 0xFFFF0000U);  // CPU reference unchanged
        // reset() drops the list/flags but keeps the capture configuration.
        cap.reset();
        CHECK(cap.gpuDrawList().empty());
        CHECK(!cap.gpuFrameCaptured());
        CHECK(cap.gpuDrawCapture());
    }

    // --- 3) Sub-rectangle clears (the nxdk debug-text runs) + channel masks ---
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph ref(static_cast<std::size_t>(kGuestRamSize));
        Nv2aPgraph cap(static_cast<std::size_t>(kGuestRamSize));
        cap.setGpuDrawCapture(true);
        for (Nv2aPgraph* pg : {&ref, &cap}) {
            configureClear(*pg, memory, 0x00102030U, 0xFFFFFF00U);
            pg->clear(0x000000F0U);  // full-screen colour clear
            pg->processMethod(kNv097SetClearRectHorizontal, 20U | (26U << 16), memory);
            pg->processMethod(kNv097SetClearRectVertical, 25U | (26U << 16), memory);
            pg->processMethod(kNv097SetColorClearValue, 0x00FFFFFFU, memory);
            pg->clear(0x000000F0U);  // white text run (R|G|B|A)
        }
        CHECK(cap.gpuDrawList().size() == 2U);
        const PgraphDrawCommand& run = cap.gpuDrawList()[1];
        CHECK(run.type == PgraphDrawCommand::Type::Clear);
        CHECK(run.x0 == 20U && run.y0 == 25U && run.x1 == 26U && run.y1 == 26U);
        CHECK(run.color == 0xFFFFFFFFU);
        CHECK(run.clearFlags == 1U);  // colour only (no depth)
        CHECK(run.channelMask == 0x0FU);
        CHECK(surfaceDiff(ref, cap) == 0U);
        CHECK(ref.colorPixel(22U, 25U) == 0xFFFFFFFFU);
        CHECK(ref.colorPixel(19U, 25U) == 0xFF102030U);
        // Partial channel clear: R|G only keeps blue from the destination.
        cap.processMethod(kNv097SetColorClearValue, 0x00FF8000U, memory);
        cap.clear(kNv097ClearSurfaceR | kNv097ClearSurfaceG);
        CHECK(cap.gpuDrawList().size() == 3U);
        const PgraphDrawCommand& partial = cap.gpuDrawList()[2];
        CHECK(partial.clearFlags == 1U);
        CHECK(partial.channelMask == 0x0BU);  // R | G | A (alpha forced opaque)
    }

    // --- 4) Offload skips CPU rasterisation and arms the readback watch ---
    {
        GuestMemory memory(kGuestRamSize);
        Nv2a2D nv2a(static_cast<std::size_t>(kGuestRamSize));
        memory.attachNv2a(&nv2a);
        Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
        pg.setGpuDrawOffload(true);
        CHECK(pg.gpuDrawCapture());
        CHECK(pg.gpuDrawOffload());
        pg.processMethod(kNv097SetSurfaceFormat, 0x00000128U, memory);
        pg.processMethod(kNv097SetSurfacePitch, 0x00000A00U | (0x00000A00U << 16), memory);
        pg.setColorDmaContext(0x000110D0U, 0x00204003U);
        configureClear(pg, memory, 0x00123456U, 0xFFFFFF00U);
        pg.clear(0x000000F1U);
        const auto tri = makeTriangle(0.0F, 0.0F, 0.5F, 0.0F, 1.0F, 0.0F);
        pg.drawTriangle(tri[0], tri[1], tri[2]);
        CHECK(pg.gpuDrawList().size() == 2U);
        CHECK(pg.gpuDrawList()[0].type == PgraphDrawCommand::Type::Clear);
        CHECK(pg.gpuDrawList()[1].type == PgraphDrawCommand::Type::Triangle);
        CHECK(pg.stats().clearCalls == 1U);
        CHECK(pg.stats().triangles == 1U);
        CHECK(pg.stats().shadedPixels == 0U);
        CHECK(pg.stats().guestPixelsWritten == 0U);
        CHECK(pg.colorPixel(0U, 0U) == 0xFF000000U);  // CPU surface never drawn
        CHECK(pg.guestSurfaceActive());
        CHECK(!pg.gpuReadbackRequested());
        // A guest read from the colour surface is detected as readback and
        // the guest surface itself was never written while offloaded.
        CHECK(guestRead32(memory, 0x00204000U) == 0U);
        CHECK(pg.gpuReadbackRequested());
        pg.clearGpuReadbackFlag();
        CHECK(!pg.gpuReadbackRequested());
        // Reads outside the watched colour surface are ignored.
        (void)guestRead32(memory, 0x00001000U);
        CHECK(!pg.gpuReadbackRequested());
        pg.setGpuDrawOffload(false);
        CHECK(!pg.gpuDrawOffload());
        CHECK(!pg.gpuDrawCapture());
    }

    // --- 5) Serialisation ("CGD1" stream) round-trip ---
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
        pg.setGpuDrawCapture(true);
        configureClear(pg, memory, 0x00A1B2C3U, 0xFFFFFF00U);
        pg.processMethod(kNv097SetDepthTestEnable, 1U, memory);
        pg.processMethod(kNv097SetDepthFunc, 0x0203U, memory);
        pg.processMethod(kNv097SetDepthMask, 1U, memory);
        auto tri = makeTriangle(12.0F, 34.0F, 0.375F, 0.25F, 0.5F, 0.75F);
        tri[0].u = 0.125F;
        tri[0].v = 0.875F;
        pg.drawTriangle(tri[0], tri[1], tri[2]);
        pg.clear(0x000000F0U);
        CHECK(pg.gpuDrawList().size() == 2U);
        const std::size_t need = pg.gpuDrawListSerializedSize();
        CHECK(need == 20U + 20U + 124U);
        std::vector<std::byte> small(need - 1U);
        CHECK(pg.serializeGpuDrawList(small.data(), small.size()) == 0U);
        std::vector<std::byte> buffer(need);
        CHECK(pg.serializeGpuDrawList(buffer.data(), buffer.size()) == need);
        auto readU32 = [&buffer](std::size_t off) {
            return static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(buffer[off])) |
                   (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(buffer[off + 1])) << 8) |
                   (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(buffer[off + 2])) << 16) |
                   (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(buffer[off + 3])) << 24);
        };
        auto readU16 = [&buffer](std::size_t off) {
            return static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(buffer[off])) |
                   (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(buffer[off + 1])) << 8);
        };
        auto readF32 = [&readU32](std::size_t off) {
            const std::uint32_t bits = readU32(off);
            float value = 0.0F;
            std::memcpy(&value, &bits, sizeof(value));
            return value;
        };
        CHECK(readU32(0) == kNv2aGpuDrawMagic);
        CHECK(readU32(4) == kNv2aGpuDrawVersion);
        CHECK(readU32(8) == 2U);   // command count
        CHECK(readU32(12) == 0U);  // texture count
        CHECK(readU32(16) == 0U);  // flags
        // Command 0: triangle (clear came second in the list order above).
        CHECK(std::to_integer<std::uint8_t>(buffer[20]) == 2U);
        CHECK(std::to_integer<std::uint8_t>(buffer[21]) == 3U);  // depth test + depth mask
        CHECK(std::to_integer<std::uint8_t>(buffer[22]) == 7U);  // colour mask RGB
        CHECK(std::to_integer<std::uint8_t>(buffer[23]) == 3U);  // LEQUAL
        CHECK(readU16(24) == 0U && readU16(26) == 0U && readU16(28) == 640U && readU16(30) == 480U);
        CHECK(readU16(32) == 0xFFFFU);  // no texture
        CHECK(readF32(36) == tri[0].x && readF32(40) == tri[0].y && readF32(44) == tri[0].z);
        CHECK(readF32(48) == 0.25F && readF32(52) == 0.5F && readF32(56) == 0.75F && readF32(60) == 1.0F);
        CHECK(readF32(64) == 0.125F && readF32(68) == 0.875F);
        CHECK(readF32(36 + 36) == tri[1].x);  // vertex 1 starts at +16+36
        CHECK(readF32(36 + 72) == tri[2].x);  // vertex 2 starts at +16+72
        // Command 1: clear (byte offset 20 + 124 = 144).
        CHECK(std::to_integer<std::uint8_t>(buffer[144]) == 1U);
        CHECK(std::to_integer<std::uint8_t>(buffer[145]) == 1U);  // colour only
        CHECK(std::to_integer<std::uint8_t>(buffer[146]) == 0x0FU);
        CHECK(readU16(148) == 0U && readU16(150) == 0U && readU16(152) == 639U && readU16(154) == 479U);
        CHECK(readU32(156) == 0xFFA1B2C3U);
        CHECK(readF32(160) == 1.0F);
    }

    // --- 6) Texture-0 snapshot (linear A8R8G8B8) + dedupe + bilinear flag ---
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph ref(static_cast<std::size_t>(kGuestRamSize));
        Nv2aPgraph cap(static_cast<std::size_t>(kGuestRamSize));
        cap.setGpuDrawCapture(true);
        constexpr std::uint32_t kTexAddr = 0x00910000U;
        const std::uint32_t texels[16] = {
            0xFFE03030U, 0xFF30C050U, 0xFF3050E0U, 0xFFE0C040U,
            0xFF30C0D0U, 0xFFD040C0U, 0xFFF0F0F0U, 0xFF808080U,
            0xFF102030U, 0xFF405060U, 0xFF708090U, 0xFFA0B0C0U,
            0xFFFF0000U, 0xFF00FF00U, 0xFF0000FFU, 0xFFFFFFFFU,
        };
        for (std::uint32_t i = 0; i < 16U; ++i) {
            CHECK(putGuest32(memory, kTexAddr + i * 4U, texels[i]));
        }
        for (Nv2aPgraph* pg : {&ref, &cap}) {
            configureClear(*pg, memory, 0xFF000000U, 0xFFFFFF00U);
            pg->processMethod(kNv097ClearSurface, 0x000000F0U, memory);
            pg->processMethod(kNv097SetTextureOffset, kTexAddr, memory);
            pg->processMethod(kNv097SetTextureFormat, (kNv097TextureColorLuImageA8R8G8B8 << 8) | (2U << 4), memory);
            pg->processMethod(kNv097SetTextureAddress, 1U, memory);
            pg->processMethod(kNv097SetTextureFilter, 0U, memory);
            pg->processMethod(kNv097SetTextureImageRect, (4U << 16) | 4U, memory);
            pg->processMethod(kNv097SetTextureControl0, kNv097TextureControl0Enable, memory);
            PgraphVertex a;
            PgraphVertex bb;
            PgraphVertex c;
            a.x = 20.0F; a.y = 20.0F; a.z = 0.5F; a.u = 0.0F; a.v = 0.0F;
            bb.x = 200.0F; bb.y = 20.0F; bb.z = 0.5F; bb.u = 1.0F; bb.v = 0.0F;
            c.x = 20.0F; c.y = 200.0F; c.z = 0.5F; c.u = 0.0F; c.v = 1.0F;
            a.r = a.g = a.b = 1.0F; a.a = 1.0F;
            bb.r = bb.g = bb.b = 1.0F; bb.a = 1.0F;
            c.r = c.g = c.b = 1.0F; c.a = 1.0F;
            pg->drawTriangle(a, bb, c, &memory);
            pg->drawTriangle(a, bb, c, &memory);  // second draw reuses the snapshot
        }
        CHECK(surfaceDiff(ref, cap) == 0U);
        CHECK(cap.gpuDrawTextures().size() == 1U);
        const PgraphGpuTexture& tex = cap.gpuDrawTextures()[0];
        CHECK(tex.width == 4U && tex.height == 4U);
        CHECK(tex.bilinear == 0U);
        CHECK(tex.rgba.size() == 64U);
        // Texel 0 = 0xFFE03030 -> R=E0, G=30, B=30, A=FF (opaque).
        CHECK(tex.rgba[0] == 0xE0U && tex.rgba[1] == 0x30U && tex.rgba[2] == 0x30U && tex.rgba[3] == 0xFFU);
        // Texel 15 (row 3, col 3) = 0xFFFFFFFF.
        CHECK(tex.rgba[63] == 0xFFU && tex.rgba[60] == 0xFFU);
        // Texel 12 (row 3, col 0) = 0xFFFF0000 -> R=FF, G=00, B=00.
        CHECK(tex.rgba[48] == 0xFFU && tex.rgba[49] == 0x00U && tex.rgba[50] == 0x00U);
        CHECK(cap.gpuDrawList().size() == 3U);  // 1 clear + 2 triangles
        const PgraphDrawCommand& tri = cap.gpuDrawList()[1];
        CHECK(tri.textureIndex == 0U);
        CHECK(tri.textureBilinear == 0U);
        CHECK(tri.v[0].u == 0.0F && tri.v[0].v == 0.0F && tri.v[1].u == 1.0F && tri.v[1].v == 0.0F);
        CHECK(cap.gpuDrawList()[2].textureIndex == 0U);
        // Serialisation includes the texture snapshot.
        std::vector<std::byte> buffer(cap.gpuDrawListSerializedSize());
        CHECK(cap.serializeGpuDrawList(buffer.data(), buffer.size()) == buffer.size());
        CHECK(buffer.size() == 20U + 8U + 64U + 20U + 124U * 2U);
        auto readU32 = [&buffer](std::size_t off) {
            return static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(buffer[off])) |
                   (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(buffer[off + 1])) << 8) |
                   (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(buffer[off + 2])) << 16) |
                   (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(buffer[off + 3])) << 24);
        };
        CHECK(readU32(12) == 1U);  // texture count
        CHECK(std::to_integer<std::uint8_t>(buffer[20]) == 4U && std::to_integer<std::uint8_t>(buffer[21]) == 0U);
        CHECK(std::to_integer<std::uint8_t>(buffer[22]) == 4U && std::to_integer<std::uint8_t>(buffer[23]) == 0U);
        CHECK(std::to_integer<std::uint8_t>(buffer[28]) == 0xE0U);
        // Linear filter sets the bilinear flag on a new snapshot.
        cap.processMethod(kNv097SetTextureFilter, kNv097TextureFilterLinearNibble << 24, memory);
        auto tri2 = makeTriangle(0.0F, 0.0F, 0.5F, 1.0F, 1.0F, 1.0F);
        tri2[0].u = 0.5F;
        cap.drawTriangle(tri2[0], tri2[1], tri2[2], &memory);
        CHECK(cap.gpuDrawTextures().size() == 2U);
        CHECK(cap.gpuDrawTextures()[1].bilinear == 1U);
        CHECK(cap.gpuDrawList().back().textureIndex == 1U);
        CHECK(cap.gpuDrawList().back().textureBilinear == 1U);
    }

    // --- 7) Unsupported draws fail the list and fall back to the CPU path ---
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
        pg.setGpuDrawOffload(true);
        // A non-passthrough register combiner chain cannot be compiled on GPU.
        pg.processMethod(kNv097SetCombinerControl, 1U, memory);
        CHECK(pg.registerCombinerEnabled());
        CHECK(!pg.registerCombinerIsDiffusePassthrough());
        const auto tri = makeTriangle(0.0F, 0.0F, 0.5F, 1.0F, 0.0F, 0.0F);
        pg.drawTriangle(tri[0], tri[1], tri[2]);
        CHECK(pg.gpuDrawListFailed());
        CHECK(!pg.gpuDrawOffload());  // CPU path restored for the rest of the frame
        CHECK(pg.gpuDrawList().empty());
        CHECK(pg.stats().shadedPixels > 0U);  // CPU rasteriser drew it
        CHECK((pg.colorPixel(20U, 20U) >> 16) >= 0xF0U);
        // Lines / points are unsupported too.
        Nv2aPgraph lines(static_cast<std::size_t>(kGuestRamSize));
        lines.setGpuDrawOffload(true);
        PgraphVertex a;
        PgraphVertex bb;
        a.x = 10.0F; a.y = 10.0F;
        bb.x = 50.0F; bb.y = 10.0F;
        lines.drawLine(a, bb);
        CHECK(lines.gpuDrawListFailed());
        CHECK(!lines.gpuDrawOffload());
        CHECK(lines.stats().lines == 1U);
        Nv2aPgraph points(static_cast<std::size_t>(kGuestRamSize));
        points.setGpuDrawOffload(true);
        points.drawPoint(a);
        CHECK(points.gpuDrawListFailed());
        CHECK(!points.gpuDrawOffload());
        CHECK(points.stats().points == 1U);
        // Un-snapshottable texture (DXT-style unknown format) falls back.
        Nv2aPgraph badTex(static_cast<std::size_t>(kGuestRamSize));
        badTex.setGpuDrawOffload(true);
        badTex.processMethod(kNv097SetTextureOffset, 0x00910000U, memory);
        badTex.processMethod(kNv097SetTextureFormat, (0x20U << 8) | (2U << 4), memory);
        badTex.processMethod(kNv097SetTextureImageRect, (4U << 16) | 4U, memory);
        badTex.processMethod(kNv097SetTextureControl0, kNv097TextureControl0Enable, memory);
        badTex.drawTriangle(tri[0], tri[1], tri[2], &memory);
        CHECK(badTex.gpuDrawListFailed());
        CHECK(!badTex.gpuDrawOffload());
        CHECK(badTex.gpuDrawTextures().empty());
    }

    // --- 8) Overflow cap (kNv2aGpuDrawMaxCommands) ---
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
        pg.setGpuDrawOffload(true);
        configureClear(pg, memory, 0x00223344U, 0xFFFFFF00U);
        for (std::uint32_t i = 0; i < kNv2aGpuDrawMaxCommands; ++i) {
            pg.clear(0x000000F0U);
        }
        CHECK(pg.gpuDrawList().size() == kNv2aGpuDrawMaxCommands);
        CHECK(!pg.gpuDrawListOverflowed());
        CHECK(!pg.gpuDrawListFailed());
        CHECK(pg.gpuDrawOffload());
        CHECK(pg.colorPixel(0U, 0U) == 0xFF000000U);  // all clears were offloaded
        pg.clear(0x000000F0U);  // exceeds the cap -> overflow + fallback
        CHECK(pg.gpuDrawListOverflowed());
        CHECK(pg.gpuDrawListFailed());
        CHECK(!pg.gpuDrawOffload());  // failure restores the CPU path
        CHECK(pg.gpuDrawList().size() == kNv2aGpuDrawMaxCommands);
        CHECK(pg.colorPixel(0U, 0U) == 0xFF223344U);  // this clear ran on CPU

        // --- 9) GuestMemory readback watch incl. the Shadow RAM alias ---
        GuestMemory watched(kGuestRamSize);
        std::atomic<bool> flag{false};
        watched.watchReads(0x00200000U, 0x00201000U, &flag);
        (void)guestRead32(watched, 0x00001000U);
        CHECK(!flag.load());
        (void)guestRead32(watched, 0xF0200000U);  // Shadow RAM alias of 0x00200000
        CHECK(flag.load());
        flag.store(false);
        watched.clearReadWatch();
        (void)guestRead32(watched, 0x00200000U);
        CHECK(!flag.load());
        // Writes never trigger the read watch.
        watched.watchReads(0x00200000U, 0x00201000U, &flag);
        CHECK(putGuest32(watched, 0x00200000U, 0x12345678U));
        CHECK(!flag.load());
    }

    // --- 10) RuntimeSession renderGpuDrawList API ---
    {
        const std::vector<std::byte> xbeBytes = buildRunnableXbe({std::byte{0xF4}}, {49}, {});
        const MemoryReader reader(spanOf(xbeBytes));
        Framebuffer fb(640, 480);
        RuntimeSession session;
        session.attachFramebuffer(&fb);
        CHECK(session.start(reader, "gpu-drawlist-demo.xbe"));
        while (session.step(1000)) {
        }
        CHECK(session.result().halted);
        CHECK(!session.gpuDrawOffloadEnabled());
        session.setGpuDrawOffload(true);
        CHECK(session.gpuDrawOffloadEnabled());
        session.pgraph().processMethod(kNv097SetSurfaceFormat, 0x00000128U, session.memory());
        session.pgraph().processMethod(kNv097SetSurfacePitch, 0x00000A00U | (0x00000A00U << 16),
                                       session.memory());
        session.pgraph().setColorDmaContext(0x000110D0U, 0x00204003U);
        session.pgraph().processMethod(kNv097SetColorClearValue, 0x00123456U, session.memory());
        session.pgraph().processMethod(kNv097SetClearRectHorizontal, 0U | (639U << 16),
                                       session.memory());
        session.pgraph().processMethod(kNv097SetClearRectVertical, 0U | (479U << 16),
                                       session.memory());
        session.pgraph().clear(0x000000F0U);
        std::vector<std::byte> out(4096);
        int written = session.renderGpuDrawList(out.data(), out.size());
        CHECK(written == 40);  // header (20) + one clear (20)
        CHECK(session.renderGpuDrawList(out.data(), out.size()) == 0);  // list reset
        // Guest framebuffer readback -> fatal fallback (-4 readback) and offload disabled.
        session.pgraph().clear(0x000000F0U);
        CHECK(guestRead32(session.memory(), 0x00204000U) == 0U);
        CHECK(session.renderGpuDrawList(out.data(), out.size()) == -4);
        CHECK(std::string(nv2aGpuDrawPullReason(-4)) == "readback");
        CHECK(!nv2aGpuDrawPullTransient(-4));
        CHECK(!session.gpuDrawOffloadEnabled());
        // Phase 19 hotfix: buffer too small is transient (-3 bufsize): the
        // frame list is kept and the offload stays armed so a grown buffer
        // retries the same frame without losing the GPU path.
        session.setGpuDrawOffload(true);
        session.pgraph().clear(0x000000F0U);
        CHECK(session.renderGpuDrawList(out.data(), 8) == -3);
        CHECK(std::string(nv2aGpuDrawPullReason(-3)) == "bufsize");
        CHECK(nv2aGpuDrawPullTransient(-3));
        CHECK(session.gpuDrawOffloadEnabled());
        CHECK(session.pgraph().gpuFrameCaptured());
        CHECK(session.pgraph().gpuDrawList().size() == 1U);
        CHECK(session.renderGpuDrawList(out.data(), out.size()) == 40);  // header + clear
        CHECK(session.renderGpuDrawList(out.data(), out.size()) == 0);   // list reset after success
        // Disabling restores the ordinary CPU sync path (the next clear is
        // rasterised/cleared on the CPU again).
        session.setGpuDrawOffload(false);
        session.pgraph().clear(0x000000F0U);
        CHECK(session.pgraph().colorPixel(0U, 0U) == 0xFF123456U);
        CHECK(session.syncFramebuffer());
        // syncFramebuffer with offload active but no captured commands (2D path)
        // still copies the guest framebuffer normally.
        session.setGpuDrawOffload(true);
        CHECK(session.syncFramebuffer());
        CHECK(session.renderGpuDrawList(out.data(), out.size()) == 0);
    }
}

// ---------------------------------------------------------------------------
// Phase 18: GPU drawlist batch plan — adjacent same-state CLEARs collapse into
// one ClearQuads draw, full-surface clears stay fast glClear, adjacent
// same-state triangles collapse into one Triangles draw, and the command order
// is never changed.
// ---------------------------------------------------------------------------

void testPhase18GpuBatchPlan() {
    auto clearCmd = [](std::uint16_t x0, std::uint16_t y0, std::uint16_t x1, std::uint16_t y1,
                       std::uint32_t color, float depth, std::uint8_t flags, std::uint8_t mask) {
        PgraphDrawCommand c;
        c.type = PgraphDrawCommand::Type::Clear;
        c.x0 = x0;
        c.y0 = y0;
        c.x1 = x1;
        c.y1 = y1;
        c.color = color;
        c.depth = depth;
        c.clearFlags = flags;
        c.channelMask = mask;
        return c;
    };
    auto triCmd = [](float ox, float clipX0, std::uint8_t depthTest, std::uint8_t depthFunc,
                     std::uint8_t depthMask, std::uint8_t colorMask, std::uint16_t textureIndex,
                     std::uint8_t bilinear) {
        PgraphDrawCommand c;
        c.type = PgraphDrawCommand::Type::Triangle;
        for (int i = 0; i < 3; ++i) {
            c.v[i].x = ox + static_cast<float>(i) * 10.0F;
            c.v[i].y = 10.0F + static_cast<float>(i) * 10.0F;
            c.v[i].z = 0.5F;
            c.v[i].r = 1.0F;
            c.v[i].g = 0.5F;
            c.v[i].b = 0.25F;
            c.v[i].a = 1.0F;
        }
        c.clipX0 = clipX0;
        c.clipY0 = 0U;
        c.clipX1 = 640U;
        c.clipY1 = 480U;
        c.depthTest = depthTest;
        c.depthFunc = depthFunc;
        c.depthMask = depthMask;
        c.colorMask = colorMask;
        c.textureIndex = textureIndex;
        c.textureBilinear = bilinear;
        return c;
    };
    auto isNoop = [](const PgraphDrawCommand& c) {
        if (c.type == PgraphDrawCommand::Type::Clear) {
            const bool color = (c.clearFlags & 1U) != 0U;
            const bool depth = (c.clearFlags & 2U) != 0U;
            return (!color && !depth) || c.x1 < c.x0 || c.y1 < c.y0;
        }
        if (c.type == PgraphDrawCommand::Type::Triangle) {
            return c.clipX1 <= c.clipX0 || c.clipY1 <= c.clipY0;
        }
        return true;
    };
    // Walks the plan and checks that it covers every non-no-op command exactly
    // once, in order, with a matching state (the semantic contract of the
    // batched GL renderer).
    auto verifyPlan = [&isNoop](const std::vector<PgraphDrawCommand>& commands,
                                const std::vector<PgraphGpuBatch>& plan) {
        std::size_t next = 0;
        for (const PgraphGpuBatch& batch : plan) {
            while (next < commands.size() && isNoop(commands[next])) {
                ++next;
            }
            CHECK(batch.commandCount > 0U);
            CHECK(next == batch.firstCommand);
            if (next != batch.firstCommand) {
                return;
            }
            for (std::uint32_t k = 0; k < batch.commandCount; ++k) {
                while (next < commands.size() && isNoop(commands[next])) {
                    ++next;
                }
                CHECK(next < commands.size());
                if (next >= commands.size()) {
                    return;
                }
                const PgraphDrawCommand& c = commands[next];
                if (batch.kind == PgraphGpuBatchKind::Triangles) {
                    CHECK(c.type == PgraphDrawCommand::Type::Triangle);
                    CHECK(batch.clipX0 == c.clipX0 && batch.clipY0 == c.clipY0 &&
                          batch.clipX1 == c.clipX1 && batch.clipY1 == c.clipY1);
                    CHECK(batch.depthTest == c.depthTest && batch.depthFunc == c.depthFunc &&
                          batch.depthMask == c.depthMask && batch.colorMask == c.colorMask);
                    CHECK(batch.textureIndex == c.textureIndex &&
                          batch.textureBilinear == c.textureBilinear &&
                          batch.textureReplace == c.textureReplace);
                } else {
                    CHECK(c.type == PgraphDrawCommand::Type::Clear);
                    CHECK(batch.clearFlags == c.clearFlags && batch.channelMask == c.channelMask &&
                          batch.clearColor == c.color);
                    CHECK(batch.clearDepth == c.depth);
                }
                ++next;
            }
        }
        while (next < commands.size() && isNoop(commands[next])) {
            ++next;
        }
        CHECK(next == commands.size());
    };

    // --- 1) Empty plan ---
    CHECK(planGpuDrawBatches({}).empty());
    {
        PgraphDrawCommand unknown;
        unknown.type = static_cast<PgraphDrawCommand::Type>(9);
        CHECK(planGpuDrawBatches({unknown}).empty());
    }

    // --- 2) Consecutive same-state partial clears collapse into one batch ---
    {
        const std::vector<PgraphDrawCommand> commands = {
            clearCmd(10, 20, 14, 24, 0xFFFFFFFFU, 1.0F, 1U, 0x0FU),
            clearCmd(30, 20, 34, 24, 0xFFFFFFFFU, 1.0F, 1U, 0x0FU),
            clearCmd(50, 20, 54, 24, 0xFFFFFFFFU, 1.0F, 1U, 0x0FU),
        };
        const std::vector<PgraphGpuBatch> plan = planGpuDrawBatches(commands);
        CHECK(plan.size() == 1U);
        CHECK(plan[0].kind == PgraphGpuBatchKind::ClearQuads);
        CHECK(plan[0].firstCommand == 0U);
        CHECK(plan[0].commandCount == 3U);
        CHECK(plan[0].clearFlags == 1U);
        CHECK(plan[0].channelMask == 0x0FU);
        CHECK(plan[0].clearColor == 0xFFFFFFFFU);
        CHECK(plan[0].clearDepth == 1.0F);
        verifyPlan(commands, plan);
    }

    // --- 3) Every state change splits the clear run ---
    {
        const std::vector<PgraphDrawCommand> commands = {
            clearCmd(0, 0, 9, 9, 0xFFFFFFFFU, 1.0F, 1U, 0x0FU),
            clearCmd(0, 10, 9, 19, 0xFFFFFFFFU, 1.0F, 1U, 0x0FU),   // same run (count 2)
            clearCmd(0, 20, 9, 29, 0xFF00FF00U, 1.0F, 1U, 0x0FU),   // colour changed
            clearCmd(0, 30, 9, 39, 0xFF00FF00U, 1.0F, 1U, 0x07U),   // mask changed
            clearCmd(0, 40, 9, 49, 0xFF00FF00U, 1.0F, 3U, 0x07U),   // depth flag added
            clearCmd(0, 50, 9, 59, 0xFF00FF00U, 0.5F, 3U, 0x07U),   // depth value changed
            clearCmd(0, 60, 9, 69, 0xFF00FF00U, 0.5F, 3U, 0x07U),   // same run (count 2)
            clearCmd(0, 70, 9, 79, 0xFF00FF00U, 0.5F, 2U, 0x07U),   // colour flag dropped
        };
        const std::vector<PgraphGpuBatch> plan = planGpuDrawBatches(commands);
        CHECK(plan.size() == 6U);
        CHECK(plan[0].commandCount == 2U);
        CHECK(plan[1].commandCount == 1U);
        CHECK(plan[1].clearColor == 0xFF00FF00U);
        CHECK(plan[2].channelMask == 0x07U);
        CHECK(plan[3].clearFlags == 3U);
        CHECK(plan[4].clearDepth == 0.5F);
        CHECK(plan[4].commandCount == 2U);
        CHECK(plan[5].clearFlags == 2U);
        for (const PgraphGpuBatch& batch : plan) {
            CHECK(batch.kind == PgraphGpuBatchKind::ClearQuads);
        }
        verifyPlan(commands, plan);
    }

    // --- 4) Full-surface clears are fast single glClear batches ---
    {
        const std::vector<PgraphDrawCommand> commands = {
            clearCmd(0, 0, 639, 479, 0xFF102030U, 1.0F, 3U, 0x0FU),  // FullClear (colour+depth)
            clearCmd(10, 10, 20, 20, 0xFFFFFFFFU, 1.0F, 1U, 0x0FU),  // ClearQuads
            clearCmd(30, 10, 40, 20, 0xFFFFFFFFU, 1.0F, 1U, 0x0FU),  // merged with previous
            clearCmd(0, 0, 639, 479, 0x00000000U, 0.0F, 1U, 0x0FU),  // FullClear colour only
            clearCmd(0, 0, 639, 479, 0x00000000U, 0.25F, 2U, 0x00U),  // FullClear depth only
            clearCmd(0, 0, 639, 479, 0xFF445566U, 1.0F, 1U, 0x01U),  // partial mask -> quad
            clearCmd(0, 0, 639, 479, 0xFF445566U, 1.0F, 1U, 0x01U),  // merged with previous
        };
        const std::vector<PgraphGpuBatch> plan = planGpuDrawBatches(commands);
        CHECK(plan.size() == 5U);
        CHECK(plan[0].kind == PgraphGpuBatchKind::FullClear);
        CHECK(plan[0].commandCount == 1U);
        CHECK(plan[0].clearFlags == 3U);
        CHECK(plan[1].kind == PgraphGpuBatchKind::ClearQuads);
        CHECK(plan[1].firstCommand == 1U);
        CHECK(plan[1].commandCount == 2U);
        CHECK(plan[2].kind == PgraphGpuBatchKind::FullClear);
        CHECK(plan[2].clearFlags == 1U);
        CHECK(plan[3].kind == PgraphGpuBatchKind::FullClear);
        CHECK(plan[3].clearFlags == 2U);
        CHECK(plan[4].kind == PgraphGpuBatchKind::ClearQuads);
        CHECK(plan[4].firstCommand == 5U);
        CHECK(plan[4].commandCount == 2U);
        CHECK(plan[4].channelMask == 0x01U);
        verifyPlan(commands, plan);
    }

    // --- 5) Adjacent same-state triangles collapse; state changes split ---
    {
        const std::vector<PgraphDrawCommand> commands = {
            triCmd(0.0F, 0U, 1U, 3U, 1U, 7U, 0xFFFFU, 0U),
            triCmd(100.0F, 0U, 1U, 3U, 1U, 7U, 0xFFFFU, 0U),   // same run (count 2)
            triCmd(200.0F, 10U, 1U, 3U, 1U, 7U, 0xFFFFU, 0U),  // clip changed
            triCmd(300.0F, 10U, 1U, 1U, 1U, 7U, 0xFFFFU, 0U),  // depthFunc changed
            triCmd(400.0F, 10U, 0U, 1U, 1U, 7U, 0xFFFFU, 0U),  // depthTest dropped
            triCmd(500.0F, 10U, 0U, 1U, 1U, 7U, 0xFFFFU, 0U),  // same run (count 2)
            triCmd(600.0F, 10U, 0U, 1U, 0U, 7U, 0xFFFFU, 0U),  // depthMask dropped
            triCmd(700.0F, 10U, 0U, 1U, 0U, 3U, 0xFFFFU, 0U),  // colour mask changed
            triCmd(800.0F, 10U, 0U, 1U, 0U, 3U, 0U, 0U),       // texture bound
            triCmd(900.0F, 10U, 0U, 1U, 0U, 3U, 0U, 0U),       // same run (count 2)
            triCmd(1000.0F, 10U, 0U, 1U, 0U, 3U, 0U, 1U),      // bilinear changed
            triCmd(1100.0F, 10U, 0U, 1U, 0U, 3U, 1U, 1U),      // texture index changed
        };
        const std::vector<PgraphGpuBatch> plan = planGpuDrawBatches(commands);
        CHECK(plan.size() == 9U);
        CHECK(plan[0].kind == PgraphGpuBatchKind::Triangles);
        CHECK(plan[0].commandCount == 2U);
        CHECK(plan[0].clipX0 == 0U && plan[0].depthFunc == 3U && plan[0].depthTest == 1U);
        CHECK(plan[1].clipX0 == 10U);
        CHECK(plan[2].depthFunc == 1U);
        CHECK(plan[3].depthTest == 0U);
        CHECK(plan[3].commandCount == 2U);
        CHECK(plan[4].depthMask == 0U);
        CHECK(plan[5].colorMask == 3U);
        CHECK(plan[6].textureIndex == 0U && plan[6].commandCount == 2U);
        CHECK(plan[7].textureBilinear == 1U);
        CHECK(plan[8].textureIndex == 1U);
        for (const PgraphGpuBatch& batch : plan) {
            CHECK(batch.kind == PgraphGpuBatchKind::Triangles);
        }
        verifyPlan(commands, plan);
    }

    // --- 6) Order between clears and triangles is preserved exactly ---
    {
        const std::vector<PgraphDrawCommand> commands = {
            clearCmd(0, 0, 639, 479, 0xFF000000U, 1.0F, 3U, 0x0FU),  // FullClear
            clearCmd(10, 10, 19, 19, 0xFFFFFFFFU, 1.0F, 1U, 0x0FU),  // glyph 1
            clearCmd(30, 10, 39, 19, 0xFFFFFFFFU, 1.0F, 1U, 0x0FU),  // glyph 2 (same run)
            triCmd(0.0F, 0U, 1U, 3U, 1U, 7U, 0xFFFFU, 0U),           // triangle in the middle
            triCmd(100.0F, 0U, 1U, 3U, 1U, 7U, 0xFFFFU, 0U),         // same run as the previous one
            clearCmd(50, 10, 59, 19, 0xFFFFFFFFU, 1.0F, 1U, 0x0FU),  // must NOT merge with glyph 1-2
            clearCmd(70, 10, 79, 19, 0xFFFFFFFFU, 1.0F, 1U, 0x0FU),  // merges with the 3rd clear
            triCmd(200.0F, 0U, 1U, 3U, 1U, 7U, 0xFFFFU, 0U),         // must NOT merge with the first two
        };
        const std::vector<PgraphGpuBatch> plan = planGpuDrawBatches(commands);
        CHECK(plan.size() == 5U);
        CHECK(plan[0].kind == PgraphGpuBatchKind::FullClear);
        CHECK(plan[1].kind == PgraphGpuBatchKind::ClearQuads && plan[1].commandCount == 2U);
        CHECK(plan[2].kind == PgraphGpuBatchKind::Triangles && plan[2].commandCount == 2U);
        CHECK(plan[3].kind == PgraphGpuBatchKind::ClearQuads && plan[3].commandCount == 2U);
        CHECK(plan[4].kind == PgraphGpuBatchKind::Triangles && plan[4].commandCount == 1U);
        CHECK(plan[1].firstCommand == 1U);
        CHECK(plan[2].firstCommand == 3U);
        CHECK(plan[3].firstCommand == 5U);
        CHECK(plan[4].firstCommand == 7U);
        verifyPlan(commands, plan);
    }

    // --- 7) No-op commands are skipped and do not break a run ---
    {
        const std::vector<PgraphDrawCommand> commands = {
            clearCmd(10, 10, 19, 19, 0xFFFFFFFFU, 1.0F, 1U, 0x0FU),
            clearCmd(10, 20, 19, 29, 0xFF000000U, 1.0F, 0U, 0x0FU),  // no colour/depth bits -> no-op
            clearCmd(20, 10, 14, 10, 0xFFFFFFFFU, 1.0F, 1U, 0x0FU),  // empty rect (x1 < x0) -> no-op
            clearCmd(30, 10, 39, 19, 0xFFFFFFFFU, 1.0F, 1U, 0x0FU),  // merges with the first
            triCmd(0.0F, 0U, 1U, 3U, 1U, 7U, 0xFFFFU, 0U),
            triCmd(100.0F, 640U, 1U, 3U, 1U, 7U, 0xFFFFU, 0U),      // empty clip -> no-op
            triCmd(200.0F, 0U, 1U, 3U, 1U, 7U, 0xFFFFU, 0U),         // merges with the first triangle
        };
        const std::vector<PgraphGpuBatch> plan = planGpuDrawBatches(commands);
        CHECK(plan.size() == 2U);
        CHECK(plan[0].kind == PgraphGpuBatchKind::ClearQuads);
        CHECK(plan[0].firstCommand == 0U);
        CHECK(plan[0].commandCount == 2U);
        CHECK(plan[1].kind == PgraphGpuBatchKind::Triangles);
        CHECK(plan[1].firstCommand == 4U);
        CHECK(plan[1].commandCount == 2U);
        verifyPlan(commands, plan);
    }

    // --- 8) Captured nxdk-style text run: many white glyph rectangles -> 1 batch ---
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
        pg.setGpuDrawCapture(true);
        pg.processMethod(kNv097SetColorClearValue, 0x00000000U, memory);
        pg.processMethod(kNv097SetClearRectHorizontal, 0U | (639U << 16), memory);
        pg.processMethod(kNv097SetClearRectVertical, 0U | (479U << 16), memory);
        pg.processMethod(kNv097ClearSurface, 0x000000F0U, memory);  // full surface black
        pg.processMethod(kNv097SetColorClearValue, 0x00FFFFFFU, memory);
        for (std::uint32_t i = 0; i < 40U; ++i) {
            const std::uint32_t x = 8U + (i % 20U) * 12U;
            const std::uint32_t y = 8U + (i / 20U) * 14U;
            pg.processMethod(kNv097SetClearRectHorizontal,
                             x | ((x + 5U) << 16), memory);
            pg.processMethod(kNv097SetClearRectVertical,
                             y | ((y + 9U) << 16), memory);
            pg.processMethod(kNv097ClearSurface, 0x000000F0U, memory);  // 40 white glyph boxes
        }
        const std::vector<PgraphDrawCommand>& commands = pg.gpuDrawList();
        CHECK(commands.size() == 41U);
        const std::vector<PgraphGpuBatch> plan = planGpuDrawBatches(commands);
        CHECK(plan.size() == 2U);
        CHECK(plan[0].kind == PgraphGpuBatchKind::FullClear);
        CHECK(plan[1].kind == PgraphGpuBatchKind::ClearQuads);
        CHECK(plan[1].firstCommand == 1U);
        CHECK(plan[1].commandCount == 40U);
        CHECK(plan[1].clearColor == 0xFFFFFFFFU);
        CHECK(plan[1].channelMask == 0x0FU);
        verifyPlan(commands, plan);
    }
}

// ---------------------------------------------------------------------------
// Phase 19: Y orientation contract + 1-stage texture register-combiner GPU
// offload (modulate / replace).
// ---------------------------------------------------------------------------

void testPhase19GpuCombinerOffloadAndOrientation() {
    GuestMemory memory(kGuestRamSize);
    auto inp = [](std::uint32_t reg, bool alphaChan, std::uint32_t mapping = 0U) {
        return reg | (alphaChan ? 0x10U : 0U) | mapping;
    };
    auto icw = [](std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t d) {
        return (a << 24) | (b << 16) | (c << 8) | d;
    };
    auto ocw = [](std::uint32_t cdDst, std::uint32_t abDst, std::uint32_t sumDst, std::uint32_t flags) {
        return cdDst | (abDst << 4) | (sumDst << 8) | (flags << 12);
    };
    constexpr std::uint32_t kZero = 0x00U;
    constexpr std::uint32_t kC0 = 0x01U;
    constexpr std::uint32_t kV0 = 0x04U;
    constexpr std::uint32_t kT0 = 0x08U;
    constexpr std::uint32_t kR0 = 0x0CU;
    constexpr std::uint32_t kTexAddr = 0x00910000U;
    auto near = [](float a, float b) { return std::fabs(a - b) < 1e-4F; };

    // Shared 4x4 linear A8R8G8B8 texture; texel 0 = 0xFFE03030 (opaque).
    const std::uint32_t texels[16] = {
        0xFFE03030U, 0xFF30C050U, 0xFF3050E0U, 0xFFE0C040U,
        0xFF30C0D0U, 0xFFD040C0U, 0xFFF0F0F0U, 0xFF808080U,
        0xFF102030U, 0xFF405060U, 0xFF708090U, 0xFFA0B0C0U,
        0xFFFF0000U, 0xFF00FF00U, 0xFF0000FFU, 0xFFFFFFFFU,
    };
    auto setupTexture = [&](Nv2aPgraph& pg) {
        for (std::uint32_t i = 0; i < 16U; ++i) {
            putGuest32(memory, kTexAddr + i * 4U, texels[i]);
        }
        pg.processMethod(kNv097SetTextureOffset, kTexAddr, memory);
        pg.processMethod(kNv097SetTextureFormat,
                         (kNv097TextureColorLuImageA8R8G8B8 << 8) | (2U << 4), memory);
        pg.processMethod(kNv097SetTextureAddress, 1U, memory);
        pg.processMethod(kNv097SetTextureFilter, 0U, memory);
        pg.processMethod(kNv097SetTextureImageRect, (4U << 16) | 4U, memory);
        pg.processMethod(kNv097SetTextureControl0, kNv097TextureControl0Enable, memory);
        pg.processMethod(kNv097SetShaderStageProgram, 1U, memory);  // texture stage 0 active
    };
    // 1 general stage: ab = T0 * V0 -> R0, cd = ZERO * ZERO; final D = R0.
    auto setupModulateStage = [&](Nv2aPgraph& pg, bool swapOperands = false) {
        pg.processMethod(kNv097SetCombinerControl, 1U, memory);
        const std::uint32_t a = swapOperands ? kV0 : kT0;
        const std::uint32_t b = swapOperands ? kT0 : kV0;
        pg.processMethod(kNv097SetCombinerColorIcw,
                         icw(inp(a, false), inp(b, false), inp(kZero, false), inp(kZero, false)),
                         memory);
        pg.processMethod(kNv097SetCombinerColorOcw, ocw(0, kR0, 0, 0), memory);
        pg.processMethod(kNv097SetCombinerSpecularFogCw0, icw(0, 0, 0, inp(kR0, false)), memory);
        pg.processMethod(kNv097SetCombinerSpecularFogCw1, icw(0, 0, inp(kR0, true), 0), memory);
    };
    // Final-combiner-only modulate: A = T0, B = V0, C = D = ZERO.
    auto setupModulateFinal = [&](Nv2aPgraph& pg) {
        pg.processMethod(kNv097SetCombinerSpecularFogCw0,
                         icw(inp(kT0, false), inp(kV0, false), inp(kZero, false), inp(kZero, false)),
                         memory);
        pg.processMethod(kNv097SetCombinerSpecularFogCw1, icw(0, 0, inp(kT0, true), 0), memory);
    };
    // Texture replace: A = B = C = ZERO, D = T0.
    auto setupReplaceFinal = [&](Nv2aPgraph& pg) {
        pg.processMethod(kNv097SetCombinerSpecularFogCw0, icw(0, 0, 0, inp(kT0, false)), memory);
        pg.processMethod(kNv097SetCombinerSpecularFogCw1, icw(0, 0, inp(kT0, true), 0), memory);
    };
    auto fillTriangle = [](PgraphVertex& a, PgraphVertex& b, PgraphVertex& c) {
        auto set = [](PgraphVertex& v, float x, float y, float u, float vv) {
            v.x = x; v.y = y; v.z = 0.5F;
            v.r = 1.0F; v.g = 0.5F; v.b = 0.25F; v.a = 1.0F;
            v.u = u; v.v = vv;
        };
        set(a, 20.0F, 20.0F, 0.0F, 0.0F);     // top-left, uv (0,0)
        set(b, 200.0F, 20.0F, 1.0F, 0.0F);    // top-right, uv (1,0)
        set(c, 20.0F, 200.0F, 0.0F, 1.0F);    // bottom-left, uv (0,1)
    };

    // --- 1) Fast-path classification + CPU combiner reference values -------
    {
        const float diff[4] = {1.0F, 0.5F, 0.25F, 1.0F};
        const float texel0[4] = {0xE0 / 255.0F, 0x30 / 255.0F, 0x30 / 255.0F, 1.0F};
        {
            Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
            setupTexture(pg);
            setupModulateStage(pg);
            CHECK(pg.registerCombinerEnabled());
            CHECK(pg.registerCombinerFastPath() == PgraphCombinerFastPath::TextureModulate);
            CHECK(!pg.registerCombinerIsDiffusePassthrough());
            float out[4];
            CHECK(pg.runRegisterCombiner(diff, true, texel0, out));
            CHECK(near(out[0], 0xE0 / 255.0F));
            CHECK(near(out[1], 0.5F * 0x30 / 255.0F));
            CHECK(near(out[2], 0.25F * 0x30 / 255.0F));
        }
        {
            Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
            setupTexture(pg);
            setupModulateStage(pg, true);  // A = V0, B = T0 (commutative)
            CHECK(pg.registerCombinerFastPath() == PgraphCombinerFastPath::TextureModulate);
        }
        {
            Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
            setupTexture(pg);
            setupModulateFinal(pg);
            CHECK(pg.registerCombinerEnabled());
            CHECK(pg.registerCombinerFastPath() == PgraphCombinerFastPath::TextureModulate);
            float out[4];
            CHECK(pg.runRegisterCombiner(diff, true, texel0, out));
            CHECK(near(out[0], 0xE0 / 255.0F));
            CHECK(near(out[1], 0.5F * 0x30 / 255.0F));
            CHECK(near(out[2], 0.25F * 0x30 / 255.0F));
        }
        {
            Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
            setupTexture(pg);
            setupReplaceFinal(pg);
            CHECK(pg.registerCombinerEnabled());
            CHECK(pg.registerCombinerFastPath() == PgraphCombinerFastPath::TextureReplace);
            float out[4];
            CHECK(pg.runRegisterCombiner(diff, true, texel0, out));
            CHECK(near(out[0], 0xE0 / 255.0F));
            CHECK(near(out[1], 0x30 / 255.0F));
            CHECK(near(out[2], 0x30 / 255.0F));
        }
        {
            // A pure no-op stage does not change the replace classification.
            Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
            setupTexture(pg);
            pg.processMethod(kNv097SetCombinerControl, 1U, memory);
            setupReplaceFinal(pg);
            CHECK(pg.registerCombinerFastPath() == PgraphCombinerFastPath::TextureReplace);
        }
    }

    // --- 2) Unsupported combiner programs stay on the CPU path (None) -----
    {
        {
            // Two stages -> multi-stage chain is not offloaded.
            Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
            setupTexture(pg);
            setupModulateStage(pg);
            pg.processMethod(kNv097SetCombinerControl, 2U, memory);
            CHECK(pg.registerCombinerFastPath() == PgraphCombinerFastPath::None);
        }
        {
            // AB dot product instead of per-channel multiply.
            Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
            setupTexture(pg);
            setupModulateStage(pg);
            pg.processMethod(kNv097SetCombinerColorOcw, ocw(0, kR0, 0, 0x02U), memory);
            CHECK(pg.registerCombinerFastPath() == PgraphCombinerFastPath::None);
        }
        {
            // Mux selection between AB and CD.
            Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
            setupTexture(pg);
            setupModulateStage(pg);
            pg.processMethod(kNv097SetCombinerColorOcw, ocw(0, kR0, 0, 0x04U), memory);
            CHECK(pg.registerCombinerFastPath() == PgraphCombinerFastPath::None);
        }
        {
            // Output mapping BIAS (x - 0.5).
            Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
            setupTexture(pg);
            setupModulateStage(pg);
            pg.processMethod(kNv097SetCombinerColorOcw, ocw(0, kR0, 0, 0x08U), memory);
            CHECK(pg.registerCombinerFastPath() == PgraphCombinerFastPath::None);
        }
        {
            // C0 factor instead of the texture input.
            Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
            setupTexture(pg);
            pg.processMethod(kNv097SetCombinerControl, 1U, memory);
            pg.processMethod(kNv097SetCombinerColorIcw,
                             icw(inp(kC0, false), inp(kV0, false), inp(kZero, false),
                                 inp(kZero, false)), memory);
            pg.processMethod(kNv097SetCombinerColorOcw, ocw(0, kR0, 0, 0), memory);
            pg.processMethod(kNv097SetCombinerSpecularFogCw0, icw(0, 0, 0, inp(kR0, false)), memory);
            CHECK(pg.registerCombinerFastPath() == PgraphCombinerFastPath::None);
        }
        {
            // Stage overwrites T0 before the replace final combiner reads it.
            Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
            setupTexture(pg);
            setupReplaceFinal(pg);
            pg.processMethod(kNv097SetCombinerControl, 1U, memory);
            pg.processMethod(kNv097SetCombinerColorIcw,
                             icw(inp(kT0, false), inp(kV0, false), inp(kZero, false),
                                 inp(kZero, false)), memory);
            pg.processMethod(kNv097SetCombinerColorOcw, ocw(0, kT0, 0, 0), memory);
            CHECK(pg.registerCombinerFastPath() == PgraphCombinerFastPath::None);
        }
        {
            // Final D = C0 is not one of the supported paths.
            Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
            setupTexture(pg);
            pg.processMethod(kNv097SetCombinerSpecularFogCw0, icw(0, 0, 0, inp(kC0, false)), memory);
            CHECK(pg.registerCombinerFastPath() == PgraphCombinerFastPath::None);
        }
        {
            // Unequal A = 1-A via UNSIGNED_INVERT on the replace input.
            Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
            setupTexture(pg);
            pg.processMethod(kNv097SetCombinerSpecularFogCw0,
                             icw(0, 0, 0, inp(kT0, false, 0x20U)), memory);
            CHECK(pg.registerCombinerFastPath() == PgraphCombinerFastPath::None);
        }
    }

    // --- 3) GPU capture: flags bit4, CPU reference pixels, serialisation ---
    auto runCapture = [&](bool replace, std::uint8_t expectedFlags,
                          PgraphCombinerFastPath expectedPath) {
        GuestMemory mem(kGuestRamSize);
        for (std::uint32_t i = 0; i < 16U; ++i) {
            putGuest32(mem, kTexAddr + i * 4U, texels[i]);
        }
        Nv2aPgraph ref(static_cast<std::size_t>(kGuestRamSize));
        Nv2aPgraph cap(static_cast<std::size_t>(kGuestRamSize));
        cap.setGpuDrawCapture(true);
        for (Nv2aPgraph* pg : {&ref, &cap}) {
            pg->processMethod(kNv097SetColorClearValue, 0x0010203FU, mem);
            pg->processMethod(kNv097SetZStencilClearValue, 0xFFFFFF00U, mem);
            pg->processMethod(kNv097SetClearRectHorizontal, 0U | (639U << 16), mem);
            pg->processMethod(kNv097SetClearRectVertical, 0U | (479U << 16), mem);
            pg->processMethod(kNv097ClearSurface, 0x000000F1U, mem);
            pg->processMethod(kNv097SetTextureOffset, kTexAddr, mem);
            pg->processMethod(kNv097SetTextureFormat,
                              (kNv097TextureColorLuImageA8R8G8B8 << 8) | (2U << 4), mem);
            pg->processMethod(kNv097SetTextureAddress, 1U, mem);
            pg->processMethod(kNv097SetTextureFilter, 0U, mem);
            pg->processMethod(kNv097SetTextureImageRect, (4U << 16) | 4U, mem);
            pg->processMethod(kNv097SetTextureControl0, kNv097TextureControl0Enable, mem);
            pg->processMethod(kNv097SetShaderStageProgram, 1U, mem);
            if (replace) {
                setupReplaceFinal(*pg);
            } else {
                setupModulateStage(*pg);
            }
            PgraphVertex a;
            PgraphVertex b;
            PgraphVertex c;
            fillTriangle(a, b, c);
            pg->drawTriangle(a, b, c, &mem);
        }
        CHECK(cap.registerCombinerFastPath() == expectedPath);
        CHECK(!cap.gpuDrawListFailed());
        CHECK(cap.gpuDrawList().size() == 2U);  // clear + triangle
        const PgraphDrawCommand& tri = cap.gpuDrawList()[1];
        CHECK(tri.type == PgraphDrawCommand::Type::Triangle);
        CHECK(tri.textureIndex == 0U);
        CHECK(tri.textureReplace == (replace ? 1U : 0U));
        CHECK(tri.textureBilinear == 0U);
        CHECK(tri.depthTest == 0U && tri.depthMask == 1U);
        // Vertex orientation is preserved: the top-left vertex has the smaller
        // y and v = 0, the bottom-left vertex the larger y and v = 1.
        CHECK(tri.v[0].y == 20.0F && tri.v[0].u == 0.0F && tri.v[0].v == 0.0F);
        CHECK(tri.v[1].y == 20.0F && tri.v[1].u == 1.0F && tri.v[1].v == 0.0F);
        CHECK(tri.v[2].y == 200.0F && tri.v[2].u == 0.0F && tri.v[2].v == 1.0F);
        // Texture snapshot row 0 = guest texture row 0 (v = 0): texel 0 = 0xFFE03030.
        CHECK(cap.gpuDrawTextures().size() == 1U);
        const PgraphGpuTexture& snap = cap.gpuDrawTextures()[0];
        CHECK(snap.width == 4U && snap.height == 4U);
        CHECK(snap.rgba[0] == 0xE0U && snap.rgba[1] == 0x30U && snap.rgba[2] == 0x30U);
        // Serialised CGD1 flags: depthMask bit1 + hasTexture bit3 (+ replace bit4).
        std::vector<std::byte> stream(cap.gpuDrawListSerializedSize());
        CHECK(cap.serializeGpuDrawList(stream.data(), stream.size()) == stream.size());
        const std::size_t triOffset = 20U + 8U + 64U + 20U;  // header + texture + clear
        CHECK(triOffset + 124U == stream.size());
        CHECK(std::to_integer<std::uint8_t>(stream[triOffset]) == 2U);
        CHECK(std::to_integer<std::uint8_t>(stream[triOffset + 1]) == expectedFlags);
        auto readU16Le = [&stream](std::size_t off) {
            return static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(stream[off])) |
                   (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(stream[off + 1])) << 8);
        };
        CHECK(readU16Le(triOffset + 12) == 0U);  // texture index 0
        // CPU reference pixel (30,30) samples texel 0 (0xFFE03030) with the
        // constant diffuse (1.0, 0.5, 0.25): modulate -> 0xFFE0180C,
        // replace -> 0xFFE03030. Capture-only output is identical to ref.
        const std::uint32_t expected = replace ? 0xFFE03030U : 0xFFE0180CU;
        CHECK(ref.colorPixel(30U, 30U) == expected);
        CHECK(cap.colorPixel(30U, 30U) == expected);
        CHECK(ref.colorPixel(300U, 300U) == 0xFF10203FU);
        CHECK(cap.colorPixel(300U, 300U) == 0xFF10203FU);
    };
    runCapture(false, 0x0AU, PgraphCombinerFastPath::TextureModulate);  // depthMask + tex
    runCapture(true, 0x1AU, PgraphCombinerFastPath::TextureReplace);   // + bit4

    // --- 4) Texture-combiner draws without a usable texel fall back to CPU --
    {
        GuestMemory mem(kGuestRamSize);
        Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
        pg.setGpuDrawOffload(true);
        for (std::uint32_t i = 0; i < 16U; ++i) {
            putGuest32(mem, kTexAddr + i * 4U, texels[i]);
        }
        pg.processMethod(kNv097SetTextureOffset, kTexAddr, mem);
        pg.processMethod(kNv097SetTextureFormat,
                         (kNv097TextureColorLuImageA8R8G8B8 << 8) | (2U << 4), mem);
        pg.processMethod(kNv097SetTextureAddress, 1U, mem);
        pg.processMethod(kNv097SetTextureFilter, 0U, mem);
        pg.processMethod(kNv097SetTextureImageRect, (4U << 16) | 4U, mem);
        pg.processMethod(kNv097SetTextureControl0, 0U, mem);  // texture disabled
        pg.processMethod(kNv097SetShaderStageProgram, 1U, mem);
        setupModulateStage(pg);
        PgraphVertex a;
        PgraphVertex b;
        PgraphVertex c;
        fillTriangle(a, b, c);
        pg.drawTriangle(a, b, c, &mem);
        CHECK(pg.gpuDrawListFailed());
        CHECK(!pg.gpuDrawOffload());  // CPU path restored
        CHECK(pg.gpuDrawList().empty());
        CHECK(pg.stats().shadedPixels > 0U);
        // CPU: t0 = (0,0,0,1) when texture 0 is disabled -> modulate gives black.
        CHECK(pg.colorPixel(30U, 30U) == 0xFF000000U);
    }
    {
        // Multi-stage combiner fails the GPU list and falls back to the CPU.
        Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
        pg.setGpuDrawOffload(true);
        setupTexture(pg);
        setupModulateStage(pg);
        pg.processMethod(kNv097SetCombinerControl, 2U, memory);
        CHECK(pg.registerCombinerFastPath() == PgraphCombinerFastPath::None);
        PgraphVertex a;
        PgraphVertex b;
        PgraphVertex c;
        fillTriangle(a, b, c);
        pg.drawTriangle(a, b, c, &memory);
        CHECK(pg.gpuDrawListFailed());
        CHECK(!pg.gpuDrawOffload());
        CHECK(pg.gpuDrawList().empty());
        CHECK(pg.stats().shadedPixels > 0U);
    }
    {
        // Texture stage program NONE (texMode0 = 0) is not offloaded either.
        Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
        pg.setGpuDrawOffload(true);
        setupTexture(pg);
        setupReplaceFinal(pg);
        pg.processMethod(kNv097SetShaderStageProgram, 0U, memory);
        PgraphVertex a;
        PgraphVertex b;
        PgraphVertex c;
        fillTriangle(a, b, c);
        pg.drawTriangle(a, b, c, &memory);
        CHECK(pg.gpuDrawListFailed());
        CHECK(!pg.gpuDrawOffload());
        CHECK(pg.gpuDrawList().empty());
    }

    // --- 5) Batch plan: textureReplace is part of the triangle batch state ---
    {
        PgraphDrawCommand base;
        base.type = PgraphDrawCommand::Type::Triangle;
        for (int i = 0; i < 3; ++i) {
            base.v[i].x = 10.0F + static_cast<float>(i) * 10.0F;
            base.v[i].y = 10.0F;
            base.v[i].z = 0.5F;
            base.v[i].r = 1.0F;
            base.v[i].g = 1.0F;
            base.v[i].b = 1.0F;
            base.v[i].a = 1.0F;
        }
        base.clipX0 = 0U;
        base.clipY0 = 0U;
        base.clipX1 = 640U;
        base.clipY1 = 480U;
        base.depthTest = 0U;
        base.depthFunc = 3U;
        base.depthMask = 1U;
        base.colorMask = 7U;
        base.textureIndex = 0U;
        base.textureBilinear = 0U;
        base.textureReplace = 0U;
        PgraphDrawCommand replace = base;
        replace.textureReplace = 1U;
        PgraphDrawCommand replace2 = replace;
        PgraphDrawCommand modulate2 = base;
        const std::vector<PgraphDrawCommand> commands = {base, replace, replace2, modulate2};
        const std::vector<PgraphGpuBatch> plan = planGpuDrawBatches(commands);
        CHECK(plan.size() == 3U);
        CHECK(plan[0].kind == PgraphGpuBatchKind::Triangles && plan[0].commandCount == 1U);
        CHECK(plan[0].textureReplace == 0U);
        CHECK(plan[1].kind == PgraphGpuBatchKind::Triangles && plan[1].commandCount == 2U);
        CHECK(plan[1].textureReplace == 1U);
        CHECK(plan[2].kind == PgraphGpuBatchKind::Triangles && plan[2].commandCount == 1U);
        CHECK(plan[2].textureReplace == 0U);
    }

    // --- 6) Orientation contract helpers (mirrored by GlesPgraphRenderer.java)
    CHECK(nv2aGpuVertexNdcY(0.0F, 480.0F) == -1.0F);
    CHECK(nv2aGpuVertexNdcY(480.0F, 480.0F) == 1.0F);
    CHECK(nv2aGpuVertexNdcY(240.0F, 480.0F) == 0.0F);
    CHECK(nv2aGpuVertexNdcY(40.0F, 480.0F) < nv2aGpuVertexNdcY(200.0F, 480.0F));
    // GL window row = (ndc + 1) / 2 * height: guest pixel centre row y lands on
    // FBO row y (= texture v (y+0.5)/height), which GlesPresenter samples at
    // screen row y because the screen top maps to v = 0.
    auto fboRow = [](float guestY) {
        return (nv2aGpuVertexNdcY(guestY + 0.5F, 480.0F) + 1.0F) * 0.5F * 480.0F;
    };
    CHECK(std::fabs(fboRow(0.0F) - 0.5F) < 1e-3F);
    CHECK(std::fabs(fboRow(479.0F) - 479.5F) < 1e-3F);
    auto presenterRow = [](int glRow) {
        const float v = (static_cast<float>(glRow) + 0.5F) / 480.0F;
        return static_cast<int>(v * 480.0F);
    };
    CHECK(presenterRow(0) == 0);    // FBO row 0 -> screen top row
    CHECK(presenterRow(479) == 479);  // FBO row 479 -> screen bottom row
    // Scissor: guest clip rows map 1:1 (no HEIGHT - clipY1 flip).
    const Nv2aGpuScissorRect scissor = nv2aGpuScissorRect(10U, 40U, 100U, 200U);
    CHECK(scissor.x == 10U && scissor.y == 40U && scissor.width == 90U && scissor.height == 160U);
    const Nv2aGpuScissorRect clamped = nv2aGpuScissorRect(0U, 0U, 700U, 500U);
    CHECK(clamped.x == 0U && clamped.y == 0U && clamped.width == 640U && clamped.height == 480U);
    const Nv2aGpuScissorRect emptyRect = nv2aGpuScissorRect(600U, 100U, 600U, 300U);
    CHECK(emptyRect.width == 0U && emptyRect.height == 200U);
    const Nv2aGpuScissorRect topHalf = nv2aGpuScissorRect(0U, 0U, 640U, 240U);
    CHECK(topHalf.y == 0U && topHalf.height == 240U);  // guest top half = FBO top half
    const Nv2aGpuScissorRect bottomHalf = nv2aGpuScissorRect(0U, 240U, 640U, 480U);
    CHECK(bottomHalf.y == 240U && bottomHalf.height == 240U);
    const Nv2aGpuScissorRect beyond = nv2aGpuScissorRect(0U, 500U, 640U, 520U);
    CHECK(beyond.y == 480U && beyond.height == 0U);
}


// ---------------------------------------------------------------------------
// Phase 19 hotfix: GPU drawlist overflow/bufsize recovery, the raised 4096
// command cap and the explicit fallback reason codes.
//
// Device root cause (Galaxy A15, v0.8.0-dev, nxdk-sample-triangle.xbe): one
// render pull can span two nxdk guest frames. Each frame records ~410-650
// commands (partial CLEAR_SURFACE boxes for the debug text + triangles), so
// 2 x 646 = 1292 commands exceeded kNv2aGpuDrawMaxCommands = 1024, triggered
// failGpuDrawList() and permanently disabled the GPU offload
// ("[GPU3D] GPU drawlist fallback; using CPU rasteriser").
// ---------------------------------------------------------------------------

void testPhase19HotfixGpuDrawlistRecovery() {
    // --- 1) Contract constants + reason names --------------------------------
    CHECK(kNv2aGpuDrawMaxCommands == 4096U);
    CHECK(nv2aGpuDrawWorstCaseSerializedBytes() ==
          20U + 4096U * 124U + 4U * 8U + 2U * 1024U * 1024U);
    CHECK(nv2aGpuDrawWorstCaseSerializedBytes() < 3U * 1024U * 1024U);  // Java buffer cap
    CHECK(std::string(nv2aGpuDrawFailReasonName(GpuDrawFailReason::None)) == "none");
    CHECK(std::string(nv2aGpuDrawFailReasonName(GpuDrawFailReason::Overflow)) == "overflow");
    CHECK(std::string(nv2aGpuDrawFailReasonName(GpuDrawFailReason::Readback)) == "readback");
    CHECK(std::string(nv2aGpuDrawFailReasonName(GpuDrawFailReason::Combiner)) == "combiner");
    CHECK(std::string(nv2aGpuDrawFailReasonName(GpuDrawFailReason::Texture)) == "texture");
    CHECK(std::string(nv2aGpuDrawFailReasonName(GpuDrawFailReason::Primitive)) == "prim");
    CHECK(std::string(nv2aGpuDrawPullReason(static_cast<int>(GpuDrawPullResult::Overflow))) == "overflow");
    CHECK(std::string(nv2aGpuDrawPullReason(static_cast<int>(GpuDrawPullResult::BufferTooSmall))) == "bufsize");
    CHECK(std::string(nv2aGpuDrawPullReason(static_cast<int>(GpuDrawPullResult::Readback))) == "readback");
    CHECK(std::string(nv2aGpuDrawPullReason(static_cast<int>(GpuDrawPullResult::Combiner))) == "combiner");
    CHECK(std::string(nv2aGpuDrawPullReason(static_cast<int>(GpuDrawPullResult::Texture))) == "texture");
    CHECK(std::string(nv2aGpuDrawPullReason(static_cast<int>(GpuDrawPullResult::Primitive))) == "prim");
    CHECK(std::string(nv2aGpuDrawPullReason(static_cast<int>(GpuDrawPullResult::Unavailable))) == "off");
    CHECK(std::string(nv2aGpuDrawPullReason(123)) == "off");
    CHECK(nv2aGpuDrawPullTransient(static_cast<int>(GpuDrawPullResult::Overflow)));
    CHECK(nv2aGpuDrawPullTransient(static_cast<int>(GpuDrawPullResult::BufferTooSmall)));
    CHECK(!nv2aGpuDrawPullTransient(static_cast<int>(GpuDrawPullResult::Unavailable)));
    CHECK(!nv2aGpuDrawPullTransient(static_cast<int>(GpuDrawPullResult::Readback)));
    CHECK(!nv2aGpuDrawPullTransient(static_cast<int>(GpuDrawPullResult::Combiner)));
    CHECK(!nv2aGpuDrawPullTransient(static_cast<int>(GpuDrawPullResult::Texture)));
    CHECK(!nv2aGpuDrawPullTransient(static_cast<int>(GpuDrawPullResult::Primitive)));
    CHECK(!nv2aGpuDrawPullTransient(0));
    CHECK(!nv2aGpuDrawPullTransient(40));
    CHECK(nv2aGpuDrawPullResultFor(GpuDrawFailReason::Overflow) == -2);
    CHECK(nv2aGpuDrawPullResultFor(GpuDrawFailReason::Readback) == -4);
    CHECK(nv2aGpuDrawPullResultFor(GpuDrawFailReason::Combiner) == -5);
    CHECK(nv2aGpuDrawPullResultFor(GpuDrawFailReason::Texture) == -6);
    CHECK(nv2aGpuDrawPullResultFor(GpuDrawFailReason::Primitive) == -7);
    CHECK(nv2aGpuDrawPullResultFor(GpuDrawFailReason::None) == -1);

    // --- 2) Exact device failure mode: one pull spans two nxdk frames
    //        (2 x 646 = 1292 commands > old 1024 cap) --------------------------
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
        pg.setGpuDrawOffload(true);
        pg.processMethod(kNv097SetColorClearValue, 0x00102030U, memory);
        PgraphVertex a;
        PgraphVertex b;
        PgraphVertex c;
        a.x = 20.0F; a.y = 20.0F; a.z = 0.5F; a.r = 1.0F; a.a = 1.0F;
        b.x = 120.0F; b.y = 20.0F; b.z = 0.5F; b.g = 1.0F; b.a = 1.0F;
        c.x = 20.0F; c.y = 120.0F; c.z = 0.5F; c.b = 1.0F; c.a = 1.0F;
        constexpr std::uint32_t kPerFrameClears = 620U;
        constexpr std::uint32_t kPerFrameTriangles = 26U;
        CHECK(kPerFrameClears + kPerFrameTriangles == 646U);
        for (int frame = 0; frame < 2; ++frame) {
            // Full-surface clear (1 command) then 619 partial rectangles like
            // the nxdk debug-text boxes, then 26 triangles: 646 per frame.
            pg.processMethod(kNv097SetClearRectHorizontal, 0U | (639U << 16), memory);
            pg.processMethod(kNv097SetClearRectVertical, 0U | (479U << 16), memory);
            pg.clear(0x000000F0U);
            for (std::uint32_t i = 1U; i < kPerFrameClears; ++i) {
                const std::uint32_t x = (i * 7U + static_cast<std::uint32_t>(frame)) % 630U;
                const std::uint32_t y = (i * 5U) % 470U;
                pg.processMethod(kNv097SetClearRectHorizontal, x | ((x + 8U) << 16), memory);
                pg.processMethod(kNv097SetClearRectVertical, y | ((y + 8U) << 16), memory);
                pg.clear(0x000000F0U);
            }
            for (std::uint32_t i = 0U; i < kPerFrameTriangles; ++i) {
                pg.drawTriangle(a, b, c);
            }
        }
        CHECK(pg.gpuDrawList().size() == 1292U);
        CHECK(pg.gpuDrawList().size() > 1024U);  // the old cap overflowed here
        CHECK(!pg.gpuDrawListFailed());
        CHECK(!pg.gpuDrawListOverflowed());
        CHECK(pg.gpuDrawOffload());
        CHECK(pg.gpuDrawFailReason() == GpuDrawFailReason::None);
        CHECK(std::string(pg.gpuDrawFailReasonName()) == "none");
        const std::size_t expected = 20U + 1240U * 20U + 52U * 124U;
        CHECK(pg.gpuDrawListSerializedSize() == expected);
        std::vector<std::byte> buffer(256U * 1024U);  // Java initial ByteBuffer
        CHECK(pg.serializeGpuDrawList(buffer.data(), buffer.size()) == expected);
        const auto plan = planGpuDrawBatches(pg.gpuDrawList());
        std::size_t planned = 0U;
        for (const auto& batch : plan) {
            planned += batch.commandCount;
        }
        CHECK(planned == 1292U);
    }

    // --- 3) Overflow at the new 4096 cap: reason recorded, CPU fallback ------
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
        pg.setGpuDrawOffload(true);
        pg.processMethod(kNv097SetColorClearValue, 0x00102030U, memory);
        for (std::uint32_t i = 0U; i < kNv2aGpuDrawMaxCommands; ++i) {
            pg.processMethod(kNv097SetClearRectHorizontal, 0U | (7U << 16), memory);
            pg.processMethod(kNv097SetClearRectVertical, 0U | (7U << 16), memory);
            pg.clear(0x000000F0U);
        }
        CHECK(pg.gpuDrawList().size() == kNv2aGpuDrawMaxCommands);
        CHECK(!pg.gpuDrawListFailed());
        CHECK(pg.gpuDrawOffload());
        // Full-surface clear = command 4097 -> overflow.
        pg.processMethod(kNv097SetClearRectHorizontal, 0U | (639U << 16), memory);
        pg.processMethod(kNv097SetClearRectVertical, 0U | (479U << 16), memory);
        pg.clear(0x000000F0U);
        CHECK(pg.gpuDrawListOverflowed());
        CHECK(pg.gpuDrawListFailed());
        CHECK(!pg.gpuDrawOffload());
        CHECK(pg.gpuDrawFailReason() == GpuDrawFailReason::Overflow);
        CHECK(std::string(pg.gpuDrawFailReasonName()) == "overflow");
        CHECK(pg.gpuDrawList().size() == kNv2aGpuDrawMaxCommands);
        CHECK(pg.colorPixel(0U, 0U) == 0xFF102030U);  // overflow clear ran on CPU
        pg.clearGpuDrawList();
        CHECK(!pg.gpuDrawListFailed());
        CHECK(!pg.gpuDrawListOverflowed());
        CHECK(pg.gpuDrawFailReason() == GpuDrawFailReason::None);
        CHECK(pg.gpuDrawList().empty());
    }

    // --- 4) Fatal reasons: combiner / texture / prim -------------------------
    {
        GuestMemory memory(kGuestRamSize);
        PgraphVertex a;
        PgraphVertex b;
        PgraphVertex c;
        a.x = 20.0F; a.y = 20.0F; a.z = 0.5F; a.r = 1.0F; a.a = 1.0F;
        b.x = 120.0F; b.y = 20.0F; b.z = 0.5F; b.g = 1.0F; b.a = 1.0F;
        c.x = 20.0F; c.y = 120.0F; c.z = 0.5F; c.b = 1.0F; c.a = 1.0F;
        {
            // Final combiner A=B=C=D=V0 is outside every GPU fast path.
            Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
            pg.setGpuDrawOffload(true);
            pg.processMethod(kNv097SetCombinerSpecularFogCw0, 0x04040404U, memory);
            pg.processMethod(kNv097SetCombinerSpecularFogCw1, 0x00000400U, memory);
            CHECK(pg.registerCombinerEnabled());
            CHECK(pg.registerCombinerFastPath() == PgraphCombinerFastPath::None);
            pg.drawTriangle(a, b, c);
            CHECK(pg.gpuDrawListFailed());
            CHECK(!pg.gpuDrawOffload());
            CHECK(pg.gpuDrawFailReason() == GpuDrawFailReason::Combiner);
            CHECK(std::string(pg.gpuDrawFailReasonName()) == "combiner");
            CHECK(nv2aGpuDrawPullResultFor(pg.gpuDrawFailReason()) == -5);
        }
        {
            // TextureReplace combiner (D = T0) but texture stage 0 program NONE.
            Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
            pg.setGpuDrawOffload(true);
            pg.processMethod(kNv097SetCombinerSpecularFogCw0, 0x00000008U, memory);
            CHECK(pg.registerCombinerEnabled());
            CHECK(pg.registerCombinerFastPath() == PgraphCombinerFastPath::TextureReplace);
            pg.processMethod(kNv097SetShaderStageProgram, 0U, memory);
            pg.drawTriangle(a, b, c, &memory);
            CHECK(pg.gpuDrawListFailed());
            CHECK(!pg.gpuDrawOffload());
            CHECK(pg.gpuDrawFailReason() == GpuDrawFailReason::Texture);
            CHECK(std::string(pg.gpuDrawFailReasonName()) == "texture");
            CHECK(nv2aGpuDrawPullResultFor(pg.gpuDrawFailReason()) == -6);
        }
        {
            Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
            pg.setGpuDrawOffload(true);
            pg.drawLine(a, b, &memory);
            CHECK(pg.gpuDrawListFailed());
            CHECK(!pg.gpuDrawOffload());
            CHECK(pg.gpuDrawFailReason() == GpuDrawFailReason::Primitive);
            CHECK(std::string(pg.gpuDrawFailReasonName()) == "prim");
            CHECK(nv2aGpuDrawPullResultFor(pg.gpuDrawFailReason()) == -7);
        }
    }

    // --- 5) RuntimeSession: -2 overflow and -3 bufsize are transient ---------
    {
        const std::vector<std::byte> xbeBytes = buildRunnableXbe({std::byte{0xF4}}, {49}, {});
        const MemoryReader reader(spanOf(xbeBytes));
        Framebuffer fb(640, 480);
        RuntimeSession session;
        session.attachFramebuffer(&fb);
        CHECK(session.start(reader, "gpu-hotfix-demo.xbe"));
        while (session.step(1000)) {
        }
        CHECK(session.result().halted);
        session.setGpuDrawOffload(true);
        session.pgraph().processMethod(kNv097SetColorClearValue, 0x00123456U, session.memory());
        std::vector<std::byte> small(256U * 1024U);

        // (a) Overflow -> -2, offload stays armed, staging dropped. Phase 20:
        // the staging tail of the dropped frame is discarded at the next
        // frame boundary (never presented), and the next completed frame is
        // presented normally.
        for (std::uint32_t i = 0U; i < kNv2aGpuDrawMaxCommands; ++i) {
            session.pgraph().processMethod(kNv097SetClearRectHorizontal, 0U | (7U << 16),
                                           session.memory());
            session.pgraph().processMethod(kNv097SetClearRectVertical, 0U | (7U << 16),
                                           session.memory());
            session.pgraph().clear(0x000000F0U);
        }
        session.pgraph().processMethod(kNv097SetClearRectHorizontal, 0U | (639U << 16),
                                       session.memory());
        session.pgraph().processMethod(kNv097SetClearRectVertical, 0U | (479U << 16),
                                       session.memory());
        session.pgraph().clear(0x000000F0U);  // command 4097 -> overflow
        CHECK(session.pgraph().gpuDrawListFailed());
        CHECK(session.renderGpuDrawList(small.data(), small.size()) == -2);
        CHECK(std::string(nv2aGpuDrawPullReason(-2)) == "overflow");
        CHECK(nv2aGpuDrawPullTransient(-2));
        CHECK(session.gpuDrawOffloadEnabled());  // GPU path stays armed
        CHECK(!session.pgraph().gpuDrawListFailed());
        CHECK(session.pgraph().gpuDrawList().empty());
        CHECK(session.pgraph().gpuDrawFailReason() == GpuDrawFailReason::None);
        // Tail of the dropped frame: nothing is presented (0 = hold).
        session.pgraph().clear(0x000000F0U);
        CHECK(session.renderGpuDrawList(small.data(), small.size()) == 0);
        // The next flip discards the dropped tail and switches to flip gating.
        session.pgraph().notifyFrameBoundary();
        CHECK(session.pgraph().gpuDroppedPartialFrames() == 1U);
        CHECK(session.pgraph().gpuFlipGatingActive());
        CHECK(session.pgraph().gpuDrawList().empty());
        CHECK(!session.pgraph().gpuReadyFramePending());
        CHECK(session.renderGpuDrawList(small.data(), small.size()) == 0);
        // A flip-completed frame is pulled once, then the pull is empty again.
        session.pgraph().clear(0x000000F0U);
        CHECK(session.renderGpuDrawList(small.data(), small.size()) == 0);  // staging only
        session.pgraph().notifyFrameBoundary();
        CHECK(session.renderGpuDrawList(small.data(), small.size()) == 40);  // header + clear
        CHECK(session.renderGpuDrawList(small.data(), small.size()) == 0);
        CHECK(session.gpuDrawOffloadEnabled());

        // (b) bufsize -> -3 keeps the completed frame; a grown buffer retries it.
        session.setGpuDrawOffload(true);
        PgraphVertex a;
        PgraphVertex b;
        PgraphVertex c;
        a.x = 20.0F; a.y = 20.0F; a.z = 0.5F; a.r = 1.0F; a.a = 1.0F;
        b.x = 120.0F; b.y = 20.0F; b.z = 0.5F; b.g = 1.0F; b.a = 1.0F;
        c.x = 20.0F; c.y = 120.0F; c.z = 0.5F; c.b = 1.0F; c.a = 1.0F;
        for (std::uint32_t i = 0U; i < kNv2aGpuDrawMaxCommands; ++i) {
            session.pgraph().drawTriangle(a, b, c);
        }
        CHECK(session.pgraph().gpuDrawList().size() == kNv2aGpuDrawMaxCommands);
        CHECK(session.renderGpuDrawList(small.data(), small.size()) == 0);  // mid-frame: held
        session.pgraph().notifyFrameBoundary();  // flip commits the completed frame
        CHECK(session.pgraph().gpuReadyFramePending());
        CHECK(session.pgraph().gpuDrawList().empty());
        CHECK(session.renderGpuDrawList(small.data(), small.size()) == -3);
        CHECK(std::string(nv2aGpuDrawPullReason(-3)) == "bufsize");
        CHECK(nv2aGpuDrawPullTransient(-3));
        CHECK(session.gpuDrawOffloadEnabled());
        CHECK(session.pgraph().gpuReadyFramePending());  // ready frame kept for retry
        std::vector<std::byte> big(nv2aGpuDrawWorstCaseSerializedBytes());
        CHECK(big.size() < 3U * 1024U * 1024U);  // fits the Java max buffer
        const int written = session.renderGpuDrawList(big.data(), big.size());
        CHECK(written == static_cast<int>(20U + kNv2aGpuDrawMaxCommands * 124U));
        CHECK(session.gpuDrawOffloadEnabled());
        CHECK(session.pgraph().gpuDrawList().empty());
        CHECK(!session.pgraph().gpuReadyFramePending());
        CHECK(session.renderGpuDrawList(big.data(), big.size()) == 0);

        // (c) Fatal combiner -> -5, distinct reason code, offload switched off.
        session.setGpuDrawOffload(true);
        session.pgraph().processMethod(kNv097SetCombinerSpecularFogCw0, 0x04040404U,
                                       session.memory());
        session.pgraph().processMethod(kNv097SetCombinerSpecularFogCw1, 0x00000400U,
                                       session.memory());
        CHECK(session.pgraph().registerCombinerFastPath() == PgraphCombinerFastPath::None);
        session.pgraph().drawTriangle(a, b, c);
        CHECK(session.pgraph().gpuDrawFailReason() == GpuDrawFailReason::Combiner);
        CHECK(session.renderGpuDrawList(big.data(), big.size()) == -5);
        CHECK(std::string(nv2aGpuDrawPullReason(-5)) == "combiner");
        CHECK(!session.gpuDrawOffloadEnabled());
        // Pulling again after a fatal failure reports "off" (-1) without touching state.
        CHECK(session.renderGpuDrawList(big.data(), big.size()) == -1);
        CHECK(std::string(nv2aGpuDrawPullReason(-1)) == "off");
    }
}

// ---------------------------------------------------------------------------
// Phase 20: completed-frame gating (double-buffered staging -> ready frame) and
// alpha blending (SET_BLEND_ENABLE / FUNC_SFACTOR / FUNC_DFACTOR).
// ---------------------------------------------------------------------------

void testPhase20CompletedFrameGating() {
    auto readU32At = [](const std::byte* p, int offset) {
        return static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(p[offset])) |
               (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(p[offset + 1])) << 8) |
               (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(p[offset + 2])) << 16) |
               (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(p[offset + 3])) << 24);
    };
    auto makeTriangle = [](PgraphVertex& a, PgraphVertex& b, PgraphVertex& c) {
        a.x = 20.0F; a.y = 20.0F; a.z = 0.5F; a.r = 1.0F; a.a = 1.0F;
        b.x = 120.0F; b.y = 20.0F; b.z = 0.5F; b.g = 1.0F; b.a = 1.0F;
        c.x = 20.0F; c.y = 120.0F; c.z = 0.5F; c.b = 1.0F; c.a = 1.0F;
    };

    // --- 1) Staging is invisible until a frame boundary commits it -----------
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
        pg.setGpuDrawOffload(true);
        CHECK(pg.gpuDrawOffload());
        CHECK(!pg.gpuReadyFramePending());
        CHECK(pg.gpuReadyFrameSerializedSize() == 0U);
        std::byte out[256] = {};
        CHECK(pg.serializeGpuReadyFrame(out, sizeof(out)) == 0U);
        pg.processMethod(kNv097SetColorClearValue, 0x00112233U, memory);
        pg.clear(0x000000F0U);  // one full-surface clear, staged only
        CHECK(pg.gpuFrameCaptured());
        CHECK(pg.gpuDrawList().size() == 1U);
        CHECK(!pg.gpuReadyFramePending());
        CHECK(pg.gpuReadyFrameSerializedSize() == 0U);
        CHECK(pg.gpuCompletedFrames() == 0U);
        // Scanout flip / PGRAPH flip: the staged frame becomes the ready frame.
        pg.notifyFrameBoundary();
        CHECK(pg.gpuFrameBoundaries() == 1U);
        CHECK(pg.gpuFlipGatingActive());
        CHECK(pg.gpuReadyFramePending());
        CHECK(pg.gpuCompletedFrames() == 1U);
        CHECK(pg.gpuDrawList().empty());
        CHECK(!pg.gpuFrameCaptured());
        CHECK(pg.gpuReadyFrameSerializedSize() == 40U);  // header 20 + clear 20
        CHECK(pg.serializeGpuReadyFrame(out, sizeof(out)) == 40U);
        CHECK(pg.serializeGpuReadyFrame(out, 8) == 0U);  // capacity too small
        CHECK(readU32At(out, 0) == static_cast<std::uint32_t>(kNv2aGpuDrawMagic));
        CHECK(readU32At(out, 4) == kNv2aGpuDrawVersion);
        CHECK(readU32At(out, 8) == 1U);  // commandCount
        CHECK(readU32At(out, 12) == 0U);  // textureCount
        pg.clearGpuReadyFrame();
        CHECK(!pg.gpuReadyFramePending());
        CHECK(pg.serializeGpuReadyFrame(out, sizeof(out)) == 0U);
        // Idle flip (nothing staged): no new completed frame, counts boundaries.
        pg.notifyFrameBoundary();
        CHECK(!pg.gpuReadyFramePending());
        CHECK(pg.gpuCompletedFrames() == 1U);
        CHECK(pg.gpuFrameBoundaries() == 2U);
    }

    // --- 2) The newest completed frame replaces an un-pulled older one -------
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
        pg.setGpuDrawOffload(true);
        pg.processMethod(kNv097SetClearRectHorizontal, 0U | (7U << 16), memory);
        pg.processMethod(kNv097SetClearRectVertical, 0U | (7U << 16), memory);
        pg.clear(0x000000F0U);
        pg.clear(0x000000F0U);
        pg.notifyFrameBoundary();
        CHECK(pg.gpuReadyFramePending());
        CHECK(pg.gpuCompletedFrames() == 1U);
        CHECK(pg.gpuReadyFrameSerializedSize() == 20U + 2U * 20U);
        // Frame 2 (3 commands) commits over the un-pulled frame 1.
        pg.clear(0x000000F0U);
        pg.clear(0x000000F0U);
        pg.clear(0x000000F0U);
        pg.notifyFrameBoundary();
        CHECK(pg.gpuCompletedFrames() == 2U);
        CHECK(pg.gpuOverwrittenReadyFrames() == 1U);
        CHECK(pg.gpuReadyFramePending());
        CHECK(pg.gpuReadyFrameSerializedSize() == 20U + 3U * 20U);
        pg.clearGpuReadyFrame();
        CHECK(!pg.gpuReadyFramePending());
    }

    // --- 3) PGRAPH flip methods are frame boundaries -------------------------
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
        pg.setGpuDrawOffload(true);
        pg.clear(0x000000F0U);
        pg.processMethod(kNv097FlipIncrementWrite, 0U, memory);
        CHECK(pg.gpuReadyFramePending());
        CHECK(pg.gpuCompletedFrames() == 1U);
        pg.clearGpuReadyFrame();
        pg.clear(0x000000F0U);
        pg.processMethod(kNv097FlipStall, 0U, memory);
        CHECK(pg.gpuReadyFramePending());
        CHECK(pg.gpuCompletedFrames() == 2U);
        pg.clearGpuReadyFrame();
        // SET_FLIP_READ/WRITE/MODULO only configure the flip: not boundaries.
        pg.clear(0x000000F0U);
        pg.processMethod(kNv097SetFlipWrite, 0x00800000U, memory);
        pg.processMethod(kNv097SetFlipModulo, 0U, memory);
        CHECK(!pg.gpuReadyFramePending());
        CHECK(pg.gpuDrawList().size() == 1U);
    }

    // --- 4) WAIT_FOR_IDLE commits only for non-flipping guests ---------------
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
        pg.setGpuDrawOffload(true);
        pg.clear(0x000000F0U);
        pg.processMethod(kNv097WaitForIdle, 0U, memory);
        CHECK(pg.stats().waitForIdleCalls == 1U);
        CHECK(pg.gpuReadyFramePending());  // single-buffer demo frame end
        CHECK(pg.gpuCompletedFrames() == 1U);
        CHECK(!pg.gpuFlipGatingActive());
        // Once flip gating is active, a mid-frame pb_wait must not commit.
        pg.clearGpuReadyFrame();
        pg.clear(0x000000F0U);
        pg.processMethod(kNv097FlipIncrementWrite, 0U, memory);
        CHECK(pg.gpuFlipGatingActive());
        CHECK(pg.gpuReadyFramePending());
        pg.clearGpuReadyFrame();
        pg.clear(0x000000F0U);
        pg.processMethod(kNv097WaitForIdle, 0U, memory);
        CHECK(pg.stats().waitForIdleCalls == 2U);
        CHECK(!pg.gpuReadyFramePending());  // staging only
        CHECK(pg.gpuDrawList().size() == 1U);
    }

    // --- 5) Capture-only reference recording is not gated --------------------
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph cap(static_cast<std::size_t>(kGuestRamSize));
        cap.setGpuDrawCapture(true);
        cap.clear(0x000000F0U);
        cap.clear(0x000000F0U);
        CHECK(cap.gpuDrawList().size() == 2U);
        cap.notifyFrameBoundary();
        CHECK(!cap.gpuReadyFramePending());
        CHECK(cap.gpuDrawList().size() == 2U);  // capture-only keeps staging
        CHECK(cap.gpuCompletedFrames() == 0U);
    }

    // --- 6) A PCRTC_START write on the guest MMIO bus is a flip ----------------
    {
        GuestMemory memory(kGuestRamSize);
        Nv2a2D device(static_cast<std::size_t>(kGuestRamSize));
        Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
        memory.attachNv2a(&device);
        device.attachPgraph(&pg);
        device.reset();
        pg.reset();
        pg.setGpuDrawOffload(true);
        pg.clear(0x000000F0U);  // staged
        CHECK(!pg.gpuReadyFramePending());
        CHECK(putGuest32(memory, kNv2aRegPcrtcStart, 0x00800000U));
        CHECK(device.pcrtcStart() == 0x00800000U);
        CHECK(pg.gpuReadyFramePending());
        CHECK(pg.gpuCompletedFrames() == 1U);
        CHECK(pg.gpuFlipGatingActive());
        // An out-of-range PCRTC_START write is rejected: not a boundary.
        pg.clearGpuReadyFrame();
        pg.clear(0x000000F0U);
        const std::uint64_t boundaries = pg.gpuFrameBoundaries();
        CHECK(putGuest32(memory, kNv2aRegPcrtcStart, 0x0FFFFFF0U));
        CHECK(pg.gpuFrameBoundaries() == boundaries);
        CHECK(!pg.gpuReadyFramePending());
        CHECK(pg.gpuDrawList().size() == 1U);
    }

    // --- 7) Overflow recovery discards the dropped frame's tail ---------------
    {
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
        pg.setGpuDrawOffload(true);
        pg.processMethod(kNv097SetClearRectHorizontal, 0U | (7U << 16), memory);
        pg.processMethod(kNv097SetClearRectVertical, 0U | (7U << 16), memory);
        for (std::uint32_t i = 0U; i < kNv2aGpuDrawMaxCommands; ++i) {
            pg.clear(0x000000F0U);
        }
        pg.clear(0x000000F0U);  // command 4097 -> overflow
        CHECK(pg.gpuDrawListFailed());
        CHECK(pg.gpuDrawFailReason() == GpuDrawFailReason::Overflow);
        pg.rearmGpuDrawOffloadAfterOverflow();
        CHECK(pg.gpuDrawOffload());
        CHECK(!pg.gpuDrawListFailed());
        CHECK(pg.gpuDrawList().empty());
        pg.clear(0x000000F0U);  // tail of the dropped frame
        pg.notifyFrameBoundary();  // discards it: no partial frame presented
        CHECK(!pg.gpuReadyFramePending());
        CHECK(pg.gpuDroppedPartialFrames() == 1U);
        CHECK(pg.gpuFlipGatingActive());
        CHECK(pg.gpuDrawList().empty());
        CHECK(pg.gpuCompletedFrames() == 0U);
        // The next frame commits normally.
        pg.clear(0x000000F0U);
        pg.clear(0x000000F0U);
        pg.notifyFrameBoundary();
        CHECK(pg.gpuReadyFramePending());
        CHECK(pg.gpuCompletedFrames() == 1U);
        CHECK(pg.gpuReadyFrameSerializedSize() == 20U + 2U * 20U);
    }

    // --- 8) 60 Hz / 120 Hz extreme polling: 0 partial presentations -----------
    // One guest frame = 2 full clears + 1 RGB triangle + 12 debug-text clears
    // (15 commands), completed by a PCRTC_START scanout flip alternating two
    // surfaces — the same shape as nxdk triangle.xbe. We poll after every
    // single command ("120+ Hz") and after the flip; every presented drawlist
    // must be the complete 15-command frame.
    {
        GuestMemory memory(kGuestRamSize);
        Nv2a2D device(static_cast<std::size_t>(kGuestRamSize));
        Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
        memory.attachNv2a(&device);
        device.attachPgraph(&pg);
        device.reset();
        pg.reset();
        pg.setGpuDrawOffload(true);
        pg.processMethod(kNv097SetSurfaceFormat, 0x00000128U, memory);
        pg.processMethod(kNv097SetSurfacePitch, 0x00000A00U | (0x00000A00U << 16), memory);
        pg.setColorDmaContext(0x000110D0U, 0x00204003U);
        pg.processMethod(kNv097SetDepthTestEnable, 0U, memory);
        pg.processMethod(kNv097SetColorMask, 0x01010101U, memory);
        pg.processMethod(kNv097SetColorClearValue, 0x0010203FU, memory);
        PgraphVertex a;
        PgraphVertex b;
        PgraphVertex c;
        makeTriangle(a, b, c);
        std::vector<std::byte> out(4096);
        int presented = 0;
        int partialFrames = 0;
        int holds = 0;
        std::uint32_t scanout = 0x00800000U;
        auto pull = [&]() -> int {
            if (!pg.gpuReadyFramePending()) {
                return 0;
            }
            if (pg.gpuReadyFrameSerializedSize() > out.size()) {
                return -3;
            }
            const std::size_t written = pg.serializeGpuReadyFrame(out.data(), out.size());
            pg.clearGpuReadyFrame();
            return static_cast<int>(written);
        };
        auto classify = [&](int bytes) {
            // Returns true when the drawlist is the complete 15-command frame:
            // 2 full colour clears, 1 triangle, 12 partial white clears.
            if (bytes != 20 + 2 * 20 + 124 + 12 * 20) {
                return false;
            }
            const std::uint32_t commands = readU32At(out.data(), 8);
            if (commands != 15U) {
                return false;
            }
            int fullClears = 0;
            int triangles = 0;
            int partialClears = 0;
            std::size_t cursor = 20;
            for (std::uint32_t i = 0; i < commands; ++i) {
                const unsigned type = static_cast<unsigned>(std::to_integer<std::uint8_t>(out[cursor]));
                if (type == 1U) {
                    const unsigned x0 = static_cast<unsigned>(std::to_integer<std::uint8_t>(out[cursor + 4])) |
                                        (static_cast<unsigned>(std::to_integer<std::uint8_t>(out[cursor + 5])) << 8);
                    const unsigned y0 = static_cast<unsigned>(std::to_integer<std::uint8_t>(out[cursor + 6])) |
                                        (static_cast<unsigned>(std::to_integer<std::uint8_t>(out[cursor + 7])) << 8);
                    const unsigned x1 = static_cast<unsigned>(std::to_integer<std::uint8_t>(out[cursor + 8])) |
                                        (static_cast<unsigned>(std::to_integer<std::uint8_t>(out[cursor + 9])) << 8);
                    const unsigned y1 = static_cast<unsigned>(std::to_integer<std::uint8_t>(out[cursor + 10])) |
                                        (static_cast<unsigned>(std::to_integer<std::uint8_t>(out[cursor + 11])) << 8);
                    if (x0 == 0U && y0 == 0U && x1 >= 639U && y1 >= 479U) {
                        ++fullClears;
                    } else {
                        ++partialClears;
                    }
                    cursor += 20;
                } else if (type == 2U) {
                    ++triangles;
                    cursor += 124;
                } else {
                    return false;
                }
            }
            return fullClears == 2 && triangles == 1 && partialClears == 12;
        };
        for (int frame = 0; frame < 30; ++frame) {
            // 120+ Hz polling: pull after every single recorded command.
            auto pollMidFrame = [&]() {
                const int r = pull();
                if (r > 0) {
                    ++presented;
                    if (!classify(r)) {
                        ++partialFrames;
                    }
                } else if (r == 0) {
                    ++holds;
                }
            };
            pg.processMethod(kNv097SetClearRectHorizontal, 0U | (639U << 16), memory);
            pg.processMethod(kNv097SetClearRectVertical, 0U | (479U << 16), memory);
            pg.clear(0x000000F0U);
            pollMidFrame();
            pg.clear(0x000000F0U);
            pollMidFrame();
            pg.drawTriangle(a, b, c);
            pollMidFrame();
            pg.processMethod(kNv097SetClearRectHorizontal, 0U | (7U << 16), memory);
            pg.processMethod(kNv097SetClearRectVertical, 0U | (7U << 16), memory);
            for (int glyph = 0; glyph < 12; ++glyph) {
                pg.clear(0x000000F0U);
                pollMidFrame();
            }
            // Scanout flip completes the frame; the very next pull gets it.
            CHECK(putGuest32(memory, kNv2aRegPcrtcStart, scanout));
            scanout = (scanout == 0x00800000U) ? 0x00900000U : 0x00800000U;
            const int r = pull();
            if (r > 0) {
                ++presented;
                if (!classify(r)) {
                    ++partialFrames;
                }
            }
            // Holding: two more pulls without a flip return 0 (keep last frame).
            CHECK(pull() == 0);
            CHECK(pull() == 0);
            ++holds;
            ++holds;
        }
        CHECK(presented == 30);
        CHECK(partialFrames == 0);
        CHECK(holds == 30 * (15 + 2));
        CHECK(pg.gpuCompletedFrames() == 30U);
        CHECK(pg.gpuOverwrittenReadyFrames() == 0U);
        CHECK(pg.gpuDroppedPartialFrames() == 0U);
        CHECK(pg.gpuFlipGatingActive());
    }

    // --- 9) RuntimeSession: CairnFramePresent is an explicit boundary ---------
    {
        CodeBuilder code;
        // CairnFramePresent(0x00800000, 4, 4)  [ordinal 401, thunk slot 0]
        code.emit8(0x6A);
        code.emit8(4);              // push 4 (height)
        code.emit8(0x6A);
        code.emit8(4);              // push 4 (width)
        code.emit8(0x68);
        code.emit32(0x00800000U);   // push pixels
        code.emitBytes({0xFF, 0x15});
        code.emit32(0x12000U);      // call [thunk 0] = ordinal 401
        code.emitBytes({0x83, 0xC4, 0x0C});  // add esp, 12
        // HalReturnToFirmware(0)  [ordinal 49, thunk slot 1]
        code.emit8(0x6A);
        code.emit8(0);
        code.emitBytes({0xFF, 0x15});
        code.emit32(0x12004U);
        code.emit8(0xF4);
        const std::vector<std::byte> xbeBytes = buildRunnableXbe(code.bytes, {401, 49}, {});
        const MemoryReader reader(spanOf(xbeBytes));
        Framebuffer fb(640, 480);
        RuntimeSession session;
        session.attachFramebuffer(&fb);
        CHECK(session.start(reader, "present-gate.xbe"));
        session.setGpuDrawOffload(true);
        session.pgraph().processMethod(kNv097SetColorClearValue, 0x00123456U, session.memory());
        session.pgraph().clear(0x000000F0U);  // staged before the guest presents
        CHECK(!session.pgraph().gpuReadyFramePending());
        while (session.step(1000)) {
        }
        CHECK(session.result().halted);
        CHECK(session.pgraph().gpuCompletedFrames() == 1U);
        CHECK(session.pgraph().gpuFlipGatingActive());
        std::vector<std::byte> out(4096);
        CHECK(session.renderGpuDrawList(out.data(), out.size()) == 40);
        CHECK(session.renderGpuDrawList(out.data(), out.size()) == 0);
        CHECK(session.gpuDrawOffloadEnabled());
    }

    // --- 10) Alpha blending: CPU reference + drawlist recording ---------------
    {
        GuestMemory memory(kGuestRamSize);
        // (a) Legacy path: 50% red over a blue clear with SRC_ALPHA / ONE_MINUS_SRC_ALPHA.
        Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
        pg.processMethod(kNv097SetColorMask, kNv097ColorMaskAll, memory);
        pg.processMethod(kNv097SetColorClearValue, 0x000000FFU, memory);  // opaque blue
        pg.clear(0x000000F0U);
        CHECK(pg.colorPixel(10U, 10U) == 0xFF0000FFU);
        CHECK(!pg.blendEnabled());
        pg.processMethod(kNv097SetBlendEnable, 1U, memory);
        pg.processMethod(kNv097SetBlendFuncSFactor, kNv097BlendSrcAlpha, memory);
        pg.processMethod(kNv097SetBlendFuncDFactor, kNv097BlendOneMinusSrcAlpha, memory);
        CHECK(pg.blendEnabled());
        CHECK(pg.blendSrcFactor() == PgraphBlendFactor::SrcAlpha);
        CHECK(pg.blendDstFactor() == PgraphBlendFactor::OneMinusSrcAlpha);
        CHECK(pg.blendSupported());
        PgraphVertex a;
        PgraphVertex b;
        PgraphVertex c;
        a.x = 0.0F; a.y = 0.0F; a.z = 0.5F; a.r = 1.0F; a.g = 0.0F; a.b = 0.0F; a.a = 0.5F;
        b.x = 100.0F; b.y = 0.0F; b.z = 0.5F; b.r = 1.0F; b.g = 0.0F; b.b = 0.0F; b.a = 0.5F;
        c.x = 0.0F; c.y = 100.0F; c.z = 0.5F; c.r = 1.0F; c.g = 0.0F; c.b = 0.0F; c.a = 0.5F;
        pg.drawTriangle(a, b, c);
        // src = (1,0,0)*0.5 + dst (0,0,1)*0.5 = (128, 0, 128)
        const std::uint32_t blended = pg.colorPixel(10U, 10U);
        CHECK((blended >> 24) == 0xFFU);  // stored alpha stays opaque
        CHECK(((blended >> 16) & 0xFFU) >= 126U && ((blended >> 16) & 0xFFU) <= 129U);
        CHECK(((blended >> 8) & 0xFFU) == 0U);
        CHECK((blended & 0xFFU) >= 126U && (blended & 0xFFU) <= 129U);
        CHECK(pg.stats().blendedPixels > 0U);
        CHECK(pg.colorPixel(300U, 300U) == 0xFF0000FFU);  // outside the triangle: unchanged
        // Disabled blending = opaque overwrite (exact old behaviour).
        pg.processMethod(kNv097SetBlendEnable, 0U, memory);
        pg.drawTriangle(a, b, c);
        CHECK(pg.colorPixel(10U, 10U) == 0xFFFF0000U);
        // Unsupported constant-colour factor: supported() is false, CPU leaves
        // the fragment opaque; the GPU path fails with reason "blend" (-8).
        pg.processMethod(kNv097SetBlendEnable, 1U, memory);
        pg.processMethod(kNv097SetBlendFuncSFactor, 0x8003U, memory);  // CONSTANT_ALPHA
        CHECK(!pg.blendSupported());
        CHECK(pg.blendSrcFactor() == PgraphBlendFactor::Unsupported);
        CHECK(std::string(nv2aGpuDrawFailReasonName(GpuDrawFailReason::Blend)) == "blend");
        CHECK(nv2aGpuDrawPullResultFor(GpuDrawFailReason::Blend) == -8);
        CHECK(std::string(nv2aGpuDrawPullReason(-8)) == "blend");
        CHECK(!nv2aGpuDrawPullTransient(-8));
    }
    {
        // (b) GPU drawlist recording carries the blend state in the CGD1
        // triangle command (flag bit 5 + factor nibbles in the reserved u16).
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
        pg.setGpuDrawOffload(true);
        pg.processMethod(kNv097SetBlendEnable, 1U, memory);
        pg.processMethod(kNv097SetBlendFuncSFactor, kNv097BlendSrcAlpha, memory);
        pg.processMethod(kNv097SetBlendFuncDFactor, kNv097BlendOneMinusSrcAlpha, memory);
        CHECK(pg.gpuDrawOffload());
        PgraphVertex a;
        PgraphVertex b;
        PgraphVertex c;
        makeTriangle(a, b, c);
        pg.drawTriangle(a, b, c, &memory);
        CHECK(!pg.gpuDrawListFailed());
        CHECK(pg.gpuDrawList().size() == 1U);
        const PgraphDrawCommand& cmd = pg.gpuDrawList()[0];
        CHECK(cmd.blendEnable == 1U);
        CHECK(cmd.blendSrcFactor == PgraphBlendFactor::SrcAlpha);
        CHECK(cmd.blendDstFactor == PgraphBlendFactor::OneMinusSrcAlpha);
        std::vector<std::byte> buffer(pg.gpuDrawListSerializedSize());
        CHECK(pg.serializeGpuDrawList(buffer.data(), buffer.size()) == buffer.size());
        // Triangle command starts at offset 20: flags at +1, blend u16 at +14.
        CHECK((static_cast<unsigned>(std::to_integer<std::uint8_t>(buffer[21])) & 32U) == 32U);
        const unsigned factors = static_cast<unsigned>(std::to_integer<std::uint8_t>(buffer[34])) |
                                 (static_cast<unsigned>(std::to_integer<std::uint8_t>(buffer[35])) << 8);
        CHECK((factors & 0x0FU) == static_cast<unsigned>(PgraphBlendFactor::SrcAlpha));
        CHECK(((factors >> 4) & 0x0FU) == static_cast<unsigned>(PgraphBlendFactor::OneMinusSrcAlpha));
        // Blend state is part of the batch key: blending splits batches.
        PgraphDrawCommand plain = cmd;
        plain.blendEnable = 0U;
        PgraphDrawCommand blended = cmd;
        const std::vector<PgraphGpuBatch> batches = planGpuDrawBatches({plain, blended, blended});
        CHECK(batches.size() == 2U);
        CHECK(batches[0].kind == PgraphGpuBatchKind::Triangles);
        CHECK(batches[0].blendEnable == 0U);
        CHECK(batches[1].commandCount == 2U);
        CHECK(batches[1].blendEnable == 1U);
        CHECK(batches[1].blendSrcFactor == static_cast<std::uint8_t>(PgraphBlendFactor::SrcAlpha));
        CHECK(batches[1].blendDstFactor ==
              static_cast<std::uint8_t>(PgraphBlendFactor::OneMinusSrcAlpha));
        // The helper math used by the CPU rasteriser (mirrored by glBlendFunc).
        CHECK(nv2aBlendFactorToGl(PgraphBlendFactor::Zero) == 0U);
        CHECK(nv2aBlendFactorToGl(PgraphBlendFactor::One) == 1U);
        CHECK(nv2aBlendFactorToGl(PgraphBlendFactor::SrcAlpha) == 0x0302U);
        CHECK(nv2aBlendFactorToGl(PgraphBlendFactor::OneMinusSrcAlpha) == 0x0303U);
        CHECK(nv2aBlendFactorToGl(PgraphBlendFactor::SrcAlphaSaturate) == 0x0308U);
        CHECK(nv2aBlendChannel(PgraphBlendFactor::SrcAlpha,
                               PgraphBlendFactor::OneMinusSrcAlpha, 1.0F, 0.0F, 0.5F) == 0.5F);
    }
    {
        // (c) GPU path falls back with reason "blend" for an unsupported
        // factor, and for a combiner alpha that is not the vertex alpha.
        GuestMemory memory(kGuestRamSize);
        Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
        pg.setGpuDrawOffload(true);
        pg.processMethod(kNv097SetBlendEnable, 1U, memory);
        pg.processMethod(kNv097SetBlendFuncSFactor, 0x8001U, memory);  // CONSTANT_COLOR
        PgraphVertex a;
        PgraphVertex b;
        PgraphVertex c;
        makeTriangle(a, b, c);
        pg.drawTriangle(a, b, c, &memory);
        CHECK(pg.gpuDrawListFailed());
        CHECK(pg.gpuDrawFailReason() == GpuDrawFailReason::Blend);
        CHECK(!pg.gpuDrawOffload());
    }
    {
        // Register combiner alpha output != V0.a -> GPU blend fails with
        // reason "blend" (the CPU reference blends with the real combiner
        // alpha, so the GPU only takes over when alpha is the vertex alpha).
        GuestMemory memory(kGuestRamSize);
        PgraphVertex a;
        PgraphVertex b;
        PgraphVertex c;
        makeTriangle(a, b, c);
        auto setTextureReplace = [&memory](Nv2aPgraph& pg) {
            // Final combiner D = T0 (A=B=C=ZERO), texture stage 0 enabled.
            pg.processMethod(kNv097SetCombinerSpecularFogCw0, 0x00000008U, memory);
            pg.processMethod(kNv097SetShaderStageProgram, 1U, memory);
            pg.processMethod(kNv097SetTextureOffset, 0x00020000U, memory);
            pg.processMethod(kNv097SetTextureFormat, (0x12U << 8) | (2U << 4), memory);
            pg.processMethod(kNv097SetTextureFilter, 0U, memory);
            pg.processMethod(kNv097SetTextureImageRect, (2U << 16) | 2U, memory);
            pg.processMethod(kNv097SetTextureControl0, kNv097TextureControl0Enable, memory);
        };
        Nv2aPgraph pg(static_cast<std::size_t>(kGuestRamSize));
        pg.setGpuDrawOffload(true);
        setTextureReplace(pg);
        pg.processMethod(kNv097SetCombinerSpecularFogCw1, 0x00000000U, memory);  // G = ZERO
        pg.processMethod(kNv097SetBlendEnable, 1U, memory);
        pg.processMethod(kNv097SetBlendFuncSFactor, kNv097BlendSrcAlpha, memory);
        pg.processMethod(kNv097SetBlendFuncDFactor, kNv097BlendOneMinusSrcAlpha, memory);
        CHECK(pg.registerCombinerEnabled());
        CHECK(pg.registerCombinerFastPath() == PgraphCombinerFastPath::TextureReplace);
        CHECK(!pg.registerCombinerAlphaIsVertexAlpha());
        pg.drawTriangle(a, b, c, &memory);
        CHECK(pg.gpuDrawListFailed());
        CHECK(pg.gpuDrawFailReason() == GpuDrawFailReason::Blend);
        CHECK(!pg.gpuDrawOffload());
        // G = V0.a (0x14: register 4 = V0, alpha channel): GPU fast path ok.
        Nv2aPgraph ok(static_cast<std::size_t>(kGuestRamSize));
        ok.setGpuDrawOffload(true);
        setTextureReplace(ok);
        ok.processMethod(kNv097SetCombinerSpecularFogCw1, 0x00001400U, memory);
        ok.processMethod(kNv097SetBlendEnable, 1U, memory);
        ok.processMethod(kNv097SetBlendFuncSFactor, kNv097BlendSrcAlpha, memory);
        ok.processMethod(kNv097SetBlendFuncDFactor, kNv097BlendOneMinusSrcAlpha, memory);
        CHECK(ok.registerCombinerFastPath() == PgraphCombinerFastPath::TextureReplace);
        CHECK(ok.registerCombinerAlphaIsVertexAlpha());
        ok.drawTriangle(a, b, c, &memory);
        CHECK(!ok.gpuDrawListFailed());
        CHECK(ok.gpuDrawList().size() == 1U);
        CHECK(ok.gpuDrawList()[0].blendEnable == 1U);
        CHECK(ok.gpuDrawList()[0].textureReplace == 1U);
    }
}

// --- Phase 21: XID log flood fix, hot-path log throttling -------------------
void testPhase21HotLogThrottle() {
    constexpr std::uint32_t kFrameBase = 0x03FFFF00U;
    constexpr std::uint32_t kOutVa = 0x00015000U;

    // 10,000 CairnXidRead polls (the Input Demo tight loop): at most 10 log
    // lines (3 verbatim + summary every 4096 folded calls). The guest data is
    // still written on every call.
    {
        GuestMemory memory;
        CpuState cpu;
        KernelHle hle(memory, cpu, 0x20000U, kTrampolineBase, 400);
        InputState input;
        XboxGamepadState state;
        state.buttons = kPadA | kPadB;
        state.lt = 200;
        state.lx = 1234;
        input.setState(state);
        hle.attachInput(&input);
        bool allPollsOk = true;
        for (int i = 0; i < 10000; ++i) {
            cpu.esp = kFrameBase;
            putGuest32(memory, cpu.esp, 0x1000U);       // return address
            putGuest32(memory, cpu.esp + 4U, kOutVa);    // out pointer
            const KernelHle::DispatchResult r = hle.dispatch(kOrdinalCairnXidRead);
            if (r.exit != ExitReason::None || cpu.eax != 1U) {
                allPollsOk = false;
            }
        }
        CHECK(allPollsOk);
        CHECK(guestRead32(memory, kOutVa) == (kPadA | kPadB));
        CHECK(guestRead32(memory, kOutVa + 4U) == 200U);
        CHECK(guestRead32(memory, kOutVa + 12U) == static_cast<std::uint32_t>(1234));
        CHECK(guestRead32(memory, kOutVa + 28U) == 1U);
        std::size_t xidVerbatim = 0;
        std::size_t xidSummary = 0;
        std::size_t xidTotal = 0;
        for (const std::string& line : hle.logs()) {
            if (line.rfind("[XID] CairnXidRead", 0) == 0) {
                ++xidTotal;
                if (line.find("summary:") != std::string::npos) {
                    ++xidSummary;
                } else {
                    ++xidVerbatim;
                }
            }
        }
        CHECK(xidVerbatim == 3U);
        CHECK(xidSummary == 2U);            // 4096 + 4096 folded at 4099 / 8195
        CHECK(xidTotal <= 10U);
        CHECK(hle.hotLogCount(KernelHle::HotLogKind::XidRead) == 10000U);
        CHECK(hle.suppressedHotLogs() == 9997U);
        CHECK(hle.hotLogSummaryLines() == 2U);
        // Flush emits the remaining 1,805 folded calls exactly once.
        hle.flushHotLogSummaries();
        CHECK(hle.hotLogSummaryLines() == 3U);
        CHECK(hle.logs().back() == "[XID] CairnXidRead summary: 1805 calls folded");
        const std::size_t afterFlush = hle.logs().size();
        hle.flushHotLogSummaries();
        CHECK(hle.logs().size() == afterFlush);
        CHECK(xidTotal + 1U <= 10U);
    }

    // Audio feeder: first 3 submits/generations verbatim, then a summary
    // every 60 folded calls (no string formatting per call).
    {
        GuestMemory memory;
        CpuState cpu;
        KernelHle hle(memory, cpu, 0x20000U, kTrampolineBase, 400);
        AudioBuffer audio;
        hle.attachAudio(&audio);
        bool allSubmitsOk = true;
        for (int i = 0; i < 70; ++i) {
            cpu.esp = kFrameBase;
            putGuest32(memory, cpu.esp, 0x1000U);
            putGuest32(memory, cpu.esp + 4U, 0x00080000U);  // pcm
            putGuest32(memory, cpu.esp + 8U, 8U);           // frames
            putGuest32(memory, cpu.esp + 12U, 48000U);      // rate
            const KernelHle::DispatchResult r = hle.dispatch(kOrdinalCairnAudioSubmit);
            if (r.exit != ExitReason::None || cpu.eax != 8U) {
                allSubmitsOk = false;
            }
        }
        CHECK(allSubmitsOk);
        std::size_t submitLines = 0;
        std::size_t submitVerbatim = 0;
        for (const std::string& line : hle.logs()) {
            if (line.find("[AUDIO] CairnAudioSubmit") != std::string::npos) {
                ++submitLines;
                if (line.find("summary:") == std::string::npos) {
                    ++submitVerbatim;
                }
            }
        }
        CHECK(submitVerbatim == 3U);
        CHECK(submitLines == 4U);  // 3 verbatim + 1 summary (calls 4..63)
        CHECK(hle.logs().back() == "[AUDIO] CairnAudioSubmit summary: 60 calls folded");
        CHECK(hle.hotLogCount(KernelHle::HotLogKind::AudioSubmit) == 70U);
        CHECK(hle.audioSubmitCount() == 70U);

        // Tones fold the same way (5 calls: 3 verbatim + 2 pending).
        for (int i = 0; i < 5; ++i) {
            cpu.esp = kFrameBase;
            putGuest32(memory, cpu.esp, 0x1000U);
            putGuest32(memory, cpu.esp + 4U, 440U);
            putGuest32(memory, cpu.esp + 8U, 10U);
            const KernelHle::DispatchResult r = hle.dispatch(kOrdinalCairnAudioTone);
            if (r.exit != ExitReason::None) {
                CHECK(false);
            }
        }
        CHECK(hle.hotLogCount(KernelHle::HotLogKind::AudioTone) == 5U);
        hle.flushHotLogSummaries();
        CHECK(hle.logs().back() == "[AUDIO] CairnAudioTone summary: 2 calls folded");
    }

    // Timing queries in a guest wait loop are folded too (first 3 verbatim).
    {
        GuestMemory memory;
        CpuState cpu;
        KernelHle hle(memory, cpu, 0x20000U, kTrampolineBase, 400);
        bool allQueriesOk = true;
        for (int i = 0; i < 10; ++i) {
            cpu.esp = kFrameBase;
            putGuest32(memory, cpu.esp, 0x1000U);
            const KernelHle::DispatchResult r = hle.dispatch(kOrdinalKeQueryPerformanceCounter);
            if (r.exit != ExitReason::None) {
                allQueriesOk = false;
            }
        }
        CHECK(allQueriesOk);
        std::size_t perfVerbatim = 0;
        for (const std::string& line : hle.logs()) {
            if (line.rfind("[HLE] KeQueryPerformanceCounter() -> ", 0) == 0) {
                ++perfVerbatim;
            }
        }
        CHECK(perfVerbatim == 3U);
        CHECK(hle.hotLogCount(KernelHle::HotLogKind::PerfCounter) == 10U);
        for (int i = 0; i < 8; ++i) {
            cpu.esp = kFrameBase;
            putGuest32(memory, cpu.esp, 0x1000U);
            (void)hle.dispatch(kOrdinalKeQueryInterruptTime);
            putGuest32(memory, cpu.esp + 4U, 100U);
            (void)hle.dispatch(kOrdinalKeStallExecutionProcessor);
        }
        CHECK(hle.hotLogCount(KernelHle::HotLogKind::InterruptTime) == 8U);
        CHECK(hle.hotLogCount(KernelHle::HotLogKind::StallExecution) == 8U);
        hle.flushHotLogSummaries();
        CHECK(hle.hotLogSummaryLines() == 3U);  // perf/interrupt/stall tails
    }
    // Interval contract: 10,000 XID polls stay at <= 10 log lines even
    // including the stop-time flush summary.
    {
        GuestMemory memory;
        CpuState cpu;
        KernelHle hle(memory, cpu, 0x20000U, kTrampolineBase, 400);
        bool verdictsOk = true;
        for (int i = 0; i < 10000; ++i) {
            if (hle.throttleHotLog(KernelHle::HotLogKind::XidRead) != (i < 3)) {
                verdictsOk = false;
            }
        }
        CHECK(verdictsOk);
        CHECK(hle.hotLogSummaryLines() == 2U);
        hle.flushHotLogSummaries();
        CHECK(hle.logs().size() <= 10U);
        // Direct throttle calls only emit summaries (2 + 1 flush); the
        // verbatim lines belong to the caller's dispatch path tested above.
        CHECK(hle.logs().size() == 3U);
    }
}

// --- Phase 21: MCPX APU / AC'97 (ACI) MMIO foundation -----------------------
void testPhase21McpxApuAc97() {
    std::byte out4[4] = {};
    auto rd16 = [](const GuestMemory& memory, std::uint32_t address) -> std::uint16_t {
        std::byte b[2] = {};
        if (!memory.read(address, std::span<std::byte>(b, 2))) {
            return 0xFFFFU;
        }
        return static_cast<std::uint16_t>(std::to_integer<std::uint8_t>(b[0]) |
                                          (std::to_integer<std::uint8_t>(b[1]) << 8));
    };
    auto wr16 = [](GuestMemory& memory, std::uint32_t address, std::uint16_t value) {
        const std::byte b[2] = {std::byte{static_cast<std::uint8_t>(value & 0xFFU)},
                                std::byte{static_cast<std::uint8_t>((value >> 8) & 0xFFU)}};
        return memory.write(address, std::span<const std::byte>(b, 2));
    };
    auto rd8 = [](const GuestMemory& memory, std::uint32_t address) -> std::uint8_t {
        std::byte b = std::byte{0};
        if (!memory.read(address, std::span<std::byte>(&b, 1))) {
            return 0xFFU;
        }
        return std::to_integer<std::uint8_t>(b);
    };
    auto wr8 = [](GuestMemory& memory, std::uint32_t address, std::uint8_t value) {
        const std::byte b = std::byte{value};
        return memory.write(address, std::span<const std::byte>(&b, 1));
    };

    // --- Address windows (xboxdevwiki Memory) -------------------------------
    CHECK(McpxApu::kApuBase == 0xFE800000U);
    CHECK(McpxApu::kApuSize == 0x00080000U);
    CHECK(McpxApu::kAciBase == 0xFEC00000U);
    CHECK(McpxApu::kAciSize == 0x00001000U);
    CHECK(McpxApu::isMmioRange(0xFE800000U, 4));
    CHECK(McpxApu::isMmioRange(0xFE87FFFCU, 4));
    CHECK(!McpxApu::isMmioRange(0xFE87FFFCU, 8));
    CHECK(!McpxApu::isMmioRange(0xFE8FFFFCU, 4));
    CHECK(!McpxApu::isMmioRange(0xFE7FFFFCU, 4));
    CHECK(McpxApu::isMmioRange(0xFEC00000U, 4));
    CHECK(McpxApu::isMmioRange(0xFEC00FFCU, 4));
    CHECK(!McpxApu::isMmioRange(0xFEC00FFCU, 8));
    CHECK(!McpxApu::isMmioRange(0xFEC01000U, 4));
    CHECK(!McpxApu::isMmioRange(0xFD000000U, 4));  // NV2A window stays separate

    // Without an attached APU the windows are a normal memory fault.
    {
        GuestMemory plain;
        CHECK(!plain.read(0xFE800000U, std::span<std::byte>(out4, 4)));
        CHECK(!plain.read(0xFEC0007CU, std::span<std::byte>(out4, 2)));
    }

    {
        GuestMemory memory;
        McpxApu apu;
        memory.attachApu(&apu);
        CHECK(memory.apu() == &apu);

        // --- Reset values ----------------------------------------------------
        CHECK(apu.apuRegister(McpxApu::kApuRegIsts) == 0U);
        CHECK(apu.apuRegister(McpxApu::kApuRegIen) == 0U);
        CHECK(apu.apuRegister(McpxApu::kApuRegSectl) == 0U);
        CHECK(apu.apuRegister(McpxApu::kApuRegFectl) == 0U);
        CHECK(apu.apuRegister(McpxApu::kApuRegVpvaddr) == 0U);
        CHECK(apu.apuRegister(McpxApu::kApuRegFenaddr) == 0U);
        CHECK(guestRead32(memory, 0xFE80200CU) == 0U);
        CHECK(!apu.irqAsserted());
        CHECK(!apu.frontEndRunning());
        CHECK(apu.audioFrameCounter() == 0U);

        // --- Voice-base and address registers (xemu apu_regs.h) -------------
        putGuest32(memory, 0xFE80202CU, 0x0004A000U);  // NV_PAPU_VPVADDR
        putGuest32(memory, 0xFE802030U, 0x0004B000U);  // NV_PAPU_VPSGEADDR
        putGuest32(memory, 0xFE802034U, 0x0004C000U);  // NV_PAPU_VPSSLADDR
        putGuest32(memory, 0xFE802040U, 0x0004D000U);  // NV_PAPU_GPSADDR
        putGuest32(memory, 0xFE802044U, 0x0004E000U);  // NV_PAPU_GPFADDR
        putGuest32(memory, 0xFE802048U, 0x0004F000U);  // NV_PAPU_EPSADDR
        putGuest32(memory, 0xFE80204CU, 0x00050000U);  // NV_PAPU_EPFADDR
        putGuest32(memory, 0xFE80115CU, 0x00051000U);  // NV_PAPU_FENADDR
        putGuest32(memory, 0xFE802054U, 0x00000010U);  // NV_PAPU_TVL2D
        putGuest32(memory, 0xFE802058U, 0x00000011U);  // NV_PAPU_CVL2D
        putGuest32(memory, 0xFE80205CU, 0x00000012U);  // NV_PAPU_NVL2D
        CHECK(guestRead32(memory, 0xFE80202CU) == 0x0004A000U);
        CHECK(guestRead32(memory, 0xFE802030U) == 0x0004B000U);
        CHECK(guestRead32(memory, 0xFE802034U) == 0x0004C000U);
        CHECK(guestRead32(memory, 0xFE802040U) == 0x0004D000U);
        CHECK(guestRead32(memory, 0xFE802044U) == 0x0004E000U);
        CHECK(guestRead32(memory, 0xFE802048U) == 0x0004F000U);
        CHECK(guestRead32(memory, 0xFE80204CU) == 0x00050000U);
        CHECK(guestRead32(memory, 0xFE80115CU) == 0x00051000U);
        CHECK(guestRead32(memory, 0xFE802054U) == 0x00000010U);
        CHECK(apu.apuRegister(McpxApu::kApuRegVpvaddr) == 0x0004A000U);
        // Runtime callbacks: IEN / FECTL / FEDEC* / FETFORCE also land.
        putGuest32(memory, 0xFE801300U, 0x00000124U);  // FEDECMETH (VOICE_ON)
        putGuest32(memory, 0xFE801304U, 0x00000001U);  // FEDECPARAM
        putGuest32(memory, 0xFE801500U, 0x00000001U);  // FETFORCE0
        putGuest32(memory, 0xFE801504U, 0x00008000U);  // FETFORCE1 (SE2FE_IDLE_VOICE)
        CHECK(guestRead32(memory, 0xFE801300U) == 0x00000124U);
        CHECK(guestRead32(memory, 0xFE801304U) == 0x00000001U);
        CHECK(guestRead32(memory, 0xFE801500U) == 0x00000001U);
        CHECK(guestRead32(memory, 0xFE801504U) == 0x00008000U);
        // 16-bit and 8-bit writes reach the same 32-bit registers.
        wr16(memory, 0xFE802040U, 0x1234U);
        CHECK(apu.apuRegister(McpxApu::kApuRegGpsaddr) == 0x00041234U);  // low half replaced
        wr16(memory, 0xFE802040U + 2U, 0x5678U);
        CHECK(apu.apuRegister(McpxApu::kApuRegGpsaddr) == 0x56781234U);
        wr8(memory, 0xFE802040U, 0xAAU);
        CHECK(apu.apuRegister(McpxApu::kApuRegGpsaddr) == 0x567812AAU);

        // --- VP / GP / EP sub-regions accept accesses (stage 1 = read zero) --
        const std::uint64_t beforeUnsupported = apu.unimplementedRegionAccesses();
        CHECK(memory.write(0xFE830024U, std::span<const std::byte>(
                                            reinterpret_cast<const std::byte*>(&out4), 0)));
        putGuest32(memory, 0xFE820000U, 0x11111111U);  // VP region
        putGuest32(memory, 0xFE830024U, 0x22222222U);  // GP FIFO
        putGuest32(memory, 0xFE850024U, 0x33333333U);  // EP FIFO
        CHECK(guestRead32(memory, 0xFE820000U) == 0U);
        CHECK(guestRead32(memory, 0xFE830024U) == 0U);
        CHECK(guestRead32(memory, 0xFE850024U) == 0U);
        CHECK(apu.unimplementedRegionAccesses() >= beforeUnsupported + 6U);

        // --- Interrupt status / enable / front-end control -------------------
        putGuest32(memory, 0xFE801100U, McpxApu::kFectlFemethmodeTrapped);
        CHECK(!apu.irqAsserted());  // trapped raises FETINTSTS, but IEN=0
        CHECK((apu.apuRegister(McpxApu::kApuRegIsts) & McpxApu::kIstsFetint) != 0U);
        putGuest32(memory, 0xFE801004U, McpxApu::kIstsGint | McpxApu::kIstsFetint);
        CHECK((apu.apuRegister(McpxApu::kApuRegIsts) & McpxApu::kIstsGint) != 0U);
        CHECK(apu.irqAsserted());
        putGuest32(memory, 0xFE801100U, McpxApu::kFectlFemethmodeHalted);
        putGuest32(memory, 0xFE800000U + McpxApu::kApuRegIsts,
                   McpxApu::kIstsFetint | McpxApu::kIstsGint);  // W1C
        CHECK(apu.apuRegister(McpxApu::kApuRegIsts) == 0U);
        CHECK(!apu.irqAsserted());
        // Engine run state: SECTL XCNTMODE != OFF and FECTL != HALTED.
        putGuest32(memory, 0xFE801100U, McpxApu::kFectlFemethmodeFreeRunning);
        putGuest32(memory, 0xFE802000U, 0x00000008U);  // SECTL XCNTMODE != 0
        CHECK(apu.frontEndRunning());
        putGuest32(memory, 0xFE801100U, McpxApu::kFectlFemethmodeHalted);
        CHECK(!apu.frontEndRunning());

        // --- XGSCNT (generated sample counter) and vblank audio frame clock --
        putGuest32(memory, 0xFE80200CU, 0xDEADBEEFU);  // read-only
        CHECK(guestRead32(memory, 0xFE80200CU) == 0U);
        apu.onVblank();
        CHECK(guestRead32(memory, 0xFE80200CU) == 800U);  // 25 frames * 32 samples
        apu.onVblank();
        apu.onVblank();
        apu.onVblank();
        CHECK(guestRead32(memory, 0xFE80200CU) == 4U * 800U);
        CHECK(apu.audioFrameCounter() == 100U);

        // --- FEMEMDATA "magic write" stores to FEMEMADDR ---------------------
        putGuest32(memory, 0xFE801324U, 0x00040000U);
        putGuest32(memory, 0xFE801334U, 0xCAFEBABEU);
        CHECK(guestRead32(memory, 0x00040000U) == 0xCAFEBABEU);
        CHECK(guestRead32(memory, 0x80040000U) == 0xCAFEBABEU);  // kernel RAM alias view
        putGuest32(memory, 0xFE801324U, 0x00040010U);
        putGuest32(memory, 0xFE801334U, 0x13572468U);
        CHECK(guestRead32(memory, 0x00040010U) == 0x13572468U);
        // Out-of-RAM target: the MMIO write still succeeds and is ignored safely.
        putGuest32(memory, 0xFE801324U, 0xFFFFFF00U);
        putGuest32(memory, 0xFE801334U, 0x1U);
        CHECK(guestRead32(memory, 0xFE801334U) == 0x1U);

        // --- AC'97 mixer (NAM at 0xFEC00000, word registers) -----------------
        CHECK(rd16(memory, 0xFEC00000U) == 0x0000U);  // AC97_Reset
        CHECK(rd16(memory, 0xFEC00002U) == McpxApu::kAc97MasterVolumeResetValue);
        CHECK(rd16(memory, 0xFEC00018U) == McpxApu::kAc97PcmOutVolumeResetValue);
        CHECK(rd16(memory, 0xFEC0001CU) == McpxApu::kAc97RecordGainResetValue);
        CHECK(rd16(memory, 0xFEC00026U) == McpxApu::kAc97PowerdownReadyValue);
        CHECK(rd16(memory, 0xFEC00028U) == McpxApu::kAc97ExtendedAudioIdValue);
        CHECK(rd16(memory, 0xFEC0002AU) == McpxApu::kAc97ExtendedAudioCtrlValue);
        CHECK(rd16(memory, 0xFEC0002CU) == McpxApu::kAc97Rate48000Value);
        CHECK(rd16(memory, 0xFEC0002EU) == McpxApu::kAc97Rate48000Value);
        CHECK(rd16(memory, 0xFEC00030U) == McpxApu::kAc97Rate48000Value);
        CHECK(rd16(memory, 0xFEC00032U) == McpxApu::kAc97Rate48000Value);
        CHECK(rd16(memory, 0xFEC00034U) == McpxApu::kAc97Rate48000Value);
        CHECK(rd16(memory, 0xFEC0007CU) == 0x8384U);  // Vendor ID1 (STAC9700)
        CHECK(rd16(memory, 0xFEC0007EU) == 0x7600U);  // Vendor ID2
        CHECK(apu.ac97MixerRegister(McpxApu::kAc97VendorId1) == 0x8384U);
        CHECK(apu.ac97CodecReady());
        // xemu semantics: byte and 32-bit reads of NAM are not valid (~0).
        CHECK(guestRead32(memory, 0xFEC0007CU) == 0xFFFFFFFFU);
        CHECK(rd8(memory, 0xFEC0007CU) == 0xFFU);
        // Vendor ID / extended audio ID are read-only.
        wr16(memory, 0xFEC0007CU, 0x1234U);
        wr16(memory, 0xFEC0007EU, 0x5678U);
        wr16(memory, 0xFEC00028U, 0xFFFFU);
        CHECK(rd16(memory, 0xFEC0007CU) == 0x8384U);
        CHECK(rd16(memory, 0xFEC0007EU) == 0x7600U);
        CHECK(rd16(memory, 0xFEC00028U) == 0x0809U);
        // Byte write to NAM is ignored (only 16-bit writes reach the codec).
        wr8(memory, 0xFEC0007CU, 0x00U);
        CHECK(rd16(memory, 0xFEC0007CU) == 0x8384U);
        // Volume masks / powerdown ready nibble / record select.
        wr16(memory, 0xFEC00002U, 0xFFFFU);
        CHECK(rd16(memory, 0xFEC00002U) == 0xBF3FU);
        wr16(memory, 0xFEC00018U, 0xFFFFU);
        CHECK(rd16(memory, 0xFEC00018U) == 0x9F1FU);
        wr16(memory, 0xFEC0001CU, 0xFFFFU);
        CHECK(rd16(memory, 0xFEC0001CU) == 0x8F0FU);
        wr16(memory, 0xFEC00026U, 0x0000U);
        CHECK(rd16(memory, 0xFEC00026U) == 0x000FU);  // ready status stays
        wr16(memory, 0xFEC00026U, 0x8100U);
        CHECK(rd16(memory, 0xFEC00026U) == 0x010FU);
        wr16(memory, 0xFEC0001AU, 0xFFFFU);
        CHECK(rd16(memory, 0xFEC0001AU) == 0x0707U);
        // Variable-rate audio: a rate write needs VRA (bit 0 of 0x2A).
        wr16(memory, 0xFEC0002AU, 0x0008U);  // clear VRA -> rates back to 48 kHz
        CHECK(rd16(memory, 0xFEC0002CU) == 0xBB80U);
        CHECK(rd16(memory, 0xFEC00032U) == 0xBB80U);
        wr16(memory, 0xFEC0002CU, 0xAC44U);  // 44.1 kHz rejected without VRA
        CHECK(rd16(memory, 0xFEC0002CU) == 0xBB80U);
        wr16(memory, 0xFEC0002AU, 0x0009U);  // VRA | VRM
        wr16(memory, 0xFEC0002CU, 0xAC44U);
        wr16(memory, 0xFEC00034U, 0xAC44U);
        CHECK(rd16(memory, 0xFEC0002CU) == 0xAC44U);
        CHECK(rd16(memory, 0xFEC00034U) == 0xAC44U);
        // Codec reset register write restores all defaults.
        wr16(memory, 0xFEC00000U, 0x0000U);
        CHECK(rd16(memory, 0xFEC0002CU) == 0xBB80U);
        CHECK(rd16(memory, 0xFEC00034U) == 0xBB80U);
        CHECK(rd16(memory, 0xFEC00002U) == 0x8000U);
        CHECK(rd16(memory, 0xFEC00018U) == 0x8808U);
        CHECK(rd16(memory, 0xFEC0007CU) == 0x8384U);

        // --- AC'97 bus master (NABM at 0xFEC00100): codec ready + status ---
        CHECK(guestRead32(memory, 0xFEC00130U) == McpxApu::kAc97GsCodecReady);
        CHECK((apu.ac97GlobalStatus() & McpxApu::kAc97GsCodecReady) != 0U);
        CHECK(apu.ac97CodecReady());
        // GLOB_CNT: WR/CR bits block the write; valid bits masked to 0x3F.
        putGuest32(memory, 0xFEC0012CU, 0xFFFFFFFFU);
        CHECK(guestRead32(memory, 0xFEC0012CU) == 0U);
        putGuest32(memory, 0xFEC0012CU, 0x00000001U);
        CHECK(guestRead32(memory, 0xFEC0012CU) == 1U);
        putGuest32(memory, 0xFEC0012CU, 0x0000003FU);  // has GC_CR -> ignored
        CHECK(guestRead32(memory, 0xFEC0012CU) == 1U);
        putGuest32(memory, 0xFEC0012CU, 0x00000039U);
        CHECK(guestRead32(memory, 0xFEC0012CU) == 0x39U);
        // GLOB_STA: RO bits ignored, W1C bits clear, valid bits store,
        // codec-ready bit 8 is always reported.
        putGuest32(memory, 0xFEC00130U, 0x00000001U);  // GSCI W1C
        CHECK(guestRead32(memory, 0xFEC00130U) == 0x100U);
        putGuest32(memory, 0xFEC00130U, 0x00004000U);  // B2S12 is RO
        CHECK(guestRead32(memory, 0xFEC00130U) == 0x100U);
        putGuest32(memory, 0xFEC00130U, 0x00020000U);  // MD3 (rw)
        CHECK(guestRead32(memory, 0xFEC00130U) == 0x00020100U);
        // xemu stores GLOB_STA write bits with OR (a 0 write clears nothing).
        putGuest32(memory, 0xFEC00130U, 0U);
        CHECK(guestRead32(memory, 0xFEC00130U) == 0x00020100U);
        // Writing a W1C bit clears it: RCS (bit 15) has no stored effect.
        putGuest32(memory, 0xFEC00130U, 0x00008000U);
        CHECK(guestRead32(memory, 0xFEC00130U) == 0x00020100U);

        // PCM Out block at NAM 0x110 (PO_INDEX 1 -> NABM 0x10).
        CHECK(guestRead32(memory, 0xFEC00110U) == 0U);        // BDBAR reset
        putGuest32(memory, 0xFEC00110U, 0x1234567FU);
        CHECK(guestRead32(memory, 0xFEC00110U) == 0x1234567CU);  // & ~3
        CHECK(rd16(memory, 0xFEC00116U) == McpxApu::kAc97SrDch);  // DMA halted
        wr8(memory, 0xFEC00115U, 5U);  // LVI = 5
        CHECK(guestRead32(memory, 0xFEC00114U) == 0x00010500U);  // civ 0 | lvi 5 | sr 1
        wr8(memory, 0xFEC0011BU, McpxApu::kAc97CrRpbm);  // start
        CHECK(rd16(memory, 0xFEC00116U) == 0U);  // DCH cleared
        CHECK(guestRead32(memory, 0xFEC00114U) == 0x00000500U);  // civ 0, lvi 5, sr 0
        CHECK(guestRead32(memory, 0xFEC00118U) == 0x01010000U);  // picb 0 | piv 1 | cr 1
        wr16(memory, 0xFEC00116U, McpxApu::kAc97SrLvbci);  // W1C nothing set
        CHECK(rd16(memory, 0xFEC00116U) == 0U);
        wr8(memory, 0xFEC0011BU, 0U);  // stop -> DCH set again
        CHECK(rd16(memory, 0xFEC00116U) == McpxApu::kAc97SrDch);
        wr8(memory, 0xFEC0011BU, McpxApu::kAc97CrRr);  // reset registers
        CHECK(guestRead32(memory, 0xFEC00110U) == 0U);
        CHECK(guestRead32(memory, 0xFEC00114U) == 0x00010000U);
        CHECK(guestRead32(memory, 0xFEC00118U) == 0U);

        // PCM In (0x100) / Mic In (0x120) / SPDIF Out (0x170) map to their
        // own bus-master blocks.
        CHECK(rd16(memory, 0xFEC00106U) == McpxApu::kAc97SrDch);
        CHECK(rd16(memory, 0xFEC00126U) == McpxApu::kAc97SrDch);
        CHECK(rd16(memory, 0xFEC00176U) == McpxApu::kAc97SrDch);
        putGuest32(memory, 0xFEC00100U, 0x00010003U);
        putGuest32(memory, 0xFEC00120U, 0x00020003U);
        putGuest32(memory, 0xFEC00170U, 0x00030003U);
        CHECK(guestRead32(memory, 0xFEC00100U) == 0x00010000U);
        CHECK(guestRead32(memory, 0xFEC00120U) == 0x00020000U);
        CHECK(guestRead32(memory, 0xFEC00170U) == 0x00030000U);
        CHECK(guestRead32(memory, 0xFEC00110U) == 0U);  // PCM Out untouched
        // Upper ACI area (0x180..0xFFF) reads zero and accepts writes harmlessly.
        putGuest32(memory, 0xFEC00180U, 0x55AA55AAU);
        CHECK(guestRead32(memory, 0xFEC00180U) == 0U);

        // --- Counters and full reset -----------------------------------------
        CHECK(apu.mmioReads() > 0U);
        CHECK(apu.mmioWrites() > 0U);
        apu.reset();
        CHECK(apu.mmioReads() == 0U);
        CHECK(apu.mmioWrites() == 0U);
        CHECK(apu.unimplementedRegionAccesses() == 0U);
        CHECK(apu.apuRegister(McpxApu::kApuRegIsts) == 0U);
        CHECK(apu.apuRegister(McpxApu::kApuRegVpvaddr) == 0U);
        CHECK(apu.audioFrameCounter() == 0U);
        CHECK(apu.xgscnt() == 0U);
        CHECK(rd16(memory, 0xFEC0007CU) == 0x8384U);
        CHECK(rd16(memory, 0xFEC0002CU) == 0xBB80U);
        CHECK(guestRead32(memory, 0xFEC00130U) == 0x100U);
        CHECK(guestRead32(memory, 0xFEC00110U) == 0U);
    }
}

// --- Phase 21: RuntimeSession wiring + cooperative step yield ---------------
void testPhase21SessionWiringAndYield() {
    // APU / AC'97 device is attached to the live session's guest memory bus
    // and reset on every start().
    {
        const std::vector<std::byte> xbe = loadCrtDemoFixture();
        CHECK(!xbe.empty());
        if (!xbe.empty()) {
            const MemoryReader reader(spanOf(xbe));
            RuntimeSession session;
            CHECK(session.start(reader, "CAIRNX-CRT-Demo.xbe"));
            CHECK(session.memory().apu() == &session.apu());
            CHECK((guestRead32(session.memory(), 0xFEC00130U) & McpxApu::kAc97GsCodecReady) != 0U);
            {
                std::byte b[2] = {};
                CHECK(session.memory().read(0xFEC0007CU, std::span<std::byte>(b, 2)));
                CHECK(std::to_integer<std::uint8_t>(b[0]) == 0x84U);
                CHECK(std::to_integer<std::uint8_t>(b[1]) == 0x83U);
            }
            putGuest32(session.memory(), 0xFE80202CU, 0x0004A000U);
            CHECK(session.apu().apuRegister(McpxApu::kApuRegVpvaddr) == 0x0004A000U);
            session.apu().onVblank();
            CHECK(guestRead32(session.memory(), 0xFE80200CU) == 800U);
            session.stop();
        }
    }

    // Phase 21 cooperative yield: step() returns early (without stopping) when
    // the render thread sets the yield flag, once every 64 guest steps.
    {
        CodeBuilder loop;
        loop.emit8(0xEB);  // jmp $
        loop.emit8(0xFE);
        const std::vector<std::byte> xbe = buildRunnableXbe(loop.bytes, {}, {});
        const MemoryReader reader(spanOf(xbe));
        RuntimeSession session;
        CHECK(session.start(reader, "loop.xbe"));
        std::atomic<bool> yieldFlag{false};
        session.setStepYieldFlag(&yieldFlag);
        // Flag already set: step() returns immediately, session stays running.
        yieldFlag.store(true, std::memory_order_relaxed);
        CHECK(session.step(1000));
        CHECK(session.isRunning());
        CHECK(session.executedSteps() == 0U);
        yieldFlag.store(false, std::memory_order_relaxed);
        CHECK(session.step(1000));
        CHECK(session.executedSteps() == 1000U);
        CHECK(session.cpu().eip == session.result().entryPoint);  // jmp $ loops in place

        // Flag raised mid-batch by another thread interrupts a huge step()
        // call at a 64-step boundary; stepping continues normally afterwards.
        std::thread raiser([&yieldFlag]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            yieldFlag.store(true, std::memory_order_relaxed);
        });
        const std::uint64_t before = session.executedSteps();
        CHECK(session.step(50000000U));
        raiser.join();
        const std::uint64_t executed = session.executedSteps() - before;
        CHECK(session.isRunning());
        CHECK(executed >= 64U);
        CHECK(executed < 50000000U);
        CHECK((executed % 64U) == 0U);
        yieldFlag.store(false, std::memory_order_relaxed);
        CHECK(session.step(1000));
        CHECK(session.executedSteps() - before == executed + 1000U);
        session.setStepYieldFlag(nullptr);
        session.stop();
    }
}

// --- Phase 22: AC'97 PCM Out bus-master DMA engine --------------------------
void testPhase22Ac97PcmOutDma() {
    CHECK(McpxApu::kAc97PcmOutBlock == 1U);
    CHECK(McpxApu::kAc97MaxBdEntries == 32U);
    CHECK(McpxApu::kAc97BdIoc == 0x80000000U);
    CHECK(McpxApu::kAc97BdBup == 0x40000000U);
    CHECK(McpxApu::kAc97BdLengthMask == 0xFFFFU);
    CHECK(McpxApu::kAc97GsPoint == 0x40U);
    CHECK(McpxApu::kAc97CrLvbie == 0x04U);
    CHECK(McpxApu::kAc97CrFeie == 0x08U);
    CHECK(McpxApu::kAc97CrIoce == 0x10U);
    CHECK(McpxApu::kPcmOutFramesPerVblank == 800U);

    constexpr std::uint32_t kNam = 0xFEC00000U;
    constexpr std::uint32_t kPo = 0xFEC00110U;   // NABM PCM Out block
    constexpr std::uint32_t kPoBdbar = kPo + 0x00U;
    constexpr std::uint32_t kPoCiv = kPo + 0x04U;
    constexpr std::uint32_t kPoLvi = kPo + 0x05U;
    constexpr std::uint32_t kPoSr = kPo + 0x06U;
    constexpr std::uint32_t kPoPicb = kPo + 0x08U;
    constexpr std::uint32_t kPoPiv = kPo + 0x0AU;
    constexpr std::uint32_t kPoCr = kPo + 0x0BU;

    auto wr8 = [](GuestMemory& memory, std::uint32_t address, std::uint8_t value) {
        const std::byte b = static_cast<std::byte>(value);
        return memory.write(address, std::span<const std::byte>(&b, 1));
    };
    auto wr16 = [](GuestMemory& memory, std::uint32_t address, std::uint16_t value) {
        const std::byte b[2] = {static_cast<std::byte>(value & 0xFFU), static_cast<std::byte>(value >> 8)};
        return memory.write(address, std::span<const std::byte>(b, 2));
    };
    auto writePcm = [](GuestMemory& memory, std::uint32_t address,
                       const std::vector<std::int16_t>& samples) {
        for (std::size_t i = 0; i < samples.size(); ++i) {
            const std::uint16_t v = static_cast<std::uint16_t>(samples[i]);
            const std::byte b[2] = {static_cast<std::byte>(v & 0xFFU), static_cast<std::byte>(v >> 8)};
            (void)memory.write(address + static_cast<std::uint32_t>(i * 2U),
                               std::span<const std::byte>(b, 2));
        }
    };
    auto writeBd = [](GuestMemory& memory, std::uint32_t bdl, std::uint32_t index,
                      std::uint32_t addr, std::uint32_t ctl) {
        (void)putGuest32(memory, bdl + index * 8U, addr);
        (void)putGuest32(memory, bdl + index * 8U + 4U, ctl);
    };
    auto unmute = [&wr16](GuestMemory& memory) {
        (void)wr16(memory, kNam + 0x02U, 0x0000U);  // Master Volume: 0 dB
        (void)wr16(memory, kNam + 0x18U, 0x0000U);  // PCM Out Volume: 0 dB
    };

    // --- (A) BDL parsing, start, PICB, CIV/PIV, IOC -> BCIS, BUP zeros ---
    {
        GuestMemory memory;
        McpxApu apu;
        memory.attachApu(&apu);
        AudioBuffer audio(4096);
        constexpr std::uint32_t kBdl = 0x00100000U;
        constexpr std::uint32_t kBuf0 = 0x00110000U;
        constexpr std::uint32_t kBuf1 = 0x00120000U;
        writePcm(memory, kBuf0, {1000, -1000, 2000, -2000, 3000, -3000, 4000, -4000});
        writePcm(memory, kBuf1, {5000, -5000, 6000, -6000, 7000, -7000, 8000, -8000});
        writeBd(memory, kBdl, 0, kBuf0, 8U | McpxApu::kAc97BdIoc);
        writeBd(memory, kBdl, 1, kBuf1, 8U | McpxApu::kAc97BdIoc | McpxApu::kAc97BdBup);

        // Reset defaults are muted (master 0x8000 / PCM Out 0x8808).
        float gl = 0.0f, gr = 0.0f;
        bool gm = false;
        apu.pcmOutGain(gl, gr, gm);
        CHECK(gm);
        unmute(memory);
        (void)wr16(memory, kNam + 0x2CU, 0xBB80U);
        apu.pcmOutGain(gl, gr, gm);
        CHECK(!gm);
        CHECK(std::fabs(gl - 1.0f) < 1e-6f && std::fabs(gr - 1.0f) < 1e-6f);
        CHECK(apu.pcmOutSampleRate() == 48000U);
        CHECK(apu.pumpPcmOut(memory, &audio, 8U) == 0U);  // not running yet

        (void)putGuest32(memory, kPoBdbar, kBdl);
        (void)wr8(memory, kPoLvi, 1U);
        CHECK(apu.pcmOutLvi() == 1U);
        CHECK(apu.pcmOutStats().descriptorsFetched == 0U);
        CHECK((apu.pcmOutSr() & McpxApu::kAc97SrDch) != 0U);
        (void)wr8(memory, kPoCr, McpxApu::kAc97CrRpbm | McpxApu::kAc97CrLvbie | McpxApu::kAc97CrIoce);
        CHECK(apu.pcmOutCr() == 0x15U);
        CHECK(apu.pcmOutCiv() == 0U);
        CHECK(apu.pcmOutPiv() == 1U);
        CHECK(apu.pcmOutPicb() == 8U);  // 8 16-bit samples = 4 stereo frames
        CHECK(apu.pcmOutSr() == 0U);    // DCH cleared on start
        CHECK(apu.pcmOutStats().descriptorsFetched == 1U);
        CHECK(apu.pcmOutStats().buffersCompleted == 0U);
        CHECK(!apu.ac97PcmOutIrq());

        CHECK(apu.pumpPcmOut(memory, &audio, 4U) == 4U);
        std::int16_t out[8] = {};
        CHECK(audio.readSamples(out, 4U) == 4U);
        CHECK(out[0] == 1000 && out[1] == -1000 && out[2] == 2000 && out[3] == -2000);
        CHECK(out[4] == 3000 && out[5] == -3000 && out[6] == 4000 && out[7] == -4000);
        CHECK(apu.pcmOutCiv() == 1U);
        CHECK(apu.pcmOutPiv() == 2U);
        CHECK(apu.pcmOutPicb() == 4U);  // 4 of 8 samples remain in buffer 1 (2 prefetched frames)
        CHECK((apu.pcmOutSr() & McpxApu::kAc97SrBcis) != 0U);  // IOC -> BCIS
        CHECK((apu.pcmOutSr() & McpxApu::kAc97SrDch) == 0U);
        CHECK(apu.ac97PcmOutIrq());
        CHECK((apu.ac97GlobalStatus() & McpxApu::kAc97GsPoint) != 0U);
        CHECK(apu.pcmOutStats().buffersCompleted == 1U);
        CHECK(apu.pcmOutStats().sourceFramesRead == 6U);  // 4 played + 2-frame lookahead
        CHECK(apu.pcmOutStats().framesEmitted == 4U);
        CHECK(apu.pcmOutStats().bytesRead == 24U);
        CHECK(apu.pcmOutStats().underrunFrames == 0U);
        CHECK(guestRead16(memory, kPoPicb) == 4U);
        CHECK(guestRead32(memory, kPoCiv) == ((1U) | (1U << 8) | (0x08U << 16)));  // CIV 1, LVI 1, SR BCIS
        // W1C clears BCIS and with it the POINT interrupt.
        (void)wr16(memory, kPoSr, McpxApu::kAc97SrBcis);
        CHECK((apu.pcmOutSr() & McpxApu::kAc97SrBcis) == 0U);
        CHECK(!apu.ac97PcmOutIrq());
        CHECK((apu.ac97GlobalStatus() & McpxApu::kAc97GsPoint) == 0U);

        // Second buffer completes (CIV == LVI): DCH | CELV | LVBCI | BCIS.
        CHECK(apu.pumpPcmOut(memory, &audio, 4U) == 4U);
        CHECK(audio.readSamples(out, 4U) == 4U);
        CHECK(out[0] == 5000 && out[1] == -5000 && out[2] == 6000 && out[3] == -6000);
        CHECK(out[4] == 7000 && out[5] == -7000 && out[6] == 8000 && out[7] == -8000);
        CHECK(apu.pcmOutCiv() == 1U);
        CHECK(apu.pcmOutPicb() == 0U);
        CHECK(apu.pcmOutSr() == (McpxApu::kAc97SrDch | McpxApu::kAc97SrCelv |
                                 McpxApu::kAc97SrLvbci | McpxApu::kAc97SrBcis));
        CHECK(apu.ac97PcmOutIrq());  // LVBCI && LVBIE
        CHECK(apu.pcmOutStats().buffersCompleted == 2U);
        CHECK(apu.pcmOutStats().underrunEvents == 1U);
        CHECK(apu.pcmOutStats().underrunFrames == 2U);  // 2 lookahead frames already BUP zeros

        // Last descriptor had BUP set -> zero (silence) padding after the
        // last valid buffer instead of holding the last sample.
        CHECK(apu.pumpPcmOut(memory, &audio, 2U) == 2U);
        CHECK(audio.readSamples(out, 2U) == 2U);
        CHECK(out[0] == 0 && out[1] == 0 && out[2] == 0 && out[3] == 0);
        CHECK(apu.pcmOutStats().underrunFrames == 4U);
        CHECK(apu.pcmOutStats().framesEmitted == 10U);
        (void)wr16(memory, kPoSr, McpxApu::kAc97SrLvbci | McpxApu::kAc97SrBcis);
        CHECK(apu.pcmOutSr() == (McpxApu::kAc97SrDch | McpxApu::kAc97SrCelv));
        CHECK(!apu.ac97PcmOutIrq());
    }

    // --- (B) LVI resume after underrun, BUP hold policy, pause, CR.RR ----
    {
        GuestMemory memory;
        McpxApu apu;
        memory.attachApu(&apu);
        AudioBuffer audio(4096);
        constexpr std::uint32_t kBdl = 0x00100000U;
        constexpr std::uint32_t kBuf0 = 0x00110000U;
        constexpr std::uint32_t kBuf1 = 0x00120000U;
        constexpr std::uint32_t kBuf2 = 0x00130000U;
        writePcm(memory, kBuf0, {1111, -1111});
        writePcm(memory, kBuf1, {2222, -2222});
        writePcm(memory, kBuf2, {3333, -3333});
        writeBd(memory, kBdl, 0, kBuf0, 2U | McpxApu::kAc97BdIoc);
        writeBd(memory, kBdl, 1, kBuf1, 2U | McpxApu::kAc97BdIoc);
        writeBd(memory, kBdl, 2, kBuf2, 2U | McpxApu::kAc97BdIoc);  // no BUP -> hold
        unmute(memory);
        (void)putGuest32(memory, kPoBdbar, kBdl);
        (void)wr8(memory, kPoLvi, 0U);
        (void)wr8(memory, kPoCr, McpxApu::kAc97CrRpbm | McpxApu::kAc97CrLvbie | McpxApu::kAc97CrIoce);
        CHECK(apu.pcmOutCiv() == 0U);
        CHECK(apu.pcmOutPicb() == 2U);
        CHECK(apu.pumpPcmOut(memory, &audio, 1U) == 1U);
        std::int16_t out[2] = {};
        CHECK(audio.readSamples(out, 1U) == 1U);
        CHECK(out[0] == 1111 && out[1] == -1111);
        CHECK((apu.pcmOutSr() & (McpxApu::kAc97SrDch | McpxApu::kAc97SrCelv |
                                 McpxApu::kAc97SrLvbci | McpxApu::kAc97SrBcis)) ==
              (McpxApu::kAc97SrDch | McpxApu::kAc97SrCelv | McpxApu::kAc97SrLvbci | McpxApu::kAc97SrBcis));
        // Buffer 0 had no BUP -> hold the last valid sample.
        CHECK(apu.pumpPcmOut(memory, &audio, 1U) == 1U);
        CHECK(audio.readSamples(out, 1U) == 1U);
        CHECK(out[0] == 1111 && out[1] == -1111);
        CHECK(apu.pcmOutStats().underrunFrames == 3U);  // 1 BUP lookahead + 1 shift + 1 shift

        // Resume by writing LVI while RPBM && DCH: CIV = PIV (1), PIV -> 2.
        (void)wr8(memory, kPoLvi, 1U);
        CHECK(apu.pcmOutCiv() == 1U);
        CHECK(apu.pcmOutPiv() == 2U);
        CHECK(apu.pcmOutPicb() == 2U);
        CHECK((apu.pcmOutSr() & (McpxApu::kAc97SrDch | McpxApu::kAc97SrCelv)) == 0U);
        CHECK(apu.pumpPcmOut(memory, &audio, 1U) == 1U);
        CHECK(audio.readSamples(out, 1U) == 1U);
        CHECK(out[0] == 2222 && out[1] == -2222);
        CHECK(apu.pumpPcmOut(memory, &audio, 1U) == 1U);  // hold 2222
        CHECK(audio.readSamples(out, 1U) == 1U);
        CHECK(out[0] == 2222 && out[1] == -2222);
        CHECK(apu.pcmOutStats().underrunFrames == 6U);

        // Resume again at LVI = 2 -> plays 3333 and holds it.
        (void)wr8(memory, kPoLvi, 2U);
        CHECK(apu.pcmOutCiv() == 2U);
        CHECK(apu.pcmOutPiv() == 3U);
        CHECK(apu.pumpPcmOut(memory, &audio, 1U) == 1U);
        CHECK(audio.readSamples(out, 1U) == 1U);
        CHECK(out[0] == 3333 && out[1] == -3333);
        CHECK(apu.pumpPcmOut(memory, &audio, 1U) == 1U);
        CHECK(audio.readSamples(out, 1U) == 1U);
        CHECK(out[0] == 3333 && out[1] == -3333);
        CHECK(apu.pcmOutStats().underrunFrames == 9U);

        // Pause (RPBM clear): DCH set, pump is a no-op.
        (void)wr8(memory, kPoCr, 0U);
        CHECK(apu.pcmOutCr() == 0U);
        CHECK((apu.pcmOutSr() & McpxApu::kAc97SrDch) != 0U);
        CHECK(apu.pumpPcmOut(memory, &audio, 4U) == 0U);
        // Interrupt enables survive reset-registers (CR.RR keeps DONT_CLEAR).
        (void)wr8(memory, kPoCr, 0x1CU);
        CHECK(apu.pcmOutCr() == 0x1CU);
        (void)wr8(memory, kPoCr, McpxApu::kAc97CrRr);
        CHECK(apu.pcmOutCr() == 0x1CU);
        CHECK(apu.pcmOutSr() == McpxApu::kAc97SrDch);
        CHECK(apu.pcmOutCiv() == 0U && apu.pcmOutLvi() == 0U && apu.pcmOutPiv() == 0U);
        CHECK(apu.pcmOutPicb() == 0U);
        CHECK(guestRead32(memory, kPoBdbar) == 0U);
        CHECK(!apu.ac97PcmOutIrq());
    }

    // --- (C) Zero-length descriptor skip + 32-entry ring wrap loop --------
    {
        GuestMemory memory;
        McpxApu apu;
        memory.attachApu(&apu);
        AudioBuffer audio(4096);
        constexpr std::uint32_t kBdl = 0x00100000U;
        writePcm(memory, 0x00110000U, {101, -101, 102, -102});
        writeBd(memory, kBdl, 0, 0x00110000U, 0U);  // zero-length -> skip
        writeBd(memory, kBdl, 1, 0x00110000U, 4U | McpxApu::kAc97BdIoc);
        unmute(memory);
        (void)putGuest32(memory, kPoBdbar, kBdl);
        (void)wr8(memory, kPoLvi, 1U);
        (void)wr8(memory, kPoCr, McpxApu::kAc97CrRpbm | McpxApu::kAc97CrIoce);
        CHECK(apu.pcmOutCiv() == 0U);
        CHECK(apu.pumpPcmOut(memory, &audio, 2U) == 2U);
        std::int16_t out[4] = {};
        CHECK(audio.readSamples(out, 2U) == 2U);
        CHECK(out[0] == 101 && out[1] == -101 && out[2] == 102 && out[3] == -102);
        CHECK(apu.pcmOutCiv() == 1U);
        CHECK(apu.pcmOutStats().descriptorsFetched == 2U);  // empty BD0 skipped, BD1 played
        CHECK(apu.pcmOutStats().buffersCompleted == 1U);
        CHECK(apu.pcmOutStats().underrunFrames == 2U);  // BUP lookahead after the last buffer
    }
    {
        GuestMemory memory;
        McpxApu apu;
        memory.attachApu(&apu);
        AudioBuffer audio(8192);
        constexpr std::uint32_t kBdl = 0x00100000U;
        constexpr std::uint32_t kBufBase = 0x00110000U;  // 32 buffers x 16 B (4 frames each)
        for (std::uint32_t i = 0; i < 32U; ++i) {
            const std::int16_t base = static_cast<std::int16_t>(100 + i);
            writePcm(memory, kBufBase + i * 16U,
                     {base, static_cast<std::int16_t>(-base),
                      static_cast<std::int16_t>(base + 10), static_cast<std::int16_t>(-(base + 10)),
                      static_cast<std::int16_t>(base + 20), static_cast<std::int16_t>(-(base + 20)),
                      static_cast<std::int16_t>(base + 30), static_cast<std::int16_t>(-(base + 30))});
            writeBd(memory, kBdl, i, kBufBase + i * 16U, 8U | McpxApu::kAc97BdIoc |
                                                               (i == 31U ? McpxApu::kAc97BdBup : 0U));
        }
        unmute(memory);
        (void)putGuest32(memory, kPoBdbar, kBdl);
        (void)wr8(memory, kPoLvi, 1U);
        (void)wr8(memory, kPoCr, McpxApu::kAc97CrRpbm | McpxApu::kAc97CrLvbie | McpxApu::kAc97CrIoce);
        std::vector<int> civSeq;
        bool samplesOk = true;
        bool lviOk = true;
        for (int iteration = 0; iteration < 40; ++iteration) {
            const int civBefore = apu.pcmOutCiv();
            civSeq.push_back(civBefore);
            std::int16_t out[8] = {};
            if (apu.pumpPcmOut(memory, &audio, 4U) != 4U) samplesOk = false;
            if (audio.readSamples(out, 4U) != 4U) samplesOk = false;
            const int base = 100 + civBefore;
            for (int f = 0; f < 4; ++f) {
                if (out[f * 2] != base + f * 10 || out[f * 2 + 1] != -(base + f * 10)) samplesOk = false;
            }
            const std::uint8_t next = static_cast<std::uint8_t>((apu.pcmOutCiv() + 1U) & 31U);
            (void)wr8(memory, kPoLvi, next);  // keep LVI one descriptor ahead
            if (apu.pcmOutLvi() != next) lviOk = false;
        }
        CHECK(samplesOk);
        CHECK(lviOk);
        bool walkOk = true;
        bool sawWrap = false;
        for (std::size_t i = 0; i < civSeq.size(); ++i) {
            if (civSeq[i] != static_cast<int>(i % 32U)) walkOk = false;
            if (i > 0U && civSeq[i] == 0) sawWrap = true;
        }
        CHECK(walkOk);
        CHECK(sawWrap);
        CHECK(apu.pcmOutStats().buffersCompleted == 40U);
        CHECK(apu.pcmOutStats().underrunFrames == 0U);  // LVI kept ahead -> never dry
        CHECK(apu.pcmOutStats().underrunEvents == 0U);
    }

    // --- (D) NAM PCM Front DAC Rate (0x2C): 24 kHz linear resampling --------
    {
        GuestMemory memory;
        McpxApu apu;
        memory.attachApu(&apu);
        AudioBuffer audio(4096);
        constexpr std::uint32_t kBdl = 0x00100000U;
        writePcm(memory, 0x00110000U, {0, 0, 4000, -4000, 8000, -8000, 12000, -12000, 16000, -16000});
        writeBd(memory, kBdl, 0, 0x00110000U, 10U | McpxApu::kAc97BdIoc | McpxApu::kAc97BdBup);
        unmute(memory);
        // Extended Audio Ctrl (0x2A) default 0x0009 has VRA set -> rate accepted.
        (void)wr16(memory, kNam + 0x2CU, 0x5DC0U);  // 24000 Hz
        CHECK(apu.pcmOutSampleRate() == 24000U);
        (void)putGuest32(memory, kPoBdbar, kBdl);
        (void)wr8(memory, kPoLvi, 0U);
        (void)wr8(memory, kPoCr, McpxApu::kAc97CrRpbm | McpxApu::kAc97CrIoce);
        CHECK(apu.pumpPcmOut(memory, &audio, 6U) == 6U);
        std::int16_t out[12] = {};
        CHECK(audio.readSamples(out, 6U) == 6U);
        CHECK(out[0] == 0 && out[1] == 0);          // src 0
        CHECK(out[2] == 2000 && out[3] == -2000);   // midpoint(src0, src1)
        CHECK(out[4] == 4000 && out[5] == -4000);   // src 1
        CHECK(out[6] == 6000 && out[7] == -6000);   // midpoint(src1, src2)
        CHECK(out[8] == 8000 && out[9] == -8000);   // src 2
        CHECK(out[10] == 10000 && out[11] == -10000);  // midpoint(src2, src3)
        CHECK(apu.pcmOutStats().sourceFramesRead == 5U);  // 3 emitted source frames + 2 lookahead
        CHECK(apu.pcmOutStats().framesEmitted == 6U);
        CHECK(apu.pcmOutStats().buffersCompleted == 1U);
        CHECK(apu.pcmOutStats().underrunFrames == 0U);
        // Rate 0 falls back to 48 kHz.
        (void)wr16(memory, kNam + 0x2CU, 0x0000U);
        CHECK(apu.pcmOutSampleRate() == 0U);
    }

    // --- (E) NAM mute bits and Master x PCM Out volume gain ----------------
    {
        GuestMemory memory;
        McpxApu apu;
        memory.attachApu(&apu);
        float l = -1.0f, r = -1.0f;
        bool muted = false;
        apu.pcmOutGain(l, r, muted);
        CHECK(muted);  // reset: master 0x8000 + PCM out 0x8808 both muted
        (void)wr16(memory, kNam + 0x02U, 0x0000U);
        apu.pcmOutGain(l, r, muted);
        CHECK(muted);  // PCM Out reset value 0x8808 still has the mute bit
        (void)wr16(memory, kNam + 0x18U, 0x0000U);
        apu.pcmOutGain(l, r, muted);
        CHECK(!muted);
        CHECK(std::fabs(l - 1.0f) < 1e-6f && std::fabs(r - 1.0f) < 1e-6f);
        // Master fields 31/63, PCM Out fields 15/31 -> (32/63) * (16/31).
        (void)wr16(memory, kNam + 0x02U, 0x1F1FU);
        (void)wr16(memory, kNam + 0x18U, 0x0F0FU);
        apu.pcmOutGain(l, r, muted);
        const float expected = (32.0f / 63.0f) * (16.0f / 31.0f);
        CHECK(!muted);
        CHECK(std::fabs(l - expected) < 1e-5f && std::fabs(r - expected) < 1e-5f);
        // Independent left/right attenuation fields.
        (void)wr16(memory, kNam + 0x02U, 0x0000U);
        (void)wr16(memory, kNam + 0x18U, 0x001FU);  // left 0 -> 1.0, right 0x1F -> 0.0
        apu.pcmOutGain(l, r, muted);
        CHECK(std::fabs(l - 1.0f) < 1e-6f && std::fabs(r - 0.0f) < 1e-6f);
        // Mute bit of either register mutes the output.
        (void)wr16(memory, kNam + 0x02U, 0x8000U);
        (void)wr16(memory, kNam + 0x18U, 0x0000U);
        apu.pcmOutGain(l, r, muted);
        CHECK(muted);
        (void)wr16(memory, kNam + 0x02U, 0x0000U);
        (void)wr16(memory, kNam + 0x18U, 0x8000U);
        apu.pcmOutGain(l, r, muted);
        CHECK(muted);

        // Gain is applied to the emitted samples: master 0x3E3E -> 1/63
        // (~0.01587), PCM Out 0 dB -> 10000 -> 159, 20000 -> 317.
        AudioBuffer audio(1024);
        constexpr std::uint32_t kBdl = 0x00100000U;
        writePcm(memory, 0x00110000U, {10000, -10000, 20000, -20000, 10000, -10000, 20000, -20000});
        writeBd(memory, kBdl, 0, 0x00110000U, 8U | McpxApu::kAc97BdIoc | McpxApu::kAc97BdBup);
        (void)wr16(memory, kNam + 0x02U, 0x3E3EU);
        (void)wr16(memory, kNam + 0x18U, 0x0000U);
        (void)putGuest32(memory, kPoBdbar, kBdl);
        (void)wr8(memory, kPoLvi, 0U);
        (void)wr8(memory, kPoCr, McpxApu::kAc97CrRpbm | McpxApu::kAc97CrIoce);
        CHECK(apu.pumpPcmOut(memory, &audio, 2U) == 2U);
        std::int16_t out[4] = {};
        CHECK(audio.readSamples(out, 2U) == 2U);
        CHECK(out[0] == 159 && out[1] == -159 && out[2] == 317 && out[3] == -317);
        // Muted -> zeros even while the DMA keeps playing.
        (void)wr16(memory, kNam + 0x18U, 0x8000U);
        CHECK(apu.pumpPcmOut(memory, &audio, 2U) == 2U);
        CHECK(audio.readSamples(out, 2U) == 2U);
        CHECK(out[0] == 0 && out[1] == 0 && out[2] == 0 && out[3] == 0);
        CHECK(apu.pcmOutStats().framesEmitted == 4U);
    }

    // --- (F) AudioBuffer headroom, back-pressure and no-overrun pacing -------
    {
        GuestMemory memory;
        McpxApu apu;
        memory.attachApu(&apu);
        AudioBuffer audio(256);
        constexpr std::uint32_t kBdl = 0x00100000U;
        writeBd(memory, kBdl, 0, 0x00110000U, 2048U | McpxApu::kAc97BdIoc);  // 1024 frames
        unmute(memory);
        (void)putGuest32(memory, kPoBdbar, kBdl);
        (void)wr8(memory, kPoLvi, 0U);
        (void)wr8(memory, kPoCr, McpxApu::kAc97CrRpbm | McpxApu::kAc97CrIoce);
        CHECK(apu.pumpPcmOut(memory, &audio, 400U) == 256U);  // clamped to ring capacity
        CHECK(apu.pcmOutStats().framesEmitted == 256U);
        CHECK(audio.freeFrames() == 0U);
        const std::uint16_t picbBefore = apu.pcmOutPicb();
        CHECK(apu.pumpPcmOut(memory, &audio, 400U) == 0U);    // full ring -> no advance
        CHECK(apu.pcmOutStats().framesEmitted == 256U);
        CHECK(apu.pcmOutPicb() == picbBefore);
        CHECK(audio.overrunFrames() == 0U);
        std::int16_t tmp[256] = {};
        CHECK(audio.readSamples(tmp, 100U) == 100U);
        CHECK(apu.pumpPcmOut(memory, &audio, 400U) == 100U);  // exactly the free headroom
        CHECK(apu.pcmOutStats().framesEmitted == 356U);
        CHECK(audio.overrunFrames() == 0U);
        // No AudioBuffer: the engine still advances deterministically, discarding.
        CHECK(apu.pumpPcmOut(memory, nullptr, 50U) == 50U);
        CHECK(apu.pcmOutStats().framesEmitted == 406U);
    }

    // --- (G) Invalid DMA ranges, aliases and full reset -----------------------
    {
        GuestMemory memory;
        McpxApu apu;
        memory.attachApu(&apu);
        AudioBuffer audio(1024);
        unmute(memory);
        // Buffer pointer inside the NV2A MMIO aperture: DMA must refuse it
        // (never route bus-master reads through device MMIO) and halt.
        (void)putGuest32(memory, 0x00100000U, 0xFD600800U);
        (void)putGuest32(memory, 0x00100004U, 4U | McpxApu::kAc97BdIoc);
        (void)putGuest32(memory, kPoBdbar, 0x00100000U);
        (void)wr8(memory, kPoLvi, 0U);
        (void)wr8(memory, kPoCr, McpxApu::kAc97CrRpbm | McpxApu::kAc97CrIoce);
        CHECK(apu.pumpPcmOut(memory, &audio, 2U) == 2U);
        std::int16_t out[4] = {};
        CHECK(audio.readSamples(out, 2U) == 2U);
        CHECK(out[0] == 0 && out[1] == 0 && out[2] == 0 && out[3] == 0);
        CHECK(apu.pcmOutStats().badBufferReads == 1U);
        CHECK((apu.pcmOutSr() & McpxApu::kAc97SrDch) != 0U);

        // BDL pointer outside guest RAM: fetch fails cleanly, silence is emitted.
        apu.reset();
        unmute(memory);
        (void)putGuest32(memory, kPoBdbar, 0xFFFFFF00U);
        (void)wr8(memory, kPoLvi, 0U);
        (void)wr8(memory, kPoCr, McpxApu::kAc97CrRpbm | McpxApu::kAc97CrIoce);
        CHECK(apu.pcmOutStats().badDescriptorReads >= 1U);
        CHECK(apu.pumpPcmOut(memory, &audio, 1U) == 1U);
        CHECK(audio.readSamples(out, 1U) == 1U);
        CHECK(out[0] == 0 && out[1] == 0);
        CHECK(apu.pcmOutStats().badDescriptorReads >= 2U);
        CHECK((apu.pcmOutSr() & McpxApu::kAc97SrDch) != 0U);

        // Kernel RAM alias (0x80000000) for the BDL + Shadow RAM alias
        // (0xF0000000) for the PCM buffer resolve to the same guest RAM.
        apu.reset();
        unmute(memory);
        writePcm(memory, 0x00110000U, {4321, -4321, 5432, -5432});
        (void)putGuest32(memory, 0x00100000U, 0xF0110000U);
        (void)putGuest32(memory, 0x00100004U, 4U | McpxApu::kAc97BdIoc | McpxApu::kAc97BdBup);
        (void)putGuest32(memory, kPoBdbar, 0x80100000U);
        (void)wr8(memory, kPoLvi, 0U);
        (void)wr8(memory, kPoCr, McpxApu::kAc97CrRpbm | McpxApu::kAc97CrIoce);
        CHECK(apu.pumpPcmOut(memory, &audio, 2U) == 2U);
        CHECK(audio.readSamples(out, 2U) == 2U);
        CHECK(out[0] == 4321 && out[1] == -4321 && out[2] == 5432 && out[3] == -5432);
        CHECK(apu.pcmOutStats().badBufferReads == 0U);
        CHECK(apu.pcmOutStats().badDescriptorReads == 0U);

        // Full reset zeroes the DMA engine state and statistics.
        apu.reset();
        CHECK(apu.pcmOutSr() == McpxApu::kAc97SrDch);
        CHECK(apu.pcmOutCr() == 0U);
        CHECK(apu.pcmOutCiv() == 0U && apu.pcmOutLvi() == 0U && apu.pcmOutPiv() == 0U);
        CHECK(apu.pcmOutPicb() == 0U);
        CHECK(apu.pcmOutStats().descriptorsFetched == 0U);
        CHECK(apu.pcmOutStats().buffersCompleted == 0U);
        CHECK(apu.pcmOutStats().framesEmitted == 0U);
        CHECK(apu.pcmOutStats().sourceFramesRead == 0U);
        CHECK(apu.pcmOutStats().underrunFrames == 0U);
        CHECK(!apu.ac97PcmOutIrq());
        CHECK(apu.pumpPcmOut(memory, &audio, 8U) == 0U);
    }
}

// --- Phase 22: CAIRNX-AC97-Demo.xbe end-to-end host probe --------------------
std::vector<std::byte> loadAc97DemoFixture() {
#ifdef CAIRN_TEST_FIXTURE_DIR
    const std::filesystem::path fixtureDir = CAIRN_TEST_FIXTURE_DIR;
#else
    const std::filesystem::path fixtureDir = std::filesystem::path(__FILE__).parent_path() / "fixtures";
#endif
    const std::filesystem::path path = fixtureDir / "CAIRNX-AC97-Demo.xbe";
    std::ifstream input(path, std::ios::binary);
    std::vector<std::byte> bytes;
    if (!input) {
        return bytes;
    }
    input.seekg(0, std::ios::end);
    const std::streamoff size = input.tellg();
    if (size <= 0 || size > 1024 * 1024) {
        return bytes;
    }
    input.seekg(0, std::ios::beg);
    bytes.resize(static_cast<std::size_t>(size));
    input.read(reinterpret_cast<char*>(bytes.data()), size);
    if (!input) {
        bytes.clear();
    }
    return bytes;
}

void testPhase22Ac97DemoXbe() {
    const std::vector<std::byte> xbe = loadAc97DemoFixture();
    CHECK(!xbe.empty());
    if (xbe.empty()) {
        return;
    }
    MemoryReader reader(spanOf(xbe));
    RuntimeSession session;
    AudioBuffer audio(48000);
    CHECK(session.start(reader, "CAIRNX-AC97-Demo.xbe"));
    session.attachAudio(&audio);
    // Skip CPU rasterisation of the endlessly flipped demo frames; the GPU
    // drawlist capture still records every completed NV2A frame.
    session.setGpuDrawOffload(true);

    constexpr std::uint32_t kNam = 0xFEC00000U;
    constexpr std::uint32_t kPoBdbar = 0xFEC00110U;
    constexpr std::uint32_t kPoCiv = 0xFEC00114U;
    constexpr std::uint32_t kPoLvi = 0xFEC00115U;
    constexpr std::uint32_t kPoSr = 0xFEC00116U;
    constexpr std::uint32_t kPoPicb = 0xFEC00118U;
    constexpr std::uint32_t kPoCr = 0xFEC0011BU;

    // Guest setup (PCM synthesis, BDL, NAM mixer, NAM PCM Out start) finishes
    // well before the first 500,000-step virtual blank; stay below that
    // boundary so only the explicit pumpAc97Audio() drives the DMA here.
    CHECK(session.step(200000));
    CHECK(session.step(200000));
    CHECK(session.isRunning());
    CHECK(session.result().exitReason == "none");
    CHECK(session.executedSteps() == 400000U);
    CHECK(guestRead16(session.memory(), kNam + 0x02U) == 0x0000U);  // master unmuted 0 dB
    CHECK(guestRead16(session.memory(), kNam + 0x18U) == 0x0000U);  // PCM out unmuted 0 dB
    CHECK(guestRead16(session.memory(), kNam + 0x2CU) == 0xBB80U);  // 48000 Hz
    CHECK(guestRead32(session.memory(), kPoBdbar) == 0x00A08000U);
    CHECK(guestRead8(session.memory(), kPoCr) == 0x15U);  // RPBM | LVBIE | IOCE
    CHECK((guestRead16(session.memory(), kPoSr) & McpxApu::kAc97SrDch) == 0U);
    CHECK(session.apu().pcmOutStats().descriptorsFetched == 1U);  // BD0 fetched at CR write
    CHECK(session.apu().pcmOutStats().framesEmitted == 0U);
    CHECK(audio.availableFrames() == 0U);

    // Zero audio cheat hooks: the XBE imports only DbgPrint/HalReturnToFirmware
    // and never calls CairnAudioSubmit (403) or CairnAudioTone (404).
    CHECK(session.kernel().audioSubmitCount() == 0U);
    CHECK(session.kernel().audioToneCount() == 0U);
    bool bannerSeen = false;
    bool audioHookLogSeen = false;
    for (const std::string& line : session.logs()) {
        if (line.find("CAIRNX AC97 Demo:") != std::string::npos) bannerSeen = true;
        if (line.find("[AUDIO]") != std::string::npos) audioHookLogSeen = true;
    }
    CHECK(bannerSeen);
    CHECK(!audioHookLogSeen);
    CHECK(session.logs().size() <= 4U);  // one banner, no log flood

    // 41 pump cycles of 800 frames (the same 800 frames per 60 Hz virtual blank
    // the runtime pumps) = 32,800 48 kHz frames strictly from the AC'97 DMA
    // path, crossing the full 32-entry BDL ring once. The guest loop runs
    // 2,000 steps after each pump to extend LVI, redraw and flip the frame.
    constexpr int kPumps = 41;
    constexpr std::size_t kFramesPerPump = 800U;
    std::vector<std::int16_t> pcm;
    pcm.reserve(static_cast<std::size_t>(kPumps) * kFramesPerPump * 2U);
    std::vector<std::int16_t> chunk(kFramesPerPump * 2U);
    std::vector<std::byte> drawList(262144);
    std::vector<int> civSeq;
    std::vector<int> activeX0;
    std::vector<int> pulseX1;
    int completedFrames = 0;
    int holdPulls = 0;
    int failedPulls = 0;
    auto readU16At = [](const std::vector<std::byte>& b, std::size_t off) -> std::uint32_t {
        return static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(b[off])) |
               (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(b[off + 1])) << 8);
    };
    auto readU32At = [&readU16At](const std::vector<std::byte>& b, std::size_t off) -> std::uint32_t {
        return readU16At(b, off) | (readU16At(b, off + 2) << 16);
    };
    auto readF32At = [&readU32At](const std::vector<std::byte>& b, std::size_t off) -> float {
        const std::uint32_t bits = readU32At(b, off);
        float value = 0.0f;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    };
    for (int v = 0; v < kPumps; ++v) {
        CHECK(session.pumpAc97Audio(kFramesPerPump) == kFramesPerPump);
        CHECK(session.step(2000));
        CHECK(session.isRunning());
        CHECK(session.executedSteps() < 500000U);  // no automatic vblank pump yet
        civSeq.push_back(guestRead8(session.memory(), kPoCiv));
        // Pull the latest completed GPU frame (PCRTC_START flip gated).
        const int pull = session.renderGpuDrawList(drawList.data(), drawList.size());
        if (pull > 0) {
            ++completedFrames;
            CHECK(readU32At(drawList, 0) == 0x31444743U);  // "CGD1"
            CHECK(readU32At(drawList, 4) == 1U);
            const std::uint32_t commandCount = readU32At(drawList, 8);
            CHECK(commandCount == 27U);  // 1 clear + 26 triangles
            CHECK(readU32At(drawList, 12) == 0U);  // no textures
            std::size_t off = 20;
            bool activeSeen = false;
            bool pulseSeen = false;
            for (std::uint32_t c = 0; c < commandCount && off + 20 <= drawList.size(); ++c) {
                if (std::to_integer<std::uint8_t>(drawList[off]) == 1U) {
                    if (c == 0) {
                        CHECK(std::to_integer<std::uint8_t>(drawList[off + 1]) == 0x03U);  // colour | depth
                        CHECK(std::to_integer<std::uint8_t>(drawList[off + 2]) == 0x0FU);  // R|G|B|A mask
                        CHECK(readU16At(drawList, off + 4) == 0U && readU16At(drawList, off + 6) == 0U);
                        CHECK(readU16At(drawList, off + 8) == 639U && readU16At(drawList, off + 10) == 479U);
                        CHECK(readU32At(drawList, off + 12) == 0xFF101828U);  // opaque navy
                    }
                    off += 20;
                    continue;
                }
                CHECK(std::to_integer<std::uint8_t>(drawList[off]) == 2U);
                const float r = readF32At(drawList, off + 16 + 12);
                const float g = readF32At(drawList, off + 16 + 16);
                const float b = readF32At(drawList, off + 16 + 20);
                const float x0 = readF32At(drawList, off + 16 + 0);
                const float y0 = readF32At(drawList, off + 16 + 4);
                // Quad triangulation v0,v1,v2: v2 = (x1, y1) of the source quad.
                const float x1v = readF32At(drawList, off + 88 + 0);
                const float y1v = readF32At(drawList, off + 88 + 4);
                if (g > 0.9f && r < 0.3f && b < 0.8f) {  // bright active bar (0.20, 0.95, 0.60)
                    if (!activeSeen) {
                        activeX0.push_back(static_cast<int>(x0 + 0.5f));
                        CHECK(static_cast<int>(x1v + 0.5f) - static_cast<int>(x0 + 0.5f) == 44);
                        CHECK(y0 == 140.0f && y1v == 400.0f);
                    }
                    activeSeen = true;
                } else if (r > 0.9f && g < 0.7f && b < 0.3f) {  // pulse bar (1.0, 0.62, 0.18)
                    if (!pulseSeen) {
                        pulseX1.push_back(static_cast<int>(x1v + 0.5f));
                        CHECK(y0 == 424.0f && y1v == 452.0f);
                    }
                    pulseSeen = true;
                }
                off += 124;
            }
            CHECK(activeSeen);
            CHECK(pulseSeen);
            // Active bar index == CIV & 7; pulse width level == clamp((2048 - PICB) >> 8, 0, 7).
            const int civNow = guestRead8(session.memory(), kPoCiv);
            const int picbNow = guestRead16(session.memory(), kPoPicb);
            int level = (2048 - picbNow) >> 8;
            if (level < 0) level = 0;
            if (level > 7) level = 7;
            CHECK(!activeX0.empty() && activeX0.back() == 60 + (civNow & 7) * 68);
            CHECK(!pulseX1.empty() && pulseX1.back() == 60 + (level + 1) * 65);
        } else if (pull == 0) {
            ++holdPulls;
        } else {
            ++failedPulls;
        }
        const std::size_t got = audio.readSamples(chunk.data(), kFramesPerPump);
        CHECK(got == kFramesPerPump);
        pcm.insert(pcm.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(got * 2U));
    }
    CHECK(completedFrames == kPumps);  // one completed frame per cycle, zero holds
    CHECK(holdPulls == 0);
    CHECK(failedPulls == 0);

    auto& apu = session.apu();
    const McpxApu::PcmOutDmaStats st = apu.pcmOutStats();
    CHECK(st.buffersCompleted == 32U);   // 32,802 source frames / 1024-frame buffers
    CHECK(st.framesEmitted == static_cast<std::uint64_t>(kPumps) * kFramesPerPump);
    CHECK(st.sourceFramesRead == st.framesEmitted + 2U);  // + 2-frame resampler lookahead
    CHECK(st.underrunFrames == 0U);
    CHECK(st.underrunEvents == 0U);
    CHECK(st.badDescriptorReads == 0U);
    CHECK(st.badBufferReads == 0U);
    CHECK((apu.pcmOutSr() & McpxApu::kAc97SrBcis) != 0U);           // IOC -> BCIS latched
    CHECK(apu.ac97PcmOutIrq());
    CHECK((apu.ac97GlobalStatus() & McpxApu::kAc97GsPoint) != 0U);
    CHECK(apu.pcmOutSampleRate() == 48000U);
    // CIV walks the 32-entry ring one descriptor at a time, wraps 31 -> 0 and
    // the guest keeps LVI one descriptor ahead of CIV the whole way.
    bool civStepOk = true;
    bool civWrapSeen = false;
    for (std::size_t i = 1; i < civSeq.size(); ++i) {
        const int delta = (civSeq[i] - civSeq[i - 1] + 32) % 32;
        if (delta != 0 && delta != 1) civStepOk = false;
        if (civSeq[i] == 0 && civSeq[i - 1] == 31) civWrapSeen = true;
    }
    CHECK(civStepOk);
    CHECK(civWrapSeen);
    CHECK(civSeq.back() == 0);  // 32 completions: ring wrapped back to 0
    CHECK(guestRead8(session.memory(), kPoLvi) == 1U);  // LVI = (CIV + 1) & 31

    // --- Audio quality: non-silent stereo triangle melody from real PCM ---
    const std::size_t frames = pcm.size() / 2U;
    CHECK(frames == static_cast<std::size_t>(kPumps) * kFramesPerPump);
    double sumL = 0.0, sumR = 0.0;
    int peakL = 0, peakR = 0;
    std::size_t nonZero = 0;
    std::size_t stereoDiffer = 0;
    for (std::size_t i = 0; i < frames; ++i) {
        const int l = pcm[i * 2];
        const int r = pcm[i * 2 + 1];
        sumL += static_cast<double>(l) * l;
        sumR += static_cast<double>(r) * r;
        peakL = std::max(peakL, std::abs(l));
        peakR = std::max(peakR, std::abs(r));
        if (l != 0 || r != 0) ++nonZero;
        if (std::abs(l - r) > 100) ++stereoDiffer;
    }
    CHECK(nonZero == frames);  // every frame non-silent
    CHECK(peakL >= 13000 && peakL <= 13200);  // 0.40 full-scale triangle (13107)
    CHECK(peakR >= 13000 && peakR <= 13200);
    const double rmsL = std::sqrt(sumL / static_cast<double>(frames));
    const double rmsR = std::sqrt(sumR / static_cast<double>(frames));
    CHECK(rmsL > 7400.0 && rmsL < 7800.0);  // triangle RMS ~ 13107 / sqrt(3) = 7568
    CHECK(rmsR > 7400.0 && rmsR < 7800.0);
    CHECK(stereoDiffer > frames / 4U);  // left = melody, right = fifth harmony

    // Per-1024-frame zero-crossing frequency of the first 8 windows matches the
    // 8-note melody (left) and its x3/2 harmony (right) at 48 kHz.
    static const double kMelodyHz[8] = {261.63, 329.63, 392.00, 523.25, 659.25, 523.25, 392.00, 329.63};
    auto zeroCrossHz = [&pcm](std::size_t start, std::size_t window, int ch) {
        int crossings = 0;
        for (std::size_t i = start + 1; i < start + window; ++i) {
            const int a = pcm[(i - 1) * 2 + ch];
            const int b = pcm[i * 2 + ch];
            if ((a < 0 && b >= 0) || (a >= 0 && b < 0)) ++crossings;
        }
        return static_cast<double>(crossings) * 48000.0 / static_cast<double>(window) / 2.0;
    };
    bool leftNotesOk = true;
    bool rightNotesOk = true;
    for (int w = 0; w < 8; ++w) {
        const double hzL = zeroCrossHz(static_cast<std::size_t>(w) * 1024U, 1024U, 0);
        const double hzR = zeroCrossHz(static_cast<std::size_t>(w) * 1024U, 1024U, 1);
        if (std::fabs(hzL - kMelodyHz[w]) > 30.0) leftNotesOk = false;
        if (std::fabs(hzR - kMelodyHz[w] * 1.5) > 30.0) rightNotesOk = false;
    }
    CHECK(leftNotesOk);
    CHECK(rightNotesOk);

    // The visual bars must have followed the melody: several distinct active
    // bar positions and pulse widths across the captured frames.
    std::vector<int> distinctActive = activeX0;
    std::sort(distinctActive.begin(), distinctActive.end());
    distinctActive.erase(std::unique(distinctActive.begin(), distinctActive.end()), distinctActive.end());
    CHECK(distinctActive.size() >= 4U);
    std::vector<int> distinctPulse = pulseX1;
    std::sort(distinctPulse.begin(), distinctPulse.end());
    distinctPulse.erase(std::unique(distinctPulse.begin(), distinctPulse.end()), distinctPulse.end());
    CHECK(distinctPulse.size() >= 4U);
    for (int x : activeX0) CHECK((x - 60) % 68 == 0 && x >= 60 && x <= 60 + 7 * 68);
    for (int x : pulseX1) CHECK((x - 125) % 65 == 0 && x >= 125 && x <= 580);

    // No log flood after the whole capture.
    CHECK(session.logs().size() <= 4U);
    session.stop();
}

int main() { 
    testReaderBasics();
    testXbeRetail();
    testXbeDebug();
    testXbeUnicodeTitle();
    testXbeErrors();
    testXisoBasic();
    testXisoPartitionBases();
    testXisoCaseInsensitive();
    testXisoMalformed();
    testInspectAndJson();
    testGuestMemory();
    testLoaderAndHelloRun();
    testRunSafety();
    testCpuInstructions();
    testCpuConditionalJumps();
    testKernelHleStubs();
    testInputState();
    testFramebuffer();
    testStatusFrame();
    testRunProgress();
    testVideoSettings();
    testFramebufferGuestAndFilters();
    testRuntimeSession();
    testSessionXidInput();
    testSessionGuestFramebuffer();
    testNv2a2D();
    testSessionNv2a2D();
    testPgraphPushBufferDecoder();
    testPgraphClearSurface();
    testPgraphRasterizerTrianglesAndQuads();
    testPgraphZBuffer();
    testPgraphTextureAndSwizzle();
    testNv2aPgraphMmioAndSubmission();
    testSessionNv2aPgraphPushBuffer();
    testStatusFrameVideoSummary();
    testVfsPathNormalization();
    testVfsXisoTreeAndMount();
    testVfsTitleUserMemory();
    testKernelTimersAndMemory();
    testKernelFileIoUnit();
    testVfsGuestProgramAndSession();
    testAudioBuffer();
    testSessionAudioHooks();
    testBlockCacheUnit();
    testBlockCacheBlockBuilding();
    testBlockCacheEquivalence();
    testPerfStats();
    testHostSaveStore();
    testSaveStateRecovery();
    testSaveStateRejection();
    testPhase11X86Instructions();
    testPhase11X87();
    testPhase11KernelOrdinals();
    testPhase11CrtDemo();
    testPhase12X86Instructions();
    testPhase12CacheEquivalence();
    testPhase12KernelOrdinals();
    testPhase12LoaderTeb();
    testPhase12SehTebDemo();
    testPhase13X86Instructions();
    testPhase13KernelAndFeatures();
    testPhase13CompiledCDemo();
    testPhase14VertexProgramAndDrawArrays();
    testPhase14PfifoPusherAndFireInterrupt();
    testPhase14SseConversions();
    testPhase14KernelGpuOrdinals();
    testPhase15LogThrottleAndRing();
    testPhase15SessionLogBuffer();
    testPhase15RegisterCombiners();
    testPhase16EarlyZAndPresenter();
    testPhase17GpuDrawlistOffload();
    testPhase18GpuBatchPlan();
    testPhase19GpuCombinerOffloadAndOrientation();
    testPhase19HotfixGpuDrawlistRecovery();
    testPhase20CompletedFrameGating();
    testPhase21HotLogThrottle();
    testPhase21McpxApuAc97();
    testPhase21SessionWiringAndYield();
    testPhase22Ac97PcmOutDma();
    testPhase22Ac97DemoXbe();

    if (g_failures == 0) {
        std::printf("cairn_tests: all %d checks passed\n", g_checks);
        return 0;
    }
    std::fprintf(stderr, "cairn_tests: %d of %d checks failed\n", g_failures, g_checks);
    return 1;
}
