#Requires -Version 5.1
<#
.SYNOPSIS
    Build an Eta release bundle on Windows.

.DESCRIPTION
    Configures, builds (everything: there are no optional parts), runs
    every test (ctest), and installs Eta binaries + stdlib (with its
    sidecars) + VS Code extension into a single self-contained
    directory, then zips it. A failing test stops the release.

    The bundle directory is named  eta-<version>-<platform>  so that
    different releases can live side-by-side.

    Boost is required. Supply -VcpkgRoot (or set the VCPKG_ROOT
    environment variable) to let CMake find Boost via vcpkg.

.PARAMETER InstallDir
    Optional. Directory to install the release bundle into.
    Defaults to  dist\eta-<version>-win-<arch>  under the project root.

.PARAMETER Version
    Optional. Version tag to embed in the bundle name (e.g. "v0.3.0").
    Auto-detected from  git describe --tags --abbrev=0  when omitted,
    falling back to the version in CMakeLists.txt.

.PARAMETER VcpkgRoot
    Optional. Path to the vcpkg root (the directory containing
    bootstrap-vcpkg.bat).  Falls back to the VCPKG_ROOT environment
    variable when omitted.  When set, passes
    -DCMAKE_TOOLCHAIN_FILE=<VcpkgRoot>\scripts\buildsystems\vcpkg.cmake
    to CMake so Boost is located automatically.

.PARAMETER TorchBackend
    Optional. libtorch backend: cpu (default), cu126, cu128 or cu130.

.EXAMPLE
    .\scripts\build-release.cmd
    .\scripts\build-release.cmd -Version v0.3.0
    .\scripts\build-release.cmd -VcpkgRoot C:\src\vcpkg
    .\scripts\build-release.cmd "C:\eta-release" -VcpkgRoot C:\src\vcpkg
    .\scripts\build-release.cmd -TorchBackend cu126
#>
[CmdletBinding()]
param(
    [Parameter(Position = 0)]
    [string]$InstallDir,

    [Parameter()]
    [string]$Version,

    [Parameter()]
    [string]$VcpkgRoot,

    [Parameter()]
    [ValidateSet("cpu", "cu126", "cu128", "cu130")]
    [string]$TorchBackend = "cpu"
)

$ErrorActionPreference = "Stop"

$ScriptDir   = Split-Path -Parent $MyInvocation.MyCommand.Definition
$ProjectRoot = (Resolve-Path "$ScriptDir\..").Path
$BuildDir    = Join-Path $ProjectRoot "build-release"

function Get-VswherePath {
    if (-not ${env:ProgramFiles(x86)}) { return $null }
    $candidate = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $candidate) { return $candidate }
    return $null
}

function Get-DefaultVsGenerator {
    $vswhere = Get-VswherePath
    if (-not $vswhere) { return $null }

    try {
        $versionRaw = (& $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationVersion 2>$null | Select-Object -First 1)
        if (-not $versionRaw) { return $null }
        $major = [int]($versionRaw -split '\.')[0]

        # Pick a generator that matches both the installed VS major and this CMake.
        $cmakeHelp = (& cmake --help 2>$null) -join "`n"
        if (-not $cmakeHelp) { return $null }

        $preferred = switch ($major) {
            18 { "Visual Studio 18 2026" }
            17 { "Visual Studio 17 2022" }
            16 { "Visual Studio 16 2019" }
            default { $null }
        }

        if ($preferred -and ($cmakeHelp -match [Regex]::Escape($preferred))) {
            return $preferred
        }

        if ($preferred -and -not ($cmakeHelp -match [Regex]::Escape($preferred))) {
            Write-Host "  [WARN] Installed Visual Studio maps to '$preferred', but this CMake does not advertise that generator; falling back." -ForegroundColor Yellow
        }

        # VS 2026+ installs can still build through NMake in a dev shell.
        if ($cmakeHelp -match [Regex]::Escape("NMake Makefiles")) {
            return "NMake Makefiles"
        }

        return $null
    } catch {
        return $null
    }
}

