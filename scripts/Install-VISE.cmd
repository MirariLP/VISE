@echo off
setlocal EnableExtensions DisableDelayedExpansion
title VISE - VI Script Extender 1-Click Installer
set "VISE_SCRIPT_PATH=%~f0"
set "VISE_BUNDLE_DIR=%~dp0"
set "VISE_ARG1=%~1"
set "VISE_ARG2=%~2"
set "VISE_ARG3=%~3"
set "VISE_ARG4=%~4"
set "VISE_ARG5=%~5"
set "VISE_ARG6=%~6"
set "VISE_ARG7=%~7"
set "VISE_ARG8=%~8"
set "VISE_NONINTERACTIVE=0"
if /I "%~1"=="/install" set "VISE_NONINTERACTIVE=1"
if /I "%~1"=="--install" set "VISE_NONINTERACTIVE=1"
if /I "%~1"=="-install" set "VISE_NONINTERACTIVE=1"
if /I "%~1"=="/uninstall" set "VISE_NONINTERACTIVE=1"
if /I "%~1"=="--uninstall" set "VISE_NONINTERACTIVE=1"
if /I "%~1"=="-uninstall" set "VISE_NONINTERACTIVE=1"
if /I "%~1"=="/help" set "VISE_NONINTERACTIVE=1"
if /I "%~1"=="--help" set "VISE_NONINTERACTIVE=1"
if /I "%~1"=="-h" set "VISE_NONINTERACTIVE=1"
if "%~1"=="/?" set "VISE_NONINTERACTIVE=1"
set "PS_EXE=%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe"
if not exist "%PS_EXE%" set "PS_EXE=powershell.exe"
rem Clear PSModulePath so Windows PowerShell 5.1 never loads incompatible PowerShell 7 modules when launched from pwsh.
set "PSModulePath="
"%PS_EXE%" -NoProfile -ExecutionPolicy Bypass -Command "$ErrorActionPreference='Stop'; $p=$env:VISE_SCRIPT_PATH; $src=[System.IO.File]::ReadAllText($p); $m='#__VISE_'+'PS_START__'; $i=$src.IndexOf($m); if($i -lt 0){throw 'Installer payload marker not found.'}; $code=$src.Substring($i+$m.Length); & ([scriptblock]::Create($code))"
set "VISE_EXIT=%ERRORLEVEL%"
if not "%VISE_EXIT%"=="0" (
    if "%VISE_NONINTERACTIVE%"=="0" (
        echo.
        echo [ERROR] VISE Installer exited with code %VISE_EXIT%.
        pause
    )
)
exit /b %VISE_EXIT%
#__VISE_PS_START__

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# ---------------------------------------------------------------------------
# Constants & Configuration
# ---------------------------------------------------------------------------
$FLUXER_URL               = 'https://fluxer.gg/qVj9nZUv'
$NATIVE_DB_URL            = 'https://letilav0.github.io/VISE/'
$BUNDLED_KEROSENE_REL     = 'optional/kerosene.zip'

# Nativ64 uses LD_PRELOAD on Linux.
# For picker-based runners, install beside the game process exe after the picker runs.
$RUNNER_PATTERNS = @(
    'larp*.exe',
    'cointosser*.exe',
    'larpsandwich*.exe',
    'lmb*.exe',
    'larpmorebetter*.exe',
    'coroq*.exe',
    'cnf*.exe',
    'inevitable*.exe',
    'fidelity-hustler*.exe',
    'cnf-larp*.exe',
    'aura*.exe',
    'scarlett*.exe',
    'thanos*.exe',
    'kittygasm*.exe',
    'dilih*.exe',
    'jaxe*.exe',
    'sousa*.exe',
    'vodka*.exe',
    'gimzzy*.exe',
    'gimmzy*.exe',
    'minixs*.exe',
    'minivi*.exe',
    'darner*.exe',
    'victory*.exe',
    'oceandrive*.exe',
    'revictory*.exe',
    'nvictory*.exe',
    'bandaid.exe',
    'clancy.exe',
    'ctavi.exe',
    'darlinglucia.exe',
    'fatality.exe',
    'flint-vi*.exe',
    'justcity.exe',
    'kestrel-next.exe',
    'kovak.exe',
    'leila.exe',
    'leonida.exe',
    'palmline.exe',
    'pengvin*.exe',
    'port.exe',
    'ravana.exe',
    'revive-runtime.exe',
    'sixmoon.exe',
    'vivid.exe',
    'xcl.exe',
    'whiskey.exe',
    'vice-tay.exe',
    'vesper*.exe',
    'foxhound.exe',
    'ditto.exe',
    'xmem.exe',
    'xmem-win.exe',
    'hustler*.exe',
    'vice.exe',
    'vibox.exe',
    'vibox-*.exe',
    'yotikz.exe',
    'yotikz-*.exe',
    'dagorhir*.exe',
    'off-record.exe',
    'ghostx-engine.exe',
    'shadder-v10-engine.exe',
    'vcrr*.exe',
    'jhx.exe',
    'legend-fac.exe',
    'legend*.exe',
    'larp-viking*.exe',
    'viking-engine.exe',
    'sludgemu.exe',
    'jbox.exe',
    'leonida larp city.exe'
)
$RUNNER_FOLDER_PATTERNS = @('cnf*', 'app.skuza.vodka', 'cgbj*', 'sandbar*', 'slaktarnvi*', 'whiplash*',
    'smoothlarp*', 'darlinglucia*', 'delusion*', 'project*kovak*', 'project*revive*', 'revive*', 'mandy*',
    'hitman-v7*', 'longroad*', 'kilo-nvidia*', 'cool_fox*', 'oldwolf*', 'razda4a*', 'fidelity*') +
    @($RUNNER_PATTERNS | ForEach-Object { $_.Substring(0, $_.Length - 4).TrimEnd('*') + '*' })
$LAUNCHER_FOLDERS = @('AmericasLauncher', 'Ignition', 'XSEmu', 'VILauncher', 'ViceLauncher', 'LarpLauncher', 'Larp-Launcher', 'VIctoryBogdy')
$RUST_OUTPUT_FOLDERS = @('release', 'diag', 'dist', 'fast')
$NOT_RUNNER_PATTERNS = @(
    '*setup*', '*install*', 'unins*', '*crash*', '*updat*', '*launcher*', '*helper*',
    'vc_redist*', 'build-script-*', 'game_*', 'gta6', 'gtavi', 'ignition', 'xsemu',
    'revive', 'larpgpufixer', 'shadermaker*', 'packtool*', 'dxc', 'cargo', 'rustc',
    '*trainer*', 'probe', 'larp-pack', 'sixm-server*', 'buildengine*',
    'play-series-*', 'play-ps5-*', 'quicksilver*'
)

function Test-MatchesPattern {
    param([string]$Name, [string[]]$Patterns)
    foreach ($pattern in $Patterns) {
        if ($Name -like $pattern) { return $true }
    }
    return $false
}

function Test-IsBogdyLauncherExeName {
    param([string]$Name)
    $leaf = [System.IO.Path]::GetFileName($Name)
    return ($leaf -like 'victory-bogdy-launcher*.exe')
}

function Test-IsLarpDesktopLauncherExeName {
    param([string]$Name)
    # larp-more-better's larp-launcher.exe is the desktop launcher. The runtime is bin\larp.exe or bin\larp-znver5.exe.
    $leaf = [System.IO.Path]::GetFileName($Name)
    return ($leaf -like 'larp-launcher*.exe')
}

function Test-IsNotRunnerName {
    param([string]$Name)
    # VIctory-Bogdy-Launcher.exe starts the downloader. The game runtime is victory-amd.exe.
    if (Test-IsBogdyLauncherExeName $Name) { return $true }
    return Test-MatchesPattern ([System.IO.Path]::GetFileNameWithoutExtension($Name)) $NOT_RUNNER_PATTERNS
}
$VODKA_NON_RUNNER_EXES = @('vodka-launcher.exe', 'vodka-setup.exe')
$BOGDY_LAUNCHER_MARKER = '.victory-launcher-bogdy-menu.txt'
$TRAINER_PLUGIN = 'plugins/vise-menu.asi'

$MANIFEST_NAME = '.vise-install-manifest.json'
$CLI_MANIFEST_NAME = '.vise-manage-manifest.json'
$UTF8_NO_BOM   = [System.Text.UTF8Encoding]::new($false)

# User config files inside plugins/ that must NEVER be overwritten on upgrade or removed on uninstall.
# Official plugins/locales/*.json packs that ship in the bundle are managed payload: install and upgrade
# replace those names, and uninstall removes them only when the bytes still match. A custom .json the user
# created that is not in the bundle is never copied over and is not deleted.
$PRESERVED_PLUGIN_FILES = @(
    'plugins/vise-menu-settings.json',
    'plugins/vise-mnk.ini'
)

$DEFAULT_VISE_INI = @(
    '[vise]'
    'tick_hz = 60'
    'game_tick = frame'
    'log_level = info'
    'enable_luau_watch = true'
    'enable_overlay = true'
    '# Optional QoL: set any to true to enable.'
    'hide_cursor = false'
    'auto_skip_intro = false'
    'skip_intro_videos = false'
    ''
    '[luau]'
    'max_scripts = 64'
) -join "`n"
$DEFAULT_VISE_INI += "`n"

$DEFAULT_VICEHOOK_INI = "[keys]`r`nreload_key=145`r`n"

$UPGRADE_F4_MENU_SETTINGS_JSON = "{`n  `"version`": 1,`n  `"ui`": {`n    `"toggle_vk`": 115`n  }`n}`n"

$DEFAULT_MODS_README = "Drop loose override files into subfolders matching RAGE mounts:`r`n" +
    "  mods/common/data/handling.meta  ->  common:/data/handling.meta`r`n" +
    "  mods/platform/data/...          ->  platform:/data/...`r`n" +
    "  mods/g/common.rpf               ->  g:/common.rpf`r`n`r`n" +
    "For single-file streaming overrides and brand-new add-on assets (zero .rpf copying), drop files into mods/stream/ (see mods/stream/README.txt).`r`n"

$DEFAULT_STREAM_README = "VISE Layer 2 Streaming Overrides & Add-Ons (mods/stream/)`r`n" +
    "=========================================================`r`n" +
    "Drop individual RAGE9 streaming files (.zft, .zdr, .ztd, .zcd, .zdd, .zbn, .zmap, .ztyp, .zmt, etc.) directly into this folder (or any subfolder) to override stock streaming assets or register brand-new add-on assets without copying .rpf archives.`r`n`r`n" +
    "Examples:`r`n" +
    "  mods/stream/adder.zdr              -> overrides existing streaming drawable`r`n" +
    "  mods/stream/my_pack/custom.ztd     -> registers brand-new add-on texture dictionary`r`n`r`n" +
    "Notes:`r`n" +
    "- Subfolders are scanned recursively.`r`n" +
    "- README.txt, .txt, .md, and .ini files are ignored.`r`n" +
    "- Symlinks, '..' traversal, and paths longer than 250 bytes are rejected.`r`n"

