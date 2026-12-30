# 构建与测试

[项目首页](../README.md) · [运行架构](ARCHITECTURE.md) · [兼容性与实测](ROADMAP.md)

## 复核实录和改动范围

构建使用完整工作树，包括尚未提交和新增的头文件。单独导出时可用 `git ls-files --cached --others --exclude-standard` 列出输入，按相对路径复制后逐文件核验。不要将个人日志、安装配置或构建目录当作发行输入。

编译后可以只在内存里分析已有的单次日志。下面的命令使用标准输入，不需要访问手柄。

```powershell
$log = Join-Path $env:LOCALAPPDATA 'BSIDualSense\bsi_dualsense.log'
Get-Content -LiteralPath $log | .\build\bsi_dualsense_tests.exe --offline-session
```

回放要求单次启动记录以及已开启的波形和段诊断。它会另外用当前材质分类器读取旧的 Surface 和 Unmapped 记录，并统计爆炸伤害。分类结果是观测数，不等于步数。按采集时钟对齐带限频的动作轨迹，沿用生产匹配器。输出的 potentialGun 和 potentialVigor 只表示假设入口成功时可配对的数量，实机仍以 ConsumeAmmo 为准。未保存逐条马达与 PCM 数据的日志无法还原最终手感。没有实录也可用 `--offline` 运行[数值回归](../src/tests/live_regression.h)。

[场景及延迟回归](../src/tests/world_detail.h)覆盖真实日志数值、合成反例、预填充量、延迟分组和受保护的内存读取。没有实机日志时仍会随 `--offline` 执行。运行时日志和静态资源索引无需加入源码树。

## 构建条件

- Windows 与 PowerShell。编译需要 Visual Studio 2022 或 Build Tools，安装 C++ 桌面开发工具、MSVC x86/x64 和 Windows SDK。
- 游戏主程序为 32 位，所有目标都使用 x86 工具链。构建脚本优先通过 `vswhere.exe` 找到 `vcvars32.bat`。
- 找不到标准 Windows Kits 头文件目录时，脚本会尝试使用本地 NuGet 缓存中的 `Microsoft.Windows.SDK.CPP` 和同版本 `Microsoft.Windows.SDK.CPP.x86`。脚本不会自动下载 SDK。
- MinHook 和 Dear ImGui 所需源码已经放在 [third_party](../third_party/)。不需要额外拉取子模块。

## 在新电脑上继续开发

当前开发版本为 [V1.1.0](../VERSION)，目标为 Windows 版 Steam Build `26635214`。安装上面的构建工具和 Git 后，在 PowerShell 中进入准备存放项目的目录。

```powershell
git clone --branch main --single-branch https://github.com/hope140/BioShock-Infinite-DualSense.git
Set-Location BioShock-Infinite-DualSense
Get-Content .\VERSION
git log -1 --oneline
```

已有本地副本时，先执行 `git status`。工作区干净并确认当前分支为 `main` 后，用 `git pull --ff-only origin main` 更新。

在仓库根目录运行下列命令。每一步成功后再继续。全量构建已包含测试程序，此处直接运行该程序，避免重复编译。

```powershell
.\scripts\build.ps1
.\build\bsi_dualsense_tests.exe --offline
.\scripts\Test_HapticBench.ps1
.\scripts\Test_Stability.ps1
.\scripts\Test_Deployment.ps1
.\scripts\package.ps1 -SkipBuild
.\scripts\Test_Package.ps1
```

这组命令不会启动游戏、访问实体手柄或安装到真实游戏目录。进程测试使用独立宿主和本地模拟服务，运行前先退出游戏。包测试会在隐藏窗口绘制控制中心。完成后可在 `dist` 取到 `BioShock-Infinite-DualSense-V1.1.0-win32.zip` 和同名 `.sha256` 文件。

下一阶段请对照[离线基准与回归记录](VALIDATION-1.1.0.md)和[实机清单](ROADMAP.md)。重点确认脚步材质识别、换枪首发、战斗切入菜单、天轨刹车和退出复位。若已有旧版 INI，保留配置升级后需显式选择「原生沉浸」才能体验新版默认力度。

## 构建

在项目根目录运行以下命令。

```powershell
.\scripts\build.ps1
```

[构建脚本](../scripts/build.ps1) 从 [VERSION](../VERSION) 生成 C++ 和 Windows 文件资源共用的版本信息，再生成并执行 `build\obj\run_build.cmd`，依次编译 MinHook、代理、核心插件、看门狗、测试程序、Dear ImGui 和控制中心，最后用 `dumpbin` 显示代理导出。`-Clean` 会先移除整个 `build` 目录，请勿把个人文件放在其中。

