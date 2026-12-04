#include "core/dvda_lpcm.h"
#include "core/dvda_ps1.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {

using namespace dvda;

struct LpcmHeaderSpec
{
    uint8_t g1BitsCode{0};
    uint8_t g2BitsCode{0};
    uint8_t g1RateCode{0};
    uint8_t g2RateCode{0};
    uint8_t chAssign{0};
    uint8_t cci{0};
};

std::vector<uint8_t> makePs1Sector(uint8_t subStreamId, std::span<const uint8_t> extraHeader,
                                   std::span<const uint8_t> payload, uint8_t packStuffing = 0)
{
    std::vector<uint8_t> sector(kDvdBlockSize, 0);
    sector[0]  = 0x00;
    sector[1]  = 0x00;
    sector[2]  = 0x01;
    sector[3]  = 0xBA;
    sector[13] = packStuffing;

    const size_t pesOff     = 14U + static_cast<size_t>(packStuffing & 0x07U);
    const size_t ps1HdrLen  = 4U + extraHeader.size();
    const size_t pesPayload = 3U + ps1HdrLen + payload.size();

    sector[pesOff + 0] = 0x00;
    sector[pesOff + 1] = 0x00;
    sector[pesOff + 2] = 0x01;
    sector[pesOff + 3] = kPesPrivateStream1;
    sector[pesOff + 4] = static_cast<uint8_t>((pesPayload >> 8U) & 0xFFU);
    sector[pesOff + 5] = static_cast<uint8_t>(pesPayload & 0xFFU);
    sector[pesOff + 6] = 0x80;
    sector[pesOff + 7] = 0x00;
    sector[pesOff + 8] = 0x00;

    const size_t ps1Off = pesOff + 9U;
    sector[ps1Off + 0]  = subStreamId;
    sector[ps1Off + 1]  = 0x00;
    sector[ps1Off + 2]  = 0x00;
    sector[ps1Off + 3]  = static_cast<uint8_t>(extraHeader.size());
    if(!extraHeader.empty()) {
        std::memcpy(sector.data() + ps1Off + 4U, extraHeader.data(), extraHeader.size());
    }
    if(!payload.empty()) {
        std::memcpy(sector.data() + ps1Off + ps1HdrLen, payload.data(), payload.size());
    }
    return sector;
}

std::array<uint8_t, 9> makeLpcmExtraHeader(LpcmHeaderSpec spec)
{
    std::array<uint8_t, 9> hdr{};
    hdr[0] = 0x00;
    hdr[1] = 0x05; // first_audio_frame = 5
    hdr[3] = static_cast<uint8_t>((static_cast<uint32_t>(spec.g1BitsCode) << 4U) | (spec.g2BitsCode & 0x0FU));
    hdr[4] = static_cast<uint8_t>((static_cast<uint32_t>(spec.g1RateCode) << 4U) | (spec.g2RateCode & 0x0FU));
    hdr[6] = spec.chAssign;
    hdr[8] = spec.cci;
    return hdr;
}

std::vector<int16_t> toS16Vec(const std::vector<uint8_t>& bytes)
{
    std::vector<int16_t> out(bytes.size() / sizeof(int16_t));
    if(!out.empty()) {
        std::memcpy(out.data(), bytes.data(), out.size() * sizeof(int16_t));
    }
    return out;
}

std::vector<int32_t> toS32Vec(const std::vector<uint8_t>& bytes)
{
    std::vector<int32_t> out(bytes.size() / sizeof(int32_t));
    if(!out.empty()) {
        std::memcpy(out.data(), bytes.data(), out.size() * sizeof(int32_t));
    }
    return out;
}