# Resolve bundle directory from %~dp0 so CWD never matters.
$BundleDir = [System.IO.Path]::GetFullPath($env:VISE_BUNDLE_DIR).TrimEnd('\')
if ($BundleDir -match '^[A-Za-z]:$') {
    $BundleDir += '\'
}
$BundleFolderName = Split-Path -Leaf $BundleDir

# ---------------------------------------------------------------------------
# Console & UI Helpers
# ---------------------------------------------------------------------------
function Test-IsInteractiveConsole {
    try {
        return (-not [Console]::IsInputRedirected) -and (-not [Console]::IsOutputRedirected)
    } catch {
        return $false
    }
}

function Clear-ScreenSafe {
    if (Test-IsInteractiveConsole) {
        try { Clear-Host } catch {}
    }
}

function Read-PromptLine {
    param([string]$PromptText)
    Write-Host -NoNewline $PromptText -ForegroundColor White
    try {
        $line = [Console]::ReadLine()
        return $line
    } catch {
        return $null
    }
}

function Wait-ForEnter {
    param([string]$Message = 'Press Enter to return to the menu...')
    Write-Host ''
    $null = Read-PromptLine "  $Message"
}

function Show-Banner {
    Clear-ScreenSafe
    try { $Host.UI.RawUI.WindowTitle = 'VISE - VI Script Extender 1-Click Installer' } catch {}
    Write-Host ''
    Write-Host '  ======================================================================' -ForegroundColor Cyan
    Write-Host '   __      __  _____   _____   ______' -ForegroundColor Cyan
    Write-Host '   \ \    / / |_   _| / ____| |  ____|' -ForegroundColor Cyan
    Write-Host '    \ \  / /    | |  | (___   | |__' -ForegroundColor Cyan
    Write-Host '     \ \/ /     | |   \___ \  |  __|' -ForegroundColor Cyan
    Write-Host '      \  /     _| |_  ____) | | |____' -ForegroundColor Cyan
    Write-Host '       \/     |_____||_____/  |______|' -ForegroundColor Cyan
    Write-Host ''
    Write-Host '         VISE - VI Script Extender 1-Click Installer' -ForegroundColor White
    Write-Host '  ======================================================================' -ForegroundColor Cyan
    Write-Host "  Bundle : $BundleDir" -ForegroundColor DarkGray
    Write-Host '  Fluxer : https://fluxer.gg/qVj9nZUv   |   Docs: letilav0.github.io/VISE' -ForegroundColor DarkGray
    Write-Host ''
}

function Write-Info {
    param([string]$Text)
    Write-Host "  [*] $Text" -ForegroundColor Cyan
}

function Write-Ok {
    param([string]$Text)
    Write-Host "  [OK] $Text" -ForegroundColor Green
}

function Write-Warn {
    param([string]$Text)
    Write-Host "  [!] $Text" -ForegroundColor Yellow
}

function Write-Err {
    param([string]$Text)
    Write-Host "  [ERROR] $Text" -ForegroundColor Red
}

function Open-UrlSafe {
    param(
        [Parameter(Mandatory = $true)][string]$Url,
        [Parameter(Mandatory = $true)][string]$Label
    )
    Write-Info "Opening $Label ($Url)..."
    try {
        Start-Process $Url | Out-Null
        Write-Ok 'Opened in your default browser.'
    } catch {
        Write-Warn 'Could not launch browser automatically. Open this link manually:'
        Write-Host "      $Url" -ForegroundColor White
    }
}

# ---------------------------------------------------------------------------
# Path & File Helpers (wildcard-safe for spaces, parens, brackets, &, !)
# ---------------------------------------------------------------------------
function Normalize-DirPath {
    param([string]$Path)
    if ([string]::IsNullOrWhiteSpace($Path)) { return '' }
    try {
        $full = [System.IO.Path]::GetFullPath($Path)
        $trimmed = $full.TrimEnd('\')
        if ($trimmed -match '^[A-Za-z]:$') {
            return ($trimmed + '\')
        }
        return $trimmed
    } catch {
        return ''
    }
}

# PowerShell typed catches can unwrap MethodInvocationException, so keep the
# destination on every level of the exception chain.
function Set-InstallErrorPath {
    param([System.Exception]$Exception, [string]$Path)
    while ($null -ne $Exception) {
        $Exception.Data['VISEPath'] = $Path
        $Exception = $Exception.InnerException
    }
}

function Ensure-Directory {
    param([Parameter(Mandatory = $true)][string]$DirPath)
    if (-not [System.IO.Directory]::Exists($DirPath)) {
        try {
            [void][System.IO.Directory]::CreateDirectory($DirPath)
        } catch {
            Set-InstallErrorPath -Exception $_.Exception -Path $DirPath
            throw
        }
    }
}

function Move-InstallPath {
    param([string]$Source, [string]$Destination, [switch]$Directory)
    try {
        if ($Directory) {
            [System.IO.Directory]::Move($Source, $Destination)
        } else {
            [System.IO.File]::Move($Source, $Destination)
        }
    } catch {
        Set-InstallErrorPath -Exception $_.Exception -Path "$Source -> $Destination"
        throw
    }
}

# Only change attributes on files the current install is replacing or staging.
function Clear-InstallReadOnly {
    param([string]$LiteralPath, [switch]$PassThru)
    $attributes = [System.IO.File]::GetAttributes($LiteralPath)
    if ($attributes -band [System.IO.FileAttributes]::ReadOnly) {
        if ($attributes -band [System.IO.FileAttributes]::ReparsePoint) {
            throw [System.UnauthorizedAccessException]::new("Refusing to clear Read-only on a reparse point: $LiteralPath")
        }
        [System.IO.File]::SetAttributes($LiteralPath, ($attributes -band (-bnot [System.IO.FileAttributes]::ReadOnly)))
    }
    if ($PassThru) { return $attributes }
}

# Stage each file beside its destination. Replace keeps the original in
# the same directory until the install manifest has committed.
function Write-InstallFile {
    param(
        [Parameter(Mandatory = $true)][string]$Destination,
        [Parameter(Mandatory = $true, ParameterSetName = 'File')][string]$Source,
        [Parameter(Mandatory = $true, ParameterSetName = 'Text')][AllowEmptyString()][string]$Text,
        [Parameter(Mandatory = $true)][AllowEmptyCollection()][System.Collections.Stack]$Journal
    )
    $parent = [System.IO.Path]::GetDirectoryName($Destination)
    $temp = Join-Path $parent ('.vise-new-' + [System.IO.Path]::GetRandomFileName())
    $backup = $null
    $originalAttributes = $null
    $replaced = $false
    try {
        Ensure-Directory -DirPath $parent
        if ([System.IO.Directory]::Exists($Destination)) {
            throw [System.UnauthorizedAccessException]::new("Destination is a directory: $Destination")
        }
        if ($PSCmdlet.ParameterSetName -eq 'File') {
            [System.IO.File]::Copy($Source, $temp, $false)
            Clear-InstallReadOnly -LiteralPath $temp
        } else {
            [System.IO.File]::WriteAllText($temp, $Text, $UTF8_NO_BOM)
        }
        if ([System.IO.File]::Exists($Destination)) {
            $originalAttributes = Clear-InstallReadOnly -LiteralPath $Destination -PassThru
            $backup = Join-Path $parent ('.vise-old-' + [System.IO.Path]::GetRandomFileName())
            [System.IO.File]::Replace($temp, $Destination, $backup)
        } else {
            [System.IO.File]::Move($temp, $Destination)
        }
        $Journal.Push(@{ Path = $Destination; Backup = $backup; OriginalAttributes = $originalAttributes })
        $replaced = $true
    } catch {
        Set-InstallErrorPath -Exception $_.Exception -Path $Destination
        throw
    } finally {
        if (-not $replaced -and $null -ne $originalAttributes -and [System.IO.File]::Exists($Destination)) {
            try { [System.IO.File]::SetAttributes($Destination, $originalAttributes) } catch {
                Write-Warn "Could not restore attributes for '$Destination': $($_.Exception.Message)"
            }
        }
        if ([System.IO.File]::Exists($temp)) {
            try {
                Clear-InstallReadOnly -LiteralPath $temp
                [System.IO.File]::Delete($temp)
            } catch { Write-Warn "Could not remove staging file '$temp': $($_.Exception.Message)" }
        }
    }
}

function Complete-InstallJournal {
    param(
        [Parameter(Mandatory = $true)][AllowEmptyCollection()][System.Collections.Stack]$Journal,
        [Parameter(Mandatory = $true)][bool]$Committed
    )
    if (-not $Committed -and $Journal.Count) { Write-Warn 'Rolling back installer changes.' }
    while ($Journal.Count) {
        $entry = $Journal.Pop()
        try {
            if ($Committed) {
                if ($entry.Backup) {
                    Clear-InstallReadOnly -LiteralPath $entry.Backup
                    [System.IO.File]::Delete($entry.Backup)
                }
            } elseif ($entry.ContainsKey('MovedTo') -and $entry.MovedTo) {
                $restoreDir = $entry.ContainsKey('MovedDir') -and $entry.MovedDir
                if ($restoreDir) {
                    if (-not [System.IO.Directory]::Exists($entry.Path)) {
                        [System.IO.Directory]::Move($entry.MovedTo, $entry.Path)
                    }
                } elseif (-not [System.IO.File]::Exists($entry.Path)) {
                    [System.IO.File]::Move($entry.MovedTo, $entry.Path)
                }
            } elseif (-not $entry.Backup) {
                [System.IO.File]::Delete($entry.Path)
            } elseif ([System.IO.File]::Exists($entry.Path)) {
                [System.IO.File]::Replace($entry.Backup, $entry.Path, [NullString]::Value)
            } else {
                [System.IO.File]::Move($entry.Backup, $entry.Path)
            }
            if (-not $Committed -and $entry.ContainsKey('OriginalAttributes') -and $null -ne $entry.OriginalAttributes) {
                [System.IO.File]::SetAttributes($entry.Path, $entry.OriginalAttributes)
            }
        } catch {
            Write-Warn "Could not finish recovery for $($entry.Path): $($_.Exception.Message)"
            if ($entry.Backup -and [System.IO.File]::Exists($entry.Backup)) {
                Write-Warn "Original retained at $($entry.Backup)"
            }
        }
    }
}

function Sanitize-UserPath {
    param([string]$Raw)
    if ([string]::IsNullOrWhiteSpace($Raw)) { return '' }
    $p = $Raw.Trim()
    # Handle terminals that paste "& 'C:\path'" on drag-and-drop.
    if ($p.StartsWith('& ')) {
        $p = $p.Substring(2).Trim()
    }
    while ($p.Length -ge 2 -and (
        ($p.StartsWith('"') -and $p.EndsWith('"')) -or
        ($p.StartsWith("'") -and $p.EndsWith("'"))
    )) {
        $p = $p.Substring(1, $p.Length - 2).Trim()
    }
    $p = $p.Trim('"', "'").Trim()
    return $p
}

function Test-BundleReady {
    $xinputPath = Join-Path $BundleDir 'xinput1_4.dll'
    $corePath   = Join-Path $BundleDir 'vise_core.dll'
    return ([System.IO.File]::Exists($xinputPath)) -and ([System.IO.File]::Exists($corePath))
}

function Test-LooksLikeTempZip {
    return ($BundleDir -match '\\Temp[0-9A-Za-z_]*_.*\.zip(\\|$)')
}

function Show-MissingPayloadMessage {
    Write-Err 'Required VISE files (xinput1_4.dll / vise_core.dll) were not found next to Install-VISE.cmd!'
    Write-Host ''
    if (Test-LooksLikeTempZip) {
        Write-Host '  It looks like you double-clicked Install-VISE.cmd directly inside the ZIP archive.' -ForegroundColor Yellow
    } else {
        Write-Host '  Did you double-click Install-VISE.cmd directly inside the ZIP archive,' -ForegroundColor Yellow
        Write-Host '  or move Install-VISE.cmd away from the rest of the extracted files?' -ForegroundColor Yellow
    }
    Write-Host '  Please right-click the ZIP file -> "Extract All...", open the extracted' -ForegroundColor Yellow
    Write-Host '  folder, and run Install-VISE.cmd from there.' -ForegroundColor Yellow
}

function Test-IsNativeRunnerDir {
    param([string]$Dir)
    if ([string]::IsNullOrWhiteSpace($Dir) -or -not [IO.Directory]::Exists($Dir)) { return $false }
    if ([IO.File]::Exists((Join-Path $Dir 'hustler_game.dll')) -or
        [IO.File]::Exists((Join-Path $Dir 'darner_native.dll')) -or
        [IO.File]::Exists((Join-Path $Dir 'render.pack'))) {
        return $true
    }
    if ((Split-Path -Leaf $Dir) -ieq 'bin') {
        $parent = Split-Path -Parent $Dir
        if (-not [string]::IsNullOrWhiteSpace($parent) -and -not (Test-HasRawGameFiles $parent)) {
            foreach ($script in @('PLAY.cmd', 'START.cmd', 'MAKE.cmd')) {
                if ([IO.File]::Exists((Join-Path $parent $script))) { return $true }
            }
        }
    }
    return $false
}

function Get-RunnerExesInDir {
    param([Parameter(Mandatory = $true)][string]$Dir)
    if (-not [System.IO.Directory]::Exists($Dir)) { return }
    $exes = @(Get-ChildItem -LiteralPath $Dir -Filter '*.exe' -File -ErrorAction SilentlyContinue |
        Where-Object { $_.Extension -ieq '.exe' -and -not (Test-IsNotRunnerName $_.Name) } |
        Select-Object -ExpandProperty Name)
    $known = @($exes | Where-Object { Test-MatchesPattern $_ $RUNNER_PATTERNS })
    if ($known.Count -gt 0) { return $known }

    # A renamed runner needs a runner layout and one eligible executable.
    if ($exes.Count -ne 1 -or (Test-HasRawGameFiles $Dir)) { return }
    if (Test-IsNativeRunnerDir $Dir) { return $exes }
    if (Test-IsAmericasBuildDir $Dir) { return $exes }
    if ((Split-Path -Leaf $Dir) -ieq 'bin') {
        $parent = Split-Path -Parent $Dir
        if (-not (Test-HasRawGameFiles $parent) -and ((Test-HasRunnerMarkers $Dir) -or (Test-HasRunnerMarkers $parent))) {
            return $exes
        }
    }
}

function Test-HasRunnerMarkers {
    param([string]$Dir)
    foreach ($name in @('config.toml', 'victory.toml', 'larp.toml', 'pengvin.toml', '.larp-root', 'game-dir.txt', 'PLAY.cmd', 'START.cmd', 'MAKE.cmd', 'render.pack', 'made.txt')) {
        if ([System.IO.File]::Exists((Join-Path $Dir $name))) { return $true }
    }
    $assetCount = 0
    foreach ($name in @('game', 'larp', 'xenon', 'scarlett', 'xmem', 'mods', 'shaders')) {
        if ([System.IO.Directory]::Exists((Join-Path $Dir $name))) { $assetCount++ }
    }
    return ($assetCount -ge 2 -or @(Get-ChildItem -LiteralPath $Dir -Filter '*.dll' -File -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -match '^(xinput|d3d12|xenon|scarlett|xmem|hustler_game|darner_native).*\.dll$' } |
        Select-Object -First 1).Count -gt 0)
}

function Get-AppDataRoots {
    @($env:LOCALAPPDATA, $env:APPDATA) | Where-Object { -not [string]::IsNullOrWhiteSpace($_) }
}

function Get-AmericasSourcesDirs {
    param([string]$LauncherDir)
    Join-Path $LauncherDir 'sources'
    $custom = Get-ConfiguredLauncherDir (Join-Path $LauncherDir 'config.json') 'CustomRunnersDir'
    if ($custom) { Join-Path $custom 'sources' }
}

function Get-ConfiguredLauncherDir {
    param([string]$Config, [string]$Key)
    try {
        $data = [System.IO.File]::ReadAllText($Config) | ConvertFrom-Json
        $value = $data.$Key
        if ($value -is [string] -and $value.Trim() -match '^(?:[a-z]:[\\/]|[\\/]{2})') {
            Normalize-DirPath $value.Trim()
        }
    } catch {
        # An unreadable or malformed setting leaves the default path available.
    }
}

function Test-IsAmericasBuildDir {
    param([string]$Dir)
    if ($Dir -notmatch '^(?<sources>.+[\\/]sources)[\\/][^\\/]+[\\/]target[\\/](?:x86_64-pc-windows-msvc[\\/])?(?:release|diag|dist|fast)$') {
        return $false
    }
    $sources = $Matches.sources
    if ((Split-Path -Leaf (Split-Path -Parent $sources)) -ieq 'AmericasLauncher') { return $true }
    foreach ($root in Get-AppDataRoots) {
        if ($sources -in @(Get-AmericasSourcesDirs (Join-Path $root 'AmericasLauncher'))) { return $true }
    }
    return $false
}

function Test-HasVodkaLauncherOrSetup {
    param([string]$Dir)
    foreach ($name in $VODKA_NON_RUNNER_EXES) {
        if ([System.IO.File]::Exists((Join-Path $Dir $name))) { return $true }
    }
    return $false
}

function Get-ConfiguredVodkaExe {
    $configs = @(
        if ($env:APPDATA) { Join-Path $env:APPDATA 'app.skuza.vodka\launcher-config.json' }
        if ($env:LOCALAPPDATA) {
            Join-Path $env:LOCALAPPDATA 'VODKA\launcher-config.json'
            Join-Path $env:LOCALAPPDATA 'app.skuza.vodka\launcher-config.json'
        }
    )
    $stale = $null
    foreach ($cfgPath in $configs) {
        try {
            $cfg = [IO.File]::ReadAllText($cfgPath) | ConvertFrom-Json
            $path = $cfg.paths.larpExe
            if (-not $path) { $path = $cfg.paths.larp_exe }
            if ($path -isnot [string] -or $path -notmatch '^(?:[a-z]:[\\/]|[\\/]{2})') { continue }
            if ([IO.Path]::GetExtension($path) -ieq '.exe') {
                $fullPath = [IO.Path]::GetFullPath($path)
                if ([IO.File]::Exists($fullPath)) { return $fullPath }
                if (-not $stale) { $stale = $fullPath }
            }
        } catch {
            # Try the next config when this one is missing or invalid.
        }
    }
    return $stale
}

function Get-ConfiguredVodkaRunner {
    $path = Get-ConfiguredVodkaExe
    if (-not $path) { return }
    $name = [System.IO.Path]::GetFileName($path)
    if ($name -like 'vodka*.exe' -and -not (Test-IsNotRunnerName $name) -and
        [System.IO.File]::Exists($path)) {
        return $path
    }
}

function Write-VodkaLauncherWarnings {
    param([string]$TargetDir, [string[]]$RunnerExes)
    if (-not ($RunnerExes -like 'vodka*.exe')) { return }
    $configuredExe = Get-ConfiguredVodkaExe
    if ($configuredExe) {
        $configuredDir = Normalize-DirPath ([System.IO.Path]::GetDirectoryName($configuredExe))
        if ($configuredDir -and $configuredDir -ine $TargetDir) {
            Write-Warn "VODKA Launcher is configured to launch a different folder: '$configuredDir'. VISE target: '$TargetDir'."
            Write-Warn 'VISE may not load or create vise.log when you click Play. Update the runner path in VODKA Launcher or close it and rename %APPDATA%\app.skuza.vodka to reset its settings.'
        }
    }
    foreach ($name in @('ViceHook.dll', 'ViceMenu.asi')) {
        if ([System.IO.File]::Exists((Join-Path $TargetDir "bin\$name"))) {
            Write-Warn "Standalone bin\$name can conflict with VISE. Move it out of the runner's bin\ folder before launching with VISE."
        }
    }
}

function Test-RegularPayloadFile {
    param([string]$LiteralPath)
    if ([string]::IsNullOrWhiteSpace($LiteralPath) -or -not [System.IO.File]::Exists($LiteralPath)) { return $false }
    if (Test-IsReparsePointPath $LiteralPath) { return $false }
    $parent = Split-Path -Parent $LiteralPath
    if (-not [string]::IsNullOrWhiteSpace($parent) -and (Test-IsReparsePointPath $parent)) { return $false }
    return $true
}

# Keys before a header belong to [vise]. Last enable_overlay in that section wins (false/0 disables).
function Test-ViseIniDisablesOverlay {
    param([AllowEmptyString()][string]$Text)
    if ([string]::IsNullOrEmpty($Text)) { return $false }
    if ([int][char]$Text[0] -eq 0xFEFF) { $Text = $Text.Substring(1) }
    $section = 'vise'
    $disabled = $false
    foreach ($raw in ($Text -split '\r?\n')) {
        $line = $raw
        $cut = $line.IndexOfAny(@([char]'#', [char]';'))
        if ($cut -ge 0) { $line = $line.Substring(0, $cut) }
        $line = $line.Trim()
        if (-not $line) { continue }
        if ($line.StartsWith('[')) {
            if ($line.EndsWith(']') -and $line.Length -ge 2) {
                $section = $line.Substring(1, $line.Length - 2).Trim().ToLowerInvariant()
            }
            continue
        }
        if ($section -ne 'vise') { continue }
        $eq = $line.IndexOf('=')
        if ($eq -lt 1) { continue }
        $key = $line.Substring(0, $eq).Trim().ToLowerInvariant()
        if ($key -ne 'enable_overlay') { continue }
        $value = $line.Substring($eq + 1).Trim().ToLowerInvariant()
        if ($value -eq 'false' -or $value -eq '0') {
            $disabled = $true
        } elseif ($value -eq 'true' -or $value -eq '1') {
            $disabled = $false
        }
    }
    return $disabled
}

function Test-AsiMentionsViceHook {
    param([Parameter(Mandatory = $true)][string]$LiteralPath)
    try {
        $stream = [System.IO.File]::Open($LiteralPath, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, [System.IO.FileShare]::ReadWrite)
        try {
            $toRead = [int64]2097152
            if ($stream.Length -lt $toRead) { $toRead = $stream.Length }
            if ($toRead -lt 12) { return $false }
            $count = [int]$toRead
            $buffer = New-Object byte[] $count
            $read = 0
            while ($read -lt $count) {
                $n = $stream.Read($buffer, $read, $count - $read)
                if ($n -le 0) { break }
                $read += $n
            }
            if ($read -lt 12) { return $false }
            $needle = '(?i)(?<![A-Za-z0-9_])vicehook\.dll(?![A-Za-z0-9_])'
            $ascii = [System.Text.Encoding]::ASCII.GetString($buffer, 0, $read)
            if ($ascii -match $needle) { return $true }
            $even = $read - ($read % 2)
            if ($even -ge 24) {
                $utf16 = [System.Text.Encoding]::Unicode.GetString($buffer, 0, $even)
                if ($utf16 -match $needle) { return $true }
            }
        } finally {
            $stream.Dispose()
        }
    } catch {
        return $false
    }
    return $false
}

function Get-ViceHookOverlayPluginNames {
    param([Parameter(Mandatory = $true)][string]$TargetDir)
    $pluginsDir = Join-Path $TargetDir 'plugins'
    if (-not [System.IO.Directory]::Exists($pluginsDir) -or (Test-IsReparsePointPath $pluginsDir)) { return @() }
    $names = [System.Collections.Generic.List[string]]::new()
    foreach ($file in @(Get-ChildItem -LiteralPath $pluginsDir -Filter '*.asi' -File -ErrorAction SilentlyContinue)) {
        if ($file.Attributes -band [System.IO.FileAttributes]::ReparsePoint) { continue }
        if ($file.Name -like 'vise-*') { continue }
        if (($file.Name -like 'kerosene.asi') -or (Test-AsiMentionsViceHook -LiteralPath $file.FullName)) {
            [void]$names.Add($file.Name)
        }
    }
    if ($names.Count -eq 0) { return @() }
    return @($names | Sort-Object)
}

function Write-PreservedOverlayViceHookWarning {
    param([Parameter(Mandatory = $true)][string]$TargetDir)
    $iniPath = Join-Path $TargetDir 'vise.ini'
    if (-not (Test-RegularPayloadFile $iniPath)) { return }
    try {
        $text = [System.IO.File]::ReadAllText($iniPath)
    } catch {
        return
    }
    if (-not (Test-ViseIniDisablesOverlay -Text $text)) { return }
    $plugins = @(Get-ViceHookOverlayPluginNames -TargetDir $TargetDir)
    if ($plugins.Count -eq 0) { return }
    Write-Warn ("enable_overlay=false in the preserved vise.ini hides ViceHook overlay draws for " + ($plugins -join ', ') + '.')
    Write-Warn 'Set enable_overlay = true in vise.ini so ViceHook plugins (such as Kerosene) can render.'
}

function Write-StaleViceHookPayloadWarnings {
    param([Parameter(Mandatory = $true)][string]$TargetDir)
    $root = Join-Path $TargetDir 'ViceHook.dll'
    if (-not (Test-RegularPayloadFile $root)) { return }
    foreach ($rel in @('bin\ViceHook.dll', 'mods\ViceHook.dll', 'mods\Kerosene.asi')) {
        $path = Join-Path $TargetDir $rel
        if (-not (Test-RegularPayloadFile $path)) { continue }
        if ($rel -ieq 'mods\Kerosene.asi') {
            Write-Warn "Stale $rel sits beside VISE's ViceHook.dll and can bypass plugins\Kerosene.asi. Re-run Install-VISE.cmd with -MigrateModsAsi to move it into plugins\ (do not just delete it)."
        } elseif ($rel -ieq 'mods\ViceHook.dll') {
            Write-Warn "Stale $rel sits beside VISE's ViceHook.dll and can load instead of the VISE bridge. Re-run Install-VISE.cmd with -MigrateModsAsi to move your mods\*.asi into plugins\ and park it. Move your .asi mods first; deleting only this DLL leaves them half-loaded."
        } else {
            Write-Warn "Stale $rel sits beside VISE's ViceHook.dll and can load instead of the VISE bridge. Move it out before launching."
        }
    }
}

function Test-IsReparsePointPath {
    param([string]$LiteralPath)
    if ([string]::IsNullOrWhiteSpace($LiteralPath) -or -not (Test-Path -LiteralPath $LiteralPath)) { return $false }
    try {
        $item = Get-Item -LiteralPath $LiteralPath -Force -ErrorAction Stop
        return [bool]($item.Attributes -band [System.IO.FileAttributes]::ReparsePoint)
    } catch {
        return $true
    }
}

function Test-PathContainedIn {
    param([string]$BaseDir, [string]$Candidate)
    $base = Normalize-DirPath $BaseDir
    if ([string]::IsNullOrWhiteSpace($base)) { return $false }
    try {
        $full = [System.IO.Path]::GetFullPath($Candidate)
    } catch {
        return $false
    }
    $prefix = $base.TrimEnd('\') + '\'
    return ($full.TrimEnd('\') + '\').StartsWith($prefix, [System.StringComparison]::OrdinalIgnoreCase)
}

function Test-SafeRealPath {
    param([string]$BaseDir, [string]$Candidate)
    if (-not (Test-PathContainedIn -BaseDir $BaseDir -Candidate $Candidate)) { return $false }
    $base = Normalize-DirPath $BaseDir
    try {
        $full = [System.IO.Path]::GetFullPath($Candidate).TrimEnd('\')
    } catch {
        return $false
    }
    $relative = $full.Substring($base.TrimEnd('\').Length).TrimStart('\')
    $cur = $base
    if (Test-IsReparsePointPath $cur) { return $false }
    if ([string]::IsNullOrWhiteSpace($relative)) { return $true }
    foreach ($part in ($relative -split '\\')) {
        if ([string]::IsNullOrWhiteSpace($part) -or $part -eq '.' -or $part -eq '..') { return $false }
        $cur = Join-Path $cur $part
        if (Test-Path -LiteralPath $cur) {
            if (Test-IsReparsePointPath $cur) { return $false }
        }
    }
    return $true
}

function Test-BogdyVersionToken {
    param([string]$Name)
    if ([string]::IsNullOrWhiteSpace($Name)) { return $false }
    if ($Name -ne $Name.Trim()) { return $false }
    if ($Name -eq '.' -or $Name -eq '..' -or $Name.StartsWith('.')) { return $false }
    if ($Name -match '[\\/:]') { return $false }
    foreach ($ch in $Name.ToCharArray()) {
        $code = [int]$ch
        if ($code -lt 32 -or $code -eq 127) { return $false }
    }
    return $true
}

function Get-EnvBogdyLauncherRoot {
    if ([string]::IsNullOrWhiteSpace($env:LOCALAPPDATA)) { return '' }
    $root = Join-Path $env:LOCALAPPDATA 'VIctoryBogdy\launcher'
    if ([System.IO.Directory]::Exists($root) -and -not (Test-IsReparsePointPath $root)) {
        return (Normalize-DirPath $root)
    }
    return ''
}

function Resolve-BogdyLauncherRoot {
    param([string]$Dir)
    if ([string]::IsNullOrWhiteSpace($Dir) -or -not [System.IO.Directory]::Exists($Dir)) { return '' }
    if (Test-IsReparsePointPath $Dir) { return '' }
    if ((Split-Path -Leaf $Dir) -ieq 'VIctoryBogdy') {
        $nested = Join-Path $Dir 'launcher'
        $versions = Join-Path $nested 'versions'
        if ([System.IO.Directory]::Exists($versions) -and -not (Test-IsReparsePointPath $nested) -and -not (Test-IsReparsePointPath $versions)) {
            return (Normalize-DirPath $nested)
        }
    }
    $versionsHere = Join-Path $Dir 'versions'
    if ([System.IO.Directory]::Exists($versionsHere) -and -not (Test-IsReparsePointPath $versionsHere)) {
        $parentName = Split-Path -Leaf (Split-Path -Parent $Dir)
        $leaf = Split-Path -Leaf $Dir
        if ($parentName -ieq 'VIctoryBogdy' -or $leaf -ieq 'launcher') {
            return (Normalize-DirPath $Dir)
        }
    }
    return ''
}

function Read-BogdySelectedVersionName {
    param([string]$LauncherRoot)
    if ([string]::IsNullOrWhiteSpace($LauncherRoot)) { return '' }
    $cfg = Join-Path $LauncherRoot 'config.json'
    if (-not [System.IO.File]::Exists($cfg) -or (Test-IsReparsePointPath $cfg)) { return '' }
    try {
        $text = [System.IO.File]::ReadAllText($cfg)
        if ($text.Length -gt 0 -and [int]$text[0] -eq 0xFEFF) { $text = $text.Substring(1) }
        $data = $text | ConvertFrom-Json
        $selected = $data.selected
        if ($selected -isnot [string]) { return '' }
        $name = $selected.Trim()
        if (-not (Test-BogdyVersionToken $name)) { return '' }
        return $name
    } catch {
        return ''
    }
}

function Get-BogdyRunnerExeName {
    param([string]$Dir)
    if ([string]::IsNullOrWhiteSpace($Dir) -or -not [System.IO.Directory]::Exists($Dir)) { return '' }
    if (Test-IsReparsePointPath $Dir) { return '' }
    foreach ($exe in @(Get-RunnerExesInDir $Dir)) {
        if ($exe -like 'victory*.exe' -and -not (Test-IsBogdyLauncherExeName $exe)) { return $exe }
    }
    return ''
}

function Get-BogdyLauncherLabel {
    param([string]$Dir)
    if ([string]::IsNullOrWhiteSpace($Dir)) { return '' }
    $version = Split-Path -Leaf $Dir
    if (-not (Test-BogdyVersionToken $version)) { return '' }
    $versions = Split-Path -Parent $Dir
    if ((Split-Path -Leaf $versions) -ine 'versions') { return '' }
    $launcher = Split-Path -Parent $versions
    if ((Split-Path -Leaf $launcher) -ine 'launcher') { return '' }
    $root = Split-Path -Parent $launcher
    if ((Split-Path -Leaf $root) -ine 'VIctoryBogdy') { return '' }
    return "VIctory-Bogdy Launcher ($version)"
}

function Get-BogdyRuntimeDirectories {
    param([string]$LauncherRoot)
    $result = [System.Collections.Generic.List[string]]::new()
    if ([string]::IsNullOrWhiteSpace($LauncherRoot)) { return @() }
    $versions = Join-Path $LauncherRoot 'versions'
    if (-not [System.IO.Directory]::Exists($versions) -or (Test-IsReparsePointPath $versions)) { return @() }
    $selectedName = Read-BogdySelectedVersionName $LauncherRoot
    $selectedDir = ''
    if ($selectedName) {
        $candidate = Join-Path $versions $selectedName
        if ((Test-PathContainedIn -BaseDir $versions -Candidate $candidate) -and
            -not (Test-IsReparsePointPath $candidate) -and
            -not [string]::IsNullOrWhiteSpace((Get-BogdyRunnerExeName $candidate))) {
            $selectedDir = Normalize-DirPath $candidate
            [void]$result.Add($selectedDir)
        }
    }
    foreach ($child in @(Get-ChildItem -LiteralPath $versions -Directory -ErrorAction SilentlyContinue)) {
        if ($child.Attributes -band [System.IO.FileAttributes]::ReparsePoint) { continue }
        $norm = Normalize-DirPath $child.FullName
        if ($selectedDir -and ($norm -ieq $selectedDir)) { continue }
        if (-not (Test-PathContainedIn -BaseDir $versions -Candidate $norm)) { continue }
        if (-not [string]::IsNullOrWhiteSpace((Get-BogdyRunnerExeName $norm))) {
            [void]$result.Add($norm)
        }
    }
    return @($result)
}

function Test-HasBogdyLauncherExe {
    param([string]$Dir)
    if ([string]::IsNullOrWhiteSpace($Dir) -or -not [System.IO.Directory]::Exists($Dir)) { return $false }
    foreach ($file in @(Get-ChildItem -LiteralPath $Dir -Filter '*.exe' -File -ErrorAction SilentlyContinue)) {
        if (Test-IsBogdyLauncherExeName $file.Name) { return $true }
    }
    return $false
}

function Resolve-BogdyRuntimeFromEnv {
    $root = Get-EnvBogdyLauncherRoot
    $dirs = @(Get-BogdyRuntimeDirectories -LauncherRoot $root)
    if ($dirs.Count -eq 0) {
        Write-Err 'Select the VIctory-Bogdy runtime folder containing victory-amd.exe. No runtime was found in %LOCALAPPDATA%\VIctoryBogdy\launcher\versions.'
        return $null
    }
    $selectedName = Read-BogdySelectedVersionName $root
    if ($selectedName) {
        $preferred = Normalize-DirPath (Join-Path (Join-Path $root 'versions') $selectedName)
        $hit = @($dirs | Where-Object { $_ -ieq $preferred })
        if ($hit.Count -eq 1) { return $hit[0] }
    }
    if ($dirs.Count -eq 1) { return $dirs[0] }
    Write-Err 'Multiple VIctory-Bogdy runtimes were found. Select one of these folders:'
    foreach ($dir in $dirs) { Write-Host "      $dir" }
    return $null
}

function Get-UniqueExternalDisabledPath {
    param([string]$Directory, [string]$Name)
    $candidate = Join-Path $Directory $Name
    if (-not (Test-Path -LiteralPath $candidate)) { return $candidate }
    $stamp = [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss')
    $n = 1
    do {
        $suffix = if ($n -eq 1) { $stamp } else { "$stamp-$n" }
        $candidate = Join-Path $Directory ("{0}.{1}" -f $Name, $suffix)
        $n++
    } while ((Test-Path -LiteralPath $candidate) -and $n -lt 1000)
    if (Test-Path -LiteralPath $candidate) {
        throw "Could not find a free backup name for $Name in $Directory."
    }
    return $candidate
}

function Test-HasBundledBogdyConflict {
    param([string]$TargetDir)
    $mods = Join-Path $TargetDir 'mods'
    $asi = Join-Path $mods 'BogdyMenu.asi'
    $vh = Join-Path $mods 'ViceHook.dll'
    if (Test-IsReparsePointPath $mods) { return $false }
    if ((Test-IsReparsePointPath $asi) -or (Test-IsReparsePointPath $vh)) { return $false }
    return ([System.IO.File]::Exists($asi) -and [System.IO.File]::Exists($vh))
}

function Invoke-DisableBundledBogdyPayload {
    param(
        [Parameter(Mandatory = $true)][string]$TargetDir,
        [Parameter(Mandatory = $true)][System.Collections.Stack]$Journal
    )
    $mods = Join-Path $TargetDir 'mods'
    if (-not [System.IO.Directory]::Exists($mods)) { return }
    if (-not (Test-SafeRealPath -BaseDir $TargetDir -Candidate $mods)) {
        throw "Refusing to move symlink '$mods'."
    }
    $destRoot = Join-Path $TargetDir 'mods_disabled_external'
    if ((Test-Path -LiteralPath $destRoot) -and -not (Test-SafeRealPath -BaseDir $TargetDir -Candidate $destRoot)) {
        throw "Refusing to move symlink '$destRoot'."
    }
    $pending = [System.Collections.Generic.List[object]]::new()
    foreach ($name in @('ViceHook.dll', 'BogdyMenu.asi', 'BogdyMenu', $BOGDY_LAUNCHER_MARKER)) {
        $src = Join-Path $mods $name
        if (-not (Test-Path -LiteralPath $src)) { continue }
        if (-not (Test-SafeRealPath -BaseDir $TargetDir -Candidate $src)) {
            throw "Refusing to move symlink '$src'."
        }
        $isDir = [System.IO.Directory]::Exists($src)
        if ($name -eq $BOGDY_LAUNCHER_MARKER -and $isDir) { continue }
        [void]$pending.Add([PSCustomObject]@{ Src = $src; Name = $name; IsDir = $isDir })
    }
    if ($pending.Count -eq 0) { return }
    if (-not [System.IO.Directory]::Exists($destRoot)) {
        Ensure-Directory -DirPath $destRoot
    }
    if (-not (Test-SafeRealPath -BaseDir $TargetDir -Candidate $destRoot)) {
        throw "Refusing to move symlink '$destRoot'."
    }
    foreach ($item in $pending) {
        $dest = Get-UniqueExternalDisabledPath -Directory $destRoot -Name $item.Name
        if (Test-Path -LiteralPath $dest) {
            throw "Refusing to overwrite '$dest'."
        }
        if (-not (Test-PathContainedIn -BaseDir $TargetDir -Candidate $dest)) {
            throw "Refusing to move '$($item.Src)' outside '$TargetDir'."
        }
        Move-InstallPath -Source $item.Src -Destination $dest -Directory:([bool]$item.IsDir)
        $Journal.Push(@{ Path = $item.Src; Backup = $null; MovedTo = $dest; MovedDir = [bool]$item.IsDir })
        Write-Ok "Moved mods\$($item.Name) to mods_disabled_external\$(Split-Path -Leaf $dest)"
    }
}

function Resolve-BundledBogdyConflict {
    param(
        [Parameter(Mandatory = $true)][string]$TargetDir,
        [bool]$Interactive = $true,
        [bool]$DisableBundledViceHook = $false,
        [Parameter(Mandatory = $true)][System.Collections.Stack]$Journal
    )
    $bogdyVersion = [bool](Get-BogdyLauncherLabel $TargetDir)
    $hasMarker = $bogdyVersion -and [System.IO.File]::Exists((Join-Path $TargetDir "mods\$BOGDY_LAUNCHER_MARKER"))
    $hasLauncherMod = $bogdyVersion -and $env:LOCALAPPDATA -and
        [System.IO.Directory]::Exists((Join-Path $env:LOCALAPPDATA 'VIctoryBogdy\mods\menu-bogdy'))
    $shouldMove = $DisableBundledViceHook
    $hasConflict = Test-HasBundledBogdyConflict -TargetDir $TargetDir
    if ($hasConflict -and -not $shouldMove) {
        Write-Warn 'Bundled mods\ViceHook.dll and mods\BogdyMenu.asi steal F4 and Insert.'
        Write-Warn "They conflict with VISE's ViceHook.dll bridge and the VFS mods\ folder. BogdyMenu assets in mods\ wake vise-vfs."
    }
    if (($hasConflict -or $hasMarker) -and -not $shouldMove) {
        if ($Interactive) {
            $answer = Read-PromptLine '  [Y/n] Move bundled Bogdy Menu files (including the launcher marker) into mods_disabled_external\? '
            if ($null -eq $answer -or $answer.Trim() -notmatch '^n(o)?$') {
                $shouldMove = $true
                Write-Info 'Moving bundled BogdyMenu files into mods_disabled_external\ and installing VISE''s ViceHook.dll.'
            } else {
                Write-Warn 'Leaving bundled BogdyMenu files in mods\. They can still steal F4 and Insert from VISE.'
            }
        } else {
            Write-Warn 'Re-run with -DisableExternalViceHook or --disable-bundled-vicehook to move bundled Bogdy Menu files and the launcher marker into mods_disabled_external\.'
        }
    }
    $beforeMove = $Journal.Count
    if ($shouldMove) {
        Invoke-DisableBundledBogdyPayload -TargetDir $TargetDir -Journal $Journal
    }
    if ($bogdyVersion -and ($hasMarker -or $hasLauncherMod -or $Journal.Count -gt $beforeMove)) {
        Write-Warn 'Toggle OFF "Bogdy Menu" in the VIctory-Bogdy Launcher Mods tab before clicking Play. If it stays enabled, the launcher will re-copy mods\BogdyMenu.asi and mods\ViceHook.dll on the next launch.'
    }
}

# Plain .asi mods a VODKA user keeps in mods\ (Kerosene.asi, trainers). VISE loads
# .asi files from plugins\, so these need moving there, never deleting.
function Get-VodkaModsAsiCandidates {
    param([Parameter(Mandatory = $true)][string]$TargetDir)
    $mods = Join-Path $TargetDir 'mods'
    if (-not [System.IO.Directory]::Exists($mods) -or -not (Test-SafeRealPath -BaseDir $TargetDir -Candidate $mods)) { return @() }
    $found = [System.Collections.Generic.List[object]]::new()
    foreach ($file in @(Get-ChildItem -LiteralPath $mods -File -Filter '*.asi' -ErrorAction SilentlyContinue)) {
        if ($file.Extension -ine '.asi') { continue }
        if (($file.Name -ieq 'BogdyMenu.asi') -or ($file.Name -like 'vise-*')) { continue }
        if (-not (Test-SafeRealPath -BaseDir $TargetDir -Candidate $file.FullName)) { continue }
        [void]$found.Add($file)
    }
    if ($found.Count -eq 0) { return @() }
    return @($found | Sort-Object Name)
}

function Move-InstallerPathTracked {
    param(
        [Parameter(Mandatory = $true)][string]$TargetDir,
        [Parameter(Mandatory = $true)][string]$Source,
        [Parameter(Mandatory = $true)][string]$Destination,
        [bool]$IsDirectory = $false,
        [Parameter(Mandatory = $true)][System.Collections.Stack]$Journal
    )
    if (-not (Test-SafeRealPath -BaseDir $TargetDir -Candidate $Source) -or
        -not (Test-SafeRealPath -BaseDir $TargetDir -Candidate $Destination)) {
        throw "Refusing to move '$Source' through a symlink."
    }
    if (Test-Path -LiteralPath $Destination) { throw "Refusing to overwrite '$Destination'." }
    Ensure-Directory -DirPath (Split-Path -Parent $Destination)
    Move-InstallPath -Source $Source -Destination $Destination -Directory:$IsDirectory
    $Journal.Push(@{ Path = $Source; Backup = $null; MovedTo = $Destination; MovedDir = $IsDirectory })
}

# Moves a mod's data folder (mods\Kerosene\ -> plugins\Kerosene\). An existing
# destination only receives files it is missing; nothing is overwritten.
function Move-VodkaModsDataFolder {
    param(
        [Parameter(Mandatory = $true)][string]$TargetDir,
        [Parameter(Mandatory = $true)][string]$Name,
        [Parameter(Mandatory = $true)][System.Collections.Stack]$Journal
    )
    $src = Join-Path $TargetDir "mods\$Name"
    if (-not [System.IO.Directory]::Exists($src) -or -not (Test-SafeRealPath -BaseDir $TargetDir -Candidate $src)) { return }
    $dest = Join-Path $TargetDir "plugins\$Name"
    if (-not (Test-Path -LiteralPath $dest)) {
        Move-InstallerPathTracked -TargetDir $TargetDir -Source $src -Destination $dest -IsDirectory $true -Journal $Journal
        Write-Ok "Moved mods\$Name\ to plugins\$Name\"
        return
    }
    if (-not [System.IO.Directory]::Exists($dest)) { return }
    $srcRoot = (Normalize-DirPath $src).TrimEnd('\') + '\'
    $moved = 0
    $kept = 0
    foreach ($file in @(Get-ChildItem -LiteralPath $src -File -Recurse -Force -ErrorAction SilentlyContinue)) {
        $rel = $file.FullName.Substring($srcRoot.Length)
        $target = Join-Path $dest $rel
        if (Test-Path -LiteralPath $target) { $kept++; continue }
        Move-InstallerPathTracked -TargetDir $TargetDir -Source $file.FullName -Destination $target -Journal $Journal
        $moved++
    }
    Write-Ok "Merged mods\$Name\ into plugins\$Name\ ($moved file(s) added)"
    if ($kept -gt 0) {
        Write-Warn "plugins\$Name\ already had $kept of those file(s), so they stay in mods\$Name\ untouched."
    }
}

function Invoke-MigrateVodkaModsAsi {
    param(
        [Parameter(Mandatory = $true)][string]$TargetDir,
        [string[]]$RunnerExes = @(),
        [bool]$Interactive = $true,
        [bool]$Migrate = $false,
        [Parameter(Mandatory = $true)][System.Collections.Stack]$Journal
    )
    $isVodka = [bool]($RunnerExes -like 'vodka*.exe')
    if (-not $isVodka -and -not $Migrate) { return }
    $candidates = @(Get-VodkaModsAsiCandidates -TargetDir $TargetDir)
    if ($candidates.Count -eq 0) { return }
    $names = ($candidates | ForEach-Object { $_.Name }) -join ', '
    if (-not $Migrate) {
        Write-Warn "Found .asi mod(s) in mods\: $names. VISE loads .asi mods from plugins\, not mods\."
        Write-Warn 'Do not just delete them (they would stop working). VISE can move them into plugins\ with their data folders.'
        if (-not $Interactive) {
            Write-Warn 'Re-run with -MigrateModsAsi (or --migrate-mods-asi) to move them into plugins\ and park mods\ViceHook.dll in mods_disabled_external\.'
            return
        }
        $answer = Read-PromptLine '  [Y/n] Move these mods into plugins\ (and park mods\ViceHook.dll in mods_disabled_external\)? '
        if ($null -ne $answer -and $answer.Trim() -match '^n(o)?$') {
            Write-Warn 'Leaving .asi mods in mods\. They may conflict with VISE or stop loading.'
            return
        }
    }

    $parkRoot = Join-Path $TargetDir 'mods_disabled_external'
    $handled = 0
    foreach ($file in $candidates) {
        $dest = Join-Path $TargetDir "plugins\$($file.Name)"
        $base = [System.IO.Path]::GetFileNameWithoutExtension($file.Name)
        if (Test-Path -LiteralPath $dest) {
            $same = [System.IO.File]::Exists($dest) -and
                ((Get-FileSha256Lower -LiteralPath $dest) -ceq (Get-FileSha256Lower -LiteralPath $file.FullName))
            $parked = Get-UniqueExternalDisabledPath -Directory $parkRoot -Name $file.Name
            Move-InstallerPathTracked -TargetDir $TargetDir -Source $file.FullName -Destination $parked -Journal $Journal
            if ($same) {
                Write-Ok "mods\$($file.Name) duplicates plugins\$($file.Name); parked the extra copy in mods_disabled_external\$(Split-Path -Leaf $parked)"
            } else {
                Write-Warn "plugins\$($file.Name) already exists and differs; kept it and parked your mods\$($file.Name) in mods_disabled_external\$(Split-Path -Leaf $parked)"
            }
        } else {
            Move-InstallerPathTracked -TargetDir $TargetDir -Source $file.FullName -Destination $dest -Journal $Journal
            Write-Ok "Moved mods\$($file.Name) to plugins\$($file.Name)"
        }
        if ($base -ine 'stream') {
            Move-VodkaModsDataFolder -TargetDir $TargetDir -Name $base -Journal $Journal
        }
        $handled++
    }

    $hook = Join-Path $TargetDir 'mods\ViceHook.dll'
    $hasBridge = (Test-RegularPayloadFile (Join-Path $TargetDir 'ViceHook.dll')) -or
        (Test-RegularPayloadFile (Join-Path $TargetDir 'plugins\ViceHook.dll'))
    if (Test-RegularPayloadFile $hook) {
        if ($hasBridge) {
            $parked = Get-UniqueExternalDisabledPath -Directory $parkRoot -Name 'ViceHook.dll'
            Move-InstallerPathTracked -TargetDir $TargetDir -Source $hook -Destination $parked -Journal $Journal
            Write-Ok "Parked standalone mods\ViceHook.dll in mods_disabled_external\$(Split-Path -Leaf $parked); VISE's ViceHook.dll bridge serves plugins\ now"
        } else {
            Write-Warn 'Left mods\ViceHook.dll in place because this install has no VISE ViceHook.dll bridge to replace it.'
        }
    }
    Write-Info "Moved $handled mod(s) out of mods\. Nothing was deleted; to return to VODKA's own loader, move them back into mods\."
}

function Test-IsPureGameDataFolder {
    param([Parameter(Mandatory = $true)][string]$Dir)
    return ([System.IO.Directory]::Exists((Join-Path $Dir 'bin')) -or (Test-HasRawGameFiles $Dir) -or
        ((Split-Path -Leaf $Dir) -ieq 'bin' -and (Test-HasRawGameFiles (Split-Path -Parent $Dir))))
}

function Test-HasRawGameFiles {
    param([string]$Dir)
    return ([System.IO.File]::Exists((Join-Path $Dir 'game_scarlett_master.exe')) -or
        @(Get-ChildItem -LiteralPath $Dir -Filter '*.rpf' -File -ErrorAction SilentlyContinue |
            Where-Object Extension -IEQ '.rpf' | Select-Object -First 1).Count -gt 0)
}

function Write-GameDataTargetError {
    param([string]$Dir)
    Write-Err "Raw GTA VI game data folder selected: $Dir"
    Write-Host '      Select the runner folder containing the executable that starts your runner.' -ForegroundColor Yellow
}

function Set-BundleIniDefaults {
    param([string]$Text)
    $defaults = @{ '[vise]' = 'enable_overlay = true'; '[luau]' = 'max_scripts = 64' }
    $lines = @(foreach ($line in ($Text.TrimEnd([char[]]"`r`n") -split '\r?\n')) {
        if ($line -match '^\s*(enable_overlay|max_scripts)\s*=') { continue }
        $line
        if ($line -match '^\s*(\[(?:vise|luau)\])\s*(?:[#;].*)?$') {
            $section = $Matches[1]
            if ($defaults.ContainsKey($section)) {
                $defaults[$section]
                $defaults.Remove($section)
            }
        }
    })
    foreach ($section in @('[vise]', '[luau]')) {
        if ($defaults.ContainsKey($section)) { $lines += @('', $section, $defaults[$section]) }
    }
    return ($lines -join "`n") + "`n"
}

function Test-HasViseInstalled {
    param([Parameter(Mandatory = $true)][string]$Dir)
    if (-not [System.IO.Directory]::Exists($Dir)) {
        return $false
    }
    return (
        [System.IO.File]::Exists((Join-Path $Dir 'vise_core.dll')) -or
        [System.IO.File]::Exists((Join-Path $Dir $MANIFEST_NAME))
    )
}

function Get-FileSha256Lower {
    param([Parameter(Mandatory = $true)][string]$LiteralPath)
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        $fs = [System.IO.File]::OpenRead($LiteralPath)
        try {
            $hashBytes = $sha.ComputeHash($fs)
            return ([System.BitConverter]::ToString($hashBytes)).Replace('-', '').ToLowerInvariant()
        } finally {
            $fs.Dispose()
        }
    } catch {
        Set-InstallErrorPath -Exception $_.Exception -Path $LiteralPath
        throw
    } finally {
        $sha.Dispose()
    }
}

# What the last install wrote: its file list and the SHA-256 of each file (absent in older manifests).
function Read-InstallRecord {
    param([Parameter(Mandatory = $true)][string]$Dir)
    $record = @{ Found = $false; Files = @(); Hashes = @{}; HasCli = $false }
    $path = Join-Path $Dir $MANIFEST_NAME
    if ([System.IO.File]::Exists($path)) {
        try {
            $data = [System.IO.File]::ReadAllText($path) | ConvertFrom-Json
            if ($data.PSObject.Properties['installed_files']) {
                $record.Files = @($data.installed_files | Where-Object { -not [string]::IsNullOrWhiteSpace($_) } | ForEach-Object { $_ -replace '\\', '/' })
            }
            if ($data.PSObject.Properties['file_hashes']) {
                foreach ($prop in $data.file_hashes.PSObject.Properties) { $record.Hashes[$prop.Name] = [string]$prop.Value }
            }
            $record.Found = $true
        } catch {
            Write-Warn "Could not parse $MANIFEST_NAME; falling back to standard VISE file list."
        }
    }

    # The latest installer owns overlapping paths. Keep older hashes for files
    # the CLI does not ship, including the bundled tools and README files.
    $cliPath = Join-Path $Dir $CLI_MANIFEST_NAME
    if ([System.IO.File]::Exists($cliPath)) {
        try {
            $cli = [System.IO.File]::ReadAllText($cliPath) | ConvertFrom-Json
            if ($cli.schema -cne 'vise.manage-manifest.v1' -or $cli.platform -cne 'windows') {
                return $record
            }
            $hashes = @{}
            foreach ($entry in $cli.files) {
                $rel = [string]$entry.path
                if (-not (Test-ManagedPayload -Rel $rel) -or $hashes.ContainsKey($rel) -or
                    $entry.sha256 -notmatch '^[0-9a-f]{64}$') { throw 'Invalid CLI file entry' }
                $hashes[$rel] = $entry.sha256.ToLowerInvariant()
            }
            if (-not $hashes['vise_core.dll']) { throw 'Missing CLI core hash' }
            $latest = -not $record.Found -or
                [System.IO.File]::GetLastWriteTimeUtc($cliPath) -ge [System.IO.File]::GetLastWriteTimeUtc($path)
            foreach ($rel in $hashes.Keys) {
                if ($latest -or -not $record.Hashes[$rel]) { $record.Hashes[$rel] = $hashes[$rel] }
            }
            $record.Files = @($record.Files) + @($hashes.Keys)
            $record.HasCli = $true
            $record.Found = $true
        } catch {
            Write-Warn "Could not parse $CLI_MANIFEST_NAME; ignoring the CLI record."
        }
    }
    return $record
}

# Treat checksum names as lookup keys only, never as paths to open.
function Read-BundleChecksums {
    $list = Join-Path $BundleDir 'SHA256SUMS.txt'
    $expected = @{}
    if (-not [System.IO.File]::Exists($list)) { return $expected }
    foreach ($line in [System.IO.File]::ReadLines($list)) {
        if ([string]::IsNullOrWhiteSpace($line)) { continue }
        if ($line -notmatch '^([0-9a-fA-F]{64}) [ *](.+)$') {
            throw 'Invalid entry in SHA256SUMS.txt'
        }
        $rel = $Matches[2] -replace '\\', '/'
        if ($expected.ContainsKey($rel)) { throw "Duplicate SHA256SUMS.txt entry for $rel" }
        $expected[$rel] = $Matches[1].ToLowerInvariant()
    }
    return $expected
}

# $null means this bundle has no SHA256SUMS.txt, so every bundled payload may be copied.
# A hashtable is the set of paths whose bytes already matched the list.
function Test-VerifiedBundleFile {
    param(
        [AllowNull()][hashtable]$VerifiedFiles,
        [Parameter(Mandatory = $true)][string]$Rel
    )
    if ($null -eq $VerifiedFiles) { return $true }
    return [bool]$VerifiedFiles.ContainsKey(($Rel -replace '\\', '/'))
}

function Assert-BundleChecksums {
    if (-not [System.IO.File]::Exists((Join-Path $BundleDir 'SHA256SUMS.txt'))) { return $null }
    $expected = Read-BundleChecksums
    # Keep the full list. $expected is emptied as each on-disk file is checked,
    # and what remains is a listed file the bundle does not contain.
    $verified = @{}
    foreach ($key in @($expected.Keys)) { $verified[$key] = $expected[$key] }
    $unlisted = [System.Collections.Generic.List[string]]::new()
    $requiredMissing = [System.Collections.Generic.List[string]]::new()
    foreach ($file in Get-ChildItem -LiteralPath $BundleDir -File -Recurse -Force -ErrorAction Stop) {
        $rel = $file.FullName.Substring($BundleDir.Length).TrimStart('\', '/') -replace '\\', '/'
        if ($rel -ieq 'SHA256SUMS.txt') { continue }
        if ($expected.ContainsKey($rel)) {
            if ((Get-FileSha256Lower -LiteralPath $file.FullName) -ine $expected[$rel]) {
                throw "SHA256SUMS.txt mismatch for $rel"
            }
            $expected.Remove($rel)
        } elseif ($rel -match '^(xinput1_4\.dll$|vise_core\.dll$|ViceHook\.dll$|vise\.ini$|vise-bundle\.json$|(profiles|plugins|scripts|mods|tools)/)') {
            # Required runtime files without a checksum are not user mods.
            if ($rel -ieq 'xinput1_4.dll' -or $rel -ieq 'vise_core.dll') {
                $requiredMissing.Add($rel)
            } else {
                $unlisted.Add($rel)
            }
        }
    }
    if ($requiredMissing.Count) {
        throw "SHA256SUMS.txt has no checksum for required VISE file $($requiredMissing -join ', ')"
    }
    if ($expected.Count) { throw "Missing files from SHA256SUMS.txt: $($expected.Keys -join ', ')" }
    if ($unlisted.Count) {
        # Another mod's .asi or a personal script dropped into the extracted bundle.
        # Do not install it. The copy loops below only read $verified.
        $sorted = @($unlisted | Sort-Object)
        $shown = @($sorted | Select-Object -First 5) -join ', '
        $more = if ($sorted.Count -gt 5) { " (+$($sorted.Count - 5) more)" } else { '' }
        Write-Warn "Skipping extra non-VISE file(s) in bundle folder: $shown$more. Install your own mods directly into the runner's plugins\ or scripts\ folder after VISE finishes."
    }
    Write-Ok 'Verified bundle SHA-256 checksums'
    return ,$verified
}

# Where a file lives now: a plugin or script the user moved into .disabled/ stays there.
function Resolve-DisabledRel {
    param(
        [Parameter(Mandatory = $true)][string]$Dir,
        [Parameter(Mandatory = $true)][string]$Rel
    )
    if ($Rel -ieq 'xinput1_4.dll' -and [System.IO.File]::Exists((Join-Path $Dir 'xinput1_4.dll.off')) -and
        -not [System.IO.File]::Exists((Join-Path $Dir $Rel))) {
        return 'xinput1_4.dll.off'
    }
    if ($Rel -match '^(plugins|scripts)/([^/]+)$') {
        $disabled = "$($Matches[1])/.disabled/$($Matches[2])"
        if ([System.IO.File]::Exists((Join-Path $Dir $disabled)) -and -not [System.IO.File]::Exists((Join-Path $Dir $Rel))) {
            return $disabled
        }
    }
    return $Rel
}

# Copies a file to <name>.pre-vise.bak[-N], never replacing a different earlier backup. Returns the backup name.
function Backup-PreVise {
    param([Parameter(Mandatory = $true)][string]$LiteralPath)
    $base = "$LiteralPath.pre-vise.bak"
    $hash = Get-FileSha256Lower -LiteralPath $LiteralPath
    $candidate = $base
    $n = 2
    while ([System.IO.File]::Exists($candidate)) {
        if ((Get-FileSha256Lower -LiteralPath $candidate) -ceq $hash) { return (Split-Path -Leaf $candidate) }
        $candidate = "$base-$n"
        $n++
    }
    try {
        [System.IO.File]::Copy($LiteralPath, $candidate, $false)
        Clear-InstallReadOnly -LiteralPath $candidate
    } catch {
        Set-InstallErrorPath -Exception $_.Exception -Path "$LiteralPath -> $candidate"
        throw
    }
    if ((Get-FileSha256Lower -LiteralPath $candidate) -cne $hash -or
        (Get-FileSha256Lower -LiteralPath $LiteralPath) -cne $hash) {
        throw "File changed while backing up $LiteralPath"
    }
    return (Split-Path -Leaf $candidate)
}

function Find-ViceHookBackup {
    param([string]$Destination)
    $parent = Split-Path -Parent $Destination
    if (-not [System.IO.Directory]::Exists($parent)) { return '' }
    $best = 0
    $backup = ''
    foreach ($file in Get-ChildItem -LiteralPath $parent -File -Filter 'ViceHook.dll.pre-vise.bak*') {
        if (($file.Attributes -band [System.IO.FileAttributes]::ReparsePoint) -or
            $file.Name -notmatch '^ViceHook\.dll\.pre-vise\.bak(?:-(\d+))?$') { continue }
        $n = if ($Matches[1]) { [int]$Matches[1] } else { 1 }
        if ($n -gt $best) {
            $best = $n
            $backup = $file.FullName
        }
    }
    return $backup
}

function Get-RunningRunners {
    param([string]$TargetDir)
    $processNames = @($RUNNER_PATTERNS | ForEach-Object { $_.Substring(0, $_.Length - 4) })
    if ($TargetDir) {
        $processNames += 'game_scarlett_master'
        $processNames += @(Get-RunnerExesInDir $TargetDir | ForEach-Object { $_.Substring(0, $_.Length - 4) })
        $procs = Get-Process -Name $processNames -ErrorAction SilentlyContinue
    } else {
        $procs = Get-Process -ErrorAction SilentlyContinue
    }
    $checkedDirs = @{}
    foreach ($proc in $procs | Sort-Object Id -Unique) {
        $name = $proc.ProcessName + '.exe'
        $isGame = $TargetDir -and $name -ieq 'game_scarlett_master.exe'
        if (-not $isGame -and (Test-IsNotRunnerName $name)) { continue }
        $known = $isGame -or (Test-MatchesPattern $proc.ProcessName $processNames)
        $exePath = $null
        try { $exePath = $proc.Path } catch {}
        if ($known -and [string]::IsNullOrWhiteSpace($exePath)) {
            try {
                $cim = Get-CimInstance -ClassName Win32_Process -Filter "ProcessId=$($proc.Id)" -ErrorAction SilentlyContinue
                if ($null -ne $cim) { $exePath = $cim.ExecutablePath }
            } catch {}
        }
        if ([string]::IsNullOrWhiteSpace($exePath)) { continue }
        $dirPath = Normalize-DirPath ([System.IO.Path]::GetDirectoryName($exePath))
        if ($TargetDir -and $dirPath -ine $TargetDir) { continue }

        if (-not $known) {
            if ($dirPath -notmatch '\\(?:bin|release|diag|dist|fast)$') { continue }
            if (-not $checkedDirs.ContainsKey($dirPath)) {
                $checkedDirs[$dirPath] = @(Get-RunnerExesInDir $dirPath)
            }
            if ($name -notin $checkedDirs[$dirPath]) { continue }
        }
        [PSCustomObject]@{ Name = $name; Pid = $proc.Id; DirPath = $dirPath }
    }
}

function Get-LauncherKind {
    param([string]$Dir)
    $name = Split-Path -Leaf $Dir
    if ($name -in $LAUNCHER_FOLDERS) { return $name }
    if ($name -match '^mini(?:xs|vi)[ -]?launcher$') { return 'MiniXSLauncher' }
    if ([System.IO.File]::Exists((Join-Path $Dir 'Ignition.exe'))) { return 'Ignition' }
    if ([System.IO.File]::Exists((Join-Path $Dir 'LarpLauncher.exe'))) { return 'LarpLauncher' }
}

function Get-RunnerPackages {
    param([string]$Dir)
    $bogdyRoot = Resolve-BogdyLauncherRoot -Dir $Dir
    if ($bogdyRoot) {
        foreach ($runtime in @(Get-BogdyRuntimeDirectories -LauncherRoot $bogdyRoot)) { $runtime }
        return
    }
    $Dir
    $launcher = Get-LauncherKind $Dir
    switch ($launcher) {
        'AmericasLauncher' {
            foreach ($sources in Get-AmericasSourcesDirs $Dir) {
                Get-ChildItem -LiteralPath $sources -Directory -ErrorAction SilentlyContinue |
                    Select-Object -ExpandProperty FullName
            }
        }
        { $_ -in @('XSEmu', 'VILauncher', 'ViceLauncher', 'MiniXSLauncher') } {
            $subdir = @{ XSEmu = 'runners'; VILauncher = 'target'; ViceLauncher = 'ports'; MiniXSLauncher = 'builds' }[$launcher]
            $containers = @((Join-Path $Dir $subdir))
            if ($launcher -ieq 'VILauncher') {
                $custom = Get-ConfiguredLauncherDir (Join-Path $Dir 'settings.json') 'install_dir'
                if ($custom) { $containers += Join-Path $custom 'target' }
            }
            if ($launcher -ieq 'ViceLauncher') {
                $custom = Get-ConfiguredLauncherDir (Join-Path $Dir 'settings.json') 'WorkspaceRoot'
                if ($custom) { $containers += $custom }
            }
            foreach ($package in Get-ChildItem -LiteralPath $containers -Directory -ErrorAction SilentlyContinue) {
                if ($launcher -ieq 'ViceLauncher') {
                    Join-Path $package.FullName 'app'
                    Join-Path $package.FullName 'game'
                } else {
                    $package.FullName
                }
            }
        }
    }
    foreach ($child in Get-ChildItem -LiteralPath $Dir -Directory -ErrorAction SilentlyContinue) {
        if ($launcher -in @('Ignition', 'LarpLauncher', 'Larp-Launcher') -or
            (Test-MatchesPattern $child.Name $RUNNER_FOLDER_PATTERNS)) {
            $child.FullName
        }
    }
}

function Test-IsGuiWrapperExeName {
    param([string]$Name)
    $leaf = [System.IO.Path]::GetFileName($Name).ToLowerInvariant()
    $wrappers = @(
        'bandaid.exe', 'ryuki.exe', 'dilih-stable.exe', 'gimzzylarp.exe', 'gimmzylarp.exe',
        'goldenhour.exe', 'darp.exe', 'delusion.exe', 'classy.exe', 'kxr.exe', 'nerr.exe',
        'unvitect.exe', 'yotikz.exe', 'cnf - inevitable build.exe'
    )
    return ($wrappers -contains $leaf)
}

function Test-IsWrapperOnlyLocation {
    param($Location)
    $names = @($Location.RunnerExes)
    if ($names.Count -eq 0) { return $false }
    foreach ($exe in $names) {
        if (-not (Test-IsGuiWrapperExeName $exe)) { return $false }
    }
    return $true
}

function Get-RunnerLocations {
    param([string]$Dir)
    if (-not [System.IO.Directory]::Exists($Dir)) { return }
    foreach ($package in Get-RunnerPackages $Dir) {
        $packages = @($package)
        if ($package -ine $Dir) {
            $packages += @(Get-ChildItem -LiteralPath $package -Directory -ErrorAction SilentlyContinue |
                Where-Object { Test-MatchesPattern $_.Name $RUNNER_FOLDER_PATTERNS } |
                Select-Object -ExpandProperty FullName)
        }
        foreach ($nested in $packages) {
            $folders = @($nested)
            foreach ($sub in @('bin', 'Larp\bin', 'runtime\bin', 'native', 'amd', 'engine', 'runtime') + $RUST_OUTPUT_FOLDERS) {
                $folders += [System.IO.Path]::Combine($nested, $sub)
            }
            foreach ($target in @('target', 'target\x86_64-pc-windows-msvc', 'runtime\target')) {
                $buildRoot = [System.IO.Path]::Combine($nested, $target)
                if (-not [System.IO.Directory]::Exists($buildRoot)) { continue }
                foreach ($output in $RUST_OUTPUT_FOLDERS) {
                    $folders += [System.IO.Path]::Combine($buildRoot, $output)
                }
            }
            foreach ($folder in $folders) {
                $exes = @(Get-RunnerExesInDir $folder)
                if ($exes.Count -gt 0 -or (Test-IsNativeRunnerDir $folder)) {
                    [PSCustomObject]@{ DirPath = $folder; RunnerExes = $exes }
                }
            }
        }
    }
}

function Resolve-SubfolderRedirect {
    param([string]$Dir, [string]$Mode)

    $launcher = Get-LauncherKind $Dir
    $matches = @(Get-RunnerLocations $Dir)
    $runtimeMatches = @($matches | Where-Object { -not (Test-IsWrapperOnlyLocation $_) })
    if ($runtimeMatches.Count -gt 0) { $matches = $runtimeMatches }
    if ($launcher) {
        $matches = @($matches | Sort-Object DirPath -Unique)
    } else {
        $matches = @($matches | Select-Object -First 1)
    }
    $here = @($matches | Where-Object DirPath -IEQ $Dir)
    if ($here.Count -gt 0) {
        $nativeSub = Join-Path $Dir 'native'
        if ($Mode -eq 'install' -and
            (Test-IsNativeRunnerDir $nativeSub)) {
            Write-Info "Native-mode runtime also found in '$nativeSub'. If you launch in Native mode, install VISE into '$nativeSub' as well."
        }
        return $here[0]
    }
    if ($matches.Count -gt 1) {
        $bogdyRoot = Resolve-BogdyLauncherRoot -Dir $Dir
        if (-not $bogdyRoot) { $bogdyRoot = Get-EnvBogdyLauncherRoot }
        $selectedName = if ($bogdyRoot) { Read-BogdySelectedVersionName $bogdyRoot } else { '' }
        $allBogdy = $true
        foreach ($match in $matches) {
            if ([string]::IsNullOrWhiteSpace((Get-BogdyLauncherLabel $match.DirPath))) { $allBogdy = $false; break }
        }
        if ($allBogdy -and $selectedName -and $bogdyRoot) {
            $preferred = Normalize-DirPath (Join-Path (Join-Path $bogdyRoot 'versions') $selectedName)
            $preferredMatch = @($matches | Where-Object { $_.DirPath -ieq $preferred })
            if ($preferredMatch.Count -eq 1) {
                $verb = if ($Mode -eq 'uninstall') { 'uninstalling from' } else { 'installing into' }
                Write-Info "Detected VIctory-Bogdy Launcher ($selectedName) -> $verb $($preferredMatch[0].DirPath)"
                return $preferredMatch[0]
            }
        }
        Write-Err "Multiple runner folders found in '$Dir'. Select one of these folders:"
        foreach ($match in $matches) { Write-Host "      $($match.DirPath)" }
        return $null
    }
    if ($matches.Count -eq 1) {
        $verb = if ($Mode -eq 'uninstall') { 'uninstalling from' } else { 'installing into' }
        $label = Get-BogdyLauncherLabel $matches[0].DirPath
        if ($label) {
            Write-Info "Detected $label -> $verb $($matches[0].DirPath)"
        } else {
            Write-Info "Detected runner subfolder -> $verb $($matches[0].DirPath)"
        }
        return $matches[0]
    }
    return [PSCustomObject]@{ DirPath = $Dir; RunnerExes = @() }
}

function Find-CandidateRunnerFolders {
    $seen = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
    $candidates = [System.Collections.Generic.List[object]]::new()

    $addCandidate = {
        param([string]$Dir, [string]$ExeName, [bool]$IsRunning, [string]$Source)
        $norm = Normalize-DirPath $Dir
        if ([string]::IsNullOrWhiteSpace($norm)) { return }
        if (-not [System.IO.Directory]::Exists($norm)) { return }
        if ($seen.Add($norm)) {
            $label = Get-BogdyLauncherLabel -Dir $norm
            if ([string]::IsNullOrWhiteSpace($label) -and (Test-IsNativeRunnerDir $norm)) {
                $label = 'Native mode'
            }
            $candidates.Add([PSCustomObject]@{
                DirPath       = $norm
                ExeName       = $ExeName
                IsRunning     = $IsRunning
                ViseInstalled = (Test-HasViseInstalled -Dir $norm)
                Source        = $Source
                Label         = $label
            })
        }
    }

    $inspectDir = {
        param([string]$Dir, [string]$Source)
        if ([string]::IsNullOrWhiteSpace($Dir)) { return }
        if (-not [System.IO.Directory]::Exists($Dir)) { return }
        foreach ($location in Get-RunnerLocations $Dir) {
            $exeName = $location.RunnerExes | Select-Object -First 1
            & $addCandidate $location.DirPath $exeName $false $Source
        }
    }

    # 1. Running runner processes first (highest priority).
    foreach ($rr in Get-RunningRunners) {
        & $addCandidate $rr.DirPath $rr.Name $true 'running process'
    }

    # 2. Configured VODKA runner and known runner/launcher locations.
    $vodkaRunner = Get-ConfiguredVodkaRunner
    if ($vodkaRunner) {
        & $addCandidate (Split-Path -Parent $vodkaRunner) (Split-Path -Leaf $vodkaRunner) $false 'VODKA settings'
    }
    foreach ($runtime in @(Get-BogdyRuntimeDirectories -LauncherRoot (Get-EnvBogdyLauncherRoot))) {
        $bogdyExe = Get-BogdyRunnerExeName $runtime
        if ($bogdyExe) {
            & $addCandidate $runtime $bogdyExe $false 'VIctory-Bogdy Launcher'
        }
    }
    if ($env:XSEMU_RUNNERS_DIR -match '^(?:[a-z]:[\\/]|[\\/]{2})') {
        foreach ($package in Get-ChildItem -LiteralPath $env:XSEMU_RUNNERS_DIR -Directory -ErrorAction SilentlyContinue) {
            & $inspectDir $package.FullName 'XSEmu settings'
        }
    }
    foreach ($appData in Get-AppDataRoots) {
        foreach ($container in @($appData, (Join-Path $appData 'Programs'))) {
            foreach ($entry in Get-ChildItem -LiteralPath $container -Directory -ErrorAction SilentlyContinue) {
                if ($entry.Name -in $LAUNCHER_FOLDERS -or (Test-MatchesPattern $entry.Name $RUNNER_FOLDER_PATTERNS)) {
                    & $inspectDir $entry.FullName 'AppData'
                }
            }
        }
    }

    # 3. Bundle directory, its parent, and sibling directories.
    & $inspectDir $BundleDir 'bundle folder'
    # Process and launcher discovery can be slow on a busy runner. Give the
    # nearby folder scan its own time budget so sibling bin/ installs still appear.
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $bundleParent = Split-Path -Parent $BundleDir
    if (-not [string]::IsNullOrWhiteSpace($bundleParent) -and [System.IO.Directory]::Exists($bundleParent)) {
        & $inspectDir $bundleParent 'parent folder'
        try {
            $siblings = @(Get-ChildItem -LiteralPath $bundleParent -Directory -ErrorAction SilentlyContinue | Select-Object -First 40)
            foreach ($sib in $siblings) {
                if ($sw.ElapsedMilliseconds -gt 1800) { break }
                & $inspectDir $sib.FullName 'nearby folder'
            }
        } catch {}
    }

    # 4. Common user folders (Desktop, Downloads, Documents).
    $userRoots = @(
        [Environment]::GetFolderPath('Desktop'),
        (Join-Path $env:USERPROFILE 'Downloads'),
        [Environment]::GetFolderPath('MyDocuments')
    )
    foreach ($root in $userRoots) {
        if ($sw.ElapsedMilliseconds -gt 1800) { break }
        if ([string]::IsNullOrWhiteSpace($root) -or -not [System.IO.Directory]::Exists($root)) { continue }
        & $inspectDir $root 'user folder'
        try {
            $subDirs = @(Get-ChildItem -LiteralPath $root -Directory -ErrorAction SilentlyContinue | Select-Object -First 60)
            foreach ($sd in $subDirs) {
                if ($sw.ElapsedMilliseconds -gt 1800) { break }
                & $inspectDir $sd.FullName 'user folder'
            }
        } catch {}
    }

    # 5. Fixed drives: targeted scan of common runner / Games folders.
    $namePatterns = $RUNNER_FOLDER_PATTERNS + @('*ignition*', '*americaslauncher*', '*xsemu*',
        '*vilauncher*', '*vicelauncher*', '*runner*', '*gta*', '*vise*', '*victorybogdy*')
    try {
        $drives = @([System.IO.DriveInfo]::GetDrives() | Where-Object { $_.DriveType -eq [System.IO.DriveType]::Fixed -and $_.IsReady })
        foreach ($drv in $drives) {
            if ($sw.ElapsedMilliseconds -gt 2000) { break }
            $driveRoot = $drv.RootDirectory.FullName
            $topDirs = @()
            try {
                $topDirs = @(Get-ChildItem -LiteralPath $driveRoot -Directory -ErrorAction SilentlyContinue)
            } catch {}
            foreach ($td in $topDirs) {
                if ($sw.ElapsedMilliseconds -gt 2000) { break }
                $matchTop = $false
                foreach ($pat in $namePatterns) {
                    if ($td.Name -like $pat) { $matchTop = $true; break }
                }
                if ($matchTop) {
                    & $inspectDir $td.FullName 'drive scan'
                    try {
                        $nested = @(Get-ChildItem -LiteralPath $td.FullName -Directory -ErrorAction SilentlyContinue | Select-Object -First 25)
                        foreach ($nd in $nested) {
                            if ($sw.ElapsedMilliseconds -gt 2000) { break }
                            & $inspectDir $nd.FullName 'drive scan'
                        }
                    } catch {}
                } elseif ($td.Name -ieq 'Games' -or $td.Name -ieq 'Modding' -or $td.Name -ieq 'Emulators') {
                    try {
                        $gameDirs = @(Get-ChildItem -LiteralPath $td.FullName -Directory -ErrorAction SilentlyContinue | Select-Object -First 35)
                        foreach ($gd in $gameDirs) {
                            if ($sw.ElapsedMilliseconds -gt 2000) { break }
                            & $inspectDir $gd.FullName 'Games folder'
                        }
                    } catch {}
                }
            }
        }
    } catch {}

    return @($candidates)
}

function Show-FolderBrowserDialog {
    param([string]$Description = 'Select your runner folder (containing larp.exe, vodka.exe, minixs.exe, jaxe.exe, vesper.exe, victory.exe, or another fork .exe)')
    try {
        Add-Type -AssemblyName System.Windows.Forms -ErrorAction Stop
        $owner = New-Object System.Windows.Forms.Form
        $owner.TopMost = $true
        $owner.StartPosition = [System.Windows.Forms.FormStartPosition]::CenterScreen
        $owner.Opacity = 0
        $owner.ShowInTaskbar = $false

        $dlg = New-Object System.Windows.Forms.FolderBrowserDialog
        $dlg.Description = $Description
        $dlg.ShowNewFolderButton = $false
        try {
            $res = $dlg.ShowDialog($owner)
            if ($res -eq [System.Windows.Forms.DialogResult]::OK -and -not [string]::IsNullOrWhiteSpace($dlg.SelectedPath)) {
                return $dlg.SelectedPath
            }
        } finally {
            $dlg.Dispose()
            $owner.Dispose()
        }
    } catch {
        Write-Warn 'Folder picker dialog is unavailable in this session. Paste or drag-and-drop the folder path instead.'
    }
    return ''
}

function Resolve-ExplicitTargetPath {
    param(
        [Parameter(Mandatory = $true)][string]$RawPath,
        [Parameter(Mandatory = $true)][string]$Mode,
        [switch]$ConfirmUnknown
    )

    $cleaned = Sanitize-UserPath $RawPath
    if ([string]::IsNullOrWhiteSpace($cleaned)) {
        Write-Err 'Target path is empty.'
        return $null
    }

    if ([System.IO.File]::Exists($cleaned)) {
        $leafName = Split-Path -Leaf $cleaned
        if ($Mode -eq 'install' -and (Test-IsBogdyLauncherExeName $leafName)) {
            Write-Info "VIctory-Bogdy Launcher '$leafName' is not the game runtime. Looking up victory-amd.exe."
            $cleaned = Split-Path -Parent $cleaned
        } elseif ($Mode -eq 'install' -and (Test-IsLarpDesktopLauncherExeName $leafName)) {
            Write-Info "'$leafName' is the larp-more-better desktop launcher, not the game runtime. Looking for larp.exe beside it or in bin\."
            $cleaned = Split-Path -Parent $cleaned
        } else {
            if ($Mode -eq 'install' -and (Test-IsNotRunnerName $leafName)) {
                Write-Err "Select your runner executable or its folder. '$leafName' is excluded from runner detection."
                return $null
            }
            $parentDir = Split-Path -Parent $cleaned
            Write-Info "File '$leafName' detected -> using its folder: $parentDir"
            $cleaned = $parentDir
        }
    }

    $targetDir = Normalize-DirPath $cleaned
    if ([string]::IsNullOrWhiteSpace($targetDir) -or -not [System.IO.Directory]::Exists($targetDir)) {
        Write-Err "Target folder does not exist: $RawPath"
        return $null
    }

    $resolved = Resolve-SubfolderRedirect -Dir $targetDir -Mode $Mode
    if ($null -eq $resolved) { return $null }
    $targetDir = $resolved.DirPath
    $runnerExes = @($resolved.RunnerExes)
    $nativeMode = Test-IsNativeRunnerDir $targetDir

    if (-not $nativeMode -and $runnerExes.Count -eq 0 -and $Mode -eq 'install' -and (Test-IsPureGameDataFolder -Dir $targetDir)) {
        Write-GameDataTargetError -Dir $targetDir
        return $null
    }
    if (-not $nativeMode -and $runnerExes.Count -eq 0 -and $Mode -eq 'install' -and (Test-HasVodkaLauncherOrSetup -Dir $targetDir)) {
        Write-Err "Select the folder containing vodka.exe. No VODKA runner was found in '$targetDir'."
        return $null
    }
    if (-not $nativeMode -and $runnerExes.Count -eq 0 -and $Mode -eq 'install' -and (Test-HasBogdyLauncherExe -Dir $targetDir)) {
        $runtime = Resolve-BogdyRuntimeFromEnv
        if ([string]::IsNullOrWhiteSpace($runtime)) { return $null }
        $runtimeExes = @(Get-RunnerExesInDir $runtime)
        Write-Info "VIctory-Bogdy Launcher is not the game runtime. Using $runtime"
        Write-Ok "Runner verified: $($runtimeExes -join ', ') in $runtime"
        return [PSCustomObject]@{
            DirPath    = $runtime
            RunnerExes = $runtimeExes
        }
    }

    if ($runnerExes.Count -gt 0) {
        Write-Ok "Runner verified: $($runnerExes -join ', ') in $targetDir"
    } elseif ($nativeMode) {
        Write-Ok "Native runtime verified in $targetDir"
    } elseif ($Mode -eq 'uninstall' -and (Test-HasViseInstalled -Dir $targetDir)) {
        Write-Ok "Existing VISE installation detected in $targetDir"
    } else {
        $exes = @(Get-ChildItem -LiteralPath $targetDir -Filter '*.exe' -File -ErrorAction SilentlyContinue |
            Where-Object Extension -IEQ '.exe')
        $eligible = @($exes | Where-Object { -not (Test-IsNotRunnerName $_.Name) } |
            Select-Object -ExpandProperty Name)
        if ($Mode -eq 'install' -and $exes.Count -gt 0 -and $eligible.Count -eq 0) {
            Write-Err "No runner executable was found in '$targetDir'. Select the runner folder."
            return $null
        }
        Write-Warn "No supported runner executable was found in '$targetDir'."
        if ($ConfirmUnknown) {
            $confirm = Read-PromptLine '  Continue with this folder anyway (custom/renamed runner)? [y/N]: '
            if ($null -eq $confirm -or $confirm.Trim() -notmatch '^[Yy]') { return $null }
            $runnerExes = $eligible
        }
    }

    return [PSCustomObject]@{
        DirPath    = $targetDir
        RunnerExes = $runnerExes
    }
}

function Resolve-TargetRunnerFolder {
    param(
        [Parameter(Mandatory = $true)][string]$Mode # 'install' or 'uninstall'
    )

    Write-Info 'Scanning for runner folders and launcher-managed builds...'
    $detected = @(Find-CandidateRunnerFolders)

    while ($true) {
        Write-Host ''
        if ($detected.Count -gt 0) {
            Write-Host '  Detected runner folder(s):' -ForegroundColor White
            for ($i = 0; $i -lt $detected.Count; $i++) {
                $item = $detected[$i]
                $tags = [System.Collections.Generic.List[string]]::new()
                if (-not [string]::IsNullOrWhiteSpace($item.ExeName)) { $tags.Add($item.ExeName) }
                if (-not [string]::IsNullOrWhiteSpace($item.Label)) { $tags.Add($item.Label) }
                if ($item.IsRunning) { $tags.Add('RUNNING') }
                if ($item.ViseInstalled) { $tags.Add('VISE installed') }
                $tagText = "[$($tags -join ' | ')]"
                $color = if ($item.IsRunning) { 'Yellow' } elseif ($item.ViseInstalled) { 'Green' } else { 'Cyan' }
                Write-Host ("    [{0}] {1}  " -f ($i + 1), $item.DirPath) -NoNewline -ForegroundColor White
                Write-Host $tagText -ForegroundColor $color
            }
            Write-Host ''
            Write-Host '  Enter a number above, paste/drag-and-drop a folder (or runner .exe),' -ForegroundColor Gray
            Write-Host '  type B to open Folder Browser, or press Enter / 0 to cancel.' -ForegroundColor Gray
        } else {
            Write-Warn 'No runner folders were auto-detected.'
            Write-Host ''
            Write-Host '  Paste or drag-and-drop your runner folder (or runner .exe) below,' -ForegroundColor Gray
            Write-Host '  type B to open Folder Browser, or press Enter / 0 to cancel.' -ForegroundColor Gray
        }
        Write-Host ''

        $rawInput = Read-PromptLine '  Target folder > '
        if ($null -eq $rawInput) { return $null }
        $trimmed = $rawInput.Trim()
        if ([string]::IsNullOrWhiteSpace($trimmed) -or $trimmed -eq '0' -or $trimmed -ieq 'q' -or $trimmed -ieq 'cancel') {
            return $null
        }

        $chosenPath = ''
        if ($trimmed -ieq 'b' -or $trimmed -ieq 'browse') {
            $chosenPath = Show-FolderBrowserDialog
            if ([string]::IsNullOrWhiteSpace($chosenPath)) {
                continue
            }
        } elseif ($trimmed -match '^\d+$') {
            $idx = [int]$trimmed - 1
            if ($idx -ge 0 -and $idx -lt $detected.Count) {
                $chosenPath = $detected[$idx].DirPath
            } else {
                Write-Warn "Invalid selection '$trimmed'. Pick 1..$($detected.Count) or paste a folder path."
                continue
            }
        } else {
            $chosenPath = Sanitize-UserPath $trimmed
        }

        if ([string]::IsNullOrWhiteSpace($chosenPath)) {
            Write-Warn 'Empty path. Please try again.'
            continue
        }

        $selection = Resolve-ExplicitTargetPath -RawPath $chosenPath -Mode $Mode -ConfirmUnknown
        if ($null -ne $selection) { return $selection }
    }
}

function Wait-ForRunnerClosed {
    param(
        [Parameter(Mandatory = $true)][string]$TargetDir,
        [bool]$Interactive = $true
    )
    while ($true) {
        $runningHere = @(Get-RunningRunners -TargetDir $TargetDir)
        if ($runningHere.Count -eq 0) {
            return $true
        }
        $names = ($runningHere | ForEach-Object { "$($_.Name) (PID $($_.Pid))" }) -join ', '
        Write-Host ''
        Write-Warn "Runner is currently running from this folder: $names"
        Write-Host '      Please close the runner before installing/uninstalling so DLLs are not locked.' -ForegroundColor Yellow
        if (-not $Interactive) {
            return $false
        }
        $ans = Read-PromptLine '  Press Enter to re-check after closing, or type C to cancel: '
        if ($null -eq $ans -or $ans.Trim() -ieq 'c' -or $ans.Trim() -ieq 'cancel') {
            return $false
        }
    }
}

# Packs that players had already added by hand before VISE shipped them.
function Test-FormerCommunityLocale {
    param([Parameter(Mandatory = $true)][string]$Rel)
    return $Rel -in @('plugins/locales/ko-KR.json', 'plugins/locales/vi.json')
}

# Old in-place installs could record unrelated runner files. Apply the same
# payload boundaries on install and uninstall, even to a recorded path.
function Test-ManagedPayload {
    param([Parameter(Mandatory = $true)][string]$Rel)
    if ($Rel -match '[:\x00-\x1f]|(^|/)(\.{1,2}|\.data)(/|$)|//|[. ](/|$)' -or
        [System.IO.Path]::IsPathRooted($Rel)) { return $false }
    return (
        $Rel -in @('xinput1_4.dll', 'vise_core.dll', 'ViceHook.dll', 'ViceHook.ini', 'vise-bundle.json', 'vise.ini', 'vise.log',
                   'mods/README.txt', 'mods/stream/README.txt', 'plugins/locales/README.txt') -or
        $Rel -match '^plugins/locales/[^/]+\.json$' -or
        $Rel -match '^plugins/(\.disabled/)?[^/]+\.asi$' -or
        $Rel -match '^plugins/Kerosene/.+$' -or
        $Rel -match '^profiles/[^/]+\.json$' -or
        $Rel -match '^tools/[^/]+\.(py|ps1|sh|json)$' -or
        $Rel -match '^scripts/.+\.(luau|png|wav)$'
    )
}

# When a bundle is extracted directly into the runner folder without SHA256SUMS.txt,
# identify only known VISE-shipped runtime/manifest files present on disk so personal
# plugins, scripts, mods, and saves are never claimed by the install manifest.
function Get-InPlaceFallbackFiles {
    param([Parameter(Mandatory = $true)][string]$Dir)
    $candidates = [System.Collections.Generic.List[string]]::new()
    foreach ($base in @(
        'xinput1_4.dll',
        'vise_core.dll',
        'ViceHook.dll',
        'ViceHook.ini',
        'vise-bundle.json',
        'profiles/1.0.2.1.json',
        'profiles/natives.1.0.2.1.json',
        'plugins/.disabled/hello.asi',
        'plugins/.disabled/vise-console.asi',
        'plugins/locales/README.txt',
        'plugins/locales/de.json',
        'plugins/locales/es.json',
        'plugins/locales/fr.json',
        'plugins/locales/pt-BR.json',
        'plugins/locales/ru.json',
        'plugins/locales/tr.json',
        'plugins/locales/zh-TW.json',
        'tools/vise-manage.py',
        'tools/vise-manage.ps1',
        'tools/vise-manage.sh',
        'tools/validate-luau-scripts.py',
        'tools/ragetools-pr-patches.json'
    )) {
        $candidates.Add($base)
    }

    $bundleManifestPath = Join-Path $Dir 'vise-bundle.json'
    if ([System.IO.File]::Exists($bundleManifestPath)) {
        try {
            $bm = [System.IO.File]::ReadAllText($bundleManifestPath) | ConvertFrom-Json
            if ($null -ne $bm -and $bm.PSObject.Properties['schema'] -and $bm.schema -ceq 'vise.bundle_manifest.v1') {
                foreach ($scalarProp in @('entry_proxy', 'core_library')) {
                    if ($bm.PSObject.Properties[$scalarProp] -and -not [string]::IsNullOrWhiteSpace([string]$bm.$scalarProp)) {
                        $normItem = ([string]$bm.$scalarProp) -replace '\\', '/'
                        $candidates.Add($normItem)
                    }
                }
                foreach ($listProp in @('compat_libraries', 'bundled_plugins')) {
                    if ($bm.PSObject.Properties[$listProp] -and $null -ne $bm.$listProp) {
                        foreach ($entry in @($bm.$listProp)) {
                            if (-not [string]::IsNullOrWhiteSpace([string]$entry)) {
                                $normEntry = ([string]$entry) -replace '\\', '/'
                                $candidates.Add($normEntry)
                            }
                        }
                    }
                }
            }
        } catch {}
    }

    $found = @{}
    foreach ($raw in $candidates) {
        $rel = ($raw -replace '\\', '/').Trim()
        # An in-place community translation is not proof of a bundled pack.
        if (Test-FormerCommunityLocale -Rel $rel) { continue }
        if ($found.ContainsKey($rel) -or -not (Test-ManagedPayload -Rel $rel)) { continue }
        $liveRel = Resolve-DisabledRel -Dir $Dir -Rel $rel
        $full = Join-Path $Dir ($liveRel -replace '/', '\')
        if ([System.IO.File]::Exists($full)) {
            $found[$rel] = Get-FileSha256Lower -LiteralPath $full
        }
    }
    return $found
}

function Copy-DirectoryRecursiveTracked {
    param(
        [Parameter(Mandatory = $true)][string]$SourceDir,
        [Parameter(Mandatory = $true)][string]$DestRoot,
        [Parameter(Mandatory = $true)][string]$RelRoot,
        [Parameter(Mandatory = $true)][AllowEmptyCollection()][System.Collections.Generic.List[string]]$TrackedFiles,
        [Parameter(Mandatory = $true)][bool]$SameFolder,
        [Parameter(Mandatory = $true)][hashtable]$OldHashes,
        [Parameter(Mandatory = $true)][System.Collections.IDictionary]$NewHashes,
        [Parameter(Mandatory = $true)][AllowEmptyCollection()][System.Collections.Stack]$Journal,
        [string[]]$PreserveIfExists = @(),
        [string]$SkipFile = '',
        [AllowNull()][hashtable]$VerifiedFiles = $null
    )
    $normSrc = Normalize-DirPath $SourceDir
    if ([string]::IsNullOrWhiteSpace($normSrc) -or -not [System.IO.Directory]::Exists($normSrc)) {
        return 0
    }
    $destBase = Join-Path $DestRoot $RelRoot
    Ensure-Directory -DirPath $destBase

    $preserveSet = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
    foreach ($pf in $PreserveIfExists) {
        [void]$preserveSet.Add(($pf -replace '\\', '/'))
    }

    $count = 0
    $files = @(Get-ChildItem -LiteralPath $normSrc -File -Recurse -ErrorAction Stop)
    foreach ($f in $files) {
        $relInside = $f.FullName.Substring($normSrc.Length).TrimStart('\', '/')
        $relTarget = ($RelRoot + '/' + ($relInside -replace '\\', '/'))
        if (-not (Test-ManagedPayload -Rel $relTarget)) { continue }
        if ($relTarget -ieq $SkipFile) { continue }
        # With SHA256SUMS.txt present, a file that is not in the list was never verified.
        if ($null -ne $VerifiedFiles -and -not $VerifiedFiles.ContainsKey($relTarget)) { continue }
        $trackKey = $relTarget
        if ($SameFolder -and -not $OldHashes[$trackKey]) {
            if ($relTarget -match '^(plugins|scripts)/\.disabled/([^/]+)$') {
                $activeKey = "$($Matches[1])/$($Matches[2])"
                if ($activeKey -ieq $SkipFile -or -not $OldHashes[$activeKey] -or [System.IO.File]::Exists((Join-Path $DestRoot ($activeKey -replace '/', '\')))) { continue }
                $trackKey = $activeKey
            } else {
                continue
            }
        }
        $destRel   = Resolve-DisabledRel -Dir $DestRoot -Rel $trackKey
        $destFile  = Join-Path $DestRoot ($destRel -replace '/', '\')
        if ($preserveSet.Contains($trackKey) -and [System.IO.File]::Exists($destFile)) {
            Write-Info "Preserved existing $trackKey"
            continue
        }
        $srcHash = Get-FileSha256Lower -LiteralPath $f.FullName
        $oldHash = $OldHashes[$trackKey]
        if ($SameFolder) {
            # Nothing is copied, so keep the earlier record: a differing file then counts as edited.
            $NewHashes[$trackKey] = $oldHash
        } else {
            # The file may be the player's own pack. Only replace our own unedited copy.
            if ((Test-FormerCommunityLocale -Rel $trackKey) -and [System.IO.File]::Exists($destFile) -and
                (-not $oldHash -or (Get-FileSha256Lower -LiteralPath $destFile) -cne $oldHash)) {
                Write-Info "Preserved existing $destRel"
                continue
            }
            $plugin = $trackKey -like 'plugins/*.asi'
            if (($plugin -or $trackKey -like 'scripts/*') -and [System.IO.File]::Exists($destFile)) {
                $current = Get-FileSha256Lower -LiteralPath $destFile
                if ($current -cne $srcHash) {
                    if (-not $oldHash -or ($plugin -and $current -cne $oldHash)) {
                        $bak = Backup-PreVise -LiteralPath $destFile
                        Write-Info "Backed up $destRel to $bak"
                    } elseif ($current -cne $oldHash) {
                        Write-Warn "Kept your edited $destRel (delete it and reinstall to get the new version)"
                        $NewHashes[$trackKey] = $oldHash
                        $TrackedFiles.Add($trackKey)
                        continue
                    }
                }
            }
            Write-InstallFile -Source $f.FullName -Destination $destFile -Journal $journal
            $NewHashes[$trackKey] = $srcHash
        }
        $TrackedFiles.Add($trackKey)
        $count++
    }
    return $count
}

# ---------------------------------------------------------------------------
# ViceHook.ini & VISE Menu Keybind Helpers
# ---------------------------------------------------------------------------
function Get-ViseMenuToggleVkFromSettings {
    param([Parameter(Mandatory = $true)][string]$TargetDir)
    $settingsPath = Join-Path $TargetDir 'plugins\vise-menu-settings.json'
    if (-not [System.IO.File]::Exists($settingsPath)) { return 0 }
    try {
        $data = [System.IO.File]::ReadAllText($settingsPath) | ConvertFrom-Json
        if ($null -ne $data) {
            if ($data.PSObject.Properties['ui'] -and $null -ne $data.ui -and $data.ui.PSObject.Properties['toggle_vk']) {
                return [int]$data.ui.toggle_vk
            }
            if ($data.PSObject.Properties['toggle_vk']) {
                return [int]$data.toggle_vk
            }
        }
    } catch {}
    return 0
}

function Get-ViseMenuToggleKeyLabel {
    param([int]$ToggleVk)
    switch ($ToggleVk) {
        115 { return 'F4' }
        116 { return 'F5' }
        119 { return 'F8' }
        120 { return 'F9' }
        36  { return 'Home' }
        default { return 'Insert' }
    }
}

# Returns updated ViceHook.ini text with reload_key=145 (VK_SCROLL) added under
# [keys] when missing, or $null if [keys] already defines reload_key.
function Get-UpdatedViceHookIniText {
    param([Parameter(Mandatory = $true)][AllowEmptyString()][string]$Text)
    $rawLines = @($Text -split '\r?\n')
    # Trim a single trailing empty element produced by a final newline.
    if ($rawLines.Count -gt 0 -and $rawLines[$rawLines.Count - 1] -eq '') {
        if ($rawLines.Count -eq 1) {
            $rawLines = @()
        } else {
            $rawLines = @($rawLines[0..($rawLines.Count - 2)])
        }
    }

    $inKeys = $false
    $keysHeaderIndex = -1
    for ($idx = 0; $idx -lt $rawLines.Count; $idx++) {
        $line = $rawLines[$idx]
        if ($line -match '^\s*\[([^\]]+)\]\s*(?:[#;].*)?$') {
            $sec = $Matches[1].Trim()
            if ($sec -ieq 'keys') {
                $inKeys = $true
                if ($keysHeaderIndex -lt 0) { $keysHeaderIndex = $idx }
            } else {
                $inKeys = $false
            }
            continue
        }
        if ($inKeys -and $line -match '^\s*reload_key\s*=') {
            return $null
        }
    }

    $outLines = [System.Collections.Generic.List[string]]::new()
    if ($keysHeaderIndex -ge 0) {
        for ($idx = 0; $idx -lt $rawLines.Count; $idx++) {
            $outLines.Add($rawLines[$idx])
            if ($idx -eq $keysHeaderIndex) {
                $outLines.Add('reload_key=145')
            }
        }
    } else {
        foreach ($l in $rawLines) { $outLines.Add($l) }
        if ($outLines.Count -gt 0 -and -not [string]::IsNullOrWhiteSpace($outLines[$outLines.Count - 1])) {
            $outLines.Add('')
        }
        $outLines.Add('[keys]')
        $outLines.Add('reload_key=145')
    }
    return (($outLines.ToArray()) -join "`r`n") + "`r`n"
}

# ---------------------------------------------------------------------------
# xinput1_4_orig.dll chaining and Kerosene extra-hotkey neutralization.
# The marker scan must agree with adapters/xinput1_4/orig_chain.hpp and
# scripts/vise-manage.py: a file is VISE only when it positively carries
# VISE_XINPUT, vise_xinput_, vise_core.dll, or a vise_xinput_ export.
# "vise_proxy_" alone is not a marker. An unreadable image is not preserved.
# ---------------------------------------------------------------------------
$script:ViseXInputScanReady = $false
$script:ViseXInputScanSource = @'
using System;

public static class ViseXInputIdentify
{
    public static bool IsVise(byte[] data)
    {
        if (data == null || data.Length == 0) return false;
        return HasMarker(data) || HasViseExport(data);
    }

    static bool ContainsBytes(byte[] data, byte[] needle)
    {
        if (needle == null || needle.Length == 0 || data.Length < needle.Length) return false;
        int last = data.Length - needle.Length;
        for (int i = 0; i <= last; i++)
        {
            int j = 0;
            for (; j < needle.Length; j++)
            {
                if (data[i + j] != needle[j]) break;
            }
            if (j == needle.Length) return true;
        }
        return false;
    }

    static bool ContainsAsciiCi(byte[] data, string literal)
    {
        if (literal == null || literal.Length == 0 || data.Length < literal.Length) return false;
        int last = data.Length - literal.Length;
        for (int i = 0; i <= last; i++)
        {
            int j = 0;
            for (; j < literal.Length; j++)
            {
                int ch = data[i + j];
                if (ch >= 'A' && ch <= 'Z') ch = ch - 'A' + 'a';
                char expect = literal[j];
                if (expect >= 'A' && expect <= 'Z') expect = (char)(expect - 'A' + 'a');
                if (ch != expect) break;
            }
            if (j == literal.Length) return true;
        }
        return false;
    }

    static bool ContainsUtf16Ascii(byte[] data, string literal, bool ignoreCase)
    {
        if (literal == null || literal.Length == 0) return false;
        int bytes = literal.Length * 2;
        if (data.Length < bytes) return false;
        int last = data.Length - bytes;
        for (int i = 0; i <= last; i++)
        {
            int j = 0;
            for (; j < literal.Length; j++)
            {
                int ch = data[i + (j * 2)];
                if (data[i + (j * 2) + 1] != 0) break;
                if (ignoreCase && ch >= 'A' && ch <= 'Z') ch = ch - 'A' + 'a';
                char expect = literal[j];
                if (ignoreCase && expect >= 'A' && expect <= 'Z') expect = (char)(expect - 'A' + 'a');
                if (ch != expect) break;
            }
            if (j == literal.Length) return true;
        }
        return false;
    }

    static bool HasMarker(byte[] data)
    {
        byte[] exact = { (byte)'V', (byte)'I', (byte)'S', (byte)'E', (byte)'_', (byte)'X', (byte)'I', (byte)'N', (byte)'P', (byte)'U', (byte)'T' };
        if (ContainsBytes(data, exact)) return true;
        if (ContainsUtf16Ascii(data, "VISE_XINPUT", false)) return true;
        if (ContainsAsciiCi(data, "vise_xinput_") || ContainsAsciiCi(data, "vise_core.dll")) return true;
        if (ContainsUtf16Ascii(data, "vise_xinput_", true) || ContainsUtf16Ascii(data, "vise_core.dll", true)) return true;
        return false;
    }

    static bool TryU16(byte[] data, int offset, out ushort value)
    {
        value = 0;
        if (offset < 0 || offset > data.Length || data.Length - offset < 2) return false;
        value = (ushort)(data[offset] | (data[offset + 1] << 8));
        return true;
    }

    static bool TryU32(byte[] data, int offset, out uint value)
    {
        value = 0;
        if (offset < 0 || offset > data.Length || data.Length - offset < 4) return false;
        value = (uint)data[offset]
            | ((uint)data[offset + 1] << 8)
            | ((uint)data[offset + 2] << 16)
            | ((uint)data[offset + 3] << 24);
        return true;
    }

    static bool RvaToOffset(uint rva, uint[] va, uint[] vs, uint[] rp, uint[] rs, int count, out uint fileOff)
    {
        fileOff = 0;
        for (int i = 0; i < count; i++)
        {
            uint span = vs[i] > rs[i] ? vs[i] : rs[i];
            if (span == 0 || rva < va[i]) continue;
            uint delta = rva - va[i];
            if (delta >= span || delta >= rs[i]) continue;
            uint off = rp[i] + delta;
            if (off < rp[i]) continue;
            fileOff = off;
            return true;
        }
        return false;
    }

    static bool ExportNameIsVise(byte[] data, int offset, int length)
    {
        string prefix = "vise_xinput_";
        if (length < prefix.Length || offset < 0 || offset > data.Length || data.Length - offset < length) return false;
        for (int i = 0; i < prefix.Length; i++)
        {
            int ch = data[offset + i];
            if (ch >= 'A' && ch <= 'Z') ch = ch - 'A' + 'a';
            if (ch != prefix[i]) return false;
        }
        return true;
    }

    static bool HasViseExport(byte[] data)
    {
        if (data.Length < 64 || data[0] != (byte)'M' || data[1] != (byte)'Z') return false;
        uint eLfanew;
        if (!TryU32(data, 60, out eLfanew)) return false;
        if (eLfanew < 64 || eLfanew > (uint)data.Length || ((uint)data.Length - eLfanew) < 24) return false;
        int pe = (int)eLfanew;
        if (data[pe] != 0x50 || data[pe + 1] != 0x45 || data[pe + 2] != 0 || data[pe + 3] != 0) return false;
        int coff = pe + 4;
        ushort machine, sections, optSize;
        if (!TryU16(data, coff, out machine) || !TryU16(data, coff + 2, out sections) || !TryU16(data, coff + 16, out optSize)) return false;
        if (machine != 0x8664 || optSize < 112) return false;
        int optional = coff + 20;
        if (optional > data.Length || data.Length - optional < optSize) return false;
        ushort magic;
        uint dirCount;
        if (!TryU16(data, optional, out magic) || !TryU32(data, optional + 108, out dirCount)) return false;
        if (magic != 0x20B || dirCount < 1 || optSize < 120) return false;
        uint exportRva, exportSize;
        if (!TryU32(data, optional + 112, out exportRva) || !TryU32(data, optional + 116, out exportSize)) return false;
        if (exportRva == 0 || exportSize == 0) return false;

        const int maxSections = 96;
        uint[] virtAddr = new uint[maxSections];
        uint[] virtSize = new uint[maxSections];
        uint[] rawPtr = new uint[maxSections];
        uint[] rawSize = new uint[maxSections];
        int sectionTable = optional + optSize;
        int stored = 0;
        int wanted = sections < maxSections ? sections : maxSections;
        for (int i = 0; i < wanted; i++)
        {
            int entry = sectionTable + (i * 40);
            uint vs, va, rs, rp;
            if (!TryU32(data, entry + 8, out vs) || !TryU32(data, entry + 12, out va) ||
                !TryU32(data, entry + 16, out rs) || !TryU32(data, entry + 20, out rp)) break;
            virtSize[stored] = vs;
            virtAddr[stored] = va;
            rawSize[stored] = rs;
            rawPtr[stored] = rp;
            stored++;
        }

        uint exportOff;
        if (!RvaToOffset(exportRva, virtAddr, virtSize, rawPtr, rawSize, stored, out exportOff)) return false;
        uint nameCount, namesRva;
        if (!TryU32(data, (int)exportOff + 24, out nameCount) || !TryU32(data, (int)exportOff + 32, out namesRva)) return false;
        uint namesOff;
        if (!RvaToOffset(namesRva, virtAddr, virtSize, rawPtr, rawSize, stored, out namesOff)) return false;
        if (nameCount > 65536u) nameCount = 65536u;
        for (uint index = 0; index < nameCount; index++)
        {
            long slotLong = (long)namesOff + ((long)index * 4L);
            if (slotLong > int.MaxValue) break;
            uint nameRva;
            if (!TryU32(data, (int)slotLong, out nameRva)) break;
            uint nameOff;
            if (!RvaToOffset(nameRva, virtAddr, virtSize, rawPtr, rawSize, stored, out nameOff)) continue;
            if (nameOff > int.MaxValue) continue;
            int cursor = (int)nameOff;
            int start = cursor;
            while (cursor < data.Length && (cursor - start) < 512 && data[cursor] != 0) cursor++;
            if (cursor >= data.Length || data[cursor] != 0) continue;
            if (ExportNameIsVise(data, start, cursor - start)) return true;
        }
        return false;
    }
}
'@

$script:KeroseneExtraHotkeys = @(
    'clean_key',
    'ghost_key',
    'noclip_key',
    'first_person_key',
    'waypoint_key',
    'undo_teleport_key',
    'auto_drive_key',
    'vehicle_jump_key',
    'restore_character_key',
    'spooner_key'
)

function Initialize-ViseXInputScan {
    if ($script:ViseXInputScanReady) { return }
    if (-not ('ViseXInputIdentify' -as [type])) {
        Add-Type -TypeDefinition $script:ViseXInputScanSource -Language CSharp
    }
    $script:ViseXInputScanReady = $true
}

function Test-IsViseXInputBytes {
    param([byte[]]$Data)
    if ($null -eq $Data -or $Data.Length -eq 0) { return $false }
    Initialize-ViseXInputScan
    return [ViseXInputIdentify]::IsVise($Data)
}

function Read-XInputImageBytes {
    param([Parameter(Mandatory = $true)][string]$LiteralPath)
    try {
        $length = (Get-Item -LiteralPath $LiteralPath -ErrorAction Stop).Length
    } catch {
        throw "Cannot inspect '$LiteralPath': $($_.Exception.Message)"
    }
    if ($length -gt 256MB) {
        throw "'$LiteralPath' exceeds maximum inspection size (256MB)."
    }
    try {
        return [System.IO.File]::ReadAllBytes($LiteralPath)
    } catch {
        Set-InstallErrorPath -Exception $_.Exception -Path $LiteralPath
        throw
    }
}

function Read-PreservedXInputOrig {
    param([Parameter(Mandatory = $true)][string]$Dir)
    $orig = Join-Path $Dir 'xinput1_4_orig.dll'
    if (-not [System.IO.File]::Exists($orig) -or (Test-IsReparsePointPath $orig)) { return $null }
    $digest = Get-FileSha256Lower -LiteralPath $orig
    $best = $null
    $bestTime = [DateTime]::MinValue
    foreach ($name in @($MANIFEST_NAME, $CLI_MANIFEST_NAME)) {
        $path = Join-Path $Dir $name
        if (-not [System.IO.File]::Exists($path)) { continue }
        try {
            $data = [System.IO.File]::ReadAllText($path) | ConvertFrom-Json
            if ($null -eq $data -or -not $data.PSObject.Properties['preserved_xinput_orig']) { continue }
            $rec = $data.preserved_xinput_orig
            if ($null -eq $rec) { continue }
            $rel = [string]$rec.path
            $sha = [string]$rec.sha256
            $action = [string]$rec.action
            if ($rel -ne 'xinput1_4_orig.dll' -or $sha -notmatch '^[0-9a-fA-F]{64}$') { continue }
            if ($sha.ToLowerInvariant() -cne $digest) { continue }
            if ($action -notin @('preserved', 'replaced_vise_orig')) { $action = 'preserved' }
            $mtime = [System.IO.File]::GetLastWriteTimeUtc($path)
            if ($null -eq $best -or $mtime -ge $bestTime) {
                $bestTime = $mtime
                $best = @{ path = 'xinput1_4_orig.dll'; sha256 = $sha.ToLowerInvariant(); action = $action }
            }
        } catch {
            continue
        }
    }
    return $best
}

# Copy a proven non-VISE xinput1_4.dll to xinput1_4_orig.dll before VISE replaces it.
# Returns the journal record, or $null when nothing new was written.
function Save-CustomXInputOrig {
    param(
        [Parameter(Mandatory = $true)][string]$TargetDir,
        [Parameter(Mandatory = $true)][string]$LivePath,
        [Parameter(Mandatory = $true)][hashtable]$InstallRecord,
        [Parameter(Mandatory = $true)][AllowEmptyCollection()][System.Collections.Stack]$Journal
    )
    $bundlePath = Join-Path $BundleDir 'xinput1_4.dll'
    $current = Get-FileSha256Lower -LiteralPath $LivePath
    $bundleHash = Get-FileSha256Lower -LiteralPath $bundlePath
    $recorded = [string]$InstallRecord.Hashes['xinput1_4.dll']
    if ($current -ceq $bundleHash -or ($recorded -and $current -ceq $recorded)) {
        return $null
    }
    $liveBytes = Read-XInputImageBytes -LiteralPath $LivePath
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        $digest = ([System.BitConverter]::ToString($sha.ComputeHash($liveBytes))).Replace('-', '').ToLowerInvariant()
    } finally {
        $sha.Dispose()
    }
    if ($digest -cne $current) {
        throw "File changed while preserving '$LivePath'. Retry the install."
    }
    if (Test-IsViseXInputBytes -Data $liveBytes) {
        Write-Info 'Existing xinput1_4.dll is a VISE binary, so it was not copied to xinput1_4_orig.dll.'
        return $null
    }

    $orig = Join-Path $TargetDir 'xinput1_4_orig.dll'
    if (Test-IsReparsePointPath $orig) {
        throw "Refusing to follow symlink inside managed directory: $orig"
    }
    if ([System.IO.Directory]::Exists($orig)) {
        throw "Expected a regular file at $orig"
    }
    $replaceViseOrig = $false
    if ([System.IO.File]::Exists($orig)) {
        $origBytes = Read-XInputImageBytes -LiteralPath $orig
        $replaceViseOrig = Test-IsViseXInputBytes -Data $origBytes
        if (-not $replaceViseOrig) {
            Write-Ok 'Existing non-VISE xinput1_4_orig.dll left unchanged'
            return $null
        }
    }

    $temp = Join-Path ([System.IO.Path]::GetTempPath()) ('.vise-xorig-' + [System.IO.Path]::GetRandomFileName())
    try {
        [System.IO.File]::WriteAllBytes($temp, $liveBytes)
        Write-InstallFile -Source $temp -Destination $orig -Journal $Journal
    } finally {
        if ([System.IO.File]::Exists($temp)) { [System.IO.File]::Delete($temp) }
    }
    if ((Get-FileSha256Lower -LiteralPath $orig) -cne $current) {
        throw "File changed while preserving '$LivePath'. Retry the install."
    }
    $action = if ($replaceViseOrig) { 'replaced_vise_orig' } else { 'preserved' }
    if ($replaceViseOrig) {
        Write-Ok 'Replaced a VISE xinput1_4_orig.dll with the custom proxy'
    } else {
        Write-Ok 'Preserved custom xinput1_4.dll as xinput1_4_orig.dll'
    }
    return @{ path = 'xinput1_4_orig.dll'; sha256 = $current; action = $action }
}

function Restore-PreservedXInputOrig {
    param(
        [Parameter(Mandatory = $true)][string]$TargetDir,
        $Record,
        [Parameter(Mandatory = $true)][bool]$KeepProxy
    )
    if ($KeepProxy -or $null -eq $Record) { return }
    $orig = Join-Path $TargetDir 'xinput1_4_orig.dll'
    if (-not [System.IO.File]::Exists($orig) -or (Test-IsReparsePointPath $orig)) { return }
    $digest = Get-FileSha256Lower -LiteralPath $orig
    if ($digest -cne [string]$Record.sha256) { return }
    $xinput = Join-Path $TargetDir 'xinput1_4.dll'
    if (Test-IsReparsePointPath $xinput) { return }
    if (-not [System.IO.File]::Exists($xinput) -and -not [System.IO.Directory]::Exists($xinput)) {
        Move-InstallPath -Source $orig -Destination $xinput
        Write-Ok 'Restored pre-existing xinput1_4.dll from xinput1_4_orig.dll'
        return
    }
    if ([System.IO.File]::Exists($xinput) -and (Get-FileSha256Lower -LiteralPath $xinput) -ceq $digest) {
        [System.IO.File]::Delete($orig)
    }
}

function Get-ChildPathInsensitive {
    param(
        [Parameter(Mandatory = $true)][string]$Parent,
        [Parameter(Mandatory = $true)][string]$Name
    )
    if ([string]::IsNullOrWhiteSpace($Parent) -or -not (Test-Path -LiteralPath $Parent)) { return '' }
    if (Test-IsReparsePointPath $Parent) {
        throw "Refusing to follow symlink inside managed directory: $Parent"
    }
    $direct = Join-Path $Parent $Name
    if (Test-Path -LiteralPath $direct) { return $direct }
    if (-not [System.IO.Directory]::Exists($Parent)) { return '' }
    foreach ($entry in [System.IO.Directory]::EnumerateFileSystemEntries($Parent)) {
        if ([System.IO.Path]::GetFileName($entry) -ieq $Name) { return $entry }
    }
    return ''
}

function Get-KeroseneSettingsDestination {
    param([Parameter(Mandatory = $true)][string]$TargetDir)
    $plugins = Get-ChildPathInsensitive -Parent $TargetDir -Name 'plugins'
    if ([string]::IsNullOrWhiteSpace($plugins)) { return '' }
    $asi = Get-ChildPathInsensitive -Parent $plugins -Name 'Kerosene.asi'
    $asiPresent = $false
    if (-not [string]::IsNullOrWhiteSpace($asi)) {
        $asiPresent = [System.IO.File]::Exists($asi) -and -not (Test-IsReparsePointPath $asi)
    }
    $kdir = Get-ChildPathInsensitive -Parent $plugins -Name 'Kerosene'
    $settings = ''
    if (-not [string]::IsNullOrWhiteSpace($kdir)) {
        if ([System.IO.Directory]::Exists($kdir) -or (Test-IsReparsePointPath $kdir)) {
            $settings = Get-ChildPathInsensitive -Parent $kdir -Name 'settings.ini'
        }
    }
    if (-not [string]::IsNullOrWhiteSpace($settings)) { return $settings }
    if (-not $asiPresent) { return '' }
    $parent = if (-not [string]::IsNullOrWhiteSpace($kdir)) { $kdir } else { Join-Path $plugins 'Kerosene' }
    return (Join-Path $parent 'settings.ini')
}

function Get-NeutralizedKeroseneSettingsBytes {
    param([byte[]]$Raw)
    if ($null -eq $Raw -or $Raw.Length -eq 0) { return $null }
    $enc = [System.Text.Encoding]::GetEncoding(28591)
    $text = $enc.GetString($Raw)
    $bom = ''
    if ($text.Length -ge 3 -and [int][char]$text[0] -eq 0xEF -and [int][char]$text[1] -eq 0xBB -and [int][char]$text[2] -eq 0xBF) {
        $bom = $text.Substring(0, 3)
        $text = $text.Substring(3)
    }
    $known = @{}
    foreach ($key in $script:KeroseneExtraHotkeys) { $known[$key] = $true }
    $changed = $false
    $sb = New-Object System.Text.StringBuilder
    [void]$sb.Append($bom)
    $assignRe = [regex]'^([ \t]*)([A-Za-z_][A-Za-z0-9_]*)([ \t]*=[ \t]*)(.*)$'
    $lines = New-Object System.Collections.Generic.List[string]
    $i = 0
    $n = $text.Length
    while ($i -lt $n) {
        $start = $i
        while ($i -lt $n) {
            $ch = $text[$i]
            if ($ch -eq "`n" -or $ch -eq "`r") { break }
            $i++
        }
        if ($i -lt $n) {
            if ($text[$i] -eq "`r" -and ($i + 1) -lt $n -and $text[$i + 1] -eq "`n") { $i += 2 }
            else { $i++ }
        }
        $lines.Add($text.Substring($start, $i - $start))
    }
    foreach ($line in $lines) {
        $ending = ''
        $body = [string]$line
        if ($body.EndsWith("`r`n")) {
            $ending = "`r`n"
            $body = $body.Substring(0, $body.Length - 2)
        } elseif ($body.EndsWith("`n")) {
            $ending = "`n"
            $body = $body.Substring(0, $body.Length - 1)
        } elseif ($body.EndsWith("`r")) {
            $ending = "`r"
            $body = $body.Substring(0, $body.Length - 1)
        }
        $stripped = $body.TrimStart()
        $skip = [string]::IsNullOrEmpty($stripped) -or $stripped.StartsWith(';') -or $stripped.StartsWith('#') -or $stripped.StartsWith('[')
        if (-not $skip) {
            $matched = $assignRe.Match($body)
            if ($matched.Success) {
                $key = $matched.Groups[2].Value.ToLowerInvariant()
                if ($known.ContainsKey($key)) {
                    $rest = $matched.Groups[4].Value
                    $valueMatch = [regex]::Match($rest, '^(\S*)(.*)$')
                    $value = if ($valueMatch.Success) { $valueMatch.Groups[1].Value } else { '' }
                    $tail = if ($valueMatch.Success) { $valueMatch.Groups[2].Value } else { '' }
                    if ($value.ToLowerInvariant() -eq 'auto') {
                        $changed = $true
                        [void]$sb.Append($matched.Groups[1].Value)
                        [void]$sb.Append($matched.Groups[2].Value)
                        [void]$sb.Append($matched.Groups[3].Value)
                        [void]$sb.Append('none')
                        [void]$sb.Append($tail)
                        [void]$sb.Append($ending)
                        continue
                    }
                }
            }
        }
        [void]$sb.Append($line)
    }
    if (-not $changed) { return $null }
    return ,$enc.GetBytes($sb.ToString())
}

function Get-QuietKeroseneSettingsBytes {
    param([byte[]]$Raw)
    $enc = [System.Text.Encoding]::GetEncoding(28591)
    $text = $enc.GetString($Raw)
    $bom = ''
    if ($text.StartsWith([string][char]0xEF + [char]0xBB + [char]0xBF)) {
        $bom = $text.Substring(0, 3)
        $text = $text.Substring(3)
    }
    $pattern = [regex]'(?im)(?:\A|(?<=[\r\n]))([ \t]*update_check[ \t]*=[ \t]*)([^;#\s]*)([^\r\n]*)'
    if ($pattern.IsMatch($text)) {
        $updated = $pattern.Replace($text, '${1}0${3}')
    } else {
        $newline = if ($text.Contains("`r`n")) { "`r`n" } elseif ($text.Contains("`r")) { "`r" } else { "`n" }
        $updated = 'update_check=0' + $newline + $text
    }
    if ($updated -ceq $text) { return $null }
    return ,$enc.GetBytes($bom + $updated)
}

function Get-DefaultKeroseneSettingsText {
    $lines = @(
        '; Written by VISE. Extra hotkeys are none so they do not collide with runner keys.'
        '; menu_key=auto keeps Kerosene''s own menu binding.'
        'menu_key=auto'
        'update_check=0'
    )
    foreach ($key in $script:KeroseneExtraHotkeys) {
        $lines += "$key=none"
    }
    return (($lines -join "`r`n") + "`r`n")
}

function Remove-TrackedKeroseneSettings {
    param(
        [Parameter(Mandatory = $true)][AllowEmptyCollection()][System.Collections.Generic.List[string]]$TrackedFiles,
        [Parameter(Mandatory = $true)][System.Collections.IDictionary]$NewHashes
    )
    $drop = @($NewHashes.Keys | Where-Object { [string]$_ -ieq 'plugins/Kerosene/settings.ini' })
    foreach ($key in $drop) { [void]$NewHashes.Remove($key) }
    for ($i = $TrackedFiles.Count - 1; $i -ge 0; $i--) {
        if ($TrackedFiles[$i] -ieq 'plugins/Kerosene/settings.ini') {
            $TrackedFiles.RemoveAt($i)
        }
    }
}

function Update-KeroseneAutoHotkeys {
    param(
        [Parameter(Mandatory = $true)][string]$TargetDir,
        [Parameter(Mandatory = $true)][AllowEmptyCollection()][System.Collections.Stack]$Journal,
        [Parameter(Mandatory = $true)][AllowEmptyCollection()][System.Collections.Generic.List[string]]$TrackedFiles,
        [Parameter(Mandatory = $true)][System.Collections.IDictionary]$NewHashes,
        [bool]$Keep = $false
    )
    $dest = Get-KeroseneSettingsDestination -TargetDir $TargetDir
    if ([string]::IsNullOrWhiteSpace($dest)) { return }
    if (Test-IsReparsePointPath $dest) {
        throw "Refusing to follow symlink inside managed directory: $dest"
    }
    if ([System.IO.Directory]::Exists($dest)) {
        throw "Expected a regular file at $dest"
    }
    if ($Keep) {
        Write-Ok 'Kerosene auto hotkeys left in place (--keep-kerosene-hotkeys)'
    }
    if ([System.IO.File]::Exists($dest)) {
        try {
            $raw = [System.IO.File]::ReadAllBytes($dest)
        } catch {
            Set-InstallErrorPath -Exception $_.Exception -Path $dest
            throw
        }
        $updated = if ($Keep) { $null } else { Get-NeutralizedKeroseneSettingsBytes -Raw $raw }
        $base = if ($null -eq $updated) { $raw } else { $updated }
        $quiet = Get-QuietKeroseneSettingsBytes -Raw $base
        if ($null -ne $quiet) { $updated = $quiet }
        if ($null -eq $updated) {
            Write-Ok 'Kerosene extra hotkeys already none or customized'
            return
        }
        $temp = Join-Path ([System.IO.Path]::GetTempPath()) ('.vise-khot-' + [System.IO.Path]::GetRandomFileName())
        try {
            [System.IO.File]::WriteAllBytes($temp, [byte[]]$updated)
            Write-InstallFile -Source $temp -Destination $dest -Journal $Journal
        } finally {
            if ([System.IO.File]::Exists($temp)) { [System.IO.File]::Delete($temp) }
        }
        Remove-TrackedKeroseneSettings -TrackedFiles $TrackedFiles -NewHashes $NewHashes
        if ($Keep) { Write-Ok 'Set Kerosene update_check=0 (hotkeys kept)' }
        else { Write-Ok 'Set Kerosene auto extra hotkeys to none and update_check=0 (menu_key and custom keys kept)' }
        return
    }
    $parent = Split-Path -Parent $dest
    if (Test-IsReparsePointPath $parent) {
        throw "Refusing to follow symlink inside managed directory: $parent"
    }
    $defaults = if ($Keep) { "update_check=0`r`n" } else { Get-DefaultKeroseneSettingsText }
    Write-InstallFile -Destination $dest -Text $defaults -Journal $Journal
    Remove-TrackedKeroseneSettings -TrackedFiles $TrackedFiles -NewHashes $NewHashes
    if ($Keep) { Write-Ok 'Wrote plugins/Kerosene/settings.ini with update_check=0 (hotkey defaults kept)' }
    else { Write-Ok 'Wrote plugins/Kerosene/settings.ini with menu_key=auto, update_check=0 and extra hotkeys set to none' }
}

# ---------------------------------------------------------------------------
# Trainer Menu Selection & Bundled Kerosene Archive Helpers
# ---------------------------------------------------------------------------
function Resolve-MenuChoiceValue {
    param([string]$Raw)
    if ([string]::IsNullOrWhiteSpace($Raw)) { return '' }
    switch ($Raw.Trim().ToLowerInvariant()) {
        'vise'          { return 'vise' }
        'vise-menu'     { return 'vise' }
        'default'       { return 'vise' }
        'kerosene'      { return 'kerosene' }
        'kerosene+vise' { return 'kerosene' }
        'both'          { return 'kerosene' }
        'kerosene-only' { return 'kerosene-only' }
        'kerosene_only' { return 'kerosene-only' }
        'keroseneonly'  { return 'kerosene-only' }
        'none'          { return 'none' }
        'off'           { return 'none' }
        default         { return $null }
    }
}

function Parse-InstallOptions {
    param([string[]]$Arguments)
    $result = @{
        MenuChoice              = ''
        KeroseneSource          = ''
        DisableBundledViceHook  = $false
        MigrateModsAsi          = $false
        KeepKeroseneHotkeys     = $false
        Error                   = ''
    }
    $i = 0
    while ($i -lt $Arguments.Count) {
        $arg = $Arguments[$i]
        if ([string]::IsNullOrWhiteSpace($arg)) { $i++; continue }
        $lower = $arg.ToLowerInvariant()
        if ($lower -in @('--no-trainer', '--without-menu')) {
            $result.MenuChoice = 'none'
            $i++
            continue
        }
        if ($lower -in @(
                '-disableexternalvicehook', '--disable-external-vicehook', '/disableexternalvicehook',
                '-replacebundledvicehook', '--replace-bundled-vicehook', '/replacebundledvicehook',
                '-disablebundledvicehook', '--disable-bundled-vicehook', '/disablebundledvicehook')) {
            $result.DisableBundledViceHook = $true
            $i++
            continue
        }
        if ($lower -in @('-migratemodsasi', '--migrate-mods-asi', '/migratemodsasi')) {
            $result.MigrateModsAsi = $true
            $i++
            continue
        }
        if ($lower -in @(
                '--keep-kerosene-hotkeys', '-keep-kerosene-hotkeys', '/keep-kerosene-hotkeys',
                '--keepkerosenehotkeys', '-keepkerosenehotkeys', '/keepkerosenehotkeys')) {
            $result.KeepKeroseneHotkeys = $true
            $i++
            continue
        }
        if ($lower -match '^(?:/|\-\-?)menu=(.+)$') {
            $parsed = Resolve-MenuChoiceValue -Raw $Matches[1]
            if ($null -eq $parsed -or [string]::IsNullOrWhiteSpace($parsed)) {
                $result.Error = "Invalid menu option '$($Matches[1])'. Expected: vise, kerosene, kerosene-only, or none."
                return $result
            }
            $result.MenuChoice = $parsed
            $i++
            continue
        }
        if ($lower -in @('-menu', '--menu', '/menu')) {
            if (($i + 1) -ge $Arguments.Count -or [string]::IsNullOrWhiteSpace($Arguments[$i + 1])) {
                $result.Error = "Missing value for $arg. Expected: vise, kerosene, kerosene-only, or none."
                return $result
            }
            $val = $Arguments[$i + 1]
            $parsed = Resolve-MenuChoiceValue -Raw $val
            if ($null -eq $parsed -or [string]::IsNullOrWhiteSpace($parsed)) {
                $result.Error = "Invalid menu option '$val'. Expected: vise, kerosene, kerosene-only, or none."
                return $result
            }
            $result.MenuChoice = $parsed
            $i += 2
            continue
        }
        if ($lower -match '^(?:/|\-\-?)(?:kerosene-url|keroseneurl|kerosene-zip|kerosenezip)=(.+)$') {
            $result.KeroseneSource = $Matches[1].Trim()
            $i++
            continue
        }
        if ($lower -in @('-keroseneurl', '--kerosene-url', '/keroseneurl', '-kerosenezip', '--kerosene-zip', '/kerosenezip')) {
            if (($i + 1) -ge $Arguments.Count -or [string]::IsNullOrWhiteSpace($Arguments[$i + 1])) {
                $result.Error = "Missing value for $arg."
                return $result
            }
            $result.KeroseneSource = $Arguments[$i + 1].Trim()
            $i += 2
            continue
        }
        $result.Error = "Unknown install option: $arg"
        return $result
    }
    return $result
}

function Select-TrainerMenuChoice {
    if (-not [string]::IsNullOrWhiteSpace($env:VISE_MENU)) {
        $envChoice = Resolve-MenuChoiceValue -Raw $env:VISE_MENU
        if ($null -eq $envChoice) {
            Write-Err "Invalid VISE_MENU value '$($env:VISE_MENU)'. Expected: vise, kerosene, kerosene-only, or none."
            return $null
        }
        Write-Info "Using trainer menu from VISE_MENU: $envChoice"
        return $envChoice
    }

    $options = @(
        @{
            Key    = 'vise'
            Num    = '1'
            Label  = 'VISE Menu (Default)'
            Detail = 'Insert on fresh install (preserves F4 on upgrade)'
            Color  = 'Green'
        },
        @{
            Key    = 'kerosene'
            Num    = '2'
            Label  = 'Kerosene + VISE Menu'
            Detail = 'Bundled ACDevkit/Kerosene (F4) + VISE Menu (Insert) [offline]'
            Color  = 'Cyan'
        },
        @{
            Key    = 'kerosene-only'
            Num    = '3'
            Label  = 'Kerosene only'
            Detail = 'Bundled ACDevkit/Kerosene (F4); skips vise-menu.asi [offline]'
            Color  = 'Yellow'
        },
        @{
            Key    = 'none'
            Num    = '4'
            Label  = 'None'
            Detail = 'Core + Luau/VFS/MnK/Console only'
            Color  = 'Gray'
        }
    )

    if (Test-IsInteractiveConsole) {
        $selected = 0
        try {
            Write-Host ''
            Write-Host '  Select trainer menu to install (Up/Down + Enter, or press 1/2/3/4):' -ForegroundColor White
            $drawMenu = {
                param([int]$TopRow, [int]$Index)
                $maxWidth = 78
                try {
                    if ([Console]::BufferWidth -gt 2) {
                        $maxWidth = [Math]::Min(78, [Console]::BufferWidth - 1)
                    }
                } catch {}
                for ($idx = 0; $idx -lt $options.Count; $idx++) {
                    if ($TopRow -ge 0) {
                        [Console]::SetCursorPosition(0, $TopRow + $idx)
                    }
                    $opt = $options[$idx]
                    $isSel = ($idx -eq $Index)
                    $prefix = if ($isSel) { '  > ' } else { '    ' }
                    $line = "{0}[{1}] {2,-22} - {3}" -f $prefix, $opt.Num, $opt.Label, $opt.Detail
                    if ($line.Length -gt $maxWidth) {
                        $line = $line.Substring(0, $maxWidth)
                    } else {
                        $line = $line.PadRight($maxWidth)
                    }
                    if ($isSel) {
                        Write-Host $line -ForegroundColor $opt.Color
                    } else {
                        Write-Host $line -ForegroundColor DarkGray
                    }
                }
            }

            $prevCursorVisible = $true
            try { $prevCursorVisible = [Console]::CursorVisible } catch {}
            try {
                try { [Console]::CursorVisible = $false } catch {}
                # Draw once first so any scrolling happens before recording TopRow.
                & $drawMenu -1 $selected
                $topRow = [Console]::CursorTop - $options.Count
                if ($topRow -lt 0) { $topRow = 0 }

                $confirmed = $false
                while (-not $confirmed) {
                    $keyInfo = [Console]::ReadKey($true)
                    switch ($keyInfo.Key) {
                        'UpArrow'   { $selected = ($selected + $options.Count - 1) % $options.Count; & $drawMenu $topRow $selected }
                        'DownArrow' { $selected = ($selected + 1) % $options.Count; & $drawMenu $topRow $selected }
                        'K'         { $selected = ($selected + $options.Count - 1) % $options.Count; & $drawMenu $topRow $selected }
                        'W'         { $selected = ($selected + $options.Count - 1) % $options.Count; & $drawMenu $topRow $selected }
                        'J'         { $selected = ($selected + 1) % $options.Count; & $drawMenu $topRow $selected }
                        'S'         { $selected = ($selected + 1) % $options.Count; & $drawMenu $topRow $selected }
                        'D1'        { $selected = 0; & $drawMenu $topRow $selected; $confirmed = $true }
                        'NumPad1'   { $selected = 0; & $drawMenu $topRow $selected; $confirmed = $true }
                        'D2'        { $selected = 1; & $drawMenu $topRow $selected; $confirmed = $true }
                        'NumPad2'   { $selected = 1; & $drawMenu $topRow $selected; $confirmed = $true }
                        'D3'        { $selected = 2; & $drawMenu $topRow $selected; $confirmed = $true }
                        'NumPad3'   { $selected = 2; & $drawMenu $topRow $selected; $confirmed = $true }
                        'D4'        { $selected = 3; & $drawMenu $topRow $selected; $confirmed = $true }
                        'NumPad4'   { $selected = 3; & $drawMenu $topRow $selected; $confirmed = $true }
                        'Y'         { $selected = 0; & $drawMenu $topRow $selected; $confirmed = $true }
                        'N'         { $selected = 3; & $drawMenu $topRow $selected; $confirmed = $true }
                        'Enter'     { $confirmed = $true }
                        'Spacebar'  { $confirmed = $true }
                    }
                }
                [Console]::SetCursorPosition(0, $topRow + $options.Count)
                Write-Host ''
                return $options[$selected].Key
            } finally {
                try { [Console]::CursorVisible = $prevCursorVisible } catch {}
            }
        } catch {
            # Console does not support raw key reads or cursor positioning; fall through to numbered prompt.
        }
    }

    Write-Host ''
    Write-Host '  Select trainer menu to install:' -ForegroundColor White
    foreach ($opt in $options) {
        Write-Host ("    [{0}] {1,-22} - {2}" -f $opt.Num, $opt.Label, $opt.Detail) -ForegroundColor $opt.Color
    }
    Write-Host ''
    while ($true) {
        $trainerChoice = Read-PromptLine '  [Y/n] Install built-in trainer menu? [1=VISE (default), 2=Kerosene+VISE, 3=Kerosene only, 4/n=None]: '
        if ($null -eq $trainerChoice) { return 'vise' }
        $norm = $trainerChoice.Trim().ToLowerInvariant()
        if ([string]::IsNullOrWhiteSpace($norm) -or $norm -in @('1', 'y', 'yes', 'vise', 'vise-menu')) {
            return 'vise'
        }
        if ($norm -in @('2', 'k', 'kerosene', 'kerosene+vise', 'both')) {
            return 'kerosene'
        }
        if ($norm -in @('3', 'kerosene-only', 'kerosene_only', 'keroseneonly')) {
            return 'kerosene-only'
        }
        if ($norm -in @('4', 'n', 'no', 'none')) {
            return 'none'
        }
        Write-Warn "Unknown selection '$trainerChoice'. Enter 1 (VISE Menu), 2 (Kerosene + VISE Menu), 3 (Kerosene only), or 4 (None)."
    }
}

function Get-BundledKeroseneVersionLabel {
    $manifestPath = Join-Path $BundleDir 'vise-bundle.json'
    if ([System.IO.File]::Exists($manifestPath)) {
        try {
            $meta = [System.IO.File]::ReadAllText($manifestPath) | ConvertFrom-Json
            if ($null -ne $meta -and $meta.PSObject.Properties['bundled_kerosene'] -and $null -ne $meta.bundled_kerosene) {
                if ($meta.bundled_kerosene.PSObject.Properties['version'] -and
                    -not [string]::IsNullOrWhiteSpace([string]$meta.bundled_kerosene.version)) {
                    return [string]$meta.bundled_kerosene.version
                }
            }
        } catch {}
    }
    return 'bundled'
}

function Get-KeroseneZipEntryTargetRel {
    param([Parameter(Mandatory = $true)][string]$EntryFullName)
    $norm = ($EntryFullName -replace '\\', '/').TrimStart('/')
    if ([string]::IsNullOrWhiteSpace($norm) -or $norm.EndsWith('/')) { return '' }
    if ($norm -match '[:\x00-\x1f]|(^|/)(\.{1,2})(/|$)|//|[. ](/|$)') { return '' }

    $leaf = $norm.Substring($norm.LastIndexOf('/') + 1)
    # Never extract Kerosene's own hook/proxy/runtime DLLs; VISE provides xinput1_4.dll and ViceHook.dll.
    if ($leaf -in @('ViceHook.dll', 'xinput1_4.dll', 'SDL3.dll')) { return '' }

    if ($norm -imatch '^(?:[^/]+/)?licenses/Kerosene-LICENSE\.txt$') {
        return 'plugins/Kerosene/licenses/Kerosene-LICENSE.txt'
    }
    if ($norm -imatch '^(?:[^/]+/)?mods/Kerosene\.asi$' -or $norm -ieq 'Kerosene.asi') {
        return 'plugins/Kerosene.asi'
    }
    if ($norm -imatch '^(?:[^/]+/)?mods/Kerosene/(.+)$' -or $norm -imatch '^Kerosene/(.+)$') {
        $sub = $Matches[1]
        if ([string]::IsNullOrWhiteSpace($sub) -or
            $sub -match '(^|/)(\.data|updater)(/|$)' -or
            $sub -imatch '(^|/)update\.(bat|sh)$') {
            return ''
        }
        return "plugins/Kerosene/$sub"
    }
    return ''
}

function Test-KeroseneArchiveContainsPlugin {
    param([Parameter(Mandatory = $true)][string]$ZipPath)
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [System.IO.Compression.ZipFile]::OpenRead($ZipPath)
    try {
        foreach ($entry in $zip.Entries) {
            if ((Get-KeroseneZipEntryTargetRel -EntryFullName $entry.FullName) -ieq 'plugins/Kerosene.asi') {
                return $true
            }
        }
        return $false
    } finally {
        $zip.Dispose()
    }
}

function Resolve-LocalArchivePath {
    param([Parameter(Mandatory = $true)][string]$Source)
    if ($Source -match '^(?i)https?://') {
        throw 'Remote Kerosene downloads are disabled; VISE installs Kerosene offline from the bundled optional/kerosene.zip (or a local -KeroseneZip path).'
    }
    if ([System.IO.File]::Exists($Source)) {
        return [System.IO.Path]::GetFullPath($Source)
    }
    $uri = $null
    if ([System.Uri]::TryCreate($Source, [System.UriKind]::Absolute, [ref]$uri) -and $uri.IsFile) {
        if (-not [System.IO.File]::Exists($uri.LocalPath)) {
            throw "Local Kerosene archive not found: $($uri.LocalPath)"
        }
        return [System.IO.Path]::GetFullPath($uri.LocalPath)
    }
    throw "Local Kerosene archive not found: $Source"
}

function Resolve-BundledKeroseneArchive {
    param([string]$DirectSource = '')

    if (-not [string]::IsNullOrWhiteSpace($DirectSource)) {
        $resolved = Resolve-LocalArchivePath -Source $DirectSource
        if (-not (Test-KeroseneArchiveContainsPlugin -ZipPath $resolved)) {
            throw 'Archive does not contain mods/Kerosene.asi.'
        }
        $assetName = [System.IO.Path]::GetFileName($resolved)
        Write-Ok "Using local Kerosene archive ($assetName)"
        return @{ ZipPath = $resolved; Tag = 'custom'; AssetName = $assetName }
    }

    $bundledZip = Join-Path $BundleDir ($BUNDLED_KEROSENE_REL -replace '/', '\')
    if (-not [System.IO.File]::Exists($bundledZip)) {
        throw "Bundled Kerosene archive ($BUNDLED_KEROSENE_REL) was not found in this VISE package."
    }
    if (-not (Test-KeroseneArchiveContainsPlugin -ZipPath $bundledZip)) {
        throw "Bundled Kerosene archive ($BUNDLED_KEROSENE_REL) does not contain mods/Kerosene.asi."
    }
    $tag = Get-BundledKeroseneVersionLabel
    Write-Ok "Using bundled offline Kerosene ($tag)"
    return @{ ZipPath = $bundledZip; Tag = $tag; AssetName = [System.IO.Path]::GetFileName($bundledZip) }
}

function Install-KeroseneFromArchive {
    param(
        [Parameter(Mandatory = $true)][string]$ZipPath,
        [Parameter(Mandatory = $true)][string]$TargetDir,
        [Parameter(Mandatory = $true)][string]$TempDir,
        [Parameter(Mandatory = $true)][AllowEmptyCollection()][System.Collections.Generic.List[string]]$TrackedFiles,
        [Parameter(Mandatory = $true)][hashtable]$OldHashes,
        [Parameter(Mandatory = $true)][System.Collections.IDictionary]$NewHashes,
        [Parameter(Mandatory = $true)][AllowEmptyCollection()][System.Collections.Stack]$Journal
    )
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $pluginsRoot = [System.IO.Path]::GetFullPath((Join-Path $TargetDir 'plugins')).TrimEnd('\') + '\'
    $stageDir = Join-Path $TempDir 'stage'
    Ensure-Directory -DirPath $stageDir

    $extractedAsi = $false
    $assetCount = 0
    $zip = [System.IO.Compression.ZipFile]::OpenRead($ZipPath)
    try {
        foreach ($entry in $zip.Entries) {
            $relTarget = Get-KeroseneZipEntryTargetRel -EntryFullName $entry.FullName
            if ([string]::IsNullOrWhiteSpace($relTarget)) { continue }
            if (-not (Test-ManagedPayload -Rel $relTarget)) { continue }

            $destFile = [System.IO.Path]::GetFullPath((Join-Path $TargetDir ($relTarget -replace '/', '\')))
            if (-not $destFile.StartsWith($pluginsRoot, [System.StringComparison]::OrdinalIgnoreCase)) {
                throw "Refusing to extract Kerosene entry outside plugins/: $($entry.FullName)"
            }

            $stagedFile = Join-Path $stageDir ([System.IO.Path]::GetRandomFileName())
            try {
                [System.IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $stagedFile, $true)
                $srcHash = Get-FileSha256Lower -LiteralPath $stagedFile
                $oldHash = $OldHashes[$relTarget]
                if ($relTarget -ieq 'plugins/Kerosene.asi' -and [System.IO.File]::Exists($destFile)) {
                    $current = Get-FileSha256Lower -LiteralPath $destFile
                    if ($current -cne $srcHash -and (-not $oldHash -or $current -cne $oldHash)) {
                        $bak = Backup-PreVise -LiteralPath $destFile
                        Write-Info "Backed up existing $relTarget to $bak"
                    }
                }
                Write-InstallFile -Source $stagedFile -Destination $destFile -Journal $Journal
                $NewHashes[$relTarget] = $srcHash
                $TrackedFiles.Add($relTarget)
                if ($relTarget -ieq 'plugins/Kerosene.asi') {
                    $extractedAsi = $true
                } else {
                    $assetCount++
                }
            } finally {
                if ([System.IO.File]::Exists($stagedFile)) {
                    [System.IO.File]::Delete($stagedFile)
                }
            }
        }
    } finally {
        $zip.Dispose()
    }

    if (-not $extractedAsi) {
        throw 'Kerosene archive did not contain mods/Kerosene.asi.'
    }
    return $assetCount
}

# ---------------------------------------------------------------------------
# Core Install / Upgrade Implementation (returns integer exit code)
# ---------------------------------------------------------------------------
function Write-InstallIOError {
    param([string]$TargetDir, [System.Management.Automation.ErrorRecord]$Failure, [string]$Label)
    $path = $null
    $exception = $Failure.Exception
    while ($null -ne $exception) {
        if ($exception.Data.Contains('VISEPath')) { $path = $exception.Data['VISEPath']; break }
        $exception = $exception.InnerException
    }
    if (-not $path -and $Failure.TargetObject) { $path = [string]$Failure.TargetObject }
    if (-not $path) { $path = $TargetDir }
    Write-Err "$Label '$path': $($Failure.Exception.Message)"
    try {
        $running = @(Get-RunningRunners -TargetDir $TargetDir)
        if ($running.Count) {
            Write-Warn ("Running runner processes: " + (($running | ForEach-Object { "$($_.Name) (PID $($_.Pid))" }) -join ', '))
        }
    } catch {}
    Write-Host '      Close the runner/game completely (including launcher background processes) and retry.' -ForegroundColor Yellow
    Write-Host '      Check the named file for a Read-only attribute and write permissions.' -ForegroundColor Yellow
    Write-Host '      Check antivirus/Windows Defender protection history and Controlled Folder Access for blocked writes.' -ForegroundColor Yellow
}

function Invoke-InstallCore {
    param(
        [Parameter(Mandatory = $true)][string]$TargetDir,
        [string[]]$RunnerExes = @(),
        [bool]$Interactive = $true,
        [ValidateSet('vise', 'kerosene', 'kerosene-only', 'none')][string]$MenuChoice = 'vise',
        [string]$KeroseneSource = '',
        [bool]$DisableBundledViceHook = $false,
        [bool]$KeepKeroseneHotkeys = $false,
        [bool]$MigrateModsAsi = $false
    )

    if (-not (Test-BundleReady)) {
        Show-MissingPayloadMessage
        return 2
    }

    $sameFolder = ($TargetDir -ieq $BundleDir)

    if (-not (Wait-ForRunnerClosed -TargetDir $TargetDir -Interactive $Interactive)) {
        Write-Err 'Runner process is still running from the target folder; close it and try again.'
        return 3
    }

    Write-Host ''
    Write-Info "Installing VISE into: $TargetDir"
    if ($RunnerExes -match '^(kittygasm|cnf)' -or $TargetDir -match '(kittygasm|cnf)') {
        Write-Warn 'KittyGasm with Chiev VI, the Steam overlay and the VISE overlay can cause an amdxc64 stack overflow. Set enable_overlay = false or disable Chiev VI or the Steam overlay.'
    }
    if ($sameFolder) {
        Write-Info 'Bundle is already extracted directly inside the runner folder; verifying layout in place.'
    }

    $trackedFiles = [System.Collections.Generic.List[string]]::new()
    $iniStatus = 'created'
    $journal = [System.Collections.Stack]::new()
    $committed = $false
    $verifiedBundle = $null
    $effectiveMenu = $MenuChoice
    $keroseneTempDir = $null
    $keroseneArchive = $null

    try {
        if (-not $sameFolder) {
            foreach ($liveSub in @('mods', 'plugins', 'scripts')) {
                $livePath = Join-Path $TargetDir $liveSub
                if (Test-PathContainedIn -BaseDir $livePath -Candidate $BundleDir) {
                    throw "Bundle folder '$BundleDir' is inside the target runner's $liveSub\ folder. Extract the VISE ZIP into its own separate empty folder (for example Downloads\VISE) and run Install-VISE.cmd from there; do not extract VISE into $liveSub\."
                }
            }
            $verifiedBundle = Assert-BundleChecksums
        }
        Resolve-BundledBogdyConflict -TargetDir $TargetDir -Interactive $Interactive -DisableBundledViceHook $DisableBundledViceHook -Journal $journal

        if ($effectiveMenu -in @('kerosene', 'kerosene-only')) {
            $keroseneTempDir = Join-Path ([System.IO.Path]::GetTempPath()) ('vise-kerosene-' + [System.IO.Path]::GetRandomFileName())
            $directSrc = $KeroseneSource
            if ([string]::IsNullOrWhiteSpace($directSrc)) { $directSrc = $env:VISE_KEROSENE_ZIP }
            if ([string]::IsNullOrWhiteSpace($directSrc)) { $directSrc = $env:VISE_KEROSENE_URL }
            try {
                $keroseneArchive = Resolve-BundledKeroseneArchive -DirectSource $directSrc
            } catch {
                Write-Host ''
                Write-Err "Could not load bundled Kerosene archive: $($_.Exception.Message)"
                Write-Host '      (Extract the complete VISE Runner Bundle ZIP so optional/kerosene.zip is present.)' -ForegroundColor Yellow
                if ($Interactive) {
                    $fallbackChoice = Read-PromptLine '  [Y/n] Install bundled VISE Menu (vise-menu.asi) instead? (N = no trainer menu): '
                    if ($null -eq $fallbackChoice -or $fallbackChoice.Trim() -notmatch '^n(o)?$') {
                        $effectiveMenu = 'vise'
                        Write-Info 'Falling back to bundled VISE Menu (vise-menu.asi).'
                    } else {
                        $effectiveMenu = 'none'
                        Write-Info 'Continuing VISE installation without a trainer menu.'
                    }
                } else {
                    $effectiveMenu = 'vise'
                    Write-Warn 'Falling back to bundled VISE Menu (vise-menu.asi) so VISE installation completes cleanly.'
                }
            }
        }

        $installKerosene = ($effectiveMenu -in @('kerosene', 'kerosene-only')) -and ($null -ne $keroseneArchive)
        $installViseMenu = ($effectiveMenu -in @('vise', 'kerosene'))
        $record = Read-InstallRecord -Dir $TargetDir
        $priorViseMenuPath = Join-Path $TargetDir 'plugins\vise-menu.asi'
        $hadPriorViseMenu = (-not $sameFolder -and [System.IO.File]::Exists($priorViseMenuPath)) -or
            ($sameFolder -and $record.Found -and [System.IO.File]::Exists($priorViseMenuPath))
        $listed = @{}
        $hasChecksumInventory = $false
        if ($sameFolder) {
            # An extracted bundle can share its tree with personal scripts,
            # plugins and saves. Never infer ownership from presence alone.
            $listed = Read-BundleChecksums
            $hasChecksumInventory = ($listed.ContainsKey('xinput1_4.dll') -and $listed.ContainsKey('vise_core.dll'))
            if ($hasChecksumInventory) {
                foreach ($rel in $listed.Keys) {
                    if ($rel -ieq 'vise.ini' -and $record.Hashes[$rel]) { continue }
                    $record.Hashes[$rel] = $listed[$rel]
                }
            } else {
                Write-Warn 'SHA256SUMS.txt was not found in this folder; verifying known VISE bundle files in place.'
                Write-Info 'Tip: For full checksum verification, extract the complete ZIP to a separate folder before running Install-VISE.cmd.'
                $fallback = Get-InPlaceFallbackFiles -Dir $TargetDir
                foreach ($rel in $fallback.Keys) {
                    if (-not $record.Hashes[$rel]) {
                        $record.Hashes[$rel] = $fallback[$rel]
                    }
                }
            }
        }
        $newHashes = [ordered]@{}
        $preservedXinputOrig = $null
        $preservedXInputFresh = $false

        if ($installKerosene) {
            # Never mistake a standalone loader already in the runner for the bundled bridge.
            $required = @('xinput1_4.dll', 'vise_core.dll', 'ViceHook.dll')
            if ($installViseMenu) { $required += $TRAINER_PLUGIN }
            foreach ($rel in $required) {
                $sourceRel = if ($sameFolder) { Resolve-DisabledRel -Dir $BundleDir -Rel $rel } else { $rel }
                $source = Join-Path $BundleDir $sourceRel
                if (-not [System.IO.File]::Exists($source)) {
                    throw "Kerosene requires the bundled $rel. Extract the complete VISE runner ZIP and retry."
                }
                if ($sameFolder -and $hasChecksumInventory -and
                    (Get-FileSha256Lower -LiteralPath $source) -cne $listed[$rel]) {
                    throw "SHA256SUMS.txt mismatch for $rel. Install from a clean VISE bundle in a separate folder."
                }
            }
            if (-not $MigrateModsAsi -and -not $DisableBundledViceHook -and
                [System.IO.File]::Exists((Join-Path $TargetDir 'mods/ViceHook.dll'))) {
                Write-Warn 'An external mods/ViceHook.dll may load before the VISE bridge. Re-run with -MigrateModsAsi to move mods\*.asi into plugins\ and park mods\ViceHook.dll cleanly.'
            }
        }

        # 1. Preserve third-party proxies, compatibility bridges, and local core builds before replacing DLLs.
        $xinputBak = Join-Path $TargetDir 'xinput1_4.dll.pre-vise.bak'
        $vicehookBak = Join-Path $TargetDir 'ViceHook.dll.pre-vise.bak'
        $coreDlls = @('xinput1_4.dll', 'vise_core.dll')
        $retiredViceHooks = [System.Collections.Generic.List[string]]::new()
        if ([System.IO.File]::Exists((Join-Path $BundleDir 'ViceHook.dll')) -and
            (Test-VerifiedBundleFile -VerifiedFiles $verifiedBundle -Rel 'ViceHook.dll')) {
            $coreDlls += 'ViceHook.dll'
            $pluginViceHook = Join-Path $TargetDir 'plugins/ViceHook.dll'
            if ([System.IO.File]::Exists($pluginViceHook) -and
                (Get-FileSha256Lower -LiteralPath $pluginViceHook) -cne
                (Get-FileSha256Lower -LiteralPath (Join-Path $BundleDir 'ViceHook.dll'))) {
                $bak = Backup-PreVise -LiteralPath $pluginViceHook
                $retiredViceHooks.Add("plugins/ViceHook.dll to plugins/$bak")
                $retired = Join-Path (Split-Path -Parent $pluginViceHook) ('.vise-old-' + [System.IO.Path]::GetRandomFileName())
                Move-InstallPath -Source $pluginViceHook -Destination $retired
                $journal.Push(@{ Path = $pluginViceHook; Backup = $retired })
            }
        }
        foreach ($dll in $coreDlls) {
            $liveDll = Resolve-DisabledRel -Dir $TargetDir -Rel $dll
            $dst = Join-Path $TargetDir $liveDll
            if ($sameFolder -or -not [System.IO.File]::Exists($dst)) { continue }
            if ($dll -eq 'xinput1_4.dll' -and $liveDll -ieq 'xinput1_4.dll') {
                $freshOrig = Save-CustomXInputOrig -TargetDir $TargetDir -LivePath $dst -InstallRecord $record -Journal $journal
                if ($null -ne $freshOrig) {
                    $preservedXinputOrig = $freshOrig
                    $preservedXInputFresh = $true
                }
            }
            $current = Get-FileSha256Lower -LiteralPath $dst
            if ($current -cne $record.Hashes[$dll] -and
                $current -cne (Get-FileSha256Lower -LiteralPath (Join-Path $BundleDir $dll))) {
                $bak = Backup-PreVise -LiteralPath $dst
                if ($dll -eq 'ViceHook.dll') {
                    $retiredViceHooks.Add("$liveDll to $bak")
                } else {
                    Write-Info "Backed up pre-existing $liveDll to $bak"
                }
            }
        }
        $hasXinputBackup = [System.IO.File]::Exists($xinputBak)
        $hasViceHookBackup = [System.IO.File]::Exists($vicehookBak)

        # 2. Core runtime & compatibility bridge DLLs.
        foreach ($dll in $coreDlls) {
            $src = Join-Path $BundleDir $dll
            $liveDll = Resolve-DisabledRel -Dir $TargetDir -Rel $dll
            $dst = Join-Path $TargetDir $liveDll
            if (-not $sameFolder) {
                Write-InstallFile -Source $src -Destination $dst -Journal $journal
            }
            if ($sameFolder -and -not $record.Hashes[$dll]) { continue }
            $trackedFiles.Add($dll)
            $newHashes[$dll] = if ($sameFolder) { $record.Hashes[$dll] } else { Get-FileSha256Lower -LiteralPath $src }
            Write-Ok "Installed $liveDll"
        }
        # 2a. Configure ViceHook.ini reload_key=145 (VK_SCROLL / Scroll Lock) beside ViceHook.dll
        # so ViceHook's default Insert reload key never conflicts with VISE Menu's Insert toggle.
        if (($coreDlls -contains 'ViceHook.dll') -or [System.IO.File]::Exists((Join-Path $TargetDir 'ViceHook.dll'))) {
            $targetVhIni = Join-Path $TargetDir 'ViceHook.ini'
            if (-not [System.IO.File]::Exists($targetVhIni)) {
                Write-InstallFile -Destination $targetVhIni -Text $DEFAULT_VICEHOOK_INI -Journal $journal
                $newHashes['ViceHook.ini'] = Get-FileSha256Lower -LiteralPath $targetVhIni
                $trackedFiles.Add('ViceHook.ini')
                Write-Ok 'Configured ViceHook.ini (reload_key=145 / Scroll Lock; keeps Insert free for VISE Menu)'
            } else {
                try {
                    $existingVhText = [System.IO.File]::ReadAllText($targetVhIni)
                } catch {
                    Set-InstallErrorPath -Exception $_.Exception -Path $targetVhIni
                    throw
                }
                $updatedVhText = Get-UpdatedViceHookIniText -Text $existingVhText
                if ($null -ne $updatedVhText) {
                    Write-InstallFile -Destination $targetVhIni -Text $updatedVhText -Journal $journal
                    if ($record.Hashes['ViceHook.ini']) {
                        $newHashes['ViceHook.ini'] = $record.Hashes['ViceHook.ini']
                        $trackedFiles.Add('ViceHook.ini')
                    }
                    Write-Ok 'Added reload_key=145 (Scroll Lock) to ViceHook.ini to keep Insert free for VISE Menu'
                } else {
                    if ($record.Hashes['ViceHook.ini']) {
                        $newHashes['ViceHook.ini'] = $record.Hashes['ViceHook.ini']
                        $trackedFiles.Add('ViceHook.ini')
                    }
                    Write-Ok 'Preserved existing ViceHook.ini'
                }
            }
        }

        # 2b. Machine-readable bundle manifest (when present in bundle).
        $srcBundleManifest = Join-Path $BundleDir 'vise-bundle.json'
        if ([System.IO.File]::Exists($srcBundleManifest) -and
            (Test-VerifiedBundleFile -VerifiedFiles $verifiedBundle -Rel 'vise-bundle.json')) {
            $dstBundleManifest = Join-Path $TargetDir 'vise-bundle.json'
            if (-not $sameFolder) {
                Write-InstallFile -Source $srcBundleManifest -Destination $dstBundleManifest -Journal $journal
            }
            if (-not $sameFolder -or $record.Hashes['vise-bundle.json']) {
                $trackedFiles.Add('vise-bundle.json')
                $newHashes['vise-bundle.json'] = if ($sameFolder) { $record.Hashes['vise-bundle.json'] } else { Get-FileSha256Lower -LiteralPath $srcBundleManifest }
                Write-Ok 'Installed vise-bundle.json'
            }
        }

        # Apply defaults to a new config or a verified, freshly extracted bundle config.
        $bundleIni = Join-Path $BundleDir 'vise.ini'
        $targetIni = Join-Path $TargetDir 'vise.ini'
        $hasTargetIni = [System.IO.File]::Exists($targetIni)
        $freshBundleIni = $sameFolder -and -not $record.Found -and $hasTargetIni -and
            $listed['vise.ini'] -and (Get-FileSha256Lower -LiteralPath $targetIni) -ceq $listed['vise.ini']

        if ($hasTargetIni -and -not $freshBundleIni) {
            $iniStatus = 'preserved (existing config kept)'
            # Carry the original digest through upgrades. An existing config
            # with no digest was never ours to delete.
            if ($record.Hashes['vise.ini']) { $newHashes['vise.ini'] = $record.Hashes['vise.ini'] }
            Write-Ok 'Preserved existing vise.ini'
        } else {
            $bundleIniText = if ([System.IO.File]::Exists($bundleIni) -and
                (Test-VerifiedBundleFile -VerifiedFiles $verifiedBundle -Rel 'vise.ini')) {
                Set-BundleIniDefaults -Text ([System.IO.File]::ReadAllText($bundleIni))
            } else {
                $DEFAULT_VISE_INI
            }
            Write-InstallFile -Destination $targetIni -Text $bundleIniText -Journal $journal
            $iniStatus = 'defaults applied'
            $newHashes['vise.ini'] = Get-FileSha256Lower -LiteralPath $targetIni
            Write-Ok 'Applied default vise.ini settings'
        }
        if ($newHashes['vise.ini']) { $trackedFiles.Add('vise.ini') }

        # 4. Copy profiles/, plugins/ (preserving user plugin configs), scripts/ (preserving user scripts), tools/.
        $profilesCount = Copy-DirectoryRecursiveTracked -SourceDir (Join-Path $BundleDir 'profiles') -DestRoot $TargetDir -RelRoot 'profiles' -TrackedFiles $trackedFiles -SameFolder $sameFolder -OldHashes $record.Hashes -NewHashes $newHashes -Journal $journal -VerifiedFiles $verifiedBundle
        Write-Ok "Installed profiles/ ($profilesCount file(s))"

        $skipPlugin = if ($installViseMenu) { '' } else { $TRAINER_PLUGIN }
        if (-not $installViseMenu) {
            $activeTrainer = Join-Path $TargetDir $TRAINER_PLUGIN
            $disabledTrainer = Join-Path $TargetDir 'plugins/.disabled/vise-menu.asi'
            if ($sameFolder) {
                if ([System.IO.File]::Exists($activeTrainer)) {
                    if ([System.IO.File]::Exists($disabledTrainer)) {
                        throw 'Both active and disabled copies of vise-menu.asi exist. Move one copy before opting out.'
                    }
                    if (-not $hasChecksumInventory -and -not $record.Hashes[$TRAINER_PLUGIN]) {
                        $record.Hashes[$TRAINER_PLUGIN] = Get-FileSha256Lower -LiteralPath $activeTrainer
                    }
                    Ensure-Directory -DirPath (Split-Path -Parent $disabledTrainer)
                    Move-InstallPath -Source $activeTrainer -Destination $disabledTrainer
                    $journal.Push(@{ Path = $activeTrainer; Backup = $null; MovedTo = $disabledTrainer })
                    Write-Ok 'Moved the bundled trainer to plugins/.disabled/vise-menu.asi'
                }
                if ($record.Hashes[$TRAINER_PLUGIN]) {
                    $newHashes[$TRAINER_PLUGIN] = $record.Hashes[$TRAINER_PLUGIN]
                    $trackedFiles.Add($TRAINER_PLUGIN)
                }
            } else {
                if ([System.IO.File]::Exists($activeTrainer)) {
                    $currentTrainerHash = Get-FileSha256Lower -LiteralPath $activeTrainer
                    $isRecordedTrainer = ($record.Hashes[$TRAINER_PLUGIN] -and $currentTrainerHash -ceq $record.Hashes[$TRAINER_PLUGIN])
                    if ($isRecordedTrainer) {
                        $retired = Join-Path (Split-Path -Parent $activeTrainer) ('.vise-old-' + [System.IO.Path]::GetRandomFileName())
                        Move-InstallPath -Source $activeTrainer -Destination $retired
                        $journal.Push(@{ Path = $activeTrainer; Backup = $retired })
                        Write-Ok 'Removed previous plugins/vise-menu.asi per selected menu option'
                    } elseif ($effectiveMenu -eq 'kerosene-only') {
                        $bak = Backup-PreVise -LiteralPath $activeTrainer
                        Write-Info "Backed up existing plugins/vise-menu.asi to $bak"
                        if (-not [System.IO.File]::Exists($disabledTrainer)) {
                            Ensure-Directory -DirPath (Split-Path -Parent $disabledTrainer)
                            Move-InstallPath -Source $activeTrainer -Destination $disabledTrainer
                            $journal.Push(@{ Path = $activeTrainer; Backup = $null; MovedTo = $disabledTrainer })
                            Write-Ok 'Disabled existing plugins/vise-menu.asi (moved to plugins/.disabled/vise-menu.asi) for Kerosene-only mode'
                        } else {
                            $retired = Join-Path (Split-Path -Parent $activeTrainer) ('.vise-old-' + [System.IO.Path]::GetRandomFileName())
                            Move-InstallPath -Source $activeTrainer -Destination $retired
                            $journal.Push(@{ Path = $activeTrainer; Backup = $retired })
                            Write-Ok "Removed active plugins/vise-menu.asi (backup saved as $bak) for Kerosene-only mode"
                        }
                    }
                } elseif ([System.IO.File]::Exists($disabledTrainer) -and $record.Hashes[$TRAINER_PLUGIN]) {
                    $newHashes[$TRAINER_PLUGIN] = $record.Hashes[$TRAINER_PLUGIN]
                    $trackedFiles.Add($TRAINER_PLUGIN)
                }
            }
        } elseif (-not $installKerosene -and $record.Hashes['plugins/Kerosene.asi']) {
            $activeKerosene = Join-Path $TargetDir 'plugins\Kerosene.asi'
            $disabledKerosene = Join-Path $TargetDir 'plugins\.disabled\Kerosene.asi'
            if ([System.IO.File]::Exists($activeKerosene) -and
                (Get-FileSha256Lower -LiteralPath $activeKerosene) -ceq $record.Hashes['plugins/Kerosene.asi'] -and
                -not [System.IO.File]::Exists($disabledKerosene)) {
                Ensure-Directory -DirPath (Split-Path -Parent $disabledKerosene)
                Move-InstallPath -Source $activeKerosene -Destination $disabledKerosene
                $journal.Push(@{ Path = $activeKerosene; Backup = $null; MovedTo = $disabledKerosene })
                $newHashes['plugins/Kerosene.asi'] = $record.Hashes['plugins/Kerosene.asi']
                $trackedFiles.Add('plugins/Kerosene.asi')
                Write-Ok 'Moved previous VISE-installed Kerosene.asi to plugins/.disabled/Kerosene.asi'
            }
        }
        $pluginsCount = Copy-DirectoryRecursiveTracked -SourceDir (Join-Path $BundleDir 'plugins') -DestRoot $TargetDir -RelRoot 'plugins' -TrackedFiles $trackedFiles -SameFolder $sameFolder -OldHashes $record.Hashes -NewHashes $newHashes -Journal $journal -PreserveIfExists $PRESERVED_PLUGIN_FILES -SkipFile $skipPlugin -VerifiedFiles $verifiedBundle
        Write-Ok "Installed plugins/ ($pluginsCount file(s))"

        if ($installKerosene) {
            # Normal upgrades preserve disabled plugins. Choosing both menus explicitly
            # enables the just-verified trainer, with the move covered by rollback.
            if ($installViseMenu -and -not [System.IO.File]::Exists($priorViseMenuPath)) {
                $disabledTrainer = Join-Path $TargetDir 'plugins/.disabled/vise-menu.asi'
                if (-not $newHashes[$TRAINER_PLUGIN] -or
                    (Get-FileSha256Lower -LiteralPath $disabledTrainer) -cne $newHashes[$TRAINER_PLUGIN]) {
                    throw 'Cannot verify disabled vise-menu.asi. Install from a clean VISE bundle in a separate folder.'
                }
                Move-InstallPath -Source $disabledTrainer -Destination $priorViseMenuPath
                $journal.Push(@{ Path = $disabledTrainer; Backup = $null; MovedTo = $priorViseMenuPath })
                Write-Ok 'Enabled vise-menu.asi for Kerosene + VISE Menu'
            }
            $kAssetsCount = Install-KeroseneFromArchive -ZipPath $keroseneArchive.ZipPath -TargetDir $TargetDir -TempDir $keroseneTempDir -TrackedFiles $trackedFiles -OldHashes $record.Hashes -NewHashes $newHashes -Journal $journal
            Write-Ok "Installed Kerosene $($keroseneArchive.Tag) -> plugins/Kerosene.asi + plugins/Kerosene/ ($kAssetsCount asset file(s); using VISE ViceHook.dll bridge)"
        }

        # Preserve F4 for upgrading existing VISE Menu users who had no settings file yet
        # (unless Kerosene is selected, in which case VISE Menu stays on its fresh Insert default).
        if ($installViseMenu) {
            $menuSettingsPath = Join-Path $TargetDir 'plugins\vise-menu-settings.json'
            if (-not [System.IO.File]::Exists($menuSettingsPath)) {
                if ($hadPriorViseMenu -and -not $installKerosene) {
                    Write-InstallFile -Destination $menuSettingsPath -Text $UPGRADE_F4_MENU_SETTINGS_JSON -Journal $journal
                    Write-Ok 'Preserved F4 toggle key for upgrading VISE Menu user (plugins/vise-menu-settings.json)'
                }
            } elseif ($installKerosene) {
                $existingToggleVk = Get-ViseMenuToggleVkFromSettings -TargetDir $TargetDir
                if ($existingToggleVk -eq 115) {
                    Write-Warn 'Existing plugins/vise-menu-settings.json uses F4 (toggle_vk=115), which overlaps with Kerosene (F4). Change Toggle Key to Insert in VISE Menu -> Settings if you want separate keys.'
                }
            }
        }

        # Disabling the standalone hook without moving the mods that rely on it would strand them.
        Invoke-MigrateVodkaModsAsi -TargetDir $TargetDir -RunnerExes $RunnerExes -Interactive $Interactive -Migrate ($MigrateModsAsi -or $DisableBundledViceHook) -Journal $journal

        Update-KeroseneAutoHotkeys -TargetDir $TargetDir -Journal $journal -TrackedFiles $trackedFiles -NewHashes $newHashes -Keep $KeepKeroseneHotkeys

        $scriptsCount = Copy-DirectoryRecursiveTracked -SourceDir (Join-Path $BundleDir 'scripts') -DestRoot $TargetDir -RelRoot 'scripts' -TrackedFiles $trackedFiles -SameFolder $sameFolder -OldHashes $record.Hashes -NewHashes $newHashes -Journal $journal -VerifiedFiles $verifiedBundle
        Write-Ok "Installed scripts/ ($scriptsCount file(s))"

        # Clean up legacy pre-v0.4 active starter files that were moved into
        # plugins/.disabled/ or scripts/examples/ so upgrades do not keep old hotkeys active.
        $retiredDefaults = @(
            @{ Active = 'plugins\hello.asi';        Moved = 'plugins\.disabled\hello.asi' }
            @{ Active = 'scripts\vise_trainer.luau'; Moved = 'scripts\examples\vise_trainer.luau' }
            @{ Active = 'scripts\reminder.luau';     Moved = 'scripts\examples\reminder.luau' }
        )
        foreach ($item in $retiredDefaults) {
            $oldFile   = Join-Path $TargetDir $item.Active
            $movedFile = Join-Path $TargetDir $item.Moved
            $activeRel = $item.Active -replace '\\', '/'
            # A manifest that does not list the active path means the user put the file there.
            $userAdded = $record.Found -and ($record.Files -notcontains $activeRel)
            if (-not $sameFolder -and -not $userAdded -and [System.IO.File]::Exists($oldFile) -and [System.IO.File]::Exists($movedFile)) {
                try {
                    if ($activeRel -like 'scripts/*') {
                        $current = Get-FileSha256Lower -LiteralPath $oldFile
                        $oldHash = $record.Hashes[$activeRel]
                        if ($oldHash -and $current -cne $oldHash) {
                            Write-Warn "Kept your edited $($item.Active)"
                            continue
                        }
                        if (-not $oldHash -and $current -cne (Get-FileSha256Lower -LiteralPath $movedFile)) {
                            $bak = Backup-PreVise -LiteralPath $oldFile
                            Write-Info "Backed up $($item.Active) to $bak"
                        }
                    }
                    $retired = Join-Path (Split-Path -Parent $oldFile) ('.vise-old-' + [System.IO.Path]::GetRandomFileName())
                    Move-InstallPath -Source $oldFile -Destination $retired
                    $journal.Push(@{ Path = $oldFile; Backup = $retired })
                    Write-Ok "Removed retired starter '$($item.Active)' (now in $($item.Moved))"
                } catch {}
            }
        }

        $bundleToolsDir = Join-Path $BundleDir 'tools'
        if ([System.IO.Directory]::Exists($bundleToolsDir)) {
            $toolsCount = Copy-DirectoryRecursiveTracked -SourceDir $bundleToolsDir -DestRoot $TargetDir -RelRoot 'tools' -TrackedFiles $trackedFiles -SameFolder $sameFolder -OldHashes $record.Hashes -NewHashes $newHashes -Journal $journal -VerifiedFiles $verifiedBundle
            Write-Ok "Installed tools/ ($toolsCount file(s))"
        }

        # 5. Prepare mods/ and mods/stream/ (preserving any user mods!).
        $modsDir   = Join-Path $TargetDir 'mods'
        $streamDir = Join-Path $modsDir 'stream'
        Ensure-Directory -DirPath $modsDir
        Ensure-Directory -DirPath $streamDir

        # Only seed missing guides. A runner's mods tree is never a payload.
        foreach ($rel in @('mods/README.txt', 'mods/stream/README.txt')) {
            $dst = Join-Path $TargetDir $rel
            $src = Join-Path $BundleDir $rel
            $srcVerified = [System.IO.File]::Exists($src) -and (Test-VerifiedBundleFile -VerifiedFiles $verifiedBundle -Rel $rel)
            if ([System.IO.File]::Exists($dst)) {
                if (-not $record.Hashes[$rel]) { continue }
                $newHashes[$rel] = $record.Hashes[$rel]
            } else {
                if ($srcVerified) {
                    Write-InstallFile -Source $src -Destination $dst -Journal $journal
                } else {
                    $guide = if ($rel -eq 'mods/README.txt') { $DEFAULT_MODS_README } else { $DEFAULT_STREAM_README }
                    Write-InstallFile -Text $guide -Destination $dst -Journal $journal
                }
                $newHashes[$rel] = Get-FileSha256Lower -LiteralPath $dst
            }
            $trackedFiles.Add($rel)
        }
        Write-Ok 'Prepared mods/ and mods/stream/ (existing user mods preserved)'

        # 6. Save clean install manifest for reliable future uninstall.
        if ($null -eq $preservedXinputOrig) {
            $preservedXinputOrig = Read-PreservedXInputOrig -Dir $TargetDir
        }
        $uniqueTracked = @($trackedFiles | Select-Object -Unique | Sort-Object)
        $manifestObj = [ordered]@{
            schema                      = 'vise.installer_manifest.v1'
            installed_at_utc            = [DateTime]::UtcNow.ToString('o')
            bundle_name                 = $BundleFolderName
            trainer_menu                = $effectiveMenu
            runner_exes                 = @($RunnerExes)
            backed_up_existing_xinput   = $hasXinputBackup
            backed_up_existing_vicehook = $hasViceHookBackup
            installed_files             = $uniqueTracked
            file_hashes                 = $newHashes
        }
        if ($null -ne $preservedXinputOrig) {
            $manifestObj['preserved_xinput_orig'] = [ordered]@{
                path   = 'xinput1_4_orig.dll'
                sha256 = [string]$preservedXinputOrig.sha256
                action = [string]$preservedXinputOrig.action
            }
        }
        $manifestPath = Join-Path $TargetDir $MANIFEST_NAME
        $manifestJson = ($manifestObj | ConvertTo-Json -Depth 4) + "`n"
        Write-InstallFile -Destination $manifestPath -Text $manifestJson -Journal $journal

        $committed = $true
        foreach ($location in $retiredViceHooks) {
            Write-Ok "Replaced standalone $location. VISE installed its ViceHook 0.34.0 / Kerosene-compatible bridge. Uninstall restores the backup."
        }

        # 7. Summary banner.
        $installedPlugins = @()
        try {
            $installedPlugins = @(Get-ChildItem -LiteralPath (Join-Path $TargetDir 'plugins') -Filter '*.asi' -File -ErrorAction SilentlyContinue | Sort-Object Name | Select-Object -ExpandProperty Name)
        } catch {}

        Write-Host ''
        Write-Host '  ====================================================================' -ForegroundColor Green
        Write-Host '   VISE INSTALLED SUCCESSFULLY!' -ForegroundColor Green
        Write-Host '  ====================================================================' -ForegroundColor Green
        Write-Host "  Target folder : $TargetDir" -ForegroundColor White
        if ($RunnerExes.Count -gt 0) {
            Write-Host "  Runner        : $($RunnerExes -join ', ')" -ForegroundColor White
        }
        Write-Host "  Plugins       : $($installedPlugins -join ', ')" -ForegroundColor White
        Write-Host "  Config        : vise.ini ($iniStatus)" -ForegroundColor White
        Write-Host ''
        Write-Host '  Next steps:' -ForegroundColor Cyan
        Write-VodkaLauncherWarnings -TargetDir $TargetDir -RunnerExes $RunnerExes
        Write-PreservedOverlayViceHookWarning -TargetDir $TargetDir
        Write-StaleViceHookPayloadWarnings -TargetDir $TargetDir
        if ([System.IO.File]::Exists((Join-Path $TargetDir 'xinput1_4.dll'))) {
            Write-Host '    1. Launch your runner as usual -- VISE loads automatically.' -ForegroundColor Gray
        } else {
            Write-Warn 'VISE is disabled. Rename xinput1_4.dll.off to xinput1_4.dll before launching your runner.'
        }
        $viseMenuKeyLabel = Get-ViseMenuToggleKeyLabel -ToggleVk (Get-ViseMenuToggleVkFromSettings -TargetDir $TargetDir)
        if (($installedPlugins -contains 'vise-menu.asi') -and ($installedPlugins -contains 'Kerosene.asi')) {
            if ($viseMenuKeyLabel -eq 'F4') { $viseMenuKeyLabel = 'Insert' }
            Write-Host "    2. Press $viseMenuKeyLabel in-game to open VISE Menu, and F4 to open Kerosene (powered by VISE ViceHook.dll bridge)." -ForegroundColor Gray
        } elseif ($installedPlugins -contains 'vise-menu.asi') {
            $trainerStep = '    2. Press Insert or F4 in-game to open the VISE Trainer Menu. TKL/60% keyboards: Settings -> Toggle Key.'
            if ($viseMenuKeyLabel -ne 'Insert' -and $viseMenuKeyLabel -ne 'F4') {
                $trainerStep += " Current toggle key: $viseMenuKeyLabel."
            }
            Write-Host $trainerStep -ForegroundColor Gray
        } elseif ($installedPlugins -contains 'Kerosene.asi') {
            Write-Host '    2. Press F4 in-game to open Kerosene (powered by VISE ViceHook.dll bridge).' -ForegroundColor Gray
        }
        if ($installedPlugins -contains 'vise-menu.asi') {
            Write-Host '    If your runner captures Insert (e.g. PengVIn), close the game and set ui.toggle_vk to 36 (Home) in plugins/vise-menu-settings.json.' -ForegroundColor Gray
            Write-Host '    Or run python tools\vise-manage.py menu-key Home --target "<runner_dir>".' -ForegroundColor Gray
        }
        if ($installedPlugins -contains 'vise-mnk.asi') {
            Write-Host '    3. PC Mouse & Keyboard (vise-mnk.asi) is active by default (F2 = Mouse Look).' -ForegroundColor Gray
        }
        Write-Host "    Drop .asi mods into $(Join-Path $TargetDir 'plugins')\" -ForegroundColor Gray
        Write-Host "    Drop .luau scripts into $(Join-Path $TargetDir 'scripts')\" -ForegroundColor Gray
        Write-Warn "Keep VISE's xinput1_4.dll in place. Another loader's xinput1_4.dll would replace it."
        if ($preservedXInputFresh) {
            Write-Host '    Preserved the custom xinput1_4.dll as xinput1_4_orig.dll. VISE will chain it.' -ForegroundColor Gray
        }
        Write-Host '    Asset overrides and add-ons go into mods/ or mods/stream/.' -ForegroundColor Gray
        Write-Host '    Need help or want mods? Join Fluxer: https://fluxer.gg/qVj9nZUv' -ForegroundColor Gray
        Write-Host ''
        return 0
    } catch [System.UnauthorizedAccessException] {
        Write-Host ''
        Write-InstallIOError -TargetDir $TargetDir -Failure $_ -Label 'Permission denied while writing to'
        return 1
    } catch [System.IO.IOException] {
        Write-Host ''
        Write-InstallIOError -TargetDir $TargetDir -Failure $_ -Label 'File copy failed for'
        return 3
    } catch {
        Write-Host ''
        Write-Err "Install failed: $($_.Exception.Message)"
        return 1
    } finally {
        Complete-InstallJournal -Journal $journal -Committed $committed
        if (-not [string]::IsNullOrWhiteSpace($keroseneTempDir) -and [System.IO.Directory]::Exists($keroseneTempDir)) {
            try { [System.IO.Directory]::Delete($keroseneTempDir, $true) } catch {}
        }
    }
}

# ---------------------------------------------------------------------------
# Core Uninstall Implementation (returns integer exit code)
# ---------------------------------------------------------------------------
function Invoke-UninstallCore {
    param(
        [Parameter(Mandatory = $true)][string]$TargetDir,
        [bool]$Interactive = $true
    )

    if (-not (Wait-ForRunnerClosed -TargetDir $TargetDir -Interactive $Interactive)) {
        Write-Err 'Runner process is still running from the target folder; close it and try again.'
        return 3
    }

    # Gather files to remove (manifest + known VISE files).
    $manifestPath = Join-Path $TargetDir $MANIFEST_NAME
    $filesToRemove = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)

    $record = Read-InstallRecord -Dir $TargetDir
    foreach ($rf in $record.Files) {
        [void]$filesToRemove.Add($rf)
    }

    # Standard VISE files (covers manual/Ignition installs too; never includes runner exes, SDL3.dll, or user mods/saves).
    $knownViseFiles = @(
        'xinput1_4.dll',
        'vise_core.dll',
        'ViceHook.dll',
        'ViceHook.ini',
        'vise-bundle.json',
        'vise.ini',
        'vise.log',
        'profiles/1.0.2.1.json',
        'profiles/natives.1.0.2.1.json',
        'profiles/natives.example.json',
        'profiles/schema.json',
        'plugins/hello.asi',
        'plugins/.disabled/hello.asi',
        'plugins/vise-luau.asi',
        'plugins/vise-menu.asi',
        'plugins/vise-vfs.asi',
        'plugins/vise-mnk.asi',
        'plugins/vise-textures.asi',
        'scripts/reminder.luau',
        'scripts/vise_trainer.luau',
        'mods/README.txt',
        'mods/stream/README.txt',
        'mods/textures/README.txt',
        'tools/vise-manage.py',
        'tools/vise-manage.ps1',
        'tools/vise-manage.sh'
    )
    foreach ($kf in $knownViseFiles) {
        [void]$filesToRemove.Add($kf)
    }

    # Also include bundle scripts/lib and scripts/examples filenames if bundle is present.
    foreach ($sub in @('scripts\lib', 'scripts\examples')) {
        $srcSub = Join-Path $BundleDir $sub
        if ([System.IO.Directory]::Exists($srcSub)) {
            foreach ($bf in @(Get-ChildItem -LiteralPath $srcSub -Filter '*.luau' -File -ErrorAction SilentlyContinue)) {
                $rel = ($sub -replace '\\', '/') + '/' + $bf.Name
                [void]$filesToRemove.Add($rel)
            }
        }
    }

    # Official menu locale packs shipped beside this installer. Custom JSON that is
    # not in the bundle is absent from this list, so uninstall leaves it alone.
    $localeBundle = Join-Path $BundleDir 'plugins\locales'
    if ([System.IO.Directory]::Exists($localeBundle)) {
        foreach ($lf in @(Get-ChildItem -LiteralPath $localeBundle -File -ErrorAction SilentlyContinue)) {
            if ($lf.Name -like '*.json' -or $lf.Name -ieq 'README.txt') {
                [void]$filesToRemove.Add('plugins/locales/' + $lf.Name)
            }
        }
    }

    # Protected files that must NEVER be deleted by uninstall.
    $protectedSet = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
    [void]$protectedSet.Add('SDL3.dll')
    [void]$protectedSet.Add('vise.ini.bak')
    foreach ($pf in $PRESERVED_PLUGIN_FILES) {
        [void]$protectedSet.Add(($pf -replace '\\', '/'))
    }

    # Filter to files that actually exist in TargetDir AND never delete .exe, SDL3.dll, or traversal paths.
    $existingTargets = [System.Collections.Generic.List[string]]::new()
    $keptEdited = [System.Collections.Generic.List[string]]::new()
    $keepProxy = $false
    $keepViceHook = $false
    foreach ($rel in @($filesToRemove | Sort-Object)) {
        $normRel = $rel -replace '\\', '/'
        if (-not (Test-ManagedPayload -Rel $normRel)) { continue }
        if ($protectedSet.Contains($normRel)) { continue }
        $liveRel = Resolve-DisabledRel -Dir $TargetDir -Rel $normRel
        $full = Join-Path $TargetDir ($liveRel -replace '/', '\')
        if (-not [System.IO.File]::Exists($full) -or $existingTargets.Contains($liveRel)) { continue }
        $recorded = $record.Hashes[$normRel]
        if (($normRel -ieq 'vise.ini' -or $normRel -ieq 'ViceHook.ini' -or
             (Test-FormerCommunityLocale -Rel $normRel) -or $normRel -like 'mods/*') -and
            (-not $recorded -or (Get-FileSha256Lower -LiteralPath $full) -cne $recorded)) {
            $keptEdited.Add($liveRel)
            continue
        }
        if ($normRel -match '^(scripts|plugins|tools|profiles)/' -or $normRel -in @('vise_core.dll', 'vise-bundle.json')) {
            # Remove only recorded or byte-identical bundled files. A matching
            # basename alone does not establish that VISE installed a plugin.
            $shipped = @($recorded)
            if (-not $recorded -and $TargetDir -ine $BundleDir) {
                $leaf = Split-Path -Leaf $normRel
                $sources = @((Join-Path $BundleDir $normRel))
                if ($normRel -like 'scripts/*') { $sources += Join-Path $BundleDir "scripts\examples\$leaf" }
                $shipped = @($sources |
                    Where-Object { [System.IO.File]::Exists($_) } |
                    ForEach-Object { Get-FileSha256Lower -LiteralPath $_ })
            }
            if ($shipped -notcontains (Get-FileSha256Lower -LiteralPath $full)) {
                $keptEdited.Add($liveRel)
                continue
            }
        }
        if ($normRel -ieq 'xinput1_4.dll') {
            $current = Get-FileSha256Lower -LiteralPath $full
            $bundled = Join-Path $BundleDir 'xinput1_4.dll'
            if ($current -cne $recorded -and
                -not ($TargetDir -ine $BundleDir -and [System.IO.File]::Exists($bundled) -and $current -ceq (Get-FileSha256Lower -LiteralPath $bundled))) {
                $keepProxy = $true
                continue
            }
        }
        if ($normRel -ieq 'ViceHook.dll') {
            $current = Get-FileSha256Lower -LiteralPath $full
            $bundled = Join-Path $BundleDir 'ViceHook.dll'
            if ($current -cne $recorded -and
                -not ($TargetDir -ine $BundleDir -and [System.IO.File]::Exists($bundled) -and $current -ceq (Get-FileSha256Lower -LiteralPath $bundled))) {
                $keepViceHook = $true
                continue
            }
        }
        $existingTargets.Add($liveRel)
    }
    $hasManifest = $record.HasCli -or [System.IO.File]::Exists($manifestPath)
    $xinputBak = Join-Path $TargetDir 'xinput1_4.dll.pre-vise.bak'
    $hasBackup = [System.IO.File]::Exists($xinputBak)
    $targetViceHook = Join-Path $TargetDir 'ViceHook.dll'
    $vicehookBak = Find-ViceHookBackup -Destination $targetViceHook
    $hasViceHookBackup = -not [string]::IsNullOrEmpty($vicehookBak)
    $pluginViceHook = Join-Path $TargetDir 'plugins/ViceHook.dll'
    $pluginViceHookBak = if ($record.Hashes['ViceHook.dll'] -and -not (Test-Path -LiteralPath $pluginViceHook)) {
        Find-ViceHookBackup -Destination $pluginViceHook
    } else { '' }

    if ($existingTargets.Count -eq 0 -and -not $hasManifest -and -not $hasBackup -and -not $hasViceHookBackup) {
        Write-Host ''
        Write-Warn "No VISE files were found in: $TargetDir"
        return 4
    }

    Write-Host ''
    Write-Host "  Target folder: $TargetDir" -ForegroundColor White
    Write-Host "  VISE files to remove ($($existingTargets.Count)):" -ForegroundColor Yellow
    foreach ($rel in $existingTargets) {
        Write-Host "    - $rel" -ForegroundColor DarkGray
    }
    if ($keptEdited.Count -gt 0) {
        Write-Host "  Local files to keep: $($keptEdited -join ', ')" -ForegroundColor Cyan
    }
    if ($keepProxy) {
        Write-Warn 'xinput1_4.dll is not the one VISE installed, so it will be kept.'
    } elseif ($hasBackup) {
        Write-Host '  Backup to restore: xinput1_4.dll.pre-vise.bak -> xinput1_4.dll' -ForegroundColor Cyan
    }
    if ($keepViceHook) {
        Write-Warn 'ViceHook.dll is not the one VISE installed, so it will be kept.'
    } elseif ($hasViceHookBackup) {
        Write-Host "  Backup to restore: $(Split-Path -Leaf $vicehookBak) -> ViceHook.dll" -ForegroundColor Cyan
    }
    Write-Host ''
    Write-Host '  Your runner .exe, SDL3.dll, game saves, and custom mods/scripts/plugins will NOT be touched.' -ForegroundColor Green

    if ($Interactive) {
        $confirm = Read-PromptLine '  Proceed with uninstalling VISE? [y/N]: '
        if ($null -eq $confirm -or $confirm.Trim() -notmatch '^[Yy]') {
            Write-Info 'Uninstall cancelled.'
            return 0
        }
    }

    $preservedXinput = Read-PreservedXInputOrig -Dir $TargetDir

    $removedCount = 0
    try {
        foreach ($rel in $existingTargets) {
            $full = Join-Path $TargetDir ($rel -replace '/', '\')
            if ([System.IO.File]::Exists($full)) {
                [System.IO.File]::Delete($full)
                $removedCount++
            }
        }
        if ($hasManifest -and [System.IO.File]::Exists($manifestPath)) {
            [System.IO.File]::Delete($manifestPath)
        }

        if ($record.HasCli) {
            [System.IO.File]::Delete((Join-Path $TargetDir $CLI_MANIFEST_NAME))
        }

        # Restore the pre-existing non-VISE xinput1_4.dll, unless another one has since taken its place.
        $targetXinput = Join-Path $TargetDir 'xinput1_4.dll'
        if (-not $keepProxy -and [System.IO.File]::Exists($xinputBak)) {
            if ([System.IO.File]::Exists($targetXinput)) {
                [System.IO.File]::Delete($targetXinput)
            }
            [System.IO.File]::Move($xinputBak, $targetXinput)
            Write-Ok 'Restored pre-existing xinput1_4.dll from xinput1_4.dll.pre-vise.bak'
        }
        Restore-PreservedXInputOrig -TargetDir $TargetDir -Record $preservedXinput -KeepProxy $keepProxy

        # Restore the pre-existing non-VISE ViceHook.dll, unless another one has since taken its place.
        if (-not $keepViceHook -and $hasViceHookBackup -and -not (Test-Path -LiteralPath $targetViceHook)) {
            [System.IO.File]::Move($vicehookBak, $targetViceHook)
            Write-Ok "Restored pre-existing ViceHook.dll from $(Split-Path -Leaf $vicehookBak)"
        }
        if ($pluginViceHookBak) {
            [System.IO.File]::Move($pluginViceHookBak, $pluginViceHook)
            Write-Ok 'Restored pre-existing plugins/ViceHook.dll'
        }

        # Remove VISE directories ONLY if completely empty (never touch user files!).
        $keroseneDir = Join-Path $TargetDir 'plugins\Kerosene'
        if ([System.IO.Directory]::Exists($keroseneDir)) {
            $kSubDirs = @(Get-ChildItem -LiteralPath $keroseneDir -Directory -Recurse -ErrorAction SilentlyContinue |
                Sort-Object { $_.FullName.Length } -Descending)
            foreach ($kd in $kSubDirs) {
                $kChildren = @(Get-ChildItem -LiteralPath $kd.FullName -Force -ErrorAction SilentlyContinue)
                if ($kChildren.Count -eq 0) {
                    [System.IO.Directory]::Delete($kd.FullName, $false)
                }
            }
            $kRootChildren = @(Get-ChildItem -LiteralPath $keroseneDir -Force -ErrorAction SilentlyContinue)
            if ($kRootChildren.Count -eq 0) {
                [System.IO.Directory]::Delete($keroseneDir, $false)
            }
        }
        $dirsToPrune = @(
            'mods\stream',
            'mods',
            'scripts\lib',
            'scripts\examples',
            'scripts',
            'plugins\locales',
            'plugins',
            'profiles',
            'tools'
        )
        $keptNonEmpty = [System.Collections.Generic.List[string]]::new()
        foreach ($d in $dirsToPrune) {
            $fullDir = Join-Path $TargetDir $d
            if ([System.IO.Directory]::Exists($fullDir)) {
                $children = @(Get-ChildItem -LiteralPath $fullDir -Force -ErrorAction SilentlyContinue)
                if ($children.Count -eq 0) {
                    [System.IO.Directory]::Delete($fullDir, $false)
                } else {
                    $keptNonEmpty.Add($d)
                }
            }
        }

        Write-Host ''
        Write-Host '  ====================================================================' -ForegroundColor Green
        Write-Host "   VISE UNINSTALLED CLEANLY! ($removedCount file(s) removed)" -ForegroundColor Green
        Write-Host '  ====================================================================' -ForegroundColor Green
        if ($keptNonEmpty.Count -gt 0) {
            Write-Info "Kept non-empty folder(s) containing your custom files: $($keptNonEmpty -join ', ')"
        }
        Write-Host '  Runner executable, SDL3.dll, custom mods/scripts, and saves were left untouched.' -ForegroundColor Gray
        return 0
    } catch {
        Write-Host ''
        Write-Err "Uninstall encountered an error: $($_.Exception.Message)"
        Write-Host '      Make sure your runner is closed and try again.' -ForegroundColor Yellow
        return 1
    }
}

# ---------------------------------------------------------------------------
# Interactive Menu Wrappers
# ---------------------------------------------------------------------------
function Invoke-InstallViseInteractive {
    param([string]$PreselectedPath = '')
    Show-Banner
    Write-Host '  --- Install / Update VISE ---' -ForegroundColor White
    Write-Host ''

    if (-not (Test-BundleReady)) {
        Show-MissingPayloadMessage
        Wait-ForEnter
        return
    }

    $selection = if (-not [string]::IsNullOrWhiteSpace($PreselectedPath)) {
        Resolve-ExplicitTargetPath -RawPath $PreselectedPath -Mode 'install'
    } else {
        Resolve-TargetRunnerFolder -Mode 'install'
    }
    if ($null -eq $selection) {
        Write-Info 'Install cancelled.'
        Wait-ForEnter
        return
    }

    $menuChoice = Select-TrainerMenuChoice
    if ($null -eq $menuChoice) {
        Wait-ForEnter
        return
    }
    $null = Invoke-InstallCore -TargetDir $selection.DirPath -RunnerExes $selection.RunnerExes -Interactive $true -MenuChoice $menuChoice
    Wait-ForEnter
}

function Invoke-UninstallViseInteractive {
    Show-Banner
    Write-Host '  --- Uninstall VISE ---' -ForegroundColor White
    Write-Host ''

    $selection = Resolve-TargetRunnerFolder -Mode 'uninstall'
    if ($null -eq $selection) {
        Write-Info 'Uninstall cancelled.'
        Wait-ForEnter
        return
    }

    $null = Invoke-UninstallCore -TargetDir $selection.DirPath -Interactive $true
    Wait-ForEnter
}

function Show-CliUsage {
    Write-Host 'VISE 1-Click Installer CLI Usage:' -ForegroundColor Cyan
    Write-Host '  Install-VISE.cmd                           Launch interactive installer menu'
    Write-Host '  Install-VISE.cmd /install   "<runner_dir>" [-Menu vise|kerosene|kerosene-only|none | --no-trainer] [-DisableExternalViceHook] [-MigrateModsAsi] [--keep-kerosene-hotkeys]'
    Write-Host '  Install-VISE.cmd /uninstall "<runner_dir>" Non-interactive clean uninstall'
    Write-Host '  Install-VISE.cmd /help                     Show this help text'
    Write-Host ''
    Write-Host 'Environment overrides: VISE_MENU=vise|kerosene|kerosene-only|none'
    Write-Host 'Exit codes: 0=OK, 1=Error/Bad args, 2=Missing bundle DLLs, 3=Runner running/locked, 4=Nothing to uninstall'
}

# ---------------------------------------------------------------------------
# Entry Point: CLI Mode vs Interactive Menu
# ---------------------------------------------------------------------------
$arg1 = if ($null -ne $env:VISE_ARG1) { $env:VISE_ARG1.Trim() } else { '' }
$arg2 = if ($null -ne $env:VISE_ARG2) { $env:VISE_ARG2.Trim() } else { '' }

if (-not [string]::IsNullOrWhiteSpace($arg1)) {
    switch -Regex ($arg1.ToLowerInvariant()) {
        '^(/|\-\-?)install$' {
            if (-not (Test-BundleReady)) {
                Show-MissingPayloadMessage
                exit 2
            }
            if ([string]::IsNullOrWhiteSpace($arg2)) {
                Write-Err 'Missing target folder for /install.'
                Show-CliUsage
                exit 1
            }
            $extraArgs = [System.Collections.Generic.List[string]]::new()
            foreach ($idx in 3..8) {
                $val = [Environment]::GetEnvironmentVariable("VISE_ARG$idx")
                if (-not [string]::IsNullOrWhiteSpace($val)) {
                    $extraArgs.Add($val.Trim())
                }
            }
            $opts = Parse-InstallOptions -Arguments $extraArgs.ToArray()
            if (-not [string]::IsNullOrWhiteSpace($opts.Error)) {
                Write-Err $opts.Error
                exit 1
            }
            $menuChoice = $opts.MenuChoice
            if ([string]::IsNullOrWhiteSpace($menuChoice)) {
                if (-not [string]::IsNullOrWhiteSpace($env:VISE_MENU)) {
                    $envMenu = Resolve-MenuChoiceValue -Raw $env:VISE_MENU
                    if ($null -eq $envMenu) {
                        Write-Err "Invalid VISE_MENU value '$($env:VISE_MENU)'. Expected: vise, kerosene, kerosene-only, or none."
                        exit 1
                    }
                    $menuChoice = $envMenu
                } else {
                    $menuChoice = 'vise'
                }
            }
            $sel = Resolve-ExplicitTargetPath -RawPath $arg2 -Mode 'install'
            if ($null -eq $sel) {
                exit 1
            }
            $code = Invoke-InstallCore -TargetDir $sel.DirPath -RunnerExes $sel.RunnerExes -Interactive $false -MenuChoice $menuChoice -KeroseneSource $opts.KeroseneSource -DisableBundledViceHook $opts.DisableBundledViceHook -KeepKeroseneHotkeys $opts.KeepKeroseneHotkeys -MigrateModsAsi $opts.MigrateModsAsi
            exit $code
        }
        '^(/|\-\-?)uninstall$' {
            if ([string]::IsNullOrWhiteSpace($arg2)) {
                Write-Err 'Missing target folder for /uninstall.'
                Show-CliUsage
                exit 1
            }
            $sel = Resolve-ExplicitTargetPath -RawPath $arg2 -Mode 'uninstall'
            if ($null -eq $sel) {
                exit 1
            }
            $code = Invoke-UninstallCore -TargetDir $sel.DirPath -Interactive $false
            exit $code
        }
        '^(/(\?|help)|\-\-?help|\-h)$' {
            Show-CliUsage
            exit 0
        }
        default {
            # Dragging a runner folder or .exe directly onto Install-VISE.cmd in Windows Explorer.
            if ($arg1.StartsWith('/') -or $arg1.StartsWith('-')) {
                Write-Err "Unknown argument: $arg1"
                Show-CliUsage
                exit 1
            }
            Invoke-InstallViseInteractive -PreselectedPath $arg1
            exit 0
        }
    }
}

# Interactive Main Menu Loop
while ($true) {
    Show-Banner

    if (-not (Test-BundleReady)) {
        Write-Warn 'Bundle DLLs (xinput1_4.dll / vise_core.dll) not found next to Install-VISE.cmd.'
        Write-Host '      Extract the ENTIRE ZIP archive before choosing [1] Install.' -ForegroundColor Yellow
        Write-Host ''
    }

    Write-Host '  What would you like to do?' -ForegroundColor White
    Write-Host ''
    Write-Host '    [1] Install / Update VISE        (1-Click setup into your runner folder)' -ForegroundColor Green
    Write-Host '    [2] Uninstall VISE               (Clean removal; keeps runner & saves)' -ForegroundColor Yellow
    Write-Host '    [3] Open VISE Fluxer Community   (https://fluxer.gg/qVj9nZUv)' -ForegroundColor Cyan
    Write-Host '    [4] Open VISE Native DB          (https://letilav0.github.io/VISE/)' -ForegroundColor Cyan
    Write-Host '    [0] Exit' -ForegroundColor DarkGray
    Write-Host ''

    $choice = Read-PromptLine '  Select an option [1-4, 0 to exit]: '
    if ($null -eq $choice) {
        break
    }

    switch ($choice.Trim()) {
        '1' { Invoke-InstallViseInteractive }
        '2' { Invoke-UninstallViseInteractive }
        '3' {
            Open-UrlSafe -Url $FLUXER_URL -Label 'VISE Fluxer Community'
            Wait-ForEnter
        }
        '4' {
            Open-UrlSafe -Url $NATIVE_DB_URL -Label 'VISE Native DB'
            Wait-ForEnter
        }
        '0' { break }
        'q' { break }
        'Q' { break }
        default {
            Write-Warn "Unknown option '$choice'. Please enter 1, 2, 3, 4, or 0."
            Start-Sleep -Milliseconds 900
        }
    }

    if ($choice.Trim() -in @('0', 'q', 'Q')) {
        break
    }
}
exit 0
