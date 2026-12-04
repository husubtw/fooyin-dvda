#include "core/dvda_disc.h"
#include "core/dvda_media.h"
#include "core/dvda_udf.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace {

using namespace dvda;

constexpr size_t kBlockSize = kDvdBlockSize;

void writeLe16(std::vector<uint8_t>& buf, size_t off, uint16_t v)
{
    buf[off + 0] = static_cast<uint8_t>(v & 0xFFU);
    buf[off + 1] = static_cast<uint8_t>((static_cast<uint32_t>(v) >> 8U) & 0xFFU);
}

void writeLe32(std::vector<uint8_t>& buf, size_t off, uint32_t v)
{
    buf[off + 0] = static_cast<uint8_t>(v & 0xFFU);
    buf[off + 1] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
    buf[off + 2] = static_cast<uint8_t>((v >> 16U) & 0xFFU);
    buf[off + 3] = static_cast<uint8_t>((v >> 24U) & 0xFFU);
}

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

struct UdfFeSpec
{
    uint32_t feRelLba{0};
    uint8_t fileType{0};
    uint32_t dataRelLba{0};
    uint32_t dataLen{0};
};

struct UdfFidSpec
{
    size_t dirBase{0};
    std::string_view name;
    uint32_t targetFeRelLba{0};
    uint8_t characteristics{0};
};

