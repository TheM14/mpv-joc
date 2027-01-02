# 第三方声明 / Third-party notices

[简体中文](README.md) · [English](README.en.md) · [依赖版本 / Dependency lock](deps.lock.json)

mpv-joc 的宿主适配、构建脚本与文档采用 [MIT](LICENSE)，Copyright (c) 2026 TheM14。`src/` 中的容器扫描、解码适配、日志和 Windows 路径处理，以及两条路径共用的帧分组代码，沿用了 TheM14 以 MIT 许可发布的[早期前端代码](https://github.com/TheM14/mpv-joc/tree/126e2cd233248dad282660bb397aae9f5ed20402)。下列第三方组件保留各自的许可。

The mpv-joc host integrations, build scripts and documentation use the [MIT license](LICENSE), Copyright (c) 2026 TheM14. Container scanning, decoding support, logging, Windows path handling and shared frame grouping derive from TheM14's MIT-licensed frontend work. Each dependency retains its own license.

## Dekophony

[Dekophony v2.3.0](https://github.com/TheM14/Dekophony/tree/v2.3.0) · [MIT](https://github.com/TheM14/Dekophony/blob/v2.3.0/LICENSE) · Copyright (c) 2026 TheM14 · [上游第三方声明 / Upstream notices](https://github.com/TheM14/Dekophony/blob/v2.3.0/THIRD_PARTY_NOTICES.md)

Windows 插件、原生播放器和 Android 构建均包含 Dekophony 核心及六个组件的共享库。插件和原生版的 `mpv_joc_eac3` 适配库分别静态链接同一版本的 `eac3_decoder`。相关标准和表格来源见上游声明。

The Windows plugin, native player and Android builds include the Dekophony core and six component libraries. The plugin and the native player’s `mpv_joc_eac3` adapter each link the matching `eac3_decoder` static library. The upstream notices cover the standards and tables used by the decoder and renderers.

## Dekophony AC-4 Decoder

[Dekophony AC-4 Decoder v1.0.4](https://github.com/TheM14/Dekophony-AC-4-Decoder/tree/v1.0.4) · [MIT](https://github.com/TheM14/Dekophony-AC-4-Decoder/blob/v1.0.4/LICENSE) · Copyright (c) 2027 TheM14 · [上游第三方声明 / Upstream notices](https://github.com/TheM14/Dekophony-AC-4-Decoder/blob/v1.0.4/THIRD_PARTY_NOTICES.md)

Windows 插件以及 Windows 和 Android 原生播放器的 `mpv_joc_eac3` 适配库静态链接 `ac4_ajoc_decoder`，并复用同一版本的 Dekophony 扬声器和 Rosella 双耳渲染器。

The Windows plugin and the native `mpv_joc_eac3` adapter on Windows and Android statically link `ac4_ajoc_decoder` and reuse the matching Dekophony speaker and Rosella binaural renderers.

## AC-4-IMS-Deko

[AC-4-IMS-Deko v0.1.3](https://github.com/TheM14/AC-4-IMS-Deko/tree/759f0bd1b6fc4e5c12983b31b1c396c9f87361c4) · [MIT](https://github.com/TheM14/AC-4-IMS-Deko/blob/759f0bd1b6fc4e5c12983b31b1c396c9f87361c4/LICENSE) · Copyright (c) 2026 TheM14

Windows 插件以及 Windows 和 Android 原生播放器的 `mpv_joc_eac3` 适配库静态链接 `ac4ims`，用于 IMS 立体声解码和双耳渲染。

The Windows plugin and the `mpv_joc_eac3` adapter on Windows and Android statically link `ac4ims` for IMS stereo decoding and binaural rendering.

## foo_input_joc

容器读取、A-JOC 渲染和跳转逻辑参考了 [foo_input_joc](https://github.com/TheM14/foo_input_joc)（[MIT](LICENSE)，Copyright (c) 2026 TheM14）。The container reader, A-JOC rendering and seek handling draw on foo_input_joc under the same MIT license.

## mpv 与客户端接口 / mpv and its client API

- [mpv v0.42.0 Copyright](https://github.com/mpv-player/mpv/blob/v0.42.0/Copyright) · [LICENSE.GPL](https://github.com/mpv-player/mpv/blob/v0.42.0/LICENSE.GPL) · [LICENSE.LGPL](https://github.com/mpv-player/mpv/blob/v0.42.0/LICENSE.LGPL) · [本仓库的 LGPL 2.1 文本 / Local LGPL 2.1 text](LICENSE-mpv)
- [mpv/client.h](https://github.com/mpv-player/mpv/blob/v0.42.0/include/mpv/client.h) · ISC · Copyright (C) 2017 the mpv developers
- [下游改动 / Downstream edits](fork/tools/apply_edits.py) · [解码器 / Decoder](fork/files/audio/decode/)

插件使用客户端 API，宿主 mpv 由用户提供。原生构建把解码器编入 mpv 或 libmpv。mpv 默认采用 GPL-2.0-or-later。这里的原生构建以 `-Dgpl=false` 排除 mpv 中仅按 GPL 许可的源文件。mpv 关于 LGPL-2.1-or-later 构建的条件见其 Copyright 文件。该选项只控制 mpv 自身的代码选择。

The plugin uses the client API with a user-supplied player. Native builds compile the decoder into mpv or libmpv. mpv defaults to GPL-2.0-or-later. These builds use `-Dgpl=false` to exclude GPL-only mpv sources. The mpv Copyright file describes the conditions for an LGPL-2.1-or-later build. This switch governs source selection within mpv only.

## FFmpeg

[FFmpeg 许可说明 / Licensing](https://ffmpeg.org/legal.html) · [FFmpeg n9.0.2 LICENSE.md](https://github.com/FFmpeg/FFmpeg/blob/n9.0.2/LICENSE.md) · [GPL v3](https://github.com/FFmpeg/FFmpeg/blob/n9.0.2/COPYING.GPLv3)

| 使用位置 / Integration | 来源与构建配置 / Source and build configuration |
|---|---|
| Windows cplugin | 仅普通音频接管使用用户提供的 `ffmpeg.exe`。Only PCM takeover uses the user-supplied executable under its own build’s terms. |
| Windows mpv / libmpv | [MSYS2 UCRT64 FFmpeg](https://packages.msys2.org/packages/mingw-w64-ucrt-x86_64-ffmpeg) `9.0.2-4` · GPL-3.0-or-later |
| Android | [mpv-android FFmpeg build script](https://github.com/mpv-android/mpv-android/blob/ebf1b3f0cbe9d6154a43cf6ec1ad6fc32a1b2d47/buildscripts/scripts/ffmpeg.sh) · `n9.0.2` · `--enable-gpl --enable-version3` · GPL-3.0-or-later |

两个原生构建均随附启用 GPL 组件的 FFmpeg 库。再分发时需单独核对 FFmpeg 及其依赖的许可和对应源码，不能仅根据 mpv 的配置判断整包许可。

Both native builds bundle FFmpeg libraries with GPL components enabled. Review the FFmpeg build, its dependencies and their corresponding sources separately when redistributing a package.

## 其他运行依赖 / Other runtime dependencies

**Windows** · [DLL 收集脚本 / DLL collection](tools/windows.py) · [MSYS2 软件包 / MSYS2 packages](https://packages.msys2.org/packages/)

播放器还包含 libass、libplacebo、LuaJIT、x264、x265、GCC 运行库等。`build-info.json` 中的 `files` 列出实际随附的文件，`ucrt64_packages` 记录构建环境中安装的包版本。核对时请按随附文件查找对应的软件包及其许可。

The player also bundles libass, libplacebo, LuaJIT, x264, x265 and GCC runtime libraries, among others. In `build-info.json`, `files` lists the files shipped and `ucrt64_packages` records installed build packages. Match each shipped file to the corresponding package and upstream license.
**Android** · [mpv-android](https://github.com/mpv-android/mpv-android/tree/ebf1b3f0cbe9d6154a43cf6ec1ad6fc32a1b2d47) · [MIT](https://github.com/mpv-android/mpv-android/blob/ebf1b3f0cbe9d6154a43cf6ec1ad6fc32a1b2d47/LICENSE) · Copyright (c) 2016 Ilya Zhuravlev, Copyright (c) 2016 sfan5

应用界面和 JNI 代码来自 mpv-android。APK 还包含原生依赖和 NDK 的 C++ 运行库。请核对[原生构建脚本](https://github.com/mpv-android/mpv-android/tree/ebf1b3f0cbe9d6154a43cf6ec1ad6fc32a1b2d47/buildscripts)、[应用依赖](https://github.com/mpv-android/mpv-android/blob/ebf1b3f0cbe9d6154a43cf6ec1ad6fc32a1b2d47/app/build.gradle)和对应 NDK 版本的 `NOTICE` 与 `NOTICE.toolchain`。

The app interface and JNI code come from mpv-android. The APK includes native dependencies and the [NDK C++ runtime](https://developer.android.com/ndk/guides/cpp-support). Check the native build scripts and app dependencies linked above, along with `NOTICE` and `NOTICE.toolchain` from the matching NDK.

## 再分发 / Redistribution

当前 Actions 产物用于构建验证。再分发前请按实际文件和构建选项复核许可、版权声明、补丁、对应源码和构建材料。构建清单只记录来源和校验信息。

Current Actions artifacts are for testing. Before redistribution, review the actual files and build options, applicable licenses and notices, patches, corresponding sources and build materials. The manifests record provenance and checksums.

## 模型与专利 / Models and patents

Rosella `.personalized_headphone` 模型由用户提供，不随仓库或构建产物分发，适用各自的使用条件。项目许可不代表获得第三方专利授权。

Users supply their own Rosella `.personalized_headphone` models under the applicable terms. The repository and build artifacts omit these files. The project license does not grant third-party patent rights.
