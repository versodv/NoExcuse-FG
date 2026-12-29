// Real-Game G-Buffer Trace Replay & Ground-Truth Benchmark for NoExcuse-FG
// Replays captured real-game traces (Depth, Motion Vectors, PresentColor, HUDLessColor,
// Camera & FFX metadata) through amd_fidelityfx_framegeneration_dx12.dll without needing
// the original 100+ GB game installed.
//
// Modes:
//   --mode full : Replay consecutive frames 0..N-1 (exact native MVs, 2x..6x MFG, GPU ms,
//                 optional --dump-ref / --compare-ref for RDNA3 vs RDNA2 or shader A/B PSNR/SSIM).
//   --mode gt   : Skip-1 Ground-Truth evaluation (feed 0,2,4,... with 2-step composed MVs,
//                 score generated t=0.5 frames directly against real unseen frames 1,3,5,...).
#define NOMINMAX
#include <windows.h>
#include <wincodec.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>
#include <algorithm>
#include <fstream>
#include <sstream>

#include "ffx_api.h"
#include "ffx_api_types.h"
#include "ffx_api_dx12.h"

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

static float f16ToF32(uint16_t h) {
    uint32_t sign = ((uint32_t)h & 0x8000u) << 16;
    uint32_t exp  = (h >> 10) & 0x1Fu;
    uint32_t mant = h & 0x03FFu;
    uint32_t out = 0;
    if (exp == 0) {
        if (mant == 0) out = sign;
        else {
            exp = 127 - 14;
            while ((mant & 0x0400u) == 0) { mant <<= 1; exp--; }
            mant &= 0x03FFu;
            out = sign | (exp << 23) | (mant << 13);
        }
    } else if (exp == 31) {
        out = sign | 0x7F800000u | (mant << 13);
    } else {
        out = sign | ((exp + (127 - 15)) << 23) | (mant << 13);
    }
    float f = 0.0f;
    memcpy(&f, &out, 4);
    return f;
}

static uint16_t f32ToF16(float f) {
    uint32_t x; memcpy(&x, &f, 4);
    uint32_t sign = (x >> 16) & 0x8000u;
    int exp = (int)((x >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = x & 0x007FFFFFu;
    if (exp <= 0) return (uint16_t)sign;
    if (exp >= 31) return (uint16_t)(sign | 0x7BFFu);
    return (uint16_t)(sign | ((uint32_t)exp << 10) | (mant >> 13));
}

static bool loadCompressedFile(const std::string& path, std::vector<uint8_t>& out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 8) { fclose(f); return false; }
    uint32_t magic = 0, rawSz = 0;
    fread(&magic, 4, 1, f);
    fread(&rawSz, 4, 1, f);
    std::vector<uint8_t> payload((size_t)(sz - 8));
    if (!payload.empty()) fread(payload.data(), 1, payload.size(), f);
    fclose(f);

    if (magic == 0x30574152u) { // 'RAW0'
        out = std::move(payload);
        return out.size() == rawSz;
    }
    if (magic == 0x315A4C4Eu) { // 'NLZ1'
        typedef LONG (NTAPI *PFN_RtlDecompressBuffer)(USHORT, PUCHAR, ULONG, PUCHAR, ULONG, PULONG);
        static PFN_RtlDecompressBuffer pDecomp = nullptr;
        if (!pDecomp) {
            HMODULE hNt = GetModuleHandleA("ntdll.dll");
            if (hNt) pDecomp = (PFN_RtlDecompressBuffer)GetProcAddress(hNt, "RtlDecompressBuffer");
        }
        if (!pDecomp) return false;
        out.resize(rawSz);
        ULONG finalSz = 0;
        LONG st = pDecomp(0x0002, out.data(), rawSz, payload.data(), (ULONG)payload.size(), &finalSz);
        return st == 0 && finalSz == rawSz;
    }
    return false;
}

static void convertToRgba8(const std::vector<uint8_t>& src, DXGI_FORMAT fmt, int w, int h, std::vector<uint8_t>& out) {
    out.resize((size_t)w * h * 4);
    const size_t n = (size_t)w * h;
    if (fmt == DXGI_FORMAT_R8G8B8A8_UNORM || fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) {
        memcpy(out.data(), src.data(), std::min(out.size(), src.size()));
    } else if (fmt == DXGI_FORMAT_B8G8R8A8_UNORM || fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) {
        for (size_t i = 0; i < n; ++i) {
            out[i*4+0] = src[i*4+2]; out[i*4+1] = src[i*4+1]; out[i*4+2] = src[i*4+0]; out[i*4+3] = 255;
        }
    } else if (fmt == DXGI_FORMAT_R10G10B10A2_UNORM) {
        const uint32_t* p = (const uint32_t*)src.data();
        for (size_t i = 0; i < n; ++i) {
            uint32_t v = p[i];
            out[i*4+0] = (uint8_t)(((v >>  0) & 0x3FFu) * 255u / 1023u);
            out[i*4+1] = (uint8_t)(((v >> 10) & 0x3FFu) * 255u / 1023u);
            out[i*4+2] = (uint8_t)(((v >> 20) & 0x3FFu) * 255u / 1023u);
            out[i*4+3] = 255;
        }
    } else if (fmt == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        const uint16_t* p = (const uint16_t*)src.data();
        for (size_t i = 0; i < n; ++i) {
            for (int c = 0; c < 3; ++c) {
                float v = std::clamp(f16ToF32(p[i*4+c]), 0.0f, 1.0f);
                out[i*4+c] = (uint8_t)lroundf(powf(v, 1.0f / 2.2f) * 255.0f);
            }
            out[i*4+3] = 255;
        }
    } else {
        std::fill(out.begin(), out.end(), 0);
    }
}

static bool savePngRgba8(IWICImagingFactory* wic, const std::string& path, int w, int h, const uint8_t* rgba) {
    if (!wic || !rgba) return false;
    std::wstring wpath(path.begin(), path.end());
    IWICStream* st = nullptr;
    if (FAILED(wic->CreateStream(&st))) return false;
    if (FAILED(st->InitializeFromFilename(wpath.c_str(), GENERIC_WRITE))) { st->Release(); return false; }
    IWICBitmapEncoder* enc = nullptr;
    wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc);
    enc->Initialize(st, WICBitmapEncoderNoCache);
    IWICBitmapFrameEncode* frm = nullptr;
    enc->CreateNewFrame(&frm, nullptr);
    frm->Initialize(nullptr);
    frm->SetSize((UINT)w, (UINT)h);
    WICPixelFormatGUID pf = GUID_WICPixelFormat32bppRGBA;
    frm->SetPixelFormat(&pf);
    frm->WritePixels((UINT)h, (UINT)(w * 4), (UINT)((size_t)w * h * 4), (BYTE*)rgba);
    frm->Commit(); enc->Commit();
    frm->Release(); enc->Release(); st->Release();
    return true;
}

