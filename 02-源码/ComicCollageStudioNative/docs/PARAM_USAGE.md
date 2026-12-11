# 参数使用核对

本文件由 `tools/check_param_usage.py` 生成。这与「字段名核对」是**另一类**缺陷：字段名核对检查「页面读取了宿主从不发送的字段」；这里检查「页面发送了宿主从不读取的参数」。后者不会报错——宿主会静默使用默认值，只是行为不是页面所要求的。

触发本例的真实缺陷：`assets.scan` 被调用时传入 `probeDimensions`，而路由读取的是 `withDetails`，因此「请求尺寸」这个参数完全无效，却没有产生任何错误。

## 方法

从 `hostClient.ts` 提取每个方法实际发送的参数键，从 `command_router.cpp` 提取每个方法实际读取的键，两者相减。

## 结果

| 方法 | 页面发送 | 宿主读取 | 被忽略的参数 |
| --- | ---: | ---: | --- |
| `assets.scan` | 1 | 4 | 无 |
| `batch.preflight` | 0 | 0 | 无 |
| `dialogs.selectDirectory` | 0 | 1 | 无 |
| `dialogs.selectFiles` | 0 | 2 | 无 |
| `files.list` | 0 | 0 | 无 |
| `grants.list` | 0 | 0 | 无 |
| `jobs.get` | 0 | 1 | 无 |
| `jobs.start` | 2 | 41 | 无 |
| `plans.buildImposition` | 1 | 37 | 无 |
| `previews.request` | 0 | 5 | 无 |
| `previews.thumbnail` | 1 | 3 | 无 |

## 详情

### assets.scan

页面发送：`directoryGrantId`

宿主读取：`directoryGrantId`、`filesystemOrder`、`probeDimensions`、`workspace`

无被忽略的参数。

宿主支持但页面未使用（不是缺陷，但说明该能力界面上不可达）：`filesystemOrder`、`probeDimensions`、`workspace`

### batch.preflight

页面发送：

宿主读取：

无被忽略的参数。

### dialogs.selectDirectory

页面发送：

宿主读取：`purpose`

无被忽略的参数。

宿主支持但页面未使用（不是缺陷，但说明该能力界面上不可达）：`purpose`

### dialogs.selectFiles

页面发送：

宿主读取：`purpose`、`save`

无被忽略的参数。

宿主支持但页面未使用（不是缺陷，但说明该能力界面上不可达）：`purpose`、`save`

### files.list

页面发送：

宿主读取：

无被忽略的参数。

### grants.list

页面发送：

宿主读取：

无被忽略的参数。

### jobs.get

页面发送：

宿主读取：`jobId`

无被忽略的参数。

宿主支持但页面未使用（不是缺陷，但说明该能力界面上不可达）：`jobId`

### jobs.start

页面发送：`...(spread)`、`operation`

宿主读取：`baseName`、`batchCompatible`、`bookLandscape`、`bookPaper`、`canvasPaper`、`cropMarks`、`digits`、`direction`、`doubleExport`、`dpi`、`fallbackDpi`、`fileName`、`format`、`height`、`hideHorizontalCropMarks`、`images`、`items`、`keep`、`landscape`、`name`、`operation`、`orderedSources`、`outputFile`、`outputGrantId`、`path`、`pdfExportDpi`、`pdfFileId`、`pdfPath`、`planId`、`planVersion`、`puzzleMode`、`selected`、`separateUnselected`、`showFlap`、`spineColor`、`spineWidthMm`、`startNumber`、`stemPrefixed`、`steps`、`unselectedSources`、`width`

无被忽略的参数。

宿主支持但页面未使用（不是缺陷，但说明该能力界面上不可达）：`baseName`、`batchCompatible`、`bookLandscape`、`bookPaper`、`canvasPaper`、`cropMarks`、`digits`、`direction`、`doubleExport`、`dpi`、`fallbackDpi`、`fileName`、`format`、`height`、`hideHorizontalCropMarks`、`images`、`items`、`keep`、`landscape`、`name`、`orderedSources`、`outputFile`、`outputGrantId`、`path`、`pdfExportDpi`、`pdfFileId`、`pdfPath`、`planId`、`planVersion`、`puzzleMode`、`selected`、`separateUnselected`、`showFlap`、`spineColor`、`spineWidthMm`、`startNumber`、`stemPrefixed`、`steps`、`unselectedSources`、`width`

### plans.buildImposition

页面发送：`...(spread)`

宿主读取：`__error`、`activeWorkspace`、`assetId`、`assets`、`baseMode`、`bookLandscape`、`bookPaper`、`canvasPaper`、`code`、`coverDpi`、`details`、`dpi`、`fillBlank`、`fontPath`、`margin`、`message`、`name`、`nameDigits`、`orientation`、`pageFontSize`、`pageOffsetX`、`pageOffsetY`、`paper`、`path`、`printOrder`、`projectId`、`readingDirection`、`retryable`、`sheetsPerGroup`、`showFlap`、`showGuides`、`showPageNumbers`、`spacing`、`spineColor`、`spineWidthMm`、`startNumber`、`title`

无被忽略的参数。

宿主支持但页面未使用（不是缺陷，但说明该能力界面上不可达）：`__error`、`activeWorkspace`、`assetId`、`assets`、`baseMode`、`bookLandscape`、`bookPaper`、`canvasPaper`、`code`、`coverDpi`、`details`、`dpi`、`fillBlank`、`fontPath`、`margin`、`message`、`name`、`nameDigits`、`orientation`、`pageFontSize`、`pageOffsetX`、`pageOffsetY`、`paper`、`path`、`printOrder`、`projectId`、`readingDirection`、`retryable`、`sheetsPerGroup`、`showFlap`、`showGuides`、`showPageNumbers`、`spacing`、`spineColor`、`spineWidthMm`、`startNumber`、`title`

### previews.request

页面发送：

宿主读取：`canvasIndex`、`planId`、`planVersion`、`requestGeneration`、`targetLongEdge`

无被忽略的参数。

宿主支持但页面未使用（不是缺陷，但说明该能力界面上不可达）：`canvasIndex`、`planId`、`planVersion`、`requestGeneration`、`targetLongEdge`

### previews.thumbnail

页面发送：`assetId`

宿主读取：`assetId`、`fileId`、`targetLongEdge`

无被忽略的参数。

宿主支持但页面未使用（不是缺陷，但说明该能力界面上不可达）：`fileId`、`targetLongEdge`

## 结论

所有方法中，页面发送的每个参数宿主都实际读取，没有静默忽略的情况。

**限制**：本核对基于源码文本提取，不是运行时追踪。参数被读取但语义被误用（例如把像素当毫米）不在本检查范围内。
