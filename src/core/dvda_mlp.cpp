#include "core/dvda_mlp.h"

#include "core/endian.h"

#include <algorithm>
#include <array>
#include <cstring>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/dict.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/samplefmt.h>
}

namespace dvda {

namespace {

constexpr uint32_t kMlpSyncPrefix  = 0xF8726FU;
constexpr uint16_t kMlpCrc16Poly   = 0x002DU;
constexpr size_t kAvgBitrateWindow = 256U;
constexpr uint8_t kMlpQuants[16]   = {16, 20, 24, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

// Compile-time verification that kTrueHdTable.avRanks matches FFmpeg's canonical AVChannel ordinals.
static_assert(kTrueHdTable[0].avRanks[0] == AV_CHAN_FRONT_LEFT && kTrueHdTable[0].avRanks[1] == AV_CHAN_FRONT_RIGHT);
static_assert(kTrueHdTable[1].avRanks[0] == AV_CHAN_FRONT_CENTER);
static_assert(kTrueHdTable[2].avRanks[0] == AV_CHAN_LOW_FREQUENCY);
static_assert(kTrueHdTable[3].avRanks[0] == AV_CHAN_SIDE_LEFT && kTrueHdTable[3].avRanks[1] == AV_CHAN_SIDE_RIGHT);
static_assert(kTrueHdTable[4].avRanks[0] == AV_CHAN_TOP_FRONT_LEFT
              && kTrueHdTable[4].avRanks[1] == AV_CHAN_TOP_FRONT_RIGHT);
static_assert(kTrueHdTable[5].avRanks[0] == AV_CHAN_FRONT_LEFT_OF_CENTER
              && kTrueHdTable[5].avRanks[1] == AV_CHAN_FRONT_RIGHT_OF_CENTER);
static_assert(kTrueHdTable[6].avRanks[0] == AV_CHAN_BACK_LEFT && kTrueHdTable[6].avRanks[1] == AV_CHAN_BACK_RIGHT);
static_assert(kTrueHdTable[7].avRanks[0] == AV_CHAN_BACK_CENTER);
static_assert(kTrueHdTable[8].avRanks[0] == AV_CHAN_TOP_CENTER);
static_assert(kTrueHdTable[9].avRanks[0] == AV_CHAN_SURROUND_DIRECT_LEFT
              && kTrueHdTable[9].avRanks[1] == AV_CHAN_SURROUND_DIRECT_RIGHT);
static_assert(kTrueHdTable[10].avRanks[0] == AV_CHAN_WIDE_LEFT && kTrueHdTable[10].avRanks[1] == AV_CHAN_WIDE_RIGHT);
static_assert(kTrueHdTable[11].avRanks[0] == AV_CHAN_TOP_FRONT_CENTER);
static_assert(kTrueHdTable[12].avRanks[0] == AV_CHAN_LOW_FREQUENCY_2);

constexpr uint32_t mlpSampleRate(uint8_t code) noexcept
{
    if(code == 0x0FU) {
        return 0U;
    }
    const auto shift = static_cast<uint8_t>(code & 0x07U);
    if(shift > 2U) {
        return 0U;
    }
    const uint32_t base = ((code & 0x08U) != 0U) ? 44100U : 48000U;
    return base << shift;
}

constexpr uint8_t trueHdChannelCount(uint16_t chanMap) noexcept
{
    uint8_t total = 0;
    for(size_t i = 0; i < kTrueHdTable.size(); ++i) {
        if(((static_cast<uint32_t>(chanMap) >> i) & 1U) != 0U) {
            total = static_cast<uint8_t>(total + kTrueHdTable[i].channels);
        }
    }
    return total;
}

class BitReader
{
public:
    explicit BitReader(std::span<const uint8_t> data) noexcept
        : m_data(data)
        , m_totalBits(data.size() * 8U)
    { }

    [[nodiscard]] bool hasBits(size_t count) const noexcept
    {
        return count <= (m_totalBits - m_bitPos);
    }

    [[nodiscard]] uint32_t readBits(size_t count) noexcept
    {
        if(count == 0U || count > 32U || !hasBits(count)) {
            m_failed = true;
            return 0U;
        }
        uint32_t value = 0U;
        for(size_t i = 0; i < count; ++i) {
            const uint32_t byte = m_data[m_bitPos / 8U];
            const uint32_t bit  = (byte >> (7U - (m_bitPos % 8U))) & 1U;
            value               = (value << 1U) | bit;
            ++m_bitPos;
        }
        return value;
    }

    void skipBits(size_t count) noexcept
    {
        if(!hasBits(count)) {
            m_failed = true;
            m_bitPos = m_totalBits;
            return;
        }
        m_bitPos += count;
    }

    [[nodiscard]] bool failed() const noexcept
    {
        return m_failed;
    }

private:
    std::span<const uint8_t> m_data;
    size_t m_totalBits{0};
    size_t m_bitPos{0};
    bool m_failed{false};
};

ChannelPosition mapAvChannel(AVChannel ch) noexcept
{
    switch(ch) {
        case AV_CHAN_FRONT_LEFT:
        case AV_CHAN_STEREO_LEFT:
            return ChannelPosition::FrontLeft;
        case AV_CHAN_FRONT_RIGHT:
        case AV_CHAN_STEREO_RIGHT:
            return ChannelPosition::FrontRight;
        case AV_CHAN_FRONT_CENTER:
            return ChannelPosition::FrontCenter;
        case AV_CHAN_LOW_FREQUENCY:
            return ChannelPosition::LFE;
        case AV_CHAN_BACK_LEFT:
            return ChannelPosition::BackLeft;
        case AV_CHAN_BACK_RIGHT:
            return ChannelPosition::BackRight;
        case AV_CHAN_FRONT_LEFT_OF_CENTER:
            return ChannelPosition::FrontLeftOfCenter;
        case AV_CHAN_FRONT_RIGHT_OF_CENTER:
            return ChannelPosition::FrontRightOfCenter;
        case AV_CHAN_BACK_CENTER:
            return ChannelPosition::BackCenter;
        case AV_CHAN_SIDE_LEFT:
            return ChannelPosition::SideLeft;
        case AV_CHAN_SIDE_RIGHT:
            return ChannelPosition::SideRight;
        case AV_CHAN_TOP_CENTER:
            return ChannelPosition::TopCenter;
        case AV_CHAN_TOP_FRONT_LEFT:
            return ChannelPosition::TopFrontLeft;
        case AV_CHAN_TOP_FRONT_CENTER:
            return ChannelPosition::TopFrontCenter;
        case AV_CHAN_TOP_FRONT_RIGHT:
            return ChannelPosition::TopFrontRight;
        case AV_CHAN_TOP_BACK_LEFT:
            return ChannelPosition::TopBackLeft;
        case AV_CHAN_TOP_BACK_CENTER:
            return ChannelPosition::TopBackCenter;
        case AV_CHAN_TOP_BACK_RIGHT:
            return ChannelPosition::TopBackRight;
        case AV_CHAN_LOW_FREQUENCY_2:
            return ChannelPosition::LFE2;
        case AV_CHAN_TOP_SIDE_LEFT:
            return ChannelPosition::TopSideLeft;
        case AV_CHAN_TOP_SIDE_RIGHT:
            return ChannelPosition::TopSideRight;
        case AV_CHAN_BOTTOM_FRONT_CENTER:
            return ChannelPosition::BottomFrontCenter;
        case AV_CHAN_BOTTOM_FRONT_LEFT:
            return ChannelPosition::BottomFrontLeft;
        case AV_CHAN_BOTTOM_FRONT_RIGHT:
            return ChannelPosition::BottomFrontRight;
        default:
            return ChannelPosition::UnknownPosition;
    }
}

ChannelLayout defaultLayoutForCount(int channels)
{
    switch(channels) {
        case 1:
            return {ChannelPosition::FrontCenter};
        case 2:
            return {ChannelPosition::FrontLeft, ChannelPosition::FrontRight};
        case 3:
            return {ChannelPosition::FrontLeft, ChannelPosition::FrontRight, ChannelPosition::FrontCenter};
        case 4:
            return {
                ChannelPosition::FrontLeft,
                ChannelPosition::FrontRight,
                ChannelPosition::BackLeft,
                ChannelPosition::BackRight,
            };
        case 5:
            return {
                ChannelPosition::FrontLeft, ChannelPosition::FrontRight, ChannelPosition::FrontCenter,
                ChannelPosition::BackLeft,  ChannelPosition::BackRight,
            };
        case 6:
            return {
                ChannelPosition::FrontLeft, ChannelPosition::FrontRight, ChannelPosition::FrontCenter,
                ChannelPosition::LFE,       ChannelPosition::BackLeft,   ChannelPosition::BackRight,
            };
        case 7:
            return {
                ChannelPosition::FrontLeft, ChannelPosition::FrontRight, ChannelPosition::FrontCenter,
                ChannelPosition::LFE,       ChannelPosition::BackCenter, ChannelPosition::SideLeft,
                ChannelPosition::SideRight,
            };
        case 8:
            return {
                ChannelPosition::FrontLeft, ChannelPosition::FrontRight, ChannelPosition::FrontCenter,
                ChannelPosition::LFE,       ChannelPosition::BackLeft,   ChannelPosition::BackRight,
                ChannelPosition::SideLeft,  ChannelPosition::SideRight,
            };
        default:
            return {static_cast<size_t>(std::max(channels, 0)), ChannelPosition::UnknownPosition};
    }
}

ChannelLayout extractFrameChannelLayout(const AVChannelLayout& chLayout)
{
    const int nbChannels = chLayout.nb_channels;
    if(nbChannels <= 0) {
        return {};
    }
    if(chLayout.order == AV_CHANNEL_ORDER_UNSPEC) {
        return defaultLayoutForCount(nbChannels);
    }
    ChannelLayout out;
    out.reserve(static_cast<size_t>(nbChannels));
    for(int i = 0; i < nbChannels; ++i) {
        const AVChannel avCh = av_channel_layout_channel_from_index(&chLayout, static_cast<unsigned int>(i));
        out.push_back(mapAvChannel(avCh));
    }
    return out;
}

struct AvCodecContextDeleter
{
    void operator()(AVCodecContext* ctx) const noexcept
    {
        avcodec_free_context(&ctx);
    }
};

struct AvParserDeleter
{
    void operator()(AVCodecParserContext* parser) const noexcept
    {
        if(parser) {
            av_parser_close(parser);
        }
    }
};

struct AvPacketDeleter
{
    void operator()(AVPacket* pkt) const noexcept
    {
        av_packet_free(&pkt);
    }
};

struct AvFrameDeleter
{
    void operator()(AVFrame* frame) const noexcept
    {
        av_frame_free(&frame);
    }
};

struct AvDictionaryHolder
{
    AVDictionary* ptr{nullptr};

    AvDictionaryHolder() = default;
    ~AvDictionaryHolder()
    {
        av_dict_free(&ptr);
    }

    AvDictionaryHolder(const AvDictionaryHolder&)            = delete;
    AvDictionaryHolder& operator=(const AvDictionaryHolder&) = delete;
};

bool appendFramePcm(const AVFrame& frame, const AVCodecContext& codecCtx, const StreamInfo& streamInfo,
                    std::vector<uint8_t>& pcmOut, PcmFormat& formatOut)
{
    const auto fmt       = static_cast<AVSampleFormat>(frame.format);
    const int nbChannels = frame.ch_layout.nb_channels;
    const int nbSamples  = frame.nb_samples;
    if(nbChannels <= 0 || nbSamples <= 0 || frame.sample_rate <= 0) {
        return false;
    }

    const bool isPlanar       = (av_sample_fmt_is_planar(fmt) != 0);
    SampleFormat outSampleFmt = SampleFormat::Unknown;
    size_t sampleBytes        = 0;
    uint8_t bitsPerSample     = 0;

    if(fmt == AV_SAMPLE_FMT_S16 || fmt == AV_SAMPLE_FMT_S16P) {
        outSampleFmt  = SampleFormat::S16;
        sampleBytes   = sizeof(int16_t);
        bitsPerSample = 16U;
    }
    else if(fmt == AV_SAMPLE_FMT_S32 || fmt == AV_SAMPLE_FMT_S32P) {
        const int rawBits = codecCtx.bits_per_raw_sample;
        if(rawBits > 0 && rawBits <= 24) {
            outSampleFmt  = SampleFormat::S24In32;
            bitsPerSample = static_cast<uint8_t>(rawBits);
        }
        else if(rawBits == 0 && streamInfo.group1Bits > 0 && streamInfo.group1Bits <= 24) {
            outSampleFmt  = SampleFormat::S24In32;
            bitsPerSample = streamInfo.group1Bits;
        }
        else {
            outSampleFmt  = SampleFormat::S32;
            bitsPerSample = 32U;
        }
        sampleBytes = sizeof(int32_t);
    }
    else {
        return false;
    }

    formatOut.sampleFormat  = outSampleFmt;
    formatOut.sampleRate    = static_cast<uint32_t>(frame.sample_rate);
    formatOut.channels      = static_cast<uint8_t>(nbChannels);
    formatOut.bitsPerSample = bitsPerSample;
    formatOut.channelLayout = extractFrameChannelLayout(frame.ch_layout);

    const size_t totalBytes = static_cast<size_t>(nbSamples) * static_cast<size_t>(nbChannels) * sampleBytes;
    const size_t baseOffset = pcmOut.size();
    pcmOut.resize(baseOffset + totalBytes);

    if(!isPlanar) {
        if(!frame.data[0]) {
            pcmOut.resize(baseOffset);
            return false;
        }
        std::memcpy(pcmOut.data() + baseOffset, frame.data[0], totalBytes);
        return true;
    }

    uint8_t* dst = pcmOut.data() + baseOffset;
    for(int s = 0; s < nbSamples; ++s) {
        for(int ch = 0; ch < nbChannels; ++ch) {
            const uint8_t* plane = frame.extended_data[ch];
            if(!plane) {
                pcmOut.resize(baseOffset);
                return false;
            }
            std::memcpy(dst, plane + (static_cast<size_t>(s) * sampleBytes), sampleBytes);
            dst += sampleBytes;
        }
    }
    return true;
}

bool headersDiffer(const StreamInfo& current, const MlpMajorSyncHeader& next) noexcept
{
    if(current.mlpStreamType != next.streamType) {
        return true;
    }
    return current.channelArrangement != next.channelArrangement || current.group1SampleRate != next.group1SampleRate
        || current.group1Bits != next.group1Bits || current.group2SampleRate != next.group2SampleRate
        || current.group2Bits != next.group2Bits;
}

} // namespace

std::optional<size_t> findMajorSyncOffset(std::span<const uint8_t> data, size_t startOffset) noexcept
{
    if(data.size() < 8U || startOffset > data.size() - 8U) {
        return std::nullopt;
    }
    for(size_t i = startOffset + 4U; i + 4U <= data.size(); ++i) {
        if(data[i] == 0xF8U && data[i + 1U] == 0x72U && data[i + 2U] == 0x6FU
           && (data[i + 3U] == 0xBAU || data[i + 3U] == 0xBBU)) {
            return i - 4U;
        }
    }
    return std::nullopt;
}

namespace {

std::optional<std::pair<size_t, MlpMajorSyncHeader>> findValidatedMajorSync(std::span<const uint8_t> data,
                                                                            size_t startOffset) noexcept
{
    size_t searchPos = startOffset;
    while(const auto syncOff = findMajorSyncOffset(data, searchPos)) {
        if(auto hdr = parseMajorSyncHeader(data.subspan(*syncOff + 4U))) {
            return std::pair<size_t, MlpMajorSyncHeader>{*syncOff, *hdr};
        }
        searchPos = *syncOff + 1U;
    }
    return std::nullopt;
}

} // namespace

std::optional<size_t> findValidatedMajorSyncOffset(std::span<const uint8_t> data, size_t startOffset) noexcept
{
    if(const auto found = findValidatedMajorSync(data, startOffset)) {
        return found->first;
    }
    return std::nullopt;
}

uint16_t computeMlpChecksum16(std::span<const uint8_t> data) noexcept
{
    if(data.size() < 2U) {
        return 0U;
    }
    uint16_t crc          = 0U;
    const size_t crcBytes = data.size() - 2U;
    for(size_t i = 0; i < crcBytes; ++i) {
        crc ^= static_cast<uint16_t>(static_cast<uint32_t>(data[i]) << 8U);
        for(int bit = 0; bit < 8; ++bit) {
            if((crc & 0x8000U) != 0U) {
                crc = static_cast<uint16_t>((static_cast<uint32_t>(crc) << 1U) ^ kMlpCrc16Poly);
            }
            else {
                crc = static_cast<uint16_t>(static_cast<uint32_t>(crc) << 1U);
            }
        }
    }
    const uint16_t tail = readBe16(data, crcBytes).value_or(0U);
    return static_cast<uint16_t>(crc ^ tail);
}

std::optional<MlpMajorSyncHeader> parseMajorSyncHeader(std::span<const uint8_t> syncBytes) noexcept
{
    if(syncBytes.size() < 28U) {
        return std::nullopt;
    }
    const auto syncWord = readBe32(syncBytes, 0);
    if(!syncWord || ((*syncWord >> 8U) != kMlpSyncPrefix)) {
        return std::nullopt;
    }

    const auto typeByte = static_cast<uint8_t>(*syncWord & 0xFFU);
    if(typeByte != static_cast<uint8_t>(MlpStreamType::TrueHd)
       && typeByte != static_cast<uint8_t>(MlpStreamType::Mlp)) {
        return std::nullopt;
    }

    size_t headerSize = 28U;
    if(typeByte == static_cast<uint8_t>(MlpStreamType::TrueHd) && ((syncBytes[25] & 1U) != 0U)) {
        const auto extensions = static_cast<size_t>(syncBytes[26] >> 4U);
        headerSize += 2U + (extensions * 2U);
    }
    if(headerSize > syncBytes.size()) {
        return std::nullopt;
    }

    const uint16_t expectedChecksum = computeMlpChecksum16(syncBytes.first(headerSize - 2U));
    const uint16_t storedChecksum   = readBe16(syncBytes, headerSize - 2U).value_or(0U);
    if(expectedChecksum != storedChecksum) {
        return std::nullopt;
    }

    BitReader br(syncBytes.first(headerSize));
    if(br.readBits(24) != kMlpSyncPrefix) {
        return std::nullopt;
    }
    const auto parsedType = static_cast<uint8_t>(br.readBits(8));

    MlpMajorSyncHeader hdr;
    hdr.streamType = static_cast<MlpStreamType>(parsedType);
    hdr.headerSize = static_cast<uint16_t>(headerSize);

    uint8_t rateCode = 0;
    if(hdr.streamType == MlpStreamType::Mlp) {
        hdr.group1Bits       = kMlpQuants[br.readBits(4)];
        hdr.group2Bits       = kMlpQuants[br.readBits(4)];
        rateCode             = static_cast<uint8_t>(br.readBits(4));
        hdr.group1SampleRate = mlpSampleRate(rateCode);
        hdr.group2SampleRate = mlpSampleRate(static_cast<uint8_t>(br.readBits(4)));
        br.skipBits(11);
        const auto chArr = static_cast<uint16_t>(br.readBits(5));
        if(chArr >= kMlpPcmTable.size() || hdr.group1Bits == 0U || hdr.group1SampleRate == 0U) {
            return std::nullopt;
        }
        hdr.channelArrangement = chArr;
        hdr.group1Channels     = kMlpPcmTable[chArr].group1Channels;
        hdr.group2Channels     = kMlpPcmTable[chArr].group2Channels;
        if(hdr.group2Channels == 0U) {
            hdr.group2Bits       = 0U;
            hdr.group2SampleRate = 0U;
        }
    }
    else {
        hdr.group1Bits       = 24U;
        hdr.group2Bits       = 0U;
        rateCode             = static_cast<uint8_t>(br.readBits(4));
        hdr.group1SampleRate = mlpSampleRate(rateCode);
        hdr.group2SampleRate = 0U;
        br.skipBits(4);
        br.skipBits(2); // channel_modifier_thd_stream0
        br.skipBits(2); // channel_modifier_thd_stream1
        hdr.trueHdStream1ChanMap = static_cast<uint16_t>(br.readBits(5));
        br.skipBits(2); // channel_modifier_thd_stream2
        hdr.trueHdStream2ChanMap = static_cast<uint16_t>(br.readBits(13));
        hdr.channelArrangement = (hdr.trueHdStream2ChanMap != 0U) ? hdr.trueHdStream2ChanMap : hdr.trueHdStream1ChanMap;
        hdr.group1Channels     = trueHdChannelCount(hdr.channelArrangement);
        hdr.group2Channels     = 0U;
        if(hdr.group1SampleRate == 0U || hdr.group1Channels == 0U) {
            return std::nullopt;
        }
    }

    const auto rateShift   = static_cast<uint8_t>(rateCode & 0x07U);
    hdr.accessUnitSize     = 40U << rateShift;
    hdr.accessUnitSizePow2 = 64U << rateShift;
    br.skipBits(48);
    hdr.isVbr              = (br.readBits(1) != 0U);
    const uint64_t rawPeak = br.readBits(15);
    hdr.peakBitrate        = ((rawPeak * static_cast<uint64_t>(hdr.group1SampleRate)) + 8ULL) >> 4U;
    hdr.numSubstreams      = static_cast<uint8_t>(br.readBits(4));
    br.skipBits(2);
    hdr.extendedSubstreamInfo = static_cast<uint8_t>(br.readBits(2));
    hdr.substreamInfo         = static_cast<uint8_t>(br.readBits(8));
    hdr.isAtmos               = (hdr.streamType == MlpStreamType::TrueHd) && (hdr.numSubstreams == 4U)
                             && (((static_cast<uint32_t>(hdr.substreamInfo) >> 7U) & 1U) == 1U);
    hdr.canDownmix            = (hdr.numSubstreams > 1U);

    if(br.failed()) {
        return std::nullopt;
    }
    return hdr;
}

struct MlpDecoder::Impl
{
    bool initialized{false};
    bool doDownmix{false};
    bool checkFormatChange{false};
    AVCodecID codecId{AV_CODEC_ID_NONE};
    StreamInfo info;
    PcmFormat outputFormat;

