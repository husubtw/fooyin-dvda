#pragma once

#include "core/dvda_ps1.h"
#include "core/dvda_types.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace dvda {

class LpcmDecoder
{
public:
    LpcmDecoder() = default;

    [[nodiscard]] static std::optional<StreamInfo> probe(std::span<const uint8_t> extraHeader) noexcept;
    [[nodiscard]] static std::optional<StreamInfo> probe(const LpcmHeaderInfo& header) noexcept;

    bool init(const StreamInfo& info, bool downmix, const std::optional<DownmixMatrix>& matrix = std::nullopt);
    void reset() noexcept;

    size_t decode(std::span<const uint8_t> input, std::vector<uint8_t>& pcmOut);

    [[nodiscard]] bool isInitialized() const noexcept
    {
        return m_initialized;
    }

    [[nodiscard]] const StreamInfo& streamInfo() const noexcept
    {
        return m_info;
    }

    [[nodiscard]] const PcmFormat& outputFormat() const noexcept
    {
        return m_outputFormat;
    }

    [[nodiscard]] bool isDownmixing() const noexcept
    {
        return m_doDownmix;
    }

private:
    bool m_initialized{false};
    bool m_doDownmix{false};
    StreamInfo m_info;
    PcmFormat m_outputFormat;
    DownmixMatrix m_matrix{};

    size_t m_rawGroup1Size{0};
    size_t m_rawGroup2Size{0};
    uint32_t m_g2Factor{1};
    uint32_t m_g2Index{0};
    std::array<int32_t, 8> m_g2Pack{};
};

} // namespace dvda