struct Metrics { double psnr = 0, ssim = 0, mae = 0; int maxDiff = 0; };

static Metrics computeMetrics(const uint8_t* a, const uint8_t* b, int w, int h) {
    double mse = 0.0, mae = 0.0;
    int maxD = 0;
    for (size_t i = 0; i < (size_t)w * h; ++i) {
        for (int c = 0; c < 3; ++c) {
            int d = abs((int)a[i * 4 + c] - (int)b[i * 4 + c]);
            mse += (double)d * (double)d;
            mae += (double)d;
            if (d > maxD) maxD = d;
        }
    }
    double N = (double)w * (double)h * 3.0;
    mse /= N; mae /= N;

    const double C1 = (0.01 * 255.0) * (0.01 * 255.0);
    const double C2 = (0.03 * 255.0) * (0.03 * 255.0);
    double ssimSum = 0.0; int blocks = 0;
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
    m.ssim = (blocks > 0) ? ssimSum / (double)blocks : 1.0;
    m.mae  = mae; m.maxDiff = maxD;
    return m;
}

static void compose2StepMV(
    int rw, int rh, DXGI_FORMAT mvFmt, float scaleX, float scaleY,
    const std::vector<uint8_t>& mvCur, const std::vector<uint8_t>& mvPrev,
    std::vector<uint8_t>& outMv)
{
    auto readMv = [&](const std::vector<uint8_t>& buf, int x, int y, float& ox, float& oy) {
        size_t idx = (size_t)y * rw + x;
        if (mvFmt == DXGI_FORMAT_R16G16_FLOAT) {
            const uint16_t* p = (const uint16_t*)buf.data();
            ox = f16ToF32(p[idx * 2 + 0]);
            oy = f16ToF32(p[idx * 2 + 1]);
        } else if (mvFmt == DXGI_FORMAT_R32G32_FLOAT) {
            const float* p = (const float*)buf.data();
            ox = p[idx * 2 + 0];
            oy = p[idx * 2 + 1];
        } else {
            ox = oy = 0.0f;
        }
    };
    outMv.resize(mvCur.size());
    const float sx = (fabsf(scaleX) > 1e-6f) ? scaleX : 1.0f;
    const float sy = (fabsf(scaleY) > 1e-6f) ? scaleY : 1.0f;
    for (int y = 0; y < rh; ++y) {
        for (int x = 0; x < rw; ++x) {
            float vx1 = 0, vy1 = 0;
            readMv(mvCur, x, y, vx1, vy1);
            // FFX motion vector in pixels = mv * scale (points from cur -> prev)
            int px = std::clamp((int)lroundf((float)x + vx1 * sx), 0, rw - 1);
            int py = std::clamp((int)lroundf((float)y + vy1 * sy), 0, rh - 1);
            float vx2 = 0, vy2 = 0;
            readMv(mvPrev, px, py, vx2, vy2);
            float tx = vx1 + vx2;
            float ty = vy1 + vy2;
            size_t idx = (size_t)y * rw + x;
            if (mvFmt == DXGI_FORMAT_R16G16_FLOAT) {
                uint16_t* p = (uint16_t*)outMv.data();
                p[idx * 2 + 0] = f32ToF16(tx);
                p[idx * 2 + 1] = f32ToF16(ty);
            } else if (mvFmt == DXGI_FORMAT_R32G32_FLOAT) {
                float* p = (float*)outMv.data();
                p[idx * 2 + 0] = tx;
                p[idx * 2 + 1] = ty;
            }
        }
    }
}

