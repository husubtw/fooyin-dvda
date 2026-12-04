# fooyin-dvda

Native Linux DVD-Audio input plugin (`fyplugin_dvda.so`) for [fooyin](https://github.com/fooyin/fooyin) (`>= 0.15.1`).

## Features

- **Media & container support**: `.iso` (UDF disc images), `AUDIO_TS.IFO` (mounted discs and unpacked `AUDIO_TS` directories), standalone `.aob`, and raw `.mlp` / `.thd` streams.
- **SACD ISO coexistence**: Inspects `.iso` headers so SACD images are passed through cleanly to `fyplugin_sacdiso.so` without conflicts.
- **Bit-perfect decoding**: Native 16/20/24-bit LPCM (`S16` / MSB-aligned `S24In32`, zero resampling or dithering) and FFmpeg-backed MLP / TrueHD decoding with explicit channel layout mapping.
- **Stereo downmix**: Supports DVD-Audio embedded stereo downmix coefficients when enabled.
- **Native Linux CPPM/CPRM**: Built-in `SG_IO` / `CDROM` ioctl media key block & sector decryption for copy-protected DVD-Audio discs.
- **Metadata & artwork**: Bidirectional `foo_input_dvda`-compatible XML v1.2 `dvda_metabase` tag and cover art read/write support (central metabase or sidecar alongside `.iso`).
- **Settings UI**: Integrated fooyin settings page (`Preferable Mode`, `Do not load stereo downmixes`, `Do not load short tracks`, `Do not load untagged tracks`, `Store tags with ISO`, and `Trace` logging).

## Build Dependencies

### Required
- `fooyin >= 0.15.1` (development headers and CMake config)
- `qt6-base`
- `ffmpeg` (`libavcodec >= 61`, `libavutil >= 59`)
- `libdvdread >= 7.0`
- `pugixml`
- `cmake >= 3.21`
- `ninja`
- C++23 compiler (GCC or Clang)

### Optional (Development & Verification)
- `gtest` (for `dvda_core_tests` and `dvda_plugin_tests`)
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

Restart `fooyin` and verify **DVD-Audio** is enabled under **Settings → Plugins**.

### Full Verification Suite

Runs `dev` and `asan` presets, ASan/UBSan/LSan unit tests, `libdvda_core.a` symbol hygiene checks, `clang-format`, `clang-tidy`, and `ldd -r` linkage checks:

```bash
./scripts/verify.sh
```

## Known `fooyin 0.15.1` Host Notes

- **Batch-editing multi-subsong `.iso` tags**: Stop playback before batch-editing tags across subsongs of an `.iso` image so the active playback handle does not conflict with metadata updates.
- **Write permissions for tag/cover writes**: `fooyin` requires write permission on the target track path before invoking plugin tag/cover write handlers (even when tags are written to the central `dvda_metabase` store).

## License

Licensed under the [GNU General Public License v3.0 or later](LICENSE) (`GPL-3.0-or-later`).
