#include "common/logger.h"
#include "common/feedback_clock.h"

#include <windows.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

namespace bsi_ds::log {
namespace {

constexpr size_t kQueueCap = 256;

struct LogEntry {
    unsigned long sec = 0;
    unsigned long ms = 0;
    unsigned long tid = 0;
    char tag[4]{};
    char msg[1536]{};
};

std::mutex g_mtx;
std::condition_variable g_cv;
FILE* g_file = nullptr;
std::atomic<int> g_level{2};
std::atomic<bool> g_active{false};
std::wstring g_dataDir;
uint64_t g_startMs = 0;

std::array<LogEntry, kQueueCap> g_ring{};
size_t g_head = 0;
size_t g_tail = 0;
size_t g_count = 0;
bool g_stopping = false;

void FlushBatchLocked(std::unique_lock<std::mutex>& lock) {
    // Drain all pending entries without holding g_mtx during disk I/O!
    LogEntry local[16];
    while (g_count > 0 && g_file) {
        size_t n = 0;
        while (n < std::size(local) && g_count > 0) {
            local[n++] = g_ring[g_head];
            g_head = (g_head + 1) % kQueueCap;
            --g_count;
        }
        FILE* f = g_file;
        lock.unlock();
        for (size_t i = 0; i < n; ++i) {
            std::fprintf(f, "[%05lu.%03lu][%s][T%05lu] %s\n",
                         local[i].sec, local[i].ms, local[i].tag, local[i].tid, local[i].msg);
        }
        std::fflush(f);
        lock.lock();
    }
}

void WriterLoop() {
    std::unique_lock<std::mutex> lock(g_mtx);
    for (;;) {
        g_cv.wait(lock, [] { return g_count > 0 || g_stopping; });
        FlushBatchLocked(lock);
        if (g_stopping && g_count == 0) break;
    }
}

void WriteLine(int reqLevel, const char* tag, const char* fmt, va_list ap) {
    if (!g_active.load(std::memory_order_acquire) ||
        g_level.load(std::memory_order_relaxed) < reqLevel) return;

    LogEntry entry{};
    const uint64_t elapsed = FeedbackNowMs() - g_startMs;
    entry.sec = static_cast<unsigned long>(elapsed / 1000);
    entry.ms = static_cast<unsigned long>(elapsed % 1000);
    entry.tid = static_cast<unsigned long>(GetCurrentThreadId());
    strncpy_s(entry.tag, sizeof(entry.tag), tag ? tag : "INF", _TRUNCATE);
    _vsnprintf_s(entry.msg, sizeof(entry.msg), _TRUNCATE, fmt, ap);

    bool notify = false;
    {
        std::lock_guard<std::mutex> lock(g_mtx);
        if (!g_file || g_stopping) return;
        if (g_count == kQueueCap) {
            // Overwrite oldest entry rather than blocking the 180Hz game thread on disk I/O.
            g_head = (g_head + 1) % kQueueCap;
            --g_count;
        }
        g_ring[g_tail] = entry;
        g_tail = (g_tail + 1) % kQueueCap;
        ++g_count;
        notify = (g_count == 1);
    }
    if (notify) g_cv.notify_one();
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

Session::Session(const wchar_t* fileName, int level) {
    std::wstring dir = DataDir();
    std::lock_guard<std::mutex> lock(g_mtx);
    if (g_file) return;
    SetLevel(level);
    g_startMs = FeedbackNowMs();
    std::wstring full = dir + L"\\" + (fileName ? fileName : L"bsi_dualsense.log");
    std::wstring prev = full + L".prev";
    MoveFileExW(full.c_str(), prev.c_str(), MOVEFILE_REPLACE_EXISTING);
    g_file = _wfsopen(full.c_str(), L"w", _SH_DENYWR);
    if (!g_file) return;
    g_head = g_tail = g_count = 0;
    g_stopping = false;
    g_active.store(true, std::memory_order_release);
    try {
        writer_ = std::thread(WriterLoop);
    } catch (...) {
        g_active.store(false, std::memory_order_release);
        std::fclose(g_file);
        g_file = nullptr;
    }
}

void SetLevel(int level) {
    g_level.store(level, std::memory_order_relaxed);
}

Session::~Session() {
    if (!writer_.joinable()) return;
    {
        std::lock_guard<std::mutex> lock(g_mtx);
        g_active.store(false, std::memory_order_release);
        g_stopping = true;
    }
    g_cv.notify_all();
    writer_.join();
    std::lock_guard<std::mutex> lock(g_mtx);
    if (g_file) {
        std::fflush(g_file);
        std::fclose(g_file);
        g_file = nullptr;
    }
    g_head = g_tail = g_count = 0;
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
