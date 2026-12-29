#include "gui/app_actions.h"
#include "gui/session_policy.h"
#include "game/patterns.h"
#include "bsi_version.h"

#include <windows.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

namespace bsi_gui {
namespace {

bool FileExists(const std::wstring& path) {
    if (path.empty()) return false;
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

// An inaccessible proxy or transaction marker must not be mistaken for an absent one.
bool MayExist(const std::wstring& path) {
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return true;
    const DWORD err = GetLastError();
    return err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND;
}

bool IsProjectProxy(const std::wstring& path) {
    // Match Test-BsiProxy without loading a DLL. Older releases have no install receipt.
    const DWORD attr = GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        return false;
    }
    std::ifstream file(path.c_str(), std::ios::binary | std::ios::ate);
    if (!file) return false;
    const auto size = static_cast<std::streamoff>(file.tellg());
    if (size <= 0 || size > 16 * 1024 * 1024) return false;
    std::string bytes(static_cast<size_t>(size), '\0');
    file.seekg(0);
    if (!file.read(bytes.data(), static_cast<std::streamsize>(size))) return false;
    return bytes.find("BSIDS_SetPostGetStateHook") != std::string::npos &&
           bytes.find("BSIDS_SetPreSetStateHook") != std::string::npos;
}

bool DirExists(const std::wstring& path) {
    if (path.empty()) return false;
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

std::wstring JoinPath(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    if (a.back() == L'\\' || a.back() == L'/') return a + b;
    return a + L"\\" + b;
}

std::wstring ParentDir(const std::wstring& p) {
    std::wstring s = p;
    while (!s.empty() && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
    const size_t pos = s.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return L"";
    return s.substr(0, pos);
}

// Display only. Actual ownership, version and rollback hashes are verified by the deployment scripts.
std::string ReceiptVersion(const std::string& text, const char* name) {
    const auto key = std::string("\"") + name + "\"";
    const auto found = text.find(key);
    if (found == std::string::npos) return {};
    const auto pos = text.find_first_not_of(" \t\r\n", found + key.size());
    if (pos == std::string::npos || text[pos] != ':') return {};
    const auto start = text.find_first_not_of(" \t\r\n", pos + 1);
    if (start == std::string::npos || text[start] != '"') return {};
    const auto end = text.find('"', start + 1);
    if (end == std::string::npos || end - start > 24) return {};
    const auto version = text.substr(start + 1, end - start - 1);
    if (version == "legacy") return version;
    if (version.empty() || version.front() == '.' || version.back() == '.' ||
        version.find("..") != std::string::npos || std::count(version.begin(), version.end(), '.') != 2 ||
        version.find_first_not_of("0123456789.") != std::string::npos) return {};
    return version;
}

bool MatchesSupportedGame(const std::wstring& path) {
    // Only read the file headers. Never load or execute the game to inspect its version.
    using namespace bsi_ds::patterns;
    std::ifstream image(path.c_str(), std::ios::binary | std::ios::ate);
    if (!image || image.tellg() != std::streampos(kExpectedFileBytes)) return false;
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS32 nt{};
    image.seekg(0);
    if (!image.read(reinterpret_cast<char*>(&dos), sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew < static_cast<LONG>(sizeof(dos)) ||
        static_cast<uint64_t>(dos.e_lfanew) + sizeof(nt) > kExpectedFileBytes) return false;
    image.seekg(dos.e_lfanew);
    return image.read(reinterpret_cast<char*>(&nt), sizeof(nt)) && nt.Signature == IMAGE_NT_SIGNATURE &&
           nt.FileHeader.Machine == IMAGE_FILE_MACHINE_I386 &&
           nt.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC &&
           nt.FileHeader.TimeDateStamp == kExpectedTimeDateStamp &&
           nt.OptionalHeader.SizeOfImage == kExpectedSizeOfImage &&
           nt.OptionalHeader.CheckSum == kExpectedCheckSum;
}

bool QueryFileInfo(const std::wstring& p, uint64_t& outWriteTime, uint64_t& outSize) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fad)) return false;
    ULARGE_INTEGER wt{};
    wt.LowPart = fad.ftLastWriteTime.dwLowDateTime;
    wt.HighPart = fad.ftLastWriteTime.dwHighDateTime;
    outWriteTime = wt.QuadPart;
    ULARGE_INTEGER sz{};
    sz.LowPart = fad.nFileSizeLow;
    sz.HighPart = fad.nFileSizeHigh;
    outSize = sz.QuadPart;
    return true;
}

std::wstring ReadRegistryString(HKEY root, const wchar_t* subkey, const wchar_t* valueName) {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &hk) != ERROR_SUCCESS) return L"";
    wchar_t buf[MAX_PATH * 2] = {};
    DWORD type = 0;
    DWORD cb = sizeof(buf) - sizeof(wchar_t);
    std::wstring res;
    if (RegQueryValueExW(hk, valueName, nullptr, &type, reinterpret_cast<LPBYTE>(buf), &cb) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ)) {
        res.assign(buf);
    }
    RegCloseKey(hk);
    return res;
}

