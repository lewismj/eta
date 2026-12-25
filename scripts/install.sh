#!/usr/bin/env bash
# ──────────────────────────────────────────────────────────────────────
# install.sh — Install Eta from an extracted release bundle.
#
# Usage (from inside the extracted bundle):
#   ./install.sh                     # install in-place (adds THIS dir to PATH)
#   ./install.sh /usr/local          # copies bin/ + stdlib/ to /usr/local
#   ./install.sh ~/.local            # copies to ~/.local/bin, ~/.local/stdlib
#   ./install.sh --cuda              # also download the CUDA libtorch (2 to 3 GB) the
#                                    # driver supports, without asking
#   ./install.sh --cuda-build=cu128  # that CUDA build (cu126, cu128, cu130); implies --cuda
#   ./install.sh --no-cuda           # do not offer the CUDA libtorch
#   ./install.sh --cuda-only         # only the CUDA libtorch step: detect, ask, download;
#                                    # nothing else is installed or changed
#
# When called with no argument, the bundle directory itself is used;
# bin/ is added to PATH and ETA_MODULE_PATH is set in your shell rc.
#
# When called with a <prefix>, files are copied:
#   <prefix>/bin/         ← eta, etac, etai, eta_test, eta_repl, eta_lsp, eta_dap, eta_jupyter
#   <prefix>/stdlib/      ← std/*.eta and std/*.etac
#   <prefix>/editors/     ← VS Code extension (optional)
# ──────────────────────────────────────────────────────────────────────
set -euo pipefail

BUNDLE_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# The libtorch the bundle's sidecars are built against (build-release checks
# it against the build). std.torch uses the CUDA build of the same version
# when it finds one in ~/.eta/torch/<version>-cuda.
TORCH_VERSION="2.11.0"
# Its CUDA builds and the CUDA version each needs from the driver, newest first.
TORCH_CUDA_BUILDS="cu130:13.0 cu128:12.8 cu126:12.6"
# SHA-256 of each Linux CUDA zip, pinned for a release; empty prints the digest instead.
torch_cuda_sha256() {
    case "$1" in
        cu130) echo "a163eff74ffc1eaf3827e808c8bad3a88338ca68b5733d0974c1cbc9bc033295" ;;
        cu128) echo "e4732501926848c1fdec7411bf78952cd60b353ed990439eefacfebd34bc1351" ;;
        cu126) echo "299c093de374ee600a7450d3b03eaf438f838c2ccaaabbeb65e94ee107830656" ;;
    esac
}

# ── Parse argument ────────────────────────────────────────────────────
TARGET=""
CUDA_CHOICE="ask"
CUDA_BUILD=""
CUDA_ONLY="no"
for arg in "$@"; do
    case "$arg" in
        --cuda)    CUDA_CHOICE="yes" ;;
        --cuda-build=cu126|--cuda-build=cu128|--cuda-build=cu130)
                   CUDA_BUILD="${arg#--cuda-build=}"; CUDA_CHOICE="yes" ;;
        --cuda-build=*) echo "error: --cuda-build takes cu126, cu128 or cu130" >&2; exit 1 ;;
        --no-cuda) CUDA_CHOICE="no" ;;
        --cuda-only) CUDA_ONLY="yes" ;;
        -*)        echo "error: unknown option: $arg" >&2; exit 1 ;;
        *)         TARGET="$arg" ;;
    esac
done

# ── The CUDA libtorch for std.torch (step 5, or alone with --cuda-only) ──
# ── 5. CUDA libtorch for std.torch ───────────────────────────────────
# The bundle carries the CPU libtorch. With an NVIDIA driver, offer the CUDA
# build of the same version from download.pytorch.org that the driver runs:
# nvidia-smi gives the newest CUDA version it supports. 2 to 3 GB, about
# twice that unpacked; needs curl and unzip. A CUDA toolkit is not needed:
# the zip carries its own CUDA runtime. To remove it, delete ~/.eta/torch.
has_nvidia_driver() {
    [ -e /proc/driver/nvidia/version ] || [ -e /usr/lib/wsl/lib/libcuda.so.1 ] \
        || { command -v ldconfig >/dev/null 2>&1 && ldconfig -p 2>/dev/null | grep -q 'libcuda\.so\.1'; }
}

