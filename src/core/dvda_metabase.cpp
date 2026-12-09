#include "core/dvda_metabase.h"

#include <pugixml.hpp>

extern "C"
{
#include <libavutil/base64.h>
#include <libavutil/md5.h>
}

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <limits>
#include <mutex>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <utility>

namespace dvda {

namespace {

constexpr const char* kTagRoot                 = "root";
constexpr const char* kTagStore                = "store";
constexpr const char* kTagTrack                = "track";
constexpr const char* kTagMeta                 = "meta";
constexpr const char* kTagReplayGain           = "replaygain";
constexpr const char* kTagAlbumArt             = "albumart";
constexpr const char* kAttrId                  = "id";
constexpr const char* kAttrName                = "name";
constexpr const char* kAttrType                = "type";
constexpr const char* kAttrValue               = "value";
constexpr const char* kAttrVersion             = "version";
constexpr const char* kMetabaseType            = "DVDA";
constexpr std::string_view kMetabaseTypePrefix = "DVD";
constexpr const char* kMetabaseVersion         = "1.2";

constexpr uint64_t kMaxHashFileBytes  = 64ULL * 1024ULL * 1024ULL;
constexpr size_t kMaxXmlFileBytes     = 128ULL * 1024ULL * 1024ULL;
constexpr size_t kMaxBase64InputBytes = 64ULL * 1024ULL * 1024ULL;

constexpr char asciiToLower(char ch) noexcept
{
    return (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch + ('a' - 'A')) : ch;
}

bool equalsIgnoreCaseAscii(std::string_view lhs, std::string_view rhs) noexcept
{
    if(lhs.size() != rhs.size()) {
        return false;
    }
    for(size_t i = 0; i < lhs.size(); ++i) {
        if(asciiToLower(lhs[i]) != asciiToLower(rhs[i])) {
            return false;
        }
    }
    return true;
}

bool isAsciiSpace(char ch) noexcept
{
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

std::string_view trimAsciiWhitespace(std::string_view sv) noexcept
{
    while(!sv.empty() && isAsciiSpace(sv.front())) {
        sv.remove_prefix(1);
    }
    while(!sv.empty() && isAsciiSpace(sv.back())) {
        sv.remove_suffix(1);
    }
    return sv;
}

std::string stripAsciiWhitespace(std::string_view sv)
{
    std::string out;
    out.reserve(sv.size());
    for(const char ch : sv) {
        if(!isAsciiSpace(ch)) {
            out.push_back(ch);
        }
    }
    return out;
}

std::vector<std::string> splitMetaValues(std::string_view input)
{
    std::vector<std::string> values;
    size_t start = 0;
    while(true) {
        const size_t sep = input.find(';', start);
        std::string_view chunk
            = (sep == std::string_view::npos) ? input.substr(start) : input.substr(start, sep - start);
        while(!chunk.empty() && chunk.front() == ' ') {
            chunk.remove_prefix(1);
        }
        values.emplace_back(chunk);
        if(sep == std::string_view::npos) {
            break;
        }
        start = sep + 1U;
    }
    return values;
}

std::string joinMetaValues(const std::vector<std::string>& values)
{
    std::string joined;
    for(size_t i = 0; i < values.size(); ++i) {
        if(i > 0U) {
            joined.push_back(';');
        }
        joined += values[i];
    }
    return joined;
}

std::optional<double> parseReplayGainNumber(std::string_view raw, bool allowDbSuffix) noexcept
{
    std::string_view sv = trimAsciiWhitespace(raw);
    if(sv.empty()) {
        return std::nullopt;
    }

    if(sv.front() == '+') {
        sv.remove_prefix(1);
        if(sv.empty() || sv.front() == '+' || sv.front() == '-') {
            return std::nullopt;
        }
    }

    double value         = 0.0;
    const char* beginPtr = sv.data();
    const char* endPtr   = sv.data() + sv.size();
    const auto [ptr, ec] = std::from_chars(beginPtr, endPtr, value);
    if(ec != std::errc{} || !std::isfinite(value)) {
        return std::nullopt;
    }

    const std::string_view tail = trimAsciiWhitespace(std::string_view(ptr, static_cast<size_t>(endPtr - ptr)));
    if(tail.empty()) {
        return value;
    }
    if(allowDbSuffix && equalsIgnoreCaseAscii(tail, "db")) {
        return value;
    }
    return std::nullopt;
}

std::optional<std::string> formatReplayGainDb(double gainDb)
{
    if(!std::isfinite(gainDb)) {
        return std::nullopt;
    }
    const bool negative = gainDb < 0.0 && std::abs(gainDb) >= 0.005;
    double absVal       = std::abs(gainDb);
    if(absVal < 0.005) {
        absVal = 0.0;
    }

    std::array<char, 64> buf{};
    const auto [ptr, ec] = std::to_chars(buf.data(), buf.data() + buf.size(), absVal, std::chars_format::fixed, 2);
    if(ec != std::errc{}) {
        return std::nullopt;
    }
    std::string out;
    out.push_back(negative ? '-' : '+');
    out.append(buf.data(), static_cast<size_t>(ptr - buf.data()));
    out += " dB";
    return out;
}

std::optional<std::string> formatReplayGainPeak(double peak)
{
    if(!std::isfinite(peak) || peak < 0.0) {
        return std::nullopt;
    }
    const double cleanPeak = (peak == 0.0) ? 0.0 : peak;
    std::array<char, 64> buf{};
    const auto [ptr, ec] = std::to_chars(buf.data(), buf.data() + buf.size(), cleanPeak, std::chars_format::fixed, 6);
    if(ec != std::errc{}) {
        return std::nullopt;
    }
    return std::string(buf.data(), static_cast<size_t>(ptr - buf.data()));
}

std::optional<std::vector<uint8_t>> readFileBytes(const std::filesystem::path& path)
{
    std::error_code ec;
    const auto fileSize = std::filesystem::file_size(path, ec);
    if(ec || fileSize > kMaxXmlFileBytes) {
        return std::nullopt;
    }
    std::ifstream ifs(path, std::ios::binary);
    if(!ifs.is_open()) {
        return std::nullopt;
    }
    std::vector<uint8_t> data(static_cast<size_t>(fileSize));
    if(fileSize > 0U) {
        ifs.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(fileSize));
        if(!ifs || static_cast<size_t>(ifs.gcount()) != data.size()) {
            return std::nullopt;
        }
    }
    return data;
}

bool writeAllFd(int fd, std::span<const uint8_t> data) noexcept
{
    size_t written = 0;
    while(written < data.size()) {
        const ssize_t n = ::write(fd, data.data() + written, data.size() - written);
        if(n < 0) {
            if(errno == EINTR) {
                continue;
            }
            return false;
        }
        if(n == 0) {
            return false;
        }
        written += static_cast<size_t>(n);
    }
    return true;
}

bool fsyncFd(int fd) noexcept
{
    while(::fsync(fd) != 0) {
        if(errno == EINTR) {
            continue;
        }
        return false;
    }
    return true;
}

struct TempFileGuard
{
    int fd{-1};
    std::string path;
    bool keep{false};

