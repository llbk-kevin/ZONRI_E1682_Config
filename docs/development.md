# 构建与测试

使用 Windows x64、CMake、LLVM-MinGW、mingw32-make 和 llvm-windres。在仓库根目录运行以下命令。

```powershell
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_CXX_COMPILER=clang++.exe -DCMAKE_RC_COMPILER=llvm-windres.exe -DCMAKE_BUILD_TYPE=MinSizeRel
cmake --build build --parallel
ctest --test-dir build --output-on-failure
cmake --install build --prefix dist
```

发布文件为 `dist/E1682Config.exe`。源码位于 `src/`，厂家原始代码及截图位于 `reference/`。

## 验证流程

CTest 使用回环模拟板卡覆盖短读、超时、取消、掉线、轮询、重启、IPv4 十进制解析和双网段搜索。508 个地址的扫描按生产限速运行。

在测试网卡上连接板卡后，可以使用随仓库提供的 Win32 消息脚本验证双击搜索结果、语言切换、编辑值保留和连接状态。

```powershell
powershell.exe -NoProfile -ExecutionPolicy RemoteSigned -File tests/ui_smoke.ps1
```

默认实机为 `192.168.0.22:6000`。只有显式传入 `-AlternateIp` 才会执行两步改址、重启、从结果列表重连和恢复。应选用可中断的板卡和空闲临时地址。

测试程序的 `--hardware` 会更改板卡 ADC 设置和端口并恢复。`--cross-hardware` 需要管理员窗口，会验证临时网卡地址的申请、跨网段发现和配置恢复。两项实机测试都针对仓库中记录的测试板卡；设备启动计数会因重启增加。
