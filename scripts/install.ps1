#Requires -Version 5.1
<#
.SYNOPSIS
    Install Eta from an extracted release bundle on Windows.

.DESCRIPTION
    Adds Eta's bin/ to the user PATH (removing any stale Eta entries from
    previous installs), sets ETA_MODULE_PATH, and optionally installs the
    VS Code extension.

    When called with no argument the bundle directory itself is used.
    When called with a -Prefix, files are copied to that location first.

    NOTE: If your execution policy blocks this script, use the bundled
    install.cmd wrapper instead (it calls this script with
    -ExecutionPolicy Bypass).

.PARAMETER Prefix
    Optional. Copy bin/, stdlib/, editors/ (and the SDK's
    include/ and lib/, if unpacked into the bundle) to this directory and
    configure PATH to point there instead of the bundle location.

.PARAMETER Cuda
    Download the CUDA build of libtorch without asking, so std.torch uses the
    NVIDIA GPU: the newest build the driver supports (nvidia-smi gives its
    CUDA version), 2 to 3 GB. `install.cmd -CudaOnly` adds it to an install
    made without it, repairs it, or updates it after a driver update.

.PARAMETER CudaBuild
    The CUDA build to download, cu126, cu128 or cu130, in place of the one
    chosen from the driver. Implies -Cuda.

.PARAMETER NoCuda
    Do not offer the CUDA libtorch. std.torch then runs on the CPU.

.PARAMETER CudaOnly
    Only the CUDA libtorch step: say what the driver supports, ask, and
    download. Nothing else is installed or changed. With -Cuda or -CudaBuild
    it does not ask.

.EXAMPLE
    cd eta-win-x64
    .\install.cmd

.EXAMPLE
    .\install.cmd "C:\Program Files\Eta"
#>
[CmdletBinding()]
param(
    [Parameter(Position = 0)]
    [string]$Prefix,
    [switch]$Cuda,
    [ValidateSet("cu126", "cu128", "cu130")]
    [string]$CudaBuild,
    [switch]$NoCuda,
    [switch]$CudaOnly
)

$ErrorActionPreference = "Stop"

# The libtorch the bundle's sidecars are built against (build-release checks
# it against the build). std.torch uses a CUDA build of the same version when
# it finds one in %USERPROFILE%\.eta\torch\<version>-cuda.
$TorchVersion    = "2.11.0"
# Its CUDA builds and the CUDA version each needs from the driver, newest first.
$TorchCudaBuilds = [ordered]@{ "cu130" = "13.0"; "cu128" = "12.8"; "cu126" = "12.6" }
# SHA-256 of each Windows CUDA zip, pinned for a release; empty prints the digest instead.
$TorchCudaSha256 = @{
    "cu130" = "578b6768c9a8b26fc9d2853aa8a2cf67a8c1e91e0ecd73c8247a10a5d57eb8c4"
    "cu128" = "c395b40dc7dc792c37ac11946f0fc6e5d2c904e5c1a5676d2d12bff525c7b1e5"
    "cu126" = "53ea47c15b665c00472887f9102ea878842952f7b21c3ae5810f85b7377a0b25"
}

$BundleDir = Split-Path -Parent $MyInvocation.MyCommand.Definition

# -- The CUDA libtorch for std.torch (step 5, or alone with -CudaOnly) -------
# The bundle carries the CPU libtorch. With an NVIDIA driver, offer the CUDA
# build of the same version from download.pytorch.org that the driver runs:
# nvidia-smi gives the newest CUDA version it supports. 2 to 3 GB, about
# twice that unpacked. A CUDA toolkit is not needed: the zip carries its own
# CUDA runtime. To remove it, delete %USERPROFILE%\.eta\torch.

# Windows' own curl and tar (Windows 10 1803 and later); tar reads zip.
$Curl = Join-Path $env:SystemRoot "System32\curl.exe"
$Tar  = Join-Path $env:SystemRoot "System32\tar.exe"

