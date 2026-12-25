#include "cairn/vfs.hpp"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>

#include "cairn/xiso.hpp"

namespace cairn {

namespace {

namespace fs = std::filesystem;

char lowerAscii(char c) noexcept {
    if (c >= 'A' && c <= 'Z') {
        return static_cast<char>(c - 'A' + 'a');
    }
    return c;
}

char upperAscii(char c) noexcept {
    if (c >= 'a' && c <= 'z') {
        return static_cast<char>(c - 'a' + 'A');
    }
    return c;
}

bool equalsIgnoreCaseAt(const std::string& text, std::size_t at, std::string_view literal) {
    if (text.size() - at < literal.size()) {
        return false;
    }
    for (std::size_t i = 0; i < literal.size(); ++i) {
        if (lowerAscii(text[at + i]) != lowerAscii(literal[i])) {
            return false;
        }
    }
    return true;
}

std::string displayDrivePath(char drive, const std::string& displayRelative) {
    std::string out;
    out.push_back(drive);
    out += ":\\";
    out += displayRelative;
    return out;
}

// Canonical lowercase '/'-separated relative path validator shared by
// importMemoryFile() and HostSaveStore. Rejects escapes (".."), absolute
// paths, empty segments, uppercase bytes and Xbox-invalid characters.
bool isCanonicalVfsRelative(const std::string& path) {
    if (path.empty() || path.size() > kVfsMaxPathLength) {
        return false;
    }
    if (path.front() == '/' || path.back() == '/') {
        return false;
    }
    if (path.find("//") != std::string::npos) {
        return false;
    }
    for (const char raw : path) {
        const unsigned char c = static_cast<unsigned char>(raw);
        if (raw == '\\') {
            return false;
        }
        if (c < 0x20 || c == 0x7F) {
            return false;
        }
        if (raw >= 'A' && raw <= 'Z') {
            return false;  // canonical paths are lowercase
        }
        switch (raw) {
            case '<':
            case '>':
            case '"':
            case '|':
            case '?':
            case '*':
            case ':':
                return false;
            default:
                break;
        }
    }
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t slash = path.find('/', start);
        const std::size_t end = slash == std::string::npos ? path.size() : slash;
        const std::string_view segment(path.data() + start, end - start);
        if (segment.empty() || segment == "." || segment == ".." || segment.size() > 255) {
            return false;
        }
        if (slash == std::string::npos) {
            break;
        }
        start = slash + 1;
    }
    // Cross-check with the guest path normalizer: the input must already be
    // canonical (lowercase, no escapes).
    std::string xboxPath = "U:\\";
    for (const char c : path) {
        xboxPath.push_back(c == '/' ? '\\' : c);
    }
    const VfsPath normalized = normalizeXboxPath(xboxPath);
    return normalized.valid && normalized.drive == 'U' && normalized.relative == path;
}

bool pathContainsDotDot(const std::string& path) {
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t sep = path.find_first_of("/\\", start);
        const std::size_t end = sep == std::string::npos ? path.size() : sep;
        if (path.compare(start, end - start, "..") == 0 && end - start == 2) {
            return true;
        }
        if (sep == std::string::npos) {
            break;
        }
        start = sep + 1;
    }
    return false;
}

std::string toString(const std::error_code& ec) {
    return ec ? (ec.message() + " (" + ec.category().name() + ")") : std::string("no error");
}

}  // namespace

const char* vfsStatusToString(VfsStatus status) noexcept {
    switch (status) {
        case VfsStatus::Ok: return "ok";
        case VfsStatus::NotFound: return "not_found";
        case VfsStatus::AlreadyExists: return "already_exists";
        case VfsStatus::AccessDenied: return "access_denied";
        case VfsStatus::InvalidPath: return "invalid_path";
        case VfsStatus::IsDirectory: return "is_directory";
        case VfsStatus::NotDirectory: return "not_directory";
        case VfsStatus::TooLarge: return "too_large";
        case VfsStatus::NoMemory: return "no_memory";
        case VfsStatus::TooManyHandles: return "too_many_handles";
        case VfsStatus::InvalidHandle: return "invalid_handle";
        case VfsStatus::NotSupported: return "not_supported";
        case VfsStatus::IoError: return "io_error";
        default: return "unknown";
    }
}

