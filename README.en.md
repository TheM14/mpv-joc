# mpv-joc

[简体中文](README.md) · [Get started](#installation-and-first-playback) · [Verify JOC playback](#verify-joc-playback-and-select-a-track) · [Settings](#settings) · [Channel order](#speaker-layouts-and-channel-order) · [Troubleshooting](#troubleshooting) · [Build](#build-from-source) · [Changelog](CHANGELOG.en.md)

**mpv-joc** plays **E-AC-3 JOC (Dolby Atmos)** tracks in mpv. FFmpeg decodes the underlying audio. [Dekophony](https://github.com/TheM14/Dekophony/tree/v2.0.0) uses it with the JOC data and spatial metadata to reconstruct audio objects, then renders them to binaural stereo for headphones or up to 16 speaker channels (9.1.6). mpv handles synchronization, filtering and device output from the resulting 48 kHz PCM.

| Integration | Supported platforms | How it works |
|---|---|---|
| [`cplugin`](#use-your-existing-mpv) | Windows x64 | Loads into an existing mpv build as a C plugin, runs a separate FFmpeg executable to decode the underlying audio and adds the rendered audio as an external track. |
| [`ad_joc`](#use-mpv-with-the-built-in-decoder) | Windows x64, [Android arm64](fork/docs/android.en.md) (experimental) | Runs inside mpv as a built-in decoder, processing the selected track directly and preserving its timestamps. |

Both integrations have been tested in mpv on Windows with 5.1 and 7.1 beds. The Android debug APK builds and passes signature verification. Playback on a device remains untested.

The project renders JOC locally. It does not provide Atmos bitstream passthrough, TrueHD Atmos object decoding or master file export.

<a name="start"></a>

## Installation and first playback

Open a successful [Windows build](https://github.com/TheM14/mpv-joc/actions/workflows/build.yml) and download the appropriate test build under **Artifacts**, or [build from source](#build-from-source). **Enable one integration per player.**

Start with a local file known to contain JOC. The examples use **2.0 speakers** so you can try playback without a headphone model. Run PowerShell commands in the directory containing `mpv.exe` and replace `movie.mkv` with your file.

<a name="plugin"></a>

### Use your existing mpv

1. Use 64-bit mpv with `cplugins` support and install [FFmpeg](https://ffmpeg.org/download.html). Run `ffmpeg -version` in PowerShell. If it cannot find FFmpeg, set `joc-ffmpeg` as shown in the [example configuration](config/cplugin-mpv.conf.example).
2. Extract **`mpv-joc-cplugin-windows-x64`** into mpv's active configuration directory, keeping the directory structure. This is normally `%APPDATA%\mpv`. If `portable_config` already exists next to `mpv.exe`, use that directory. See the [mpv manual](https://mpv.io/manual/stable/#files-on-windows) for custom locations.
3. Add these two lines to `mpv.conf` in that directory, restart mpv and open your file.

```ini
script-opt=joc-output=speaker
script-opt=joc-layout=2.0
```

Only the plugin DLL goes in `scripts`. Keep all seven `dekophony_*.dll` files together and replace them as a set when upgrading. Supply your own `mpv.conf` and headphone model.

```text
mpv/
├── mpv.conf
├── scripts/
│   └── joc_mpv.dll
├── dekophony_core.dll
├── dekophony_eac3.dll
├── dekophony_joc.dll
├── dekophony_multichannel_pcm.dll
├── dekophony_equal_power.dll
├── dekophony_rosella.dll
├── dekophony_atmos_master.dll
└── build-info.json
```

<a name="native"></a>

### Use mpv with the built-in decoder

Extract **`mpv-ad-joc-windows`** into its own directory. Keep `mpv.exe`, `mpv.com`, `libmpv-2.dll` and all companion DLLs together. The player needs no separate `ffmpeg.exe`. Try it with your existing configuration disabled.

```powershell
.\mpv.com --no-config --ad=joc --ad-joc-binaural=no --ad-joc-layout=2.0 --log-file=mpv-joc.log .\movie.mkv
```

To keep these settings, save the following in `portable_config\mpv.conf` next to this player. `mpv.com` is the console launcher. A separate configuration keeps the native decoder options out of stock mpv. [Example configuration](fork/mpv.conf.example) · [Native decoder guide](fork/README.en.md)

```ini
ad=joc
ad-joc-binaural=no
ad-joc-layout=2.0
```

<a name="check"></a>

## Verify JOC playback and select a track

Try a raw `.eac3` or `.ec3` stream, or an E-AC-3 JOC track in MP4 / MOV (including `.m4a`) or Matroska (`.mkv`, `.mka`). The extension, an Atmos label or the `eac3` codec name alone cannot confirm JOC.

- **Plugin** — The plugin checks the first E-AC-3 track it finds. In mpv's track list, look for a selected external track such as `JOC 2.0` or `JOC binaural`. In `joc_decoder.log`, look for `is a JOC stream` or `carries JOC in audio track` followed by `attach:`. Ordinary PCM takeover also uses a `JOC` track title, so check the `probe:` line to identify the source. The plugin reads local files and serves the rendered WAV to mpv over `127.0.0.1`.
- **Native player** — Use mpv's audio track menu or an option such as `--aid=2` to select the original track. In the log produced by `--log-file=mpv-joc.log`, check for a selected `eac3` track, `Opening decoder joc` and the expected `renderer:` line. Regular E-AC-3 also initializes the renderer. A subsequent `carries no JOC metadata` means the player switched to regular decoding. Longer JOC tracks also show an increasing `samples_out` count.

For example, a movie might have Mandarin AAC followed by English E-AC-3. The second track may appear as `audio track 1` in the plugin's zero-based log and as `--aid=2` in mpv. Switching to an original track lets you hear it directly. The plugin keeps its original source selection. Use the native player to choose between several E-AC-3 tracks.

## Listen on headphones

Supply a Rosella `.personalized_headphone` model. It includes the room response. **Replace** the first-playback settings with the corresponding configuration below, edit the path and restart mpv.

**Plugin**

```ini
script-opt=joc-output=binaural
script-opt=joc-hrtf=D:/Audio/HRTF/binaural.personalized_headphone
```

**Native player**

```ini
ad=joc
ad-joc-binaural=yes
ad-joc-hrtf=D:/Audio/HRTF/binaural.personalized_headphone
```

With no explicit path, both integrations look for `binaural.personalized_headphone`. The plugin checks the `HRTF` subdirectory beside `joc_mpv.dll` and then the one in its parent directory. On Windows, the native player checks `HRTF` beside `mpv.exe`, then under the config directory. It repeats this search for the `joc-hrtf` subdirectory.

If the model is missing, the plugin leaves the original track playing. The native decoder warns and switches to the speaker layout. mpv can downmix that output to stereo. To confirm binaural playback, check the external track title or look for `renderer: binaural`.

<a name="options"></a>

## Settings

In `mpv.conf`, use one `script-opt=joc-key=value` line per plugin option. For the native decoder, use `ad=joc` and `ad-joc-key=value`. Adding individual `script-opt` entries preserves options for other scripts. On the command line, prefix each option with `--`. The table gives the built-in defaults.

| Plugin | Native player | Default and effect |
|---|---|---|
| `joc-output` | `ad-joc-binaural` | Defaults to `binaural` / `yes`. Use `speaker` / `no` for speakers. |
| `joc-layout` | `ad-joc-layout` | `7.1`. Selects a [speaker layout](#speaker-layouts-and-channel-order). |
| `joc-hrtf` | `ad-joc-hrtf` | Empty for automatic lookup. Accepts the full path to a model file. |
| `joc-mode` | `ad-joc-mode` | Binaural listening distance. Defaults to `mid`. Also accepts `near` and `far`. |
| `joc-rosella-filterbank` | `ad-joc-rosella-filterbank` | `public` (`1`) by default. Also accepts `captured` (`2`). |
| `joc-gain-db` | `ad-joc-gain-db` | `0` dB. Negative values attenuate the signal. The native decoder accepts −60 to +12 dB. |
| `joc-int24` | `ad-joc-int24` | `no` for float32. If enabled, the plugin delivers a 24-bit integer WAV. The native decoder delivers quantized values to mpv as float32. |
| `joc-pcm` | `ad-joc-pcm` | `no`. Enables [ordinary audio takeover](#ordinary-audio-takeover). |

<details>
<summary>Plugin-only options, including FFmpeg, WASAPI and logging</summary>

| Plugin key | Default | Effect |
|---|---|---|
| `joc-enabled` | `yes` | Set to `no` to skip probing and track attachment. |
| `joc-ffmpeg` | `ffmpeg` | Executable name or full path to FFmpeg. |
| `joc-core` | Empty | Full path to `dekophony_core.dll`. By default the plugin searches its own directory and then its parent. |
| `joc-wasapi` | `auto` | `yes` requests WASAPI. Both `auto` and `no` leave mpv's audio output selection alone. |
| `joc-exclusive` | `no` | `yes` requests `audio-exclusive=yes` on a compatible device. |
| `joc-mute-until-ready` | `yes` | Temporarily mutes candidate files during probing and restores the previous mute state. |
| `joc-tail` | `5` | Binaural tail limit in seconds. `0` disables the tail. Playback remains bounded by the program duration. |
| `joc-object-delay` | `1473` | Object delay in samples. The native decoder always passes 1473. |
| `joc-threads` | `0` | JOC reconstruction threads. The current engine maps `0` to one thread and supports up to 15. |
| `joc-chunk` | `2` | Target audio duration per loopback write, from 0.25 to 10 seconds, subject to a byte limit. |
| `joc-attach` | `yes` | Set to `no` to serve the local WAV for capture without adding a track. |
| `joc-verbose` | `no` | Log HTTP requests and seeks. |
| `joc-log` | Empty | Log file path. Defaults to `joc_decoder.log` in the explicit `config-dir` or, if unset, the parent of the plugin directory. |

</details>

<a name="pcm"></a>

## Ordinary audio takeover

Leave this off for JOC alone. When enabled, Dekophony renders 2.0, 5.1 and 7.1 inputs as fixed sound sources. TrueHD contributes only its decoded channels. Atmos object metadata in TrueHD is unavailable.

- **Plugin** — Supports [candidate files](src/cplugin_main.cpp) such as WAV, FLAC, MP3, AAC, Opus, AC-3, DTS and TrueHD, as well as supported containers where no JOC was detected. FFmpeg needs `libsoxr`. It decodes the entire **first audio track** (`0:a:0`) to a temporary 48 kHz float32 WAV before playback. Only 2, 6 or 8 decoded channels work. Eight channels take about 88 MiB per minute. Startup can take time. This path always needs a binaural model, even with speaker output selected.
- **Native player** — Streams the selected track for [registered codecs](fork/files/audio/decode/ad_joc.c). Both binaural and speaker output work. Channel counts other than 2, 6 or 8 are converted to stereo first. Regular E-AC-3 still goes through JOC detection and falls back to regular decoding.

<a name="channels"></a>

## Speaker layouts and channel order

The two integrations share 11 layouts. The table lists samples in renderer order using the speaker identifiers the native decoder passes to mpv. `FL/FR` are front left/right, `FC` is the center, `LFE` is the low-frequency effects channel, `SL/SR` and `BL/BR` are side and rear surrounds, and `WL/WR` are front wides. `TF`, `TS` and `TB` are the front, middle and rear overhead pairs.

| Layout | Channels | Delivery order |
|---|---:|---|
| 2.0 | 2 | `FL FR` |
| 3.1 | 4 | `FL FR FC LFE` |
| 4.0 | 4 | `FL FR BL BR` |
| 5.1 | 6 | `FL FR FC LFE BL BR` |
| 7.1 | 8 | `FL FR FC LFE SL SR BL BR` |
| 5.1.2 | 8 | `FL FR FC LFE BL BR TSL TSR` |
| 5.1.4 | 10 | `FL FR FC LFE BL BR TFL TFR TBL TBR` |
| 7.1.2 | 10 | `FL FR FC LFE SL SR BL BR TSL TSR` |
| 7.1.4 | 12 | `FL FR FC LFE SL SR BL BR TFL TFR TBL TBR` |
| 9.1.4 | 14 | `FL FR FC LFE SL SR BL BR WL WR TFL TFR TBL TBR` |
| 9.1.6 | 16 | `FL FR FC LFE SL SR BL BR WL WR TFL TFR TSL TSR TBL TBR` |

For 5.1-based layouts, mpv labels the single surround pair `BL BR`. The 7.1 and 9.1 families deliver side surrounds `SL SR` before rear surrounds `BL BR`.

**Prefer the native player for multichannel systems.** The plugin WAV declares left and right for stereo and uses a zero channel mask for multichannel audio. mpv may infer positions from the channel count, and both 7.1 and 5.1.2 have eight channels. The native decoder supplies the mapping above. Filters, mixing and device negotiation can still reorder or reduce the channels. Check mpv's audio output (AO) and your device settings.

<a name="help"></a>

## Troubleshooting

| Symptom | What to check |
|---|---|
| No external track | Look for `joc_mpv loaded` in `joc_decoder.log`. Check script autoloading, the active config directory and all seven DLLs. `--no-config` skips the normal configuration. |
| The plugin loads but the original audio plays | Inspect `probe:`, `start:` and the FFmpeg diagnostics. Check the source track, model, duration and loopback access. A failed container probe leaves playback to mpv. |
| FFmpeg reports an unknown option or filter | Run `ffmpeg -hide_banner -h decoder=eac3` and check for `drc_scale` and `target_level`. Ordinary audio takeover also needs an FFmpeg build with `libsoxr`. |
| Unknown `ad-joc-*` options | Check which player you launched. Stock mpv takes the plugin configuration. |
| Wrong language after switching tracks | The plugin uses a fixed source. Select the original audio or use the native player and set `aid`. |
| The first moments after a seek sound different | A seek resets renderer state. The native decoder has limited audio history before the target. Compare runs starting at the same point. |

<a name="build"></a>

## Build from source

On Windows x64, install Git, Visual Studio 2022 with Desktop development with C++, a Windows SDK, CMake 3.21+ and a dedicated Python 3.11+ environment (CI uses 3.12). The first build needs network access. Activate the environment and run either command from the repository root.

```powershell
.\tools\build.ps1
.\fork\tools\build_fork.ps1
```

The first command produces `build/windows/artifacts/cplugin/`. The second builds both integrations, stages the player in `build/windows/artifacts/player/` and compares PCM after regular E-AC-3 fallback. Both scripts accept `-Python` to select the interpreter.

The [dependency lock](deps.lock.json) records [mpv v0.42.0](https://github.com/mpv-player/mpv/releases/tag/v0.42.0), [Dekophony v2.0.0](https://github.com/TheM14/Dekophony/tree/v2.0.0), mpv-android and other dependencies separately. Each artifact has a `build-info.json` with source revisions and file digests. See [patching, development and PCM comparisons](fork/README.en.md#development-and-builds), [Android builds](fork/docs/android.en.md#build-on-linux) and the [Dekophony streaming API](https://github.com/TheM14/Dekophony/blob/v2.0.0/include/dekophony_stream.h).

## Licensing

The integration code, scripts and documentation use the [MIT license](LICENSE). mpv, Dekophony, FFmpeg and other bundled components have their own terms. See [third-party notices](THIRD_PARTY_NOTICES.md).
