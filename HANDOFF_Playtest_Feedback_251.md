# 交接：玩家反馈 251 收尾 + 新需求「远程/近战攻击范围 + 脚圈不重叠」

日期：2026-11-29　分支：`bureau-art-redo`　上一会话完成 doc 251，本文件给新会话接手。

---

## 1. 已完成（doc 251，已本地提交）

详见 `document/251_玩家反馈_干员详情盟约说明晋升奖励隐秘关_2026-11-29.md`。一句话：

- 点击场上干员（己方/敌方）看详情，装备逐件全文；准备期血条下列装备标签。
- 盟约行可点开详情，表头有「新手说明」。
- 棋盘前后排排带；血条带「当前/最大」；无嘲讽时先打前排。
- 战术补给卡随文本伸缩（最多 12 行），库存悬停面板向上长。
- R12 后排名第 1 且已激活盟约层数 ≥ 799 解锁 R13–15 隐秘关（三名首领）。
- 三合一另得「调度中心 Lv + 1」阶干员免费三选一，可稍后，AI 自动领。
- 自测：M2 81/81、M1 31/31（`Saved/Reports/M2_Pact_SelfTest.json`、`M1_Match_SelfTest.json`，08:28 那次）。截图 `Saved/Reports/T251/`。

提交：

- `7dc1e7f`：doc 251 主体。
- 第二个提交是本次收尾的两处小改动，见 §2。

## 2. 提交后又改的（已随本交接一起提交）

| 改动 | 原因 |
|---|---|
| `TreadM1MatchWidget.cpp`：战斗期盟约面板「战斗快照」左移 20 px | 原来紧贴「－」缩放按钮，看起来像文字的一部分（doc 170 原图就这样）。用户以为缩放按钮没了 |
| 同文件：盟约缩放按钮的隐形热区只在战斗期（紧凑面板）激活 | 准备期它压在第 9 行盟约上，点那里会切折叠状态而不是打开盟约详情 |
| `TreadNPRValidation.cpp`：`IdlePath` → `SubjectIdlePath` | 自适应非 unity 编译按 git 状态重新分组，与 `TreadM3BoardPresenter.cpp` 的匿名 `IdlePath` 撞名（C4459 硬错误） |

构建通过。**这两处改动之后没重跑 M1/M2 自测**（只动 UI 热区和一个局部变量名，风险低），新会话第一次构建后顺手跑一遍：

```bash
UE_ENGINE_ROOT="G:/epicgame/UE_5.8" pwsh -NoProfile -File Tools/m2/run_m2_selftest.ps1
```

```bash
pwsh -NoProfile -File Tools/m1/run_match_selftest.ps1 -EngineRoot "G:/epicgame/UE_5.8"
```

注意 `run_m2_selftest.ps1` 不传引擎路径会直接 FAIL 且**不改写报告**，判结果前看报告文件时间戳。

## 3. 未完成：推送到 GitHub

用户原始要求「完成后提交到我的 github：https://github.com/splna1/GiantessAutoChess」。推送前被用户打断（问缩放按钮），**尚未推送**。

- 该仓库是**公开代码镜像**，历史与本仓库不同（只有 2 个提交，2026-10-19），只放 `Source/ Config/ Tools/ AGENTS.md HANDOFF_*.md Tread.uproject README.md`，`Content/` 与 `document/` 不公开（见其 README）。
- 已克隆到 `E:\AI\Tread\_gac_mirror_tmp`（工作区外，未改动）。镜像落后很多：`Source/` 差 107 个文件，`Tools/` 也差很多（本地 14 MB vs 镜像 2.9 MB）。
- 计划：把本仓库 HEAD 的 `Source/ Config/ Tools/ AGENTS.md HANDOFF_*.md Tread.uproject` 同步进镜像，一个提交推 `main`，**不推私有分支历史**。推前先扫大文件（>2 MB）和密钥。
- **要先问用户**：①是否整体同步（会带上 PV、Bureau 等所有未公开过的脚本），还是只同步 251 相关文件；②准备期要不要也加面板缩放按钮（用户问过，尚未回答）。

## 4. 新需求（用户 2026-11-29 原话）

> 现在角色都是近战，太挤了，区分远程近战，这样也能区分前后排，按原卫戍协议设置攻击范围在摆下时显示。还有要求脚下圆圈不能重叠。

