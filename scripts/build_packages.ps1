#Requires -Version 5.1
<#
.SYNOPSIS
    Compile the Eta sources of every non-stdlib package (.etac).

.DESCRIPTION
    Runs `eta build --manifest-path` for every package manifest under
    packages/ outside packages/stdlib, with the repository's stdlib on the
    module path.

    The native sidecar packages (LightGBM, DuckDB, HTTP) are not built here:
    the main CMake build builds them, with their tests, and records each
    library's SHA-256 in its eta.toml.

.PARAMETER EtaExecutable
    The eta CLI to compile with. Defaults to the release build's,
    build-release\eta\cli\eta.exe (or its Release\ subfolder for a
    multi-config generator).

.EXAMPLE
    .\scripts\build_packages.ps1
    .\scripts\build_packages.ps1 -EtaExecutable build\eta\cli\Release\eta.exe
#>
[CmdletBinding()]
param(
    [Parameter()]
    [string]$EtaExecutable
)

$ErrorActionPreference = "Stop"

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Definition
$ProjectRoot = (Resolve-Path (Join-Path $ScriptDir "..")).Path

if (-not $EtaExecutable) {
    foreach ($candidate in @("build-release\eta\cli\eta.exe", "build-release\eta\cli\Release\eta.exe")) {
        $path = Join-Path $ProjectRoot $candidate
        if (Test-Path -LiteralPath $path) { $EtaExecutable = $path; break }
    }
    if (-not $EtaExecutable) {
        throw "eta executable not found under build-release\eta\cli; build first or pass -EtaExecutable"
    }
}
$EtaExecutable = [System.IO.Path]::GetFullPath($EtaExecutable)
if (-not (Test-Path -LiteralPath $EtaExecutable)) {
    throw "eta executable not found: $EtaExecutable"
}

Write-Host "> Building Eta package artifacts (.etac) for non-stdlib packages"
$PackageManifests = Get-ChildItem -Path (Join-Path $ProjectRoot "packages") -Recurse -File -Filter "eta.toml" |
    Where-Object { $_.FullName -notmatch '[\\/]+packages[\\/]+stdlib[\\/]' } |
    Sort-Object FullName

$StdlibModulePath = Join-Path $ProjectRoot "stdlib"
$PreviousModulePath = $env:ETA_MODULE_PATH
Write-Host "  using ETA_MODULE_PATH=$StdlibModulePath"
$env:ETA_MODULE_PATH = $StdlibModulePath

try {
    foreach ($manifest in $PackageManifests) {
        Write-Host "  - $($manifest.FullName)"
        & $EtaExecutable build --manifest-path $manifest.FullName
        if ($LASTEXITCODE -ne 0) {
            throw "eta build failed for manifest: $($manifest.FullName)"
        }
    }
}
finally {
    if ($null -eq $PreviousModulePath) {
        Remove-Item Env:ETA_MODULE_PATH -ErrorAction SilentlyContinue
    } else {
        $env:ETA_MODULE_PATH = $PreviousModulePath
    }
}

Write-Host ""
Write-Host "[OK] Package build complete." -ForegroundColor Green
