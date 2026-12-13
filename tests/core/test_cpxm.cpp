#include "core/dvda_cpxm.h"
#include "core/dvda_disc.h"
#include "core/dvda_media.h"
#include "core/dvda_mlp.h"
#include "core/endian.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <ranges>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace dvda {
namespace {

void putBe16(std::span<uint8_t> buf, size_t off, uint16_t val)
{
    buf[off]     = static_cast<uint8_t>((static_cast<uint32_t>(val) >> 8U) & 0xFFU);
    buf[off + 1] = static_cast<uint8_t>(static_cast<uint32_t>(val) & 0xFFU);
}

void putBe24(std::span<uint8_t> buf, size_t off, uint32_t val)
{
    buf[off]     = static_cast<uint8_t>((val >> 16U) & 0xFFU);
    buf[off + 1] = static_cast<uint8_t>((val >> 8U) & 0xFFU);
    buf[off + 2] = static_cast<uint8_t>(val & 0xFFU);
}

void putBe32(std::span<uint8_t> buf, size_t off, uint32_t val)
{
    buf[off]     = static_cast<uint8_t>((val >> 24U) & 0xFFU);
    buf[off + 1] = static_cast<uint8_t>((val >> 16U) & 0xFFU);
    buf[off + 2] = static_cast<uint8_t>((val >> 8U) & 0xFFU);
    buf[off + 3] = static_cast<uint8_t>(val & 0xFFU);
}

void putBe64(std::span<uint8_t> buf, size_t off, uint64_t val)
{
    buf[off]     = static_cast<uint8_t>((val >> 56U) & 0xFFU);
    buf[off + 1] = static_cast<uint8_t>((val >> 48U) & 0xFFU);
    buf[off + 2] = static_cast<uint8_t>((val >> 40U) & 0xFFU);
    buf[off + 3] = static_cast<uint8_t>((val >> 32U) & 0xFFU);
    buf[off + 4] = static_cast<uint8_t>((val >> 24U) & 0xFFU);
    buf[off + 5] = static_cast<uint8_t>((val >> 16U) & 0xFFU);
    buf[off + 6] = static_cast<uint8_t>((val >> 8U) & 0xFFU);
    buf[off + 7] = static_cast<uint8_t>(val & 0xFFU);
}

std::string normalizeMockPath(std::string_view p)
{
    std::string out = toUpperAscii(p);
    while(!out.empty() && out.front() == '/') {
        out.erase(out.begin());
    }
    return out;
}

class MockFileSystem final : public DvdaFileSystem
{
public:
    void addFile(std::string_view path, std::vector<uint8_t> data)
    {
        m_files[normalizeMockPath(path)] = std::move(data);
    }

    [[nodiscard]] std::unique_ptr<RandomAccessStream> openFile(std::string_view relativePath) const override
    {
        const auto it = m_files.find(normalizeMockPath(relativePath));
        if(it == m_files.end()) {
            return nullptr;
        }
        return std::make_unique<MemoryStream>(it->second);
    }

    [[nodiscard]] bool fileExists(std::string_view relativePath) const override
    {
        return m_files.contains(normalizeMockPath(relativePath));
    }

private:
    std::map<std::string, std::vector<uint8_t>> m_files;
};

struct CondCalcSpec
{
    CpxmDeviceKey devKey{};
    uint64_t prevMediaKey{0};
    uint64_t nextMediaKey{0};
    bool matchingCondition{true};
};

struct Ps1SectorSpec
{
    uint8_t subStreamId{0xA0};
    uint8_t cciByte{0x00};
    uint8_t scramblingBits{0x00};
    uint8_t packStuffing{0x00};
};

std::vector<uint8_t> buildMkbVerifyRecord(uint64_t mediaKey)
{
    std::vector<uint8_t> rec(12, 0U);
    rec[0] = 0x81U;
    putBe24(rec, 1U, 12U);
    const uint64_t plainVerify = 0xDEADBEEF12345678ULL;
    putBe64(rec, 4U, c2Enc(plainVerify, C2Key{mediaKey}));
    return rec;
}

std::vector<uint8_t> buildMkbCalcRecord(const CpxmDeviceKey& devKey, uint64_t targetMediaKey)
{
    const size_t totalLen = 12U + (static_cast<size_t>(devKey.row) * 8U) + 8U;
    std::vector<uint8_t> rec(totalLen, 0U);
    rec[0] = 0x01U;
    putBe24(rec, 1U, static_cast<uint32_t>(totalLen));
    rec[8] = devKey.col;

    const uint64_t colRow   = (static_cast<uint64_t>(devKey.col) << 32U) | static_cast<uint64_t>(devKey.row);
    const uint64_t plainVal = (targetMediaKey ^ colRow) & 0x00FFFFFFFFFFFFFFULL;
    const uint64_t encEntry = c2Enc(plainVal, C2Key{devKey.key});
    putBe64(rec, 12U + (static_cast<size_t>(devKey.row) * 8U), encEntry);
    return rec;
}

std::vector<uint8_t> buildMkbCondCalcRecord(CondCalcSpec spec)
{
    const size_t totalLen = 12U + (static_cast<size_t>(spec.devKey.row) * 8U) + 8U;
    std::vector<uint8_t> rec(totalLen, 0U);
    rec[0] = 0x82U;
    putBe24(rec, 1U, static_cast<uint32_t>(totalLen));

    const uint64_t condPrefix = spec.matchingCondition ? 0xDEADBEEF00000000ULL : 0xCAFEBABE00000000ULL;
    const uint64_t condPlain  = condPrefix | (static_cast<uint64_t>(spec.devKey.col) << 24U) | 0x000001ULL;
    putBe64(rec, 4U, c2Enc(condPlain, C2Key{spec.prevMediaKey}));

    const uint64_t colRow = (static_cast<uint64_t>(spec.devKey.col) << 32U) | static_cast<uint64_t>(spec.devKey.row);
    const uint64_t innerPlain = (spec.nextMediaKey ^ colRow) & 0x00FFFFFFFFFFFFFFULL;
    const uint64_t innerEnc   = c2Enc(innerPlain, C2Key{spec.devKey.key});
    const uint64_t outerEnc   = c2Enc(innerEnc, C2Key{spec.prevMediaKey});
    putBe64(rec, 12U + (static_cast<size_t>(spec.devKey.row) * 8U), outerEnc);
    return rec;
}

std::vector<uint8_t> buildMkbEndRecord()
{
    return {0x02U, 0x00U, 0x00U, 0x04U};
}

std::vector<uint8_t> wrapCppmMkbFile(std::span<const uint8_t> payload)
{
    std::vector<uint8_t> out(16U + payload.size(), 0U);
    std::memcpy(out.data(), "DVDAUDIO.MKB", 12U);
    putBe32(out, 12U, static_cast<uint32_t>(payload.size()));
    std::memcpy(out.data() + 16U, payload.data(), payload.size());
    return out;
}

std::array<uint8_t, kDvdBlockSize> buildPs1Sector(Ps1SectorSpec spec)
{
    std::array<uint8_t, kDvdBlockSize> sec{};
    sec[0]  = 0x00U;
    sec[1]  = 0x00U;
    sec[2]  = 0x01U;
    sec[3]  = 0xBAU;
    sec[13] = static_cast<uint8_t>(0xF8U | (spec.packStuffing & 0x07U));

    const size_t pesOff = 14U + static_cast<size_t>(spec.packStuffing & 0x07U);
    const auto pesLen   = static_cast<uint16_t>(kDvdBlockSize - pesOff - 6U);
    const size_t ps1Off = pesOff + 9U;

    // Deterministic header key seeds at offsets 24..84.
    putBe64(sec, 24U, 0x1122334455667788ULL);
    putBe64(sec, 32U, 0x99AABBCCDDEEFF00ULL);
    putBe64(sec, 40U, 0x0123456789ABCDEFULL);
    putBe64(sec, 48U, 0xFEDCBA9876543210ULL);
    putBe64(sec, 84U, 0x55AA33CC11EE7799ULL);

    sec[pesOff]      = 0x00U;
    sec[pesOff + 1U] = 0x00U;
    sec[pesOff + 2U] = 0x01U;
    sec[pesOff + 3U] = 0xBDU;
    putBe16(sec, pesOff + 4U, pesLen);
    sec[pesOff + 6U] = static_cast<uint8_t>(0x82U | (spec.scramblingBits & 0x30U));
    sec[pesOff + 7U] = 0x00U;
    sec[pesOff + 8U] = 0x00U;
    sec[ps1Off]      = spec.subStreamId;
    if(spec.subStreamId == 0xA0U) {
        sec[ps1Off + 3U]  = 10U;
        sec[ps1Off + 12U] = spec.cciByte;
    }
    else if(spec.subStreamId == 0xA1U) {
        sec[ps1Off + 3U] = 6U;
        sec[ps1Off + 8U] = spec.cciByte;
    }

    for(size_t i = kCpxmHeaderSize; i < kDvdBlockSize; ++i) {
        sec[i] = static_cast<uint8_t>(((i * 37U) + 13U) & 0xFFU);
    }
    return sec;
}

void encryptCppmSector(std::span<uint8_t, kDvdBlockSize> sector, CppmKeys keys)
{
    constexpr uint64_t kMask56 = 0x00FFFFFFFFFFFFFFULL;
    const uint64_t kAu         = c2G(keys.idAlbum, C2Key{keys.mediaKey}) & kMask56;
    uint64_t kCur              = c2G(*readBe64(sector, 24U), C2Key{kAu}) & kMask56;
    kCur                       = c2G(*readBe64(sector, 32U), C2Key{kCur}) & kMask56;
    kCur                       = c2G(*readBe64(sector, 40U), C2Key{kCur}) & kMask56;
    kCur                       = c2G(*readBe64(sector, 48U), C2Key{kCur}) & kMask56;
    const uint64_t kC          = c2G(*readBe64(sector, 84U), C2Key{kCur}) & kMask56;
    c2Ecbc(sector.subspan(kCpxmHeaderSize, kCpxmEncryptedSize), C2Key{kC});
}

void encryptCprmSector(std::span<uint8_t, kDvdBlockSize> sector, uint64_t vrKt, uint8_t apstb)
{
    constexpr uint64_t kMask56 = 0x00FFFFFFFFFFFFFFULL;
    const uint64_t kI          = (vrKt + static_cast<uint64_t>(apstb)) & kMask56;
    const uint64_t dTkc        = *readBe64(sector, 84U);
    const uint64_t kC          = c2G(dTkc, C2Key{kI}) & kMask56;
    c2Ecbc(sector.subspan(kCpxmHeaderSize, kCpxmEncryptedSize), C2Key{kC});
}

std::array<uint8_t, 32> buildValidMlpMajorSyncAu()
{
    std::array<uint8_t, 32> au{};
    au[1]        = 0x20U; // AU length = 32 words (64 bytes)
    au[4]        = 0xF8U;
    au[5]        = 0x72U;
    au[6]        = 0x6FU;
    au[7]        = 0xBBU; // MLP major sync
    au[8]        = 0x20U; // g1=24-bit, g2=16-bit
    au[9]        = 0x00U; // g1=48 kHz, g2=48 kHz
    au[11]       = 0x01U; // ch_arr=1 (stereo)
    au[18]       = 0x80U; // is_vbr=1
    au[20]       = 0x10U; // num_substreams=1
    const auto c = computeMlpChecksum16(std::span<const uint8_t>(au.data() + 4U, 26U));
    au[30]       = static_cast<uint8_t>((static_cast<uint32_t>(c) >> 8U) & 0xFFU);
    au[31]       = static_cast<uint8_t>(c & 0xFFU);
    return au;
}

std::array<uint8_t, kDvdBlockSize> buildMpegVideoSector(uint8_t scramblingBits)
{
    auto sec = buildPs1Sector(Ps1SectorSpec{.subStreamId = 0xA0U, .cciByte = 0x00U, .scramblingBits = scramblingBits});
    sec[14 + 3U]               = 0xE0U; // MPEG-2 video PES stream_id
    sec[kCpxmHeaderSize + 12U] = 0x00U;
    sec[kCpxmHeaderSize + 13U] = 0x00U;
    sec[kCpxmHeaderSize + 14U] = 0x01U;
    sec[kCpxmHeaderSize + 15U] = 0xB3U; // Sequence header start code
    return sec;
}

class MockOpticalOps final : public OpticalDeviceOps
{
public:
    bool opticalBacking{true};
    ResolvedDevice resolved{.ok = true, .isStandaloneIso = false, .devicePath = "/dev/sr0"};
    int openErrNo{0};
    int copyrightErrNo{0};
    CopyrightStatus copyright{.cpst = 0, .rmi = 0};
    uint8_t variant{7};
    uint8_t assignedAgid{2};
    int asfValue{1};
    bool failCprmAgid{false};
    uint64_t idAlbum{0x0102030405060708ULL};
    uint64_t idMedia{0x1020304050607080ULL};
    std::vector<std::array<uint8_t, kCprmMkbPackSize>> cprmPacks;

