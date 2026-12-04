#include "core/dvda_ifo.h"
#include "core/dvda_media.h"
#include "core/endian.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

using namespace dvda;

constexpr size_t kBlockSize = kDvdBlockSize;

void writeBe16(std::vector<uint8_t>& buf, size_t off, uint16_t v)
{
    buf[off + 0] = static_cast<uint8_t>((static_cast<uint32_t>(v) >> 8U) & 0xFFU);
    buf[off + 1] = static_cast<uint8_t>(v & 0xFFU);
}

void writeBe32(std::vector<uint8_t>& buf, size_t off, uint32_t v)
{
    buf[off + 0] = static_cast<uint8_t>((v >> 24U) & 0xFFU);
    buf[off + 1] = static_cast<uint8_t>((v >> 16U) & 0xFFU);
    buf[off + 2] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
    buf[off + 3] = static_cast<uint8_t>(v & 0xFFU);
}

class MemoryFileSystem final : public DvdaFileSystem
{
public:
    void addFile(std::string_view name, std::vector<uint8_t> data)
    {
        m_files[toUpperAscii(name)] = std::move(data);
    }

    void addCustomStream(std::string_view name, std::function<std::unique_ptr<RandomAccessStream>()> factory)
    {
        m_custom[toUpperAscii(name)] = std::move(factory);
    }

    [[nodiscard]] std::unique_ptr<RandomAccessStream> openFile(std::string_view relativePath) const override
    {
        const std::string key = toUpperAscii(relativePath);
        if(const auto it = m_custom.find(key); it != m_custom.end()) {
            return it->second();
        }
        if(const auto it = m_files.find(key); it != m_files.end()) {
            return std::make_unique<MemoryStream>(it->second);
        }
        return nullptr;
    }

    [[nodiscard]] bool fileExists(std::string_view relativePath) const override
    {
        const std::string key = toUpperAscii(relativePath);
        return m_files.contains(key) || m_custom.contains(key);
    }

private:
    std::unordered_map<std::string, std::vector<uint8_t>> m_files;
    std::unordered_map<std::string, std::function<std::unique_ptr<RandomAccessStream>()>> m_custom;
};

struct SparseStreamSpec
{
    uint64_t virtualSize{0};
    uint64_t targetOffset{0};
};

// Simulates a >4 GiB sparse stream without allocating 4 GiB of RAM.
class SparseLargeStream final : public RandomAccessStream
{
public:
    SparseLargeStream(SparseStreamSpec spec, std::vector<uint8_t> payload)
        : m_size(spec.virtualSize)
        , m_targetOffset(spec.targetOffset)
        , m_payload(std::move(payload))
    { }

    [[nodiscard]] uint64_t size() const override
    {
        return m_size;
    }

    [[nodiscard]] bool canSeek() const override
    {
        return true;
    }

    bool seek(uint64_t offset) override
    {
        if(offset > m_size) {
            return false;
        }
        m_pos = offset;
        return true;
    }

    [[nodiscard]] uint64_t tell() const override
    {
        return m_pos;
    }

    size_t read(std::span<uint8_t> buffer) override
    {
        if(m_pos >= m_size) {
            return 0;
        }
        const auto toRead = static_cast<size_t>(std::min<uint64_t>(buffer.size(), m_size - m_pos));
        std::fill_n(buffer.data(), toRead, uint8_t{0});
        for(size_t i = 0; i < toRead; ++i) {
            const uint64_t absPos = m_pos + i;
            if(absPos >= m_targetOffset && absPos < m_targetOffset + m_payload.size()) {
                buffer[i] = m_payload[static_cast<size_t>(absPos - m_targetOffset)];
            }
        }
        m_pos += toRead;
        return toRead;
    }

private:
    uint64_t m_size{0};
    uint64_t m_targetOffset{0};
    std::vector<uint8_t> m_payload;
    uint64_t m_pos{0};
};

std::vector<uint8_t> makeAmgi(uint8_t audioTitlesets)
{
    std::vector<uint8_t> buf(kBlockSize, 0);
    std::memcpy(buf.data(), "DVDAUDIO-AMG", 12);
    buf[0x3E] = 0;
    buf[0x3F] = audioTitlesets;
    return buf;
}

