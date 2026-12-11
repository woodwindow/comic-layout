# 测试矩阵覆盖审计

本文件由 `tools/audit_test_matrix.py` 生成。它把 05 §2 的每个范围映射到实际存在的测试用例，用来**暴露缺口**，而不是证明覆盖充分——测试名称匹配不等于断言充分，因此下面列出的是名称与要求，供人工判断。

总计 300 个测试用例，来自 24 个套件。

## 覆盖映射

### 扫描排序

要求：1/2/10、大小写、中文、超长数字、同排序键、各工作区格式差异

匹配到的用例：

* `asset_scan_test.cpp: general policy accepts the seven general extensions`
* `asset_scan_test.cpp: extension matching is case insensitive`
* `asset_scan_test.cpp: the selector sorts by lowercased bytes, not naturally`
* `asset_scan_test.cpp: the general policy sorts naturally`
* `asset_scan_test.cpp: the filesystem-order policy preserves the recorded sequence`
* `asset_scan_test.cpp: sort by name is natural and stable`
* `asset_scan_test.cpp: sort by type uses the lowercased extension`
* `asset_scan_test.cpp: equal keys keep their relative order in both directions`
* `asset_scan_test.cpp: the final tidy scans directories whose name contains temp, casefolded`
* `asset_scan_test.cpp: policy names are stable identifiers`
* `asset_scan_test.cpp: extension lists are exposed for the UI`
* `asset_services_test.cpp: the general scan sorts naturally and accepts the general extensions`
* `asset_services_test.cpp: sort export numbers from the start value and keeps extensions`
* `asset_services_test.cpp: selection output naming preserves the extension case as given`
* `command_router_test.cpp: assets.scan honours the workspace policy`
* `format_matrix_test.cpp: a text file with an image extension is refused`
* `format_matrix_test.cpp: extension matching is case-insensitive and rejects non-images`
* `natural_sort_test.cpp: casefold differs from a naive ASCII lowercase`
* `natural_sort_test.cpp: natural sort matches a hand-computed Python ordering`

名称中未直接体现的要求（不等于未测试，但需要人工确认）：1/2/10、大小写、中文、超长数字、同排序键、各工作区格式差异

### 排序导出

要求：正倒序、跨页拖拽、点击/取消/再选、合并/分目录、起始号、冲突

匹配到的用例：

* `asset_services_test.cpp: sort export numbers from the start value and keeps extensions`
* `asset_services_test.cpp: sort export honours a non-default start number and digit count`
* `asset_services_test.cpp: sort export reports an empty source list instead of producing nothing`
* `export_services_test.cpp: sort export writes correctly numbered copies`
* `export_services_test.cpp: sort export honours a custom start number and digit width`
* `export_services_test.cpp: sort export into separate directories numbers each group from one`

名称中未直接体现的要求（不等于未测试，但需要人工确认）：正倒序、跨页拖拽、点击/取消/再选、合并/分目录、起始号、冲突

### 图片选取

要求：横竖方、GIF首帧、tif/tiff、碰撞、缩略图失败

匹配到的用例：

* `asset_services_test.cpp: scanning with dimension probing fills width, height and landscape`
* `asset_services_test.cpp: selected images get _00 and everything else keeps its name`
* `asset_services_test.cpp: a selected image whose _00 name already exists is reported as a conflict`
* `asset_services_test.cpp: a mixed batch splits landscapes and copies the rest`
* `export_services_test.cpp: selection export suffixes only the selected items`
* `export_services_test.cpp: selection export refuses a name collision instead of overwriting`
* `export_services_test.cpp: split export splits landscape and copies portrait and square`
* `format_matrix_test.cpp: an animated GIF yields its FIRST frame, matching legacy semantics`
* `integration_test.cpp: the split workspace chain splits a landscape page into two files`
* `layout_test.cpp: page number centre matches the legacy landscape formula`
* `paper_test.cpp: cover geometry: landscape book`