# The newest CUDA version the driver supports, from nvidia-smi, or $null.
function Get-DriverCudaVersion {
    $Smi = @(
        (Join-Path $env:SystemRoot "System32\nvidia-smi.exe"),
        (Join-Path $env:ProgramFiles "NVIDIA Corporation\NVSMI\nvidia-smi.exe")
    ) | Where-Object { Test-Path $_ } | Select-Object -First 1
    if (-not $Smi) { return $null }
    try { $Out = & $Smi | Out-String } catch { return $null }
    if ($Out -match 'CUDA Version:\s*([0-9]+\.[0-9]+)') { return [version]$Matches[1] }
    return $null
}

# The newest CUDA build of libtorch that runs on a driver for CUDA $DriverCuda, or $null.
function Select-CudaBuild([version]$DriverCuda) {
    foreach ($Build in $TorchCudaBuilds.Keys) {
        if ([version]$TorchCudaBuilds[$Build] -le $DriverCuda) { return $Build }
    }
    return $null
}

function Get-CudaLibtorchUrl([string]$Build) {
    "https://download.pytorch.org/libtorch/${Build}/libtorch-win-shared-with-deps-${TorchVersion}%2B${Build}.zip"
}

# The download's size, as "2.7 GB", or $null when the server does not say.
function Get-DownloadSize([string]$Url) {
    if (-not (Test-Path $Curl)) { return $null }
    try { $Head = & $Curl -sIL $Url | Out-String } catch { return $null }
    $Lengths = [regex]::Matches($Head, '(?im)^content-length:\s*(\d+)')
    if ($Lengths.Count -eq 0) { return $null }
    $Bytes = [double]$Lengths[$Lengths.Count - 1].Groups[1].Value
    if ($Bytes -le 0) { return $null }
    return "{0:N1} GB" -f ($Bytes / 1e9)
}

function Install-CudaLibtorch([string]$Build) {
    $Root = Join-Path $env:USERPROFILE ".eta\torch\${TorchVersion}-cuda"
    $Want = "${TorchVersion}+${Build}"
    $VersionFile = Join-Path $Root "build-version"
    if ((Test-Path (Join-Path $Root "lib\torch_cuda.dll")) -and (Test-Path $VersionFile) -and
        ((Get-Content -Raw -LiteralPath $VersionFile).Trim() -eq $Want)) {
        Write-Host "  libtorch $Want is already installed in $Root"
        return
    }
    foreach ($Tool in @($Curl, $Tar)) {
        if (-not (Test-Path $Tool)) { throw "$Tool not found" }
    }
    $Url     = Get-CudaLibtorchUrl $Build
    $Sha256  = $TorchCudaSha256[$Build]
    $Zip     = "$Root.zip.partial"
    $Staging = "$Root.partial"
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $Root) | Out-Null

    Write-Host "  Downloading $Url"
    & $Curl -fL --retry 3 -o $Zip $Url
    if ($LASTEXITCODE -ne 0) { throw "the download failed (curl exit $LASTEXITCODE)" }
    $Digest = (Get-FileHash -Algorithm SHA256 -LiteralPath $Zip).Hash.ToLowerInvariant()
    if ($Sha256 -and $Digest -ne $Sha256) {
        Remove-Item -Force -LiteralPath $Zip
        throw "SHA-256 mismatch: got $Digest, expected $Sha256"
    }
    if (-not $Sha256) { Write-Host "  SHA-256 $Digest (this installer pins none)" }

    Write-Host "  Unpacking..."
    if (Test-Path $Staging) { Remove-Item -Recurse -Force -LiteralPath $Staging }
    New-Item -ItemType Directory -Path $Staging | Out-Null
    & $Tar -xf $Zip -C $Staging
    if ($LASTEXITCODE -ne 0) { throw "unpacking failed (tar exit $LASTEXITCODE)" }
    $Unpacked = Join-Path $Staging "libtorch"
    if (-not (Test-Path (Join-Path $Unpacked "lib\torch_cuda.dll"))) {
        throw "the zip has no libtorch\lib\torch_cuda.dll"
    }
    # libtorch's zips carry build-version ("2.11.0+cu126"); this check and
    # std.torch's messages read it, so make sure it is there.
    $UnpackedVersion = Join-Path $Unpacked "build-version"
    if (-not (Test-Path $UnpackedVersion)) { Set-Content -LiteralPath $UnpackedVersion -Value $Want -Encoding ascii }
    if (Test-Path $Root) { Remove-Item -Recurse -Force -LiteralPath $Root }
    Move-Item -LiteralPath $Unpacked -Destination $Root
    Remove-Item -Recurse -Force -LiteralPath $Staging
    Remove-Item -Force -LiteralPath $Zip
    Write-Host "  Installed libtorch $Want in $Root"
}

