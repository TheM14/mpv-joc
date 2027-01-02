# Changelog

[简体中文](CHANGELOG.md) · [Installation and settings](README.en.md#installation-and-first-playback)

## Unreleased

### Upgrading

- Windows and Android now use [Dekophony 2.3.1](https://github.com/TheM14/Dekophony/tree/v2.3.1) to decode E-AC-3 JOC natively. The plugin plays JOC without `ffmpeg.exe`. Ordinary PCM takeover still uses FFmpeg. E-AC-3 without JOC stays with mpv’s regular decoder.
- Added AC-4 A-JOC playback to the Windows plugin and native decoder with speaker and Rosella binaural rendering, Dialnorm, background indexing and seek pre-roll. The plugin derives bare stream duration from rendered PCM. The native decoder uses mpv’s audio queue.
- The Windows plugin, native Windows player and Android arm64 app support AC-4 IMS stereo decoding and binaural rendering with the existing headphone profile.
- When upgrading the Windows plugin, replace `scripts/joc_mpv.dll` and the seven `dekophony_*.dll` files in its parent directory together. Remove any previous `joc-core` override or point it to the matching `dekophony_core.dll`.
- Binaural playback uses a user-supplied Rosella `.personalized_headphone` model. Check any existing `joc-hrtf` or `ad-joc-hrtf` setting. You can try JOC without a model in [speaker mode](README.en.md#installation-and-first-playback).

### Playback fixes

- The native player streams AC-4 A-JOC and IMS over HTTP and HTTPS. Android file managers and the document tree picker can also open these tracks via `content://`. On Windows, `--include` also accepts absolute drive paths passed with literal double quotes by a frontend.
- Both integrations follow Dekophony’s speaker positions. This fixes swapped side and rear surrounds in the native 7.1 path. The plugin now distinguishes 7.1 from 5.1.2 and supports 6.0.
- The plugin limits external track selection to the current file so the next file can play its only audio track.
- The plugin selects the rendered track before playback begins and restores the previous mute state after probing. Closing a file releases active loopback connections and stops the container reader.
- The plugin serves the requested WAV byte range and prefers the target audio track’s duration. It fixes an issue where some 7.1 files produced only a WAV header.
- For ordinary audio takeover, the plugin uses the headphone model and labels the rendered track as binaural.
- When falling back on regular E-AC-3, the native decoder replays all buffered probe packets before forwarding the end-of-stream signal. This fixes a stall on short tracks.
- Fixed an assertion in native builds when running `mpv --list-options` or querying the default value of `ad-joc-rosella-filterbank` through libmpv. The default filterbank remains `public`.

### Rendering changes

- [Rosella](https://github.com/TheM14/Dekophony/tree/v2.3.1/module/rosella_binaural_renderer) uses less CPU for binaural playback of E-AC-3 JOC and AC-4 A-JOC. Existing headphone models and settings still work.
- A-JOC binaural playback follows each object's mode by default. Enable `joc-force-ajoc-mode` or `ad-joc-force-ajoc-mode` to use the selected distance (`near`, `mid` or `far`) for every object.
- E-AC-3 JOC, AC-4 A-JOC and IMS share the same Dolby Dialnorm setting. Enable `joc-dialnorm` in the plugin or `ad-joc-dialnorm` in the native decoder to target −31 dBFS. Both options default to off.
- [Ordinary audio takeover](https://github.com/TheM14/Dekophony/commit/47f3106d7bc49f4d8433af164892b9111ef34a39) corrects the elevation of fixed sources and keeps valid samples in very short clips and partial final frames.
- [Some 7.1 streams](https://github.com/TheM14/Dekophony/commit/285543b0b1096480c5e60c8e537a82f42cd671df) now route the LFE channel correctly when individual frames lack JOC metadata.
- [Speaker rendering](https://github.com/TheM14/Dekophony/commit/e585346f0ea5e68d4005c787d7da63f34713f53d) clears residual state when restarting playback from the beginning.

### Build and verification

- Default builds link [Dekophony AC-4 Decoder v1.0.5](https://github.com/TheM14/Dekophony-AC-4-Decoder/tree/v1.0.5) and [AC-4-IMS-Deko v0.1.3](https://github.com/TheM14/AC-4-IMS-Deko/tree/v0.1.3) statically. Run the upstream A-JOC module tests on Windows and use the [A-JOC comparison tool](tools/verify_ajoc.py) to compare PCM from both playback paths.
- The [dependency lock](deps.lock.json) pins mpv v0.42.0, Dekophony, mpv-android and key build dependencies separately. Builds patch a private copy of mpv and check compatibility with upstream HEAD separately.
- Windows CI builds the plugin, mpv and libmpv and checks runtime dependencies and fallback playback. A new [comparison tool](tools/verify_parity.ps1) checks complete PCM recordings.
- Android CI again signs `mpv-joc-android-apk` with the repository key on pushes to `main` and manual runs. A separate manual workflow builds `mpv-joc-android-apk-debug`.
