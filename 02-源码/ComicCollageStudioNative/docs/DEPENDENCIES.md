# 第三方依赖

本文件由 `tools/write_dependency_doc.py` 从 `third_party/manifest.json` **生成**，不是手工维护的。清单是唯一事实来源：`tools/prepare-deps.ps1` 按它的 URL 下载、按它的 SHA-256 校验后才解包。

生成时还会**对照实际交付**核对：清单里声明必须随包分发的文件是否真的在 `portable-x64` 中，以及声明的许可证文件是否存在。这样文档不会停留在「打算发布什么」，而是「实际发布了什么」。

## 依赖清单

| 依赖 | 版本 | 分发方式 | 许可证 |
| --- | --- | --- | --- |
| Microsoft.Web.WebView2 | 1.0.4314.35 | 静态链接（不单独分发文件） | `WebView2.txt` |
| PDFium | 160.0.8165.0 (chromium/8165) | 已随包分发（pdfium.dll） | `PDFium.txt`（上游依赖树） |
| nlohmann/json | 3.11.3 | 静态链接（不单独分发文件） | `nlohmann-json.txt`（packaging/licenses） |
| libwebp | 1.4.0 | 静态链接（不单独分发文件） | `libwebp.txt`（上游依赖树） |

## 详细信息

### Microsoft.Web.WebView2 1.0.4314.35

* 用途：WebView2 host control: embedded Chromium runtime, WebMessage bridge, WebResourceRequested.
* 包类型：`nupkg`
* 下载体积：9.36 MiB（9818548 B）
* SHA-256：`90778deb1b77e36292828b4b5833c9255c27533f40e0ddd55891ae718944edc4`
* 来源：https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/1.0.4314.35/microsoft.web.webview2.1.0.4314.35.nupkg
* 分发状态：静态链接（不单独分发文件）

### PDFium 160.0.8165.0 (chromium/8165)

* 用途：PDF page rendering (PDF -> PNG) and page assembly verification. build bblanchon/pdfium-binaries chromium/8165.
* 包类型：`tar.gz`
* 下载体积：3.86 MiB（4043420 B）
* SHA-256：`ca7338ae7779b8b1b82f4580305c4d762d214f8df1d54b47647fe3cc75989ded`
* 来源：https://github.com/bblanchon/pdfium-binaries/releases/download/chromium%2F8165/pdfium-win-x64.tgz
* 构建选项：`is_component_build=false is_debug=false pdf_enable_v8=false pdf_enable_xfa=false pdf_is_standalone=true pdf_use_partition_alloc=false target_cpu="x64" target_os="win"`
* 分发状态：已随包分发（pdfium.dll）

### nlohmann/json 3.11.3

* 用途：JSON parsing/serialisation for the project file, config migration and the host/frontend protocol.
* 包类型：`zip`
* 下载体积：293 KiB（299825 B）
* SHA-256：`a22461d13119ac5c78f205d3df1db13403e58ce1bb1794edc9313677313f4a9d`
* 来源：https://github.com/nlohmann/json/releases/download/v3.11.3/include.zip
* 分发状态：静态链接（不单独分发文件）

### libwebp 1.4.0

* 用途：WebP decode (and encode) so PNG/JPEG/BMP/TIFF/WebP support does not depend on an optional Store codec pack.
* 包类型：`tar.gz`
* 下载体积：4.08 MiB（4281370 B）
* SHA-256：`61f873ec69e3be1b99535634340d5bde750b2e4447caa1db9f61be3fd49ab1e5`
* 来源：https://storage.googleapis.com/downloads.webmproject.org/releases/webp/libwebp-1.4.0.tar.gz
* 分发状态：静态链接（不单独分发文件）

## 实际运行依赖

打包后的可执行文件只导入以下 DLL，全部是 Windows 系统组件或随包分发的 `pdfium.dll`；**不依赖 Python、Node、Qt 或调试版 CRT**：

```
ADVAPI32.dll  DWrite.dll   KERNEL32.dll  OLEAUT32.dll  SHELL32.dll
USER32.dll    bcrypt.dll   d2d1.dll      ole32.dll     pdfium.dll（随包）
```

该列表由 `tools/verify_package.py` 直接解析 PE 导入表得到，不是人工抄写。

## CRT 策略与分发依赖（04 §3）

构建使用 **静态链接 CRT**（`CMAKE_MSVC_RUNTIME_LIBRARY = MultiThreaded$<$<CONFIG:Debug>:Debug>`）。这是刻意的选择，理由如下：

* 便携包要能从任意目录直接运行。动态 CRT 需要目标机装有对应版本的 Microsoft Visual C++ 可再发行组件，缺失时表现为启动即报「找不到 VCRUNTIME140.dll」，而错误信息不会告诉用户要装什么。
* 静态链接把这个失败模式彻底消除，代价是 EXE 略大（约 1.3 MB，对比旧版 85.51 MiB 可忽略）。
* Debug 配置仍用动态调试 CRT（`MultiThreadedDebugDLL`），因为调试运行只发生在开发机；正式包永远是 Release，因此不携带调试版 CRT。

**这不是口头声明，而是从交付的可执行文件上验证的**：`tools/verify_package.py` 解析 PE 导入表，确认其中**没有**以下任一依赖：

```
VCRUNTIME140.dll   MSVCP140.dll   ucrtbase.dll   api-ms-win-crt-*
```

同时确认**没有** `vcruntimed` / `ucrtbased`（调试版 CRT），也没有 Python、Qt、Node 的运行时。因此目标机不需要安装任何 C++ 运行库。

## 版本锁定与校验

所有依赖固定到确切版本并在解包前校验 SHA-256，因此重复构建取到的是同一份代码。离线构建时可把归档放进 `third_party/cache/`，`prepare-deps.ps1` 会优先使用本地副本，仍然校验哈希。