// Builds a minimal valid UDF 1.02 ISO image readable by libdvdread 7.1.1.
std::vector<uint8_t> buildSyntheticUdfIso(const std::string& volId,
                                          const std::vector<std::pair<std::string, std::vector<uint8_t>>>& audioTsFiles)
{
    constexpr uint32_t kPartStart = 300;
    constexpr uint32_t kPartLen   = 500;
    std::vector<uint8_t> iso(static_cast<size_t>(kPartStart + kPartLen) * kBlockSize, 0);

    const auto sectorOff = [](uint32_t lba) -> size_t {
        return static_cast<size_t>(lba) * kBlockSize;
    };

    // LBA 256: AVDP
    const size_t avdp = sectorOff(256);
    writeLe16(iso, avdp + 0, 2);                   // TagID = 2 (AVDP)
    writeLe32(iso, avdp + 16, 4U * kDvdBlockSize); // MVDS length
    writeLe32(iso, avdp + 20, 32);                 // MVDS location
    writeLe32(iso, avdp + 24, 4U * kDvdBlockSize); // RVDS length
    writeLe32(iso, avdp + 28, 32);                 // RVDS location

    // LBA 32: PVD
    const size_t pvd = sectorOff(32);
    writeLe16(iso, pvd + 0, 1); // TagID = 1 (PVD)
    iso[pvd + 24]     = 8;      // 8-bit OSTA compressed unicode
    const size_t vlen = std::min<size_t>(volId.size(), 30U);
    std::memcpy(iso.data() + pvd + 25, volId.data(), vlen);
    iso[pvd + 24 + 31] = static_cast<uint8_t>(vlen + 1U);

    // LBA 33: Partition Descriptor
    const size_t pd = sectorOff(33);
    writeLe16(iso, pd + 0, 5);  // TagID = 5 (PD)
    writeLe16(iso, pd + 22, 0); // PartitionNumber = 0
    writeLe32(iso, pd + 188, kPartStart);
    writeLe32(iso, pd + 192, kPartLen);

    // LBA 34: Logical Volume Descriptor
    const size_t lvd = sectorOff(34);
    writeLe16(iso, lvd + 0, 6); // TagID = 6 (LVD)
    writeLe32(iso, lvd + 212, kDvdBlockSize);
    writeLe32(iso, lvd + 248, kDvdBlockSize); // FSD LongAD length
    writeLe32(iso, lvd + 252, 0);             // FSD LongAD location = rel 0
    writeLe16(iso, lvd + 256, 0);             // FSD LongAD partition = 0

    // LBA 35: Terminating Descriptor
    writeLe16(iso, sectorOff(35), 8);

    // rel 0: FSD
    const size_t fsd = sectorOff(kPartStart + 0);
    writeLe16(iso, fsd + 0, 256);             // TagID = 256 (FSD)
    writeLe32(iso, fsd + 400, kDvdBlockSize); // RootICB length
    writeLe32(iso, fsd + 404, 1);             // RootICB location = rel 1
    writeLe16(iso, fsd + 408, 0);             // RootICB partition = 0

    const auto writeFileEntry = [&](UdfFeSpec spec) {
        const size_t fe = sectorOff(kPartStart + spec.feRelLba);
        writeLe16(iso, fe + 0, 261); // TagID = 261 (FE)
        iso[fe + 16 + 11] = spec.fileType;
        writeLe16(iso, fe + 16 + 18, 0); // flags: ShortAD (0)
        writeLe32(iso, fe + 56, spec.dataLen);
        writeLe32(iso, fe + 60, spec.dataLen);
        writeLe32(iso, fe + 168, 0); // L_EA
        writeLe32(iso, fe + 172, 8); // L_AD (1 ShortAD = 8 bytes)
        writeLe32(iso, fe + 176, spec.dataLen);
        writeLe32(iso, fe + 180, spec.dataRelLba);
    };

    const auto appendFid = [&](const UdfFidSpec& spec, size_t& cursor) {
        const size_t off = spec.dirBase + cursor;
        writeLe16(iso, off + 0, 257); // TagID = 257 (FID)
        iso[off + 18]  = spec.characteristics;
        const auto lfi = static_cast<uint8_t>(spec.name.size() + 1U); // +1 for OSTA CS0 byte (8)
        iso[off + 19]  = lfi;
        writeLe32(iso, off + 20, kDvdBlockSize); // ICB LongAD len
        writeLe32(iso, off + 24, spec.targetFeRelLba);
        writeLe16(iso, off + 28, 0);
        writeLe16(iso, off + 36, 0); // L_IU
        iso[off + 38] = 8;           // 8-bit OSTA
        std::memcpy(iso.data() + off + 39, spec.name.data(), spec.name.size());
        cursor += static_cast<size_t>(4U) * ((38U + static_cast<size_t>(lfi) + 3U) / 4U);
    };

    // Root dir FID block at rel 2
    size_t rootDirLen = 0;
    appendFid({.dirBase = sectorOff(kPartStart + 2), .name = "AUDIO_TS", .targetFeRelLba = 3, .characteristics = 2},
              rootDirLen);
    writeFileEntry({.feRelLba = 1, .fileType = 4, .dataRelLba = 2, .dataLen = static_cast<uint32_t>(rootDirLen)});

    // AUDIO_TS dir FID block at rel 4
    size_t audioDirLen   = 0;
    uint32_t nextDataRel = 20;
    for(size_t i = 0; i < audioTsFiles.size(); ++i) {
        const auto feRel            = static_cast<uint32_t>(5U + i);
        const auto& [name, content] = audioTsFiles[i];
        const auto blocks           = static_cast<uint32_t>((content.size() + kBlockSize - 1U) / kBlockSize);
        if(!content.empty()) {
            std::memcpy(iso.data() + sectorOff(kPartStart + nextDataRel), content.data(), content.size());
        }
        writeFileEntry({
            .feRelLba   = feRel,
            .fileType   = 5,
            .dataRelLba = nextDataRel,
            .dataLen    = static_cast<uint32_t>(content.size()),
        });
        appendFid({.dirBase = sectorOff(kPartStart + 4), .name = name, .targetFeRelLba = feRel, .characteristics = 0},
                  audioDirLen);
        nextDataRel += std::max(blocks, 1U);
    }
    writeFileEntry({.feRelLba = 3, .fileType = 4, .dataRelLba = 4, .dataLen = static_cast<uint32_t>(audioDirLen)});

    return iso;
}

struct PcmSectorFormat
{
    uint8_t g1BitsCode{0};
    uint8_t g1RateCode{0};
    uint8_t chAssign{0};
};

std::vector<uint8_t> makePs1PcmSector(PcmSectorFormat fmt, std::span<const uint8_t> payload)
{
    std::array<uint8_t, 9> extra{};
    extra[3] = static_cast<uint8_t>(static_cast<uint32_t>(fmt.g1BitsCode) << 4U);
    extra[4] = static_cast<uint8_t>(static_cast<uint32_t>(fmt.g1RateCode) << 4U);
    extra[6] = fmt.chAssign;

    std::vector<uint8_t> sector(kBlockSize, 0);
    sector[0] = 0x00;
    sector[1] = 0x00;
    sector[2] = 0x01;
    sector[3] = 0xBA;

    const size_t pesOff     = 14;
    const size_t ps1HdrLen  = 4U + extra.size();
    const size_t pesPayload = 3U + ps1HdrLen + payload.size();
    sector[pesOff + 0]      = 0x00;
    sector[pesOff + 1]      = 0x00;
    sector[pesOff + 2]      = 0x01;
    sector[pesOff + 3]      = 0xBD;
    writeBe16(sector, pesOff + 4, static_cast<uint16_t>(pesPayload));
    sector[pesOff + 6] = 0x80;
    sector[pesOff + 8] = 0x00;

    const size_t ps1Off = pesOff + 9;
    sector[ps1Off + 0]  = 0xA0;
    sector[ps1Off + 3]  = static_cast<uint8_t>(extra.size());
    std::memcpy(sector.data() + ps1Off + 4, extra.data(), extra.size());
    std::memcpy(sector.data() + ps1Off + ps1HdrLen, payload.data(), payload.size());
    return sector;
}