    mutable int resolveCount{0};
    mutable int openCount{0};
    mutable int closeCount{0};
    mutable int invalidateCount{0};
    mutable std::array<uint8_t, 10> lastHostChal{};
    mutable std::array<uint8_t, 5> negotiatedBusKey{};
    mutable std::array<uint8_t, 5> lastKey1{};
    mutable std::array<uint8_t, 10> driveChal{0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6, 0x07, 0x18, 0x29, 0x3A};

    [[nodiscard]] bool isOpticalPath(const std::filesystem::path& /*sourcePath*/) const override
    {
        return opticalBacking;
    }

    [[nodiscard]] ResolvedDevice resolveBlockDevice(const std::filesystem::path& /*sourcePath*/) const override
    {
        ++resolveCount;
        return resolved;
    }

    [[nodiscard]] OpticalOpenResult openDevice(const std::string& /*devicePath*/) const override
    {
        ++openCount;
        if(openErrNo != 0) {
            return OpticalOpenResult{.fd = -1, .errNo = openErrNo};
        }
        return OpticalOpenResult{.fd = 42, .errNo = 0};
    }

    void closeDevice(int fd) const noexcept override
    {
        if(fd >= 0) {
            ++closeCount;
        }
    }

    [[nodiscard]] int readCopyright(int /*fd*/, CopyrightStatus& out) const override
    {
        if(copyrightErrNo != 0) {
            return copyrightErrNo;
        }
        out = copyright;
        return 0;
    }

    [[nodiscard]] int readDiscKey(OpticalAgid /*session*/, std::span<uint8_t, kDvdBlockSize> out) const override
    {
        std::ranges::fill(out, uint8_t{0});
        putBe64(out, 80U, idAlbum);
        for(size_t i = 0; i < out.size(); ++i) {
            out[i] ^= negotiatedBusKey[4U - (i % 5U)];
        }
        return 0;
    }

    [[nodiscard]] int reportAgid(int /*fd*/, uint8_t& agidOut) const override
    {
        agidOut = assignedAgid;
        return 0;
    }

    [[nodiscard]] int reportAgidCprm(int /*fd*/, uint8_t& agidOut) const override
    {
        if(failCprmAgid) {
            return EIO;
        }
        agidOut = assignedAgid;
        return 0;
    }

    [[nodiscard]] int invalidateAgid(OpticalAgid /*session*/) const override
    {
        ++invalidateCount;
        return 0;
    }

    [[nodiscard]] int sendChallenge(OpticalAgid /*session*/, std::span<const uint8_t, 10> chal) const override
    {
        for(size_t i = 0; i < 10U; ++i) {
            lastHostChal[i] = chal[9U - i];
        }
        return 0;
    }

    [[nodiscard]] int reportKey1(OpticalAgid /*session*/, std::span<uint8_t, 5> key1Out) const override
    {
        lastKey1 = cssCryptKey(CssKeyType::Key1, variant, lastHostChal);
        for(size_t i = 0; i < 5U; ++i) {
            key1Out[4U - i] = lastKey1[i];
        }
        return 0;
    }

    [[nodiscard]] int reportChallenge(OpticalAgid /*session*/, std::span<uint8_t, 10> chalOut) const override
    {
        for(size_t i = 0; i < 10U; ++i) {
            chalOut[9U - i] = driveChal[i];
        }
        return 0;
    }

    [[nodiscard]] int sendKey2(OpticalAgid /*session*/, std::span<const uint8_t, 5> wireKey2) const override
    {
        std::array<uint8_t, 5> key2{};
        for(size_t i = 0; i < 5U; ++i) {
            key2[i] = wireKey2[4U - i];
        }
        const auto expectedKey2 = cssCryptKey(CssKeyType::Key2, variant, driveChal);
        if(key2 != expectedKey2) {
            return EIO;
        }
        std::array<uint8_t, 10> combined{};
        std::ranges::copy(lastKey1, combined.begin());
        std::ranges::copy(key2, combined.begin() + 5);
        negotiatedBusKey = cssCryptKey(CssKeyType::BusKey, variant, combined);
        return 0;
    }

    [[nodiscard]] int reportAsf(OpticalAgid /*session*/, int& asfOut) const override
    {
        asfOut = asfValue;
        return 0;
    }

    [[nodiscard]] int readCprmMediaId(OpticalAgid /*session*/, std::span<uint8_t, kCprmMediaIdSize> out) const override
    {
        std::ranges::fill(out, uint8_t{0});
        putBe64(out, 0U, idMedia);
        return 0;
    }

    [[nodiscard]] int readCprmMkbPack(OpticalAgid /*session*/, uint32_t packIndex,
                                      CprmMkbPackResponse& out) const override
    {
        if(packIndex >= cprmPacks.size()) {
            return EIO;
        }
        out.totalPacks = static_cast<uint8_t>(cprmPacks.size());
        out.payload    = cprmPacks[packIndex];
        return 0;
    }
};

void writeBinaryFile(const std::filesystem::path& path, std::span<const uint8_t> data)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(ofs.is_open());
    ofs.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    ASSERT_TRUE(ofs.good());
}

std::vector<uint8_t> buildMinimalAmgi(uint8_t audioTitlesets)
{
    std::vector<uint8_t> buf(kDvdBlockSize, 0U);
    std::memcpy(buf.data(), "DVDAUDIO-AMG", 12U);
    buf[0x3F] = audioTitlesets;
    return buf;
}

