#include "core/dvda_lpcm.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace dvda {

namespace {

constexpr uint8_t decodeLpcmBits(uint8_t code) noexcept
{
    switch(code) {
        case 0U:
            return 16U;
        case 1U:
            return 20U;
        case 2U:
            return 24U;
        default:
            return 0U;
    }
}

constexpr uint32_t decodeLpcmSampleRate(uint8_t code) noexcept
{
    const auto shift = static_cast<uint8_t>(code & 0x07U);
    if(shift > 2U) {
        return 0U;
    }
    const uint32_t base = ((code & 0x08U) != 0U) ? 44100U : 48000U;
    return base << shift;
}

constexpr bool isValidLpcmBits(uint8_t bits) noexcept
{
    return bits == 16U || bits == 20U || bits == 24U;
}

constexpr bool isValidLpcmSampleRate(uint32_t rate) noexcept
{
    return rate == 44100U || rate == 48000U || rate == 88200U || rate == 96000U || rate == 176400U || rate == 192000U;
}

struct LpcmGroupSpec
{
    uint8_t channels{0};
    uint8_t bits{0};
};

// Unpacks a 2-sample big-endian LPCM group pack into int32_t values.
// When targetIs32Bit == false (16-bit output), values hold exact int16_t values.
// When targetIs32Bit == true (20/24-bit output), values are MSB-aligned S24In32 (low 8/12 bits zero).
void unpackGroupPack(std::span<const uint8_t> raw, LpcmGroupSpec group, bool targetIs32Bit,
                     std::array<int32_t, 8>& out) noexcept
{
    const size_t sampleCount = static_cast<size_t>(group.channels) * 2U;
    const size_t lsbBase     = static_cast<size_t>(group.channels) * 4U;

    for(size_t i = 0; i < sampleCount; ++i) {
        const uint32_t hi = raw[2U * i];
        const uint32_t lo = raw[(2U * i) + 1U];

        if(group.bits == 16U) {
            if(targetIs32Bit) {
                const uint32_t u32 = (hi << 24U) | (lo << 16U);
                out[i]             = static_cast<int32_t>(u32);
            }
            else {
                const auto u16 = static_cast<uint16_t>((hi << 8U) | lo);
                out[i]         = static_cast<int32_t>(static_cast<int16_t>(u16));
            }
        }
        else if(group.bits == 20U) {
            // Both Group 1 and Group 2 place the 4-bit LSB nibble in bits 15..12.
            const uint8_t nibByte = raw[lsbBase + (i / 2U)];
            const uint32_t lsb    = ((i % 2U) == 0U) ? static_cast<uint32_t>(nibByte & 0xF0U)
                                                     : static_cast<uint32_t>((nibByte & 0x0FU) << 4U);
            const uint32_t u32    = (hi << 24U) | (lo << 16U) | (lsb << 8U);
            out[i]                = static_cast<int32_t>(u32);
        }
        else if(group.bits == 24U) {
            const uint32_t lsb = raw[lsbBase + i];
            const uint32_t u32 = (hi << 24U) | (lo << 16U) | (lsb << 8U);
            out[i]             = static_cast<int32_t>(u32);
        }
    }
}

void reorderFrameIfNeeded(std::array<int32_t, 8>& frame, const StreamInfo& info) noexcept
{
    if(info.channelArrangement < 18U || info.group1Channels != 4U) {
        return;
    }
    const int32_t ls = frame[2];
    const int32_t rs = frame[3];
    for(uint8_t i = 0; i < info.group2Channels; ++i) {
        frame[2U + i] = frame[4U + i];
    }
    frame[2U + info.group2Channels]      = ls;
    frame[2U + info.group2Channels + 1U] = rs;
}

void appendS16(std::vector<uint8_t>& out, int16_t value)
{
    const size_t pos = out.size();
    out.resize(pos + sizeof(int16_t));
    std::memcpy(out.data() + pos, &value, sizeof(int16_t));
}

void appendS32(std::vector<uint8_t>& out, int32_t value)
{
    const size_t pos = out.size();
    out.resize(pos + sizeof(int32_t));
    std::memcpy(out.data() + pos, &value, sizeof(int32_t));
}

int16_t quantizeS16(double sample) noexcept
{
    const long long rounded = std::llround(sample);
    const long long clamped = std::clamp<long long>(rounded, -32768LL, 32767LL);
    return static_cast<int16_t>(clamped);
}

int32_t quantizeS24In32(double sample24) noexcept
{
    constexpr long long kMin24 = -8388608LL;
    constexpr long long kMax24 = 8388607LL;
    const long long rounded    = std::llround(sample24);
    const long long clamped    = std::clamp<long long>(rounded, kMin24, kMax24);
    const auto u24             = static_cast<uint32_t>(static_cast<int32_t>(clamped));
    return static_cast<int32_t>(u24 << 8U);
}

void emitFrame(const std::array<int32_t, 8>& frame, uint8_t totalChannels, bool is32Bit, bool doDownmix,
               const DownmixMatrix& matrix, std::vector<uint8_t>& pcmOut)
{
    if(!doDownmix) {
        if(is32Bit) {
            for(uint8_t ch = 0; ch < totalChannels; ++ch) {
                appendS32(pcmOut, frame[ch]);
            }
        }
        else {
            for(uint8_t ch = 0; ch < totalChannels; ++ch) {
                appendS16(pcmOut, static_cast<int16_t>(frame[ch]));
            }
        }
        return;
    }

    double left         = 0.0;
    double right        = 0.0;
    const uint8_t count = std::min<uint8_t>(totalChannels, static_cast<uint8_t>(kDownmixChannels));
    if(is32Bit) {
        for(uint8_t ch = 0; ch < count; ++ch) {
            const double s24 = static_cast<double>(frame[ch]) / 256.0;
            left += s24 * matrix.coef[ch][0];
            right += s24 * matrix.coef[ch][1];
        }
        appendS32(pcmOut, quantizeS24In32(left));
        appendS32(pcmOut, quantizeS24In32(right));
    }
    else {
        for(uint8_t ch = 0; ch < count; ++ch) {
            const auto s16 = static_cast<double>(frame[ch]);
            left += s16 * matrix.coef[ch][0];
            right += s16 * matrix.coef[ch][1];
        }
        appendS16(pcmOut, quantizeS16(left));
        appendS16(pcmOut, quantizeS16(right));
    }
}

} // namespace

