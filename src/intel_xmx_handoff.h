// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#pragma once
// DX12 CommandList Split-at-Island + Queue Timeline-Fence Handoff for Intel Arc XMX (Vulkan CoopMat).
//
// Execution timeline per MLFG frame when Intel XMX is active (Phase 1: closed 31-pass FP8 island 156..186):
//   1. DX12 head CL  : [game pre-work + pass0..155] -> UAV barrier -> Close()
//   2. DX12 Queue    : ExecuteCommandLists(headCl) -> Signal(sharedFence, v1)
//   3. Vulkan Queue  : Wait(sharedSem >= v1) -> pass156..186 (1 CB, 31 passes) -> Signal(sharedSem = v2)
//   4. DX12 Queue    : Wait(sharedFence >= v2) -> ExecuteCommandLists(tailCl)
//   5. DX12 tail CL  : [pass187..190 + pass190_multi + game post-work] -> Close()
//
// Zero overhead when inactive (single relaxed atomic pointer check).

#include "intel_xmx_bridge.h"
#include <array>

namespace intel_xmx {

static constexpr int ISLAND_START_PASS = 156;
static constexpr int ISLAND_END_PASS   = 186;
static constexpr int TAIL_POOL_SLOTS   = 8;

struct TailSlot {
    ID3D12CommandAllocator*    alloc = nullptr;
    ID3D12GraphicsCommandList* cl    = nullptr;
    D3D12_COMMAND_LIST_TYPE    type  = D3D12_COMMAND_LIST_TYPE_DIRECT;
    uint64_t                   doneFenceVal = 0;
};

struct PendingSplit {
    ID3D12GraphicsCommandList* headCl = nullptr;
    ID3D12GraphicsCommandList* tailCl = nullptr;
    int                        tailSlot = -1;
    bool                       closed = false;
    std::vector<PassDispatch>  passes;
};

// Compute exact (tszX, tszY) for any pass 156..186 given display size & active neural dims
static inline void computeIslandTensorSize(int passId, uint32_t dispW, uint32_t dispH, int scalePct,
                                           uint32_t overrideNeuralW, uint32_t overrideNeuralH,
                                           uint32_t& outW, uint32_t& outH) {
    uint32_t neuralW = dispW;
    uint32_t neuralH = dispH;
    if (overrideNeuralW > 0u && overrideNeuralH > 0u) {
        neuralW = overrideNeuralW;
        neuralH = overrideNeuralH;
    } else if (scalePct == 50) {
        uint32_t w50 = (dispW / 2u) & ~7u, h50 = (dispH / 2u) & ~7u;
        if (w50 >= 960u && h50 >= 536u) { neuralW = w50; neuralH = h50; }
        else {
            uint32_t w75 = ((dispW * 3u) / 4u) & ~7u, h75 = ((dispH * 3u) / 4u) & ~7u;
            if (w75 >= 960u && h75 >= 536u) { neuralW = w75; neuralH = h75; }
        }
    } else if (scalePct == 75) {
        uint32_t w75 = ((dispW * 3u) / 4u) & ~7u, h75 = ((dispH * 3u) / 4u) & ~7u;
        if (w75 >= 960u && h75 >= 536u) { neuralW = w75; neuralH = h75; }
    }
    const uint32_t W2 = ((neuralW / 4u) + 3u) & ~3u;
    const uint32_t H2 = ((neuralH / 4u) + 3u) & ~3u;
    if (passId == 186) {
        outW = W2; outH = H2;
    } else if (passId >= 166 && passId <= 175) {
        outW = W2 / 4u; outH = H2 / 4u;
    } else {
        outW = W2 / 2u; outH = H2 / 2u;
    }
}

struct HandoffState {
    Bridge bridge;
    std::atomic<bool> active{false};
    LogFn log = nullptr;

    ID3D12Device* dev = nullptr;
    uint32_t dispW = 0, dispH = 0;
    std::atomic<int> scalePct{100};

    // Active recording redirect state (written on dispatch thread; read on CL recording calls)
    std::atomic<ID3D12GraphicsCommandList*> redirectHeadCl{nullptr};
    std::atomic<ID3D12GraphicsCommandList*> redirectTailCl{nullptr};
    std::atomic<bool> inVulkanIsland{false};
    std::atomic<DWORD> redirectTid{0};

    std::mutex poolMtx;
    TailSlot directPool[TAIL_POOL_SLOTS]{};
    TailSlot computePool[TAIL_POOL_SLOTS]{};
    uint32_t directCursor = 0;
    uint32_t computeCursor = 0;