    ~TempFileGuard()
    {
        if(fd >= 0) {
            ::close(fd);
        }
        if(!keep && !path.empty()) {
            ::unlink(path.c_str());
        }
    }
};

mode_t resolveTargetFileMode(const std::filesystem::path& targetPath)
{
    struct stat st{};
    if(::stat(targetPath.c_str(), &st) == 0) {
        return static_cast<mode_t>(st.st_mode & 0777U);
    }

    unsigned int procUmask = 0022U;
    if(std::ifstream status("/proc/self/status"); status.is_open()) {
        std::string line;
        while(std::getline(status, line)) {
            constexpr std::string_view kPrefix = "Umask:";
            if(line.starts_with(kPrefix)) {
                const std::string_view val = trimAsciiWhitespace(std::string_view(line).substr(kPrefix.size()));
                unsigned int parsed        = 0;
                const auto [ptr, ec]       = std::from_chars(val.data(), val.data() + val.size(), parsed, 8);
                if(ec == std::errc{} && ptr == val.data() + val.size()) {
                    procUmask = parsed & 0777U;
                }
                break;
            }
        }
    }
    return static_cast<mode_t>(0644U & ~procUmask);
}

bool atomicWriteFile(const std::filesystem::path& targetPath, std::span<const uint8_t> bytes)
{
    if(targetPath.empty()) {
        return false;
    }

    const auto parentDir = targetPath.parent_path();
    if(!parentDir.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(parentDir, ec);
        if(ec) {
            return false;
        }
    }

    const std::string baseName = targetPath.filename().string();
    if(baseName.empty()) {
        return false;
    }
    const std::filesystem::path tempTemplate = parentDir.empty() ? std::filesystem::path("." + baseName + ".tmp.XXXXXX")
                                                                 : (parentDir / ("." + baseName + ".tmp.XXXXXX"));

    TempFileGuard guard;
    guard.path = tempTemplate.string();
    guard.fd   = ::mkstemp(guard.path.data());
    if(guard.fd < 0) {
        guard.path.clear();
        return false;
    }

    if(!writeAllFd(guard.fd, bytes)) {
        return false;
    }
    static_cast<void>(::fchmod(guard.fd, resolveTargetFileMode(targetPath)));
    if(!fsyncFd(guard.fd)) {
        return false;
    }

    const int closeRc = ::close(guard.fd);
    guard.fd          = -1;
    if(closeRc != 0) {
        return false;
    }

    if(::rename(guard.path.c_str(), targetPath.c_str()) != 0) {
        return false;
    }
    guard.keep = true;
    return true;
}

class StringXmlWriter final : public pugi::xml_writer
{
public:
    void write(const void* data, size_t size) override
    {
        const auto* bytes = static_cast<const char*>(data);
        m_buffer.append(bytes, size);
    }

