#include "core/dvda_metabase.h"
#include "plugin/dvdadecoder.h"
#include "plugin/dvdareader.h"
#include "plugin/dvdasettings.h"
#include "plugin/qiodevice_media.h"

#include <utils/settings/settingsmanager.h>

#include <QBuffer>
#include <QCoreApplication>
#include <QFile>
#include <QProcess>
#include <QStandardPaths>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <unistd.h>
#include <utility>
#include <vector>

using namespace Qt::StringLiterals;

namespace {

using namespace Fooyin;
using namespace Fooyin::Dvda;

constexpr size_t kBlockSize = ::dvda::kDvdBlockSize;

void ensureQCoreApplication()
{
    if(QCoreApplication::instance() != nullptr) {
        return;
    }
    QStandardPaths::setTestModeEnabled(true);
    static int argc                                    = 1;
    static char arg0[]                                 = "dvda_plugin_tests";
    static char* argv[]                                = {arg0, nullptr};
    static const std::unique_ptr<QCoreApplication> app = std::make_unique<QCoreApplication>(argc, argv);
    (void)app;
}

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

std::vector<uint8_t> buildSyntheticUdfIso(const std::string& volId,
                                          const std::vector<std::pair<std::string, std::vector<uint8_t>>>& audioTsFiles)
{
    constexpr uint32_t kPartStart = 300;
    constexpr uint32_t kPartLen   = 600;
    std::vector<uint8_t> iso(static_cast<size_t>(kPartStart + kPartLen) * kBlockSize, 0);

    const auto sectorOff = [](uint32_t lba) -> size_t {
        return static_cast<size_t>(lba) * kBlockSize;
    };

    const size_t avdp = sectorOff(256);
    writeLe16(iso, avdp + 0, 2);
    writeLe32(iso, avdp + 16, 4U * ::dvda::kDvdBlockSize);
    writeLe32(iso, avdp + 20, 32);
    writeLe32(iso, avdp + 24, 4U * ::dvda::kDvdBlockSize);
    writeLe32(iso, avdp + 28, 32);

    const size_t pvd = sectorOff(32);
    writeLe16(iso, pvd + 0, 1);
    iso[pvd + 24]     = 8;
    const size_t vlen = std::min<size_t>(volId.size(), 30U);
    std::memcpy(iso.data() + pvd + 25, volId.data(), vlen);
    iso[pvd + 24 + 31] = static_cast<uint8_t>(vlen + 1U);

    const size_t pd = sectorOff(33);
    writeLe16(iso, pd + 0, 5);
    writeLe16(iso, pd + 22, 0);
    writeLe32(iso, pd + 188, kPartStart);
    writeLe32(iso, pd + 192, kPartLen);

    const size_t lvd = sectorOff(34);
    writeLe16(iso, lvd + 0, 6);
    writeLe32(iso, lvd + 212, ::dvda::kDvdBlockSize);
    writeLe32(iso, lvd + 248, ::dvda::kDvdBlockSize);
    writeLe32(iso, lvd + 252, 0);
    writeLe16(iso, lvd + 256, 0);

    writeLe16(iso, sectorOff(35), 8);

    const size_t fsd = sectorOff(kPartStart + 0);
    writeLe16(iso, fsd + 0, 256);
    writeLe32(iso, fsd + 400, ::dvda::kDvdBlockSize);
    writeLe32(iso, fsd + 404, 1);
    writeLe16(iso, fsd + 408, 0);

    const auto writeFileEntry = [&](UdfFeSpec spec) {
        const size_t fe = sectorOff(kPartStart + spec.feRelLba);
        writeLe16(iso, fe + 0, 261);
        iso[fe + 16 + 11] = spec.fileType;
        writeLe16(iso, fe + 16 + 18, 0);
        writeLe32(iso, fe + 56, spec.dataLen);
        writeLe32(iso, fe + 60, spec.dataLen);
        writeLe32(iso, fe + 168, 0);
        writeLe32(iso, fe + 172, 8);
        writeLe32(iso, fe + 176, spec.dataLen);
        writeLe32(iso, fe + 180, spec.dataRelLba);
    };

    const auto appendFid = [&](const UdfFidSpec& spec, size_t& cursor) {
        const size_t off = spec.dirBase + cursor;
        writeLe16(iso, off + 0, 257);
        iso[off + 18]  = spec.characteristics;
        const auto lfi = static_cast<uint8_t>(spec.name.size() + 1U);
        iso[off + 19]  = lfi;
        writeLe32(iso, off + 20, ::dvda::kDvdBlockSize);
        writeLe32(iso, off + 24, spec.targetFeRelLba);
        writeLe16(iso, off + 28, 0);
        writeLe16(iso, off + 36, 0);
        iso[off + 38] = 8;
        std::memcpy(iso.data() + off + 39, spec.name.data(), spec.name.size());
        cursor += static_cast<size_t>(4U) * ((38U + static_cast<size_t>(lfi) + 3U) / 4U);
    };

    size_t rootDirLen = 0;
    appendFid({.dirBase = sectorOff(kPartStart + 2), .name = "AUDIO_TS", .targetFeRelLba = 3, .characteristics = 2},
              rootDirLen);
    writeFileEntry({.feRelLba = 1, .fileType = 4, .dataRelLba = 2, .dataLen = static_cast<uint32_t>(rootDirLen)});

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
    uint8_t g1BitsCode{0}; // 0=16, 1=20, 2=24
    uint8_t g2BitsCode{0};
    uint8_t g1RateCode{0}; // 0=48k
    uint8_t g2RateCode{0};
    uint8_t chAssign{1}; // 1=L,R; 20=5.1 (Lf,Rf,Ls,Rs + C,LFE)
};

std::vector<uint8_t> makePs1PcmSector(PcmSectorFormat fmt, std::span<const uint8_t> payload)
{
    std::array<uint8_t, 9> extra{};
    extra[3] = static_cast<uint8_t>((static_cast<uint32_t>(fmt.g1BitsCode) << 4U) | (fmt.g2BitsCode & 0x0FU));
    extra[4] = static_cast<uint8_t>((static_cast<uint32_t>(fmt.g1RateCode) << 4U) | (fmt.g2RateCode & 0x0FU));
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

std::vector<uint8_t> make24Bit51Payload(size_t framePairs)
{
    // Arrangement 20: G1 = 4ch (Lf,Rf,Ls,Rs), G2 = 2ch (C,LFE), 24-bit both.
    // Pack order: G2 2-sample pack (2*2*3 = 12B) followed by G1 2-sample pack (4*2*3 = 24B).
    // 24-bit packing: high 16-bit of all ch*2 samples, then low 8-bit of all ch*2 samples.
    std::vector<uint8_t> out;
    out.reserve(framePairs * 36U);
    for(size_t p = 0; p < framePairs; ++p) {
        // G2 (C, LFE): 2 frames * 2 ch = 4 samples -> 8B high + 4B low = 12B
        const std::array<uint8_t, 12> g2 = {
            0x11, 0x22, 0x33, 0x44, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x55, 0x66,
        };
        // G1 (Lf, Rf, Ls, Rs): 2 frames * 4 ch = 8 samples -> 16B high + 8B low = 24B
        const std::array<uint8_t, 24> g1 = {
            0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x01, 0x02, 0x03, 0x04,
            0x05, 0x06, 0x07, 0x08, 0xA1, 0xA2, 0xA3, 0xA4, 0xA1, 0xA2, 0xA3, 0xA4,
        };
        out.insert(out.end(), g2.begin(), g2.end());
        out.insert(out.end(), g1.begin(), g1.end());
    }
    return out;
}

struct StereoSample16
{
    int16_t left{0};
    int16_t right{0};
};

std::vector<uint8_t> make16BitStereoPayload(size_t framePairs, StereoSample16 sample)
{
    std::vector<uint8_t> out;
    out.reserve(framePairs * 8U);
    const auto pushBe16 = [&](int16_t s) {
        const auto u = static_cast<uint32_t>(static_cast<uint16_t>(s));
        out.push_back(static_cast<uint8_t>((u >> 8U) & 0xFFU));
        out.push_back(static_cast<uint8_t>(u & 0xFFU));
    };
    for(size_t p = 0; p < framePairs; ++p) {
        pushBe16(sample.left);
        pushBe16(sample.right);
        pushBe16(sample.left);
        pushBe16(sample.right);
    }
    return out;
}

struct SyntheticTrackDef
{
    uint32_t durationPts{0};
    uint8_t downmixMatrix{0xFF};
    uint32_t firstBlock{0};
    uint32_t lastBlock{0};
};

std::vector<uint8_t> buildAmgiIfo(uint8_t audioTitlesets)
{
    std::vector<uint8_t> amgi(kBlockSize, 0);
    std::memcpy(amgi.data(), "DVDAUDIO-AMG", 12);
    amgi[0x3F] = audioTitlesets;
    return amgi;
}

std::vector<uint8_t> buildAtsiIfo(const std::vector<SyntheticTrackDef>& tracks, uint32_t aobTotalBlocks)
{
    std::vector<uint8_t> atsi(2U * kBlockSize, 0);
    std::memcpy(atsi.data(), "DVDAUDIO-ATS", 12);
    const uint32_t atsiLastSector = 1;
    const uint32_t atsLastSector  = (2U * (atsiLastSector + 1U)) + (aobTotalBlocks > 0U ? (aobTotalBlocks - 1U) : 0U);
    writeBe32(atsi, 0x00C, atsLastSector);
    writeBe32(atsi, 0x01C, atsiLastSector);
    writeBe32(atsi, 0x0C0, 0); // audio titleset (atsm_vobs == 0)

    // Downmix matrix 0 at +0x180 (18 bytes): unity L<-ch0, R<-ch1, muted others
    const size_t dm0 = 0x180;
    atsi[dm0 + 0]    = 0x00; // phaseL
    atsi[dm0 + 1]    = 0x00; // phaseR
    for(size_t ch = 0; ch < 8U; ++ch) {
        atsi[dm0 + 2U + (2U * ch)]      = (ch == 0U) ? 0x00U : 0xFFU;
        atsi[dm0 + 2U + (2U * ch) + 1U] = (ch == 1U) ? 0x00U : 0xFFU;
    }

    // AUDIO_PGCIT at +0x0800
    const size_t pgcit = 0x0800;
    writeBe16(atsi, pgcit + 0, 1); // nr_of_titles = 1

    // Title index table at pgcit + 8 (8 bytes)
    const uint32_t titleOff = 16;
    atsi[pgcit + 8]         = 1;
    writeBe32(atsi, pgcit + 12, titleOff);

    // Title header at pgcit + titleOff (16 bytes)
    const size_t th       = pgcit + titleOff;
    const auto nTracks    = static_cast<uint8_t>(tracks.size());
    const auto spTableOff = static_cast<uint16_t>(16U + (static_cast<size_t>(nTracks) * 20U));
    atsi[th + 2]          = nTracks;
    atsi[th + 3]          = nTracks; // 1 sector pointer per track
    writeBe16(atsi, th + 12, spTableOff);

    for(size_t i = 0; i < tracks.size(); ++i) {
        const size_t tsOff = th + 16U + (i * 20U);
        atsi[tsOff + 0]    = 0;
        atsi[tsOff + 1]    = tracks[i].downmixMatrix;
        atsi[tsOff + 4]    = static_cast<uint8_t>(i + 1U); // 1-based sector pointer index
        writeBe32(atsi, tsOff + 6, 0);
        writeBe32(atsi, tsOff + 10, tracks[i].durationPts);

        const size_t spOff = th + spTableOff + (i * 12U);
        writeBe32(atsi, spOff + 4, tracks[i].firstBlock);
        writeBe32(atsi, spOff + 8, tracks[i].lastBlock);
    }

    const auto lastByte = static_cast<uint32_t>(titleOff + spTableOff + (tracks.size() * 12U) - 1U);
    writeBe32(atsi, pgcit + 4, lastByte);
    return atsi;
}

void writeFile(const std::filesystem::path& path, std::span<const uint8_t> data)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(ofs.is_open()) << "Failed to open " << path;
    if(!data.empty()) {
        ofs.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    }
    ASSERT_TRUE(ofs.good());
}

struct SyntheticDiscFixture
{
    std::vector<uint8_t> amgi;
    std::vector<uint8_t> atsi;
    std::vector<uint8_t> aob;
    std::vector<uint8_t> iso;
    std::string storeMd5;
};

SyntheticDiscFixture buildThreeTrackDisc()
{
    SyntheticDiscFixture fx;
    fx.amgi     = buildAmgiIfo(1);
    fx.storeMd5 = ::dvda::DvdaMetabase::computeMd5Hex(fx.amgi);

    // Track 1 (blocks 0..3): 5.1 24-bit 48 kHz LPCM (arrangement 20), 10.0s, downmix matrix 0
    const auto pay51 = make24Bit51Payload(40);
    const auto sec51 = makePs1PcmSector(
        PcmSectorFormat{.g1BitsCode = 2, .g2BitsCode = 2, .g1RateCode = 0, .g2RateCode = 0, .chAssign = 20}, pay51);

    // Track 2 (blocks 4..5): 2.0 16-bit 48 kHz LPCM, 2.0s (short track < 3.0s)
    const auto payShort = make16BitStereoPayload(128, {.left = 1000, .right = -1000});
    const auto secShort = makePs1PcmSector(
        PcmSectorFormat{.g1BitsCode = 0, .g2BitsCode = 0, .g1RateCode = 0, .g2RateCode = 0, .chAssign = 1}, payShort);

    // Track 3 (blocks 6..11): 2.0 16-bit 48 kHz LPCM, 5.0s
    const auto payStereo = make16BitStereoPayload(128, {.left = 4321, .right = -4321});
    const auto secStereo = makePs1PcmSector(
        PcmSectorFormat{.g1BitsCode = 0, .g2BitsCode = 0, .g1RateCode = 0, .g2RateCode = 0, .chAssign = 1}, payStereo);

    for(int i = 0; i < 4; ++i) {
        fx.aob.insert(fx.aob.end(), sec51.begin(), sec51.end());
    }
    for(int i = 0; i < 2; ++i) {
        fx.aob.insert(fx.aob.end(), secShort.begin(), secShort.end());
    }
    for(int i = 0; i < 6; ++i) {
        fx.aob.insert(fx.aob.end(), secStereo.begin(), secStereo.end());
    }

    const std::vector<SyntheticTrackDef> defs = {
        {.durationPts = 10U * 90000U, .downmixMatrix = 0, .firstBlock = 0, .lastBlock = 3},
        {.durationPts = 2U * 90000U, .downmixMatrix = 0xFF, .firstBlock = 4, .lastBlock = 5},
        {.durationPts = 5U * 90000U, .downmixMatrix = 0xFF, .firstBlock = 6, .lastBlock = 11},
    };
    fx.atsi = buildAtsiIfo(defs, 12);

    fx.iso = buildSyntheticUdfIso("TEST_DVDA", {
                                                   {"AUDIO_TS.IFO", fx.amgi},
                                                   {"ATS_01_0.IFO", fx.atsi},
                                                   {"ATS_01_1.AOB", fx.aob},
                                               });
    return fx;
}

class DvdaPluginTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ensureQCoreApplication();

        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        m_tempDir
            = std::filesystem::temp_directory_path()
            / ("dvda_plugin_test_" + std::to_string(::getpid()) + "_" + info->test_suite_name() + "_" + info->name());
        std::error_code ec;
        std::filesystem::remove_all(m_tempDir, ec);
        std::filesystem::create_directories(m_tempDir);