| 构建产物 | 使用位置 |
| --- | --- |
| `build\xinput1_3.dll` | 部署到游戏目录。核对导出序号 2 至 8、100 和 200 至 202 |
| `build\BSIDualSense.dll` | 部署到游戏目录，包含引擎适配与反馈逻辑 |
| `build\BSIDualSenseWatchdog.exe` | 部署到游戏目录，跟随游戏生命周期 |
| `build\BSIDualSenseControl.exe` | 正常情况下还会复制到项目根目录。根目录旧版被占用时使用 `build` 中的新版本 |
| `build\bsi_dualsense_tests.exe` | 本地验证，见下文 |
| `build\bsi_dualsense.ini` | 配置模板副本，安装时读取 `config` 下的模板 |

构建与部署分开。重新编译后，已安装的 DLL 仍保持旧版本。决定更新时，先关闭游戏，再使用控制中心或参考[部署说明](USAGE.md)。

## 首选离线验证

```powershell
.\scripts\Run_Tests.ps1 -Offline
.\scripts\Test_Deployment.ps1
.\scripts\Test_Stability.ps1
```

第一条命令调用 `bsi_dualsense_tests.exe --offline`。直接运行脚本或测试程序也默认离线。控制中心的「运行离线测试」和根目录 `Test_Offline.bat` 使用相同入口。源码版先重建测试目标和依赖，失败即停止。玩家包先核对文件清单，再运行预编译程序，无需安装构建工具。

第二条命令在 `build` 下创建临时 Steam 库。它使用编译好的代理文件、占位游戏和模拟的配置及存档，替换测试副本中的 Steam 目录查询，禁止部署时启动其他程序。覆盖 VDF 库发现、错误路径拒绝、备份、切换、保留配置更新、重复卸载和第三方代理冲突。还检查中文和特殊字符路径、占用、孤立备份、多版本升级、同版本重装、组件缺失与篡改、版本回滚和中断后重试。当前版本使用本地编译的二进制，历史版本以测试文件模拟。

第三条命令需要先完成全量构建。它在临时目录用测试进程加载真实 DLL，覆盖禁用启动、版本不匹配、主动关闭以及不调用关闭接口的宿主正常退出。真实看门狗针对本机回环 UDP 模拟服务检查进程异常退出、已复位退出及目标变化。两项脚本均会清理自己的临时目录。运行时请退出游戏，避免占用遥测。以上检查不验证真实游戏加载或手柄体感。

| 测试组 | 内容 | 离线覆盖 |
| --- | --- | --- |
| 1–2 | 配置解析、保存、共享内存往返、武器和异能分类 | 全部 |
| 3–6 | 扳机、触觉、去重、灯条和暂停复位 | 全部，使用模拟状态 |
| 7–9 | DSX 数据包、HID 编码、本机回环 UDP 模拟服务、热插拔与回退 | 全部，UDP 只连接模拟服务 |
| 10 | 本机 DSX 服务的状态和实际输出指令 | 跳过 |
| 11 | 通过测试子进程模拟异常退出，检查真实看门狗的复位请求 | 跳过 |
| 12–13 | 反馈循环耗时、USB 和蓝牙输入解析 | 全部 |
| 14 | 四声道混音、左右分离、限幅和设备探测 | 仅软件部分，跳过实际音频端点与手柄读取 |
| 15 | 限频、事件优先级、死区、输入报告和波形回归 | 全部 |
| 稳定性回归 | 版本与内存边界、输入失效、单次输出、保存目标、DSX 拒绝与复位归属 | 全部，使用模拟状态和内存合成器 |

### 测试代码索引

- [世界生命周期](../src/tests/scene_lifetime.h)覆盖切镜、失效、停播、长暂停、乱序与群伤。[来源诊断](../src/tests/source_proof.h)通过模拟属性测试时钟、支撑物、局部风场、雨效归属和诊断队列。使用 `.\scripts\Test_SourceProof.ps1 -SelfTest` 单独测试[日志汇总](SOURCE_PROOF.md)，无需游戏日志。

