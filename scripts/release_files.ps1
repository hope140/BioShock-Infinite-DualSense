# Paths relative to the archive root. Keep source, user data, backups and logs out.
function Get-BsiReleaseFileList {
    'VERSION'
    'README.md'
    'LICENSE'
    'THIRD_PARTY_NOTICES.md'
    'docs/USAGE.md'
    'docs/CONFIGURATION.md'
    'third_party/minhook/LICENSE.txt'
    'third_party/minhook/AUTHORS.txt'
    'third_party/imgui/LICENSE.txt'
    'BSIDualSenseControl.exe'
    'build/BSIDualSense.dll'
    'build/xinput1_3.dll'
    'build/BSIDualSenseWatchdog.exe'
    'build/bsi_dualsense_tests.exe'
    'config/bsi_dualsense.ini'
    'Launch_BioShock_DualSense.bat'
    'Toggle_Mod.bat'
    'Uninstall_Mod.bat'
    'Test_Offline.bat'
    foreach ($script in 'install','rollback','uninstall','toggle','launch','verify','release_files','Run_Tests','steam_paths','deployment') {
        "scripts/$script.ps1"
    }
}