        m_centralMetabaseDir = m_tempDir / "central_metabase";
        std::filesystem::create_directories(m_centralMetabaseDir);

        const QString settingsIni = QString::fromStdString((m_tempDir / "fooyin_test.conf").string());
        m_settings                = std::make_unique<SettingsManager>(settingsIni);
        registerSettings(m_settings.get(), m_settings.get());
    }

    void TearDown() override
    {
        unregisterSettings(m_settings.get(), m_settings.get());
        applyTraceSetting(false);
        m_settings.reset();
        std::error_code ec;
        std::filesystem::remove_all(m_tempDir, ec);
    }

    [[nodiscard]] QString centralDirQStr() const
    {
        return QString::fromStdString(m_centralMetabaseDir.string());
    }

    std::filesystem::path m_tempDir;
    std::filesystem::path m_centralMetabaseDir;
    std::unique_ptr<SettingsManager> m_settings;
};

TEST_F(DvdaPluginTest, ReaderCapabilitiesBeforeInitAndExtensions)
{
    const DvdaReader reader(m_settings.get(), centralDirQStr());
    EXPECT_TRUE(reader.canReadCover());
    EXPECT_TRUE(reader.canWriteMetaData());
    EXPECT_TRUE(reader.canWriteCover());

    const QStringList expected = {u"iso"_s, u"ifo"_s, u"aob"_s, u"mlp"_s, u"thd"_s};
    EXPECT_EQ(reader.extensions(), expected);
    EXPECT_EQ(reader.preferredExtensions(), expected);
    EXPECT_FALSE(reader.extensions().contains(u"bup"_s));

    const DvdaDecoder decoder(m_settings.get(), centralDirQStr());
    EXPECT_EQ(decoder.extensions(), expected);
    EXPECT_EQ(decoder.preferredExtensions(), expected);
    EXPECT_TRUE(decoder.allowsConcurrentDecoding());
}

