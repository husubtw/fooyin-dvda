# Changelog

All notable changes to `fooyin-dvda` are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## [Unreleased]

### Added
- Verified compatibility with `fooyin 0.16.0`, `Qt 6.12`, and `FFmpeg 9.1` while maintaining `fooyin >= 0.15.1` support.
- Headless Qt Widgets GUI test suite (`dvda_gui_tests`, run with `QT_QPA_PLATFORM=offscreen`) covering `DvdaPluginConfigDialog`, `PluginSettingsProvider` single-instance reuse, and `DvdaPlugin::shutdown()` dialog cleanup.
- GitHub Actions CI workflow (`.github/workflows/ci.yml`) covering Ubuntu 24.04 (`fooyin 0.16.0` Linux SDK + `.fyplugin` bundle check), Arch Linux (full `./scripts/verify.sh`), and Fedora 45.
- GitHub Actions Release workflow (`.github/workflows/release.yml`) building and publishing ABI-scoped `fooyin-dvda-<tag>-ubuntu24.04-fooyin<ver>-qt<qt_ver>-x64.fyplugin` bundles with an ABI compatibility notice and `SHA256SUMS.txt` on `v*` tags.
- `NAME fooyin-dvda`, `FILES README.md`, and `LICENSE_FILES LICENSE` in `create_fooyin_plugin_bundle` so packaged `.fyplugin` bundles produce `fooyin-dvda-linux-x64.fyplugin` containing `linux-x64/fyplugin_dvda.so`, `README.md`, and `licenses/LICENSE`.
- GitHub issue templates (`.github/ISSUE_TEMPLATE/bug_report.yml` and `.github/ISSUE_TEMPLATE/config.yml`).
- Shared `tests/test_dvda_fixtures.h` test fixture helpers and `RandomAccessStream::readAllBounded()` / `DvdaFileSystem::readFileBounded()` core stream utilities.

### Changed
- Relaxed pkg-config minimums to `libavcodec >= 60`, `libavutil >= 58`, and `dvdread >= 6.1` (using `DVDOpenStreamAudio` on `libdvdread >= 7.0` and `DVDOpenStream2` on `6.1.x`) for Ubuntu 24.04 SDK compatibility.
- Updated `./scripts/verify.sh` to build the `release` preset before running `ldd -r` and to run `dvda_gui_tests`.
- Removed the **Settings → Plugins → DVD-Audio** tab (`DvdaSettingsPage`) so **DVD-Audio Settings** (`PluginConfigGuiPlugin`) serves as the sole settings UI. Open it from **Settings → Plugins → DVD-Audio → Configure** or **Settings → Playback → Decoding**.
- Switched `DvdaPluginConfigDialog` to a modeless, resizable layout (`440px` minimum width, no `QLayout::SetFixedSize`) with `OK` and `Cancel` buttons while keeping all six `Dvda/*` settings keys and defaults.

### Fixed
- Gated CPPM/CPRM optical device initialization on real optical backing devices (`st_dev` major `11`) so unpacked `AUDIO_TS` folders containing leftover `DVDAUDIO.MKB` files do not attempt to open host SSD/HDD block devices or emit misleading `optical` group errors.
- Fixed `DvdaMetabase` stale-reload bug where a failed commit left `dirty = true` and prevented subsequent writes from reloading newer on-disk XML.
- Preserved existing XML file permissions (or standard `0644` masked by process umask) across atomic metabase writes instead of inheriting `mkstemp`'s `0600` mode.
- Added CRC-16-validated `findValidatedMajorSyncOffset()` and reused it across MLP probing, track tail lookahead, and mid-stream resync to prevent false-sync truncation or resync loops.
- Stopped `loadDecodeOptions()` from creating the central `dvda_metabase` directory on read-only `init()` calls.
- Added pre-reserve bounds validation for `AUDIO_PGCIT` title tables in `dvda_ifo.cpp`.
- Added a built-in UDF 1.02 fallback in `UdfFileSystem` when `libdvdread 6.1.x` lacks `libdvdcss` and returns `nullptr` from `DVDOpenStream2()`.
- Added `AUDIO_TS.BUP` fallback when computing the first AOB sector in `readFirstAobSectorFromFs()`.

## [0.1.0] - 2026-12-04

### Added
- Initial release of `fooyin-dvda` (`fyplugin_dvda.so`), a native Linux DVD-Audio input plugin for `fooyin >= 0.15.1`.
- Support for `.iso` (UDF), `AUDIO_TS.IFO` directories, standalone `.aob`, and raw `.mlp` / `.thd` streams with SACD ISO coexistence.
- Bit-perfect 16/20/24-bit LPCM (`S16` / MSB-aligned `S24In32`) and FFmpeg-backed MLP / TrueHD decoding with explicit channel layouts and embedded stereo downmix support.
- Native Linux CPPM/CPRM (`SG_IO` / `CDROM` ioctl) decryption.
- Bidirectional `foo_input_dvda`-compatible XML v1.2 `dvda_metabase` tag and cover art storage.
- Integrated fooyin settings page and plugin configuration dialog.

[Unreleased]: https://github.com/husubtw/fooyin-dvda/compare/v0.1.0...HEAD
[0.1.0]: https://github.com/husubtw/fooyin-dvda/releases/tag/v0.1.0