std::optional<StreamInfo> LpcmDecoder::probe(std::span<const uint8_t> extraHeader) noexcept
{
    const auto parsed = parseLpcmExtraHeader(extraHeader);
    if(!parsed) {
        return std::nullopt;
    }
    return probe(*parsed);
}

std::optional<StreamInfo> LpcmDecoder::probe(const LpcmHeaderInfo& header) noexcept
{
    if(header.channelAssignment >= kMlpPcmTable.size()) {
        return std::nullopt;
    }

    const auto& entry     = kMlpPcmTable[header.channelAssignment];
    const uint8_t g1Bits  = decodeLpcmBits(header.group1BitsCode);
    const uint32_t g1Rate = decodeLpcmSampleRate(header.group1SampleRateCode);
    if(!isValidLpcmBits(g1Bits) || !isValidLpcmSampleRate(g1Rate)) {
        return std::nullopt;
    }

    uint8_t g2Bits  = 0;
    uint32_t g2Rate = 0;
    if(entry.group2Channels > 0U) {
        g2Bits = decodeLpcmBits(header.group2BitsCode);
        g2Rate = decodeLpcmSampleRate(header.group2SampleRateCode);
        if(!isValidLpcmBits(g2Bits) || !isValidLpcmSampleRate(g2Rate) || g2Rate > g1Rate || (g1Rate % g2Rate) != 0U
           || g2Bits > g1Bits) {
            return std::nullopt;
        }
    }

    StreamInfo info;
    info.streamId           = StreamId::Pcm;
    info.mlpStreamType      = MlpStreamType::Unknown;
    info.channelArrangement = header.channelAssignment;
    info.group1Channels     = entry.group1Channels;
    info.group1Bits         = g1Bits;
    info.group1SampleRate   = g1Rate;
    info.group2Channels     = entry.group2Channels;
    info.group2Bits         = g2Bits;
    info.group2SampleRate   = g2Rate;
    info.bitrate            = (static_cast<uint64_t>(info.group1Channels) * info.group1Bits * info.group1SampleRate)
                            + (static_cast<uint64_t>(info.group2Channels) * info.group2Bits * info.group2SampleRate);
    info.canDownmix         = false;
    info.isVbr              = false;
    info.syncOffset         = 0;
    return info;
}