TEST_F(DvdaPluginTest, SacdIsoAndNonDvdaIsoRejectedWithoutClosingDevice)
{
    // Build an ISO buffer with "SACDMTOC" at 510 * 2048 (0xFF000).
    QByteArray sacdBytes(static_cast<qsizetype>(512U * kBlockSize), '\0');
    std::memcpy(sacdBytes.data() + (510U * kBlockSize), "SACDMTOC", 8);

    QBuffer sacdBuf(&sacdBytes);
    ASSERT_TRUE(sacdBuf.open(QIODevice::ReadOnly));

    AudioSource src;
    src.filepath = QString::fromStdString((m_tempDir / "sacd_disc.iso").string());
    src.device   = &sacdBuf;

    DvdaReader reader(m_settings.get(), centralDirQStr());
    EXPECT_FALSE(reader.init(src));
    EXPECT_TRUE(sacdBuf.isOpen());
    EXPECT_EQ(sacdBuf.pos(), 0);

    DvdaDecoder decoder(m_settings.get(), centralDirQStr());
    const Track track(src.filepath, 0);
    EXPECT_FALSE(decoder.init(src, track, AudioDecoder::None).has_value());
    EXPECT_TRUE(sacdBuf.isOpen());
    EXPECT_EQ(sacdBuf.pos(), 0);

    // Random non-UDF ISO must also be rejected without closing device.
    QByteArray junkBytes(static_cast<qsizetype>(64U * kBlockSize), 'X');
    QBuffer junkBuf(&junkBytes);
    ASSERT_TRUE(junkBuf.open(QIODevice::ReadOnly));
    src.filepath = QString::fromStdString((m_tempDir / "data.iso").string());
    src.device   = &junkBuf;

    EXPECT_FALSE(reader.init(src));
    EXPECT_TRUE(junkBuf.isOpen());
    EXPECT_FALSE(decoder.init(src, Track(src.filepath, 0), AudioDecoder::None).has_value());
    EXPECT_TRUE(junkBuf.isOpen());

    // ATS_01_0.IFO and VIDEO_TS.IFO must be rejected as top-level inputs.
    src.device   = nullptr;
    src.filepath = QString::fromStdString((m_tempDir / "ATS_01_0.IFO").string());
    EXPECT_FALSE(reader.init(src));
    src.filepath = QString::fromStdString((m_tempDir / "VIDEO_TS.IFO").string());
    EXPECT_FALSE(reader.init(src));
}

TEST_F(DvdaPluginTest, SyntheticUdfIsoEnumerationAndStandardSubsongFields)
{
    const auto fx      = buildThreeTrackDisc();
    const auto isoPath = m_tempDir / "album.iso";
    writeFile(isoPath, fx.iso);

    QFile isoFile(QString::fromStdString(isoPath.string()));
    ASSERT_TRUE(isoFile.open(QIODevice::ReadOnly));

    AudioSource src;
    src.filepath = isoFile.fileName();
    src.device   = &isoFile;

    DvdaReader reader(m_settings.get(), centralDirQStr());
    ASSERT_TRUE(reader.init(src));
    ASSERT_EQ(reader.subsongCount(), 4);

    // Subsong 0: 5.1 24-bit 48 kHz native
    Track t0(src.filepath, 0);
    ASSERT_TRUE(reader.readTrack(src, t0));
    EXPECT_EQ(t0.offset(), 0ULL);
    EXPECT_EQ(t0.segmentType(), Track::SegmentType::None);
    EXPECT_FALSE(t0.isBoundedSegment());
    EXPECT_EQ(t0.duration(), 10000ULL);
    EXPECT_EQ(t0.sampleRate(), 48000);
    EXPECT_EQ(t0.channels(), 6);
    EXPECT_EQ(t0.bitDepth(), 24);
    EXPECT_EQ(t0.codec(), u"PCM"_s);
    EXPECT_EQ(t0.encoding(), u"Lossless"_s);
    EXPECT_EQ(t0.trackNumber(), u"1"_s);
    EXPECT_EQ(t0.extraTag(u"DVDA_TITLESET"_s), QStringList{u"1"_s});
    EXPECT_EQ(t0.extraTag(u"DVDA_TITLE"_s), QStringList{u"1"_s});
    EXPECT_EQ(t0.extraTag(u"DVDA_TRACK"_s), QStringList{u"1"_s});
    EXPECT_EQ(t0.extraProperties().value(u"_DVDA_SUBSONG_ID"_s), u"00010101"_s);
    EXPECT_EQ(t0.extraPropertyReloadPolicy(u"_DVDA_SUBSONG_ID"_s), Track::ExtraPropertyReloadPolicy::Preserve);

    // Subsong 3: Track 1 stereo downmix (C1: trackNumber resets to 1..M for Pass 2)
    Track t3(src.filepath, 3);
    ASSERT_TRUE(reader.readTrack(src, t3));
    EXPECT_EQ(t3.trackNumber(), u"1"_s);
    EXPECT_EQ(t3.channels(), 2);
    EXPECT_EQ(t3.bitDepth(), 24);
    EXPECT_EQ(t3.sampleRate(), 48000);
    EXPECT_TRUE(t3.title().endsWith(u" (stereo downmix)"_s));
    EXPECT_EQ(t3.extraProperties().value(u"_DVDA_SUBSONG_ID"_s), u"01010101"_s);

    EXPECT_TRUE(isoFile.isOpen());
}

