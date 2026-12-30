#ifndef UNICODE
#define UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "common/config.h"
#include "common/feedback_clock.h"
#include "common/footsteps.h"
#include "common/logger.h"
#include "common/weapon_catalog.h"
#include "gui/app_actions.h"
#include "gui/config_guard.h"
#include "gui/diagnostics.h"
#include "bsi_version.h"
#include "gui/live_controller_session.h"
#include "gui/resource.h"

#include "imgui.h"
#include "backends/imgui_impl_dx11.h"
#include "backends/imgui_impl_win32.h"

#include <windows.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi.h>
#include "gui/smoke_capture.h"
#include <objbase.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <future>
#include <string>
#include <utility>
#include <vector>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {

// DirectX 11 state
ID3D11Device* g_d3dDevice = nullptr;
ID3D11DeviceContext* g_d3dContext = nullptr;
IDXGISwapChain* g_swapChain = nullptr;
ID3D11RenderTargetView* g_mainRtv = nullptr;
D3D_FEATURE_LEVEL g_d3dFeatureLevel = D3D_FEATURE_LEVEL_11_0;
UINT g_resizeWidth = 0;
UINT g_resizeHeight = 0;
bool g_closeRequested = false;

// Typography hierarchy
ImFont* g_fontRegular = nullptr;
ImFont* g_fontBold = nullptr;
ImFont* g_fontTitle = nullptr;
float g_dpiScale = 1.0f;

float S(float px) { return std::round(px * g_dpiScale); }

void CreateRenderTarget() {
    ID3D11Texture2D* backBuf = nullptr;
    if (SUCCEEDED(g_swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuf))) && backBuf) {
        g_d3dDevice->CreateRenderTargetView(backBuf, nullptr, &g_mainRtv);
        backBuf->Release();
    }
}

void CleanupRenderTarget() {
    if (g_mainRtv) {
        g_mainRtv->Release();
        g_mainRtv = nullptr;
    }
}

bool CreateDeviceD3D(HWND hWnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    const D3D_FEATURE_LEVEL levels[2] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2,
        D3D11_SDK_VERSION, &sd, &g_swapChain, &g_d3dDevice, &level, &g_d3dContext);
    if (FAILED(hr)) {
        hr = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2,
            D3D11_SDK_VERSION, &sd, &g_swapChain, &g_d3dDevice, &level, &g_d3dContext);
    }
    if (FAILED(hr)) return false;
    g_d3dFeatureLevel = level;
    CreateRenderTarget();
    return true;
}

void CleanupDeviceD3D() {
    CleanupRenderTarget();
    if (g_swapChain) { g_swapChain->Release(); g_swapChain = nullptr; }
    if (g_d3dContext) { g_d3dContext->Release(); g_d3dContext = nullptr; }
    if (g_d3dDevice) { g_d3dDevice->Release(); g_d3dDevice = nullptr; }
}

LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) return true;

    switch (msg) {
        case WM_GETMINMAXINFO: {
            auto* minMax = reinterpret_cast<MINMAXINFO*>(lParam);
            minMax->ptMinTrackSize.x = static_cast<LONG>(S(762));
            minMax->ptMinTrackSize.y = static_cast<LONG>(S(464));
            return 0;
        }
        case WM_SIZE:
            if (wParam == SIZE_MINIMIZED) return 0;
            g_resizeWidth = static_cast<UINT>(LOWORD(lParam));
            g_resizeHeight = static_cast<UINT>(HIWORD(lParam));
            return 0;
        case WM_SYSCOMMAND:
            if ((wParam & 0xFFF0) == SC_KEYMENU) return 0;
            break;
        case WM_CLOSE:
            g_closeRequested = true;
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

void EnableDpiAwareness() {
    using SetDpiCtxFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        auto fn = reinterpret_cast<SetDpiCtxFn>(GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
        if (fn && fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) return;
    }
    SetProcessDPIAware();
}

void EnableDarkTitleBar(HWND hwnd) {
    const BOOL dark = TRUE;
    if (FAILED(DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark)))) {
        DwmSetWindowAttribute(hwnd, 19, &dark, sizeof(dark));
    }
}

void ApplyPlayStationTheme(float dpiScale) {
    ImGui::StyleColorsDark();
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowPadding = ImVec2(16.0f, 14.0f);
    s.FramePadding = ImVec2(11.0f, 6.0f);
    s.CellPadding = ImVec2(8.0f, 5.0f);
    s.ItemSpacing = ImVec2(10.0f, 8.0f);
    s.ItemInnerSpacing = ImVec2(7.0f, 5.0f);
    s.ScrollbarSize = 14.0f;
    s.GrabMinSize = 14.0f;
    s.WindowRounding = 0.0f;
    s.ChildRounding = 9.0f;
    s.FrameRounding = 7.0f;
    s.PopupRounding = 8.0f;
    s.ScrollbarRounding = 6.0f;
    s.GrabRounding = 6.0f;
    s.TabRounding = 6.0f;
    s.WindowBorderSize = 0.0f;
    s.ChildBorderSize = 1.0f;
    s.FrameBorderSize = 0.0f;
    s.TabBarBorderSize = 1.0f;

    ImVec4* c = s.Colors;
    c[ImGuiCol_Text]                 = ImVec4(0.93f, 0.95f, 0.99f, 1.00f);
    c[ImGuiCol_TextDisabled]         = ImVec4(0.56f, 0.62f, 0.72f, 1.00f);
    c[ImGuiCol_ScrollbarBg]         = ImVec4(0.06f,0.085f,0.125f,1);
    c[ImGuiCol_ScrollbarGrab]       = ImVec4(0.23f,0.31f,0.43f,1);
    c[ImGuiCol_ScrollbarGrabHovered]= ImVec4(.32f,.51f,.77f,1);
    c[ImGuiCol_ScrollbarGrabActive] = ImVec4(.37f,.61f,.92f,1);
    c[ImGuiCol_WindowBg]             = ImVec4(0.047f, 0.067f, 0.102f, 1.00f);
    c[ImGuiCol_ChildBg]              = ImVec4(0.087f, 0.119f, 0.173f, 1.00f);
    c[ImGuiCol_PopupBg]              = ImVec4(0.095f, 0.115f, 0.165f, 0.98f);
    c[ImGuiCol_Border]               = ImVec4(0.19f, 0.24f, 0.33f, 0.85f);
    c[ImGuiCol_FrameBg]              = ImVec4(0.13f, 0.16f, 0.22f, 1.00f);
    c[ImGuiCol_FrameBgHovered]       = ImVec4(0.18f, 0.23f, 0.32f, 1.00f);
    c[ImGuiCol_FrameBgActive]        = ImVec4(0.22f, 0.30f, 0.42f, 1.00f);
    c[ImGuiCol_TitleBg]              = ImVec4(0.047f, 0.067f, 0.102f, 1.00f);
    c[ImGuiCol_TitleBgActive]        = ImVec4(0.09f, 0.13f, 0.21f, 1.00f);
    c[ImGuiCol_CheckMark]            = ImVec4(0.28f, 0.72f, 1.00f, 1.00f);
    c[ImGuiCol_SliderGrab]           = ImVec4(0.18f, 0.58f, 0.98f, 1.00f);
    c[ImGuiCol_SliderGrabActive]     = ImVec4(0.34f, 0.74f, 1.00f, 1.00f);
    c[ImGuiCol_Button]               = ImVec4(0.15f, 0.20f, 0.29f, 1.00f);
    c[ImGuiCol_ButtonHovered]        = ImVec4(0.21f, 0.29f, 0.42f, 1.00f);
    c[ImGuiCol_ButtonActive]         = ImVec4(0.14f, 0.48f, 0.86f, 1.00f);
    c[ImGuiCol_Header]               = ImVec4(0.15f, 0.24f, 0.38f, 0.90f);
    c[ImGuiCol_HeaderHovered]        = ImVec4(0.19f, 0.35f, 0.56f, 0.95f);
    c[ImGuiCol_HeaderActive]         = ImVec4(0.16f, 0.48f, 0.84f, 1.00f);
    c[ImGuiCol_Separator]            = ImVec4(0.19f, 0.24f, 0.33f, 0.85f);
    c[ImGuiCol_Tab]                  = ImVec4(0.10f, 0.13f, 0.19f, 1.00f);
    c[ImGuiCol_TabHovered]           = ImVec4(0.18f, 0.42f, 0.74f, 1.00f);
    c[ImGuiCol_TabSelected]          = ImVec4(0.13f, 0.46f, 0.86f, 1.00f);
    c[ImGuiCol_TabDimmed]            = ImVec4(0.08f, 0.10f, 0.15f, 1.00f);
    c[ImGuiCol_PlotHistogram]        = ImVec4(0.20f, 0.62f, 0.98f, 1.00f);
    c[ImGuiCol_TableHeaderBg]        = ImVec4(0.12f, 0.15f, 0.21f, 1.00f);
    c[ImGuiCol_TableBorderLight]     = ImVec4(0.18f, 0.23f, 0.31f, 0.65f);
    c[ImGuiCol_TableRowBgAlt]        = ImVec4(0.11f, 0.135f, 0.185f, 0.55f);

    if (dpiScale > 1.01f) {
        s.ScaleAllSizes(dpiScale);
    }
}

void LoadChineseFonts(float dpiScale, const std::string& extraUtf8 = {}) {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Flags |= ImFontAtlasFlags_NoPowerOfTwoHeight;

    // Persistent storage for custom glyph ranges (ImGui reads these pointers during Build()).
    // Using ChineseSimplifiedCommon (~2,500 chars) + every UI/domain character + runtime paths
    // keeps the 3-weight atlas compact (~15-35 MB) across 100%-250% DPI instead of overflowing
    // D3D11's 16384px texture limit (which happened at >=125% DPI with 3x ChineseFull + 2x oversample).
    static ImVector<ImWchar> uiRanges;
    static ImVector<ImWchar> titleRanges;
    uiRanges.clear();
    titleRanges.clear();

    {
        ImFontGlyphRangesBuilder builder;
        builder.AddRanges(io.Fonts->GetGlyphRangesChineseSimplifiedCommon());
        static const ImWchar extraPunct[] = {
            0x2190, 0x2199, // arrows
            0x2248, 0x2248, // approx
            0x2713, 0x2714, // checkmarks
            0,
        };
        builder.AddRanges(extraPunct);
        // Every CJK character used across src/gui & src/common outside ImGui's 2,500-char common table,
        // plus common controller/haptics/game-UI terminology.
        builder.AddText(
            "刹咔嗒屏崩弩扳抑拟氛浏溃溢狙瞄署账蹬辑阈阱霰频馈魅"
            "轨盐盾钩乌鸦匣栓筒槽谐振阻尼包络瞬态削波噪漂移校准耦合异步驻留滚轮悬停静音端点削减衰减");
        if (!extraUtf8.empty()) {
            builder.AddText(extraUtf8.c_str());
        }
        builder.BuildRanges(&uiRanges);
    }
    {
        ImFontGlyphRangesBuilder tb;
        tb.AddRanges(io.Fonts->GetGlyphRangesDefault());
        tb.AddText("DualSense 启动与部署 设备诊断 参数调优 实时调试与遥测 日志与测试 生化奇兵：无限 增强控制中心");
        tb.BuildRanges(&titleRanges);
    }

    auto tryLoad = [&](const char* path, float sz, const ImWchar* ranges) -> ImFont* {
        if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) return nullptr;
        ImFontConfig cfg{};
        // OversampleH=1 + PixelSnapH keeps CJK strokes crisp while halving atlas area at HiDPI.
        cfg.OversampleH = 1;
        cfg.OversampleV = 1;
        cfg.PixelSnapH = true;
        return io.Fonts->AddFontFromFileTTF(path, std::round(sz * dpiScale), &cfg, ranges);
    };

    const char* regularCandidates[] = {
        "C:\\Windows\\Fonts\\msyh.ttc",
        "C:\\Windows\\Fonts\\msyh.ttf",
        "C:\\Windows\\Fonts\\simhei.ttf",
        "C:\\Windows\\Fonts\\simsun.ttc",
    };
    const char* boldCandidates[] = {
        "C:\\Windows\\Fonts\\msyhbd.ttc",
        "C:\\Windows\\Fonts\\msyhbd.ttf",
        "C:\\Windows\\Fonts\\msyh.ttc",
        "C:\\Windows\\Fonts\\simhei.ttf",
    };

    const int maxTexDim = (g_d3dFeatureLevel >= D3D_FEATURE_LEVEL_11_0) ? 16384 : 8192;
    auto buildAtlasFits = [&]() -> bool {
        if (!io.Fonts->Build()) return false;
        if (io.Fonts->TexWidth <= 0 || io.Fonts->TexHeight <= 0) return false;
        if (io.Fonts->TexWidth > maxTexDim || io.Fonts->TexHeight > maxTexDim) return false;
        const uint64_t rgbaBytes = static_cast<uint64_t>(io.Fonts->TexWidth) *
                                   static_cast<uint64_t>(io.Fonts->TexHeight) * 4ull;
        return rgbaBytes <= (128ull * 1024ull * 1024ull);
    };

    auto loadSet = [&](bool singleWeight) {
        io.Fonts->Clear();
        g_fontRegular = nullptr;
        g_fontBold = nullptr;
        g_fontTitle = nullptr;
        for (const char* p : regularCandidates) {
            g_fontRegular = tryLoad(p, 17.5f, uiRanges.Data);
            if (g_fontRegular) break;
        }
        if (!singleWeight) {
            for (const char* p : boldCandidates) {
                g_fontBold = tryLoad(p, 18.0f, uiRanges.Data);
                if (g_fontBold) break;
            }
            for (const char* p : boldCandidates) {
                g_fontTitle = tryLoad(p, 24.0f, titleRanges.Data);
                if (g_fontTitle) break;
            }
        }
        if (!g_fontRegular) g_fontRegular = io.Fonts->AddFontDefault();
        if (!g_fontBold) g_fontBold = g_fontRegular;
        if (!g_fontTitle) g_fontTitle = g_fontBold;
        io.FontDefault = g_fontRegular;
    };

    loadSet(false);
    if (!buildAtlasFits()) {
        loadSet(true);
        if (!buildAtlasFits()) {
            io.Fonts->Clear();
            g_fontRegular = io.Fonts->AddFontDefault();
            g_fontBold = g_fontRegular;
            g_fontTitle = g_fontRegular;
            io.FontDefault = g_fontRegular;
            io.Fonts->Build();
        }
    }
}

void PushBold() { if (g_fontBold) ImGui::PushFont(g_fontBold); }
void PopBold() { if (g_fontBold) ImGui::PopFont(); }

void DrawSectionTitle(const char* title, const ImVec4& accent = ImVec4(0.32f, 0.74f, 1.0f, 1.0f)) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = ImGui::GetTextLineHeight();
    ImGui::GetWindowDrawList()->AddRectFilled(
        ImVec2(p.x, p.y + 2.0f),
        ImVec2(p.x + S(3.5f), p.y + h - 1.0f),
        ImGui::ColorConvertFloat4ToU32(accent), 2.0f);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + S(10.0f));
    PushBold();
    ImGui::TextColored(accent, "%s", title);
    PopBold();
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
}

struct WeaponMenuItem {
    bsi_ds::WeaponCategory cat;
    const char* label;
};