static uint32_t dxgiToFfxFmt(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:      return FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return FFX_API_SURFACE_FORMAT_R8G8B8A8_SRGB;
        case DXGI_FORMAT_B8G8R8A8_UNORM:      return FFX_API_SURFACE_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_R10G10B10A2_UNORM:   return FFX_API_SURFACE_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_R16G16B16A16_FLOAT:  return FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT;
        case DXGI_FORMAT_R16G16_FLOAT:        return FFX_API_SURFACE_FORMAT_R16G16_FLOAT;
        case DXGI_FORMAT_R32G32_FLOAT:        return FFX_API_SURFACE_FORMAT_R32G32_FLOAT;
        case DXGI_FORMAT_R32_FLOAT:           return FFX_API_SURFACE_FORMAT_R32_FLOAT;
        default:                              return FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    }
}

struct TraceHeader {
    std::string game;
    int dispW = 0, dispH = 0, renderW = 0, renderH = 0;
    uint32_t fgFlags = 0, backBufferFfxFmt = 10;
    uint32_t presentDxgiFmt = 28, hudlessDxgiFmt = 28, mvDxgiFmt = 34;
    int hasHudless = 0, frameCount = 0;
};

static bool loadTraceHeader(const std::string& dir, TraceHeader& h) {
    std::ifstream ifs(dir + "\\trace.meta");
    if (!ifs.is_open()) return false;
    std::string line;
    while (std::getline(ifs, line)) {
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq);
        std::string v = line.substr(eq + 1);
        while (!v.empty() && (v.back() == '\r' || v.back() == '\n')) v.pop_back();
        if (k == "game") h.game = v;
        else if (k == "dispW") h.dispW = atoi(v.c_str());
        else if (k == "dispH") h.dispH = atoi(v.c_str());
        else if (k == "renderW") h.renderW = atoi(v.c_str());
        else if (k == "renderH") h.renderH = atoi(v.c_str());
        else if (k == "fgFlags") h.fgFlags = (uint32_t)strtoul(v.c_str(), nullptr, 10);
        else if (k == "backBufferFfxFmt") h.backBufferFfxFmt = (uint32_t)strtoul(v.c_str(), nullptr, 10);
        else if (k == "presentDxgiFmt") h.presentDxgiFmt = (uint32_t)strtoul(v.c_str(), nullptr, 10);
        else if (k == "hudlessDxgiFmt") h.hudlessDxgiFmt = (uint32_t)strtoul(v.c_str(), nullptr, 10);
        else if (k == "mvDxgiFmt") h.mvDxgiFmt = (uint32_t)strtoul(v.c_str(), nullptr, 10);
        else if (k == "hasHudless") h.hasHudless = atoi(v.c_str());
        else if (k == "frameCount") h.frameCount = atoi(v.c_str());
    }
    return h.dispW > 0 && h.dispH > 0 && h.renderW > 0 && h.renderH > 0 && h.frameCount >= 4;
}

static ID3D12Device* g_dev = nullptr;
static ffxContext g_fgCtx = nullptr;
static PFN_ffxDispatch g_pDispatch = nullptr;
static UINT64 g_gpuFreq = 1;
static ID3D12QueryHeap* g_tsHeap = nullptr;
static ID3D12Resource*  g_tsRb   = nullptr;
static ID3D12Resource*  g_outRb  = nullptr;
static UINT g_outRowPitch = 0;
static bool g_hasCaptured = false;

static ffxReturnCode_t fgCallback(FfxDispatchFG* params, void*) {
    ID3D12GraphicsCommandList* cl = (ID3D12GraphicsCommandList*)params->commandList;
    cl->EndQuery(g_tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, 0);
    ffxReturnCode_t rc = g_pDispatch(&g_fgCtx, &params->header);
    cl->EndQuery(g_tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, 1);
    cl->ResolveQueryData(g_tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, g_tsRb, 0);

    if (params->outputs[0].resource && g_outRb) {
        ID3D12Resource* outTex = (ID3D12Resource*)params->outputs[0].resource;
        D3D12_RESOURCE_DESC od = outTex->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp = {};
        UINT numRows = 0; UINT64 rowBytes = 0, totalBytes = 0;
        g_dev->GetCopyableFootprints(&od, 0, 1, 0, &fp, &numRows, &rowBytes, &totalBytes);
        g_outRowPitch = fp.Footprint.RowPitch;
        D3D12_TEXTURE_COPY_LOCATION dst = {}; dst.pResource = g_outRb; dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; dst.PlacedFootprint = fp;
        D3D12_TEXTURE_COPY_LOCATION src = {}; src.pResource = outTex; src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; src.SubresourceIndex = 0;
        cl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        g_hasCaptured = true;
    }
    return rc;
}