struct SyntheticTrackSpec
{
    uint8_t downmixMatrix{0xFF};
    uint32_t lengthPts{900000};
    std::vector<std::pair<uint32_t, uint32_t>> sectorRanges;
};

struct SyntheticAtsiHeader
{
    uint32_t atsLastSector{0};
    uint32_t atsiLastSector{1};
    uint32_t atsmVobs{0};
};

std::vector<uint8_t> makeAtsi(SyntheticAtsiHeader hdr, const std::vector<SyntheticTrackSpec>& tracks)
{
    std::vector<uint8_t> buf(0x1000, 0);
    std::memcpy(buf.data(), "DVDAUDIO-ATS", 12);
    writeBe32(buf, 0x00C, hdr.atsLastSector);
    writeBe32(buf, 0x01C, hdr.atsiLastSector);
    writeBe32(buf, 0x0C0, hdr.atsmVobs);

    // Populate matrix 0 with known phase + coefs
    const size_t m0 = 0x180;
    buf[m0 + 0]     = 0x80U; // phaseL bit 7 (ch 0 inverted)
    buf[m0 + 1]     = 0x40U; // phaseR bit 6 (ch 1 inverted)
    buf[m0 + 2]     = 0U;    // ch0 L: 0 dB, inverted -> -1.0
    buf[m0 + 3]     = 255U;  // ch0 R: muted -> 0.0
    buf[m0 + 4]     = 200U;  // ch1 L: -40.14 dB
    buf[m0 + 5]     = 210U;  // ch1 R: -(2*0.2007*10 + 40.14) dB, inverted

    // AUDIO_PGCIT at 0x0800
    const size_t pgcit = 0x0800;
    writeBe16(buf, pgcit + 0, 1);     // nr_of_titles = 1
    writeBe32(buf, pgcit + 4, 0x7FF); // last_byte

    // Title index 0 at pgcit + 8
    buf[pgcit + 8] = 1;             // title_nr = 1
    writeBe32(buf, pgcit + 12, 16); // title_table_offset = 16

    // Title header at pgcit + 16
    const size_t titleOff = pgcit + 16;
    uint8_t totalIndexes  = 0;
    uint32_t totalPts     = 0;
    for(const auto& tr : tracks) {
        totalIndexes = static_cast<uint8_t>(totalIndexes + tr.sectorRanges.size());
        totalPts += tr.lengthPts;
    }
    const auto sectorTableRel = static_cast<uint16_t>(16U + (tracks.size() * 20U));
    buf[titleOff + 2]         = static_cast<uint8_t>(tracks.size());
    buf[titleOff + 3]         = totalIndexes;
    writeBe32(buf, titleOff + 4, totalPts);
    writeBe16(buf, titleOff + 12, sectorTableRel);

    uint8_t nextIdx = 1;
    for(size_t i = 0; i < tracks.size(); ++i) {
        const size_t off = titleOff + 16U + (i * 20U);
        buf[off + 0]     = 0;
        buf[off + 1]     = tracks[i].downmixMatrix;
        buf[off + 4]     = nextIdx;
        writeBe32(buf, off + 6, 0);
        writeBe32(buf, off + 10, tracks[i].lengthPts);
        nextIdx = static_cast<uint8_t>(nextIdx + tracks[i].sectorRanges.size());
    }

    size_t spIdx = 0;
    for(const auto& tr : tracks) {
        for(const auto& [first, last] : tr.sectorRanges) {
            const size_t off = titleOff + sectorTableRel + (spIdx * 12U);
            writeBe32(buf, off + 4, first);
            writeBe32(buf, off + 8, last);
            ++spIdx;
        }
    }

    return buf;
}

