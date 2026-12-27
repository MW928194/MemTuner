# MemTuner

**开发者 · 梦泽没有睡着（MW928194）**

[官方发布页](https://github.com/MW928194/MemTuner/releases)提供免费下载，无需付费激活。请认准仓库 **MW928194/MemTuner**。运行前可按[原创声明与防冒用指南](NOTICE.md)核验文件的 SHA-256。

Windows x64 内存监控与定时清理工具。托盘图标显示内存使用率，支持阈值触发、定时检查、全屏避让和清理后回涨记录。单文件 C++17，使用 Win32 API，本地运行，无需联网。

**[下载 Windows x64 便携包](https://github.com/MW928194/MemTuner/releases/latest/download/MemTuner-win-x64.zip)** · [全部版本及 SHA-256](https://github.com/MW928194/MemTuner/releases)

**[直接下载单文件 MemTuner.exe](https://github.com/MW928194/MemTuner/releases/latest/download/MemTuner.exe)**

## v1.2.1 实时监控

![MemTuner 监控窗口，使用演示数据](monitor-demo.png)

图中使用演示数据，阈值和定时时间可自行修改。曲线右侧是最新采样，时间轴向左回溯 60 秒。

## 快速入门

1. 在 Windows 10/11 x64 上，将 EXE 放进可写目录或 U 盘，双击打开监控。无需安装。关闭窗口后继续在托盘运行，单击图标重新打开，右键可暂停、设置自启或退出。
2. 物理内存和分页文件使用率分别用绿色和紫色曲线展示最近 60 秒的采样。物理内存达到 90% 时窗口变红。分页文件按系统实际分配页统计，未启用时不画曲线。每 5 秒按工作集列出可读取的前五个进程。工作集可能包含共享页。
3. 在窗口内输入触发阈值（10–99%）和定时间隔（5–1440 分钟，0 关闭），点击“保存设置”。例如设置 85 和 30。更多选项可点“高级配置”，编辑后点“重载配置”。
4. 数据保存在 EXE 同目录。拔出 U 盘前请先从托盘退出。开机自启依赖固定路径，建议仅在本机可信目录启用。请勿用可被其他用户修改的目录运行管理员任务。

**升级说明** 新配置默认关闭注册表自启、启动清理和气泡提示。升级不覆盖已有键，也不会移除原先安装的启动项。旧版用户如需便携运行，先关闭托盘中的自启选项并将 AutoInstallOnFirstRun、BootCleanOnStart、ShowBalloonTips 设为 false。使用 `MemTuner.exe --tray` 可直接进入后台。

## 游戏与热键

默认全局热键为 **Ctrl+Alt+Shift+M**，在非全屏状态下执行当前优化策略。可以改成 Ctrl+Alt+M 等组合，至少包含 Ctrl 或 Alt，可加 Shift，主键可用字母、数字、F1–F11。填 Off 禁用。保存前检查注册冲突。部分独占全屏程序可能拦截按键。

- 勾选“热键仅清待机列表”并保存，或点“仅清待机列表”，只执行该项，不修剪游戏工作集。此操作需要管理员权限，不计入完整优化轮数。普通模式下可右键托盘选择管理员重启。
- **全屏游戏保护**（GameGuard）默认开启，升级时自动补齐。前台窗口覆盖显示器时暂停图表采样和进程榜扫描，退出全屏后自动恢复。全屏视频也可能触发保护。最小化时停止窗口刷新定时器。
- 默认全屏时跳过自动清理。若达到紧急阈值或主动使用常规热键，保护模式仅允许轻度修剪，跳过触发时的前台 PID 和外壳名单，不执行全局工作集修剪、写回、清待机或升级。此限制同样适用于全屏时的 --once。游戏的其他子进程不自动纳入保护。
- 明确选择“仅清待机列表”时仍执行该独立操作。关闭“全屏游戏保护”并保存可恢复旧版热键力度。DeferWhenFullscreen 单独控制全屏时是否跳过自动清理。清空缓存可能增加磁盘读取和卡顿，建议在游戏加载前按需使用，无法保证帧率提升。
- 便携包附带可选的 Install-AdminMode.bat，可为固定路径安装最高权限登录任务。单文件版无需此脚本也能使用托盘菜单设置自启。

## 定时清理

新配置默认每 300 秒检查一次，达到 80% 时尝试优化，冷却 600 秒。独立定时任务默认关闭。定时检查默认遵守冷却期、全屏保护和 60% 下限。要开启每小时检查，请修改配置中已有的同名键。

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
| EmergencyMemoryPercent | 95 | 达到此值后解除自动推迟，GameGuard 仍限制全屏清理力度 |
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

安装 64 位 MinGW-w64，确保 g++ 和 windres 在同一个 bin 目录并加入 PATH。双击 build.bat，脚本会从 src/MemTuner.cpp 生成版本资源并编译程序。发布包为静态链接的 Windows GUI 程序，未进行代码签名。

可选的 Measure-MemoryWindow.ps1 用于采样全系统磁盘读写和硬缺页读操作，包含其他应用的活动。运行时生成的 MemTuner.log 和 MemTuner.stats 不随发布包分发。

## 版权与来源

Copyright © 2026 梦泽没有睡着（MW928194）。原有许可“可自由修改使用”保持不变。详见 [NOTICE.md](NOTICE.md)。
