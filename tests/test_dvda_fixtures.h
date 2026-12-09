#pragma once

#include "core/dvda_media.h"
#include "core/dvda_types.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dvda::test {

inline void writeLe16(std::vector<uint8_t>& buf, size_t off, uint16_t v)
{
    buf[off + 0] = static_cast<uint8_t>(v & 0xFFU);
    buf[off + 1] = static_cast<uint8_t>((static_cast<uint32_t>(v) >> 8U) & 0xFFU);
}

inline void writeLe32(std::vector<uint8_t>& buf, size_t off, uint32_t v)
{
    buf[off + 0] = static_cast<uint8_t>(v & 0xFFU);
    buf[off + 1] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
    buf[off + 2] = static_cast<uint8_t>((v >> 16U) & 0xFFU);
    buf[off + 3] = static_cast<uint8_t>((v >> 24U) & 0xFFU);
}

inline void writeBe16(std::vector<uint8_t>& buf, size_t off, uint16_t v)
{
    buf[off + 0] = static_cast<uint8_t>((static_cast<uint32_t>(v) >> 8U) & 0xFFU);
    buf[off + 1] = static_cast<uint8_t>(v & 0xFFU);
}

inline void writeBe32(std::vector<uint8_t>& buf, size_t off, uint32_t v)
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

// Builds a minimal valid UDF 1.02 ISO image readable by libdvdread.
inline std::vector<uint8_t>
buildSyntheticUdfIso(const std::string& volId,
                     const std::vector<std::pair<std::string, std::vector<uint8_t>>>& audioTsFiles)
{
    constexpr uint32_t kPartStart = 300;
    constexpr uint32_t kPartLen   = 600;
    constexpr size_t kBlockSize   = kDvdBlockSize;
    std::vector<uint8_t> iso(static_cast<size_t>(kPartStart + kPartLen) * kBlockSize, 0);

    const auto sectorOff = [](uint32_t lba) -> size_t {
        return static_cast<size_t>(lba) * kBlockSize;
    };

    // LBA 256: AVDP
    const size_t avdp = sectorOff(256);
    writeLe16(iso, avdp + 0, 2);
    writeLe32(iso, avdp + 16, 4U * kDvdBlockSize);
    writeLe32(iso, avdp + 20, 32);
    writeLe32(iso, avdp + 24, 4U * kDvdBlockSize);
    writeLe32(iso, avdp + 28, 32);

    // LBA 32: PVD
    const size_t pvd = sectorOff(32);
    writeLe16(iso, pvd + 0, 1);
    iso[pvd + 24]     = 8;
    const size_t vlen = std::min<size_t>(volId.size(), 30U);
    if(vlen > 0U) {
        std::memcpy(iso.data() + pvd + 25, volId.data(), vlen);
    }
    iso[pvd + 24 + 31] = static_cast<uint8_t>(vlen + 1U);

    // LBA 33: Partition Descriptor
    const size_t pd = sectorOff(33);
    writeLe16(iso, pd + 0, 5);
    writeLe16(iso, pd + 22, 0);
    writeLe32(iso, pd + 188, kPartStart);
    writeLe32(iso, pd + 192, kPartLen);

    // LBA 34: Logical Volume Descriptor
    const size_t lvd = sectorOff(34);
    writeLe16(iso, lvd + 0, 6);
    writeLe32(iso, lvd + 212, kDvdBlockSize);
    writeLe32(iso, lvd + 248, kDvdBlockSize);
    writeLe32(iso, lvd + 252, 0);
    writeLe16(iso, lvd + 256, 0);

    // LBA 35: Terminating Descriptor
    writeLe16(iso, sectorOff(35), 8);

    // rel 0: FSD
    const size_t fsd = sectorOff(kPartStart + 0);
    writeLe16(iso, fsd + 0, 256);
    writeLe32(iso, fsd + 400, kDvdBlockSize);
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
        writeLe32(iso, off + 20, kDvdBlockSize);
        writeLe32(iso, off + 24, spec.targetFeRelLba);
        writeLe16(iso, off + 28, 0);
        writeLe16(iso, off + 36, 0);
        iso[off + 38] = 8;
        if(!spec.name.empty()) {
            std::memcpy(iso.data() + off + 39, spec.name.data(), spec.name.size());
        }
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
    uint8_t g1BitsCode{0};
    uint8_t g2BitsCode{0};
    uint8_t g1RateCode{0};
    uint8_t g2RateCode{0};
    uint8_t chAssign{1};
};

