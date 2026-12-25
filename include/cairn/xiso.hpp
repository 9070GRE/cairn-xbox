#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "cairn/reader.hpp"
#include "cairn/xbe.hpp"

namespace cairn {

inline constexpr std::uint32_t kXisoSectorSize = 2048;
inline constexpr std::uint64_t kXisoDescriptorOffset = 0x10000;
inline constexpr std::string_view kXisoMagic = "MICROSOFT*XBOX*MEDIA";
inline constexpr std::size_t kXisoMaxListedFiles = 24;

struct XisoInfo {
    std::uint64_t partitionOffset = 0;  // start of the game partition within the file
    std::uint64_t magicOffset = 0;      // file offset of the volume descriptor magic
    std::uint32_t rootSector = 0;
    std::uint32_t rootSize = 0;
    std::uint32_t fileCount = 0;
    std::uint32_t directoryCount = 0;
    std::uint32_t skippedEntries = 0;  // malformed links or padding skipped safely
    std::vector<std::string> fileNames;  // representative root-level file names
    bool hasDefaultXbe = false;
    std::uint32_t defaultXbeSector = 0;
    std::uint64_t defaultXbeOffset = 0;
    std::uint32_t defaultXbeSize = 0;
    bool defaultXbeParsed = false;
    std::string defaultXbeError;
    XbeInfo defaultXbe;
};

// Locates the XDVDFS volume descriptor at a known partition offset, walks the
// root directory binary search tree with loop/bounds protection, and parses an
// embedded default.xbe when present.
[[nodiscard]] bool parseXiso(const ByteReader& reader, XisoInfo& out, std::string& error);

// One file inside the XDVDFS directory tree (nested directories included).
struct XisoFileEntry {
    std::string path;        // nested relative path with '/' separators (original case)
    std::uint32_t sector = 0;
    std::uint32_t size = 0;
    std::uint64_t offset = 0;  // absolute byte offset of the file data in the image
};

// Full recursive directory listing used by the phase-6 virtual file system to
// expose the disc image as D:\. Directory names are validated (no '/', '\\',
// ':' or '.'/'..') and traversal is bounded by depth/entry/loop guards.
struct XisoTree {
    XisoInfo info;
    std::vector<XisoFileEntry> files;
    std::uint32_t directoryCount = 0;
    std::uint32_t skippedEntries = 0;
    bool truncated = false;  // hit a safety limit before finishing the listing
};

[[nodiscard]] bool parseXisoTree(const ByteReader& reader, XisoTree& out, std::string& error);

}  // namespace cairn
