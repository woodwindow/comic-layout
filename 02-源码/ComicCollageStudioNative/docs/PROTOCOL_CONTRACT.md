# 协议契约核对

本文件由 `tools/verify_protocol_contract.py` 生成。前端（TypeScript）与原生路由（C++）是两个代码库，共享的结构是**手工维护**的——没有任何东西强制两边一致。字段改名或可选性变化在两边都能编译，然后在运行时变成 `undefined`，这正是单侧单元测试抓不到的一类缺陷。

## 方法

1. 解析 `frontend/src/lib/hostClient.ts` 中每个 `export interface` 声明的字段；
2. 用 `ccs_protocol_probe` **实际调用**原生路由，取回真实响应 JSON；
3. 比对：客户端读取但宿主从不发送的字段是**违约**；宿主发送而客户端忽略的字段只是冗余，列出来供参考。

### 两处例外，用源码核对而非实时响应

`JobAccepted` 与 `JobInfo` 的「成功响应」形状无法在非交互探针里取得：观测它必须真正启动一个任务，而任务会阻塞进程退出（第一版就是这样写的，结果整个核对超时、什么证据都没产出——比浅一点但可靠的检查更糟）。

因此这两项改为读取 `command_router.cpp` 中 `jobs_start` / `jobs_get` 实际构造的JSON 键名。**这是源码级证据，不是实时捕获**，强度低于前三项，表格中已标注区分。

## 比对结果

| 接口 | 方法 | 证据 | 客户端字段数 | 宿主字段数 | 缺失 |
| --- | --- | --- | ---: | ---: | --- |
| ScanResult | `assets.scan` | 实时响应 | 3 | 3 | 无 |
| ImpositionResult | `plans.buildImposition` | 实时响应 | 6 | 11 | 无 |
| PreviewResult | `previews.request` | 实时响应 | 6 | 9 | 无 |
| JobAccepted | `jobs.start` | 源码（`command_router.cpp:jobs_start`） | 1 | 6 | 无 |
| JobInfo | `jobs.get` | 源码（`command_router.cpp:jobs_get`） | 9 | 14 | 无 |
| BatchPreflight | `batch.preflight` | 实时响应 | 8 | 9 | 无 |
| CoverPreview | `covers.preview` | 实时响应 | 10 | 10 | 无 |

## 逐接口详情

### ScanResult

客户端声明：`assets`、`policy`、`skipped`

宿主返回：`assets`、`policy`、`skipped`

无缺失字段。

### ImpositionResult

客户端声明：`canvasCount`、`canvases`、`logicalPageCount`、`planId`、`planVersion`、`warnings`

宿主返回：`canvasCount`、`canvases`、`fileName`、`groupDir`、`index`、`logicalPageCount`、`pages`、`planId`、`planVersion`、`serialMapping`、`warnings`

无缺失字段。

宿主额外发送（客户端未使用，不构成违约）：`fileName`、`groupDir`、`index`、`pages`、`serialMapping`

### PreviewResult

客户端声明：`height`、`mimeType`、`previewId`、`previewUrl`、`warnings`、`width`

宿主返回：`canvasIndex`、`height`、`mimeType`、`planId`、`planVersion`、`previewId`、`previewUrl`、`warnings`、`width`

无缺失字段。

宿主额外发送（客户端未使用，不构成违约）：`canvasIndex`、`planId`、`planVersion`

### JobAccepted

客户端声明：`jobId`

宿主返回：`jobId`、`leftCover`、`leftFlap`、`rightCover`、`rightFlap`、`spine`

无缺失字段。

宿主额外发送（客户端未使用，不构成违约）：`leftCover`、`leftFlap`、`rightCover`、`rightFlap`、`spine`

### JobInfo

客户端声明：`completed`、`error`、`jobId`、`operation`、`phase`、`producedPaths`、`state`、`total`、`warnings`

宿主返回：`artifactSetId`、`completed`、`destination`、`error`、`items`、`jobId`、`message`、`operation`、`phase`、`producedPaths`、`source`、`state`、`total`、`warnings`

无缺失字段。

宿主额外发送（客户端未使用，不构成违约）：`artifactSetId`、`destination`、`items`、`message`、`source`

### BatchPreflight

客户端声明：`batchCompatibleDefault`、`bookCount`、`books`、`booksWithoutImages`、`pipelineValid`、`problems`、`root`、`steps`

宿主返回：`batchCompatibleDefault`、`bookCount`、`books`、`booksWithoutImages`、`pipelineValid`、`problems`、`root`、`stepCount`、`steps`

无缺失字段。

宿主额外发送（客户端未使用，不构成违约）：`stepCount`

### CoverPreview

客户端声明：`cropMarksInPreview`、`geometry`、`height`、`pageCount`、`previewId`、`previewUrl`、`scale`、`sizesText`、`unfoldExceedsCanvas`、`width`

宿主返回：`cropMarksInPreview`、`geometry`、`height`、`pageCount`、`previewId`、`previewUrl`、`scale`、`sizesText`、`unfoldExceedsCanvas`、`width`

无缺失字段。

## 结论

所有被核对的接口都没有缺失字段：客户端读取的每个字段，宿主都确实发送。

**限制**：本核对只比较**字段名是否存在**，不比较类型（`number` 与 `string`）、取值范围或语义。字段名一致但类型不符仍可能在运行时出错；那属于类型层面的契约，需要由 `frontend/src/lib/protocol.test.ts` 与原生 `protocol_test` 各自覆盖。
