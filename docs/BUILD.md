# 从源码构建

在 Windows x64 上安装 Visual Studio C++ 桌面开发工具和 Windows SDK、CMake 3.28 或以上版本、Ninja、Node.js（含 npm）及 Python 3。构建脚本会从 Visual Studio 安装目录加载 MSVC、CMake 和 Ninja。运行桌面程序还需要 Microsoft Edge WebView2 Runtime。

## 编译

从仓库根目录打开 PowerShell，依次执行以下命令。依赖准备脚本按 `third_party/manifest.json` 下载并校验 WebView2 SDK、PDFium、libwebp 和 nlohmann/json。CMake 会安装前端锁文件中的依赖、构建界面并将资源嵌入程序。

```powershell
. .\tools\env.ps1
.\tools\prepare-deps.ps1
cmake --preset windows-x64-release
cmake --build --preset windows-x64-release
```

编译结果位于 `build/windows-x64-release/bin/`。运行其中的 `ComicCollageStudioNative.exe`，并将 `pdfium.dll` 保留在同一目录。

## 验证与打包

```powershell
ctest --preset windows-x64-release --output-on-failure
npm.cmd --prefix frontend run check
npm.cmd --prefix frontend test
python tools/package_release.py
```

打包脚本将运行文件、使用说明和第三方许可整理到 `release/v1.0/windows-x64/`，并在上一级生成便携 ZIP 和 SHA-256 清单。源码仓库通过 Git 标签标记发布版本，编译产物通过 GitHub Release 分发。