std::vector<std::wstring> CollectSteamRoots() {
    std::vector<std::wstring> roots;
    auto addUnique = [&](std::wstring r) {
        if (r.empty()) return;
        std::replace(r.begin(), r.end(), L'/', L'\\');
        while (r.size() > 3 && r.back() == L'\\') r.pop_back();
        for (const auto& ex : roots) {
            if (_wcsicmp(ex.c_str(), r.c_str()) == 0) return;
        }
        if (DirExists(r)) roots.push_back(std::move(r));
    };

    const std::wstring hkcuSteam = ReadRegistryString(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath");
    const std::wstring hklmSteam = ReadRegistryString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam", L"InstallPath");
    addUnique(hkcuSteam);
    addUnique(hklmSteam);

    // Parse steamapps\libraryfolders.vdf if available
    std::vector<std::wstring> baseToScan = roots;
    for (const auto& st : baseToScan) {
        const std::wstring vdfPath = JoinPath(st, L"steamapps\\libraryfolders.vdf");
        FILE* f = nullptr;
        if (_wfopen_s(&f, vdfPath.c_str(), L"rb") == 0 && f) {
            std::string content;
            char buf[4096];
            size_t n = 0;
            while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) content.append(buf, n);
            std::fclose(f);

            std::istringstream iss(content);
            std::string line;
            while (std::getline(iss, line)) {
                const size_t pKey = line.find("\"path\"");
                if (pKey == std::string::npos) continue;
                const size_t q1 = line.find('"', pKey + 6);
                if (q1 == std::string::npos) continue;
                const size_t q2 = line.find('"', q1 + 1);
                if (q2 == std::string::npos) continue;
                std::string raw = line.substr(q1 + 1, q2 - q1 - 1);
                std::string unescaped;
                unescaped.reserve(raw.size());
                for (size_t i = 0; i < raw.size(); ++i) {
                    if (raw[i] == '\\' && i + 1 < raw.size() && raw[i + 1] == '\\') {
                        unescaped.push_back('\\');
                        ++i;
                    } else {
                        unescaped.push_back(raw[i]);
                    }
                }
                addUnique(Utf8ToWide(unescaped));
            }
        }
    }

    addUnique(L"D:\\SteamLibrary");
    addUnique(L"C:\\Program Files (x86)\\Steam");
    addUnique(L"E:\\SteamLibrary");
    addUnique(L"F:\\SteamLibrary");
    addUnique(L"D:\\Steam");
    return roots;
}

