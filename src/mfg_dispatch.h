// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#pragma once
// Part of NoExcuse-FG (included inside namespace mfg by src/mfg_swapchain.h).

struct Rdna2AsyncPrepJob {
    EngineState::HotSwapState* hs = nullptr;
    ID3D12Device* dev = nullptr;
    ID3D12Resource* initUp = nullptr;
    int targetSet = 0;
    bool needPsos = false;
    bool needStage = false;
    EngineState::HotSwapState::PassMeta passMeta[191] = {};
};

static DWORD WINAPI rdna2HotSwapPrepProc(LPVOID param) {
    std::unique_ptr<Rdna2AsyncPrepJob> job((Rdna2AsyncPrepJob*)param);
    auto& hs = *job->hs;
    bool ok = true;
    hs.asyncCompileMs = 0.0;
    hs.asyncPackMissing = false;

    if (job->needPsos) {
        if (!g_mfg.cbEnsureR2Pack || !g_mfg.cbLookupR2Shader || !g_mfg.cbEnsureR2Pack(job->targetSet)) {
            hs.asyncPackMissing = true;
            ok = false;
        } else {
            LARGE_INTEGER c0{}, c1{};
            QueryPerformanceCounter(&c0);
            int created = 0;
            for (int pid = 0; pid <= 190; ++pid) {
                if (!job->passMeta[pid].valid || !job->passMeta[pid].rootSig) continue;
                const uint8_t* bc = nullptr;
                size_t sz = 0;
                if (!g_mfg.cbLookupR2Shader(job->targetSet, pid, bc, sz) || !bc || sz == 0) continue;
                D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
                d.pRootSignature = job->passMeta[pid].rootSig;
                d.CS.pShaderBytecode = bc;
                d.CS.BytecodeLength  = sz;
                d.NodeMask = job->passMeta[pid].nodeMask;
                d.Flags    = job->passMeta[pid].flags;
                ID3D12PipelineState* p = nullptr;
                HRESULT hr = job->dev->CreateComputePipelineState(&d, IID_PPV_ARGS(&p));
                if (SUCCEEDED(hr) && p) {
                    hs.asyncPsos[pid] = p;
                    created++;
                } else if (g_mfg.log) {
                    g_mfg.log("[RDNA-MLFG] HOT-SWAP ERROR: Async PSO pass%d (set=%d) failed hr=0x%08lX\n", pid, job->targetSet, hr);
                }
            }
            QueryPerformanceCounter(&c1);
            if (g_mfg.qpcFreq.QuadPart > 0) {
                hs.asyncCompileMs = 1000.0 * double(c1.QuadPart - c0.QuadPart) / double(g_mfg.qpcFreq.QuadPart);
            }
            if (created < 90) {
                if (g_mfg.log) g_mfg.log("[RDNA-MLFG] HOT-SWAP ERROR: Async compiled only %d PSOs for set=%d; aborting.\n", created, job->targetSet);
                for (int pid = 0; pid <= 190; ++pid) {
                    if (hs.asyncPsos[pid]) { hs.asyncPsos[pid]->Release(); hs.asyncPsos[pid] = nullptr; }
                }
                ok = false;
            }
        }
    }

    if (ok && job->needStage && job->initUp && g_mfg.cbQuantizeR2Arena) {
        const bool isStatic = (job->targetSet == 2);
        constexpr uint64_t kMaxArenaBytes = 6ULL * 1024ULL * 1024ULL;
        D3D12_HEAP_PROPERTIES uhp{D3D12_HEAP_TYPE_UPLOAD};
        D3D12_RESOURCE_DESC bd{};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = kMaxArenaBytes; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1;
        bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ID3D12Resource* stg = nullptr;
        uint32_t baseOff = 0, copyBytes = 0;
        if (SUCCEEDED(job->dev->CreateCommittedResource(&uhp, D3D12_HEAP_FLAG_NONE, &bd,
                D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&stg))) && stg) {
            uint8_t* dstPtr = nullptr;
            if (SUCCEEDED(stg->Map(0, nullptr, (void**)&dstPtr)) && dstPtr) {
                bool qOk = g_mfg.cbQuantizeR2Arena(job->initUp, isStatic, dstPtr, (size_t)kMaxArenaBytes, baseOff, copyBytes);
                stg->Unmap(0, nullptr);
                if (qOk && copyBytes > 0 && copyBytes <= kMaxArenaBytes) {
                    hs.asyncStageBuf   = stg;
                    hs.asyncStageBase  = baseOff;
                    hs.asyncStageBytes = copyBytes;
                } else {
                    stg->Release();
                }
            } else {
                stg->Release();
            }
        }
    }

    for (int pid = 0; pid <= 190; ++pid) {
        if (job->passMeta[pid].rootSig) job->passMeta[pid].rootSig->Release();
    }
    if (job->initUp) job->initUp->Release();
    if (job->dev)    job->dev->Release();
    InterlockedExchange(&hs.asyncPrepState, ok ? 2 : 3);
    return 0;
}

static void drainQueueForHotSwap(ID3D12Device* dev, ID3D12CommandQueue* q) {
    if (!dev || !q) return;
    ID3D12Fence* f = nullptr;
    if (FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&f))) || !f) return;
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (ev) {
        if (SUCCEEDED(q->Signal(f, 1)) && f->GetCompletedValue() < 1) {
            if (SUCCEEDED(f->SetEventOnCompletion(1, ev))) {
                WaitForSingleObject(ev, 250);
            }
        }
        CloseHandle(ev);
    }
    f->Release();
}

