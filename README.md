# 中瑞 E1682 配置工具

Windows 10/11 x64 单文件便携工具，用于搜索 E1682 板卡并配置网络、输入量程和采样率。

[下载最新便携版](https://github.com/llbk-kevin/ZONRI_E1682_Config/releases/latest)

在 Release 页下载 EXE，新发布附件使用 `E1682Config-v<版本号>.exe`。打开 EXE，选择连接板卡的网卡，点 **搜索**，双击结果即可连接。跨网段需要辅助地址时用到启动时申请的管理员权限。修改网络后，依次点 **应用网络** 和 **重启生效**。

- [使用说明](docs/00-使用说明.md)
- [构建与测试](docs/01-构建与验收.md)
- [TCP/IP 通信协议](docs/02-E1682通信协议.md)
- [窗口缩放测试工具与验收记录](docs/development/03-窗口缩放性能验收.md)
- [Ninja 构建与二进制对照](docs/development/04-Ninja构建验收.md)
