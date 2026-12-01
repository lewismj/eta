#!/usr/bin/env bash
# ──────────────────────────────────────────────────────────────────────
# build-release.sh — Build an Eta release bundle on Linux / macOS / WSL
#
# Usage:
#   ./scripts/build-release.sh                          # auto version + dir
#   ./scripts/build-release.sh -v v0.3.0                # explicit version
#   ETA_INCLUDE_HTTP=1 ./scripts/build-release.sh       # require eta-http artifact
#   ./scripts/build-release.sh /opt/eta                 # explicit dir
#   ./scripts/build-release.sh -v v0.3.0 /opt/eta      # both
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
ENABLE_TORCH=0
TORCH_BACKEND="cpu"
INCLUDE_HTTP="${ETA_INCLUDE_HTTP:-0}"

while [ $# -gt 0 ]; do
    case "$1" in
        -v|--version) VERSION="$2"; shift 2 ;;
        -t|--torch) ENABLE_TORCH=1; shift ;;
        --torch-backend) TORCH_BACKEND="$2"; shift 2 ;;
        --include-http) INCLUDE_HTTP=1; shift ;;
        -h|--help)
            echo "Usage: $0 [-v VERSION] [-t|--torch] [--torch-backend BACKEND] [--include-http] [install-dir]"
            echo ""
            echo "  -v, --version TAG       Version tag (e.g. v0.3.0)."
            echo "                          Auto-detected from git / CMakeLists.txt."
            echo "  -t, --torch             Enable libtorch bindings."
            echo "                          libtorch is auto-downloaded if not installed."
            echo "  --torch-backend BACK    cpu (default), cu126, cu128, or cu130."
            echo "                          CUDA variants need an NVIDIA driver ≥ that CUDA"
            echo "                          version but do NOT need the CUDA toolkit."
            echo "  --include-http          Require eta-http sidecar artifact in bundle."
            echo "                          Equivalent to ETA_INCLUDE_HTTP=1."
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
if [ "$ENABLE_TORCH" -eq 1 ]; then
echo "║  Torch    : Enabled (${TORCH_BACKEND})"
fi
echo "╚══════════════════════════════════════════════════════════════╝"
echo

# ── Build torch flags ────────────────────────────────────────────────
TORCH_FLAGS=""
if [ "$ENABLE_TORCH" -eq 1 ]; then
    TORCH_FLAGS="-DETA_BUILD_TORCH=ON -DETA_TORCH_BACKEND=${TORCH_BACKEND}"
fi

# ── 1. Configure ─────────────────────────────────────────────────────
echo "▸ [1/6] Configuring CMake (Release)..."
cmake -B "$BUILD_DIR" \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_INSTALL_PREFIX="$PREFIX" \
      $TORCH_FLAGS \
      "$PROJECT_ROOT"

# ── 2. Build ─────────────────────────────────────────────────────────
echo "▸ [2/6] Building (${JOBS} parallel jobs)..."
cmake --build "$BUILD_DIR" -j"$JOBS"

# ── 3. Install binaries + stdlib ─────────────────────────────────────
echo "▸ [3/6] Installing to ${PREFIX}..."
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

if [ "$INCLUDE_HTTP" = "1" ]; then
    echo "  Verifying optional eta-http sidecar package artifact..."
    http_manifest="${PREFIX}/packages/net/native/http/eta.toml"
    if [ ! -f "$http_manifest" ]; then
        echo "error: ETA_INCLUDE_HTTP=1 but package manifest is missing: $http_manifest" >&2
        exit 1
    fi
    case "$(uname -s):$(uname -m)" in
        Linux:aarch64|Linux:arm64)
            http_artifact="${PREFIX}/packages/net/native/http/libs/arm64/libeta_http.so"
            ;;
        Darwin:arm64|Darwin:aarch64)
            http_artifact="${PREFIX}/packages/net/native/http/libs/arm64/libeta_http.dylib"
            ;;
        Darwin:x86_64)
            http_artifact="${PREFIX}/packages/net/native/http/libs/amd64/libeta_http.dylib"
            ;;
        *)
            http_artifact="${PREFIX}/packages/net/native/http/libs/amd64/libeta_http.so"
            ;;
    esac
    if [ ! -f "$http_artifact" ]; then
        echo "error: ETA_INCLUDE_HTTP=1 but eta-http artifact is missing: $http_artifact" >&2
        exit 1
    fi
fi

# Keep Jupyter kernelspec logos next to eta_jupyter so `eta_jupyter --install`
# can copy them on target machines (without source-tree paths).
JUPYTER_RES_SRC="${PROJECT_ROOT}/eta/tools/jupyter/resources"
if [ -d "$JUPYTER_RES_SRC" ]; then
    mkdir -p "${PREFIX}/bin/resources"
    cp -f "${JUPYTER_RES_SRC}/logo-32x32.png" "${PREFIX}/bin/resources/" 2>/dev/null || true
    cp -f "${JUPYTER_RES_SRC}/logo-64x64.png" "${PREFIX}/bin/resources/" 2>/dev/null || true
fi

# ── 4. Build VS Code extension ───────────────────────────────────────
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

echo "▸ [4/6] Building VS Code extension (${VSIX_LABEL})..."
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

# ── 5. Copy helpers + docs ───────────────────────────────────────────
echo "▸ [5/6] Copying install script, docs, cookbook and demos..."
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

# ── 5b. Prune to minimal Linux/macOS layout ──────────────────────────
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

# ── 6. Create archive ────────────────────────────────────────────────
BUNDLE_NAME="$(basename "$PREFIX")"
ARCHIVE_PATH="$(dirname "$PREFIX")/${BUNDLE_NAME}.tar.gz"

echo "▸ [6/6] Creating archive ${BUNDLE_NAME}.tar.gz..."
tar -czf "$ARCHIVE_PATH" -C "$(dirname "$PREFIX")" "$BUNDLE_NAME"

# ── Done ─────────────────────────────────────────────────────────────
echo
echo "════════════════════════════════════════════════════════════════"
echo "✓ Release bundle ready!"
echo ""
echo "  Directory : ${PREFIX}"
echo "  Archive   : ${ARCHIVE_PATH}"
echo ""
echo "  To install on a target machine:"
echo "    tar xzf $(basename "$ARCHIVE_PATH")"
echo "    cd ${BUNDLE_NAME}"
echo "    ./install.sh"
echo "════════════════════════════════════════════════════════════════"