// Apply pending zero-restart RDNA 2 profile OR RDNA 3 neural scale hot-swap right before origDispatch on `cl`!
static void applyPendingHotSwapLocked(EngineState::ContextPsos& cp, ID3D12GraphicsCommandList* cl) {
    auto& hs = cp.hotSwap;
    // Fast 0.0ms scale-only live hot-swap path for RDNA 3 (no PSO recompile or weight staging needed!)
    if (!hs.enabled) {
        if (!cp.scale.ready) {
            g_mfg.hotSwapPending.store(false, std::memory_order_release);
            return;
        }
        const int wantScaleCfg = g_mfg.desiredNeuralScale.load(std::memory_order_acquire);
        int wantScalePct = 100;
        if (wantScaleCfg == 50 && cp.scale.slot50.valid) wantScalePct = 50;
        else if ((wantScaleCfg == 75 || wantScaleCfg == 50) && cp.scale.slot75.valid) wantScalePct = 75;
        if (wantScalePct == cp.scale.scalePct) {
            g_mfg.hotSwapPending.store(false, std::memory_order_release);
            return;
        }
        cp.scale.scalePct = wantScalePct;
        cp.scale.active   = (wantScalePct == 75 || wantScalePct == 50);
        g_mfg.activeNeuralScalePct.store(wantScalePct, std::memory_order_release);
        g_mfg.hasAnyNeuralScaleCtx.store(cp.scale.active, std::memory_order_release);
        g_mfg.hotSwapPending.store(false, std::memory_order_release);
        intel_xmx::setLiveNeuralScale(wantScalePct);
        char label[64] = {};
        const int curArch = g_mfg.backendArchGen.load(std::memory_order_relaxed);
        if (curArch == 5) {
            if (wantScalePct == 75)      snprintf(label, sizeof(label), "INTEL ARC [XMX-SCALE75]");
            else if (wantScalePct == 50) snprintf(label, sizeof(label), "INTEL ARC [XMX-SCALE50]");
            else                         snprintf(label, sizeof(label), "INTEL ARC [XMX]");
        } else {
            if (wantScalePct == 75)      snprintf(label, sizeof(label), "RDNA3 BALANCED [FP16-SCALE75]");
            else if (wantScalePct == 50) snprintf(label, sizeof(label), "RDNA3 FAST [FP16-SCALE50]");
            else                         snprintf(label, sizeof(label), "RDNA3 NATIVE [FP16]");
        }
        setTeleBackendPath(label);
        if (g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] LIVE HOT-SWAP -> %s (scale=%d%%, instant 0.0ms)\n", label, wantScalePct);
        }
        return;
    }
    if (!hs.weightsReady || !cp.fgDevice || !cl) return;

    const int wantProfile  = std::clamp(g_mfg.desiredRdna2Profile.load(std::memory_order_acquire), 0, 3);
    const int wantScaleCfg = g_mfg.desiredNeuralScale.load(std::memory_order_acquire);
    const int wantSet      = (wantProfile == 0) ? 0 : ((wantProfile == 1) ? 1 : 2);
    int wantScalePct = 100;
    if (wantProfile == 3) {
        const int autoPct = (cp.scale.dispW >= 3200u) ? 50 : 75;
        const int effPct  = (wantScaleCfg == 50 || wantScaleCfg == 75) ? wantScaleCfg : autoPct;
        if (effPct == 50 && cp.scale.slot50.valid) wantScalePct = 50;
        else if ((effPct == 75 || effPct == 50) && cp.scale.slot75.valid) wantScalePct = 75;
    }

    if (wantSet == hs.activeShaderSet && wantScalePct == cp.scale.scalePct) {
        g_mfg.activeRdna2Int8.store(wantProfile, std::memory_order_release);
        g_mfg.activeNeuralScalePct.store(wantScalePct, std::memory_order_release);
        g_mfg.hotSwapPending.store(false, std::memory_order_release);
        return;
    }

    const int prevSet = hs.activeShaderSet;
    double compileMs = 0.0;
    bool didWeightCopy = false;

    if (wantSet != hs.activeShaderSet) {
        const bool isStatic = (wantSet == 2);
        ID3D12Resource*& stageBuf = isStatic ? hs.stageHybUp : hs.stageDynUp;
        uint32_t& baseOff   = isStatic ? hs.stageHybBase  : hs.stageDynBase;
        uint32_t& copyBytes = isStatic ? hs.stageHybBytes : hs.stageDynBytes;

        // Harvest any completed async background PSO compile + quantization job
        const LONG prepSt = InterlockedCompareExchange(&hs.asyncPrepState, 0, 0);
        if (prepSt == 1) {
            // Still compiling/quantizing off-thread -> keep rendering current profile at full FPS (0 hitch / 0 TDR)!
            return;
        }
        if (prepSt == 2 || prepSt == 3) {
            if (hs.asyncPrepThread) {
                WaitForSingleObject(hs.asyncPrepThread, INFINITE);
                CloseHandle(hs.asyncPrepThread);
                hs.asyncPrepThread = nullptr;
            }
            const int doneSet = hs.asyncPrepTargetSet;
            const bool doneOk = (prepSt == 2);
            const bool packMissing = hs.asyncPackMissing;
            compileMs = hs.asyncCompileMs;
            hs.asyncPrepTargetSet = -1;
            InterlockedExchange(&hs.asyncPrepState, 0);
            if (doneOk && doneSet >= 0 && doneSet <= 2) {
                if (!hs.setReady[doneSet]) {
                    int moved = 0;
                    for (int pid = 0; pid <= 190; ++pid) {
                        if (hs.asyncPsos[pid]) {
                            hs.setPsos[doneSet][pid] = hs.asyncPsos[pid];
                            hs.asyncPsos[pid] = nullptr;
                            moved++;
                        }
                    }
                    if (moved >= 90) hs.setReady[doneSet] = true;
                }
                if (hs.asyncStageBuf) {
                    ID3D12Resource*& dstStg = (doneSet == 2) ? hs.stageHybUp : hs.stageDynUp;
                    uint32_t& dstBase = (doneSet == 2) ? hs.stageHybBase : hs.stageDynBase;
                    uint32_t& dstBytes = (doneSet == 2) ? hs.stageHybBytes : hs.stageDynBytes;
                    if (dstStg) dstStg->Release();
                    dstStg   = hs.asyncStageBuf;   hs.asyncStageBuf = nullptr;
                    dstBase  = hs.asyncStageBase;  hs.asyncStageBase = 0;
                    dstBytes = hs.asyncStageBytes; hs.asyncStageBytes = 0;
                }
            } else {
                for (int pid = 0; pid <= 190; ++pid) {
                    if (hs.asyncPsos[pid]) { hs.asyncPsos[pid]->Release(); hs.asyncPsos[pid] = nullptr; }
                }
                if (hs.asyncStageBuf) { hs.asyncStageBuf->Release(); hs.asyncStageBuf = nullptr; }
                if (doneSet == wantSet) {
                    int curLive = g_mfg.activeRdna2Int8.load(std::memory_order_relaxed);
                    if (packMissing) {
                        if (g_mfg.log) {
                            g_mfg.log("[RDNA-MLFG] HOT-SWAP WARN: Shader pack for profile=%d (set=%d) not found; keeping current profile.\n",
                                wantProfile, wantSet);
                        }
                        notifyMissingRdna2Int8Pack(curLive);
                    } else {
                        g_mfg.desiredRdna2Profile.store(curLive, std::memory_order_release);
                    }
                    g_mfg.hotSwapPending.store(false, std::memory_order_release);
                    return;
                }
            }
        }

        const bool needPsos  = !hs.setReady[wantSet];
        const bool needStage = (wantSet == 1 || wantSet == 2) && (hs.uploadedInt8Set != wantSet) && !stageBuf && hs.initDef && hs.initUp && g_mfg.cbQuantizeR2Arena;
        if (needPsos || needStage) {
            auto* job = new Rdna2AsyncPrepJob();
            job->hs = &hs;
            job->dev = cp.fgDevice; job->dev->AddRef();
            if (hs.initUp) { job->initUp = hs.initUp; job->initUp->AddRef(); }
            job->targetSet = wantSet;
            job->needPsos  = needPsos;
            job->needStage = needStage;
            if (needPsos) {
                for (int pid = 0; pid <= 190; ++pid) {
                    job->passMeta[pid] = hs.passMeta[pid];
                    if (job->passMeta[pid].rootSig) job->passMeta[pid].rootSig->AddRef();
                }
            }
            hs.asyncPrepTargetSet = wantSet;
            InterlockedExchange(&hs.asyncPrepState, 1);
            HANDLE th = CreateThread(nullptr, 0, rdna2HotSwapPrepProc, job, 0, nullptr);
            if (th) {
                hs.asyncPrepThread = th;
                return; // Continues rendering smoothly until background prep finishes!
            }
            // Fallback to inline only if CreateThread itself failed
            rdna2HotSwapPrepProc(job);
            return; // Next dispatch harvests prepSt == 2/3 cleanly
        }

        // If switching into an INT8 set (1=DYN or 2=HYB) whose weights aren't currently resident in initDef,
        // drain in-flight GPU work across queues first so Frame N-1 never reads initDef while CopyBufferRegion overwrites it!
        if ((wantSet == 1 || wantSet == 2) && hs.uploadedInt8Set != wantSet && hs.initDef && stageBuf && copyBytes > 0) {
            ID3D12CommandQueue* pq = nullptr;
            ID3D12CommandQueue* gq = nullptr;
            {
                std::lock_guard<std::mutex> qlk(g_mfg.mtx);
                pq = g_mfg.presentQueue;
                gq = g_mfg.scGameQueue;
            }
            if (gq) drainQueueForHotSwap(cp.fgDevice, gq);
            if (pq && pq != gq) drainQueueForHotSwap(cp.fgDevice, pq);

            // Buffer decays to COMMON after prior ExecuteCommandLists -> transition COMMON -> COPY_DEST -> NON_PIXEL_SHADER_RESOURCE!
            D3D12_RESOURCE_BARRIER b0{};
            b0.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b0.Transition = {hs.initDef, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                             D3D12_RESOURCE_STATE_COMMON,
                             D3D12_RESOURCE_STATE_COPY_DEST};
            cl->ResourceBarrier(1, &b0);
            cl->CopyBufferRegion(hs.initDef, (UINT64)baseOff, stageBuf, 0ULL, (UINT64)copyBytes);
            D3D12_RESOURCE_BARRIER b1{};
            b1.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b1.Transition = {hs.initDef, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                             D3D12_RESOURCE_STATE_COPY_DEST,
                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
            cl->ResourceBarrier(1, &b1);
            hs.uploadedInt8Set = wantSet;
            didWeightCopy = true;
        }
        if (wantSet == 0 || didWeightCopy || hs.uploadedInt8Set == wantSet) {
            hs.activeShaderSet = wantSet;
        } else if (g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] LIVE HOT-SWAP WARN: INT8 weight staging failed for set=%d -> keeping psoSet=%d to avoid weight mismatch!\n",
                wantSet, prevSet);
        }
    }

    cp.scale.scalePct = wantScalePct;
    cp.scale.active   = (wantScalePct == 75 || wantScalePct == 50);

    const int effProfile = (hs.activeShaderSet == 0) ? 0 : ((hs.activeShaderSet == 1) ? 1 : (cp.scale.active ? 3 : 2));
    g_mfg.activeRdna2Int8.store(effProfile, std::memory_order_release);
    g_mfg.activeNeuralScalePct.store(wantScalePct, std::memory_order_release);
    g_mfg.hotSwapPsoOverrideActive.store(hs.activeShaderSet != hs.initShaderSet, std::memory_order_release);
    g_mfg.hasAnyNeuralScaleCtx.store(cp.scale.active, std::memory_order_release);
    g_mfg.hotSwapPending.store(false, std::memory_order_release);

    char label[64] = {};
    if (effProfile == 3 && cp.scale.active) {
        snprintf(label, sizeof(label), "RDNA2 FAST [INT8-SCALE%d]", wantScalePct);
    } else if (hs.activeShaderSet == 2) {
        snprintf(label, sizeof(label), "RDNA2 BALANCED [INT8-HYBRID]");
    } else if (hs.activeShaderSet == 1) {
        snprintf(label, sizeof(label), "RDNA2 QUALITY [INT8-DYN]");
    } else {
        snprintf(label, sizeof(label), "RDNA2 NATIVE [SW-WMMA]");
    }
    setTeleBackendPath(label);
    if (g_mfg.log) {
        g_mfg.log("[RDNA-MLFG] LIVE HOT-SWAP -> %s (psoSet=%d->%d, weightCopy=%d, scale=%d%%, asyncCompileMs=%.1f)\n",
            label, prevSet, hs.activeShaderSet, didWeightCopy ? 1 : 0, wantScalePct, compileMs);
    }
}

