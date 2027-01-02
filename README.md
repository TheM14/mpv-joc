# mpv-joc

[English](README.en.md) · [快速开始](#安装与首次播放) · [验证与选轨](#确认-joc-生效与选择音轨) · [设置](#设置) · [声道顺序](#扬声器布局与声道顺序) · [常见问题](#常见问题) · [构建](#从源码构建) · [更新日志](CHANGELOG.md)

**mpv-joc** 让 mpv 播放 **E-AC-3 JOC**、**AC-4 A-JOC** 和 **AC-4 IMS（Immersive Stereo）**。三种格式均支持双耳渲染。E-AC-3 JOC 和 A-JOC 支持最高 9.1.6 声道的扬声器输出。

[Dekophony 2.3.1](https://github.com/TheM14/Dekophony/tree/v2.3.1) 原生解码 E-AC-3，结合 JOC 数据和空间元数据重建音频对象，渲染为 48 kHz PCM。mpv 负责音画同步、滤镜和设备输出。没有 JOC 元数据的 E-AC-3 音轨由 mpv 常规解码。

两种接入方式都支持本地 `.ac4` 裸流和含单条未加密 AC-4 音轨的 M4A、MP4、MOV 文件。原生版还支持通过 HTTP 或 HTTPS 播放 A-JOC 和 IMS。

- **A-JOC** 使用 [Dekophony AC-4 Decoder v1.0.5](https://github.com/TheM14/Dekophony-AC-4-Decoder/tree/v1.0.5) 解码，沿用扬声器布局、Rosella 耳机模型、Dialnorm、增益和 24 位量化设置。播放本地文件时，解码器在后台建立索引。首次跳到索引尚未覆盖的位置可能需要多等几秒。
- **IMS** 使用 [AC-4-IMS-Deko v0.1.3](https://github.com/TheM14/AC-4-IMS-Deko/tree/v0.1.3) 输出 48 kHz 双声道。沿用耳机模型、Dialnorm、增益和 24 位量化设置。扬声器模式播放立体声，不受扬声器布局影响。

## 接入方式

| 组件 | 支持平台 | 工作方式 |
|:---|:---|:---|
| [`cplugin`](#使用现有-mpv) | Windows&nbsp;x64 | 在现有 mpv 中以外部音轨播放渲染结果。 |
| [`ad_joc`](#使用内置解码器的-mpv) | Windows&nbsp;x64、[Android&nbsp;arm64](fork/docs/android.md) | 内置解码器处理所选音轨，保留原始时间戳。 |

Android 版仍处于实验阶段，安装与设置请参阅 [Android 指南](fork/docs/android.md)。

项目支持在本地渲染 JOC，不提供 Atmos 码流直通、TrueHD Atmos 对象解码或母版导出。

<a name="start"></a>

## 安装与首次播放

**同一播放器只启用一种接入方式。** 从 [Windows 构建](https://github.com/TheM14/mpv-joc/actions/workflows/build.yml) 的成功记录中下载对应的测试包（**Artifacts**），或[从源码构建](#从源码构建)。

先找一段已知包含 JOC 的本地文件，用 **2.0 扬声器**测试。这个配置无需耳机模型。以下命令在 `mpv.exe` 所在目录的 PowerShell 中运行，请将 `movie.mkv` 换成自己的文件。

<a name="plugin"></a>

### 使用现有 mpv

1. 准备支持 `cplugins` 的 64 位 mpv。播放 JOC 无需安装 `ffmpeg.exe`。
2. 将 **`mpv-joc-cplugin-windows-x64`** 解压到 mpv 正在使用的配置目录，保留子目录结构。通常是 `%APPDATA%\mpv`。若 `mpv.exe` 旁已存在 `portable_config`，使用该目录。自定义目录见 [mpv 手册](https://mpv.io/manual/stable/#files-on-windows)。
3. 在该目录的 `mpv.conf` 中加入下方两行，保存后重启 mpv，打开文件。

```ini
script-opt=joc-output=speaker
script-opt=joc-layout=2.0
```

解压后，`scripts` 里只放插件本体。七个 `dekophony_*.dll` 属于同一次构建，升级时一起替换。`mpv.conf` 与耳机模型由你提供。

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

### 使用内置解码器的 mpv

将 **`mpv-ad-joc-windows`** 解压到独立目录，保留 `mpv.exe`、`mpv.com`、`libmpv-2.dll`、`mpv_joc_eac3.dll` 和其他配套 DLL。可先跳过现有配置试播。

```powershell
.\mpv.com --no-config --ad=joc `
    --ad-joc-binaural=no `
    --ad-joc-layout=2.0 `
    --log-file=mpv-joc.log .\movie.mkv
```

确认后，在这个播放器的 `portable_config\mpv.conf` 中保存以下设置，之后直接打开文件即可。`mpv.com` 是命令行入口。使用独立配置可以避免标准 mpv 读取不认识的选项。[完整示例](fork/mpv.conf.example) · [原生解码器说明](fork/README.md)

```ini
ad=joc
ad-joc-binaural=no
ad-joc-layout=2.0
```

**通过 Feishin 等前端播放 A-JOC 或 IMS** 时，选择原生版的 `mpv.exe`，让媒体服务器发送原始音轨。若前端使用 `--no-config`，请在额外参数中指定 `--include=C:\mpv\mpv.conf`，将路径换成自己的配置文件。HTTP 播放由 mpv 缓存数据。在 M4A、MP4 或 MOV 中跳到缓存以外的位置，需要服务器支持按字节范围读取。网络 `.ac4` 裸流仅支持顺序播放。

<a name="check"></a>

## 确认 JOC 生效与选择音轨

建议用 `.eac3`、`.ec3` 裸流，或 MP4 / MOV（含 `.m4a`）、Matroska（`.mkv`、`.mka`）里的 E-AC-3 JOC 音轨。扩展名、Atmos 标记或播放器显示的 `eac3` 都不足以判断该轨是否包含 JOC。

- **插件**检查容器中找到的第一条 E-AC-3 音轨。打开 mpv 音轨列表，确认已选中 `JOC 2.0` 或 `JOC binaural` 等外部音轨。`joc_decoder.log` 中的 `is a JOC stream` 或 `carries JOC in audio track` 表示识别成功，`attach:` 记录挂载结果。普通 PCM 接管也会出现带 `JOC` 前缀的轨名，可从 `probe:` 区分。插件只读取本地文件，通过 `127.0.0.1` 将渲染后的 PCM 交给 mpv。
- **原生版**保留原音轨，用 mpv 音轨菜单或 `--aid=2` 选轨。查看 `--log-file=mpv-joc.log` 生成的日志，`bed: native E-AC-3` 表示 Dekophony 正在解码，`renderer:` 显示输出模式。若出现 `carries no JOC metadata`，说明已回退到 mpv 常规解码。

例如，文件有普通话 AAC 和英语 E-AC-3 两条音轨，后者在插件日志中可能是 `audio track 1`（从 0 开始），在 mpv 中是 `--aid=2`。切换 mpv 音轨可以听原声，但不会更换插件探测的源轨。若有多条 E-AC-3，建议用原生版选轨。

播放 AC-4 时，查看插件或原生版日志中的 `AC-4 A-JOC` 或 `AC-4 IMS`。对于 A-JOC 裸流，插件直接把渲染后的 PCM 作为主音轨，mpv 可据此显示时长和定位。对于 M4A、MP4 和 MOV，插件添加外部音轨，保留原文件中的画面和其他音轨。若文件还含有 E-AC-3，插件优先检查 E-AC-3。此时要选 AC-4，请使用原生版。

## 使用耳机

自备 Rosella `.personalized_headphone` 模型，文件内已包含房间响应。将模型命名为 `binaural.personalized_headphone`，放入以下任一默认位置。

- **插件**依次查找 `joc_mpv.dll` 所在目录和上一级目录下的 `HRTF` 子目录。
- **Windows 原生版**依次查找 `mpv.exe` 所在目录和配置目录下的 `HRTF` 子目录，随后按相同顺序查找 `joc-hrtf` 子目录。

将首次播放的设置替换为对应配置，保存后重启 mpv。

**插件**

```ini
script-opt=joc-output=binaural
```

**原生版**

```ini
ad=joc
ad-joc-binaural=yes
```

若模型保存在其他位置，请在对应配置中另加一行，并将示例路径换成实际路径。

- 插件用 `script-opt=joc-hrtf=D:/Audio/HRTF/binaural.personalized_headphone`
- 原生版用 `ad-joc-hrtf=D:/Audio/HRTF/binaural.personalized_headphone`

找不到默认耳机模型时，IMS 播放立体声，A-JOC 使用扬声器布局。对于 E-AC-3 JOC，插件保留原音轨，原生版警告后改用扬声器布局。可从插件日志或原生版日志中的 `renderer: binaural`、`AC-4 A-JOC: binaural` 或 `AC-4 IMS: binaural` 确认输出模式。

<a name="options"></a>

## 设置

在 `mpv.conf` 中，插件每行使用一个 `script-opt=joc-key=value`，原生版使用 `ad=joc` 和 `ad-joc-key=value`。已有其他脚本时，逐项添加 `script-opt` 可保留原设置。命令行写法在选项前加 `--`。下表列出程序默认值。

| 插件 | 原生版 | 默认值与用途 |
|:---|:---|:---|
| `joc-output` | `ad-joc-binaural` | 默认 `binaural` / `yes`。扬声器用 `speaker` / `no`。 |
| `joc-layout` | `ad-joc-layout` | `7.1`，选择[扬声器布局](#扬声器布局与声道顺序)。 |
| `joc-hrtf` | `ad-joc-hrtf` | 留空自动查找，或指定模型文件的完整路径。 |
| `joc-ims-bands` | `ad-joc-ims-bands` | IMS 的 QMF 子带数，范围 1 至 64，默认 `64`。 |
| `joc-mode` | `ad-joc-mode` | 双耳距离默认 `mid`，另有 `near` 和 `far`。A-JOC 对象未指定模式时使用此设置。 |
| `joc-force-ajoc-mode` | `ad-joc-force-ajoc-mode` | 默认 `no`，跟随音轨中每个对象的双耳模式。设为 `yes` 后，所有 A-JOC 对象固定使用所选距离。 |
| `joc-rosella-filterbank` | `ad-joc-rosella-filterbank` | 默认 `public`（`1`），另有 `captured`（`2`）。 |
| `joc-dialnorm` | `ad-joc-dialnorm` | `no`，开启后对白目标电平为 −31 dBFS。 |
| `joc-gain-db` | `ad-joc-gain-db` | `0` dB，负值衰减。原生版范围 −60 至 +12 dB。 |
| `joc-int24` | `ad-joc-int24` | `no`，开启后按 24 位量化。 |
| `joc-pcm` | `ad-joc-pcm` | `no`，控制[普通音频接管](#普通音频接管)。 |

**固定 A-JOC 双耳距离**时，音轨中标为 `Off` 的对象也会使用所选距离。对象的位置、运动和增益仍随音轨变化。这个开关只影响 A-JOC 双耳输出。

**Dolby Dialnorm** 根据码流标注的对白响度，在渲染前调整 E-AC-3 JOC 的基础音频、A-JOC 的对象电平或 IMS 的立体声信号。例如，标注为 −20 dBFS 的音轨会整体降低约 11 dB。插件用 `script-opt=joc-dialnorm=yes`，原生版用 `ad-joc-dialnorm=yes`。开启后动态范围压缩仍保持关闭，普通 PCM 接管不受影响。

默认输出 float32。开启 24 位量化后，插件交付 24 位整数 PCM，原生版将量化后的样本以 float32 交给 mpv。

<details>
<summary>插件专用选项，包括 FFmpeg、WASAPI 和日志</summary>

| 插件键 | 默认值 | 作用 |
|:---|:---|:---|
| `joc-enabled` | `yes` | 设为 `no` 停止探测和挂轨。 |
| `joc-ffmpeg` | `ffmpeg` | 仅供普通音频接管使用。可填程序名或完整路径。 |
| `joc-core` | 留空 | `dekophony_core.dll` 路径。默认依次查找插件目录和上一级目录。 |
| `joc-wasapi` | `auto` | `yes` 请求 WASAPI，`auto` 和 `no` 沿用 mpv 的选择。 |
| `joc-exclusive` | `no` | `yes` 请求 `audio-exclusive=yes`，需要设备支持。 |
| `joc-mute-until-ready` | `yes` | 探测候选文件时暂时静音，完成后恢复原静音状态。 |
| `joc-tail` | `5` | 双耳尾音上限（秒）。`0` 关闭尾音。尾音不延长节目时长。 |
| `joc-object-delay` | `1473` | 对象延迟补偿，单位为采样点。原生版固定传入 1473。 |
| `joc-threads` | `0` | JOC 重建线程数。`0` 表示单线程，最多 15 个。 |
| `joc-chunk` | `2` | 回环连接单次写入的目标时长（0.25 至 10 秒），另有字节上限。 |
| `joc-attach` | `yes` | `no` 仅提供本地 WAV 供抓取，不添加音轨。 |
| `joc-verbose` | `no` | 记录 HTTP 请求和跳转。 |
| `joc-log` | 留空 | 指定日志文件的完整路径。 |

未设置 `joc-log` 时，日志文件名为 `joc_decoder.log`。如果显式设置了 `config-dir`，日志保存在该目录中，否则保存在插件目录的上一级。

</details>

<a name="pcm"></a>

## 普通音频接管

只听 JOC 时保持关闭。开启后，FFmpeg 解码普通音频，Dekophony 将 2.0、5.1、7.1 输入按固定声源渲染。即使输入是 TrueHD，也只处理解码后的声道，无法还原其中的 Atmos 对象。E-AC-3 仍按 JOC 元数据决定是否接管。

- **插件**支持 WAV、FLAC、MP3、AAC、Opus、AC-3、DTS、TrueHD 等[文件](src/cplugin_main.cpp)及未检测到 E-AC-3 音轨的受支持容器。需另装带 `libsoxr` 的 [FFmpeg](https://ffmpeg.org/download.html)，可用 `joc-ffmpeg` 指定路径。插件先将**第一条音轨**（`0:a:0`）整轨解码为 48 kHz float32 临时 WAV，要求解码后为 2、6 或 8 声道。八声道每分钟约占 88 MiB。启动可能较慢，即使选了扬声器也会使用双耳模型。
- **原生版**使用随包的 libavcodec 和 libswresample，按当前选轨边解码边渲染[已注册的编码](fork/files/audio/decode/ad_joc.c)。双耳和扬声器均可用。2、6、8 声道以外的输入先转换为立体声。

<a name="channels"></a>

## 扬声器布局与声道顺序

两种接入方式都从 [Dekophony 的扬声器渲染器](https://github.com/TheM14/Dekophony/blob/v2.3.1/module/dolby_equal_power_speaker_renderer/README.md#输出与声道顺序)读取各声道的位置。下表按渲染器的输出顺序列出 mpv 声道名。以 7.1 为例，第 5、6 路是后环绕，第 7、8 路是侧环绕。

| 布局 | 声道数 | Dekophony 输出顺序 |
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

`FL/FR` 为前左/右，`FC` 为中置，`LFE` 为低频效果，`SL/SR` 为侧环绕，`BL/BR` 为后环绕，`WL/WR` 为前宽。顶前、顶中、顶后分别用 `TF`、`TS`、`TB` 表示。

原生版直接按上表标记声道。插件自动挂轨时按声道掩码排列 PCM，6.0 和 9.1.6 会相应调整交错顺序。含顶中或前宽声道的布局通过 mpv 的 libavformat 读取裸 PCM，并指定 64 位声道掩码。其余布局使用 WAV。滤镜和设备协商仍可能改变声道配置，请核对 mpv 的音频输出（AO）。

使用 `joc-attach=no` 抓取 WAV 时，PCM 保留上表顺序。若 WAV 掩码无法表达该顺序或位置，掩码为 0。

<a name="help"></a>

## 常见问题

| 现象 | 排查方法 |
|---|---|
| 找不到外部轨 | 查看 `joc_decoder.log` 是否有 `joc_mpv loaded`。检查是否禁用了脚本自动加载、配置目录是否正确、七个 DLL 是否齐全。`--no-config` 会跳过常规配置。 |
| 插件已加载，仍播放原音轨 | 查看日志中的 `probe:` 和 `start:`，检查源轨、模型、时长和本机回环访问。容器探测失败时，mpv 继续播放原音轨。 |
| 插件无法接管普通音频 | 检查 `joc-ffmpeg` 路径和双耳模型。运行 `ffmpeg -buildconf`，确认包含 `--enable-libsoxr`。 |
| 未知的 `ad-joc-*` 选项 | 确认启动的是原生播放器。标准 mpv 使用插件配置。 |
| 切换音轨后语言不对 | 插件的外部轨来自固定的源轨。切到原音轨，或改用原生版并指定 `aid`。 |
| 跳转后开头与连续播放略有差异 | 本地 A-JOC 从索引恢复解码状态。通过网络或 Android 文档 URI 播放 AC-4 时，解码器从较早的音频包开始预卷。E-AC-3 JOC 可用的预卷取决于 mpv 的解复用器。请从相同起点比较 PCM。 |

<a name="build"></a>

## 从源码构建

在 Windows x64 上准备 Git、Visual Studio 2022 的 C++ 桌面开发工具、Windows SDK、CMake 3.21+ 和项目专用 Python 3.11+（CI 使用 3.12）。首次构建需要联网。激活项目环境后在仓库根目录执行，以下两条任选其一。

```powershell
.\tools\build.ps1
.\fork\tools\build_fork.ps1
```

第一条生成 `build/windows/artifacts/cplugin/`。第二条同时构建插件和原生播放器，将播放器放在 `build/windows/artifacts/player/`，并比较普通 E-AC-3 回退后的 PCM。两个脚本都接受 `-Python` 指定解释器。

[依赖锁文件](deps.lock.json) 分别记录 [mpv v0.42.0](https://github.com/mpv-player/mpv/releases/tag/v0.42.0)、[Dekophony v2.3.1](https://github.com/TheM14/Dekophony/tree/v2.3.1) 和 mpv-android 等依赖。各产物的 `build-info.json` 记录实际提交与文件校验值。参阅[补丁、联调和 PCM 对照](fork/README.md#开发与构建)、[Android 构建](fork/docs/android.md#在-linux-上构建)和 [Dekophony 流接口](https://github.com/TheM14/Dekophony/blob/v2.3.1/include/dekophony_stream.h)。

默认构建已包含 A-JOC。要在独立目录运行解码器的上游测试，可使用以下命令。`JOC_ENABLE_IMS=OFF` 仅关闭 IMS。

```powershell
cmake -S . -B build/ajoc -G "Visual Studio 17 2022" -A x64 -DJOC_BUILD_AJOC_TESTS=ON
cmake --build build/ajoc --config Release --parallel 4
ctest --test-dir build/ajoc -C Release --output-on-failure
```

## 许可

本项目的接入代码、脚本和文档采用 [MIT](LICENSE)。mpv、Dekophony、FFmpeg 和其他随包组件各有许可，详见[第三方声明](THIRD_PARTY_NOTICES.md)。
