#include "core/dvda_ps1.h"

#include "core/endian.h"

#include <algorithm>
#include <cstring>

namespace dvda {

namespace {

constexpr uint8_t kPackStartByte3 = 0xBA;

bool isPackHeaderStart(std::span<const uint8_t> sector) noexcept
{
    return sector.size() >= 14U && sector[0] == 0x00U && sector[1] == 0x00U && sector[2] == 0x01U
        && sector[3] == kPackStartByte3;
}

void capturePs1Header(std::span<const uint8_t> ps1Substream, StreamId streamId, uint8_t extraLen,
                      Ps1HeaderInfo& headerOut)
{
    headerOut.streamId          = streamId;
    headerOut.extraHeaderLength = extraLen;
    headerOut.extraHeader.fill(0);
    const size_t copyLen = std::min<size_t>(extraLen, headerOut.extraHeader.size());
    if(copyLen > 0U && ps1Substream.size() >= 4U + copyLen) {
        std::memcpy(headerOut.extraHeader.data(), ps1Substream.data() + 4U, copyLen);
    }
    if(streamId == StreamId::Pcm) {
        headerOut.lpcmHeader = parseLpcmExtraHeader(headerOut.extraHeaderSpan());
    }
    else {
        headerOut.lpcmHeader.reset();
    }
}

size_t extractPs1FromPesPacket(std::span<const uint8_t> pesPacket, std::vector<uint8_t>& payloadOut,
                               Ps1HeaderInfo* firstHeaderOut)
{
    if(pesPacket.size() < 9U) {
        return 0;
    }
    const size_t ps1Off = 9U + static_cast<size_t>(pesPacket[8]);
    if(ps1Off >= pesPacket.size()) {
        return 0;
    }

    const auto ps1Substream = pesPacket.subspan(ps1Off);
    if(ps1Substream.size() <= 4U) {
        return 0;
    }

    const uint8_t subId = ps1Substream[0];
    if(subId != static_cast<uint8_t>(StreamId::Pcm) && subId != static_cast<uint8_t>(StreamId::Mlp)) {
        return 0;
    }

    const uint8_t extraLen = ps1Substream[3];
    const size_t hdrLen    = 4U + static_cast<size_t>(extraLen);
    if(ps1Substream.size() <= hdrLen) {
        return 0;
    }

    const auto sid = static_cast<StreamId>(subId);
    if(firstHeaderOut && !firstHeaderOut->valid()) {
        capturePs1Header(ps1Substream, sid, extraLen, *firstHeaderOut);
    }
    const auto body = ps1Substream.subspan(hdrLen);
    payloadOut.insert(payloadOut.end(), body.begin(), body.end());
    return body.size();
}

} // namespace

std::optional<LpcmHeaderInfo> parseLpcmExtraHeader(std::span<const uint8_t> extra) noexcept
{
    if(extra.size() < kLpcmExtraHeaderSize) {
        return std::nullopt;
    }
    LpcmHeaderInfo info;
    info.firstAudioFrame      = static_cast<uint16_t>((static_cast<uint32_t>(extra[0]) << 8U) | extra[1]);
    info.group1BitsCode       = static_cast<uint8_t>((static_cast<uint32_t>(extra[3]) >> 4U) & 0x0FU);
    info.group2BitsCode       = static_cast<uint8_t>(extra[3] & 0x0FU);
    info.group1SampleRateCode = static_cast<uint8_t>((static_cast<uint32_t>(extra[4]) >> 4U) & 0x0FU);
    info.group2SampleRateCode = static_cast<uint8_t>(extra[4] & 0x0FU);
    info.channelAssignment    = extra[6];
    info.cci                  = extra[8];
    return info;
}

size_t extractPs1FromSector(std::span<const uint8_t> sector, std::vector<uint8_t>& payloadOut,
                            Ps1HeaderInfo* firstHeaderOut)
{
    if(sector.size() != kDvdBlockSize || !isPackHeaderStart(sector)) {
        return 0;
    }

    size_t pos        = 14U + static_cast<size_t>(sector[13] & 0x07U);
    size_t addedBytes = 0;

    while(pos + 6U <= sector.size()) {
        if(sector[pos] != 0x00U || sector[pos + 1] != 0x00U || sector[pos + 2] != 0x01U) {
            break;
        }
        const uint8_t pesId   = sector[pos + 3];
        const uint16_t pesLen = readBe16(sector, pos + 4).value();
        const size_t pesEnd   = pos + 6U + static_cast<size_t>(pesLen);
        if(pesEnd > sector.size()) {
            break;
        }

        if(pesId == kPesPrivateStream1) {
            addedBytes += extractPs1FromPesPacket(sector.subspan(pos, pesEnd - pos), payloadOut, firstHeaderOut);
        }
        pos = pesEnd;
    }

    return addedBytes;
}

size_t extractPs1FromBlocks(std::span<const uint8_t> blocks, std::vector<uint8_t>& payloadOut,
                            Ps1HeaderInfo* firstHeaderOut)
{
    if(firstHeaderOut) {
        *firstHeaderOut = Ps1HeaderInfo{};
    }
    const size_t numBlocks = blocks.size() / kDvdBlockSize;
    size_t totalAdded      = 0;
    for(size_t i = 0; i < numBlocks; ++i) {
        totalAdded
            += extractPs1FromSector(blocks.subspan(i * kDvdBlockSize, kDvdBlockSize), payloadOut, firstHeaderOut);
    }
    return totalAdded;
}

} // namespace dvda
