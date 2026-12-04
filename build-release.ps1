param(
    [switch]$SkipAssetSync
)
$ErrorActionPreference = 'Stop'
$dumperCmake = Join-Path $env:ProgramFiles 'Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
if (-not (Test-Path -LiteralPath $dumperCmake)) {
    $dumperCmake = (Get-Command cmake -ErrorAction Stop).Source
}
& $dumperCmake -S $PSScriptRoot -B (Join-Path $PSScriptRoot 'build') -G 'Visual Studio 18 2026' -A x64
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $dumperCmake --build (Join-Path $PSScriptRoot 'build') --config Release --parallel 6
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

if (-not $SkipAssetSync) {
    $assetProj = Join-Path $PSScriptRoot 'asset_sync\UnleashedAssetSync.csproj'
    if (Test-Path -LiteralPath $assetProj) {
        $dotnet = Join-Path $env:ProgramFiles 'dotnet\dotnet.exe'
        if (-not (Test-Path -LiteralPath $dotnet)) {
            $dotnet = (Get-Command dotnet -ErrorAction Stop).Source
        }
        $assetOut = Join-Path $PSScriptRoot 'build\Release\tools\asset-sync'
        & $dotnet publish $assetProj -c Release -r win-x64 --self-contained true -o $assetOut
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    }
}
exit 0
