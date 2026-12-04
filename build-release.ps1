param(
    [switch]$SkipAssetSync,
    [switch]$BuildTests,
    [string]$Generator
)
$ErrorActionPreference = 'Stop'

function Resolve-Cmake {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $vswhere) {
        $installPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null
        if ($installPath) {
            $bundled = Join-Path $installPath 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
            if (Test-Path -LiteralPath $bundled) { return $bundled }
        }
    }
    $vs18 = Join-Path $env:ProgramFiles 'Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
    if (Test-Path -LiteralPath $vs18) { return $vs18 }
    return (Get-Command cmake -ErrorAction Stop).Source
}

function Resolve-Generator {
    param([string]$Requested)
    if ($Requested) { return $Requested }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $vswhere) {
        $ver = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationVersion 2>$null
        if ($ver -match '^18\.') { return 'Visual Studio 18 2026' }
        if ($ver -match '^17\.') { return 'Visual Studio 17 2022' }
    }
    if (Test-Path -LiteralPath (Join-Path $env:ProgramFiles 'Microsoft Visual Studio\18')) { return 'Visual Studio 18 2026' }
    return 'Visual Studio 17 2022'
}

$dumperCmake = Resolve-Cmake
$cmakeGen = Resolve-Generator -Requested $Generator
$buildDir = Join-Path $PSScriptRoot 'build'

& $dumperCmake -S $PSScriptRoot -B $buildDir -G $cmakeGen -A x64
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $dumperCmake --build $buildDir --config Release --parallel 6
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

if ($BuildTests) {
    $testBuildDir = Join-Path $PSScriptRoot 'build-tests'
    & $dumperCmake -S $PSScriptRoot -B $testBuildDir -G $cmakeGen -A x64 -DDUMPER_BUILD_GUI=OFF -DDUMPER_BUILD_TESTS=ON
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    & $dumperCmake --build $testBuildDir --config Release --parallel 6
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

if (-not $SkipAssetSync) {
    $assetProj = Join-Path $PSScriptRoot 'asset_sync\UnleashedAssetSync.csproj'
    if (Test-Path -LiteralPath $assetProj) {
        $dotnet = Join-Path $env:ProgramFiles 'dotnet\dotnet.exe'
        if (-not (Test-Path -LiteralPath $dotnet)) {
            $dotnet = (Get-Command dotnet -ErrorAction Stop).Source
        }
        $assetOut = Join-Path $PSScriptRoot 'build\Release\tools\asset-sync'
        if (Test-Path -LiteralPath $assetOut) {
            Remove-Item -LiteralPath $assetOut -Recurse -Force
        }
        & $dotnet publish $assetProj -c Release -r win-x64 --self-contained true -o $assetOut
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    }
}
exit 0