TEST(EndianTest, ReadsBigEndianAndPreventsOverflow)
{
    const std::array<uint8_t, 8> data{0x81, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF};
    EXPECT_EQ(readU8(data, 0), 0x81U);
    EXPECT_EQ(readBe16(data, 0), 0x8123U);
    EXPECT_EQ(readBe24(data, 0), 0x812345U);
    EXPECT_EQ(readBe32(data, 0), 0x81234567U);
    // High bit >= 0x80 in byte 0 and byte 7: verify zero sign-extension bug
    EXPECT_EQ(readBe64(data, 0), 0x8123456789ABCDEFULL);

    EXPECT_FALSE(readBe16(data, 7).has_value());
    EXPECT_FALSE(readBe32(data, 5).has_value());
    EXPECT_FALSE(readBe64(data, 1).has_value());
    EXPECT_FALSE(hasBytes(data, std::numeric_limits<size_t>::max(), 4));
    EXPECT_FALSE(readBe32(data, std::numeric_limits<size_t>::max() - 1).has_value());
}

TEST(IfoTest, ParsesAmgiAtsiDownmixAndMultiPointerTracks)
{
    MemoryFileSystem fs;
    fs.addFile("AUDIO_TS.IFO", makeAmgi(1));
    fs.addFile("ATS_01_0.IFO",
               makeAtsi(SyntheticAtsiHeader{.atsLastSector = 100, .atsiLastSector = 1, .atsmVobs = 0},
                        {
                            {.downmixMatrix = 0, .lengthPts = 450000, .sectorRanges = {{10, 15}, {4, 8}}},
                            {.downmixMatrix = 14, .lengthPts = 900000, .sectorRanges = {{20, 30}}},
                        }));

    DvdaZone zone;
    ASSERT_TRUE(zone.open(fs));
    ASSERT_EQ(zone.titlesets().size(), 1U);

    const auto& ts = zone.titlesets()[0];
    EXPECT_TRUE(ts.isAudio());
    EXPECT_EQ(ts.titlesetNumber(), 1U);
    EXPECT_EQ(ts.aobsLastSector(), 96U); // 100 - 2*(1+1)

    // Verify downmix matrix 0 math and MSB-first phase bits
    const auto& m0 = ts.downmixMatrix(0);
    EXPECT_NEAR(m0.coef[0][0], -1.0, 1e-12);
    EXPECT_DOUBLE_EQ(m0.coef[0][1], 0.0);
    EXPECT_NEAR(m0.coef[1][0], std::pow(10.0, -40.14 / 20.0), 1e-12);
    EXPECT_NEAR(m0.coef[1][1], -std::pow(10.0, -((2.0 * 0.2007 * 10.0) + 40.14) / 20.0), 1e-12);

    ASSERT_EQ(ts.titles().size(), 1U);
    ASSERT_EQ(ts.titles()[0].tracks.size(), 2U);
    const auto& t0 = ts.titles()[0].tracks[0];
    EXPECT_EQ(t0.downmixMatrix, 0);
    EXPECT_DOUBLE_EQ(t0.durationSeconds(), 5.0);
    EXPECT_EQ(t0.firstBlock(), 4U);
    EXPECT_EQ(t0.lastBlock(), 15U);

    const auto& t1 = ts.titles()[0].tracks[1];
    EXPECT_EQ(t1.downmixMatrix, -1);
    EXPECT_DOUBLE_EQ(t1.durationSeconds(), 10.0);
    EXPECT_EQ(t1.firstBlock(), 20U);
    EXPECT_EQ(t1.lastBlock(), 30U);
}

TEST(IfoTest, FallsBackToAmgiBupAndAtsiBup)
{
    MemoryFileSystem fs;
    // AUDIO_TS.IFO corrupt -> must fall back to AUDIO_TS.BUP
    fs.addFile("AUDIO_TS.IFO", std::vector<uint8_t>(64, 0xFF));
    fs.addFile("AUDIO_TS.BUP", makeAmgi(1));
    // ATS_01_0.IFO missing -> must fall back to ATS_01_0.BUP
    fs.addFile("ATS_01_0.BUP", makeAtsi(SyntheticAtsiHeader{.atsLastSector = 50, .atsiLastSector = 1, .atsmVobs = 0},
                                        {{.downmixMatrix = 0, .lengthPts = 900000, .sectorRanges = {{0, 5}}}}));

    DvdaZone zone;
    ASSERT_TRUE(zone.open(fs));
    ASSERT_EQ(zone.titlesets().size(), 1U);
    EXPECT_TRUE(zone.titlesets()[0].isAudio());
    EXPECT_EQ(zone.titlesets()[0].titles()[0].tracks[0].lastBlock(), 5U);
}

