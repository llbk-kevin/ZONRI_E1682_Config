# 中瑞 E1682 配置工具

适用于 Windows 10/11 x64 的便携式采集卡配置工具。界面中英并排显示，连接后每秒读回当前设备信息。配置范围包括 IP、端口、掩码、网关、活动 MAC、输入量程和采样率。

## 使用

1. 解压或直接双击 Release 中的 **E1682Config.exe**。选择网卡和网段搜索设备，或输入 IPv4 地址和端口后连接。
2. 在量程或采样率旁点击 **应用 / Apply**。工具先读回当前设置，再发送上电保存命令。选择的采样率会转换为设备可设置的整数分频。
3. 编辑网络字段后点击 **应用网络 / Apply network**。MAC 默认沿用设备当前读回值。修改活动 MAC 时先解锁，再确认新地址。
4. 按提示立即或稍后重启。重启后工具尝试连接新地址和端口，校验板卡身份及读回的网络字段。新旧配置可在重启按钮旁复制。

在同一个交换网络内搜索其他 IP 网段时，先选定网卡，再通过 **跨网段 / Cross-subnet** 打开管理员窗口。窗口可以按需添加有时限的临时 IPv4 地址。完成搜索、断开连接或关闭窗口后会清理临时地址。主地址、DHCP、网关和 DNS 沿用系统设置。指定网段一次支持 /24 至 /30，范围较大的本地网段按电脑地址所在的 /24 搜索。设备位于其他 VLAN 时，需要相应的路由和访问权限。另有软件占用板卡连接时，断开该软件后再搜索或连接。

## 构建

使用 LLVM-MinGW、CMake、mingw32-make 和 llvm-windres。以下命令可在 Windows PowerShell 5.1 中运行。

    cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_CXX_COMPILER=clang++.exe -DCMAKE_RC_COMPILER=llvm-windres.exe -DCMAKE_BUILD_TYPE=MinSizeRel
    cmake --build build --parallel
    ctest --test-dir build --output-on-failure
    cmake --install build --prefix dist

生产程序为 **dist/E1682Config.exe**。厂家示例、界面截图及协议原件位于 **reference/**。

## 测试

CTest 使用回环设备验证协议格式、短读、超时、取消、自动轮询、掉线和重启重连。Windows 窗口冒烟脚本通过 Win32 消息检查本机实际设备的界面回读和编辑框保留行为。

    powershell.exe -NoProfile -ExecutionPolicy RemoteSigned -File tests/ui_smoke.ps1

实体板卡验收使用 **build/device_tests.exe --hardware**。测试会对 **192.168.0.22:6000** 重启、切换量程和采样率并临时改用端口 6001，随后恢复和读回原始值。管理员运行的 **--cross-hardware** 先验证临时地址的申请与清理，再把板卡临时迁移到 **192.168.1.250:6000**，验证搜索和读回后恢复。仅在这块测试板卡可用且允许中断时执行实体板卡验收。启动计数会随测试重启而增加。
