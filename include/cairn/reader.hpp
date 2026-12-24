#pragma once

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <span>
#include <string>

namespace cairn {

// Random-access byte reader with 64-bit offsets. Implementations are immutable
// views over a file or buffer and never throw from readAt().
class ByteReader {
public:
    virtual ~ByteReader() = default;

    [[nodiscard]] virtual std::uint64_t size() const noexcept = 0;

    // Reads up to destination.size() bytes starting at offset. Returns the
    // number of bytes actually read. Short reads and out-of-range offsets are
    // reported by a smaller count (0 on failure) instead of throwing.
    [[nodiscard]] virtual std::size_t readAt(std::uint64_t offset,
                                             std::span<std::byte> destination) const noexcept = 0;

    [[nodiscard]] bool readExact(std::uint64_t offset,
                                 std::span<std::byte> destination) const noexcept {
        return destination.empty() || readAt(offset, destination) == destination.size();
    }

    [[nodiscard]] bool readU8(std::uint64_t offset, std::uint8_t& out) const noexcept;
    [[nodiscard]] bool readU16LE(std::uint64_t offset, std::uint16_t& out) const noexcept;
    [[nodiscard]] bool readU32LE(std::uint64_t offset, std::uint32_t& out) const noexcept;
};

// Reader over an existing in-memory byte buffer.
class MemoryReader final : public ByteReader {
public:
    explicit MemoryReader(std::span<const std::byte> data) noexcept : data_(data) {}

    [[nodiscard]] std::uint64_t size() const noexcept override {
        return static_cast<std::uint64_t>(data_.size());
    }
    [[nodiscard]] std::size_t readAt(std::uint64_t offset,
                                     std::span<std::byte> destination) const noexcept override;

private:
    std::span<const std::byte> data_;
};

// Portable file reader backed by std::ifstream. Desktop use.
class FileReader final : public ByteReader {
public:
    explicit FileReader(const std::string& path);

    [[nodiscard]] bool isOpen() const noexcept { return open_; }
    [[nodiscard]] std::uint64_t size() const noexcept override { return size_; }
    [[nodiscard]] std::size_t readAt(std::uint64_t offset,
                                     std::span<std::byte> destination) const noexcept override;

private:
    mutable std::ifstream stream_;
    std::uint64_t size_ = 0;
    bool open_ = false;
};

// POSIX file-descriptor reader. The constructor duplicates the given descriptor
// and owns the duplicate, so the caller keeps ownership of its fd and the
// reader closes exactly once. Reads use pread() so the file offset is never
// touched and concurrent readers do not race; multi-gigabyte files are handled
// with 64-bit offsets and bounded reads.
class FdReader final : public ByteReader {
public:
    explicit FdReader(int fd, std::uint64_t fallbackSize = 0);
    ~FdReader() override;

    FdReader(const FdReader&) = delete;
    FdReader& operator=(const FdReader&) = delete;

    [[nodiscard]] bool isOpen() const noexcept { return valid_; }
    [[nodiscard]] std::uint64_t size() const noexcept override { return size_; }
    [[nodiscard]] std::size_t readAt(std::uint64_t offset,
                                     std::span<std::byte> destination) const noexcept override;

private:
    int fd_ = -1;
    std::uint64_t size_ = 0;
    bool valid_ = false;
};

// Bounded window into another reader. Offsets are relative to the slice start
// and reads cannot escape the window.
class SliceReader final : public ByteReader {
public:
    SliceReader(const ByteReader& parent, std::uint64_t offset, std::uint64_t length) noexcept;

    [[nodiscard]] std::uint64_t size() const noexcept override { return length_; }
    [[nodiscard]] std::size_t readAt(std::uint64_t offset,
                                     std::span<std::byte> destination) const noexcept override;

private:
    const ByteReader& parent_;
    std::uint64_t base_ = 0;
    std::uint64_t length_ = 0;
};

}  // namespace cairn