    std::mutex splitMtx;
    PendingSplit curRecording{};
    std::unordered_map<ID3D12GraphicsCommandList*, PendingSplit> pendingSplits;

    // Diagnostics counters
    std::atomic<uint64_t> totalSplits{0};
    std::atomic<uint64_t> totalExecHandoffs{0};
    std::atomic<uint64_t> totalVkPasses{0};
    std::atomic<bool> firstHandoffLogged{false};

    // CommandQueue vtable[10] (ExecuteCommandLists) hook table
    using PfnQueueExec = void (STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
    struct QHook { void** vt; PfnQueueExec orig; };
    std::mutex qHookMtx;
    std::vector<QHook> qHooks;

    // CommandList redirect vtable slots [9..59] (excluding MFG-managed 14,25,28,29,31,37)
    struct ClOrigVt {
        void** vt = nullptr;
        void*  orig[60] = {};
    };
    static constexpr int MAX_CL_VTS = 32;
    std::mutex clVtMtx;
    ClOrigVt clVts[MAX_CL_VTS]{};
    std::atomic<int> clVtCount{0};
    void* primaryClOrig[60] = {};
    std::atomic<bool> primaryClReady{false};
};

static HandoffState g_xmx;

static inline bool isActive() {
    return g_xmx.active.load(std::memory_order_acquire) && g_xmx.bridge.isReady();
}

static inline bool isIslandPass(int passId) {
    return passId >= ISLAND_START_PASS && passId <= ISLAND_END_PASS;
}

static inline void* lookupClOrigSlot(ID3D12GraphicsCommandList* cl, int slot) {
    void** vt = *(void***)cl;
    const int n = g_xmx.clVtCount.load(std::memory_order_acquire);
    for (int i = 0; i < n; ++i) {
        if (g_xmx.clVts[i].vt == vt && g_xmx.clVts[i].orig[slot]) {
            return g_xmx.clVts[i].orig[slot];
        }
    }
    return g_xmx.primaryClOrig[slot];
}

// Returns:
//   cl     -> normal pass-through (not a split head CL)
//   tailCl -> redirected to tail CL (after pass186)
//   nullptr-> suppressed (inside Vulkan island [156..186])
static inline ID3D12GraphicsCommandList* resolveTargetCl(ID3D12GraphicsCommandList* cl) {
    if (cl != g_xmx.redirectHeadCl.load(std::memory_order_acquire)) return cl;
    if (g_xmx.inVulkanIsland.load(std::memory_order_acquire)) return nullptr;
    ID3D12GraphicsCommandList* tail = g_xmx.redirectTailCl.load(std::memory_order_acquire);
    return tail ? tail : cl;
}

// Used by mfg_pass190_dispatch.h hooks (SetPSO/SetHeaps/SetRootSig/SetRootTbl/SetCBV/Dispatch)
static inline ID3D12GraphicsCommandList* getActiveTargetCl(ID3D12GraphicsCommandList* cl) {
    if (cl != g_xmx.redirectHeadCl.load(std::memory_order_acquire)) return cl;
    ID3D12GraphicsCommandList* tail = g_xmx.redirectTailCl.load(std::memory_order_acquire);
    return tail ? tail : cl;
}

static inline bool isInVulkanIsland(ID3D12GraphicsCommandList* cl) {
    return (cl == g_xmx.redirectHeadCl.load(std::memory_order_acquire)) &&
           g_xmx.inVulkanIsland.load(std::memory_order_acquire);
}

// Special Close() hook (slot 9): closes tailCl & parks PendingSplit for ExecuteCommandLists
static HRESULT STDMETHODCALLTYPE hook_XmxClClose(ID3D12GraphicsCommandList* cl) {
    using PfnClose = HRESULT (STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*);
    auto origClose = reinterpret_cast<PfnClose>(lookupClOrigSlot(cl, 9));
    if (cl == g_xmx.redirectHeadCl.load(std::memory_order_acquire)) {
        ID3D12GraphicsCommandList* tail = g_xmx.redirectTailCl.load(std::memory_order_acquire);
        g_xmx.inVulkanIsland.store(false, std::memory_order_release);
        g_xmx.redirectTailCl.store(nullptr, std::memory_order_release);
        g_xmx.redirectHeadCl.store(nullptr, std::memory_order_release);
        g_xmx.redirectTid.store(0, std::memory_order_release);

        HRESULT hr = tail ? origClose(tail) : S_OK;
        {
            std::lock_guard<std::mutex> lk(g_xmx.splitMtx);
            if (g_xmx.curRecording.headCl == cl) {
                g_xmx.curRecording.closed = true;
                g_xmx.pendingSplits[cl] = std::move(g_xmx.curRecording);
                g_xmx.curRecording = {};
            }
        }
        return hr;
    }
    return origClose(cl);
}

// Special Reset() hook (slot 10): clears any unexecuted stale split on reuse
static HRESULT STDMETHODCALLTYPE hook_XmxClReset(
    ID3D12GraphicsCommandList* cl, ID3D12CommandAllocator* alloc, ID3D12PipelineState* pso)
{
    using PfnReset = HRESULT (STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12CommandAllocator*, ID3D12PipelineState*);
    auto origReset = reinterpret_cast<PfnReset>(lookupClOrigSlot(cl, 10));
    if (g_xmx.active.load(std::memory_order_relaxed)) {
        std::lock_guard<std::mutex> lk(g_xmx.splitMtx);
        g_xmx.pendingSplits.erase(cl);
    }
    return origReset(cl, alloc, pso);
}

// Generic void-returning CL recording redirect thunk
template <int Slot, typename... Args>
static void STDMETHODCALLTYPE clVoidThunk(ID3D12GraphicsCommandList* cl, Args... args) {
    ID3D12GraphicsCommandList* dst = resolveTargetCl(cl);
    if (!dst) return; // suppressed while recording Vulkan island [156..186]
    using Fn = void (STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, Args...);
    auto fn = reinterpret_cast<Fn>(lookupClOrigSlot(cl, Slot));
    fn(dst, args...);
}

static bool ensureClRedirectHooked(ID3D12GraphicsCommandList* cl) {
    if (!cl) return false;
    void** vt = *(void***)cl;
    if (!vt) return false;
    if (vt[9] == (void*)&hook_XmxClClose) return true;

    std::lock_guard<std::mutex> lk(g_xmx.clVtMtx);
    if (vt[9] == (void*)&hook_XmxClClose) return true;

    // Save original pointers for slots 9..59
    int idx = -1;
    const int curN = g_xmx.clVtCount.load(std::memory_order_relaxed);
    for (int i = 0; i < curN; ++i) {
        if (g_xmx.clVts[i].vt == vt) { idx = i; break; }
    }
    if (idx < 0) {
        if (curN >= HandoffState::MAX_CL_VTS) return false;
        idx = curN;
        g_xmx.clVts[idx].vt = vt;
        for (int s = 9; s <= 59; ++s) g_xmx.clVts[idx].orig[s] = vt[s];
        if (!g_xmx.primaryClReady.load(std::memory_order_relaxed)) {
            for (int s = 9; s <= 59; ++s) g_xmx.primaryClOrig[s] = vt[s];
            g_xmx.primaryClReady.store(true, std::memory_order_release);
        }
        g_xmx.clVtCount.store(curN + 1, std::memory_order_release);
    }

    DWORD oldP = 0;
    if (!VirtualProtect(&vt[9], (60 - 9) * sizeof(void*), PAGE_READWRITE, &oldP)) return false;

    auto patch = [&](int slot, void* fn) {
        InterlockedExchangePointer(&vt[slot], fn);
    };
    patch(9,  (void*)&hook_XmxClClose);
    patch(10, (void*)&hook_XmxClReset);
    patch(11, (void*)&clVoidThunk<11, ID3D12PipelineState*>); // ClearState
    patch(12, (void*)&clVoidThunk<12, UINT, UINT, UINT, UINT>); // DrawInstanced
    patch(13, (void*)&clVoidThunk<13, UINT, UINT, UINT, INT, UINT>); // DrawIndexedInstanced
    // 14 = Dispatch (managed by mfg_pass190_dispatch.h)
    patch(15, (void*)&clVoidThunk<15, ID3D12Resource*, UINT64, ID3D12Resource*, UINT64, UINT64>); // CopyBufferRegion
    patch(16, (void*)&clVoidThunk<16, const D3D12_TEXTURE_COPY_LOCATION*, UINT, UINT, UINT, const D3D12_TEXTURE_COPY_LOCATION*, const D3D12_BOX*>); // CopyTextureRegion
    patch(17, (void*)&clVoidThunk<17, ID3D12Resource*, ID3D12Resource*>); // CopyResource
    patch(18, (void*)&clVoidThunk<18, ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*, const D3D12_TILE_REGION_SIZE*, ID3D12Resource*, UINT64, D3D12_TILE_COPY_FLAGS>); // CopyTiles
    patch(19, (void*)&clVoidThunk<19, ID3D12Resource*, UINT, ID3D12Resource*, UINT, DXGI_FORMAT>); // ResolveSubresource
    patch(20, (void*)&clVoidThunk<20, D3D12_PRIMITIVE_TOPOLOGY>); // IASetPrimitiveTopology
    patch(21, (void*)&clVoidThunk<21, UINT, const D3D12_VIEWPORT*>); // RSSetViewports
    patch(22, (void*)&clVoidThunk<22, UINT, const D3D12_RECT*>); // RSSetScissorRects
    patch(23, (void*)&clVoidThunk<23, const FLOAT*>); // OMSetBlendFactor
    patch(24, (void*)&clVoidThunk<24, UINT>); // OMSetStencilRef
    // 25 = SetPipelineState (managed by mfg_pass190_dispatch.h)
    patch(26, (void*)&clVoidThunk<26, UINT, const D3D12_RESOURCE_BARRIER*>); // ResourceBarrier
    patch(27, (void*)&clVoidThunk<27, ID3D12GraphicsCommandList*>); // ExecuteBundle
    // 28 = SetDescriptorHeaps, 29 = SetComputeRootSignature (managed by mfg_pass190_dispatch.h)
    patch(30, (void*)&clVoidThunk<30, ID3D12RootSignature*>); // SetGraphicsRootSignature
    // 31 = SetComputeRootDescriptorTable (managed by mfg_pass190_dispatch.h)
    patch(32, (void*)&clVoidThunk<32, UINT, D3D12_GPU_DESCRIPTOR_HANDLE>); // SetGraphicsRootDescriptorTable
    patch(33, (void*)&clVoidThunk<33, UINT, UINT, UINT>); // SetComputeRoot32BitConstant
    patch(34, (void*)&clVoidThunk<34, UINT, UINT, UINT>); // SetGraphicsRoot32BitConstant
    patch(35, (void*)&clVoidThunk<35, UINT, UINT, const void*, UINT>); // SetComputeRoot32BitConstants
    patch(36, (void*)&clVoidThunk<36, UINT, UINT, const void*, UINT>); // SetGraphicsRoot32BitConstants
    // 37 = SetComputeRootConstantBufferView (managed by mfg_pass190_dispatch.h)
    patch(38, (void*)&clVoidThunk<38, UINT, D3D12_GPU_VIRTUAL_ADDRESS>); // SetGraphicsRootConstantBufferView
    patch(39, (void*)&clVoidThunk<39, UINT, D3D12_GPU_VIRTUAL_ADDRESS>); // SetComputeRootShaderResourceView
    patch(40, (void*)&clVoidThunk<40, UINT, D3D12_GPU_VIRTUAL_ADDRESS>); // SetGraphicsRootShaderResourceView
    patch(41, (void*)&clVoidThunk<41, UINT, D3D12_GPU_VIRTUAL_ADDRESS>); // SetComputeRootUnorderedAccessView
    patch(42, (void*)&clVoidThunk<42, UINT, D3D12_GPU_VIRTUAL_ADDRESS>); // SetGraphicsRootUnorderedAccessView
    patch(43, (void*)&clVoidThunk<43, const D3D12_INDEX_BUFFER_VIEW*>); // IASetIndexBuffer
    patch(44, (void*)&clVoidThunk<44, UINT, UINT, const D3D12_VERTEX_BUFFER_VIEW*>); // IASetVertexBuffers
    patch(45, (void*)&clVoidThunk<45, UINT, UINT, const D3D12_STREAM_OUTPUT_BUFFER_VIEW*>); // SOSetTargets
    patch(46, (void*)&clVoidThunk<46, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, BOOL, const D3D12_CPU_DESCRIPTOR_HANDLE*>); // OMSetRenderTargets
    patch(47, (void*)&clVoidThunk<47, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CLEAR_FLAGS, FLOAT, UINT8, UINT, const D3D12_RECT*>); // ClearDepthStencilView
    patch(48, (void*)&clVoidThunk<48, D3D12_CPU_DESCRIPTOR_HANDLE, const FLOAT*, UINT, const D3D12_RECT*>); // ClearRenderTargetView
    patch(49, (void*)&clVoidThunk<49, D3D12_GPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE, ID3D12Resource*, const UINT*, UINT, const D3D12_RECT*>); // ClearUnorderedAccessViewUint
    patch(50, (void*)&clVoidThunk<50, D3D12_GPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE, ID3D12Resource*, const FLOAT*, UINT, const D3D12_RECT*>); // ClearUnorderedAccessViewFloat
    patch(51, (void*)&clVoidThunk<51, ID3D12Resource*, const D3D12_DISCARD_REGION*>); // DiscardResource
    patch(52, (void*)&clVoidThunk<52, ID3D12QueryHeap*, D3D12_QUERY_TYPE, UINT>); // BeginQuery
    patch(53, (void*)&clVoidThunk<53, ID3D12QueryHeap*, D3D12_QUERY_TYPE, UINT>); // EndQuery
    patch(54, (void*)&clVoidThunk<54, ID3D12QueryHeap*, D3D12_QUERY_TYPE, UINT, UINT, ID3D12Resource*, UINT64>); // ResolveQueryData
    patch(55, (void*)&clVoidThunk<55, ID3D12Resource*, UINT64, D3D12_PREDICATION_OP>); // SetPredication
    patch(56, (void*)&clVoidThunk<56, UINT, const void*, UINT>); // SetMarker
    patch(57, (void*)&clVoidThunk<57, UINT, const void*, UINT>); // BeginEvent
    patch(58, (void*)&clVoidThunk<58>); // EndEvent
    patch(59, (void*)&clVoidThunk<59, ID3D12CommandSignature*, UINT, ID3D12Resource*, UINT64, ID3D12Resource*, UINT64>); // ExecuteIndirect

    if (oldP != PAGE_READWRITE) VirtualProtect(&vt[9], (60 - 9) * sizeof(void*), oldP, &oldP);
    return true;
}

static TailSlot* acquireTailSlot(ID3D12Device* dev, D3D12_COMMAND_LIST_TYPE clType, int& outSlotIdx) {
    std::lock_guard<std::mutex> lk(g_xmx.poolMtx);
    const bool isComp = (clType == D3D12_COMMAND_LIST_TYPE_COMPUTE);
    TailSlot* pool = isComp ? g_xmx.computePool : g_xmx.directPool;
    uint32_t& cur  = isComp ? g_xmx.computeCursor : g_xmx.directCursor;
    const int idx  = (int)((cur++) % TAIL_POOL_SLOTS);
    outSlotIdx = isComp ? (idx + TAIL_POOL_SLOTS) : idx;
    TailSlot& s = pool[idx];

    if (s.doneFenceVal > 0 && g_xmx.bridge.dxFence() &&
        g_xmx.bridge.dxFence()->GetCompletedValue() < s.doneFenceVal) {
        HANDLE ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        if (ev) {
            if (SUCCEEDED(g_xmx.bridge.dxFence()->SetEventOnCompletion(s.doneFenceVal, ev))) {
                WaitForSingleObject(ev, 500);
            }
            CloseHandle(ev);
        }
    }
    if (!s.alloc) {
        if (FAILED(dev->CreateCommandAllocator(clType, IID_PPV_ARGS(&s.alloc))) || !s.alloc) return nullptr;
    }
    if (!s.cl) {
        if (FAILED(dev->CreateCommandList(0, clType, s.alloc, nullptr, IID_PPV_ARGS(&s.cl))) || !s.cl) return nullptr;
        // Close immediately via original Close() if hooked, else direct
        if (*(void***)s.cl && (*(void***)s.cl)[9] == (void*)&hook_XmxClClose) {
            auto origClose = reinterpret_cast<HRESULT(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*)>(lookupClOrigSlot(s.cl, 9));
            origClose(s.cl);
        } else {
            s.cl->Close();
        }
    }
    s.type = clType;
    s.alloc->Reset();
    if (*(void***)s.cl && (*(void***)s.cl)[10] == (void*)&hook_XmxClReset) {
        auto origReset = reinterpret_cast<HRESULT(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12CommandAllocator*, ID3D12PipelineState*)>(lookupClOrigSlot(s.cl, 10));
        origReset(s.cl, s.alloc, nullptr);
    } else {
        s.cl->Reset(s.alloc, nullptr);
    }
    return &s;
}

static void markTailSlotDone(int encodedSlot, uint64_t fenceVal) {
    if (encodedSlot < 0) return;
    std::lock_guard<std::mutex> lk(g_xmx.poolMtx);
    if (encodedSlot >= TAIL_POOL_SLOTS) {
        int i = encodedSlot - TAIL_POOL_SLOTS;
        if (i >= 0 && i < TAIL_POOL_SLOTS) g_xmx.computePool[i].doneFenceVal = fenceVal;
    } else if (encodedSlot < TAIL_POOL_SLOTS) {
        g_xmx.directPool[encodedSlot].doneFenceVal = fenceVal;
    }
}

// CommandQueue::ExecuteCommandLists hook (slot 10): splits execution around Vulkan XMX timeline fence!
static void STDMETHODCALLTYPE hook_XmxExecuteCommandLists(
    ID3D12CommandQueue* queue, UINT numLists, ID3D12CommandList* const* ppLists)
{
    HandoffState::PfnQueueExec origExec = nullptr;
    {
        void** vt = *(void***)queue;
        std::lock_guard<std::mutex> lk(g_xmx.qHookMtx);
        for (const auto& h : g_xmx.qHooks) {
            if (h.vt == vt) { origExec = h.orig; break; }
        }
        if (!origExec && !g_xmx.qHooks.empty()) origExec = g_xmx.qHooks[0].orig;
    }
    if (!origExec) return;

    if (!isActive() || numLists == 0 || !ppLists) {
        origExec(queue, numLists, ppLists);
        return;
    }

    // Fast check if any CL in ppLists has a pending XMX split
    bool anySplit = false;
    {
        std::lock_guard<std::mutex> lk(g_xmx.splitMtx);
        if (!g_xmx.pendingSplits.empty()) {
            for (UINT i = 0; i < numLists; ++i) {
                auto* gcl = reinterpret_cast<ID3D12GraphicsCommandList*>(ppLists[i]);
                if (g_xmx.pendingSplits.find(gcl) != g_xmx.pendingSplits.end()) {
                    anySplit = true;
                    break;
                }
            }
        }
    }
    if (!anySplit) {
        origExec(queue, numLists, ppLists);
        return;
    }

    // Execute segments in strict order: [..headCl] -> Signal(v1) -> VkSubmit(v1->v2) -> Wait(v2) -> [tailCl] -> ...
    std::vector<ID3D12CommandList*> batch;
    batch.reserve(numLists);
    for (UINT i = 0; i < numLists; ++i) {
        auto* gcl = reinterpret_cast<ID3D12GraphicsCommandList*>(ppLists[i]);
        PendingSplit sp{};
        bool hasSp = false;
        {
            std::lock_guard<std::mutex> lk(g_xmx.splitMtx);
            auto it = g_xmx.pendingSplits.find(gcl);
            if (it != g_xmx.pendingSplits.end()) {
                sp = std::move(it->second);
                g_xmx.pendingSplits.erase(it);
                hasSp = true;
            }
        }
        batch.push_back(ppLists[i]);
        if (!hasSp) continue;

        // 1. Submit head batch (includes headCl with pass0..155)
        origExec(queue, (UINT)batch.size(), batch.data());
        batch.clear();

        // 2. DX12 -> Vulkan timeline handoff
        ID3D12Fence* dxFen = g_xmx.bridge.dxFence();
        const uint64_t v1 = g_xmx.bridge.nextFenceVal();
        const uint64_t v2 = g_xmx.bridge.nextFenceVal();
        queue->Signal(dxFen, v1);

        const bool vkOk = g_xmx.bridge.submitBlock(v1, v2, sp.passes.data(), sp.passes.size());
        if (vkOk) {
            queue->Wait(dxFen, v2);
            g_xmx.totalExecHandoffs.fetch_add(1, std::memory_order_relaxed);
            g_xmx.totalVkPasses.fetch_add(sp.passes.size(), std::memory_order_relaxed);
            if (!g_xmx.firstHandoffLogged.exchange(true, std::memory_order_acq_rel) && g_xmx.log) {
                g_xmx.log("[RDNA-MLFG] INTEL-XMX: First DX12<->Vulkan timeline handoff ACTIVE (%zu passes in 1 Vulkan CB, queue=%p)\n",
                          sp.passes.size(), queue);
            }
        } else if (g_xmx.log) {
            g_xmx.log("[RDNA-MLFG] INTEL-XMX WARN: Vulkan submitBlock failed; skipping Wait to avoid GPU hang\n");
        }

        // 3. Submit tailCl (pass187..190 + pass190_multi + game post-work)
        if (sp.tailCl) {
            ID3D12CommandList* tArr[1] = { sp.tailCl };
            origExec(queue, 1u, tArr);
            const uint64_t vDone = g_xmx.bridge.nextFenceVal();
            queue->Signal(dxFen, vDone);
            markTailSlotDone(sp.tailSlot, vDone);
        }
    }
    if (!batch.empty()) {
        origExec(queue, (UINT)batch.size(), batch.data());
    }
}

static bool hookCommandQueueVtable(ID3D12CommandQueue* q) {
    if (!q) return false;
    void** vt = *(void***)q;
    if (!vt) return false;
    if (vt[10] == (void*)&hook_XmxExecuteCommandLists) return true;

    std::lock_guard<std::mutex> lk(g_xmx.qHookMtx);
    if (vt[10] == (void*)&hook_XmxExecuteCommandLists) return true;
    auto orig = reinterpret_cast<HandoffState::PfnQueueExec>(vt[10]);
    if (!orig) return false;
    DWORD oldP = 0;
    if (!VirtualProtect(&vt[10], sizeof(void*), PAGE_READWRITE, &oldP)) return false;
    g_xmx.qHooks.push_back({vt, orig});
    InterlockedExchangePointer(&vt[10], (void*)&hook_XmxExecuteCommandLists);
    if (oldP != PAGE_READWRITE) VirtualProtect(&vt[10], sizeof(void*), oldP, &oldP);
    return true;
}

static void hookAllQueueTypesForDevice(ID3D12Device* dev) {
    if (!dev) return;
    const D3D12_COMMAND_LIST_TYPE types[2] = { D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_LIST_TYPE_COMPUTE };
    for (auto t : types) {
        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = t;
        ID3D12CommandQueue* tmpQ = nullptr;
        if (SUCCEEDED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&tmpQ))) && tmpQ) {
            hookCommandQueueVtable(tmpQ);
            tmpQ->Release();
        }
    }
}

