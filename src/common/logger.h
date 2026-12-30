#pragma once

#include <cstdarg>
#include <string>
#include <thread>

namespace bsi_ds::log {

// Owned by RunWorker. On cooperative unload the worker drains and joins the
// writer. On process exit no joinable static thread is destroyed by the loader.
class Session {
public:
    Session(const wchar_t* fileName, int level);
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
private:
    std::thread writer_;
};

void SetLevel(int level);
std::wstring DataDir();

void Error(const char* fmt, ...);
void Info(const char* fmt, ...);
void Debug(const char* fmt, ...);

} // namespace bsi_ds::log