    [[nodiscard]] const std::string& str() const noexcept
    {
        return m_buffer;
    }

private:
    std::string m_buffer;
};

void deleteTrackTags(pugi::xml_node nodeTrack, std::string_view tagType)
{
    for(pugi::xml_node child = nodeTrack.first_child(); child;) {
        const pugi::xml_node next = child.next_sibling();
        if(std::string_view(child.name()) == tagType && child.attribute(kAttrName)) {
            nodeTrack.remove_child(child);
        }
        child = next;
    }
}

struct TrackTagEntry
{
    const char* tagType{nullptr};
    std::string_view name;
    std::string_view value;
};

void insertTrackTag(pugi::xml_node nodeTrack, const TrackTagEntry& entry)
{
    pugi::xml_node elemTag = nodeTrack.append_child(pugi::node_element);
    elemTag.set_name(entry.tagType);
    elemTag.append_attribute(kAttrName).set_value(std::string(entry.name).c_str());
    elemTag.append_attribute(kAttrValue).set_value(std::string(entry.value).c_str());
}

bool matchesStoreNode(pugi::xml_node storeNode, std::string_view expectedStoreId) noexcept
{
    if(!storeNode) {
        return false;
    }
    const pugi::xml_attribute attrId   = storeNode.attribute(kAttrId);
    const pugi::xml_attribute attrType = storeNode.attribute(kAttrType);
    if(!attrId || !attrType) {
        return false;
    }
    const std::string_view idVal(attrId.value());
    const std::string_view typeVal(attrType.value());
    return equalsIgnoreCaseAscii(idVal, expectedStoreId) && typeVal.starts_with(kMetabaseTypePrefix);
}

std::optional<std::filesystem::path> findExistingCentralXml(const std::filesystem::path& centralDir,
                                                            std::string_view storeId)
{
    if(centralDir.empty() || storeId.empty()) {
        return std::nullopt;
    }

    const std::string upperName = toUpperAscii(storeId) + ".xml";
    auto upperPath              = centralDir / upperName;
    std::error_code ec;
    if(std::filesystem::exists(upperPath, ec) && !ec) {
        return upperPath;
    }

    const std::string lowerName = toLowerAscii(storeId) + ".xml";
    auto lowerPath              = centralDir / lowerName;
    ec.clear();
    if(std::filesystem::exists(lowerPath, ec) && !ec) {
        return lowerPath;
    }

    ec.clear();
    if(!std::filesystem::is_directory(centralDir, ec) || ec) {
        return std::nullopt;
    }

    const std::string targetUpper = toUpperAscii(storeId) + ".XML";
    for(const auto& entry : std::filesystem::directory_iterator(centralDir, ec)) {
        if(ec) {
            break;
        }
        if(toUpperAscii(entry.path().filename().string()) == targetUpper) {
            return entry.path();
        }
    }
    return std::nullopt;
}

std::shared_ptr<std::mutex> mutexForXmlPath(const std::filesystem::path& path)
{
    std::error_code ec;
    const std::filesystem::path norm = std::filesystem::weakly_canonical(path, ec);
    const std::string key            = (ec ? path.lexically_normal() : norm).string();

    static std::mutex s_mapMutex;
    static std::unordered_map<std::string, std::weak_ptr<std::mutex>> s_pathMutexes;

    const std::scoped_lock lock(s_mapMutex);
    auto& weak = s_pathMutexes[key];
    if(auto existing = weak.lock()) {
        return existing;
    }
    auto created = std::make_shared<std::mutex>();
    weak         = created;
    if(s_pathMutexes.size() > 256U) {
        std::erase_if(s_pathMutexes, [](const auto& kv) { return kv.second.expired(); });
    }
    return created;
}

void applyReplayGainAttr(ReplayGainInfo& rg, const TrackTagEntry& entry) noexcept
{
    if(equalsIgnoreCaseAscii(entry.name, "replaygain_track_gain")) {
        rg.trackGainDb = parseReplayGainNumber(entry.value, true);
    }
    else if(equalsIgnoreCaseAscii(entry.name, "replaygain_track_peak")) {
        if(const auto peak = parseReplayGainNumber(entry.value, false); peak && *peak >= 0.0) {
            rg.trackPeak = peak;
        }
    }
    else if(equalsIgnoreCaseAscii(entry.name, "replaygain_album_gain")) {
        rg.albumGainDb = parseReplayGainNumber(entry.value, true);
    }
    else if(equalsIgnoreCaseAscii(entry.name, "replaygain_album_peak")) {
        if(const auto peak = parseReplayGainNumber(entry.value, false); peak && *peak >= 0.0) {
            rg.albumPeak = peak;
        }
    }
}

} // namespace

const MetaTag* TrackMetadata::findTag(std::string_view name) const noexcept
{
    for(const auto& tag : tags) {
        if(equalsIgnoreCaseAscii(tag.name, name)) {
            return &tag;
        }
    }
    return nullptr;
}

MetaTag* TrackMetadata::findTag(std::string_view name) noexcept
{
    for(auto& tag : tags) {
        if(equalsIgnoreCaseAscii(tag.name, name)) {
            return &tag;
        }
    }
    return nullptr;
}

std::string TrackMetadata::firstValue(std::string_view name) const
{
    const MetaTag* tag = findTag(name);
    if(!tag || tag->values.empty()) {
        return {};
    }
    return tag->values.front();
}

std::string MetaTag::singleValue() const
{
    if(!rawValue.empty()) {
        return rawValue;
    }
    return joinMetaValues(values);
}

std::string TrackMetadata::singleValue(std::string_view name) const
{
    const MetaTag* tag = findTag(name);
    return tag ? tag->singleValue() : std::string{};
}

void TrackMetadata::setTag(std::string_view name, std::vector<std::string> values)
{
    if(name.empty()) {
        return;
    }
    if(values.empty()) {
        removeTag(name);
        return;
    }
    std::string joined = joinMetaValues(values);
    if(MetaTag* existing = findTag(name)) {
        existing->name     = std::string(name);
        existing->values   = std::move(values);
        existing->rawValue = std::move(joined);
        return;
    }
    tags.push_back(MetaTag{.name = std::string(name), .values = std::move(values), .rawValue = std::move(joined)});
}

void TrackMetadata::setTagValue(std::string_view name, std::string value)
{
    std::vector<std::string> vals;
    vals.push_back(std::move(value));
    setTag(name, std::move(vals));
}

void TrackMetadata::addTagValue(std::string_view name, std::string value)
{
    if(name.empty()) {
        return;
    }
    if(MetaTag* existing = findTag(name)) {
        existing->values.push_back(std::move(value));
        existing->rawValue = joinMetaValues(existing->values);
        return;
    }
    setTagValue(name, std::move(value));
}

void TrackMetadata::removeTag(std::string_view name)
{
    std::erase_if(tags, [name](const MetaTag& tag) { return equalsIgnoreCaseAscii(tag.name, name); });
}

struct DvdaMetabase::Impl
{
    enum class StoreState : uint8_t
    {
        Uninitialized = 0,
        Valid,
        Mismatch,
    };