constexpr WeaponMenuItem kWeaponItems[] = {
    { bsi_ds::WeaponCategory::Pistol,      "手枪 (Broadsider Pistol)" },
    { bsi_ds::WeaponCategory::HandCannon,  "左轮 / 手炮 (Hand Cannon)" },
    { bsi_ds::WeaponCategory::Carbine,     "卡宾枪 (Carbine)" },
    { bsi_ds::WeaponCategory::Burstgun,    "三连发步枪 (Burstgun)" },
    { bsi_ds::WeaponCategory::MachineGun,  "连发机枪 (Machine Gun)" },
    { bsi_ds::WeaponCategory::Repeater,    "高速连发步枪 (Repeater)" },
    { bsi_ds::WeaponCategory::CrankGun,    "转轮重机枪 (Crank Gun)" },
    { bsi_ds::WeaponCategory::Shotgun,     "霰弹枪 (Shotgun)" },
    { bsi_ds::WeaponCategory::Heater,      "火焰霰弹枪 (Heater)" },
    { bsi_ds::WeaponCategory::SniperRifle, "狙击步枪 (Sniper Rifle · 二道火)" },
    { bsi_ds::WeaponCategory::RPG,         "火箭筒 (RPG)" },
    { bsi_ds::WeaponCategory::VolleyGun,   "榴弹发射器 (Volley Gun)" },
    { bsi_ds::WeaponCategory::HailFire,    "遥控榴弹炮 (Hail Fire)" },
    { bsi_ds::WeaponCategory::RadarRange,  "DLC 微波射线枪 (Radar Range)" },
    { bsi_ds::WeaponCategory::Crossbow,    "DLC 十字弩 (Crossbow)" },
};

struct VigorMenuItem {
    bsi_ds::VigorCategory cat;
    const char* label;
};

constexpr VigorMenuItem kVigorItems[] = {
    { bsi_ds::VigorCategory::ShockJockey,    "电击异能 (Shock Jockey)" },
    { bsi_ds::VigorCategory::DevilsKiss,     "火焰异能 (Devil's Kiss)" },
    { bsi_ds::VigorCategory::Charge,         "冲锋异能 (Charge)" },
    { bsi_ds::VigorCategory::ReturnToSender, "吸收护盾 (Return to Sender)" },
    { bsi_ds::VigorCategory::Undertow,       "水流推拉 (Undertow)" },
    { bsi_ds::VigorCategory::MurderOfCrows,  "乌鸦群 (Murder of Crows)" },
    { bsi_ds::VigorCategory::BuckingBronco,  "浮空冲击 (Bucking Bronco)" },
    { bsi_ds::VigorCategory::Possession,     "魅惑控制 (Possession)" },
    { bsi_ds::VigorCategory::OldManWinter,   "DLC 冰冻异能 (Old Man Winter)" },
    { bsi_ds::VigorCategory::PeepingTom,     "DLC 潜行透视 (Peeping Tom)" },
};

enum class TaskKind { Other, Launch, Deploy, Tests, HardwareTest, Verify };

struct AppState {
    std::wstring projectRoot;
    std::future<std::vector<bsi_ds::DeviceBinding>> scan;
    std::vector<bsi_ds::DeviceBinding> pads;
    std::wstring gameBinDir;
    std::wstring dsxExePath;
    std::wstring logPath;

    char gameDirBuf[512] = {};
    char dsxPathBuf[512] = {};

    bsi_gui::DeployStatus deployStatus{};
    uint32_t gamePid = 0;
    uint32_t dsxPid = 0;

    bsi_ds::ModConfig cfg{};
    bsi_ds::ModConfig savedCfg{};
    std::wstring activeConfigPath;
    bsi_gui::ConfigGuard configGuard;
    bsi_gui::ConfigGuard templateGuard;
    bool templateAvailable = false;
    std::string testMode;

    bool autoStartDsxOnLaunch = true;
    bool preserveConfigOnUpdate = true;
    bool syncConfigToRepoTemplate = false;
    int tuningSection = 0;
    bool openUninstallConfirm = false;

    // The worker returns a value. Only the UI thread reads or changes UI state.
    std::future<bsi_gui::ActionResult> task;
    TaskKind taskKind = TaskKind::Other;
    std::string taskName;
    bsi_gui::ActionResult lastAction{};
    bool hasActionResult = false;
    std::string testSuiteOutput;
    int testSuiteExitCode = -1;

    // Log viewer
    std::vector<std::string> logLines;
    uint64_t logFileSize = 0;
    uint64_t lastLogPollMs = 0;
    bool logAutoRefresh = true;
    bool logAutoScroll = true;
    int page = 0;
    bool showTestResults = false;
    uint64_t followedLogSize = 0;
    float logScrollY = 0;
    int logLevelFilter = 0;
    char logSearchBuf[128] = {};

    // Status toast banner
    std::string toastText;
    bool toastIsError = false;
    uint64_t toastUntilMs = 0;

    uint64_t lastStatusPollMs = 0;
    bsi_gui::LiveControllerSession controller;

    void SetToast(const std::string& msg, bool isErr, uint64_t durationMs = 4500) {
        toastText = msg;
        toastIsError = isErr;
        toastUntilMs = bsi_ds::FeedbackNowMs() + durationMs;
    }

    void SyncPathBuffers() {
        const std::string g = bsi_gui::WideToUtf8(gameBinDir);
        const std::string d = bsi_gui::WideToUtf8(dsxExePath);
        std::memset(gameDirBuf, 0, sizeof(gameDirBuf));
        std::memcpy(gameDirBuf, g.data(), std::min(g.size(), sizeof(gameDirBuf) - 1));
        std::memset(dsxPathBuf, 0, sizeof(dsxPathBuf));
        std::memcpy(dsxPathBuf, d.data(), std::min(d.size(), sizeof(dsxPathBuf) - 1));
    }

    bool Dirty() const { return !(cfg == savedCfg); }

    std::wstring RepoIni() const { return projectRoot + L"\\config\\bsi_dualsense.ini"; }

    bool RefreshConfigFromDisk() {
        activeConfigPath.clear();
        if (deployStatus.deploymentPending || deployStatus.deploymentLocked) {
            SetToast("部署尚未结束，请先在「启动与部署」检查状态。", true);
            return false;
        }
        const auto repo = RepoIni();
        const auto target = deployStatus.gameDirValid ? bsi_gui::GameConfigPath(gameBinDir) : repo;
        bsi_ds::ModConfig loaded{};
        if (!configGuard.Load(target, deployStatus.gameDirValid ? repo : L"", loaded, !deployStatus.gameDirValid)) {
            SetToast("配置读取失败，已暂停保存。请检查目标 INI 和配置模板。", true);
            return false;
        }
        bsi_ds::ModConfig scratch{};
        templateAvailable = !deployStatus.portablePackage && deployStatus.gameDirValid &&
                            templateGuard.Load(repo, L"", scratch, true);
        activeConfigPath = target;
        cfg = loaded;
        savedCfg = loaded;
        controller.UpdateConfig(cfg);
        return true;
    }

    void SetGameDirectory(const std::wstring& dir) {
        if (gameBinDir == dir) return;
        if (Dirty() || task.valid()) {
            SetToast("请等待任务结束并保存或重新读取配置后再更改游戏目录。", true);
            SyncPathBuffers();
            return;
        }
        controller.SuspendOutput();
        gameBinDir = dir;
        syncConfigToRepoTemplate = false;
        deployStatus = bsi_gui::InspectDeployStatus(gameBinDir, projectRoot);
        if (deployStatus.gameDirValid || activeConfigPath != RepoIni()) RefreshConfigFromDisk();
    }

    bool SaveCurrentConfig() {
        if (task.valid()) {
            SetToast("请等后台任务完成后再保存。", true);
            return false;
        }
        RefreshEnvironment();
        if (deployStatus.deploymentPending || deployStatus.deploymentLocked) {
            SetToast("部署尚未结束，已暂停写入配置。请先检查「启动与部署」。", true);
            return false;
        }
        const auto repo = RepoIni();
        if (!bsi_gui::CanSaveConfig(activeConfigPath, gameBinDir, deployStatus.gameDirValid,
                                    repo, syncConfigToRepoTemplate)) {
            SetToast("请核对游戏目录并重新读取配置。只写项目模板时需在高级设置中明确勾选同步。", true);
            return false;
        }
        if (!deployStatus.gameDirValid && (!cfg.preferredDevice.empty() || cfg.nativeSlotIsDualSense)) {
            SetToast("手柄绑定仅保存到游戏目录。请先选择游戏目录或清除绑定。", true);
            return false;
        }
        if (deployStatus.portablePackage && activeConfigPath == repo) {
            SetToast("请选择有效的游戏目录。发行包模板仅供读取。", true);
            return false;
        }
        using Result = bsi_gui::ConfigSaveResult;
        auto save = [&](bsi_gui::ConfigGuard& guard, const std::wstring& path) {
            const auto result = guard.Save(cfg);
            if (result != Result::Conflict) return result;
            controller.SuspendOutput();
            const auto msg = L"其他程序已更改、新建或移除这个配置文件。\n\n" + path +
                             L"\n\n是否用当前参数覆盖磁盘版本？选择“否”会保留你的编辑，可稍后重新读取。";
            if (MessageBoxW(nullptr, msg.c_str(), L"检测到配置冲突",
                            MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) != IDYES) return result;
            return guard.Save(cfg, true);
        };
        const auto result = save(configGuard, activeConfigPath);
        if (result != Result::Saved) {
            SetToast(bsi_gui::ConfigSaveMessage(result), true, 6500);
            return false;
        }
        savedCfg = cfg;
        controller.UpdateConfig(cfg);
        if (syncConfigToRepoTemplate && activeConfigPath != repo && !deployStatus.portablePackage) {
            const auto secondary = templateAvailable ? save(templateGuard, repo) : Result::Unreadable;
            if (secondary != Result::Saved) {
                SetToast(std::string("游戏配置已保存，模板未写入。") + bsi_gui::ConfigSaveMessage(secondary), true, 6500);
                return true;
            }
        }
        SetToast(activeConfigPath == repo ? "已保存到项目模板。" : "已保存游戏配置。", false);
        return true;
    }

    void RefreshEnvironment() {
        gamePid = bsi_gui::FindProcessPidByName(L"BioShockInfinite.exe");
        dsxPid = bsi_gui::FindProcessPidByName(L"DSX.exe");
        const bool blocked = deployStatus.deploymentPending || deployStatus.deploymentLocked;
        deployStatus = bsi_gui::InspectDeployStatus(gameBinDir, projectRoot);
        if (blocked && !deployStatus.deploymentPending && !deployStatus.deploymentLocked &&
            !task.valid() && !Dirty() && activeConfigPath.empty()) {
            RefreshConfigFromDisk();
        }
    }

    template <typename Fn>
    void RunAsyncTask(const std::string& label, Fn&& fn, TaskKind kind = TaskKind::Other) {
        if (task.valid()) return;
        taskName = label;
        taskKind = kind;
        try {
            task = std::async(std::launch::async, std::forward<Fn>(fn));
        } catch (const std::exception&) {
            if (kind == TaskKind::Launch || kind == TaskKind::HardwareTest) controller.FinishLaunch(false, bsi_ds::FeedbackNowMs());
            SetToast("无法启动后台任务。", true);
        }
    }

    void PollTask() {
        if (!task.valid() || task.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) return;
        try {
            lastAction = task.get();
        } catch (const std::exception& error) {
            lastAction = {false, -1, "后台任务异常终止，请检查操作日志。", error.what()};
        }
        hasActionResult = true;
        SetToast(lastAction.summary, !lastAction.ok, 5500);
        if (taskKind == TaskKind::Launch) controller.FinishLaunch(lastAction.ok, bsi_ds::FeedbackNowMs());
        if (taskKind == TaskKind::HardwareTest) controller.FinishLaunch(false, bsi_ds::FeedbackNowMs());
        if (taskKind == TaskKind::Tests || taskKind == TaskKind::HardwareTest) {
            testMode = taskKind == TaskKind::HardwareTest ? "实机通信测试" : "离线测试";
            testSuiteOutput = lastAction.detailLog;
            testSuiteExitCode = lastAction.exitCode;
        }
        RefreshEnvironment();
        if ((taskKind == TaskKind::Deploy || taskKind == TaskKind::Launch) && lastAction.ok && !Dirty()) {
            RefreshConfigFromDisk();
        }
    }

    void Shutdown() {
        controller.Shutdown();
        if (task.valid()) task.wait();
    }
};

constexpr ImGuiWindowFlags kFixedPanel = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;

void DrawTriggerCurveCard(const char* id,
                          const char* title,
                          const bsi_ds::TriggerCommand& cmd,
                          uint8_t rawPress,
                          const ImVec4& accentColor) {
    ImGui::BeginChild(id, ImVec2(0, S(188.0f)), ImGuiChildFlags_Borders, kFixedPanel);
    PushBold();
    ImGui::TextColored(accentColor, "%s", title);
    PopBold();
    ImGui::SameLine();
    ImGui::TextDisabled("·  %s", bsi_gui::TriggerModeLabel(cmd.mode));

    char paramBuf[128] = "当前无阻力";
    if (cmd.paramCount > 0) {
        int off = std::snprintf(paramBuf, sizeof(paramBuf), "曲线参数: [");
        for (uint8_t i = 0; i < cmd.paramCount && off < static_cast<int>(sizeof(paramBuf)) - 8; ++i) {
            off += std::snprintf(paramBuf + off, sizeof(paramBuf) - static_cast<size_t>(off),
                                 "%s%d", (i == 0 ? "" : ", "), cmd.params[i]);
        }
        std::snprintf(paramBuf + off, sizeof(paramBuf) - static_cast<size_t>(off), "]");
    }
    ImGui::TextDisabled("%s", paramBuf);

    float zones[10] = {};
    bsi_gui::SampleTriggerResistanceCurve(cmd, zones);

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float barBottomSpace = S(22.0f);
    const float chartH = std::max(S(58.0f), avail.y - barBottomSpace - S(6.0f));
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1 = ImVec2(p0.x + avail.x, p0.y + chartH);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, p1, IM_COL32(13, 17, 25, 255), S(6.0f));
    dl->AddRect(p0, p1, IM_COL32(48, 60, 82, 200), S(6.0f));

    const float leftAxisW = S(20.0f);
    const float padR = S(10.0f);
    const float padY = S(9.0f);
    const float gx0 = p0.x + leftAxisW;
    const float gx1 = p1.x - padR;
    const float gy0 = p0.y + padY;
    const float gy1 = p1.y - padY;
    const float innerW = std::max(10.0f, gx1 - gx0);
    const float innerH = std::max(10.0f, gy1 - gy0);

    // Subtle Y-axis labels (8 / 4 / 0) and reference lines
    const float midY = gy0 + innerH * 0.5f;
    dl->AddLine(ImVec2(gx0, gy0), ImVec2(gx1, gy0), IM_COL32(55, 66, 88, 70), 1.0f);
    dl->AddLine(ImVec2(gx0, midY), ImVec2(gx1, midY), IM_COL32(65, 78, 102, 100), 1.0f);
    dl->AddText(ImVec2(p0.x + S(5.0f), gy0 - S(5.0f)), IM_COL32(120, 134, 158, 190), "8");
    dl->AddText(ImVec2(p0.x + S(5.0f), midY - S(6.0f)), IM_COL32(120, 134, 158, 190), "4");
    dl->AddText(ImVec2(p0.x + S(5.0f), gy1 - S(10.0f)), IM_COL32(120, 134, 158, 190), "0");

    const float barW = innerW / 10.0f;
    const ImU32 barCol = ImGui::ColorConvertFloat4ToU32(ImVec4(accentColor.x, accentColor.y, accentColor.z, 0.48f));
    const ImU32 lineCol = ImGui::ColorConvertFloat4ToU32(accentColor);

    ImVec2 prevPt{};
    for (int i = 0; i < 10; ++i) {
        const float norm = std::clamp(zones[i] / 8.0f, 0.0f, 1.0f);
        const float x0 = gx0 + barW * static_cast<float>(i) + S(2.0f);
        const float x1 = gx0 + barW * static_cast<float>(i + 1) - S(2.0f);
        const float yTop = gy1 - norm * innerH;
        if (norm > 0.01f) {
            dl->AddRectFilled(ImVec2(x0, yTop), ImVec2(x1, gy1), barCol, S(2.5f));
        }
        const ImVec2 centerPt((x0 + x1) * 0.5f, yTop);
        if (i > 0) dl->AddLine(prevPt, centerPt, lineCol, S(2.0f));
        dl->AddCircleFilled(centerPt, S(3.0f), lineCol);
        prevPt = centerPt;
    }

    if (rawPress > 2) {
        const float pressNorm = static_cast<float>(rawPress) / 255.0f;
        const float px = gx0 + pressNorm * innerW;
        dl->AddLine(ImVec2(px, p0.y + S(3.0f)), ImVec2(px, p1.y - S(3.0f)), IM_COL32(255, 224, 96, 240), S(2.5f));
    }

    ImGui::Dummy(ImVec2(avail.x, chartH));

    // Compact live press progress bar underneath
    char pressOverlay[48];
    std::snprintf(pressOverlay, sizeof(pressOverlay), "实时按压行程 %d%%", static_cast<int>(std::round(rawPress * 100.0f / 255.0f)));
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImVec4(accentColor.x, accentColor.y, accentColor.z, 0.78f));
    ImGui::ProgressBar(static_cast<float>(rawPress) / 255.0f, ImVec2(-1, S(18.0f)), pressOverlay);
    ImGui::PopStyleColor();
    ImGui::EndChild();
}