std::vector<uint8_t> buildMinimalAtsi(uint32_t lastSector, uint32_t durationPts90k)
{
    std::vector<uint8_t> buf(size_t{2} * kDvdBlockSize, 0U);
    std::memcpy(buf.data(), "DVDAUDIO-ATS", 12U);
    putBe32(buf, 0x0CU, 1U);
    putBe32(buf, 0xC4U, lastSector);
    putBe32(buf, 0xCCU, 1U);

    const size_t pgcitOff = kDvdBlockSize;
    putBe16(buf, pgcitOff + 0U, 1U);
    putBe32(buf, pgcitOff + 4U, 128U);
    putBe32(buf, pgcitOff + 12U, 16U);

    const size_t pgcOff = pgcitOff + 16U;
    buf[pgcOff + 2U]    = 1U;
    buf[pgcOff + 3U]    = 1U;
    putBe32(buf, pgcOff + 4U, durationPts90k);
    putBe16(buf, pgcOff + 12U, 36U);

    // Track 0 entry at pgcOff + 16 (20 bytes)
    buf[pgcOff + 16U + 1U] = 0xFFU; // no downmix matrix
    buf[pgcOff + 16U + 4U] = 1U;    // first_sector_index = 1 (1-based)
    putBe32(buf, pgcOff + 16U + 6U, 0U);
    putBe32(buf, pgcOff + 16U + 10U, durationPts90k);

    // Sector pointer 0 at pgcOff + 36 (12 bytes)
    putBe32(buf, pgcOff + 36U + 4U, 0U);
    putBe32(buf, pgcOff + 36U + 8U, lastSector);

    return buf;
}

std::array<uint8_t, kDvdBlockSize> buildLpcm16StereoAobSector(std::span<const int16_t> samplesInterleaved,
                                                              uint8_t scramblingBits)
{
    std::array<uint8_t, kDvdBlockSize> sec{};
    sec[0]  = 0x00U;
    sec[1]  = 0x00U;
    sec[2]  = 0x01U;
    sec[3]  = 0xBAU;
    sec[13] = 0xF8U;

    const size_t pesOff = 14U;
    const auto pesLen   = static_cast<uint16_t>(kDvdBlockSize - pesOff - 6U);
    sec[pesOff]         = 0x00U;
    sec[pesOff + 1U]    = 0x00U;
    sec[pesOff + 2U]    = 0x01U;
    sec[pesOff + 3U]    = 0xBDU;
    putBe16(sec, pesOff + 4U, pesLen);
    sec[pesOff + 6U] = static_cast<uint8_t>(0x80U | (scramblingBits & 0x30U));
    sec[pesOff + 7U] = 0x00U;
    sec[pesOff + 8U] = 90U;

    putBe64(sec, 24U, 0x0F1E2D3C4B5A6978ULL);
    putBe64(sec, 32U, 0x8796A5B4C3D2E1F0ULL);
    putBe64(sec, 40U, 0x13579BDF2468ACE0ULL);
    putBe64(sec, 48U, 0x0ECA8642FDB97531ULL);
    putBe64(sec, 84U, 0xAABBCCDDEEFF1122ULL);

    const size_t ps1Off = pesOff + 9U + 90U; // 113
    sec[ps1Off]         = 0xA0U;
    sec[ps1Off + 1U]    = 0x00U;
    sec[ps1Off + 2U]    = 0x00U;
    sec[ps1Off + 3U]    = 11U;   // payload starts at 113 + 4 + 11 = 128
    sec[ps1Off + 7U]    = 0x0FU; // G1=16-bit, G2=unused
    sec[ps1Off + 8U]    = 0x0FU; // G1=48kHz, G2=unused
    sec[ps1Off + 10U]   = 1U;    // L, R
    sec[ps1Off + 12U]   = 0x5AU; // CCI byte

    size_t writePos = kCpxmHeaderSize;
    for(const int16_t s : samplesInterleaved) {
        if(writePos + 2U > kDvdBlockSize) {
            break;
        }
        const auto u      = static_cast<uint32_t>(static_cast<uint16_t>(s));
        sec[writePos]     = static_cast<uint8_t>((u >> 8U) & 0xFFU);
        sec[writePos + 1] = static_cast<uint8_t>(u & 0xFFU);
        writePos += 2U;
    }
    return sec;
}

TEST(CpxmCryptoTest, DeviceKeyCountsMatchOriginalTables)
{
    EXPECT_EQ(cppmDeviceKeys().size(), 35U);
    EXPECT_EQ(cprmDeviceKeys().size(), 17U);
}

TEST(CpxmCryptoTest, C2KnownAnswerVectorsAndRoundTrip)
{
    constexpr uint64_t kKey1   = 0x0055114d103e080cULL;
    constexpr uint64_t kPlain1 = 0xDEADBEEF12345678ULL;
    constexpr uint64_t kPlain2 = 0x0123456789ABCDEFULL;

    const uint64_t enc1 = c2Enc(kPlain1, C2Key{kKey1});
    EXPECT_EQ(enc1, 0x7c10aa8f146c1c72ULL);
    EXPECT_EQ(c2Dec(enc1, C2Key{kKey1}), kPlain1);

    // Upper 8 bits of key must be masked off (56-bit C2 key schedule).
    EXPECT_EQ(c2Enc(kPlain1, C2Key{kKey1 | 0xFF00000000000000ULL}), enc1);
    EXPECT_EQ(c2Dec(enc1, C2Key{kKey1 | 0xAB00000000000000ULL}), kPlain1);

    // Pinned reference vectors verified against libdvdcss/libdvdcpxm_orig.
    EXPECT_EQ(c2Enc(0ULL, C2Key{0ULL}), 0xbef7d2b8e8523de2ULL);
    EXPECT_EQ(c2Dec(0xbef7d2b8e8523de2ULL, C2Key{0ULL}), 0ULL);

    const uint64_t enc2 = c2Enc(kPlain2, C2Key{kKey1});
    EXPECT_EQ(enc2, 0xb299e6adc27c2095ULL);
    EXPECT_EQ(c2Dec(enc2, C2Key{kKey1}), kPlain2);
    EXPECT_EQ(c2G(kPlain2, C2Key{kKey1}), 0xb3baa3ca4bd7ed7aULL);
}

TEST(CpxmCryptoTest, C2EcbcDcbcMultiBlockAndChaining)
{
    constexpr uint64_t kKey = 0x001a12793404c279ULL;

    // Pinned 16-byte C2-CBC known-answer vector verified against libdvdcss/libdvdcpxm_orig.
    constexpr std::array<uint8_t, 16> kKnownPlain = {
        0x01U, 0x23U, 0x45U, 0x67U, 0x89U, 0xABU, 0xCDU, 0xEFU, 0xFEU, 0xDCU, 0xBAU, 0x98U, 0x76U, 0x54U, 0x32U, 0x10U,
    };
    constexpr std::array<uint8_t, 16> kKnownCipher = {
        0xD3U, 0x01U, 0xC5U, 0xD0U, 0x4BU, 0xB5U, 0xDAU, 0x51U, 0x85U, 0xC3U, 0xEBU, 0xD1U, 0xF7U, 0x09U, 0x5FU, 0xCBU,
    };
    auto cbcVec = kKnownPlain;
    c2Ecbc(cbcVec, C2Key{kKey});
    EXPECT_EQ(cbcVec, kKnownCipher);
    c2Dcbc(cbcVec, C2Key{kKey});
    EXPECT_EQ(cbcVec, kKnownPlain);

    std::vector<uint8_t> plain(kCpxmEncryptedSize + 3U);
    for(size_t i = 0; i < plain.size(); ++i) {
        plain[i] = static_cast<uint8_t>(((i * 29U) + 7U) & 0xFFU);
    }

    std::vector<uint8_t> work = plain;
    c2Ecbc(work, C2Key{kKey});
    EXPECT_NE(work, plain);
    EXPECT_EQ(work[kCpxmEncryptedSize], plain[kCpxmEncryptedSize]);
    EXPECT_EQ(work[kCpxmEncryptedSize + 1U], plain[kCpxmEncryptedSize + 1U]);
    EXPECT_EQ(work[kCpxmEncryptedSize + 2U], plain[kCpxmEncryptedSize + 2U]);

    // Flipping a bit in block 0 ciphertext alters decrypted block 1 via CBC key chaining.
    std::vector<uint8_t> tampered = work;
    tampered[0] ^= 0x01U;
    c2Dcbc(tampered, C2Key{kKey});
    EXPECT_NE(std::memcmp(tampered.data() + 8, plain.data() + 8, 8), 0);

    c2Dcbc(work, C2Key{kKey});
    EXPECT_EQ(work, plain);
}

TEST(CpxmCryptoTest, CssCryptKeyDeterminism)
{
    constexpr std::array<uint8_t, 10> kChal     = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    constexpr std::array<uint8_t, 5> kExpectK1  = {0xB1U, 0x93U, 0x74U, 0xA2U, 0x3EU};
    constexpr std::array<uint8_t, 5> kExpectK2  = {0x16U, 0x52U, 0x3FU, 0xFEU, 0x1EU};
    constexpr std::array<uint8_t, 5> kExpectBus = {0xEBU, 0x01U, 0xA4U, 0xFCU, 0xD9U};

    const auto k1a     = cssCryptKey(CssKeyType::Key1, 5U, kChal);
    const auto k1other = cssCryptKey(CssKeyType::Key1, 6U, kChal);
    EXPECT_EQ(k1a, kExpectK1);
    EXPECT_NE(k1a, k1other);

    EXPECT_EQ(cssCryptKey(CssKeyType::Key2, 5U, kChal), kExpectK2);
    EXPECT_EQ(cssCryptKey(CssKeyType::BusKey, 5U, kChal), kExpectBus);
}