# The newest CUDA version the driver supports, from nvidia-smi, or nothing.
driver_cuda_version() {
    local smi=""
    if command -v nvidia-smi >/dev/null 2>&1; then smi="nvidia-smi"
    elif [ -x /usr/lib/wsl/lib/nvidia-smi ]; then smi="/usr/lib/wsl/lib/nvidia-smi"
    fi
    [ -n "$smi" ] || return 0
    { "$smi" 2>/dev/null || true; } | sed -n 's/.*CUDA Version: *\([0-9][0-9]*\.[0-9][0-9]*\).*/\1/p' | head -n 1
}

# "12.6" as 1206, to compare.
cuda_number() { echo $(( ${1%%.*} * 100 + ${1#*.} )); }

# The CUDA version build $1 needs.
cuda_build_needs() {
    local entry
    for entry in $TORCH_CUDA_BUILDS; do
        [ "${entry%%:*}" = "$1" ] && { echo "${entry#*:}"; return 0; }
    done
    return 0
}

# The newest CUDA build of libtorch that runs on a driver for CUDA $1, or nothing.
select_cuda_build() {
    local entry
    for entry in $TORCH_CUDA_BUILDS; do
        if [ "$(cuda_number "$1")" -ge "$(cuda_number "${entry#*:}")" ]; then
            echo "${entry%%:*}"
            return 0
        fi
    done
}

cuda_libtorch_url() {
    echo "https://download.pytorch.org/libtorch/$1/libtorch-shared-with-deps-${TORCH_VERSION}%2B$1.zip"
}

# The download's size, as "2.7 GB", or nothing when the server does not say.
download_size() {
    command -v curl >/dev/null 2>&1 || return 0
    { curl -sIL "$1" 2>/dev/null || true; } | tr -d '\r' \
        | sed -n 's/^[Cc]ontent-[Ll]ength: *\([0-9][0-9]*\)$/\1/p' | tail -n 1 \
        | awk '$1 > 0 { printf "%.1f GB", $1 / 1e9 }'
}

sha256_of() {
    if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | cut -d' ' -f1
    else shasum -a 256 "$1" | cut -d' ' -f1; fi
}

# A subshell, so a failure ends only this step. Called on the left of ||,
# where set -e does not apply, so each step exits on failure itself.
install_cuda_libtorch() (
    build="$1"
    root="$HOME/.eta/torch/${TORCH_VERSION}-cuda"
    want="${TORCH_VERSION}+${build}"
    if [ -f "$root/lib/libtorch_cuda.so" ] && [ -f "$root/build-version" ] \
        && [ "$(tr -d ' \r\n' < "$root/build-version")" = "$want" ]; then
        echo "  libtorch $want is already installed in $root"
        exit 0
    fi
    for tool in curl unzip; do
        command -v "$tool" >/dev/null 2>&1 || { echo "  ✗ $tool not found; install it and run ./install.sh --cuda-only" >&2; exit 1; }
    done
    url="$(cuda_libtorch_url "$build")"
    sha256="$(torch_cuda_sha256 "$build")"
    zip="$root.zip.partial"
    staging="$root.partial"
    mkdir -p "$(dirname "$root")" || exit 1

    echo "  Downloading $url"
    curl -fL --retry 3 -o "$zip" "$url" || { echo "  ✗ the download failed" >&2; exit 1; }
    digest="$(sha256_of "$zip")" || exit 1
    if [ -n "$sha256" ] && [ "$digest" != "$sha256" ]; then
        rm -f "$zip"
        echo "  ✗ SHA-256 mismatch: got $digest, expected $sha256" >&2
        exit 1
    fi
    [ -n "$sha256" ] || echo "  SHA-256 $digest (this installer pins none)"

    echo "  Unpacking..."
    rm -rf "$staging"
    mkdir -p "$staging" || exit 1
    unzip -q "$zip" -d "$staging" || { echo "  ✗ unpacking failed" >&2; exit 1; }
    [ -f "$staging/libtorch/lib/libtorch_cuda.so" ] || { echo "  ✗ the zip has no libtorch/lib/libtorch_cuda.so" >&2; exit 1; }
    # libtorch's zips carry build-version ("2.11.0+cu126"); this check and
    # std.torch's messages read it, so make sure it is there.
    [ -f "$staging/libtorch/build-version" ] || echo "$want" > "$staging/libtorch/build-version"
    rm -rf "$root"
    mv "$staging/libtorch" "$root" || exit 1
    rm -rf "$staging" "$zip"
    echo "  Installed libtorch $want in $root"
)

# Step 5: say what the driver supports, ask (unless --cuda or --cuda-build), install.
cuda_step() {
    local build="" want_cuda="no" driver_cuda="" size="" answer="" oldest=""
    echo
    if [ "$CUDA_CHOICE" = "no" ]; then
        echo "▸ CUDA libtorch: skipped (--no-cuda). Later: ./install.sh --cuda-only"
    elif ! has_nvidia_driver && [ "$CUDA_CHOICE" != "yes" ]; then
        echo "▸ No NVIDIA driver found — std.torch runs on the CPU."
    else
        driver_cuda=""
        if has_nvidia_driver; then driver_cuda="$(driver_cuda_version)"; fi
        if ! has_nvidia_driver; then
            echo "▸ No NVIDIA driver found; installing a CUDA libtorch anyway, as asked."
        elif [ -n "$driver_cuda" ]; then
            echo "▸ An NVIDIA driver for CUDA ${driver_cuda} is installed."
        else
            echo "▸ An NVIDIA driver is installed, but nvidia-smi did not give its CUDA version."
        fi
        if [ -n "${CUDA_HOME:-}" ] || [ -d /usr/local/cuda ]; then
            echo "  CUDA toolkit in ${CUDA_HOME:-/usr/local/cuda}: not used; libtorch carries its own CUDA runtime."
        fi
        if [ -n "$CUDA_BUILD" ]; then
            build="$CUDA_BUILD"
            if [ -n "$driver_cuda" ] \
                && [ "$(cuda_number "$(cuda_build_needs "$build")")" -gt "$(cuda_number "$driver_cuda")" ]; then
                echo "  ! $build needs a driver for CUDA $(cuda_build_needs "$build"); CUDA will not start until the driver is updated."
            fi
        elif [ -n "$driver_cuda" ]; then
            build="$(select_cuda_build "$driver_cuda")"
            if [ -z "$build" ]; then
                oldest="${TORCH_CUDA_BUILDS##*:}"
                echo "  No CUDA build of libtorch ${TORCH_VERSION} runs on it (the oldest needs CUDA ${oldest})."
                echo "  Update the NVIDIA driver, then run ./install.sh --cuda-only. std.torch runs on the CPU."
            fi
        else
            echo "  Choose a build with ./install.sh --cuda-build=cu126, cu128 or cu130 (each needs a"
            echo "  driver for that CUDA version). std.torch runs on the CPU."
        fi
        if [ -n "$build" ]; then
            size="$(download_size "$(cuda_libtorch_url "$build")")"
            [ -n "$size" ] || size="2 to 3 GB"
            if [ "$CUDA_CHOICE" = "yes" ]; then
                want_cuda="yes"
            else
                echo "  std.torch can use the GPU with libtorch ${TORCH_VERSION}+${build} (${size} download)."
                answer=""
                if [ -t 0 ]; then read -r -p "  Download it now? [y/N] " answer || answer=""; fi
                case "$answer" in
                    y|Y|yes|YES) want_cuda="yes" ;;
                    *) echo "  Skipped. Later: ./install.sh --cuda-only" ;;
                esac
            fi
        fi
    fi
    if [ "$want_cuda" = "yes" ]; then
        echo "▸ CUDA libtorch ${TORCH_VERSION}+${build} for std.torch..."
        install_cuda_libtorch "$build" || echo "  ✗ CUDA libtorch not installed; std.torch runs on the CPU. Run ./install.sh --cuda-only to try again."
    fi
}

if [ "$CUDA_ONLY" = "yes" ]; then
    cuda_step
    exit 0
fi

# ── If a target prefix was given, copy files there first ──────────────
if [ -n "$TARGET" ]; then
    echo "▸ Copying files to ${TARGET}..."
    mkdir -p "$TARGET/bin" "$TARGET/stdlib"
    cp -f "$BUNDLE_DIR/bin/"*           "$TARGET/bin/"        2>/dev/null || true
    cp -Rf "$BUNDLE_DIR/stdlib/."       "$TARGET/stdlib/"     2>/dev/null || true
    if [ -d "$BUNDLE_DIR/lib" ]; then
        mkdir -p "$TARGET/lib"
        cp -rf "$BUNDLE_DIR/lib/"*      "$TARGET/lib/"        2>/dev/null || true
    fi
    # The Eta SDK (eta-sdk-<version> archive, unpacked into the bundle).
    if [ -d "$BUNDLE_DIR/include" ]; then
        mkdir -p "$TARGET/include"
        cp -rf "$BUNDLE_DIR/include/"*  "$TARGET/include/"    2>/dev/null || true
    fi
    if [ -d "$BUNDLE_DIR/editors" ]; then
        mkdir -p "$TARGET/editors"
        cp -rf "$BUNDLE_DIR/editors/"*  "$TARGET/editors/"    2>/dev/null || true
    fi
    chmod +x "$TARGET/bin/"* 2>/dev/null || true
    # Eta before 0.4.0 bundled DuckDB, LightGBM and HTTP here. Those builds
    # are for the old version, and an install still loads what is in it.
    if [ -d "$TARGET/packages" ]; then
        echo "warning: $TARGET/packages is left from an Eta install before 0.4.0." >&2
        echo "         Delete it, and add DuckDB, LightGBM or HTTP to your projects as" >&2
        echo "         dependencies from https://github.com/lewismj/eta-packages." >&2
    fi
    BIN_DIR="$(cd "$TARGET/bin" && pwd)"
    STDLIB_DIR="$(cd "$TARGET/stdlib" && pwd)"
    EDITORS_DIR="$TARGET/editors"
else
    BIN_DIR="${BUNDLE_DIR}/bin"
    STDLIB_DIR="${BUNDLE_DIR}/stdlib"
    EDITORS_DIR="${BUNDLE_DIR}/editors"
fi

MODULE_PATH="${STDLIB_DIR}"

# Resolve the VS Code extension. The build-release script produces a
# versioned filename like `eta-lang-0.3.0.vsix`; older bundles used the
# unversioned `eta-lang.vsix`. Accept either, preferring the versioned
# (most-recent) match if multiple are present.
VSIX_PATH=""
if [ -d "$EDITORS_DIR" ]; then
    # shellcheck disable=SC2012
    VSIX_PATH="$(ls -t "$EDITORS_DIR"/eta-lang-*.vsix 2>/dev/null | head -n 1)"
    if [ -z "$VSIX_PATH" ] && [ -f "$EDITORS_DIR/eta-lang.vsix" ]; then
        VSIX_PATH="$EDITORS_DIR/eta-lang.vsix"
    fi
fi

echo "╔══════════════════════════════════════════════════════════════╗"
echo "║  Eta Installer                                             ║"
echo "╚══════════════════════════════════════════════════════════════╝"
echo
echo "  bin     : ${BIN_DIR}"
echo "  stdlib  : ${STDLIB_DIR}"
echo

# ── 1. Detect shell config ───────────────────────────────────────────
SHELL_NAME="$(basename "${SHELL:-/bin/bash}")"
case "$SHELL_NAME" in
    zsh)  RC_FILE="$HOME/.zshrc" ;;
    fish) RC_FILE="$HOME/.config/fish/config.fish" ;;
    *)    RC_FILE="$HOME/.bashrc" ;;
esac

# ── 2. Add to PATH + ETA_MODULE_PATH ─────────────────────────────────
MARKER_BEGIN="# >>> eta >>>"
MARKER_END="# <<< eta <<<"
if grep -q "$MARKER_BEGIN" "$RC_FILE" 2>/dev/null; then
    echo "▸ Updating Eta PATH entry in ${RC_FILE}..."
    # Remove the old marker block (everything between >>> eta >>> and <<< eta <<<)
    sed -i.bak "/$MARKER_BEGIN/,/$MARKER_END/d" "$RC_FILE"
    rm -f "${RC_FILE}.bak"
else
    echo "▸ Adding Eta to PATH in ${RC_FILE}..."
fi
{
    echo ""
    echo "$MARKER_BEGIN"
    echo "export PATH=\"${BIN_DIR}:\$PATH\""
    echo "export ETA_MODULE_PATH=\"${MODULE_PATH}\""
    echo "$MARKER_END"
} >> "$RC_FILE"
echo "  ✓ Done."

# ── 3. Install VS Code extension ─────────────────────────────────────
if command -v code &>/dev/null && [ -f "$VSIX_PATH" ]; then
    echo "▸ Installing VS Code extension..."
    code --install-extension "$VSIX_PATH" --force
    echo "  ✓ VS Code extension installed."
elif [ ! -f "$VSIX_PATH" ]; then
    echo "▸ VS Code extension not in bundle — skipping."
    echo "    Set eta.lsp.serverPath in VS Code settings to:"
    echo "    ${BIN_DIR}/eta_lsp"
    echo "    Set eta.dap.executablePath in VS Code settings to:"
    echo "    ${BIN_DIR}/eta_dap"
else
    echo "▸ 'code' not on PATH — skipping VS Code extension install."
    echo "    To install manually: code --install-extension \"${VSIX_PATH}\" --force"
fi

# ── 4. Smoke test ─────────────────────────────────────────────────────
echo
echo "▸ Verifying..."
for bin in eta etac etai eta_test eta_repl eta_lsp eta_dap eta_jupyter; do
    p="${BIN_DIR}/${bin}"
    if [ -x "$p" ]; then
        echo "  ✓ ${bin}"
    else
        echo "  ✗ ${bin} — not found or not executable"
    fi
done
if [ -f "${STDLIB_DIR}/std/core.eta" ] && [ -f "${STDLIB_DIR}/std/core.etac" ] \
   && [ -f "${STDLIB_DIR}/std/jupyter.eta" ] && [ -f "${STDLIB_DIR}/std/jupyter.etac" ]; then
    echo "  ✓ stdlib/std/{core,jupyter}.{eta,etac}"
else
    echo "  ✗ stdlib/std/{core,jupyter}.{eta,etac} — missing source and/or bytecode artifact"
fi

echo
echo "▸ Jupyter kernel setup:"
if [ -x "${BIN_DIR}/eta_jupyter" ]; then
    # Sanity-check that the xeus shared libraries shipped alongside the
    # executable.  Without them, eta_jupyter fails to start with
    # "error while loading shared libraries: libxeus.so.N: cannot open
    # shared object file: No such file or directory".
    case "$(uname -s)" in
        Darwin*) _libext="dylib" ;;
        *)       _libext="so"    ;;
    esac
    LIB_DIR="$(dirname "$BIN_DIR")/lib"
    _missing=""
    ls "${LIB_DIR}/"libxeus.*"${_libext}"*     >/dev/null 2>&1 || _missing="${_missing} libxeus.${_libext}"
    ls "${LIB_DIR}/"libxeus-zmq.*"${_libext}"* >/dev/null 2>&1 || _missing="${_missing} libxeus-zmq.${_libext}"
    ls "${LIB_DIR}/"libzmq.*"${_libext}"*      >/dev/null 2>&1 || _missing="${_missing} libzmq.${_libext}"
    if [ -n "$_missing" ]; then
        echo "  [WARN] Missing xeus runtime libraries in ${LIB_DIR} :"
        for m in $_missing; do echo "         - $m"; done
        echo "         eta_jupyter will fail to start with:"
        echo "         'error while loading shared libraries'"
        echo "         Rebuild from source (this bundle is missing required runtime libs)."
    fi
    unset _libext _missing LIB_DIR

    echo "▸ Installing Eta kernelspec (--user)..."
    if "${BIN_DIR}/eta_jupyter" --install --user; then
        echo "  ✓ Kernel installed."
    else
        echo "  ✗ Kernel auto-install failed."
        echo "    Run manually: \"${BIN_DIR}/eta_jupyter\" --install --user"
    fi
    if ! command -v jupyter &>/dev/null; then
        echo "    python -m pip install jupyterlab"
    fi
    echo "    jupyter lab"
else
    echo "    eta_jupyter not found in ${BIN_DIR}; kernel install unavailable."
fi

# ── 5. CUDA libtorch for std.torch ───────────────────────────────────
cuda_step

# ── Done ──────────────────────────────────────────────────────────────
echo
echo "✓ Done!  Open a new terminal (or run: source ${RC_FILE}) then try:"
echo ""
echo "    eta --help"
echo "    etai --help"
echo "    eta_repl"
echo ""