TEST(IfoTest, VideoTitlesetAndUnderflowGuard)
{
    MemoryFileSystem fs;
    fs.addFile("AUDIO_TS.IFO", makeAmgi(2));
    // Titleset 1: atsm_vobs != 0 (video titleset) + ats_last_sector < 2*(atsi_last_sector+1)
    fs.addFile("ATS_01_0.IFO", makeAtsi(SyntheticAtsiHeader{.atsLastSector = 2, .atsiLastSector = 5, .atsmVobs = 1234},
                                        {{.downmixMatrix = 0, .lengthPts = 900000, .sectorRanges = {{0, 2}}}}));
    // Titleset 2: audio titleset
    fs.addFile("ATS_02_0.IFO", makeAtsi(SyntheticAtsiHeader{.atsLastSector = 20, .atsiLastSector = 1, .atsmVobs = 0},
                                        {{.downmixMatrix = 0, .lengthPts = 900000, .sectorRanges = {{0, 2}}}}));

    DvdaZone zone;
    ASSERT_TRUE(zone.open(fs));
    ASSERT_EQ(zone.titlesets().size(), 2U);
    EXPECT_FALSE(zone.titlesets()[0].isAudio());
    EXPECT_EQ(zone.titlesets()[0].aobsLastSector(), 0U); // underflow guarded
    EXPECT_TRUE(zone.titlesets()[1].isAudio());
}

TEST(IfoTest, MultiAobBoundaryZeroByteAndMissingVirtualSpan)
{
    MemoryFileSystem fs;
    fs.addFile("AUDIO_TS.IFO", makeAmgi(1));
    fs.addFile("ATS_01_0.IFO", makeAtsi(SyntheticAtsiHeader{.atsLastSector = 20, .atsiLastSector = 1, .atsmVobs = 0},
                                        {{.downmixMatrix = 0, .lengthPts = 900000, .sectorRanges = {{0, 5}}}}));

    // AOB 1: 2 blocks filled with 0x11, 0x12
    std::vector<uint8_t> aob1(2U * kBlockSize, 0x11);
    std::fill_n(aob1.data() + kBlockSize, kBlockSize, uint8_t{0x12});
    // AOB 2: 0-byte AOB (must not underflow!)
    const std::vector<uint8_t> aob2;
    // AOB 3: 2 blocks filled with 0x31, 0x32
    std::vector<uint8_t> aob3(2U * kBlockSize, 0x31);
    std::fill_n(aob3.data() + kBlockSize, kBlockSize, uint8_t{0x32});
    // AOB 4: 2 blocks filled with 0x41, 0x42
    std::vector<uint8_t> aob4(2U * kBlockSize, 0x41);
    std::fill_n(aob4.data() + kBlockSize, kBlockSize, uint8_t{0x42});
    // AOB 5: missing -> reserves 524272 virtual blocks
    // AOB 6: 1 block filled with 0x61
    const std::vector<uint8_t> aob6(kBlockSize, 0x61);

    fs.addFile("ATS_01_1.AOB", aob1);
    fs.addFile("ATS_01_2.AOB", aob2);
    fs.addFile("ATS_01_3.AOB", aob3);
    fs.addFile("ATS_01_4.AOB", aob4);
    fs.addFile("ATS_01_6.AOB", aob6);

    DvdaZone zone;
    ASSERT_TRUE(zone.open(fs));
    ASSERT_EQ(zone.titlesets().size(), 1U);

    // Read 6 blocks spanning AOB 1 -> (skip 0-byte AOB 2) -> AOB 3 -> AOB 4 in one call!
    std::vector<uint8_t> out(6U * kBlockSize, 0);
    const size_t got = zone.readBlocks(0, BlockReadRequest{.startBlock = 0, .blockCount = 6}, out);
    ASSERT_EQ(got, 6U);
    EXPECT_EQ(out[0U * kBlockSize], 0x11U);
    EXPECT_EQ(out[1U * kBlockSize], 0x12U);
    EXPECT_EQ(out[2U * kBlockSize], 0x31U);
    EXPECT_EQ(out[3U * kBlockSize], 0x32U);
    EXPECT_EQ(out[4U * kBlockSize], 0x41U);
    EXPECT_EQ(out[5U * kBlockSize], 0x42U);

    // Verify AOB 6 sits at 6 + 524272 = 524278
    std::vector<uint8_t> out6(kBlockSize, 0);
    const size_t got6
        = zone.readBlocks(0, BlockReadRequest{.startBlock = 6U + kMissingAobVirtualBlocks, .blockCount = 1}, out6);
    ASSERT_EQ(got6, 1U);
    EXPECT_EQ(out6[0], 0x61U);
}