constexpr const char* kPages[] = {"启动与部署", "设备诊断", "参数调优", "实时调试与遥测", "日志与测试"};
constexpr const char* kPageNotes[] = {
    "管理游戏目录、安装版本和启动选项", "核对设备、输入和反馈通道",
    "设置扳机、握把与灯条", "预览阻力曲线，查看游戏事件和输出", "查看运行记录，分开执行离线和实机测试"
};

void BeginPanel(const char* id) {
    // The page is the only vertical scroll owner. Tiles follow their content,
    // including wrapped paths, localized labels and newly revealed controls.
    ImGui::BeginChild(id, ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY |
                      ImGuiChildFlags_AlwaysAutoResize | ImGuiChildFlags_NavFlattened, kFixedPanel);
}

void NextColumn(bool paired) {
    if (paired) ImGui::TableSetColumnIndex(1);
    else { ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0); }
}

bool AccentButton(const char* label, float w, float h = 36) {
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(36, 101, 218, 255));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(49, 122, 242, 255));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(31, 83, 179, 255));
    PushBold();
    const bool clicked = ImGui::Button(label, ImVec2(S(w), S(h)));
    PopBold();
    ImGui::PopStyleColor(3);
    return clicked;
}

bool Segment(const char* text, bool selected, float width) {
    ImGui::PushStyleColor(ImGuiCol_Button, selected ? IM_COL32(40, 70, 116, 255) : IM_COL32(24, 33, 49, 255));
    ImGui::PushStyleColor(ImGuiCol_Text, selected ? IM_COL32(209, 231, 255, 255) : IM_COL32(167, 182, 204, 255));
    const bool click = ImGui::Button(text, ImVec2(S(width), S(32)));
    ImGui::PopStyleColor(2);
    return click;
}

void NavIcon(ImDrawList* dl, ImVec2 c, int n, ImU32 col) {
    auto p = [&](float x, float y) { return ImVec2(c.x + S(x), c.y + S(y)); };
    auto line = [&](float x, float y, float x2, float y2) { dl->AddLine(p(x,y), p(x2,y2), col, S(2)); };
    if (n == 0) {
        for (int i=0; i<4; ++i) {
            const float x = (i & 1) ? 2.f : -9.f, y = (i & 2) ? 2.f : -9.f;
            dl->AddRect(p(x,y), p(x+7,y+7), col, S(2), 0, S(1.5f));
        }
    } else if (n == 1) {
        line(-10,0,-6,0); line(-6,0,-3,-7); line(-3,-7,2,8); line(2,8,5,0); line(5,0,10,0);
    } else if (n == 2) {
        for (int i=-1;i<2;++i) {
            const float y = i*7.f, x = i ? -3.f : 4.f;
            line(-9,y,x-3,y); line(x+3,y,9,y);
            dl->AddCircle(p(x,y), S(2.5f), col, 16, S(1.5f));
        }
    } else if (n == 3) {
        for(int i=-2;i<=2;++i) {
            const float h = 9.f-std::abs(i)*3.f;
            line(4.f*i,-h,4.f*i,h);
        }
    } else {
        dl->AddRect(p(-8,-9), p(8,9), col, S(2), 0, S(1.5f));
        line(-4,-4,4,-4); line(-4,0,4,0); line(-4,4,1,4);
    }
}

void DrawSidebar(AppState& app, bool compact) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(17, 24, 37, 255));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(10), S(16)));
    ImGui::BeginChild("Sidebar", ImVec2(S(compact ? 62.f : 202.f), 0), ImGuiChildFlags_AlwaysUseWindowPadding, kFixedPanel);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    auto* dl = ImGui::GetWindowDrawList();
    const auto origin = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    auto p = [&](float x, float y) { return ImVec2(origin.x + S(x), origin.y + S(y)); };
    // A gamepad silhouette with separate grip and button details.
    const ImU32 white = IM_COL32(222, 236, 255, 255);
    const ImU32 blue = IM_COL32(45, 110, 232, 255);
    dl->AddRectFilled(p(0,2),p(42,44),blue,S(12));
    dl->AddRectFilled(p(8,14),p(34,29),white,S(7));
    for (int k=0;k<=1;++k) {
        dl->AddLine(p(k?29.f:13.f,21),p(k?33.f:9.f,31),white,S(7));
    }
    dl->AddLine(p(11,21),p(17,21),blue,S(2));
    dl->AddLine(p(14,18),p(14,24),blue,S(2));
    dl->AddCircleFilled(p(26,22),S(1.6f),blue);
    dl->AddCircleFilled(p(29,19),S(1.6f),blue);
    if (!compact) {
        ImGui::SetCursorScreenPos(p(54,0));
        ImGui::PushFont(g_fontTitle);
        ImGui::TextUnformatted("DualSense");
        ImGui::PopFont();
        ImGui::SetCursorScreenPos(p(54,28));
        ImGui::TextDisabled("生化奇兵：无限");
    }
    ImGui::SetCursorScreenPos(p(0,66));
    ImGui::Separator();
    ImGui::Spacing();
    for (int i=0;i<5;++i) {
        const bool selected = app.page == i;
        const auto pos = ImGui::GetCursorScreenPos();
        const float h = S(compact ? 42.f : 46.f);
        ImGui::PushID(i);
        ImGui::PushStyleColor(ImGuiCol_Button, selected ? IM_COL32(29, 54, 92, 255) : 0);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(33, 52, 77, 255));
        if (ImGui::Button("##nav", ImVec2(w, h))) app.page = i;
        if (compact && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", kPages[i]);
        ImGui::PopStyleColor(2);
        const ImU32 color = selected ? IM_COL32(128, 193, 255, 255) : IM_COL32(168, 186, 211, 255);
        NavIcon(dl, {pos.x + (compact ? w*.5f : S(22)), pos.y+h*.5f}, i, color);
        if (!compact) {
            dl->AddText({pos.x+S(44),pos.y+(h-ImGui::GetFontSize())*.5f}, color, kPages[i]);
            if (i == 2 && app.Dirty()) dl->AddCircleFilled({pos.x+w-S(14),pos.y+h*.5f},S(3),IM_COL32(255,191,93,255));
        }
        ImGui::PopID();
    }
    if (ImGui::GetContentRegionAvail().y > S(108) && !compact) {
        ImGui::SetCursorPosY(ImGui::GetWindowHeight() - S(107));
        ImGui::Separator();
        const bool live = app.controller.HasLiveTelemetry();
        const bool linked = live ? app.controller.Telemetry().controllerConnected != 0
                                 : app.controller.OfflineCapabilities().controllerConnected;
        ImGui::TextColored(linked ? ImVec4(.37f,.86f,.71f,1) : ImVec4(.65f,.7f,.81f,1),
                           "%s", linked ? "手柄已连接" : app.controller.IsYieldedToGame() ? "等待设备数据" : "等待手柄连接");
        ImGui::TextDisabled("%s", app.gamePid ? "游戏运行中" : "游戏未运行");
        ImGui::TextDisabled("V" BSI_VERSION "   /   Win32");
    }
    ImGui::EndChild();
}