bool RunHiddenCommand(const std::wstring& cmdLine,
                      const std::wstring& workDir,
                      std::string& outText,
                      int& outExitCode) {
    outText.clear();
    outExitCode = -1;

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE readPipe = nullptr;
    HANDLE writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &sa, 0)) return false;
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = writePipe;
    si.hStdError = writePipe;
    si.hStdInput = nullptr;

    PROCESS_INFORMATION pi{};
    std::wstring mutableCmd = cmdLine;
    const wchar_t* cwdPtr = workDir.empty() ? nullptr : workDir.c_str();
    const BOOL ok = CreateProcessW(nullptr,
                                   mutableCmd.data(),
                                   nullptr,
                                   nullptr,
                                   TRUE,
                                   CREATE_NO_WINDOW,
                                   nullptr,
                                   cwdPtr,
                                   &si,
                                   &pi);
    CloseHandle(writePipe);
    if (!ok) {
        CloseHandle(readPipe);
        return false;
    }

    // Never terminate an installer in the middle of committing or rolling back files.
    char buf[4096];
    DWORD avail = 0;
    for (;;) {
        while (PeekNamedPipe(readPipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            DWORD got = 0;
            if (!ReadFile(readPipe, buf, sizeof(buf), &got, nullptr) || got == 0) break;
            outText.append(buf, got);
        }
        const DWORD waitRes = WaitForSingleObject(pi.hProcess, 40);
        if (waitRes == WAIT_OBJECT_0) {
            while (PeekNamedPipe(readPipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                DWORD got = 0;
                if (!ReadFile(readPipe, buf, sizeof(buf), &got, nullptr) || got == 0) break;
                outText.append(buf, got);
            }
            break;
        }
        if (waitRes == WAIT_FAILED) break;
    }

    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    outExitCode = static_cast<int>(code);

    CloseHandle(readPipe);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

std::string ConvertConsoleOutputToUtf8(const std::string& raw) {
    if (raw.empty()) return {};
    // Validate whether raw is already valid UTF-8; if not, convert from local OEM/ACP codepage.
    int wLen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw.data(), static_cast<int>(raw.size()), nullptr, 0);
    if (wLen > 0) return raw;
    wLen = MultiByteToWideChar(CP_ACP, 0, raw.data(), static_cast<int>(raw.size()), nullptr, 0);
    if (wLen <= 0) return raw;
    std::wstring w(static_cast<size_t>(wLen), L'\0');
    MultiByteToWideChar(CP_ACP, 0, raw.data(), static_cast<int>(raw.size()), w.data(), wLen);
    return WideToUtf8(w);
}

ActionResult RunProjectScript(const std::wstring& root, const std::wstring& script, const std::wstring& args,
                              const char* success, const char* failure) {
    ActionResult res{};
    res.exitCode = -1;
    const auto file = JoinPath(root, L"scripts\\" + script);
    if (!FileExists(file)) {
        res.summary = "操作已取消，缺少必要脚本 scripts\\" + WideToUtf8(script) + "。请恢复完整项目。";
        return res;
    }
    wchar_t sysDir[MAX_PATH]{};
    const UINT n = GetSystemDirectoryW(sysDir, MAX_PATH);
    if (!n || n >= MAX_PATH) {
        res.summary = "无法定位系统 PowerShell。";
        return res;
    }
    const auto shell = JoinPath(sysDir, L"WindowsPowerShell\\v1.0\\powershell.exe");
    const auto cmd = QuoteArgument(shell) + L" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File " +
                     QuoteArgument(file) + L" " + args;
    std::string raw;
    if (!RunHiddenCommand(cmd, root, raw, res.exitCode)) {
        res.summary = "无法启动 PowerShell 执行脚本。";
        return res;
    }
    res.detailLog = ConvertConsoleOutputToUtf8(raw);
    res.ok = res.exitCode == 0;
    res.summary = res.ok ? success : failure;
    return res;
}

} // namespace

std::wstring Utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
    return out;
}

std::string WideToUtf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring GetSelfDirectory() {
    std::wstring path(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!n || n >= path.size()) return {};
    path.resize(n);
    return ParentDir(path);
}