TEST(CpxmMkbTest, ProcessMkbOpcodes81_01_82_02)
{
    constexpr uint64_t kFinalMediaKey = 0x00123456789ABCDEULL;
    constexpr uint64_t kInterMediaKey = 0x000FEDCBA9876543ULL;

    // 1. Direct 0x81 + 0x01 + 0x02 using a CPPM device key (index 5 -> col 0x02).
    {
        const CpxmDeviceKey& devKey = cppmDeviceKeys()[5];
        std::vector<uint8_t> mkb;
        const auto rVerify = buildMkbVerifyRecord(kFinalMediaKey);
        const auto rCalc   = buildMkbCalcRecord(devKey, kFinalMediaKey);
        const auto rEnd    = buildMkbEndRecord();
        mkb.insert(mkb.end(), rVerify.begin(), rVerify.end());
        mkb.insert(mkb.end(), rCalc.begin(), rCalc.end());
        mkb.insert(mkb.end(), rEnd.begin(), rEnd.end());

        const auto derived = processMkb(mkb, cppmDeviceKeys());
        ASSERT_TRUE(derived.has_value());
        EXPECT_EQ(*derived, kFinalMediaKey);
    }

    // 2. Conditional 0x82 chain: 0x81(final) + 0x01(inter) + 0x82(non-matching) + 0x82(matching -> final) + 0x02.
    {
        const CpxmDeviceKey& devKey0 = cppmDeviceKeys()[3]; // col 0x00
        const CpxmDeviceKey& devKey1 = cppmDeviceKeys()[4]; // col 0x01
        std::vector<uint8_t> mkb;
        const auto rVerify  = buildMkbVerifyRecord(kFinalMediaKey);
        const auto rCalc    = buildMkbCalcRecord(devKey0, kInterMediaKey);
        const auto rCondBad = buildMkbCondCalcRecord(CondCalcSpec{
            .devKey            = devKey1,
            .prevMediaKey      = kInterMediaKey,
            .nextMediaKey      = 0x0011111111111111ULL,
            .matchingCondition = false,
        });
        const auto rCondOk  = buildMkbCondCalcRecord(CondCalcSpec{
            .devKey            = devKey1,
            .prevMediaKey      = kInterMediaKey,
            .nextMediaKey      = kFinalMediaKey,
            .matchingCondition = true,
        });
        const auto rEnd     = buildMkbEndRecord();
        mkb.insert(mkb.end(), rVerify.begin(), rVerify.end());
        mkb.insert(mkb.end(), rCalc.begin(), rCalc.end());
        mkb.insert(mkb.end(), rCondBad.begin(), rCondBad.end());
        mkb.insert(mkb.end(), rCondOk.begin(), rCondOk.end());
        mkb.insert(mkb.end(), rEnd.begin(), rEnd.end());

        const auto derived = processMkb(mkb, cppmDeviceKeys());
        ASSERT_TRUE(derived.has_value());
        EXPECT_EQ(*derived, kFinalMediaKey);
    }

    // 3. Multi-key fallback on column 0: index 0..2 fail verify, index 3 (col 0x00) succeeds.
    {
        const CpxmDeviceKey& devKey3 = cppmDeviceKeys()[3];
        std::vector<uint8_t> mkb;
        const auto rVerify = buildMkbVerifyRecord(kFinalMediaKey);
        const auto rCalc   = buildMkbCalcRecord(devKey3, kFinalMediaKey);
        const auto rEnd    = buildMkbEndRecord();
        mkb.insert(mkb.end(), rVerify.begin(), rVerify.end());
        mkb.insert(mkb.end(), rCalc.begin(), rCalc.end());
        mkb.insert(mkb.end(), rEnd.begin(), rEnd.end());

        const auto derived = processMkb(mkb, cppmDeviceKeys());
        ASSERT_TRUE(derived.has_value());
        EXPECT_EQ(*derived, kFinalMediaKey);
    }

    // 4. CPRM device key lookup.
    {
        const CpxmDeviceKey& cprmKey = cprmDeviceKeys()[4];
        std::vector<uint8_t> mkb;
        const auto rVerify = buildMkbVerifyRecord(kFinalMediaKey);
        const auto rCalc   = buildMkbCalcRecord(cprmKey, kFinalMediaKey);
        const auto rEnd    = buildMkbEndRecord();
        mkb.insert(mkb.end(), rVerify.begin(), rVerify.end());
        mkb.insert(mkb.end(), rCalc.begin(), rCalc.end());
        mkb.insert(mkb.end(), rEnd.begin(), rEnd.end());

        const auto derived = processMkb(mkb, cprmDeviceKeys());
        ASSERT_TRUE(derived.has_value());
        EXPECT_EQ(*derived, kFinalMediaKey);
    }
}

TEST(CpxmMkbTest, RejectsMalformedAndTruncatedMkbInputs)
{
    EXPECT_FALSE(processMkb({}, cppmDeviceKeys()).has_value());

    const std::array<uint8_t, 8> zeroLen = {0x01U, 0x00U, 0x00U, 0x00U, 0, 0, 0, 0};
    EXPECT_FALSE(processMkb(zeroLen, cppmDeviceKeys()).has_value());

    const std::array<uint8_t, 8> tinyLen = {0x01U, 0x00U, 0x00U, 0x03U, 0, 0, 0, 0};
    EXPECT_FALSE(processMkb(tinyLen, cppmDeviceKeys()).has_value());

    const std::array<uint8_t, 12> overLen = {0x81U, 0x00U, 0x00U, 0x40U, 0, 0, 0, 0, 0, 0, 0, 0};
    EXPECT_FALSE(processMkb(overLen, cppmDeviceKeys()).has_value());

    const auto endOnly = buildMkbEndRecord();
    EXPECT_FALSE(processMkb(endOnly, cppmDeviceKeys()).has_value());

    const std::array<uint8_t, 8> shortVerify = {0x81U, 0x00U, 0x00U, 0x08U, 1, 2, 3, 4};
    EXPECT_FALSE(processMkb(shortVerify, cppmDeviceKeys()).has_value());

    const std::array<uint8_t, 16> shortCalc = {0x01U, 0x00U, 0x00U, 0x10U, 0, 0, 0, 0, 0x00U, 0, 0, 0, 1, 2, 3, 4};
    EXPECT_FALSE(processMkb(shortCalc, cppmDeviceKeys()).has_value());

    const auto validPayload = buildMkbEndRecord();
    const auto validFile    = wrapCppmMkbFile(validPayload);
    const auto parsedOk     = parseCppmMkbFile(validFile);
    ASSERT_TRUE(parsedOk.has_value());
    EXPECT_EQ(parsedOk->size(), validPayload.size());

    auto badMagic = validFile;
    badMagic[0]   = 'X';
    EXPECT_FALSE(parseCppmMkbFile(badMagic).has_value());

    auto badLen = validFile;
    putBe32(badLen, 12U, static_cast<uint32_t>(validPayload.size() + 1U));
    EXPECT_FALSE(parseCppmMkbFile(badLen).has_value());

    auto hugeLen = validFile;
    putBe32(hugeLen, 12U, static_cast<uint32_t>(kCpxmMaxMkbFileBytes + 1U));
    EXPECT_FALSE(parseCppmMkbFile(hugeLen).has_value());

    auto zeroFileLen = validFile;
    putBe32(zeroFileLen, 12U, 0U);
    EXPECT_FALSE(parseCppmMkbFile(zeroFileLen).has_value());

    std::vector<uint8_t> vrData(512U, 0U);
    std::memcpy(vrData.data(), "DVD_RTR_VMG0", 12U);
    vrData[267] = 0x00U;
    EXPECT_EQ(parseVrMangrKte(vrData), uint64_t{0});
    vrData[267] = 0x01U;
    putBe64(vrData, 268U, 0x1122334455667788ULL);
    EXPECT_EQ(parseVrMangrKte(vrData), 0x1122334455667788ULL);
    vrData[0] = 'X';
    EXPECT_FALSE(parseVrMangrKte(vrData).has_value());
    EXPECT_FALSE(parseVrMangrKte(std::span<const uint8_t>(vrData.data(), 511U)).has_value());
}