- [演示时序与复位](../src/tests/showcase.h)覆盖试机中断、A/B 零强度和最后一发。[原生触觉回归](../src/tests/native_upgrades.h)覆盖扳机编码、装填、材质、方向受击、扬声器及触摸板。
- [设备选择](../src/tests/hid_identity.h)、[传输路由](../src/tests/routing.h)、[音频端点状态](../src/tests/audio_health.h)与[异步通信](../src/tests/controller_io.h)覆盖多设备、热插拔、超时和复位归属。
- [游戏状态采集](../src/tests/event_capture.h)、[事件排序](../src/tests/event_pipeline.h)与[反馈状态](../src/tests/feedback_state.h)覆盖主线和 DLC 的模拟装备组合、武器槽、最后一发、近战、护盾、天轨和剧情状态。
- [跨批次和场景时序](../src/tests/timeline.h)覆盖未刷新的持续音频、过期动作、原生马达和射击反序、换异能、物理通知乱序、对象复用及强制停止。[设备联动](../src/tests/controller_io.h)还验证暂停复位与实际换设备的差异。
- [菜单与移动](../src/tests/exploration.h)验证 USB 和蓝牙模拟输入、列表项变化、脚步同步和缺少落脚通知时的静默。[交互测试](../src/tests/interactions.h)验证物资增加、装备切换、动作状态和重复通知合并。 [菜单对象测试](../src/tests/menu_reader.h)以模拟元数据替代游戏名称解析，检查实际数组读取、归属、禁用位和列表歧义，不证明游戏内存布局。
- [握把波形](../src/tests/immersive_audio.h)检查左右分离、释放、限幅与菜单轻触。[游戏声音分析](../src/tests/game_audio_capture.h)只用内存合成样本。
- [配置保护](../src/tests/config_guard.h)、[诊断与隐私](../src/tests/diagnostics.h)和[延迟统计](../src/tests/latency_stats.h)覆盖文件冲突、撤销、诊断摘要和时间戳。

## 默认手感基准

运行 `scripts/Test_HapticBench.ps1` 编译独立的 48 kHz 内存波形测试。它核对菜单、脚步材质、枪械、异能、方向受击、雨滴及连续滑行等效果。新增的[持续负荷基准](../src/tests/sustain_bench.h)分别统计 0–1 秒、5–6 秒和 20–30 秒的左右 RMS、连续刺激时长、安静窗口和进入限幅区的比例。百分比以数字满量程为基准，无法替代实体手柄试机。

有意调整手感时，可指定一份可信的修改前源码，以同一驱动做 A/B。下列命令仅在本机合成与对比。参考树需要包含与当前测试接口兼容的源码。

```powershell
.\scripts\Test_HapticBench.ps1 -ReferenceRoot ..\reference
.\scripts\Test_FeedbackParity.ps1 -ReferenceRoot ..\reference -ReportChanges
```

参考树使用相同输入和通用检查，新版另验收持续负荷及遮蔽目标。`-ReportChanges` 核对输入事件，逐场景输出 `build\feedback-parity\changes.csv`，不会宣称完全一致。`triggers` 包含发送帧的标志，减少马达报文也可能改变该列。`triggerState` 是重建的左右扳机指令状态。默认严格比较仍然要求所有列一致。

[混音回归](../src/tests/feel_mix.h)还验证 44.1、48、96 kHz 的功率窗口、不同渲染块长度、真实变化后的恢复和无效输入静默。[反射测试](../src/tests/lookup_budget.h)在测试程序的合成名称表上运行正式属性遍历代码。仅测试程序定义 `BSI_NAME_FIXTURE`，正式插件不包含替换名称表的入口。

## 手感输出对照

在两份可信的源码树上运行同一份[模拟输入驱动](../src/tests/feel_reference.cpp)。参考目录需包含 `src/common`、`src/transport` 和 `config/bsi_dualsense.ini`。可先将已知版本解压到 `backups/feedback-reference`，或显式指定另一份本地源码。

```powershell
.\scripts\Test_FeedbackParity.ps1 -ReferenceRoot ..\reference
```

结果写入 `build/feedback-parity` 下的两个 `trace.tsv`。默认逐列严格核对。仅在有意调整环境波形时使用 `-AllowAmbientPcmChange`，该开关只允许 `environment` 场景的 `pcm48k4ch` 列变化。

对照覆盖 16 类武器、11 类异能、走路、跑步和 5 组组合场景，分别使用模板、较轻和较强三组测试参数。每 8 ms 比对扳机、震动脉冲、DSX 指令、USB 与蓝牙报文和四声道音频数据。脚步用例经过两边各自的采集逻辑，比较相同落脚通知下的力度、侧别和材质。`TestStepSync` 另测通知中断、恢复和只移动不落脚。新增场景单独由 `TestMovingStructures` 测试。该测试不启动游戏，无法验证 Hook 的实机调用顺序或手柄实际体感。

## 离线耐久测试

```powershell
.\scripts\Test_Soak.ps1 -Seconds 300 -Hours 8
```

[耐久测试](../scripts/Test_Soak.ps1)单独构建在 `build/soak`，实时时长由 `-Seconds` 控制，加速时长由 `-Hours` 控制。将其中一个设为 0 可单独运行另一组。两组均使用内存模拟设备，不启动 DSX、游戏或实际音频输出。

真实计时测试覆盖设备线程启动与停止、过期投递、延迟写和故障重连。加速模拟每 8 ms 推进一次，覆盖武器、异能、天轨、重生、计时跨界、队列过载和 48 kHz 四声道合成。

加速测试时长指模拟的游戏时间。内存和句柄采样仅用于判断本轮测试中是否持续增长。测试不能证明实体设备长时间连接的稳定性。

