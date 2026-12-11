# 漫画拼贴工作室

用于 Windows x64 的漫画整理与排版工具，支持图片选取、跨页拆分、拼贴排版、封面生成和批量处理。

## 运行便携版

下载并完整解压 [Windows x64 便携包](03-交付/ComicCollageStudioNative/ComicCollageStudioNative-x64.zip)，然后双击 `ComicCollageStudioNative.exe`。请保留同目录的 `pdfium.dll`，并确保电脑已安装 Microsoft Edge WebView2 Runtime。

## 项目入口

- [原生应用源码](02-源码/ComicCollageStudioNative) 包含 C++ 后端、Svelte 前端、测试和打包脚本。
- [开发文档](01-开发文档/00-阅读入口与决策.md) 记录功能规格、架构和验收约定。
- [印刷样张](03-交付/ComicCollageStudioNative/acceptance/打印样张) 包含中式与日式翻页方向的横向、纵向 PDF 和裁折说明。
- [前端概念稿](04-前端概念稿/ComicCollageStudio-Concept) 可用目录中的 `打开预览.cmd` 离线浏览。