    std::unique_ptr<AVCodecContext, AvCodecContextDeleter> codecCtx;
    std::unique_ptr<AVCodecParserContext, AvParserDeleter> parser;
    std::unique_ptr<AVPacket, AvPacketDeleter> packet;
    std::unique_ptr<AVFrame, AvFrameDeleter> frame;
    std::vector<uint8_t> paddedInput;

    std::array<uint64_t, kAvgBitrateWindow> bitsReadWindow{};
    std::array<uint64_t, kAvgBitrateWindow> samplesWindow{};
    size_t windowIndex{0};
    uint64_t avgBitsRead{0};
    uint64_t avgSamples{0};
    uint32_t lastSampleRate{0};

    void resetBitrateStats() noexcept
    {
        bitsReadWindow.fill(0);
        samplesWindow.fill(0);
        windowIndex    = 0;
        avgBitsRead    = 0;
        avgSamples     = 0;
        lastSampleRate = 0;
    }

    struct BitrateSample
    {
        uint64_t pktBitsRead{0};
        uint64_t frameSamples{0};
        uint32_t sampleRate{0};
    };

    void recordBitrateStats(BitrateSample sample) noexcept
    {
        if(windowIndex >= kAvgBitrateWindow) {
            windowIndex = 0;
        }
        avgBitsRead -= bitsReadWindow[windowIndex];
        bitsReadWindow[windowIndex] = sample.pktBitsRead;
        avgBitsRead += sample.pktBitsRead;
        avgSamples -= samplesWindow[windowIndex];
        samplesWindow[windowIndex] = sample.frameSamples;
        avgSamples += sample.frameSamples;
        lastSampleRate = sample.sampleRate;
        ++windowIndex;
    }