名称中未直接体现的要求（不等于未测试，但需要人工确认）：横竖方、GIF首帧、tif/tiff、碰撞、缩略图失败

### 分割

要求：奇偶宽、1px极限、EXIF1-8、国/日漫、批处理固定策略

匹配到的用例：

* `adapter_test.cpp: EXIF orientation transforms all eight cases`
* `asset_services_test.cpp: splitting uses the left/right halves per direction`
* `asset_services_test.cpp: an odd width gives the right half one extra pixel`
* `asset_services_test.cpp: a square image is copied whole, not split`
* `asset_services_test.cpp: splitting rejects invalid dimensions rather than computing nonsense`
* `asset_services_test.cpp: a mixed batch splits landscapes and copies the rest`
* `batch_pipeline_test.cpp: a valid split -> pdf chain runs and produces both outputs`
* `export_services_test.cpp: split export splits landscape and copies portrait and square`
* `export_services_test.cpp: split export gives the right half the extra pixel for odd widths`
* `export_services_test.cpp: split export swaps the names for the chinese direction`
* `format_matrix_test.cpp: an odd width is reported as-is, so the splitter can halve it correctly`
* `integration_test.cpp: the split workspace chain splits a landscape page into two files`

名称中未直接体现的要求（不等于未测试，但需要人工确认）：奇偶宽、1px极限、EXIF1-8、国/日漫、批处理固定策略

### 拼贴页序

要求：装订x方向x打印顺序、页数0-17、每组纸张2-5

匹配到的用例：

* `command_router_test.cpp: plans.buildImposition reports the saddle-stitch page-count error`
* `cover_test.cpp: golden cover corpus is present`
* `export_services_test.cpp: sort export into separate directories numbers each group from one`
* `format_matrix_test.cpp: each corrupt fixture is an EXPLICIT error, never a blank image`
* `imposition_test.cpp: golden page-order corpus is present`
* `imposition_test.cpp: ported imposition matches the legacy engine on all golden cases`
* `imposition_test.cpp: saddle stitch sequence quotes the documented example`
* `imposition_test.cpp: saddle stitch spans multiple groups independently`
* `imposition_test.cpp: single page order is evens ascending then odds descending`
* `imposition_test.cpp: chapter padding inserts a blank so _01 lands on an even page`
* `imposition_test.cpp: padding a partial canvas produces unnumbered blank pages`
* `integration_test.cpp: the saddle-stitch path reorders pages and the serial map shows it`
* `layout_test.cpp: golden layout corpus is present`
* `natural_sort_test.cpp: case folding groups names that differ only by case`
* `paper_test.cpp: series grouping matches SERIES_MAP`

名称中未直接体现的要求（不等于未测试，但需要人工确认）：装订x方向x打印顺序、页数0-17、每组纸张2-5

### 特殊页

要求：_01章节、普通下划线、空白、重复路径、长文件名

匹配到的用例：

* `file_safety_test.cpp: a duplicate source path is refused rather than written twice`
* `format_matrix_test.cpp: each corrupt fixture is an EXPLICIT error, never a blank image`
* `imposition_test.cpp: chapter padding inserts a blank so _01 lands on an even page`
* `imposition_test.cpp: chapter marker is a substring test on the base name, as in legacy`
* `imposition_test.cpp: padding a partial canvas produces unnumbered blank pages`

名称中未直接体现的要求（不等于未测试，但需要人工确认）：_01章节、普通下划线、空白、重复路径、长文件名

### 拼贴几何

要求：A4/A3、边距间距极限、字体偏移、国/日漫

匹配到的用例：

