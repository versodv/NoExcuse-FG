// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#pragma once
// Part of NoExcuse-FG (included inside namespace mfg by src/mfg_swapchain.h).

// ============================================================================
// HUD-Fix: fused 1-dispatch GPU UI transfer onto G1..G4 (no game callback re-entry!)
// ============================================================================
static const char kHudFixHlsl[] =
    "Texture2D<float4> HudSrc : register(t0);\n"
    "Texture2D<float4> RawSrc : register(t1);\n"
    "RWTexture2D<float4> Dst0 : register(u0);\n"
    "RWTexture2D<float4> Dst1 : register(u1);\n"
    "RWTexture2D<float4> Dst2 : register(u2);\n"
    "RWTexture2D<float4> Dst3 : register(u3);\n"
    "RWTexture2D<float4> Dst4 : register(u4);\n"
    "cbuffer C : register(b0) { uint W; uint H; float Thr; uint Cnt; };\n"
    "float3 LoadHud(int2 p) { return HudSrc[clamp(p, int2(0, 0), int2((int)W - 1, (int)H - 1))].rgb; }\n"
    "float3 LoadRaw(int2 p) { return RawSrc[clamp(p, int2(0, 0), int2((int)W - 1, (int)H - 1))].rgb; }\n"
    "float MaxAbs3(float3 v) { float3 a = abs(v); return max(a.r, max(a.g, a.b)); }\n"
    "[numthreads(8, 8, 1)]\n"
    "void main(uint3 id : SV_DispatchThreadID) {\n"
    "  if (id.x >= W || id.y >= H) return;\n"
    "  int2 p = int2(id.xy);\n"
    "  float3 hC = LoadHud(p);\n"
    "  float3 rC = LoadRaw(p);\n"
    "  float dC = MaxAbs3(hC - rC);\n"
    "  float3 h0 = LoadHud(p + int2( 1,  0)), r0 = LoadRaw(p + int2( 1,  0));\n"
    "  float3 h1 = LoadHud(p + int2(-1,  0)), r1 = LoadRaw(p + int2(-1,  0));\n"
    "  float3 h2 = LoadHud(p + int2( 0,  1)), r2 = LoadRaw(p + int2( 0,  1));\n"
    "  float3 h3 = LoadHud(p + int2( 0, -1)), r3 = LoadRaw(p + int2( 0, -1));\n"
    "  uint nStrong = 0u;\n"
    "  if (MaxAbs3(h0 - r0) >= 0.06f) nStrong++;\n"
    "  if (MaxAbs3(h1 - r1) >= 0.06f) nStrong++;\n"
    "  if (MaxAbs3(h2 - r2) >= 0.06f) nStrong++;\n"
    "  if (MaxAbs3(h3 - r3) >= 0.06f) nStrong++;\n"
    "  if (dC > Thr || nStrong >= 3u) {\n"
    "    float3 dH0 = h0 - hC, dR0 = r0 - rC;\n"
    "    float3 dH1 = h1 - hC, dR1 = r1 - rC;\n"
    "    float3 dH2 = h2 - hC, dR2 = r2 - rC;\n"
    "    float3 dH3 = h3 - hC, dR3 = r3 - rC;\n"
    "    float num = dot(dH0, dR0) + dot(dH1, dR1) + dot(dH2, dR2) + dot(dH3, dR3);\n"
    "    float den = dot(dR0, dR0) + dot(dR1, dR1) + dot(dR2, dR2) + dot(dR3, dR3);\n"
    "    float oneMinusA = 0.0f;\n"
    "    if (den > 0.0020f) {\n"
    "      float k = clamp(num / den, 0.0f, 1.0f);\n"
    "      float3 e0 = dH0 - k * dR0, e1 = dH1 - k * dR1, e2 = dH2 - k * dR2, e3 = dH3 - k * dR3;\n"
    "      float res = dot(e0, e0) + dot(e1, e1) + dot(e2, e2) + dot(e3, e3);\n"
    "      float trust = 1.0f - smoothstep(0.0035f, 0.020f, res);\n"
    "      oneMinusA = k * trust;\n"
    "    } else if (dC < 0.18f) {\n"
    "      float3 ratio = saturate((hC + 0.02f) / max(rC + 0.02f, 1e-4f));\n"
    "      float3 invR  = (max(max(hC.r, hC.g), hC.b) <= 1.0f && max(max(rC.r, rC.g), rC.b) <= 1.0f)\n"
    "                   ? saturate((1.02f - hC) / max(1.02f - rC, 1e-4f)) : float3(0.0f, 0.0f, 0.0f);\n"
    "      float kEst = (hC.r <= rC.r && hC.g <= rC.g && hC.b <= rC.b)\n"
    "                 ? min(ratio.r, min(ratio.g, ratio.b))\n"
    "                 : ((hC.r >= rC.r && hC.g >= rC.g && hC.b >= rC.b)\n"
    "                    ? min(invR.r, min(invR.g, invR.b)) : 0.0f);\n"
    "      oneMinusA = kEst * (1.0f - smoothstep(0.08f, 0.18f, dC));\n"
    "    }\n"
    "    if (oneMinusA < 0.02f) {\n"
    "      float4 c = float4(hC, 1.0f);\n"
    "      Dst0[id.xy] = c;\n"
    "      if (Cnt > 1u) Dst1[id.xy] = c;\n"
    "      if (Cnt > 2u) Dst2[id.xy] = c;\n"
    "      if (Cnt > 3u) Dst3[id.xy] = c;\n"
    "      if (Cnt > 4u) Dst4[id.xy] = c;\n"
    "    } else {\n"
    "      Dst0[id.xy] = float4(max(hC + oneMinusA * (Dst0[id.xy].rgb - rC), 0.0f), 1.0f);\n"
    "      if (Cnt > 1u) Dst1[id.xy] = float4(max(hC + oneMinusA * (Dst1[id.xy].rgb - rC), 0.0f), 1.0f);\n"
    "      if (Cnt > 2u) Dst2[id.xy] = float4(max(hC + oneMinusA * (Dst2[id.xy].rgb - rC), 0.0f), 1.0f);\n"
    "      if (Cnt > 3u) Dst3[id.xy] = float4(max(hC + oneMinusA * (Dst3[id.xy].rgb - rC), 0.0f), 1.0f);\n"
    "      if (Cnt > 4u) Dst4[id.xy] = float4(max(hC + oneMinusA * (Dst4[id.xy].rgb - rC), 0.0f), 1.0f);\n"
    "    }\n"
    "  }\n"
    "}\n";

