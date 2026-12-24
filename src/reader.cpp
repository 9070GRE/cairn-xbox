#include "cairn/reader.hpp"

#include <algorithm>
#include <cerrno>
#include <limits>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace cairn {

bool ByteReader::readU8(std::uint64_t offset, std::uint8_t& out) const noexcept {
    std::byte bytes[1]{};
    if (!readExact(offset, std::span<std::byte>(bytes))) {
        return false;
    }
    out = std::to_integer<std::uint8_t>(bytes[0]);
    return true;
}

bool ByteReader::readU16LE(std::uint64_t offset, std::uint16_t& out) const noexcept {
    std::byte bytes[2]{};
    if (!readExact(offset, std::span<std::byte>(bytes))) {
        return false;
    }
    out = static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(std::to_integer<std::uint8_t>(bytes[0])) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(std::to_integer<std::uint8_t>(bytes[1])) << 8));
    return true;
}

bool ByteReader::readU32LE(std::uint64_t offset, std::uint32_t& out) const noexcept {
    std::byte bytes[4]{};
    if (!readExact(offset, std::span<std::byte>(bytes))) {
        return false;
    }
    out = static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[0])) |
          (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[1])) << 8) |
          (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[2])) << 16) |
          (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[3])) << 24);
    return true;
}

std::size_t MemoryReader::readAt(std::uint64_t offset,
                                 std::span<std::byte> destination) const noexcept {
    if (destination.empty() || offset >= data_.size()) {
        return 0;
    }
    const auto start = static_cast<std::size_t>(offset);
    const std::size_t available = data_.size() - start;
    const std::size_t count = std::min(destination.size(), available);
    if (count == 0) {
        return 0;
    }
    std::copy_n(data_.data() + start, count, destination.data());
    return count;
}

FileReader::FileReader(const std::string& path) {
    stream_.open(path, std::ios::binary);
    if (!stream_.is_open()) {
        return;
    }
    stream_.seekg(0, std::ios::end);
    const std::streamoff end = stream_.tellg();
    if (end < 0) {
        stream_.close();
        return;
    }
    size_ = static_cast<std::uint64_t>(end);
    open_ = true;
}

std::size_t FileReader::readAt(std::uint64_t offset,
                               std::span<std::byte> destination) const noexcept {
    if (!open_ || destination.empty() || offset >= size_) {
        return 0;
    }
    const std::uint64_t available = size_ - offset;
    const std::size_t count = destination.size() < available
                                  ? destination.size()
                                  : static_cast<std::size_t>(available);
    if (count == 0) {
        return 0;
    }
    if (offset > static_cast<std::uint64_t>(std::numeric_limits<std::streamoff>::max()) ||
        count > static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max())) {
        return 0;
    }
    stream_.clear();
    stream_.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    if (!stream_) {
        return 0;
    }
    stream_.read(reinterpret_cast<char*>(destination.data()),
                 static_cast<std::streamsize>(count));
    const std::streamsize got = stream_.gcount();
    if (got <= 0) {
        return 0;
    }
    return static_cast<std::size_t>(got);
}

FdReader::FdReader(int fd, std::uint64_t fallbackSize) {
#if !defined(_WIN32)
    if (fd < 0) {
        size_ = fallbackSize;
        return;
    }
    fd_ = ::dup(fd);
    if (fd_ < 0) {
        size_ = fallbackSize;
        return;
    }
    struct stat info {};
    if (::fstat(fd_, &info) == 0 && info.st_size > 0) {
        size_ = static_cast<std::uint64_t>(info.st_size);
    } else {
        size_ = fallbackSize;
    }
    valid_ = true;
#else
    (void)fd;
    size_ = fallbackSize;
    valid_ = false;
#endif
}

FdReader::~FdReader() {
#if !defined(_WIN32)
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
#endif
}

std::size_t FdReader::readAt(std::uint64_t offset,
                             std::span<std::byte> destination) const noexcept {
#if defined(_WIN32)
    (void)offset;
    (void)destination;
    return 0;
#else
    if (!valid_ || fd_ < 0 || destination.empty() || offset >= size_) {
        return 0;
    }
    const std::uint64_t available = size_ - offset;
    const std::size_t want = destination.size() < available
                                 ? destination.size()
                                 : static_cast<std::size_t>(available);
    std::size_t total = 0;
    while (total < want) {
        const std::uint64_t position = offset + total;
        if (position > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max())) {
            break;
        }
        const ssize_t got = ::pread(fd_,
                                    reinterpret_cast<char*>(destination.data()) + total,
                                    want - total,
                                    static_cast<off_t>(position));
        if (got < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (got == 0) {
            break;
        }
        total += static_cast<std::size_t>(got);
    }
    return total;
#endif
}

SliceReader::SliceReader(const ByteReader& parent,
                         std::uint64_t offset,
                         std::uint64_t length) noexcept
    : parent_(parent), base_(offset), length_(length) {
    const std::uint64_t parentSize = parent_.size();
    if (base_ >= parentSize) {
        base_ = parentSize;
        length_ = 0;
        return;
    }
    const std::uint64_t remaining = parentSize - base_;
    if (length_ > remaining) {
        length_ = remaining;
    }
}

std::size_t SliceReader::readAt(std::uint64_t offset,
                                std::span<std::byte> destination) const noexcept {
    if (destination.empty() || offset >= length_) {
        return 0;
    }
    const std::uint64_t available = length_ - offset;
    const std::size_t want = destination.size() < available
                                 ? destination.size()
                                 : static_cast<std::size_t>(available);
    if (want == 0) {
        return 0;
    }
    if (base_ > std::numeric_limits<std::uint64_t>::max() - offset) {
        return 0;
    }
    return parent_.readAt(base_ + offset, destination.first(want));
}

}  // namespace cairn
