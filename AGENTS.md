# Tread 项目记忆（DSH 版）

> 工作区根 `AGENTS.md`，DSH 首次请求自动注入。只放硬规则 + 索引；细节用 read 打开 `memory/<名>.md` 或 `document/<n>_*.md` 看原文。
> 与之冲突时以新证据和 `document/` 记录为准，回来订正本文件。记忆截至 2026-10-17，进度截至 2026-11-29。

---

## 1. 项目与本机事实

- **Tread**：巨物棋类 PvP（4 人 / 12 回合）的 **UE 5.8 重制**，从旧 Unity 工程移植。非商业同人作品。
- 工作区 `E:\AI\Tread\Tread`；引擎 `G:\epicgame\UE_5.8`；**git 已启用**（分支制工作流）；控制台编码 GBK。
- 资产脚本全在 `Tools/`（编辑器 Python 入口 `Tools/ue_run.py`）；文档 `document/`（编号制，索引 `100_DOCUMENT_INDEX.md`）；产物 `Saved/`。
- 名册 112 = 100 个 VRM + `mmd_12/` 里 12 个 MMD。

## 2. 硬规则（每次动手前过一遍）

1. **只读源头**：旧 Unity `F:\AI\workbuddy\GiantessAutoChess`、参考图、模型目录、GP 导出 `0614/gp_extract` 一律不改；要改先复制到 `Saved/Staging/`。
2. **资产只能脚本生成**：所有 UE 资产/关卡/材质必须来自 `Tools/` 下可重复执行的脚本或编辑器操作，**绝不手改** `.uasset`/`.umap`。
3. **动画不许手 K**：所有帧来自 GP PSA 数据；Unity 导出的 `A_Clukay_*` 已废弃。
4. **语言**：回复用中文；`document/` 文档用中文；代码注释用英文。
5. **文档编号**：新建前先 Glob `document/15*.md` 找空号（别的会话在用号），再更新 `100_DOCUMENT_INDEX.md`。**当前下一个空号 252**。每号一句话见索引文件，不在此重复。
6. **别动用户的编辑器**：不许自己关闭用户打开的编辑器；要重建（`UnrealEditor-Tread.dll` 被占用）先问且先查脏包。重启编辑器由用户手动做。
7. **每阶段要证据**：以截图 + `Saved/` 下 JSON 报告收尾，验收看**关节角度/差分图**，不看包络。

## 3. 坑速查（细节在 `memory/<名>.md`）

### 测量 / 截图
- `CaptureViewport` 不画 PIE 运行时 Actor → 用 `HighResShot`；判组件画没画用显示/隐藏两张**差分**（差前先 `slomo 0`）。→ `tread-viewport-capture-lies.md`
- `HighResShot` 不含 UMG；看 UI 只能 `shot showui`，**必须不冻结时发**（冻结发会挂起后在 D3D12 回读越界崩编辑器）；它截整个编辑器窗（≈1361×774，视口缩放 0.554），非 1920×1080；冻结 UI 用控件测试钩子（如 `FreezeTransitionForTest`）。→ `tread-shot-showui-crash.md`
- UE Python 结构体赋值是**别名不是拷贝**：改副本先 `.copy()`，否则连源一起改（曾把碎片缩到 1% 测出假帧率）。→ `tread-unreal-python-struct-aliasing.md`
- 只量骨骼不量蒙皮必漏（根骨缩放/retarget pose/D 骨都是"骨骼正常画面不对"）；验收要 PIE 同帧源/目标并排图。
- **GPU 挂起先看 Aftermath `Status`**：`PageFault/AddressTranslationError` ≠ TDR，减几何/加页池没用。M6（207）与华沙放巨人（210）同根因：Lumen 异步计算队列上 VSM 的 Nanite 剔除着色器读未映射地址；`r.Lumen.AsyncCompute=0` 有效（华沙 4/16→0/8 不掉帧）。统计用 `run_facility_test.py --repeat N` / `run_warsaw_capture.py --repeat N`（每局独立 `-abslog`，别读 `Tread.log`）；未 cook 大关卡加 `-TreadPerfWarmup=40`。→ `tread-gpu-hang-lumen-async.md`
- **断电时测帧率骗人**：断电期华沙锁 30 fps，复电后 130 fps；测性能前确认接电源。→ `tread-perf-power-state.md`

