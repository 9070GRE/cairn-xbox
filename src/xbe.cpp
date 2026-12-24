#include "cairn/xbe.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <limits>

namespace cairn {

namespace {

constexpr std::size_t kXbeHeaderSize = 0x178;
constexpr std::size_t kCertificateTitleIdOffset = 0x08;
constexpr std::size_t kCertificateTitleNameOffset = 0x0C;
constexpr std::size_t kCertificateTitleNameUnits = 40;
constexpr std::size_t kCertificateReadSize =
    kCertificateTitleNameOffset + kCertificateTitleNameUnits * 2;  // 0x5C
constexpr std::uint32_t kSectionHeaderSize = 0x38;
constexpr std::uint32_t kMaxSections = 128;
constexpr std::size_t kSectionNameMax = 8;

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

void appendUtf8(std::string& out, std::uint32_t codePoint) {
    if (codePoint <= 0x7F) {
        out.push_back(static_cast<char>(codePoint));
    } else if (codePoint <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (codePoint >> 6)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    } else if (codePoint <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (codePoint >> 12)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (codePoint >> 18)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    }
}

std::string utf16LeToUtf8(const std::uint16_t* units, std::size_t count) {
    std::string out;
    for (std::size_t i = 0; i < count; ++i) {
        std::uint32_t codePoint = units[i];
        if (codePoint == 0) {
            break;
        }
        if (codePoint >= 0xD800 && codePoint <= 0xDBFF) {
            if (i + 1 < count) {
                const std::uint32_t low = units[i + 1];
                if (low >= 0xDC00 && low <= 0xDFFF) {
                    codePoint = 0x10000 + ((codePoint - 0xD800) << 10) + (low - 0xDC00);
                    ++i;
                } else {
                    codePoint = 0xFFFDU;
                }
            } else {
                codePoint = 0xFFFDU;
            }
        } else if (codePoint >= 0xDC00 && codePoint <= 0xDFFF) {
            codePoint = 0xFFFDU;
        }
        appendUtf8(out, codePoint);
    }
    return out;
}

std::string trimTitle(std::string value) {
    auto isJunk = [](unsigned char c) {
        return c <= 0x20 || c == 0x7F;
    };
    std::size_t begin = 0;
    while (begin < value.size() && isJunk(static_cast<unsigned char>(value[begin]))) {
        ++begin;
    }
    std::size_t end = value.size();
    while (end > begin && isJunk(static_cast<unsigned char>(value[end - 1]))) {
        --end;
    }
    return value.substr(begin, end - begin);
}

std::string readSectionName(const ByteReader& reader,
                            std::uint32_t baseAddress,
                            std::uint32_t nameAddress) {
    if (nameAddress < baseAddress) {
        return {};
    }
    const std::uint64_t offset = static_cast<std::uint64_t>(nameAddress) - baseAddress;
    if (offset >= reader.size()) {
        return {};
    }
    const std::uint64_t available = reader.size() - offset;
    const std::size_t want = static_cast<std::size_t>(
        std::min<std::uint64_t>(kSectionNameMax, available));
    if (want == 0) {
        return {};
    }
    std::array<std::byte, kSectionNameMax> buffer{};
    const std::size_t got = reader.readAt(offset, std::span<std::byte>(buffer.data(), want));
    std::string name;
    for (std::size_t i = 0; i < got && i < kSectionNameMax; ++i) {
        const auto c = static_cast<unsigned char>(std::to_integer<std::uint8_t>(buffer[i]));
        if (c == 0) {
            break;
        }
        name.push_back((c >= 0x20 && c <= 0x7E) ? static_cast<char>(c) : '?');
    }
    return name;
}

}  // namespace

std::string formatTitleId(std::uint32_t titleId) {
    char buffer[9] = {};
    std::snprintf(buffer, sizeof(buffer), "%08X", static_cast<unsigned int>(titleId));
    return std::string(buffer);
}

bool parseXbe(const ByteReader& reader, XbeInfo& out, std::string& error) {
    out = XbeInfo{};
    error.clear();

    const std::uint64_t fileSize = reader.size();
    if (fileSize < kXbeHeaderSize) {
        error = "XBE file is too small: " + std::to_string(fileSize) +
                " bytes (header needs at least " + std::to_string(kXbeHeaderSize) + " bytes)";
        return false;
    }

    std::array<std::byte, kXbeHeaderSize> header{};
    if (!reader.readExact(0, std::span<std::byte>(header.data(), header.size()))) {
        error = "failed to read the XBE header";
        return false;
    }

    const std::uint32_t magic = loadU32(header.data());
    if (magic != kXbeMagic) {
        char detail[64] = {};
        std::snprintf(detail, sizeof(detail), "0x%08X", static_cast<unsigned int>(magic));
        error = std::string("invalid XBE magic: expected XBEH (0x48454258), found ") + detail;
        return false;
    }

    out.baseAddress = loadU32(header.data() + 0x104);
    out.sizeOfHeaders = loadU32(header.data() + 0x108);
    out.sizeOfImage = loadU32(header.data() + 0x10C);
    out.sizeOfImageHeader = loadU32(header.data() + 0x110);
    out.timeDate = loadU32(header.data() + 0x114);
    out.certificateAddress = loadU32(header.data() + 0x118);
    out.numberOfSections = loadU32(header.data() + 0x11C);
    out.sectionHeadersAddress = loadU32(header.data() + 0x120);
    out.initFlags = loadU32(header.data() + 0x124);
    out.entryPointRaw = loadU32(header.data() + 0x128);
    out.kernelThunkRaw = loadU32(header.data() + 0x158);

    // Certificate: Title ID and UTF-16LE Title Name.
    if (out.certificateAddress < out.baseAddress) {
        error = "XBE certificate address is below the image base address";
        return false;
    }
    const std::uint64_t certOffset =
        static_cast<std::uint64_t>(out.certificateAddress) - out.baseAddress;
    if (certOffset > fileSize || fileSize - certOffset < kCertificateReadSize) {
        char detail[128] = {};
        std::snprintf(detail, sizeof(detail),
                      "0x%08X is outside the %llu-byte file",
                      static_cast<unsigned int>(out.certificateAddress),
                      static_cast<unsigned long long>(fileSize));
        error = std::string("XBE certificate address ") + detail;
        return false;
    }
    std::array<std::byte, kCertificateReadSize> certificate{};
    if (!reader.readExact(certOffset, std::span<std::byte>(certificate.data(), certificate.size()))) {
        error = "failed to read the XBE certificate";
        return false;
    }
    out.titleId = loadU32(certificate.data() + kCertificateTitleIdOffset);
    out.hasTitleId = true;
    std::array<std::uint16_t, kCertificateTitleNameUnits> titleUnits{};
    for (std::size_t i = 0; i < kCertificateTitleNameUnits; ++i) {
        titleUnits[i] = loadU16(certificate.data() + kCertificateTitleNameOffset + i * 2);
    }
    out.titleName = trimTitle(utf16LeToUtf8(titleUnits.data(), titleUnits.size()));

    // Section headers.
    if (out.numberOfSections > kMaxSections) {
        error = "unreasonable XBE section count: " + std::to_string(out.numberOfSections) +
                " (limit " + std::to_string(kMaxSections) + ")";
        return false;
    }
    if (out.sectionHeadersAddress < out.baseAddress) {
        error = "XBE section headers address is below the image base address";
        return false;
    }
    const std::uint64_t sectionTableOffset =
        static_cast<std::uint64_t>(out.sectionHeadersAddress) - out.baseAddress;
    const std::uint64_t sectionTableBytes =
        static_cast<std::uint64_t>(out.numberOfSections) * kSectionHeaderSize;
    if (sectionTableOffset > fileSize || fileSize - sectionTableOffset < sectionTableBytes) {
        char detail[128] = {};
        std::snprintf(detail, sizeof(detail),
                      "0x%08X for %u sections is outside the %llu-byte file",
                      static_cast<unsigned int>(out.sectionHeadersAddress),
                      static_cast<unsigned int>(out.numberOfSections),
                      static_cast<unsigned long long>(fileSize));
        error = std::string("XBE section header table ") + detail;
        return false;
    }

    out.sections.reserve(out.numberOfSections);
    std::array<std::byte, kSectionHeaderSize> sectionHeader{};
    for (std::uint32_t i = 0; i < out.numberOfSections; ++i) {
        const std::uint64_t offset = sectionTableOffset +
                                     static_cast<std::uint64_t>(i) * kSectionHeaderSize;
        if (!reader.readExact(offset, std::span<std::byte>(sectionHeader.data(), sectionHeader.size()))) {
            error = "failed to read XBE section header " + std::to_string(i);
            return false;
        }
        XbeSection section;
        section.flags = loadU32(sectionHeader.data() + 0x00);
        section.virtualAddress = loadU32(sectionHeader.data() + 0x04);
        section.virtualSize = loadU32(sectionHeader.data() + 0x08);
        section.rawAddress = loadU32(sectionHeader.data() + 0x0C);
        section.rawSize = loadU32(sectionHeader.data() + 0x10);
        section.nameAddress = loadU32(sectionHeader.data() + 0x14);
        section.name = readSectionName(reader, out.baseAddress, section.nameAddress);
        out.sections.push_back(std::move(section));
    }

    // Entry point and kernel thunk XOR decoding. Debug builds leave the high bit
    // of the raw kernel thunk address set in retail-encoded space.
    out.entryPointRetail = out.entryPointRaw ^ kXbeEntryKeyRetail;
    out.entryPointDebug = out.entryPointRaw ^ kXbeEntryKeyDebug;
    const bool debugCandidate = (out.kernelThunkRaw & 0x80000000U) != 0;

    auto inExecutableSection = [&out](std::uint32_t address) {
        for (const XbeSection& section : out.sections) {
            if ((section.flags & kXbeSectionFlagExecutable) == 0) {
                continue;
            }
            const std::uint64_t start = section.virtualAddress;
            const std::uint64_t end = start + section.virtualSize;
            if (address >= start && address < end) {
                return true;
            }
        }
        return false;
    };
    auto inImage = [&out](std::uint32_t address) {
        return address >= out.baseAddress &&
               static_cast<std::uint64_t>(address) - out.baseAddress < out.sizeOfImage;
    };

    const std::uint32_t preferred =
        debugCandidate ? out.entryPointDebug : out.entryPointRetail;
    const std::uint32_t alternate =
        debugCandidate ? out.entryPointRetail : out.entryPointDebug;
    bool chooseDebug = debugCandidate;
    if (inExecutableSection(preferred)) {
        chooseDebug = debugCandidate;
    } else if (inExecutableSection(alternate)) {
        chooseDebug = !debugCandidate;
    } else if (!inImage(preferred) && inImage(alternate)) {
        chooseDebug = !debugCandidate;
    }
    out.isDebugBuild = chooseDebug;
    out.entryPoint = chooseDebug ? out.entryPointDebug : out.entryPointRetail;
    out.kernelThunkAddress =
        out.kernelThunkRaw ^ (chooseDebug ? kXbeKernelThunkKeyDebug : kXbeKernelThunkKeyRetail);

    return true;
}

}  // namespace cairn
