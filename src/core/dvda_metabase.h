#pragma once

#include "core/dvda_media.h"
#include "core/dvda_types.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dvda {

enum class AlbumArtId : uint8_t
{
    Other  = 0,
    Icon   = 2,
    Front  = 3,
    Back   = 4,
    Disc   = 6,
    Artist = 8,
};

struct MetaTag
{
    std::string name;
    std::vector<std::string> values;
    std::string rawValue;

    [[nodiscard]] std::string singleValue() const;
};

struct CoverWrite
{
    AlbumArtId artId{AlbumArtId::Other};
    std::span<const uint8_t> data;
};

struct ReplayGainInfo
{
    std::optional<double> trackGainDb;
    std::optional<double> trackPeak;
    std::optional<double> albumGainDb;
    std::optional<double> albumPeak;

    [[nodiscard]] bool empty() const noexcept
    {
        return !trackGainDb && !trackPeak && !albumGainDb && !albumPeak;
    }
};

struct TrackMetadata
{
    std::vector<MetaTag> tags;
    ReplayGainInfo replayGain;

    [[nodiscard]] bool hasMetaTags() const noexcept
    {
        return !tags.empty();
    }

    [[nodiscard]] bool empty() const noexcept
    {
        return tags.empty() && replayGain.empty();
    }

    [[nodiscard]] const MetaTag* findTag(std::string_view name) const noexcept;
    [[nodiscard]] MetaTag* findTag(std::string_view name) noexcept;
    [[nodiscard]] std::string firstValue(std::string_view name) const;
    [[nodiscard]] std::string singleValue(std::string_view name) const;
    void setTag(std::string_view name, std::vector<std::string> values);
    void setTagValue(std::string_view name, std::string value);
    void addTagValue(std::string_view name, std::string value);
    void removeTag(std::string_view name);
};

struct MetabaseOpenOptions
{
    std::filesystem::path centralMetabaseDir;
    std::filesystem::path sourcePath;
    MediaType mediaType{MediaType::Unknown};
    bool storeTagsWithIso{false};
};

class DvdaMetabase final : public MetabaseHook
{
public:
    DvdaMetabase();
    ~DvdaMetabase() override;

    DvdaMetabase(const DvdaMetabase&)            = delete;
    DvdaMetabase& operator=(const DvdaMetabase&) = delete;
    DvdaMetabase(DvdaMetabase&&)                 = delete;
    DvdaMetabase& operator=(DvdaMetabase&&)      = delete;

    [[nodiscard]] static std::string computeMd5Hex(std::span<const uint8_t> data);
    [[nodiscard]] static std::string computeDiscStoreId(const DvdaFileSystem& fs);
    [[nodiscard]] static std::string encodeBase64(std::span<const uint8_t> data);
    [[nodiscard]] static std::optional<std::vector<uint8_t>> decodeBase64(std::string_view encoded);
    [[nodiscard]] static std::string utf2xml(std::string_view input);
    [[nodiscard]] static std::string xml2utf(std::string_view input);
    [[nodiscard]] static bool hasConfiguredPath(const MetabaseOpenOptions& options) noexcept;
    [[nodiscard]] static std::filesystem::path resolveXmlPath(const MetabaseOpenOptions& options,
                                                              std::string_view storeId);

    bool open(const DvdaFileSystem& fs, const MetabaseOpenOptions& options);
    bool openFile(const std::filesystem::path& xmlPath, std::string_view expectedStoreId);
    void close();

    [[nodiscard]] bool isOpen() const noexcept;
    [[nodiscard]] bool canWrite() const noexcept;
    [[nodiscard]] bool hasStoreMismatch() const noexcept;
    [[nodiscard]] const std::string& storeId() const noexcept;
    [[nodiscard]] const std::filesystem::path& xmlPath() const noexcept;

    [[nodiscard]] bool hasTags(SubsongId id) const override;
    [[nodiscard]] std::string titleOverride(SubsongId id) const override;

    [[nodiscard]] TrackMetadata readTrack(SubsongId id) const;
    [[nodiscard]] bool setTrack(SubsongId id, const TrackMetadata& metadata);
    [[nodiscard]] bool writeTrack(SubsongId id, const TrackMetadata& metadata);

    [[nodiscard]] std::optional<std::vector<uint8_t>> readCover(AlbumArtId artId) const;
    [[nodiscard]] bool setCover(AlbumArtId artId, std::span<const uint8_t> data, bool* changedOut = nullptr);
    [[nodiscard]] bool writeCover(AlbumArtId artId, std::span<const uint8_t> data);
    [[nodiscard]] bool writeCovers(std::span<const CoverWrite> covers);

    [[nodiscard]] bool commit();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace dvda