// Called from ffxDispatch(0x00020003) on Game Thread (sync) or Worker Thread (async)
static uint32_t dispatchFrameGenMfg(
    void* contextPtr, const void* desc,
    uint32_t (*origDispatch)(void*, const void*))
{
    const uint64_t nowDispTick = GetTickCount64();
    const uint64_t prevDispTick = g_mfg.lastFgDispatchTick.exchange(nowDispTick, std::memory_order_acq_rel);
    const bool fgJustResumed = (prevDispTick == 0 || (nowDispTick - prevDispTick) > 500ULL);
    const uint8_t* raw = (const uint8_t*)desc;
    const bool isResetFrame = (raw[268] != 0);
    // Tick HUDLess self-heal on every dispatch (wrapper.cpp actively re-attaches via g_fgCfgCache even on sparse ffxConfigure titles).
    maybeTickHudlessSelfHeal(isResetFrame);
    g_mfg.dispatchedFrameSeq.fetch_add(1, std::memory_order_acq_rel);
    ActiveGuard activeDispatchGuard(g_mfg.activeMfgDispatches);

    const int mult = g_mfg.multiplier.load(std::memory_order_acquire);
    const bool wantAdaptiveNow = !isResetFrame &&
                                 !g_mfg.dlssgBridgeActive.load(std::memory_order_relaxed) &&
                                 (g_mfg.adaptiveActive.load(std::memory_order_acquire) != 0) &&
                                 (g_mfg.adaptiveGoalOutFps.load(std::memory_order_relaxed) >= 30.0);
    auto pushFgEntryPair = [&](const PresentQueueEntry& genEnt, const PresentQueueEntry& realEnt) {
        std::lock_guard<std::mutex> qlk(g_mfg.queueMtx);
        if (fgJustResumed) {
            g_mfg.presentQueueFifo.clear();
            g_mfg.fifoEpoch++;
            g_mfg.phaseSkipNextGen = false;
            g_mfg.phaseSkipIsRollback = false;
            g_mfg.phaseInvertStreak = 0;
        }
        // Strip any stale FG=OFF/warmup {false, 1} entries at the front so extraRing[slot] stays 1:1 locked to realSC->Present()!
        while (!g_mfg.presentQueueFifo.empty() && !g_mfg.presentQueueFifo.front().isGenerated && g_mfg.presentQueueFifo.front().mult <= 1) {
            g_mfg.presentQueueFifo.pop_front();
            g_mfg.fifoEpoch++;
        }
        // Cap at <= (RING_SLOTS - 1) base frames so games with 3+ buffered frames in FfxSwapChain (e.g. Hogwarts Legacy)
        // never trim a live unpresented pair from the front and desync extraRing[slot] / g0RawRing[slot] from bb0!
        while (g_mfg.presentQueueFifo.size() >= (size_t)((RING_SLOTS - 1) * 2)) {
            if (g_mfg.presentQueueFifo.front().isGenerated) {
                g_mfg.presentQueueFifo.pop_front();
                if (!g_mfg.presentQueueFifo.empty()) g_mfg.presentQueueFifo.pop_front();
            } else {
                g_mfg.presentQueueFifo.erase(g_mfg.presentQueueFifo.begin() + 1, g_mfg.presentQueueFifo.begin() + 3);
            }
            g_mfg.fifoEpoch++;
        }
        g_mfg.presentQueueFifo.push_back(genEnt);
        g_mfg.presentQueueFifo.push_back(realEnt);
    };
    auto pushFgPair = [&](int m, int sl, int ex) {
        PresentQueueEntry g{}; g.isGenerated = true;  g.mult = m; g.ringSlot = sl; g.extraCnt = ex;
        PresentQueueEntry r{}; r.isGenerated = false; r.mult = m; r.ringSlot = -1; r.extraCnt = 0;
        pushFgEntryPair(g, r);
    };

    // Capture HDR transfer function & luminance metadata cleanly once/when changed
    {
        static uint32_t sLastTf = 0xFFFFFFFFu;
        static float sLastMaxL = -1.0f;
        uint32_t tf = *(const uint32_t*)(raw + 272);
        float minL  = *(const float*)(raw + 276);
        float maxL  = *(const float*)(raw + 280);
        g_mfg.lastKnownTransferFunc.store((int)tf, std::memory_order_relaxed);
        if (tf != sLastTf || fabsf(maxL - sLastMaxL) > 1.0f) {
            sLastTf = tf; sLastMaxL = maxL;
            g_mfg.tele.onFgDispatchMeta(tf, minL, maxL);
        }
    }

    auto* cl = *(ID3D12GraphicsCommandList* const*)(raw + 16);
    auto* out0 = *(ID3D12Resource* const*)(raw + 72);

    // Direct-SwapChain mode (e.g. larp.exe): register out0 for hardware CopyResource G0 tracking,
    // and run phase-locked VRR base-FPS pacing here on the Game Thread (NEVER stall the host's async Presenter Thread!).
    if (g_mfg.directSwapChainMode.load(std::memory_order_acquire)) {
        if (out0) recordDirectGenOut(out0);
        const double targetOutFps = g_mfg.activeTargetOutFps.load(std::memory_order_relaxed);
        const int    baseCapFps   = g_mfg.targetBaseFps.load(std::memory_order_relaxed);
        double vrrWaitMs = 0.0;
        const bool haveVrrCap  = (targetOutFps >= 30.0) && (mult >= 2 || wantAdaptiveNow);
        const bool haveBaseCap = (baseCapFps >= 15);
        if (!isResetFrame && (haveVrrCap || haveBaseCap) && g_mfg.qpcFreq.QuadPart > 0) {
            const double qpcMs = (double)g_mfg.qpcFreq.QuadPart / 1000.0;
            double minBaseDtMs = 0.0;
            if (haveVrrCap) {
                minBaseDtMs = wantAdaptiveNow
                    ? (1000.0 / targetOutFps)
                    : ((1000.0 * (double)mult) / targetOutFps);
            }
            if (haveBaseCap) {
                minBaseDtMs = std::max(minBaseDtMs, 1000.0 / (double)baseCapFps);
            }
            const int64_t minTicks    = (int64_t)(minBaseDtMs * qpcMs);
            const double maxVrrWaitMs = std::clamp(minBaseDtMs * 1.25, 40.0, 125.0);
            LARGE_INTEGER curQ{};
            QueryPerformanceCounter(&curQ);
            if (g_mfg.directVrrNextQpc > 0) {
                int64_t targetQ = g_mfg.directVrrNextQpc + minTicks;
                if (curQ.QuadPart < targetQ) {
                    double wMs = double(targetQ - curQ.QuadPart) / qpcMs;
                    if (wMs > 0.05 && wMs < maxVrrWaitMs) {
                        LARGE_INTEGER vw0 = curQ;
                        hybridWaitUntil(targetQ, wMs);
                        QueryPerformanceCounter(&curQ);
                        vrrWaitMs = double(curQ.QuadPart - vw0.QuadPart) / qpcMs;
                    } else {
                        targetQ = curQ.QuadPart;
                    }
                }
                const int64_t maxCatchupTicks = std::min<int64_t>(minTicks / 16, (int64_t)(1.0 * qpcMs));
                if (targetQ < curQ.QuadPart - maxCatchupTicks) {
                    targetQ = curQ.QuadPart;
                }
                g_mfg.directVrrNextQpc = targetQ;
            } else {
                g_mfg.directVrrNextQpc = curQ.QuadPart;
            }
        } else {
            g_mfg.directVrrNextQpc = 0;
        }
        const float oldW = g_mfg.directEmaVrrWaitMs.load(std::memory_order_relaxed);
        g_mfg.directEmaVrrWaitMs.store(oldW * 0.80f + (float)vrrWaitMs * 0.20f, std::memory_order_relaxed);
    }

    const bool dlssgCustomTNow = !isResetFrame &&
                                 g_mfg.dlssgBridgeActive.load(std::memory_order_relaxed) &&
                                 g_mfg.dlssgCustomTimeActive.load(std::memory_order_acquire);
    const bool needNeuralScale  = g_mfg.hasAnyNeuralScaleCtx.load(std::memory_order_acquire);
    const bool needPsoSwap      = g_mfg.hotSwapPsoOverrideActive.load(std::memory_order_acquire);
    const bool hotSwapRequested = g_mfg.hotSwapPending.load(std::memory_order_acquire);
    const bool needIntelXmx     = intel_xmx::isActive();
    const bool needHudGuard     = !g_mfg.hudlessGuardChecked &&
                                  g_mfg.hudlessCurrentlyAttached.load(std::memory_order_acquire) &&
                                  !g_mfg.autoDisableHudless.load(std::memory_order_relaxed);
    const bool needNoHudless2x  = (mult <= 2) &&
                                  !g_mfg.hudlessCurrentlyAttached.load(std::memory_order_acquire) &&
                                  !hasPostHudComposite();
    const bool needAntiGhost2x  = (mult <= 2) && isAntiGhostWanted();
    const bool needDepthGuard2x = (mult <= 2) && (isDepthAwareWanted() || isFgGuardWanted());
    const bool needDiag         = g_mfg.pacingDiagEnabled;

    if ((!wantAdaptiveNow && !dlssgCustomTNow && mult <= 2 && !needNeuralScale && !needPsoSwap && !hotSwapRequested && !needIntelXmx && !needHudGuard && !needNoHudless2x && !needAntiGhost2x && !needDepthGuard2x && !needDiag) ||
        (isResetFrame && !needPsoSwap && !needNeuralScale && !needIntelXmx) || !contextPtr || !cl || !out0 ||
        g_mfg.scShuttingDown.load(std::memory_order_seq_cst) ||
        g_mfg.scResizing.load(std::memory_order_seq_cst)) {
        ID3D12Device* tsDev = g_mfg.lastFgDevice.load(std::memory_order_acquire);
        int tsSlot = (!isResetFrame && tsDev && cl && !g_mfg.scShuttingDown.load(std::memory_order_seq_cst) &&
                      !g_mfg.scResizing.load(std::memory_order_seq_cst))
            ? g_mfg.tele.gpuTs.beginMlfg(tsDev, g_mfg.presentQueue, cl) : -1;
        LARGE_INTEGER d0{}, d1{};
        QueryPerformanceCounter(&d0);
        uint32_t rc = origDispatch(contextPtr, desc);
        QueryPerformanceCounter(&d1);
        g_mfg.tele.gpuTs.endMlfg(cl, tsSlot);
        if (g_mfg.qpcFreq.QuadPart > 0) {
            g_mfg.lastDispatchMs.store(1000.0 * double(d1.QuadPart - d0.QuadPart) / double(g_mfg.qpcFreq.QuadPart), std::memory_order_relaxed);
        }
        if (g_mfg.dlssgBridgeActive.load(std::memory_order_relaxed)) {
            g_mfg.lastDlssgSlot.store(-1, std::memory_order_release);
            g_mfg.lastDlssgExtraCnt.store(0, std::memory_order_release);
        } else if (rc == 0) {
            pushFgPair(2, -1, 0);
        }
        return rc;
    }

    void* ctx = *(void**)contextPtr;
    std::lock_guard<std::mutex> dlk(g_mfg.dispatchMtx);

    EngineState::ContextPsos* cp = nullptr;
    ID3D12Device* fgDev = nullptr;
    ID3D12CommandQueue* pqSnap = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_mfg.mtx);
        auto it = g_mfg.ctxPsos.find(ctx);
        if (it != g_mfg.ctxPsos.end() && it->second && it->second->hasAny() && it->second->fgDevice &&
            !g_mfg.scShuttingDown.load(std::memory_order_seq_cst) &&
            !g_mfg.scResizing.load(std::memory_order_seq_cst))
        {
            cp = it->second.get();
            fgDev = cp->fgDevice;
            pqSnap = g_mfg.presentQueue;
        }
    }

    // Apply any pending live zero-restart RDNA 2 profile/scale switch BEFORE hooking/recording origDispatch!
    if (cp && hotSwapRequested) {
        applyPendingHotSwapLocked(*cp, cl);
    }

    bool readyHook = false;
    bool clHooked = false;
    int slot = -1;
    int effMult = mult;
    ID3D12Resource* hudRawTarget = nullptr;

    // Dispatch-time fractional phase accumulator for Adaptive FG (1.0x..6.0x)
    bool  adaptActiveFrame = false;
    int   adaptTotalK      = 2;
    int   adaptSynthCnt    = 0;
    int   adaptExtraCnt    = 0;
    bool  adaptLastIsReal  = false;
    float adaptTVals[6]    = {};
    float adaptRatioDisp   = 2.0f;
    float adaptGapPrev     = 0.5f;
    if (wantAdaptiveNow) {
        const bool isDirect = g_mfg.directSwapChainMode.load(std::memory_order_relaxed);
        const bool al2On    = g_mfg.qc.gameAl2Enabled.load(std::memory_order_relaxed);
        const double goalOut = std::clamp(g_mfg.adaptiveGoalOutFps.load(std::memory_order_relaxed), 30.0, 600.0);
        const double baseMs  = std::clamp(g_mfg.emaGameBaseDtMs.load(std::memory_order_relaxed), 2.0, 125.0);
        const double outMs   = 1000.0 / goalOut;
        const double minR    = (!isDirect && al2On && g_mfg.al2K1CircuitBroken.load(std::memory_order_acquire)) ? 2.0 : 1.0;
        // Physical capacity estimation for FFX-SC Adaptive FG:
        // When Presenter holds origProxyPresent (emaPxy > 6ms) and is NOT starved (r2gEx < 0.8ms),
        // decouple true GPU/CPU render time max(cpuFloorMs, baseMs * gpuUtil / peakGpu) from Presenter sleep.
        // Preserves 95-98% of uncapped base FPS and breaks 6.00x Presenter ratchet traps while leaving
        // genuinely GPU-bound (gpuUtil >= peakGpu) and CPU-bound (cpuFloorMs >= baseMs) streams untouched.
        double effBaseMs = baseMs;
        bool gpuThrottled = false;
        const float r2gExMs = (!isDirect) ? g_mfg.emaAdaptR2gExcessMs.load(std::memory_order_relaxed) : 0.0f;
        if (!isDirect) {
            const double emaPxyRaw  = (double)g_mfg.emaOrigProxyMs.load(std::memory_order_relaxed);
            const double qcSlpDisp  = (double)g_mfg.qc.getShiftedPresentEmaMs();
            const double emaPxyMs   = emaPxyRaw + qcSlpDisp;
            const bool   haveGpu    = g_mfg.gpuProbeTrustworthy.load(std::memory_order_relaxed);
            const double gpuUtil    = g_mfg.emaGpuUtil.load(std::memory_order_relaxed);
            const double peakGpu    = std::clamp(g_mfg.adaptPeakBusyGpu.load(std::memory_order_relaxed), 0.85, 0.99);
            const double engMs      = (double)g_mfg.emaGameEngineMs.load(std::memory_order_relaxed);
            const double cpuFloorMs = (engMs > 0.5) ? (engMs + 2.0) : 0.0;
            const double rawSlpEma  = (double)g_mfg.qc.getRawSleepEmaMs();
            const bool   twoThreadThrottled = g_mfg.qc.isTwoThreadReflexActive() &&
                                              (rawSlpEma >= 2.0 || emaPxyRaw >= 4.5);

            // 1) True Presenter-starvation feed-forward (never uses raw K_high prevDtMs, which self-ratchets K=3/4!):
            if (r2gExMs > 0.25f) {
                effBaseMs += std::min((double)r2gExMs * 0.65, 3.0);
            } else if (emaPxyMs > 6.0 || twoThreadThrottled) {
                // 2) Genuine GPU-underutilization unwind (never fires when GPU is already saturated >= 95% of peak!):
                const double throttleRamp = (emaPxyMs > 6.0)
                    ? std::clamp((emaPxyMs - 6.0) / 4.0, 0.0, 1.0)
                    : std::clamp(std::max((rawSlpEma - 2.0) / 4.0, (emaPxyRaw - 4.5) / 3.5), 0.0, 1.0);
                if (haveGpu && gpuUtil > 0.10 && gpuUtil < peakGpu * 0.95) {
                    const double gpuBusyMs   = baseMs * std::clamp(gpuUtil / peakGpu, 0.20, 1.0);
                    const double estRenderMs = std::clamp(std::max(cpuFloorMs, gpuBusyMs), outMs * minR, baseMs);
                    if (estRenderMs < baseMs - 0.15) {
                        effBaseMs = baseMs - (baseMs - estRenderMs) * throttleRamp;
                        if (gpuUtil < peakGpu * 0.94 && throttleRamp >= 0.5) {
                            gpuThrottled = true;
                        }
                    }
                } else if (!haveGpu && emaPxyMs > 12.0 && engMs > 0.5 && engMs < baseMs * 0.50) {
                    const double fbRamp    = std::clamp((emaPxyMs - 12.0) / 6.0, 0.0, 1.0);
                    const double excessPxy = std::min(emaPxyMs - 12.0, baseMs * 0.25);
                    effBaseMs = std::max(std::max(outMs * minR, cpuFloorMs), baseMs - excessPxy * 0.45 * fbRamp);
                }
            }
        }
        const double rawR    = std::clamp(effBaseMs / outMs, minR, 6.0);
        const bool emaSeeded = g_mfg.emaGameBaseDtSeeded.load(std::memory_order_acquire);
        if (fgJustResumed || g_mfg.adaptEmaRatio < 0.5) {
            g_mfg.adaptEmaRatio = rawR;
            g_mfg.adaptRatioSeeded = emaSeeded;
            g_mfg.adaptPhase    = 0.0;
            g_mfg.adaptLastT    = 1.0;
            g_mfg.adaptCeilingLocked = false;
            g_mfg.emaAdaptR2gExcessMs.store(0.0f, std::memory_order_relaxed);
        } else if (!g_mfg.adaptRatioSeeded && emaSeeded) {
            // Re-seed once the first real base frametime arrives so Adaptive never ramps up from the 12ms default.
            g_mfg.adaptEmaRatio = rawR;
            g_mfg.adaptRatioSeeded = true;
            g_mfg.adaptPhase    = 0.0;
            g_mfg.adaptLastT    = 1.0;
            g_mfg.adaptCeilingLocked = false;
        } else {
            // Fast upward response (0.40) only on real Presenter starvation; downward-favored 0.22/0.30 otherwise
            const double ratioAlpha = (rawR > g_mfg.adaptEmaRatio)
                ? ((r2gExMs > 0.25f) ? 0.40 : 0.22)
                : 0.30;
            g_mfg.adaptEmaRatio = g_mfg.adaptEmaRatio * (1.0 - ratioAlpha) + rawR * ratioAlpha;
        }
        double effR = std::clamp(g_mfg.adaptEmaRatio, minR, 6.0);
        // Tightened 6.00x ceiling lock (>=5.97x enter, <5.90x exit): breaks immediately if rawR < 5.80x
        // or GPU throttling is detected so a transient load spike can never trap base FPS at targetOut/6!
        if (g_mfg.adaptCeilingLocked) {
            if (effR < 5.90 || rawR < 5.80 || gpuThrottled) {
                g_mfg.adaptCeilingLocked = false;
            } else {
                effR = 6.0;
            }
        } else if (effR >= 5.97 && rawR >= 5.95 && !gpuThrottled) {
            g_mfg.adaptCeilingLocked = true;
            effR = 6.0;
        }
        g_mfg.liveAdaptiveRatio.store((float)effR, std::memory_order_release);
        adaptRatioDisp = (float)effR;
        adaptActiveFrame = true;

        if (effR >= 5.999) {
            adaptTotalK     = 6;
            adaptLastIsReal = true;
            adaptSynthCnt   = 5;
            for (int i = 0; i < 5; ++i) adaptTVals[i] = (float)(i + 1) / 6.0f;
            adaptTVals[5]   = 1.0f;
            adaptGapPrev    = (float)((1.0 - g_mfg.adaptLastT) + (1.0 / 6.0));
            g_mfg.adaptLastT = 1.0;
            g_mfg.adaptPhase = 0.0;
        } else if (effR <= 1.02) {
            adaptTotalK = 1;
            if (!isDirect && al2On) {
                adaptTVals[0]   = 0.99f;
                adaptLastIsReal = false;
                adaptSynthCnt   = 1;
            } else {
                adaptTVals[0]   = 1.0f;
                adaptLastIsReal = true;
                adaptSynthCnt   = 0;
            }
            adaptGapPrev     = (float)((1.0 - g_mfg.adaptLastT) + (double)adaptTVals[0]);
            g_mfg.adaptLastT = 1.0;
            g_mfg.adaptPhase = 0.0;
        } else {
            const double step = 1.0 / effR;
            double tCur = (1.0 - std::clamp(g_mfg.adaptPhase, 0.0, 0.9999)) * step;
            if (tCur < 0.01) tCur = 0.01;
            int k = 0;
            while (tCur <= 1.0001 && k < 6) {
                adaptTVals[k++] = (float)std::min(tCur, 1.0);
                tCur += step;
            }
            if (k == 0) { adaptTVals[0] = 1.0f; k = 1; }
            adaptTotalK = k;
            if (adaptTVals[k - 1] >= 0.97f) {
                adaptLastIsReal = true;
                adaptTVals[k - 1] = 1.0f;
                adaptSynthCnt = k - 1;
            } else {
                adaptLastIsReal = false;
                adaptSynthCnt = k;
            }
            if (adaptTotalK == 1 && adaptLastIsReal && !isDirect && al2On) {
                adaptLastIsReal = false;
                adaptTVals[0]   = 0.99f;
                adaptSynthCnt   = 1;
            }
            adaptGapPrev = (float)((1.0 - g_mfg.adaptLastT) + (double)adaptTVals[0]);
            g_mfg.adaptLastT = adaptLastIsReal ? 1.0 : (double)adaptTVals[adaptTotalK - 1];
            g_mfg.adaptPhase = std::clamp((1.0 - g_mfg.adaptLastT) * effR, 0.0, 0.9999);
        }
        adaptExtraCnt = std::max(0, adaptSynthCnt - 1);
        g_mfg.liveAdaptiveTotalK.store(adaptTotalK, std::memory_order_release);
        g_mfg.liveAdaptivePhase.store((float)g_mfg.adaptPhase, std::memory_order_release);
        effMult = std::clamp((int)std::lround(effR), 2, 6);
    } else if (dlssgCustomTNow) {
        adaptActiveFrame = true;
        adaptTotalK      = 1;
        adaptSynthCnt    = 1;
        adaptExtraCnt    = 0;
        adaptLastIsReal  = false;
        adaptTVals[0]    = std::clamp(g_mfg.dlssgCustomTimeVal.load(std::memory_order_acquire), 0.01f, 0.99f);
        adaptRatioDisp   = 2.0f;
        effMult          = 2;
    } else if (isResetFrame) {
        g_mfg.adaptPhase = 0.0;
        g_mfg.adaptLastT = 1.0;
        g_mfg.adaptRatioSeeded = false;
        g_mfg.adaptCeilingLocked = false;
        g_mfg.liveAdaptivePhase.store(-1.0f, std::memory_order_relaxed);
        g_mfg.emaAdaptR2gExcessMs.store(0.0f, std::memory_order_relaxed);
    }

    if (cp && fgDev &&
        !g_mfg.scShuttingDown.load(std::memory_order_seq_cst) &&
        !g_mfg.scResizing.load(std::memory_order_seq_cst))
    {
        std::lock_guard<std::mutex> lk(g_mfg.mtx);
        bool wantMfg = false;
        if (adaptActiveFrame) {
            if (adaptSynthCnt >= 1) {
                wantMfg = (adaptExtraCnt == 0) || ensureExtraTextures(fgDev, out0, adaptExtraCnt);
                if (!wantMfg) {
                    adaptActiveFrame = false;
                }
            }
        } else {
            wantMfg = !isResetFrame && (mult >= 3) && ensureExtraTextures(fgDev, out0, mult - 2);
        }
        const bool isFsr31 = cp->fsr31.active;
        if (isFsr31) {
            cp->fsr31.fiCaptured = false;
            if (g_mfg.hudlessCurrentlyAttached.load(std::memory_order_acquire) &&
                g_mfg.hudlessGuardStatus.load(std::memory_order_relaxed) == 3) {
                g_mfg.hudlessGuardChecked = true;
                g_mfg.hudlessGuardStatus.store(1, std::memory_order_release);
            }
        }
        const bool wantScale = !isFsr31 && cp->scale.active;
        const bool wantPsoOv = !isFsr31 && cp->hotSwap.enabled && (cp->hotSwap.activeShaderSet != cp->hotSwap.initShaderSet);
        const bool wantGuard = !isFsr31 && !g_mfg.hudlessGuardChecked &&
                               g_mfg.hudlessCurrentlyAttached.load(std::memory_order_acquire) &&
                               !g_mfg.autoDisableHudless.load(std::memory_order_relaxed);
        const bool wantNoHudless2x = !isFsr31 && !adaptActiveFrame && (mult <= 2) &&
                                     !g_mfg.hudlessCurrentlyAttached.load(std::memory_order_acquire) &&
                                     !hasPostHudComposite();
        const bool wantAntiGhost2x = !isFsr31 && !adaptActiveFrame && (mult <= 2) && isAntiGhostWanted();
        const bool wantFused2x     = !isFsr31 && !adaptActiveFrame && (mult <= 2) &&
                                     (isDepthAwareWanted() || isFgGuardWanted() || (wantNoHudless2x && isAntiGhostWanted()));
        if (wantMfg || wantScale || wantPsoOv || needIntelXmx || wantGuard || wantNoHudless2x || wantAntiGhost2x || wantFused2x || (!isFsr31 && g_mfg.pacingDiagEnabled)) {
            if (!adaptActiveFrame) effMult = wantMfg ? mult : 2;
            slot = wantMfg ? (int)(g_mfg.writeSlotSeq.fetch_add(1, std::memory_order_relaxed) % RING_SLOTS) : -1;
            if (wantMfg && slot >= 0 && ((adaptActiveFrame && adaptExtraCnt > 0) || !adaptActiveFrame) && hudFixWanted() && ensureHudRawTextures(fgDev)) {
                hudRawTarget = g_mfg.g0RawRing[slot];
            }
            g_mfg.activeDispatchCtx = cp;
            clHooked = ensureClVtableHookedLocked(cl);
            if (wantMfg || wantFused2x) ensureDevCopyHookedLocked(fgDev);
            readyHook = true;
        }
    }
    // g_mfg.mtx is released BEFORE origDispatch()!

    if (!readyHook) {
        int tsSlot = (fgDev && cl) ? g_mfg.tele.gpuTs.beginMlfg(fgDev, pqSnap, cl) : -1;
        LARGE_INTEGER d0{}, d1{};
        QueryPerformanceCounter(&d0);
        uint32_t rc = origDispatch(contextPtr, desc);
        QueryPerformanceCounter(&d1);
        g_mfg.tele.gpuTs.endMlfg(cl, tsSlot);
        if (g_mfg.qpcFreq.QuadPart > 0) {
            g_mfg.lastDispatchMs.store(1000.0 * double(d1.QuadPart - d0.QuadPart) / double(g_mfg.qpcFreq.QuadPart), std::memory_order_relaxed);
        }
        if (g_mfg.dlssgBridgeActive.load(std::memory_order_relaxed)) {
            g_mfg.lastDlssgSlot.store(-1, std::memory_order_release);
            g_mfg.lastDlssgExtraCnt.store(0, std::memory_order_release);
        } else if (rc == 0) {
            if (adaptActiveFrame && adaptSynthCnt == 0) {
                PresentQueueEntry g{}; g.isGenerated = true; g.mult = effMult; g.ringSlot = -1; g.extraCnt = 0;
                g.isAdaptive = true; g.lastIsReal = true; g.totalFrames = 1; g.tVals[0] = 1.0f; g.ratioAtDisp = adaptRatioDisp; g.gapFromPrev = adaptGapPrev;
                PresentQueueEntry r{}; r.isGenerated = false; r.mult = effMult; r.ringSlot = -1; r.extraCnt = 0;
                r.isAdaptive = true; r.lastIsReal = true; r.totalFrames = 1; r.tVals[0] = 1.0f; r.ratioAtDisp = adaptRatioDisp;
                pushFgEntryPair(g, r);
            } else {
                pushFgPair(2, -1, 0);
            }
        }
        return rc;
    }

    if (slot >= 0 && slot < RING_SLOTS) {
        g_mfg.g0RawFilled[slot].store(false, std::memory_order_release);
    }
    g_mfg.curClPso = nullptr;
    g_mfg.curClPassId = -1;
    g_mfg.curDispatchOut = out0;
    g_mfg.curDispatchMult = effMult;
    g_mfg.curDispatchSlot = slot;
    g_mfg.curDispatchAdaptive = (adaptActiveFrame && adaptSynthCnt >= 1);
    g_mfg.curDispatchAdaptSynthCnt = adaptSynthCnt;
    memcpy(g_mfg.curDispatchAdaptT, adaptTVals, sizeof(adaptTVals));
    g_mfg.curDispatchAdaptLastIsReal = adaptLastIsReal;
    g_mfg.curDispatchFrameId = *(const uint64_t*)(raw + 304);
    g_mfg.curHudRaw = hudRawTarget;
    g_mfg.dispatchedExtra = false;
    g_mfg.recentCopyHead = 0;
    memset(g_mfg.recentCopies, 0, sizeof(g_mfg.recentCopies));
    g_mfg.curAmdHeapCount = 0;
    g_mfg.curAmdHeapCpu = 0;
    g_mfg.curAmdHeapGpu = 0;
    g_mfg.curAmdRootSig = nullptr;
    memset(g_mfg.curAmdRootTbl, 0, sizeof(g_mfg.curAmdRootTbl));
    memset(g_mfg.curAmdCbv, 0, sizeof(g_mfg.curAmdCbv));
    if (clHooked) {
        g_mfg.curDispatchTid.store(GetCurrentThreadId(), std::memory_order_release);
        g_mfg.curDispatchCl.store(cl, std::memory_order_release);
    }

    int tsSlot = g_mfg.tele.gpuTs.beginMlfg(fgDev, pqSnap, cl);
    LARGE_INTEGER d0{}, d1{};
    QueryPerformanceCounter(&d0);
    uint32_t rc = origDispatch(contextPtr, desc);
    QueryPerformanceCounter(&d1);
    g_mfg.tele.gpuTs.endMlfg(cl, tsSlot);

    g_mfg.curDispatchCl.store(nullptr, std::memory_order_release);
    g_mfg.curDispatchTid.store(0, std::memory_order_release);
    g_mfg.activeDispatchCtx = nullptr;
    g_mfg.curDispatchAdaptive = false;
    g_mfg.curDispatchAdaptSynthCnt = 0;
    const bool didHudRaw = (rc == 0 && g_mfg.dispatchedExtra && g_mfg.curHudRaw != nullptr && slot >= 0 && slot < RING_SLOTS);
    g_mfg.curHudRaw = nullptr;
    if (didHudRaw) {
        g_mfg.g0RawFilled[slot].store(true, std::memory_order_release);
    }

    if (g_mfg.qpcFreq.QuadPart > 0) {
        g_mfg.lastDispatchMs.store(1000.0 * double(d1.QuadPart - d0.QuadPart) / double(g_mfg.qpcFreq.QuadPart), std::memory_order_relaxed);
    }

    if (g_mfg.dlssgBridgeActive.load(std::memory_order_relaxed)) {
        if (rc == 0 && g_mfg.dispatchedExtra && slot >= 0 && slot < RING_SLOTS) {
            g_mfg.lastDlssgExtraCnt.store(std::max(0, effMult - 2), std::memory_order_relaxed);
            g_mfg.lastDlssgSlot.store(slot, std::memory_order_release);
        } else {
            g_mfg.lastDlssgSlot.store(-1, std::memory_order_release);
            g_mfg.lastDlssgExtraCnt.store(0, std::memory_order_release);
        }
    } else if (rc == 0) {
        if (adaptActiveFrame && (g_mfg.dispatchedExtra || adaptSynthCnt == 0)) {
            PresentQueueEntry g{};
            g.isGenerated = true;
            g.mult        = effMult;
            g.ringSlot    = g_mfg.dispatchedExtra ? slot : -1;
            g.extraCnt    = g_mfg.dispatchedExtra ? adaptExtraCnt : 0;
            g.isAdaptive  = true;
            g.lastIsReal  = adaptLastIsReal;
            g.totalFrames = (uint8_t)adaptTotalK;
            memcpy(g.tVals, adaptTVals, sizeof(adaptTVals));
            g.ratioAtDisp = adaptRatioDisp;
            g.gapFromPrev = adaptGapPrev;
            PresentQueueEntry r{};
            r.isGenerated = false;
            r.mult        = effMult;
            r.ringSlot    = -1;
            r.extraCnt    = 0;
            r.isAdaptive  = true;
            r.lastIsReal  = adaptLastIsReal;
            r.totalFrames = (uint8_t)adaptTotalK;
            memcpy(r.tVals, adaptTVals, sizeof(adaptTVals));
            r.ratioAtDisp = adaptRatioDisp;
            pushFgEntryPair(g, r);
        } else if (g_mfg.dispatchedExtra) {
            pushFgPair(effMult, slot, effMult - 2);
        } else {
            pushFgPair(2, -1, 0);
        }
    }
    return rc;
}