VfsPath normalizeXboxPath(std::string_view rawPath) {
    VfsPath result;
    if (rawPath.empty() || rawPath.size() > kVfsMaxPathLength) {
        return result;
    }
    std::string text(rawPath);
    for (char& c : text) {
        if (c == '\\') {
            c = '/';
        }
    }

    std::size_t pos = 0;
    // NT object-manager prefix: backslash-question-question-backslash (which
    // becomes "//?/" after separator normalization) or its forward-slash form.
    if (text.size() >= 4 && text[0] == '/' && text[3] == '/' &&
        ((text[1] == '/' && text[2] == '?') || (text[1] == '?' && text[2] == '?'))) {
        pos = 4;
    }

    constexpr std::string_view kCdRomDevice = "/device/cdrom0";
    if (equalsIgnoreCaseAt(text, pos, kCdRomDevice)) {
        result.drive = 'D';
        pos += kCdRomDevice.size();
        if (pos < text.size() && text[pos] != '/') {
            return VfsPath{};
        }
    } else if (pos + 1 < text.size() && text[pos + 1] == ':' &&
               (text[pos] == 'D' || text[pos] == 'd' || text[pos] == 'T' || text[pos] == 't' ||
                text[pos] == 'U' || text[pos] == 'u')) {
        result.drive = upperAscii(text[pos]);
        pos += 2;
        if (pos < text.size() && text[pos] != '/') {
            return VfsPath{};  // drive-relative paths ("D:foo") are not supported
        }
    } else {
        return VfsPath{};
    }

    // Split the remainder into segments.
    bool first = true;
    std::size_t cursor = pos;
    while (cursor <= text.size()) {
        std::size_t end = text.find('/', cursor);
        if (end == std::string::npos) {
            end = text.size();
        }
        const std::string_view segment(text.data() + cursor, end - cursor);
        cursor = end + 1;
        if (segment.empty()) {
            if (end == text.size()) {
                break;
            }
            continue;
        }
        if (segment == "." || segment == "..") {
            return VfsPath{};  // reject path escape / ambiguous segments
        }
        if (segment.size() > 255) {
            return VfsPath{};
        }
        for (const char raw : segment) {
            const unsigned char c = static_cast<unsigned char>(raw);
            if (c < 0x20 || c == 0x7F) {
                return VfsPath{};
            }
            switch (c) {
                case '<':
                case '>':
                case '"':
                case '|':
                case '?':
                case '*':
                case ':':
                    return VfsPath{};
                default:
                    break;
            }
        }
        if (!first) {
            result.relative.push_back('/');
            result.display.push_back('\\');
        }
        first = false;
        for (const char c : segment) {
            result.relative.push_back(lowerAscii(c));
        }
        result.display.append(segment.data(), segment.size());
        if (result.relative.size() > kVfsMaxPathLength) {
            return VfsPath{};
        }
        if (end == text.size()) {
            break;
        }
    }
    result.valid = true;
    return result;
}

VirtualFileSystem::VirtualFileSystem() = default;
VirtualFileSystem::~VirtualFileSystem() = default;

VirtualFileSystem::MemoryMap& VirtualFileSystem::memoryFiles(char drive) {
    return drive == 'T' ? tFiles_ : uFiles_;
}

const VirtualFileSystem::MemoryMap& VirtualFileSystem::memoryFiles(char drive) const {
    return drive == 'T' ? tFiles_ : uFiles_;
}

std::set<std::string>& VirtualFileSystem::memoryDirs(char drive) {
    return drive == 'T' ? tDirs_ : uDirs_;
}

const std::set<std::string>& VirtualFileSystem::memoryDirs(char drive) const {
    return drive == 'T' ? tDirs_ : uDirs_;
}

void VirtualFileSystem::notifySaved(char drive, const std::string& canonicalPath, const MemoryFile& file) {
    if (saveHook_ != nullptr) {
        saveHook_->onFileSaved(drive, canonicalPath,
                               std::span<const std::byte>(file.data.data(), file.data.size()));
    }
}

bool VirtualFileSystem::mountDiscImage(const ByteReader& reader, std::string* error) {
    discFiles_.clear();
    discMounted_ = false;
    discError_.clear();
    XisoTree tree;
    std::string treeError;
    if (!parseXisoTree(reader, tree, treeError)) {
        discError_ = treeError.empty() ? std::string("failed to parse the .xiso directory tree") : treeError;
        if (error != nullptr) {
            *error = discError_;
        }
        return false;
    }
    for (const XisoFileEntry& entry : tree.files) {
        VfsPath path = normalizeXboxPath("D:\\" + entry.path);
        if (!path.valid || path.relative.empty()) {
            continue;
        }
        if (discFiles_.find(path.relative) != discFiles_.end()) {
            continue;  // first entry wins on case-insensitive duplicates
        }
        DiscFile file;
        file.displayPath = path.display;
        file.offset = entry.offset;
        file.size = entry.size;
        discFiles_.emplace(path.relative, std::move(file));
    }
    discReader_ = &reader;
    discMounted_ = true;
    return true;
}

void VirtualFileSystem::unmountDiscImage() {
    discFiles_.clear();
    discReader_ = nullptr;
    discMounted_ = false;
    discError_.clear();
}

