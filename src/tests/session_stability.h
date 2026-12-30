#pragma once

// A normal process exit does not call the optional cooperative shutdown
// export. Keep this child restricted to the disabled scratch fixture.
int RunExitHost() {
    using namespace bsi_ds;
    wchar_t file[MAX_PATH]{};
    const auto size = GetModuleFileNameW(nullptr, file, MAX_PATH);
    if (!size || size >= MAX_PATH) return 21;
    auto path = std::wstring(file);
    const auto dir = path.substr(0, path.find_last_of(L"\\/") + 1);
    if (dir.find(L"\\BSI-Test-") == std::wstring::npos) return 22;
    ModConfig cfg{};
    if (!LoadConfigFromFile(dir + L"bsi_dualsense.ini", cfg) || cfg.enabled || cfg.enableWatchdog ||
        cfg.enableDualSenseXInputBridge || cfg.usbAudioHaptics != UsbAudioHapticsMode::Off) return 23;
    if (!SetEnvironmentVariableW(L"LOCALAPPDATA", dir.c_str())) return 24;
    if (!LoadLibraryW((dir + L"BSIDualSense.dll").c_str())) return 25;
    TelemetryReader reader;
    LiveTelemetryData td{};
    const auto deadline = GetTickCount64() + 3000;
    const auto logPath = dir + L"BSIDualSense\\bsi_dualsense.log";
    while (GetTickCount64() < deadline) {
        WIN32_FILE_ATTRIBUTE_DATA log{};
        if (reader.TryConnect() && reader.Read(td) && td.gamePid == GetCurrentProcessId() &&
            !td.modEnabled && GetFileAttributesExW(logPath.c_str(), GetFileExInfoStandard, &log) &&
            log.nFileSizeLow > 0) return 0;
        Sleep(10);
    }
    return 26;
}