TEST(Ps1Test, ExtractsPcmAndMlpAndDropsForeignSubstreams)
{
    const auto lpcmHdr = makeLpcmExtraHeader(
        {.g1BitsCode = 2, .g2BitsCode = 0, .g1RateCode = 1, .g2RateCode = 0, .chAssign = 1, .cci = 0x3C});
    const std::array<uint8_t, 6> pcmPayload{1, 2, 3, 4, 5, 6};
    const auto pcmSector = makePs1Sector(0xA0, lpcmHdr, pcmPayload, 2);

    std::vector<uint8_t> out;
    Ps1HeaderInfo hdrInfo;
    EXPECT_EQ(extractPs1FromSector(pcmSector, out, &hdrInfo), pcmPayload.size());
    EXPECT_EQ(out, std::vector<uint8_t>(pcmPayload.begin(), pcmPayload.end()));
    EXPECT_EQ(hdrInfo.streamId, StreamId::Pcm);
    ASSERT_TRUE(hdrInfo.lpcmHeader.has_value());
    EXPECT_EQ(hdrInfo.lpcmHeader->firstAudioFrame, 5U);
    EXPECT_EQ(hdrInfo.lpcmHeader->group1BitsCode, 2U);
    EXPECT_EQ(hdrInfo.lpcmHeader->group1SampleRateCode, 1U);
    EXPECT_EQ(hdrInfo.lpcmHeader->channelAssignment, 1U);
    EXPECT_EQ(hdrInfo.lpcmHeader->cci, 0x3CU);

    // Foreign substream (e.g. 0x80 AC-3) must be silently dropped!
    const std::array<uint8_t, 4> foreignPayload{0xDE, 0xAD, 0xBE, 0xEF};
    const auto foreignSector = makePs1Sector(0x80, {}, foreignPayload);
    std::vector<uint8_t> foreignOut;
    Ps1HeaderInfo foreignHdr;
    EXPECT_EQ(extractPs1FromSector(foreignSector, foreignOut, &foreignHdr), 0U);
    EXPECT_TRUE(foreignOut.empty());
    EXPECT_FALSE(foreignHdr.valid());

    // MLP substream 0xA1
    const std::array<uint8_t, 5> mlpExtra{0, 0, 0, 0, 0};
    const std::array<uint8_t, 4> mlpPayload{0xF8, 0x72, 0x6F, 0xBB};
    const auto mlpSector = makePs1Sector(0xA1, mlpExtra, mlpPayload);
    std::vector<uint8_t> mlpOut;
    Ps1HeaderInfo mlpHdr;
    EXPECT_EQ(extractPs1FromSector(mlpSector, mlpOut, &mlpHdr), mlpPayload.size());
    EXPECT_EQ(mlpHdr.streamId, StreamId::Mlp);

    // Truncated PES length past sector boundary -> ignored safely
    auto badSector    = pcmSector;
    badSector[16 + 4] = 0x7F;
    badSector[16 + 5] = 0xFF;
    std::vector<uint8_t> badOut;
    EXPECT_EQ(extractPs1FromSector(badSector, badOut), 0U);
    EXPECT_TRUE(badOut.empty());
}

TEST(LpcmTest, Unpacks16BitStereo)
{
    const auto hdr  = makeLpcmExtraHeader({.chAssign = 1}); // 16/48 stereo
    const auto info = LpcmDecoder::probe(hdr);
    ASSERT_TRUE(info.has_value());
    EXPECT_EQ(info->group1Bits, 16U);
    EXPECT_EQ(info->group1SampleRate, 48000U);
    EXPECT_EQ(info->totalChannels(), 2U);

    LpcmDecoder dec;
    ASSERT_TRUE(dec.init(*info, false));
    EXPECT_EQ(dec.outputFormat().sampleFormat, SampleFormat::S16);

    // 2 samples × 2 channels = 8 bytes BE: [0x1234, -0x0002 (0xFFFE), 0x7FFF, -0x8000 (0x8000)]
    const std::vector<uint8_t> raw{0x12, 0x34, 0xFF, 0xFE, 0x7F, 0xFF, 0x80, 0x00};
    std::vector<uint8_t> pcm;
    EXPECT_EQ(dec.decode(raw, pcm), raw.size());
    const auto s16 = toS16Vec(pcm);
    ASSERT_EQ(s16.size(), 4U);
    EXPECT_EQ(s16[0], 0x1234);
    EXPECT_EQ(s16[1], -2);
    EXPECT_EQ(s16[2], 32767);
    EXPECT_EQ(s16[3], -32768);
}