TEST_F(DvdaPluginTest, AudioTsIfoFolderAndSiblingAobSuppression)
{
    const auto fx         = buildThreeTrackDisc();
    const auto audioTsDir = m_tempDir / "AUDIO_TS";
    const auto ifoPath    = audioTsDir / "AUDIO_TS.IFO";
    const auto atsiPath   = audioTsDir / "ATS_01_0.IFO";
    const auto aobPath    = audioTsDir / "ATS_01_1.AOB";
    writeFile(ifoPath, fx.amgi);
    writeFile(atsiPath, fx.atsi);
    writeFile(aobPath, fx.aob);

    // Opening AUDIO_TS.IFO works normally.
    AudioSource ifoSrc;
    ifoSrc.filepath = QString::fromStdString(ifoPath.string());
    DvdaReader reader(m_settings.get(), centralDirQStr());
    ASSERT_TRUE(reader.init(ifoSrc));
    EXPECT_EQ(reader.subsongCount(), 4);

    // Optical/IFO decoder supports abortToken()/interruptRead() cancellation (SPEC §5.4).
    {
        DvdaDecoder ifoDecoder(m_settings.get(), centralDirQStr());
        const Track t0(ifoSrc.filepath, 0);
        ASSERT_TRUE(ifoDecoder.init(ifoSrc, t0, AudioDecoder::None).has_value());
        ifoDecoder.requestAbort();
        EXPECT_EQ(ifoDecoder.readAudio(2048).status, AudioDecoder::ReadStatus::EndOfStream);
        ifoDecoder.stop();
    }

    // Opening sibling .aob alongside AUDIO_TS.IFO must suppress indexing (D4).
    QFile aobFile(QString::fromStdString(aobPath.string()));
    ASSERT_TRUE(aobFile.open(QIODevice::ReadOnly));
    AudioSource aobSrc;
    aobSrc.filepath = aobFile.fileName();
    aobSrc.device   = &aobFile;

    DvdaReader aobReader(m_settings.get(), centralDirQStr());
    EXPECT_TRUE(aobReader.init(aobSrc));
    EXPECT_EQ(aobReader.subsongCount(), 0);
    Track aobTrack(aobSrc.filepath, 0);
    EXPECT_FALSE(aobReader.readTrack(aobSrc, aobTrack));
    EXPECT_TRUE(aobFile.isOpen());
}

TEST_F(DvdaPluginTest, StandaloneAobLoadsDecodesAndRejectsWrites)
{
    const auto payload = make16BitStereoPayload(128, {.left = 1234, .right = -1234});
    const auto sector  = makePs1PcmSector(
        PcmSectorFormat{.g1BitsCode = 0, .g2BitsCode = 0, .g1RateCode = 0, .g2RateCode = 0, .chAssign = 1}, payload);

    std::vector<uint8_t> aobData;
    for(int i = 0; i < 4; ++i) {
        aobData.insert(aobData.end(), sector.begin(), sector.end());
    }

    const auto aobPath = m_tempDir / "standalone_only" / "track.aob";
    writeFile(aobPath, aobData);

    QFile aobFile(QString::fromStdString(aobPath.string()));
    ASSERT_TRUE(aobFile.open(QIODevice::ReadOnly));
    AudioSource src;
    src.filepath = aobFile.fileName();
    src.device   = &aobFile;

    DvdaReader reader(m_settings.get(), centralDirQStr());
    ASSERT_TRUE(reader.init(src));
    ASSERT_EQ(reader.subsongCount(), 1);

    Track tr(src.filepath, 0);
    ASSERT_TRUE(reader.readTrack(src, tr));
    EXPECT_EQ(tr.codec(), u"PCM"_s);
    EXPECT_EQ(tr.channels(), 2);
    EXPECT_EQ(tr.sampleRate(), 48000);
    EXPECT_EQ(tr.bitDepth(), 16);

    // Standalone .aob has no metabase -> reject writes after init().
    EXPECT_FALSE(reader.writeTrack(src, tr, AudioReader::Metadata));
    TrackCovers covers;
    covers[Track::Cover::Front] = {.mimeType = u"image/jpeg"_s, .data = QByteArray("jpg")};
    EXPECT_FALSE(reader.writeCover(src, tr, covers, AudioReader::None));

    DvdaDecoder decoder(m_settings.get(), centralDirQStr());
    const auto fmt = decoder.init(src, tr, AudioDecoder::None);
    ASSERT_TRUE(fmt.has_value());
    EXPECT_EQ(fmt->sampleFormat(), SampleFormat::S16);
    EXPECT_EQ(fmt->channelCount(), 2);
    EXPECT_TRUE(fmt->hasChannelLayout());
    EXPECT_EQ(fmt->channelLayout(), (AudioFormat::ChannelLayout{AudioFormat::ChannelPosition::FrontLeft,
                                                                AudioFormat::ChannelPosition::FrontRight}));

    const auto res = decoder.readAudio(2048);
    ASSERT_EQ(res.status, AudioDecoder::ReadStatus::DecodedAudio);
    EXPECT_GT(res.buffer.byteCount(), 0);
    decoder.stop();
}

