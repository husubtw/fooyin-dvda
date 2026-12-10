#pragma once

#include "core/dvda_media.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>

namespace dvda {

struct UdfFileEntry
{
    uint32_t lba{0};
    uint32_t size{0};

    [[nodiscard]] constexpr uint64_t byteOffset() const noexcept
    {
        return static_cast<uint64_t>(lba) * kDvdBlockSize;
    }
};

class UdfFileSystem final : public DvdaFileSystem
{
public:
    [[nodiscard]] static std::unique_ptr<UdfFileSystem> open(std::shared_ptr<RandomAccessStream> isoStream);
    [[nodiscard]] static std::unique_ptr<UdfFileSystem> openBuiltinUdf(std::shared_ptr<RandomAccessStream> isoStream);

    [[nodiscard]] std::unique_ptr<RandomAccessStream> openFile(std::string_view relativePath) const override;
    [[nodiscard]] bool fileExists(std::string_view relativePath) const override;
    [[nodiscard]] std::string volumeId() const override;

    [[nodiscard]] const std::unordered_map<std::string, UdfFileEntry>& entries() const noexcept;

private:
    UdfFileSystem() = default;

    std::shared_ptr<RandomAccessStream> m_isoStream;
    std::unordered_map<std::string, UdfFileEntry> m_entries;
    std::string m_volumeId;
};

} // namespace dvda