VfsFileInfo VirtualFileSystem::stat(std::string_view rawPath) const {
    VfsFileInfo info;
    const VfsPath path = normalizeXboxPath(rawPath);
    if (!path.valid) {
        return info;
    }
    info.displayPath = displayDrivePath(path.drive, path.display);
    if (path.relative.empty()) {
        info.exists = true;
        info.isDirectory = true;
        info.readOnly = (path.drive == 'D');
        return info;
    }
    if (path.drive == 'D') {
        if (!discMounted_) {
            return info;
        }
        auto it = discFiles_.find(path.relative);
        if (it != discFiles_.end()) {
            info.exists = true;
            info.readOnly = true;
            info.size = it->second.size;
            return info;
        }
        auto child = discFiles_.lower_bound(path.relative + "/");
        if (child != discFiles_.end() && child->first.compare(0, path.relative.size() + 1, path.relative + "/") == 0) {
            info.exists = true;
            info.isDirectory = true;
            info.readOnly = true;
        }
        return info;
    }

    const MemoryMap& files = memoryFiles(path.drive);
    auto it = files.find(path.relative);
    if (it != files.end()) {
        info.exists = true;
        info.size = it->second.data.size();
        return info;
    }
    const std::set<std::string>& dirs = memoryDirs(path.drive);
    const std::string prefix = path.relative + "/";
    bool isDir = dirs.find(path.relative) != dirs.end();
    if (!isDir) {
        auto child = files.lower_bound(prefix);
        if (child != files.end() && child->first.compare(0, prefix.size(), prefix) == 0) {
            isDir = true;
        }
    }
    if (!isDir) {
        auto dirIt = dirs.lower_bound(prefix);
        if (dirIt != dirs.end() && dirIt->compare(0, prefix.size(), prefix) == 0) {
            isDir = true;
        }
    }
    if (isDir) {
        info.exists = true;
        info.isDirectory = true;
    }
    return info;
}

std::uint32_t VirtualFileSystem::allocateHandle() const {
    std::uint32_t handle = kVfsFirstHandle;
    while (handles_.find(handle) != handles_.end()) {
        ++handle;
    }
    return handle;
}

VfsOpenResult VirtualFileSystem::open(std::string_view rawPath, const VfsOpenOptions& options) {
    VfsOpenResult result;
    const VfsPath path = normalizeXboxPath(rawPath);
    if (!path.valid) {
        result.status = VfsStatus::InvalidPath;
        return result;
    }
    if (path.relative.empty()) {
        result.status = VfsStatus::IsDirectory;
        return result;
    }
    if (handles_.size() >= kVfsMaxOpenHandles) {
        result.status = VfsStatus::TooManyHandles;
        return result;
    }

    if (path.drive == 'D') {
        if (!discMounted_) {
            result.status = VfsStatus::NotFound;
            return result;
        }
        if (options.write || options.create || options.createNew || options.truncate) {
            result.status = VfsStatus::AccessDenied;  // D:\ is a read-only disc image
            return result;
        }
        auto it = discFiles_.find(path.relative);
        if (it == discFiles_.end()) {
            const VfsFileInfo info = stat(rawPath);
            result.status = info.exists ? VfsStatus::IsDirectory : VfsStatus::NotFound;
            return result;
        }
        Handle handle;
        handle.drive = 'D';
        handle.path = path.relative;
        handle.writable = false;
        handle.discOffset = it->second.offset;
        handle.discSize = it->second.size;
        result.handle = allocateHandle();
        handles_.emplace(result.handle, std::move(handle));
        result.status = VfsStatus::Ok;
        return result;
    }

    MemoryMap& files = memoryFiles(path.drive);
    auto it = files.find(path.relative);
    if (it == files.end()) {
        if (!options.create && !options.createNew) {
            const VfsFileInfo info = stat(rawPath);
            result.status = info.exists ? VfsStatus::IsDirectory : VfsStatus::NotFound;
            return result;
        }
        if (!options.write) {
            result.status = VfsStatus::AccessDenied;  // creating a file needs write access
            return result;
        }
        MemoryFile file;
        file.displayPath = path.display;
        it = files.emplace(path.relative, std::move(file)).first;
        result.created = true;
    } else {
        if (options.createNew) {
            result.status = VfsStatus::AlreadyExists;
            return result;
        }
        if (options.truncate) {
            if (!options.write) {
                result.status = VfsStatus::AccessDenied;
                return result;
            }
            it->second.data.clear();
            result.truncated = true;
            notifySaved(path.drive, path.relative, it->second);
        }
    }

    Handle handle;
    handle.drive = path.drive;
    handle.path = path.relative;
    handle.writable = options.write;
    result.handle = allocateHandle();
    handles_.emplace(result.handle, std::move(handle));
    result.status = VfsStatus::Ok;
    return result;
}

VfsStatus VirtualFileSystem::createDirectory(std::string_view rawPath) {
    const VfsPath path = normalizeXboxPath(rawPath);
    if (!path.valid) {
        return VfsStatus::InvalidPath;
    }
    if (path.relative.empty()) {
        return VfsStatus::Ok;  // drive root
    }
    if (path.drive == 'D') {
        return discMounted_ && stat(rawPath).exists ? VfsStatus::AlreadyExists : VfsStatus::AccessDenied;
    }
    MemoryMap& files = memoryFiles(path.drive);
    if (files.find(path.relative) != files.end()) {
        return VfsStatus::AlreadyExists;
    }
    std::set<std::string>& dirs = memoryDirs(path.drive);
    if (dirs.find(path.relative) != dirs.end()) {
        return VfsStatus::AlreadyExists;
    }
    dirs.insert(path.relative);
    // Remember parent directories so an explicitly created empty tree is visible.
    std::string parent = path.relative;
    while (true) {
        const std::size_t slash = parent.find_last_of('/');
        if (slash == std::string::npos) {
            break;
        }
        parent.resize(slash);
        dirs.insert(parent);
    }
    return VfsStatus::Ok;
}