std::vector<uint8_t> makePs1MlpSector(std::span<const uint8_t> payload)
{
    std::array<uint8_t, 5> extra{};
    std::vector<uint8_t> sector(kBlockSize, 0);
    sector[0] = 0x00;
    sector[1] = 0x00;
    sector[2] = 0x01;
    sector[3] = 0xBA;

    const size_t pesOff     = 14;
    const size_t ps1HdrLen  = 4U + extra.size();
    const size_t pesPayload = 3U + ps1HdrLen + payload.size();
    sector[pesOff + 0]      = 0x00;
    sector[pesOff + 1]      = 0x00;
    sector[pesOff + 2]      = 0x01;
    sector[pesOff + 3]      = 0xBD;
    writeBe16(sector, pesOff + 4, static_cast<uint16_t>(pesPayload));
    sector[pesOff + 6] = 0x80;
    sector[pesOff + 8] = 0x00;

    const size_t ps1Off = pesOff + 9;
    sector[ps1Off + 0]  = 0xA1;
    sector[ps1Off + 3]  = static_cast<uint8_t>(extra.size());
    std::memcpy(sector.data() + ps1Off + 4, extra.data(), extra.size());
    std::memcpy(sector.data() + ps1Off + ps1HdrLen, payload.data(), payload.size());
    return sector;
}

std::vector<uint8_t> makeSimpleAmgi(uint8_t audioTitlesets)
{
    std::vector<uint8_t> buf(kBlockSize, 0);
    std::memcpy(buf.data(), "DVDAUDIO-AMG", 12);
    buf[0x3F] = audioTitlesets;
    return buf;
}

struct TrackSpec
{
    uint8_t dm{0xFF};
    uint32_t pts{900000};
    uint32_t first{0};
    uint32_t last{0};
};

std::vector<uint8_t> makeSimpleAtsi(uint32_t aobsLastSector, const std::vector<TrackSpec>& tracks)
{
    std::vector<uint8_t> buf(0x1000, 0);
    std::memcpy(buf.data(), "DVDAUDIO-ATS", 12);
    writeBe32(buf, 0x00C, aobsLastSector + 4U);
    writeBe32(buf, 0x01C, 1U); // 2*(1+1) = 4
    writeBe32(buf, 0x0C0, 0U); // audio titleset

    // Matrix 0: simple stereo pass-through
    const size_t m0 = 0x180;
    buf[m0 + 2]     = 0; // ch0 L = 1.0
    buf[m0 + 3]     = 255;
    buf[m0 + 4]     = 255;
    buf[m0 + 5]     = 0; // ch1 R = 1.0

    const size_t pgcit = 0x0800;
    writeBe16(buf, pgcit + 0, 1);
    writeBe32(buf, pgcit + 4, 0x7FF);
    buf[pgcit + 8] = 1;
    writeBe32(buf, pgcit + 12, 16);

    const size_t titleOff     = pgcit + 16;
    const auto sectorTableRel = static_cast<uint16_t>(16U + (tracks.size() * 20U));
    buf[titleOff + 2]         = static_cast<uint8_t>(tracks.size());
    buf[titleOff + 3]         = static_cast<uint8_t>(tracks.size());
    writeBe16(buf, titleOff + 12, sectorTableRel);

    for(size_t i = 0; i < tracks.size(); ++i) {
        const size_t tsOff = titleOff + 16U + (i * 20U);
        buf[tsOff + 1]     = tracks[i].dm;
        buf[tsOff + 4]     = static_cast<uint8_t>(i + 1U);
        writeBe32(buf, tsOff + 10, tracks[i].pts);

        const size_t spOff = titleOff + sectorTableRel + (i * 12U);
        writeBe32(buf, spOff + 4, tracks[i].first);
        writeBe32(buf, spOff + 8, tracks[i].last);
    }
    return buf;
}

