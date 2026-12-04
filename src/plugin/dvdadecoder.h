#pragma once

#include "core/dvda_disc.h"
#include "plugin/qiodevice_media.h"

#include <core/engine/audioinput.h>

#include <QString>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <vector>

namespace Fooyin {
class SettingsManager;

namespace Dvda {
class DvdaDecoder final : public AudioDecoder
{
public:
    explicit DvdaDecoder(SettingsManager* settings, QString centralMetabaseDirOverride = {});
    ~DvdaDecoder() override;

    [[nodiscard]] QStringList extensions() const override;
    [[nodiscard]] QStringList preferredExtensions() const override;
    [[nodiscard]] bool isSeekable() const override;
    [[nodiscard]] bool allowsConcurrentDecoding() const override;
    [[nodiscard]] int bitrate() const override;

    std::optional<AudioFormat> init(const AudioSource& source, const Track& track, DecoderOptions options) override;
    void start() override;
    void stop() override;
    void seek(uint64_t pos) override;

    ReadResult readAudio(size_t bytes) override;
    AudioBuffer readBuffer(size_t bytes) override;

protected:
    void interruptRead() override;

private:
    struct PendingChunk
    {
        AudioFormat format;
        std::vector<uint8_t> data;
        size_t offset{0};
    };

    [[nodiscard]] std::optional<size_t> resolveTrackIndex(const Track& track) const;
    [[nodiscard]] bool isAborted() const noexcept;
    [[nodiscard]] uint64_t currentTimestampMs() const noexcept;
    void appendPendingChunk(const AudioFormat& chunkFormat, std::vector<uint8_t>&& chunkData);
    void consumeFrontChunk(size_t count);

    SettingsManager* m_settings{nullptr};
    QString m_centralMetabaseDirOverride;
    std::shared_ptr<std::atomic<bool>> m_abortFlag;

    ::dvda::DvdaDisc m_disc;
    std::shared_ptr<QIODeviceMedia> m_media;
    AudioFormat m_format;
    bool m_isOpticalDisc{false};
    std::atomic<int> m_bitrate{0};

    std::deque<PendingChunk> m_chunks;

    uint64_t m_seekBaseMs{0};
    uint64_t m_decodedFrames{0};
    bool m_eof{false};
};
} // namespace Dvda
} // namespace Fooyin
