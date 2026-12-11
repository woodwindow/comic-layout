# 恢复状态矩阵（RECOVERY_STATUS）

本文件是接续开发的事实底稿，按 `06-进度审计与恢复计划.md` 的四列口径记录八个工作区。
每列含义：

- **后端实现**：原生代码里存在并可从协议调用的能力（存在 ≠ 正确 ≠ 已接通）
- **前端接通**：页面组件真实调用了该能力（且有输入/输出/取消的完整链路）
- **正式 EXE 可操作**：在正式发布宿主中用鼠标完成（不是协议探针、不是测试注入）
- **文件结果验证**：对隔离测试目录产生了可核对的文件结果

更新时间：2026-11-18（R0–R4 实机验证后）

## 0. 接管基线

| 项 | 值 |
| --- | --- |
| 源码根 | `02-源码/ComicCollageStudioNative` |
| HEAD | `ac7fb11`（分支 master，无 stash） |
| R0 快照 | `02-源码/_snapshots/r0-20261118-1305/`（working-tree.diff、未跟踪源码副本、git-status） |
| 工具链 | VS BuildTools 18（MSVC 14.51）+ CMake 4.3.1 + Ninja 1.13.2；Node 24.20 / npm 11.19；Python 3.14.7 |
| 原生测试 | 27/27 通过（含新增 `ccs_test_crosslayer` 23 例） |
| 前端测试 | 49/49 通过（含新增 `session.test.ts` 10 例）；`svelte-check` 0 错误 0 警告 |

实机验收环境：Windows 10/11 x64，150% 缩放（窗口 DPI 144），正式发布宿主，无控制台、无测试注入。

## 1. 已修复的宿主层阻塞

| 编号 | 原状态 | 现在 |
| --- | --- | --- |
| H1 | `entry.cpp` 未把 FolderPicker 传给 CommandRouter | 已传入目录/文件两个 picker，并改为**异步**：`begin_dialog` 判定 → `WM_APP+2` 投递 → `finish_dialog` 用原 requestId 应答 |
| H2 | `serve()` 只查内嵌静态表，预览 URL 404 | 增加 `DynamicResourceProvider`；预览/缩略图按不透明 id 从 PreviewStore 提供 |
| H3 | 窗口过程是 `DefWindowProcW`，任务事件被丢弃 | 改为真实 `window_proc`：`WM_APP+1` 事件、`WM_APP+2` 延迟任务、`WM_SIZE/CLOSE/DESTROY` |
| H4 | 无 `dialogs.selectFiles` | 新增该命令 + `pick_file()`（打开/保存），PDF 与封面区域图片走文件授权 |
| H5 | `WebMessageReceived` 内同步开模态对话框 | 拆成 begin/finish，模态循环只在回调返回后执行 |

## 2. 已修复的语义缺陷

| 编号 | 原状态 | 现在 |
| --- | --- | --- |
| S1 | `exportCollage` 收 assets+recipe，不绑 planId | 必须提供 `planId`+`planVersion`，从缓存快照重建几何 |
| S2 | 预览不校验 planVersion，前端无序号拒收 | 校验版本；响应回带 planId/planVersion/requestGeneration；前端按 generation 丢弃过期响应 |
| S3 | `organizeOutput` 一律 kSucceeded | `job_state_for_organize()`：失败→partial/failed，取消→cancelled/partial |
| S4 | 跨卷用单文件 `CopyFileExW` 复制目录 | `copy_directory_verified`：递归复制 + 逐文件哈希校验后再删源 |
| S5 | 整理 items 源路径直取网页 | `organize.scan` 由宿主扫描返回 candidateId；`organize.plan` 先预览 |
| S6 | `jobs.get` 无 warnings/error/items；batch 混合失败记 succeeded | 一致携带 error/warnings/items；batch 有失败→partial |
| S7 | `App.svelte` 条件卸载工作区 | 八个常驻挂载 + `ProjectSession` 持久化；计划随配方/扫描变更失效 |
| S8 | 导出把目标目录**整体**移入备份，封面三件套互相覆盖 | 新增 `ExistingTargetPolicy`：封面用 `kMergeIntoTarget`（保留已有文件、同名冲突拒绝），页集合仍用 `kBackupWholeTarget` |

## 3. 四列矩阵（全部通过正式 EXE 实机操作）

| 工作区 | 后端 | 前端 | 正式 EXE 可操作 | 文件结果验证 |
| --- | --- | --- | --- | --- |
| 排序命名 | ✔ | ✔ 缩略图/位数/起始号/独立输出 | ✔ 扫描 3 张 → 自然顺序 → 导出 | ✔ `001..003.png`（按名称重编号） |
| 图片选取 | ✔ | ✔ 真实缩略图/大小/横竖计数 | ✔ 扫描 6 张（5 竖 + 1 横）→ 勾选 2 张 → 导出 | ✔ `p2_00.png`、`p4_00.png`；未选的保持原名；横图照原样复制（共 6 个文件） |
| 自动分割 | ✔ | ✔ 方向策略 + 批处理兼容开关 | ✔ 扫描 2 张 → 预览 mid=450/左450/右451 → 导出 | ✔ `wide_odd_01.png` 450×600、`wide_odd_02.png` 451×600；`tall.png` 原样复制 |
| 漫画拼贴 | ✔ | ✔ 独立输出/计划版本/翻页 | ✔ 扫描 8 张 → 计划 → URL 预览（P1 右 / P2 左，日漫）→ 导出 | ✔ `001..004.png` 3508×2480@300DPI + `serial_number.json`；源文件哈希未变 |
| 工具箱 | ✔ | ✔ 三个原生选择器 | ✔ 8 图 → PDF；PDF → 8 页 | ✔ `合并文档.pdf` 12,963,879 B；`001..008.png` 1875×2812@300DPI |
| 最终整理 | ✔ | ✔ 候选列表/目标/隔离/预览 | ✔ 扫描 4 个 temp 目录 → 标保留 → 预览 4 项 → 执行 | ✔ 保留 1 入目标、隔离 3 入隔离目录、`分割结果` 未动、内容抽查一致 |
| 批量处理 | ✔ | ✔ 配方快照独立/逐书结果 | ✔ 根目录 2 本书 → 3 步（分割/拼贴/最终整理）→ 运行 | ✔ 每本：`整理结果\00` 4 张、`隔离项\01` 2 张 3508×2480 + serial_number.json |
| 封面生成 | ✔ | ✔ 五区域图片/独立输出 | ✔ 指定左封面 → 导出画布/展开图/尺寸信息 | ✔ `封面.png` 3508×2480、`封面_展开图.png` 5794×2480、`封面.txt`（勒口/封面/书脊/画布尺寸）**三者共存** |

## 4. 页面边界与状态

- 八页切换实测：漫画拼贴的纸张/装订/阅读方向/间距/页码面板**只在漫画拼贴页**出现；排序命名只有排序/编号/输出；工具箱只有 DPI 与三个选择器；最终整理只有扫描/候选/目标；封面只有封面参数与区域图片；批处理的拼贴参数标注为「本次批处理的配方快照 — 独立于「漫画拼贴」页面的参数」。
- 状态保留实测：漫画拼贴导出后切到其它页再切回，输出目录与「导出完成：5 个文件」仍在；最终整理的扫描结果在切换后仍在。

## 5. 仍待验证（不阻塞当前可用范围）

- 跨卷整理（需要第二个卷）、被占用文件的逐项失败 UI 展示。
- 100% / 200% 缩放复测（本轮全部在 150% 完成）。
- 多小时浸泡与数百页书。

以上列为外部/环境验证项，不影响"八个工作区核心操作可用"的结论。
