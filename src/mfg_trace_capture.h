// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#pragma once
// Part of NoExcuse-FG (included inside namespace mfg by src/mfg_swapchain.h).
// Opt-in Real-Game G-Buffer Frame Trace Capture (zero overhead when TraceCapture=0).
// Captures consecutive real game frames (raw HW Depth, Motion Vectors, PresentColor,
// HUDLessColor, Camera & FFX metadata) compressed with LZNT1 for offline synthetic
// replay via tests/bench_trace.cpp without keeping 100+ GB games installed.

namespace tracecap {

#pragma pack(push, 1)
struct TraceFrameMeta {
    uint64_t frameID;
    uint32_t prepFlags;
    uint32_t renderW;
    uint32_t renderH;
    uint32_t dispW;
    uint32_t dispH;
    float    jitterX;
    float    jitterY;
    float    mvScaleX;
    float    mvScaleY;
    float    frameTimeDelta;
    uint32_t reset;
    uint32_t hasHudless;
    uint32_t transferFunc;
    uint32_t reserved0;
    float    cameraNear;
    float    cameraFar;
    float    cameraFov;
    float    viewSpaceToMeters;
    float    camPos[3];
    float    camUp[3];
    float    camRight[3];
    float    camFwd[3];
    float    minLum;
    float    maxLum;
    int32_t  genRect[4];
    uint32_t presentDxgiFmt;
    uint32_t hudlessDxgiFmt;
    uint32_t depthDxgiFmt;
    uint32_t mvDxgiFmt;
    uint32_t presentBpp;
    uint32_t hudlessBpp;
    uint32_t depthBpp;
    uint32_t mvBpp;
};
#pragma pack(pop)

static constexpr int RING_SLOTS = 6;
static constexpr uint64_t DRAIN_DELAY_FRAMES = 4;

static DXGI_FORMAT concreteFormat(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:        return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:        return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:     return DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:    return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case DXGI_FORMAT_R16G16_TYPELESS:          return DXGI_FORMAT_R16G16_FLOAT;
        case DXGI_FORMAT_R32G32_TYPELESS:          return DXGI_FORMAT_R32G32_FLOAT;
        case DXGI_FORMAT_R32_TYPELESS:             return DXGI_FORMAT_R32_FLOAT;
        default:                                   return fmt;
    }
}

static uint32_t formatBytesPerPixel(DXGI_FORMAT fmt) {
    switch (concreteFormat(fmt)) {
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_UNORM:
        case DXGI_FORMAT_R16G16B16A16_UINT:
        case DXGI_FORMAT_R16G16B16A16_SNORM:
        case DXGI_FORMAT_R16G16B16A16_SINT:
        case DXGI_FORMAT_R32G32_FLOAT:
        case DXGI_FORMAT_R32G32_UINT:
        case DXGI_FORMAT_R32G32_SINT:
            return 8;
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R11G11B10_FLOAT:
        case DXGI_FORMAT_R16G16_FLOAT:
        case DXGI_FORMAT_R16G16_UNORM:
        case DXGI_FORMAT_R16G16_SNORM:
        case DXGI_FORMAT_R32_FLOAT:
        case DXGI_FORMAT_R32_UINT:
            return 4;
        case DXGI_FORMAT_R16_FLOAT:
        case DXGI_FORMAT_R16_UNORM:
            return 2;
        default:
            return 0;
    }
}

static const char* kTraceDepthCopyHlsl = R"(
cbuffer CB : register(b0) { uint W; uint H; };
Texture2D<float>   g_src : register(t0);
RWTexture2D<float> g_dst : register(u0);
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
    if (tid.x < W && tid.y < H) {
        g_dst[tid.xy] = g_src.Load(int3(tid.xy, 0));
    }
}
)";

struct TraceSlot {
    bool inUse = false;
    bool hasPrep = false;
    bool hasFg = false;
    int  frameIdx = -1;
    uint64_t recordSeq = 0;
    TraceFrameMeta meta{};

    ID3D12Resource* rbDepth = nullptr;
    ID3D12Resource* rbMv = nullptr;
    ID3D12Resource* rbPresent = nullptr;
    ID3D12Resource* rbHudless = nullptr;
    UINT64 szDepth = 0, szMv = 0, szPresent = 0, szHudless = 0;
    UINT   pitchDepth = 0, pitchMv = 0, pitchPresent = 0, pitchHudless = 0;
};

struct TraceDiskJob {
    bool isFinish = false;
    int  frameIdx = 0;
    std::string outDir;
    TraceFrameMeta meta{};
    std::vector<uint8_t> depth;
    std::vector<uint8_t> mv;
    std::vector<uint8_t> present;
    std::vector<uint8_t> hudless;
    // Finish job fields
    std::string gameExe;
    uint32_t dispW = 0, dispH = 0, renderW = 0, renderH = 0;
    uint32_t fgFlags = 0, backBufferFfxFmt = 0, hudlessFfxFmt = 0, mvFfxFmt = 0;
    uint32_t presentDxgiFmt = 0, hudlessDxgiFmt = 0, depthOrigDxgiFmt = 0, mvDxgiFmt = 0;
    int hasHudless = 0;
    int frameCount = 0;
};

struct TraceState {
    std::atomic<bool> enabled{false};
    int targetFrames = 30;
    std::string rootDir;

    std::mutex mtx;
    bool armed = false;
    bool capturing = false;
    bool draining = false;
    std::string activeOutDir;
    int nextFrameIdx = 0;
    uint64_t globalSeq = 0;
    uint64_t drainStartSeq = 0;
    uint32_t idlePollCounter = 0;
    bool prevHotkeyDown = false;