static void clearLastDlssgExtraFrames() {
    g_mfg.lastDlssgSlot.store(-1, std::memory_order_release);
    g_mfg.lastDlssgExtraCnt.store(0, std::memory_order_release);
}

static void setDlssgCustomTime(bool active, float tVal) {
    g_mfg.dlssgCustomTimeVal.store(std::clamp(tVal, 0.01f, 0.99f), std::memory_order_relaxed);
    g_mfg.dlssgCustomTimeActive.store(active, std::memory_order_release);
}

static void setDlssgBridgeMode(bool active, int mult) {
    g_mfg.dlssgBridgeActive.store(active, std::memory_order_release);
    if (!active || mult <= 2) {
        g_mfg.lastDlssgSlot.store(-1, std::memory_order_release);
        g_mfg.lastDlssgExtraCnt.store(0, std::memory_order_release);
    }
    if (!active) {
        g_mfg.dlssgCustomTimeActive.store(false, std::memory_order_release);
        g_mfg.liveBaseFps.store(0.0f, std::memory_order_relaxed);
        g_mfg.liveOutFps.store(0.0f, std::memory_order_relaxed);
    }
    if (active && mult >= 2 && mult <= 6) {
        g_mfg.multiplier.store(mult, std::memory_order_release);
    }
}