### 重定向 / 骨架
- 重定向器建完立刻 `auto_align_all_bones(TARGET, CHAIN_TO_CHAIN)` 对齐 target retarget pose，否则手臂反 ~100° 而缩放全 1。→ `tread-retarget-pose-align.md`
- MMD 腿蒙皮**只挂 `足D/ひざD/足首D`**（原骨权重 0），GP 源也只驱动 D 骨；**腿链两侧都接 D 骨**。→ `tread-mmd-dbone-skin.md`
- 单条髋→踝 FK 链丢膝弯；腿拆 Thigh/Shin/Foot，源用 `IK_Clukay416_LegSplit`（`IK_Clukay416` 别动，12 个重定向器在用）；swing 量大腿。→ `tread-retarget-leg-split.md`
- Blender 导出烘朝向/缩放进几何：MMD +Y/英雄 -Y（导出 `--yaw 180`）；根骨缩放 100 会被重定向写成 1（整人 1~2 cm）。UE 侧重导 `--reimport`。→ `tread-mmd-facing.md`、`tread-mmd-root-scale.md`
- **不要"删了再建" IK Rig/Retargeter**：被引用的一删下次操作崩编辑器；已加载资产 `delete_asset` 静默失败（返回 True 文件还在）；一律"取回+原地重配"。→ `tread-editor-ikrig-crash.md`
- 跨骨架 180° 偏航：手臂越到身体另一侧（腿没事）；修法是轨道上 `Rz(180°)` 刚性旋转，**不是镜像**；别在手腕做 180° roll（蒙皮打结）。→ `tread-retarget-180-yaw-arms.md`

### 编辑器稳定性
- **8 GB 显卡长批次 GPU 崩**（`CreateReservedResource`，缩略图场景 ~90 MB 不清）：小批次（`--limit 4-5`）+ `Tread.FlushThumbnailScenes` + 可续跑 + `nvidia-smi` 超 ~6300 MiB 停 + 请用户重启；单大 FBX 卡 20+ 分钟不算死。→ `tread-editor-vram-batch.md`
- `load_level` 必须**单独一次脚本调用**，那次别先拿世界引用，否则 `World Memory Leaks` fatal。→ `tread-editor-python-map-switch.md`
- `reload_packages` 对脏地图会让编辑器断开/崩；审查用临时地图（`Tools/m4/ue_mmd_lineup.py`→`Review_Lineup`）。
- **CodeBuddy MCP 审批门**：只有工作区 `.mcp.json` 声明的 server 被门控；用户级 `~/.codebuddy/mcp.json` 不门控直接连。门状态会话内粘滞，改完 `.mcp.json` 要重载窗口。→ `tread-codebuddy-mcp-config.md`

### 构建 / 运行
- Git Bash 把 `/Game/...` 改写成 `C:/Program Files/Git/Game/...`：设 `MSYS_NO_PATHCONV=1` 或用 pwsh runner。
- `UnrealEditor-Cmd -game` **退出码不可信**：判 `Saved/` JSON 报告的 `ok`/`namedChecks`。
- C4458（参数名遮蔽 AActor 成员如 `Owner`）在本模块是**硬错误**。
- **`TArray::Add(自己[0])` Development 下直接断言**（元素自引用，不依赖扩容）；`RemoveAt` 后用元素引用 = use-after-free；都先拷副本。→ `tread-tarray-removeat-aliasing.md`
- 字距：`MakeText` 不画 `LetterSpacing`，`FontMeasure` 也不计；必须 `MakeShapedText` + 同一整形序列在绘制缩放下测宽。→ `tread-slate-maketext-letterspacing.md`
- `ue_ui_style_check_pie.py` 编辑器最小化时拒绝运行，先 `ShowWindow(SW_RESTORE)`。