# Step 5: say what the driver supports, ask (unless -Cuda or -CudaBuild), install.
function Invoke-CudaStep {
    $HasNvidiaDriver = Test-Path (Join-Path $env:SystemRoot "System32\nvcuda.dll")
    $Asked = $Cuda -or $CudaBuild
    $Build = $null
    $WantCuda = $false
    Write-Host ""
    if ($NoCuda) {
        Write-Host "> CUDA libtorch: skipped (-NoCuda). Later: install.cmd -CudaOnly"
    } elseif (-not $HasNvidiaDriver -and -not $Asked) {
        Write-Host "> No NVIDIA driver found -- std.torch runs on the CPU."
    } else {
        $DriverCuda = if ($HasNvidiaDriver) { Get-DriverCudaVersion } else { $null }
        if (-not $HasNvidiaDriver) {
            Write-Host "> No NVIDIA driver found; installing a CUDA libtorch anyway, as asked."
        } elseif ($DriverCuda) {
            Write-Host "> An NVIDIA driver for CUDA $DriverCuda is installed."
        } else {
            Write-Host "> An NVIDIA driver is installed, but nvidia-smi did not give its CUDA version."
        }
        if ($env:CUDA_PATH) {
            Write-Host "  CUDA toolkit in $env:CUDA_PATH: not used; libtorch carries its own CUDA runtime."
        }
        if ($CudaBuild) {
            $Build = $CudaBuild
            if ($DriverCuda -and [version]$TorchCudaBuilds[$Build] -gt $DriverCuda) {
                Write-Warning "$Build needs a driver for CUDA $($TorchCudaBuilds[$Build]); CUDA will not start until the driver is updated."
            }
        } elseif ($DriverCuda) {
            $Build = Select-CudaBuild $DriverCuda
            if (-not $Build) {
                $Oldest = @($TorchCudaBuilds.Values)[-1]
                Write-Host "  No CUDA build of libtorch $TorchVersion runs on it (the oldest needs CUDA $Oldest)."
                Write-Host "  Update the NVIDIA driver, then run install.cmd -CudaOnly. std.torch runs on the CPU."
            }
        } else {
            Write-Host "  Choose a build with install.cmd -CudaBuild cu126, cu128 or cu130 (each needs a"
            Write-Host "  driver for that CUDA version). std.torch runs on the CPU."
        }
        if ($Build) {
            $Size = Get-DownloadSize (Get-CudaLibtorchUrl $Build)
            if (-not $Size) { $Size = "2 to 3 GB" }
            if ($Asked) {
                $WantCuda = $true
            } else {
                Write-Host "  std.torch can use the GPU with libtorch ${TorchVersion}+${Build} ($Size download)."
                $Answer = Read-Host "  Download it now? [y/N]"
                $WantCuda = $Answer -match '^(y|yes)$'
                if (-not $WantCuda) { Write-Host "  Skipped. Later: install.cmd -CudaOnly" }
            }
        }
    }
    if ($WantCuda) {
        Write-Host "> CUDA libtorch ${TorchVersion}+${Build} for std.torch..."
        try {
            Install-CudaLibtorch $Build
        } catch {
            Write-Warning "CUDA libtorch not installed: $($_.Exception.Message). std.torch runs on the CPU; run install.cmd -CudaOnly to try again."
        }
    }
}

if ($CudaOnly) {
    Invoke-CudaStep
    exit 0
}