    std::string storeId;
    std::filesystem::path xmlPath;
    pugi::xml_document doc;
    bool open{false};
    StoreState storeState{StoreState::Uninitialized};
    bool dirty{false};

    void initEmptySkeleton()
    {
        doc.reset();
        pugi::xml_node decl = doc.append_child(pugi::node_declaration);
        decl.append_attribute("version").set_value("1.0");
        decl.append_attribute("encoding").set_value("utf-8");

        pugi::xml_node comment = doc.append_child(pugi::node_comment);
        comment.set_value("DVD-Audio metabase file");

        pugi::xml_node root = doc.append_child(pugi::node_element);
        root.set_name(kTagRoot);

        pugi::xml_node store = root.append_child(pugi::node_element);
        store.set_name(kTagStore);
        store.append_attribute(kAttrId).set_value(storeId.c_str());
        store.append_attribute(kAttrType).set_value(kMetabaseType);
        store.append_attribute(kAttrVersion).set_value(kMetabaseVersion);
    }

    [[nodiscard]] pugi::xml_node matchingStoreNode() const noexcept
    {
        if(!open || storeState != StoreState::Valid) {
            return {};
        }
        const pugi::xml_node root = doc.child(kTagRoot);
        if(!root) {
            return {};
        }
        const pugi::xml_node store = root.child(kTagStore);
        return matchesStoreNode(store, storeId) ? store : pugi::xml_node{};
    }

    [[nodiscard]] pugi::xml_node findNode(const char* tagType, std::string_view attrId) const noexcept
    {
        const pugi::xml_node store = matchingStoreNode();
        if(!store) {
            return {};
        }
        for(pugi::xml_node elem = store.first_child(); elem; elem = elem.next_sibling()) {
            if(std::string_view(elem.name()) != tagType) {
                continue;
            }
            const pugi::xml_attribute idAttr = elem.attribute(kAttrId);
            if(idAttr && std::string_view(idAttr.value()) == attrId) {
                return elem;
            }
        }
        return {};
    }