VfsStatus VirtualFileSystem::remove(std::string_view rawPath) {
    const VfsPath path = normalizeXboxPath(rawPath);
    if (!path.valid || path.relative.empty()) {
        return VfsStatus::InvalidPath;
    }
    if (path.drive == 'D') {
        return VfsStatus::AccessDenied;
    }
    MemoryMap& files = memoryFiles(path.drive);
    auto it = files.find(path.relative);
    if (it == files.end()) {
        return VfsStatus::NotFound;
    }
    for (const auto& entry : handles_) {
        if (entry.second.drive == path.drive && entry.second.path == path.relative) {
            return VfsStatus::AccessDenied;  // still open
        }
    }
    files.erase(it);
    if (saveHook_ != nullptr) {
        saveHook_->onFileRemoved(path.drive, path.relative);
    }
    return VfsStatus::Ok;
}

VfsIoResult VirtualFileSystem::read(std::uint32_t handleId,
                                    std::uint64_t offset,
                                    std::span<std::byte> destination) {
    VfsIoResult result;
    auto it = handles_.find(handleId);
    if (it == handles_.end()) {
        result.status = VfsStatus::InvalidHandle;
        return result;
    }
    Handle& handle = it->second;
    if (handle.drive == 'D') {
        if (offset >= handle.discSize) {
            handle.position = offset;
            result.status = VfsStatus::Ok;
            result.bytes = 0;
            return result;
        }
        const std::uint64_t available = handle.discSize - offset;
        const std::size_t wanted = static_cast<std::size_t>(
            std::min<std::uint64_t>(destination.size(), available));
        if (wanted > 0) {
            if (discReader_ == nullptr ||
                !discReader_->readExact(handle.discOffset + offset, destination.subspan(0, wanted))) {
                result.status = VfsStatus::IoError;
                return result;
            }
        }
        handle.position = offset + wanted;
        result.status = VfsStatus::Ok;
        result.bytes = wanted;
        return result;
    }

    MemoryMap& files = memoryFiles(handle.drive);
    auto file = files.find(handle.path);
    if (file == files.end()) {
        result.status = VfsStatus::NotFound;
        return result;
    }
    const std::vector<std::byte>& data = file->second.data;
    if (offset >= data.size()) {
        handle.position = offset;
        result.status = VfsStatus::Ok;
        result.bytes = 0;
        return result;
    }
    const std::size_t available = static_cast<std::size_t>(data.size() - offset);
    const std::size_t wanted = std::min(destination.size(), available);
    if (wanted > 0) {
        std::memcpy(destination.data(), data.data() + static_cast<std::size_t>(offset), wanted);
    }
    handle.position = offset + wanted;
    result.status = VfsStatus::Ok;
    result.bytes = wanted;
    return result;
}

VfsIoResult VirtualFileSystem::write(std::uint32_t handleId,
                                     std::uint64_t offset,
                                     std::span<const std::byte> source) {
    VfsIoResult result;
    auto it = handles_.find(handleId);
    if (it == handles_.end()) {
        result.status = VfsStatus::InvalidHandle;
        return result;
    }
    Handle& handle = it->second;
    if (handle.drive == 'D') {
        result.status = VfsStatus::AccessDenied;
        return result;
    }
    if (!handle.writable) {
        result.status = VfsStatus::AccessDenied;
        return result;
    }
    if (source.empty()) {
        result.status = VfsStatus::Ok;
        return result;
    }
    if (offset > kVfsMaxMemoryFileSize ||
        source.size() > static_cast<std::size_t>(kVfsMaxMemoryFileSize) - offset) {
        result.status = VfsStatus::TooLarge;
        return result;
    }
    MemoryMap& files = memoryFiles(handle.drive);
    auto file = files.find(handle.path);
    if (file == files.end()) {
        result.status = VfsStatus::NotFound;
        return result;
    }
    std::vector<std::byte>& data = file->second.data;
    const std::size_t end = static_cast<std::size_t>(offset) + source.size();
    if (end > data.size()) {
        try {
            data.resize(end, std::byte{0});
        } catch (...) {
            result.status = VfsStatus::NoMemory;
            return result;
        }
    }
    std::memcpy(data.data() + static_cast<std::size_t>(offset), source.data(), source.size());
    handle.position = end;
    notifySaved(handle.drive, handle.path, file->second);
    result.status = VfsStatus::Ok;
    result.bytes = source.size();
    return result;
}

VfsStatus VirtualFileSystem::truncate(std::uint32_t handleId, std::uint64_t size) {
    auto it = handles_.find(handleId);
    if (it == handles_.end()) {
        return VfsStatus::InvalidHandle;
    }
    Handle& handle = it->second;
    if (handle.drive == 'D' || !handle.writable) {
        return VfsStatus::AccessDenied;
    }
    if (size > kVfsMaxMemoryFileSize) {
        return VfsStatus::TooLarge;
    }
    MemoryMap& files = memoryFiles(handle.drive);
    auto file = files.find(handle.path);
    if (file == files.end()) {
        return VfsStatus::NotFound;
    }
    try {
        file->second.data.resize(static_cast<std::size_t>(size), std::byte{0});
    } catch (...) {
        return VfsStatus::NoMemory;
    }
    notifySaved(handle.drive, handle.path, file->second);
    return VfsStatus::Ok;
}