# -- Copy to prefix if given ---------------------------------------------------
if ($Prefix) {
    Write-Host "> Copying files to $Prefix..."
    New-Item -ItemType Directory -Force -Path "$Prefix\bin"    | Out-Null
    New-Item -ItemType Directory -Force -Path "$Prefix\stdlib" | Out-Null

    Copy-Item -Recurse -Force "$BundleDir\bin\*"    "$Prefix\bin\"
    Get-ChildItem -LiteralPath (Join-Path $BundleDir "stdlib") -Force |
        Copy-Item -Recurse -Force -Destination (Join-Path $Prefix "stdlib")
    if (Test-Path "$BundleDir\lib") {
        New-Item -ItemType Directory -Force -Path "$Prefix\lib" | Out-Null
        Copy-Item -Recurse -Force "$BundleDir\lib\*" "$Prefix\lib\"
    }
    # The Eta SDK (eta-sdk-<version> archive, unpacked into the bundle).
    if (Test-Path "$BundleDir\include") {
        New-Item -ItemType Directory -Force -Path "$Prefix\include" | Out-Null
        Copy-Item -Recurse -Force "$BundleDir\include\*" "$Prefix\include\"
    }
    if (Test-Path "$BundleDir\editors") {
        New-Item -ItemType Directory -Force -Path "$Prefix\editors" | Out-Null
        Copy-Item -Recurse -Force "$BundleDir\editors\*" "$Prefix\editors\"
    }

    # Eta before 0.4.0 bundled DuckDB, LightGBM and HTTP here. Those builds
    # are for the old version, and an install still loads what is in it.
    if (Test-Path "$Prefix\packages") {
        Write-Warning ("$Prefix\packages is left from an Eta install before 0.4.0. " +
            "Delete it, and add DuckDB, LightGBM or HTTP to your projects as " +
            "dependencies from https://github.com/lewismj/eta-packages.")
    }

    $BinDir      = (Resolve-Path "$Prefix\bin").Path
    $StdlibDir   = (Resolve-Path "$Prefix\stdlib").Path
    $EditorsDir  = "$Prefix\editors"
} else {
    $BinDir      = Join-Path $BundleDir "bin"
    $StdlibDir   = Join-Path $BundleDir "stdlib"
    $EditorsDir  = Join-Path $BundleDir "editors"
}

# Resolve the VS Code extension. The build-release script produces a
# versioned filename like `eta-lang-0.3.0.vsix`; older bundles used the
# unversioned `eta-lang.vsix`. Accept either, preferring the most recent
# versioned match if multiple are present.
$VsixPath = $null
if (Test-Path $EditorsDir) {
    $vsix = Get-ChildItem -Path $EditorsDir -Filter 'eta-lang-*.vsix' -File `
        -ErrorAction SilentlyContinue |
        Sort-Object LastWriteTime -Descending |
        Select-Object -First 1
    if ($vsix) {
        $VsixPath = $vsix.FullName
    } elseif (Test-Path (Join-Path $EditorsDir 'eta-lang.vsix')) {
        $VsixPath = Join-Path $EditorsDir 'eta-lang.vsix'
    }
}

Write-Host "+==============================================================+"
Write-Host "|  Eta Installer (Windows)                                     |"
Write-Host "+==============================================================+"
Write-Host ""
Write-Host "  bin     : $BinDir"
Write-Host "  stdlib  : $StdlibDir"
Write-Host ""

# -- 1. Add bin/ to user PATH, removing any stale Eta entries -----------------
$UserPath = [Environment]::GetEnvironmentVariable("PATH", "User")

# Split into individual entries and drop any that already contain Eta binaries
# (i.e. old installs pointing to a different directory).
$EtaMarker = "etai.exe"
$CleanEntries = ($UserPath -split ';') | Where-Object {
    $entry = $_.Trim()
    if ($entry -eq '')      { return $false }   # drop empty segments
    if ($entry -eq $BinDir) { return $false }   # will be re-added at front
    $hasMarker = Test-Path (Join-Path $entry $EtaMarker)
    if ($hasMarker) {
        Write-Host "> Removing stale Eta PATH entry: $entry"
    }
    return -not $hasMarker
}

$NewPath = if ($CleanEntries) { "$BinDir;$($CleanEntries -join ';')" } else { $BinDir }

if ($NewPath -ne $UserPath) {
    Write-Host "> Updating user PATH with $BinDir..."
    [Environment]::SetEnvironmentVariable("PATH", $NewPath, "User")
    $env:PATH = "$BinDir;$env:PATH"
    Write-Host "  [OK] PATH updated."
} else {
    Write-Host "> Eta already on user PATH at correct location -- skipping."
}

# -- 2. Set ETA_MODULE_PATH ---------------------------------------------------
$DesiredModulePath = $StdlibDir

$CurrentModPath = [Environment]::GetEnvironmentVariable("ETA_MODULE_PATH", "User")
if ($CurrentModPath -ne $DesiredModulePath) {
    Write-Host "> Setting ETA_MODULE_PATH = $DesiredModulePath..."
    [Environment]::SetEnvironmentVariable("ETA_MODULE_PATH", $DesiredModulePath, "User")
    $env:ETA_MODULE_PATH = $DesiredModulePath
    Write-Host "  [OK] Set."
} else {
    Write-Host "> ETA_MODULE_PATH already set -- skipping."
}

# -- 3. Install VS Code extension ---------------------------------------------
$CodeExe = Get-Command code -ErrorAction SilentlyContinue

if ($CodeExe -and (Test-Path $VsixPath)) {
    Write-Host "> Installing VS Code extension..."
    & code --install-extension $VsixPath --force
    Write-Host "  [OK] VS Code extension installed."
} elseif (-not (Test-Path $VsixPath)) {
    Write-Host "> VS Code extension not in bundle -- skipping."
    Write-Host "    Set eta.lsp.serverPath in VS Code settings to:"
    Write-Host "    $BinDir\eta_lsp.exe"
    Write-Host "    Set eta.dap.executablePath in VS Code settings to:"
    Write-Host "    $BinDir\eta_dap.exe"
} else {
    Write-Host "> 'code' not on PATH -- skipping VS Code extension install."
    Write-Host "    To install manually: code --install-extension `"$VsixPath`" --force"
}