    bool sendPacketAndReceive(std::span<const uint8_t> pktData, std::vector<uint8_t>& pcmOut, PcmFormat& formatOut)
    {
        if(!pktData.empty()) {
            av_packet_unref(packet.get());
            if(av_new_packet(packet.get(), static_cast<int>(pktData.size())) < 0) {
                return false;
            }
            std::memcpy(packet->data, pktData.data(), pktData.size());
        }

        const int sendRet = avcodec_send_packet(codecCtx.get(), pktData.empty() ? nullptr : packet.get());
        av_packet_unref(packet.get());
        if(sendRet < 0 && sendRet != AVERROR(EAGAIN) && sendRet != AVERROR_EOF) {
            return false;
        }

        uint64_t remainingPktBits = static_cast<uint64_t>(pktData.size()) * 8ULL;
        while(true) {
            const int recvRet = avcodec_receive_frame(codecCtx.get(), frame.get());
            if(recvRet == AVERROR(EAGAIN) || recvRet == AVERROR_EOF) {
                break;
            }
            if(recvRet < 0) {
                av_frame_unref(frame.get());
                return false;
            }
            const int nbSamples  = frame->nb_samples;
            const int sampleRate = frame->sample_rate;
            const bool ok        = appendFramePcm(*frame, *codecCtx, info, pcmOut, outputFormat);
            av_frame_unref(frame.get());
            if(!ok) {
                return false;
            }
            if(remainingPktBits > 0ULL && nbSamples > 0 && sampleRate > 0) {
                recordBitrateStats(BitrateSample{
                    .pktBitsRead  = remainingPktBits,
                    .frameSamples = static_cast<uint64_t>(nbSamples),
                    .sampleRate   = static_cast<uint32_t>(sampleRate),
                });
                remainingPktBits = 0ULL;
            }
            formatOut = outputFormat;
        }
        return true;
    }
};

MlpDecoder::MlpDecoder()
    : m_impl(std::make_unique<Impl>())
{ }

MlpDecoder::~MlpDecoder() = default;

MlpDecoder::MlpDecoder(MlpDecoder&&) noexcept            = default;
MlpDecoder& MlpDecoder::operator=(MlpDecoder&&) noexcept = default;

std::optional<StreamInfo> MlpDecoder::probe(std::span<const uint8_t> data) noexcept
{
    const auto found = findValidatedMajorSync(data, 0);
    if(!found) {
        return std::nullopt;
    }
    const auto& [syncOff, hdr] = *found;
    StreamInfo info;
    info.streamId            = StreamId::Mlp;
    info.mlpStreamType       = hdr.streamType;
    info.channelArrangement  = hdr.channelArrangement;
    info.group1Channels      = hdr.group1Channels;
    info.group1Bits          = hdr.group1Bits;
    info.group1SampleRate    = hdr.group1SampleRate;
    info.group2Channels      = hdr.group2Channels;
    info.group2Bits          = hdr.group2Bits;
    info.group2SampleRate    = hdr.group2SampleRate;
    const uint8_t effG2Bits  = (info.group2Bits > 0U) ? info.group2Bits : info.group1Bits;
    const uint32_t effG2Rate = (info.group2SampleRate > 0U) ? info.group2SampleRate : info.group1SampleRate;
    info.bitrate             = (static_cast<uint64_t>(info.group1Channels) * info.group1Bits * info.group1SampleRate)
                             + (static_cast<uint64_t>(info.group2Channels) * effG2Bits * effG2Rate);
    info.peakBitrate         = hdr.peakBitrate;
    info.syncOffset          = static_cast<uint32_t>(syncOff);
    info.numSubstreams       = hdr.numSubstreams;
    info.canDownmix          = hdr.canDownmix;
    info.isVbr               = hdr.isVbr;
    info.isAtmos             = hdr.isAtmos;
    return info;
}

bool MlpDecoder::init(const StreamInfo& info, bool downmix)
{
    reset();
    if(info.streamId != StreamId::Mlp) {
        return false;
    }

    AVCodecID codecId = AV_CODEC_ID_NONE;
    if(info.mlpStreamType == MlpStreamType::Mlp) {
        codecId = AV_CODEC_ID_MLP;
    }
    else if(info.mlpStreamType == MlpStreamType::TrueHd) {
        codecId = AV_CODEC_ID_TRUEHD;
    }
    else {
        return false;
    }

    const AVCodec* codec = avcodec_find_decoder(codecId);
    if(!codec) {
        return false;
    }

    std::unique_ptr<AVCodecContext, AvCodecContextDeleter> codecCtx(avcodec_alloc_context3(codec));
    if(!codecCtx) {
        return false;
    }

    AvDictionaryHolder opts;
    if(downmix) {
        av_dict_set(&opts.ptr, "downmix", "stereo", 0);
    }

    const int openRet = avcodec_open2(codecCtx.get(), codec, &opts.ptr);
    if(openRet < 0) {
        return false;
    }

    std::unique_ptr<AVCodecParserContext, AvParserDeleter> parser(av_parser_init(codecId));
    std::unique_ptr<AVPacket, AvPacketDeleter> packet(av_packet_alloc());
    std::unique_ptr<AVFrame, AvFrameDeleter> frame(av_frame_alloc());
    if(!parser || !packet || !frame) {
        return false;
    }

    m_impl->codecId      = codecId;
    m_impl->info         = info;
    m_impl->doDownmix    = downmix;
    m_impl->codecCtx     = std::move(codecCtx);
    m_impl->parser       = std::move(parser);
    m_impl->packet       = std::move(packet);
    m_impl->frame        = std::move(frame);
    m_impl->outputFormat = PcmFormat{
        .sampleFormat  = info.outputSampleFormat(),
        .sampleRate    = info.group1SampleRate,
        .channels      = downmix ? uint8_t{2} : info.totalChannels(),
        .bitsPerSample = info.group1Bits,
        .channelLayout = info.channelLayout(downmix),
    };
    m_impl->initialized = true;
    return true;
}

void MlpDecoder::reset()
{
    m_impl->initialized  = false;
    m_impl->doDownmix    = false;
    m_impl->codecId      = AV_CODEC_ID_NONE;
    m_impl->info         = StreamInfo{};
    m_impl->outputFormat = PcmFormat{};
    m_impl->frame.reset();
    m_impl->packet.reset();
    m_impl->parser.reset();
    m_impl->codecCtx.reset();
    m_impl->paddedInput.clear();
    m_impl->resetBitrateStats();
}

bool MlpDecoder::flush()
{
    if(!m_impl->initialized || !m_impl->codecCtx) {
        return false;
    }
    avcodec_flush_buffers(m_impl->codecCtx.get());
    m_impl->parser.reset(av_parser_init(m_impl->codecId));
    m_impl->resetBitrateStats();
    return m_impl->parser != nullptr;
}

void MlpDecoder::setCheckFormatChange(bool enabled) noexcept
{
    m_impl->checkFormatChange = enabled;
}

MlpDecodeResult MlpDecoder::decode(std::span<const uint8_t> input, std::vector<uint8_t>& pcmOut, PcmFormat& formatOut)
{
    if(!m_impl->initialized || !m_impl->codecCtx || !m_impl->parser) {
        return {.status = MlpDecodeStatus::Error, .bytesConsumed = 0};
    }
    if(input.empty()) {
        return {.status = MlpDecodeStatus::NeedsMoreData, .bytesConsumed = 0};
    }

    m_impl->paddedInput.resize(input.size() + AV_INPUT_BUFFER_PADDING_SIZE);
    std::memcpy(m_impl->paddedInput.data(), input.data(), input.size());
    std::memset(m_impl->paddedInput.data() + input.size(), 0, AV_INPUT_BUFFER_PADDING_SIZE);

    size_t offset            = 0;
    const size_t initialSize = pcmOut.size();
    bool zeroProgressOnce    = false;

    while(offset < input.size()) {
        if(m_impl->checkFormatChange && (input.size() - offset) >= 32U) {
            const auto slice   = input.subspan(offset);
            const auto syncOff = findMajorSyncOffset(slice.first(8U), 0);
            const auto nextHdr = (syncOff && *syncOff == 0U) ? parseMajorSyncHeader(slice.subspan(4U)) : std::nullopt;
            if(nextHdr && headersDiffer(m_impl->info, *nextHdr)) {
                return {.status = MlpDecodeStatus::NeedsReinit, .bytesConsumed = offset};
            }
        }

        uint8_t* outBuf    = nullptr;
        int outSize        = 0;
        const int consumed = av_parser_parse2(
            m_impl->parser.get(), m_impl->codecCtx.get(), &outBuf, &outSize, m_impl->paddedInput.data() + offset,
            static_cast<int>(input.size() - offset), AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
        if(consumed < 0) {
            return {.status = MlpDecodeStatus::Error, .bytesConsumed = offset};
        }
        offset += static_cast<size_t>(consumed);

        if(outSize > 0 && outBuf) {
            zeroProgressOnce = false;
            if(!m_impl->sendPacketAndReceive({outBuf, static_cast<size_t>(outSize)}, pcmOut, formatOut)) {
                return {.status = MlpDecodeStatus::Error, .bytesConsumed = offset};
            }
            if(pcmOut.size() > initialSize) {
                return {.status = MlpDecodeStatus::Ok, .bytesConsumed = offset};
            }
            continue;
        }
        if(consumed == 0 && zeroProgressOnce) {
            break;
        }
        zeroProgressOnce = (consumed == 0);
    }

    const auto status = (pcmOut.size() > initialSize) ? MlpDecodeStatus::Ok : MlpDecodeStatus::NeedsMoreData;
    return {.status = status, .bytesConsumed = offset};
}

bool MlpDecoder::drain(std::vector<uint8_t>& pcmOut, PcmFormat& formatOut)
{
    if(!m_impl->initialized || !m_impl->codecCtx || !m_impl->parser) {
        return false;
    }

    uint8_t* outBuf = nullptr;
    int outSize     = 0;
    av_parser_parse2(m_impl->parser.get(), m_impl->codecCtx.get(), &outBuf, &outSize, nullptr, 0, AV_NOPTS_VALUE,
                     AV_NOPTS_VALUE, 0);
    if(outSize > 0 && outBuf) {
        m_impl->sendPacketAndReceive(std::span<const uint8_t>(outBuf, static_cast<size_t>(outSize)), pcmOut, formatOut);
    }

    m_impl->sendPacketAndReceive({}, pcmOut, formatOut);
    return flush();
}

bool MlpDecoder::isInitialized() const noexcept
{
    return m_impl->initialized;
}

const StreamInfo& MlpDecoder::streamInfo() const noexcept
{
    return m_impl->info;
}

const PcmFormat& MlpDecoder::outputFormat() const noexcept
{
    return m_impl->outputFormat;
}

bool MlpDecoder::isDownmixing() const noexcept
{
    return m_impl->doDownmix;
}

bool MlpDecoder::hasBitrateStats() const noexcept
{
    return m_impl->avgSamples > 0ULL && m_impl->lastSampleRate > 0U;
}

double MlpDecoder::instantBitrateBps() const noexcept
{
    if(m_impl->avgSamples == 0ULL || m_impl->lastSampleRate == 0U) {
        return static_cast<double>(m_impl->info.bitrate);
    }
    return (static_cast<double>(m_impl->avgBitsRead) * static_cast<double>(m_impl->lastSampleRate))
         / static_cast<double>(m_impl->avgSamples);
}

} // namespace dvda
