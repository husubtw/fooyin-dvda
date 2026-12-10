#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace dvda {

[[nodiscard]] constexpr bool hasBytes(std::span<const uint8_t> buf, size_t offset, size_t count) noexcept
{
    return offset <= buf.size() && (buf.size() - offset) >= count;
}

[[nodiscard]] constexpr std::optional<uint8_t> readU8(std::span<const uint8_t> buf, size_t offset) noexcept
{
    if(!hasBytes(buf, offset, 1)) {
        return std::nullopt;
    }
    return buf[offset];
}

[[nodiscard]] constexpr std::optional<uint16_t> readLe16(std::span<const uint8_t> buf, size_t offset) noexcept
{
    if(!hasBytes(buf, offset, 2)) {
        return std::nullopt;
    }
    const auto lo     = static_cast<uint32_t>(buf[offset]);
    const uint32_t hi = static_cast<uint32_t>(buf[offset + 1]) << 8U;
    return static_cast<uint16_t>(lo | hi);
}

[[nodiscard]] constexpr std::optional<uint32_t> readLe32(std::span<const uint8_t> buf, size_t offset) noexcept
{
    if(!hasBytes(buf, offset, 4)) {
        return std::nullopt;
    }
    return static_cast<uint32_t>(buf[offset]) | (static_cast<uint32_t>(buf[offset + 1]) << 8U)
         | (static_cast<uint32_t>(buf[offset + 2]) << 16U) | (static_cast<uint32_t>(buf[offset + 3]) << 24U);
}

[[nodiscard]] constexpr std::optional<uint16_t> readBe16(std::span<const uint8_t> buf, size_t offset) noexcept
{
    if(!hasBytes(buf, offset, 2)) {
        return std::nullopt;
    }
    const uint32_t hi = static_cast<uint32_t>(buf[offset]) << 8U;
    const auto lo     = static_cast<uint32_t>(buf[offset + 1]);
    return static_cast<uint16_t>(hi | lo);
}

[[nodiscard]] constexpr std::optional<uint32_t> readBe24(std::span<const uint8_t> buf, size_t offset) noexcept
{
    if(!hasBytes(buf, offset, 3)) {
        return std::nullopt;
    }
    return (static_cast<uint32_t>(buf[offset]) << 16U) | (static_cast<uint32_t>(buf[offset + 1]) << 8U)
         | static_cast<uint32_t>(buf[offset + 2]);
}

[[nodiscard]] constexpr std::optional<uint32_t> readBe32(std::span<const uint8_t> buf, size_t offset) noexcept
{
    if(!hasBytes(buf, offset, 4)) {
        return std::nullopt;
    }
    return (static_cast<uint32_t>(buf[offset]) << 24U) | (static_cast<uint32_t>(buf[offset + 1]) << 16U)
         | (static_cast<uint32_t>(buf[offset + 2]) << 8U) | static_cast<uint32_t>(buf[offset + 3]);
}

[[nodiscard]] constexpr std::optional<uint64_t> readBe64(std::span<const uint8_t> buf, size_t offset) noexcept
{
    if(!hasBytes(buf, offset, 8)) {
        return std::nullopt;
    }
    return (static_cast<uint64_t>(buf[offset]) << 56U) | (static_cast<uint64_t>(buf[offset + 1]) << 48U)
         | (static_cast<uint64_t>(buf[offset + 2]) << 40U) | (static_cast<uint64_t>(buf[offset + 3]) << 32U)
         | (static_cast<uint64_t>(buf[offset + 4]) << 24U) | (static_cast<uint64_t>(buf[offset + 5]) << 16U)
         | (static_cast<uint64_t>(buf[offset + 6]) << 8U) | static_cast<uint64_t>(buf[offset + 7]);
}

[[nodiscard]] constexpr bool matchesAscii(std::span<const uint8_t> buf, size_t offset,
                                          std::string_view expected) noexcept
{
    if(!hasBytes(buf, offset, expected.size())) {
        return false;
    }
    for(size_t i = 0; i < expected.size(); ++i) {
        if(buf[offset + i] != static_cast<uint8_t>(expected[i])) {
            return false;
        }
    }
    return true;
}

} // namespace dvda
