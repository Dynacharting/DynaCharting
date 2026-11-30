#!/usr/bin/env bash
# ENC-1692 — regenerate the manifest instruction catalogue from the registry.
#
#   bash scripts/gen-manifest-catalogue.sh [build-dir]   (default build-dir: build)
#
# Builds dc_manifest_catalogue and writes docs/manifest/catalogue.json and
# docs/manifest/catalogue.md. Commit both. `ctest -R dc_enc1692_catalogue` fails
# whenever they differ from what the registry emits (SPEC
# specs/2026-11-30-manifest-view-plan §2.1, D8: the catalogue is generated, never
# hand-written).
set -euo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build="${1:-build}"
case "$build" in
  /*) ;;
  *) build="$repo/$build" ;;
esac

if [ ! -f "$build/CMakeCache.txt" ]; then
  cmake -S "$repo" -B "$build"
fi
cmake --build "$build" --target dc_manifest_catalogue
mkdir -p "$repo/docs/manifest"
"$build/core/dc_manifest_catalogue" "$repo/docs/manifest"