* `adapter_test.cpp: directories can be created for a UTF-8 path containing non-ASCII`
* `asset_scan_test.cpp: equal keys keep their relative order in both directions`
* `asset_scan_test.cpp: the final tidy scans directories whose name contains temp, casefolded`
* `asset_services_test.cpp: splitting uses the left/right halves per direction`
* `batch_pipeline_test.cpp: a stale two-digit directory is NOT picked up as a step input`
* `command_router_test.cpp: a directory grant resolves and an unknown grant is refused`
* `command_router_test.cpp: a grant on a missing directory is refused`
* `command_router_test.cpp: plans.buildCanvas returns real placement geometry`
* `command_router_test.cpp: dialogs.selectDirectory creates a grant from the native picker`
* `command_router_test.cpp: dialogs.selectDirectory rejects an unknown purpose`
* `cover_organize_test.cpp: tidy refuses to delete when no quarantine directory is set`
* `cover_test.cpp: golden cover corpus is present`
* `cover_test.cpp: ported cover geometry matches the legacy engine`
* `export_services_test.cpp: sort export writes correctly numbered copies`
* `export_services_test.cpp: sort export into separate directories numbers each group from one`
* `export_services_test.cpp: split export swaps the names for the chinese direction`
* `export_services_test.cpp: a cancelled export leaves no output directory behind`
* `fault_injection_test.cpp: a destination that is a FILE rather than a directory is refused`
* `fault_injection_test.cpp: no staging directory survives a failed export`
* `fault_injection_test.cpp: a source path inside the output directory is refused`
* `file_output_test.cpp: preflight accepts a sibling output directory`
* `file_safety_test.cpp: an output directory nested inside the source is refused`
* `file_safety_test.cpp: output equal to the source directory is refused`
* `file_safety_test.cpp: a sibling output directory is allowed`
* `file_safety_test.cpp: nested output directories are created`
* `file_safety_test.cpp: a read-only source directory still allows a read-only export`
* `file_safety_test.cpp: a stale staging directory is not left behind after success`
* `file_safety_test.cpp: an empty source list is refused rather than producing an empty directory`
* `format_matrix_test.cpp: PNG decodes losslessly and reports its geometry`
* `format_matrix_test.cpp: an odd width is reported as-is, so the splitter can halve it correctly`
* `imposition_test.cpp: golden page-order corpus is present`
* `imposition_test.cpp: ported imposition matches the legacy engine on all golden cases`
* `layout_test.cpp: golden layout corpus is present`
* `layout_test.cpp: ported layout geometry matches the legacy renderer`
* `layout_test.cpp: preview render scales geometry by the requested width`
* `layout_test.cpp: impossible margins are rejected instead of producing empty tiles`
* `long_path_test.cpp: an export works into a directory beyond MAX_PATH`
* `long_path_test.cpp: non-ASCII directory names survive create, write and list`
* `paper_test.cpp: cover geometry: landscape book`
* `paper_test.cpp: cover geometry: portrait book`
* `paper_test.cpp: cover geometry: disabled flap is exactly zero`
* `paper_test.cpp: cover geometry: zero spine width collapses the spine`

名称中未直接体现的要求（不等于未测试，但需要人工确认）：A4/A3、边距间距极限、字体偏移、国/日漫

### DPI

要求：拼贴72/300/600、封面300/600、混合DPI、PDF尺寸

匹配到的用例：

* `cover_organize_test.cpp: cover canvas export writes a windowed canvas at the cover DPI`
* `export_services_test.cpp: collage export at full resolution produces the legacy 300 DPI canvas`
* `m1_slice_test.cpp: PNG metadata carries the requested DPI without changing pixels`
* `paper_test.cpp: collage canvas is the fixed 300-DPI table`
* `paper_test.cpp: collage canvas cannot scale with the DPI setting`
* `paper_test.cpp: cover canvas scales with DPI, unlike the collage canvas`
* `paper_test.cpp: cover pixels: canvas is narrower than the unfold for A4 at 300 DPI`
* `py_numeric_test.cpp: round: A4 width at 300 DPI is a true .5 tie`

名称中未直接体现的要求（不等于未测试，但需要人工确认）：拼贴72/300/600、封面300/600、混合DPI、PDF尺寸

### 图片格式

要求：PNG透明、JPEG EXIF/ICC/CMYK、BMP、WebP、TIFF、GIF选取

匹配到的用例：

