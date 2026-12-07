param(
    [string]$Toolchain = 'C:/msys64/ucrt64',
    [switch]$Tests
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
& (Join-Path $root 'native/build.ps1') -Toolchain $Toolchain -Tests:$Tests -OutputPath (Join-Path $root 'outputs/ComfyWorkflowDiff.exe')
