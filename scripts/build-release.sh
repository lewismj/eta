#!/usr/bin/env bash
# ──────────────────────────────────────────────────────────────────────
# build-release.sh — Build an Eta release bundle on Linux / macOS / WSL
#
# Usage:
#   ./scripts/build-release.sh                          # auto version + dir
#   ./scripts/build-release.sh -v v0.3.0                # explicit version
#   ./scripts/build-release.sh --torch-backend cu126    # CUDA libtorch
#   ./scripts/build-release.sh /opt/eta                 # explicit dir
#   ./scripts/build-release.sh -v v0.3.0 /opt/eta      # both
#
# Everything is built (there are no optional parts) and every test runs
# (ctest) before anything is packaged; a failing test stops the release.
#
# The bundle directory is named  eta-<version>-<platform>  by default
# so that different releases can live side-by-side.
#
# Prerequisites:
#   - CMake ≥ 3.28
#   - C++23 compiler (Clang 17+ or GCC 13+)
#   - Boost ≥ 1.88 (unit_test_framework)
#   - Node.js ≥ 18, npm
# ──────────────────────────────────────────────────────────────────────
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
BUILD_DIR="${PROJECT_ROOT}/build-release"

# ── Argument handling ─────────────────────────────────────────────────
VERSION=""
INSTALL_DIR=""
TORCH_BACKEND="cpu"

while [ $# -gt 0 ]; do
    case "$1" in
        -v|--version) VERSION="$2"; shift 2 ;;
        --torch-backend) TORCH_BACKEND="$2"; shift 2 ;;
        -h|--help)
            echo "Usage: $0 [-v VERSION] [--torch-backend BACKEND] [install-dir]"
            echo ""
            echo "  -v, --version TAG       Version tag (e.g. v0.3.0)."
            echo "                          Auto-detected from git / CMakeLists.txt."
            echo "  --torch-backend BACK    libtorch backend (auto-downloaded if not installed):"
            echo "                          cpu (default), cu126, cu128, or cu130."
            echo "                          CUDA variants need an NVIDIA driver ≥ that CUDA"
            echo "                          version but do NOT need the CUDA toolkit."
            echo "  install-dir             Directory for the bundle."
            echo "                          Defaults to dist/eta-<version>-<platform>."
            exit 0 ;;
        *) INSTALL_DIR="$1"; shift ;;
    esac
done

# ── Detect platform ──────────────────────────────────────────────────
ARCH="$(uname -m)"
case "$(uname -s)" in
    Linux*)  PLATFORM="linux-${ARCH}" ;;
    Darwin*) PLATFORM="macos-${ARCH}" ;;
    *)       PLATFORM="unknown-${ARCH}" ;;
esac

# ── Resolve version tag ──────────────────────────────────────────────
if [ -z "$VERSION" ]; then
    VERSION="$(git -C "$PROJECT_ROOT" describe --tags --abbrev=0 2>/dev/null || true)"
fi
if [ -z "$VERSION" ]; then
    VERSION="$(sed -n 's/.*project\s*(\s*eta\s\+VERSION\s\+\([0-9.]*\).*/\1/p' "$PROJECT_ROOT/CMakeLists.txt" 2>/dev/null || true)"
fi
if [ -z "$VERSION" ]; then
    VERSION="unknown"
fi

# ── Resolve install dir ──────────────────────────────────────────────
if [ -z "$INSTALL_DIR" ]; then
    INSTALL_DIR="${PROJECT_ROOT}/dist/eta-${VERSION}-${PLATFORM}"
fi
PREFIX="$(mkdir -p "$INSTALL_DIR" && cd "$INSTALL_DIR" && pwd)"

JOBS="$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)"

echo "╔══════════════════════════════════════════════════════════════╗"
echo "║  Eta Release Build                                         ║"
echo "╠══════════════════════════════════════════════════════════════╣"
echo "║  Version  : ${VERSION}"
echo "║  Platform : ${PLATFORM}"
echo "║  Install  : ${PREFIX}"
echo "║  Jobs     : ${JOBS}"
echo "║  Torch    : ${TORCH_BACKEND}"
echo "╚══════════════════════════════════════════════════════════════╝"
echo

# ── 1. Configure ─────────────────────────────────────────────────────
echo "▸ [1/7] Configuring CMake (Release)..."
cmake -B "$BUILD_DIR" \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_INSTALL_PREFIX="$PREFIX" \
      -DETA_TORCH_BACKEND="${TORCH_BACKEND}" \
      "$PROJECT_ROOT"

# ── 2. Build ─────────────────────────────────────────────────────────
echo "▸ [2/7] Building (${JOBS} parallel jobs)..."
cmake --build "$BUILD_DIR" -j"$JOBS"

# ── 3. Test: every test, no exclusions ───────────────────────────────
# The std.ui screenshot tests need Microsoft Edge (Playwright's msedge).
echo "▸ [3/7] Running every test (ctest)..."
ctest --test-dir "$BUILD_DIR" --output-on-failure

