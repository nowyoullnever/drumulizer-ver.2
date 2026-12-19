#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace d2::core {

class Sha256 {
public:
    Sha256() noexcept;
    void update(const std::uint8_t* data, std::size_t size) noexcept;
    void update(std::string_view text) noexcept;
    std::array<std::uint8_t, 32> finalize() noexcept;
    static std::string toHex(const std::array<std::uint8_t, 32>& digest);
    static std::string hashBytes(const std::uint8_t* data, std::size_t size);
    static std::string hashString(std::string_view text);

private:
    void compress(const std::uint8_t block[64]) noexcept;

    std::uint32_t state_[8];
    std::uint64_t bitCount_ = 0;
    std::uint8_t buffer_[64]{};
    std::size_t bufferUsed_ = 0;
};

} // namespace d2::core