TEST_F(DvdaPluginTest, StandaloneMlpAndThdReadDecodeAndRejectWrites)
{
    const QString ffmpeg = QStandardPaths::findExecutable(u"ffmpeg"_s);
    if(ffmpeg.isEmpty()) {
        GTEST_SKIP() << "ffmpeg CLI not available on PATH";
    }

    struct CodecCase
    {
        QString ext;
        QString encoder;
        QString expectedCodec;
    };
    const std::vector<CodecCase> cases = {
        {.ext = u"mlp"_s, .encoder = u"mlp"_s, .expectedCodec = u"MLP"_s},
        {.ext = u"thd"_s, .encoder = u"truehd"_s, .expectedCodec = u"TrueHD"_s},
    };

    for(const auto& c : cases) {
        const QString outPath = QString::fromStdString((m_tempDir / ("sample." + c.ext.toStdString())).string());
        QProcess proc;
        proc.start(ffmpeg, {
                               u"-y"_s,
                               u"-hide_banner"_s,
                               u"-loglevel"_s,
                               u"error"_s,
                               u"-f"_s,
                               u"lavfi"_s,
                               u"-i"_s,
                               u"anoisesrc=duration=2.0:sample_rate=48000:color=pink"_s,
                               u"-ac"_s,
                               u"2"_s,
                               u"-c:a"_s,
                               c.encoder,
                               u"-strict"_s,
                               u"-2"_s,
                               outPath,
                           });
        ASSERT_TRUE(proc.waitForFinished(10000));
        ASSERT_EQ(proc.exitCode(), 0) << proc.readAllStandardError().toStdString();

        QFile file(outPath);
        ASSERT_TRUE(file.open(QIODevice::ReadOnly));
        AudioSource src;
        src.filepath = outPath;
        src.device   = &file;

        DvdaReader reader(m_settings.get(), centralDirQStr());
        ASSERT_TRUE(reader.init(src));
        ASSERT_GE(reader.subsongCount(), 1);

        Track tr(outPath, 0);
        ASSERT_TRUE(reader.readTrack(src, tr));
        EXPECT_EQ(tr.codec(), c.expectedCodec);
        EXPECT_EQ(tr.encoding(), u"Lossless"_s);
        EXPECT_EQ(tr.sampleRate(), 48000);
        EXPECT_EQ(tr.channels(), 2);

        // Standalone .mlp/.thd reject metadata/cover writes.
        EXPECT_FALSE(reader.writeTrack(src, tr, AudioReader::Metadata));
        TrackCovers covers;
        covers[Track::Cover::Front] = {.mimeType = u"image/png"_s, .data = QByteArray("png")};
        EXPECT_FALSE(reader.writeCover(src, tr, covers, AudioReader::None));

        DvdaDecoder decoder(m_settings.get(), centralDirQStr());
        const auto fmt = decoder.init(src, tr, AudioDecoder::None);
        ASSERT_TRUE(fmt.has_value());
        EXPECT_TRUE(fmt->hasChannelLayout());
        EXPECT_EQ(fmt->sampleRate(), 48000);
        EXPECT_EQ(fmt->channelCount(), 2);

        size_t totalBytes = 0;
        for(int i = 0; i < 64; ++i) {
            // Requesting fewer bytes than one PCM frame must return an error rather than exceeding bytes.
            const auto tooSmall = decoder.readAudio(1);
            EXPECT_EQ(tooSmall.status, AudioDecoder::ReadStatus::Error);

            const auto res = decoder.readAudio(4096);
            if(res.status == AudioDecoder::ReadStatus::EndOfStream) {
                break;
            }
            ASSERT_EQ(res.status, AudioDecoder::ReadStatus::DecodedAudio);
            totalBytes += static_cast<size_t>(res.buffer.byteCount());
        }
        EXPECT_GT(totalBytes, 0U);
        // C4: Instant VBR bitrate must be updated and non-zero after decoding MLP/TrueHD.
        EXPECT_GT(decoder.bitrate(), 0);
        const uint64_t seekTarget = std::max<uint64_t>(100ULL, tr.duration() / 3ULL);
        decoder.seek(seekTarget);
        const auto afterSeek = decoder.readAudio(2048);
        EXPECT_EQ(afterSeek.status, AudioDecoder::ReadStatus::DecodedAudio);
        decoder.stop();

        // A6: Standalone short stereo .mlp/.thd must still load native track under NoShortTracks + Multichannel.
        m_settings->set<Settings::Dvda::NoShortTracks>(true);
        m_settings->set<Settings::Dvda::PreferableMode>(2);
        {
            DvdaReader filteredReader(m_settings.get(), centralDirQStr());
            ASSERT_TRUE(filteredReader.init(src));
            EXPECT_EQ(filteredReader.subsongCount(), 1);
        }
        m_settings->set<Settings::Dvda::NoShortTracks>(false);
        m_settings->set<Settings::Dvda::PreferableMode>(0);
    }
}

TEST_F(DvdaPluginTest, AllSixPreferencesFilteringMigrationAndTrace)
{
    using namespace Settings::Dvda;

    const auto fx      = buildThreeTrackDisc();
    const auto isoPath = m_tempDir / "prefs_album.iso";
    writeFile(isoPath, fx.iso);

    AudioSource src;
    src.filepath = QString::fromStdString(isoPath.string());

    // 1. Default: 4 subsongs (5.1 native, 2.0 short, 2.0 stereo, 5.1->2.0 downmix).
    {
        DvdaReader reader(m_settings.get(), centralDirQStr());
        ASSERT_TRUE(reader.init(src));
        EXPECT_EQ(reader.subsongCount(), 4);
    }

    // 2. PreferableMode = Stereo (1): filters out native 5.1, keeps short stereo, stereo, and downmix -> 3.
    m_settings->set<PreferableMode>(1);
    {
        DvdaReader reader(m_settings.get(), centralDirQStr());
        ASSERT_TRUE(reader.init(src));
        ASSERT_EQ(reader.subsongCount(), 3);
        for(int i = 0; i < reader.subsongCount(); ++i) {
            Track t(src.filepath, i);
            ASSERT_TRUE(reader.readTrack(src, t));
            EXPECT_EQ(t.channels(), 2);
        }
    }

    // 3. PreferableMode = Multichannel (2): keeps ONLY native 5.1 -> 1.
    m_settings->set<PreferableMode>(2);
    {
        DvdaReader reader(m_settings.get(), centralDirQStr());
        ASSERT_TRUE(reader.init(src));
        ASSERT_EQ(reader.subsongCount(), 1);
        Track t(src.filepath, 0);
        ASSERT_TRUE(reader.readTrack(src, t));
        EXPECT_EQ(t.channels(), 6);
    }
    m_settings->set<PreferableMode>(0);

    // 4. NoDownmixes = true -> 3 subsongs.
    m_settings->set<NoDownmixes>(true);
    {
        DvdaReader reader(m_settings.get(), centralDirQStr());
        ASSERT_TRUE(reader.init(src));
        EXPECT_EQ(reader.subsongCount(), 3);
    }
    m_settings->set<NoDownmixes>(false);

    // 5. NoShortTracks = true -> excludes 2.0s Track 2 -> 3 subsongs.
    m_settings->set<NoShortTracks>(true);
    {
        DvdaReader reader(m_settings.get(), centralDirQStr());
        ASSERT_TRUE(reader.init(src));
        ASSERT_EQ(reader.subsongCount(), 3);
        Track t1(src.filepath, 1);
        ASSERT_TRUE(reader.readTrack(src, t1));
        EXPECT_EQ(t1.extraProperties().value(u"_DVDA_SUBSONG_ID"_s), u"00010103"_s);
    }
    m_settings->set<NoShortTracks>(false);

    // 6. Write tags to Track 1 (in central metabase), then test NoUntaggedTracks = true.
    {
        DvdaReader reader(m_settings.get(), centralDirQStr());
        ASSERT_TRUE(reader.init(src));
        Track t0(src.filepath, 0);
        ASSERT_TRUE(reader.readTrack(src, t0));
        t0.setTitle(u"Tagged Track One"_s);
        ASSERT_TRUE(reader.writeTrack(src, t0, AudioReader::Metadata));
    }

    const auto centralXml = m_centralMetabaseDir / (fx.storeMd5 + ".xml");
    ASSERT_TRUE(std::filesystem::exists(centralXml));

    m_settings->set<NoUntaggedTracks>(true);
    {
        DvdaReader reader(m_settings.get(), centralDirQStr());
        ASSERT_TRUE(reader.init(src));
        // Track 1 native + Track 1 downmix share <track id="1.1.1"> tags -> 2 subsongs.
        EXPECT_EQ(reader.subsongCount(), 2);
    }
    m_settings->set<NoUntaggedTracks>(false);

    // 7. StoreTagsWithIso = true: migrates central XML to <iso_without_ext>.xml on open.
    m_settings->set<StoreTagsWithIso>(true);
    const auto sidecarXml = m_tempDir / "prefs_album.xml";
    ASSERT_FALSE(std::filesystem::exists(sidecarXml));
    {
        DvdaReader reader(m_settings.get(), centralDirQStr());
        ASSERT_TRUE(reader.init(src));
        ASSERT_TRUE(std::filesystem::exists(sidecarXml));

        Track t0(src.filepath, 0);
        ASSERT_TRUE(reader.readTrack(src, t0));
        EXPECT_EQ(t0.title(), u"Tagged Track One"_s);
    }

    // 8. Trace toggle controls DVDA logging category debug output.
    m_settings->set<Trace>(true);
    EXPECT_TRUE(DVDA().isDebugEnabled());
    m_settings->set<Trace>(false);
    EXPECT_FALSE(DVDA().isDebugEnabled());
}

