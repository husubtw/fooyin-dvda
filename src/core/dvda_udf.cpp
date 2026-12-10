#include "core/dvda_udf.h"

#include "core/endian.h"

#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstdio>
#include <limits>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

extern "C"
{
#include <dvdread/dvd_reader.h>
#include <dvdread/dvd_udf.h>
}

namespace dvda {

namespace {

std::mutex& dvdReadGlobalMutex()
{
    static std::mutex mutex;
    return mutex;
}

void silentDvdLogger(void* /*priv*/, dvd_logger_level_t /*level*/, const char* /*fmt*/, va_list /*args*/) { }

int streamSeekCallback(void* pStream, uint64_t pos)
{
    auto* stream = static_cast<RandomAccessStream*>(pStream);
    if(!stream) {
        return -1;
    }
    return stream->seek(pos) ? 0 : -1;
}

int streamReadCallback(void* pStream, void* buffer, int toRead) // NOLINT(bugprone-easily-swappable-parameters)
{
    auto* stream = static_cast<RandomAccessStream*>(pStream);
    if(!stream || !buffer || toRead < 0) {
        return -1;
    }
    if(toRead == 0) {
        return 0;
    }
    const size_t got = stream->read(std::span<uint8_t>(static_cast<uint8_t*>(buffer), static_cast<size_t>(toRead)));
    return static_cast<int>(got);
}

struct DvdReaderDeleter
{
    void operator()(dvd_reader_t* reader) const noexcept
    {
        if(reader) {
            DVDClose(reader);
        }
    }
};

using ScopedDvdReader = std::unique_ptr<dvd_reader_t, DvdReaderDeleter>;

std::optional<UdfFileEntry> findValidatedFile(dvd_reader_t* reader, const char* path, uint64_t isoSize)
{
    uint32_t size      = 0;
    const uint32_t lba = UDFFindFile(reader, path, &size);
    if(lba == 0U || lba == std::numeric_limits<uint32_t>::max() || size == 0U) {
        return std::nullopt;
    }
    const uint64_t byteOffset = static_cast<uint64_t>(lba) * kDvdBlockSize;
    if(byteOffset > isoSize || size > isoSize - byteOffset) {
        return std::nullopt;
    }
    return UdfFileEntry{.lba = lba, .size = size};
}

std::string normalizeUdfKey(std::string_view relativePath)
{
    std::string upper = toUpperAscii(relativePath);
    std::ranges::replace(upper, '\\', '/');
    while(!upper.empty() && upper.front() == '/') {
        upper.erase(upper.begin());
    }
    if(upper.starts_with("AUDIO_TS/") || upper.starts_with("DVD_RTAV/")) {
        return "/" + upper;
    }
    return "/AUDIO_TS/" + upper;
}

std::optional<uint8_t> readAudioTitlesetCount(RandomAccessStream& isoStream, const UdfFileEntry& amgiEntry)
{
    if(amgiEntry.size < 0x40U) {
        return std::nullopt;
    }
    const uint64_t savedPos = isoStream.tell();
    std::array<uint8_t, 0x40> hdr{};
    const size_t got = isoStream.readExactAt(amgiEntry.byteOffset(), hdr);
    isoStream.seek(savedPos);
    if(got != hdr.size() || !matchesAscii(hdr, 0, "DVDAUDIO-AMG")) {
        return std::nullopt;
    }
    return static_cast<uint8_t>(std::min<uint32_t>(hdr[0x3F], kMaxAudioTitlesets));
}

void indexFile(dvd_reader_t* reader, uint64_t isoSize, const char* path,
               std::unordered_map<std::string, UdfFileEntry>& entries)
{
    if(const auto entry = findValidatedFile(reader, path, isoSize)) {
        entries.emplace(normalizeUdfKey(path), *entry);
    }
}

void indexTitlesetFiles(dvd_reader_t* reader, uint8_t numTitlesets,
                        std::unordered_map<std::string, UdfFileEntry>& entries, uint64_t isoSize)
{
    std::array<char, 64> pathBuf{};
    for(uint8_t ts = 1; ts <= numTitlesets; ++ts) {
        std::snprintf(pathBuf.data(), pathBuf.size(), "/AUDIO_TS/ATS_%02u_0.IFO", static_cast<unsigned>(ts));
        indexFile(reader, isoSize, pathBuf.data(), entries);

        std::snprintf(pathBuf.data(), pathBuf.size(), "/AUDIO_TS/ATS_%02u_0.BUP", static_cast<unsigned>(ts));
        indexFile(reader, isoSize, pathBuf.data(), entries);

        for(uint8_t aob = 1; aob <= kMaxAobsPerTitleset; ++aob) {
            std::snprintf(pathBuf.data(), pathBuf.size(), "/AUDIO_TS/ATS_%02u_%01u.AOB", static_cast<unsigned>(ts),
                          static_cast<unsigned>(aob));
            indexFile(reader, isoSize, pathBuf.data(), entries);
        }
    }
}

constexpr uint16_t kTagPrimaryVolumeDesc     = 1U;
constexpr uint16_t kTagAnchorVolumeDescPtr   = 2U;
constexpr uint16_t kTagPartitionDesc         = 5U;
constexpr uint16_t kTagLogicalVolumeDesc     = 6U;
constexpr uint16_t kTagTerminatingDesc       = 8U;
constexpr uint16_t kTagFileSetDesc           = 256U;
constexpr uint16_t kTagFileIdentifierDesc    = 257U;
constexpr uint16_t kTagFileEntry             = 261U;
constexpr uint16_t kTagExtendedFileEntry     = 266U;
constexpr uint8_t kUdfFileTypeDirectory      = 4U;
constexpr uint8_t kUdfFidDeletedBit          = 0x04U;
constexpr uint32_t kUdfAdLengthMask          = 0x3FFFFFFFU;
constexpr uint32_t kMaxVdsScanSectors        = 256U;
constexpr uint32_t kMaxDescriptorScanSectors = 64U;
constexpr uint32_t kMaxDirectoryBytes        = 4U * 1024U * 1024U;
constexpr size_t kMaxPartitions              = 16U;

struct UdfExtentAd
{
    uint32_t length{0};
    uint32_t location{0};
};

struct UdfAd
{
    uint32_t location{0};
    uint32_t length{0};
    uint16_t partition{0};
};

struct UdfPartition
{
    uint16_t number{0};
    uint32_t start{0};
    uint32_t length{0};
    uint32_t fsdLocation{0};
    uint32_t fsdLength{0};
};

struct UdfFileEntryData
{
    uint8_t fileType{0};
    UdfAd dataAd;
    std::vector<uint8_t> inlineData;
    bool hasInlineData{false};
};

using UdfDirMap = std::unordered_map<std::string, UdfAd>;

bool readUdfSector(RandomAccessStream& stream, uint64_t lba, std::span<uint8_t, kDvdBlockSize> out)
{
    const uint64_t totalSectors = stream.size() / kDvdBlockSize;
    if(lba >= totalSectors) {
        return false;
    }
    return stream.readExactAt(lba * kDvdBlockSize, out) == out.size();
}

std::optional<UdfAd> parseLongAd(std::span<const uint8_t> buf, size_t offset)
{
    const auto lenWord = readLe32(buf, offset);
    const auto loc     = readLe32(buf, offset + 4U);
    const auto part    = readLe16(buf, offset + 8U);
    if(!lenWord || !loc || !part) {
        return std::nullopt;
    }
    return UdfAd{.location = *loc, .length = (*lenWord) & kUdfAdLengthMask, .partition = *part};
}

std::string decodeOstaCs0(std::span<const uint8_t> raw)
{
    if(raw.size() <= 1U) {
        return {};
    }
    const uint8_t compId = raw[0];
    std::string out;
    if(compId == 8U) {
        out.reserve(raw.size() - 1U);
        for(size_t i = 1U; i < raw.size(); ++i) {
            out.push_back(static_cast<char>(raw[i]));
        }
        return out;
    }
    if(compId == 16U) {
        out.reserve(raw.size() / 2U);
        for(size_t i = 1U; (i + 1U) < raw.size(); i += 2U) {
            const uint32_t cp = (static_cast<uint32_t>(raw[i]) << 8U) | static_cast<uint32_t>(raw[i + 1U]);
            if(cp <= 0x7FU) {
                out.push_back(static_cast<char>(cp));
            }
            else if(cp <= 0x7FFU) {
                out.push_back(static_cast<char>(0xC0U | ((cp >> 6U) & 0x1FU)));
                out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
            }
            else {
                out.push_back(static_cast<char>(0xE0U | ((cp >> 12U) & 0x0FU)));
                out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
                out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
            }
        }
        return out;
    }
    return {};
}

bool findAvdp(RandomAccessStream& stream, UdfExtentAd& mvds, UdfExtentAd& rvds)
{
    const uint64_t totalSectors = stream.size() / kDvdBlockSize;
    std::array<uint64_t, 3> candidates{256ULL, 0ULL, 0ULL};
    size_t count = 1U;
    if(totalSectors > 257ULL) {
        candidates[count++] = totalSectors - 257ULL;
    }
    if(totalSectors > 0ULL) {
        candidates[count++] = totalSectors - 1ULL;
    }

    std::array<uint8_t, kDvdBlockSize> sec{};
    for(size_t i = 0; i < count; ++i) {
        if(!readUdfSector(stream, candidates[i], sec)) {
            continue;
        }
        if(readLe16(sec, 0U) != kTagAnchorVolumeDescPtr) {
            continue;
        }
        const auto mLen = readLe32(sec, 16U);
        const auto mLoc = readLe32(sec, 20U);
        const auto rLen = readLe32(sec, 24U);
        const auto rLoc = readLe32(sec, 28U);
        if(mLen && mLoc && rLen && rLoc) {
            mvds = UdfExtentAd{.length = *mLen, .location = *mLoc};
            rvds = UdfExtentAd{.length = *rLen, .location = *rLoc};
            return true;
        }
    }
    return false;
}

bool scanVdsSequence(RandomAccessStream& stream, UdfExtentAd extent, UdfPartition& outPart, std::string& outVolId)
{
    if(extent.length < kDvdBlockSize) {
        return false;
    }
    const uint32_t maxBlocks
        = std::min<uint32_t>((extent.length + kDvdBlockSize - 1U) / kDvdBlockSize, kMaxVdsScanSectors);

    std::vector<UdfPartition> parts;
    std::optional<UdfAd> fsdAd;
    std::string volId;
    bool blockSizeValid = false;
    std::array<uint8_t, kDvdBlockSize> sec{};

    for(uint32_t i = 0; i < maxBlocks; ++i) {
        if(!readUdfSector(stream, static_cast<uint64_t>(extent.location) + i, sec)) {
            break;
        }
        const auto tag = readLe16(sec, 0U);
        if(!tag || *tag == kTagTerminatingDesc) {
            break;
        }
        if(*tag == kTagPrimaryVolumeDesc && volId.empty()) {
            const uint8_t dlen = std::min<uint8_t>(sec[24U + 31U], 31U);
            if(dlen > 0U) {
                volId = decodeOstaCs0(std::span<const uint8_t>(sec).subspan(24U, dlen));
            }
        }
        else if(*tag == kTagPartitionDesc && parts.size() < kMaxPartitions) {
            const auto num = readLe16(sec, 22U);
            const auto st  = readLe32(sec, 188U);
            const auto len = readLe32(sec, 192U);
            if(num && st && len) {
                parts.push_back(UdfPartition{.number = *num, .start = *st, .length = *len});
            }
        }
        else if(*tag == kTagLogicalVolumeDesc && !fsdAd) {
            if(readLe32(sec, 212U) == kDvdBlockSize) {
                blockSizeValid = true;
                fsdAd          = parseLongAd(sec, 248U);
            }
        }
    }

    if(!blockSizeValid || !fsdAd) {
        return false;
    }
    for(const auto& p : parts) {
        if(p.number == fsdAd->partition) {
            outPart             = p;
            outPart.fsdLocation = fsdAd->location;
            outPart.fsdLength   = fsdAd->length;
            outVolId            = std::move(volId);
            return true;
        }
    }
    return false;
}

std::optional<UdfAd> findRootIcb(RandomAccessStream& stream, const UdfPartition& part)
{
    const uint32_t maxBlocks = std::min<uint32_t>(std::max<uint32_t>(part.length, 1U), kMaxDescriptorScanSectors);
    std::array<uint8_t, kDvdBlockSize> sec{};
    for(uint32_t i = 0; i < maxBlocks; ++i) {
        const uint64_t lba = static_cast<uint64_t>(part.start) + part.fsdLocation + i;
        if(!readUdfSector(stream, lba, sec)) {
            return std::nullopt;
        }
        const auto tag = readLe16(sec, 0U);
        if(!tag || *tag == kTagTerminatingDesc) {
            return std::nullopt;
        }
        if(*tag == kTagFileSetDesc) {
            const auto rootIcb = parseLongAd(sec, 400U);
            if(rootIcb && rootIcb->partition == part.number) {
                return rootIcb;
            }
            return std::nullopt;
        }
    }
    return std::nullopt;
}

struct UdfAdParseSpec
{
    uint8_t adType{0};
    uint16_t partNum{0};
};

void parseFileEntryAds(std::span<const uint8_t> adSpan, UdfAdParseSpec spec, UdfFileEntryData& out)
{
    if(spec.adType == 0U) {
        for(size_t p = 0; (p + 8U) <= adSpan.size(); p += 8U) {
            const auto len = readLe32(adSpan, p);
            const auto loc = readLe32(adSpan, p + 4U);
            if(len && loc && *loc != 0U && out.dataAd.location == 0U) {
                out.dataAd = UdfAd{.location = *loc, .length = (*len) & kUdfAdLengthMask, .partition = spec.partNum};
            }
        }
        return;
    }
    if(spec.adType == 1U) {
        for(size_t p = 0; (p + 16U) <= adSpan.size(); p += 16U) {
            if(const auto ad = parseLongAd(adSpan, p); ad && ad->location != 0U && out.dataAd.location == 0U) {
                out.dataAd = *ad;
            }
        }
        return;
    }
    if(spec.adType == 2U) {
        for(size_t p = 0; (p + 20U) <= adSpan.size(); p += 20U) {
            const auto len  = readLe32(adSpan, p);
            const auto loc  = readLe32(adSpan, p + 12U);
            const auto pnum = readLe16(adSpan, p + 16U);
            if(len && loc && pnum && *loc != 0U && out.dataAd.location == 0U) {
                out.dataAd = UdfAd{.location = *loc, .length = (*len) & kUdfAdLengthMask, .partition = *pnum};
            }
        }
        return;
    }
    if(spec.adType == 3U) {
        if(out.fileType == kUdfFileTypeDirectory && adSpan.size() >= 38U
           && readLe16(adSpan, 0U) == kTagFileIdentifierDesc) {
            out.hasInlineData = true;
            out.inlineData.assign(adSpan.begin(), adSpan.end());
            return;
        }
        if(adSpan.size() == 8U) {
            parseFileEntryAds(adSpan, {.adType = 0U, .partNum = spec.partNum}, out);
        }
        else if(adSpan.size() == 16U) {
            parseFileEntryAds(adSpan, {.adType = 1U, .partNum = spec.partNum}, out);
        }
        else if(adSpan.size() == 20U) {
            parseFileEntryAds(adSpan, {.adType = 2U, .partNum = spec.partNum}, out);
        }
    }
}

std::optional<UdfFileEntryData> mapUdfIcb(RandomAccessStream& stream, const UdfPartition& part, const UdfAd& icb)
{
    if(icb.partition != part.number) {
        return std::nullopt;
    }
    const uint32_t blocks    = std::max<uint32_t>(1U, (icb.length + kDvdBlockSize - 1U) / kDvdBlockSize);
    const uint32_t maxBlocks = std::min<uint32_t>(blocks, kMaxDescriptorScanSectors);
    std::array<uint8_t, kDvdBlockSize> sec{};

    for(uint32_t i = 0; i < maxBlocks; ++i) {
        const uint64_t lba = static_cast<uint64_t>(part.start) + icb.location + i;
        if(!readUdfSector(stream, lba, sec)) {
            return std::nullopt;
        }
        const auto tag = readLe16(sec, 0U);
        if(!tag || (*tag != kTagFileEntry && *tag != kTagExtendedFileEntry)) {
            continue;
        }

        const bool isExt    = (*tag == kTagExtendedFileEntry);
        const size_t eaOff  = isExt ? 208U : 168U;
        const size_t adOff  = isExt ? 212U : 172U;
        const size_t adBase = isExt ? 216U : 176U;
        const auto flags    = readLe16(sec, 16U + 18U);
        const auto lEa      = readLe32(sec, eaOff);
        const auto lAd      = readLe32(sec, adOff);
        if(!flags || !lEa || !lAd) {
            return std::nullopt;
        }

        const uint64_t adStart = static_cast<uint64_t>(adBase) + *lEa;
        const uint64_t adEnd   = adStart + *lAd;
        if(adEnd > kDvdBlockSize) {
            return std::nullopt;
        }

        UdfFileEntryData res;
        res.fileType         = sec[16U + 11U];
        res.dataAd.partition = part.number;
        const auto adSpan
            = std::span<const uint8_t>(sec).subspan(static_cast<size_t>(adStart), static_cast<size_t>(*lAd));
        parseFileEntryAds(adSpan, {.adType = static_cast<uint8_t>((*flags) & 0x0007U), .partNum = part.number}, res);
        return res;
    }
    return std::nullopt;
}

std::optional<UdfDirMap> readUdfDirectory(RandomAccessStream& stream, const UdfPartition& part,
                                          const UdfFileEntryData& dirFe)
{
    if(dirFe.fileType != kUdfFileTypeDirectory) {
        return std::nullopt;
    }

    std::vector<uint8_t> dirBuf;
    if(dirFe.hasInlineData) {
        dirBuf = dirFe.inlineData;
    }
    else {
        if(dirFe.dataAd.partition != part.number || dirFe.dataAd.length == 0U
           || dirFe.dataAd.length > kMaxDirectoryBytes) {
            return std::nullopt;
        }
        const uint64_t absLba  = static_cast<uint64_t>(part.start) + dirFe.dataAd.location;
        const uint64_t byteOff = absLba * kDvdBlockSize;
        if(byteOff > stream.size() || dirFe.dataAd.length > stream.size() - byteOff) {
            return std::nullopt;
        }
        dirBuf.resize(dirFe.dataAd.length);
        if(stream.readExactAt(byteOff, dirBuf) != dirBuf.size()) {
            return std::nullopt;
        }
    }

    UdfDirMap entries;
    size_t pos = 0;
    while((pos + 38U) <= dirBuf.size()) {
        if(readLe16(dirBuf, pos) != kTagFileIdentifierDesc) {
            break;
        }
        const uint8_t chars = dirBuf[pos + 18U];
        const uint8_t lfi   = dirBuf[pos + 19U];
        const auto entryIcb = parseLongAd(dirBuf, pos + 20U);
        const auto liu      = readLe16(dirBuf, pos + 36U);
        if(!entryIcb || !liu) {
            break;
        }
        const size_t nameOff = pos + 38U + static_cast<size_t>(*liu);
        const size_t step    = 4U * ((38U + static_cast<size_t>(lfi) + static_cast<size_t>(*liu) + 3U) / 4U);
        if(nameOff > dirBuf.size() || static_cast<size_t>(lfi) > dirBuf.size() - nameOff || step < 38U) {
            break;
        }
        if((chars & kUdfFidDeletedBit) == 0U && lfi > 0U) {
            const std::string name = decodeOstaCs0(std::span<const uint8_t>(dirBuf).subspan(nameOff, lfi));
            if(!name.empty()) {
                entries.emplace(toUpperAscii(name), *entryIcb);
            }
        }
        if(step > dirBuf.size() - pos) {
            break;
        }
        pos += step;
    }
    return entries;
}

struct BuiltinFileTarget
{
    std::string_view keyPrefix;
    std::string_view fileName;
};

void indexBuiltinFile(RandomAccessStream& stream, const UdfPartition& part, const UdfDirMap& dirMap,
                      BuiltinFileTarget target, std::unordered_map<std::string, UdfFileEntry>& entries)
{
    const auto it = dirMap.find(toUpperAscii(target.fileName));
    if(it == dirMap.end()) {
        return;
    }
    const auto fe = mapUdfIcb(stream, part, it->second);
    if(!fe || fe->fileType == kUdfFileTypeDirectory || fe->dataAd.partition != part.number || fe->dataAd.location == 0U
       || fe->dataAd.length == 0U) {
        return;
    }
    const uint64_t absLba = static_cast<uint64_t>(part.start) + fe->dataAd.location;
    if(absLba == 0U || absLba >= std::numeric_limits<uint32_t>::max()) {
        return;
    }
    const uint64_t byteOffset = absLba * kDvdBlockSize;
    if(byteOffset > stream.size() || fe->dataAd.length > stream.size() - byteOffset) {
        return;
    }
    std::string fullPath(target.keyPrefix);
    fullPath.append(target.fileName);
    entries.emplace(normalizeUdfKey(fullPath),
                    UdfFileEntry{.lba = static_cast<uint32_t>(absLba), .size = fe->dataAd.length});
}

void indexBuiltinTitlesets(RandomAccessStream& stream, const UdfPartition& part, const UdfDirMap& audioDir,
                           uint8_t numTitlesets, std::unordered_map<std::string, UdfFileEntry>& entries)
{
    std::array<char, 32> nameBuf{};
    for(uint8_t ts = 1; ts <= numTitlesets; ++ts) {
        std::snprintf(nameBuf.data(), nameBuf.size(), "ATS_%02u_0.IFO", static_cast<unsigned>(ts));
        indexBuiltinFile(stream, part, audioDir, {.keyPrefix = "/AUDIO_TS/", .fileName = nameBuf.data()}, entries);

        std::snprintf(nameBuf.data(), nameBuf.size(), "ATS_%02u_0.BUP", static_cast<unsigned>(ts));
        indexBuiltinFile(stream, part, audioDir, {.keyPrefix = "/AUDIO_TS/", .fileName = nameBuf.data()}, entries);

        for(uint8_t aob = 1; aob <= kMaxAobsPerTitleset; ++aob) {
            std::snprintf(nameBuf.data(), nameBuf.size(), "ATS_%02u_%01u.AOB", static_cast<unsigned>(ts),
                          static_cast<unsigned>(aob));
            indexBuiltinFile(stream, part, audioDir, {.keyPrefix = "/AUDIO_TS/", .fileName = nameBuf.data()}, entries);
        }
    }
}

} // namespace

std::unique_ptr<UdfFileSystem> UdfFileSystem::open(std::shared_ptr<RandomAccessStream> isoStream)
{
    if(!isoStream || !isoStream->canSeek() || isoStream->size() < kDvdBlockSize) {
        return nullptr;
    }
    if(isSacdIso(*isoStream)) {
        return nullptr;
    }

    const uint64_t isoSize = isoStream->size();
    std::unordered_map<std::string, UdfFileEntry> entries;
    std::string volumeId;
    bool streamOpenFailed = false;

    {
        const std::scoped_lock lock(dvdReadGlobalMutex());

        const dvd_logger_cb logCb{&silentDvdLogger};
        dvd_reader_stream_cb streamCb{};
        streamCb.pf_seek  = &streamSeekCallback;
        streamCb.pf_read  = &streamReadCallback;
        streamCb.pf_readv = nullptr;

#ifdef DVDA_HAVE_DVDOPENSTREAMAUDIO
        const ScopedDvdReader reader(DVDOpenStreamAudio(isoStream.get(), &logCb, &streamCb));
#else
        const ScopedDvdReader reader(DVDOpenStream2(isoStream.get(), &logCb, &streamCb));
#endif
        if(!reader) {
            streamOpenFailed = true;
        }
        else {
            indexFile(reader.get(), isoSize, "/AUDIO_TS/AUDIO_TS.IFO", entries);
            indexFile(reader.get(), isoSize, "/AUDIO_TS/AUDIO_TS.BUP", entries);

            std::optional<uint8_t> numTitlesets;
            if(const auto it = entries.find("/AUDIO_TS/AUDIO_TS.IFO"); it != entries.end()) {
                numTitlesets = readAudioTitlesetCount(*isoStream, it->second);
            }
            if(!numTitlesets) {
                if(const auto it = entries.find("/AUDIO_TS/AUDIO_TS.BUP"); it != entries.end()) {
                    numTitlesets = readAudioTitlesetCount(*isoStream, it->second);
                }
            }
            if(!numTitlesets) {
                return nullptr;
            }

            indexFile(reader.get(), isoSize, "/AUDIO_TS/DVDAUDIO.MKB", entries);
            indexFile(reader.get(), isoSize, "/AUDIO_TS/DVDAUDIO.BUP", entries);
            indexFile(reader.get(), isoSize, "/DVD_RTAV/VR_MANGR.IFO", entries);

            indexTitlesetFiles(reader.get(), *numTitlesets, entries, isoSize);

            std::array<char, 64> volBuf{};
            if(UDFGetVolumeIdentifier(reader.get(), volBuf.data(), static_cast<unsigned int>(volBuf.size())) > 0) {
                volBuf.back() = '\0';
                volumeId      = volBuf.data();
            }
        }
    }

    if(streamOpenFailed) {
        // libdvdread 6.1.x without libdvdcss.so.2 installed ignores stream_cb in
        // file_open() and unconditionally returns nullptr from DVDOpenStream2().
        return openBuiltinUdf(std::move(isoStream));
    }

    auto fs         = std::unique_ptr<UdfFileSystem>(new UdfFileSystem());
    fs->m_isoStream = std::move(isoStream);
    fs->m_entries   = std::move(entries);
    fs->m_volumeId  = std::move(volumeId);
    return fs;
}

std::unique_ptr<UdfFileSystem> UdfFileSystem::openBuiltinUdf(std::shared_ptr<RandomAccessStream> isoStream)
{
    if(!isoStream || !isoStream->canSeek() || isoStream->size() < kDvdBlockSize) {
        return nullptr;
    }
    if(isSacdIso(*isoStream)) {
        return nullptr;
    }

    UdfExtentAd mvds;
    UdfExtentAd rvds;
    if(!findAvdp(*isoStream, mvds, rvds)) {
        return nullptr;
    }

    UdfPartition part;
    std::string volumeId;
    if(!scanVdsSequence(*isoStream, mvds, part, volumeId) && !scanVdsSequence(*isoStream, rvds, part, volumeId)) {
        return nullptr;
    }

    const auto rootIcb = findRootIcb(*isoStream, part);
    if(!rootIcb) {
        return nullptr;
    }
    const auto rootFe = mapUdfIcb(*isoStream, part, *rootIcb);
    if(!rootFe) {
        return nullptr;
    }
    const auto rootDir = readUdfDirectory(*isoStream, part, *rootFe);
    if(!rootDir) {
        return nullptr;
    }

    const auto audioIt = rootDir->find("AUDIO_TS");
    if(audioIt == rootDir->end()) {
        return nullptr;
    }
    const auto audioFe = mapUdfIcb(*isoStream, part, audioIt->second);
    if(!audioFe) {
        return nullptr;
    }
    const auto audioDir = readUdfDirectory(*isoStream, part, *audioFe);
    if(!audioDir) {
        return nullptr;
    }

    std::unordered_map<std::string, UdfFileEntry> entries;
    indexBuiltinFile(*isoStream, part, *audioDir, {.keyPrefix = "/AUDIO_TS/", .fileName = "AUDIO_TS.IFO"}, entries);
    indexBuiltinFile(*isoStream, part, *audioDir, {.keyPrefix = "/AUDIO_TS/", .fileName = "AUDIO_TS.BUP"}, entries);

    std::optional<uint8_t> numTitlesets;
    if(const auto it = entries.find("/AUDIO_TS/AUDIO_TS.IFO"); it != entries.end()) {
        numTitlesets = readAudioTitlesetCount(*isoStream, it->second);
    }
    if(!numTitlesets) {
        if(const auto it = entries.find("/AUDIO_TS/AUDIO_TS.BUP"); it != entries.end()) {
            numTitlesets = readAudioTitlesetCount(*isoStream, it->second);
        }
    }
    if(!numTitlesets) {
        return nullptr;
    }

    indexBuiltinFile(*isoStream, part, *audioDir, {.keyPrefix = "/AUDIO_TS/", .fileName = "DVDAUDIO.MKB"}, entries);
    indexBuiltinFile(*isoStream, part, *audioDir, {.keyPrefix = "/AUDIO_TS/", .fileName = "DVDAUDIO.BUP"}, entries);

    if(const auto rtavIt = rootDir->find("DVD_RTAV"); rtavIt != rootDir->end()) {
        if(const auto rtavFe = mapUdfIcb(*isoStream, part, rtavIt->second)) {
            if(const auto rtavDir = readUdfDirectory(*isoStream, part, *rtavFe)) {
                indexBuiltinFile(*isoStream, part, *rtavDir, {.keyPrefix = "/DVD_RTAV/", .fileName = "VR_MANGR.IFO"},
                                 entries);
            }
        }
    }

    indexBuiltinTitlesets(*isoStream, part, *audioDir, *numTitlesets, entries);

    auto fs         = std::unique_ptr<UdfFileSystem>(new UdfFileSystem());
    fs->m_isoStream = std::move(isoStream);
    fs->m_entries   = std::move(entries);
    fs->m_volumeId  = std::move(volumeId);
    return fs;
}

std::unique_ptr<RandomAccessStream> UdfFileSystem::openFile(std::string_view relativePath) const
{
    const auto it = m_entries.find(normalizeUdfKey(relativePath));
    if(it == m_entries.end()) {
        return nullptr;
    }
    return std::make_unique<SliceStream>(
        m_isoStream, StreamSliceRange{.baseOffset = it->second.byteOffset(), .size = it->second.size});
}

bool UdfFileSystem::fileExists(std::string_view relativePath) const
{
    return m_entries.contains(normalizeUdfKey(relativePath));
}

std::string UdfFileSystem::volumeId() const
{
    return m_volumeId;
}

const std::unordered_map<std::string, UdfFileEntry>& UdfFileSystem::entries() const noexcept
{
    return m_entries;
}

} // namespace dvda