### 4.1 现状调查（已查清，未动代码）

**数据：攻击范围已经全有，只是没用上。**

- 112 名角色都能用 `CharacterRosterMap.json` 的 `operatorChessId` 对到 SP `data/chess.json`（本地副本 `Saved/Staging/ref/Stronghold-Protocol-HEAD/`，commit `3eced7b`），0 个缺失。
- SP 每个干员有 `rangeId` 与 `rangeGrid`，格式是 `[[dRow, dCol], ...]`，**按「面朝右」编写，dCol 是前方**（见 SP `server/sim/dir.js` 注释）。例：
  - `1-1` 近战 `[[0,0],[0,1]]`（自己 + 前 1 格）。
  - `0-1` `[[0,0]]`（只有自己格）。
  - `3-3` 远程 3×4 块（左右各 1、前 0–3 格）。
  - `y-2` 3×4 块（含身后 1 格）。
- 按 SP `position` 分：MELEE 53、RANGED 59。前方最远距离：
  - MELEE：0 格 8 人、1 格 31 人、2 格 7 人、3 格以上 7 人。
  - RANGED：2 格 27 人、3 格 27 人、4 格以上 5 人。
- `CharacterRosterMap.json` 已有 `position`（MELEE/RANGED）和 `attackKind`（ranged 56 / melee 41 / heal 9 / none 6），但**没有 `rangeId/rangeGrid`**。要在 `Tools/m4/import_stronghold_data.py` 的 `main()` 里把 `c["rangeId"]`、`c["rangeGrid"]` 写进每行，C++ 侧在 `TreadM2PactData.cpp` 读卡片附加字段处（约 553 行 `Card->AttackKind = ...` 旁）读进 `FTreadM2Card`。
- `legacyAttackRange`（旧 Unity，75 近战 / 25 远程）与 SP 对不上，**别用**。
- `position` 与 `attackKind` 有 11 人不一致（MELEE 但 attackKind=ranged），以 `rangeGrid` 为准判可打到哪里，以 `position` 判推荐前/后排。

**结算层（`TreadM2ItemProc.cpp` `RunBattleExchange` / `SelectBattleTarget`）：完全没有距离概念。** 每个存活单位每回合都选对方「最前排第一个」打，与站位、射程无关。所以「全是近战」不只是画面问题，规则上也没有远程。

**表现层（`TreadM3BattlePresentation.cpp`）：**

- `V.bRanged` 来自 `attackKind`（ranged/heal 算远程）。
- 停步距离 `meleeRangeCells 0.8` / `rangedRangeCells 1.8`（`Tools/battle/build_battle_presentation.py` 62–65 行；1.8 是以前从 3.2 调小的，注释说 3.2 时远程整场站着不动）。
- 所有人都向目标走，挤到中线 → 用户说的「太挤、都像近战」。
- 防重叠只有 `MinGap = 0.42 * CellCm` 的两两推开（约 820 行），没考虑脚圈半径。

**脚圈（`TreadM3BoardPresenter.cpp` 约 402 行）：**

- 缩放 `RingK = RingScale * Scale / BaseScale`：跟单位缩放走（星级越高越大，有升星脉冲），**没有上限**，也没有与邻格比较。
- 准备期站格子中心，圈直径一旦超过 1 格（`CellCm`：巴黎 20000，华沙 8000）就和邻格重叠；战斗期大家走动，重叠更多。
- 新会话先量一下 `RingMesh` 的实际半径（`RingMesh->GetBounds().SphereRadius × RingK`）对比 `0.5 × CellCm`，再定方案。

### 4.2 建议方案（待用户拍板，见 §5 疑问）

1. **数据**：导入 `rangeId/rangeGrid` 进花名册与 `FTreadM2Card`；方向换算：
   - 我方前方 = 行号减小（朝第 3 行）：`Cell(X + dRow, Y − dCol)`。
   - 敌方镜像：`Cell(X + dRow, Y + dCol)`。
2. **摆放时显示范围**：拖动干员悬停格子时，以及选中干员（详情面板打开）时，在棋盘上画范围格。
   - 画法：复用 `DrawRowBands` 的投影四角 Poly，或在 Presenter 加贴花。
   - 配色：可打到的格子用玩家蓝/敌人红半透明，自身格加框。
   - 准备期只看得到敌方半场的格子是否覆盖（敌方阵容可见时）。