* `adapter_test.cpp: a PNG round-trips through encode and decode`
* `adapter_test.cpp: a JPEG is written with alpha flattened onto white`
* `command_router_test.cpp: previews.request renders a real downscaled PNG`
* `cover_test.cpp: size export text keeps the legacy format`
* `export_services_test.cpp: PDF to images renders every page as a numbered PNG`
* `format_matrix_test.cpp: PNG decodes losslessly and reports its geometry`
* `format_matrix_test.cpp: BMP decodes without a channel swap`
* `format_matrix_test.cpp: TIFF decodes without a channel swap`
* `format_matrix_test.cpp: JPEG at quality 100 decodes without a channel swap`
* `format_matrix_test.cpp: JPEG at quality 75 keeps the colours distinguishable`
* `format_matrix_test.cpp: WebP decodes through libwebp without a channel swap`
* `format_matrix_test.cpp: an animated GIF yields its FIRST frame, matching legacy semantics`
* `format_matrix_test.cpp: a PNG with alpha keeps its transparency`
* `format_matrix_test.cpp: a missing file is ASSET_MISSING, which is distinct from a format error`
* `m1_slice_test.cpp: PNG metadata carries the requested DPI without changing pixels`
* `m1_slice_test.cpp: the full M1 slice renders a real collage PNG from real input files`
* `m1_slice_test.cpp: images become a PDF and come back as PNG pages`

名称中未直接体现的要求（不等于未测试，但需要人工确认）：PNG透明、JPEG EXIF/ICC/CMYK、GIF选取

### 封面

要求：普通/拼贴/双页、勒口开关、书脊0/小数、展开>画布、负偏移

匹配到的用例：

* `command_router_test.cpp: plans.buildCanvas returns real placement geometry`
* `command_router_test.cpp: jobs.start runs a real cover export`
* `cover_organize_test.cpp: cover canvas export writes a windowed canvas at the cover DPI`
* `cover_organize_test.cpp: cover unfold export is NOT shrunk to the canvas size`
* `cover_organize_test.cpp: cover size export writes the legacy text report`
* `cover_organize_test.cpp: a cover with no images still produces a valid canvas from the spine colour`
* `cover_test.cpp: golden cover corpus is present`
* `cover_test.cpp: ported cover geometry matches the legacy engine`
* `cover_test.cpp: the unfold is never shrunk to fit the canvas`
* `cover_test.cpp: the canvas shows only the intersecting part`
* `cover_test.cpp: normal unfold regions run left flap, left cover, spine, right cover, right flap`
* `cover_test.cpp: a supplied spine image replaces the spine colour`
* `cover_test.cpp: puzzle double export produces two independent canvases`
* `cover_test.cpp: spine colour parsing matches the legacy fallback`
* `export_services_test.cpp: collage export renders canvases and writes the serial mapping`
* `export_services_test.cpp: collage export at full resolution produces the legacy 300 DPI canvas`
* `file_output_test.cpp: recovery reports the real filesystem state, not just the manifest`
* `file_output_test.cpp: recovery flags a manifest whose files are gone`
* `imposition_test.cpp: golden page-order corpus is present`
* `imposition_test.cpp: ported imposition matches the legacy engine on all golden cases`
* `imposition_test.cpp: padding a partial canvas produces unnumbered blank pages`
* `layout_test.cpp: golden layout corpus is present`
* `layout_test.cpp: cover crop box reproduces Pillow ImageOps.fit`
* `layout_test.cpp: cover crop of a matching aspect ratio keeps the whole image`
* `layout_test.cpp: cover crop rejects degenerate dimensions instead of dividing by zero`
* `paper_test.cpp: collage canvas is the fixed 300-DPI table`
* `paper_test.cpp: collage canvas cannot scale with the DPI setting`
* `paper_test.cpp: A0 collage canvas is the large sample used by memory budgeting`
* `paper_test.cpp: cover canvas scales with DPI, unlike the collage canvas`
* `paper_test.cpp: cover geometry: landscape book`
* `paper_test.cpp: cover geometry: portrait book`
* `paper_test.cpp: cover geometry: disabled flap is exactly zero`
* `paper_test.cpp: cover geometry: zero spine width collapses the spine`
* `paper_test.cpp: cover pixels keep a disabled flap at zero, not at a rounded sliver`
* `paper_test.cpp: cover pixels: zero spine width keeps the spine at zero pixels`
* `paper_test.cpp: cover pixels: total size is not simply the sum of the parts`
* `paper_test.cpp: cover pixels: canvas is narrower than the unfold for A4 at 300 DPI`
* `paper_test.cpp: cover pixels: invalid spine width is rejected`
* `py_numeric_test.cpp: //: cover canvas centring depends on floor division`

