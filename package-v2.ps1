param(
    [string]$Version = 'v2.5.0',
    [string]$Destination,
    [switch]$SkipBuild,
    [switch]$SkipAssetSync
)
$ErrorActionPreference = 'Stop'
if (-not $SkipBuild) {
    $buildArgs = @{}
    if ($SkipAssetSync) { $buildArgs['SkipAssetSync'] = $true }
    & (Join-Path $PSScriptRoot 'build-release.ps1') @buildArgs
    if ($LASTEXITCODE -ne 0) { throw 'Release build failed.' }
}
if (-not $Destination) { $Destination = Join-Path $PSScriptRoot 'dist' }
if (-not [IO.Path]::IsPathRooted($Destination)) { $Destination = Join-Path (Get-Location).Path $Destination }
$Destination = [IO.Path]::GetFullPath($Destination)
$release = Join-Path $PSScriptRoot 'build/Release'
$required = @('UnleashedDumperV2.exe', 'rules.json', 'capstone.dll', 'vmm.dll', 'leechcore.dll', 'FTD3XX.dll', 'vcruntime140.dll')
foreach ($name in $required) {
    if (-not (Test-Path -LiteralPath (Join-Path $release $name) -PathType Leaf)) { throw "Missing runtime file: $name" }
}
if ((Get-FileHash (Join-Path $release 'rules.json')).Hash -ne (Get-FileHash (Join-Path $PSScriptRoot 'data/rules.json')).Hash) {
    throw 'Release rules are stale. Build before packaging.'
}
$assetSyncDir = Join-Path $release 'tools\asset-sync'
if (-not $SkipAssetSync) {
    foreach ($assetFile in @('UnleashedAssetSync.exe', 'Overwatch.keyring')) {
        if (-not (Test-Path -LiteralPath (Join-Path $assetSyncDir $assetFile) -PathType Leaf)) {
            throw "Missing Asset Sync runtime file: tools/asset-sync/$assetFile (build without -SkipAssetSync or pass -SkipAssetSync explicitly)."
        }
    }
}
$readme = Join-Path $PSScriptRoot 'packaging/PORTABLE_README.zh-en.txt'
if (-not (Test-Path -LiteralPath $readme -PathType Leaf)) {
    throw "Missing portable README template: $readme"
}
$stamp = [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss-fff')
$tag = if ([string]::IsNullOrWhiteSpace($Version)) { $stamp } else { $Version.Trim() }
if ($tag -match '[\\/:*?"<>|\s]') { throw "Invalid version tag: $tag" }
$package = Join-Path $Destination "Unleashed-Dumper-$tag-windows-x64"
$archive = "$package.zip"
if ((Test-Path -LiteralPath $package) -or (Test-Path -LiteralPath $archive)) { throw "Package destination already exists: $package" }
New-Item -ItemType Directory -Path $package -Force | Out-Null
foreach ($name in $required) { Copy-Item -LiteralPath (Join-Path $release $name) -Destination $package }
foreach ($name in @('assets','licenses')) { Copy-Item -LiteralPath (Join-Path $release $name) -Destination $package -Recurse }
if (-not $SkipAssetSync) {
    New-Item -ItemType Directory -Path (Join-Path $package 'tools') -Force | Out-Null
    Copy-Item -LiteralPath $assetSyncDir -Destination (Join-Path $package 'tools\asset-sync') -Recurse
}
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'verify-package.ps1') -Destination $package
Copy-Item -LiteralPath $readme -Destination (Join-Path $package 'README.txt')
$files = @(Get-ChildItem -LiteralPath $package -File -Recurse | Sort-Object FullName | ForEach-Object {
    [ordered]@{path=$_.FullName.Substring($package.Length+1).Replace('\','/'); bytes=$_.Length; sha256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()}
})
[ordered]@{schema='unleashed-dumper-portable/1'; version=$tag; built_utc=[DateTime]::UtcNow.ToString('o'); files=$files} |
    ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $package 'manifest.json') -Encoding UTF8
& (Join-Path $package 'verify-package.ps1')
if (-not $?) { throw 'Portable package check failed.' }
Compress-Archive -LiteralPath $package -DestinationPath $archive -CompressionLevel Optimal
$hash = (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant()
Set-Content -LiteralPath "$archive.sha256" -Value "$hash  $([IO.Path]::GetFileName($archive))" -Encoding ASCII
Write-Output $archive
Write-Output "SHA256 $hash"