TEST(CpxmBlockDecryptTest, CppmDecryptAndPreserveCciBehavior)
{
    constexpr CppmKeys kKeys{.idAlbum = 0x0123456789ABCDEFULL, .mediaKey = 0x0055AA33CC11EE77ULL};

    for(const uint8_t subId : {uint8_t{0xA0}, uint8_t{0xA1}}) {
        const size_t cciOffset = (subId == 0xA0U) ? (14U + 9U + 12U) : (14U + 9U + 8U);
        const auto plain       = buildPs1Sector(
            Ps1SectorSpec{.subStreamId = subId, .cciByte = 0x7BU, .scramblingBits = 0x30U, .packStuffing = 0U});
        auto encrypted = plain;
        encryptCppmSector(encrypted, kKeys);
        ASSERT_TRUE(isSectorPesScrambled(encrypted));

        CpxmContext ctx;
        ctx.configureCppmForTesting(kKeys);
        ASSERT_TRUE(ctx.isActive());

        auto keepCci = encrypted;
        ASSERT_TRUE(ctx.decryptBlocks(keepCci, true));
        EXPECT_FALSE(isSectorPesScrambled(keepCci));
        EXPECT_EQ(keepCci[20], static_cast<uint8_t>(plain[20] & 0xCDU));
        EXPECT_EQ(keepCci[cciOffset], 0x7BU);
        EXPECT_EQ(std::memcmp(keepCci.data() + kCpxmHeaderSize, plain.data() + kCpxmHeaderSize, kCpxmEncryptedSize), 0);

        auto clearCci = encrypted;
        ASSERT_TRUE(ctx.decryptBlocks(clearCci, false));
        EXPECT_FALSE(isSectorPesScrambled(clearCci));
        EXPECT_EQ(clearCci[cciOffset], 0x00U);
        EXPECT_EQ(std::memcmp(clearCci.data() + kCpxmHeaderSize, plain.data() + kCpxmHeaderSize, kCpxmEncryptedSize),
                  0);
    }

    auto stuffed = buildPs1Sector(
        Ps1SectorSpec{.subStreamId = 0xA0U, .cciByte = 0x33U, .scramblingBits = 0x20U, .packStuffing = 3U});
    EXPECT_TRUE(isSectorPesScrambled(stuffed));
    resetSectorPesScrambling(stuffed);
    EXPECT_FALSE(isSectorPesScrambled(stuffed));

    CpxmContext ctx;
    ctx.configureCppmForTesting(kKeys);
    std::array<uint8_t, 100> badSpan{};
    EXPECT_FALSE(ctx.decryptBlocks(badSpan, true));
}

TEST(CpxmBlockDecryptTest, CprmDecryptHandlesAudioSectorsApstbDiscoveryAndIsThreadSafe)
{
    constexpr uint64_t kVrKt = 0x0044332211AABBCCULL;
    constexpr uint8_t kApstb = 0x2AU;

    // 1. DVD-Audio LPCM sector (0xBD/0xA0) with NO MPEG-2 video start codes anywhere in payload must decrypt cleanly.
    {
        const auto plainLpcm = buildPs1Sector(
            Ps1SectorSpec{.subStreamId = 0xA0U, .cciByte = 0x5CU, .scramblingBits = 0x30U, .packStuffing = 0U});
        auto encLpcm = plainLpcm;
        encryptCprmSector(encLpcm, kVrKt, kApstb);

        CpxmContext ctx;
        ctx.configureCprmForTesting(
            CprmKeys{.idMedia = 1U, .mediaKey = 2U, .vrKte = 3U, .vrKt = kVrKt, .initialApstb = kApstb});

        ASSERT_TRUE(ctx.decryptBlocks(encLpcm, false));
        EXPECT_FALSE(isSectorPesScrambled(encLpcm));
        EXPECT_EQ(encLpcm[14U + 9U + 12U], 0x00U);
        EXPECT_EQ(std::memcmp(encLpcm.data() + kCpxmHeaderSize, plainLpcm.data() + kCpxmHeaderSize, kCpxmEncryptedSize),
                  0);
    }

    // 2. DVD-Audio MLP sector (0xBD/0xA1) with CRC-16-validated major sync discovers APSTB from 0,
    //    then decrypts both major-sync and minor-AU-only MLP sectors concurrently.
    {
        auto plainMlpMajor = buildPs1Sector(
            Ps1SectorSpec{.subStreamId = 0xA1U, .cciByte = 0x5CU, .scramblingBits = 0x30U, .packStuffing = 0U});
        const auto majorSync = buildValidMlpMajorSyncAu();
        std::memcpy(plainMlpMajor.data() + kCpxmHeaderSize + 16U, majorSync.data(), majorSync.size());

        auto encryptedMajor = plainMlpMajor;
        encryptCprmSector(encryptedMajor, kVrKt, kApstb);

        const auto plainMlpMinor = buildPs1Sector(
            Ps1SectorSpec{.subStreamId = 0xA1U, .cciByte = 0x44U, .scramblingBits = 0x30U, .packStuffing = 0U});
        auto encryptedMinor = plainMlpMinor;
        encryptCprmSector(encryptedMinor, kVrKt, kApstb);

        CpxmContext ctx;
        ctx.configureCprmForTesting(
            CprmKeys{.idMedia = 1U, .mediaKey = 2U, .vrKte = 3U, .vrKt = kVrKt, .initialApstb = 0U});

        auto decrypted = encryptedMajor;
        ASSERT_TRUE(ctx.decryptBlocks(decrypted, false));
        EXPECT_EQ(ctx.cachedApstb(), kApstb);
        EXPECT_FALSE(isSectorPesScrambled(decrypted));
        EXPECT_EQ(decrypted[14U + 9U + 8U], 0x00U);
        EXPECT_EQ(
            std::memcmp(decrypted.data() + kCpxmHeaderSize, plainMlpMajor.data() + kCpxmHeaderSize, kCpxmEncryptedSize),
            0);

        auto decryptedMinor = encryptedMinor;
        ASSERT_TRUE(ctx.decryptBlocks(decryptedMinor, true));
        EXPECT_FALSE(isSectorPesScrambled(decryptedMinor));
        EXPECT_EQ(decryptedMinor[14U + 9U + 8U], 0x44U);
        EXPECT_EQ(std::memcmp(decryptedMinor.data() + kCpxmHeaderSize, plainMlpMinor.data() + kCpxmHeaderSize,
                              kCpxmEncryptedSize),
                  0);

        std::array<std::thread, 4> threads;
        std::array<bool, 4> results{};
        for(size_t t = 0; t < threads.size(); ++t) {
            threads[t] = std::thread([&, t] {
                auto local    = ((t % 2U) == 0U) ? encryptedMajor : encryptedMinor;
                const auto& p = ((t % 2U) == 0U) ? plainMlpMajor : plainMlpMinor;
                const bool ok = ctx.decryptBlocks(local, true);
                results[t]
                    = ok
                   && (std::memcmp(local.data() + kCpxmHeaderSize, p.data() + kCpxmHeaderSize, kCpxmEncryptedSize)
                       == 0);
            });
        }
        for(auto& th : threads) {
            th.join();
        }
        for(const bool ok : results) {
            EXPECT_TRUE(ok);
        }
    }

    // 3. Concurrent APSTB discovery starting from unconfirmed (initialApstb = 0) and major sync at offset 124
    //    (placing F8 72 6F BB at byte 128, the first encrypted byte).
    {
        auto plainBoundary = buildPs1Sector(
            Ps1SectorSpec{.subStreamId = 0xA1U, .cciByte = 0x33U, .scramblingBits = 0x30U, .packStuffing = 0U});
        const auto majorSync = buildValidMlpMajorSyncAu();
        std::memcpy(plainBoundary.data() + (kCpxmHeaderSize - 4U), majorSync.data(), majorSync.size());

        auto encBoundary = plainBoundary;
        encryptCprmSector(encBoundary, kVrKt, kApstb);

        CpxmContext ctx;
        ctx.configureCprmForTesting(
            CprmKeys{.idMedia = 1U, .mediaKey = 2U, .vrKte = 3U, .vrKt = kVrKt, .initialApstb = 0U});

        std::array<std::thread, 4> threads;
        std::array<bool, 4> results{};
        for(size_t t = 0; t < threads.size(); ++t) {
            threads[t] = std::thread([&, t] {
                auto local    = encBoundary;
                const bool ok = ctx.decryptBlocks(local, true);
                results[t]    = ok
                             && (std::memcmp(local.data() + kCpxmHeaderSize, plainBoundary.data() + kCpxmHeaderSize,
                                             kCpxmEncryptedSize)
                                 == 0);
            });
        }
        for(auto& th : threads) {
            th.join();
        }
        for(const bool ok : results) {
            EXPECT_TRUE(ok);
        }
        EXPECT_EQ(ctx.cachedApstb(), kApstb);
    }

    // 4. Padding (0xBE, filled with 0xFF) and Private Stream 2 / nav (0xBF) packs have no PES scrambling flags
    //    and must pass through CPRM decryptBlocks() untouched rather than aborting playback.
    {
        for(const uint8_t nonOptSid : {uint8_t{0xBEU}, uint8_t{0xBFU}}) {
            std::array<uint8_t, kDvdBlockSize> pack{};
            pack.fill(0xFFU);
            pack[0]  = 0x00U;
            pack[1]  = 0x00U;
            pack[2]  = 0x01U;
            pack[3]  = 0xBAU;
            pack[13] = 0xF8U; // 0 stuffing bytes
            pack[14] = 0x00U;
            pack[15] = 0x00U;
            pack[16] = 0x01U;
            pack[17] = nonOptSid;
            EXPECT_FALSE(isSectorPesScrambled(pack));

            const auto orig = pack;
            CpxmContext ctx;
            ctx.configureCprmForTesting(
                CprmKeys{.idMedia = 1U, .mediaKey = 2U, .vrKte = 3U, .vrKt = kVrKt, .initialApstb = kApstb});
            ASSERT_TRUE(ctx.decryptBlocks(pack, true));
            EXPECT_EQ(pack, orig);
        }
    }

    // 5. MPEG-2 Video sector (0xE0) still discovers APSTB via video start-code validation.
    {
        const auto plainVideo = buildMpegVideoSector(0x30U);
        auto encVideo         = plainVideo;
        encryptCprmSector(encVideo, kVrKt, kApstb);

        CpxmContext ctx;
        ctx.configureCprmForTesting(
            CprmKeys{.idMedia = 1U, .mediaKey = 2U, .vrKte = 3U, .vrKt = kVrKt, .initialApstb = 0U});

        ASSERT_TRUE(ctx.decryptBlocks(encVideo, true));
        EXPECT_EQ(ctx.cachedApstb(), kApstb);
        EXPECT_EQ(
            std::memcmp(encVideo.data() + kCpxmHeaderSize, plainVideo.data() + kCpxmHeaderSize, kCpxmEncryptedSize), 0);
    }
}