    // Last observed FFX metadata
    uint32_t fgFlags = 0;
    uint32_t backBufferFfxFmt = 0;
    uint32_t lastDispW = 0, lastDispH = 0;
    uint32_t lastRenderW = 0, lastRenderH = 0;
    ID3D12Resource* lastHudlessRes = nullptr;
    uint32_t lastHudlessState = 0;
    uint32_t lastHudlessFfxFmt = 0;
    uint32_t lastMvFfxFmt = 0;
    uint32_t lastPresentDxgiFmt = 0;
    uint32_t lastHudlessDxgiFmt = 0;
    uint32_t lastDepthOrigDxgiFmt = 0;
    uint32_t lastMvDxgiFmt = 0;
    bool     sawHudless = false;
    int      pendingPrepSlot = -1;

    // GPU helpers (lazily created on capture device)
    ID3D12Device* dev = nullptr;
    ID3D12RootSignature* depthRs = nullptr;
    ID3D12PipelineState* depthPso = nullptr;
    ID3D12DescriptorHeap* depthHeap = nullptr;
    UINT depthDescInc = 0;
    uint32_t depthSliceSeq = 0;
    ID3D12Resource* depthStageTex = nullptr;
    uint32_t depthStageW = 0, depthStageH = 0;

    TraceSlot slots[RING_SLOTS];

    // Background writer thread (Win32 CreateThread — zero winpthread!)
    std::mutex qMtx;
    std::deque<TraceDiskJob> queue;
    HANDLE qEvent = nullptr;
    HANDLE writerThread = nullptr;
    uint64_t totalCompressedBytes = 0;
};

static TraceState g_trace;

static bool writeCompressedFile(const std::string& path, const std::vector<uint8_t>& raw, uint64_t& outBytes) {
    if (raw.empty()) return false;
    typedef LONG (NTAPI *PFN_RtlGetCompressionWorkSpaceSize)(USHORT, PULONG, PULONG);
    typedef LONG (NTAPI *PFN_RtlCompressBuffer)(USHORT, PUCHAR, ULONG, PUCHAR, ULONG, ULONG, PULONG, PVOID);
    static PFN_RtlGetCompressionWorkSpaceSize pGetWs = nullptr;
    static PFN_RtlCompressBuffer pComp = nullptr;
    static bool resolved = false;
    if (!resolved) {
        resolved = true;
        HMODULE hNt = GetModuleHandleA("ntdll.dll");
        if (hNt) {
            pGetWs = (PFN_RtlGetCompressionWorkSpaceSize)GetProcAddress(hNt, "RtlGetCompressionWorkSpaceSize");
            pComp  = (PFN_RtlCompressBuffer)GetProcAddress(hNt, "RtlCompressBuffer");
        }
    }

    uint32_t rawSz = (uint32_t)raw.size();
    std::vector<uint8_t> compBuf;
    uint32_t magic = 0x315A4C4Eu; // 'NLZ1' (compressed)
    bool okComp = false;

    if (pGetWs && pComp && rawSz <= 0x40000000u) {
        ULONG wsComp = 0, wsFrag = 0;
        if (pGetWs(0x0002 /*COMPRESSION_FORMAT_LZNT1*/, &wsComp, &wsFrag) == 0 && wsComp > 0) {
            std::vector<uint8_t> ws(wsComp);
            compBuf.resize(rawSz + (rawSz / 8) + 4096);
            ULONG finalSz = 0;
            LONG st = pComp(0x0002, (PUCHAR)raw.data(), rawSz, compBuf.data(), (ULONG)compBuf.size(), 4096, &finalSz, ws.data());
            if (st == 0 && finalSz > 0 && finalSz < rawSz) {
                compBuf.resize(finalSz);
                okComp = true;
            }
        }
    }

    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    if (okComp) {
        fwrite(&magic, 4, 1, f);
        fwrite(&rawSz, 4, 1, f);
        fwrite(compBuf.data(), 1, compBuf.size(), f);
        outBytes += 8 + compBuf.size();
    } else {
        uint32_t rawMagic = 0x30574152u; // 'RAW0' (uncompressed fallback if incompressible)
        fwrite(&rawMagic, 4, 1, f);
        fwrite(&rawSz, 4, 1, f);
        fwrite(raw.data(), 1, raw.size(), f);
        outBytes += 8 + raw.size();
    }
    fclose(f);
    return true;
}