bool VirtualFileSystem::sizeOf(std::uint32_t handleId, std::uint64_t& out) const {
    auto it = handles_.find(handleId);
    if (it == handles_.end()) {
        return false;
    }
    const Handle& handle = it->second;
    if (handle.drive == 'D') {
        out = handle.discSize;
        return true;
    }
    const MemoryMap& files = memoryFiles(handle.drive);
    auto file = files.find(handle.path);
    if (file == files.end()) {
        return false;
    }
    out = file->second.data.size();
    return true;
}

bool VirtualFileSystem::positionOf(std::uint32_t handleId, std::uint64_t& out) const {
    auto it = handles_.find(handleId);
    if (it == handles_.end()) {
        return false;
    }
    out = it->second.position;
    return true;
}

bool VirtualFileSystem::isWritable(std::uint32_t handleId) const {
    auto it = handles_.find(handleId);
    if (it == handles_.end()) {
        return false;
    }
    return it->second.writable;
}

bool VirtualFileSystem::infoOfHandle(std::uint32_t handleId, VfsFileInfo& out) const {
    auto it = handles_.find(handleId);
    if (it == handles_.end()) {
        return false;
    }
    const Handle& handle = it->second;
    out = VfsFileInfo{};
    if (handle.drive == 'D') {
        auto file = discFiles_.find(handle.path);
        if (file == discFiles_.end()) {
            return false;
        }
        out.exists = true;
        out.readOnly = true;
        out.size = file->second.size;
        out.displayPath = displayDrivePath('D', file->second.displayPath);
        return true;
    }
    const MemoryMap& files = memoryFiles(handle.drive);
    auto file = files.find(handle.path);
    if (file == files.end()) {
        return false;
    }
    out.exists = true;
    out.readOnly = !handle.writable;
    out.size = file->second.data.size();
    out.displayPath = displayDrivePath(handle.drive, file->second.displayPath);
    return true;
}

bool VirtualFileSystem::seek(std::uint32_t handleId, std::uint64_t position) {
    auto it = handles_.find(handleId);
    if (it == handles_.end()) {
        return false;
    }
    it->second.position = position;
    return true;
}

VfsStatus VirtualFileSystem::close(std::uint32_t handleId) {
    auto it = handles_.find(handleId);
    if (it == handles_.end()) {
        return VfsStatus::InvalidHandle;
    }
    handles_.erase(it);
    return VfsStatus::Ok;
}

bool VirtualFileSystem::isOpen(std::uint32_t handleId) const {
    return handles_.find(handleId) != handles_.end();
}

bool VirtualFileSystem::readMemoryFile(char drive,
                                       const std::string& canonicalPath,
                                       std::vector<std::byte>& out) const {
    out.clear();
    const char upper = upperAscii(drive);
    if (upper != 'T' && upper != 'U') {
        return false;
    }
    std::string key;
    key.reserve(canonicalPath.size());
    for (const char c : canonicalPath) {
        key.push_back(lowerAscii(c));
    }
    const MemoryMap& files = memoryFiles(upper);
    auto it = files.find(key);
    if (it == files.end()) {
        return false;
    }
    out = it->second.data;
    return true;
}

std::size_t VirtualFileSystem::memoryFileCount(char drive) const noexcept {
    const char upper = upperAscii(drive);
    if (upper == 'T') {
        return tFiles_.size();
    }
    if (upper == 'U') {
        return uFiles_.size();
    }
    return 0;
}

bool VirtualFileSystem::importMemoryFile(char drive,
                                         const std::string& relativePath,
                                         std::span<const std::byte> data,
                                         std::string* error) {
    const char upper = upperAscii(drive);
    if (upper != 'T' && upper != 'U') {
        if (error != nullptr) {
            *error = "import the file into T: or U: only";
        }
        return false;
    }
    if (!isCanonicalVfsRelative(relativePath)) {
        if (error != nullptr) {
            *error = "rejected unsafe save path: " + relativePath;
        }
        return false;
    }
    if (data.size() > kVfsMaxMemoryFileSize) {
        if (error != nullptr) {
            *error = "save file exceeds the 16 MiB VFS file limit";
        }
        return false;
    }
    MemoryFile file;
    for (std::size_t i = 0; i < relativePath.size(); ++i) {
        const char c = relativePath[i];
        file.displayPath.push_back(c == '/' ? '\\' : upperAscii(c));
    }
    file.data.assign(data.begin(), data.end());
    memoryFiles(upper)[relativePath] = std::move(file);
    return true;
}

void VirtualFileSystem::flushSaves() {
    if (saveHook_ != nullptr) {
        saveHook_->onFlush();
    }
}

VirtualFileSystem::Snapshot VirtualFileSystem::saveMemoryState() const {
    Snapshot snapshot;
    auto appendDrive = [&snapshot](char drive, const MemoryMap& files, const std::set<std::string>& dirs) {
        for (const auto& entry : files) {
            SnapshotFile file;
            file.drive = drive;
            file.path = entry.first;
            file.displayPath = entry.second.displayPath;
            file.data = entry.second.data;
            snapshot.files.push_back(std::move(file));
        }
        for (const std::string& dir : dirs) {
            SnapshotDir entry;
            entry.drive = drive;
            entry.path = dir;
            snapshot.dirs.push_back(std::move(entry));
        }
    };
    appendDrive('T', tFiles_, tDirs_);
    appendDrive('U', uFiles_, uDirs_);
    for (const auto& entry : handles_) {
        SnapshotHandle handle;
        handle.handle = entry.first;
        handle.drive = entry.second.drive;
        handle.path = entry.second.path;
        handle.writable = entry.second.writable;
        handle.position = entry.second.position;
        handle.discOffset = entry.second.discOffset;
        handle.discSize = entry.second.discSize;
        snapshot.handles.push_back(std::move(handle));
    }
    return snapshot;
}

