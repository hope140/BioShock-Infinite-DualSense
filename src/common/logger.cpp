#include "common/logger.h"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <mutex>

namespace bsi_ds::log {
namespace {

std::mutex g_mtx;
FILE* g_file = nullptr;
std::atomic<int> g_level{2};
std::wstring g_dataDir;
uint64_t g_startMs = 0;

void WriteLine(int reqLevel, const char* tag, const char* fmt, va_list ap) {
    if (g_level.load(std::memory_order_relaxed) < reqLevel) return;
    char msg[1536];
    _vsnprintf_s(msg, sizeof(msg), _TRUNCATE, fmt, ap);

    const uint64_t elapsed = GetTickCount64() - g_startMs;
    const unsigned long sec = static_cast<unsigned long>(elapsed / 1000);
    const unsigned long ms = static_cast<unsigned long>(elapsed % 1000);

    std::lock_guard<std::mutex> lock(g_mtx);
    if (g_file) {
        std::fprintf(g_file, "[%05lu.%03lu][%s][T%05lu] %s\n",
                     sec, ms, tag, static_cast<unsigned long>(GetCurrentThreadId()), msg);
        std::fflush(g_file);
    }
}

} // namespace

std::wstring DataDir() {
    std::lock_guard<std::mutex> lock(g_mtx);
    if (!g_dataDir.empty()) return g_dataDir;
    wchar_t buf[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH) > 0) {
        g_dataDir = std::wstring(buf) + L"\\BSIDualSense";
        CreateDirectoryW(g_dataDir.c_str(), nullptr);
    } else {
        g_dataDir = L".";
    }
    return g_dataDir;
}

void Init(const wchar_t* fileName, int level) {
    g_level.store(level, std::memory_order_relaxed);
    g_startMs = GetTickCount64();
    std::wstring dir = DataDir();
    std::lock_guard<std::mutex> lock(g_mtx);
    if (g_file) return;
    std::wstring full = dir + L"\\" + (fileName ? fileName : L"bsi_dualsense.log");
    std::wstring prev = full + L".prev";
    MoveFileExW(full.c_str(), prev.c_str(), MOVEFILE_REPLACE_EXISTING);
    g_file = _wfsopen(full.c_str(), L"w", _SH_DENYWR);
}

void SetLevel(int level) {
    g_level.store(level, std::memory_order_relaxed);
}

void Shutdown() {
    std::lock_guard<std::mutex> lock(g_mtx);
    if (g_file) {
        std::fflush(g_file);
        std::fclose(g_file);
        g_file = nullptr;
    }
}

void Error(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    WriteLine(1, "ERR", fmt, ap);
    va_end(ap);
}

void Info(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    WriteLine(2, "INF", fmt, ap);
    va_end(ap);
}

void Debug(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    WriteLine(3, "DBG", fmt, ap);
    va_end(ap);
}

} // namespace bsi_ds::log
