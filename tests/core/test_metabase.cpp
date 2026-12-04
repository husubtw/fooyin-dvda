#include "core/dvda_disc.h"
#include "core/dvda_metabase.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace {

using namespace dvda;

class ScopedTempDir
{
public:
    explicit ScopedTempDir(std::string_view prefix)
    {
        static uint64_t counter = 0;
        const auto uniqueName   = std::string(prefix) + "_" + std::to_string(static_cast<long>(::getpid())) + "_"
                                + std::to_string(++counter);
        m_path                  = std::filesystem::temp_directory_path() / uniqueName;
        std::filesystem::remove_all(m_path);
        std::filesystem::create_directories(m_path);
    }

    ~ScopedTempDir()
    {
        std::error_code ec;
        std::filesystem::remove_all(m_path, ec);
    }

    ScopedTempDir(const ScopedTempDir&)            = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;

    [[nodiscard]] const std::filesystem::path& path() const noexcept
    {
        return m_path;
    }

private:
    std::filesystem::path m_path;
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
        const auto it = m_files.find(toUpperAscii(relativePath));
        if(it == m_files.end()) {
            return nullptr;
        }
        return std::make_unique<MemoryStream>(it->second);
    }

    [[nodiscard]] bool fileExists(std::string_view relativePath) const override
    {
        return m_files.contains(toUpperAscii(relativePath));
    }

private:
    std::unordered_map<std::string, std::vector<uint8_t>> m_files;
};

std::string readTextFile(const std::filesystem::path& path)
{
    std::ifstream ifs(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>()};
}

void writeTextFile(const std::filesystem::path& path, std::string_view content)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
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

struct TrackSpec
{
    uint8_t dm{0xFF};
    uint32_t pts{450000};
    uint32_t first{0};
    uint32_t last{0};
};

std::vector<uint8_t> makeSimpleAmgi(uint8_t audioTitlesets)
{
    std::vector<uint8_t> buf(2048, 0);
    std::memcpy(buf.data(), "DVDAUDIO-AMG", 12);
    buf[0x3F] = audioTitlesets;
    return buf;
}

std::vector<uint8_t> makeSimpleAtsi(uint32_t aobLastSector, const std::vector<TrackSpec>& tracks)
{
    std::vector<uint8_t> buf(4096, 0);
    std::memcpy(buf.data(), "DVDAUDIO-ATS", 12);
    writeBe32(buf, 0x0C, aobLastSector + 4U);
    writeBe32(buf, 0x1C, 1U);
    writeBe32(buf, 0xC0, 0U);
    std::memset(buf.data() + 0x180, 0xFF, static_cast<size_t>(14U) * 18U);
    // Matrix 0: unity L->L, R->R
    buf[0x180 + 0] = 0;
    buf[0x180 + 1] = 0;
    buf[0x180 + 2] = 0;
    buf[0x180 + 5] = 0;

    const size_t pgcit    = 0x0800;
    const size_t titleOff = 16;
    const auto sectorOff  = static_cast<uint16_t>(16U + (tracks.size() * 20U));
    const size_t endOff   = titleOff + sectorOff + (tracks.size() * 12U);
    writeBe16(buf, pgcit + 0, 1);
    writeBe32(buf, pgcit + 4, static_cast<uint32_t>(endOff - 1U));
    buf[pgcit + 8] = 1;
    writeBe32(buf, pgcit + 12, static_cast<uint32_t>(titleOff));

    const size_t tBase = pgcit + titleOff;
    buf[tBase + 2]     = static_cast<uint8_t>(tracks.size());
    buf[tBase + 3]     = static_cast<uint8_t>(tracks.size());
    writeBe16(buf, tBase + 12, sectorOff);

    for(size_t i = 0; i < tracks.size(); ++i) {
        const size_t tsOff = tBase + 16U + (i * 20U);
        buf[tsOff + 1]     = tracks[i].dm;
        buf[tsOff + 4]     = static_cast<uint8_t>(i + 1U);
        writeBe32(buf, tsOff + 10, tracks[i].pts);

        const size_t spOff = tBase + sectorOff + (i * 12U);
        writeBe32(buf, spOff + 4, tracks[i].first);
        writeBe32(buf, spOff + 8, tracks[i].last);
    }
    return buf;
}

std::vector<uint8_t> makePs1PcmSector(uint8_t chAssign, const std::vector<uint8_t>& pcmPayload)
{
    std::vector<uint8_t> sec(kDvdBlockSize, 0);
    sec[0]  = 0x00;
    sec[1]  = 0x00;
    sec[2]  = 0x01;
    sec[3]  = 0xBA;
    sec[13] = 0xF8;
    sec[14] = 0x00;
    sec[15] = 0x00;
    sec[16] = 0x01;
    sec[17] = 0xBD;

    const size_t ps1Total = 4U + 9U + pcmPayload.size();
    const auto pesLen     = static_cast<uint16_t>(3U + ps1Total);
    sec[18]               = static_cast<uint8_t>((static_cast<uint32_t>(pesLen) >> 8U) & 0xFFU);
    sec[19]               = static_cast<uint8_t>(pesLen & 0xFFU);
    sec[22]               = 0x00;

    const size_t ps1 = 23;
    sec[ps1 + 0]     = 0xA0;
    sec[ps1 + 3]     = 9;
    sec[ps1 + 7]     = 0x00; // 16-bit G1/G2
    sec[ps1 + 8]     = 0x00; // 48 kHz G1/G2
    sec[ps1 + 10]    = chAssign;
    std::memcpy(sec.data() + ps1 + 13U, pcmPayload.data(), pcmPayload.size());
    return sec;
}

