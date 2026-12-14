# fooyin-dvda

[![CI](https://github.com/husubtw/fooyin-dvda/actions/workflows/ci.yml/badge.svg)](https://github.com/husubtw/fooyin-dvda/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/husubtw/fooyin-dvda)](https://github.com/husubtw/fooyin-dvda/releases/latest)
[![Fooyin 0.16.x](https://img.shields.io/badge/Fooyin-0.16.x-blue.svg)](https://github.com/fooyin/fooyin)
[![License: GPL-3.0-or-later](https://img.shields.io/badge/License-GPL--3.0--or--later-blue.svg)](LICENSE)

DVD-Audio input plugin (`fyplugin_dvda.so`) for [fooyin](https://github.com/fooyin/fooyin) (`>= 0.15.1`, tested on `0.15.1` and `0.16.x`) with `foo_input_dvda`-compatible XML v1.2 `dvda_metabase` tag and cover storage. Fooyin core handles standard audio containers (FLAC, WAV, MP3, Opus, DSF/DFF) and audio CDs; this plugin adds DVD-Audio `.iso`, `AUDIO_TS.IFO`, `.aob`, `.mlp`, and `.thd` playback while leaving Scarletbook SACD `.iso` images to `fooyin-sacdiso`.

## Features

- **Media and container support:** Reads UDF DVD-Audio `.iso` images (`libdvdread` plus a built-in UDF 1.02 fallback when `libdvdread 6.1.x` lacks `libdvdcss`), `AUDIO_TS.IFO` disc trees, standalone `.aob` files, and raw `.mlp` / `.thd` streams.
- **SACD ISO coexistence:** Inspects `.iso` headers and rejects Scarletbook SACD images so `fyplugin_sacdiso.so` claims them without conflict.
- **Bit-perfect decoding:** Outputs native 16-bit (`S16`) and MSB-aligned 20/24-bit (`S24In32`) LPCM (44.1 to 192 kHz, zero resampling or dithering) plus FFmpeg-backed MLP and TrueHD decoding with `AudioFormat` channel layouts.
- **Stereo downmix:** Loads embedded DVD-Audio stereo downmix subsongs for multichannel titles by default (disable via **Do not load stereo downmixes** or `Preferable Mode: Multichannel`).
- **Native Linux CPPM/CPRM:** Performs Linux `SG_IO` and `CDROM` ioctl media key block processing and sector decryption for copy-protected optical DVD-Audio discs.
- **Metadata and cover art:** Reads and writes `foo_input_dvda`-compatible XML v1.2 `dvda_metabase` tags, ReplayGain values, and cover art (central metabase or sidecar XML beside `.iso`).
- **Settings UI:** Exposes all six options in **DVD-Audio Settings** under **Settings → Plugins → DVD-Audio → Configure** and **Settings → Playback → Decoding**.

## Compatibility & Requirements

- **Tested platforms:** Linux with fooyin `0.15.1` and `0.16.x` (Arch Linux, Fedora 45, Ubuntu 24.04 SDK).
- **Plugin ABI:** Native C++ binaries bind to `FOOYIN_PLUGIN_IID` (`org.fooyin.fooyin.plugin/2` on fooyin `0.15.1` and `0.16.x`) and the Qt 6 ABI. Rebuild or reinstall after fooyin upgrades.
- **Prebuilt releases:** GitHub Release `.fyplugin` bundles target Ubuntu 24.04 (`x86_64`) with Qt `6.4` and the fooyin `0.16.0` SDK (`org.fooyin.fooyin.plugin/2`). These `fooyin0.16.0` SDK bundles work on fooyin `0.16.x`. Build from source on Arch Linux, Fedora, or Flatpak.
- **Build dependencies:** C++23 compiler (GCC or Clang), CMake `>= 3.21`, Ninja, `pkg-config`, Qt 6 (`qt6-base >= 6.4`), fooyin `>= 0.15.1` headers/SDK, FFmpeg (`libavcodec >= 60`, `libavutil >= 58`, tested up to FFmpeg `9.1`), `libdvdread >= 6.1` (`DVDOpenStreamAudio` on `>= 7.0`, `DVDOpenStream2` plus built-in UDF 1.02 fallback on `6.1.x`), and `pugixml`. Fedora `ffmpeg-free` packages build the plugin; MLP-encoder CLI tests require full FFmpeg.
- **Optional verification tools:** `clang` (`clang++`), `gtest`, `clang-format`, `clang-tidy`, and `python3` for `./scripts/verify.sh`.

## Install

| Method / Platform | Instructions |
| --- | --- |
| Prebuilt `.fyplugin` (Ubuntu 24.04 x64) | [Prebuilt `.fyplugin` (Ubuntu 24.04 x64)](#prebuilt-fyplugin-ubuntu-2404-x64) |
| Arch Linux | [Arch Linux](#arch-linux) |
| Fedora 45+ | [Fedora 45+](#fedora-45) |
| Ubuntu 24.04 (fooyin SDK) | [Ubuntu 24.04 (fooyin SDK)](#ubuntu-2404-fooyin-sdk) |
| `.fyplugin` Bundle | [Build a `.fyplugin` Bundle](#build-a-fyplugin-bundle) |
| Uninstall | [Uninstall](#uninstall) |

### Prebuilt `.fyplugin` (Ubuntu 24.04 x64)

> [!IMPORTANT]
> The release `.fyplugin` targets Ubuntu 24.04 (`x86_64`) with Qt `6.4` and the fooyin `0.16.0` SDK (`org.fooyin.fooyin.plugin/2`). These `fooyin0.16.0` SDK bundles work on fooyin `0.16.x`. They do not load on Arch Linux, Fedora, or Flatpak; build from source on those systems.

1. Download `fooyin-dvda-<tag>-ubuntu24.04-fooyin0.16.0-qt6.4-x64.fyplugin` and `SHA256SUMS.txt` from [GitHub Releases](https://github.com/husubtw/fooyin-dvda/releases/latest).
2. Verify the checksum: `sha256sum -c SHA256SUMS.txt`
3. Install in fooyin via **Settings → Plugins → Install...** (or drag and drop onto the Plugins page) and restart fooyin.

### Arch Linux

```bash
sudo pacman -S --needed base-devel cmake ffmpeg fooyin libdvdread ninja pkgconf pugixml qt6-base
git clone https://github.com/husubtw/fooyin-dvda.git
cd fooyin-dvda
cmake --preset release
cmake --build --preset release
cmake --install build-release --prefix ~/.local
```

This installs `fyplugin_dvda.so` into `~/.local/lib/fooyin/plugins/fyplugin_dvda.so`. Restart fooyin and confirm **DVD-Audio** appears under **Settings → Plugins**.

### Fedora 45+

```bash
sudo dnf install cmake fooyin-devel gcc-c++ libavcodec-free-devel libavutil-free-devel \
  libdvdread-devel ninja-build pkgconf-pkg-config pugixml-devel qt6-qtbase-devel
git clone https://github.com/husubtw/fooyin-dvda.git
cd fooyin-dvda
cmake --preset release -DDVDA_PLUGIN_INSTALL_DIR=lib/fooyin/plugins
cmake --build --preset release
cmake --install build-release --prefix ~/.local
```

Fedora's `fooyin-devel` sets `FOOYIN_PLUGIN_INSTALL_DIR` to `lib64/fooyin/plugins` for system installs (`--prefix /usr`). Pass `-DDVDA_PLUGIN_INSTALL_DIR=lib/fooyin/plugins` for user installs under `~/.local` because fooyin scans `~/.local/lib/fooyin/plugins`.

### Ubuntu 24.04 (fooyin SDK)

```bash
sudo apt-get update
sudo apt-get install -y --no-install-recommends \
  ca-certificates cmake curl g++ libarchive13t64 libavcodec-dev libavutil-dev \
  libdvdread-dev libicu74 libpugixml-dev libqcoro6core0t64 libqcoro6network0t64 \
  libqt6sql6-sqlite libqt6svg6 libtag1v5 ninja-build pkg-config qt6-base-dev \
  xz-utils zlib1g

git clone https://github.com/husubtw/fooyin-dvda.git
cd fooyin-dvda
curl -fsSL https://github.com/fooyin/fooyin/releases/download/v0.16.0/fooyin-sdk-0.16.0-linux-x64-qt6.4.tar.xz \
  -o fooyin-sdk.tar.xz
echo "4387040034e5dfb99c2bb3b91673b63974a27cf9f9011992da39b6d619fa32e0  fooyin-sdk.tar.xz" | sha256sum -c -
mkdir -p fooyin-sdk
tar -xJf fooyin-sdk.tar.xz -C fooyin-sdk --strip-components=1

cmake --preset release -DCMAKE_PREFIX_PATH="$PWD/fooyin-sdk"
cmake --build --preset release
cmake --install build-release --prefix ~/.local
```

Builds against the `0.16.0` SDK (`org.fooyin.fooyin.plugin/2`) target fooyin `0.16.x`.

### Build a `.fyplugin` Bundle

```bash
cmake -S . -B build-bundle -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DDVDA_BUILD_BUNDLE=ON \
  -DDVDA_BUILD_TESTS=OFF
cmake --build build-bundle --target package_plugin
```

Pass `-DCMAKE_PREFIX_PATH="$PWD/fooyin-sdk"` when building against the SDK tarball. This builds `build-bundle/fooyin-dvda-linux-x64.fyplugin` containing `linux-x64/fyplugin_dvda.so`, `README.md`, and `licenses/LICENSE`.

### Uninstall

For a `.fyplugin` bundle installed in fooyin, open **Settings → Plugins**, select **DVD-Audio**, click **Remove**, apply, and restart fooyin (or run `rm -rf ~/.local/lib/fooyin/plugins/husubtw.dvd-audio`).

For a source install under `~/.local`:

```bash
rm -f ~/.local/lib/fooyin/plugins/fyplugin_dvda.so
```

## Usage & Settings

Open **DVD-Audio Settings** from **Settings → Plugins → DVD-Audio → Configure** (or right-click **DVD-Audio** and choose **Configure**), or configure **DVD-Audio** under **Settings → Playback → Decoding**.

| Section | Setting | Options / Range | Default |
| --- | --- | --- | --- |
| **Input** | `Preferable Mode` | `None` / `Stereo` / `Multichannel` | `None` |
| **Input** | `Do not load stereo downmixes` | On / Off | Off |
| **Input** | `Do not load short tracks` | On / Off | Off |
| **Input** | `Do not load untagged tracks` | On / Off | Off |
| **Input** | `Store tags with ISO` | On / Off | Off |
| **Other** | `Trace` | On / Off | Off |

Track filtering changes take effect when you open or reload an album. Fooyin does not rescan existing playlists.

By default, `fooyin-dvda` stores XML v1.2 metadata and cover art in `<AppDataLocation>/dvda_metabase/<MD5>.xml` (or `<fooyin-dir>/data/dvda_metabase/` in portable mode). Enable **Store tags with ISO** to read and write a `<disc>.xml` sidecar beside each `.iso` file.

## Known Limitations & Host Notes

- **Standalone stream tag writes:** `fooyin-dvda` rejects `dvda_metabase` tag and cover writes on standalone `.aob`, `.mlp`, and `.thd` files.
- **Stereo downmix subsongs:** `fooyin-dvda` skips XML tag writes on stereo downmix subsongs so edits target the native multichannel subsong.
- **Batch-editing multi-subsong `.iso` tags (`fooyin 0.15.1` / `0.16.x`):** Stop playback before batch-editing tags across subsongs of an `.iso` image so the active playback handle does not conflict with metadata updates.
- **Write permissions for tag/cover writes (`fooyin 0.15.1` / `0.16.x`):** Fooyin checks write permission on the target track path before invoking plugin tag or cover write handlers, including when `fooyin-dvda` writes to the central `dvda_metabase` store.
- **Optical CPPM/CPRM access:** Physical copy-protected discs require read access to `/dev/sr*` (such as membership in the `optical` or `cdrom` group).

## Development & Testing

Run the full verification suite (`dev`, `asan`, and `release` presets, ASan/UBSan/LSan core/plugin/GUI tests, `libdvda_core.a` symbol hygiene, `clang-format`, `clang-tidy`, and `ldd -r` linkage checks):

```bash
./scripts/verify.sh
```

Run individual CTest presets:

```bash
ctest --preset dev
ctest --preset asan
```

## Related fooyin Plugins

| Plugin | Scope |
| --- | --- |
| [fooyin-sacdiso](https://github.com/husubtw/fooyin-sacdiso) | Scarletbook SACD `.iso` (DSD64/DST) input plugin with `foo_input_sacd` XML metabase |
| [fooyin-dvda](https://github.com/husubtw/fooyin-dvda) | DVD-Audio (`.iso`, `AUDIO_TS.IFO`, `.aob`, `.mlp`, `.thd`) input plugin with CPPM/CPRM and `dvda_metabase` |
| [fooyin-drmeter](https://github.com/husubtw/fooyin-drmeter) | Offline Dynamic Range (TT DR14) scanner with `foo_dr.txt` logs and DR tag writing |

## License & Acknowledgments

This project uses the [GNU General Public License v3.0 or later](LICENSE) (`GPL-3.0-or-later`) for personal playback of discs and media you own.

### Upstream Attributions

- **[fooyin](https://github.com/fooyin/fooyin)** (`GPL-3.0-or-later`, Luke Taylor): host audio player and plugin SDK.
- **[FFmpeg](https://ffmpeg.org/)** (`libavcodec`, `libavutil`, `LGPL-2.1-or-later` / `GPL-2.0-or-later`): MLP / TrueHD decoding, MD5 hashing, and Base64 encoding/decoding.
- **[libdvdread](https://code.videolan.org/videolan/libdvdread)** (`GPL-2.0-or-later`, VideoLAN): UDF filesystem indexing for `.iso` images.
- **[pugixml](https://pugixml.org/)** (`MIT`): XML parsing and serialization for `dvda_metabase` files.
- **[VideoLAN `libdvdcss`](https://code.videolan.org/videolan/libdvdcss) / `libdvdcpxm`** (`GPL-2.0-or-later`, VideoLAN, Maxim V. Anisiutkin, Saifelden Ismail): CPPM/CPRM C2 cipher, MKB processing, device key tables, and CSS bus-key authentication adapted in `src/core/dvda_cpxm.cpp`.
- **`foo_input_dvda`** (`LGPL-2.1-or-later`, Maxim V. Anisiutkin): DVD-Audio channel assignment tables/heuristics adapted in `src/core/dvda_types.h` and `dvda_metabase` XML v1.2 format compatibility.