static DWORD WINAPI writerThreadProc(LPVOID) {
    for (;;) {
        TraceDiskJob job;
        bool hasJob = false;
        {
            std::lock_guard<std::mutex> lk(g_trace.qMtx);
            if (!g_trace.queue.empty()) {
                job = std::move(g_trace.queue.front());
                g_trace.queue.pop_front();
                hasJob = true;
            }
        }
        if (!hasJob) {
            if (g_trace.qEvent) WaitForSingleObject(g_trace.qEvent, 100);
            else Sleep(20);
            continue;
        }

        if (!job.isFinish) {
            char fn[64];
            snprintf(fn, sizeof(fn), "\\frame_%04d.meta", job.frameIdx);
            FILE* mf = fopen((job.outDir + fn).c_str(), "wb");
            if (mf) { fwrite(&job.meta, sizeof(job.meta), 1, mf); fclose(mf); }

            if (!job.depth.empty()) {
                snprintf(fn, sizeof(fn), "\\frame_%04d_depth.bin", job.frameIdx);
                writeCompressedFile(job.outDir + fn, job.depth, g_trace.totalCompressedBytes);
            }
            if (!job.mv.empty()) {
                snprintf(fn, sizeof(fn), "\\frame_%04d_mv.bin", job.frameIdx);
                writeCompressedFile(job.outDir + fn, job.mv, g_trace.totalCompressedBytes);
            }
            if (!job.present.empty()) {
                snprintf(fn, sizeof(fn), "\\frame_%04d_present.bin", job.frameIdx);
                writeCompressedFile(job.outDir + fn, job.present, g_trace.totalCompressedBytes);
            }
            if (!job.hudless.empty()) {
                snprintf(fn, sizeof(fn), "\\frame_%04d_hudless.bin", job.frameIdx);
                writeCompressedFile(job.outDir + fn, job.hudless, g_trace.totalCompressedBytes);
            }
        } else {
            FILE* f = fopen((job.outDir + "\\trace.meta").c_str(), "wb");
            if (f) {
                fprintf(f,
                    "version=1\n"
                    "game=%s\n"
                    "dispW=%u\n"
                    "dispH=%u\n"
                    "renderW=%u\n"
                    "renderH=%u\n"
                    "fgFlags=%u\n"
                    "backBufferFfxFmt=%u\n"
                    "presentDxgiFmt=%u\n"
                    "hudlessDxgiFmt=%u\n"
                    "hudlessFfxFmt=%u\n"
                    "depthDxgiFmt=41\n"
                    "depthOrigDxgiFmt=%u\n"
                    "mvDxgiFmt=%u\n"
                    "mvFfxFmt=%u\n"
                    "hasHudless=%d\n"
                    "compressed=1\n"
                    "frameCount=%d\n",
                    job.gameExe.c_str(),
                    job.dispW, job.dispH, job.renderW, job.renderH,
                    job.fgFlags, job.backBufferFfxFmt,
                    job.presentDxgiFmt, job.hudlessDxgiFmt, job.hudlessFfxFmt,
                    job.depthOrigDxgiFmt, job.mvDxgiFmt, job.mvFfxFmt,
                    job.hasHudless, job.frameCount);
                fclose(f);
            }
            FILE* doneF = fopen((job.outDir + "\\trace.done").c_str(), "wb");
            if (doneF) { fprintf(doneF, "OK %d frames\n", job.frameCount); fclose(doneF); }
            if (g_mfg.log) {
                g_mfg.log("[RDNA-MLFG] TRACE-CAPTURE: DONE! Saved %d frames (%.1f MB) to '%s'\n",
                    job.frameCount, (double)g_trace.totalCompressedBytes / (1024.0 * 1024.0), job.outDir.c_str());
            }
            g_trace.totalCompressedBytes = 0;
        }
    }
    return 0;
}

static void ensureWriterThreadLocked() {
    if (!g_trace.qEvent) g_trace.qEvent = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    if (!g_trace.writerThread) g_trace.writerThread = CreateThread(nullptr, 0, writerThreadProc, nullptr, 0, nullptr);
}

static void createDirectoriesRecursive(const std::string& path) {
    std::string cur;
    for (size_t i = 0; i < path.size(); ++i) {
        char c = path[i];
        cur.push_back(c);
        if ((c == '\\' || c == '/') && cur.size() > 3) {
            CreateDirectoryA(cur.c_str(), nullptr);
        }
    }
    if (!cur.empty()) CreateDirectoryA(cur.c_str(), nullptr);
}

