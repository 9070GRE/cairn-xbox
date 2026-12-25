#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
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
//
// Phase 10: HostSaveStore below is the concrete directory backend. The hook
// gained optional removal/flush notifications (default no-ops, so existing
// hook implementations keep compiling unchanged).
class VfsSaveHook {
public:
    virtual ~VfsSaveHook() = default;
    virtual void onFileSaved(char drive,
                             const std::string& relativePath,
                             std::span<const std::byte> data) = 0;
    virtual void onFileRemoved(char drive, const std::string& relativePath) {
        (void)drive;
        (void)relativePath;
    }
    virtual void onFlush() {}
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
    [[nodiscard]] VfsSaveHook* saveHook() const noexcept { return saveHook_; }

    // Phase 10: loads a host-persisted file (T:\ or U:\) directly into the
    // in-memory store without notifying the save hook. relativePath uses '/'
    // separators and is normalized with the usual Xbox path rules (escapes
    // rejected, 16 MiB cap). Existing entries with the same canonical path are
    // replaced. Used by HostSaveStore::loadInto() at session start.
    [[nodiscard]] bool importMemoryFile(char drive,
                                        const std::string& relativePath,
                                        std::span<const std::byte> data,
                                        std::string* error = nullptr);

    // Tells the attached save hook to flush pending changes (called when a
    // session stops or restarts). HostSaveStore writes atomically per change,
    // so its onFlush() is a cheap no-op counter.
    void flushSaves();

    // Phase-10 save-state snapshot of the mutable T:/U: memory store plus the
    // open handle table (D:\ index and the disc reader stay untouched).
    struct SnapshotFile {
        char drive = 0;  // 'T' or 'U'
        std::string path;         // canonical lowercase relative path
        std::string displayPath;  // original case with '\\' separators
        std::vector<std::byte> data;
    };
    struct SnapshotDir {
        char drive = 0;
        std::string path;
    };
    struct SnapshotHandle {
        std::uint32_t handle = 0;
        char drive = 0;
        std::string path;
        bool writable = false;
        std::uint64_t position = 0;
        std::uint64_t discOffset = 0;
        std::uint64_t discSize = 0;
    };
    struct Snapshot {
        std::vector<SnapshotFile> files;
        std::vector<SnapshotDir> dirs;
        std::vector<SnapshotHandle> handles;
    };
    [[nodiscard]] Snapshot saveMemoryState() const;
    // Validates the whole snapshot before touching anything.
    [[nodiscard]] bool isValidMemoryState(const Snapshot& snapshot, std::string* error = nullptr) const;
    bool restoreMemoryState(const Snapshot& snapshot, std::string* error = nullptr);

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

// Phase 10: lightweight host-directory save backend (T:\ / U:\ persistence).
//
// Layout:  <root>/<TitleID>/T/<canonical relative path...>
//          <root>/<TitleID>/U/<canonical relative path...>
//
// * Every T:/U: change reported through VfsSaveHook is written atomically
//   (write <file>.tmp, then rename over the target) - a crash never leaves a
//   half-written save. Files are capped at the same 16 MiB as the in-memory VFS.
// * Guest-controlled paths are canonicalized by VirtualFileSystem before they
//   reach the store; the store re-checks every relative path (no "..", no
//   absolute paths, no '\\' or drive/stream characters), so a crafted save name
//   can never escape <root>/<TitleID>/T|U.
// * Title IDs / game keys must be 1..32 ASCII letters, digits, '_' or '-' (the
//   XBE certificate's 8-digit hex Title ID is the normal case; the Android app
//   falls back to a sanitized file-name key when an image has no Title ID) and
//   the root path must not contain a ".." component.
// * loadInto() imports persisted files into a VirtualFileSystem before the
//   guest starts (Android calls it from nativeStartSessionFd).
class HostSaveStore final : public VfsSaveHook {
public:
    HostSaveStore() = default;
    ~HostSaveStore() override = default;
    HostSaveStore(const HostSaveStore&) = delete;
    HostSaveStore& operator=(const HostSaveStore&) = delete;

