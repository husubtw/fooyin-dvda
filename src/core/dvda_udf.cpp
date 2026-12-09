#include "core/dvda_udf.h"

#include "core/endian.h"

#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstdio>
#include <limits>
#include <mutex>
#include <optional>
#include <utility>

extern "C"
{
#include <dvdread/dvd_reader.h>
#include <dvdread/dvd_udf.h>
}

namespace dvda {

namespace {

std::mutex& dvdReadGlobalMutex()
{
    static std::mutex mutex;
    return mutex;
}

void silentDvdLogger(void* /*priv*/, dvd_logger_level_t /*level*/, const char* /*fmt*/, va_list /*args*/) { }

int streamSeekCallback(void* pStream, uint64_t pos)
{
    auto* stream = static_cast<RandomAccessStream*>(pStream);
    if(!stream) {
        return -1;
    }
    return stream->seek(pos) ? 0 : -1;
}

int streamReadCallback(void* pStream, void* buffer, int toRead) // NOLINT(bugprone-easily-swappable-parameters)
{
    auto* stream = static_cast<RandomAccessStream*>(pStream);
    if(!stream || !buffer || toRead < 0) {
        return -1;
    }
    if(toRead == 0) {
        return 0;
    }
    const size_t got = stream->read(std::span<uint8_t>(static_cast<uint8_t*>(buffer), static_cast<size_t>(toRead)));
    return static_cast<int>(got);
}

struct DvdReaderDeleter
{
    void operator()(dvd_reader_t* reader) const noexcept
    {
        if(reader) {
            DVDClose(reader);
        }
    }
};

using ScopedDvdReader = std::unique_ptr<dvd_reader_t, DvdReaderDeleter>;

std::optional<UdfFileEntry> findValidatedFile(dvd_reader_t* reader, const char* path, uint64_t isoSize)
{
    uint32_t size      = 0;
    const uint32_t lba = UDFFindFile(reader, path, &size);
    if(lba == 0U || lba == std::numeric_limits<uint32_t>::max() || size == 0U) {
        return std::nullopt;
    }
    const uint64_t byteOffset = static_cast<uint64_t>(lba) * kDvdBlockSize;
    if(byteOffset > isoSize || size > isoSize - byteOffset) {
        return std::nullopt;
    }
    return UdfFileEntry{.lba = lba, .size = size};
}

std::string normalizeUdfKey(std::string_view relativePath)
{
    std::string upper = toUpperAscii(relativePath);
    std::ranges::replace(upper, '\\', '/');
    while(!upper.empty() && upper.front() == '/') {
        upper.erase(upper.begin());
    }
    if(upper.starts_with("AUDIO_TS/") || upper.starts_with("DVD_RTAV/")) {
        return "/" + upper;
    }
    return "/AUDIO_TS/" + upper;
}

std::optional<uint8_t> readAudioTitlesetCount(RandomAccessStream& isoStream, const UdfFileEntry& amgiEntry)
{
    if(amgiEntry.size < 0x40U) {
        return std::nullopt;
    }
    const uint64_t savedPos = isoStream.tell();
    std::array<uint8_t, 0x40> hdr{};
    const size_t got = isoStream.readExactAt(amgiEntry.byteOffset(), hdr);
    isoStream.seek(savedPos);
    if(got != hdr.size() || !matchesAscii(hdr, 0, "DVDAUDIO-AMG")) {
        return std::nullopt;
    }
    return static_cast<uint8_t>(std::min<uint32_t>(hdr[0x3F], kMaxAudioTitlesets));
}

void indexFile(dvd_reader_t* reader, uint64_t isoSize, const char* path,
               std::unordered_map<std::string, UdfFileEntry>& entries)
{
    if(const auto entry = findValidatedFile(reader, path, isoSize)) {
        entries.emplace(normalizeUdfKey(path), *entry);
    }
}

void indexTitlesetFiles(dvd_reader_t* reader, uint8_t numTitlesets,
                        std::unordered_map<std::string, UdfFileEntry>& entries, uint64_t isoSize)
{
    std::array<char, 64> pathBuf{};
    for(uint8_t ts = 1; ts <= numTitlesets; ++ts) {
        std::snprintf(pathBuf.data(), pathBuf.size(), "/AUDIO_TS/ATS_%02u_0.IFO", static_cast<unsigned>(ts));
        indexFile(reader, isoSize, pathBuf.data(), entries);

        std::snprintf(pathBuf.data(), pathBuf.size(), "/AUDIO_TS/ATS_%02u_0.BUP", static_cast<unsigned>(ts));
        indexFile(reader, isoSize, pathBuf.data(), entries);

        for(uint8_t aob = 1; aob <= kMaxAobsPerTitleset; ++aob) {
            std::snprintf(pathBuf.data(), pathBuf.size(), "/AUDIO_TS/ATS_%02u_%01u.AOB", static_cast<unsigned>(ts),
                          static_cast<unsigned>(aob));
            indexFile(reader, isoSize, pathBuf.data(), entries);
        }
    }
}

} // namespace

std::unique_ptr<UdfFileSystem> UdfFileSystem::open(std::shared_ptr<RandomAccessStream> isoStream)
{
    if(!isoStream || !isoStream->canSeek() || isoStream->size() < kDvdBlockSize) {
        return nullptr;
    }
    if(isSacdIso(*isoStream)) {
        return nullptr;
    }

    const uint64_t isoSize = isoStream->size();
    std::unordered_map<std::string, UdfFileEntry> entries;
    std::string volumeId;

    {
        const std::scoped_lock lock(dvdReadGlobalMutex());

        const dvd_logger_cb logCb{&silentDvdLogger};
        dvd_reader_stream_cb streamCb{};
        streamCb.pf_seek  = &streamSeekCallback;
        streamCb.pf_read  = &streamReadCallback;
        streamCb.pf_readv = nullptr;

#ifdef DVDA_HAVE_DVDOPENSTREAMAUDIO
        const ScopedDvdReader reader(DVDOpenStreamAudio(isoStream.get(), &logCb, &streamCb));
#else
        const ScopedDvdReader reader(DVDOpenStream2(isoStream.get(), &logCb, &streamCb));
#endif
        if(!reader) {
            return nullptr;
        }

        indexFile(reader.get(), isoSize, "/AUDIO_TS/AUDIO_TS.IFO", entries);
        indexFile(reader.get(), isoSize, "/AUDIO_TS/AUDIO_TS.BUP", entries);

        std::optional<uint8_t> numTitlesets;
        if(const auto it = entries.find("/AUDIO_TS/AUDIO_TS.IFO"); it != entries.end()) {
            numTitlesets = readAudioTitlesetCount(*isoStream, it->second);
        }
        if(!numTitlesets) {
            if(const auto it = entries.find("/AUDIO_TS/AUDIO_TS.BUP"); it != entries.end()) {
                numTitlesets = readAudioTitlesetCount(*isoStream, it->second);
            }
        }
        if(!numTitlesets) {
            return nullptr;
        }

        indexFile(reader.get(), isoSize, "/AUDIO_TS/DVDAUDIO.MKB", entries);
        indexFile(reader.get(), isoSize, "/AUDIO_TS/DVDAUDIO.BUP", entries);
        indexFile(reader.get(), isoSize, "/DVD_RTAV/VR_MANGR.IFO", entries);

        indexTitlesetFiles(reader.get(), *numTitlesets, entries, isoSize);

        std::array<char, 64> volBuf{};
        if(UDFGetVolumeIdentifier(reader.get(), volBuf.data(), static_cast<unsigned int>(volBuf.size())) > 0) {
            volBuf.back() = '\0';
            volumeId      = volBuf.data();
        }
    }

    auto fs         = std::unique_ptr<UdfFileSystem>(new UdfFileSystem());
    fs->m_isoStream = std::move(isoStream);
    fs->m_entries   = std::move(entries);
    fs->m_volumeId  = std::move(volumeId);
    return fs;
}

std::unique_ptr<RandomAccessStream> UdfFileSystem::openFile(std::string_view relativePath) const
{
    const auto it = m_entries.find(normalizeUdfKey(relativePath));
    if(it == m_entries.end()) {
        return nullptr;
    }
    return std::make_unique<SliceStream>(
        m_isoStream, StreamSliceRange{.baseOffset = it->second.byteOffset(), .size = it->second.size});
}

bool UdfFileSystem::fileExists(std::string_view relativePath) const
{
    return m_entries.contains(normalizeUdfKey(relativePath));
}

std::string UdfFileSystem::volumeId() const
{
    return m_volumeId;
}

const std::unordered_map<std::string, UdfFileEntry>& UdfFileSystem::entries() const noexcept
{
    return m_entries;
}

} // namespace dvda
