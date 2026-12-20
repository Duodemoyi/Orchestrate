param(
    [string]$BuildDir = (Join-Path $PSScriptRoot 'build-qt'),
    [ValidateSet('regular', 'stress', 'all')]
    [string]$Mode = 'regular',
    [string]$Filter,
    [ValidateRange(1, 64)]
    [int]$Parallel = 3
)

$ErrorActionPreference = 'Stop'
$BuildDir = (Resolve-Path -LiteralPath $BuildDir).Path
$cache = Get-Content -LiteralPath (Join-Path $BuildDir 'CMakeCache.txt') -Encoding UTF8
function Read-BuildSetting([string]$Name) {
    $entry = $cache | Where-Object { $_.StartsWith("$($Name):") } | Select-Object -First 1
    if (!$entry) { throw "Missing $Name in CMakeCache.txt. Configure the build first." }
    return ($entry -split '=', 2)[1]
}

$sourceDir = (Resolve-Path -LiteralPath (Read-BuildSetting 'CMAKE_HOME_DIRECTORY')).Path
if ($sourceDir -ne $PSScriptRoot) { throw "Build directory belongs to a different source tree: $sourceDir" }
if ((Read-BuildSetting 'BUILD_TESTING') -notin @('ON', 'TRUE', 'YES', '1')) {
    throw 'Configure with -DBUILD_TESTING=ON before running checks.'
}
$cmake = Read-BuildSetting 'CMAKE_COMMAND'
$ctest = Read-BuildSetting 'CMAKE_CTEST_COMMAND'
& $cmake --build $BuildDir --parallel $Parallel
if ($LASTEXITCODE -ne 0) { throw "Build failed ($LASTEXITCODE)." }

$suites = @('--test-dir', $BuildDir, '--output-on-failure', '--no-tests=error',
            '--parallel', [Math]::Min($Parallel, 3))
if ($Filter) { $suites += @('-R', $Filter) }
if ($Mode -eq 'stress') { $suites += @('-L', '^stress$') }
$prefix = if ($Filter) { 'focused' } else { 'ctest' }
$log = Join-Path $BuildDir "$prefix-$Mode.log"
$previous = $env:ORCHESTRATE_TEST_STRESS
try {
    # Extended loops include the regular assertions, so all needs just one pass.
    $env:ORCHESTRATE_TEST_STRESS = if ($Mode -eq 'regular') { '0' } else { '1' }
    Write-Host "Running $Mode checks. Log: $log"
    & $ctest @suites --output-log $log
    if ($LASTEXITCODE -ne 0) { throw "CTest $Mode failed ($LASTEXITCODE). See $log" }
} finally {
    $env:ORCHESTRATE_TEST_STRESS = $previous
}
