#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "cairn/reader.hpp"

namespace cairn {

inline constexpr std::uint32_t kXbeMagic = 0x48454258U;  // "XBEH" (little-endian)
inline constexpr std::uint32_t kXbeEntryKeyRetail = 0xA8FC57ABU;
inline constexpr std::uint32_t kXbeEntryKeyDebug = 0x94859D4BU;
inline constexpr std::uint32_t kXbeKernelThunkKeyRetail = 0x5B6D40B6U;
inline constexpr std::uint32_t kXbeKernelThunkKeyDebug = 0xEFB1F152U;
inline constexpr std::uint32_t kXbeSectionFlagExecutable = 0x00000004U;

struct XbeSection {
    std::string name;
    std::uint32_t flags = 0;
    std::uint32_t virtualAddress = 0;
    std::uint32_t virtualSize = 0;
    std::uint32_t rawAddress = 0;
    std::uint32_t rawSize = 0;
    std::uint32_t nameAddress = 0;
};

struct XbeInfo {
    std::uint32_t baseAddress = 0;
    std::uint32_t sizeOfHeaders = 0;
    std::uint32_t sizeOfImage = 0;
    std::uint32_t sizeOfImageHeader = 0;
    std::uint32_t timeDate = 0;
    std::uint32_t certificateAddress = 0;
    std::uint32_t numberOfSections = 0;
    std::uint32_t sectionHeadersAddress = 0;
    std::uint32_t initFlags = 0;
    std::uint32_t entryPointRaw = 0;
    std::uint32_t entryPoint = 0;
    std::uint32_t entryPointRetail = 0;
    std::uint32_t entryPointDebug = 0;
    std::uint32_t kernelThunkRaw = 0;
    std::uint32_t kernelThunkAddress = 0;
    bool isDebugBuild = false;
    bool hasTitleId = false;
    std::uint32_t titleId = 0;
    std::string titleName;
    std::vector<XbeSection> sections;
};

// Parses an .xbe image from the start of reader. Every offset is bounds checked;
// on failure returns false and fills error with a human-readable reason.
[[nodiscard]] bool parseXbe(const ByteReader& reader, XbeInfo& out, std::string& error);

// Formats a 32-bit Title ID as eight uppercase hex digits (for example 4E4D5832).
[[nodiscard]] std::string formatTitleId(std::uint32_t titleId);

}  // namespace cairn