### PV 逐镜渲染
- **渲之前先确认打开的是哪张图**：`pv_render_shot.py` 不通地图，就在当前关卡渲；日志 `board decals ... (N)`，**N=24 华沙 / N=0 巴黎**——B 幕整体渲到巴黎就是这个坑。切图单独一次调用 `_load_level.py`。→ `tread-pv-shot-camera-rules.md`
- **蹲/跪/抓的巨女，贴地机位必然只剩腿**（华沙街区吃掉 20 m 以下）；要机位高 18–26 m、距离 100–131 m、aim_z 34–46。机位先 `pv_try_cam.py` 试单帧（7 s/个）再写回镜头表。→ `tread-pv-shot-camera-rules.md`
- 渲速差 10 倍：巴黎棋盘 0.47 s/帧，华沙带巨女+城市约 5 s/帧；估工期按华沙算。
- **后期只做编码**：`pv_post.py` 默认 `--grade/--grain/--haze/--mask` 全关，`scale`+`pad` 到 1080（几何不变，不拉伸 896→1080）。用户明确要求"仅用 UE 引擎自带画面"，别再默认开滤镜。
- **白模＝纹理没流送完**：流送只在编辑器 tick 之间做，同一阻塞调用里 capture 出灰模。先单独跑一次 `pv_v13_prewarm.py`（`prestream_textures(7200)` + force resident + 4 帧 capture），把 actor 留给编辑器 tick，下一次调用再渲。→ `tread-pv-native-look-pipeline.md`
- **显存泄漏在 RT**：每次 render 新建 `TextureRenderTarget2D` 会一路涨到 6.3 GB；按尺寸缓存 `_RT_CACHE` + 批间 `Tread.FlushThumbnailScenes` + `collect_garbage()`，回落 3.7–5.2 GB。
- **落脚锁定用"后滑速度"判支撑脚**，别用踝高（摆动脚落地前更低，会算出 6 s 走 193 m）；修正后滑移中位 1.89 cm/帧。
- 相机要"活"：`cam.keys`（样条 pos/aim/vfov）、`track`（跟巨人 gain/aim_gain）、`shake`、`impacts`、`roll`、`vfov_end`；`pv_v13_check.py` 不连编辑器也能判死镜头。→ `tread-pv-native-look-pipeline.md`

### 内容 / 美术
- 棋盘可读性：8×8 院子留空、楼放环里、落在 ±81 m 街道线；**烟囱必须长在多层厂房上**。**华沙例外**：写实、不做四合院，按地块建楼（188）。→ `tread-board-readability.md`
- 颜色贴图强制 `TC_DEFAULT+sRGB+TEXTUREGROUP_WORLD`，否则蓝紫基础色被判法线（BC5、B=0→黄绿）；`_D` 后缀不影响判断；`Tools/m4/fix_color_textures.py --check` 扫描。→ `tread-texture-normalmap-misdetect.md`
- 数值/契约以 Stronghold-Protocol 网页版为源（只取数据**不抄 GPL 代码**）；GP/GF2 版权、MMD 限"MMD-only"。→ `tread-stronghold-plan.md`
- 共面遮罩壳与底层共顶点深度相等不裁剪→整片盖黑（长离刘海）；NPR 主材质 `ShellLift` 朝相机推 0.05 cm。→ `tread-coplanar-masked-shell.md`
- Niagara 旧版包 5.8 加载无错但首次 spawn 才编译、期间不画；先 `-run=TreadVfxCompile` 重编保存，放大时扩固定包围盒。→ `tread-niagara-version-compile.md`

## 4. 当前进度（详情见 `document/<n>_*.md`）