TEST_F(DvdaPluginTest, MetabaseRoundTripDownmixNoOpCoversAndSubsongIdStability)
{
    using namespace Settings::Dvda;

    const auto fx      = buildThreeTrackDisc();
    const auto isoPath = m_tempDir / "tagged_album.iso";
    writeFile(isoPath, fx.iso);

    AudioSource src;
    src.filepath = QString::fromStdString(isoPath.string());

    // Read all 4 subsongs initially.
    Track t0(src.filepath, 0);
    Track t2(src.filepath, 2); // Track 3 (00010103) at subsong 2
    Track t3(src.filepath, 3); // Track 1 downmix (01010101) at subsong 3
    {
        DvdaReader reader(m_settings.get(), centralDirQStr());
        ASSERT_TRUE(reader.init(src));
        ASSERT_EQ(reader.subsongCount(), 4);
        ASSERT_TRUE(reader.readTrack(src, t0));
        ASSERT_TRUE(reader.readTrack(src, t2));
        ASSERT_TRUE(reader.readTrack(src, t3));

        // Populate all standard tags, extra tags, and ReplayGain on Track 1 native (including semicolons for A3).
        t0.setTitle(u"Symphony No. 1; Allegro"_s);
        t0.setArtists({u"Artist A"_s, u"Artist B"_s});
        t0.setAlbum(u"Hi-Res Album; Deluxe"_s);
        t0.setAlbumArtists({u"Orchestra"_s});
        t0.setComposers({u"Composer X"_s});
        t0.setPerformers({u"Soloist Y"_s});
        t0.setGenres({u"Classical"_s, u"Audiophile"_s});
        t0.setDate(u"2004-05-12"_s);
        t0.setTrackNumber(u"1"_s);
        t0.setTrackTotal(u"3"_s);
        t0.setDiscNumber(u"1"_s);
        t0.setDiscTotal(u"2"_s);
        t0.setComment(u"Line 1; Note\nLine 2"_s);
        t0.replaceExtraTag(u"CATALOGNUMBER"_s, u"CAT-001"_s);
        t0.setRGTrackGain(-5.25F);
        t0.setRGTrackPeak(0.912345F);
        t0.setRGAlbumGain(-4.75F);
        t0.setRGAlbumPeak(0.987654F);

        // A5: Rating/Playcount-only writeTrack (without AudioReader::Metadata) must return false.
        EXPECT_FALSE(reader.writeTrack(src, t0, AudioReader::Rating));
        EXPECT_FALSE(reader.writeTrack(src, t0, AudioReader::Playcount));
        EXPECT_FALSE(reader.writeTrack(src, t0, AudioReader::None));

        ASSERT_TRUE(reader.writeTrack(src, t0, AudioReader::Metadata));

        // Verify raw XML uses uppercase <store id>, "ALBUM ARTIST", and excludes DVDA_TITLESET/TITLE/TRACK.
        const auto xmlPath = m_centralMetabaseDir / (fx.storeMd5 + ".xml");
        ASSERT_TRUE(std::filesystem::exists(xmlPath));
        std::ifstream ifs(xmlPath, std::ios::binary);
        const std::string rawXml{std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>()};
        EXPECT_NE(rawXml.find("<store id=\"" + fx.storeMd5 + "\""), std::string::npos);
        EXPECT_NE(rawXml.find("name=\"ALBUM ARTIST\" value=\"Orchestra\""), std::string::npos);
        EXPECT_EQ(rawXml.find("DVDA_TITLESET"), std::string::npos);
        EXPECT_EQ(rawXml.find("DVDA_TITLE"), std::string::npos);
        EXPECT_EQ(rawXml.find("DVDA_TRACK"), std::string::npos);

        // Downmix subsong writeTrack MUST be a silent no-op returning true (D8).
        Track mutatedDownmix = t3;
        mutatedDownmix.setTitle(u"DO NOT OVERWRITE (stereo downmix)"_s);
        mutatedDownmix.setAlbum(u"Corrupted Album"_s);
        ASSERT_TRUE(reader.writeTrack(src, mutatedDownmix, AudioReader::Metadata));

        // Write covers (allowed even via downmix subsong, batched into one commit!).
        TrackCovers covers;
        covers[Track::Cover::Front]  = {.mimeType = u"image/jpeg"_s, .data = QByteArray("FRONT_DATA")};
        covers[Track::Cover::Back]   = {.mimeType = u"image/jpeg"_s, .data = QByteArray("BACK_DATA")};
        covers[Track::Cover::Artist] = {.mimeType = u"image/png"_s, .data = QByteArray("ARTIST_DATA")};
        covers[Track::Cover::Other]  = {.mimeType = u"image/png"_s, .data = QByteArray("OTHER_DATA")};
        ASSERT_TRUE(reader.writeCover(src, mutatedDownmix, covers, AudioReader::None));
    }

    // Re-open and verify every tag, ReplayGain, downmix inheritance, and cover round-trip.
    {
        DvdaReader reader(m_settings.get(), centralDirQStr());
        ASSERT_TRUE(reader.init(src));

        Track r0(src.filepath, 0);
        ASSERT_TRUE(reader.readTrack(src, r0));
        EXPECT_EQ(r0.title(), u"Symphony No. 1; Allegro"_s);
        EXPECT_EQ(r0.artists(), (QStringList{u"Artist A"_s, u"Artist B"_s}));
        EXPECT_EQ(r0.album(), u"Hi-Res Album; Deluxe"_s);
        EXPECT_EQ(r0.albumArtists(), (QStringList{u"Orchestra"_s}));
        EXPECT_EQ(r0.composers(), (QStringList{u"Composer X"_s}));
        EXPECT_EQ(r0.performers(), (QStringList{u"Soloist Y"_s}));
        EXPECT_EQ(r0.genres(), (QStringList{u"Classical"_s, u"Audiophile"_s}));
        EXPECT_EQ(r0.date(), u"2004-05-12"_s);
        EXPECT_EQ(r0.trackNumber(), u"1"_s);
        EXPECT_EQ(r0.trackTotal(), u"3"_s);
        EXPECT_EQ(r0.discNumber(), u"1"_s);
        EXPECT_EQ(r0.discTotal(), u"2"_s);
        EXPECT_EQ(r0.comment(), u"Line 1; Note\nLine 2"_s);
        EXPECT_EQ(r0.extraTag(u"CATALOGNUMBER"_s), QStringList{u"CAT-001"_s});
        // Reloading into an existing Track must replace (not duplicate) extra tags.
        ASSERT_TRUE(reader.readTrack(src, r0));
        EXPECT_EQ(r0.extraTag(u"CATALOGNUMBER"_s), QStringList{u"CAT-001"_s});
        EXPECT_TRUE(r0.hasTrackGain());
        EXPECT_NEAR(r0.rgTrackGain(), -5.25F, 0.01F);
        EXPECT_TRUE(r0.hasTrackPeak());
        EXPECT_NEAR(r0.rgTrackPeak(), 0.912345F, 0.0001F);
        EXPECT_TRUE(r0.hasAlbumGain());
        EXPECT_NEAR(r0.rgAlbumGain(), -4.75F, 0.01F);
        EXPECT_TRUE(r0.hasAlbumPeak());
        EXPECT_NEAR(r0.rgAlbumPeak(), 0.987654F, 0.0001F);

        Track r3(src.filepath, 3);
        ASSERT_TRUE(reader.readTrack(src, r3));
        EXPECT_EQ(r3.title(), u"Symphony No. 1; Allegro (stereo downmix)"_s);
        EXPECT_EQ(r3.album(), u"Hi-Res Album; Deluxe"_s);

        EXPECT_EQ(reader.readCover(src, r0, Track::Cover::Front), QByteArray("FRONT_DATA"));
        EXPECT_EQ(reader.readCover(src, r0, Track::Cover::Back), QByteArray("BACK_DATA"));
        EXPECT_EQ(reader.readCover(src, r0, Track::Cover::Artist), QByteArray("ARTIST_DATA"));
        EXPECT_EQ(reader.readCover(src, r0, Track::Cover::Other), QByteArray("OTHER_DATA"));

        // Delete Back cover while keeping Front intact.
        TrackCovers delCover;
        delCover[Track::Cover::Back] = {.mimeType = {}, .data = {}};
        ASSERT_TRUE(reader.writeCover(src, r0, delCover, AudioReader::None));
        EXPECT_TRUE(reader.readCover(src, r0, Track::Cover::Back).isEmpty());
        EXPECT_EQ(reader.readCover(src, r0, Track::Cover::Front), QByteArray("FRONT_DATA"));
    }

    // _DVDA_SUBSONG_ID stability across filter changes:
    // Enable NoShortTracks so Track 3 moves from subsong 2 -> subsong 1,
    // then write using stale Track object t2 (which still has subsong=2 and _DVDA_SUBSONG_ID=00010103).
    m_settings->set<NoShortTracks>(true);
    {
        DvdaReader reader(m_settings.get(), centralDirQStr());
        ASSERT_TRUE(reader.init(src));
        ASSERT_EQ(reader.subsongCount(), 3);

        t2.setTitle(u"Stable Target Track 3"_s);
        ASSERT_TRUE(reader.writeTrack(src, t2, AudioReader::Metadata));
    }

    // Verify Track 3 (now at subsong 1 under NoShortTracks) got the tag, and Track 1/2 were untouched.
    {
        DvdaReader reader(m_settings.get(), centralDirQStr());
        ASSERT_TRUE(reader.init(src));
        Track reloadedT3(src.filepath, 1);
        ASSERT_TRUE(reader.readTrack(src, reloadedT3));
        EXPECT_EQ(reloadedT3.extraProperties().value(u"_DVDA_SUBSONG_ID"_s), u"00010103"_s);
        EXPECT_EQ(reloadedT3.title(), u"Stable Target Track 3"_s);

        Track reloadedT1(src.filepath, 0);
        ASSERT_TRUE(reader.readTrack(src, reloadedT1));
        EXPECT_EQ(reloadedT1.title(), u"Symphony No. 1; Allegro"_s);
    }
}

