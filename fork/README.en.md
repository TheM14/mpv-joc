# Native JOC decoder for mpv

[简体中文](README.md) · [Installation and settings](../README.en.md#use-mpv-with-the-built-in-decoder) · [Example mpv.conf](mpv.conf.example) · [Android](docs/android.en.md) · [Build and test](#development-and-builds)

`ad_joc` is an audio decoder built into mpv and libmpv. Dekophony decodes and renders the selected E-AC-3 JOC or AC-4 A-JOC track natively. IMS uses AC-4-IMS-Deko. mpv manages timestamps, video, subtitles, track switching, filters and device output. Everything runs inside the player.

## Select a track on Windows

Download `mpv-ad-joc-windows` from a successful [Windows build](https://github.com/TheM14/mpv-joc/actions/workflows/build.yml) and extract the whole archive. If the second audio track carries JOC, try this in the player directory. Replace `--aid=2` with the ID shown by mpv. Omit it for a single audio track.

```powershell
.\mpv.com --no-config --ad=joc --aid=2 `
    --ad-joc-binaural=no `
    --ad-joc-layout=7.1 `
    --audio-channels=auto `
    --log-file=mpv-joc.log .\movie.mkv
```

- `ad=joc` enables the decoder. Remove it to restore mpv's default decoder selection. Keep `joc_mpv.dll` disabled in this player.
- `ad-joc-layout` sets the render layout. `audio-channels=auto` asks mpv to prefer the original channel layout. Choose a [layout](../README.en.md#speaker-layouts-and-channel-order) your device accepts and check both `renderer:` and `AO:` in the log. Both speaker and headphone rendering can produce stereo.
- For headphones, set `ad-joc-binaural=yes` and point `ad-joc-hrtf` at your Rosella model. Ordinary audio takeover defaults to off. See [settings](../README.en.md#settings).

## Decoding, fallback and seeking

For E-AC-3, the [decoder](files/audio/decode/ad_joc.c) retains up to 16 packets while checking the first 8 syncframes. Once it detects JOC, the [adapter](native/joc_bed.cpp) uses Dekophony’s `RawDecoder` to pair each compressed audio frame with 1536 PCM samples per channel for rendering. If the probe finds no JOC, it replays the original packets in order to mpv’s regular decoder and forwards the end-of-stream signal. The log reports `carries no JOC metadata` on this path.

With `ad-joc-pcm=yes`, other registered codecs use libavcodec for decoding and libswresample for conversion. The renderer treats the channels as fixed sound sources. At the end of the track, the decoder drains the pipeline and limits output to the valid input sample count. If a particular codec fails, try disabling takeover.

For E-AC-3 and ordinary audio, seeking clears queued packets, audio and timestamps and recreates the render stream. For ordinary audio, the first packet after a seek may be incomplete or damaged. The decoder prefers the timestamp of the first successfully decoded frame when available. The amount of audio available before the seek target depends on mpv's demuxer. Compare continuous playback from a common starting point to check PCM consistency.

AC-4 playback from a readable local path uses the [file decoder adapter](native/joc_ac4.cpp). Libavformat supplies timestamps for M4A, MP4 and MOV. The [syncframe demuxer](files/demux/demux_joc_ac4.c) handles bare streams. With `ad=joc`, mpv uses its audio decoder queue and keeps the file decoder open across seeks.

Local A-JOC playback starts background indexing on the first PCM block. Use `msg-level=ad=v` to see how many 48 kHz presentation samples the index covers and whether it is complete. On-demand seeking remains available if indexing fails. Speaker and binaural rendering use 16,384 and 81,920 samples of pre-roll respectively, rounded down to a 512-sample start boundary. If the remaining binaural block would run out before the next block is ready, the decoder primes that block before resuming playback.

For HTTP(S), Android document URIs and file descriptors, `ad_joc` reads packets from mpv’s existing stream. The first packet selects A-JOC or IMS. The decoder stays open across seeks. IMS compensates for decoder delay and drains the remaining samples at the end. With `msg-level=ad=v`, look for `AC-4 A-JOC: packet input` or `AC-4 IMS: packet input` and the starting timestamp.

Accurate seeks request about two seconds of pre-roll. If the first IMS update needs earlier frames, decoding resumes at the next independent packet within that window. The demuxer indexes syncframes for seekable raw documents and reads raw network streams sequentially.

<a name="development"></a>

## Development and builds

Use the [Windows build environment](../README.en.md#build-from-source) at the repository root. The first command checks source preparation and patching. The second runs a full build and fallback test.

```powershell
.\fork\tools\build_fork.ps1 -SkipBuild
.\fork\tools\build_fork.ps1
```

1. The [source preparation script](../tools/deps.py) verifies the archives and commits in the [lock file](../deps.lock.json). It patches a private copy under `build/windows/sources/`. See `paths.json` there for the source directories.
2. The [patch script](tools/apply_edits.py) checks the insertion points for Meson, decoder selection and option registration, then copies the [C sources and headers](files/audio/decode/). Source preparation runs the patch twice and compares the trees. On an mpv upgrade, check the files and insertion points reported by any failures.
3. MSVC x64 builds the plugin, the Dekophony SDK and `mpv_joc_eac3.dll`. This DLL exposes a C interface to mpv. The plugin links the same adapter statically. The native player uses a [private MSYS2 UCRT64 environment](../tools/ucrt64.py) with a dated package database and matching FFmpeg and x265 versions. Meson selects the SDK headers and import libraries with `-Ddekophony-dir`.
4. The [Windows checks](../tools/windows.py) verify the ABI, exported symbols and DLL dependencies. They stage the player in `build/windows/artifacts/player/` and compare PCM from regular decoding, native fallback and plugin probing on a four-frame E-AC-3 file.

**Development overrides.** Use `-MpvRef HEAD` to try upstream mpv or `-DekophonySource` for a local Dekophony checkout. These default to `build/development/` and stage binaries under `experimental/Release/`. Select another isolated directory with `-WorkDir`. The [drift workflow](../.github/workflows/drift.yml) checks the patch against the locked revision and upstream HEAD separately. It leaves the lock file alone and does not run playback tests.

## Compare complete PCM recordings

Record a baseline using the same decoder and playback path. Match the media, track, start position, model, layout, Dialnorm and quantization settings. PCM may differ from older builds that decoded JOC with FFmpeg. The examples use the default track and 2.0 output. Substitute your media and baseline WAV paths.

```powershell
.\tools\verify_parity.ps1 -Native `
  -MpvDir .\build\windows\artifacts\player `
  -Media .\sample.mkv `
  -Baseline .\native-AO.wav

.\tools\verify_parity.ps1 `
  -MpvDir .\stock-mpv `
  -Media .\sample.mkv `
  -Baseline .\plugin-HTTP.wav
```

`-Native` captures mpv's floating-point PCM output, which may include channel reordering or filtering. Plugin mode downloads the external WAV directly. Use `-Rosella` for the model and `-Int24` for quantization. The test tool requires a model with `-Pcm`. Keep a separate baseline for each command.

To test `-Dialnorm`, use an E-AC-3 JOC, AC-4 A-JOC or IMS track with a dialogue level above −31 dBFS and a baseline recorded with Dialnorm enabled. A track tagged at −31 dBFS should give identical results with the option on and off.

The [comparison tool](../tools/compare_wav.py) checks format, channel mask, frame count and SHA-256 of the full PCM payload. For matching formats it reports the first differing byte, sample frame and channel. Device output, frames delivered by the decoder and the player's output recording are distinct measurement points.

### Compare A-JOC playback

The [verification script](../tools/verify_ajoc.py) compares the same interval in stock mpv with the plugin and the native player. Run this example from the repository root to check 24,000 samples starting at 120 seconds. Substitute your stock mpv and media paths. For binaural playback, replace `--layout 7.1` with `--profile` and your headphone model path. Omit `--start` and `--length` for a complete short stream.

```powershell
python -I tools/verify_ajoc.py `
    --player .\build\windows\artifacts\player\mpv.exe `
    --stock .\stock\mpv.exe `
    --plugin .\build\windows\artifacts\cplugin\scripts\joc_mpv.dll `
    --layout 7.1 --start 120 --length 0.5 .\sample.ac4
```

With `--profile`, add `--mode near` to start in near mode and follow each object's metadata. Add `--force-ajoc-mode` to compare both players with all objects fixed to near mode.

For network playback, substitute a local M4A, MP4 or MOV containing A-JOC and add `--http`. The script serves that file over loopback with byte-range support. It checks native packet decoding, channel layout and sample count, then reports the maximum sample difference from local playback.

Both comparison tools accept `--fd` to test decoding and seeking from an open file descriptor without a file path. For seeks in raw `.ac4` files, use `--fd` alone. Raw streams over HTTP support sequential playback only.

The [IMS comparison tool](../tools/verify_ims.py) uses the AC-4-IMS-Deko CLI as its reference. Pass `--cli`, `--player` and `--http` to check file and packet decoding. Add `--dialnorm` to set the dialogue target to −31 dBFS in both the CLI and the player. `--start` counts samples per channel. Repeat it to compare several starting positions.

[Project license](../LICENSE) · [mpv license text](../LICENSE-mpv) · [Third-party notices](../THIRD_PARTY_NOTICES.md)