名称中未直接体现的要求（不等于未测试，但需要人工确认）：普通/拼贴/双页、勒口开关、书脊0/小数、展开>画布、负偏移

### PDF

要求：空输入、多页、不同尺寸、密码/损坏、指定DPI、取消

匹配到的用例：

* `batch_pipeline_test.cpp: a valid split -> pdf chain runs and produces both outputs`
* `cover_organize_test.cpp: cover canvas export writes a windowed canvas at the cover DPI`
* `export_services_test.cpp: collage export at full resolution produces the legacy 300 DPI canvas`
* `export_services_test.cpp: images to PDF produces a real multi-page document`
* `export_services_test.cpp: PDF to images renders every page as a numbered PNG`
* `export_services_test.cpp: PDF to images uses sequential naming in toolbox mode`
* `export_services_test.cpp: images to PDF with no input is an explicit error`
* `export_services_test.cpp: PDF to images on a missing file is reported as missing`
* `fault_injection_test.cpp: a PDF whose input list becomes empty is an error, never an empty document`
* `format_matrix_test.cpp: each corrupt fixture is an EXPLICIT error, never a blank image`
* `integration_test.cpp: the PDF toolbox chain converts images to PDF and back`
* `m1_slice_test.cpp: PNG metadata carries the requested DPI without changing pixels`
* `m1_slice_test.cpp: images become a PDF and come back as PNG pages`
* `m1_slice_test.cpp: the PDF adapter reports a password-protected file clearly`
* `m1_slice_test.cpp: PDFium is available and reports its pinned build`
* `paper_test.cpp: collage canvas is the fixed 300-DPI table`
* `paper_test.cpp: collage canvas cannot scale with the DPI setting`
* `paper_test.cpp: cover canvas scales with DPI, unlike the collage canvas`
* `paper_test.cpp: cover pixels: canvas is narrower than the unfold for A4 at 300 DPI`
* `project_store_test.cpp: a corrupt project file is rejected, not treated as empty`
* `project_store_test.cpp: a corrupt legacy config is refused`
* `py_numeric_test.cpp: round: A4 width at 300 DPI is a true .5 tie`

名称中未直接体现的要求（不等于未测试，但需要人工确认）：空输入、多页、不同尺寸、密码/损坏、指定DPI、取消

### 批处理

要求：顺序非法、阶段失败、空产物、已有数字目录、保留标记、依赖阻断

匹配到的用例：

* `batch_pipeline_test.cpp: step contracts declare their types and final is terminal`
* `batch_pipeline_test.cpp: an empty pipeline is rejected`
* `batch_pipeline_test.cpp: a step placed after the terminal step is rejected`
* `batch_pipeline_test.cpp: a type mismatch is caught BEFORE any work runs`
* `batch_pipeline_test.cpp: a stale two-digit directory is NOT picked up as a step input`
* `command_router_test.cpp: a stale plan id is rejected instead of reused`
* `file_safety_test.cpp: a stale staging directory is not left behind after success`
* `job_manager_test.cpp: cancelling is not a terminal state`
* `job_manager_test.cpp: a successful job reaches a terminal success state`
* `job_manager_test.cpp: a body returning a non-terminal state is reported as a failure`

