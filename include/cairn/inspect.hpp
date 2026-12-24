#pragma once

#include <cstdint>
#include <string>

#include "cairn/reader.hpp"
#include "cairn/xbe.hpp"
#include "cairn/xiso.hpp"

namespace cairn {

enum class GameFormat {
    Unknown,
    Xbe,
    Xiso,
    Iso,
    Error,
};

struct InspectionResult {
    bool ok = false;
    GameFormat format = GameFormat::Unknown;
    std::string displayName;
    std::uint64_t fileSize = 0;
    std::string status;
    std::string error;
    bool hasXbe = false;
    XbeInfo xbe;
    bool hasXiso = false;
    XisoInfo xiso;
};

// Inspects a game file with no assumptions about the source besides random
// access. Uses the file name extension plus magic sniffing.
[[nodiscard]] InspectionResult inspectGameFile(const ByteReader& reader,
                                               const std::string& displayName);

// Single-line-per-field text summary for the desktop CLI.
[[nodiscard]] std::string toText(const InspectionResult& result);

// Dependency-free JSON serialization (manually escaped) for the JNI bridge.
[[nodiscard]] std::string toJson(const InspectionResult& result);

[[nodiscard]] const char* formatToString(GameFormat format);

}  // namespace cairn