std::wstring ResolveProjectRoot() {
    const std::wstring selfDir = GetSelfDirectory();
    if (FileExists(JoinPath(selfDir, L"scripts\\install.ps1")) ||
        FileExists(JoinPath(selfDir, L"config\\bsi_dualsense.ini"))) {
        return selfDir;
    }
    const std::wstring parent = ParentDir(selfDir);
    if (!parent.empty() &&
        (FileExists(JoinPath(parent, L"scripts\\install.ps1")) ||
         FileExists(JoinPath(parent, L"config\\bsi_dualsense.ini")))) {
        return parent;
    }
    return selfDir;
}

std::wstring DetectGameBinDir() {
    const auto steamRoots = CollectSteamRoots();
    for (const auto& root : steamRoots) {
        const std::wstring cand = JoinPath(root, L"steamapps\\common\\BioShock Infinite\\Binaries\\Win32");
        if (FileExists(JoinPath(cand, L"BioShockInfinite.exe"))) {
            return cand;
        }
    }
    // Check if EXE was placed directly beside BioShockInfinite.exe
    const std::wstring selfDir = GetSelfDirectory();
    if (FileExists(JoinPath(selfDir, L"BioShockInfinite.exe"))) {
        return selfDir;
    }
    return L"D:\\SteamLibrary\\steamapps\\common\\BioShock Infinite\\Binaries\\Win32";
}

std::wstring DetectDsxExePath() {
    // 1. Check running DSX.exe first
    const uint32_t pid = FindProcessPidByName(L"DSX.exe");
    if (pid != 0) {
        HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (proc) {
            wchar_t img[MAX_PATH * 2] = {};
            DWORD len = MAX_PATH * 2;
            if (QueryFullProcessImageNameW(proc, 0, img, &len)) {
                CloseHandle(proc);
                return std::wstring(img, len);
            }
            CloseHandle(proc);
        }
    }

    // 2. Scan Steam libraries
    const auto steamRoots = CollectSteamRoots();
    const wchar_t* rels[] = {
        L"steamapps\\common\\DSX\\Main_v3_Beta\\DSX.exe",
        L"steamapps\\common\\DSX\\DSX.exe",
    };
    for (const auto& root : steamRoots) {
        for (const wchar_t* rel : rels) {
            const std::wstring cand = JoinPath(root, rel);
            if (FileExists(cand)) return cand;
        }
    }
    return L"D:\\SteamLibrary\\steamapps\\common\\DSX\\Main_v3_Beta\\DSX.exe";
}

std::wstring GetDefaultLogPath() {
    wchar_t localAppData[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH) > 0) {
        return JoinPath(localAppData, L"BSIDualSense\\bsi_dualsense.log");
    }
    return L"bsi_dualsense.log";
}

uint32_t FindProcessPidByName(const wchar_t* exeName) {
    if (!exeName || !exeName[0]) return 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    uint32_t found = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exeName) == 0) {
                found = pe.th32ProcessID;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

bool IsProcessAlive(uint32_t pid) {
    if (pid == 0) return false;
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h) return false;
    const bool alive = (WaitForSingleObject(h, 0) == WAIT_TIMEOUT);
    CloseHandle(h);
    return alive;
}