void DrawPageTitle(AppState& app) {
    const auto start = ImGui::GetCursorPos();
    const float w = ImGui::GetContentRegionAvail().x;
    const bool compact = w < S(680);
    ImGui::PushFont(g_fontTitle);
    ImGui::TextUnformatted(kPages[app.page]);
    ImGui::PopFont();
    if (!compact) ImGui::TextDisabled("%s", kPageNotes[app.page]);
    ImGui::SetCursorPos(ImVec2(start.x + w - S(compact ? 231.f : 304.f), start.y + S(compact ? 0.f : 4.f)));
    const auto& d = app.deployStatus;
    const bool occupied = app.controller.IsYieldedToGame() || app.gamePid != 0;
    ImGui::BeginDisabled(occupied);
    if (ImGui::Button(compact ? "复位手柄" : "紧急复位手柄", ImVec2(S(compact ? 104.f : 134.f), S(38)))) {
        const bool ok = app.controller.EmergencyReset();
        app.SetToast(ok ? "已停止试机输出。" : "手柄未确认复位，请检查连接。", !ok);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(app.task.valid() || occupied || app.Dirty() || !d.CanLaunch() ||
                         (!d.IsFullyInstalled() && !d.buildArtifactsReady));
    if (AccentButton(compact ? "启动游戏" : "启动游戏 (Steam)", compact ? 116.f : 158.f, 38)) {
        app.controller.ResetAndYieldForGame();
        app.RunAsyncTask("启动游戏", [g=app.gameBinDir,dExe=app.dsxExePath,p=app.projectRoot,startDsx=app.autoStartDsxOnLaunch] {
            return bsi_gui::LaunchGameViaSteam(g, dExe, p, startDsx);
        }, TaskKind::Launch);
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        if (app.Dirty()) ImGui::SetTooltip("启动前，请先在参数调优中保存或放弃修改。");
        else if (!d.gameDirValid) ImGui::SetTooltip("请先选择游戏 Win32 目录。");
        else if (!d.IsFullyInstalled()) ImGui::SetTooltip("启动前将先安装缺失的组件并保留配置。");
    }
    ImGui::SetCursorPosY(start.y + S(compact ? 50.f : 66.f));
    ImGui::Separator();
    ImGui::Spacing();
}


void DrawLaunchAndDeployTab(AppState& app, HWND hwnd) {
    const auto& d = app.deployStatus;
    const bool busy = app.task.valid();
    const bool gameRunning = app.gamePid != 0;
    const bool paired = ImGui::GetContentRegionAvail().x >= S(845);
    const bool live = app.controller.HasLiveTelemetry();
    const auto& td = app.controller.Telemetry();
    const auto caps = app.controller.OfflineCapabilities();
    const bool connected = live ? td.controllerConnected != 0 : caps.controllerConnected;
    const bool audio = live ? td.usesDirectAudioHaptics != 0 : app.controller.OfflineAudioActive();
    const bool waiting = app.controller.IsYieldedToGame() && !live;
    const bool unassigned = live && td.padSource == 2 && !td.inputAssigned;
    if (ImGui::BeginTable("AtAGlance",3,ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableNextRow();
        auto metric = [&](int i, const char* name, const char* value, const char* detail, bool ok) {
            ImGui::TableSetColumnIndex(i);
            BeginPanel(name);
            ImGui::TextDisabled("%s", name);
            PushBold();
            ImGui::TextColored(ok ? ImVec4(.35f,.85f,.69f,1) : ImVec4(.63f,.77f,.97f,1), "%s",value);
            PopBold();
            ImGui::TextWrapped("%s",detail);
            ImGui::EndChild();
        };
        metric(0, "游戏版本", !d.gameDirValid ? "待选择" : d.gameBuildMatched ? "版本匹配" : "未匹配",
               d.gameBuildMatched ? "Steam 26635214" : "检查游戏目录", d.gameBuildMatched);
        metric(1, "手柄连接", waiting ? "等待数据" : connected ?
               bsi_gui::ConnectionKindLabel(live ? static_cast<bsi_ds::ConnectionKind>(td.connectionKind) : caps.connection) : "未连接",
               waiting ? "设备已释放" : !connected ? "等待 DualSense" : live ? td.backendName : caps.backendName.c_str(), connected);
        metric(2, "握把触觉", unassigned ? "未接管" : waiting ? "等待数据" : !app.cfg.enableHaptics ? "关闭" :
               audio ? "四声道就绪" : connected ? "兼容震动" : "待机",
               unassigned ? "核对 0 号输入" : audio ? "48 kHz" : "查看设备诊断", audio && !unassigned);
        ImGui::EndTable();
    }
    BeginPanel("Manage");
    DrawSectionTitle("插件管理");
    if (d.deploymentLocked) ImGui::TextWrapped("目录正在使用中，请等待写入完成。");
    else if (d.deploymentPending) ImGui::TextWrapped("上次部署中断，请重新安装或卸载以恢复原状态。");
    else if (d.unknownProxy) ImGui::TextWrapped("当前 XInput 代理来源未知，请确认后再安装。");
    else if (!d.gameDirValid) ImGui::TextWrapped("请选择含 BioShockInfinite.exe 的游戏目录。");
    else if (!d.gameBuildMatched) ImGui::TextWrapped("未能确认游戏版本，插件会保留原版反馈。");
    else if (!d.IsFullyInstalled()) ImGui::TextWrapped("组件尚未安装齐全，请关闭游戏后安装。");
    else ImGui::TextWrapped("当前版本  %s    /    %s    /    %s",
        d.installedVersion.empty() || d.installedVersion == "legacy" ? "旧版" : d.installedVersion.c_str(),
        app.cfg.enabled ? "已启用" : "已停用", d.previousVersion.empty() ? "暂无回滚备份" : "可在设备诊断中回滚");
    ImGui::Spacing();
    const float buttonW = (ImGui::GetContentRegionAvail().x - 3 * ImGui::GetStyle().ItemSpacing.x) / 4;
    const bool blockDeployment = busy || gameRunning || app.controller.IsYieldedToGame() ||
        (app.Dirty() && !d.deploymentPending) || !d.gameDirValid || d.deploymentLocked;
    ImGui::BeginDisabled(blockDeployment || !d.buildArtifactsReady);
    if (ImGui::Button(d.IsFullyInstalled() ? "安装 / 更新部署" : "安装到游戏目录", ImVec2(buttonW,S(36)))) {
        const auto gDir = app.gameBinDir;
        const auto pRoot = app.projectRoot;
        const bool preserve = app.preserveConfigOnUpdate;
        app.RefreshEnvironment();
        const bool allowTakeover = d.unknownProxy || d.deploymentPending;
        const bool confirm = allowTakeover || !preserve;
        if (confirm) app.controller.SuspendOutput();
        if (!confirm || MessageBoxW(hwnd, !preserve ?
            L"你已关闭保留配置，当前 INI 将被模板覆盖。若存在其他 XInput 代理，将先备份再替换。\n是否继续？" :
            L"脚本将先恢复未完成的部署。若存在其他 XInput 代理，将先备份再替换，遇到冲突则停止。\n是否继续？",
            L"确认安装", MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) == IDYES) {
            app.RunAsyncTask("部署 Mod", [gDir,pRoot,preserve,allowTakeover] {
                return bsi_gui::InstallOrUpdateMod(gDir,pRoot,preserve,allowTakeover);
            }, TaskKind::Deploy);
        }
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(busy || app.activeConfigPath.empty() || !d.IsFullyInstalled() || app.Dirty());
    if (ImGui::Button(app.cfg.enabled ? "停用 Mod" : "启用 Mod", ImVec2(buttonW,S(36)))) {
        app.cfg.enabled = !app.cfg.enabled;
        if (!app.SaveCurrentConfig()) app.cfg.enabled = !app.cfg.enabled;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(busy || app.dsxPid != 0);
    if (ImGui::Button(app.dsxPid ? "DSX 运行中" : "启动 DSX", ImVec2(buttonW,S(36)))) {
        app.RunAsyncTask("启动 DSX", [exe=app.dsxExePath] { return bsi_gui::LaunchDsxIfNeeded(exe); });
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(blockDeployment);
    ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255,164,155,255));
    if (ImGui::Button("安全卸载 Mod", ImVec2(-1,S(36)))) app.openUninstallConfirm = true;
    ImGui::PopStyleColor();
    ImGui::EndDisabled();
    ImGui::Spacing();
    ImGui::Checkbox("更新时保留现有调优配置", &app.preserveConfigOnUpdate);
    ImGui::SameLine(0,S(22));
    ImGui::Checkbox("启动前自动后台拉起 DSX", &app.autoStartDsxOnLaunch);
    ImGui::EndChild();
    if (ImGui::BeginTable("PathsAndFiles",paired ? 2 : 1, ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        BeginPanel("Paths");
        DrawSectionTitle("游戏与 DSX 路径");
        ImGui::TextDisabled(app.Dirty() ? "切换目录前请保存或重新读取配置。" :
                                         "游戏目录 · Binaries\\Win32");
        ImGui::BeginDisabled(busy || app.Dirty() || app.controller.IsYieldedToGame());
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputText("##GameDir", app.gameDirBuf, sizeof(app.gameDirBuf))) {
            app.SetGameDirectory(bsi_gui::Utf8ToWide(app.gameDirBuf));
        }
        if (ImGui::Button("浏览目录##Game", ImVec2(S(102.0f), 0))) {
            app.controller.SuspendOutput();
            const auto picked = bsi_gui::BrowseForFolder(hwnd, L"选择 BioShock Infinite\\Binaries\\Win32 目录", app.gameBinDir);
            if (!picked.empty()) {
                app.SetGameDirectory(picked);
                app.SyncPathBuffers();
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("自动探测路径", ImVec2(S(112.0f), 0))) {
            app.SetGameDirectory(bsi_gui::DetectGameBinDir());
            app.dsxExePath = bsi_gui::DetectDsxExePath();
            app.SyncPathBuffers();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("打开游戏目录", ImVec2(S(112.0f), 0))) {
            bsi_gui::OpenPathInExplorer(app.gameBinDir);
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        ImGui::TextDisabled("DSX 程序 · 直连时可留空");
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputText("##DsxExe", app.dsxPathBuf, sizeof(app.dsxPathBuf))) {
            app.dsxExePath = bsi_gui::Utf8ToWide(app.dsxPathBuf);
        }

        if (ImGui::Button("刷新检测")) app.RefreshEnvironment();
        ImGui::SameLine();
        if (ImGui::Button("打开项目目录")) bsi_gui::OpenPathInExplorer(app.projectRoot);
        ImGui::EndChild();
        NextColumn(paired);
        BeginPanel("Components");
        DrawSectionTitle("安装文件");
        auto row = [](const char* title, const char* result, bool active) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(title);
            ImGui::TableSetColumnIndex(1);
            ImGui::TextColored(active ? ImVec4(.4f,.83f,.72f,1) : ImVec4(.63f,.7f,.8f,1), "%s",result);
        };
        if (ImGui::BeginTable("Files", 2, ImGuiTableFlags_RowBg)) {
            ImGui::TableSetupColumn("File",ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("State",ImGuiTableColumnFlags_WidthFixed,S(90));
            row("xinput1_3.dll",d.unknownProxy ? "待确认" : d.modProxyInstalled ? "已识别" : "未安装", d.modProxyInstalled);
            row("BSIDualSense.dll",d.modCoreInstalled ? (d.deployedOutOfDate ? "版本不同" : "已安装") : "未安装",
                d.modCoreInstalled && !d.deployedOutOfDate);
            row("BSIDualSenseWatchdog.exe",d.modWatchdogInstalled ? "已安装" : "未安装", d.modWatchdogInstalled);
            row("bsi_dualsense.ini",d.modConfigInstalled ? "已保存" : "无配置", d.modConfigInstalled);
            row("dinput8.dll",d.hasDinput8Mod ? "保留原件" : "未检测到",false);
            ImGui::EndTable();
        }
        ImGui::Spacing();
        if (ImGui::Button("检查安装与设备  >", ImVec2(-1,S(32)))) app.page = 1;
        ImGui::EndChild();
        ImGui::EndTable();
    }
    if (busy || app.hasActionResult) {
        BeginPanel("ActionRecord");
        if (busy) ImGui::TextWrapped("正在执行 %s …", app.taskName.c_str());
        else {
            ImGui::TextWrapped("%s", app.lastAction.summary.c_str());
            if (!app.lastAction.detailLog.empty() && ImGui::CollapsingHeader("操作详情"))
                ImGui::TextWrapped("%s",app.lastAction.detailLog.c_str());
        }
        ImGui::EndChild();
    }
    // Uninstall confirmation modal
    if (app.openUninstallConfirm) {
        ImGui::OpenPopup("确认安全卸载 Mod");
        app.openUninstallConfirm = false;
    }
    if (ImGui::BeginPopupModal("确认安全卸载 Mod", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("将停止控制中心的试机输出，由卸载脚本核验并移除以下文件。");
        ImGui::BulletText("xinput1_3.dll（仅恢复安装记录中校验通过的备份）");
        ImGui::BulletText("BSIDualSense.dll");
        ImGui::BulletText("BSIDualSenseWatchdog.exe");
        ImGui::BulletText("bsi_dualsense.ini");
        ImGui::BulletText("本项目安装记录和上一版回滚备份（如有）");
        ImGui::Spacing();
        ImGui::TextDisabled("无安装记录的 .bak 文件将留在原处，记录与备份不符时停止卸载。");
        ImGui::TextDisabled("绝不会修改 BioShockInfinite.exe、存档或 dinput8.dll。");
        ImGui::Separator();
        if (ImGui::Button("确认卸载", ImVec2(S(120.0f), 0))) {
            app.controller.SuspendOutput();
            const auto gDir = app.gameBinDir;
            const auto pRoot = app.projectRoot;
            app.RunAsyncTask("安全卸载 Mod", [gDir, pRoot]() {
                return bsi_gui::UninstallMod(gDir, pRoot);
            }, TaskKind::Deploy);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("取消", ImVec2(S(100.0f), 0))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

bool DrawHidChoice(AppState& app) {
    auto& requested = app.cfg.preferredDevice;
    const auto suffix = [](const std::string& key) {
        const size_t end = !key.empty() && key.back() == '}' ? key.size() - 1 : key.size();
        return end >= 6 ? key.substr(end - 6, 6) : std::string("未知");
    };
    const auto preview = requested.empty() ? std::string("自动选择唯一设备") : "指定设备 · " + suffix(requested);
    if (!ImGui::BeginCombo("HID 直连手柄", preview.c_str())) return false;
    if (ImGui::IsWindowAppearing() && !app.scan.valid()) {
        app.scan = std::async(std::launch::async, bsi_ds::EnumerateDualSenseDevices);
    }
    bool changed = false;
    if (ImGui::Selectable("自动选择唯一设备", requested.empty())) {
        requested.clear();
        changed = true;
    }
    if (app.scan.valid() && app.scan.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
        try { app.pads = app.scan.get(); }
        catch (const std::exception&) { app.pads.clear(); app.SetToast("设备列表读取失败。", true); }
    }
    if (app.scan.valid()) ImGui::TextDisabled("读取设备列表中…");
    else if (app.pads.empty()) ImGui::TextDisabled("没有可见的 DualSense");
    else for (size_t i = 0; i < app.pads.size(); ++i) {
        const auto& pad = app.pads[i];
        const auto sameMac = std::count_if(app.pads.begin(), app.pads.end(),
            [&](const auto& other) { return pad.mac == other.mac; });
        const auto id = !pad.mac.empty() && sameMac == 1
                      ? pad.mac : bsi_gui::WideToUtf8(pad.containerId);
        const bool usable = !id.empty() &&
            !bsi_ds::SelectDualSense(app.pads, bsi_ds::ParseDevicePreference(id)).hidPath.empty();
        const std::string text = std::string(pad.productId == 0x0DF2 ? "Edge" : "DualSense") +
                                 (pad.virtualHid ? " · 虚拟" : pad.bluetooth ? " · 蓝牙" : " · USB") +
                                 (usable ? " · " + suffix(id) : " · 无唯一标识");
        ImGui::PushID(static_cast<int>(i));
        ImGui::BeginDisabled(!usable);
        if (ImGui::Selectable(text.c_str(), requested == id)) {
            requested = id;
            changed = true;
        }
        ImGui::EndDisabled();
        ImGui::PopID();
    }
    ImGui::EndCombo();
    return changed;
}


void DrawEnvironmentSettings(AppState& app, bool paired, bool& changed) {
    static constexpr const char* actions[] = {
        "完成交互", "打开容器", "拿取物品", "钱币入账", "恢复生命", "补充盐", "补充弹药",
        "换枪", "切换异能", "开镜", "收镜", "起跳", "蹲下", "站起", "天轨换轨", "天轨反向", "护盾回满"
    };
    static_assert(std::size(actions) == static_cast<size_t>(bsi_ds::InteractionKind::Count));
    auto& cfg = app.cfg;
    const bool live = app.controller.HasLiveTelemetry();
    const auto& td = app.controller.Telemetry();
    const bool ready = live ? td.usesDirectAudioHaptics != 0 : app.controller.OfflineAudioActive();
    const bool canPreview = !app.task.valid() && !app.controller.IsYieldedToGame() &&
                            !app.gamePid && cfg.enabled && cfg.enableHaptics && ready;
    auto control = [&](const char* label, const char* description, bool& enabled, int& gain, int lo=0) {
        ImGui::PushID(label);
        changed |= ImGui::Checkbox(label, &enabled);
        ImGui::TextWrapped("%s", description);
        ImGui::BeginDisabled(!enabled);
        ImGui::SetNextItemWidth(-1.f);
        changed |= ImGui::SliderInt("##gain",&gain,lo,100,"强度  %d%%");
        ImGui::EndDisabled();
        ImGui::PopID();
    };

    if (ImGui::BeginTable("Layers",paired ? 2 : 1, ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        BeginPanel("Interactions");
        DrawSectionTitle("操作与移动");
        control("菜单轻触", "核对选中项、数值或页面变化。无法确认时保持安静。",
                cfg.enableMenuHaptics, cfg.menuHapticsGain);
        ImGui::Separator();
        control("行走脚步", "仅跟随玩家实际落脚通知，走轻跑重。没有通知时不补步。",
                cfg.enableFootsteps,cfg.footstepGain);
        ImGui::Separator();
        control("探索与交互", "操作机关、拾取补给、切换装备、移动和回盾。连续拾取合并提示。",
                cfg.enableInteractions, cfg.interactionGain);
        ImGui::EndChild();

        NextColumn(paired);
        BeginPanel("Ambience");
        DrawSectionTitle("环境与声音");
        control("原生震动转触觉", "四声道下平滑跟随原版左右震动，减少持续震动的敲击感。",
                cfg.translateAmbientRumble, cfg.ambientHapticsGain);
        ImGui::Separator();
        control("场景事件（试验）", "风雨、天轨、机械、撞击和战斗结果。开启后重启游戏，需四声道。",
                cfg.enableSceneHaptics, cfg.sceneHapticsGain);
        ImGui::Separator();
        control("雨滴触感", cfg.enableSceneHaptics ? "跟随玩家或镜头雨效。声音分析可选，部分场景可能没有信号。" :
                "灯塔开场按关卡和剧情估算雨感，无需开启声音分析。",
                cfg.enableRainHaptics, cfg.rainHapticsGain);
        ImGui::Separator();
        control("游戏声音转触觉", "分析游戏混音中的冲击和雨声，可能误判对白或音乐。",
                cfg.enableAudioHapticsSupplement, cfg.audioHapticsGain, 1);
        if (cfg.enableAudioHapticsSupplement)
            ImGui::TextWrapped("四声道模式不使用麦克风，不保存声音。保存后在游戏中生效。");
        if (cfg.enableAudioHapticsSupplement && cfg.transportMode != bsi_ds::TransportMode::Auto &&
            cfg.transportMode != bsi_ds::TransportMode::DirectHid) {
            ImGui::TextWrapped("仅选 DSX 管道或 UDP 且无四声道时，使用 DSX 自身的低频补充。");
        }
        ImGui::EndChild();
        ImGui::EndTable();
    }
    BeginPanel("PreviewLayers");
    DrawSectionTitle(live ? "本局触觉记录" : "单次试机 · 点击即发送");
    if (live) {
        ImGui::TextWrapped("菜单  %u     脚步  %u     原生强度更新  %u     游戏声音  %s",
                           td.menuPulses,td.footstepPulses,td.ambientUpdates,
                           !td.gameAudioRequested ? "未开启" : td.gameAudioAvailable ? "分析中" : "等待可用音频");
        ImGui::TextDisabled("雨感  %u%%     低频  %u%%",static_cast<unsigned>(td.rainLevel),static_cast<unsigned>(td.bassLevel));
        ImGui::TextWrapped("交互  %u     最近一次  %s", static_cast<unsigned>(td.interactionPulses),
            td.lastInteraction && td.lastInteraction <= std::size(actions) ? actions[td.lastInteraction-1] : "暂无");
    } else {
        ImGui::BeginDisabled(!canPreview);
        const float available = ImGui::GetContentRegionAvail().x;
        const bool singleLine = available >= S(825);
        const float columns = singleLine ? 9.f : 5.f;
        const float w = (available - (columns - 1)*ImGui::GetStyle().ItemSpacing.x) / columns;
        auto pulse = [&](const char* name, bsi_ds::GameEventType type, bool enabled,
                         int side = 0, float strength = .8f) {
            ImGui::BeginDisabled(!enabled);
            if (ImGui::Button(name,ImVec2(w,S(32)))) app.controller.QueueTestEvent(type, strength, .45f, side);
            ImGui::EndDisabled();
        };
        using enum bsi_ds::GameEventType;
        pulse("切换", MenuNavigate, cfg.enableMenuHaptics && cfg.menuHapticsGain);
        ImGui::SameLine();
        pulse("确认", MenuConfirm, cfg.enableMenuHaptics && cfg.menuHapticsGain);
        ImGui::SameLine();
        pulse("走路 · 左", Footstep, cfg.enableFootsteps && cfg.footstepGain, 0,
              bsi_ds::FootstepAtSpeed(240).strength);
        ImGui::SameLine();
        pulse("跑步 · 右", Footstep, cfg.enableFootsteps && cfg.footstepGain, 1,
              bsi_ds::FootstepAtSpeed(600).strength);
        ImGui::SameLine();
        pulse("环境冲击", VanillaRumbleAmbient, cfg.translateAmbientRumble && cfg.ambientHapticsGain);
        static int previewAction = 0;
        ImGui::EndDisabled();
        if (singleLine) ImGui::SameLine();
        ImGui::SetNextItemWidth(2*w + ImGui::GetStyle().ItemSpacing.x);
        ImGui::Combo("##InteractionPreview", &previewAction, actions, IM_ARRAYSIZE(actions));
        ImGui::SameLine();
        pulse("试交互", Interaction, canPreview && cfg.enableInteractions && cfg.interactionGain, previewAction);
        ImGui::SameLine();
        pulse("返回", MenuBack, canPreview && cfg.enableMenuHaptics && cfg.menuHapticsGain);
        if (!canPreview) ImGui::TextWrapped("试机需要关闭游戏、启用握把触觉并连接可用的四声道端点。");
    }
    ImGui::EndChild();
}

void DrawConfigTab(AppState& app) {
    if (app.deployStatus.deploymentPending || app.deployStatus.deploymentLocked) {
        ImGui::TextColored(ImVec4(1, 0.6f, 0.3f, 1), "部署尚未结束，已暂停调参和保存。请先检查「启动与部署」。");
        return;
    }
    bool changed = false;

    const int activePreset = bsi_ds::DetectFeelPreset(app.cfg);

    const bool paired = ImGui::GetContentRegionAvail().x >= S(865);
    const char* sections[] = {"常用设置", "触觉与环境", "高级设置"};
    for (int i=0;i<3;++i) {
        if (i) ImGui::SameLine();
        if (Segment(sections[i], app.tuningSection == i, 112)) {
            app.tuningSection = i;
            ImGui::SetScrollY(0);
        }
    }
    ImGui::SameLine(0, S(18));
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", app.activeConfigPath.empty() ? "配置读取失败，请重新读取" :
        app.deployStatus.gameDirValid ? "保存到游戏目录" : app.deployStatus.portablePackage ? "只读模板，请先选择游戏目录" : "当前为项目模板");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", bsi_gui::WideToUtf8(app.activeConfigPath).c_str());
    ImGui::Spacing();
    if (app.tuningSection == 1) {
        DrawEnvironmentSettings(app,paired,changed);
    } else if (app.tuningSection == 0) {
        BeginPanel("PresetStrip");
        DrawSectionTitle("手感预设");
        if (ImGui::BeginTable("PresetGrid", paired ? 4 : 2, ImGuiTableFlags_SizingStretchSame)) {
            ImGui::TableNextRow();

            auto presetCard = [&](int idx, const char* name) {
                auto preset = app.cfg;
                bsi_ds::ApplyFeelPreset(preset, idx);
                char desc[80] = "按下方滑块自由微调";
                if (idx < 3) {
                    std::snprintf(desc, sizeof(desc), "%.2f · 上限 %d · 脚步 %d%%",
                                  preset.masterIntensity, preset.maxTriggerForce, preset.footstepGain);
                }
                if (!paired && idx == 2) ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(paired ? idx : idx % 2);
                const bool isSel = (activePreset == idx);
                ImGui::PushStyleColor(ImGuiCol_Button, isSel ? ImVec4(0.13f, 0.42f, 0.78f, 1.0f) : ImVec4(0.13f, 0.17f, 0.24f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, isSel ? ImVec4(0.18f, 0.50f, 0.90f, 1.0f) : ImVec4(0.18f, 0.24f, 0.34f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_Border, isSel ? ImVec4(0.36f, 0.78f, 1.0f, 1.0f) : ImVec4(0.22f, 0.28f, 0.38f, 0.9f));
                char label[128];
                std::snprintf(label, sizeof(label), "%s%s\n%s", name, isSel ? " [当前]" : "", desc);
                if (ImGui::Button(label, ImVec2(-1.0f, S(54.0f)))) {
                    if (idx < 3) {
                        app.cfg = preset;
                        changed = true;
                    } else {
                        app.SetToast("当前可直接在下方或「触觉与环境」中微调各项强度。", false);
                    }
                }
                ImGui::PopStyleColor(3);
            };

            presetCard(0, "轻柔舒适");
            presetCard(1, "原生沉浸 (推荐)");
            presetCard(2, "强烈冲击");
            presetCard(3, "自定义");
            ImGui::EndTable();
        }
        ImGui::EndChild();

        ImGui::Spacing();

        // 2. Core Controls (Equal 50/50 split: Intensity Sliders | Feature & Lightbar Switches)
        if (ImGui::BeginTable("CoreTuningTbl", paired ? 2 : 1, ImGuiTableFlags_SizingStretchSame)) {
            ImGui::TableNextRow();

            ImGui::TableSetColumnIndex(0);
            BeginPanel("IntensityCard");
            DrawSectionTitle("强度与阻力");
            ImGui::PushItemWidth(-S(195.0f));
            changed |= ImGui::SliderFloat("全局总强度", &app.cfg.masterIntensity, 0.0f, 1.50f, "%.2f");
            changed |= ImGui::SliderFloat("枪械右扳机 (R2)", &app.cfg.weaponTriggerIntensity, 0.0f, 1.50f, "%.2f");
            changed |= ImGui::SliderFloat("异能左扳机 (L2)", &app.cfg.vigorTriggerIntensity, 0.0f, 1.50f, "%.2f");
            changed |= ImGui::SliderFloat("高清触觉 / 震动", &app.cfg.hapticsIntensity, 0.0f, 1.50f, "%.2f");
            changed |= ImGui::SliderInt("最大阻力上限 (防疲劳)", &app.cfg.maxTriggerForce, 1, 8, "%d / 8");
            ImGui::PopItemWidth();
            ImGui::Spacing();
            ImGui::TextDisabled("在「实时调试与遥测」中可预览扳机阻力。");
            ImGui::EndChild();

            NextColumn(paired);
            BeginPanel("FeaturesCard");
            DrawSectionTitle("常用开关与灯条");
            changed |= ImGui::Checkbox("启用枪械自适应扳机 (R2)", &app.cfg.enableWeaponTriggers);
            changed |= ImGui::Checkbox("启用异能自适应扳机 (L2)", &app.cfg.enableVigorTriggers);
            changed |= ImGui::Checkbox("握把震动与四声道触觉", &app.cfg.enableHaptics);
            changed |= ImGui::Checkbox("PlayStation 按键图标", &app.cfg.enablePsButtonIcons);
            changed |= ImGui::Checkbox("动态灯条", &app.cfg.enableLightbar);
            ImGui::BeginDisabled(!app.cfg.enableLightbar);
            ImGui::PushItemWidth(-S(155.0f));
            changed |= ImGui::SliderInt("灯条亮度", &app.cfg.lightbarBrightness, 0, 255, "%d / 255");
            ImGui::PopItemWidth();
            ImGui::EndDisabled();
            ImGui::EndChild();

            ImGui::EndTable();
        }

    } else {
        if (ImGui::BeginTable("AdvTuningTbl", paired ? 2 : 1, ImGuiTableFlags_SizingStretchSame)) {
            ImGui::TableNextRow();

            ImGui::TableSetColumnIndex(0);
            BeginPanel("AdvHapticsCard");
            DrawSectionTitle("触觉与输入桥接", ImVec4(0.86f, 0.72f, 0.42f, 1.0f));
            ImGui::PushItemWidth(-S(155.0f));
            {
                const char* usbModes[] = { "off — 关闭内置音圈混音器", "auto — USB/DSX+ 四声道混音 (推荐)", "force — 当前与 auto 相同" };
                int idx = static_cast<int>(app.cfg.usbAudioHaptics);
                if (ImGui::Combo("4声道线性音圈", &idx, usbModes, 3)) {
                    app.cfg.usbAudioHaptics = static_cast<bsi_ds::UsbAudioHapticsMode>(idx);
                    changed = true;
                }
            }
            {
                const char* hapModes[] = { "auto — 优先HD / 蓝牙降级马达 (推荐)", "hd_preset — 优先 DSX Type 10", "rumble — 仅左右非对称马达" };
                int idx = static_cast<int>(app.cfg.hapticsMode);
                if (ImGui::Combo("蓝牙/DSX 触觉", &idx, hapModes, 3)) {
                    app.cfg.hapticsMode = static_cast<bsi_ds::HapticsMode>(idx);
                    changed = true;
                }
            }
            changed |= ImGui::SliderInt("摇杆额外死区", &app.cfg.stickDeadzone, 0, 12000, "%d (0=原生)");
            ImGui::PopItemWidth();
            changed |= ImGui::Checkbox("DualSense -> XInput 输入桥接", &app.cfg.enableDualSenseXInputBridge);
            changed |= ImGui::Checkbox("按下触摸板同时映射为 Back 键", &app.cfg.touchpadClickAsBack);
            changed |= ImGui::Checkbox("触摸板左右半区分别映射 Back / Start", &app.cfg.touchpadSplitClick);
            changed |= ImGui::Checkbox("启用手柄扬声器微音效 (USB, 耳机用户默认关)", &app.cfg.enableControllerSpeaker);
            if (app.cfg.enableControllerSpeaker) {
                ImGui::PushItemWidth(-S(155.0f));
                changed |= ImGui::SliderInt("扬声器微音效音量", &app.cfg.controllerSpeakerGain, 0, 100, "%d%%");
                ImGui::PopItemWidth();
            }
            changed |= ImGui::Checkbox("抑制重复的 XInput 震动", &app.cfg.suppressVanillaRumble);
            changed |= ImGui::Checkbox("启用 Player LED 护盾/血量 5 级指示灯", &app.cfg.enablePlayerLed);
            ImGui::BeginDisabled(!app.deployStatus.gameDirValid);
            changed |= ImGui::Checkbox("0 号 XInput 确认为所选 DualSense", &app.cfg.nativeSlotIsDualSense);
            ImGui::EndDisabled();
            ImGui::TextWrapped("仅在 Steam 输入或 DSX 将这只手柄模拟为 Xbox 0 号时勾选。使用输入桥时无需勾选。");
            ImGui::EndChild();

            NextColumn(paired);
            BeginPanel("AdvTransportCard");
            DrawSectionTitle("通信与启动选项", ImVec4(0.86f, 0.72f, 0.42f, 1.0f));
            ImGui::PushItemWidth(-S(155.0f));
            {
                const char* trModes[] = { "auto — 自动适配 DSX 透传与 UDP (推荐)", "dsx_udp — 仅 DSX UDP", "dsx_pipe — 优先 DSX 管道", "direct_hid — 直连 HID" };
                int idx = static_cast<int>(app.cfg.transportMode);
                if (ImGui::Combo("通信后端模式", &idx, trModes, 4)) {
                    app.cfg.transportMode = static_cast<bsi_ds::TransportMode>(idx);
                    changed = true;
                }
            }
            changed |= ImGui::SliderInt("DSX 手柄索引", &app.cfg.dsxControllerIndex, -1, 7, "%d (-1=自动)");
            ImGui::BeginDisabled(!app.deployStatus.gameDirValid);
            changed |= DrawHidChoice(app);
            ImGui::EndDisabled();
            ImGui::TextDisabled("直连或回退时生效，设备标识只保存在游戏配置。");
            {
                int port = static_cast<int>(app.cfg.dsxUdpPortOverride);
                if (ImGui::InputInt("DSX UDP 端口", &port)) {
                    app.cfg.dsxUdpPortOverride = static_cast<uint16_t>(std::clamp(port, 0, 65535));
                    changed = true;
                }
            }
            {
                const char* levels[] = { "0 — 关闭", "1 — 仅错误", "2 — 常规 (推荐)", "3 — 详细调试" };
                changed |= ImGui::Combo("运行日志等级", &app.cfg.logLevel, levels, 4);
            }
            ImGui::PopItemWidth();
            changed |= ImGui::Checkbox("DSX 离线时允许 Direct HID 回退", &app.cfg.directHidFallback);
            changed |= ImGui::Checkbox("启用 Mod 总开关", &app.cfg.enabled);
            ImGui::SameLine(0, S(16.0f));
            changed |= ImGui::Checkbox("启用崩溃看门狗", &app.cfg.enableWatchdog);
            changed |= ImGui::Checkbox("近战命中与挥空检测（静态启动挂钩，默认开启）", &app.cfg.enableDetailedMelee);
            ImGui::TextWrapped("启动时静态挂钩，无局内卡顿，精准区分天钩命中与挥空。");
            changed |= ImGui::Checkbox("启用诊断追踪 (材质/受击方向/扳机读数)", &app.cfg.enableDiagnosticTrace);
            ImGui::TextWrapped("写入异步日志文件，不阻塞 180Hz 游戏主线程，方便晚间实机微调。");
            if (app.deployStatus.portablePackage) ImGui::TextDisabled("发行包模板只读，保存目标为游戏目录。");
            else ImGui::Checkbox("保存时同步写入项目模板 config\\", &app.syncConfigToRepoTemplate);
            ImGui::EndChild();

            ImGui::EndTable();
        }
    }

    if (changed) app.controller.UpdateConfig(app.cfg);
}

void DrawSaveBar(AppState& app) {
    ImGui::Separator();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(app.Dirty() ? ImVec4(1,.76f,.38f,1) : ImVec4(.61f,.72f,.85f,1),
                       "%s", app.Dirty() ? "未保存" : app.activeConfigPath.empty() ? "读取失败" : "已同步");
    ImGui::SameLine();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - S(457));
    ImGui::BeginDisabled(app.task.valid() || app.deployStatus.deploymentLocked || app.deployStatus.deploymentPending);
    {
        ImGui::BeginDisabled(!app.configGuard.HasPrevious() || app.task.valid());
        if (ImGui::Button("上次保存前", ImVec2(S(110.0f), S(34.0f)))) {
            app.controller.SuspendOutput();
            if ((!app.Dirty() || MessageBoxW(nullptr, L"用上一次保存前的参数替换当前编辑？磁盘文件将保持不变。",
                                            L"恢复参数", MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) == IDYES)
                && app.configGuard.Previous(app.cfg)) {
                app.controller.UpdateConfig(app.cfg);
                app.SetToast("已恢复上次保存前的参数，点击保存后写入。", false);
            }
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("仅恢复本次会话中上一次保存前的参数。重新读取或切换目录后清空。");
        ImGui::SameLine(0, S(8.0f));
        if (ImGui::Button("恢复默认", ImVec2(S(92.0f), S(34.0f)))) {
            app.cfg = bsi_ds::ModConfig{};
            app.controller.UpdateConfig(app.cfg);
        }
        ImGui::SameLine(0, S(8.0f));
        if (ImGui::Button("重新读取", ImVec2(S(92.0f), S(34.0f)))) {
            app.controller.SuspendOutput();
            if ((!app.Dirty() || MessageBoxW(nullptr, L"放弃未保存的修改并重新读取配置？", L"重新读取",
                                                MB_OKCANCEL | MB_DEFBUTTON2 | MB_ICONQUESTION) == IDOK)
                && app.RefreshConfigFromDisk()) {
                app.SetToast("已重新读取磁盘配置。", false, 2500);
            }
        }
        ImGui::SameLine(0, S(8.0f));
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.11f, 0.48f, 0.88f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.18f, 0.58f, 0.98f, 1.0f));
        PushBold();
        ImGui::BeginDisabled(app.activeConfigPath.empty() || app.task.valid() ||
                             (app.deployStatus.portablePackage && !app.deployStatus.gameDirValid));
        if (ImGui::Button(app.gamePid != 0 ? "保存并热应用" : "保存配置", ImVec2(S(135.0f), S(34.0f)))) {
            app.SaveCurrentConfig();
        }
        ImGui::EndDisabled();
        PopBold();
        ImGui::PopStyleColor(2);

    }
    ImGui::EndDisabled();
}

void DrawRealtimeDebugTab(AppState& app) {
    const bool yielded = app.controller.IsYieldedToGame();
    if (yielded && !app.controller.HasLiveTelemetry()) {
        BeginPanel("WaitingForData");
        if (app.task.valid() && app.taskKind == TaskKind::HardwareTest) {
            DrawSectionTitle("实机通信测试中");
            ImGui::TextWrapped("试机台已释放设备。测试结果将显示在「日志与测试」。");
        } else {
            DrawSectionTitle("等待游戏遥测");
            ImGui::TextWrapped("已暂停试机并释放设备。收到当前游戏进程的有效数据后，将显示扳机曲线和游戏状态。");
            ImGui::TextWrapped("如果已经进入游戏仍无数据，请到「设备诊断」核对版本、安装状态和启用设置。");
        }
        ImGui::EndChild();
        return;
    }
    auto& sb = app.controller.Sandbox();
    const auto lb = app.controller.PreviewLightbar();
    const bool paired = ImGui::GetContentRegionAvail().x >= S(870);

    // 1. Clean Top Mode & Lightbar Banner
    BeginPanel("DebugModeBanner");
    if (ImGui::BeginTable("DbgTopTbl", paired ? 2 : 1, ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableNextRow();

        ImGui::TableSetColumnIndex(0);
        if (yielded) {
            ImGui::AlignTextToFramePadding();
            PushBold();
            ImGui::TextColored(ImVec4(0.35f, 0.84f, 1.0f, 1.0f), "游戏遥测");
            PopBold();
            ImGui::SameLine();
            if (app.gamePid) ImGui::TextDisabled("进程 %u · 只读", app.gamePid);
            else ImGui::TextDisabled("已释放手柄控制权，等待游戏进程。");
        } else if (!app.cfg.enabled) {
            ImGui::TextDisabled("反馈已停用。请先在参数调优中启用 Mod。");
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button, sb.liveOutputActive ? ImVec4(0.12f, 0.54f, 0.30f, 1.0f)
                                                                       : ImVec4(0.14f, 0.42f, 0.78f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, sb.liveOutputActive ? ImVec4(0.16f, 0.66f, 0.36f, 1.0f)
                                                                              : ImVec4(0.20f, 0.52f, 0.90f, 1.0f));
            PushBold();
            if (ImGui::Button(sb.liveOutputActive ? "实时手感下发：已开启（点击停止并复位）"
                                                  : "开启实时手感下发到实体 DualSense",
                              ImVec2(S(330.0f), S(34.0f)))) {
                sb.liveOutputActive = !sb.liveOutputActive;
                if (!sb.liveOutputActive) app.controller.EmergencyReset();
            }
            PopBold();
            ImGui::PopStyleColor(2);
        }

        NextColumn(paired);
        ImGui::AlignTextToFramePadding();
        const float br = static_cast<float>(lb.brightness) / 255.0f;
        const ImVec4 lbCol((lb.r / 255.0f) * br, (lb.g / 255.0f) * br, (lb.b / 255.0f) * br, 1.0f);
        ImGui::ColorButton("##LiveLB", lbCol, ImGuiColorEditFlags_NoTooltip, ImVec2(S(24.0f), S(20.0f)));
        ImGui::SameLine(0, S(8.0f));
        if (yielded && app.controller.HasLiveTelemetry()) {
            const auto& td = app.controller.Telemetry();
            ImGui::Text("热重载 #%u · Hooks %d/%d · 灯条 (%u,%u,%u)",
                        td.configReloadCount, td.hooksInstalled, td.hooksInstalled + td.hooksFailed,
                        static_cast<unsigned>(lb.r), static_cast<unsigned>(lb.g), static_cast<unsigned>(lb.b));
        } else {
            const auto caps = app.controller.OfflineCapabilities();
            ImGui::Text("通道: %s  ·  音圈: %s  ·  灯条 (%u,%u,%u)",
                        caps.backendName.empty() ? "未连" : caps.backendName.c_str(),
                        app.controller.OfflineAudioActive() ? "在线" : "待机",
                        static_cast<unsigned>(lb.r), static_cast<unsigned>(lb.g), static_cast<unsigned>(lb.b));
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();

    // Windows DualSense Audio Volume Warning Banner (critical for headphone users!)
    {
        const uint8_t epVol = (yielded && app.controller.HasLiveTelemetry())
            ? app.controller.Telemetry().audioEndpointVolume
            : app.controller.OfflineAudioVolumePercent();
        const bool epMuted = (yielded && app.controller.HasLiveTelemetry())
            ? (app.controller.Telemetry().audioEndpointMuted != 0)
            : app.controller.OfflineAudioMuted();
        if (epMuted || (epVol <= 100 && epVol < 80)) {
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.32f, 0.16f, 0.06f, 0.92f));
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.95f, 0.56f, 0.18f, 0.95f));
            BeginPanel("AudioVolumeWarn");
            PushBold();
            if (epMuted || epVol == 0) {
                ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.36f, 1.0f),
                    "提示：Windows 中 DualSense 音频端点已静音或音量过低，四声道触觉已暂停。");
            } else {
                ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.42f, 1.0f),
                    "提示：Windows 中 DualSense 音频端点音量仅 %u%%，可能影响握把触感",
                    static_cast<unsigned>(epVol));
            }
            PopBold();
            ImGui::TextWrapped("端点音量会影响握把触感。请先确认耳机连接与播放设备，再从低音量逐步调整。");
            ImGui::EndChild();
            ImGui::PopStyleColor(2);
        }
    }

    ImGui::Spacing();

    // 2. Side-by-side L2 & R2 Trigger Curve Monitors
    if (ImGui::BeginTable("TriggerMonitorsTbl", 2, ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        DrawTriggerCurveCard("LeftTrigCurve", "L2  异能",
                             app.controller.PreviewLeftTrigger(),
                             app.controller.LiveRawL2(),
                             ImVec4(0.30f, 0.78f, 1.0f, 1.0f));
        ImGui::TableSetColumnIndex(1);
        DrawTriggerCurveCard("RightTrigCurve", "R2  武器",
                             app.controller.PreviewRightTrigger(),
                             app.controller.LiveRawR2(),
                             ImVec4(1.0f, 0.58f, 0.26f, 1.0f));
        ImGui::EndTable();
    }

    ImGui::Spacing();

    // 2b. Offline showcase and A/B comparison with the V1.0 baseline.
    if (!yielded) {
        BeginPanel("ShowcasePanel");
        DrawSectionTitle("45 秒手感演示与 A/B 对比");
        const bool running = app.controller.IsShowcaseRunning();
        ImGui::BeginDisabled(!app.cfg.enabled);
        if (running) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.68f, 0.22f, 0.18f, 1.0f));
            if (ImGui::Button("停止演示并复位", ImVec2(S(155.0f), S(32.0f)))) {
                app.controller.StopShowcase();
            }
            ImGui::PopStyleColor();
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.13f, 0.48f, 0.86f, 1.0f));
            if (ImGui::Button("开始 45 秒完整演示", ImVec2(S(165.0f), S(32.0f)))) {
                app.controller.StartShowcase(-1, false);
            }
            ImGui::PopStyleColor();
        }
        ImGui::SameLine(0, S(8.0f));
        if (ImGui::Button("A/B 参数对比  V" BSI_VERSION, ImVec2(S(190.0f), S(32.0f)))) {
            app.controller.StartShowcase(-1, true);
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("前 6 秒模拟 V1.0 参数，后 6 秒使用当前设置。两段都使用新版合成器，遵守当前力度上限。");
        if (ImGui::GetContentRegionAvail().x > S(660)) ImGui::SameLine(0, S(12.0f));
        static int selectedChapter = 0;
        static constexpr const char* kChapterNames[] = {
            "1. 脚步与 5 种材质", "2. 雨滴与环境", "3. 枪械/低弹/换弹",
            "4. 异能蓄力与灯条", "5. 近战与天轨刹车", "6. 360° 受击与混音", "7. 护盾与复位"
        };
        ImGui::SetNextItemWidth(S(180.0f));
        ImGui::Combo("##ShowcaseChapter", &selectedChapter, kChapterNames, IM_ARRAYSIZE(kChapterNames));
        ImGui::SameLine(0, S(6.0f));
        if (ImGui::Button("单章重播", ImVec2(S(88.0f), S(32.0f)))) {
            app.controller.StartShowcase(selectedChapter, false);
        }
        ImGui::EndDisabled();

        if (running || !app.controller.ShowcaseStatusText().empty()) {
            ImGui::Spacing();
            const std::string status = app.controller.ShowcaseStatusText();
            ImGui::ProgressBar(app.controller.ShowcaseProgress(), ImVec2(-1.0f, S(19.0f)), status.c_str());
        } else {
            ImGui::TextDisabled("无需启动游戏：自动串联脚步材质、雨滴、低弹提示、换弹、异能、天轨刹车与 360° 受击。");
        }
        ImGui::EndChild();
        ImGui::Spacing();
    }

    // 3. Bottom Dual-Column Studio (Offline Sandbox vs Live In-Game Telemetry)
    if (ImGui::BeginTable("DebugBottomTbl", paired ? 2 : 1, ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableNextRow();

        if (yielded) {
            const auto& td = app.controller.Telemetry();
            ImGui::TableSetColumnIndex(0);
            BeginPanel("TelemetryLeft");
            DrawSectionTitle("游戏内实时战斗状态");
            if (!app.controller.HasLiveTelemetry()) {
                ImGui::TextDisabled("等待游戏内 BSIDualSense.dll 遥测通道数据...");
            } else {
                const char* phase = !td.modEnabled ? "Mod 已停用"
                                    : td.inLoading ? "载入中"
                                    : td.inCinematic ? "过场动画（扳机已释放）"
                                    : td.paused ? "暂停（已自动复位）"
                                    : td.inputLocked ? "剧情锁定（扳机已释放）"
                                    : td.inMenu ? "菜单（已自动复位）"
                                    : !td.playerAlive ? "阵亡"
                                    : td.inGameplay ? "战斗游玩中" : "待机";
                ImGui::Text("场景阶段：%s", phase);
                ImGui::Separator();
                ImGui::Text("右手武器：%s", bsi_ds::WeaponCategoryName(static_cast<bsi_ds::WeaponCategory>(td.weaponCategory)));
                ImGui::TextDisabled("  Archetype: %s", td.weaponArchetype[0] ? td.weaponArchetype : "-");
                ImGui::Text("  弹药：%d / %d (备弹 %d)  %s%s%s",
                            td.ammoInMag, td.maxMagAmmo, td.spareAmmo,
                            td.weaponReloading ? "[换弹中] " : "",
                            td.weaponFiring ? "[开火中] " : "",
                            td.weaponZoomed ? "[瞄准/开镜]" : "");
                ImGui::Separator();
                ImGui::Text("左手异能：%s", bsi_ds::VigorCategoryName(static_cast<bsi_ds::VigorCategory>(td.vigorCategory)));
                ImGui::Text("  盐值：%d / %d (消耗 %d)  |  %s",
                            td.currentSalts, td.maxSalts, td.vigorSaltCost,
                            td.vigorHolding ? "蓄力中" : (td.vigorHasEnoughSalts ? "可释放" : "盐值不足"));
                ImGui::Separator();
                const float hpNorm = (td.maxHealth > 0.01f) ? std::clamp(td.health / td.maxHealth, 0.0f, 1.0f) : 0.0f;
                char hpBuf[48];
                std::snprintf(hpBuf, sizeof(hpBuf), "生命值 %.0f / %.0f", td.health, td.maxHealth);
                ImGui::ProgressBar(hpNorm, ImVec2(-1, S(18.0f)), hpBuf);
                ImGui::Text("护盾：%s   |   天轨：%s (%.0f UU/s)",
                            !td.hasShield ? "无" : (td.shieldBroken ? "已破碎" : (td.shieldRecharging ? "充能中" : "完整")),
                            td.onSkyline ? "滑行中" : "否", td.horizontalSpeedUu);
            }
            ImGui::EndChild();

            NextColumn(paired);
            BeginPanel("TelemetryRight");
            DrawSectionTitle("Hook 计数与触觉诊断");
            if (app.controller.HasLiveTelemetry()) {
                ImGui::Text("构建校验：%s   |   输入桥接：%s   |   PS 图标：%s",
                            td.buildVerified ? "通过" : "未通过",
                            td.inputBridgeConnected ? "活跃" : "待机",
                            td.psButtonIconsActive ? "已激活" : "未激活");
                ImGui::Text("最近事件  %s", bsi_gui::GameEventLabel(static_cast<bsi_ds::GameEventType>(td.lastEventType)));
                if (td.usesDirectAudioHaptics) {
                    ImGui::TextDisabled("当前使用四声道音圈混音");
                } else if (td.lastHapticIntensity > 0) {
                    ImGui::TextDisabled("上次普通脉冲  %d Hz · 强度 %d", td.lastHapticFreqHz, td.lastHapticIntensity);
                }
                ImGui::Spacing();
                if (ImGui::BeginTable("FeedbackTiming", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
                    ImGui::TableSetupColumn("软件耗时", ImGuiTableColumnFlags_WidthStretch, 1.6f);
                    ImGui::TableSetupColumn("最新");
                    ImGui::TableSetupColumn("P95");
                    ImGui::TableSetupColumn("峰值");
                    ImGui::TableHeadersRow();
                    const auto showTiming = [](const char* name, const bsi_ds::LatencySummary& t, bool micros = false) {
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0);
                        ImGui::TextUnformatted(name);
                        if (ImGui::IsItemHovered()) ImGui::SetTooltip("有效样本 %u / 128", t.count);
                        int col = 1;
                        for (uint32_t value : {t.lastUs, t.p95Us, t.maxUs}) {
                            ImGui::TableSetColumnIndex(col++);
                            if (!t.count) ImGui::TextDisabled("—");
                            else if (micros) ImGui::Text("%u", value);
                            else ImGui::Text("%.2f", value / 1000.0);
                        }
                    };
                    showTiming("反馈计算 (µs)", td.feedbackTick, true);
                    showTiming("排队至写完 (ms)", td.queueToAck);
                    showTiming("后端写入 (ms)", td.backendWrite);
                    showTiming("事件至写完 (ms)", td.eventToAck);
                    showTiming("事件至音频 (ms)", td.eventToBuffer);
                    ImGui::EndTable();
                }
                ImGui::TextDisabled("最近 128 次有效样本 · 不含手柄内部响应时间");
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("P95 表示约 95%% 的样本不超过该值。\n事件时间使用系统时钟，短间隔可能显示 0。");
                }
                ImGui::Spacing();
                if (ImGui::BeginTable("HookStatsTable", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
                    auto row = [](const char* k, uint32_t v) {
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(k);
                        ImGui::TableSetColumnIndex(1); ImGui::Text("%u", v);
                    };
                    row("视角刷新 (GetPlayerViewPoint)", td.viewPointCalls);
                    row("真实开火 (ConsumeAmmo)", td.weaponFireEvents);
                    row("异能释放 (VigorCast)", td.vigorCastEvents);
                    row("换弹事件 (Reload)", td.reloadEvents);
                    row("护盾事件 (Shield)", td.shieldEvents);
                    row("近战事件 (Melee)", td.meleeEvents);
                    row("天轨事件 (Sky-Line)", td.skylineEvents);
                    row("原版重复震动屏蔽次数", td.vanillaRumbleSuppressed);
                    row("环境震动合并", td.coalescedEvents);
                    row("批内重复事件过滤", td.filteredEvents);
                    row("事件队列溢出", td.droppedEvents);
                    row("过期脉冲", td.expiredPulses);
                    row("菜单轻触", td.menuPulses);
                    row("交替脚步", td.footstepPulses);
                    row("原生强度更新", td.ambientUpdates);
                    ImGui::EndTable();
                }
            }
            ImGui::EndChild();
        } else {
            // OFFLINE SANDBOX CONTROLLER TEST BENCH
            ImGui::TableSetColumnIndex(0);
            BeginPanel("SandboxLeft");
            DrawSectionTitle("武器与异能模拟");

            int wepIdx = 0;
            for (int i = 0; i < static_cast<int>(std::size(kWeaponItems)); ++i) {
                if (kWeaponItems[i].cat == sb.weapon) { wepIdx = i; break; }
            }
            ImGui::PushItemWidth(-S(110.0f));
            if (ImGui::BeginCombo("模拟武器 (R2)", kWeaponItems[wepIdx].label)) {
                for (int i = 0; i < static_cast<int>(std::size(kWeaponItems)); ++i) {
                    const bool sel = (i == wepIdx);
                    if (ImGui::Selectable(kWeaponItems[i].label, sel)) sb.weapon = kWeaponItems[i].cat;
                    if (sel) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            ImGui::PopItemWidth();

            ImGui::Checkbox("瞄准", &sb.weaponZoomed);
            ImGui::SameLine(0, S(8.0f));
            ImGui::Checkbox("换弹", &sb.weaponReloading);
            ImGui::SameLine(0, S(8.0f));
            ImGui::Checkbox("空弹夹", &sb.weaponEmptyMag);
            ImGui::SameLine(0, S(8.0f));
            ImGui::Checkbox("连发", &sb.weaponAutoFiring);
            if (sb.weapon == bsi_ds::WeaponCategory::CrankGun || sb.weapon == bsi_ds::WeaponCategory::RadarRange) {
                ImGui::PushItemWidth(-S(110.0f));
                ImGui::SliderFloat("预热 / 转速", &sb.weaponHeat, 0.0f, 1.0f, "%.2f");
                ImGui::PopItemWidth();
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            int vigIdx = 0;
            for (int i = 0; i < static_cast<int>(std::size(kVigorItems)); ++i) {
                if (kVigorItems[i].cat == sb.vigor) { vigIdx = i; break; }
            }
            ImGui::PushItemWidth(-S(110.0f));
            if (ImGui::BeginCombo("模拟异能 (L2)", kVigorItems[vigIdx].label)) {
                for (int i = 0; i < static_cast<int>(std::size(kVigorItems)); ++i) {
                    const bool sel = (i == vigIdx);
                    if (ImGui::Selectable(kVigorItems[i].label, sel)) sb.vigor = kVigorItems[i].cat;
                    if (sel) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            ImGui::PopItemWidth();

            ImGui::Checkbox("盐值不足", &sb.vigorNoSalts);
            ImGui::SameLine(0, S(8.0f));
            ImGui::Checkbox("按住蓄力 / 护盾", &sb.vigorHolding);
            if (sb.vigorHolding) {
                ImGui::PushItemWidth(-S(110.0f));
                ImGui::SliderFloat("蓄力时长", &sb.vigorHoldSec, 0.0f, 2.5f, "%.2f 秒");
                ImGui::PopItemWidth();
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::Checkbox("模拟天轨滑行连续震动", &sb.onSkyline);
            if (sb.onSkyline) {
                ImGui::PushItemWidth(-S(110.0f));
                ImGui::SliderFloat("天轨滑行速度", &sb.skylineSpeedUu, 150.0f, 1200.0f, "%.0f UU/s");
                ImGui::SliderFloat("天轨刹车力度 (L2)", &sb.skylineBrake, 0.0f, 1.0f, "%.2f");
                ImGui::PopItemWidth();
            }
            {
                static constexpr const char* kSurfaceNames[] = {
                    "默认 (Default)", "石板 (Stone)", "木板 (Wood)", "金属 (Metal)", "地毯 (Carpet)",
                    "泥土 (Dirt)", "草地 (Grass)", "碎石 (Gravel)", "浅水 (Water)", "楼梯 (Stairs)",
                    "陶瓷 (Ceramic)", "空心木板 (Hollow Wood)", "空心金属 (Hollow Metal)", "砖面 (Brick)"
                };
                static_assert(IM_ARRAYSIZE(kSurfaceNames) == int(bsi_ds::SurfaceMaterial::Brick)+1);
                int sIdx = static_cast<int>(sb.surface);
                if (sIdx < 0 || sIdx >= IM_ARRAYSIZE(kSurfaceNames)) sIdx = 0;
                ImGui::PushItemWidth(-S(110.0f));
                if (ImGui::Combo("地面材质试机", &sIdx, kSurfaceNames, IM_ARRAYSIZE(kSurfaceNames))) {
                    sb.surface = static_cast<bsi_ds::SurfaceMaterial>(sIdx);
                }
                auto percent = [](const char* label, float& fraction, int minimum) {
                    int value = static_cast<int>(std::lround(fraction * 100.0f));
                    if (ImGui::SliderInt(label, &value, minimum, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp))
                        fraction = value * 0.01f;
                };
                percent("模拟雨滴密度", sb.rainLevel, 0);
                percent("模拟生命值", sb.healthFrac, 10);
                ImGui::PopItemWidth();
                ImGui::Checkbox("护盾已碎", &sb.shieldBroken);
                ImGui::SameLine(0, S(8.0f));
                ImGui::Checkbox("护盾充能中", &sb.shieldRecharging);
            }
            ImGui::Checkbox("自定义测试灯条颜色", &sb.customLightbar);
            if (sb.customLightbar) {
                ImGui::SameLine(0, S(12.0f));
                ImGui::SetNextItemWidth(-S(10.0f));
                ImGui::ColorEdit3("##CustomLb", sb.customLightbarRgb);
            }
            ImGui::EndChild();

            // Right column: Clean 3x5 Pulse Grid + Quick Intensity Sliders
            NextColumn(paired);
            BeginPanel("SandboxRight");
            DrawSectionTitle("单次试机 · 点击即发送");

            ImGui::BeginDisabled(!app.cfg.enabled || !app.cfg.enableHaptics);
            if (ImGui::BeginTable("PulseGrid", 3, ImGuiTableFlags_SizingStretchSame)) {
                auto cellBtn = [&](int col, const char* label, bsi_ds::GameEventType ev, float p1 = 0.0f, int32_t ip = 0) {
                    if (col == 0) ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(col);
                    if (ImGui::Button(label, ImVec2(-1.0f, S(33.0f)))) {
                        app.controller.QueueTestEvent(ev, p1, 0.0f, ip);
                    }
                };
                cellBtn(0, "单发开火后坐", bsi_ds::GameEventType::WeaponFired);
                cellBtn(1, "空仓干击咔嗒", bsi_ds::GameEventType::WeaponDryFire);
                cellBtn(2, "换弹装弹微震", bsi_ds::GameEventType::ReloadAmmoInsert);

                cellBtn(0, "异能点按释放", bsi_ds::GameEventType::VigorCast, 0, 0);
                cellBtn(1, "异能蓄力爆发", bsi_ds::GameEventType::VigorCast, 0, 1);
                cellBtn(2, "盐值不足提醒", bsi_ds::GameEventType::VigorNoSalts);

                cellBtn(0, "护盾吸收冲击", bsi_ds::GameEventType::ShieldAbsorb, 0.55f);
                cellBtn(1, "护盾破碎强震", bsi_ds::GameEventType::ShieldBreak, 1.0f);
                cellBtn(2, "护盾开始充能", bsi_ds::GameEventType::ShieldRechargeStart);

                cellBtn(0, "天钩近战挥击", bsi_ds::GameEventType::MeleeSwing);
                cellBtn(1, "天钩近战命中", bsi_ds::GameEventType::MeleeHit);
                cellBtn(2, "天钩处决震感", bsi_ds::GameEventType::MeleeExecution);

                cellBtn(0, "重伤受击冲击", bsi_ds::GameEventType::DamageTaken, 0.65f);
                cellBtn(1, "高空重落地", bsi_ds::GameEventType::GroundLanding, 0.85f);
                cellBtn(2, "上轨咔嗒锁止", bsi_ds::GameEventType::SkylineAttach);

                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                if (ImGui::Button("当前材质脚步", ImVec2(-1.0f, S(33.0f)))) {
                    static int sFootSide = 0;
                    app.controller.QueueTestEvent(bsi_ds::GameEventType::Footstep,
                        bsi_ds::FootstepAtSpeed(240.0f).strength, 1.0f, (sFootSide++ & 1), sb.surface);
                }
                ImGui::TableSetColumnIndex(1);
                if (ImGui::Button("背后双拍受击", ImVec2(-1.0f, S(33.0f)))) {
                    app.controller.QueueTestEvent(bsi_ds::GameEventType::DamageTaken,
                        0.60f, 0.0f, 0, sb.surface, bsi_ds::DamageKind::Melee, 0.0f, -1.0f);
                }
                cellBtn(2, "陷阱就绪", bsi_ds::GameEventType::VigorTrapArmed);
                cellBtn(0, "盐值恢复就绪", bsi_ds::GameEventType::SaltsReady);
                ImGui::EndTable();
            }
            ImGui::EndDisabled();

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::BeginDisabled(app.deployStatus.deploymentPending || app.deployStatus.deploymentLocked);
            bool quickChanged = false;
            ImGui::PushItemWidth(-S(145.0f));
            quickChanged |= ImGui::SliderFloat("总强度快捷微调", &app.cfg.masterIntensity, 0.0f, 1.50f, "%.2f");
            quickChanged |= ImGui::SliderInt("最大阻力上限", &app.cfg.maxTriggerForce, 1, 8, "%d / 8");
            ImGui::PopItemWidth();
            if (quickChanged) app.controller.UpdateConfig(app.cfg);

            if (!(app.cfg == app.savedCfg)) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.11f, 0.48f, 0.88f, 1.0f));
                if (ImGui::Button("满意当前手感？立即保存到 bsi_dualsense.ini", ImVec2(-1.0f, S(32.0f)))) {
                    app.SaveCurrentConfig();
                }
                ImGui::PopStyleColor();
            }
            ImGui::EndDisabled();
            ImGui::EndChild();
        }
        ImGui::EndTable();
    }
}


void DrawDiagnosticsTab(AppState& app, HWND hwnd) {
    const auto& status = app.deployStatus;
    const bool busy = app.task.valid();
    const bool yielded = app.controller.IsYieldedToGame();
    const bool fresh = yielded && app.controller.HasLiveTelemetry();
    const auto td = yielded ? app.controller.Telemetry() : app.controller.OfflineDiagnostics();
    const auto report = bsi_gui::Diagnose(status, app.cfg.enabled, app.Dirty(), yielded, fresh, td,
        app.controller.OfflineAudioMuted(), app.cfg.enableHaptics && app.cfg.usbAudioHaptics != bsi_ds::UsbAudioHapticsMode::Off);
    const auto version = [](const std::string& text, const char* empty) -> std::string {
        if (text.empty()) return empty;
        return text == "legacy" ? "旧版" : "V" + text;
    };
    BeginPanel("Diagnostics");
    DrawSectionTitle("安装与设备状态", ImVec4(0.36f, 0.78f, 1, 1));
    ImGui::Text("本地 V" BSI_VERSION "     安装记录  %s     可回滚  %s",
                version(status.installedVersion, "无版本信息").c_str(),
                version(status.previousVersion, "无").c_str());
    ImGui::Spacing();
    const auto g = app.gameBinDir;
    const auto p = app.projectRoot;
    ImGui::BeginDisabled(busy || !status.gameDirValid || status.deploymentLocked);
    if (ImGui::Button("检查安装", ImVec2(S(115), S(34)))) {
        app.RunAsyncTask("检查安装", [g,p] { return bsi_gui::CheckInstallation(g,p); }, TaskKind::Verify);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(busy || !status.portablePackage);
    if (ImGui::Button("校验发行包", ImVec2(S(126), S(34)))) {
        app.RunAsyncTask("校验发行包", [p] { return bsi_gui::CheckPackage(p); }, TaskKind::Verify);
    }
    ImGui::EndDisabled();
    if (!status.portablePackage && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("仅解压后的玩家包包含文件校验清单。");
    ImGui::SameLine();
    ImGui::BeginDisabled(busy || app.gamePid || yielded || app.Dirty() || !status.CanRollback());
    if (ImGui::Button("回滚上一版", ImVec2(S(126), S(34)))) {
        app.controller.SuspendOutput();
        if (MessageBoxW(hwnd, L"恢复上次升级前的程序文件，保留当前 INI。成功后这份回滚备份将被消耗。\n是否继续？",
                        L"回滚上一版", MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) == IDYES) {
            app.RunAsyncTask("回滚上一版", [g,p] { return bsi_gui::RollbackMod(g,p); }, TaskKind::Deploy);
        }
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("复制诊断摘要", ImVec2(S(150), S(34)))) {
        const bool ok = bsi_gui::CopyUtf8ToClipboard(hwnd, report.summary);
        app.SetToast(ok ? "已复制诊断摘要，未包含路径、设备编号或日志。" : "剪贴板不可用，请稍后重试。", !ok);
    }
    ImGui::Spacing();
    if (busy) ImGui::TextDisabled("正在执行 %s …", app.taskName.c_str());
    else if (app.hasActionResult && (app.taskKind == TaskKind::Verify || app.taskKind == TaskKind::Deploy))
        ImGui::TextWrapped("%s  %s", app.taskName.c_str(), app.lastAction.summary.c_str());
    else ImGui::TextDisabled("检查安装不会启动游戏。回滚前请关闭游戏并保存调参。");
    ImGui::Spacing();
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(S(12), S(8)));
    if (ImGui::BeginTable("DiagnosticsTable", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
        ImGui::TableSetupColumn("检查项", ImGuiTableColumnFlags_WidthFixed, S(128));
        ImGui::TableSetupColumn("当前状态", ImGuiTableColumnFlags_WidthFixed, S(156));
        ImGui::TableSetupColumn("说明与建议", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        for (const auto& row : report.rows) {
            using Level = bsi_gui::DiagnosticLevel;
            const auto color = row.level == Level::Ready ? ImVec4(0.38f, 0.90f, 0.62f, 1) :
                             row.level == Level::Attention ? ImVec4(1, 0.74f, 0.33f, 1) :
                                                             ImVec4(0.52f, 0.77f, 1, 1);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(row.name);
            ImGui::TableSetColumnIndex(1);
            ImGui::TextColored(color, "%s", row.state);
            ImGui::TableSetColumnIndex(2);
            ImGui::TextWrapped("%s", row.tip);
        }
        ImGui::EndTable();
    }
    ImGui::PopStyleVar();
    ImGui::Spacing();
    if (!yielded || fresh) {
        ImGui::TextDisabled("写入失败  %u     过期脉冲  %u", td.failedWrites, td.expiredPulses);
        if (fresh) {
            ImGui::SameLine();
            ImGui::TextDisabled("    丢弃事件  %u", td.droppedEvents);
        }
        if (td.eventToAck.count) {
            ImGui::SameLine();
            ImGui::TextDisabled("    事件到写入 P95  %.2f ms", td.eventToAck.p95Us / 1000.0);
        }
    }
    if (!busy && app.hasActionResult && (app.taskKind == TaskKind::Verify || app.taskKind == TaskKind::Deploy)
        && !app.lastAction.detailLog.empty() && ImGui::CollapsingHeader("查看操作记录（可能包含本机路径）")) {
        ImGui::TextWrapped("%s", app.lastAction.detailLog.c_str());
    }
    ImGui::EndChild();
}


void DrawLogsAndTestsTab(AppState& app, HWND hwnd) {
    const bool busy = app.task.valid();
    const bool testing = busy && (app.taskKind == TaskKind::Tests || app.taskKind == TaskKind::HardwareTest);
    if (Segment("运行日志", !app.showTestResults, 106)) app.showTestResults = false;
    ImGui::SameLine();
    if (Segment("测试结果", app.showTestResults, 106)) app.showTestResults = true;
    if (ImGui::GetContentRegionAvail().x >= S(628)) ImGui::SameLine(0, S(20));
    ImGui::BeginDisabled(busy || app.gamePid != 0 || app.controller.IsYieldedToGame());
    if (AccentButton("运行离线测试", 150, 32)) {
        app.showTestResults = true;
        app.RunAsyncTask("运行离线测试", [root=app.projectRoot] {
            return bsi_gui::RunAutomatedTestSuite(root);
        }, TaskKind::Tests);
    }
    ImGui::SameLine();
    if (ImGui::Button("实机通信测试", ImVec2(S(150), S(32)))) {
        app.controller.SuspendOutput();
        if (MessageBoxW(hwnd, L"仅连接一只 DualSense，保持 DSX UDP 可用并关闭游戏。\n"
                              L"测试会探测音频和输入，并向手柄发送扳机、灯条、震动及复位指令。\n是否开始？",
                        L"确认实机通信测试", MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) == IDYES) {
            app.showTestResults = true;
            app.controller.ResetAndYieldForGame();
            app.RunAsyncTask("实机通信测试", [root=app.projectRoot] {
                return bsi_gui::RunAutomatedTestSuite(root, true);
            }, TaskKind::HardwareTest);
        }
    }
    ImGui::EndDisabled();
    ImGui::Spacing();
    if (app.showTestResults) {
        ImGui::TextDisabled("离线测试只用模拟设备，实机通信测试需确认后才会发送指令。");
        ImGui::BeginChild("TestOutput", ImVec2(0,0), ImGuiChildFlags_Borders);
        if (testing) ImGui::TextColored(ImVec4(.54f,.78f,1,1), "正在执行 %s …",app.taskName.c_str());
        else if (app.testMode.empty()) ImGui::TextDisabled("还没有测试结果。可以先运行离线测试。");
        else {
            const bool ok = app.testSuiteExitCode == 0;
            ImGui::TextColored(ok ? ImVec4(.38f,.88f,.65f,1) : ImVec4(1,.54f,.5f,1), "%s    %s    (%d)",
                               app.testMode.c_str(), ok ? "通过" : "未通过", app.testSuiteExitCode);
            ImGui::Separator();
            ImGui::TextWrapped("%s",app.testSuiteOutput.c_str());
        }
        ImGui::EndChild();
        return;
    }
    ImGui::SetNextItemWidth(S(130));
    const char* filters[] = {"全部日志", "仅错误", "排除调试", "反馈状态"};
    bool filterChanged = ImGui::Combo("##Filter", &app.logLevelFilter, filters, 4);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-S(175));
    filterChanged |= ImGui::InputTextWithHint("##Search","搜索日志",app.logSearchBuf,sizeof(app.logSearchBuf));
    if (filterChanged) app.logAutoScroll = false;
    ImGui::SameLine();
    if (ImGui::Button("刷新")) bsi_gui::ReadLogTail(app.logPath,600,app.logLines,&app.logFileSize);
    ImGui::SameLine();
    if (ImGui::Button("日志目录")) {
        const auto slash = app.logPath.find_last_of(L"\\/");
        if (slash != std::wstring::npos) bsi_gui::OpenPathInExplorer(app.logPath.substr(0,slash));
    }
    ImGui::Checkbox("自动刷新", &app.logAutoRefresh);
    ImGui::SameLine();
    const bool jump = ImGui::Checkbox("跟随最新", &app.logAutoScroll) && app.logAutoScroll;
    ImGui::SameLine();
    if (ImGui::Button("复制日志")) {
        std::string joined;
        for (const auto& l : app.logLines) { joined += l; joined += "\r\n"; }
        const bool ok = bsi_gui::CopyUtf8ToClipboard(hwnd, joined);
        app.SetToast(ok ? "已复制原始日志，分享前请去除个人信息。" : "日志为空或剪贴板不可用。", !ok, 2500);
    }
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("末尾 %zu 行",app.logLines.size());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s",bsi_gui::WideToUtf8(app.logPath).c_str());
    ImGui::BeginChild("LogStream",ImVec2(0,0),ImGuiChildFlags_Borders);
    if (filterChanged) ImGui::SetScrollY(0);
    const float scroll = ImGui::GetScrollY();
    const bool wheelUp = ImGui::IsWindowHovered() && ImGui::GetIO().MouseWheel > 0;
    if (!jump && (wheelUp || (!ImGui::IsWindowAppearing() && scroll < app.logScrollY - 1 &&
                              scroll + 1 < ImGui::GetScrollMaxY()))) app.logAutoScroll = false;
    app.logScrollY = scroll;
    const std::string needle(app.logSearchBuf);
    int visible = 0;
    ImGui::PushTextWrapPos(0.0f);
    for (const auto& line : app.logLines) {
        const bool err = line.find("[ERR") != std::string::npos;
        const bool gate = line.find("Gate:") != std::string::npos || line.find("Touch:") != std::string::npos;
        if ((app.logLevelFilter == 1 && !err) || (app.logLevelFilter == 2 && line.find("[DBG") != std::string::npos) ||
            (app.logLevelFilter == 3 && !gate && line.find("Feedback:") == std::string::npos) ||
            (!needle.empty() && line.find(needle) == std::string::npos)) continue;
        ImGui::PushStyleColor(ImGuiCol_Text,err ? IM_COL32(255,133,119,255) : gate ? IM_COL32(130,205,255,255) :
                             IM_COL32(194,206,224,255));
        ImGui::TextUnformatted(line.c_str());
        ImGui::PopStyleColor();
        ++visible;
    }
    if (!visible) ImGui::TextDisabled(app.logLines.empty() ? "尚无运行记录。游戏启动后可在这里查看日志。" : "没有匹配的记录。");
    ImGui::PopTextWrapPos();
    if (app.logAutoScroll && (jump || ImGui::IsWindowAppearing() || app.followedLogSize != app.logFileSize))
        ImGui::SetScrollHereY(1.0f);
    app.followedLogSize = app.logFileSize;
    ImGui::EndChild();
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR lpCmdLine, int nShowCmd) {
    const bool smokeTest = (lpCmdLine && wcsstr(lpCmdLine, L"--smoke-test") != nullptr);

    const bool capture = smokeTest && wcsstr(lpCmdLine, L"--capture-ui");
    const bool narrowSmoke = smokeTest && wcsstr(lpCmdLine, L"--compact");
    bool captureOk = true;
    bool wheelDown = false, wheelBack = false;
    float saveBarTop = -1;
    HANDLE singleInstMutex = nullptr;
    if (!smokeTest) {
        singleInstMutex = CreateMutexW(nullptr, FALSE, L"Local\\BSIDualSenseControl_SingleInstance_v1");
        if (singleInstMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
            HWND existing = FindWindowW(L"BSIDualSenseControlWnd", nullptr);
            if (existing) {
                ShowWindow(existing, SW_RESTORE);
                SetForegroundWindow(existing);
            }
            CloseHandle(singleInstMutex);
            return 0;
        }
    }

    EnableDpiAwareness();
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bsi_ds::log::SetLevel(0);

    HICON bigIcon = static_cast<HICON>(LoadImageW(
        hInstance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
    HICON smallIcon = static_cast<HICON>(LoadImageW(
        hInstance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hIcon = bigIcon;
    wc.hIconSm = smallIcon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"BSIDualSenseControlWnd";
    RegisterClassExW(&wc);

    HDC screenDc = GetDC(nullptr);
    const int dpiX = screenDc ? GetDeviceCaps(screenDc, LOGPIXELSX) : 96;
    if (screenDc) ReleaseDC(nullptr, screenDc);
    g_dpiScale = std::clamp(static_cast<float>(dpiX) / 96.0f, 1.0f, 2.5f);
    if (smokeTest && lpCmdLine) {
        if (const wchar_t* dpiArg = wcsstr(lpCmdLine, L"--dpi-scale=")) {
            const float forced = static_cast<float>(_wtof(dpiArg + 12));
            if (forced >= 0.75f && forced <= 3.0f) {
                g_dpiScale = std::clamp(forced, 1.0f, 2.5f);
            }
        }
    }

    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    const int maxW = std::max(800, static_cast<int>((workArea.right - workArea.left) * 0.92));
    const int maxH = std::max(600, static_cast<int>((workArea.bottom - workArea.top) * 0.92));
    const int initW = std::min(maxW, static_cast<int>(S(narrowSmoke ? 800.f : 1250.f)));
    const int initH = std::min(maxH, static_cast<int>(S(narrowSmoke ? 565.f : 806.f)));
    const int posX = static_cast<int>(workArea.left) + std::max(0, (static_cast<int>(workArea.right - workArea.left) - initW) / 2);
    const int posY = static_cast<int>(workArea.top) + std::max(0, (static_cast<int>(workArea.bottom - workArea.top) - initH) / 2);

    HWND hwnd = CreateWindowW(
        wc.lpszClassName,
        L"生化奇兵：无限 DualSense 增强控制中心",
        WS_OVERLAPPEDWINDOW,
        posX, posY, initW, initH,
        nullptr, nullptr, hInstance, nullptr);

    if (!hwnd || !CreateDeviceD3D(hwnd)) {
        CleanupDeviceD3D();
        UnregisterClassW(wc.lpszClassName, hInstance);
        if (SUCCEEDED(comHr)) CoUninitialize();
        if (singleInstMutex) CloseHandle(singleInstMutex);
        return 1;
    }

    if (bigIcon) SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(bigIcon));
    if (smallIcon) SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(smallIcon));
    EnableDarkTitleBar(hwnd);
    ShowWindow(hwnd, smokeTest ? SW_HIDE : nShowCmd);
    UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    ApplyPlayStationTheme(g_dpiScale);

    AppState app{};
    app.projectRoot = bsi_gui::ResolveProjectRoot();
    std::string extraFontUtf8 = bsi_gui::WideToUtf8(app.projectRoot);
    if (!smokeTest) {
        app.gameBinDir = bsi_gui::DetectGameBinDir();
        app.dsxExePath = bsi_gui::DetectDsxExePath();
        app.logPath = bsi_gui::GetDefaultLogPath();
        extraFontUtf8 += bsi_gui::WideToUtf8(app.gameBinDir);
        extraFontUtf8 += bsi_gui::WideToUtf8(app.dsxExePath);
        extraFontUtf8 += bsi_gui::WideToUtf8(app.logPath);
    }
    LoadChineseFonts(g_dpiScale, extraFontUtf8);

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_d3dDevice, g_d3dContext);

    if (smokeTest) {
        app.deployStatus = bsi_gui::InspectDeployStatus({}, app.projectRoot);
        app.logAutoRefresh = false;
        app.RefreshConfigFromDisk();
    } else {
        app.SyncPathBuffers();
        app.RefreshEnvironment();
        app.RefreshConfigFromDisk();
        app.controller.Initialize(app.cfg);
        bsi_gui::ReadLogTail(app.logPath, 600, app.logLines, &app.logFileSize);
    }

    unsigned smokeVisited = 0;
    bool running = true;
    bool closeAfterTask = false;
    int smokeFrames = 0;
    const float clearColor[4] = { 0.047f, 0.067f, 0.102f, 1.00f };

    while (running) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) running = false;
        }
        if (!running) break;
        app.PollTask();
        if (g_closeRequested && app.task.valid()) {
            g_closeRequested = false;
            closeAfterTask = true;
            app.controller.SuspendOutput();
            app.SetToast("正在等待后台任务安全结束，完成后将关闭控制中心。", false);
        }
        if (g_closeRequested || (closeAfterTask && !app.task.valid())) {
            g_closeRequested = false;
            closeAfterTask = false;
            app.controller.SuspendOutput();
            if (!app.Dirty()) break;
            const int choice = MessageBoxW(hwnd, L"是否保存未保存的调参后退出？", L"关闭控制中心",
                                           MB_YESNOCANCEL | MB_ICONQUESTION | MB_DEFBUTTON3);
            if (choice == IDNO || (choice == IDYES && app.SaveCurrentConfig())) break;
        }

        if (!smokeTest && IsIconic(hwnd)) {
            app.controller.SuspendOutput();
            const uint64_t nowMs = bsi_ds::FeedbackNowMs();
            if (nowMs - app.lastStatusPollMs >= 1000) {
                app.lastStatusPollMs = nowMs;
                app.RefreshEnvironment();
                app.controller.Tick(nowMs, app.gamePid != 0, app.gamePid);
            }
            Sleep(50);
            continue;
        }

        if (g_resizeWidth != 0 && g_resizeHeight != 0) {
            CleanupRenderTarget();
            g_swapChain->ResizeBuffers(0, g_resizeWidth, g_resizeHeight, DXGI_FORMAT_UNKNOWN, 0);
            g_resizeWidth = 0;
            g_resizeHeight = 0;
            CreateRenderTarget();
        }

        const uint64_t nowMs = bsi_ds::FeedbackNowMs();
        if (!smokeTest && nowMs - app.lastStatusPollMs >= 1000) {
            app.lastStatusPollMs = nowMs;
            app.RefreshEnvironment();
        }
        if (!smokeTest) {
            app.controller.Tick(nowMs, app.gamePid != 0, app.gamePid);
        }
        if (app.logAutoRefresh && (nowMs - app.lastLogPollMs >= 1500)) {
            app.lastLogPollMs = nowMs;
            bsi_gui::ReadLogTail(app.logPath, 600, app.logLines, &app.logFileSize);
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        // Inject only into the hidden ImGui context, never the user's desktop.
        // Hover inside a tall settings tile rather than over its parent's scrollbar.
        if (narrowSmoke && smokeFrames >= 30 && smokeFrames < 42) {
            io.AddMousePosEvent(io.DisplaySize.x * .55f, io.DisplaySize.y * .55f);
            if (smokeFrames == 36) io.AddMouseWheelEvent(0, -2);
            if (smokeFrames == 39) io.AddMouseWheelEvent(0, 2);
        }
        ImGui::NewFrame();

        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->Pos);
        ImGui::SetNextWindowSize(vp->Size);
        const ImGuiWindowFlags rootFlags =
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus;


        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0,0));
        ImGui::Begin("RootWindow", nullptr, rootFlags | kFixedPanel);
        ImGui::PopStyleVar();

        const int smokeStep = smokeFrames / 6;
        if (smokeTest) {
            constexpr int pages[] = {0,1,2,3,4,2,2,4,2};
            app.page = pages[smokeStep];
            app.tuningSection = (smokeStep == 5 || smokeStep == 6) ? 2 : (smokeStep == 8 ? 1 : 0);
            app.showTestResults = smokeStep == 7;
        }
        DrawSidebar(app, vp->Size.x < S(1070));
        ImGui::SameLine(0,0);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(21), S(18)));
        ImGui::BeginChild("Workspace", ImVec2(0,0), ImGuiChildFlags_AlwaysUseWindowPadding, kFixedPanel | ImGuiWindowFlags_NoBackground);
        ImGui::PopStyleVar();
        DrawPageTitle(app);
        const int page = app.page;
        if (smokeTest) smokeVisited |= 1u << smokeStep;
        if (page == 4) {
            DrawLogsAndTestsTab(app,hwnd);
        } else {
            // Unique IDs remember each page's scroll offset across navigation.
            ImGui::PushID(page);
            const float reserve = page == 2 ? S(61) : 0.f;
            ImGui::BeginChild("PageContent", ImVec2(0,-reserve), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
            if (page == 0) DrawLaunchAndDeployTab(app,hwnd);
            if (page == 1) DrawDiagnosticsTab(app,hwnd);
            if (page == 2) DrawConfigTab(app);
            if (page == 3) DrawRealtimeDebugTab(app);
            if (narrowSmoke && smokeStep == 6) {
                if (smokeFrames == 38) wheelDown = ImGui::GetScrollY() > S(20);
                if (smokeFrames == 41) wheelBack = ImGui::GetScrollY() < S(2);
            }
            ImGui::EndChild();
            if (page == 2) {
                if (narrowSmoke) {
                    const float y = ImGui::GetCursorScreenPos().y;
                    if (saveBarTop < 0) saveBarTop = y;
                    if (std::fabs(y-saveBarTop) > 1.0f) captureOk = false;
                }
                DrawSaveBar(app);
            }
            ImGui::PopID();
        }
        ImGui::EndChild();
        // Do not insert status banners into the page flow; appearing and
        // disappearing notifications should not move controls under the pointer.
        if (!app.toastText.empty() && nowMs < app.toastUntilMs) {
            const float wrap = std::min(S(510), vp->Size.x - S(80));
            const auto size = ImGui::CalcTextSize(app.toastText.c_str(),nullptr,false,wrap);
            const ImVec2 br(vp->Pos.x+vp->Size.x-S(22),vp->Pos.y+vp->Size.y-S(page==2 ? 83.f : 24.f));
            const ImVec2 tl(br.x-size.x-S(32),br.y-size.y-S(24));
            auto* dl = ImGui::GetForegroundDrawList();
            dl->AddRectFilled(tl,br,app.toastIsError ? IM_COL32(115,40,45,250) : IM_COL32(23,82,79,250),S(8));
            dl->AddText(nullptr,0,{tl.x+S(16),tl.y+S(12)},IM_COL32_WHITE,app.toastText.c_str(),nullptr,wrap);
        }
        ImGui::End();

        ImGui::Render();
        g_d3dContext->OMSetRenderTargets(1, &g_mainRtv, nullptr);
        g_d3dContext->ClearRenderTargetView(g_mainRtv, clearColor);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        if (capture && (smokeFrames % 6 == 5 || smokeFrames == 38)) {
            const auto path = app.projectRoot + L"\\build\\smoke-" + (narrowSmoke ? L"small-" : L"") +
                              std::to_wstring(smokeStep) + (smokeFrames == 38 ? L"-scroll.bmp" : L".bmp");
            captureOk &= bsi_gui::CaptureSmokeFrame(g_swapChain,path);
        }
        g_swapChain->Present(1, 0);

        if (smokeTest && ++smokeFrames >= 54) {
            running = false;
        }
    }

    app.Shutdown();

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    CleanupDeviceD3D();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, hInstance);
    if (bigIcon) DestroyIcon(bigIcon);
    if (smallIcon) DestroyIcon(smallIcon);
    if (SUCCEEDED(comHr)) CoUninitialize();
    if (singleInstMutex) CloseHandle(singleInstMutex);
    if (narrowSmoke && !wheelDown) return 3;
    if (narrowSmoke && !wheelBack) return 4;
    if (smokeTest && (!captureOk || smokeVisited != 0x1ffu || app.activeConfigPath.empty())) return 2;
    return 0;
}