static void updateDlssgLiveFps(float baseFps, float outFps) {
    g_mfg.liveBaseFps.store(baseFps, std::memory_order_relaxed);
    g_mfg.liveOutFps.store(outFps, std::memory_order_relaxed);
}

static void setTargetBaseFps(int fps) {
    const int clamped = (fps > 0) ? std::clamp(fps, 15, 360) : 0;
    const int prev = g_mfg.targetBaseFps.exchange(clamped, std::memory_order_release);
    if (prev != clamped) {
        g_mfg.vrrNextProxyQpc = 0;
        g_mfg.directVrrNextQpc = 0;
    }
}

static bool hasActiveSwapChain() {
    return (g_mfg.realSC != nullptr) || g_mfg.directSwapChainMode.load(std::memory_order_acquire);
}

static ID3D12Resource* getLastDlssgExtraFrame(int extraIdx) {
    if (extraIdx < 0 || extraIdx >= 4) return nullptr;
    int slot = g_mfg.lastDlssgSlot.load(std::memory_order_acquire);
    int cnt  = g_mfg.lastDlssgExtraCnt.load(std::memory_order_relaxed);
    if (slot < 0 || slot >= RING_SLOTS || extraIdx >= cnt) return nullptr;
    return g_mfg.extraRing[slot][extraIdx];
}

