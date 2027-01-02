# Try mpv-joc on Android

[简体中文](android.md) · [Project overview](../../README.en.md) · [Native decoder](../README.en.md) · [Example configuration](../mpv.conf.example) · [Local build](#build-on-linux)

**Experimental.** The app uses the [mpv-android](https://github.com/mpv-android/mpv-android/tree/ebf1b3f0cbe9d6154a43cf6ec1ad6fc32a1b2d47) interface with `ad_joc` built into `libmpv.so`. It calls Dekophony’s native decoder through `libmpv_joc_eac3.so`. CI handles arm64 cross-compilation, JNI linking, APK packaging and signature checks.

## Choose a download

For installation and updates, open a successful [signed build](https://github.com/TheM14/mpv-joc/actions/workflows/build-android.yml) and download `mpv-joc-android-apk` from **Artifacts**. The workflow runs on pushes to `main` and on manual dispatch.

For debugging, open the [Debug workflow](https://github.com/TheM14/mpv-joc/actions/workflows/build-android-debug.yml) and select **Run workflow**. It runs only on manual dispatch and has no access to the repository signing key.

| Artifact | Intended use |
|:---|:---|
| `mpv-joc-android-apk` | `allstorage` release APK signed with the repository key for installation and updates. |
| `mpv-joc-android-apk-debug` | `allstorage` APK signed with the Gradle debug key. |
| `mpv-ad-joc-android-arm64-v8a` | Native libraries for inspection or integration. |

The APK requires **Android 11 (API 30) or newer** and an **`arm64-v8a`** device. The `universal` file covers the architectures built in this run, currently arm64 only. The native libraries target API 23.

The `allstorage` variant declares [all files access](https://developer.android.com/training/data-storage/manage-all-files). Grant access as needed. Both APKs use the upstream package name `is.xyz.mpv`. Android requires a compatible [signature](https://developer.android.com/studio/publish/app-signing) for updates. Debug and release certificates typically differ, and debug certificates can change between runs. Back up your configuration and app data before resolving a signature conflict.

## First playback

**AC-4 A-JOC and IMS** support raw `.ac4` streams and M4A, MP4 and MOV files. Use the legacy picker, document tree or a file manager. When the app receives only a `content://` URI, mpv decodes packets from the authorized stream. Seeking depends on the document provider. The headphone profile still needs a directly readable file path.

A-JOC uses the speaker or headphone settings below. Background indexing starts during playback for directly accessible local A-JOC files. IMS supports stereo and binaural playback. Set `ad-joc-dialnorm=yes` to target a dialogue level of −31 dBFS for both A-JOC and IMS. Check `AC-4 A-JOC:` or `AC-4 IMS:` in the log for the rendering mode. IMS defaults to 64 bands. Set `ad-joc-ims-bands=48` in `mpv.conf` to use 48.

1. Open **Settings → Advanced → Edit mpv.conf** in the app. Save the three lines below and restart the app.
2. Open a local movie or song known to contain E-AC-3 JOC and select the desired language in the audio track menu. This test uses 2.0 speakers and needs no model or separate FFmpeg executable.

```ini
ad=joc
ad-joc-binaural=no
ad-joc-layout=2.0
```

For headphones, use the configuration below. Replace `MODEL_FILE` with the name of your Rosella model, such as `binaural.personalized_headphone`. Adjust the directory if you keep the file elsewhere.

```ini
ad=joc
ad-joc-binaural=yes
ad-joc-hrtf=/sdcard/Download/MODEL_FILE
```

The app must be able to read the model file directly. If the decoder warns that it fell back to the speaker layout, check the path and storage permissions.

A-JOC follows each object's binaural mode by default. To keep all objects in near mode, add `ad-joc-mode=near` and `ad-joc-force-ajoc-mode=yes` on separate lines in the headphone configuration.

## Check the decoder

On a device authorized for debugging, use [ADB logcat](https://developer.android.com/tools/logcat) to inspect startup and track changes. Add `msg-level=ad=v` to `mpv.conf` temporarily if necessary. Review logs for private file names and paths before sharing.

```sh
adb logcat mpv:V "*:S"
```

For the selected E-AC-3 track, look for `Opening decoder joc`, `renderer:` and an increasing `samples_out` count. A subsequent `carries no JOC metadata` indicates regular decoding. The warning `no usable HRTF found` means the decoder could not find a recognized model. See the [native decoder guide](../README.en.md).

<a name="build"></a>

## Build on Linux

Follow the [CI setup steps](../../.github/actions/android-build/action.yml) for host tools, JDK 17 and the locked Meson version. Activate a Python 3.12 virtual environment. Set `ANDROID_HOME` to an SDK with the required licenses accepted and `cmdline-tools/latest/bin/sdkmanager` installed. Start with a fresh checkout so the scripts can create `build/arm64/`. Run these commands from the repository root in order.

```sh
bash fork/tools/android.sh prepare
bash fork/tools/android.sh dependencies
bash fork/tools/android.sh build debug
```

- `prepare` verifies the [locked sources](../../deps.lock.json), patches a private build copy and prepares SDK 36, Build Tools 36.0.0 and NDK r30. `dependencies` fetches and builds native dependencies. CI caches the dependency directory before installing mpv or Dekophony.
- `build debug` builds Dekophony, libmpv and JNI, then runs `assembleAllstorageDebug`. This is also the default for a local build without a variant argument.
- `build release` runs `assembleAllstorageRelease` to produce an unsigned APK. The signed workflow then runs `bash fork/tools/android.sh sign` in a separate step. Both workflows check the APK with `apksigner verify`.
- The [native library check](../../tools/check_android.py) runs before packaging and again inside the APK. It checks AArch64 architecture, the expected 18 libraries and their dependencies. These include `libplayer.so`, `libmpv.so`, `libmpv_joc_eac3.so`, seven FFmpeg libraries, seven Dekophony libraries and `libc++_shared.so`.
- Outputs are in `build/arm64/artifacts/native/` and `build/arm64/artifacts/apk/`. Each includes `build-info.json`. Review [third-party notices](../../THIRD_PARTY_NOTICES.md) before redistribution.

### Configure release signing

Set these four repository secrets under **Settings → Secrets and variables → Actions**. Keep the existing key and alias when updating an installed build.

| Name | Value |
|:---|:---|
| `ANDROID_KEYSTORE_BASE64` | Base64-encoded PKCS#12 keystore |
| `ANDROID_KEYSTORE_PASSWORD` | Keystore password |
| `ANDROID_KEY_ALIAS` | Signing key alias |
| `ANDROID_KEY_PASSWORD` | Signing key password |

Only the signing step receives these values. The workflow fails if a secret is missing or signing fails. It removes the temporary keystore when the step ends and uploads build artifacts to Actions only.
