// Procedural 1440p 3D DX12 Benchmark & Quality Gate for NoExcuse-FG
// Renders a high-frequency textured 3D scene (camera pan/pitch, 4 moving 3D objects,
// static FPS foreground weapon silhouette, HUD overlay, true reverse-Z R32_FLOAT depth,
// and analytic pixel-accurate R16G16_FLOAT motion vectors) + analytic ground-truth at
// fractional sub-frame times t_interp to score PSNR, SSIM, MAE, MaxDiff, Weapon-Halo ROI,
// and exact end-to-end GPU timestamp ms.
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>
#include <algorithm>
#include <atomic>

#include "ffx_api.h"
#include "ffx_api_types.h"
#include "ffx_api_dx12.h"

struct FfxCreateSCForHwnd {
    ffxCreateContextDescHeader       header;
    IDXGISwapChain4**                swapchain;
    HWND                             hwnd;
    DXGI_SWAP_CHAIN_DESC1*           desc;
    DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreenDesc;
    IDXGIFactory*                    dxgiFactory;
    ID3D12CommandQueue*              gameQueue;
};
struct FfxCreateFG {
    ffxCreateContextDescHeader header;
    uint32_t flags;
    FfxApiDimensions2D displaySize;
    FfxApiDimensions2D maxRenderSize;
    uint32_t backBufferFormat;
};
struct FfxConfigureFG {
    ffxConfigureDescHeader header;
    void* swapChain;
    void* presentCallback;
    void* presentCallbackUserContext;
    void* frameGenerationCallback;
    void* frameGenerationCallbackUserContext;
    bool  frameGenerationEnabled;
    bool  allowAsyncWorkloads;
    FfxApiResource HUDLessColor;
    uint32_t flags;
    bool  onlyPresentGenerated;
    FfxApiRect2D generationRect;
    uint64_t frameID;
};
struct FfxDispatchFG {
    ffxDispatchDescHeader header;
    void* commandList;
    FfxApiResource presentColor;
    FfxApiResource outputs[4];
    uint32_t numGeneratedFrames;
    bool reset;
    uint32_t backbufferTransferFunction;
    float minMaxLuminance[2];
    FfxApiRect2D generationRect;
    uint64_t frameID;
};
struct FfxDispatchPrepV2 {
    ffxDispatchDescHeader header;
    uint64_t frameID;
    uint32_t flags;
    void* commandList;
    FfxApiDimensions2D renderSize;
    FfxApiFloatCoords2D jitterOffset;
    FfxApiFloatCoords2D motionVectorScale;
    float frameTimeDelta;
    bool reset;
    float cameraNear, cameraFar, cameraFovAngleVertical, viewSpaceToMetersFactor;
    FfxApiResource depth;
    FfxApiResource motionVectors;
    float cameraPosition[3], cameraUp[3], cameraRight[3], cameraForward[3];
};

typedef ffxReturnCode_t (*PFN_ffxCreateContext)(ffxContext*, ffxCreateContextDescHeader*, const void*);
typedef ffxReturnCode_t (*PFN_ffxDestroyContext)(ffxContext*, const void*);
typedef ffxReturnCode_t (*PFN_ffxConfigure)(ffxContext*, const ffxConfigureDescHeader*);
typedef ffxReturnCode_t (*PFN_ffxDispatch)(ffxContext*, const ffxDispatchDescHeader*);

static const char* kSceneHlsl = R"HLSL(
cbuffer SceneCB : register(b0) {
    uint  W;
    uint  H;
    float curTime;
    float prevTime;
    float mvSign;
    uint  enableWeapon;
    uint  enableHud;
    uint  zeroMv;
};

RWTexture2D<float4> outHudless : register(u0);
RWTexture2D<float4> outBackbuf : register(u1);
RWTexture2D<float>  outDepth   : register(u2);
RWTexture2D<float2> outMV      : register(u3);

static const float CAM_NEAR = 0.1f;
static const float CAM_FAR  = 1000.0f;
static const float TAN_HALF_FOV = 0.577350269f;

void getCamera(float t, out float3 pos, out float3 fwd, out float3 right, out float3 up) {
    pos = float3(sin(t * 0.11f) * 2.4f, 1.35f + sin(t * 0.08f) * 0.18f, -1.5f + cos(t * 0.07f) * 0.45f);
    float yaw   = sin(t * 0.09f) * 0.22f;
    float pitch = -0.05f + cos(t * 0.06f) * 0.04f;
    float cy = cos(yaw), sy = sin(yaw);
    float cp = cos(pitch), sp = sin(pitch);
    fwd   = normalize(float3(sy * cp, sp, cy * cp));
    right = normalize(cross(float3(0.0f, 1.0f, 0.0f), fwd));
    up    = cross(fwd, right);
}

float3 projectToScreen(float3 worldP, float3 camPos, float3 fwd, float3 right, float3 up, float aspect) {
    float3 d = worldP - camPos;
    float z = dot(d, fwd);
    float x = dot(d, right);
    float y = dot(d, up);
    float invZ = 1.0f / max(z, 0.001f);
    float ndcX = (x * invZ) / (TAN_HALF_FOV * aspect);
    float ndcY = (y * invZ) / TAN_HALF_FOV;
    float u = ndcX * 0.5f + 0.5f;
    float v = 0.5f - ndcY * 0.5f;
    return float3(u * (float)W, v * (float)H, z);
}

float3 getSphereCenter(int id, float t) {
    if (id == 0) return float3(sin(t * 0.32f) * 2.6f, 1.25f + cos(t * 0.27f) * 0.55f, 4.4f + sin(t * 0.19f) * 0.9f);
    if (id == 1) return float3(-cos(t * 0.24f) * 3.8f, 1.85f + sin(t * 0.31f) * 0.65f, 7.8f + cos(t * 0.16f) * 1.4f);
    if (id == 2) return float3(sin(t * 0.18f + 1.4f) * 5.2f, 2.35f + cos(t * 0.22f) * 0.8f, 12.2f);
    return float3(cos(t * 0.37f) * 1.6f, 0.82f, 5.8f + sin(t * 0.29f) * 1.2f);
}

