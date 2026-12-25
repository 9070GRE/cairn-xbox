#include "cairn/xiso.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <unordered_set>

namespace cairn {

namespace {

constexpr std::size_t kDirectoryEntryHeaderSize = 14;
constexpr std::uint8_t kAttributeDirectory = 0x10;
constexpr std::uint16_t kPaddingLink = 0xFFFF;
constexpr std::uint32_t kMinRootDirectorySize = 14;
constexpr std::uint32_t kMaxRootDirectorySize = 32U * 1024U * 1024U;
constexpr std::uint32_t kMaxDirectoryNodes = 65536;
constexpr std::size_t kMaxNameLength = 255;

struct CandidateOffset {
    std::uint64_t magicOffset;
    std::uint64_t partitionBase;
};

// Known game-partition bases: bare/trimmed XISO, xenia-style alternates, and
// full disc dumps (XGD2 0x0FD90000, XGD3 0x02080000, XGD1 0x18300000). The
// descriptor magic sits at partitionBase + 0x10000 for each. Direct offsets
// reported by other tools (0x0FD90000, 0x18300000) are also probed.
constexpr std::array<CandidateOffset, 8> kCandidateOffsets = {{
    {0x00010000ULL, 0x00000000ULL},
    {0x0001FB20ULL, 0x0000FB20ULL},
    {0x00030600ULL, 0x00020600ULL},
    {0x02090000ULL, 0x02080000ULL},
    {0x0FDA0000ULL, 0x0FD90000ULL},
    {0x18310000ULL, 0x18300000ULL},
    {0x18300000ULL, 0x182F0000ULL},
    {0x0FD90000ULL, 0x0FD80000ULL},
}};

std::uint16_t loadU16(const std::byte* data) noexcept {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(std::to_integer<std::uint8_t>(data[0])) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(std::to_integer<std::uint8_t>(data[1])) << 8));
}

std::uint32_t loadU32(const std::byte* data) noexcept {
    return static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(data[0])) |
           (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(data[1])) << 8) |
           (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(data[2])) << 16) |
           (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(data[3])) << 24);
}

