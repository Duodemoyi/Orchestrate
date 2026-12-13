param(
    [string]$QtRoot = $env:QTDIR,
    [string]$MinGWRoot = $env:MINGW_ROOT,
    [string]$Python = 'python',
    [ValidateSet('regular','all')][string]$Mode = 'all'
)
$ErrorActionPreference = 'Stop'
$originalPath = $env:PATH
Push-Location (Join-Path $PSScriptRoot '..')
try {
    if (!$QtRoot -or !$MinGWRoot) { throw 'Set QTDIR and MINGW_ROOT to the Qt and MinGW installation directories.' }
    $env:PATH = "$QtRoot/bin;$MinGWRoot/bin;$originalPath"
    $interpreter = (Get-Command $Python -CommandType Application | Select-Object -First 1).Source
    & $interpreter -B app/release.py check
    if ($LASTEXITCODE) { throw 'Release metadata check failed' }
    & cmake -S app -B app/build-qt -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON -DORCHESTRATE_DEV_BUILD=ON `
        "-DCMAKE_PREFIX_PATH=$QtRoot" "-DCMAKE_CXX_COMPILER=$MinGWRoot/bin/g++.exe" "-DPython3_EXECUTABLE=$interpreter"
    if ($LASTEXITCODE) { throw 'CMake configuration failed' }
    & ./app/check.ps1 -Mode $Mode
} finally {
    $env:PATH = $originalPath
    Pop-Location
}