# ── 4. Install binaries + stdlib ─────────────────────────────────────
echo "▸ [4/7] Installing to ${PREFIX}..."
cmake --install "$BUILD_DIR"

echo "  Running bundle checker..."
bash "${PROJECT_ROOT}/scripts/check-unix-bundle.sh" --prefix "$PREFIX"

# Copy source package trees into the bundle so package manifests/modules are
# available out of the box (not only stdlib-native metadata from install()).
if [ -d "${PROJECT_ROOT}/packages" ]; then
    echo "  Copying packages/ tree..."
    mkdir -p "${PREFIX}/packages"
    cp -a "${PROJECT_ROOT}/packages/." "${PREFIX}/packages/"
    find "${PREFIX}/packages" -type d \( -name __pycache__ -o -name .ipynb_checkpoints -o -name .git \) -prune -exec rm -rf {} +
fi

# Verify the native sidecar packages (LightGBM, DuckDB, HTTP): each manifest
# and its library for this host.
echo "  Verifying native sidecar packages..."
case "$(uname -s):$(uname -m)" in
    Linux:aarch64|Linux:arm64)   arch_dir=arm64; lib_ext=so ;;
    Darwin:arm64|Darwin:aarch64) arch_dir=arm64; lib_ext=dylib ;;
    Darwin:x86_64)               arch_dir=amd64; lib_ext=dylib ;;
    *)                           arch_dir=amd64; lib_ext=so ;;
esac
for pkg in ml/native/lightgbm:eta_lightgbm db/native/duckdb:eta_duckdb net/native/http:eta_http; do
    dir="${pkg%%:*}"; lib="${pkg##*:}"
    for f in "${PREFIX}/packages/${dir}/eta.toml" "${PREFIX}/packages/${dir}/libs/${arch_dir}/lib${lib}.${lib_ext}"; do
        if [ ! -f "$f" ]; then
            echo "error: missing required native sidecar package file after install: $f" >&2
            exit 1
        fi
    done
done

# Keep Jupyter kernelspec logos next to eta_jupyter so `eta_jupyter --install`
# can copy them on target machines (without source-tree paths).
JUPYTER_RES_SRC="${PROJECT_ROOT}/eta/tools/jupyter/resources"
if [ -d "$JUPYTER_RES_SRC" ]; then
    mkdir -p "${PREFIX}/bin/resources"
    cp -f "${JUPYTER_RES_SRC}/logo-32x32.png" "${PREFIX}/bin/resources/" 2>/dev/null || true
    cp -f "${JUPYTER_RES_SRC}/logo-64x64.png" "${PREFIX}/bin/resources/" 2>/dev/null || true
fi

# ── 5. Build VS Code extension ───────────────────────────────────────
VSCODE_SRC="${PROJECT_ROOT}/editors/vscode"
EDITORS_DIR="${PREFIX}/editors"

# Derive semver from VERSION (strip leading 'v'), or fall back to "latest"
SEMVER="${VERSION#v}"
if echo "$SEMVER" | grep -qE '^[0-9]+\.[0-9]+\.[0-9]+'; then
    VSIX_LABEL="$SEMVER"
else
    VSIX_LABEL="latest"
fi
VSIX_DEST="${EDITORS_DIR}/eta-lang-${VSIX_LABEL}.vsix"

echo "▸ [5/7] Building VS Code extension (${VSIX_LABEL})..."
mkdir -p "$EDITORS_DIR"
(
    cd "$VSCODE_SRC"
    npm ci --silent
    npm run bundle
    if [ "$VSIX_LABEL" != "latest" ]; then
        npm version "$VSIX_LABEL" --no-git-tag-version --allow-same-version
    fi
    npx @vscode/vsce package -o "$VSIX_DEST" --skip-license
)

# ── 6. Copy helpers + docs ───────────────────────────────────────────
echo "▸ [6/7] Copying install script, docs, cookbook and demos..."
[ -f "$PROJECT_ROOT/scripts/install.sh" ]  && cp "$PROJECT_ROOT/scripts/install.sh" "$PREFIX/" && chmod +x "$PREFIX/install.sh"
[ -f "$PROJECT_ROOT/docs/quickstart.md" ]  && cp "$PROJECT_ROOT/docs/quickstart.md" "$PREFIX/"

