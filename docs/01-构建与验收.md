# 构建与验收

使用 Windows x64、CMake、LLVM-MinGW、mingw32-make 和 llvm-windres。在项目根目录运行以下命令。

```powershell
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_CXX_COMPILER=clang++.exe -DCMAKE_RC_COMPILER=llvm-windres.exe -DCMAKE_BUILD_TYPE=MinSizeRel
cmake --build build --parallel
ctest --test-dir build --output-on-failure
cmake --build build --target portable
```

发布文件采用 `dist/E1682Config-v<版本号>.exe`，例如 `E1682Config-v0.3.1.exe`。CMake 工程版本同时生成文件名、Windows 文件版本、“关于”显示和更新检查使用的版本。

`portable` 目标自动构建并安装当前程序，安装成功后清理 `dist/` 根目录中本工具的旧版本 EXE，重复打包只保留当前版本。需要安装到其他目录时，使用 `cmake --install build --prefix <目录>`。该入口同样使用版本化文件名并清理本工具的旧 EXE。

主程序使用 Win32、Winsock、IP Helper 和 WinHTTP。无论主进程是否已提权，资源由同一 EXE 的隐藏助手管理。助手管理临时 IPv4、NDIS/ETW ARP 抓包和临时邻居映射。ETW 与 TDH 函数按需加载，抓包使用系统 netsh，保持单文件部署。活动静态映射每三秒续租，十秒未续租由助手终止相应连接并清理。恢复记录位于本机 `HKLM\SOFTWARE\E1682Config\NativeRecovery`。记录与资源逐项匹配，下次授权启动会核对并清理上次的遗留状态。