// Called from hook_MfgDispatch when pid == ISLAND_START_PASS (156)
static bool beginIslandSplit(
    ID3D12GraphicsCommandList* headCl,
    ID3D12Device* dev,
    ID3D12DescriptorHeap* const* curHeaps, UINT curHeapCnt,
    ID3D12RootSignature* curRootSig,
    void (STDMETHODCALLTYPE* origSetHeaps)(ID3D12GraphicsCommandList*, UINT, ID3D12DescriptorHeap* const*),
    void (STDMETHODCALLTYPE* origSetRootSig)(ID3D12GraphicsCommandList*, ID3D12RootSignature*))
{
    if (!isActive() || !headCl || !dev) return false;
    if (!ensureClRedirectHooked(headCl)) return false;

    const D3D12_COMMAND_LIST_TYPE clType = headCl->GetType();
    int tailSlot = -1;
    TailSlot* ts = acquireTailSlot(dev, clType, tailSlot);
    if (!ts || !ts->cl) return false;

    // Flush UAV writes on headCl & close headCl right before pass156
    {
        D3D12_RESOURCE_BARRIER uav{};
        uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        uav.UAV.pResource = nullptr;
        auto origBar = reinterpret_cast<void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, const D3D12_RESOURCE_BARRIER*)>(lookupClOrigSlot(headCl, 26));
        if (origBar) origBar(headCl, 1u, &uav);
        auto origClose = reinterpret_cast<HRESULT(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*)>(lookupClOrigSlot(headCl, 9));
        if (origClose) origClose(headCl);
    }

    // Seed tailCl with AMD's active descriptor heaps & root signature so pass187..190 resume seamlessly!
    if (curHeapCnt > 0 && curHeaps && origSetHeaps) {
        origSetHeaps(ts->cl, curHeapCnt, curHeaps);
    }
    if (curRootSig && origSetRootSig) {
        origSetRootSig(ts->cl, curRootSig);
    }

    {
        std::lock_guard<std::mutex> lk(g_xmx.splitMtx);
        g_xmx.curRecording = {};
        g_xmx.curRecording.headCl   = headCl;
        g_xmx.curRecording.tailCl   = ts->cl;
        g_xmx.curRecording.tailSlot = tailSlot;
        g_xmx.curRecording.passes.reserve(32);
    }

    g_xmx.redirectTailCl.store(ts->cl, std::memory_order_release);
    g_xmx.inVulkanIsland.store(true, std::memory_order_release);
    g_xmx.redirectTid.store(GetCurrentThreadId(), std::memory_order_release);
    g_xmx.redirectHeadCl.store(headCl, std::memory_order_release);
    g_xmx.totalSplits.fetch_add(1, std::memory_order_relaxed);
    return true;
}