float getSphereRadius(int id) {
    if (id == 0) return 0.72f;
    if (id == 1) return 1.05f;
    if (id == 2) return 1.35f;
    return 0.55f;
}

float3 shadeHighFreqFloor(float3 p, float3 n, float3 rd) {
    float2 uv = p.xz;
    float c1 = fmod(abs(floor(uv.x * 2.0f) + floor(uv.y * 2.0f)), 2.0f);
    float c2 = fmod(abs(floor(uv.x * 8.0f) + floor(uv.y * 8.0f)), 2.0f);
    float2 g = abs(frac(uv * 4.0f) - 0.5f);
    float grid = step(0.45f, max(g.x, g.y));
    float3 base = lerp(float3(0.14f, 0.18f, 0.24f), float3(0.42f, 0.46f, 0.52f), c1 * 0.7f + c2 * 0.3f);
    base = lerp(base, float3(0.85f, 0.65f, 0.25f), grid * 0.65f);
    float3 lightDir = normalize(float3(0.55f, 0.78f, -0.30f));
    float diff = max(dot(n, lightDir), 0.15f);
    float3 h = normalize(lightDir - rd);
    float spec = pow(max(dot(n, h), 0.0f), 48.0f) * 0.85f;
    float fog = exp(-0.025f * length(p));
    return lerp(float3(0.10f, 0.15f, 0.24f), base * diff + spec, fog);
}

float3 shadeBackWall(float3 p, float3 rd) {
    float2 uv = p.xy;
    float stripe = 0.5f + 0.5f * sin(uv.x * 18.0f) * cos(uv.y * 14.0f);
    float checker = fmod(abs(floor(uv.x * 3.0f) + floor(uv.y * 3.0f)), 2.0f);
    float3 col = lerp(float3(0.16f, 0.20f, 0.28f), float3(0.50f, 0.34f, 0.22f), checker * 0.6f + stripe * 0.4f);
    float3 lightDir = normalize(float3(0.55f, 0.78f, -0.30f));
    float diff = max(dot(float3(0,0,-1), lightDir), 0.25f);
    return col * diff;
}

float3 shadeSphere(int id, float3 localP, float3 n, float3 rd) {
    float u = atan2(localP.z, localP.x) / 3.14159265f;
    float v = asin(clamp(localP.y, -1.0f, 1.0f)) / 1.5707963f;
    float bands = fmod(abs(floor(u * 10.0f) + floor(v * 10.0f)), 2.0f);
    float fine  = 0.5f + 0.5f * sin(u * 40.0f) * sin(v * 40.0f);
    float3 palette[4] = {
        float3(0.92f, 0.28f, 0.18f),
        float3(0.20f, 0.78f, 0.38f),
        float3(0.22f, 0.52f, 0.95f),
        float3(0.94f, 0.78f, 0.16f)
    };
    float3 base = lerp(palette[id] * 0.35f, palette[id], bands * 0.75f + fine * 0.25f);
    float3 lightDir = normalize(float3(0.55f, 0.78f, -0.30f));
    float diff = max(dot(n, lightDir), 0.12f);
    float3 h = normalize(lightDir - rd);
    float spec = pow(max(dot(n, h), 0.0f), 64.0f);
    return base * diff + float3(1.0f, 0.98f, 0.92f) * spec * 0.9f;
}

bool hitWeapon(float2 uv, out float3 col, out float zLinear) {
    col = float3(0,0,0);
    zLinear = 0.45f;
    bool inBody   = (uv.x > 0.64f && uv.x < 0.96f && uv.y > 0.68f && uv.y < 1.00f) &&
                    ((uv.y - 0.68f) > (0.80f - uv.x) * 0.85f);
    bool inBarrel = (uv.x > 0.56f && uv.x <= 0.74f && uv.y > 0.66f && uv.y < 0.75f);
    bool inSight  = (uv.x > 0.72f && uv.x < 0.80f && uv.y > 0.61f && uv.y < 0.68f);
    if (inBody || inBarrel || inSight) {
        float panel = fmod(abs(floor(uv.x * 64.0f) + floor(uv.y * 64.0f)), 2.0f);
        float metal = 0.14f + 0.08f * panel + 0.12f * smoothstep(0.60f, 0.95f, uv.x);
        col = float3(metal * 0.92f, metal * 0.96f, metal * 1.08f);
        if (inSight && uv.y < 0.635f) col = float3(0.15f, 0.85f, 0.45f);
        return true;
    }
    return false;
}