    [[nodiscard]] pugi::xml_node findOrCreateNode(const char* tagType, std::string_view attrId, bool create) const
    {
        if(const pugi::xml_node existing = findNode(tagType, attrId)) {
            return existing;
        }
        if(!create) {
            return {};
        }
        pugi::xml_node store = matchingStoreNode();
        if(!store) {
            return {};
        }
        pugi::xml_node elem = store.append_child(pugi::node_element);
        elem.set_name(tagType);
        elem.append_attribute(kAttrId).set_value(std::string(attrId).c_str());
        return elem;
    }

    void loadFromBytes(std::span<const uint8_t> data)
    {
        if(data.empty()) {
            initEmptySkeleton();
            storeState = StoreState::Valid;
            return;
        }
        const pugi::xml_parse_result parsed
            = doc.load_buffer(data.data(), data.size(), pugi::parse_full, pugi::encoding_utf8);
        const pugi::xml_node root  = parsed ? doc.child(kTagRoot) : pugi::xml_node{};
        const pugi::xml_node store = root ? root.child(kTagStore) : pugi::xml_node{};
        storeState                 = matchesStoreNode(store, storeId) ? StoreState::Valid : StoreState::Mismatch;
    }

    bool reloadFromDiskLocked()
    {
        if(!open || xmlPath.empty()) {
            return false;
        }
        std::error_code ec;
        const bool fileExists = std::filesystem::exists(xmlPath, ec);
        if(ec) {
            storeState = StoreState::Mismatch;
            return false;
        }
        if(!fileExists) {
            initEmptySkeleton();
            storeState = StoreState::Valid;
            dirty      = false;
            return true;
        }
        const auto fileBytes = readFileBytes(xmlPath);
        if(!fileBytes) {
            storeState = StoreState::Mismatch;
            return false;
        }
        loadFromBytes(*fileBytes);
        dirty = false;
        return storeState == StoreState::Valid;
    }

    void rollbackUncommittedLocked()
    {
        const StoreState prevState = storeState;
        if(!reloadFromDiskLocked()) {
            storeState = prevState;
            dirty      = false;
        }
    }

    bool commitLocked()
    {
        if(!open || storeState != StoreState::Valid || xmlPath.empty()) {
            return false;
        }

        StringXmlWriter writer;
        doc.save(writer, "\t", pugi::format_raw, pugi::encoding_utf8);
        const std::string& serialized = writer.str();
        if(!atomicWriteFile(xmlPath, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(serialized.data()),
                                                              serialized.size()))) {
            return false;
        }
        dirty = false;
        return true;
    }
};

DvdaMetabase::DvdaMetabase()
    : m_impl(std::make_unique<Impl>())
{ }

DvdaMetabase::~DvdaMetabase() = default;

std::string DvdaMetabase::computeMd5Hex(std::span<const uint8_t> data)
{
    std::array<uint8_t, 16> digest{};
    static constexpr uint8_t kEmptyByte = 0;
    const uint8_t* ptr                  = data.empty() ? &kEmptyByte : data.data();
    av_md5_sum(digest.data(), ptr, data.size());

    static constexpr std::array<char, 16> kHex = {
        '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'A', 'B', 'C', 'D', 'E', 'F',
    };
    std::string hex;
    hex.reserve(32);
    for(const uint8_t byte : digest) {
        hex.push_back(kHex[(static_cast<uint32_t>(byte) >> 4U) & 0x0FU]);
        hex.push_back(kHex[static_cast<uint32_t>(byte) & 0x0FU]);
    }
    return hex;
}

std::string DvdaMetabase::computeDiscStoreId(const DvdaFileSystem& fs)
{
    if(const auto ifoBytes = fs.readFileBounded("AUDIO_TS.IFO", kMaxHashFileBytes)) {
        return computeMd5Hex(*ifoBytes);
    }
    if(const auto bupBytes = fs.readFileBounded("AUDIO_TS.BUP", kMaxHashFileBytes)) {
        return computeMd5Hex(*bupBytes);
    }
    return {};
}

std::string DvdaMetabase::encodeBase64(std::span<const uint8_t> data)
{
    if(data.empty()) {
        return {};
    }
    if(data.size() > kMaxBase64InputBytes) {
        return {};
    }
    const auto inLen     = static_cast<int>(data.size());
    const int neededSize = AV_BASE64_SIZE(inLen);
    if(neededSize <= 0) {
        return {};
    }
    std::string encoded(static_cast<size_t>(neededSize), '\0');
    if(!av_base64_encode(encoded.data(), neededSize, data.data(), inLen)) {
        return {};
    }
    encoded.resize(std::strlen(encoded.c_str()));
    return encoded;
}

