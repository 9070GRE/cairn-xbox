#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>
#include <vector>

#include "cairn/guest_memory.hpp"
#include "cairn/inspect.hpp"
#include "cairn/reader.hpp"
#include "cairn/xbe.hpp"
#include "cairn/xiso.hpp"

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

}  // namespace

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

    if (g_failures == 0) {
        std::printf("cairn_tests: all %d checks passed\n", g_checks);
        return 0;
    }
    std::fprintf(stderr, "cairn_tests: %d of %d checks failed\n", g_failures, g_checks);
    return 1;
}
