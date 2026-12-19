# Build a clean, portable, ROM-free Windows x64 release ZIP ready for
# standalone distribution and RecompLauncher (includes recomplauncher.json).
param(
    [string]$Version = '1.0.4',
    [string]$BuildDir = 'build-release',
    [string]$OutputDir = 'release'
)
$ErrorActionPreference = 'Stop'

$root       = $PSScriptRoot
$engineRoot = Join-Path $root 'nesrecomp'
$recompUi   = Join-Path $root 'recomp-ui'
$build      = if ([IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $root $BuildDir }
$bin        = if (Test-Path -LiteralPath (Join-Path $build 'Release\Mother1NESRecomp.exe')) { Join-Path $build 'Release' } else { $build }
$manifest   = Join-Path $root 'recomplauncher.json'
$outDir     = if ([IO.Path]::IsPathRooted($OutputDir)) { $OutputDir } else { Join-Path $root $OutputDir }

foreach ($req in @((Join-Path $bin 'Mother1NESRecomp.exe'), (Join-Path $bin 'SDL2.dll'), (Join-Path $bin 'assets'), $manifest)) {
    if (-not (Test-Path -LiteralPath $req)) {
        throw "Missing required release input: $req"
    }
}

. (Join-Path $engineRoot 'tools\release_windows_common.ps1')

New-Item -ItemType Directory -Path $outDir -Force | Out-Null
$stage = Join-Path $outDir ('stage-cycle-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $stage -Force | Out-Null

try {
    # Executable and Windows runtime DLLs (MSVC redistributables + SDL2)
    foreach ($file in @(
        'Mother1NESRecomp.exe', 'SDL2.dll',
        'msvcp140.dll', 'vcruntime140.dll', 'vcruntime140_1.dll',
        'msvcp140_1.dll', 'msvcp140_2.dll', 'concrt140.dll',
        'vccorlib140.dll', 'msvcp140_atomic_wait.dll', 'msvcp140_codecvt_ids.dll'
    )) {
        $src = Join-Path $bin $file
        if (Test-Path -LiteralPath $src) {
            Copy-Item -LiteralPath $src -Destination $stage
        }
    }

    # Launcher UI assets (boxart, fonts, shaders, icons)
    Copy-Item -LiteralPath (Join-Path $bin 'assets') -Destination (Join-Path $stage 'assets') -Recurse

    # Built-in mod packages (Replay capture, Twitch chat, etc.) when MODS is enabled
    $modsSrc = Join-Path $bin 'mods'
    if (Test-Path -LiteralPath $modsSrc) {
        Copy-Item -LiteralPath $modsSrc -Destination (Join-Path $stage 'mods') -Recurse
    }

    # RecompLauncher manifest at archive root (next to executable)
    Copy-Item -LiteralPath $manifest -Destination (Join-Path $stage 'recomplauncher.json')

    # Licenses & third-party notices
    $licDir = Join-Path $stage 'licenses'
    New-Item -ItemType Directory -Path $licDir -Force | Out-Null
    $licenses = @{
        'Game-LICENSE.txt'               = (Join-Path $root 'LICENSE')
        'Game-PERMISSIONS.txt'           = (Join-Path $root 'PERMISSIONS.md')
        'NESRecomp-LICENSE.txt'          = (Join-Path $engineRoot 'LICENSE')
        'SDL2-COPYING.txt'               = (Join-Path $engineRoot 'runner\external\SDL2\COPYING.txt')
        'recomp-ui-LICENSE.txt'          = (Join-Path $recompUi 'LICENSE')
        'ImGui-LICENSE.txt'              = (Join-Path $recompUi 'src\third_party\imgui\LICENSE.txt')
        'recomp-net-LICENSE.txt'         = (Join-Path $engineRoot 'lib\recomp-net\LICENSE')
        'retcomm-rbengine-LICENSE.txt'   = (Join-Path $engineRoot 'lib\retcomm-rbengine\LICENSE')
        'recomp-mod-core-LICENSE.txt'    = (Join-Path $engineRoot 'external\shared-cores\recomp-mod-core\LICENSE')
        'recomp-persistence-LICENSE.txt' = (Join-Path $engineRoot 'external\shared-cores\recomp-persistence-core\LICENSE')
        'recomp-input-core-LICENSE.txt'  = (Join-Path $engineRoot 'external\shared-cores\recomp-input-core\LICENSE')
        'recomp-diag-core-LICENSE.txt'   = (Join-Path $engineRoot 'external\shared-cores\recomp-diagnostics-core\LICENSE')
    }
    foreach ($font in @(
        @{ File = 'LatoLatin-Regular.ttf';      Notice = 'LatoLatin-OFL.txt' },
        @{ File = 'LatoLatin-Bold.ttf';         Notice = 'LatoLatin-OFL.txt' },
        @{ File = 'NotoSansSymbols2-Regular.ttf'; Notice = 'NotoSansSymbols2-OFL.txt' },
        @{ File = 'OpenMoji-black-glyf.ttf';    Notice = 'OpenMoji-LICENSE.txt' }
    )) {
        if (Test-Path -LiteralPath (Join-Path $stage "assets\fonts\$($font.File)")) {
            $licenses[$font.Notice] = Join-Path $engineRoot "tools\release-licenses\$($font.Notice)"
        }
    }
    foreach ($name in $licenses.Keys) {
        if (Test-Path -LiteralPath $licenses[$name]) {
            Copy-Item -LiteralPath $licenses[$name] -Destination (Join-Path $licDir $name)
        }
    }

    # Portable README.txt
    $readme = @"
Mother 1 / EarthBound Beginnings - Portable Static Recompilation (v$Version)

No ROM is included. Supply your own legally obtained NES ROM at first launch:
  Recommended base ROM: Earth Bound (USA) (Proto).nes (Mapper 4 / MMC3)
  Also supported via the in-game Language / ROMs selector:
    - Português (PT-BR) translation ROM (live hot-swap, no reset, 100% native!)
    - Mother (Japan).nes and custom fan translations

Features:
  - True Widescreen Overworld: 16:9 (426x240), 21:9 (560x240), 32:9 (854x240), Fit, Stock 4:3
  - Smooth 60fps (zero NES CPU lag + zero 8-sprite flicker) & Ultra 120fps interpolation
  - Live Rebalance & QoL (ESC -> Gameplay): Original / Balanced / Easy / Custom, independent
    HP/ATK/DEF/EXP/Money/PSI/Encounter sliders, Fair Battles, Auto-Run 2x, Full PP on Save, Fast Battle Text
  - Dynamic table discovery for USA, PT-BR, Japan (Mother), and compatible fan translations
  - Multi-ROM Language Selector (ESC -> Language / ROMs) + EN / PT-BR in-game menu localization
  - Fast-Forward Toggle (Tab / RT) with 2x/3x/4x/Uncapped speed and audio (Classic Speedup or Keep Pitch WSOLA)
  - Live In-Game Control Rebinding (ESC -> Controls / Shortcuts): keyboard, controller, triggers,
    button combos, preferred controller, analog deadzone, conflict warnings, Reset to Default
  - Band-limited NES audio synthesis enabled by default
  - Mod packages & HD texture pack support enabled (GAME_ID: mother1)
  - 100% Portable: saves go to saves/ and settings to config.ini beside Mother1NESRecomp.exe
    (or into RecompLauncher's recompdata/ when launched through RecompLauncher).

Controls (default keyboard):
  Arrow keys   : D-Pad
  Z            : A
  X            : B (Hold to Run; or Hold to Walk when Auto-Run 2x is enabled)
  Enter        : Start
  Backslash    : Select
  Escape / RB  : In-game Menu (rebind controls & shortcuts live here)
  Tab / RT     : Fast-forward (Toggle ON/OFF by default, keeps audio on)
  F7 / F8      : Save-state browser / Rewind
"@
    [IO.File]::WriteAllText((Join-Path $stage 'README.txt'), $readme, [Text.Encoding]::UTF8)

    # Strict safety check: never allow ROMs, saves, or user configs in the release archive
    $forbidden = @(Get-ChildItem -LiteralPath $stage -Recurse -File | Where-Object {
        $_.Extension -in '.nes','.fds','.rom','.sav','.srm','.state','.cycstate','.log','.dmp','.pdb' -or
        $_.Name -in 'rom.cfg','config.ini','keybinds.ini','debug.ini'
    })
    if ($forbidden.Count -gt 0) {
        throw "Forbidden ROM or user data detected in staging: $($forbidden.Name -join ', ')"
    }

    $zip = Join-Path $outDir "Mother1NESRecomp-v$Version-Windows-x64.zip"
    New-VerifiedReleaseArchive $stage $zip
    Write-Output "Created portable release archive: $zip"
    Get-Item -LiteralPath $zip | Select-Object FullName, Length
} finally {
    Remove-VerifiedReleaseStage $stage $outDir $root
}