TEST(CpxmBlockDecryptTest, CprmKeyDerivationUsesFull64BitMediaIdAndDtkc)
{
    constexpr uint64_t kMask56   = 0x00FFFFFFFFFFFFFFULL;
    constexpr uint64_t kMediaKey = 0x0013579BDF2468ACULL;
    constexpr uint64_t kIdLo     = 0x0020304050607080ULL;
    constexpr uint64_t kIdHi     = 0xAA20304050607080ULL; // Differs ONLY in bits 63..56

    // Top 8 bits of 64-bit ID_media must affect K_mu = C2_G(ID_media, K_m) & 56-bit mask.
    const uint64_t kMuLo = c2G(kIdLo, C2Key{kMediaKey}) & kMask56;
    const uint64_t kMuHi = c2G(kIdHi, C2Key{kMediaKey}) & kMask56;
    EXPECT_NE(kMuLo, kMuHi);

    // Top 8 bits of 64-bit D_tkc at sector offset 84 must affect K_c = C2_G(D_tkc, K_i) & 56-bit mask.
    constexpr uint64_t kVrKt = 0x0044332211AABBCCULL;
    constexpr uint8_t kApstb = 0x07U;
    auto plainA = buildPs1Sector(Ps1SectorSpec{.subStreamId = 0xA0U, .cciByte = 0x11U, .scramblingBits = 0x30U});
    auto plainB = plainA;
    putBe64(plainA, 84U, 0x00AA33CC11EE7799ULL);
    putBe64(plainB, 84U, 0xFFAA33CC11EE7799ULL); // Differs ONLY in bits 63..56

    auto encA = plainA;
    auto encB = plainB;
    encryptCprmSector(encA, kVrKt, kApstb);
    encryptCprmSector(encB, kVrKt, kApstb);
    EXPECT_NE(std::memcmp(encA.data() + kCpxmHeaderSize, encB.data() + kCpxmHeaderSize, kCpxmEncryptedSize), 0);

    CpxmContext ctx;
    ctx.configureCprmForTesting(
        CprmKeys{.idMedia = kIdHi, .mediaKey = kMediaKey, .vrKte = 0U, .vrKt = kVrKt, .initialApstb = kApstb});
    ASSERT_TRUE(ctx.decryptBlocks(encA, true));
    ASSERT_TRUE(ctx.decryptBlocks(encB, true));
    EXPECT_EQ(std::memcmp(encA.data() + kCpxmHeaderSize, plainA.data() + kCpxmHeaderSize, kCpxmEncryptedSize), 0);
    EXPECT_EQ(std::memcmp(encB.data() + kCpxmHeaderSize, plainB.data() + kCpxmHeaderSize, kCpxmEncryptedSize), 0);
}

TEST(CpxmLinuxParserTest, UeventAndMountInfoParsers)
{
    const std::string uevent = "MAJOR=11\nMINOR=0\nDEVNAME=sr0\nDEVTYPE=disk\n";
    EXPECT_EQ(parseUeventDevName(uevent), std::optional<std::string>("sr0"));
    EXPECT_EQ(parseUeventDevName("DEVNAME=sr1\r\n"), std::optional<std::string>("sr1"));
    EXPECT_FALSE(parseUeventDevName("MAJOR=11\nMINOR=0\n").has_value());
    EXPECT_FALSE(parseUeventDevName("DEVNAME=\n").has_value());
    EXPECT_FALSE(parseUeventDevName("DEVNAME=../sr0\n").has_value());

    EXPECT_EQ(unescapeMountInfoOctal("/dev/disk/by-label/DVD\\040AUDIO\\011Test\\134End"),
              "/dev/disk/by-label/DVD AUDIO\tTest\\End");
    EXPECT_EQ(unescapeMountInfoOctal("plain\\999\\04"), "plain\\999\\04");

    const std::string mountInfo
        = "24 1 0:21 / /proc rw,nosuid,nodev,noexec,relatime shared:5 - proc proc rw\n"
          "67 28 259:2 / /home rw,relatime shared:31 - ext4 /dev/nvme0n1p2 rw\n"
          "104 28 11:0 / /run/media/user/DVD\\040AUDIO ro,nosuid,nodev shared:71 master:2 - udf /dev/sr0 ro\n"
          "105 28 11:1 / /mnt/custom ro - udf /dev/disk/by-label/MY\\040DISC ro\n";

    EXPECT_EQ(parseMountInfoBlockSource(mountInfo, 11U, 0U), std::optional<std::string>("/dev/sr0"));
    EXPECT_EQ(parseMountInfoBlockSource(mountInfo, 11U, 1U), std::optional<std::string>("/dev/disk/by-label/MY DISC"));
    EXPECT_EQ(parseMountInfoBlockSource(mountInfo, 259U, 2U), std::optional<std::string>("/dev/nvme0n1p2"));
    EXPECT_FALSE(parseMountInfoBlockSource(mountInfo, 0U, 21U).has_value());
    EXPECT_FALSE(parseMountInfoBlockSource(mountInfo, 99U, 99U).has_value());
}

TEST(CpxmDecisionPathTest, NoMkbFastPathNeverOpensDevice)
{
    MockFileSystem fs;
    fs.addFile("/AUDIO_TS/AUDIO_TS.IFO", buildMinimalAmgi(1U));

    // Local filesystem backing
    {
        MockOpticalOps ops;
        ops.opticalBacking = false;
        CpxmContext ctx;
        const auto res = ctx.init("/home/user/album/AUDIO_TS/AUDIO_TS.IFO", &fs, {}, &ops);
        EXPECT_TRUE(res.ok);
        EXPECT_EQ(res.protection, ProtectionType::Unprotected);
        EXPECT_FALSE(res.isOpticalDisc);
        EXPECT_EQ(ops.resolveCount, 0);
        EXPECT_EQ(ops.openCount, 0);
    }

    // Unencrypted optical disc backing: still never opens /dev/sr*, yet flags isOpticalDisc == true
    {
        MockOpticalOps ops;
        ops.opticalBacking = true;
        CpxmContext ctx;
        const auto res = ctx.init("/mnt/disc/AUDIO_TS/AUDIO_TS.IFO", &fs, {}, &ops);
        EXPECT_TRUE(res.ok);
        EXPECT_EQ(res.protection, ProtectionType::Unprotected);
        EXPECT_TRUE(res.isOpticalDisc);
        EXPECT_TRUE(ctx.isOpticalDisc());
        EXPECT_EQ(ops.resolveCount, 0);
        EXPECT_EQ(ops.openCount, 0);
    }
}

