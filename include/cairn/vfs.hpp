#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "cairn/reader.hpp"

namespace cairn {

// Phase-6 virtual file system exposed to the guest as the three Xbox drives:
//
//   D:\  read-only view over the mounted .xiso image (nested directories,
//        case-insensitive paths, file data read directly from the image)
//   T:\  in-memory title data store (read/write/create/truncate)
//   U:\  in-memory user save store (read/write/create/truncate)
//
// T:\ and U:\ files live only in memory, are capped at 16 MiB each and are
// addressed by case-insensitive paths. An optional VfsSaveHook lets a host
// persist saves later; nothing is written to disk by default.

inline constexpr std::uint32_t kVfsMaxMemoryFileSize = 16U * 1024U * 1024U;  // 16 MiB per T:/U: file
inline constexpr std::uint32_t kVfsFirstHandle = 0x100U;
inline constexpr std::size_t kVfsMaxPathLength = 260U;
inline constexpr std::size_t kVfsMaxOpenHandles = 128U;

// Normalized Xbox path. drive is 'D', 'T' or 'U' (uppercase). relative is the
// canonical lowercase path with '/' separators ("" is the drive root) and
// display keeps the original case with '\' separators (for logs / listings).
struct VfsPath {
    char drive = 0;
    std::string relative;
    std::string display;
    bool valid = false;
};

// Accepts:  "\??\D:\foo\bar.txt", "D:\foo\bar.txt", "d:/foo/bar.txt",
// "\Device\CdRom0\foo\bar.txt" (mapped to D:), "\??\T:\..." and "\??\U:\...".
// Rejects ".", ".." (path escape), invalid characters, empty/missing drive,
// unknown drives and over-long paths. Lookup is case-insensitive.
[[nodiscard]] VfsPath normalizeXboxPath(std::string_view rawPath);

enum class VfsStatus {
    Ok = 0,
    NotFound,
    AlreadyExists,
    AccessDenied,
    InvalidPath,
    IsDirectory,
    NotDirectory,
    TooLarge,
    NoMemory,
    TooManyHandles,
    InvalidHandle,
    NotSupported,
    IoError,
};

[[nodiscard]] const char* vfsStatusToString(VfsStatus status) noexcept;

struct VfsFileInfo {
    bool exists = false;
    bool isDirectory = false;
    bool readOnly = false;
    std::uint64_t size = 0;
    std::string displayPath;  // e.g. "D:\data\hello.txt"
};

struct VfsOpenOptions {
    bool read = true;
    bool write = false;
    bool create = false;     // create the file when missing
    bool createNew = false;  // fail with AlreadyExists when the file exists
    bool truncate = false;   // truncate an existing file to zero bytes
};

struct VfsOpenResult {
    VfsStatus status = VfsStatus::InvalidPath;
    std::uint32_t handle = 0;
    bool created = false;
    bool truncated = false;
};

struct VfsIoResult {
    VfsStatus status = VfsStatus::InvalidHandle;
    std::size_t bytes = 0;
};

// Optional host persistence hook. Not installed by default (T:/U: stay
// in-memory only); a desktop build or the Android app can attach one later to
// mirror saves to a host directory.
class VfsSaveHook {
public:
    virtual ~VfsSaveHook() = default;
    virtual void onFileSaved(char drive,
                             const std::string& relativePath,
                             std::span<const std::byte> data) = 0;
};

class VirtualFileSystem final {
public:
    VirtualFileSystem();
    ~VirtualFileSystem();
    VirtualFileSystem(const VirtualFileSystem&) = delete;
    VirtualFileSystem& operator=(const VirtualFileSystem&) = delete;

    // Mounts a .xiso image read-only as D:\ (full nested file index built via
    // parseXisoTree). The reader must outlive the mount.
    [[nodiscard]] bool mountDiscImage(const ByteReader& reader, std::string* error = nullptr);
    void unmountDiscImage();
    [[nodiscard]] bool discMounted() const noexcept { return discMounted_; }
    [[nodiscard]] std::size_t discFileCount() const noexcept { return discFiles_.size(); }
    [[nodiscard]] const std::string& discError() const noexcept { return discError_; }

    [[nodiscard]] VfsFileInfo stat(std::string_view rawPath) const;
    [[nodiscard]] VfsOpenResult open(std::string_view rawPath, const VfsOpenOptions& options = {});
    [[nodiscard]] VfsStatus createDirectory(std::string_view rawPath);
    [[nodiscard]] VfsStatus remove(std::string_view rawPath);

    [[nodiscard]] VfsIoResult read(std::uint32_t handle,
                                   std::uint64_t offset,
                                   std::span<std::byte> destination);
    [[nodiscard]] VfsIoResult write(std::uint32_t handle,
                                    std::uint64_t offset,
                                    std::span<const std::byte> source);
    [[nodiscard]] VfsStatus truncate(std::uint32_t handle, std::uint64_t size);

    [[nodiscard]] bool sizeOf(std::uint32_t handle, std::uint64_t& out) const;
    [[nodiscard]] bool positionOf(std::uint32_t handle, std::uint64_t& out) const;
    [[nodiscard]] bool isWritable(std::uint32_t handle) const;
    [[nodiscard]] bool infoOfHandle(std::uint32_t handle, VfsFileInfo& out) const;
    bool seek(std::uint32_t handle, std::uint64_t position);

    [[nodiscard]] VfsStatus close(std::uint32_t handle);
    [[nodiscard]] bool isOpen(std::uint32_t handle) const;
    [[nodiscard]] std::size_t openHandleCount() const noexcept { return handles_.size(); }

    // Host-side verification helpers (not used by the guest).
    [[nodiscard]] bool readMemoryFile(char drive,
                                      const std::string& canonicalPath,
                                      std::vector<std::byte>& out) const;
    [[nodiscard]] std::size_t memoryFileCount(char drive) const noexcept;

    void setSaveHook(VfsSaveHook* hook) noexcept { saveHook_ = hook; }

private:
    struct MemoryFile {
        std::string displayPath;  // original-case relative path with '\' separators
        std::vector<std::byte> data;
    };
    struct DiscFile {
        std::string displayPath;
        std::uint64_t offset = 0;
        std::uint64_t size = 0;
    };
    struct Handle {
        char drive = 0;
        std::string path;  // canonical relative path
        bool writable = false;
        std::uint64_t position = 0;
        std::uint64_t discOffset = 0;
        std::uint64_t discSize = 0;
    };

    using MemoryMap = std::map<std::string, MemoryFile>;

    [[nodiscard]] MemoryMap& memoryFiles(char drive);
    [[nodiscard]] const MemoryMap& memoryFiles(char drive) const;
    [[nodiscard]] std::set<std::string>& memoryDirs(char drive);
    [[nodiscard]] const std::set<std::string>& memoryDirs(char drive) const;
    [[nodiscard]] std::uint32_t allocateHandle() const;
    void notifySaved(char drive, const std::string& canonicalPath, const MemoryFile& file);

    MemoryMap tFiles_;
    MemoryMap uFiles_;
    std::set<std::string> tDirs_;
    std::set<std::string> uDirs_;
    std::map<std::string, DiscFile> discFiles_;  // canonical lowercase path -> entry
    const ByteReader* discReader_ = nullptr;
    bool discMounted_ = false;
    std::string discError_;
    std::map<std::uint32_t, Handle> handles_;
    VfsSaveHook* saveHook_ = nullptr;
};

}  // namespace cairn