bool VirtualFileSystem::isValidMemoryState(const Snapshot& snapshot, std::string* error) const {
    auto fail = [error](const std::string& message) {
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    if (snapshot.files.size() > 65536U || snapshot.dirs.size() > 65536U) {
        return fail("save state VFS table too large");
    }
    if (snapshot.handles.size() > kVfsMaxOpenHandles) {
        return fail("save state has too many open VFS handles");
    }
    for (const SnapshotFile& file : snapshot.files) {
        if (file.drive != 'T' && file.drive != 'U') {
            return fail("save state VFS file has an invalid drive");
        }
        if (!isCanonicalVfsRelative(file.path)) {
            return fail("save state VFS file path is not canonical: " + file.path);
        }
        if (file.data.size() > kVfsMaxMemoryFileSize) {
            return fail("save state VFS file exceeds 16 MiB: " + file.path);
        }
    }
    for (const SnapshotDir& dir : snapshot.dirs) {
        if (dir.drive != 'T' && dir.drive != 'U') {
            return fail("save state VFS directory has an invalid drive");
        }
        if (!isCanonicalVfsRelative(dir.path)) {
            return fail("save state VFS directory path is not canonical: " + dir.path);
        }
    }
    for (const SnapshotHandle& handle : snapshot.handles) {
        if (handle.handle < kVfsFirstHandle) {
            return fail("save state VFS handle is below the first handle");
        }
        if (handle.drive == 'D') {
            if (!discMounted_ || discFiles_.find(handle.path) == discFiles_.end()) {
                return fail("save state D: handle does not exist in the mounted image");
            }
        } else if (handle.drive == 'T' || handle.drive == 'U') {
            if (!isCanonicalVfsRelative(handle.path)) {
                return fail("save state VFS handle path is not canonical");
            }
            bool found = false;
            for (const SnapshotFile& file : snapshot.files) {
                if (file.drive == handle.drive && file.path == handle.path) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                return fail("save state VFS handle has no backing file: " + handle.path);
            }
        } else {
            return fail("save state VFS handle has an invalid drive");
        }
    }
    return true;
}

bool VirtualFileSystem::restoreMemoryState(const Snapshot& snapshot, std::string* error) {
    std::string validationError;
    if (!isValidMemoryState(snapshot, &validationError)) {
        if (error != nullptr) {
            *error = validationError;
        }
        return false;
    }
    tFiles_.clear();
    uFiles_.clear();
    tDirs_.clear();
    uDirs_.clear();
    handles_.clear();
    for (const SnapshotFile& file : snapshot.files) {
        MemoryFile memoryFile;
        memoryFile.displayPath = file.displayPath.empty() ? file.path : file.displayPath;
        memoryFile.data = file.data;
        memoryFiles(file.drive).emplace(file.path, std::move(memoryFile));
    }
    for (const SnapshotDir& dir : snapshot.dirs) {
        memoryDirs(dir.drive).insert(dir.path);
    }
    for (const SnapshotHandle& entry : snapshot.handles) {
        Handle handle;
        handle.drive = entry.drive;
        handle.path = entry.path;
        handle.writable = entry.writable;
        handle.position = entry.position;
        if (entry.drive == 'D') {
            const auto disc = discFiles_.find(entry.path);
            handle.discOffset = disc->second.offset;
            handle.discSize = disc->second.size;
        }
        handles_.emplace(entry.handle, std::move(handle));
    }
    return true;
}

// --- Phase 10: HostSaveStore ---------------------------------------------

bool HostSaveStore::isValidTitleId(const std::string& titleIdHex) noexcept {
    if (titleIdHex.empty() || titleIdHex.size() > kMaxTitleIdLength) {
        return false;
    }
    for (const char raw : titleIdHex) {
        const bool allowed = (raw >= '0' && raw <= '9') || (raw >= 'a' && raw <= 'z') ||
                             (raw >= 'A' && raw <= 'Z') || raw == '_' || raw == '-';
        if (!allowed) {
            return false;
        }
    }
    return true;
}

bool HostSaveStore::isSafeRelativePath(const std::string& relativePath) noexcept {
    return isCanonicalVfsRelative(relativePath);
}

bool HostSaveStore::setSaveRoot(const std::string& rootPath, const std::string& titleIdHex) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto fail = [this](const std::string& message) {
        lastError_ = message;
        return false;
    };
    if (rootPath.empty() || rootPath.size() > 1024U) {
        return fail("save root path is empty or too long");
    }
    if (rootPath.find('\0') != std::string::npos || pathContainsDotDot(rootPath)) {
        return fail("save root path contains an invalid component");
    }
    if (!isValidTitleId(titleIdHex)) {
        return fail("invalid Title ID for the save directory: " + titleIdHex);
    }
    std::string upperTitle;
    upperTitle.reserve(titleIdHex.size());
    for (const char raw : titleIdHex) {
        upperTitle.push_back(upperAscii(raw));
    }
    std::error_code ec;
    const fs::path dir = fs::path(rootPath) / upperTitle;
    fs::create_directories(dir / "T", ec);
    if (ec) {
        return fail("cannot create save directory: " + toString(ec));
    }
    fs::create_directories(dir / "U", ec);
    if (ec) {
        return fail("cannot create save directory: " + toString(ec));
    }
    rootPath_ = rootPath;
    titleId_ = upperTitle;
    saveDir_ = dir.generic_string();
    lastError_.clear();
    return true;
}