inline std::vector<uint8_t> makePs1Sector(uint8_t subStreamId, std::span<const uint8_t> extra,
                                          std::span<const uint8_t> payload)
{
    std::vector<uint8_t> sector(kDvdBlockSize, 0);
    sector[0] = 0x00;
    sector[1] = 0x00;
    sector[2] = 0x01;
    sector[3] = 0xBA;

    const size_t pesOff     = 14;
    const size_t ps1Off     = pesOff + 9;
    const size_t ps1HdrLen  = 4U + extra.size();
    const size_t maxPayload = (ps1Off + ps1HdrLen < kDvdBlockSize) ? (kDvdBlockSize - ps1Off - ps1HdrLen) : 0U;
    const size_t copyLen    = std::min(payload.size(), maxPayload);
    const size_t pesPayload = 3U + ps1HdrLen + copyLen;

    sector[pesOff + 0] = 0x00;
    sector[pesOff + 1] = 0x00;
    sector[pesOff + 2] = 0x01;
    sector[pesOff + 3] = 0xBD;
    writeBe16(sector, pesOff + 4, static_cast<uint16_t>(pesPayload));
    sector[pesOff + 6] = 0x80;
    sector[pesOff + 8] = 0x00;

    sector[ps1Off + 0] = subStreamId;
    sector[ps1Off + 3] = static_cast<uint8_t>(extra.size());
    if(!extra.empty()) {
        std::memcpy(sector.data() + ps1Off + 4, extra.data(), extra.size());
    }
    if(copyLen > 0U) {
        std::memcpy(sector.data() + ps1Off + ps1HdrLen, payload.data(), copyLen);
    }
    return sector;
}

inline std::vector<uint8_t> makePs1PcmSector(PcmSectorFormat fmt, std::span<const uint8_t> payload)
{
    std::array<uint8_t, 9> extra{};
    extra[3] = static_cast<uint8_t>((static_cast<uint32_t>(fmt.g1BitsCode) << 4U) | (fmt.g2BitsCode & 0x0FU));
    extra[4] = static_cast<uint8_t>((static_cast<uint32_t>(fmt.g1RateCode) << 4U) | (fmt.g2RateCode & 0x0FU));
    extra[6] = fmt.chAssign;
    return makePs1Sector(0xA0U, extra, payload);
}

inline std::vector<uint8_t> makePs1MlpSector(std::span<const uint8_t> payload)
{
    const std::array<uint8_t, 5> extra{};
    return makePs1Sector(0xA1U, extra, payload);
}

struct SimpleTrackSpec
{
    uint8_t dm{0xFF};
    uint32_t pts{900000};
    uint32_t first{0};
    uint32_t last{0};
};

inline std::vector<uint8_t> makeSimpleAmgi(uint8_t audioTitlesets)
{
    std::vector<uint8_t> buf(kDvdBlockSize, 0);
    std::memcpy(buf.data(), "DVDAUDIO-AMG", 12);
    buf[0x3F] = audioTitlesets;
    return buf;
}

inline std::vector<uint8_t> makeSimpleAtsi(uint32_t aobLastSector, const std::vector<SimpleTrackSpec>& tracks)
{
    std::vector<uint8_t> buf(size_t{2} * kDvdBlockSize, 0);
    std::memcpy(buf.data(), "DVDAUDIO-ATS", 12);
    writeBe32(buf, 0x00C, aobLastSector + 4U);
    writeBe32(buf, 0x01C, 1U); // 2 * (1 + 1) = 4
    writeBe32(buf, 0x0C0, 0U); // audio titleset

    // Downmix matrix 0 at +0x180: unity L<-ch0, R<-ch1, muted others
    std::memset(buf.data() + 0x180, 0xFF, static_cast<size_t>(kDownmixMatrices) * 18U);
    buf[0x180 + 0] = 0x00;
    buf[0x180 + 1] = 0x00;
    buf[0x180 + 2] = 0x00;
    buf[0x180 + 5] = 0x00;

    const size_t pgcit      = 0x0800;
    const uint32_t titleOff = 16;
    const auto spTableOff   = static_cast<uint16_t>(16U + (tracks.size() * 20U));
    const size_t endOff     = titleOff + spTableOff + (tracks.size() * 12U);
    writeBe16(buf, pgcit + 0, 1);
    writeBe32(buf, pgcit + 4, static_cast<uint32_t>(endOff - 1U));
    buf[pgcit + 8] = 1;
    writeBe32(buf, pgcit + 12, titleOff);

    const size_t tBase = pgcit + titleOff;
    buf[tBase + 2]     = static_cast<uint8_t>(tracks.size());
    buf[tBase + 3]     = static_cast<uint8_t>(tracks.size());
    writeBe16(buf, tBase + 12, spTableOff);

    for(size_t i = 0; i < tracks.size(); ++i) {
        const size_t tsOff = tBase + 16U + (i * 20U);
        buf[tsOff + 1]     = tracks[i].dm;
        buf[tsOff + 4]     = static_cast<uint8_t>(i + 1U);
        writeBe32(buf, tsOff + 10, tracks[i].pts);

        const size_t spOff = tBase + spTableOff + (i * 12U);
        writeBe32(buf, spOff + 4, tracks[i].first);
        writeBe32(buf, spOff + 8, tracks[i].last);
    }
    return buf;
}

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

} // namespace dvda::test