名称中未直接体现的要求（不等于未测试，但需要人工确认）：顺序非法、阶段失败、空产物、已有数字目录、保留标记、依赖阻断

### 文件安全

要求：同源目标、嵌套、跨卷、已有输出、长路径、中文、只读、磁盘满

匹配到的用例：

* `fault_injection_test.cpp: a read-only destination is refused before any rendering`
* `file_output_test.cpp: preflight reports insufficient disk space instead of failing later`
* `file_safety_test.cpp: a read-only source directory still allows a read-only export`
* `long_path_test.cpp: a long path containing non-ASCII names works together`

名称中未直接体现的要求（不等于未测试，但需要人工确认）：同源目标、嵌套、跨卷、已有输出、长路径、中文、只读、磁盘满

### 文件变化

要求：预览后替换、执行中删除、同大小mtime变更、恢复时变化

匹配到的用例：

* `asset_services_test.cpp: a missing folder is reported as missing`
* `batch_pipeline_test.cpp: a stale two-digit directory is NOT picked up as a step input`
* `command_router_test.cpp: a grant on a missing directory is refused`
* `command_router_test.cpp: a stale plan id is rejected instead of reused`
* `command_router_test.cpp: projects.load reports a missing asset rather than dropping it`
* `cover_organize_test.cpp: tidy reports a missing candidate instead of failing the whole run`
* `cover_test.cpp: a missing image becomes a background-only region`
* `export_services_test.cpp: collage export refuses a missing asset rather than rendering a gap`
* `export_services_test.cpp: PDF to images on a missing file is reported as missing`
* `fault_injection_test.cpp: an asset deleted mid-run is reported, not skipped silently`
* `file_output_test.cpp: verification catches a staged file whose size changed`
* `file_safety_test.cpp: a stale staging directory is not left behind after success`
* `format_matrix_test.cpp: a missing file is ASSET_MISSING, which is distinct from a format error`
* `project_store_test.cpp: a missing asset is marked and counted, never silently dropped`
* `project_store_test.cpp: a changed asset is detected by size or modification time`

名称中未直接体现的要求（不等于未测试，但需要人工确认）：预览后替换、执行中删除、同大小mtime变更、恢复时变化

### 任务状态

要求：多次提交、取消竞态、关闭窗口、旧预览晚到、事件丢失重连

匹配到的用例：

* `batch_pipeline_test.cpp: cancelling the batch stops it and reports what completed`
* `command_router_test.cpp: jobs.start refuses an unsupported operation by name`
* `command_router_test.cpp: jobs.start runs a real export and reports a job id`
* `command_router_test.cpp: jobs.start runs a real cover export`
* `command_router_test.cpp: jobs.start runs a real tidy that quarantines instead of deleting`
* `command_router_test.cpp: jobs.start requires an output grant for export operations`
* `command_router_test.cpp: jobs.list and jobs.get answer consistently for an empty manager`
* `command_router_test.cpp: a cancelled folder dialog grants nothing`
* `export_services_test.cpp: a cancelled export leaves no output directory behind`
* `fault_injection_test.cpp: a cancelled tidy reports exactly which moves already happened`
* `integration_test.cpp: a job can be cancelled and reports the cancellation truthfully`
* `job_manager_test.cpp: job states have the documented wire names`
* `job_manager_test.cpp: cancelling is not a terminal state`
* `job_manager_test.cpp: a successful job reaches a terminal success state`
* `job_manager_test.cpp: a failing job reports failure with its error code`
* `job_manager_test.cpp: cancel is a request that a cooperative job observes`
* `job_manager_test.cpp: a job that already produced output reports success even if cancel arrived`
* `job_manager_test.cpp: the queue is bounded and rejects overflow explicitly`
* `job_manager_test.cpp: concurrency is bounded by max_concurrent_jobs`
* `job_manager_test.cpp: every event carries a monotonically increasing sequence per job`
* `job_manager_test.cpp: cancel of an unknown or finished job is a harmless false`
* `protocol_test.cpp: an event carries its sequence, job and payload`
* `protocol_test.cpp: an event without a job omits the job fields rather than sending null`