3. **结算层改成有射程**（推荐，否则显示是假的）：攻击者只能选「射程格覆盖到的存活敌人」。
   - 覆盖不到时，近战每回合向前推进一排（逻辑位置，不改 `BoardCell`），直到够得着。
   - 远程站着打。
   - `SelectBattleTarget` 的「先打前排」仍作为射程内的优先级。
   - 这会改变所有对局平衡和 M2 多项判据，要重跑 M1/M2 并补判据（远程后排能打到前排、近战后排先推进、射程 0 的只打贴脸）。
4. **表现层**：远程停步距离按 `rangeGrid` 前方最远格数（换算成 cm），不再统一 1.8；近战照旧上前。
5. **脚圈不重叠**：
   - 准备期圈半径上限 `0.46 × CellCm`。
   - 战斗期两两推开距离改为「两圈半径之和 + 小间隙」，不再用固定 0.42 格。
   - 升星脉冲只放大身体不放大圈（或也夹上限）。
   - 验收用截图：3★ 大体型相邻摆满一排时圈不相交。

## 5. 需要用户回答的疑问

1. **射程只做显示，还是也改战斗规则？** 现在结算层没有距离，只做显示就和实际打谁对不上。推荐两者都做（§4.2 第 3 条），但会改平衡、要重调测试。
2. **近战够不着时怎么办？** SP 原版是塔防（敌人沿路走过来），自走棋里双方都不动就没人打得到近战后排。推荐「近战每回合逻辑上前推一排」，或者「够不着就打最近的」（弱化射程意义）。
3. **范围什么时候显示？** 推荐：拖动悬停时 + 选中干员时。要不要准备期常驻显示全部我方单位的范围（会很乱）？
4. **治疗（9 人）和无攻击（6 人）**：治疗的范围是对己方的，显示成绿色覆盖我方格子可以吗？
5. **脚圈不重叠用哪种**：缩小圈（夹在格子内），还是保持圈大小、把单位推开（战斗中站位更散）？推荐两者结合：准备期夹圈，战斗期按圈推开。
6. **position 与 attackKind 不一致的 11 人**按 SP `rangeGrid` 定可否？
7. （上一会话遗留）**推 GitHub 的范围**：整体同步镜像还是只同步 251 相关；**准备期要不要加面板缩放按钮**。

## 6. 本次学到的坑

- **自适应非 unity 编译会按 git 状态重新分组合并 `.cpp`**。不同文件里匿名命名空间的同名函数/变量（`Percentile`、`SettleSeconds`、`IdlePath`）会突然冲突。git 状态一变（比如刚提交），就可能冒出新的冲突。修法是给局部名加前缀，不要关自适应编译。已写入记忆 `tread-adaptive-build-name-collisions.md`。
- `run_m2_selftest.ps1` 需要 `UE_ENGINE_ROOT` 或 `-EngineRoot`，否则 FAIL 且不写报告，旧报告会骗人。
- `capture_m3_game.ps1 -Stage <X> -OutputName <名> [-HudOpen unit|enemy|pact|guide]` 约 1–2 分钟一张，编辑器不用开。
- Bash heredoc 里带撇号会断。长代码先写 `Saved/Staging/*.py` 再执行。

## 7. 文件索引

- 代码：`Source/Tread/TreadM1MatchWidget.cpp`（HUD，文末 document/251 段是新增函数）、`TreadM2Reward.cpp`（晋升奖励）、`TreadM2ItemProc.cpp`（结算与选目标）、`TreadM4Campaign.cpp`（隐秘关）、`TreadM3BoardPresenter.cpp`/`TreadM3BattlePresentation.cpp`（3D 棋盘、脚圈、战斗走位）、`TreadM2PactSelfTest.cpp`（K 段判据）。
- 数据脚本：`Tools/m4/import_stronghold_data.py`（花名册，加射程在这里）、`Tools/m4/build_campaign_data.py`（隐秘关）、`Tools/battle/build_battle_presentation.py`（停步距离）。
- SP 参考（只读，GPL，只取数据不抄代码）：`Saved/Staging/ref/Stronghold-Protocol-HEAD/data/chess.json`、`server/sim/dir.js`（方向约定）、`server/sim/targeting.js`（射程取格逻辑，只看规则）。
