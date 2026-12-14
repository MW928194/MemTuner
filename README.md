# MemTuner

Windows x64 内存监控与定时清理工具。托盘图标显示内存使用率，支持阈值触发、定时检查、全屏避让和清理后回涨记录。单文件 C++17，使用 Win32 API，本地运行，无需联网。

**[下载 Windows x64 便携包](https://github.com/MW928194/MemTuner/releases/latest/download/MemTuner-win-x64.zip)** · [全部版本及 SHA-256](https://github.com/MW928194/MemTuner/releases)

## 开始使用

1. 解压到一个固定、可写的目录。在管理员模式下，请确保其他非管理员用户不能修改该目录中的文件。
2. 双击 MemTuner.exe，查看任务栏隐藏图标区。右键可暂停、手动清理或退出。
3. 程序自动生成 MemTuner.ini。编辑后从托盘菜单重新加载配置。

**启动行为** 默认会注册当前用户登录自启，并在每次启动约 90 秒后尝试清理。如需先关闭这两项，在首次启动前于同目录创建 MemTuner.ini，写入以下两行。程序会补齐其余设置。

```ini
AutoInstallOnFirstRun = false
BootCleanOnStart = false
```

普通权限可修剪部分进程。全局工作集和待机列表清理通常需要管理员权限，可选运行 Install-AdminMode.bat 安装最高权限登录任务。清理可能引起缓存重新加载、磁盘读写和短暂卡顿。可用内存增加不代表应用一定更快。

## 定时清理

默认每 300 秒检查一次，达到 80% 时尝试优化，冷却 600 秒。独立定时任务默认关闭。要开启每小时检查，请修改配置中已有的同名键。

```ini
ScheduledCleanEnabled = true
ScheduledCleanIntervalMinutes = 60
ScheduledRespectCooldown = true
ScheduledMinMemoryPercent = 60
```

| 配置 | 默认值 | 作用 |
| --- | --- | --- |
| DeferWhenFullscreen | true | 前台全屏时跳过本次自动清理 |
| ProtectForegroundProcess | false | 自动清理跳过前台进程及全局工作集修剪 |
| EmergencyMemoryPercent | 95 | 达到此值后解除上述两项保护 |
| AdaptiveCleaning | false | 按内存压力调整阈值和定时清理力度 |
| MonitorRecovery | true | 记录最近一次常驻清理后约 1、5、10 分钟的占用 |

## 命令行与卸载

在解压目录的 cmd 中运行。状态、日志和累计统计均保存在本机。

| 命令 | 用途 |
| --- | --- |
| MemTuner.exe --status | 查看内存、配置和权限 |
| MemTuner.exe --status --json > status.json | 输出 UTF-8 JSON，runtime.residentElevated 表示常驻权限 |
| MemTuner.exe --once | 达到阈值时执行一次优化 |
| MemTuner.exe --stop | 停止常驻实例，管理员实例需同等权限 |

卸载时先退出程序，运行 `MemTuner.exe --uninstall` 移除注册表自启。如安装过管理员任务，再以管理员身份运行 `MemTuner.exe --uninstall-task`。确认退出后可删除解压目录。

## 从源码构建

安装 64 位 MinGW-w64，确保 g++ 在 PATH 中。双击 build.bat 编译 src/MemTuner.cpp。发布包为静态链接的 Windows GUI 程序，未进行代码签名。

可选的 Measure-MemoryWindow.ps1 用于采样全系统磁盘读写和硬缺页读操作，包含其他应用的活动。运行时生成的 MemTuner.log 和 MemTuner.stats 不随发布包分发。