void HostSaveStore::reset() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    rootPath_.clear();
    titleId_.clear();
    saveDir_.clear();
}

bool HostSaveStore::configured() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return !saveDir_.empty();
}

std::string HostSaveStore::driveDirectory(char drive) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (saveDir_.empty()) {
        return {};
    }
    const char upper = upperAscii(drive);
    if (upper != 'T' && upper != 'U') {
        return {};
    }
    return saveDir_ + "/" + std::string(1, upper);
}

bool HostSaveStore::writeHostFileLocked(char drive,
                                        const std::string& relativePath,
                                        std::span<const std::byte> data,
                                        std::string* error) {
    auto fail = [this, error](const std::string& message, bool rejected) {
        lastError_ = message;
        if (rejected) {
            ++rejectedWrites_;
        }
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    const char upper = upperAscii(drive);
    if (upper != 'T' && upper != 'U') {
        return fail("save drive must be T: or U:", true);
    }
    if (saveDir_.empty()) {
        return fail("save root is not configured", true);
    }
    if (!isSafeRelativePath(relativePath)) {
        return fail("rejected unsafe save path: " + relativePath, true);
    }
    if (data.size() > kMaxFileBytes) {
        return fail("save file exceeds the 16 MiB limit", true);
    }
    fs::path target = fs::path(saveDir_) / std::string(1, upper);
    std::size_t start = 0;
    while (start <= relativePath.size()) {
        const std::size_t slash = relativePath.find('/', start);
        const std::size_t end = slash == std::string::npos ? relativePath.size() : slash;
        target /= relativePath.substr(start, end - start);
        if (slash == std::string::npos) {
            break;
        }
        start = slash + 1;
    }
    std::error_code ec;
    fs::create_directories(target.parent_path(), ec);
    if (ec) {
        return fail("cannot create save directory: " + toString(ec), false);
    }
    fs::path temp = target;
    temp += ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) {
            return fail("cannot open temporary save file for writing", false);
        }
        if (!data.empty()) {
            out.write(reinterpret_cast<const char*>(data.data()),
                      static_cast<std::streamsize>(data.size()));
        }
        out.flush();
        if (!out.good()) {
            out.close();
            fs::remove(temp, ec);
            return fail("failed while writing the temporary save file", false);
        }
    }
    fs::rename(temp, target, ec);
    if (ec) {
        std::error_code removeError;
        fs::remove(temp, removeError);
        return fail("atomic rename failed: " + toString(ec), false);
    }
    ++filesWritten_;
    bytesWritten_ += data.size();
    lastError_.clear();
    return true;
}

bool HostSaveStore::readHostFileLocked(char drive,
                                       const std::string& relativePath,
                                       std::vector<std::byte>& out,
                                       std::string* error) const {
    out.clear();
    auto fail = [error](const std::string& message) {
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    const char upper = upperAscii(drive);
    if (upper != 'T' && upper != 'U') {
        return fail("save drive must be T: or U:");
    }
    if (saveDir_.empty()) {
        return fail("save root is not configured");
    }
    if (!isSafeRelativePath(relativePath)) {
        return fail("rejected unsafe save path: " + relativePath);
    }
    fs::path target = fs::path(saveDir_) / std::string(1, upper);
    std::size_t start = 0;
    while (start <= relativePath.size()) {
        const std::size_t slash = relativePath.find('/', start);
        const std::size_t end = slash == std::string::npos ? relativePath.size() : slash;
        target /= relativePath.substr(start, end - start);
        if (slash == std::string::npos) {
            break;
        }
        start = slash + 1;
    }
    std::error_code ec;
    if (!fs::exists(target, ec) || ec) {
        return fail("save file not found: " + relativePath);
    }
    const std::uintmax_t size = fs::file_size(target, ec);
    if (ec) {
        return fail("cannot stat save file: " + toString(ec));
    }
    if (size > kMaxFileBytes) {
        return fail("save file exceeds the 16 MiB limit");
    }
    std::ifstream in(target, std::ios::binary);
    if (!in) {
        return fail("cannot open save file for reading");
    }
    try {
        out.resize(static_cast<std::size_t>(size));
    } catch (...) {
        return fail("out of memory while reading the save file");
    }
    if (size > 0) {
        in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size));
        if (!in || in.gcount() != static_cast<std::streamsize>(size)) {
            out.clear();
            return fail("failed while reading the save file");
        }
    }
    return true;
}

