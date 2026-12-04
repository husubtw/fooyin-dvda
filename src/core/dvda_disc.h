#pragma once

#include "core/dvda_cpxm.h"
#include "core/dvda_ifo.h"
#include "core/dvda_lpcm.h"
#include "core/dvda_media.h"
#include "core/dvda_metabase.h"
#include "core/dvda_mlp.h"
#include "core/dvda_ps1.h"
#include "core/dvda_types.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dvda {

struct DiscTrack
{
    SubsongId subsongId{};
    uint32_t trackNumber{0};
    uint8_t dvdaTitleset{0};
    uint8_t dvdaTitle{0};
    uint8_t dvdaTrack{0};
    size_t titlesetIndex{0};
    uint32_t blockFirst{0};
    uint32_t blockLast{0};
    double durationSec{0.0};
    bool isDownmix{false};
    std::optional<DownmixMatrix> downmixMatrix;
    StreamInfo streamInfo;
    std::string title;
    TrackMetadata metadata;

    [[nodiscard]] uint8_t reportedChannels() const noexcept
    {
        return isDownmix ? uint8_t{2} : streamInfo.totalChannels();
    }

    [[nodiscard]] std::string_view codecName() const noexcept
    {
        return streamInfo.codecName();
    }

    [[nodiscard]] static constexpr std::string_view encodingName() noexcept
    {
        return "Lossless";
    }

    [[nodiscard]] uint64_t bitrateKbps() const noexcept
    {
        return (streamInfo.bitrate + 500ULL) / 1000ULL;
    }
};

enum class ReadPcmStatus : uint8_t
{
    Data = 0,
    EndOfStream,
    Error,
};

[[nodiscard]] bool matchesPreferableMode(PreferableMode mode, uint8_t channels, bool downmix, bool canDownmix) noexcept;

class DvdaDisc
{
public:
    DvdaDisc() = default;

    bool openPath(const std::filesystem::path& path, const DecodeOptions& options = DecodeOptions(),
                  const BlockDecryptor* decryptor = nullptr, const MetabaseHook* metabase = nullptr,
                  const OpticalDeviceOps* opticalOps = nullptr);

    bool openIso(std::shared_ptr<RandomAccessStream> isoStream, const DecodeOptions& options = DecodeOptions(),
                 const BlockDecryptor* decryptor = nullptr, const MetabaseHook* metabase = nullptr);

    bool openDirectory(std::unique_ptr<DvdaFileSystem> fs, const DecodeOptions& options = DecodeOptions(),
                       const BlockDecryptor* decryptor = nullptr, const MetabaseHook* metabase = nullptr);

    bool openStandaloneAob(std::shared_ptr<RandomAccessStream> stream, const DecodeOptions& options = DecodeOptions(),
                           const BlockDecryptor* decryptor = nullptr);

    bool openStandaloneMlp(std::shared_ptr<RandomAccessStream> stream, MediaType type,
                           const DecodeOptions& options = DecodeOptions());

    void close();

    [[nodiscard]] bool isOpen() const noexcept
    {
        return m_mediaType != MediaType::Unknown;
    }

    [[nodiscard]] MediaType mediaType() const noexcept
    {
        return m_mediaType;
    }

    [[nodiscard]] const std::vector<DiscTrack>& tracks() const noexcept
    {
        return m_tracks;
    }

    [[nodiscard]] std::optional<size_t> findTrackIndex(SubsongId id) const noexcept;

    [[nodiscard]] const DvdaZone& zone() const noexcept
    {
        return m_zone;
    }

    [[nodiscard]] const DvdaFileSystem* fileSystem() const noexcept
    {
        return m_fs.get();
    }

    [[nodiscard]] bool isOpticalDisc() const noexcept
    {
        return m_isOpticalDisc;
    }

    [[nodiscard]] ProtectionType protectionType() const noexcept
    {
        return m_protectionType;
    }

    [[nodiscard]] std::string_view lastError() const noexcept
    {
        return m_lastError;
    }

    [[nodiscard]] bool hasMetabase() const noexcept
    {
        return m_ownedMetabase.isOpen();
    }

    [[nodiscard]] const DvdaMetabase* metabase() const noexcept
    {
        return m_ownedMetabase.isOpen() ? &m_ownedMetabase : nullptr;
    }

    [[nodiscard]] TrackMetadata readTrackMetadata(SubsongId id) const;
    [[nodiscard]] bool writeTrackMetadata(SubsongId id, const TrackMetadata& metadata);
    [[nodiscard]] std::optional<std::vector<uint8_t>> readCover(AlbumArtId artId) const;
    [[nodiscard]] bool writeCover(AlbumArtId artId, std::span<const uint8_t> data);
    [[nodiscard]] bool writeCovers(std::span<const CoverWrite> covers);

    bool startTrack(size_t trackIndex);
    ReadPcmStatus readPcm(std::vector<uint8_t>& pcmOut, PcmFormat& formatOut);
    bool seek(double positionSeconds);
    void stop();