static void setOptiPluginHosted(bool hosted, HMODULE hOptiMod = nullptr) {
    g_mfg.optiPluginHosted.store(hosted, std::memory_order_release);
    if (hOptiMod) {
        g_mfg.qc.setOptiModule(hOptiMod);
    }
    if (hosted) {
        g_mfg.overlay.m_menuOpen = false;
        g_mfg.overlay.m_compactBadge = false;
        g_mfg.overlay.m_toastUntilTick = 0;
        g_mfg.overlay.setInputBlockEnabled(false);
        OverlayInputBlocker::instance().detachAll();
    }
}

static bool isOptiPluginHosted() {
    return g_mfg.optiPluginHosted.load(std::memory_order_acquire);
}

static void shutdownNoExcuseQC() {
    g_mfg.qc.shutdown();
}

// Thread-safe OptiScaler Plugin SDK bridge (called from OptiScaler's render thread while menu is open)
struct OptiFgSnapshot {
    OverlaySettings cfg{};
    int   activeMult = 2;
    bool  tearFree = false;
    int   archGen = 3;
    int   monHz = 0;
    float baseFps = 0.0f;
    float outFps = 0.0f;
    float mlfgGpuMs = 0.0f;
    bool  al2Detected = false;
    bool  realReflexDetected = false;
    bool  dlssgBridge = false;
    bool  llActive = false;
    bool  llYieldedNative = false;
    int   llPath = 0;
    float llRenderLatMs = 0.0f;
    float llSleepMs = 0.0f;
    int   llInFlight = 0;
    float adaptiveRatio = 0.0f;
    int   hudlessStatus = 0;     // 0=Waiting, 1=YES, 2=NO(Fallback), 3=Check, 4=HUD-FIX(UiRes/Cb), 5=NO(Absent)
    bool  hasUiResource = false;
    bool  hudFixEnabled = true;
    int   disableHudlessCfg = 0; // 0=Auto, 1=Force Off, 2=Keep
    int   collectLogState = 0;   // 0=Idle, 1=Saving, 2=Saved, 3=Failed
};

