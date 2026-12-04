param()
$ErrorActionPreference = 'Stop'
$manifestPath = Join-Path $PSScriptRoot 'manifest.json'
if (-not (Test-Path -LiteralPath $manifestPath)) { throw 'Run this script in the extracted portable package.' }
$manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
if ($manifest.schema -ne 'unleashed-dumper-portable/1') { throw 'Unknown package manifest.' }
foreach ($file in $manifest.files) {
    $path = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot $file.path))
    if (-not $path.StartsWith($PSScriptRoot.TrimEnd('\')+'\', [StringComparison]::OrdinalIgnoreCase)) { throw 'Invalid manifest path.' }
    if (-not (Test-Path -LiteralPath $path -PathType Leaf) -or (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ne $file.sha256) { throw "Missing or changed file: $($file.path)" }
}
foreach ($lic in @('licenses/imgui.txt','licenses/rapidjson.txt','licenses/capstone.txt','licenses/leechcore.txt','licenses/vmm-runtime-info.txt','licenses/owlib.txt','licenses/tactlib.txt')) {
    if (-not (Test-Path -LiteralPath (Join-Path $PSScriptRoot $lic) -PathType Leaf)) { throw "Missing third-party license file: $lic" }
}
if (-not ('DumperPackageLibraries' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class DumperPackageLibraries {
    [DllImport("kernel32", CharSet=CharSet.Unicode, SetLastError=true)] public static extern IntPtr LoadLibraryEx(string file, IntPtr reserved, uint flags);
    [DllImport("kernel32")] public static extern bool FreeLibrary(IntPtr library);
}
'@
}
foreach ($name in @('capstone.dll','vmm.dll','leechcore.dll','FTD3XX.dll','vcruntime140.dll')) {
    $library = [DumperPackageLibraries]::LoadLibraryEx((Join-Path $PSScriptRoot $name), [IntPtr]::Zero, 0x1100)
    if ($library -eq [IntPtr]::Zero) { throw "$name could not load (Windows error $([Runtime.InteropServices.Marshal]::GetLastWin32Error()))." }
    [void][DumperPackageLibraries]::FreeLibrary($library)
}
$start = New-Object System.Diagnostics.ProcessStartInfo
$start.FileName = Join-Path $PSScriptRoot 'UnleashedDumperV2.exe'
$start.Arguments = '--help'
$start.WorkingDirectory = $PSScriptRoot
$start.UseShellExecute = $false
$start.CreateNoWindow = $true
$start.RedirectStandardOutput = $true
$start.RedirectStandardError = $true
$process = [Diagnostics.Process]::Start($start)
$errorTask = $process.StandardError.ReadToEndAsync()
$help = $process.StandardOutput.ReadToEnd()
$errorText = $errorTask.GetAwaiter().GetResult()
$process.WaitForExit()
if ($process.ExitCode -ne 0 -or $help -notmatch '--scan') { throw "Offline startup check failed: $errorText" }
$process.Dispose()

$assetSyncVerified = 'not bundled'
$assetExe = Join-Path $PSScriptRoot 'tools\asset-sync\UnleashedAssetSync.exe'
if (Test-Path -LiteralPath $assetExe -PathType Leaf) {
    $keyring = Join-Path $PSScriptRoot 'tools\asset-sync\Overwatch.keyring'
    if (-not (Test-Path -LiteralPath $keyring -PathType Leaf)) { throw 'Missing tools/asset-sync/Overwatch.keyring.' }
    $asStart = New-Object System.Diagnostics.ProcessStartInfo
    $asStart.FileName = $assetExe
    $asStart.Arguments = '--help'
    $asStart.WorkingDirectory = Split-Path -Parent $assetExe
    $asStart.UseShellExecute = $false
    $asStart.CreateNoWindow = $true
    $asStart.RedirectStandardOutput = $true
    $asStart.RedirectStandardError = $true
    $asProc = [Diagnostics.Process]::Start($asStart)
    $asErrTask = $asProc.StandardError.ReadToEndAsync()
    $asHelp = $asProc.StandardOutput.ReadToEnd()
    $asErr = $asErrTask.GetAwaiter().GetResult()
    $asProc.WaitForExit()
    if ($asProc.ExitCode -ne 0 -or $asHelp -notmatch 'scan' -or $asHelp -notmatch 'sync') {
        throw "Asset Sync CLI offline check failed: $asErr"
    }
    $asProc.Dispose()
    $assetSyncVerified = 'verified'
}

Write-Output "PASS: $($manifest.files.Count) file hashes, 7 licenses, 5 runtime libraries, offline startup, and Asset Sync ($assetSyncVerified). No device connection was made."
