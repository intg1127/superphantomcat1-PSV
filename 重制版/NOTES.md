# SuperCat 重制项目（重拾 2026-12-21 起）

原移植工程：`..\旧移植\`（文件已核实完整，日志 `PROJECT_LOG.md`、`HANDOVER.md` 都在）
本目录：`D:\文档\deepseek-harness\default-workspace\psv\02_移植项目\SuperCat\重制版\`

目标：不再修加载器（上个工程卡在 GPU 不写像素），改为用标准 homebrew 从零重制
一个小关卡 demo（原始素材 + TMX 关卡 + 重新实现逻辑）。

## 第一步：catprobe（标准 eboot 最小出图验证）

为什么要它：旧移植是在 soloader 的 eboot 里跑 viteGL，GPU 一个像素都不写
（`gxmfinish rc=0` 但 `pxcount nonzero=0`）。需要先确认一个**不经过加载器**的
普通 eboot 能否在这台机器上用 viteGL 正常出图。

- 源码：`probe\main.c`
  - 不加载 .so，只做：新建日志 → `shark_init` → `vglInit(0)` → 循环
    `glClear(洋红)` + `vglSwapBuffers(GL_TRUE)`（900 帧，每帧 16ms）
  - 每 30 帧统计三块颜色表面的非零像素 → `px_nz0/1/2`
  - 日志写 `ux0:data/catprobe/log.txt`
- 构建：`probe\build_probe.py`
  - 复用 `supercat-vita` 的 patched viteGL 源码（含 clear v2 / blit v2 等修复）
  - 需要 `shark_init` 成功后设 `is_shark_online = GL_TRUE`，否则 v2 clear 的
    运行时 shader 编译会失败（第一次跑就是漏了这步，Vita3K 里看到 NULL program）
  - 编译需要的数据符号：`vgl_degraded`、`g_cfg_dump/fill/magic/noblit`
  - 链接库：`-lSceKernelDmacMgr_stub`；自动 stub 仅剩 `sceShaccCgExt*`
- 输出：
  - `G:\下载\supercat-remake\catprobe.vpk`（TITLE_ID **SCPB00001**，“SuperCat Probe”）
  - `dist\catprobe.vpk`、`dist\stage\`（eboot.bin / param.sfo / catprobe.velf）

### 测试方法
1. 把 `G:\下载\supercat-remake\catprobe.vpk` 弄到 PSV（VitaShell 安装/运行）
2. 等 20 秒左右
3. 把卡插回电脑，读 `E:\data\catprobe\log.txt`

### 已看到的现象
- **Vita3K（psv\03_工具与软件\Vita3K模拟器，数据在 psv\03_工具与软件\Vita3K数据）**：
  - 能跑起来：shark_init=0、vglInit 完成、clear v2 ready=1、`clear v2 active=1`
  - 但在 v2 clear 的 draw 时模拟器崩溃：
    `get_matching_mapping: Could not find matching mapped buffer for vertex stream`
    `Buffer at address 0x0 is not mapped` → EXCEPTION_ACCESS_VIOLATION
  - 旧 soloader eboot 在模拟器里也是同一处崩，说明这是 Vita3K 的局限，
    不能拿它当对照。**需要真机结果。**
  - 注意：Vita3K 的 ux0 在 `G:\文档\deepseek-harness\default-workspace\psv\03_工具与软件\Vita3K数据\ux0`（不是 %APPDATA%）
- **真机**：待测（下一步）。

## 素材（全在 `..\旧移植\dist\ux0_data\supercat\assets\`）
- 796 png / 63 plist / 210 tmx / 199 jsc / 155 mp3 / 311 ccbi / 6 ttf / 53 js / 2 json
- 真关卡样例 `map243.tmx`：250×50，tileset forest 70×70，图层
  mainBG/main/extra_coin/extra_path/extra_block/.../dangerous，
  对象层 objConfig/triggerConfig/coinList1
- 关卡数据完整；缺的只有逻辑源码（jsc 字节码，需要重写逻辑）

## 后续（probe 若能出图）
1. TMX 解析（base64+gzip）→ 画 main 层 + 相机
2. 玩家精灵：左右/跳跃/重力/tile 碰撞
3. 金币、掉坑重生、到终点过关、HUD

## 2026-12-21 晚间第二批进展

### 修掉的两处真 bug（在 probe / demo 共用的 viteGL 源码里）
1. **tests.c update_scissor_test()**：每个场景开始（dirty_scissor_state）都会提交
   sceGxmDrawPrecomputed(clear_draw_state)，但本固件上 stock clear program patch 失败
   → NULL_PROGRAM。Vita3K 直接崩；真机可能因此整批 GPU 命令失效（**很可能是此前
   所有“GPU不写像素”的根因**）。修法：scissor test 未启用时直接 return，不再碰
   stencil/clear 的那套老程序。
2. **demo 的 draw_dyn() 参数错误**（我写的）：把顶点数当 quad 数（6*4=24 索引），
   g_dyn 只有 64 个顶点而金币要 120 → 越界。改为 draw_dyn(nq / 4)，g_dyn 扩到 512。

修完后 **Vita3K 里 demo 连续跑 4000+ 帧不崩**（之前 1 帧死）。

### 现在的素材/代码（src\main.c）
- 直接加载 app0:/data/level0.bin（map100：225×47，tile 64，tileset forest2 700×980，
  8 层：mainBG/main/mask/mask2/mask3/extra_lift/extra_area1/dangerous，196 objects）
- 贴图：forest2.rgba（2.7MB）、cat_strip.rgba（PlayerHuman 31 帧：8 idle + 17 run + 6 jump，
  每帧 80×88）；都由 tools/build_level.py 离线生成
- 渲染：GLES2 一个 shader（uniform u_cam / u_tint / u_texmix）：
  mainBG+main 共 3627 个 tile 的静态 VBO 一次 glDrawElements（21762 索引）；
  玩家精灵动态 quad（按 on_ground/速度切帧）；金币画黄色方块；过关画绿块
- 物理：SPD 210 px/s、GRAV 1500、JUMPV 620，AABB 碰撞（main 层非 0 = 实体），
  dangerous 层/掉出地图 → 回出生点；金币 30 个（接触收集）；到 x>W*64-80 过关
- 输入：十字键左右、✕ 跳（SELECT 退出）
- 日志：ux0:data/supercat-demo/log.txt（每 300 帧写一次位置）

### 产物
- G:\下载\supercat-remake\catprobe.vpk（372,290 B，SCPB00001）— 只清屏的探针
- G:\下载\supercat-remake\supercat-demo.vpk（527,424 B，SCAT00001）— 关卡 demo
- 构建：src\build_demo.py（复用 probe\build 的 viteGL .o），	ools\build_level.py

### Vita3K 结论（不能当像素判据）
- demo 跑得起来、无崩溃
- **px_nz0/1/2 全是 0**；窗口截图纯黑（但 GDI 截 Vulkan 窗口本来就是黑的，不可信）
- Vita3K 的 fbo 画到 Vulkan texture，guest 内存里的 color surface 不一定回写 →
  px_nz=0 不能证明真机也黑
- 所以：**现在必须真机测 supercat-demo.vpk**
- 若真机还是黑：下一个嫌疑是 viteGL 的 GL 路径本身（非 shader 问题）：
  试纯 glDrawArrays+无 uniform 的三角形；或回到直接 GXM 路径画（绕过 viteGL）

## 2026-12-21 21:0x round 2

- 发现上一轮遗留：gxm.c 的 BeginScene 同步对象还停留在 NULL 实验值 → 已恢复
  gxm_sync_objects[gxm_back_buffer_index]（vendor 原版一致），重编 probe/demo。
- Vita3K 怎么截到窗口：窗口最小化时先 CUA window.show()；其他窗口挡着时
  用 Win32 SetWindowPos(hwnd, HWND_TOPMOST, ...) 置顶，再
  Graphics.CopyFromScreen(bounds) 抓屏（CUA getScreenshot 对 Vulkan 是黑的）。
  窗口句柄 = CUA getWindows 的 windowId（十进制）。
- 置顶截屏确认：**Vita3K 里 demo 画面也是黑的**。
- 在 demo 里加过“第 200 帧 CPU 把三块颜色表面填洋红”→ 模拟器里屏幕仍然黑 →
  Vita3K 的显示不走 guest 内存（填色不反映）；已把这段调试代码删掉。
- 拿 hoshi-reel-demo 的 VPK 做基线：Vita3K 里启动即崩溃(0x460000000) →
  该模拟器对 homebrew 不可靠，不能作为“能显示”的判据。
- 最终产物：supercat-demo.vpk 527,626 B（SCAT00001），catprobe.vpk 372,420 B。
- **结论：下一步只能等真机测 supercat-demo.vpk**。

## round 3 (2026-12-21 ~21:0x)
- 卡已插入 PC（E:）——把 VPK 拷到卡根目录 E:\supercat-demo.vpk / E:\catprobe.vpk
- 参考 vendor/vitaGL-master/samples/glesgear（自定义 GLSL 样本）：它用
  client-side 数组 + glDrawArrays（glBindAttribLocation 0/1、glVertexAttribPointer
  + glEnableVertexAttribArray、glUseProgram），不用 VBO。
- 把 demo 的 draw_static/draw_dyn 改成 client-side 数组（set_attrs(base) 带指针，
  不再 glGenBuffers/glBindBuffer），重新构建，Vita3K 里仍黑。
- Vita3K 窗口被 Chrome/微信等盖住，置顶无效 → 把窗口移到屏幕顶部/第二显示器截
  可见部分，或 PrintWindow(2)（PrintWindow 截图对 Vulkan 永远是黑）。
- 结论仍一样：Vita3K 不足为凭，等真机结果。

## round 6-7 (2026-12-21 ~21:1x)
- 真机日志已拿到（E:\\data\\supercat-demo\\log.txt）：demo 跑到 frame=300+，
  elemdraw rc=0（21762 与 6 两个批次），px_nz 恒 0，display cb/setframebuf rc=0
  → 与旧加载器版相同的症状（跑起来、绘制被接受、无像素）。
- 真机 catprobe 日志：shark_init=0、clear v2 ready=1、viewport applied in scene=480，
  px_nz 0。
- 做了两个新对照包（在 G:\\下载\\supercat-remake\\ 与 dist 里）：
  * triprobe.vpk (SCPT00001) — 无 uniform/无纹理 GLSL 三角形（蓝底+黄三角）
  * ffpprobe.vpk (SCPF00001) — 固定管线 FFP（glOrtho+glVertexPointer+glColorPointer）
    像 samples/draw_elements；若它能画而 GLSL 不行 → 问题在 GLSL 翻译路径
- 已把 triprobe.vpk 和新版 supercat-demo.vpk 拷到卡根目录（E:\\triprobe.vpk 等）
  等用户测试；新 demo 是 client-side 数组版本。
- Vita3K 截图仍被其他窗口挡住，不可靠；不再投入。

## round 10-11 (2026-12-21 21:1x-21:2x): bare-GXM control
- 用 vendor/vitaGL-master（未打补丁）重编 triprobe：能跑但 GL link=0（版本不同，不可用）
- 下载第三方 GXM 示例 FirebirdTA01/Vita3D_Sample_cpp（vendor_gxm/），
  用我们的 vitaSDK 编成 vendor_gxm/stage/... → G:\\下载\\supercat-remake\\gxm_sample.vpk
  (TITLE_ID GXMT00001, 450,648 B)。它完全不经过 viteGL / 不用 shacccg：
  自带预编译 GXP shader + sceGxm 全套初始化（Graphics.cpp）。
  构建脚本 vendor_gxm/build_sample.py（把 -lSceKernel_stub 换成
  SceKernelThreadMgr/Sysmem/Iofilemgr/KernelModulemgr 的 stub）。
- 若它在真机能出三角形 → 裸 GXM 可用 → 用裸 GXM 做 2D 渲染重做 demo。
- 若它也黑 → 问题在环境/固件层。

## 2026-12-21 21:2x  BREAKTHROUGH: bare GXM works on real hardware
- 用户实测 gxm_sample.vpk（第三方 Vita3D GXM 示例）→ 旋转三角形可见 → 裸 GXM 在真机 OK！
- 结论：问题在 viteGL 层（不是硬件/GXM）。
- 新路线：裸 GXM 2D 渲染器。
  * vendor_gxm/game2d/shaders/vert2d.cg + frag2d.cg（psp2cgc 编译 → vert2d.gxp/frag2d.gxp）
  * vendor_gxm/game2d/main.cpp：复用样例 Graphics.cpp/h（GXM 初始化/渲染目标/显示队列），
    添加 getGxmContext / patcherCreateFragmentProgramBlend（alpha 混合）到 Graphics 类。
  * 着色器：顶点=clip-space 透传；片元=tex2D*u_tint。顶点 16 字节 (x,y,u,v)，
    复用样例的 GXM_BASIC_INDEX_16BIT stream（stride 16）属性 a_position/a_uv。
  * 纹理：allocGraphicsMem(CDRAM) + sceGxmTextureInitLinear(U8U8U8U8_ABGR) + linear filter
  * 顶点/索引缓冲：allocGraphicsMem(RW_UNCACHE)（**uid 参数不能传 NULL**，allocGraphicsMem 会 *uid=）
  * 逻辑：移植自 viteGL 版 demo（关卡/物理/金币/过关一致）
  * build: vendor_gxm/game2d/build_game2d.py → G:\\下载\\supercat-remake\\supercat-gxm.vpk（GXMG00001）
- **Vita3K 里已能渲染出关卡画面（截图见 data/_v3k_gxm_demo.png）**：tiles + 角色都在。
  之前 Vita3K 的 black 是 viteGL 问题（不是模拟器限制）！
- 已拷 E:\\supercat-gxm.vpk 给真机测试。

## 2026-12-21 21:3x  tileset 需要宽度对齐
- 真机截图：斜条纹、黑缝 → 和 Vita3K 一致。
- 原 forest2.png 700x980（无问题的原图）；linear GXM 纹理直接 700 宽有 artifact。
- 解决：tileset 补到 1024 宽（右侧透明列，UV 按 1024 算）→ Vita3K 截图干净了。
  data/forest2_1024.rgba (1024x980 RGBA, 4,014,080 B)，main.cpp TS_W=1024。
  链接 path 改成 app0:/data/forest2_1024.rgba；build_game2d.py 复制该文件。
- cat_strip 2480 宽目前看着 OK（可能也要注意对齐）。
- 背景色问题：clearScreen(0xFF403020) 在最新截图里成了黑（早先截图是深蓝），待查；
  可能和 clearScreen 的 CPU 写 / back buffer 有关，暂不影响。
- 更新了 G:\\下载\\supercat-remake\\supercat-gxm.vpk 并覆盖 E:\\supercat-gxm.vpk。
- 截图来源：E:\\picture\\SCREENSHOT\\SuperCat GXM\\*.bmp（隐藏系统目录，需要 -Force 才能看到；
  见 psv\05_文档资料\\PSV截图路径与查看说明.md）

## 2026-12-21 21:4x  level background added
- map100 的 TMX 属性 bg = lyBG5_1 → 原版背景图 res/lyBG5_1.png (1136x768 粉蓝渐变天空)
- 生成 data/bg751.rgba：补宽到 1152（64 对齐），片元着色器 tint=白
- main.cpp：g_tex_bg + 全屏 quad（用 g_verts 最后一格 MAXQ-1 的索引画在最前）
- Vita3K 截图验证：粉色天空 + 蓝色波浪 + 地砖 + 角色 都正常。
- VPK 1,048,266 B → 已拷 E:\\supercat-gxm.vpk。

## 2026-12-21 21:4x  demo complete (bare GXM)
- 金币：原版 item_coin_frames.png 的 Coin_small (64x64) → data/coin.rgba (64x64)，
  画 40x40，中心对齐金币对象；碰到收集（g_coin_got+g_coins）。Vita3K 截图确认金币精灵可见。
- 敌人：objConfig 的 7 个 enemy；Bee.png 的 Role_fly2_shenti 帧 (80x50) → data/bee.rgba (128x64，补宽对齐)，
  画 80x50 底边在对象点；碰撞 → respawn。Vita3K 截图确认可见（青色小怪）。
- 背景比例：改为等比覆盖（x -1..1，y ±1.193），不再拉伸变形。
- 过关：g_state=1 时画绿色叠层（临时强制验证过可见）；真触发是 px > W*64-80。
- 调试相机/强制过关的临时代码已删除；默认出生点 800,2368。
- 最终 VPK 1,052,555 B → G:\\下载\\supercat-remake\\supercat-gxm.vpk 和 E:\\supercat-gxm.vpk
- 操作：十字键左右，✕ 跳，SELECT 退出。

## 2026-12-21 21:5x  jump frames flipped + dangerous layer
- dangerous layer: not hazards (半透明箭头/红条 marking) → 已停用其 k=死 判定
  (if (0 && g_danger))，只保留掉出地图 → 重生。
- 跳跃帧上下翻：PlayerHuman.plist 中 rotated=True 的帧（jumpup_0002/4/6）旋转方向错：
  build_level.py 的 .rotate(-90, expand=True) → .rotate(90, expand=True)，重新生成 cat_strip。
  现在 6 帧跳跃都是正立的。重建 game2d VPK 并拷到卡。

## 2026-12-21 21:5x  walk jitter / blur / left facing
- 走路抽搐+模糊：之前每帧裁完单独居中（各帧 sourceColorRect x 20..25、宽 52..62 不同）→ 抖动；
  线性过滤 → 模糊。
  修：build_level.py 玩家条带改为用 sourceSize 100x150 画布 + sourceColorRect 定位（对齐原版），
  条带宽 3104 (3100 补到 16 的倍数)；main.cpp PL_FW=100 PL_FH=150 PL_STRIP_W=3104，
  角色纹理 min/mag filter 改 POINT（NEAREST），绘制 y 偏移 +9。
- 向左走背影/倒退：face_left 只更新了，绘制没翻转。修：u0/u1 在 face_left 时互换。
- VPK 1,052,939 B → 已拷 E:\\supercat-gxm.vpk。

## 2026-12-21 22:0x  animation time-based; enemy sprite removed
- 动画改用 dt：anim_t(float 秒) += dt；run 12fps, jump 10fps, idle 6fps（之前按帧计数会随帧率乱跳）。
  日志加了 ms 时间戳 t=（用于量真机帧率）。
- 敌人：发现 main 层在每个 enemy 位置本来就有怪物图 tiles (111=橙色方脸怪; 113/115=另一-type)，
  5/7 位置与 enemy 对象完全对应。我之前叠画的 Bee 身体帧（无翅膀）是错的 → 已删除绘制，碰撞保留。
  怪物长相=原版 main 层 tile。
- VPK 1,052,279 B → E:\\supercat-gxm.vpk。

## 2026-12-21 22:0x  root cause of the twitch: on_ground flapped every other frame
- 真机日志时间戳：frame 120 t=2060 ... frame 180 t=3061 -> 60.0 fps 实测。
- **抽搐原因**：站立/奔跑时 vy=GRAV*dt 每帧让 py 增加 ~0.4px，overlap 检查 y1=py-1 落到上一行（空行）
  → no overlap → else if (vy>0) on_ground=0；下一帧又落回并 on_ground=1。
  即 on_ground 隔帧 true/false → 在 run 帧和 jump 帧之间来回切 → 抽搐。
  修：碰撞处理后 if (vy >= 0) on_ground = overlap_solid(px-PW/2, py, px+PW/2, py+1);（用脚下 1px 探测）
- 另外上次把 idle 动画打开后发现用的 huxi2 是“弹吉他”90 帧动画（隔 12 帧抽 8 帧含吉他）
  → 改为 huxi（3 帧：站/呼吸/眨眼）。条带 26 帧：idle 3 + run 17 + jump 6；
  PL_FW 100, PL_STRIP_W 2608, PL_IDLE_N 3, PL_RUN0 3, PL_JUMP0 20。
- VPK 1,045,097 B → E:\\supercat-gxm.vpk。

## 2026-12-21 22:2x  MULTI-LEVEL: level0=map100, level1=map101
- blink: idle frame: 4s cycle, ph>3.72 用 blink 帧(2), 其余 ph*1.1 & 1 → 0/1 呼吸交替 (约 1.1 次/秒? no: &1 交替)
- tools/build_multi.py：生成 level{i}.bin (SCLV) / tiles{i}.rgba (700→1024 padded) / bg{i}.rgba (1136→1152 padded)
  level0 map100 forest2.png + lyBG5_1 ; level1 map101 forest3.png + lyBG3 (同 1136x768)
- main.cpp：NLEV=2；load_level_index(idx)；每关 layer 白名单
    level0: mainBG,main ; level1: background,main,formattedLayer,mask,grass
  Obj 加 name 字段（AddItem name=coin → 金币；map101 4 个 AddItem coin，无 '' 金币）。
  StageOver 对象 → 过关矩形（map101 6 个在 x13760,y1408..1728 → rect 13760..13824,1338..1728）；
  map100 无 StageOver → 仍用右边缘 px > W*64-80。g_state==1 时按 ✕ → load_level_index(g_li+1)。
- **culling**：build_tiles 只画相机可见范围 (tx0..tx1,ty0..ty1)。（不裁剪的话 level1 每帧 ~2.8 万 quad 爆掉 4200 的顶点缓冲 → 画面乱成图集网格）
- 验证：Vita3K level0 正常；临时 load_level_index(1) 截图 → level1 正常（草地/紫背景/管道柱）。
- VPK 1,759,531 B → E:\\supercat-gxm.vpk。

## 2026-12-21 22:3x  STOMP + original-asset level select menu
- **原则（用户明确要求）**：整个工程尽量还原原版——能用原版素材/行为的地方一律用原版的，不要自创 UI/美术。
- 踩怪：敌人 box = [x, x+64] x [y-64, y]（就是 main 层那个 64 px 的 monster tile）。
  玩家下落且脚在 enemy 顶部 2px 内 → stomp：g_enemy_dead[i]=1，把 main 层该 tile 清 0（怪物消失），
  vy = -JUMPV*0.75 弹起；其他方向接触 → respawn。验证 map100 的 7 只 + map101 的 16 只都有对应 main tile。
- 选关菜单：最初自制的圆形数字徽章被用户批评“要还原原版”。改为用原版 LevelCell 素材：
  tools/build_menu.py → data/menu_atlas.rgba (512x128)：
    (0,0) btn_level_normal 110x110 ; (112,0) btn_level_now ; (224,0) btn_level_lock ;
    (336,0)/(424,0) 数字 1/2：用原版 pxll.ttf（LevelCell 的 lbLevelNo 就是 CCLabelTTF pxll.ttf）渲染成白字。
  main.cpp: g_tex_menu；菜单背景用当前关 bg（g_tex_bg），每关一个 110x110 菱形按钮：
    选中 → btn_level_now（点阵菱形），未选中 → btn_level_normal。左右切换，✕ 进入。
  注：原版 lyLevelSelect.ccbi 里还有能量条/商店/世界分类等（二进制 ccbi，未解码）暂未还原。
- VPK 1,762,195 B → G:\\下载\\supercat-remake\\supercat-gxm.vpk

## 2026-12-21 22:4x  map100 dropped -> map101 becomes level 1
- 用户要求删掉最早用来验证渲染的 map100，把 map101 变成第 1 关。
- tools/build_multi.py LEVELS=["map101"] → level0.bin/tiles0.rgba(forest3 1024x980)/bg0.rgba(lyBG3 1152x768)
- main.cpp: NLEV 1; g_layer_set={{background,main,formattedLayer,mask,grass}}; g_layer_cnt={5}
- build_game2d.py data only: level0.bin tiles0.rgba bg0.rgba cat_strip.rgba coin.rgba menu_atlas.rgba
- VPK 1,188,160 B.
- 世界数据线索（levelData.jsc 字符串）: categories: OVERTURE(level_image_mid_0), SOFTLIGHT(1), RAINFALL(2),
  SUNWIND(3), DREAMLAND(4), SNOWFLAKE(5), OLDTIME(Child), AUTUMNIGHT(autumn), HALLOWEEN(halloween), DISCORUN(thanks),
  每类有 title/idx/beginLevel/levelCount/unlockStar/bgUnlock/bgColor1/bgColor2 等。
  LStrings 里有 OVERTURE/RAINFALL/SUNWIND/DREAMLAND/SOFTLIGHT/SNOWFLAKE 的本地化.

## 2026-12-21 22:4x  AVATAR SELECT (all 16 from start) + title/world/pause/keys
- 原版默认角色是 Cat（PlayerCat 白猫）；PlayerHuman 是 Kevo（绿头发）。
- 16 个角色映射：Cat=PlayerCat, Kevo=PlayerHuman, Girl=Player_Girl, Tiny=Player_J, Marvin=Player_Marvin,
  Cop=Player_TiaoZi, Space=Player_NASA, bear=Player_Beer, Vampire=Player_Dracula, Flash=Player_DaVinci,
  Android1=Player_Robot, MaNtIs=Player_M, Fox=Player_fox, Robbit=Player_Rabbit, Holloween5=PlayerSkeleton, Blast=Player_Blast
- tools/build_avatars.py -> data/av{0..15}.rgba (2608x150: idle3+run17+jump6) + av_heads.rgba (768x192: hero_head_* 90x90).
- main.cpp: load_avatar(i) 复用一块 CDRAM 重设 g_tex_cat；g_tex_heads；选关界面底部16头像，左右切换，选中亮其余灰。
- 标题页/世界分类/暂停(START)/按键(○确认·跳，✕返回·技能占位) 已加；暂停暗化遮罩在模拟器只盖一半已暂时去掉。
- 最终 VPK 1,734,846 B -> G:\下载\supercat-remake\supercat-gxm.vpk，已拷 E:\supercat-gxm.vpk

## 2026-12-21 22:5x  separate AVATAR select screen
- tools/build_avscreen.py -> data/avscreen.rgba (1024x1024): "A V A T A R" title (Novecento wide 44),
  16 hero_show_*.png (80x100), 16 name labels, btn_ava_buy_selected (card), btn_close, btn_ava_buy_owned
  -> vendor_gxm/game2d/avscreen_rects.h (AVS_R[36], AVS_TITLE/AVS_SHOW0../AVS_NAME0../AVS_CARD)
- main.cpp: g_menu==3 = AVATAR screen; g_avsel; 方向键移动(4x4), ○ 选定(load_avatar + 回选关), ✕ 返回；
  选关界面右上角显示 头图标 + AVATAR 按钮，按 △(TRIANGLE) 进入；原先底部的头像栏已移除。
- 最终 VPK 1,772,019 B -> G:\下载\supercat-remake\supercat-gxm.vpk / E:\supercat-gxm.vpk

## 2026-12-21 22:5x  touch input + on-screen hint lines
- tools/build_hints.py -> data/hints.rgba (1024x128): 4 hint lines (Clear Sans Medium 22):
  TITLE "CIRCLE / TAP - START", SELECT "CIRCLE PLAY CROSS BACK TRIANGLE AVATAR TAP TO SELECT",
  AVATAR "CIRCLE SELECT CROSS BACK (TAP AN AVATAR)", PAUSE "CIRCLE RESUME CROSS BACK"(unused yet)
- main.cpp: #include <psp2/touch.h>; LIBS += -lSceTouch_stub; sceTouchSetSamplingState(FRONT,START);
  每帧 sceTouchPeek -> g_tap (边缘触发, x/2,y/2 到 960x544 坐标)。
  标题: 任意触摸 -> 选关。选关: 点关卡菱形(470..600,190..320) -> 进关；点 AVATAR 区域(620..800,16..84) -> 角色菜单。
  AVATAR 界面: 点某格(4x4, 每格 160x112, 图 80x100 at (185+col*160, 64+row*112)) 即选该角色回选关。
- 提示行已画在三个界面底部（quad_hint 用 g_tex_hints）。
- VPK 1,782,898 B。

## 2026-12-21 22:5x  fixes: sticky key repeat / green card / Blast idle size / grass collision
- 菜单按键改边缘触发：新增 g_prevbtn、pbtn = pad.buttons & ~g_prevbtn（曾被批量替换写坏成 pbtn=pbtn&…，已修）。
- AVATAR 屏去掉原版绿色勾选卡（AVS_CARD）；未选角色 tint 0.45 灰、选中的再画一次白色。
  hint 行缩小到 0.72 放左下，避免与角色名重叠。
- Blast（黑紫猫）idle 帧原来从 huxi3(87x83) 取 → 被缩放到 100 宽显大。build_avatars.py 加 std(): 优先 sourceSize==100x150 的帧；
  Player_Blast huxi → 5 帧 100x150。
- map101 的 grass 层 49 个 tile 没有 main 层 → 视觉绿色但 tile_solid 判空 → 掉下去。
  修：tile_solid 也把 grass 层算实体（g_grass=find_layer("grass")）。

## 2026-12-21 23:0x  BGM (original bgm_5.mp3) via sceAudioOut thread
- ffmpeg (psv-theme-tool/tools/ffmpeg.exe) 把 res/bgm_5.mp3 -> data/bgm0.pcm (22050Hz mono s16le, 819120 B, 18.6s)
  选 bgm_5：map100 的 bgm 属性是 bgm_5，map101 无 bgm（原版大概率沿用上一首）。
- main.cpp: bgm_thread：sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM,1024,22050,MONO) 循环 sceAudioOutOutput 1024 帧（2048 B）;
  sceKernelCreateThread("bgm", ..., 0x10000100, 0x10000, 0, 0, NULL) + sceKernelStartThread；
  LIBS += -lSceAudio_stub。VPK 2,531,044 B。
- 第一关「完整机制」还没做：12 个 platform（移动平台路径串）、ForceMove、CameraYFreeze、DeadZone、ShowMask/HideMask 未实现。

## 2026-12-21 23:1x  map101 full mechanisms + hide numbered badge markers
- platform x12: 解析 name 路径串 ((dx,dy)/[dx,dy] 相对偏移格)，匀速 70px/s 沿路径循环；block_move_1..6.png 作贴图 (blockmove.rgba 384x64)；
  w/h*64 为尺寸(默认64)，col/row 铺图；玩家可站上平台并被带走（g_on_plat，平台 dx/dy 转移）。
- DeadZone x6：接近(48,80) → respawn。CameraYFreeze x6：接近(140px) 冻结 camy。
  ShowMask x10 / HideMask x5：接近(40,100) → g_mask_show=1/0（build_tiles 初始不画 mask 层）。
  ForceMove x2：接近(100,80) → 强制向右。
- 数字徽章: formattedLayer 的 gid 101/102 (数字1/2 的原版图块) x24 是标记，原版脚本从没引用 formattedLayer → 视为编辑器标记不画；
  build_tiles 里跳过 gid 101..106。
- VPK …（已拷卡）
