#pragma once

#include "core/dvda_types.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace dvda {

struct MlpMajorSyncHeader
{
    MlpStreamType streamType{MlpStreamType::Unknown};
    uint16_t headerSize{0};
    uint8_t group1Bits{0};
    uint8_t group2Bits{0};
    uint32_t group1SampleRate{0};
    uint32_t group2SampleRate{0};
    uint16_t channelArrangement{0};
    uint16_t trueHdStream1ChanMap{0};
    uint16_t trueHdStream2ChanMap{0};
    uint8_t group1Channels{0};
    uint8_t group2Channels{0};
    uint32_t accessUnitSize{0};
    uint32_t accessUnitSizePow2{0};
    bool isVbr{false};
    uint64_t peakBitrate{0};
    uint8_t numSubstreams{0};
    uint8_t extendedSubstreamInfo{0};
    uint8_t substreamInfo{0};
    bool isAtmos{false};
    bool canDownmix{false};
};

enum class MlpDecodeStatus : uint8_t
{
    Ok = 0,
    NeedsMoreData,
    NeedsReinit,
    Error,
};

struct MlpDecodeResult
{
    MlpDecodeStatus status{MlpDecodeStatus::Ok};
    size_t bytesConsumed{0};
};

[[nodiscard]] std::optional<size_t> findMajorSyncOffset(std::span<const uint8_t> data, size_t startOffset = 0) noexcept;

// Finds the next access-unit offset whose major sync header passes full CRC-16 and field validation.
[[nodiscard]] std::optional<size_t> findValidatedMajorSyncOffset(std::span<const uint8_t> data,
                                                                 size_t startOffset = 0) noexcept;

// Computes the 16-bit MLP/TrueHD major-sync checksum (CRC-16 poly 0x002D over
// bytes [0, len-2) XOR'd with the big-endian uint16 at [len-2, len)).
[[nodiscard]] uint16_t computeMlpChecksum16(std::span<const uint8_t> data) noexcept;

// Parses a major sync header starting at the 4-byte sync word (0xf8726f{ba,bb}),
// i.e., 4 bytes after the access unit start.
[[nodiscard]] std::optional<MlpMajorSyncHeader> parseMajorSyncHeader(std::span<const uint8_t> syncBytes) noexcept;

class MlpDecoder
{
public:
    MlpDecoder();
    ~MlpDecoder();

    MlpDecoder(const MlpDecoder&)            = delete;
    MlpDecoder& operator=(const MlpDecoder&) = delete;
    MlpDecoder(MlpDecoder&&) noexcept;
    MlpDecoder& operator=(MlpDecoder&&) noexcept;

    [[nodiscard]] static std::optional<StreamInfo> probe(std::span<const uint8_t> data) noexcept;

    bool init(const StreamInfo& info, bool downmix);
    void reset();
    bool flush();

    void setCheckFormatChange(bool enabled) noexcept;

    MlpDecodeResult decode(std::span<const uint8_t> input, std::vector<uint8_t>& pcmOut, PcmFormat& formatOut);
    bool drain(std::vector<uint8_t>& pcmOut, PcmFormat& formatOut);

    [[nodiscard]] bool isInitialized() const noexcept;
    [[nodiscard]] const StreamInfo& streamInfo() const noexcept;
    [[nodiscard]] const PcmFormat& outputFormat() const noexcept;
    [[nodiscard]] bool isDownmixing() const noexcept;
    [[nodiscard]] bool hasBitrateStats() const noexcept;
    [[nodiscard]] double instantBitrateBps() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace dvda
