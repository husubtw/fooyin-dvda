#pragma once

#include "core/dvda_disc.h"
#include "plugin/qiodevice_media.h"

#include <core/engine/audioinput.h>

#include <QString>

#include <memory>
#include <optional>
#include <stop_token>

namespace Fooyin {
class SettingsManager;

namespace Dvda {
class DvdaReader final : public AudioReader,
                         public CancellableReader
{
public:
    explicit DvdaReader(SettingsManager* settings, QString centralMetabaseDirOverride = {});
    ~DvdaReader() override = default;

    void setReadCancellationToken(std::stop_token token) override;

    [[nodiscard]] QStringList extensions() const override;
    [[nodiscard]] QStringList preferredExtensions() const override;
    [[nodiscard]] bool canReadCover() const override;
    [[nodiscard]] bool canWriteCover() const override;
    [[nodiscard]] bool canWriteMetaData() const override;
    [[nodiscard]] int subsongCount() const override;

    bool init(const AudioSource& source) override;
    [[nodiscard]] bool readTrack(const AudioSource& source, Track& track) override;
    [[nodiscard]] QByteArray readCover(const AudioSource& source, const Track& track, Track::Cover cover) override;
    [[nodiscard]] bool writeTrack(const AudioSource& source, const Track& track, WriteOptions options) override;
    [[nodiscard]] bool writeCover(const AudioSource& source, const Track& track, const TrackCovers& covers,
                                  WriteOptions options) override;

private:
    [[nodiscard]] bool canModifyMetabase() const noexcept;
    [[nodiscard]] std::optional<::dvda::SubsongId> resolveTargetSubsongId(const Track& track) const;

    SettingsManager* m_settings{nullptr};
    QString m_centralMetabaseDirOverride;
    std::stop_token m_cancelToken;

    ::dvda::DvdaDisc m_disc;
    std::shared_ptr<QIODeviceMedia> m_media;
    bool m_suppressedSiblingAob{false};
};
} // namespace Dvda
} // namespace Fooyin