TEST(CpxmDecisionPathTest, StandaloneIsoAndNonOpticalIoctlsReturnUnprotected)
{
    MockFileSystem fs;
    fs.addFile("/AUDIO_TS/DVDAUDIO.MKB", wrapCppmMkbFile(buildMkbEndRecord()));

    {
        MockOpticalOps ops;
        ops.resolved = ResolvedDevice{.ok = true, .isStandaloneIso = true, .devicePath = {}};
        CpxmContext ctx;
        const auto res = ctx.init("/tmp/album.iso", &fs, {}, &ops);
        EXPECT_TRUE(res.ok);
        EXPECT_EQ(res.protection, ProtectionType::Unprotected);
        EXPECT_FALSE(res.isOpticalDisc);
        EXPECT_EQ(ops.openCount, 0);
    }

    for(const int err : {ENOTTY, EINVAL}) {
        MockOpticalOps ops;
        ops.copyrightErrNo = err;
        CpxmContext ctx;
        const auto res = ctx.init("/mnt/disk/AUDIO_TS/AUDIO_TS.IFO", &fs, {}, &ops);
        EXPECT_TRUE(res.ok);
        EXPECT_EQ(res.protection, ProtectionType::Unprotected);
        EXPECT_FALSE(res.isOpticalDisc);
        EXPECT_EQ(ops.openCount, 1);
        EXPECT_EQ(ops.closeCount, 1);
    }

    {
        MockOpticalOps ops;
        ops.opticalBacking = false;
        ops.resolved       = ResolvedDevice{.ok = true, .isStandaloneIso = false, .devicePath = "/dev/nvme0n1p2"};
        ops.openErrNo      = EACCES;

        const auto cleanSec
            = buildPs1Sector(Ps1SectorSpec{.subStreamId = 0xA0U, .cciByte = 0x00U, .scramblingBits = 0x00U});
        CpxmContext ctx;
        const auto res
            = ctx.init("/home/user/ripped_album/AUDIO_TS/AUDIO_TS.IFO", &fs, [cleanSec] { return cleanSec; }, &ops);
        EXPECT_TRUE(res.ok);
        EXPECT_EQ(res.protection, ProtectionType::Unprotected);
        EXPECT_FALSE(res.isOpticalDisc);
        EXPECT_EQ(ops.resolveCount, 0);
        EXPECT_EQ(ops.openCount, 0);

        const auto scrambledSec
            = buildPs1Sector(Ps1SectorSpec{.subStreamId = 0xA0U, .cciByte = 0x00U, .scramblingBits = 0x30U});
        const auto encRes = ctx.init(
            "/home/user/ripped_album/AUDIO_TS/AUDIO_TS.IFO", &fs, [scrambledSec] { return scrambledSec; }, &ops);
        EXPECT_FALSE(encRes.ok);
        EXPECT_FALSE(encRes.isOpticalDisc);
        EXPECT_EQ(ops.resolveCount, 0);
        EXPECT_EQ(ops.openCount, 0);
        EXPECT_NE(encRes.errorMessage.find("physical optical block device"), std::string::npos);
        EXPECT_EQ(encRes.errorMessage.find("'optical' group"), std::string::npos);
        EXPECT_EQ(encRes.errorMessage.find("/dev/nvme0n1p2"), std::string::npos);
    }

    // Real LinuxOpticalDeviceOps against an actual local temp file (non-optical st_dev) with leftover DVDAUDIO.MKB.
    {
        const auto tmpFile = std::filesystem::temp_directory_path()
                           / ("dvda_cpxm_real_non_optical_" + std::to_string(::getpid()) + ".ifo");
        {
            std::ofstream out(tmpFile, std::ios::binary);
            out << "DVDAUDIO-AMG";
        }
        const auto cleanSec
            = buildPs1Sector(Ps1SectorSpec{.subStreamId = 0xA0U, .cciByte = 0x00U, .scramblingBits = 0x00U});
        CpxmContext ctx;
        const auto cleanRes = ctx.init(tmpFile, &fs, [cleanSec] { return cleanSec; }, nullptr);
        EXPECT_TRUE(cleanRes.ok);
        EXPECT_EQ(cleanRes.protection, ProtectionType::Unprotected);
        EXPECT_FALSE(cleanRes.isOpticalDisc);

        const auto scrambledSec
            = buildPs1Sector(Ps1SectorSpec{.subStreamId = 0xA0U, .cciByte = 0x00U, .scramblingBits = 0x30U});
        const auto encRes = ctx.init(tmpFile, &fs, [scrambledSec] { return scrambledSec; }, nullptr);
        EXPECT_FALSE(encRes.ok);
        EXPECT_FALSE(encRes.isOpticalDisc);
        EXPECT_NE(encRes.errorMessage.find("physical optical block device"), std::string::npos);
        EXPECT_EQ(encRes.errorMessage.find("'optical' group"), std::string::npos);

        std::error_code ec;
        std::filesystem::remove(tmpFile, ec);
    }

    {
        MockOpticalOps ops;
        ops.copyright.cpst = 0U;
        CpxmContext ctx;
        const auto res = ctx.init("/mnt/disc/AUDIO_TS/AUDIO_TS.IFO", &fs, {}, &ops);
        EXPECT_TRUE(res.ok);
        EXPECT_EQ(res.protection, ProtectionType::Unprotected);
        EXPECT_TRUE(res.isOpticalDisc);
        EXPECT_EQ(ops.openCount, 1);
        EXPECT_EQ(ops.closeCount, 1);
    }
}

TEST(CpxmDecisionPathTest, PermissionDeniedBranchesOnPesScramblingBits)
{
    MockFileSystem fs;
    fs.addFile("/AUDIO_TS/DVDAUDIO.MKB", wrapCppmMkbFile(buildMkbEndRecord()));

    for(const int err : {EACCES, EPERM}) {
        {
            MockOpticalOps ops;
            ops.opticalBacking = true;
            ops.openErrNo      = err;
            const auto cleanSec
                = buildPs1Sector(Ps1SectorSpec{.subStreamId = 0xA0U, .cciByte = 0x00U, .scramblingBits = 0x00U});
            CpxmContext ctx;
            const auto res = ctx.init("/mnt/disc/AUDIO_TS/AUDIO_TS.IFO", &fs, [cleanSec] { return cleanSec; }, &ops);
            EXPECT_TRUE(res.ok);
            EXPECT_EQ(res.protection, ProtectionType::Unprotected);
            EXPECT_TRUE(res.isOpticalDisc);
        }

        {
            MockOpticalOps ops;
            ops.openErrNo = err;
            const auto scrambledSec
                = buildPs1Sector(Ps1SectorSpec{.subStreamId = 0xA0U, .cciByte = 0x00U, .scramblingBits = 0x30U});
            CpxmContext ctx;
            const auto res
                = ctx.init("/mnt/disc/AUDIO_TS/AUDIO_TS.IFO", &fs, [scrambledSec] { return scrambledSec; }, &ops);
            EXPECT_FALSE(res.ok);
            EXPECT_NE(res.errorMessage.find("/dev/sr0"), std::string::npos);
            EXPECT_NE(res.errorMessage.find("'optical' group"), std::string::npos);
        }
    }
}

TEST(CpxmDecisionPathTest, FullMockedCppmAuthAsfFailureAndCorruptMkb)
{
    constexpr uint64_t kMediaKey = 0x0077665544332211ULL;
    const CpxmDeviceKey& devKey  = cppmDeviceKeys()[6];

    std::vector<uint8_t> mkbPayload;
    const auto rVerify = buildMkbVerifyRecord(kMediaKey);
    const auto rCalc   = buildMkbCalcRecord(devKey, kMediaKey);
    const auto rEnd    = buildMkbEndRecord();
    mkbPayload.insert(mkbPayload.end(), rVerify.begin(), rVerify.end());
    mkbPayload.insert(mkbPayload.end(), rCalc.begin(), rCalc.end());
    mkbPayload.insert(mkbPayload.end(), rEnd.begin(), rEnd.end());

    {
        MockFileSystem fs;
        fs.addFile("/AUDIO_TS/DVDAUDIO.BUP", wrapCppmMkbFile(mkbPayload));

        MockOpticalOps ops;
        ops.copyright.cpst = 1U;
        CpxmContext ctx;
        const auto res = ctx.init("/mnt/disc/AUDIO_TS/AUDIO_TS.IFO", &fs, {}, &ops);
        ASSERT_TRUE(res.ok) << res.errorMessage;
        EXPECT_EQ(res.protection, ProtectionType::Cppm);
        EXPECT_TRUE(res.isOpticalDisc);
        EXPECT_EQ(ctx.idAlbumOrMedia(), ops.idAlbum);
        EXPECT_EQ(ctx.mediaKey(), kMediaKey);
        EXPECT_EQ(ops.openCount, 1);
        EXPECT_EQ(ops.closeCount, 1);

        const auto plain
            = buildPs1Sector(Ps1SectorSpec{.subStreamId = 0xA1U, .cciByte = 0x22U, .scramblingBits = 0x30U});
        auto enc = plain;
        encryptCppmSector(enc, CppmKeys{.idAlbum = ops.idAlbum, .mediaKey = kMediaKey});
        ASSERT_TRUE(ctx.decryptBlocks(enc, true));
        EXPECT_EQ(std::memcmp(enc.data() + kCpxmHeaderSize, plain.data() + kCpxmHeaderSize, kCpxmEncryptedSize), 0);
    }

    {
        MockFileSystem fs;
        fs.addFile("/AUDIO_TS/DVDAUDIO.MKB", wrapCppmMkbFile(mkbPayload));

        MockOpticalOps ops;
        ops.copyright.cpst = 1U;
        ops.asfValue       = 0;
        CpxmContext ctx;
        const auto res = ctx.init("/mnt/disc/AUDIO_TS/AUDIO_TS.IFO", &fs, {}, &ops);
        EXPECT_FALSE(res.ok);
        EXPECT_GE(ops.invalidateCount, 1);
        EXPECT_EQ(ops.closeCount, 1);
    }

    // Corrupted primary DVDAUDIO.MKB falls back to valid DVDAUDIO.BUP
    {
        MockFileSystem fs;
        fs.addFile("/AUDIO_TS/DVDAUDIO.MKB", std::vector<uint8_t>(64U, 0xFFU));
        fs.addFile("/AUDIO_TS/DVDAUDIO.BUP", wrapCppmMkbFile(mkbPayload));

        MockOpticalOps ops;
        ops.copyright.cpst = 1U;
        CpxmContext ctx;
        const auto res = ctx.init("/mnt/disc/AUDIO_TS/AUDIO_TS.IFO", &fs, {}, &ops);
        ASSERT_TRUE(res.ok) << res.errorMessage;
        EXPECT_EQ(res.protection, ProtectionType::Cppm);
        EXPECT_EQ(ctx.mediaKey(), kMediaKey);
        EXPECT_EQ(ops.closeCount, 1);
    }

    {
        MockFileSystem fs;
        fs.addFile("/AUDIO_TS/DVDAUDIO.MKB", std::vector<uint8_t>(64U, 0xFFU));

        MockOpticalOps ops;
        ops.copyright.cpst = 1U;
        CpxmContext ctx;
        const auto res = ctx.init("/mnt/disc/AUDIO_TS/AUDIO_TS.IFO", &fs, {}, &ops);
        EXPECT_FALSE(res.ok);
        EXPECT_EQ(ops.closeCount, 1);
    }
}

