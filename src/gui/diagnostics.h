#pragma once

#include "bsi_version.h"
#include "common/telemetry.h"
#include "gui/app_actions.h"

namespace bsi_gui {

enum class DiagnosticLevel { Ready, Info, Attention };
struct DiagnosticRow {
    const char* name;
    const char* state;
    const char* tip;
    DiagnosticLevel level;
};
struct Diagnostics {
    std::vector<DiagnosticRow> rows;
    std::string summary;
};

// Keep free text (process details, logs, paths, controller IDs, backend and
// endpoint strings) out of both the status table and the clipboard report.
inline Diagnostics Diagnose(const DeployStatus& deploy, bool enabled, bool dirty,
                            bool yielded, bool fresh, const bsi_ds::LiveTelemetryData& td,
                            bool muted, bool audioEnabled) {
    using Level = DiagnosticLevel;
    Diagnostics out;
    out.summary = "BSI DualSense V" BSI_VERSION "\r\n";
    auto add = [&](const char* name, const char* state, const char* tip, Level level) {
        out.rows.push_back({name, state, tip, level});
        out.summary += std::string(name) + "  " + state + "\r\n";
    };
    if (!deploy.gameDirValid)
        add("游戏版本", "目录未选定", "在「启动与部署」选择含 BioShockInfinite.exe 的 Win32 目录。", Level::Attention);
    else if (!deploy.gameBuildMatched)
        add("游戏版本", "未匹配", "请检查 Steam Legacy 版 26635214。无法确认版本时请查看游戏日志。", Level::Attention);
    else add("游戏版本", "指纹匹配", "文件头与目标版本一致。实际采集状态以游戏遥测为准。", Level::Ready);

    if (deploy.deploymentLocked || deploy.deploymentPending)
        add("安装状态", deploy.deploymentLocked ? "正在写入" : "中断待恢复", "等待写入结束。若仍有中断记录，请重新安装或卸载。", Level::Attention);
    else if (deploy.unknownProxy)
        add("安装状态", "代理待确认", "先核对现有 xinput1_3.dll 的来源，安装前确认备份。", Level::Attention);
    else if (!deploy.IsFullyInstalled())
        add("安装状态", "组件不全", "关闭游戏，使用「启动与部署」安装或修复。", Level::Info);
    else if (deploy.deployedOutOfDate)
        add("安装状态", "构建不同", "如需更新，请关闭游戏并保留已有配置。", Level::Info);
    else add("安装状态", "文件齐全", "点击「检查安装」可进一步核验安装记录和文件。", Level::Ready);

    if (dirty) add("调优配置", "待保存", "未保存的参数不代表游戏当前配置。请先保存或重新读取。", Level::Info);
    else if (!enabled) add("调优配置", "已停用", "如需增强反馈，请启用 Mod 后重启游戏。", Level::Info);
    else add("调优配置", "已启用", "游戏内的实际生效情况见「实时调试与遥测」。", Level::Ready);

    if (yielded && !fresh) {
        add("设备数据", "等待读取", "控制中心已释放设备。进入游戏后仍无数据，请检查安装和日志。", Level::Info);
        return out; // Never report stale data as a disconnect or failed write.
    }
    if (yielded && (!td.buildVerified || td.hooksFailed || !td.modEnabled))
        add("游戏遥测", "部分功能受限", "检查启用状态、版本验证及采集入口失败数。", Level::Attention);
    else if (yielded) add("游戏遥测", "在线", "显示游戏进程最近上报的数据。", Level::Ready);
    else add("设备数据", "控制中心", "显示试机环境。启动游戏后切换到游戏遥测。", Level::Info);

    if (td.uncertainBinding)
        add("手柄匹配", "目标不明确", "先仅连接一只手柄，或在高级设置中指定设备。", Level::Attention);
    else if (td.controllerConnected)
        add("手柄匹配", td.connectionKind == 1 ? "USB" : td.connectionKind == 2 ? "蓝牙" : "已连接",
            "请在「实时调试与遥测」核对实际后端和输入。", Level::Ready);
    else add("手柄匹配", "未连接", "检查连接、设备可见性及 DSX 通信设置。", Level::Attention);

    if (yielded && td.padSource == 2 && !td.inputAssigned)
        add("输入", "原版 XInput", "仅在确认 0 号玩家对应此手柄时启用原生槽位绑定。", Level::Attention);
    else if (yielded && td.inputAssigned)
        add("输入", td.padSource == 2 ? "原生已绑定" : "输入桥", "游戏已匹配增强反馈设备。", Level::Ready);
    else if (!yielded && td.inputBridgeConnected)
        add("输入", "输入桥在线", "可查看扳机和摇杆读数。", Level::Ready);
    else add("输入", "等待读数", "检查手柄和输入桥。外部 XInput 映射需进入游戏后判断。", Level::Info);

    if (yielded) {
        if (!td.modEnabled) add("反馈状态", "未启用", "检查启用设置和游戏版本，详见运行日志。", Level::Attention);
        else if (td.inLoading || td.paused || td.inMenu || !td.inGameplay || !td.playerAlive)
            add("反馈状态", "等待可操作", "暂停、加载或没有有效角色时不会下发触觉。", Level::Info);
        else if (!td.inputAssigned)
            add("反馈状态", "输入未匹配", "查看「日志与测试」里的反馈状态，核对 0 号输入来源。", Level::Attention);
        else if (td.inCinematic || td.inputLocked)
            add("反馈状态", "剧情或操作锁定", "扳机已释放。输入桥可向四声道转发游戏发出的震动。", Level::Info);
        else if (td.weaponCategory == 0 && td.vigorCategory == 0)
            add("反馈状态", "空手", "未检测到武器或异能。检查环境震动时请观察游戏实际请求。", Level::Info);
        else add("反馈状态", "正常采集", "检查开火和异能事件计数，以及下方的设备写入状态。", Level::Ready);
    }
    if (td.outputConfirmed) add("设备输出", "写入成功", "后端已接受指令，实际阻力及震动仍需手动确认。", Level::Ready);
    else add("设备输出", "尚未确认", "待机、暂停或未绑定时可能没有输出。请结合写入失败次数判断。", Level::Info);
    if (td.usesDirectAudioHaptics) {
        if (td.audioEndpointVolume <= 100 && td.audioEndpointVolume < 80) {
            add("四声道触觉", "端点音量偏低",
                "检测到 Windows 中 DualSense 播放设备音量低于 80%。如需增强触感，请先检查耳机连接，再逐步调整端点音量。",
                Level::Attention);
        } else {
            add("四声道触觉", "端点就绪", td.audioEndpointVolume > 100
                ? "端点可用，当前插件未提供音量信息。"
                : "音频端点可用且音量正常，不代表游戏已经发出震动请求。", Level::Ready);
        }
    } else if (!audioEnabled) add("四声道触觉", "已关闭", "当前配置未启用四声道触觉。", Level::Info);
    else if (td.audioEndpointMuted || (!yielded && muted))
        add("四声道触觉", "静音或无音量", "DualSense 音频端点已静音或音量过低。请检查对应设备的静音和音量设置。", Level::Attention);
    else add("四声道触觉", "未启用", "检查 USB 或虚拟四声道端点。无可用端点时使用兼容反馈。", Level::Info);
    out.summary += "写入失败 " + std::to_string(td.failedWrites) + "  过期脉冲 " +
                   std::to_string(td.expiredPulses) + "  丢弃事件 " + std::to_string(td.droppedEvents) + "\r\n";
    if (td.eventToAck.count) out.summary += "事件到写入 P95 " + std::to_string(td.eventToAck.p95Us) + " us\r\n";
    return out;
}
} // namespace bsi_gui