| 号 | 主题 | 状态要点 |
|---|---|---|
| 251 | **玩家反馈：干员详情 / 盟约说明 / 隐秘关 / 晋升奖励** | 点场上干员看详情与装备；盟约详情 + 新手说明；前后排排带 + 血条数字 + 先打前排；装备卡全文；R12 后第 1 且层数 ≥ 799（用户定数，SP 为 >350）解锁 R13–15 隐秘关；三合一给调度中心 +1 阶三选一。M2 81/81、M1 31/31，截图 `Saved/Reports/T251/`。测试钩子 `-TreadM2Showcase=HIDDEN`、`-TreadHudOpen=unit|enemy|pact|guide`。详见 `document/251_*.md` |
| 250 | **PV 四角色终末地材质映射修复** | 四人 111 槽读回通过（96 Endfield / 13 源叠层 / 2 隐藏槽）；修正法线与属性图误用、虹膜/眼白、混合模式、旧参数误译，第三版近景对比 `Saved/PV_Render/v19_character_compare_remap_v3_20261127/contact_sheet.png`。当前为材质适配，参考视频画风完整复现、全片与性能未验收。详见 `document/250_*.md` |
| 249 | **PV v18 画质 + 终末地 Toon 移植交接** | 场景侧 v18 通道已接进 `pv_render_shot.py`（`pv_v18_quality.py` 每幕 PPV/太阳/天光/雾/云/NPR/烟 + Act I 侧前光、`pv_v18_water_tex.py` 新水面法线、`MI_W3_Water_PV`/`MI_W3_Leaves_PV`），五幕抽样已出；角色侧确认此前**未用终末地渲染**，41 个 `.ush` + 11 个母材质已按原包路径搬进 Tread 并编译通过，参数表与驱动源码事实已记录；**当日未完成项的后续**：实例、驱动、槽位挂载和四角色近景对比已执行，见 250；画风完整复现、全片重渲、30 fps 验收仍未完成。交接 `document/249_*.md` |
| 245 | **PV v17：真踩真碎 / 手打飞机 / UI 同屏** | 按用户四条意见：`ue_pv17_site_break.py` 把脚踩包络从真实合并网格切出（开洞楼+补片+碎块，V11 3 处 233 块 / V13 2 处 139 块，ISM 立面飞出）；V20 加双翼机按左腕骨骼 2.22 s 命中并爆炸（机体命中帧隐藏+火球+烟团身后坠落）；UI 改 `ue_pv17_ui_video.py` 黑底逐帧序列 + `pv_v16_post.py` `uiSeq` 亮度键合成（V24/V25/V27）；V21 移到王宫南翼真实屋顶只裂不碎（`M_PV_CrackDecal`）。重渲后三处“做了但看不见”已修：尘团改按楼顶 top_m 起爆（V13 树冠高，用 dust.z=17）、裂缝宽 0.5→1.2 m、火球 42→58 且 life 1.25。成片 `Saved/PV_Shots/Tread_PV_180s_v14.mp4`（175+5 s，八项验收全绿）。未解：ShowFlag 不稳定、BATTLE 可用段 ~3.5 s、碎块不堆高。交接 `document/245_*.md` |
| 244 | **PV v16：GP 式碎块 / 真实 UI / 片头签名** | 按用户六条意见：11 栋 W3_ 建筑用 `ue_pv16_building_chunks.py` 预切 59–130 块真墙片（保材质/顶点色），`ChunkBurst._spawn_precut()` 回放；修两处枢轴漂移（`_stage` 收尾二次回中、碎片云以落脚中心为基准）；`find_footfalls` 改取接触帧、`SFX_LEAD=0`；`ue_pv16_ui_capture.py` 独立 `-game` 截 1920×1080 PREPARE/BATTLE/RESULT，`pv_v16_post.py` 叠 UI 卡片（V24/V25/V27/V28）+ 签名（V01）。交接 `document/244_*.md`。未解：碎块堆偏平铺、V20 无落脚、音效单一、V27 近景块大、片尾 5 s、0.18 s 预裂未生效 |
| 243 | **PV v14/v15 成片（上一版基线）** | 34 镜五幕 175.0 s + 片尾 5.0 s = **180.000 s / 5400 帧 / 1920×1080 / 30 fps**（`Saved/PV_Shots/Tread_PV_180s_v14.mp4`，−13.8 LUFS / TP −2.8 dB，8 项验收全绿）。v15 修订四条用户意见：**去掉人声**（原"塌楼声"样本 `SW_SFX_building_stomp` 其实是台词，换 `SW_SFX_tread_footstep`）、**BGM 让脚步**（BGM −7 dB/侧链 −9 dB/样本提前 0.11 s，脚步比底层 +8.7 dB）、**飞艇关 Nanite**（`ue_pv15_air_nanite.py`）、**破坏改碎块**（`ChunkBurst` 4×3×3 网格，不做整栋换废墟）。管线入口 `pv_v13_{shots,check,prewarm,build,assemble}.py` + `make_audio_v14.py` + `ue_pv15_{debris_mat,air_nanite}.py`。未解：V20 镜头内无落脚、全片只有脚步一种音效、V27 近景碎块是方块、片尾仅 5 s |
| 242 | **PV v13 成片（上一版）** | 33 镜五幕 170.5 s + 片尾 9.5 s = **180.000 s / 4320 帧 / 1920×1080 / 24 fps / 满画幅**（`Saved/PV_Shots/Tread_PV_180s_v13.mp4`）。用户四条意见直击：**零后期**（`pv_post.py` 默认直通，只编码）、**无死镜头**（`pv_v13_check.py` 机器校验 staticShots=0，机位位移中位 85.1 m，v12 为 20/45 静止、28/45 不足 2.5 m）、**motionMean 24.4**（参考片 18.3/21.5/19.1，v12 为 5.63）、**单城一天**（`M2_Warsaw_PV`，DAY→GOLD→DUSK）+ 五幕字幕叙事。−14.0 LUFS / TP −2.8 dB，8 项验收全绿。管线入口：`pv_v13_{shots,check,prewarm,build,assemble}.py`。未解：低模地面/水面近景、地图无可破坏立面（`PVID_COUNT=0`）、军事道具只能远景 |
| 230 | **PV v8 成片（旧基线）** | 39 镜 180.000 s / 1080p24 / 2.143 / 双语字幕 / −13.7 LUFS，14 项机器验收全绿（**`Saved/PV_Shots/Tread_PV_180s_v10.mp4`**）。**发现两城混剪**：B1–B9 在巴黎棋盘、A2/A3/C/E 在华沙（判据＝渲染日志 `Cell_` 贴花 24=华沙 0=巴黎）；A1/A4 已重渲回华沙，B 幕保留巴黎。新增 `pv_assemble/make_credits/pv_audio/pv_verify/pv_try_cam/pv_build`。v10 另修军事资产材质（坦克全黑/列车白箱→平涂 drab，`ue_military_mats.py`）并给 `light_rig` 加镜头级 `fill_scale`。未解：全片统一地图、列车仍是低模方箱、C 幕无破坏烟尘 |
| 220 | PV 执行方案与当前交付 | 用户确认按 219 执行 24 镜/100 秒、1920×1080/24fps、无旁白；S02–S12 技术捕获完成但视觉待复拍；交接 `HANDOFF_PV_Production.md`，审计 `Saved/Reports/PV_FrontVisualAudit.json` |
| 217 | 第二批 NPR 角色 + PV 分镜（旧基线） | 珂莱塔/大卡/sparkle/Typhoeus/Elysia/CrimsonWeave/代理人/真红；旧 PV 108s/25 镜方案已由 219/220 更新 |
| 218 | UE5 PV 华沙街景与指定单栋破坏 | 48 栋完整楼/废墟配对、12 辆车/压毁车配对；Unreal MCP 实测单栋破坏、车辆变形、室内剖面；S09/S10 证据通过，仍未达到最终 3A 美术验收 |
| 216 | 角色 NPR 卡通材质 | 8 角色转换、长离亮度校准 202/154/64、12 回合实测 NPR 开销 1.8%、≥55 fps 未达标属 214 基线 |
| 215 | PV 导演策划案 | 另一会话 |
| 214 | 技能释放特效 + 帧率方案 | 剑击包 280 系统 5.8 重编、SkillVfx.json 映射、计数通过、尺寸待复验 |
| 213 | M6 L2 小镇 | 4 km/20 栋踩塌/108.3 fps/三节点对话/六截图已验收 |
| 212 | M6 L1 环线 | ~1.4 km 砾石环路/24 栋废料/walk=1/stomped=10/fp=250 m/134 fps/0 挂 |
| 211 | M6 搬运与托着走 | 掌心 IK/托举 305 m/货箱/沙袋打拳 |
| 210 | 华沙放巨人 GPU 挂起 | 与 207 同根因（Lumen 异步+VSM 页错误），M1 GameMode 内仅华沙关 Lumen 异步，4/16→0/8、交付 10 次 0 挂，已解 |
| 209 | M6 对话 B1–B3 动作重定向 | 13 个 A_M6_*/23 节点可用，手臂左右反已解 |
| 208 | M6 对话 | 24 节点导入/控制器/气泡 UI/B0 动作批 |
| 207 | M6 攀爬 GPU 挂起 | Lumen 异步+VSM 页错误，已解 |
| 206 | M6 沙袋区+巨人宿舍 | 踢袋/攀爬/精确停步 |
| 205 | 训练场走跑停示范 | E 示范/X 叫停 |
| 204 | M6 女漂走/跑/停 | 步频三档，拍板 0.32 Hz |
| 203 | 争夺区逐栋废墟 | |
| 202 | M6_Bureau 地图+西门 | 三设施×三态+碰撞寻路+第一人称玩家+运行时三态存档 |
| 201 | 争夺区逐栋拆分管线 | 119 栋 W3_D_*；重建关卡须跑 set_board_game_mode.py 改回 M1GameMode |
| 200 | 特勤处扩建计划 | 已拍板六项：附属区/宿舍爬绳/训练场/托着走/巨型吊袋/新做小镇 |
| 199 | 争夺区整块倒塌 | 不可交付已回滚，逐栋数据未就绪前别启用整块隐藏 |
| 198 | 华沙建筑破坏 | 立面局部破坏，103 734 块 ISM，2 m 网格索引 |
| 197 | 华沙 24 格棋盘 | 蓝/红地面标识，规则层仍 8×8 投影 |
| 196 | 电脑版接入华沙 | MapsToCook + `-TreadCampaign=2` 自动 OpenLevel + GameMode 运行时生成相机 |
| 195 | 常驻齿轮设置按钮 | STreadGearButton/Icon，PC+触摸共用 |
| 191 | 设置面板+Android | 画质/音量/FPS 开关；安卓触摸适配，内嵌 1.74 GB APK |
| 189 | 华沙棋盘 v3 | 写实+紧凑，320 776 ISM，100 m 巨人 131–182 px；放巨人首帧偶发 DEVICE_HUNG 接玩法前须解 |
| 188 | 第二关华沙写实棋盘 | 4.8 万栋/2 488 街块/2.6 万树，157 fps；未接玩法 |
| 187 | 准备 5 分钟+删语音+击杀镜头 | PreparationDurationSec=300（自测 30s） |
| 186 | 打包版单位模型消失 | 改按网格资产名识别 SK_Clukay416/U_Char_1 |
| 185 | 战役卡片+Esc 菜单 | DirectoriesToStageAsNonUFS=(Data)(Tread/Destruction) |
| 184 | 完整 Win64 打包 | bUseZenStore=False + DirectoriesToAlwaysCook=(/Game/Tread)；staged 2.03 GB |
| 183 | M0 TSR→TAA | 58.84→81.99 fps，1% low 39.08→72.21 |
| 177-178 | 音频验收/装备 proc 第二波 | 56/56 applied、40 件 proc、M2 63 判据 |
| 174-176 | 阿戈尔吞噬/装备 proc/三选一 | M2 判据增至 47-56 |
| 171,173 | 盟约机制+判据 | 五机制落地，M2 namedChecks 39→45 |
| 168-170 | 弹药/技力/HUD 面板 | 小队面板头像+血条+技力条+弹药 |
| 165-167 | P0 收口/盟约核查/技力系统 | AI 会下、M5 打包跑通、SP 系统 |
| 159-163 | 脚圈血条/建筑破坏/局部破坏 | 17 套碎片/踩踏破坏/承重级联/局部破坏 |
| 156-158 | UI 原型/迁移/战斗观感 | 玩家蓝敌人红，19 张 UI 全过 |
| 152-155 | M4 | 100 VRM 导入/重定向/头像立绘/战斗演出，PIE 验收 |

