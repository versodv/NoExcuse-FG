// MPI Sintel Offline G-Buffer Replay & Ground-Truth Quality Gate for NoExcuse-FG
// Feeds odd Sintel frames (1, 3, 5, ..., 25) with real Depth (.dpt -> Reverse-Z) and
// 2-step Optical Flow (.flo -> backward MV) into NoExcuse-FG, and scores generated
// intermediate frames directly against real unseen even Sintel frames (6, 8, ..., 24).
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

static uint16_t f32ToF16(float f) {
    uint32_t x; memcpy(&x, &f, 4);
    uint32_t sign = (x >> 16) & 0x8000u;
    int exp = (int)((x >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = x & 0x007FFFFFu;
    if (exp <= 0) return (uint16_t)sign;
    if (exp >= 31) return (uint16_t)(sign | 0x7BFFu);
    return (uint16_t)(sign | ((uint32_t)exp << 10) | (mant >> 13));
}

static bool loadPngRgba8(IWICImagingFactory* wic, const std::string& path, int& outW, int& outH, std::vector<uint8_t>& outRgba) {
    std::wstring wpath(path.begin(), path.end());
    IWICBitmapDecoder* dec = nullptr;
    if (FAILED(wic->CreateDecoderFromFilename(wpath.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec))) return false;
    IWICBitmapFrameDecode* frm = nullptr;
    dec->GetFrame(0, &frm);
    UINT w = 0, h = 0; frm->GetSize(&w, &h);
    IWICFormatConverter* conv = nullptr;
    wic->CreateFormatConverter(&conv);
    conv->Initialize(frm, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
    outW = (int)w; outH = (int)h;
    outRgba.resize((size_t)w * h * 4);
    conv->CopyPixels(nullptr, w * 4, (UINT)outRgba.size(), outRgba.data());
    conv->Release(); frm->Release(); dec->Release();
    return true;
}

static bool loadFlo(const std::string& path, int& outW, int& outH, std::vector<float>& outUV) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    float magic = 0.0f; int32_t w = 0, h = 0;
    if (fread(&magic, 4, 1, f) != 1 || fread(&w, 4, 1, f) != 1 || fread(&h, 4, 1, f) != 1) { fclose(f); return false; }
    if (fabsf(magic - 202021.25f) > 1.0f || w <= 0 || h <= 0) { fclose(f); return false; }
    outW = w; outH = h;
    outUV.resize((size_t)w * h * 2);
    size_t rd = fread(outUV.data(), sizeof(float), outUV.size(), f);
    fclose(f);
    return rd == outUV.size();
}

static bool loadDpt(const std::string& path, int& outW, int& outH, std::vector<float>& outZ) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    float magic = 0.0f; int32_t w = 0, h = 0;
    if (fread(&magic, 4, 1, f) != 1 || fread(&w, 4, 1, f) != 1 || fread(&h, 4, 1, f) != 1) { fclose(f); return false; }
    if (fabsf(magic - 202021.25f) > 1.0f || w <= 0 || h <= 0) { fclose(f); return false; }
    outW = w; outH = h;
    outZ.resize((size_t)w * h);
    size_t rd = fread(outZ.data(), sizeof(float), outZ.size(), f);
    fclose(f);
    return rd == outZ.size();
}

static void build2StepBackwardMV(
    int w, int h,
    const std::vector<float>& floA,
    const std::vector<float>& floB,
    const std::vector<float>& zCur,
    float mvSign,
    std::vector<uint16_t>& outMvF16)
{
    std::vector<float> mvX((size_t)w * h, 0.0f), mvY((size_t)w * h, 0.0f), bestZ((size_t)w * h, 1e9f);
    std::vector<uint8_t> hit((size_t)w * h, 0);

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            size_t idx = (size_t)y * w + x;
            float u1 = floA[idx * 2 + 0];
            float v1 = floA[idx * 2 + 1];
            int mx = std::clamp((int)lroundf((float)x + u1), 0, w - 1);
            int my = std::clamp((int)lroundf((float)y + v1), 0, h - 1);
            size_t midx = (size_t)my * w + mx;
            float u2 = floB[midx * 2 + 0];
            float v2 = floB[midx * 2 + 1];
            float totU = u1 + u2;
            float totV = v1 + v2;
            int dx = (int)lroundf((float)x + totU);
            int dy = (int)lroundf((float)y + totV);
            if (dx >= 0 && dx < w && dy >= 0 && dy < h) {
                size_t didx = (size_t)dy * w + dx;
                float z = zCur[didx];
                if (!hit[didx] || z < bestZ[didx]) {
                    hit[didx] = 1;
                    bestZ[didx] = z;
                    mvX[didx] = -totU * mvSign;
                    mvY[didx] = -totV * mvSign;
                }
            }
        }
    }
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            size_t idx = (size_t)y * w + x;
            if (!hit[idx]) {
                float sx = 0, sy = 0; int cnt = 0;
                for (int ky = -2; ky <= 2; ++ky) {
                    int ny = y + ky; if (ny < 0 || ny >= h) continue;
                    for (int kx = -2; kx <= 2; ++kx) {
                        int nx = x + kx; if (nx < 0 || nx >= w) continue;
                        size_t nidx = (size_t)ny * w + nx;
                        if (hit[nidx]) { sx += mvX[nidx]; sy += mvY[nidx]; cnt++; }
                    }
                }
                if (cnt > 0) { mvX[idx] = sx / cnt; mvY[idx] = sy / cnt; }
            }
        }
    }
    outMvF16.resize((size_t)w * h * 2);
    for (size_t i = 0; i < (size_t)w * h; ++i) {
        outMvF16[i * 2 + 0] = f32ToF16(mvX[i]);
        outMvF16[i * 2 + 1] = f32ToF16(mvY[i]);
    }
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

