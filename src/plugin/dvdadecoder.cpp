#include "plugin/dvdadecoder.h"

#include "plugin/dvdasettings.h"

#include <QFile>

#include <algorithm>
#include <cstring>
#include <limits>
#include <utility>

using namespace Qt::StringLiterals;

namespace Fooyin::Dvda {
DvdaDecoder::DvdaDecoder(SettingsManager* settings, QString centralMetabaseDirOverride)
    : m_settings{settings}
    , m_centralMetabaseDirOverride{std::move(centralMetabaseDirOverride)}
    , m_abortFlag{std::make_shared<std::atomic<bool>>(false)}
{ }

DvdaDecoder::~DvdaDecoder()
{
    stop();
}

QStringList DvdaDecoder::extensions() const
{
    return supportedExtensions();
}

QStringList DvdaDecoder::preferredExtensions() const
{
    return supportedExtensions();
}

bool DvdaDecoder::isSeekable() const
{
    return m_disc.canSeek();
}

bool DvdaDecoder::allowsConcurrentDecoding() const
{
    return !m_isOpticalDisc;
}

int DvdaDecoder::bitrate() const
{
    return m_bitrate.load(std::memory_order_relaxed);
}

bool DvdaDecoder::isAborted() const noexcept
{
    return abortToken().stop_requested() || (m_abortFlag && m_abortFlag->load(std::memory_order_acquire));
}

std::optional<size_t> DvdaDecoder::resolveTrackIndex(const Track& track) const
{
    if(const auto subsongId = subsongIdFromTrack(track)) {
        // Never fall back to track.subsong() when an explicit _DVDA_SUBSONG_ID is present,
        // preventing silently playing the wrong shifted track after filter changes.
        return m_disc.findTrackIndex(*subsongId);
    }

    const int subsong = track.subsong();
    if(subsong >= 0 && static_cast<size_t>(subsong) < m_disc.tracks().size()) {
        return static_cast<size_t>(subsong);
    }
    return std::nullopt;
}

std::optional<AudioFormat> DvdaDecoder::init(const AudioSource& source, const Track& track, DecoderOptions /*options*/)
{
    stop();

    if(abortToken().stop_requested()) {
        return std::nullopt;
    }

    m_abortFlag->store(false, std::memory_order_release);

    const std::string encodedPath = QFile::encodeName(source.filepath).toStdString();
    const auto mediaType          = ::dvda::detectMediaTypeByPath(encodedPath);
    if(mediaType == ::dvda::MediaType::Unknown) {
        return std::nullopt;
    }

    auto opts = loadDecodeOptions(m_settings, source.filepath, m_centralMetabaseDirOverride);
    if(subsongIdFromTrack(track).has_value()) {
        // Existing playlist tracks carry _DVDA_SUBSONG_ID; disable enumeration filters so
        // previously added tracks remain playable after filter settings change (SPEC D3).
        opts.preferableMode   = ::dvda::PreferableMode::None;
        opts.noDownmixes      = false;
        opts.noShortTracks    = false;
        opts.noUntaggedTracks = false;
    }
    auto opened = openDvdaDiscForSource(m_disc, source, mediaType, opts, abortToken(), m_abortFlag);
    if(!opened.ok) {
        if(!m_disc.lastError().empty()) {
            qCWarning(DVDA) << "Failed to open DVD-Audio decoder source" << source.filepath << ":"
                            << QString::fromUtf8(m_disc.lastError());
        }
        else {
            qCDebug(DVDA) << "Decoder rejected non-DVD-Audio source:" << source.filepath;
        }
        return std::nullopt;
    }

    m_media         = std::move(opened.media);
    m_isOpticalDisc = m_disc.isOpticalDisc();

    const auto trackIdx = resolveTrackIndex(track);
    if(!trackIdx || !m_disc.startTrack(*trackIdx)) {
        qCWarning(DVDA) << "Failed to select DVD-Audio subsong" << track.subsong() << "in" << source.filepath;
        stop();
        return std::nullopt;
    }

    const auto pcmFormat = m_disc.activeFormat();
    if(!pcmFormat) {
        stop();
        return std::nullopt;
    }

    const AudioFormat audioFmt = toFooyinAudioFormat(*pcmFormat);
    if(!audioFmt.isValid()) {
        stop();
        return std::nullopt;
    }

    m_format = audioFmt;
    m_bitrate.store(static_cast<int>(m_disc.currentBitrateKbps()), std::memory_order_relaxed);
    m_seekBaseMs    = 0;
    m_decodedFrames = 0;
    m_eof           = false;

    qCDebug(DVDA) << "Initialised DVD-Audio decoder for" << source.filepath << "subsong" << *trackIdx
                  << "format:" << m_format.prettyFormat() << "layout:" << m_format.prettyChannelLayout()
                  << "optical:" << m_isOpticalDisc;
    return m_format;
}

void DvdaDecoder::start() { }

void DvdaDecoder::stop()
{
    m_disc.close();
    m_media.reset();
    m_chunks.clear();
    m_format        = {};
    m_isOpticalDisc = false;
    m_bitrate.store(0, std::memory_order_relaxed);
    m_seekBaseMs    = 0;
    m_decodedFrames = 0;
    m_eof           = false;
}

void DvdaDecoder::seek(uint64_t pos)
{
    if(!m_disc.isOpen() || isAborted()) {
        return;
    }

    m_chunks.clear();
    m_eof = false;

    if(m_disc.seek(static_cast<double>(pos) / 1000.0)) {
        m_seekBaseMs    = pos;
        m_decodedFrames = 0;
    }
}

void DvdaDecoder::interruptRead()
{
    if(m_abortFlag) {
        m_abortFlag->store(true, std::memory_order_release);
    }
}

uint64_t DvdaDecoder::currentTimestampMs() const noexcept
{
    const int rate = m_format.sampleRate();
    if(rate <= 0) {
        return m_seekBaseMs;
    }
    return m_seekBaseMs + ((m_decodedFrames * 1000ULL) / static_cast<uint64_t>(rate));
}

void DvdaDecoder::appendPendingChunk(const AudioFormat& chunkFormat, std::vector<uint8_t>&& chunkData)
{
    if(chunkData.empty() || !chunkFormat.isValid()) {
        return;
    }
    if(!m_chunks.empty() && m_chunks.back().format == chunkFormat) {
        auto& dst = m_chunks.back().data;
        dst.insert(dst.end(), chunkData.begin(), chunkData.end());
        return;
    }
    m_chunks.push_back(PendingChunk{.format = chunkFormat, .data = std::move(chunkData), .offset = 0});
}

void DvdaDecoder::consumeFrontChunk(size_t count)
{
    if(m_chunks.empty()) {
        return;
    }
    auto& front = m_chunks.front();
    front.offset += count;
    if(front.offset >= front.data.size()) {
        m_chunks.pop_front();
        return;
    }
    if(front.offset >= 65536U) {
        const size_t remaining = front.data.size() - front.offset;
        std::memmove(front.data.data(), front.data.data() + front.offset, remaining);
        front.data.resize(remaining);
        front.offset = 0;
    }
}

AudioDecoder::ReadResult DvdaDecoder::readAudio(size_t bytes)
{
    if(!m_disc.isOpen() || !m_format.isValid() || isAborted()) {
        return ReadResult::endOfStream();
    }
    if(bytes == 0U) {
        return ReadResult::errorResult(u"Requested zero bytes from DVD-Audio decoder"_s);
    }

    const auto frontAvailable = [this] {
        return m_chunks.empty() ? size_t{0} : (m_chunks.front().data.size() - m_chunks.front().offset);
    };

    const AudioFormat activeFmt = m_chunks.empty() ? m_format : m_chunks.front().format;
    const int bytesPerFrame     = activeFmt.bytesPerFrame();
    if(bytesPerFrame <= 0) {
        return ReadResult::errorResult(u"Invalid DVD-Audio PCM frame size"_s);
    }

    const auto frameBytes    = static_cast<size_t>(bytesPerFrame);
    const size_t cappedBytes = std::min(bytes, static_cast<size_t>(std::numeric_limits<int>::max()));
    if(cappedBytes < frameBytes) {
        return ReadResult::errorResult(u"Requested byte count is smaller than one PCM frame"_s);
    }
    const size_t requestedBytes = cappedBytes - (cappedBytes % frameBytes);

    while(!m_eof && m_chunks.size() <= 1U && frontAvailable() < requestedBytes) {
        if(isAborted()) {
            break;
        }

        std::vector<uint8_t> chunk;
        ::dvda::PcmFormat chunkPcmFmt;
        const auto status = m_disc.readPcm(chunk, chunkPcmFmt);
        if(status == ::dvda::ReadPcmStatus::Error) {
            return ReadResult::errorResult(u"DVD-Audio decode error"_s);
        }
        if(status == ::dvda::ReadPcmStatus::EndOfStream) {
            m_eof = true;
            break;
        }

        if(!chunk.empty()) {
            m_bitrate.store(static_cast<int>(m_disc.currentBitrateKbps()), std::memory_order_relaxed);
            const AudioFormat chunkAudioFmt = toFooyinAudioFormat(chunkPcmFmt);
            appendPendingChunk(chunkAudioFmt.isValid() ? chunkAudioFmt : m_format, std::move(chunk));
        }
    }

    if(m_chunks.empty()) {
        return ReadResult::endOfStream();
    }

    const AudioFormat outFormat = m_chunks.front().format;
    if(outFormat != m_format) {
        m_seekBaseMs    = currentTimestampMs();
        m_decodedFrames = 0;
        m_format        = outFormat;
    }

    const int outFrameBytes = outFormat.bytesPerFrame();
    if(outFrameBytes <= 0) {
        return ReadResult::errorResult(u"Invalid DVD-Audio PCM frame size"_s);
    }

    const auto outFrameSz = static_cast<size_t>(outFrameBytes);
    if(cappedBytes < outFrameSz) {
        return ReadResult::errorResult(u"Requested byte count is smaller than one PCM frame"_s);
    }
    const size_t maxBytes = cappedBytes - (cappedBytes % outFrameSz);
    const size_t avail    = frontAvailable();
    const size_t emitSize = (std::min(avail, maxBytes) / outFrameSz) * outFrameSz;
    if(emitSize == 0U) {
        return ReadResult::endOfStream();
    }

    const uint64_t startMs = currentTimestampMs();
    AudioBuffer buffer{m_chunks.front().data.data() + m_chunks.front().offset, emitSize, outFormat, startMs};
    consumeFrontChunk(emitSize);

    m_decodedFrames += emitSize / outFrameSz;
    return ReadResult::data(std::move(buffer));
}

AudioBuffer DvdaDecoder::readBuffer(size_t bytes)
{
    auto result = readAudio(bytes);
    return result.status == ReadStatus::DecodedAudio ? std::move(result.buffer) : AudioBuffer{};
}
} // namespace Fooyin::Dvda
