#!/usr/bin/env bash
# build_packages.sh -- Compile the Eta sources of every non-stdlib package
# (.etac): `eta build --manifest-path` for every package manifest under
# packages/ outside packages/stdlib, with the repository's stdlib on the
# module path.
#
# The native sidecar packages (LightGBM, DuckDB, HTTP) are not built here:
# the main CMake build builds them, with their tests, and records each
# library's SHA-256 in its eta.toml.
#
# Usage: scripts/build_packages.sh [--eta-exe PATH]
#   --eta-exe PATH   the eta CLI (default: build-release/eta/cli/eta)
set -euo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
project_root="$(cd "${script_dir}/.." && pwd)"
eta_executable=""

while [ $# -gt 0 ]; do
  case "$1" in
    --eta-exe)
      eta_executable="$2"
      shift 2
      ;;
    *)
      echo "Unknown argument: $1" >&2
      echo "Usage: $0 [--eta-exe PATH]" >&2
      exit 1
      ;;
  esac
done

if [ -z "${eta_executable}" ]; then
  eta_executable="${project_root}/build-release/eta/cli/eta"
fi
if [ ! -x "${eta_executable}" ]; then
  echo "eta executable not found or not executable: ${eta_executable}" >&2
  exit 1
fi

echo "> Building Eta package artifacts (.etac) for non-stdlib packages"
module_path="${project_root}/stdlib"
echo "  using ETA_MODULE_PATH=${module_path}"

while IFS= read -r manifest; do
  echo "  - ${manifest}"
  ETA_MODULE_PATH="${module_path}" "${eta_executable}" build --manifest-path "${manifest}"
done < <(find "${project_root}/packages" -type f -name "eta.toml" \
          ! -path "*/packages/stdlib/*" | sort)

echo
echo "[OK] Package build complete."