TEST(LpcmTest, Unpacks20BitGroup1AndGroup2HighNibbleRegression)
{
    // channel_assignment = 7: G1 = [Lf, Rf] (2ch), G2 = [C] (1ch)
    // Both G1 and G2 are 20-bit, 48 kHz -> tests Group 2 20-bit bits 15..12 alignment!
    const auto hdr  = makeLpcmExtraHeader({.g1BitsCode = 1, .g2BitsCode = 1, .chAssign = 7});
    const auto info = LpcmDecoder::probe(hdr);
    ASSERT_TRUE(info.has_value());
    EXPECT_EQ(info->group1Bits, 20U);
    EXPECT_EQ(info->group2Bits, 20U);

    LpcmDecoder dec;
    ASSERT_TRUE(dec.init(*info, false));
    EXPECT_EQ(dec.outputFormat().sampleFormat, SampleFormat::S24In32);

    const std::vector<uint8_t> raw{
        // G2 (5 bytes)
        0x11,
        0x22,
        0x33,
        0x44,
        0xAB,
        // G1 (10 bytes)
        0x01,
        0x02,
        0x03,
        0x04,
        0x05,
        0x06,
        0x07,
        0x08,
        0x12,
        0x34,
    };

    std::vector<uint8_t> pcm;
    EXPECT_EQ(dec.decode(raw, pcm), raw.size());
    const auto s32 = toS32Vec(pcm);
    ASSERT_EQ(s32.size(), 6U);

    // Frame 0: [G1_s0L, G1_s0R, G2_s0]
    EXPECT_EQ(static_cast<uint32_t>(s32[0]), 0x01021000U);
    EXPECT_EQ(static_cast<uint32_t>(s32[1]), 0x03042000U);
    EXPECT_EQ(static_cast<uint32_t>(s32[2]), 0x1122A000U);
    // Frame 1: [G1_s1L, G1_s1R, G2_s1]
    EXPECT_EQ(static_cast<uint32_t>(s32[3]), 0x05063000U);
    EXPECT_EQ(static_cast<uint32_t>(s32[4]), 0x07084000U);
    EXPECT_EQ(static_cast<uint32_t>(s32[5]), 0x3344B000U);

    for(const int32_t sample : s32) {
        EXPECT_EQ(static_cast<uint32_t>(sample) & 0x00000FFFU, 0U);
    }
}

