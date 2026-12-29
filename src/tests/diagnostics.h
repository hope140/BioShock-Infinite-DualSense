#pragma once

void TestDiagnostics() {
    g_currentSuite = "Controller diagnostics and redaction";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());
    using namespace bsi_gui;
    DeployStatus deploy{};
    LiveTelemetryData td{};
    strcpy_s(td.audioEndpoint, "C:\\Users\\PRIVATE");
    strcpy_s(td.backendName, "11:22:33:44:55:66");
    td.gamePid = 3456789;
    td.failedWrites = 456;
    td.eventToAck = {2, 34, 123, 123};
    auto diagnose = [&](bool yielded, bool fresh) {
        return Diagnose(deploy, true, false, yielded, fresh, td, true, true).summary;
    };
    auto waiting = diagnose(true, false);
    CHECK(waiting.find("等待读取") != std::string::npos);
    CHECK(waiting.find("未连接") == std::string::npos);
    CHECK(waiting.find("456") == std::string::npos);
    CHECK(waiting.find("P95") == std::string::npos);
    CHECK(diagnose(false, false).find("静音或无音量") != std::string::npos);
    deploy.gameDirValid = deploy.gameBuildMatched = true;
    deploy.modCoreInstalled = deploy.modConfigInstalled = deploy.modProxyInstalled = deploy.modWatchdogInstalled = true;
    deploy.installedVersion = "PRIVATE";
    deploy.previousVersion = "1.2.3";
    CHECK(deploy.CanRollback());
    deploy.deploymentPending = true;
    CHECK(!deploy.CanRollback());
    CHECK(diagnose(false, false).find("中断待恢复") != std::string::npos);
    deploy.deploymentPending = false;
    td.padSource = 2;
    td.uncertainBinding = true;
    auto live = diagnose(true, true);
    CHECK(live.find("原版 XInput") != std::string::npos);
    CHECK(live.find("目标不明确") != std::string::npos);
    CHECK(live.find("静音") == std::string::npos);
    CHECK(live.find("456") != std::string::npos);
    CHECK(live.find("P95 123") != std::string::npos);
    CHECK(live.find("PRIVATE") == std::string::npos);
    CHECK(live.find("11:22") == std::string::npos);
    CHECK(live.find("3456789") == std::string::npos);
    td.inputAssigned = td.outputConfirmed = td.usesDirectAudioHaptics = true;
    td.uncertainBinding = false;
    live = diagnose(true, true);
    CHECK(live.find("原生已绑定") != std::string::npos);
    CHECK(live.find("写入成功") != std::string::npos);
    CHECK(live.find("端点就绪") != std::string::npos);
    td.modEnabled = td.buildVerified = td.inGameplay = td.playerAlive = 1;
    td.inMenu = 0;
    CHECK(diagnose(true, true).find("空手") != std::string::npos);
    td.inputLocked = 1;
    CHECK(diagnose(true, true).find("剧情或操作锁定") != std::string::npos);
    td.inLoading = 1;
    CHECK(diagnose(true, true).find("等待可操作") != std::string::npos);
}