# -- 4. Smoke test -------------------------------------------------------------
Write-Host ""
Write-Host "> Verifying..."
foreach ($bin in @("eta.exe", "etac.exe", "etai.exe", "eta_test.exe", "eta_repl.exe", "eta_lsp.exe", "eta_dap.exe", "eta_jupyter.exe")) {
    $p = Join-Path $BinDir $bin
    if (Test-Path $p) {
        Write-Host "  [OK] $bin"
    } else {
        Write-Host "  [FAIL] $bin -- not found"
    }
}
$CoreEta = Join-Path $StdlibDir "std\\core.eta"
$CoreEtac = Join-Path $StdlibDir "std\\core.etac"
$JupyterEta = Join-Path $StdlibDir "std\\jupyter.eta"
$JupyterEtac = Join-Path $StdlibDir "std\\jupyter.etac"
if ((Test-Path $CoreEta) -and (Test-Path $CoreEtac) -and
    (Test-Path $JupyterEta) -and (Test-Path $JupyterEtac)) {
    Write-Host "  [OK] stdlib\\std\\{core,jupyter}.{eta,etac}"
} else {
    Write-Host "  [FAIL] stdlib\\std\\{core,jupyter}.{eta,etac} -- missing source and/or bytecode artifact"
}

$HasSpdlog = [bool](Get-ChildItem -Path $BinDir -Filter "spdlog*.dll" -File -ErrorAction SilentlyContinue | Select-Object -First 1)
if ($HasSpdlog) {
    Write-Host "  [OK] spdlog*.dll"
} else {
    Write-Host "  [WARN] spdlog runtime DLL missing; std.log features may fail." -ForegroundColor Yellow
}

