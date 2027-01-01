#!/usr/bin/env bash
# Builds the local shader setup tools natively on Linux: scripts/build_tools.sh [out_dir]
# Set LDFLAGS=-static for binaries that run on any distribution.
set -euo pipefail

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
out=${1:-$root/build/tools}
mkdir -p "$out"

# Same list as $runtimeSetupTools in build.ps1.
for tool in extract_4k_shaders transpile_fp8_island gen_rdna3_fasternet pack_island \
    transpile_rdna2_swm patch_rdna2_fast_swm gen_rdna2_conv gen_rdna2_fasternet pack_rdna2 \
    gen_intel_xmx pack_intel_xmx; do
    # shellcheck disable=SC2086 # LDFLAGS may hold several flags
    "${CXX:-g++}" -O2 -std=c++17 "$root/tools/$tool.cpp" ${LDFLAGS:-} -o "$out/$tool" &
    pids+=($!)
done
for pid in "${pids[@]}"; do wait "$pid"; done
echo "Tools are in $out"
