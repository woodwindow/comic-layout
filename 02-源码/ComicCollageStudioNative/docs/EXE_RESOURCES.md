# 可执行文件资源检查

本文件由 `tools/verify_exe_resources.py` 生成。它直接读取 PE 资源目录与清单字节，而不是凭印象断言，因此回归会失败而不是被忽略。

04 §3 要求：**「Windows 主入口使用 Unicode API，启用正确 DPI awareness、长路径相关 manifest 和图标」**。这三项在构建时都不会因为缺失而报错，所以需要一个显式检查。

## 为什么每一项都重要

| 声明 | 缺失的后果 |
| --- | --- |
| `longPathAware` | 超过 MAX_PATH 的路径行为不确定；程序的深路径输出正是依赖它 |
| `dpiAwareness` / `permonitorv2` | Windows 会位图拉伸窗口，150/200% 下界面模糊，多显示器下更明显 |
| `asInvoker` | 请求提权会破坏每用户安装；普通用户无法运行 |
| 图标 | 资源管理器与任务栏显示通用 EXE 图标，看起来像未完成 |
| 版本资源 | 属性页一片空白，无法判断版本 |
| `Unsigned build` | 04 §3 禁止在无签名时暗示可信发布者 |

## 检查结果

可执行文件：`03-交付\ComicCollageStudioNative\portable-x64\ComicCollageStudioNative.exe`

| 检查项 | 结果 | 说明 |
| --- | --- | --- |
| `manifest longPathAware` | 通过 | present |
| `manifest dpiAwareness` | 通过 | present |
| `manifest permonitorv2` | 通过 | present |
| `manifest asInvoker` | 通过 | present |
| `manifest ComicCollageStudio` | 通过 | present |
| `RT_GROUP_ICON` | 通过 | 1 icon group(s) |
| `RT_ICON images` | 通过 | 7 icon image(s) |
| `RT_MANIFEST` | 通过 | resource id(s) ['1033'] |
| `RT_VERSION` | 通过 | present |
| `version FileDescription` | 通过 | present |
| `version ProductName` | 通过 | present |
| `version FileVersion` | 通过 | present |
| `version CompanyName` | 通过 | present |
| `version LegalCopyright` | 通过 | present |
| `unsigned declared` | 通过 | copyright states 'Unsigned build' |
| `no embedded signature` | 通过 | no signature block |

## PE 资源类型

| 类型 ID | 含义 | 数量 |
| ---: | --- | ---: |
| 3 | RT_ICON（图标图像） | 7 |
| 14 | RT_GROUP_ICON（图标组） | 1 |
| 16 | RT_VERSION（版本信息） | 1 |
| 24 | RT_MANIFEST（应用程序清单） | 1 |

## 未做的检查

* **签名验证**：本构建未签名。检查只断言「没有签名块」且版权字段写明未签名，不暗示已签名或可信。
* **图标在各 DPI 下的实际观感**：生成过程见 `tools/make_icon.py`，包含 7 个尺寸；系统如何选择尺寸不在本检查范围。
* **清单在旧版 Windows 上的行为**：只声明了 Windows 10/11，更早系统未验证。