交接入口：`HANDOFF_M6_Dialogue_Actions.md`（手臂左右镜像，已解）/ `HANDOFF_Warsaw_Board_v3.md` / `HANDOFF_M4_Battle.md` / `HANDOFF_Battle_Visuals*.md`（已收口）。

## 5. 记忆索引（原文 `memory/`，26 条）

| 主题 | 一句话 | 文件 |
|---|---|---|
| UE 硬约束 | 只读源头/脚本生成/不手 K/中文 | `tread-ue-constraints.md` |
| 文档编号 | 下一空号 219（先 Glob） | `tread-doc-numbering.md` |
| UE4 动作包重定向 | 保留 `/Game/<包根>` 路径、748B 空壳换 `_v02`、两骨架差 180° | `tread-ue4-anim-pack-retarget.md` |
| M2 运行坑 | MSYS 路径改写、退出码不可信、DLL 锁、C4458 | `tread-m2-runtime-notes.md` |
| 切图崩溃 | `load_level` 单独一次调用 | `tread-editor-python-map-switch.md` |
| 棋盘可读性 | 院子留空、环内放楼、烟囱上房（华沙例外） | `tread-board-readability.md` |
| Stronghold 计划 | 数值契约来源；名册 112 | `tread-stronghold-plan.md` |
| 截图骗人 | CaptureViewport 不画 PIE Actor | `tread-viewport-capture-lies.md` |
| MMD 根骨缩放 | 缩放 100 被写成 1，整人 1~2 cm | `tread-mmd-root-scale.md` |
| 重定向姿势对齐 | 不对齐→手臂反 100° | `tread-retarget-pose-align.md` |
| IK Rig 崩溃 | 删被引用的 IK Rig 崩编辑器 | `tread-editor-ikrig-crash.md` |
| MMD D 骨蒙皮 | 腿蒙皮只在 D 骨 | `tread-mmd-dbone-skin.md` |
| MMD 朝向 | +Y/-Y，导出烘 yaw 180 | `tread-mmd-facing.md` |
| 显存批次 | 8 GB 卡长批次炸；小批次+FlushThumbnail | `tread-editor-vram-batch.md` |
| 腿链拆分 | 拆 Thigh/Shin/Foot，源 LegSplit | `tread-retarget-leg-split.md` |
| 法线贴图误判 | 蓝紫被判法线→黄绿 | `tread-texture-normalmap-misdetect.md` |
| showui 崩溃 | 冻结时发 showui 崩 | `tread-shot-showui-crash.md` |
| UI 风格迁移 | 已完成，玩家蓝/敌人红 | `tread-ui-style-prototype.md` |
| Slate 字距 | MakeText 不画 LetterSpacing | `tread-slate-maketext-letterspacing.md` |
| HUD 世界锚定 | 视口像素 vs 设计像素混用→挤到左上角 | `tread-hud-world-anchor-space.md` |
| TArray 自引用 | Add(自己[0]) Development 断言；先拷副本 | `tread-tarray-removeat-aliasing.md` |
| 夹具配板坑 | 配板消耗 RandomStream 换对手；RequestId 幂等 | `tread-battle-fixture-pitfalls.md` |
| 崩溃取证 | crash_exc.py 看寄存器 | `tread-crash-dump-tools.md` |
| 命令行导入坑 | Nanite 用途/双 sRGB 顶点色/焊汤/Nanite 池 | `tread-ue-commandlet-import-pitfalls.md` |
| 断电测帧率 | 断电锁 30 fps | `tread-perf-power-state.md` |
| GPU 挂起·Lumen 异步 | 关 Lumen 异步 0 挂 | `tread-gpu-hang-lumen-async.md` |
| Niagara 跨版本编译 | 先 TreadVfxCompile 重编 | `tread-niagara-version-compile.md` |
| UE Python 结构体别名 | Transform 赋值是别名 | `tread-unreal-python-struct-aliasing.md` |
| 共面遮罩壳 | ShellLift 推 0.05 cm | `tread-coplanar-masked-shell.md` |
| 跨骨架 180° 偏航 | 轨道上 Rz(180°) 不是镜像 | `tread-retarget-180-yaw-arms.md` |
| PV 镜头机位规则 | 先确认地图（Cell_ 24/0）；低姿态要更高更远；先试单帧 | `tread-pv-shot-camera-rules.md` |

