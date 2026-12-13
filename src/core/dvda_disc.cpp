#include "core/dvda_disc.h"

#include "core/dvda_udf.h"
#include "core/endian.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

namespace dvda {

namespace {

constexpr size_t kStandaloneProbeBytes = 65536;
constexpr size_t kReadBatchBlocks      = 16;
constexpr size_t kMlpReadBatchBytes    = 32768;
constexpr size_t kMinEsWatermarkBytes  = 16384;
constexpr uint32_t kMaxLookaheadBlocks = 8;
constexpr uint32_t kMaxResyncAttempts  = 128;

std::string buildTrackTitle(const StreamInfo& info, SubsongId subsongId, bool downmix, const MetabaseHook* metabase)
{
    std::string title = info.defaultTitle();
    if(metabase) {
        const std::string custom = metabase->titleOverride(subsongId);
        if(!custom.empty()) {
            title = custom;
        }
    }
    if(downmix) {
        title += " (stereo downmix)";
    }
    return title;
}

double estimateStreamDuration(uint64_t fileBytes, const StreamInfo& info) noexcept
{
    if(info.bitrate == 0U || fileBytes == 0U) {
        return 0.0;
    }
    const double bits = static_cast<double>(fileBytes) * 8.0;
    return (bits / static_cast<double>(info.bitrate)) * info.estimateCompression();
}

uint32_t computeSeekTargetBlock(const DiscTrack& track, double ratio) noexcept
{
    const uint64_t span = (track.blockLast >= track.blockFirst)
                            ? (static_cast<uint64_t>(track.blockLast) - static_cast<uint64_t>(track.blockFirst))
                            : 0ULL;
    const uint64_t blockOff
        = (span > 0ULL)
            ? std::min<uint64_t>(static_cast<uint64_t>(std::floor(ratio * static_cast<double>(span + 1ULL))), span)
            : 0ULL;
    return track.blockFirst + static_cast<uint32_t>(blockOff);
}

uint32_t readMaxAudioTitlesetsFromFs(const DvdaFileSystem& fs)
{
    uint32_t maxTs = 9U;
    for(const char* candidate : {"AUDIO_TS.IFO", "AUDIO_TS.BUP"}) {
        if(auto amgi = fs.openFile(candidate)) {
            std::array<uint8_t, 0x40> hdr{};
            if(amgi->readExactAt(0, hdr) == hdr.size() && matchesAscii(hdr, 0, "DVDAUDIO-AMG") && hdr[0x3F] > 0U) {
                maxTs = std::min<uint32_t>(hdr[0x3F], kMaxAudioTitlesets);
                break;
            }
        }
    }
    return maxTs;
}

constexpr const char* kEncryptedNoOpticalError
    = "Encrypted DVD-Audio media contains CPPM/CPRM-scrambled audio sectors and cannot be decrypted without a physical "
      "optical disc";

enum class Ps1SectorProbeResult : uint8_t
{
    NotPs1Audio = 0,
    Unscrambled,
    Scrambled,
};

Ps1SectorProbeResult probePs1AudioSectorScrambling(std::span<const uint8_t> sector) noexcept
{
    if(sector.size() < kDvdBlockSize || sector[0] != 0x00U || sector[1] != 0x00U || sector[2] != 0x01U
       || sector[3] != 0xBAU) {
        return Ps1SectorProbeResult::NotPs1Audio;
    }
    const size_t pesOff = 14U + static_cast<size_t>(sector[13] & 0x07U);
    if(pesOff + 7U > sector.size()) {
        return Ps1SectorProbeResult::NotPs1Audio;
    }
    if(sector[pesOff] != 0x00U || sector[pesOff + 1U] != 0x00U || sector[pesOff + 2U] != 0x01U
       || sector[pesOff + 3U] != kPesPrivateStream1) {
        return Ps1SectorProbeResult::NotPs1Audio;
    }
    return ((sector[pesOff + 6U] & 0x30U) != 0U) ? Ps1SectorProbeResult::Scrambled : Ps1SectorProbeResult::Unscrambled;
}

template <typename Fn>
void forEachNonEmptyAobInFs(const DvdaFileSystem& fs, const Fn& visitor)
{
    const uint32_t maxTs = readMaxAudioTitlesetsFromFs(fs);
    for(uint32_t ts = 1U; ts <= maxTs; ++ts) {
        for(uint32_t aob = 1U; aob <= kMaxAobsPerTitleset; ++aob) {
            std::array<char, 24> nameBuf{};
            std::snprintf(nameBuf.data(), nameBuf.size(), "ATS_%02u_%u.AOB", ts, aob);
            auto stream = fs.openFile(nameBuf.data());
            if(!stream || stream->size() < kDvdBlockSize) {
                continue;
            }
            const int action = visitor(*stream);
            if(action < 0) {
                return;
            }
            if(action > 0) {
                break; // Advance to next titleset
            }
        }
    }
}

std::optional<std::array<uint8_t, kDvdBlockSize>> readFirstAobSectorFromFs(const DvdaFileSystem& fs)
{
    std::optional<std::array<uint8_t, kDvdBlockSize>> found;
    forEachNonEmptyAobInFs(fs, [&](RandomAccessStream& stream) {
        std::array<uint8_t, kDvdBlockSize> sector{};
        if(stream.readExactAt(0, sector) == sector.size()) {
            found = sector;
            return -1;
        }
        return 0;
    });
    return found;
}

bool hasScrambledAobSectorInBuffer(std::span<const uint8_t> blocks, bool* sawPs1Audio = nullptr) noexcept
{
    const size_t blockCount = blocks.size() / kDvdBlockSize;
    for(size_t b = 0; b < blockCount; ++b) {
        const auto res = probePs1AudioSectorScrambling(blocks.subspan(b * kDvdBlockSize, kDvdBlockSize));
        if(res == Ps1SectorProbeResult::Scrambled) {
            if(sawPs1Audio) {
                *sawPs1Audio = true;
            }
            return true;
        }
        if(res == Ps1SectorProbeResult::Unscrambled && sawPs1Audio) {
            *sawPs1Audio = true;
        }
    }
    return false;
}

bool hasScrambledAobSectorInFs(const DvdaFileSystem& fs)
{
    bool scrambled = false;
    forEachNonEmptyAobInFs(fs, [&](RandomAccessStream& stream) {
        const size_t probeBlocks
            = static_cast<size_t>(std::min<uint64_t>(stream.size() / kDvdBlockSize, kSegmentHeaderBlocks));
        std::vector<uint8_t> buf(probeBlocks * kDvdBlockSize);
        const size_t gotBytes = (stream.readExactAt(0, buf) / kDvdBlockSize) * kDvdBlockSize;
        bool sawPs1Audio      = false;
        if(hasScrambledAobSectorInBuffer(std::span<const uint8_t>(buf.data(), gotBytes), &sawPs1Audio)) {
            scrambled = true;
            return -1;
        }
        return sawPs1Audio ? 1 : 0; // Advance to next titleset once a PS1 audio sector was checked
    });
    return scrambled;
}

} // namespace

bool matchesPreferableMode(PreferableMode mode, uint8_t channels, bool downmix, bool canDownmix) noexcept
{
    switch(mode) {
        case PreferableMode::Stereo:
            return channels <= 2U || (downmix && canDownmix);
        case PreferableMode::Multichannel:
            return channels > 2U && !downmix;
        case PreferableMode::None:
        default:
            return true;
    }
}

void DvdaDisc::close()
{
    stop();
    m_tracks.clear();
    m_zone.close();
    m_ownedCpxm.reset();
    m_ownedMetabase.close();
    m_fs.reset();
    m_standaloneStream.reset();
    m_decryptor      = nullptr;
    m_isOpticalDisc  = false;
    m_protectionType = ProtectionType::Unprotected;
    m_lastError.clear();
    m_mediaType = MediaType::Unknown;
}

const MetabaseHook* DvdaDisc::resolveActiveMetabase(const DecodeOptions& options, const MetabaseHook* externalMetabase)
{
    if(externalMetabase != nullptr) {
        return externalMetabase;
    }
    if(!m_fs) {
        return nullptr;
    }
    const MetabaseOpenOptions mbOpts{
        .centralMetabaseDir = options.centralMetabaseDir,
        .sourcePath         = options.sourcePath,
        .mediaType          = m_mediaType,
        .storeTagsWithIso   = options.storeTagsWithIso,
    };
    if(!DvdaMetabase::hasConfiguredPath(mbOpts)) {
        return nullptr;
    }
    if(m_ownedMetabase.open(*m_fs, mbOpts)) {
        return &m_ownedMetabase;
    }
    return nullptr;
}

bool DvdaDisc::initOwnedCpxm(const std::filesystem::path& path, const DvdaFileSystem* fs,
                             const FirstAobSectorReader& aobReader, const OpticalDeviceOps* opticalOps,
                             const BlockDecryptor*& activeDecryptor, OpenOpticalMeta& optical)
{
    if(activeDecryptor != nullptr) {
        return true;
    }
    const CpxmInitResult cpxmRes = m_ownedCpxm.init(path, fs, aobReader, opticalOps);
    if(!cpxmRes.ok) {
        const std::string err = cpxmRes.errorMessage;
        close();
        m_lastError = err;
        return false;
    }
    optical.isOpticalDisc = cpxmRes.isOpticalDisc;
    optical.protection    = cpxmRes.protection;
    activeDecryptor       = m_ownedCpxm.isActive() ? &m_ownedCpxm : nullptr;
    return true;
}

bool DvdaDisc::openPathIfo(const std::filesystem::path& path, const DecodeOptions& options,
                           const BlockDecryptor* decryptor, const MetabaseHook* metabase,
                           const OpticalDeviceOps* opticalOps)
{
    auto dirFs           = std::make_unique<DirectoryFileSystem>(path.parent_path(), options.cancelCheck);
    const auto ifoStream = FileStream::open(path, options.cancelCheck);
    const bool ifoValid  = ifoStream && hasDvdaAmgiMagic(*ifoStream);
    const auto bupStream = ifoValid ? nullptr : dirFs->openFile("AUDIO_TS.BUP");
    if(!ifoValid && (!bupStream || !hasDvdaAmgiMagic(*bupStream))) {
        return false;
    }

    const BlockDecryptor* activeDecryptor = decryptor;
    OpenOpticalMeta optical;
    const auto* fsPtr                    = dirFs.get();
    const FirstAobSectorReader aobReader = [fsPtr] {
        return readFirstAobSectorFromFs(*fsPtr);
    };
    if(!initOwnedCpxm(path, fsPtr, aobReader, opticalOps, activeDecryptor, optical)) {
        return false;
    }
    DecodeOptions ifoOpts = options;
    if(ifoOpts.sourcePath.empty()) {
        ifoOpts.sourcePath = path;
    }
    return openDirectoryInternal(std::move(dirFs), ifoOpts, activeDecryptor, metabase, optical);
}

bool DvdaDisc::openPathAob(const std::filesystem::path& path, const DecodeOptions& options,
                           const BlockDecryptor* decryptor, const OpticalDeviceOps* opticalOps)
{
    std::shared_ptr<RandomAccessStream> stream = FileStream::open(path, options.cancelCheck);
    if(!stream) {
        return false;
    }

    const BlockDecryptor* activeDecryptor = decryptor;
    OpenOpticalMeta optical;
    const DirectoryFileSystem dirFs(path.parent_path(), options.cancelCheck);
    const FirstAobSectorReader aobReader = [&stream] -> std::optional<std::array<uint8_t, kDvdBlockSize>> {
        std::array<uint8_t, kDvdBlockSize> sector{};
        if(stream->readExactAt(0, sector) == sector.size()) {
            return sector;
        }
        return std::nullopt;
    };
    if(!initOwnedCpxm(path, &dirFs, aobReader, opticalOps, activeDecryptor, optical)) {
        return false;
    }
    return openStandaloneAobInternal(std::move(stream), options, activeDecryptor, optical);
}

bool DvdaDisc::openPath(const std::filesystem::path& path, const DecodeOptions& options,
                        const BlockDecryptor* decryptor, const MetabaseHook* metabase,
                        const OpticalDeviceOps* opticalOps)
{
    close();
    const MediaType type = detectMediaTypeByPath(path.string());
    switch(type) {
        case MediaType::Iso: {
            std::shared_ptr<RandomAccessStream> stream = FileStream::open(path, options.cancelCheck);
            if(!stream) {
                return false;
            }
            DecodeOptions isoOpts = options;
            if(isoOpts.sourcePath.empty()) {
                isoOpts.sourcePath = path;
            }
            return openIso(std::move(stream), isoOpts, decryptor, metabase);
        }
        case MediaType::Ifo:
            return openPathIfo(path, options, decryptor, metabase, opticalOps);
        case MediaType::Aob:
            return openPathAob(path, options, decryptor, opticalOps);
        case MediaType::Mlp:
        case MediaType::Thd: {
            std::shared_ptr<RandomAccessStream> stream = FileStream::open(path, options.cancelCheck);
            if(!stream) {
                return false;
            }
            return openStandaloneMlp(std::move(stream), type, options);
        }
        case MediaType::Unknown:
        default:
            return false;
    }
}

bool DvdaDisc::openIso(std::shared_ptr<RandomAccessStream> isoStream, const DecodeOptions& options,
                       const BlockDecryptor* decryptor, const MetabaseHook* metabase)
{
    close();
    if(!isoStream || isSacdIso(*isoStream)) {
        return false;
    }
    auto udfFs = UdfFileSystem::open(std::move(isoStream));
    if(!udfFs) {
        return false;
    }
    m_mediaType = MediaType::Iso;
    m_fs        = std::move(udfFs);
    m_decryptor = decryptor;
    if(!(m_decryptor && m_decryptor->isActive()) && hasScrambledAobSectorInFs(*m_fs)) {
        close();
        m_lastError = kEncryptedNoOpticalError;
        return false;
    }
    const MetabaseHook* activeMetabase = resolveActiveMetabase(options, metabase);
    if(!enumerateZoneTracks(options, activeMetabase)) {
        close();
        return false;
    }
    return true;
}

bool DvdaDisc::openDirectory(std::unique_ptr<DvdaFileSystem> fs, const DecodeOptions& options,
                             const BlockDecryptor* decryptor, const MetabaseHook* metabase)
{
    close();
    return openDirectoryInternal(std::move(fs), options, decryptor, metabase, OpenOpticalMeta{});
}

bool DvdaDisc::openDirectoryInternal(std::unique_ptr<DvdaFileSystem> fs, const DecodeOptions& options,
                                     const BlockDecryptor* decryptor, const MetabaseHook* metabase,
                                     OpenOpticalMeta optical)
{
    if(!fs) {
        close();
        return false;
    }
    m_mediaType      = MediaType::Ifo;
    m_fs             = std::move(fs);
    m_decryptor      = decryptor;
    m_isOpticalDisc  = optical.isOpticalDisc;
    m_protectionType = optical.protection;
    if(!(m_decryptor && m_decryptor->isActive()) && hasScrambledAobSectorInFs(*m_fs)) {
        close();
        m_lastError = kEncryptedNoOpticalError;
        return false;
    }
    const MetabaseHook* activeMetabase = resolveActiveMetabase(options, metabase);
    if(!enumerateZoneTracks(options, activeMetabase)) {
        close();
        return false;
    }
    return true;
}

bool DvdaDisc::openStandaloneAob(std::shared_ptr<RandomAccessStream> stream, const DecodeOptions& options,
                                 const BlockDecryptor* decryptor)
{
    close();
    return openStandaloneAobInternal(std::move(stream), options, decryptor, OpenOpticalMeta{});
}

bool DvdaDisc::openStandaloneAobInternal(std::shared_ptr<RandomAccessStream> stream, const DecodeOptions& options,
                                         const BlockDecryptor* decryptor, OpenOpticalMeta optical)
{
    if(!stream || stream->size() < kDvdBlockSize) {
        close();
        return false;
    }

    const auto probeLen = static_cast<size_t>(std::min<uint64_t>(stream->size(), kStandaloneProbeBytes));
    std::vector<uint8_t> raw(probeLen);
    const size_t got = stream->readExactAt(0, raw);
    if(got < kDvdBlockSize) {
        close();
        return false;
    }
    const size_t fullBlocksBytes = (got / kDvdBlockSize) * kDvdBlockSize;
    if(decryptor && decryptor->isActive()) {
        if(!decryptor->decryptBlocks(std::span<uint8_t>(raw.data(), fullBlocksBytes), false)) {
            close();
            return false;
        }
    }
    else if(hasScrambledAobSectorInBuffer(std::span<const uint8_t>(raw.data(), fullBlocksBytes))) {
        close();
        m_lastError = kEncryptedNoOpticalError;
        return false;
    }

    std::vector<uint8_t> ps1Buf;
    Ps1HeaderInfo ps1Info;
    extractPs1FromBlocks(std::span<const uint8_t>(raw.data(), fullBlocksBytes), ps1Buf, &ps1Info);

    std::optional<StreamInfo> info;
    if(ps1Info.streamId == StreamId::Mlp) {
        info = MlpDecoder::probe(ps1Buf);
    }
    else if(ps1Info.streamId == StreamId::Pcm && ps1Info.lpcmHeader) {
        info = LpcmDecoder::probe(*ps1Info.lpcmHeader);
    }
    if(!info || !info->valid()) {
        close();
        return false;
    }

    m_mediaType        = MediaType::Aob;
    m_standaloneStream = std::move(stream);
    m_decryptor        = decryptor;
    m_isOpticalDisc    = optical.isOpticalDisc;
    m_protectionType   = optical.protection;

    const uint64_t totalBlocks = m_standaloneStream->size() / kDvdBlockSize;
    const uint32_t blockLast   = (totalBlocks > 0U) ? static_cast<uint32_t>(totalBlocks - 1U) : 0U;
    const double durationSec   = estimateStreamDuration(m_standaloneStream->size(), *info);
    addStandaloneTrackPair(
        *info, StandaloneTrackSpan{.blockFirst = 0U, .blockLast = blockLast, .durationSec = durationSec}, options);
    return true;
}

bool DvdaDisc::openStandaloneMlp(std::shared_ptr<RandomAccessStream> stream, MediaType type,
                                 const DecodeOptions& options)
{
    close();
    if(!stream || (type != MediaType::Mlp && type != MediaType::Thd) || stream->size() < 32U) {
        return false;
    }

    const auto probeLen = static_cast<size_t>(std::min<uint64_t>(stream->size(), kStandaloneProbeBytes));
    std::vector<uint8_t> raw(probeLen);
    const size_t got = stream->readExactAt(0, raw);
    if(got < 32U) {
        return false;
    }

    const auto info = MlpDecoder::probe(std::span<const uint8_t>(raw.data(), got));
    if(!info || !info->valid()) {
        return false;
    }

    m_mediaType              = type;
    m_standaloneStream       = std::move(stream);
    const double durationSec = estimateStreamDuration(m_standaloneStream->size(), *info);
    addStandaloneTrackPair(*info, StandaloneTrackSpan{.blockFirst = 0U, .blockLast = 0U, .durationSec = durationSec},
                           options);
    return true;
}

void DvdaDisc::addStandaloneTrackPair(const StreamInfo& info, StandaloneTrackSpan span, const DecodeOptions& options)
{
    // Match foo_input_dvda: never filter out the native track of standalone .aob/.mlp/.thd files;
    // only gate the optional stereo downmix track.
    const auto makeTrack = [&](bool downmix, uint32_t trackNumber) {
        DiscTrack tr;
        tr.subsongId    = SubsongId::encode(1, 1, 1, downmix);
        tr.trackNumber  = trackNumber;
        tr.dvdaTitleset = 1;
        tr.dvdaTitle    = 1;
        tr.dvdaTrack    = 1;
        tr.blockFirst   = span.blockFirst;
        tr.blockLast    = span.blockLast;
        tr.durationSec  = span.durationSec;
        tr.isDownmix    = downmix;
        tr.streamInfo   = info;
        tr.title        = buildTrackTitle(info, tr.subsongId, downmix, nullptr);
        m_tracks.push_back(std::move(tr));
    };

    makeTrack(false, 1U);

    if(!options.noDownmixes && (!options.noShortTracks || span.durationSec >= kShortTrackSec) && info.canDownmix
       && matchesPreferableMode(options.preferableMode, info.totalChannels(), true, info.canDownmix)) {
        makeTrack(true, 2U);
    }
}

std::optional<StreamInfo> DvdaDisc::probeZoneTrack(size_t titlesetIndex, BlockReadRequest range)
{
    if(range.blockCount == 0U) {
        return std::nullopt;
    }
    const size_t toRead = std::min<size_t>(kSegmentHeaderBlocks, range.blockCount);
    std::vector<uint8_t> blocks(toRead * kDvdBlockSize);
    const size_t got = m_zone.readBlocks(
        titlesetIndex, BlockReadRequest{.startBlock = range.startBlock, .blockCount = toRead}, blocks, m_decryptor);
    if(got == 0U) {
        return std::nullopt;
    }

    std::vector<uint8_t> ps1Buf;
    Ps1HeaderInfo ps1Info;
    extractPs1FromBlocks(std::span<const uint8_t>(blocks.data(), got * kDvdBlockSize), ps1Buf, &ps1Info);
    if(ps1Info.streamId == StreamId::Mlp) {
        return MlpDecoder::probe(ps1Buf);
    }
    if(ps1Info.streamId == StreamId::Pcm && ps1Info.lpcmHeader) {
        return LpcmDecoder::probe(*ps1Info.lpcmHeader);
    }
    return std::nullopt;
}

void DvdaDisc::tryAddZoneTrack(ZoneTrackCoords coords, bool downmix, const DecodeOptions& options,
                               const MetabaseHook* metabase, uint32_t& nextTrackNum)
{
    const auto& ts       = m_zone.titlesets()[coords.titlesetIndex];
    const auto& ifoTrack = ts.titles()[coords.titleIndex].tracks[coords.trackIndex];
    if(ifoTrack.sectorPointers.empty()) {
        return;
    }

    const double duration = ifoTrack.durationSeconds();
    if(options.noShortTracks && duration < kShortTrackSec) {
        return;
    }

    const uint32_t blkFirst = ifoTrack.firstBlock();
    const uint32_t blkLast  = ifoTrack.lastBlock();
    if(blkLast < blkFirst) {
        return;
    }
    const uint64_t blkCount = (static_cast<uint64_t>(blkLast) - static_cast<uint64_t>(blkFirst)) + 1ULL;
    auto info = probeZoneTrack(coords.titlesetIndex,
                               BlockReadRequest{.startBlock = blkFirst, .blockCount = static_cast<size_t>(blkCount)});
    if(!info || !info->valid()) {
        return;
    }

    std::optional<DownmixMatrix> matrix;
    if(info->streamId == StreamId::Pcm && ifoTrack.downmixMatrix >= 0
       && std::cmp_less(ifoTrack.downmixMatrix, kDownmixMatrices)) {
        info->canDownmix = true;
        matrix           = ts.downmixMatrix(static_cast<size_t>(ifoTrack.downmixMatrix));
    }

    if(downmix && !info->canDownmix) {
        return;
    }
    if(!matchesPreferableMode(options.preferableMode, info->totalChannels(), downmix, info->canDownmix)) {
        return;
    }

    const auto tsNum1    = ts.titlesetNumber();
    const auto tiNum1    = static_cast<uint8_t>(coords.titleIndex + 1U);
    const auto trNum1    = static_cast<uint8_t>(coords.trackIndex + 1U);
    const auto subsongId = SubsongId::encode(tsNum1, tiNum1, trNum1, downmix);

    if(options.noUntaggedTracks && metabase && !metabase->hasTags(subsongId)) {
        return;
    }

    DiscTrack track;
    track.subsongId     = subsongId;
    track.trackNumber   = nextTrackNum++;
    track.dvdaTitleset  = tsNum1;
    track.dvdaTitle     = tiNum1;
    track.dvdaTrack     = trNum1;
    track.titlesetIndex = coords.titlesetIndex;
    track.blockFirst    = blkFirst;
    track.blockLast     = blkLast;
    track.durationSec   = duration;
    track.isDownmix     = downmix;
    track.downmixMatrix = matrix;
    track.streamInfo    = *info;
    if(m_ownedMetabase.isOpen() && metabase == &m_ownedMetabase) {
        track.metadata = m_ownedMetabase.readTrack(subsongId);
    }
    track.title = buildTrackTitle(*info, subsongId, downmix, metabase);
    m_tracks.push_back(std::move(track));
}

void DvdaDisc::enumerateZonePass(bool downmix, const DecodeOptions& options, const MetabaseHook* metabase,
                                 uint32_t& nextTrackNum)
{
    const auto& titlesets = m_zone.titlesets();
    for(size_t tsIdx = 0; tsIdx < titlesets.size(); ++tsIdx) {
        const auto& ts = titlesets[tsIdx];
        if(!ts.isAudio()) {
            continue;
        }
        const auto& titles = ts.titles();
        for(size_t tiIdx = 0; tiIdx < titles.size(); ++tiIdx) {
            const size_t trackCount = titles[tiIdx].tracks.size();
            for(size_t trIdx = 0; trIdx < trackCount; ++trIdx) {
                if(options.cancelCheck && options.cancelCheck()) {
                    return;
                }
                tryAddZoneTrack(ZoneTrackCoords{.titlesetIndex = tsIdx, .titleIndex = tiIdx, .trackIndex = trIdx},
                                downmix, options, metabase, nextTrackNum);
            }
        }
    }
}

bool DvdaDisc::enumerateZoneTracks(const DecodeOptions& options, const MetabaseHook* metabase)
{
    if(!m_fs || !m_zone.open(*m_fs) || m_zone.titlesets().empty()) {
        return false;
    }

    uint32_t nativeTrackNum = 1;
    enumerateZonePass(false, options, metabase, nativeTrackNum);
    if(options.cancelCheck && options.cancelCheck()) {
        return false;
    }
    if(!options.noDownmixes) {
        uint32_t downmixTrackNum = 1;
        enumerateZonePass(true, options, metabase, downmixTrackNum);
        if(options.cancelCheck && options.cancelCheck()) {
            return false;
        }
    }
    return true;
}

std::optional<size_t> DvdaDisc::findTrackIndex(SubsongId id) const noexcept
{
    for(size_t i = 0; i < m_tracks.size(); ++i) {
        if(m_tracks[i].subsongId == id) {
            return i;
        }
    }
    return std::nullopt;
}

TrackMetadata DvdaDisc::readTrackMetadata(SubsongId id) const
{
    if(!m_ownedMetabase.isOpen()) {
        return {};
    }
    return m_ownedMetabase.readTrack(id);
}

bool DvdaDisc::writeTrackMetadata(SubsongId id, const TrackMetadata& metadata)
{
    if(!m_ownedMetabase.isOpen()) {
        return false;
    }
    if(!m_ownedMetabase.writeTrack(id, metadata)) {
        return false;
    }
    if(!id.isDownmix()) {
        const TrackMetadata refreshed = m_ownedMetabase.readTrack(id);
        for(auto& track : m_tracks) {
            if(track.subsongId.nativeRaw() == id.nativeRaw()) {
                track.metadata = refreshed;
                track.title    = buildTrackTitle(track.streamInfo, track.subsongId, track.isDownmix, &m_ownedMetabase);
            }
        }
    }
    return true;
}

std::optional<std::vector<uint8_t>> DvdaDisc::readCover(AlbumArtId artId) const
{
    if(!m_ownedMetabase.isOpen()) {
        return std::nullopt;
    }
    return m_ownedMetabase.readCover(artId);
}

bool DvdaDisc::writeCover(AlbumArtId artId, std::span<const uint8_t> data)
{
    if(!m_ownedMetabase.isOpen()) {
        return false;
    }
    return m_ownedMetabase.writeCover(artId, data);
}

bool DvdaDisc::writeCovers(std::span<const CoverWrite> covers)
{
    if(!m_ownedMetabase.isOpen()) {
        return false;
    }
    return m_ownedMetabase.writeCovers(covers);
}

void DvdaDisc::resetDecoderState()
{
    m_lpcmDecoder.reset();
    m_mlpDecoder.reset();
    m_activeStreamId  = StreamId::Unknown;
    m_activePs1Header = Ps1HeaderInfo{};
    m_esBuffer.clear();
    m_esReadPos          = 0;
    m_inputEof           = false;
    m_tailLookaheadDone  = false;
    m_pendingReinit      = false;
    m_drained            = false;
    m_consecutiveResyncs = 0;
}

bool DvdaDisc::startTrack(size_t trackIndex)
{
    if(trackIndex >= m_tracks.size()) {
        return false;
    }
    stop();

    m_activeTrackIndex = trackIndex;
    const auto& track  = m_tracks[trackIndex];
    m_currentBlock     = track.blockFirst;

    if(m_mediaType == MediaType::Mlp || m_mediaType == MediaType::Thd) {
        if(!m_standaloneStream || !m_standaloneStream->seek(0)) {
            stop();
            return false;
        }
        m_activePs1Header.streamId = StreamId::Mlp;
    }
    else if(m_mediaType == MediaType::Aob) {
        if(!m_standaloneStream || !m_standaloneStream->seek(static_cast<uint64_t>(track.blockFirst) * kDvdBlockSize)) {
            stop();
            return false;
        }
    }

    return true;
}

void DvdaDisc::stop()
{
    resetDecoderState();
    m_activeTrackIndex.reset();
    m_currentBlock = 0;
}

bool DvdaDisc::canSeek() const noexcept
{
    switch(m_mediaType) {
        case MediaType::Ifo:
        case MediaType::Iso:
            return m_zone.isOpen();
        case MediaType::Aob:
        case MediaType::Mlp:
        case MediaType::Thd:
            return m_standaloneStream && m_standaloneStream->canSeek();
        case MediaType::Unknown:
        default:
            return false;
    }
}

std::optional<PcmFormat> DvdaDisc::activeFormat() const
{
    if(m_activeStreamId == StreamId::Pcm && m_lpcmDecoder.isInitialized()) {
        return m_lpcmDecoder.outputFormat();
    }
    if(m_activeStreamId == StreamId::Mlp && m_mlpDecoder.isInitialized()) {
        return m_mlpDecoder.outputFormat();
    }
    if(m_activeTrackIndex) {
        const auto& tr = m_tracks[*m_activeTrackIndex];
        return PcmFormat{
            .sampleFormat  = tr.streamInfo.outputSampleFormat(),
            .sampleRate    = tr.streamInfo.group1SampleRate,
            .channels      = tr.reportedChannels(),
            .bitsPerSample = tr.streamInfo.group1Bits,
            .channelLayout = tr.streamInfo.channelLayout(tr.isDownmix),
        };
    }
    return std::nullopt;
}

uint64_t DvdaDisc::currentBitrateKbps() const noexcept
{
    if(m_activeStreamId == StreamId::Mlp && m_mlpDecoder.isInitialized() && m_mlpDecoder.streamInfo().isVbr
       && m_mlpDecoder.hasBitrateStats()) {
        const double bps = m_mlpDecoder.instantBitrateBps();
        if(bps > 0.0 && std::isfinite(bps)) {
            return (static_cast<uint64_t>(std::llround(bps)) + 500ULL) / 1000ULL;
        }
    }
    if(m_activeTrackIndex) {
        return m_tracks[*m_activeTrackIndex].bitrateKbps();
    }
    return 0ULL;
}

bool DvdaDisc::seek(double positionSeconds)
{
    if(!m_activeTrackIndex || !canSeek()) {
        return false;
    }

    const auto& track  = m_tracks[*m_activeTrackIndex];
    const double ratio = (track.durationSec > 0.0) ? std::clamp(positionSeconds / track.durationSec, 0.0, 1.0) : 0.0;

    resetDecoderState();

    switch(m_mediaType) {
        case MediaType::Ifo:
        case MediaType::Iso:
            m_currentBlock = computeSeekTargetBlock(track, ratio);
            return true;
        case MediaType::Aob:
            m_currentBlock = computeSeekTargetBlock(track, ratio);
            return m_standaloneStream->seek(static_cast<uint64_t>(m_currentBlock) * kDvdBlockSize);
        case MediaType::Mlp:
        case MediaType::Thd: {
            m_activePs1Header.streamId = StreamId::Mlp;
            const uint64_t fileSize    = m_standaloneStream->size();
            const uint64_t targetByte  = std::min<uint64_t>(
                static_cast<uint64_t>(std::floor(ratio * static_cast<double>(fileSize))), fileSize);
            return m_standaloneStream->seek(targetByte);
        }
        case MediaType::Unknown:
        default:
            return false;
    }
}

void DvdaDisc::consumeEsBytes(size_t count)
{
    m_esReadPos += count;
    if(m_esReadPos >= m_esBuffer.size()) {
        m_esBuffer.clear();
        m_esReadPos = 0;
    }
    else if(m_esReadPos >= 32768U) {
        const size_t remaining = m_esBuffer.size() - m_esReadPos;
        std::memmove(m_esBuffer.data(), m_esBuffer.data() + m_esReadPos, remaining);
        m_esBuffer.resize(remaining);
        m_esReadPos = 0;
    }
}

void DvdaDisc::performTrackTailLookahead()
{
    if(m_tailLookaheadDone || !m_activeTrackIndex) {
        return;
    }
    m_tailLookaheadDone = true;

    const auto& track = m_tracks[*m_activeTrackIndex];
    if(track.titlesetIndex >= m_zone.titlesets().size()) {
        return;
    }
    const uint32_t aobsLast = m_zone.titlesets()[track.titlesetIndex].aobsLastSector();
    if(aobsLast <= track.blockLast) {
        return;
    }

    const uint32_t lookaheadCount = std::min<uint32_t>(aobsLast - track.blockLast, kMaxLookaheadBlocks);
    m_blockScratch.resize(static_cast<size_t>(lookaheadCount) * kDvdBlockSize);
    const size_t got = m_zone.readBlocks(
        track.titlesetIndex, BlockReadRequest{.startBlock = track.blockLast + 1U, .blockCount = lookaheadCount},
        m_blockScratch, m_decryptor);
    if(got == 0U) {
        return;
    }

    std::vector<uint8_t> tailPs1;
    extractPs1FromBlocks(std::span<const uint8_t>(m_blockScratch.data(), got * kDvdBlockSize), tailPs1, nullptr);

    if(m_activeStreamId == StreamId::Mlp || m_activePs1Header.streamId == StreamId::Mlp) {
        const auto nextSync = findValidatedMajorSyncOffset(tailPs1, 0);
        if(nextSync && *nextSync > 0U) {
            m_esBuffer.insert(m_esBuffer.end(), tailPs1.begin(),
                              tailPs1.begin() + static_cast<std::ptrdiff_t>(*nextSync));
        }
    }
}

bool DvdaDisc::fillZoneBlocks()
{
    const auto& track = m_tracks[*m_activeTrackIndex];
    if(m_currentBlock > track.blockLast) {
        performTrackTailLookahead();
        m_inputEof = true;
        return false;
    }

    const uint64_t remainingBlocks
        = (static_cast<uint64_t>(track.blockLast) - static_cast<uint64_t>(m_currentBlock)) + 1ULL;
    const auto toRead = static_cast<size_t>(std::min<uint64_t>(kReadBatchBlocks, remainingBlocks));
    m_blockScratch.resize(toRead * kDvdBlockSize);

    const size_t got
        = m_zone.readBlocks(track.titlesetIndex, BlockReadRequest{.startBlock = m_currentBlock, .blockCount = toRead},
                            m_blockScratch, m_decryptor);
    if(got == 0U) {
        m_inputEof = true;
        return false;
    }

    Ps1HeaderInfo batchHdr;
    extractPs1FromBlocks(std::span<const uint8_t>(m_blockScratch.data(), got * kDvdBlockSize), m_esBuffer, &batchHdr);
    if(!m_activePs1Header.valid() && batchHdr.valid()) {
        m_activePs1Header = batchHdr;
    }

    m_currentBlock += static_cast<uint32_t>(got);
    if(m_currentBlock > track.blockLast) {
        performTrackTailLookahead();
        m_inputEof = true;
    }
    return true;
}

bool DvdaDisc::fillStandaloneAobBlocks()
{
    const auto& track = m_tracks[*m_activeTrackIndex];
    if(m_pendingReinit || m_currentBlock > track.blockLast) {
        if(!m_pendingReinit) {
            m_inputEof = true;
        }
        return false;
    }

    const uint64_t remainingBlocks
        = (static_cast<uint64_t>(track.blockLast) - static_cast<uint64_t>(m_currentBlock)) + 1ULL;
    const auto toRead = static_cast<size_t>(std::min<uint64_t>(kReadBatchBlocks, remainingBlocks));
    m_blockScratch.resize(toRead * kDvdBlockSize);

    const size_t gotBytes
        = m_standaloneStream->readExactAt(static_cast<uint64_t>(m_currentBlock) * kDvdBlockSize, m_blockScratch);
    const size_t gotBlks = gotBytes / kDvdBlockSize;
    if(gotBlks == 0U) {
        m_inputEof = true;
        return false;
    }

    if(m_decryptor && m_decryptor->isActive()
       && !m_decryptor->decryptBlocks(std::span<uint8_t>(m_blockScratch.data(), gotBlks * kDvdBlockSize), false)) {
        m_inputEof = true;
        return false;
    }

    size_t acceptedBlocks = 0;
    std::vector<uint8_t> sectorPayload;
    for(size_t blk = 0; blk < gotBlks; ++blk) {
        sectorPayload.clear();
        Ps1HeaderInfo sectorHdr;
        extractPs1FromSector(std::span<const uint8_t>(m_blockScratch.data() + (blk * kDvdBlockSize), kDvdBlockSize),
                             sectorPayload, &sectorHdr);

        if(sectorHdr.valid()) {
            if(!m_activePs1Header.valid()) {
                m_activePs1Header = sectorHdr;
            }
            else {
                const bool streamChanged = (sectorHdr.streamId != m_activePs1Header.streamId);
                const bool pcmParamsChanged
                    = (sectorHdr.streamId == StreamId::Pcm && m_activePs1Header.streamId == StreamId::Pcm
                       && sectorHdr.lpcmHeader && m_activePs1Header.lpcmHeader
                       && !m_activePs1Header.lpcmHeader->sameFormat(*sectorHdr.lpcmHeader));
                if(streamChanged || pcmParamsChanged) {
                    const uint64_t rewindBlock = static_cast<uint64_t>(m_currentBlock) + acceptedBlocks;
                    if(m_standaloneStream->canSeek()) {
                        m_standaloneStream->seek(rewindBlock * kDvdBlockSize);
                    }
                    m_pendingReinit = true;
                    break;
                }
            }
            m_esBuffer.insert(m_esBuffer.end(), sectorPayload.begin(), sectorPayload.end());
        }
        ++acceptedBlocks;
    }

    m_currentBlock += static_cast<uint32_t>(acceptedBlocks);
    if(!m_pendingReinit && m_currentBlock > track.blockLast) {
        m_inputEof = true;
    }
    return acceptedBlocks > 0U;
}

bool DvdaDisc::fillStandaloneMlpBytes()
{
    m_blockScratch.resize(kMlpReadBatchBytes);
    const size_t got = m_standaloneStream->read(m_blockScratch);
    if(got == 0U) {
        m_inputEof = true;
        return false;
    }
    m_esBuffer.insert(m_esBuffer.end(), m_blockScratch.begin(),
                      m_blockScratch.begin() + static_cast<std::ptrdiff_t>(got));
    return true;
}

bool DvdaDisc::fillElementaryBuffer()
{
    if(m_inputEof || m_pendingReinit) {
        return false;
    }
    switch(m_mediaType) {
        case MediaType::Ifo:
        case MediaType::Iso:
            return fillZoneBlocks();
        case MediaType::Aob:
            return fillStandaloneAobBlocks();
        case MediaType::Mlp:
        case MediaType::Thd:
            return fillStandaloneMlpBytes();
        case MediaType::Unknown:
        default:
            return false;
    }
}

bool DvdaDisc::ensureActiveDecoder()
{
    if(m_activeStreamId != StreamId::Unknown) {
        return true;
    }
    if(!m_activePs1Header.valid() || !m_activeTrackIndex) {
        return false;
    }

    const auto& track = m_tracks[*m_activeTrackIndex];
    const auto avail  = std::span<const uint8_t>(m_esBuffer.data() + m_esReadPos, m_esBuffer.size() - m_esReadPos);

    if(m_activePs1Header.streamId == StreamId::Pcm) {
        if(!m_activePs1Header.lpcmHeader) {
            return false;
        }
        const auto probed = LpcmDecoder::probe(*m_activePs1Header.lpcmHeader);
        if(!probed || !m_lpcmDecoder.init(*probed, track.isDownmix, track.downmixMatrix)) {
            return false;
        }
        m_activeStreamId = StreamId::Pcm;
        return true;
    }

    if(m_activePs1Header.streamId == StreamId::Mlp) {
        const auto probed = MlpDecoder::probe(avail);
        if(!probed || !m_mlpDecoder.init(*probed, track.isDownmix)) {
            return false;
        }
        m_mlpDecoder.setCheckFormatChange(m_mediaType == MediaType::Aob);
        consumeEsBytes(probed->syncOffset);
        m_activeStreamId = StreamId::Mlp;
        return true;
    }

    return false;
}

bool DvdaDisc::handleMidStreamResync(size_t minSkipOffset)
{
    if(m_consecutiveResyncs >= kMaxResyncAttempts) {
        return false;
    }
    ++m_consecutiveResyncs;

    const auto avail = std::span<const uint8_t>(m_esBuffer.data() + m_esReadPos, m_esBuffer.size() - m_esReadPos);
    if(avail.empty()) {
        return false;
    }

    const auto nextSync = findValidatedMajorSyncOffset(avail, minSkipOffset);
    if(nextSync) {
        if(*nextSync > 0U) {
            consumeEsBytes(*nextSync);
        }
        if(m_mlpDecoder.isInitialized()) {
            m_mlpDecoder.flush();
        }
        return true;
    }

    if(m_inputEof || m_pendingReinit) {
        consumeEsBytes(avail.size());
        return false;
    }

    // Keep trailing 64 bytes so a major sync header (32B MLP / up to 64B TrueHD+ext) straddling reads is preserved.
    constexpr size_t kResyncCarryBytes = 64U;
    if(avail.size() > kResyncCarryBytes) {
        consumeEsBytes(avail.size() - kResyncCarryBytes);
        if(m_mlpDecoder.isInitialized()) {
            m_mlpDecoder.flush();
        }
        return true;
    }
    return false;
}

DvdaDisc::StepResult DvdaDisc::handleEmptyEsBuffer(std::vector<uint8_t>& pcmOut, PcmFormat& formatOut,
                                                   size_t initialOutSize)
{
    if(m_activeStreamId == StreamId::Mlp && m_mlpDecoder.isInitialized() && !m_drained) {
        m_drained = true;
        m_mlpDecoder.drain(pcmOut, formatOut);
        if(pcmOut.size() > initialOutSize) {
            return StepResult::ProducedData;
        }
    }
    if(m_pendingReinit) {
        m_pendingReinit   = false;
        m_drained         = false;
        m_activeStreamId  = StreamId::Unknown;
        m_activePs1Header = Ps1HeaderInfo{};
        m_lpcmDecoder.reset();
        m_mlpDecoder.reset();
        return StepResult::ContinueLoop;
    }
    return StepResult::EndOfStream;
}

DvdaDisc::StepResult DvdaDisc::decodeActivePcm(std::span<const uint8_t> availSpan, std::vector<uint8_t>& pcmOut,
                                               PcmFormat& formatOut)
{
    const size_t consumed = m_lpcmDecoder.decode(availSpan, pcmOut);
    formatOut             = m_lpcmDecoder.outputFormat();
    if(consumed > 0U) {
        consumeEsBytes(consumed);
        m_consecutiveResyncs = 0;
        return StepResult::ProducedData;
    }
    if(m_inputEof || m_pendingReinit || !fillElementaryBuffer()) {
        consumeEsBytes(availSpan.size());
    }
    return StepResult::ContinueLoop;
}

DvdaDisc::StepResult DvdaDisc::decodeActiveMlp(std::span<const uint8_t> availSpan, std::vector<uint8_t>& pcmOut,
                                               PcmFormat& formatOut, size_t initialOutSize)
{
    const auto res = m_mlpDecoder.decode(availSpan, pcmOut, formatOut);
    if(res.status == MlpDecodeStatus::NeedsReinit) {
        if(res.bytesConsumed > 0U) {
            consumeEsBytes(res.bytesConsumed);
        }
        m_mlpDecoder.drain(pcmOut, formatOut);
        m_mlpDecoder.reset();
        m_activeStreamId = StreamId::Unknown;
        return (pcmOut.size() > initialOutSize) ? StepResult::ProducedData : StepResult::ContinueLoop;
    }
    if(res.bytesConsumed > 0U) {
        consumeEsBytes(res.bytesConsumed);
    }
    if(res.status == MlpDecodeStatus::Ok) {
        m_consecutiveResyncs = 0;
        return StepResult::ProducedData;
    }
    if(res.status == MlpDecodeStatus::NeedsMoreData) {
        if(m_inputEof || m_pendingReinit) {
            if(!m_drained) {
                m_drained = true;
                m_mlpDecoder.drain(pcmOut, formatOut);
                consumeEsBytes(m_esBuffer.size() - m_esReadPos);
                return (pcmOut.size() > initialOutSize) ? StepResult::ProducedData : StepResult::ContinueLoop;
            }
            consumeEsBytes(m_esBuffer.size() - m_esReadPos);
        }
        else {
            fillElementaryBuffer();
        }
        return StepResult::ContinueLoop;
    }

    const size_t minSkip = (res.bytesConsumed > 0U) ? 0U : 1U;
    if(!handleMidStreamResync(minSkip)) {
        if(m_inputEof || m_pendingReinit) {
            consumeEsBytes(m_esBuffer.size() - m_esReadPos);
        }
        else if(!fillElementaryBuffer()) {
            return StepResult::EndOfStream;
        }
    }
    return StepResult::ContinueLoop;
}

DvdaDisc::StepResult DvdaDisc::ensureDecoderOrResync()
{
    if(ensureActiveDecoder()) {
        return StepResult::ReadyToDecode;
    }
    if(!handleMidStreamResync()) {
        if(m_inputEof || m_pendingReinit) {
            consumeEsBytes(m_esBuffer.size() - m_esReadPos);
        }
        else if(!fillElementaryBuffer()) {
            return StepResult::EndOfStream;
        }
    }
    return StepResult::ContinueLoop;
}

DvdaDisc::StepResult DvdaDisc::stepReadPcm(std::vector<uint8_t>& pcmOut, PcmFormat& formatOut, size_t initialOutSize)
{
    while(!m_inputEof && !m_pendingReinit && (m_esBuffer.size() - m_esReadPos) < kMinEsWatermarkBytes) {
        if(!fillElementaryBuffer()) {
            break;
        }
    }

    if(m_esBuffer.size() == m_esReadPos) {
        return handleEmptyEsBuffer(pcmOut, formatOut, initialOutSize);
    }

    const auto ready = ensureDecoderOrResync();
    if(ready != StepResult::ReadyToDecode) {
        return ready;
    }

    const size_t curAvail = m_esBuffer.size() - m_esReadPos;
    if(curAvail == 0U) {
        return StepResult::ContinueLoop;
    }
    const auto availSpan = std::span<const uint8_t>(m_esBuffer.data() + m_esReadPos, curAvail);

    if(m_activeStreamId == StreamId::Pcm) {
        return decodeActivePcm(availSpan, pcmOut, formatOut);
    }
    if(m_activeStreamId == StreamId::Mlp) {
        return decodeActiveMlp(availSpan, pcmOut, formatOut, initialOutSize);
    }
    return StepResult::EndOfStream;
}

ReadPcmStatus DvdaDisc::readPcm(std::vector<uint8_t>& pcmOut, PcmFormat& formatOut)
{
    if(!m_activeTrackIndex) {
        return ReadPcmStatus::Error;
    }

    const size_t initialOutSize = pcmOut.size();
    while(pcmOut.size() == initialOutSize) {
        const auto step = stepReadPcm(pcmOut, formatOut, initialOutSize);
        if(step == StepResult::ProducedData) {
            return ReadPcmStatus::Data;
        }
        if(step == StepResult::EndOfStream) {
            return ReadPcmStatus::EndOfStream;
        }
    }
    return ReadPcmStatus::Data;
}

} // namespace dvda
