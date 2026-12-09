#include "core/dvda_media.h"

#include "core/endian.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace dvda {

namespace {

constexpr uint64_t kSacdMtocOffset = 510ULL * kDvdBlockSize; // 0xFF000

std::filesystem::path findCaseInsensitiveChild(const std::filesystem::path& dir, std::string_view targetName)
{
    std::error_code ec;
    if(!std::filesystem::is_directory(dir, ec)) {
        return {};
    }
    const std::string targetUpper = toUpperAscii(targetName);
    for(const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if(ec) {
            break;
        }
        const std::string name = entry.path().filename().string();
        if(toUpperAscii(name) == targetUpper) {
            return entry.path();
        }
    }
    return {};
}

std::vector<std::string> splitPathComponents(std::string_view relPath)
{
    std::vector<std::string> parts;
    size_t pos = 0;
    while(pos < relPath.size()) {
        while(pos < relPath.size() && (relPath[pos] == '/' || relPath[pos] == '\\')) {
            ++pos;
        }
        const size_t start = pos;
        while(pos < relPath.size() && relPath[pos] != '/' && relPath[pos] != '\\') {
            ++pos;
        }
        if(pos > start) {
            parts.emplace_back(relPath.substr(start, pos - start));
        }
    }
    return parts;
}

} // namespace

size_t RandomAccessStream::readExactAt(uint64_t offset, std::span<uint8_t> buffer)
{
    if(buffer.empty()) {
        return 0;
    }
    if(!seek(offset)) {
        return 0;
    }
    size_t total = 0;
    while(total < buffer.size()) {
        const size_t got = read(buffer.subspan(total));
        if(got == 0) {
            break;
        }
        total += got;
    }
    return total;
}

std::optional<std::vector<uint8_t>> RandomAccessStream::readAllBounded(size_t maxBytes)
{
    const uint64_t len = size();
    if(len == 0ULL || len > maxBytes) {
        return std::nullopt;
    }
    std::vector<uint8_t> data(static_cast<size_t>(len));
    if(readExactAt(0, data) != data.size()) {
        return std::nullopt;
    }
    return data;
}

std::optional<std::vector<uint8_t>> DvdaFileSystem::readFileBounded(std::string_view relativePath,
                                                                    size_t maxBytes) const
{
    auto stream = openFile(relativePath);
    if(!stream) {
        return std::nullopt;
    }
    return stream->readAllBounded(maxBytes);
}

FileStream::~FileStream()
{
    close();
}

FileStream::FileStream(FileStream&& other) noexcept
    : m_fd(std::exchange(other.m_fd, -1))
    , m_size(std::exchange(other.m_size, 0))
    , m_pos(std::exchange(other.m_pos, 0))
    , m_cancelCheck(std::move(other.m_cancelCheck))
{ }

FileStream& FileStream::operator=(FileStream&& other) noexcept
{
    if(this != &other) {
        close();
        m_fd          = std::exchange(other.m_fd, -1);
        m_size        = std::exchange(other.m_size, 0);
        m_pos         = std::exchange(other.m_pos, 0);
        m_cancelCheck = std::move(other.m_cancelCheck);
    }
    return *this;
}

void FileStream::close() noexcept
{
    if(m_fd >= 0) {
        ::close(m_fd);
        m_fd = -1;
    }
    m_size        = 0;
    m_pos         = 0;
    m_cancelCheck = {};
}

bool FileStream::isCancelled() const noexcept
{
    return m_cancelCheck && m_cancelCheck();
}

std::unique_ptr<FileStream> FileStream::open(const std::filesystem::path& path, std::function<bool()> cancelCheck)
{
    if(cancelCheck && cancelCheck()) {
        return nullptr;
    }
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if(fd < 0) {
        return nullptr;
    }
    struct stat st{};
    if(::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
        ::close(fd);
        return nullptr;
    }
    auto stream           = std::make_unique<FileStream>();
    stream->m_fd          = fd;
    stream->m_size        = static_cast<uint64_t>(st.st_size);
    stream->m_pos         = 0;
    stream->m_cancelCheck = std::move(cancelCheck);
    return stream;
}

