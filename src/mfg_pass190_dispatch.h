// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#pragma once
// Part of NoExcuse-FG (included inside namespace mfg by src/mfg_swapchain.h).

// ============================================================================
// CommandList hooks active ONLY during ffxDispatch(0x00020003) when Mult >= 3!
// ============================================================================
static void copyOutToExtra(ID3D12GraphicsCommandList* cl, ID3D12Resource* dst) {
    // UNORDERED_ACCESS -> COPY_SOURCE transition already flushes prior UAV writes; separate UAV barrier is redundant
    D3D12_RESOURCE_BARRIER b[2] = {};
    b[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b[0].Transition = {g_mfg.curDispatchOut, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
        D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE};
    b[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b[1].Transition = {dst, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
        D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST};
    cl->ResourceBarrier(2, b);
    cl->CopyResource(dst, g_mfg.curDispatchOut);
    D3D12_RESOURCE_BARRIER b2[2] = {};
    b2[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b2[0].Transition = {g_mfg.curDispatchOut, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
        D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
    b2[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b2[1].Transition = {dst, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
        D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON};
    cl->ResourceBarrier(2, b2);
}

static void STDMETHODCALLTYPE hook_MfgSetPSO(ID3D12GraphicsCommandList* cl, ID3D12PipelineState* pso) {
    bool skipPsoCall = false;
    if (cl == g_mfg.curDispatchCl.load(std::memory_order_acquire)) {
        g_mfg.curClPso = pso;
        const auto* cp = g_mfg.activeDispatchCtx;
        if (cp) {
            const int pid = findMlfgPassId(cp->scale, pso);
            g_mfg.curClPassId = pid;
            if (intel_xmx::isActive() && pid >= 0) {
                if (intel_xmx::isInVulkanIsland(cl) && pid > intel_xmx::ISLAND_END_PASS) {
                    intel_xmx::leaveIslandToTail();
                }
                if (intel_xmx::isIslandPass(pid)) {
                    skipPsoCall = true;
                }
            }
            if (!skipPsoCall && pid >= 0 && pid <= 190) {
                if (cp->hotSwap.enabled && cp->hotSwap.activeShaderSet != cp->hotSwap.initShaderSet) {
                    ID3D12PipelineState* alt = cp->hotSwap.setPsos[cp->hotSwap.activeShaderSet][pid];
                    if (alt) pso = alt;
                }
                if (activeScaleSlot(cp->scale) != nullptr) {
                    if (pid == 0   && cp->hotSwap.psoPass0Scaled)   pso = cp->hotSwap.psoPass0Scaled;
                    else if (pid == 152 && cp->hotSwap.psoPass152Scaled) pso = cp->hotSwap.psoPass152Scaled;
                    else if (pid == 190 && cp->hotSwap.psoPass190Scaled) pso = cp->hotSwap.psoPass190Scaled;
                }
            }
        } else {
            g_mfg.curClPassId = -1;
        }
    }
    if (skipPsoCall || intel_xmx::isInVulkanIsland(cl)) return;
    ID3D12GraphicsCommandList* targetCl = intel_xmx::getActiveTargetCl(cl);
    auto psoFn = g_mfg.origSetPSO.load(std::memory_order_relaxed);
    const int ovCnt = g_mfg.clVtOverrideCount.load(std::memory_order_relaxed);
    if (ovCnt > 0) {
        std::atomic_thread_fence(std::memory_order_acquire);
        void** vt = *(void***)cl;
        for (int i = 0; i < ovCnt; ++i) {
            if (g_mfg.clVtOverrides[i].vt == vt) {
                psoFn = g_mfg.clVtOverrides[i].origSetPSO.load(std::memory_order_acquire);
                break;
            }
        }
    }
    psoFn(targetCl, pso);
}

static EngineState::PfnDevCopySimple resolveDevCopySimple(ID3D12Device* dev) {
    auto fn = g_mfg.origDevCopySimple.load(std::memory_order_relaxed);
    const int ovCnt = g_mfg.devCopyOverrideCount.load(std::memory_order_relaxed);
    if (ovCnt > 0 && dev) {
        std::atomic_thread_fence(std::memory_order_acquire);
        void** vt = *(void***)dev;
        for (int i = 0; i < ovCnt; ++i) {
            if (g_mfg.devCopyOverrides[i].vt == vt) {
                return g_mfg.devCopyOverrides[i].orig.load(std::memory_order_acquire);
            }
        }
    }
    return fn;
}

static void STDMETHODCALLTYPE hook_MfgCopyDescSimple(
    ID3D12Device* dev, UINT num,
    D3D12_CPU_DESCRIPTOR_HANDLE dst, D3D12_CPU_DESCRIPTOR_HANDLE src,
    D3D12_DESCRIPTOR_HEAP_TYPE heapType)
{
    if (heapType == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV &&
        g_mfg.curDispatchCl.load(std::memory_order_acquire) != nullptr &&
        GetCurrentThreadId() == g_mfg.curDispatchTid.load(std::memory_order_relaxed))
    {
        uint32_t w = (g_mfg.recentCopyHead++) & (EngineState::RECENT_COPY_CAP - 1u);
        g_mfg.recentCopies[w] = { dst.ptr, src.ptr, num };
    }
    auto origFn = resolveDevCopySimple(dev);
    origFn(dev, num, dst, src, heapType);
}

static bool ensureDevCopyHookedLocked(ID3D12Device* dev) {
    if (!dev) return false;
    void** dvt = *(void***)dev;
    if (!dvt) return false;
    auto curFn = (EngineState::PfnDevCopySimple)dvt[24];
    if (curFn == &hook_MfgCopyDescSimple) return true;
    if (!curFn) return false;

    auto primFn = g_mfg.origDevCopySimple.load(std::memory_order_relaxed);
    const int ovCnt = g_mfg.devCopyOverrideCount.load(std::memory_order_relaxed);
    if (!primFn) {
        g_mfg.origDevCopySimple.store(curFn, std::memory_order_release);
    } else if (curFn != primFn) {
        int found = -1;
        for (int i = 0; i < ovCnt; ++i) {
            if (g_mfg.devCopyOverrides[i].vt == dvt) {
                g_mfg.devCopyOverrides[i].orig.store(curFn, std::memory_order_release);
                found = i;
                break;
            }
        }
        if (found < 0) {
            if (ovCnt >= EngineState::MAX_DEV_COPY_OVERRIDES) return false;
            g_mfg.devCopyOverrides[ovCnt].vt = dvt;
            g_mfg.devCopyOverrides[ovCnt].orig.store(curFn, std::memory_order_release);
            g_mfg.devCopyOverrideCount.store(ovCnt + 1, std::memory_order_release);
        }
    }
    DWORD oldP = 0;
    if (!VirtualProtect(&dvt[24], sizeof(void*), PAGE_READWRITE, &oldP)) return false;
    InterlockedExchangePointer(&dvt[24], (void*)&hook_MfgCopyDescSimple);
    if (oldP != PAGE_READWRITE) VirtualProtect(&dvt[24], sizeof(void*), oldP, &oldP);
    return true;
}

static void STDMETHODCALLTYPE hook_MfgSetHeaps(ID3D12GraphicsCommandList* cl, UINT numHeaps, ID3D12DescriptorHeap* const* heaps) {
    if (cl == g_mfg.curDispatchCl.load(std::memory_order_acquire) && heaps && numHeaps > 0) {
        const UINT cnt = std::min<UINT>(numHeaps, 2u);
        g_mfg.curAmdHeapCount = cnt;
        for (UINT i = 0; i < cnt; ++i) {
            g_mfg.curAmdHeaps[i] = heaps[i];
            if (heaps[i] && heaps[i]->GetDesc().Type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) {
                g_mfg.curAmdHeapCpu = heaps[i]->GetCPUDescriptorHandleForHeapStart().ptr;
                g_mfg.curAmdHeapGpu = heaps[i]->GetGPUDescriptorHandleForHeapStart().ptr;
            }
        }
    }
    if (intel_xmx::isInVulkanIsland(cl)) return;
    ID3D12GraphicsCommandList* targetCl = intel_xmx::getActiveTargetCl(cl);
    auto fn = g_mfg.origSetHeaps.load(std::memory_order_relaxed);
    const int ovCnt = g_mfg.clVtOverrideCount.load(std::memory_order_relaxed);
    if (ovCnt > 0) {
        std::atomic_thread_fence(std::memory_order_acquire);
        void** vt = *(void***)cl;
        for (int i = 0; i < ovCnt; ++i) {
            if (g_mfg.clVtOverrides[i].vt == vt) {
                fn = g_mfg.clVtOverrides[i].origSetHeaps.load(std::memory_order_acquire);
                break;
            }
        }
    }
    fn(targetCl, numHeaps, heaps);
}

static void STDMETHODCALLTYPE hook_MfgSetRootSig(ID3D12GraphicsCommandList* cl, ID3D12RootSignature* rs) {
    if (cl == g_mfg.curDispatchCl.load(std::memory_order_acquire)) {
        g_mfg.curAmdRootSig = rs;
    }
    if (intel_xmx::isInVulkanIsland(cl)) return;
    ID3D12GraphicsCommandList* targetCl = intel_xmx::getActiveTargetCl(cl);
    auto fn = g_mfg.origSetRootSig.load(std::memory_order_relaxed);
    const int ovCnt = g_mfg.clVtOverrideCount.load(std::memory_order_relaxed);
    if (ovCnt > 0) {
        std::atomic_thread_fence(std::memory_order_acquire);
        void** vt = *(void***)cl;
        for (int i = 0; i < ovCnt; ++i) {
            if (g_mfg.clVtOverrides[i].vt == vt) {
                fn = g_mfg.clVtOverrides[i].origSetRootSig.load(std::memory_order_acquire);
                break;
            }
        }
    }
    fn(targetCl, rs);
}

static void STDMETHODCALLTYPE hook_MfgSetRootTbl(ID3D12GraphicsCommandList* cl, UINT slot, D3D12_GPU_DESCRIPTOR_HANDLE gh) {
    if (cl == g_mfg.curDispatchCl.load(std::memory_order_acquire) && slot < 4u) {
        g_mfg.curAmdRootTbl[slot] = gh.ptr;
    }
    if (intel_xmx::isInVulkanIsland(cl)) return;
    ID3D12GraphicsCommandList* targetCl = intel_xmx::getActiveTargetCl(cl);
    auto fn = g_mfg.origSetRootTbl.load(std::memory_order_relaxed);
    const int ovCnt = g_mfg.clVtOverrideCount.load(std::memory_order_relaxed);
    if (ovCnt > 0) {
        std::atomic_thread_fence(std::memory_order_acquire);
        void** vt = *(void***)cl;
        for (int i = 0; i < ovCnt; ++i) {
            if (g_mfg.clVtOverrides[i].vt == vt) {
                fn = g_mfg.clVtOverrides[i].origSetRootTbl.load(std::memory_order_acquire);
                break;
            }
        }
    }
    fn(targetCl, slot, gh);
}

static void STDMETHODCALLTYPE hook_MfgSetCBV(ID3D12GraphicsCommandList* cl, UINT slot, D3D12_GPU_VIRTUAL_ADDRESS addr) {
    if (cl == g_mfg.curDispatchCl.load(std::memory_order_acquire)) {
        const auto* cp = g_mfg.activeDispatchCtx;
        const auto* sl = cp ? activeScaleSlot(cp->scale) : nullptr;
        const int pid = g_mfg.curClPassId;
        if (sl && sl->cbGpuAddr != 0 && pid >= 0) {
            // pass0, pass152, pass190 bind b0 at slot=2 and b1 (CsTensorSizes) at slot=3;
            // all other 188 passes bind ONLY b1 (CsTensorSizes) at slot=1 or slot=2.
            const bool isTensorSizes = (pid == 0 || pid == 152 || pid == 190) ? (slot == 3u) : (slot == 1u || slot == 2u);
            if (isTensorSizes) {
                addr = sl->cbGpuAddr;
            }
        }
        if (slot < 4u) {
            g_mfg.curAmdCbv[slot] = addr;
        }
    }
    if (intel_xmx::isInVulkanIsland(cl)) return;
    ID3D12GraphicsCommandList* targetCl = intel_xmx::getActiveTargetCl(cl);
    auto cbvFn = g_mfg.origSetCBV.load(std::memory_order_relaxed);
    const int ovCnt = g_mfg.clVtOverrideCount.load(std::memory_order_relaxed);
    if (ovCnt > 0) {
        std::atomic_thread_fence(std::memory_order_acquire);
        void** vt = *(void***)cl;
        for (int i = 0; i < ovCnt; ++i) {
            if (g_mfg.clVtOverrides[i].vt == vt) {
                cbvFn = g_mfg.clVtOverrides[i].origSetCBV.load(std::memory_order_acquire);
                break;
            }
        }
    }
    cbvFn(targetCl, slot, addr);
}

static const char kDiagInspHlsl[] =
    "cbuffer B0 : register(b0) {\n"
    "  uint2 renderSize; uint2 displaySize;\n"
    "  int reset; uint tf; int hudAtt; int flags;\n"
    "  float2 minMaxLum; float2 rectMin; float2 rectMax; uint2 pad1;\n"
    "};\n"
    "Texture2D<float4> t1_rgb0 : register(t1);\n"
    "Texture2D<float4> t2_rgb1 : register(t2);\n"
    "Texture2D<float2> t3_f0   : register(t3);\n"
    "Texture2D<float2> t4_f1   : register(t4);\n"
    "Texture2D<uint2>  t5_s0   : register(t5);\n"
    "Texture2D<uint2>  t6_s1   : register(t6);\n"
    "Texture2D<float4> t7_ui   : register(t7);\n"
    "RWByteAddressBuffer Out   : register(u0);\n"
    "float3 s2l(float3 c) { float3 x = max(c, 0.0f); return x * (x * (x * 0.305306011f + 0.682171111f) + 0.012522878f); }\n"
    "float hudA(float3 a, float3 b) {\n"
    "  float3 d = abs(a - b);\n"
    "  float thr = (tf == 0u) ? 0.006f : ((tf == 2u) ? 0.005f : 0.002f);\n"
    "  if (max(d.r, max(d.g, d.b)) <= thr) return 0.0f;\n"
    "  float3 la = (tf == 0u) ? s2l(a) : max(a, 0.0f);\n"
    "  float3 lb = (tf == 0u) ? s2l(b) : max(b, 0.0f);\n"
    "  float3 mx = max(la, lb); float3 mn = min(la, lb);\n"
    "  float3 rt = float3(mx.r>1e-6f?mn.r/mx.r:1.0f, mx.g>1e-6f?mn.g/mx.g:1.0f, mx.b>1e-6f?mn.b/mx.b:1.0f);\n"
    "  float3 rel = saturate((1.0f - rt) * 10.0f);\n"
    "  return max(rel.r, max(rel.g, rel.b));\n"
    "}\n"
    "[numthreads(1,1,1)]\n"
    "void main() {\n"
    "  uint W, H, fW, fH;\n"
    "  t1_rgb0.GetDimensions(W, H);\n"
    "  t3_f0.GetDimensions(fW, fH);\n"
    "  int2 c = int2(W / 2u, H / 2u);\n"
    "  float3 c0 = t1_rgb0.Load(int3(c, 0)).rgb;\n"
    "  float3 c1 = t2_rgb1.Load(int3(c, 0)).rgb;\n"
    "  float3 ui = t7_ui.Load(int3(c, 0)).rgb;\n"
    "  float2 f0 = t3_f0.Load(int3(int2(fW / 2u, fH / 2u), 0)).xy;\n"
    "  float2 f1 = t4_f1.Load(int3(int2(fW / 2u, fH / 2u), 0)).xy;\n"
    "  float aC = hudA(c1, ui);\n"
    "  uint hiCnt = 0u;\n"
    "  uint midCnt = 0u;\n"
    "  uint staleSameCnt = 0u;\n"
    "  uint badValCnt = 0u;\n"
    "  uint rgb1Lit = 0u;\n"
    "  uint rgb1Any = 0u;\n"
    "  uint uiLit = 0u;\n"
    "  float sumDiff = 0.0f;\n"
    "  float maxF = 0.0f;\n"
    "  [loop] for (uint gy = 1u; gy <= 5u; ++gy) {\n"
    "    [loop] for (uint gx = 1u; gx <= 5u; ++gx) {\n"
    "      int2 p = int2((W * gx) / 6u, (H * gy) / 6u);\n"
    "      float3 p0 = t1_rgb0.Load(int3(p, 0)).rgb;\n"
    "      float3 p1 = t2_rgb1.Load(int3(p, 0)).rgb;\n"
    "      float3 pu = t7_ui.Load(int3(p, 0)).rgb;\n"
    "      if (!isfinite(p1.r) || !isfinite(p1.g) || !isfinite(p1.b)) badValCnt++;\n"
    "      float3 d01 = abs(p1 - p0);\n"
    "      if (max(d01.r, max(d01.g, d01.b)) < 0.002f) staleSameCnt++;\n"
    "      float3 d1u = abs(p1 - pu);\n"
    "      sumDiff += max(d1u.r, max(d1u.g, d1u.b));\n"
    "      float m1 = max(p1.r, max(p1.g, p1.b));\n"
    "      if (m1 > 0.004f)  rgb1Lit++;\n"
    "      if (m1 > 0.0002f) rgb1Any++;\n"
    "      if (max(pu.r, max(pu.g, pu.b)) > 0.015f) uiLit++;\n"
    "      float a = hudA(p1, pu);\n"
    "      if (a >= 0.999f) hiCnt++;\n"
    "      if (a >= 0.350f) midCnt++;\n"
    "      int2 fp = int2((fW * gx) / 6u, (fH * gy) / 6u);\n"
    "      float2 fv = t3_f0.Load(int3(fp, 0)).xy;\n"
    "      uint sW, sH; t5_s0.GetDimensions(sW, sH);\n"
    "      int2 sp = int2((sW * gx) / 6u, (sH * gy) / 6u);\n"
    "      uint2 rs = t5_s0.Load(int3(sp, 0));\n"
    "      float2 sv = (rs.x != 2080340991u && rs.y >= 1u) ? float2(f16tof32(rs.x & 0xFFFFu), f16tof32(rs.x >> 16u)) : float2(0.0f, 0.0f);\n"
    "      if (!isfinite(sv.x) || !isfinite(sv.y) || abs(sv.x) > 4.0f || abs(sv.y) > 4.0f) sv = float2(0.0f, 0.0f);\n"
    "      maxF = max(maxF, max(length(fv), length(sv)));\n"
    "    }\n"
    "  }\n"
    "  Out.Store4(0,  uint4(renderSize.x, renderSize.y, displaySize.x, displaySize.y));\n"
    "  Out.Store4(16, uint4((uint)reset, tf, (uint)hudAtt, (uint)flags));\n"
    "  Out.Store4(32, asuint(float4(rectMin.x, rectMin.y, rectMax.x, rectMax.y)));\n"
    "  Out.Store4(48, uint4(W, H, hiCnt | (uiLit << 8u) | (rgb1Lit << 16u) | (rgb1Any << 24u), asuint(aC)));\n"
    "  Out.Store4(64, asuint(float4(c0.r, c0.g, c0.b, maxF)));\n"
    "  Out.Store4(80, asuint(float4(c1.r, c1.g, c1.b, f0.x)));\n"
    "  Out.Store4(96, asuint(float4(ui.r, ui.g, ui.b, f0.y)));\n"
    "  Out.Store4(112, asuint(float4(f1.x, f1.y, minMaxLum.x, minMaxLum.y)));\n"
    "  Out.Store4(128, uint4(midCnt | (staleSameCnt << 8u) | (badValCnt << 16u), asuint(sumDiff * 0.04f), 0u, 0u));\n"
    "}\n";

static ID3DBlob* ensureDiagInspCsBlob() {
    std::lock_guard<std::mutex> lk(g_mfg.diagInspCsMtx);
    if (g_mfg.diagInspCsBlob) {
        g_mfg.diagInspCsBlob->AddRef();
        return g_mfg.diagInspCsBlob;
    }
    using PfnD3DCompile = HRESULT (WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*,
                                            LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
    HMODULE hc = LoadLibraryExA("d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!hc) hc = LoadLibraryA("d3dcompiler_47.dll");
    auto pCompile = hc ? (PfnD3DCompile)GetProcAddress(hc, "D3DCompile") : nullptr;
    if (!pCompile) return nullptr;
    ID3DBlob* cs = nullptr; ID3DBlob* err = nullptr;
    // D3DCOMPILE_OPTIMIZATION_LEVEL0 (1<<14) | D3DCOMPILE_SKIP_VALIDATION (1<<1) = 0x4002u:
    // compiles single-thread diagnostic shader in ~5-10ms instead of 114-360ms with identical output.
    HRESULT hr = pCompile(kDiagInspHlsl, sizeof(kDiagInspHlsl) - 1, "noexcuse_insp", nullptr, nullptr,
                          "main", "cs_5_0", 0x4002u, 0, &cs, &err);
    if (err) {
        if (FAILED(hr) && g_mfg.log) g_mfg.log("[RDNA-MLFG] [PASS190-INSPECT] compile err: %s\n", (const char*)err->GetBufferPointer());
        err->Release();
    }
    if (FAILED(hr) || !cs) return nullptr;
    g_mfg.diagInspCsBlob = cs;
    g_mfg.diagInspCsBlob->AddRef();
    return g_mfg.diagInspCsBlob;
}

static DWORD WINAPI pass190PrewarmProc(LPVOID param) {
    auto* cp = (EngineState::ContextPsos*)param;
    if (!cp) return 0;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    auto sleepCancelable = [&](int ms) -> bool {
        for (int rem = ms; rem > 0; rem -= 15) {
            if (InterlockedCompareExchange(&cp->prewarmCancel, 0, 0) != 0) return false;
            Sleep(rem > 15 ? 15 : rem);
        }
        return InterlockedCompareExchange(&cp->prewarmCancel, 0, 0) == 0;
    };
    // Defer 30ms so short-lived probe contexts exit with zero wasted work, while precompiling the
    // diagnostic/HUDLess inspector CS blob BEFORE seq==6 arrives on the render thread (0.0ms render-thread compile!).
    if (!sleepCancelable(30)) return 0;

    // Precompile diagnostic/HUDLess inspector HLSL blob once on CPU (0 GPU/device lock!).
    if (ID3DBlob* b = ensureDiagInspCsBlob()) {
        b->Release();
    }
    // Wait another 370ms so initial gameplay frames / active multiplier + diagInspPso compile with zero UMD lock contention.
    if (!sleepCancelable(370)) return 0;

    EngineState::Pass190Set* ps = cp->set4k.hasDesc ? &cp->set4k : (cp->set8k.hasDesc ? &cp->set8k : nullptr);
    if (!ps) return 0;

    // Prewarm HUD-FIX cs_5_0 and Depth-Aware kDepthLinHlsl asynchronously on the background thread
    if (g_mfg.hudFixEnabled && !g_mfg.hudFixFailed && cp->fgDevice && hasPostHudComposite()) {
        if (!g_mfg.hudPso && !g_mfg.hudDev) {
            ensureHudFixPipeline(cp->fgDevice);
        }
    }
    if (isAnyDepthConsumerWanted() && !g_mfg.depthCaptureFailed.load(std::memory_order_acquire) && cp->fgDevice) {
        launchDepthPrewarmAsync(cp->fgDevice);
    }

    const int  curM     = g_mfg.multiplier.load(std::memory_order_acquire);
    const bool curAdapt = (g_mfg.adaptiveActive.load(std::memory_order_acquire) != 0);
    const bool curDepth = isDepthAwareWanted();
    const bool curGuard = isFgGuardWanted();
    EngineState::Pass190PsoId order[13] = {
        EngineState::PSO_ADAPT_CLEAN,  EngineState::PSO_ADAPT,
        EngineState::PSO_MULTI_CLEAN6, EngineState::PSO_MULTI_CLEAN5,
        EngineState::PSO_MULTI_CLEAN4, EngineState::PSO_MULTI_CLEAN3,
        EngineState::PSO_MULTI6,       EngineState::PSO_MULTI5,
        EngineState::PSO_MULTI4,       EngineState::PSO_MULTI3,
        EngineState::PSO_NOHUD_POST,   EngineState::PSO_T50_CUSTOM,
        EngineState::PSO_T50_ANTIGHOST
    };
    auto prioClean = curAdapt
        ? (curGuard ? EngineState::PSO_ADAPT_CLEAN_D
                    : (curDepth ? EngineState::PSO_ADAPT_CLEAN_Z : EngineState::PSO_ADAPT_CLEAN))
        : (curGuard
            ? ((curM == 3) ? EngineState::PSO_MULTI_CLEAN_D3
             : (curM == 4) ? EngineState::PSO_MULTI_CLEAN_D4
             : (curM == 5) ? EngineState::PSO_MULTI_CLEAN_D5 : EngineState::PSO_MULTI_CLEAN_D6)
            : (curDepth
                ? ((curM == 3) ? EngineState::PSO_MULTI_CLEAN_Z3
                 : (curM == 4) ? EngineState::PSO_MULTI_CLEAN_Z4
                 : (curM == 5) ? EngineState::PSO_MULTI_CLEAN_Z5 : EngineState::PSO_MULTI_CLEAN_Z6)
                : ((curM == 3) ? EngineState::PSO_MULTI_CLEAN3
                 : (curM == 4) ? EngineState::PSO_MULTI_CLEAN4
                 : (curM == 5) ? EngineState::PSO_MULTI_CLEAN5 : EngineState::PSO_MULTI_CLEAN6)));
    auto prioFull  = curAdapt
        ? (curGuard ? EngineState::PSO_ADAPT_D
                    : (curDepth ? EngineState::PSO_ADAPT_Z : EngineState::PSO_ADAPT))
        : (curGuard
            ? ((curM == 3) ? EngineState::PSO_MULTI_D3
             : (curM == 4) ? EngineState::PSO_MULTI_D4
             : (curM == 5) ? EngineState::PSO_MULTI_D5 : EngineState::PSO_MULTI_D6)
            : (curDepth
                ? ((curM == 3) ? EngineState::PSO_MULTI_Z3
                 : (curM == 4) ? EngineState::PSO_MULTI_Z4
                 : (curM == 5) ? EngineState::PSO_MULTI_Z5 : EngineState::PSO_MULTI_Z6)
                : ((curM == 3) ? EngineState::PSO_MULTI3
                 : (curM == 4) ? EngineState::PSO_MULTI4
                 : (curM == 5) ? EngineState::PSO_MULTI5 : EngineState::PSO_MULTI6)));

    auto warmOne = [&](EngineState::Pass190PsoId id, int pauseMs) -> bool {
        if (InterlockedCompareExchange(&cp->prewarmCancel, 0, 0) != 0) return false;
        if (ps->psos[id].load(std::memory_order_acquire)) return true;
        getOrCreatePso(cp, ps, id);
        return sleepCancelable(pauseMs); // yield between PSOs so UMD shader compiler never starves active frames
    };
    if (!warmOne(prioClean, 40)) return 0;
    if (!warmOne(prioFull,  40)) return 0;
    if (!warmOne(EngineState::PSO_T50_ANTIGHOST, 40)) return 0;
    if (!warmOne(EngineState::PSO_T50_CUSTOM, 40)) return 0;
    for (auto id : order) {
        if (id == prioClean || id == prioFull || id == EngineState::PSO_T50_ANTIGHOST || id == EngineState::PSO_T50_CUSTOM) continue;
        if (!warmOne(id, 45)) return 0;
    }
    // Gently precompile Depth-Aware (Z) and FG Guard (D) variants in the background so toggling them live
    // in the HUD menu never triggers a 100-190 ms synchronous UMD compile hitch on the render thread.
    // Under DLSSG bridge (where OptiScaler may recreate features across setting changes), defer the 20
    // optional Z/D variants unless a depth consumer is already enabled to avoid UMD compiler contention.
    if (!g_mfg.dlssgBridgeActive.load(std::memory_order_relaxed) || isAnyDepthConsumerWanted()) {
        if (!sleepCancelable(150)) return 0;
        EngineState::Pass190PsoId optOrder[20] = {
            EngineState::PSO_ADAPT_CLEAN_Z,  EngineState::PSO_ADAPT_Z,
            EngineState::PSO_ADAPT_CLEAN_D,  EngineState::PSO_ADAPT_D,
            EngineState::PSO_MULTI_CLEAN_Z3, EngineState::PSO_MULTI_CLEAN_Z4,
            EngineState::PSO_MULTI_CLEAN_Z5, EngineState::PSO_MULTI_CLEAN_Z6,
            EngineState::PSO_MULTI_Z3,       EngineState::PSO_MULTI_Z4,
            EngineState::PSO_MULTI_Z5,       EngineState::PSO_MULTI_Z6,
            EngineState::PSO_MULTI_CLEAN_D3, EngineState::PSO_MULTI_CLEAN_D4,
            EngineState::PSO_MULTI_CLEAN_D5, EngineState::PSO_MULTI_CLEAN_D6,
            EngineState::PSO_MULTI_D3,       EngineState::PSO_MULTI_D4,
            EngineState::PSO_MULTI_D5,       EngineState::PSO_MULTI_D6
        };
        for (auto id : optOrder) {
            if (id == prioClean || id == prioFull) continue;
            if (!warmOne(id, 35)) return 0;
        }
    }
    return 0;
}

static bool runDiagPass190Inspector(
    ID3D12Device* dev,
    ID3D12GraphicsCommandList* cl,
    D3D12_GPU_DESCRIPTOR_HANDLE srvTableGpu,
    D3D12_GPU_VIRTUAL_ADDRESS cbvB0,
    EngineState::PfnClSetRootSig setRootSigFn,
    EngineState::PfnClSetPSO psoFn,
    EngineState::PfnClSetRootTbl setRootTblFn,
    EngineState::PfnClSetCBV cbvFn,
    EngineState::PfnClDispatch dispFn)
{
    const bool wantGuard = !g_mfg.hudlessGuardChecked &&
                           (g_mfg.disableHudlessCfg.load(std::memory_order_relaxed) == 0) &&
                           g_mfg.hudlessCurrentlyAttached.load(std::memory_order_acquire) &&
                           !g_mfg.autoDisableHudless.load(std::memory_order_relaxed);
    if ((!g_mfg.pacingDiagEnabled && !wantGuard) || g_mfg.diagInspFailed || !dev || !cl) return false;
    const uint64_t seq = ++g_mfg.diagInspSeq;
    const bool hitDiag  = g_mfg.pacingDiagEnabled && (seq == 15ULL || (seq % 120ULL) == 0ULL);
    const bool hitGuard = wantGuard && ((seq >= 6ULL && seq <= 38ULL && ((seq - 6ULL) % 8ULL) == 0ULL) ||
                                        (seq > 38ULL && (seq % 30ULL) == 0ULL && seq <= 18000ULL));
    if (!hitDiag && !hitGuard) return false;

    if (g_mfg.diagInspPending && g_mfg.diagInspRb && (seq >= g_mfg.diagInspLastDispatchSeq + 4ULL)) {
        const uint32_t* u = nullptr;
        D3D12_RANGE rr = { 0, 144 };
        if (SUCCEEDED(g_mfg.diagInspRb->Map(0, &rr, (void**)&u)) && u) {
            const float* f = (const float*)u;
            const uint32_t hiCnt        = (u[14] & 0xFFu);
            const uint32_t uiLit        = ((u[14] >> 8u) & 0xFFu);
            const uint32_t rgb1Lit      = ((u[14] >> 16u) & 0xFFu);
            const uint32_t rgb1Any      = ((u[14] >> 24u) & 0xFFu);
            const uint32_t midCnt       = (u[32] & 0xFFu);
            const uint32_t staleSameCnt = ((u[32] >> 8u) & 0xFFu);
            const uint32_t badValCnt    = ((u[32] >> 16u) & 0xFFu);
            const float    meanAbsDiff  = std::isfinite(f[33]) ? f[33] : 0.0f;
            const int hudAtt = (int)u[6];
            if (wantGuard || g_mfg.pacingDiagEnabled) {
                onB0HudAttObserved(hudAtt);
            }
            if (wantGuard && hudAtt != 0) {
                const bool isReset = ((int)u[4] != 0);
                const float maxFlow = f[19];
                const bool hasRealGameplayMotion = (seq >= 180ULL && std::isfinite(maxFlow) && maxFlow > 0.0032f);
                const bool hasActiveMotionNow    = (seq >= 14ULL  && std::isfinite(maxFlow) && maxFlow > 0.0050f);
                const bool corruptVal        = (badValCnt >= 1u);
                const bool exactZeroBroken   = (rgb1Any == 0u && uiLit >= 4u);
                // Only treat moderate hi/mid grid diff as broken when HUDLess itself is dim/empty (rgb1Lit < 6);
                // a live, illuminated, frame-updating 3D HUDLess under a full-screen 2D menu/pause/map/vignette
                // (e.g. Cyberpunk 2077 FSR 3.1 -> MLFG 4.0.2 with rgb1Lit=25/25, staleSame=3/25) must NEVER false-trip!
                // However, if active gameplay motion (hasRealGameplayMotion && staleSame < 16) STILL yields near-total
                // full-screen mismatch (hiCnt >= 23/25, midCnt >= 24/25, meanAbsDiff >= 0.075), HUDLess is from an
                // incompatible tonemap/post-process stage (e.g. OptiScaler Extended HUDFix in PoE 2: hiCnt=25/25,
                // meanDiff=0.098), causing pass190 earlyBypass on ~100% of pixels -> detach it!
                const bool mismatchBroken    = (rgb1Lit < 6u && uiLit >= 6u && (hiCnt >= 14u || midCnt >= 18u || (midCnt >= 14u && meanAbsDiff > 0.06f)));
                const bool tonemapMismatch   = (hasRealGameplayMotion && rgb1Lit >= 6u && uiLit >= 8u && staleSameCnt < 16u && hiCnt >= 23u && midCnt >= 24u && meanAbsDiff >= 0.075f);
                const bool staleFrozenBroken = (std::isfinite(maxFlow) && maxFlow > 0.008f && uiLit >= 8u && staleSameCnt >= 23u);
                const bool brokenHudless     = corruptVal || exactZeroBroken || mismatchBroken || tonemapMismatch || staleFrozenBroken;
                // Static/low-flow persistent exact-zero HUDLess (e.g. Cyberpunk 2077 native FSR4 where black HUDLess
                // yields maxFlow=0.0020 while standing still or after startup): allow detaching once past the initial
                // loading-screen grace window (seq >= 210) when presentColor is clearly illuminated (uiLit >= 10 and
                // meanAbsDiff >= 0.025 or hiCnt >= 14). Keep hudlessGuardConfirmedGameplayTrip = false on the 1st static
                // trip so a very long loading screen still self-heals on reset=1 / 12s timer once real gameplay starts!
                const bool staticExactZeroBroken = (seq >= 210ULL && exactZeroBroken && uiLit >= 10u && (meanAbsDiff >= 0.025f || hiCnt >= 14u));
                if (g_mfg.log && g_mfg.hudlessGuardProbeLogCount < 4 &&
                    (g_mfg.hudlessGuardProbeLogCount == 0 || (hasRealGameplayMotion && g_mfg.hudlessGuardProbeLogCount == 1) || brokenHudless)) {
                    g_mfg.hudlessGuardProbeLogCount++;
                    g_mfg.log("[RDNA-MLFG] [HUDLESS-PROBE] seq=%llu rgb1Any=%u/25 rgb1Lit=%u/25 uiLit=%u/25 hiCnt=%u/25 midCnt=%u/25 staleSame=%u/25 badVal=%u meanDiff=%.3f maxFlow=%.4f reset=%d\n",
                        (unsigned long long)seq, rgb1Any, rgb1Lit, uiLit, hiCnt, midCnt, staleSameCnt, badValCnt, meanAbsDiff, maxFlow, isReset ? 1 : 0);
                }
                const bool cleanHealthyHudless = hasRealGameplayMotion && !isReset &&
                                                 (rgb1Any >= 1u && uiLit >= 8u && badValCnt == 0u && staleSameCnt < 23u &&
                                                  ((hiCnt <= 10u && midCnt <= 14u) || (rgb1Lit >= 12u && staleSameCnt < 16u && hiCnt <= 14u)));
                const bool motionConfirmed = (hasRealGameplayMotion || hasActiveMotionNow);
                if (cleanHealthyHudless) {
                    // Require 3 consecutive clean samples DURING active gameplay motion (seq>=180 && maxFlow>0.0032f)
                    // before locking OK so static menus/warmup frames never disable the guard prematurely.
                    g_mfg.hudlessGuardBlackStreak = std::max(0, g_mfg.hudlessGuardBlackStreak - 2);
                    g_mfg.hudlessGuardOkStreak++;
                    if (g_mfg.hudlessGuardOkStreak >= 3) {
                        g_mfg.hudlessGuardChecked = true;
                        g_mfg.hudlessGuardBlackStreak = 0;
                        g_mfg.hudlessGuardStatus.store(1, std::memory_order_release); // OK
                    }
                } else if (!isReset && ((brokenHudless && motionConfirmed) || staticExactZeroBroken)) {
                    // Broken HUDLess detected during confirmed gameplay motion (exact-zero, NaN/Inf, stale/frozen buffer,
                    // or high/mid-level tonemap/content mismatch) OR persistent static exact-zero past seq >= 210.
                    g_mfg.hudlessGuardOkStreak = 0;
                    g_mfg.hudlessGuardBlackStreak++;
                    if (g_mfg.hudlessGuardBlackStreak >= 4) {
                        g_mfg.autoDisableHudless.store(true, std::memory_order_release);
                        g_mfg.hudlessGuardChecked = true;
                        g_mfg.hudlessGuardTrips++;
                        g_mfg.hudlessGuardTripTick = GetTickCount64();
                        if (motionConfirmed || g_mfg.hudlessGuardTrips >= 2) {
                            g_mfg.hudlessGuardConfirmedGameplayTrip = true;
                        }
                        const char* reasonStr = exactZeroBroken ? (motionConfirmed ? "exact-zero" : "static exact-zero")
                            : (corruptVal ? "corrupt-NaN"
                            : (staleFrozenBroken ? "stale-frozen"
                            : (tonemapMismatch ? "tonemap/post-process mismatch (full-screen bypass)" : "non-zero mismatch")));
                        if (g_mfg.log) {
                            g_mfg.log("[RDNA-MLFG] AUTO-HUDLESS-GUARD: Detached broken %s HUDLess texture (rgb1Any=%u/25 uiLit=%u/25 hiCnt=%u/25 midCnt=%u/25 staleSame=%u/25 badVal=%u meanDiff=%.3f maxFlow=%.4f seq=%llu) -> switching to presentColor fallback for true MLFG interpolation!\n",
                                reasonStr, rgb1Any, uiLit, hiCnt, midCnt, staleSameCnt, badValCnt, meanAbsDiff, maxFlow, (unsigned long long)seq);
                        }
                    }
                } else {
                    // Ambiguous frame (loading/warmup/static menu/reset): hysteresis decay rather than instant wipe or runaway
                    g_mfg.hudlessGuardOkStreak = 0;
                    if (g_mfg.hudlessGuardBlackStreak > 0) g_mfg.hudlessGuardBlackStreak--;
                }
            }
            if (g_mfg.pacingDiagEnabled && g_mfg.log) {
                g_mfg.log("[RDNA-MLFG] [PASS190-INSPECT] reset=%d tf=%u hudAtt=%d flags=0x%X rect=(%.2f,%.2f)-(%.2f,%.2f) ren=%ux%u disp=%ux%u tex=%ux%u | rgb0=(%.3f,%.3f,%.3f) rgb1=(%.3f,%.3f,%.3f) hudUi=(%.3f,%.3f,%.3f) | f0=(%.4f,%.4f) f1=(%.4f,%.4f) maxF=%.4f | hudAlphaC=%.3f grid>=0.99=%u/25 lit(rgb1=%u,ui=%u) lum=(%.1f,%.1f)\n",
                    (int)u[4], u[5], hudAtt, u[7],
                    f[8], f[9], f[10], f[11],
                    u[0], u[1], u[2], u[3], u[12], u[13],
                    f[16], f[17], f[18], f[20], f[21], f[22], f[24], f[25], f[26],
                    f[23], f[27], f[28], f[29], f[19], f[15], hiCnt, rgb1Lit, uiLit, f[30], f[31]);
            }
            D3D12_RANGE wr = { 0, 0 };
            g_mfg.diagInspRb->Unmap(0, &wr);
        }
        g_mfg.diagInspPending = false;
        if (!g_mfg.pacingDiagEnabled && g_mfg.hudlessGuardChecked) return false;
    }
    if (!g_mfg.pacingDiagEnabled && seq >= 18000ULL) {
        g_mfg.hudlessGuardChecked = true;
        if (g_mfg.hudlessCurrentlyAttached.load(std::memory_order_relaxed) &&
            !g_mfg.autoDisableHudless.load(std::memory_order_relaxed)) {
            g_mfg.hudlessGuardStatus.store(1, std::memory_order_release);
        }
        return false;
    }

    if (!g_mfg.diagInspPso || g_mfg.diagInspDev != dev) {
        if (g_mfg.diagInspPso) { g_mfg.diagInspPso->Release(); g_mfg.diagInspPso = nullptr; }
        if (g_mfg.diagInspRs)  { g_mfg.diagInspRs->Release();  g_mfg.diagInspRs = nullptr; }
        if (g_mfg.diagInspGpu) { g_mfg.diagInspGpu->Release(); g_mfg.diagInspGpu = nullptr; }
        if (g_mfg.diagInspRb)  { g_mfg.diagInspRb->Release();  g_mfg.diagInspRb = nullptr; }
        g_mfg.diagInspDev = nullptr;
        g_mfg.diagInspPending = false;
        ID3DBlob* cs = ensureDiagInspCsBlob();
        if (!cs) { g_mfg.diagInspFailed = true; return false; }

        D3D12_DESCRIPTOR_RANGE srvRange = {};
        srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srvRange.NumDescriptors = 7;
        srvRange.BaseShaderRegister = 1; // t1..t7
        D3D12_ROOT_PARAMETER rp[3] = {};
        rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        rp[0].DescriptorTable = { 1, &srvRange };
        rp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        rp[1].Descriptor = { 0, 0 }; // b0
        rp[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        rp[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        rp[2].Descriptor = { 0, 0 }; // u0
        rp[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        D3D12_ROOT_SIGNATURE_DESC rsd = { 3, rp, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
        ID3DBlob* sig = nullptr; ID3DBlob* serr = nullptr;
        HRESULT hr = zero_touch::dynD3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &serr);
        if (serr) serr->Release();
        if (FAILED(hr) || !sig) { cs->Release(); g_mfg.diagInspFailed = true; return false; }
        hr = dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&g_mfg.diagInspRs));
        sig->Release();
        if (FAILED(hr) || !g_mfg.diagInspRs) { cs->Release(); g_mfg.diagInspFailed = true; return false; }

        D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = g_mfg.diagInspRs;
        pd.CS = { cs->GetBufferPointer(), cs->GetBufferSize() };
        hr = dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&g_mfg.diagInspPso));
        cs->Release();
        if (FAILED(hr) || !g_mfg.diagInspPso) { g_mfg.diagInspFailed = true; return false; }

        D3D12_HEAP_PROPERTIES dhp = { D3D12_HEAP_TYPE_DEFAULT };
        D3D12_HEAP_PROPERTIES rhp = { D3D12_HEAP_TYPE_READBACK };
        D3D12_RESOURCE_DESC bd = {};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = 256; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1;
        bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        if (FAILED(dev->CreateCommittedResource(&dhp, D3D12_HEAP_FLAG_NONE, &bd,
                D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&g_mfg.diagInspGpu)))) {
            g_mfg.diagInspFailed = true; return false;
        }
        bd.Flags = D3D12_RESOURCE_FLAG_NONE;
        if (FAILED(dev->CreateCommittedResource(&rhp, D3D12_HEAP_FLAG_NONE, &bd,
                D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&g_mfg.diagInspRb)))) {
            g_mfg.diagInspFailed = true; return false;
        }
        g_mfg.diagInspDev = dev;
    }

    D3D12_RESOURCE_BARRIER b0 = {};
    b0.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b0.Transition = { g_mfg.diagInspGpu, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS };
    cl->ResourceBarrier(1, &b0);

    setRootSigFn(cl, g_mfg.diagInspRs);
    psoFn(cl, g_mfg.diagInspPso);
    setRootTblFn(cl, 0, srvTableGpu);
    cbvFn(cl, 1, cbvB0);
    cl->SetComputeRootUnorderedAccessView(2, g_mfg.diagInspGpu->GetGPUVirtualAddress());
    dispFn(cl, 1, 1, 1);

    D3D12_RESOURCE_BARRIER b1 = {};
    b1.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b1.Transition = { g_mfg.diagInspGpu, 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE };
    cl->ResourceBarrier(1, &b1);
    cl->CopyBufferRegion(g_mfg.diagInspRb, 0, g_mfg.diagInspGpu, 0, 144);
    D3D12_RESOURCE_BARRIER b2 = {};
    b2.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b2.Transition = { g_mfg.diagInspGpu, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON };
    cl->ResourceBarrier(1, &b2);

    g_mfg.diagInspPending = true;
    g_mfg.diagInspLastDispatchSeq = seq;
    return true;
}

static bool tryFusedMultiDispatch(
    ID3D12GraphicsCommandList* cl,
    EngineState::ContextPsos* cp,
    EngineState::Pass190Set* ps,
    ID3D12PipelineState* psoT50,
    UINT gx, UINT gy, UINT gz,
    int matchedOv,
    EngineState::PfnClDispatch dispFn,
    EngineState::PfnClSetPSO psoFn)
{
    if (!cp || !ps || !cp->fgDevice) return false;
    if (cp->multiDescInc == 0) {
        cp->multiDescInc = cp->fgDevice->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    if (cp->multiDescInc == 0 || !g_mfg.curDispatchOut) return false;
    if (g_mfg.curAmdHeapCount == 0 || g_mfg.curAmdHeapCpu == 0 || g_mfg.curAmdHeapGpu == 0 || !g_mfg.curAmdRootSig) return false;
    if (g_mfg.curAmdRootTbl[0] < g_mfg.curAmdHeapGpu || g_mfg.curAmdRootTbl[1] < g_mfg.curAmdHeapGpu) return false;
    if (g_mfg.curAmdCbv[2] == 0 || g_mfg.curAmdCbv[3] == 0) return false;

    const bool isAdapt        = g_mfg.curDispatchAdaptive;
    const int  mult           = g_mfg.curDispatchMult;
    const bool isFused2x      = (!isAdapt && mult <= 2);
    const bool useAdaptLayout = isAdapt || isFused2x;
    const int  s              = g_mfg.curDispatchSlot;
    const int  synthCnt       = isAdapt ? std::clamp(g_mfg.curDispatchAdaptSynthCnt, 1, 6) : (isFused2x ? 1 : (mult - 1));
    const int  extraCnt       = useAdaptLayout ? (synthCnt - 1) : (mult - 2);
    if (extraCnt > 0 && !g_mfg.extraUavCapable) return false;
    if ((!useAdaptLayout && extraCnt < 1) || extraCnt < 0 || extraCnt > MAX_EXTRA_FRAMES) return false;
    if (extraCnt > 0 && (s < 0 || s >= RING_SLOTS)) return false;
    for (int e = 0; e < extraCnt; ++e) {
        if (!g_mfg.extraRing[s][e]) return false;
    }

    auto copyFn = resolveDevCopySimple(cp->fgDevice);
    if (!copyFn) return false;

    const UINT inc = cp->multiDescInc;
    const SIZE_T uavBaseCpu = g_mfg.curAmdHeapCpu + (SIZE_T)(g_mfg.curAmdRootTbl[0] - g_mfg.curAmdHeapGpu);
    const SIZE_T srvBaseCpu = g_mfg.curAmdHeapCpu + (SIZE_T)(g_mfg.curAmdRootTbl[1] - g_mfg.curAmdHeapGpu);

    auto findCapturedSrc = [&](SIZE_T targetDst) -> SIZE_T {
        const uint32_t head = g_mfg.recentCopyHead;
        const uint32_t avail = std::min<uint32_t>(head, EngineState::RECENT_COPY_CAP);
        for (uint32_t k = 1; k <= avail; ++k) {
            const auto& r = g_mfg.recentCopies[(head - k) & (EngineState::RECENT_COPY_CAP - 1u)];
            if (r.num == 0) continue;
            if (targetDst >= r.dst && targetDst < r.dst + (SIZE_T)r.num * inc) {
                return r.src + (targetDst - r.dst);
            }
        }
        return 0;
    };

    const SIZE_T capU0 = findCapturedSrc(uavBaseCpu + 0u * inc);
    SIZE_T capT[7] = {};
    for (int k = 0; k < 7; ++k) {
        capT[k] = findCapturedSrc(srvBaseCpu + (SIZE_T)(k + 1) * inc);
    }
    if (capU0 == 0 || capT[0] == 0 || capT[1] == 0 || capT[2] == 0 || capT[3] == 0 || capT[4] == 0 || capT[5] == 0) {
        if (!g_mfg.multiFallbackLogged && g_mfg.log) {
            g_mfg.multiFallbackLogged = true;
            g_mfg.log("[RDNA-MLFG] MFG: pass190_multi descriptor capture incomplete (u0=%d t1..t6=%d%d%d%d%d%d) -> fallback to multi-dispatch\n",
                capU0 ? 1 : 0, capT[0]?1:0, capT[1]?1:0, capT[2]?1:0, capT[3]?1:0, capT[4]?1:0, capT[5]?1:0);
        }
        return false;
    }
    const bool hasT7 = (capT[6] != 0);
    const bool cpuHudless = g_mfg.hudlessCurrentlyAttached.load(std::memory_order_acquire);
    if (!hasT7 && cpuHudless) {
        if (!g_mfg.hasT7MissingLogged && g_mfg.log) {
            g_mfg.hasT7MissingLogged = true;
            g_mfg.log("[RDNA-MLFG] MFG: HUDLess=YES active but t7 SRV missing from recent copies (head=%u cap=%u) -> fallback to multi-dispatch to preserve HUDLess!\n",
                g_mfg.recentCopyHead, EngineState::RECENT_COPY_CAP);
        }
        return false;
    }
    if (!hasT7) capT[6] = capT[1]; // safe valid dummy SRV when HUDLess=NO

    const bool postHudComposited = hasPostHudComposite();
    // Decide HUDLess=YES vs HUDLess=NO BEFORE lazy resource & PSO creation!
    const bool noHudlessNow = !cpuHudless && !postHudComposited;

    if (!ensureMultiResources(cp, noHudlessNow)) return false;
    if (noHudlessNow && !cp->ghostMaskBuf) return false;

    const bool wantDepth   = isDepthAwareWanted();
    const bool wantFgGuard = isFgGuardWanted();
    const EngineState::Pass190PsoId multiId = useAdaptLayout
        ? (wantFgGuard ? EngineState::PSO_ADAPT_D : (wantDepth ? EngineState::PSO_ADAPT_Z : EngineState::PSO_ADAPT))
        : (wantFgGuard
            ? ((mult == 3) ? EngineState::PSO_MULTI_D3
             : (mult == 4) ? EngineState::PSO_MULTI_D4
             : (mult == 5) ? EngineState::PSO_MULTI_D5 : EngineState::PSO_MULTI_D6)
            : (wantDepth
                ? ((mult == 3) ? EngineState::PSO_MULTI_Z3
                 : (mult == 4) ? EngineState::PSO_MULTI_Z4
                 : (mult == 5) ? EngineState::PSO_MULTI_Z5 : EngineState::PSO_MULTI_Z6)
                : ((mult == 3) ? EngineState::PSO_MULTI3
                 : (mult == 4) ? EngineState::PSO_MULTI4
                 : (mult == 5) ? EngineState::PSO_MULTI5 : EngineState::PSO_MULTI6)));
    const EngineState::Pass190PsoId cleanId = useAdaptLayout
        ? (wantFgGuard ? EngineState::PSO_ADAPT_CLEAN_D : (wantDepth ? EngineState::PSO_ADAPT_CLEAN_Z : EngineState::PSO_ADAPT_CLEAN))
        : (wantFgGuard
            ? ((mult == 3) ? EngineState::PSO_MULTI_CLEAN_D3
             : (mult == 4) ? EngineState::PSO_MULTI_CLEAN_D4
             : (mult == 5) ? EngineState::PSO_MULTI_CLEAN_D5 : EngineState::PSO_MULTI_CLEAN_D6)
            : (wantDepth
                ? ((mult == 3) ? EngineState::PSO_MULTI_CLEAN_Z3
                 : (mult == 4) ? EngineState::PSO_MULTI_CLEAN_Z4
                 : (mult == 5) ? EngineState::PSO_MULTI_CLEAN_Z5 : EngineState::PSO_MULTI_CLEAN_Z6)
                : ((mult == 3) ? EngineState::PSO_MULTI_CLEAN3
                 : (mult == 4) ? EngineState::PSO_MULTI_CLEAN4
                 : (mult == 5) ? EngineState::PSO_MULTI_CLEAN5 : EngineState::PSO_MULTI_CLEAN6)));
    ID3D12PipelineState* activeMultiPso = nullptr;
    bool useCleanPso = false;
    if (!noHudlessNow) {
        activeMultiPso = getOrCreatePso(cp, ps, cleanId);
        useCleanPso = (activeMultiPso != nullptr);
    }
    if (!activeMultiPso) {
        activeMultiPso = getOrCreatePso(cp, ps, multiId);
        useCleanPso = false;
    }
    if (!activeMultiPso) return false;

    const uint32_t sliceIdx = (cp->multiSliceSeq++) & 15u;
    const SIZE_T sliceCpu = cp->multiHeap->GetCPUDescriptorHandleForHeapStart().ptr + (SIZE_T)(sliceIdx * 20u) * inc;
    const UINT64 sliceGpu = cp->multiHeap->GetGPUDescriptorHandleForHeapStart().ptr + (UINT64)(sliceIdx * 20u) * inc;

    // 1. Copy u0 (ScratchBuffer) & t1..t7 directly from AMD's non-shader-visible CPU heap into our shader-visible slice!
    //    Slice layout (20 descriptors): [0..8] = u0..u8, [9..15] = t1..t7, [16..17] = t8..t9
    copyFn(cp->fgDevice, 1, {sliceCpu + 0u * inc}, {capU0}, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    for (int k = 0; k < 7; ++k) {
        copyFn(cp->fgDevice, 1, {sliceCpu + (SIZE_T)(9 + k) * inc}, {capT[k]}, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }

    // 1b. Bind t8 (depth0 = Frame 0 log2(z)) & t9 (depth1 = Frame 1 log2(z)) when Depth-Aware OR Halo Guard is active!
    //     Match exact frameID when populated so Async=ON NEVER binds a 1-frame-ahead Z-buffer!
    bool depthReady = false;
    if (isAnyDepthConsumerWanted() && g_mfg.depthValidFrames.load(std::memory_order_acquire) >= 2) {
        std::lock_guard<std::mutex> dlk(g_mfg.depthMtx);
        int s0 = -1;
        int s1 = -1;
        const uint64_t wantFid = g_mfg.curDispatchFrameId;
        if (wantFid != 0ULL && g_mfg.depthLastPrepFrameId != 0ULL) {
            for (int i = 0; i < EngineState::DEPTH_RING_SLOTS; ++i) {
                if (g_mfg.depthSlotValid[i] && g_mfg.depthSlotFrameId[i] == wantFid) {
                    s1 = i;
                    break;
                }
            }
            if (s1 >= 0 && !g_mfg.depthSlotReset[s1]) {
                const int pIdx = g_mfg.depthSlotPrevIdx[s1];
                if (pIdx >= 0 && pIdx < EngineState::DEPTH_RING_SLOTS && pIdx != s1 &&
                    g_mfg.depthSlotValid[pIdx] && g_mfg.depthSlotFrameId[pIdx] == g_mfg.depthSlotPrevFrameId[s1]) {
                    s0 = pIdx;
                }
            }
        } else {
            s0 = g_mfg.depthPrevSlot.load(std::memory_order_acquire);
            s1 = g_mfg.depthCurSlot.load(std::memory_order_acquire);
        }
        if (g_mfg.depthDev == cp->fgDevice &&
            s0 >= 0 && s0 < EngineState::DEPTH_RING_SLOTS &&
            s1 >= 0 && s1 < EngineState::DEPTH_RING_SLOTS &&
            s0 != s1 &&
            g_mfg.depthRing[s0] && g_mfg.depthRing[s1])
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC dsv = {};
            dsv.Format = DXGI_FORMAT_R16G16_FLOAT;
            dsv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            dsv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            dsv.Texture2D.MipLevels = 1;
            cp->fgDevice->CreateShaderResourceView(g_mfg.depthRing[s0], &dsv, {sliceCpu + 16u * inc});
            cp->fgDevice->CreateShaderResourceView(g_mfg.depthRing[s1], &dsv, {sliceCpu + 17u * inc});
            depthReady = true;
            if (!g_mfg.depthMultiLogged && g_mfg.log) {
                g_mfg.depthMultiLogged = true;
                g_mfg.log("[RDNA-MLFG] DEPTH-AWARE: Bound t8/t9 logZ (%ux%u) into pass190_multi!\n", g_mfg.depthW, g_mfg.depthH);
            }
        }
    }
    if (!depthReady) {
        copyFn(cp->fgDevice, 1, {sliceCpu + 16u * inc}, {capT[1]}, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        copyFn(cp->fgDevice, 1, {sliceCpu + 17u * inc}, {capT[1]}, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }

    // 2. Create UAVs u1 (out0), u2..u5 (extraRing[s][0..3]), u6 (curHudRaw or dummy out0), u7 (ghostMaskBuf), u8 (extraRing[s][4] or dummy out0)
    D3D12_UNORDERED_ACCESS_VIEW_DESC uavOut = {};
    uavOut.Format = hudFixStripSrgb(g_mfg.curDispatchOut->GetDesc().Format);
    uavOut.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    cp->fgDevice->CreateUnorderedAccessView(g_mfg.curDispatchOut, nullptr, &uavOut, {sliceCpu + 1u * inc});

    D3D12_UNORDERED_ACCESS_VIEW_DESC uavEx = {};
    uavEx.Format = hudFixStripSrgb(g_mfg.extraFmt);
    uavEx.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    for (int e = 0; e < 4; ++e) {
        ID3D12Resource* res = (e < extraCnt && s >= 0) ? g_mfg.extraRing[s][e] : g_mfg.curDispatchOut;
        const D3D12_UNORDERED_ACCESS_VIEW_DESC* vd = (e < extraCnt && s >= 0) ? &uavEx : &uavOut;
        cp->fgDevice->CreateUnorderedAccessView(res, nullptr, vd, {sliceCpu + (SIZE_T)(2 + e) * inc});
    }
    const bool fuseHudRaw = (g_mfg.curHudRaw != nullptr && g_mfg.hudRawUavCapable);
    cp->fgDevice->CreateUnorderedAccessView(
        fuseHudRaw ? g_mfg.curHudRaw : g_mfg.curDispatchOut,
        nullptr, fuseHudRaw ? &uavEx : &uavOut, {sliceCpu + 6u * inc});
    if (noHudlessNow && cp->ghostMaskBuf) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC uavGm = {};
        uavGm.Format = DXGI_FORMAT_R32_TYPELESS;
        uavGm.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        uavGm.Buffer.FirstElement = 0;
        uavGm.Buffer.NumElements = 1024u * 544u * 2u;
        uavGm.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        cp->fgDevice->CreateUnorderedAccessView(cp->ghostMaskBuf, nullptr, &uavGm, {sliceCpu + 7u * inc});
    } else {
        copyFn(cp->fgDevice, 1, {sliceCpu + 7u * inc}, {capU0}, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    {
        ID3D12Resource* res5 = (extraCnt >= 5 && s >= 0 && g_mfg.extraRing[s][4]) ? g_mfg.extraRing[s][4] : g_mfg.curDispatchOut;
        const D3D12_UNORDERED_ACCESS_VIEW_DESC* vd5 = (extraCnt >= 5 && s >= 0 && g_mfg.extraRing[s][4]) ? &uavEx : &uavOut;
        cp->fgDevice->CreateUnorderedAccessView(res5, nullptr, vd5, {sliceCpu + 8u * inc});
    }

    auto setHeapsFn   = (matchedOv >= 0) ? g_mfg.clVtOverrides[matchedOv].origSetHeaps.load(std::memory_order_acquire)   : g_mfg.origSetHeaps.load(std::memory_order_relaxed);
    auto setRootSigFn = (matchedOv >= 0) ? g_mfg.clVtOverrides[matchedOv].origSetRootSig.load(std::memory_order_acquire) : g_mfg.origSetRootSig.load(std::memory_order_relaxed);
    auto setRootTblFn = (matchedOv >= 0) ? g_mfg.clVtOverrides[matchedOv].origSetRootTbl.load(std::memory_order_acquire) : g_mfg.origSetRootTbl.load(std::memory_order_relaxed);
    auto cbvFn        = (matchedOv >= 0) ? g_mfg.clVtOverrides[matchedOv].origSetCBV.load(std::memory_order_acquire)     : g_mfg.origSetCBV.load(std::memory_order_relaxed);

    // 3. Batch transition extraRing (+ curHudRaw if fused): COMMON -> UNORDERED_ACCESS
    D3D12_RESOURCE_BARRIER bIn[MAX_EXTRA_FRAMES + 1] = {};
    UINT nB = 0;
    for (int e = 0; e < extraCnt; ++e) {
        bIn[nB].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[nB++].Transition = {g_mfg.extraRing[s][e], D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
    }
    if (fuseHudRaw) {
        bIn[nB].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[nB++].Transition = {g_mfg.curHudRaw, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
    }
    if (nB > 0) cl->ResourceBarrier(nB, bIn);

    // 4. Bind fused pass190_multi / pass190_adaptive pipeline & execute ONE SINGLE DISPATCH!
    //    b2[0]: bit 0=writeHudRaw, bit 1=forceNoHudless, bit 2=depthValid, bit 3=antiGhost, bit 4=isAdaptive
    //    b2[1]: numOutsDyn (1..6), b2[2..7]: float t[0..5]
    const uint32_t multiFlags = (fuseHudRaw ? 1u : 0u) | (noHudlessNow ? 2u : 0u) | (depthReady ? 4u : 0u) | (isAntiGhostWanted() ? 8u : 0u) | (useAdaptLayout ? 16u : 0u);
    uint32_t multiConsts[8] = { multiFlags, (uint32_t)synthCnt, 0u, 0u, 0u, 0u, 0u, 0u };
    if (useAdaptLayout) {
        for (int k = 0; k < 6; ++k) {
            float tv = (isAdapt && k < synthCnt) ? std::clamp(g_mfg.curDispatchAdaptT[k], 0.01f, 0.99f) : 0.5f;
            memcpy(&multiConsts[2 + k], &tv, sizeof(float));
        }
    }
    ID3D12DescriptorHeap* myHeaps[1] = { cp->multiHeap };
    setHeapsFn(cl, 1, myHeaps);
    setRootSigFn(cl, cp->multiRootSig);
    psoFn(cl, activeMultiPso);
    setRootTblFn(cl, 0, {sliceGpu});
    setRootTblFn(cl, 1, {sliceGpu + 9ULL * inc});
    cbvFn(cl, 2, g_mfg.curAmdCbv[2]);
    cbvFn(cl, 3, g_mfg.curAmdCbv[3]);
    cl->SetComputeRoot32BitConstants(4, 8, multiConsts, 0);
    dispFn(cl, gx, gy, gz);

    // 4b. Dedicated No-HUDLess UI/Ghost/Dialogue/Wipe post-pass: runs ONLY when HUDLess=NO AND presentCallback=NO
    //     (0.000 ms on both HUDLess=YES games and presentCallback/HUD-FIX games like Mafia 4!)
    if (noHudlessNow && cp->ghostMaskBuf) {
        if (ID3D12PipelineState* noHudPostPso = getOrCreatePso(cp, ps, EngineState::PSO_NOHUD_POST)) {
            D3D12_RESOURCE_BARRIER uavBar = {};
            uavBar.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            uavBar.UAV.pResource = nullptr;
            cl->ResourceBarrier(1, &uavBar);
            psoFn(cl, noHudPostPso);
            uint32_t postConsts[8];
            memcpy(postConsts, multiConsts, sizeof(postConsts));
            postConsts[0] = multiFlags | (uint32_t(std::clamp(mult, 3, 6)) << 8u);
            cl->SetComputeRoot32BitConstants(4, 8, postConsts, 0);
            dispFn(cl, gx, gy, gz);
        }
    }

    if (g_mfg.pacingDiagEnabled || (!g_mfg.hudlessGuardChecked && hasT7 && !g_mfg.autoDisableHudless.load(std::memory_order_relaxed))) {
        runDiagPass190Inspector(cp->fgDevice, cl, {sliceGpu + 9ULL * inc}, g_mfg.curAmdCbv[2],
            setRootSigFn, psoFn, setRootTblFn, cbvFn, dispFn);
    }

    // 5. Batch transition extraRing (+ curHudRaw if fused): UNORDERED_ACCESS -> COMMON
    if (nB > 0) {
        D3D12_RESOURCE_BARRIER bOut[MAX_EXTRA_FRAMES + 1] = {};
        for (UINT i = 0; i < nB; ++i) {
            bOut[i] = bIn[i];
            bOut[i].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            bOut[i].Transition.StateAfter  = D3D12_RESOURCE_STATE_COMMON;
        }
        cl->ResourceBarrier(nB, bOut);
    }

    if (g_mfg.curHudRaw && !fuseHudRaw) {
        copyOutToExtra(cl, g_mfg.curHudRaw);
    }

    // 6. Restore AMD's exact descriptor heap, root signature, PSO, and root bindings!
    setHeapsFn(cl, g_mfg.curAmdHeapCount, g_mfg.curAmdHeaps);
    setRootSigFn(cl, g_mfg.curAmdRootSig);
    psoFn(cl, psoT50);
    setRootTblFn(cl, 0, {g_mfg.curAmdRootTbl[0]});
    setRootTblFn(cl, 1, {g_mfg.curAmdRootTbl[1]});
    cbvFn(cl, 2, g_mfg.curAmdCbv[2]);
    cbvFn(cl, 3, g_mfg.curAmdCbv[3]);

    if (!g_mfg.multiDispatchLogged && g_mfg.log) {
        g_mfg.multiDispatchLogged = true;
        g_mfg.log("[RDNA-MLFG] MFG: Fused 1-dispatch pass190_multi ACTIVE (%dX -> %d frames, ZERO CopyResource, clean=%d, hudRawFused=%d, t7=%d)\n",
            mult, synthCnt, useCleanPso ? 1 : 0, fuseHudRaw ? 1 : 0, hasT7 ? 1 : 0);
    }
    if (!isFused2x) g_mfg.dispatchedExtra = true;
    return true;
}

static bool tryFsr31FusedMultiDispatch(
    ID3D12GraphicsCommandList* cl,
    EngineState::ContextPsos* cp,
    UINT gx, UINT gy, UINT gz,
    int matchedOv,
    EngineState::PfnClDispatch dispFn,
    EngineState::PfnClSetPSO psoFn)
{
    if (!cp || !cp->fsr31.active || !cp->fsr31.fiCaptured || !cp->fgDevice) return false;
    if (cp->multiDescInc == 0) {
        cp->multiDescInc = cp->fgDevice->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    if (cp->multiDescInc == 0 || !g_mfg.curDispatchOut) return false;
    if (g_mfg.curAmdHeapCount == 0 || g_mfg.curAmdHeapCpu == 0 || g_mfg.curAmdHeapGpu == 0 || !g_mfg.curAmdRootSig) return false;
    if (g_mfg.curAmdRootTbl[1] < g_mfg.curAmdHeapGpu) return false;

    const bool isAdapt  = g_mfg.curDispatchAdaptive;
    const int  mult     = g_mfg.curDispatchMult;
    const int  s        = g_mfg.curDispatchSlot;
    const int  synthCnt = isAdapt ? std::clamp(g_mfg.curDispatchAdaptSynthCnt, 1, 6) : std::clamp(mult - 1, 1, 5);
    const int  extraCnt = std::max(0, synthCnt - 1);
    if (extraCnt > 0 && !g_mfg.extraUavCapable) return false;
    if (extraCnt > MAX_EXTRA_FRAMES) return false;
    if (extraCnt > 0 && (s < 0 || s >= RING_SLOTS)) return false;
    for (int e = 0; e < extraCnt; ++e) {
        if (!g_mfg.extraRing[s][e]) return false;
    }

    auto copyFn = resolveDevCopySimple(cp->fgDevice);
    if (!copyFn) return false;

    const UINT inc = cp->multiDescInc;
    const SIZE_T srvBaseCpu = g_mfg.curAmdHeapCpu + (SIZE_T)(g_mfg.curAmdRootTbl[1] - g_mfg.curAmdHeapGpu);
    auto findCapturedSrc = [&](SIZE_T targetDst) -> SIZE_T {
        const uint32_t head = g_mfg.recentCopyHead;
        const uint32_t avail = std::min<uint32_t>(head, EngineState::RECENT_COPY_CAP);
        for (uint32_t k = 1; k <= avail; ++k) {
            const auto& r = g_mfg.recentCopies[(head - k) & (EngineState::RECENT_COPY_CAP - 1u)];
            if (r.num == 0) continue;
            if (targetDst >= r.dst && targetDst < r.dst + (SIZE_T)r.num * inc) {
                return r.src + (targetDst - r.dst);
            }
        }
        return 0;
    };

    // PSO 15 (Inpainting) SRVs: t0 = r_optical_flow_scd, t1 = r_inpainting_pyramid, t2 = r_present_backbuffer
    const SIZE_T capScd = findCapturedSrc(srvBaseCpu + 0u * inc);
    const SIZE_T capInp = findCapturedSrc(srvBaseCpu + 1u * inc);
    SIZE_T       capBb  = findCapturedSrc(srvBaseCpu + 2u * inc);
    if (capScd == 0 || capInp == 0) return false;
    if (capBb == 0) capBb = cp->fsr31.fiCapT[5]; // fallback to r_curr_color

    const D3D12_GPU_VIRTUAL_ADDRESS cbFiAddr = (g_mfg.curAmdCbv[2] != 0) ? g_mfg.curAmdCbv[2] : cp->fsr31.fiCbv0;
    if (cbFiAddr == 0) return false;

    if (!fsr31_mfg::createMultiPipeline(cp->fgDevice, cp->fsr31.multiRootSig, cp->fsr31.multiPso, cp->fsr31.multiHeap)) {
        return false;
    }

    const uint32_t sliceIdx = (cp->fsr31.sliceSeq++) & 15u;
    const SIZE_T sliceCpu = cp->fsr31.multiHeap->GetCPUDescriptorHandleForHeapStart().ptr + (SIZE_T)(sliceIdx * 17u) * inc;
    const UINT64 sliceGpu = cp->fsr31.multiHeap->GetGPUDescriptorHandleForHeapStart().ptr + (UINT64)(sliceIdx * 17u) * inc;

    // UAVs [0..6]: u0 = out0, u1..u5 = extraRing[s][0..4], u6 = curHudRaw (or dummy out0)
    D3D12_UNORDERED_ACCESS_VIEW_DESC uavOut = {};
    uavOut.Format = hudFixStripSrgb(g_mfg.curDispatchOut->GetDesc().Format);
    uavOut.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    cp->fgDevice->CreateUnorderedAccessView(g_mfg.curDispatchOut, nullptr, &uavOut, {sliceCpu + 0u * inc});

    D3D12_UNORDERED_ACCESS_VIEW_DESC uavEx = {};
    uavEx.Format = hudFixStripSrgb(g_mfg.extraFmt);
    uavEx.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    for (int e = 0; e < 5; ++e) {
        ID3D12Resource* res = (e < extraCnt && s >= 0 && g_mfg.extraRing[s][e]) ? g_mfg.extraRing[s][e] : g_mfg.curDispatchOut;
        const D3D12_UNORDERED_ACCESS_VIEW_DESC* vd = (e < extraCnt && s >= 0 && g_mfg.extraRing[s][e]) ? &uavEx : &uavOut;
        cp->fgDevice->CreateUnorderedAccessView(res, nullptr, vd, {sliceCpu + (SIZE_T)(1 + e) * inc});
    }
    const bool fuseHudRaw = (g_mfg.curHudRaw != nullptr && g_mfg.hudRawUavCapable);
    cp->fgDevice->CreateUnorderedAccessView(
        fuseHudRaw ? g_mfg.curHudRaw : g_mfg.curDispatchOut,
        nullptr, fuseHudRaw ? &uavEx : &uavOut, {sliceCpu + 6u * inc});

    // SRVs [7..16]: t0..t6 from PSO 13, t7 = inpainting_pyramid, t8 = optical_flow_scd, t9 = present_backbuffer
    for (int k = 0; k < 7; ++k) {
        copyFn(cp->fgDevice, 1, {sliceCpu + (SIZE_T)(7 + k) * inc}, {cp->fsr31.fiCapT[k]}, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    copyFn(cp->fgDevice, 1, {sliceCpu + 14u * inc}, {capInp}, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    copyFn(cp->fgDevice, 1, {sliceCpu + 15u * inc}, {capScd}, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    copyFn(cp->fgDevice, 1, {sliceCpu + 16u * inc}, {capBb},  D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    auto setHeapsFn   = (matchedOv >= 0) ? g_mfg.clVtOverrides[matchedOv].origSetHeaps.load(std::memory_order_acquire)   : g_mfg.origSetHeaps.load(std::memory_order_relaxed);
    auto setRootSigFn = (matchedOv >= 0) ? g_mfg.clVtOverrides[matchedOv].origSetRootSig.load(std::memory_order_acquire) : g_mfg.origSetRootSig.load(std::memory_order_relaxed);
    auto setRootTblFn = (matchedOv >= 0) ? g_mfg.clVtOverrides[matchedOv].origSetRootTbl.load(std::memory_order_acquire) : g_mfg.origSetRootTbl.load(std::memory_order_relaxed);
    auto cbvFn        = (matchedOv >= 0) ? g_mfg.clVtOverrides[matchedOv].origSetCBV.load(std::memory_order_acquire)     : g_mfg.origSetCBV.load(std::memory_order_relaxed);

    D3D12_RESOURCE_BARRIER bIn[MAX_EXTRA_FRAMES + 1] = {};
    UINT nB = 0;
    for (int e = 0; e < extraCnt; ++e) {
        bIn[nB].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[nB++].Transition = {g_mfg.extraRing[s][e], D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
    }
    if (fuseHudRaw) {
        bIn[nB].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[nB++].Transition = {g_mfg.curHudRaw, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
    }
    if (nB > 0) cl->ResourceBarrier(nB, bIn);

    const bool noHudlessNow = !g_mfg.hudlessCurrentlyAttached.load(std::memory_order_acquire) && !hasPostHudComposite();
    const uint32_t multiFlags = (fuseHudRaw ? 1u : 0u) | (noHudlessNow ? 2u : 0u);
    uint32_t multiConsts[8] = { multiFlags, (uint32_t)synthCnt, 0u, 0u, 0u, 0u, 0u, 0u };
    for (int k = 0; k < 6; ++k) {
        float tv = 0.5f;
        if (isAdapt) {
            tv = (k < synthCnt) ? std::clamp(g_mfg.curDispatchAdaptT[k], 0.01f, 0.99f) : 0.5f;
        } else if (k < synthCnt && mult >= 2) {
            tv = (float)(k + 1) / (float)mult;
        }
        memcpy(&multiConsts[2 + k], &tv, sizeof(float));
    }

    ID3D12DescriptorHeap* myHeaps[1] = { cp->fsr31.multiHeap };
    setHeapsFn(cl, 1, myHeaps);
    setRootSigFn(cl, cp->fsr31.multiRootSig);
    psoFn(cl, cp->fsr31.multiPso);
    setRootTblFn(cl, 0, {sliceGpu});
    setRootTblFn(cl, 1, {sliceGpu + 7ULL * inc});
    cbvFn(cl, 2, cbFiAddr);
    cl->SetComputeRoot32BitConstants(3, 8, multiConsts, 0);
    dispFn(cl, gx, gy, gz);

    if (nB > 0) {
        D3D12_RESOURCE_BARRIER bOut[MAX_EXTRA_FRAMES + 1] = {};
        for (UINT i = 0; i < nB; ++i) {
            bOut[i] = bIn[i];
            bOut[i].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            bOut[i].Transition.StateAfter  = D3D12_RESOURCE_STATE_COMMON;
        }
        cl->ResourceBarrier(nB, bOut);
    }
    if (g_mfg.curHudRaw && !fuseHudRaw) {
        copyOutToExtra(cl, g_mfg.curHudRaw);
    }

    // Restore AMD's exact descriptor heap, root signature, PSO, and root bindings
    setHeapsFn(cl, g_mfg.curAmdHeapCount, g_mfg.curAmdHeaps);
    setRootSigFn(cl, g_mfg.curAmdRootSig);
    psoFn(cl, cp->fsr31.psoInpainting);
    setRootTblFn(cl, 0, {g_mfg.curAmdRootTbl[0]});
    setRootTblFn(cl, 1, {g_mfg.curAmdRootTbl[1]});
    cbvFn(cl, 2, g_mfg.curAmdCbv[2]);

    if (!cp->fsr31.loggedActive && g_mfg.log) {
        cp->fsr31.loggedActive = true;
        g_mfg.log("[RDNA-MLFG] FSR31-MFG: Fused SM6.0 1-dispatch multi-t ACTIVE (%dX -> %d frames, adapt=%d, hudRawFused=%d)\n",
            mult, synthCnt, isAdapt ? 1 : 0, fuseHudRaw ? 1 : 0);
    }
    g_mfg.dispatchedExtra = true;
    return true;
}

static void STDMETHODCALLTYPE hook_MfgDispatch(ID3D12GraphicsCommandList* cl, UINT gx, UINT gy, UINT gz) {
    auto dispFn = g_mfg.origDispatch.load(std::memory_order_relaxed);
    const int ovCnt = g_mfg.clVtOverrideCount.load(std::memory_order_relaxed);
    int matchedOv = -1;
    if (ovCnt > 0) {
        std::atomic_thread_fence(std::memory_order_acquire);
        void** vt = *(void***)cl;
        for (int i = 0; i < ovCnt; ++i) {
            if (g_mfg.clVtOverrides[i].vt == vt) {
                dispFn = g_mfg.clVtOverrides[i].origDispatch.load(std::memory_order_acquire);
                matchedOv = i;
                break;
            }
        }
    }
    if (cl == g_mfg.curDispatchCl.load(std::memory_order_acquire)) {
        auto* cp = g_mfg.activeDispatchCtx;
        // Intel Arc XMX (Vulkan VK_KHR_cooperative_matrix): intercept closed 31-pass FP8 island [156..186]
        if (intel_xmx::isActive() && cp) {
            const int pid = g_mfg.curClPassId;
            if (intel_xmx::isIslandPass(pid)) {
                const auto* sl = activeScaleSlot(cp->scale);
                UINT vgx = gx, vgy = gy;
                if (sl && pid >= 0 && pid < 190) {
                    const auto& sd = sl->disp[pid];
                    if (sd.kind == 1)      { vgx = sd.gx; vgy = sd.gy; }
                    else if (sd.kind == 4) { vgx = std::max(vgx, sd.gx); }
                }
                if (!intel_xmx::isInVulkanIsland(cl)) {
                    auto setHeapsFn   = (matchedOv >= 0) ? g_mfg.clVtOverrides[matchedOv].origSetHeaps.load(std::memory_order_acquire)   : g_mfg.origSetHeaps.load(std::memory_order_relaxed);
                    auto setRootSigFn = (matchedOv >= 0) ? g_mfg.clVtOverrides[matchedOv].origSetRootSig.load(std::memory_order_acquire) : g_mfg.origSetRootSig.load(std::memory_order_relaxed);
                    intel_xmx::beginIslandSplit(cl, cp->fgDevice, g_mfg.curAmdHeaps, g_mfg.curAmdHeapCount, g_mfg.curAmdRootSig, setHeapsFn, setRootSigFn);
                }
                if (intel_xmx::isInVulkanIsland(cl)) {
                    intel_xmx::recordIslandPass(pid, vgx, vgy, gz, sl ? sl->neuralW : 0u, sl ? sl->neuralH : 0u);
                    if (pid == intel_xmx::ISLAND_END_PASS) {
                        intel_xmx::leaveIslandToTail();
                    }
                    g_mfg.curClPassId = -1;
                    return;
                }
            } else if (intel_xmx::isInVulkanIsland(cl) && pid > intel_xmx::ISLAND_END_PASS) {
                intel_xmx::leaveIslandToTail();
            }
        }
        ID3D12GraphicsCommandList* targetCl = intel_xmx::getActiveTargetCl(cl);
        // FSR 3.1.6 MFG Fallback: capture PSO 13 (FrameInterpolation) SRVs & intercept PSO 15 (Inpainting) for 3x-6x / Adaptive!
        if (cp && cp->fsr31.active) {
            if (cp->fsr31.psoFrameInterp && g_mfg.curClPso == cp->fsr31.psoFrameInterp) {
                if (cp->fgDevice && cp->multiDescInc == 0) {
                    cp->multiDescInc = cp->fgDevice->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
                }
                if (cp->multiDescInc > 0 && g_mfg.curAmdHeapCpu != 0 && g_mfg.curAmdHeapGpu != 0 &&
                    g_mfg.curAmdRootTbl[1] >= g_mfg.curAmdHeapGpu && g_mfg.curAmdCbv[2] != 0)
                {
                    const UINT inc = cp->multiDescInc;
                    const SIZE_T srvBaseCpu = g_mfg.curAmdHeapCpu + (SIZE_T)(g_mfg.curAmdRootTbl[1] - g_mfg.curAmdHeapGpu);
                    auto findCap = [&](SIZE_T targetDst) -> SIZE_T {
                        const uint32_t head = g_mfg.recentCopyHead;
                        const uint32_t avail = std::min<uint32_t>(head, EngineState::RECENT_COPY_CAP);
                        for (uint32_t k = 1; k <= avail; ++k) {
                            const auto& r = g_mfg.recentCopies[(head - k) & (EngineState::RECENT_COPY_CAP - 1u)];
                            if (r.num == 0) continue;
                            if (targetDst >= r.dst && targetDst < r.dst + (SIZE_T)r.num * inc) {
                                return r.src + (targetDst - r.dst);
                            }
                        }
                        return 0;
                    };
                    bool allOk = true;
                    for (int k = 0; k < 7; ++k) {
                        cp->fsr31.fiCapT[k] = findCap(srvBaseCpu + (SIZE_T)k * inc);
                        if (cp->fsr31.fiCapT[k] == 0) allOk = false;
                    }
                    cp->fsr31.fiCbv0 = g_mfg.curAmdCbv[2];
                    cp->fsr31.fiCaptured = allOk;
                }
                dispFn(targetCl, gx, gy, gz);
                return;
            }
            if (cp->fsr31.psoInpainting && g_mfg.curClPso == cp->fsr31.psoInpainting &&
                cp->fsr31.fiCaptured && g_mfg.curDispatchOut &&
                (g_mfg.curDispatchMult >= 3 || (g_mfg.curDispatchAdaptive && g_mfg.curDispatchAdaptSynthCnt >= 1)))
            {
                auto psoFn = (matchedOv >= 0)
                    ? g_mfg.clVtOverrides[matchedOv].origSetPSO.load(std::memory_order_acquire)
                    : g_mfg.origSetPSO.load(std::memory_order_relaxed);
                if (tryFsr31FusedMultiDispatch(targetCl, cp, gx, gy, gz, matchedOv, dispFn, psoFn)) {
                    cp->fsr31.fiCaptured = false;
                    return;
                }
            }
            dispFn(targetCl, gx, gy, gz);
            return;
        }
        const int s = g_mfg.curDispatchSlot;
        EngineState::Pass190Set* ps = nullptr;
        if (cp && cp->set4k.psoStock190 && g_mfg.curClPso == cp->set4k.psoStock190)      ps = &cp->set4k;
        else if (cp && cp->set8k.psoStock190 && g_mfg.curClPso == cp->set8k.psoStock190) ps = &cp->set8k;
        if (ps && g_mfg.curDispatchOut && !g_mfg.curDispatchAdaptive && g_mfg.curDispatchMult <= 2) {
            const bool noHudlessNow = !g_mfg.hudlessCurrentlyAttached.load(std::memory_order_acquire) &&
                                      !hasPostHudComposite();
            auto psoFn = (matchedOv >= 0) ? g_mfg.clVtOverrides[matchedOv].origSetPSO.load(std::memory_order_acquire)
                                          : g_mfg.origSetPSO.load(std::memory_order_relaxed);
            ID3D12PipelineState* psoBase2x = (activeScaleSlot(cp->scale) && cp->hotSwap.psoPass190Scaled)
                ? cp->hotSwap.psoPass190Scaled : ps->psoStock190;
            // Route 2X through fused 1-dispatch adaptive pipeline (synthCnt=1, extraCnt=0, ZERO extraRing/VRAM)
            // whenever Depth-Aware, Halo Guard (FgGuard), or HUDLess=NO + Anti-Ghost is enabled!
            const bool wantFused2x = isDepthAwareWanted() || isFgGuardWanted() || (noHudlessNow && isAntiGhostWanted());
            if (wantFused2x && tryFusedMultiDispatch(targetCl, cp, ps, psoBase2x, gx, gy, gz, matchedOv, dispFn, psoFn)) {
                return;
            }
            ID3D12PipelineState* psoT50 = nullptr;
            if (noHudlessNow) {
                psoT50 = getOrCreatePso(cp, ps, EngineState::PSO_T50_CUSTOM);
                if (!psoT50) psoT50 = psoBase2x;
            } else if (isAntiGhostWanted()) {
                psoT50 = getOrCreatePso(cp, ps, EngineState::PSO_T50_ANTIGHOST);
                if (!psoT50) psoT50 = psoBase2x;
            } else {
                psoT50 = psoBase2x;
            }
            if (psoT50 && psoT50 != g_mfg.curClPso) {
                psoFn(targetCl, psoT50);
            }
            if (cp && cp->fgDevice && cp->multiDescInc == 0) {
                cp->multiDescInc = cp->fgDevice->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
            }
            if ((g_mfg.pacingDiagEnabled || (!g_mfg.hudlessGuardChecked && g_mfg.hudlessCurrentlyAttached.load(std::memory_order_acquire) &&
                                             !g_mfg.autoDisableHudless.load(std::memory_order_relaxed))) &&
                cp && cp->fgDevice && cp->multiDescInc > 0 &&
                g_mfg.curAmdRootSig && g_mfg.curAmdRootTbl[1] >= g_mfg.curAmdHeapGpu && g_mfg.curAmdCbv[2] != 0)
            {
                dispFn(targetCl, gx, gy, gz);
                auto setRootSigFn = (matchedOv >= 0) ? g_mfg.clVtOverrides[matchedOv].origSetRootSig.load(std::memory_order_acquire) : g_mfg.origSetRootSig.load(std::memory_order_relaxed);
                auto setRootTblFn = (matchedOv >= 0) ? g_mfg.clVtOverrides[matchedOv].origSetRootTbl.load(std::memory_order_acquire) : g_mfg.origSetRootTbl.load(std::memory_order_relaxed);
                auto cbvFn        = (matchedOv >= 0) ? g_mfg.clVtOverrides[matchedOv].origSetCBV.load(std::memory_order_acquire)     : g_mfg.origSetCBV.load(std::memory_order_relaxed);
                if (runDiagPass190Inspector(cp->fgDevice, targetCl, {g_mfg.curAmdRootTbl[1] + 1ULL * cp->multiDescInc}, g_mfg.curAmdCbv[2],
                                            setRootSigFn, psoFn, setRootTblFn, cbvFn, dispFn)) {
                    setRootSigFn(targetCl, g_mfg.curAmdRootSig);
                    psoFn(targetCl, psoT50);
                    setRootTblFn(targetCl, 0, {g_mfg.curAmdRootTbl[0]});
                    setRootTblFn(targetCl, 1, {g_mfg.curAmdRootTbl[1]});
                    cbvFn(targetCl, 2, g_mfg.curAmdCbv[2]);
                    cbvFn(targetCl, 3, g_mfg.curAmdCbv[3]);
                }
                return;
            }
            dispFn(targetCl, gx, gy, gz);
            return;
        }
        if (ps && g_mfg.curDispatchOut && (g_mfg.curDispatchMult >= 3 || (g_mfg.curDispatchAdaptive && g_mfg.curDispatchAdaptSynthCnt >= 1))) {
            auto psoFn = (matchedOv >= 0)
                ? g_mfg.clVtOverrides[matchedOv].origSetPSO.load(std::memory_order_acquire)
                : g_mfg.origSetPSO.load(std::memory_order_relaxed);
            // Reverse chronological dispatch: write LATER sub-frames into extraRing, and leave the FIRST sub-frame
            // (3x: t33, 4x: t25, 5x: t20, 6x: t17) directly in AMD's outTex so AMD blits it straight into bb0!
            // Eliminates savedLastTex + 2 full-frame 3D-queue CopyResource passes + 4 barriers EVERY frame!
            ID3D12PipelineState* psoT50 = (activeScaleSlot(cp->scale) && cp->hotSwap.psoPass190Scaled)
                ? cp->hotSwap.psoPass190Scaled : ps->psoStock190;
            // Fast path: FUSED 1-dispatch pass190_multi (writes u1..u5 + optional u6=g0Raw directly -> ZERO CopyResource!)
            if (tryFusedMultiDispatch(targetCl, cp, ps, psoT50, gx, gy, gz, matchedOv, dispFn, psoFn)) {
                return;
            }
            auto finishExtraDispatch = [&]() {
                if (g_mfg.curHudRaw) copyOutToExtra(targetCl, g_mfg.curHudRaw);
                psoFn(targetCl, psoT50);
                g_mfg.dispatchedExtra = true;
            };
            if (g_mfg.curDispatchMult == 3 && g_mfg.extraRing[s][0]) {
                auto* p33 = getOrCreatePso(cp, ps, EngineState::PSO_T33);
                auto* p67 = getOrCreatePso(cp, ps, EngineState::PSO_T67);
                if (p33 && p67) {
                    psoFn(targetCl, p67); dispFn(targetCl, gx, gy, gz); copyOutToExtra(targetCl, g_mfg.extraRing[s][0]);
                    psoFn(targetCl, p33); dispFn(targetCl, gx, gy, gz);
                    finishExtraDispatch();
                    return;
                }
            } else if (g_mfg.curDispatchMult == 4 && g_mfg.extraRing[s][0] && g_mfg.extraRing[s][1]) {
                auto* p25 = getOrCreatePso(cp, ps, EngineState::PSO_T25);
                auto* p75 = getOrCreatePso(cp, ps, EngineState::PSO_T75);
                if (p25 && p75) {
                    psoFn(targetCl, p75);    dispFn(targetCl, gx, gy, gz); copyOutToExtra(targetCl, g_mfg.extraRing[s][1]);
                    psoFn(targetCl, psoT50); dispFn(targetCl, gx, gy, gz); copyOutToExtra(targetCl, g_mfg.extraRing[s][0]);
                    psoFn(targetCl, p25);    dispFn(targetCl, gx, gy, gz);
                    finishExtraDispatch();
                    return;
                }
            } else if (g_mfg.curDispatchMult == 5 &&
                       g_mfg.extraRing[s][0] && g_mfg.extraRing[s][1] && g_mfg.extraRing[s][2]) {
                auto* p20 = getOrCreatePso(cp, ps, EngineState::PSO_T20);
                auto* p40 = getOrCreatePso(cp, ps, EngineState::PSO_T40);
                auto* p60 = getOrCreatePso(cp, ps, EngineState::PSO_T60);
                auto* p80 = getOrCreatePso(cp, ps, EngineState::PSO_T80);
                if (p20 && p40 && p60 && p80) {
                    psoFn(targetCl, p80); dispFn(targetCl, gx, gy, gz); copyOutToExtra(targetCl, g_mfg.extraRing[s][2]);
                    psoFn(targetCl, p60); dispFn(targetCl, gx, gy, gz); copyOutToExtra(targetCl, g_mfg.extraRing[s][1]);
                    psoFn(targetCl, p40); dispFn(targetCl, gx, gy, gz); copyOutToExtra(targetCl, g_mfg.extraRing[s][0]);
                    psoFn(targetCl, p20); dispFn(targetCl, gx, gy, gz);
                    finishExtraDispatch();
                    return;
                }
            } else if (g_mfg.curDispatchMult == 6 &&
                       g_mfg.extraRing[s][0] && g_mfg.extraRing[s][1] && g_mfg.extraRing[s][2] && g_mfg.extraRing[s][3]) {
                auto* p17 = getOrCreatePso(cp, ps, EngineState::PSO_T17);
                auto* p33 = getOrCreatePso(cp, ps, EngineState::PSO_T33);
                auto* p67 = getOrCreatePso(cp, ps, EngineState::PSO_T67);
                auto* p83 = getOrCreatePso(cp, ps, EngineState::PSO_T83);
                if (p17 && p33 && p67 && p83) {
                    psoFn(targetCl, p83);    dispFn(targetCl, gx, gy, gz); copyOutToExtra(targetCl, g_mfg.extraRing[s][3]);
                    psoFn(targetCl, p67);    dispFn(targetCl, gx, gy, gz); copyOutToExtra(targetCl, g_mfg.extraRing[s][2]);
                    psoFn(targetCl, psoT50); dispFn(targetCl, gx, gy, gz); copyOutToExtra(targetCl, g_mfg.extraRing[s][1]);
                    psoFn(targetCl, p33);    dispFn(targetCl, gx, gy, gz); copyOutToExtra(targetCl, g_mfg.extraRing[s][0]);
                    psoFn(targetCl, p17);    dispFn(targetCl, gx, gy, gz);
                    finishExtraDispatch();
                    return;
                }
            }
        }
        // Skip 3 guaranteed no-op odd passes (179, 181, 183) on RDNA 2 BALANCED/FAST (activeShaderSet == 2)
        if (cp && cp->hotSwap.activeShaderSet == 2 &&
            (g_mfg.curClPassId == 179 || g_mfg.curClPassId == 181 || g_mfg.curClPassId == 183)) {
            return;
        }
        // Scaled neural pyramid (FAST): shrink pass0..pass189 dispatch grid; leave pass190 at 100% full display res!
        const auto* sl = cp ? activeScaleSlot(cp->scale) : nullptr;
        if (sl && g_mfg.curClPassId >= 0 && g_mfg.curClPassId < 190) {
            const auto& sd = sl->disp[g_mfg.curClPassId];
            if (sd.kind == 1) {
                gx = sd.gx;
                gy = sd.gy;
            } else if (sd.kind == 4) {
                gx = std::max(gx, sd.gx);
            }
        }
        g_mfg.curClPassId = -1;
        dispFn(targetCl, gx, gy, gz);
        return;
    }
    if (intel_xmx::isInVulkanIsland(cl)) return;
    dispFn(intel_xmx::getActiveTargetCl(cl), gx, gy, gz);
}

static bool ensureClVtableHookedLocked(ID3D12GraphicsCommandList* cl) {
    if (!cl) return false;
    void** clvt = *(void***)cl;
    if (!clvt) return false;

    // 1. Live slot check (zero VirtualProtect, zero table scan; automatically catches heap-address reuse & Reset swaps!)
    auto curDisp    = (EngineState::PfnClDispatch)clvt[14];
    auto curPso     = (EngineState::PfnClSetPSO)clvt[25];
    auto curHeaps   = (EngineState::PfnClSetHeaps)clvt[28];
    auto curRootSig = (EngineState::PfnClSetRootSig)clvt[29];
    auto curRootTbl = (EngineState::PfnClSetRootTbl)clvt[31];
    auto curCbv     = (EngineState::PfnClSetCBV)clvt[37];
    if (curDisp == &hook_MfgDispatch && curPso == &hook_MfgSetPSO &&
        curHeaps == &hook_MfgSetHeaps && curRootSig == &hook_MfgSetRootSig &&
        curRootTbl == &hook_MfgSetRootTbl && curCbv == &hook_MfgSetCBV) {
        return true;
    }
    if (!curDisp || !curPso || !curHeaps || !curRootSig || !curRootTbl || !curCbv) {
        return false;
    }
    // If an external overlay/profiler (RTSS, Steam, Discord, PIX) wrapped one or more slots AFTER our hook,
    // our hook chain is STILL live underneath -> return true so MFG/Scale stay active without recursion!
    if (curDisp == &hook_MfgDispatch || curPso == &hook_MfgSetPSO ||
        curHeaps == &hook_MfgSetHeaps || curRootSig == &hook_MfgSetRootSig ||
        curRootTbl == &hook_MfgSetRootTbl || curCbv == &hook_MfgSetCBV) {
        return true;
    }

    // 2. Deduplicate by actual implementation function tuple:
    auto primDisp    = g_mfg.origDispatch.load(std::memory_order_relaxed);
    auto primPso     = g_mfg.origSetPSO.load(std::memory_order_relaxed);
    auto primHeaps   = g_mfg.origSetHeaps.load(std::memory_order_relaxed);
    auto primRootSig = g_mfg.origSetRootSig.load(std::memory_order_relaxed);
    auto primRootTbl = g_mfg.origSetRootTbl.load(std::memory_order_relaxed);
    auto primCbv     = g_mfg.origSetCBV.load(std::memory_order_relaxed);
    const int ovCnt = g_mfg.clVtOverrideCount.load(std::memory_order_relaxed);
    bool isSharedFn = false;

    if (!primDisp || !primPso || !primCbv || !primHeaps || !primRootSig || !primRootTbl) {
        g_mfg.origDispatch.store(curDisp, std::memory_order_release);
        g_mfg.origSetPSO.store(curPso, std::memory_order_release);
        g_mfg.origSetHeaps.store(curHeaps, std::memory_order_release);
        g_mfg.origSetRootSig.store(curRootSig, std::memory_order_release);
        g_mfg.origSetRootTbl.store(curRootTbl, std::memory_order_release);
        g_mfg.origSetCBV.store(curCbv, std::memory_order_release);
        isSharedFn = true;
    } else if (curDisp == primDisp && curPso == primPso && curCbv == primCbv &&
               curHeaps == primHeaps && curRootSig == primRootSig && curRootTbl == primRootTbl) {
        isSharedFn = true;
        for (int i = 0; i < ovCnt; ++i) {
            if (g_mfg.clVtOverrides[i].vt == clvt) {
                g_mfg.clVtOverrides[i].origDispatch.store(curDisp, std::memory_order_release);
                g_mfg.clVtOverrides[i].origSetPSO.store(curPso, std::memory_order_release);
                g_mfg.clVtOverrides[i].origSetHeaps.store(curHeaps, std::memory_order_release);
                g_mfg.clVtOverrides[i].origSetRootSig.store(curRootSig, std::memory_order_release);
                g_mfg.clVtOverrides[i].origSetRootTbl.store(curRootTbl, std::memory_order_release);
                g_mfg.clVtOverrides[i].origSetCBV.store(curCbv, std::memory_order_release);
                break;
            }
        }
    } else {
        int found = -1;
        for (int i = 0; i < ovCnt; ++i) {
            if (g_mfg.clVtOverrides[i].vt == clvt) {
                g_mfg.clVtOverrides[i].origDispatch.store(curDisp, std::memory_order_release);
                g_mfg.clVtOverrides[i].origSetPSO.store(curPso, std::memory_order_release);
                g_mfg.clVtOverrides[i].origSetHeaps.store(curHeaps, std::memory_order_release);
                g_mfg.clVtOverrides[i].origSetRootSig.store(curRootSig, std::memory_order_release);
                g_mfg.clVtOverrides[i].origSetRootTbl.store(curRootTbl, std::memory_order_release);
                g_mfg.clVtOverrides[i].origSetCBV.store(curCbv, std::memory_order_release);
                found = i;
                break;
            }
        }
        if (found < 0) {
            if (ovCnt >= EngineState::MAX_CL_VT_OVERRIDES) {
                if (g_mfg.log) {
                    g_mfg.log("[RDNA-MLFG] MFG: CL hook override table full (vt=%p disp=%p pso=%p cbv=%p)\n",
                        clvt, (void*)curDisp, (void*)curPso, (void*)curCbv);
                }
                return false;
            }
            g_mfg.clVtOverrides[ovCnt].vt = clvt;
            g_mfg.clVtOverrides[ovCnt].origDispatch.store(curDisp, std::memory_order_release);
            g_mfg.clVtOverrides[ovCnt].origSetPSO.store(curPso, std::memory_order_release);
            g_mfg.clVtOverrides[ovCnt].origSetHeaps.store(curHeaps, std::memory_order_release);
            g_mfg.clVtOverrides[ovCnt].origSetRootSig.store(curRootSig, std::memory_order_release);
            g_mfg.clVtOverrides[ovCnt].origSetRootTbl.store(curRootTbl, std::memory_order_release);
            g_mfg.clVtOverrides[ovCnt].origSetCBV.store(curCbv, std::memory_order_release);
            g_mfg.clVtOverrideCount.store(ovCnt + 1, std::memory_order_release);
        }
    }

    DWORD oldP = 0;
    if (!VirtualProtect(&clvt[14], 26 * sizeof(void*), PAGE_READWRITE, &oldP)) return false;
    InterlockedExchangePointer(&clvt[14], (void*)&hook_MfgDispatch);
    InterlockedExchangePointer(&clvt[25], (void*)&hook_MfgSetPSO);
    InterlockedExchangePointer(&clvt[28], (void*)&hook_MfgSetHeaps);
    InterlockedExchangePointer(&clvt[29], (void*)&hook_MfgSetRootSig);
    InterlockedExchangePointer(&clvt[31], (void*)&hook_MfgSetRootTbl);
    InterlockedExchangePointer(&clvt[37], (void*)&hook_MfgSetCBV);
    if (oldP != PAGE_READWRITE) {
        VirtualProtect(&clvt[14], 26 * sizeof(void*), oldP, &oldP);
    }

    const uint64_t patchNum = g_mfg.clHookPatchCount.fetch_add(1, std::memory_order_relaxed) + 1;
    if (g_mfg.log && (patchNum <= 8 || !isSharedFn || (patchNum % 50) == 0)) {
        g_mfg.log("[RDNA-MLFG] MFG: Installed thread-safe CL hook #%llu (vt=%p disp=%p pso=%p cbv=%p sharedFn=%d overrides=%d)\n",
            (unsigned long long)patchNum, clvt, (void*)curDisp, (void*)curPso, (void*)curCbv,
            isSharedFn ? 1 : 0, g_mfg.clVtOverrideCount.load(std::memory_order_relaxed));
    }
    return true;
}