static std::string getGameExeName() {
    char exe[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    const char* slash = strrchr(exe, '\\');
    return slash ? std::string(slash + 1) : std::string(exe);
}

static std::string getGameExeStem() {
    std::string n = getGameExeName();
    size_t dot = n.rfind('.');
    if (dot != std::string::npos) n.resize(dot);
    return n.empty() ? "game" : n;
}

static bool ensureDepthCopyPipelineLocked(ID3D12Device* dev, uint32_t w, uint32_t h) {
    if (g_trace.dev != dev) {
        if (g_trace.depthStageTex) { g_trace.depthStageTex->Release(); g_trace.depthStageTex = nullptr; }
        if (g_trace.depthHeap) { g_trace.depthHeap->Release(); g_trace.depthHeap = nullptr; }
        if (g_trace.depthPso) { g_trace.depthPso->Release(); g_trace.depthPso = nullptr; }
        if (g_trace.depthRs) { g_trace.depthRs->Release(); g_trace.depthRs = nullptr; }
        for (int i = 0; i < RING_SLOTS; ++i) {
            auto& s = g_trace.slots[i];
            if (s.rbDepth) { s.rbDepth->Release(); s.rbDepth = nullptr; }
            if (s.rbMv) { s.rbMv->Release(); s.rbMv = nullptr; }
            if (s.rbPresent) { s.rbPresent->Release(); s.rbPresent = nullptr; }
            if (s.rbHudless) { s.rbHudless->Release(); s.rbHudless = nullptr; }
            s.szDepth = s.szMv = s.szPresent = s.szHudless = 0;
        }
        g_trace.dev = dev;
        g_trace.depthStageW = g_trace.depthStageH = 0;
    }

    if (!g_trace.depthPso) {
        HMODULE hComp = LoadLibraryA("d3dcompiler_47.dll");
        if (!hComp) return false;
        typedef HRESULT (WINAPI *PFN_D3DCompile)(LPCVOID, SIZE_T, LPCSTR, const void*, void*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
        auto pCompile = (PFN_D3DCompile)GetProcAddress(hComp, "D3DCompile");
        if (!pCompile) return false;

        ID3DBlob* csBlob = nullptr; ID3DBlob* errBlob = nullptr;
        HRESULT hr = pCompile(kTraceDepthCopyHlsl, strlen(kTraceDepthCopyHlsl), "trace_depth_copy.hlsl",
            nullptr, nullptr, "main", "cs_5_0", (1u << 15), 0, &csBlob, &errBlob);
        if (errBlob) errBlob->Release();
        if (FAILED(hr) || !csBlob) return false;

        D3D12_DESCRIPTOR_RANGE ranges[2] = {};
        ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        ranges[0].NumDescriptors = 1; ranges[0].BaseShaderRegister = 0; ranges[0].OffsetInDescriptorsFromTableStart = 0;
        ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        ranges[1].NumDescriptors = 1; ranges[1].BaseShaderRegister = 0; ranges[1].OffsetInDescriptorsFromTableStart = 1;

        D3D12_ROOT_PARAMETER params[2] = {};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants = {0, 0, 2};
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable = {2, ranges};
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_ROOT_SIGNATURE_DESC rsd = {};
        rsd.NumParameters = 2; rsd.pParameters = params;
        HMODULE hD3d12 = GetModuleHandleA("d3d12.dll");
        if (!hD3d12) hD3d12 = LoadLibraryA("d3d12.dll");
        typedef HRESULT (WINAPI *PFN_D3D12SerializeRootSignature)(const D3D12_ROOT_SIGNATURE_DESC*, D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**, ID3DBlob**);
        auto pSer = hD3d12 ? (PFN_D3D12SerializeRootSignature)GetProcAddress(hD3d12, "D3D12SerializeRootSignature") : nullptr;
        if (!pSer) { csBlob->Release(); return false; }
        ID3DBlob* rsBlob = nullptr;
        hr = pSer(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &rsBlob, nullptr);
        if (FAILED(hr) || !rsBlob) { csBlob->Release(); return false; }
        hr = dev->CreateRootSignature(0, rsBlob->GetBufferPointer(), rsBlob->GetBufferSize(), IID_PPV_ARGS(&g_trace.depthRs));
        rsBlob->Release();
        if (FAILED(hr) || !g_trace.depthRs) { csBlob->Release(); return false; }

        D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = g_trace.depthRs;
        pd.CS = {csBlob->GetBufferPointer(), csBlob->GetBufferSize()};
        hr = dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&g_trace.depthPso));
        csBlob->Release();
        if (FAILED(hr) || !g_trace.depthPso) return false;

        D3D12_DESCRIPTOR_HEAP_DESC hd = {};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = 32;
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g_trace.depthHeap)))) return false;
        g_trace.depthDescInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }

    if (!g_trace.depthStageTex || g_trace.depthStageW != w || g_trace.depthStageH != h) {
        if (g_trace.depthStageTex) { g_trace.depthStageTex->Release(); g_trace.depthStageTex = nullptr; }
        D3D12_HEAP_PROPERTIES hp = {D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC rd = {};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = w; rd.Height = h; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
        rd.Format = DXGI_FORMAT_R32_FLOAT;
        rd.SampleDesc.Count = 1;
        rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
                D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&g_trace.depthStageTex)))) {
            return false;
        }
        g_trace.depthStageW = w;
        g_trace.depthStageH = h;
    }
    return true;
}

static bool ensureReadbackBuf(ID3D12Device* dev, ID3D12Resource*& buf, UINT64& curSz, UINT64 needSz) {
    if (buf && curSz >= needSz) return true;
    if (buf) { buf->Release(); buf = nullptr; curSz = 0; }
    D3D12_HEAP_PROPERTIES hp = {D3D12_HEAP_TYPE_READBACK};
    D3D12_RESOURCE_DESC rd = {};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = needSz; rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
    rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&buf)))) {
        return false;
    }
    curSz = needSz;
    return true;
}

static void readbackToTightVec(ID3D12Resource* rb, UINT pitch, uint32_t w, uint32_t h, uint32_t bpp, std::vector<uint8_t>& out) {
    if (!rb || w == 0 || h == 0 || bpp == 0 || pitch < w * bpp) return;
    uint8_t* ptr = nullptr;
    if (FAILED(rb->Map(0, nullptr, (void**)&ptr)) || !ptr) return;
    out.resize((size_t)w * h * bpp);
    const size_t rowBytes = (size_t)w * bpp;
    for (uint32_t y = 0; y < h; ++y) {
        memcpy(out.data() + (size_t)y * rowBytes, ptr + (size_t)y * pitch, rowBytes);
    }
    D3D12_RANGE wr = {0, 0};
    rb->Unmap(0, &wr);
}

static void flushReadySlotsLocked(bool forceAll) {
    for (int i = 0; i < RING_SLOTS; ++i) {
        TraceSlot& s = g_trace.slots[i];
        if (!s.inUse || !s.hasPrep || !s.hasFg) continue;
        if (!forceAll && (g_trace.globalSeq < s.recordSeq + DRAIN_DELAY_FRAMES)) continue;

        TraceDiskJob job;
        job.isFinish = false;
        job.frameIdx = s.frameIdx;
        job.outDir = g_trace.activeOutDir;
        job.meta = s.meta;
        readbackToTightVec(s.rbDepth,   s.pitchDepth,   s.meta.renderW, s.meta.renderH, s.meta.depthBpp,   job.depth);
        readbackToTightVec(s.rbMv,      s.pitchMv,      s.meta.renderW, s.meta.renderH, s.meta.mvBpp,      job.mv);
        readbackToTightVec(s.rbPresent, s.pitchPresent, s.meta.dispW,   s.meta.dispH,   s.meta.presentBpp, job.present);
        if (s.meta.hasHudless) {
            readbackToTightVec(s.rbHudless, s.pitchHudless, s.meta.dispW, s.meta.dispH, s.meta.hudlessBpp, job.hudless);
        }
        s.inUse = false;
        s.hasPrep = false;
        s.hasFg = false;

        ensureWriterThreadLocked();
        {
            std::lock_guard<std::mutex> qlk(g_trace.qMtx);
            g_trace.queue.push_back(std::move(job));
        }
        if (g_trace.qEvent) SetEvent(g_trace.qEvent);
    }
}