static void hudFixDisable(const char* why) {
    g_mfg.hudFixFailed = true;
    if (g_mfg.log) g_mfg.log("[RDNA-MLFG] HUD-FIX: disabled (%s)\n", why);
}

static bool ensureHudFixPipeline(ID3D12Device* dev) {
    if (g_mfg.hudFixFailed || !dev) return false;
    if (g_mfg.hudPso && g_mfg.hudRootSig && g_mfg.hudHeap && g_mfg.hudDev == dev) return true;
    if (g_mfg.hudPso)     { g_mfg.hudPso->Release();     g_mfg.hudPso = nullptr; }
    if (g_mfg.hudRootSig) { g_mfg.hudRootSig->Release(); g_mfg.hudRootSig = nullptr; }
    if (g_mfg.hudHeap)    { g_mfg.hudHeap->Release();    g_mfg.hudHeap = nullptr; }
    g_mfg.hudDescLayers = 0;

    using PfnD3DCompile = HRESULT (WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*,
                                            LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
    HMODULE hc = LoadLibraryExA("d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!hc) hc = LoadLibraryA("d3dcompiler_47.dll");
    auto pCompile = hc ? (PfnD3DCompile)GetProcAddress(hc, "D3DCompile") : nullptr;
    if (!pCompile) { hudFixDisable("d3dcompiler_47.dll not found"); return false; }

    LARGE_INTEGER c0{}, c1{};
    QueryPerformanceCounter(&c0);
    ID3DBlob* cs = nullptr;
    ID3DBlob* err = nullptr;
    HRESULT hr = pCompile(kHudFixHlsl, sizeof(kHudFixHlsl) - 1, "noexcuse_hudfix", nullptr, nullptr,
                          "main", "cs_5_0", (1u << 15), 0, &cs, &err);
    QueryPerformanceCounter(&c1);
    if (FAILED(hr) || !cs) {
        if (g_mfg.log && err) g_mfg.log("[RDNA-MLFG] HUD-FIX: shader compile error: %s\n", (const char*)err->GetBufferPointer());
        if (err) err->Release();
        if (cs) cs->Release();
        hudFixDisable("shader compile failed");
        return false;
    }
    if (err) err->Release();

    D3D12_DESCRIPTOR_RANGE ranges[2] = {};
    ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[0].NumDescriptors = 2;
    ranges[0].BaseShaderRegister = 0;
    ranges[0].OffsetInDescriptorsFromTableStart = 0;
    ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    ranges[1].NumDescriptors = MAX_EXTRA_FRAMES;
    ranges[1].BaseShaderRegister = 0;
    ranges[1].OffsetInDescriptorsFromTableStart = 2;
    D3D12_ROOT_PARAMETER params[2] = {};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants = {0, 0, 4};
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable = {2, ranges};
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC rsd = {};
    rsd.NumParameters = 2;
    rsd.pParameters = params;
    ID3DBlob* sig = nullptr;
    ID3DBlob* sigErr = nullptr;
    hr = zero_touch::dynD3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &sigErr);
    if (sigErr) sigErr->Release();
    if (FAILED(hr) || !sig) { cs->Release(); hudFixDisable("root signature serialize failed"); return false; }
    hr = dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&g_mfg.hudRootSig));
    sig->Release();
    if (FAILED(hr)) { cs->Release(); hudFixDisable("CreateRootSignature failed"); return false; }

    D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
    pd.pRootSignature = g_mfg.hudRootSig;
    pd.CS = {cs->GetBufferPointer(), cs->GetBufferSize()};
    hr = dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&g_mfg.hudPso));
    cs->Release();
    if (FAILED(hr)) { hudFixDisable("CreateComputePipelineState failed"); return false; }

    D3D12_DESCRIPTOR_HEAP_DESC hd = {};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = RING_SLOTS * (2 + MAX_EXTRA_FRAMES);
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g_mfg.hudHeap)))) { hudFixDisable("CreateDescriptorHeap failed"); return false; }
    g_mfg.hudDescInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    g_mfg.hudDev = dev;
    if (g_mfg.log && g_mfg.qpcFreq.QuadPart > 0) {
        g_mfg.log("[RDNA-MLFG] HUD-FIX: fused 1-dispatch pipeline ready (cs_5_0 compiled in %.1f ms)\n",
            1000.0 * double(c1.QuadPart - c0.QuadPart) / double(g_mfg.qpcFreq.QuadPart));
    }
    return true;
}

