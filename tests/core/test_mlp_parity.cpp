#include "core/dvda_mlp.h"

#include <gtest/gtest.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

using namespace dvda;

// Minimal self-contained SHA-256 for bit-exact PCM parity verification.
std::string sha256Hex(std::span<const uint8_t> data)
{
    static constexpr std::array<uint32_t, 64> kK = {
        0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
        0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
        0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
        0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
        0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
        0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
        0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
        0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
    };

    const auto rotr = [](uint32_t x, uint32_t n) noexcept -> uint32_t {
        return (x >> n) | (x << (32U - n));
    };

    std::array<uint32_t, 8> h = {
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU, 0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U,
    };

    std::vector<uint8_t> msg(data.begin(), data.end());
    const uint64_t bitLen = static_cast<uint64_t>(data.size()) * 8ULL;
    msg.push_back(0x80U);
    while((msg.size() % 64U) != 56U) {
        msg.push_back(0x00U);
    }
    for(int shift = 56; shift >= 0; shift -= 8) {
        msg.push_back(static_cast<uint8_t>((bitLen >> static_cast<unsigned>(shift)) & 0xFFU));
    }

    std::array<uint32_t, 64> w{};
    for(size_t off = 0; off < msg.size(); off += 64U) {
        for(size_t i = 0; i < 16U; ++i) {
            const size_t p = off + (i * 4U);
            w[i]           = (static_cast<uint32_t>(msg[p]) << 24U) | (static_cast<uint32_t>(msg[p + 1]) << 16U)
                           | (static_cast<uint32_t>(msg[p + 2]) << 8U) | static_cast<uint32_t>(msg[p + 3]);
        }
        for(size_t i = 16U; i < 64U; ++i) {
            const uint32_t s0 = rotr(w[i - 15], 7U) ^ rotr(w[i - 15], 18U) ^ (w[i - 15] >> 3U);
            const uint32_t s1 = rotr(w[i - 2], 17U) ^ rotr(w[i - 2], 19U) ^ (w[i - 2] >> 10U);
            w[i]              = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0];
        uint32_t b = h[1];
        uint32_t c = h[2];
        uint32_t d = h[3];
        uint32_t e = h[4];
        uint32_t f = h[5];
        uint32_t g = h[6];
        uint32_t k = h[7];
        for(size_t i = 0; i < 64U; ++i) {
            const uint32_t s1    = rotr(e, 6U) ^ rotr(e, 11U) ^ rotr(e, 25U);
            const uint32_t ch    = (e & f) ^ ((~e) & g);
            const uint32_t temp1 = k + s1 + ch + kK[i] + w[i];
            const uint32_t s0    = rotr(a, 2U) ^ rotr(a, 13U) ^ rotr(a, 22U);
            const uint32_t maj   = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t temp2 = s0 + maj;
            k                    = g;
            g                    = f;
            f                    = e;
            e                    = d + temp1;
            d                    = c;
            c                    = b;
            b                    = a;
            a                    = temp1 + temp2;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
        h[5] += f;
        h[6] += g;
        h[7] += k;
    }

    std::string hex;
    hex.reserve(64);
    static constexpr char kDigits[] = "0123456789abcdef";
    for(const uint32_t word : h) {
        for(int shift = 28; shift >= 0; shift -= 4) {
            hex.push_back(kDigits[(word >> static_cast<unsigned>(shift)) & 0x0FU]);
        }
    }
    return hex;
}

struct BitField
{
    uint32_t value{0};
    size_t width{0};
};

class BitWriter
{
public:
    void write(BitField field)
    {
        for(size_t i = 0; i < field.width; ++i) {
            const size_t bitIdx = m_bitPos % 8U;
            if(bitIdx == 0U) {
                m_bytes.push_back(0U);
            }
            const size_t shift = field.width - 1U - i;
            const uint32_t bit = (shift < 32U) ? ((field.value >> shift) & 1U) : 0U;
            m_bytes.back() |= static_cast<uint8_t>(bit << (7U - bitIdx));
            ++m_bitPos;
        }
    }

    void writeZeros(size_t count)
    {
        write({.value = 0U, .width = count});
    }

    [[nodiscard]] std::vector<uint8_t> takeBytes()
    {
        return std::move(m_bytes);
    }

private:
    std::vector<uint8_t> m_bytes;
    size_t m_bitPos{0};
};

// Runs an executable without using system() or popen().
bool runProcessCaptureStdout(const std::vector<std::string>& args, std::vector<uint8_t>& stdoutOut)
{
    stdoutOut.clear();
    int pipeFds[2] = {-1, -1};
    if(::pipe(pipeFds) != 0) {
        return false;
    }

    const pid_t pid = ::fork();
    if(pid < 0) {
        ::close(pipeFds[0]);
        ::close(pipeFds[1]);
        return false;
    }

    if(pid == 0) {
        ::close(pipeFds[0]);
        ::dup2(pipeFds[1], STDOUT_FILENO);
        ::close(pipeFds[1]);

        std::vector<std::string> mutableArgs = args;
        std::vector<char*> argv;
        argv.reserve(mutableArgs.size() + 1U);
        for(auto& s : mutableArgs) {
            argv.push_back(s.data());
        }
        argv.push_back(nullptr);
        ::execvp(argv[0], argv.data());
        ::_exit(127);
    }

    ::close(pipeFds[1]);
    std::array<uint8_t, 4096> buf{};
    while(true) {
        const ssize_t n = ::read(pipeFds[0], buf.data(), buf.size());
        if(n < 0) {
            if(errno == EINTR) {
                continue;
            }
            break;
        }
        if(n == 0) {
            break;
        }
        stdoutOut.insert(stdoutOut.end(), buf.begin(), buf.begin() + n);
    }
    ::close(pipeFds[0]);

    int status = 0;
    while(::waitpid(pid, &status, 0) < 0) {
        if(errno != EINTR) {
            return false;
        }
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

std::vector<uint8_t> readFileBytes(const std::filesystem::path& path)
{
    std::ifstream ifs(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>()};
}

std::vector<uint8_t> decodeWithMlpDecoder(std::span<const uint8_t> bitstream, bool downmix, PcmFormat& formatOut)
{
    const auto info = MlpDecoder::probe(bitstream);
    EXPECT_TRUE(info.has_value());
    if(!info) {
        return {};
    }

    MlpDecoder dec;
    EXPECT_TRUE(dec.init(*info, downmix));

    std::vector<uint8_t> pcm;
    size_t pos              = info->syncOffset;
    constexpr size_t kChunk = 1024;
    while(pos < bitstream.size()) {
        const size_t len = std::min(kChunk, bitstream.size() - pos);
        const auto res   = dec.decode(bitstream.subspan(pos, len), pcm, formatOut);
        EXPECT_NE(res.status, MlpDecodeStatus::Error);
        pos += res.bytesConsumed;
        if(res.bytesConsumed == 0U) {
            break;
        }
    }
    EXPECT_TRUE(dec.drain(pcm, formatOut));
    return pcm;
}

TEST(MlpHeaderTest, ParsesMlp51AndRejectsInvalidChannelArrangement)
{
    BitWriter bw;
    bw.write({.value = 0xF8726FU, .width = 24});
    bw.write({.value = 0xBBU, .width = 8});    // MLP
    bw.write({.value = 2U, .width = 4});       // g1_bits = 24
    bw.write({.value = 2U, .width = 4});       // g2_bits = 24
    bw.write({.value = 2U, .width = 4});       // g1_rate = 192000
    bw.write({.value = 0U, .width = 4});       // g2_rate = 48000
    bw.writeZeros(11);                         // skip
    bw.write({.value = 20U, .width = 5});      // ch_arr = 20 (5.1)
    bw.writeZeros(48);                         // skip 48 bits
    bw.write({.value = 1U, .width = 1});       // is_vbr = 1
    bw.write({.value = 0x7FFFU, .width = 15}); // max 15-bit peak bitrate -> tests 64-bit math
    bw.write({.value = 2U, .width = 4});       // num_substreams = 2 -> can_downmix = true
    bw.writeZeros(2 + 2 + 8 + 80);             // pad to 28 bytes

    auto syncBytes = bw.takeBytes();
    ASSERT_GE(syncBytes.size(), 28U);
    const uint16_t crc = computeMlpChecksum16(std::span<const uint8_t>(syncBytes.data(), 26U));
    syncBytes[26]      = static_cast<uint8_t>((static_cast<uint32_t>(crc) >> 8U) & 0xFFU);
    syncBytes[27]      = static_cast<uint8_t>(crc & 0xFFU);

    const auto hdr = parseMajorSyncHeader(syncBytes);
    ASSERT_TRUE(hdr.has_value());
    EXPECT_EQ(hdr->streamType, MlpStreamType::Mlp);
    EXPECT_EQ(hdr->group1Bits, 24U);
    EXPECT_EQ(hdr->group2Bits, 24U);
    EXPECT_EQ(hdr->group1SampleRate, 192000U);
    EXPECT_EQ(hdr->group2SampleRate, 48000U);
    EXPECT_EQ(hdr->channelArrangement, 20U);
    EXPECT_EQ(hdr->group1Channels, 4U);
    EXPECT_EQ(hdr->group2Channels, 2U);
    EXPECT_TRUE(hdr->isVbr);
    EXPECT_TRUE(hdr->canDownmix);
    EXPECT_FALSE(hdr->isAtmos);
    const uint64_t expectedPeak = ((0x7FFFULL * 192000ULL) + 8ULL) >> 4U;
    EXPECT_EQ(hdr->peakBitrate, expectedPeak);

    // Corrupt CRC-16 must be rejected (C5)
    auto badCrc = syncBytes;
    badCrc[27] ^= 0x01U;
    EXPECT_FALSE(parseMajorSyncHeader(badCrc).has_value());

    // Invalid channel arrangement (21) with valid CRC must still be rejected
    auto badBytes     = syncBytes;
    badBytes[7]       = static_cast<uint8_t>((badBytes[7] & 0xE0U) | 21U);
    const uint16_t bc = computeMlpChecksum16(std::span<const uint8_t>(badBytes.data(), 26U));
    badBytes[26]      = static_cast<uint8_t>((static_cast<uint32_t>(bc) >> 8U) & 0xFFU);
    badBytes[27]      = static_cast<uint8_t>(bc & 0xFFU);
    EXPECT_FALSE(parseMajorSyncHeader(badBytes).has_value());

    // Single-group multichannel MLP (g2_bits=0xF, g2_rate=0xF) must not emit "0/0" in defaultTitle()
    StreamInfo singleGroupMlp;
    singleGroupMlp.streamId           = StreamId::Mlp;
    singleGroupMlp.mlpStreamType      = MlpStreamType::Mlp;
    singleGroupMlp.channelArrangement = 12;
    singleGroupMlp.group1Channels     = 2;
    singleGroupMlp.group1Bits         = 24;
    singleGroupMlp.group1SampleRate   = 48000;
    singleGroupMlp.group2Channels     = 4;
    singleGroupMlp.group2Bits         = 0;
    singleGroupMlp.group2SampleRate   = 0;
    EXPECT_EQ(singleGroupMlp.defaultTitle(), "Lf-Rf 24/48000 + C-LFE-Ls-Rs 24/48000");
}

TEST(MlpHeaderTest, ParsesTrueHd13BitStream2AndAtmosFlag)
{
    BitWriter bw;
    bw.write({.value = 0xF8726FU, .width = 24});
    bw.write({.value = 0xBAU, .width = 8});    // TrueHD
    bw.write({.value = 0U, .width = 4});       // 48000 Hz
    bw.writeZeros(4 + 2 + 2);                  // skip + mod0 + mod1
    bw.write({.value = 0x0FU, .width = 5});    // stream1 5.1 (6ch)
    bw.writeZeros(2);                          // mod2
    bw.write({.value = 0x004FU, .width = 13}); // stream2 7.1 (8ch)
    bw.writeZeros(48);
    bw.write({.value = 1U, .width = 1});     // is_vbr
    bw.write({.value = 1000U, .width = 15}); // peak
    bw.write({.value = 4U, .width = 4});     // num_substreams = 4
    bw.writeZeros(2);
    bw.write({.value = 1U, .width = 2});    // extended_substream_info
    bw.write({.value = 0x80U, .width = 8}); // substream_info bit 7 == 1 -> Atmos!
    bw.writeZeros(80);                      // pad to 28 bytes

    auto syncBytes     = bw.takeBytes();
    const uint16_t crc = computeMlpChecksum16(std::span<const uint8_t>(syncBytes.data(), 26U));
    syncBytes[26]      = static_cast<uint8_t>((static_cast<uint32_t>(crc) >> 8U) & 0xFFU);
    syncBytes[27]      = static_cast<uint8_t>(crc & 0xFFU);

    const auto hdr = parseMajorSyncHeader(syncBytes);
    ASSERT_TRUE(hdr.has_value());
    EXPECT_EQ(hdr->streamType, MlpStreamType::TrueHd);
    EXPECT_EQ(hdr->trueHdStream1ChanMap, 0x0FU);
    EXPECT_EQ(hdr->trueHdStream2ChanMap, 0x004FU);
    EXPECT_EQ(hdr->channelArrangement, 0x004FU);
    EXPECT_EQ(hdr->group1Channels, 8U);
    EXPECT_TRUE(hdr->isAtmos);
    EXPECT_TRUE(hdr->canDownmix);

    auto badCrc = syncBytes;
    badCrc[26] ^= 0x80U;
    EXPECT_FALSE(parseMajorSyncHeader(badCrc).has_value());

    auto truncExt = syncBytes;
    truncExt[25]  = 1U;
    truncExt[26]  = 0x20U; // 2 extensions -> needs 34 bytes
    EXPECT_FALSE(parseMajorSyncHeader(truncExt).has_value());
}

TEST(MlpHeaderTest, TrueHdChannelLayoutMatchesFfmpegOrderAndHasNoDuplicates)
{
    const auto makeTrueHdInfo = [](uint16_t chanMap) {
        StreamInfo info;
        info.streamId           = StreamId::Mlp;
        info.mlpStreamType      = MlpStreamType::TrueHd;
        info.channelArrangement = chanMap;
        info.group1Bits         = 24U;
        info.group1SampleRate   = 48000U;
        uint8_t channels        = 0U;
        for(size_t bit = 0; bit < kTrueHdTable.size(); ++bit) {
            if((chanMap & (1U << bit)) != 0U) {
                channels = static_cast<uint8_t>(channels + kTrueHdTable[bit].channels);
            }
        }
        info.group1Channels = channels;
        info.canDownmix     = true;
        return info;
    };

    // 5.1 TrueHD (0x000F): FL, FR, FC, LFE, SL, SR
    {
        const auto info = makeTrueHdInfo(0x000FU);
        EXPECT_EQ(info.channelLayout(false), (ChannelLayout{
                                                 ChannelPosition::FrontLeft,
                                                 ChannelPosition::FrontRight,
                                                 ChannelPosition::FrontCenter,
                                                 ChannelPosition::LFE,
                                                 ChannelPosition::SideLeft,
                                                 ChannelPosition::SideRight,
                                             }));
    }

    // 7.1 TrueHD (0x004F): canonical FFmpeg AVChannel order places BackLeft/BackRight before SideLeft/SideRight.
    {
        const auto info = makeTrueHdInfo(0x004FU);
        EXPECT_EQ(info.channelLayout(false), (ChannelLayout{
                                                 ChannelPosition::FrontLeft,
                                                 ChannelPosition::FrontRight,
                                                 ChannelPosition::FrontCenter,
                                                 ChannelPosition::LFE,
                                                 ChannelPosition::BackLeft,
                                                 ChannelPosition::BackRight,
                                                 ChannelPosition::SideLeft,
                                                 ChannelPosition::SideRight,
                                             }));
        EXPECT_EQ(info.channelLayout(true), (ChannelLayout{ChannelPosition::FrontLeft, ChannelPosition::FrontRight}));
        EXPECT_EQ(info.defaultTitle(), "L-R-C-LFE-Ls-Rs-Lrs-Rrs 24/48000");
    }

    // 7.1 + Front Height (Lvh/Rvh + Cvh = 0x085F): TFL, TFC, TFR sorted in canonical AVChannel order.
    {
        const auto info = makeTrueHdInfo(0x085FU);
        EXPECT_EQ(info.channelLayout(false), (ChannelLayout{
                                                 ChannelPosition::FrontLeft,
                                                 ChannelPosition::FrontRight,
                                                 ChannelPosition::FrontCenter,
                                                 ChannelPosition::LFE,
                                                 ChannelPosition::BackLeft,
                                                 ChannelPosition::BackRight,
                                                 ChannelPosition::SideLeft,
                                                 ChannelPosition::SideRight,
                                                 ChannelPosition::TopFrontLeft,
                                                 ChannelPosition::TopFrontCenter,
                                                 ChannelPosition::TopFrontRight,
                                             }));
    }

    // Extended layout with Ls/Rs + Lsd/Rsd + Lw/Rw (0x064F): Lsd/Rsd and Lw/Rw emit UnknownPosition
    // instead of duplicating SideLeft/SideRight.
    {
        const auto info   = makeTrueHdInfo(0x064FU);
        const auto layout = info.channelLayout(false);
        EXPECT_EQ(layout, (ChannelLayout{
                              ChannelPosition::FrontLeft,
                              ChannelPosition::FrontRight,
                              ChannelPosition::FrontCenter,
                              ChannelPosition::LFE,
                              ChannelPosition::BackLeft,
                              ChannelPosition::BackRight,
                              ChannelPosition::SideLeft,
                              ChannelPosition::SideRight,
                              ChannelPosition::UnknownPosition,
                              ChannelPosition::UnknownPosition,
                              ChannelPosition::UnknownPosition,
                              ChannelPosition::UnknownPosition,
                          }));
    }

    // Full 13-bit TrueHD channel map (0x1FFF): 20 channels, zero duplicate known channel positions.
    {
        const auto info   = makeTrueHdInfo(0x1FFFU);
        const auto layout = info.channelLayout(false);
        EXPECT_EQ(layout.size(), 20U);
        for(size_t i = 0; i < layout.size(); ++i) {
            if(layout[i] == ChannelPosition::UnknownPosition) {
                continue;
            }
            for(size_t j = i + 1U; j < layout.size(); ++j) {
                EXPECT_NE(layout[i], layout[j]) << "Duplicate channel position at indices " << i << " and " << j;
            }
        }
    }
}

TEST(MlpParityTest, BitExactPcmParityAgainstSystemFfmpeg)
{
    const auto tempDir = std::filesystem::temp_directory_path() / ("dvda_mlp_parity_" + std::to_string(::getpid()));
    std::filesystem::create_directories(tempDir);

    struct ScopedDirCleanup
    {
        std::filesystem::path dir;
        ~ScopedDirCleanup()
        {
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
        }
    };
    const ScopedDirCleanup cleanup{.dir = tempDir};

    struct CaseSpec
    {
        std::string name;
        std::string codec;
        std::string ext;
        std::string pcmFormat;
        std::string aformat;
        bool testDownmix{false};
    };

    const std::vector<CaseSpec> cases = {
        {
            .name        = "mlp_s16_51",
            .codec       = "mlp",
            .ext         = "mlp",
            .pcmFormat   = "s16le",
            .aformat     = "s16",
            .testDownmix = false,
        },
        {
            .name        = "mlp_s24_51",
            .codec       = "mlp",
            .ext         = "mlp",
            .pcmFormat   = "s32le",
            .aformat     = "s32",
            .testDownmix = false,
        },
        {
            .name        = "thd_s24_51_native",
            .codec       = "truehd",
            .ext         = "thd",
            .pcmFormat   = "s32le",
            .aformat     = "s32",
            .testDownmix = false,
        },
        {
            .name        = "thd_s24_51_downmix",
            .codec       = "truehd",
            .ext         = "thd",
            .pcmFormat   = "s32le",
            .aformat     = "s32",
            .testDownmix = true,
        },
    };

    for(const auto& c : cases) {
        const auto encodedPath = tempDir / (c.name + "." + c.ext);
        std::vector<uint8_t> ignoredOut;
        const std::vector<std::string> encodeCmd = {
            "ffmpeg",
            "-y",
            "-hide_banner",
            "-loglevel",
            "error",
            "-f",
            "lavfi",
            "-i",
            "sine=frequency=440:sample_rate=48000:duration=0.25",
            "-af",
            "pan=5.1|FL=c0|FR=0.8*c0|FC=0.5*c0|LFE=0.2*c0|BL=0.4*c0|BR=0.3*c0,aformat=sample_fmts=" + c.aformat,
            "-c:a",
            c.codec,
            "-strict",
            "-2",
            encodedPath.string(),
        };
        ASSERT_TRUE(runProcessCaptureStdout(encodeCmd, ignoredOut)) << "ffmpeg encode failed for " << c.name;

        const auto bitstream = readFileBytes(encodedPath);
        ASSERT_FALSE(bitstream.empty()) << c.name;

        std::vector<std::string> decodeCmd = {"ffmpeg", "-hide_banner", "-loglevel", "error"};
        if(c.testDownmix) {
            decodeCmd.emplace_back("-downmix");
            decodeCmd.emplace_back("stereo");
        }
        decodeCmd.emplace_back("-i");
        decodeCmd.emplace_back(encodedPath.string());
        decodeCmd.emplace_back("-f");
        decodeCmd.emplace_back(c.pcmFormat);
        decodeCmd.emplace_back("pipe:1");

        std::vector<uint8_t> ffmpegPcm;
        ASSERT_TRUE(runProcessCaptureStdout(decodeCmd, ffmpegPcm)) << "ffmpeg decode failed for " << c.name;
        ASSERT_FALSE(ffmpegPcm.empty()) << c.name;

        PcmFormat actualFmt;
        const auto corePcm = decodeWithMlpDecoder(bitstream, c.testDownmix, actualFmt);
        ASSERT_EQ(corePcm.size(), ffmpegPcm.size()) << c.name;
        EXPECT_EQ(sha256Hex(corePcm), sha256Hex(ffmpegPcm)) << "SHA-256 mismatch for " << c.name;

        EXPECT_EQ(actualFmt.sampleRate, 48000U);
        if(c.pcmFormat == "s16le") {
            EXPECT_EQ(actualFmt.sampleFormat, SampleFormat::S16);
        }
        else {
            EXPECT_EQ(actualFmt.sampleFormat, SampleFormat::S24In32);
        }
        if(c.testDownmix) {
            EXPECT_EQ(actualFmt.channels, 2U);
            EXPECT_EQ(actualFmt.channelLayout,
                      (ChannelLayout{ChannelPosition::FrontLeft, ChannelPosition::FrontRight}));
        }
        else {
            EXPECT_EQ(actualFmt.channels, 6U);
            EXPECT_EQ(actualFmt.channelLayout.size(), 6U);
        }
    }
}

TEST(MlpHardeningTest, ProbeSkipsFalseSyncCrcInstantVbrBitrateAndMidLoopFormatChange)
{
    const auto tempDir = std::filesystem::temp_directory_path() / ("dvda_mlp_harden_" + std::to_string(::getpid()));
    std::filesystem::create_directories(tempDir);
    struct ScopedDirCleanup
    {
        std::filesystem::path dir;
        ~ScopedDirCleanup()
        {
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
        }
    };
    const ScopedDirCleanup cleanup{.dir = tempDir};

    const auto mlpPath = tempDir / "stereo.mlp";
    const auto thdPath = tempDir / "surround.thd";
    std::vector<uint8_t> ignoredOut;
    ASSERT_TRUE(runProcessCaptureStdout({"ffmpeg", "-y", "-hide_banner", "-loglevel", "error", "-f", "lavfi", "-i",
                                         "sine=frequency=440:sample_rate=48000:duration=0.2", "-af",
                                         "aformat=sample_fmts=s16:channel_layouts=stereo", "-c:a", "mlp", "-strict",
                                         "-2", mlpPath.string()},
                                        ignoredOut));
    ASSERT_TRUE(runProcessCaptureStdout(
        {"ffmpeg", "-y", "-hide_banner", "-loglevel", "error", "-f", "lavfi", "-i",
         "sine=frequency=440:sample_rate=48000:duration=0.2", "-af",
         "pan=5.1|FL=c0|FR=0.8*c0|FC=0.5*c0|LFE=0.2*c0|BL=0.4*c0|BR=0.3*c0,aformat=sample_fmts=s32", "-c:a", "truehd",
         "-strict", "-2", thdPath.string()},
        ignoredOut));

    const auto mlpBytes = readFileBytes(mlpPath);
    const auto thdBytes = readFileBytes(thdPath);
    ASSERT_GT(mlpBytes.size(), 64U);
    ASSERT_GT(thdBytes.size(), 64U);

    // 1. C5: False sync prefix with invalid CRC before real MLP stream must be skipped by probe().
    std::vector<uint8_t> withFalseSync(48, 0x00);
    withFalseSync[4]  = 0xF8;
    withFalseSync[5]  = 0x72;
    withFalseSync[6]  = 0x6F;
    withFalseSync[7]  = 0xBB; // fake MLP sync with valid-looking fields but invalid CRC-16
    withFalseSync[8]  = 0x20; // g1=24, g2=16
    withFalseSync[9]  = 0x00; // 48kHz
    withFalseSync[11] = 0x01; // stereo
    withFalseSync[31] = 0xFF; // wrong CRC byte
    withFalseSync.insert(withFalseSync.end(), mlpBytes.begin(), mlpBytes.end());

    const auto probed = MlpDecoder::probe(withFalseSync);
    ASSERT_TRUE(probed.has_value());
    EXPECT_EQ(probed->syncOffset, 48U);
    EXPECT_EQ(probed->group1Bits, 16U);

    // findValidatedMajorSyncOffset must reject the bad-CRC sync at offset 0 and locate the real sync at offset 48.
    EXPECT_EQ(findMajorSyncOffset(withFalseSync, 0), std::optional<size_t>{0U});
    EXPECT_EQ(findValidatedMajorSyncOffset(withFalseSync, 0), std::optional<size_t>{48U});
    EXPECT_FALSE(findValidatedMajorSyncOffset(std::span<const uint8_t>(withFalseSync.data(), 48U), 0).has_value());

    // Simulate track tail lookahead: non-sync tail bytes + mid-tail false sync (bad CRC) + next track's real sync.
    std::vector<uint8_t> tailWithFalseSync(16, 0xA5);
    tailWithFalseSync.insert(tailWithFalseSync.end(), withFalseSync.begin(), withFalseSync.end());
    EXPECT_EQ(findMajorSyncOffset(tailWithFalseSync, 0), std::optional<size_t>{16U});
    EXPECT_EQ(findValidatedMajorSyncOffset(tailWithFalseSync, 0), std::optional<size_t>{64U});

    // 2. C4: Rolling 256-frame instant VBR bitrate is tracked during decode.
    MlpDecoder dec;
    ASSERT_TRUE(dec.init(*probed, false));
    EXPECT_FALSE(dec.hasBitrateStats());
    std::vector<uint8_t> pcm;
    PcmFormat fmt;
    size_t pos = 0;
    while(pos < mlpBytes.size()) {
        const auto res = dec.decode(std::span<const uint8_t>(mlpBytes.data() + pos, mlpBytes.size() - pos), pcm, fmt);
        ASSERT_NE(res.status, MlpDecodeStatus::Error);
        pos += res.bytesConsumed;
        if(res.bytesConsumed == 0U) {
            break;
        }
    }
    EXPECT_TRUE(dec.hasBitrateStats());
    const double instBps = dec.instantBitrateBps();
    EXPECT_GT(instBps, 0.0);
    EXPECT_LT(instBps, static_cast<double>(probed->bitrate));

    // 3. A8: Mid-loop format change detection when a minor AU is immediately followed in the same
    //    buffer by a TrueHD major sync (checkFormatChange must catch offset > 0 inside the while loop).
    const auto secondSync = findMajorSyncOffset(mlpBytes, 1U);
    ASSERT_TRUE(secondSync.has_value());
    const auto mlpHead = std::span<const uint8_t>(mlpBytes.data(), *secondSync);
    MlpDecoder switchDec;
    ASSERT_TRUE(switchDec.init(*probed, false));
    switchDec.setCheckFormatChange(true);
    std::vector<uint8_t> switchPcm;
    // Feed first packet(s) then construct a combined buffer: remaining tail of MLP + TrueHD start
    std::vector<uint8_t> combined(mlpHead.begin(), mlpHead.end());
    combined.insert(combined.end(), thdBytes.begin(), thdBytes.end());
    bool sawNeedsReinit = false;
    size_t cPos         = 0;
    while(cPos < combined.size()) {
        const auto res = switchDec.decode(std::span<const uint8_t>(combined.data() + cPos, combined.size() - cPos),
                                          switchPcm, fmt);
        cPos += res.bytesConsumed;
        if(res.status == MlpDecodeStatus::NeedsReinit) {
            sawNeedsReinit = true;
            // Buffer position must sit right at the TrueHD major sync!
            ASSERT_LE(cPos + 8U, combined.size());
            EXPECT_EQ(combined[cPos + 4U], 0xF8U);
            EXPECT_EQ(combined[cPos + 5U], 0x72U);
            EXPECT_EQ(combined[cPos + 6U], 0x6FU);
            EXPECT_EQ(combined[cPos + 7U], 0xBAU);
            break;
        }
        if(res.bytesConsumed == 0U) {
            break;
        }
    }
    EXPECT_TRUE(sawNeedsReinit);
}

} // namespace
