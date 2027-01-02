# 更新日志

[English](CHANGELOG.en.md) · [安装与设置](README.md#安装与首次播放)

## 未发布

### 升级说明

- Windows 和 Android 均改用 [Dekophony 2.3.1](https://github.com/TheM14/Dekophony/tree/v2.3.1) 原生解码 E-AC-3 JOC。插件播放 JOC 无需 `ffmpeg.exe`。普通音频接管仍使用 FFmpeg，无 JOC 的 E-AC-3 交给 mpv 常规解码。
- Windows 插件和原生版新增 AC-4 A-JOC 播放，支持扬声器、Rosella 双耳、Dialnorm、后台索引和跳转预卷。插件使用渲染后的 PCM 提供裸流时长，原生版使用 mpv 音频解码队列。
- Windows 插件、Windows 原生版和 Android arm64 版支持 AC-4 IMS 立体声解码和双耳渲染，沿用现有耳机模型。
- 升级 Windows 插件时，请同时替换 `scripts/joc_mpv.dll` 和上一级目录的七个 `dekophony_*.dll`。若曾手动指定 `joc-core`，请移除该设置或更新到配套的 `dekophony_core.dll`。
- 双耳渲染使用用户提供的 Rosella `.personalized_headphone` 模型。已有配置请核对 `joc-hrtf` 或 `ad-joc-hrtf`。没有模型时可先使用[扬声器模式](README.md#安装与首次播放)试听 JOC。

### 播放修复

- 原生版支持通过 HTTP 和 HTTPS 逐包播放 AC-4 A-JOC 和 IMS 音轨。Android 文件管理器和目录树提供的 `content://` 地址也可直接播放。Windows 版可识别前端通过 `--include` 传入的带双引号的盘符绝对路径。
- 两种接入方式均按 Dekophony 的实际输出位置分配声道。修正原生版 7.1 侧环绕与后环绕互换等问题，插件可区分 7.1 和 5.1.2，并补齐 6.0 布局。
- 插件选中的外部轨只对当前文件生效，避免切换到单音轨文件后无声。
- 插件在播放开始前选择渲染轨，并在探测后恢复原静音状态。关闭文件时释放回环连接并停止容器读取。
- 插件按请求返回 WAV 字节范围，优先采用目标音轨的时长，并修复了部分 7.1 文件只能得到 WAV 头的问题。
- 插件接管普通音频时使用双耳模型，轨名也显示实际的双耳输出。
- 原生解码器在普通 E-AC-3 回退时，依次交还探测期间缓存的包和流结束信号，修复短音频可能停住的问题。
- 修复原生版在运行 `mpv --list-options` 或通过 libmpv 查询 `ad-joc-rosella-filterbank` 默认值时触发的断言。默认滤波器组仍为 `public`。

### 渲染变化

- [Rosella 双耳渲染优化](https://github.com/TheM14/Dekophony/tree/v2.3.1/module/rosella_binaural_renderer)降低了 E-AC-3 JOC 和 AC-4 A-JOC 耳机播放时的计算开销。现有耳机模型和配置可继续使用。
- A-JOC 双耳输出默认跟随音轨中每个对象的模式。开启 `joc-force-ajoc-mode` 或 `ad-joc-force-ajoc-mode` 可将所有对象的双耳距离固定为所选的 `near`、`mid` 或 `far`。
- E-AC-3 JOC、AC-4 A-JOC 和 IMS 共用 Dolby Dialnorm 开关，默认关闭。插件使用 `joc-dialnorm`，原生版使用 `ad-joc-dialnorm`。开启后对白目标电平为 −31 dBFS。
- [普通音频接管](https://github.com/TheM14/Dekophony/commit/47f3106d7bc49f4d8433af164892b9111ef34a39)修正了固定声源的高度和末帧处理，保留极短音频和曲尾的有效采样。
- [部分 7.1 音轨](https://github.com/TheM14/Dekophony/commit/285543b0b1096480c5e60c8e537a82f42cd671df)中个别帧缺少 JOC 元数据时，低频效果声道的映射已修正。
- [扬声器模式](https://github.com/TheM14/Dekophony/commit/e585346f0ea5e68d4005c787d7da63f34713f53d)从头重播时会清除上次渲染的残留状态。

### 构建与验证

- 默认构建静态链接 [Dekophony AC-4 Decoder v1.0.5](https://github.com/TheM14/Dekophony-AC-4-Decoder/tree/v1.0.5) 和 [AC-4-IMS-Deko v0.1.3](https://github.com/TheM14/AC-4-IMS-Deko/tree/v0.1.3)。可在 Windows 运行 A-JOC 上游模块测试，并用 [A-JOC 对照工具](tools/verify_ajoc.py) 比较两条播放路径的 PCM。
- [依赖锁文件](deps.lock.json)分别固定 mpv v0.42.0、Dekophony、mpv-android 和关键构建依赖。mpv 补丁在隔离副本中应用，单独检查最新上游的兼容性。
- Windows CI 构建插件、mpv 和 libmpv，并检查运行依赖和回退播放。新增[完整 PCM 对照工具](tools/verify_parity.ps1)。
- Android CI 恢复使用仓库固定密钥签名的 `mpv-joc-android-apk`。推送到 `main` 或手动运行时生成签名包。`mpv-joc-android-apk-debug` 改由独立工作流手动构建。
