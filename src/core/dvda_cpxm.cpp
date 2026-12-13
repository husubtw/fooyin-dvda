// SPDX-License-Identifier: GPL-3.0-or-later
//
// Copyright (C) 2026 husubtw
//
// CPPM/CPRM C2 cipher, MKB processing, device key tables, and CSS bus-key
// authentication tables/logic adapted from VideoLAN libdvdcss / libdvdcpxm
// (GPL-2.0-or-later):
//   Copyright (C) 1999-2025 VideoLAN
//   Copyright (C) Maxim V. Anisiutkin <Maxim.Anisiutkin@gmail.com>
//   Copyright (C) 2025 Saifelden Ismail <saifeldenmi@gmail.com>

#include "core/dvda_cpxm.h"

#include "core/dvda_mlp.h"
#include "core/endian.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <linux/cdrom.h>
#include <ranges>
#include <scsi/sg.h>
#include <sstream>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <vector>

namespace dvda {

static_assert(DVD_INVALIDATE_AGID == 9, "Linux DVD_INVALIDATE_AGID must be 9 (never 0x3f)");

namespace {

constexpr uint64_t kMask56         = 0x00FFFFFFFFFFFFFFULL;
constexpr uint64_t kVerifyMagic    = 0xDEADBEEF00000000ULL;
constexpr uint64_t kVerifyMask     = 0xFFFFFFFF00000000ULL;
constexpr uint32_t kSgTimeoutMs    = 5000U;
constexpr size_t kSgSenseLen       = 32;
constexpr size_t kVrMangrMinBytes  = 512;
constexpr unsigned int kSrMajorNum = 11U; // Linux SCSI CD-ROM block major (/dev/sr*)
constexpr size_t kKeyBytes         = 5;
constexpr size_t kChallengeBytes   = 10;

template <unsigned int Shift>
constexpr uint8_t rol8(uint8_t value) noexcept
{
    const auto v = static_cast<unsigned int>(value);
    return static_cast<uint8_t>(((v << Shift) | (v >> (8U - Shift))) & 0xFFU);
}

template <unsigned int Shift>
constexpr uint32_t rol32(uint32_t value) noexcept
{
    return (value << Shift) | (value >> (32U - Shift));
}

// clang-format off
constexpr std::array<uint8_t, 256> kSbox = {
    0x3a, 0xd0, 0x9a, 0xb6, 0xf5, 0xc1, 0x16, 0xb7,
    0x58, 0xf6, 0xed, 0xe6, 0xd9, 0x8c, 0x57, 0xfc,
    0xfd, 0x4b, 0x9b, 0x47, 0x0e, 0x8e, 0xff, 0xf3,
    0xbb, 0xba, 0x0a, 0x80, 0x15, 0xd7, 0x2b, 0x36,
    0x6a, 0x43, 0x5a, 0x89, 0xb4, 0x5d, 0x71, 0x19,
    0x8f, 0xa0, 0x88, 0xb8, 0xe8, 0x8a, 0xc3, 0xae,
    0x7c, 0x4e, 0x3d, 0xb5, 0x96, 0xcc, 0x21, 0x00,
    0x1a, 0x6b, 0x12, 0xdb, 0x1f, 0xe4, 0x11, 0x9d,
    0xd3, 0x93, 0x68, 0xb0, 0x7f, 0x3b, 0x52, 0xb9,
    0x94, 0xdd, 0xa5, 0x1b, 0x46, 0x60, 0x31, 0xec,
    0xc9, 0xf8, 0xe9, 0x5e, 0x13, 0x98, 0xbf, 0x27,
    0x56, 0x08, 0x91, 0xe3, 0x6f, 0x20, 0x40, 0xb2,
    0x2c, 0xce, 0x02, 0x10, 0xe0, 0x18, 0xd5, 0x6c,
    0xde, 0xcd, 0x87, 0x79, 0xaf, 0xa9, 0x26, 0x50,
    0xf2, 0x33, 0x92, 0x6e, 0xc0, 0x3f, 0x39, 0x41,
    0xaa, 0x5b, 0x7d, 0x24, 0x03, 0xd6, 0x2f, 0xeb,
    0x0b, 0x99, 0x86, 0x4c, 0x51, 0x45, 0x8d, 0x2e,
    0xef, 0x07, 0x7b, 0xe2, 0x4d, 0x7a, 0xfe, 0x25,
    0x5c, 0x29, 0xa2, 0xa8, 0xb1, 0xf0, 0xb3, 0xc4,
    0x30, 0x7e, 0x63, 0x38, 0xcb, 0xf4, 0x4f, 0xd1,
    0xdf, 0x44, 0x32, 0xdc, 0x17, 0x5f, 0x66, 0x2a,
    0x81, 0x9e, 0x77, 0x4a, 0x65, 0x67, 0x34, 0xfa,
    0x54, 0x1e, 0x14, 0xbe, 0x04, 0xf1, 0xa7, 0x9c,
    0x8b, 0x37, 0xee, 0x85, 0xab, 0x22, 0x0f, 0x69,
    0xc5, 0xd4, 0x05, 0x84, 0xa4, 0x73, 0x42, 0xa1,
    0x64, 0xe1, 0x70, 0x83, 0x90, 0xc2, 0x48, 0x0d,
    0x61, 0x1c, 0xc6, 0x72, 0xfb, 0x76, 0x74, 0xe7,
    0x01, 0xd8, 0xc8, 0xd2, 0x75, 0xa3, 0xcf, 0x28,
    0x82, 0x1d, 0x49, 0x35, 0xc7, 0xbd, 0xca, 0xa6,
    0xac, 0x0c, 0x62, 0xad, 0xf9, 0x3c, 0xea, 0x2d,
    0x59, 0xda, 0x3e, 0x97, 0x6d, 0x09, 0xf7, 0x55,
    0xe5, 0x23, 0x53, 0x9f, 0x06, 0xbc, 0x95, 0x78,
};

consteval std::array<uint32_t, 256> buildSboxF() noexcept
{
    std::array<uint32_t, 256> table{};
    for(size_t i = 0; i < 256U; ++i) {
        const uint8_t base = kSbox[i];
        const uint8_t c1   = rol8<1U>(static_cast<uint8_t>(static_cast<uint32_t>(base) ^ 0x65U));
        const uint8_t c2   = rol8<5U>(static_cast<uint8_t>(static_cast<uint32_t>(base) ^ 0x2bU));
        const uint8_t c3   = rol8<2U>(static_cast<uint8_t>(static_cast<uint32_t>(base) ^ 0xc9U));
        const auto c0      = static_cast<uint8_t>(static_cast<uint32_t>(base) ^ static_cast<uint32_t>(i));
        table[i]           = (static_cast<uint32_t>(c3) << 24U) | (static_cast<uint32_t>(c2) << 16U)
                           | (static_cast<uint32_t>(c1) << 8U) | static_cast<uint32_t>(c0);
    }
    return table;
}

constexpr std::array<uint32_t, 256> kSboxF = buildSboxF();

// Full 35 CPPM device keys (from libdvdcpxm).
constexpr std::array<CpxmDeviceKey, 35> kCppmDeviceKeys = {{
    {.col = 0x00, .row = 0x2f90, .key = 0x55114d103e080cULL},
    {.col = 0x00, .row = 0x2814, .key = 0x03ba211ae3108eULL},
    {.col = 0x00, .row = 0x5f58, .key = 0x53e173beec3b8cULL},

    {.col = 0x00, .row = 0x4821, .key = 0x6d05086b755c81ULL},
    {.col = 0x01, .row = 0x091c, .key = 0x97ace18dd26973ULL},
    {.col = 0x02, .row = 0x012a, .key = 0xfefc0a25a38d42ULL},
    {.col = 0x03, .row = 0x469b, .key = 0x0780491970db2cULL},
    {.col = 0x04, .row = 0x0f9b, .key = 0x0bedd116d43484ULL},
    {.col = 0x05, .row = 0x59b2, .key = 0x566936bcebe294ULL},
    {.col = 0x06, .row = 0x5fc8, .key = 0xdc610f649b1fc0ULL},
    {.col = 0x07, .row = 0x11de, .key = 0x6ee01d3872c2d9ULL},
    {.col = 0x08, .row = 0x52b6, .key = 0xd0132c376e439bULL},
    {.col = 0x09, .row = 0x135f, .key = 0x800faa66206922ULL},
    {.col = 0x0a, .row = 0x3806, .key = 0x9d1aa1460885c2ULL},
    {.col = 0x0b, .row = 0x2da2, .key = 0x9833f21818ba33ULL},
    {.col = 0x0c, .row = 0x113f, .key = 0xd50aa7d022045aULL},
    {.col = 0x0d, .row = 0x11ec, .key = 0x88abee7bb83a32ULL},
    {.col = 0x0e, .row = 0x071b, .key = 0x9b45eea4e7d140ULL},
    {.col = 0x0f, .row = 0x5c55, .key = 0x5a49f860cca5cfULL},

    {.col = 0x00, .row = 0x0375, .key = 0x1a12793404c279ULL},
    {.col = 0x01, .row = 0x4307, .key = 0x61418b44cea550ULL},
    {.col = 0x02, .row = 0x1f70, .key = 0x52bde5b73adcdaULL},
    {.col = 0x03, .row = 0x1bbc, .key = 0x70a031ae493159ULL},
    {.col = 0x04, .row = 0x1f9d, .key = 0x0a570636aedb61ULL},
    {.col = 0x05, .row = 0x4e7b, .key = 0xc313563e7883e9ULL},
    {.col = 0x06, .row = 0x07c4, .key = 0x32c55f7bc42d45ULL},
    {.col = 0x07, .row = 0x4216, .key = 0x4f854df6c1d721ULL},
    {.col = 0x08, .row = 0x11c5, .key = 0xc0e3f0f3df33ccULL},
    {.col = 0x09, .row = 0x0486, .key = 0xbfca7754db5de6ULL},
    {.col = 0x0a, .row = 0x2f82, .key = 0xa964fc061af87cULL},
    {.col = 0x0b, .row = 0x236a, .key = 0xb96d68856c45d5ULL},
    {.col = 0x0c, .row = 0x5beb, .key = 0xd2ca3cbb7d13ccULL},
    {.col = 0x0d, .row = 0x3db6, .key = 0x58cf827ff3c540ULL},
    {.col = 0x0e, .row = 0x4b22, .key = 0xbb4037442a869cULL},
    {.col = 0x0f, .row = 0x59b5, .key = 0x3a83e0ddf37a6eULL},
},};

// Full 17 CPRM device keys (from libdvdcpxm).
constexpr std::array<CpxmDeviceKey, 17> kCprmDeviceKeys = {{
    {.col = 0x00, .row = 0x0a46, .key = 0x4e92de2092bed7ULL},

    {.col = 0x00, .row = 0x0809, .key = 0xd50fe4150d32d2ULL},
    {.col = 0x01, .row = 0x0719, .key = 0x3131c69e825462ULL},
    {.col = 0x02, .row = 0x0408, .key = 0x7c2e6878b3a494ULL},
    {.col = 0x03, .row = 0x040a, .key = 0x3c9f93ec5848a2ULL},
    {.col = 0x04, .row = 0x03bc, .key = 0x614f4bda9876a5ULL},
    {.col = 0x05, .row = 0x0812, .key = 0x2e901a9227fc47ULL},
    {.col = 0x06, .row = 0x090d, .key = 0xeebf4957d53d62ULL},
    {.col = 0x07, .row = 0x0322, .key = 0x6314ec2ca6b32bULL},
    {.col = 0x08, .row = 0x0035, .key = 0x14f6d08c096483ULL},
    {.col = 0x09, .row = 0x07c5, .key = 0x8f7eff1d689a81ULL},
    {.col = 0x0a, .row = 0x069a, .key = 0xff4b538492c611ULL},
    {.col = 0x0b, .row = 0x0bd8, .key = 0x909300c14c1467ULL},
    {.col = 0x0c, .row = 0x01d1, .key = 0xba5826ef832e2bULL},
    {.col = 0x0d, .row = 0x0583, .key = 0xa92e636998767dULL},
    {.col = 0x0e, .row = 0x02e8, .key = 0x313f0a51478df8ULL},
    {.col = 0x0f, .row = 0x08fc, .key = 0xd28ce525a2be4bULL},
},};

constexpr std::array<uint8_t, 256> kCryptTab0 = {
    0xB7, 0xF4, 0x82, 0x57, 0xDA, 0x4D, 0xDB, 0xE2,
    0x2F, 0x52, 0x1A, 0xA8, 0x68, 0x5A, 0x8A, 0xFF,
    0xFB, 0x0E, 0x6D, 0x35, 0xF7, 0x5C, 0x76, 0x12,
    0xCE, 0x25, 0x79, 0x29, 0x39, 0x62, 0x08, 0x24,
    0xA5, 0x85, 0x7B, 0x56, 0x01, 0x23, 0x68, 0xCF,
    0x0A, 0xE2, 0x5A, 0xED, 0x3D, 0x59, 0xB0, 0xA9,
    0xB0, 0x2C, 0xF2, 0xB8, 0xEF, 0x32, 0xA9, 0x40,
    0x80, 0x71, 0xAF, 0x1E, 0xDE, 0x8F, 0x58, 0x88,
    0xB8, 0x3A, 0xD0, 0xFC, 0xC4, 0x1E, 0xB5, 0xA0,
    0xBB, 0x3B, 0x0F, 0x01, 0x7E, 0x1F, 0x9F, 0xD9,
    0xAA, 0xB8, 0x3D, 0x9D, 0x74, 0x1E, 0x25, 0xDB,
    0x37, 0x56, 0x8F, 0x16, 0xBA, 0x49, 0x2B, 0xAC,
    0xD0, 0xBD, 0x95, 0x20, 0xBE, 0x7A, 0x28, 0xD0,
    0x51, 0x64, 0x63, 0x1C, 0x7F, 0x66, 0x10, 0xBB,
    0xC4, 0x56, 0x1A, 0x04, 0x6E, 0x0A, 0xEC, 0x9C,
    0xD6, 0xE8, 0x9A, 0x7A, 0xCF, 0x8C, 0xDB, 0xB1,
    0xEF, 0x71, 0xDE, 0x31, 0xFF, 0x54, 0x3E, 0x5E,
    0x07, 0x69, 0x96, 0xB0, 0xCF, 0xDD, 0x9E, 0x47,
    0xC7, 0x96, 0x8F, 0xE4, 0x2B, 0x59, 0xC6, 0xEE,
    0xB9, 0x86, 0x9A, 0x64, 0x84, 0x72, 0xE2, 0x5B,
    0xA2, 0x96, 0x58, 0x99, 0x50, 0x03, 0xF5, 0x38,
    0x4D, 0x02, 0x7D, 0xE7, 0x7D, 0x75, 0xA7, 0xB8,
    0x67, 0x87, 0x84, 0x3F, 0x1D, 0x11, 0xE5, 0xFC,
    0x1E, 0xD3, 0x83, 0x16, 0xA5, 0x29, 0xF6, 0xC7,
    0x15, 0x61, 0x29, 0x1A, 0x43, 0x4F, 0x9B, 0xAF,
    0xC5, 0x87, 0x34, 0x6C, 0x0F, 0x3B, 0xA8, 0x1D,
    0x45, 0x58, 0x25, 0xDC, 0xA8, 0xA3, 0x3B, 0xD1,
    0x79, 0x1B, 0x48, 0xF2, 0xE9, 0x93, 0x1F, 0xFC,
    0xDB, 0x2A, 0x90, 0xA9, 0x8A, 0x3D, 0x39, 0x18,
    0xA3, 0x8E, 0x58, 0x6C, 0xE0, 0x12, 0xBB, 0x25,
    0xCD, 0x71, 0x22, 0xA2, 0x64, 0xC6, 0xE7, 0xFB,
    0xAD, 0x94, 0x77, 0x04, 0x9A, 0x39, 0xCF, 0x7C,
};

constexpr std::array<uint8_t, 256> kCryptTab1 = {
    0x8C, 0x47, 0xB0, 0xE1, 0xEB, 0xFC, 0xEB, 0x56,
    0x10, 0xE5, 0x2C, 0x1A, 0x5D, 0xEF, 0xBE, 0x4F,
    0x08, 0x75, 0x97, 0x4B, 0x0E, 0x25, 0x8E, 0x6E,
    0x39, 0x5A, 0x87, 0x53, 0xC4, 0x1F, 0xF4, 0x5C,
    0x4E, 0xE6, 0x99, 0x30, 0xE0, 0x42, 0x88, 0xAB,
    0xE5, 0x85, 0xBC, 0x8F, 0xD8, 0x3C, 0x54, 0xC9,
    0x53, 0x47, 0x18, 0xD6, 0x06, 0x5B, 0x41, 0x2C,
    0x67, 0x1E, 0x41, 0x74, 0x33, 0xE2, 0xB4, 0xE0,
    0x23, 0x29, 0x42, 0xEA, 0x55, 0x0F, 0x25, 0xB4,
    0x24, 0x2C, 0x99, 0x13, 0xEB, 0x0A, 0x0B, 0xC9,
    0xF9, 0x63, 0x67, 0x43, 0x2D, 0xC7, 0x7D, 0x07,
    0x60, 0x89, 0xD1, 0xCC, 0xE7, 0x94, 0x77, 0x74,
    0x9B, 0x7E, 0xD7, 0xE6, 0xFF, 0xBB, 0x68, 0x14,
    0x1E, 0xA3, 0x25, 0xDE, 0x3A, 0xA3, 0x54, 0x7B,
    0x87, 0x9D, 0x50, 0xCA, 0x27, 0xC3, 0xA4, 0x50,
    0x91, 0x27, 0xD4, 0xB0, 0x82, 0x41, 0x97, 0x79,
    0x94, 0x82, 0xAC, 0xC7, 0x8E, 0xA5, 0x4E, 0xAA,
    0x78, 0x9E, 0xE0, 0x42, 0xBA, 0x28, 0xEA, 0xB7,
    0x74, 0xAD, 0x35, 0xDA, 0x92, 0x60, 0x7E, 0xD2,
    0x0E, 0xB9, 0x24, 0x5E, 0x39, 0x4F, 0x5E, 0x63,
    0x09, 0xB5, 0xFA, 0xBF, 0xF1, 0x22, 0x55, 0x1C,
    0xE2, 0x25, 0xDB, 0xC5, 0xD8, 0x50, 0x03, 0x98,
    0xC4, 0xAC, 0x2E, 0x11, 0xB4, 0x38, 0x4D, 0xD0,
    0xB9, 0xFC, 0x2D, 0x3C, 0x08, 0x04, 0x5A, 0xEF,
    0xCE, 0x32, 0xFB, 0x4C, 0x92, 0x1E, 0x4B, 0xFB,
    0x1A, 0xD0, 0xE2, 0x3E, 0xDA, 0x6E, 0x7C, 0x4D,
    0x56, 0xC3, 0x3F, 0x42, 0xB1, 0x3A, 0x23, 0x4D,
    0x6E, 0x84, 0x56, 0x68, 0xF4, 0x0E, 0x03, 0x64,
    0xD0, 0xA9, 0x92, 0x2F, 0x8B, 0xBC, 0x39, 0x9C,
    0xAC, 0x09, 0x5E, 0xEE, 0xE5, 0x97, 0xBF, 0xA5,
    0xCE, 0xFA, 0x28, 0x2C, 0x6D, 0x4F, 0xEF, 0x77,
    0xAA, 0x1B, 0x79, 0x8E, 0x97, 0xB4, 0xC3, 0xF4,
};

constexpr std::array<uint8_t, 256> kCryptTab2 = {
    0xB7, 0x75, 0x81, 0xD5, 0xDC, 0xCA, 0xDE, 0x66,
    0x23, 0xDF, 0x15, 0x26, 0x62, 0xD1, 0x83, 0x77,
    0xE3, 0x97, 0x76, 0xAF, 0xE9, 0xC3, 0x6B, 0x8E,
    0xDA, 0xB0, 0x6E, 0xBF, 0x2B, 0xF1, 0x19, 0xB4,
    0x95, 0x34, 0x48, 0xE4, 0x37, 0x94, 0x5D, 0x7B,
    0x36, 0x5F, 0x65, 0x53, 0x07, 0xE2, 0x89, 0x11,
    0x98, 0x85, 0xD9, 0x12, 0xC1, 0x9D, 0x84, 0xEC,
    0xA4, 0xD4, 0x88, 0xB8, 0xFC, 0x2C, 0x79, 0x28,
    0xD8, 0xDB, 0xB3, 0x1E, 0xA2, 0xF9, 0xD0, 0x44,
    0xD7, 0xD6, 0x60, 0xEF, 0x14, 0xF4, 0xF6, 0x31,
    0xD2, 0x41, 0x46, 0x67, 0x0A, 0xE1, 0x58, 0x27,
    0x43, 0xA3, 0xF8, 0xE0, 0xC8, 0xBA, 0x5A, 0x5C,
    0x80, 0x6C, 0xC6, 0xF2, 0xE8, 0xAD, 0x7D, 0x04,
    0x0D, 0xB9, 0x3C, 0xC2, 0x25, 0xBD, 0x49, 0x63,
    0x8C, 0x9F, 0x51, 0xCE, 0x20, 0xC5, 0xA1, 0x50,
    0x92, 0x2D, 0xDD, 0xBC, 0x8D, 0x4F, 0x9A, 0x71,
    0x2F, 0x30, 0x1D, 0x73, 0x39, 0x13, 0xFB, 0x1A,
    0xCB, 0x24, 0x59, 0xFE, 0x05, 0x96, 0x57, 0x0F,
    0x1F, 0xCF, 0x54, 0xBE, 0xF5, 0x06, 0x1B, 0xB2,
    0x6D, 0xD3, 0x4D, 0x32, 0x56, 0x21, 0x33, 0x0B,
    0x52, 0xE7, 0xAB, 0xEB, 0xA6, 0x74, 0x00, 0x4C,
    0xB1, 0x7F, 0x82, 0x99, 0x87, 0x0E, 0x5E, 0xC0,
    0x8F, 0xEE, 0x6F, 0x55, 0xF3, 0x7E, 0x08, 0x90,
    0xFA, 0xB6, 0x64, 0x70, 0x47, 0x4A, 0x17, 0xA7,
    0xB5, 0x40, 0x8A, 0x38, 0xE5, 0x68, 0x3E, 0x8B,
    0x69, 0xAA, 0x9B, 0x42, 0xA5, 0x10, 0x01, 0x35,
    0xFD, 0x61, 0x9E, 0xE6, 0x16, 0x9C, 0x86, 0xED,
    0xCD, 0x2E, 0xFF, 0xC4, 0x5B, 0xA0, 0xAE, 0xCC,
    0x4B, 0x3B, 0x03, 0xBB, 0x1C, 0x2A, 0xAC, 0x0C,
    0x3F, 0x93, 0xC7, 0x72, 0x7A, 0x09, 0x22, 0x3D,
    0x45, 0x78, 0xA9, 0xA8, 0xEA, 0xC9, 0x6A, 0xF7,
    0x29, 0x91, 0xF0, 0x02, 0x18, 0x3A, 0x4E, 0x7C,
};

constexpr std::array<uint8_t, 288> kCryptTab3 = {
    0x73, 0x51, 0x95, 0xE1, 0x12, 0xE4, 0xC0, 0x58,
    0xEE, 0xF2, 0x08, 0x1B, 0xA9, 0xFA, 0x98, 0x4C,
    0xA7, 0x33, 0xE2, 0x1B, 0xA7, 0x6D, 0xF5, 0x30,
    0x97, 0x1D, 0xF3, 0x02, 0x60, 0x5A, 0x82, 0x0F,
    0x91, 0xD0, 0x9C, 0x10, 0x39, 0x7A, 0x83, 0x85,
    0x3B, 0xB2, 0xB8, 0xAE, 0x0C, 0x09, 0x52, 0xEA,
    0x1C, 0xE1, 0x8D, 0x66, 0x4F, 0xF3, 0xDA, 0x92,
    0x29, 0xB9, 0xD5, 0xC5, 0x77, 0x47, 0x22, 0x53,
    0x14, 0xF7, 0xAF, 0x22, 0x64, 0xDF, 0xC6, 0x72,
    0x12, 0xF3, 0x75, 0xDA, 0xD7, 0xD7, 0xE5, 0x02,
    0x9E, 0xED, 0xDA, 0xDB, 0x4C, 0x47, 0xCE, 0x91,
    0x06, 0x06, 0x6D, 0x55, 0x8B, 0x19, 0xC9, 0xEF,
    0x8C, 0x80, 0x1A, 0x0E, 0xEE, 0x4B, 0xAB, 0xF2,
    0x08, 0x5C, 0xE9, 0x37, 0x26, 0x5E, 0x9A, 0x90,
    0x00, 0xF3, 0x0D, 0xB2, 0xA6, 0xA3, 0xF7, 0x26,
    0x17, 0x48, 0x88, 0xC9, 0x0E, 0x2C, 0xC9, 0x02,
    0xE7, 0x18, 0x05, 0x4B, 0xF3, 0x39, 0xE1, 0x20,
    0x02, 0x0D, 0x40, 0xC7, 0xCA, 0xB9, 0x48, 0x30,
    0x57, 0x67, 0xCC, 0x06, 0xBF, 0xAC, 0x81, 0x08,
    0x24, 0x7A, 0xD4, 0x8B, 0x19, 0x8E, 0xAC, 0xB4,
    0x5A, 0x0F, 0x73, 0x13, 0xAC, 0x9E, 0xDA, 0xB6,
    0xB8, 0x96, 0x5B, 0x60, 0x88, 0xE1, 0x81, 0x3F,
    0x07, 0x86, 0x37, 0x2D, 0x79, 0x14, 0x52, 0xEA,
    0x73, 0xDF, 0x3D, 0x09, 0xC8, 0x25, 0x48, 0xD8,
    0x75, 0x60, 0x9A, 0x08, 0x27, 0x4A, 0x2C, 0xB9,
    0xA8, 0x8B, 0x8A, 0x73, 0x62, 0x37, 0x16, 0x02,
    0xBD, 0xC1, 0x0E, 0x56, 0x54, 0x3E, 0x14, 0x5F,
    0x8C, 0x8F, 0x6E, 0x75, 0x1C, 0x07, 0x39, 0x7B,
    0x4B, 0xDB, 0xD3, 0x4B, 0x1E, 0xC8, 0x7E, 0xFE,
    0x3E, 0x72, 0x16, 0x83, 0x7D, 0xEE, 0xF5, 0xCA,
    0xC5, 0x18, 0xF9, 0xD8, 0x68, 0xAB, 0x38, 0x85,
    0xA8, 0xF0, 0xA1, 0x73, 0x9F, 0x5D, 0x19, 0x0B,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x33, 0x72, 0x39, 0x25, 0x67, 0x26, 0x6D, 0x71,
    0x36, 0x77, 0x3C, 0x20, 0x62, 0x23, 0x68, 0x74,
    0xC3, 0x82, 0xC9, 0x15, 0x57, 0x16, 0x5D, 0x81,
};

constexpr std::array<std::array<uint8_t, 10>, 3> kPermChallenge = {{
    {1, 3, 0, 7, 5, 2, 9, 6, 4, 8},
    {6, 1, 9, 3, 8, 5, 7, 4, 0, 2},
    {4, 0, 3, 5, 7, 2, 8, 6, 1, 9},
},};

constexpr std::array<std::array<uint8_t, 32>, 2> kPermVariant = {{
    {
        0x0a, 0x08, 0x0e, 0x0c, 0x0b, 0x09, 0x0f, 0x0d,
        0x1a, 0x18, 0x1e, 0x1c, 0x1b, 0x19, 0x1f, 0x1d,
        0x02, 0x00, 0x06, 0x04, 0x03, 0x01, 0x07, 0x05,
        0x12, 0x10, 0x16, 0x14, 0x13, 0x11, 0x17, 0x15,
    },
    {
        0x12, 0x1a, 0x16, 0x1e, 0x02, 0x0a, 0x06, 0x0e,
        0x10, 0x18, 0x14, 0x1c, 0x00, 0x08, 0x04, 0x0c,
        0x13, 0x1b, 0x17, 0x1f, 0x03, 0x0b, 0x07, 0x0f,
        0x11, 0x19, 0x15, 0x1d, 0x01, 0x09, 0x05, 0x0d,
    },
},};

constexpr std::array<uint8_t, 32> kVariants = {
    0xB7, 0x74, 0x85, 0xD0, 0xCC, 0xDB, 0xCA, 0x73,
    0x03, 0xFE, 0x31, 0x03, 0x52, 0xE0, 0xB7, 0x42,
    0x63, 0x16, 0xF2, 0x2A, 0x79, 0x52, 0xFF, 0x1B,
    0x7A, 0x11, 0xCA, 0x1A, 0x9B, 0x40, 0xAD, 0x01,
};

constexpr std::array<uint8_t, 5> kSecret = {0x55, 0xD6, 0xC4, 0xC5, 0x28};
// clang-format on

void writeBe64(std::span<uint8_t> buf, size_t offset, uint64_t value) noexcept
{
    buf[offset]     = static_cast<uint8_t>((value >> 56U) & 0xFFU);
    buf[offset + 1] = static_cast<uint8_t>((value >> 48U) & 0xFFU);
    buf[offset + 2] = static_cast<uint8_t>((value >> 40U) & 0xFFU);
    buf[offset + 3] = static_cast<uint8_t>((value >> 32U) & 0xFFU);
    buf[offset + 4] = static_cast<uint8_t>((value >> 24U) & 0xFFU);
    buf[offset + 5] = static_cast<uint8_t>((value >> 16U) & 0xFFU);
    buf[offset + 6] = static_cast<uint8_t>((value >> 8U) & 0xFFU);
    buf[offset + 7] = static_cast<uint8_t>(value & 0xFFU);
}

uint32_t c2RoundF(uint32_t code, uint32_t roundKey) noexcept
{
    uint32_t work = code + roundKey;
    work ^= kSboxF[work & 0xFFU];
    work ^= rol32<9U>(work) ^ rol32<22U>(work);
    return work;
}

struct C2SubkeySpec
{
    uint64_t key{0};
    size_t rounds{10};
};

void buildC2Subkeys(C2SubkeySpec spec, std::array<uint32_t, 10>& sk) noexcept
{
    auto ktmpa = static_cast<uint32_t>((spec.key >> 32U) & 0x00FFFFFFULL);
    auto ktmpb = static_cast<uint32_t>(spec.key & 0xFFFFFFFFULL);
    for(size_t round = 0; round < spec.rounds; ++round) {
        ktmpa &= 0x00FFFFFFU;
        const auto sboxIdx   = static_cast<size_t>((ktmpa & 0xFFU) ^ static_cast<uint32_t>(round));
        sk[round]            = ktmpb + (static_cast<uint32_t>(kSbox[sboxIdx]) << 4U);
        const uint32_t ktmpc = ktmpb >> (32U - 17U);
        const uint32_t ktmpd = ktmpa >> (24U - 17U);
        ktmpa                = (ktmpa << 17U) | ktmpc;
        ktmpb                = (ktmpb << 17U) | ktmpd;
    }
}

bool hasPackStartCode(std::span<const uint8_t> sector) noexcept
{
    return sector.size() >= 14U && sector[0] == 0x00U && sector[1] == 0x00U && sector[2] == 0x01U && sector[3] == 0xBAU;
}

constexpr uint16_t kApstbConfirmedFlag = 0x0100U;

bool hasPesOptionalHeader(uint8_t streamId) noexcept
{
    if(streamId < 0xBDU) {
        return false;
    }
    switch(streamId) {
        case 0xBEU: // padding_stream (0xFF fill bytes)
        case 0xBFU: // private_stream_2 (DVD nav pack)
        case 0xF0U: // ECM_stream
        case 0xF1U: // EMM_stream
        case 0xF2U: // DSMCC_stream
        case 0xF8U: // ITU-T H.222.1 type E
        case 0xFFU: // program_stream_directory
            return false;
        default:
            return true;
    }
}

std::optional<size_t> pesScramblingByteOffset(std::span<const uint8_t> sector) noexcept
{
    if(!hasPackStartCode(sector)) {
        return std::nullopt;
    }
    const size_t pesOffset = 14U + static_cast<size_t>(sector[13] & 0x07U);
    if(pesOffset + 7U > sector.size()) {
        return std::nullopt;
    }
    if(sector[pesOffset] != 0x00U || sector[pesOffset + 1U] != 0x00U || sector[pesOffset + 2U] != 0x01U) {
        return std::nullopt;
    }
    if(!hasPesOptionalHeader(sector[pesOffset + 3U])) {
        return std::nullopt;
    }
    return pesOffset + 6U;
}

enum class CprmSectorKind : uint8_t
{
    Other = 0,
    DvdaLpcm,
    DvdaMlp,
    MpegVideo,
};

// Inspects the unencrypted first 128 bytes of a 2048-byte DVD pack to identify its PES payload type.
CprmSectorKind detectCprmSectorKind(std::span<const uint8_t, kDvdBlockSize> sector) noexcept
{
    if(!hasPackStartCode(sector)) {
        return CprmSectorKind::Other;
    }
    const size_t pesOff = 14U + static_cast<size_t>(sector[13] & 0x07U);
    if(pesOff + 9U > kCpxmHeaderSize || sector[pesOff] != 0x00U || sector[pesOff + 1U] != 0x00U
       || sector[pesOff + 2U] != 0x01U) {
        return CprmSectorKind::Other;
    }
    const uint8_t pesSid = sector[pesOff + 3U];
    if(pesSid >= 0xE0U && pesSid <= 0xEFU) {
        return CprmSectorKind::MpegVideo;
    }
    if(pesSid == 0xBDU) {
        const size_t ps1Off = pesOff + 9U + static_cast<size_t>(sector[pesOff + 8U]);
        if(ps1Off + 4U <= kCpxmHeaderSize) {
            const uint8_t subId = sector[ps1Off];
            if(subId == 0xA0U) {
                return CprmSectorKind::DvdaLpcm;
            }
            if(subId == 0xA1U) {
                return CprmSectorKind::DvdaMlp;
            }
        }
    }
    return CprmSectorKind::Other;
}

bool isValidMpegVideoPayload(std::span<const uint8_t> sector) noexcept
{
    // Scan the decrypted payload region [128, 2048) for MPEG-2 Video start codes (B3, B8, 00).
    for(size_t i = kCpxmHeaderSize; i + 4U <= sector.size(); ++i) {
        if(sector[i] == 0x00U && sector[i + 1] == 0x00U && sector[i + 2] == 0x01U) {
            const uint8_t code = sector[i + 3];
            if(code == 0xB3U || code == 0xB8U || code == 0x00U) {
                return true;
            }
        }
    }
    return false;
}

std::optional<std::string> readWholeTextFile(const std::filesystem::path& filePath)
{
    std::ifstream ifs(filePath, std::ios::in | std::ios::binary);
    if(!ifs.is_open()) {
        return std::nullopt;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

std::optional<std::array<uint8_t, kVrMangrMinBytes>> readFsVrMangrHeader(const DvdaFileSystem& fs)
{
    auto stream = fs.openFile("/DVD_RTAV/VR_MANGR.IFO");
    if(!stream || stream->size() < kVrMangrMinBytes) {
        return std::nullopt;
    }
    std::array<uint8_t, kVrMangrMinBytes> hdr{};
    if(stream->readExactAt(0, hdr) != hdr.size()) {
        return std::nullopt;
    }
    return hdr;
}

bool verifyBlockDeviceStat(const std::string& candidatePath, dev_t expectedDev) noexcept
{
    struct stat devSt{};
    if(::stat(candidatePath.c_str(), &devSt) != 0) {
        return false;
    }
    return S_ISBLK(devSt.st_mode) && devSt.st_rdev == expectedDev;
}

int sendSgRead(int fd, std::array<uint8_t, 12>& cdb, std::span<uint8_t> dataBuf) noexcept
{
    std::array<uint8_t, kSgSenseLen> sense{};
    sg_io_hdr_t ioHdr{};
    ioHdr.interface_id    = 'S';
    ioHdr.dxfer_direction = SG_DXFER_FROM_DEV;
    ioHdr.cmd_len         = static_cast<unsigned char>(cdb.size());
    ioHdr.mx_sb_len       = static_cast<unsigned char>(sense.size());
    ioHdr.dxfer_len       = static_cast<unsigned int>(dataBuf.size());
    ioHdr.dxferp          = dataBuf.data();
    ioHdr.cmdp            = cdb.data();
    ioHdr.sbp             = sense.data();
    ioHdr.timeout         = kSgTimeoutMs;

    if(::ioctl(fd, SG_IO, &ioHdr) != 0) {
        return (errno != 0) ? errno : EIO;
    }
    if(((ioHdr.info & SG_INFO_OK_MASK) != SG_INFO_OK) || ioHdr.status != 0U || ioHdr.host_status != 0U
       || ioHdr.driver_status != 0U) {
        return EIO;
    }
    return 0;
}

CpxmInitResult makeUnprotectedResult(bool isOpticalDisc)
{
    return CpxmInitResult{
        .ok            = true,
        .protection    = ProtectionType::Unprotected,
        .isOpticalDisc = isOpticalDisc,
        .errorMessage  = {},
    };
}

CpxmInitResult makeInitError(bool isOpticalDisc, std::string message)
{
    return CpxmInitResult{
        .ok            = false,
        .protection    = ProtectionType::Unprotected,
        .isOpticalDisc = isOpticalDisc,
        .errorMessage  = std::move(message),
    };
}

class LinuxOpticalDeviceOps final : public OpticalDeviceOps
{
public:
    [[nodiscard]] bool isOpticalPath(const std::filesystem::path& sourcePath) const override
    {
        struct stat st{};
        if(::stat(sourcePath.c_str(), &st) != 0) {
            return false;
        }
        const dev_t backingDev = S_ISBLK(st.st_mode) ? st.st_rdev : st.st_dev;
        return major(backingDev) == kSrMajorNum;
    }

    [[nodiscard]] ResolvedDevice resolveBlockDevice(const std::filesystem::path& sourcePath) const override
    {
        struct stat st{};
        if(::stat(sourcePath.c_str(), &st) != 0) {
            return {};
        }
        if(S_ISBLK(st.st_mode)) {
            if(major(st.st_rdev) != kSrMajorNum) {
                return {};
            }
            return ResolvedDevice{.ok = true, .isStandaloneIso = false, .devicePath = sourcePath.string()};
        }
        if(S_ISREG(st.st_mode) && toLowerAscii(sourcePath.extension().string()) == ".iso") {
            return ResolvedDevice{.ok = true, .isStandaloneIso = true, .devicePath = {}};
        }

        const unsigned int maj = major(st.st_dev);
        const unsigned int min = minor(st.st_dev);
        if(maj != kSrMajorNum) {
            return {};
        }

        // 1. Primary: /sys/dev/block/<major>:<minor>/uevent -> DEVNAME=<name> -> /dev/<name>
        const std::string ueventPath = "/sys/dev/block/" + std::to_string(maj) + ":" + std::to_string(min) + "/uevent";
        if(const auto ueventText = readWholeTextFile(ueventPath)) {
            if(const auto devName = parseUeventDevName(*ueventText)) {
                const std::string candidate = "/dev/" + *devName;
                if(verifyBlockDeviceStat(candidate, st.st_dev)) {
                    return ResolvedDevice{.ok = true, .isStandaloneIso = false, .devicePath = candidate};
                }
            }
        }

        // 2. Fallback: /proc/self/mountinfo
        if(const auto mountInfoText = readWholeTextFile("/proc/self/mountinfo")) {
            if(const auto source = parseMountInfoBlockSource(*mountInfoText, maj, min)) {
                if(verifyBlockDeviceStat(*source, st.st_dev)) {
                    return ResolvedDevice{.ok = true, .isStandaloneIso = false, .devicePath = *source};
                }
            }
        }

        return {};
    }

    [[nodiscard]] OpticalOpenResult openDevice(const std::string& devicePath) const override
    {
        const int fd = ::open(devicePath.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if(fd < 0) {
            return OpticalOpenResult{.fd = -1, .errNo = errno};
        }
        return OpticalOpenResult{.fd = fd, .errNo = 0};
    }

    void closeDevice(int fd) const noexcept override
    {
        if(fd >= 0) {
            ::close(fd);
        }
    }

    [[nodiscard]] int readCopyright(int fd, CopyrightStatus& out) const override
    {
        dvd_struct dvd{};
        dvd.type                = DVD_STRUCT_COPYRIGHT;
        dvd.copyright.layer_num = 0;
        if(::ioctl(fd, DVD_READ_STRUCT, &dvd) < 0) {
            return (errno != 0) ? errno : EIO;
        }
        out.cpst = dvd.copyright.cpst;
        out.rmi  = dvd.copyright.rmi;
        return 0;
    }

    [[nodiscard]] int readDiscKey(OpticalAgid session, std::span<uint8_t, kDvdBlockSize> out) const override
    {
        dvd_struct dvd{};
        dvd.type         = DVD_STRUCT_DISCKEY;
        dvd.disckey.agid = session.agid;
        if(::ioctl(session.fd, DVD_READ_STRUCT, &dvd) < 0) {
            return (errno != 0) ? errno : EIO;
        }
        std::memcpy(out.data(), dvd.disckey.value, kDvdBlockSize);
        return 0;
    }

    [[nodiscard]] int reportAgid(int fd, uint8_t& agidOut) const override
    {
        dvd_authinfo ai{};
        ai.type     = DVD_LU_SEND_AGID;
        ai.lsa.agid = 0;
        if(::ioctl(fd, DVD_AUTH, &ai) < 0) {
            return (errno != 0) ? errno : EIO;
        }
        agidOut = ai.lsa.agid;
        return 0;
    }

    [[nodiscard]] int reportAgidCprm(int fd, uint8_t& agidOut) const override
    {
        std::array<uint8_t, 12> cdb = {
            0xA4U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x08U, 0x11U, 0x00U,
        };
        std::array<uint8_t, 8> buf{};
        const int err = sendSgRead(fd, cdb, buf);
        if(err != 0) {
            return err;
        }
        agidOut = static_cast<uint8_t>(static_cast<uint32_t>(buf[7]) >> 6U);
        return 0;
    }

    [[nodiscard]] int invalidateAgid(OpticalAgid session) const override
    {
        dvd_authinfo ai{};
        ai.type     = DVD_INVALIDATE_AGID;
        ai.lsa.agid = session.agid;
        if(::ioctl(session.fd, DVD_AUTH, &ai) < 0) {
            return (errno != 0) ? errno : EIO;
        }
        return 0;
    }

    [[nodiscard]] int sendChallenge(OpticalAgid session, std::span<const uint8_t, 10> chal) const override
    {
        dvd_authinfo ai{};
        ai.type     = DVD_HOST_SEND_CHALLENGE;
        ai.hsc.agid = session.agid;
        std::memcpy(ai.hsc.chal, chal.data(), chal.size());
        if(::ioctl(session.fd, DVD_AUTH, &ai) < 0) {
            return (errno != 0) ? errno : EIO;
        }
        return 0;
    }

    [[nodiscard]] int reportKey1(OpticalAgid session, std::span<uint8_t, 5> key1Out) const override
    {
        dvd_authinfo ai{};
        ai.type     = DVD_LU_SEND_KEY1;
        ai.lsk.agid = session.agid;
        if(::ioctl(session.fd, DVD_AUTH, &ai) < 0) {
            return (errno != 0) ? errno : EIO;
        }
        std::memcpy(key1Out.data(), ai.lsk.key, key1Out.size());
        return 0;
    }

    [[nodiscard]] int reportChallenge(OpticalAgid session, std::span<uint8_t, 10> chalOut) const override
    {
        dvd_authinfo ai{};
        ai.type     = DVD_LU_SEND_CHALLENGE;
        ai.lsc.agid = session.agid;
        if(::ioctl(session.fd, DVD_AUTH, &ai) < 0) {
            return (errno != 0) ? errno : EIO;
        }
        std::memcpy(chalOut.data(), ai.lsc.chal, chalOut.size());
        return 0;
    }

    [[nodiscard]] int sendKey2(OpticalAgid session, std::span<const uint8_t, 5> key2) const override
    {
        dvd_authinfo ai{};
        ai.type     = DVD_HOST_SEND_KEY2;
        ai.hsk.agid = session.agid;
        std::memcpy(ai.hsk.key, key2.data(), key2.size());
        if(::ioctl(session.fd, DVD_AUTH, &ai) < 0) {
            return (errno != 0) ? errno : EIO;
        }
        return 0;
    }

    [[nodiscard]] int reportAsf(OpticalAgid session, int& asfOut) const override
    {
        dvd_authinfo ai{};
        ai.type       = DVD_LU_SEND_ASF;
        ai.lsasf.agid = session.agid;
        ai.lsasf.asf  = 0;
        if(::ioctl(session.fd, DVD_AUTH, &ai) < 0) {
            return (errno != 0) ? errno : EIO;
        }
        asfOut = static_cast<int>(ai.lsasf.asf);
        return 0;
    }

    [[nodiscard]] int readCprmMediaId(OpticalAgid session, std::span<uint8_t, kCprmMediaIdSize> out) const override
    {
        std::array<uint8_t, 12> cdb = {
            0xADU,
            0x00U,
            0x00U,
            0x00U,
            0x00U,
            0x00U,
            0x00U,
            0x06U,
            0x00U,
            0x18U,
            static_cast<uint8_t>(static_cast<uint32_t>(session.agid) << 6U),
            0x00U,
        };
        std::array<uint8_t, kCprmMediaIdSize + 4U> buf{};
        const int err = sendSgRead(session.fd, cdb, buf);
        if(err != 0) {
            return err;
        }
        std::memcpy(out.data(), buf.data() + 4U, kCprmMediaIdSize);
        return 0;
    }

    [[nodiscard]] int readCprmMkbPack(OpticalAgid session, uint32_t packIndex, CprmMkbPackResponse& out) const override
    {
        std::array<uint8_t, 12> cdb = {
            0xADU,
            0x00U,
            static_cast<uint8_t>((packIndex >> 24U) & 0xFFU),
            static_cast<uint8_t>((packIndex >> 16U) & 0xFFU),
            static_cast<uint8_t>((packIndex >> 8U) & 0xFFU),
            static_cast<uint8_t>(packIndex & 0xFFU),
            0x00U,
            0x07U,
            0x60U,
            0x04U,
            static_cast<uint8_t>(static_cast<uint32_t>(session.agid) << 6U),
            0x00U,
        };
        std::vector<uint8_t> buf(kCprmMkbPackSize + 4U, 0U);
        const int err = sendSgRead(session.fd, cdb, buf);
        if(err != 0) {
            return err;
        }
        out.totalPacks = buf[3];
        std::memcpy(out.payload.data(), buf.data() + 4U, kCprmMkbPackSize);
        return 0;
    }
};

class ScopedOpticalFd
{
public:
    ScopedOpticalFd(const OpticalDeviceOps& ops, int fd) noexcept
        : m_ops(&ops)
        , m_fd(fd)
    { }

    ~ScopedOpticalFd()
    {
        reset();
    }

    ScopedOpticalFd(const ScopedOpticalFd&)            = delete;
    ScopedOpticalFd& operator=(const ScopedOpticalFd&) = delete;

    void reset() noexcept
    {
        if(m_fd >= 0 && m_ops != nullptr) {
            m_ops->closeDevice(m_fd);
            m_fd = -1;
        }
    }

    [[nodiscard]] int get() const noexcept
    {
        return m_fd;
    }

private:
    const OpticalDeviceOps* m_ops{nullptr};
    int m_fd{-1};
};

class ScopedAgid
{
public:
    ScopedAgid(const OpticalDeviceOps& ops, OpticalAgid session) noexcept
        : m_ops(&ops)
        , m_session(session)
        , m_active(true)
    { }

    ~ScopedAgid()
    {
        if(m_active && m_ops != nullptr) {
            static_cast<void>(m_ops->invalidateAgid(m_session));
        }
    }

    ScopedAgid(const ScopedAgid&)            = delete;
    ScopedAgid& operator=(const ScopedAgid&) = delete;

    void dismiss() noexcept
    {
        m_active = false;
    }

private:
    const OpticalDeviceOps* m_ops{nullptr};
    OpticalAgid m_session{};
    bool m_active{false};
};

struct BusKeySession
{
    OpticalAgid auth{};
    std::array<uint8_t, kKeyBytes> busKey{};
};

int acquireAgid(int fd, const OpticalDeviceOps& ops, bool isCprm, uint8_t& agidOut)
{
    const auto tryReport = [&] {
        if(isCprm && ops.reportAgidCprm(fd, agidOut) == 0) {
            return 0;
        }
        return ops.reportAgid(fd, agidOut);
    };

    if(tryReport() == 0) {
        return 0;
    }
    for(uint8_t candidate = 0; candidate < 4U; ++candidate) {
        static_cast<void>(ops.invalidateAgid(OpticalAgid{.fd = fd, .agid = candidate}));
        if(tryReport() == 0) {
            return 0;
        }
    }
    return EIO;
}

std::optional<BusKeySession> establishBusKey(int fd, const OpticalDeviceOps& ops, bool isCprm)
{
    BusKeySession session;
    session.auth.fd = fd;
    if(acquireAgid(fd, ops, isCprm, session.auth.agid) != 0) {
        return std::nullopt;
    }
    ScopedAgid agidGuard(ops, session.auth);

    std::array<uint8_t, kChallengeBytes> challenge{};
    std::array<uint8_t, kChallengeBytes> wireChal{};
    for(size_t i = 0; i < kChallengeBytes; ++i) {
        challenge[i]     = static_cast<uint8_t>(i);
        wireChal[9U - i] = challenge[i];
    }

    if(ops.sendChallenge(session.auth, wireChal) != 0) {
        return std::nullopt;
    }

    std::array<uint8_t, kKeyBytes> wireKey1{};
    if(ops.reportKey1(session.auth, wireKey1) != 0) {
        return std::nullopt;
    }

    std::array<uint8_t, kKeyBytes> key1{};
    for(size_t i = 0; i < kKeyBytes; ++i) {
        key1[i] = wireKey1[4U - i];
    }

    std::optional<uint8_t> matchedVariant;
    for(uint8_t variant = 0; variant < 32U; ++variant) {
        if(cssCryptKey(CssKeyType::Key1, variant, challenge) == key1) {
            matchedVariant = variant;
            break;
        }
    }
    if(!matchedVariant) {
        return std::nullopt;
    }

    if(ops.reportChallenge(session.auth, wireChal) != 0) {
        return std::nullopt;
    }
    for(size_t i = 0; i < kChallengeBytes; ++i) {
        challenge[i] = wireChal[9U - i];
    }

    const auto key2 = cssCryptKey(CssKeyType::Key2, *matchedVariant, challenge);
    std::array<uint8_t, kKeyBytes> wireKey2{};
    for(size_t i = 0; i < kKeyBytes; ++i) {
        wireKey2[4U - i] = key2[i];
    }
    if(ops.sendKey2(session.auth, wireKey2) != 0) {
        return std::nullopt;
    }

    std::ranges::copy(key1, challenge.begin());
    std::ranges::copy(key2, challenge.begin() + static_cast<std::ptrdiff_t>(kKeyBytes));
    session.busKey = cssCryptKey(CssKeyType::BusKey, *matchedVariant, challenge);
    agidGuard.dismiss();
    return session;
}

bool hasEncryptionArtifacts(const DvdaFileSystem& fs)
{
    return fs.fileExists("/AUDIO_TS/DVDAUDIO.MKB") || fs.fileExists("/AUDIO_TS/DVDAUDIO.BUP")
        || fs.fileExists("/DVD_RTAV/VR_MANGR.IFO");
}

bool probeFirstSectorScrambled(const FirstAobSectorReader& reader)
{
    if(!reader) {
        return false;
    }
    const auto sector = reader();
    if(!sector) {
        return false;
    }
    return isSectorPesScrambled(*sector);
}

std::array<uint8_t, 5> cssCryptStep(std::span<const uint8_t, 5> input, std::span<const uint8_t, 5> bits, uint8_t cse,
                                    bool useTab0) noexcept
{
    std::array<uint8_t, 5> out{};
    uint8_t term = 0;
    for(size_t idx = 5; idx-- > 0;) {
        auto val         = static_cast<uint8_t>(static_cast<uint32_t>(bits[idx]) ^ static_cast<uint32_t>(input[idx]));
        const uint32_t m = static_cast<uint32_t>(kCryptTab1[val]) ^ (static_cast<uint32_t>(kCryptTab2[val]) ^ 0xFFU)
                         ^ static_cast<uint32_t>(cse);
        val              = static_cast<uint8_t>(m);
        const auto mixed = static_cast<uint8_t>(static_cast<uint32_t>(kCryptTab2[val])
                                                ^ static_cast<uint32_t>(kCryptTab3[val]) ^ static_cast<uint32_t>(term));
        out[idx]         = useTab0 ? static_cast<uint8_t>(static_cast<uint32_t>(kCryptTab0[mixed])
                                                          ^ static_cast<uint32_t>(kCryptTab2[mixed]))
                                   : mixed;
        term             = input[idx];
    }
    return out;
}

struct CppmMkbResolveResult
{
    std::optional<uint64_t> mediaKey;
    std::string errorMessage;
};

CppmMkbResolveResult resolveCppmMediaKeyFromFs(const DvdaFileSystem& fs)
{
    const size_t maxRead  = kCpxmMaxMkbFileBytes + 16U;
    std::string lastError = "Failed to read /AUDIO_TS/DVDAUDIO.MKB (or .BUP) for CPPM";

    for(const std::string_view relPath : {"/AUDIO_TS/DVDAUDIO.MKB", "/AUDIO_TS/DVDAUDIO.BUP"}) {
        const auto mkbFileBytes = fs.readFileBounded(relPath, maxRead);
        if(!mkbFileBytes) {
            continue;
        }
        const auto mkbPayload = parseCppmMkbFile(*mkbFileBytes);
        if(!mkbPayload) {
            lastError = "Corrupted or invalid DVDAUDIO.MKB header/length";
            continue;
        }
        const auto mediaKey = processMkb(*mkbPayload, kCppmDeviceKeys);
        if(!mediaKey) {
            lastError = "Failed to derive CPPM media key from DVDAUDIO.MKB";
            continue;
        }
        return CppmMkbResolveResult{.mediaKey = mediaKey, .errorMessage = {}};
    }
    return CppmMkbResolveResult{.mediaKey = std::nullopt, .errorMessage = std::move(lastError)};
}

std::optional<std::vector<uint8_t>> readCprmMkbPayload(OpticalAgid session, const OpticalDeviceOps& ops)
{
    CprmMkbPackResponse pack0;
    if(ops.readCprmMkbPack(session, 0U, pack0) != 0) {
        return std::nullopt;
    }
    if(pack0.totalPacks == 0U || pack0.totalPacks > kCprmMkbMaxPacks) {
        return std::nullopt;
    }

    const size_t totalPacks = pack0.totalPacks;
    std::vector<uint8_t> payload((totalPacks * kCprmMkbPackSize) - kCprmMkbDescSize);
    std::memcpy(payload.data(), pack0.payload.data() + kCprmMkbDescSize, kCprmMkbPackSize - kCprmMkbDescSize);

    for(size_t p = 1; p < totalPacks; ++p) {
        CprmMkbPackResponse packN;
        if(ops.readCprmMkbPack(session, static_cast<uint32_t>(p), packN) != 0) {
            return std::nullopt;
        }
        const size_t dstOff = (p * kCprmMkbPackSize) - kCprmMkbDescSize;
        std::memcpy(payload.data() + dstOff, packN.payload.data(), kCprmMkbPackSize);
    }
    return payload;
}

bool isOctalDigit(char ch) noexcept
{
    return ch >= '0' && ch <= '7';
}

std::vector<std::string_view> splitSpaces(std::string_view line)
{
    std::vector<std::string_view> tokens;
    size_t cur = 0;
    while(cur < line.size()) {
        while(cur < line.size() && line[cur] == ' ') {
            ++cur;
        }
        const size_t start = cur;
        while(cur < line.size() && line[cur] != ' ') {
            ++cur;
        }
        if(cur > start) {
            tokens.push_back(line.substr(start, cur - start));
        }
    }
    return tokens;
}

struct MountLineQuery
{
    std::string_view line;
    std::string_view expectedDev;
};

std::optional<std::string> parseMountInfoLine(MountLineQuery query)
{
    std::string_view line = query.line;
    if(!line.empty() && line.back() == '\r') {
        line.remove_suffix(1U);
    }
    const auto tokens = splitSpaces(line);
    if(tokens.size() < 9U || tokens[2] != query.expectedDev) {
        return std::nullopt;
    }
    for(size_t i = 6U; i + 2U < tokens.size(); ++i) {
        if(tokens[i] == "-") {
            std::string source = unescapeMountInfoOctal(tokens[i + 2U]);
            if(!source.empty() && source.front() == '/') {
                return source;
            }
            return std::nullopt;
        }
    }
    return std::nullopt;
}

struct MkbCalcState
{
    uint64_t mediaKey{0};
    uint64_t verificationData{0};
    bool hasVerificationData{false};
    size_t devKeyIdx{0};
    bool foundCandidate{false};
};

bool handleMkbCalcRecord(std::span<const uint8_t> record, uint8_t recordType, std::span<const CpxmDeviceKey> devKeys,
                         MkbCalcState& state, uint64_t& resolvedMediaKey) noexcept
{
    const auto headerWordOpt = readBe64(record, 4U);
    if(!headerWordOpt) {
        return false;
    }
    uint64_t headerWord = *headerWordOpt;
    if(recordType == 0x82U) {
        headerWord = c2Dec(headerWord, C2Key{state.mediaKey});
        if((headerWord & kVerifyMask) != kVerifyMagic) {
            return false;
        }
    }

    const auto column = static_cast<uint8_t>((headerWord >> 24U) & 0xFFU);
    bool matchedKey   = false;
    for(size_t i = state.devKeyIdx; i < devKeys.size(); ++i) {
        if(devKeys[i].col == column) {
            state.devKeyIdx      = i;
            state.foundCandidate = true;
            matchedKey           = true;
            break;
        }
    }
    if(!matchedKey) {
        return false;
    }

    const CpxmDeviceKey& devKey = devKeys[state.devKeyIdx];
    const uint64_t entryOffset  = 12ULL + (static_cast<uint64_t>(devKey.row) * 8ULL);
    if(entryOffset + 8ULL > record.size()) {
        return false;
    }
    const auto entryOpt = readBe64(record, static_cast<size_t>(entryOffset));
    if(!entryOpt) {
        return false;
    }

    uint64_t entry = *entryOpt;
    if(recordType == 0x82U) {
        entry = c2Dec(entry, C2Key{state.mediaKey});
    }
    const uint64_t colRow = (static_cast<uint64_t>(column) << 32U) | static_cast<uint64_t>(devKey.row);
    state.mediaKey        = (c2Dec(entry, C2Key{devKey.key}) & kMask56) ^ colRow;

    if(state.hasVerificationData
       && (c2Dec(state.verificationData, C2Key{state.mediaKey}) & kVerifyMask) == kVerifyMagic) {
        resolvedMediaKey = state.mediaKey;
        return true;
    }
    return false;
}

} // namespace

std::span<const CpxmDeviceKey> cppmDeviceKeys() noexcept
{
    return kCppmDeviceKeys;
}

std::span<const CpxmDeviceKey> cprmDeviceKeys() noexcept
{
    return kCprmDeviceKeys;
}

uint64_t c2Enc(uint64_t code, C2Key key) noexcept
{
    auto left  = static_cast<uint32_t>((code >> 32U) & 0xFFFFFFFFULL);
    auto right = static_cast<uint32_t>(code & 0xFFFFFFFFULL);
    std::array<uint32_t, 10> sk{};
    buildC2Subkeys(C2SubkeySpec{.key = key.value, .rounds = 10U}, sk);

    for(size_t round = 0; round < 10U; ++round) {
        left += c2RoundF(right, sk[round]);
        std::swap(left, right);
    }
    std::swap(left, right);
    return (static_cast<uint64_t>(left) << 32U) | static_cast<uint64_t>(right);
}

uint64_t c2Dec(uint64_t code, C2Key key) noexcept
{
    auto left  = static_cast<uint32_t>((code >> 32U) & 0xFFFFFFFFULL);
    auto right = static_cast<uint32_t>(code & 0xFFFFFFFFULL);
    std::array<uint32_t, 10> sk{};
    buildC2Subkeys(C2SubkeySpec{.key = key.value, .rounds = 10U}, sk);

    for(size_t round = 10; round-- > 0;) {
        left -= c2RoundF(right, sk[round]);
        std::swap(left, right);
    }
    std::swap(left, right);
    return (static_cast<uint64_t>(left) << 32U) | static_cast<uint64_t>(right);
}

uint64_t c2G(uint64_t code, C2Key key) noexcept
{
    return c2Enc(code, key) ^ code;
}

void c2Ecbc(std::span<uint8_t> buffer, C2Key key) noexcept
{
    uint64_t inkey  = key.value;
    size_t keyRound = 10U;
    std::array<uint32_t, 10> sk{};

    for(size_t off = 0; off + 8U <= buffer.size(); off += 8U) {
        const uint64_t input = *readBe64(buffer, off);
        auto left            = static_cast<uint32_t>((input >> 32U) & 0xFFFFFFFFULL);
        auto right           = static_cast<uint32_t>(input & 0xFFFFFFFFULL);
        buildC2Subkeys(C2SubkeySpec{.key = inkey, .rounds = keyRound}, sk);

        for(size_t round = 0; round < 10U; ++round) {
            left += c2RoundF(right, sk[round % keyRound]);
            if(round == 4U) {
                inkey = key.value ^ ((static_cast<uint64_t>(right & 0x00FFFFFFU) << 32U) | static_cast<uint64_t>(left));
            }
            std::swap(left, right);
        }
        std::swap(left, right);
        writeBe64(buffer, off, (static_cast<uint64_t>(left) << 32U) | static_cast<uint64_t>(right));
        keyRound = 2U;
    }
}

void c2Dcbc(std::span<uint8_t> buffer, C2Key key) noexcept
{
    uint64_t inkey  = key.value;
    size_t keyRound = 10U;
    std::array<uint32_t, 10> sk{};

    for(size_t off = 0; off + 8U <= buffer.size(); off += 8U) {
        const uint64_t input = *readBe64(buffer, off);
        auto left            = static_cast<uint32_t>((input >> 32U) & 0xFFFFFFFFULL);
        auto right           = static_cast<uint32_t>(input & 0xFFFFFFFFULL);
        buildC2Subkeys(C2SubkeySpec{.key = inkey, .rounds = keyRound}, sk);

        for(size_t round = 10; round-- > 0;) {
            left -= c2RoundF(right, sk[round % keyRound]);
            std::swap(left, right);
            if(round == 5U) {
                inkey = key.value ^ ((static_cast<uint64_t>(right & 0x00FFFFFFU) << 32U) | static_cast<uint64_t>(left));
            }
        }
        std::swap(left, right);
        writeBe64(buffer, off, (static_cast<uint64_t>(left) << 32U) | static_cast<uint64_t>(right));
        keyRound = 2U;
    }
}

std::array<uint8_t, 5> cssCryptKey(CssKeyType keyType, uint8_t variant, std::span<const uint8_t, 10> challenge) noexcept
{
    const auto typeIdx        = static_cast<size_t>(keyType);
    const size_t clampedType  = (typeIdx < 3U) ? typeIdx : 0U;
    const auto clampedVariant = static_cast<uint8_t>(static_cast<uint32_t>(variant) & 0x1FU);

    std::array<uint8_t, 10> scratch{};
    for(size_t i = 0; i < 10U; ++i) {
        scratch[i] = challenge[kPermChallenge[clampedType][i]];
    }

    const uint8_t cssVariant = (clampedType == 0U) ? clampedVariant : kPermVariant[clampedType - 1U][clampedVariant];

    std::array<uint8_t, 5> seed{};
    for(size_t i = 0; i < 5U; ++i) {
        seed[i] = static_cast<uint8_t>(static_cast<uint32_t>(scratch[5U + i]) ^ static_cast<uint32_t>(kSecret[i])
                                       ^ static_cast<uint32_t>(kCryptTab2[i]));
    }

    uint32_t lfsr0 = (static_cast<uint32_t>(seed[0]) << 17U) | (static_cast<uint32_t>(seed[1]) << 9U)
                   | ((static_cast<uint32_t>(seed[2]) & ~7U) << 1U) | 8U | (static_cast<uint32_t>(seed[2]) & 7U);
    uint32_t lfsr1 = (static_cast<uint32_t>(seed[3]) << 9U) | 0x100U | static_cast<uint32_t>(seed[4]);

    std::array<uint8_t, 30> bits{};
    uint32_t carry = 0;
    for(size_t idx = bits.size(); idx-- > 0;) {
        uint8_t byteVal = 0;
        for(unsigned int bit = 0; bit < 8U; ++bit) {
            const uint32_t o0 = ((lfsr0 >> 24U) ^ (lfsr0 >> 21U) ^ (lfsr0 >> 20U) ^ (lfsr0 >> 12U)) & 1U;
            lfsr0             = (lfsr0 << 1U) | o0;

            const uint32_t o1 = ((lfsr1 >> 16U) ^ (lfsr1 >> 2U)) & 1U;
            lfsr1             = (lfsr1 << 1U) | o1;

            const uint32_t combined = (o1 ^ 1U) + carry + (o0 ^ 1U);
            carry                   = (combined >> 1U) & 1U;
            byteVal |= static_cast<uint8_t>((combined & 1U) << bit);
        }
        bits[idx] = byteVal;
    }

    const auto cse = static_cast<uint8_t>(static_cast<uint32_t>(kVariants[cssVariant])
                                          ^ static_cast<uint32_t>(kCryptTab2[cssVariant]));

    std::array<uint8_t, 5> state{};
    std::copy_n(scratch.begin(), 5, state.begin());

    state = cssCryptStep(state, std::span<const uint8_t, 5>(bits.data() + 25U, 5U), cse, false);
    state[4] ^= state[0];
    state = cssCryptStep(state, std::span<const uint8_t, 5>(bits.data() + 20U, 5U), cse, false);
    state[4] ^= state[0];
    state = cssCryptStep(state, std::span<const uint8_t, 5>(bits.data() + 15U, 5U), cse, true);
    state[4] ^= state[0];
    state = cssCryptStep(state, std::span<const uint8_t, 5>(bits.data() + 10U, 5U), cse, true);
    state[4] ^= state[0];
    state = cssCryptStep(state, std::span<const uint8_t, 5>(bits.data() + 5U, 5U), cse, false);
    state[4] ^= state[0];
    return cssCryptStep(state, std::span<const uint8_t, 5>(bits.data(), 5U), cse, false);
}

std::optional<std::span<const uint8_t>> parseCppmMkbFile(std::span<const uint8_t> fileData) noexcept
{
    if(fileData.size() < 16U || !matchesAscii(fileData, 0U, "DVDAUDIO.MKB")) {
        return std::nullopt;
    }
    const auto mkbLenOpt = readBe32(fileData, 12U);
    if(!mkbLenOpt) {
        return std::nullopt;
    }
    const uint32_t mkbLen = *mkbLenOpt;
    if(mkbLen == 0U || mkbLen > kCpxmMaxMkbFileBytes || mkbLen > fileData.size() - 16U) {
        return std::nullopt;
    }
    return fileData.subspan(16U, mkbLen);
}

std::optional<uint64_t> parseVrMangrKte(std::span<const uint8_t> fileData) noexcept
{
    if(fileData.size() < kVrMangrMinBytes || !matchesAscii(fileData, 0U, "DVD_RTR_VMG0")) {
        return std::nullopt;
    }
    if((fileData[267] & 0x01U) == 0U) {
        return uint64_t{0};
    }
    return readBe64(fileData, 268U);
}

std::optional<uint64_t> processMkb(std::span<const uint8_t> mkbPayload, std::span<const CpxmDeviceKey> devKeys) noexcept
{
    if(mkbPayload.size() < 4U || devKeys.empty()) {
        return std::nullopt;
    }

    MkbCalcState state;
    while(state.devKeyIdx < devKeys.size()) {
        size_t mkbPos             = 0;
        state.mediaKey            = 0;
        state.verificationData    = 0;
        state.hasVerificationData = false;
        state.foundCandidate      = false;

        while(mkbPos + 4U <= mkbPayload.size()) {
            const uint8_t recordType = mkbPayload[mkbPos];
            const uint32_t length    = *readBe24(mkbPayload, mkbPos + 1U);
            if(length < 4U || length > mkbPayload.size() - mkbPos) {
                return std::nullopt;
            }
            const auto record = mkbPayload.subspan(mkbPos, length);

            if(recordType == 0x02U) {
                break;
            }
            if(recordType == 0x81U) {
                const auto verifyOpt = readBe64(record, 4U);
                if(!verifyOpt) {
                    return std::nullopt;
                }
                state.verificationData    = *verifyOpt;
                state.hasVerificationData = true;
            }
            else if(recordType == 0x01U || recordType == 0x82U) {
                uint64_t resolved = 0;
                if(handleMkbCalcRecord(record, recordType, devKeys, state, resolved)) {
                    return resolved;
                }
            }

            mkbPos += length;
        }

        if(!state.foundCandidate) {
            break;
        }
        ++state.devKeyIdx;
    }

    return std::nullopt;
}

bool isSectorPesScrambled(std::span<const uint8_t> sector) noexcept
{
    const auto scramOff = pesScramblingByteOffset(sector);
    if(!scramOff) {
        return false;
    }
    return (sector[*scramOff] & 0x30U) != 0U;
}

void resetSectorPesScrambling(std::span<uint8_t> sector) noexcept
{
    const auto scramOff = pesScramblingByteOffset(sector);
    if(scramOff) {
        sector[*scramOff] &= 0xCDU;
    }
}

void resetSectorCci(std::span<uint8_t> sector) noexcept
{
    if(sector.size() < kDvdBlockSize || !hasPackStartCode(sector)) {
        return;
    }
    size_t pos = 14U + static_cast<size_t>(sector[13] & 0x07U);
    while(pos + 6U <= sector.size()) {
        if(sector[pos] != 0x00U || sector[pos + 1] != 0x00U || sector[pos + 2] != 0x01U) {
            break;
        }
        const uint8_t pesSid   = sector[pos + 3];
        const uint16_t pesLen  = *readBe16(sector, pos + 4U);
        const size_t pesEnd    = std::min<size_t>(sector.size(), pos + 6U + static_cast<size_t>(pesLen));
        const size_t nextPesAt = pos + 6U + static_cast<size_t>(pesLen);

        if(pesSid == 0xBDU && pos + 9U <= pesEnd) {
            const size_t ps1Off = pos + 9U + static_cast<size_t>(sector[pos + 8]);
            if(ps1Off + 4U <= pesEnd) {
                const uint8_t subId    = sector[ps1Off];
                const uint8_t extraLen = sector[ps1Off + 3];
                if(subId == 0xA0U && extraLen > 8U && ps1Off + 12U < pesEnd) {
                    sector[ps1Off + 12U] = 0x00U;
                }
                else if(subId == 0xA1U && extraLen > 4U && ps1Off + 8U < pesEnd) {
                    sector[ps1Off + 8U] = 0x00U;
                }
            }
        }
        pos = nextPesAt;
    }
}

bool cppmDecryptBlock(std::span<uint8_t, kDvdBlockSize> sector, CppmKeys keys, bool preserveCci) noexcept
{
    bool encrypted = false;
    if(isSectorPesScrambled(sector)) {
        const uint64_t kAu = c2G(keys.idAlbum, C2Key{keys.mediaKey}) & kMask56;

        uint64_t kCur     = c2G(*readBe64(sector, 24U), C2Key{kAu}) & kMask56;
        kCur              = c2G(*readBe64(sector, 32U), C2Key{kCur}) & kMask56;
        kCur              = c2G(*readBe64(sector, 40U), C2Key{kCur}) & kMask56;
        kCur              = c2G(*readBe64(sector, 48U), C2Key{kCur}) & kMask56;
        const uint64_t kC = c2G(*readBe64(sector, 84U), C2Key{kCur}) & kMask56;

        c2Dcbc(sector.subspan(kCpxmHeaderSize, kCpxmEncryptedSize), C2Key{kC});
        resetSectorPesScrambling(sector);
        encrypted = true;
    }

    if(!preserveCci) {
        resetSectorCci(sector);
    }
    return encrypted;
}

CprmBlockStatus cprmDecryptBlock(std::span<uint8_t, kDvdBlockSize> sector, uint64_t vrKt, uint8_t apstb,
                                 CprmSectorKind kind, bool preserveCci) noexcept
{
    CprmBlockStatus status = CprmBlockStatus::NotEncrypted;
    if(isSectorPesScrambled(sector)) {
        const uint64_t kI   = (vrKt + static_cast<uint64_t>(apstb)) & kMask56;
        const uint64_t dTkc = *readBe64(sector, 84U);
        const uint64_t kC   = c2G(dTkc, C2Key{kI}) & kMask56;

        c2Dcbc(sector.subspan(kCpxmHeaderSize, kCpxmEncryptedSize), C2Key{kC});
        resetSectorPesScrambling(sector);

        switch(kind) {
            case CprmSectorKind::DvdaLpcm:
            case CprmSectorKind::DvdaMlp:
                // DVD-Audio AOB payloads in [128, 2048) carry LPCM or MLP audio, not MPEG-2 Video start codes.
                status = CprmBlockStatus::Decrypted;
                break;
            case CprmSectorKind::MpegVideo:
                status = isValidMpegVideoPayload(sector) ? CprmBlockStatus::Decrypted : CprmBlockStatus::InvalidPayload;
                break;
            case CprmSectorKind::Other:
            default:
                status = CprmBlockStatus::InvalidPayload;
                break;
        }
    }

    if(!preserveCci) {
        resetSectorCci(sector);
    }
    return status;
}

struct CprmScanParams
{
    uint64_t vrKt{0};
    uint8_t skipApstb{0};
    CprmSectorKind kind{CprmSectorKind::Other};
    bool preserveCci{false};
};

template <typename Validator>
std::optional<uint8_t> scanCprmApstb(std::span<const uint8_t, kDvdBlockSize> encryptedSector, CprmScanParams params,
                                     std::array<uint8_t, kDvdBlockSize>& outBuf, const Validator& isValid) noexcept
{
    for(unsigned int guess = 0; guess < 256U; ++guess) {
        if(guess == params.skipApstb) {
            continue;
        }
        std::memcpy(outBuf.data(), encryptedSector.data(), kDvdBlockSize);
        if(cprmDecryptBlock(outBuf, params.vrKt, static_cast<uint8_t>(guess), params.kind, params.preserveCci)
               == CprmBlockStatus::Decrypted
           && isValid(outBuf)) {
            return static_cast<uint8_t>(guess);
        }
    }
    return std::nullopt;
}

std::optional<std::string> parseUeventDevName(std::string_view ueventContent)
{
    constexpr std::string_view kPrefix = "DEVNAME=";
    size_t pos                         = 0;
    while(pos < ueventContent.size()) {
        size_t end = ueventContent.find('\n', pos);
        if(end == std::string_view::npos) {
            end = ueventContent.size();
        }
        std::string_view line = ueventContent.substr(pos, end - pos);
        if(!line.empty() && line.back() == '\r') {
            line.remove_suffix(1U);
        }
        if(line.starts_with(kPrefix)) {
            const std::string_view name = line.substr(kPrefix.size());
            if(!name.empty() && !name.contains("..") && !name.starts_with('/')) {
                return std::string(name);
            }
            return std::nullopt;
        }
        pos = (end < ueventContent.size()) ? (end + 1U) : end;
    }
    return std::nullopt;
}

std::string unescapeMountInfoOctal(std::string_view input)
{
    std::string out;
    out.reserve(input.size());
    for(size_t i = 0; i < input.size(); ++i) {
        if(input[i] == '\\' && i + 3U < input.size() && isOctalDigit(input[i + 1]) && isOctalDigit(input[i + 2])
           && isOctalDigit(input[i + 3])) {
            const auto d0         = static_cast<unsigned int>(input[i + 1] - '0');
            const auto d1         = static_cast<unsigned int>(input[i + 2] - '0');
            const auto d2         = static_cast<unsigned int>(input[i + 3] - '0');
            const unsigned int ch = (d0 << 6U) | (d1 << 3U) | d2;
            out.push_back(static_cast<char>(ch & 0xFFU));
            i += 3U;
        }
        else {
            out.push_back(input[i]);
        }
    }
    return out;
}

std::optional<std::string> parseMountInfoBlockSource(std::string_view mountInfoContent, unsigned int majorNum,
                                                     unsigned int minorNum)
{
    const std::string expectedDev = std::to_string(majorNum) + ":" + std::to_string(minorNum);
    size_t pos                    = 0;
    while(pos < mountInfoContent.size()) {
        size_t end = mountInfoContent.find('\n', pos);
        if(end == std::string_view::npos) {
            end = mountInfoContent.size();
        }
        if(auto found = parseMountInfoLine(
               MountLineQuery{.line = mountInfoContent.substr(pos, end - pos), .expectedDev = expectedDev})) {
            return found;
        }
        pos = (end < mountInfoContent.size()) ? (end + 1U) : end;
    }
    return std::nullopt;
}

void CpxmContext::reset() noexcept
{
    m_protection    = ProtectionType::Unprotected;
    m_isOpticalDisc = false;
    m_idAlbumMedia  = 0;
    m_mediaKey      = 0;
    m_vrKte         = 0;
    m_vrKt          = 0;
    m_apstbState.store(0U, std::memory_order_relaxed);
}

void CpxmContext::configureCppmForTesting(CppmKeys keys) noexcept
{
    reset();
    m_protection    = ProtectionType::Cppm;
    m_isOpticalDisc = true;
    m_idAlbumMedia  = keys.idAlbum;
    m_mediaKey      = keys.mediaKey;
}

void CpxmContext::configureCprmForTesting(CprmKeys keys) noexcept
{
    reset();
    m_protection    = ProtectionType::Cprm;
    m_isOpticalDisc = true;
    m_idAlbumMedia  = keys.idMedia;
    m_mediaKey      = keys.mediaKey;
    m_vrKte         = keys.vrKte;
    m_vrKt          = keys.vrKt;
    m_apstbState.store(keys.initialApstb, std::memory_order_relaxed);
}

CpxmInitResult CpxmContext::initCppm(int fd, const OpticalDeviceOps& ops, const DvdaFileSystem& fs)
{
    const auto session = establishBusKey(fd, ops, false);
    if(!session) {
        return makeInitError(true, "CPPM bus-key authentication with optical drive failed");
    }
    ScopedAgid agidGuard(ops, session->auth);

    std::array<uint8_t, kDvdBlockSize> discKeyBuf{};
    if(ops.readDiscKey(session->auth, discKeyBuf) != 0) {
        return makeInitError(true, "Failed to read CPPM disc key block");
    }

    int asf = 0;
    if(ops.reportAsf(session->auth, asf) != 0 || asf != 1) {
        return makeInitError(true, "CPPM drive authentication success flag (ASF) check failed");
    }
    agidGuard.dismiss();

    for(size_t i = 0; i < discKeyBuf.size(); ++i) {
        discKeyBuf[i] ^= session->busKey[4U - (i % kKeyBytes)];
    }
    const uint64_t idAlbum = *readBe64(discKeyBuf, 80U);

    const auto mkbRes = resolveCppmMediaKeyFromFs(fs);
    if(!mkbRes.mediaKey) {
        return makeInitError(true, mkbRes.errorMessage);
    }

    m_protection    = ProtectionType::Cppm;
    m_isOpticalDisc = true;
    m_idAlbumMedia  = idAlbum;
    m_mediaKey      = *mkbRes.mediaKey;
    return CpxmInitResult{
        .ok            = true,
        .protection    = ProtectionType::Cppm,
        .isOpticalDisc = true,
        .errorMessage  = {},
    };
}

CpxmInitResult CpxmContext::initCprm(int fd, const OpticalDeviceOps& ops, const DvdaFileSystem& fs)
{
    const auto session = establishBusKey(fd, ops, true);
    if(!session) {
        return makeInitError(true, "CPRM bus-key authentication with optical drive failed");
    }

    std::optional<std::vector<uint8_t>> mkbPayload;
    uint64_t idMedia = 0;
    {
        const ScopedAgid agidGuard(ops, session->auth);
        std::array<uint8_t, kCprmMediaIdSize> mediaIdBuf{};
        if(ops.readCprmMediaId(session->auth, mediaIdBuf) != 0) {
            return makeInitError(true, "Failed to read CPRM Media ID via SG_IO");
        }
        idMedia    = *readBe64(mediaIdBuf, 0U);
        mkbPayload = readCprmMkbPayload(session->auth, ops);
    }
    if(!mkbPayload) {
        return makeInitError(true, "Failed to read CPRM MKB packs via SG_IO");
    }

    const auto mediaKey = processMkb(*mkbPayload, kCprmDeviceKeys);
    if(!mediaKey) {
        return makeInitError(true, "Failed to derive CPRM media key from disc MKB");
    }

    const auto vrHdr = readFsVrMangrHeader(fs);
    if(!vrHdr) {
        return makeInitError(true, "Failed to read /DVD_RTAV/VR_MANGR.IFO for CPRM");
    }
    const auto vrKte = parseVrMangrKte(*vrHdr);
    if(!vrKte) {
        return makeInitError(true, "Invalid /DVD_RTAV/VR_MANGR.IFO header for CPRM");
    }

    const uint64_t kMu = c2G(idMedia, C2Key{*mediaKey}) & kMask56;
    const uint64_t kT  = c2Dec(*vrKte, C2Key{kMu}) & kMask56;

    m_protection    = ProtectionType::Cprm;
    m_isOpticalDisc = true;
    m_idAlbumMedia  = idMedia;
    m_mediaKey      = *mediaKey;
    m_vrKte         = *vrKte;
    m_vrKt          = kT;
    m_apstbState.store(0U, std::memory_order_relaxed);
    return CpxmInitResult{
        .ok            = true,
        .protection    = ProtectionType::Cprm,
        .isOpticalDisc = true,
        .errorMessage  = {},
    };
}

CpxmInitResult CpxmContext::init(const std::filesystem::path& sourcePath, const DvdaFileSystem* fs,
                                 const FirstAobSectorReader& firstAobReader, const OpticalDeviceOps* ops)
{
    reset();

    const LinuxOpticalDeviceOps defaultOps;
    const OpticalDeviceOps& devOps = (ops != nullptr) ? *ops : defaultOps;
    const bool opticalBacking      = devOps.isOpticalPath(sourcePath);

    // 1. Pre-check encryption artifacts FIRST: never touch /dev/sr* if none exist.
    if(fs == nullptr || !hasEncryptionArtifacts(*fs)) {
        m_isOpticalDisc = opticalBacking;
        return makeUnprotectedResult(opticalBacking);
    }

    // 2. Non-optical filesystems (e.g., ripped AUDIO_TS folders on SSD/HDD containing leftover DVDAUDIO.MKB)
    // must never probe or open host disk partitions like /dev/nvme0n1p2.
    if(!opticalBacking) {
        if(probeFirstSectorScrambled(firstAobReader)) {
            return makeInitError(
                false,
                "Encrypted DVD-Audio content requires a physical optical block device for CPPM/CPRM authentication");
        }
        return makeUnprotectedResult(false);
    }

    // 3. Resolve backing block device (zero subprocesses).
    const ResolvedDevice resolved = devOps.resolveBlockDevice(sourcePath);
    if(resolved.isStandaloneIso) {
        return makeUnprotectedResult(false);
    }
    if(!resolved.ok || resolved.devicePath.empty()) {
        if(probeFirstSectorScrambled(firstAobReader)) {
            return makeInitError(
                opticalBacking,
                "Encrypted DVD-Audio content requires a physical optical block device for CPPM/CPRM authentication");
        }
        m_isOpticalDisc = opticalBacking;
        return makeUnprotectedResult(opticalBacking);
    }

    // 4. Open block device via RAII ScopedOpticalFd.
    const OpticalOpenResult openRes = devOps.openDevice(resolved.devicePath);
    if(openRes.fd < 0) {
        if(probeFirstSectorScrambled(firstAobReader)) {
            if(openRes.errNo == EACCES || openRes.errNo == EPERM) {
                return makeInitError(true, "Cannot open " + resolved.devicePath
                                               + " for CPPM/CPRM authentication — add user to 'optical' group");
            }
            return makeInitError(true, "Cannot open " + resolved.devicePath + " for CPPM/CPRM authentication (errno "
                                           + std::to_string(openRes.errNo) + ")");
        }
        m_isOpticalDisc = opticalBacking;
        return makeUnprotectedResult(opticalBacking);
    }

    const ScopedOpticalFd scopedFd(devOps, openRes.fd);

    // 5. Query DVD copyright status via DVD_READ_STRUCT.
    CopyrightStatus copyright{};
    const int cpErr = devOps.readCopyright(scopedFd.get(), copyright);
    if(cpErr == ENOTTY || cpErr == EINVAL) {
        return makeUnprotectedResult(false);
    }
    if(cpErr != 0) {
        return makeInitError(opticalBacking, "Failed to query DVD copyright status from " + resolved.devicePath);
    }

    m_isOpticalDisc = true;
    if(copyright.cpst == 0U) {
        return makeUnprotectedResult(true);
    }
    if(copyright.cpst == 1U) {
        return initCppm(scopedFd.get(), devOps, *fs);
    }
    if(copyright.cpst == 2U) {
        return initCprm(scopedFd.get(), devOps, *fs);
    }
    return makeInitError(true, "Unsupported DVD copyright protection type (" + std::to_string(copyright.cpst) + ")");
}

bool CpxmContext::decryptCprmSector(std::span<uint8_t, kDvdBlockSize> sector, bool preserveCci) const noexcept
{
    if(!isSectorPesScrambled(sector)) {
        if(!preserveCci) {
            resetSectorCci(sector);
        }
        return true;
    }

    const CprmSectorKind kind = detectCprmSectorKind(sector);
    const uint16_t state      = m_apstbState.load(std::memory_order_relaxed);
    const auto cached         = static_cast<uint8_t>(state & 0xFFU);
    const bool confirmed      = (state & kApstbConfirmedFlag) != 0U;

    if(kind == CprmSectorKind::DvdaLpcm) {
        return cprmDecryptBlock(sector, m_vrKt, cached, kind, preserveCci) == CprmBlockStatus::Decrypted;
    }

    if(kind == CprmSectorKind::DvdaMlp) {
        if(confirmed) {
            return cprmDecryptBlock(sector, m_vrKt, cached, kind, preserveCci) == CprmBlockStatus::Decrypted;
        }

        // Start scanning 4 bytes before kCpxmHeaderSize so an AU header at [124..127] with its 28-byte major sync
        // (including CRC-16) fully inside the encrypted [128, 2048) region is still detected.
        const auto hasValidatedSync = [](const std::array<uint8_t, kDvdBlockSize>& buf) noexcept {
            return findValidatedMajorSyncOffset(std::span<const uint8_t>(buf).subspan(kCpxmHeaderSize - 4U), 0U)
                .has_value();
        };

        std::array<uint8_t, kDvdBlockSize> cachedBuf{};
        std::memcpy(cachedBuf.data(), sector.data(), kDvdBlockSize);
        if(cprmDecryptBlock(cachedBuf, m_vrKt, cached, kind, preserveCci) != CprmBlockStatus::Decrypted) {
            return false;
        }
        if(hasValidatedSync(cachedBuf)) {
            std::memcpy(sector.data(), cachedBuf.data(), kDvdBlockSize);
            m_apstbState.store(static_cast<uint16_t>(kApstbConfirmedFlag | cached), std::memory_order_relaxed);
            return true;
        }

        // Re-check atomic state in case another thread confirmed a different APSTB concurrently.
        const uint16_t reloaded = m_apstbState.load(std::memory_order_relaxed);
        if((reloaded & kApstbConfirmedFlag) != 0U) {
            const auto confirmedApstb = static_cast<uint8_t>(reloaded & 0xFFU);
            if(confirmedApstb != cached) {
                return cprmDecryptBlock(sector, m_vrKt, confirmedApstb, kind, preserveCci)
                    == CprmBlockStatus::Decrypted;
            }
            std::memcpy(sector.data(), cachedBuf.data(), kDvdBlockSize);
            return true;
        }

        std::array<uint8_t, kDvdBlockSize> tempBuf{};
        if(const auto found
           = scanCprmApstb(sector, {.vrKt = m_vrKt, .skipApstb = cached, .kind = kind, .preserveCci = preserveCci},
                           tempBuf, hasValidatedSync)) {
            std::memcpy(sector.data(), tempBuf.data(), kDvdBlockSize);
            m_apstbState.store(static_cast<uint16_t>(kApstbConfirmedFlag | *found), std::memory_order_relaxed);
            return true;
        }

        // Minor-AU-only MLP sector without an embedded major sync: re-check if another thread confirmed APSTB during
        // our scan; otherwise accept the cached APSTB decryption.
        const uint16_t postScan = m_apstbState.load(std::memory_order_relaxed);
        if((postScan & kApstbConfirmedFlag) != 0U) {
            const auto confirmedApstb = static_cast<uint8_t>(postScan & 0xFFU);
            if(confirmedApstb != cached) {
                return cprmDecryptBlock(sector, m_vrKt, confirmedApstb, kind, preserveCci)
                    == CprmBlockStatus::Decrypted;
            }
        }
        std::memcpy(sector.data(), cachedBuf.data(), kDvdBlockSize);
        return true;
    }

    if(kind != CprmSectorKind::MpegVideo) {
        return false;
    }

    std::array<uint8_t, kDvdBlockSize> tempBuf{};
    std::memcpy(tempBuf.data(), sector.data(), kDvdBlockSize);
    if(cprmDecryptBlock(tempBuf, m_vrKt, cached, kind, preserveCci) == CprmBlockStatus::Decrypted) {
        std::memcpy(sector.data(), tempBuf.data(), kDvdBlockSize);
        m_apstbState.store(static_cast<uint16_t>(kApstbConfirmedFlag | cached), std::memory_order_relaxed);
        return true;
    }

    if(const auto found
       = scanCprmApstb(sector, {.vrKt = m_vrKt, .skipApstb = cached, .kind = kind, .preserveCci = preserveCci}, tempBuf,
                       [](const std::array<uint8_t, kDvdBlockSize>&) noexcept { return true; })) {
        std::memcpy(sector.data(), tempBuf.data(), kDvdBlockSize);
        m_apstbState.store(static_cast<uint16_t>(kApstbConfirmedFlag | *found), std::memory_order_relaxed);
        return true;
    }
    return false;
}

bool CpxmContext::decryptBlocks(std::span<uint8_t> sectors, bool preserveCci) const
{
    if(m_protection == ProtectionType::Unprotected) {
        return true;
    }
    if((sectors.size() % kDvdBlockSize) != 0U) {
        return false;
    }

    for(size_t off = 0; off < sectors.size(); off += kDvdBlockSize) {
        const auto sector = sectors.subspan(off, kDvdBlockSize).first<kDvdBlockSize>();
        if(m_protection == ProtectionType::Cppm) {
            static_cast<void>(
                cppmDecryptBlock(sector, CppmKeys{.idAlbum = m_idAlbumMedia, .mediaKey = m_mediaKey}, preserveCci));
            continue;
        }
        if(m_protection == ProtectionType::Cprm && !decryptCprmSector(sector, preserveCci)) {
            return false;
        }
    }
    return true;
}

} // namespace dvda