DeployStatus InspectDeployStatus(const std::wstring& gameBinDir, const std::wstring& projectRoot) {
    DeployStatus st{};
    st.portablePackage = FileExists(JoinPath(projectRoot, L"SHA256SUMS.txt")) ||
                         !FileExists(JoinPath(projectRoot, L"scripts\\build.ps1"));
    st.gameDirValid = !gameBinDir.empty() && FileExists(JoinPath(gameBinDir, L"BioShockInfinite.exe"));
    if (st.gameDirValid) {
        st.gameBuildMatched = MatchesSupportedGame(JoinPath(gameBinDir, L"BioShockInfinite.exe"));
        const auto receipt = JoinPath(gameBinDir, L".BSIDualSense.install.json");
        std::ifstream record(receipt.c_str(), std::ios::binary | std::ios::ate);
        if (record && record.tellg() > 0 && record.tellg() <= 65536) {
            std::string data(static_cast<size_t>(record.tellg()), '\0');
            record.seekg(0);
            if (record.read(data.data(), static_cast<std::streamsize>(data.size())) &&
                data.find("BSIDualSense-2") != std::string::npos) {
                st.installedVersion = ReceiptVersion(data, "version");
                st.previousVersion = ReceiptVersion(data, "previousVersion");
            }
        }
        st.deploymentPending = MayExist(JoinPath(gameBinDir, L".BSIDualSense.pending"));
        st.deploymentLocked = MayExist(JoinPath(gameBinDir, L".BSIDualSense.lock"));
        const auto proxy = JoinPath(gameBinDir, L"xinput1_3.dll");
        if (MayExist(proxy)) {
            st.modProxyInstalled = !st.deploymentLocked && IsProjectProxy(proxy);
            st.unknownProxy = !st.deploymentLocked && !st.modProxyInstalled;
        }
        st.modCoreInstalled = FileExists(JoinPath(gameBinDir, L"BSIDualSense.dll"));
        st.modWatchdogInstalled = FileExists(JoinPath(gameBinDir, L"BSIDualSenseWatchdog.exe"));
        st.modConfigInstalled = FileExists(JoinPath(gameBinDir, L"bsi_dualsense.ini"));
        st.hasProxyBackup = FileExists(JoinPath(gameBinDir, L"xinput1_3.dll.bak"));
        st.hasDinput8Mod = FileExists(JoinPath(gameBinDir, L"dinput8.dll"));
    }

    const std::wstring buildDir = JoinPath(projectRoot, L"build");
    const std::wstring buildCore = JoinPath(buildDir, L"BSIDualSense.dll");
    const std::wstring buildProxy = JoinPath(buildDir, L"xinput1_3.dll");
    const std::wstring buildWd = JoinPath(buildDir, L"BSIDualSenseWatchdog.exe");
    st.buildArtifactsReady = FileExists(buildCore) && FileExists(buildProxy) && FileExists(buildWd);

    if (!st.installedVersion.empty()) {
        st.deployedOutOfDate = st.installedVersion != BSI_VERSION;
    } else if (st.buildArtifactsReady && st.modCoreInstalled) {
        uint64_t bWt = 0, bSz = 0, dWt = 0, dSz = 0;
        if (QueryFileInfo(buildCore, bWt, bSz) &&
            QueryFileInfo(JoinPath(gameBinDir, L"BSIDualSense.dll"), dWt, dSz)) {
            if (bSz != dSz || bWt > dWt + 10000000ULL) {
                st.deployedOutOfDate = true;
            }
        }
    }
    return st;
}

ActionResult InstallOrUpdateMod(const std::wstring& gameBinDir,
                                const std::wstring& projectRoot,
                                bool preserveConfig, bool allowProxyTakeover) {
    ActionResult res{};
    if (gameBinDir.empty() || !FileExists(JoinPath(gameBinDir, L"BioShockInfinite.exe"))) {
        res.summary = "未在目标目录找到 BioShockInfinite.exe，请先选择正确的 Win32 目录。";
        return res;
    }

    auto args = L"-GameBinDir " + QuoteArgument(gameBinDir);
    if (preserveConfig) args += L" -PreserveConfig";
    if (!allowProxyTakeover) args += L" -NoProxyTakeover";
    return RunProjectScript(projectRoot, L"install.ps1", args,
                            "Mod 安装或更新完成，备份详情见脚本输出。",
                            "安装脚本返回错误，请查看下方输出详情。");
}

ActionResult UninstallMod(const std::wstring& gameBinDir, const std::wstring& projectRoot) {
    if (gameBinDir.empty() || !FileExists(JoinPath(gameBinDir, L"BioShockInfinite.exe"))) {
        return {false, -1, "未在目标目录找到 BioShockInfinite.exe。", {}};
    }
    return RunProjectScript(projectRoot, L"uninstall.ps1", L"-GameBinDir " + QuoteArgument(gameBinDir),
                            "卸载脚本执行完成，详情见脚本输出。", "卸载脚本返回错误，请查看详情。");
}