TEST_F(DvdaPluginTest, MetabaseReadAliasesAlbumArtistYearTrackDiscAndLowercaseFilename)
{
    const auto fx      = buildThreeTrackDisc();
    const auto isoPath = m_tempDir / "aliases_album.iso";
    writeFile(isoPath, fx.iso);

    // Seed a legacy lowercase <md5>.xml file containing ALBUMARTIST, YEAR, TRACK, DISC aliases.
    const std::string md5Lower = ::dvda::toLowerAscii(fx.storeMd5);
    const auto lowerXmlPath    = m_centralMetabaseDir / (md5Lower + ".xml");
    const std::string xml      = "<?xml version=\"1.0\" encoding=\"utf-8\"?><!--DVD-Audio metabase file-->"
                                 "<root><store id=\""
                               + fx.storeMd5
                               + "\" type=\"DVDA\" version=\"1.2\">"
                                 "<track id=\"1.1.1\">"
                                 "<meta name=\"TITLE\" value=\"Overture; Act I\"/>"
                                 "<meta name=\"ALBUM ARTIST\" value=\"\"/>"
                                 "<meta name=\"ALBUMARTIST\" value=\"Legacy Ensemble; Guest Choir\"/>"
                                 "<meta name=\"DATE\" value=\"\"/>"
                                 "<meta name=\"YEAR\" value=\"1999\"/>"
                                 "<meta name=\"TRACKNUMBER\" value=\"\"/>"
                                 "<meta name=\"TRACK\" value=\"7\"/>"
                                 "<meta name=\"DISC\" value=\"2\"/>"
                                 "</track>"
                                 "<track id=\"1.1.2\">"
                                 "<meta name=\"TRACKNUMBER\" value=\"\"/>"
                                 "</track>"
                                 "<track id=\"1.1.3\">"
                                 "<meta name=\"ALBUM ARTIST\" value=\"Foobar Native Artist\"/>"
                                 "</track>"
                                 "</store></root>";
    writeFile(lowerXmlPath, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(xml.data()), xml.size()));

    AudioSource src;
    src.filepath = QString::fromStdString(isoPath.string());

    DvdaReader reader(m_settings.get(), centralDirQStr());
    ASSERT_TRUE(reader.init(src));

    Track t0(src.filepath, 0);
    ASSERT_TRUE(reader.readTrack(src, t0));
    EXPECT_EQ(t0.title(), u"Overture; Act I"_s);
    EXPECT_EQ(t0.albumArtists(), (QStringList{u"Legacy Ensemble"_s, u"Guest Choir"_s}));
    EXPECT_EQ(t0.date(), u"1999"_s);
    EXPECT_EQ(t0.year(), 1999);
    EXPECT_EQ(t0.trackNumber(), u"7"_s);
    EXPECT_EQ(t0.discNumber(), u"2"_s);
    EXPECT_TRUE(t0.extraTag(u"ALBUMARTIST"_s).isEmpty());
    EXPECT_TRUE(t0.extraTag(u"YEAR"_s).isEmpty());

    Track t1(src.filepath, 1);
    ASSERT_TRUE(reader.readTrack(src, t1));
    EXPECT_EQ(t1.trackNumber(), u"2"_s);

    Track t2(src.filepath, 2);
    ASSERT_TRUE(reader.readTrack(src, t2));
    EXPECT_EQ(t2.albumArtists(), QStringList{u"Foobar Native Artist"_s});
    EXPECT_TRUE(t2.extraTag(u"ALBUM ARTIST"_s).isEmpty());
}