TEST(IfoTest, SixtyFourBitOffsetReadBeyond4GiB)
{
    constexpr uint32_t kHighBlock = 2200000U; // ~4.5 GiB
    const uint64_t highOffset     = static_cast<uint64_t>(kHighBlock) * kDvdBlockSize;
    const std::vector<uint8_t> marker(kBlockSize, 0x5A);

    MemoryFileSystem fs;
    fs.addFile("AUDIO_TS.IFO", makeAmgi(1));
    fs.addFile("ATS_01_0.IFO",
               makeAtsi(SyntheticAtsiHeader{.atsLastSector = kHighBlock + 10U, .atsiLastSector = 1, .atsmVobs = 0},
                        {{.downmixMatrix = 0, .lengthPts = 900000, .sectorRanges = {{kHighBlock, kHighBlock}}}}));
    fs.addCustomStream("ATS_01_1.AOB", [marker] {
        return std::make_unique<SparseLargeStream>(
            SparseStreamSpec{.virtualSize = highOffset + kBlockSize, .targetOffset = highOffset}, marker);
    });

    DvdaZone zone;
    ASSERT_TRUE(zone.open(fs));
    std::vector<uint8_t> out(kBlockSize, 0);
    ASSERT_EQ(zone.readBlocks(0, BlockReadRequest{.startBlock = kHighBlock, .blockCount = 1}, out), 1U);
    EXPECT_EQ(out[0], 0x5AU);
    EXPECT_EQ(out[kBlockSize - 1U], 0x5AU);
}

TEST(IfoTest, RejectsCorruptAndTruncatedInputs)
{
    MemoryFileSystem fs;
    fs.addFile("AUDIO_TS.IFO", makeAmgi(1));

    // Truncated ATSI (< 0x0800)
    fs.addFile("ATS_01_0.IFO", std::vector<uint8_t>(0x07FF, 0));
    DvdaZone zone;
    ASSERT_TRUE(zone.open(fs));
    EXPECT_TRUE(zone.titlesets().empty());

    const auto baseAtsi = makeAtsi(SyntheticAtsiHeader{.atsLastSector = 50, .atsiLastSector = 1, .atsmVobs = 0},
                                   {{.downmixMatrix = 0, .lengthPts = 900000, .sectorRanges = {{0, 1}}}});

    // Huge nr_of_titles
    auto badAtsi = baseAtsi;
    writeBe16(badAtsi, 0x0800, 5000);
    fs.addFile("ATS_01_0.IFO", badAtsi);
    ASSERT_TRUE(zone.open(fs));
    EXPECT_TRUE(zone.titlesets().empty());

    // OOB title_table_offset
    auto badOffset = baseAtsi;
    writeBe32(badOffset, 0x0800 + 12, 0xFFFFFF00U);
    fs.addFile("ATS_01_0.IFO", badOffset);
    ASSERT_TRUE(zone.open(fs));
    EXPECT_TRUE(zone.titlesets().empty());

    // last_byte == UINT32_MAX must not overflow
    auto maxLastByte = baseAtsi;
    writeBe32(maxLastByte, 0x0800 + 4, std::numeric_limits<uint32_t>::max());
    fs.addFile("ATS_01_0.IFO", maxLastByte);
    ASSERT_TRUE(zone.open(fs));
    EXPECT_EQ(zone.titlesets().size(), 1U);
}

} // namespace