TEST(CpxmDecisionPathTest, FullMockedCprmAuthAndDecrypt)
{
    constexpr uint64_t kMediaKey = 0x0013579BDF2468ACULL;
    constexpr uint64_t kIdMedia  = 0xF020304050607080ULL; // Non-zero top byte verifies 64-bit ID_media in c2G
    constexpr uint64_t kVrKt     = 0x00AABBCCDDEEFF11ULL;
    constexpr uint64_t kMask56   = 0x00FFFFFFFFFFFFFFULL;
    const uint64_t kMu           = c2G(kIdMedia, C2Key{kMediaKey}) & kMask56;
    const uint64_t kVrKte        = c2Enc(kVrKt, C2Key{kMu});

    const CpxmDeviceKey& devKey = cprmDeviceKeys()[2];
    std::vector<uint8_t> mkbPayload;
    const auto rVerify = buildMkbVerifyRecord(kMediaKey);
    const auto rCalc   = buildMkbCalcRecord(devKey, kMediaKey);
    const auto rEnd    = buildMkbEndRecord();
    mkbPayload.insert(mkbPayload.end(), rVerify.begin(), rVerify.end());
    mkbPayload.insert(mkbPayload.end(), rCalc.begin(), rCalc.end());
    mkbPayload.insert(mkbPayload.end(), rEnd.begin(), rEnd.end());

    MockOpticalOps ops;
    ops.copyright.cpst = 2U;
    ops.idMedia        = kIdMedia;
    ops.cprmPacks.resize(2U);
    for(auto& pack : ops.cprmPacks) {
        pack.fill(0U);
    }
    const size_t firstChunk = std::min(mkbPayload.size(), kCprmMkbPackSize - kCprmMkbDescSize);
    std::memcpy(ops.cprmPacks[0].data() + kCprmMkbDescSize, mkbPayload.data(), firstChunk);
    if(mkbPayload.size() > firstChunk) {
        std::memcpy(ops.cprmPacks[1].data(), mkbPayload.data() + firstChunk, mkbPayload.size() - firstChunk);
    }

    // Real DVD-VR VR_MANGR.IFO files frequently exceed 64 KiB; verify 128 KiB file succeeds.
    std::vector<uint8_t> vrMangr(size_t{128} * 1024U, 0U);
    std::memcpy(vrMangr.data(), "DVD_RTR_VMG0", 12U);
    vrMangr[267] = 0x01U;
    putBe64(vrMangr, 268U, kVrKte);

    MockFileSystem fs;
    fs.addFile("/DVD_RTAV/VR_MANGR.IFO", vrMangr);

    CpxmContext ctx;
    const auto res = ctx.init("/mnt/disc/AUDIO_TS/AUDIO_TS.IFO", &fs, {}, &ops);
    ASSERT_TRUE(res.ok) << res.errorMessage;
    EXPECT_EQ(res.protection, ProtectionType::Cprm);
    EXPECT_TRUE(res.isOpticalDisc);
    EXPECT_EQ(ctx.mediaKey(), kMediaKey);
    EXPECT_EQ(ctx.vrKt(), kVrKt);
    EXPECT_EQ(ops.closeCount, 1);

    // First decrypt an MLP sector (0xA1) with a real CRC-16 major sync to discover apstb=3.
    auto plainMlp = buildPs1Sector(Ps1SectorSpec{.subStreamId = 0xA1U, .cciByte = 0x11U, .scramblingBits = 0x30U});
    const auto majorSync = buildValidMlpMajorSyncAu();
    std::memcpy(plainMlp.data() + kCpxmHeaderSize + 20U, majorSync.data(), majorSync.size());
    auto encMlp = plainMlp;
    encryptCprmSector(encMlp, kVrKt, 3U);

    ASSERT_TRUE(ctx.decryptBlocks(encMlp, true));
    EXPECT_EQ(ctx.cachedApstb(), 3U);
    EXPECT_EQ(std::memcmp(encMlp.data() + kCpxmHeaderSize, plainMlp.data() + kCpxmHeaderSize, kCpxmEncryptedSize), 0);

    // Then decrypt an LPCM sector (0xA0) with raw audio bytes (no MPEG-2 video start codes).
    const auto plainLpcm
        = buildPs1Sector(Ps1SectorSpec{.subStreamId = 0xA0U, .cciByte = 0x22U, .scramblingBits = 0x30U});
    auto encLpcm = plainLpcm;
    encryptCprmSector(encLpcm, kVrKt, 3U);

    ASSERT_TRUE(ctx.decryptBlocks(encLpcm, true));
    EXPECT_EQ(std::memcmp(encLpcm.data() + kCpxmHeaderSize, plainLpcm.data() + kCpxmHeaderSize, kCpxmEncryptedSize), 0);
}

TEST(CpxmDiscIntegrationTest, DvdaDiscOpenPathWithMockedCppmAndPermissionError)
{
    const auto tmpRoot
        = std::filesystem::temp_directory_path() / ("dvda_cpxm_test_" + std::to_string(static_cast<long>(::getpid())));
    const auto audioTs = tmpRoot / "AUDIO_TS";
    std::error_code ec;
    std::filesystem::remove_all(tmpRoot, ec);

    constexpr uint64_t kMediaKey = 0x002468ACE013579BULL;
    const CpxmDeviceKey& devKey  = cppmDeviceKeys()[4];

    std::vector<uint8_t> mkbPayload;
    const auto rVerify = buildMkbVerifyRecord(kMediaKey);
    const auto rCalc   = buildMkbCalcRecord(devKey, kMediaKey);
    const auto rEnd    = buildMkbEndRecord();
    mkbPayload.insert(mkbPayload.end(), rVerify.begin(), rVerify.end());
    mkbPayload.insert(mkbPayload.end(), rCalc.begin(), rCalc.end());
    mkbPayload.insert(mkbPayload.end(), rEnd.begin(), rEnd.end());

    const std::vector<int16_t> testSamples = {1000, -1000, 12345, -23456, 32767, -32768, 42, -42};
    auto aobSector                         = buildLpcm16StereoAobSector(testSamples, 0x30U);

    MockOpticalOps ops;
    ops.copyright.cpst = 1U;
    encryptCppmSector(aobSector, CppmKeys{.idAlbum = ops.idAlbum, .mediaKey = kMediaKey});

    writeBinaryFile(audioTs / "AUDIO_TS.IFO", buildMinimalAmgi(1U));
    writeBinaryFile(audioTs / "ATS_01_0.IFO", buildMinimalAtsi(0U, 90000U * 5U));
    writeBinaryFile(audioTs / "ATS_01_1.AOB", aobSector);
    writeBinaryFile(audioTs / "DVDAUDIO.MKB", wrapCppmMkbFile(mkbPayload));

    {
        DvdaDisc disc;
        ASSERT_TRUE(disc.openPath(audioTs / "AUDIO_TS.IFO", DecodeOptions{}, nullptr, nullptr, &ops))
            << disc.lastError();
        EXPECT_TRUE(disc.isOpticalDisc());
        EXPECT_EQ(disc.protectionType(), ProtectionType::Cppm);
        ASSERT_EQ(disc.tracks().size(), 1U);
        ASSERT_TRUE(disc.startTrack(0U));

        std::vector<uint8_t> pcm;
        PcmFormat fmt;
        const auto status = disc.readPcm(pcm, fmt);
        EXPECT_EQ(status, ReadPcmStatus::Data);
        EXPECT_EQ(fmt.sampleFormat, SampleFormat::S16);
        EXPECT_EQ(fmt.sampleRate, 48000U);
        EXPECT_EQ(fmt.channels, 2U);
        ASSERT_GE(pcm.size(), testSamples.size() * sizeof(int16_t));
        for(size_t i = 0; i < testSamples.size(); ++i) {
            int16_t decoded = 0;
            std::memcpy(&decoded, pcm.data() + (i * sizeof(int16_t)), sizeof(int16_t));
            EXPECT_EQ(decoded, testSamples[i]) << "sample index " << i;
        }
    }

    {
        MockOpticalOps deniedOps;
        deniedOps.openErrNo = EACCES;
        DvdaDisc disc;
        EXPECT_FALSE(disc.openPath(audioTs / "AUDIO_TS.IFO", DecodeOptions{}, nullptr, nullptr, &deniedOps));
        EXPECT_NE(disc.lastError().find("/dev/sr0"), std::string_view::npos);
        EXPECT_NE(disc.lastError().find("'optical' group"), std::string_view::npos);
    }

    std::filesystem::remove_all(tmpRoot, ec);
}

} // namespace
} // namespace dvda