# Copy cookbook/
# CMake's `install(DIRECTORY cookbook/ ...)` rule already copies the
# *.eta / *.ipynb / *.md files into $PREFIX/cookbook. Mirror those
# patterns here as a belt-and-braces fallback so the bundle always
# ships the notebooks (cookbook/notebooks/*.ipynb) referenced from
# README.md / TLDR.md / docs/. We deliberately exclude build artefacts
# (*.etac) and Python/Jupyter junk (__pycache__, .ipynb_checkpoints).
if [ -d "$PROJECT_ROOT/cookbook" ]; then
    echo "  Copying cookbook (*.eta, *.ipynb, *.md)..."
    mkdir -p "$PREFIX/cookbook"
    (
        cd "$PROJECT_ROOT/cookbook"
        find . \
            \( -name __pycache__ -o -name .ipynb_checkpoints \) -prune -o \
            -type f \( -name '*.eta' -o -name '*.ipynb' -o -name '*.md' \) -print
    ) | while IFS= read -r rel; do
        rel="${rel#./}"
        dest_dir="$PREFIX/cookbook/$(dirname "$rel")"
        mkdir -p "$dest_dir"
        cp "$PROJECT_ROOT/cookbook/$rel" "$dest_dir/"
    done
fi

# Copy demo/
# Showcase apps are plain Eta packages (eta.toml + src/ + docs/ + tests/),
# run with `eta run` in their folder; nothing in them is built. Ship the
# sources, help pages, manifests and data, never the per-package .eta/
# build cache.
if [ -d "$PROJECT_ROOT/demo" ]; then
    echo "  Copying demos (*.eta, *.md, *.toml, *.lock, *.csv)..."
    mkdir -p "$PREFIX/demo"
    (
        cd "$PROJECT_ROOT/demo"
        find . \
            \( -name .eta -o -name __pycache__ -o -name .ipynb_checkpoints \) -prune -o \
            -type f \( -name '*.eta' -o -name '*.md' -o -name '*.toml' -o -name '*.lock' -o -name '*.csv' \) -print
    ) | while IFS= read -r rel; do
        rel="${rel#./}"
        dest_dir="$PREFIX/demo/$(dirname "$rel")"
        mkdir -p "$dest_dir"
        cp "$PROJECT_ROOT/demo/$rel" "$dest_dir/"
    done
fi

# Make binaries executable
chmod +x "$PREFIX/bin/"* 2>/dev/null || true

# ── 6b. Prune to minimal Linux/macOS layout ──────────────────────────
# Keep only:  bin/  editors/  stdlib/  packages/  cookbook/  demo/  lib/  (lib/ holds libtorch .so's
# when torch is enabled — RPATH is set to $ORIGIN/../lib).  Within lib/
# we further drop CMake config packages and pkgconfig files which are
# build-time artifacts not needed at runtime.
echo "  Pruning non-essential install directories..."
for d in "$PREFIX"/*/; do
    name="$(basename "$d")"
    case "$name" in
        bin|editors|stdlib|packages|cookbook|demo|lib) ;;
        *) echo "    - removing ${name}/"; rm -rf "$d" ;;
    esac
done
if [ -d "$PREFIX/lib" ]; then
    rm -rf "$PREFIX/lib/cmake" "$PREFIX/lib/pkgconfig" 2>/dev/null || true
    # If lib/ ended up empty (no torch), drop it.
    rmdir "$PREFIX/lib" 2>/dev/null || true
fi

# ── 7. Create archive ────────────────────────────────────────────────
BUNDLE_NAME="$(basename "$PREFIX")"
ARCHIVE_PATH="$(dirname "$PREFIX")/${BUNDLE_NAME}.tar.gz"

echo "▸ [7/7] Creating archive ${BUNDLE_NAME}.tar.gz..."
tar -czf "$ARCHIVE_PATH" -C "$(dirname "$PREFIX")" "$BUNDLE_NAME"

# ── 7b. Eta SDK archive ──────────────────────────────────────────────
# eta_core, its headers and EtaConfig.cmake, for building sidecar packages
# (eta-packages). Its top folder has the bundle's name, so unpacking it where
# the bundle was unpacked adds include/ and lib/ to the bundle, and
# install.sh copies them with the rest.
SDK_NAME="${BUNDLE_NAME/#eta-/eta-sdk-}"
SDK_STAGE_ROOT="$(dirname "$PREFIX")/sdk-stage"
SDK_ARCHIVE="$(dirname "$PREFIX")/${SDK_NAME}.tar.gz"
echo "▸ Creating SDK archive ${SDK_NAME}.tar.gz..."
rm -rf "${SDK_STAGE_ROOT}/${BUNDLE_NAME}"
cmake --install "$BUILD_DIR" --component eta_sdk --prefix "${SDK_STAGE_ROOT}/${BUNDLE_NAME}"
tar -czf "$SDK_ARCHIVE" -C "$SDK_STAGE_ROOT" "$BUNDLE_NAME"

# ── Done ─────────────────────────────────────────────────────────────
echo
echo "════════════════════════════════════════════════════════════════"
echo "✓ Release bundle ready!"
echo ""
echo "  Directory : ${PREFIX}"
echo "  Archive   : ${ARCHIVE_PATH}"
echo "  SDK       : ${SDK_ARCHIVE}"
echo ""
echo "  To install on a target machine:"
echo "    tar xzf $(basename "$ARCHIVE_PATH")"
echo "    cd ${BUNDLE_NAME}"
echo "    ./install.sh"
echo "════════════════════════════════════════════════════════════════"
