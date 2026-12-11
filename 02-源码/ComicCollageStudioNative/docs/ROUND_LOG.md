# 本轮开发记录（2026-11-19，P0/P1 修复与排版工作台改版）

## 1. 先说结果

| 项目 | 结果 |
| --- | --- |
| 前端 `check` | 0 错误 0 警告 |
| 前端 `test` | **62/62**（原 49，新增 13 条） |
| 前端 `build` | 成功，dist 136.46 kB JS / 38.43 kB CSS |
| 原生构建 | Release x64 成功 |
| 原生 CTest | **30/30**（原 27，新增 3 个套件共 24 例） |
| 端到端验收 | **33/33** 项通过（真实 fixture 目录 + 真实 router 路径） |
| 打包 | `PACKAGE_OK`，`VERIFY_OK` |
| 八页截图 | 宽窗 2094×1283 / 窄窗 1194×843，均为实际交付 EXE 用 Win32 截图取得 |

## 2. 三个缺陷的修复

### 2.1 P0：最终整理的执行必须绑定已确认计划

**原缺陷**：`items()` 把 `path + keep` 每次重新组装，预览和执行分别发送；`organize_plan` 与 `organizeOutput` 也各自读取路径，`execute_organize` 内部又重新规划一次。`candidateId` 只用于页面勾选，对实际执行没有任何约束力。所以"用户看过的预览"和"实际执行的动作"之间没有任何可校验的联系。

**修法**：宿主管理计划。

- `native/application/src/cover_and_organize.cpp` 新增 `directory_fingerprint()`：按相对路径、文件大小、修改时间折叠成 64 位 FNV-1a，重解析点只记录名称不跟随。
- `plan_organize()` 为每个可执行项记录 `source_fingerprint`；读取失败时该退化为跳过而不是留一个"可执行"的假象。
- 新增 `verify_organize_plan()`：按源目录逐条比对指纹、目标、备份位置、是否仍可执行，返回可读的差异说明列表。
- `organize.plan` 把计划存进宿主（`organize_plans_`），返回 `planId` + `planVersion`。
- `organizeOutput` 改为**只接受** `planId` / `planVersion`：未知 ID、版本不符、已执行过一律 `STALE_VERSION`；文件系统已变化一律 `SOURCE_CHANGED` 并附带逐项原因，且**不移动任何东西**。
- 计划被消费后标记 `consumed`，同一计划不能执行两次（防并发重复移动）。

**前端** `FinalWorkspace.svelte` 重写：执行时只发送 `planId` + `planVersion`；把 `SOURCE_CHANGED` / `STALE_VERSION` 映射成"计划已过期，请重新扫描并预览"，并禁用旧按钮。

**验收证据**（`tests/native/organize_plan_test.cpp`，11 例 + 端到端）：
- 预览后**替换来源目录**再确认 → `SOURCE_CHANGED`，目标为空，源仍是替换后的内容；
- 预览后**目标出现同名目录** → `SOURCE_CHANGED`，目标里原有内容未被动，源仍在根目录，且没有产生 `.bak-1`；
- 重新预览后执行成功，保留项进目标、未保留项进隔离目录、非候选目录未动；
- 旧计划 ID 在新计划存在时仍被拒绝；同一计划不能执行两次；
- 全冲突时返回 `executable: false` + 逐项原因；备份模式保留旧目录到 `.bak-1`；取消运行返回 `cancelled`/`partial` 并带逐项轨迹。

### 2.2 P1：批处理必须用执行端的书单与步骤校验

**原缺陷**：`pickRoot()` 用普通单层 `assets.scan` 扫批处理根目录再从图片路径取父级名。这个扫描只读直属文件，发现不了 `根目录\书A\原文件\001.png`；反过来根目录直接放图会被当成一本书。同时 final 步骤被预报成"通用两位序号目录"。

**修法**：新增只读 `batch.preflight`。

- 书单直接调用 `list_batch_books()`——与执行器**同一个枚举**；
- 每本书统计 `原文件` 里的图片数，`0 张`的书单独列出（执行时会跳过，界面必须提前说明）；
- 每个步骤输出原生 `StepContract`：`accepts` / `produces` / `terminal` / 真实产物目录；
- 顺序校验直接调用 `validate_pipeline()`，逐条返回问题文字。

**前**端 `BatchWorkspace.svelte` 重写：书单、"书 N"计数、每步输入/产物、非法顺序提示全部来自 preflight；`final` 步骤显示 `整理结果 + 隔离项` 而不是 `02`；拼贴参数改为"拼贴步骤设置"的独立配方快照，只在该步骤下展开。

**验收证据**（`tests/native/batch_preflight_test.cpp`，6 例 + 端到端）：
- 根目录两张图 + 两个含 `原文件` 的书目录 → 预检恰好 2 本，且与 `list_batch_books()` 逐项一致；松散根图片不成为书；
- 空 `原文件` 的书单独列出而不是隐藏；
- `final` 产物是 `整理结果` / `隔离项`，`comic` 的 `produces` 是 `groupedImageSet`；
- `final` 后面接步骤被判非法且指名该步骤；`pdf → comic` 类型不匹配也报出；
- 端到端跑真实批处理：2 本书逐本结果齐全。

### 2.3 P1：漫画拼贴的异步计划与预览成对失效