std::optional<std::vector<uint8_t>> DvdaMetabase::decodeBase64(std::string_view encoded)
{
    const std::string clean = stripAsciiWhitespace(encoded);
    if(clean.empty()) {
        return std::vector<uint8_t>{};
    }
    const int64_t maxOut64 = AV_BASE64_DECODE_SIZE(static_cast<int64_t>(clean.size()));
    if(maxOut64 <= 0 || maxOut64 > static_cast<int64_t>(std::numeric_limits<int>::max())) {
        return std::nullopt;
    }
    std::vector<uint8_t> out(static_cast<size_t>(maxOut64));
    const int decoded = av_base64_decode(out.data(), clean.c_str(), static_cast<int>(maxOut64));
    if(decoded < 0) {
        return std::nullopt;
    }
    out.resize(static_cast<size_t>(decoded));
    return out;
}

std::string DvdaMetabase::utf2xml(std::string_view input)
{
    std::string out;
    out.reserve(input.size());
    for(const char ch : input) {
        if(ch == '\r') {
            out += "&#13;";
        }
        else if(ch == '\n') {
            out += "&#10;";
        }
        else {
            out.push_back(ch);
        }
    }
    return out;
}

std::string DvdaMetabase::xml2utf(std::string_view input)
{
    std::string out;
    out.reserve(input.size());
    for(size_t i = 0; i < input.size();) {
        if(input.substr(i, 5U) == "&#13;") {
            out.push_back('\r');
            i += 5U;
        }
        else if(input.substr(i, 5U) == "&#10;") {
            out.push_back('\n');
            i += 5U;
        }
        else {
            out.push_back(input[i]);
            ++i;
        }
    }
    return out;
}

bool DvdaMetabase::hasConfiguredPath(const MetabaseOpenOptions& options) noexcept
{
    if(options.storeTagsWithIso && options.mediaType == MediaType::Iso && !options.sourcePath.empty()) {
        return true;
    }
    return !options.centralMetabaseDir.empty();
}

std::filesystem::path DvdaMetabase::resolveXmlPath(const MetabaseOpenOptions& options, std::string_view storeId)
{
    if(storeId.empty()) {
        return {};
    }
    if(options.storeTagsWithIso && options.mediaType == MediaType::Iso && !options.sourcePath.empty()) {
        std::filesystem::path sidecar = options.sourcePath;
        sidecar.replace_extension(".xml");
        return sidecar;
    }
    if(options.centralMetabaseDir.empty()) {
        return {};
    }
    if(const auto existing = findExistingCentralXml(options.centralMetabaseDir, storeId)) {
        return *existing;
    }
    return options.centralMetabaseDir / (toUpperAscii(storeId) + ".xml");
}

bool DvdaMetabase::open(const DvdaFileSystem& fs, const MetabaseOpenOptions& options)
{
    close();
    const std::string md5 = computeDiscStoreId(fs);
    if(md5.empty()) {
        return false;
    }

    const std::filesystem::path targetPath = resolveXmlPath(options, md5);
    if(targetPath.empty()) {
        return false;
    }

    std::filesystem::path readSourcePath = targetPath;
    if(options.storeTagsWithIso && options.mediaType == MediaType::Iso && !options.centralMetabaseDir.empty()) {
        const auto targetMutex = mutexForXmlPath(targetPath);
        const std::scoped_lock lock(*targetMutex);
        std::error_code targetEc;
        const bool targetExists = std::filesystem::exists(targetPath, targetEc);
        if(!targetEc && !targetExists) {
            if(const auto centralPath = findExistingCentralXml(options.centralMetabaseDir, md5)) {
                if(const auto centralBytes = readFileBytes(*centralPath)) {
                    if(!atomicWriteFile(targetPath, *centralBytes)) {
                        readSourcePath = *centralPath;
                    }
                }
            }
        }
    }

    if(!openFile(targetPath, md5)) {
        return false;
    }
    if(readSourcePath != targetPath) {
        if(const auto fallbackBytes = readFileBytes(readSourcePath)) {
            m_impl->loadFromBytes(*fallbackBytes);
        }
    }
    return true;
}

bool DvdaMetabase::openFile(const std::filesystem::path& xmlPath, std::string_view expectedStoreId)
{
    close();
    if(xmlPath.empty() || expectedStoreId.empty()) {
        return false;
    }

    m_impl->storeId = toUpperAscii(expectedStoreId);
    m_impl->xmlPath = xmlPath;
    m_impl->open    = true;

    std::error_code ec;
    const bool fileExists = std::filesystem::exists(xmlPath, ec);
    if(ec) {
        m_impl->storeState = Impl::StoreState::Mismatch;
        return true;
    }
    if(!fileExists) {
        m_impl->initEmptySkeleton();
        m_impl->storeState = Impl::StoreState::Valid;
        return true;
    }

    const auto fileBytes = readFileBytes(xmlPath);
    if(!fileBytes) {
        m_impl->storeState = Impl::StoreState::Mismatch;
        return true;
    }

    m_impl->loadFromBytes(*fileBytes);
    return true;
}

void DvdaMetabase::close()
{
    m_impl->doc.reset();
    m_impl->storeId.clear();
    m_impl->xmlPath.clear();
    m_impl->open       = false;
    m_impl->storeState = Impl::StoreState::Uninitialized;
    m_impl->dirty      = false;
}

