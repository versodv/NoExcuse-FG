#!/usr/bin/env bash
# Linux version of setup_shaders.ps1: builds the RDNA 3, RDNA 2, and Intel Arc XMX shader packs
# from your own official AMD FSR 4.0.2 DLL, without Wine.
#
#   scripts/setup_shaders.sh <amd_fidelityfx_framegeneration_dx12.dll> [out_dir]
#
# DXC=/path/to/dxc uses that compiler instead of downloading Microsoft's Linux release.
set -euo pipefail

if [ $# -lt 1 ] || [ ! -f "$1" ]; then
    echo "Usage: $0 <official FSR 4.0.2 amd_fidelityfx_framegeneration_dx12.dll> [out_dir]" >&2
    exit 1
fi
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
dll=$(realpath "$1")
# FileVersion in the DLL's version resource (UTF-16). Games often ship 3.1.x or 4.0.1 instead.
if ! LC_ALL=C grep -qaP '4\x00\.\x000\x00\.\x002\x00\.\x00' "$dll"; then
    echo "$dll is not AMD FSR 4.0.2. Use the ~28.3 MB DLL from FidelityFX-SDK-2.4.0.zip." >&2
    exit 1
fi
cache=${XDG_DATA_HOME:-$HOME/.local/share}/RDNA3-MLFG
out=${2:-$cache}
mkdir -p "$out"
out=$(realpath "$out")
jobs=$(nproc)

version=$(sed -n 's/.*"shader_pack_ver\.txt") "\(v[^"]*\)".*/\1/p' "$here/setup_shaders.ps1")
[ -n "$version" ] || { echo "No shader pack version found in setup_shaders.ps1" >&2; exit 1; }

work=$(mktemp -d "${TMPDIR:-/tmp}/rdna_mlfg_setup.XXXXXX")
trap 'rm -rf "$work"' EXIT

tools=$here/tools_bin
if [ ! -x "$tools/extract_4k_shaders" ]; then
    tools=$work/tools
    "$here/build_tools.sh" "$tools"
fi

# The same DXC version as setup_shaders.ps1 downloads.
dxc=${DXC:-$cache/dxc-linux/bin/dxc}
if [ -z "${DXC:-}" ] && [ ! -x "$dxc" ]; then
    echo "Downloading Microsoft DXC for Linux..."
    curl -fL --retry 3 -o "$work/dxc.tar.gz" \
        https://github.com/microsoft/DirectXShaderCompiler/releases/download/v1.8.2502/linux_dxc_2025_02_20.x86_64.tar.gz
    echo "e0580d90dbf6053a783ddd8d5153285f0606e5deaad17a7a6452f03acdf88c71  $work/dxc.tar.gz" | sha256sum -c --quiet
    rm -rf "$cache/dxc-linux" "$cache/dxc-linux.part"
    mkdir -p "$cache/dxc-linux.part"
    tar -xzf "$work/dxc.tar.gz" -C "$cache/dxc-linux.part"
    mv "$cache/dxc-linux.part" "$cache/dxc-linux"
fi
export dxc

# compile <src_dir> <suffix> <dst_dir> [dxc flags]: every <pass><suffix>.hlsl to <pass><suffix>.dxbc
compile() {
    local src=$1 suffix=$2 dst=$3
    shift 3
    find "$src" -maxdepth 1 -name "mlfi_4k_pass*$suffix.hlsl" -printf '%f\0' |
        xargs -0 -P "$jobs" -I{} bash -c '
            src=$1 suffix=$2 dst=$3 pass=${4%"$2.hlsl"}
            shift 4
            "$dxc" -T cs_6_6 -E "$pass" "$@" -O3 -Fo "$dst/$pass$suffix.dxbc" "$src/$pass$suffix.hlsl"
        ' _ "$src" "$suffix" "$dst" {} "$@"
}

all=$work/all_4k ll=$work/all_4k_ll island=$work/island raw=$work/rdna2_raw r2=$work/rdna2
int8=$work/rdna2_int8 static=$work/rdna2_int8_static odd=$work/rdna2_int8_static/odd xmx=$work/intel_xmx_spv
mkdir -p "$all" "$ll" "$island" "$raw" "$r2" "$int8" "$odd" "$xmx" "$work/packs"
packs=$work/packs

echo "[1/4] Extracting and disassembling the FSR 4.0.2 shaders..."
"$tools/extract_4k_shaders" "$dll" "$all"
count=$(find "$all" -name 'mlfi_4k_pass*.dxbc' | wc -l)
if [ "$count" -lt 180 ]; then
    echo "Expected 191 shaders but found $count. This is not the official FSR 4.0.2 DLL (~28.3 MB)." >&2
    exit 1
fi
find "$all" -name 'mlfi_4k_pass*.dxbc' -printf '%f\0' |
    xargs -0 -P "$jobs" -I{} bash -c '"$dxc" -dumpbin "$1/$3" > "$2/${3%.dxbc}.ll"' _ "$all" "$ll" {}

echo "[2/4] Building the RDNA 3 pack..."
"$tools/transpile_fp8_island" "$ll" "$island"
"$tools/gen_rdna3_fasternet" "$island" 1 4
compile "$island" _fp16 "$island" -enable-16bit-types
"$tools/pack_island" "$island" "$packs/rdna3_island.bin"

echo "[3/4] Building the RDNA 2 packs..."
"$tools/transpile_rdna2_swm" "$ll" "$raw"
"$tools/patch_rdna2_fast_swm" "$raw" "$r2"
"$tools/gen_rdna2_conv" "$r2"
"$tools/gen_rdna2_fasternet" "$r2"
compile "$r2" _rdna2 "$r2" -enable-16bit-types
"$tools/pack_rdna2" "$r2" "$island" "$packs/rdna2_shaders.bin"

# Passes without an INT8 version keep the FP16 one.
cp "$r2"/*.dxbc "$int8"
"$tools/gen_rdna2_conv" "$int8" --int8
"$tools/gen_rdna2_fasternet" "$int8" --int8
compile "$int8" _rdna2 "$int8" -enable-16bit-types
"$tools/pack_rdna2" "$int8" "$island" "$packs/rdna2_int8_shaders.bin" --int8

cp "$r2"/*.dxbc "$static"
cp "$island"/mlfi_4k_pass*_fp16.dxbc "$odd"
"$tools/gen_rdna2_conv" "$static" --int8-static
"$tools/gen_rdna2_fasternet" "$static" --int8-static
compile "$static" _rdna2 "$static" -enable-16bit-types
compile "$static" _fp16 "$odd"
"$tools/pack_rdna2" "$static" "$odd" "$packs/rdna2_int8_static_shaders.bin" --int8-static

if [ -x "$tools/gen_intel_xmx" ] && [ -x "$tools/pack_intel_xmx" ]; then
    echo "[3b/4] Building the Intel Arc XMX pack..."
    "$tools/gen_intel_xmx" "$xmx"
    "$tools/pack_intel_xmx" "$xmx" "$packs/intel_xmx_shaders.bin"
fi

echo "[4/4] Copying the packs to $out..."
rm -f "$out/shader_pack_ver.txt" # written last, so it never marks an incomplete set
cp "$packs"/*.bin "$out"
[ "$dll" = "$out/fsr402_core.dll" ] || cp "$dll" "$out/fsr402_core.dll"
printf '%s' "$version" > "$out/shader_pack_ver.txt"
echo "Done. The packs work for every game."
