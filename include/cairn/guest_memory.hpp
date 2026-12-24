#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace cairn {

class GuestMemory final {
public:
    static constexpr std::size_t kDefaultRamSize = 64U * 1024U * 1024U;

    explicit GuestMemory(std::size_t size = kDefaultRamSize);

    [[nodiscard]] std::size_t size() const noexcept;
    [[nodiscard]] bool read(std::uint32_t address, std::span<std::byte> destination) const noexcept;
    [[nodiscard]] bool write(std::uint32_t address, std::span<const std::byte> source) noexcept;

private:
    [[nodiscard]] bool contains(std::uint32_t address, std::size_t length) const noexcept;

    std::vector<std::byte> ram_;
};

}  // namespace cairn
