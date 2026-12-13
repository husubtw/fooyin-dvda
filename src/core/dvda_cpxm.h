#pragma once

#include "core/dvda_media.h"
#include "core/dvda_types.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace dvda {

inline constexpr size_t kCpxmHeaderSize      = 128;
inline constexpr size_t kCpxmEncryptedSize   = kDvdBlockSize - kCpxmHeaderSize; // 1920 bytes
inline constexpr size_t kCprmMediaIdSize     = 20;
inline constexpr size_t kCprmMkbPackSize     = 24576; // 12 * 2048 bytes
inline constexpr size_t kCprmMkbMaxPacks     = 16;
inline constexpr size_t kCprmMkbDescSize     = 16;
inline constexpr size_t kCpxmMaxMkbFileBytes = size_t{4} * 1024U * 1024U; // 4 MiB

enum class ProtectionType : uint8_t
{
    Unprotected = 0,
    Cppm        = 1,
    Cprm        = 2,
};

enum class CprmBlockStatus : int8_t
{
    InvalidPayload = -1,
    NotEncrypted   = 0,
    Decrypted      = 1,
};

enum class CssKeyType : uint8_t
{
    Key1   = 0,
    Key2   = 1,
    BusKey = 2,
};

struct C2Key
{
    uint64_t value{0};
};

struct OpticalAgid
{
    int fd{-1};
    uint8_t agid{0};
};

struct CpxmDeviceKey
{
    uint8_t col{0};
    uint16_t row{0};
    uint64_t key{0};
};

struct ResolvedDevice
{
    bool ok{false};
    bool isStandaloneIso{false};
    std::string devicePath;
};

struct OpticalOpenResult
{
    int fd{-1};
    int errNo{0};
};

struct CopyrightStatus
{
    uint8_t cpst{0};
    uint8_t rmi{0};
};

struct CprmMkbPackResponse
{
    uint8_t totalPacks{0};
    std::array<uint8_t, kCprmMkbPackSize> payload{};
};

class OpticalDeviceOps
{
public:
    virtual ~OpticalDeviceOps() = default;

    [[nodiscard]] virtual bool isOpticalPath(const std::filesystem::path& sourcePath) const                = 0;
    [[nodiscard]] virtual ResolvedDevice resolveBlockDevice(const std::filesystem::path& sourcePath) const = 0;
    [[nodiscard]] virtual OpticalOpenResult openDevice(const std::string& devicePath) const                = 0;
    virtual void closeDevice(int fd) const noexcept                                                        = 0;

    [[nodiscard]] virtual int readCopyright(int fd, CopyrightStatus& out) const                                    = 0;
    [[nodiscard]] virtual int readDiscKey(OpticalAgid session, std::span<uint8_t, kDvdBlockSize> out) const        = 0;
    [[nodiscard]] virtual int reportAgid(int fd, uint8_t& agidOut) const                                           = 0;
    [[nodiscard]] virtual int reportAgidCprm(int fd, uint8_t& agidOut) const                                       = 0;
    [[nodiscard]] virtual int invalidateAgid(OpticalAgid session) const                                            = 0;
    [[nodiscard]] virtual int sendChallenge(OpticalAgid session, std::span<const uint8_t, 10> chal) const          = 0;
    [[nodiscard]] virtual int reportKey1(OpticalAgid session, std::span<uint8_t, 5> key1Out) const                 = 0;
    [[nodiscard]] virtual int reportChallenge(OpticalAgid session, std::span<uint8_t, 10> chalOut) const           = 0;
    [[nodiscard]] virtual int sendKey2(OpticalAgid session, std::span<const uint8_t, 5> key2) const                = 0;
    [[nodiscard]] virtual int reportAsf(OpticalAgid session, int& asfOut) const                                    = 0;
    [[nodiscard]] virtual int readCprmMediaId(OpticalAgid session, std::span<uint8_t, kCprmMediaIdSize> out) const = 0;
    [[nodiscard]] virtual int readCprmMkbPack(OpticalAgid session, uint32_t packIndex, CprmMkbPackResponse& out) const
        = 0;
};

struct CpxmInitResult
{
    bool ok{false};
    ProtectionType protection{ProtectionType::Unprotected};
    bool isOpticalDisc{false};
    std::string errorMessage;
};

struct CppmKeys
{
    uint64_t idAlbum{0};
    uint64_t mediaKey{0};
};

struct CprmKeys
{
    uint64_t idMedia{0};
    uint64_t mediaKey{0};
    uint64_t vrKte{0};
    uint64_t vrKt{0};
    uint8_t initialApstb{0};
};

using FirstAobSectorReader = std::function<std::optional<std::array<uint8_t, kDvdBlockSize>>()>;

// Static constexpr key tables (all 35 CPPM keys and all 17 CPRM keys).
[[nodiscard]] std::span<const CpxmDeviceKey> cppmDeviceKeys() noexcept;
[[nodiscard]] std::span<const CpxmDeviceKey> cprmDeviceKeys() noexcept;