static int W = 1024, H = 436;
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

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    char localApp[MAX_PATH] = {};
    GetEnvironmentVariableA("LOCALAPPDATA", localApp, MAX_PATH);
    std::string scene = "alley_2";
    std::string dllPath = "amd_fidelityfx_framegeneration_dx12.dll";
    int forceRdna2 = 1;
    int int8Mode = 0;
    int depthAware = 0;
    int zeroMv = 0;
    float mvSign = 1.0f;
    int maxFrames = 25;
    double minPsnr = 0.0;
    double minSsim = 0.0;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--scene") == 0 && i + 1 < argc) scene = argv[++i];
        else if (strcmp(argv[i], "--dll") == 0 && i + 1 < argc) dllPath = argv[++i];
        else if (strcmp(argv[i], "--force-rdna2") == 0 && i + 1 < argc) forceRdna2 = atoi(argv[++i]);
        else if (strcmp(argv[i], "--int8") == 0 && i + 1 < argc) int8Mode = atoi(argv[++i]);
        else if (strcmp(argv[i], "--depth-aware") == 0 && i + 1 < argc) depthAware = atoi(argv[++i]);
        else if (strcmp(argv[i], "--zero-mv") == 0 && i + 1 < argc) zeroMv = atoi(argv[++i]);
        else if (strcmp(argv[i], "--mv-sign") == 0 && i + 1 < argc) mvSign = (float)atof(argv[++i]);
        else if (strcmp(argv[i], "--min-psnr") == 0 && i + 1 < argc) minPsnr = atof(argv[++i]);
        else if (strcmp(argv[i], "--min-ssim") == 0 && i + 1 < argc) minSsim = atof(argv[++i]);
    }

    std::string baseDir = std::string(localApp) + "\\RDNA3-MLFG\\bench_datasets\\sintel\\" + scene;
    IWICImagingFactory* wic = nullptr;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));

    std::vector<std::vector<uint8_t>> rgb(maxFrames + 1);
    std::vector<std::vector<float>>   dpt(maxFrames + 1);
    std::vector<std::vector<float>>   flo(maxFrames + 1);
    for (int f = 1; f <= maxFrames; ++f) {
        char fn[64];
        snprintf(fn, sizeof(fn), "frame_%04d.png", f);
        if (!loadPngRgba8(wic, baseDir + "\\final\\" + fn, W, H, rgb[f])) {
            fprintf(stderr, "FATAL: cannot load %s\\final\\%s (run python tests/download_sintel.py)\n", baseDir.c_str(), fn); return 1;
        }
        snprintf(fn, sizeof(fn), "frame_%04d.dpt", f);
        int dw = 0, dh = 0;
        if (!loadDpt(baseDir + "\\depth\\" + fn, dw, dh, dpt[f])) {
            fprintf(stderr, "FATAL: cannot load %s\\depth\\%s\n", baseDir.c_str(), fn); return 1;
        }
        if (f < maxFrames) {
            snprintf(fn, sizeof(fn), "frame_%04d.flo", f);
            int fw = 0, fh = 0;
            if (!loadFlo(baseDir + "\\flow\\" + fn, fw, fh, flo[f])) {
                fprintf(stderr, "FATAL: cannot load %s\\flow\\%s\n", baseDir.c_str(), fn); return 1;
            }
        }
    }
    wic->Release();

    char buf[32];
    if (forceRdna2) {
        SetEnvironmentVariableA("MLFG_FORCE_RDNA2", "1");
        snprintf(buf, sizeof(buf), "%d", int8Mode); SetEnvironmentVariableA("MLFG_RDNA2_INT8", buf);
    } else {
        SetEnvironmentVariableA("MLFG_FORCE_RDNA2", nullptr);
        SetEnvironmentVariableA("MLFG_RDNA2_INT8", nullptr);
    }
    SetEnvironmentVariableA("MLFG_MULTIPLIER", "2");
    snprintf(buf, sizeof(buf), "%d", depthAware); SetEnvironmentVariableA("MLFG_DEPTH_AWARE", buf);
    SetEnvironmentVariableA("MLFG_DFG_AUTO", "0");
    SetEnvironmentVariableA("MLFG_DFG_ADAPTIVE", "0");
    SetEnvironmentVariableA("MLFG_GPU_TIMESTAMPS", "0");
    SetEnvironmentVariableA("MLFG_TELEMETRY", "0");
    SetEnvironmentVariableA("MLFG_DISABLE_LOG", "1");
    SetEnvironmentVariableA("MLFG_FG_GUARD", "0");
    SetEnvironmentVariableA("MLFG_ANTI_GHOST", "0");
    SetEnvironmentVariableA("MLFG_NEURAL_SCALE", "0");

    WNDCLASSA wc = {}; wc.lpfnWndProc = DefWindowProcA; wc.hInstance = GetModuleHandleA(nullptr); wc.lpszClassName = "BenchSintelWnd";
    RegisterClassA(&wc);
    HWND hwnd = CreateWindowExA(0, "BenchSintelWnd", "BenchSintel", WS_OVERLAPPEDWINDOW, 40, 40, 640, 360, nullptr, nullptr, wc.hInstance, nullptr);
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

    auto mkTex = [&](DXGI_FORMAT fmt, D3D12_RESOURCE_STATES st) {
        D3D12_HEAP_PROPERTIES hp = {D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC rd = {}; rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = W; rd.Height = H; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
        rd.Format = fmt; rd.SampleDesc.Count = 1;
        ID3D12Resource* r = nullptr;
        g_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, st, nullptr, IID_PPV_ARGS(&r));
        return r;
    };
    ID3D12Resource* texHudless = mkTex(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    ID3D12Resource* texDepth   = mkTex(DXGI_FORMAT_R32_FLOAT,      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    ID3D12Resource* texMV      = mkTex(DXGI_FORMAT_R16G16_FLOAT,   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    auto mkBuf = [&](D3D12_HEAP_TYPE ht, UINT64 sz, D3D12_RESOURCE_STATES st) {
        D3D12_HEAP_PROPERTIES hp = {ht};
        D3D12_RESOURCE_DESC rd = {}; rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = sz; rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
        rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ID3D12Resource* r = nullptr;
        g_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, st, nullptr, IID_PPV_ARGS(&r));
        return r;
    };
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fpRgba = {}, fpDepth = {}, fpMv = {};
    UINT nr = 0; UINT64 rb = 0, szRgba = 0, szDepth = 0, szMv = 0;
    auto d1 = texHudless->GetDesc(); g_dev->GetCopyableFootprints(&d1, 0, 1, 0, &fpRgba,  &nr, &rb, &szRgba);
    auto d2 = texDepth->GetDesc();   g_dev->GetCopyableFootprints(&d2, 0, 1, 0, &fpDepth, &nr, &rb, &szDepth);
    auto d3 = texMV->GetDesc();      g_dev->GetCopyableFootprints(&d3, 0, 1, 0, &fpMv,    &nr, &rb, &szMv);

    ID3D12Resource* upRgba  = mkBuf(D3D12_HEAP_TYPE_UPLOAD, szRgba,  D3D12_RESOURCE_STATE_GENERIC_READ);
    ID3D12Resource* upDepth = mkBuf(D3D12_HEAP_TYPE_UPLOAD, szDepth, D3D12_RESOURCE_STATE_GENERIC_READ);
    ID3D12Resource* upMv    = mkBuf(D3D12_HEAP_TYPE_UPLOAD, szMv,    D3D12_RESOURCE_STATE_GENERIC_READ);
    g_outRb                 = mkBuf(D3D12_HEAP_TYPE_READBACK, szRgba, D3D12_RESOURCE_STATE_COPY_DEST);

    ID3D12CommandAllocator* ca = nullptr; g_dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&ca));
    ID3D12GraphicsCommandList* cl = nullptr; g_dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, ca, nullptr, IID_PPV_ARGS(&cl));
    cl->Close();
    ID3D12Fence* fen = nullptr; g_dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fen));
    HANDLE ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    UINT64 fv = 0;
    auto waitGpu = [&]() { cq->Signal(fen, ++fv); fen->SetEventOnCompletion(fv, ev); WaitForSingleObject(ev, 10000); };

    std::vector<double> psnrs, ssims, maes, gpuMs;
    int worstMaxDiff = 0;
    std::vector<uint8_t> genImg((size_t)W * H * 4);
    std::vector<float> revZ((size_t)W * H);
    std::vector<uint16_t> mvF16((size_t)W * H * 2, 0);

    int stepIdx = 0;
    for (int f = 1; f <= maxFrames; f += 2) {
        stepIdx++;
        MSG msg; while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }

        uint8_t* pU = nullptr;
        upRgba->Map(0, nullptr, (void**)&pU);
        for (int y = 0; y < H; ++y) memcpy(pU + (size_t)y * fpRgba.Footprint.RowPitch, rgb[f].data() + (size_t)y * W * 4, (size_t)W * 4);
        upRgba->Unmap(0, nullptr);

        const float nearZ = 0.1f, farZ = 1000.0f;
        for (size_t i = 0; i < (size_t)W * H; ++i) {
            float z = std::clamp(dpt[f][i], nearZ, farZ);
            revZ[i] = (nearZ * (farZ - z)) / (z * (farZ - nearZ));
        }
        upDepth->Map(0, nullptr, (void**)&pU);
        for (int y = 0; y < H; ++y) memcpy(pU + (size_t)y * fpDepth.Footprint.RowPitch, revZ.data() + (size_t)y * W, (size_t)W * 4);
        upDepth->Unmap(0, nullptr);

        if (f >= 3 && !zeroMv) {
            build2StepBackwardMV(W, H, flo[f - 2], flo[f - 1], dpt[f], mvSign, mvF16);
        } else {
            std::fill(mvF16.begin(), mvF16.end(), 0);
        }
        upMv->Map(0, nullptr, (void**)&pU);
        for (int y = 0; y < H; ++y) memcpy(pU + (size_t)y * fpMv.Footprint.RowPitch, mvF16.data() + (size_t)y * W * 2, (size_t)W * 4);
        upMv->Unmap(0, nullptr);

        FfxConfigureFG cfg = {};
        cfg.header.type = 0x00020002ULL;
        cfg.swapChain = ffxSC;
        cfg.frameGenerationCallback = (void*)fgCallback;
        cfg.frameGenerationEnabled = true;
        cfg.allowAsyncWorkloads = false;
        cfg.HUDLessColor = mkRes(texHudless, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        cfg.generationRect = {0, 0, W, H};
        cfg.frameID = (uint64_t)stepIdx;
        pConfig(&g_fgCtx, &cfg.header);

        ca->Reset(); cl->Reset(ca, nullptr);
        ID3D12Resource* curBB = nullptr;
        ffxSC->GetBuffer(ffxSC->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&curBB));

        D3D12_RESOURCE_BARRIER bIn[4] = {};
        bIn[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bIn[0].Transition = {texHudless, 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST};
        bIn[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bIn[1].Transition = {texDepth,   0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST};
        bIn[2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bIn[2].Transition = {texMV,      0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST};
        bIn[3].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bIn[3].Transition = {curBB,      0, D3D12_RESOURCE_STATE_PRESENT,                   D3D12_RESOURCE_STATE_COPY_DEST};
        cl->ResourceBarrier(4, bIn);

        auto copyUp = [&](ID3D12Resource* dstTex, ID3D12Resource* srcBuf, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& fp) {
            D3D12_TEXTURE_COPY_LOCATION d = {}; d.pResource = dstTex; d.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            D3D12_TEXTURE_COPY_LOCATION s = {}; s.pResource = srcBuf; s.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; s.PlacedFootprint = fp;
            cl->CopyTextureRegion(&d, 0, 0, 0, &s, nullptr);
        };
        copyUp(texHudless, upRgba, fpRgba);
        copyUp(curBB,      upRgba, fpRgba);
        copyUp(texDepth,   upDepth, fpDepth);
        copyUp(texMV,      upMv, fpMv);

        D3D12_RESOURCE_BARRIER bOut[4] = {};
        bOut[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bOut[0].Transition = {texHudless, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
        bOut[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bOut[1].Transition = {texDepth,   0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
        bOut[2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bOut[2].Transition = {texMV,      0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
        bOut[3].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bOut[3].Transition = {curBB,      0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT};
        cl->ResourceBarrier(4, bOut);
        curBB->Release();

        FfxDispatchPrepV2 prep = {};
        prep.header.type = 0x0002000CULL;
        prep.frameID = (uint64_t)stepIdx;
        prep.commandList = cl;
        prep.renderSize = {(uint32_t)W, (uint32_t)H};
        prep.motionVectorScale = {1.0f, 1.0f};
        prep.frameTimeDelta = 41.666f;
        prep.reset = (stepIdx == 1);
        prep.cameraNear = nearZ; prep.cameraFar = farZ;
        prep.cameraFovAngleVertical = 0.87266f; prep.viewSpaceToMetersFactor = 1.0f;
        prep.depth = mkRes(texDepth, FFX_API_SURFACE_FORMAT_R32_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.motionVectors = mkRes(texMV, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.cameraUp[1] = 1.0f; prep.cameraRight[0] = 1.0f; prep.cameraForward[2] = 1.0f;
        g_pDispatch(&g_fgCtx, &prep.header);

        cl->Close();
        ID3D12CommandList* lists[] = {cl}; cq->ExecuteCommandLists(1, lists);
        waitGpu();

        g_hasCaptured = false;
        HRESULT hrP = ffxSC->Present(0, DXGI_PRESENT_ALLOW_TEARING);
        if (FAILED(hrP)) { fprintf(stderr, "FAIL Present hr=0x%08lX\n", hrP); return 1; }
        waitGpu();

        if (g_hasCaptured && f >= 7) {
            uint64_t* ts = nullptr;
            D3D12_RANGE rrT = {0, 16};
            if (SUCCEEDED(g_tsRb->Map(0, &rrT, (void**)&ts)) && ts) {
                if (ts[1] > ts[0]) gpuMs.push_back((double)(ts[1] - ts[0]) * 1000.0 / (double)g_gpuFreq);
                D3D12_RANGE wr0 = {0, 0}; g_tsRb->Unmap(0, &wr0);
            }
            uint8_t* pGen = nullptr;
            D3D12_RANGE rr = {0, (size_t)g_outRowPitch * H};
            g_outRb->Map(0, &rr, (void**)&pGen);
            for (int y = 0; y < H; ++y) memcpy(genImg.data() + (size_t)y * W * 4, pGen + (size_t)y * g_outRowPitch, (size_t)W * 4);
            D3D12_RANGE wr0 = {0, 0}; g_outRb->Unmap(0, &wr0);

            int gtIdx = f - 1;
            Metrics m = computeMetrics(genImg.data(), rgb[gtIdx].data(), W, H);
            psnrs.push_back(m.psnr); ssims.push_back(m.ssim); maes.push_back(m.mae);
            if (m.maxDiff > worstMaxDiff) worstMaxDiff = m.maxDiff;
        }
    }

    auto mean = [](const std::vector<double>& v) {
        double s = 0; for (double x : v) s += x;
        return v.empty() ? 0.0 : s / (double)v.size();
    };
    double avgPsnr = mean(psnrs), avgSsim = mean(ssims), avgMae = mean(maes), avgMs = mean(gpuMs);
    HRESULT devRem = g_dev->GetDeviceRemovedReason();
    bool gateOk = (!psnrs.empty() && devRem == S_OK && avgPsnr >= minPsnr && avgSsim >= minSsim);

    printf("SINTEL %-9s (%dx%d) | ForceRDNA2=%d | Int8=%d | DepthAware=%d | N=%zu | AvgPSNR=%.2f dB | AvgSSIM=%.4f | AvgMAE=%.2f | MaxDiff=%d | GPU=%.3f ms\n",
        scene.c_str(), W, H, forceRdna2, int8Mode, depthAware, psnrs.size(), avgPsnr, avgSsim, avgMae, worstMaxDiff, avgMs);
    printf("devRem=0x%08lX\n", (unsigned long)devRem);
    printf("%s\n", gateOk ? "BENCH_SINTEL_PASSED" : "BENCH_SINTEL_FAILED");

    pDestroy(&g_fgCtx, nullptr);
    pDestroy(&scCtx, nullptr);
    CoUninitialize();
    return gateOk ? 0 : 1;
}
