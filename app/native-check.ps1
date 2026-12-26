param([string]$LiveTag)
$ErrorActionPreference = 'Stop'
$build = Join-Path $PSScriptRoot 'build-qt'
$cache = Get-Content -LiteralPath (Join-Path $build 'CMakeCache.txt') -Encoding UTF8
$qtConfig = ($cache | Select-String '^Qt6_DIR:[^=]+=(.*)$').Matches.Groups[1].Value
$compiler = ($cache | Select-String '^CMAKE_CXX_COMPILER:[^=]+=(.*)$').Matches.Groups[1].Value
$qtBin = (Resolve-Path -LiteralPath "$qtConfig/../../../bin").Path
$previousPath = $env:PATH
function Invoke-NativeCheck([string]$Program, [string[]]$Cases) {
    $file = Join-Path $build "tests/$Program.exe"
    $log = Join-Path $build ("native-" + ($Program -split '/')[-1] + '-' + $Cases[0] + '.txt')
    & $file -platform windows @Cases -o "$log,txt" -o -,txt
    if ($LASTEXITCODE -ne 0 -or (Select-String -LiteralPath $log -Pattern '^(FAIL!|SKIP\s+:)')) {
        throw "Native check did not pass. See $log"
    }
}
try {
    $env:PATH = "$qtBin;$(Split-Path $compiler);$previousPath"
    if ($LiveTag) {
        if ($LiveTag -notmatch '^v\d+\.\d+\.\d+$') { throw 'Invalid release tag' }
        foreach ($current in @('1.2.0', $LiveTag.Substring(1))) {
            & "$build/tests/release-info-test/ReleaseInfoTest.exe" -platform offscreen --live-check --current-version $current --expect-tag $LiveTag
            if ($LASTEXITCODE -ne 0) { throw "Live check failed for $current" }
        }
        return
    }
    Invoke-NativeCheck 'configurable-tools-test/ConfigurableToolsTest' @('multiChoiceRequiresExplicitValidTargets', 'multiChoiceDefaultsAndSnapshotRefresh')
    Invoke-NativeCheck 'automation-contract-test/AutomationContractTest' @('controlDuringBackgroundDoesNotReplaceRun')
    Invoke-NativeCheck 'heading-text-test/HeadingTextTest' @('nativeCaptionRepaint', 'themedTaskNotifications', 'notificationOpensItsOwnTool')
    Invoke-NativeCheck 'home-page-test/HomePageTest' @('optionalFirstRun', 'backupAndRestoreDialogs')
    Invoke-NativeCheck 'record-pages-test/RecordPagesTest' @('namedPagesAndUndo', 'pageNameNavigation',
        'compactLayoutAndKeyboard', 'failedPageWriteRollsBackWholeRecord')
    Invoke-NativeCheck 'markdown-transfer-test/MarkdownTransferTest' @('pageMenuWorksOnOneDraftOnly')
    # CTest already covers decoder limits, frame order and cancellation.
    Invoke-NativeCheck 'startup-splash-test/StartupSplashTest' @('builtInIntro', 'longTextFitsAnimatedAndStaticFinalBounds',
        'mediaRespectsMotionSkipAndReminder', 'installedAnimationKeepsColdStartAndReplaySeparate',
        'coordinatorConsumesFirstFrameSkip',
        'coldStartKeepsTheHomeFrame', 'hiddenDuringStartupConfirmsHomeOnlyOnRestore',
        'emptyRepositoryUsesWelcomeAndTrayRestoreNeverReplays')
} finally {
    $env:PATH = $previousPath
}
