// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#pragma once
// Universal FSR 3.1.6 MFG Fallback (SM 6.0+, 2x-6x & Fractional Adaptive 1.0x-6.0x)
// + Extensible GPU capability & PCI ID routing (preserving future NVIDIA_TENSOR RTX 2000+ slot).

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d12.h>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <algorithm>

#include "fsr31_mfg_shaders.h"

namespace fsr31_mfg {

static constexpr uint64_t FSR316_VERSION_ID = 0xF600000000C01006ULL;

// ============================================================================
// GPU Vendor & Architecture Classifiers (unit-testable, zero D3D12 dependency)
// ============================================================================
static inline bool isAmdVendor(uint32_t vendorId)    { return vendorId == 0x1002u; }
static inline bool isNvidiaVendor(uint32_t vendorId) { return vendorId == 0x10DEu; }
static inline bool isIntelVendor(uint32_t vendorId)  { return vendorId == 0x8086u; }

// NVIDIA RTX 2000+ (Turing RTX / Ampere / Ada Lovelace / Blackwell & newer):
// Reserved for future dedicated NVIDIA_TENSOR pass (VK_KHR_cooperative_matrix / Tensor).
// Excludes GTX 16xx (TU117 0x1F80..0x1FFF, TU116 0x2180..0x21FF), Pascal (0x1B00..0x1DFF), Maxwell (0x1300..0x17FF).
static inline bool isNvidiaRtx2000PlusPci(uint32_t vendorId, uint32_t deviceId) {
    if (vendorId != 0x10DEu) return false;
    if (deviceId >= 0x1E00u && deviceId <= 0x1F7Fu) return true; // Turing RTX (TU102/104/106: RTX 2060..2080 Ti / Titan RTX)
    if (deviceId >= 0x2080u && deviceId <= 0x20FFu) return true; // Ampere GA100 datacenter
    if (deviceId >= 0x2200u && deviceId <= 0x25FFu) return true; // Ampere RTX 3000 (GA102/104/106/107)
    if (deviceId >= 0x2600u && deviceId <= 0x28FFu) return true; // Ada Lovelace RTX 4000 (AD102/103/104/106/107)
    if (deviceId >= 0x2900u)                        return true; // Blackwell RTX 5000+ and future NVIDIA RTX
    return false;
}

// Legacy NVIDIA GPUs without Tensor cores (Maxwell GTX 900, Pascal GTX 1000, Turing GTX 1600, MX/GT)
static inline bool isLegacyNvidiaGpuPci(uint32_t vendorId, uint32_t deviceId) {
    if (vendorId != 0x10DEu) return false;
    return !isNvidiaRtx2000PlusPci(vendorId, deviceId);
}

// Legacy / pre-RDNA2 AMD GPUs without hardware DP4a / WMMA:
// RDNA 1 (RX 5000: Navi 10/12/14), Polaris (RX 400/500), Vega (56/64/VII + Vega iGPUs), GCN 1-3 (Fiji/Hawaii/Tonga/etc.)
static inline bool isLegacyAmdGpuPci(uint32_t vendorId, uint32_t deviceId) {
    if (vendorId != 0x1002u) return false;
    // RDNA 1: Navi 10 (0x7310..0x731F), Navi 12 (0x7360..0x736F), Navi 14 (0x7340..0x734F)
    if (deviceId >= 0x7310u && deviceId <= 0x736Fu) return true;
    // Fiji (R9 Fury / Nano)
    if (deviceId == 0x7300u) return true;
    // Polaris: Ellesmere RX 470/480/570/580/590 (0x67DF), Baffin RX 460/560 (0x67EF/0x67FF), Lexa RX 550 (0x699F)
    if (deviceId >= 0x67C0u && deviceId <= 0x67FFu) return true;
    if (deviceId >= 0x6980u && deviceId <= 0x699Fu) return true;
    // Vega discrete: Vega 10 (0x6860..0x687F), Vega 20 (0x66A0..0x66AF), Vega 12 (0x69A0..0x69AF)
    if (deviceId >= 0x6860u && deviceId <= 0x687Fu) return true;
    if (deviceId >= 0x66A0u && deviceId <= 0x66AFu) return true;
    if (deviceId >= 0x69A0u && deviceId <= 0x69AFu) return true;
    // Older GCN 1/2/3 discrete (Tahiti/Pitcairn/Hawaii/Tonga/Bonaire)
    if (deviceId >= 0x6600u && deviceId <= 0x669Fu) return true;
    if (deviceId >= 0x6780u && deviceId <= 0x67BFu) return true;
    if (deviceId >= 0x6800u && deviceId <= 0x685Fu) return true;
    if (deviceId >= 0x6900u && deviceId <= 0x697Fu) return true;
    // Vega / GCN APUs (Raven Ridge, Picasso, Renoir, Lucienne, Cezanne, Barcelo, Dali)
    if (deviceId == 0x15D8u || deviceId == 0x15DDu || deviceId == 0x1636u ||
        deviceId == 0x1638u || deviceId == 0x164Cu || deviceId == 0x15E7u) return true;
    return false;
}

// ============================================================================
// Version-Agnostic FSR 3.1.x DXIL PSO Identification
// ============================================================================
static inline bool containsAsciiMarker(const uint8_t* buf, size_t len, const char* needle) {
    if (!buf || !needle) return false;
    const size_t nlen = strlen(needle);
    if (nlen == 0 || len < nlen) return false;
    const uint8_t first = (uint8_t)needle[0];
    const size_t limit = len - nlen;
    for (size_t i = 0; i <= limit; ++i) {
        if (buf[i] == first && memcmp(buf + i, needle, nlen) == 0) return true;
    }
    return false;
}

// Identifies AMD FSR 3.1.x FrameInterpolation compute PSO (PSO 13 in 3.1.6)
static inline bool isFsr31FrameInterpBytecode(const void* bc, size_t len) {
    if (!bc || len < 2048 || len > 131072) return false;
    const uint8_t* p = (const uint8_t*)bc;
    return containsAsciiMarker(p, len, "r_previous_interpolation_source") &&
           containsAsciiMarker(p, len, "r_game_motion_vector_field_x") &&
           containsAsciiMarker(p, len, "rw_output");
}

// Identifies AMD FSR 3.1.x Inpainting compute PSO (PSO 15 in 3.1.6)
static inline bool isFsr31InpaintingBytecode(const void* bc, size_t len) {
    if (!bc || len < 2048 || len > 131072) return false;
    const uint8_t* p = (const uint8_t*)bc;
    return containsAsciiMarker(p, len, "r_present_backbuffer") &&
           containsAsciiMarker(p, len, "r_inpainting_pyramid") &&
           containsAsciiMarker(p, len, "r_optical_flow_scd");
}

// ============================================================================
// D3D12 Pipeline Creation for SM 6.0 fsr31_mfg_multi (zero static d3d12.lib dep)
// ============================================================================
using PfnD3D12SerializeRS = HRESULT (WINAPI*)(const D3D12_ROOT_SIGNATURE_DESC*, D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**, ID3DBlob**);

static inline bool createMultiPipeline(
    ID3D12Device* dev,
    ID3D12RootSignature*& outRs,
    ID3D12PipelineState*& outPso,
    ID3D12DescriptorHeap*& outHeap)
{
    if (!dev) return false;
    if (outRs && outPso && outHeap) return true;

    if (!outRs) {
        HMODULE hD3d12 = GetModuleHandleA("d3d12.dll");
        if (!hD3d12) hD3d12 = LoadLibraryExA("d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        auto pSer = hD3d12 ? (PfnD3D12SerializeRS)GetProcAddress(hD3d12, "D3D12SerializeRootSignature") : nullptr;
        if (!pSer) return false;

        D3D12_DESCRIPTOR_RANGE uavRange{};
        uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        uavRange.NumDescriptors = 7; // u0..u6
        uavRange.BaseShaderRegister = 0;
        uavRange.RegisterSpace = 0;
        uavRange.OffsetInDescriptorsFromTableStart = 0;

        D3D12_DESCRIPTOR_RANGE srvRange{};
        srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srvRange.NumDescriptors = 10; // t0..t9
        srvRange.BaseShaderRegister = 0;
        srvRange.RegisterSpace = 0;
        srvRange.OffsetInDescriptorsFromTableStart = 0;

        D3D12_ROOT_PARAMETER params[4] = {};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[0].DescriptorTable = { 1, &uavRange };
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable = { 1, &srvRange };
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[2].Descriptor = { 0, 0 }; // b0 = cbFI
        params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[3].Constants = { 1, 0, 8 }; // b1 = 8 DWORDs (multiFlags, synthCnt, t0..t5)
        params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_STATIC_SAMPLER_DESC samp{};
        samp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samp.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
        samp.MinLOD = 0.0f;
        samp.MaxLOD = D3D12_FLOAT32_MAX;
        samp.ShaderRegister = 0; // s0
        samp.RegisterSpace = 0;
        samp.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_ROOT_SIGNATURE_DESC rsd{};
        rsd.NumParameters = 4;
        rsd.pParameters = params;
        rsd.NumStaticSamplers = 1;
        rsd.pStaticSamplers = &samp;
        rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

        ID3DBlob* blob = nullptr;
        ID3DBlob* err = nullptr;
        HRESULT hr = pSer(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err);
        if (err) err->Release();
        if (FAILED(hr) || !blob) return false;
        hr = dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&outRs));
        blob->Release();
        if (FAILED(hr) || !outRs) return false;
    }

    if (!outPso) {
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = outRs;
        pd.CS.pShaderBytecode = kFsr31MfgMultiDxil;
        pd.CS.BytecodeLength  = kFsr31MfgMultiDxilSize;
        HRESULT hr = dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&outPso));
        if (FAILED(hr) || !outPso) return false;
    }

    if (!outHeap) {
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = 16u * 17u; // 16 ring slices * (7 UAV + 10 SRV)
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        HRESULT hr = dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&outHeap));
        if (FAILED(hr) || !outHeap) return false;
    }

    return true;
}

} // namespace fsr31_mfg
