# mpv 原生 JOC 解码器

[English](README.en.md) · [安装与设置](../README.md#使用内置解码器的-mpv) · [mpv.conf 示例](mpv.conf.example) · [Android](docs/android.md) · [构建与验证](#开发与构建)

`ad_joc` 是编入 mpv 和 libmpv 的音频解码器。它直接接收 mpv 选中的音轨及其时间戳，视频、字幕、音轨切换、滤镜和设备输出仍由 mpv 管理。适合多语言电影和需要明确声道位置的扬声器系统。播放过程中使用随包的 FFmpeg 库和 Dekophony 共享库，无需启动外部进程或回环服务器。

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

[解码器](files/audio/decode/ad_joc.c) 将 E-AC-3 码流和同一音轨的基础 PCM 送入 Dekophony 的流接口。它保留探测期的数据包，在达到 8 个输入帧、16 个缓存包或提前到达流末尾时判定播放路径。若检测不到 JOC，常规解码器会依次收到暂存的数据包和流结束信号。`carries no JOC metadata` 表示发生了这种回退。

启用 `ad-joc-pcm=yes` 后，其他已注册编码使用 libavcodec 解码和 libswresample 转换，按固定声源渲染。输入结束时会排空解码器、重采样器和渲染器，交付长度受有效输入样本数限制。遇到不支持的音轨，可关闭接管再试。

跳转时解码器清空旧包、音频和时间戳，并重建渲染流。普通音频在跳转后可能先遇到损坏或不完整的包，重新计时会优先使用首个成功解码帧的时间戳。原生解码器可用的预卷取决于 mpv 的解复用器。跳转后的短暂差异不宜用来判断连续播放的 PCM 是否一致。

<a name="development"></a>

## 开发与构建

在仓库根目录使用[Windows 构建环境](../README.md#从源码构建)。只检查补丁可用第一条命令。第二条执行完整构建与回退测试。

```powershell
.\fork\tools\build_fork.ps1 -SkipBuild
.\fork\tools\build_fork.ps1
```

1. [源码准备脚本](../tools/deps.py) 按[锁文件](../deps.lock.json)获取源码，校验归档和提交。只在 `build/windows/sources/` 下的隔离副本应用补丁。`paths.json` 给出源码目录。
2. [补丁入口](tools/apply_edits.py) 检查 Meson、解码器选择和选项注册位置，复制 [C 源码及头文件](files/audio/decode/)。构建会应用两次并比较目录内容。升级 mpv 时请先检查这些位置，应用失败时查看脚本报告的文件和锚点。
3. MSVC x64 构建插件及 Dekophony SDK。原生播放器使用[独立的 MSYS2 UCRT64 环境](../tools/ucrt64.py)，从指定日期的包数据库解析依赖，配套安装 FFmpeg 和 x265。Meson 通过 `-Ddekophony-dir` 使用同一 SDK 的头文件和导入库。
4. [Windows 验证脚本](../tools/windows.py) 核验 ABI、导出和 DLL 依赖，收集播放器到 `build/windows/artifacts/player/`，用四帧普通 E-AC-3 比较常规解码、原生回退和插件探测后的 PCM。

**联调。** `-MpvRef HEAD` 测试最新 mpv，`-DekophonySource` 指定本地 Dekophony 检出。默认工作目录随之变为 `build/development/`，产物写入 `experimental/Release/`。使用 `-WorkDir` 可另选隔离目录。[漂移检查](../.github/workflows/drift.yml) 分别验证锁定版本和上游最新提交的补丁，不更改锁文件，也不执行完整播放测试。

## 对照完整 PCM

准备同一播放器路径的旧版录音，保持媒体、选轨、起点、模型、布局和量化设置一致。以下示例使用默认音轨和 2.0 输出，请替换媒体路径和基线 WAV。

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

[比较工具](../tools/compare_wav.py) 检查格式、声道掩码、帧数和完整 PCM 的 SHA-256，并在格式一致时报告首个不同字节、采样帧和声道。实际声卡输出、解码器交给 mpv 的帧和 mpv 输出端的录音属于不同的测量位置。

[项目许可](../LICENSE) · [mpv 许可文本](../LICENSE-mpv) · [第三方声明](../THIRD_PARTY_NOTICES.md)