static void startCaptureLocked(const std::string& customName) {
    std::string folderName = customName;
    if (folderName.empty()) {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        char ts[64];
        snprintf(ts, sizeof(ts), "%s_%04d%02d%02d_%02d%02d%02d",
            getGameExeStem().c_str(), st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        folderName = ts;
    }
    g_trace.activeOutDir = g_trace.rootDir + "\\" + folderName;
    createDirectoriesRecursive(g_trace.activeOutDir);
    g_trace.armed = false;
    g_trace.capturing = true;
    g_trace.draining = false;
    g_trace.nextFrameIdx = 0;
    g_trace.pendingPrepSlot = -1;
    g_trace.sawHudless = false;
    g_trace.totalCompressedBytes = 0;
    for (int i = 0; i < RING_SLOTS; ++i) {
        g_trace.slots[i].inUse = false;
        g_trace.slots[i].hasPrep = false;
        g_trace.slots[i].hasFg = false;
    }
    if (g_mfg.log) {
        g_mfg.log("[RDNA-MLFG] TRACE-CAPTURE: STARTED (%d frames) -> '%s'\n",
            g_trace.targetFrames, g_trace.activeOutDir.c_str());
    }
}

static void pollTriggersLocked() {
    if (g_trace.capturing || g_trace.draining) return;

    // 1. Hotkey: Ctrl + F6
    const bool hkDown = ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) && ((GetAsyncKeyState(VK_F6) & 0x8000) != 0);
    if (hkDown && !g_trace.prevHotkeyDown) {
        g_trace.prevHotkeyDown = true;
        startCaptureLocked("");
        return;
    }
    g_trace.prevHotkeyDown = hkDown;

    // 2. Trigger file: <rootDir>\capture_now.trigger (checked every 15 frames)
    if ((++g_trace.idlePollCounter % 15u) == 0u) {
        std::string trigPath = g_trace.rootDir + "\\capture_now.trigger";
        FILE* tf = fopen(trigPath.c_str(), "rb");
        if (tf) {
            char nameBuf[128] = {};
            if (fgets(nameBuf, sizeof(nameBuf), tf)) {
                size_t len = strlen(nameBuf);
                while (len > 0 && (nameBuf[len - 1] == '\r' || nameBuf[len - 1] == '\n' || nameBuf[len - 1] == ' ')) {
                    nameBuf[--len] = '\0';
                }
            }
            fclose(tf);
            DeleteFileA(trigPath.c_str());
            startCaptureLocked(nameBuf);
        }
    }
}

static void checkDrainCompleteLocked() {
    if (!g_trace.draining) return;
    if (g_trace.globalSeq >= g_trace.drainStartSeq + DRAIN_DELAY_FRAMES + 1) {
        flushReadySlotsLocked(true);
        g_trace.draining = false;

        TraceDiskJob fin;
        fin.isFinish = true;
        fin.outDir = g_trace.activeOutDir;
        fin.gameExe = getGameExeName();
        fin.dispW = g_trace.lastDispW;
        fin.dispH = g_trace.lastDispH;
        fin.renderW = g_trace.lastRenderW;
        fin.renderH = g_trace.lastRenderH;
        fin.fgFlags = g_trace.fgFlags;
        fin.backBufferFfxFmt = g_trace.backBufferFfxFmt;
        fin.hudlessFfxFmt = g_trace.lastHudlessFfxFmt;
        fin.mvFfxFmt = g_trace.lastMvFfxFmt;
        fin.presentDxgiFmt = g_trace.lastPresentDxgiFmt;
        fin.hudlessDxgiFmt = g_trace.lastHudlessDxgiFmt;
        fin.depthOrigDxgiFmt = g_trace.lastDepthOrigDxgiFmt;
        fin.mvDxgiFmt = g_trace.lastMvDxgiFmt;
        fin.hasHudless = g_trace.sawHudless ? 1 : 0;
        fin.frameCount = g_trace.nextFrameIdx;

        ensureWriterThreadLocked();
        {
            std::lock_guard<std::mutex> qlk(g_trace.qMtx);
            g_trace.queue.push_back(std::move(fin));
        }
        if (g_trace.qEvent) SetEvent(g_trace.qEvent);
    }
}

static bool copyTexRegionToReadback(
    ID3D12Device* dev,
    ID3D12GraphicsCommandList* cl,
    ID3D12Resource* srcTex,
    D3D12_RESOURCE_STATES origState,
    uint32_t capW, uint32_t capH,
    ID3D12Resource*& rbBuf, UINT64& rbSz, UINT& outPitch,
    DXGI_FORMAT& outConcreteFmt, uint32_t& outBpp)
{
    if (!dev || !cl || !srcTex || capW == 0 || capH == 0) return false;
    D3D12_RESOURCE_DESC rd = srcTex->GetDesc();
    if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || rd.SampleDesc.Count != 1) return false;
    DXGI_FORMAT cfmt = concreteFormat(rd.Format);
    uint32_t bpp = formatBytesPerPixel(cfmt);
    if (bpp == 0) return false;

    D3D12_RESOURCE_DESC boxDesc = rd;
    boxDesc.Width = capW;
    boxDesc.Height = capH;
    boxDesc.MipLevels = 1;
    boxDesc.DepthOrArraySize = 1;
    boxDesc.Format = cfmt;

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp = {};
    UINT numRows = 0; UINT64 rowBytes = 0, totalBytes = 0;
    dev->GetCopyableFootprints(&boxDesc, 0, 1, 0, &fp, &numRows, &rowBytes, &totalBytes);
    if (totalBytes == 0 || !ensureReadbackBuf(dev, rbBuf, rbSz, totalBytes)) return false;

    const bool needTrans = (origState != D3D12_RESOURCE_STATE_COPY_SOURCE);
    if (needTrans) {
        D3D12_RESOURCE_BARRIER b = {};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = {srcTex, 0, origState, D3D12_RESOURCE_STATE_COPY_SOURCE};
        cl->ResourceBarrier(1, &b);
    }

    D3D12_TEXTURE_COPY_LOCATION dst = {};
    dst.pResource = rbBuf;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint = fp;
    D3D12_TEXTURE_COPY_LOCATION src = {};
    src.pResource = srcTex;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src.SubresourceIndex = 0;
    D3D12_BOX box = {0, 0, 0, capW, capH, 1};
    cl->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);

    if (needTrans) {
        D3D12_RESOURCE_BARRIER b = {};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = {srcTex, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, origState};
        cl->ResourceBarrier(1, &b);
    }

    outPitch = fp.Footprint.RowPitch;
    outConcreteFmt = cfmt;
    outBpp = bpp;
    return true;
}

} // namespace tracecap

