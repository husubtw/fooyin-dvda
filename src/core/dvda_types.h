// SPDX-License-Identifier: GPL-3.0-or-later
//
// Copyright (C) 2026 husubtw
//
// MLP/LPCM and TrueHD channel assignment tables, downmix gain conversion, and
// bitrate compression heuristics adapted from foo_input_dvda (LGPL-2.1-or-later):
//   Copyright (C) 2009-2025 Maxim V. Anisiutkin <maxim.anisiutkin@gmail.com>

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dvda {

inline constexpr uint32_t kDvdBlockSize            = 2048;
inline constexpr uint32_t kMissingAobVirtualBlocks = 524272; // (1024*1024 - 32) * 1024 / 2048
inline constexpr uint32_t kSegmentHeaderBlocks     = 16;
inline constexpr uint32_t kDownmixMatrices         = 14;
inline constexpr uint32_t kDownmixChannels         = 8;
inline constexpr uint32_t kMaxAobsPerTitleset      = 9;
inline constexpr uint32_t kMaxAudioTitlesets       = 99;
inline constexpr double kShortTrackSec             = 3.0;
inline constexpr uint32_t kDownmixFlag             = 0x01000000U;

enum class MediaType : uint8_t
{
    Unknown = 0,
    Iso,
    Ifo,
    Aob,
    Mlp,
    Thd,
};

enum class StreamId : uint8_t
{
    Unknown = 0x00,
    Pcm     = 0xA0,
    Mlp     = 0xA1,
};

enum class MlpStreamType : uint8_t
{
    Unknown = 0x00,
    TrueHd  = 0xBA,
    Mlp     = 0xBB,
};

enum class SampleFormat : uint8_t
{
    Unknown = 0,
    S16,
    S24In32,
    S32,
};

enum class PreferableMode : uint8_t
{
    None         = 0,
    Stereo       = 1,
    Multichannel = 2,
};

enum class ChannelPosition : uint8_t
{
    UnknownPosition = 0,
    FrontLeft,
    FrontRight,
    FrontCenter,
    LFE,
    BackLeft,
    BackRight,
    FrontLeftOfCenter,
    FrontRightOfCenter,
    BackCenter,
    SideLeft,
    SideRight,
    TopCenter,
    TopFrontLeft,
    TopFrontCenter,
    TopFrontRight,
    TopBackLeft,
    TopBackCenter,
    TopBackRight,
    LFE2,
    TopSideLeft,
    TopSideRight,
    BottomFrontCenter,
    BottomFrontLeft,
    BottomFrontRight,
};

using ChannelLayout = std::vector<ChannelPosition>;

struct SubsongId
{
    uint32_t raw{0};

    [[nodiscard]] static constexpr SubsongId encode(uint8_t titleset1Based, uint8_t title1Based, uint8_t track1Based,
                                                    bool downmix) noexcept
    {
        return SubsongId{
            .raw = (static_cast<uint32_t>(titleset1Based) << 16U) | (static_cast<uint32_t>(title1Based) << 8U)
                 | static_cast<uint32_t>(track1Based) | (downmix ? kDownmixFlag : 0U),
        };
    }

    [[nodiscard]] constexpr uint8_t titleset() const noexcept
    {
        return static_cast<uint8_t>((raw >> 16U) & 0xFFU);
    }

    [[nodiscard]] constexpr uint8_t title() const noexcept
    {
        return static_cast<uint8_t>((raw >> 8U) & 0xFFU);
    }

    [[nodiscard]] constexpr uint8_t track() const noexcept
    {
        return static_cast<uint8_t>(raw & 0xFFU);
    }

    [[nodiscard]] constexpr bool isDownmix() const noexcept
    {
        return (raw & kDownmixFlag) != 0U;
    }

    [[nodiscard]] constexpr uint32_t nativeRaw() const noexcept
    {
        return raw & ~kDownmixFlag;
    }

    [[nodiscard]] std::string metabaseKey() const
    {
        return std::to_string(titleset()) + "." + std::to_string(title()) + "." + std::to_string(track());
    }

    bool operator==(const SubsongId&) const noexcept = default;
};

struct DownmixMatrix
{
    std::array<std::array<double, 2>, kDownmixChannels> coef{};

    [[nodiscard]] static double dbToLinear(uint8_t rawCoef, bool invertPhase) noexcept
    {
        if(rawCoef == 255U) {
            return 0.0;
        }
        double levelDb = 0.0;
        if(rawCoef < 200U) {
            levelDb = -0.2007 * static_cast<double>(rawCoef);
        }
        else {
            levelDb = -((2.0 * 0.2007 * static_cast<double>(rawCoef - 200U)) + (0.2007 * 200.0));
        }
        const double gain = std::pow(10.0, levelDb / 20.0);
        return invertPhase ? -gain : gain;
    }
};

struct MlpPcmAssignment
{
    std::array<ChannelPosition, 4> group1Positions{};
    std::array<ChannelPosition, 4> group2Positions{};
    std::array<const char*, 4> group1Names{};
    std::array<const char*, 4> group2Names{};
    uint8_t group1Channels{0};
    uint8_t group2Channels{0};
};

struct TrueHdChannelGroup
{
    std::array<ChannelPosition, 2> positions{};
    std::array<uint8_t, 2> avRanks{};
    std::array<const char*, 2> names{};
    uint8_t channels{0};
};

inline constexpr std::array<MlpPcmAssignment, 21> kMlpPcmTable = {{
    // 0: M
    {
        .group1Positions = {ChannelPosition::FrontCenter},
        .group2Positions = {},
        .group1Names     = {"M"},
        .group2Names     = {},
        .group1Channels  = 1,
        .group2Channels  = 0,
    },
    // 1: L, R
    {
        .group1Positions = {ChannelPosition::FrontLeft, ChannelPosition::FrontRight},
        .group2Positions = {},
        .group1Names     = {"L", "R"},
        .group2Names     = {},
        .group1Channels  = 2,
        .group2Channels  = 0,
    },
    // 2: Lf, Rf + S
    {
        .group1Positions = {ChannelPosition::FrontLeft, ChannelPosition::FrontRight},
        .group2Positions = {ChannelPosition::BackCenter},
        .group1Names     = {"Lf", "Rf"},
        .group2Names     = {"S"},
        .group1Channels  = 2,
        .group2Channels  = 1,
    },
    // 3: Lf, Rf + Ls, Rs
    {
        .group1Positions = {ChannelPosition::FrontLeft, ChannelPosition::FrontRight},
        .group2Positions = {ChannelPosition::BackLeft, ChannelPosition::BackRight},
        .group1Names     = {"Lf", "Rf"},
        .group2Names     = {"Ls", "Rs"},
        .group1Channels  = 2,
        .group2Channels  = 2,
    },
    // 4: Lf, Rf + LFE
    {
        .group1Positions = {ChannelPosition::FrontLeft, ChannelPosition::FrontRight},
        .group2Positions = {ChannelPosition::LFE},
        .group1Names     = {"Lf", "Rf"},
        .group2Names     = {"LFE"},
        .group1Channels  = 2,
        .group2Channels  = 1,
    },
    // 5: Lf, Rf + LFE, S
    {
        .group1Positions = {ChannelPosition::FrontLeft, ChannelPosition::FrontRight},
        .group2Positions = {ChannelPosition::LFE, ChannelPosition::BackCenter},
        .group1Names     = {"Lf", "Rf"},
        .group2Names     = {"LFE", "S"},
        .group1Channels  = 2,
        .group2Channels  = 2,
    },
    // 6: Lf, Rf + LFE, Ls, Rs
    {
        .group1Positions = {ChannelPosition::FrontLeft, ChannelPosition::FrontRight},
        .group2Positions = {ChannelPosition::LFE, ChannelPosition::BackLeft, ChannelPosition::BackRight},
        .group1Names     = {"Lf", "Rf"},
        .group2Names     = {"LFE", "Ls", "Rs"},
        .group1Channels  = 2,
        .group2Channels  = 3,
    },
    // 7: Lf, Rf + C
    {
        .group1Positions = {ChannelPosition::FrontLeft, ChannelPosition::FrontRight},
        .group2Positions = {ChannelPosition::FrontCenter},
        .group1Names     = {"Lf", "Rf"},
        .group2Names     = {"C"},
        .group1Channels  = 2,
        .group2Channels  = 1,
    },
    // 8: Lf, Rf + C, S
    {
        .group1Positions = {ChannelPosition::FrontLeft, ChannelPosition::FrontRight},
        .group2Positions = {ChannelPosition::FrontCenter, ChannelPosition::BackCenter},
        .group1Names     = {"Lf", "Rf"},
        .group2Names     = {"C", "S"},
        .group1Channels  = 2,
        .group2Channels  = 2,
    },
    // 9: Lf, Rf + C, Ls, Rs
    {
        .group1Positions = {ChannelPosition::FrontLeft, ChannelPosition::FrontRight},
        .group2Positions = {ChannelPosition::FrontCenter, ChannelPosition::BackLeft, ChannelPosition::BackRight},
        .group1Names     = {"Lf", "Rf"},
        .group2Names     = {"C", "Ls", "Rs"},
        .group1Channels  = 2,
        .group2Channels  = 3,
    },
    // 10: Lf, Rf + C, LFE
    {
        .group1Positions = {ChannelPosition::FrontLeft, ChannelPosition::FrontRight},
        .group2Positions = {ChannelPosition::FrontCenter, ChannelPosition::LFE},
        .group1Names     = {"Lf", "Rf"},
        .group2Names     = {"C", "LFE"},
        .group1Channels  = 2,
        .group2Channels  = 2,
    },
    // 11: Lf, Rf + C, LFE, S
    {
        .group1Positions = {ChannelPosition::FrontLeft, ChannelPosition::FrontRight},
        .group2Positions = {ChannelPosition::FrontCenter, ChannelPosition::LFE, ChannelPosition::BackCenter},
        .group1Names     = {"Lf", "Rf"},
        .group2Names     = {"C", "LFE", "S"},
        .group1Channels  = 2,
        .group2Channels  = 3,
    },
    // 12: Lf, Rf + C, LFE, Ls, Rs
    {
        .group1Positions = {ChannelPosition::FrontLeft, ChannelPosition::FrontRight},
        .group2Positions
        = {ChannelPosition::FrontCenter, ChannelPosition::LFE, ChannelPosition::BackLeft, ChannelPosition::BackRight},
        .group1Names    = {"Lf", "Rf"},
        .group2Names    = {"C", "LFE", "Ls", "Rs"},
        .group1Channels = 2,
        .group2Channels = 4,
    },
    // 13: Lf, Rf, C + S
    {
        .group1Positions = {ChannelPosition::FrontLeft, ChannelPosition::FrontRight, ChannelPosition::FrontCenter},
        .group2Positions = {ChannelPosition::BackCenter},
        .group1Names     = {"Lf", "Rf", "C"},
        .group2Names     = {"S"},
        .group1Channels  = 3,
        .group2Channels  = 1,
    },
    // 14: Lf, Rf, C + Ls, Rs
    {
        .group1Positions = {ChannelPosition::FrontLeft, ChannelPosition::FrontRight, ChannelPosition::FrontCenter},
        .group2Positions = {ChannelPosition::BackLeft, ChannelPosition::BackRight},
        .group1Names     = {"Lf", "Rf", "C"},
        .group2Names     = {"Ls", "Rs"},
        .group1Channels  = 3,
        .group2Channels  = 2,
    },
    // 15: Lf, Rf, C + LFE
    {
        .group1Positions = {ChannelPosition::FrontLeft, ChannelPosition::FrontRight, ChannelPosition::FrontCenter},
        .group2Positions = {ChannelPosition::LFE},
        .group1Names     = {"Lf", "Rf", "C"},
        .group2Names     = {"LFE"},
        .group1Channels  = 3,
        .group2Channels  = 1,
    },
    // 16: Lf, Rf, C + LFE, S
    {
        .group1Positions = {ChannelPosition::FrontLeft, ChannelPosition::FrontRight, ChannelPosition::FrontCenter},
        .group2Positions = {ChannelPosition::LFE, ChannelPosition::BackCenter},
        .group1Names     = {"Lf", "Rf", "C"},
        .group2Names     = {"LFE", "S"},
        .group1Channels  = 3,
        .group2Channels  = 2,
    },
    // 17: Lf, Rf, C + LFE, Ls, Rs
    {
        .group1Positions = {ChannelPosition::FrontLeft, ChannelPosition::FrontRight, ChannelPosition::FrontCenter},
        .group2Positions = {ChannelPosition::LFE, ChannelPosition::BackLeft, ChannelPosition::BackRight},
        .group1Names     = {"Lf", "Rf", "C"},
        .group2Names     = {"LFE", "Ls", "Rs"},
        .group1Channels  = 3,
        .group2Channels  = 3,
    },
    // 18: Lf, Rf, Ls, Rs + LFE (reordered to Lf, Rf, LFE, Ls, Rs on output)
    {
        .group1Positions = {
            ChannelPosition::FrontLeft,
            ChannelPosition::FrontRight,
            ChannelPosition::BackLeft,
            ChannelPosition::BackRight,
        },
        .group2Positions = {ChannelPosition::LFE},
        .group1Names     = {"Lf", "Rf", "Ls", "Rs"},
        .group2Names     = {"LFE"},
        .group1Channels  = 4,
        .group2Channels  = 1,
    },
    // 19: Lf, Rf, Ls, Rs + C (reordered to Lf, Rf, C, Ls, Rs on output)
    {
        .group1Positions = {
            ChannelPosition::FrontLeft,
            ChannelPosition::FrontRight,
            ChannelPosition::BackLeft,
            ChannelPosition::BackRight,
        },
        .group2Positions = {ChannelPosition::FrontCenter},
        .group1Names     = {"Lf", "Rf", "Ls", "Rs"},
        .group2Names     = {"C"},
        .group1Channels  = 4,
        .group2Channels  = 1,
    },
    // 20: Lf, Rf, Ls, Rs + C, LFE (reordered to Lf, Rf, C, LFE, Ls, Rs on output)
    {
        .group1Positions = {
            ChannelPosition::FrontLeft,
            ChannelPosition::FrontRight,
            ChannelPosition::BackLeft,
            ChannelPosition::BackRight,
        },
        .group2Positions = {ChannelPosition::FrontCenter, ChannelPosition::LFE},
        .group1Names     = {"Lf", "Rf", "Ls", "Rs"},
        .group2Names     = {"C", "LFE"},
        .group1Channels  = 4,
        .group2Channels  = 2,
    },
},};

// TrueHD channel groups indexed by bit position 0..12 in the 13-bit channel map.
// avRanks stores canonical FFmpeg AVChannel enum values so channelLayout() emits
// channels in exact native AV_CHANNEL_ORDER_NATIVE order (e.g. BL/BR before SL/SR).
inline constexpr std::array<TrueHdChannelGroup, 13> kTrueHdTable = {
    {
        {
            .positions = {ChannelPosition::FrontLeft, ChannelPosition::FrontRight},
            .avRanks   = {0, 1},
            .names     = {"L", "R"},
            .channels  = 2,
        },
        {.positions = {ChannelPosition::FrontCenter}, .avRanks = {2}, .names = {"C"}, .channels = 1},
        {.positions = {ChannelPosition::LFE}, .avRanks = {3}, .names = {"LFE"}, .channels = 1},
        {
            .positions = {ChannelPosition::SideLeft, ChannelPosition::SideRight},
            .avRanks   = {9, 10},
            .names     = {"Ls", "Rs"},
            .channels  = 2,
        },
        {
            .positions = {ChannelPosition::TopFrontLeft, ChannelPosition::TopFrontRight},
            .avRanks   = {12, 14},
            .names     = {"Lvh", "Rvh"},
            .channels  = 2,
        },
        {
            .positions = {ChannelPosition::FrontLeftOfCenter, ChannelPosition::FrontRightOfCenter},
            .avRanks   = {6, 7},
            .names     = {"Lc", "Rc"},
            .channels  = 2,
        },
        {
            .positions = {ChannelPosition::BackLeft, ChannelPosition::BackRight},
            .avRanks   = {4, 5},
            .names     = {"Lrs", "Rrs"},
            .channels  = 2,
        },
        {.positions = {ChannelPosition::BackCenter}, .avRanks = {8}, .names = {"Cs"}, .channels = 1},
        {.positions = {ChannelPosition::TopCenter}, .avRanks = {11}, .names = {"Ts"}, .channels = 1},
        {
            .positions = {ChannelPosition::UnknownPosition, ChannelPosition::UnknownPosition},
            .avRanks   = {33, 34},
            .names     = {"Lsd", "Rsd"},
            .channels  = 2,
        },
        {
            .positions = {ChannelPosition::UnknownPosition, ChannelPosition::UnknownPosition},
            .avRanks   = {31, 32},
            .names     = {"Lw", "Rw"},
            .channels  = 2,
        },
        {.positions = {ChannelPosition::TopFrontCenter}, .avRanks = {13}, .names = {"Cvh"}, .channels = 1},
        {.positions = {ChannelPosition::LFE2}, .avRanks = {35}, .names = {"LFE2"}, .channels = 1},
    },
};

struct StreamInfo
{
    StreamId streamId{StreamId::Unknown};
    MlpStreamType mlpStreamType{MlpStreamType::Unknown};
    uint16_t channelArrangement{0};
    uint8_t group1Channels{0};
    uint8_t group1Bits{0};
    uint32_t group1SampleRate{0};
    uint8_t group2Channels{0};
    uint8_t group2Bits{0};
    uint32_t group2SampleRate{0};
    uint64_t bitrate{0};
    uint64_t peakBitrate{0};
    uint32_t syncOffset{0};
    uint8_t numSubstreams{0};
    bool canDownmix{false};
    bool isVbr{false};
    bool isAtmos{false};

    [[nodiscard]] constexpr bool valid() const noexcept
    {
        return streamId != StreamId::Unknown;
    }

    [[nodiscard]] constexpr uint8_t totalChannels() const noexcept
    {
        return static_cast<uint8_t>(group1Channels + group2Channels);
    }

    [[nodiscard]] constexpr SampleFormat outputSampleFormat() const noexcept
    {
        if(group1Bits == 0U) {
            return SampleFormat::Unknown;
        }
        return (group1Bits > 16U) ? SampleFormat::S24In32 : SampleFormat::S16;
    }

    [[nodiscard]] constexpr std::string_view codecName() const noexcept
    {
        if(streamId == StreamId::Mlp) {
            if(mlpStreamType == MlpStreamType::TrueHd) {
                return isAtmos ? "TrueHD+Atmos" : "TrueHD";
            }
            return "MLP";
        }
        if(streamId == StreamId::Pcm) {
            return "PCM";
        }
        return {};
    }

    [[nodiscard]] const char* channelName(uint8_t channelIndex) const noexcept
    {
        if((streamId == StreamId::Pcm || (streamId == StreamId::Mlp && mlpStreamType == MlpStreamType::Mlp))
           && channelArrangement < kMlpPcmTable.size()) {
            const auto& entry = kMlpPcmTable[channelArrangement];
            if(channelIndex < entry.group1Channels) {
                return entry.group1Names[channelIndex];
            }
            if(channelIndex < entry.group1Channels + entry.group2Channels) {
                return entry.group2Names[channelIndex - entry.group1Channels];
            }
        }
        else if(streamId == StreamId::Mlp && mlpStreamType == MlpStreamType::TrueHd) {
            uint8_t ch = 0;
            for(size_t i = 0; i < kTrueHdTable.size(); ++i) {
                if(((static_cast<uint32_t>(channelArrangement) >> i) & 1U) != 0U) {
                    for(uint8_t j = 0; j < kTrueHdTable[i].channels; ++j) {
                        if(ch++ == channelIndex) {
                            return kTrueHdTable[i].names[j];
                        }
                    }
                }
            }
        }
        return "";
    }

    [[nodiscard]] std::string defaultTitle() const
    {
        std::string title;
        for(uint8_t i = 0; i < group1Channels; ++i) {
            if(i > 0U) {
                title += '-';
            }
            title += channelName(i);
        }
        title += ' ';
        title += std::to_string(group1Bits);
        title += '/';
        title += std::to_string(group1SampleRate);
        if(group2Channels > 0U) {
            const uint8_t dispG2Bits  = (group2Bits > 0U) ? group2Bits : group1Bits;
            const uint32_t dispG2Rate = (group2SampleRate > 0U) ? group2SampleRate : group1SampleRate;
            title += " + ";
            for(uint8_t i = 0; i < group2Channels; ++i) {
                if(i > 0U) {
                    title += '-';
                }
                title += channelName(static_cast<uint8_t>(group1Channels + i));
            }
            title += ' ';
            title += std::to_string(dispG2Bits);
            title += '/';
            title += std::to_string(dispG2Rate);
        }
        return title;
    }

    [[nodiscard]] ChannelLayout channelLayout(bool downmix) const
    {
        if(downmix) {
            return {ChannelPosition::FrontLeft, ChannelPosition::FrontRight};
        }
        ChannelLayout layout;
        if((streamId == StreamId::Pcm || (streamId == StreamId::Mlp && mlpStreamType == MlpStreamType::Mlp))
           && channelArrangement < kMlpPcmTable.size()) {
            const auto& entry = kMlpPcmTable[channelArrangement];
            if(channelArrangement >= 18U) {
                // Output order after >=18 reorder: [Lf, Rf, G2..., Ls, Rs]
                layout.push_back(entry.group1Positions[0]);
                layout.push_back(entry.group1Positions[1]);
                for(uint8_t i = 0; i < entry.group2Channels; ++i) {
                    layout.push_back(entry.group2Positions[i]);
                }
                layout.push_back(entry.group1Positions[2]);
                layout.push_back(entry.group1Positions[3]);
            }
            else {
                for(uint8_t i = 0; i < entry.group1Channels; ++i) {
                    layout.push_back(entry.group1Positions[i]);
                }
                for(uint8_t i = 0; i < entry.group2Channels; ++i) {
                    layout.push_back(entry.group2Positions[i]);
                }
            }
            return layout;
        }
        if(streamId == StreamId::Mlp && mlpStreamType == MlpStreamType::TrueHd) {
            std::vector<std::pair<uint8_t, ChannelPosition>> ranked;
            for(size_t i = 0; i < kTrueHdTable.size(); ++i) {
                if(((static_cast<uint32_t>(channelArrangement) >> i) & 1U) != 0U) {
                    for(uint8_t j = 0; j < kTrueHdTable[i].channels; ++j) {
                        ranked.emplace_back(kTrueHdTable[i].avRanks[j], kTrueHdTable[i].positions[j]);
                    }
                }
            }
            std::ranges::sort(ranked, {}, &std::pair<uint8_t, ChannelPosition>::first);
            layout.reserve(ranked.size());
            for(const auto& [rank, pos] : ranked) {
                (void)rank;
                layout.push_back(pos);
            }
        }
        return layout;
    }

    [[nodiscard]] double estimateCompression() const noexcept
    {
        if(streamId != StreamId::Mlp || group1Bits == 0U) {
            return 1.0;
        }
        const auto bits = static_cast<double>(group1Bits);
        switch(group1SampleRate) {
            case 44100U:
            case 48000U:
                return (bits > 4.0) ? (bits / (bits - 4.0)) : 1.0;
            case 88200U:
            case 96000U:
                return (bits > 8.0) ? (bits / (bits - 8.0)) : 1.0;
            case 176400U:
            case 192000U:
                return (bits > 9.0) ? (bits / (bits - 9.0)) : 1.0;
            default:
                return 1.0;
        }
    }
};

struct DecodeOptions
{
    PreferableMode preferableMode{PreferableMode::None};
    bool noDownmixes{false};
    bool noShortTracks{false};
    bool noUntaggedTracks{false};
    bool storeTagsWithIso{false};
    bool trace{false};
    std::filesystem::path centralMetabaseDir;
    std::filesystem::path sourcePath;
    std::function<bool()> cancelCheck;
};

struct PcmFormat
{
    SampleFormat sampleFormat{SampleFormat::Unknown};
    uint32_t sampleRate{0};
    uint8_t channels{0};
    uint8_t bitsPerSample{0};
    ChannelLayout channelLayout;

    [[nodiscard]] constexpr uint32_t bytesPerSample() const noexcept
    {
        switch(sampleFormat) {
            case SampleFormat::S16:
                return 2U;
            case SampleFormat::S24In32:
            case SampleFormat::S32:
                return 4U;
            case SampleFormat::Unknown:
            default:
                return 0U;
        }
    }

    [[nodiscard]] constexpr uint32_t bytesPerFrame() const noexcept
    {
        return bytesPerSample() * static_cast<uint32_t>(channels);
    }

    bool operator==(const PcmFormat&) const = default;
};

class BlockDecryptor
{
public:
    virtual ~BlockDecryptor()                                                                    = default;
    [[nodiscard]] virtual bool isActive() const noexcept                                         = 0;
    [[nodiscard]] virtual bool decryptBlocks(std::span<uint8_t> sectors, bool preserveCci) const = 0;
};

class MetabaseHook
{
public:
    virtual ~MetabaseHook()                                             = default;
    [[nodiscard]] virtual bool hasTags(SubsongId id) const              = 0;
    [[nodiscard]] virtual std::string titleOverride(SubsongId id) const = 0;
};

} // namespace dvda
