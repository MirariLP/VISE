<#
.SYNOPSIS
Packages a self-contained Windows x64 VISE drop-in runner bundle ZIP.

.DESCRIPTION
Builds <OutDir>\VISE-Runner-Bundle-<Version>-windows-x64.zip containing the
1-click Windows installer (Install-VISE.cmd), xinput1_4.dll proxy adapter,
vise_core.dll, ViceHook.dll compatibility bridge, build profile and native map
catalog, built-in plugins (vise-menu.asi, vise-vfs.asi, vise-mnk.asi,
vise-textures.asi, vise-luau.asi, hello.asi), starter scripts & shared libraries, default
vise.ini, vise-bundle.json manifest, runner integration README and docs,
licenses, and SHA256SUMS.txt.
Verifies PE32+ x64 headers on all packaged binaries and validates the archive
inventory and SHA-256 digests before finishing.
#>
[CmdletBinding()]
param(
    [string]$BuildDir = 'build/luau-x64',

    [ValidateSet('Debug', 'Release')]
    [string]$Config = 'Release',

    [string]$OutDir = 'build/luau-x64/dist',

    [string]$Version = '',

    [switch]$IncludeLuau = $true,

    [switch]$IncludeMenu = $true,

    [switch]$IncludeVfs = $true,

    [switch]$IncludeMnk = $true,

    [switch]$IncludeTextures = $true,

    [switch]$IncludeViceHook = $true,

    # Optional upstream Kerosene archive to sanitize and pack as optional/kerosene.zip.
    [string]$KeroseneZip = '',

    # Optional tag label recorded in vise-bundle.json (defaults to packaging/kerosene.json tag).
    [string]$KeroseneTag = '',

    # Used by package-kelvaroq-bundle.ps1 for script-hook installs.
    [switch]$Kelvaroq
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

$RepoRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path

if ([string]::IsNullOrWhiteSpace($Version)) {
    $cmakeFile = Join-Path $RepoRoot 'CMakeLists.txt'
    if (Test-Path -LiteralPath $cmakeFile -PathType Leaf) {
        $cmakeText = Get-Content -LiteralPath $cmakeFile -Raw
        if ($cmakeText -match '(?m)^\s*project\(\s*VISE\s+VERSION\s+([0-9]+(?:\.[0-9]+)*)') {
            $Version = $Matches[1]
        }
    }
    if ([string]::IsNullOrWhiteSpace($Version)) {
        $Version = '0.1.0'
    }
}
if ($Version -match '^v([0-9].*)$') {
    $Version = $Matches[1]
}
if ($Version -notmatch '^[0-9A-Za-z][0-9A-Za-z._-]{0,63}$') {
    throw "Invalid -Version '$Version': expected 1-64 characters from [0-9A-Za-z._-]."
}

if ($Kelvaroq) {
    $BundleName = "VISE-Kelvaroq-$Version-windows-x64"
    $adapter = 'kelvaroq'
    $entryDll = 'vise_kelvaroq_hook.dll'
    $readme = 'docs/kelvaroq.md'
} else {
    $BundleName = "VISE-Runner-Bundle-$Version-windows-x64"
    $adapter = 'xinput1_4'
    $entryDll = 'xinput1_4.dll'
    $readme = 'docs/runner-integration.md'
}
$BundlePrefix = $BundleName + '/'
$Utf8NoBom = [System.Text.UTF8Encoding]::new($false)

function Get-BytesSha256Hex {
    param([Parameter(Mandatory = $true)][byte[]]$Bytes)

    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        $hashBytes = $sha.ComputeHash($Bytes)
        return ([System.BitConverter]::ToString($hashBytes)).Replace('-', '').ToLowerInvariant()
    } finally {
        $sha.Dispose()
    }
}

