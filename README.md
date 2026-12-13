# fooyin-dvda

Native Linux DVD-Audio input plugin (`fyplugin_dvda.so`) for [fooyin](https://github.com/fooyin/fooyin) (`>= 0.15.1`, tested on `0.15.1` and `0.16.0`).

## Features

- **Media & container support**: `.iso` (UDF disc images), `AUDIO_TS.IFO` (mounted discs and unpacked `AUDIO_TS` directories), standalone `.aob`, and raw `.mlp` / `.thd` streams.
- **SACD ISO coexistence**: Inspects `.iso` headers so SACD images are passed through cleanly to `fyplugin_sacdiso.so` without conflicts.
- **Bit-perfect decoding**: Native 16/20/24-bit LPCM (`S16` / MSB-aligned `S24In32`, zero resampling or dithering) and FFmpeg-backed MLP / TrueHD decoding with explicit channel layout mapping.
- **Stereo downmix**: Supports DVD-Audio embedded stereo downmix coefficients when enabled.
- **Native Linux CPPM/CPRM**: Built-in `SG_IO` / `CDROM` ioctl media key block & sector decryption for copy-protected DVD-Audio discs.
- **Metadata & artwork**: Bidirectional `foo_input_dvda`-compatible XML v1.2 `dvda_metabase` tag and cover art read/write support (central metabase or sidecar alongside `.iso`).
- **Settings UI**: Configure options in the **DVD-Audio Settings** dialog from **Settings → Plugins → DVD-Audio → Configure** or **Settings → Playback → Decoding**.

## Build Dependencies

### Required
- `fooyin >= 0.15.1` (development headers and CMake config; tested with `0.15.1` and `0.16.0`)
- `qt6-base` (`>= 6.4`)
- `ffmpeg` (`libavcodec >= 60`, `libavutil >= 58`; tested up to FFmpeg `9.1`)
- `libdvdread >= 6.1` (uses `DVDOpenStreamAudio` on `>= 7.0` and `DVDOpenStream2` on `6.1.x`)
- `pugixml`
- `cmake >= 3.21`
- `ninja`
- C++23 compiler (GCC or Clang)

### Optional (Development & Verification)
- `gtest` (for `dvda_core_tests`, `dvda_plugin_tests`, and headless `dvda_gui_tests`)
- `clang-format`
- `clang-tidy`
- `python` (used by `./scripts/verify.sh`)

## Build, Verify, and Install

### Release Build

```bash
cmake --preset release
cmake --build --preset release
```

### User-Level Install

```bash
install -Dm755 build-release/fyplugin_dvda.so ~/.local/lib/fooyin/plugins/fyplugin_dvda.so
```

Restart `fooyin` and verify **DVD-Audio** loads under **Settings → Plugins** (see [Settings](#settings)).

### `.fyplugin` Bundle Packaging

```bash
cmake -S . -B build-bundle -G Ninja -DCMAKE_BUILD_TYPE=Release -DDVDA_BUILD_BUNDLE=ON -DDVDA_BUILD_TESTS=OFF
cmake --build build-bundle --target package_plugin
```

Produces `build-bundle/dvda-linux-x64.fyplugin` containing `linux-x64/fyplugin_dvda.so` and `licenses/LICENSE`.

### Full Verification Suite

Runs `dev`, `asan`, and `release` presets, ASan/UBSan/LSan core/plugin/GUI unit tests, `libdvda_core.a` symbol hygiene checks, `clang-format`, `clang-tidy`, and `ldd -r` linkage checks:

```bash
./scripts/verify.sh
```

## Settings

Open **Settings → Plugins**, select **DVD-Audio**, and click **Configure** (or right-click and choose **Configure**). You can open **DVD-Audio Settings** from **Settings → Playback → Decoding** by configuring **DVD-Audio** there.

| Section | Setting | Options | Default |
|---|---|---|---|
| **Input** | `Preferable Mode` | `None` / `Stereo` / `Multichannel` | `None` |
| **Input** | `Do not load stereo downmixes` | On / Off | Off |
| **Input** | `Do not load short tracks` | On / Off | Off |
| **Input** | `Do not load untagged tracks` | On / Off | Off |
| **Input** | `Store tags with ISO` | On / Off | Off |
| **Other** | `Trace` | On / Off | Off |

Track filtering changes take effect when you open or reload an album; `fooyin` does not rescan existing playlists.

## Known `fooyin 0.15.1` / `0.16.0` Host Notes

- **Batch-editing multi-subsong `.iso` tags**: Stop playback before batch-editing tags across subsongs of an `.iso` image so the active playback handle does not conflict with metadata updates.
- **Write permissions for tag/cover writes**: `fooyin` requires write permission on the target track path before invoking plugin tag/cover write handlers (even when tags are written to the central `dvda_metabase` store).

## License & Acknowledgments

Licensed under the [GNU General Public License v3.0 or later](LICENSE) (`GPL-3.0-or-later`).

This plugin is intended solely for personal playback of legally owned discs and media.

### Upstream Attributions

- **[fooyin](https://github.com/fooyin/fooyin)** (`GPL-3.0-or-later`, Luke Taylor) — host audio player and plugin SDK.
- **[FFmpeg](https://ffmpeg.org/)** (`libavcodec`, `libavutil`, `LGPL-2.1-or-later` / `GPL-2.0-or-later`) — MLP / TrueHD decoding, MD5 hashing, and Base64 encoding/decoding.
- **[libdvdread](https://code.videolan.org/videolan/libdvdread)** (`GPL-2.0-or-later`, VideoLAN) — UDF filesystem indexing for `.iso` images.
- **[pugixml](https://pugixml.org/)** (`MIT`) — XML parsing and serialization for `dvda_metabase` files.
- **[VideoLAN `libdvdcss`](https://code.videolan.org/videolan/libdvdcss) / `libdvdcpxm`** (`GPL-2.0-or-later`, VideoLAN, Maxim V. Anisiutkin, Saifelden Ismail) — CPPM/CPRM C2 cipher, MKB processing, device key tables, and CSS bus-key authentication adapted in `src/core/dvda_cpxm.cpp`.
- **`foo_input_dvda`** (`LGPL-2.1-or-later`, Maxim V. Anisiutkin) — DVD-Audio channel assignment tables/heuristics adapted in `src/core/dvda_types.h` and `dvda_metabase` XML v1.2 format compatibility.
