#include "cairn/vfs.hpp"

#include <algorithm>
#include <cstring>

#include "cairn/xiso.hpp"

namespace cairn {

namespace {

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

}  // namespace cairn