Write-Host ""
Write-Host "> Jupyter kernel setup:"
$EtaJupyterExe = Join-Path $BinDir "eta_jupyter.exe"
if (Test-Path $EtaJupyterExe) {
    # Sanity-check that the xeus shared libraries shipped alongside the
    # executable. Missing DLLs surface as STATUS_DLL_NOT_FOUND (-1073741515 /
    # 0xC0000135) when eta_jupyter is launched, which is otherwise opaque.
    # The DLL names vary by build: MSVC FetchContent produces libxeus.dll /
    # libxeus-zmq.dll; vcpkg / conda produce xeus.dll / xeus-zmq.dll.
    # uv.dll / libuv*.dll (libuv) is a direct runtime dependency of xeus-zmq 4.x.
    $HasXeus    = (Test-Path (Join-Path $BinDir "xeus.dll")) -or
                  (Test-Path (Join-Path $BinDir "libxeus.dll"))
    $HasXeusZmq = (Test-Path (Join-Path $BinDir "xeus-zmq.dll")) -or
                  (Test-Path (Join-Path $BinDir "libxeus-zmq.dll"))
    $HasAnyZmq  = (Test-Path (Join-Path $BinDir "libzmq.dll")) -or
                  [bool](Get-ChildItem -Path $BinDir -Filter "libzmq*.dll" -File -ErrorAction SilentlyContinue | Select-Object -First 1) -or
                  [bool](Get-ChildItem -Path $BinDir -Filter "zmq*.dll" -File -ErrorAction SilentlyContinue | Select-Object -First 1)
    $HasUv      = (Test-Path (Join-Path $BinDir "uv.dll")) -or
                  [bool](Get-ChildItem -Path $BinDir -Filter "libuv*.dll" -File -ErrorAction SilentlyContinue | Select-Object -First 1)
    $HasCrypto  = [bool](Get-ChildItem -Path $BinDir -Filter "libcrypto*.dll" -File -ErrorAction SilentlyContinue | Select-Object -First 1)

    if (-not ($HasXeus -and $HasXeusZmq -and $HasAnyZmq -and $HasUv)) {
        Write-Host "  [WARN] Missing xeus runtime DLLs in $BinDir :" -ForegroundColor Yellow
        if (-not $HasXeus)    { Write-Host "         - xeus.dll / libxeus.dll" }
        if (-not $HasXeusZmq) { Write-Host "         - xeus-zmq.dll / libxeus-zmq.dll" }
        if (-not $HasAnyZmq)  { Write-Host "         - libzmq*.dll / zmq*.dll" }
        if (-not $HasUv)      { Write-Host "         - uv.dll / libuv*.dll  (libuv -- required by xeus-zmq 4.x)" }
        Write-Host "         eta_jupyter will fail to start with STATUS_DLL_NOT_FOUND."
        Write-Host "         Rebuild from source (this bundle is missing required runtime DLLs)."
    }
    if (-not $HasCrypto) {
        Write-Host "  [WARN] libcrypto*.dll not found in $BinDir -- this is only required when libzmq/xeus-zmq is built with OpenSSL/CURVE support." -ForegroundColor Yellow
    }

    Write-Host "  Installing Eta kernelspec (--user)..."
    try {
        & $EtaJupyterExe --install --user
        if ($LASTEXITCODE -ne 0) {
            throw "eta_jupyter exited with code $LASTEXITCODE"
        }
        Write-Host "  [OK] Kernel installed."
    } catch {
        Write-Host "  [WARN] Kernel auto-install failed: $($_.Exception.Message)"
        if ($LASTEXITCODE -eq -1073741515) {
            Write-Host "         Exit code -1073741515 (0xC0000135) = STATUS_DLL_NOT_FOUND." -ForegroundColor Yellow
            Write-Host "         eta_jupyter.exe is missing one or more required DLLs."
            Write-Host "         Required: xeus / libxeus, xeus-zmq / libxeus-zmq, libzmq*.dll / zmq*.dll, uv.dll / libuv*.dll"
            Write-Host "         Optional (build-dependent): libcrypto*.dll"
        }
        Write-Host "    Run manually: `"$EtaJupyterExe`" --install --user"
    }
    $JupyterCmd = Get-Command jupyter -ErrorAction SilentlyContinue
    if (-not $JupyterCmd) {
        Write-Host "    python -m pip install jupyterlab"
    }
    Write-Host "    jupyter lab"
} else {
    Write-Host "    eta_jupyter.exe not found in $BinDir; kernel install unavailable."
}

# -- 5. CUDA libtorch for std.torch ------------------------------------------
Invoke-CudaStep

Write-Host ""
Write-Host "[OK] Done! Open a new terminal and try:" -ForegroundColor Green
Write-Host ""
Write-Host "    eta --help"
Write-Host "    etai --help"
Write-Host "    eta_repl"
Write-Host ""