ActionResult LaunchDsxIfNeeded(const std::wstring& dsxExePath) {
    ActionResult res{};
    if (FindProcessPidByName(L"DSX.exe") != 0) {
        res.ok = true;
        res.summary = "DSX 已在后台运行。";
        return res;
    }
    if (!FileExists(dsxExePath)) {
        res.ok = false;
        res.summary = "未找到 DSX.exe，请在路径栏确认 DSX 安装位置（若使用 Direct HID 可忽略）。";
        return res;
    }
    const std::wstring dsxDir = ParentDir(dsxExePath);
    const HINSTANCE hi = ShellExecuteW(nullptr, L"open", dsxExePath.c_str(), nullptr, dsxDir.c_str(), SW_SHOWMINNOACTIVE);
    if (reinterpret_cast<INT_PTR>(hi) <= 32) {
        res.ok = false;
        res.summary = "启动 DSX.exe 失败。";
        return res;
    }
    res.ok = true;
    res.summary = "已后台最小化启动 DSX。";
    return res;
}

ActionResult LaunchGameViaSteam(const std::wstring& gameBinDir,
                                const std::wstring& dsxExePath,
                                const std::wstring& projectRoot,
                                bool autoStartDsx) {
    ActionResult res{};
    const auto status = InspectDeployStatus(gameBinDir, projectRoot);
    if (!status.gameDirValid) {
        return {false, -1, "请先确认正确的游戏 Win32 目录。", {}};
    }
    if (!status.CanLaunch()) {
        return {false, -1, "请先在「启动与部署」确认代理和部署状态，再启动游戏。", {}};
    }
    if (!status.IsFullyInstalled()) {
        auto ins = InstallOrUpdateMod(gameBinDir, projectRoot, true, false);
        if (!ins.ok) return ins;
        res.detailLog += ins.detailLog;
    }

    const auto verified = CheckInstallation(gameBinDir, projectRoot);
    if (!verified.ok) return verified;

    // 2. Optionally launch DSX minimized first
    if (autoStartDsx && FindProcessPidByName(L"DSX.exe") == 0 && FileExists(dsxExePath)) {
        auto dsx = LaunchDsxIfNeeded(dsxExePath);
        if (dsx.ok) {
            Sleep(1500);
        }
    }

    // 3. Launch BioShock Infinite: Legacy Edition via Steam protocol
    if (!InspectDeployStatus(gameBinDir, projectRoot).IsFullyInstalled()) {
        return {false, -1, "部署尚未完成或代理已变更。请检查目录后重试。", {}};
    }
    const HINSTANCE hi = ShellExecuteW(nullptr, L"open", L"steam://rungameid/8870", nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(hi) <= 32) {
        res.ok = false;
        res.summary = "调用 steam://rungameid/8870 失败，请确认 Steam 已安装。";
        return res;
    }
    res.ok = true;
    res.exitCode = 0;
    res.summary = "已向 Steam 发出启动请求，等待游戏进程。";
    return res;
}

ActionResult RollbackMod(const std::wstring& gameBinDir, const std::wstring& projectRoot) {
    if (gameBinDir.empty()) return {false, -1, "请先指定游戏目录。", {}};
    return RunProjectScript(projectRoot, L"rollback.ps1", L"-GameBinDir " + QuoteArgument(gameBinDir),
                            "已回滚到上一个版本，保留当前配置。", "回滚失败，请查看操作记录。");
}

ActionResult CheckInstallation(const std::wstring& gameBinDir, const std::wstring& projectRoot) {
    if (gameBinDir.empty()) return {false, -1, "请先指定游戏目录。", {}};
    return RunProjectScript(projectRoot, L"launch.ps1", L"-VerifyOnly -GameBinDir " + QuoteArgument(gameBinDir),
                            "安装检查通过。", "安装检查未通过，请查看操作记录。");
}

