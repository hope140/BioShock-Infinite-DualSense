<#
.SYNOPSIS
    Toggles the BioShock Infinite: Legacy Edition DualSense Mod on or off (enabled = 1 / 0).
#>
[CmdletBinding()]
param(
    [string]$GameBinDir
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'steam_paths.ps1')
$game = Resolve-BsiGameBinDir -Hint $GameBinDir
$lock = [IO.FileStream]::new((Join-Path $game '.BSIDualSense.lock'), [IO.FileMode]::CreateNew,
    [IO.FileAccess]::ReadWrite, [IO.FileShare]::None, 1, [IO.FileOptions]::DeleteOnClose)
try {
    if (Test-Path -LiteralPath (Join-Path $game '.BSIDualSense.pending')) {
        throw 'Deployment interrupted. Finish installation or removal before toggling.'
    }
    $ini = Join-Path $game 'bsi_dualsense.ini'
    if (-not (Test-Path -LiteralPath $ini -PathType Leaf)) {
        Write-Host '[提示] 未检测到已部署的 Mod 配置文件，请先运行 scripts\install.ps1。' -ForegroundColor Yellow
        exit 1
    }

    $lines = [System.IO.File]::ReadAllLines($ini, [System.Text.UTF8Encoding]::new($false))
    $changed = $false
    $newState = ''
    # Match the parser's last-recognized-value rule and preserve inline comments.
    for ($i = $lines.Length - 1; $i -ge 0; $i--) {
        if ($lines[$i] -match '^\s*enabled\s*=\s*(1|0|true|false|on|off|yes|no)(\s*[;#].*)?$') {
            $enabled = $Matches[1] -in '1','true','yes','on'
            $comment = $Matches[2]
            $lines[$i] = "enabled = $([int](-not $enabled))$comment"
            $changed = $true
            $newState = if ($enabled) { 'OFF' } else { 'ON' }
            break
        }
    }

    if (-not $changed) {
        Write-Host '[错误] 未在 bsi_dualsense.ini 中找到 enabled 配置项。' -ForegroundColor Red
        exit 1
    }

    $tmp = "$ini.$([guid]::NewGuid().ToString('N')).tmp"
    try {
        [IO.File]::WriteAllLines($tmp, $lines, [Text.UTF8Encoding]::new($false))
        [IO.File]::Replace($tmp, $ini, [NullString]::Value)
    } finally {
        if ([IO.File]::Exists($tmp)) { [IO.File]::Delete($tmp) }
    }
    if ($newState -eq 'OFF') {
        Write-Host '[完成] 已关闭反馈。重启游戏后将不再安装游戏钩子。' -ForegroundColor Yellow
    } else {
        Write-Host '[完成] 已启用 Mod。运行中的插件会自动重读配置。' -ForegroundColor Green
    }
} finally {
    $lock.Dispose()
}