// Separate from --offline. Run in a scratch copy of the build so the log, INI
// and mock host have no interaction with a running game or the user's settings.
void TestIsolatedProcesses() {
    using namespace bsi_ds;
    std::wstring host(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, host.data(), static_cast<DWORD>(host.size()));
    CHECK(n && n < host.size());
    if (!n || n >= host.size()) return;
    host.resize(n);
    const auto dir = host.substr(0, host.find_last_of(L"\\/") + 1);
    if (dir.find(L"BSI-Test-") == std::wstring::npos) {
        CHECK(false && "Run via scripts/Test_Stability.ps1");
        return;
    }

    g_currentSuite = "Real watchdog and simulated UDP endpoint";
    MockDsxUdpServer server;
    const bool ready = server.Start() && server.Port() != 0;
    CHECK(ready);
    if (!ready) return;
    for (int scenario = 0; scenario < 3; ++scenario) {
        server.ClearPackets();
        PROCESS_INFORMATION pi{};
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        auto cmd = L"\"" + host + L"\" --sleep-dummy";
        const bool launched = CreateProcessW(host.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                                             CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi) != FALSE;
        CHECK(launched);
        if (!launched) return;
        CloseHandle(pi.hThread);
        WatchdogSession session;
        const bool started = session.Start(nullptr, pi.hProcess);
        CHECK(started);
        if (started) {
            ResetTarget target{};
            target.backend = ResetBackend::DsxUdp;
            target.controllerIndex = 0;
            target.udpPort = server.Port();
            strcpy_s(target.dsxMac, "AA:BB:CC:DD:EE:02");
            session.Publish(target);
            if (scenario != 2) {
                strcpy_s(target.dsxMac, "AA:BB:CC:DD:EE:01");
                session.Publish(target); // session follows changed target
            }
            if (scenario == 1) session.Publish({}); // clean, already reset
            CHECK(WaitForSingleObject(session.Child(), 80) == WAIT_TIMEOUT);
            CHECK(server.ReceivedPackets().empty());
        }
        CHECK(TerminateProcess(pi.hProcess, 9) != FALSE);
        CHECK(WaitForSingleObject(pi.hProcess, 3000) == WAIT_OBJECT_0);
        CloseHandle(pi.hProcess);
        if (!started) return;
        CHECK(WaitForSingleObject(session.Child(), 3000) == WAIT_OBJECT_0);
        DWORD result = STILL_ACTIVE;
        CHECK(GetExitCodeProcess(session.Child(), &result) && result == (scenario == 2 ? 1u : 0u));
        const auto packets = server.ReceivedPackets();
        size_t resets = 0;
        for (const auto& p : packets) if (p.find("\"type\":7") != std::string::npos) ++resets;
        CHECK(resets == (scenario == 0 ? 1u : 0u));
        if (scenario == 1) CHECK(packets.empty());
    }
    server.Stop();

    g_currentSuite = "Unrecognized host passthrough and explicit shutdown";
    HANDLE existing = OpenFileMappingW(FILE_MAP_READ, FALSE, kDefaultTelemetryShmName);
    if (existing) {
        CloseHandle(existing);
        CHECK(false && "Existing telemetry in use");
        return;
    }
    CHECK(SetEnvironmentVariableW(L"LOCALAPPDATA", dir.c_str()) != FALSE);
    const auto ini = dir + L"bsi_dualsense.ini";
    const auto module = dir + L"BSIDualSense.dll";
    ModConfig cfg{};
    cfg.enabled = false;
    cfg.enableDualSenseXInputBridge = false;
    cfg.usbAudioHaptics = UsbAudioHapticsMode::Off;
    cfg.enableWatchdog = false;
    if (!SaveConfigToFile(ini, cfg)) { CHECK(false); return; }
    {
        auto cmd = L"\"" + host + L"\" --offline-exit-host";
        PROCESS_INFORMATION pi{};
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        const bool launched = CreateProcessW(host.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                                              CREATE_NO_WINDOW, nullptr, dir.c_str(), &si, &pi) != FALSE;
        CHECK(launched);
        if (!launched) return;
        CloseHandle(pi.hThread);
        const DWORD result = WaitForSingleObject(pi.hProcess, 6000);
        CHECK(result == WAIT_OBJECT_0);
        if (result != WAIT_OBJECT_0) {
            TerminateProcess(pi.hProcess, 27);
            WaitForSingleObject(pi.hProcess, 2000);
        }
        DWORD code{};
        CHECK(GetExitCodeProcess(pi.hProcess, &code) && code == 0);
        std::printf("Direct DLL host exit: 0x%08lX\n", code);
        CloseHandle(pi.hProcess);
    }
    for (int run = 0; run < 2; ++run) {
        HMODULE dll = LoadLibraryW(module.c_str());
        CHECK(dll != nullptr);
        if (!dll) return;
        auto stop = reinterpret_cast<BOOL (WINAPI*)(DWORD)>(GetProcAddress(dll, "BSIDS_Shutdown"));
        CHECK(stop != nullptr);
        if (!stop) return;
        {
            TelemetryReader reader;
            LiveTelemetryData td{};
            const auto deadline = GetTickCount64() + 3000;
            while (GetTickCount64() < deadline) {
                if (reader.TryConnect() && reader.Read(td) && td.gamePid == GetCurrentProcessId()) break;
                Sleep(10);
            }
            CHECK(td.gamePid == GetCurrentProcessId());
            CHECK(!td.modEnabled && !td.buildVerified && !td.hooksInstalled && !td.controllerConnected);
            CHECK(!td.inputBridgeConnected && !td.vanillaRumbleSuppressed);
        }
        CHECK(stop(3000));
        CHECK(stop(0));
        CHECK(FreeLibrary(dll));
        CHECK(!GetModuleHandleW(L"BSIDualSense.dll"));
        cfg.enabled = true; // Second pass exercises the actual build mismatch exit.
        CHECK(SaveConfigToFile(ini, cfg));
    }
}