// ============================================================================
// Public hooks called from wrapper.cpp / mfg_dispatch.h
// ============================================================================

static void initTraceCapture(bool enable, int frames, const char* customDir) {
    tracecap::g_trace.enabled.store(enable, std::memory_order_release);
    if (!enable) return;
    tracecap::g_trace.targetFrames = std::clamp(frames, 4, 120);
    if (customDir && customDir[0]) {
        tracecap::g_trace.rootDir = customDir;
    } else {
        char localApp[MAX_PATH] = {};
        GetEnvironmentVariableA("LOCALAPPDATA", localApp, MAX_PATH);
        tracecap::g_trace.rootDir = std::string(localApp) + "\\RDNA3-MLFG\\bench_datasets\\traces";
    }
    tracecap::createDirectoriesRecursive(tracecap::g_trace.rootDir);
    if (g_mfg.log) {
        g_mfg.log("[RDNA-MLFG] TRACE-CAPTURE: ARMED (Ctrl+F6 or '%s\\capture_now.trigger' -> %d frames)\n",
            tracecap::g_trace.rootDir.c_str(), tracecap::g_trace.targetFrames);
    }
}

static void onTraceCreateFg(uint32_t fgFlags, uint32_t backBufferFfxFmt) {
    if (!tracecap::g_trace.enabled.load(std::memory_order_relaxed)) return;
    std::lock_guard<std::mutex> lk(tracecap::g_trace.mtx);
    tracecap::g_trace.fgFlags = fgFlags;
    tracecap::g_trace.backBufferFfxFmt = backBufferFfxFmt;
}

static void onTraceConfigureFg(void* hudlessRes, uint32_t hudlessFfxFmt, uint32_t hudlessState) {
    if (!tracecap::g_trace.enabled.load(std::memory_order_relaxed)) return;
    std::lock_guard<std::mutex> lk(tracecap::g_trace.mtx);
    tracecap::g_trace.lastHudlessRes    = (ID3D12Resource*)hudlessRes;
    tracecap::g_trace.lastHudlessFfxFmt = hudlessFfxFmt;
    tracecap::g_trace.lastHudlessState  = hudlessState;
}