ActionResult CheckPackage(const std::wstring& projectRoot) {
    return RunProjectScript(projectRoot, L"verify.ps1", L"", "发行包文件校验通过。", "发行包文件不完整或已变更。");
}

ActionResult RunAutomatedTestSuite(const std::wstring& projectRoot, bool hardware) {
    return RunProjectScript(projectRoot, L"Run_Tests.ps1", hardware ? L"-Hardware" : L"-Offline",
                            hardware ? "实机通信测试通过。" : "离线测试通过。", "测试未通过，请查看输出日志。");
}

bool ReadLogTail(const std::wstring& logPath, size_t maxLines, std::vector<std::string>& outLines, uint64_t* outFileSize) {
    outLines.clear();
    if (outFileSize) *outFileSize = 0;

    HANDLE h = CreateFileW(logPath.c_str(),
                           GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr,
                           OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER li{};
    if (!GetFileSizeEx(h, &li)) {
        CloseHandle(h);
        return false;
    }
    const uint64_t fileSize = static_cast<uint64_t>(li.QuadPart);
    if (outFileSize) *outFileSize = fileSize;

    // Read up to the last 256 KB so huge debug logs never slow down GUI
    const uint64_t kMaxRead = 256ULL * 1024ULL;
    const uint64_t offset = (fileSize > kMaxRead) ? (fileSize - kMaxRead) : 0ULL;
    if (offset > 0) {
        LARGE_INTEGER pos{};
        pos.QuadPart = static_cast<LONGLONG>(offset);
        SetFilePointerEx(h, pos, nullptr, FILE_BEGIN);
    }

    const size_t toRead = static_cast<size_t>(fileSize - offset);
    std::string buf(toRead, '\0');
    DWORD got = 0;
    if (toRead > 0) {
        ReadFile(h, buf.data(), static_cast<DWORD>(toRead), &got, nullptr);
        buf.resize(got);
    }
    CloseHandle(h);

    std::istringstream iss(buf);
    std::string line;
    bool skipFirstPartial = (offset > 0);
    while (std::getline(iss, line)) {
        if (skipFirstPartial) {
            skipFirstPartial = false;
            continue;
        }
        if (!line.empty() && line.back() == '\r') line.pop_back();
        outLines.push_back(std::move(line));
    }
    if (outLines.size() > maxLines) {
        outLines.erase(outLines.begin(), outLines.end() - static_cast<std::ptrdiff_t>(maxLines));
    }
    return true;
}

std::wstring BrowseForFolder(HWND owner, const wchar_t* title, const std::wstring& initialDir) {
    std::wstring result;
    IFileOpenDialog* dlg = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg));
    if (FAILED(hr) || !dlg) return result;

    DWORD opts = 0;
    if (SUCCEEDED(dlg->GetOptions(&opts))) {
        dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    }
    if (title) dlg->SetTitle(title);

    if (!initialDir.empty() && DirExists(initialDir)) {
        IShellItem* initItem = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(initialDir.c_str(), nullptr, IID_PPV_ARGS(&initItem))) && initItem) {
            dlg->SetFolder(initItem);
            initItem->Release();
        }
    }

    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                result.assign(path);
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dlg->Release();
    return result;
}

void OpenPathInExplorer(const std::wstring& path) {
    if (path.empty()) return;
    ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

bool CopyUtf8ToClipboard(HWND owner, const std::string& text) {
    const std::wstring w = Utf8ToWide(text);
    if (w.empty()) return false;
    const size_t bytes = (w.size() + 1) * sizeof(wchar_t);
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!hg) return false;
    bool copied = false;
    if (void* dst = GlobalLock(hg)) {
        std::memcpy(dst, w.c_str(), bytes);
        GlobalUnlock(hg);
        if (OpenClipboard(owner)) {
            copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, hg);
            CloseClipboard();
        }
    }
    if (!copied) GlobalFree(hg);
    return copied;
}

} // namespace bsi_gui