static void recordIslandPass(int passId, uint32_t gx, uint32_t gy, uint32_t gz,
                             uint32_t overrideNeuralW = 0u, uint32_t overrideNeuralH = 0u) {
    uint32_t tszX = 0, tszY = 0;
    computeIslandTensorSize(passId, g_xmx.dispW, g_xmx.dispH,
                            g_xmx.scalePct.load(std::memory_order_relaxed),
                            overrideNeuralW, overrideNeuralH, tszX, tszY);
    std::lock_guard<std::mutex> lk(g_xmx.splitMtx);
    g_xmx.curRecording.passes.push_back({passId, gx, gy, gz, tszX, tszY});
}

static void leaveIslandToTail() {
    g_xmx.inVulkanIsland.store(false, std::memory_order_release);
}

static bool initHandoff(
    ID3D12Device* dev,
    ID3D12Resource* scratchRes, uint64_t scratchSize,
    ID3D12Resource* initDefRes, uint64_t initSize,
    uint32_t dispW, uint32_t dispH, int scalePct,
    const ProbeResult& probe,
    const std::unordered_map<uint32_t, ShaderSlice>& pack,
    LogFn logFn)
{
    g_xmx.log = logFn;
    g_xmx.dev = dev;
    g_xmx.dispW = dispW;
    g_xmx.dispH = dispH;
    g_xmx.scalePct.store(scalePct, std::memory_order_release);
    g_xmx.firstHandoffLogged.store(false, std::memory_order_release);

    if (!g_xmx.bridge.init(dev, scratchRes, scratchSize, initDefRes, initSize, probe, pack, logFn)) {
        g_xmx.active.store(false, std::memory_order_release);
        return false;
    }
    hookAllQueueTypesForDevice(dev);
    g_xmx.active.store(true, std::memory_order_release);
    return true;
}

