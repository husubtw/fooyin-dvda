#include "plugin/qiodevice_media.h"

#include "plugin/dvdasettings.h"

#include <algorithm>
#include <filesystem>
#include <limits>
#include <utility>

namespace Fooyin::Dvda {
namespace {
void rewindDeviceIfPossible(QIODevice* device)
{
    if(device && device->isOpen() && !device->isSequential()) {
        device->seek(0);
    }
}

bool fileExistsOnDisk(const std::filesystem::path& path)
{
    if(path.empty()) {
        return false;
    }
    std::error_code ec;
    return std::filesystem::exists(path, ec) && !ec;
}
} // namespace

QIODeviceMedia::QIODeviceMedia(QIODevice* device, std::stop_token cancelToken,
                               std::shared_ptr<std::atomic<bool>> abortFlag)
    : m_device{device}
    , m_cancelToken{std::move(cancelToken)}
    , m_abortFlag{std::move(abortFlag)}
{ }

void QIODeviceMedia::setCancellationToken(std::stop_token token)
{
    m_cancelToken = std::move(token);
}

bool QIODeviceMedia::isCancelled() const noexcept
{
    return m_cancelToken.stop_requested() || (m_abortFlag && m_abortFlag->load(std::memory_order_acquire));
}

uint64_t QIODeviceMedia::size() const
{
    if(!m_device || !m_device->isOpen()) {
        return 0ULL;
    }
    const qint64 devSize = m_device->size();
    return devSize > 0 ? static_cast<uint64_t>(devSize) : 0ULL;
}

bool QIODeviceMedia::canSeek() const
{
    return m_device != nullptr && m_device->isOpen() && !m_device->isSequential();
}

bool QIODeviceMedia::seek(uint64_t offset)
{
    if(isCancelled() || !canSeek()) {
        return false;
    }
    if(offset > size() || offset > static_cast<uint64_t>(std::numeric_limits<qint64>::max())) {
        return false;
    }
    return m_device->seek(static_cast<qint64>(offset));
}

uint64_t QIODeviceMedia::tell() const
{
    if(!m_device || !m_device->isOpen()) {
        return 0ULL;
    }
    const qint64 pos = m_device->pos();
    return pos > 0 ? static_cast<uint64_t>(pos) : 0ULL;
}

size_t QIODeviceMedia::read(std::span<uint8_t> buffer)
{
    if(buffer.empty() || isCancelled() || !m_device || !m_device->isOpen()) {
        return 0U;
    }

    size_t totalRead{0};
    while(totalRead < buffer.size()) {
        if(isCancelled()) {
            break;
        }
        const size_t remaining = buffer.size() - totalRead;
        const auto chunkLen
            = static_cast<qint64>(std::min<size_t>(remaining, static_cast<size_t>(std::numeric_limits<qint64>::max())));
        const qint64 got = m_device->read(reinterpret_cast<char*>(buffer.data() + totalRead), chunkLen);
        if(got <= 0) {
            break;
        }
        totalRead += static_cast<size_t>(got);
    }
    return totalRead;
}

SourceOpenResult openDvdaDiscForSource(::dvda::DvdaDisc& disc, const AudioSource& source, ::dvda::MediaType mediaType,
                                       const ::dvda::DecodeOptions& options, std::stop_token cancelToken,
                                       std::shared_ptr<std::atomic<bool>> abortFlag)
{
    const bool hasOpenDevice      = (source.device != nullptr && source.device->isOpen());
    ::dvda::DecodeOptions effOpts = options;
    effOpts.cancelCheck           = [cancelToken, abortFlag] {
        return cancelToken.stop_requested() || (abortFlag && abortFlag->load(std::memory_order_acquire));
    };

    switch(mediaType) {
        case ::dvda::MediaType::Iso: {
            if(hasOpenDevice) {
                auto media
                    = std::make_shared<QIODeviceMedia>(source.device, std::move(cancelToken), std::move(abortFlag));
                if(disc.openIso(media, effOpts)) {
                    return {.ok = true, .media = std::move(media)};
                }
                rewindDeviceIfPossible(source.device);
                return {};
            }
            return {.ok = disc.openPath(effOpts.sourcePath, effOpts), .media = nullptr};
        }
        case ::dvda::MediaType::Ifo: {
            const bool ok = disc.openPath(effOpts.sourcePath, effOpts);
            if(!ok) {
                rewindDeviceIfPossible(source.device);
            }
            return {.ok = ok, .media = nullptr};
        }
        case ::dvda::MediaType::Aob: {
            if(hasOpenDevice && !fileExistsOnDisk(effOpts.sourcePath)) {
                auto media
                    = std::make_shared<QIODeviceMedia>(source.device, std::move(cancelToken), std::move(abortFlag));
                if(disc.openStandaloneAob(media, effOpts)) {
                    return {.ok = true, .media = std::move(media)};
                }
                rewindDeviceIfPossible(source.device);
                return {};
            }
            const bool ok = disc.openPath(effOpts.sourcePath, effOpts);
            if(!ok) {
                rewindDeviceIfPossible(source.device);
            }
            return {.ok = ok, .media = nullptr};
        }
        case ::dvda::MediaType::Mlp:
        case ::dvda::MediaType::Thd: {
            if(hasOpenDevice) {
                auto media
                    = std::make_shared<QIODeviceMedia>(source.device, std::move(cancelToken), std::move(abortFlag));
                if(disc.openStandaloneMlp(media, mediaType, effOpts)) {
                    return {.ok = true, .media = std::move(media)};
                }
                rewindDeviceIfPossible(source.device);
                return {};
            }
            return {.ok = disc.openPath(effOpts.sourcePath, effOpts), .media = nullptr};
        }
        case ::dvda::MediaType::Unknown:
        default:
            return {};
    }
}
} // namespace Fooyin::Dvda