class MockMetabase final : public MetabaseHook
{
public:
    void setTitle(SubsongId id, std::string title)
    {
        m_titles[id.nativeRaw()] = std::move(title);
    }

    [[nodiscard]] bool hasTags(SubsongId id) const override
    {
        return m_titles.contains(id.nativeRaw());
    }

    [[nodiscard]] std::string titleOverride(SubsongId id) const override
    {
        if(const auto it = m_titles.find(id.nativeRaw()); it != m_titles.end()) {
            return it->second;
        }
        return {};
    }

private:
    std::unordered_map<uint32_t, std::string> m_titles;
};

class InMemoryFs final : public DvdaFileSystem
{
public:
    void add(std::string_view name, std::vector<uint8_t> data)
    {
        m_files[toUpperAscii(name)] = std::move(data);
    }

    [[nodiscard]] std::unique_ptr<RandomAccessStream> openFile(std::string_view relativePath) const override
    {
        if(const auto it = m_files.find(toUpperAscii(relativePath)); it != m_files.end()) {
            return std::make_unique<MemoryStream>(it->second);
        }
        return nullptr;
    }

    [[nodiscard]] bool fileExists(std::string_view relativePath) const override
    {
        return m_files.contains(toUpperAscii(relativePath));
    }

private:
    std::unordered_map<std::string, std::vector<uint8_t>> m_files;
};

bool generateMlpBytes(std::vector<uint8_t>& outMlp)
{
    const auto tempPath
        = std::filesystem::temp_directory_path() / ("dvda_disc_test_" + std::to_string(::getpid()) + ".mlp");
    const pid_t pid = ::fork();
    if(pid < 0) {
        return false;
    }
    if(pid == 0) {
        std::vector<std::string> args = {
            "ffmpeg",
            "-y",
            "-hide_banner",
            "-loglevel",
            "error",
            "-f",
            "lavfi",
            "-i",
            "sine=frequency=440:sample_rate=48000:duration=0.15",
            "-af",
            "aformat=sample_fmts=s16:channel_layouts=stereo",
            "-c:a",
            "mlp",
            "-strict",
            "-2",
            tempPath.string(),
        };
        std::vector<char*> argv;
        argv.reserve(args.size() + 1U);
        for(auto& s : args) {
            argv.push_back(s.data());
        }
        argv.push_back(nullptr);
        ::execvp(argv[0], argv.data());
        ::_exit(127);
    }
    int status = 0;
    while(::waitpid(pid, &status, 0) < 0 && errno == EINTR) { }
    std::ifstream ifs(tempPath, std::ios::binary);
    outMlp.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
    std::error_code ec;
    std::filesystem::remove(tempPath, ec);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 && !outMlp.empty();
}

TEST(MediaTest, PathDispatchSacdExclusionAndSiblingAob)
{
    EXPECT_EQ(detectMediaTypeByPath("/disc/album.ISO"), MediaType::Iso);
    EXPECT_EQ(detectMediaTypeByPath("/disc/AUDIO_TS/audio_ts.ifo"), MediaType::Ifo);
    EXPECT_EQ(detectMediaTypeByPath("/disc/AUDIO_TS/ATS_01_0.IFO"), MediaType::Unknown);
    EXPECT_EQ(detectMediaTypeByPath("/disc/VIDEO_TS/VIDEO_TS.IFO"), MediaType::Unknown);
    EXPECT_EQ(detectMediaTypeByPath("/disc/ATS_01_1.aob"), MediaType::Aob);
    EXPECT_EQ(detectMediaTypeByPath("/disc/track.mlp"), MediaType::Mlp);
    EXPECT_EQ(detectMediaTypeByPath("/disc/track.THD"), MediaType::Thd);

    // SACDMTOC at 0xFF000 must be detected and rejected
    std::vector<uint8_t> sacdBuf(static_cast<size_t>(512U) * kBlockSize, 0);
    std::memcpy(sacdBuf.data() + (static_cast<size_t>(510U) * kBlockSize), "SACDMTOC", 8);
    const auto sacdStream = std::make_shared<MemoryStream>(sacdBuf);
    EXPECT_TRUE(isSacdIso(*sacdStream));
    EXPECT_EQ(UdfFileSystem::open(sacdStream), nullptr);

    // Sibling AUDIO_TS.IFO check
    const auto tempDir = std::filesystem::temp_directory_path() / ("dvda_sibling_" + std::to_string(::getpid()));
    std::filesystem::create_directories(tempDir);
    const auto aobPath = tempDir / "ATS_01_1.AOB";
    std::ofstream(aobPath).put('x');
    EXPECT_FALSE(hasSiblingAudioTsIfo(aobPath));
    std::ofstream(tempDir / "audio_ts.ifo").put('x');
    EXPECT_TRUE(hasSiblingAudioTsIfo(aobPath));
    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
}