function Get-FileSha256Hex {
    param([Parameter(Mandatory = $true)][string]$LiteralPath)
    return (Get-FileHash -LiteralPath $LiteralPath -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Assert-PeX64Bytes {
    param(
        [Parameter(Mandatory = $true)][byte[]]$Bytes,
        [Parameter(Mandatory = $true)][string]$Label
    )

    if ($Bytes.Length -lt 64 -or [System.BitConverter]::ToUInt16($Bytes, 0) -ne 0x5A4D) {
        throw "$Label is missing a valid DOS (MZ) header."
    }

    $peOffset = [System.BitConverter]::ToInt32($Bytes, 60)
    if ($peOffset -lt 64 -or $peOffset -gt ($Bytes.Length - 26)) {
        throw "$Label has an invalid PE header offset ($peOffset)."
    }

    if ([System.BitConverter]::ToUInt32($Bytes, $peOffset) -ne 0x00004550) {
        throw "$Label is missing a valid PE signature."
    }

    $machine = [System.BitConverter]::ToUInt16($Bytes, $peOffset + 4)
    if ($machine -ne 0x8664) {
        throw "$Label is not an x64 PE image (COFF machine=0x$($machine.ToString('X4')))."
    }

    $optHeaderSize = [System.BitConverter]::ToUInt16($Bytes, $peOffset + 20)
    if ($optHeaderSize -lt 2) {
        throw "$Label is missing a PE optional header."
    }

    $optMagic = [System.BitConverter]::ToUInt16($Bytes, $peOffset + 24)
    if ($optMagic -ne 0x020B) {
        throw "$Label is not a PE32+ image (optional header magic=0x$($optMagic.ToString('X4')))."
    }
}

function Read-ZipEntryBytes {
    param([Parameter(Mandatory = $true)][System.IO.Compression.ZipArchiveEntry]$Entry)

    $ms = [System.IO.MemoryStream]::new()
    try {
        $stream = $Entry.Open()
        try {
            $stream.CopyTo($ms)
        } finally {
            $stream.Dispose()
        }
        return ,$ms.ToArray()
    } finally {
        $ms.Dispose()
    }
}

$BuildRoot = if ([System.IO.Path]::IsPathRooted($BuildDir)) {
    [System.IO.Path]::GetFullPath($BuildDir)
} else {
    [System.IO.Path]::GetFullPath((Join-Path $RepoRoot $BuildDir))
}
$OutRoot = if ([System.IO.Path]::IsPathRooted($OutDir)) {
    [System.IO.Path]::GetFullPath($OutDir)
} else {
    [System.IO.Path]::GetFullPath((Join-Path $RepoRoot $OutDir))
}

$includeLuauBool     = [bool]$IncludeLuau
$includeMenuBool     = [bool]$IncludeMenu
$includeVfsBool      = [bool]$IncludeVfs
$includeMnkBool      = [bool]$IncludeMnk
$includeTexturesBool = [bool]$IncludeTextures
$includeViceHookBool = [bool]$IncludeViceHook
$bundledKeroseneVersion = ''

function New-SanitizedKerosenePayload {
    param([Parameter(Mandatory = $true)][string]$ZipPath)

    if (-not (Test-Path -LiteralPath $ZipPath -PathType Leaf)) {
        throw "Kerosene archive not found at '$ZipPath'."
    }

    $srcZip = [System.IO.Compression.ZipFile]::OpenRead($ZipPath)
    $selected = [System.Collections.Generic.List[object]]::new()
    $licenseBytes = $null
    $hasAsi = $false
    try {
        foreach ($entry in $srcZip.Entries) {
            $norm = ($entry.FullName -replace '\\', '/').TrimStart('/')
            if ([string]::IsNullOrWhiteSpace($norm) -or $norm.EndsWith('/')) { continue }
            if ($norm -match '[:\x00-\x1f]|(^|/)(\.{1,2})(/|$)|//|[. ](/|$)') { continue }

            $leaf = $norm.Substring($norm.LastIndexOf('/') + 1)
            if ($leaf -in @('ViceHook.dll', 'xinput1_4.dll', 'SDL3.dll')) { continue }

            $targetRel = ''
            $isAsi = $false
            if ($norm -imatch '^(?:[^/]+/)?mods/Kerosene\.asi$' -or $norm -ieq 'Kerosene.asi') {
                $targetRel = 'mods/Kerosene.asi'
                $isAsi = $true
            } elseif ($norm -imatch '^(?:[^/]+/)?mods/Kerosene/(.+)$' -or $norm -imatch '^Kerosene/(.+)$') {
                $sub = $Matches[1]
                if ([string]::IsNullOrWhiteSpace($sub) -or
                    $sub -match '(^|/)(\.data|updater)(/|$)' -or
                    $sub -imatch '(^|/)update\.(bat|sh)$') {
                    continue
                }
                $targetRel = "mods/Kerosene/$sub"
            } elseif ($norm -imatch '^(?:[^/]+/)?licenses/Kerosene-LICENSE\.txt$') {
                $licenseBytes = Read-ZipEntryBytes -Entry $entry
                $targetRel = 'licenses/Kerosene-LICENSE.txt'
            } else {
                continue
            }

            $entryBytes = Read-ZipEntryBytes -Entry $entry
            if ($isAsi) {
                Assert-PeX64Bytes -Bytes $entryBytes -Label "Kerosene binary '$($entry.FullName)'"
                $hasAsi = $true
            }
            $selected.Add([PSCustomObject]@{
                RelPath = $targetRel
                Bytes   = $entryBytes
            })
        }
    } finally {
        $srcZip.Dispose()
    }

    if (-not $hasAsi) {
        throw "Kerosene archive '$ZipPath' does not contain mods/Kerosene.asi."
    }

    $ms = [System.IO.MemoryStream]::new()
    try {
        $outZip = [System.IO.Compression.ZipArchive]::new($ms, [System.IO.Compression.ZipArchiveMode]::Create, $true)
        try {
            foreach ($item in ($selected | Sort-Object -Property RelPath)) {
                $outEntry = $outZip.CreateEntry($item.RelPath, [System.IO.Compression.CompressionLevel]::Optimal)
                $outStream = $outEntry.Open()
                try {
                    $outStream.Write($item.Bytes, 0, $item.Bytes.Length)
                } finally {
                    $outStream.Dispose()
                }
            }
        } finally {
            $outZip.Dispose()
        }
        return [PSCustomObject]@{
            ZipBytes     = $ms.ToArray()
            LicenseBytes = $licenseBytes
            EntryCount   = $selected.Count
        }
    } finally {
        $ms.Dispose()
    }
}

$viseIniText = @(
    '[vise]'
    'tick_hz = 60'
    'game_tick = frame'
    'log_level = info'
    'enable_luau_watch = true'
    '# Optional QoL: set any to true to enable.'
    'hide_cursor = false'
    'auto_skip_intro = false'
    'skip_intro_videos = false'
) -join "`n"
$viseIniText += "`n"
if ($Kelvaroq) {
    # These are normally added by Install-VISE.cmd.
    $viseIniText += "enable_overlay = true`n`n[luau]`nmax_scripts = 64`n"
}
$viseIniBytes = $Utf8NoBom.GetBytes($viseIniText)

$items = [System.Collections.Generic.List[object]]::new()
$items.Add([PSCustomObject]@{
    RelPath    = $entryDll
    SourcePath = Join-Path $BuildRoot "adapters/$adapter/$Config/$entryDll"
    Bytes      = $null
    IsPeX64    = $true
})
$items.Add([PSCustomObject]@{
    RelPath    = 'vise_core.dll'
    SourcePath = Join-Path $BuildRoot "core/$Config/vise_core.dll"
    Bytes      = $null
    IsPeX64    = $true
})
if ($includeViceHookBool) {
    $viceHookCandidates = @(
        (Join-Path $BuildRoot "compat/$Config/ViceHook.dll"),
        (Join-Path $BuildRoot 'compat/ViceHook.dll'),
        (Join-Path $BuildRoot "compat/vicehook/$Config/ViceHook.dll")
    )
    $viceHookPath = $null
    foreach ($candidate in $viceHookCandidates) {
        if (Test-Path -LiteralPath $candidate -PathType Leaf) {
            $viceHookPath = $candidate
            break
        }
    }
    if ($null -ne $viceHookPath) {
        $items.Add([PSCustomObject]@{
            RelPath    = 'ViceHook.dll'
            SourcePath = $viceHookPath
            Bytes      = $null
            IsPeX64    = $true
        })
    } else {
        Write-Warning "ViceHook.dll not found under '$BuildRoot\compat'; omitting from runner bundle."
    }
}
$items.Add([PSCustomObject]@{
    RelPath    = 'profiles/1.0.2.1.json'
    SourcePath = Join-Path $RepoRoot 'profiles/1.0.2.1.json'
    Bytes      = $null
    IsPeX64    = $false
})
$items.Add([PSCustomObject]@{
    RelPath    = 'profiles/natives.1.0.2.1.json'
    SourcePath = Join-Path $RepoRoot 'profiles/natives.1.0.2.1.json'
    Bytes      = $null
    IsPeX64    = $false
})
$items.Add([PSCustomObject]@{
    RelPath    = 'plugins/.disabled/hello.asi'
    SourcePath = Join-Path $BuildRoot "plugins/hello-asi/$Config/hello.asi"
    Bytes      = $null
    IsPeX64    = $true
})
$consolePluginPath = Join-Path $BuildRoot "plugins/vise-console/$Config/vise-console.asi"
if (Test-Path -LiteralPath $consolePluginPath -PathType Leaf) {
    $items.Add([PSCustomObject]@{
        RelPath    = 'plugins/.disabled/vise-console.asi'
        SourcePath = $consolePluginPath
        Bytes      = $null
        IsPeX64    = $true
    })
}
if ($includeLuauBool) {
    $items.Add([PSCustomObject]@{
        RelPath    = 'plugins/vise-luau.asi'
        SourcePath = Join-Path $BuildRoot "plugins/luau/$Config/vise-luau.asi"
        Bytes      = $null
        IsPeX64    = $true
    })
    $items.Add([PSCustomObject]@{
        RelPath    = 'scripts/examples/reminder.luau'
        SourcePath = Join-Path $RepoRoot 'hosts/offline-demo/reminder.luau'
        Bytes      = $null
        IsPeX64    = $false
    })

    $libDir = Join-Path $RepoRoot 'scripts/lib'
    $libFiles = if (Test-Path -LiteralPath $libDir -PathType Container) {
        # make-ui-kit-atlas.py --swf output is made from the player's own game: never shipped.
        @(Get-ChildItem -LiteralPath $libDir -Filter '*.luau' -File | Where-Object { $_.Name -ne 'ui_kit_font_game.luau' } | Sort-Object -Property Name)
    } else {
        @()
    }
    if ($libFiles.Count -eq 0) {
        throw "No shared Luau modules (*.luau) found under '$libDir'."
    }
    foreach ($requiredLib in @('vise_helpers.luau', 'math_helpers.luau', 'entity_meta.luau', 'prompt_hub.luau')) {
        $reqLibPath = Join-Path $libDir $requiredLib
        if (-not (Test-Path -LiteralPath $reqLibPath -PathType Leaf)) {
            throw "Required shared Luau module missing: '$reqLibPath'."
        }
    }
    foreach ($libFile in $libFiles) {
        $items.Add([PSCustomObject]@{
            RelPath    = "scripts/lib/$($libFile.Name)"
            SourcePath = $libFile.FullName
            Bytes      = $null
            IsPeX64    = $false
        })
    }
    # Pictures a shared module draws with (the UI kit's own atlas).
    foreach ($libPicture in @(Get-ChildItem -LiteralPath $libDir -Filter '*.png' -File | Where-Object { $_.Name -ne 'ui_kit_atlas_game.png' } | Sort-Object -Property Name)) {
        $items.Add([PSCustomObject]@{
            RelPath    = "scripts/lib/$($libPicture.Name)"
            SourcePath = $libPicture.FullName
            Bytes      = $null
            IsPeX64    = $false
        })
    }

    $examplesDir = Join-Path $RepoRoot 'scripts/examples'
    $exampleFiles = if (Test-Path -LiteralPath $examplesDir -PathType Container) {
        @(Get-ChildItem -LiteralPath $examplesDir -Filter '*.luau' -File | Sort-Object -Property Name)
    } else {
        @()
    }
    if ($exampleFiles.Count -eq 0) {
        throw "No example Luau scripts (*.luau) found under '$examplesDir'."
    }
    $perfHudPath = Join-Path $examplesDir 'perf_hud.luau'
    if (-not (Test-Path -LiteralPath $perfHudPath -PathType Leaf)) {
        throw "Required example Luau script missing: '$perfHudPath'."
    }
    foreach ($exampleFile in $exampleFiles) {
        $items.Add([PSCustomObject]@{
            RelPath    = "scripts/examples/$($exampleFile.Name)"
            SourcePath = $exampleFile.FullName
            Bytes      = $null
            IsPeX64    = $false
        })
    }
    # Preserve the script-relative paths used by GameUI.picture_load and GameUI.sound.
    foreach ($asset in @('game_ui_quadrants.png', 'game_ui_demo/icon.png', 'game_ui_demo/wallpaper.png',
                         'game_ui_demo/wallpaper_blurred.png', 'game_ui_demo/click.wav')) {
        $items.Add([PSCustomObject]@{
            RelPath    = "scripts/examples/$asset"
            SourcePath = Join-Path $examplesDir $asset
            Bytes      = $null
            IsPeX64    = $false
        })
    }
    # Pictures the UI kit examples show; they sit beside the examples, as the examples expect.
    $examplePicturesDir = Join-Path $examplesDir 'ui_kit_examples'
    if (Test-Path -LiteralPath $examplePicturesDir -PathType Container) {
        foreach ($examplePicture in @(Get-ChildItem -LiteralPath $examplePicturesDir -Filter '*.png' -File | Sort-Object -Property Name)) {
            $items.Add([PSCustomObject]@{
                RelPath    = "scripts/examples/ui_kit_examples/$($examplePicture.Name)"
                SourcePath = $examplePicture.FullName
                Bytes      = $null
                IsPeX64    = $false
            })
        }
    }
}
$vscodeDir = Join-Path $RepoRoot 'sdk/vscode'
$vscodeFiles = if (Test-Path -LiteralPath $vscodeDir -PathType Container) {
    @(Get-ChildItem -LiteralPath $vscodeDir -File | Sort-Object -Property Name)
} else {
    @()
}
if ($vscodeFiles.Count -eq 0) {
    throw "No VS Code Modder Kit files found under '$vscodeDir'."
}
foreach ($vscodeFile in $vscodeFiles) {
    $items.Add([PSCustomObject]@{
        RelPath    = "sdk/vscode/$($vscodeFile.Name)"
        SourcePath = $vscodeFile.FullName
        Bytes      = $null
        IsPeX64    = $false
    })
}
$items.Add([PSCustomObject]@{
    RelPath    = 'sdk/luau/vise.d.luau'
    SourcePath = Join-Path $RepoRoot 'sdk/luau/vise.d.luau'
    Bytes      = $null
    IsPeX64    = $false
})
if ($includeMenuBool) {
    $menuPluginPath = Join-Path $BuildRoot "plugins/vise-menu/$Config/vise-menu.asi"
    if (Test-Path -LiteralPath $menuPluginPath -PathType Leaf) {
        $items.Add([PSCustomObject]@{
            RelPath    = 'plugins/vise-menu.asi'
            SourcePath = $menuPluginPath
            Bytes      = $null
            IsPeX64    = $true
        })
        $items.Add([PSCustomObject]@{
            RelPath    = 'plugins/locales/README.txt'
            SourcePath = Join-Path $RepoRoot 'plugins/vise-menu/locales/README.txt'
            Bytes      = $null
            IsPeX64    = $false
        })
        # Official menu packs. Install-VISE updates these names and leaves any
        # extra plugins/locales/*.json the user created alone.
        $localeDir = Join-Path $RepoRoot 'plugins/vise-menu/locales'
        $localePacks = @(Get-ChildItem -LiteralPath $localeDir -Filter '*.json' -File | Sort-Object -Property Name)
        foreach ($requiredLocale in @('de.json', 'es.json', 'fr.json', 'ko-KR.json', 'pt-BR.json', 'ru.json', 'tr.json', 'vi.json', 'zh-TW.json')) {
            if (@($localePacks | ForEach-Object { $_.Name }) -notcontains $requiredLocale) {
                throw "Required menu locale pack missing: '$(Join-Path $localeDir $requiredLocale)'."
            }
        }
        foreach ($localePack in $localePacks) {
            $items.Add([PSCustomObject]@{
                RelPath    = "plugins/locales/$($localePack.Name)"
                SourcePath = $localePack.FullName
                Bytes      = $null
                IsPeX64    = $false
            })
        }
    } else {
        Write-Warning "vise-menu.asi not found at '$menuPluginPath'; omitting from runner bundle."
    }
}
if ($includeVfsBool) {
    $vfsPluginPath = Join-Path $BuildRoot "plugins/vise-vfs/$Config/vise-vfs.asi"
    if (Test-Path -LiteralPath $vfsPluginPath -PathType Leaf) {
        $items.Add([PSCustomObject]@{
            RelPath    = 'plugins/vise-vfs.asi'
            SourcePath = $vfsPluginPath
            Bytes      = $null
            IsPeX64    = $true
        })
        $items.Add([PSCustomObject]@{
            RelPath    = 'mods/README.txt'
            SourcePath = $null
            Bytes      = $Utf8NoBom.GetBytes("Drop loose override files into subfolders matching RAGE mounts:`r`n  mods/common/data/handling.meta  ->  common:/data/handling.meta`r`n  mods/platform/data/...          ->  platform:/data/...`r`n  mods/g/common.rpf               ->  g:/common.rpf`r`n`r`nFor single-file streaming overrides and brand-new add-on assets (zero .rpf copying), drop files into mods/stream/ (see mods/stream/README.txt).`r`n")
            IsPeX64    = $false
        })
        $items.Add([PSCustomObject]@{
            RelPath    = 'mods/stream/README.txt'
            SourcePath = $null
            Bytes      = $Utf8NoBom.GetBytes("VISE Layer 2 Streaming Overrides & Add-Ons (mods/stream/)`r`n=========================================================`r`nDrop individual RAGE9 streaming files (.zft, .zdr, .ztd, .zcd, .zdd, .zbn, .zmap, .ztyp, .zmt, etc.) directly into this folder (or any subfolder) to override stock streaming assets or register brand-new add-on assets without copying .rpf archives.`r`n`r`nExamples:`r`n  mods/stream/adder.zdr              -> overrides existing streaming drawable`r`n  mods/stream/my_pack/custom.ztd     -> registers brand-new add-on texture dictionary`r`n`r`nNotes:`r`n- Subfolders are scanned recursively.`r`n- README.txt, .txt, .md, and .ini files are ignored.`r`n- Symlinks, '..' traversal, and paths longer than 250 bytes are rejected.`r`n")
            IsPeX64    = $false
        })
    } else {
        Write-Warning "vise-vfs.asi not found at '$vfsPluginPath'; omitting from runner bundle."
    }
}
if ($includeMnkBool) {
    $mnkPluginPath = Join-Path $BuildRoot "plugins/vise-mnk/$Config/vise-mnk.asi"
    if (Test-Path -LiteralPath $mnkPluginPath -PathType Leaf) {
        $items.Add([PSCustomObject]@{
            RelPath    = 'plugins/vise-mnk.asi'
            SourcePath = $mnkPluginPath
            Bytes      = $null
            IsPeX64    = $true
        })
    } else {
        Write-Warning "vise-mnk.asi not found at '$mnkPluginPath'; omitting from runner bundle."
    }
}
if ($includeTexturesBool) {
    $texturesPluginPath = Join-Path $BuildRoot "plugins/vise-textures/$Config/vise-textures.asi"
    if (Test-Path -LiteralPath $texturesPluginPath -PathType Leaf) {
        $items.Add([PSCustomObject]@{
            RelPath    = 'plugins/vise-textures.asi'
            SourcePath = $texturesPluginPath
            Bytes      = $null
            IsPeX64    = $true
        })
        $items.Add([PSCustomObject]@{
            RelPath    = 'mods/textures/README.txt'
            SourcePath = $null
            Bytes      = $Utf8NoBom.GetBytes("VISE Runtime Textures (mods/textures/)`r`n=========================================`r`nDrop .dgtex texture files built with scripts/stream-texture/stream_texture.py here (subfolders are scanned).`r`nplugins/vise-textures.asi serves them through the game's DirectStorage texture-pool reads without changing any game file.`r`n`r`nWorkflow:`r`n  stream_texture.py slots <model.zdr>                         list shader 0 texture slots`r`n  stream_texture.py find --game <game> --key <hex>            find the pool holding a stock key`r`n  stream_texture.py add --pool <pool.ttpf> --template <key> --png tex.png --name my_tex --out mods/textures/my_tex.dgtex`r`n  stream_texture.py slot <model.zdr> --slot DiffuseTex --texture my_tex`r`n`r`nSee docs/custom-textures.md. Remove .dgtex files to undo; do not run texswap.asi alongside vise-textures.asi.`r`n")
            IsPeX64    = $false
        })
    } else {
        Write-Warning "vise-textures.asi not found at '$texturesPluginPath'; omitting from runner bundle."
    }
}
$items.Add([PSCustomObject]@{
    RelPath    = 'tools/validate-luau-scripts.py'
    SourcePath = Join-Path $RepoRoot 'scripts/validate-luau-scripts.py'
    Bytes      = $null
    IsPeX64    = $false
})
$items.Add([PSCustomObject]@{
    RelPath    = 'tools/ragetools-pr-patches.json'
    SourcePath = Join-Path $RepoRoot 'docs/ragetools-pr-patches.json'
    Bytes      = $null
    IsPeX64    = $false
})
if (-not $Kelvaroq) {
    $items.Add([PSCustomObject]@{
        RelPath    = 'tools/vise-manage.py'
        SourcePath = Join-Path $RepoRoot 'scripts/vise-manage.py'
        Bytes      = $null
        IsPeX64    = $false
    })
    $items.Add([PSCustomObject]@{
        RelPath    = 'tools/vise-manage.ps1'
        SourcePath = Join-Path $RepoRoot 'scripts/vise-manage.ps1'
        Bytes      = $null
        IsPeX64    = $false
    })
    $items.Add([PSCustomObject]@{
        RelPath    = 'tools/vise-manage.sh'
        SourcePath = Join-Path $RepoRoot 'scripts/vise-manage.sh'
        Bytes      = $null
        IsPeX64    = $false
    })
    $items.Add([PSCustomObject]@{
        RelPath    = 'Install-VISE.cmd'
        SourcePath = Join-Path $RepoRoot 'scripts/Install-VISE.cmd'
        Bytes      = $null
        IsPeX64    = $false
    })
    $items.Add([PSCustomObject]@{
        RelPath    = 'Install-VISE.sh'
        SourcePath = Join-Path $RepoRoot 'scripts/Install-VISE.sh'
        Bytes      = $null
        IsPeX64    = $false
    })
    if (-not [string]::IsNullOrWhiteSpace($KeroseneZip)) {
        $resolvedKeroseneZip = if ([System.IO.Path]::IsPathRooted($KeroseneZip)) {
            [System.IO.Path]::GetFullPath($KeroseneZip)
        } else {
            [System.IO.Path]::GetFullPath((Join-Path $RepoRoot $KeroseneZip))
        }
        $kerosenePayload = New-SanitizedKerosenePayload -ZipPath $resolvedKeroseneZip
        $items.Add([PSCustomObject]@{
            RelPath    = 'optional/kerosene.zip'
            SourcePath = $null
            Bytes      = $kerosenePayload.ZipBytes
            IsPeX64    = $false
        })
        if ($null -ne $kerosenePayload.LicenseBytes) {
            $items.Add([PSCustomObject]@{
                RelPath    = 'licenses/Kerosene.txt'
                SourcePath = $null
                Bytes      = $kerosenePayload.LicenseBytes
                IsPeX64    = $false
            })
        }
        $bundledKeroseneVersion = $KeroseneTag.Trim()
        if ([string]::IsNullOrWhiteSpace($bundledKeroseneVersion)) {
            $kManifestPath = Join-Path $RepoRoot 'packaging/kerosene.json'
            if (Test-Path -LiteralPath $kManifestPath -PathType Leaf) {
                $kMeta = Get-Content -LiteralPath $kManifestPath -Raw | ConvertFrom-Json
                if ($null -ne $kMeta -and $kMeta.PSObject.Properties['tag']) {
                    $bundledKeroseneVersion = [string]$kMeta.tag
                }
            }
        }
        if ([string]::IsNullOrWhiteSpace($bundledKeroseneVersion)) {
            $bundledKeroseneVersion = 'bundled'
        }
    }
}
$items.Add([PSCustomObject]@{
    RelPath    = 'vise.ini'
    SourcePath = $null
    Bytes      = $viseIniBytes
    IsPeX64    = $false
})
$items.Add([PSCustomObject]@{
    RelPath    = 'README.md'
    SourcePath = Join-Path $RepoRoot $readme
    Bytes      = $null
    IsPeX64    = $false
})
$items.Add([PSCustomObject]@{
    RelPath    = 'docs/compat-layer.md'
    SourcePath = Join-Path $RepoRoot 'docs/compat-layer.md'
    Bytes      = $null
    IsPeX64    = $false
})
$items.Add([PSCustomObject]@{
    RelPath    = 'docs/modder-dx.md'
    SourcePath = Join-Path $RepoRoot 'docs/modder-dx.md'
    Bytes      = $null
    IsPeX64    = $false
})
$items.Add([PSCustomObject]@{
    RelPath    = 'licenses/VISE.txt'
    SourcePath = Join-Path $RepoRoot 'LICENSE'
    Bytes      = $null
    IsPeX64    = $false
})

$items.Add([PSCustomObject]@{
    RelPath    = 'licenses/vicehook.txt'
    SourcePath = Join-Path $RepoRoot 'docs/licenses/vicehook.txt'
    Bytes      = $null
    IsPeX64    = $false
})

if ($includeLuauBool) {
    $luauLicenseCandidates = @(
        (Join-Path $BuildRoot '_deps/vise_luau-src/LICENSE.txt'),
        (Join-Path $BuildRoot '_deps/vise_luau-src/LICENSE')
    )
    $luauLicensePath = $null
    foreach ($candidate in $luauLicenseCandidates) {
        if (Test-Path -LiteralPath $candidate -PathType Leaf) {
            $luauLicensePath = $candidate
            break
        }
    }
    if ($null -ne $luauLicensePath) {
        $items.Add([PSCustomObject]@{
            RelPath    = 'licenses/Luau.txt'
            SourcePath = $luauLicensePath
            Bytes      = $null
            IsPeX64    = $false
        })
    } else {
        Write-Warning "Luau license file not found under '$BuildRoot\_deps\vise_luau-src'; omitting licenses/Luau.txt."
    }
}

if ($Kelvaroq) {
    # Keep Insert available for VISE Menu on installs without the runner installer.
    $items.Add([PSCustomObject]@{
        RelPath    = 'ViceHook.ini'
        SourcePath = $null
        Bytes      = $Utf8NoBom.GetBytes("[keys]`r`nreload_key=145`r`n")
        IsPeX64    = $false
    })
    foreach ($required in @('plugins/vise-menu.asi', 'plugins/vise-luau.asi', 'plugins/vise-mnk.asi',
                            'plugins/vise-vfs.asi', 'plugins/vise-textures.asi', 'licenses/Luau.txt', 'ViceHook.dll')) {
        if ($items.RelPath -notcontains $required) { throw "Missing Kelvaroq bundle file: $required" }
    }
}

$bundledPlugins = @(
    $items |
        Where-Object { $_.RelPath -match '^plugins/[^/]+\.asi$' } |
        ForEach-Object { $_.RelPath } |
        Sort-Object
)
$compatLibraries = @(
    $items |
        Where-Object { $_.RelPath -ieq 'ViceHook.dll' } |
        ForEach-Object { $_.RelPath } |
        Sort-Object
)
$preservedUserFiles = @(
    'vise.ini',
    'plugins/vise-menu-settings.json',
    'plugins/vise-mnk.ini',
    'plugins/locales/'
)
$features = @(
    'packages'
)
$bundledPluginsJson = if ($bundledPlugins.Count -gt 0) {
    '[' + (($bundledPlugins | ForEach-Object { '"' + $_ + '"' }) -join ', ') + ']'
} else {
    '[]'
}
$compatLibrariesJson = if ($compatLibraries.Count -gt 0) {
    '[' + (($compatLibraries | ForEach-Object { '"' + $_ + '"' }) -join ', ') + ']'
} else {
    '[]'
}
$preservedUserFilesJson = '[' + (($preservedUserFiles | ForEach-Object { '"' + $_ + '"' }) -join ', ') + ']'
$featuresJson = if ($features.Count -gt 0) {
    '[' + (($features | ForEach-Object { '"' + $_ + '"' }) -join ', ') + ']'
} else {
    '[]'
}
$bundleManifestText = @(
    '{'
    '  "schema": "vise.bundle_manifest.v1",'
    "  `"version`": `"$Version`","
    '  "platform": "windows-x64",'
    '  "target_build": "1.0.2.1",'
    '  "abi": "1.1",'
    '  "vicehook_abi": "0.34.0",'
    "  `"features`": $featuresJson,"
    if ($Kelvaroq) {
        '  "entry_hook": "vise_kelvaroq_hook.dll",'
        '  "entry_export": "kelvaroq_on_title_mapped",'
    } else {
        '  "entry_proxy": "xinput1_4.dll",'
    }
    '  "core_library": "vise_core.dll",'
    "  `"compat_libraries`": $compatLibrariesJson,"
    "  `"bundled_plugins`": $bundledPluginsJson,"
    if (-not [string]::IsNullOrWhiteSpace($bundledKeroseneVersion)) {
        $escapedKVer = $bundledKeroseneVersion.Replace('\', '\\').Replace('"', '\"')
        '  "bundled_kerosene": {'
        '    "archive": "optional/kerosene.zip",'
        "    `"version`": `"$escapedKVer`""
        '  },'
    }
    "  `"preserved_user_files`": $preservedUserFilesJson"
    '}'
) -join "`n"
$bundleManifestText += "`n"
$null = $bundleManifestText | ConvertFrom-Json
$items.Add([PSCustomObject]@{
    RelPath    = 'vise-bundle.json'
    SourcePath = $null
    Bytes      = $Utf8NoBom.GetBytes($bundleManifestText)
    IsPeX64    = $false
})

# Pre-flight: verify every required source file exists before creating output.
$missingSources = @()
foreach ($item in $items) {
    if ($null -ne $item.SourcePath -and -not (Test-Path -LiteralPath $item.SourcePath -PathType Leaf)) {
        $missingSources += "$($item.RelPath) (expected at '$($item.SourcePath)')"
    }
}
if ($missingSources.Count -gt 0) {
    throw "Missing build or repository artifact(s) for Config='$Config' BuildDir='$BuildRoot': $($missingSources -join '; ')"
}

# Load payloads, verify x64 PE headers on source binaries, and compute SHA-256 checksums.
$preparedEntries = [System.Collections.Generic.List[object]]::new()
foreach ($item in ($items | Sort-Object -Property RelPath)) {
    # Assign directly so PowerShell does not enumerate multi-megabyte byte arrays.
    if ($null -ne $item.SourcePath) {
        $payload = [System.IO.File]::ReadAllBytes($item.SourcePath)
    } else {
        $payload = [byte[]]$item.Bytes
    }

    if ($item.IsPeX64) {
        Assert-PeX64Bytes -Bytes $payload -Label "Source binary '$($item.RelPath)'"
    }

    $sha256 = Get-BytesSha256Hex -Bytes $payload
    $preparedEntries.Add([PSCustomObject]@{
        RelPath = $item.RelPath
        Bytes   = $payload
        Sha256  = $sha256
        IsPeX64 = $item.IsPeX64
    })
}

$checksumLines = foreach ($entry in $preparedEntries) {
    "$($entry.Sha256)  $($entry.RelPath)"
}
$checksumText = ($checksumLines -join "`n") + "`n"
$checksumBytes = $Utf8NoBom.GetBytes($checksumText)

$preparedEntries.Add([PSCustomObject]@{
    RelPath = 'SHA256SUMS.txt'
    Bytes   = $checksumBytes
    Sha256  = Get-BytesSha256Hex -Bytes $checksumBytes
    IsPeX64 = $false
})

if (-not (Test-Path -LiteralPath $OutRoot -PathType Container)) {
    New-Item -ItemType Directory -Path $OutRoot -Force | Out-Null
}

$ZipPath = Join-Path $OutRoot ($BundleName + '.zip')
$TempZipPath = $ZipPath + '.tmp'
if (Test-Path -LiteralPath $TempZipPath -PathType Leaf) {
    Remove-Item -LiteralPath $TempZipPath -Force
}

try {
    $zip = [System.IO.Compression.ZipFile]::Open($TempZipPath, [System.IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($entry in $preparedEntries) {
            $zipEntryName = $BundlePrefix + $entry.RelPath
            $zipEntry = $zip.CreateEntry($zipEntryName, [System.IO.Compression.CompressionLevel]::Optimal)
            $entryStream = $zipEntry.Open()
            try {
                $entryStream.Write($entry.Bytes, 0, $entry.Bytes.Length)
            } finally {
                $entryStream.Dispose()
            }
        }
    } finally {
        $zip.Dispose()
    }

    # Verify packaged archive inventory, SHA-256 digests, and x64 PE headers.
    $verifyZip = [System.IO.Compression.ZipFile]::OpenRead($TempZipPath)
    try {
        $actualEntryNames = @($verifyZip.Entries | Where-Object { $_.Name -ne '' } | ForEach-Object { $_.FullName } | Sort-Object)
        $expectedEntryNames = @($preparedEntries | ForEach-Object { $BundlePrefix + $_.RelPath } | Sort-Object)
        if (Compare-Object $actualEntryNames $expectedEntryNames -CaseSensitive) {
            throw 'Packaged runner bundle ZIP inventory does not match expected files.'
        }

        foreach ($expected in $preparedEntries) {
            $zipEntry = $verifyZip.GetEntry($BundlePrefix + $expected.RelPath)
            if ($null -eq $zipEntry) {
                throw "Missing expected ZIP entry '$($BundlePrefix + $expected.RelPath)'."
            }
            $packagedBytes = Read-ZipEntryBytes -Entry $zipEntry
            $packagedHash = Get-BytesSha256Hex -Bytes $packagedBytes
            if ($packagedHash -cne $expected.Sha256) {
                throw "Packaged entry '$($expected.RelPath)' SHA-256 mismatch."
            }
            if ($expected.IsPeX64) {
                Assert-PeX64Bytes -Bytes $packagedBytes -Label "Packaged binary '$($expected.RelPath)'"
            }
        }
    } finally {
        $verifyZip.Dispose()
    }

    if (Test-Path -LiteralPath $ZipPath -PathType Leaf) {
        Remove-Item -LiteralPath $ZipPath -Force
    }
    Move-Item -LiteralPath $TempZipPath -Destination $ZipPath -Force
} finally {
    if (Test-Path -LiteralPath $TempZipPath -PathType Leaf) {
        Remove-Item -LiteralPath $TempZipPath -Force
    }
}

$archiveSha256 = Get-FileSha256Hex -LiteralPath $ZipPath
$verifiedBinaries = @($preparedEntries | Where-Object { $_.IsPeX64 } | ForEach-Object { $_.RelPath })

if ($Kelvaroq) {
    Write-Output "Packaged VISE Kelvaroq bundle ZIP:"
} else {
    Write-Output "Packaged VISE runner bundle ZIP:"
}
Write-Output "  Archive : $ZipPath"
Write-Output "  Config  : $Config (IncludeLuau=$includeLuauBool, IncludeMenu=$includeMenuBool, IncludeVfs=$includeVfsBool, IncludeMnk=$includeMnkBool, IncludeTextures=$includeTexturesBool, IncludeViceHook=$includeViceHookBool)"
Write-Output "  Files   : $($preparedEntries.Count)"
Write-Output "  PE x64  : $($verifiedBinaries -join ', ')"
Write-Output "  SHA256  : $archiveSha256"
