#pragma once

// The guard checks use only private files under a newly created temporary
// directory. No real game directory, project template or device is opened.
void TestConfigGuard() {
    using namespace bsi_gui;
    using Result = ConfigSaveResult;
    g_currentSuite = "Config version conflicts, recovery, deployment lock and template privacy";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    std::wstring root(32768, L'\0');
    const auto len = GetTempPathW(static_cast<DWORD>(root.size()), root.data());
    CHECK(len && len < root.size());
    if (!len || len >= root.size()) return;
    root.resize(len);
    root += L"BSI-Guard-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    const bool created = CreateDirectoryW(root.c_str(), nullptr) != FALSE;
    CHECK(created);
    if (!created) return;
    const auto game = root + L"\\bsi_dualsense.ini";
    const auto repo = root + L"\\source.ini";
    const auto lock = root + L"\\.BSIDualSense.lock";
    const auto pending = root + L"\\.BSIDualSense.pending";
    const auto templateLock = root + L"\\.BSIDualSense.template.tmp";

    auto write = [&](const std::wstring& path, const std::string& bytes, const FILETIME* stamp = nullptr) {
        HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(file != INVALID_HANDLE_VALUE);
        if (file == INVALID_HANDLE_VALUE) return;
        DWORD count = 0;
        CHECK(WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) && count == bytes.size());
        if (stamp) CHECK(SetFileTime(file, nullptr, nullptr, stamp));
        CloseHandle(file);
    };
    auto read = [&](const std::wstring& path) {
        std::string bytes(16384, '\0');
        HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(file != INVALID_HANDLE_VALUE);
        if (file == INVALID_HANDLE_VALUE) return std::string{};
        DWORD count = 0;
        CHECK(ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr));
        CloseHandle(file);
        bytes.resize(count);
        return bytes;
    };

    const std::string defaults = "; public template\r\nenabled = 1\r\n";
    write(repo, defaults);
    ConfigGuard guard, peer, share;
    bsi_ds::ModConfig values{}, other{}, prior{};
    CHECK(!guard.HasPrevious() && !guard.Previous(prior));
    CHECK(guard.Save(values, true) == Result::Unreadable);
    CHECK(guard.Load(game, repo, values) && values.enabled);
    CHECK(share.Load(repo, L"", other, true));
    CHECK(GetFileAttributesW(game.c_str()) == INVALID_FILE_ATTRIBUTES);

    // An externally created file must be retained, even on an unsolicited force request.
    write(game, "; new file\r\nenabled = 0\r\n");
    CHECK(guard.Save(values, true) == Result::Conflict);
    CHECK(read(game) == "; new file\r\nenabled = 0\r\n");
    write(game, "; newer file\r\nenabled = 0\r\nlog_level = 3\r\n");
    CHECK(guard.Save(values, true) == Result::Conflict);
    CHECK(!guard.HasPrevious() && read(game).starts_with("; newer file"));
    values.preferredDevice = "AA1122334455";
    values.nativeSlotIsDualSense = true;
    CHECK(guard.Save(values, true) == Result::Saved);
    CHECK(guard.HasPrevious() && guard.Previous(prior) && !prior.enabled && prior.logLevel == 3);
    CHECK(read(game).starts_with("; newer file") && read(game).find(values.preferredDevice) != std::string::npos);
    CHECK(read(repo) == defaults);
    CHECK(guard.Save(values) == Result::Saved); // baseline describes the file actually published
    CHECK(guard.Previous(prior) && prior.logLevel == 3); // a no-op cannot lose the previous settings
    CHECK(guard.Save(prior) == Result::Saved);
    CHECK(bsi_ds::LoadConfigFromFile(game, other) && other == prior);
    CHECK(guard.Previous(other) && other == values);

    // The template has its own version and only receives shareable fields.
    write(repo, "; keep my change\r\nenabled = 0\r\n");
    CHECK(share.Save(values) == Result::Conflict);
    CHECK(share.Save(values, true) == Result::Saved);
    CHECK(read(repo).starts_with("; keep my change") && read(repo).find(values.preferredDevice) == std::string::npos);
    CHECK(bsi_ds::LoadConfigFromFile(repo, other) && other.enabled && other.preferredDevice.empty() &&
          !other.nativeSlotIsDualSense);

    // Edit the same file in place with the same size and restored timestamp.
    write(game, "enabled = 1\r\n");
    WIN32_FILE_ATTRIBUTE_DATA attrs{};
    CHECK(GetFileAttributesExW(game.c_str(), GetFileExInfoStandard, &attrs));
    CHECK(guard.Load(game, repo, values) && values.enabled);
    write(game, "enabled = 0\r\n", &attrs.ftLastWriteTime);
    CHECK(guard.Save(values) == Result::Conflict);
    CHECK(read(game) == "enabled = 0\r\n");
    CHECK(DeleteFileW(game.c_str()));
    CHECK(guard.Save(values, true) == Result::Conflict);
    CHECK(GetFileAttributesW(game.c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(guard.Save(values, true) == Result::Saved);
    CHECK(guard.Load(game, repo, values) && peer.Load(game, repo, other));
    values.enabled = !values.enabled;
    CHECK(guard.Save(values) == Result::Saved);
    CHECK(peer.Save(other) == Result::Conflict);
    CHECK(bsi_ds::LoadConfigFromFile(game, prior) && prior == values);

    // Neither confirmation nor a valid template bypasses a failed disk read.
    HANDLE exclusive = CreateFileW(game.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(exclusive != INVALID_HANDLE_VALUE);
    if (exclusive != INVALID_HANDLE_VALUE) {
        CHECK(guard.Save(values, true) == Result::Unreadable);
        CHECK(!peer.Load(game, repo, other));
        CloseHandle(exclusive);
        CHECK(peer.Save(other, true) == Result::Unreadable);
    }
    write(game, "");
    CHECK(guard.Save(values, true) == Result::Unreadable);
    CHECK(!guard.Load(game, repo, other) && read(game).empty());
    write(game, "; no valid keys\r\n");
    CHECK(!guard.Load(game, repo, other));
    CHECK(guard.Save(values, true) == Result::Unreadable);
    CHECK(DeleteFileW(game.c_str()));
    CHECK(guard.Load(game, repo, values) && values.enabled);
    CHECK(guard.Save(values) == Result::Saved);
    const auto intact = read(game);
    CHECK(CreateDirectoryW(pending.c_str(), nullptr));
    CHECK(guard.Save(values) == Result::Busy);
    CHECK(RemoveDirectoryW(pending.c_str()));
    write(lock, "someone else");
    CHECK(guard.Save(values) == Result::Busy && read(lock) == "someone else");
    CHECK(DeleteFileW(lock.c_str()));
    write(templateLock, "other editor");
    CHECK(share.Save(values) == Result::Busy && read(templateLock) == "other editor");
    CHECK(guard.Save(values) == Result::Saved); // independent destinations
    CHECK(DeleteFileW(templateLock.c_str()));

    // A reader denying delete allows inspection, but prevents publication.
    HANDLE reader = CreateFileW(game.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(reader != INVALID_HANDLE_VALUE);
    if (reader != INVALID_HANDLE_VALUE) {
        values.logLevel = 1;
        CHECK(guard.Save(values) == Result::Failed);
        CloseHandle(reader);
        CHECK(read(game) == intact);
        CHECK(guard.Save(values) == Result::Saved);
    }
    CHECK(GetFileAttributesW(lock.c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(DeleteFileW(game.c_str()));
    CHECK(DeleteFileW(repo.c_str()));
    CHECK(RemoveDirectoryW(root.c_str())); // also proves no scratch files leaked
}