    static constexpr std::size_t kMaxFileBytes = static_cast<std::size_t>(kVfsMaxMemoryFileSize);
    static constexpr std::size_t kMaxTitleIdLength = 32;

    [[nodiscard]] static bool isValidTitleId(const std::string& titleIdHex) noexcept;
    [[nodiscard]] static bool isSafeRelativePath(const std::string& relativePath) noexcept;

    // Selects <rootPath>/<TITLEID>/ and creates its T and U subdirectories.
    // titleIdHex accepts 1..32 ASCII letters/digits/'_'/'-' (8-hex Title ID in
    // practice; the key is uppercased). Returns false (and keeps the previous
    // configuration) on invalid input.
    [[nodiscard]] bool setSaveRoot(const std::string& rootPath, const std::string& titleIdHex);
    void reset() noexcept;
    [[nodiscard]] bool configured() const noexcept;
    [[nodiscard]] const std::string& rootPath() const noexcept { return rootPath_; }
    [[nodiscard]] const std::string& titleId() const noexcept { return titleId_; }
    [[nodiscard]] std::string driveDirectory(char drive) const;

    // VfsSaveHook: mirror every changed / removed file to the host directory.
    void onFileSaved(char drive,
                     const std::string& relativePath,
                     std::span<const std::byte> data) override;
    void onFileRemoved(char drive, const std::string& relativePath) override;
    void onFlush() override;

    // Direct directory operations (also used by the hook and the tests).
    [[nodiscard]] bool writeHostFile(char drive,
                                     const std::string& relativePath,
                                     std::span<const std::byte> data,
                                     std::string* error = nullptr);
    [[nodiscard]] bool readHostFile(char drive,
                                    const std::string& relativePath,
                                    std::vector<std::byte>& out,
                                    std::string* error = nullptr) const;
    [[nodiscard]] bool removeHostFile(char drive,
                                      const std::string& relativePath,
                                      std::string* error = nullptr);
    [[nodiscard]] std::vector<std::string> listHostFiles(char drive) const;

    // Imports every persisted file below <dir>/T and <dir>/U into the VFS via
    // importMemoryFile(). Oversized, unsafe or unreadable entries are skipped
    // and reported in *error / rejectedWrites. Returns files imported.
    [[nodiscard]] std::size_t loadInto(VirtualFileSystem& vfs, std::string* error = nullptr);

    [[nodiscard]] std::uint64_t filesWritten() const noexcept { return filesWritten_; }
    [[nodiscard]] std::uint64_t filesLoaded() const noexcept { return filesLoaded_; }
    [[nodiscard]] std::uint64_t filesRemoved() const noexcept { return filesRemoved_; }
    [[nodiscard]] std::uint64_t bytesWritten() const noexcept { return bytesWritten_; }
    [[nodiscard]] std::uint32_t rejectedWrites() const noexcept { return rejectedWrites_; }
    [[nodiscard]] std::uint64_t flushes() const noexcept { return flushes_; }
    [[nodiscard]] const std::string& lastError() const noexcept { return lastError_; }

private:
    [[nodiscard]] bool writeHostFileLocked(char drive,
                                           const std::string& relativePath,
                                           std::span<const std::byte> data,
                                           std::string* error);
    [[nodiscard]] bool readHostFileLocked(char drive,
                                          const std::string& relativePath,
                                          std::vector<std::byte>& out,
                                          std::string* error) const;
    [[nodiscard]] bool removeHostFileLocked(char drive,
                                            const std::string& relativePath,
                                            std::string* error);

    mutable std::mutex mutex_;
    std::string rootPath_;
    std::string titleId_;
    std::string saveDir_;  // <rootPath>/<TITLEID>
    std::string lastError_;
    std::uint64_t filesWritten_ = 0;
    std::uint64_t filesLoaded_ = 0;
    std::uint64_t filesRemoved_ = 0;
    std::uint64_t bytesWritten_ = 0;
    std::uint32_t rejectedWrites_ = 0;
    std::uint64_t flushes_ = 0;
};

}  // namespace cairn
