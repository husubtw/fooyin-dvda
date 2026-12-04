#pragma once

#include "core/dvda_types.h"

#include <core/engine/audioformat.h>
#include <utils/settings/settingsentry.h>

#include <QLoggingCategory>
#include <QObject>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <optional>

Q_DECLARE_LOGGING_CATEGORY(DVDA)

namespace Fooyin {
class SettingsManager;
class Track;

namespace Settings::Dvda {
Q_NAMESPACE

// Must stay an unscoped uint32_t enum: SettingsManager::findType<key>() applies `key & 0xF0000000` and
// QMetaEnum/Q_ENUM_NS lookups (matches upstream fooyin plugin settings definitions, e.g. openmptdefs.h).
enum DvdaSettings : uint32_t // NOLINT(cppcoreguidelines-use-enum-class)
{
    PreferableMode   = 1U | Type::Int,
    NoDownmixes      = 2U | Type::Bool,
    NoShortTracks    = 3U | Type::Bool,
    NoUntaggedTracks = 4U | Type::Bool,
    StoreTagsWithIso = 5U | Type::Bool,
    Trace            = 6U | Type::Bool,
};
Q_ENUM_NS(DvdaSettings)
} // namespace Settings::Dvda

namespace Dvda {
inline constexpr auto SubsongIdProperty = "_DVDA_SUBSONG_ID";

void registerSettings(SettingsManager* settings, const QObject* subscriber = nullptr);
void unregisterSettings(SettingsManager* settings, const QObject* subscriber);
void resetSettings(SettingsManager* settings);
void applyTraceSetting(bool enabled);

[[nodiscard]] QStringList supportedExtensions();
[[nodiscard]] ::dvda::DecodeOptions loadDecodeOptions(const SettingsManager* settings, const QString& sourceFilepath,
                                                      const QString& centralMetabaseDirOverride = {});

[[nodiscard]] QString formatSubsongId(::dvda::SubsongId id);
[[nodiscard]] std::optional<::dvda::SubsongId> parseSubsongId(const QString& hexValue);
[[nodiscard]] std::optional<::dvda::SubsongId> subsongIdFromTrack(const Track& track);

[[nodiscard]] AudioFormat::ChannelPosition toFooyinChannelPosition(::dvda::ChannelPosition pos) noexcept;
[[nodiscard]] SampleFormat toFooyinSampleFormat(::dvda::SampleFormat fmt) noexcept;
[[nodiscard]] AudioFormat toFooyinAudioFormat(const ::dvda::PcmFormat& pcmFormat);
} // namespace Dvda
} // namespace Fooyin
