#include "gui/config_guard.h"

#include <windows.h>
#include <atomic>
#include <utility>

namespace bsi_gui {
namespace {

class Handle {
public:
    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    HANDLE value = INVALID_HANDLE_VALUE;
};

void RemoveDeviceBinding(bsi_ds::ModConfig& cfg) {
    cfg.preferredDevice.clear();
    cfg.nativeSlotIsDualSense = false;
}

// Only a private sibling is written during rendering. Seed it with the exact
// destination bytes to retain that file's comments, encoding and unknown keys.
struct StagedIni {
    std::wstring path;
    ~StagedIni() { if (!path.empty()) DeleteFileW(path.c_str()); }

    bool Prepare(const std::wstring& target, const std::string& original, const bsi_ds::ModConfig& cfg) {
        static std::atomic<unsigned> serial{};
        const auto candidate = target + L".edit." + std::to_wstring(GetCurrentProcessId()) + L"." +
                               std::to_wstring(GetTickCount64()) + L"." +
                               std::to_wstring(serial.fetch_add(1, std::memory_order_relaxed)) + L".tmp";
        {
            Handle seed;
            seed.value = CreateFileW(candidate.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                     FILE_ATTRIBUTE_NORMAL, nullptr);
            if (seed.value == INVALID_HANDLE_VALUE) return false;
            path = candidate;
            DWORD count = 0;
            if (!original.empty() &&
                (!WriteFile(seed.value, original.data(), static_cast<DWORD>(original.size()), &count, nullptr) ||
                 count != original.size() || !FlushFileBuffers(seed.value))) return false;
        }
        return bsi_ds::SaveConfigToFile(path, cfg);
    }
};

uint64_t JoinWords(DWORD high, DWORD low) {
    return (static_cast<uint64_t>(high) << 32) | low;
}

} // namespace

const char* ConfigSaveMessage(ConfigSaveResult result) {
    switch (result) {
        case ConfigSaveResult::Saved: return "配置已保存。";
        case ConfigSaveResult::Conflict: return "配置文件已由其他程序修改、新建或删除。请重新读取，或确认覆盖当前版本。";
        case ConfigSaveResult::Unreadable: return "无法验证现有配置。请检查文件内容和读取权限，再重新读取。";
        case ConfigSaveResult::Busy: return "目录正在使用或部署尚未完成，已暂停写入。";
        case ConfigSaveResult::Failed: return "未能写入配置。请检查目录权限、可用空间和文件占用情况。";
    }
    return "保存未完成。";
}

bool ConfigGuard::Inspect(const std::wstring& path, Revision& revision, bsi_ds::ModConfig& values) {
    revision = {};
    Handle file;
    // Pin this version across the byte comparison and the normal parser's read.
    // Existing writers, directories and links cannot silently become save targets.
    file.value = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file.value == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;

    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file.value, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        info.nFileSizeHigh || info.nFileSizeLow > 1024 * 1024) return false;
    revision.exists = true;
    revision.volume = info.dwVolumeSerialNumber;
    revision.fileId = JoinWords(info.nFileIndexHigh, info.nFileIndexLow);
    revision.written = JoinWords(info.ftLastWriteTime.dwHighDateTime, info.ftLastWriteTime.dwLowDateTime);
    revision.content.resize(info.nFileSizeLow);
    DWORD read = 0;
    return !revision.content.empty() &&
           ReadFile(file.value, revision.content.data(), info.nFileSizeLow, &read, nullptr) &&
           read == info.nFileSizeLow && bsi_ds::LoadConfigFromFile(path, values);
}

bool ConfigGuard::Load(const std::wstring& target, const std::wstring& fallback,
                       bsi_ds::ModConfig& out, bool isTemplate) {
    *this = ConfigGuard{};
    if (target.empty()) return false;
    const auto length = GetFullPathNameW(target.c_str(), 0, nullptr, nullptr);
    if (!length) return false;
    std::wstring absolute(length, L'\0');
    const DWORD used = GetFullPathNameW(target.c_str(), length, absolute.data(), nullptr);
    if (!used || used >= length) return false;
    absolute.resize(used);
    if (!Inspect(absolute, baseline_, loaded_)) return false;
    if (!baseline_.exists) {
        if (fallback.empty() || isTemplate) return false;
        Revision source;
        if (!Inspect(fallback, source, loaded_) || !source.exists) return false;
    }
    if (isTemplate || !baseline_.exists) RemoveDeviceBinding(loaded_);
    template_ = isTemplate;
    target_ = std::move(absolute);
    out = loaded_;
    return true;
}

ConfigSaveResult ConfigGuard::Save(const bsi_ds::ModConfig& cfg, bool confirm) {
    using Result = ConfigSaveResult;
    auto observed = std::exchange(conflict_, std::nullopt);
    if (target_.empty()) return Result::Unreadable;
    // Serialize cooperating editors as well as the installer. A template has
    // its own delete-on-close lock and never touches a game's deployment lock.
    const auto folder = target_.substr(0, target_.find_last_of(L"\\/") + 1);
    const auto lockPath = folder + (template_ ? L".BSIDualSense.template.tmp" : L".BSIDualSense.lock");
    Handle lock;
    lock.value = CreateFileW(lockPath.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, 0, nullptr,
                             CREATE_NEW, FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (lock.value == INVALID_HANDLE_VALUE) {
        const auto err = GetLastError();
        return err == ERROR_FILE_EXISTS || err == ERROR_SHARING_VIOLATION ? Result::Busy : Result::Failed;
    }
    if (!template_ &&
        (GetFileAttributesW((folder + L".BSIDualSense.pending").c_str()) != INVALID_FILE_ATTRIBUTES ||
         GetLastError() != ERROR_FILE_NOT_FOUND)) return Result::Busy;

    const Revision& expected = confirm && observed ? *observed : baseline_;
    Revision current;
    bsi_ds::ModConfig original{};
    auto check = [&]() {
        if (!Inspect(target_, current, original)) return Result::Unreadable;
        if (current == expected) return Result::Saved;
        conflict_ = std::move(current);
        return Result::Conflict;
    };
    if (const auto verified = check(); verified != Result::Saved) return verified;

    auto candidate = cfg;
    if (template_) RemoveDeviceBinding(candidate);
    StagedIni stage;
    if (!stage.Prepare(target_, current.content, candidate)) return Result::Failed;
    Revision saved;
    bsi_ds::ModConfig values{};
    if (!Inspect(stage.path, saved, values) || !saved.exists) return Result::Failed;

    // Re-check after potentially slow disk I/O. A competing creation cannot
    // replace an initially absent file between the final check and the move.
    if (const auto verified = check(); verified != Result::Saved) return verified;
    const DWORD flags = MOVEFILE_WRITE_THROUGH | (expected.exists ? MOVEFILE_REPLACE_EXISTING : 0);
    if (!MoveFileExW(stage.path.c_str(), target_.c_str(), flags)) {
        const auto checked = check();
        return checked == Result::Saved ? Result::Failed : checked;
    }
    stage.path.clear();
    auto prior = current.exists ? original : loaded_;
    if (template_) RemoveDeviceBinding(prior);
    if (prior != values) previous_ = std::move(prior);
    loaded_ = std::move(values);
    baseline_ = std::move(saved);
    return Result::Saved;
}

bool ConfigGuard::Previous(bsi_ds::ModConfig& out) const {
    if (!previous_) return false;
    out = *previous_;
    return true;
}

} // namespace bsi_gui