名称中未直接体现的要求（不等于未测试，但需要人工确认）：多次提交、取消竞态、关闭窗口、旧预览晚到、事件丢失重连

### 持久化

要求：损坏JSON、旧任务名/字符串值、缺失资产、写入失败、未知字段

匹配到的用例：

* `batch_pipeline_test.cpp: batch operation ids parse from both stable ids and legacy labels`
* `command_router_test.cpp: a project round-trips through the protocol`
* `command_router_test.cpp: projects.load reports a missing asset rather than dropping it`
* `command_router_test.cpp: settings.migrateLegacy produces a recipe from a real legacy config`
* `cover_organize_test.cpp: cover size export writes the legacy text report`
* `cover_test.cpp: ported cover geometry matches the legacy engine`
* `cover_test.cpp: spine colour parsing matches the legacy fallback`
* `cover_test.cpp: size export text keeps the legacy format`
* `export_services_test.cpp: collage export at full resolution produces the legacy 300 DPI canvas`
* `format_matrix_test.cpp: an animated GIF yields its FIRST frame, matching legacy semantics`
* `format_matrix_test.cpp: each corrupt fixture is an EXPLICIT error, never a blank image`
* `imposition_test.cpp: ported imposition matches the legacy engine on all golden cases`
* `imposition_test.cpp: chapter marker is a substring test on the base name, as in legacy`
* `imposition_test.cpp: export names follow the legacy numbering rules`
* `layout_test.cpp: ported layout geometry matches the legacy renderer`
* `layout_test.cpp: contain fit honours the legacy centre-axis alignment`
* `layout_test.cpp: page number centre matches the legacy landscape formula`
* `paper_test.cpp: paper table has the same 40 entries as the legacy dict`
* `project_store_test.cpp: a project round-trips through save and load`
* `project_store_test.cpp: asset references are stored relative to the project file`
* `project_store_test.cpp: an unsupported schema version is refused rather than misread`
* `project_store_test.cpp: a corrupt project file is rejected, not treated as empty`
* `project_store_test.cpp: a save failure leaves the previous valid project intact`
* `project_store_test.cpp: unknown fields survive a load/save round trip`
* `project_store_test.cpp: a legacy config migrates with its values preserved`
* `project_store_test.cpp: a legacy config with string numbers produces migration notes`
* `project_store_test.cpp: a corrupt legacy config is refused`
* `project_store_test.cpp: a legacy config with a UTF-8 BOM is accepted`

名称中未直接体现的要求（不等于未测试，但需要人工确认）：损坏JSON、旧任务名/字符串值、缺失资产、写入失败、未知字段

### 宿主

要求：Runtime缺失、无网络、非管理员、100/150/200%DPI、键盘操作

由脚本而非 TEST_CASE 覆盖：

* tools/verify_dpi_scaling.py (layout at three window sizes against the packaged EXE)
* tools/capture_workspaces.py (all eight panels render, process stays alive)
* tools/measure_webview_tree.py (WebView2 child processes appear)
* native/host/src/webview_host.cpp: webview2_runtime_available() gates a native MessageBoxW

匹配到的用例：

* `webview_runtime_test.cpp: the runtime probe finds the installed WebView2 runtime`
* `webview_runtime_test.cpp: an empty pv value is not treated as an installed runtime`
* `webview_runtime_test.cpp: the host refuses to start without a runtime, instead of crashing later`

名称中未直接体现的要求（不等于未测试，但需要人工确认）：Runtime缺失、无网络、非管理员、100/150/200%DPI、键盘操作

### 发布

要求：无Python/Node目标机、干净目录解压启动

由脚本而非 TEST_CASE 覆盖：

* tools/verify_package.py (PE imports prove no Python/Qt/Node/debug CRT; launches the packaged EXE; extracts the zip to a clean temp dir)


名称中未直接体现的要求（不等于未测试，但需要人工确认）：无Python/Node目标机、干净目录解压启动