// C2 block cipher primitives (endian-independent, zero global mutable state).
[[nodiscard]] uint64_t c2Enc(uint64_t code, C2Key key) noexcept;
[[nodiscard]] uint64_t c2Dec(uint64_t code, C2Key key) noexcept;
[[nodiscard]] uint64_t c2G(uint64_t code, C2Key key) noexcept;
void c2Ecbc(std::span<uint8_t> buffer, C2Key key) noexcept;
void c2Dcbc(std::span<uint8_t> buffer, C2Key key) noexcept;

// CSS/CPPM bus-key challenge cipher.
[[nodiscard]] std::array<uint8_t, 5> cssCryptKey(CssKeyType keyType, uint8_t variant,
                                                 std::span<const uint8_t, 10> challenge) noexcept;

// MKB & VR_MANGR.IFO parsers (bounds-checked).
[[nodiscard]] std::optional<std::span<const uint8_t>> parseCppmMkbFile(std::span<const uint8_t> fileData) noexcept;
[[nodiscard]] std::optional<uint64_t> parseVrMangrKte(std::span<const uint8_t> fileData) noexcept;
[[nodiscard]] std::optional<uint64_t> processMkb(std::span<const uint8_t> mkbPayload,
                                                 std::span<const CpxmDeviceKey> devKeys) noexcept;

// MPEG-2 pack / PES scrambling & CCI helpers (bounds-checked, zero raw casts).
[[nodiscard]] bool isSectorPesScrambled(std::span<const uint8_t> sector) noexcept;
void resetSectorPesScrambling(std::span<uint8_t> sector) noexcept;
void resetSectorCci(std::span<uint8_t> sector) noexcept;

// Per-sector CPPM / CPRM decryption primitives.
bool cppmDecryptBlock(std::span<uint8_t, kDvdBlockSize> sector, CppmKeys keys, bool preserveCci) noexcept;
[[nodiscard]] CprmBlockStatus cprmDecryptBlock(std::span<uint8_t, kDvdBlockSize> sector, uint64_t vrKt, uint8_t apstb,
                                               bool preserveCci) noexcept;

// Pure Linux /sys & /proc/self/mountinfo parsers (zero subprocesses).
[[nodiscard]] std::optional<std::string> parseUeventDevName(std::string_view ueventContent);
[[nodiscard]] std::string unescapeMountInfoOctal(std::string_view input);
[[nodiscard]] std::optional<std::string> parseMountInfoBlockSource(std::string_view mountInfoContent,
                                                                   unsigned int majorNum, unsigned int minorNum);

class CpxmContext final : public BlockDecryptor
{
public:
    CpxmContext()           = default;
    ~CpxmContext() override = default;

    CpxmContext(const CpxmContext&)            = delete;
    CpxmContext& operator=(const CpxmContext&) = delete;

    void reset() noexcept;

    [[nodiscard]] CpxmInitResult init(const std::filesystem::path& sourcePath, const DvdaFileSystem* fs,
                                      const FirstAobSectorReader& firstAobReader = {},
                                      const OpticalDeviceOps* ops                = nullptr);

    void configureCppmForTesting(CppmKeys keys) noexcept;
    void configureCprmForTesting(CprmKeys keys) noexcept;

    [[nodiscard]] ProtectionType protectionType() const noexcept
    {
        return m_protection;
    }

    [[nodiscard]] bool isOpticalDisc() const noexcept
    {
        return m_isOpticalDisc;
    }

    [[nodiscard]] bool isActive() const noexcept override
    {
        return m_protection != ProtectionType::Unprotected;
    }

    [[nodiscard]] uint64_t idAlbumOrMedia() const noexcept
    {
        return m_idAlbumMedia;
    }

    [[nodiscard]] uint64_t mediaKey() const noexcept
    {
        return m_mediaKey;
    }

    [[nodiscard]] uint64_t vrKt() const noexcept
    {
        return m_vrKt;
    }

    [[nodiscard]] uint8_t cachedApstb() const noexcept
    {
        return static_cast<uint8_t>(m_apstbState.load(std::memory_order_relaxed) & 0xFFU);
    }

    [[nodiscard]] bool decryptBlocks(std::span<uint8_t> sectors, bool preserveCci) const override;

private:
    [[nodiscard]] CpxmInitResult initCppm(int fd, const OpticalDeviceOps& ops, const DvdaFileSystem& fs);
    [[nodiscard]] CpxmInitResult initCprm(int fd, const OpticalDeviceOps& ops, const DvdaFileSystem& fs);
    [[nodiscard]] bool decryptCprmSector(std::span<uint8_t, kDvdBlockSize> sector, bool preserveCci) const noexcept;

    ProtectionType m_protection{ProtectionType::Unprotected};
    bool m_isOpticalDisc{false};
    uint64_t m_idAlbumMedia{0};
    uint64_t m_mediaKey{0};
    uint64_t m_vrKte{0};
    uint64_t m_vrKt{0};
    // Low 8 bits: cached APSTB; bit 8 (0x0100U): confirmed via validated audio/video sync.
    mutable std::atomic<uint16_t> m_apstbState{0};
};

} // namespace dvda
