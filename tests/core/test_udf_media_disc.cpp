#include "core/dvda_disc.h"
#include "core/dvda_media.h"
#include "core/dvda_udf.h"
#include "test_dvda_fixtures.h"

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
using namespace dvda::test;

constexpr size_t kBlockSize = kDvdBlockSize;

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

TEST(UdfDiscTest, RejectsEncryptedIsoByPesScramblingBitsAndAllowsStaleMkb)
{
    const std::vector<uint8_t> pcmSamples(16, 0x11);
    const std::vector<uint8_t> staleMkb{'D', 'V', 'D', 'A', 'U', 'D', 'I', 'O', '.', 'M', 'K', 'B', 0, 0, 0, 0};

    // 1. Decrypted ISO containing a stale DVDAUDIO.MKB with PES_scrambling_control == 0 must open cleanly.
    {
        const auto plainAob = makePs1PcmSector({.g1BitsCode = 0, .g1RateCode = 0, .chAssign = 1}, pcmSamples);
        const auto iso      = buildSyntheticUdfIso(
            "DECRYPTED_STALE_MKB",
            {
                {"AUDIO_TS.IFO", makeSimpleAmgi(1)},
                {"ATS_01_0.IFO", makeSimpleAtsi(0, {{.dm = 0xFF, .pts = 900000, .first = 0, .last = 0}})},
                {"ATS_01_1.AOB", plainAob},
                {"DVDAUDIO.MKB", staleMkb},
            });
        DvdaDisc disc;
        ASSERT_TRUE(disc.openIso(std::make_shared<MemoryStream>(iso))) << disc.lastError();
        EXPECT_EQ(disc.tracks().size(), 1U);
    }

    // 2. Scrambled LPCM ISO (PES_scrambling_control = 0x30) even without DVDAUDIO.MKB must return an error.
    {
        auto scrambledLpcm = makePs1PcmSector({.g1BitsCode = 0, .g1RateCode = 0, .chAssign = 1}, pcmSamples);
        scrambledLpcm[20]  = static_cast<uint8_t>((scrambledLpcm[20] & 0xCFU) | 0x30U);
        const auto iso     = buildSyntheticUdfIso(
            "ENCRYPTED_LPCM",
            {
                {"AUDIO_TS.IFO", makeSimpleAmgi(1)},
                {"ATS_01_0.IFO", makeSimpleAtsi(0, {{.dm = 0xFF, .pts = 900000, .first = 0, .last = 0}})},
                {"ATS_01_1.AOB", scrambledLpcm},
            });
        DvdaDisc disc;
        EXPECT_FALSE(disc.openIso(std::make_shared<MemoryStream>(iso)));
        EXPECT_NE(disc.lastError().find("CPPM/CPRM"), std::string_view::npos) << disc.lastError();
        EXPECT_TRUE(disc.tracks().empty());
    }

    // 3. Scrambled MLP ISO (PES_scrambling_control = 0x20 with DVDAUDIO.MKB) must return an error instead of 0 tracks.
    {
        auto scrambledMlp = makePs1MlpSector(std::vector<uint8_t>(64, 0xAA));
        scrambledMlp[20]  = static_cast<uint8_t>((scrambledMlp[20] & 0xCFU) | 0x20U);
        const auto iso    = buildSyntheticUdfIso(
            "ENCRYPTED_MLP",
            {
                {"AUDIO_TS.IFO", makeSimpleAmgi(1)},
                {"ATS_01_0.IFO", makeSimpleAtsi(0, {{.dm = 0xFF, .pts = 900000, .first = 0, .last = 0}})},
                {"ATS_01_1.AOB", scrambledMlp},
                {"DVDAUDIO.MKB", staleMkb},
            });
        DvdaDisc disc;
        EXPECT_FALSE(disc.openIso(std::make_shared<MemoryStream>(iso)));
        EXPECT_NE(disc.lastError().find("CPPM/CPRM"), std::string_view::npos) << disc.lastError();
        EXPECT_TRUE(disc.tracks().empty());
    }

    // 4. Multi-titleset ISO where Titleset 1 is unencrypted and Titleset 2 is scrambled must be rejected.
    {
        const auto plainAob = makePs1PcmSector({.g1BitsCode = 0, .g1RateCode = 0, .chAssign = 1}, pcmSamples);
        auto scrambledTs2   = plainAob;
        scrambledTs2[20]    = static_cast<uint8_t>((scrambledTs2[20] & 0xCFU) | 0x30U);
        const auto iso      = buildSyntheticUdfIso(
            "MIXED_TS_ISO",
            {
                {"AUDIO_TS.IFO", makeSimpleAmgi(2)},
                {"ATS_01_0.IFO", makeSimpleAtsi(0, {{.dm = 0xFF, .pts = 900000, .first = 0, .last = 0}})},
                {"ATS_01_1.AOB", plainAob},
                {"ATS_02_0.IFO", makeSimpleAtsi(0, {{.dm = 0xFF, .pts = 900000, .first = 0, .last = 0}})},
                {"ATS_02_1.AOB", scrambledTs2},
            });
        DvdaDisc disc;
        EXPECT_FALSE(disc.openIso(std::make_shared<MemoryStream>(iso)));
        EXPECT_NE(disc.lastError().find("CPPM/CPRM"), std::string_view::npos) << disc.lastError();
    }

    // 5. Unpacked encrypted AUDIO_TS folder and standalone scrambled .aob without a decryptor must be rejected.
    {
        auto scrambledAob = makePs1PcmSector({.g1BitsCode = 0, .g1RateCode = 0, .chAssign = 1}, pcmSamples);
        scrambledAob[20]  = static_cast<uint8_t>((scrambledAob[20] & 0xCFU) | 0x30U);

        auto fs = std::make_unique<InMemoryFs>();
        fs->add("AUDIO_TS.IFO", makeSimpleAmgi(1));
        fs->add("ATS_01_0.IFO", makeSimpleAtsi(0, {{.dm = 0xFF, .pts = 900000, .first = 0, .last = 0}}));
        fs->add("ATS_01_1.AOB", scrambledAob);
        DvdaDisc dirDisc;
        EXPECT_FALSE(dirDisc.openDirectory(std::move(fs)));
        EXPECT_NE(dirDisc.lastError().find("CPPM/CPRM"), std::string_view::npos) << dirDisc.lastError();

        DvdaDisc aobDisc;
        EXPECT_FALSE(aobDisc.openStandaloneAob(std::make_shared<MemoryStream>(scrambledAob)));
        EXPECT_NE(aobDisc.lastError().find("CPPM/CPRM"), std::string_view::npos) << aobDisc.lastError();
    }
}