## 6. MCP 与 skill

- **unreal-mcp**（`mcp__unreal-mcp__*`）：`list_toolsets`/`describe_toolset`/`call_tool` 三入口，**只在 UE 编辑器开着时可用**（`http://127.0.0.1:8000/mcp`）。先 `list_toolsets` 再 `describe_toolset` 拿 schema 再 `call_tool`。
- **blender**：本项目 Blender 操作优先走 `blender --background Tools/<script>.py`（headless，doc 132/142 即此法）；如需驱动用户开着的 Blender，用 `mcp__blender__execute_blender_code`（活 bpy）/`look`/`get_scene_info`。连不上查：Blender 没开/addon 没启用/端口被改；addon 旧了 `uvx mcp-for-blender install-addon`。
- **skill `procedura`**：程序化建模（OpenSCAD→`.obj`，分部件建）。产物 `.scad`/`.obj` 进 UE 仍须走 `Tools/` 脚本与 FBX 管线（§2 规则 2）。

## 7. 维护约定

- 加新记忆：`memory/` 新建 `<主题>.md`（保留 `name`/`description` 头），§5 表格加一行，规则类同步进 §2。
- 改记忆：只改 `memory/` 原文 + 本文件摘要行，两处别写岔。
- `[[名称]]` 链接 = `memory/<名称>.md`，DSH 不自动跳转，按名找。
- 收尾发现记忆过时，当场订正并说明改了什么。