bool DvdaMetabase::isOpen() const noexcept
{
    return m_impl->open;
}

bool DvdaMetabase::canWrite() const noexcept
{
    return m_impl->open && m_impl->storeState == Impl::StoreState::Valid;
}

bool DvdaMetabase::hasStoreMismatch() const noexcept
{
    return m_impl->storeState == Impl::StoreState::Mismatch;
}

const std::string& DvdaMetabase::storeId() const noexcept
{
    return m_impl->storeId;
}

const std::filesystem::path& DvdaMetabase::xmlPath() const noexcept
{
    return m_impl->xmlPath;
}

bool DvdaMetabase::hasTags(SubsongId id) const
{
    const pugi::xml_node nodeTrack = m_impl->findNode(kTagTrack, id.metabaseKey());
    if(!nodeTrack) {
        return false;
    }
    for(pugi::xml_node child = nodeTrack.first_child(); child; child = child.next_sibling()) {
        const pugi::xml_attribute nameAttr  = child.attribute(kAttrName);
        const pugi::xml_attribute valueAttr = child.attribute(kAttrValue);
        if(std::string_view(child.name()) == kTagMeta && nameAttr && valueAttr && *nameAttr.value() != '\0'
           && *valueAttr.value() != '\0') {
            return true;
        }
    }
    return false;
}

std::string DvdaMetabase::titleOverride(SubsongId id) const
{
    return readTrack(id).singleValue("title");
}

TrackMetadata DvdaMetabase::readTrack(SubsongId id) const
{
    TrackMetadata result;
    const pugi::xml_node nodeTrack = m_impl->findNode(kTagTrack, id.metabaseKey());
    if(!nodeTrack) {
        return result;
    }

    for(pugi::xml_node child = nodeTrack.first_child(); child; child = child.next_sibling()) {
        const pugi::xml_attribute nameAttr  = child.attribute(kAttrName);
        const pugi::xml_attribute valueAttr = child.attribute(kAttrValue);
        if(!nameAttr || !valueAttr) {
            continue;
        }

        const std::string_view nodeName(child.name());
        const std::string_view attName(nameAttr.value());
        const std::string attValue = xml2utf(valueAttr.value());

        if(nodeName == kTagMeta) {
            if(attName.empty() || attValue.empty()) {
                continue;
            }
            result.setTag(attName, splitMetaValues(attValue));
            if(MetaTag* stored = result.findTag(attName)) {
                stored->rawValue = attValue;
            }
        }
        else if(nodeName == kTagReplayGain) {
            applyReplayGainAttr(result.replayGain, TrackTagEntry{.name = attName, .value = attValue});
        }
    }
    return result;
}

bool DvdaMetabase::setTrack(SubsongId id, const TrackMetadata& metadata)
{
    if(!canWrite()) {
        return false;
    }
    if(id.isDownmix()) {
        return true;
    }

    const bool hasAnyMeta = std::ranges::any_of(
        metadata.tags, [](const MetaTag& tag) { return !tag.name.empty() && !tag.values.empty(); });
    const bool createNode = hasAnyMeta || !metadata.replayGain.empty();

    const pugi::xml_node nodeTrack = m_impl->findOrCreateNode(kTagTrack, id.metabaseKey(), createNode);
    if(!nodeTrack) {
        return !createNode;
    }

    deleteTrackTags(nodeTrack, kTagMeta);
    for(const auto& tag : metadata.tags) {
        if(tag.name.empty() || tag.values.empty()) {
            continue;
        }
        const std::string encodedValue = utf2xml(joinMetaValues(tag.values));
        insertTrackTag(nodeTrack, TrackTagEntry{
                                      .tagType = kTagMeta,
                                      .name    = tag.name,
                                      .value   = encodedValue,
                                  });
    }

    deleteTrackTags(nodeTrack, kTagReplayGain);
    const auto addRg = [nodeTrack](std::string_view rgName, const std::optional<std::string>& formatted) {
        if(formatted) {
            insertTrackTag(nodeTrack, TrackTagEntry{
                                          .tagType = kTagReplayGain,
                                          .name    = rgName,
                                          .value   = *formatted,
                                      });
        }
    };
    if(metadata.replayGain.trackGainDb) {
        addRg("replaygain_track_gain", formatReplayGainDb(*metadata.replayGain.trackGainDb));
    }
    if(metadata.replayGain.trackPeak) {
        addRg("replaygain_track_peak", formatReplayGainPeak(*metadata.replayGain.trackPeak));
    }
    if(metadata.replayGain.albumGainDb) {
        addRg("replaygain_album_gain", formatReplayGainDb(*metadata.replayGain.albumGainDb));
    }
    if(metadata.replayGain.albumPeak) {
        addRg("replaygain_album_peak", formatReplayGainPeak(*metadata.replayGain.albumPeak));
    }

    if(!nodeTrack.first_child()) {
        if(pugi::xml_node parentStore = nodeTrack.parent()) {
            parentStore.remove_child(nodeTrack);
        }
    }
    m_impl->dirty = true;
    return true;
}

