#pragma once

#include "core/dvda_types.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace dvda {

inline constexpr size_t kLpcmExtraHeaderSize = 9;
inline constexpr uint8_t kPesPrivateStream1  = 0xBD;

struct LpcmHeaderInfo
{
    uint16_t firstAudioFrame{0};
    uint8_t group1BitsCode{0};
    uint8_t group2BitsCode{0};
    uint8_t group1SampleRateCode{0};
    uint8_t group2SampleRateCode{0};
    uint8_t channelAssignment{0};
    uint8_t cci{0};

    [[nodiscard]] bool sameFormat(const LpcmHeaderInfo& other) const noexcept
    {
        return channelAssignment == other.channelAssignment && group1BitsCode == other.group1BitsCode
            && group2BitsCode == other.group2BitsCode && group1SampleRateCode == other.group1SampleRateCode
            && group2SampleRateCode == other.group2SampleRateCode;
    }

    bool operator==(const LpcmHeaderInfo&) const noexcept = default;
};

struct Ps1HeaderInfo
{
    StreamId streamId{StreamId::Unknown};
    uint8_t extraHeaderLength{0};
    std::array<uint8_t, 16> extraHeader{};
    std::optional<LpcmHeaderInfo> lpcmHeader;

    [[nodiscard]] bool valid() const noexcept
    {
        return streamId != StreamId::Unknown;
    }

    [[nodiscard]] std::span<const uint8_t> extraHeaderSpan() const noexcept
    {
        const size_t len = (extraHeaderLength < extraHeader.size()) ? extraHeaderLength : extraHeader.size();
        return {extraHeader.data(), len};
    }
};

[[nodiscard]] std::optional<LpcmHeaderInfo> parseLpcmExtraHeader(std::span<const uint8_t> extra) noexcept;

size_t extractPs1FromSector(std::span<const uint8_t> sector, std::vector<uint8_t>& payloadOut,
                            Ps1HeaderInfo* firstHeaderOut = nullptr);

size_t extractPs1FromBlocks(std::span<const uint8_t> blocks, std::vector<uint8_t>& payloadOut,
                            Ps1HeaderInfo* firstHeaderOut = nullptr);

} // namespace dvda