TEST(UdfDiscTest, OpensSyntheticUdfIsoEnumeratesAndDecodes)
{
    const std::vector<uint8_t> pcmSamples(16, 0x11); // 4 stereo 16-bit frames
    const auto aob = makePs1PcmSector({.g1BitsCode = 0, .g1RateCode = 0, .chAssign = 1}, pcmSamples);
    const auto iso = buildSyntheticUdfIso(
        "TEST_DVDA", {
                         {"AUDIO_TS.IFO", makeSimpleAmgi(1)},
                         {"ATS_01_0.IFO", makeSimpleAtsi(0, {{.dm = 0, .pts = 900000, .first = 0, .last = 0}})},
                         {"ATS_01_1.AOB", aob},
                     });

    const auto isoStream = std::make_shared<MemoryStream>(iso);
    auto udfFs           = UdfFileSystem::open(isoStream);
    ASSERT_NE(udfFs, nullptr);
    EXPECT_EQ(udfFs->volumeId(), "TEST_DVDA");
    EXPECT_TRUE(udfFs->fileExists("AUDIO_TS.IFO"));
    EXPECT_TRUE(udfFs->fileExists("ATS_01_1.AOB"));

    DvdaDisc disc;
    ASSERT_TRUE(disc.openIso(isoStream));
    ASSERT_EQ(disc.tracks().size(), 2U); // native + stereo downmix (matrix 0)
    EXPECT_EQ(disc.tracks()[0].subsongId, SubsongId::encode(1, 1, 1, false));
    EXPECT_EQ(disc.tracks()[1].subsongId, SubsongId::encode(1, 1, 1, true));
    EXPECT_EQ(disc.tracks()[0].trackNumber, 1U);
    EXPECT_EQ(disc.tracks()[1].trackNumber, 1U); // C1: Pass 2 downmix resets trackNumber to 1..M
    EXPECT_EQ(disc.tracks()[0].title, "L-R 16/48000");
    EXPECT_EQ(disc.tracks()[1].title, "L-R 16/48000 (stereo downmix)");
    EXPECT_EQ(disc.tracks()[1].reportedChannels(), 2U);

    ASSERT_TRUE(disc.startTrack(0));
    std::vector<uint8_t> pcmOut;
    PcmFormat fmt;
    EXPECT_EQ(disc.readPcm(pcmOut, fmt), ReadPcmStatus::Data);
    EXPECT_EQ(pcmOut.size(), pcmSamples.size());
    EXPECT_EQ(fmt.sampleRate, 48000U);
    EXPECT_EQ(fmt.channels, 2U);
    EXPECT_EQ(disc.readPcm(pcmOut, fmt), ReadPcmStatus::EndOfStream);

    // Seek on single-block track (block_last == block_first) must not underflow!
    EXPECT_TRUE(disc.seek(-5.0));
    EXPECT_TRUE(disc.seek(999.0));
    pcmOut.clear();
    EXPECT_EQ(disc.readPcm(pcmOut, fmt), ReadPcmStatus::Data);
    EXPECT_EQ(pcmOut.size(), pcmSamples.size());
}