static FfxApiResource mkRes(ID3D12Resource* r, uint32_t fmt, int w, int h, uint32_t usage, uint32_t state) {
    FfxApiResource a = {};
    a.resource = r;
    a.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
    a.description.format = fmt;
    a.description.width = (uint32_t)w; a.description.height = (uint32_t)h;
    a.description.depth = 1; a.description.mipCount = 1;
    a.description.usage = usage; a.state = state;
    return a;
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    char localApp[MAX_PATH] = {};
    GetEnvironmentVariableA("LOCALAPPDATA", localApp, MAX_PATH);

    std::string traceArg;
    std::string mode = "full"; // "full" or "gt"
    std::string dllPath = "amd_fidelityfx_framegeneration_dx12.dll";
    std::string dumpRefDir, cmpRefDir, savePngDir;
    int mult = 2;
    int forceRdna2 = 0;
    int int8Mode = 0;
    int depthAware = 1;
    int fgGuard = 0;
    int antiGhost = 0;
    int neuralScale = 0;
    double minPsnr = 0.0, minSsim = 0.0;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--trace") == 0 && i + 1 < argc) traceArg = argv[++i];
        else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) mode = argv[++i];
        else if (strcmp(argv[i], "--dll") == 0 && i + 1 < argc) dllPath = argv[++i];
        else if (strcmp(argv[i], "--mult") == 0 && i + 1 < argc) mult = atoi(argv[++i]);
        else if (strcmp(argv[i], "--force-rdna2") == 0 && i + 1 < argc) forceRdna2 = atoi(argv[++i]);
        else if (strcmp(argv[i], "--int8") == 0 && i + 1 < argc) int8Mode = atoi(argv[++i]);
        else if (strcmp(argv[i], "--depth-aware") == 0 && i + 1 < argc) depthAware = atoi(argv[++i]);
        else if (strcmp(argv[i], "--fg-guard") == 0 && i + 1 < argc) fgGuard = atoi(argv[++i]);
        else if (strcmp(argv[i], "--anti-ghost") == 0 && i + 1 < argc) antiGhost = atoi(argv[++i]);
        else if (strcmp(argv[i], "--neural-scale") == 0 && i + 1 < argc) neuralScale = atoi(argv[++i]);
        else if (strcmp(argv[i], "--dump-ref") == 0 && i + 1 < argc) dumpRefDir = argv[++i];
        else if (strcmp(argv[i], "--compare-ref") == 0 && i + 1 < argc) cmpRefDir = argv[++i];
        else if (strcmp(argv[i], "--save-png") == 0 && i + 1 < argc) savePngDir = argv[++i];
        else if (strcmp(argv[i], "--min-psnr") == 0 && i + 1 < argc) minPsnr = atof(argv[++i]);
        else if (strcmp(argv[i], "--min-ssim") == 0 && i + 1 < argc) minSsim = atof(argv[++i]);
    }
    if (traceArg.empty()) {
        fprintf(stderr, "Usage: bench_trace.exe --trace <name_or_path> [--mode full|gt] [--mult 2..6] [--force-rdna2 0|1] [--int8 0..3] [--depth-aware 0|1] [--save-png <dir>]\n");
        return 1;
    }

    std::string traceDir = traceArg;
    if (GetFileAttributesA((traceDir + "\\trace.meta").c_str()) == INVALID_FILE_ATTRIBUTES) {
        traceDir = std::string(localApp) + "\\RDNA3-MLFG\\bench_datasets\\traces\\" + traceArg;
    }
    TraceHeader hdr;
    if (!loadTraceHeader(traceDir, hdr)) {
        fprintf(stderr, "FATAL: cannot load trace.meta from '%s'\n", traceDir.c_str());
        return 1;
    }
    const bool isGt = (mode == "gt");
    if (isGt) mult = 2;

    if (!dumpRefDir.empty()) CreateDirectoryA(dumpRefDir.c_str(), nullptr);
    if (!savePngDir.empty()) CreateDirectoryA(savePngDir.c_str(), nullptr);

    // Load all trace frames into RAM
    std::vector<TraceFrameMeta> metas(hdr.frameCount);
    std::vector<std::vector<uint8_t>> vDepth(hdr.frameCount), vMv(hdr.frameCount), vPres(hdr.frameCount), vHud(hdr.frameCount);
    for (int f = 0; f < hdr.frameCount; ++f) {
        char fn[64];
        snprintf(fn, sizeof(fn), "\\frame_%04d.meta", f);
        FILE* mf = fopen((traceDir + fn).c_str(), "rb");
        if (!mf || fread(&metas[f], sizeof(TraceFrameMeta), 1, mf) != 1) {
            fprintf(stderr, "FATAL: missing %s%s\n", traceDir.c_str(), fn); if (mf) fclose(mf); return 1;
        }
        fclose(mf);
        snprintf(fn, sizeof(fn), "\\frame_%04d_depth.bin", f);
        if (!loadCompressedFile(traceDir + fn, vDepth[f])) { fprintf(stderr, "FATAL: load %s\n", fn); return 1; }
        snprintf(fn, sizeof(fn), "\\frame_%04d_mv.bin", f);
        if (!loadCompressedFile(traceDir + fn, vMv[f])) { fprintf(stderr, "FATAL: load %s\n", fn); return 1; }
        snprintf(fn, sizeof(fn), "\\frame_%04d_present.bin", f);
        if (!loadCompressedFile(traceDir + fn, vPres[f])) { fprintf(stderr, "FATAL: load %s\n", fn); return 1; }
        if (hdr.hasHudless && metas[f].hasHudless) {
            snprintf(fn, sizeof(fn), "\\frame_%04d_hudless.bin", f);
            loadCompressedFile(traceDir + fn, vHud[f]);
        }
    }

    char buf[32];
    if (forceRdna2) {
        SetEnvironmentVariableA("MLFG_FORCE_RDNA2", "1");
        snprintf(buf, sizeof(buf), "%d", int8Mode); SetEnvironmentVariableA("MLFG_RDNA2_INT8", buf);
    } else {
        SetEnvironmentVariableA("MLFG_FORCE_RDNA2", "0");
        SetEnvironmentVariableA("MLFG_RDNA2_INT8", nullptr);
    }
    snprintf(buf, sizeof(buf), "%d", mult); SetEnvironmentVariableA("MLFG_MULTIPLIER", buf);
    snprintf(buf, sizeof(buf), "%d", depthAware); SetEnvironmentVariableA("MLFG_DEPTH_AWARE", buf);
    snprintf(buf, sizeof(buf), "%d", fgGuard); SetEnvironmentVariableA("MLFG_FG_GUARD", buf);
    snprintf(buf, sizeof(buf), "%d", antiGhost); SetEnvironmentVariableA("MLFG_ANTI_GHOST", buf);
    snprintf(buf, sizeof(buf), "%d", neuralScale); SetEnvironmentVariableA("MLFG_NEURAL_SCALE", buf);
    SetEnvironmentVariableA("MLFG_DFG_AUTO", "0");
    SetEnvironmentVariableA("MLFG_DFG_ADAPTIVE", "0");
    SetEnvironmentVariableA("MLFG_GPU_TIMESTAMPS", "0");
    SetEnvironmentVariableA("MLFG_TELEMETRY", "0");
    SetEnvironmentVariableA("MLFG_DISABLE_LOG", "1");
    SetEnvironmentVariableA("MLFG_TRACE_CAPTURE", "0");

    WNDCLASSA wc = {}; wc.lpfnWndProc = DefWindowProcA; wc.hInstance = GetModuleHandleA(nullptr); wc.lpszClassName = "BenchTraceWnd";
    RegisterClassA(&wc);
    HWND hwnd = CreateWindowExA(0, "BenchTraceWnd", "BenchTrace", WS_OVERLAPPEDWINDOW, 40, 40, 640, 360, nullptr, nullptr, wc.hInstance, nullptr);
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

    D3D12_QUERY_HEAP_DESC qhd = {}; qhd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP; qhd.Count = 2;
    g_dev->CreateQueryHeap(&qhd, IID_PPV_ARGS(&g_tsHeap));
    D3D12_HEAP_PROPERTIES rhp = {D3D12_HEAP_TYPE_READBACK};
    D3D12_RESOURCE_DESC tsRbd = {}; tsRbd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    tsRbd.Width = 16; tsRbd.Height = 1; tsRbd.DepthOrArraySize = 1; tsRbd.MipLevels = 1; tsRbd.SampleDesc.Count = 1; tsRbd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    g_dev->CreateCommittedResource(&rhp, D3D12_HEAP_FLAG_NONE, &tsRbd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&g_tsRb));

    HMODULE hDll = LoadLibraryA(dllPath.c_str());
    if (!hDll) { fprintf(stderr, "FATAL: LoadLibrary(%s) failed err=%lu\n", dllPath.c_str(), GetLastError()); return 1; }
    auto pCreate  = (PFN_ffxCreateContext) GetProcAddress(hDll, "ffxCreateContext");
    auto pDestroy = (PFN_ffxDestroyContext)GetProcAddress(hDll, "ffxDestroyContext");
    auto pConfig  = (PFN_ffxConfigure)     GetProcAddress(hDll, "ffxConfigure");
    g_pDispatch   = (PFN_ffxDispatch)      GetProcAddress(hDll, "ffxDispatch");

    const DXGI_FORMAT scFmt = (DXGI_FORMAT)hdr.presentDxgiFmt;
    const DXGI_FORMAT hlFmt = hdr.hasHudless ? (DXGI_FORMAT)hdr.hudlessDxgiFmt : scFmt;
    const DXGI_FORMAT mvFmt = (DXGI_FORMAT)hdr.mvDxgiFmt;
    const int DW = hdr.dispW, DH = hdr.dispH, RW = hdr.renderW, RH = hdr.renderH;

    DXGI_SWAP_CHAIN_DESC1 scd = {};
    scd.Width = DW; scd.Height = DH; scd.Format = scFmt;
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
    fgDesc.flags = hdr.fgFlags;
    fgDesc.displaySize = {(uint32_t)DW, (uint32_t)DH};
    fgDesc.maxRenderSize = {(uint32_t)RW, (uint32_t)RH};
    fgDesc.backBufferFormat = hdr.backBufferFfxFmt;
    if (pCreate(&g_fgCtx, &fgDesc.header, nullptr) != 0 || !g_fgCtx) { fprintf(stderr, "FATAL: FG create failed\n"); return 1; }

    auto mkTex = [&](int w, int h, DXGI_FORMAT fmt, D3D12_RESOURCE_STATES st) {
        D3D12_HEAP_PROPERTIES hp = {D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC rd = {}; rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = w; rd.Height = h; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
        rd.Format = fmt; rd.SampleDesc.Count = 1;
        ID3D12Resource* r = nullptr;
        g_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, st, nullptr, IID_PPV_ARGS(&r));
        return r;
    };
    ID3D12Resource* texPresent = mkTex(DW, DH, scFmt, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    ID3D12Resource* texHudless = hdr.hasHudless ? mkTex(DW, DH, hlFmt, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) : nullptr;
    ID3D12Resource* texDepth   = mkTex(RW, RH, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    ID3D12Resource* texMV      = mkTex(RW, RH, mvFmt, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    auto mkBuf = [&](D3D12_HEAP_TYPE ht, UINT64 sz, D3D12_RESOURCE_STATES st) {
        D3D12_HEAP_PROPERTIES hp = {ht};
        D3D12_RESOURCE_DESC rd = {}; rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = sz; rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
        rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ID3D12Resource* r = nullptr;
        g_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, st, nullptr, IID_PPV_ARGS(&r));
        return r;
    };
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fpPres = {}, fpHud = {}, fpDepth = {}, fpMv = {};
    UINT nr = 0; UINT64 rb = 0, szPres = 0, szHud = 0, szDepth = 0, szMv = 0;
    auto d1 = texPresent->GetDesc(); g_dev->GetCopyableFootprints(&d1, 0, 1, 0, &fpPres,  &nr, &rb, &szPres);
    if (texHudless) { auto d1h = texHudless->GetDesc(); g_dev->GetCopyableFootprints(&d1h, 0, 1, 0, &fpHud, &nr, &rb, &szHud); }
    auto d2 = texDepth->GetDesc();   g_dev->GetCopyableFootprints(&d2, 0, 1, 0, &fpDepth, &nr, &rb, &szDepth);
    auto d3 = texMV->GetDesc();      g_dev->GetCopyableFootprints(&d3, 0, 1, 0, &fpMv,    &nr, &rb, &szMv);

    ID3D12Resource* upPres  = mkBuf(D3D12_HEAP_TYPE_UPLOAD, szPres,  D3D12_RESOURCE_STATE_GENERIC_READ);
    ID3D12Resource* upHud   = texHudless ? mkBuf(D3D12_HEAP_TYPE_UPLOAD, szHud, D3D12_RESOURCE_STATE_GENERIC_READ) : nullptr;
    ID3D12Resource* upDepth = mkBuf(D3D12_HEAP_TYPE_UPLOAD, szDepth, D3D12_RESOURCE_STATE_GENERIC_READ);
    ID3D12Resource* upMv    = mkBuf(D3D12_HEAP_TYPE_UPLOAD, szMv,    D3D12_RESOURCE_STATE_GENERIC_READ);
    g_outRb                 = mkBuf(D3D12_HEAP_TYPE_READBACK, szPres, D3D12_RESOURCE_STATE_COPY_DEST);

    ID3D12CommandAllocator* ca = nullptr; g_dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&ca));
    ID3D12GraphicsCommandList* cl = nullptr; g_dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, ca, nullptr, IID_PPV_ARGS(&cl));
    cl->Close();
    ID3D12Fence* fen = nullptr; g_dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fen));
    HANDLE ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    UINT64 fv = 0;
    auto waitGpu = [&]() { cq->Signal(fen, ++fv); fen->SetEventOnCompletion(fv, ev); WaitForSingleObject(ev, 10000); };

    IWICImagingFactory* wic = nullptr;
    if (!savePngDir.empty()) CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));

    std::vector<double> psnrs, ssims, maes, gpuMs;
    int worstMaxDiff = 0;
    const uint32_t presBpp = metas[0].presentBpp;
    const uint32_t hudBpp  = metas[0].hudlessBpp;
    const uint32_t mvBpp   = metas[0].mvBpp;
    std::vector<uint8_t> genRaw((size_t)DW * DH * presBpp), genRgba, gtRgba, mv2Step;

    const int step = isGt ? 2 : 1;
    int stepIdx = 0;
    for (int f = 0; f < hdr.frameCount; f += step) {
        stepIdx++;
        MSG msg; while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
        const TraceFrameMeta& m = metas[f];

        uint8_t* pU = nullptr;
        upPres->Map(0, nullptr, (void**)&pU);
        for (int y = 0; y < DH; ++y) memcpy(pU + (size_t)y * fpPres.Footprint.RowPitch, vPres[f].data() + (size_t)y * DW * presBpp, (size_t)DW * presBpp);
        upPres->Unmap(0, nullptr);

        if (upHud && !vHud[f].empty()) {
            upHud->Map(0, nullptr, (void**)&pU);
            for (int y = 0; y < DH; ++y) memcpy(pU + (size_t)y * fpHud.Footprint.RowPitch, vHud[f].data() + (size_t)y * DW * hudBpp, (size_t)DW * hudBpp);
            upHud->Unmap(0, nullptr);
        }

        upDepth->Map(0, nullptr, (void**)&pU);
        for (int y = 0; y < RH; ++y) memcpy(pU + (size_t)y * fpDepth.Footprint.RowPitch, vDepth[f].data() + (size_t)y * RW * 4, (size_t)RW * 4);
        upDepth->Unmap(0, nullptr);

        const std::vector<uint8_t>* useMv = &vMv[f];
        if (isGt && f >= 2) {
            compose2StepMV(RW, RH, mvFmt, m.mvScaleX, m.mvScaleY, vMv[f], vMv[f - 1], mv2Step);
            useMv = &mv2Step;
        }
        upMv->Map(0, nullptr, (void**)&pU);
        for (int y = 0; y < RH; ++y) memcpy(pU + (size_t)y * fpMv.Footprint.RowPitch, useMv->data() + (size_t)y * RW * mvBpp, (size_t)RW * mvBpp);
        upMv->Unmap(0, nullptr);

        FfxConfigureFG cfg = {};
        cfg.header.type = 0x00020002ULL;
        cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)fgCallback;
        cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        if (texHudless && !vHud[f].empty()) {
            cfg.HUDLessColor = mkRes(texHudless, dxgiToFfxFmt(hlFmt), DW, DH, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        }
        cfg.generationRect = {0, 0, DW, DH};
        cfg.frameID = (uint64_t)stepIdx;
        pConfig(&g_fgCtx, &cfg.header);

        ca->Reset(); cl->Reset(ca, nullptr);
        ID3D12Resource* curBB = nullptr;
        ffxSC->GetBuffer(ffxSC->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&curBB));

        D3D12_RESOURCE_BARRIER bIn[5] = {};
        UINT nIn = 0;
        bIn[nIn].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bIn[nIn++].Transition = {curBB, 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST};
        bIn[nIn].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bIn[nIn++].Transition = {texDepth, 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST};
        bIn[nIn].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bIn[nIn++].Transition = {texMV, 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST};
        if (texHudless && !vHud[f].empty()) {
            bIn[nIn].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bIn[nIn++].Transition = {texHudless, 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST};
        }
        cl->ResourceBarrier(nIn, bIn);

        auto copyUp = [&](ID3D12Resource* dstTex, ID3D12Resource* srcBuf, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& fp) {
            D3D12_TEXTURE_COPY_LOCATION d = {}; d.pResource = dstTex; d.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            D3D12_TEXTURE_COPY_LOCATION s = {}; s.pResource = srcBuf; s.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; s.PlacedFootprint = fp;
            cl->CopyTextureRegion(&d, 0, 0, 0, &s, nullptr);
        };
        copyUp(curBB, upPres, fpPres);
        if (texHudless && !vHud[f].empty()) copyUp(texHudless, upHud, fpHud);
        copyUp(texDepth, upDepth, fpDepth);
        copyUp(texMV, upMv, fpMv);

        D3D12_RESOURCE_BARRIER bOut[5] = {};
        UINT nOut = 0;
        bOut[nOut].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bOut[nOut++].Transition = {curBB, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT};
        bOut[nOut].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bOut[nOut++].Transition = {texDepth, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
        bOut[nOut].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bOut[nOut++].Transition = {texMV, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
        if (texHudless && !vHud[f].empty()) {
            bOut[nOut].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bOut[nOut++].Transition = {texHudless, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
        }
        cl->ResourceBarrier(nOut, bOut);
        curBB->Release();

        FfxDispatchPrepV2 prep = {};
        prep.header.type = 0x0002000CULL;
        prep.frameID = (uint64_t)stepIdx;
        prep.flags = m.prepFlags;
        prep.commandList = cl;
        prep.renderSize = {(uint32_t)RW, (uint32_t)RH};
        prep.jitterOffset = {m.jitterX, m.jitterY};
        prep.motionVectorScale = {m.mvScaleX, m.mvScaleY};
        prep.frameTimeDelta = isGt ? (m.frameTimeDelta * 2.0f) : m.frameTimeDelta;
        prep.reset = (stepIdx == 1) || (m.reset != 0);
        prep.cameraNear = m.cameraNear;
        prep.cameraFar  = m.cameraFar;
        prep.cameraFovAngleVertical = m.cameraFov;
        prep.viewSpaceToMetersFactor = m.viewSpaceToMeters;
        prep.depth = mkRes(texDepth, FFX_API_SURFACE_FORMAT_R32_FLOAT, RW, RH, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.motionVectors = mkRes(texMV, dxgiToFfxFmt(mvFmt), RW, RH, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        memcpy(prep.cameraPosition, m.camPos, 12);
        memcpy(prep.cameraUp, m.camUp, 12);
        memcpy(prep.cameraRight, m.camRight, 12);
        memcpy(prep.cameraForward, m.camFwd, 12);
        g_pDispatch(&g_fgCtx, &prep.header);

        cl->Close();
        ID3D12CommandList* lists[] = {cl}; cq->ExecuteCommandLists(1, lists);
        waitGpu();

        g_hasCaptured = false;
        HRESULT hrP = ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING);
        if (FAILED(hrP)) { fprintf(stderr, "FAIL Present hr=0x%08lX\n", hrP); return 1; }
        waitGpu();

        const int warmupSteps = 4;
        if (g_hasCaptured && stepIdx >= warmupSteps) {
            uint64_t* ts = nullptr;
            D3D12_RANGE rrT = {0, 16};
            if (SUCCEEDED(g_tsRb->Map(0, &rrT, (void**)&ts)) && ts) {
                if (ts[1] > ts[0]) gpuMs.push_back((double)(ts[1] - ts[0]) * 1000.0 / (double)g_gpuFreq);
                D3D12_RANGE wr0 = {0, 0}; g_tsRb->Unmap(0, &wr0);
            }
            uint8_t* pGen = nullptr;
            g_outRb->Map(0, nullptr, (void**)&pGen);
            for (int y = 0; y < DH; ++y) memcpy(genRaw.data() + (size_t)y * DW * presBpp, pGen + (size_t)y * g_outRowPitch, (size_t)DW * presBpp);
            D3D12_RANGE wr0 = {0, 0}; g_outRb->Unmap(0, &wr0);

            convertToRgba8(genRaw, scFmt, DW, DH, genRgba);

            if (!dumpRefDir.empty()) {
                char fn[64]; snprintf(fn, sizeof(fn), "\\ref_%04d.rgba", f);
                FILE* rf = fopen((dumpRefDir + fn).c_str(), "wb");
                if (rf) { fwrite(genRgba.data(), 1, genRgba.size(), rf); fclose(rf); }
            }
            if (!cmpRefDir.empty()) {
                char fn[64]; snprintf(fn, sizeof(fn), "\\ref_%04d.rgba", f);
                FILE* rf = fopen((cmpRefDir + fn).c_str(), "rb");
                if (rf) {
                    gtRgba.resize(genRgba.size());
                    if (fread(gtRgba.data(), 1, gtRgba.size(), rf) == gtRgba.size()) {
                        Metrics mt = computeMetrics(genRgba.data(), gtRgba.data(), DW, DH);
                        psnrs.push_back(mt.psnr); ssims.push_back(mt.ssim); maes.push_back(mt.mae);
                        if (mt.maxDiff > worstMaxDiff) worstMaxDiff = mt.maxDiff;
                    }
                    fclose(rf);
                }
            } else if (isGt && f >= 2) {
                const int gtIdx = f - 1;
                const auto& gtSrc = (hdr.hasHudless && !vHud[gtIdx].empty()) ? vHud[gtIdx] : vPres[gtIdx];
                const DXGI_FORMAT gtFmt = (hdr.hasHudless && !vHud[gtIdx].empty()) ? hlFmt : scFmt;
                convertToRgba8(gtSrc, gtFmt, DW, DH, gtRgba);
                Metrics mt = computeMetrics(genRgba.data(), gtRgba.data(), DW, DH);
                psnrs.push_back(mt.psnr); ssims.push_back(mt.ssim); maes.push_back(mt.mae);
                if (mt.maxDiff > worstMaxDiff) worstMaxDiff = mt.maxDiff;
            }

            if (wic && (stepIdx == warmupSteps || stepIdx == warmupSteps + 3)) {
                char fn[64];
                snprintf(fn, sizeof(fn), "\\gen_f%04d.png", f);
                savePngRgba8(wic, savePngDir + fn, DW, DH, genRgba.data());
                std::vector<uint8_t> realRgba;
                convertToRgba8(vPres[f], scFmt, DW, DH, realRgba);
                snprintf(fn, sizeof(fn), "\\real_f%04d.png", f);
                savePngRgba8(wic, savePngDir + fn, DW, DH, realRgba.data());
            }
        }
    }

    auto mean = [](const std::vector<double>& v) {
        double s = 0; for (double x : v) s += x;
        return v.empty() ? 0.0 : s / (double)v.size();
    };
    double avgPsnr = mean(psnrs), avgSsim = mean(ssims), avgMae = mean(maes), avgMs = mean(gpuMs);
    HRESULT devRem = g_dev->GetDeviceRemovedReason();
    bool hasMetrics = !psnrs.empty();
    bool gateOk = (!gpuMs.empty() && devRem == S_OK && (!hasMetrics || (avgPsnr >= minPsnr && avgSsim >= minSsim)));

    if (hasMetrics) {
        printf("TRACE %s [%s %dx] (%dx%d<-%dx%d HUDLess=%d) | RDNA2=%d Int8=%d Depth=%d | N=%zu | AvgPSNR=%.2f dB | AvgSSIM=%.4f | AvgMAE=%.2f | MaxDiff=%d | GPU=%.3f ms\n",
            hdr.game.c_str(), mode.c_str(), mult, DW, DH, RW, RH, hdr.hasHudless,
            forceRdna2, int8Mode, depthAware, psnrs.size(), avgPsnr, avgSsim, avgMae, worstMaxDiff, avgMs);
    } else {
        printf("TRACE %s [%s %dx] (%dx%d<-%dx%d HUDLess=%d) | RDNA2=%d Int8=%d Depth=%d | N=%zu | GPU=%.3f ms\n",
            hdr.game.c_str(), mode.c_str(), mult, DW, DH, RW, RH, hdr.hasHudless,
            forceRdna2, int8Mode, depthAware, gpuMs.size(), avgMs);
    }
    printf("devRem=0x%08lX\n", (unsigned long)devRem);
    printf("%s\n", gateOk ? "BENCH_TRACE_PASSED" : "BENCH_TRACE_FAILED");

    if (wic) wic->Release();
    pDestroy(&g_fgCtx, nullptr);
    pDestroy(&scCtx, nullptr);
    CoUninitialize();
    return gateOk ? 0 : 1;
}
