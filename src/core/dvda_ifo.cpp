#include "core/dvda_ifo.h"

#include "core/endian.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <limits>
#include <optional>

namespace dvda {

namespace {

constexpr size_t kAmgiMinSize          = 0x0040;
constexpr size_t kAtsiHeaderSize       = 0x0800;
constexpr size_t kMaxIfoReadSize       = 16ULL * 1024ULL * 1024ULL;
constexpr size_t kDownmixTableOffset   = 0x0180;
constexpr size_t kDownmixEntrySize     = 18;
constexpr size_t kAudioPgcitHeaderSize = 8;
constexpr size_t kAtsTitleIdxSize      = 8;
constexpr size_t kAtsTitleHeaderSize   = 16;
constexpr size_t kAtsTrackTsSize       = 20;
constexpr size_t kAtsTrackSectorSize   = 12;

std::optional<std::vector<uint8_t>> readWholeStream(RandomAccessStream& stream, size_t maxBytes)
{
    const uint64_t sz = stream.size();
    if(sz == 0U || sz > maxBytes) {
        return std::nullopt;
    }
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    if(stream.readExactAt(0, buf) != buf.size()) {
        return std::nullopt;
    }
    return buf;
}

struct TitleIndexEntry
{
    uint8_t titleNr{0};
    size_t tableOffset{0};
};

std::optional<IfoTitle> parseSingleTitle(std::span<const uint8_t> pgcitSlice, TitleIndexEntry entry)
{
    const size_t titleTableOffset = entry.tableOffset;
    if(!hasBytes(pgcitSlice, titleTableOffset, kAtsTitleHeaderSize)) {
        return std::nullopt;
    }

    IfoTitle title;
    title.titleNumber = entry.titleNr;
    title.trackCount  = pgcitSlice[titleTableOffset + 2];
    title.indexCount  = pgcitSlice[titleTableOffset + 3];
    title.lengthPts   = readBe32(pgcitSlice, titleTableOffset + 4).value();

    const uint16_t sectorRelOff = readBe16(pgcitSlice, titleTableOffset + 12).value();
    const size_t tsBase         = titleTableOffset + kAtsTitleHeaderSize;
    const size_t sectorBase     = titleTableOffset + static_cast<size_t>(sectorRelOff);

    title.tracks.reserve(title.trackCount);
    for(uint8_t j = 0; j < title.trackCount; ++j) {
        const size_t off = tsBase + (static_cast<size_t>(j) * kAtsTrackTsSize);
        if(!hasBytes(pgcitSlice, off, kAtsTrackTsSize)) {
            return std::nullopt;
        }
        IfoTrack tr;
        tr.trackNumber     = static_cast<uint8_t>(j + 1U);
        tr.trackType       = pgcitSlice[off + 0];
        const uint8_t rawD = pgcitSlice[off + 1];
        tr.downmixMatrix   = (rawD < kDownmixMatrices) ? static_cast<int8_t>(rawD) : static_cast<int8_t>(-1);
        tr.startIndex      = pgcitSlice[off + 4];
        tr.firstPts        = readBe32(pgcitSlice, off + 6).value();
        tr.lengthPts       = readBe32(pgcitSlice, off + 10).value();
        title.tracks.push_back(std::move(tr));
    }

    for(uint8_t j = 0; j < title.indexCount; ++j) {
        const size_t off = sectorBase + (static_cast<size_t>(j) * kAtsTrackSectorSize);
        if(!hasBytes(pgcitSlice, off, kAtsTrackSectorSize)) {
            return std::nullopt;
        }
        const uint32_t first = readBe32(pgcitSlice, off + 4).value();
        const uint32_t last  = readBe32(pgcitSlice, off + 8).value();
        const uint32_t sp    = static_cast<uint32_t>(j) + 1U;

        for(size_t k = 0; k < title.tracks.size(); ++k) {
            const uint32_t currIdx = title.tracks[k].startIndex;
            const uint32_t nextIdx = (k + 1U < title.tracks.size()) ? title.tracks[k + 1U].startIndex : 0U;
            if(sp >= currIdx && (nextIdx == 0U || sp < nextIdx)) {
                title.tracks[k].sectorPointers.push_back(SectorPointer{.index = sp, .first = first, .last = last});
            }
        }
    }

    return title;
}

} // namespace

uint32_t IfoTrack::firstBlock() const noexcept
{
    if(sectorPointers.empty()) {
        return 0U;
    }
    uint32_t best = sectorPointers.front().first;
    for(size_t i = 1; i < sectorPointers.size(); ++i) {
        best = std::min(best, sectorPointers[i].first);
    }
    return best;
}

uint32_t IfoTrack::lastBlock() const noexcept
{
    if(sectorPointers.empty()) {
        return 0U;
    }
    uint32_t best = sectorPointers.front().last;
    for(size_t i = 1; i < sectorPointers.size(); ++i) {
        best = std::max(best, sectorPointers[i].last);
    }
    return best;
}

bool DvdaTitleset::open(const DvdaFileSystem& fs, uint8_t titlesetNumber)
{
    m_isOpen         = false;
    m_isAudio        = false;
    m_titlesetNumber = titlesetNumber;
    m_aobsLastSector = 0;
    m_titles.clear();
    for(auto& slot : m_aobs) {
        slot = AobSlot{};
    }

    std::array<char, 32> ifoName{};
    std::array<char, 32> bupName{};
    std::snprintf(ifoName.data(), ifoName.size(), "ATS_%02u_0.IFO", static_cast<unsigned>(titlesetNumber));
    std::snprintf(bupName.data(), bupName.size(), "ATS_%02u_0.BUP", static_cast<unsigned>(titlesetNumber));

    for(const char* candidate : {ifoName.data(), bupName.data()}) {
        auto stream = fs.openFile(candidate);
        if(!stream) {
            continue;
        }
        const auto bytes = readWholeStream(*stream, kMaxIfoReadSize);
        if(!bytes) {
            continue;
        }
        if(parseAtsi(*bytes, fs)) {
            m_isOpen = true;
            return true;
        }
    }
    return false;
}

void DvdaTitleset::mapAobs(const DvdaFileSystem& fs)
{
    uint64_t aobOffset = 0;
    std::array<char, 32> aobName{};
    for(uint8_t i = 0; i < kMaxAobsPerTitleset; ++i) {
        std::snprintf(aobName.data(), aobName.size(), "ATS_%02u_%01u.AOB", static_cast<unsigned>(m_titlesetNumber),
                      i + 1U);
        auto& slot      = m_aobs[i];
        slot.fileName   = aobName.data();
        slot.blockFirst = aobOffset;
        slot.stream     = fs.openFile(slot.fileName);
        if(slot.stream) {
            const uint64_t aobSize = slot.stream->size();
            if(aobSize > 0U) {
                slot.blockCount = (aobSize + kDvdBlockSize - 1ULL) / kDvdBlockSize;
            }
            else {
                // Guard 0-byte AOB against unsigned underflow
                slot.stream.reset();
                slot.blockCount = 0;
            }
        }
        else {
            slot.blockCount = kMissingAobVirtualBlocks;
        }
        aobOffset += slot.blockCount;
    }
}

bool DvdaTitleset::parsePgcit(std::span<const uint8_t> pgcitBuf)
{
    if(pgcitBuf.size() < kAudioPgcitHeaderSize) {
        return false;
    }
    const uint16_t nrOfTitles = readBe16(pgcitBuf, 0).value();
    const uint32_t lastByte   = readBe32(pgcitBuf, 4).value();
    const uint64_t endLimit   = (lastByte == std::numeric_limits<uint32_t>::max())
                                  ? static_cast<uint64_t>(pgcitBuf.size())
                                  : std::min<uint64_t>(pgcitBuf.size(), static_cast<uint64_t>(lastByte) + 1ULL);
    const auto pgcitSlice     = pgcitBuf.first(static_cast<size_t>(endLimit));

    std::vector<IfoTitle> parsedTitles;
    parsedTitles.reserve(nrOfTitles);

    for(uint16_t i = 0; i < nrOfTitles; ++i) {
        const size_t idxOff = kAudioPgcitHeaderSize + (static_cast<size_t>(i) * kAtsTitleIdxSize);
        if(!hasBytes(pgcitSlice, idxOff, kAtsTitleIdxSize)) {
            return false;
        }
        const uint8_t titleNr      = pgcitSlice[idxOff];
        const uint32_t tableOffset = readBe32(pgcitSlice, idxOff + 4).value();
        auto parsed                = parseSingleTitle(
            pgcitSlice, TitleIndexEntry{.titleNr = titleNr, .tableOffset = static_cast<size_t>(tableOffset)});
        if(!parsed) {
            return false;
        }
        parsedTitles.push_back(std::move(*parsed));
    }

    m_titles = std::move(parsedTitles);
    return true;
}

bool DvdaTitleset::parseAtsi(std::span<const uint8_t> data, const DvdaFileSystem& fs)
{
    if(data.size() < kAtsiHeaderSize || !matchesAscii(data, 0, "DVDAUDIO-ATS")) {
        return false;
    }

    const uint32_t atsLastSector  = readBe32(data, 0x00C).value();
    const uint32_t atsiLastSector = readBe32(data, 0x01C).value();
    const uint32_t atsmVobs       = readBe32(data, 0x0C0).value();

    m_isAudio                     = (atsmVobs == 0U);
    const uint64_t headerOverhead = 2ULL * (static_cast<uint64_t>(atsiLastSector) + 1ULL);
    m_aobsLastSector = (atsLastSector >= headerOverhead) ? static_cast<uint32_t>(atsLastSector - headerOverhead) : 0U;

    for(size_t m = 0; m < kDownmixMatrices; ++m) {
        const size_t base    = kDownmixTableOffset + (m * kDownmixEntrySize);
        const uint8_t phaseL = data[base + 0];
        const uint8_t phaseR = data[base + 1];
        for(size_t ch = 0; ch < kDownmixChannels; ++ch) {
            const bool invL     = ((static_cast<uint32_t>(phaseL) >> (kDownmixChannels - 1U - ch)) & 1U) != 0U;
            const bool invR     = ((static_cast<uint32_t>(phaseR) >> (kDownmixChannels - 1U - ch)) & 1U) != 0U;
            const uint8_t coefL = data[base + 2 + (2 * ch)];
            const uint8_t coefR = data[base + 2 + (2 * ch) + 1];

            m_downmixMatrices[m].coef[ch][0] = DownmixMatrix::dbToLinear(coefL, invL);
            m_downmixMatrices[m].coef[ch][1] = DownmixMatrix::dbToLinear(coefR, invR);
        }
    }

    if(!parsePgcit(data.subspan(kAtsiHeaderSize))) {
        return false;
    }

    mapAobs(fs);
    return true;
}

size_t DvdaTitleset::readBlocks(BlockReadRequest req, std::span<uint8_t> outBuf, const BlockDecryptor* decryptor)
{
    if(!m_isOpen || req.blockCount == 0U) {
        return 0;
    }
    const size_t maxBlocks = outBuf.size() / kDvdBlockSize;
    const size_t target    = std::min(req.blockCount, maxBlocks);
    if(target == 0U) {
        return 0;
    }

    uint64_t curBlock = req.startBlock;
    size_t blocksRead = 0;

    while(blocksRead < target) {
        const AobSlot* activeSlot = nullptr;
        for(const auto& slot : m_aobs) {
            if(slot.blockCount > 0U && curBlock >= slot.blockFirst && curBlock < slot.blockFirst + slot.blockCount) {
                activeSlot = &slot;
                break;
            }
        }
        if(!activeSlot || !activeSlot->stream) {
            break;
        }

        const uint64_t blocksAvailInSlot = (activeSlot->blockFirst + activeSlot->blockCount) - curBlock;
        const auto toReadBlocks   = static_cast<size_t>(std::min<uint64_t>(target - blocksRead, blocksAvailInSlot));
        const uint64_t byteOffset = (curBlock - activeSlot->blockFirst) * kDvdBlockSize;
        const size_t byteLen      = toReadBlocks * kDvdBlockSize;

        const auto destSlice  = outBuf.subspan(blocksRead * kDvdBlockSize, byteLen);
        const size_t gotBytes = activeSlot->stream->readExactAt(byteOffset, destSlice);
        const size_t gotBlks  = gotBytes / kDvdBlockSize;

        blocksRead += gotBlks;
        curBlock += gotBlks;

        if(gotBlks < toReadBlocks) {
            break;
        }
    }

    if(blocksRead > 0U && decryptor && decryptor->isActive()
       && !decryptor->decryptBlocks(outBuf.first(blocksRead * kDvdBlockSize), true)) {
        return 0;
    }

    return blocksRead;
}

bool DvdaZone::open(const DvdaFileSystem& fs)
{
    close();

    std::optional<std::vector<uint8_t>> amgiData;
    for(const char* candidate : {"AUDIO_TS.IFO", "AUDIO_TS.BUP"}) {
        auto stream = fs.openFile(candidate);
        if(!stream) {
            continue;
        }
        auto bytes = readWholeStream(*stream, kMaxIfoReadSize);
        if(bytes && bytes->size() >= kAmgiMinSize && matchesAscii(*bytes, 0, "DVDAUDIO-AMG")) {
            amgiData = std::move(bytes);
            break;
        }
    }

    if(!amgiData) {
        return false;
    }

    m_videoTitlesetCount = static_cast<uint8_t>(std::min<uint32_t>((*amgiData)[0x3E], kMaxAudioTitlesets));
    m_audioTitlesetCount = static_cast<uint8_t>(std::min<uint32_t>((*amgiData)[0x3F], kMaxAudioTitlesets));

    for(uint8_t ts = 1; ts <= m_audioTitlesetCount; ++ts) {
        DvdaTitleset titleset;
        if(titleset.open(fs, ts)) {
            m_titlesets.push_back(std::move(titleset));
        }
    }

    m_isOpen = true;
    return true;
}

void DvdaZone::close()
{
    m_titlesets.clear();
    m_isOpen             = false;
    m_audioTitlesetCount = 0;
    m_videoTitlesetCount = 0;
}

DvdaTitleset* DvdaZone::findTitlesetByNumber(uint8_t titlesetNumber) noexcept
{
    for(auto& ts : m_titlesets) {
        if(ts.titlesetNumber() == titlesetNumber) {
            return &ts;
        }
    }
    return nullptr;
}

const DvdaTitleset* DvdaZone::findTitlesetByNumber(uint8_t titlesetNumber) const noexcept
{
    for(const auto& ts : m_titlesets) {
        if(ts.titlesetNumber() == titlesetNumber) {
            return &ts;
        }
    }
    return nullptr;
}

size_t DvdaZone::readBlocks(size_t titlesetIndex, BlockReadRequest req, std::span<uint8_t> outBuf,
                            const BlockDecryptor* decryptor)
{
    if(titlesetIndex >= m_titlesets.size()) {
        return 0;
    }
    return m_titlesets[titlesetIndex].readBlocks(req, outBuf, decryptor);
}

} // namespace dvda