bool asciiEqualsIgnoreCase(const std::string& value, std::string_view expected) {
    if (value.size() != expected.size()) {
        return false;
    }
    for (std::size_t i = 0; i < value.size(); ++i) {
        unsigned char a = static_cast<unsigned char>(value[i]);
        unsigned char b = static_cast<unsigned char>(expected[i]);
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

bool findDescriptor(const ByteReader& reader,
                    std::uint64_t& magicOffsetOut,
                    std::uint64_t& partitionBaseOut) {
    const std::uint64_t fileSize = reader.size();
    const std::size_t magicLength = kXisoMagic.size();
    std::array<std::byte, 20> buffer{};
    for (const CandidateOffset& candidate : kCandidateOffsets) {
        if (candidate.magicOffset > fileSize ||
            fileSize - candidate.magicOffset < magicLength) {
            continue;
        }
        if (!reader.readExact(candidate.magicOffset,
                              std::span<std::byte>(buffer.data(), magicLength))) {
            continue;
        }
        if (std::memcmp(buffer.data(), kXisoMagic.data(), magicLength) == 0) {
            magicOffsetOut = candidate.magicOffset;
            partitionBaseOut = candidate.partitionBase;
            return true;
        }
    }
    return false;
}

}  // namespace

bool parseXiso(const ByteReader& reader, XisoInfo& out, std::string& error) {
    out = XisoInfo{};
    error.clear();

    const std::uint64_t fileSize = reader.size();
    if (fileSize < kXisoDescriptorOffset + 0x20) {
        error = "file is too small to be an XDVDFS image: " + std::to_string(fileSize) + " bytes";
        return false;
    }

    std::uint64_t magicOffset = 0;
    std::uint64_t partitionBase = 0;
    if (!findDescriptor(reader, magicOffset, partitionBase)) {
        error = "XDVDFS signature not found (expected MICROSOFT*XBOX*MEDIA at a known partition offset)";
        return false;
    }

    std::array<std::byte, 0x20> descriptor{};
    if (!reader.readExact(magicOffset, std::span<std::byte>(descriptor.data(), descriptor.size()))) {
        error = "failed to read the XDVDFS volume descriptor";
        return false;
    }
    const std::uint32_t rootSector = loadU32(descriptor.data() + 0x14);
    const std::uint32_t rootSize = loadU32(descriptor.data() + 0x18);
    if (rootSize < kMinRootDirectorySize || rootSize > kMaxRootDirectorySize) {
        error = "invalid root directory size: " + std::to_string(rootSize) +
                " bytes (expected " + std::to_string(kMinRootDirectorySize) + ".." +
                std::to_string(kMaxRootDirectorySize) + ")";
        return false;
    }

    if (partitionBase >= fileSize) {
        error = "game partition offset is past the end of the file";
        return false;
    }
    const std::uint64_t partitionSize = fileSize - partitionBase;
    if (static_cast<std::uint64_t>(rootSector) >
        partitionSize / static_cast<std::uint64_t>(kXisoSectorSize)) {
        error = "root directory sector " + std::to_string(rootSector) +
                " is past the end of the image";
        return false;
    }
    const std::uint64_t rootTableOffset =
        partitionBase + static_cast<std::uint64_t>(rootSector) * kXisoSectorSize;
    if (rootTableOffset > fileSize || fileSize - rootTableOffset < rootSize) {
        error = "root directory table (" + std::to_string(rootSize) + " bytes at offset " +
                std::to_string(rootTableOffset) + ") extends past the end of the file";
        return false;
    }

    out.partitionOffset = partitionBase;
    out.magicOffset = magicOffset;
    out.rootSector = rootSector;
    out.rootSize = rootSize;

    std::vector<std::uint32_t> stack;
    stack.push_back(0);  // root node always begins at offset 0 of the table
    std::unordered_set<std::uint32_t> visited;
    std::uint32_t nodeCount = 0;
    std::array<std::byte, kDirectoryEntryHeaderSize> entryHeader{};
    std::array<std::byte, kMaxNameLength> nameBuffer{};

    while (!stack.empty()) {
        const std::uint32_t entryOffset = stack.back();
        stack.pop_back();
        if (!visited.insert(entryOffset).second) {
            ++out.skippedEntries;
            continue;
        }
        if (++nodeCount > kMaxDirectoryNodes) {
            error = "directory table exceeded the " + std::to_string(kMaxDirectoryNodes) +
                    "-node safety limit";
            return false;
        }
        if (static_cast<std::uint64_t>(entryOffset) + kDirectoryEntryHeaderSize > rootSize) {
            ++out.skippedEntries;
            continue;
        }
        if (!reader.readExact(rootTableOffset + entryOffset,
                              std::span<std::byte>(entryHeader.data(), entryHeader.size()))) {
            ++out.skippedEntries;
            continue;
        }
        const std::uint16_t leftLink = loadU16(entryHeader.data() + 0x00);
        const std::uint16_t rightLink = loadU16(entryHeader.data() + 0x02);
        if (leftLink == kPaddingLink && rightLink == kPaddingLink) {
            continue;  // 0xFF padding between entries
        }
        const std::uint32_t sector = loadU32(entryHeader.data() + 0x04);
        const std::uint32_t size = loadU32(entryHeader.data() + 0x08);
        const std::uint8_t attributes = std::to_integer<std::uint8_t>(entryHeader[0x0C]);
        const std::uint8_t nameLength = std::to_integer<std::uint8_t>(entryHeader[0x0D]);
        if (nameLength == 0) {
            continue;
        }
        if (static_cast<std::uint64_t>(entryOffset) + kDirectoryEntryHeaderSize + nameLength >
            rootSize) {
            ++out.skippedEntries;
            continue;
        }
        const std::uint64_t nameOffset = rootTableOffset + entryOffset + kDirectoryEntryHeaderSize;
        if (!reader.readExact(nameOffset, std::span<std::byte>(nameBuffer.data(), nameLength))) {
            ++out.skippedEntries;
            continue;
        }
        std::string name;
        name.reserve(nameLength);
        for (std::size_t i = 0; i < nameLength; ++i) {
            const auto c = std::to_integer<std::uint8_t>(nameBuffer[i]);
            name.push_back((c >= 0x20 && c <= 0x7E) ? static_cast<char>(c) : '?');
        }

        const bool isDirectory = (attributes & kAttributeDirectory) != 0 && size != 0;
        if (isDirectory) {
            ++out.directoryCount;
        } else {
            ++out.fileCount;
            if (out.fileNames.size() < kXisoMaxListedFiles) {
                out.fileNames.push_back(name);
            }
            if (!out.hasDefaultXbe && asciiEqualsIgnoreCase(name, "default.xbe")) {
                out.hasDefaultXbe = true;
                out.defaultXbeSector = sector;
                out.defaultXbeSize = size;
            }
        }

        auto pushChild = [&](std::uint16_t link) {
            if (link == 0 || link == kPaddingLink) {
                return;
            }
            const std::uint64_t childOffset = static_cast<std::uint64_t>(link) * 4;
            if (childOffset + kDirectoryEntryHeaderSize > rootSize) {
                ++out.skippedEntries;
                return;
            }
            stack.push_back(static_cast<std::uint32_t>(childOffset));
        };
        pushChild(rightLink);
        pushChild(leftLink);
    }

    if (out.hasDefaultXbe) {
        const std::uint64_t sectorOffset =
            static_cast<std::uint64_t>(out.defaultXbeSector) * kXisoSectorSize;
        if (sectorOffset > fileSize - partitionBase ||
            fileSize - partitionBase - sectorOffset < out.defaultXbeSize) {
            out.defaultXbeError = "default.xbe (sector " +
                                  std::to_string(out.defaultXbeSector) + ", " +
                                  std::to_string(out.defaultXbeSize) +
                                  " bytes) extends past the end of the image";
        } else {
            out.defaultXbeOffset = partitionBase + sectorOffset;
            if (out.defaultXbeSize == 0) {
                out.defaultXbeError = "default.xbe is empty";
            } else {
                const SliceReader slice(reader, out.defaultXbeOffset, out.defaultXbeSize);
                std::string xbeError;
                if (parseXbe(slice, out.defaultXbe, xbeError)) {
                    out.defaultXbeParsed = true;
                } else {
                    out.defaultXbeError = "default.xbe: " + xbeError;
                }
            }
        }
    }

    return true;
}

namespace {

constexpr std::size_t kMaxTreeDepth = 16;
constexpr std::size_t kMaxTreeEntries = 65536;

bool isValidTreeEntryName(std::string_view name) {
    if (name.empty() || name.size() > kMaxNameLength) {
        return false;
    }
    if (name == "." || name == "..") {
        return false;
    }
    for (const char raw : name) {
        const unsigned char c = static_cast<unsigned char>(raw);
        if (c < 0x20 || c == 0x7F) {
            return false;
        }
        switch (c) {
            case '/':
            case '\\':
            case ':':
            case '*':
            case '?':
            case '"':
            case '<':
            case '>':
            case '|':
                return false;
            default:
                break;
        }
    }
    return true;
}

}  // namespace

bool parseXisoTree(const ByteReader& reader, XisoTree& out, std::string& error) {
    out = XisoTree{};
    if (!parseXiso(reader, out.info, error)) {
        return false;
    }
    const std::uint64_t fileSize = reader.size();
    const std::uint64_t partitionBase = out.info.partitionOffset;

    struct DirectoryTask {
        std::uint64_t tableOffset;
        std::uint32_t tableSize;
        std::string prefix;
        std::size_t depth;
    };
    std::vector<DirectoryTask> directories;
    const std::uint64_t rootTableOffset =
        partitionBase + static_cast<std::uint64_t>(out.info.rootSector) * kXisoSectorSize;
    directories.push_back(DirectoryTask{rootTableOffset, out.info.rootSize, std::string(), 0});

    std::unordered_set<std::uint64_t> visitedTables;
    std::size_t totalNodes = 0;
    std::array<std::byte, kDirectoryEntryHeaderSize> entryHeader{};
    std::array<std::byte, kMaxNameLength> nameBuffer{};

    while (!directories.empty()) {
        DirectoryTask directory = std::move(directories.back());
        directories.pop_back();
        if (directory.depth > kMaxTreeDepth) {
            ++out.skippedEntries;
            continue;
        }
        if (!visitedTables.insert(directory.tableOffset).second) {
            ++out.skippedEntries;  // directory loop (A -> B -> A)
            continue;
        }
        if (directory.tableOffset > fileSize ||
            fileSize - directory.tableOffset < directory.tableSize) {
            ++out.skippedEntries;
            continue;
        }

        std::vector<std::uint32_t> nodes;
        nodes.push_back(0);
        std::unordered_set<std::uint32_t> visitedNodes;
        while (!nodes.empty()) {
            const std::uint32_t entryOffset = nodes.back();
            nodes.pop_back();
            if (!visitedNodes.insert(entryOffset).second) {
                ++out.skippedEntries;
                continue;
            }
            if (++totalNodes > kMaxTreeEntries) {
                out.truncated = true;
                return true;
            }
            if (static_cast<std::uint64_t>(entryOffset) + kDirectoryEntryHeaderSize >
                directory.tableSize) {
                ++out.skippedEntries;
                continue;
            }
            if (!reader.readExact(directory.tableOffset + entryOffset,
                                  std::span<std::byte>(entryHeader.data(), entryHeader.size()))) {
                ++out.skippedEntries;
                continue;
            }
            const std::uint16_t leftLink = loadU16(entryHeader.data() + 0x00);
            const std::uint16_t rightLink = loadU16(entryHeader.data() + 0x02);
            if (leftLink == kPaddingLink && rightLink == kPaddingLink) {
                continue;  // 0xFF padding between entries
            }
            const std::uint32_t sector = loadU32(entryHeader.data() + 0x04);
            const std::uint32_t size = loadU32(entryHeader.data() + 0x08);
            const std::uint8_t attributes = std::to_integer<std::uint8_t>(entryHeader[0x0C]);
            const std::uint8_t nameLength = std::to_integer<std::uint8_t>(entryHeader[0x0D]);
            if (nameLength == 0) {
                continue;
            }
            if (static_cast<std::uint64_t>(entryOffset) + kDirectoryEntryHeaderSize + nameLength >
                directory.tableSize) {
                ++out.skippedEntries;
                continue;
            }
            if (!reader.readExact(directory.tableOffset + entryOffset + kDirectoryEntryHeaderSize,
                                  std::span<std::byte>(nameBuffer.data(), nameLength))) {
                ++out.skippedEntries;
                continue;
            }
            std::string name;
            name.reserve(nameLength);
            for (std::size_t i = 0; i < nameLength; ++i) {
                name.push_back(static_cast<char>(std::to_integer<std::uint8_t>(nameBuffer[i])));
            }
            if (isValidTreeEntryName(name)) {
                const bool isDirectory = (attributes & kAttributeDirectory) != 0;
                const std::string fullPath =
                    directory.prefix.empty() ? name : directory.prefix + "/" + name;
                if (isDirectory) {
                    ++out.directoryCount;
                    if (size >= kMinRootDirectorySize && size <= kMaxRootDirectorySize) {
                        const std::uint64_t childTableOffset =
                            partitionBase + static_cast<std::uint64_t>(sector) * kXisoSectorSize;
                        directories.push_back(
                            DirectoryTask{childTableOffset, size, fullPath, directory.depth + 1});
                    } else if (size != 0) {
                        ++out.skippedEntries;
                    }
                } else {
                    const std::uint64_t dataOffset =
                        partitionBase + static_cast<std::uint64_t>(sector) * kXisoSectorSize;
                    if (dataOffset > fileSize || fileSize - dataOffset < size) {
                        ++out.skippedEntries;
                    } else {
                        out.files.push_back(XisoFileEntry{fullPath, sector, size, dataOffset});
                    }
                }
            } else {
                ++out.skippedEntries;
            }

            auto pushChild = [&](std::uint16_t link) {
                if (link == 0 || link == kPaddingLink) {
                    return;
                }
                const std::uint64_t childOffset = static_cast<std::uint64_t>(link) * 4;
                if (childOffset + kDirectoryEntryHeaderSize > directory.tableSize) {
                    ++out.skippedEntries;
                    return;
                }
                nodes.push_back(static_cast<std::uint32_t>(childOffset));
            };
            pushChild(rightLink);
            pushChild(leftLink);
        }
    }
    return true;
}

}  // namespace cairn
