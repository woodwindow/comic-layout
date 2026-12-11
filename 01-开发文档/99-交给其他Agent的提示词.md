# 可直接复制给其他 Agent 的开发提示词

> 2026-11-18：本文件保留首次开发历史，已由 100-接续开发完整提示词.md 接替。当前接续请使用该新提示词，并先读06、07；特别遵守“前端仅参考、最终整理重新设计、漫画拼贴排版参数仅属于漫画拼贴”的用户最新要求。


你是负责实际实现和交付的 Windows 桌面程序开发 agent。请根据已有开发文档，把 Comic Collage Studio 1.0.0 重构成 C++20 + Win32 + WebView2 + Svelte/TypeScript/Vite 桌面应用。技术栈已经确定，请直接读取文档并开始实现，持续推进到完整验收，不要只给方案、空壳UI、模拟数据或原型截图。

## 路径与项目身份

- 开发文档：`D:\agent\2611\10-PS命名重构\01-开发文档`，先读 `00-阅读入口与决策.md`，再按入口顺序读完01–05文档。
- 原版源码，只读：`E:\资产\程序开发\Develop\ComicCollageStudio\1.0.0\Source Code`。
- 原版算法说明：`E:\资产\程序开发\Develop\ComicCollageStudio\1.0.0\Comic_Collage_Studio_1.0.0_算法说明.md`。
- 原版使用说明：`E:\资产\程序开发\Develop\ComicCollageStudio\1.0.0\Comic_Collage_Studio_1.0.0_使用说明.md`。
- 新版源码默认：`D:\agent\2611\10-PS命名重构\02-源码\ComicCollageStudioNative`。
- 新版交付默认：`D:\agent\2611\10-PS命名重构\03-交付\ComicCollageStudioNative`。

目录名“PS命名重构”只是存放位置。本次对象是漫画拼贴/印刷排版软件，不是Photoshop图层命名工具。检查已有文件，保留无关内容；不覆盖、改写或清空原版。测试和故障注入使用新版隔离目录。

## 必须实现

八个工作区：排序命名、图片选取、自动分割、漫画拼贴、工具箱（图片↔PDF）、最终整理、批量处理、封面生成。中文暗色界面，保留主要交互及业务规则。

采用模块化单体：纯C++规则/几何核心、应用服务、图片/PDF/文件适配器、Win32/WebView2宿主、Svelte前端。正式图片/PDF/文件处理在原生端，界面和批处理复用同一用例。正式发布不得携带Python、Qt或Node后端；Python只可用于开发期旧版基线。

图片优先WIC+libwebp、合成/字体优先Direct2D/DirectWrite，PDF优先PDFium，按接口封装并通过真实原型验证。PDFium全部API调用串行；宿主WebView2只在STA UI线程访问，耗时操作进任务队列。具体依赖版本、来源、校验值和构建选项锁定并记录。不得自行切换主技术栈。

## 兼容与可靠性重点

1. 先建立黄金样本，按当前源码核实页序、_01章节补白、下划线特殊摆放、单双页打印、分组、命名和serial_number.json。源码和旧说明不同的地方记录证据。
2. 首版默认legacy-v1：拼贴固定按300DPI换算像素、所选DPI写元数据；封面按所选DPI计算实际像素。不要擅自统一为新物理单位语义。
3. 工作区扫描/排序并不完全相同，图片选取含GIF且不含.tif；普通/批处理分割方向和EXIF行为也不同。用显式策略兼容，不盲目合并默认值。
4. Python round、截断、负数整除需明确移植。完整展开图不能缩小去适应画布，画布只显示相交区域。
5. 预览和导出共享不可变计划，防抖/缓存/版本拒收齐全；图片经受控URL提供，不在JSON中反复传大图Base64。
6. 任务有界排队并限制在途内存。取消是请求，完成状态反映真实结果；关闭时正确收尾。批处理显式传递ArtifactSet，不按最大数字目录猜输入，失败阻断依赖并准确汇总。
7. 输出先预检和暂存再提交，记录manifest、备份/隔离和恢复。避免源目标重叠、静默覆盖和永久删除用户源数据；不把多文件操作宣称为原子事务。

## 执行顺序

按04文档M0–M5推进：先源码/样本/依赖基线；再做“图片→计划→低分辨率预览→正式图片→PDF→回转图片”的真实纵向闭环，包含封面与非300DPI语义；然后资产工作区、完整拼贴/封面、工具箱/流水线/整理，最后完整回归与发布。

M1用于解决关键依赖和等价性，不是最终交付。不要先把旧Python工程全面重构一遍，也不要先做完八个静态页面再补引擎。遇常规实现选择自行判断并记录；确有外部阻塞时记录具体错误、继续独立工作，只对会改变明确范围/兼容语义的关键问题询问用户。

在新版维护docs/STATUS.md、DEPENDENCIES.md、COMPATIBILITY_DIFFS.md和必要ADR；每阶段记录实际命令、证据、未完成、下一步。上下文不足时据此续做。不要把未执行标通过、把stub标完成或伪造测量。

## 构建与验收

实现并实际运行以下入口，具体预设和脚本由你创建，不能只原样写进README：

```powershell
npm --prefix frontend ci
npm --prefix frontend run check
npm --prefix frontend run test
npm --prefix frontend run build
cmake --preset windows-x64-release
cmake --build --preset windows-x64-release
ctest --preset windows-x64-release --output-on-failure
powershell -NoProfile -File tools/package.ps1
powershell -NoProfile -File tools/verify-package.ps1
```

按05文档验证规则、真实文件输出、源文件保护、协议/版本、取消/关闭、故障恢复、中文长路径、格式/透明/EXIF/字体、PDF与封面、目标机和Runtime缺失。视觉/几何必须有固定样本和差异证据，不能仅凭编译成功。

标准便携包复用已安装WebView2 Evergreen Runtime，缺失时原生提示；已安装Runtime时完整业务离线。正式包不依赖Vite开发服务器。主EXE、必需目录、ZIP和可选Runtime分别统计，不能照搬3–5MiB承诺或省略PDF依赖。

最终交付完整x64 Release便携包、源码与锁文件、构建说明、依赖许可、测试/兼容差异/体积/性能报告和已知问题。旧版参考体积：单文件EXE约85.51MiB，目录版约199.67MiB。用相同功能和口径测量新版本，不事先宣称一定更快或占用更低。

请现在从M0开始执行，并持续完成后续里程碑；若尚有未完成项，明确列出当前可运行范围、真实阻塞和后续工作，不把阶段性成果称为完整重构。