bool HostSaveStore::removeHostFileLocked(char drive,
                                         const std::string& relativePath,
                                         std::string* error) {
    auto fail = [this, error](const std::string& message) {
        lastError_ = message;
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    const char upper = upperAscii(drive);
    if (upper != 'T' && upper != 'U') {
        return fail("save drive must be T: or U:");
    }
    if (saveDir_.empty()) {
        return fail("save root is not configured");
    }
    if (!isSafeRelativePath(relativePath)) {
        return fail("rejected unsafe save path: " + relativePath);
    }
    fs::path target = fs::path(saveDir_) / std::string(1, upper);
    std::size_t start = 0;
    while (start <= relativePath.size()) {
        const std::size_t slash = relativePath.find('/', start);
        const std::size_t end = slash == std::string::npos ? relativePath.size() : slash;
        target /= relativePath.substr(start, end - start);
        if (slash == std::string::npos) {
            break;
        }
        start = slash + 1;
    }
    std::error_code ec;
    const bool removed = fs::remove(target, ec);
    if (ec) {
        return fail("cannot remove save file: " + toString(ec));
    }
    if (!removed) {
        return fail("save file not found: " + relativePath);
    }
    ++filesRemoved_;
    lastError_.clear();
    return true;
}

bool HostSaveStore::writeHostFile(char drive,
                                  const std::string& relativePath,
                                  std::span<const std::byte> data,
                                  std::string* error) {
    std::lock_guard<std::mutex> lock(mutex_);
    return writeHostFileLocked(drive, relativePath, data, error);
}

bool HostSaveStore::readHostFile(char drive,
                                 const std::string& relativePath,
                                 std::vector<std::byte>& out,
                                 std::string* error) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return readHostFileLocked(drive, relativePath, out, error);
}

bool HostSaveStore::removeHostFile(char drive,
                                   const std::string& relativePath,
                                   std::string* error) {
    std::lock_guard<std::mutex> lock(mutex_);
    return removeHostFileLocked(drive, relativePath, error);
}

std::vector<std::string> HostSaveStore::listHostFiles(char drive) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> files;
    const char upper = upperAscii(drive);
    if (upper != 'T' && upper != 'U') {
        return files;
    }
    if (saveDir_.empty()) {
        return files;
    }
    const fs::path dir = fs::path(saveDir_) / std::string(1, upper);
    std::error_code ec;
    if (!fs::exists(dir, ec) || ec) {
        return files;
    }
    for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
         it != end && !ec; it.increment(ec)) {
        if (!it->is_regular_file(ec) || ec) {
            continue;
        }
        files.push_back(fs::relative(it->path(), dir, ec).generic_string());
        if (ec) {
            ec.clear();
            continue;
        }
    }
    std::sort(files.begin(), files.end());
    return files;
}

std::size_t HostSaveStore::loadInto(VirtualFileSystem& vfs, std::string* error) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (saveDir_.empty()) {
        if (error != nullptr) {
            *error = "save root is not configured";
        }
        return 0;
    }
    std::size_t imported = 0;
    std::string firstError;
    for (const char drive : {'T', 'U'}) {
        const fs::path dir = fs::path(saveDir_) / std::string(1, drive);
        std::error_code ec;
        if (!fs::exists(dir, ec) || ec) {
            continue;
        }
        for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
             it != end && !ec; it.increment(ec)) {
            if (!it->is_regular_file(ec) || ec) {
                continue;
            }
            const std::string relative = fs::relative(it->path(), dir, ec).generic_string();
            if (ec) {
                ec.clear();
                continue;
            }
            if (!isSafeRelativePath(relative)) {
                ++rejectedWrites_;
                lastError_ = "rejected unsafe persisted save name: " + relative;
                if (firstError.empty()) {
                    firstError = lastError_;
                }
                continue;
            }
            std::vector<std::byte> data;
            std::string readError;
            if (!readHostFileLocked(drive, relative, data, &readError)) {
                ++rejectedWrites_;
                lastError_ = readError;
                if (firstError.empty()) {
                    firstError = readError;
                }
                continue;
            }
            std::string importError;
            if (!vfs.importMemoryFile(drive, relative, std::span<const std::byte>(data.data(), data.size()),
                                      &importError)) {
                ++rejectedWrites_;
                lastError_ = importError;
                if (firstError.empty()) {
                    firstError = importError;
                }
                continue;
            }
            ++imported;
            ++filesLoaded_;
        }
    }
    if (!firstError.empty() && error != nullptr) {
        *error = firstError;
    }
    return imported;
}

void HostSaveStore::onFileSaved(char drive,
                                const std::string& relativePath,
                                std::span<const std::byte> data) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (saveDir_.empty()) {
        return;
    }
    (void)writeHostFileLocked(drive, relativePath, data, nullptr);
}

void HostSaveStore::onFileRemoved(char drive, const std::string& relativePath) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (saveDir_.empty()) {
        return;
    }
    // A missing host copy is fine: the file may have existed only in memory
    // (for example before the hook was attached).
    std::string ignored;
    if (!removeHostFileLocked(drive, relativePath, &ignored)) {
        lastError_.clear();
    }
}

void HostSaveStore::onFlush() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++flushes_;  // every change is already written atomically (temp + rename)
}

}  // namespace cairn