TEST(MetabaseMd5Test, FormattingAndBupFallback)
{
    // Standard RFC 1321 MD5 test vectors (32 uppercase hex chars matching foo_input_dvda)
    EXPECT_EQ(DvdaMetabase::computeMd5Hex({}), "D41D8CD98F00B204E9800998ECF8427E");
    const std::string abc = "abc";
    EXPECT_EQ(
        DvdaMetabase::computeMd5Hex(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(abc.data()), abc.size())),
        "900150983CD24FB0D6963F7D28E17F72");

    // AUDIO_TS.IFO primary hash
    InMemoryFs fsIfo;
    const std::vector<uint8_t> ifoData = {'D', 'V', 'D', 'A', 'U', 'D', 'I', 'O', '-', 'A', 'M', 'G', 1, 2, 3, 4};
    fsIfo.add("AUDIO_TS.IFO", ifoData);
    const std::string ifoMd5 = DvdaMetabase::computeDiscStoreId(fsIfo);
    EXPECT_EQ(ifoMd5.size(), 32U);
    EXPECT_EQ(ifoMd5, DvdaMetabase::computeMd5Hex(ifoData));
    EXPECT_TRUE(std::ranges::all_of(ifoMd5, [](char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'); }));

    // AUDIO_TS.BUP fallback when AUDIO_TS.IFO is absent
    InMemoryFs fsBup;
    const std::vector<uint8_t> bupData = {'D', 'V', 'D', 'A', 'U', 'D', 'I', 'O', '-', 'A', 'M', 'G', 9, 8, 7, 6};
    fsBup.add("AUDIO_TS.BUP", bupData);
    EXPECT_EQ(DvdaMetabase::computeDiscStoreId(fsBup), DvdaMetabase::computeMd5Hex(bupData));

    // AUDIO_TS.BUP fallback when AUDIO_TS.IFO is 0-byte / unreadable
    InMemoryFs fsEmptyIfo;
    fsEmptyIfo.add("AUDIO_TS.IFO", {});
    fsEmptyIfo.add("AUDIO_TS.BUP", bupData);
    EXPECT_EQ(DvdaMetabase::computeDiscStoreId(fsEmptyIfo), DvdaMetabase::computeMd5Hex(bupData));

    // Neither present -> empty
    const InMemoryFs fsNone;
    EXPECT_TRUE(DvdaMetabase::computeDiscStoreId(fsNone).empty());
}

TEST(MetabaseStoreValidationTest, CaseInsensitiveIdTypePrefixAndMismatchRejection)
{
    const ScopedTempDir tmp("dvda_mb_store");
    const std::string md5Lower = "0123456789abcdef0123456789abcdef";
    const std::string md5Upper = "0123456789ABCDEF0123456789ABCDEF";
    const std::string otherMd5 = "fedcba9876543210fedcba9876543210";

    // Uppercase <store id> and "DVD" 3-char type prefix match
    {
        const auto xmlPath = tmp.path() / "upper.xml";
        writeTextFile(xmlPath, "<?xml version=\"1.0\" encoding=\"utf-8\"?><!--DVD-Audio metabase file-->"
                               "<root><store id=\""
                                   + md5Upper
                                   + "\" type=\"DVD-Audio\" version=\"1.2\">"
                                     "<track id=\"1.1.1\"><meta name=\"title\" value=\"Matched\"/></track>"
                                     "<track id=\"1.1.2\"><meta name=\"\" value=\"IgnoredEmptyName\"/></track>"
                                     "<track id=\"1.1.3\"><meta name=\"TITLE\" value=\"\"/></track>"
                                     "</store></root>");

        DvdaMetabase mb;
        ASSERT_TRUE(mb.openFile(xmlPath, md5Lower));
        EXPECT_TRUE(mb.canWrite());
        EXPECT_FALSE(mb.hasStoreMismatch());
        EXPECT_TRUE(mb.hasTags(SubsongId::encode(1, 1, 1, false)));
        EXPECT_EQ(mb.readTrack(SubsongId::encode(1, 1, 1, false)).firstValue("TITLE"), "Matched");
        EXPECT_FALSE(mb.hasTags(SubsongId::encode(1, 1, 2, false)));
        EXPECT_FALSE(mb.readTrack(SubsongId::encode(1, 1, 2, false)).hasMetaTags());
        // Empty value must not count as tagged (C6) and must be dropped by readTrack()
        EXPECT_FALSE(mb.hasTags(SubsongId::encode(1, 1, 3, false)));
        EXPECT_FALSE(mb.readTrack(SubsongId::encode(1, 1, 3, false)).hasMetaTags());
    }

    // Wrong type prefix (non-"DVD") rejected
    {
        const auto xmlPath     = tmp.path() / "wrong_type.xml";
        const std::string orig = "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                                 "<root><store id=\""
                               + md5Lower
                               + "\" type=\"SACD\" version=\"1.2\">"
                                 "<track id=\"1.1.1\"><meta name=\"title\" value=\"SACD Track\"/></track>"
                                 "</store></root>";
        writeTextFile(xmlPath, orig);

        DvdaMetabase mb;
        ASSERT_TRUE(mb.openFile(xmlPath, md5Lower));
        EXPECT_FALSE(mb.canWrite());
        EXPECT_TRUE(mb.hasStoreMismatch());
        EXPECT_FALSE(mb.hasTags(SubsongId::encode(1, 1, 1, false)));
        EXPECT_TRUE(mb.readTrack(SubsongId::encode(1, 1, 1, false)).empty());

        TrackMetadata meta;
        meta.setTagValue("TITLE", "Should Not Overwrite");
        EXPECT_FALSE(mb.writeTrack(SubsongId::encode(1, 1, 1, false), meta));
        EXPECT_EQ(readTextFile(xmlPath), orig);
    }

    // Mismatched <store id> rejected for both track and cover writes, leaving file untouched
    {
        const auto xmlPath     = tmp.path() / "mismatch.xml";
        const std::string orig = "<?xml version=\"1.0\" encoding=\"utf-8\"?><!--DVD-Audio metabase file-->"
                                 "<root><store id=\""
                               + otherMd5
                               + "\" type=\"DVDA\" version=\"1.2\">"
                                 "<track id=\"1.1.1\"><meta name=\"title\" value=\"Other Disc\"/></track>"
                                 "</store></root>";
        writeTextFile(xmlPath, orig);

        DvdaMetabase mb;
        ASSERT_TRUE(mb.openFile(xmlPath, md5Lower));
        EXPECT_FALSE(mb.canWrite());
        EXPECT_TRUE(mb.hasStoreMismatch());
        EXPECT_TRUE(mb.readTrack(SubsongId::encode(1, 1, 1, false)).empty());

        TrackMetadata meta;
        meta.setTagValue("TITLE", "Forbidden");
        EXPECT_FALSE(mb.writeTrack(SubsongId::encode(1, 1, 1, false), meta));
        EXPECT_FALSE(mb.writeTrack(SubsongId::encode(1, 1, 1, true), meta));
        const std::vector<uint8_t> cover = {0xFF, 0xD8, 0xFF, 0xE0};
        EXPECT_FALSE(mb.writeCover(AlbumArtId::Front, cover));
        EXPECT_FALSE(mb.commit());
        EXPECT_EQ(readTextFile(xmlPath), orig);
    }
}

TEST(MetabaseXmlTest, FullV12RoundTripMultiValueEscapingReplayGainAndCovers)
{
    const ScopedTempDir tmp("dvda_mb_roundtrip");
    const std::string md5 = "aabbccddeeff00112233445566778899";
    const auto xmlPath    = tmp.path() / "disc.xml";

    // Seed XML containing foo_input_dvda lowercase tags, untouched Icon (2) and Disc (6) album art,
    // plus plain-text Base64 for Other (0) and standard XML entities for comparison.
    const std::vector<uint8_t> iconBytes  = {0x89, 0x50, 0x4E, 0x47, 0x01, 0x02};
    const std::vector<uint8_t> discBytes  = {0x42, 0x4D, 0x10, 0x20, 0x30, 0x40};
    const std::vector<uint8_t> otherBytes = {0x01, 0x03, 0x05, 0x07, 0x09};
    const std::string initialXml = "<?xml version=\"1.0\" encoding=\"utf-8\"?><!--DVD-Audio metabase file-->"
                                   "<root><store id=\""
                                 + md5
                                 + "\" type=\"DVDA\" version=\"1.2\">"
                                   "<track id=\"1.1.1\">"
                                   "<meta name=\"title\" value=\"First Track\"/>"
                                   "<meta name=\"artist\" value=\"Alice; Bob;  Charlie\"/>"
                                   "<meta name=\"comment\" value=\"Line1&amp;#13;&amp;#10;Line2&#13;&#10;Line3\"/>"
                                   "<replaygain name=\"replaygain_track_gain\" value=\"-6.42 dB\"/>"
                                   "<replaygain name=\"replaygain_track_peak\" value=\"0.987654\"/>"
                                   "<replaygain name=\"replaygain_album_gain\" value=\"+1.25\"/>"
                                   "<replaygain name=\"replaygain_album_peak\" value=\"0.999123\"/>"
                                   "</track>"
                                   "<albumart id=\"0\">"
                                 + DvdaMetabase::encodeBase64(otherBytes)
                                 + "</albumart>"
                                   "<albumart id=\"2\"><![CDATA["
                                 + DvdaMetabase::encodeBase64(iconBytes)
                                 + "]]></albumart>"
                                   "<albumart id=\"6\"><![CDATA["
                                 + DvdaMetabase::encodeBase64(discBytes)
                                 + "]]></albumart>"
                                   "</store></root>";
    writeTextFile(xmlPath, initialXml);

    // 1. Verify reading foo_input_dvda XML: case-insensitive tags, ; split + leading space trim,
    // double-escaped + single-escaped \r\n, ReplayGain (" dB" and plain numeric), text & CDATA albumart.
    {
        DvdaMetabase mb;
        ASSERT_TRUE(mb.openFile(xmlPath, md5));
        const auto tr = mb.readTrack(SubsongId::encode(1, 1, 1, false));
        EXPECT_EQ(tr.firstValue("TITLE"), "First Track");
        EXPECT_EQ(tr.firstValue("title"), "First Track");
        const auto* artistTag = tr.findTag("ARTIST");
        ASSERT_NE(artistTag, nullptr);
        ASSERT_EQ(artistTag->values.size(), 3U);
        EXPECT_EQ(artistTag->values[0], "Alice");
        EXPECT_EQ(artistTag->values[1], "Bob");
        EXPECT_EQ(artistTag->values[2], "Charlie");
        EXPECT_EQ(tr.firstValue("COMMENT"), "Line1\r\nLine2\r\nLine3");

        ASSERT_TRUE(tr.replayGain.trackGainDb.has_value());
        ASSERT_TRUE(tr.replayGain.trackPeak.has_value());
        ASSERT_TRUE(tr.replayGain.albumGainDb.has_value());
        ASSERT_TRUE(tr.replayGain.albumPeak.has_value());
        EXPECT_NEAR(*tr.replayGain.trackGainDb, -6.42, 1e-6);
        EXPECT_NEAR(*tr.replayGain.trackPeak, 0.987654, 1e-6);
        EXPECT_NEAR(*tr.replayGain.albumGainDb, 1.25, 1e-6);
        EXPECT_NEAR(*tr.replayGain.albumPeak, 0.999123, 1e-6);

        EXPECT_EQ(mb.readCover(AlbumArtId::Other), otherBytes);
        EXPECT_EQ(mb.readCover(AlbumArtId::Icon), iconBytes);
        EXPECT_EQ(mb.readCover(AlbumArtId::Disc), discBytes);
    }

    // 2. Write new track tags, multiline \r\n, multi-value, all 4 ReplayGain fields, and covers 0/3/4/8
    const std::vector<uint8_t> newOther  = {0xAA, 0xBB, 0xCC};
    const std::vector<uint8_t> newFront  = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10};
    const std::vector<uint8_t> newBack   = {0xFF, 0xD8, 0xFF, 0xE1, 0x11, 0x22, 0x33};
    const std::vector<uint8_t> newArtist = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    {
        DvdaMetabase mb;
        ASSERT_TRUE(mb.openFile(xmlPath, md5));

        TrackMetadata meta;
        meta.setTagValue("title", "Updated Track");
        meta.setTag("GENRE", {"Classical", "Orchestral", "Live "});
        meta.setTagValue("COMMENT", "Row A\r\nRow B\nRow C");
        meta.replayGain.trackGainDb = 1.23;
        meta.replayGain.trackPeak   = 0.912345;
        meta.replayGain.albumGainDb = -4.5;
        meta.replayGain.albumPeak   = 0.987654;

        ASSERT_TRUE(mb.setTrack(SubsongId::encode(1, 2, 3, false), meta));
        ASSERT_TRUE(mb.setCover(AlbumArtId::Other, newOther));
        ASSERT_TRUE(mb.setCover(AlbumArtId::Front, newFront));
        ASSERT_TRUE(mb.setCover(AlbumArtId::Back, newBack));
        ASSERT_TRUE(mb.setCover(AlbumArtId::Artist, newArtist));
        ASSERT_TRUE(mb.commit());
    }

    // Verify exact raw XML serialization details (double-escaping, " dB", CDATA, skeleton)
    const std::string rawXml = readTextFile(xmlPath);
    EXPECT_NE(rawXml.find("<?xml version=\"1.0\" encoding=\"utf-8\"?><!--DVD-Audio metabase file--><root>"),
              std::string::npos);
    EXPECT_NE(rawXml.find("value=\"Row A&amp;#13;&amp;#10;Row B&amp;#10;Row C\""), std::string::npos);
    EXPECT_NE(rawXml.find("value=\"Classical;Orchestral;Live \""), std::string::npos);
    EXPECT_NE(rawXml.find("name=\"replaygain_track_gain\" value=\"+1.23 dB\""), std::string::npos);
    EXPECT_NE(rawXml.find("name=\"replaygain_track_peak\" value=\"0.912345\""), std::string::npos);
    EXPECT_NE(rawXml.find("name=\"replaygain_album_gain\" value=\"-4.50 dB\""), std::string::npos);
    EXPECT_NE(rawXml.find("name=\"replaygain_album_peak\" value=\"0.987654\""), std::string::npos);
    EXPECT_NE(rawXml.find("<albumart id=\"3\"><![CDATA[" + DvdaMetabase::encodeBase64(newFront) + "]]></albumart>"),
              std::string::npos);

    // 3. Reopen and verify full round-trip + untouched Icon (2) & Disc (6) nodes
    {
        DvdaMetabase mb;
        ASSERT_TRUE(mb.openFile(xmlPath, md5));
        const auto tr = mb.readTrack(SubsongId::encode(1, 2, 3, false));
        EXPECT_EQ(tr.firstValue("TITLE"), "Updated Track");
        const auto* genre = tr.findTag("genre");
        ASSERT_NE(genre, nullptr);
        ASSERT_EQ(genre->values.size(), 3U);
        EXPECT_EQ(genre->values[0], "Classical");
        EXPECT_EQ(genre->values[1], "Orchestral");
        EXPECT_EQ(genre->values[2], "Live "); // Only leading ASCII space trimmed
        EXPECT_EQ(tr.firstValue("comment"), "Row A\r\nRow B\nRow C");
        EXPECT_NEAR(*tr.replayGain.trackGainDb, 1.23, 1e-6);
        EXPECT_NEAR(*tr.replayGain.trackPeak, 0.912345, 1e-6);
        EXPECT_NEAR(*tr.replayGain.albumGainDb, -4.50, 1e-6);
        EXPECT_NEAR(*tr.replayGain.albumPeak, 0.987654, 1e-6);

        EXPECT_EQ(mb.readCover(AlbumArtId::Other), newOther);
        EXPECT_EQ(mb.readCover(AlbumArtId::Front), newFront);
        EXPECT_EQ(mb.readCover(AlbumArtId::Back), newBack);
        EXPECT_EQ(mb.readCover(AlbumArtId::Artist), newArtist);
        // Untouched Icon (2) and Disc (6) must survive intact!
        EXPECT_EQ(mb.readCover(AlbumArtId::Icon), iconBytes);
        EXPECT_EQ(mb.readCover(AlbumArtId::Disc), discBytes);
    }
}

TEST(MetabaseCoverTest, UnchangedCoverDedupUpdateAndRemoval)
{
    const ScopedTempDir tmp("dvda_mb_cover_dedup");
    const std::string md5 = "11223344556677889900aabbccddeeff";
    const auto xmlPath    = tmp.path() / "covers.xml";

    const std::vector<uint8_t> coverA = {0xFF, 0xD8, 0xFF, 0xE0, 0x01, 0x02, 0x03};
    const std::vector<uint8_t> coverB = {0xFF, 0xD8, 0xFF, 0xE0, 0x09, 0x08, 0x07, 0x06};
    const std::vector<uint8_t> icon   = {0x89, 0x50, 0x4E, 0x47};

    DvdaMetabase mb;
    ASSERT_TRUE(mb.openFile(xmlPath, md5));
    ASSERT_TRUE(mb.setCover(AlbumArtId::Icon, icon));
    ASSERT_TRUE(mb.writeCover(AlbumArtId::Front, coverA));
    ASSERT_TRUE(std::filesystem::exists(xmlPath));

    // Backdate mtime by 30 seconds so any rewrite is unambiguously detectable
    const auto pastTime = std::filesystem::last_write_time(xmlPath) - std::chrono::seconds(30);
    std::filesystem::last_write_time(xmlPath, pastTime);
    ASSERT_EQ(std::filesystem::last_write_time(xmlPath), pastTime);

    // Re-writing identical cover bytes on the same instance must skip disk write
    ASSERT_TRUE(mb.writeCover(AlbumArtId::Front, coverA));
    EXPECT_EQ(std::filesystem::last_write_time(xmlPath), pastTime);

    // Re-writing identical cover bytes on a freshly opened instance must also skip disk write
    {
        DvdaMetabase mb2;
        ASSERT_TRUE(mb2.openFile(xmlPath, md5));
        ASSERT_TRUE(mb2.writeCover(AlbumArtId::Front, coverA));
        EXPECT_EQ(std::filesystem::last_write_time(xmlPath), pastTime);
    }

    // Updating cover with different bytes must rewrite disk and update value
    ASSERT_TRUE(mb.writeCover(AlbumArtId::Front, coverB));
    EXPECT_GT(std::filesystem::last_write_time(xmlPath), pastTime);
    EXPECT_EQ(mb.readCover(AlbumArtId::Front), coverB);
    EXPECT_EQ(mb.readCover(AlbumArtId::Icon), icon);

    // Removing cover deletes node while preserving Icon; removing again skips disk write
    ASSERT_TRUE(mb.writeCover(AlbumArtId::Front, {}));
    EXPECT_FALSE(mb.readCover(AlbumArtId::Front).has_value());
    EXPECT_EQ(mb.readCover(AlbumArtId::Icon), icon);

    const auto pastTime2 = std::filesystem::last_write_time(xmlPath) - std::chrono::seconds(30);
    std::filesystem::last_write_time(xmlPath, pastTime2);
    ASSERT_TRUE(mb.writeCover(AlbumArtId::Front, {}));
    EXPECT_EQ(std::filesystem::last_write_time(xmlPath), pastTime2);
}

TEST(MetabaseRegressionTest, DeletingEmptyTrackDoesNotDeleteSiblingTracks)
{
    const ScopedTempDir tmp("dvda_mb_empty_track");
    const std::string md5 = "abcdef0123456789abcdef0123456789";
    const auto xmlPath    = tmp.path() / "siblings.xml";

    const SubsongId id1 = SubsongId::encode(1, 1, 1, false);
    const SubsongId id2 = SubsongId::encode(1, 1, 2, false);
    const SubsongId id3 = SubsongId::encode(1, 1, 3, false);

    {
        DvdaMetabase mb;
        ASSERT_TRUE(mb.openFile(xmlPath, md5));
        TrackMetadata m1;
        m1.setTagValue("TITLE", "Track 1");
        TrackMetadata m2;
        m2.setTagValue("TITLE", "Track 2");
        TrackMetadata m3;
        m3.setTagValue("TITLE", "Track 3");
        ASSERT_TRUE(mb.setTrack(id1, m1));
        ASSERT_TRUE(mb.setTrack(id2, m2));
        ASSERT_TRUE(mb.setTrack(id3, m3));
        ASSERT_TRUE(mb.commit());
    }

    // Clear Track 2 (middle track) -> must remove ONLY <track id="1.1.2">, NOT <track id="1.1.1">!
    {
        DvdaMetabase mb;
        ASSERT_TRUE(mb.openFile(xmlPath, md5));
        ASSERT_TRUE(mb.writeTrack(id2, TrackMetadata{}));
    }

    const std::string rawXml = readTextFile(xmlPath);
    EXPECT_NE(rawXml.find("<track id=\"1.1.1\">"), std::string::npos);
    EXPECT_EQ(rawXml.find("<track id=\"1.1.2\""), std::string::npos);
    EXPECT_NE(rawXml.find("<track id=\"1.1.3\">"), std::string::npos);

    DvdaMetabase verify;
    ASSERT_TRUE(verify.openFile(xmlPath, md5));
    EXPECT_EQ(verify.readTrack(id1).firstValue("TITLE"), "Track 1");
    EXPECT_TRUE(verify.readTrack(id2).empty());
    EXPECT_EQ(verify.readTrack(id3).firstValue("TITLE"), "Track 3");
}

TEST(MetabaseAtomicCommitTest, CreatesParentDirsAndLeavesZeroTempFiles)
{
    const ScopedTempDir tmp("dvda_mb_atomic");
    const std::string md5 = "00112233445566778899aabbccddeeff";
    const auto nestedDir  = tmp.path() / "nested" / "deep" / "dvda_metabase";
    const auto xmlPath    = nestedDir / (md5 + ".xml");

    DvdaMetabase mb;
    ASSERT_TRUE(mb.openFile(xmlPath, md5));
    EXPECT_FALSE(std::filesystem::exists(nestedDir)); // open must not eagerly create dirs

    // Clearing an absent track must not write an empty XML file to disk
    EXPECT_TRUE(mb.writeTrack(SubsongId::encode(1, 1, 1, false), TrackMetadata{}));
    EXPECT_FALSE(std::filesystem::exists(xmlPath));

    TrackMetadata m1;
    m1.setTagValue("TITLE", "First Commit");
    ASSERT_TRUE(mb.writeTrack(SubsongId::encode(1, 1, 1, false), m1));
    EXPECT_TRUE(std::filesystem::exists(xmlPath));

    TrackMetadata m2;
    m2.setTagValue("TITLE", "Second Commit");
    ASSERT_TRUE(mb.writeTrack(SubsongId::encode(1, 1, 1, false), m2));

    // Verify exactly one file exists in nestedDir (zero leftover .tmp.* files)
    std::vector<std::filesystem::path> entries;
    for(const auto& entry : std::filesystem::directory_iterator(nestedDir)) {
        entries.push_back(entry.path());
    }
    ASSERT_EQ(entries.size(), 1U);
    EXPECT_EQ(entries.front(), xmlPath);

    DvdaMetabase verify;
    ASSERT_TRUE(verify.openFile(xmlPath, md5));
    EXPECT_EQ(verify.readTrack(SubsongId::encode(1, 1, 1, false)).firstValue("TITLE"), "Second Commit");
}

TEST(MetabaseMigrationTest, StoreTagsWithIsoCopiesCentralXmlWhenAbsent)
{
    const ScopedTempDir tmp("dvda_mb_migrate");
    const auto centralDir = tmp.path() / "central";
    const auto isoDir     = tmp.path() / "albums";
    std::filesystem::create_directories(isoDir);
    const auto isoPath     = isoDir / "my.album.iso";
    const auto sidecarPath = isoDir / "my.album.xml";

    InMemoryFs fs;
    fs.add("AUDIO_TS.IFO", makeSimpleAmgi(1));
    const std::string md5 = DvdaMetabase::computeDiscStoreId(fs);
    ASSERT_EQ(md5.size(), 32U);

    // Seed central <md5>.xml
    const auto centralXml                 = centralDir / (md5 + ".xml");
    const std::vector<uint8_t> coverBytes = {0xFF, 0xD8, 0xFF, 0xE0, 0x42};
    {
        DvdaMetabase seed;
        ASSERT_TRUE(seed.openFile(centralXml, md5));
        TrackMetadata meta;
        meta.setTagValue("TITLE", "Migrated Title");
        ASSERT_TRUE(seed.setTrack(SubsongId::encode(1, 1, 1, false), meta));
        ASSERT_TRUE(seed.setCover(AlbumArtId::Front, coverBytes));
        ASSERT_TRUE(seed.commit());
    }
    ASSERT_FALSE(std::filesystem::exists(sidecarPath));

    // Open with storeTagsWithIso=true for ISO -> must copy central XML to <iso_without_ext>.xml
    {
        DvdaMetabase mb;
        const MetabaseOpenOptions opts{
            .centralMetabaseDir = centralDir,
            .sourcePath         = isoPath,
            .mediaType          = MediaType::Iso,
            .storeTagsWithIso   = true,
        };
        ASSERT_TRUE(mb.open(fs, opts));
        EXPECT_EQ(mb.xmlPath(), sidecarPath);
        EXPECT_TRUE(std::filesystem::exists(sidecarPath));
        EXPECT_EQ(mb.readTrack(SubsongId::encode(1, 1, 1, false)).firstValue("TITLE"), "Migrated Title");
        EXPECT_EQ(mb.readCover(AlbumArtId::Front), coverBytes);
    }

    // For AUDIO_TS.IFO folder, storeTagsWithIso=true MUST still resolve to central <md5>.xml
    {
        const MetabaseOpenOptions ifoOpts{
            .centralMetabaseDir = centralDir,
            .sourcePath         = isoDir / "AUDIO_TS" / "AUDIO_TS.IFO",
            .mediaType          = MediaType::Ifo,
            .storeTagsWithIso   = true,
        };
        EXPECT_EQ(DvdaMetabase::resolveXmlPath(ifoOpts, md5), centralXml);
    }
}

TEST(MetabaseDownmixRuleTest, D8DownmixWriteTrackNoOpAndWriteCoverAllowed)
{
    const ScopedTempDir tmp("dvda_mb_d8");
    const std::string md5 = "99887766554433221100ffeeddccbbaa";
    const auto xmlPath    = tmp.path() / "d8.xml";

    const SubsongId nativeId  = SubsongId::encode(1, 1, 1, false);
    const SubsongId downmixId = SubsongId::encode(1, 1, 1, true);

    DvdaMetabase mb;
    ASSERT_TRUE(mb.openFile(xmlPath, md5));

    TrackMetadata nativeMeta;
    nativeMeta.setTagValue("TITLE", "Native Symphony");
    ASSERT_TRUE(mb.writeTrack(nativeId, nativeMeta));

    const auto pastTime = std::filesystem::last_write_time(xmlPath) - std::chrono::seconds(30);
    std::filesystem::last_write_time(xmlPath, pastTime);

    // Downmix writeTrack must be a silent XML no-op returning true (never writes " (stereo downmix)")
    TrackMetadata downmixMeta;
    downmixMeta.setTagValue("TITLE", "Native Symphony (stereo downmix)");
    EXPECT_TRUE(mb.writeTrack(downmixId, downmixMeta));
    EXPECT_EQ(std::filesystem::last_write_time(xmlPath), pastTime);
    EXPECT_EQ(mb.readTrack(nativeId).firstValue("TITLE"), "Native Symphony");
    EXPECT_EQ(mb.readTrack(downmixId).firstValue("TITLE"), "Native Symphony");

    // writeCover remains allowed (disc-level <albumart>)
    const std::vector<uint8_t> frontArt = {0xFF, 0xD8, 0xFF, 0xDB, 0x01};
    EXPECT_TRUE(mb.writeCover(AlbumArtId::Front, frontArt));
    EXPECT_EQ(mb.readCover(AlbumArtId::Front), frontArt);
}

TEST(DiscMetabaseIntegrationTest, OverlayDownmixSuffixNoUntaggedAndReadWriteMethods)
{
    const ScopedTempDir tmp("dvda_disc_mb");
    const auto centralDir = tmp.path() / "dvda_metabase";

    const auto makeFs = [] {
        auto fs = std::make_unique<InMemoryFs>();
        fs->add("AUDIO_TS.IFO", makeSimpleAmgi(1));
        fs->add("ATS_01_0.IFO", makeSimpleAtsi(1, {
                                                      {.dm = 0, .pts = 900000, .first = 0, .last = 0},
                                                      {.dm = 0xFF, .pts = 900000, .first = 1, .last = 1},
                                                  }));
        std::vector<uint8_t> aob;
        auto blk0 = makePs1PcmSector(12, std::vector<uint8_t>(24, 0x01)); // 6ch with matrix 0
        auto blk1 = makePs1PcmSector(1, std::vector<uint8_t>(8, 0x02));   // 2ch no downmix
        aob.insert(aob.end(), blk0.begin(), blk0.end());
        aob.insert(aob.end(), blk1.begin(), blk1.end());
        fs->add("ATS_01_1.AOB", std::move(aob));
        return fs;
    };

    // Pre-populate metabase with tags on Track 1 ONLY (Track 2 untagged)
    {
        const auto fs = makeFs();
        DvdaMetabase mb;
        ASSERT_TRUE(mb.open(*fs, MetabaseOpenOptions{
                                     .centralMetabaseDir = centralDir,
                                     .sourcePath         = {},
                                     .mediaType          = MediaType::Ifo,
                                     .storeTagsWithIso   = false,
                                 }));
        TrackMetadata t1;
        t1.setTagValue("title", "Symphony No. 9");
        t1.setTag("ARTIST", {"Beethoven", "Vienna Philharmonic"});
        t1.replayGain.trackGainDb = -5.25;
        ASSERT_TRUE(mb.writeTrack(SubsongId::encode(1, 1, 1, false), t1));
    }

    // 1. Open with noUntaggedTracks=false -> Track 1 tagged (native + downmix suffix), Track 2 default title
    {
        DecodeOptions opts;
        opts.centralMetabaseDir = centralDir;
        DvdaDisc disc;
        ASSERT_TRUE(disc.openDirectory(makeFs(), opts));
        ASSERT_TRUE(disc.hasMetabase());
        ASSERT_EQ(disc.tracks().size(), 3U);

        EXPECT_EQ(disc.tracks()[0].subsongId, SubsongId::encode(1, 1, 1, false));
        EXPECT_EQ(disc.tracks()[0].title, "Symphony No. 9");
        EXPECT_EQ(disc.tracks()[0].metadata.firstValue("artist"), "Beethoven");
        ASSERT_TRUE(disc.tracks()[0].metadata.replayGain.trackGainDb.has_value());
        EXPECT_NEAR(*disc.tracks()[0].metadata.replayGain.trackGainDb, -5.25, 1e-6);

        EXPECT_EQ(disc.tracks()[1].subsongId, SubsongId::encode(1, 1, 2, false));
        EXPECT_EQ(disc.tracks()[1].title, "L-R 16/48000");
        EXPECT_FALSE(disc.tracks()[1].metadata.hasMetaTags());

        EXPECT_EQ(disc.tracks()[2].subsongId, SubsongId::encode(1, 1, 1, true));
        EXPECT_EQ(disc.tracks()[2].title, "Symphony No. 9 (stereo downmix)");
        EXPECT_EQ(disc.tracks()[2].metadata.firstValue("TITLE"), "Symphony No. 9");

        // Write via DvdaDisc: downmix is silent no-op returning true; native updates both XML & in-memory tracks
        TrackMetadata dmAttempt;
        dmAttempt.setTagValue("TITLE", "Should Be Ignored (stereo downmix)");
        EXPECT_TRUE(disc.writeTrackMetadata(SubsongId::encode(1, 1, 1, true), dmAttempt));
        EXPECT_EQ(disc.tracks()[0].title, "Symphony No. 9");

        TrackMetadata updatedT1;
        updatedT1.setTagValue("TITLE", "Ode to Joy");
        EXPECT_TRUE(disc.writeTrackMetadata(SubsongId::encode(1, 1, 1, false), updatedT1));
        EXPECT_EQ(disc.tracks()[0].title, "Ode to Joy");
        EXPECT_EQ(disc.tracks()[2].title, "Ode to Joy (stereo downmix)");

        const std::vector<uint8_t> cover = {0xFF, 0xD8, 0xFF, 0xE0, 0x55};
        EXPECT_TRUE(disc.writeCover(AlbumArtId::Front, cover));
        EXPECT_EQ(disc.readCover(AlbumArtId::Front), cover);
    }

    // 2. Open with noUntaggedTracks=true -> Track 2 filtered out; Track 1 native + downmix kept
    {
        DecodeOptions opts;
        opts.centralMetabaseDir = centralDir;
        opts.noUntaggedTracks   = true;
        DvdaDisc disc;
        ASSERT_TRUE(disc.openDirectory(makeFs(), opts));
        ASSERT_EQ(disc.tracks().size(), 2U);
        EXPECT_EQ(disc.tracks()[0].subsongId, SubsongId::encode(1, 1, 1, false));
        EXPECT_EQ(disc.tracks()[0].title, "Ode to Joy");
        EXPECT_EQ(disc.tracks()[1].subsongId, SubsongId::encode(1, 1, 1, true));
        EXPECT_EQ(disc.tracks()[1].title, "Ode to Joy (stereo downmix)");
    }

    // 3. Standalone AOB has no metabase -> writeTrackMetadata / writeCover return false
    {
        const auto blk = makePs1PcmSector(1, std::vector<uint8_t>(16, 0x10));
        DvdaDisc standalone;
        ASSERT_TRUE(standalone.openStandaloneAob(std::make_shared<MemoryStream>(blk)));
        EXPECT_FALSE(standalone.hasMetabase());
        TrackMetadata meta;
        meta.setTagValue("TITLE", "Nope");
        EXPECT_FALSE(standalone.writeTrackMetadata(SubsongId::encode(1, 1, 1, false), meta));
        const std::vector<uint8_t> cover = {0x01, 0x02};
        EXPECT_FALSE(standalone.writeCover(AlbumArtId::Front, cover));
        EXPECT_FALSE(standalone.readCover(AlbumArtId::Front).has_value());
    }
}

TEST(MetabaseParityTest, UppercaseStoreIdCaseInsensitiveCentralLookupAndSemicolons)
{
    const ScopedTempDir tmp("dvda_mb_parity");
    const auto centralDir = tmp.path() / "central";
    const auto isoDir     = tmp.path() / "iso_dir";
    std::filesystem::create_directories(centralDir);
    std::filesystem::create_directories(isoDir);

    InMemoryFs fs;
    fs.add("AUDIO_TS.IFO", makeSimpleAmgi(1));
    const std::string md5Upper = DvdaMetabase::computeDiscStoreId(fs);
    const std::string md5Lower = toLowerAscii(md5Upper);
    ASSERT_NE(md5Upper, md5Lower);

    // 1. Newly created central file uses uppercase <MD5>.xml and uppercase <store id="...">
    {
        const MetabaseOpenOptions opts{
            .centralMetabaseDir = centralDir,
            .sourcePath         = {},
            .mediaType          = MediaType::Ifo,
            .storeTagsWithIso   = false,
        };
        EXPECT_EQ(DvdaMetabase::resolveXmlPath(opts, md5Lower), centralDir / (md5Upper + ".xml"));

        DvdaMetabase mb;
        ASSERT_TRUE(mb.open(fs, opts));
        TrackMetadata meta;
        meta.setTagValue("TITLE", "Part I; Part II");
        meta.setTagValue("ALBUM", "Disc 1;Bonus");
        meta.setTagValue("COMMENT", "Note A; Note B\r\nLine 2");
        meta.setTag("ARTIST", {"Alice", "Bob"});
        ASSERT_TRUE(mb.writeTrack(SubsongId::encode(1, 1, 1, false), meta));

        const std::string raw = readTextFile(centralDir / (md5Upper + ".xml"));
        EXPECT_NE(raw.find("<store id=\"" + md5Upper + "\" type=\"DVDA\" version=\"1.2\">"), std::string::npos);
    }

    // 2. Rename to lowercase <md5>.xml (legacy Linux file) -> resolveXmlPath() and open() still find it,
    //    and singleValue()/titleOverride() preserve semicolons verbatim while ARTIST splits on ';'.
    const auto upperPath = centralDir / (md5Upper + ".xml");
    const auto lowerPath = centralDir / (md5Lower + ".xml");
    std::filesystem::rename(upperPath, lowerPath);
    ASSERT_FALSE(std::filesystem::exists(upperPath));
    ASSERT_TRUE(std::filesystem::exists(lowerPath));

    {
        const MetabaseOpenOptions opts{
            .centralMetabaseDir = centralDir,
            .sourcePath         = {},
            .mediaType          = MediaType::Ifo,
            .storeTagsWithIso   = false,
        };
        EXPECT_EQ(DvdaMetabase::resolveXmlPath(opts, md5Upper), lowerPath);

        DvdaMetabase mb;
        ASSERT_TRUE(mb.open(fs, opts));
        EXPECT_EQ(mb.xmlPath(), lowerPath);
        const SubsongId id = SubsongId::encode(1, 1, 1, false);
        EXPECT_EQ(mb.titleOverride(id), "Part I; Part II");
        const auto tr = mb.readTrack(id);
        EXPECT_EQ(tr.singleValue("TITLE"), "Part I; Part II");
        EXPECT_EQ(tr.singleValue("ALBUM"), "Disc 1;Bonus");
        EXPECT_EQ(tr.singleValue("COMMENT"), "Note A; Note B\r\nLine 2");
        const auto* artist = tr.findTag("ARTIST");
        ASSERT_NE(artist, nullptr);
        ASSERT_EQ(artist->values.size(), 2U);
        EXPECT_EQ(artist->values[0], "Alice");
        EXPECT_EQ(artist->values[1], "Bob");
    }

    // 3. Central-to-sidecar copy also finds lowercase <md5>.xml on Linux
    {
        const auto isoPath     = isoDir / "disc.iso";
        const auto sidecarPath = isoDir / "disc.xml";
        DvdaMetabase mb;
        const MetabaseOpenOptions opts{
            .centralMetabaseDir = centralDir,
            .sourcePath         = isoPath,
            .mediaType          = MediaType::Iso,
            .storeTagsWithIso   = true,
        };
        ASSERT_TRUE(mb.open(fs, opts));
        EXPECT_TRUE(std::filesystem::exists(sidecarPath));
        EXPECT_EQ(mb.titleOverride(SubsongId::encode(1, 1, 1, false)), "Part I; Part II");
    }
}

TEST(MetabaseConcurrencyTest, ParallelWritersPreserveAllTracksAndBatchedCovers)
{
    const ScopedTempDir tmp("dvda_mb_concurrent");
    const std::string md5 = "949F58FE69D461C43E2144A7B2899D23";
    const auto xmlPath    = tmp.path() / (md5 + ".xml");

    constexpr uint8_t kThreadCount = 8;
    std::vector<std::thread> threads;
    threads.reserve(kThreadCount + 1U);

    // Multiple distinct DvdaMetabase instances opened before any writes occur (stale initial snapshots),
    // then writing distinct tracks concurrently -> per-path mutex + reload-before-commit must preserve all!
    std::vector<std::unique_ptr<DvdaMetabase>> instances;
    instances.reserve(kThreadCount + 1U);
    for(uint8_t i = 0; i <= kThreadCount; ++i) {
        auto mb = std::make_unique<DvdaMetabase>();
        ASSERT_TRUE(mb->openFile(xmlPath, md5));
        instances.push_back(std::move(mb));
    }

    for(uint8_t i = 1; i <= kThreadCount; ++i) {
        DvdaMetabase* mbPtr = instances[i - 1U].get();
        threads.emplace_back([mbPtr, i] {
            TrackMetadata meta;
            meta.setTagValue("TITLE", "Concurrent Track " + std::to_string(i));
            EXPECT_TRUE(mbPtr->writeTrack(SubsongId::encode(1, 1, i, false), meta));
        });
    }

    const std::vector<uint8_t> frontArt = {0xFF, 0xD8, 0xFF, 0xE0, 0x11, 0x22};
    const std::vector<uint8_t> backArt  = {0x89, 0x50, 0x4E, 0x47, 0x33, 0x44};
    DvdaMetabase* coverMb               = instances[kThreadCount].get();
    threads.emplace_back([coverMb, &frontArt, &backArt] {
        const std::array<CoverWrite, 2> batch = {
            {
                {.artId = AlbumArtId::Front, .data = frontArt},
                {.artId = AlbumArtId::Back, .data = backArt},
            },
        };
        EXPECT_TRUE(coverMb->writeCovers(batch));
    });

    for(auto& th : threads) {
        th.join();
    }

    DvdaMetabase verify;
    ASSERT_TRUE(verify.openFile(xmlPath, md5));
    for(uint8_t i = 1; i <= kThreadCount; ++i) {
        EXPECT_EQ(verify.titleOverride(SubsongId::encode(1, 1, i, false)), "Concurrent Track " + std::to_string(i));
    }
    EXPECT_EQ(verify.readCover(AlbumArtId::Front), frontArt);
    EXPECT_EQ(verify.readCover(AlbumArtId::Back), backArt);
}

} // namespace
