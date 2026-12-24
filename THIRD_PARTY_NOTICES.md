# Third-party notices

本仓库原创的修改、脚本与文档以 MIT License 发布（见 `LICENSE`）。下列第三方内容按各自原许可使用；仓库中保留了它们随附的 LICENSE/README。

## soloader-boilerplate 及其依赖

`bp/soloader-boilerplate-master/` 来自 [v-atamanenko/soloader-boilerplate](https://github.com/v-atamanenko/soloader-boilerplate)（MIT；Copyright (C) 2021 Andy Nguyen；2021-2022 Rinnegatamante；2022-2024 Volodymyr Atamanenko）。

其 `lib.zip`（以及 `bp/soloader-boilerplate-master/source/` 中的部分头文件）包含以下开源库/改动：

- **so_util** — TheFloW / Rinnegatamante（so-loader 核心）
- **FalsoJNI** — Rinnegatamante 等
- **libc_bridge / fios / sha1 / math-neon / zlib**
- **vitaGL** — Rinnegatamante 及贡献者
- **vitashark** — 用于运行时/离线 shader（GXP）生成

每个库的具体版本、作者与许可证以 `lib.zip` 内对应文件的 LICENSE/README 为准。上游 boilerplate README 的 Credits 章节也列出了它们。

## 内核辅助与调试工具

- **kubridge / kubridge2** — bythos14 等作者的 PS Vita 内核模块与头文件（`kubridge/`、`kubridge2/`；按原项目许可）。
- **vita-core-dump** — `tools/coredump/vita-core-dump.exe`，LGPL-3.0（完整许可见 `tools/coredump/LICENSE.md`，用法见 `tools/coredump/README.md`）。
- **VitaSDK** — 不随仓库分发；构建需自行安装 **VitaSDK-softfp**。

## 游戏内容

- **Super Phantom Cat / 超级幻影猫** — © Veewo Games / 原权利人。游戏本体（APK）、`libcocos2djs.so`、`assets/`、图片、音频、文本与所有游戏素材**不包含在本仓库中**。
- 本仓库是技术性非官方移植与学习记录，与 Veewo 无关；未使用任何第三方汉化组文本（本项目不是汉化）。
- 请使用自己合法持有的正版游戏副本，遵守当地法律与游戏许可；仅供学习、研究与个人备份用途。