bool LpcmDecoder::init(const StreamInfo& info, bool downmix, const std::optional<DownmixMatrix>& matrix)
{
    m_initialized = false;
    if(info.streamId != StreamId::Pcm || info.channelArrangement >= kMlpPcmTable.size()) {
        return false;
    }
    const auto& entry = kMlpPcmTable[info.channelArrangement];
    if(info.group1Channels != entry.group1Channels || info.group2Channels != entry.group2Channels
       || info.group1Channels == 0U || info.group1Channels > 4U || info.group2Channels > 4U) {
        return false;
    }
    if(downmix && !matrix.has_value()) {
        return false;
    }
    if(!isValidLpcmBits(info.group1Bits) || !isValidLpcmSampleRate(info.group1SampleRate)) {
        return false;
    }
    if(info.group2Channels > 0U
       && (!isValidLpcmBits(info.group2Bits) || !isValidLpcmSampleRate(info.group2SampleRate)
           || info.group2SampleRate > info.group1SampleRate || (info.group1SampleRate % info.group2SampleRate) != 0U
           || info.group2Bits > info.group1Bits)) {
        return false;
    }

    m_info          = info;
    m_doDownmix     = downmix;
    m_matrix        = matrix.value_or(DownmixMatrix{});
    m_rawGroup1Size = (static_cast<size_t>(info.group1Channels) * info.group1Bits) / 4U;
    m_rawGroup2Size = (static_cast<size_t>(info.group2Channels) * info.group2Bits) / 4U;
    if(m_rawGroup1Size == 0U) {
        return false;
    }
    m_g2Factor = (info.group2Channels > 0U) ? (info.group1SampleRate / info.group2SampleRate) : 1U;
    m_g2Index  = 0U;
    m_g2Pack.fill(0);

    m_outputFormat.sampleFormat  = (info.group1Bits > 16U) ? SampleFormat::S24In32 : SampleFormat::S16;
    m_outputFormat.sampleRate    = info.group1SampleRate;
    m_outputFormat.channels      = downmix ? 2U : info.totalChannels();
    m_outputFormat.bitsPerSample = info.group1Bits;
    m_outputFormat.channelLayout = info.channelLayout(downmix);

    m_initialized = true;
    return true;
}

void LpcmDecoder::reset() noexcept
{
    m_g2Index = 0U;
    m_g2Pack.fill(0);
}

size_t LpcmDecoder::decode(std::span<const uint8_t> input, std::vector<uint8_t>& pcmOut)
{
    if(!m_initialized || m_rawGroup1Size == 0U) {
        return 0;
    }

    const bool is32Bit          = (m_info.group1Bits > 16U);
    const uint8_t g1Ch          = m_info.group1Channels;
    const uint8_t g2Ch          = m_info.group2Channels;
    const uint8_t totalChannels = m_info.totalChannels();

    size_t consumed = 0;
    std::array<int32_t, 8> g1Pack{};
    std::array<int32_t, 8> frame0{};
    std::array<int32_t, 8> frame1{};

    while(true) {
        const size_t needG2 = (g2Ch > 0U && m_g2Index == 0U) ? m_rawGroup2Size : 0U;
        const size_t needed = m_rawGroup1Size + needG2;
        if(input.size() - consumed < needed) {
            break;
        }

        const uint32_t g2PackIdx = m_g2Index;
        if(g2Ch > 0U) {
            if(m_g2Index == 0U) {
                unpackGroupPack(input.subspan(consumed, m_rawGroup2Size),
                                LpcmGroupSpec{.channels = g2Ch, .bits = m_info.group2Bits}, is32Bit, m_g2Pack);
                consumed += m_rawGroup2Size;
            }
            ++m_g2Index;
            if(m_g2Index >= m_g2Factor) {
                m_g2Index = 0U;
            }
        }

        unpackGroupPack(input.subspan(consumed, m_rawGroup1Size),
                        LpcmGroupSpec{.channels = g1Ch, .bits = m_info.group1Bits}, is32Bit, g1Pack);
        consumed += m_rawGroup1Size;

        // Interleave [G1_s0, G2_hold(s0)] and [G1_s1, G2_hold(s1)] using zero-order hold
        // when group2SampleRate < group1SampleRate (e.g. [A, A, B, B] for 2x, not [A, B, A, B]).
        for(uint8_t c = 0; c < g1Ch; ++c) {
            frame0[c] = g1Pack[c];
            frame1[c] = g1Pack[g1Ch + c];
        }
        if(g2Ch > 0U) {
            const size_t g2Off0 = static_cast<size_t>((2U * g2PackIdx) / m_g2Factor) * g2Ch;
            const size_t g2Off1 = static_cast<size_t>(((2U * g2PackIdx) + 1U) / m_g2Factor) * g2Ch;
            for(uint8_t c = 0; c < g2Ch; ++c) {
                frame0[g1Ch + c] = m_g2Pack[g2Off0 + c];
                frame1[g1Ch + c] = m_g2Pack[g2Off1 + c];
            }
        }

        reorderFrameIfNeeded(frame0, m_info);
        reorderFrameIfNeeded(frame1, m_info);

        emitFrame(frame0, totalChannels, is32Bit, m_doDownmix, m_matrix, pcmOut);
        emitFrame(frame1, totalChannels, is32Bit, m_doDownmix, m_matrix, pcmOut);
    }

    return consumed;
}

} // namespace dvda