**原缺陷**：`invalidate()` 只清 `plan` 和 `previewUrl`；参数控件可在 `buildImposition()` 挂起时操作，旧返回仍写回 `plan`；换目录清计划时没有推进预览 generation；预览失败时仍显示"正在生成预览…"，而导出按钮只检查 `plan` 与输出目录。

**修法**：一个 `epoch` 统管。

- `buildPlan()` 记录进入时的 `epoch`，返回时若不相等直接丢弃；
- 换目录、重扫、参数变更、重建都推进 `session.planEpoch` 并递增 `previewGeneration`；
- `loadPreview()` 同时校验 generation、epoch、planId、canvasIndex 四者；
- 新增 `PreviewState = empty | waiting | loading | ready | failed`，失败态显示错误并要求重试，不再挂"正在生成预览…"；
- `canExport` 要求 `previewState === 'ready'`；导出仍只发 `planId` + `planVersion`。

**验收证据**：`frontend/src/lib/workspaces.test.ts` 覆盖 epoch 在扫描/改配方/换目录时推进、改输出目录时**不**推进、显式 bump、以及"捕获的 epoch 与当前不一致即丢弃"。

## 3. 前端改版

**外壳**（`App.svelte` / `app.css`）：暖灰工作台（`#eceae4` 背景 / `#f2f0e9` 面板 / `#e4e2da` 画布 / `#292e28` 正文 / `#ae7c45` 选中），近直角 2px、1px 细边、中文标题优先。左栏八页导航带编号；顶栏只放当前位置与宿主状态；底部状态栏承载真实任务进度、取消**和**可展开的完成记录（含产物路径、警告、逐项结果）。窄窗 900px 以下侧栏收成编号列。

**八页**：`PageHeader` 统一页头（编号 + 拉丁小标 + 标题 + 副标题 + 本页主要操作）；`Card` 降为安静的分区表面，避免与页头重复标题。漫画拼贴改为画布优先（打开即见空态、翻页、缩放、参考线、画布序列、右侧独立排版参数）；封面生成改为原生渲染的完整展开图/画布窗口 + 真实几何读数；排序命名加拖拽与 Alt+↑/↓（同一顺序数组、编号即时更新）；图片选取为素材网格 + 连续角标 + 原名→输出名对照；自动分割加原图/左右结果视图；工具箱两条独立流程并把 PDF 限制移到转档场景；最终整理以目录清单 + 操作对照表为主；批量处理以真实书目 + 流程卡片为主。

## 4. 新增的原生能力（均为只读或已确认缺陷所需）

| 能力 | 说明 |
| --- | --- |
| `batch.preflight` | 只读书单 + 步骤契约 + 顺序校验，供批处理页展示真实数据 |
| `covers.preview` | 用原生封面引擎渲染真实封面（可缩略显示），返回未缩放几何；裁切线永不出现在预览 |
| `organize.plan` 返回 `planId`/`planVersion`/`fingerprint` | 计划归宿主所有 |
| `organizeOutput` 只认 `planId` + 复核 | 计划失效即拒绝，不移动任何文件 |
| `directory_fingerprint` / `verify_organize_plan` | 计划时效的可校验依据 |
| `cover_settings_from_params` / `cover_images_from_params` | 预览与三种导出共用同一套参数与授权解析，避免两边漂移 |

协议同步：`hostClient.ts` 类型、`protocol.schema.json`、`contract-samples.json`、`docs/PROTOCOL_CONTRACT.md` 均已重建；契约校验 7 个接口全部对齐。

## 5. 顺带修掉的两个真实问题

1. **`generate_schemas.py` 把绝对路径写进了提交产物**。契约样例里带着采集机的绝对路径，导致同一份源码在别的目录 `--check` 也失败——源码归档解开后必然失败。改为把仓库前缀折叠成 `<repo>/…`，两棵不同路径的工作树现在都 `SCHEMA_UP_TO_DATE`。
2. **`tests/support/test.h` 崩溃时无法定位**。加了 `CCS_TEST_VERBOSE=1` 逐例打印；本轮排查陈旧目标文件导致的崩溃时直接用到。

## 6. 仍未解决：宿主对话框的键盘激活

这是一个**新发现**、尚未修复的问题，已单独立档 `docs/ACCESSIBILITY_ACTIVATION_FINDING.md`，并配了可复现的检查脚本 `tools/check-accessibility.ps1`。

- 可访问性树是完整的：八个工作区按钮、页面操作、表单字段都有可读名称；
- 用键盘激活**普通控件**有效（主题按钮标签会从"深色主题"翻成"浅色主题"）；
- 但用键盘或 UIA `Invoke` 激活**需要宿主打开文件夹对话框**的按钮时，页面停在"正在打开文件夹选择…"，进程始终不产生对话框窗口（连测 5/5）；
- 此时窗口 `IsHungAppWindow=false` 且能在 1.5 s 内应答 `WM_NULL`——不是经典死锁，而是"回复没有回来"。

未修复的原因是：修法（把对话框从 WebView2 回调路径移走）属于会改动对话框管线的变更，在没有确认"延迟任务是否真的执行过"之前不能凭猜测提交。建议先加一行计数/日志确认，再改。**指针操作不受影响。**

## 7. 本轮没有做的事

- 跨卷整理、100%/200% 缩放的逐项复测、长时浸泡：与本轮改动无关，沿用既有记录；
- 未把任何"看起来会生效"的演示控件放进正式界面；所有数字、产物名与状态均来自宿主响应。
