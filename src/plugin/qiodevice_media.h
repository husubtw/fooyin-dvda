#pragma once

#include "core/dvda_disc.h"
#include "core/dvda_media.h"

#include <core/engine/audioinput.h>

#include <QIODevice>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <stop_token>

namespace Fooyin::Dvda {
class QIODeviceMedia final : public ::dvda::RandomAccessStream
{
public:
    explicit QIODeviceMedia(QIODevice* device, std::stop_token cancelToken = {},
                            std::shared_ptr<std::atomic<bool>> abortFlag = {});
    ~QIODeviceMedia() override = default;

    QIODeviceMedia(const QIODeviceMedia&)            = delete;
    QIODeviceMedia& operator=(const QIODeviceMedia&) = delete;
    QIODeviceMedia(QIODeviceMedia&&)                 = delete;
    QIODeviceMedia& operator=(QIODeviceMedia&&)      = delete;

    void setCancellationToken(std::stop_token token);
    [[nodiscard]] bool isCancelled() const noexcept;

    [[nodiscard]] uint64_t size() const override;
    [[nodiscard]] bool canSeek() const override;
    bool seek(uint64_t offset) override;
    [[nodiscard]] uint64_t tell() const override;
    size_t read(std::span<uint8_t> buffer) override;

private:
    QIODevice* m_device{nullptr};
    std::stop_token m_cancelToken;
    std::shared_ptr<std::atomic<bool>> m_abortFlag;
};

struct SourceOpenResult
{
    bool ok{false};
    std::shared_ptr<QIODeviceMedia> media;
};

SourceOpenResult openDvdaDiscForSource(::dvda::DvdaDisc& disc, const AudioSource& source, ::dvda::MediaType mediaType,
                                       const ::dvda::DecodeOptions& options, std::stop_token cancelToken = {},
                                       std::shared_ptr<std::atomic<bool>> abortFlag = {});
} // namespace Fooyin::Dvda
