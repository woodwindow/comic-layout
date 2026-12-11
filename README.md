# 漫画拼贴工作室

一款 Windows x64 桌面排版工具。将一册漫画原稿从散图整理成可双面打印的拼版，检查每张纸的正反面，再导出 PNG 或合并为 PDF。适合需要处理跨页、骑马钉装订和国漫／日漫阅读方向的场景。

## 下载与启动

1. 从 [1.0 发布页](https://github.com/woodwindow/comic-layout/releases/tag/v1.0) 下载 **comic-layout-1.0-windows-x64.zip**。
2. 完整解压到一个文件夹，保留同目录的 `pdfium.dll`，双击 `ComicCollageStudioNative.exe`。
3. 如果系统提示缺少浏览器运行时，请安装 [Microsoft Edge WebView2 Runtime](https://developer.microsoft.com/microsoft-edge/webview2/) 后重新启动。

## 排一本漫画

1. 在 **排序命名** 中打开原稿文件夹，拖动缩略图调整页序。遇到双页扫描图，可在 **自动分割** 中核对左右页，再将结果送入拼贴。
2. 在 **漫画拼贴** 中选择纸型、装订方式和阅读方向。先在 **成书顺序** 核对读者看到的页序，再切到 **打印拼版** 检查每张纸的正背面、跨页和补白。
3. 导出 PNG 后可将本次成品送入 **工具箱** 生成 PDF。正式印刷前，建议先取一帖样张核对打印机的双面翻转方向。

**图片选取** 可标记选页并导出副本。**封面生成** 可设置封底、书脊、封面和勒口。多册共用一套参数时，可在 **批量处理** 先试排一本，再运行整批。**最终整理** 支持预览目标位置及冲突，再确认移动。

## 源码与文档

| 目录 | 内容 |
| --- | --- |
| [native](native) | C++20 排页与渲染、文件操作、任务调度和 WebView2 桌面宿主 |
| [frontend](frontend) | Svelte 与 TypeScript 工作区界面，构建后嵌入 EXE |
| [tests](tests) | 原生测试、印刷页序等参考数据和格式样本 |
| [schemas](schemas) | 前端与桌面宿主的通信协议及请求、响应样本 |
| [tools](tools) | 依赖准备、资源嵌入、测试数据与发布打包脚本 |

[从源码构建](docs/BUILD.md) · [1.0 发布说明](docs/releases/v1.0.md)
