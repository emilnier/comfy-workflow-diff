param(
    [string]$Toolchain = 'C:/msys64/ucrt64',
    [string]$OutputPath,
    [switch]$Tests
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$work = Join-Path $repo 'work/native-build'
[void][IO.Directory]::CreateDirectory($work)
if (-not $OutputPath) { $OutputPath = Join-Path $work 'ComfyWorkflowDiff.exe' }
$OutputPath = [IO.Path]::GetFullPath($OutputPath)
[void][IO.Directory]::CreateDirectory((Split-Path -Parent $OutputPath))
$cxx = Join-Path $Toolchain 'bin/g++.exe'
$windres = Join-Path $Toolchain 'bin/windres.exe'
$zlib = Join-Path $Toolchain 'lib/libz.a'
foreach ($required in @($cxx, $windres, $zlib)) {
    if (-not (Test-Path -LiteralPath $required)) { throw "Required UCRT64 tool or library missing: $required" }
}
$env:Path = (Join-Path $Toolchain 'bin') + ';' + $env:Path
$flags = @('-std=c++20', '-O2', '-Wall', '-Wextra', '-Wpedantic', '-finput-charset=UTF-8',
           '-DUNICODE', '-D_UNICODE', '-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN')
$objects = @{}
foreach ($source in Get-ChildItem -LiteralPath $PSScriptRoot -Filter '*.cpp') {
    $object = Join-Path $work ($source.BaseName + '.o')
    & $cxx @flags '-c' $source.FullName '-o' $object
    if ($LASTEXITCODE -ne 0) { throw "Compilation failed: $($source.Name)" }
    $objects[$source.BaseName] = $object
}
$resource = Join-Path $work 'app.res.o'
Push-Location -LiteralPath $PSScriptRoot
try {
    & $windres '-F' 'pe-x86-64' 'app.rc' '-o' $resource
    if ($LASTEXITCODE -ne 0) { throw 'Resource compilation failed' }
} finally { Pop-Location }
& $cxx '-static' '-municode' '-mwindows' @($objects.Values) $resource $zlib '-ld2d1' '-ldwrite' '-lcomdlg32' '-lshell32' '-ldwmapi' '-lole32' '-luuid' '-o' $OutputPath
if ($LASTEXITCODE -ne 0) { throw 'Link failed' }
if ($Tests) {
    $testBinary = Join-Path $work 'core-tests.exe'
    $coreObjects = @($objects.GetEnumerator() | Where-Object Key -In @('json','workflow','metadata','compare') | ForEach-Object Value)
    & $cxx @flags '-static' '-municode' (Join-Path $PSScriptRoot 'tests/core_tests.cpp') @coreObjects $zlib '-o' $testBinary
    if ($LASTEXITCODE -ne 0) { throw 'Test compilation failed' }
    & $testBinary
    if ($LASTEXITCODE -ne 0) { throw 'Native core tests failed' }
    $reportTest = Join-Path $work 'report-file-tests.exe'
    & $cxx @flags '-static' '-municode' (Join-Path $PSScriptRoot 'tests/report_file_tests.cpp') $objects.report_file '-lshell32' '-lole32' '-luuid' '-o' $reportTest
    if ($LASTEXITCODE -ne 0) { throw 'Report test compilation failed' }
    & $reportTest $work
    if ($LASTEXITCODE -ne 0) { throw 'Report file tests failed' }
}
Get-FileHash -Algorithm SHA256 -LiteralPath $OutputPath
