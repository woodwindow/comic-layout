# 交付说明

本目录由 `tools/package.ps1` 生成，不是手工维护的。重新打包会整体替换本目录。

```
03-交付/ComicCollageStudioNative/
  portable-x64/                          可直接运行的完整目录
    ComicCollageStudioNative.exe         主程序（前端资源已内嵌）
    pdfium.dll                           PDF 渲染库
    README.txt                           中文用户说明
    licenses/                            依赖许可证
      PDFium.txt  PDFium-third-party/  libwebp.txt  libwebp-PATENTS.txt
      nlohmann-json.txt  WebView2.txt
  ComicCollageStudioNative-x64.zip       上述目录的压缩包
  source/                                可复现源码与锁文件
    ComicCollageStudioNative-source.zip
  reports/                               验收与测量报告
    TEST_REPORT.md                       实际运行的测试结果
    SIZE_REPORT.md                       实测体积与旧版对比
    PERFORMANCE_REPORT.md                实测启动耗时与环境
    COMPATIBILITY_DIFFS.md               兼容性差异
    BUILD_MANIFEST.json                  文件清单与 SHA-256
    KNOWN_ISSUES.md                      如实的能力缺失清单
```

## 复现方式

在源码根目录（`02-源码/ComicCollageStudioNative`）执行：

```powershell
# 1. 准备锁定版本的依赖（首次，幂等）
powershell -NoProfile -File tools/prepare-deps.ps1

# 2. 构建前端并生成嵌入资源
npm --prefix frontend ci
npm --prefix frontend run check
npm --prefix frontend run test
npm --prefix frontend run build
python tools/embed_frontend.py

# 3. 构建原生并测试
. .\tools\env.ps1
cmake --preset windows-x64-release
cmake --build --preset windows-x64-release
ctest --preset windows-x64-release --output-on-failure

# 4. 打包并验证（打包会自动生成 reports/）
powershell -NoProfile -File tools/package.ps1
powershell -NoProfile -File tools/verify-package.ps1
```

`tools/verify-package.ps1` 退出码为 0 才表示包可用。它检查：必需文件齐全、EXE 为
PE64 GUI 且不依赖 Python/Qt/Node/调试版 CRT、pdfium.dll 存在且被导入、前端确实内嵌、
许可证齐全、报告存在且记录的退出码为 0、清单哈希与磁盘一致、ZIP 解压后可直接运行、
以及实际启动一次。

## 运行前提

* Windows 10 1809+ / Windows 11，x64。
* Microsoft Edge WebView2 运行时（Evergreen）。**不随包分发**：Windows 11 通常自带，
  Windows 10 可能需要先到官方页面安装。安装后全部业务可完全离线使用。
* 不需要 Python、Node、Qt 或 MSVC。

## 当前完成度

**八个工作区界面全部实现并验证可用**：排序命名、图片选取、自动分割、漫画拼贴、
工具箱、最终整理、批量处理、封面生成。由 `tools/capture_workspaces.py` 启动打包后的
程序、逐个点击侧栏并截图确认：8/8 截图成功且进程全程存活。

**全部十一个业务操作有原生实现并通过测试**：`exportOrder`、`exportSelection`、
`splitImages`、`exportCollage`、`imagesToPdf`、`pdfToImages`、`exportCoverCanvas`、
`exportCoverUnfold`、`exportCoverSizes`、`organizeOutput`、`runBatch`。

**项目持久化已实现**：`projects.save` / `projects.load`，原子写入、相对资源引用、
未知版本拒绝、缺失/变更资源标记而非丢弃。

**旧版配置迁移已实现**：`settings.migrateLegacy`，处理字符串形式的数字、UTF-8 BOM、
未知纸张名，并指出旧版三处默认值互相冲突。旧文件只读。

**批量流水线已实现**：类型化产物（imageSet / groupedImageSet / pdfSet / organizedSet）、
预检类型校验、失败阻断依赖而其他书籍继续。测试刻意放入一个诱人的陈旧 `05` 目录，
证明运行器不会误取它——这正是旧版流水线的缺陷。

完整的能力缺失清单见 `reports/KNOWN_ISSUES.md`；未执行的验证项在同文件与
`reports/TEST_REPORT.md` 中逐条列出，不得视为通过。