static void getOptiUiSnapshot(OptiFgSnapshot& out) {
    {
        std::lock_guard<std::mutex> lk(g_mfg.cfgMtx);
        out.cfg = g_mfg.uiCfg;
    }
    out.activeMult    = g_mfg.multiplier.load(std::memory_order_relaxed);
    out.tearFree      = g_mfg.tearFreeMailbox.load(std::memory_order_relaxed);
    out.archGen       = g_mfg.backendArchGen.load(std::memory_order_relaxed);
    out.monHz         = g_mfg.cachedMonitorHz.load(std::memory_order_relaxed);
    out.baseFps       = g_mfg.liveBaseFps.load(std::memory_order_relaxed);
    out.outFps        = g_mfg.liveOutFps.load(std::memory_order_relaxed);
    out.mlfgGpuMs     = g_mfg.tele.gpuTs.liveMlfgGpuMs.load(std::memory_order_relaxed);
    out.al2Detected        = g_mfg.qc.gameAl2Enabled.load(std::memory_order_relaxed);
    out.realReflexDetected = g_mfg.qc.realNvidiaReflexActive.load(std::memory_order_relaxed);
    out.dlssgBridge        = g_mfg.dlssgBridgeActive.load(std::memory_order_relaxed);
    out.llActive           = g_mfg.qc.liveActive.load(std::memory_order_relaxed);
    out.llYieldedNative    = g_mfg.qc.yieldedToNativeAl2.load(std::memory_order_relaxed) ||
                             g_mfg.qc.yieldedToRealReflex.load(std::memory_order_relaxed);
    out.llPath        = g_mfg.qc.activePath.load(std::memory_order_relaxed);
    out.llRenderLatMs = g_mfg.qc.liveRenderLatencyMs.load(std::memory_order_relaxed);
    out.llSleepMs     = g_mfg.qc.liveSleepMs.load(std::memory_order_relaxed);
    out.llInFlight    = g_mfg.qc.liveInFlight.load(std::memory_order_relaxed);
    out.adaptiveRatio = g_mfg.liveAdaptiveRatio.load(std::memory_order_relaxed);
    const int hg = g_mfg.hudlessGuardStatus.load(std::memory_order_relaxed);
    const bool dispatched = (g_mfg.dispatchedFrameSeq.load(std::memory_order_relaxed) > 0);
    out.hudlessStatus = (hg == 0 && dispatched) ? 5 : hg;
    out.hasUiResource = g_mfg.hasUiResource.load(std::memory_order_relaxed);
    out.hudFixEnabled = g_mfg.hudFixEnabled;
    out.disableHudlessCfg = g_mfg.disableHudlessCfg.load(std::memory_order_relaxed);
    out.collectLogState = g_mfg.tele.collectLogState.load(std::memory_order_relaxed);
}

