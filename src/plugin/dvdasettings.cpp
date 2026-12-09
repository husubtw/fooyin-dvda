#include "plugin/dvdasettings.h"

#include <core/track.h>
#include <utils/fypaths.h>
#include <utils/settings/settingsmanager.h>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QStandardPaths>

#include <algorithm>
#include <filesystem>

using namespace Qt::StringLiterals;

namespace {
QLoggingCategory& dvdaLoggingCategory()
{
    static QLoggingCategory category("fy.dvda", QtInfoMsg);
    return category;
}

bool envDebugLoggingEnabled()
{
    static const bool enabled = dvdaLoggingCategory().isDebugEnabled();
    return enabled;
}

QString defaultCentralMetabaseDir()
{
    const QString base = Fooyin::Utils::isPortable()
                           ? (QCoreApplication::applicationDirPath() + u"/data"_s)
                           : QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if(base.isEmpty()) {
        return {};
    }
    return QDir::cleanPath(base + QDir::separator() + u"dvda_metabase"_s);
}
} // namespace

const QLoggingCategory& DVDA()
{
    return dvdaLoggingCategory();
}

namespace Fooyin::Dvda {
void applyTraceSetting(bool enabled)
{
    const bool envEnabled = envDebugLoggingEnabled();
    dvdaLoggingCategory().setEnabled(QtDebugMsg, enabled || envEnabled);
}

void registerSettings(SettingsManager* settings, const QObject* subscriber)
{
    if(!settings) {
        return;
    }

    // Snapshot initial QT_LOGGING_RULES debug state before mutating category.
    (void)envDebugLoggingEnabled();

    using namespace Settings::Dvda;

    settings->createSetting<PreferableMode>(0, u"Dvda/PreferableMode"_s);
    settings->createSetting<NoDownmixes>(false, u"Dvda/NoDownmixes"_s);
    settings->createSetting<NoShortTracks>(false, u"Dvda/NoShortTracks"_s);
    settings->createSetting<NoUntaggedTracks>(false, u"Dvda/NoUntaggedTracks"_s);
    settings->createSetting<StoreTagsWithIso>(false, u"Dvda/StoreTagsWithIso"_s);
    settings->createSetting<Trace>(false, u"Dvda/Trace"_s);

    applyTraceSetting(settings->value<Trace>());
    if(subscriber) {
        settings->subscribe<Trace>(subscriber, [](const bool enabled) { applyTraceSetting(enabled); });
    }
}

void unregisterSettings(SettingsManager* settings, const QObject* subscriber)
{
    if(!settings || !subscriber) {
        return;
    }
    settings->unsubscribe<Settings::Dvda::Trace>(subscriber);
}

void resetSettings(SettingsManager* settings)
{
    if(!settings) {
        return;
    }

    using namespace Settings::Dvda;

    settings->reset<PreferableMode>();
    settings->reset<NoDownmixes>();
    settings->reset<NoShortTracks>();
    settings->reset<NoUntaggedTracks>();
    settings->reset<StoreTagsWithIso>();
    settings->reset<Trace>();
}

QStringList supportedExtensions()
{
    static const QStringList exts = {u"iso"_s, u"ifo"_s, u"aob"_s, u"mlp"_s, u"thd"_s};
    return exts;
}

::dvda::DecodeOptions loadDecodeOptions(const SettingsManager* settings, const QString& sourceFilepath,
                                        const QString& centralMetabaseDirOverride)
{
    ::dvda::DecodeOptions opts;
    if(settings) {
        using namespace Settings::Dvda;

        const int rawMode     = std::clamp(settings->value<PreferableMode>(), 0, 2);
        opts.preferableMode   = static_cast<::dvda::PreferableMode>(rawMode);
        opts.noDownmixes      = settings->value<NoDownmixes>();
        opts.noShortTracks    = settings->value<NoShortTracks>();
        opts.noUntaggedTracks = settings->value<NoUntaggedTracks>();
        opts.storeTagsWithIso = settings->value<StoreTagsWithIso>();
        opts.trace            = settings->value<Trace>();
    }

    const QString metabaseDir
        = centralMetabaseDirOverride.isEmpty() ? defaultCentralMetabaseDir() : centralMetabaseDirOverride;
    if(!metabaseDir.isEmpty()) {
        opts.centralMetabaseDir = std::filesystem::path(QFile::encodeName(metabaseDir).toStdString());
    }
    if(!sourceFilepath.isEmpty()) {
        opts.sourcePath = std::filesystem::path(QFile::encodeName(sourceFilepath).toStdString());
    }
    return opts;
}

QString formatSubsongId(::dvda::SubsongId id)
{
    return u"%1"_s.arg(id.raw, 8, 16, QLatin1Char('0'));
}

std::optional<::dvda::SubsongId> parseSubsongId(const QString& hexValue)
{
    const QString trimmed = hexValue.trimmed();
    if(trimmed.isEmpty()) {
        return std::nullopt;
    }

    bool ok{false};
    const uint32_t raw = trimmed.toUInt(&ok, 16);
    if(!ok || raw == 0U) {
        return std::nullopt;
    }
    return ::dvda::SubsongId{.raw = raw};
}

std::optional<::dvda::SubsongId> subsongIdFromTrack(const Track& track)
{
    const auto props = track.extraProperties();
    return parseSubsongId(props.value(QLatin1String{SubsongIdProperty}));
}

AudioFormat::ChannelPosition toFooyinChannelPosition(::dvda::ChannelPosition pos) noexcept
{
    using Src = ::dvda::ChannelPosition;
    using Dst = AudioFormat::ChannelPosition;

    switch(pos) {
        case Src::FrontLeft:
            return Dst::FrontLeft;
        case Src::FrontRight:
            return Dst::FrontRight;
        case Src::FrontCenter:
            return Dst::FrontCenter;
        case Src::LFE:
            return Dst::LFE;
        case Src::BackLeft:
            return Dst::BackLeft;
        case Src::BackRight:
            return Dst::BackRight;
        case Src::FrontLeftOfCenter:
            return Dst::FrontLeftOfCenter;
        case Src::FrontRightOfCenter:
            return Dst::FrontRightOfCenter;
        case Src::BackCenter:
            return Dst::BackCenter;
        case Src::SideLeft:
            return Dst::SideLeft;
        case Src::SideRight:
            return Dst::SideRight;
        case Src::TopCenter:
            return Dst::TopCenter;
        case Src::TopFrontLeft:
            return Dst::TopFrontLeft;
        case Src::TopFrontCenter:
            return Dst::TopFrontCenter;
        case Src::TopFrontRight:
            return Dst::TopFrontRight;
        case Src::TopBackLeft:
            return Dst::TopBackLeft;
        case Src::TopBackCenter:
            return Dst::TopBackCenter;
        case Src::TopBackRight:
            return Dst::TopBackRight;
        case Src::LFE2:
            return Dst::LFE2;
        case Src::TopSideLeft:
            return Dst::TopSideLeft;
        case Src::TopSideRight:
            return Dst::TopSideRight;
        case Src::BottomFrontCenter:
            return Dst::BottomFrontCenter;
        case Src::BottomFrontLeft:
            return Dst::BottomFrontLeft;
        case Src::BottomFrontRight:
            return Dst::BottomFrontRight;
        case Src::UnknownPosition:
        default:
            return Dst::UnknownPosition;
    }
}

SampleFormat toFooyinSampleFormat(::dvda::SampleFormat fmt) noexcept
{
    switch(fmt) {
        case ::dvda::SampleFormat::S16:
            return SampleFormat::S16;
        case ::dvda::SampleFormat::S24In32:
            return SampleFormat::S24In32;
        case ::dvda::SampleFormat::S32:
            return SampleFormat::S32;
        case ::dvda::SampleFormat::Unknown:
        default:
            return SampleFormat::Unknown;
    }
}

AudioFormat toFooyinAudioFormat(const ::dvda::PcmFormat& pcmFormat)
{
    const SampleFormat sampleFmt = toFooyinSampleFormat(pcmFormat.sampleFormat);
    const int sampleRate         = static_cast<int>(pcmFormat.sampleRate);
    const int channels           = static_cast<int>(pcmFormat.channels);

    if(sampleFmt == SampleFormat::Unknown || sampleRate <= 0 || channels <= 0 || channels > AudioFormat::MaxChannels) {
        return {};
    }

    AudioFormat format{sampleFmt, sampleRate, channels};

    AudioFormat::ChannelLayout layout;
    if(pcmFormat.channelLayout.size() == static_cast<size_t>(channels)) {
        layout.reserve(pcmFormat.channelLayout.size());
        for(const auto pos : pcmFormat.channelLayout) {
            layout.push_back(toFooyinChannelPosition(pos));
        }
    }
    else {
        layout = AudioFormat::defaultChannelLayoutForChannelCount(channels);
    }

    if(!layout.empty()) {
        format.setChannelLayout(layout);
    }
    return format;
}
} // namespace Fooyin::Dvda
