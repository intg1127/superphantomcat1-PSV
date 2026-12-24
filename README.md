# 超级幻影猫1（Super Phantom Cat）PS Vita 移植

> 把 Veewo 的 Android 版《超级幻影猫1》（`com.veewo.supercat`，v1.147）通过 **so-loader** 路线原样加载原版 `libcocos2djs.so`，在 PS Vita 上运行。
>
> 非官方移植，与 Veewo / 原版权方无关。**仓库不包含游戏 APK、原版 `.so`、游戏素材、VPK 成品**——请用自己合法持有的游戏副本。

| 启动画面 | 游戏画面 |
|---|---|
| ![boot](docs/screenshots/boot_preview.png) | ![gameplay](docs/screenshots/gameplay_hot1.png) |

## 当前状态（2026-12-25）

- **可玩**：通过 [v-atamanenko/soloader-boilerplate](https://github.com/v-atamanenko/soloader-boilerplate)（FalsoJNI + libc_bridge + so_util + vitaGL）加载原版 Android `.so`，已经进入标题、关卡并在 PS Vita 真机上可操作。
- **当前回滚基线 = `00D0D0`**
  - `m0/eboot.bin` SHA-256：`00D0D08411DFA9D4E7527F06646BFAEB693D67C7CD4EE68AA73735BB437CE78B`（973,912 字节）
  - VPK（不随仓库）SHA-256：`1776E7469A5C6B2CA6B80BCF9469AEF7F2D431160FF78A3D3EE048226445D91B`（1,038,836 字节）
  - 用户实测反馈：**可玩、没有再卡在加载 0%**；44 秒后进入小怪/条纹区，正常退出。
- **仍存在的问题：卡顿**。小怪/条纹区等重负载段落仍有明显慢帧；近期多项优化（增量 GC、vsync、ActionManager/Sequence 改写、`send_ev` 短路等）效果有限，具体见 [`docs/当前进展与性能分析.md`](docs/当前进展与性能分析.md)。
- 完整流程、后续关卡、全部音频/菜单尚未在记录中逐项验证，请以自己实机测试为准。

## 这个移植是什么

- 未重写游戏逻辑，也不是安卓模拟器：在 PS Vita 上启动 so-loader 兼容层，直接运行原 Android 版的 `lib/armeabi/libcocos2djs.so`（cocos2d-js / cocos2d-x 3.x + SpiderMonkey）。
- 兼容层提供：ELF 加载与重定位、伪 JNI（FalsoJNI）、bionic/libc 桥接、`AAssetManager` 资源读取（含 `assetpack.dat` 快速路径）、OpenSLES 音频映射、GLES→vitaGL（GXM）渲染、PS Vita 控制器输入等。
- 针对本作做了大量补丁：启动/存档修复、资源路径、输入、纹理/着色器兼容、性能探针与优化实验等（见 `bp/soloader-boilerplate-master/source/main.c` 与 `source/main_c_history.zip`）。

## 仓库结构

```text
README.md
LICENSE
docs/
  当前进展与性能分析.md          ← 建议先看这里的当前状态/坑
  早期可行性评估.md              （2026-11 早期文档，已被后续进展部分推翻，仅历史存档）
  早期技术记录_初始加载器阶段.md （同上）
  screenshots/                  boot_preview / gameplay_hot1 / gameplay_hot2
bp/
  soloader-boilerplate-master/
    README.md / LICENSE / CMakeLists.txt / .gitmodules
    source/
      main.c                    ★ 本项目当前的主补丁源码（约 18 万字节）
      main_c_history.zip        main.c 的各阶段历史快照（35 个，zip）
      dynlib.c / java.c / patch.c
      rawgxm/  reimpl/  utils/  自写/修改的兼容层
    extras/
    lib.zip                     ★ soloader 的上游第三方库集合（691 文件；构建前解压为 lib/）
m0/
  build_m0.py                  编译（编译对象、vitaGL 等）
  build_link.py                链接、生成 p0.elf / p0.velf
  patch_title.py               改 TITLE/STITLE 为「超级幻影猫1」
  build_zlib.py / fix_root_path.py / fix_sfo.py / gen_assetpack.py / gen_fasttex.py ...
  scripts.zip                  ★ 179 个辅助/调试/历史脚本（deploy.py 在 scripts 里；构建前解压）
  include/  sce_sys/  stubs/  头文件、LiveArea 图标、库桩
  shots/                       调试截图
  param.sfo / bubble_title.txt
kubridge/  kubridge2/          内核辅助模块与头文件/库（bythos14 等；见致谢）
tools/
  coredump/                    vita-core-dump.exe + LGPL-3.0 许可（第三方，用于解析 .psp2dmp）
  extract/extract_so.bat       从自备 APK 提取 libcocos2djs.so
  extract/extract_assets.bat   从自备 APK 提取 assets/
重制版/                        2026-12-21 的另一条「标准 homebrew 重写 demo」路线（源码/说明/截图，历史参考；不是当前可玩版本）
```

### 不包含（请自备 / 版权或体积原因）

- **游戏本体**：`Super Cat-10147-1.147.apk`、`libcocos2djs.so`（38.8 MB）、`assets/`（约 63.7 MB 解包数据）、`boot.rgba`、`assetpack.dat` 等。
- **工具链**：`vitasdk/`（约 502 MB，VitaSDK-softfp，需自行安装）、`vendor/`（其它移植项目参考副本）、`analysis/`（数百 MB 反汇编/日志、原版 `.so` 副本）。
- **构建产物**：`m0/eboot.bin`、`p0.elf/.velf`、`m0/build/`、`test-min.vpk`、`dist/`、`m0/pylib/`、`logs/`、`vlog.txt`、旧备份等。
- `重制版/` 的 `data/`、`vendor_gxm/`、`vendorvgl_build/`、`dist/` 等大件未收录。

## 构建步骤（概要）

> 环境：Windows + Python 3 + **VitaSDK-softfp**（上游 boilerplate 要求；放到 `vitasdk/vitasdk`，或改 `m0/build_m0.py` / `m0/build_link.py` 的 `SDK` 路径）。目标机为已破解、装有兼容 **kubridge** 的 PS Vita（`kubridge2/kubridge.skprx` 是记录用到的版本，11,630 字节）。

1. 解压两个 zip（只需一次）：
   ```powershell
   Expand-Archive m0\scripts.zip -DestinationPath m0
   Expand-Archive bp\soloader-boilerplate-master\lib.zip -DestinationPath bp\soloader-boilerplate-master
   ```
2. 按 `m0/scripts/deploy.py` 的流程构建（或直接运行它）：
   ```powershell
   $env:SC_TARGET = "vita"
   python m0\scripts\deploy.py
   python m0\patch_title.py
   vitasdk\vitasdk\bin\vita-pack-vpk.exe -s m0\param.sfo -b m0\eboot.bin -a m0\sce_sys=sce_sys m0\test-min.vpk
   ```
   - `deploy.py` 里 **硬编码了作者的机器路径**：`CARD_APP = E:\app\SLDR00002`、`CARD_VPK = E:\supercat-vita-new.vpk`；如果 `E:\\app\\SLDR00002` 不存在，脚本仍会构建到 `m0/eboot.bin`，只是不拷贝到卡。按自己的卡路径改即可。
   - `deploy.py` 会检查构建结果中的功能字串、eboot 是否变化，然后才写卡。
   - `patch_title.py` 必须在 deploy 之后再跑一次（deploy 子构建会写回旧标题），然后重新用 `vita-pack-vpk` 打包。
   - 出问题时可看 `E:\data\soloader.log` 与 `E:\data\psp2core-*.psp2dmp`；`tools/coredump/vita-core-dump.exe` 可解析 dump（用法见其 README）。
3. PS Vita 数据（`ux0:data/supercat/`）：
   - 用 `tools/extract/extract_so.bat`、`tools/extract/extract_assets.bat` 对自己合法持有的安卓 APK 提取（批处理里默认 APK 名为 `Super Cat-10147-1.147.apk`）；
   - 把得到的 `ux0_data/supercat/`（含 `libcocos2djs.so`、`assets/`）拷到 `ux0:data/supercat/`；
   - 在设备上（或先把 assets 拷到 PC）运行 `python m0/gen_assetpack.py` 生成 `assetpack.dat`（脚本里 `E:\data\supercat\assets` 等路径需按实际修改）；`assetpack.dat` 把非 PNG/MP3 资源打包，能显著加速 `AAssetManager`；
   - `boot.rgba` 是 960×544 的 RGBA 启动图（可选；缺失时只是没有启动画面）。

> `m0/build_m0.py` 里的 `VGL_DIR = "vitagl"`、第三方库（`bp/.../lib.zip` 解压后）和 `m0/stubs` 的 `libSceLibcBridge_stub.a` 等是链接所需；`m0/scripts.zip` 内还有 179 个开发期脚本，只用于构建/实验，不是运行必需。

## 当前进展 / 性能分析（摘要）

- 调试路径：旧 `SuperCat-技术记录` 里最早的「薄 JNI 仿真」版本停在初始化阶段；改用 soloader-boilerplate 后打通了标题与游戏，随后经历了资源读取优化、存档修复、输入、纹理缓存、`send_ev` 短路、vitaGL 路径、GC/动画系统分析等大量实机 A/B。
- 目前主要瓶颈在 **SpiderMonkey 每帧 JS 回调 + ActionManager/Sequence 遍历 + 少量 full GC 长停顿 + vsync 量化**（详见 `docs/当前进展与性能分析.md`）。
- 最近两次实验（替换 `ActionInterval::step` / `isDone`）**再次导致加载卡 0%**，已回滚；以后不再碰该方向。当前源码即回滚后的 `00D0D0` 基线。
- `00D0D0` 含 `send_ev` 短路优化（对确定会返回 0 的 JS 事件分发做的短路），仍保留若干性能探针/诊断日志；非最终性能版本。

## AI 使用声明

- **爱犬（intg1127）**：发起并主导移植目标，提供正版安卓版游戏、PS Vita 真机（已破解）、内存卡与实测反馈；决定取舍（可玩优先、性能实验的保留/回滚）。
- **DeepSeek Harness（AI 编程助手“小D”，基于 DeepSeek 模型）**：在用户指导下完成 soloader 适配修改、兼容层补丁、构建/部署/校验脚本、日志/反汇编分析、性能探针与 A/B 实验、以及文档整理。大量代码与调试由 AI 生成，可能存在理解偏差或缺陷，请在实机自行确认。
- 上游 soloader-boilerplate、vitaGL、FalsoJNI、so_util、kubridge 等由社区作者编写，**不是**本仓库 AI 的产物（详见下）。

## 使用的第三方项目与致谢

- [v-atamanenko/soloader-boilerplate](https://github.com/v-atamanenko/soloader-boilerplate) — so-loader 样板工程（MIT；Copyright Andy Nguyen / Rinnegatamante / Volodymyr Atamanenko；LICENSE 在 `bp/soloader-boilerplate-master/LICENSE`）。它包含/依赖：
  - **so_util**（TheFloW / Rinnegatamante）、**FalsoJNI**、**libc_bridge**、**fios**、**sha1**、**math-neon**、**zlib**、**vitashark**、**vitaGL** 等（各自许可见 `lib.zip` 内各目录）。
  - 感谢 soloader-boilerplate 原 README 中列出的社区移植作者与测试者。
- **kubridge / kubridge2**（bythos14 等）— 内核辅助（可执行内存、未限制拷贝、缓存刷新等）；`kubridge/` 内保留其相关源码/桩。
- [vita-core-dump](tools/coredump/README.md) — 崩溃 dump 解析工具（LGPL-3.0，见 `tools/coredump/LICENSE.md`）。
- **Veewo Games《超级幻影猫》/ Super Phantom Cat** — 原作与所有游戏美术、音频、文本、代码版权归其权利人所有。
- **汉化/译文来源**：本项目是移植，不是汉化；未使用第三方汉化组文本，游戏内文本来自原版 Android 游戏自身。

## 许可

- 本仓库中**爱犬 / AI 原创的修改、脚本与文档**以 **MIT License** 发布，见 [`LICENSE`](LICENSE)。
- `bp/soloader-boilerplate-master/` 及其 `lib.zip` 内的第三方代码遵循各自原有许可（soloader 本体为 MIT；其他库见其内 LICENSE/说明）；`tools/coredump` 为 LGPL-3.0。
- 游戏本体、`libcocos2djs.so`、素材、APK 等不属于本仓库，版权归 Veewo 及原权利人所有。请仅使用自己合法持有的副本，仅供学习、研究与个人备份；请支持正版。
