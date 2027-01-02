# mpv 原生 JOC 解码器

[English](README.en.md) · [安装与设置](../README.md#使用内置解码器的-mpv) · [mpv.conf 示例](mpv.conf.example) · [Android](docs/android.md) · [构建与验证](#开发与构建)

`ad_joc` 是编入 mpv 和 libmpv 的音频解码器。Dekophony 原生解码和渲染所选的 E-AC-3 JOC 或 AC-4 A-JOC 音轨，IMS 音轨沿用 AC-4-IMS-Deko，mpv 管理时间戳、视频、字幕、音轨切换、滤镜和设备输出。整个过程在播放器内完成。

## 在 Windows 上选轨

从 [Windows 构建](https://github.com/TheM14/mpv-joc/actions/workflows/build.yml) 下载 `mpv-ad-joc-windows` 并完整解压。若影片的第二条音轨是 JOC，可在播放器目录用下面的命令试播。`--aid=2` 应替换为 mpv 显示的轨道 ID。只有一条音轨时可以省略。

```powershell
.\mpv.com --no-config --ad=joc --aid=2 `
    --ad-joc-binaural=no `
    --ad-joc-layout=7.1 `
    --audio-channels=auto `
    --log-file=mpv-joc.log .\movie.mkv
```

- `ad=joc` 启用解码器。移除该设置可恢复 mpv 的默认选择。不要同时加载 `joc_mpv.dll`。
- `ad-joc-layout` 决定渲染布局。`audio-channels=auto` 让 mpv 优先尝试原声道布局。请根据实际设备选择合适的[声道配置](../README.md#扬声器布局与声道顺序)，核对日志中的 `renderer:` 和 `AO:`。扬声器输出与耳机双耳都可能是两声道。
- 耳机用户可设置 `ad-joc-binaural=yes`，并用 `ad-joc-hrtf` 指向自己的 Rosella 模型。普通音频接管默认关闭，用法见[设置](../README.md#设置)。

## 解码、回退和跳转

对于 E-AC-3，[解码器](files/audio/decode/ad_joc.c) 最多保留 16 个数据包，检查开头的 8 个同步帧。检测到 JOC 后，[适配层](native/joc_bed.cpp) 使用 Dekophony 的 `RawDecoder` 解码，每帧压缩数据与对应的 1536 个 PCM 采样一起送入渲染器。没有 JOC 时，mpv 的常规解码器会依次收到原始数据包和流结束信号，日志中会出现 `carries no JOC metadata`。

启用 `ad-joc-pcm=yes` 后，其他已注册编码使用 libavcodec 解码和 libswresample 转换，按固定声源渲染。输入结束时会排空解码器、重采样器和渲染器，交付长度受有效输入样本数限制。遇到不支持的音轨，可关闭接管再试。

E-AC-3 和普通音频跳转时，解码器清空旧包、音频和时间戳，并重建渲染流。普通音频在跳转后可能先遇到损坏或不完整的包，重新计时会优先使用首个成功解码帧的时间戳。原生解码器可用的预卷取决于 mpv 的解复用器。跳转后的短暂差异不宜用来判断连续播放的 PCM 是否一致。

可直接读取路径的本地 AC-4 使用[文件解码适配层](native/joc_ac4.cpp)。M4A、MP4 和 MOV 由 libavformat 提供时间戳，裸流由[同步帧解复用器](files/demux/demux_joc_ac4.c)读取。`ad=joc` 启用 mpv 的音频解码队列，跳转时保留当前文件解码器。

本地 A-JOC 文件在首次输出 PCM 时启动后台索引。`msg-level=ad=v` 可查看定位前已覆盖的 48 kHz 节目采样数和完成状态。索引不可用时仍可按需定位。扬声器和双耳分别预卷 16,384 和 81,920 个采样，起点向前对齐到 512 个采样的边界。双耳渲染块剩余的音频不足以播放到下一块生成时，解码器会先准备好下一块。

通过 HTTP(S)、Android 文档 URI 或文件描述符打开 AC-4 时，`ad_joc` 复用 mpv 的输入流。首个音频包决定使用 A-JOC 还是 IMS，后续解码和跳转沿用同一个解码器。IMS 补偿解码延迟，在音轨结束时排空剩余样本。打开 `msg-level=ad=v` 可查看 `AC-4 A-JOC: packet input` 或 `AC-4 IMS: packet input` 和起始时间戳。

精确定位会请求约两秒预卷。IMS 预卷遇到依赖前帧的更新时，会从下一个可独立解码的音频包开始。可定位的文档裸流按同步帧建索引，网络裸流按顺序读取。

<a name="development"></a>

## 开发与构建

在仓库根目录使用[Windows 构建环境](../README.md#从源码构建)。只检查补丁可用第一条命令。第二条执行完整构建与回退测试。

```powershell
.\fork\tools\build_fork.ps1 -SkipBuild
.\fork\tools\build_fork.ps1
```

1. [源码准备脚本](../tools/deps.py) 按[锁文件](../deps.lock.json)获取源码，校验归档和提交。只在 `build/windows/sources/` 下的隔离副本应用补丁。`paths.json` 给出源码目录。
2. [补丁入口](tools/apply_edits.py) 检查 Meson、解码器选择和选项注册位置，复制 [C 源码及头文件](files/audio/decode/)。构建会应用两次并比较目录内容。升级 mpv 时请先检查这些位置，应用失败时查看脚本报告的文件和锚点。
3. MSVC x64 构建插件、Dekophony SDK 和 `mpv_joc_eac3.dll`。该 DLL 为 mpv 提供 C 接口，插件静态链接同一适配层。原生播放器使用[独立的 MSYS2 UCRT64 环境](../tools/ucrt64.py)，按指定日期的包数据库安装 FFmpeg 和 x265。Meson 通过 `-Ddekophony-dir` 选择 SDK 头文件和导入库。
4. [Windows 验证脚本](../tools/windows.py) 核验 ABI、导出和 DLL 依赖，收集播放器到 `build/windows/artifacts/player/`，用四帧普通 E-AC-3 比较常规解码、原生回退和插件探测后的 PCM。

**联调。** `-MpvRef HEAD` 测试最新 mpv，`-DekophonySource` 指定本地 Dekophony 检出。默认工作目录随之变为 `build/development/`，产物写入 `experimental/Release/`。使用 `-WorkDir` 可另选隔离目录。[漂移检查](../.github/workflows/drift.yml) 分别验证锁定版本和上游最新提交的补丁，不更改锁文件，也不执行完整播放测试。

## 对照完整 PCM

使用同一解码器和播放路径录制基线，保持媒体、选轨、起点、模型、布局、Dialnorm 和量化设置一致。旧版用 FFmpeg 解码 JOC，切换解码器后 PCM 可能不同。以下示例使用默认音轨和 2.0 输出，请替换媒体路径和基线 WAV。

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

`-Native` 抓取 mpv 的浮点 PCM 输出，可能包含播放器的声道重排或滤镜。插件模式直接下载外部轨的 WAV。`-Rosella` 可指定模型，`-Int24` 启用量化，测试脚本的 `-Pcm` 需要同时指定模型。两条命令各用自己的基线。

用 `-Dialnorm` 验证对白响度调整时，请选用对白电平高于 −31 dBFS 的 E-AC-3 JOC、AC-4 A-JOC 或 IMS 音轨，并与同样开启 Dialnorm 的基线比较。标注为 −31 dBFS 的音轨在开关前后应保持一致。

[比较工具](../tools/compare_wav.py) 检查格式、声道掩码、帧数和完整 PCM 的 SHA-256，并在格式一致时报告首个不同字节、采样帧和声道。实际声卡输出、解码器交给 mpv 的帧和 mpv 输出端的录音属于不同的测量位置。

### 对照 A-JOC 播放结果

[验证脚本](../tools/verify_ajoc.py) 用原版 mpv 加载插件，并用原生版播放相同区间。以下命令在仓库根目录运行，检查从第 120 秒开始的 24,000 个采样。请替换原版 mpv 和素材路径。双耳测试可将 `--layout 7.1` 换成 `--profile` 和耳机模型路径。省略 `--start` 和 `--length` 可比较完整短流。

```powershell
python -I tools/verify_ajoc.py `
    --player .\build\windows\artifacts\player\mpv.exe `
    --stock .\stock\mpv.exe `
    --plugin .\build\windows\artifacts\cplugin\scripts\joc_mpv.dll `
    --layout 7.1 --start 120 --length 0.5 .\sample.ac4
```

使用 `--profile` 时，可加上 `--mode near` 测试以近距离起播并跟随对象元数据的效果。再加上 `--force-ajoc-mode` 可验证固定近距离时两种接入方式的 PCM 是否一致。

测试网络播放时，将示例文件换成带 A-JOC 音轨的本地 M4A、MP4 或 MOV，并加上 `--http`。脚本会在回环地址提供支持范围请求的临时服务，检查原生版的逐包解码路径、声道布局和采样数，并报告与本地播放的最大采样差值。

两个对照工具都可加 `--fd`，让 mpv 从已打开的文件描述符读取数据，用来验证没有直接文件路径时的解码和定位。对 `.ac4` 裸流测试跳转时，请单独使用 `--fd`，网络裸流仅支持顺序播放。

[IMS 对照工具](../tools/verify_ims.py) 使用 AC-4-IMS-Deko 的 CLI 作为参考。指定 `--cli`、`--player` 和 `--http` 可对照本地与逐包解码。加上 `--dialnorm` 可让 CLI 和播放器都按 −31 dBFS 的对白目标电平解码。`--start` 的单位是每声道采样数，可以重复指定以检查多个起点。

[项目许可](../LICENSE) · [mpv 许可文本](../LICENSE-mpv) · [第三方声明](../THIRD_PARTY_NOTICES.md)