bool FileStream::isOpen() const noexcept
{
    return m_fd >= 0;
}

uint64_t FileStream::size() const
{
    return m_size;
}

bool FileStream::canSeek() const
{
    return m_fd >= 0;
}

bool FileStream::seek(uint64_t offset)
{
    if(m_fd < 0 || offset > m_size) {
        return false;
    }
    m_pos = offset;
    return true;
}

uint64_t FileStream::tell() const
{
    return m_pos;
}

size_t FileStream::read(std::span<uint8_t> buffer)
{
    if(m_fd < 0 || buffer.empty() || m_pos >= m_size || isCancelled()) {
        return 0;
    }
    const uint64_t remaining = m_size - m_pos;
    const auto toRead        = static_cast<size_t>(std::min<uint64_t>(buffer.size(), remaining));
    size_t total             = 0;
    while(total < toRead) {
        if(isCancelled()) {
            break;
        }
        const auto off  = static_cast<off_t>(m_pos + total);
        const ssize_t n = ::pread(m_fd, buffer.data() + total, toRead - total, off);
        if(n < 0) {
            if(errno == EINTR) {
                continue;
            }
            break;
        }
        if(n == 0) {
            break;
        }
        total += static_cast<size_t>(n);
    }
    m_pos += total;
    return total;
}

MemoryStream::MemoryStream(std::vector<uint8_t> data)
    : m_data(std::move(data))
{ }

uint64_t MemoryStream::size() const
{
    return m_data.size();
}

bool MemoryStream::canSeek() const
{
    return true;
}

bool MemoryStream::seek(uint64_t offset)
{
    if(offset > m_data.size()) {
        return false;
    }
    m_pos = offset;
    return true;
}

uint64_t MemoryStream::tell() const
{
    return m_pos;
}

size_t MemoryStream::read(std::span<uint8_t> buffer)
{
    if(buffer.empty() || m_pos >= m_data.size()) {
        return 0;
    }
    const uint64_t remaining = m_data.size() - m_pos;
    const auto toRead        = static_cast<size_t>(std::min<uint64_t>(buffer.size(), remaining));
    std::memcpy(buffer.data(), m_data.data() + m_pos, toRead);
    m_pos += toRead;
    return toRead;
}

SliceStream::SliceStream(std::shared_ptr<RandomAccessStream> parent, StreamSliceRange range)
    : m_parent(std::move(parent))
    , m_baseOffset(range.baseOffset)
    , m_size(range.size)
{
    if(!m_parent || m_baseOffset > m_parent->size()) {
        m_size = 0;
    }
    else {
        m_size = std::min<uint64_t>(m_size, m_parent->size() - m_baseOffset);
    }
}

uint64_t SliceStream::size() const
{
    return m_size;
}

bool SliceStream::canSeek() const
{
    return m_parent && m_parent->canSeek();
}

bool SliceStream::seek(uint64_t offset)
{
    if(offset > m_size) {
        return false;
    }
    m_pos = offset;
    return true;
}

uint64_t SliceStream::tell() const
{
    return m_pos;
}

size_t SliceStream::read(std::span<uint8_t> buffer)
{
    if(!m_parent || buffer.empty() || m_pos >= m_size) {
        return 0;
    }
    const uint64_t remaining = m_size - m_pos;
    const auto toRead        = static_cast<size_t>(std::min<uint64_t>(buffer.size(), remaining));
    const size_t got         = m_parent->readExactAt(m_baseOffset + m_pos, buffer.first(toRead));
    m_pos += got;
    return got;
}

DirectoryFileSystem::DirectoryFileSystem(std::filesystem::path audioTsDir, std::function<bool()> cancelCheck)
    : m_audioTsDir(std::move(audioTsDir))
    , m_cancelCheck(std::move(cancelCheck))
{ }