TEST(DiscFilterTest, PreferableModeShortTracksAndMetabaseFiltering)
{
    const auto makeFs = [] {
        auto fs = std::make_unique<InMemoryFs>();
        fs->add("AUDIO_TS.IFO", makeSimpleAmgi(1));
        fs->add("ATS_01_0.IFO", makeSimpleAtsi(2, {
                                                      {.dm = 0, .pts = 900000, .first = 0, .last = 0},
                                                      {.dm = 0xFF, .pts = 225000, .first = 1, .last = 1},
                                                      {.dm = 0xFF, .pts = 270000, .first = 2, .last = 2},
                                                  }));
        std::vector<uint8_t> aob;
        const std::vector<uint8_t> s6(24, 0x01);
        const std::vector<uint8_t> s2(8, 0x02);
        auto blk0 = makePs1PcmSector({.g1BitsCode = 0, .g1RateCode = 0, .chAssign = 12}, s6);
        auto blk1 = makePs1PcmSector({.g1BitsCode = 0, .g1RateCode = 0, .chAssign = 1}, s2);
        auto blk2 = makePs1PcmSector({.g1BitsCode = 0, .g1RateCode = 0, .chAssign = 1}, s2);
        aob.insert(aob.end(), blk0.begin(), blk0.end());
        aob.insert(aob.end(), blk1.begin(), blk1.end());
        aob.insert(aob.end(), blk2.begin(), blk2.end());
        fs->add("ATS_01_1.AOB", std::move(aob));
        return fs;
    };

    {
        DecodeOptions opts;
        opts.preferableMode = PreferableMode::Stereo;
        opts.noShortTracks  = true;
        DvdaDisc disc;
        ASSERT_TRUE(disc.openDirectory(makeFs(), opts));
        ASSERT_EQ(disc.tracks().size(), 2U);
        EXPECT_EQ(disc.tracks()[0].subsongId, SubsongId::encode(1, 1, 3, false));
        EXPECT_EQ(disc.tracks()[0].trackNumber, 1U);
        EXPECT_EQ(disc.tracks()[1].subsongId, SubsongId::encode(1, 1, 1, true));
        EXPECT_EQ(disc.tracks()[1].trackNumber, 1U); // C1: Pass 2 downmix resets to 1
    }

    // C1: Verify multi-track native (1..3) + downmix (1) numbering with PreferableMode::None
    {
        DvdaDisc disc;
        ASSERT_TRUE(disc.openDirectory(makeFs()));
        ASSERT_EQ(disc.tracks().size(), 4U);
        EXPECT_EQ(disc.tracks()[0].trackNumber, 1U);
        EXPECT_EQ(disc.tracks()[1].trackNumber, 2U);
        EXPECT_EQ(disc.tracks()[2].trackNumber, 3U);
        EXPECT_EQ(disc.tracks()[3].trackNumber, 1U);
        EXPECT_TRUE(disc.tracks()[3].isDownmix);
    }

    {
        DecodeOptions opts;
        opts.preferableMode = PreferableMode::Multichannel;
        DvdaDisc disc;
        ASSERT_TRUE(disc.openDirectory(makeFs(), opts));
        ASSERT_EQ(disc.tracks().size(), 1U);
        EXPECT_EQ(disc.tracks()[0].subsongId, SubsongId::encode(1, 1, 1, false));
    }

    {
        MockMetabase mb;
        mb.setTitle(SubsongId::encode(1, 1, 1, false), "Track One");
        DecodeOptions opts;
        opts.noUntaggedTracks = true;
        DvdaDisc disc;
        ASSERT_TRUE(disc.openDirectory(makeFs(), opts, nullptr, &mb));
        ASSERT_EQ(disc.tracks().size(), 2U);
        EXPECT_EQ(disc.tracks()[0].title, "Track One");
        EXPECT_EQ(disc.tracks()[1].title, "Track One (stereo downmix)");
    }
}