float3 applyHud(float2 uv, uint2 px, float3 bg) {
    float3 c = bg;
    int dx = abs((int)px.x - (int)(W / 2));
    int dy = abs((int)px.y - (int)(H / 2));
    if ((dx <= 1 && dy >= 5 && dy <= 18) || (dy <= 1 && dx >= 5 && dx <= 18)) {
        c = float3(0.98f, 0.98f, 0.98f);
    }
    if (uv.x >= 0.03f && uv.x <= 0.21f && uv.y >= 0.04f && uv.y <= 0.085f) {
        bool border = (uv.x < 0.032f || uv.x > 0.208f || uv.y < 0.043f || uv.y > 0.082f);
        if (border) c = float3(0.95f, 0.95f, 0.95f);
        else {
            float fill = (uv.x < 0.155f) ? 1.0f : 0.0f;
            float3 barCol = lerp(float3(0.12f, 0.12f, 0.15f), float3(0.18f, 0.88f, 0.42f), fill);
            c = lerp(c, barCol, 0.78f);
        }
    }
    if (uv.x >= 0.83f && uv.x <= 0.97f && uv.y >= 0.04f && uv.y <= 0.11f) {
        bool border = (uv.x < 0.832f || uv.x > 0.968f || uv.y < 0.043f || uv.y > 0.107f);
        if (border) c = float3(1.0f, 0.75f, 0.15f);
        else c = lerp(c, float3(0.05f, 0.06f, 0.09f), 0.72f);
    }
    return c;
}

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= W || tid.y >= H) return;
    float2 px = float2((float)tid.x + 0.5f, (float)tid.y + 0.5f);
    float2 uv = px / float2((float)W, (float)H);
    float aspect = (float)W / (float)H;

    float3 camPos, fwd, right, up;
    getCamera(curTime, camPos, fwd, right, up);
    float3 prevCamPos, prevFwd, prevRight, prevUp;
    getCamera(prevTime, prevCamPos, prevFwd, prevRight, prevUp);

    float ndcX = uv.x * 2.0f - 1.0f;
    float ndcY = 1.0f - uv.y * 2.0f;
    float3 rd = normalize(fwd + right * (ndcX * TAN_HALF_FOV * aspect) + up * (ndcY * TAN_HALF_FOV));

    float bestT = 1e9f;
    float3 bestCol = float3(0.08f, 0.13f, 0.22f);
    float3 hitWorldCur  = camPos + rd * 200.0f;
    float3 hitWorldPrev = hitWorldCur;

    if (rd.y < -1e-4f) {
        float t = -camPos.y / rd.y;
        if (t > 0.1f && t < bestT) {
            bestT = t;
            hitWorldCur  = camPos + rd * t;
            hitWorldPrev = hitWorldCur;
            bestCol = shadeHighFreqFloor(hitWorldCur, float3(0,1,0), rd);
        }
    }
    if (rd.z > 1e-4f) {
        float t = (22.0f - camPos.z) / rd.z;
        if (t > 0.1f && t < bestT) {
            bestT = t;
            hitWorldCur  = camPos + rd * t;
            hitWorldPrev = hitWorldCur;
            bestCol = shadeBackWall(hitWorldCur, rd);
        }
    }
    [unroll]
    for (int i = 0; i < 4; ++i) {
        float3 cCur  = getSphereCenter(i, curTime);
        float3 cPrev = getSphereCenter(i, prevTime);
        float  rad   = getSphereRadius(i);
        float3 oc = camPos - cCur;
        float b = dot(oc, rd);
        float c = dot(oc, oc) - rad * rad;
        float disc = b * b - c;
        if (disc > 0.0f) {
            float t = -b - sqrt(disc);
            if (t > 0.1f && t < bestT) {
                bestT = t;
                hitWorldCur = camPos + rd * t;
                float3 localOff = hitWorldCur - cCur;
                hitWorldPrev = cPrev + localOff;
                float3 n = normalize(localOff);
                bestCol = shadeSphere(i, localOff / rad, n, rd);
            }
        }
    }

    float zLin = dot(hitWorldCur - camPos, fwd);
    float2 mvPx = float2(0.0f, 0.0f);

    float3 wCol;
    float  wZ;
    if (enableWeapon != 0 && hitWeapon(uv, wCol, wZ)) {
        bestCol = wCol;
        zLin = wZ;
        mvPx = float2(0.0f, 0.0f);
    } else if (zeroMv == 0) {
        float3 prevScr = projectToScreen(hitWorldPrev, prevCamPos, prevFwd, prevRight, prevUp, aspect);
        mvPx = (prevScr.xy - px) * mvSign;
    }

    float zClamped = clamp(zLin, CAM_NEAR, CAM_FAR);
    float revZ = (CAM_NEAR * (CAM_FAR - zClamped)) / (zClamped * (CAM_FAR - CAM_NEAR));

    float3 srgbHudless = pow(saturate(bestCol), 1.0f / 2.2f);
    float3 srgbHud     = (enableHud != 0) ? applyHud(uv, tid.xy, srgbHudless) : srgbHudless;

    outHudless[tid.xy] = float4(srgbHudless, 1.0f);
    outBackbuf[tid.xy] = float4(srgbHud, 1.0f);
    outDepth[tid.xy]   = revZ;
    outMV[tid.xy]      = mvPx;
}
)HLSL";

struct SceneCB {
    uint32_t W, H;
    float curTime, prevTime;
    float mvSign;
    uint32_t enableWeapon, enableHud, zeroMv;
};

static int W = 2560, H = 1440;
static ID3D12Device* g_dev = nullptr;
static ffxContext g_fgCtx = nullptr;
static PFN_ffxDispatch g_pDispatch = nullptr;
static UINT64 g_gpuFreq = 1;
static int g_curFrameNum = 0;
static int g_warmupFrames = 14;
static int g_evalFrame = 24;
static int g_mult = 2;

static constexpr int NUM_TS_SLOTS = 4;
static ID3D12QueryHeap* g_tsHeap = nullptr;
static ID3D12Resource*  g_tsRb   = nullptr;
static std::vector<double> g_fgMsSamples;

static ID3D12Resource* g_outRb[3] = {};
static UINT g_outRowPitch = 0;
static bool g_captured = false;
static int  g_capturedCount = 0;