TEST_F(DvdaPluginTest, DecoderChannelLayoutS24In32MsbAlignmentDownmixSeekAndConcurrency)
{
    const auto fx      = buildThreeTrackDisc();
    const auto isoPath = m_tempDir / "decode_album.iso";
    writeFile(isoPath, fx.iso);

    QFile isoFile(QString::fromStdString(isoPath.string()));
    ASSERT_TRUE(isoFile.open(QIODevice::ReadOnly));

    AudioSource src;
    src.filepath = isoFile.fileName();
    src.device   = &isoFile;

    // 1. Decode Track 1 native 5.1 24-bit 48 kHz LPCM (arrangement 20 -> FL,FR,FC,LFE,BL,BR).
    {
        DvdaDecoder decoder(m_settings.get(), centralDirQStr());
        EXPECT_TRUE(decoder.allowsConcurrentDecoding());

        const Track t0(src.filepath, 0);
        const auto fmt = decoder.init(src, t0, AudioDecoder::None);
        ASSERT_TRUE(fmt.has_value());
        EXPECT_TRUE(decoder.allowsConcurrentDecoding()); // Non-optical ISO allows concurrent decoding.
        EXPECT_TRUE(decoder.isSeekable());
        EXPECT_EQ(fmt->sampleFormat(), SampleFormat::S24In32);
        EXPECT_EQ(fmt->sampleRate(), 48000);
        EXPECT_EQ(fmt->channelCount(), 6);
        EXPECT_TRUE(fmt->hasChannelLayout());
        EXPECT_EQ(fmt->channelLayout(), (AudioFormat::ChannelLayout{
                                            AudioFormat::ChannelPosition::FrontLeft,
                                            AudioFormat::ChannelPosition::FrontRight,
                                            AudioFormat::ChannelPosition::FrontCenter,
                                            AudioFormat::ChannelPosition::LFE,
                                            AudioFormat::ChannelPosition::BackLeft,
                                            AudioFormat::ChannelPosition::BackRight,
                                        }));

        // Requesting fewer bytes than one PCM frame must return an error rather than exceeding bytes.
        const auto tooSmall = decoder.readAudio(1);
        EXPECT_EQ(tooSmall.status, AudioDecoder::ReadStatus::Error);

        const auto res = decoder.readAudio(4096);
        ASSERT_EQ(res.status, AudioDecoder::ReadStatus::DecodedAudio);
        ASSERT_TRUE(res.buffer.isValid());
        EXPECT_GT(res.buffer.byteCount(), 0);
        EXPECT_EQ(res.buffer.byteCount() % fmt->bytesPerFrame(), 0);

        // Verify MSB-aligned S24In32 (low 8 bits must be 0x00 on every sample).
        const auto rawBytes = res.buffer.constData();
        const size_t nWords = static_cast<size_t>(res.buffer.byteCount()) / sizeof(uint32_t);
        for(size_t i = 0; i < nWords; ++i) {
            uint32_t word = 0;
            std::memcpy(&word, rawBytes.data() + (i * sizeof(uint32_t)), sizeof(uint32_t));
            EXPECT_EQ(word & 0xFFU, 0U) << "Non-zero low byte at sample index " << i;
        }

        decoder.seek(5000);
        const auto afterSeek = decoder.readAudio(2048);
        ASSERT_EQ(afterSeek.status, AudioDecoder::ReadStatus::DecodedAudio);
        EXPECT_GE(afterSeek.buffer.startTime(), 5000ULL);

        // Legacy readBuffer() delegates cleanly to readAudio().
        const AudioBuffer legacyBuf = decoder.readBuffer(1024);
        EXPECT_TRUE(legacyBuf.isValid());

        decoder.stop();
        EXPECT_EQ(decoder.readAudio(1024).status, AudioDecoder::ReadStatus::EndOfStream);
    }

    // 2. Decode Track 1 stereo downmix subsong (2ch S24In32, FL+FR).
    {
        DvdaDecoder decoder(m_settings.get(), centralDirQStr());
        Track tDownmix(src.filepath, 3);
        tDownmix.setExtraProperty(u"_DVDA_SUBSONG_ID"_s, u"01010101"_s, Track::ExtraPropertyReloadPolicy::Preserve);

        const auto fmt = decoder.init(src, tDownmix, AudioDecoder::None);
        ASSERT_TRUE(fmt.has_value());
        EXPECT_EQ(fmt->sampleFormat(), SampleFormat::S24In32);
        EXPECT_EQ(fmt->channelCount(), 2);
        EXPECT_TRUE(fmt->hasChannelLayout());
        EXPECT_EQ(fmt->channelLayout(), (AudioFormat::ChannelLayout{AudioFormat::ChannelPosition::FrontLeft,
                                                                    AudioFormat::ChannelPosition::FrontRight}));

        const auto res = decoder.readAudio(2048);
        ASSERT_EQ(res.status, AudioDecoder::ReadStatus::DecodedAudio);
        EXPECT_GT(res.buffer.byteCount(), 0);

        // Abort stops subsequent reads cleanly.
        decoder.requestAbort();
        EXPECT_EQ(decoder.readAudio(2048).status, AudioDecoder::ReadStatus::EndOfStream);
        decoder.stop();
    }

    // 3. Existing playlist track with _DVDA_SUBSONG_ID remains playable even after filters hide it (SPEC D3).
    m_settings->set<Settings::Dvda::NoShortTracks>(true);
    {
        DvdaDecoder decoder(m_settings.get(), centralDirQStr());
        Track shortTrack(src.filepath, 1);
        shortTrack.setExtraProperty(u"_DVDA_SUBSONG_ID"_s, u"00010102"_s, Track::ExtraPropertyReloadPolicy::Preserve);

        const auto fmt = decoder.init(src, shortTrack, AudioDecoder::None);
        ASSERT_TRUE(fmt.has_value());
        EXPECT_EQ(fmt->sampleFormat(), SampleFormat::S16);
        EXPECT_EQ(fmt->channelCount(), 2);
        const auto res = decoder.readAudio(1024);
        EXPECT_EQ(res.status, AudioDecoder::ReadStatus::DecodedAudio);
        decoder.stop();
    }

    EXPECT_TRUE(isoFile.isOpen());
}

} // namespace
