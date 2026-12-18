# 在 Android 上试用 mpv-joc

[English](android.en.md) · [项目首页](../../README.md) · [原生解码器](../README.md) · [配置示例](../mpv.conf.example) · [本地构建](#在-linux-上构建)

**实验性支持。** 使用 [mpv-android](https://github.com/mpv-android/mpv-android/tree/ebf1b3f0cbe9d6154a43cf6ec1ad6fc32a1b2d47) 的界面，`ad_joc` 编入 `libmpv.so`。CI 已完成 arm64 交叉编译、JNI 链接、调试 APK 打包和签名校验。尚未在 Android 设备上验证安装、实时渲染性能、音画同步或声道输出。

## 选择安装包

在 [Android 构建](https://github.com/TheM14/mpv-joc/actions/workflows/build-android.yml) 中打开成功的运行，从 **Artifacts** 下载所需文件。

| 产物 | 用途 |
|---|---|
| `mpv-joc-android-apk-debug` | 解压后安装 `allstorage` 调试 APK。需要 Android 11（API 30）或更高版本和 `arm64-v8a`。文件名中的 `universal` 表示合并此次构建的 ABI，本次只编译 arm64。 |
| `mpv-ad-joc-android-arm64-v8a` | 供开发者检查或集成的完整原生库集合。原生代码以 API 23 为目标，应用的最低版本由上行的 APK 决定。 |

`allstorage` 变体声明了[所有文件访问权限](https://developer.android.com/training/data-storage/manage-all-files)。请在测试环境中按需授权。应用使用上游包名 `is.xyz.mpv` 和 [Gradle 调试签名](https://developer.android.com/studio/publish/app-signing)。不同构建的证书可能不同，已有的 mpv-android 也可能与该包冲突。遇到签名冲突时请先保留现有配置和应用数据，改用独立测试设备。

## 首次播放

1. 打开应用的 **设置 → 高级 → 编辑 mpv.conf**，写入下面三行，保存后重新启动应用。
2. 打开本地已知包含 E-AC-3 JOC 的电影或音频，使用播放器的音轨菜单选择目标语言。首次测试用 2.0 扬声器，无需模型或独立的 FFmpeg 程序。

```ini
ad=joc
ad-joc-binaural=no
ad-joc-layout=2.0
```

使用耳机时，将上面的配置替换为下方内容。请把模型路径改成应用可直接读取的实际文件路径。模型由用户提供。无法读取时检查存储权限和路径，留意回退到扬声器布局的警告。

```ini
ad=joc
ad-joc-binaural=yes
ad-joc-hrtf=/sdcard/Download/binaural.personalized_headphone
```

## 确认解码路径

在已授权调试的设备上可使用 [ADB 日志](https://developer.android.com/tools/logcat)观察启动和切轨。必要时在 `mpv.conf` 临时加入 `msg-level=ad=v`。日志可能含文件名和路径，分享前请检查。

```sh
adb logcat mpv:V "*:S"
```

在所选 E-AC-3 轨道的日志中查找 `Opening decoder joc`、`renderer:` 和持续增加的 `samples_out`。若随后出现 `carries no JOC metadata`，则使用了常规解码。`no usable HRTF found` 表示没有找到可识别的模型。更多说明见[原生解码器](../README.md)。

<a name="build"></a>

## 在 Linux 上构建

按 [CI 的环境准备步骤](../../.github/workflows/build-android.yml) 安装宿主工具、JDK 17 和锁定版本的 Meson。使用 Python 3.12 虚拟环境，将 `ANDROID_HOME` 指向已接受所需许可且包含 `cmdline-tools/latest/bin/sdkmanager` 的 SDK。请从新的工作目录开始，脚本会在仓库内创建 `build/arm64/`。在仓库根目录依次执行。

```sh
bash fork/tools/android.sh prepare
bash fork/tools/android.sh dependencies
bash fork/tools/android.sh build
```

- `prepare` 校验[锁定的源码](../../deps.lock.json)，在构建副本中应用补丁，并准备 SDK 36、Build Tools 36.0.0 和 NDK r30。`dependencies` 获取并构建原生依赖。CI 只缓存安装 mpv 与 Dekophony 之前的依赖目录。
- `build` 构建 Dekophony、libmpv 和 JNI，执行 `assembleAllstorageDebug` 与 `apksigner verify`。无需发布密钥。
- [原生库检查](../../tools/check_android.py)在打包前和 APK 内各执行一次，核对 AArch64 架构、17 个库及其依赖关系。包括 `libplayer.so`、`libmpv.so`、七个 FFmpeg 库、七个 Dekophony 库和 `libc++_shared.so`。
- 输出位于 `build/arm64/artifacts/native/` 和 `build/arm64/artifacts/apk/`，两处分别包含 `build-info.json`。分发前请阅读[第三方声明](../../THIRD_PARTY_NOTICES.md)。