static ffxReturnCode_t fgCallback(FfxDispatchFG* params, void*) {
    ID3D12GraphicsCommandList* cl = (ID3D12GraphicsCommandList*)params->commandList;
    int slot = g_curFrameNum % NUM_TS_SLOTS;

    if (g_curFrameNum >= g_warmupFrames + NUM_TS_SLOTS) {
        uint64_t* ptr = nullptr;
        D3D12_RANGE rr = {(size_t)slot * 2 * sizeof(uint64_t), (size_t)(slot * 2 + 2) * sizeof(uint64_t)};
        if (SUCCEEDED(g_tsRb->Map(0, &rr, (void**)&ptr)) && ptr) {
            uint64_t t0 = ptr[slot * 2 + 0];
            uint64_t t1 = ptr[slot * 2 + 1];
            D3D12_RANGE wr = {0, 0}; g_tsRb->Unmap(0, &wr);
            if (t1 > t0) g_fgMsSamples.push_back((double)(t1 - t0) * 1000.0 / (double)g_gpuFreq);
        }
    }

    cl->EndQuery(g_tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, slot * 2 + 0);
    ffxReturnCode_t rc = g_pDispatch(&g_fgCtx, &params->header);
    cl->EndQuery(g_tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, slot * 2 + 1);
    cl->ResolveQueryData(g_tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, slot * 2, 2, g_tsRb, (UINT64)slot * 2 * sizeof(uint64_t));

    if (!g_captured && g_curFrameNum == g_evalFrame) {
        int nGen = (int)params->numGeneratedFrames;
        if (nGen > 3) nGen = 3;
        g_capturedCount = nGen;
        for (int k = 0; k < nGen; ++k) {
            ID3D12Resource* outTex = (ID3D12Resource*)params->outputs[k].resource;
            if (!outTex) continue;
            D3D12_RESOURCE_DESC od = outTex->GetDesc();
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp = {};
            UINT numRows = 0; UINT64 rowBytes = 0, totalBytes = 0;
            g_dev->GetCopyableFootprints(&od, 0, 1, 0, &fp, &numRows, &rowBytes, &totalBytes);
            g_outRowPitch = fp.Footprint.RowPitch;
            D3D12_HEAP_PROPERTIES rhp = {D3D12_HEAP_TYPE_READBACK};
            D3D12_RESOURCE_DESC rbd = {};
            rbd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            rbd.Width = totalBytes; rbd.Height = 1; rbd.DepthOrArraySize = 1; rbd.MipLevels = 1;
            rbd.SampleDesc.Count = 1; rbd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            if (SUCCEEDED(g_dev->CreateCommittedResource(&rhp, D3D12_HEAP_FLAG_NONE, &rbd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&g_outRb[k])))) {
                D3D12_TEXTURE_COPY_LOCATION dst = {}; dst.pResource = g_outRb[k]; dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; dst.PlacedFootprint = fp;
                D3D12_TEXTURE_COPY_LOCATION src = {}; src.pResource = outTex; src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; src.SubresourceIndex = 0;
                cl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
            }
        }
        g_captured = true;
    }
    return rc;
}

static FfxApiResource mkRes(ID3D12Resource* r, uint32_t fmt, uint32_t usage, uint32_t state) {
    FfxApiResource a = {};
    a.resource = r;
    a.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
    a.description.format = fmt;
    a.description.width = W; a.description.height = H;
    a.description.depth = 1; a.description.mipCount = 1;
    a.description.usage = usage; a.state = state;
    return a;
}

struct Metrics {
    double psnr = 0.0;
    double ssim = 0.0;
    double mae  = 0.0;
    int    maxDiff = 0;
    double weaponRoiPsnr = 0.0;
};

static Metrics computeMetrics(const uint8_t* a, const uint8_t* b, int w, int h) {
    double mse = 0.0, mae = 0.0;
    int maxD = 0;
    double roiMse = 0.0;
    uint64_t roiCnt = 0;

    int rx0 = (int)(w * 0.52), rx1 = (int)(w * 0.98);
    int ry0 = (int)(h * 0.57), ry1 = (int)(h * 0.99);

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            size_t idx = ((size_t)y * w + x) * 4;
            for (int c = 0; c < 3; ++c) {
                int d = abs((int)a[idx + c] - (int)b[idx + c]);
                mse += (double)d * (double)d;
                mae += (double)d;
                if (d > maxD) maxD = d;
                if (x >= rx0 && x < rx1 && y >= ry0 && y < ry1) {
                    roiMse += (double)d * (double)d;
                    roiCnt++;
                }
            }
        }
    }
    double N = (double)w * (double)h * 3.0;
    mse /= N;
    mae /= N;
    roiMse /= (double)std::max<uint64_t>(roiCnt, 1);

    const double C1 = (0.01 * 255.0) * (0.01 * 255.0);
    const double C2 = (0.03 * 255.0) * (0.03 * 255.0);
    double ssimSum = 0.0;
    int blocks = 0;
    for (int by = 0; by + 8 <= h; by += 8) {
        for (int bx = 0; bx + 8 <= w; bx += 8) {
            double ma = 0, mb = 0, va = 0, vb = 0, cov = 0;
            for (int dy = 0; dy < 8; ++dy) {
                for (int dx = 0; dx < 8; ++dx) {
                    size_t idx = ((size_t)(by + dy) * w + (bx + dx)) * 4;
                    double la = 0.299 * a[idx] + 0.587 * a[idx+1] + 0.114 * a[idx+2];
                    double lb = 0.299 * b[idx] + 0.587 * b[idx+1] + 0.114 * b[idx+2];
                    ma += la; mb += lb;
                }
            }
            ma /= 64.0; mb /= 64.0;
            for (int dy = 0; dy < 8; ++dy) {
                for (int dx = 0; dx < 8; ++dx) {
                    size_t idx = ((size_t)(by + dy) * w + (bx + dx)) * 4;
                    double la = 0.299 * a[idx] + 0.587 * a[idx+1] + 0.114 * a[idx+2] - ma;
                    double lb = 0.299 * b[idx] + 0.587 * b[idx+1] + 0.114 * b[idx+2] - mb;
                    va += la * la; vb += lb * lb; cov += la * lb;
                }
            }
            va /= 63.0; vb /= 63.0; cov /= 63.0;
            ssimSum += ((2.0 * ma * mb + C1) * (2.0 * cov + C2)) / ((ma * ma + mb * mb + C1) * (va + vb + C2));
            blocks++;
        }
    }

    Metrics m;
    m.psnr = (mse > 1e-12) ? 10.0 * log10((255.0 * 255.0) / mse) : 99.99;
    m.weaponRoiPsnr = (roiMse > 1e-12) ? 10.0 * log10((255.0 * 255.0) / roiMse) : 99.99;
    m.ssim = (blocks > 0) ? ssimSum / (double)blocks : 1.0;
    m.mae  = mae;
    m.maxDiff = maxD;
    return m;
}