static void setLiveNeuralScale(int scalePct) {
    g_xmx.scalePct.store(scalePct, std::memory_order_release);
}

static void shutdownHandoff() {
    g_xmx.active.store(false, std::memory_order_release);
    g_xmx.inVulkanIsland.store(false, std::memory_order_release);
    g_xmx.redirectHeadCl.store(nullptr, std::memory_order_release);
    g_xmx.redirectTailCl.store(nullptr, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(g_xmx.splitMtx);
        g_xmx.pendingSplits.clear();
        g_xmx.curRecording = {};
    }
    // Wait for any in-flight DX12 tail CLs before releasing command allocators & Vulkan bridge
    {
        uint64_t maxDone = 0;
        {
            std::lock_guard<std::mutex> lk(g_xmx.poolMtx);
            for (int i = 0; i < TAIL_POOL_SLOTS; ++i) {
                if (g_xmx.directPool[i].doneFenceVal  > maxDone) maxDone = g_xmx.directPool[i].doneFenceVal;
                if (g_xmx.computePool[i].doneFenceVal > maxDone) maxDone = g_xmx.computePool[i].doneFenceVal;
            }
        }
        ID3D12Fence* dxFen = g_xmx.bridge.dxFence();
        if (maxDone > 0 && dxFen && dxFen->GetCompletedValue() < maxDone) {
            HANDLE ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
            if (ev) {
                if (SUCCEEDED(dxFen->SetEventOnCompletion(maxDone, ev))) {
                    WaitForSingleObject(ev, 500);
                }
                CloseHandle(ev);
            }
        }
    }
    g_xmx.bridge.shutdown();
    {
        std::lock_guard<std::mutex> lk(g_xmx.poolMtx);
        for (int i = 0; i < TAIL_POOL_SLOTS; ++i) {
            if (g_xmx.directPool[i].cl)    { g_xmx.directPool[i].cl->Release();    g_xmx.directPool[i].cl = nullptr; }
            if (g_xmx.directPool[i].alloc) { g_xmx.directPool[i].alloc->Release(); g_xmx.directPool[i].alloc = nullptr; }
            g_xmx.directPool[i].doneFenceVal = 0;
            if (g_xmx.computePool[i].cl)    { g_xmx.computePool[i].cl->Release();    g_xmx.computePool[i].cl = nullptr; }
            if (g_xmx.computePool[i].alloc) { g_xmx.computePool[i].alloc->Release(); g_xmx.computePool[i].alloc = nullptr; }
            g_xmx.computePool[i].doneFenceVal = 0;
        }
    }
    g_xmx.dev = nullptr;
}

} // namespace intel_xmx