static bool ensureHudRawTextures(ID3D12Device* dev) {
    if (!dev || !g_mfg.extraUavCapable || g_mfg.extraW == 0) return false;
    if (g_mfg.g0RawRing[RING_SLOTS - 1]) return true;
    D3D12_HEAP_PROPERTIES hp = {D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC nd = {};
    nd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    nd.Width = g_mfg.extraW; nd.Height = g_mfg.extraH;
    nd.DepthOrArraySize = 1; nd.MipLevels = 1;
    nd.Format = hudFixStripSrgb(g_mfg.extraFmt); nd.SampleDesc.Count = 1;
    nd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    bool uavOk = true;
    for (int s = 0; s < RING_SLOTS; s++) {
        if (g_mfg.g0RawRing[s]) continue;
        HRESULT hrc = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &nd,
                D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&g_mfg.g0RawRing[s]));
        if (FAILED(hrc) && nd.Flags != D3D12_RESOURCE_FLAG_NONE) {
            uavOk = false;
            nd.Format = g_mfg.extraFmt;
            nd.Flags = D3D12_RESOURCE_FLAG_NONE;
            hrc = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &nd,
                D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&g_mfg.g0RawRing[s]));
        }
        if (FAILED(hrc)) {
            return false;
        }
        g_mfg.g0RawFilled[s].store(false, std::memory_order_release);
    }
    g_mfg.hudRawUavCapable = uavOk;
    return true;
}

static bool hudFixWanted() {
    return g_mfg.hudFixEnabled && !g_mfg.hudFixFailed && g_mfg.extraUavCapable &&
           hasPostHudComposite();
}