TEST(DiscStreamTest, TailLookaheadMultiBlockAndMidStreamResync)
{
    std::vector<uint8_t> mlpBytes;
    ASSERT_TRUE(generateMlpBytes(mlpBytes));
    ASSERT_GT(mlpBytes.size(), 2000U);

    size_t lastTrack1Sync = 0;
    size_t scanPos        = 0;
    while(const auto found = findMajorSyncOffset(mlpBytes, scanPos)) {
        lastTrack1Sync = *found;
        scanPos        = *found + 1U;
    }
    const size_t tailBytesAfterLastSync = mlpBytes.size() - lastTrack1Sync;
    ASSERT_GT(tailBytesAfterLastSync, 150U);

    std::vector<uint8_t> combinedStream = mlpBytes;
    combinedStream.insert(combinedStream.end(), mlpBytes.begin(), mlpBytes.end());

    constexpr size_t kChunk = 50;
    std::vector<uint8_t> aob;
    uint32_t totalBlocks = 0;
    for(size_t off = 0; off < combinedStream.size(); off += kChunk) {
        const size_t len = std::min(kChunk, combinedStream.size() - off);
        auto sec         = makePs1MlpSector(std::span<const uint8_t>(combinedStream.data() + off, len));
        aob.insert(aob.end(), sec.begin(), sec.end());
        ++totalBlocks;
    }

    const auto track1LastBlock = static_cast<uint32_t>((lastTrack1Sync + 8U) / kChunk);
    const auto track2StartBlk  = static_cast<uint32_t>(mlpBytes.size() / kChunk);
    ASSERT_GT(track2StartBlk, track1LastBlock + 1U);
    ASSERT_LE(track2StartBlk - track1LastBlock, 7U);

    auto fs = std::make_unique<InMemoryFs>();
    fs->add("AUDIO_TS.IFO", makeSimpleAmgi(1));
    fs->add("ATS_01_0.IFO",
            makeSimpleAtsi(totalBlocks - 1U, {{.dm = 0xFF, .pts = 900000, .first = 0, .last = track1LastBlock}}));
    fs->add("ATS_01_1.AOB", aob);

    DvdaDisc disc;
    ASSERT_TRUE(disc.openDirectory(std::move(fs)));
    ASSERT_EQ(disc.tracks().size(), 1U);
    ASSERT_TRUE(disc.startTrack(0));

    std::vector<uint8_t> decodedFromDisc;
    PcmFormat fmt;
    while(disc.readPcm(decodedFromDisc, fmt) == ReadPcmStatus::Data) { }

    DvdaDisc refDisc;
    ASSERT_TRUE(refDisc.openStandaloneMlp(std::make_shared<MemoryStream>(mlpBytes), MediaType::Mlp));
    ASSERT_TRUE(refDisc.startTrack(0));
    std::vector<uint8_t> refPcm;
    PcmFormat refFmt;
    while(refDisc.readPcm(refPcm, refFmt) == ReadPcmStatus::Data) { }
    EXPECT_EQ(decodedFromDisc, refPcm);

    std::vector<uint8_t> corrupted(64, 0x55);
    corrupted[4] = 0xF8;
    corrupted[5] = 0x72;
    corrupted[6] = 0x6F;
    corrupted[7] = 0xBB; // fake sync at offset 0 with garbage body
    corrupted.insert(corrupted.end(), mlpBytes.begin(), mlpBytes.end());

    DvdaDisc resyncDisc;
    ASSERT_TRUE(resyncDisc.openStandaloneMlp(std::make_shared<MemoryStream>(corrupted), MediaType::Mlp));
    ASSERT_TRUE(resyncDisc.startTrack(0));
    std::vector<uint8_t> resyncPcm;
    PcmFormat resyncFmt;
    while(resyncDisc.readPcm(resyncPcm, resyncFmt) == ReadPcmStatus::Data) { }
    EXPECT_EQ(resyncPcm, refPcm);
}

TEST(DiscStreamTest, StandaloneAobMidStreamPcmFormatChange)
{
    const std::vector<uint8_t> s16Payload(16, 0x10); // 16/48 stereo (4 frames)
    const std::vector<uint8_t> s24Payload(24, 0x20); // 24/96 stereo (4 frames)
    auto blk0 = makePs1PcmSector({.g1BitsCode = 0, .g1RateCode = 0, .chAssign = 1}, s16Payload);
    auto blk1 = makePs1PcmSector({.g1BitsCode = 2, .g1RateCode = 1, .chAssign = 1}, s24Payload);
    std::vector<uint8_t> aob;
    aob.insert(aob.end(), blk0.begin(), blk0.end());
    aob.insert(aob.end(), blk1.begin(), blk1.end());

    DvdaDisc disc;
    ASSERT_TRUE(disc.openStandaloneAob(std::make_shared<MemoryStream>(aob)));
    ASSERT_EQ(disc.tracks().size(), 1U); // standalone AOB checks can_downmix (false for PCM)
    ASSERT_TRUE(disc.startTrack(0));

    std::vector<uint8_t> out1;
    PcmFormat fmt1;
    ASSERT_EQ(disc.readPcm(out1, fmt1), ReadPcmStatus::Data);
    EXPECT_EQ(fmt1.sampleFormat, SampleFormat::S16);
    EXPECT_EQ(fmt1.sampleRate, 48000U);
    EXPECT_EQ(out1.size(), 16U);

    std::vector<uint8_t> out2;
    PcmFormat fmt2;
    ASSERT_EQ(disc.readPcm(out2, fmt2), ReadPcmStatus::Data);
    EXPECT_EQ(fmt2.sampleFormat, SampleFormat::S24In32);
    EXPECT_EQ(fmt2.sampleRate, 96000U);
    EXPECT_EQ(out2.size(), 32U); // 4 frames * 2ch * 4B = 32B

    EXPECT_EQ(disc.readPcm(out2, fmt2), ReadPcmStatus::EndOfStream);
}

