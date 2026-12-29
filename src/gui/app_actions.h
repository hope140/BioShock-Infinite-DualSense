#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct HWND__;
using HWND = HWND__*;

namespace bsi_gui {

struct DeployStatus {
    bool gameDirValid = false;
    bool modProxyInstalled = false;
    bool unknownProxy = false;
    bool deploymentPending = false;
    bool deploymentLocked = false;
    bool modCoreInstalled = false;
    bool modWatchdogInstalled = false;
    bool modConfigInstalled = false;
    bool hasProxyBackup = false;
    bool hasDinput8Mod = false;
    bool buildArtifactsReady = false;
    bool deployedOutOfDate = false;
    bool gameBuildMatched = false;
    bool portablePackage = false;
    std::string installedVersion;
    std::string previousVersion;
    bool CanRollback() const { return CanLaunch() && !previousVersion.empty() && modProxyInstalled; }

    bool CanLaunch() const {
        return gameDirValid && !deploymentLocked && !deploymentPending && !unknownProxy;
    }

    bool IsFullyInstalled() const {
        return CanLaunch() && modProxyInstalled && modCoreInstalled && modWatchdogInstalled && modConfigInstalled;
    }
};

struct ActionResult {
    bool ok = false;
    int exitCode = 0;
    std::string summary;
    std::string detailLog;
};

std::wstring Utf8ToWide(const std::string& utf8);
std::string WideToUtf8(const std::wstring& wide);

std::wstring GetSelfDirectory();
std::wstring ResolveProjectRoot();
std::wstring DetectGameBinDir();
std::wstring DetectDsxExePath();
std::wstring GetDefaultLogPath();

uint32_t FindProcessPidByName(const wchar_t* exeName);
bool IsProcessAlive(uint32_t pid);

DeployStatus InspectDeployStatus(const std::wstring& gameBinDir, const std::wstring& projectRoot);

// Actions (blocking; invoke from a background worker thread so GUI never freezes)
ActionResult InstallOrUpdateMod(const std::wstring& gameBinDir,
                                const std::wstring& projectRoot,
                                bool preserveConfig, bool allowProxyTakeover);
ActionResult UninstallMod(const std::wstring& gameBinDir,
                          const std::wstring& projectRoot);
ActionResult LaunchDsxIfNeeded(const std::wstring& dsxExePath);
ActionResult LaunchGameViaSteam(const std::wstring& gameBinDir,
                                const std::wstring& dsxExePath,
                                const std::wstring& projectRoot,
                                bool autoStartDsx);
ActionResult RunAutomatedTestSuite(const std::wstring& projectRoot, bool hardware = false);
ActionResult RollbackMod(const std::wstring& gameBinDir, const std::wstring& projectRoot);
ActionResult CheckInstallation(const std::wstring& gameBinDir, const std::wstring& projectRoot);
ActionResult CheckPackage(const std::wstring& projectRoot);

bool ReadLogTail(const std::wstring& logPath, size_t maxLines, std::vector<std::string>& outLines, uint64_t* outFileSize = nullptr);

std::wstring BrowseForFolder(HWND owner, const wchar_t* title, const std::wstring& initialDir);
void OpenPathInExplorer(const std::wstring& path);
bool CopyUtf8ToClipboard(HWND owner, const std::string& text);

} // namespace bsi_gui
