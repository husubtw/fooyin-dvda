#pragma once

#include "core/dvda_media.h"
#include "core/dvda_types.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace dvda {

struct SectorPointer
{
    uint32_t index{0};
    uint32_t first{0};
    uint32_t last{0};
};

struct IfoTrack
{
    uint8_t trackNumber{0};
    uint8_t startIndex{0};
    uint8_t trackType{0};
    int8_t downmixMatrix{-1};
    uint32_t firstPts{0};
    uint32_t lengthPts{0};
    std::vector<SectorPointer> sectorPointers;

    [[nodiscard]] double durationSeconds() const noexcept
    {
        return static_cast<double>(lengthPts) / 90000.0;
    }

    [[nodiscard]] uint32_t firstBlock() const noexcept;
    [[nodiscard]] uint32_t lastBlock() const noexcept;
};

struct IfoTitle
{
    uint8_t titleNumber{0};
    uint8_t trackCount{0};
    uint8_t indexCount{0};
    uint32_t lengthPts{0};
    std::vector<IfoTrack> tracks;

    [[nodiscard]] double durationSeconds() const noexcept
    {
        return static_cast<double>(lengthPts) / 90000.0;
    }
};

struct BlockReadRequest
{
    uint32_t startBlock{0};
    size_t blockCount{0};
};

struct AobSlot
{
    std::string fileName;
    std::unique_ptr<RandomAccessStream> stream;
    uint64_t blockFirst{0};
    uint64_t blockCount{0};
};

class DvdaTitleset
{
public:
    DvdaTitleset() = default;

    bool open(const DvdaFileSystem& fs, uint8_t titlesetNumber);

    [[nodiscard]] bool isOpen() const noexcept
    {
        return m_isOpen;
    }

    [[nodiscard]] bool isAudio() const noexcept
    {
        return m_isAudio;
    }

    [[nodiscard]] uint8_t titlesetNumber() const noexcept
    {
        return m_titlesetNumber;
    }

    [[nodiscard]] uint32_t aobsLastSector() const noexcept
    {
        return m_aobsLastSector;
    }

    [[nodiscard]] const std::vector<IfoTitle>& titles() const noexcept
    {
        return m_titles;
    }

    [[nodiscard]] const DownmixMatrix& downmixMatrix(size_t index) const noexcept
    {
        return m_downmixMatrices[index];
    }

    [[nodiscard]] const std::array<AobSlot, kMaxAobsPerTitleset>& aobs() const noexcept
    {
        return m_aobs;
    }

    size_t readBlocks(BlockReadRequest req, std::span<uint8_t> outBuf, const BlockDecryptor* decryptor = nullptr);

private:
    bool parseAtsi(std::span<const uint8_t> data, const DvdaFileSystem& fs);
    bool parsePgcit(std::span<const uint8_t> pgcitBuf);
    void mapAobs(const DvdaFileSystem& fs);

    bool m_isOpen{false};
    bool m_isAudio{false};
    uint8_t m_titlesetNumber{0};
    uint32_t m_aobsLastSector{0};
    std::array<DownmixMatrix, kDownmixMatrices> m_downmixMatrices{};
    std::array<AobSlot, kMaxAobsPerTitleset> m_aobs{};
    std::vector<IfoTitle> m_titles;
};

class DvdaZone
{
public:
    DvdaZone() = default;

    bool open(const DvdaFileSystem& fs);
    void close();

    [[nodiscard]] bool isOpen() const noexcept
    {
        return m_isOpen;
    }

    [[nodiscard]] uint8_t audioTitlesetCount() const noexcept
    {
        return m_audioTitlesetCount;
    }

    [[nodiscard]] uint8_t videoTitlesetCount() const noexcept
    {
        return m_videoTitlesetCount;
    }

    [[nodiscard]] const std::vector<DvdaTitleset>& titlesets() const noexcept
    {
        return m_titlesets;
    }

    [[nodiscard]] std::vector<DvdaTitleset>& titlesets() noexcept
    {
        return m_titlesets;
    }

    [[nodiscard]] DvdaTitleset* findTitlesetByNumber(uint8_t titlesetNumber) noexcept;
    [[nodiscard]] const DvdaTitleset* findTitlesetByNumber(uint8_t titlesetNumber) const noexcept;

    size_t readBlocks(size_t titlesetIndex, BlockReadRequest req, std::span<uint8_t> outBuf,
                      const BlockDecryptor* decryptor = nullptr);

private:
    bool m_isOpen{false};
    uint8_t m_audioTitlesetCount{0};
    uint8_t m_videoTitlesetCount{0};
    std::vector<DvdaTitleset> m_titlesets;
};

} // namespace dvda