bool DvdaMetabase::writeTrack(SubsongId id, const TrackMetadata& metadata)
{
    if(!canWrite()) {
        return false;
    }
    if(id.isDownmix()) {
        return true;
    }

    const auto pathMutex = mutexForXmlPath(m_impl->xmlPath);
    const std::scoped_lock lock(*pathMutex);
    const bool hadPending = m_impl->dirty;
    if(!hadPending && !m_impl->reloadFromDiskLocked()) {
        return false;
    }
    if(!setTrack(id, metadata)) {
        return false;
    }
    if(!m_impl->dirty) {
        return true;
    }
    if(!m_impl->commitLocked()) {
        if(!hadPending) {
            m_impl->rollbackUncommittedLocked();
        }
        return false;
    }
    return true;
}

std::optional<std::vector<uint8_t>> DvdaMetabase::readCover(AlbumArtId artId) const
{
    const std::string idStr      = std::to_string(static_cast<uint32_t>(artId));
    const pugi::xml_node artNode = m_impl->findNode(kTagAlbumArt, idStr);
    if(!artNode) {
        return std::nullopt;
    }
    const std::string_view rawPayload(artNode.child_value());
    if(rawPayload.empty()) {
        return std::nullopt;
    }
    auto decoded = decodeBase64(rawPayload);
    if(!decoded || decoded->empty()) {
        return std::nullopt;
    }
    return decoded;
}

bool DvdaMetabase::setCover(AlbumArtId artId, std::span<const uint8_t> data, bool* changedOut)
{
    if(changedOut) {
        *changedOut = false;
    }
    if(!canWrite()) {
        return false;
    }

    const std::string idStr = std::to_string(static_cast<uint32_t>(artId));
    if(data.empty()) {
        const pugi::xml_node existing = m_impl->findNode(kTagAlbumArt, idStr);
        if(!existing) {
            return true;
        }
        if(pugi::xml_node parentStore = existing.parent()) {
            parentStore.remove_child(existing);
        }
        m_impl->dirty = true;
        if(changedOut) {
            *changedOut = true;
        }
        return true;
    }

    const std::string encoded = encodeBase64(data);
    if(encoded.empty()) {
        return false;
    }

    if(pugi::xml_node existing = m_impl->findNode(kTagAlbumArt, idStr)) {
        if(stripAsciiWhitespace(existing.child_value()) == encoded) {
            return true;
        }
        existing.remove_children();
        existing.append_child(pugi::node_cdata).set_value(encoded.c_str());
        m_impl->dirty = true;
        if(changedOut) {
            *changedOut = true;
        }
        return true;
    }

    pugi::xml_node artNode = m_impl->findOrCreateNode(kTagAlbumArt, idStr, true);
    if(!artNode) {
        return false;
    }
    artNode.append_child(pugi::node_cdata).set_value(encoded.c_str());
    m_impl->dirty = true;
    if(changedOut) {
        *changedOut = true;
    }
    return true;
}

bool DvdaMetabase::writeCover(AlbumArtId artId, std::span<const uint8_t> data)
{
    const std::array<CoverWrite, 1> single = {{{.artId = artId, .data = data}}};
    return writeCovers(single);
}

bool DvdaMetabase::writeCovers(std::span<const CoverWrite> covers)
{
    if(!canWrite()) {
        return false;
    }

    const auto pathMutex = mutexForXmlPath(m_impl->xmlPath);
    const std::scoped_lock lock(*pathMutex);
    const bool hadPending = m_impl->dirty;
    if(!hadPending && !m_impl->reloadFromDiskLocked()) {
        return false;
    }

    bool anyChanged = false;
    for(const auto& entry : covers) {
        bool entryChanged = false;
        if(!setCover(entry.artId, entry.data, &entryChanged)) {
            if(!hadPending) {
                m_impl->rollbackUncommittedLocked();
            }
            return false;
        }
        anyChanged = anyChanged || entryChanged;
    }
    if(!anyChanged && !m_impl->dirty) {
        return true;
    }
    if(!m_impl->commitLocked()) {
        if(!hadPending) {
            m_impl->rollbackUncommittedLocked();
        }
        return false;
    }
    return true;
}

bool DvdaMetabase::commit()
{
    if(!canWrite() || m_impl->xmlPath.empty()) {
        return false;
    }
    const auto pathMutex = mutexForXmlPath(m_impl->xmlPath);
    const std::scoped_lock lock(*pathMutex);
    return m_impl->commitLocked();
}

} // namespace dvda
