# BioShock Infinite · DualSense

为 Windows 版《生化奇兵：无限 传承版》增加 DualSense 自适应扳机、左右握把触觉、动态灯光和 PlayStation 按键提示。支持 USB 直连、蓝牙直连和 DSX。

**[下载 Windows 玩家包 · V1.0.0](https://github.com/hope140/BioShock-Infinite-DualSense/releases/download/V1.0.0/BioShock-Infinite-DualSense-V1.0.0-win32.zip)**　·　[发行说明和校验文件](https://github.com/hope140/BioShock-Infinite-DualSense/releases/tag/V1.0.0)　·　[安装与排障](docs/USAGE.md)　·　[反馈问题](https://github.com/hope140/BioShock-Infinite-DualSense/issues)

适配 Steam AppID `8870` 的 **Build `26635214`**，游戏进程为 Win32。插件会检查游戏版本。版本不匹配或关键采集入口不可用时，保留系统输入和游戏原有震动。其他版本的兼容性尚未确认。

![控制中心的触觉与环境页面，展示菜单、脚步、交互、原生震动、雨滴和游戏声音设置](docs/assets/control-center.png)

*控制中心使用默认配置的示例。图中的试机按钮需要四声道输出就绪。*

## 能感受到什么

| 场景 | 手柄反馈 |
| --- | --- |
| 射击与换弹 | R2 阻力随武器变化，实际开火时产生后坐力，换弹时卸力。空仓、装填和射击有不同提示 |
| 异能与战斗 | L2 随异能和蓄力变化，盐不足时解除阻力。护盾受击、破盾、受伤、处决和低血量有对应反馈 |
| 探索与移动 | 脚步优先跟随玩家的落脚事件，走路轻、跑步更明显。跳跃、落地、蹲起、天轨滑行和换轨有不同触感 |
| 物品与装备 | 机关、容器、拾取、治疗、补盐、补弹、换枪和开镜等 [17 种动作](docs/HAPTIC_OPPORTUNITIES.md) 可单独试机。连续拾取会合并 |
| 菜单与环境 | 切换、确认、返回使用短促轻触。左摇杆上下选择还需要游戏报告列表项变化。支持原生震动平滑转译和灯塔开场雨滴估算 |

菜单、脚步、探索与交互等精细触觉需要可用的四声道端点。游戏声音分析默认关闭，上述反馈无需打开它。部分场景可能缺少游戏事件，实际时机和力度会随设备与连接方式变化。

## 安装

1. 下载上方 `win32.zip`，完整解压到可写的独立目录。GitHub 自动生成的 **Source code** 压缩包只含源码，需要自行编译。
2. 双击 `Test_Offline.bat` 校验文件并运行离线自检。这个步骤不启动游戏，也不向手柄发送指令。
3. 退出游戏，打开 `BSIDualSenseControl.exe`。在「启动与部署」选择包含 `BioShockInfinite.exe` 的 `Binaries\Win32` 文件夹，点击「安装到游戏目录」。如果已有其他 `xinput1_3.dll`，先看[代理冲突说明](docs/USAGE.md#已有其他-mod-时)。
4. 到「设备诊断」点击「检查安装」。确认后从 Steam 或控制中心启动游戏。更新时请保留现有调优配置，并使用随包提供的控制中心。

### 选择连接方式

| 连接方式 | 建议设置 |
| --- | --- |
| USB 数据线 | 可直接使用 HID，无需 DSX。单独用有线时取消自动拉起 DSX。匹配到四声道端点后可启用精细触觉 |
| 蓝牙经 DSX / DSX+ | 在 DSX 确认手柄在线，Mod 使用 `auto`。实际输出取决于虚拟设备与音频端点 |
| 普通蓝牙直连 | 可用自适应扳机、灯光和普通马达反馈。没有四声道端点时，菜单与脚步等精细触觉不可用 |

**能操作却没有反馈？** 使用 Steam 输入或 DSX 模拟 Xbox 时，先确认 0 号玩家确实是所选 DualSense，再在「参数调优」→「高级设置」勾选「0 号 XInput 确认为所选 DualSense」。使用内置输入桥或真实 Xbox 手柄时保持关闭。详见[设备与输入归属](docs/USAGE.md#先选连接方式)。

开场还没拿到枪时，R2 不会产生枪械阻力。可以先检查「触觉与环境」的菜单和脚步计数。游戏关闭时，试机按钮会直接向手柄发送反馈。

## 调整、回滚和排障

- [配置参考](docs/CONFIGURATION.md)说明全部 40 个选项及默认值。「探索与交互」默认开启，强度 60。脚步、菜单和交互分别调节。
- [更新与回滚](docs/USAGE.md#更新回滚和卸载)介绍保留参数、回滚上一版、暂时停用和卸载。安装备份放在解压目录的 `backups/`，可能包含个人存档。
- [已知限制与实测清单](docs/ROADMAP.md)列出仍需验证的场景。遇到问题请附游戏版本、连接方式、复现步骤及控制中心的「复制诊断摘要」。请勿公开原始日志、设备标识、个人配置或存档。

## 从源码构建

使用 Visual Studio 2022 或 Build Tools，安装 C++ 桌面开发、MSVC x86 工具和 Windows SDK。在仓库根目录执行以下命令。

```powershell
.\scripts\build.ps1
.\scripts\Run_Tests.ps1 -Offline
```

构建不会部署到游戏。更多资料见[构建与测试](docs/DEVELOPMENT.md)、[运行架构](docs/ARCHITECTURE.md)、[玩家快速入门](PLAYER.md)和[版本记录](CHANGELOG.md)。

## 许可

本项目是非官方 Mod，不包含游戏文件、游戏素材或 DSX。项目自有代码和文档使用 [MIT + No Capture License（MITNC-1.1）](LICENSE)，标识符为 `LicenseRef-MITNC-1.1`。这是源码可用许可，适用限制见许可第 2 条。MinHook、Dear ImGui 等第三方组件保留各自的许可和署名，详见[第三方声明](THIRD_PARTY_NOTICES.md)。