function Import-VsDevEnvironmentIfNeeded {
    if (Get-Command cl -ErrorAction SilentlyContinue) { return }

    $vswhere = Get-VswherePath
    if (-not $vswhere) {
        throw "MSVC compiler not found on PATH and vswhere.exe is missing. Install Visual Studio C++ Build Tools or run from a Developer Command Prompt."
    }

    $installPath = (& $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null | Select-Object -First 1)
    if (-not $installPath) {
        throw "MSVC compiler not found on PATH and no Visual Studio C++ toolset installation was detected."
    }

    $vsDevCmd = Join-Path $installPath "Common7\Tools\VsDevCmd.bat"
    if (-not (Test-Path $vsDevCmd)) {
        throw "MSVC compiler not found on PATH and VsDevCmd.bat was not found at: $vsDevCmd"
    }

    $envDump = & cmd.exe /d /s /c "`"$vsDevCmd`" -no_logo -arch=x64 -host_arch=x64 && set"
    foreach ($line in $envDump) {
        if ($line -match '^(.*?)=(.*)$') {
            Set-Item -Path "Env:$($Matches[1])" -Value $Matches[2]
        }
    }

    if (-not (Get-Command cl -ErrorAction SilentlyContinue)) {
        throw "Failed to import Visual Studio developer environment from: $vsDevCmd"
    }

    Write-Host "  Loaded Visual Studio developer environment (x64)."
}

function Reset-BuildDirOnGeneratorMismatch {
    param(
        [Parameter(Mandatory = $true)]
        [string]$BuildDir,
        [Parameter(Mandatory = $true)]
        [string]$SelectedGenerator
    )

    if (-not (Test-Path $BuildDir)) { return }

    $cachePath = Join-Path $BuildDir "CMakeCache.txt"
    if (-not (Test-Path $cachePath)) { return }

    $cachedLine = Get-Content $cachePath | Where-Object { $_ -like "CMAKE_GENERATOR:INTERNAL=*" } | Select-Object -First 1
    if (-not $cachedLine) { return }

    $cachedGenerator = ($cachedLine -split "=", 2)[1]
    if ($cachedGenerator -and ($cachedGenerator -ne $SelectedGenerator)) {
        Write-Host "  Existing build cache uses generator '$cachedGenerator'; resetting build directory for '$SelectedGenerator'." -ForegroundColor Yellow
        Remove-Item -LiteralPath $BuildDir -Recurse -Force
    }
}

function Test-IsVisualStudioGenerator {
    param([string]$Generator)
    return ($Generator -like "Visual Studio *")
}

function Test-IsMultiConfigGenerator {
    param([string]$Generator)
    if (-not $Generator) { return $false }
    return (Test-IsVisualStudioGenerator -Generator $Generator) -or ($Generator -eq "Ninja Multi-Config") -or ($Generator -eq "Xcode")
}

Import-VsDevEnvironmentIfNeeded

if (-not $env:VCPKG_DEFAULT_TRIPLET) {
    $env:VCPKG_DEFAULT_TRIPLET = "x64-windows"
}
if (-not $env:VCPKG_TARGET_TRIPLET) {
    $env:VCPKG_TARGET_TRIPLET = "x64-windows"
}

$GeneratorArg = @()
$SelectedGenerator = $null
if ($env:CMAKE_GENERATOR) {
    $SelectedGenerator = $env:CMAKE_GENERATOR
    $GeneratorArg += @("-G", $env:CMAKE_GENERATOR)
    if ((Test-IsVisualStudioGenerator -Generator $env:CMAKE_GENERATOR) -and $env:CMAKE_GENERATOR_PLATFORM) {
        $GeneratorArg += @("-A", $env:CMAKE_GENERATOR_PLATFORM)
    }
    if ((Test-IsVisualStudioGenerator -Generator $env:CMAKE_GENERATOR) -and $env:CMAKE_GENERATOR_TOOLSET) {
        $GeneratorArg += @("-T", $env:CMAKE_GENERATOR_TOOLSET)
    }
} else {
    $DefaultGenerator = Get-DefaultVsGenerator
    if ($DefaultGenerator) {
        $SelectedGenerator = $DefaultGenerator
        $GeneratorArg += @("-G", $DefaultGenerator)
        if (Test-IsVisualStudioGenerator -Generator $DefaultGenerator) {
            $GeneratorArg += @("-A", "x64", "-T", "host=x64")
            Write-Host "  Using default CMake generator: $DefaultGenerator (x64)"
        } else {
            Write-Host "  Using default CMake generator: $DefaultGenerator"
        }
    } else {
        Write-Host "  [WARN] Unable to detect a Visual Studio generator; CMake default generator will be used." -ForegroundColor Yellow
    }
}

if ($SelectedGenerator) {
    Reset-BuildDirOnGeneratorMismatch -BuildDir $BuildDir -SelectedGenerator $SelectedGenerator
}

function Copy-VsRuntimeDllsToBin {
    param(
        [Parameter(Mandatory = $true)]
        [string]$BuildDir,
        [Parameter(Mandatory = $true)]
        [string]$BinDir
    )

    $CachePath = Join-Path $BuildDir "CMakeCache.txt"
    if (-not (Test-Path $CachePath)) {
        Write-Host "  [WARN] CMakeCache.txt not found; skipping MSVC runtime DLL copy." -ForegroundColor Yellow
        return
    }

    $CompilerLine = Get-Content $CachePath | Where-Object { $_ -like "CMAKE_CXX_COMPILER:FILEPATH=*" } | Select-Object -First 1
    if (-not $CompilerLine) {
        Write-Host "  [WARN] CMAKE_CXX_COMPILER not found in cache; skipping MSVC runtime DLL copy." -ForegroundColor Yellow
        return
    }

    $CompilerPath = ($CompilerLine -split "=", 2)[1]
    $CompilerPath = [System.IO.Path]::GetFullPath(($CompilerPath -replace '/', '\'))
    if ($CompilerPath -notmatch "^(?<vcroot>.+\\VC)\\Tools\\MSVC\\(?<ver>[^\\]+)\\bin\\") {
        Write-Host "  [WARN] Could not derive VC redist path from compiler '$CompilerPath'; skipping runtime DLL copy." -ForegroundColor Yellow
        return
    }

    $VcRoot = $Matches["vcroot"]
    $MsvcVer = $Matches["ver"]
    $RedistBase = Join-Path $VcRoot "Redist\MSVC"
    if (-not (Test-Path $RedistBase)) {
        Write-Host "  [WARN] VC redist base not found at '$RedistBase'; skipping runtime DLL copy." -ForegroundColor Yellow
        return
    }

    $CandidateRoots = New-Object System.Collections.Generic.List[string]
    $CandidateRoots.Add((Join-Path $RedistBase $MsvcVer))
    Get-ChildItem -Path $RedistBase -Directory -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -match '^\d+\.\d+\.\d+$' -and $_.Name -ne $MsvcVer } |
        Sort-Object Name -Descending |
        ForEach-Object { $CandidateRoots.Add($_.FullName) }

    foreach ($Root in $CandidateRoots) {
        $X64Dir = Join-Path $Root "x64"
        if (-not (Test-Path $X64Dir)) { continue }

        $CrtDir = Get-ChildItem -Path $X64Dir -Directory -Filter "Microsoft.VC*.CRT" -ErrorAction SilentlyContinue |
            Select-Object -First 1
        if (-not $CrtDir) { continue }

        $Dlls = Get-ChildItem -Path $CrtDir.FullName -File -Filter "*.dll" -ErrorAction SilentlyContinue
        if (-not $Dlls) { continue }

        foreach ($Dll in $Dlls) {
            Copy-Item -Force $Dll.FullName (Join-Path $BinDir $Dll.Name)
        }
        Write-Host "  Copied $($Dlls.Count) MSVC runtime DLL(s) from '$($CrtDir.FullName)'"

        # The OpenMP runtime. Nothing in Eta needs it, but the LightGBM
        # package's sidecar does, and finds it beside etai.exe.
        $OpenMpDll = Get-ChildItem -Path $X64Dir -Directory -Filter "Microsoft.VC*.OpenMP" -ErrorAction SilentlyContinue |
            ForEach-Object { Join-Path $_.FullName "vcomp140.dll" } |
            Where-Object { Test-Path $_ } |
            Select-Object -First 1
        if ($OpenMpDll) {
            Copy-Item -Force $OpenMpDll (Join-Path $BinDir "vcomp140.dll")
            Write-Host "  Copied vcomp140.dll from '$(Split-Path $OpenMpDll)'"
        } else {
            Write-Host "  [WARN] vcomp140.dll not found under '$X64Dir'." -ForegroundColor Yellow
        }
        return
    }

    Write-Host "  [WARN] No Microsoft.VC*.CRT runtime directory found under '$RedistBase'; skipping runtime DLL copy." -ForegroundColor Yellow
}

# ── Detect platform ──────────────────────────────────────────────────
$Arch = if ([Environment]::Is64BitOperatingSystem) { "x64" } else { "x86" }
$PlatformTag = "win-$Arch"

# ── Resolve version tag ──────────────────────────────────────────────
if (-not $Version) {
    # Try git tag first
    $GitExe = Get-Command git -ErrorAction SilentlyContinue
    if ($GitExe) {
        try {
            $Version = & git -C $ProjectRoot describe --tags --abbrev=0 2>$null
        } catch {}
    }
}
if (-not $Version) {
    # Fall back to VERSION in CMakeLists.txt
    $CML = Get-Content "$ProjectRoot\CMakeLists.txt" -Raw
    if ($CML -match 'project\s*\(\s*eta\s+VERSION\s+([\d.]+)') {
        $Version = $Matches[1]
    } else {
        $Version = "unknown"
    }
}

# ── Resolve vcpkg root ───────────────────────────────────────────────
if (-not $VcpkgRoot -and $env:VCPKG_ROOT) {
    $VcpkgRoot = $env:VCPKG_ROOT
}
$ToolchainArg = @()
if ($VcpkgRoot) {
    $ToolchainFile = Join-Path $VcpkgRoot "scripts\buildsystems\vcpkg.cmake"
    if (-not (Test-Path $ToolchainFile)) {
        throw "vcpkg toolchain not found at: $ToolchainFile"
    }
    $ToolchainArg = @("-DCMAKE_TOOLCHAIN_FILE=$ToolchainFile")
}

$TorchArg = @("-DETA_TORCH_BACKEND=$TorchBackend")

# ── Resolve install dir ──────────────────────────────────────────────
if (-not $InstallDir) {
    $InstallDir = Join-Path $ProjectRoot "dist\eta-$Version-$PlatformTag"
}
if (-not (Test-Path $InstallDir)) {
    New-Item -ItemType Directory -Force -Path $InstallDir | Out-Null
}
$Prefix = (Resolve-Path $InstallDir).Path

Write-Host "+==============================================================+"
Write-Host "|  Eta Release Build (Windows)                                 |"
Write-Host "+==============================================================+"
Write-Host "|  Version  : $Version"
Write-Host "|  Platform : $PlatformTag"
Write-Host "|  Install  : $Prefix"
if ($VcpkgRoot) {
Write-Host "|  vcpkg    : $VcpkgRoot"
}
Write-Host "|  Torch    : $TorchBackend"
Write-Host "+==============================================================+"
Write-Host ""

# -- 1. Configure --------------------------------------------------------------
Write-Host "> [1/7] Configuring CMake..."
$ConfigureArgs = @()
$ConfigureArgs += $GeneratorArg
$ConfigureArgs += @("-B", $BuildDir)
$ConfigureArgs += @("-DCMAKE_INSTALL_PREFIX=$Prefix")

# NMake/Ninja-style single-config generators need CMAKE_BUILD_TYPE set at configure time.
if (-not (Test-IsMultiConfigGenerator -Generator $SelectedGenerator)) {
    $ConfigureArgs += "-DCMAKE_BUILD_TYPE=Release"
}

$ConfigureArgs += $ToolchainArg
$ConfigureArgs += $TorchArg
$ConfigureArgs += $ProjectRoot

& cmake @ConfigureArgs
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed" }

# -- 2. Build ------------------------------------------------------------------
Write-Host "> [2/7] Building (Release)..."
& cmake --build $BuildDir --config Release
if ($LASTEXITCODE -ne 0) { throw "CMake build failed" }

# -- 3. Test: every test, no exclusions ---------------------------------------
# The core QA suites, the stdlib tests, the CLI and package tests, and the std.ui front-end unit and
# screenshot tests (the latter need Microsoft Edge, installed on Windows).
Write-Host "> [3/7] Running every test (ctest)..."
& ctest --test-dir $BuildDir -C Release --output-on-failure
if ($LASTEXITCODE -ne 0) { throw "Tests failed: not packaging this build" }

# -- 4. Install binaries + stdlib ----------------------------------------------
Write-Host "> [4/7] Installing to $Prefix..."
& cmake --install $BuildDir --config Release
if ($LASTEXITCODE -ne 0) { throw "CMake install failed" }

# Verify required runtime binaries are present in the bundle.
Write-Host "  Verifying runtime binaries..."
foreach ($bin in @("eta.exe", "etac.exe", "etai.exe", "eta_test.exe", "eta_repl.exe", "eta_lsp.exe", "eta_dap.exe", "eta_jupyter.exe")) {
    $p = Join-Path $Prefix "bin\$bin"
    if (-not (Test-Path $p)) {
        throw "Missing required binary after install: $p"
    }
}

# Verify stdlib source + precompiled artifacts landed in the bundle.
Write-Host "  Verifying stdlib artifacts..."
$requiredStdlib = @(
    "stdlib\std\core.eta",
    "stdlib\std\core.etac",
    "stdlib\std\jupyter.eta",
    "stdlib\std\jupyter.etac"
)
foreach ($artifact in $requiredStdlib) {
    $path = Join-Path $Prefix $artifact
    if (-not (Test-Path $path)) {
        throw "Missing required stdlib artifact after install: $path"
    }
}

# Verify native sidecar package manifests are present in the bundle.
Write-Host "  Verifying native sidecar package manifests..."
$requiredSidecarManifests = @(
    "stdlib\native\log\eta.toml",
    "stdlib\native\stats\eta.toml",
    "stdlib\native\torch\eta.toml",
    "stdlib\native\nng\eta.toml",
    "stdlib\native\ui\eta.toml"
)
foreach ($manifest in $requiredSidecarManifests) {
    $path = Join-Path $Prefix $manifest
    if (-not (Test-Path $path)) {
        throw "Missing required native sidecar package manifest after install: $path"
    }
}

# Verify host sidecar artifacts declared by stdlib native manifests.
Write-Host "  Verifying native sidecar package artifacts..."
$requiredSidecarArtifacts = @(
    "stdlib\native\log\native\windows-x64\eta_log.dll",
    "stdlib\native\stats\native\windows-x64\eta_stats.dll",
    "stdlib\native\torch\native\windows-x64\eta_torch.dll",
    "stdlib\native\nng\native\windows-x64\eta_nng.dll",
    "stdlib\native\ui\native\windows-x64\eta_ui.dll",
    "stdlib\native\ui\web\index.html"
)
foreach ($artifact in $requiredSidecarArtifacts) {
    $path = Join-Path $Prefix $artifact
    if (-not (Test-Path $path)) {
        throw "Missing required native sidecar package artifact after install: $path"
    }
}

# Bundle the MSVC runtime DLLs into bin/ for clean-machine execution.
$BinPath = Join-Path $Prefix "bin"
Copy-VsRuntimeDllsToBin -BuildDir $BuildDir -BinDir $BinPath

# spdlog is required by std.log at runtime when built as a shared library.
$HasSpdlog = [bool](Get-ChildItem -Path $BinPath -Filter "spdlog*.dll" -File -ErrorAction SilentlyContinue | Select-Object -First 1)
if (-not $HasSpdlog) {
    Write-Host "  [WARN] spdlog runtime DLL missing from bin\\ -- std.log features may fail at runtime:" -ForegroundColor Yellow
    Write-Host "         - spdlog*.dll"
}

# Verify xeus runtime DLLs landed in bin/ — without these eta_jupyter.exe
# fails to start with STATUS_DLL_NOT_FOUND (0xC0000135 / -1073741515).
# The DLL names vary by build: MSVC FetchContent produces libxeus.dll /
# libxeus-zmq.dll; vcpkg / conda produce xeus.dll / xeus-zmq.dll.
# uv.dll / libuv*.dll (libuv) is a direct runtime dependency of xeus-zmq 4.x.
$HasXeus    = (Test-Path (Join-Path $BinPath "xeus.dll")) -or
              (Test-Path (Join-Path $BinPath "libxeus.dll"))
$HasXeusZmq = (Test-Path (Join-Path $BinPath "xeus-zmq.dll")) -or
              (Test-Path (Join-Path $BinPath "libxeus-zmq.dll"))
$HasZmq     = [bool](
                (Get-ChildItem -Path $BinPath -Filter "libzmq*.dll" -File -ErrorAction SilentlyContinue | Select-Object -First 1) -or
                (Get-ChildItem -Path $BinPath -Filter "zmq*.dll" -File -ErrorAction SilentlyContinue | Select-Object -First 1)
              )
$HasUv      = (Test-Path (Join-Path $BinPath "uv.dll")) -or
              [bool](Get-ChildItem -Path $BinPath -Filter "libuv*.dll" -File -ErrorAction SilentlyContinue | Select-Object -First 1)
$HasCrypto  = [bool](Get-ChildItem -Path $BinPath -Filter "libcrypto*.dll" -File -ErrorAction SilentlyContinue | Select-Object -First 1)
if (-not ($HasXeus -and $HasXeusZmq -and $HasZmq -and $HasUv)) {
    Write-Host "  [WARN] xeus runtime DLLs missing from bin\ -- eta_jupyter will not run on a clean machine:" -ForegroundColor Yellow
    if (-not $HasXeus)    { Write-Host "         - xeus.dll / libxeus.dll" }
    if (-not $HasXeusZmq) { Write-Host "         - xeus-zmq.dll / libxeus-zmq.dll" }
    if (-not $HasZmq)     { Write-Host "         - libzmq*.dll / zmq*.dll" }
    if (-not $HasUv)      { Write-Host "         - uv.dll / libuv*.dll  (libuv -- required by xeus-zmq 4.x)" }
}
if (-not $HasCrypto) {
    Write-Host "  [WARN] libcrypto*.dll not found in bin\ -- this is only required when libzmq/xeus-zmq is built with OpenSSL/CURVE support." -ForegroundColor Yellow
}

# Keep Jupyter kernelspec logos next to eta_jupyter so `eta_jupyter --install`
# can copy them on target machines (without source-tree paths).
$JupyterResSrc = Join-Path $ProjectRoot "eta\tools\jupyter\resources"
if (Test-Path $JupyterResSrc) {
    $JupyterResDest = Join-Path $Prefix "bin\resources"
    New-Item -ItemType Directory -Force -Path $JupyterResDest | Out-Null
    foreach ($logo in @("logo-32x32.png", "logo-64x64.png")) {
        $src = Join-Path $JupyterResSrc $logo
        if (Test-Path $src) {
            Copy-Item -Force $src (Join-Path $JupyterResDest $logo)
        }
    }
}

# -- 5. Build VS Code extension ------------------------------------------------
# @vscode/vsce requires Node >=20.18.1 (via cheerio/undici transitive deps).
$NodeExe = Get-Command node -ErrorAction SilentlyContinue
if (-not $NodeExe) { throw "Node.js not found on PATH -- required to build the VS Code extension." }
$NodeVersion = & node -e "process.stdout.write(process.version)"
# Strip leading 'v' and split into parts
$nvParts = $NodeVersion.TrimStart('v').Split('.')
[int]$nvMajor = $nvParts[0]; [int]$nvMinor = $nvParts[1]; [int]$nvPatch = $nvParts[2]
$MinMajor = 20; $MinMinor = 18; $MinPatch = 1
$tooOld = ($nvMajor -lt $MinMajor) -or
          ($nvMajor -eq $MinMajor -and $nvMinor -lt $MinMinor) -or
          ($nvMajor -eq $MinMajor -and $nvMinor -eq $MinMinor -and $nvPatch -lt $MinPatch)
if ($tooOld) {
    throw "Node.js $NodeVersion is too old. @vscode/vsce requires >=20.18.1. Please upgrade Node.js."
}
Write-Host "  Node.js $NodeVersion -- OK"

$VscodeSrc  = Join-Path $ProjectRoot "editors\vscode"
$EditorsDir = Join-Path $Prefix "editors"

# Derive semver from Version (strip leading 'v'), or fall back to "latest"
$Semver = $Version -replace '^v',''
if ($Semver -match '^\d+\.\d+\.\d+') {
    $VsixLabel = $Semver
} else {
    $VsixLabel = "latest"
}
$VsixDest = Join-Path $EditorsDir "eta-lang-${VsixLabel}.vsix"

Write-Host "> [5/7] Building VS Code extension ($VsixLabel)..."
New-Item -ItemType Directory -Force -Path $EditorsDir | Out-Null

Push-Location $VscodeSrc
try {
    & npm ci
    if ($LASTEXITCODE -ne 0) { throw "npm ci failed" }
    & npm run bundle
    if ($LASTEXITCODE -ne 0) { throw "npm run bundle failed" }
    if ($VsixLabel -ne "latest") {
        & npm version $VsixLabel --no-git-tag-version --allow-same-version
        if ($LASTEXITCODE -ne 0) { throw "npm version failed" }
    }
    & npx vsce package -o $VsixDest --skip-license
    if ($LASTEXITCODE -ne 0) { throw "vsce package failed" }
} finally {
    Pop-Location
}


# -- 6. Copy helpers + docs ----------------------------------------------------
Write-Host "> [6/7] Copying install script, docs, cookbook and demos..."
# install.ps1 offers the CUDA build of the libtorch this build used: the two
# versions must agree, or std.torch would find no CUDA libtorch to load.
$CacheTorch = Select-String -LiteralPath (Join-Path $BuildDir "CMakeCache.txt") -Pattern '^ETA_LIBTORCH_VER:STRING=(.+)$'
$ScriptTorch = Select-String -LiteralPath (Join-Path $ProjectRoot "scripts\install.ps1") -Pattern '^\$TorchVersion\s*=\s*"([^"]+)"'
if (-not $CacheTorch -or -not $ScriptTorch) { throw "libtorch version not found in CMakeCache.txt or install.ps1" }
$BuiltTorchVer = $CacheTorch.Matches[0].Groups[1].Value.Trim()
$OfferedTorchVer = $ScriptTorch.Matches[0].Groups[1].Value
if ($BuiltTorchVer -ne $OfferedTorchVer) {
    throw "install.ps1 offers libtorch $OfferedTorchVer but this build uses ${BuiltTorchVer}: update `$TorchVersion in scripts\install.ps1 and TORCH_VERSION in scripts\install.sh"
}
$helpers = @(
    (Join-Path $ProjectRoot "scripts\install.ps1"),
    (Join-Path $ProjectRoot "scripts\install.cmd"),
    (Join-Path $ProjectRoot "docs\quickstart.md")
)
foreach ($h in $helpers) {
    if (Test-Path $h) { Copy-Item -Force $h "$Prefix\" }
}

# Copy cookbook/
# CMake's `install(DIRECTORY cookbook/ ...)` rule already copies the
# *.eta / *.ipynb / *.md files into <Prefix>\cookbook. Mirror those
# patterns here as a belt-and-braces fallback (e.g. when the bundle is
# being assembled from a partial install tree). Use robocopy with an
# explicit file-mask list so we never accidentally bring in build
# artefacts like *.etac or __pycache__.
$CookbookSrc  = Join-Path $ProjectRoot "cookbook"
$CookbookDest = Join-Path $Prefix "cookbook"
if (Test-Path $CookbookSrc) {
    Write-Host "  Copying cookbook (*.eta, *.ipynb, *.md)..."
    if (-not (Test-Path $CookbookDest)) {
        New-Item -ItemType Directory -Path $CookbookDest | Out-Null
    }
    # /E recurse incl. empty dirs, /NFL/NDL/NJH/NJS/NP quiet output,
    # /XD exclude common junk dirs. robocopy exit codes 0-7 are success.
    & robocopy $CookbookSrc $CookbookDest *.eta *.ipynb *.md `
        /E /NFL /NDL /NJH /NJS /NP `
        /XD __pycache__ .ipynb_checkpoints | Out-Null
    if ($LASTEXITCODE -ge 8) {
        throw "robocopy failed copying cookbook (exit $LASTEXITCODE)"
    }
    $global:LASTEXITCODE = 0
}

# Copy demo/
# Showcase apps are plain Eta packages (eta.toml + src/ + docs/ + tests/),
# run with `eta run` in their folder; nothing in them is built. Ship the
# sources, help pages, manifests and data, never the per-package .eta\
# build cache.
$DemoSrc  = Join-Path $ProjectRoot "demo"
$DemoDest = Join-Path $Prefix "demo"
if (Test-Path $DemoSrc) {
    Write-Host "  Copying demos (*.eta, *.md, *.toml, *.lock, *.csv)..."
    if (-not (Test-Path $DemoDest)) {
        New-Item -ItemType Directory -Path $DemoDest | Out-Null
    }
    & robocopy $DemoSrc $DemoDest *.eta *.md *.toml *.lock *.csv `
        /E /NFL /NDL /NJH /NJS /NP `
        /XD .eta __pycache__ .ipynb_checkpoints | Out-Null
    if ($LASTEXITCODE -ge 8) {
        throw "robocopy failed copying demos (exit $LASTEXITCODE)"
    }
    $global:LASTEXITCODE = 0
}

# -- 6b. Prune to minimal Windows layout ---------------------------------------
# On Windows everything runtime-related lives in bin\ (executables + DLLs
# copied next to them).  Drop any include/, lib/, share/ trees that
# third-party dependencies may have installed despite EXCLUDE_FROM_ALL.
Write-Host "  Pruning non-essential install directories..."
$keepNames = @('bin','editors','stdlib','cookbook','demo')
Get-ChildItem -LiteralPath $Prefix -Directory | Where-Object { $keepNames -notcontains $_.Name } | ForEach-Object {
    Write-Host "    - removing $($_.Name)\"
    Remove-Item -LiteralPath $_.FullName -Recurse -Force
}

# -- 7. Create zip archive -----------------------------------------------------
$BundleName  = Split-Path -Leaf $Prefix
$ArchivePath = Join-Path (Split-Path -Parent $Prefix) "$BundleName.zip"

Write-Host "> [7/7] Creating archive $BundleName.zip..."
if (Test-Path $ArchivePath) { Remove-Item $ArchivePath }
Compress-Archive -Path $Prefix -DestinationPath $ArchivePath

# -- 7b. Eta SDK archive -------------------------------------------------------
# eta_core, its headers and EtaConfig.cmake, for building sidecar packages
# (eta-packages). Its top folder has the bundle's name, so unpacking it where
# the bundle was unpacked adds include\ and lib\ to the bundle, and
# install.cmd copies them with the rest.
$SdkName    = $BundleName -replace '^eta-', 'eta-sdk-'
$SdkStage   = Join-Path (Join-Path (Split-Path -Parent $Prefix) "sdk-stage") $BundleName
$SdkArchive = Join-Path (Split-Path -Parent $Prefix) "$SdkName.zip"
Write-Host "> Creating SDK archive $SdkName.zip..."
if (Test-Path $SdkStage) { Remove-Item -Recurse -Force $SdkStage }
& cmake --install $BuildDir --config Release --component eta_sdk --prefix $SdkStage
if ($LASTEXITCODE -ne 0) { throw "SDK install failed" }
if (Test-Path $SdkArchive) { Remove-Item $SdkArchive }
Compress-Archive -Path $SdkStage -DestinationPath $SdkArchive

# -- Done ----------------------------------------------------------------------
Write-Host ""
Write-Host "================================================================" -ForegroundColor Green
Write-Host "[OK] Release bundle ready!" -ForegroundColor Green
Write-Host ""
Write-Host "  Directory : $Prefix"
Write-Host "  Archive   : $ArchivePath"
Write-Host "  SDK       : $SdkArchive"
Write-Host ""
Write-Host "  To install on a target machine:"
Write-Host "    Expand-Archive $BundleName.zip -DestinationPath ."
Write-Host "    cd $BundleName"
Write-Host "    .\install.cmd                        (recommended)"
Write-Host "    .\install.cmd `"C:\Program Files\Eta`"  (with prefix)"
Write-Host "================================================================" -ForegroundColor Green