static void saveBmp(const char* path, const uint8_t* rgba, int w, int h) {
    FILE* f = fopen(path, "wb");
    if (!f) return;
    int rowStride = (w * 3 + 3) & ~3;
    uint32_t imgSize = (uint32_t)rowStride * h;
    uint32_t fileSize = 54 + imgSize;
    uint8_t hdr[54] = {0};
    hdr[0] = 'B'; hdr[1] = 'M';
    memcpy(hdr + 2, &fileSize, 4);
    uint32_t off = 54; memcpy(hdr + 10, &off, 4);
    uint32_t biSize = 40; memcpy(hdr + 14, &biSize, 4);
    memcpy(hdr + 18, &w, 4);
    int32_t negH = -h; memcpy(hdr + 22, &negH, 4);
    uint16_t planes = 1, bpp = 24;
    memcpy(hdr + 26, &planes, 2); memcpy(hdr + 28, &bpp, 2);
    memcpy(hdr + 34, &imgSize, 4);
    fwrite(hdr, 1, 54, f);
    std::vector<uint8_t> row(rowStride, 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            size_t s = ((size_t)y * w + x) * 4;
            row[x*3 + 0] = rgba[s + 2];
            row[x*3 + 1] = rgba[s + 1];
            row[x*3 + 2] = rgba[s + 0];
        }
        fwrite(row.data(), 1, rowStride, f);
    }
    fclose(f);
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    std::string dllPath = "amd_fidelityfx_framegeneration_dx12.dll";
    std::string dumpPrefix;
    int forceRdna2 = 1;
    int int8Mode = 0;
    int hudless = 1;
    int depthAware = 0;
    int enableWeapon = 1;
    int enableHud = 1;
    int zeroMv = 0;
    float mvSign = 1.0f;
    int measureFrames = 20;
    double minPsnr = 0.0;
    double minSsim = 0.0;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--dll") == 0 && i + 1 < argc) dllPath = argv[++i];
        else if (strcmp(argv[i], "--force-rdna2") == 0 && i + 1 < argc) forceRdna2 = atoi(argv[++i]);
        else if (strcmp(argv[i], "--int8") == 0 && i + 1 < argc) int8Mode = atoi(argv[++i]);
        else if (strcmp(argv[i], "--mult") == 0 && i + 1 < argc) g_mult = atoi(argv[++i]);
        else if (strcmp(argv[i], "--hudless") == 0 && i + 1 < argc) hudless = atoi(argv[++i]);
        else if (strcmp(argv[i], "--depth-aware") == 0 && i + 1 < argc) depthAware = atoi(argv[++i]);
        else if (strcmp(argv[i], "--weapon") == 0 && i + 1 < argc) enableWeapon = atoi(argv[++i]);
        else if (strcmp(argv[i], "--hud") == 0 && i + 1 < argc) enableHud = atoi(argv[++i]);
        else if (strcmp(argv[i], "--zero-mv") == 0 && i + 1 < argc) zeroMv = atoi(argv[++i]);
        else if (strcmp(argv[i], "--mv-sign") == 0 && i + 1 < argc) mvSign = (float)atof(argv[++i]);
        else if (strcmp(argv[i], "--w") == 0 && i + 1 < argc) W = atoi(argv[++i]);
        else if (strcmp(argv[i], "--h") == 0 && i + 1 < argc) H = atoi(argv[++i]);
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) measureFrames = atoi(argv[++i]);
        else if (strcmp(argv[i], "--min-psnr") == 0 && i + 1 < argc) minPsnr = atof(argv[++i]);
        else if (strcmp(argv[i], "--min-ssim") == 0 && i + 1 < argc) minSsim = atof(argv[++i]);
        else if (strcmp(argv[i], "--dump-prefix") == 0 && i + 1 < argc) dumpPrefix = argv[++i];
    }

    char buf[32];
    if (forceRdna2) {
        SetEnvironmentVariableA("MLFG_FORCE_RDNA2", "1");
        snprintf(buf, sizeof(buf), "%d", int8Mode); SetEnvironmentVariableA("MLFG_RDNA2_INT8", buf);
    } else {
        SetEnvironmentVariableA("MLFG_FORCE_RDNA2", nullptr);
        SetEnvironmentVariableA("MLFG_RDNA2_INT8", nullptr);
    }
    snprintf(buf, sizeof(buf), "%d", g_mult);     SetEnvironmentVariableA("MLFG_MULTIPLIER", buf);
    snprintf(buf, sizeof(buf), "%d", depthAware); SetEnvironmentVariableA("MLFG_DEPTH_AWARE", buf);
    SetEnvironmentVariableA("MLFG_DFG_AUTO", "0");
    SetEnvironmentVariableA("MLFG_DFG_ADAPTIVE", "0");
    SetEnvironmentVariableA("MLFG_GPU_TIMESTAMPS", "0");
    SetEnvironmentVariableA("MLFG_TELEMETRY", "0");
    SetEnvironmentVariableA("MLFG_DISABLE_LOG", "1");
    SetEnvironmentVariableA("MLFG_FG_GUARD", "0");
    SetEnvironmentVariableA("MLFG_ANTI_GHOST", "0");
    SetEnvironmentVariableA("MLFG_NEURAL_SCALE", "0");

    WNDCLASSA wc = {}; wc.lpfnWndProc = DefWindowProcA; wc.hInstance = GetModuleHandleA(nullptr); wc.lpszClassName = "BenchProc3DWnd";
    RegisterClassA(&wc);
    HWND hwnd = CreateWindowExA(0, "BenchProc3DWnd", "BenchProc3D", WS_OVERLAPPEDWINDOW, 40, 40, 640, 360, nullptr, nullptr, wc.hInstance, nullptr);
    SetWindowPos(hwnd, HWND_BOTTOM, 40, 40, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);

    IDXGIFactory4* fac = nullptr; CreateDXGIFactory1(IID_PPV_ARGS(&fac));
    IDXGIAdapter1* ad = nullptr;
    for (UINT i = 0; fac->EnumAdapters1(i, &ad) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 d; ad->GetDesc1(&d);
        if (d.VendorId == 0x1002) break;
        ad->Release(); ad = nullptr;
    }
    D3D12CreateDevice(ad, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&g_dev));
    D3D12_COMMAND_QUEUE_DESC qd = {}; qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ID3D12CommandQueue* cq = nullptr; g_dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&cq));
    cq->GetTimestampFrequency(&g_gpuFreq);

    ID3DBlob *csBlob = nullptr, *errBlob = nullptr;
    HRESULT hrC = D3DCompile(kSceneHlsl, strlen(kSceneHlsl), "scene3d.hlsl", nullptr, nullptr, "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &csBlob, &errBlob);
    if (FAILED(hrC)) {
        fprintf(stderr, "FATAL: HLSL compile failed: %s\n", errBlob ? (const char*)errBlob->GetBufferPointer() : "unknown");
        return 1;
    }

    D3D12_DESCRIPTOR_RANGE uavRange = {};
    uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    uavRange.NumDescriptors = 4; uavRange.BaseShaderRegister = 0;
    D3D12_ROOT_PARAMETER rps[2] = {};
    rps[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    rps[0].Constants = {0, 0, sizeof(SceneCB) / 4};
    rps[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    rps[1].DescriptorTable = {1, &uavRange};
    D3D12_ROOT_SIGNATURE_DESC rsd = {2, rps, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ID3DBlob *rsBlob = nullptr;
    D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &rsBlob, &errBlob);
    ID3D12RootSignature* sceneRS = nullptr;
    g_dev->CreateRootSignature(0, rsBlob->GetBufferPointer(), rsBlob->GetBufferSize(), IID_PPV_ARGS(&sceneRS));

    D3D12_COMPUTE_PIPELINE_STATE_DESC psod = {};
    psod.pRootSignature = sceneRS;
    psod.CS = {csBlob->GetBufferPointer(), csBlob->GetBufferSize()};
    ID3D12PipelineState* scenePSO = nullptr;
    g_dev->CreateComputePipelineState(&psod, IID_PPV_ARGS(&scenePSO));

    D3D12_QUERY_HEAP_DESC qhd = {}; qhd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP; qhd.Count = NUM_TS_SLOTS * 2;
    g_dev->CreateQueryHeap(&qhd, IID_PPV_ARGS(&g_tsHeap));
    D3D12_HEAP_PROPERTIES rhp = {D3D12_HEAP_TYPE_READBACK};
    D3D12_RESOURCE_DESC tsRbd = {}; tsRbd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    tsRbd.Width = NUM_TS_SLOTS * 2 * sizeof(uint64_t); tsRbd.Height = 1; tsRbd.DepthOrArraySize = 1;
    tsRbd.MipLevels = 1; tsRbd.SampleDesc.Count = 1; tsRbd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    g_dev->CreateCommittedResource(&rhp, D3D12_HEAP_FLAG_NONE, &tsRbd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&g_tsRb));

    HMODULE hDll = LoadLibraryA(dllPath.c_str());
    if (!hDll) { fprintf(stderr, "FATAL: LoadLibrary(%s) failed err=%lu\n", dllPath.c_str(), GetLastError()); return 1; }
    auto pCreate  = (PFN_ffxCreateContext) GetProcAddress(hDll, "ffxCreateContext");
    auto pDestroy = (PFN_ffxDestroyContext)GetProcAddress(hDll, "ffxDestroyContext");
    auto pConfig  = (PFN_ffxConfigure)     GetProcAddress(hDll, "ffxConfigure");
    g_pDispatch   = (PFN_ffxDispatch)      GetProcAddress(hDll, "ffxDispatch");

    DXGI_SWAP_CHAIN_DESC1 scd = {};
    scd.Width = W; scd.Height = H; scd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.SampleDesc.Count = 1; scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 3; scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;

    IDXGISwapChain4* ffxSC = nullptr;
    FfxCreateSCForHwnd scCreate = {}; scCreate.header.type = 0x00030006ULL;
    scCreate.swapchain = &ffxSC; scCreate.hwnd = hwnd; scCreate.desc = &scd;
    scCreate.dxgiFactory = fac; scCreate.gameQueue = cq;
    ffxContext scCtx = nullptr;
    if (pCreate(&scCtx, &scCreate.header, nullptr) != 0 || !ffxSC) { fprintf(stderr, "FATAL: SC create failed\n"); return 1; }

    ffxCreateBackendDX12Desc be = {}; be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12; be.device = g_dev;
    FfxCreateFG fgDesc = {};
    fgDesc.header.type = 0x00020001ULL; fgDesc.header.pNext = &be.header;
    fgDesc.flags = (1u << 2) | (1u << 3);
    fgDesc.displaySize = {(uint32_t)W, (uint32_t)H}; fgDesc.maxRenderSize = {(uint32_t)W, (uint32_t)H};
    fgDesc.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    if (pCreate(&g_fgCtx, &fgDesc.header, nullptr) != 0 || !g_fgCtx) { fprintf(stderr, "FATAL: FG create failed\n"); return 1; }

    auto mkTex = [&](DXGI_FORMAT fmt, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES st) {
        D3D12_HEAP_PROPERTIES hp = {D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC rd = {}; rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = W; rd.Height = H; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
        rd.Format = fmt; rd.SampleDesc.Count = 1; rd.Flags = flags;
        ID3D12Resource* r = nullptr;
        g_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, st, nullptr, IID_PPV_ARGS(&r));
        return r;
    };
    ID3D12Resource* texHudless = mkTex(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12Resource* texColor   = mkTex(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12Resource* texDepth   = mkTex(DXGI_FORMAT_R32_FLOAT,      D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12Resource* texMV      = mkTex(DXGI_FORMAT_R16G16_FLOAT,   D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    ID3D12DescriptorHeap* uavHeap = nullptr;
    D3D12_DESCRIPTOR_HEAP_DESC uhd = {}; uhd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    uhd.NumDescriptors = 4; uhd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    g_dev->CreateDescriptorHeap(&uhd, IID_PPV_ARGS(&uavHeap));
    UINT uavInc = g_dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto mkUav = [&](int idx, ID3D12Resource* r, DXGI_FORMAT fmt) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC d = {};
        d.Format = fmt; d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        D3D12_CPU_DESCRIPTOR_HANDLE h = uavHeap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += (SIZE_T)idx * uavInc;
        g_dev->CreateUnorderedAccessView(r, nullptr, &d, h);
    };
    mkUav(0, texHudless, DXGI_FORMAT_R8G8B8A8_UNORM);
    mkUav(1, texColor,   DXGI_FORMAT_R8G8B8A8_UNORM);
    mkUav(2, texDepth,   DXGI_FORMAT_R32_FLOAT);
    mkUav(3, texMV,      DXGI_FORMAT_R16G16_FLOAT);

    ID3D12CommandAllocator* ca = nullptr; g_dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&ca));
    ID3D12GraphicsCommandList* cl = nullptr; g_dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, ca, nullptr, IID_PPV_ARGS(&cl));
    cl->Close();
    ID3D12Fence* fen = nullptr; g_dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fen));
    HANDLE ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    UINT64 fv = 0;

    auto waitGpu = [&]() {
        cq->Signal(fen, ++fv); fen->SetEventOnCompletion(fv, ev); WaitForSingleObject(ev, 10000);
    };

    const int totalFrames = g_warmupFrames + measureFrames + NUM_TS_SLOTS + 4;
    const float dt = 0.20f;

    for (int f = 1; f <= totalFrames; ++f) {
        g_curFrameNum = f;
        MSG msg; while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }

        FfxConfigureFG cfg = {};
        cfg.header.type = 0x00020002ULL;
        cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)fgCallback;
        cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        if (hudless) {
            cfg.HUDLessColor = mkRes(texHudless, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        }
        cfg.generationRect = {0, 0, W, H};
        cfg.frameID = (uint64_t)f;
        pConfig(&g_fgCtx, &cfg.header);

        ca->Reset(); cl->Reset(ca, nullptr);

        if (f > 1) {
            D3D12_RESOURCE_BARRIER bToUav[4] = {};
            bToUav[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bToUav[0].Transition = {texHudless, 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
            bToUav[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bToUav[1].Transition = {texColor,   0, D3D12_RESOURCE_STATE_COPY_SOURCE,              D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
            bToUav[2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bToUav[2].Transition = {texDepth,   0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
            bToUav[3].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bToUav[3].Transition = {texMV,      0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
            cl->ResourceBarrier(4, bToUav);
        }

        SceneCB cb = {(uint32_t)W, (uint32_t)H, (float)f * dt, (float)(f - 1) * dt, mvSign, (uint32_t)enableWeapon, (uint32_t)enableHud, (uint32_t)zeroMv};
        cl->SetPipelineState(scenePSO);
        cl->SetComputeRootSignature(sceneRS);
        cl->SetDescriptorHeaps(1, &uavHeap);
        cl->SetComputeRoot32BitConstants(0, sizeof(SceneCB)/4, &cb, 0);
        cl->SetComputeRootDescriptorTable(1, uavHeap->GetGPUDescriptorHandleForHeapStart());
        cl->Dispatch((W + 7) / 8, (H + 7) / 8, 1);

        ID3D12Resource* curBB = nullptr;
        ffxSC->GetBuffer(ffxSC->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&curBB));
        D3D12_RESOURCE_BARRIER bCopy[5] = {};
        bCopy[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bCopy[0].Transition = {texHudless, 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
        bCopy[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bCopy[1].Transition = {texColor,   0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE};
        bCopy[2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bCopy[2].Transition = {texDepth,   0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
        bCopy[3].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bCopy[3].Transition = {texMV,      0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
        bCopy[4].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bCopy[4].Transition = {curBB,      0, D3D12_RESOURCE_STATE_PRESENT,          D3D12_RESOURCE_STATE_COPY_DEST};
        cl->ResourceBarrier(5, bCopy);
        cl->CopyResource(curBB, texColor);
        D3D12_RESOURCE_BARRIER bPres = {};
        bPres.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bPres.Transition = {curBB, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT};
        cl->ResourceBarrier(1, &bPres);
        curBB->Release();

        FfxDispatchPrepV2 prep = {};
        prep.header.type = 0x0002000CULL;
        prep.frameID = (uint64_t)f;
        prep.commandList = cl;
        prep.renderSize = {(uint32_t)W, (uint32_t)H};
        prep.motionVectorScale = {1.0f, 1.0f};
        prep.frameTimeDelta = 16.666f;
        prep.reset = (f == 1);
        prep.cameraNear = 0.1f; prep.cameraFar = 1000.0f;
        prep.cameraFovAngleVertical = 1.04719755f; prep.viewSpaceToMetersFactor = 1.0f;
        prep.depth = mkRes(texDepth, FFX_API_SURFACE_FORMAT_R32_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.motionVectors = mkRes(texMV, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.cameraUp[1] = 1.0f; prep.cameraRight[0] = 1.0f; prep.cameraForward[2] = 1.0f;
        g_pDispatch(&g_fgCtx, &prep.header);

        cl->Close();
        ID3D12CommandList* lists[] = {cl}; cq->ExecuteCommandLists(1, lists);
        waitGpu();

        HRESULT hrP = ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING);
        if (FAILED(hrP) || FAILED(g_dev->GetDeviceRemovedReason())) {
            fprintf(stderr, "FAIL at frame %d hr=0x%08lX devRem=0x%08lX\n", f, hrP, g_dev->GetDeviceRemovedReason());
            return 1;
        }
    }
    waitGpu();

    int nGen = g_capturedCount;
    D3D12_RESOURCE_DESC td = texColor->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT gtFp = {};
    UINT gtRows = 0; UINT64 gtRowBytes = 0, gtTotalBytes = 0;
    g_dev->GetCopyableFootprints(&td, 0, 1, 0, &gtFp, &gtRows, &gtRowBytes, &gtTotalBytes);
    ID3D12Resource* gtRb = nullptr;
    D3D12_RESOURCE_DESC gtRbd = {}; gtRbd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    gtRbd.Width = gtTotalBytes; gtRbd.Height = 1; gtRbd.DepthOrArraySize = 1; gtRbd.MipLevels = 1;
    gtRbd.SampleDesc.Count = 1; gtRbd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    g_dev->CreateCommittedResource(&rhp, D3D12_HEAP_FLAG_NONE, &gtRbd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&gtRb));

    std::sort(g_fgMsSamples.begin(), g_fgMsSamples.end());
    double medMs = g_fgMsSamples.empty() ? 0.0 : g_fgMsSamples[g_fgMsSamples.size() / 2];
    double avgMs = 0.0; for (double v : g_fgMsSamples) avgMs += v;
    if (!g_fgMsSamples.empty()) avgMs /= (double)g_fgMsSamples.size();

    printf("==================================================================================\n");
    printf("PROC3D %dx%d | ForceRDNA2=%d | Int8=%d | MFG=%dx | HUDLess=%d | DepthAware=%d | Weapon=%d\n",
        W, H, forceRdna2, int8Mode, g_mult, hudless, depthAware, enableWeapon);
    printf("GPU FG Time: median=%.4f ms | mean=%.4f ms (N=%zu)\n", medMs, avgMs, g_fgMsSamples.size());

    bool gateOk = (nGen > 0);
    std::vector<uint8_t> genImg((size_t)W * H * 4), gtImg((size_t)W * H * 4);
    for (int k = 0; k < nGen; ++k) {
        if (!g_outRb[k]) { gateOk = false; continue; }
        float alpha = (nGen == 1 && g_mult > 2) ? (1.0f / (float)g_mult) : ((float)(k + 1) / (float)(nGen + 1));
        float tGt = ((float)(g_evalFrame - 1) + alpha) * dt;

        ca->Reset(); cl->Reset(ca, nullptr);
        D3D12_RESOURCE_BARRIER b1[2] = {};
        b1[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b1[0].Transition = {texHudless, 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
        b1[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b1[1].Transition = {texColor,   0, D3D12_RESOURCE_STATE_COPY_SOURCE,              D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
        cl->ResourceBarrier(2, b1);

        SceneCB cb = {(uint32_t)W, (uint32_t)H, tGt, tGt - dt, mvSign, (uint32_t)enableWeapon, (uint32_t)enableHud, 1u};
        cl->SetPipelineState(scenePSO);
        cl->SetComputeRootSignature(sceneRS);
        cl->SetDescriptorHeaps(1, &uavHeap);
        cl->SetComputeRoot32BitConstants(0, sizeof(SceneCB)/4, &cb, 0);
        cl->SetComputeRootDescriptorTable(1, uavHeap->GetGPUDescriptorHandleForHeapStart());
        cl->Dispatch((W + 7) / 8, (H + 7) / 8, 1);

        D3D12_RESOURCE_BARRIER b2[2] = {};
        b2[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b2[0].Transition = {texHudless, 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
        b2[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b2[1].Transition = {texColor,   0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE};
        cl->ResourceBarrier(2, b2);

        D3D12_TEXTURE_COPY_LOCATION dst = {}; dst.pResource = gtRb; dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; dst.PlacedFootprint = gtFp;
        D3D12_TEXTURE_COPY_LOCATION src = {}; src.pResource = texColor; src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; src.SubresourceIndex = 0;
        cl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        cl->Close();
        ID3D12CommandList* lists[] = {cl}; cq->ExecuteCommandLists(1, lists);
        waitGpu();

        uint8_t* pGen = nullptr; D3D12_RANGE rr1 = {0, (size_t)g_outRowPitch * H};
        g_outRb[k]->Map(0, &rr1, (void**)&pGen);
        for (int y = 0; y < H; ++y) memcpy(genImg.data() + (size_t)y * W * 4, pGen + (size_t)y * g_outRowPitch, (size_t)W * 4);
        D3D12_RANGE wr0 = {0, 0}; g_outRb[k]->Unmap(0, &wr0);

        uint8_t* pGt = nullptr; D3D12_RANGE rr2 = {0, (size_t)gtFp.Footprint.RowPitch * H};
        gtRb->Map(0, &rr2, (void**)&pGt);
        for (int y = 0; y < H; ++y) memcpy(gtImg.data() + (size_t)y * W * 4, pGt + (size_t)y * gtFp.Footprint.RowPitch, (size_t)W * 4);
        gtRb->Unmap(0, &wr0);

        Metrics m = computeMetrics(genImg.data(), gtImg.data(), W, H);
        printf("  SubFrame[%d] (t=%.2f) vs Analytic GT: PSNR=%.2f dB | SSIM=%.4f | MAE=%.2f | MaxDiff=%d | WeaponROI_PSNR=%.2f dB\n",
            k, alpha, m.psnr, m.ssim, m.mae, m.maxDiff, m.weaponRoiPsnr);
        if (m.psnr < minPsnr || m.ssim < minSsim) gateOk = false;

        if (!dumpPrefix.empty()) {
            char p1[512], p2[512];
            snprintf(p1, sizeof(p1), "%s_gen_%d.rgba", dumpPrefix.c_str(), k);
            FILE* f1 = fopen(p1, "wb"); if (f1) { fwrite(genImg.data(), 1, genImg.size(), f1); fclose(f1); }
            if (k == 0) {
                snprintf(p2, sizeof(p2), "%s_gen0.bmp", dumpPrefix.c_str()); saveBmp(p2, genImg.data(), W, H);
                snprintf(p2, sizeof(p2), "%s_gt0.bmp",  dumpPrefix.c_str()); saveBmp(p2, gtImg.data(), W, H);
            }
        }
    }

    HRESULT devRem = g_dev->GetDeviceRemovedReason();
    printf("devRem=0x%08lX\n", (unsigned long)devRem);
    if (devRem != S_OK) gateOk = false;
    printf("%s\n", gateOk ? "BENCH_PROC3D_PASSED" : "BENCH_PROC3D_FAILED");
    printf("==================================================================================\n");

    pDestroy(&g_fgCtx, nullptr);
    pDestroy(&scCtx, nullptr);
    return gateOk ? 0 : 1;
}
