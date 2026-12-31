# mpv-joc

[简体中文](README.md) · [Get started](#installation-and-first-playback) · [Verify JOC](#verify-joc-playback-and-select-a-track) · [Settings](#settings) · [Channels](#speaker-layouts-and-channel-order) · [Troubleshooting](#troubleshooting) · [Build](#build-from-source) · [Changelog](CHANGELOG.en.md)

**mpv-joc** plays **E-AC-3 JOC**, **AC-4 A-JOC** and **AC-4 IMS (Immersive Stereo)** in mpv. All three support binaural rendering. E-AC-3 JOC and A-JOC also support speaker layouts up to 9.1.6.

[Dekophony 2.3.0](https://github.com/TheM14/Dekophony/tree/v2.3.0) decodes E-AC-3 natively, reconstructs audio objects from JOC data and spatial metadata, and renders 48 kHz PCM. mpv handles A/V sync, filtering and device output. E-AC-3 tracks without JOC stay with mpv’s regular decoder.

Both integrations play local `.ac4` streams and M4A, MP4 or MOV files with a single unencrypted AC-4 track. The native player also streams A-JOC tracks in these containers over HTTP or HTTPS.

- **A-JOC** uses [Dekophony AC-4 Decoder v1.0.2](https://github.com/TheM14/Dekophony-AC-4-Decoder/tree/v1.0.2) and the existing speaker layout, Rosella headphone model, Dialnorm, gain and 24-bit quantization settings. Local files are indexed in the background during playback. The first jump beyond the indexed range may take a few extra seconds.
- **IMS** uses [AC-4-IMS-Deko v0.1.0](https://github.com/TheM14/AC-4-IMS-Deko/tree/v0.1.0) for two-channel output at 48 kHz. It shares the headphone model, gain and 24-bit quantization settings. Speaker mode plays the stereo core. Speaker layouts and Dialnorm have no effect on IMS.

## Integration options

| Method | Platforms | Playback |
|:---|:---|:---|
| [`cplugin`](#use-your-existing-mpv) | Windows&nbsp;x64 | Adds rendered audio as an external track in mpv. |
| [`ad_joc`](#use-mpv-with-the-built-in-decoder) | Windows&nbsp;x64, [Android&nbsp;arm64](fork/docs/android.en.md) | Decodes the selected track with its timestamps. |

Both integrations have been tested on Windows with 5.1 and 7.1 beds. Android support is experimental. The debug APK builds and passes signature verification. Playback on a device remains untested.

The project renders JOC locally. It does not provide Atmos bitstream passthrough, TrueHD Atmos object decoding or master file export.

<a name="start"></a>

## Installation and first playback

**Enable one integration per player.** Open a successful [Windows build](https://github.com/TheM14/mpv-joc/actions/workflows/build.yml) and download the appropriate test package under **Artifacts**, or [build from source](#build-from-source).

Start with a local file known to contain JOC. The examples use **2.0 speakers** so you can try playback without a headphone model. Run PowerShell commands in the directory containing `mpv.exe` and replace `movie.mkv` with your file.

<a name="plugin"></a>

### Use your existing mpv

1. Use 64-bit mpv with `cplugins` support. JOC playback works without `ffmpeg.exe`.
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

Extract **`mpv-ad-joc-windows`** into its own directory. Keep `mpv.exe`, `mpv.com`, `libmpv-2.dll`, `mpv_joc_eac3.dll` and all companion DLLs together. Try it with your existing configuration disabled.

```powershell
.\mpv.com --no-config --ad=joc `
    --ad-joc-binaural=no `
    --ad-joc-layout=2.0 `
    --log-file=mpv-joc.log .\movie.mkv
```

To keep these settings, save the following in `portable_config\mpv.conf` next to this player. `mpv.com` is the console launcher. A separate configuration keeps the native decoder options out of stock mpv. [Example configuration](fork/mpv.conf.example) · [Native decoder guide](fork/README.en.md)

```ini
ad=joc
ad-joc-binaural=no
ad-joc-layout=2.0
```

**For A-JOC in Feishin or another frontend**, select the native `mpv.exe` and have the media server send the original track. If the frontend passes `--no-config`, add `--include=C:\Tools\mpv-joc\mpv.conf` to its arguments, substituting your own configuration path. mpv caches the stream. Seeking outside the cache requires HTTP byte-range support on the server.

<a name="check"></a>

## Verify JOC playback and select a track

Try a raw `.eac3` or `.ec3` stream, or an E-AC-3 JOC track in MP4 / MOV (including `.m4a`) or Matroska (`.mkv`, `.mka`). The extension, an Atmos label or the `eac3` codec name alone cannot confirm JOC.

- **Plugin** — The plugin checks the first E-AC-3 track it finds. In mpv's track list, look for a selected external track such as `JOC 2.0` or `JOC binaural`. In `joc_decoder.log`, look for `is a JOC stream` or `carries JOC in audio track` followed by `attach:`. Ordinary PCM takeover also uses a `JOC` track title, so check the `probe:` line to identify the source. The plugin reads local files and serves the rendered PCM to mpv over `127.0.0.1`.
- **Native player** — Use mpv’s audio track menu or an option such as `--aid=2` to select the original track. In the log produced by `--log-file=mpv-joc.log`, look for `bed: native E-AC-3` to confirm native decoding and `renderer:` to check the output mode. A message saying `carries no JOC metadata` means mpv switched to its regular decoder.

For example, a movie might have Mandarin AAC followed by English E-AC-3. The second track may appear as `audio track 1` in the plugin's zero-based log and as `--aid=2` in mpv. Switching to an original track lets you hear it directly. The plugin keeps its original source selection. Use the native player to choose between several E-AC-3 tracks.

For AC-4, look for `AC-4 A-JOC` or `AC-4 IMS` in the log. The plugin opens rendered PCM as the main track for bare A-JOC streams so mpv can report duration and seek. For M4A, MP4 and MOV, it adds an external track and preserves the original video and other tracks. If a file also contains E-AC-3, the plugin checks E-AC-3 first. Use the native player to select AC-4 in that case.

## Listen on headphones

Supply a Rosella `.personalized_headphone` model. It includes the room response. Name the file `binaural.personalized_headphone` and put it in one of the default locations below.

- **Plugin** — The plugin checks the `HRTF` subdirectory beside `joc_mpv.dll` and then the one in its parent directory.
- **Native Windows player** — The decoder checks `HRTF` beside `mpv.exe`, then under the config directory. It repeats this search for the `joc-hrtf` subdirectory.

Replace the first-playback settings with the matching configuration below, save and restart mpv.

**Plugin**

```ini
script-opt=joc-output=binaural
```

**Native player**

```ini
ad=joc
ad-joc-binaural=yes
```

If you keep the model elsewhere, add the corresponding line below and substitute your own path.

- Plugin — `script-opt=joc-hrtf=D:/Audio/HRTF/binaural.personalized_headphone`
- Native player — `ad-joc-hrtf=D:/Audio/HRTF/binaural.personalized_headphone`

Without a default headphone model, IMS plays in stereo and A-JOC uses the speaker layout. For E-AC-3 JOC, the plugin keeps the original track playing and the native decoder warns and switches to speakers. Check the plugin log or look for `renderer: binaural`, `AC-4 A-JOC: binaural` or `AC-4 IMS: binaural` in the native player log.

<a name="options"></a>

## Settings

In `mpv.conf`, use one `script-opt=joc-key=value` line per plugin option. For the native decoder, use `ad=joc` and `ad-joc-key=value`. Adding individual `script-opt` entries preserves options for other scripts. On the command line, prefix each option with `--`. The table gives the built-in defaults.

| Plugin | Native player | Default and effect |
|:---|:---|:---|
| `joc-output` | `ad-joc-binaural` | `binaural` / `yes`. Use `speaker` / `no` for speakers. |
| `joc-layout` | `ad-joc-layout` | `7.1`. Selects a [speaker layout](#speaker-layouts-and-channel-order). |
| `joc-hrtf` | `ad-joc-hrtf` | Empty for auto-detection, or a full model path. |
| `joc-ims-bands` | `ad-joc-ims-bands` | QMF subbands for IMS, from 1 to 64. Defaults to `64`. |
| `joc-mode` | `ad-joc-mode` | Binaural distance. `mid` (default), `near` or `far`. A-JOC objects use this distance until the track specifies a mode. |
| `joc-force-ajoc-mode` | `ad-joc-force-ajoc-mode` | Defaults to `no` to follow each object's binaural mode. Set to `yes` to keep all A-JOC objects at the selected distance. |
| `joc-rosella-filterbank` | `ad-joc-rosella-filterbank` | `public` (`1`, default) or `captured` (`2`). |
| `joc-dialnorm` | `ad-joc-dialnorm` | `no`. Targets −31 dBFS for dialogue when enabled. |
| `joc-gain-db` | `ad-joc-gain-db` | `0` dB. Native range is −60 to +12 dB. |
| `joc-int24` | `ad-joc-int24` | `no`. Enables 24-bit quantization. |
| `joc-pcm` | `ad-joc-pcm` | `no`. Enables [ordinary audio takeover](#ordinary-audio-takeover). |

**Forcing the A-JOC binaural distance** applies the selected mode even to objects marked `Off`. Object positions, motion and gain still follow the track. This setting affects only A-JOC binaural output.

**Dolby Dialnorm** uses the dialogue level in the bitstream to adjust the E-AC-3 JOC bed or A-JOC object levels before rendering. For example, a track tagged at −20 dBFS plays about 11 dB quieter. Set `script-opt=joc-dialnorm=yes` for the plugin or `ad-joc-dialnorm=yes` for the native decoder. Dynamic range compression stays off. Ordinary PCM takeover is unaffected.

Both integrations default to float32 output. With 24-bit quantization enabled, the plugin delivers 24-bit integer PCM. The native decoder passes the quantized samples to mpv as float32.

<details>
<summary>Plugin-only options, including FFmpeg, WASAPI and logging</summary>

| Plugin key | Default | Effect |
|:---|:---|:---|
| `joc-enabled` | `yes` | Set to `no` to skip probing and track attachment. |
| `joc-ffmpeg` | `ffmpeg` | Executable name or full path for ordinary PCM takeover only. |
| `joc-core` | Empty | Path to `dekophony_core.dll`. Searches the plugin folder, then its parent. |
| `joc-wasapi` | `auto` | `yes` requests WASAPI. `auto` and `no` keep mpv's output choice. |
| `joc-exclusive` | `no` | `yes` requests `audio-exclusive=yes` on a compatible device. |
| `joc-mute-until-ready` | `yes` | Mute during probing, then restore the previous mute state. |
| `joc-tail` | `5` | Binaural tail limit in seconds. `0` disables it. The track length stays fixed. |
| `joc-object-delay` | `1473` | Object delay in samples. The native decoder always uses 1473. |
| `joc-threads` | `0` | JOC reconstruction supports up to 15 threads. `0` selects one. |
| `joc-chunk` | `2` | Target duration per loopback write, 0.25 to 10 seconds, with a byte cap. |
| `joc-attach` | `yes` | `no` serves the WAV for capture without adding a track. |
| `joc-verbose` | `no` | Log HTTP requests and seeks. |
| `joc-log` | Empty | Full path to the log file. |

If `joc-log` is empty, the plugin writes `joc_decoder.log` to the explicit `config-dir` or, if unset, to the parent of the plugin directory.

</details>

<a name="pcm"></a>

## Ordinary audio takeover

Leave this off for JOC alone. When enabled, FFmpeg decodes ordinary audio and Dekophony renders 2.0, 5.1 and 7.1 inputs as fixed sound sources. TrueHD contributes only its decoded channels. Atmos object metadata in TrueHD is unavailable. E-AC-3 still follows JOC detection and fallback.

- **Plugin** — Supports [candidate files](src/cplugin_main.cpp) such as WAV, FLAC, MP3, AAC, Opus, AC-3, DTS and TrueHD, as well as supported containers with no detected E-AC-3 track. Install [FFmpeg](https://ffmpeg.org/download.html) with `libsoxr` and set `joc-ffmpeg` if needed. The plugin decodes the entire **first audio track** (`0:a:0`) to a temporary 48 kHz float32 WAV before playback. Only 2, 6 or 8 decoded channels work. Eight channels take about 88 MiB per minute. Startup can take time. This path always needs a binaural model, even with speaker output selected.
- **Native player** — Uses the bundled libavcodec and libswresample to stream the selected track for [registered codecs](fork/files/audio/decode/ad_joc.c). Both binaural and speaker output work. Channel counts other than 2, 6 or 8 are converted to stereo first.

<a name="channels"></a>

## Speaker layouts and channel order

Both integrations read speaker positions from [Dekophony’s speaker renderer](https://github.com/TheM14/Dekophony/blob/v2.3.0/module/dolby_equal_power_speaker_renderer/README.en.md). The table uses mpv speaker names in renderer order. For 7.1, channels 5 and 6 are the rear surrounds and channels 7 and 8 are the side surrounds.

| Layout | Channels | Dekophony output order |
|---|---|---|
| 2.0 | 2 | `FL FR` |
| 3.1 | 4 | `FL FR FC LFE` |
| 4.0 | 4 | `FL FR BL BR` |
| 5.1 | 6 | `FL FR FC LFE SL SR` |
| 6.0 | 6 | `FL FR SL SR BL BR` |
| 7.1 | 8 | `FL FR FC LFE BL BR SL SR` |
| 5.1.2 | 8 | `FL FR FC LFE SL SR TSL TSR` |
| 5.1.4 | 10 | `FL FR FC LFE SL SR TFL TFR TBL TBR` |
| 7.1.2 | 10 | `FL FR FC LFE BL BR SL SR TSL TSR` |
| 7.1.4 | 12 | `FL FR FC LFE BL BR SL SR TFL TFR TBL TBR` |
| 9.1.4 | 14 | `FL FR FC LFE BL BR SL SR TFL TFR TBL TBR WL WR` |
| 9.1.6 | 16 | `FL FR FC LFE BL BR SL SR TFL TFR TBL TBR TSL TSR WL WR` |

`FL/FR` are front left/right, `FC` is the center and `LFE` carries low-frequency effects. `SL/SR` are side surrounds, `BL/BR` are rear surrounds and `WL/WR` are front wides. `TF`, `TS` and `TB` denote the front, middle and rear overhead pairs.

The native decoder labels each channel in the order shown above. When attaching a track, the plugin places PCM in channel mask order, which changes the interleaving for 6.0 and 9.1.6. Layouts with top middle or front wide channels use raw PCM with a 64-bit channel mask through mpv’s libavformat demuxer. Other layouts use WAV. Filters and device negotiation can change the layout, so check mpv’s audio output (AO).

WAV captures with `joc-attach=no` retain the order above. The mask is zero if WAV cannot represent that order or those speaker positions.

<a name="help"></a>

## Troubleshooting

| Symptom | What to check |
|---|---|
| No external track | Look for `joc_mpv loaded` in `joc_decoder.log`. Check script autoloading, the active config directory and all seven DLLs. `--no-config` skips the normal configuration. |
| The plugin loads but the original audio plays | Inspect `probe:` and `start:` in the log. Check the source track, model, duration and loopback access. A failed container probe leaves playback to mpv. |
| Ordinary PCM takeover fails in the plugin | Check `joc-ffmpeg` and the headphone model. Run `ffmpeg -buildconf` and look for `--enable-libsoxr`. |
| Unknown `ad-joc-*` options | Check which player you launched. Stock mpv takes the plugin configuration. |
| Wrong language after switching tracks | The plugin uses a fixed source. Select the original audio or use the native player and set `aid`. |
| Audio differs briefly after seeking | Local A-JOC restores decoder state from the index. Network A-JOC starts decoding earlier packets for pre-roll. E-AC-3 JOC pre-roll depends on the demuxer. Compare runs from the same starting point. |

<a name="build"></a>

## Build from source

On Windows x64, install Git, Visual Studio 2022 with Desktop development with C++, a Windows SDK, CMake 3.21+ and a dedicated Python 3.11+ environment (CI uses 3.12). The first build needs network access. Activate the environment and run either command from the repository root.

```powershell
.\tools\build.ps1
.\fork\tools\build_fork.ps1
```

The first command produces `build/windows/artifacts/cplugin/`. The second builds both integrations, stages the player in `build/windows/artifacts/player/` and compares PCM after regular E-AC-3 fallback. Both scripts accept `-Python` to select the interpreter.

The [dependency lock](deps.lock.json) records [mpv v0.42.0](https://github.com/mpv-player/mpv/releases/tag/v0.42.0), [Dekophony v2.3.0](https://github.com/TheM14/Dekophony/tree/v2.3.0), mpv-android and other dependencies separately. Each artifact has a `build-info.json` with source revisions and file digests. See [patching, development and PCM comparisons](fork/README.en.md#development-and-builds), [Android builds](fork/docs/android.en.md#build-on-linux) and the [Dekophony streaming API](https://github.com/TheM14/Dekophony/blob/v2.3.0/include/dekophony_stream.h).

Default builds include A-JOC. To run the upstream decoder tests in a separate build directory, use the following commands. `JOC_ENABLE_IMS=OFF` disables only IMS.

```powershell
cmake -S . -B build/ajoc -G "Visual Studio 17 2022" -A x64 -DJOC_BUILD_AJOC_TESTS=ON
cmake --build build/ajoc --config Release --parallel 4
ctest --test-dir build/ajoc -C Release --output-on-failure
```

## Licensing

The integration code, scripts and documentation use the [MIT license](LICENSE). mpv, Dekophony, FFmpeg and other bundled components have their own terms. See [third-party notices](THIRD_PARTY_NOTICES.md).
