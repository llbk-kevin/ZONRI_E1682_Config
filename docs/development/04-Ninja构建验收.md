# Ninja 构建验收

**保留 v0.4.1。** 迁移只涉及构建入口、资源依赖、测试提示和文档。程序仍为 Windows x64 单文件 EXE。用相同工具链及发布时刻重新链接，结果与 [v0.4.1 正式附件](https://github.com/llbk-kevin/ZONRI_E1682_Config/releases/download/v0.4.1/E1682Config-v0.4.1.exe) 逐字节一致。

## 直接使用真实路径

先在 [v0.4.1 合并提交](https://github.com/llbk-kevin/ZONRI_E1682_Config/commit/f500419257d3cef2304251d9fdb5013eed469c10) 上建立对照，验证通过后才更换项目入口。维护机为 Windows 10 LTSC 19044，系统代码页 936，使用 Windows PowerShell 5.1、CMake 4.4.3、[Ninja 1.13.2](https://github.com/ninja-build/ninja/releases/tag/v1.13.2) 和 LLVM-MinGW UCRT x64 20260616。继续使用 Clang 22.1.8、LLD 22.1.8、llvm-windres、C++20、MinSizeRel 和静态链接。源码与输出都使用实际目录，无需改全局 PATH、系统编码或磁盘设置。

| 检查 | 结果 |
| --- | --- |
| 英文项目根目录、`build/ninja` | 新版构建脚本通过 CTest 9/9，安装、重复打包均通过 |
| `中文路径检验\纯中文构建` | 全部目标构建通过，CTest 9/9 |
| `换机 验证\编译 结果` | CTest 9/9，重复打包只留下一个 EXE。可选性能工具完成离线计时、503 帧有效 DXGI 采样和汇总 |
| `真实 源码\编译 输出` | 通过新版脚本离线准备工具，开启性能工具时 CTest 9/9。再次运行没有重编任务，包内 EXE 与正式版逐字节一致 |
| 缺少 Ninja | 在配置前提示准备命令并停止，不执行其他生成器 |
| 工具准备 | 在线下载、离线官方包、重复运行通过。损坏的压缩包被拒绝，不替换已有工具 |
| 增量编译 | 无改动时没有编译任务。修改并还原清单后，嵌入内容逐字节匹配。更新图标、资源 ID 头、C++ 头均触发相应目标重编 |
| 可选工具 | 主程序、两个窗口资源测试目标、诊断程序共四个资源目标，`dialogs.h` 更新后全部重编。性能工具不进入 `dist/` |

### 执行器独立性

只调整测试子进程的 PATH，使系统查找不到原构建执行器、Ninja 以及编译器。用绝对路径给 [CMake Ninja 生成器](https://cmake.org/cmake/help/latest/generator/Ninja.html) 指定 `ninja.exe`、`clang++.exe` 和 `llvm-windres.exe`，在纯中文路径构建全部目标并打包。核对 CMake 缓存、详细编译输出、安装日志及 `ninja -t commands` 的 27 条命令，没有调用旧执行器。此处验证的是进程级 PATH 隔离和工具调用记录。系统工具链文件全部保留。

## 二进制对照

以下为原始文件的 SHA-256。各版本大小均为 **638,976 字节（624 KiB）**，均包含 9 种尺寸的程序图标。

| 构建条件 | PE 时间戳 | SHA-256 |
| --- | ---: | --- |
| 匿名下载的 v0.4.1 和迁移前本地发布文件 | 1798280504 | `39b29ddb087c18c75d65607e5e90323519275c1596bd25303ba95db65758f28b` |
| 迁移前重新构建 | 1798282790 | `17b73374f0602fd74ef749dd5ba6e6793d09dce268f78a680c6a06b4946f5ec1` |
| Ninja 默认时间，英文路径 | 1798282788 | `ee66687acb525051a4fdd0ff4289d99df23cfcd66560a7066a55e37cd8307d1f` |
| Ninja 默认时间，纯中文路径 | 1798282776 | `9a98950d02c3db7acef1d5fd3dbd63e1580bd8f03e3277906340d864a17a7cf5` |
| Ninja 默认时间，中文带空格路径 | 1798282782 | `aaf7c74273c13f43aa65991c9effbb2d9cbdb222d88e67f507a3364862502527` |
| 两种执行器都用 `-Wl,--no-insert-timestamp` | 0 | `bca404ee6c74ba201a409d1605ae8df8d04b2ee41e51a58331cccd266d7469ad` |
| 两种执行器都用发布时刻 `SOURCE_DATE_EPOCH=1798280504` | 1798280504 | `39b29ddb087c18c75d65607e5e90323519275c1596bd25303ba95db65758f28b` |

- 此批默认时间的重新构建与正式附件相比，仅偏移 `0x80` 和 `0x81` 两个字节不同。它们位于 PE 时间戳字段 `0x80–0x83`。迁移前与英文路径 Ninja 这两次普通构建互比，只有 `0x80` 不同。校验和字段 `0xD0–0xD3` 均为零。
- 逐节核对 `.text`、`.rdata`、`.data`、`.pdata`、`.tls`、`.rsrc`、`.reloc`，全部相同。固定时间的两组测试均直接比较链接器生成的文件，没有修改成品或忽略文件头字节。
- 静态导入仍为 20 个 DLL、347 个函数。逐个名称与导入表对照一致，未引入运行时依赖。

<details>
<summary>20 个 DLL 的完整清单</summary>

```text
advapi32.dll
api-ms-win-crt-convert-l1-1-0.dll
api-ms-win-crt-environment-l1-1-0.dll
api-ms-win-crt-filesystem-l1-1-0.dll
api-ms-win-crt-heap-l1-1-0.dll
api-ms-win-crt-locale-l1-1-0.dll
api-ms-win-crt-math-l1-1-0.dll
api-ms-win-crt-private-l1-1-0.dll
api-ms-win-crt-runtime-l1-1-0.dll
api-ms-win-crt-stdio-l1-1-0.dll
api-ms-win-crt-string-l1-1-0.dll
comctl32.dll
gdi32.dll
iphlpapi.dll
kernel32.dll
shell32.dll
user32.dll
uxtheme.dll
winhttp.dll
ws2_32.dll
```

</details>

## 怎样复核

先按[构建与验收](../01-构建与验收.md)准备工具。在相同版本的源码、相同工具链下，用全新构建目录复验 v0.4.1 的原始摘要。若已有同名目录，换一个空目录，避免跳过链接。构建脚本默认使用正常构建时间，以下环境变量仅用于这次比对。

```powershell
$previous = $env:SOURCE_DATE_EPOCH
try {
    $env:SOURCE_DATE_EPOCH = '1798280504'
    powershell.exe -NoProfile -ExecutionPolicy RemoteSigned -File scripts/build.ps1 -WithResizeTools -BuildDir 'build/复核 输出'
    if ($LASTEXITCODE) { throw '构建失败' }
    Get-FileHash -Algorithm SHA256 -LiteralPath dist/E1682Config-v0.4.1.exe
} finally {
    $env:SOURCE_DATE_EPOCH = $previous
}
```

本轮覆盖构建、打包和测试工具。没有更改设备协议或进行实物板卡写入。