std::filesystem::path DirectoryFileSystem::resolvePath(std::string_view relativePath) const
{
    const auto parts = splitPathComponents(relativePath);
    if(parts.empty()) {
        return {};
    }

    if(parts.size() == 1) {
        return findCaseInsensitiveChild(m_audioTsDir, parts[0]);
    }

    const std::string firstUpper = toUpperAscii(parts[0]);
    if(firstUpper == "AUDIO_TS") {
        std::filesystem::path cur = m_audioTsDir;
        for(size_t i = 1; i < parts.size(); ++i) {
            cur = findCaseInsensitiveChild(cur, parts[i]);
            if(cur.empty()) {
                return {};
            }
        }
        return cur;
    }

    // Sibling disc root directory (e.g., DVD_RTAV/VR_MANGR.IFO)
    const std::filesystem::path discRoot
        = (toUpperAscii(m_audioTsDir.filename().string()) == "AUDIO_TS") ? m_audioTsDir.parent_path() : m_audioTsDir;
    std::filesystem::path cur = discRoot;
    for(const auto& part : parts) {
        cur = findCaseInsensitiveChild(cur, part);
        if(cur.empty()) {
            return {};
        }
    }
    return cur;
}

std::unique_ptr<RandomAccessStream> DirectoryFileSystem::openFile(std::string_view relativePath) const
{
    if(m_cancelCheck && m_cancelCheck()) {
        return nullptr;
    }
    const auto resolved = resolvePath(relativePath);
    if(resolved.empty()) {
        return nullptr;
    }
    return FileStream::open(resolved, m_cancelCheck);
}

bool DirectoryFileSystem::fileExists(std::string_view relativePath) const
{
    const auto resolved = resolvePath(relativePath);
    if(resolved.empty()) {
        return false;
    }
    std::error_code ec;
    return std::filesystem::is_regular_file(resolved, ec);
}

std::string toUpperAscii(std::string_view input)
{
    std::string out(input);
    for(char& ch : out) {
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    }
    return out;
}

std::string toLowerAscii(std::string_view input)
{
    std::string out(input);
    for(char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

bool isValidAudioTsIfoBasename(std::string_view path)
{
    const std::filesystem::path fsPath(path);
    return toUpperAscii(fsPath.filename().string()) == "AUDIO_TS.IFO";
}

MediaType detectMediaTypeByPath(std::string_view path)
{
    const std::filesystem::path fsPath(path);
    const std::string ext = toLowerAscii(fsPath.extension().string());
    if(ext == ".iso") {
        return MediaType::Iso;
    }
    if(ext == ".ifo") {
        return isValidAudioTsIfoBasename(path) ? MediaType::Ifo : MediaType::Unknown;
    }
    if(ext == ".aob") {
        return MediaType::Aob;
    }
    if(ext == ".mlp") {
        return MediaType::Mlp;
    }
    if(ext == ".thd") {
        return MediaType::Thd;
    }
    return MediaType::Unknown;
}

bool isSacdIso(RandomAccessStream& stream)
{
    if(stream.size() < kSacdMtocOffset + 8ULL) {
        return false;
    }
    std::array<uint8_t, 8> magic{};
    if(stream.readExactAt(kSacdMtocOffset, magic) != magic.size()) {
        return false;
    }
    return matchesAscii(magic, 0, "SACDMTOC");
}

bool hasDvdaAmgiMagic(RandomAccessStream& stream)
{
    if(stream.size() < 12ULL) {
        return false;
    }
    std::array<uint8_t, 12> magic{};
    if(stream.readExactAt(0, magic) != magic.size()) {
        return false;
    }
    return matchesAscii(magic, 0, "DVDAUDIO-AMG");
}

bool hasSiblingAudioTsIfo(const std::filesystem::path& aobPath)
{
    const std::filesystem::path parent = aobPath.parent_path();
    if(parent.empty()) {
        return false;
    }
    return !findCaseInsensitiveChild(parent, "AUDIO_TS.IFO").empty();
}

} // namespace dvda