## 生成和检查玩家包

```powershell
.\scripts\package.ps1
.\scripts\Test_Package.ps1
```

本地场景试玩包使用 `scripts/package.ps1 -SkipBuild -ScenePreview` 和 `scripts/Test_Package.ps1 -ScenePreview`。它在同版普通包之外独立输出，只将安装模板的 `enable_scene_haptics` 从 0 改为 1。两种包均可用 `-NoGui` 进行命令行校验并运行离线套件。此模式跳过界面冒烟测试，完整验证仍使用默认参数。

1. [打包脚本](../scripts/package.ps1) 默认进行全量构建。刚完成完整构建时可用 `-SkipBuild`。脚本检查五个二进制的版本和构建时间，按[文件清单](../scripts/release_files.ps1)打包。若模板与审核过的默认配置不一致则停止。确实需要更新模板时，复核所有默认值和隐私字段，再更新打包脚本内按 UTF-8、LF 计算的模板摘要。
2. 产物为 `dist/BioShock-Infinite-DualSense-V<版本>-win32.zip` 和同名 `.zip.sha256`。包内 `README.md` 来自 [PLAYER.md](../PLAYER.md)，`SHA256SUMS.txt` 列出其余全部文件。校验可发现内容变化，不能证明发布者身份。保留文件来源和可信的外部摘要。
3. [验证脚本](../scripts/Test_Package.ps1) 核对 ZIP 摘要、单根目录、精确文件列表、路径安全与本地构建一致性。在含中文、空格、方括号和单引号的临时目录解压，逐项对比配置参考与安装模板的默认值，检查安装脚本能否识别所有组件，再运行包内默认离线套件。控制中心以 `--smoke-test` 隐藏运行，加载模板并绘制五个页面，跳过游戏目录发现、日志监控和控制器初始化。加上 `--compact` 后，还会在窄窗内向设置卡片注入模拟滚轮事件，核对整页滚动和底部保存栏的位置。最后修改临时副本的 INI，确认校验拒绝它。
4. 更新发布前，在空目录复验源码构建并执行上述脚本。再对照[实测清单](ROADMAP.md)记录实机结果。打包和测试都不执行上传。

### 核对发行包许可

项目自有部分采用 [MITNC-1.1](../LICENSE)（`LicenseRef-MITNC-1.1`）。根目录的许可文件沿用[上游 v1.1 模板](https://github.com/the-shop/mitnc/blob/v1.1/LICENSE)，版权声明使用本项目的署名。修改许可或署名时，同步检查[项目首页](../README.md)与[玩家指南](../PLAYER.md)，保留[第三方声明](../THIRD_PARTY_NOTICES.md)及各组件原有的许可和署名。

仅更新文档和许可时，可对已核验的同版构建执行 `scripts\package.ps1 -SkipBuild`，然后运行 `scripts\Test_Package.ps1`。核对包内 `LICENSE` 与仓库根目录文件一致，包内 `README.md` 与 `PLAYER.md` 一致。即使程序版本未变，压缩包摘要也会变化，分发时请配套使用新生成的 `.zip.sha256`。

## 需要设备的完整验证

> **会产生真实手柄输出。** 退出游戏，只连接一只可由 DSX 识别的 DualSense，确认已准备试机后才运行 `.\scripts\Run_Tests.ps1 -Hardware`。控制中心「实机通信测试」会先弹出确认。

完整套件要求本机 DSX UDP 可达。它会下发扳机、灯条、波形与震动指令并请求复位，同时测试看门狗及探测音频、输入设备。即使返回成功，也无法证明实体手柄每项效果都符合预期。实战验证另见[测试顺序](ROADMAP.md#待实测项目)。

测试实现位于 [test_suite.cpp](../src/tests/test_suite.cpp)。以进程退出码以及 `SUMMARY` 中的失败数判断结果。检查计数包括逐采样点断言，不能当成独立场景数量。

## 修改时同步检查

| 修改内容 | 需要同步的地方 |
| --- | --- |
| 新增 INI 参数 | `ModConfig`、解析与保存、模板、GUI、[配置参考](CONFIGURATION.md)、测试组 1 |
| 调整武器或异能 | 分类与曲线、普通脉冲、四声道事件、测试组 2–5 和 14 |
| 调整传输方式 | 后端能力、切换与复位、模拟服务、测试组 7–9 和 15 |
| 修改共享内存布局 | 发布方、读取方、版本常量、映射名称和测试组 1 |
| 支持其他游戏版本 | 独立核对目标指纹和引擎入口。保留版本检查，单独记录实际加载结果 |

提交前检查 `git status --short` 和 `git diff --cached --check`。避免把运行日志、游戏文件、用户 INI、原始存档、编译目录和私人备份加入源码历史。