    [[nodiscard]] bool canSeek() const noexcept;
    [[nodiscard]] std::optional<PcmFormat> activeFormat() const;
    [[nodiscard]] uint64_t currentBitrateKbps() const noexcept;

private:
    struct StandaloneTrackSpan
    {
        uint32_t blockFirst{0};
        uint32_t blockLast{0};
        double durationSec{0.0};
    };

    struct ZoneTrackCoords
    {
        size_t titlesetIndex{0};
        size_t titleIndex{0};
        size_t trackIndex{0};
    };

    enum class StepResult : uint8_t
    {
        ProducedData = 0,
        ReadyToDecode,
        ContinueLoop,
        EndOfStream,
    };

    struct OpenOpticalMeta
    {
        bool isOpticalDisc{false};
        ProtectionType protection{ProtectionType::Unprotected};
    };

    bool initOwnedCpxm(const std::filesystem::path& path, const DvdaFileSystem* fs,
                       const FirstAobSectorReader& aobReader, const OpticalDeviceOps* opticalOps,
                       const BlockDecryptor*& activeDecryptor, OpenOpticalMeta& optical);
    [[nodiscard]] const MetabaseHook* resolveActiveMetabase(const DecodeOptions& options,
                                                            const MetabaseHook* externalMetabase);
    bool openPathIfo(const std::filesystem::path& path, const DecodeOptions& options, const BlockDecryptor* decryptor,
                     const MetabaseHook* metabase, const OpticalDeviceOps* opticalOps);
    bool openPathAob(const std::filesystem::path& path, const DecodeOptions& options, const BlockDecryptor* decryptor,
                     const OpticalDeviceOps* opticalOps);
    bool openDirectoryInternal(std::unique_ptr<DvdaFileSystem> fs, const DecodeOptions& options,
                               const BlockDecryptor* decryptor, const MetabaseHook* metabase, OpenOpticalMeta optical);
    bool openStandaloneAobInternal(std::shared_ptr<RandomAccessStream> stream, const DecodeOptions& options,
                                   const BlockDecryptor* decryptor, OpenOpticalMeta optical);

    bool enumerateZoneTracks(const DecodeOptions& options, const MetabaseHook* metabase);
    void enumerateZonePass(bool downmix, const DecodeOptions& options, const MetabaseHook* metabase,
                           uint32_t& nextTrackNum);
    void tryAddZoneTrack(ZoneTrackCoords coords, bool downmix, const DecodeOptions& options,
                         const MetabaseHook* metabase, uint32_t& nextTrackNum);
    std::optional<StreamInfo> probeZoneTrack(size_t titlesetIndex, BlockReadRequest range);
    void addStandaloneTrackPair(const StreamInfo& info, StandaloneTrackSpan span, const DecodeOptions& options);

    void resetDecoderState();
    bool fillElementaryBuffer();
    bool fillZoneBlocks();
    bool fillStandaloneAobBlocks();
    bool fillStandaloneMlpBytes();
    void performTrackTailLookahead();
    bool ensureActiveDecoder();
    bool handleMidStreamResync(size_t minSkipOffset = 1U);
    void consumeEsBytes(size_t count);

    StepResult handleEmptyEsBuffer(std::vector<uint8_t>& pcmOut, PcmFormat& formatOut, size_t initialOutSize);
    StepResult ensureDecoderOrResync();
    StepResult decodeActivePcm(std::span<const uint8_t> availSpan, std::vector<uint8_t>& pcmOut, PcmFormat& formatOut);
    StepResult decodeActiveMlp(std::span<const uint8_t> availSpan, std::vector<uint8_t>& pcmOut, PcmFormat& formatOut,
                               size_t initialOutSize);
    StepResult stepReadPcm(std::vector<uint8_t>& pcmOut, PcmFormat& formatOut, size_t initialOutSize);

    MediaType m_mediaType{MediaType::Unknown};
    std::unique_ptr<DvdaFileSystem> m_fs;
    std::shared_ptr<RandomAccessStream> m_standaloneStream;
    DvdaZone m_zone;
    CpxmContext m_ownedCpxm;
    DvdaMetabase m_ownedMetabase;
    const BlockDecryptor* m_decryptor{nullptr};
    bool m_isOpticalDisc{false};
    ProtectionType m_protectionType{ProtectionType::Unprotected};
    std::string m_lastError;
    std::vector<DiscTrack> m_tracks;

    // Active decode session state
    std::optional<size_t> m_activeTrackIndex;
    uint32_t m_currentBlock{0};
    bool m_inputEof{false};
    bool m_tailLookaheadDone{false};
    bool m_pendingReinit{false};
    bool m_drained{false};
    uint32_t m_consecutiveResyncs{0};

    Ps1HeaderInfo m_activePs1Header;
    std::vector<uint8_t> m_esBuffer;
    size_t m_esReadPos{0};
    std::vector<uint8_t> m_blockScratch;

    LpcmDecoder m_lpcmDecoder;
    MlpDecoder m_mlpDecoder;
    StreamId m_activeStreamId{StreamId::Unknown};
};

} // namespace dvda