TEST(DiscParityTest, StandaloneNeverFiltersNativeAndResyncPreservesOffsetZeroSync)
{
    // A6: Standalone stereo .aob (< 3.0s) must still load native track under NoShortTracks + Multichannel.
    const auto blk
        = makePs1PcmSector({.g1BitsCode = 0, .g1RateCode = 0, .chAssign = 1}, std::vector<uint8_t>(16, 0x10));
    {
        DecodeOptions opts;
        opts.noShortTracks  = true;
        opts.preferableMode = PreferableMode::Multichannel;
        DvdaDisc aobDisc;
        ASSERT_TRUE(aobDisc.openStandaloneAob(std::make_shared<MemoryStream>(blk), opts));
        ASSERT_EQ(aobDisc.tracks().size(), 1U);
        EXPECT_EQ(aobDisc.tracks()[0].trackNumber, 1U);
        EXPECT_FALSE(aobDisc.tracks()[0].isDownmix);
    }

    // A6 + A7: Standalone short stereo .mlp under NoShortTracks + Multichannel loads native track,
    // and mid-stream corruption followed immediately by a valid major sync at packet boundary resyncs
    // without skipping that valid major sync.
    std::vector<uint8_t> mlpBytes;
    ASSERT_TRUE(generateMlpBytes(mlpBytes));
    ASSERT_GT(mlpBytes.size(), 200U);

    {
        DecodeOptions opts;
        opts.noShortTracks  = true;
        opts.preferableMode = PreferableMode::Multichannel;
        DvdaDisc mlpDisc;
        ASSERT_TRUE(mlpDisc.openStandaloneMlp(std::make_shared<MemoryStream>(mlpBytes), MediaType::Mlp, opts));
        ASSERT_EQ(mlpDisc.tracks().size(), 1U);
        EXPECT_EQ(mlpDisc.tracks()[0].trackNumber, 1U);
        EXPECT_FALSE(mlpDisc.tracks()[0].isDownmix);
    }

    // Build a stream: [valid MLP first segment] + [corrupt AU with valid 4B length header] + [valid full MLP stream]
    const auto secondSync = findMajorSyncOffset(mlpBytes, 1U);
    ASSERT_TRUE(secondSync.has_value());
    std::vector<uint8_t> damaged(mlpBytes.begin(), mlpBytes.begin() + static_cast<std::ptrdiff_t>(*secondSync));
    // Insert a corrupted 32-byte (16-word) minor access unit immediately before the real major sync
    std::vector<uint8_t> corruptAu(32, 0xFF);
    corruptAu[0] = 0x00;
    corruptAu[1] = 0x10; // 16 16-bit words = 32 bytes
    corruptAu[2] = 0x00;
    corruptAu[3] = 0x00;
    damaged.insert(damaged.end(), corruptAu.begin(), corruptAu.end());
    damaged.insert(damaged.end(), mlpBytes.begin(), mlpBytes.end());

    DvdaDisc refDisc;
    ASSERT_TRUE(refDisc.openStandaloneMlp(std::make_shared<MemoryStream>(mlpBytes), MediaType::Mlp));
    ASSERT_TRUE(refDisc.startTrack(0));
    std::vector<uint8_t> refPcm;
    PcmFormat refFmt;
    while(refDisc.readPcm(refPcm, refFmt) == ReadPcmStatus::Data) { }

    DvdaDisc damagedDisc;
    ASSERT_TRUE(damagedDisc.openStandaloneMlp(std::make_shared<MemoryStream>(damaged), MediaType::Mlp));
    ASSERT_TRUE(damagedDisc.startTrack(0));
    std::vector<uint8_t> damagedPcm;
    PcmFormat damagedFmt;
    while(damagedDisc.readPcm(damagedPcm, damagedFmt) == ReadPcmStatus::Data) { }
    // Must decode at least the entire second full MLP stream (proving offset-0 major sync was NOT skipped)
    EXPECT_GE(damagedPcm.size(), refPcm.size());
}

} // namespace
