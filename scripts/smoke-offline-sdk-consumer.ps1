param(
    [Parameter(Mandatory = $true)][string]$Archive,
    [Parameter(Mandatory = $true)][string]$ExtractionParent
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'windows-offline-tools.ps1')

function Confirm-SdkExports {
    param(
        [string]$Dumpbin,
        [string]$Module,
        [string[]]$Expected
    )

    $report = & $Dumpbin /exports $Module
    if ($LASTEXITCODE -ne 0) { throw "Could not inspect exports for $Module" }
    $names = @($report | ForEach-Object {
        if ($_ -match '^[ \t]+\d+[ \t]+[0-9a-fA-F]+[ \t]+[0-9a-fA-F]{8}[ \t]+(\S+)') {
            $Matches[1]
        }
    })
    if ($names.Count -eq 0 -or
        (Compare-Object ($names | Sort-Object) ($Expected | Sort-Object) -CaseSensitive)) {
        throw "Unexpected ABI exports for ${Module}: $($names -join ', ')"
    }
    Write-Output "Verified ABI exports for $(Split-Path -Leaf $Module): $($names -join ', ')"
}

$archiveFile = Get-Item -LiteralPath $Archive
$parent = Get-Item -LiteralPath $ExtractionParent
$nonce = [Guid]::NewGuid().ToString('N').Substring(0, 8)
$workspace = Join-Path $parent.FullName "VISE external SDK $nonce"
if (Test-Path -LiteralPath $workspace) {
    throw 'Expected a fresh external SDK workspace'
}

$extraction = Join-Path $workspace 'Extracted SDK package'
Expand-Archive -LiteralPath $archiveFile.FullName -DestinationPath $extraction
$kit = Join-Path $extraction $archiveFile.BaseName
$source = Join-Path $workspace 'Independent consumer source'
$build = Join-Path $workspace 'Independent consumer build'
$versionProbe = Join-Path $workspace 'Reject incompatible SDK version.cmake'
@(
    'cmake_minimum_required(VERSION 3.24)'
    'find_package(VISE 0.2 QUIET CONFIG PATHS "${VISE_TEST_PREFIX}" NO_DEFAULT_PATH)'
    'if(VISE_FOUND OR NOT VISE_CONSIDERED_VERSIONS)'
    '    message(FATAL_ERROR "The installed 0.1 SDK should be found and rejected for version 0.2")'
    'endif()'
    'message(STATUS "Rejected incompatible SDK 0.2 request")'
) | Set-Content -LiteralPath $versionProbe -Encoding ASCII
cmake "-DVISE_TEST_PREFIX=$kit" -P $versionProbe
if ($LASTEXITCODE -ne 0) { throw 'External SDK version check failed' }

$sample = Join-Path $kit 'examples/sdk-consumer'
Copy-Item -LiteralPath $sample -Destination $source -Recurse

cmake -S $source -B $build -A x64 "-DCMAKE_PREFIX_PATH=$kit" -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF -DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF -DCMAKE_COMPILE_WARNING_AS_ERROR=ON
if ($LASTEXITCODE -ne 0) { throw 'External SDK configure failed' }
$cache = Get-Content -LiteralPath (Join-Path $build 'CMakeCache.txt')
$found = @($cache | Where-Object { $_.StartsWith('VISE_DIR:PATH=') })
$expected = (Join-Path $kit 'lib/cmake/VISE').Replace('\', '/')
if ($found.Count -ne 1 -or $found[0] -ne "VISE_DIR:PATH=$expected") {
    throw 'The consumer did not resolve the SDK config from the extracted package'
}
cmake --build $build --config Release --parallel 4
if ($LASTEXITCODE -ne 0) { throw 'External SDK build failed' }

$dumpbin = Get-ViseDumpbin
$abiExports = @('vise_plugin_init', 'vise_plugin_shutdown')
$luauExports = $abiExports + @('vise_luau_dev_eval', 'vise_luau_dev_list_scripts', 'vise_luau_dev_reload', 'vise_luau_dispatch_ui', 'vise_luau_flush_storage', 'vise_luau_has_ui_handlers', 'vise_luau_queue_source', 'vise_luau_set_anim_pose_bridge', 'vise_luau_set_gameui_bridge', 'vise_luau_set_item_catalog_bridge', 'vise_luau_set_shop_bridge', 'vise_luau_set_spawn_bridge', 'vise_luau_set_test_key', 'vise_luau_set_test_pad', 'vise_luau_set_test_weapon_catalog', 'vise_luau_set_ui_bridge', 'vise_luau_set_weapon_bridge', 'vise_luau_test_arg', 'vise_luau_watch_directory')
Confirm-SdkExports -Dumpbin $dumpbin -Module (Join-Path $kit 'bin/vise-luau.asi') -Expected $luauExports

$hostExe = Join-Path $kit 'bin/vise-sdk-host.exe'
foreach ($language in @(@{ File = 'sdk_c.asi'; Label = 'C' }, @{ File = 'sdk_cpp.asi'; Label = 'C++' })) {
    $plugin = Join-Path $build ("modules/Release/" + $language.File)
    Confirm-SdkExports -Dumpbin $dumpbin -Module $plugin -Expected $abiExports
    $lines = @(& $hostExe $plugin)
    if ($LASTEXITCODE -ne 0) { throw "Offline host could not load $($language.File)" }
    $lines
    $label = $language.Label
    $sequence = @("SDK $label init", "SDK $label tick", "SDK $label tick", "SDK $label shutdown", 'VISE SDK host finished.')
    if (($lines -join "`n") -cne ($sequence -join "`n")) {
        throw "Unexpected init, tick, or shutdown sequence for $($language.File)"
    }
}
Write-Output "Verified relocated SDK and separate C and C++ consumers: $workspace"