static bool submitHudFix(
    ID3D12Resource* bb0,
    int slot,
    int cnt,
    ID3D12GraphicsCommandList* extCl = nullptr,
    bool callerHoldsPresentMtx = false,
    void (*drainExtQueueFn)(void*) = nullptr,
    void* drainExtQueueCtx = nullptr)
{
    if (!bb0 || slot < 0 || slot >= RING_SLOTS || cnt <= 0 || cnt > MAX_EXTRA_FRAMES) return false;
    if (!hudFixWanted() || !g_mfg.g0RawRing[slot] || !g_mfg.g0RawFilled[slot].load(std::memory_order_acquire)) return false;
    for (int e = 0; e < cnt; ++e) if (!g_mfg.extraRing[slot][e]) return false;
    ID3D12Device* dev = g_mfg.presentDev;
    if (!ensureHudFixPipeline(dev)) return false;

    D3D12_RESOURCE_DESC bd = bb0->GetDesc();
    if ((UINT)bd.Width != g_mfg.extraW || bd.Height != g_mfg.extraH || hudFixStripSrgb(bd.Format) != hudFixStripSrgb(g_mfg.extraFmt)) {
        if (!g_mfg.hudFixLogged && g_mfg.log) {
            g_mfg.hudFixLogged = true;
            g_mfg.log("[RDNA-MLFG] HUD-FIX: skipped (backbuffer %llux%u fmt=%d != FG output %ux%u fmt=%d)\n",
                (unsigned long long)bd.Width, bd.Height, (int)bd.Format, g_mfg.extraW, g_mfg.extraH, (int)g_mfg.extraFmt);
        }
        return false;
    }
    const DXGI_FORMAT uavFmt = hudFixStripSrgb(g_mfg.extraFmt);
    if (!g_mfg.hudTex) {
        D3D12_HEAP_PROPERTIES hp = {D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC nd = {};
        nd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        nd.Width = g_mfg.extraW; nd.Height = g_mfg.extraH;
        nd.DepthOrArraySize = 1; nd.MipLevels = 1;
        nd.Format = uavFmt; nd.SampleDesc.Count = 1;
        if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &nd,
                D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&g_mfg.hudTex)))) {
            hudFixDisable("hudTex allocation failed");
            return false;
        }
        g_mfg.hudDescLayers = 0;
    }
    constexpr int STRIDE = 2 + MAX_EXTRA_FRAMES;
    const int curLayers = g_mfg.extraLayersAlloc;
    std::atomic_thread_fence(std::memory_order_acquire);
    if (g_mfg.hudDescLayers != curLayers) {
        if (drainExtQueueFn) {
            drainExtQueueFn(drainExtQueueCtx);
        }
        if (callerHoldsPresentMtx) {
            drainPresentQueueGpu();
        } else {
            std::lock_guard<std::mutex> qlk(g_mfg.presentQueueMtx);
            drainPresentQueueGpu();
        }
        D3D12_CPU_DESCRIPTOR_HANDLE base = g_mfg.hudHeap->GetCPUDescriptorHandleForHeapStart();
        D3D12_SHADER_RESOURCE_VIEW_DESC sv = {};
        sv.Format = uavFmt;
        sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sv.Texture2D.MipLevels = 1;
        D3D12_UNORDERED_ACCESS_VIEW_DESC uv = {};
        uv.Format = uavFmt;
        uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        for (int s = 0; s < RING_SLOTS; s++) {
            if (!g_mfg.g0RawRing[s] || !g_mfg.extraRing[s][0]) continue;
            SIZE_T idx = (SIZE_T)(s * STRIDE);
            D3D12_CPU_DESCRIPTOR_HANDLE h0 = {base.ptr + idx * g_mfg.hudDescInc};
            dev->CreateShaderResourceView(g_mfg.hudTex, &sv, h0);
            dev->CreateShaderResourceView(g_mfg.g0RawRing[s], &sv, {h0.ptr + g_mfg.hudDescInc});
            for (int e = 0; e < MAX_EXTRA_FRAMES; e++) {
                ID3D12Resource* target = (e < curLayers && g_mfg.extraRing[s][e])
                    ? g_mfg.extraRing[s][e] : g_mfg.extraRing[s][0];
                dev->CreateUnorderedAccessView(target, nullptr, &uv, {h0.ptr + (SIZE_T)(2 + e) * g_mfg.hudDescInc});
            }
        }
        g_mfg.hudDescLayers = curLayers;
    }

    uint32_t cmdSlot = 0;
    ID3D12GraphicsCommandList* cl = extCl ? extCl : beginPresentCmd(cmdSlot);
    ID3D12Resource* raw = g_mfg.g0RawRing[slot];
    const D3D12_RESOURCE_STATES bbRest = extCl ? D3D12_RESOURCE_STATE_COMMON : D3D12_RESOURCE_STATE_PRESENT;

    D3D12_RESOURCE_BARRIER b1[2] = {};
    b1[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b1[0].Transition = {bb0, 0, bbRest, D3D12_RESOURCE_STATE_COPY_SOURCE};
    b1[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b1[1].Transition = {g_mfg.hudTex, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST};
    cl->ResourceBarrier(2, b1);
    cl->CopyResource(g_mfg.hudTex, bb0);

    D3D12_RESOURCE_BARRIER b2[3 + MAX_EXTRA_FRAMES] = {};
    UINT n2 = 0;
    b2[n2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b2[n2++].Transition = {bb0, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, bbRest};
    b2[n2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b2[n2++].Transition = {g_mfg.hudTex, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
    b2[n2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b2[n2++].Transition = {raw, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
    for (int e = 0; e < cnt; ++e) {
        b2[n2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b2[n2++].Transition = {g_mfg.extraRing[slot][e], 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
    }
    cl->ResourceBarrier(n2, b2);

    ID3D12DescriptorHeap* heaps[] = {g_mfg.hudHeap};
    cl->SetDescriptorHeaps(1, heaps);
    cl->SetComputeRootSignature(g_mfg.hudRootSig);
    cl->SetPipelineState(g_mfg.hudPso);
    const float thr = (uavFmt == DXGI_FORMAT_R10G10B10A2_UNORM) ? (2.5f / 1023.0f)
                    : (uavFmt == DXGI_FORMAT_R8G8B8A8_UNORM || uavFmt == DXGI_FORMAT_B8G8R8A8_UNORM) ? (1.5f / 255.0f)
                    : 0.004f;
    uint32_t thrBits = 0;
    memcpy(&thrBits, &thr, sizeof(thrBits));
    const uint32_t consts[4] = {g_mfg.extraW, g_mfg.extraH, thrBits, (uint32_t)cnt};
    cl->SetComputeRoot32BitConstants(0, 4, consts, 0);
    const D3D12_GPU_DESCRIPTOR_HANDLE gbase = g_mfg.hudHeap->GetGPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE gh = {gbase.ptr + (UINT64)(slot * STRIDE) * g_mfg.hudDescInc};
    cl->SetComputeRootDescriptorTable(1, gh);
    cl->Dispatch((g_mfg.extraW + 7u) / 8u, (g_mfg.extraH + 7u) / 8u, 1);

    D3D12_RESOURCE_BARRIER b3[2 + MAX_EXTRA_FRAMES] = {};
    UINT n3 = 0;
    b3[n3].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b3[n3++].Transition = {g_mfg.hudTex, 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON};
    b3[n3].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b3[n3++].Transition = {raw, 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON};
    for (int e = 0; e < cnt; ++e) {
        b3[n3].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b3[n3++].Transition = {g_mfg.extraRing[slot][e], 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON};
    }
    cl->ResourceBarrier(n3, b3);
    if (!extCl) submitPresentCmdAsync(cmdSlot);

    if (!g_mfg.hudFixLogged && g_mfg.log) {
        g_mfg.hudFixLogged = true;
        g_mfg.log("[RDNA-MLFG] HUD-FIX: ACTIVE (1-dispatch G0 UI -> %d extra frame(s), %ux%u fmt=%d thr=%.4f src=%s%s)\n",
            cnt, g_mfg.extraW, g_mfg.extraH, (int)g_mfg.extraFmt, thr, postHudCompositeSource(), extCl ? ", AsyncCompute" : "");
    }
    return true;
}


static HANDLE getThreadHiResTimer() {
    using PfnCreateWaitableTimerExW = HANDLE (WINAPI*)(LPSECURITY_ATTRIBUTES, LPCWSTR, DWORD, DWORD);
    static std::atomic<bool> sLoaded{false};
    static PfnCreateWaitableTimerExW sCreateTimerEx = nullptr;
    if (!sLoaded.load(std::memory_order_acquire)) {
        HMODULE k32 = GetModuleHandleA("kernel32.dll");
        if (k32) {
            sCreateTimerEx = (PfnCreateWaitableTimerExW)GetProcAddress(k32, "CreateWaitableTimerExW");
        }
        sLoaded.store(true, std::memory_order_release);
    }
    struct TlsTimer {
        HANDLE h = nullptr;
        bool   tried = false;
        ~TlsTimer() { if (h) { CloseHandle(h); h = nullptr; } }
    };
    static thread_local TlsTimer tls;
    if (!tls.tried) {
        tls.tried = true;
        if (sCreateTimerEx) {
            // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION = 0x00000002 (Win10 1803+ / Win11)
            tls.h = sCreateTimerEx(nullptr, nullptr, 0x00000002u, TIMER_ALL_ACCESS);
        }
    }
    return tls.h;
}

static void hybridWaitUntil(
    int64_t targetQpc,
    double maxWaitMs,
    ID3D12Fence* watchFence = nullptr,
    UINT64 watchVal = 0,
    HANDLE watchEvt = nullptr,
    int64_t* outFenceDoneQpc = nullptr)
{
    if (outFenceDoneQpc) *outFenceDoneQpc = 0;
    if (g_mfg.qpcFreq.QuadPart <= 0 || maxWaitMs <= 0.1) return;
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    int64_t maxTicks = (int64_t)(maxWaitMs * (double)g_mfg.qpcFreq.QuadPart / 1000.0);
    if (targetQpc > now.QuadPart + maxTicks) targetQpc = now.QuadPart + maxTicks;

    bool watchArmed = false;
    auto checkWatch = [&]() {
        if (!watchFence || !outFenceDoneQpc || *outFenceDoneQpc != 0) return;
        if (watchFence->GetCompletedValue() >= watchVal) {
            LARGE_INTEGER fq{};
            QueryPerformanceCounter(&fq);
            *outFenceDoneQpc = fq.QuadPart;
            watchFence = nullptr;
            watchArmed = false;
        }
    };
    checkWatch();
    if (watchFence && watchEvt && outFenceDoneQpc && *outFenceDoneQpc == 0) {
        ResetEvent(watchEvt);
        if (SUCCEEDED(watchFence->SetEventOnCompletion(watchVal, watchEvt))) {
            watchArmed = true;
        }
    }

    HANDLE hTimer = getThreadHiResTimer();
    const int64_t spinMargin = hTimer
        ? ((g_mfg.qpcFreq.QuadPart * 65LL) / 100000LL)  // 0.65 ms spin margin with hi-res kernel timer
        : ((g_mfg.qpcFreq.QuadPart * 16LL) / 10000LL);  // 1.60 ms fallback spin margin for Sleep()

    while (now.QuadPart < targetQpc) {
        if (g_mfg.scShuttingDown.load(std::memory_order_relaxed) ||
            g_mfg.scResizing.load(std::memory_order_relaxed)) {
            return;
        }
        checkWatch();
        int64_t rem = targetQpc - now.QuadPart;
        if (rem > spinMargin) {
            if (hTimer) {
                int64_t wait100ns = (int64_t)((double)(rem - spinMargin) * (10000000.0 / (double)g_mfg.qpcFreq.QuadPart));
                if (wait100ns >= 2500LL) {
                    if (wait100ns > 200000LL) wait100ns = 200000LL; // 20 ms chunk cap for responsive resize/shutdown
                    LARGE_INTEGER due{};
                    due.QuadPart = -wait100ns;
                    if (SetWaitableTimer(hTimer, &due, 0, nullptr, nullptr, FALSE)) {
                        if (watchArmed && watchEvt) {
                            HANDLE hs[2] = { hTimer, watchEvt };
                            DWORD wr = WaitForMultipleObjects(2, hs, FALSE, 30);
                            if (wr == WAIT_OBJECT_0 + 1) {
                                checkWatch();
                            }
                        } else {
                            WaitForSingleObject(hTimer, 30);
                        }
                    } else {
                        SwitchToThread();
                    }
                } else {
                    SwitchToThread();
                }
            } else {
                DWORD ms = (DWORD)(((rem - spinMargin) * 1000LL) / g_mfg.qpcFreq.QuadPart);
                if (ms >= 1) Sleep(std::min<DWORD>(ms, 20u));
                else SwitchToThread();
            }
        } else {
            YieldProcessor();
        }
        QueryPerformanceCounter(&now);
    }
    checkWatch();
}

static void recordCopy(ID3D12GraphicsCommandList* cl, ID3D12Resource* dst, ID3D12Resource* src) {
    if (!g_mfg.cachedBbValid) {
        D3D12_RESOURCE_DESC dd = dst->GetDesc();
        g_mfg.cachedBbW = (UINT)dd.Width;
        g_mfg.cachedBbH = dd.Height;
        g_mfg.cachedBbFmt = dd.Format;
        g_mfg.cachedBbValid = true;
    }
    UINT sw = g_mfg.extraW;
    UINT sh = g_mfg.extraH;
    DXGI_FORMAT sfmt = g_mfg.extraFmt;
    if (sw == 0 || sh == 0 || sfmt == DXGI_FORMAT_UNKNOWN) {
        D3D12_RESOURCE_DESC sd = src->GetDesc();
        sw = (UINT)sd.Width;
        sh = sd.Height;
        sfmt = sd.Format;
    }
    if (sw == g_mfg.cachedBbW && sh == g_mfg.cachedBbH && hudFixStripSrgb(sfmt) == hudFixStripSrgb(g_mfg.cachedBbFmt)) {
        cl->CopyResource(dst, src);
    } else if (hudFixStripSrgb(sfmt) == hudFixStripSrgb(g_mfg.cachedBbFmt)) {
        UINT cw = std::min(sw, g_mfg.cachedBbW);
        UINT ch = std::min(sh, g_mfg.cachedBbH);
        D3D12_TEXTURE_COPY_LOCATION dLoc = {dst, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX}; dLoc.SubresourceIndex = 0;
        D3D12_TEXTURE_COPY_LOCATION sLoc = {src, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX}; sLoc.SubresourceIndex = 0;
        D3D12_BOX box = {0, 0, 0, cw, ch, 1};
        cl->CopyTextureRegion(&dLoc, 0, 0, 0, &sLoc, &box);
    }
}

// Fused non-blocking GPU submission: optionally copies srcTex->bb and/or draws overlay!
static void submitSubFrameBlitAsync(
    ID3D12Resource* bb,
    ID3D12Resource* srcTex,
    D3D12_RESOURCE_STATES srcRestState,
    bool drawOverlay,
    bool fgActive)
{
    uint32_t slot = 0;
    ID3D12GraphicsCommandList* cl = beginPresentCmd(slot);

    const bool willDrawOverlay = drawOverlay && !g_mfg.optiPluginHosted.load(std::memory_order_acquire) && g_mfg.overlay.shouldDraw();
    if (srcTex) {
        D3D12_RESOURCE_BARRIER b1[2] = {};
        b1[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b1[0].Transition = {srcTex, 0, srcRestState, D3D12_RESOURCE_STATE_COPY_SOURCE};
        b1[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b1[1].Transition = {bb, 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST};
        cl->ResourceBarrier(2, b1);

        recordCopy(cl, bb, srcTex);

        if (willDrawOverlay) {
            // Keep bb in COPY_DEST and let drawOntoBackBuffer transition directly COPY_DEST -> COPY_SOURCE
            // (eliminates a redundant PRESENT barrier + flush on every extra sub-frame G1..G4!).
            D3D12_RESOURCE_BARRIER bSrc{};
            bSrc.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            bSrc.Transition = {srcTex, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, srcRestState};
            cl->ResourceBarrier(1, &bSrc);
        } else {
            D3D12_RESOURCE_BARRIER b2[2] = {};
            b2[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b2[0].Transition = {srcTex, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, srcRestState};
            b2[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b2[1].Transition = {bb, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT};
            cl->ResourceBarrier(2, b2);
        }
    }

    if (willDrawOverlay) {
        OverlaySettings snap{};
        { std::lock_guard<std::mutex> lk(g_mfg.cfgMtx); snap = g_mfg.uiCfg; }
        g_mfg.overlay.drawOntoBackBuffer(
            g_mfg.presentDev, cl, bb,
            snap,
            g_mfg.multiplier.load(std::memory_order_acquire),
            g_mfg.cachedMonitorHz.load(std::memory_order_relaxed),
            fgActive,
            g_mfg.liveBaseFps.load(std::memory_order_relaxed),
            g_mfg.liveOutFps.load(std::memory_order_relaxed),
            g_mfg.liveBaseMs.load(std::memory_order_relaxed),
            g_mfg.liveOutMs.load(std::memory_order_relaxed),
            g_mfg.liveJitterMs.load(std::memory_order_relaxed),
            g_mfg.tele.gpuTs.liveMlfgGpuMs.load(std::memory_order_relaxed),
            g_mfg.liveGpuUtilPct.load(std::memory_order_relaxed),
            g_mfg.tele.benchRecording.load(std::memory_order_relaxed),
            g_mfg.tele.getBenchElapsedSec(),
            g_mfg.backendArchGen.load(std::memory_order_relaxed),
            g_mfg.tele.telemetryEnabled.load(std::memory_order_relaxed),
            g_mfg.tele.collectLogState.load(std::memory_order_relaxed),
            g_mfg.activeRdna2Int8.load(std::memory_order_relaxed),
            g_mfg.activeNeuralScalePct.load(std::memory_order_relaxed),
            g_mfg.lastKnownTransferFunc.load(std::memory_order_relaxed),
            g_mfg.hudlessGuardStatus.load(std::memory_order_relaxed),
            srcTex ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_PRESENT,
            g_mfg.qc.liveActive.load(std::memory_order_relaxed),
            g_mfg.qc.autoEffectiveProfile.load(std::memory_order_relaxed),
            g_mfg.qc.liveRenderLatencyMs.load(std::memory_order_relaxed),
            g_mfg.qc.yieldedToNativeAl2.load(std::memory_order_relaxed) || g_mfg.qc.yieldedToRealReflex.load(std::memory_order_relaxed),
            g_mfg.qc.activePath.load(std::memory_order_relaxed),
            g_mfg.qc.liveSleepMs.load(std::memory_order_relaxed),
            g_mfg.qc.isAnyExternalHardwareLlActive(),
            g_mfg.liveAdaptiveRatio.load(std::memory_order_relaxed));
    }

    submitPresentCmdAsync(slot);
}

static bool ensureDeferredRealSaveTex(ID3D12Resource* bb) {
    if (!bb || !g_mfg.presentDev) return false;
    D3D12_RESOURCE_DESC bd = bb->GetDesc();
    if (g_mfg.deferredRealSaveTex &&
        g_mfg.deferredRealSaveW == (UINT)bd.Width &&
        g_mfg.deferredRealSaveH == bd.Height &&
        g_mfg.deferredRealSaveFmt == bd.Format) {
        return true;
    }
    if (g_mfg.deferredRealSaveTex) {
        drainPresentQueueGpu();
        g_mfg.deferredRealSaveTex->Release();
        g_mfg.deferredRealSaveTex = nullptr;
    }
    D3D12_HEAP_PROPERTIES hp = { D3D12_HEAP_TYPE_DEFAULT };
    D3D12_RESOURCE_DESC rd = {};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = bd.Width;
    rd.Height = bd.Height;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = bd.Format;
    rd.SampleDesc = bd.SampleDesc;
    rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    rd.Flags = D3D12_RESOURCE_FLAG_NONE;
    if (FAILED(g_mfg.presentDev->CreateCommittedResource(
            &hp, D3D12_HEAP_FLAG_NONE, &rd,
            D3D12_RESOURCE_STATE_COMMON, nullptr,
            IID_PPV_ARGS(&g_mfg.deferredRealSaveTex))) || !g_mfg.deferredRealSaveTex) {
        g_mfg.deferredRealSaveTex = nullptr;
        g_mfg.deferredRealSaveW = 0;
        g_mfg.deferredRealSaveH = 0;
        g_mfg.deferredRealSaveFmt = DXGI_FORMAT_UNKNOWN;
        return false;
    }
    g_mfg.deferredRealSaveW = (UINT)bd.Width;
    g_mfg.deferredRealSaveH = bd.Height;
    g_mfg.deferredRealSaveFmt = bd.Format;
    return true;
}

// Single-submit fused GPU op for Deferred Case-2 burst start:
//   1) Saves AMD's newly composed R_n from bb -> savedRealTex (~0.04ms VRAM copy)
//   2) Immediately blits G1 (firstExtra) -> bb (+ optional overlay) ready for Present!
static void submitSaveRealAndBlitFirstGAsync(
    ID3D12Resource* bb,
    ID3D12Resource* savedRealTex,
    ID3D12Resource* firstExtra,
    bool drawOverlay,
    bool fgActive)
{
    uint32_t slot = 0;
    ID3D12GraphicsCommandList* cl = beginPresentCmd(slot);
    const bool willDrawOverlay = drawOverlay && !g_mfg.optiPluginHosted.load(std::memory_order_acquire) && g_mfg.overlay.shouldDraw();

    D3D12_RESOURCE_BARRIER bSaveIn[2] = {};
    bSaveIn[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    bSaveIn[0].Transition = {bb, 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE};
    bSaveIn[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    bSaveIn[1].Transition = {savedRealTex, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST};
    cl->ResourceBarrier(2, bSaveIn);

    cl->CopyResource(savedRealTex, bb);

    D3D12_RESOURCE_BARRIER bBlitIn[3] = {};
    bBlitIn[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    bBlitIn[0].Transition = {bb, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST};
    bBlitIn[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    bBlitIn[1].Transition = {savedRealTex, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON};
    bBlitIn[2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    bBlitIn[2].Transition = {firstExtra, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE};
    cl->ResourceBarrier(3, bBlitIn);

    recordCopy(cl, bb, firstExtra);

    if (willDrawOverlay) {
        D3D12_RESOURCE_BARRIER bSrc{};
        bSrc.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bSrc.Transition = {firstExtra, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON};
        cl->ResourceBarrier(1, &bSrc);

        OverlaySettings snap{};
        { std::lock_guard<std::mutex> lk(g_mfg.cfgMtx); snap = g_mfg.uiCfg; }
        g_mfg.overlay.drawOntoBackBuffer(
            g_mfg.presentDev, cl, bb,
            snap,
            g_mfg.multiplier.load(std::memory_order_acquire),
            g_mfg.cachedMonitorHz.load(std::memory_order_relaxed),
            fgActive,
            g_mfg.liveBaseFps.load(std::memory_order_relaxed),
            g_mfg.liveOutFps.load(std::memory_order_relaxed),
            g_mfg.liveBaseMs.load(std::memory_order_relaxed),
            g_mfg.liveOutMs.load(std::memory_order_relaxed),
            g_mfg.liveJitterMs.load(std::memory_order_relaxed),
            g_mfg.tele.gpuTs.liveMlfgGpuMs.load(std::memory_order_relaxed),
            g_mfg.liveGpuUtilPct.load(std::memory_order_relaxed),
            g_mfg.tele.benchRecording.load(std::memory_order_relaxed),
            g_mfg.tele.getBenchElapsedSec(),
            g_mfg.backendArchGen.load(std::memory_order_relaxed),
            g_mfg.tele.telemetryEnabled.load(std::memory_order_relaxed),
            g_mfg.tele.collectLogState.load(std::memory_order_relaxed),
            g_mfg.activeRdna2Int8.load(std::memory_order_relaxed),
            g_mfg.activeNeuralScalePct.load(std::memory_order_relaxed),
            g_mfg.lastKnownTransferFunc.load(std::memory_order_relaxed),
            g_mfg.hudlessGuardStatus.load(std::memory_order_relaxed),
            D3D12_RESOURCE_STATE_COPY_DEST,
            g_mfg.qc.liveActive.load(std::memory_order_relaxed),
            g_mfg.qc.autoEffectiveProfile.load(std::memory_order_relaxed),
            g_mfg.qc.liveRenderLatencyMs.load(std::memory_order_relaxed),
            g_mfg.qc.yieldedToNativeAl2.load(std::memory_order_relaxed) || g_mfg.qc.yieldedToRealReflex.load(std::memory_order_relaxed),
            g_mfg.qc.activePath.load(std::memory_order_relaxed),
            g_mfg.qc.liveSleepMs.load(std::memory_order_relaxed),
            g_mfg.qc.isAnyExternalHardwareLlActive(),
            g_mfg.liveAdaptiveRatio.load(std::memory_order_relaxed));
    } else {
        D3D12_RESOURCE_BARRIER bOut[2] = {};
        bOut[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bOut[0].Transition = {firstExtra, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON};
        bOut[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bOut[1].Transition = {bb, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT};
        cl->ResourceBarrier(2, bOut);
    }

    submitPresentCmdAsync(slot);
}

