#include "plugin/dvdareader.h"

#include "plugin/dvdasettings.h"

#include <QFile>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace Qt::StringLiterals;

namespace Fooyin::Dvda {
namespace {
constexpr std::string_view kIdentityTagTitleset = "DVDA_TITLESET";
constexpr std::string_view kIdentityTagTitle    = "DVDA_TITLE";
constexpr std::string_view kIdentityTagTrack    = "DVDA_TRACK";

QStringList toQStringList(const std::vector<std::string>& values)
{
    QStringList out;
    out.reserve(static_cast<qsizetype>(values.size()));
    for(const auto& val : values) {
        out.emplace_back(QString::fromUtf8(val));
    }
    return out;
}

std::vector<std::string> toStdStringVector(const QStringList& values)
{
    std::vector<std::string> out;
    out.reserve(static_cast<size_t>(values.size()));
    for(const QString& val : values) {
        if(!val.isEmpty()) {
            out.emplace_back(val.toUtf8().toStdString());
        }
    }
    return out;
}

bool isHandledStandardOrIdentityTag(const std::string& upperName)
{
    return upperName == "TITLE" || upperName == "ARTIST" || upperName == "ALBUM" || upperName == "ALBUM ARTIST"
        || upperName == "ALBUMARTIST" || upperName == "COMPOSER" || upperName == "PERFORMER" || upperName == "GENRE"
        || upperName == "DATE" || upperName == "YEAR" || upperName == "TRACKNUMBER" || upperName == "TRACK"
        || upperName == "TOTALTRACKS" || upperName == "TRACKTOTAL" || upperName == "DISCNUMBER" || upperName == "DISC"
        || upperName == "TOTALDISCS" || upperName == "DISCTOTAL" || upperName == "COMMENT"
        || upperName == kIdentityTagTitleset || upperName == kIdentityTagTitle || upperName == kIdentityTagTrack;
}

bool applyMultiValueStandardTag(std::string_view upper, const QStringList& values, const ::dvda::TrackMetadata& allMeta,
                                Track& track)
{
    if(upper == "ARTIST") {
        track.setArtists(values);
        return true;
    }
    if(upper == "ALBUM ARTIST") {
        track.setAlbumArtists(values);
        return true;
    }
    if(upper == "ALBUMARTIST") {
        if(!allMeta.findTag("ALBUM ARTIST")) {
            track.setAlbumArtists(values);
        }
        return true;
    }
    if(upper == "COMPOSER") {
        track.setComposers(values);
        return true;
    }
    if(upper == "PERFORMER") {
        track.setPerformers(values);
        return true;
    }
    if(upper == "GENRE") {
        track.setGenres(values);
        return true;
    }
    return false;
}

bool applySingleValueStandardTag(std::string_view upper, const QString& value, const ::dvda::TrackMetadata& allMeta,
                                 Track& track)
{
    if(upper == "ALBUM") {
        track.setAlbum(value);
        return true;
    }
    if(upper == "DATE" || (upper == "YEAR" && !allMeta.findTag("DATE"))) {
        track.setDate(value);
        return true;
    }
    if(upper == "YEAR") {
        return true;
    }
    if(upper == "TRACKNUMBER" || (upper == "TRACK" && !allMeta.findTag("TRACKNUMBER"))) {
        track.setTrackNumber(value);
        return true;
    }
    if(upper == "TRACK") {
        return true;
    }
    if(upper == "TOTALTRACKS" || upper == "TRACKTOTAL") {
        track.setTrackTotal(value);
        return true;
    }
    if(upper == "DISCNUMBER" || (upper == "DISC" && !allMeta.findTag("DISCNUMBER"))) {
        track.setDiscNumber(value);
        return true;
    }
    if(upper == "DISC") {
        return true;
    }
    if(upper == "TOTALDISCS" || upper == "DISCTOTAL") {
        track.setDiscTotal(value);
        return true;
    }
    if(upper == "COMMENT") {
        track.setComment(value);
        return true;
    }
    return false;
}

void applyMetaTagToTrack(const ::dvda::MetaTag& tag, const ::dvda::TrackMetadata& allMeta, Track& track)
{
    if(tag.name.empty() || tag.values.empty()) {
        return;
    }

    const std::string upper = ::dvda::toUpperAscii(tag.name);
    if(upper == "TITLE" || upper == kIdentityTagTitleset || upper == kIdentityTagTitle || upper == kIdentityTagTrack) {
        // Title (including downmix suffix) is already computed in DiscTrack::title;
        // DVDA_* identity tags always reflect live disc coordinates.
        return;
    }

    const QStringList values = toQStringList(tag.values);
    if(applyMultiValueStandardTag(upper, values, allMeta, track)) {
        return;
    }
    if(applySingleValueStandardTag(upper, QString::fromUtf8(tag.singleValue()), allMeta, track)) {
        return;
    }
    track.replaceExtraTag(QString::fromUtf8(tag.name), values);
}

void applyReplayGainToTrack(const ::dvda::ReplayGainInfo& rg, Track& track)
{
    if(rg.trackGainDb) {
        track.setRGTrackGain(static_cast<float>(*rg.trackGainDb));
    }
    if(rg.trackPeak) {
        track.setRGTrackPeak(static_cast<float>(*rg.trackPeak));
    }
    if(rg.albumGainDb) {
        track.setRGAlbumGain(static_cast<float>(*rg.albumGainDb));
    }
    if(rg.albumPeak) {
        track.setRGAlbumPeak(static_cast<float>(*rg.albumPeak));
    }
}

void populateStandardTags(const Track& track, ::dvda::TrackMetadata& meta)
{
    if(!track.title().isEmpty()) {
        meta.setTagValue("TITLE", track.title().toUtf8().toStdString());
    }
    if(const auto artists = toStdStringVector(track.artists()); !artists.empty()) {
        meta.setTag("ARTIST", artists);
    }
    if(!track.album().isEmpty()) {
        meta.setTagValue("ALBUM", track.album().toUtf8().toStdString());
    }
    if(const auto albumArtists = toStdStringVector(track.albumArtists()); !albumArtists.empty()) {
        meta.setTag("ALBUM ARTIST", albumArtists);
    }
    if(const auto composers = toStdStringVector(track.composers()); !composers.empty()) {
        meta.setTag("COMPOSER", composers);
    }
    if(const auto performers = toStdStringVector(track.performers()); !performers.empty()) {
        meta.setTag("PERFORMER", performers);
    }
    if(const auto genres = toStdStringVector(track.genres()); !genres.empty()) {
        meta.setTag("GENRE", genres);
    }
    if(!track.date().isEmpty()) {
        meta.setTagValue("DATE", track.date().toUtf8().toStdString());
    }
    else if(track.year() > 0) {
        meta.setTagValue("DATE", std::to_string(track.year()));
    }
    if(!track.trackNumber().isEmpty()) {
        meta.setTagValue("TRACKNUMBER", track.trackNumber().toUtf8().toStdString());
    }
    if(!track.trackTotal().isEmpty()) {
        meta.setTagValue("TOTALTRACKS", track.trackTotal().toUtf8().toStdString());
    }
    if(!track.discNumber().isEmpty()) {
        meta.setTagValue("DISCNUMBER", track.discNumber().toUtf8().toStdString());
    }
    if(!track.discTotal().isEmpty()) {
        meta.setTagValue("TOTALDISCS", track.discTotal().toUtf8().toStdString());
    }
    if(!track.comment().isEmpty()) {
        meta.setTagValue("COMMENT", track.comment().toUtf8().toStdString());
    }
}

::dvda::TrackMetadata buildMetadataFromTrack(const Track& track)
{
    ::dvda::TrackMetadata meta;
    populateStandardTags(track, meta);

    for(const auto& [key, values] : track.extraTags()) {
        const std::string keyUtf8 = key.toUtf8().toStdString();
        const std::string upper   = ::dvda::toUpperAscii(keyUtf8);
        if(upper.empty() || isHandledStandardOrIdentityTag(upper)) {
            continue;
        }
        auto stdValues = toStdStringVector(values);
        if(!stdValues.empty()) {
            meta.setTag(keyUtf8, std::move(stdValues));
        }
    }

    if(track.hasTrackGain()) {
        meta.replayGain.trackGainDb = static_cast<double>(track.rgTrackGain());
    }
    if(track.hasTrackPeak()) {
        meta.replayGain.trackPeak = static_cast<double>(track.rgTrackPeak());
    }
    if(track.hasAlbumGain()) {
        meta.replayGain.albumGainDb = static_cast<double>(track.rgAlbumGain());
    }
    if(track.hasAlbumPeak()) {
        meta.replayGain.albumPeak = static_cast<double>(track.rgAlbumPeak());
    }
    return meta;
}

::dvda::AlbumArtId toAlbumArtId(Track::Cover cover) noexcept
{
    switch(cover) {
        case Track::Cover::Front:
            return ::dvda::AlbumArtId::Front;
        case Track::Cover::Back:
            return ::dvda::AlbumArtId::Back;
        case Track::Cover::Artist:
            return ::dvda::AlbumArtId::Artist;
        case Track::Cover::Other:
        default:
            return ::dvda::AlbumArtId::Other;
    }
}
} // namespace

DvdaReader::DvdaReader(SettingsManager* settings, QString centralMetabaseDirOverride)
    : m_settings{settings}
    , m_centralMetabaseDirOverride{std::move(centralMetabaseDirOverride)}
{ }

void DvdaReader::setReadCancellationToken(std::stop_token token)
{
    m_cancelToken = std::move(token);
    if(m_media) {
        m_media->setCancellationToken(m_cancelToken);
    }
}

QStringList DvdaReader::extensions() const
{
    return supportedExtensions();
}

QStringList DvdaReader::preferredExtensions() const
{
    return supportedExtensions();
}

bool DvdaReader::canReadCover() const
{
    // Fooyin queries this before init(); never gate on m_disc state.
    return true;
}

bool DvdaReader::canWriteCover() const
{
    // Fooyin queries this before init(); standalone formats reject inside writeCover().
    return true;
}

bool DvdaReader::canWriteMetaData() const
{
    // Fooyin queries this before init(); standalone formats reject inside writeTrack().
    return true;
}

int DvdaReader::subsongCount() const
{
    if(m_suppressedSiblingAob) {
        return 0;
    }
    return static_cast<int>(m_disc.tracks().size());
}

bool DvdaReader::init(const AudioSource& source)
{
    m_disc.close();
    m_media.reset();
    m_suppressedSiblingAob = false;

    if(m_cancelToken.stop_requested()) {
        return false;
    }

    const std::string encodedPath = QFile::encodeName(source.filepath).toStdString();
    const auto mediaType          = ::dvda::detectMediaTypeByPath(encodedPath);
    if(mediaType == ::dvda::MediaType::Unknown) {
        return false;
    }

    if(mediaType == ::dvda::MediaType::Aob && ::dvda::hasSiblingAudioTsIfo(std::filesystem::path(encodedPath))) {
        qCDebug(DVDA) << "Suppressing sibling AOB beside AUDIO_TS.IFO:" << source.filepath;
        m_suppressedSiblingAob = true;
        return true;
    }

    const auto opts = loadDecodeOptions(m_settings, source.filepath, m_centralMetabaseDirOverride);
    auto opened     = openDvdaDiscForSource(m_disc, source, mediaType, opts, m_cancelToken);
    if(!opened.ok) {
        if(!m_disc.lastError().empty()) {
            qCWarning(DVDA) << "Failed to open DVD-Audio source" << source.filepath << ":"
                            << QString::fromUtf8(m_disc.lastError());
        }
        else {
            qCDebug(DVDA) << "Rejected non-DVD-Audio source:" << source.filepath;
        }
        return false;
    }

    m_media = std::move(opened.media);
    qCDebug(DVDA) << "Opened DVD-Audio source" << source.filepath << "with" << m_disc.tracks().size() << "subsong(s)";
    return true;
}

bool DvdaReader::readTrack(const AudioSource& /*source*/, Track& track)
{
    if(m_suppressedSiblingAob || !m_disc.isOpen() || m_cancelToken.stop_requested()) {
        return false;
    }

    const int subsong = track.subsong();
    if(subsong < 0 || static_cast<size_t>(subsong) >= m_disc.tracks().size()) {
        return false;
    }

    const auto& dt = m_disc.tracks()[static_cast<size_t>(subsong)];

    track.setOffset(0);
    track.setDuration(static_cast<uint64_t>(std::llround(std::max(0.0, dt.durationSec) * 1000.0)));
    track.setSampleRate(static_cast<int>(dt.streamInfo.group1SampleRate));
    track.setChannels(static_cast<int>(dt.reportedChannels()));
    track.setBitDepth(static_cast<int>(dt.streamInfo.group1Bits));
    track.setBitrate(static_cast<int>(dt.bitrateKbps()));
    track.setCodec(QString::fromUtf8(dt.codecName()));
    track.setEncoding(u"Lossless"_s);
    track.setTrackNumber(QString::number(dt.trackNumber));
    track.setTitle(QString::fromUtf8(dt.title));

    if(m_disc.mediaType() == ::dvda::MediaType::Iso || m_disc.mediaType() == ::dvda::MediaType::Ifo) {
        track.replaceExtraTag(QLatin1String{kIdentityTagTitleset}, QString::number(dt.dvdaTitleset));
        track.replaceExtraTag(QLatin1String{kIdentityTagTitle}, QString::number(dt.dvdaTitle));
        track.replaceExtraTag(QLatin1String{kIdentityTagTrack}, QString::number(dt.dvdaTrack));
    }

    track.setExtraProperty(QLatin1String{SubsongIdProperty}, formatSubsongId(dt.subsongId),
                           Track::ExtraPropertyReloadPolicy::Preserve);

    for(const auto& metaTag : dt.metadata.tags) {
        applyMetaTagToTrack(metaTag, dt.metadata, track);
    }
    applyReplayGainToTrack(dt.metadata.replayGain, track);

    return true;
}

std::optional<::dvda::SubsongId> DvdaReader::resolveTargetSubsongId(const Track& track) const
{
    if(const auto fromProp = subsongIdFromTrack(track)) {
        return fromProp;
    }

    const int subsong = track.subsong();
    if(subsong >= 0 && static_cast<size_t>(subsong) < m_disc.tracks().size()) {
        return m_disc.tracks()[static_cast<size_t>(subsong)].subsongId;
    }
    return std::nullopt;
}

QByteArray DvdaReader::readCover(const AudioSource& /*source*/, const Track& /*track*/, Track::Cover cover)
{
    if(m_suppressedSiblingAob || !m_disc.isOpen() || !m_disc.hasMetabase() || m_cancelToken.stop_requested()) {
        return {};
    }

    const auto artBytes = m_disc.readCover(toAlbumArtId(cover));
    if(!artBytes || artBytes->empty()) {
        return {};
    }

    return QByteArray{reinterpret_cast<const char*>(artBytes->data()), static_cast<qsizetype>(artBytes->size())};
}

bool DvdaReader::canModifyMetabase() const noexcept
{
    if(m_suppressedSiblingAob || !m_disc.isOpen() || m_cancelToken.stop_requested()) {
        return false;
    }
    if(m_disc.mediaType() != ::dvda::MediaType::Iso && m_disc.mediaType() != ::dvda::MediaType::Ifo) {
        return false;
    }
    return m_disc.hasMetabase();
}

bool DvdaReader::writeTrack(const AudioSource& /*source*/, const Track& track, WriteOptions options)
{
    if(!canModifyMetabase()) {
        return false;
    }
    if(!options.testFlag(AudioReader::Metadata)) {
        return false;
    }

    const auto targetId = resolveTargetSubsongId(track);
    if(!targetId) {
        return false;
    }

    if(targetId->isDownmix()) {
        qCDebug(DVDA) << "Skipping metadata XML write for stereo downmix subsong" << formatSubsongId(*targetId);
        return true;
    }

    const ::dvda::TrackMetadata metadata = buildMetadataFromTrack(track);
    return m_disc.writeTrackMetadata(*targetId, metadata);
}

bool DvdaReader::writeCover(const AudioSource& /*source*/, const Track& /*track*/, const TrackCovers& covers,
                            WriteOptions /*options*/)
{
    if(!canModifyMetabase()) {
        return false;
    }

    std::vector<::dvda::CoverWrite> batch;
    batch.reserve(covers.size());
    for(const auto& [coverType, coverImage] : covers) {
        const auto bytes = std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(coverImage.data.constData()),
                                                    static_cast<size_t>(coverImage.data.size()));
        batch.push_back(::dvda::CoverWrite{.artId = toAlbumArtId(coverType), .data = bytes});
    }
    return m_disc.writeCovers(batch);
}
} // namespace Fooyin::Dvda
