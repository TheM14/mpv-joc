# 在 Android 上试用 mpv-joc

[English](android.en.md) · [项目首页](../../README.md) · [原生解码器](../README.md) · [配置示例](../mpv.conf.example) · [本地构建](#在-linux-上构建)

**实验性支持。** 使用 [mpv-android](https://github.com/mpv-android/mpv-android/tree/ebf1b3f0cbe9d6154a43cf6ec1ad6fc32a1b2d47) 的界面，`ad_joc` 编入 `libmpv.so`，通过 `libmpv_joc_eac3.so` 调用 Dekophony 原生解码器。CI 负责 arm64 交叉编译、JNI 链接、APK 打包和签名校验。

## 选择安装包

日常安装请打开[签名构建](https://github.com/TheM14/mpv-joc/actions/workflows/build-android.yml)，在成功运行的 **Artifacts** 中下载 `mpv-joc-android-apk`。推送到 `main` 时自动构建，也可以手动运行。

需要调试时，请在 [Debug 工作流](https://github.com/TheM14/mpv-joc/actions/workflows/build-android-debug.yml)中点击 **Run workflow**。该工作流只接受手动触发，不使用仓库的签名密钥。

| 产物 | 用途 |
|:---|:---|
| `mpv-joc-android-apk` | 固定签名的 `allstorage` Release APK，供安装和更新。 |
| `mpv-joc-android-apk-debug` | 使用 Gradle 调试签名的 `allstorage` APK。 |
| `mpv-ad-joc-android-arm64-v8a` | 完整的原生库，供开发者检查或集成。 |

安装 APK 需要 **Android 11（API 30）或更高版本**和 **`arm64-v8a`** 设备。文件名中的 `universal` 只涵盖本次构建的架构，目前仅有 arm64。原生库的目标为 API 23。

`allstorage` 变体声明了[所有文件访问权限](https://developer.android.com/training/data-storage/manage-all-files)，请按需授权。两种 APK 均使用上游包名 `is.xyz.mpv`。Android 要求更新包的[签名](https://developer.android.com/studio/publish/app-signing)与已安装版本兼容。Debug 与 Release 的证书通常不同，不同次 Debug 构建的证书也可能不同。若安装时提示签名冲突，请先备份配置和应用数据。

## 首次播放

**AC-4 A-JOC 和 IMS** 支持 `.ac4` 裸流及 M4A、MP4、MOV 文件。可以使用旧版选择器、目录树或文件管理器打开。若应用只取得 `content://` 地址，mpv 会使用已授权的输入流逐包解码。能否跳转取决于文档提供方。耳机模型仍需指定应用可直接读取的文件路径。

A-JOC 使用下方的扬声器或耳机设置。直接读取本地文件时，A-JOC 在播放后自动建立后台索引。IMS 支持立体声与双耳输出。设置 `ad-joc-dialnorm=yes` 可为 A-JOC 和 IMS 开启对白响度调整，目标为 −31 dBFS。查看日志中的 `AC-4 A-JOC:` 或 `AC-4 IMS:` 确认渲染方式。IMS 默认使用 64 个子带，可在 `mpv.conf` 中设置 `ad-joc-ims-bands=48`。

1. 打开应用的 **设置 → 高级 → 编辑 mpv.conf**，写入下面三行，保存后重新启动应用。
2. 打开本地已知包含 E-AC-3 JOC 的电影或音频，使用播放器的音轨菜单选择目标语言。首次测试用 2.0 扬声器，无需模型或独立的 FFmpeg 程序。

```ini
ad=joc
ad-joc-binaural=no
ad-joc-layout=2.0
```

使用耳机时，改用以下配置。将 `MODEL_FILE` 换成自备的 Rosella 模型文件名，例如 `binaural.personalized_headphone`。如果模型保存在其他目录，请一并修改路径。

```ini
ad=joc
ad-joc-binaural=yes
ad-joc-hrtf=/sdcard/Download/MODEL_FILE
```

应用需要能直接读取模型文件。若日志提示回退到扬声器布局，请检查文件路径和存储权限。

A-JOC 默认跟随音轨中每个对象的双耳模式。要固定为近距离，在耳机配置中另加两行 `ad-joc-mode=near` 和 `ad-joc-force-ajoc-mode=yes`。

## 确认解码路径

在已授权调试的设备上可使用 [ADB 日志](https://developer.android.com/tools/logcat)观察启动和切轨。必要时在 `mpv.conf` 临时加入 `msg-level=ad=v`。日志可能含文件名和路径，分享前请检查。

```sh
adb logcat mpv:V "*:S"
```

在所选 E-AC-3 轨道的日志中查找 `Opening decoder joc`、`renderer:` 和持续增加的 `samples_out`。若随后出现 `carries no JOC metadata`，则使用了常规解码。`no usable HRTF found` 表示没有找到可识别的模型。更多说明见[原生解码器](../README.md)。

<a name="build"></a>

## 在 Linux 上构建

按 [CI 的环境准备步骤](../../.github/actions/android-build/action.yml) 安装宿主工具、JDK 17 和锁定版本的 Meson。使用 Python 3.12 虚拟环境，将 `ANDROID_HOME` 指向已接受所需许可且包含 `cmdline-tools/latest/bin/sdkmanager` 的 SDK。请从新的工作目录开始，脚本会在仓库内创建 `build/arm64/`。在仓库根目录依次执行。

```sh
bash fork/tools/android.sh prepare
bash fork/tools/android.sh dependencies
bash fork/tools/android.sh build debug
```

- `prepare` 校验[锁定的源码](../../deps.lock.json)，在构建副本中应用补丁，并准备 SDK 36、Build Tools 36.0.0 和 NDK r30。`dependencies` 获取并构建原生依赖。CI 只缓存安装 mpv 与 Dekophony 之前的依赖目录。
- `build debug` 构建 Dekophony、libmpv 和 JNI，再执行 `assembleAllstorageDebug`。省略 `debug` 时本地构建也使用这个变体。
- `build release` 使用 `assembleAllstorageRelease` 生成未签名的 APK。签名工作流随后单独执行 `bash fork/tools/android.sh sign`。两个工作流都使用 `apksigner verify` 校验签名。
- [原生库检查](../../tools/check_android.py)在打包前和 APK 内各执行一次，核对 AArch64 架构、18 个库及其依赖关系。包括 `libplayer.so`、`libmpv.so`、`libmpv_joc_eac3.so`、七个 FFmpeg 库、七个 Dekophony 库和 `libc++_shared.so`。
- 输出位于 `build/arm64/artifacts/native/` 和 `build/arm64/artifacts/apk/`，两处分别包含 `build-info.json`。分发前请阅读[第三方声明](../../THIRD_PARTY_NOTICES.md)。

### 配置固定签名

在仓库的 **Settings → Secrets and variables → Actions** 中设置以下四个 Secrets。更新已有安装包时，沿用原来的密钥和别名。

| 名称 | 内容 |
|:---|:---|
| `ANDROID_KEYSTORE_BASE64` | PKCS#12 密钥库的 Base64 编码 |
| `ANDROID_KEYSTORE_PASSWORD` | 密钥库密码 |
| `ANDROID_KEY_ALIAS` | 签名密钥别名 |
| `ANDROID_KEY_PASSWORD` | 签名密钥密码 |

只有签名步骤接收这四项配置。缺少配置或签名失败时，工作流停止，临时密钥库随步骤结束清理。构建产物仅上传到 Actions。
