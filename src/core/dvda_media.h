#pragma once

#include "core/dvda_types.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dvda {

class RandomAccessStream
{
public:
    virtual ~RandomAccessStream() = default;

    [[nodiscard]] virtual uint64_t size() const    = 0;
    [[nodiscard]] virtual bool canSeek() const     = 0;
    virtual bool seek(uint64_t offset)             = 0;
    [[nodiscard]] virtual uint64_t tell() const    = 0;
    virtual size_t read(std::span<uint8_t> buffer) = 0;

    size_t readExactAt(uint64_t offset, std::span<uint8_t> buffer);
    [[nodiscard]] std::optional<std::vector<uint8_t>> readAllBounded(size_t maxBytes);
};

class FileStream final : public RandomAccessStream
{
public:
    FileStream() = default;
    ~FileStream() override;

    FileStream(const FileStream&)            = delete;
    FileStream& operator=(const FileStream&) = delete;
    FileStream(FileStream&& other) noexcept;
    FileStream& operator=(FileStream&& other) noexcept;

    [[nodiscard]] static std::unique_ptr<FileStream> open(const std::filesystem::path& path,
                                                          std::function<bool()> cancelCheck = {});

    [[nodiscard]] bool isOpen() const noexcept;
    [[nodiscard]] uint64_t size() const override;
    [[nodiscard]] bool canSeek() const override;
    bool seek(uint64_t offset) override;
    [[nodiscard]] uint64_t tell() const override;
    size_t read(std::span<uint8_t> buffer) override;

private:
    void close() noexcept;
    [[nodiscard]] bool isCancelled() const noexcept;

    int m_fd{-1};
    uint64_t m_size{0};
    uint64_t m_pos{0};
    std::function<bool()> m_cancelCheck;
};

class MemoryStream final : public RandomAccessStream
{
public:
    explicit MemoryStream(std::vector<uint8_t> data);

    [[nodiscard]] uint64_t size() const override;
    [[nodiscard]] bool canSeek() const override;
    bool seek(uint64_t offset) override;
    [[nodiscard]] uint64_t tell() const override;
    size_t read(std::span<uint8_t> buffer) override;

private:
    std::vector<uint8_t> m_data;
    uint64_t m_pos{0};
};

struct StreamSliceRange
{
    uint64_t baseOffset{0};
    uint64_t size{0};
};

class SliceStream final : public RandomAccessStream
{
public:
    SliceStream(std::shared_ptr<RandomAccessStream> parent, StreamSliceRange range);

    [[nodiscard]] uint64_t size() const override;
    [[nodiscard]] bool canSeek() const override;
    bool seek(uint64_t offset) override;
    [[nodiscard]] uint64_t tell() const override;
    size_t read(std::span<uint8_t> buffer) override;

private:
    std::shared_ptr<RandomAccessStream> m_parent;
    uint64_t m_baseOffset{0};
    uint64_t m_size{0};
    uint64_t m_pos{0};
};

class DvdaFileSystem
{
public:
    virtual ~DvdaFileSystem() = default;

    [[nodiscard]] virtual std::unique_ptr<RandomAccessStream> openFile(std::string_view relativePath) const = 0;
    [[nodiscard]] virtual bool fileExists(std::string_view relativePath) const                              = 0;
    [[nodiscard]] virtual std::string volumeId() const
    {
        return {};
    }

    [[nodiscard]] std::optional<std::vector<uint8_t>> readFileBounded(std::string_view relativePath,
                                                                      size_t maxBytes) const;
};

class DirectoryFileSystem final : public DvdaFileSystem
{
public:
    explicit DirectoryFileSystem(std::filesystem::path audioTsDir, std::function<bool()> cancelCheck = {});

    [[nodiscard]] std::unique_ptr<RandomAccessStream> openFile(std::string_view relativePath) const override;
    [[nodiscard]] bool fileExists(std::string_view relativePath) const override;

private:
    [[nodiscard]] std::filesystem::path resolvePath(std::string_view relativePath) const;

    std::filesystem::path m_audioTsDir;
    std::function<bool()> m_cancelCheck;
};

[[nodiscard]] std::string toUpperAscii(std::string_view input);
[[nodiscard]] std::string toLowerAscii(std::string_view input);

[[nodiscard]] bool isValidAudioTsIfoBasename(std::string_view path);
[[nodiscard]] MediaType detectMediaTypeByPath(std::string_view path);
[[nodiscard]] bool isSacdIso(RandomAccessStream& stream);
[[nodiscard]] bool hasDvdaAmgiMagic(RandomAccessStream& stream);
[[nodiscard]] bool hasSiblingAudioTsIfo(const std::filesystem::path& aobPath);

} // namespace dvda