TEST(LpcmTest, Unpacks24BitWithG2Repeat96Over48AndChannelReorder18To20)
{
    // channel_assignment = 20: G1 = [Lf, Rf, Ls, Rs] (24/96), G2 = [C, LFE] (16/48)
    const auto hdr
        = makeLpcmExtraHeader({.g1BitsCode = 2, .g2BitsCode = 0, .g1RateCode = 1, .g2RateCode = 0, .chAssign = 20});
    const auto info = LpcmDecoder::probe(hdr);
    ASSERT_TRUE(info.has_value());
    EXPECT_EQ(info->defaultTitle(), "Lf-Rf-Ls-Rs 24/96000 + C-LFE 16/48000");

    LpcmDecoder dec;
    ASSERT_TRUE(dec.init(*info, false));
    const ChannelLayout expected51{
        ChannelPosition::FrontLeft, ChannelPosition::FrontRight, ChannelPosition::FrontCenter,
        ChannelPosition::LFE,       ChannelPosition::BackLeft,   ChannelPosition::BackRight,
    };
    EXPECT_EQ(dec.outputFormat().channelLayout, expected51);

    std::vector<uint8_t> raw;
    const std::array<uint8_t, 8> g2{0x01, 0x00, 0x02, 0x00, 0x03, 0x00, 0x04, 0x00};
    raw.insert(raw.end(), g2.begin(), g2.end());

    const auto appendG1Pack = [&](uint8_t tagBase) {
        for(uint8_t i = 0; i < 8; ++i) {
            raw.push_back(static_cast<uint8_t>(tagBase + i));
            raw.push_back(0x00);
        }
        for(uint8_t i = 0; i < 8; ++i) {
            raw.push_back(0xAA);
        }
    };
    appendG1Pack(0x10);
    appendG1Pack(0x20);

    std::vector<uint8_t> pcm;
    EXPECT_EQ(dec.decode(raw, pcm), raw.size());
    const auto s32 = toS32Vec(pcm);
    ASSERT_EQ(s32.size(), 24U);

    // Frame 0 (Pack 0 s0 + G2 s0), reordered [Lf, Rf, C, LFE, Ls, Rs]
    EXPECT_EQ(static_cast<uint32_t>(s32[0]), 0x1000AA00U);
    EXPECT_EQ(static_cast<uint32_t>(s32[1]), 0x1100AA00U);
    EXPECT_EQ(static_cast<uint32_t>(s32[2]), 0x01000000U);
    EXPECT_EQ(static_cast<uint32_t>(s32[3]), 0x02000000U);
    EXPECT_EQ(static_cast<uint32_t>(s32[4]), 0x1200AA00U);
    EXPECT_EQ(static_cast<uint32_t>(s32[5]), 0x1300AA00U);

    // Frame 2 (Pack 1 s0 + REPEATED G2 s0!)
    EXPECT_EQ(static_cast<uint32_t>(s32[12]), 0x2000AA00U);
    EXPECT_EQ(static_cast<uint32_t>(s32[13]), 0x2100AA00U);
    EXPECT_EQ(static_cast<uint32_t>(s32[14]), 0x01000000U);
    EXPECT_EQ(static_cast<uint32_t>(s32[15]), 0x02000000U);
    EXPECT_EQ(static_cast<uint32_t>(s32[16]), 0x2200AA00U);
    EXPECT_EQ(static_cast<uint32_t>(s32[17]), 0x2300AA00U);

    // Frame 3 (Pack 1 s1 + REPEATED G2 s1!)
    EXPECT_EQ(static_cast<uint32_t>(s32[20]), 0x03000000U);
    EXPECT_EQ(static_cast<uint32_t>(s32[21]), 0x04000000U);

    // Explicit sample-level reorder assertions for channel_arrangement 18 ([Lf,Rf,LFE,Ls,Rs]) and 19 ([Lf,Rf,C,Ls,Rs])
    for(const uint8_t arr : {uint8_t{18}, uint8_t{19}}) {
        const auto info5 = LpcmDecoder::probe(makeLpcmExtraHeader({.chAssign = arr}));
        ASSERT_TRUE(info5.has_value());
        LpcmDecoder dec5;
        ASSERT_TRUE(dec5.init(*info5, false));
        // G2 (1ch, 2 samples: 0x0050, 0x0060) before G1 (4ch, 2 samples: [1,2,3,4], [5,6,7,8])
        const std::vector<uint8_t> raw5{
            0x00, 0x50, 0x00, 0x60,                         // G2
            0x00, 0x01, 0x00, 0x02, 0x00, 0x03, 0x00, 0x04, // G1 s0
            0x00, 0x05, 0x00, 0x06, 0x00, 0x07, 0x00, 0x08, // G1 s1
        };
        std::vector<uint8_t> pcm5;
        ASSERT_EQ(dec5.decode(raw5, pcm5), raw5.size());
        const auto s16 = toS16Vec(pcm5);
        ASSERT_EQ(s16.size(), 10U);
        // Frame 0 reordered: [Lf=1, Rf=2, G2=0x50, Ls=3, Rs=4]
        EXPECT_EQ(s16[0], 1);
        EXPECT_EQ(s16[1], 2);
        EXPECT_EQ(s16[2], 0x50);
        EXPECT_EQ(s16[3], 3);
        EXPECT_EQ(s16[4], 4);
        // Frame 1 reordered: [Lf=5, Rf=6, G2=0x60, Ls=7, Rs=8]
        EXPECT_EQ(s16[5], 5);
        EXPECT_EQ(s16[6], 6);
        EXPECT_EQ(s16[7], 0x60);
        EXPECT_EQ(s16[8], 7);
        EXPECT_EQ(s16[9], 8);
    }
}

