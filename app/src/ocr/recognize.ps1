# Windows PowerShell provides the .NET projection of Windows.Media.Ocr.
# stdin contains two little-endian Int32 dimensions followed by packed BGRA pixels.
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false)
try {
    Add-Type -AssemblyName System.Runtime.WindowsRuntime
    $ocr = [Windows.Media.Ocr.OcrEngine, Windows.Foundation, ContentType=WindowsRuntime]
    $bitmapType = [Windows.Graphics.Imaging.SoftwareBitmap, Windows.Foundation, ContentType=WindowsRuntime]
    $format = [Windows.Graphics.Imaging.BitmapPixelFormat, Windows.Foundation, ContentType=WindowsRuntime]::Bgra8
    $languages = $ocr::AvailableRecognizerLanguages
    $language = $languages | Where-Object LanguageTag -like 'zh-Hans*' | Select-Object -First 1
    if (!$language) {
        $language = $languages | Where-Object LanguageTag -like 'zh*' | Select-Object -First 1
    }
    if (!$language) {
        $language = $languages | Where-Object LanguageTag -like 'en*' | Select-Object -First 1
    }
    $engine = if ($language) { $ocr::TryCreateFromLanguage($language) } else { $ocr::TryCreateFromUserProfileLanguages() }
    if (!$engine) { exit 2 }

    $reader = [IO.BinaryReader]::new([Console]::OpenStandardInput())
    $width = $reader.ReadInt32()
    $height = $reader.ReadInt32()
    if ($width -le 0 -or $height -le 0 -or [Math]::Max($width, $height) -gt $ocr::MaxImageDimension) { exit 3 }
    $pixels = $reader.ReadBytes($width * $height * 4)
    if ($pixels.Length -ne $width * $height * 4) { throw 'Incomplete screenshot' }
    $buffer = [System.Runtime.InteropServices.WindowsRuntime.WindowsRuntimeBufferExtensions]::AsBuffer($pixels)
    $bitmap = $bitmapType::CreateCopyFromBuffer($buffer, $format, $width, $height)
    $operation = $engine.RecognizeAsync($bitmap)
    $asTask = [System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object {
        $_.Name -eq 'AsTask' -and $_.IsGenericMethod -and $_.GetParameters().Count -eq 1 -and
        $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1'
    } | Select-Object -First 1
    $resultType = [Windows.Media.Ocr.OcrResult, Windows.Foundation, ContentType=WindowsRuntime]
    $task = $asTask.MakeGenericMethod($resultType).Invoke($null, @($operation))
    $result = $task.GetAwaiter().GetResult()
    $cjk = '[\p{IsCJKUnifiedIdeographs}\p{IsCJKUnifiedIdeographsExtensionA}\p{IsCJKCompatibilityIdeographs}]'
    $cjkPunct = '[\p{IsCJKSymbolsandPunctuation}\uFF01-\uFF0F\uFF1A-\uFF20\uFF3B-\uFF40\uFF5B-\uFF65]'
    $smartPunct = '[\u2014\u2018\u2019\u201C\u201D\u2026]'
    $spacePattern = "(?<=$cjk) +(?=$cjk)|(?<=$cjkPunct) +| +(?=$cjkPunct)|(?<=$cjk) +(?=$smartPunct)|(?<=$smartPunct) +(?=$cjk)|(?<=$cjk) +(?=\d)|(?<=\d) +(?=$cjk)|(?<=$cjk) +(?=[:;,!?%)\]}])|(?<=[(\[{]) +(?=$cjk)"
    $lines = foreach ($line in $result.Lines) {
        # Windows inserts word separators between Han characters, CJK punctuation and adjacent numbers.
        $line.Text -replace $spacePattern, ''
    }
    [Console]::Write(($lines -join [Environment]::NewLine))
} catch {
    [Console]::Error.WriteLine($_.Exception.Message)
    exit 1
} finally {
    if ($bitmap) { $bitmap.Dispose() }
    if ($reader) { $reader.Dispose() }
}