static void onTracePrepare(const void* prepDesc) {
    if (!tracecap::g_trace.enabled.load(std::memory_order_relaxed) || !prepDesc) return;
    std::lock_guard<std::mutex> lk(tracecap::g_trace.mtx);
    tracecap::g_trace.globalSeq++;
    tracecap::flushReadySlotsLocked(false);
    tracecap::checkDrainCompleteLocked();
    tracecap::pollTriggersLocked();
    if (!tracecap::g_trace.capturing) return;
    if (tracecap::g_trace.nextFrameIdx >= tracecap::g_trace.targetFrames) return;

    const uint8_t* pr = (const uint8_t*)prepDesc;
    const uint64_t type = *(const uint64_t*)(pr + 0);
    const bool isV2 = (type == 0x0002000CULL);
    auto* cl = *(ID3D12GraphicsCommandList* const*)(pr + 32);
    const uint32_t renderW = *(const uint32_t*)(pr + 40);
    const uint32_t renderH = *(const uint32_t*)(pr + 44);
    auto* depthRes = *(ID3D12Resource* const*)(pr + 88);
    const uint32_t depthFfxState = *(const uint32_t*)(pr + 128);
    auto* mvRes = *(ID3D12Resource* const*)(pr + 136);
    const uint32_t mvFfxFmt = *(const uint32_t*)(pr + 148);
    const uint32_t mvFfxState = *(const uint32_t*)(pr + 176);
    if (!cl || !depthRes || !mvRes || renderW < 64u || renderH < 64u) return;

    const int slotIdx = tracecap::g_trace.nextFrameIdx % tracecap::RING_SLOTS;
    tracecap::TraceSlot& slot = tracecap::g_trace.slots[slotIdx];
    if (slot.inUse) {
        // Force-drain oldest slot if ring wrapped early
        tracecap::flushReadySlotsLocked(true);
    }

    ID3D12Device* dev = nullptr;
    if (FAILED(depthRes->GetDevice(IID_PPV_ARGS(&dev))) || !dev) return;

    D3D12_RESOURCE_DESC drd = depthRes->GetDesc();
    D3D12_RESOURCE_DESC mrd = mvRes->GetDesc();
    const uint32_t capW = std::min<uint32_t>(renderW, std::min<uint32_t>((uint32_t)drd.Width, (uint32_t)mrd.Width));
    const uint32_t capH = std::min<uint32_t>(renderH, std::min<uint32_t>(drd.Height, mrd.Height));
    const DXGI_FORMAT depthSrvFmt = depthResourceToSrvFormat(drd.Format);
    if (capW < 64u || capH < 64u || depthSrvFmt == DXGI_FORMAT_UNKNOWN) {
        dev->Release();
        return;
    }

    if (!tracecap::ensureDepthCopyPipelineLocked(dev, capW, capH)) {
        dev->Release();
        return;
    }

    // 1. Copy raw HW depth via compute shader -> R32_FLOAT staging texture -> readback buffer
    const uint32_t slice = (tracecap::g_trace.depthSliceSeq++) & 15u;
    const SIZE_T sliceCpu = tracecap::g_trace.depthHeap->GetCPUDescriptorHandleForHeapStart().ptr + (SIZE_T)(slice * 2u) * tracecap::g_trace.depthDescInc;
    const UINT64 sliceGpu = tracecap::g_trace.depthHeap->GetGPUDescriptorHandleForHeapStart().ptr + (UINT64)(slice * 2u) * tracecap::g_trace.depthDescInc;

    D3D12_SHADER_RESOURCE_VIEW_DESC sv = {};
    sv.Format = depthSrvFmt;
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    dev->CreateShaderResourceView(depthRes, &sv, {sliceCpu});

    D3D12_UNORDERED_ACCESS_VIEW_DESC uv = {};
    uv.Format = DXGI_FORMAT_R32_FLOAT;
    uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    dev->CreateUnorderedAccessView(tracecap::g_trace.depthStageTex, nullptr, &uv, {sliceCpu + tracecap::g_trace.depthDescInc});

    const D3D12_RESOURCE_STATES depthOrig = ffxStateToD3d12State(depthFfxState);
    const bool needDepthTrans = ((depthOrig & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) == 0);
    D3D12_RESOURCE_BARRIER bIn[2] = {};
    UINT nIn = 0;
    if (needDepthTrans) {
        bIn[nIn].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bIn[nIn++].Transition = {depthRes, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, depthOrig, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
    }
    bIn[nIn].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    bIn[nIn++].Transition = {tracecap::g_trace.depthStageTex, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
    cl->ResourceBarrier(nIn, bIn);

    ID3D12DescriptorHeap* heaps[1] = {tracecap::g_trace.depthHeap};
    cl->SetDescriptorHeaps(1, heaps);
    cl->SetComputeRootSignature(tracecap::g_trace.depthRs);
    cl->SetPipelineState(tracecap::g_trace.depthPso);
    const uint32_t wh[2] = {capW, capH};
    cl->SetComputeRoot32BitConstants(0, 2, wh, 0);
    cl->SetComputeRootDescriptorTable(1, {sliceGpu});
    cl->Dispatch((capW + 7u) / 8u, (capH + 7u) / 8u, 1);

    D3D12_RESOURCE_BARRIER bMid[2] = {};
    UINT nMid = 0;
    bMid[nMid].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    bMid[nMid++].Transition = {tracecap::g_trace.depthStageTex, 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE};
    if (needDepthTrans) {
        bMid[nMid].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bMid[nMid++].Transition = {depthRes, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, depthOrig};
    }
    cl->ResourceBarrier(nMid, bMid);

    DXGI_FORMAT dFmt = DXGI_FORMAT_R32_FLOAT;
    uint32_t dBpp = 4;
    bool okDepth = tracecap::copyTexRegionToReadback(dev, cl, tracecap::g_trace.depthStageTex,
        D3D12_RESOURCE_STATE_COPY_SOURCE, capW, capH,
        slot.rbDepth, slot.szDepth, slot.pitchDepth, dFmt, dBpp);

    D3D12_RESOURCE_BARRIER bEnd = {};
    bEnd.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    bEnd.Transition = {tracecap::g_trace.depthStageTex, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON};
    cl->ResourceBarrier(1, &bEnd);

    // 2. Copy Motion Vectors
    DXGI_FORMAT mvFmt = DXGI_FORMAT_UNKNOWN;
    uint32_t mvBpp = 0;
    const D3D12_RESOURCE_STATES mvOrig = ffxStateToD3d12State(mvFfxState);
    bool okMv = tracecap::copyTexRegionToReadback(dev, cl, mvRes, mvOrig, capW, capH,
        slot.rbMv, slot.szMv, slot.pitchMv, mvFmt, mvBpp);

    dev->Release();
    if (!okDepth || !okMv) return;

    slot.meta = {};
    slot.meta.frameID          = *(const uint64_t*)(pr + 16);
    slot.meta.prepFlags        = *(const uint32_t*)(pr + 24);
    slot.meta.renderW          = capW;
    slot.meta.renderH          = capH;
    slot.meta.jitterX          = *(const float*)(pr + 48);
    slot.meta.jitterY          = *(const float*)(pr + 52);
    slot.meta.mvScaleX         = *(const float*)(pr + 56);
    slot.meta.mvScaleY         = *(const float*)(pr + 60);
    slot.meta.frameTimeDelta   = *(const float*)(pr + 64);
    slot.meta.reset            = (pr[68] != 0) ? 1u : 0u;
    slot.meta.cameraNear       = *(const float*)(pr + 72);
    slot.meta.cameraFar        = *(const float*)(pr + 76);
    slot.meta.cameraFov        = *(const float*)(pr + 80);
    slot.meta.viewSpaceToMeters = *(const float*)(pr + 84);
    if (isV2) {
        memcpy(slot.meta.camPos,   pr + 184, 12);
        memcpy(slot.meta.camUp,    pr + 196, 12);
        memcpy(slot.meta.camRight, pr + 208, 12);
        memcpy(slot.meta.camFwd,   pr + 220, 12);
    } else {
        slot.meta.camUp[1] = 1.0f; slot.meta.camRight[0] = 1.0f; slot.meta.camFwd[2] = 1.0f;
    }
    slot.meta.depthDxgiFmt = (uint32_t)dFmt;
    slot.meta.mvDxgiFmt    = (uint32_t)mvFmt;
    slot.meta.depthBpp     = dBpp;
    slot.meta.mvBpp        = mvBpp;

    slot.inUse = true;
    slot.hasPrep = true;
    slot.hasFg = false;
    slot.frameIdx = tracecap::g_trace.nextFrameIdx;
    tracecap::g_trace.pendingPrepSlot = slotIdx;
    tracecap::g_trace.lastRenderW = capW;
    tracecap::g_trace.lastRenderH = capH;
    tracecap::g_trace.lastMvFfxFmt = mvFfxFmt;
    tracecap::g_trace.lastMvDxgiFmt = (uint32_t)mvFmt;
    tracecap::g_trace.lastDepthOrigDxgiFmt = (uint32_t)drd.Format;
}

static void onTraceFgDispatch(const void* fgDesc) {
    if (!tracecap::g_trace.enabled.load(std::memory_order_relaxed) || !fgDesc) return;
    std::lock_guard<std::mutex> lk(tracecap::g_trace.mtx);
    if (tracecap::g_trace.draining) {
        tracecap::g_trace.globalSeq++;
        tracecap::flushReadySlotsLocked(false);
        tracecap::checkDrainCompleteLocked();
        return;
    }
    if (!tracecap::g_trace.capturing) return;
    const int slotIdx = tracecap::g_trace.pendingPrepSlot;
    if (slotIdx < 0 || slotIdx >= tracecap::RING_SLOTS) return;
    tracecap::TraceSlot& slot = tracecap::g_trace.slots[slotIdx];
    if (!slot.inUse || !slot.hasPrep || slot.hasFg) return;

    const uint8_t* raw = (const uint8_t*)fgDesc;
    auto* cl = *(ID3D12GraphicsCommandList* const*)(raw + 16);
    auto* presentRes = *(ID3D12Resource* const*)(raw + 24);
    const uint32_t presentFfxState = *(const uint32_t*)(raw + 64);
    if (!cl || !presentRes) return;

    ID3D12Device* dev = nullptr;
    if (FAILED(presentRes->GetDevice(IID_PPV_ARGS(&dev))) || !dev) return;

    D3D12_RESOURCE_DESC prd = presentRes->GetDesc();
    const uint32_t dispW = (uint32_t)prd.Width;
    const uint32_t dispH = prd.Height;

    DXGI_FORMAT pFmt = DXGI_FORMAT_UNKNOWN;
    uint32_t pBpp = 0;
    const D3D12_RESOURCE_STATES pOrig = ffxStateToD3d12State(presentFfxState);
    bool okPres = tracecap::copyTexRegionToReadback(dev, cl, presentRes, pOrig, dispW, dispH,
        slot.rbPresent, slot.szPresent, slot.pitchPresent, pFmt, pBpp);

    bool okHud = false;
    DXGI_FORMAT hFmt = DXGI_FORMAT_UNKNOWN;
    uint32_t hBpp = 0;
    ID3D12Resource* hudRes = tracecap::g_trace.lastHudlessRes;
    if (okPres && hudRes) {
        D3D12_RESOURCE_DESC hrd = hudRes->GetDesc();
        if ((uint32_t)hrd.Width == dispW && hrd.Height == dispH) {
            const D3D12_RESOURCE_STATES hOrig = ffxStateToD3d12State(tracecap::g_trace.lastHudlessState);
            okHud = tracecap::copyTexRegionToReadback(dev, cl, hudRes, hOrig, dispW, dispH,
                slot.rbHudless, slot.szHudless, slot.pitchHudless, hFmt, hBpp);
        }
    }
    dev->Release();
    if (!okPres) return;

    slot.meta.dispW          = dispW;
    slot.meta.dispH          = dispH;
    slot.meta.hasHudless     = okHud ? 1u : 0u;
    slot.meta.transferFunc   = *(const uint32_t*)(raw + 272);
    slot.meta.minLum         = *(const float*)(raw + 276);
    slot.meta.maxLum         = *(const float*)(raw + 280);
    memcpy(slot.meta.genRect, raw + 284, 16);
    slot.meta.presentDxgiFmt = (uint32_t)pFmt;
    slot.meta.presentBpp     = pBpp;
    slot.meta.hudlessDxgiFmt = okHud ? (uint32_t)hFmt : 0u;
    slot.meta.hudlessBpp     = okHud ? hBpp : 0u;

    slot.hasFg = true;
    slot.recordSeq = tracecap::g_trace.globalSeq;
    tracecap::g_trace.pendingPrepSlot = -1;
    tracecap::g_trace.lastDispW = dispW;
    tracecap::g_trace.lastDispH = dispH;
    tracecap::g_trace.lastPresentDxgiFmt = (uint32_t)pFmt;
    if (okHud) {
        tracecap::g_trace.sawHudless = true;
        tracecap::g_trace.lastHudlessDxgiFmt = (uint32_t)hFmt;
    }

    tracecap::g_trace.nextFrameIdx++;
    if (tracecap::g_trace.nextFrameIdx >= tracecap::g_trace.targetFrames) {
        tracecap::g_trace.capturing = false;
        tracecap::g_trace.draining = true;
        tracecap::g_trace.drainStartSeq = tracecap::g_trace.globalSeq;
        if (g_mfg.log) {
            g_mfg.log("[RDNA-MLFG] TRACE-CAPTURE: Recorded %d/%d frames on GPU; draining readback ring...\n",
                tracecap::g_trace.nextFrameIdx, tracecap::g_trace.targetFrames);
        }
    }
}
