#pragma once

#include <cstdarg>
#include <string>

namespace bsi_ds::log {

void Init(const wchar_t* fileName = L"bsi_dualsense.log", int level = 2);
void SetLevel(int level);
void Shutdown();
std::wstring DataDir();

void Error(const char* fmt, ...);
void Info(const char* fmt, ...);
void Debug(const char* fmt, ...);

} // namespace bsi_ds::log