早期版本的“跨网段”按钮曾打开第二个管理员窗口。提交 `6341b7e` 删除了该入口，本次将仍在使用的隐藏 IPv4 助手统一为网络助手。`--standard-user` 继续用于自动化权限回退。NDIS 事件字段参考微软 [etl2pcapng](https://github.com/microsoft/etl2pcapng) 的格式说明。

## 自动测试

打包测试在构建目录验证两次安装后的文件名、SHA-256 与旧 EXE 清理，并检查其他文件仍然保留。

CTest 的回环模拟板卡覆盖短读、超时、掉线、并发搜索期间连接、跨段计数和按项恢复。模拟传输将不同设备端点映射到回环监听器，用于核验改址后连接的是新端点。窗口测试还验证五项硬件信息的只读行为、全选与复制，实机脚本检查回读期间选择范围保留。窗口测试使用原生消息检查 96、120、144 DPI 布局、列表横纵滚动条、默认语言和进度状态，并以 1280×720、1920×1080 工作区模型核验居中与尺寸约束，在实际窗口验证小视口滚动和 Tab 焦点可见性。更新测试记录查询与浏览器调用，覆盖同版、新版、本地领先和网络失败。

运行以下命令可以在构建目录生成简体中文和 English 的 96、120、144 DPI 窗口图。测试通过 Win32 缩放消息检查主窗口、关于和恢复窗口，在本机各显示器工作区边缘检查弹窗位置。默认的 CTest 运行不保存图片。窗口测试同时检查原生底栏停靠和状态变化时的滚动范围，并验证三个连接操作按钮和各 DPI 下的字体尺寸。

```powershell
$env:E1682_SCREENSHOTS = Join-Path $PWD 'build\screenshots\dpi'
try { .\build\window_tests.exe } finally { Remove-Item Env:E1682_SCREENSHOTS }
```

## 实机测试

以下脚本使用 Windows PowerShell 5.1 和 Win32 消息。默认读取 `dist/` 中唯一的 `E1682Config-v<版本号>.exe`，也可用 `-Exe <路径>` 指定其他构建。开始前将连接板卡的 WLAN 或以太网设为应用内的首选网卡。使用 `-DeviceIp` 传入本次读回的设备地址。

```powershell
powershell.exe -NoProfile -ExecutionPolicy RemoteSigned -File tests/ui_smoke.ps1 -DeviceIp 192.168.0.23
powershell.exe -NoProfile -ExecutionPolicy RemoteSigned -File tests/scan_benchmark.ps1 -Rounds 5 -DeviceIp 192.168.0.23
powershell.exe -NoProfile -ExecutionPolicy RemoteSigned -File tests/startup_access.ps1 -Expected Standard
```

`ui_smoke.ps1 -DeviceIp <当前 IP> -AlternateIp <备用 IP>` 会实际改变设备地址、重启、核验搜索结果并恢复。脚本显示测试窗口，采样“重启生效”的边框颜色，覆盖写入、断开后重新连接和重启完成。手动连接和改址重连后各搜索一次当前 `/24`，核对已连接板卡在结果列表中只出现一次。选用同一网段的空闲地址。`device_tests.exe --hardware <设备 IP> [端口]` 会短暂改变板卡量程、采样率和服务端口，结束后恢复并核对上电值与运行值。`device_tests.exe --check-update` 会实际匿名查询 GitHub。

在板卡当前量程为 ±10 V 时，可为 `ui_smoke.ps1` 加上 `-VerifyRangeRestore` 验证单项恢复。若板卡当前使用其他地址，通过 `-DeviceIp` 指定原地址，`-AlternateIp` 指定测试期间暂用的空闲地址。

以下命令截取维护机当前 DPI 下的实际 EXE。截图来自程序自己的窗口，包括鼠标移入前及遮挡恢复后的两个下拉框。省略 `-DeviceIp` 时只检查未连接的界面及关于窗口。以管理员身份运行并加上 `-VerifySearchStatus`，还会保存推荐搜索进入原生核验前后和完成时的窗口，并核对几何位置、候选数和滚动范围。

```powershell
powershell.exe -NoProfile -ExecutionPolicy RemoteSigned -File tests/ui_capture.ps1 -OutputDirectory build\screenshots\device -DeviceIp 192.168.0.23
```

将启动权限脚本的参数改为 `-Expected Granted` 或 `-Expected Declined`，按对应选择处理 Windows UAC 提示。脚本分别核对完整扫描、部分扫描、跳过原因和原网卡地址。自动化基准使用 `--standard-user` 启动应用，只测试板卡所在的单个网段。

临时地址自检使用 `device_tests.exe --alias <网卡源 IPv4>`。跨段实机测试使用 `device_tests.exe --cross-hardware <设备 IP> <空闲目标 IP> <网卡源 IPv4>`。两项均在授权的命令行中运行。原生发现模拟测试通过 `ctest --test-dir build -R native_` 运行，覆盖不同链路格式、五张板卡、错误应答、身份核验、取消与权限回退。

## 原生同 IP 发现的验收范围

Windows 10 Enterprise LTSC 2021 21H2（19044.1620）和 Realtek 8852BE WLAN 覆盖两张真实 E1682、同 IP 分行、指定 MAC 改址重启、捕获被占用、取消和异常退出回收。以太网和 802.11 帧解析均有自动测试。Windows 10 1607 LTSC、1809 LTSC、Windows 11 与有线网卡实机仍待验收。

只在搜索范围包含 192.168.1.250 时启动补查。先发布普通 TCP 命中，补查最多核验八个 MAC，每个 MAC 的 TCP 核验受三秒预算约束，整个补查有三十秒取消期限。候选在所选网卡上主动解析，并通过 A452 和 A3D1 确认。抓包只保留截取的 ARP 数据，使用 2 MiB 本机环形文件，解析后删除。跨路由目标继续使用 TCP 发现。[Windows 网络跟踪说明](https://learn.microsoft.com/en-us/windows/win32/ndf/using-netsh-to-manage-traces) · [Windows 邻居解析 API](https://learn.microsoft.com/en-us/windows/win32/api/netioapi/nf-netioapi-resolveipnetentry2)

## v0.3.0 WLAN 基准

下表为同一 WLAN 上交替运行的两组参数，每组五轮，每轮在搜索尚未结束时双击实机并持续读回。扫描用时和首次发现取五轮中位数，窗口响应取各轮同步窗口消息 p95 的最大值。

| 并发与间隔 | 254 个地址 | 首次发现 | 窗口响应 | 最长回读间隔 |
| --- | ---: | ---: | ---: | ---: |
| 16 路，42 ms | 12.37 s | 1.14 s | 3.44 ms | 1.06 s |
| 48 路，14 ms | 5.16 s | 0.51 s | 1.96 ms | 1.06 s |

<details>
<summary>五轮明细（时间单位为 ms）</summary>

| 轮次 | 并发 / 间隔 | 254 个地址 | 首次发现 | 窗口 p95 | 最长回读间隔 |
| --- | --- | ---: | ---: | ---: | ---: |
| 1 | 16 / 42 | 12367.9 | 1141.2 | 1.83 | 1059 |
| 1 | 48 / 14 | 5248.9 | 507.2 | 1.52 | 1040.7 |
| 2 | 16 / 42 | 12395.4 | 1144 | 1.41 | 1042.2 |
| 2 | 48 / 14 | 5274.2 | 539.4 | 1.62 | 1060.1 |
| 3 | 16 / 42 | 12346.3 | 1126.7 | 1.46 | 1052.8 |
| 3 | 48 / 14 | 4769.2 | 484.1 | 1.80 | 1041.6 |
| 4 | 16 / 42 | 12400.8 | 1136.7 | 3.44 | 1051.9 |
| 4 | 48 / 14 | 5148.1 | 534 | 1.88 | 1036.3 |
| 5 | 16 / 42 | 12362.8 | 1068.2 | 1.30 | 1045.5 |
| 5 | 48 / 14 | 5156.7 | 502.7 | 1.96 | 1031.6 |

</details>

现场结果取决于网卡、局域网和超时情况。跨网段申请临时地址的时间单独计入相应搜索。

## 发布

1. 在 CMakeLists.txt 的 `project(... VERSION ...)` 中设置版本，通过 PR 合并经过验收的代码。
2. 按上方命令构建、测试并运行 `portable` 目标，核对 EXE 文件名、Windows 文件属性和“关于”的版本一致。
3. 用本机 `gh` 创建对应版本的 Release，并上传 `dist/E1682Config-v<版本号>.exe`。例如版本为 0.3.2 时使用以下命令，发布说明文件按实际改动准备。

```powershell
gh release create v0.3.2 dist/E1682Config-v0.3.2.exe --verify-tag --title "v0.3.2" --notes-file build/release-notes.md
```

命令要求对应标签已指向验收提交并推送到远端。版本化附件名从下一次正式发布采用，历史 Release 附件沿用发布时的文件名。README 的下载入口指向最新 Release 页面。