TEST(UdfDiscTest, BuiltinUdfFallbackMatchesLibdvdreadAndHandlesEdgeCases)
{
    const std::vector<uint8_t> pcmSamples(16, 0x2A);
    const auto aob  = makePs1PcmSector({.g1BitsCode = 0, .g1RateCode = 0, .chAssign = 1}, pcmSamples);
    const auto amgi = makeSimpleAmgi(1);
    const auto atsi = makeSimpleAtsi(0, {{.dm = 0, .pts = 900000, .first = 0, .last = 0}});
    const std::vector<uint8_t> mkb{'D', 'V', 'D', 'A', 'U', 'D', 'I', 'O', '.', 'M', 'K', 'B', 0, 0, 0, 0};

    const auto iso = buildSyntheticUdfIso("BUILTIN_DVDA", {
                                                              {"AUDIO_TS.IFO", amgi},
                                                              {"ATS_01_0.IFO", atsi},
                                                              {"ATS_01_1.AOB", aob},
                                                              {"DVDAUDIO.MKB", mkb},
                                                          });

    const auto isoStream = std::make_shared<MemoryStream>(iso);
    auto libFs           = UdfFileSystem::open(isoStream);
    auto builtinFs       = UdfFileSystem::openBuiltinUdf(isoStream);
    ASSERT_NE(libFs, nullptr);
    ASSERT_NE(builtinFs, nullptr);

    EXPECT_EQ(builtinFs->volumeId(), libFs->volumeId());
    EXPECT_EQ(builtinFs->entries().size(), libFs->entries().size());
    for(const auto& [key, entry] : libFs->entries()) {
        const auto it = builtinFs->entries().find(key);
        ASSERT_NE(it, builtinFs->entries().end()) << "Missing key in builtin UDF: " << key;
        EXPECT_EQ(it->second.lba, entry.lba) << key;
        EXPECT_EQ(it->second.size, entry.size) << key;
    }

    const auto readAob = builtinFs->readFileBounded("ATS_01_1.AOB", kBlockSize * 2U);
    ASSERT_TRUE(readAob.has_value());
    EXPECT_EQ(*readAob, aob);

    // Backup AVDP (at lastSector - 256) + RVDS fallback (MVDS zeroed, RVDS moved to LBA 40)
    auto backupIso            = iso;
    const size_t totalSectors = backupIso.size() / kBlockSize;
    ASSERT_GT(totalSectors, 300U);
    const size_t backupAvdpOff = (totalSectors - 257U) * kBlockSize;
    std::memcpy(backupIso.data() + (40U * kBlockSize), backupIso.data() + (32U * kBlockSize), 4U * kBlockSize);
    std::memset(backupIso.data() + (32U * kBlockSize), 0, 4U * kBlockSize);
    std::memset(backupIso.data() + (256U * kBlockSize), 0, kBlockSize);
    writeLe16(backupIso, backupAvdpOff + 0U, 2U);
    writeLe32(backupIso, backupAvdpOff + 16U, 4U * kDvdBlockSize);
    writeLe32(backupIso, backupAvdpOff + 20U, 32U); // zeroed MVDS
    writeLe32(backupIso, backupAvdpOff + 24U, 4U * kDvdBlockSize);
    writeLe32(backupIso, backupAvdpOff + 28U, 40U); // valid RVDS

    auto backupFs = UdfFileSystem::openBuiltinUdf(std::make_shared<MemoryStream>(backupIso));
    ASSERT_NE(backupFs, nullptr);
    EXPECT_EQ(backupFs->volumeId(), "BUILTIN_DVDA");
    EXPECT_TRUE(backupFs->fileExists("AUDIO_TS.IFO"));
    EXPECT_TRUE(backupFs->fileExists("ATS_01_1.AOB"));

    // Inline root directory (icbFlags & 7 == 3) + 16-bit OSTA CS0 name + skipped deleted FID
    auto inlineIso     = iso;
    const size_t feOff = static_cast<size_t>(300U + 1U) * kBlockSize;
    std::memset(inlineIso.data() + feOff + 176U, 0, kBlockSize - 176U);
    writeLe16(inlineIso, feOff + 16U + 18U, 3U); // inline allocation descriptor
    size_t cur = 0;
    // Deleted FID for AUDIO_TS pointing to invalid ICB 999 (must be skipped)
    {
        const size_t off = feOff + 176U + cur;
        writeLe16(inlineIso, off + 0U, 257U);
        inlineIso[off + 18U] = 0x06U; // directory | deleted
        inlineIso[off + 19U] = 9U;
        writeLe32(inlineIso, off + 20U, kDvdBlockSize);
        writeLe32(inlineIso, off + 24U, 999U);
        inlineIso[off + 38U] = 8U;
        std::memcpy(inlineIso.data() + off + 39U, "AUDIO_TS", 8U);
        cur += size_t{4U} * ((size_t{38U} + size_t{9U} + size_t{3U}) / size_t{4U});
    }
    // Live 16-bit OSTA CS0 FID for "audio_ts" pointing to valid ICB 3
    {
        const std::string_view name = "audio_ts";
        const size_t off            = feOff + 176U + cur;
        writeLe16(inlineIso, off + 0U, 257U);
        inlineIso[off + 18U] = 0x02U; // directory
        const auto lfi       = static_cast<uint8_t>(1U + (name.size() * 2U));
        inlineIso[off + 19U] = lfi;
        writeLe32(inlineIso, off + 20U, kDvdBlockSize);
        writeLe32(inlineIso, off + 24U, 3U);
        inlineIso[off + 38U] = 16U;
        for(size_t i = 0; i < name.size(); ++i) {
            inlineIso[off + 39U + (i * 2U)]     = 0U;
            inlineIso[off + 39U + (i * 2U) + 1] = static_cast<uint8_t>(name[i]);
        }
        cur += 4U * ((38U + static_cast<size_t>(lfi) + 3U) / 4U);
    }
    writeLe32(inlineIso, feOff + 56U, static_cast<uint32_t>(cur));
    writeLe32(inlineIso, feOff + 172U, static_cast<uint32_t>(cur));

    auto inlineFs = UdfFileSystem::openBuiltinUdf(std::make_shared<MemoryStream>(inlineIso));
    ASSERT_NE(inlineFs, nullptr);
    EXPECT_TRUE(inlineFs->fileExists("AUDIO_TS.IFO"));
    EXPECT_TRUE(inlineFs->fileExists("ATS_01_1.AOB"));

    // Reject SACD ISO, bad logical block size, and truncated/empty streams
    std::vector<uint8_t> sacdBuf(static_cast<size_t>(512U) * kBlockSize, 0);
    std::memcpy(sacdBuf.data() + (static_cast<size_t>(510U) * kBlockSize), "SACDMTOC", 8);
    EXPECT_EQ(UdfFileSystem::openBuiltinUdf(std::make_shared<MemoryStream>(sacdBuf)), nullptr);

    auto badBlockSizeIso = iso;
    writeLe32(badBlockSizeIso, (34U * kBlockSize) + 212U, 4096U);
    EXPECT_EQ(UdfFileSystem::openBuiltinUdf(std::make_shared<MemoryStream>(badBlockSizeIso)), nullptr);

    EXPECT_EQ(UdfFileSystem::openBuiltinUdf(std::make_shared<MemoryStream>(std::vector<uint8_t>(kBlockSize, 0))),
              nullptr);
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

    // False sync patterns (> kMaxResyncAttempts = 128) with invalid CRC-16 embedded mid-stream must be skipped
    // via CRC-16 validation rather than exhausting the resync budget and truncating the track.
    std::vector<uint8_t> manyFalseSyncs(mlpBytes.begin(), mlpBytes.begin() + static_cast<std::ptrdiff_t>(*secondSync));
    std::array<uint8_t, 32> fakeMajorSync{};
    fakeMajorSync[1]  = 0x10; // 16 16-bit words = 32 bytes
    fakeMajorSync[4]  = 0xF8;
    fakeMajorSync[5]  = 0x72;
    fakeMajorSync[6]  = 0x6F;
    fakeMajorSync[7]  = 0xBB; // fake MLP major sync with invalid CRC-16
    fakeMajorSync[8]  = 0x20;
    fakeMajorSync[11] = 0x01;
    fakeMajorSync[31] = 0xFF;
    for(int i = 0; i < 150; ++i) {
        manyFalseSyncs.insert(manyFalseSyncs.end(), fakeMajorSync.begin(), fakeMajorSync.end());
    }
    manyFalseSyncs.insert(manyFalseSyncs.end(), mlpBytes.begin(), mlpBytes.end());

    DvdaDisc falseSyncDisc;
    ASSERT_TRUE(falseSyncDisc.openStandaloneMlp(std::make_shared<MemoryStream>(manyFalseSyncs), MediaType::Mlp));
    ASSERT_TRUE(falseSyncDisc.startTrack(0));
    std::vector<uint8_t> falseSyncPcm;
    PcmFormat falseSyncFmt;
    while(falseSyncDisc.readPcm(falseSyncPcm, falseSyncFmt) == ReadPcmStatus::Data) { }
    EXPECT_GE(falseSyncPcm.size(), refPcm.size());
}

} // namespace