TEST(LpcmTest, All21ChannelMappingsAndValidation)
{
    for(uint8_t arr = 0; arr < 21U; ++arr) {
        const auto hdr  = makeLpcmExtraHeader({.chAssign = arr});
        const auto info = LpcmDecoder::probe(hdr);
        ASSERT_TRUE(info.has_value()) << "arrangement=" << static_cast<int>(arr);
        const auto layout = info->channelLayout(false);
        EXPECT_EQ(layout.size(), info->totalChannels());
    }

    EXPECT_FALSE(LpcmDecoder::probe(makeLpcmExtraHeader({.chAssign = 21})).has_value());
    EXPECT_FALSE(LpcmDecoder::probe(makeLpcmExtraHeader({.chAssign = 33})).has_value());
    EXPECT_FALSE(LpcmDecoder::probe(makeLpcmExtraHeader({.g1BitsCode = 3, .chAssign = 1})).has_value());
    EXPECT_FALSE(
        LpcmDecoder::probe(makeLpcmExtraHeader({.g1BitsCode = 0, .g2BitsCode = 2, .chAssign = 7})).has_value());
    EXPECT_FALSE(
        LpcmDecoder::probe(
            makeLpcmExtraHeader({.g1BitsCode = 2, .g2BitsCode = 2, .g1RateCode = 0, .g2RateCode = 1, .chAssign = 7}))
            .has_value());

    // LpcmDecoder::init rejects missing ATSI matrix on downmix and mismatched channel counts
    auto stereoInfo = LpcmDecoder::probe(makeLpcmExtraHeader({.chAssign = 1}));
    ASSERT_TRUE(stereoInfo.has_value());
    LpcmDecoder dec;
    EXPECT_FALSE(dec.init(*stereoInfo, true, std::nullopt));
    stereoInfo->group1Channels = 6;
    EXPECT_FALSE(dec.init(*stereoInfo, false));
}

TEST(LpcmTest, AtsyMatrixDownmixUnbiasedRoundingAndMonoSafe)
{
    const auto monoHdr  = makeLpcmExtraHeader({.chAssign = 0}); // 16/48 mono
    const auto monoInfo = LpcmDecoder::probe(monoHdr);
    ASSERT_TRUE(monoInfo.has_value());

    DownmixMatrix mat{};
    mat.coef[0][0] = 0.5;
    mat.coef[0][1] = -0.5;

    LpcmDecoder dec;
    ASSERT_TRUE(dec.init(*monoInfo, true, mat));
    EXPECT_EQ(dec.outputFormat().channels, 2U);
    EXPECT_EQ(dec.outputFormat().channelLayout,
              (ChannelLayout{ChannelPosition::FrontLeft, ChannelPosition::FrontRight}));

    const std::vector<uint8_t> rawMono{0x00, 0x01, 0xFF, 0xFF};
    std::vector<uint8_t> pcm;
    EXPECT_EQ(dec.decode(rawMono, pcm), rawMono.size());
    const auto s16 = toS16Vec(pcm);
    ASSERT_EQ(s16.size(), 4U);
    EXPECT_EQ(s16[0], 1);
    EXPECT_EQ(s16[1], -1);
    EXPECT_EQ(s16[2], -1);
    EXPECT_EQ(s16[3], 1);

    const auto hdr24  = makeLpcmExtraHeader({.g1BitsCode = 2, .chAssign = 1}); // 24/48 stereo
    const auto info24 = LpcmDecoder::probe(hdr24);
    ASSERT_TRUE(info24.has_value());

    DownmixMatrix clampMat{};
    clampMat.coef[0][0] = 1.0;
    clampMat.coef[1][0] = 1.0;
    clampMat.coef[0][1] = -1.0;
    clampMat.coef[1][1] = -1.0;

    LpcmDecoder dec24;
    ASSERT_TRUE(dec24.init(*info24, true, clampMat));
    const std::vector<uint8_t> raw24{
        0x7F, 0xFF, 0x7F, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x01, 0x00,
    };
    std::vector<uint8_t> pcm24;
    EXPECT_EQ(dec24.decode(raw24, pcm24), raw24.size());
    const auto s32 = toS32Vec(pcm24);
    ASSERT_EQ(s32.size(), 4U);
    EXPECT_EQ(static_cast<uint32_t>(s32[0]), 0x7FFFFF00U);
    EXPECT_EQ(static_cast<uint32_t>(s32[1]), 0x80000000U);
    EXPECT_EQ(static_cast<uint32_t>(s32[2]), 0x00000100U);
    EXPECT_EQ(static_cast<uint32_t>(s32[3]), 0xFFFFFF00U);
    for(const int32_t v : s32) {
        EXPECT_EQ(static_cast<uint32_t>(v) & 0xFFU, 0U);
    }
}

} // namespace