static bool triggerOptiCollectLog() {
    OverlaySettings cfg{};
    {
        std::lock_guard<std::mutex> lk(g_mfg.cfgMtx);
        cfg = g_mfg.uiCfg;
    }
    const int curMult = g_mfg.multiplier.load(std::memory_order_relaxed);
    const int monHz   = g_mfg.cachedMonitorHz.load(std::memory_order_relaxed);
    const int effHz   = (cfg.vrrMode == VRR_AUTO) ? (monHz >= 30 ? monHz : 144) : cfg.vrrManualHz;
    const bool fgOn   = (g_mfg.dispatchedFrameSeq.load(std::memory_order_relaxed) > 0);

    TelemetryEngine::CollectDiagSnapshot diag{};
    diag.isDirectSc         = false;
    diag.optiPluginHosted   = g_mfg.optiPluginHosted.load(std::memory_order_relaxed);
    diag.tearFreeMailbox    = g_mfg.tearFreeMailbox.load(std::memory_order_relaxed);
    diag.swapBufCount       = g_mfg.actualRealBufCount.load(std::memory_order_relaxed);
    diag.hudFixActive       = (g_mfg.hudFixEnabled && !g_mfg.hudFixFailed);
    diag.depthAwareLive     = g_mfg.depthAwareLive.load(std::memory_order_relaxed);
    diag.haloGuardLive      = g_mfg.fgGuardLive.load(std::memory_order_relaxed);
    diag.antiGhostLive      = g_mfg.antiGhostLive.load(std::memory_order_relaxed);
    diag.hudlessGuardStatus = g_mfg.hudlessGuardStatus.load(std::memory_order_relaxed);
    diag.hudlessGuardTrips  = g_mfg.hudlessGuardTrips;
    diag.rdna2Int8Live      = g_mfg.activeRdna2Int8.load(std::memory_order_relaxed);
    diag.neuralScalePct     = g_mfg.activeNeuralScalePct.load(std::memory_order_relaxed);
    diag.totalPresents      = g_mfg.totalRealPresents.load(std::memory_order_relaxed);
    diag.totalFgDispatches  = g_mfg.dispatchedFrameSeq.load(std::memory_order_relaxed);
    diag.deviceRemovedHr    = S_OK; // Zero D3D12 calls inside OptiScaler UI callback
    diag.llMode             = g_mfg.qc.mode.load(std::memory_order_relaxed);
    diag.llActive           = g_mfg.qc.liveActive.load(std::memory_order_relaxed);
    diag.llYieldedNative    = g_mfg.qc.yieldedToNativeAl2.load(std::memory_order_relaxed);
    diag.llPath             = g_mfg.qc.activePath.load(std::memory_order_relaxed);
    diag.llRenderLatMs      = g_mfg.qc.liveRenderLatencyMs.load(std::memory_order_relaxed);
    diag.llSleepMs          = g_mfg.qc.liveSleepMs.load(std::memory_order_relaxed);
    diag.llSafetyMarginMs   = g_mfg.qc.liveSafetyMarginMs.load(std::memory_order_relaxed);
    diag.llInputTicks       = g_mfg.qc.inputTickCount.load(std::memory_order_relaxed);
    diag.llStarves          = g_mfg.qc.starveCount.load(std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lk(g_mfg.mtx);
        for (const auto& kv : g_mfg.ctxPsos) {
            if (!kv.second) continue;
            for (uint32_t pi = 0; pi < EngineState::PSO_COUNT; ++pi) {
                if (kv.second->set4k.psos[pi].load(std::memory_order_relaxed)) diag.pass190Cloned4k++;
                if (kv.second->set8k.psos[pi].load(std::memory_order_relaxed)) diag.pass190Cloned8k++;
            }
            diag.pass190FailedMask4k |= kv.second->set4k.failedMask.load(std::memory_order_relaxed);
            diag.pass190FailedMask8k |= kv.second->set8k.failedMask.load(std::memory_order_relaxed);
        }
    }
    const float snapAdaptR = (cfg.selectedMode == MODE_DFG && cfg.dfgAdaptive)
        ? g_mfg.liveAdaptiveRatio.load(std::memory_order_relaxed) : 0.0f;
    return g_mfg.tele.triggerCollectLogSnapshot(
        cfg.selectedMode, curMult, fgOn,
        cfg.vrrMode, effHz, cfg.vrrManualHz, cfg.dfgAuto, cfg.dfgTargetFps, diag,
        snapAdaptR, cfg.dfgAdaptive);
}

static void applyOptiUiSettings(const OverlaySettings& newCfg, bool tearFree,
                                int hudFixOpt = -1, int disableHudlessOpt = -1,
                                bool saveToDisk = true) {
    OverlaySettings prevCfg{};
    int curMult = g_mfg.multiplier.load(std::memory_order_acquire);
    bool multChanged = false;
    {
        std::lock_guard<std::mutex> lk(g_mfg.cfgMtx);
        prevCfg = g_mfg.uiCfg;
        if (newCfg.selectedMode != MODE_DFG && curMult != newCfg.selectedMode) {
            curMult = std::clamp(newCfg.selectedMode, 2, 6);
            g_mfg.multiplier.store(curMult, std::memory_order_release);
            multChanged = true;
        }
        g_mfg.uiCfg = newCfg;
    }
    if (hudFixOpt >= 0) {
        g_mfg.hudFixEnabled = (hudFixOpt != 0);
    }
    if (disableHudlessOpt >= 0 && disableHudlessOpt <= 2) {
        const int prevDh = g_mfg.disableHudlessCfg.exchange(disableHudlessOpt, std::memory_order_acq_rel);
        if (prevDh != disableHudlessOpt) {
            const bool hasRaw  = g_mfg.rawHudlessAttached.load(std::memory_order_acquire);
            const bool curAtt  = g_mfg.hudlessCurrentlyAttached.load(std::memory_order_acquire);
            const bool hasPost = hasPostHudComposite() && g_mfg.hudFixEnabled;
            const bool isFsr31Arch = (g_mfg.backendArchGen.load(std::memory_order_relaxed) == 7);
            if (disableHudlessOpt == 1) {
                g_mfg.autoDisableHudless.store(false, std::memory_order_release);
                g_mfg.hudlessGuardChecked = true;
                g_mfg.hudlessGuardStatus.store(hasRaw ? 2 : (hasPost ? 4 : 0), std::memory_order_release);
            } else if (disableHudlessOpt == 2) {
                g_mfg.autoDisableHudless.store(false, std::memory_order_release);
                g_mfg.hudlessGuardChecked = true;
                g_mfg.hudlessGuardStatus.store((curAtt || hasRaw) ? 1 : (hasPost ? 4 : 0), std::memory_order_release);
            } else {
                g_mfg.autoDisableHudless.store(false, std::memory_order_release);
                g_mfg.hudlessGuardChecked = false;
                g_mfg.hudlessGuardBlackStreak = 0;
                g_mfg.hudlessGuardOkStreak = 0;
                g_mfg.hudlessGuardProbeLogCount = 0;
                g_mfg.hudlessGuardTrips = 0;
                g_mfg.hudlessGuardConfirmedGameplayTrip = false;
                g_mfg.hudlessB0ZeroStreak = 0;
                g_mfg.diagInspSeq = 0;
                g_mfg.diagInspLastDispatchSeq = 0;
                g_mfg.hudlessGuardStatus.store((curAtt || hasRaw) ? (isFsr31Arch ? 1 : 3) : (hasPost ? 4 : 0), std::memory_order_release);
            }
        }
    }
    if (newCfg.llMode != prevCfg.llMode) {
        g_mfg.qc.setMode(newCfg.llMode);
    }
    const bool prevTearFree = g_mfg.tearFreeMailbox.exchange(tearFree, std::memory_order_acq_rel);
    if (prevTearFree && !tearFree) {
        resetTearingRetryState();
    }
    const bool vrrOrTargetChanged =
        (newCfg.vrrMode != prevCfg.vrrMode) ||
        (newCfg.vrrManualHz != prevCfg.vrrManualHz) ||
        (newCfg.dfgAuto != prevCfg.dfgAuto) ||
        (newCfg.dfgTargetFps != prevCfg.dfgTargetFps) ||
        (newCfg.dfgAdaptive != prevCfg.dfgAdaptive);
    if (vrrOrTargetChanged || multChanged) {
        g_mfg.vrrNextProxyQpc = 0;
        g_mfg.directVrrNextQpc = 0;
        upgradePacerReset(1);
    }
    const uint64_t nowTick = GetTickCount64();
    g_mfg.dfgUpSinceTick = 0;
    g_mfg.dfgDownSinceTick = 0;
    g_mfg.dfgLastDownTick = 0;
    g_mfg.dfgDownBackoffMs = 2500ULL;
    g_mfg.dfgProbeBackoffMs = 10000ULL;
    g_mfg.dfgProbeReadySinceTick = 0;
    g_mfg.dfgLightSceneSinceTick = 0;
    g_mfg.dfgSwitchGraceUntilTick = nowTick + 2000ULL;
    g_mfg.dfgBlockedDownMult = 0;
    g_mfg.dfgProbeFailUtil = 0.0;
    if (saveToDisk) {
        saveSettingsToIni(newCfg, curMult, multChanged);
    }
}
